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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

namespace hardware::nv_nv30 {

namespace {
constexpr uint16_t kCommand = 0x04;
constexpr uint16_t kBar0 = 0x10;
constexpr uint16_t kAgpCommand = 0x4c;
constexpr uint16_t kMsiRearm = 0x68;
constexpr uint32_t kDecode = 0x3;           // I/O and memory decoding
constexpr uint32_t kMemory = 1u << 1;
constexpr uint32_t kBusMaster = 1u << 2;
constexpr uint32_t kAgpFastWrite = 1u << 4;
constexpr uint8_t kAgpCapability = 0x02;
constexpr uint16_t kVendorVia = 0x1106;
constexpr uint16_t kVendorSis = 0x1039;
}  // namespace

bool nv30_pci_size_bar(const IPciBus& pci, PciAddress function, uint8_t index, Nv30PciBar* out) {
  if (index > 5) [[unlikely]] return false;
  const uint16_t reg = static_cast<uint16_t>(kBar0 + 4 * index);
  const uint32_t low = pci.read32(function, reg);
  if ((low & 1u) != 0) return false;   // I/O
  const bool is64 = ((low >> 1) & 3u) == 2 && index < 5;
  const uint32_t high = is64 ? pci.read32(function, reg + 4) : 0;
  const uint32_t command = pci.read32(function, kCommand);
  pci.write32(function, kCommand, command & 0xffffu & ~kDecode);
  pci.write32(function, reg, 0xffffffffu);
  const uint32_t mask_low = pci.read32(function, reg);
  uint32_t mask_high = 0xffffffffu;
  if (is64) {
    pci.write32(function, reg + 4, 0xffffffffu);
    mask_high = pci.read32(function, reg + 4);
    pci.write32(function, reg + 4, high);
  }
  pci.write32(function, reg, low);
  pci.write32(function, kCommand, command & 0xffffu);
  const uint64_t mask = (uint64_t{mask_high} << 32) | (mask_low & ~0xfu);
  const uint64_t base = (uint64_t{high} << 32) | (low & ~0xfu);
  if ((mask_low & ~0xfu) == 0 && !(is64 && mask_high != 0)) return false;   // not implemented
  if (base == 0) [[unlikely]] return false;                                  // not assigned
  Nv30PciBar bar;
  bar.index = index;
  bar.base = base;
  bar.bytes = ~mask + 1;
  bar.is64 = is64;
  bar.prefetchable = ((low >> 3) & 1u) != 0;
  *out = bar;
  return bar.bytes != 0;
}

Nv30Status nv30_pci_bars(const Nv30Chip& chip, const IPciBus& pci, PciAddress function, Nv30PciBars* out) {
  Nv30PciBars bars;
  if (!nv30_pci_size_bar(pci, function, 0, &bars.registers) || bars.registers.bytes < kNv30Bar0Bytes) [[unlikely]] return Nv30Status::NoDevice;
  const uint8_t vram_index = bars.registers.is64 ? 2 : 1;
  if (!nv30_pci_size_bar(pci, function, vram_index, &bars.vram)) [[unlikely]] return Nv30Status::NoDevice;
  if (chip.has_bar2) {
    const uint8_t index = static_cast<uint8_t>(bars.vram.index + (bars.vram.is64 ? 2 : 1));
    bars.has_instance = nv30_pci_size_bar(pci, function, index, &bars.instance);
    if (!bars.has_instance) bars.instance = Nv30PciBar{};
  }
  *out = bars;
  return Nv30Status::Ok;
}

void nv30_pci_enable(const IPciBus& pci, PciAddress function) {
  const uint32_t command = pci.read32(function, kCommand) & 0xffffu;
  if ((command & (kMemory | kBusMaster)) != (kMemory | kBusMaster)) pci.write32(function, kCommand, command | kMemory | kBusMaster);
}

Nv30AgpMode nv30_agp_mode(const IPciBus& pci, PciAddress gpu, uint16_t gpu_device) {
  if (pci.find_capability(gpu, kAgpCapability) == 0) return Nv30AgpMode::NotAgp;
  PciDeviceInfo info{};
  for (uint32_t i = 0; pci.pci_device(i, &info); ++i) {
    if (info.class_code != 0x06 || info.subclass != 0x00) continue;
    if (info.vendor_id == kVendorSis && info.device_id == 0x0761) return Nv30AgpMode::Disabled;
    if (info.vendor_id == kVendorVia && info.device_id == 0x0691 && gpu_device == 0x0311) return Nv30AgpMode::Limit2x;
    return Nv30AgpMode::Normal;
  }
  return Nv30AgpMode::Normal;
}

void nv30_agp_reset(const Nv30Chip& chip, driver::IRegisterSpace& bar0) {
  const uint32_t mirror = chip.pci_mirror;
  const uint32_t agp = bar0.read32(mirror + kAgpCommand);
  if ((agp & kAgpFastWrite) != 0) bar0.write32(mirror + kAgpCommand, agp & ~kAgpFastWrite);
  const uint32_t command = bar0.read32(mirror + kCommand) & 0xffffu;
  bar0.write32(mirror + kCommand, command & ~kBusMaster);
  bar0.write32(mirror + kAgpCommand, 0);
  const uint32_t enable = bar0.read32(reg::kPmcEnable);
  bar0.write32(reg::kPmcEnable, enable & ~reg::kEnableAgpReset);
  bar0.write32(reg::kPmcEnable, enable);
  bar0.write32(mirror + kCommand, command);
}

Nv30Status nv30_msi_rearm(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const IPciBus* pci, PciAddress function) {
  switch (chip.msi) {
    case Nv30MsiRearm::MmioMirror: bar0.write8(chip.pci_mirror + kMsiRearm, 0xff); return Nv30Status::Ok;
    case Nv30MsiRearm::ConfigSpace:
      if (!pci) [[unlikely]] return Nv30Status::Unsupported;
      pci->write32(function, kMsiRearm, (pci->read32(function, kMsiRearm) & 0xffffff00u) | 0xffu);
      return Nv30Status::Ok;
    case Nv30MsiRearm::None: break;
  }
  return Nv30Status::Unsupported;
}

}  // namespace hardware::nv_nv30
