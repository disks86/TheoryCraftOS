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

// The GMU power cycle around the register sequences (docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.2, 15.5, 15.11 and 15.12):
//
// - resume: runtime-PM references (CX, and GX except on A8xx), the GMU and hub clock rates, every GMU clock, secure init once per boot, the A8xx
//   slice mask, the bandwidth vote, the AO interrupts, the firmware start, the HFI start, the GMU-to-host interrupts, the frequency, the host vote
//   dropped where the GMU votes bandwidth, the LLC slices. A failure undoes what was done, in reverse.
// - power down after a GMU stop (slumber or forced off): LLC slices off first, then the bandwidth vote, GX, the clocks and CX;
// - recovery: SQE halt, the wrapper/RGMU reset, the stop, the CX GDSC forced off, then resume again;
// - the GMU-wrapper power up and down (no firmware: OPP, GX, GPU and GMU clocks, the holi SPTPRAC, the LLC).
//
// Clocks, power domains and bandwidth go through driver::IResourceControl with the binding's names (section 4.1). The two domain operations the
// shared layer has no call for (forcing the CX GDSC off and waiting for it, a hardware-synchronised GX power-off on A8xx) go through
// IAdrenoGmuDomains, which the SoC's power-domain provider implements; without one they are reported, never faked. Not locked: the GMU instance
// serializes every call.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuDcvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuLlc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSlumber.hpp"

namespace hardware::adreno_gmu {

class IAdrenoGmuDomains {
 public:
  // Section 15.11 step 4: forces the domain off whatever its users and waits (up to `timeout_us`) for the provider to report it off.
  [[nodiscard]] virtual driver::ResourceStatus force_off_and_wait(const driver::PlatformDevice& device, StringView domain, uint64_t timeout_us) = 0;
  // Section 15.5 (A8xx): asks the domain, which the caller holds on, for a hardware-synchronised power-off.
  [[nodiscard]] virtual driver::ResourceStatus synchronized_off(const driver::PlatformDevice& device, StringView domain) = 0;

 protected:
  IAdrenoGmuDomains() = default;
  ~IAdrenoGmuDomains() = default;
};

inline constexpr uint64_t kCxForceOffTimeoutUs = 1'000'000;

// The platform side of the GMU: the resource control, the GMU node (clocks, `cx` and `gx` domains) and the GPU node (interconnect, OPPs).
struct GmuPlatform {
  driver::IResourceControl* resources = nullptr;
  const driver::PlatformDevice* gmu = nullptr;
  const driver::PlatformDevice* gpu = nullptr;
  StringView interconnect;                 // the GPU node's interconnect path name
  IAdrenoGmuDomains* domains = nullptr;    // optional
  bool complete() const { return resources && gmu && gpu; }
};

// What resume and the power functions hold, so a failure can undo exactly that.
struct GmuPowerState {
  bool cx = false, gx = false, bandwidth = false;
  uint32_t clocks_enabled = 0;     // the first n Clock references of the GMU node are on
  bool firmware_running = false;   // the core was released (stop it before powering down)
};

enum class ResumeStep : uint8_t {
  None,
  Input,          // the control, the platform or the firmware input is incomplete
  CxDomain,       // step 1
  GxDomain,
  ClockRate,      // step 2
  Clock,
  SecureInit,     // step 3 (fatal to the boot)
  Bandwidth,      // step 5
  FirmwareStart,  // step 8
  HfiStart,       // step 9
};
const char* resume_step_name(ResumeStep step);

struct ResumeInput {
  GmuStartInput start;          // chip, power, idle, image, buffers, top GX vote
  HfiStartInput hfi;            // the startup sequence's tables
  AdrenoGmuDcvs* dcvs = nullptr;
  AdrenoGmuLlc* llc = nullptr;  // optional
  IAdrenoGmuSecureWorld* secure = nullptr;
  uint32_t bandwidth_kbytes = 0;   // the peak bandwidth of the current GPU OPP (kBps), voted while the GMU boots
  bool gmu_scales_bandwidth = false;
  // Section 7.2 step 7: take the TCM-retention warm boot when the hardware reports retention (choose_boot_kind()). Off: always cold (the
  // safe choice, KGSL's); `start.boot` and the legacy `hfi.boot_state` are then taken as given.
  bool allow_warm_boot = false;
};
struct ResumeReport {
  ResumeStep failed = ResumeStep::None;
  driver::ResourceStatus resource = driver::ResourceStatus::Ok;
  GmuStartReport start{};
  HfiStartReport hfi{};
  SecureInitReport secure{};
  DcvsStatus dcvs = DcvsStatus::Ok;
  uint32_t slice_mask = 0;      // A8xx (section 16)
  LlcScids llc{};
  GmuBootKind boot = GmuBootKind::Cold;   // the boot that was attempted
  bool ok() const { return failed == ResumeStep::None; }
};

class AdrenoGmuPowerCycle {
 public:
  void bind(const GmuControl& control, const GmuPlatform& platform) {
    control_ = control;
    platform_ = platform;
  }
  // Section 7.2. On failure everything this call turned on is turned off again in reverse order (for a failed firmware or HFI start: the `gmu`
  // interrupt disabled, the RSC stopped, the clocks and domains dropped, as Linux does).
  [[nodiscard]] ResumeReport resume(const ResumeInput& input);
  // Section 15.5 slumber (or forced off) followed by the power-down; the LLC slices are deactivated first.
  SlumberReport suspend(const SlumberInput& input, AdrenoGmuLlc* llc);
  // Section 15.11 steps 1-4 (the caller resumes afterwards, step 5). `gmu_hung`: forced off instead of slumber.
  struct RecoveryReport {
    bool sqe_halted = false;
    SlumberReport stop{};
    driver::ResourceStatus cx_off = driver::ResourceStatus::Ok;   // Unsupported without IAdrenoGmuDomains
  };
  RecoveryReport recover(bool gmu_hung, AdrenoGmuLlc* llc);
  // After the GMU was stopped: drop the bandwidth vote, release GX (A8xx: force a synchronised GX off if it is still on), disable the GMU clocks,
  // drop CX. Returns the first resource failure (the remaining steps still run).
  driver::ResourceStatus power_down();

  const GmuPowerState& state() const { return state_; }
  uint32_t suspends() const { return suspends_; }   // MSM_PARAM_SUSPENDS
  bool booted_once() const { return secure_done_; }

 private:
  [[nodiscard]] driver::ResourceStatus vote_bandwidth(uint32_t kbytes);
  void undo();
  GmuControl control_{};
  GmuPlatform platform_{};
  GmuPowerState state_{};
  bool secure_done_ = false;
  SecureInitReport secure_{};
  uint32_t suspends_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------------------ wrapper chips

// Section 15.12 for GMU-wrapper chips (A610, A702, the A619 "holi"): no firmware, the host sets OPPs. `gpu_clocks` names the GPU node's clocks to
// enable (all of its Clock references when empty).
class AdrenoGmuWrapperPower {
 public:
  void bind(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, const GmuPlatform& platform) {
    map_ = &map;
    chip_ = &chip;
    time_ = &time;
    platform_ = platform;
  }
  struct Report {
    driver::ResourceStatus resource = driver::ResourceStatus::Ok;
    bool sptprac_failed = false;
    HaltReport halt{};
    bool ok() const { return resource == driver::ResourceStatus::Ok; }
  };
  // Power up: the GPU OPP at `fast_hz` (the lowest OPP at or above it from `gpu_table`), the GMU device (`cx`), GX, the GPU clocks then the GMU
  // clocks, the holi SPTPRAC, then the LLC. Any failure undoes the earlier steps in reverse.
  [[nodiscard]] Report power_up(const FrequencyTable& gpu_table, uint64_t fast_hz, AdrenoGmuLlc* llc);
  // Power down: LLC off, the bus halt including GX, the holi SPTPRAC off, GPU clocks then GMU clocks off, GX released, the OPP cleared, CX
  // released. No software reset here.
  Report power_down(AdrenoGmuLlc* llc);
  // Recovery (section 15.11 step 2): bus halt, then the software reset asserted and released.
  HaltReport reset();
  bool powered() const { return powered_; }

 private:
  [[nodiscard]] driver::ResourceStatus clocks(const driver::PlatformDevice& device, bool enable, uint32_t* done);
  AdrenoGmuRegisterMap* map_ = nullptr;
  const ChipInfo* chip_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  GmuPlatform platform_{};
  bool powered_ = false;
};

}  // namespace hardware::adreno_gmu
