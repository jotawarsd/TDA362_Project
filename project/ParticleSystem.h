#pragma once

#include <GL/glew.h>
#include <utility>
#include <vector>
#include <glm/detail/type_vec3.hpp>
#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>

#ifdef USE_CUDA
#include "usim/interop_gl.h"
#include "usim/usim.h"
#endif

struct Particle
{
	glm::vec3 pos;
	glm::vec3 velocity;
	float lifetime;
	float life_length;
};

// A batch of particles to create on the GPU (CUDA backend).
struct ParticleEmitter
{
	glm::vec3 position;
	glm::mat3 rotation;
	int shape;
	float speed;
	float life_length;
};

/// Where the particles are simulated and how the vertex data reaches OpenGL.
enum ParticleBackend
{
	PARTICLES_CPU = 0,
	PARTICLES_CUDA = 1
};

/// Wall-clock CPU time of the last process_particles / submit_to_gpu calls, plus GPU time of the
/// CUDA kernels (CUDA backend only).
struct ParticleTimings
{
	float cpu_process_ms = 0.f;
	float cpu_submit_ms = 0.f;
	float gpu_simulate_ms = 0.f;
	float gpu_vertices_ms = 0.f;
};

class ParticleSystem
{
public:
	/// Allocates the gpu buffer to hold up to `capacity` particles and the corresponding vao
	explicit ParticleSystem(int capacity);

	/// Clean up the gpu structures created in the constructor
	~ParticleSystem();

	void init_gpu_data();

	/// Release GPU resources while the graphics context is still current. Safe to call twice.
	void release_gpu_data();

	/// Queues a new particle. It is added to the simulation at the start of the next
	/// process_particles call, if there are less than `max_size` particles.
	void spawn(Particle particle);

	/// Queues `count` particles to be created on the GPU by the emit kernel. Only for the CUDA
	/// backend (see uses_gpu_emission()); ignored otherwise.
	void emit(const ParticleEmitter& emitter, int count);

	/// True when the CUDA backend is in use, so particles should be created with emit() instead of
	/// spawn(). Stays the same between the spawning code and process_particles in a frame.
	bool uses_gpu_emission() const { return resolve_backend() == PARTICLES_CUDA; }

	/// Updates all the particles' positions depending on their speed, their lifetimes, and kills any
	/// that are past their life_length
	void process_particles(float dt);

	/// Updates the vertex buffer with the current particle properties, and renders them
	void submit_to_gpu(const glm::mat4& viewMat);

	/// Removes all particles (queued ones included).
	void clear();

	/// True when the CUDA backends work: built with CUDA, OpenGL runs on a CUDA device,
	/// the self-tests passed and the vertex buffers are registered with CUDA.
	bool cuda_available() const;

	/// Requested backend (a ParticleBackend). Falls back to PARTICLES_CPU when CUDA is unavailable.
	/// Switching between the CPU and the GPU simulation clears the particles.
	int backend = PARTICLES_CUDA;

	/// The backend actually in use.
	int active_backend() const { return current_backend; }

	/// Live particles. With the CUDA backend this is the count read back from the GPU without
	/// waiting, so it lags one or two frames behind.
	int num_alive() const;
	int capacity() const { return max_size; }
	const ParticleTimings& timings() const { return timing; }

private:
	/// Deletes a particle at position `id` by swapping it with the last
	/// particle in the array and reducing the size by 1.
	/// (Care with indexes, as this can change the particle an index refers to)
	void kill(int id);

	int resolve_backend() const;
	void process_particles_cpu(float dt);
	void submit_cpu(const glm::mat4& viewMat, int n);

	// Members
	std::vector<Particle> particles;
	std::vector<Particle> pending; // spawned since the last process_particles call
	std::vector<std::pair<ParticleEmitter, int>> pending_emits; // emitted since the last call
	int max_size;
	int current_backend = PARTICLES_CPU;
	ParticleTimings timing;

	// Two sets of GL objects. The CPU backend uses set 0. The CUDA backend alternates between them
	// every frame, so CUDA writes one set while OpenGL may still be drawing the other.
	static const int kBufferSets = 2;
	GLuint gl_vao[kBufferSets] = {0, 0};
	GLuint gl_buffer[kBufferSets] = {0, 0};   // vertices: vec4(view-space xyz, age / life)
	GLuint gl_indirect[kBufferSets] = {0, 0}; // DrawArraysIndirectCommand written by CUDA
	int gpu_set = 0;
	std::vector<glm::vec4> gl_data_temp_buffer;

#ifdef USE_CUDA
	void process_particles_cuda(float dt);
	bool submit_cuda(const glm::mat4& viewMat);
	void disable_cuda(const char* what);

	usim::GLBufferInterop gl_interop[kBufferSets]; // {gl_buffer[s], gl_indirect[s]} registered with CUDA
	usim::ParticleSimulation gpu_sim;              // particle state on the GPU (PARTICLES_CUDA)
	std::vector<usim::Float4> staging_pos_age, staging_vel_life;
	unsigned int emit_seed = 1;
	bool cuda_ready = false;
#endif
};
