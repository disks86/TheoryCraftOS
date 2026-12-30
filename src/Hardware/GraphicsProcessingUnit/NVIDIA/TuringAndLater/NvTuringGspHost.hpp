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

// Kernel channels through GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 7.4 step 3, 10, 18 steps 5 to 9; GspRm.md 9.1, 9.4, 10.6,
// 10.7; status file item E6): what the family unit builds around a running GSP-RM so that it can submit work.
//
// Start-up, in order:
//   1. the engines and runlists from NV2080_CTRL_CMD_FIFO_GET_DEVICE_INFO_TABLE (GspRm.md 10.6, with NV_CE_GRCE_MASK on GB20x), the
//      falcon context sizes (10.7 step 1) and the copy engine's fault method-buffer size (10.6 step 2);
//   2. VRAM: the usable FB regions of the static information (9.4: neither reserved nor protected) as the heaps of NvTuringInstmem, the
//      CPU reaching VRAM through the PRAMIN window of 4.3 (the window is a BAR0 register on every chip of 1.1, GSP-RM or not);
//   3. the kernel address space: host-owned page tables in VRAM (MemoryAndFifo's version 2 format, 9.2), the RM VA-space object made
//      IS_EXTERNALLY_OWNED and NV0080_CTRL_CMD_DMA_SET_PAGE_DIRECTORY pointing it at the root (9.1; nouveau gives every client VM to RM
//      this way). RM then writes each channel's instance block from it.
//
// Channels (GspRm.md 10.6 steps 1 to 6, 10.7): an instance block (RAMFC in its first 0x200 bytes) and USERD in VRAM, zeroed; the
// method buffer in system memory; the GPFIFO ring, a push buffer and a fence slot in system memory mapped into the kernel space; the
// channel object, bind and schedule (nv_gsp_alloc_channel); on a falcon engine (NVDEC, NVENC, NVJPG, OFA) the context buffer in VRAM
// mapped with 4 KiB pages and promoted; then the engine object, and on a video engine the class bound on subchannel 4 (13.2) by a first
// submission. Submission is that of 6 and 10.4: GPFIFO entry, GPPut in USERD (through PRAMIN), barrier, USERD read back, then the
// token RM's reply gives (runlist << 16 | chid, bit 30 on GB20x) to the usermode doorbell; the kernel's fence (10.10) closes every
// submission.
//
// Graphics (GspRm.md 11.1, status file item E7): after the kernel space, when RM's device information table has GR0, the GR context
// plan (STATIC_KGR_GET_CONTEXT_BUFFERS_INFO), the throw-away golden-context channel (RM builds the golden context on its first 3D object
// and keeps the global buffers), and on TU10x with 570.144 the scrubber channel of bug 4208224 on a channel ID kept for it (the first one
// above the kernel channels, the same at every start, so it is kept across suspend). The VRAM and the mappings these need come from
// GpuMemory, this unit's INvGspGpuMemory: zeroed VRAM blocks of NvTuringInstmem, privileged mappings in the kernel space (an externally
// owned VA space) or in an RM-shared VA space, whose host-owned tables keep RM's window at 4 GiB (GspRm.md 9.1) free and report the
// directory levels over it. A golden context RM refuses leaves the copy and video engines running and graphics unavailable
// (graphics_status() says why). Graphics kernel channels then get their GR buffers promoted (the per-channel case of 11.1 step 3), a 3D
// object (where the chip has graphics) and a compute object, and SET_OBJECT 3D and compute on subchannels 0 and 1 (10.8 step 6) as their
// first submission. At stop the scrubber channel is taken down (GR fini) after the channels, and the global buffers are freed with
// the rest.
//
// Channel errors (GspRm.md 15.4): RM reports RC_TRIGGERED, the device's channel table marks the channel dead and NvTuringGsp calls
// channel_error() here, which marks it killed (submit and wait answer Killed); destroy_channel() frees it.
//
// Hopper and Blackwell are refused (Unsupported): their host TLB invalidation is not given by 9.5 (MemoryAndFifo refuses it on VER3
// chips), so a mapping the host changes could not be made visible (status file, Open gaps).
//
// Threading: start, stop and the channel calls are serialized by the host's lock (the owner may call them from several threads);
// channel_error() runs on GSP-RM's event-dispatching thread and takes no lock (each slot's handle and killed flag are one atomic word). None may
// come from interrupt context.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChannelErrors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstmem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_turing {

// VRAM through PRAMIN as a register space (USERD of a GSP-RM channel): aligned 32-bit accesses only; anything else reads all-ones and
// drops the write, as a device would. Each access moves the window as 4.3 says (NvTuringInstmem serializes them).
class NvTuringPraminSpace final : public driver::IRegisterSpace {
 public:
  NvTuringPraminSpace() = default;
  NvTuringPraminSpace(NvTuringInstmem& instmem, uint64_t vram_address, uint64_t bytes) : instmem_(&instmem), base_(vram_address), bytes_(bytes) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return bytes_; }

 private:
  [[nodiscard]] bool fits(uint64_t offset, uint8_t bytes) const { return instmem_ != nullptr && bytes == 4 && (offset & 3) == 0 && offset < bytes_; }
  NvTuringInstmem* instmem_ = nullptr;
  uint64_t base_ = 0;
  uint64_t bytes_ = 0;
};

// The step of the start-up that failed (or Done).
enum class NvTuringGspHostStep : uint8_t { None, Engines, FalconSizes, MethodBuffer, Vram, Space, VaSpace, PageDirectory, Done };
[[nodiscard]] const char* nv_turing_gsp_host_step_name(NvTuringGspHostStep step);

struct NvTuringGspHostResult {
  NvTuringGspHostStep step = NvTuringGspHostStep::None;
  nv_gsp::NvGspRmResult rm;            // the RM call that failed, where one did
  const char* text = "not started";
  bool ok() const { return step == NvTuringGspHostStep::Done; }
};

struct NvTuringGspHostSetup {
  const NvTuringChip* chip = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  nv_gsp::NvGspRmClient* client = nullptr;         // the device's client, with its device and subdevice (GspRm.md 7.5 step 6)
  nv_gsp::NvGspInternal internal;                  // RM's internal client and subdevice (the falcon query)
  const nv_gsp::NvGspStaticInfo* info = nullptr;   // the FB regions (9.4)
  nv_gsp::NvGspChannelTable* channels = nullptr;   // the device's table for RC_TRIGGERED (15.4); null: errors are not routed
};

inline constexpr uint32_t kNvTuringGspChannels = 16;
inline constexpr uint32_t kNvTuringGspGpfifoEntries = 64;     // 512 bytes of ring
inline constexpr uint64_t kNvTuringGspPushBytes = 0x10000;
// The RM VA-space object of the kernel space: 17.2's kVaSpaceHandle + 1, so that it never meets the golden-context channel's VA space,
// which GspRm creates and frees under kVaSpaceHandle itself (GspRm.md 11.1).
inline constexpr uint32_t kNvTuringGspVaSpaceHandle = nv_gsp::kVaSpaceHandle + 1;
// Engine objects: 0xe0000000 | chid (a handle range 17.2 leaves unused); a graphics channel's compute object 0xe0100000 | chid (chid is
// below 2048, so the two ranges never meet).
inline constexpr uint32_t kNvTuringGspObjectHandleBase = 0xe0000000u;
inline constexpr uint32_t kNvTuringGspComputeHandleBase = 0xe0100000u;
// The RM-shared VA spaces GspRm makes at one time (the golden-context channel's and the scrubber channel's).
inline constexpr uint32_t kNvTuringGspSharedSpaces = 2;

// Graphics on the GSP-RM path (E7).
enum class NvTuringGspGraphicsStep : uint8_t { None, NoGr, Plan, Golden, Scrubber, Ready };
[[nodiscard]] const char* nv_turing_gsp_graphics_step_name(NvTuringGspGraphicsStep step);
struct NvTuringGspGraphics {
  NvTuringGspGraphicsStep step = NvTuringGspGraphicsStep::None;   // Ready, or the step that stopped it (NoGr: RM's table has no GR0)
  nv_gsp::NvGspRmResult rm;                                        // the RM call that failed, where one did
  bool scrubber = false;                                           // the bug 4208224 channel is up
  bool ready() const { return step == NvTuringGspGraphicsStep::Ready; }
};

struct NvTuringGspEngineInfo {
  nv_gsp::NvGspEngineKind kind = nv_gsp::NvGspEngineKind::Other;
  uint32_t instance = 0;
  uint32_t nv2080_type = 0;
  uint32_t runlist = 0;
  uint32_t context_size = 0;   // falcon engines: the context buffer (10.7); 0 for copy engines
  bool graphics_runlist = false;
};

// One kernel channel (owned by the host). The fields below `handle` are the host's; read them only between create and destroy.
struct NvTuringGspChannel {
  // (handle << 32) | killed, as one atomic word, so that RC_TRIGGERED can only mark the channel that still holds the handle it names;
  // 0 while the slot is free. Written by the host and by channel_error() (compare-and-swap).
  alignas(kCacheLineBytes) uint64_t rc_state = 0;
  uint32_t handle = 0;                            // RM's channel handle (kChannelHandleBase | chid); 0 while the slot is free
  uint32_t chid = 0;
  uint32_t token = 0;                             // the doorbell token (GspRm.md 10.6 step 7)
  uint32_t object = 0;                            // the engine object's handle (0: none); on graphics the 3D object
  uint32_t compute_object = 0;                    // graphics: the compute object (0: none)
  NvTuringGspEngineInfo engine;
  nv_gsp::NvGspGrChannelBuffers gr_buffers;       // graphics: the GR context buffers of 11.1 step 3
  NvTuringVramObject instance;                    // 4 KiB: RAMFC at +0, RM writes the rest
  NvTuringVramObject userd;                       // 4 KiB (512 bytes used)
  NvTuringVramObject context;                     // falcon engines: the context buffer (10.7)
  uint64_t context_va = 0;
  driver::DmaBuffer method_buffer, gpfifo, push, fence;
  uint64_t gpfifo_va = 0, push_va = 0, fence_va = 0;
  NvTuringPraminSpace userd_space;
  NvTuringSysmemSpace fence_space;
  Optional<nv_memfifo::NvMemFifoGpfifoRing> ring;
  uint64_t push_tail = 0;
  uint32_t sequence = 0;
  bool used = false, rm_channel = false, in_table = false;

  bool killed() const { return (__atomic_load_n(&rc_state, __ATOMIC_ACQUIRE) & 1) != 0; }
};

struct NvTuringGspHostCounts {
  uint32_t engines = 0, runlists = 0, channels = 0;
  uint64_t submissions = 0, channel_errors = 0, unmatched_errors = 0;
  uint32_t method_buffer_bytes = 0;
};

class NvTuringGspHost {
 public:
  // INvGspGpuMemory over the host's VRAM and page tables (GspRm.md 9.1, 11.1). VRAM blocks are page-size aligned and rounded, zeroed
  // through PRAMIN; a mapping is privileged, pitch kind, at the page size asked for, its VA aligned to max(alignment, page size) and
  // rounded to the page size, in the kernel space (kNvTuringGspVaSpaceHandle) or in an RM-shared space made by reserve_rm_window(). An
  // RM-shared space is host-owned version 2 tables in VRAM over [0, 2^40) whose directory levels above RM's 512 MiB window at 4 GiB are
  // made (by a 4 KiB table walk just below the window: MemoryAndFifo has no call that makes directories without a leaf, integration
  // request R7) and reported from the root down to the level of 512 MiB entries; nothing of the host is ever mapped in the window, so
  // the entries RM writes there are never written over. Not synchronized: called by GspRm's code under the host's lock or in start().
  class GpuMemory final : public nv_gsp::INvGspGpuMemory {
   public:
    explicit GpuMemory(NvTuringGspHost& host);
    bool allocate_vram(uint64_t bytes, uint64_t page_size, uint64_t* address) override;
    void free_vram(uint64_t address, uint64_t bytes) override;
    bool map(uint32_t vaspace, uint64_t address, uint64_t bytes, uint64_t page_size, uint64_t alignment, bool read_only, uint64_t* va) override;
    void unmap(uint32_t vaspace, uint64_t va, uint64_t bytes) override;
    bool reserve_rm_window(uint32_t vaspace, nv_gsp::NvGspPdeLevel* levels, uint32_t* count) override;
    void release_vaspace(uint32_t vaspace) override;

    // The RM-shared space of `vaspace` (null when there is none): for tests and fault reports.
    [[nodiscard]] const nv_memfifo::NvMemFifoAddressSpace* shared_space(uint32_t vaspace) const;
    uint32_t vram_blocks() const { return static_cast<uint32_t>(vram_.count()); }
    uint32_t mappings() const { return static_cast<uint32_t>(maps_.count()); }
    uint32_t shared_spaces() const;
    // Gives every block, mapping and shared space back without asking anything (the host's teardown, after RM is done with them).
    void clear();

   private:
    struct Shared {
      uint32_t handle = 0;   // 0: free
      Optional<nv_memfifo::NvMemFifoAddressSpace> space;
      RangeAllocator<256> va;
    };
    struct Mapping {
      uint32_t vaspace = 0;
      uint64_t va = 0, bytes = 0;
    };
    [[nodiscard]] Shared* find_shared(uint32_t vaspace);
    [[nodiscard]] nv_memfifo::NvMemFifoAddressSpace* space_of(uint32_t vaspace, RangeAllocator<256>** va);
    void drop_shared(Shared& shared);

    NvTuringGspHost& host_;
    List<NvTuringVramObject> vram_;
    List<Mapping> maps_;
    Shared shared_[kNvTuringGspSharedSpaces];
  };

  explicit NvTuringGspHost(allocators::IAllocator& allocator) : allocator_(allocator), instmem_(allocator), memory_(*this) {}
  ~NvTuringGspHost() { stop(); }
  NvTuringGspHost(const NvTuringGspHost&) = delete;
  NvTuringGspHost& operator=(const NvTuringGspHost&) = delete;

  // The start-up above. On failure everything done is undone and the result names the step.
  [[nodiscard]] NvTuringGspHostResult start(const NvTuringGspHostSetup& setup);
  // Destroys the channels (engine objects, then the channel objects, then their memory), unsets the page directory and frees the VA
  // space, then the tables and VRAM. Call before GSP-RM is unloaded or suspended (GspRm.md 15.1: the family frees its channels first).
  void stop();
  // When GSP-RM is gone (the device was reset or failed): gives back the host's memory without asking RM, which freed its objects with
  // the client or no longer runs. Only after the GPU no longer uses the memory (a reset, GspRm R3).
  void abandon();
  bool running() const { return running_; }

  // The engine of `kind` and `instance` (empty when the device information table has none, or it is not usable for a kernel channel:
  // a copy engine on the graphics runlist, or a falcon engine without a context size).
  [[nodiscard]] Optional<NvTuringGspEngineInfo> engine(nv_gsp::NvGspEngineKind kind, uint32_t instance) const;

  // A kernel channel on the engine (Copy, Nvdec, Nvenc, Nvjpg, and Graphics once graphics_status() is ready; OFA has no published
  // methods, 13.5: Unsupported). Unsupported for an engine the GPU does not have (or graphics without its golden context), NoRoom when
  // every kernel channel is taken, Failed when memory ran out or RM refused (rm_error() says how).
  [[nodiscard]] NvTuringFifoStatus create_channel(nv_gsp::NvGspEngineKind kind, uint32_t instance, NvTuringGspChannel** out);
  // Frees the channel's engine object and channel object (10.6 "Freeing a channel"), then its memory. A channel whose free RM refused
  // keeps its memory (RM may still use it) and stays in the slot: Failed, and a later call tries again.
  [[nodiscard]] NvTuringFifoStatus destroy_channel(NvTuringGspChannel* channel);
  // Copies `words` into the push buffer, appends the kernel's fence and submits them as one GPFIFO entry; `*sequence` is the fence value
  // that says it finished. NoRoom for more words than the push buffer holds (or a ring that stays full for 2 s), Killed after RC.
  [[nodiscard]] NvTuringFifoStatus submit(NvTuringGspChannel& channel, ArrayView<const uint32_t> words, uint32_t* sequence);
  [[nodiscard]] NvTuringFifoStatus wait(NvTuringGspChannel& channel, uint32_t sequence, uint64_t timeout_us);

  // RC_TRIGGERED for the channel object `handle` (GSP-RM's dispatching thread). False when it is none of this host's channels.
  bool channel_error(uint32_t handle);

  // System memory the owner allocated, mapped into the kernel address space (pitch kind, 4 KiB pages, coherent, below 2^40) for an
  // engine to reach: the video buffers of 13.3. Empty when the host is not running or the space has no room; `*generation` names the
  // start the mapping belongs to. unmap_system() of a mapping from an earlier start (the host was stopped since, and its space with it)
  // does nothing: that address may belong to another mapping now.
  [[nodiscard]] Optional<uint64_t> map_system(const driver::DmaBuffer& buffer, uint64_t* generation);
  void unmap_system(uint64_t va, uint64_t bytes, uint64_t generation);
  // The start mappings are made in now (0 before the first).
  uint64_t generation() const { return __atomic_load_n(&generation_, __ATOMIC_ACQUIRE); }

  // The class of the engine objects create_channel() makes for `kind` (GspRm.md 10.6 step 6; 0 when the host is not running).
  [[nodiscard]] uint32_t engine_class(nv_gsp::NvGspEngineKind kind) const;
  nv_gsp::NvGspRmResult rm_error() const { return rm_error_; }
  const nv_gsp::NvGspDeviceInfo& device_info() const { return *device_info_; }
  NvTuringInstmem& instmem() { return instmem_; }
  const nv_memfifo::NvMemFifoAddressSpace* kernel_space() const { return space_.has_value() ? &space_.value() : nullptr; }
  NvTuringGspHostCounts counts() const;
  // Graphics (E7): Ready after a golden context, else the step that stopped it.
  NvTuringGspGraphics graphics_status() const { return graphics_; }
  GpuMemory& gpu_memory() { return memory_; }
  // The channel ID kept for the scrubber channel (TU10x with 570.144).
  uint32_t scrubber_chid() const;

 private:
  friend class GpuMemory;
  void start_graphics(nv_gsp::NvGspInternal internal);
  void stop_graphics();
  [[nodiscard]] NvTuringFifoStatus create_graphics(NvTuringGspChannel& c);
  NvTuringGspHostResult fail(NvTuringGspHostStep step, const char* text, nv_gsp::NvGspRmResult rm = {});
  [[nodiscard]] bool setup_vram();
  // A mapping in `space` (VA from `va`) of `bytes` rounded to the page, the TLB invalidated (9.5).
  [[nodiscard]] Optional<uint64_t> space_map(nv_memfifo::NvMemFifoAddressSpace& space, RangeAllocator<256>& va, nv_memfifo::NvMemFifoAperture aperture,
                                             uint64_t physical, uint64_t bytes, uint8_t page_shift, uint64_t alignment, bool read_only, bool privileged);
  void space_unmap(nv_memfifo::NvMemFifoAddressSpace& space, RangeAllocator<256>& va, uint64_t address, uint64_t bytes);
  [[nodiscard]] Optional<uint64_t> kernel_map(nv_memfifo::NvMemFifoAperture aperture, uint64_t physical, uint64_t bytes);
  void kernel_unmap(uint64_t va, uint64_t bytes);
  [[nodiscard]] NvTuringFifoStatus submit_locked(NvTuringGspChannel& c, ArrayView<const uint32_t> words, uint32_t* sequence);
  [[nodiscard]] NvTuringFifoStatus free_rm(NvTuringGspChannel& c);
  void release_memory(NvTuringGspChannel& c);
  void teardown();

  allocators::IAllocator& allocator_;
  NvTuringChip chip_{};
  nv_gsp::NvGspFamily family_ = nv_gsp::NvGspFamily::Tu10x;
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  nv_gsp::NvGspRmClient* client_ = nullptr;
  nv_gsp::NvGspChannelTable* table_ = nullptr;
  const nv_gsp::NvGspStaticInfo* info_ = nullptr;
  UniquePointer<nv_gsp::NvGspDeviceInfo> device_info_;
  uint32_t method_buffer_bytes_ = 0;
  NvTuringInstmem instmem_;
  Optional<nv_memfifo::NvMemFifoAddressSpace> space_;
  RangeAllocator<256> va_;
  GpuMemory memory_;
  Optional<nv_gsp::NvGspGrContext> gr_;
  Optional<nv_gsp::NvGspScrubberChannel> scrubber_;
  NvTuringGspGraphics graphics_;
  bool vaspace_up_ = false, directory_set_ = false;
  kernel::Mutex lock_;
  NvTuringGspChannel channels_[kNvTuringGspChannels];
  nv_gsp::NvGspRmResult rm_error_;
  bool running_ = false;
  uint64_t generation_ = 0;   // counts the starts (atomic: unmap_system compares it)
  alignas(kCacheLineBytes) uint64_t submissions_ = 0;
  alignas(kCacheLineBytes) uint64_t channel_errors_ = 0, unmatched_errors_ = 0;   // the dispatching thread
};

}  // namespace hardware::nv_turing
