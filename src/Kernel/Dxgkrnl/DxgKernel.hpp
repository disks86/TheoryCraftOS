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

// The services of the kernel-mode Direct3D driver (dxgkrnl): what the D3DKMT* thunks of gdi32.dll / win32u.dll reach through system calls (NtGdiDdDDI*). Each method is the
// counterpart of the D3DKMT function it is named after, with the calling process passed explicitly (the system-call layer knows who is calling), and returns an NTSTATUS.
//
//   D3DKMTEnumAdapters2 / OpenAdapterFromLuid     enum_adapters / open_adapter_from_luid, open_adapter_from_index
//   D3DKMTQueryAdapterInfo                        query_adapter_caps, query_video_memory_info
//   D3DKMTCreateDevice / DestroyDevice            create_device / destroy_device;  D3DKMTGetDeviceState: get_device_state
//   D3DKMTCreateContext / DestroyContext          create_context / destroy_context
//   D3DKMTCreateAllocation / DestroyAllocation    create_allocation / destroy_allocation, query_allocation
//   D3DKMTShareObjects / OpenResource             share_allocation / open_shared_allocation / close_share
//   (Linux dmabuf: /dev/dxg's export / import)    export_allocation / import_allocation, and the kernel's own reading of an export: read_export, acquire_export_image
//   D3DKMTLock / Unlock                           lock / unlock
//   D3DKMTMakeResident / Evict / Trim             make_resident / evict / trim
//   D3DKMTCreateSynchronizationObject2 and co.    create_sync / destroy_sync, signal_sync_cpu, wait_sync_cpu, signal_sync_gpu, wait_sync_gpu
//   D3DKMTRender / Present                        render / present
//   D3DKMTEscape                                  escape (the private driver data: shaders and pipelines)
//   D3DKMTGetDisplayModeList / SetDisplayMode     display_mode_count / display_mode / set_display_mode
//
// All calls are safe from any thread (one lock). Nothing blocks except wait_sync_cpu with a timeout, and that only when a wait hook is set.
#pragma once
#include "Kernel/Dxgkrnl/Adapter.hpp"
#include "Kernel/Dxgkrnl/HandleTable.hpp"
#include "Kernel/Dxgkrnl/SchedulerLock.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Queue.hpp"

namespace dxgk {

// How wait_sync_cpu sleeps. wait() is called with the kernel lock released and returns when wake() was called or the time (nanoseconds) has passed - it may return early.
// Who runs queued work (Kernel::pump) when render, present and the queued fence operations do not run it themselves (Kernel::set_work_signal): told each time
// work is queued, from inside the kernel's lock or (a call handed over without it: Kernel::render) from the caller's thread with no lock held - it must not
// call back into the kernel there, only wake whoever pumps.
class IWorkSignal {
 public:
  virtual void work_queued() = 0;

 protected:
  IWorkSignal() = default;
  ~IWorkSignal() = default;
};

class IWaitHook {
 public:
  virtual void wait(uint64_t timeout_ns) = 0;
  virtual void wake() = 0;
  virtual uint64_t now_ns() = 0;

 protected:
  IWaitHook() = default;
  ~IWaitHook() = default;
};


// The private driver data of D3DKMTEscape, all little-endian 32-bit words (the user-mode driver and the kernel agree on it; the kernel checks everything):
//   request:  op, then the operation's words        reply (to the buffer given): the words listed
//   CreateShader     kind (| constant base << 8, Dxbc only), stage, code_bytes, code (padded to a word)   reply: handle
//                    [, kShaderBoundConstantsTag, mask]   (after the code, Dxbc only: the bound constant buffers, ShaderDesc::bound_constant_buffers - bit n cb<n>, n below 14, not 0;
//                    the adapter's kFeature3BoundConstantBuffers)
//   CreatePipeline   vertex_shader, fragment_shader, vertex_stride, attribute_count, varying_count, texture_count, cull (| kCullConservative), front_face, flags (1 depth test, 2 depth write,
//                    4 blend), then per attribute (4 of them): location, format, offset; then stencil: enable, compare, fail_op, depth_fail_op, pass_op, masks (compare,
//                    write, reference: one word each)                                                                                       reply: handle
//                    (optionally, after that: depth_compare, blend custom, enable, source colour, destination colour, source alpha, destination alpha factors, colour op, alpha op,
//                    write mask, per-instance bits of the attributes, then the number of colour outputs, then for independent blending a flag and the nine words
//                    (custom, enable, four factors, two ops, write mask) of the blend state of each of targets 1 .. 3, then multisample, then the geometry shader (0: none), then the hull and domain shaders (0: none) - one word each; then stream output: the number of entries, and for more than none the rasterized stream (-1: none), the strides of the four
//                    buffers and for each entry two words: stream | output << 8 | start component << 16 | component count << 24, and the buffer)
//                    then, if the pipeline has more than four vertex attributes, a vertex buffer other than 0 or a fifth to eighth colour target with independent blending: the number of attributes beyond the fourth, for
//                    each three words (location, format | slot << 8, offset), the per-instance bits of those (bit n: the (4 + n)th attribute), the slots of the first four attributes (four bits each), the number
//                    of further vertex buffer strides (slots 1 ..), then those strides, then the number of further blend states and nine words (as above) for each, of targets 4 ...)
//                    (and after the constant blend colour, tagged parts in any order, each at most once - a tag, the count of the words after it, the words -: the rasterizer state
//                    'RST1', the step rates 'STP1', the line mode 'LIN1', the forced sample count 'FSC1' and OpenGL's rasterizer state 'GLR1' - provoking vertex, sized points and their
//                    sprite coordinates' origin, the back faces' fill mode -: DxgTypes.hpp kPipelineRasterTag ...)
//   DestroyShader / DestroyPipeline   handle
//   CreateComputePipeline   shader (a Compute stage shader)                                                                           reply: handle
//   Direct3D 12 objects (D3d12.hpp), what d3d12.dll makes its root signatures, descriptor heaps and tiled resources of:
//   CreateRootSignature     byte_count, the serialized root signature (padded to a word)                                               reply: handle
//   DestroyRootSignature / DestroyDescriptorHeap   handle
//   CreateDescriptorHeap    type (0 views, 1 samplers), count                                                                          reply: handle
//   WriteDescriptors        heap, count, then per descriptor 14 words: index, kind (a DescriptorKind: 0 clear, 1 SRV, 2 UAV, 3 CBV, 4 sampler, 5 UAV of a texture), allocation handle, offset (lo, hi),
//                           size (lo, hi), and the sampler: filter, address_u, address_v, mip_filter, lod_bias (float), min_lod, max_lod. A UAV of a texture has its level in the offset's low word,
//                           its first layer in the high word, its layer count in the size's low word and the format of the view in the high word (a Format: 0 the allocation's own,
//                           another wide format of the same pixel size for a wide allocation); its sampler words are zeros. A shader resource view of a texture has its view in the
//                           offset words (graphics::kFeature2MipmappedLayers): the first level in bits 0-15 and the count of levels in 16-31 of the low word, the first layer and the count
//                           of layers likewise in the high word (counts of 0: to the last; all zeros: the whole texture), and in its lod_bias word the plane of a depth buffer it reads
//                           (0 the depth, 1 the stencil of a D24S8 one: DescriptorDesc::stencil). A sampler's offset low word is its comparison (a graphics::CompareOp). A view of a
//                           buffer's lod_bias word is its element format (typed views), min_lod and max_lod an unordered access view's counter buffer and the word's offset
//   CopyDescriptors         destination heap, destination index, source heap, source index, count
//   UpdateTileMappings      reserved allocation, first tile, heap (0: unmap), heap offset (lo, hi), tile count
//   QueryStreamOutput       allocation handle (a stream output buffer)                                                                 reply: how far stream output got in it (an offset, lo, hi)
//   QuerySync               sync object handle                                                                                        reply: the value (lo, hi) - a fence's counter (D3D12's GetCompletedValue), a semaphore's count
// The CreatePipeline cull word: the CullMode (0 none, 1 back, 2 front), with this bit for conservative rasterization (PipelineDesc::conservative).
constexpr uint32_t kCullConservative = 0x100;

enum class EscapeOp : uint32_t {
  CreateShader = 1, CreatePipeline = 2, DestroyShader = 3, DestroyPipeline = 4, CreateComputePipeline = 5,
  CreateRootSignature = 6, DestroyRootSignature = 7, CreateDescriptorHeap = 8, DestroyDescriptorHeap = 9, WriteDescriptors = 10, CopyDescriptors = 11, UpdateTileMappings = 12, QuerySync = 13, QueryStreamOutput = 14,
  // Video decoding: CreateVideoDecoder (profile, width, height, surfaces, surface_format -> handle), DestroyVideoDecoder (handle), QueryVideoDecodeSupport (profile,
  // surface_format, width, height -> 1 or 0); surface_format is VideoDecoderDesc's (0 NV12 and 1 P010, as the ten_bit word that was there before)
  CreateVideoDecoder = 15, DestroyVideoDecoder = 16, QueryVideoDecodeSupport = 17,
  // SetMirror (mirror, mode, channels, count, count source allocations [, count subresources: level | layer << 16]): VidMm::set_mirror - the mirror shows the sources (count 0: no
  // longer a mirror), each a subresource of it when the words follow (graphics::kFeature2MipmappedLayers), else level 0 of a 2D one
  SetMirror = 18,
  // WriteBuffers (count, then count times: allocation, offset lo, hi, size; then each one's bytes, padded to a word): write_buffers - bytes the CPU wrote into
  // buffers, given at once for a submission's upload buffers (d3d12.dll: what was a lock, a copy and an unlock for each)
  WriteBuffers = 19,
  // ReadBuffers (count, then count times: allocation, offset lo, hi, size) -> each one's bytes, padded to a word: read_buffers - a program reading back the part of
  // a buffer it needs (d3d12.dll's Map of a readback buffer with a range: what was a lock of the whole of it)
  ReadBuffers = 20,
  // SetContextRealtime (context, on): set_context_realtime - the context's work goes before every other process's. win32k lets it through with `on` only for
  // a Windows process whose token has SeIncreaseBasePriorityPrivilege enabled (STATUS_PRIVILEGE_NOT_HELD otherwise).
  SetContextRealtime = 21,
};

// A render target lent to a compositor that draws on the same device (Kernel::acquire_image).
struct AcquiredImage {
  graphics::IGraphicsDevice* device = nullptr;
  graphics::IImage* image = nullptr;
};

// An image handed out of its process as a descriptor (a Linux dmabuf: /dev/dxg's export, Process/DxgBufferFile.hpp). It holds the allocation on its own - the
// allocation stays alive while the export does, after the process destroyed its handle or exited - and any process can import it (import_allocation), or the
// kernel read it in place (a compositor: read_export, acquire_export_image). Made only by export_allocation; shared with SharedPointer. Every export must be gone
// before its kernel (the system's lives as long as the system; a test drops its descriptors first). Dropping the last use takes the kernel's lock, so it must
// not happen while the caller holds it (nothing outside the kernel does).
class ExportedAllocation;
// What an export is: fixed when it is made.
struct ExportInfo {
  AllocationDesc desc;
  uint32_t pitch = 0;      // bytes per row
  uint64_t bytes = 0;      // its system-memory backing
  uint32_t adapter = 0;    // the adapter's number
  bool image = false;      // made by export_allocation (a plain image the dmabuf readers take), not export_shared_allocation
};
const ExportInfo& export_info(const ExportedAllocation& exported);
// Copies the image of an export to `bytes`, or `bytes` to it (`to_image`): the first bytes of its memory (rows `pitch` apart), as many as both have. The work
// queued on it is done first; false while some waits for a fence, or when the image cannot be read. (The CPU's copy of a mapped dmabuf, Process/DxgBufferFile.hpp:
// what process::set_dxg_buffer_copier is given.)
bool copy_export(ExportedAllocation& exported, ByteView bytes, bool to_image);
// Whether the GPU is done with an export's image (no work queued on it is left): what it holds can be read now.
bool export_idle(ExportedAllocation& exported);

// A fence handed out of its process as a descriptor (a Linux DRM sync object's timeline: /dev/dxg's TCOS_DXG_IOCTL_EXPORT_SYNC, what a Wayland client passes in
// wp_linux_drm_syncobj_manager_v1.import_timeline). It holds the fence on its own, any process can import it, and the kernel can read and raise its value
// (a compositor waits for an acquire point and signals a release point). Only fences (their value never goes down). The same lifetime rules as an
// ExportedAllocation: gone before the kernel, never dropped by someone holding the kernel's lock.
class ExportedSync;
struct HeapRec;
// The fence's value now.
uint64_t exported_sync_value(ExportedSync& exported);
// Raises the fence to `point` (nothing when it is there already) and lets the work and waits that were held for it go on.
void signal_exported_sync(ExportedSync& exported, uint64_t point);

class Kernel {
 public:
  static constexpr uint32_t kMaxAdapters = 8;
  static constexpr uint32_t kMaxProcesses = 256;
  static constexpr uint32_t kMaxSyncWait = 64;

  explicit Kernel(allocators::IAllocator& allocator);
  ~Kernel();
  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;

  void set_wait_hook(IWaitHook* hook);
  // With a signal, a render, a present and a fence signal or wait queued on a context return once queued, and `signal` is told: a thread of its own then runs the
  // work (pump), while the program goes on - the stream's execution was most of a game's thread. Every call that needs the work done (a lock, a wait, an export,
  // an idle check, a destroy) still runs what is queued itself first, as without one. nullptr: the calling thread runs it at once.
  // With a signal a render, a write_buffers, a signal_sync_gpu and the WriteDescriptors escape do not take the kernel's lock at all (the signal's thread holds it while it runs a piece of work, and a game that
  // stood there before each of its submissions waited for the rest of that piece every time): the call is copied, handed over and reported as done, and whoever
  // takes the lock next - every call does, and the signal's thread before each piece - applies what was handed over first, in the order it came, so no call sees
  // the kernel without it. What is wrong with such a call is found then and cannot be reported: a stream that is not valid is dropped (as a program that
  // ignores the status drops it), a write of a buffer that is not there, locked or still in use behind a fence is not made (each buffer of the call on its own).
  // They are counted (WorkCounts::handed_over_refused). The sizes that need no lock are still checked by the call itself.
  void set_work_signal(IWorkSignal* signal);

  // --- The machine's adapters. Returns the adapter number (kInvalidIndex if there is no room). `device` must outlive the kernel; give the locked wrapper when others share it.
  uint32_t add_adapter(graphics::IGraphicsDevice& device, const AdapterConfig& config);
  uint32_t adapter_count();
  Adapter* adapter(uint32_t index);   // (diagnostics and tests)
  // Puts adapter `index` first: the one every enumeration lists first, which is the one a program gets when it asks for none (D3D9's
  // D3DADAPTER_DEFAULT, D3D11CreateDevice and D3D12CreateDevice with no adapter, EnumAdapters(0), Vulkan's first physical device). The others
  // keep their order behind it and are numbered again; LUIDs and handles do not change. With `take_display`, an adapter without a screen of
  // its own takes the screen of the one that was first (that one then has none), for a GPU whose outputs the firmware's framebuffer was
  // showing: the screen is listed once, on the adapter that draws for it, as Windows does when the GPU's driver replaces the basic display
  // driver. Only while no process has the kernel open, since a program that enumerated already holds its numbers: false then, or for an
  // index past the last.
  [[nodiscard]] bool make_default_adapter(uint32_t index, bool take_display);
  // Who sees what every adapter presents to the display (nullptr: no one). It must outlive the kernel, or be taken away first.
  void set_present_tap(IPresentTap* tap);

  // --- Processes. A process is opened before its first call; closing it destroys everything it still holds.
  NtStatus open_process(ProcessId pid);
  void close_process(ProcessId pid);
  // --- Kernel-mode clients (KernelClients.hpp): in-kernel GL, the browser's WebGL contexts, the 3D Test window and self tests. These use
  // reserved process ids; open_kernel_client refuses any other. open_webgl_client opens the next free WebGL reserved id. A context of a
  // kernel client is owned by the drawing thread's scheduler client (gpusched::kThreadClient | thread id), not by the reserved process id.
  NtStatus open_kernel_client(ProcessId pid);
  NtStatus open_webgl_client(ProcessId* pid);

  NtStatus enum_adapters(ProcessId pid, ArrayView<AdapterEntry> out, uint32_t* total);
  NtStatus open_adapter_from_luid(ProcessId pid, Luid luid, Handle* adapter);
  NtStatus open_adapter_from_index(ProcessId pid, uint32_t index, Handle* adapter);
  NtStatus close_adapter(ProcessId pid, Handle adapter);
  NtStatus query_adapter_caps(ProcessId pid, Handle adapter, AdapterCaps* out);
  NtStatus query_video_memory_info(ProcessId pid, Handle adapter, MemorySegmentGroup group, VideoMemoryInfo* out);

  NtStatus display_mode_count(ProcessId pid, Handle adapter, uint32_t* count);
  NtStatus display_mode(ProcessId pid, Handle adapter, uint32_t index, DisplayModeInfo* out);
  NtStatus current_display_mode(ProcessId pid, Handle adapter, uint32_t* index);
  NtStatus set_display_mode(ProcessId pid, Handle adapter, uint32_t index);

  NtStatus create_device(ProcessId pid, Handle adapter, Handle* device);
  NtStatus destroy_device(ProcessId pid, Handle device);
  NtStatus get_device_state(ProcessId pid, Handle device, DeviceState* out);

  NtStatus create_context(ProcessId pid, Handle device, ContextPriority priority, Handle* context, ClientHint hint = ClientHint::None, uint32_t gl_token = 0);
  NtStatus destroy_context(ProcessId pid, Handle context);

  // --- GPU scheduling (docs/GpuScheduling.md).
  // A context's priorities, -7 .. 7 (kInvalidParameter outside). `in_process`: its place among its process's contexts, the highest first
  // (D3DKMTSetContextInProcessSchedulingPriority). Otherwise its weight against other processes' work (D3DKMTSetContextSchedulingPriority): work of a higher
  // one is charged to its process as less than it took.
  NtStatus set_context_priority(ProcessId pid, Handle context, int32_t priority, bool in_process = true);
  NtStatus get_context_priority(ProcessId pid, Handle context, int32_t* priority, bool in_process = true);
  // A realtime context: its work goes before the work of every other process (Direct3D 12's D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME). Whether the
  // caller may have one is for whoever calls to decide (win32k asks for SeIncreaseBasePriorityPrivilege: EscapeOp::SetContextRealtime).
  NtStatus set_context_realtime(ProcessId pid, Handle context, bool realtime);
  NtStatus get_context_realtime(ProcessId pid, Handle context, bool* realtime);
  // The class of all of process `target`'s GPU work, on every adapter (D3DKMTSetProcessSchedulingPriorityClass). `target` need not have opened the kernel yet.
  NtStatus set_process_priority_class(ProcessId target, gpusched::PriorityClass priority_class);
  NtStatus get_process_priority_class(ProcessId target, gpusched::PriorityClass* priority_class);
  // The process the user is working with (0: none): its share of every GPU is raised (Config::foreground_boost).
  void set_foreground_process(ProcessId pid);
  // The scheduler of adapter `index`: its mode and counts, and its clients (as many as fit in `clients`; *count: how many there are).
  NtStatus query_scheduler(uint32_t index, gpusched::SchedulerStatistics* totals, ArrayView<gpusched::ClientStatistics> clients, uint32_t* count);
  // The same for the kernel's lock (SchedulerLock.hpp): how often it was taken and waited for, and how long each client held it.
  void query_lock(gpusched::SchedulerStatistics* totals, ArrayView<gpusched::ClientStatistics> clients, uint32_t* count);
  // Every GPU's time by client: the schedulers' clients merged (a scheduler that several adapters share counts once; a client of several schedulers has its
  // times and runs added up, its longest wait the longest, its class and queue the first's). As many as fit in `clients`; *count: how many there are.
  void query_gpu_clients(ArrayView<gpusched::ClientStatistics> clients, uint32_t* count);

  // --- Allocations.
  NtStatus create_allocation(ProcessId pid, Handle device, const AllocationDesc& desc, Handle* allocation);
  NtStatus destroy_allocation(ProcessId pid, Handle allocation);
  NtStatus query_allocation(ProcessId pid, Handle allocation, AllocationInfo* out);
  // Makes a token another process can open the allocation with (the allocation must have been created kAllocShared). The token lives until the owner closes it or exits.
  NtStatus share_allocation(ProcessId pid, Handle allocation, uint32_t* token);
  NtStatus open_shared_allocation(ProcessId pid, Handle device, uint32_t token, Handle* allocation, AllocationDesc* desc);
  NtStatus close_share(ProcessId pid, uint32_t token);
  // An export of any allocation made kAllocShared (buffers, heaps, textures of every kind, depth and multisampled images): what an NT handle of a shared resource holds
  // (win32k's D3DKMTShareObjects). Another process imports it with import_allocation and gets the same allocation (contents, placed allocations of a heap). The
  // dmabuf readers (copy_export, read_export, acquire_export_image) take only what export_allocation would have made.
  NtStatus export_shared_allocation(ProcessId pid, Handle allocation, SharedPointer<ExportedAllocation>* out);
  // An export of an allocation made kAllocShared: a 2D image of one level and one sample in an 8-bit colour format of four channels (what a compositor shows).
  // kAccessDenied when it was not made shareable, kNotSupported for anything else.
  NtStatus export_allocation(ProcessId pid, Handle allocation, SharedPointer<ExportedAllocation>* out);
  // A handle of the process for the allocation of an export, on `device` (which must be on the export's adapter: kInvalidParameter).
  NtStatus import_allocation(ProcessId pid, Handle device, const ExportedAllocation& exported, Handle* allocation, AllocationDesc* desc);
  // The kernel reading an export (no process, no handle): the CPU's read-only view of it, valid until end_read_export (the work queued on it done first:
  // kGraphicsAllocationBusy while some waits for a fence), or the device's own image to sample in place, as acquire_image lends it (it must be a render target
  // and a texture, and not locked by the CPU meanwhile: kInvalidDeviceState). Both may be taken more than once; each is given back once.
  // An export of a fence of the process (kNotSupported for a semaphore), and a handle of the process on `device` for one.
  NtStatus export_sync(ProcessId pid, Handle sync, SharedPointer<ExportedSync>* out);
  NtStatus import_sync(ProcessId pid, Handle device, const ExportedSync& exported, Handle* sync);
  NtStatus read_export(ExportedAllocation& exported, LockResult* out);
  NtStatus end_read_export(ExportedAllocation& exported);
  // (`wait` false: the work queued on the image is not run first, and the image is lent as the GPU has it now - the picture a program keeps drawing a
  // window's frames into, each drawn whole by one piece of queued work: what is sampled is the last frame that ran. kGraphicsAllocationBusy when the image is
  // not on the device yet.)
  NtStatus acquire_export_image(ExportedAllocation& exported, AcquiredImage* out, bool wait = true);
  NtStatus release_export_image(ExportedAllocation& exported);
  // The CPU's view of one subresource (a mip level; 0 for a buffer). The view is the allocation's system-memory backing and stays valid until unlock().
  NtStatus lock(ProcessId pid, Handle allocation, uint32_t flags, uint32_t subresource, LockResult* out);
  NtStatus unlock(ProcessId pid, Handle allocation);
  // Lends the device's own image of a render target made with kAllocRenderTarget | kAllocTexture, so that something drawing on the same device (the desktop's 2D renderer) can sample the
  // picture in place instead of the CPU reading it back and sending it again. Queued work on it is done first and the allocation is resident and stays so (pinned) until
  // release_image(); the CPU must not lock it meanwhile. Not for a staging, depth or non-texture allocation (kNotSupported).
  NtStatus acquire_image(ProcessId pid, Handle allocation, AcquiredImage* out);
  NtStatus release_image(ProcessId pid, Handle allocation);
  // Residency of a list of allocations. make_resident reports kGraphicsNoVideoMemory if they cannot all be on the GPU at once.
  NtStatus make_resident(ProcessId pid, Handle device, ArrayView<const Handle> allocations);
  NtStatus evict(ProcessId pid, Handle device, ArrayView<const Handle> allocations);
  NtStatus trim(ProcessId pid, Handle device);

  // --- Synchronization. A fence's `initial` is its starting value; a semaphore's `limit` is how many signals it can hold.
  NtStatus create_sync(ProcessId pid, Handle device, SyncType type, uint64_t initial, uint64_t limit, Handle* sync);
  NtStatus destroy_sync(ProcessId pid, Handle sync);
  NtStatus query_sync(ProcessId pid, Handle sync, uint64_t* value);
  // How far the last stream output into a kAllocStreamOutput allocation got (the offset the next appending one starts at).
  // Writes `bytes` into buffers at `offset`, as a lock, a copy and an unlock of each would, in one call. Queued work that uses a buffer comes first: the write is
  // queued behind it when one context's queue holds all of it (it is then made in its turn, and every later stream and every read sees it), and otherwise that
  // work is run first (not waited for: one that is still queued behind a fence makes it kGraphicsAllocationBusy, with the buffers before it written). The device's copies get those bytes alone at their next use
  // (VidMm::note_cpu_write_range). Everything is checked first: an allocation that is not a buffer, is locked, is tiled, or a range past its end fails the
  // call and nothing is written. (With a work signal the call is handed over: set_work_signal.)
  struct BufferWrite {
    Handle allocation = 0;
    uint64_t offset = 0;
    ConstByteView bytes;
  };
  // (`owner`: the buffer the writes' bytes lie in, which whoever keeps them for later - a write handed over, a write queued behind the work that uses the
  // buffer - then keeps instead of a copy of the bytes: an escape's request, megabytes of a game's constants for every list)
  NtStatus write_buffers(ProcessId pid, ArrayView<const BufferWrite> writes, const SharedPointer<ByteBuffer>* owner = nullptr);
  // Reads bytes of buffers into `out`, one range after another (each padded to a word): queued work that uses one is run first and query results due in the range
  // are counted, as for a lock; what the GPU wrote there comes back from the device (that range alone: VidMm::read_back_range). Checked first, as write_buffers.
  struct BufferRead {
    Handle allocation = 0;
    uint64_t offset = 0, size = 0;
  };
  NtStatus read_buffers(ProcessId pid, ArrayView<const BufferRead> reads, ByteWriter& out);
  NtStatus query_stream_output(ProcessId pid, Handle allocation, uint64_t* offset);
  NtStatus signal_sync_cpu(ProcessId pid, ArrayView<const Handle> syncs, ArrayView<const uint64_t> values);
  // Waits until all (or any) of the objects reach their values. kTimeout when they do not within `timeout_ns` (0: just look; ~0: forever). Without a wait hook it never sleeps.
  NtStatus wait_sync_cpu(ProcessId pid, ArrayView<const Handle> syncs, ArrayView<const uint64_t> values, bool wait_all, uint64_t timeout_ns);
  // The same, ordered with a context's work: the signal happens after everything queued before it, the wait holds back everything queued after it.
  NtStatus signal_sync_gpu(ProcessId pid, Handle context, Handle sync, uint64_t value);
  NtStatus wait_sync_gpu(ProcessId pid, Handle context, Handle sync, uint64_t value);

  // --- Work. `allocation_list` names the allocations the stream's indices refer to. The stream is checked at once (kInvalidParameter and nothing is queued if it is wrong); it
  // runs as soon as the context's earlier work and the fences it waits for allow, which is before this call returns when nothing holds it back.
  // (With a work signal the stream is handed over and checked when its turn comes: set_work_signal.)
  NtStatus render(ProcessId pid, Handle context, ConstByteView commands, ArrayView<const Handle> allocation_list);
  // A GL command stream queued on an OpenGL context (D3DKMTSubmitCommand), run by the worker as one submission of the context.
  NtStatus submit_gl(ProcessId pid, Handle context, ConstByteView words, uint64_t kept_base, ConstByteView kept);
  NtStatus present(ProcessId pid, Handle context, const PresentArgs& args);
  // Is everything queued on the context done?
  NtStatus context_idle(ProcessId pid, Handle context, bool* idle);

  // --- Shaders and pipelines directly (escape() is the same through the private-data ABI).
  NtStatus create_shader(ProcessId pid, Handle device, const ShaderDesc& desc, Handle* shader);
  NtStatus create_pipeline(ProcessId pid, Handle device, const PipelineDesc& desc, Handle* pipeline);
  // Direct3D 12 binding objects (D3d12.hpp): a root signature from its serialized form, descriptor heaps (a heap holds views or samplers), the descriptors in them.
  NtStatus create_root_signature(ProcessId pid, Handle device, ConstByteView blob, Handle* signature);
  NtStatus destroy_root_signature(ProcessId pid, Handle signature);
  NtStatus create_descriptor_heap(ProcessId pid, Handle device, DescriptorHeapType type, uint32_t count, Handle* heap);
  NtStatus destroy_descriptor_heap(ProcessId pid, Handle heap);
  NtStatus write_descriptor(ProcessId pid, Handle heap, uint32_t index, const DescriptorDesc& desc);
  NtStatus copy_descriptors(ProcessId pid, Handle destination, uint32_t destination_index, Handle source, uint32_t source_index, uint32_t count);
  // Reserved buffers (kAllocReserved): `tile_count` tiles of 64 KiB from `first_tile` go to `heap_offset` (a multiple of 64 KiB) of the heap on; heap 0 unmaps them.
  NtStatus update_tile_mappings(ProcessId pid, Handle reserved, uint32_t first_tile, Handle heap, uint64_t heap_offset, uint32_t tile_count);
  // Mirrors (VidMm::set_mirror): `mirror` shows the allocations `sources`, all of one device, with the kMirror* `mode` (a write-back one gives `channels` back).
  NtStatus set_mirror(ProcessId pid, Handle mirror, uint32_t mode, uint32_t channels, ArrayView<const Handle> sources, ArrayView<const uint32_t> subresources = ArrayView<const uint32_t>());
  // Video decoders (DxgTypes.hpp VideoDecoderDesc; decoding is the stream's DecodeFrame). kNotSupported for a profile, format or size the decoders do not take - what
  // video_decode_supported says beforehand.
  NtStatus create_video_decoder(ProcessId pid, Handle device, const VideoDecoderDesc& desc, Handle* decoder);
  NtStatus destroy_video_decoder(ProcessId pid, Handle decoder);
  bool video_decode_supported(uint32_t profile, uint32_t surface_format, uint32_t width, uint32_t height) const;
  NtStatus destroy_shader(ProcessId pid, Handle shader);
  NtStatus destroy_pipeline(ProcessId pid, Handle pipeline);
  // A driver escape: the reply goes into `reply`, *reply_bytes of it. Every byte below *reply_bytes is written by the call - through a ByteWriter from the start of
  // `reply`, with no reserved holes - so the caller need not clear the buffer first (win32k does not: replies of a stream's size were a twentieth of the cost).
  // (`owner`: the buffer `request` is the bytes of, when the caller made it one that can be kept - write_buffers)
  NtStatus escape(ProcessId pid, Handle device, ConstByteView request, ByteView reply, uint32_t* reply_bytes, const SharedPointer<ByteBuffer>* owner = nullptr);

  // Runs every adapter's queues. Called by every call that can unblock work; a kernel thread may call it too.
  bool pump();
  // One submission of one adapter, if any can run (Kernel::set_work_signal's thread: the lock is let go between submissions, so that a program's own calls - its
  // locks above all - wait for one stream, not for all that are queued). True if one ran.
  // `held`: nothing ran, but work that can run was left for now - its hardware queue is full (hardware GPU scheduling), or it is Idle work waiting for the
  // other processes to stay quiet (docs/GpuScheduling.md) - try again shortly.
  bool pump_one(bool* held = nullptr);

 private:
  friend class ExportedAllocation;
  NtStatus export_locked_common(ProcessId pid, Handle allocation, bool image_only, SharedPointer<ExportedAllocation>* out);
  friend bool copy_export(ExportedAllocation& exported, ByteView bytes, bool to_image);
  friend bool export_idle(ExportedAllocation& exported);
  friend class ExportedSync;
  friend uint64_t exported_sync_value(ExportedSync& exported);
  friend void signal_exported_sync(ExportedSync& exported, uint64_t point);
  struct Process;
  struct ShareToken;
  // A render or a write_buffers handed over without the lock, and the lock with what was handed over applied (what every call holds).
  struct Deferred;
  class Entry;
  static constexpr uint32_t kMaxDeferred = 1024;
  static constexpr uint64_t kMaxDeferredBytes = 64ull << 20;
  bool deferring() const { return __atomic_load_n(&work_signal_, __ATOMIC_ACQUIRE) != nullptr; }
  // Hands `entry` over (false, and the entry is the caller's still: there is no signal's thread, or too much is waiting - the caller takes the lock instead).
  bool defer(UniquePointer<Deferred>& entry);
  void drain_locked();
  NtStatus render_locked(ProcessId pid, Handle context, UniquePointer<Submission> stream, ConstByteView commands, ArrayView<const Handle> allocation_list);
  NtStatus write_buffers_locked(ProcessId pid, ArrayView<const BufferWrite> writes, const SharedPointer<ByteBuffer>* owner = nullptr);
  NtStatus write_descriptors_locked(ProcessId pid, ConstByteView request);
  NtStatus signal_sync_gpu_locked(ProcessId pid, Handle context, Handle sync, uint64_t value, bool handed_over);
  void make_room_locked(Adapter& adapter, ContextObject& context, uint64_t bytes);
  void pump_for_locked(Adapter& adapter, const Allocation& a);
  Adapter* heap_adapter_locked(Process& p, const HeapRec& heap);
  void settle_heap_locked(Process& p, const HeapRec& heap);
  NtStatus put_descriptor_locked(HeapRec& heap, uint32_t index, const Descriptor& d);
  Adapter* adapter_of_locked(const Allocation& a);
  Process* find_process(ProcessId pid);
  bool pump_locked();
  // Work was queued: the signal's thread runs it, or (without one) this thread now.
  void queued_locked();
  NtStatus escape_d3d12(ProcessId pid, Handle device, uint32_t op, ByteReader& in, ByteWriter& out, ByteView reply, const SharedPointer<ByteBuffer>* owner);
  void destroy_device_locked(Process& p, Handle device);
  void close_process_locked(ProcessId pid);
  NtStatus open_process_locked(ProcessId pid, bool kernel_client);
  NtStatus create_shader_locked(Process& p, Handle device, const ShaderDesc& desc, Handle* shader);
  NtStatus write_descriptor_locked(Process& p, HeapRec& heap, uint32_t index, const DescriptorDesc& desc);
  NtStatus create_pipeline_locked(Process& p, Handle device, const PipelineDesc& desc, Handle* pipeline);

  allocators::IAllocator& allocator_;
  // (a gate of the GPU scheduler, not a mutex: the work signal's thread takes it again and again, and which of the programs' calls gets it in between is by
  // class and share, not by arrival - SchedulerLock.hpp. Declared before the adapters, which tell it of realtime contexts until they go.)
  SchedulerLock lock_;
  IWaitHook* hook_ = nullptr;
  IWorkSignal* work_signal_ = nullptr;
  Submission* descriptor_batch_ = nullptr;   // (write_descriptors_locked: where the descriptors being written go instead of into the heap)
  uint32_t next_luid_ = 1, next_token_ = 0x1000;
  // (declared in the order the parts must be destroyed in, last to first: the processes and tokens hold references into the adapters)
  List<UniquePointer<Adapter>> adapters_;
  IPresentTap* present_tap_ = nullptr;
  List<UniquePointer<ShareToken>> tokens_;
  List<UniquePointer<Process>> processes_;
  // What was handed over (drain_locked takes it out under lock_; the mutex is held for the queue's own operations alone). The counts are reserved before an
  // entry goes in, so a caller's own entry is always seen by its next call; `deferring_` is how many threads are between reading the signal and having told it.
  kernel::Mutex inbox_lock_;
  Queue<UniquePointer<Deferred>> inbox_;
  // The synchronization objects by process and handle, for query_sync: a program asks how far a fence is several times a frame, and the answer is one word
  // that needs none of what the kernel's lock guards - behind that lock the question waited for whatever the worker was running. Kept in step with the
  // processes' handle tables under the kernel's lock (remember_sync, forget_sync); looked up under a short lock of its own.
  kernel::Mutex sync_values_lock_;
  Dictionary<uint64_t, SharedPointer<SyncObject>> sync_values_;
  static bool sync_key(ProcessId pid, Handle sync, uint64_t* key) {
    if (pid >> 32) return false;   // (no such process ids here; one would simply take the lock)
    *key = (pid << 32) | sync;
    return true;
  }
  void remember_sync(ProcessId pid, Handle sync, const SharedPointer<SyncObject>& object);
  void forget_sync(ProcessId pid, Handle sync);
  uint32_t inbox_count_ = 0, deferring_ = 0;
  uint64_t inbox_bytes_ = 0;
};

// The system's one kernel-mode Direct3D driver (set by main once the GPUs are known); null before that.
void set_system_kernel(Kernel* kernel);
Kernel* system_kernel();


}  // namespace dxgk
