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

// The swsmu power transitions of docs/Hardware/AMD/FirmwarePspSmu.md sections 15.8 to 15.10:
//   - BACO / BAMACO entry and exit on MP1 11 and on MP1 13 and later, ArmD3 for runtime PM with audio, the "BACO usable" rule (15.8);
//   - mode-1 reset through the SMU (Mode1Reset) or the debug mailbox (13.0.0, 13.0.10, 14.0.2, 14.0.3) with the RAS fatal-error bit, mode-2
//     reset (13.0.6 class asynchronous), BACO reset, GfxDriverResetRecovery and the PrepareMp1For* notices (15.9);
//   - the suspend decision of 15.10 and its SMU part.
// The PSP mode-1 reset (C2PMSG_64) is AmdFwPsp::mode1_reset().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"

namespace hardware::amd_fw {

// The BACO sequence argument of EnterBaco and ArmD3 (15.8).
enum class BacoSequence : uint8_t { Baco = 0, Msr = 1, Bamaco = 2, Ulps = 3 };

inline constexpr uint64_t kBacoEnterDelayUs = 10'000;
inline constexpr uint64_t kBacoExitPollUs = 1'000;
inline constexpr uint32_t kBacoExitPolls = 100;
inline constexpr uint32_t kThmBacoCntlArcturus = 0xA7;
inline constexpr uint32_t kThmBacoCntlEntry = 1u << 31;          // set before BACO entry on MP1 11 without RAS
inline constexpr uint32_t kThmBacoCntlExitInProgress = 1u << 8;
inline constexpr uint64_t kMode1WaitUs = 500'000;
inline constexpr uint64_t kMode1WaitSmu14Us = 1'000'000;
inline constexpr uint64_t kMode2AsyncWaitUs = 200'000;
inline constexpr uint32_t kDebugMode1RasFatal = 1u << 16;
inline constexpr uint32_t kMode2Argument = 2;

// 15.8: BACO is usable only when the platform supports it and, if the BACO feature exists, it is enabled.
constexpr bool baco_usable(bool platform_supports, bool feature_exists, bool feature_enabled) {
  return platform_supports && (!feature_exists || feature_enabled);
}

// The BACO entry sequence an MP1 version uses for a request (15.8): MP1 11.0.7/11/12/13 and MP1 13+ send EnterBaco with 0 or 2; the other
// MP1 11 parts send 0 after THM_BACO_CNTL bit 31 without RAS, or 1 with RAS, and have no BAMACO.
struct BacoEntryPlan {
  bool supported = false;
  bool set_thm_bit31 = false;
  uint32_t argument = 0;
  bool poll_exit = false;   // MP1 11: the exit polls THM_BACO_CNTL bit 8
};
BacoEntryPlan baco_entry_plan(IpVersion mp1, bool bamaco, bool ras);

enum class Mp1Notice : uint8_t { Unload, Shutdown, Reset };

// 15.10: what the driver does to the SMU on suspend.
enum class SuspendReason : uint8_t { System /* S3, S4 */, S0ix, Reset, RuntimeBaco };
struct SuspendInputs {
  IpVersion mp1;
  IpVersion gc;
  swsmu::Backend backend = swsmu::Backend::Count;
  SuspendReason reason = SuspendReason::System;
  bool apu = false;
  bool apu_has_imu = false;
  bool uploading_custom_pptable = false;   // Navi 1x / 2x
  bool baco_in_use = false;                // BACO kept for a BACO-based reset or runtime PM
  bool scpm = false;
  bool sriov_vf = false;
};
enum class SuspendFeatures : uint8_t { Keep /* PMFW handles it */, KeepBacoOnly, DisableAll, None /* SCPM: not permitted */ };
struct SuspendPlan {
  SuspendFeatures features = SuspendFeatures::DisableAll;
  bool notify_rlc = false;   // Van Gogh: notify the RLC state (the family unit's GC code)
  bool stop_rlc = false;     // GC >= 9.4.2, not on APUs with an IMU and not on SR-IOV VFs (the family unit's GC code)
};
SuspendPlan suspend_plan(const SuspendInputs& in);

class AmdFwSmuPower {
 public:
  // `thm` is the THM layout of the chip (thm_layout()), or nullptr when it has none; MP1 11 BACO needs THM_BACO_CNTL. `debug` is the
  // resolved debug mailbox (SmuTraits::debug) or nullptr. `bios_scratch0_dword` is the MMIO dword index of BIOS_SCRATCH_0 (AtomBios.md 5.1:
  // firmware_info.bios_scratch_reg_startaddr, or 0x05C9 on legacy images).
  AmdFwSmuPower(IAmdFwDevice& device, driver::ITimeSource& time, AmdFwSmuControl& control, const thm::ThmLayout* thm,
                const ResolvedMailbox* debug, uint32_t bios_scratch0_dword);

  [[nodiscard]] SmuStatus enter_baco(bool bamaco, bool ras);
  [[nodiscard]] SmuStatus exit_baco();
  // Runtime PM with audio active: ArmD3 with the sequence; the PMFW does the transition when the device enters D3.
  [[nodiscard]] SmuStatus arm_d3(BacoSequence sequence);
  // On exit: wait 10 ms, ArmD3 with ULPS.
  [[nodiscard]] SmuStatus arm_d3_exit();
  [[nodiscard]] SmuStatus baco_reset(bool ras);

  // 15.9. `ras_fatal` asks for the RAS fatal-error reset bit where the firmware supports it.
  [[nodiscard]] SmuStatus mode1_reset(bool ras_fatal);
  // GfxDeviceDriverReset with 2. `restore_pci_config` is set when the caller must restore the PCI configuration space (13.0.6 class).
  [[nodiscard]] SmuStatus mode2_reset(bool* restore_pci_config);
  [[nodiscard]] SmuStatus reset_recovery();
  [[nodiscard]] SmuStatus prepare_mp1(Mp1Notice notice);
  // 15.10: the SMU part of the plan (feature disables); the RLC steps are the family unit's.
  [[nodiscard]] SmuStatus suspend(const SuspendPlan& plan);

  // True when mode 1 goes through the debug mailbox on this MP1 version.
  static bool mode1_by_debug_mailbox(IpVersion mp1);

 private:
  [[nodiscard]] bool baco_cntl(uint64_t* offset);
  [[nodiscard]] bool clear_bios_scratch();

  IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  AmdFwSmuControl& control_;
  const thm::ThmLayout* thm_;
  const ResolvedMailbox* debug_;
  uint32_t bios_scratch0_;
  bool poll_exit_ = false;
};

}  // namespace hardware::amd_fw
