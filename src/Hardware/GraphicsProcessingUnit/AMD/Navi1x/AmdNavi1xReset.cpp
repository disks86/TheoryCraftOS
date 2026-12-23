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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

namespace hardware::amd_navi1x {
namespace {

ResetReport report_of(ResetMethod method, ResetStatus status) {
  ResetReport report;
  report.method = method;
  report.status = status;
  return report;
}

}  // namespace

bool reset_needed(AmdNavi1xGc& gc, const ChipInfo& chip) {
  if (chip.apu) return false;
  const uint32_t sign_of_life = gc.read(reg::mp::kMp0SmnC2pmsg81);
  return sign_of_life != 0;
}

ResetMethod choose_reset_method(const ChipInfo& chip, const ResetInputs& in) {
  if (!chip.apu && in.smu) {
    if (amd_fw::baco_usable(in.platform_baco, in.baco_feature_exists, in.baco_feature_enabled)) return ResetMethod::kBaco;
    return ResetMethod::kMode1;
  }
  return in.pci ? ResetMethod::kPci : ResetMethod::kNone;
}

const char* reset_status_name(ResetStatus status) {
  switch (status) {
    case ResetStatus::kOk: return "ok";
    case ResetStatus::kNoMethod: return "no reset method";
    case ResetStatus::kSmuFailed: return "SMU reset message failed";
    case ResetStatus::kPspFailed: return "PSP mode-1 reset failed";
    case ResetStatus::kConfigFailed: return "PCI configuration not saved or restored";
    case ResetStatus::kPciResetFailed: return "PCI function reset failed";
    case ResetStatus::kTimeout: return "chip did not come out of reset";
  }
  return "unknown";
}

ResetReport AmdNavi1xReset::reset(ResetMethod method, bool ras_active) {
  switch (method) {
    case ResetMethod::kBaco: return baco(ras_active);
    case ResetMethod::kMode1: return mode1();
    case ResetMethod::kPci: return pci_reset();
    case ResetMethod::kNone: break;
  }
  return report_of(method, ResetStatus::kNoMethod);
}

bool AmdNavi1xReset::wait_out_of_reset() {
  driver::IRegisterSpace& space = gc_.space();
  return driver::IRegisterSpace::poll(gc_.time(), kMemsizeTimeoutUs, kMemsizePollUs, [&space] {
    return space.read32(reg::nbio::kRccDev0Epf0RccConfigMemsize) != 0xFFFFFFFFu;
  });
}

bool AmdNavi1xReset::quiesce() {
  pci_->set_bus_master(false);
  if (!pci_->save_config()) [[unlikely]] {
    pci_->set_bus_master(true);
    return false;
  }
  return true;
}

ResetReport AmdNavi1xReset::baco(bool ras_active) {
  if (smu_ == nullptr) [[unlikely]] return report_of(ResetMethod::kBaco, ResetStatus::kNoMethod);
  constexpr uint32_t kDisable = reg::nbio::kBifDoorbellIntCntl_DoorbellInterruptDisable.mask();
  // 15.1 / 16: with RAS active the doorbell interrupt can hang the bus interface during the reset.
  if (ras_active) (void)gc_.update(reg::nbio::kBifDoorbellIntCntl, kDisable, kDisable);
  ResetReport report = report_of(ResetMethod::kBaco, ResetStatus::kOk);
  report.smu = smu_->power().baco_reset(ras_active);
  if (ras_active) (void)gc_.update(reg::nbio::kBifDoorbellIntCntl, kDisable, 0);
  if (report.smu != amd_fw::SmuStatus::Ok) [[unlikely]] report.status = ResetStatus::kSmuFailed;
  return report;
}

ResetReport AmdNavi1xReset::mode1() {
  const bool through_smu = smu_ != nullptr && smu_->has(amd_fw::swsmu::Message::Mode1Reset);
  if (pci_ == nullptr || (!through_smu && psp_ == nullptr)) [[unlikely]] return report_of(ResetMethod::kMode1, ResetStatus::kNoMethod);
  if (!quiesce()) [[unlikely]] return report_of(ResetMethod::kMode1, ResetStatus::kConfigFailed);
  ResetReport report = report_of(ResetMethod::kMode1, ResetStatus::kOk);
  report.through_psp = !through_smu;
  if (through_smu) {
    report.smu = smu_->power().mode1_reset(false);
    if (report.smu != amd_fw::SmuStatus::Ok) [[unlikely]] report.status = ResetStatus::kSmuFailed;
  } else {
    report.psp = psp_->mode1_reset();
    if (report.psp != PspResult::kOk) [[unlikely]] report.status = ResetStatus::kPspFailed;
  }
  // The configuration is restored whether or not the reset ran (bus mastering stays off, as saved, until the bring-up enables it).
  const bool restored = pci_->restore_config();
  if (report.status != ResetStatus::kOk) [[unlikely]] return report;
  if (!restored) [[unlikely]] {
    report.status = ResetStatus::kConfigFailed;
    return report;
  }
  if (!wait_out_of_reset()) [[unlikely]] report.status = ResetStatus::kTimeout;
  return report;
}

ResetReport AmdNavi1xReset::pci_reset() {
  if (pci_ == nullptr) [[unlikely]] return report_of(ResetMethod::kPci, ResetStatus::kNoMethod);
  if (!quiesce()) [[unlikely]] return report_of(ResetMethod::kPci, ResetStatus::kConfigFailed);
  ResetReport report = report_of(ResetMethod::kPci, ResetStatus::kOk);
  const bool reset = pci_->function_reset();
  const bool restored = pci_->restore_config();
  if (!reset) [[unlikely]] {
    report.status = ResetStatus::kPciResetFailed;
    return report;
  }
  if (!restored) [[unlikely]] {
    report.status = ResetStatus::kConfigFailed;
    return report;
  }
  if (!wait_out_of_reset()) [[unlikely]] report.status = ResetStatus::kTimeout;
  return report;
}

}  // namespace hardware::amd_navi1x
