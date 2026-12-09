#include "ParticleSystem.h"
#include <algorithm>

ParticleSystem::ParticleSystem(int capacity) : max_size(capacity)
{
	gl_data_temp_buffer.resize(max_size);
}

ParticleSystem::~ParticleSystem()
{

}

void ParticleSystem::release_gpu_data()
{
	glDeleteBuffers(1, &gl_buffer);
	glDeleteVertexArrays(1, &gl_vao);
	gl_buffer = 0;
	gl_vao = 0;
}

void ParticleSystem::init_gpu_data()
{
	glGenBuffers(1, &gl_buffer);
	glBindBuffer(GL_ARRAY_BUFFER, gl_buffer);

	glGenVertexArrays(1, &gl_vao);
	glBindVertexArray(gl_vao);

	glBufferData(GL_ARRAY_BUFFER, max_size * sizeof(glm::vec4), nullptr, GL_DYNAMIC_DRAW);
	glVertexAttribPointer(0, 4, GL_FLOAT, false, sizeof(glm::vec4), (void*)0);
	glEnableVertexAttribArray(0);
	glBindVertexArray(0);
}

void ParticleSystem::process_particles(float dt)
{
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
	int n = particles.size();
	glm::vec4 pos;

	for (int i = 0; i < n; i++)
	{
		Particle& p = particles[i];
		pos = viewMat * glm::vec4(p.pos, 1.0f);
		pos.w = p.lifetime / p.life_length;
		gl_data_temp_buffer[i] = pos;
	}

	std::sort(gl_data_temp_buffer.begin(), std::next(gl_data_temp_buffer.begin(), n), [](const glm::vec4& lhs, const glm::vec4& rhs) { return lhs.z < rhs.z; });

	glBindBuffer(GL_ARRAY_BUFFER, gl_buffer);
	glBufferSubData(GL_ARRAY_BUFFER, 0, n * sizeof(glm::vec4), gl_data_temp_buffer.data());
	glBindVertexArray(gl_vao);
	glDrawArrays(GL_POINTS, 0, n);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void ParticleSystem::spawn(Particle particle)
{
	if ((int)particles.size() < max_size)
		particles.push_back(particle);
}

void ParticleSystem::kill(int id)
{
	std::swap(particles[id], particles.back());
	particles.pop_back();
}
