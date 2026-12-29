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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"

namespace hardware::amd_gfx9 {
namespace {

// One segment of a block whose bases are listed in an array; a zero base past segment 0 means "no such segment" (4.2).
bool pick(const uint32_t* bases, uint32_t count, uint8_t segment, uint32_t* out) {
  if (segment >= count) [[unlikely]] return false;
  if (bases[segment] == 0 && segment != 0) [[unlikely]] return false;
  *out = bases[segment];
  return true;
}

}  // namespace

TemperatureSource temperature_source(Chip chip) {
  switch (chip) {
    case Chip::kVega10:
    case Chip::kVega12:
    case Chip::kVega20: return TemperatureSource::kCtfTemp;
    case Chip::kRaven:
    case Chip::kPicasso:
    case Chip::kRaven2:
    case Chip::kRenoir:
    case Chip::kGreenSardine:
    case Chip::kArcturus:
    case Chip::kAldebaran: break;
  }
  return TemperatureSource::kSmuMetrics;
}

bool AmdGfx9FwDevice::segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const {
  if (instance != 0) [[unlikely]] return false;   // every block the firmware unit reaches has one instance on these chips
  switch (ip) {
    case amd_fw::Ip::Mp0: return pick(&bases_.mp0, 1, segment, dword_base);
    case amd_fw::Ip::Mp1: return pick(&bases_.mp1, 1, segment, dword_base);
    case amd_fw::Ip::Thm: return pick(&bases_.thm, 1, segment, dword_base);
    case amd_fw::Ip::Smuio: return pick(bases_.smuio, 2, segment, dword_base);
    case amd_fw::Ip::Gc: return pick(bases_.gc, 3, segment, dword_base);
    case amd_fw::Ip::Pwr:
      if (bases_.pwr == 0) [[unlikely]] return false;   // Aldebaran has no PWR block (4.2)
      return pick(&bases_.pwr, 1, segment, dword_base);
    case amd_fw::Ip::Nbio: return pick(bases_.nbio, 4, segment, dword_base);
    case amd_fw::Ip::Count: break;
  }
  return false;
}

uint32_t AmdGfx9FwDevice::smn_read32(uint32_t address) {
  uint32_t value = 0;
  return mmio_.pcie_read(address, &value) ? value : 0xFFFFFFFFu;
}

void AmdGfx9FwDevice::smn_write32(uint32_t address, uint32_t value) { (void)mmio_.pcie_write(address, value); }

void AmdGfx9FwDevice::hdp_flush() {
  if (nbio_) nbio_->hdp_flush();
}

void AmdGfx9FwDevice::hdp_invalidate() {
  if (gmc_) (void)gmc_->hdp_invalidate();
}

bool AmdGfx9FwDevice::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  *out = amd_fw::GpuBuffer{};
  if (placement == amd_fw::Placement::Vram || !gtt_) [[unlikely]] return false;
  GttBuffer buffer;
  if (gtt_->allocate(bytes, alignment, &buffer) != GttStatus::kOk) [[unlikely]] return false;
  out->cpu = buffer.cpu;
  out->gpu_address = buffer.gpu_address;
  out->vram_physical = 0;
  out->cookie = buffer.slot;
  out->in_vram = false;
  return true;
}

void AmdGfx9FwDevice::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid()) return;
  GttBuffer gtt;
  gtt.slot = static_cast<uint32_t>(buffer.cookie);
  gtt.cpu = buffer.cpu;
  buffer = amd_fw::GpuBuffer{};
  if (gtt_) gtt_->release(gtt);
}

bool AmdGfx9FwDevice::temperature_millicelsius(int32_t* out) {
  if (temperature_source(chip_) != TemperatureSource::kCtfTemp) return false;
  const amd_fw::thm::ThmLayout* layout = amd_fw::thm_layout(fw_version(chip_info(chip_).ip.thm));
  if (!layout) [[unlikely]] return false;
  // A device that dropped off the bus reads all ones: that is no temperature (the field alone would say 511 degrees).
  uint64_t at = 0;
  if (!amd_fw::register_offset(*this, amd_fw::RegisterName{amd_fw::Ip::Thm, 0, layout->cg_mult_thermal_status}, &at) ||
      mmio_.space().read32(at) == 0xFFFFFFFFu) [[unlikely]] {
    return false;
  }
  amd_fw::AmdFwThermal thermal(*this, *layout);
  uint32_t celsius = 0;
  if (thermal.ctf_temperature(&celsius) != amd_fw::ThermalStatus::Ok) [[unlikely]] return false;
  *out = static_cast<int32_t>(celsius) * 1000;
  return true;
}

}  // namespace hardware::amd_gfx9
