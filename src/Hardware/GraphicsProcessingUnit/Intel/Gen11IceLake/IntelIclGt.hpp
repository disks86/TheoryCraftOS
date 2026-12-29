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

// One Gen11 GT from reset to "a request can run", and back (docs/Hardware/Intel/Gen11IceLake.md 7.1, 14, 15.5, 18), built from the unit's
// parts and intel_mem's IntelMemGt (whose hooks this class implements). The order of 7.1:
//
//   2      the device is identified by the caller (IclDevice); pre-production Ice Lake is refused.
//   3, 4   forcewake reset, the fuses and the topology (boot_topology), then the GT's own forcewake object with the wells of fused-off
//          engines left out (6.1), steering, the clocks measured once (7.2, 18 item 10).
//   5      sanitise: an engine left running by the firmware (RING_CTL "ring valid" set) is stopped by a full GT reset (15.5).
//   6      the interrupt tree reset (14.2); the MSI line is the caller's (IntelIclInstance), the fast routine and thread half are here.
//   7      memory (4, 9.1): GMCH control, stolen memory, the aperture; the firmware framebuffer's GGTT range read from the enabled
//          primary planes (PLANE_CTL / PLANE_SURF / PLANE_STRIDE / PLANE_SIZE of pipes A to C) and kept.
//   7-13   IntelMemGt::initialize(): forcewake reset and held, the stolen probe, the GGTT cleared to the scratch page, PAT and the GTT
//          workarounds, then the hooks: (9) no GuC/HuC (8: not loaded by default), (8, 10) the GT workarounds and every engine (7.4),
//          (11) the L3 MOCS table and the verification of what was written, (12) a kernel context per engine with a first request (the
//          16.3 block on the render engine) that is run to completion and saved as the engine class's default image.
//   13     interrupts enabled (14.2), RC6 (15.1), RPS (15.2).
//   9 (8)  only when IclGtOptions::uc asks for it: the GuC and HuC (IntelIclUc), loaded once the GT runs, because the GuC's golden
//          contexts (GuCHuC.md 7.1 step 6.5) are the default images of step 12. A GuC that does not load leaves the GT on execlists.
//   14     the display is not this class's: IntelIclDisplay brings it up after start() and links itself in (set_display()).
//
// A failing step undoes what came before it (nothing left enabled, every buffer released): failed_step() names it.
//
// Full GT reset (15.5, checklist J2): reset_and_reinitialize() stops every engine, resets the GT, then redoes "the GT workarounds, MOCS,
// PAT and every engine's initialisation" and fails every outstanding request (their fences signal Failed). It is what a scheduler's
// NeedsGtReset leads to.
//
// Threading: start, stop, suspend, resume and reset_and_reinitialize take the GT's mutex. on_interrupt() is the fast routine (registers
// and atomics only); service() is its thread half (a DeferredWork started here) and is also pumped from poll() and wait(). Lock order: GT
// mutex, then a scheduler's, then its engine's; service() takes no GT mutex and checks running() first.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_icl {

// ---------------------------------------------------------------- 7.1 step 7: the firmware framebuffer

inline constexpr uint32_t kPlaneCtl = 0x70180, kPlaneStride = 0x70188, kPlaneSize = 0x70190, kPlaneSurf = 0x7019C;
inline constexpr uint32_t kPipeBlockStride = 0x1000;
inline constexpr uint32_t kDisplayPipes = 3;                 // 12.1: pipes A, B, C on all three platforms
inline constexpr uint32_t kPlaneEnable = 1u << 31;
inline constexpr RegisterField kPlaneTiling{10, 3};          // PLANE_CTL 12:10
inline constexpr RegisterField kPlaneStrideUnits{0, 10};     // PLANE_STRIDE 9:0 (Gen11IceLake.RegisterAccess.md)
inline constexpr RegisterField kPlaneHeight{16, 13};         // PLANE_SIZE 28:16, the height minus one
inline constexpr uint32_t kPlaneSurfaceMask = 0xFFFFF000u;   // PLANE_SURF 31:12

struct IclFirmwareFramebuffer {
  uint64_t start = 0;   // GGTT address (page aligned); bytes 0: no plane is scanning out
  uint64_t bytes = 0;
  uint32_t planes = 0;  // how many enabled primary planes the range covers
};
// The bytes a firmware plane scans: the stride in its units (64 bytes linear, 512 X-tiled, 128 Y/Yf-tiled: DisplaySkylakeAndLater.md
// "Stride register value") times the height, rounded up to whole tile rows (8 rows X, 32 rows Y/Yf). False for a tiling code the
// document gives no stride unit for.
[[nodiscard]] bool firmware_plane_bytes(uint32_t plane_ctl, uint32_t plane_stride, uint32_t plane_size, uint64_t* bytes);
// The GGTT range every enabled primary plane of pipes A to C scans (their union, in pages). Dead when a plane register reads all-ones;
// Invalid for a plane with a tiling the unit cannot size (the whole GGTT is then kept as it is: the caller must not clear it).
[[nodiscard]] intel_mem::MemStatus read_firmware_framebuffer(driver::IRegisterSpace& mmio, IclFirmwareFramebuffer* out);

// ---------------------------------------------------------------- the display's side of the shared interrupt (14.1, 12.8)

// What the GT's interrupt thread half calls when the display unit runs (IntelIclDisplay): the display's own routine for the shared
// master register (DisplaySkylakeAndLater's handler: it reads the master, hands the GT bits it finds to IGtInterrupts, services
// DISPLAY_INT_CTL and GU_MISC and enables the master again), then the display's thread half.
class IIclDisplayLink {
 public:
  virtual void display_interrupt() = 0;
  virtual void display_service() = 0;

 protected:
  IIclDisplayLink() = default;
  ~IIclDisplayLink() = default;
};

// ---------------------------------------------------------------- the GT

struct IclGtResources {
  IclDevice device;
  driver::IRegisterSpace* mmio = nullptr;      // BAR 0: the registers (the lower 8 MiB)
  driver::IRegisterSpace* gtt = nullptr;       // BAR 0 + 8 MiB: the GGTT entries
  IclBusResources bus;                         // BAR sizes and the configuration space
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;  // the GuC and HuC files (only read when options.uc.load is set)
};

struct IclGtOptions {
  uint32_t ring_bytes = 16 * 1024;              // each kernel context's ring (10.1: 4 KiB to 2 MiB, a power of two)
  uint64_t first_request_timeout_us = 500'000;  // the default-image request of each engine (7.1 step 12)
  uint64_t request_timeout_us = 2'000'000;      // the heartbeat's deadline for one request (10.8)
  uint64_t poll_interval_us = 100;
  bool opregion = false;                        // 14.2 enable step 6: GU_MISC bit 27
  IclUcOptions uc;                              // 8: GuC and HuC (off by default)
};

enum class IclGtStep : uint8_t {
  None,
  Identify,        // 2
  Topology,        // 3, 4
  Clocks,          // 7.2
  Sanitize,        // 5
  InterruptReset,  // 6
  Memory,          // 7
  Buffers,         // the scratch page, status pages, context images, rings, the kernel PPGTT
  BringUp,         // IntelMemGt (bring_up_step() names its step)
  Interrupts,      // 13
  Rc6,             // 13
  Rps,             // 13
  Running,
};
const char* gt_step_name(IclGtStep step);

class IntelIclGt final : private intel_mem::IIntelMemGtHooks, private IIclUcHost {
 public:
  IntelIclGt(const IclGtResources& resources, const IclGtOptions& options);
  ~IntelIclGt() { stop(); }
  IntelIclGt(const IntelIclGt&) = delete;
  IntelIclGt& operator=(const IntelIclGt&) = delete;

  // 7.1 steps 2 to 13. `interrupts_delivered`: an MSI line will call on_interrupt() (false: the unit polls). BadArgument without the
  // resources; Busy when running; else the failing step's status (failed_step()). Nothing is left enabled after a failure.
  [[nodiscard]] intel_mem::MemStatus start(bool interrupts_delivered);
  // Takes the GT down: RPS, RC6, interrupts off, every engine stopped, every outstanding request failed, everything released.
  void stop();
  // Before system sleep: outstanding requests are given `drain_us` to finish (then failed), RPS, RC6 and interrupts off, the engines
  // stopped, forcewake cleared (IntelMemGt::suspend). NotReady when not running.
  [[nodiscard]] intel_mem::MemStatus suspend(uint64_t drain_us = 500'000);
  // After wake: the GGTT from its shadow, PAT, the workarounds, every engine, MOCS and L3, then interrupts, RC6 and RPS. On failure the GT
  // is stopped and released (start() again).
  [[nodiscard]] intel_mem::MemStatus resume();

  // 15.5 full reset and J2's re-initialisation. Timeout when GDRST did not clear (the GT is then taken down: start() again).
  [[nodiscard]] intel_mem::MemStatus reset_and_reinitialize();

  // The fast interrupt routine (14.3 step 1); true when the interrupt was this GT's.
  [[nodiscard]] bool on_interrupt();
  // InterruptRoutine form (`context` is the IntelIclGt).
  static bool fast_routine(void* context) { return static_cast<IntelIclGt*>(context)->on_interrupt(); }
  // Wait loops: the fast routine by hand when no line delivers it, then the thread half when no thread runs it.
  void poll();

  // The display unit (checklist M): from now on (null: no longer) the thread half hands display events to `link`, and the interrupt tree
  // leaves DISPLAY_INT_CTL and GU_MISC to it. NotReady unless running. Waits for a thread half in progress.
  [[nodiscard]] intel_mem::MemStatus set_display(IIclDisplayLink* link);
  // GT bits of the master register that the display's routine read (IGtInterrupts): serviced by the next thread half.
  void defer_interrupts(uint32_t master);
  // The display asked for its thread half (IIntelDisplaySklHost::request_service).
  void request_display_service();
  uint32_t display_services() const { return __atomic_load_n(&display_services_, __ATOMIC_RELAXED); }

  // A kernel request on `engine`'s kernel context: `request` as emit_request() takes it (sequence, addresses and the context workaround
  // flag are filled in here). `*fence` gets its fence on the engine's scheduler. NotReady unless running; Unsupported for an engine the
  // topology lacks; NoSpace when the ring or the queue is full (wait for earlier requests).
  [[nodiscard]] intel_mem::MemStatus submit_kernel(IclEngine engine, const IclRequest& request, uint64_t* fence);
  // Waits for a fence of `engine`, polling and running the heartbeat; a scheduler that needs a full GT reset gets one.
  [[nodiscard]] driver::FenceStatus wait(IclEngine engine, uint64_t fence, uint64_t timeout_us);

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool suspended() const { return suspended_; }
  bool interrupts_delivered() const { return delivered_; }
  IclGtStep failed_step() const { return failed_step_; }
  intel_mem::MemStatus failed_status() const { return failed_status_; }
  intel_mem::GtStep bring_up_step() const { return bring_up_step_; }
  const IclDevice& device() const { return resources_.device; }
  const IclTopology& topology() const { return topology_; }
  const IclFuses& fuses() const { return fuses_; }
  const IclClocks& clocks() const { return clocks_; }
  const IclMemoryLayout& memory() const { return layout_; }
  const IclFirmwareFramebuffer& firmware_framebuffer() const { return framebuffer_; }
  bool sanitized() const { return sanitized_; }
  uint32_t full_resets() const { return __atomic_load_n(&full_resets_, __ATOMIC_RELAXED); }
  uint32_t interrupts_serviced() const { return __atomic_load_n(&serviced_, __ATOMIC_RELAXED); }
  uint32_t display_interrupts() const { return __atomic_load_n(&display_events_, __ATOMIC_RELAXED); }
  // The verification after step 11 (16, 9.4, 10.7): mismatches are reported, not fatal (the reference warns and runs on).
  const WaReport& workaround_report() const { return wa_report_; }
  // While running: the parts, for the layers above (null for an engine the topology lacks).
  IntelIclScheduler* scheduler(IclEngine engine);
  IntelIclEngine* engine(IclEngine engine);
  IntelIclContext* kernel_context(IclEngine engine);
  ConstByteView default_image(IclEngine engine) const;
  IntelIclPower* power();
  intel_mem::IntelMemGgtt* ggtt();
  intel_mem::IntelMemUncore* uncore();
  // The address space every kernel context runs in (10.2 PDP0): user batches and the buffers they name are mapped here. Not
  // synchronized: one owner maps and unmaps (the 3D device, IntelIclGraphicsDevice, which keeps to its own address range).
  IntelIclPpgtt* ppgtt();
  // The GuC and HuC (null unless IclGtOptions::uc.load was set and the GT runs); uc_state() says why the GT runs without them.
  IntelIclUc* uc();
  IclUcState uc_state() const { return static_cast<IclUcState>(__atomic_load_n(&uc_state_, __ATOMIC_ACQUIRE)); }
  // I915_PARAM_HUC_STATUS (IclI915Inputs::huc_status): the GuC/HuC unit's value; -EOPNOTSUPP when the GuC is not wanted (the
  // reference's Gen11 default), -ENOMEM when it was wanted but its objects could not be allocated.
  int32_t huc_status();

 private:
  // Everything that exists only while the GT is up: built after the topology is known.
  struct EngineSlot {
    driver::DmaBuffer status_page, image, ring;
    uint64_t status_ggtt = 0, image_ggtt = 0, ring_ggtt = 0;
    UniquePointer<IntelIclEngine> engine;
    UniquePointer<IntelIclScheduler> scheduler;
    UniquePointer<IntelIclContext> context;
    UniquePointer<intel_mem::IntelMemGoldenContext> golden;
    uint32_t next_sequence = 1;
  };
  struct Parts;

  // IIntelMemGtHooks (7.1 steps 9 to 12).
  [[nodiscard]] intel_mem::MemStatus load_firmware(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus start_engines(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override;
  // IIclUcHost
  ConstByteView uc_default_image(IclEngine engine) const override { return default_image(engine); }
  void uc_reset_wanted() override;

  void start_uc();
  void stop_uc();

  [[nodiscard]] intel_mem::MemStatus fail(IclGtStep step, intel_mem::MemStatus status);
  [[nodiscard]] intel_mem::MemStatus build_parts();
  [[nodiscard]] intel_mem::MemStatus sanitize();
  [[nodiscard]] intel_mem::MemStatus allocate_buffers();
  [[nodiscard]] intel_mem::MemStatus bind_buffers();
  [[nodiscard]] intel_mem::MemStatus build_engines();
  [[nodiscard]] intel_mem::MemStatus power_up();
  void power_down();
  void release();
  void abandon_all();
  [[nodiscard]] intel_mem::MemStatus run_first_request(IclEngine engine);
  [[nodiscard]] intel_mem::MemStatus submit_locked(IclEngine engine, const IclRequest& request, uint64_t* fence);
  [[nodiscard]] intel_mem::MemStatus reinitialize_locked();
  void dispatch(const IclInterruptEvents& events);
  void service();
  static void work_routine(void* context) { static_cast<IntelIclGt*>(context)->service(); }
  EngineSlot* slot(IclEngine engine);

  IclGtResources resources_;
  IclGtOptions options_;
  IclFuses fuses_;
  IclTopology topology_;
  IclClocks clocks_;
  IclMemoryLayout layout_;
  IclFirmwareFramebuffer framebuffer_;
  UniquePointer<Parts> parts_;
  EngineSlot slots_[kIclEngineCount];
  driver::DmaBuffer scratch_;
  driver::DeferredWork work_;
  kernel::Mutex mutex_;          // the life cycle (start, stop, suspend, resume, the full reset)
  kernel::Mutex submit_mutex_;   // kernel requests: ring space and sequence numbers of the kernel contexts
  WaReport wa_report_;
  IclGtStep failed_step_ = IclGtStep::None;
  intel_mem::MemStatus failed_status_ = intel_mem::MemStatus::Ok;
  intel_mem::GtStep bring_up_step_ = intel_mem::GtStep::None;
  bool running_ = false;         // atomic: read by the interrupt side
  bool suspended_ = false;
  bool delivered_ = false;
  bool sanitized_ = false;
  bool resuming_ = false;
  uint32_t full_resets_ = 0;
  uint32_t serviced_ = 0;
  uint32_t display_events_ = 0;
  IIclDisplayLink* display_ = nullptr;   // atomic; changed under the parts' service mutex
  bool display_requested_ = false;       // atomic
  uint32_t display_services_ = 0;
  uint8_t uc_state_ = static_cast<uint8_t>(IclUcState::Off);   // atomic
};

}  // namespace hardware::intel_icl
