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

// The GC hardware init of Navi3x.md 7.3 as one ordered step list (D10), and the GC block that plugs it into AmdCore's bring-up sequencer
// (amd_core::AmdCoreBringUp, 7.1 step 7).
//
//   - plan_gc_init() picks the steps of 7.3 that apply to a load type (PSP, RLC backdoor auto-load, direct), a CP architecture (RS64 or
//     F32), a chip (APU or discrete, NBIO model) and the options (power management, MES KIQ), in the order of 7.3.
//   - AmdNavi3xGcInit runs a plan over an IGcInitSteps (the register work: AmdNavi3xGcSteps; a test double in the tests). When a step
//     fails, every step that finished is undone in reverse order and the result names the failing step. fini() undoes a finished init
//     the same way. suspend() is the undo of the whole list (the GC loses its state in S3; the firmware is the PSP block's to reload),
//     resume() runs the list again from the start.
//   - AmdNavi3xGfxBlock is the amd_core::IAmdBlock of group kGc over the sequencer: hw_init / hw_fini / suspend / resume go to it, the
//     software init and the gating to the steps object.
//
// Not thread-safe: the device's bring-up thread owns the GC while these run (AmdNavi3xGc's locking rule).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmware.hpp"

namespace hardware::amd_navi3x {

// The steps of 7.3 (and the sub-steps of step 14) in their order.
enum class GcStep : uint8_t {
  kBackdoorAutoload,    // 1   backdoor auto-load: the IMU RLC RAM table (8.5, discrete chips with one), the bootloader address, the
                        //     IMU and the GPA override (8.4), and the boot-load wait of step 3
  kImuDirect,           // 2   direct load with power management: the IMU through registers, then GPA_OVERRIDE (8.3)
  kBootloadWait,        // 3   PSP load: CP_STAT 0 and BOOTLOAD_COMPLETE (the backdoor path waits inside kBackdoorAutoload)
  kCpCaches,            // 3   backdoor auto-load: the CP instruction caches pointed into the buffer (8.6)
  kAddrConfig,          // 4   GB_ADDR_CONFIG and the fixed configuration values
  kRs64Start,           // 5   PSP load with RS64: program counters and reset pulses (8.7)
  kGfxHub,              // 6   GFXHUB enable with fault defaults (9.4)
  kGolden,              // 7   golden registers (16.1)
  kSmuFirmware,         // 8   direct load, or backdoor auto-load with power management: the SMU firmware
  kConstants,           // 9   read timeout, masks, SH_MEM, compute VMIDs, GDS, TCC harvest
  kCpArchitecture,      // 10  not PSP: CP_GFX_CNTL / CP_MEC_ISA_CNTL to match the files (RS64)
  kCpDoorbellRouting,   // 11  NBIO 4.3: S2A entries 0 and 3
  kRlcResume,           // 12  RLC resume with the clear-state buffer (7.4)
  kGuiIdleOff,          // 14.1 discrete chips: GUI-idle interrupts off
  kCpDirectLoad,        // 14.2 direct load: PFP, ME and MEC through registers (8.8)
  kCpDoorbellRanges,    // 14.3 CP_RB / CP_MEC doorbell ranges
  kCpUnhalt,            // 14.4 un-halt the gfx and compute engines
  kKiq,                 // 14.5 the KIQ: MES pipe 1, or the legacy KIQ on ME 1
  kMapQueues,           // 14.6 map the kernel compute and gfx queues
  kRingTests,           // 14.7 test each ring (10.6)
  kImuVersion,          // 15  the IMU version from GFX_IMU_SCRATCH_0 when it is not known
  kInterrupts,          // 16  privileged-register / instruction, bad-opcode and end-of-pipe interrupts (14.5)
  kCount,
};
inline constexpr uint32_t kGcStepCount = static_cast<uint32_t>(GcStep::kCount);
const char* gc_step_name(GcStep step);

struct GcInitOptions {
  amd_core::FirmwareLoadMethod load = amd_core::FirmwareLoadMethod::kPsp;
  CpArchitecture cp = CpArchitecture::kRs64;
  bool apu = false;
  NbioModel nbio = NbioModel::kUnknown;
  bool power_management = true;      // the "dpm" option: decides steps 2 and 8
  bool mes_kiq = true;               // the KIQ is MES pipe 1 (otherwise the legacy KIQ on ME 1)
  bool imu_version_known = false;    // step 15 is skipped when the IMU header gave the version
};

// The steps of one init, in order.
struct GcStepPlan {
  GcStep steps[kGcStepCount] = {};
  uint32_t count = 0;
  ArrayView<const GcStep> view() const { return ArrayView<const GcStep>(steps, count); }
  bool contains(GcStep step) const;
};
// False (an empty plan) for the SMU load method, which is not a GC 11 load type.
[[nodiscard]] bool plan_gc_init(const GcInitOptions& options, GcStepPlan* out);

// The work of each step. run() returns false when the step failed; undo() reverses a step that ran (a step with nothing to reverse, such
// as a register read, does nothing). A failed run() must leave its own step undone: the sequencer undoes only steps that finished.
class IGcInitSteps {
 public:
  [[nodiscard]] virtual bool run(GcStep step) = 0;
  virtual void undo(GcStep step) = 0;

 protected:
  constexpr IGcInitSteps() = default;
  ~IGcInitSteps() = default;
};

struct GcInitResult {
  bool ok = true;
  GcStep failed = GcStep::kCount;   // kCount: no step failed
};

class AmdNavi3xGcInit {
 public:
  AmdNavi3xGcInit(const GcStepPlan& plan, IGcInitSteps& steps) : plan_(plan), steps_(steps) {}

  // Runs the plan; on a failure undoes the finished steps in reverse. Refused (ok false, failed kCount) while already initialised.
  [[nodiscard]] GcInitResult init();
  // Undoes every finished step in reverse (nothing when none ran).
  void fini();
  // S3: the whole list undone; resume() runs it again. suspend() with no step done is refused (after a failed restart_from() the steps
  // still done are undone).
  [[nodiscard]] bool suspend();
  [[nodiscard]] GcInitResult resume();
  // 15.4 GFX soft reset step 10: the plan's steps from the first at or after `first` (7.3 step 14.1 for the CP restart) run again on a
  // finished init. The reset took down what they had set up, so they are not undone first. A failure undoes the steps this call ran;
  // the earlier ones stay done (suspend() and fini() then undo them).
  [[nodiscard]] GcInitResult restart_from(GcStep first);

  bool initialised() const { return done_ == plan_.count && plan_.count != 0; }
  bool suspended() const { return suspended_; }
  uint32_t steps_done() const { return done_; }
  const GcStepPlan& plan() const { return plan_; }

 private:
  void undo_from(uint32_t done);

  GcStepPlan plan_;
  IGcInitSteps& steps_;
  uint32_t done_ = 0;
  bool suspended_ = false;
};

// What the GC block needs beside the step list: its software state, late init and gating (15.3).
class IGcBlockServices {
 public:
  [[nodiscard]] virtual bool sw_init() = 0;
  virtual void sw_fini() = 0;
  [[nodiscard]] virtual bool late_init() = 0;
  virtual void set_clock_gating(bool enable) = 0;
  virtual void set_power_gating(bool enable) = 0;

 protected:
  constexpr IGcBlockServices() = default;
  ~IGcBlockServices() = default;
};

class AmdNavi3xGfxBlock final : public amd_core::IAmdBlock {
 public:
  AmdNavi3xGfxBlock(AmdNavi3xGcInit& init, IGcBlockServices& services) : init_(init), services_(services) {}

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kGc; }
  [[nodiscard]] bool sw_init() override { return services_.sw_init(); }
  [[nodiscard]] bool hw_init() override { return init_.init().ok; }
  [[nodiscard]] bool late_init() override { return services_.late_init(); }
  void set_clock_gating(bool enable) override { services_.set_clock_gating(enable); }
  void set_power_gating(bool enable) override { services_.set_power_gating(enable); }
  [[nodiscard]] bool suspend() override { return init_.suspend(); }
  [[nodiscard]] bool resume() override { return init_.resume().ok; }
  void hw_fini() override { init_.fini(); }
  void sw_fini() override { services_.sw_fini(); }

 private:
  AmdNavi3xGcInit& init_;
  IGcBlockServices& services_;
};

}  // namespace hardware::amd_navi3x
