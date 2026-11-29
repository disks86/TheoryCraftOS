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

/* The GPU scheduler (docs/GpuScheduling.md) from a program's side, on the real kernel (tests/d3d12_qemu.sh gpuschedtest):
 *  - the calls that set priorities: D3DKMTSet/GetProcessSchedulingPriorityClass, Direct3D 12's queue priorities, IDXGIDevice::SetGPUThreadPriority, Direct3D 9Ex's
 *    SetGPUThreadPriority;
 *  - sharing: this process draws as fast as it can, alone and then next to a second process (this program again, "hog") that never stops drawing on eight queues
 *    of its own, three pieces of work ahead on each. The GPU is shared between the two processes, not between the nine queues: this one keeps about half of what
 *    it had alone (a ninth, if queues took turns). A frame of little work, drawn every 16 ms next to the hog, waits for about one of the hog's pieces of work, not
 *    for all that the hog has queued;
 *  - classes: with the hog's class Idle this process has nearly all of the GPU again, with the hog's class High clearly less than its equal share;
 *  - slices: next to a process whose pieces of work are eight times as long, a light frame waits for a slice of a piece, not for a whole one. */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <d3d12.h>
#include <d3d11.h>
#include <d3d9.h>
#include <dxgi1_6.h>

static int checks, failed;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)
#define CHECK_HR(x) do { HRESULT hr_ = (x); ++checks; if (FAILED(hr_)) { ++failed; printf("FAILED line %d: %s = %08lx\n", __LINE__, #x, (unsigned long)hr_); } } while (0)

/* (d3dkmthk.h: D3DKMT_SCHEDULINGPRIORITYCLASS is IDLE 0, BELOW_NORMAL 1, NORMAL 2, ABOVE_NORMAL 3, HIGH 4, REALTIME 5) */
NTSTATUS WINAPI D3DKMTSetProcessSchedulingPriorityClass(HANDLE process, int priority_class);
NTSTATUS WINAPI D3DKMTGetProcessSchedulingPriorityClass(HANDLE process, int *priority_class);
#define STATUS_INVALID_PARAMETER_ ((NTSTATUS)0xC000000D)
#define STATUS_INVALID_HANDLE_ ((NTSTATUS)0xC0000008)

/* Whether this process has SeIncreaseBasePriorityPrivilege - an administrator's token does, a standard user's does not - and has it enabled now: what a
 * GLOBAL_REALTIME queue is given for. */
static int g_privileged;
static int enable_realtime_privilege(void) {
  HANDLE token = NULL;
  TOKEN_PRIVILEGES tp;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return 0;
  memset(&tp, 0, sizeof tp);
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  int held = 0;
  if (LookupPrivilegeValueW(NULL, L"SeIncreaseBasePriorityPrivilege", &tp.Privileges[0].Luid)) {
    SetLastError(0);
    held = AdjustTokenPrivileges(token, FALSE, &tp, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
  }
  CloseHandle(token);
  return held;
}

/* A queue with all it needs to draw: a list, a fence and a target to clear. */
typedef struct Gpu {
  ID3D12CommandQueue *queue;
  ID3D12CommandAllocator *allocator;
  ID3D12GraphicsCommandList *list;
  ID3D12Fence *fence;
  UINT64 value;
  ID3D12Resource *target;
  ID3D12DescriptorHeap *heap;
  D3D12_CPU_DESCRIPTOR_HANDLE view;
} Gpu;

static BOOL gpu_open(Gpu *g, ID3D12Device *dev, D3D12_COMMAND_QUEUE_PRIORITY priority) {
  memset(g, 0, sizeof *g);
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, priority, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  if (FAILED(ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void **)&g->queue))) return FALSE;
  if (FAILED(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&g->allocator))) return FALSE;
  if (FAILED(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, g->allocator, NULL, &IID_ID3D12GraphicsCommandList, (void **)&g->list))) return FALSE;
  ID3D12GraphicsCommandList_Close(g->list);
  if (FAILED(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&g->fence))) return FALSE;
  D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
  D3D12_RESOURCE_DESC rd = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 256, 256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
  if (FAILED(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource, (void **)&g->target))) return FALSE;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  if (FAILED(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&g->heap))) return FALSE;
  g->view = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(g->heap);
  ID3D12Device_CreateRenderTargetView(dev, g->target, NULL, g->view);
  return TRUE;
}

static void gpu_close(Gpu *g) {
  if (g->heap) ID3D12DescriptorHeap_Release(g->heap);
  if (g->target) ID3D12Resource_Release(g->target);
  if (g->fence) ID3D12Fence_Release(g->fence);
  if (g->list) ID3D12GraphicsCommandList_Release(g->list);
  if (g->allocator) ID3D12CommandAllocator_Release(g->allocator);
  if (g->queue) ID3D12CommandQueue_Release(g->queue);
  memset(g, 0, sizeof *g);
}

/* Hands over one piece of work - a list of `clears` clears, recorded with `allocator` and `list` - and a signal of the queue's fence after it. */
static BOOL submit_piece(Gpu *g, ID3D12CommandAllocator *allocator, ID3D12GraphicsCommandList *list, UINT clears) {
  if (FAILED(ID3D12CommandAllocator_Reset(allocator)) || FAILED(ID3D12GraphicsCommandList_Reset(list, allocator, NULL))) return FALSE;
  for (UINT i = 0; i < clears; ++i) {
    const float colour[4] = {(float)(i & 3) / 3.0f, 0.25f, 0.5f, 1.0f};
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, g->view, colour, 0, NULL);
  }
  if (FAILED(ID3D12GraphicsCommandList_Close(list))) return FALSE;
  ID3D12CommandList *lists[1] = {(ID3D12CommandList *)list};
  ID3D12CommandQueue_ExecuteCommandLists(g->queue, 1, lists);
  ++g->value;
  return SUCCEEDED(ID3D12CommandQueue_Signal(g->queue, g->fence, g->value));
}

/* One piece of work, run and waited for. */
static BOOL piece(Gpu *g, UINT clears) {
  return submit_piece(g, g->allocator, g->list, clears) && SUCCEEDED(ID3D12Fence_SetEventOnCompletion(g->fence, g->value, NULL));
}

static double now_ms(void) {
  static LARGE_INTEGER frequency;
  LARGE_INTEGER t;
  if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1000.0 / (double)frequency.QuadPart;
}

/* Pieces of `clears` clears done one after another for `ms`: how many in a second. */
static double rate(Gpu *g, UINT clears, double ms) {
  const double start = now_ms();
  UINT done = 0;
  double end = start;
  while (end - start < ms) {
    if (!piece(g, clears)) return 0;
    ++done;
    end = now_ms();
  }
  return done * 1000.0 / (end - start);
}

/* --- The second process: `queues` queues, each drawing pieces of `clears` clears for ever from a thread of its own, and each with three pieces handed over at
 * any time (as a program that queues frames ahead has): every one of its queues always has work waiting. --------------------------------------------------- */

#define HOG_AHEAD 3
typedef struct HogThread {
  Gpu gpu;
  ID3D12CommandAllocator *allocators[HOG_AHEAD];
  ID3D12GraphicsCommandList *lists[HOG_AHEAD];
  UINT clears;
  LONG *pieces;
} HogThread;

static DWORD WINAPI hog_thread(void *argument) {
  HogThread *t = argument;
  for (;;) {
    /* (the piece that used this allocator and list last is done before they are used again) */
    const UINT slot = (UINT)(t->gpu.value % HOG_AHEAD);
    if (t->gpu.value >= HOG_AHEAD && FAILED(ID3D12Fence_SetEventOnCompletion(t->gpu.fence, t->gpu.value - (HOG_AHEAD - 1), NULL))) return 1;
    if (!submit_piece(&t->gpu, t->allocators[slot], t->lists[slot], t->clears)) return 1;
    InterlockedIncrement(t->pieces);
  }
}

static int hog(UINT clears, UINT queues, HANDLE ready) {
  static HogThread threads[16];
  static LONG pieces;
  ID3D12Device *dev = NULL;
  if (queues > 16 || FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev))) return 2;
  for (UINT i = 0; i < queues; ++i) {
    if (!gpu_open(&threads[i].gpu, dev, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL)) return 3;
    threads[i].allocators[0] = threads[i].gpu.allocator;
    threads[i].lists[0] = threads[i].gpu.list;
    for (UINT k = 1; k < HOG_AHEAD; ++k) {
      if (FAILED(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&threads[i].allocators[k]))) return 3;
      if (FAILED(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, threads[i].allocators[k], NULL, &IID_ID3D12GraphicsCommandList, (void **)&threads[i].lists[k]))) return 3;
      ID3D12GraphicsCommandList_Close(threads[i].lists[k]);
    }
    threads[i].clears = clears;
    threads[i].pieces = &pieces;
    if (!CreateThread(NULL, 0, hog_thread, &threads[i], 0, NULL)) return 4;
  }
  while (pieces < (LONG)queues * (HOG_AHEAD + 2)) Sleep(5);      /* (every queue is at work) */
  SetEvent(ready);
  Sleep(INFINITE);      /* (the first process ends this one) */
  return 0;
}

/* --- The calls that set priorities ------------------------------------------------------------------------------------------------------------------------------ */

static void test_process_class(void) {
  int c = -1;
  CHECK(D3DKMTGetProcessSchedulingPriorityClass(GetCurrentProcess(), &c) == 0 && c == 2);      /* NORMAL */
  for (int value = 0; value <= 5; ++value) {
    CHECK(D3DKMTSetProcessSchedulingPriorityClass(GetCurrentProcess(), value) == 0);
    c = -1;
    CHECK(D3DKMTGetProcessSchedulingPriorityClass(GetCurrentProcess(), &c) == 0 && c == value);
  }
  CHECK(D3DKMTSetProcessSchedulingPriorityClass(GetCurrentProcess(), 6) == STATUS_INVALID_PARAMETER_);
  CHECK(D3DKMTSetProcessSchedulingPriorityClass(GetCurrentProcess(), -1) == STATUS_INVALID_PARAMETER_);
  CHECK(D3DKMTGetProcessSchedulingPriorityClass(GetCurrentProcess(), &c) == 0 && c == 5);       /* (a refused call changed nothing) */
  CHECK(D3DKMTSetProcessSchedulingPriorityClass(GetCurrentProcess(), 2) == 0);
  CHECK(D3DKMTGetProcessSchedulingPriorityClass(GetCurrentProcess(), NULL) == STATUS_INVALID_PARAMETER_);
  CHECK(D3DKMTSetProcessSchedulingPriorityClass((HANDLE)(UINT_PTR)0x7ff4, 2) == STATUS_INVALID_HANDLE_);
  CHECK(D3DKMTGetProcessSchedulingPriorityClass((HANDLE)(UINT_PTR)0x7ff4, &c) == STATUS_INVALID_HANDLE_);
}

static void test_queue_priorities(ID3D12Device *dev) {
  D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY p = {D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, FALSE};
  CHECK_HR(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &p, sizeof p));
  CHECK(p.PriorityForTypeIsSupported);
  p.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
  p.PriorityForTypeIsSupported = FALSE;
  CHECK_HR(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &p, sizeof p));
  CHECK(p.PriorityForTypeIsSupported);
  p.CommandListType = D3D12_COMMAND_LIST_TYPE_COMPUTE;
  p.PriorityForTypeIsSupported = FALSE;
  CHECK_HR(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &p, sizeof p));
  CHECK(p.PriorityForTypeIsSupported);
  p.CommandListType = D3D12_COMMAND_LIST_TYPE_DIRECT;
  p.Priority = D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME;
  p.PriorityForTypeIsSupported = FALSE;
  CHECK_HR(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &p, sizeof p));
  CHECK(p.PriorityForTypeIsSupported);      /* (the device has it; whether this process may have one is decided when the queue is made) */
  p.Priority = (D3D12_COMMAND_QUEUE_PRIORITY)7;
  p.PriorityForTypeIsSupported = TRUE;
  CHECK_HR(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &p, sizeof p));
  CHECK(!p.PriorityForTypeIsSupported);
  p.CommandListType = D3D12_COMMAND_LIST_TYPE_BUNDLE;
  p.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
  p.PriorityForTypeIsSupported = TRUE;
  CHECK_HR(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &p, sizeof p));
  CHECK(!p.PriorityForTypeIsSupported);
  /* A high priority queue is made and works; one of a priority that is not supported is refused, not made at a lower one. */
  Gpu high;
  CHECK(gpu_open(&high, dev, D3D12_COMMAND_QUEUE_PRIORITY_HIGH));
  if (high.queue) {
    D3D12_COMMAND_QUEUE_DESC d = ID3D12CommandQueue_GetDesc(high.queue);
    CHECK(d.Priority == D3D12_COMMAND_QUEUE_PRIORITY_HIGH);
    CHECK(piece(&high, 4) && ID3D12Fence_GetCompletedValue(high.fence) == 1);
  }
  gpu_close(&high);
  /* A GLOBAL_REALTIME queue: made for a process that has SeIncreaseBasePriorityPrivilege enabled, refused otherwise - never made at a lower priority. */
  ID3D12CommandQueue *queue = NULL;
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  if (g_privileged) {
    Gpu realtime;
    CHECK(gpu_open(&realtime, dev, D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME));
    if (realtime.queue) {
      D3D12_COMMAND_QUEUE_DESC d = ID3D12CommandQueue_GetDesc(realtime.queue);
      CHECK(d.Priority == D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME);
      CHECK(piece(&realtime, 4) && ID3D12Fence_GetCompletedValue(realtime.fence) == 1);
    }
    gpu_close(&realtime);
  } else {
    CHECK(ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void **)&queue) == E_INVALIDARG && !queue);
  }
  qd.Priority = 7;
  CHECK(ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void **)&queue) == E_INVALIDARG && !queue);
}

static void test_thread_priorities(void) {
  /* Direct3D 11's device as a DXGI device. */
  ID3D11Device *dev11 = NULL;
  CHECK_HR(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev11, NULL, NULL));
  if (dev11) {
    IDXGIDevice *dxgi = NULL;
    CHECK_HR(ID3D11Device_QueryInterface(dev11, &IID_IDXGIDevice, (void **)&dxgi));
    if (dxgi) {
      INT priority = 99;
      CHECK_HR(IDXGIDevice_GetGPUThreadPriority(dxgi, &priority));
      CHECK(priority == 0);
      CHECK_HR(IDXGIDevice_SetGPUThreadPriority(dxgi, 7));
      CHECK_HR(IDXGIDevice_GetGPUThreadPriority(dxgi, &priority));
      CHECK(priority == 7);
      CHECK_HR(IDXGIDevice_SetGPUThreadPriority(dxgi, -7));
      CHECK(IDXGIDevice_SetGPUThreadPriority(dxgi, 8) == E_INVALIDARG && IDXGIDevice_SetGPUThreadPriority(dxgi, -8) == E_INVALIDARG);
      CHECK_HR(IDXGIDevice_GetGPUThreadPriority(dxgi, &priority));
      CHECK(priority == -7);
      CHECK(IDXGIDevice_GetGPUThreadPriority(dxgi, NULL) == E_POINTER);
      CHECK_HR(IDXGIDevice_SetGPUThreadPriority(dxgi, 0));
      IDXGIDevice_Release(dxgi);
    }
    ID3D11Device_Release(dev11);
  }
  /* Direct3D 9Ex. */
  IDirect3D9Ex *d3d9 = NULL;
  CHECK_HR(Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d9));
  if (d3d9) {
    HWND window = CreateWindowExA(0, "STATIC", "gpuschedtest", WS_OVERLAPPED, 0, 0, 64, 64, NULL, NULL, NULL, NULL);
    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof pp);
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferWidth = 64, pp.BackBufferHeight = 64, pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.hDeviceWindow = window;
    IDirect3DDevice9Ex *dev9 = NULL;
    CHECK_HR(IDirect3D9Ex_CreateDeviceEx(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, NULL, &dev9));
    if (dev9) {
      INT priority = 99;
      CHECK_HR(IDirect3DDevice9Ex_GetGPUThreadPriority(dev9, &priority));
      CHECK(priority == 0);
      CHECK_HR(IDirect3DDevice9Ex_SetGPUThreadPriority(dev9, 5));
      CHECK_HR(IDirect3DDevice9Ex_GetGPUThreadPriority(dev9, &priority));
      CHECK(priority == 5);
      CHECK(IDirect3DDevice9Ex_SetGPUThreadPriority(dev9, 8) == D3DERR_INVALIDCALL && IDirect3DDevice9Ex_SetGPUThreadPriority(dev9, -8) == D3DERR_INVALIDCALL);
      CHECK(IDirect3DDevice9Ex_GetGPUThreadPriority(dev9, NULL) == D3DERR_INVALIDCALL);
      CHECK_HR(IDirect3DDevice9Ex_GetGPUThreadPriority(dev9, &priority));
      CHECK(priority == 5);
      IDirect3DDevice9Ex_Release(dev9);
    }
    if (window) DestroyWindow(window);
    IDirect3D9Ex_Release(d3d9);
  }
}

/* --- Sharing ----------------------------------------------------------------------------------------------------------------------------------------------------- */

static int compare_doubles(const void *a, const void *b) {
  const double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

/* Frames of one clear, one every 16 ms for `ms`: the middle and the 90th percentile of the time from handing a frame over to its end. */
static void frame_latency(Gpu *g, double ms, double *median, double *p90) {
  static double times[512];
  UINT n = 0;
  const double start = now_ms();
  while (now_ms() - start < ms && n < 512) {
    const double t = now_ms();
    if (!piece(g, 1)) break;
    times[n++] = now_ms() - t;
    Sleep(16);
  }
  qsort(times, n, sizeof times[0], compare_doubles);
  *median = n ? times[n / 2] : 1e9;
  *p90 = n ? times[n * 9 / 10] : 1e9;
}

static void test_sharing(ID3D12Device *dev) {
  Gpu gpu;
  CHECK(gpu_open(&gpu, dev, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL));
  if (!gpu.queue) return;
  /* A piece of work of about 4 ms. */
  UINT clears = 32;
  double piece_ms = 0;
  for (;;) {
    piece(&gpu, clears);
    const double t = now_ms();
    for (int i = 0; i < 4; ++i) piece(&gpu, clears);
    piece_ms = (now_ms() - t) / 4;
    if (piece_ms >= 4.0 || clears >= 16384) break;
    clears *= 2;
  }
  const double alone = rate(&gpu, clears, 3000);
  double light_alone = 0, light_alone_p90 = 0;
  frame_latency(&gpu, 1500, &light_alone, &light_alone_p90);
  printf("gpuschedtest: a piece is %u clears, %.2f ms; alone %.1f pieces a second, a light frame %.2f ms (90%%: %.2f)\n", clears, piece_ms, alone, light_alone, light_alone_p90);
  CHECK(alone > 0);

  /* The second process: eight queues that never stop. */
  SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
  HANDLE ready = CreateEventW(&inherit, TRUE, FALSE, NULL);
  WCHAR self[MAX_PATH], line[MAX_PATH + 96];
  GetModuleFileNameW(NULL, self, MAX_PATH);
  swprintf(line, MAX_PATH + 96, L"\"%ls\" hog %u 8 %llu", self, clears, (unsigned long long)(UINT_PTR)ready);
  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof si);
  si.cb = sizeof si;
  const BOOL started = CreateProcessW(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
  CHECK(started);
  if (!started) {
    gpu_close(&gpu);
    return;
  }
  CHECK(WaitForSingleObject(ready, 60000) == WAIT_OBJECT_0);

  const double shared = rate(&gpu, clears, 4000);
  double light = 0, light_p90 = 0;
  frame_latency(&gpu, 3000, &light, &light_p90);
  printf("gpuschedtest: next to a process drawing on 8 queues: %.1f pieces a second (%.0f%% of alone), a light frame %.2f ms (90%%: %.2f)\n", shared, shared * 100 / alone, light, light_p90);
  /* Half each, less what two processes cost each other; a ninth if the nine queues took turns. */
  CHECK(shared >= alone * 0.30);
  /* A light frame goes as soon as the hog's piece in progress is done: about one piece, where turns between the queues would make it eight. */
  CHECK(light <= light_alone + piece_ms * 3.5);

  /* A GLOBAL_REALTIME queue (a privileged process only): its work is picked before the other process's. How many pieces a second that makes here is no more
   * than a normal queue's, though: next to a process that hands over streams from eight threads, both wait most for the Direct3D layer's lock, where callers
   * go in the order they came (docs/GpuScheduling.md, "Not done"). What the queue is for shows below, in how long a frame waits behind long pieces. */
  if (g_privileged) {
    Gpu realtime;
    CHECK(gpu_open(&realtime, dev, D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME));
    if (realtime.queue) {
      const double beside = rate(&realtime, clears, 4000);
      printf("gpuschedtest: a GLOBAL_REALTIME queue next to it: %.1f pieces a second (%.0f%% of alone)\n", beside, beside * 100 / alone);
      CHECK(beside >= shared * 0.85);
    }
    gpu_close(&realtime);
  }

  /* The hog's class Idle: nearly everything again. High: clearly less than the equal share. */
  int c = -1;
  CHECK(D3DKMTSetProcessSchedulingPriorityClass(pi.hProcess, 0) == 0);
  CHECK(D3DKMTGetProcessSchedulingPriorityClass(pi.hProcess, &c) == 0 && c == 0);
  CHECK(D3DKMTGetProcessSchedulingPriorityClass(GetCurrentProcess(), &c) == 0 && c == 2);
  const double beside_idle = rate(&gpu, clears, 4000);
  CHECK(D3DKMTSetProcessSchedulingPriorityClass(pi.hProcess, 4) == 0);
  const double beside_high = rate(&gpu, clears, 4000);
  CHECK(D3DKMTSetProcessSchedulingPriorityClass(pi.hProcess, 2) == 0);
  printf("gpuschedtest: the other process Idle: %.1f pieces a second (%.0f%% of alone); High: %.1f (%.0f%%)\n", beside_idle, beside_idle * 100 / alone, beside_high, beside_high * 100 / alone);
  CHECK(beside_idle >= alone * 0.60 && beside_idle > shared * 1.2);
  CHECK(beside_high <= shared * 0.80 && beside_high > 0);

  TerminateProcess(pi.hProcess, 0);
  CHECK(WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  const double after = rate(&gpu, clears, 2000);
  printf("gpuschedtest: alone again: %.1f pieces a second\n", after);
  CHECK(after >= alone * 0.70);

  /* Long pieces: a process whose every piece of work is eight times as long (one queue). A piece is one command stream of many passes, and the kernel runs a
   * long stream in slices when somebody is waiting: a light frame waits for a slice of it, not for the whole piece. */
  ResetEvent(ready);
  swprintf(line, MAX_PATH + 96, L"\"%ls\" hog %u 1 %llu", self, clears * 8, (unsigned long long)(UINT_PTR)ready);
  memset(&si, 0, sizeof si);
  si.cb = sizeof si;
  const BOOL long_started = CreateProcessW(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
  CHECK(long_started);
  if (long_started) {
    CHECK(WaitForSingleObject(ready, 60000) == WAIT_OBJECT_0);
    double beside_long = 0, beside_long_p90 = 0;
    frame_latency(&gpu, 4000, &beside_long, &beside_long_p90);
    printf("gpuschedtest: next to a process whose pieces take %.0f ms: a light frame %.2f ms (90%%: %.2f)\n", piece_ms * 8, beside_long, beside_long_p90);
    CHECK(beside_long <= light_alone + piece_ms * 8 * 0.5);
    /* The same frames on a GLOBAL_REALTIME queue. They are picked first, but what a frame waits for here is the slice of the other process's stream that is
     * running when it comes, and the device's round trip that ends the slice: the same wait as for a normal queue (measured, and only checked not to be worse). */
    if (g_privileged) {
      Gpu realtime;
      CHECK(gpu_open(&realtime, dev, D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME));
      if (realtime.queue) {
        double rt = 0, rt_p90 = 0;
        frame_latency(&realtime, 4000, &rt, &rt_p90);
        printf("gpuschedtest: ... on a GLOBAL_REALTIME queue: a light frame %.2f ms (90%%: %.2f)\n", rt, rt_p90);
        CHECK(rt <= beside_long * 1.5 + 2.0);
      }
      gpu_close(&realtime);
    }
    TerminateProcess(pi.hProcess, 0);
    CHECK(WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  CloseHandle(ready);
  gpu_close(&gpu);
}

int main(int argc, char **argv) {
  if (argc == 5 && strcmp(argv[1], "hog") == 0)
    return hog((UINT)strtoul(argv[2], NULL, 10), (UINT)strtoul(argv[3], NULL, 10), (HANDLE)(UINT_PTR)_strtoui64(argv[4], NULL, 10));
  IDXGIFactory4 *factory = NULL;
  IDXGIAdapter1 *adapter = NULL;
  CHECK_HR(CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&factory));
  if (factory) CHECK_HR(IDXGIFactory4_EnumAdapters1(factory, 0, &adapter));
  if (adapter) {
    DXGI_ADAPTER_DESC1 d;
    CHECK_HR(IDXGIAdapter1_GetDesc1(adapter, &d));
    printf("adapter: %ls (flags %x)\n", d.Description, (unsigned)d.Flags);
    printf("device: %s\n", (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ? "software (the CPU renderer)" : "hardware");
  }
  ID3D12Device *dev = NULL;
  CHECK_HR(D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev));
  if (!dev) {
    printf("gpuschedtest: %d checks, %d failed\n", checks, failed + 1);
    return 1;
  }
  g_privileged = enable_realtime_privilege();
  printf("gpuschedtest: SeIncreaseBasePriorityPrivilege %s\n", g_privileged ? "enabled" : "not held");
  test_process_class();
  test_queue_priorities(dev);
  test_thread_priorities();
  test_sharing(dev);
  ID3D12Device_Release(dev);
  if (adapter) IDXGIAdapter1_Release(adapter);
  if (factory) IDXGIFactory4_Release(factory);
  printf("gpuschedtest: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
