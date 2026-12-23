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

// Scanout flips and output dithering of R300-R500 (AMD/R300/AmdR300Display) against docs/Hardware/AMD/R300.md 12.1 and 12.4, on a
// register model whose CRTC latches the new base a few reads after the lock (legacy: CRTC_OFFSET bit 30; AVIVO: D1GRPH_UPDATE bit 2
// after the primary address write): the exact write sequence of both styles on both CRTCs, the pending state, CRTCs that never latch
// (the lock is still released), bad arguments, and the bit-depth control values of every encoder.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Display.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kR300 = 0x4144, kR420 = 0x4A48, kRs690 = 0x791E, kR520 = 0x7100;

struct Rig {
  explicit Rig(uint16_t id) : chip(make(id)), model("mmio", 0x10000), access(model, chip, time) {}
  // Legacy CRTC `crtc`: bit 30 of CRTC_OFFSET reads set `after` reads after a write with the lock (never with `after` = 0).
  void legacy_latch(uint32_t crtc, uint32_t after) {
    const uint32_t reg = 0x0224 + crtc * 0x100;
    model.define(reg).on_write([this, reg](uint64_t value) {
      reads = 0;
      model.poke(reg, value & ~uint64_t{1u << 30});
    });
    model.define(reg).on_read([this, after](uint64_t value) -> uint64_t {
      if (after != 0 && (value & (1u << 31)) != 0 && ++reads >= after) return value | (1u << 30);
      return value;
    });
  }
  // AVIVO CRTC `crtc`: D1GRPH_UPDATE bit 2 set by the primary address write while the lock is held (never with `latch` false).
  void avivo_latch(uint32_t crtc, bool latch) {
    const uint32_t update = 0x6144 + crtc * 0x800, primary = 0x6110 + crtc * 0x800;
    model.define(primary).on_write([this, update, latch](uint64_t) {
      if (latch && (model.peek(update) & (1u << 16)) != 0) model.poke_bits(update, 1u << 2);
    });
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeDriverTime time;
  AmdR300Access access;
  uint32_t reads = 0;
};

void test_legacy_flip() {
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    Rig rig(kR300);
    rig.legacy_latch(crtc, 3);
    const uint32_t step = crtc * 0x100;
    FlipRequest r;
    r.crtc = crtc, r.base = 0x123400, r.pitch_pixels = 1366;
    CHECK(page_flip(rig.access, r) == FlipStatus::Ok);
    const uint32_t p = (1366 + 7) / 8;
    CHECK(rig.model.wrote_exactly({{0x0224 + step, 0x123400u | 1u << 31}, {0x022C + step, p | p << 16}, {0x0224 + step, 0x123400u}}));
    CHECK(rig.model.read_count(0x0224 + step) == 3);
    CHECK(legacy_crtc_pitch(1366) == (171u | 171u << 16) && legacy_crtc_pitch(1024) == (128u | 128u << 16));
    // Pending while bit 30 reads set.
    rig.model.poke(0x0224 + step, 1u << 30);
    CHECK(flip_pending(rig.access, crtc));
    rig.model.poke(0x0224 + step, 0);
    CHECK(!flip_pending(rig.access, crtc));
  }
  // A CRTC that never latches: the standard timeout, and the lock is released anyway.
  Rig rig(kR420);
  rig.legacy_latch(1, 0);
  FlipRequest r;
  r.crtc = 1, r.base = 0x800, r.pitch_pixels = 64;
  CHECK(page_flip(rig.access, r) == FlipStatus::Timeout);
  const std::vector<uint64_t> writes = rig.model.writes_to(0x0324);
  CHECK(writes.size() == 2 && writes[1] == 0x800);
  CHECK(rig.time.total_delay_us() >= AmdR300Access::kStandardPolls);
  // Bad arguments write nothing.
  Rig bad(kR300);
  FlipRequest b;
  b.crtc = 2, b.pitch_pixels = 64;
  CHECK(page_flip(bad.access, b) == FlipStatus::BadCrtc);
  b.crtc = 0, b.base = 0x40000000;
  CHECK(page_flip(bad.access, b) == FlipStatus::BadSurface);
  b.base = 0, b.pitch_pixels = 0;
  CHECK(page_flip(bad.access, b) == FlipStatus::BadSurface);
  b.pitch_pixels = 0xFFFFu * 8 + 1;
  CHECK(page_flip(bad.access, b) == FlipStatus::BadSurface);
  CHECK(bad.model.write_count() == 0);
  CHECK(!flip_pending(bad.access, 2));
}

void test_avivo_flip() {
  for (uint16_t id : {kRs690, kR520}) {
    for (uint32_t crtc = 0; crtc < 2; ++crtc) {
      Rig rig(id);
      rig.avivo_latch(crtc, true);
      const uint32_t step = crtc * 0x800;
      rig.model.poke(0x6144 + step, 0x00000001);   // an unrelated bit the read-modify-write keeps
      FlipRequest r;
      r.crtc = crtc, r.base = 0xE0010000ull, r.pitch_pixels = 1920, r.immediate = crtc == 1;
      CHECK(page_flip(rig.access, r) == FlipStatus::Ok);
      CHECK(rig.model.wrote_exactly({{0x6144 + step, 0x10001u},
                                     {0x6148 + step, crtc == 1 ? 1u : 0u},
                                     {0x6120 + step, 1920},
                                     {0x6118 + step, 0xE0010000u},
                                     {0x6110 + step, 0xE0010000u},
                                     {0x6144 + step, 0x00000005u}}));
      // Pending until the CRTC clears bit 2 at the blank.
      CHECK(flip_pending(rig.access, crtc));
      rig.model.poke(0x6144 + step, 0x1);
      CHECK(!flip_pending(rig.access, crtc));
    }
  }
  Rig rig(kR520);
  rig.avivo_latch(0, false);
  FlipRequest r;
  r.base = 0x1000, r.pitch_pixels = 64;
  CHECK(page_flip(rig.access, r) == FlipStatus::Timeout);
  CHECK((rig.model.peek(0x6144) & (1u << 16)) == 0);   // the lock is released
  FlipRequest b = r;
  b.base = 0x100000000ull;
  CHECK(page_flip(rig.access, b) == FlipStatus::BadSurface);
  b = r, b.pitch_pixels = 0;
  CHECK(page_flip(rig.access, b) == FlipStatus::BadSurface);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(FlipStatus::Timeout); ++i) CHECK(flip_status_name(static_cast<FlipStatus>(i))[0] != '?');
}

void test_dither() {
  CHECK(bit_depth_control_register(AvivoEncoder::Tmdsa) == 0x7894 && bit_depth_control_register(AvivoEncoder::Lvtma) == 0x7A94);
  CHECK(bit_depth_control_register(AvivoEncoder::Dvoa) == 0x7988 && bit_depth_control_register(AvivoEncoder::Ddia) == 0x7214);
  CHECK(bit_depth_control_value(6, false) == 0x1 && bit_depth_control_value(6, true) == 0x100);
  CHECK(bit_depth_control_value(8, false) == 0x11 && bit_depth_control_value(8, true) == 0x1100);
  CHECK(bit_depth_control_value(10, true) == 0 && bit_depth_control_value(0, false) == 0);
  Rig rig(kRs690);
  CHECK(set_output_dither(rig.access, AvivoEncoder::Lvtma, 6, true));
  CHECK(set_output_dither(rig.access, AvivoEncoder::Tmdsa, 8, false));
  CHECK(set_output_dither(rig.access, AvivoEncoder::Dvoa, 10, true));
  CHECK(rig.model.wrote_exactly({{0x7A94, 0x100}, {0x7894, 0x11}, {0x7988, 0}}));
  CHECK(!set_output_dither(rig.access, static_cast<AvivoEncoder>(9), 6, true));
  Rig legacy(kR300);
  CHECK(!set_output_dither(legacy.access, AvivoEncoder::Tmdsa, 6, true) && legacy.model.write_count() == 0);
}

}  // namespace

int main() {
  test_legacy_flip();
  test_avivo_flip();
  test_dither();
  if (g_failed) {
    printf("AmdR300DisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300DisplayTest: all passed\n");
  return 0;
}
