/* The actual range and access checks used by the GPU user client. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../drivers/iokit/GPUHost.h"

int main(void)
{
	/* A submission racing the wait must not acquire a reader on an old generation. */
	assert(gpu_pair_ready(7, 8, 7, 8, true, true));
	assert(!gpu_pair_ready(7, 8, 9, 8, true, true));
	assert(!gpu_pair_ready(7, 8, 7, 9, true, true));
	assert(!gpu_pair_ready(7, 8, 7, 8, true, false));
	assert(!gpu_pair_ready(7, 8, 7, 8, false, true));
	assert(!gpu_pair_ready(0, 8, 0, 8, true, true));
	for (unsigned readers = 0; readers < 3; readers++) {
		assert(gpu_pair_permits(readers, MSM_SUBMIT_BO_READ));
		assert(gpu_pair_permits(readers, 0) == !readers);
		assert(gpu_pair_permits(readers, MSM_SUBMIT_BO_WRITE) == !readers);
		assert(gpu_pair_permits(readers, MSM_SUBMIT_BO_WRITE | MSM_SUBMIT_BO_READ) == !readers);
	}
	struct gpu_host_span s;
	const uint32_t ro = MSM_BO_GPU_READONLY, host = GPU_BUFFER_HOST;
	assert(gpu_host_range(0x12000, 10752, ro, 16384, &s));
	assert(s.start == 0x10000 && s.from == 8192 && s.size == 12288 && s.length == 32768 && s.readOnly);
	assert(gpu_host_range(0x12000, 10752, ro, 4096, &s));
	assert(s.from == 0 && s.start == 0x12000 && s.length == 12288);
	assert(gpu_host_range(0x10000, 65536, 0, 16384, &s));
	assert(!s.readOnly && s.length == 65536 && s.size == s.length);
	assert(gpu_host_range(0x10000, 65536, ro, 16384, &s) && s.readOnly);
	assert(!gpu_host_range(0x12001, 1, ro, 16384, &s));
	assert(!gpu_host_range(0x12000, 0, ro, 16384, &s));
	assert(!gpu_host_range(0x12000, UINT64_MAX, ro, 16384, &s));
	assert(!gpu_host_range(UINT64_MAX - 4095, 4096, ro, 16384, &s));
	assert(!gpu_host_range(UINT64_MAX - 4095, 1, ro, 16384, &s));
	assert(!gpu_host_range(0x12000, GPU_BUFFER_MAX + 1, 0, 16384, &s));
	assert(!gpu_host_range(0x12000, 1, ro, 6144, &s));
	assert(gpu_host_permits(host | ro, MSM_SUBMIT_BO_READ));
	assert(!gpu_host_permits(host | ro, 0));
	assert(!gpu_host_permits(host | ro, MSM_SUBMIT_BO_WRITE));
	assert(!gpu_host_permits(host | ro, MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE));
	assert(!gpu_host_permits(host | ro, 0x8000 | MSM_SUBMIT_BO_WRITE));
	assert(gpu_host_permits(host, MSM_SUBMIT_BO_WRITE));
	assert(gpu_host_permits(ro, MSM_SUBMIT_BO_WRITE));
	puts("gpu_host_test: ranges and read-only submissions passed");
}
