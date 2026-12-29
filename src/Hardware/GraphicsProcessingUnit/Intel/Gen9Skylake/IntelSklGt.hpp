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

// One Gen9 GT from cold start to running, suspended, resumed, reset and stopped (docs/Hardware/Intel/Gen9Skylake.md 7.1, 7.5, 15.6),
// with the memory-and-submission unit's IntelMemGt running the shared order and this class as its IIntelMemGtHooks:
//
//   start()
//     7.1 step 1   forcewake cleared (IntelMemForcewake::reset) and every well held
//         step 2   full GT reset (IntelSklReset: the engines stopped with the 100 ms timeout, GDRST bit 0, three attempts)
//         step 3   fuses (IntelSklTopology) and the timestamp clock (IntelSklFrequency)
//         step 4   the memory layout (configuration words 0x50 / 0x5C, STOLEN_RESERVED), the scratch page and the GGTT configuration
//                  (IntelSklMemory: every unused entry at scratch, the firmware framebuffer kept, no GuC)
//     IntelMemGt::initialize: forcewake again, stolen probe, GGTT, private PAT and the page-walker bits (step 5), then the hooks:
//       load_firmware      section 8: nothing (no GuC or HuC for execlists; I7 in the status file); Ok
//       start_engines      steps 6 to 9: clock gating (16.5), GT workarounds (16.1), MOCS (9.4), then per engine its status page in the
//                          GGTT and the start sequence of 7.2 (with the engine workarounds and the whitelist, read back)
//       apply_workarounds  6.2: the clock-gating and GT lists, the PAT and the walker bits read back
//       create_golden_contexts  step 10: a kernel context for every engine (one shared 4-level address space); the render engine's runs
//                          the context workaround list (16.2) and the golden batch (7.4) once, and its image is kept as the template
//     after it      step 11 RC6 (IntelSklRc6), step 12 interrupts (IntelSklInterrupts, one MSI or polling), then RPS (IntelSklRps) with
//                   the ring frequency table on big core, last because its PM-bank events must survive the interrupt reset of step 12;
//                   step 13 forcewake released by IntelMemGt.
//   suspend()      7.5: the engines idle (each one's kernel context switched out), interrupts off, RPS and RC6 off, IntelMemGt::suspend
//                  (engines stopped, every well released, the forcewake state cleared). Context images stay in memory.
//   resume()       7.5: IntelMemGt::resume (steps 1 and 3 to 9 again, GGTT from its shadow), then every engine loads its kernel context
//                  (the render engine's first), RC6, interrupts and RPS as at start.
//   reset_gt()     15.6 then 7.5: the full reset, steps 5 to 9 again (PAT, walker, workarounds, MOCS, engines), the kernel contexts
//                  loaded, then RC6 and RPS; the GGTT is kept.
//   stop()         everything off and given back; safe in every state.
//
// As a GVT-g guest (15.8; resources.vgpu): forcewake requests are answered by IntelSklVgpuWells instead of the host (rule 5), the GTT
// window passes only the vGPU's two ranges (IntelSklVgpuGtt), no firmware framebuffer is kept, the ranges are checked against the
// aperture and the GGTT (rule 3, step Vgpu) and everything outside them is reserved in the GGTT before the first allocation (the
// ballooning), the kernel address space is announced to the host (code 4, and code 5 when it goes) and uses 4 KiB pages unless the
// huge-page capability is set (rule 2), and RC6 is never enabled (rule 5). policy() says what the layers above must leave out
// (semaphores, preemption, time slicing).
//
// A failing step undoes everything before it: failed_step() names it and failed_status() says why.
//
// Threading: start, stop, suspend, resume and reset_gt come from the device instance (one at a time). The interrupt listener runs in
// the interrupt thread half while the GT runs: it processes status buffers, counts completions, hands PM events to RPS and resets an
// engine that reports an instruction error. stop() and suspend() uninstall the interrupts (and with them the thread half) first.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVgpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_skl {

// The steps of start() in their order, for failed_step() and the instance's status text.
enum class SklGtStep : uint8_t {
  None,
  Sanitize,        // 7.1 step 1: forcewake
  Reset,           // step 2
  Topology,        // step 3: fuses
  Clocks,          // step 3: timestamp clock
  Memory,          // step 4: memory layout and GGTT configuration
  Vgpu,            // 15.8 rule 3: the vGPU's GGTT ranges do not fit the aperture and the GGTT, or the ballooning failed
  Buffers,         // scratch page, status pages, kernel contexts: out of memory or above the 39-bit DMA limit
  BringUp,         // IntelMemGt (mem_step() says which of its steps)
  Rc6,             // step 11
  Interrupts,      // step 12
  Rps,             // step 11
  KernelContexts,  // resume and reset: an engine did not load its kernel context
  Running,
};
const char* skl_gt_step_name(SklGtStep step);

struct IntelSklGtResources {
  IntelSklIdentity identity;
  driver::IRegisterSpace* bar0 = nullptr;     // BAR 0, the whole 16 MiB (registers, then the GGTT entries)
  driver::IRegisterSpace* config = nullptr;   // the configuration space of 0:2.0 (IntelSklConfigSpace)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  uint64_t aperture_bytes = 0;                // BAR 2 (0: no aperture)
  uint64_t framebuffer_start = 0;             // the firmware framebuffer's GGTT range, kept (bytes 0: none)
  uint64_t framebuffer_bytes = 0;
  bool vgpu = false;                          // a GVT-g guest (15.8): vgpu_info is the PVINFO page, its capabilities checked (rule 2)
  IntelSklVgpuInfo vgpu_info;
};

struct IntelSklGtOptions {
  uint64_t context_timeout_us = 100'000;   // a kernel context (or the golden batch) must switch out within this
  uint64_t poll_interval_us = 10;
  bool reset_at_start = true;              // 7.1 step 2 ("if its state is unknown": always, unless the caller knows better)
};

class IntelSklGt final : private intel_mem::IIntelMemGtHooks, private IIntelSklInterruptListener {
 public:
  static constexpr uint32_t kKernelRingBytes = 16 * 1024;
  static constexpr uint32_t kPage = 4096;

  IntelSklGt(const IntelSklGtResources& resources, const IntelSklGtOptions& options);
  ~IntelSklGt() { stop(); }
  IntelSklGt(const IntelSklGt&) = delete;
  IntelSklGt& operator=(const IntelSklGt&) = delete;

  // 7.1. `lines` and `target` may be null (the GT is then polled: poll()). Busy when running; BadArgument without a register space, a
  // time source or an allocator. On failure nothing is left enabled or allocated.
  [[nodiscard]] intel_mem::MemStatus start(driver::IInterruptLines* lines, IIntelSklMessageTarget* target);
  // Everything off, every buffer given back. Safe in every state.
  void stop();
  // 7.5. NotReady unless running. The GT is quiet afterwards even when it did not answer (the status says so).
  [[nodiscard]] intel_mem::MemStatus suspend();
  // 7.5. NotReady unless suspended. On failure the GT is stopped (nothing enabled) and must be started again.
  [[nodiscard]] intel_mem::MemStatus resume();
  // 15.6 full reset and the re-initialisation of 7.5. NotReady unless running. On failure the GT is stopped.
  [[nodiscard]] intel_mem::MemStatus reset_gt();
  // Without an interrupt line: the interrupt routine and its thread half by hand (also safe with one).
  void poll();

  bool running() const { return state_ == State::Running; }
  bool suspended() const { return state_ == State::Suspended; }
  SklGtStep failed_step() const { return failed_step_; }
  intel_mem::GtStep mem_step() const { return mem_step_; }
  intel_mem::MemStatus failed_status() const { return failed_status_; }

  const IntelSklIdentity& identity() const { return identity_; }
  const IntelSklTopology& topology() const { return topology_; }
  const IntelSklTimestamp& timestamp() const { return timestamp_; }
  const intel_mem::StolenLayout& stolen() const { return layout_; }
  EngineMask engines() const { return topology_.engines; }
  bool interrupts_delivered() const { return interrupts_ && interrupts_->delivered(); }
  bool rc6_enabled() const { return rc6_on_; }
  bool rps_enabled() const { return rps_on_; }
  // The golden render image (7.1 step 10), valid while running.
  const intel_mem::IntelMemGoldenContext* golden() const { return golden_.get(); }
  // The parts, for the layers above and the tests (null before start() and after stop()).
  intel_mem::IntelMemUncore* uncore() { return uncore_.get(); }
  intel_mem::IntelMemGgtt* ggtt() { return ggtt_.get(); }
  IntelSklEngine* engine(Engine e) { return engines_[static_cast<uint32_t>(e)].get(); }
  IntelSklInterrupts* interrupts() { return interrupts_.get(); }
  IntelSklRps* rps() { return rps_.get(); }
  IntelSklRc6* rc6() { return rc6_.get(); }
  IntelSklAddressSpace* kernel_vm() { return vm_.get(); }
  // 15.8: running as a GVT-g guest, the rules the layers above follow, and the guest's parts (null on real hardware).
  bool vgpu() const { return resources_.vgpu; }
  const IntelSklGuestPolicy& policy() const { return policy_; }
  IntelSklVgpuChannel* vgpu_channel() { return channel_.get(); }
  IntelSklVgpuGtt* vgpu_gtt() { return vgpu_gtt_.get(); }
  IntelSklVgpuWells* vgpu_wells() { return wells_.get(); }
  // The GGTT spans reserved by the ballooning (empty on real hardware).
  ArrayView<const VgpuSpan> balloon() const { return ArrayView<const VgpuSpan>(balloon_).first(balloon_count_); }
  // An engine's kernel context: its image and ring (CPU views) and GGTT addresses.
  struct KernelContextView {
    ArrayView<uint32_t> image, ring;
    uint64_t image_ggtt = 0, ring_ggtt = 0;
    uint32_t tail = 0;
  };
  [[nodiscard]] bool kernel_context(Engine e, KernelContextView* out) const;
  // Events seen by the listener.
  uint64_t completions(Engine e) const { return __atomic_load_n(&completions_[static_cast<uint32_t>(e)], __ATOMIC_ACQUIRE); }
  uint32_t engine_resets() const { return __atomic_load_n(&engine_resets_, __ATOMIC_ACQUIRE); }
  uint32_t lost_engines() const { return __atomic_load_n(&lost_engines_, __ATOMIC_ACQUIRE); }

 private:
  enum class State : uint8_t { Stopped, Running, Suspended };

  // A buffer the GPU reaches through the GGTT.
  struct GpuBuffer {
    driver::DmaBuffer memory;
    uint64_t ggtt = 0;
    bool bound = false;
  };
  struct KernelContext {
    explicit KernelContext(const intel_mem::IntelMemDevice& device) : context(device) {}
    GpuBuffer image, ring;
    intel_mem::IntelMemLogicalContext context;
    uint32_t tail = 0;
    uint32_t software_id = 0;
  };

  // IIntelMemGtHooks.
  [[nodiscard]] intel_mem::MemStatus load_firmware(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus start_engines(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override {}
  // IIntelSklInterruptListener.
  void on_engine_events(Engine engine, uint16_t events) override;
  void on_engine_error(Engine engine, uint32_t eir, bool hang) override;
  void on_pm_events(uint16_t events) override;

  [[nodiscard]] intel_mem::MemStatus fail(SklGtStep step, intel_mem::MemStatus status);
  [[nodiscard]] intel_mem::MemStatus prepare();
  [[nodiscard]] intel_mem::MemStatus allocate(GpuBuffer& buffer, uint64_t bytes, intel_mem::CacheLevel cache);
  void release(GpuBuffer& buffer);
  [[nodiscard]] intel_mem::MemStatus program_gt();
  [[nodiscard]] intel_mem::MemStatus start_engine_objects();
  [[nodiscard]] intel_mem::MemStatus create_kernel_context(Engine engine);
  [[nodiscard]] intel_mem::MemStatus run_kernel_context(Engine engine, bool force_restore);
  [[nodiscard]] intel_mem::MemStatus load_kernel_contexts();
  [[nodiscard]] intel_mem::MemStatus power_up();
  [[nodiscard]] intel_mem::MemStatus power_up_held(SklGtStep* step);
  [[nodiscard]] intel_mem::MemStatus early_steps(SklGtStep* step);
  [[nodiscard]] intel_mem::MemStatus reprogram_after_reset(SklGtStep* step);
  [[nodiscard]] intel_mem::MemStatus balloon_vgpu();
  void power_down();
  void drain_engine(Engine engine);
  void teardown();

  IntelSklIdentity identity_;
  intel_mem::IntelMemDevice device_;
  IntelSklGtResources resources_;
  IntelSklGtOptions options_;
  State state_ = State::Stopped;
  SklGtStep failed_step_ = SklGtStep::None;
  intel_mem::GtStep mem_step_ = intel_mem::GtStep::None;
  intel_mem::MemStatus failed_status_ = intel_mem::MemStatus::Ok;

  driver::IInterruptLines* lines_ = nullptr;
  IIntelSklMessageTarget* target_ = nullptr;

  IntelSklGuestPolicy policy_;
  UniquePointer<IntelSklVgpuWells> wells_;       // guest: the wells answered here (rule 5)
  UniquePointer<IntelSklVgpuGtt> vgpu_gtt_;      // guest: the GTT window restricted to the vGPU's ranges
  UniquePointer<IntelSklVgpuChannel> channel_;   // guest: notifications to the host
  VgpuSpan balloon_[kMaxBalloonSpans];
  uint32_t balloon_count_ = 0;
  bool ppgtt_announced_ = false;                 // guest: the kernel address space was announced (code 4)
  bool balloon_failed_ = false;                  // guest: start_engines failed at the ballooning
  UniquePointer<intel_mem::IntelMemForcewake> forcewake_;
  UniquePointer<intel_mem::IntelMemUncore> uncore_;
  UniquePointer<IntelSklBar0> split_;
  UniquePointer<intel_mem::IntelMemTlb> tlb_;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt_;
  UniquePointer<intel_mem::IntelMemPcode> pcode_;
  UniquePointer<intel_mem::IntelMemGt> gt_;
  UniquePointer<IntelSklReset> reset_;
  UniquePointer<IntelSklInterrupts> interrupts_;
  UniquePointer<IntelSklRc6> rc6_;
  UniquePointer<IntelSklRps> rps_;
  UniquePointer<IntelSklAddressSpace> vm_;
  UniquePointer<IntelSklEngine> engines_[kEngineCount];
  UniquePointer<KernelContext> contexts_[kEngineCount];
  GpuBuffer scratch_;
  GpuBuffer status_pages_[kEngineCount];
  GpuBuffer indirect_;          // the render engine's indirect-context batch page (10.4), its last dword the L3SQCREG4 scratch
  uint32_t indirect_bytes_ = 0;
  GpuBuffer golden_batch_;      // 7.4
  UniquePointer<intel_mem::IntelMemGoldenContext> golden_;

  IntelSklTopology topology_;
  IntelSklTimestamp timestamp_;
  intel_mem::StolenLayout layout_;
  intel_mem::GgttConfig ggtt_config_;
  IntelSklWaList gt_list_;      // 16.1 and 16.5
  bool rc6_on_ = false, rps_on_ = false;
  uint64_t completions_[kEngineCount] = {};   // atomic
  uint32_t engine_resets_ = 0;                // atomic
  uint32_t lost_engines_ = 0;                 // atomic: EngineMask of engines whose reset failed
};

}  // namespace hardware::intel_skl
