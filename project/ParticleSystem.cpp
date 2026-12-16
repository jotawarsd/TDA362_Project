#include "ParticleSystem.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#include <glm/gtc/type_ptr.hpp>

namespace
{
using Clock = std::chrono::high_resolution_clock;

float ms_since(Clock::time_point start)
{
	return std::chrono::duration<float, std::milli>(Clock::now() - start).count();
}
} // namespace

ParticleSystem::ParticleSystem(int capacity) : max_size(capacity)
{
	gl_data_temp_buffer.resize(max_size);
}

ParticleSystem::~ParticleSystem()
{

}

void ParticleSystem::release_gpu_data()
{
#ifdef USE_CUDA
	// Order matters: free the CUDA memory, then CUDA's hold on the GL buffers, and only then let
	// OpenGL delete them.
	gpu_sim.release();
	for(usim::GLBufferInterop& interop : gl_interop)
		interop.unregister_buffers();
	cuda_ready = false;
#endif
	glDeleteBuffers(kBufferSets, gl_buffer);
	glDeleteBuffers(kBufferSets, gl_indirect);
	glDeleteVertexArrays(kBufferSets, gl_vao);
	for(int s = 0; s < kBufferSets; s++)
		gl_buffer[s] = gl_indirect[s] = gl_vao[s] = 0;
}

void ParticleSystem::init_gpu_data()
{
	glGenBuffers(kBufferSets, gl_buffer);
	glGenBuffers(kBufferSets, gl_indirect);
	glGenVertexArrays(kBufferSets, gl_vao);

	for(int s = 0; s < kBufferSets; s++)
	{
		glBindBuffer(GL_ARRAY_BUFFER, gl_buffer[s]);
		glBindVertexArray(gl_vao[s]);

		glBufferData(GL_ARRAY_BUFFER, max_size * sizeof(glm::vec4), nullptr, GL_DYNAMIC_DRAW);
		glVertexAttribPointer(0, 4, GL_FLOAT, false, sizeof(glm::vec4), (void*)0);
		glEnableVertexAttribArray(0);
		glBindVertexArray(0);

		// Draw command for glDrawArraysIndirect: {count, instanceCount, first, baseInstance}.
		const GLuint emptyCommand[4] = {0, 0, 0, 0};
		glBindBuffer(GL_DRAW_INDIRECT_BUFFER, gl_indirect[s]);
		glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(emptyCommand), emptyCommand, GL_DYNAMIC_DRAW);
	}
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);

#ifdef USE_CUDA
	// Set up CUDA. Any failure leaves cuda_ready false and the CPU backend in use.
	std::string info;
	if(!usim::select_gl_device(info))
	{
		fprintf(stderr, "CUDA disabled: %s\n", info.c_str());
	}
	else
	{
		printf("%s\n", info.c_str());
		bool ok = usim::self_test(info);
		if(ok)
			printf("CUDA self-test passed: %s\n", info.c_str());
		else
			fprintf(stderr, "CUDA self-test FAILED: %s\n", info.c_str());

		if(ok)
		{
			ok = usim::pipeline_self_test(info);
			if(ok)
				printf("CUDA particle pipeline self-test passed: %s\n", info.c_str());
			else
				fprintf(stderr, "CUDA particle pipeline self-test FAILED: %s\n", info.c_str());
		}

		if(ok)
		{
			ok = gpu_sim.init(max_size);
			if(!ok)
				fprintf(stderr, "Could not allocate GPU memory for %d particles.\n", max_size);
		}

		for(int s = 0; s < kBufferSets && ok; s++)
		{
			const unsigned int buffers[2] = {gl_buffer[s], gl_indirect[s]};
			ok = gl_interop[s].register_buffers(buffers, 2);
		}

		cuda_ready = ok;
		if(ok)
			printf("GPU particle simulation ready (capacity %d), %d vertex buffer sets registered with CUDA.\n",
			       max_size, kBufferSets);
		else
			fprintf(stderr, "CUDA disabled; using the CPU particle backend.\n");
	}
	fflush(stdout);
	fflush(stderr);
#endif
}

bool ParticleSystem::cuda_available() const
{
#ifdef USE_CUDA
	return cuda_ready;
#else
	return false;
#endif
}

int ParticleSystem::resolve_backend() const
{
	if(backend == PARTICLES_CPU || !cuda_available())
		return PARTICLES_CPU;
	return backend;
}

int ParticleSystem::num_alive() const
{
#ifdef USE_CUDA
	if(current_backend == PARTICLES_CUDA)
		return gpu_sim.alive_estimate();
#endif
	return (int)particles.size();
}

void ParticleSystem::clear()
{
	particles.clear();
	pending.clear();
	pending_emits.clear();
#ifdef USE_CUDA
	gpu_sim.clear();
#endif
}

void ParticleSystem::spawn(Particle particle)
{
	pending.push_back(particle);
}

void ParticleSystem::emit(const ParticleEmitter& emitter, int count)
{
	if(count > 0)
		pending_emits.emplace_back(emitter, count);
}

void ParticleSystem::process_particles(float dt)
{
	const Clock::time_point start = Clock::now();

	// The CPU and the GPU simulation keep their particles in different places, so switching
	// between them starts over.
	const int b = resolve_backend();
	if(b != current_backend)
	{
		particles.clear();
#ifdef USE_CUDA
		gpu_sim.clear();
#endif
	}
	current_backend = b;

#ifdef USE_CUDA
	if(b == PARTICLES_CUDA)
		process_particles_cuda(dt);
	else
#endif
		process_particles_cpu(dt);

	timing.cpu_process_ms = ms_since(start);
}

void ParticleSystem::process_particles_cpu(float dt)
{
	// emit() batches are only for the GPU; the CPU backend gets its particles from spawn().
	pending_emits.clear();

	// Add the particles spawned this frame, up to the capacity.
	for(const Particle& p : pending)
	{
		if((int)particles.size() >= max_size)
			break;
		particles.push_back(p);
	}
	pending.clear();

	// Update: move every particle and age it.
	for (Particle& p : particles)
	{
		p.pos += p.velocity * dt;
		p.lifetime += dt;
	}

	// Kill: iterate backwards, since kill() swaps the last particle into slot i
	// and every particle after i has already been checked.
	for (int i = (int)particles.size() - 1; i >= 0; i--)
	{
		if (particles[i].lifetime > particles[i].life_length)
			kill(i);
	}
}

void ParticleSystem::submit_to_gpu(const glm::mat4& viewMat)
{
	const Clock::time_point start = Clock::now();

#ifdef USE_CUDA
	if(current_backend == PARTICLES_CUDA)
	{
		// The vertex count is only known on the GPU: draw with the command CUDA wrote.
		if(submit_cuda(viewMat))
		{
			glBindVertexArray(gl_vao[gpu_set]);
			glBindBuffer(GL_DRAW_INDIRECT_BUFFER, gl_indirect[gpu_set]);
			glDrawArraysIndirect(GL_POINTS, nullptr);
			glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
			glBindVertexArray(0);
		}
		const usim::GpuTimings t = gpu_sim.timings();
		timing.gpu_simulate_ms = t.simulate_ms;
		timing.gpu_vertices_ms = t.vertices_ms;
		timing.cpu_submit_ms = ms_since(start);
		return;
	}
#endif

	const int n = (int)particles.size();
	submit_cpu(viewMat, n);

	glBindVertexArray(gl_vao[0]);
	glDrawArrays(GL_POINTS, 0, n);
	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);

	timing.gpu_simulate_ms = 0.f;
	timing.gpu_vertices_ms = 0.f;
	timing.cpu_submit_ms = ms_since(start);
}

void ParticleSystem::submit_cpu(const glm::mat4& viewMat, int n)
{
	glm::vec4 pos;

	for (int i = 0; i < n; i++)
	{
		Particle& p = particles[i];
		pos = viewMat * glm::vec4(p.pos, 1.0f);
		pos.w = p.lifetime / p.life_length;
		gl_data_temp_buffer[i] = pos;
	}

	std::sort(gl_data_temp_buffer.begin(), std::next(gl_data_temp_buffer.begin(), n), [](const glm::vec4& lhs, const glm::vec4& rhs) { return lhs.z < rhs.z; });

	glBindBuffer(GL_ARRAY_BUFFER, gl_buffer[0]);
	glBufferSubData(GL_ARRAY_BUFFER, 0, n * sizeof(glm::vec4), gl_data_temp_buffer.data());
}

#ifdef USE_CUDA
void ParticleSystem::process_particles_cuda(float dt)
{
	gpu_sim.begin_frame();

	for(const std::pair<ParticleEmitter, int>& batch : pending_emits)
	{
		const ParticleEmitter& e = batch.first;
		usim::EmitterDesc desc;
		desc.position[0] = e.position.x;
		desc.position[1] = e.position.y;
		desc.position[2] = e.position.z;
		std::memcpy(desc.rotation, glm::value_ptr(e.rotation), sizeof(desc.rotation));
		desc.shape = e.shape;
		desc.speed = e.speed;
		desc.life_length = e.life_length;
		desc.seed = emit_seed++ * 0x9E3779B9u;
		if(!gpu_sim.emit(desc, batch.second))
		{
			disable_cuda("emit");
			return;
		}
	}
	pending_emits.clear();

	// Particles from spawn()
	if(!pending.empty())
	{
		const int k = (int)pending.size();
		staging_pos_age.resize(k);
		staging_vel_life.resize(k);
		for(int i = 0; i < k; i++)
		{
			const Particle& p = pending[i];
			staging_pos_age[i] = {p.pos.x, p.pos.y, p.pos.z, p.lifetime};
			staging_vel_life[i] = {p.velocity.x, p.velocity.y, p.velocity.z, p.life_length};
		}
		pending.clear();
		if(!gpu_sim.append(staging_pos_age.data(), staging_vel_life.data(), k))
		{
			disable_cuda("append");
			return;
		}
	}

	// Update and remove dead particles
	if(!gpu_sim.update_and_compact(dt))
		disable_cuda("update_and_compact");
}

bool ParticleSystem::submit_cuda(const glm::mat4& viewMat)
{
	if(!cuda_ready)
		return false;

	// alternate between the two buffer sets
	gpu_set = (gpu_set + 1) % kBufferSets;

	// 4-6. Depth keys, radix sort, vertices and draw command, written straight into the mapped
	//      GL buffers.
	void* ptrs[2] = {nullptr, nullptr};
	const bool ok = gl_interop[gpu_set].map(ptrs)
	                && gpu_sim.write_sorted_vertices(glm::value_ptr(viewMat), ptrs[0], ptrs[1]);
	gl_interop[gpu_set].unmap();
	if(!ok)
		disable_cuda("write_sorted_vertices");
	return ok;
}

void ParticleSystem::disable_cuda(const char* what)
{
	fprintf(stderr, "CUDA %s failed; switching to the CPU backend.\n", what);
	fflush(stderr);
	cuda_ready = false;
}
#endif

void ParticleSystem::kill(int id)
{
	std::swap(particles[id], particles.back());
	particles.pop_back();
}
