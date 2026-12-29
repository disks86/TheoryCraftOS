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

// The SMUs of the integrated chips, docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.5:
//
// - Sumo, Sumo2 and Palm: service requests through GFX_INT_REQ / GFX_INT_STATUS (wait INT_DONE, write the service index with INT_REQ,
//   wait for INT_REQ to read back, wait INT_ACK, wait INT_DONE, clear INT_REQ), parameters through the RCU window.
// - Trinity and Richland (Aruba): messages through SMC_MESSAGE_0 / SMC_RESP_0, arguments in SMU_SCRATCH0 (SMC space, through the
//   Trinity SMC window), and the SMU hardware mutex SMC_INT_REQ.
//
// Every wait polls every 1 us up to usec_timeout (6.3). The radeon driver does not report the time-outs of these waits and takes a
// Trinity message that never answered as done; this file reports each one (`SumoServiceResult`, `TnSmuResult`) and leaves the policy
// to the caller (the DPM code treats them as failures, an open gap of the status file).
//
// Thread safety: none of its own. The caller serialises the calls (the SMU has one request register and one mailbox).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"

namespace hardware::amd_evergreen {

namespace smu {
// 15.7.5: the Sumo service ids the driver uses.
inline constexpr uint32_t kServicePgInit = 1;
inline constexpr uint32_t kServiceBoostTimer = 20;
inline constexpr uint32_t kServiceAltVddnbNotify = 27;
inline constexpr uint32_t kServiceMax = 0xFF;                  // SERV_INDEX is bits 8:1
// The alternative VDDNB notification needs this RCU_FW_VERSION on Sumo and Sumo2 (Palm never sends it).
inline constexpr uint32_t kAltVddnbMinFirmware = 0x00010C00;
inline constexpr uint32_t kAltVddnbPowerSaving = 1u << 0;     // RCU_ALTVDDNB_NOTIFY bit 0
inline constexpr uint32_t kAltVddnbForceNbps1 = 1u << 1;      // bit 1

// The Trinity SMU message ids (Dpm companion section 4).
inline constexpr uint32_t kMsgNoForcedLevel = 0x41;
inline constexpr uint32_t kMsgDpmConfig = 0x102;
inline constexpr uint32_t kMsgDpmForceState = 0x104;
inline constexpr uint32_t kMsgPgSimdConfig = 0x108;
inline constexpr uint32_t kMsgDpmNLevelsDisabled = 0x112;
inline constexpr uint32_t kMsgDceRemoveVoltageAdjustment = 0x11D;
inline constexpr uint32_t kMsgDceAllowVoltageAdjustment = 0x11E;
inline constexpr uint32_t kMsgEnableBapm = 0x120;
inline constexpr uint32_t kMsgDisableBapm = 0x121;
inline constexpr uint32_t kMsgUvdDpmConfig = 0x124;
// SMC_RESP_0 values with a meaning; any other non-zero value is taken as done (1 is the usual one).
inline constexpr uint32_t kRespFailed = 0xFF;
inline constexpr uint32_t kRespUnknownMessage = 0xFE;
}  // namespace smu

// Which wait of a Sumo service request ran out (the first one; the rest of the handshake is still carried out, as the driver does).
enum class SumoServiceResult : uint8_t {
  Ok,
  BadService,         // an id outside SERV_INDEX: nothing written
  NotIdle,            // INT_DONE was not set before the request
  NotLatched,         // INT_REQ did not read back
  NotAcknowledged,    // INT_ACK never came
  NotDone,            // INT_DONE never came after the acknowledgement
};
const char* sumo_service_result_name(SumoServiceResult result);

// 15.7.5: one Sumo/Palm service request.
[[nodiscard]] SumoServiceResult sumo_service_request(AmdEvergreenHardware& hw, uint32_t service);

enum class SumoAltVddnbResult : uint8_t { Sent, OldFirmware, NotSumo, ServiceFailed };
// 15.7.5: service 27 with RCU_ALTVDDNB_NOTIFY = power saving (bit 0) | force NB P-state 1 (bit 1). Sumo and Sumo2 with firmware >=
// 0x00010C00 only (OldFirmware / NotSumo otherwise, nothing written).
[[nodiscard]] SumoAltVddnbResult sumo_notify_alt_vddnb(AmdEvergreenHardware& hw, bool power_saving, bool force_nbps1);

enum class TnSmuResult : uint8_t {
  Ok,
  TimedOut,          // SMC_RESP_0 stayed 0 for usec_timeout (the driver takes this as done)
  Failed,            // 0xFF
  UnknownMessage,    // 0xFE
};
const char* tn_smu_result_name(TnSmuResult result);

// 15.7.5: the Trinity SMU message, and the message with its argument written to SMU_SCRATCH0 first. `response` (optional) gets the
// SMC_RESP_0 value that ended the wait (0 after a time-out).
[[nodiscard]] TnSmuResult tn_smu_message(AmdEvergreenHardware& hw, uint32_t message, uint32_t* response = nullptr);
[[nodiscard]] TnSmuResult tn_smu_message_with_argument(AmdEvergreenHardware& hw, uint32_t message, uint32_t argument,
                                                       uint32_t* response = nullptr);

// 15.7.5: the SMU hardware mutex. Acquire writes 1 to SMC_INT_REQ and waits until its low 16 bits read 1 (false after usec_timeout:
// the driver goes on regardless, the caller decides); release writes 0.
[[nodiscard]] bool tn_smu_acquire_mutex(AmdEvergreenHardware& hw);
void tn_smu_release_mutex(AmdEvergreenHardware& hw);

// Holds the SMU mutex for a scope. `held()` says whether the acquire saw the grant; the release is written either way (as the driver
// does, so that a late grant is not left held).
class TnSmuMutexGuard {
 public:
  explicit TnSmuMutexGuard(AmdEvergreenHardware& hw) : hw_(hw), held_(tn_smu_acquire_mutex(hw)) {}
  ~TnSmuMutexGuard() { tn_smu_release_mutex(hw_); }
  TnSmuMutexGuard(const TnSmuMutexGuard&) = delete;
  TnSmuMutexGuard& operator=(const TnSmuMutexGuard&) = delete;
  bool held() const { return held_; }

 private:
  AmdEvergreenHardware& hw_;
  bool held_;
};

}  // namespace hardware::amd_evergreen
