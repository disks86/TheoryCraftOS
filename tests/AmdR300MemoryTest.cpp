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

// Video memory of R300-R500 and RS4xx-RS7xx (AMD/R300/AmdR300Memory) against docs/Hardware/AMD/R300.md 9.1, 9.2 and 12.2: sizing per
// family, bus width, the IntegratedSystemInfo clocks, the address layout with its cuts and alignment, and the MC programming with the
// legacy and AVIVO display stop and resume, including CRTCs that never move.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id, BusFacts bus = {}) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

struct Rig {
  explicit Rig(uint16_t id, BusFacts bus = {})
      : chip(make(id, bus)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time) {
    model.poke(0x00E0, 1u << 16);
    model.poke(0x0150, 0x14);
    model.define(0x03C2).width(1);   // GENMO_WT: an 8-bit VGA register
    spaces.set_mc(0x08, 1u << 4);   // RV515 MC idle
    spaces.set_mc(0x00, 0x3);       // R520 / RS600 MC idle
    spaces.set_mc(0x90, 1);         // RS690 MC idle
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

void test_sizing_discrete() {
  MemoryInputs in;
  in.bar0_base = 0xE0000000, in.bar0_size = 256 * kMiB;
  {
    Rig rig(0x4E44);   // R300, single-function, BIOS left HDP_APER_CNTL clear: one aperture
    rig.model.poke(0x0108, 64 * kMiB);
    rig.model.poke(0x00F8, 128 * kMiB);
    MemoryInfo info;
    CHECK(size_memory(rig.access, in, &info));
    CHECK(info.aperture_size == 64 * kMiB && info.real_size == 128 * kMiB && info.visible_size == 64 * kMiB);
    CHECK(info.mc_size == 256 * kMiB);   // the larger of real size and BAR 0
    CHECK(rig.model.writes_to(0x0130).empty());
    rig.model.poke(0x0130, 1u << 23);   // the BIOS set it: twice
    CHECK(size_memory(rig.access, in, &info) && info.aperture_size == 128 * kMiB);
    CHECK(rig.model.writes_to(0x0130).empty());
  }
  {
    BusFacts multi;
    multi.multifunction = true;
    Rig rig(0x4E44, multi);   // multifunction: one aperture whatever the bit says
    rig.model.poke(0x0108, 64 * kMiB);
    rig.model.poke(0x0130, 1u << 23);
    rig.model.poke(0x00F8, 128 * kMiB);
    MemoryInfo info;
    CHECK(size_memory(rig.access, in, &info) && info.aperture_size == 64 * kMiB);
  }
  {
    Rig rig(0x4E50);   // RV350: HDP_APER_CNTL set, twice the aperture, capped at BAR 0
    rig.model.poke(0x0108, 256 * kMiB);
    rig.model.poke(0x00F8, 0);   // reads 0: 8 MiB, written back
    rig.model.poke(0x0140, 1);
    MemoryInfo info;
    CHECK(size_memory(rig.access, in, &info));
    CHECK((rig.model.peek(0x0130) & (1u << 23)) != 0);
    CHECK(info.aperture_size == 256 * kMiB && info.real_size == 8 * kMiB && info.memsize_written);
    CHECK(rig.model.peek(0x00F8) == 8 * kMiB && info.visible_size == 8 * kMiB && info.bus_width_bits == 128);
  }
  {
    Rig rig(0x4A48);   // user limit: real size only
    rig.model.poke(0x0108, 128 * kMiB);
    rig.model.poke(0x00F8, 256 * kMiB);
    rig.model.poke(0x0140, 2);
    MemoryInputs limited = in;
    limited.user_limit = 64 * kMiB;
    MemoryInfo info;
    CHECK(size_memory(rig.access, limited, &info));
    CHECK(info.real_size == 64 * kMiB && info.mc_size == 256 * kMiB && info.bus_width_bits == 256);
  }
}

void test_sizing_igp() {
  MemoryInputs in;
  in.bar0_base = 0xD0000000, in.bar0_size = 128 * kMiB;
  {
    Rig rig(0x5A41);   // RS400: NB_TOM
    rig.model.poke(0x015C, (0x3FFFu << 16) | 0x3000u);
    rig.model.poke(0x0108, 64 * kMiB);
    MemoryInfo info;
    CHECK(size_memory(rig.access, in, &info));
    CHECK(info.real_size == 256 * kMiB && info.igp_base == 0x30000000 && rig.model.peek(0x00F8) == 256 * kMiB);
    CHECK(info.bus_width_bits == 128);
    rig.model.poke(0x015C, (0x2000u << 16) | 0x3000u);   // top below start: refused
    CHECK(!size_memory(rig.access, in, &info));
  }
  {
    Rig rig(0x791E);   // RS690 with sideport memory and 384 MiB: the first 128 MiB skipped
    rig.model.poke(0x00F8, 384 * kMiB);
    rig.spaces.set_mc(0x100, 0x5FFF4000);
    MemoryInputs side = in;
    side.sideport_present = true;
    MemoryInfo info;
    CHECK(size_memory(rig.access, side, &info));
    CHECK(info.igp_base == 0x40000000 + 128 * kMiB && info.real_size == 256 * kMiB && info.aperture_size == 128 * kMiB);
    CHECK(info.visible_size == 128 * kMiB);
    CHECK(size_memory(rig.access, in, &info) && info.igp_base == 0x40000000 && info.real_size == 384 * kMiB);
  }
  {
    Rig rig(0x7941);   // RS600: base from MC 0x04
    rig.model.poke(0x00F8, 128 * kMiB);
    rig.spaces.set_mc(0x04, 0x37FF3000);
    MemoryInfo info;
    CHECK(size_memory(rig.access, in, &info) && info.igp_base == 0x30000000);
  }
  {
    Rig rig(0x791E);   // CONFIG_MEMSIZE 0 on an IGP: refused
    MemoryInfo info;
    CHECK(!size_memory(rig.access, in, &info));
  }
}

void test_bus_width_and_clocks() {
  {
    Rig rig(0x7140);
    rig.spaces.set_mc(0x05, 0);
    CHECK(memory_bus_width(rig.access) == 64);
    rig.spaces.set_mc(0x05, 1);
    CHECK(memory_bus_width(rig.access) == 128);
  }
  {
    Rig rig(0x7100);
    rig.spaces.set_mc(0x08, (2u << 24) | (1u << 23));
    CHECK(memory_bus_width(rig.access) == 256);
    rig.spaces.set_mc(0x08, 0);
    CHECK(memory_bus_width(rig.access) == 32);
  }
  IgpSystemInfo none;
  IgpClocks c = igp_clocks(none, 0);
  CHECK(c.sideport_mclk_mhz == 200 && c.system_mclk_mhz == 200 && c.ht_clk_mhz == 1000 && c.ht_width == 8);
  CHECK(c.k8_bandwidth == 800 && c.ht_bandwidth == 1600 && c.sideport_bandwidth == 280);
  IgpSystemInfo v1;
  v1.crev = 1, v1.boot_memory_clock_10khz = 33300, v1.k8_memory_clock_mhz = 0, v1.fsb_clock_mhz = 800, v1.ht_link_width = 16;
  c = igp_clocks(v1, 0);
  CHECK(c.sideport_mclk_mhz == 333 && c.system_mclk_mhz == 400 && c.ht_clk_mhz == 800 && c.ht_width == 16 && c.ht_bandwidth == 2560);
  c = igp_clocks(v1, 53300);
  CHECK(c.system_mclk_mhz == 533);
  v1.k8_memory_clock_mhz = 667;
  CHECK(igp_clocks(v1, 53300).system_mclk_mhz == 667);
  IgpSystemInfo v2;
  v2.crev = 2, v2.boot_sideport_clock_10khz = 40000, v2.ht_link_freq_10khz = 200000, v2.min_ht_link_width = 8;
  c = igp_clocks(v2, 0);
  CHECK(c.sideport_mclk_mhz == 400 && c.system_mclk_mhz == 667 && c.ht_clk_mhz == 2000 && c.ht_width == 8);
  v2.boot_uma_clock_10khz = 80000;
  CHECK(igp_clocks(v2, 53300).system_mclk_mhz == 800);
}

void test_layout() {
  MemoryInfo info;
  info.real_size = 128 * kMiB, info.mc_size = 128 * kMiB;
  MemoryInputs in;
  in.bar0_base = 0xE0000000, in.bar0_size = 128 * kMiB;
  AddressLayout layout;
  // R300 PCI: VRAM at the BAR address, GART below it (more room before).
  CHECK(compute_layout(make(0x4E44), in, info, &layout) == LayoutError::Ok);
  CHECK(layout.vram_start == 0xE0000000 && layout.vram_end == 0xE7FFFFFF);
  CHECK(layout.gtt_start == 0xC0000000 && layout.gtt_size == 512 * kMiB && layout.gtt_end == 0xDFFFFFFF);
  CHECK(location_value(layout.vram_start, layout.vram_end) == 0xE7FFE000u);
  // RV515: VRAM at 0, GART after it.
  info.mc_size = 256 * kMiB;
  CHECK(compute_layout(make(0x7140), in, info, &layout) == LayoutError::Ok);
  CHECK(layout.vram_start == 0 && layout.gtt_start == 0x10000000 && layout.gtt_end == 0x2FFFFFFF);
  // The chipset GART is aligned to its size.
  MemoryInfo igp;
  igp.real_size = igp.mc_size = 128 * kMiB, igp.igp_base = 0x78000000;
  CHECK(compute_layout(make(0x791E), in, igp, &layout) == LayoutError::Ok);
  CHECK(layout.vram_start == 0x78000000 && layout.gtt_start == 0x80000000 && layout.gtt_size == 512 * kMiB);
  CHECK((layout.gtt_start & (layout.gtt_size - 1)) == 0);
  MemoryInputs odd = in;
  odd.gart_size = 100 * kMiB;   // not allowed: 32 MiB
  CHECK(compute_layout(make(0x5A41), odd, igp, &layout) == LayoutError::Ok && layout.gtt_size == 32 * kMiB);
  CHECK((layout.gtt_start & (32 * kMiB - 1)) == 0);
  CHECK(chipset_gart_size(64 * kMiB) == 64 * kMiB && chipset_gart_size(4096 * kMiB) == 32 * kMiB && chipset_gart_size(0) == 32 * kMiB);
  CHECK(chipset_gart_size_code(32 * kMiB) == 0 && chipset_gart_size_code(512 * kMiB) == 4 && chipset_gart_size_code(2048 * kMiB) == 6);
  // The MC window would pass 4 GiB: cut to BAR 0.
  MemoryInfo big;
  big.real_size = 512 * kMiB, big.mc_size = 512 * kMiB;
  MemoryInputs high = in;
  high.bar0_base = 0xF0000000, high.bar0_size = 128 * kMiB;
  CHECK(compute_layout(make(0x4A48), high, big, &layout) == LayoutError::Ok);
  CHECK(layout.cut_to_bar && layout.mc_size == 128 * kMiB && layout.real_size == 128 * kMiB && layout.vram_end == 0xF7FFFFFF);
  // AGP: the GART window is the bridge's aperture; overlapping VRAM is cut.
  BusFacts agp;
  agp.agp_capability = true, agp.agp_requested = true;
  MemoryInputs aperture = in;
  aperture.agp_base = 0xD0000000, aperture.agp_size = 256 * kMiB;
  CHECK(compute_layout(make(0x4E44, agp), aperture, info, &layout) == LayoutError::Ok);
  CHECK(layout.gtt_start == 0xD0000000 && layout.gtt_end == 0xDFFFFFFF && !layout.cut_to_bar);
  aperture.agp_base = 0xE4000000;
  CHECK(compute_layout(make(0x4E44, agp), aperture, info, &layout) == LayoutError::Ok && layout.cut_to_bar);
  // No room at all, and bad inputs.
  MemoryInfo full;
  full.real_size = full.mc_size = 4096ull * kMiB;
  CHECK(compute_layout(make(0x7140), in, full, &layout) == LayoutError::NoRoomForGart);
  MemoryInfo empty;
  CHECK(compute_layout(make(0x7140), in, empty, &layout) == LayoutError::BadInputs);
  MemoryInputs no_gart = in;
  no_gart.gart_size = 0;
  CHECK(compute_layout(make(0x7140), no_gart, info, &layout) == LayoutError::BadInputs);
}

AddressLayout sample_layout() {
  AddressLayout layout;
  layout.vram_start = 0xE0000000, layout.vram_end = 0xE7FFFFFF, layout.real_size = 128 * kMiB, layout.mc_size = 128 * kMiB;
  layout.gtt_start = 0xC0000000, layout.gtt_end = 0xDFFFFFFF, layout.gtt_size = 512 * kMiB;
  return layout;
}

void test_legacy_program() {
  Rig rig(0x4E44);
  rig.model.poke(0x03C2, 0x23);          // GENMO_WT with VGA_RAM_EN
  rig.model.poke(0x0050, (1u << 25) | (1u << 16));
  rig.model.poke(0x0054, 0x8000);
  rig.model.poke(0x0260, 0x100);
  rig.model.poke(0x03F8, (1u << 25) | (1u << 16));
  rig.model.poke(0x0360, 0x200);
  rig.model.poke(0x0420, 1u << 30);
  AmdR300MemoryController mc(rig.access, sample_layout());
  LegacyDisplaySave save;
  mc.legacy_display_stop(&save);
  CHECK(save.genmo == 0x23 && save.crtc_gen == ((1u << 25) | (1u << 16)) && save.cur2_offset == 0x200);
  CHECK(rig.model.peek(0x03C2) == 0x21);
  CHECK(rig.model.writes_to(0x0260) == (std::vector<uint64_t>{0x80000100u, 0x100u}));
  CHECK(rig.model.peek(0x0054) == (0x8000u | (1u << 10)));
  CHECK(rig.model.peek(0x0050) == ((1u << 25) | (1u << 26)));
  CHECK(rig.model.peek(0x03F8) == ((1u << 25) | (1u << 23) | (1u << 26)));
  CHECK(rig.model.peek(0x0420) == 0 && rig.model.peek(0x0740) == 0);
  CHECK(mc.legacy_mc_program() == Wait::Ok);
  CHECK(rig.model.peek(0x014C) == 0x0FFFFFFF && rig.model.peek(0x0170) == 0 && rig.model.peek(0x015C) == 0);
  CHECK(rig.model.peek(0x0148) == 0xE7FFE000u);
  mc.legacy_display_resume(save);
  CHECK(rig.model.peek(0x023C) == 0xE0000000u && rig.model.peek(0x033C) == 0xE0000000u);
  CHECK(rig.model.peek(0x03C2) == 0x23 && rig.model.peek(0x0050) == save.crtc_gen && rig.model.peek(0x03F8) == save.crtc2_gen);
  CHECK(rig.model.writes_to(0x0260).size() == 2);   // the cursor offsets are not restored
  CHECK(rig.model.violations().empty());

  // AGP: the location, base and upper base bits.
  BusFacts agp;
  agp.agp_capability = true, agp.agp_requested = true;
  Rig rig2(0x4E44, agp);
  AmdR300MemoryController mc2(rig2.access, sample_layout());
  mc2.set_agp(0x1C0000000ull);
  CHECK(mc2.program() == Wait::Ok);
  CHECK(rig2.model.peek(0x014C) == 0xDFFFC000u && rig2.model.peek(0x0170) == 0xC0000000u && rig2.model.peek(0x015C) == 1);

  // RS400: only MC_FB_LOCATION (AGP_BASE_2 / NB_TOM untouched); MC idle is bit 2.
  Rig rs(0x5A41);
  rs.model.poke(0x015C, 0x3FFF3000);
  AmdR300MemoryController mc3(rs.access, sample_layout());
  CHECK(mc3.program() == Wait::Ok);
  CHECK(rs.model.writes_to(0x015C).empty() && rs.model.writes_to(0x014C).empty() && rs.model.peek(0x0148) == 0xE7FFE000u);

  // MC never idle: reported, FB location still written.
  Rig busy(0x4E44);
  busy.model.poke(0x0150, 0);
  AmdR300MemoryController mc4(busy.access, sample_layout());
  CHECK(mc4.program() == Wait::Timeout && busy.model.peek(0x0148) == 0xE7FFE000u);
}

void test_avivo_program() {
  AddressLayout layout = sample_layout();
  layout.vram_start = 0, layout.vram_end = 0x0FFFFFFF, layout.gtt_start = 0x10000000, layout.gtt_end = 0x2FFFFFFF;
  {
    Rig rig(0x7140);
    rig.model.poke(0x0300, 0x10101);
    rig.model.poke(0x0328, 0x5);
    rig.model.poke(0x6080, 1);   // CRTC 1 on, CRTC 2 off
    uint32_t frames = 0;
    rig.model.define(0x60A4).on_read([&](uint64_t) -> uint64_t { return ++frames; });
    AmdR300MemoryController mc(rig.access, layout);
    AvivoDisplaySave save;
    CHECK(mc.avivo_display_stop(&save) == 0);
    CHECK(rig.model.peek(0x0300) == 0 && save.vga_render == 0x10101 && save.vga_hdp == 5);
    CHECK(rig.model.peek(0x6080) == (1u << 24));   // read requests off, then the CRTC off
    CHECK(!save.crtc_enabled[0] && !save.crtc_enabled[1]);
    CHECK(rig.model.writes_to(0x60E8) == (std::vector<uint64_t>{1, 0, 1, 0}));
    CHECK(rig.model.writes_to(0x6880).empty());
    CHECK(mc.avivo_mc_program() == Wait::Ok);
    CHECK(rig.model.peek(0x00F8) == 128 * kMiB && rig.spaces.mc(0x01) == 0x0FFF0000u && rig.model.peek(0x0134) == 0);
    CHECK(rig.spaces.mc(0x02) == 0xFFFFFFFFu && rig.spaces.mc(0x03) == 0 && rig.spaces.mc(0x04) == 0);
    CHECK(mc.avivo_display_resume(save) == 0);
    CHECK(rig.model.writes_to(0x6110).size() == 1 && rig.model.writes_to(0x6918).size() == 1 && rig.model.writes_to(0x0310).size() == 1);
    CHECK(rig.model.peek(0x0328) == 5 && rig.model.peek(0x0300) == 0x10101);
    CHECK(rig.model.wrote_in_order({{0x0328, 5}, {0x0300, 0x10101}}));
    CHECK(rig.spaces.protocol_errors() == 0);
  }
  {
    // A CRTC whose frame counter never moves: the waits expire (reported), the sequence completes.
    Rig rig(0x7100);
    rig.model.poke(0x6880, 1 | (1u << 24));   // CRTC 2 on, read requests already off
    AmdR300MemoryController mc(rig.access, layout);
    AvivoDisplaySave save;
    CHECK(mc.avivo_display_stop(&save) == 1);
    CHECK(rig.model.peek(0x6880) == (1u << 24) && rig.model.writes_to(0x6880).size() == 1);
    CHECK(mc.avivo_mc_program() == Wait::Ok);
    CHECK(rig.spaces.mc(0x04) == 0x0FFF0000u && rig.spaces.mc(0x05) == 0xFFFFFFFFu);
  }
  {
    Rig rig(0x7941);   // RS600
    AmdR300MemoryController mc(rig.access, layout);
    CHECK(mc.program() == Wait::Ok);
    CHECK(rig.spaces.mc(0x05) == 0x0FFFFFFFu && rig.spaces.mc(0x04) == 0x0FFF0000u);
    CHECK(rig.spaces.mc_writes_to(0x05).size() == 1);
  }
  {
    Rig rig(0x791E);   // RS690
    AmdR300MemoryController mc(rig.access, layout);
    CHECK(mc.program() == Wait::Ok && rig.spaces.mc(0x100) == 0x0FFF0000u && rig.spaces.mc_writes().size() == 1);
  }
  {
    Rig rig(0x791E);   // MC never idle
    rig.spaces.set_mc(0x90, 0);
    AmdR300MemoryController mc(rig.access, layout);
    CHECK(mc.program() == Wait::Timeout);
  }
}

void test_vblank() {
  {
    Rig rig(0x4E44);   // CRTC off: at once
    CHECK(wait_vertical_blank(rig.access, 0));
    CHECK(rig.model.read_count(0x005C) == 0);
  }
  {
    Rig rig(0x4E44);   // scanning: status goes 1, 1, 0, 0, 1
    rig.model.poke(0x0050, 1u << 25);
    rig.model.define(0x005C).script({1, 1, 0, 0, 1});
    CHECK(wait_vertical_blank(rig.access, 0));
  }
  {
    Rig rig(0x4E44);   // CRTC on but stopped: the scan line never changes, give up
    rig.model.poke(0x03F8, 1u << 25);
    CHECK(!wait_vertical_blank(rig.access, 1));
  }
  {
    Rig rig(0x7140);
    rig.model.poke(0x6880, 1);
    uint32_t line = 0;
    rig.model.define(0x68A0).on_read([&](uint64_t) -> uint64_t { return ++line; });
    rig.model.define(0x689C).on_read([&](uint64_t) -> uint64_t { return line > 300 ? 1 : 0; });
    CHECK(wait_vertical_blank(rig.access, 1));
    CHECK(!wait_vertical_blank(rig.access, 2));
  }
}

}  // namespace

int main() {
  test_sizing_discrete();
  test_sizing_igp();
  test_bus_width_and_clocks();
  test_layout();
  test_legacy_program();
  test_avivo_program();
  test_vblank();
  if (g_failed) {
    printf("AmdR300MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300MemoryTest: all passed\n");
  return 0;
}
