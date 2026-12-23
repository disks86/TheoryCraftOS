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

// The AVIVO and DCE scan-out (RadeonKmsCore/AmdRadeonScanout) against docs/Hardware/AMD/RadeonKmsCore.md 12.6: the surface base write
// order on DCE4 and AVIVO, the format table, the red/blue crossbars and the R5xx swap bit, 2D tiling banks from the Evergreen tile
// configuration, the SI tile mode array and the CIK macro-tile array, the pipe configurations, the viewport words, the page flips
// (DCE4 posted, AVIVO under the update lock with its bounded wait), the LUT on AVIVO, DCE4 and the DCE5/DCE8 colour pipeline, the
// scan-out position on all three layouts, the refusals, and two CRTCs loading their LUTs at once.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Board {
  explicit Board(Family family, uint32_t flags = flag::kPcie)
      : mmio("mmio", 0x20000), access(mmio, AmdRadeonChip(family, flags, 0x6738), time) {}
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  AmdRadeonScanoutShared shared;
  AmdRadeonInfoFacts facts;
};

ScanoutSurface fhd(uint64_t address) {
  ScanoutSurface s;
  s.address = address;
  s.width = s.mode_width = s.pitch_pixels = 1920;
  s.height = s.mode_height = 1080;
  return s;
}

void dce4_surface() {
  Board b(Family::Juniper);
  AmdRadeonScanout crtc(b.access, b.shared, 1);
  const uint32_t o = 0x0c00;
  b.mmio.poke(0x6808 + o, 0x101);   // a stale LUT bypass
  ScanoutSurface s = fhd(0x12'3456'7800ull);
  s.pitch_pixels = 2048;
  s.width = 2048, s.height = 1200;
  s.x = 7, s.y = 3;
  CHECK(crtc.set_surface(s, b.facts) == ScanoutStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x0338, 0}, {0x6848 + o, 0}, {0x681c + o, 0x12}, {0x6820 + o, 0x12}, {0x6810 + o, 0x34567800},
                              {0x6814 + o, 0x34567800}, {0x6804 + o, 2}, {0x680c + o, 0}, {0x6808 + o, 0x001}, {0x6824 + o, 0},
                              {0x6828 + o, 0}, {0x682c + o, 0}, {0x6830 + o, 0}, {0x6834 + o, 2048}, {0x6838 + o, 1200},
                              {0x6818 + o, 2048}, {0x6800 + o, 1}, {0x6b04 + o, 1200}, {0x6d70 + o, 4u << 16 | 2},
                              {0x6d74 + o, 1920u << 16 | 1080}, {0x6ef8 + o, 0}}));
  // The format table, crossbars and the LUT bypass.
  ScanoutWords w;
  s = fhd(0x100000);
  s.format = ScanoutFormat::Rgb2101010;
  s.swap_red_blue = true;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::Ok && w.control == (2u | 1u << 8) && w.swap == 0x220 && w.lut_bypass);
  struct Case {
    ScanoutFormat format;
    uint32_t control;
  };
  const Case cases[] = {{ScanoutFormat::C8, 0x000},      {ScanoutFormat::Rgb4444, 0x201}, {ScanoutFormat::Rgb1555, 0x001},
                        {ScanoutFormat::Bgr5551, 0x501}, {ScanoutFormat::Rgb565, 0x101},  {ScanoutFormat::Rgb8888, 0x002},
                        {ScanoutFormat::Bgr1010102, 0x402}};
  for (const Case& c : cases) {
    s.format = c.format;
    s.swap_red_blue = false;
    CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::Ok && w.control == c.control && w.swap == 0);
  }
  s.format = ScanoutFormat::C8;
  s.swap_red_blue = true;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadFormat);
  // Evergreen 2D tiling: banks from the tile configuration (1 → 8 banks, field 2).
  s = fhd(0x100000);
  s.tiling.mode = ScanoutTileMode::Tiled2D;
  s.tiling.bank_width = 1, s.tiling.bank_height = 2, s.tiling.macro_tile_aspect = 3, s.tiling.tile_split = 4;
  b.facts.tile_config = 1u << 4;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::Ok);
  CHECK(w.control == (2u | 2u << 2 | 1u << 6 | 2u << 11 | 4u << 13 | 3u << 18 | 4u << 20));
  b.facts.tile_config = 3u << 4;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadTiling);
  b.facts.tile_config = 0;
  s.tiling.tile_split = 7;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadTiling);
  s.tiling = ScanoutTiling{};
  s.tiling.mode = ScanoutTileMode::Tiled1D;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::Ok && w.control == (2u | 2u << 20));
  // Refusals: misaligned or too high an address, sizes.
  CHECK(crtc.compute(fhd(0x100080), b.facts, &w) == ScanoutStatus::BadAddress);
  CHECK(crtc.compute(fhd(1ull << 40), b.facts, &w) == ScanoutStatus::BadAddress);
  s = fhd(0x100000);
  s.x = 1;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadSize);
  s = fhd(0x100000);
  s.pitch_pixels = 1900;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadSize);
  s = fhd(0x100000);
  s.width = s.pitch_pixels = 16384;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadSize);   // Evergreen: 8192
  s.mode_height = 0;
  CHECK(crtc.compute(s, b.facts, &w) == ScanoutStatus::BadSize);
  AmdRadeonScanout none(b.access, b.shared, 6);
  CHECK(none.compute(fhd(0x100000), b.facts, &w) == ScanoutStatus::BadCrtc);
  b.mmio.clear_log();
  s = fhd(0x100080);
  CHECK(crtc.set_surface(s, b.facts) == ScanoutStatus::BadAddress && b.mmio.writes().empty());
}

void si_cik() {
  Board verde(Family::Verde);
  AmdRadeonScanout v(verde.access, verde.shared, 0);
  ScanoutSurface s = fhd(0x100000);
  s.format = ScanoutFormat::Rgb565;
  s.tiling.mode = ScanoutTileMode::Tiled2D;
  verde.facts.tile_mode_array[11] = 3u << 20;
  ScanoutWords w;
  CHECK(v.compute(s, verde.facts, &w) == ScanoutStatus::Ok && w.control == (0x101u | 3u << 2 | 4u << 20 | 4u << 24));
  Board tahiti(Family::Tahiti);
  AmdRadeonScanout t(tahiti.access, tahiti.shared, 0);
  CHECK(t.compute(fhd(0x100000), tahiti.facts, &w) == ScanoutStatus::Ok && w.control == (2u | 10u << 24));

  Board bonaire(Family::Bonaire);
  AmdRadeonScanout c(bonaire.access, bonaire.shared, 5);
  s = fhd(0x100000);
  s.tiling.mode = ScanoutTileMode::Tiled2D;
  s.tiling.tile_split = 2;   // 256 bytes; 64 x 4 = 256: macro-tile entry 2
  bonaire.facts.macrotile_mode_array[2] = 2u << 6;
  bonaire.facts.tile_mode_array[10] = 0x12u << 6;
  CHECK(c.compute(s, bonaire.facts, &w) == ScanoutStatus::Ok);
  CHECK(w.control == (2u | 2u << 2 | 2u << 13 | 4u << 20 | 0x12u << 24));
  s.tiling.tile_split = 6;   // 4 KiB, but 64 x 4 = 256 is smaller: still entry 2
  CHECK(c.compute(s, bonaire.facts, &w) == ScanoutStatus::Ok && ((w.control >> 2) & 3) == 2);
  s.format = ScanoutFormat::C8;
  s.tiling.tile_split = 0;   // 64 bytes: entry 0
  bonaire.facts.macrotile_mode_array[0] = 1u << 6;
  CHECK(c.compute(s, bonaire.facts, &w) == ScanoutStatus::Ok && ((w.control >> 2) & 3) == 1);
  // Interlaced viewports double on Sea Islands; odd heights round up; LB_DESKTOP_HEIGHT.
  s = fhd(0x100000);
  s.interlaced = true;
  CHECK(c.compute(s, bonaire.facts, &w) == ScanoutStatus::Ok && w.viewport_size == (1920u << 16 | 2160));
  s.interlaced = false;
  s.mode_height = 1079;
  CHECK(c.compute(s, bonaire.facts, &w) == ScanoutStatus::Ok && w.viewport_size == (1920u << 16 | 1080));
  CHECK(c.set_surface(fhd(0x100000), bonaire.facts) == ScanoutStatus::Ok && bonaire.mmio.peek(0x6b0c + 0xbc00) == 1080 &&
        bonaire.mmio.writes_to(0x6b04 + 0xbc00).empty() && bonaire.mmio.writes_to(0x03ec) == (std::vector<uint64_t>{0}));
  CHECK(v.compute(s, verde.facts, &w) == ScanoutStatus::Ok && w.viewport_size == (1920u << 16 | 1080));
  s.interlaced = true;
  CHECK(v.compute(s, verde.facts, &w) == ScanoutStatus::Ok && w.viewport_size == (1920u << 16 | 1080));   // no doubling before CIK
}

void avivo_surface() {
  // R5xx: the swap bit, macro and micro tiling bits, no swap control register, no high address.
  Board rv515(Family::RV515);
  AmdRadeonScanout c(rv515.access, rv515.shared, 0);
  ScanoutSurface s = fhd(0xc000'0000);
  s.swap_red_blue = true;
  s.tiling.mode = ScanoutTileMode::Tiled2D;
  CHECK(c.set_surface(s, rv515.facts) == ScanoutStatus::Ok);
  CHECK(rv515.mmio.wrote_exactly({{0x0330, 0}, {0x6148, 0}, {0x6110, 0xc0000000u}, {0x6118, 0xc0000000u},
                                  {0x6104, 2u | 0x10000 | 0x200000 | 0x100000}, {0x6108, 0}, {0x6124, 0}, {0x6128, 0},
                                  {0x612c, 0}, {0x6130, 0}, {0x6134, 1920}, {0x6138, 1080}, {0x6120, 1920}, {0x6100, 1},
                                  {0x652c, 1080}, {0x6580, 0}, {0x6584, 1920u << 16 | 1080}, {0x60e4, 3}}));
  ScanoutWords w;
  s = fhd(0x1'0000'0000ull);
  CHECK(c.compute(s, rv515.facts, &w) == ScanoutStatus::BadAddress);   // no high register before RV770
  s = fhd(0x1000);
  s.format = ScanoutFormat::Bgr5551;
  CHECK(c.compute(s, rv515.facts, &w) == ScanoutStatus::BadFormat);
  s.format = ScanoutFormat::Bgr1010102;
  CHECK(c.compute(s, rv515.facts, &w) == ScanoutStatus::BadFormat);
  s.format = ScanoutFormat::Rgb4444;
  CHECK(c.compute(s, rv515.facts, &w) == ScanoutStatus::Ok && w.control == 0x201);
  s.format = ScanoutFormat::Rgb8888;
  s.tiling.mode = ScanoutTileMode::Tiled1D;
  CHECK(c.compute(s, rv515.facts, &w) == ScanoutStatus::Ok && w.control == (2u | 0x100000));
  // R600 CRTC 2: array mode, crossbars in D2GRPH_SWAP_CONTROL, the 10-bit bypass in D2GRPH_LUT_SEL.
  Board r600(Family::R600);
  AmdRadeonScanout d2(r600.access, r600.shared, 1);
  s = fhd(0x2000'0000);
  s.format = ScanoutFormat::Rgb2101010;
  s.swap_red_blue = true;
  s.tiling.mode = ScanoutTileMode::Tiled1D;
  CHECK(d2.set_surface(s, r600.facts) == ScanoutStatus::Ok);
  CHECK(r600.mmio.peek(0x6904) == (2u | 1u << 8 | 2u << 20) && r600.mmio.peek(0x690c) == 0x220 &&
        (r600.mmio.peek(0x6908) & 0x100) != 0 && r600.mmio.peek(0x0338) == 0 && r600.mmio.peek(0x68e4) == 3);
  s.tiling.mode = ScanoutTileMode::Tiled2D;
  CHECK(d2.compute(s, r600.facts, &w) == ScanoutStatus::Ok && (w.control & 0x700000) == 0x400000);
  // RV770: the address-high registers of CRTC 1 (0x6914, 0x691c), written before the low ones.
  Board rv770(Family::RV770);
  AmdRadeonScanout d1(rv770.access, rv770.shared, 0);
  CHECK(d1.set_surface(fhd(0x3'0000'1000ull), rv770.facts) == ScanoutStatus::Ok);
  CHECK(rv770.mmio.wrote_in_order({{0x6914, 3}, {0x691c, 3}, {0x6110, 0x1000}, {0x6118, 0x1000}}));
  // A legacy chip has no AVIVO surface; CRTC 2 of a single-CRTC chip does not exist.
  Board r300(Family::R300, flag::kAgp);
  AmdRadeonScanout legacy(r300.access, r300.shared, 0);
  CHECK(legacy.compute(fhd(0x1000), r300.facts, &w) == ScanoutStatus::BadCrtc);
  Board rs600(Family::RS600, flag::kIgp | flag::kSingleCrtc);
  AmdRadeonScanout second(rs600.access, rs600.shared, 1);
  CHECK(second.compute(fhd(0x1000), rs600.facts, &w) == ScanoutStatus::BadCrtc);
}

void flips() {
  Board b(Family::Cypress);
  AmdRadeonScanout c(b.access, b.shared, 2);
  const uint32_t o = 0x9800;
  CHECK(c.flip(0x2'0000'4000ull, 7680, 4, true));
  CHECK(b.mmio.wrote_exactly({{0x6848 + o, 1}, {0x6818 + o, 1920}, {0x681c + o, 2}, {0x6810 + o, 0x4000}}));
  CHECK(b.mmio.accesses().back().offset == 0x6810 + o && !b.mmio.accesses().back().write);   // posted by a read-back
  CHECK(!c.flip_pending());
  b.mmio.poke(0x6844 + o, 0x4);
  CHECK(c.flip_pending());
  CHECK(!c.flip(0x4080, 7680, 4, false) && !c.flip(0x4000, 7681, 4, false) && !c.flip(0x4000, 0, 4, false) &&
        !c.flip(0x4000, 7680, 3, false) && !c.flip(1ull << 40, 7680, 4, false));

  // AVIVO (RV770, CRTC 2): lock, control, pitch, secondary then primary high, secondary then primary, wait for pending, unlock.
  Board r(Family::RV770);
  AmdRadeonScanout d2(r.access, r.shared, 1);
  uint32_t reads = 0;
  r.mmio.define(0x6944).on_read([&reads](uint64_t v) { return ++reads >= 4 ? v | 0x4 : v & ~uint64_t{0x4}; });
  CHECK(d2.flip(0x1'0000'2000ull, 4096, 2, false));
  CHECK(r.mmio.wrote_exactly({{0x6944, 0x10000}, {0x6948, 0}, {0x6920, 2048}, {0x611c, 1}, {0x6114, 1}, {0x6918, 0x2000},
                              {0x6910, 0x2000}, {0x6944, 0x4}}));
  CHECK(d2.flip_timeouts() == 0 && r.time.total_delay_us() == 2);
  // Never pending: 100000 polls 1 us apart, counted; the lock still released.
  r.mmio.define(0x6944).on_read([](uint64_t v) { return v & ~uint64_t{0x4}; });
  const uint64_t before = r.time.total_delay_us();
  CHECK(d2.flip(0x2000, 4096, 2, false) && d2.flip_timeouts() == 1);
  CHECK(r.time.total_delay_us() - before == AmdRadeonScanout::kFlipPolls && (r.mmio.peek(0x6944) & 0x10000) == 0);
}

void luts() {
  uint16_t red[256], green[256], blue[256];
  for (uint32_t i = 0; i < 256; ++i) {
    red[i] = 0xffff;
    green[i] = static_cast<uint16_t>(i << 8);
    blue[i] = 0x0040;
  }
  const ArrayView<const uint16_t> r(red, 256), g(green, 256), bl(blue, 256);
  // AVIVO CRTC 2: LUT B, the shared access registers, GRPH_LUT_SEL bit 0 = 1.
  Board a(Family::RS690, flag::kIgp);
  AmdRadeonScanout d2(a.access, a.shared, 1);
  a.mmio.poke(0x6908, 0x100);
  CHECK(d2.load_lut(r, g, bl));
  CHECK(a.mmio.wrote_in_order({{0x6cc0, 0}, {0x6cc4, 0}, {0x6cc8, 0}, {0x6ccc, 0}, {0x6cd0, 0xffff}, {0x6cd4, 0xffff},
                               {0x6cd8, 0xffff}, {0x6480, 1}, {0x6484, 0}, {0x649c, 0x3f}, {0x6488, 0}}));
  const std::vector<uint64_t> colours = a.mmio.writes_to(0x6494);
  CHECK(colours.size() == 256 && colours[0] == (0x3ffu << 20 | 0 << 10 | 1) && colours[255] == (0x3ffu << 20 | 0x3fcu << 10 | 1));
  CHECK(a.mmio.peek(0x6908) == 0x101);
  // DCE4: per-CRTC registers, no colour pipeline.
  Board e(Family::Redwood);
  AmdRadeonScanout c1(e.access, e.shared, 1);
  CHECK(c1.load_lut(r, g, bl));
  const uint32_t o = 0x0c00;
  CHECK(e.mmio.wrote_in_order({{0x6a00 + o, 0}, {0x6a04 + o, 0}, {0x6a10 + o, 0xffff}, {0x6a18 + o, 0xffff}, {0x69e0 + o, 0},
                               {0x69f8 + o, 7}, {0x69e4 + o, 0}}));
  CHECK(e.mmio.writes_to(0x69f0 + o).size() == 256 && e.mmio.writes_to(0x68d4 + o).empty() && e.time.total_delay_us() == 0);
  // DCE5: 10 ms, then the input side, the LUT, the output side with the CSC code.
  Board n(Family::Cayman);
  AmdRadeonScanout c0(n.access, n.shared, 0);
  CHECK(c0.load_lut(r, g, bl, 3));
  CHECK(n.time.total_delay_us() == 10000);
  CHECK(n.mmio.wrote_in_order({{0x68d4, 0}, {0x68b4, 0x10}, {0x68c4, 0x10}, {0x6840, 0}, {0x6a00, 0}, {0x69e4, 0}, {0x6960, 0},
                               {0x6964, 0}, {0x6a80, 0}, {0x68f0, 3}, {0x6940, 0}}));
  CHECK(n.mmio.writes_to(0x6af0).empty());
  // DCE8: the cursor alpha blend too.
  Board k(Family::Kaveri, flag::kIgp);
  AmdRadeonScanout c3(k.access, k.shared, 3);
  CHECK(c3.load_lut(r, g, bl) && k.mmio.peek(0x6af0 + 0xa400) == 0x2 && k.mmio.peek(0x68f0 + 0xa400) == 0);
  // Refusals.
  k.mmio.clear_log();
  CHECK(!c3.load_lut(r.first(255), g, bl) && !c3.load_lut(r, g, bl, 6) && k.mmio.writes().empty());
}

void positions() {
  Board e(Family::Juniper);
  AmdRadeonScanout c(e.access, e.shared, 2);
  e.mmio.poke(0x6e34 + 0x9800, 4u << 16 | 1084);
  e.mmio.poke(0x6e90 + 0x9800, 1500u << 16 | 500);
  ScanoutPosition p;
  CHECK(c.position(&p) && p.vpos == 500 && p.hpos == 1500 && p.has_hpos && !p.in_vblank && p.vblank_start == 1084 && p.vblank_end == 4);
  e.mmio.poke(0x6e90 + 0x9800, 1100);
  CHECK(c.position(&p) && p.in_vblank);
  e.mmio.poke(0x6e90 + 0x9800, 2);
  CHECK(c.position(&p) && p.in_vblank);
  Board a(Family::RV670);
  AmdRadeonScanout d2(a.access, a.shared, 1);
  a.mmio.poke(0x6824, 0x1fff0000u | 600);
  a.mmio.poke(0x68a0, 0xffff0000u | 0x1fff);
  CHECK(d2.position(&p) && p.vpos == 0x1fff && p.hpos == 0x1fff && p.vblank_end == 0x1fff && p.in_vblank);
  Board l(Family::R300, flag::kAgp);
  AmdRadeonScanout lc(l.access, l.shared, 1);
  l.mmio.poke(0x0308, 767u << 16 | 805);
  l.mmio.poke(0x0310, 770u << 16 | 12);
  l.mmio.poke(0x03fc, 1);
  CHECK(lc.position(&p) && p.vpos == 770 && !p.has_hpos && p.in_vblank && p.vblank_start == 768 && p.vblank_end == 806);
  Board single(Family::RV100, flag::kPci | flag::kSingleCrtc);
  AmdRadeonScanout none(single.access, single.shared, 1);
  CHECK(!none.position(&p));
}

void lut_threads() {
  // Two CRTCs of an AVIVO chip load their LUTs at once: each RW_SELECT is followed by its own 256 colours.
  Board a(Family::RV530);
  AmdRadeonScanout d1(a.access, a.shared, 0), d2(a.access, a.shared, 1);
  uint16_t ramp[256];
  for (uint32_t i = 0; i < 256; ++i) ramp[i] = static_cast<uint16_t>(i * 257);
  const ArrayView<const uint16_t> v(ramp, 256);
  std::thread t1([&]() { for (int i = 0; i < 20; ++i) (void)d1.load_lut(v, v, v); });
  std::thread t2([&]() { for (int i = 0; i < 20; ++i) (void)d2.load_lut(v, v, v); });
  t1.join();
  t2.join();
  uint32_t colours = 0, selects = 0;
  bool interleaved = false;
  for (const RegisterModel::Write& w : a.mmio.writes()) {
    if (w.offset == 0x6480) {
      interleaved |= selects > 0 && colours != 256;
      colours = 0;
      ++selects;
    } else if (w.offset == 0x6494) {
      ++colours;
    }
  }
  CHECK(selects == 40 && colours == 256 && !interleaved);
}

}  // namespace

int main() {
  dce4_surface();
  si_cik();
  avivo_surface();
  flips();
  luts();
  positions();
  lut_threads();
  if (g_failed != 0) {
    printf("AmdRadeonScanoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonScanoutTest: all passed\n");
  return 0;
}
