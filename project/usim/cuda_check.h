#pragma once

// Error checking for CUDA runtime calls. Only include this from .cu files and from .cpp files
// that talk to the CUDA runtime directly (it pulls in the CUDA runtime headers).

#include <cuda_runtime_api.h>
#include <cstdio>

namespace usim
{
/// Prints a readable message if `err` is not cudaSuccess. Returns true on success, so calls can be
/// chained: `ok = ok && CUDA_CHECK(cudaMalloc(...));`
inline bool check_cuda(cudaError_t err, const char* expr, const char* file, int line)
{
	if(err == cudaSuccess)
		return true;
	fprintf(stderr, "CUDA error %s at %s:%d\n  %s\n  %s\n", cudaGetErrorName(err), file, line, expr,
	        cudaGetErrorString(err));
	fflush(stderr);
	return false;
}
} // namespace usim

#define CUDA_CHECK(call) ::usim::check_cuda((call), #call, __FILE__, __LINE__)

/// After a kernel launch: catches launch errors (bad configuration, missing kernel image for this GPU).
#define CUDA_CHECK_LAUNCH() CUDA_CHECK(cudaGetLastError())
