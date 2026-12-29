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

// The life of an Xe-LP GT in the orders of docs/Hardware/Intel/Gen12XeLP.md: the bring-up of 7.1 (steps 2 to 15), the re-initialisation
// after a reset, a resume or RC6 context loss (7.1, last paragraph: steps 8 to 13; 15.4 step 5), the full-reset recovery of 15.4, and the
// suspend and resume of 15.5.
//
// The wave 1 IntelMemGt runs reset, workarounds and MOCS in another order than 7.1 (reset after PAT, workarounds after the engines) and
// resets through IntelMemReset, whose waits differ from 15.4 (status file, R6). This class therefore runs the document's order itself, over
// one interface per step (IXeLpGtSteps): XeLpGtHardware (IntelXeLpGtHardware.hpp) is the implementation on the unit's parts; tests drive
// the order and the unwinding with a recording implementation.
//
// Every step that enables something has its undo. A failing bring-up undoes, in reverse, what the steps before it enabled (RPS, RC6,
// interrupts, engines, firmware, the forcewake hold), so nothing is left enabled; failed_step() and failed_status() name the step.
//
// Threading: every entry point takes the GT's mutex. The steps run with every forcewake domain held (7.1 "from step 4 to the end",
// 15.5 "all of it"), and release the hold at the end so RC6 can enter.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

enum class XeLpGtStep : uint8_t {
  None,
  Pcode,            // 7.1 step 2 (DG1)
  LocalMemory,      // 7.1 step 2 (DG1)
  Forcewake,        // 3
  Fuses,            // 4
  Reset,            // 5 (and the sanitise of 15.5, the full reset of 15.4)
  InterruptsOff,    // 6
  Ggtt,             // 7 (restore on resume)
  Pat,              // 8
  GtWorkarounds,    // 9 and 10: steering, the GT workarounds
  Mocs,             // 10: global and L3 MOCS
  AddressSpaces,    // 15.5 resume step 3: PPGTT set-up
  Firmware,         // 11
  Engines,          // 12
  InterruptsOn,     // 13
  DefaultContexts,  // 14
  Rc6,              // 15
  Rps,              // 15
  Idle,             // 15.5 suspend step 1
  SaveLocalMemory,  // 15.5 (DG1): local memory does not survive S3
  FirmwareSuspend,  // 15.5 suspend step 2 / resume step 4
  Running,
};
const char* xelp_gt_step_name(XeLpGtStep step);

// What one step does to the hardware. Every call runs with the GT's mutex held and every well held (except the forcewake steps themselves).
class IXeLpGtSteps {
 public:
  virtual bool dg1() const = 0;
  // 2: the DG1 PCODE start-up (6.4). NotReady: defer the probe.
  [[nodiscard]] virtual intel_mem::MemStatus wait_pcode() = 0;
  // 2: the DG1 local memory (4.1).
  [[nodiscard]] virtual intel_mem::MemStatus probe_local_memory() = 0;
  // 3: forcewake reset, then every well held. The release is forcewake_release().
  [[nodiscard]] virtual intel_mem::MemStatus forcewake_hold() = 0;
  virtual void forcewake_release() = 0;
  // 4: the fuses (7.2).
  [[nodiscard]] virtual intel_mem::MemStatus read_fuses() = 0;
  // 5: whether the previous owner left an engine running.
  virtual bool engines_running() = 0;
  // RC6 off (15.2 disable, also 15.5 resume step 2 with the GuC's control taken back).
  [[nodiscard]] virtual intel_mem::MemStatus disable_rc6() = 0;
  // 6 / 13: 14.2 "disable everything" and "enable".
  [[nodiscard]] virtual intel_mem::MemStatus disable_interrupts() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus enable_interrupts() = 0;
  // 5: the full reset of 15.4; `after_hang` adds its retries.
  [[nodiscard]] virtual intel_mem::MemStatus full_reset(bool after_hang) = 0;
  // 15.5 sanitise: every engine reset-prepared and reset with GDRST, the GuC reset, the resets ended, RPS back to idle.
  [[nodiscard]] virtual intel_mem::MemStatus sanitize() = 0;
  // 7: the GGTT set up (scratch everywhere, flushed), or written again from the record on resume.
  [[nodiscard]] virtual intel_mem::MemStatus setup_ggtt(bool restore) = 0;
  // 8, 9-10, 10.
  [[nodiscard]] virtual intel_mem::MemStatus program_pat() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus apply_gt_workarounds() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus program_mocs() = 0;
  // 15.5 resume step 3: every address space's page tables are pointed at again.
  [[nodiscard]] virtual intel_mem::MemStatus restore_address_spaces() = 0;
  // 11: HuC and GuC where used (8); Ok when the part runs without them. The undo is unload_firmware().
  [[nodiscard]] virtual intel_mem::MemStatus load_firmware(bool resume) = 0;
  virtual void unload_firmware() = 0;
  virtual bool firmware_in_use() const = 0;
  [[nodiscard]] virtual intel_mem::MemStatus suspend_firmware() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus resume_firmware() = 0;
  // 12: 7.3 for every engine (or the GuC's part under GuC submission). The undo is stop_engines().
  [[nodiscard]] virtual intel_mem::MemStatus start_engines() = 0;
  virtual void stop_engines() = 0;
  // 14: the default image of every engine class.
  [[nodiscard]] virtual intel_mem::MemStatus record_default_contexts() = 0;
  // 15.
  [[nodiscard]] virtual intel_mem::MemStatus enable_rc6() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus enable_rps() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus disable_rps() = 0;
  // 15.5 suspend step 1: new work refused, true when every engine went idle within `timeout_us`; wedge() fails what is outstanding.
  virtual bool wait_idle(uint64_t timeout_us) = 0;
  virtual void wedge() = 0;
  // 15.5, DG1: local memory evicted or saved before S3.
  [[nodiscard]] virtual intel_mem::MemStatus save_local_memory() = 0;
  // While running: a batch of the kernel's own on the first engine of `engine_class`, waited for up to `timeout_us` (13.3's PXP
  // termination batch on a video decode engine).
  [[nodiscard]] virtual intel_mem::MemStatus run_kernel_batch(intel_mem::EngineClass engine_class, ArrayView<const uint32_t> batch,
                                                              uint64_t timeout_us) = 0;

 protected:
  ~IXeLpGtSteps() = default;
};

class IntelXeLpGt {
 public:
  static constexpr uint64_t kSuspendIdleUs = 500'000;   // 15.5 suspend step 1

  explicit IntelXeLpGt(IXeLpGtSteps& steps) : steps_(steps) {}
  IntelXeLpGt(const IntelXeLpGt&) = delete;
  IntelXeLpGt& operator=(const IntelXeLpGt&) = delete;

  // 7.1 steps 2 to 15 (step 1, mapping and identification, is the caller's). Busy when running; on failure nothing is left enabled.
  [[nodiscard]] intel_mem::MemStatus initialize();
  // 7.1 steps 8 to 13 after a GPU reset or RC6 context loss (the GGTT survives both). NotReady unless running; on failure the GT is
  // stopped (nothing enabled) and must be initialized again.
  [[nodiscard]] intel_mem::MemStatus reinitialize();
  // 15.4: the full reset (with the retries after a hang when `after_hang`), then step 5 of 15.4, the re-initialisation.
  [[nodiscard]] intel_mem::MemStatus recover(bool after_hang);
  // 15.5. `to_idle`: suspend-to-idle, where the GT keeps its state (RPS and RC6 stay on). NotReady unless running.
  [[nodiscard]] intel_mem::MemStatus suspend(bool to_idle);
  // 15.5 resume. NotReady unless suspended; on failure the GT is stopped and must be initialized again.
  [[nodiscard]] intel_mem::MemStatus resume();
  // A batch of the kernel's own (IXeLpGtSteps::run_kernel_batch) with every well held for it. NotReady unless running.
  [[nodiscard]] intel_mem::MemStatus run_kernel_batch(intel_mem::EngineClass engine_class, ArrayView<const uint32_t> batch, uint64_t timeout_us);
  // Takes a running (or suspended) GT down: RPS, RC6, interrupts off, engines stopped, firmware unloaded. NotReady if stopped.
  [[nodiscard]] intel_mem::MemStatus stop();

  bool running() const { return state_ == State::Running; }
  bool suspended() const { return state_ == State::Suspended; }
  bool wedged() const { return wedged_; }
  bool reset_at_start() const { return reset_at_start_; }
  XeLpGtStep failed_step() const { return failed_step_; }
  intel_mem::MemStatus failed_status() const { return failed_status_; }

 private:
  enum class State : uint8_t { Stopped, Running, Suspended };
  struct Enabled {
    bool wells = false, firmware = false, engines = false, interrupts = false, rc6 = false, rps = false;
  };
  [[nodiscard]] intel_mem::MemStatus bring_up();
  [[nodiscard]] intel_mem::MemStatus reinit_locked();
  [[nodiscard]] intel_mem::MemStatus reinit_running_locked();
  [[nodiscard]] intel_mem::MemStatus resume_locked();
  [[nodiscard]] intel_mem::MemStatus hold();
  void undo();
  [[nodiscard]] intel_mem::MemStatus fail(XeLpGtStep step, intel_mem::MemStatus status);
  [[nodiscard]] intel_mem::MemStatus run(XeLpGtStep step, intel_mem::MemStatus status);

  IXeLpGtSteps& steps_;
  kernel::Mutex mutex_;
  State state_ = State::Stopped;
  Enabled enabled_;
  bool suspended_to_idle_ = false;
  bool wedged_ = false;
  bool reset_at_start_ = false;
  XeLpGtStep failed_step_ = XeLpGtStep::None;
  intel_mem::MemStatus failed_status_ = intel_mem::MemStatus::Ok;
};

}  // namespace hardware::intel_xelp
