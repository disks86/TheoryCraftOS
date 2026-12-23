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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFalconInterrupt.hpp"

namespace hardware::nv_fermi {

uint32_t nvf_falcon_pending(driver::IRegisterSpace& bar0, uint32_t base) {
  const uint32_t routing = bar0.read32(base + reg::kFalconIntrRouting);
  return bar0.read32(base + reg::kFalconIntrStatus) & routing & ~(routing >> 16);
}

NvFermiStatus nvf_ce_interrupt(driver::IRegisterSpace& bar0, uint32_t n, NvFermiCeReport* report) {
  if (n > 1) [[unlikely]] return NvFermiStatus::BadArgument;
  *report = NvFermiCeReport{};
  const uint32_t base = reg::kCe0Base + n * reg::kCeStride;
  const uint32_t pending = nvf_falcon_pending(bar0, base);
  report->pending = pending;
  if (pending == 0) return NvFermiStatus::Ok;
  report->halt = (pending & kNvfFalconHalt) != 0;
  if (pending & kNvfFalconEngine) {
    const uint32_t status = bar0.read32(base + reg::kCeError);
    report->error = true;
    report->error_code = static_cast<uint16_t>(status & 0xffffu);
    report->method = ((status >> 16) & 0x7ffu) << 2;
    report->subchannel = static_cast<uint8_t>((status >> 27) & 7u);
    report->data = bar0.read32(base + reg::kCeErrorData);
    report->channel_instance = uint64_t{bar0.read32(base + reg::kFalconChannel) & 0x3fffffffu} << 12;
    report->channel_error = true;
  }
  report->other = pending & ~(kNvfFalconHalt | kNvfFalconEngine);
  bar0.write32(base + reg::kFalconIntrAck, pending);
  return NvFermiStatus::Ok;
}

const char* nvf_ce_error_name(uint32_t code) {
  switch (code) {
    case 1: return "ILLEGAL_MTHD";
    case 2: return "INVALID_ENUM";
    case 3: return "INVALID_BITFIELD";
    default: return "";
  }
}

NvFermiStatus nvf_pmu_interrupt(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiPmuReport* report) {
  if (!chip.has_pmu()) [[unlikely]] return NvFermiStatus::Unsupported;
  *report = NvFermiPmuReport{};
  const uint32_t pending = nvf_falcon_pending(bar0, reg::kPmuBase);
  report->pending = pending;
  if (pending == 0) return NvFermiStatus::Ok;
  report->halt = (pending & kNvfFalconHalt) != 0;
  if (pending & kNvfPmuAccessFault) {
    const uint32_t fault = bar0.read32(reg::kPmuFault);
    if (fault & (1u << 31)) {
      report->access_fault = true;
      report->fault_address = fault & 0x00ffffffu;
      report->fault_data = bar0.read32(reg::kPmuFaultData);
      bar0.write32(reg::kPmuFault, 0);
    }
  }
  report->message = (pending & kNvfFalconEngine) != 0;
  if (pending & kNvfPmuDebug) {
    report->debug = true;
    report->debug_address = bar0.read32(reg::kPmuDebugAddress);
    report->debug_value = bar0.read32(reg::kPmuDebugValue);
  }
  report->other = pending & ~(kNvfFalconHalt | kNvfPmuAccessFault | kNvfFalconEngine | kNvfPmuDebug);
  bar0.write32(reg::kPmuBase + reg::kFalconIntrAck, pending);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_pmu_interrupts_start(const NvFermiChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.has_pmu()) [[unlikely]] return NvFermiStatus::Unsupported;
  bar0.write32(reg::kPmuBase + reg::kFalconIntrEnableSet, kNvfPmuIntrStart);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_pmu_interrupts_stop(const NvFermiChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.has_pmu()) [[unlikely]] return NvFermiStatus::Unsupported;
  bar0.write32(reg::kPmuBase + reg::kFalconIntrEnableClear, kNvfPmuIntrStop);
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
