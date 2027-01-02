/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* OpenCL.dll for TheoryCraftOS (docs/OpenCL.md): the Windows layer of the OpenCL 1.2 runtime
 * (src/OpenCL: clc.c, clc_emit.c, opencl_core.c; the compiler's two parts are separate translation units
 * next to this file, the runtime is included below). The runtime computes on Vulkan compute
 * pipelines through vulkan-1.dll, so every adapter the OS drives (the CPU renderer, virgl,
 * SVGA3D, Intel Gen9, V3D, Radeon Vega, the host GPU through Venus) runs OpenCL kernels on
 * the same hardware path. OpenCL C source is compiled by clc.c/clc_emit.c into SPIR-V and
 * bound as storage buffers and push constants; buffers are host-visible coherent memory.
 *
 * Built freestanding over kernel32.dll, importing vkGetInstanceProcAddr from vulkan-1.dll.
 * The memory, clock and diagnostics hooks of the runtime are below; the C library helpers
 * the compiler needs are tcos_memory.h. OpenCL API functions are the DLL's exports
 * (CL_API_EXPORT: __declspec(dllexport) in CL/cl_platform.h). */
#define WIN32_LEAN_AND_MEAN
#define CL_API_EXPORT 1
#include <windows.h>
#include "../../OpenCL/CL/cl.h"
#include "../../OpenCL/opencl_core.c"

#include "../tcos_chkstk.h"
#include "../tcos_memory.h"

__declspec(dllimport) void *__stdcall vkGetInstanceProcAddr(void *instance, const char *name);

void *tcos_cl_alloc(size_t size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1); }
void tcos_cl_free(void *memory) {
  if (memory) HeapFree(GetProcessHeap(), 0, memory);
}
void *tcos_cl_vk_proc(void *instance, const char *name) { return vkGetInstanceProcAddr(instance, name); }
uint64_t tcos_cl_time_ns(void) {
  static LARGE_INTEGER frequency;
  LARGE_INTEGER t;
  if (!frequency.QuadPart && !QueryPerformanceFrequency(&frequency)) return 0;
  QueryPerformanceCounter(&t);
  return (uint64_t)(t.QuadPart / frequency.QuadPart) * 1000000000ull + (uint64_t)(t.QuadPart % frequency.QuadPart) * 1000000000ull / (uint64_t)frequency.QuadPart;
}
void tcos_cl_log(const char *text) { OutputDebugStringA(text); }
