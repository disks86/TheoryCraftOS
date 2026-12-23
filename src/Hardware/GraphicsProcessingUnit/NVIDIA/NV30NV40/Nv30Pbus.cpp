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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pbus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

namespace hardware::nv_nv30 {
namespace {

constexpr uint32_t kPeepholeLimit = 1u << 29;   // 29-bit VRAM addresses
constexpr uint32_t kPeepholeFreeForm = 1u << 8;

[[nodiscard]] bool peephole_range_ok(uint32_t address, uint64_t words) {
  if ((address & 3u) != 0 || address >= kPeepholeLimit) return false;
  return words <= (kPeepholeLimit - address) / 4u;
}

}  // namespace

uint32_t nv30_pbus_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0) {
  const uint32_t enable = chip.pbus == Nv30PbusLayout::Original ? reg::kPbusIntrEnOriginal : reg::kPbusIntrEnNewer;
  bar0.write32(reg::kPbusIntr, 0xffffffffu);
  bar0.write32(reg::kPbusIntrEn, enable);
  return enable;
}

bool nv30_pbus_interrupt(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30PbusReport* out) {
  Nv30PbusReport report;
  const uint32_t status = bar0.read32(reg::kPbusIntr);
  if (status == 0xffffffffu) [[unlikely]] return false;
  const uint32_t enabled = bar0.read32(reg::kPbusIntrEn);
  report.pending = status & enabled;
  if (report.pending == 0) {
    if (out) *out = report;
    return false;
  }
  uint32_t handled = report.pending & reg::kPbusBusError;
  report.bus_error = handled != 0;
  if (chip.pbus == Nv30PbusLayout::Original) {
    // GPIO line 0 edges are bits 4 (rising) and 8 (falling) of INTR itself.
    report.gpio_rising = (report.pending & reg::kPbusOriginalGpioRise) ? 1u : 0u;
    report.gpio_falling = (report.pending & reg::kPbusOriginalGpioFall) ? 1u : 0u;
    handled |= report.pending & (reg::kPbusOriginalGpioRise | reg::kPbusOriginalGpioFall);
  } else {
    if ((report.pending & reg::kPbusMmioFault) != 0 && chip.nv41_plus) {
      const uint32_t address = bar0.read32(reg::kMmioFaultAddr);
      report.mmio_fault = true;
      report.mmio_fault_write = (address & 2u) != 0;
      report.mmio_fault_address = address & 0x00fffffcu;
      report.mmio_fault_data = bar0.read32(reg::kMmioFaultData);
      handled |= reg::kPbusMmioFault;
    }
    const uint32_t thermal_bits = chip.nv43_plus ? reg::kPbusThermBits : (reg::kPbusThermAlarm | reg::kPbusThermLow);
    report.thermal = report.pending & thermal_bits;
    handled |= report.thermal;
    report.peephole_mismatch = (report.pending & reg::kPbusPeepholeMismatch) != 0;
    handled |= report.pending & reg::kPbusPeepholeMismatch;
    // GPIO edges of the newer layout are in 0x001104 (bits 12:0 rising, 28:16 falling, 13 lines), acknowledged there.
    const uint32_t gpio = bar0.read32(reg::kPbusGpioIntr) & bar0.read32(reg::kPbusGpioIntrEn) & 0x1fff1fffu;
    if (gpio != 0) {
      report.gpio_rising = gpio & 0x1fffu;
      report.gpio_falling = gpio >> 16;
      bar0.write32(reg::kPbusGpioIntr, gpio);
    }
  }
  report.disabled = report.pending & ~handled;
  bar0.write32(reg::kPbusIntr, report.pending);
  if (report.disabled != 0) bar0.write32(reg::kPbusIntrEn, enabled & ~report.disabled);
  if (out) *out = report;
  return true;
}

Nv30HwUnits nv30_read_hw_units(driver::IRegisterSpace& bar0) {
  Nv30HwUnits units;
  units.raw = bar0.read32(reg::kPbusHwUnits);
  units.pixel_mask = units.raw & 0xffu;
  units.vertex_mask = (units.raw >> 8) & 0xffu;
  units.vertex_count = static_cast<uint32_t>(__builtin_popcount(units.vertex_mask));
  if (units.pixel_mask != 0) units.lowest_pixel_unit = static_cast<uint32_t>(__builtin_ctz(units.pixel_mask));
  return units;
}

Nv30Status nv30_peephole_read(driver::IRegisterSpace& bar0, uint32_t vram_address, ArrayView<uint32_t> words) {
  if (!peephole_range_ok(vram_address, words.size())) [[unlikely]] return Nv30Status::BadArgument;
  if (words.size() == 0) return Nv30Status::Ok;
  bar0.write32(reg::kPbusPeepholeRwAddr, vram_address);
  for (uint32_t& word : words) word = bar0.read32(reg::kPbusPeepholeRwData);
  return Nv30Status::Ok;
}

Nv30Status nv30_peephole_write(driver::IRegisterSpace& bar0, uint32_t vram_address, ArrayView<const uint32_t> words) {
  if (!peephole_range_ok(vram_address, words.size())) [[unlikely]] return Nv30Status::BadArgument;
  if (words.size() == 0) return Nv30Status::Ok;
  bar0.write32(reg::kPbusPeepholeRwAddr, vram_address);
  for (const uint32_t word : words) bar0.write32(reg::kPbusPeepholeRwData, word);
  return Nv30Status::Ok;
}

Nv30Status nv30_peephole_write_pair(driver::IRegisterSpace& bar0, uint32_t vram_address, uint32_t value) {
  if (!peephole_range_ok(vram_address, 1)) [[unlikely]] return Nv30Status::BadArgument;
  bar0.clear_bits32(reg::kPbusPeepholeWCtrl, kPeepholeFreeForm);
  bar0.write32(reg::kPbusPeepholeWAddr, vram_address);
  bar0.write32(reg::kPbusPeepholeWData, value);
  return Nv30Status::Ok;
}

}  // namespace hardware::nv_nv30
