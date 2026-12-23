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

// The Kepler frame buffer (docs/Hardware/Nvidia/NVE0Kepler.md 7.4 steps 2, 3 and 5): the RAM probe worked by hand for a linear and a
// mixed-memory board (the heaps of 7.4 step 2.4-2.6), the FB init order with and without clock gating and for both big-page sizes, and
// the BAR binding value with its flushes.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPower.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace mf = hardware::nv_memfifo;

namespace {

constexpr uint64_t kMiB = 1ull << 20;

// Two FBPs of two FBPAs each; `sizes` are the four 0x11020c values in MiB.
void ram(RegisterModel& bar0, uint32_t disabled, const uint32_t (&sizes)[4]) {
  bar0.poke(0x022438, 2);
  bar0.poke(0x02243c, 4);
  bar0.poke(0x022554, disabled);
  for (uint32_t a = 0; a < 4; ++a) bar0.poke(0x11020c + a * 0x1000, sizes[a]);
}

void vram() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    ram(bar0, 0, {512, 512, 512, 512});
    mf::NvMemFifoVram v;
    CHECK(nvk_vram_detect(bar0, nvktest::chip(0xe4), &v) == NvKeplerStatus::Ok);
    CHECK(v.size == 2048 * kMiB && !v.mixed && v.heap_count == 1);
    CHECK(v.heaps[0].start == 256 * 1024 && v.heaps[0].end() == 2048 * kMiB - kMiB);
    CHECK(bar0.writes().empty());
  }
  {
    // FBPA 3 disabled: FBP 0 has 1024 MiB, FBP 1 512 MiB. lcomm = 512 MiB, lower = 1024 MiB, the other 512 MiB at 512 MiB + 8 GiB.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    ram(bar0, 1u << 3, {512, 512, 512, 512});
    mf::NvMemFifoVram v;
    CHECK(nvk_vram_detect(bar0, nvktest::chip(0xf0), &v) == NvKeplerStatus::Ok);
    CHECK(v.size == 1536 * kMiB && v.mixed && v.lower == 1024 * kMiB && v.heap_count == 2);
    CHECK(v.heaps[0].start == 256 * 1024 && v.heaps[0].end() == 1024 * kMiB);
    CHECK(v.heaps[1].start == 512 * kMiB + 0x200000000ull && v.heaps[1].bytes == 512 * kMiB - kMiB);
    CHECK(!v.heaps[1].compressible && !v.heaps[1].scanout);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    mf::NvMemFifoVram v;
    CHECK(nvk_vram_detect(bar0, nvktest::chip(0xe4), &v) == NvKeplerStatus::BadState);   // no FBPs
    bar0.set_dead(true);
    CHECK(nvk_vram_detect(bar0, nvktest::chip(0xe4), &v) == NvKeplerStatus::DeviceLost);
    CHECK(nvk_vram_detect(bar0, NvKeplerChip{}, &v) == NvKeplerStatus::UnknownChip);
    CHECK(nvk_vram_detect(bar0, nvktest::chip(0xe4), nullptr) == NvKeplerStatus::BadArgument);
  }
}

void fb_init() {
  const NvKeplerChip gk104 = nvktest::chip(0xe4);
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x100c80, 0x00ff0001u);
    NvKeplerFbConfig config;
    config.flush_page = 0x12345600;
    CHECK(nvk_fb_init(bar0, gk104, config) == NvKeplerStatus::Ok);
    const auto writes = bar0.writes();
    CHECK(writes.size() > 2 && writes.front().offset == 0x100c10 && writes.front().value == 0x00123456);
    CHECK(writes.back().offset == 0x100c80 && writes.back().value == 0x00ff0000u);   // 128 KiB: bit 0 clear, the rest kept
    // Between them, exactly the writes of the chip's FB BLCG list (its contents are NvKeplerPowerTest's).
    RegisterModel blcg("blcg", nvktest::kBar0Bytes);
    nvk_fb_blcg(blcg, gk104);
    const auto list = blcg.writes();
    CHECK(!list.empty() && writes.size() == list.size() + 2);
    for (uint64_t i = 0; i < list.size() && i + 1 < writes.size(); ++i) {
      CHECK(writes[i + 1].offset == list[i].offset && writes[i + 1].value == list[i].value);
    }
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    NvKeplerFbConfig config;
    config.flush_page = 0x1000;
    config.clock_gating = false;
    config.big_page_64k = true;
    CHECK(nvk_fb_init(bar0, nvktest::chip(0x108), config) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x100c10, 0x10}, {0x100c80, 0x1}}));
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    NvKeplerFbConfig config;
    config.flush_page = 0x1080;   // not 256-byte aligned
    CHECK(nvk_fb_init(bar0, gk104, config) == NvKeplerStatus::BadArgument);
    config.flush_page = uint64_t{1} << 40;
    CHECK(nvk_fb_init(bar0, gk104, config) == NvKeplerStatus::BadArgument);
    CHECK(nvk_fb_init(bar0, NvKeplerChip{}, config) == NvKeplerStatus::UnknownChip);
    CHECK(bar0.writes().empty());
  }
}

void bars() {
  std::vector<uint8_t> block(4096, 0);
  mf::NvMemFifoGf100Bar bar;
  bar.bar = 2;
  bar.block = ByteView(block.data(), block.size());
  bar.block_address = 0x10000;
  bar.space.address = 0x20000;
  bar.bar_bytes = 32 * kMiB;
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    CHECK(nvk_bar_bind(bar0, time, nvktest::chip(0xe4), bar) == NvKeplerStatus::Ok);
    CHECK(bar0.writes_to(0x001714).size() == 1 && bar0.writes_to(0x001714).back() == 0x80000010u);
    CHECK(bar0.writes_to(0x070000).size() == 2);   // flushed twice (7.4 step 5 and 14.3 recovery step 2)
    // The instance block holds the page directory (9.4): 0x200 address, 0x208 limit (size - 1).
    CHECK(block[0x201] == 0x00 && block[0x202] == 0x02 && block[0x208] == 0xff && block[0x20a] == 0xff && block[0x20b] == 0x01);
    CHECK(nvk_bar_unbind(bar0, time, nvktest::chip(0xe4), 2) == NvKeplerStatus::Ok);
    CHECK(bar0.peek(0x001714) == 0x00000010u);
  }
  {
    // BAR1 halved is refused (only BAR2 may be halved), and an unknown BAR number.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    mf::NvMemFifoGf100Bar bad = bar;
    bad.bar = 1;
    bad.halve = true;
    CHECK(nvk_bar_bind(bar0, time, nvktest::chip(0xe4), bad) == NvKeplerStatus::BadArgument);
    bad.bar = 3;
    CHECK(nvk_bar_bind(bar0, time, nvktest::chip(0xe4), bad) == NvKeplerStatus::BadArgument);
    CHECK(nvk_bar_unbind(bar0, time, nvktest::chip(0xe4), 0) == NvKeplerStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  {
    // A flush that never finishes: Timeout after the documented wait.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x070000).reset_value(0x2).read_only(0x2);
    FakeDriverTime time;
    CHECK(nvk_bar_bind(bar0, time, nvktest::chip(0xe4), bar) == NvKeplerStatus::Timeout);
    CHECK(time.total_delay_us() >= 1'000'000);
  }
}

}  // namespace

int main() {
  vram();
  fb_init();
  bars();
  return nvktest::report("NvKeplerFbTest");
}
