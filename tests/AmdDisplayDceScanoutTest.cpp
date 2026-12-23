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

// The DCE CRTC and graphics surface of DisplayCore.md 12.2.6 and 9.3 (AmdDisplayDceScanout) against register models of DCE 6.0, 8.0,
// 11.2 and 12.0 with the offsets taken from DisplayCore.RegistersDce.md: the DTD arithmetic and the front-porch minimum, the VBIOS
// calls and the driver's own writes around them in order, the surface set-up in order with every field at its place, the tiling forms
// per generation, the crossbars and the FP16 prescale, rotation, flips with the lock released on every path, stereo, and refusals that
// write nothing.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDceScanout.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using S = AmdDisplayStatus;

struct Rig {
  RegisterModel mmio{"dce", 0x1000000};
  AmdDisplayRegisterMap map;
  AmdDisplayDceScanout scanout;
  explicit Rig(AmdDisplayVersion v) : map(mmio, amd_display_register_table(v), segments(v)), scanout(map, v) {}
  static AmdDisplaySegmentBases segments(AmdDisplayVersion v) {
    AmdDisplayIdentity id;
    id.version = v;
    return amd_display_default_segments(id);
  }
};

// A VBIOS that records its calls and how many register writes had happened at each.
struct FakeCrtcVbios : IAmdDisplayDceCrtcVbios {
  RegisterModel* mmio = nullptr;
  std::vector<AmdVbiosDtdTiming> timings;
  struct Enable { uint32_t crtc; bool enable; uint64_t writes_before; };
  std::vector<Enable> enables;
  uint64_t writes_at_timing = 0;
  bool fail = false;
  bool set_crtc_using_dtd_timing(const AmdVbiosDtdTiming& t) override {
    writes_at_timing = mmio->write_count();
    timings.push_back(t);
    return !fail;
  }
  bool enable_crtc(uint32_t crtc, bool enable) override {
    enables.push_back({crtc, enable, mmio->write_count()});
    return !fail;
  }
};

AmdDceTiming timing_1080p() {
  AmdDceTiming t;
  t.h_total = 2200, t.h_active = 1920, t.h_front_porch = 88, t.h_sync_width = 44;
  t.v_total = 1125, t.v_active = 1080, t.v_front_porch = 4, t.v_sync_width = 5;
  return t;
}

constexpr uint64_t dw(uint64_t dword) { return dword * 4; }

void test_dtd() {
  AmdVbiosDtdTiming d;
  CHECK(amd_dce_dtd_timing(2, timing_1080p(), &d) == S::Ok);
  CHECK(d.crtc == 2 && d.h_total == 2200 && d.h_addressable == 1920 && d.h_sync_start == 2008 && d.h_sync_width == 44);
  CHECK(d.v_total == 1125 && d.v_addressable == 1080 && d.v_sync_start == 1084 && d.v_sync_width == 5);

  // Borders enter the sync start; the front-porch minimum is 1 line, 2 when interlaced.
  AmdDceTiming t = timing_1080p();
  t.h_border_right = 8, t.h_border_left = 8, t.h_active = 1904, t.v_front_porch = 0;
  CHECK(amd_dce_dtd_timing(0, t, &d) == S::Ok);
  CHECK(d.h_sync_start == 1904 + 8 + 88 && d.v_sync_start == 1081 && d.h_border_left == 8 && d.h_border_right == 8);
  t.interlaced = true;
  CHECK(amd_dce_dtd_timing(0, t, &d) == S::Ok && d.v_sync_start == 1082 && d.interlaced);

  // Refusals.
  AmdDceTiming bad = timing_1080p();
  bad.h_front_porch = 281;   // 281 + 1920 > 2200
  CHECK(amd_dce_dtd_timing(0, bad, &d) == S::BadArgument);
  bad = timing_1080p();
  bad.h_sync_width = 193;    // blank after the front porch is 192
  CHECK(amd_dce_dtd_timing(0, bad, &d) == S::BadArgument);
  bad = timing_1080p();
  bad.v_sync_width = 42;     // 1125 - 1084 = 41
  CHECK(amd_dce_dtd_timing(0, bad, &d) == S::BadArgument);
  bad = timing_1080p();
  bad.h_total = 0x10000;
  CHECK(amd_dce_dtd_timing(0, bad, &d) == S::BadArgument);
  CHECK(amd_dce_dtd_timing(6, timing_1080p(), &d) == S::BadArgument);
  bad = timing_1080p();
  bad.v_sync_width = 0;
  CHECK(amd_dce_dtd_timing(0, bad, &d) == S::BadArgument);
  bad = timing_1080p();
  bad.h_front_porch = 0xFFFFFFFFu;   // no wrap in the sums
  CHECK(amd_dce_dtd_timing(0, bad, &d) == S::BadArgument);
}

void test_timing_and_enable() {
  Rig rig(AmdDisplayVersion::Dce112);
  FakeCrtcVbios vbios;
  vbios.mmio = &rig.mmio;
  AmdDceTiming t = timing_1080p();
  t.h_count_by_two = true;
  CHECK(rig.scanout.program_timing(vbios, 1, t) == S::Ok);
  CHECK(vbios.timings.size() == 1 && vbios.timings[0].crtc == 1 && vbios.timings[0].h_sync_start == 2008 && vbios.timings[0].h_count_by_two);
  // The driver writes CRTC_HORZ_COUNT_BY2_EN itself, after the table (CRTC1_CRTC_COUNT_CONTROL at 0x1DA9).
  CHECK(vbios.writes_at_timing == 0);
  CHECK(rig.mmio.wrote_exactly({{dw(0x1DA9), 1}}));

  // Enable: master update mode and lock to 0, then EnableCRTC.
  rig.mmio.poke(dw(0x1DBE), 2);
  rig.mmio.poke(dw(0x1DBD), 0x101);
  rig.mmio.clear_log();
  CHECK(rig.scanout.enable_crtc(vbios, 1, true) == S::Ok);
  CHECK(rig.mmio.wrote_exactly({{dw(0x1DBE), 0}, {dw(0x1DBD), 0x100}}));
  CHECK(vbios.enables.size() == 1 && vbios.enables[0].crtc == 1 && vbios.enables[0].enable && vbios.enables[0].writes_before == 2);
  // Disable: only the table.
  rig.mmio.clear_log();
  CHECK(rig.scanout.enable_crtc(vbios, 1, false) == S::Ok);
  CHECK(rig.mmio.write_count() == 0 && vbios.enables.size() == 2 && !vbios.enables[1].enable);

  // A failing table: Failed, and nothing of the driver's own written.
  vbios.fail = true;
  rig.mmio.clear_log();
  CHECK(rig.scanout.program_timing(vbios, 1, t) == S::Failed);
  CHECK(rig.scanout.enable_crtc(vbios, 0, false) == S::Failed);
  CHECK(rig.mmio.write_count() == 0);
  vbios.fail = false;
  // A bad timing never reaches the VBIOS.
  const uint64_t calls = vbios.timings.size();
  AmdDceTiming bad = t;
  bad.v_active = 1200;
  CHECK(rig.scanout.program_timing(vbios, 1, bad) == S::BadArgument);
  CHECK(vbios.timings.size() == calls && rig.mmio.write_count() == 0);
  CHECK(rig.scanout.enable_crtc(vbios, 6, true) == S::BadArgument);

  // DCE 6 lists no master update registers: only the table runs.
  Rig dce6(AmdDisplayVersion::Dce60);
  vbios.mmio = &dce6.mmio;
  CHECK(dce6.scanout.enable_crtc(vbios, 0, true) == S::Ok);
  CHECK(dce6.mmio.write_count() == 0);
  CHECK(dce6.scanout.program_timing(vbios, 0, timing_1080p()) == S::Ok);
  CHECK(dce6.mmio.wrote_exactly({{dw(0x1BA9), 0}}));

  // Not a DCE.
  Rig dcn(AmdDisplayVersion::Dcn10);
  vbios.mmio = &dcn.mmio;
  CHECK(dcn.scanout.program_timing(vbios, 0, timing_1080p()) == S::NotSupported);
  CHECK(dcn.scanout.enable_crtc(vbios, 0, true) == S::NotSupported);
}

AmdDceSurface surface_8888() {
  AmdDceSurface s;
  s.format = AmdDceGrphFormat::Argb8888;
  s.order = AmdDceComponentOrder::Abgr;
  s.tiling.array_mode = 4, s.tiling.num_banks = 2, s.tiling.bank_width = 1, s.tiling.bank_height = 2, s.tiling.macro_tile_aspect = 1;
  s.tiling.tile_split = 3, s.tiling.pipe_config = 0x12, s.tiling.micro_tile_mode = 1;
  s.width = 1920, s.height = 1080, s.pitch_pixels = 2048;
  s.address = 0x12'3456'7800ull;
  return s;
}

void test_surface_dce112() {
  Rig rig(AmdDisplayVersion::Dce112);
  rig.mmio.poke(dw(0x1C03), 0x3);   // GRPH_ENDIAN_SWAP of pipe 1 is left alone
  CHECK(rig.scanout.program_surface(1, surface_8888()) == S::Ok);
  const uint32_t control = 2u | 2u << 2 | 1u << 6 | 0u << 8 | 2u << 11 | 3u << 13 | 1u << 18 | 4u << 20 | 0x12u << 24 | 1u << 29 | 1u << 31;
  CHECK(rig.mmio.wrote_exactly({
      {dw(0x1C00), 1},                           // GRPH_ENABLE
      {dw(0x1C01), control},                     // GRPH_CONTROL
      {dw(0x1C03), 0x3 | 2u << 4 | 2u << 8},     // GRPH_SWAP_CNTL: red and blue crossbars 2
      {dw(0x1C2D), 0},                           // PRESCALE_GRPH_CONTROL
      {dw(0x1C0B), 0}, {dw(0x1C0C), 0}, {dw(0x1C0D), 1920}, {dw(0x1C0E), 1080},
      {dw(0x1C06), 2048},                        // GRPH_PITCH
      {dw(0x1C9E), 0},                           // HW_ROTATION
      {dw(0x1C11), 1u << 16},                    // GRPH_UPDATE_LOCK
      {dw(0x1C12), 0},                           // at the vertical sync
      {dw(0x1C07), 0x12}, {dw(0x1C04), 0x34567800},
      {dw(0x1C11), 0},
  }));

  // Rotation 90: the ends swap. FP16: the prescale select and the three signs.
  rig.mmio.clear_log();
  AmdDceSurface s = surface_8888();
  s.rotation = AmdDceRotation::Rotate90;
  s.format = AmdDceGrphFormat::Argb16161616Float;
  s.order = AmdDceComponentOrder::Argb;
  CHECK(rig.scanout.program_surface(0, s) == S::Ok);
  CHECK(rig.mmio.peek(dw(0x1A0D)) == 1080 && rig.mmio.peek(dw(0x1A0E)) == 1920 && rig.mmio.peek(dw(0x1A9E)) == 1);
  CHECK(rig.mmio.peek(dw(0x1A2D)) == 0xF);
  CHECK((rig.mmio.peek(dw(0x1A01)) & 0x703) == 3);   // depth 3, format 0
  CHECK(rig.mmio.peek(dw(0x1A03)) == 0);
  // RGBA8888: all four crossbars 3.
  s = surface_8888();
  s.order = AmdDceComponentOrder::Rgba;
  CHECK(rig.scanout.program_surface(2, s) == S::Ok);
  CHECK(rig.mmio.peek(dw(0x1E03)) == (3u << 4 | 3u << 6 | 3u << 8 | 3u << 10));
  // The other depth/format pairs.
  const struct { AmdDceGrphFormat f; uint32_t depth, format; } pairs[] = {
      {AmdDceGrphFormat::Palette8, 0, 0}, {AmdDceGrphFormat::Argb1555, 1, 0}, {AmdDceGrphFormat::Rgb565, 1, 1},
      {AmdDceGrphFormat::Argb2101010, 2, 1}, {AmdDceGrphFormat::Argb16161616, 3, 0}};
  for (const auto& p : pairs) {
    s = surface_8888();
    s.format = p.f;
    s.order = AmdDceComponentOrder::Argb;
    CHECK(rig.scanout.program_surface(3, s) == S::Ok);
    const uint32_t c = uint32_t(rig.mmio.peek(dw(0x4001)));
    CHECK((c & 3) == p.depth && ((c >> 8) & 7) == p.format);
    CHECK(rig.mmio.peek(dw(0x402D)) == 0);
  }

  // Refusals write nothing.
  rig.mmio.clear_log();
  s = surface_8888();
  s.address |= 0x80;
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.address = 1ull << 40;   // GRPH_PRIMARY_SURFACE_ADDRESS_HIGH is 8 bits here
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.format = AmdDceGrphFormat::Rgb565;
  s.order = AmdDceComponentOrder::Rgba;
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.format = AmdDceGrphFormat::Palette8;
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.pitch_pixels = 1000;
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.pitch_pixels = 0x8000;   // GRPH_PITCH is 15 bits
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.tiling.pipe_config = 0x20;   // 5 bits
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.tiling.sw_mode = 9;   // a GFX9 field on DCE 11.2
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.width = 0;
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  s = surface_8888();
  s.rotation = AmdDceRotation(4);
  CHECK(rig.scanout.program_surface(0, s) == S::BadArgument);
  CHECK(rig.scanout.program_surface(6, surface_8888()) == S::MissingRegister);
  CHECK(rig.mmio.write_count() == 0);

  CHECK(rig.scanout.disable_surface(4) == S::Ok);
  CHECK(rig.mmio.wrote_exactly({{dw(0x4200), 0}}));
}

void test_flips() {
  Rig rig(AmdDisplayVersion::Dce112);
  // Immediate stereo flip: lock, H retrace, primary high/low, secondary high/low, unlock.
  CHECK(rig.scanout.flip(0, 0x1000, 0x20'0000'2000ull, true) == S::Ok);
  CHECK(rig.mmio.wrote_exactly({{dw(0x1A11), 1u << 16}, {dw(0x1A12), 1}, {dw(0x1A07), 0}, {dw(0x1A04), 0x1000},
                                {dw(0x1A08), 0x20}, {dw(0x1A05), 0x2000}, {dw(0x1A11), 0}}));
  bool pending = true;
  CHECK(rig.scanout.flip_pending(0, &pending) == S::Ok && !pending);
  rig.mmio.poke(dw(0x1A11), 1u << 2);
  CHECK(rig.scanout.flip_pending(0, &pending) == S::Ok && pending);
  // A bad secondary is refused before the lock is taken.
  rig.mmio.clear_log();
  CHECK(rig.scanout.flip(0, 0x1000, 0x2001, false) == S::BadArgument);
  CHECK(rig.scanout.flip(0, 0x1001, 0, false) == S::BadArgument);
  CHECK(rig.mmio.write_count() == 0);

  // DCE 12 (segment 2): the GFX9 tiling form and the surface address registers at SEG2 + dword.
  Rig dce12(AmdDisplayVersion::Dce120);
  AmdDceSurface s;
  s.format = AmdDceGrphFormat::Argb2101010;
  s.tiling.sw_mode = 25, s.tiling.num_banks = 4, s.tiling.num_shader_engines = 2, s.tiling.num_pipes = 3, s.tiling.se_enable = true;
  s.width = 3840, s.height = 2160, s.pitch_pixels = 3840, s.address = 0x80'0000'0000ull;
  CHECK(dce12.scanout.program_surface(1, s) == S::Ok);
  const uint64_t seg2 = 0x34C0;
  const uint32_t control = 2u | 1u << 2 | 1u << 8 | 4u << 12 | 2u << 18 | 25u << 20 | 3u << 28 | 1u << 31;
  CHECK(dce12.mmio.peek(dw(seg2 + 0x055B + 0x200)) == control);
  CHECK(dce12.mmio.wrote_in_order({{dw(seg2 + 0x0561 + 0x200), 0x80}, {dw(seg2 + 0x055E + 0x200), 0}, {dw(seg2 + 0x056A + 0x200), 0}}));
  // GFX6-8 fields are refused on DCE 12.
  dce12.mmio.clear_log();
  s.tiling.array_mode = 4;
  CHECK(dce12.scanout.program_surface(1, s) == S::BadArgument);
  CHECK(dce12.mmio.write_count() == 0);

  // DCE 6 has no GRPH_MICRO_TILE_MODE: 0 is accepted, anything else refused. DCE 8 has it (bits 30:29).
  Rig dce6(AmdDisplayVersion::Dce60);
  AmdDceSurface t = surface_8888();
  CHECK(dce6.scanout.program_surface(0, t) == S::BadArgument);
  CHECK(dce6.mmio.write_count() == 0);
  t.tiling.micro_tile_mode = 0;
  CHECK(dce6.scanout.program_surface(0, t) == S::Ok);
  CHECK(dce6.mmio.peek(dw(0x1A01)) == (2u | 2u << 2 | 1u << 6 | 2u << 11 | 3u << 13 | 1u << 18 | 4u << 20 | 0x12u << 24 | 1u << 31));
  // ... and no HW_ROTATION in its companion: a rotated surface is refused there.
  dce6.mmio.clear_log();
  t.rotation = AmdDceRotation::Rotate180;
  CHECK(dce6.scanout.program_surface(0, t) == S::BadArgument);
  CHECK(dce6.mmio.write_count() == 0);
  Rig dce8(AmdDisplayVersion::Dce80);
  CHECK(dce8.scanout.program_surface(0, surface_8888()) == S::Ok);
  CHECK(((dce8.mmio.peek(dw(0x1A01)) >> 29) & 3) == 1);

  // Not a DCE.
  Rig dcn(AmdDisplayVersion::Dcn20);
  CHECK(dcn.scanout.program_surface(0, surface_8888()) == S::NotSupported);
  CHECK(dcn.scanout.flip(0, 0x1000, 0, false) == S::NotSupported);
  CHECK(dcn.mmio.write_count() == 0);
}

}  // namespace

int main() {
  test_dtd();
  test_timing_and_enable();
  test_surface_dce112();
  test_flips();
  if (g_failed != 0) {
    printf("AmdDisplayDceScanoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDceScanoutTest: all passed\n");
  return 0;
}
