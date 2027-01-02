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

/* OpenCL.dll: the OpenCL 1.2 runtime and its OpenCL C compiler, computing on the Vulkan compute
 * pipelines of vulkan-1.dll (docs/OpenCL.md). The DLL is loaded by name (mingw's build needs no
 * import library); the program checks the platform and device, compiles two kernels (vectors
 * with a non-uniform group, local memory with a barrier and scalar arguments), runs them and
 * checks the results, fill and map. Prints "opencltest: N checks, M failed"; the exit code is
 * the number of failures (0..255). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "../../src/OpenCL/CL/cl.h"

static int g_checks, g_failed;
static void check_(int ok, const char *what, int line) {
  ++g_checks;
  if (ok) return;
  ++g_failed;
  printf("FAIL line %d: %s\n", line, what);
}
#define check(ok, what) check_((ok) ? 1 : 0, what, __LINE__)
#define FN(name) typedef __typeof__(&name) name##_t; static name##_t p_##name

FN(clGetPlatformIDs);
FN(clGetPlatformInfo);
FN(clGetDeviceIDs);
FN(clGetDeviceInfo);
FN(clCreateContext);
FN(clCreateCommandQueue);
FN(clCreateProgramWithSource);
FN(clBuildProgram);
FN(clGetProgramBuildInfo);
FN(clGetProgramInfo);
FN(clCreateKernel);
FN(clSetKernelArg);
FN(clCreateBuffer);
FN(clEnqueueNDRangeKernel);
FN(clEnqueueReadBuffer);
FN(clEnqueueFillBuffer);
FN(clEnqueueMapBuffer);
FN(clEnqueueUnmapMemObject);
FN(clGetMemObjectInfo);
FN(clWaitForEvents);
FN(clReleaseEvent);
FN(clReleaseMemObject);
FN(clReleaseKernel);
FN(clReleaseProgram);
FN(clReleaseCommandQueue);
FN(clReleaseContext);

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

int main(void) {
  HMODULE dll = LoadLibraryA("OpenCL.dll");
  check(dll != NULL, "LoadLibrary OpenCL.dll");
  if (!dll) goto done;
#define LOAD(name) if (!(p_##name = (name##_t)(void *)GetProcAddress(dll, #name))) { printf("missing export %s\n", #name); check(0, "export " #name); goto done; }
  LOAD(clGetPlatformIDs); LOAD(clGetPlatformInfo); LOAD(clGetDeviceIDs); LOAD(clGetDeviceInfo); LOAD(clCreateContext); LOAD(clCreateCommandQueue);
  LOAD(clCreateProgramWithSource); LOAD(clBuildProgram); LOAD(clGetProgramBuildInfo); LOAD(clGetProgramInfo); LOAD(clCreateKernel); LOAD(clSetKernelArg);
  LOAD(clCreateBuffer); LOAD(clEnqueueNDRangeKernel); LOAD(clEnqueueReadBuffer); LOAD(clEnqueueFillBuffer); LOAD(clEnqueueMapBuffer);
  LOAD(clEnqueueUnmapMemObject); LOAD(clGetMemObjectInfo); LOAD(clWaitForEvents); LOAD(clReleaseEvent); LOAD(clReleaseMemObject); LOAD(clReleaseKernel); LOAD(clReleaseProgram);
  LOAD(clReleaseCommandQueue); LOAD(clReleaseContext);
#undef LOAD
  cl_platform_id plat = 0;
  cl_uint n = 0;
  check(p_clGetPlatformIDs(1, &plat, &n) == CL_SUCCESS && n == 1 && plat, "platform");
  char pname[32];
  check(p_clGetPlatformInfo(plat, CL_PLATFORM_NAME, sizeof pname, pname, 0) == CL_SUCCESS && streq(pname, "TheoryCraftOS"), "platform name");
  cl_device_id dev = 0;
  check(p_clGetDeviceIDs(plat, CL_DEVICE_TYPE_ALL, 1, &dev, &n) == CL_SUCCESS && n == 1 && dev, "device");
  if (!dev) goto done;
  char dname[160];
  check(p_clGetDeviceInfo(dev, CL_DEVICE_NAME, sizeof dname, dname, 0) == CL_SUCCESS && dname[0], "device name");
  printf("opencltest device: %s\n", dname);
  cl_bool img = CL_FALSE;
  check(p_clGetDeviceInfo(dev, CL_DEVICE_IMAGE_SUPPORT, sizeof img, &img, 0) == CL_SUCCESS && img == CL_TRUE, "image support reported");
  char dext[128] = {0};
  check(p_clGetDeviceInfo(dev, CL_DEVICE_EXTENSIONS, sizeof dext, dext, 0) == CL_SUCCESS && strstr(dext, "cl_khr_mipmap_image") &&
            strstr(dext, "cl_khr_mipmap_image_writes"), "mipmap extensions reported");
  size_t maxarr = 0;
  check(p_clGetDeviceInfo(dev, CL_DEVICE_IMAGE_MAX_ARRAY_SIZE, sizeof maxarr, &maxarr, 0) == CL_SUCCESS && maxarr >= 1, "image array limit reported");
  cl_int err = 0;
  cl_context ctx = p_clCreateContext(0, 1, &dev, 0, 0, &err);
  check(err == CL_SUCCESS && ctx, "context");
  cl_command_queue q = p_clCreateCommandQueue(ctx, dev, 0, &err);
  check(err == CL_SUCCESS && q, "queue");
  cl_program prog = p_clCreateProgramWithSource(ctx, 1, &k_source, 0, &err);
  check(err == CL_SUCCESS && prog, "program");
  err = p_clBuildProgram(prog, 0, 0, "", 0, 0);
  if (err != CL_SUCCESS) {
    char log[1024] = {0};
    size_t len = 0;
    p_clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sizeof log, log, &len);
    printf("build log: %s\n", log);
  }
  check(err == CL_SUCCESS, "build");
  cl_uint nk = 0;
  check(p_clGetProgramInfo(prog, CL_PROGRAM_NUM_KERNELS, sizeof nk, &nk, 0) == CL_SUCCESS && nk == 2, "program kernels");
  char names[64] = {0};
  check(p_clGetProgramInfo(prog, CL_PROGRAM_KERNEL_NAMES, sizeof names, names, 0) == CL_SUCCESS && streq(names, "add") && streq(names + 4, "localsum"), "kernel names");

  cl_kernel kadd = p_clCreateKernel(prog, "add", &err);
  check(err == CL_SUCCESS && kadd, "kernel add");
  enum { N = 100, L = 64 };
  cl_float a[N], b[N], c[N];
  for (int i = 0; i < N; ++i) { a[i] = (cl_float)i * 0.5f; b[i] = (cl_float)(N - i); c[i] = -1.0f; }
  cl_mem ma = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof a, a, &err);
  check(err == CL_SUCCESS && ma, "buffer a");
  cl_mem mb = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof b, b, &err);
  check(err == CL_SUCCESS && mb, "buffer b");
  cl_mem mc = p_clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, sizeof c, 0, &err);
  check(err == CL_SUCCESS && mc, "buffer c");
  check(p_clSetKernelArg(kadd, 0, sizeof ma, &ma) == CL_SUCCESS, "arg a");
  check(p_clSetKernelArg(kadd, 1, sizeof mb, &mb) == CL_SUCCESS, "arg b");
  check(p_clSetKernelArg(kadd, 2, sizeof mc, &mc) == CL_SUCCESS, "arg c");
  int nn = N;
  check(p_clSetKernelArg(kadd, 3, sizeof nn, &nn) == CL_SUCCESS, "arg n");
  size_t gs[1] = {N}, ls[1] = {L};
  cl_event ev = 0;
  err = p_clEnqueueNDRangeKernel(q, kadd, 1, 0, gs, ls, 0, 0, &ev);
  check(err == CL_SUCCESS, "enqueue add");
  if (ev) { check(p_clWaitForEvents(1, &ev) == CL_SUCCESS, "wait add"); p_clReleaseEvent(ev); }
  check(p_clEnqueueReadBuffer(q, mc, CL_TRUE, 0, sizeof c, c, 0, 0, 0) == CL_SUCCESS, "read c");
  int bad = 0;
  for (int i = 0; i < N; ++i) {
    float want = a[i] + b[i], got = c[i];
    if (got < want - 1e-4f || got > want + 1e-4f) bad++;
  }
  check(bad == 0, "add results");
  p_clReleaseMemObject(ma); p_clReleaseMemObject(mb); p_clReleaseMemObject(mc);
  p_clReleaseKernel(kadd);

  cl_kernel ksum = p_clCreateKernel(prog, "localsum", &err);
  check(err == CL_SUCCESS && ksum, "kernel localsum");
  enum { SN = 128 };
  cl_int in[SN], res[SN * 2];
  for (int i = 0; i < SN; ++i) in[i] = i + 1;
  cl_mem mi = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof in, in, &err);
  cl_mem mo = p_clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, sizeof res, 0, &err);
  int scale = 2;
  check(p_clSetKernelArg(ksum, 0, sizeof mi, &mi) == CL_SUCCESS, "sum arg in");
  check(p_clSetKernelArg(ksum, 1, sizeof mo, &mo) == CL_SUCCESS, "sum arg out");
  check(p_clSetKernelArg(ksum, 2, sizeof(cl_int) * 64, 0) == CL_SUCCESS, "sum arg local");
  check(p_clSetKernelArg(ksum, 3, sizeof scale, &scale) == CL_SUCCESS, "sum arg scale");
  size_t sgs[1] = {SN}, sls[1] = {64};
  err = p_clEnqueueNDRangeKernel(q, ksum, 1, 0, sgs, sls, 0, 0, 0);
  check(err == CL_SUCCESS, "enqueue localsum");
  check(p_clEnqueueReadBuffer(q, mo, CL_TRUE, 0, sizeof res, res, 0, 0, 0) == CL_SUCCESS, "read sums");
  int sbad = 0;
  for (int g = 0; g < SN; ++g) {
    int base = (g / 64) * 64, want_s = 0, want_t = 0;
    for (int j = 0; j < 64; ++j) { want_s += in[base + j] * scale; want_t += base + j; }
    if (res[g * 2] != want_s || res[g * 2 + 1] != want_t) sbad++;
  }
  check(sbad == 0, "localsum results");
  check(p_clEnqueueFillBuffer(q, mo, &scale, sizeof scale, 0, sizeof(cl_int) * 8, 0, 0, 0) == CL_SUCCESS, "fill buffer");
  cl_int fill[8];
  check(p_clEnqueueReadBuffer(q, mo, CL_TRUE, 0, sizeof fill, fill, 0, 0, 0) == CL_SUCCESS, "read fill");
  int fbad = 0;
  for (int i = 0; i < 8; ++i) if (fill[i] != scale) fbad++;
  check(fbad == 0, "fill pattern");
  cl_uint mapc = 0;
  p_clGetMemObjectInfo(mo, CL_MEM_MAP_COUNT, sizeof mapc, &mapc, 0);
  cl_int *mapped = (cl_int *)p_clEnqueueMapBuffer(q, mo, CL_TRUE, CL_MAP_READ, 0, sizeof(cl_int), 0, 0, 0, &err);
  check(err == CL_SUCCESS && mapped && mapped[0] == scale, "map buffer");
  check(p_clEnqueueUnmapMemObject(q, mo, mapped, 0, 0, 0) == CL_SUCCESS, "unmap buffer");
  p_clReleaseMemObject(mi); p_clReleaseMemObject(mo);
  p_clReleaseKernel(ksum);
  p_clReleaseProgram(prog);
  p_clReleaseCommandQueue(q);
  p_clReleaseContext(ctx);
done:
  printf("opencltest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed;
}
