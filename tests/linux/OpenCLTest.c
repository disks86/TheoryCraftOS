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

/* A Linux program that uses the OpenCL 1.2 runtime through libOpenCL.a (src/Linux/libopencl,
 * src/OpenCL) and libvulkan.a: compiles OpenCL C kernels with the runtime's compiler and runs
 * them on the Vulkan compute pipeline over /dev/dxg (the kernel's software renderer as the
 * adapter in tests/linux_opencl.sh). Freestanding, so the same source builds for x86-64,
 * AArch64 and RISC-V. Prints "opencl-linux: N checks, M failed" and exits with 1 on failure. */
#include "../../src/OpenCL/CL/cl.h"

#if defined(__x86_64__)
static long sys3(long n, long a, long b, long c) {
  long r;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
  return r;
}
enum { NR_WRITE = 1, NR_EXIT_GROUP = 231 };
__asm__(".globl _start\n_start:\n  xor %ebp, %ebp\n  and $-16, %rsp\n  call start_c\n");
#elif defined(__aarch64__)
static long sys3(long n, long a, long b, long c) {
  register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
  return x0;
}
enum { NR_WRITE = 64, NR_EXIT_GROUP = 94 };
__asm__(".globl _start\n_start:\n  mov x29, #0\n  mov x9, sp\n  and x9, x9, #-16\n  mov sp, x9\n  bl start_c\n");
#elif defined(__riscv)
static long sys3(long n, long a, long b, long c) {
  register long a7 __asm__("a7") = n, a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2) : "memory");
  return a0;
}
enum { NR_WRITE = 64, NR_EXIT_GROUP = 94 };
__asm__(".globl _start\n_start:\n  li s0, 0\n  andi sp, sp, -16\n  call start_c\n");
#else
#error "no runtime for this CPU"
#endif

static void out(const char *s) {
  long n = 0;
  while (s[n]) ++n;
  sys3(NR_WRITE, 1, (long)s, n);
}
static void out_u(unsigned long v) {
  char b[24];
  int i = 23;
  b[i] = 0;
  do b[--i] = (char)('0' + v % 10), v /= 10;
  while (v);
  out(b + i);
}
static unsigned g_checks, g_failed;
static void check_(int ok, const char *what, int line) {
  ++g_checks;
  if (ok) return;
  ++g_failed;
  out("FAIL line ");
  out_u((unsigned long)line);
  out(": ");
  out(what);
  out("\n");
}
#define check(ok, what) check_((ok) ? 1 : 0, what, __LINE__)

static const char *k_source =
    "__kernel void add(__global const float *a, __global const float *b, __global float *c, int n) {\n"
    "  int i = get_global_id(0);\n"
    "  if (i < n) c[i] = a[i] + b[i];\n"
    "}\n"
    "__kernel void localsum(__global const int *in, __global int *out, __local int *tmp, int scale) {\n"
    "  __local int fixed[64];\n"
    "  int lid = get_local_id(0), gid = get_global_id(0), gs = get_local_size(0);\n"
    "  tmp[lid] = in[gid] * scale;\n"
    "  fixed[lid] = gid;\n"
    "  barrier(CLK_LOCAL_MEM_FENCE);\n"
    "  int s = 0, t = 0;\n"
    "  for (int i = 0; i < gs; ++i) { s += tmp[i]; t += fixed[i]; }\n"
    "  out[gid * 2] = s; out[gid * 2 + 1] = t;\n"
    "}\n";

static int streq(const char *a, const char *b) {
  while (*a && *a == *b) ++a, ++b;
  return *a == *b;
}

int start_c(void) {
  cl_platform_id plat = 0;
  cl_uint n = 0;
  check(clGetPlatformIDs(1, &plat, &n) == CL_SUCCESS && n == 1 && plat, "platform");
  char pname[32];
  check(clGetPlatformInfo(plat, CL_PLATFORM_NAME, sizeof pname, pname, 0) == CL_SUCCESS && streq(pname, "TheoryCraftOS"), "platform name");
  cl_device_id dev = 0;
  check(clGetDeviceIDs(plat, CL_DEVICE_TYPE_ALL, 1, &dev, &n) == CL_SUCCESS && n == 1 && dev, "device");
  char dname[160];
  check(clGetDeviceInfo(dev, CL_DEVICE_NAME, sizeof dname, dname, 0) == CL_SUCCESS && dname[0], "device name");
  out("opencl-linux device: ");
  out(dname);
  out("\n");
  cl_bool img = CL_TRUE;
  check(clGetDeviceInfo(dev, CL_DEVICE_IMAGE_SUPPORT, sizeof img, &img, 0) == CL_SUCCESS && img == CL_FALSE, "no image support reported");
  cl_int err = 0;
  cl_context ctx = clCreateContext(0, 1, &dev, 0, 0, &err);
  check(err == CL_SUCCESS && ctx, "context");
  cl_command_queue q = clCreateCommandQueue(ctx, dev, 0, &err);
  check(err == CL_SUCCESS && q, "queue");
  cl_program prog = clCreateProgramWithSource(ctx, 1, &k_source, 0, &err);
  check(err == CL_SUCCESS && prog, "program");
  err = clBuildProgram(prog, 0, 0, "", 0, 0);
  if (err != CL_SUCCESS) {
    char log[1024];
    size_t len = 0;
    clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sizeof log, log, &len);
    out("build log: ");
    out(log);
    out("\n");
  }
  check(err == CL_SUCCESS, "build");
  cl_uint nk = 0;
  check(clGetProgramInfo(prog, CL_PROGRAM_NUM_KERNELS, sizeof nk, &nk, 0) == CL_SUCCESS && nk == 2, "program kernels");
  char names[64];
  check(clGetProgramInfo(prog, CL_PROGRAM_KERNEL_NAMES, sizeof names, names, 0) == CL_SUCCESS && streq(names, "add") && streq(names + 4, "localsum"), "kernel names");

  cl_kernel kadd = clCreateKernel(prog, "add", &err);
  check(err == CL_SUCCESS && kadd, "kernel add");
  enum { N = 100, L = 64 };
  cl_float a[N], b[N], c[N];
  for (int i = 0; i < N; ++i) { a[i] = (cl_float)i * 0.5f; b[i] = (cl_float)(N - i); c[i] = -1.0f; }
  cl_mem ma = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof a, a, &err);
  check(err == CL_SUCCESS && ma, "buffer a");
  cl_mem mb = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof b, b, &err);
  check(err == CL_SUCCESS && mb, "buffer b");
  cl_mem mc = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, sizeof c, 0, &err);
  check(err == CL_SUCCESS && mc, "buffer c");
  check(clSetKernelArg(kadd, 0, sizeof ma, &ma) == CL_SUCCESS, "arg a");
  check(clSetKernelArg(kadd, 1, sizeof mb, &mb) == CL_SUCCESS, "arg b");
  check(clSetKernelArg(kadd, 2, sizeof mc, &mc) == CL_SUCCESS, "arg c");
  int nn = N;
  check(clSetKernelArg(kadd, 3, sizeof nn, &nn) == CL_SUCCESS, "arg n");
  size_t gs[1] = {N}, ls[1] = {L};
  cl_event ev = 0;
  err = clEnqueueNDRangeKernel(q, kadd, 1, 0, gs, ls, 0, 0, &ev);
  if (err != CL_SUCCESS) { out("enqueue add error: "); out_u((unsigned long)err); out("\n"); }
  check(err == CL_SUCCESS, "enqueue add");
  if (ev) { check(clWaitForEvents(1, &ev) == CL_SUCCESS, "wait add"); clReleaseEvent(ev); }
  check(clEnqueueReadBuffer(q, mc, CL_TRUE, 0, sizeof c, c, 0, 0, 0) == CL_SUCCESS, "read c");
  int bad = 0;
  for (int i = 0; i < N; ++i) {
    float want = a[i] + b[i], got = c[i];
    if (got < want - 1e-4f || got > want + 1e-4f) bad++;
  }
  check(bad == 0, "add results");
  clReleaseMemObject(ma); clReleaseMemObject(mb); clReleaseMemObject(mc);
  clReleaseKernel(kadd);

  cl_kernel ksum = clCreateKernel(prog, "localsum", &err);
  check(err == CL_SUCCESS && ksum, "kernel localsum");
  enum { SN = 128 };
  cl_int in[SN], res[SN * 2];
  for (int i = 0; i < SN; ++i) in[i] = i + 1;
  cl_mem mi = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof in, in, &err);
  cl_mem mo = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, sizeof res, 0, &err);
  int scale = 2;
  check(clSetKernelArg(ksum, 0, sizeof mi, &mi) == CL_SUCCESS, "sum arg in");
  check(clSetKernelArg(ksum, 1, sizeof mo, &mo) == CL_SUCCESS, "sum arg out");
  check(clSetKernelArg(ksum, 2, sizeof(cl_int) * 64, 0) == CL_SUCCESS, "sum arg local");
  check(clSetKernelArg(ksum, 3, sizeof scale, &scale) == CL_SUCCESS, "sum arg scale");
  size_t sgs[1] = {SN}, sls[1] = {64};
  err = clEnqueueNDRangeKernel(q, ksum, 1, 0, sgs, sls, 0, 0, 0);
  check(err == CL_SUCCESS, "enqueue localsum");
  check(clEnqueueReadBuffer(q, mo, CL_TRUE, 0, sizeof res, res, 0, 0, 0) == CL_SUCCESS, "read sums");
  int sbad = 0;
  for (int g = 0; g < SN; ++g) {
    int base = (g / 64) * 64, want_s = 0, want_t = 0;
    for (int j = 0; j < 64; ++j) { want_s += in[base + j] * scale; want_t += base + j; }
    if (res[g * 2] != want_s || res[g * 2 + 1] != want_t) sbad++;
  }
  check(sbad == 0, "localsum results");
  check(clEnqueueFillBuffer(q, mo, &scale, sizeof scale, 0, sizeof(cl_int) * 8, 0, 0, 0) == CL_SUCCESS, "fill buffer");
  cl_int fill[8];
  check(clEnqueueReadBuffer(q, mo, CL_TRUE, 0, sizeof fill, fill, 0, 0, 0) == CL_SUCCESS, "read fill");
  int fbad = 0;
  for (int i = 0; i < 8; ++i) if (fill[i] != scale) fbad++;
  check(fbad == 0, "fill pattern");
  cl_uint mapc = 0;
  clGetMemObjectInfo(mo, CL_MEM_MAP_COUNT, sizeof mapc, &mapc, 0);
  cl_int *mapped = (cl_int *)clEnqueueMapBuffer(q, mo, CL_TRUE, CL_MAP_READ, 0, sizeof(cl_int), 0, 0, 0, &err);
  check(err == CL_SUCCESS && mapped && mapped[0] == scale, "map buffer");
  check(clEnqueueUnmapMemObject(q, mo, mapped, 0, 0, 0) == CL_SUCCESS, "unmap buffer");
  clReleaseMemObject(mi); clReleaseMemObject(mo);
  clReleaseKernel(ksum);
  clReleaseProgram(prog);
  clReleaseCommandQueue(q);
  clReleaseContext(ctx);
  out("opencl-linux: ");
  out_u(g_checks);
  out(" checks, ");
  out_u(g_failed);
  out(" failed\n");
  sys3(NR_EXIT_GROUP, g_failed ? 1 : 0, 0, 0);
  return g_failed ? 1 : 0;
}
