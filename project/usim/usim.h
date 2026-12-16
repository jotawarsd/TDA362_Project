#pragma once

// usim: the CUDA side of the particle system.
// This header is plain C++: no CUDA or OpenGL headers, so it can be included anywhere.

#include <cstddef>
#include <string>

namespace usim
{
/// Same memory layout as CUDA's float4 and glm::vec4.
struct alignas(16) Float4
{
	float x, y, z, w;
};

/// Same layout as OpenGL's DrawArraysIndirectCommand (glDrawArraysIndirect).
struct DrawArraysIndirectCommand
{
	unsigned int count;
	unsigned int instanceCount;
	unsigned int first;
	unsigned int baseInstance;
};

/// Emitter shapes, the same numbering as main.cpp's EmitterShape.
enum EmitterShapeId
{
	EMITTER_SPHERE = 0,   // all directions
	EMITTER_FOUNTAIN = 1, // narrow cone around +Y
	EMITTER_SIDEWAYS = 2  // narrow cone around +X
};

/// Everything the emit kernel needs to create a batch of particles. Small enough to pass to the
/// kernel by value, so emitting costs no host-to-device copy of particle data.
struct EmitterDesc
{
	float position[3];  // world-space spawn position
	float rotation[9];  // 3x3 rotation applied to the cone direction, column-major (glm::mat3)
	int shape;          // EmitterShapeId
	float speed;
	float life_length;
	unsigned int seed;  // different every call, so every batch gets different random directions
};

/// GPU time of a recent frame's work, measured with CUDA events and read without waiting.
struct GpuTimings
{
	float simulate_ms = 0.f; // emit/append + update_and_compact
	float vertices_ms = 0.f; // depth keys + radix sort + write_vertices
};

/// Particle state that lives on the GPU, and the kernels that work on it.
///
/// Storage (structure of arrays, two float4 per particle, double-buffered for compaction):
///   posAge[2]  : xyz = world-space position, w = age (Particle::lifetime)
///   velLife[2] : xyz = velocity,             w = Particle::life_length
/// Live particles occupy slots [0, n) of the current buffers, in no particular order.
///
/// The live count n is kept on the GPU. Kernels read it from device memory, so the CPU never has
/// to wait for it: it is copied back asynchronously, and the CPU works with an upper bound
/// (last count read back + everything spawned since). The draw count reaches OpenGL through an
/// indirect draw command written by write_vertices.
class ParticleSimulation
{
public:
	ParticleSimulation();
	~ParticleSimulation();
	ParticleSimulation(const ParticleSimulation&) = delete;
	ParticleSimulation& operator=(const ParticleSimulation&) = delete;

	/// Allocates all device memory for `capacity` particles, including the radix-sort scratch.
	bool init(int capacity);
	/// Frees all device and pinned host memory. Safe to call twice.
	void release();
	bool is_initialized() const;

	int capacity() const;
	/// The live count as last read back from the GPU (one or two frames old). Never waits.
	int alive_estimate() const;
	/// An upper bound on the current live count, used to size kernel launches and the sort.
	int alive_upper_bound() const;
	/// Waits for the GPU and returns the exact live count. For tests; not used per frame.
	int sync_alive();
	/// Drops all particles.
	void clear();

	/// Call once per frame before emit/append/update_and_compact. Collects finished timings and
	/// count read-backs without waiting.
	void begin_frame();

	/// Kernel emit: creates `count` particles from `desc` directly on the GPU, after the live ones.
	/// Particles beyond the capacity are dropped.
	bool emit(const EmitterDesc& desc, int count);

	/// Adds `count` particles given in host memory (copied through pinned memory, asynchronously).
	/// Particles beyond the capacity are dropped.
	bool append(const Float4* posAge, const Float4* velLife, int count);

	/// Kernel update_and_compact: moves and ages every particle and copies the survivors
	/// (age <= life_length) to the other buffer. Starts an asynchronous read-back of the new count.
	bool update_and_compact(float dt);

	/// Kernels compute_depth_keys + CUB radix sort + write_vertices: writes one
	/// vec4(view-space xyz, age / life_length) per particle to `dst_vertices` (e.g. a mapped OpenGL
	/// vertex buffer), sorted back to front, and the matching DrawArraysIndirectCommand to
	/// `dst_indirect` (e.g. a mapped GL_DRAW_INDIRECT_BUFFER).
	/// `view` is the view matrix in glm's column-major order (glm::value_ptr).
	bool write_sorted_vertices(const float view[16], void* dst_vertices, void* dst_indirect);

	/// GPU times of the most recent finished frame.
	GpuTimings timings() const;

private:
	struct Impl;
	Impl* impl = nullptr;
};

/// Builds and runs a small test on the current device: one kernel launch plus a CUB radix sort of
/// float keys. Checks the toolchain (nvcc, C++17, CUB) and the GPU end to end.
/// On success `info` describes the device; on failure it says what went wrong.
bool self_test(std::string& info);

/// Runs the particle pipeline on test particles and compares the result with the CPU:
/// append + update_and_compact + write_sorted_vertices against the CPU update and std::sort,
/// and emit against the emitter's position, speed and cone.
bool pipeline_self_test(std::string& info);
} // namespace usim
