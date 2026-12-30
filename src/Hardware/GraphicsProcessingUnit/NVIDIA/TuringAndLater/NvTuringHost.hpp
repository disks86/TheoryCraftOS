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

// The host side of the non-GSP path (docs/Hardware/Nvidia/TuringAndLater.md 7.2 for TU10x, TU11x and GA102 to GA107 without GSP-RM), put
// together from the parts of this unit in the order of 7.2:
//
//   1. PMC: every unit out of reset (nv_turing_pmc_enable_all);
//   2. VRAM size and organisation (nv_turing_detect_vram) and the VPR check, with the scrubber on NVDEC0 when VRAM is locked
//      (nv_turing_vpr_scrub; a missing scrubber image is reported and VRAM stays locked, as nouveau leaves it);
//   3. instance memory over the VRAM heaps (NvTuringInstmem), then the FB set-up: the sysmem flush page (a page of system memory) and the
//      two MMU debug buffers in VRAM (nv_turing_fb_setup);
//   4. BAR2 (9.6): its address space over the whole BAR with VRAM page tables, its instance block, the bind; then BAR1 the same way (with
//      nothing mapped: user mappings come with the user API of 17);
//   5. the non-replayable fault buffer of 9.7 (system memory mapped through BAR2, so the CPU reads entries the GPU wrote), its vector on
//      the interrupt path;
//   6. PFIFO (NvTuringFifo), a runlist with two VRAM buffers for every runlist the device information table names, the channel table and
//      recovery (NvTuringRecovery), and the FIFO interrupt: the PMC tree on Turing (NvTuringFifoIrq), the runlist vectors on Ampere
//      (NvTuringRunlistIrq);
//   9. the interrupts are live from here (the tree was armed by the instance).
//
// Steps 7 and 8 are start_graphics(), run by the owner after start() (kept apart so that a missing firmware leaves the copy channels
// running): the GR register bring-up of 7.3 (NvTuringGr: topology, init with the ZBC defaults), FECS and GPCCS through the ACR on SEC2
// (start_ctxsw, NvTuringAcr), then the golden context (NvTuringGrCtx): the four global buffers of MaxwellPascal 11.2 in VRAM mapped
// privileged into the kernel space (they stay for the life of the graphics engine), a golden channel (a 4 KiB instance block bound to the
// kernel space and a VRAM context buffer, given back afterwards) and the image FECS saved, kept in system memory. Graphics channels on this
// path are not offered yet (status file M3).
//
// Kernel channels (10.8): copy channels in one kernel address space, each with its instance block (VRAM, written out through PRAMIN), USERD
// and the copy engine's method buffer (VRAM, mapped through BAR2), a GPFIFO ring, a push buffer and a fence slot (system memory mapped into
// the kernel space). submit() copies a push buffer segment into the channel's ring, appends the kernel's fence (10.10) and submits one
// GPFIFO entry; wait() polls the fence. Recovery (10.9) kills a channel for good: every later call answers Killed.
//
// User channels (17, through NvTuringUapiClient): copy channels in a client's own address space, with the same instance block, USERD and
// method buffer in VRAM; their ring (1024 entries, for EXEC_PUSH_MAX), the kernel's push buffer for its fences and the fence slot are
// system memory the host maps into the client's space at an address the client chose in its kernel range. submit_entries() writes the
// client's GPFIFO entries and the kernel's fence entry after them. Clients register as users of the host (add_user): before stop() or
// suspend() takes the memory down, every user is told (host_stopping) and must give back its channels and VRAM.
//
// BAR1 (9.6) maps VRAM buffers for the CPU (bar1_map): the mmap of a VRAM buffer reaches it through BAR1 at the offset returned.
//
// Interrupt routing: the fault vector's fast routine drains the fault buffer into the recovery table (channel faults) and two flags (BAR1
// and BAR2 faults); its deferred work rebinds a faulted BAR and runs the pending recoveries. The FIFO and runlist interrupts reach the
// recovery through their own receivers.
//
// Threading: start, stop and the channel calls come from threads and are serialized by the owner; the channel calls take the recovery's
// channel lock, which the deferred recovery work takes too.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGrCtx.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRunlistIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVpr.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_turing {

// The step of 7.2 that failed (or Done).
enum class NvTuringHostStep : uint8_t { None, Pmc, Vram, Vpr, Instmem, Fb, Bar2, Bar1, Fault, Fifo, Runlists, Interrupts, Done };
[[nodiscard]] const char* nv_turing_host_step_name(NvTuringHostStep step);

// The step of start_graphics() that failed (or Done).
enum class NvTuringGraphicsStep : uint8_t { None, Firmware, Topology, Init, Ctxsw, Buffers, Golden, Done };
[[nodiscard]] const char* nv_turing_graphics_step_name(NvTuringGraphicsStep step);

struct NvTuringGraphicsResult {
  NvTuringGraphicsStep step = NvTuringGraphicsStep::None;
  NvTuringGrStatus gr = NvTuringGrStatus::Ok;   // Topology, Init, Buffers (Unsupported, BadArgument: memory), Golden
  NvTuringAcrResult acr;                        // Ctxsw
  NvTuringGoldenResult golden;                  // Golden
  bool ok() const { return step == NvTuringGraphicsStep::Done; }
};

struct NvTuringHostResult {
  NvTuringHostStep step = NvTuringHostStep::None;
  const char* text = "not started";   // what went wrong, for the instance's status
  bool ok() const { return step == NvTuringHostStep::Done; }
};

// Someone holding channels, address spaces or VRAM of the host (a uAPI client).
class INvTuringHostUser {
 public:
  // The host is about to stop (stop(), suspend(), the destructor): give back every channel, BAR1 mapping and VRAM object now. Called
  // from the stopping thread with no host lock held.
  virtual void host_stopping() = 0;

 protected:
  constexpr INvTuringHostUser() = default;
  ~INvTuringHostUser() = default;
};

struct NvTuringHostSetup {
  const NvTuringChip* chip = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::IRegisterSpace* bar2 = nullptr;     // the CPU's window of the whole of BAR2 (4.1)
  uint64_t bar1_bytes = 0, bar2_bytes = 0;    // the PCI sizes (4.1)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  NvTuringIrq* irq = nullptr;                 // started by the owner, with the tree armed
  const NvTuringEngines* engines = nullptr;   // the device information table (4.4)
  ConstByteView scrubber;                     // nvdec/scrubber.bin; empty when there is none
};

inline constexpr uint32_t kNvTuringHostChannels = 48;        // kernel and user channels together
inline constexpr uint32_t kNvTuringHostGpfifoEntries = 64;     // 512 bytes of ring
// A user channel's ring: 17's EXEC_PUSH_MAX is ib_max / 2 - 1 with ib_max = 1023, so the ring has 1024 entries (8 KiB): an EXEC of 510
// pushes needs at most 2 x 510 + 1 entries (extended-base control entries included) and the fence entry after them.
inline constexpr uint32_t kNvTuringUserGpfifoEntries = 1024;
// The block of a client's address space a user channel takes (ring, the kernel's push buffer, the fence slot), in its kernel range.
inline constexpr uint64_t kNvTuringUserRingOffset = 0, kNvTuringUserPushOffset = 0x2000, kNvTuringUserFenceOffset = 0x12000;
inline constexpr uint64_t kNvTuringUserChannelVaBytes = 0x13000;
inline constexpr uint32_t kNvTuringHostUsers = 32;
inline constexpr uint64_t kNvTuringHostPushBytes = 0x10000;    // the push buffer of each kernel channel
// Not in the document (19): the size of the copy engine's method buffer. GspRm.md's golden channel places it at +0x2000 of 0x12000 bytes,
// so 64 KiB is what RM gives it; the same is used here.
inline constexpr uint64_t kNvTuringCeMethodBufferBytes = 0x10000;

// One kernel channel (owned by the host).
struct NvTuringHostChannel {
  NvTuringChannel channel;
  NvTuringVramObject instance;        // shadowed
  NvTuringVramObject userd;           // VRAM only, through BAR2
  NvTuringVramObject method_buffer;   // VRAM only, its BAR2 address in the instance block
  uint64_t userd_va = 0, method_va = 0;   // BAR2 addresses (0: not mapped)
  driver::DmaBuffer gpfifo, push, fence;
  uint64_t gpfifo_va = 0, push_va = 0, fence_va = 0;   // kernel space addresses (0: not mapped)
  nv_memfifo::NvMemFifoAddressSpace* user_space = nullptr;   // a user channel's space (its ring, push and fence are mapped there)
  bool user_mapped[3] = {};           // ring, push, fence mapped into user_space
  Optional<driver::RegisterWindow> userd_window;
  NvTuringSysmemSpace fence_space;
  uint64_t push_tail = 0;             // bytes of the push buffer used since it last wrapped
  uint32_t runlist = 0;               // index in the FIFO's runlists
  uint32_t killed_causes = 0;         // kNvTuringKill* from the recovery
  bool used = false, in_table = false;
};

// A copy channel in a client's address space (17).
struct NvTuringUserChannelRequest {
  uint8_t copy_instance = 0;
  nv_memfifo::NvMemFifoAddressSpace* space = nullptr;   // initialised by nv_turing_space_init over the host's instance memory
  uint64_t va = 0;                    // kNvTuringUserChannelVaBytes of the space, 4 KiB aligned, unmapped, below 2^40 (10.2, 10.4)
};

struct NvTuringHostCounts {
  uint64_t faults = 0;            // fault-buffer entries drained
  uint64_t bar_rebinds = 0;       // BAR1/BAR2 rebinds after a fault on them (9.7)
  uint64_t ifb_faults = 0;
  uint64_t channels_killed = 0;
  uint64_t engines_to_reinit = 0; // engines recovery reset (bits OR-ed; GR's re-initialisation is B8's)
};

class NvTuringHost final : private INvTuringFaultSink, private INvTuringRecoveryEvents {
 public:
  explicit NvTuringHost(allocators::IAllocator& allocator);
  ~NvTuringHost() { stop(); }
  NvTuringHost(const NvTuringHost&) = delete;
  NvTuringHost& operator=(const NvTuringHost&) = delete;

  // 7.2 steps 1 to 6 and 9 in order. On failure everything done is undone and the result names the step.
  [[nodiscard]] NvTuringHostResult start(const NvTuringHostSetup& setup);
  // Destroys the kernel channels and undoes start() in reverse order.
  void stop();
  bool running() const { return running_; }

  // 15 for the non-GSP path: waits (2 s) for every kernel channel's last fence, then stops. The channels do not survive: resume is a new
  // start() (there are no objects yet whose content would need to survive in VRAM, see the status file, K2). Timeout when a channel did
  // not go idle (the host is stopped anyway).
  [[nodiscard]] NvTuringFifoStatus suspend();

  // ---- 7.2 step 7: FECS and GPCCS through the ACR (NvTuringAcr) ----
  // Run after start() on chips with a graphics engine. Kept apart from start(): when it fails (no firmware files, a refusal of the
  // secure boot) the copy channels stay usable and the result says why graphics is not there. `gr` is the loaded graphics set of the
  // chip (GA10x takes the FECS/GPCCS code from it). Unsupported (step None) when the host is not running. stop() and suspend() undo it
  // first (SEC2's UNLOAD, the HS unload image), before the instance memory goes.
  [[nodiscard]] NvTuringAcrResult start_ctxsw(driver::IFirmwareSource& firmware, const NvTuringGrFirmware* gr);
  NvTuringAcr& acr() { return acr_; }

  // ---- 7.2 steps 7 and 8 together, in nouveau's order (the GR registers before the context-switch firmware starts) ----
  // init_graphics(), start_ctxsw() and make_golden() with FECS through the ACR's falcons and its reported context size. Unsupported (step
  // None) when the host is not running, the chip has no graphics, or graphics or the ACR is running already. On failure what this call
  // did is undone (the ACR stopped, the buffers given back) and the result names the step; the copy channels keep running.
  [[nodiscard]] NvTuringGraphicsResult start_graphics(driver::IFirmwareSource& firmware, const NvTuringGrFirmware& gr);
  // The topology (MaxwellPascal 7.8) and the GR init of 7.3 with the ZBC defaults; GR's idle wait reads its engine status register.
  [[nodiscard]] NvTuringGraphicsResult init_graphics(const NvTuringGrFirmware& gr);
  // The golden context with `fecs` (running) after init_graphics(): the global buffers, the golden channel, 7.10 "Golden context" and
  // the image (`image_bytes`, FECS's context size) kept. Unsupported before init_graphics() or once a golden image exists.
  [[nodiscard]] NvTuringGraphicsResult make_golden(const NvTuringGrFirmware& gr, INvTuringGrCtxFecs& fecs, uint32_t image_bytes);
  // Gives the global buffers and the golden image back (stop() and suspend() do it before the instance memory goes).
  void stop_graphics();
  bool graphics_ready() const { return golden_ready_; }
  ConstByteView golden_image() const { return golden_.view(); }
  const NvTuringGrCtxBuffers& gr_buffers() const { return gr_va_; }
  const NvTuringGrCtxSizes& gr_sizes() const { return gr_sizes_; }
  const NvTuringGrTopology& gr_topology() const { return gr_topo_; }
  // GR's engine status register for the idle wait (Turing: PFIFO ENGINE_STATUS 0x002640 + 8 e; GA10x: runlist + 0x200 + 0x40 e), 0 when
  // the FIFO has no graphics runlist.
  uint32_t gr_engine_status() const;

  // ---- Kernel channels ----
  // A copy channel on the runlist of copy engine `instance` (a runlist of its own: not the GRCOPY of the graphics runlist). Unsupported
  // when the chip has no such engine on its own runlist; NoRoom when every kernel channel is taken; Failed when memory ran out.
  [[nodiscard]] NvTuringFifoStatus create_copy_channel(uint8_t instance, NvTuringHostChannel** out);
  // Teardown of 10.8 and every resource of the channel. BadArgument for a channel this host does not hold.
  [[nodiscard]] NvTuringFifoStatus destroy_channel(NvTuringHostChannel* channel);
  // Copies `words` (methods for the channel's engine, 10.5) into the push buffer, appends the kernel's fence and submits them as one
  // main-level GPFIFO entry; `*sequence` is the fence value that says it finished. NoRoom for more words than the push buffer holds (or a
  // ring that stays full), Killed after recovery.
  [[nodiscard]] NvTuringFifoStatus submit(NvTuringHostChannel& channel, ArrayView<const uint32_t> words, uint32_t* sequence);
  [[nodiscard]] NvTuringFifoStatus wait(NvTuringHostChannel& channel, uint32_t sequence, uint64_t timeout_us);

  // ---- User channels and the user API's memory (17) ----
  // A copy channel like create_copy_channel's (not privileged, RAMFC subdevice bit 0), in `request.space`, with a 1024-entry ring.
  // BadArgument for a missing space, a block that is not aligned, crosses 2^40 or is mapped already.
  [[nodiscard]] NvTuringFifoStatus create_user_channel(const NvTuringUserChannelRequest& request, NvTuringHostChannel** out);
  // The client's GPFIFO entries (main level, as nvmf_uapi_exec built them) followed by one entry with the kernel's fence, in one
  // reservation and one doorbell; `*sequence` says when all of it finished. NoRoom when the entries and the fence do not fit the ring
  // (or it stays full), BadArgument for an entry the class cannot carry, Killed after recovery.
  [[nodiscard]] NvTuringFifoStatus submit_entries(NvTuringHostChannel& channel, ArrayView<const nv_memfifo::NvMemFifoGpEntry> entries,
                                                  uint32_t* sequence);
  // 9.5 after a change of a space the host does not own (a client's): the TLB invalidation of its page directory. Dead when PRAMIN
  // failed writing the tables, otherwise the result of the invalidation.
  [[nodiscard]] NvTuringMemStatus invalidate(const nv_memfifo::NvMemFifoAddressSpace& space, NvTuringTlbReason reason);
  // A VRAM range mapped through BAR1 for the CPU, with `kind` (4 KiB pages; the uncompressed kind of a compressed one): its BAR1 offset.
  // Empty when BAR1's address space is full or the tables could not be written.
  [[nodiscard]] Optional<uint64_t> bar1_map(uint64_t vram, uint64_t bytes, uint8_t kind);
  void bar1_unmap(uint64_t offset, uint64_t bytes);
  // Zeroes `bytes` of VRAM at `vram` (both 4 KiB aligned) with the copy engine (11.8: a remapped copy whose components are CONST_A = 0)
  // on the host's own kernel copy channel, made at the first clear, and waits for it (10 s). The range is mapped into the kernel space
  // with pages of 2^page_shift bytes (where `vram` and `bytes` are aligned to them) for the copy and unmapped after it. Unsupported when
  // the chip has no copy engine on a runlist of its own, Failed when the mapping or the push failed, Timeout or Killed from the wait.
  [[nodiscard]] NvTuringFifoStatus clear_vram(uint64_t vram, uint64_t bytes, uint8_t page_shift);
  // The GPU's time in ns (6: USERMODE_TIME_HI, LO, HI, retried while the high words differ). Empty when the GPU reads as gone.
  [[nodiscard]] Optional<uint64_t> gpu_time_ns();
  // Users told before the host stops. False when the table is full.
  [[nodiscard]] bool add_user(INvTuringHostUser* user);
  void remove_user(INvTuringHostUser* user);
  const NvTuringChip& chip() const { return chip_; }
  driver::IRegisterSpace* bar0() const { return bar0_; }
  driver::ITimeSource* time() const { return time_; }
  uint64_t bar1_size() const { return bar1_bytes_; }

  // What start() built, for the tests and the boot log.
  NvTuringInstmem& instmem() { return instmem_; }
  const NvTuringFifo& fifo() const { return fifo_; }
  NvTuringRecovery& recovery() { return recovery_; }
  const nv_memfifo::NvMemFifoVram& vram() const { return vram_; }
  const NvTuringVprResult& vpr() const { return vpr_; }
  uint64_t bar2_block() const { return bar2_block_.address; }
  uint64_t bar1_block() const { return bar1_block_.address; }
  uint64_t fault_buffer_va() const { return fault_va_; }
  uint32_t fault_vector() const { return fault_.vector(); }
  const nv_memfifo::NvMemFifoAddressSpace* kernel_space() const { return kernel_space_.has_value() ? &kernel_space_.value() : nullptr; }
  const nv_memfifo::NvMemFifoAddressSpace* bar2_space() const { return bar2_space_.has_value() ? &bar2_space_.value() : nullptr; }
  NvTuringHostCounts counts() const;
  uint32_t channels() const;

 private:
  struct RunlistStore {
    NvTuringRunlist runlist;
    NvTuringVramObject buffers[2];
    NvTuringRunlistMember members[kNvTuringHostChannels];
    nv_memfifo::NvMemFifoRunlistItem scratch[2 * kNvTuringHostChannels];
    bool ready = false;
  };

  NvTuringHostResult fail(NvTuringHostStep step, const char* text);
  [[nodiscard]] bool setup_fb();
  [[nodiscard]] NvTuringMemStatus bind_bar(uint32_t bar);
  [[nodiscard]] NvTuringMemStatus setup_bars();
  [[nodiscard]] bool setup_fault();
  [[nodiscard]] bool setup_runlists();
  [[nodiscard]] bool setup_interrupts();
  void teardown();

  // BAR2 and kernel-space mappings (4 KiB pages), with the TLB flush of 9.5 or 16 after them.
  [[nodiscard]] Optional<uint64_t> bar2_map(nv_memfifo::NvMemFifoAperture aperture, uint64_t physical, uint64_t bytes);
  void bar2_unmap(uint64_t va, uint64_t bytes);
  [[nodiscard]] Optional<uint64_t> kernel_map(uint64_t bus, uint64_t bytes, nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::SystemCoherent,
                                              uint8_t page_shift = 12, bool privileged = false);
  void kernel_unmap(uint64_t va, uint64_t bytes);
  void release_channel(NvTuringHostChannel& channel);
  [[nodiscard]] NvTuringFifoStatus create_channel_locked(uint8_t instance, const NvTuringUserChannelRequest* user, NvTuringHostChannel** out);
  [[nodiscard]] bool user_map(NvTuringHostChannel& channel, uint32_t which, uint64_t va, const driver::DmaBuffer& buffer);
  void tell_users();
  [[nodiscard]] NvTuringFifoStatus clear_locked(uint64_t va, uint64_t bytes);

  // INvTuringFaultSink (interrupt context).
  void fault(const NvTuringFault& fault) override;
  // INvTuringRecoveryEvents (deferred work, channel lock held).
  void channel_killed(NvTuringChannel& channel, uint32_t causes) override;
  void runlist_recovered(const NvTuringRunlistInfo& runlist, uint32_t engines_reset, NvTuringFifoStatus result) override;

  static bool fault_fast(void* self, uint32_t vector);
  static void fault_work(void* self, uint32_t vector);

  allocators::IAllocator& allocator_;
  NvTuringChip chip_{};
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::IRegisterSpace* bar2_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  NvTuringIrq* irq_ = nullptr;
  uint64_t bar1_bytes_ = 0, bar2_bytes_ = 0;
  nv_memfifo::NvMemFifoVram vram_{};
  NvTuringVprResult vpr_{};
  const NvTuringEngines* engines_ = nullptr;
  NvTuringInstmem instmem_;
  NvTuringAcr acr_;   // after instmem_: its VRAM goes back before the instance memory is shut down
  driver::DmaBuffer flush_page_;
  NvTuringVramObject debug_[2];
  Optional<nv_memfifo::NvMemFifoAddressSpace> bar2_space_, bar1_space_, kernel_space_;
  NvTuringVramObject bar2_block_, bar1_block_;
  bool bar2_bound_ = false, bar1_bound_ = false;
  RangeAllocator<256> bar2_va_;
  RangeAllocator<256> kernel_va_;
  RangeAllocator<1024> bar1_va_;
  kernel::Mutex mmu_lock_;            // TLB invalidations and the BAR1 space (taken after the channel lock)
  kernel::Mutex users_lock_;
  INvTuringHostUser* users_[kNvTuringHostUsers] = {};
  kernel::Mutex clear_lock_;          // the clearing channel (taken before the channel lock)
  NvTuringHostChannel* clear_channel_ = nullptr;
  NvTuringFaultBuffer fault_;
  driver::DmaBuffer fault_memory_;
  uint64_t fault_va_ = 0;
  bool fault_vector_added_ = false;
  NvTuringFifo fifo_;
  RunlistStore runlists_[kNvTuringMaxRunlists];
  NvTuringRecovery recovery_;
  NvTuringChannelSlot slots_[kNvTuringHostChannels];
  NvTuringFifoIrq fifo_irq_;
  NvTuringRunlistIrq runlist_irq_;
  NvTuringHostChannel channels_[kNvTuringHostChannels];
  bool running_ = false;
  // Graphics (start_graphics): the topology, the global buffers (VRAM, kernel-space VAs) and the golden image.
  NvTuringGrTopology gr_topo_{};
  NvTuringGrCtxParams gr_params_{};
  NvTuringGrCtxSizes gr_sizes_{};
  NvTuringVramObject gr_blocks_[4];
  NvTuringGrCtxBuffers gr_va_{};
  ByteBuffer golden_;
  bool gr_initialised_ = false, golden_ready_ = false;
  // Written by the fault fast routine (interrupt context), read by its work: a line of their own.
  alignas(kCacheLineBytes) uint32_t rebind_ = 0;   // bit 0 BAR1, bit 1 BAR2
  uint64_t faults_ = 0, ifb_faults_ = 0;
  alignas(kCacheLineBytes) uint64_t bar_rebinds_ = 0;   // the work (and channel lock holders) from here on
  uint64_t channels_killed_ = 0, engines_to_reinit_ = 0;
};

}  // namespace hardware::nv_turing
