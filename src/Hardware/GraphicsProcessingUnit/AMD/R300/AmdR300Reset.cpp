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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300KernelRegisters.hpp"

namespace hardware::amd_r300 {

static_assert(reset_reg::kRbbmSoftReset == kreg::common::kRbbmSoftReset);

const char* reset_status_name(ResetStatus status) {
  switch (status) {
    case ResetStatus::NotNeeded: return "not needed";
    case ResetStatus::Done: return "done";
    case ResetStatus::Failed: return "engine still busy after the reset";
    case ResetStatus::NoPci: return "no PCI configuration access";
    case ResetStatus::DeviceLost: return "device lost";
  }
  return "?";
}

bool AmdR300Reset::precheck(bool force, ResetResult* result) {
  const uint32_t status = access_.read(reset_reg::kRbbmStatus);
  result->rbbm_status = status;
  if (status == 0xFFFFFFFFu) [[unlikely]] {
    result->status = ResetStatus::DeviceLost;
    return false;
  }
  if (!pci_) [[unlikely]] {
    result->status = ResetStatus::NoPci;
    return false;
  }
  if (!force && (status & reset_reg::kRbbmGuiActive) == 0) {
    result->status = ResetStatus::NotNeeded;
    return false;
  }
  return true;
}

ResetResult AmdR300Reset::reset(bool force) {
  return access_.chip().avivo() ? avivo_reset(force) : legacy_reset(force);
}

void AmdR300Reset::stop_cp() {
  // 15.3 step 2.
  access_.write(reset_reg::kCpCsqCntl, 0);
  const uint32_t rb_cntl = access_.read(reset_reg::kCpRbCntl);
  access_.write(reset_reg::kCpRbCntl, rb_cntl | reset_reg::kCpRbRptrWrEna);
  access_.write(reset_reg::kCpRbRptrWr, 0);
  access_.write(reset_reg::kCpRbWptr, 0);
  access_.write(reset_reg::kCpRbCntl, rb_cntl);
}

void AmdR300Reset::save_pci() {
  for (uint32_t i = 0; i < reset_reg::kPciHeaderDwords; ++i) saved_[i] = pci_->read32(function_, static_cast<uint16_t>(i * 4));
}

void AmdR300Reset::restore_pci() {
  // Dword 1 last: the command register; its status half is write-one-to-clear and is written as zeros.
  for (uint32_t i = reset_reg::kPciHeaderDwords - 1; i >= 1; --i) {
    const uint32_t value = i == 1 ? (saved_[i] & 0xFFFFu) : saved_[i];
    pci_->write32(function_, static_cast<uint16_t>(i * 4), value);
  }
}

void AmdR300Reset::clear_pci_bus_master() {
  const uint32_t command = pci_->read32(function_, reset_reg::kPciCommand);
  // The status half of the dword is write-one-to-clear: write zeros there so no status bit is cleared by accident.
  pci_->write32(function_, reset_reg::kPciCommand, command & 0xFFFFu & ~uint32_t{reset_reg::kPciCommandBusMaster});
  access_.time().delay_us(kSettleUs);
}

void AmdR300Reset::pulse(uint32_t bits) {
  access_.write(reset_reg::kRbbmSoftReset, bits);
  (void)access_.read(reset_reg::kRbbmSoftReset);
  access_.time().delay_us(kPulseUs);
  access_.write(reset_reg::kRbbmSoftReset, 0);
  access_.time().delay_us(kSettleUs);
}

ResetResult AmdR300Reset::legacy_reset(bool force) {
  ResetResult result;
  if (!precheck(force, &result)) return result;
  LegacyDisplaySave display;
  mc_.legacy_display_stop(&display);                       // step 1
  stop_cp();                                               // step 2
  save_pci();                                              // step 3
  // Step 4: BUS_CNTL with 0x44, then 0x42, then 0x40 or-ed into the original value, 1 ms after each; then the PCI bus-master bit.
  const uint32_t bus_cntl = access_.read(reset_reg::kBusCntl);
  access_.write(reset_reg::kBusCntl, bus_cntl | 0x44u);
  access_.time().delay_us(kSettleUs);
  access_.write(reset_reg::kBusCntl, bus_cntl | 0x42u);
  access_.time().delay_us(kSettleUs);
  access_.write(reset_reg::kBusCntl, bus_cntl | 0x40u);
  (void)access_.read(reset_reg::kBusCntl);
  access_.time().delay_us(kSettleUs);
  clear_pci_bus_master();
  pulse(reset_reg::kSoftResetVap | reset_reg::kSoftResetGa);   // step 5
  pulse(reset_reg::kSoftResetCp);                             // step 6
  // Step 7: PCI state back (the command register last), then bus mastering on again in BUS_CNTL.
  restore_pci();
  access_.clear_bits(reset_reg::kBusCntl, reset_reg::kBusMasterDis);
  // Step 8.
  result.rbbm_status = access_.read(reset_reg::kRbbmStatus);
  const bool busy = (result.rbbm_status & (reset_reg::kRbbmVapBusy | reset_reg::kRbbmGaBusy)) != 0;
  mc_.legacy_display_resume(display);                      // step 9
  result.status = busy ? ResetStatus::Failed : ResetStatus::Done;
  return result;
}

ResetResult AmdR300Reset::avivo_reset(bool force) {
  ResetResult result;
  if (!precheck(force, &result)) return result;
  AvivoDisplaySave display;
  result.display_timeouts += mc_.avivo_display_stop(&display);
  stop_cp();
  save_pci();
  clear_pci_bus_master();                                  // BUS_CNTL is not touched in this form
  pulse(reset_reg::kSoftResetVap | reset_reg::kSoftResetGa);
  pulse(reset_reg::kSoftResetCp);
  pulse(reset_reg::kSoftResetMc);
  restore_pci();
  result.rbbm_status = access_.read(reset_reg::kRbbmStatus);
  const bool busy = (result.rbbm_status & (reset_reg::kRbbmVapBusy | reset_reg::kRbbmGaBusy)) != 0;
  result.display_timeouts += mc_.avivo_display_resume(display);
  result.status = busy ? ResetStatus::Failed : ResetStatus::Done;
  return result;
}

}  // namespace hardware::amd_r300
