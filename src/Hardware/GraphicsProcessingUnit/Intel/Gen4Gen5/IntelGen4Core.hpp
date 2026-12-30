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

// One Gen4/G4X/Ironlake GPU brought from the firmware's state to "a batch can run", kept running (submission, completion, hang recovery),
// suspended, resumed and stopped (docs/Hardware/Intel/Gen4Gen5.md sections 7, 9, 10, 14, 15). It owns the MemoryAndSubmission parts these
// chips use and runs the order of 7.1 through the library's IntelMemGt, with this unit's steps as the GT's hooks:
//
//   before IntelMemGt   1  BAR 0 checked against the group's layout (4) and the GTT size, the firmware's stolen range read (BSM,
//                         GMCH_CTRL) and its GTT mappings into stolen memory found, so that they are kept (the boot framebuffer).
//                       3  The chipset flush page (section 6): IFPADDR, set up first because the GGTT fill already needs the flush.
//   IntelMemGt steps    4/5 probe_stolen (G4X/ILK: PGTBL_CTL2 bit 0 cleared, PGTBL_CTL size rewritten from GMCH_CTRL) and the GTT
//                         enable and scratch fill of 7.2 (965: PGTBL_CTL bit 0 set and checked).
//   load_firmware       section 8: these chips load no firmware; nothing to do.
//   start_engines       PGTBL_CTL kept for resume (7.2 step 1); 7.1 step 4 swizzle detection (9.4); step 5 interrupt reset; step 6
//                       clock gating (7.4) and the Ironlake DISP_ARB_CTL swizzle bit (9.4); step 7 the sanitising reset (15.1;
//                       skipped on 965G/965GM unless a display side saves the display); step 8 the rings (7.3) with their status pages
//                       and the PIPE_CONTROL scratch buffer of 10.4.
//   apply_workarounds   step 9 the workarounds of 7.5; step 10 interrupts enabled (14); then on Ironlake the energy monitor (15.4) and,
//                       on mobile parts, DRPS (15.3, "after the GT is initialised"). Neither is needed to render: a failure other than
//                       a dead device is recorded (power_status()) and the start goes on.
//   golden contexts     step 11: logical contexts are not used (10.5 allows it: every batch then emits all state it depends on).
//   after IntelMemGt    the Ironlake stolen hole of ELK_STOLEN_RESERVED taken out of the layout (5.6).
//
// Suspend (7.6): outstanding requests waited for, DRPS disabled (15.3: "undone before suspend"), rings stopped and interrupts disabled (the GT's undo). Resume: 7.6 step 1 with the kept
// PGTBL_CTL, step 2 the error registers cleared, then the GT's resume (every GTT entry from the shadow, flushed, the fences), step 3 and
// 4 through the hooks again.
//
// Hang recovery (10.6): capture, reset (15.1, IntelGen4Reset), each ring brought up again past its oldest outstanding request (7.3 reset
// path), the workarounds (7.5), the Ironlake swizzle bit (16, quirk 42), interrupts enabled again.
//
// GGTT removal on Ironlake mobile with VT-d (16, quirk 23): unmap() waits for every ring to idle before the entries go.
//
// Interrupts: these chips raise INTx before Ironlake (MSI is broken there, section 4) and the kernel delivers only message interrupts to
// units, so the core is polled: pump() runs the interrupt routine, and every wait calls it.
//
// Threads: start, stop, suspend, resume, submit_batch, check_hang, recover, map and unmap serialize on one mutex. wait() and pump() may
// run in any thread at the same time as those (they read the status pages with atomics and run the lock-free interrupt routine).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Drps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Energy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Submission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen4 {

// Maps the chipset flush page (one page of bus address space, uncached) for the core. The kernel's maps it with the register mapper; a
// test lends a register model.
class IIntelGen4FlushPageMapper {
 public:
  virtual driver::IRegisterSpace* map_flush_page(uint64_t bus) = 0;

 protected:
  ~IIntelGen4FlushPageMapper() = default;
};

struct IntelGen4CoreConfig {
  const DeviceRow* row = nullptr;
  uint8_t revision = 0;
  bool vtd_active = false;
  driver::IRegisterSpace* bar0 = nullptr;            // all of BAR 0: registers, then the GTT entries at bar0_layout().gtt_offset
  driver::IRegisterSpace* bridge = nullptr;          // 00:00.0 configuration space
  driver::IRegisterSpace* device_config = nullptr;   // the graphics device's configuration space
  uint64_t aperture_bytes = 0;                       // GMADR (BAR 2), from MSAC (4)
  uint64_t free_bus_page = 0;                        // a free page of bus space below 4 GiB for IFPADDR, if the firmware left it off
  IIntelGen4FlushPageMapper* flush_mapper = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  IIntelGen4DisplayReset* display_reset = nullptr;   // 965G/965GM: saves the display around a reset; null: no display driven
  IIntelGen4DisplayInterrupts* display_interrupts = nullptr;
  uint32_t display_interrupt_bits = 0;
  uint32_t ring_bytes = 16 * 1024;                   // the reference's ring size (7.3)
  bool sanitize_reset = true;                        // 7.1 step 7
};

// Where start() or resume() stopped (the GT's own steps are named by gt_step_name()).
enum class CoreStep : uint8_t { None, Config, FlushPage, FirmwareMemory, Buffers, Gt, StolenHole, Resume, Running };
const char* core_step_name(CoreStep step);

class IntelGen4Core final : private intel_mem::IIntelMemGtHooks, public IIntelGen4Pump {
 public:
  static constexpr uint64_t kSuspendWaitUs = 1'000'000;   // 7.6 "wait for outstanding requests"
  static constexpr uint32_t kEngines = 2;

  // Null when a required part of `config` is missing (row, BAR 0, both configuration spaces, allocator, time) or memory ran out.
  static UniquePointer<IntelGen4Core> create(const IntelGen4CoreConfig& config);
  explicit IntelGen4Core(const IntelGen4CoreConfig& config);
  IntelGen4Core(const IntelGen4Core&) = delete;
  IntelGen4Core& operator=(const IntelGen4Core&) = delete;
  ~IntelGen4Core();

  // 7.1. On failure nothing is left enabled or allocated: failed_step() (and, for CoreStep::Gt, gt_failed_step()) names the step.
  [[nodiscard]] MemStatus start();
  // Waits for nothing: rings stopped, interrupts off, GGTT allocations given back. Safe when not running.
  void stop();
  // 7.6. Timeout when a request did not finish within kSuspendWaitUs (nothing was stopped).
  [[nodiscard]] MemStatus suspend();
  [[nodiscard]] MemStatus resume();
  bool running() const { return state_ == State::Running; }
  bool suspended() const { return state_ == State::Suspended; }

  // 10.4: a batch at `batch` (GGTT, 8-byte aligned, ending with MI_BATCH_BUFFER_END) on `engine`. NoSpace when the ring is full (wait and
  // retry), Unsupported for an engine the group lacks, NotReady when not running.
  [[nodiscard]] MemStatus submit_batch(Engine engine, uint32_t batch, intel_mem::BatchMode mode, uint32_t* sequence);
  // The same with the caller's tag for the request (10.6: a recovery names the tag of the request it abandoned on each ring; 0 is
  // "no tag").
  [[nodiscard]] MemStatus submit_tagged(Engine engine, uint32_t batch, intel_mem::BatchMode mode, uint32_t tag, uint32_t* sequence);
  // 14.3, polling the interrupt routine. `*failed`: the request was abandoned by a recovery.
  [[nodiscard]] MemStatus wait(Engine engine, uint32_t sequence, uint64_t timeout_us, bool* failed);
  bool passed(Engine engine, uint32_t sequence) const;
  // Whether `sequence` (passed) was abandoned by a recovery rather than run to its end.
  bool abandoned(Engine engine, uint32_t sequence) const;
  // Retires what the ring completed (10.3) and gives its free bytes; NotReady when not running, Unsupported for a missing engine.
  [[nodiscard]] MemStatus ring_space(Engine engine, uint32_t* free_bytes, uint32_t* outstanding);
  // 10.6, at the caller's interval: a hung ring is recovered at once (`*recovered`).
  [[nodiscard]] MemStatus check_hang(bool* recovered);
  // 10.6 and 15.1: the whole recovery sequence of the header comment (the render ring is taken as the hung one).
  [[nodiscard]] MemStatus recover();
  // What the last recovery did, per ring (index 0 render, 1 video): whether that ring was the hung one, and the request it abandoned.
  struct RecoveryRecord {
    uint32_t count = 0;                  // recoveries so far (0: none)
    bool hung[kEngines] = {};
    RecoveryResult result[kEngines];
    MemStatus status = MemStatus::Ok;    // the recovery's own result (anything but Ok leaves the core unusable for new work)
  };
  RecoveryRecord last_recovery() const;

  // GGTT objects (9.1): `pages` bound from a new range, snooped where asked and the chip has it (G4X, ILK), in the aperture if `mappable`.
  [[nodiscard]] MemStatus map(ArrayView<const uint64_t> pages, bool snooped, bool mappable, uint64_t* gpu_address);
  [[nodiscard]] MemStatus unmap(uint64_t gpu_address);
  // The GGTT range at `gpu_address` and the memory behind it given back together; `pages` is always taken. When the entries cannot go
  // yet (quirk 23's idle wait timed out, or the core is suspended and the GTT is restored on resume), the core keeps the range and
  // the pages and retries when every ring is idle (at the next map, unmap_release, check_hang and after resume); stop() frees them
  // once the GTT is gone. The memory is therefore never freed while an entry still points at it. Returns what the unmap gave: Ok
  // (freed now), Timeout or NotReady (kept, `deferred_releases()` counts them), BadArgument (not an allocation start: the pages are
  // freed, no entry of ours points at them), or Ok for a stopped core (the GGTT and its entries are gone).
  [[nodiscard]] MemStatus unmap_release(uint64_t gpu_address, driver::DmaBuffer&& pages);
  uint64_t deferred_releases() const;

  // The GGTT range the i915 interface places user objects in (17, the GGTT is the only address space on these chips): the largest free
  // range once kKernelReserveBytes are left for the kernel's own later buffers (display surfaces, cursors), taken once while running.
  // [*start, *end) and the aperture's end (`*mappable_end`: objects the CPU reaches through BAR 2 lie below it). NotReady, Busy when
  // already taken, NoSpace when nothing of at least 1 MiB is left. Given back by release_user_range() or stop().
  static constexpr uint64_t kKernelReserveBytes = 16u << 20;
  static constexpr uint64_t kMinUserBytes = 1u << 20;
  [[nodiscard]] MemStatus reserve_user_range(uint64_t* start, uint64_t* end, uint64_t* mappable_end);
  void release_user_range();
  // Entries of the user range from `address` for `pages` (bus addresses), snooped (9.1) on G4X/ILK when asked; BadArgument outside the
  // range. unbind_user: back to scratch; on Ironlake mobile with VT-d (16, quirk 23) every ring is waited for first. A wait that times
  // out is counted (user_unbind_timeouts) and the entries still go, since the pages behind them are about to be freed.
  [[nodiscard]] MemStatus bind_user(uint64_t address, ArrayView<const uint64_t> pages, bool snooped);
  [[nodiscard]] MemStatus unbind_user(uint64_t address, uint64_t bytes);
  uint64_t user_unbind_timeouts() const { return __atomic_load_n(&user_unbind_timeouts_, __ATOMIC_RELAXED); }
  // The chipset write buffer written out (section 6), for CPU writes to objects before a submission.
  void chipset_flush();
  // The GGTT's size in bytes (0 when not running).
  uint64_t ggtt_bytes() const;
  // Fence registers for CPU access to tiled objects through the aperture (5.2, 9.4).
  intel_mem::IntelMemFences& fences() { return fences_; }

  // The polling half of the interrupt routine (IIntelGen4Pump): runs it once and counts what it found, then (in this thread) the DRPS
  // step of a PCU event it noted.
  void pump() override;
  // The interrupt routine itself (for an attached line): false if nothing of this device was pending. A PCU event (DE bit 25) is only
  // noted here; service_power() handles it.
  bool on_interrupt();
  // The DRPS step of a PCU event noted by on_interrupt() (thread context: it may wait). Ok when none was pending.
  [[nodiscard]] MemStatus service_power();

  // Ironlake power management (15.3, 15.4). drps().supported() is false off Ironlake mobile; energy() reports Unsupported before
  // Ironlake. power_status(): how the last start or resume left them (Ok, or the status they failed with).
  IntelGen4Drps& drps() { return drps_; }
  IntelGen4Energy& energy() { return energy_; }
  [[nodiscard]] MemStatus power_status() const { return power_status_; }
  uint64_t pcu_events() const { return __atomic_load_n(&pcu_events_, __ATOMIC_RELAXED); }

  CoreStep failed_step() const { return failed_step_; }
  intel_mem::GtStep gt_failed_step() const { return gt_failed_step_; }
  [[nodiscard]] MemStatus failed_status() const { return failed_status_; }
  const intel_mem::StolenLayout& stolen() const { return stolen_; }
  const SwizzleModes& swizzle() const { return swizzle_; }
  uint64_t preserved_start() const { return preserve_start_; }
  uint64_t preserved_bytes() const { return preserve_bytes_; }
  uint32_t kept_pgtbl_ctl() const { return kept_pgtbl_; }
  const ResetResult& last_reset() const { return last_reset_; }
  const HangCapture& last_capture() const { return last_capture_; }
  uint32_t recoveries() const { return recoveries_; }
  uint64_t error_interrupts() const { return __atomic_load_n(&error_interrupts_, __ATOMIC_RELAXED); }
  uint64_t page_table_errors() const { return __atomic_load_n(&page_table_errors_, __ATOMIC_RELAXED); }
  bool sanitized() const { return sanitized_; }
  Group group() const { return group_; }
  const DeviceRow& row() const { return *config_.row; }
  const Features& features() const { return features_; }
  IntelGen4Mmio& mmio() { return mmio_; }
  IntelGen4Interrupts& interrupts() { return interrupts_; }
  uint64_t ring_ggtt(Engine engine) const { return ring_ggtt_[index(engine)]; }
  uint64_t status_address(Engine engine) const { return status_address_[index(engine)]; }
  uint64_t pipe_control_scratch() const { return pipe_scratch_ggtt_; }

 private:
  enum class State : uint8_t { Stopped, Running, Suspended };
  struct EngineMemory {
    driver::DmaBuffer ring, status;
  };
  // A range whose entries could not be removed yet, with the pages they point at (unmap_release).
  struct DeferredRelease {
    uint64_t gpu = 0;
    driver::DmaBuffer pages;
  };

  // IIntelMemGtHooks.
  [[nodiscard]] MemStatus load_firmware(bool resume) override;
  [[nodiscard]] MemStatus start_engines(bool resume) override;
  [[nodiscard]] MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override;

  intel_mem::IIntelMemGtHooks& hooks() { return *this; }
  static uint32_t index(Engine engine) { return engine == Engine::Render ? 0u : 1u; }
  bool has(Engine engine) const { return engine == Engine::Render || features_.video_ring; }
  IntelGen4Submission& submission(Engine engine) { return engine == Engine::Render ? render_sub_ : video_sub_; }
  const IntelGen4Submission& submission(Engine engine) const { return engine == Engine::Render ? render_sub_ : video_sub_; }
  bool sanitize_allowed() const;
  [[nodiscard]] MemStatus prepare_engines();
  [[nodiscard]] MemStatus bind(const driver::DmaBuffer& buffer, intel_mem::CacheLevel cache, uint64_t* address);
  [[nodiscard]] MemStatus enable_interrupts();
  [[nodiscard]] MemStatus start_power();
  [[nodiscard]] MemStatus wait_idle_locked(uint64_t timeout_us);
  [[nodiscard]] bool rings_idle_locked();
  [[nodiscard]] MemStatus unmap_locked(uint64_t gpu_address);
  void retry_deferred_locked();
  [[nodiscard]] MemStatus recover_locked(const bool (&hung)[kEngines]);
  [[nodiscard]] MemStatus recover_steps();
  [[nodiscard]] MemStatus fail(CoreStep step, MemStatus status);
  void release_memory();

  IntelGen4CoreConfig config_;
  Group group_;
  intel_mem::IntelMemDevice device_;
  Features features_;
  intel_mem::IntelMemForcewake forcewake_;
  intel_mem::IntelMemUncore uncore_;
  IntelGen4Mmio mmio_;
  intel_mem::IntelMemChipsetFlush flush_;
  intel_mem::IntelMemTlb tlb_;
  intel_mem::IntelMemFences fences_;
  IntelGen4Interrupts interrupts_;
  IntelGen4Energy energy_;
  IntelGen4Drps drps_;
  MemStatus power_status_ = MemStatus::Ok;
  bool pcu_pending_ = false;    // atomics: set by on_interrupt(), taken by service_power()
  uint64_t pcu_events_ = 0;
  intel_mem::IntelMemReset mem_reset_;
  IntelGen4Reset reset_;
  IntelGen4Engine render_, video_;
  IntelGen4Submission render_sub_, video_sub_;
  Optional<driver::RegisterWindow> gtt_window_;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt_;
  Optional<intel_mem::IntelMemGt> gt_;
  driver::DmaBuffer scratch_, pipe_scratch_;
  EngineMemory memory_[kEngines];
  uint64_t pipe_scratch_ggtt_ = 0;
  uint64_t ring_ggtt_[kEngines] = {};
  uint64_t status_ggtt_[kEngines] = {};       // G4X/ILK: the status page's GGTT range (0 on the 965, which takes a physical page)
  uint64_t status_address_[kEngines] = {};    // what the engine is given (965: physical, else GGTT)
  bool engines_prepared_ = false;
  bool engines_started_ = false;
  bool sanitized_ = false;
  uint32_t kept_pgtbl_ = 0;
  uint64_t preserve_start_ = 0, preserve_bytes_ = 0;
  intel_mem::GtStep gt_failed_step_ = intel_mem::GtStep::None;
  SwizzleModes swizzle_;
  intel_mem::StolenLayout stolen_;
  ResetResult last_reset_;
  HangCapture last_capture_;
  uint32_t recoveries_ = 0;
  RecoveryRecord recovery_;
  uint64_t user_start_ = 0, user_end_ = 0;   // the i915 user range (0, 0: not taken)
  uint64_t user_unbind_timeouts_ = 0;
  List<DeferredRelease> deferred_;   // under mutex_
  uint64_t error_interrupts_ = 0, page_table_errors_ = 0;
  CoreStep failed_step_ = CoreStep::None;
  MemStatus failed_status_ = MemStatus::Ok;
  State state_ = State::Stopped;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::intel_gen4
