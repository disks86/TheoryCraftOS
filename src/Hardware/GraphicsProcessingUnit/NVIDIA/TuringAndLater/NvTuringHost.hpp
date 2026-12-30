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
// Steps 7 and 8 (FECS and GPCCS through the ACR on SEC2, the golden context) are not part of the host: GR stays unusable on this path
// (status file B8), so only copy channels are offered.
//
// Kernel channels (10.8): copy channels in one kernel address space, each with its instance block (VRAM, written out through PRAMIN), USERD
// and the copy engine's method buffer (VRAM, mapped through BAR2), a GPFIFO ring, a push buffer and a fence slot (system memory mapped into
// the kernel space). submit() copies a push buffer segment into the channel's ring, appends the kernel's fence (10.10) and submits one
// GPFIFO entry; wait() polls the fence. Recovery (10.9) kills a channel for good: every later call answers Killed.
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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRunlistIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVpr.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_turing {

// The step of 7.2 that failed (or Done).
enum class NvTuringHostStep : uint8_t { None, Pmc, Vram, Vpr, Instmem, Fb, Bar2, Bar1, Fault, Fifo, Runlists, Interrupts, Done };
[[nodiscard]] const char* nv_turing_host_step_name(NvTuringHostStep step);

struct NvTuringHostResult {
  NvTuringHostStep step = NvTuringHostStep::None;
  const char* text = "not started";   // what went wrong, for the instance's status
  bool ok() const { return step == NvTuringHostStep::Done; }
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

inline constexpr uint32_t kNvTuringHostChannels = 16;
inline constexpr uint32_t kNvTuringHostGpfifoEntries = 64;     // 512 bytes of ring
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
  Optional<driver::RegisterWindow> userd_window;
  NvTuringSysmemSpace fence_space;
  uint64_t push_tail = 0;             // bytes of the push buffer used since it last wrapped
  uint32_t runlist = 0;               // index in the FIFO's runlists
  uint32_t killed_causes = 0;         // kNvTuringKill* from the recovery
  bool used = false, in_table = false;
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
  [[nodiscard]] Optional<uint64_t> kernel_map(uint64_t bus, uint64_t bytes);
  void kernel_unmap(uint64_t va, uint64_t bytes);
  void release_channel(NvTuringHostChannel& channel);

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
  NvTuringInstmem instmem_;
  driver::DmaBuffer flush_page_;
  NvTuringVramObject debug_[2];
  Optional<nv_memfifo::NvMemFifoAddressSpace> bar2_space_, bar1_space_, kernel_space_;
  NvTuringVramObject bar2_block_, bar1_block_;
  bool bar2_bound_ = false, bar1_bound_ = false;
  RangeAllocator<256> bar2_va_;
  RangeAllocator<256> kernel_va_;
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
  // Written by the fault fast routine (interrupt context), read by its work: a line of their own.
  alignas(kCacheLineBytes) uint32_t rebind_ = 0;   // bit 0 BAR1, bit 1 BAR2
  uint64_t faults_ = 0, ifb_faults_ = 0;
  alignas(kCacheLineBytes) uint64_t bar_rebinds_ = 0;   // the work (and channel lock holders) from here on
  uint64_t channels_killed_ = 0, engines_to_reinit_ = 0;
};

}  // namespace hardware::nv_turing
