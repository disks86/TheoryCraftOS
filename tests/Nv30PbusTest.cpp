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

// PBUS of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 5, 6 and 14): the init values of both layouts, the decoding of each
// bit, the acknowledge and the removal of unhandled bits from INTR_EN, the hardware-unit mask and the PEEPHOLE ports.
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pbus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

using namespace hardware::nv_nv30;

namespace {

void define_intr(nv30test::Bar0Model& bar0) {
  bar0.registers.define(reg::kPbusIntr).write_one_to_clear();
  bar0.registers.define(reg::kPbusGpioIntr).write_one_to_clear();
}

void init() {
  for (uint8_t chipset : nv30test::kChipsets) {
    nv30test::Bar0Model bar0;
    const uint32_t enable = nv30_pbus_init(nv30test::chip(chipset), bar0);
    const bool original = chipset == 0x30 || chipset == 0x35;
    CHECK(enable == (original ? 0x111u : 0x70008u));
    CHECK(bar0.registers.wrote_exactly({{reg::kPbusIntr, 0xffffffffu}, {reg::kPbusIntrEn, enable}}));
  }
}

void original_layout() {
  nv30test::Bar0Model bar0;
  define_intr(bar0);
  const Nv30Chip nv30 = nv30test::chip(0x30);
  (void)nv30_pbus_init(nv30, bar0);
  bar0.registers.poke(reg::kPbusIntr, 0x00000111u | 0x00000008u);   // bit 3 fires but is not enabled
  Nv30PbusReport r;
  CHECK(nv30_pbus_interrupt(nv30, bar0, &r));
  CHECK(r.bus_error && r.gpio_rising == 1 && r.gpio_falling == 1 && r.disabled == 0);
  CHECK(bar0.registers.peek(reg::kPbusIntr) == 0x8u);   // only the enabled bits are acknowledged
  CHECK(bar0.registers.read_count(reg::kPbusGpioIntr) == 0);
  CHECK(!nv30_pbus_interrupt(nv30, bar0, &r));
  CHECK(!r.any());
}

void newer_layout() {
  {  // NV43: MMIO fault, all three thermal bits, GPIO lines, and a bit without handler.
    nv30test::Bar0Model bar0;
    define_intr(bar0);
    const Nv30Chip nv43 = nv30test::chip(0x43);
    bar0.registers.define(reg::kPbusIntrEn).reset_value(0x00171009u);
    bar0.registers.poke(reg::kPbusIntr, 0x00171009u);
    bar0.registers.poke(reg::kMmioFaultAddr, 0x00123456u | 2u);
    bar0.registers.poke(reg::kMmioFaultData, 0xcafef00du);
    bar0.registers.poke(reg::kPbusGpioIntr, 0x00050003u | 0xe000e000u);   // lines outside 12:0 / 28:16 are ignored
    bar0.registers.poke(reg::kPbusGpioIntrEn, 0xffffffffu);
    Nv30PbusReport r;
    CHECK(nv30_pbus_interrupt(nv43, bar0, &r));
    CHECK(r.pending == 0x00171009u);
    CHECK(r.bus_error);
    CHECK(r.mmio_fault && r.mmio_fault_write && r.mmio_fault_address == 0x00123454u && r.mmio_fault_data == 0xcafef00du);
    CHECK(r.peephole_mismatch);
    CHECK(r.thermal == 0x00070000u);
    CHECK(r.gpio_rising == 0x3u && r.gpio_falling == 0x5u);
    CHECK(r.disabled == 0x00100000u);
    CHECK(bar0.registers.peek(reg::kPbusIntr) == 0);
    CHECK(bar0.registers.peek(reg::kPbusIntrEn) == 0x00071009u);
    CHECK(bar0.registers.peek(reg::kPbusGpioIntr) == 0xe000e000u);
  }
  {  // NV40: no MMIO-fault reporting (NV41 and later) and no THERM_THRS_HIGH (NV43 and later): both are disabled.
    nv30test::Bar0Model bar0;
    define_intr(bar0);
    const Nv30Chip nv40 = nv30test::chip(0x40);
    bar0.registers.define(reg::kPbusIntrEn).reset_value(0x00070008u);
    bar0.registers.poke(reg::kPbusIntr, 0x00050008u);
    Nv30PbusReport r;
    CHECK(nv30_pbus_interrupt(nv40, bar0, &r));
    CHECK(!r.mmio_fault && r.thermal == 0x00010000u);
    CHECK(r.disabled == 0x00040008u);
    CHECK(bar0.registers.read_count(reg::kMmioFaultAddr) == 0);
    CHECK(bar0.registers.peek(reg::kPbusIntrEn) == 0x00030000u);
  }
  {  // Nothing pending, and a dead chip.
    nv30test::Bar0Model bar0;
    define_intr(bar0);
    Nv30PbusReport r;
    CHECK(!nv30_pbus_interrupt(nv30test::chip(0x4e), bar0, &r));
    CHECK(bar0.registers.write_count() == 0);
    bar0.set_dead(true);
    CHECK(!nv30_pbus_interrupt(nv30test::chip(0x4e), bar0, nullptr));
  }
}

void hw_units() {
  nv30test::Bar0Model bar0;
  bar0.registers.define(reg::kPbusHwUnits).reset_value(0x00003f0cu);
  const Nv30HwUnits u = nv30_read_hw_units(bar0);
  CHECK(u.pixel_mask == 0x0c && u.vertex_mask == 0x3f && u.vertex_count == 6);
  CHECK(u.lowest_pixel_unit.has_value() && u.lowest_pixel_unit.value() == 2);
  bar0.registers.define(reg::kPbusHwUnits).reset_value(0x00000100u);
  CHECK(!nv30_read_hw_units(bar0).lowest_pixel_unit.has_value());
}

void peephole() {
  {  // Read/write port: address once, then the data port per word.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPbusPeepholeRwData).script({11, 22, 33});
    uint32_t words[3] = {};
    CHECK(nv30_peephole_read(bar0, 0x1000, ArrayView<uint32_t>(words, 3)) == Nv30Status::Ok);
    CHECK(words[0] == 11 && words[1] == 22 && words[2] == 33);
    CHECK(bar0.registers.wrote_exactly({{reg::kPbusPeepholeRwAddr, 0x1000}}));
    const uint32_t out[2] = {0xa, 0xb};
    CHECK(nv30_peephole_write(bar0, 0x2000, ArrayView<const uint32_t>(out, 2)) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_exactly({{reg::kPbusPeepholeRwAddr, 0x2000}, {reg::kPbusPeepholeRwData, 0xa}, {reg::kPbusPeepholeRwData, 0xb}}, 1));
  }
  {  // Bounds: alignment, the 29-bit limit, a range running past it.
    nv30test::Bar0Model bar0;
    uint32_t words[2] = {};
    CHECK(nv30_peephole_read(bar0, 0x1002, ArrayView<uint32_t>(words, 2)) == Nv30Status::BadArgument);
    CHECK(nv30_peephole_read(bar0, 1u << 29, ArrayView<uint32_t>(words, 1)) == Nv30Status::BadArgument);
    CHECK(nv30_peephole_read(bar0, (1u << 29) - 4, ArrayView<uint32_t>(words, 2)) == Nv30Status::BadArgument);
    CHECK(nv30_peephole_read(bar0, (1u << 29) - 4, ArrayView<uint32_t>(words, 1)) == Nv30Status::Ok);
    CHECK(nv30_peephole_write_pair(bar0, 0xffffffffu, 0) == Nv30Status::BadArgument);
    CHECK(nv30_peephole_read(bar0, 0, ArrayView<uint32_t>()) == Nv30Status::Ok);
  }
  {  // Paired write port: paired mode, then address and data back to back.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPbusPeepholeWCtrl).reset_value(0x100);
    CHECK(nv30_peephole_write_pair(bar0, 0x40, 0x12345678) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_exactly({{reg::kPbusPeepholeWCtrl, 0}, {reg::kPbusPeepholeWAddr, 0x40}, {reg::kPbusPeepholeWData, 0x12345678}}));
  }
}

}  // namespace

int main() {
  init();
  original_layout();
  newer_layout();
  hw_units();
  peephole();
  return nv30test::report("Nv30PbusTest");
}
