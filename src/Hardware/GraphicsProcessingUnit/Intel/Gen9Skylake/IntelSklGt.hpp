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
//       load_firmware      section 8: nothing at this point (execlists need no firmware; the GuC, when wanted, is loaded once the GT
//                          runs, below); Ok
//       start_engines      steps 6 to 9: clock gating (16.5), GT workarounds (16.1), MOCS (9.4), then per engine its status page in the
//                          GGTT and the start sequence of 7.2 (with the engine workarounds and the whitelist, read back)
//       apply_workarounds  6.2: the clock-gating and GT lists, the PAT and the walker bits read back
//       create_golden_contexts  step 10: a kernel context for every engine (one shared 4-level address space); the render engine's runs
//                          the context workaround list (16.2) and the golden batch (7.4) once, and its image is kept as the template
//     after it      step 11 RC6 (IntelSklRc6), step 12 interrupts (IntelSklInterrupts, one MSI or polling), then RPS (IntelSklRps) with
//                   the ring frequency table on big core, last because its PM-bank events must survive the interrupt reset of step 12;
//                   step 13 forcewake released by IntelMemGt.
//     then, only when options.uc.load asks for it (8, 15.9: the GuC only to authenticate the HuC): the GuC and HuC through IntelSklUc
//     (GuCHuC unit), with the GGTT configured with the GuC top and floor from the start, the GuC's interrupt in bank 2 bits 31:16 and a
//     worker that runs the GuC's log reads and the full GT reset a GuC crash asks for. A GuC that does not load leaves the GT running on
//     execlists (uc_state() says why).
//   suspend()      7.5: the GuC soft-reset (CLIENT_SOFT_RESET), the engines idle (each one's kernel context switched out), interrupts off, RPS and RC6 off, IntelMemGt::suspend
//                  (engines stopped, every well released, the forcewake state cleared). Context images stay in memory.
//   resume()       7.5: IntelMemGt::resume (steps 1 and 3 to 9 again, GGTT from its shadow), then every engine loads its kernel context
//                  (the render engine's first), RC6, interrupts and RPS as at start, then the GuC loaded again.
//   reset_gt()     15.6 then 7.5: the full reset, steps 5 to 9 again (PAT, walker, workarounds, MOCS, engines), the kernel contexts
//                  loaded, then RC6 and RPS; the GGTT is kept; then the GuC reloaded (it was reset with the GT).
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
// Threading: start, stop, suspend, resume and reset_gt come from the device instance and the GuC worker; they take the life-cycle mutex. The interrupt listener runs in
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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVgpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"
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
  driver::IFirmwareSource* firmware = nullptr;   // the GuC and HuC files (8), read only when options.uc.load is set
};

struct IntelSklGtOptions {
  uint64_t context_timeout_us = 100'000;   // a kernel context (or the golden batch) must switch out within this
  uint64_t poll_interval_us = 10;
  bool reset_at_start = true;              // 7.1 step 2 ("if its state is unknown": always, unless the caller knows better)
  IntelSklUcOptions uc;                    // 8: the GuC and HuC (off by default; never for a GVT-g guest)
};

class IntelSklGt final : private intel_mem::IIntelMemGtHooks, private IIntelSklInterruptListener, private IIntelSklUcHost {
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
  // Without an interrupt line: the interrupt routine and its thread half by hand (also safe with one); the GuC's scratch events too.
  void poll();
  // Where the kernel has no threads: the GuC worker's work (a reset the GuC asked for, its log) in the caller. Takes the life-cycle mutex.
  void service();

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
  // Section 8: the GuC and HuC (null unless options.uc.load was set and the GT ran); uc_state() says why the GT runs without them.
  IntelSklUc* uc() { return uc_.get(); }
  SklUcState uc_state() const { return uc_ ? uc_->state() : SklUcState::Off; }
  // I915_PARAM_HUC_STATUS (17): the GuC unit's value; -EOPNOTSUPP when the GuC is not wanted (the HuC exists on Gen9 but is not loaded).
  int32_t huc_status() const;
  // Full GT resets run because the GuC asked for one (a crash, a fatal error or a broken channel).
  uint32_t uc_resets() const { return __atomic_load_n(&uc_resets_, __ATOMIC_ACQUIRE); }

  // The display unit (status file K1; 12, 14 handler step 4): from now on (null: no longer) the interrupt thread half runs the display's
  // routine for the shared master register and its thread half. NotReady before start() (the interrupts do not exist yet); null always
  // succeeds. The link survives suspend, resume and GT resets (12: a GT reset does not disturb the display). Takes no life-cycle lock.
  [[nodiscard]] intel_mem::MemStatus set_display(IIntelSklDisplayLink* link);
  // GT bits of the master register that the display's routine read (IGtInterrupts of the display unit): serviced by the thread half.
  void defer_interrupts(uint32_t master);
  // The display asked for its thread half.
  void request_display_service();
  // The stolen memory the driver may hand out (4: after the first 4 KiB, below the firmware's reserved area): bus addresses; false when
  // there is none (a guest, no stolen memory, a bad reserved range).
  [[nodiscard]] bool stolen_allocatable_range(uint64_t* start, uint64_t* bytes) const;
  // BAR 2 (0: no aperture).
  uint64_t aperture_bytes() const { return resources_.aperture_bytes; }

  // Client submission (IntelSklClient.hpp): whether new requests are taken (running, not in a suspend, reset or stop), and how often an
  // engine was reset (an engine reset of 15.6, or the full GT reset) since start: a request in flight across a change is lost.
  bool accepting() const { return __atomic_load_n(&accepting_, __ATOMIC_ACQUIRE); }
  uint32_t engine_generation(Engine e) const { return __atomic_load_n(&lanes_[static_cast<uint32_t>(e)].generation, __ATOMIC_ACQUIRE); }
  // Advances each time the GT is torn down (stop, a failed start, resume or reset): buffers and contexts of an earlier run are gone with its GGTT.
  uint32_t epoch() const { return __atomic_load_n(&epoch_, __ATOMIC_ACQUIRE); }

 private:
  friend class IntelSklClientBuffer;
  friend class IntelSklClientContext;
  enum class State : uint8_t { Stopped, Running, Suspended };

  // A buffer the GPU reaches through the GGTT. `epoch` is the run it was bound in (release() unbinds it only in that run).
  struct GpuBuffer {
    driver::DmaBuffer memory;
    uint64_t ggtt = 0;
    bool bound = false;
    uint32_t epoch = 0;
  };
  // One engine's client submission lane: the lock that serialises ELSP writes of client contexts against each other and against the
  // life-cycle operations (lock order: lifecycle_ before a lane), and the engine's reset generation. Each on its own line: different
  // engines are fed from different cores.
  struct alignas(kCacheLineBytes) Lane {
    kernel::Mutex lock;
    uint32_t generation = 0;   // atomic
  };
  static_assert(alignof(Lane) == kCacheLineBytes && sizeof(Lane) % kCacheLineBytes == 0, "a lane fills whole cache lines");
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
  void on_guc_events(uint16_t vector) override;
  // IIntelSklUcHost.
  [[nodiscard]] bool uc_default_image(Engine engine, ByteView out) const override;
  void uc_reset_wanted() override;
  void uc_work_wanted() override;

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
  [[nodiscard]] intel_mem::MemStatus reset_gt_locked();
  void start_uc();
  void uc_running(SklUcState state);
  static void uc_worker(void* context);
  void run_uc_worker();
  bool uc_wanted() const { return options_.uc.load && !resources_.vgpu; }
  void power_down();
  void drain_engine(Engine engine);
  // Client lanes closed (every lane lock taken in engine order, accepting() false; `reset` also bumps every engine's generation) or
  // opened again. Called with lifecycle_ held.
  void close_lanes(bool reset);
  void open_lanes();
  // The status buffer of `engine` processed and its completions counted, for a client that waits without interrupts. With the lane held.
  void drain_csb(Engine engine);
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
  UniquePointer<IntelSklUcGgtt> uc_ggtt_;         // 8: the GuC's GGTT memory
  UniquePointer<IntelSklUcForcewake> uc_forcewake_;
  UniquePointer<IntelSklUc> uc_;
  driver::DeferredWork uc_work_;                  // the GuC's reset requests and log reads
  kernel::Mutex lifecycle_;                       // start, stop, suspend, resume, reset_gt and the GuC worker
  uint32_t uc_reset_pending_ = 0;                 // atomic
  uint32_t uc_resets_ = 0;                        // atomic
  Lane lanes_[kEngineCount];
  kernel::Mutex vm_lock_;                     // client mappings in the kernel address space (IntelSklClientBuffer)
  uint32_t accepting_ = 0;                    // atomic bool: see accepting()
  uint32_t epoch_ = 0;                        // atomic: see epoch()
  uint32_t next_software_id_ = 0;             // atomic: client context IDs (IntelSklClientContext)
  uint64_t completions_[kEngineCount] = {};   // atomic
  uint32_t engine_resets_ = 0;                // atomic
  uint32_t lost_engines_ = 0;                 // atomic: EngineMask of engines whose reset failed
};

}  // namespace hardware::intel_skl
