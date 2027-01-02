// Host end-to-end test of the TheoryCraftOS OpenCL runtime and OpenCL C compiler
// on the host Vulkan driver (libvulkan.so.1). Build and run with tests/opencl_host.sh.
#include "../src/OpenCL/CL/cl.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

extern "C" {
void *tcos_cl_alloc(size_t size) { return malloc(size ? size : 1); }
void tcos_cl_free(void *memory) { free(memory); }
void *tcos_cl_vk_proc(void *instance, const char *name) {
  static void *lib;
  static void *(*gipa)(void *, const char *);
  if (!lib) {
    lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return NULL;
    gipa = (void *(*)(void *, const char *))dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) return NULL;
  }
  return gipa(instance, name);
}
uint64_t tcos_cl_time_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void tcos_cl_log(const char *text) { fputs(text, stderr); }
}

static int g_failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { fprintf(stderr, "FAIL %s:%d: %s = %lld, expected %s = %lld\n", __FILE__, __LINE__, #a, _a, #b, _b); g_failures++; } } while (0)

static cl_context g_ctx;
static cl_command_queue g_q;
static cl_device_id g_dev;

static cl_program build(const char *src, cl_int *err_out = NULL) {
  cl_int err = 0;
  cl_program p = clCreateProgramWithSource(g_ctx, 1, &src, NULL, &err);
  if (err != CL_SUCCESS || !p) { fprintf(stderr, "create program: %d\n", err); g_failures++; return NULL; }
  err = clBuildProgram(p, 0, NULL, "", NULL, NULL);
  if (err != CL_SUCCESS) {
    size_t n = 0;
    clGetProgramBuildInfo(p, g_dev, CL_PROGRAM_BUILD_LOG, 0, NULL, &n);
    char *log = (char *)malloc(n + 1);
    clGetProgramBuildInfo(p, g_dev, CL_PROGRAM_BUILD_LOG, n, log, NULL);
    fprintf(stderr, "build failed (%d): %s\n", err, log);
    free(log);
    g_failures++;
    if (err_out) *err_out = err;
    return p;
  }
  if (err_out) *err_out = err;
  return p;
}

static cl_kernel make_kernel(cl_program p, const char *name) {
  cl_int err = 0;
  cl_kernel k = clCreateKernel(p, name, &err);
  if (err != CL_SUCCESS || !k) { fprintf(stderr, "create kernel %s: %d\n", name, err); g_failures++; }
  return k;
}

static void test_platform_device() {
  cl_platform_id plat = NULL;
  cl_uint n = 0;
  CHECK_EQ(clGetPlatformIDs(1, &plat, &n), CL_SUCCESS);
  CHECK_EQ(n, 1);
  CHECK(plat != NULL);
  char name[128] = {0};
  CHECK_EQ(clGetPlatformInfo(plat, CL_PLATFORM_NAME, sizeof name, name, NULL), CL_SUCCESS);
  printf("platform: %s\n", name);
  CHECK_EQ(clGetDeviceIDs(plat, CL_DEVICE_TYPE_ALL, 1, &g_dev, &n), CL_SUCCESS);
  CHECK_EQ(n, 1);
  char dname[160] = {0};
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_NAME, sizeof dname, dname, NULL), CL_SUCCESS);
  printf("device: %s\n", dname);
  cl_device_type type = 0;
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_TYPE, sizeof type, &type, NULL), CL_SUCCESS);
  CHECK(type == CL_DEVICE_TYPE_GPU || type == CL_DEVICE_TYPE_CPU);
  cl_bool image_support = CL_FALSE;
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_IMAGE_SUPPORT, sizeof image_support, &image_support, NULL), CL_SUCCESS);
  CHECK_EQ(image_support, CL_TRUE);
  cl_uint img_args = 0, samplers = 0;
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_MAX_READ_IMAGE_ARGS, sizeof img_args, &img_args, NULL), CL_SUCCESS);
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_MAX_WRITE_IMAGE_ARGS, sizeof img_args, &img_args, NULL), CL_SUCCESS);
  CHECK(img_args >= 4);
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_MAX_SAMPLERS, sizeof samplers, &samplers, NULL), CL_SUCCESS);
  CHECK(samplers >= 16);
  size_t maxw = 0, maxh = 0, maxd = 0;
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_IMAGE2D_MAX_WIDTH, sizeof maxw, &maxw, NULL), CL_SUCCESS);
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_IMAGE2D_MAX_HEIGHT, sizeof maxh, &maxh, NULL), CL_SUCCESS);
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_IMAGE3D_MAX_DEPTH, sizeof maxd, &maxd, NULL), CL_SUCCESS);
  CHECK(maxw >= 1024 && maxh >= 1024 && maxd >= 256);
  size_t wg = 0;
  CHECK_EQ(clGetDeviceInfo(g_dev, CL_DEVICE_MAX_WORK_GROUP_SIZE, sizeof wg, &wg, NULL), CL_SUCCESS);
  CHECK(wg > 0 && wg <= 256);
  printf("max work-group: %zu\n", wg);
  cl_int err = 0;
  g_ctx = clCreateContext(NULL, 1, &g_dev, NULL, NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  g_q = clCreateCommandQueue(g_ctx, g_dev, 0, &err);
  CHECK_EQ(err, CL_SUCCESS);
}

static void test_vector_add() {
  const char *src =
      "__kernel void add(__global const float *a, __global const float *b, __global float *c, int n) {\n"
      "  int i = get_global_id(0);\n"
      "  if (i < n) c[i] = a[i] + b[i];\n"
      "}\n";
  cl_program p = build(src);
  cl_kernel k = make_kernel(p, "add");
  const int N = 100;
  float a[N], b[N], c[N];
  for (int i = 0; i < N; ++i) { a[i] = (float)i * 0.5f; b[i] = (float)(N - i); c[i] = -1.0f; }
  cl_int err = 0;
  cl_mem ma = clCreateBuffer(g_ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof a, a, &err);
  CHECK_EQ(err, CL_SUCCESS);
  cl_mem mb = clCreateBuffer(g_ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof b, b, &err);
  CHECK_EQ(err, CL_SUCCESS);
  cl_mem mc = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof c, NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 0, sizeof ma, &ma), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 1, sizeof mb, &mb), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 2, sizeof mc, &mc), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 3, sizeof(int), &N), CL_SUCCESS);
  size_t gs[1] = {(size_t)N}; size_t ls[1] = {64};
  cl_event ev = NULL;
  err = clEnqueueNDRangeKernel(g_q, k, 1, NULL, gs, ls, 0, NULL, &ev);
  CHECK_EQ(err, CL_SUCCESS);
  if (err == CL_SUCCESS) {
    CHECK_EQ(clWaitForEvents(1, &ev), CL_SUCCESS);
    CHECK_EQ(clEnqueueReadBuffer(g_q, mc, CL_TRUE, 0, sizeof c, c, 0, NULL, NULL), CL_SUCCESS);
    int bad = 0;
    for (int i = 0; i < N; ++i) if (fabsf(c[i] - (a[i] + b[i])) > 1e-4f) bad++;
    if (bad) fprintf(stderr, "vector add mismatches: %d / %d (c[0]=%f c[63]=%f c[99]=%f)\n", bad, N, c[0], c[63], c[99]);
    CHECK_EQ(bad, 0);
  }
  if (ev) clReleaseEvent(ev);
  clReleaseMemObject(ma); clReleaseMemObject(mb); clReleaseMemObject(mc);
  if (k) clReleaseKernel(k);
  clReleaseProgram(p);
}

static void test_scalar_args() {
  const char *src =
      "__kernel void args(__global int *out, uchar u, char sc, ushort us, short ss, uint ui, int si, float f, uint2 v2, int3 v3) {\n"
      "  int i = get_global_id(0);\n"
      "  if (i == 0) {\n"
      "    out[0] = (int)u; out[1] = (int)sc; out[2] = (int)us; out[3] = (int)ss;\n"
      "    out[4] = (int)ui; out[5] = si; out[6] = (int)f;\n"
      "    out[7] = (int)v2.x; out[8] = (int)v2.y; out[9] = v3.x; out[10] = v3.y; out[11] = v3.z;\n"
      "  }\n"
      "}\n";
  cl_program p = build(src);
  if (!p) return;
  cl_kernel k = make_kernel(p, "args");
  if (!k) { clReleaseProgram(p); return; }
  cl_int err = 0;
  cl_mem m = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, 12 * sizeof(cl_int), NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 0, sizeof m, &m), CL_SUCCESS);
  cl_uchar u = 200; cl_char sc = -5; cl_ushort us = 60000; cl_short ss = -1234;
  cl_uint ui = 0xdeadbeefu; cl_int si = -42; cl_float f = 17.9f;
  cl_uint v2[2] = {7, 8}; cl_int v3[4] = {-9, -10, -11, 0};
  CHECK_EQ(clSetKernelArg(k, 1, sizeof u, &u), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 2, sizeof sc, &sc), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 3, sizeof us, &us), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 4, sizeof ss, &ss), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 5, sizeof ui, &ui), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 6, sizeof si, &si), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 7, sizeof f, &f), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 8, sizeof v2, v2), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 9, sizeof v3, v3), CL_SUCCESS);
  err = clEnqueueTask(g_q, k, 0, NULL, NULL);
  CHECK_EQ(err, CL_SUCCESS);
  if (err == CL_SUCCESS) {
    cl_int out[12] = {0};
    CHECK_EQ(clEnqueueReadBuffer(g_q, m, CL_TRUE, 0, sizeof out, out, 0, NULL, NULL), CL_SUCCESS);
    CHECK_EQ(out[0], 200); CHECK_EQ(out[1], -5); CHECK_EQ(out[2], 60000); CHECK_EQ(out[3], -1234);
    CHECK_EQ(out[4], (cl_int)0xdeadbeefu); CHECK_EQ(out[5], -42); CHECK_EQ(out[6], 17);
    CHECK_EQ(out[7], 7); CHECK_EQ(out[8], 8); CHECK_EQ(out[9], -9); CHECK_EQ(out[10], -10); CHECK_EQ(out[11], -11);
  }
  clReleaseMemObject(m);
  clReleaseKernel(k);
  clReleaseProgram(p);
}

static void test_local_barrier() {
  const char *src =
      "__kernel void localsum(__global const int *in, __global int *out, __local int *tmp) {\n"
      "  __local int fixed[64];\n"
      "  int lid = get_local_id(0), gid = get_global_id(0), gs = get_local_size(0);\n"
      "  tmp[lid] = in[gid];\n"
      "  fixed[lid] = gid;\n"
      "  barrier(CLK_LOCAL_MEM_FENCE);\n"
      "  int s = 0, t = 0;\n"
      "  for (int i = 0; i < gs; ++i) { s += tmp[i]; t += fixed[i]; }\n"
      "  out[gid * 2] = s; out[gid * 2 + 1] = t;\n"
      "}\n";
  cl_program p = build(src);
  if (!p) return;
  cl_kernel k = make_kernel(p, "localsum");
  if (!k) { clReleaseProgram(p); return; }
  const int N = 128;
  int in[N], out[N * 2];
  for (int i = 0; i < N; ++i) in[i] = i + 1;
  cl_int err = 0;
  cl_mem mi = clCreateBuffer(g_ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof in, in, &err);
  cl_mem mo = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof out, NULL, &err);
  CHECK_EQ(clSetKernelArg(k, 0, sizeof mi, &mi), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 1, sizeof mo, &mo), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 2, sizeof(cl_int) * 64, NULL), CL_SUCCESS);
  size_t gs[1] = {(size_t)N}; size_t ls[1] = {64};
  err = clEnqueueNDRangeKernel(g_q, k, 1, NULL, gs, ls, 0, NULL, NULL);
  CHECK_EQ(err, CL_SUCCESS);
  if (err == CL_SUCCESS) {
    CHECK_EQ(clEnqueueReadBuffer(g_q, mo, CL_TRUE, 0, sizeof out, out, 0, NULL, NULL), CL_SUCCESS);
    int bad = 0;
    for (int g = 0; g < N; ++g) {
      int base = (g / 64) * 64;
      int want_s = 0, want_t = 0;
      for (int j = 0; j < 64; ++j) { want_s += in[base + j]; want_t += base + j; }
      if (out[g * 2] != want_s || out[g * 2 + 1] != want_t) bad++;
    }
    if (bad) fprintf(stderr, "localsum mismatches: %d (g0: %d %d, g64: %d %d)\n", bad, out[0], out[1], out[128], out[129]);
    CHECK_EQ(bad, 0);
  }
  clReleaseMemObject(mi); clReleaseMemObject(mo);
  clReleaseKernel(k); clReleaseProgram(p);
}

static void test_atomics() {
  const char *src =
      "__kernel void atomics(__global int *sum, __global int *bins, __global int *old) {\n"
      "  int i = get_global_id(0);\n"
      "  int prev = atomic_add(sum, 1);\n"
      "  atomic_add(&bins[i & 3], i + 1);\n"
      "  old[i] = prev;\n"
      "}\n";
  cl_program p = build(src);
  if (!p) return;
  cl_kernel k = make_kernel(p, "atomics");
  if (!k) { clReleaseProgram(p); return; }
  const int N = 256;
  cl_int zero[4] = {0, 0, 0, 0};
  cl_int err = 0;
  cl_mem ms = clCreateBuffer(g_ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, sizeof(cl_int), zero, &err);
  cl_mem mb = clCreateBuffer(g_ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, sizeof zero, zero, &err);
  cl_mem mo = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof(cl_int) * N, NULL, &err);
  CHECK_EQ(clSetKernelArg(k, 0, sizeof ms, &ms), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 1, sizeof mb, &mb), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 2, sizeof mo, &mo), CL_SUCCESS);
  size_t gs[1] = {(size_t)N};
  err = clEnqueueNDRangeKernel(g_q, k, 1, NULL, gs, NULL, 0, NULL, NULL);
  CHECK_EQ(err, CL_SUCCESS);
  if (err == CL_SUCCESS) {
    cl_int sum = 0, bins[4] = {0}, old[N];
    CHECK_EQ(clEnqueueReadBuffer(g_q, ms, CL_TRUE, 0, sizeof sum, &sum, 0, NULL, NULL), CL_SUCCESS);
    CHECK_EQ(clEnqueueReadBuffer(g_q, mb, CL_TRUE, 0, sizeof bins, bins, 0, NULL, NULL), CL_SUCCESS);
    CHECK_EQ(clEnqueueReadBuffer(g_q, mo, CL_TRUE, 0, sizeof old, old, 0, NULL, NULL), CL_SUCCESS);
    CHECK_EQ(sum, N);
    int want_bins[4] = {0, 0, 0, 0};
    for (int i = 0; i < N; ++i) want_bins[i & 3] += i + 1;
    for (int b = 0; b < 4; ++b) CHECK_EQ(bins[b], want_bins[b]);
    int seen[N];
    memset(seen, 0, sizeof seen);
    int bad = 0;
    for (int i = 0; i < N; ++i) {
      if (old[i] < 0 || old[i] >= N || seen[old[i]]) bad++;
      else seen[old[i]] = 1;
    }
    if (bad) fprintf(stderr, "atomics old[] bad: %d\n", bad);
    CHECK_EQ(bad, 0);
  }
  clReleaseMemObject(ms); clReleaseMemObject(mb); clReleaseMemObject(mo);
  clReleaseKernel(k); clReleaseProgram(p);
}

static void test_helpers_math_vectors() {
  const char *src =
      "struct Pair { int x; float y; };\n"
      "static float sq(float v) { return v * v; }\n"
      "static float pick(__global const float *p, int i) { return p[i]; }\n"
      "__kernel void misc(__global float *out, __global const float *in, int mode) {\n"
      "  int i = get_global_id(0);\n"
      "  struct Pair pr; pr.x = i; pr.y = pick(in, i);\n"
      "  float4 v = (float4)(pr.y, sq(pr.y), sqrt(pr.y), (float)pr.x);\n"
      "  float r = (float)mode;\n"
      "  if (mode == 0) r = v.x + v.y; else if (mode == 1) r = v.z + v.w; else r = v.w;\n"
      "  int k = 0; do { k++; } while (k < 3);\n"
      "  out[i] = r + (float)k;\n"
      "}\n";
  cl_program p = build(src);
  if (!p) return;
  cl_kernel k = make_kernel(p, "misc");
  if (!k) { clReleaseProgram(p); return; }
  const int N = 32;
  float in[N], out[N];
  for (int i = 0; i < N; ++i) in[i] = (float)i + 1.0f;
  cl_int err = 0;
  cl_mem mi = clCreateBuffer(g_ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof in, in, &err);
  cl_mem mo = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof out, NULL, &err);
  int mode = 0;
  CHECK_EQ(clSetKernelArg(k, 0, sizeof mo, &mo), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 1, sizeof mi, &mi), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(k, 2, sizeof mode, &mode), CL_SUCCESS);
  size_t gs[1] = {(size_t)N};
  err = clEnqueueNDRangeKernel(g_q, k, 1, NULL, gs, NULL, 0, NULL, NULL);
  CHECK_EQ(err, CL_SUCCESS);
  if (err == CL_SUCCESS) {
    CHECK_EQ(clEnqueueReadBuffer(g_q, mo, CL_TRUE, 0, sizeof out, out, 0, NULL, NULL), CL_SUCCESS);
    int bad = 0;
    for (int i = 0; i < N; ++i) {
      float want = in[i] + in[i] * in[i] + 3.0f;
      if (fabsf(out[i] - want) > 1e-3f) bad++;
    }
    if (bad) fprintf(stderr, "misc mismatches: %d (out[1]=%f want=%f)\n", bad, out[1], in[1] + in[1] * in[1] + 3.0f);
    CHECK_EQ(bad, 0);
  }
  clReleaseMemObject(mi); clReleaseMemObject(mo);
  clReleaseKernel(k); clReleaseProgram(p);
}

static void test_global_offset() {
  const char *src =
      "__kernel void offset(__global int *out) {\n"
      "  int i = get_global_id(0);\n"
      "  out[i] = i * 2 + (int)get_global_offset(0);\n"
      "}\n";
  cl_program p = build(src);
  if (!p) return;
  cl_kernel k = make_kernel(p, "offset");
  if (!k) { clReleaseProgram(p); return; }
  const int N = 10, OFF = 5;
  cl_int out[OFF + N];
  for (int i = 0; i < OFF + N; ++i) out[i] = -1;
  cl_int err = 0;
  cl_mem mo = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY | CL_MEM_COPY_HOST_PTR, sizeof out, out, &err);
  CHECK_EQ(clSetKernelArg(k, 0, sizeof mo, &mo), CL_SUCCESS);
  size_t off[1] = {(size_t)OFF}; size_t gs[1] = {(size_t)N};
  err = clEnqueueNDRangeKernel(g_q, k, 1, off, gs, NULL, 0, NULL, NULL);
  CHECK_EQ(err, CL_SUCCESS);
  if (err == CL_SUCCESS) {
    CHECK_EQ(clEnqueueReadBuffer(g_q, mo, CL_TRUE, 0, sizeof out, out, 0, NULL, NULL), CL_SUCCESS);
    for (int i = 0; i < OFF; ++i) CHECK_EQ(out[i], -1);
    for (int i = 0; i < N; ++i) CHECK_EQ(out[OFF + i], (OFF + i) * 2 + OFF);
  }
  clReleaseMemObject(mo); clReleaseKernel(k); clReleaseProgram(p);
}

static void test_images_samplers() {
  const char *src =
      "__kernel void copy2d(read_only image2d_t in, write_only image2d_t out, sampler_t s) {\n"
      "  int2 p = (int2)(get_global_id(0), get_global_id(1));\n"
      "  write_imagef(out, p, read_imagef(in, s, p));\n"
      "}\n"
      "__kernel void sample(read_only image2d_t in, __global float *out, sampler_t s, float2 at) {\n"
      "  float4 v = read_imagef(in, s, at);\n"
      "  out[0] = v.x; out[1] = v.y; out[2] = v.z; out[3] = v.w;\n"
      "}\n"
      "__kernel void localsamp(read_only image2d_t in, __global float *out) {\n"
      "  sampler_t s = CLK_NORMALIZED_COORDS_FALSE | CLK_ADDRESS_CLAMP_TO_EDGE | CLK_FILTER_NEAREST;\n"
      "  out[0] = read_imagef(in, s, (int2)(1, 0)).x;\n"
      "}\n"
      "__kernel void int2d(read_only image2d_t in, __global uint *out) {\n"
      "  int x = get_global_id(0);\n"
      "  uint4 v = read_imageui(in, (int2)(x, 0));\n"
      "  out[x * 4] = v.x; out[x * 4 + 1] = v.y; out[x * 4 + 2] = v.z; out[x * 4 + 3] = v.w;\n"
      "}\n"
      "__kernel void dims(read_only image3d_t im, __global int *out) {\n"
      "  int4 d = get_image_dim(im);\n"
      "  out[0] = get_image_width(im); out[1] = get_image_height(im); out[2] = get_image_depth(im);\n"
      "  out[3] = d.x; out[4] = d.y; out[5] = get_image_channel_order(im);\n"
      "  out[6] = get_image_channel_data_type(im);\n"
      "}\n"
      "__kernel void read3d(read_only image3d_t im, __global float *out, sampler_t s) {\n"
      "  float4 v = read_imagef(im, s, (int4)(1, 1, 1, 0));\n"
      "  out[0] = v.x; out[1] = v.y; out[2] = v.z; out[3] = v.w;\n"
      "}\n";
  cl_program p = build(src);
  if (!p) return;
  cl_int err = 0;
  cl_uint nfmt = 0;
  CHECK_EQ(clGetSupportedImageFormats(g_ctx, CL_MEM_READ_WRITE, CL_MEM_OBJECT_IMAGE2D, 0, NULL, &nfmt), CL_SUCCESS);
  CHECK(nfmt >= 24);
  cl_image_format fmts[128];
  cl_uint got = 0;
  CHECK_EQ(clGetSupportedImageFormats(g_ctx, CL_MEM_READ_WRITE, CL_MEM_OBJECT_IMAGE2D, nfmt, fmts, &got), CL_SUCCESS);
  CHECK_EQ(got, nfmt);

  cl_sampler nearest = clCreateSampler(g_ctx, CL_FALSE, CL_ADDRESS_CLAMP_TO_EDGE, CL_FILTER_NEAREST, &err);
  CHECK_EQ(err, CL_SUCCESS);
  CHECK(nearest != NULL);
  cl_bool norm = CL_TRUE; cl_addressing_mode am = CL_ADDRESS_NONE; cl_filter_mode fm = CL_FILTER_NEAREST;
  CHECK_EQ(clGetSamplerInfo(nearest, CL_SAMPLER_NORMALIZED_COORDS, sizeof norm, &norm, NULL), CL_SUCCESS);
  CHECK_EQ(norm, CL_FALSE);
  CHECK_EQ(clGetSamplerInfo(nearest, CL_SAMPLER_ADDRESSING_MODE, sizeof am, &am, NULL), CL_SUCCESS);
  CHECK_EQ(am, CL_ADDRESS_CLAMP_TO_EDGE);
  CHECK_EQ(clGetSamplerInfo(nearest, CL_SAMPLER_FILTER_MODE, sizeof fm, &fm, NULL), CL_SUCCESS);
  CHECK_EQ(fm, CL_FILTER_NEAREST);
  cl_context sc = NULL;
  CHECK_EQ(clGetSamplerInfo(nearest, CL_SAMPLER_CONTEXT, sizeof sc, &sc, NULL), CL_SUCCESS);
  CHECK(sc == g_ctx);
  cl_sampler linear = clCreateSampler(g_ctx, CL_TRUE, CL_ADDRESS_MIRRORED_REPEAT, CL_FILTER_LINEAR, &err);
  CHECK_EQ(err, CL_SUCCESS);
  CHECK(clCreateSampler(g_ctx, CL_FALSE, CL_ADDRESS_CLAMP_TO_EDGE, CL_FILTER_LINEAR, &err) == NULL);
  CHECK_EQ(err, CL_INVALID_VALUE);

  cl_image_format rgba8 = {CL_RGBA, CL_UNORM_INT8};
  cl_image_desc d2;
  memset(&d2, 0, sizeof d2);
  d2.image_type = CL_MEM_OBJECT_IMAGE2D; d2.image_width = 4; d2.image_height = 4;
  cl_mem img = clCreateImage(g_ctx, CL_MEM_READ_WRITE, &rgba8, &d2, NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  size_t origin[3] = {0, 0, 0}, region[3] = {4, 4, 1};
  unsigned char pix[64];
  for (int i = 0; i < 16; ++i) { pix[i * 4] = (unsigned char)(i * 16); pix[i * 4 + 1] = (unsigned char)(255 - i * 16); pix[i * 4 + 2] = (unsigned char)(i * 4); pix[i * 4 + 3] = 255; }
  CHECK_EQ(clEnqueueWriteImage(g_q, img, CL_TRUE, origin, region, 0, 0, pix, 0, NULL, NULL), CL_SUCCESS);
  size_t iw = 0;
  CHECK_EQ(clGetImageInfo(img, CL_IMAGE_WIDTH, sizeof iw, &iw, NULL), CL_SUCCESS);
  CHECK_EQ(iw, 4);
  cl_image_format gotfmt;
  CHECK_EQ(clGetImageInfo(img, CL_IMAGE_FORMAT, sizeof gotfmt, &gotfmt, NULL), CL_SUCCESS);
  CHECK_EQ(gotfmt.image_channel_order, CL_RGBA);
  CHECK_EQ(gotfmt.image_channel_data_type, CL_UNORM_INT8);
  cl_mem out = clCreateImage2D(g_ctx, CL_MEM_READ_WRITE, &rgba8, 4, 4, 0, NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  cl_kernel kcopy = make_kernel(p, "copy2d");
  CHECK_EQ(clSetKernelArg(kcopy, 0, sizeof img, &img), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(kcopy, 1, sizeof out, &out), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(kcopy, 2, sizeof nearest, &nearest), CL_SUCCESS);
  size_t gs2[2] = {4, 4};
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, kcopy, 2, NULL, gs2, NULL, 0, NULL, NULL), CL_SUCCESS);
  unsigned char rd[64];
  CHECK_EQ(clEnqueueReadImage(g_q, out, CL_TRUE, origin, region, 0, 0, rd, 0, NULL, NULL), CL_SUCCESS);
  CHECK(memcmp(pix, rd, sizeof pix) == 0);
  /* fill + copy + map */
  float fill[4] = {1.0f, 0.0f, 0.0f, 1.0f};
  CHECK_EQ(clEnqueueFillImage(g_q, out, fill, origin, region, 0, NULL, NULL), CL_SUCCESS);
  cl_mem img2 = clCreateImage2D(g_ctx, CL_MEM_READ_WRITE, &rgba8, 4, 4, 0, NULL, &err);
  CHECK_EQ(clEnqueueCopyImage(g_q, out, img2, origin, origin, region, 0, NULL, NULL), CL_SUCCESS);
  size_t rp = 0, sp = 0;
  unsigned char *mp = (unsigned char *)clEnqueueMapImage(g_q, img2, CL_TRUE, CL_MAP_READ, origin, region, &rp, &sp, 0, NULL, NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  CHECK(mp != NULL && rp == 16);
  CHECK(mp && mp[0] == 255 && mp[1] == 0 && mp[2] == 0 && mp[3] == 255);
  if (mp) CHECK_EQ(clEnqueueUnmapMemObject(g_q, img2, mp, 0, NULL, NULL), CL_SUCCESS);

  /* linear filtering on a float R image */
  cl_image_format rf = {CL_R, CL_FLOAT};
  memset(&d2, 0, sizeof d2);
  d2.image_type = CL_MEM_OBJECT_IMAGE2D; d2.image_width = 2; d2.image_height = 2;
  float vals[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  cl_mem fimg = clCreateImage(g_ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, &rf, &d2, vals, &err);
  CHECK_EQ(err, CL_SUCCESS);
  cl_mem ob = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, 4 * sizeof(float), NULL, &err);
  cl_kernel ks = make_kernel(p, "sample");
  CHECK_EQ(clSetKernelArg(ks, 0, sizeof fimg, &fimg), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(ks, 1, sizeof ob, &ob), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(ks, 2, sizeof linear, &linear), CL_SUCCESS);
  float at[2] = {0.5f, 0.5f};
  CHECK_EQ(clSetKernelArg(ks, 3, sizeof at, at), CL_SUCCESS);
  size_t gs1[1] = {1};
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, ks, 1, NULL, gs1, NULL, 0, NULL, NULL), CL_SUCCESS);
  float so[4] = {0, 0, 0, 0};
  CHECK_EQ(clEnqueueReadBuffer(g_q, ob, CL_TRUE, 0, sizeof so, so, 0, NULL, NULL), CL_SUCCESS);
  CHECK(fabsf(so[0] - 2.5f) < 1e-4f && fabsf(so[3] - 1.0f) < 1e-4f);
  /* mirrored repeat with negative coordinate */
  cl_sampler mr = clCreateSampler(g_ctx, CL_TRUE, CL_ADDRESS_MIRRORED_REPEAT, CL_FILTER_NEAREST, &err);
  at[0] = 1.25f; at[1] = 0.25f;
  CHECK_EQ(clSetKernelArg(ks, 2, sizeof mr, &mr), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(ks, 3, sizeof at, at), CL_SUCCESS);
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, ks, 1, NULL, gs1, NULL, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadBuffer(g_q, ob, CL_TRUE, 0, sizeof so, so, 0, NULL, NULL), CL_SUCCESS);
  CHECK(fabsf(so[0] - 2.0f) < 1e-4f);
  cl_kernel kloc = make_kernel(p, "localsamp");
  CHECK_EQ(clSetKernelArg(kloc, 0, sizeof fimg, &fimg), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(kloc, 1, sizeof ob, &ob), CL_SUCCESS);
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, kloc, 1, NULL, gs1, NULL, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadBuffer(g_q, ob, CL_TRUE, 0, sizeof so, so, 0, NULL, NULL), CL_SUCCESS);
  CHECK(fabsf(so[0] - 2.0f) < 1e-4f);

  /* unsigned integer image read_imageui */
  cl_image_format ru32 = {CL_RGBA, CL_UNSIGNED_INT32};
  cl_uint iv[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  cl_mem ii = clCreateImage2D(g_ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, &ru32, 2, 1, 0, iv, &err);
  CHECK_EQ(err, CL_SUCCESS);
  cl_uint iout[8] = {0};
  cl_mem ib = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof iout, NULL, &err);
  cl_kernel ki = make_kernel(p, "int2d");
  CHECK_EQ(clSetKernelArg(ki, 0, sizeof ii, &ii), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(ki, 1, sizeof ib, &ib), CL_SUCCESS);
  size_t gs_i[1] = {2};
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, ki, 1, NULL, gs_i, NULL, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadBuffer(g_q, ib, CL_TRUE, 0, sizeof iout, iout, 0, NULL, NULL), CL_SUCCESS);
  CHECK(iout[4] == 4 && iout[5] == 5 && iout[6] == 6 && iout[7] == 7);

  /* 3D image queries and sampling */
  cl_image_format bg16 = {CL_BGRA, CL_UNORM_INT16};
  cl_image_desc d3;
  memset(&d3, 0, sizeof d3);
  d3.image_type = CL_MEM_OBJECT_IMAGE3D; d3.image_width = 3; d3.image_height = 2; d3.image_depth = 2;
  cl_mem img3 = clCreateImage(g_ctx, CL_MEM_READ_WRITE, &bg16, &d3, NULL, &err);
  CHECK_EQ(err, CL_SUCCESS);
  cl_int di[8] = {0};
  cl_mem db = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof di, NULL, &err);
  cl_kernel kd = make_kernel(p, "dims");
  CHECK_EQ(clSetKernelArg(kd, 0, sizeof img3, &img3), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(kd, 1, sizeof db, &db), CL_SUCCESS);
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, kd, 1, NULL, gs1, NULL, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadBuffer(g_q, db, CL_TRUE, 0, sizeof di, di, 0, NULL, NULL), CL_SUCCESS);
  CHECK(di[0] == 3 && di[1] == 2 && di[2] == 2 && di[3] == 3 && di[4] == 2 && di[5] == CL_BGRA && di[6] == CL_UNORM_INT16);
  if (di[0] != 3 || di[5] != CL_BGRA) fprintf(stderr, "dims: %d %d %d %d %d %d %d\n", di[0], di[1], di[2], di[3], di[4], di[5], di[6]);
  unsigned short pix3[3 * 2 * 2 * 4] = {0};
  for (int i = 0; i < 3 * 2 * 2; ++i) { pix3[i * 4] = (unsigned short)(i * 100); pix3[i * 4 + 1] = 1000; pix3[i * 4 + 2] = 2000; pix3[i * 4 + 3] = 65535; }
  size_t o3[3] = {0, 0, 0}, r3[3] = {3, 2, 2};
  CHECK_EQ(clEnqueueWriteImage(g_q, img3, CL_TRUE, o3, r3, 0, 0, pix3, 0, NULL, NULL), CL_SUCCESS);
  float fout[4] = {0};
  cl_mem fb = clCreateBuffer(g_ctx, CL_MEM_WRITE_ONLY, sizeof fout, NULL, &err);
  cl_kernel kr3 = make_kernel(p, "read3d");
  CHECK_EQ(clSetKernelArg(kr3, 0, sizeof img3, &img3), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(kr3, 1, sizeof fb, &fb), CL_SUCCESS);
  CHECK_EQ(clSetKernelArg(kr3, 2, sizeof nearest, &nearest), CL_SUCCESS);
  CHECK_EQ(clEnqueueNDRangeKernel(g_q, kr3, 1, NULL, gs1, NULL, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadBuffer(g_q, fb, CL_TRUE, 0, sizeof fout, fout, 0, NULL, NULL), CL_SUCCESS);
  /* BGRA texel at (1,1,1) = index 11: red=2000/65535, green=1000/65535, blue=1100/65535, alpha=1 */
  /* BGRA texel at (1,1,1) = index 10: B=1000, G=1000, R=2000, A=65535 */
  CHECK(fabsf(fout[0] - 2000.0f / 65535.0f) < 1e-4f && fabsf(fout[1] - 1000.0f / 65535.0f) < 1e-4f && fabsf(fout[2] - 1000.0f / 65535.0f) < 1e-4f && fabsf(fout[3] - 1.0f) < 1e-4f);
  /* image <-> buffer copies */
  unsigned char bcopy[64] = {0};
  cl_mem bimg = clCreateBuffer(g_ctx, CL_MEM_READ_WRITE, sizeof bcopy, NULL, &err);
  CHECK_EQ(clEnqueueCopyImageToBuffer(g_q, img, bimg, origin, region, 0, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadBuffer(g_q, bimg, CL_TRUE, 0, sizeof bcopy, bcopy, 0, NULL, NULL), CL_SUCCESS);
  CHECK(memcmp(bcopy, pix, sizeof pix) == 0);
  CHECK_EQ(clEnqueueCopyBufferToImage(g_q, bimg, out, 0, origin, region, 0, NULL, NULL), CL_SUCCESS);
  CHECK_EQ(clEnqueueReadImage(g_q, out, CL_TRUE, origin, region, 0, 0, rd, 0, NULL, NULL), CL_SUCCESS);
  CHECK(memcmp(rd, pix, sizeof pix) == 0);

  clReleaseMemObject(bimg); clReleaseMemObject(fb); clReleaseMemObject(db); clReleaseMemObject(img3);
  clReleaseMemObject(ib); clReleaseMemObject(ii); clReleaseMemObject(ob); clReleaseMemObject(fimg);
  clReleaseMemObject(img2); clReleaseMemObject(out); clReleaseMemObject(img);
  clReleaseKernel(kr3); clReleaseKernel(kd); clReleaseKernel(ki); clReleaseKernel(kloc); clReleaseKernel(ks); clReleaseKernel(kcopy);
  clReleaseSampler(mr); clReleaseSampler(linear); clReleaseSampler(nearest);
  clReleaseProgram(p);
}

int main() {
  test_platform_device();
  if (g_failures == 0) {
    test_vector_add();
    test_scalar_args();
    test_local_barrier();
    test_atomics();
    test_helpers_math_vectors();
    test_global_offset();
    test_images_samplers();
  }
  if (g_q) clReleaseCommandQueue(g_q);
  if (g_ctx) clReleaseContext(g_ctx);
  printf("%s (%d failures)\n", g_failures ? "OPENCL HOST TEST FAILED" : "OPENCL HOST TEST PASSED", g_failures);
  return g_failures ? 1 : 0;
}
