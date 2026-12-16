#pragma once

// OpenGL-CUDA interop for buffer objects.
// No CUDA or OpenGL headers here, so ParticleSystem.h can hold GLBufferInterop members.

#include <cstddef>
#include <string>

struct cudaGraphicsResource; // from the CUDA runtime (cudaGraphicsResource_t is a pointer to it)

namespace usim
{
/// Finds the CUDA device that runs the current OpenGL context and makes it the current CUDA
/// device. Interop only works when OpenGL and CUDA are on the same GPU. Requires a current
/// OpenGL context. On success `info` names the device; on failure it explains why.
bool select_gl_device(std::string& info);

/// A group of OpenGL buffer objects registered with CUDA and mapped together (one map call for
/// all of them). While mapped, CUDA can write to the buffers through device pointers; OpenGL must
/// not use them until they are unmapped.
class GLBufferInterop
{
public:
	static const int kMaxBuffers = 4;

	GLBufferInterop() = default;
	GLBufferInterop(const GLBufferInterop&) = delete;
	GLBufferInterop& operator=(const GLBufferInterop&) = delete;

	/// Registers `count` buffers (GLuints). They must already have storage (glBufferData).
	/// CUDA writes are treated as replacing the old contents (WriteDiscard).
	bool register_buffers(const unsigned int* gl_buffers, int count);

	/// Unregisters the buffers. Call before glDeleteBuffers, while the GL context is current.
	/// Safe to call when nothing is registered.
	void unregister_buffers();

	/// Maps all buffers for CUDA and writes one device pointer per buffer to `device_ptrs`.
	bool map(void** device_ptrs);

	/// Hands the buffers back to OpenGL. Safe to call when not mapped.
	void unmap();

	bool is_registered() const { return count > 0; }

private:
	cudaGraphicsResource* resources[kMaxBuffers] = {nullptr, nullptr, nullptr, nullptr};
	int count = 0;
	bool mapped = false;
};
} // namespace usim
