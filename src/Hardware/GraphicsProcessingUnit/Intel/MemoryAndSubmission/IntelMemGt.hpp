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

// One GT brought from reset to "a batch can run" in the order of docs/Hardware/Intel/MemoryAndSubmission.md section 7, taken down again,
// suspended and resumed (7, 18 item 15).
//
// The GT does not own its parts: the family unit builds them (each has its own configuration, and some, such as the GuC or the engines'
// status pages and rings, are described in other documents) and hands them in through IntelMemGtParts. Parts a platform does not have are
// null (no aliasing PPGTT after gen 7, no fences without an aperture, ...). The steps whose content is in other documents or needs the
// family unit's engine memory (GuC/HuC loading, engine bring-up, the per-generation workarounds, the golden contexts) are called through
// IIntelMemGtHooks at their place in the order.
//
// Initialization (7):
//   1  PCI decoding, bus mastering and the BAR 0 mapping are the family unit's, before initialize().
//   2  Identify: from 12.70 GMD_ID (graphics, and media on parts with a media GT) must decode to the versions the device names.
//   3  Gen 6 and later: forcewake reset (6.2), GTFIFODBG cleared and the Cherryview stall bits (uncore start), the Ivy Bridge probe (part of
//      the forcewake reset); every well is then held until step 13.
//   4  Memory configuration (9.1): probe_stolen.
//   5  GGTT (9.2): gen 2 to 5 enable sequence, then every entry scratch (or 0), the firmware framebuffer's entries kept; flushed.
//   6  Gen 8 and later: private PAT (9.5) and the GTT workarounds (16).
//   7  Gen 6 and 7: aliasing PPGTT (9.3.1) for every engine of the GT.
//   8  GPU reset (15.3), skipped on gen 2 to 4 when the firmware framebuffer must stay (and on gen 2, which has no documented reset).
//   9  GuC / HuC (hook).  10  Engines (hook).  11  Workarounds (hook).  12  Golden contexts (hook).
//   13 Interrupts (14), RC6 (15.1), RPS (15.2); forcewake released.
// A failing step undoes what the steps before it enabled (RPS, RC6, interrupts off, engines stopped, firmware unloaded, forcewake
// released), so a failed initialize() leaves nothing enabled; failed_step() names the step and failed_status() its status.
//
// Suspend: forcewake held, RPS, RC6 and interrupts off, engines stopped, firmware unloaded, every well released and the forcewake state
// cleared (6.2: "before suspend"). Resume repeats steps 3, 5 (every GGTT entry written again from the shadow), 6, the fence registers, 7 to
// 11 and 13; context images stay valid in memory (12 is not repeated).
//
// Threading: initialize, suspend, resume and stop take the GT's mutex; the parts keep their own locking for everyday use.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;
class IntelMemMcr;
class IntelMemAliasingPpgtt;
class IntelMemReset;
class IntelMemRc6;
class IntelMemRps;

// The steps of section 7, in order.
enum class GtStep : uint8_t {
  None,
  Identify,         // 2
  Forcewake,        // 3
  Memory,           // 4
  Ggtt,             // 5
  Pat,              // 6
  AliasingPpgtt,    // 7
  Reset,            // 8
  Firmware,         // 9
  Engines,          // 10
  Workarounds,      // 11
  GoldenContexts,   // 12
  Interrupts,       // 13
  Rc6,              // 13
  Rps,              // 13
  Fences,           // resume only: the fence registers written again
  Running,
};
const char* gt_step_name(GtStep step);

// The family unit's part of the order.
class IIntelMemGtHooks {
 public:
  // Step 9: load the GuC and HuC where used (GuCHuC.md); Ok when the platform runs without them. `resume`: after suspend.
  [[nodiscard]] virtual MemStatus load_firmware(bool resume) = 0;
  // Step 10: for each engine the status page and ring-buffer (10.1) or execlist (10.3) mode.
  [[nodiscard]] virtual MemStatus start_engines(bool resume) = 0;
  // Step 11: the per-generation GT, engine and context workarounds.
  [[nodiscard]] virtual MemStatus apply_workarounds(bool resume) = 0;
  // Step 12: the golden context image of each engine class (10.4.4). Not called on resume.
  [[nodiscard]] virtual MemStatus create_golden_contexts() = 0;
  // Undo of step 10 (also before suspend): the engines stopped, nothing submitted.
  virtual void stop_engines() = 0;
  // Undo of step 9 (also before suspend).
  virtual void unload_firmware() = 0;

 protected:
  ~IIntelMemGtHooks() = default;
};

struct IntelMemGtParts {
  IntelMemUncore* uncore = nullptr;            // required: register access and the forcewake wells of this GT
  IntelMemGgtt* ggtt = nullptr;                // required
  IntelMemMcr* mcr = nullptr;                  // where steered registers exist (PAT from 12.50)
  IntelMemAliasingPpgtt* aliasing = nullptr;   // gen 6 and 7
  IntelMemFences* fences = nullptr;            // platforms with an aperture (resume)
  IntelMemReset* reset = nullptr;              // null: no reset at step 8
  IntelMemInterrupts* interrupts = nullptr;    // null: the family unit polls
  IntelMemRc6* rc6 = nullptr;                  // null: no RC6 (the GuC owns it, or the platform has none)
  IntelMemRps* rps = nullptr;                  // null: no RPS (the GuC's SLPC, or the platform has none)
};

struct IntelMemGtConfig {
  StolenSources stolen;                        // step 4
  GgttConfig ggtt;                             // step 5; entries 0: from the stolen probe, wopcm_bytes 0 with guc: from the probe
  driver::IRegisterSpace* bridge = nullptr;    // gen 2: the host bridge (GTT enable)
  EngineSet engines;                           // the engines of this GT (aliasing PPGTT, step 7)
  bool keep_firmware_framebuffer = false;      // step 8: skip the reset on gen 2 to 4
  bool gsc_idle = false;                       // Meteor Lake: the GSC is known idle (reset_full)
  bool uses_64k_pages = false, uses_2m_pages = false;   // step 6: the GTT workarounds
};

class IntelMemGt {
 public:
  IntelMemGt(const IntelMemDevice& device, const IntelMemGtParts& parts, IIntelMemGtHooks& hooks);
  IntelMemGt(const IntelMemGt&) = delete;
  IntelMemGt& operator=(const IntelMemGt&) = delete;

  // Section 7. BadArgument without an uncore or GGTT, Busy when already running. On failure nothing is left enabled.
  [[nodiscard]] MemStatus initialize(const IntelMemGtConfig& config);
  // Takes the running GT down: RPS, RC6, interrupts off, engines stopped, firmware unloaded, forcewake released. NotReady if not running.
  [[nodiscard]] MemStatus stop();
  // Before the system sleeps (see the header comment). NotReady if not running.
  [[nodiscard]] MemStatus suspend();
  // After it wakes. NotReady unless suspended; on failure the GT is left stopped (nothing enabled) and must be initialized again.
  [[nodiscard]] MemStatus resume();

  bool running() const { return state_ == State::Running; }
  bool suspended() const { return state_ == State::Suspended; }
  GtStep failed_step() const { return failed_step_; }
  MemStatus failed_status() const { return failed_status_; }
  const StolenLayout& stolen() const { return stolen_; }
  // Optional parts that reported Unsupported / NotReady and were left off (the GT runs without them).
  bool reset_done() const { return reset_done_; }
  bool rc6_enabled() const { return rc6_enabled_; }
  bool rps_enabled() const { return rps_enabled_; }

 private:
  enum class State : uint8_t { Stopped, Running, Suspended };
  // What the bring-up has enabled so far, for the undo.
  struct Enabled {
    bool wells = false, firmware = false, engines = false, interrupts = false, rc6 = false, rps = false;
  };

  MemStatus bring_up(bool resume);
  MemStatus identify();
  MemStatus forcewake_start();
  MemStatus ggtt_setup(bool resume);
  MemStatus pat_setup();
  MemStatus reset_step();
  MemStatus power_up();
  void undo();
  MemStatus fail(GtStep step, MemStatus status);

  IntelMemDevice device_;
  IntelMemGtParts parts_;
  IIntelMemGtHooks& hooks_;
  IntelMemGtConfig config_;
  StolenLayout stolen_;
  kernel::Mutex mutex_;
  State state_ = State::Stopped;
  Enabled enabled_;
  GtStep failed_step_ = GtStep::None;
  MemStatus failed_status_ = MemStatus::Ok;
  bool reset_done_ = false, rc6_enabled_ = false, rps_enabled_ = false;
};

}  // namespace hardware::intel_mem
