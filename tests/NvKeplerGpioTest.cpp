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

// The GPIO and AUX interrupt of docs/Hardware/Nvidia/NVE0Kepler.md 14.5 with 5.8's layout, against the register model: the edges of
// both halves sorted by line, only status & enable written back (and nothing written when nothing is pending), AUX, the enable helper,
// a dead device; and the device dispatching PMC bit 0x00200000 to it with the edges kept for the display side.
#include "FakeNvKeplerBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGpio.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;

namespace {

void registers() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  // Line 1 went high, line 0 low, line 20 high, line 31 low; line 5's edge is not enabled.
  bar0.poke(0x00dc00, 0x00010022u);
  bar0.poke(0x00dc08, 0x0001000fu);
  bar0.poke(0x00dc80, 0x80000010u);
  bar0.poke(0x00dc88, 0xffffffffu);
  bar0.poke(0x00dc60, 0x00000031u);
  bar0.poke(0x00dc68, 0x00000030u);
  NvKeplerGpioIntr r;
  CHECK(nvk_gpio_intr(bar0, &r) == NvKeplerStatus::Ok);
  CHECK(r.rising == ((1u << 1) | (1u << 20)) && r.falling == ((1u << 0) | (1u << 31)) && r.aux == 0x30 && r.any());
  CHECK(bar0.wrote_exactly({{0x00dc00, 0x00010002u}, {0x00dc80, 0x80000010u}, {0x00dc60, 0x00000030u}}));
  // Nothing pending: nothing written.
  bar0.clear_log();
  bar0.poke(0x00dc00, 0);
  bar0.poke(0x00dc80, 0x00000004u);
  bar0.poke(0x00dc88, 0);
  bar0.poke(0x00dc60, 0);
  CHECK(nvk_gpio_intr(bar0, &r) == NvKeplerStatus::Ok && !r.any() && bar0.writes().empty());
  CHECK(nvk_gpio_intr(bar0, nullptr) == NvKeplerStatus::BadArgument);
  // Enables: rising and falling bits of each half, other lines untouched.
  bar0.poke(0x00dc08, 0x00000100u);
  bar0.poke(0x00dc88, 0);
  nvk_gpio_intr_enable(bar0, (1u << 3) | (1u << 17), true, true, true);
  CHECK(bar0.peek(0x00dc08) == (0x00000100u | 0x00080008u) && bar0.peek(0x00dc88) == 0x00020002u);
  nvk_gpio_intr_enable(bar0, 1u << 3, false, true, false);
  CHECK(bar0.peek(0x00dc08) == (0x00000100u | 0x00000008u));
  bar0.clear_log();
  nvk_gpio_intr_enable(bar0, 0, true, true, true);
  CHECK(bar0.writes().empty());
  bar0.set_dead(true);
  bar0.clear_log();
  CHECK(nvk_gpio_intr(bar0, &r) == NvKeplerStatus::DeviceLost && bar0.writes().empty());
  CHECK(bar0.violations().empty());
}

void through_the_device() {
  nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
  NvKeplerDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.windows = &b.vram;
  c.bar1_bytes = nvktest::kBoardBar1Bytes;
  c.bar2_bytes = nvktest::kBoardBar2Bytes;
  NvKeplerDevice dev(c);
  CHECK(dev.start() == NvKeplerStatus::Ok);
  CHECK((b.bar0.peek(0x000640) & 0x00200000u) != 0);   // handled: enabled in INTR_MASK
  CHECK((b.bar0.peek(0x000640) & (0x08002000u | 0x00040000u | 0x01000000u | 0x04000000u)) == 0);   // PFB, PTHERM, PMU, PDISP masked
  b.bar0.poke(0x000100, 0x00200000u);
  b.bar0.poke(0x00dc00, 0x00040000u);   // line 2 went low
  b.bar0.poke(0x00dc08, 0xffffffffu);
  b.bar0.poke(0x00dc88, 0xffffffffu);
  b.bar0.poke(0x00dc68, 0xffffffffu);
  b.bar0.poke(0x00dc60, 0x1u);
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  b.bar0.poke(0x000100, 0);
  CHECK(dev.counters().by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Gpio)] == 1);
  CHECK(dev.counters().gpio_events == 1 && dev.counters().aux_events == 1);
  const NvKeplerGpioIntr seen = dev.take_gpio_events();
  CHECK(seen.falling == (1u << 2) && seen.rising == 0 && seen.aux == 1);
  CHECK(!dev.take_gpio_events().any());
  CHECK((b.bar0.peek(0x000640) & 0x00200000u) != 0);   // still enabled after the pass
  dev.stop();
  CHECK(b.untouched());
}

}  // namespace

int main() {
  registers();
  through_the_device();
  return nvktest::report("NvKeplerGpioTest");
}
