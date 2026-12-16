#include "usim.h"
#include "cuda_check.h"

#include <cub/device/device_radix_sort.cuh>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

static_assert(sizeof(usim::Float4) == sizeof(float4) && alignof(usim::Float4) == alignof(float4),
              "usim::Float4 must match CUDA's float4");
static_assert(sizeof(usim::DrawArraysIndirectCommand) == 16, "DrawArraysIndirectCommand must be 4 uints");

namespace
{
constexpr int kBlockSize = 256;
constexpr float kPi = 3.14159265358979f;

int blocks_for(int n)
{
	return (n + kBlockSize - 1) / kBlockSize;
}

/// A 4x4 matrix in glm's column-major order, passed to kernels by value (64 bytes).
struct Mat4
{
	float m[16];
};

/// EmitterDesc in a form kernels can take by value.
struct EmitterDev
{
	float3 position;
	float r[9]; // column-major 3x3
	int shape;
	float speed;
	float life;
	unsigned int seed;
};

///////////////////////////////////////////////////////////////////////////////
// Random numbers: a stateless hash (PCG), so no per-thread RNG state is stored.
///////////////////////////////////////////////////////////////////////////////
__device__ __forceinline__ unsigned int pcg_hash(unsigned int v)
{
	const unsigned int state = v * 747796405u + 2891336453u;
	const unsigned int word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

/// Uniform float in [0, 1), advancing the hash state.
__device__ __forceinline__ float rand01(unsigned int& state)
{
	state = pcg_hash(state);
	return float(state >> 8) * (1.0f / 16777216.0f);
}

///////////////////////////////////////////////////////////////////////////////
// Kernels
///////////////////////////////////////////////////////////////////////////////

/// One thread per new particle j < count. Writes it to slot (live count + j), the same layout
/// update_and_compact expects. The live count is read from device memory and only increased
/// afterwards by advance_count_kernel, so every thread sees the same starting slot.
/// The direction is sampled exactly like main.cpp's sampleEmitDirection.
__global__ void emit_kernel(EmitterDev e,
                            float4* __restrict__ posAge,
                            float4* __restrict__ velLife,
                            const int* __restrict__ liveCount,
                            int count,
                            int capacity)
{
	const int j = blockIdx.x * blockDim.x + threadIdx.x;
	if(j >= count)
		return;
	const int slot = *liveCount + j;
	if(slot >= capacity)
		return; // full: drop, like ParticleSystem::spawn on the CPU

	unsigned int rng = pcg_hash(e.seed ^ pcg_hash(unsigned(j)));
	const float theta = 2.f * kPi * rand01(rng);
	// Uniform sphere sampling: u is the coordinate along the cone axis. Restricting u to [0.95, 1]
	// gives the narrow cone.
	const float u = (e.shape == usim::EMITTER_SPHERE) ? -1.f + 2.f * rand01(rng) : 0.95f + 0.05f * rand01(rng);
	const float r = sqrtf(fmaxf(0.f, 1.f - u * u));
	float s, c;
	sincosf(theta, &s, &c);
	const float3 d = (e.shape == usim::EMITTER_SIDEWAYS) ? make_float3(u, r * c, r * s)  // axis +X
	                                                    : make_float3(r * c, u, r * s); // axis +Y

	// Rotate into world space with the emitter's rotation (column-major), then normalise.
	float3 v = make_float3(e.r[0] * d.x + e.r[3] * d.y + e.r[6] * d.z,
	                       e.r[1] * d.x + e.r[4] * d.y + e.r[7] * d.z,
	                       e.r[2] * d.x + e.r[5] * d.y + e.r[8] * d.z);
	const float len = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
	const float scale = (len > 0.f) ? e.speed / len : 0.f;

	posAge[slot] = make_float4(e.position.x, e.position.y, e.position.z, 0.f);
	velLife[slot] = make_float4(v.x * scale, v.y * scale, v.z * scale, e.life);
}

/// One thread per new particle: copies particles uploaded from the CPU (spawn()) from the staging
/// buffers to slot (live count + j).
__global__ void append_kernel(const float4* __restrict__ stagePosAge,
                              const float4* __restrict__ stageVelLife,
                              float4* __restrict__ posAge,
                              float4* __restrict__ velLife,
                              const int* __restrict__ liveCount,
                              int count,
                              int capacity)
{
	const int j = blockIdx.x * blockDim.x + threadIdx.x;
	if(j >= count)
		return;
	const int slot = *liveCount + j;
	if(slot >= capacity)
		return;
	posAge[slot] = stagePosAge[j];
	velLife[slot] = stageVelLife[j];
}

/// One thread: adds the particles emit_kernel / append_kernel just wrote to the live count.
__global__ void advance_count_kernel(int* liveCount, int added, int capacity)
{
	*liveCount = min(*liveCount + added, capacity);
}

/// One thread per particle (launched for an upper bound; threads past the live count exit).
/// Integrates position and age, then keeps the particle only if it is still alive: it claims the
/// next free slot of the destination buffers with an atomic counter and copies itself there.
/// This replaces both CPU loops (update, then swap-and-pop kill). Survivors end up packed into
/// [0, outCount) in arbitrary order, which is fine because they are sorted by depth later.
__global__ void update_and_compact_kernel(const float4* __restrict__ srcPosAge,
                                          const float4* __restrict__ srcVelLife,
                                          float4* __restrict__ dstPosAge,
                                          float4* __restrict__ dstVelLife,
                                          const int* __restrict__ inCount,
                                          int* __restrict__ outCount,
                                          float dt)
{
	const int i = blockIdx.x * blockDim.x + threadIdx.x;
	if(i >= *inCount)
		return;

	float4 pa = srcPosAge[i];         // xyz = position, w = age
	const float4 vl = srcVelLife[i];  // xyz = velocity, w = life length

	// Same update as the CPU version.
	pa.x += vl.x * dt;
	pa.y += vl.y * dt;
	pa.z += vl.z * dt;
	pa.w += dt;

	// Same death test as the CPU version (lifetime > life_length), after the update.
	if(pa.w > vl.w)
		return;

	const int slot = atomicAdd(outCount, 1);
	dstPosAge[slot] = pa;
	dstVelLife[slot] = vl;
}

/// One thread per slot up to the upper bound. The sort key is the view-space depth: row 2 of the
/// view matrix (viewRow2 = {V[0][2], V[1][2], V[2][2], V[3][2]}) dotted with (position, 1).
/// Slots past the live count get +infinity, so they sort to the end and are never drawn.
/// The value is the particle's index, so the sort moves 4-byte indices instead of 16-byte vertices.
__global__ void compute_depth_keys_kernel(const float4* __restrict__ posAge,
                                          float4 viewRow2,
                                          const int* __restrict__ liveCount,
                                          float* __restrict__ keys,
                                          int* __restrict__ indices,
                                          int upper)
{
	const int i = blockIdx.x * blockDim.x + threadIdx.x;
	if(i >= upper)
		return;
	if(i < *liveCount)
	{
		const float4 p = posAge[i];
		keys[i] = viewRow2.x * p.x + viewRow2.y * p.y + viewRow2.z * p.z + viewRow2.w;
	}
	else
	{
		keys[i] = __int_as_float(0x7f800000); // +infinity
	}
	indices[i] = i;
}

/// One thread per output vertex. Gathers the particle at sortedIndices[i] and writes
/// vec4(view-space xyz, age / life_length), the layout particle.vert reads, straight into the
/// mapped OpenGL vertex buffer. Thread 0 also writes the draw command, so OpenGL gets the
/// vertex count from the GPU (glDrawArraysIndirect) and the CPU never needs to know it.
__global__ void write_vertices_kernel(const float4* __restrict__ posAge,
                                      const float4* __restrict__ velLife,
                                      const int* __restrict__ sortedIndices,
                                      const int* __restrict__ liveCount,
                                      Mat4 view,
                                      float4* __restrict__ out,
                                      usim::DrawArraysIndirectCommand* __restrict__ cmd,
                                      int upper)
{
	const int i = blockIdx.x * blockDim.x + threadIdx.x;
	const int n = *liveCount;
	if(i == 0)
		*cmd = usim::DrawArraysIndirectCommand{unsigned(n), 1u, 0u, 0u};
	if(i >= upper || i >= n)
		return;

	const int p = sortedIndices[i];
	const float4 pa = posAge[p];
	const float life = velLife[p].w;
	const float* m = view.m; // column-major: element (row r, column c) is m[c * 4 + r]
	float4 v;
	v.x = m[0] * pa.x + m[4] * pa.y + m[8] * pa.z + m[12];
	v.y = m[1] * pa.x + m[5] * pa.y + m[9] * pa.z + m[13];
	v.z = m[2] * pa.x + m[6] * pa.y + m[10] * pa.z + m[14];
	v.w = pa.w / life;
	out[i] = v;
}

/// Fills keys with pseudo-random floats in [-0.5, 0.5] (used by self_test).
__global__ void fill_test_keys(float* keys, int n)
{
	const int i = blockIdx.x * blockDim.x + threadIdx.x;
	if(i < n)
	{
		unsigned int h = unsigned(i) * 2654435761u;
		h ^= h >> 16;
		keys[i] = float(h & 0xFFFFu) / 65535.0f - 0.5f;
	}
}
} // namespace

///////////////////////////////////////////////////////////////////////////////
// ParticleSimulation
///////////////////////////////////////////////////////////////////////////////

namespace
{
/// Per-frame CUDA events and the count read-back. Two of these alternate between frames, so the
/// CPU only ever looks at work that was queued a frame earlier and never has to wait for it.
struct FrameSlot
{
	cudaEvent_t simStart = nullptr, simEnd = nullptr;
	cudaEvent_t vertStart = nullptr, vertEnd = nullptr;
	cudaEvent_t countReady = nullptr;
	bool simRecorded = false;
	bool vertRecorded = false;
	bool countPending = false;
	long long spawnTotalAtCount = 0; // spawnTotal when the count read-back was queued
};
} // namespace

struct usim::ParticleSimulation::Impl
{
	int capacity = 0;
	int cur = 0; // which of the two state buffers holds the live particles

	float4* posAge[2] = {nullptr, nullptr};
	float4* velLife[2] = {nullptr, nullptr};
	int* d_counts = nullptr; // [2]: d_counts[cur] is the live count of buffers [cur]

	float* keys[2] = {nullptr, nullptr};
	int* indices[2] = {nullptr, nullptr};
	void* sortTemp = nullptr;
	size_t sortTempBytes = 0;

	// append(): pinned host staging -> device staging -> append_kernel. Two sets alternate.
	int stageCapacity = 0;
	float4* d_stagePosAge[2] = {nullptr, nullptr};
	float4* d_stageVelLife[2] = {nullptr, nullptr};
	Float4* h_stagePosAge[2] = {nullptr, nullptr};
	Float4* h_stageVelLife[2] = {nullptr, nullptr};
	cudaEvent_t stageFree[2] = {nullptr, nullptr};

	// Asynchronous count read-back into pinned memory.
	int* h_counts = nullptr; // [2], one per frame slot
	FrameSlot slots[2];
	long long frame = 0;

	// CPU-side bookkeeping for the upper bound on the live count.
	long long spawnTotal = 0;      // particles requested by emit/append since init
	long long knownSpawnTotal = 0; // spawnTotal when knownAlive was read back
	int knownAlive = 0;

	GpuTimings timings;

	int slot() const { return int(frame & 1); }

	int upper_bound() const
	{
		const long long upper = (long long)knownAlive + (spawnTotal - knownSpawnTotal);
		return int(std::min<long long>(upper, capacity));
	}

	void free_staging()
	{
		for(int k = 0; k < 2; k++)
		{
			cudaFree(d_stagePosAge[k]);
			cudaFree(d_stageVelLife[k]);
			cudaFreeHost(h_stagePosAge[k]);
			cudaFreeHost(h_stageVelLife[k]);
			d_stagePosAge[k] = d_stageVelLife[k] = nullptr;
			h_stagePosAge[k] = h_stageVelLife[k] = nullptr;
		}
		stageCapacity = 0;
	}

	void free_all()
	{
		for(int b = 0; b < 2; b++)
		{
			cudaFree(posAge[b]);
			cudaFree(velLife[b]);
			cudaFree(keys[b]);
			cudaFree(indices[b]);
			posAge[b] = velLife[b] = nullptr;
			keys[b] = nullptr;
			indices[b] = nullptr;
		}
		cudaFree(d_counts);
		cudaFree(sortTemp);
		cudaFreeHost(h_counts);
		d_counts = nullptr;
		sortTemp = nullptr;
		h_counts = nullptr;
		sortTempBytes = 0;
		free_staging();

		auto destroy = [](cudaEvent_t& e) {
			if(e != nullptr)
				cudaEventDestroy(e);
			e = nullptr;
		};
		for(FrameSlot& s : slots)
		{
			destroy(s.simStart);
			destroy(s.simEnd);
			destroy(s.vertStart);
			destroy(s.vertEnd);
			destroy(s.countReady);
			s = FrameSlot();
		}
		for(cudaEvent_t& e : stageFree)
			destroy(e);

		capacity = cur = 0;
		frame = 0;
		spawnTotal = knownSpawnTotal = 0;
		knownAlive = 0;
		timings = GpuTimings();
	}

	/// Reads whatever finished in `k` (count read-back, timings) without waiting.
	void collect(int k)
	{
		FrameSlot& s = slots[k];
		if(s.countPending && cudaEventQuery(s.countReady) == cudaSuccess)
		{
			knownAlive = h_counts[k];
			knownSpawnTotal = s.spawnTotalAtCount;
			s.countPending = false;
		}
		if(s.simRecorded && cudaEventQuery(s.simEnd) == cudaSuccess)
		{
			cudaEventElapsedTime(&timings.simulate_ms, s.simStart, s.simEnd);
			s.simRecorded = false;
		}
		if(s.vertRecorded && cudaEventQuery(s.vertEnd) == cudaSuccess)
		{
			cudaEventElapsedTime(&timings.vertices_ms, s.vertStart, s.vertEnd);
			s.vertRecorded = false;
		}
		cudaGetLastError(); // cudaEventQuery reports "not ready" as an error code; clear it
	}

	bool ensure_staging(int count)
	{
		if(count <= stageCapacity)
			return true;
		// Both staging sets may still be read by queued copies: wait for them before freeing.
		for(cudaEvent_t e : stageFree)
			cudaEventSynchronize(e);
		free_staging();
		const int cap = std::max(count, 1024);
		bool ok = true;
		for(int k = 0; k < 2 && ok; k++)
		{
			ok = ok && CUDA_CHECK(cudaMalloc(&d_stagePosAge[k], cap * sizeof(float4)));
			ok = ok && CUDA_CHECK(cudaMalloc(&d_stageVelLife[k], cap * sizeof(float4)));
			ok = ok && CUDA_CHECK(cudaHostAlloc(&h_stagePosAge[k], cap * sizeof(Float4), cudaHostAllocDefault));
			ok = ok && CUDA_CHECK(cudaHostAlloc(&h_stageVelLife[k], cap * sizeof(Float4), cudaHostAllocDefault));
		}
		if(!ok)
		{
			free_staging();
			return false;
		}
		stageCapacity = cap;
		return true;
	}
};

usim::ParticleSimulation::ParticleSimulation() : impl(new Impl) {}

usim::ParticleSimulation::~ParticleSimulation()
{
	// Device memory must be freed with release() while the CUDA context is alive; by the time a
	// global object is destroyed at exit, the CUDA runtime may already be shut down.
	delete impl;
}

bool usim::ParticleSimulation::init(int capacity)
{
	release();
	Impl& s = *impl;
	const size_t n = size_t(capacity);

	bool ok = true;
	for(int b = 0; b < 2 && ok; b++)
	{
		ok = ok && CUDA_CHECK(cudaMalloc(&s.posAge[b], n * sizeof(float4)));
		ok = ok && CUDA_CHECK(cudaMalloc(&s.velLife[b], n * sizeof(float4)));
		ok = ok && CUDA_CHECK(cudaMalloc(&s.keys[b], n * sizeof(float)));
		ok = ok && CUDA_CHECK(cudaMalloc(&s.indices[b], n * sizeof(int)));
	}
	ok = ok && CUDA_CHECK(cudaMalloc(&s.d_counts, 2 * sizeof(int)));
	ok = ok && CUDA_CHECK(cudaMemset(s.d_counts, 0, 2 * sizeof(int)));
	ok = ok && CUDA_CHECK(cudaHostAlloc(&s.h_counts, 2 * sizeof(int), cudaHostAllocDefault));

	// Allocate memory for cub
	if(ok)
	{
		cub::DoubleBuffer<float> keys(s.keys[0], s.keys[1]);
		cub::DoubleBuffer<int> values(s.indices[0], s.indices[1]);
		ok = CUDA_CHECK(cub::DeviceRadixSort::SortPairs(nullptr, s.sortTempBytes, keys, values, capacity));
	}
	ok = ok && CUDA_CHECK(cudaMalloc(&s.sortTemp, s.sortTempBytes));

	for(FrameSlot& fs : s.slots)
	{
		ok = ok && CUDA_CHECK(cudaEventCreate(&fs.simStart));
		ok = ok && CUDA_CHECK(cudaEventCreate(&fs.simEnd));
		ok = ok && CUDA_CHECK(cudaEventCreate(&fs.vertStart));
		ok = ok && CUDA_CHECK(cudaEventCreate(&fs.vertEnd));
		ok = ok && CUDA_CHECK(cudaEventCreateWithFlags(&fs.countReady, cudaEventDisableTiming));
	}
	for(cudaEvent_t& e : s.stageFree)
	{
		ok = ok && CUDA_CHECK(cudaEventCreateWithFlags(&e, cudaEventDisableTiming));
		ok = ok && CUDA_CHECK(cudaEventRecord(e)); // "free" from the start
	}

	if(!ok)
	{
		s.free_all();
		return false;
	}
	s.h_counts[0] = s.h_counts[1] = 0;
	s.capacity = capacity;
	return true;
}

void usim::ParticleSimulation::release()
{
	impl->free_all();
}

bool usim::ParticleSimulation::is_initialized() const
{
	return impl->capacity > 0;
}

int usim::ParticleSimulation::capacity() const
{
	return impl->capacity;
}

int usim::ParticleSimulation::alive_estimate() const
{
	return impl->knownAlive;
}

int usim::ParticleSimulation::alive_upper_bound() const
{
	return impl->upper_bound();
}

int usim::ParticleSimulation::sync_alive()
{
	Impl& s = *impl;
	int n = 0;
	if(CUDA_CHECK(cudaMemcpy(&n, s.d_counts + s.cur, sizeof(int), cudaMemcpyDeviceToHost)))
	{
		s.knownAlive = n;
		s.knownSpawnTotal = s.spawnTotal;
		for(FrameSlot& fs : s.slots)
			fs.countPending = false; // older than what we just read
	}
	return s.knownAlive;
}

void usim::ParticleSimulation::clear()
{
	Impl& s = *impl;
	if(s.capacity == 0)
		return;
	CUDA_CHECK(cudaMemsetAsync(s.d_counts + s.cur, 0, sizeof(int)));
	s.knownAlive = 0;
	s.knownSpawnTotal = s.spawnTotal;
	for(FrameSlot& fs : s.slots)
		fs.countPending = false; // read-backs queued before the clear are stale
}

void usim::ParticleSimulation::begin_frame()
{
	Impl& s = *impl;
	s.frame++;
	const int k = s.slot();
	// Slot k was last used two frames ago, slot 1-k one frame ago: collect the older one first so
	// the newest count wins.
	s.collect(k);
	s.collect(1 - k);

	// Slot k is about to be reused. If its count read-back is somehow still in flight, wait for it
	// rather than lose track of which spawnTotal it belongs to. (Two frames old: normally done.)
	if(s.slots[k].countPending)
	{
		cudaEventSynchronize(s.slots[k].countReady);
		s.collect(k);
	}
	s.slots[k].simRecorded = false;
	s.slots[k].vertRecorded = false;
	CUDA_CHECK(cudaEventRecord(s.slots[k].simStart));
}

bool usim::ParticleSimulation::emit(const EmitterDesc& desc, int count)
{
	Impl& s = *impl;
	count = std::min(count, s.capacity);
	if(count <= 0)
		return true;

	EmitterDev e;
	e.position = make_float3(desc.position[0], desc.position[1], desc.position[2]);
	std::memcpy(e.r, desc.rotation, sizeof(e.r));
	e.shape = desc.shape;
	e.speed = desc.speed;
	e.life = desc.life_length;
	e.seed = desc.seed;

	int* liveCount = s.d_counts + s.cur;
	emit_kernel<<<blocks_for(count), kBlockSize>>>(e, s.posAge[s.cur], s.velLife[s.cur], liveCount, count, s.capacity);
	bool ok = CUDA_CHECK_LAUNCH();
	if(ok)
	{
		advance_count_kernel<<<1, 1>>>(liveCount, count, s.capacity);
		ok = CUDA_CHECK_LAUNCH();
	}
	if(ok)
		s.spawnTotal += count;
	return ok;
}

bool usim::ParticleSimulation::append(const Float4* posAge, const Float4* velLife, int count)
{
	Impl& s = *impl;
	count = std::min(count, s.capacity);
	if(count <= 0)
		return true;
	if(!s.ensure_staging(count))
		return false;

	// Reuse this frame's staging set only once its previous copy has finished (normally long ago).
	const int k = s.slot();
	cudaEventSynchronize(s.stageFree[k]);
	std::memcpy(s.h_stagePosAge[k], posAge, count * sizeof(Float4));
	std::memcpy(s.h_stageVelLife[k], velLife, count * sizeof(Float4));

	const size_t bytes = size_t(count) * sizeof(float4);
	int* liveCount = s.d_counts + s.cur;
	bool ok = CUDA_CHECK(cudaMemcpyAsync(s.d_stagePosAge[k], s.h_stagePosAge[k], bytes, cudaMemcpyHostToDevice));
	ok = ok && CUDA_CHECK(cudaMemcpyAsync(s.d_stageVelLife[k], s.h_stageVelLife[k], bytes, cudaMemcpyHostToDevice));
	if(ok)
	{
		append_kernel<<<blocks_for(count), kBlockSize>>>(s.d_stagePosAge[k], s.d_stageVelLife[k], s.posAge[s.cur],
		                                                 s.velLife[s.cur], liveCount, count, s.capacity);
		ok = CUDA_CHECK_LAUNCH();
	}
	if(ok)
	{
		advance_count_kernel<<<1, 1>>>(liveCount, count, s.capacity);
		ok = CUDA_CHECK_LAUNCH();
	}
	ok = ok && CUDA_CHECK(cudaEventRecord(s.stageFree[k]));
	if(ok)
		s.spawnTotal += count;
	return ok;
}

bool usim::ParticleSimulation::update_and_compact(float dt)
{
	Impl& s = *impl;
	const int upper = s.upper_bound();
	bool ok = true;

	if(upper > 0)
	{
		const int src = s.cur;
		const int dst = 1 - s.cur;
		ok = CUDA_CHECK(cudaMemsetAsync(s.d_counts + dst, 0, sizeof(int)));
		if(ok)
		{
			update_and_compact_kernel<<<blocks_for(upper), kBlockSize>>>(s.posAge[src], s.velLife[src],
			                                                             s.posAge[dst], s.velLife[dst],
			                                                             s.d_counts + src, s.d_counts + dst, dt);
			ok = CUDA_CHECK_LAUNCH();
		}
		if(!ok)
			return false;
		s.cur = dst;
	}

	// Copy the new count back without waiting; begin_frame() picks it up once it has arrived.
	const int k = s.slot();
	FrameSlot& fs = s.slots[k];
	ok = CUDA_CHECK(cudaMemcpyAsync(s.h_counts + k, s.d_counts + s.cur, sizeof(int), cudaMemcpyDeviceToHost));
	ok = ok && CUDA_CHECK(cudaEventRecord(fs.countReady));
	ok = ok && CUDA_CHECK(cudaEventRecord(fs.simEnd));
	if(ok)
	{
		fs.countPending = true;
		fs.spawnTotalAtCount = s.spawnTotal;
		fs.simRecorded = true;
	}
	return ok;
}

bool usim::ParticleSimulation::write_sorted_vertices(const float view[16], void* dst_vertices, void* dst_indirect)
{
	Impl& s = *impl;
	FrameSlot& fs = s.slots[s.slot()];
	const int upper = s.upper_bound();
	auto* cmd = static_cast<DrawArraysIndirectCommand*>(dst_indirect);

	bool ok = CUDA_CHECK(cudaEventRecord(fs.vertStart));
	if(upper == 0)
	{
		// Nothing alive: an all-zero command draws nothing.
		ok = ok && CUDA_CHECK(cudaMemsetAsync(cmd, 0, sizeof(DrawArraysIndirectCommand)));
		ok = ok && CUDA_CHECK(cudaEventRecord(fs.vertEnd));
		fs.vertRecorded = ok;
		return ok;
	}

	Mat4 m;
	std::memcpy(m.m, view, sizeof(m.m));
	const float4 viewRow2 = make_float4(m.m[2], m.m[6], m.m[10], m.m[14]);
	const int* liveCount = s.d_counts + s.cur;

	// 1. Depth key + index per slot (+infinity past the live count).
	if(ok)
	{
		compute_depth_keys_kernel<<<blocks_for(upper), kBlockSize>>>(s.posAge[s.cur], viewRow2, liveCount, s.keys[0],
		                                                             s.indices[0], upper);
		ok = CUDA_CHECK_LAUNCH();
	}

	// 2. Radix sort (key, index) pairs, ascending: most negative view-space z (farthest) first,
	//    the same order as the CPU's std::sort with lhs.z < rhs.z. The CPU only knows an upper
	//    bound of the count, so it sorts that many; the +infinity padding ends up last.
	cub::DoubleBuffer<float> keys(s.keys[0], s.keys[1]);
	cub::DoubleBuffer<int> values(s.indices[0], s.indices[1]);
	size_t tempBytes = s.sortTempBytes;
	ok = ok && CUDA_CHECK(cub::DeviceRadixSort::SortPairs(s.sortTemp, tempBytes, keys, values, upper));

	// 3. Gather into the vertex buffer in sorted order, and write the draw command.
	if(ok)
	{
		write_vertices_kernel<<<blocks_for(upper), kBlockSize>>>(s.posAge[s.cur], s.velLife[s.cur], values.Current(),
		                                                         liveCount, m, static_cast<float4*>(dst_vertices),
		                                                         cmd, upper);
		ok = CUDA_CHECK_LAUNCH();
	}

	ok = ok && CUDA_CHECK(cudaEventRecord(fs.vertEnd));
	fs.vertRecorded = ok;
	return ok;
}

usim::GpuTimings usim::ParticleSimulation::timings() const
{
	return impl->timings;
}

///////////////////////////////////////////////////////////////////////////////
// Self-tests
///////////////////////////////////////////////////////////////////////////////

bool usim::self_test(std::string& info)
{
	const int n = 4096;
	float* d_in = nullptr;
	float* d_out = nullptr;
	void* d_temp = nullptr;
	size_t temp_bytes = 0;

	bool ok = CUDA_CHECK(cudaMalloc(&d_in, n * sizeof(float)));
	ok = ok && CUDA_CHECK(cudaMalloc(&d_out, n * sizeof(float)));

	// 1. A kernel launch.
	if(ok)
	{
		fill_test_keys<<<blocks_for(n), kBlockSize>>>(d_in, n);
		ok = CUDA_CHECK_LAUNCH();
	}

	// 2. A CUB radix sort: the first call asks how much scratch memory it needs, the second sorts.
	ok = ok && CUDA_CHECK(cub::DeviceRadixSort::SortKeys(nullptr, temp_bytes, d_in, d_out, n));
	ok = ok && CUDA_CHECK(cudaMalloc(&d_temp, temp_bytes));
	ok = ok && CUDA_CHECK(cub::DeviceRadixSort::SortKeys(d_temp, temp_bytes, d_in, d_out, n));

	// 3. Check the result on the CPU.
	std::vector<float> sorted(n);
	ok = ok && CUDA_CHECK(cudaMemcpy(sorted.data(), d_out, n * sizeof(float), cudaMemcpyDeviceToHost));
	if(ok)
	{
		for(int i = 1; i < n; i++)
		{
			if(sorted[i - 1] > sorted[i])
			{
				info = "CUB radix sort returned unsorted output";
				ok = false;
				break;
			}
		}
		if(ok && !(sorted.front() < 0.f && sorted.back() > 0.f))
		{
			info = "test kernel did not produce the expected keys";
			ok = false;
		}
	}
	else
	{
		info = "a CUDA call failed (see the CUDA error above)";
	}

	cudaFree(d_temp);
	cudaFree(d_out);
	cudaFree(d_in);

	if(ok)
	{
		int device = 0;
		cudaDeviceProp prop;
		cudaGetDevice(&device);
		cudaGetDeviceProperties(&prop, device);
		info = "kernel launch and CUB radix sort of " + std::to_string(n) + " floats OK on " + prop.name
		       + " (compute " + std::to_string(prop.major) + "." + std::to_string(prop.minor) + ")";
	}
	return ok;
}

namespace
{
/// Runs write_sorted_vertices into plain device buffers and copies the result back.
bool read_vertices(usim::ParticleSimulation& sim,
                   const float view[16],
                   std::vector<usim::Float4>& vertices,
                   usim::DrawArraysIndirectCommand& cmd)
{
	float4* d_out = nullptr;
	usim::DrawArraysIndirectCommand* d_cmd = nullptr;
	const int cap = sim.capacity();
	bool ok = CUDA_CHECK(cudaMalloc(&d_out, cap * sizeof(float4)));
	ok = ok && CUDA_CHECK(cudaMalloc(&d_cmd, sizeof(*d_cmd)));
	ok = ok && sim.write_sorted_vertices(view, d_out, d_cmd);
	ok = ok && CUDA_CHECK(cudaMemcpy(&cmd, d_cmd, sizeof(cmd), cudaMemcpyDeviceToHost));
	if(ok)
	{
		vertices.resize(std::min<unsigned int>(cmd.count, cap));
		ok = CUDA_CHECK(cudaMemcpy(vertices.data(), d_out, vertices.size() * sizeof(float4), cudaMemcpyDeviceToHost));
	}
	cudaFree(d_cmd);
	cudaFree(d_out);
	return ok;
}
} // namespace

bool usim::pipeline_self_test(std::string& info)
{
	const int n = 10000;
	const float dt = 0.1f;

	///////////////////////////////////////////////////////////////////////////
	// Test 1: append + update_and_compact + write_sorted_vertices against the CPU.
	///////////////////////////////////////////////////////////////////////////
	// Deterministic test particles. Ages go up to 6 with a life of 5, so about a sixth die.
	auto rnd = [](unsigned int i, unsigned int salt) {
		unsigned int h = (i * 2654435761u) ^ (salt * 0x9E3779B9u);
		h ^= h >> 15;
		h *= 0x2C1B3C6Du;
		h ^= h >> 12;
		return float(h & 0xFFFFFFu) / float(0xFFFFFF); // [0, 1]
	};
	std::vector<Float4> posAge(n), velLife(n);
	for(int i = 0; i < n; i++)
	{
		posAge[i] = {100.f * rnd(i, 1) - 50.f, 100.f * rnd(i, 2) - 50.f, 100.f * rnd(i, 3) - 50.f, 6.f * rnd(i, 4)};
		velLife[i] = {10.f * rnd(i, 5) - 5.f, 10.f * rnd(i, 6) - 5.f, 10.f * rnd(i, 7) - 5.f, 5.f};
	}

	// A view matrix (column-major): rotation about Y, then a translation.
	const float c = std::cos(0.7f), s = std::sin(0.7f);
	const float view[16] = {c, 0, -s, 0, /**/ 0, 1, 0, 0, /**/ s, 0, c, 0, /**/ 3.f, -2.f, -120.f, 1};

	// CPU reference: the same update, death test, view transform and sort as ParticleSystem.
	std::vector<Float4> expected;
	for(int i = 0; i < n; i++)
	{
		Float4 p = posAge[i];
		const Float4 v = velLife[i];
		p.x += v.x * dt;
		p.y += v.y * dt;
		p.z += v.z * dt;
		p.w += dt;
		if(p.w > v.w)
			continue;
		expected.push_back({view[0] * p.x + view[4] * p.y + view[8] * p.z + view[12],
		                    view[1] * p.x + view[5] * p.y + view[9] * p.z + view[13],
		                    view[2] * p.x + view[6] * p.y + view[10] * p.z + view[14], p.w / v.w});
	}
	std::sort(expected.begin(), expected.end(), [](const Float4& a, const Float4& b) { return a.z < b.z; });

	ParticleSimulation sim;
	sim.init(n);
	sim.begin_frame();
	bool ok = sim.is_initialized() && sim.append(posAge.data(), velLife.data(), n) && sim.update_and_compact(dt);
	std::vector<Float4> got;
	DrawArraysIndirectCommand cmd{};
	ok = ok && read_vertices(sim, view, got, cmd); // uses the upper bound, as a real frame does
	if(!ok)
	{
		info = "a CUDA call failed (see the CUDA error above)";
		sim.release();
		return false;
	}
	if(sim.sync_alive() != int(expected.size()) || cmd.count != expected.size() || cmd.instanceCount != 1)
	{
		info = "update_and_compact kept " + std::to_string(sim.alive_estimate()) + " particles (draw count "
		       + std::to_string(cmd.count) + "), the CPU kept " + std::to_string(expected.size());
		sim.release();
		return false;
	}

	// Depths must match position by position and be in back-to-front order. x, y and the
	// normalised age are compared as sums, because particles with (almost) equal depth may be
	// ordered differently by the two sorts.
	double sumGot[3] = {0, 0, 0}, sumExp[3] = {0, 0, 0};
	for(size_t i = 0; i < got.size(); i++)
	{
		if((i > 0 && got[i - 1].z > got[i].z) || std::fabs(got[i].z - expected[i].z) > 1e-3f)
		{
			info = "vertex " + std::to_string(i) + " is out of order or differs from the CPU (GPU z "
			       + std::to_string(got[i].z) + ", CPU z " + std::to_string(expected[i].z) + ")";
			sim.release();
			return false;
		}
		sumGot[0] += got[i].x;
		sumGot[1] += got[i].y;
		sumGot[2] += got[i].w;
		sumExp[0] += expected[i].x;
		sumExp[1] += expected[i].y;
		sumExp[2] += expected[i].w;
	}
	for(int k = 0; k < 3; k++)
	{
		if(std::fabs(sumGot[k] - sumExp[k]) > 1e-2 * (1.0 + std::fabs(sumExp[k])))
		{
			info = "vertex contents differ from the CPU reference (component " + std::to_string(k) + ")";
			sim.release();
			return false;
		}
	}
	const size_t survivors = got.size();

	///////////////////////////////////////////////////////////////////////////
	// Test 2: emit. A sideways cone (axis +X) rotated 90 degrees about Z, so it points along +Y.
	// With an identity view matrix, vertex xyz is the world position after one step, so
	// (xyz - position) / (speed * dt) must be a unit vector within the cone around +Y.
	///////////////////////////////////////////////////////////////////////////
	const int emitted = 5000;
	EmitterDesc e;
	e.position[0] = 1.f;
	e.position[1] = 2.f;
	e.position[2] = 3.f;
	const float rotZ90[9] = {0, 1, 0, /**/ -1, 0, 0, /**/ 0, 0, 1}; // column-major
	std::memcpy(e.rotation, rotZ90, sizeof(rotZ90));
	e.shape = EMITTER_SIDEWAYS;
	e.speed = 10.f;
	e.life_length = 5.f;
	e.seed = 12345u;
	const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

	sim.clear();
	sim.begin_frame();
	ok = sim.emit(e, emitted) && sim.update_and_compact(dt) && read_vertices(sim, identity, got, cmd);
	if(!ok || cmd.count != unsigned(emitted))
	{
		info = ok ? "emit produced " + std::to_string(cmd.count) + " particles instead of " + std::to_string(emitted)
		          : "a CUDA call failed during the emit test";
		sim.release();
		return false;
	}
	float minX = 1e9f, maxX = -1e9f;
	for(const Float4& v : got)
	{
		const float dx = (v.x - e.position[0]) / (e.speed * dt);
		const float dy = (v.y - e.position[1]) / (e.speed * dt);
		const float dz = (v.z - e.position[2]) / (e.speed * dt);
		const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
		if(std::fabs(len - 1.f) > 1e-3f || dy < 0.95f - 1e-3f || std::fabs(v.w - dt / e.life_length) > 1e-5f)
		{
			info = "an emitted particle has the wrong speed, direction or age";
			sim.release();
			return false;
		}
		minX = std::min(minX, dx);
		maxX = std::max(maxX, dx);
	}
	sim.release();
	if(maxX - minX < 0.2f)
	{
		info = "emitted directions are not spread over the cone";
		return false;
	}

	info = std::to_string(n) + " particles: " + std::to_string(survivors)
	       + " survivors and sorted vertices match the CPU; " + std::to_string(emitted)
	       + " emitted particles have the right position, speed and cone";
	return true;
}
