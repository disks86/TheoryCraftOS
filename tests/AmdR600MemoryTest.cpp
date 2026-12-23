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

// R600/R700 memory controller (R600R700/AmdR600Memory) against register models: the memory configuration of 9.1 (channel width
// and count for both RAMCFG layouts, the 0xE0000000 clamp, the visible size, the IGP base, a dead and an unposted chip), the
// address map of 9.2 (GTT after or before VRAM, a shrunk GTT, AGP), MC stop/resume of 7.4 (CRTC disable order, blackout, surface
// addresses, VGA state, timeouts), and the MC programming steps with their exact values for R6xx, R7xx and AGP.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar2 = 0x10000;
constexpr uint64_t kMiB = 1ull << 20;

void test_memory_config() {
  FakeDriverTime time;
  {  // R6xx: CHANSIZE (bit 7) set, NOOFCHAN 2 -> 4 channels of 64 bits; 512 MiB; BAR 0 of 256 MiB.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
    bar.poke(r6::kRamcfg, 1u << 7);
    bar.poke(r6::kChmap, 2u << 12);
    bar.poke(r6::kConfigMemsize, 512 * kMiB);
    AmdR600MemoryConfig config;
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 64 && config.channels == 4 && config.bus_bits() == 256);
    CHECK(config.vram_bytes == 512 * kMiB && !config.vram_clamped && config.visible_bytes == 256 * kMiB && config.vram_base == 0);
    // CHANSIZE_OVERRIDE (bit 10) wins: 16 bits. NOOFCHAN 3 -> 8, 0 -> 1.
    bar.poke(r6::kRamcfg, (1u << 7) | (1u << 10));
    bar.poke(r6::kChmap, 3u << 12);
    CHECK(read_memory_config(mmio, 1024 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 16 && config.channels == 8 && config.visible_bytes == 512 * kMiB);   // capped at the VRAM size
    bar.poke(r6::kRamcfg, 0);
    bar.poke(r6::kChmap, 0);
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 32 && config.channels == 1);
    // The R7xx bits at their R6xx places mean nothing here: bit 8 and bit 11 are not CHANSIZE / CHANSIZE_OVERRIDE on R6xx.
    bar.poke(r6::kRamcfg, (1u << 8) | (1u << 11));
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 32);
    // Above 0xE0000000: clamped.
    bar.poke(r6::kConfigMemsize, 0xF0000000u);
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.vram_bytes == kMaxVramBytes && config.vram_clamped);
    // Not posted (0) and dead (all-ones): the output is untouched.
    AmdR600MemoryConfig untouched;
    untouched.channels = 99;
    bar.poke(r6::kConfigMemsize, 0);
    CHECK(read_memory_config(mmio, 256 * kMiB, &untouched) == AmdR600MemoryStatus::NoMemory && untouched.channels == 99);
    bar.set_dead(true);
    CHECK(read_memory_config(mmio, 256 * kMiB, &untouched) == AmdR600MemoryStatus::DeviceLost && untouched.channels == 99);
  }
  {  // R7xx: MC_ARB_RAMCFG at its own offset; CHANSIZE bit 8, CHANSIZE_OVERRIDE bit 11.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
    bar.poke(r7::kMcArbRamcfg, 1u << 8);
    bar.poke(r6::kChmap, 1u << 12);
    bar.poke(r6::kConfigMemsize, 1024 * kMiB);
    AmdR600MemoryConfig config;
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 64 && config.channels == 2 && config.ramcfg == (1u << 8));
    bar.poke(r7::kMcArbRamcfg, (1u << 8) | (1u << 11));
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 16);
    bar.poke(r7::kMcArbRamcfg, 1u << 7);   // the R6xx CHANSIZE place
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.channel_bits == 32);
  }
  {  // IGP: the base from MC_VM_FB_LOCATION (low 16 bits, 16 MiB units); discrete boards ignore it.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RS780, 0x9610, true), time);
    bar.poke(r6::kConfigMemsize, 128 * kMiB);
    bar.poke(r6::kMcVmFbLocation, 0x00C700C0u);
    AmdR600MemoryConfig config;
    CHECK(read_memory_config(mmio, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok);
    CHECK(config.vram_base == 0xC0000000ull && config.visible_bytes == 128 * kMiB);
    RegisterModel bar2("bar2", kBar2);
    AmdR600Mmio discrete(bar2, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
    bar2.poke(r6::kConfigMemsize, 128 * kMiB);
    bar2.poke(r6::kMcVmFbLocation, 0x00C700C0u);
    CHECK(read_memory_config(discrete, 256 * kMiB, &config) == AmdR600MemoryStatus::Ok && config.vram_base == 0);
  }
}

void test_address_map() {
  AmdR600MemoryConfig config;
  config.vram_bytes = 256 * kMiB;
  config.visible_bytes = 256 * kMiB;
  AmdR600AddressMap map;
  CHECK(choose_address_map(config, 512 * kMiB, nullptr, &map) == AmdR600MemoryStatus::Ok);
  CHECK(map.layout.vram_start == 0 && map.layout.vram_end == 256 * kMiB - 1);
  CHECK(map.layout.gtt_start == 256 * kMiB && map.layout.gtt_size == 512 * kMiB && !map.layout.gtt_shrunk && !map.agp);
  // An IGP at 0xC0000000: the gap before VRAM is larger, so the GTT ends at the VRAM start.
  config.vram_base = 0xC0000000ull;
  config.vram_bytes = 128 * kMiB;
  CHECK(choose_address_map(config, 512 * kMiB, nullptr, &map) == AmdR600MemoryStatus::Ok);
  CHECK(map.layout.vram_start == 0xC0000000ull && map.layout.vram_end == 0xC7FFFFFFull);
  CHECK(map.layout.gtt_start == 0xA0000000ull && map.layout.gtt_end == 0xBFFFFFFFull);
  // The clamped maximum: 512 MiB left after VRAM; a 1 GiB request shrinks to it.
  config.vram_base = 0;
  config.vram_bytes = kMaxVramBytes;
  CHECK(choose_address_map(config, 1024 * kMiB, nullptr, &map) == AmdR600MemoryStatus::Ok);
  CHECK(map.layout.gtt_start == kMaxVramBytes && map.layout.gtt_size == 512 * kMiB && map.layout.gtt_shrunk);
  CHECK(map.layout.gtt_end == 0xFFFFFFFFull);
  // No GTT size: refused, output untouched.
  AmdR600AddressMap untouched;
  untouched.agp_base = 7;
  CHECK(choose_address_map(config, 0, nullptr, &untouched) == AmdR600MemoryStatus::NoGttRoom && untouched.agp_base == 7);
  CHECK(choose_address_map(config, 100, nullptr, &untouched) == AmdR600MemoryStatus::NoGttRoom);   // below one page
  config.vram_bytes = 0;
  CHECK(choose_address_map(config, 512 * kMiB, nullptr, &untouched) == AmdR600MemoryStatus::NoMemory);
  // AGP: the GTT is the aperture; an aperture above 4 GiB is refused.
  config.vram_bytes = 256 * kMiB;
  amd_radeon::AgpAperture agp{};
  agp.base = 0xD0000000ull;
  agp.size = 256 * kMiB;
  CHECK(choose_address_map(config, 512 * kMiB, &agp, &map) == AmdR600MemoryStatus::Ok);
  CHECK(map.agp && map.agp_base == 0xD0000000ull && map.layout.gtt_start == 0xD0000000ull && map.layout.gtt_end == 0xDFFFFFFFull);
  agp.base = 0xF8000000ull;
  CHECK(choose_address_map(config, 512 * kMiB, &agp, &untouched) == AmdR600MemoryStatus::BadAgp);
  agp.base = 0x100000000ull;
  CHECK(choose_address_map(config, 512 * kMiB, &agp, &untouched) == AmdR600MemoryStatus::BadAgp);
}

// A CRTC that is on, in vertical blank, with a frame counter that moves on every read.
void crtc_running(RegisterModel& bar, uint32_t index) {
  const uint32_t at = index * display_reg::kCrtc2Offset;
  bar.poke(display_reg::kD1CrtcControl + at, display_reg::kCrtcEn);
  bar.poke(display_reg::kD1CrtcStatus + at, display_reg::kCrtcStatusVblank);
  bar.define(display_reg::kD1CrtcFrameCount + at).on_read([](uint64_t value) { return value + 1; });
}

void test_mc_stop_resume() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  bar.poke(display_reg::kVgaRenderControl, 0x00030000);
  bar.poke(display_reg::kVgaHdpControl, 0x00000010);
  crtc_running(bar, 1);   // CRTC 2 only
  AmdR600McSave save;
  mc_stop(mmio, &save);
  CHECK(save.vga_render_control == 0x00030000 && save.vga_hdp_control == 0x10 && save.timeouts == 0);
  CHECK(bar.peek(display_reg::kVgaRenderControl) == 0);
  // CRTC 2: lock, read-request disable, unlock; then lock, enable off, unlock. CRTC 1 untouched.
  const uint32_t c2 = display_reg::kCrtc2Offset;
  const std::vector<uint64_t> locks = bar.writes_to(display_reg::kD1CrtcUpdateLock + c2);
  CHECK(locks == std::vector<uint64_t>({1, 0, 1, 0}));
  const std::vector<uint64_t> controls = bar.writes_to(display_reg::kD1CrtcControl + c2);
  CHECK(controls.size() == 2 && controls[0] == (display_reg::kCrtcEn | display_reg::kCrtcDispReadRequestDisable) &&
        controls[1] == display_reg::kCrtcDispReadRequestDisable);
  CHECK(bar.writes_to(display_reg::kD1CrtcUpdateLock).empty());
  CHECK(!save.crtc_enabled[0] && !save.crtc_enabled[1]);   // mainline: recorded as not enabled after the disable
  // Blackout: BIF_FB_EN 0 before the blackout bits; 100 us wait.
  CHECK(bar.wrote_in_order({{display_reg::kBifFbEn, 0}, {0x200C, 0x3}}));
  CHECK(save.blackout_set && time.total_delay_us() >= 100);
  // Resume: surface addresses (low halves on R6xx, no high halves), VGA base, blackout off, BIF read+write, VGA state restored.
  mc_resume(mmio, &save, 0x0000000012000000ull);
  CHECK(bar.peek(display_reg::kD1GrphPrimarySurfaceAddress) == 0x12000000 && bar.peek(display_reg::kD1GrphSecondarySurfaceAddress + c2) == 0x12000000);
  CHECK(bar.writes_to(display_reg::kD1GrphPrimarySurfaceAddressHigh).empty());
  CHECK(bar.peek(display_reg::kVgaMemoryBaseAddress) == 0x12000000);
  CHECK(bar.peek(0x200C) == 0 && bar.peek(display_reg::kBifFbEn) == 3);
  CHECK(bar.peek(display_reg::kVgaHdpControl) == 0x10 && bar.peek(display_reg::kVgaRenderControl) == 0x00030000);
  CHECK(bar.wrote_in_order({{display_reg::kVgaHdpControl, 0x10}, {display_reg::kVgaRenderControl, 0x00030000}}));

  // Already blacked out: BIF_FB_EN is not written by stop.
  RegisterModel bar2("bar2", kBar2);
  AmdR600Mmio mmio2(bar2, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
  bar2.poke(0x25C0, 0x3);
  AmdR600McSave save2;
  mc_stop(mmio2, &save2);
  CHECK(!save2.blackout_set && bar2.writes_to(display_reg::kBifFbEn).empty());
  // R7xx resume writes the high halves (CRTC 1 at 0x6914/0x691C, CRTC 2 at 0x6114/0x611C).
  mc_resume(mmio2, &save2, 0x0000000100000000ull);
  CHECK(bar2.writes_to(0x6914) == std::vector<uint64_t>({1}) && bar2.writes_to(0x691C) == std::vector<uint64_t>({1}));
  CHECK(bar2.writes_to(0x6114) == std::vector<uint64_t>({1}) && bar2.writes_to(0x611C) == std::vector<uint64_t>({1}));
  CHECK(bar2.peek(0x25C0) == 0);

  // A CRTC that never reaches vertical blank and a frozen frame counter: each wait runs out and is counted; the CRTC is still
  // turned off.
  RegisterModel bar3("bar2", kBar2);
  AmdR600Mmio mmio3(bar3, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  bar3.poke(display_reg::kD1CrtcControl, display_reg::kCrtcEn);
  AmdR600McSave save3;
  const uint64_t before = time.now_us();
  mc_stop(mmio3, &save3);
  CHECK(save3.timeouts == 2);
  CHECK(time.now_us() - before >= kVblankWaitUs + kFrameWaitUs);
  CHECK((bar3.peek(display_reg::kD1CrtcControl) & display_reg::kCrtcEn) == 0);
}

void test_program_mc() {
  FakeDriverTime time;
  AmdR600MemoryConfig config;
  config.vram_bytes = 256 * kMiB;
  config.visible_bytes = 256 * kMiB;
  AmdR600AddressMap map;
  CHECK(choose_address_map(config, 512 * kMiB, nullptr, &map) == AmdR600MemoryStatus::Ok);
  {  // R6xx without AGP.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
    for (uint32_t slot = 0; slot < kHdpSurfaceSlots; ++slot) bar.poke(kHdpSurfaceFirst + slot * kHdpSurfaceStride + 8, 0xDEAD);
    bar.poke(display_reg::kD1VgaControl, 0x101);
    bar.poke(display_reg::kD2VgaControl, 0x1);
    bar.poke(display_reg::kVgaRenderControl, 0x00030001);
    const AmdR600McProgramResult result = program_mc(mmio, map, 0x0FFFF000ull);
    CHECK(result.timeouts == 0);
    for (uint32_t slot = 0; slot < kHdpSurfaceSlots; ++slot) {
      for (uint32_t reg = 0; reg < 5; ++reg) CHECK(bar.writes_to(kHdpSurfaceFirst + slot * kHdpSurfaceStride + reg * 4) == std::vector<uint64_t>({0}));
    }
    CHECK(bar.writes_to(r6::kHdpRegCoherencyFlushCntl) == std::vector<uint64_t>({0}));
    CHECK(bar.read_count(r6::kHdpDebug1) == 0);
    CHECK(bar.peek(r6::kMcVmSystemApertureLowAddr) == 0 && bar.peek(r6::kMcVmSystemApertureHighAddr) == 0x0FFFF);
    CHECK(bar.peek(r6::kMcVmSystemApertureDefaultAddr) == 0x0FFFF);
    CHECK(bar.peek(r6::kMcVmFbLocation) == 0x000F0000);
    CHECK(bar.peek(r6::kHdpNonsurfaceBase) == 0 && bar.peek(r6::kHdpNonsurfaceInfo) == 0x100 && bar.peek(r6::kHdpNonsurfaceSize) == 0x3FFFFFFF);
    CHECK(bar.peek(r6::kMcVmAgpBase) == 0 && bar.peek(r6::kMcVmAgpTop) == 0x0FFFFFFF && bar.peek(r6::kMcVmAgpBot) == 0x0FFFFFFF);
    // VGA_HDP_CONTROL = VGA_MEMORY_DISABLE before the apertures, then restored by resume.
    CHECK(bar.wrote_in_order({{display_reg::kVgaHdpControl, display_reg::kVgaMemoryDisable}, {r6::kMcVmSystemApertureLowAddr, 0},
                              {r6::kMcVmFbLocation, 0x000F0000}}));
    // VGA rendering off at the end: the status-control field and the D1/D2 mode bits cleared, other bits kept.
    CHECK(bar.peek(display_reg::kVgaRenderControl) == 0x1 && bar.peek(display_reg::kD1VgaControl) == 0x100 && bar.peek(display_reg::kD2VgaControl) == 0);
    // MC stop before the apertures, resume after (BIF_FB_EN back to 3 at the end).
    CHECK(bar.wrote_in_order({{r6::kMcVmSystemApertureLowAddr, 0}, {display_reg::kBifFbEn, 3}}));
  }
  {  // R7xx, IGP-like placement: HDP_DEBUG1 read instead of the flush write; R7xx register offsets.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
    AmdR600MemoryConfig c = config;
    c.vram_base = 0x20000000ull;
    AmdR600AddressMap m;
    CHECK(choose_address_map(c, 256 * kMiB, nullptr, &m) == AmdR600MemoryStatus::Ok);
    (void)program_mc(mmio, m, 0x20000000ull);
    CHECK(bar.read_count(r6::kHdpDebug1) == 1 && bar.writes_to(r6::kHdpRegCoherencyFlushCntl).empty());
    CHECK(bar.peek(r7::kMcVmSystemApertureLowAddr) == 0x20000 && bar.peek(r7::kMcVmSystemApertureHighAddr) == 0x2FFFF);
    CHECK(bar.peek(r7::kMcVmFbLocation) == 0x002F0020);
    CHECK(bar.peek(r6::kHdpNonsurfaceBase) == 0x200000);
    CHECK(bar.peek(r7::kMcVmAgpTop) == 0x0FFFFFFF && bar.writes_to(r6::kMcVmFbLocation).empty());
  }
  {  // AGP: the system aperture spans VRAM and the GTT; AGP top/bottom shifted by 22 (R6xx) or 16 (R7xx), base by 22.
    amd_radeon::AgpAperture agp{};
    agp.base = 0xD0000000ull;
    agp.size = 64 * kMiB;
    AmdR600AddressMap m;
    CHECK(choose_address_map(config, 512 * kMiB, &agp, &m) == AmdR600MemoryStatus::Ok);
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9505, false, true, false), time);
    (void)program_mc(mmio, m, 0);
    CHECK(bar.peek(r6::kMcVmSystemApertureLowAddr) == 0 && bar.peek(r6::kMcVmSystemApertureHighAddr) == (0xD3FFFFFFu >> 12));
    CHECK(bar.peek(r6::kMcVmAgpTop) == (0xD3FFFFFFu >> 22) && bar.peek(r6::kMcVmAgpBot) == (0xD0000000u >> 22));
    CHECK(bar.peek(r6::kMcVmAgpBase) == (0xD0000000u >> 22));
    RegisterModel bar7("bar2", kBar2);
    AmdR600Mmio mmio7(bar7, AmdR600Chip::for_tests(Family::RV730, 0x9495, false, true, false), time);
    (void)program_mc(mmio7, m, 0);
    CHECK(bar7.peek(r7::kMcVmAgpTop) == (0xD3FFFFFFu >> 16) && bar7.peek(r7::kMcVmAgpBot) == (0xD0000000u >> 16));
    CHECK(bar7.peek(r7::kMcVmAgpBase) == (0xD0000000u >> 22));
  }
  {  // MC never idle: both MC waits of the sequence and the one inside MC stop run out; the registers are still programmed.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
    bar.poke(r6::kSrbmStatus, 0x3F00);
    const AmdR600McProgramResult result = program_mc(mmio, map, 0);
    CHECK(result.timeouts == 3);
    CHECK(bar.peek(r6::kMcVmFbLocation) == 0x000F0000);
  }
  CHECK(fb_location(0, 0xFFFFFFFFull) == 0x00FF0000);
  CHECK(fb_location(0xC0000000ull, 0xC7FFFFFFull) == 0x00C700C0);
}

}  // namespace

int main() {
  test_memory_config();
  test_address_map();
  test_mc_stop_resume();
  test_program_mc();
  if (g_failed) {
    printf("AmdR600MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600MemoryTest: all passed\n");
  return 0;
}
