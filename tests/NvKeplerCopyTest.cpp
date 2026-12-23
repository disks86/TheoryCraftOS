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

// The Kepler copy-engine interrupt (docs/Hardware/Nvidia/NVE0Kepler.md 5.6, 13.1, 14.6): status & enable per instance, the launch
// error code read and cleared, every pending bit acknowledged, the code names of 13.1.
#include <string>
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCopy.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;

namespace {

void interrupt() {
  for (uint32_t instance = 0; instance < kNvKeplerCopyEngines; ++instance) {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    const uint32_t base = 0x104000 + instance * 0x1000;
    bar0.define(base + 0x908).write_one_to_clear();
    bar0.poke(base + 0x908, 0x7u | 0x10u | 0x100u);
    bar0.poke(base + 0x904, 0x7u | 0x10u);   // bit 8 pending but not enabled
    bar0.poke(base + 0xf14, 0xfffffff3u);    // MEM2MEM_RECT_OUT_OF_BOUNDS, upper bits ignored
    NvKeplerCeIntr r;
    CHECK(nvk_ce_intr(bar0, instance, &r) == NvKeplerStatus::Ok);
    CHECK(r.status == 0x17 && r.blockpipe && r.nonblockpipe && r.launch_error && r.launch_code == 3 && r.other == 0x10);
    CHECK(std::string(nvk_ce_launch_error_name(r.launch_code)) == "MEM2MEM_RECT_OUT_OF_BOUNDS");
    CHECK(bar0.wrote_exactly({{base + 0xf14, 0}, {base + 0x908, 0x17}}));
    CHECK(bar0.peek(base + 0x908) == 0x100);
    CHECK(bar0.violations().empty());
  }
  {
    // BLOCKPIPE alone: no launch-error register access.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x105908, 0x1);
    bar0.poke(0x105904, 0xffffffff);
    NvKeplerCeIntr r;
    CHECK(nvk_ce_intr(bar0, 1, &r) == NvKeplerStatus::Ok && r.blockpipe && !r.launch_error);
    CHECK(bar0.read_count(0x105f14) == 0 && bar0.wrote_exactly({{0x105908, 0x1}}));
  }
  {
    // Nothing pending (or nothing enabled): nothing written.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x104908, 0x4);
    NvKeplerCeIntr r;
    CHECK(nvk_ce_intr(bar0, 0, &r) == NvKeplerStatus::Ok && r.status == 0 && bar0.writes().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    NvKeplerCeIntr r;
    CHECK(nvk_ce_intr(bar0, 3, &r) == NvKeplerStatus::BadArgument);
    CHECK(nvk_ce_intr(bar0, 0, nullptr) == NvKeplerStatus::BadArgument);
    bar0.set_dead(true);
    CHECK(nvk_ce_intr(bar0, 2, &r) == NvKeplerStatus::DeviceLost && bar0.writes().empty());
  }
  CHECK(std::string(nvk_ce_launch_error_name(0)) == "NO_ERR" && std::string(nvk_ce_launch_error_name(0xb)) == "INVALID_OPERATION");
  CHECK(nvk_ce_launch_error_name(0xc) == nullptr);
}

}  // namespace

int main() {
  interrupt();
  return nvktest::report("NvKeplerCopyTest");
}
