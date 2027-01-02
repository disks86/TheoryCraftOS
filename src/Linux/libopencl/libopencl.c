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

/* libOpenCL for Linux programs on TheoryCraftOS (docs/OpenCL.md): the Linux platform layer
 * of the OpenCL 1.2 runtime of src/OpenCL. The runtime computes on Vulkan compute pipelines
 * through vkGetInstanceProcAddr of the Vulkan driver (src/Linux/libvulkan: libOpenCL.a links
 * with libvulkan.a, libOpenCL.so.1 needs libvulkan.so.1), so a Linux program reaches the
 * same kernel-mode adapters as a Windows program (the CPU renderer, virgl, the host GPU
 * through Venus).
 *
 * Freestanding static build: raw Linux system calls (x86-64, AArch64, RISC-V 64, LoongArch
 * 64), an mmap heap, weak memcpy/memset for programs without a C library. Shared build
 * (-DCL_SHARED): position independent, the C library's memcpy family, cl* symbols exported
 * (CL_API_ENTRY) and every internal symbol hidden (-fvisibility=hidden). */
#include "../../OpenCL/opencl_platform.h"

#if defined(__x86_64__)
enum { SYS_WRITE = 1, SYS_MMAP = 9, SYS_MUNMAP = 11, SYS_CLOCK_GETTIME = 228 };
static long linux_call(long n, long a, long b, long c, long d, long e, long f) {
  register long r10 __asm__("r10") = d;
  register long r8 __asm__("r8") = e;
  register long r9 __asm__("r9") = f;
  long result;
  __asm__ volatile("syscall" : "=a"(result) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
  return result;
}
#elif defined(__aarch64__) || defined(__riscv) || defined(__loongarch64)
enum { SYS_WRITE = 64, SYS_MMAP = 222, SYS_MUNMAP = 215, SYS_CLOCK_GETTIME = 113 };
static long linux_call(long n, long a, long b, long c, long d, long e, long f) {
#if defined(__aarch64__)
  register long x8 __asm__("x8") = n;
  register long x0 __asm__("x0") = a;
  register long x1 __asm__("x1") = b;
  register long x2 __asm__("x2") = c;
  register long x3 __asm__("x3") = d;
  register long x4 __asm__("x4") = e;
  register long x5 __asm__("x5") = f;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
  return x0;
#else
  register long a7 __asm__("a7") = n;
  register long a0 __asm__("a0") = a;
  register long a1 __asm__("a1") = b;
  register long a2 __asm__("a2") = c;
  register long a3 __asm__("a3") = d;
  register long a4 __asm__("a4") = e;
  register long a5 __asm__("a5") = f;
#if defined(__riscv)
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5) : "memory");
#else
  __asm__ volatile("syscall 0" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5) : "memory", "$t0", "$t1", "$t2", "$t3", "$t4", "$t5", "$t6", "$t7", "$t8");
#endif
  return a0;
#endif
}
#else
#error "libopencl: no system call interface for this CPU"
#endif

enum { PROT_READ = 1, PROT_WRITE = 2, MAP_PRIVATE = 2, MAP_ANONYMOUS = 0x20, CLOCK_MONOTONIC = 1, PAGE_BYTES = 4096 };

extern void *vkGetInstanceProcAddr(void *instance, const char *name);

#if !defined(CL_SHARED)
__attribute__((weak)) void *memcpy(void *d, const void *s, size_t n) {
  unsigned char *p = (unsigned char *)d;
  const unsigned char *q = (const unsigned char *)s;
  while (n--) *p++ = *q++;
  return d;
}
__attribute__((weak)) void *memmove(void *d, const void *s, size_t n) {
  unsigned char *p = (unsigned char *)d;
  const unsigned char *q = (const unsigned char *)s;
  if (p < q) {
    while (n--) *p++ = *q++;
  } else {
    p += n;
    q += n;
    while (n--) *--p = *--q;
  }
  return d;
}
__attribute__((weak)) void *memset(void *d, int c, size_t n) {
  unsigned char *p = (unsigned char *)d;
  while (n--) *p++ = (unsigned char)c;
  return d;
}
__attribute__((weak)) int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
  for (; n--; ++p, ++q)
    if (*p != *q) return *p < *q ? -1 : 1;
  return 0;
}
#endif

/* Each allocation is its own mapping with a 16-byte length header: OpenCL objects are few
 * and live long, and the buffers of kernels are Vulkan memory, not this heap. */
void *tcos_cl_alloc(size_t size) {
  if (size == 0) size = 1;
  if (size > (size_t)-1 - 16 - PAGE_BYTES) return NULL;
  size_t total = ((size + 16 + PAGE_BYTES - 1) / PAGE_BYTES) * PAGE_BYTES;
  long r = linux_call(SYS_MMAP, 0, (long)total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (r < 0 && r > -4096) return NULL;
  unsigned char *block = (unsigned char *)r;
  *(size_t *)block = total;
  return block + 16;
}
void tcos_cl_free(void *memory) {
  if (!memory) return;
  unsigned char *block = (unsigned char *)memory - 16;
  size_t total = *(size_t *)block;
  linux_call(SYS_MUNMAP, (long)block, (long)total, 0, 0, 0, 0);
}
void *tcos_cl_vk_proc(void *instance, const char *name) { return vkGetInstanceProcAddr(instance, name); }
uint64_t tcos_cl_time_ns(void) {
  long ts[2] = {0, 0};
  linux_call(SYS_CLOCK_GETTIME, CLOCK_MONOTONIC, (long)ts, 0, 0, 0, 0);
  return (uint64_t)ts[0] * 1000000000ull + (uint64_t)ts[1];
}
void tcos_cl_log(const char *text) {
  size_t n = 0;
  while (text && text[n]) ++n;
  if (n) linux_call(SYS_WRITE, 2, (long)text, (long)n, 0, 0, 0);
}
