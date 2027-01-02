/*
 * TheoryCraftOS - platform interface of the OpenCL runtime (src/OpenCL/opencl_core.c).
 * Each platform layer (src/Windows/opencl, src/Linux/libopencl, tests) implements these hooks.
 */
#ifndef TCOS_OPENCL_PLATFORM_H
#define TCOS_OPENCL_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void *tcos_cl_alloc(size_t size);
void tcos_cl_free(void *memory);
/* Calls vkGetInstanceProcAddr(instance, name). The platform provides the Vulkan loader/driver. */
void *tcos_cl_vk_proc(void *instance, const char *name);
uint64_t tcos_cl_time_ns(void);
void tcos_cl_log(const char *text);

#ifdef __cplusplus
}
#endif
#endif
