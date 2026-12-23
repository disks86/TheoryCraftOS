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

// DCN 3.5+ idle power states (docs/Hardware/AMD/DisplayCore.md 15.5, DisplayCore.Sequences.md 5.4, DmubInterface shared-state and
// IDLE_OPT layouts): the driver and firmware signal words in the DMUB shared state (REGION6), the driver signals of every policy, allow
// idle (ring drained, signals, DCN_NOTIFY_IDLE without waiting), exit idle (signals cleared, the IPS2 exit through the SMU with its
// 2000 us / 800 us delays and the committed-bit polls, the DMUB power-up wait and the inbox resync, DCN_NOTIFY_IDLE with driver idle 0,
// the IPS1 exit wait), the D-state command for suspend and resume, and the firmware's "detection required" bit.
//
// The shared state is an array of 256-byte feature blocks, each an 8-byte header {id, version} and 248 bytes of data; the firmware fills
// the headers. The blocks are found by their header id (IPS_FW = 1, IPS_DRIVER = 2), not by position. The class keeps the previous
// driver signals; one caller at a time (the display's idle path holds the display lock around these calls).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// dmub_shared_state_ips_driver_signals and _fw_signals.
inline constexpr uint32_t kIpsAllowPg = 1u << 0, kIpsAllowIps1 = 1u << 1, kIpsAllowIps2 = 1u << 2, kIpsAllowZ10 = 1u << 3, kIpsAllowIdle = 1u << 4,
                          kIpsAllowIps0Rcg = 1u << 5, kIpsAllowIps1Rcg = 1u << 6, kIpsAllowIps1Z8 = 1u << 7, kIpsAllowDynamicIps1 = 1u << 8,
                          kIpsAllowDynamicIps1Z8 = 1u << 9;
inline constexpr uint32_t kIpsFwIps1Commit = 1u << 0, kIpsFwIps2Commit = 1u << 1, kIpsFwInIdle = 1u << 2, kIpsFwDetectionRequired = 1u << 3,
                          kIpsFwIps1Z8Commit = 1u << 4;
inline constexpr uint16_t kSharedStateIpsFw = 1, kSharedStateIpsDriver = 2;
inline constexpr uint32_t kSharedStateBlockBytes = 256, kSharedStateHeaderBytes = 8;
// DMUB_CMD__IDLE_OPT and its sub-types.
inline constexpr uint8_t kDmubCmdIdleOpt = 0x48;
inline constexpr uint8_t kIdleOptNotifyIdle = 2, kIdleOptSetDcPowerState = 3;
inline constexpr uint8_t kDcPowerStateD0 = 1, kDcPowerStateD3 = 8;
// The SMU message DispIPS2Exit (0x19) as Sequences 5.4 gives it.
inline constexpr uint32_t kSmuDispIps2Exit = 0x19;

enum class AmdDisplayIpsPolicy : uint8_t {
  Disabled,              // IPS not used (the default before DCN 3.5)
  Enabled,               // everything allowed
  DynamicDisabled,       // signals as Enabled
  Ips1Disabled,
  Ips2Disabled,
  Ips2Z10Disabled,
  RcgInActiveIps2InOff,  // the default on DCN 3.5/3.5.1/3.6
  Z8RetentionDisabled,
};
enum class AmdDisplayIpsRcg : uint8_t { None, Both, Ips1Only, Ips0Only };

struct AmdDisplayIpsConfig {
  AmdDisplayIpsPolicy policy = AmdDisplayIpsPolicy::RcgInActiveIps2InOff;
  AmdDisplayIpsRcg rcg = AmdDisplayIpsRcg::None;
  bool in_vpb = false;            // dynamic IPS1 in the vertical blank (bit 8)
  bool in_vpb_z8 = false;         // ... with Z8 (bit 9)
  bool ips_v2 = false;            // the part has IPS v2: no SMU IPS2 exit
  bool skip_otg_disable = false;  // the platform needs DCN_NOTIFY_IDLE.skip_otg_disable
  uint32_t ips2_exit_message = kSmuDispIps2Exit;
};

// The default policy of the version (15.5): RCG in active, IPS2 when off on DCN 3.5/3.5.1/3.6; disabled on every other version.
[[nodiscard]] AmdDisplayIpsPolicy amd_display_ips_default_policy(AmdDisplayVersion version);
// The driver signals of step 2 of allow idle; 0 for Disabled.
[[nodiscard]] uint32_t amd_display_ips_driver_signals(const AmdDisplayIpsConfig& config, bool stream_active);
// DCN_NOTIFY_IDLE and SET_DC_POWER_STATE (64-byte ring commands).
void amd_display_build_notify_idle(bool driver_idle, bool skip_otg_disable, ByteView command64);
void amd_display_build_dc_power_state(uint8_t power_state, ByteView command64);

enum class AmdDisplayIpsStatus : uint8_t {
  Ok,
  NotSupported,   // policy Disabled, or no shared state with both IPS blocks
  BadArgument,    // a misaligned shared-state view
  DmubFailed,     // a ring or power-up wait failed (dmub_status() says how)
  SmuFailed,      // the SMU refused DispIPS2Exit
  Timeout,        // a committed bit did not clear
};

class AmdDisplayIps {
 public:
  AmdDisplayIps(AmdDisplayDmub& dmub, AmdDisplaySmuMailbox& smu, driver::ITimeSource& time, const AmdDisplayIpsConfig& config)
      : dmub_(dmub), smu_(smu), time_(time), config_(config) {}

  // Find the IPS blocks in the shared state (the DMUB's REGION6 window, or `shared_state` when given, 4-byte aligned).
  [[nodiscard]] AmdDisplayIpsStatus bind(ByteView shared_state = {});
  // Allow idle: wait for the ring to drain, write the driver signals of the policy, send DCN_NOTIFY_IDLE {driver idle 1} without waiting.
  [[nodiscard]] AmdDisplayIpsStatus allow_idle(bool stream_active);
  // Exit idle, before any register access (Sequences 5.4 steps 1 to 5).
  [[nodiscard]] AmdDisplayIpsStatus exit_idle();
  // SET_DC_POWER_STATE {D0 or D3} (suspend and resume), waited for.
  [[nodiscard]] AmdDisplayIpsStatus set_power_state(bool d3);
  // The firmware's "detection required" bit (replaces the HPD query when the firmware supports shared-state link detection).
  [[nodiscard]] bool detection_required() const;
  [[nodiscard]] uint32_t firmware_signals() const;
  [[nodiscard]] uint32_t driver_signals() const;
  bool idle_allowed() const { return idle_; }
  DmubStatus dmub_status() const { return dmub_status_; }

  static constexpr uint64_t kRingDrainUs = 100'000;
  static constexpr uint64_t kIps2EvaluationUs = 2000, kIps2EntryUs = 800;
  static constexpr uint64_t kCommitPollUs = 1, kCommitTimeoutUs = 500'000;
  static constexpr uint64_t kPowerUpTimeoutUs = 500'000;

 private:
  [[nodiscard]] AmdDisplayIpsStatus dmub_result(DmubStatus status);
  [[nodiscard]] bool wait_clear(uint32_t fw_bit);

  AmdDisplayDmub& dmub_;
  AmdDisplaySmuMailbox& smu_;
  driver::ITimeSource& time_;
  AmdDisplayIpsConfig config_;
  uint32_t* fw_signals_ = nullptr;      // in the shared state: written by the firmware
  uint32_t* driver_signals_ = nullptr;  // written here
  bool idle_ = false;
  DmubStatus dmub_status_ = DmubStatus::Ok;
};

}  // namespace hardware::amd_display
