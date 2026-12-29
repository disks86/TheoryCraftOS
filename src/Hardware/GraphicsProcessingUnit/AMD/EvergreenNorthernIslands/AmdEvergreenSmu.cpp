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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace sumo = reg::sumo;
namespace tn = reg::tn;
using amd_radeon::IndexSpace;

constexpr uint64_t kPollUs = 1;

bool wait_status(AmdEvergreenHardware& hw, uint32_t mask) {
  return hw.mmio.poll32(sumo::kGfxIntStatus, mask, mask, hw.time, defs::kUsecTimeout, kPollUs);
}

}  // namespace

const char* sumo_service_result_name(SumoServiceResult result) {
  switch (result) {
    case SumoServiceResult::Ok: return "ok";
    case SumoServiceResult::BadService: return "service id out of range";
    case SumoServiceResult::NotIdle: return "INT_DONE not set before the request";
    case SumoServiceResult::NotLatched: return "INT_REQ did not read back";
    case SumoServiceResult::NotAcknowledged: return "no INT_ACK";
    case SumoServiceResult::NotDone: return "no INT_DONE";
  }
  return "?";
}

const char* tn_smu_result_name(TnSmuResult result) {
  switch (result) {
    case TnSmuResult::Ok: return "ok";
    case TnSmuResult::TimedOut: return "no response";
    case TnSmuResult::Failed: return "failed";
    case TnSmuResult::UnknownMessage: return "unknown message";
  }
  return "?";
}

SumoServiceResult sumo_service_request(AmdEvergreenHardware& hw, uint32_t service) {
  if (service > smu::kServiceMax) [[unlikely]] return SumoServiceResult::BadService;
  const uint32_t req = sumo::kGfxIntReq_IntReq.mask();
  const uint32_t ack = sumo::kGfxIntStatus_IntAck.mask(), done = sumo::kGfxIntStatus_IntDone.mask();
  SumoServiceResult result = SumoServiceResult::Ok;
  const auto note = [&result](bool ok, SumoServiceResult failure) {
    if (!ok && result == SumoServiceResult::Ok) [[unlikely]] result = failure;
  };
  note(wait_status(hw, done), SumoServiceResult::NotIdle);
  hw.mmio.write32(sumo::kGfxIntReq, sumo::kGfxIntReq_ServIndex.place(service) | req);
  note(hw.mmio.poll32(sumo::kGfxIntReq, req, req, hw.time, defs::kUsecTimeout, kPollUs), SumoServiceResult::NotLatched);
  note(wait_status(hw, ack), SumoServiceResult::NotAcknowledged);
  note(wait_status(hw, done), SumoServiceResult::NotDone);
  hw.mmio.write32(sumo::kGfxIntReq, hw.mmio.read32(sumo::kGfxIntReq) & ~req);
  return result;
}

SumoAltVddnbResult sumo_notify_alt_vddnb(AmdEvergreenHardware& hw, bool power_saving, bool force_nbps1) {
  if (hw.chip.family() != Family::Sumo && hw.chip.family() != Family::Sumo2) return SumoAltVddnbResult::NotSumo;
  if (hw.windows.indexed_read(IndexSpace::Rcu, sumo::kRcuFwVersion) < smu::kAltVddnbMinFirmware) return SumoAltVddnbResult::OldFirmware;
  const uint32_t value = (power_saving ? smu::kAltVddnbPowerSaving : 0u) | (force_nbps1 ? smu::kAltVddnbForceNbps1 : 0u);
  hw.windows.indexed_write(IndexSpace::Rcu, sumo::kRcuAltvddnbNotify, value);
  if (sumo_service_request(hw, smu::kServiceAltVddnbNotify) != SumoServiceResult::Ok) [[unlikely]] {
    return SumoAltVddnbResult::ServiceFailed;
  }
  return SumoAltVddnbResult::Sent;
}

TnSmuResult tn_smu_message(AmdEvergreenHardware& hw, uint32_t message, uint32_t* response) {
  hw.mmio.write32(tn::kSmcMessage0, message);
  uint32_t last = 0;
  const bool answered = driver::IRegisterSpace::poll(hw.time, defs::kUsecTimeout, kPollUs, [&] {
    last = hw.mmio.read32(tn::kSmcResp0);
    return last != 0;
  });
  if (response) *response = last;
  if (!answered) [[unlikely]] return TnSmuResult::TimedOut;
  if (last == smu::kRespFailed) [[unlikely]] return TnSmuResult::Failed;
  if (last == smu::kRespUnknownMessage) [[unlikely]] return TnSmuResult::UnknownMessage;
  return TnSmuResult::Ok;
}

TnSmuResult tn_smu_message_with_argument(AmdEvergreenHardware& hw, uint32_t message, uint32_t argument, uint32_t* response) {
  hw.windows.indexed_write(IndexSpace::Smc, tn::kSmuScratch0, argument);
  return tn_smu_message(hw, message, response);
}

bool tn_smu_acquire_mutex(AmdEvergreenHardware& hw) {
  hw.mmio.write32(tn::kSmcIntReq, 1);
  return hw.mmio.poll32(tn::kSmcIntReq, 0xFFFF, 1, hw.time, defs::kUsecTimeout, kPollUs);
}

void tn_smu_release_mutex(AmdEvergreenHardware& hw) { hw.mmio.write32(tn::kSmcIntReq, 0); }

}  // namespace hardware::amd_evergreen
