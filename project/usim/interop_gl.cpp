// GLEW must come before cuda_gl_interop.h, which includes the system <GL/gl.h>.
#include <GL/glew.h>
#include <cuda_gl_interop.h>

#include "interop_gl.h"
#include "cuda_check.h"

bool usim::select_gl_device(std::string& info)
{
	int deviceCount = 0;
	if(cudaGetDeviceCount(&deviceCount) != cudaSuccess || deviceCount == 0)
	{
		cudaGetLastError(); // clear the error so later calls do not report it
		info = "no CUDA device found";
		return false;
	}

	unsigned int glDeviceCount = 0;
	int glDevices[8];
	const cudaError_t err = cudaGLGetDevices(&glDeviceCount, glDevices, 8, cudaGLDeviceListAll);
	if(err != cudaSuccess || glDeviceCount == 0)
	{
		cudaGetLastError();
		info = "the OpenGL context does not run on a CUDA device (on a dual-GPU laptop, OpenGL may be on "
		       "the integrated GPU)";
		return false;
	}

	if(!CUDA_CHECK(cudaSetDevice(glDevices[0])))
	{
		info = "cudaSetDevice failed";
		return false;
	}

	cudaDeviceProp prop;
	cudaGetDeviceProperties(&prop, glDevices[0]);
	info = "OpenGL and CUDA share device " + std::to_string(glDevices[0]) + ": " + prop.name;
	return true;
}

bool usim::GLBufferInterop::register_buffers(const unsigned int* gl_buffers, int n)
{
	unregister_buffers();
	if(n <= 0 || n > kMaxBuffers)
		return false;
	for(int i = 0; i < n; i++)
	{
		cudaGraphicsResource_t res = nullptr;
		if(!CUDA_CHECK(cudaGraphicsGLRegisterBuffer(&res, gl_buffers[i], cudaGraphicsRegisterFlagsWriteDiscard)))
		{
			unregister_buffers();
			return false;
		}
		resources[count++] = res;
	}
	return true;
}

void usim::GLBufferInterop::unregister_buffers()
{
	unmap();
	for(int i = 0; i < count; i++)
		CUDA_CHECK(cudaGraphicsUnregisterResource(resources[i]));
	for(cudaGraphicsResource*& r : resources)
		r = nullptr;
	count = 0;
}

bool usim::GLBufferInterop::map(void** device_ptrs)
{
	if(count == 0)
		return false;
	if(!mapped)
	{
		if(!CUDA_CHECK(cudaGraphicsMapResources(count, resources, 0)))
			return false;
		mapped = true;
	}
	for(int i = 0; i < count; i++)
	{
		size_t size = 0;
		if(!CUDA_CHECK(cudaGraphicsResourceGetMappedPointer(&device_ptrs[i], &size, resources[i])))
		{
			unmap();
			return false;
		}
	}
	return true;
}

void usim::GLBufferInterop::unmap()
{
	if(mapped)
	{
		CUDA_CHECK(cudaGraphicsUnmapResources(count, resources, 0));
		mapped = false;
	}
}
