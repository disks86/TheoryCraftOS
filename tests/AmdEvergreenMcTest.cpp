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

// VRAM sizing (docs/Hardware/AMD/EvergreenNorthernIslands.md 9.1), the waits of 6.3, mc_stop / mc_resume (12.4, with the DCE5 DP SST
// stream stop and the DCE6 blanking) and mc_program (9.2, with and without AGP, the Fusion FB offset) against register models.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

void sizing() {
  {
    FakeAmdEvergreenGpu gpu(chip(0x6898));
    gpu.mmio.poke(0x2760, 1u << 8);
    gpu.mmio.poke(0x2004, 0x2000);
    gpu.mmio.poke(0x5428, 1024);
    const VramInfo v = read_vram_info(gpu.hw);
    CHECK(v.channel_bits == 64 && v.channels == 4 && v.bus_width == 256 && v.vram_bytes == (1ull << 30) && v.vm_fb_offset == 0);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(0x6898));
    gpu.mmio.poke(0x2760, (1u << 11) | (1u << 8));   // the override wins
    gpu.mmio.poke(0x2004, 0x3000);
    const VramInfo v = read_vram_info(gpu.hw);
    CHECK(v.channel_bits == 16 && v.channels == 8 && v.bus_width == 128);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(0x9802));   // Palm: FUS_MC_ARB_RAMCFG, CONFIG_MEMSIZE in bytes
    gpu.mmio.poke(0x2768, 0);
    gpu.mmio.poke(0x2760, 1u << 8);
    gpu.mmio.poke(0x5428, 0x20000000);
    const VramInfo v = read_vram_info(gpu.hw);
    CHECK(v.channel_bits == 32 && v.channels == 1 && v.vram_bytes == 0x20000000);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(0x9900));   // Aruba: MiB, and the carve-out offset
    gpu.mmio.poke(0x5428, 512);
    gpu.mmio.poke(0x2068, 0x123);
    const VramInfo v = read_vram_info(gpu.hw);
    CHECK(v.vram_bytes == (512ull << 20) && v.vm_fb_offset == (0x123ull << 22));
  }
}

void waits() {
  FakeAmdEvergreenGpu gpu(chip(0x6898));
  gpu.mmio.poke(0x0E50, 0x100);
  CHECK(!wait_for_mc_idle(gpu.hw));
  CHECK(gpu.time.total_delay_us() >= 100000);
  gpu.mmio.poke(0x0E50, 0xE0FF);   // other bits do not count
  CHECK(wait_for_mc_idle(gpu.hw));
  CHECK(crtc_offset(0) == 0 && crtc_offset(2) == 0x9800 && crtc_offset(5) == 0xBC00 && crtc_offset(6) == 0);
  // Frame counter: changes after two reads; a stuck counter times out; a CRTC the chip does not have is refused.
  gpu.mmio.define(0x6E98 + 0xC00).script({7, 7, 8});
  CHECK(wait_for_frame(gpu.hw, 1));
  CHECK(!wait_for_frame(gpu.hw, 0));
  FakeAmdEvergreenGpu cedar(chip(0x68E8));
  CHECK(!wait_for_frame(cedar.hw, 4));
  // Vertical blank: an off CRTC returns at once; a CRTC whose position does not move gives up after 100 polls.
  wait_for_vblank(gpu.hw, 0);
  CHECK(gpu.mmio.read_count(0x6E8C) == 0);
  gpu.mmio.poke(0x6E70, 1);
  gpu.mmio.poke(0x6E8C, 1);   // stuck in vertical blank
  wait_for_vblank(gpu.hw, 0);
  CHECK(gpu.mmio.read_count(0x6E8C) == 101 && gpu.mmio.read_count(0x6E90) == 2);
  // A normal pass: in blank, out of it, back in.
  FakeAmdEvergreenGpu g2(chip(0x6898));
  g2.mmio.poke(0x6E70, 1);
  g2.mmio.define(0x6E8C).script({1, 1, 0, 0, 0, 1});
  wait_for_vblank(g2.hw, 0);
  CHECK(g2.mmio.read_count(0x6E8C) == 6);
}

void stop_resume_evergreen() {
  FakeAmdEvergreenGpu gpu(chip(0x6898));
  gpu.mmio.poke(0x300, 0x00030001);
  gpu.mmio.poke(0x328, 0x10);
  gpu.mmio.poke(0x6E70 + 0xC00, 1);                         // CRTC 1 scanning out
  gpu.mmio.define(0x6E8C + 0xC00).script({0, 1});           // vblank arrives at the second read
  gpu.mmio.define(0x6E98 + 0xC00).script({3, 4});           // a frame later
  gpu.mmio.poke(0x5490, 3);
  McSave save;
  mc_stop(gpu.hw, &save);
  CHECK(save.vga_render_control == 0x00030001 && save.vga_hdp_control == 0x10);
  CHECK(gpu.mmio.peek(0x300) == 0);
  // CRTC 1: lock, read-request disable, unlock; then the EFI workaround clears MASTER_EN under the lock.
  CHECK(gpu.mmio.writes_to(0x6ED4 + 0xC00) == (std::vector<uint64_t>{1, 0, 1, 0}));
  const auto ctl = gpu.mmio.writes_to(0x6E70 + 0xC00);
  CHECK(ctl.size() == 2 && ctl[0] == ((1u << 24) | 1u) && ctl[1] == (1u << 24));
  CHECK(!save.crtc_enabled[1]);                             // recorded off (12.4 step 4)
  CHECK(gpu.mmio.writes_to(0x6ED4).empty());                // CRTC 0 was off
  CHECK(save.mc_idle && gpu.mmio.peek(0x5490) == 0 && (gpu.mmio.peek(0x20AC) & 7) == 1);
  CHECK(gpu.mmio.writes_to(0x6844 + 0xC00).empty() && gpu.mmio.writes_to(0x6EF4 + 0xC00).empty());
  CHECK(gpu.mmio.read_count(0x7000) == 0);                  // not DCE5: no DP stream search
  // Blackout already 1: BIF_FB_EN not touched.
  FakeAmdEvergreenGpu g2(chip(0x6898));
  g2.mmio.poke(0x20AC, 0x11);
  g2.mmio.poke(0x5490, 3);
  McSave s2;
  mc_stop(g2.hw, &s2);
  CHECK(g2.mmio.writes_to(0x5490).empty() && g2.mmio.writes_to(0x20AC).empty());

  // Resume.
  gpu.mmio.clear_log();
  const uint64_t before = gpu.time.total_delay_us();
  mc_resume(gpu.hw, save, 0x0000000F12345000ull);
  for (uint32_t c = 0; c < 6; ++c) {
    const uint32_t o = crtc_offset(c);
    CHECK(gpu.mmio.peek(0x681C + o) == 0xF && gpu.mmio.peek(0x6820 + o) == 0xF);
    CHECK(gpu.mmio.peek(0x6810 + o) == 0x12345000 && gpu.mmio.peek(0x6814 + o) == 0x12345000);
  }
  CHECK(gpu.mmio.peek(0x324) == 0xF && gpu.mmio.peek(0x310) == 0x12345000);
  CHECK((gpu.mmio.peek(0x20AC) & 7) == 0 && gpu.mmio.peek(0x5490) == 3);
  CHECK(gpu.mmio.peek(0x328) == 0x10 && gpu.mmio.peek(0x300) == 0x00030001);
  CHECK(gpu.time.total_delay_us() - before >= 1000);
  const auto w = gpu.mmio.writes();
  CHECK(!w.empty() && w.back().offset == 0x300 && w[w.size() - 2].offset == 0x328);
}

void stop_aruba_blank() {
  FakeAmdEvergreenGpu gpu(chip(0x9900));
  gpu.mmio.poke(0x6E70, 1);
  gpu.mmio.define(0x6E8C).script({0, 1});
  gpu.mmio.define(0x6E98).script({1, 2});
  McSave save;
  mc_stop(gpu.hw, &save);
  CHECK(gpu.mmio.peek(0x6E74) == (1u << 8));                // CRTC_BLANK_DATA_EN on DCE6
  CHECK((gpu.mmio.peek(0x6E70) & (1u << 24)) == 0 && (gpu.mmio.peek(0x6E70) & 1) == 0);
  // Already blanked: no vertical blank wait, no blanking write.
  FakeAmdEvergreenGpu g2(chip(0x9900));
  g2.mmio.poke(0x6E70, 1);
  g2.mmio.poke(0x6E74, 1u << 8);
  McSave s2;
  mc_stop(g2.hw, &s2);
  CHECK(g2.mmio.read_count(0x6E8C) == 0 && g2.mmio.writes_to(0x6E74).empty());
  CHECK(g2.mmio.writes_to(0x6ED4) == (std::vector<uint64_t>{1, 0}));
}

void stop_dp_sst() {
  FakeAmdEvergreenGpu gpu(chip(0x6738));   // Barts: DCE5
  gpu.mmio.poke(0x6E70 + 0xC00, 1);        // CRTC 1 on, already read-disabled
  gpu.mmio.poke(0x6E70 + 0xC00, 1u | (1u << 24));
  gpu.mmio.poke(0x7000 + 0x9800, (1u << 24) | 1u);              // DIG FE 2: clock on, source CRTC 1
  gpu.mmio.poke(0x7140 + 0xA400, (1u << 2) << 8);               // DIG BE 3: front end 2, DP SST
  gpu.mmio.poke(0x7144 + 0xA400, 0x101);                        // enabled, symbol clock on
  gpu.mmio.poke(0x6618 + 0x40 * 3, 1);                          // UNIPHY 3 PLL on
  gpu.mmio.poke(0x730C + 0x9800, 0x10001);                      // stream on, status busy
  gpu.mmio.define(0x730C + 0x9800).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0x730C + 0x9800, v & ~0x10000ull); });
  McSave save;
  mc_stop(gpu.hw, &save);
  CHECK(save.dp_streams_stopped == (1u << 2));
  CHECK((gpu.mmio.peek(0x730C + 0x9800) & 1) == 0);
  CHECK((gpu.mmio.peek(0x7310 + 0x9800) & 1) == 1);
  // A back end in another mode (TMDS) is not a DP SST stream.
  FakeAmdEvergreenGpu g2(chip(0x6738));
  g2.mmio.poke(0x6E70 + 0xC00, 1u | (1u << 24));
  g2.mmio.poke(0x7000 + 0x9800, (1u << 24) | 1u);
  g2.mmio.poke(0x7140 + 0xA400, ((1u << 2) << 8) | (2u << 16));
  g2.mmio.poke(0x7144 + 0xA400, 0x101);
  g2.mmio.poke(0x6618 + 0x40 * 3, 1);
  McSave s2;
  mc_stop(g2.hw, &s2);
  CHECK(s2.dp_streams_stopped == 0 && g2.mmio.writes_to(0x730C + 0x9800).empty());
  // PLL off: not either.
  FakeAmdEvergreenGpu g3(chip(0x6738));
  g3.mmio.poke(0x6E70 + 0xC00, 1u | (1u << 24));
  g3.mmio.poke(0x7000 + 0x9800, (1u << 24) | 1u);
  g3.mmio.poke(0x7140 + 0xA400, (1u << 2) << 8);
  g3.mmio.poke(0x7144 + 0xA400, 0x101);
  McSave s3;
  mc_stop(g3.hw, &s3);
  CHECK(s3.dp_streams_stopped == 0);
}

void program() {
  FakeAmdEvergreenGpu gpu(chip(0x6898));
  gpu.mmio.poke(0x300, 0x00030005);
  gpu.mmio.poke(0x328, 0x0);
  McLayout layout;
  layout.vram_start = 0;
  layout.vram_end = 0x3FFFFFFF;
  layout.gtt_start = 0x40000000;
  layout.gtt_end = 0x5FFFFFFF;
  layout.vram_scratch = 0x3FFFF000;
  CHECK(mc_program(gpu.hw, layout));
  CHECK(gpu.mmio.writes_to(0x2C14).size() == 1 && gpu.mmio.writes_to(0x54A0) == std::vector<uint64_t>{0});
  CHECK(gpu.mmio.writes_to(0x328).front() == 0x10);    // VGA_MEMORY_DISABLE while reprogramming
  CHECK(gpu.mmio.peek(0x2034) == 0 && gpu.mmio.peek(0x2038) == 0x3FFFF && gpu.mmio.peek(0x203C) == 0x3FFFF);
  CHECK(gpu.mmio.peek(0x2024) == 0x003F0000);
  CHECK(gpu.mmio.peek(0x2C04) == 0 && gpu.mmio.peek(0x2C08) == ((2u << 7) | (1u << 30)) && gpu.mmio.peek(0x2C0C) == 0x3FFFFFFF);
  CHECK(gpu.mmio.peek(0x2030) == 0 && gpu.mmio.peek(0x2028) == 0x0FFFFFFF && gpu.mmio.peek(0x202C) == 0x0FFFFFFF);
  CHECK(gpu.mmio.writes_to(0x2898).empty());
  CHECK(gpu.mmio.peek(0x300) == 0x00000005);           // restored by mc_resume, then VSTATUS cleared
  CHECK(gpu.mmio.peek(0x5490) == 3);
  // AGP: the aperture is the union; the AGP window programmed.
  FakeAmdEvergreenGpu agp(chip(0x6898));
  layout.agp = true;
  layout.gtt_start = 0xE0000000;
  layout.gtt_end = 0xEFFFFFFF;
  layout.agp_base = 0xD0000000;
  CHECK(mc_program(agp.hw, layout));
  CHECK(agp.mmio.peek(0x2034) == 0 && agp.mmio.peek(0x2038) == 0xEFFFF);
  CHECK(agp.mmio.peek(0x2028) == 0xEFFF && agp.mmio.peek(0x202C) == 0xE000 && agp.mmio.peek(0x2030) == (0xD0000000u >> 22));
  // Palm: the Fusion FB offset keeps its low 20 bits.
  FakeAmdEvergreenGpu palm(chip(0x9802));
  palm.mmio.poke(0x2898, 0xFFFFFFFF);
  McLayout small;
  small.vram_start = 0x00300000;
  small.vram_end = 0x009FFFFF;
  CHECK(mc_program(palm.hw, small));
  CHECK(palm.mmio.peek(0x2898) == 0x093FFFFF);
  // A busy MC is reported, and the programming still happens.
  FakeAmdEvergreenGpu busy(chip(0x6898));
  busy.mmio.poke(0x0E50, 0x200);
  CHECK(!mc_program(busy.hw, small));
  CHECK(busy.mmio.writes_to(0x2024).size() == 1);
}

}  // namespace

int main() {
  sizing();
  waits();
  stop_resume_evergreen();
  stop_aruba_blank();
  stop_dp_sst();
  program();
  if (g_failed) {
    printf("AmdEvergreenMcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenMcTest: all passed\n");
  return 0;
}
