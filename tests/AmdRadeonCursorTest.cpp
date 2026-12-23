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

// The hardware cursor (RadeonKmsCore/AmdRadeonCursor) against docs/Hardware/AMD/RadeonKmsCore.md 12.13: the three register layouts
// (legacy, AVIVO with the RV770 high address, DCE4 at the CRTC offsets), the show/hide words through MM_INDEX, the update lock around
// every sequence, the hot-spot clipping, hiding and showing again when the cursor leaves and re-enters the visible area, the AVIVO
// 128-pixel width quirk, the legacy CUR_OFFSET and double scan, the refusals, and four threads on one cursor.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCursor.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A 128 KiB register aperture (the DCE4 CRTC blocks reach past 64 KiB) whose MM_INDEX/MM_DATA pair reaches the registers it names
// (the show/hide path).
struct Board {
  explicit Board(Family family, uint32_t flags = flag::kPcie, uint16_t device = 0x7100)
      : mmio("mmio", 0x20000), access(mmio, AmdRadeonChip(family, flags, device), time) {
    mmio.define(0x0004)
        .on_write([this](uint64_t v) { mmio.poke(mmio.peek(0x0000), v); })
        .on_read([this](uint64_t) { return mmio.peek(mmio.peek(0x0000)); });
  }
  // The values written through MM_INDEX/MM_DATA to `reg`, in order.
  std::vector<uint64_t> indexed_writes(uint32_t reg) const {
    std::vector<uint64_t> out;
    uint64_t index = ~0ull;
    for (const RegisterModel::Write& w : mmio.writes()) {
      if (w.offset == 0x0000) index = w.value;
      else if (w.offset == 0x0004 && index == reg) out.push_back(w.value);
    }
    return out;
  }
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
};

CursorCrtcView view(uint32_t width, uint32_t height, int32_t pan_x = 0, int32_t pan_y = 0, uint32_t crtcs = 1) {
  CursorCrtcView v;
  v.mode_width = width, v.mode_height = height, v.pan_x = pan_x, v.pan_y = pan_y, v.enabled_crtcs = crtcs;
  return v;
}

void dce4() {
  Board b(Family::Cedar);
  AmdRadeonCursor cursor(b.access, 2);   // CRTC 2: offset 0x9800
  const uint32_t off = 0x9800;
  CHECK(cursor.set_image(0x12'3456'7000ull, 64, 64) == CursorStatus::Ok);
  CHECK(b.mmio.writes().empty());        // nothing shown yet
  CHECK(cursor.move(-10, 5, view(1024, 768)) == CursorStatus::Ok);
  CHECK(b.mmio.peek(0x69a8 + off) == (0u << 16 | 5) && b.mmio.peek(0x69ac + off) == (10u << 16 | 0) &&
        b.mmio.peek(0x69a0 + off) == (63u << 16 | 63));
  CHECK(b.indexed_writes(0x6998 + off).empty());   // not shown: no control write
  b.mmio.clear_log();
  CHECK(cursor.show() == CursorStatus::Ok && cursor.placement().hardware_shown);
  // Lock, position, hot spot, size, the address high then low, the control word, unlock.
  CHECK(b.mmio.wrote_in_order({{0x69b8 + off, 0x10000}, {0x69a8 + off, 5}, {0x69ac + off, 10u << 16}, {0x69a0 + off, 0x003f003f},
                               {0x69a4 + off, 0x12}, {0x699c + off, 0x34567000}, {0x0000, 0x6998 + off},
                               {0x0004, 0x1 | 0x200 | 0x4000000}, {0x69b8 + off, 0}}));
  // Out of view to the right: hidden (mode bits kept, enable cleared); back in view: shown again with the address.
  b.mmio.clear_log();
  CHECK(cursor.move(1024, 100, view(1024, 768)) == CursorStatus::Ok && !cursor.placement().hardware_shown);
  CHECK(b.indexed_writes(0x6998 + off) == (std::vector<uint64_t>{0x4000200}) && b.mmio.writes_to(0x69a8 + off).empty());
  CHECK(cursor.visible());
  CHECK(cursor.move(1023, 100, view(1024, 768)) == CursorStatus::Ok && cursor.placement().hardware_shown);
  CHECK(b.mmio.peek(0x69a8 + off) == (1023u << 16 | 100) && b.mmio.writes_to(0x699c + off).size() == 1);
  // Out of view at the top-left edges: x <= pan - width.
  CHECK(cursor.move(-64, 0, view(1024, 768)) == CursorStatus::Ok && !cursor.placement().hardware_shown);
  CHECK(cursor.move(-63, -63, view(1024, 768)) == CursorStatus::Ok && cursor.placement().hardware_shown);
  CHECK(b.mmio.peek(0x69ac + off) == (63u << 16 | 63) && b.mmio.peek(0x69a8 + off) == 0);
  // Panning: the pan is added (no quirk on DCE4, even with two CRTCs on).
  CHECK(cursor.move(20, 30, view(1024, 768, 100, 200, 2)) == CursorStatus::Ok);
  CHECK(b.mmio.peek(0x69a8 + off) == (120u << 16 | 230) && b.mmio.peek(0x69a0 + off) == 0x003f003f);
  // A new image while shown: the address re-written under the lock.
  b.mmio.clear_log();
  CHECK(cursor.set_image(0x8000, 32, 16) == CursorStatus::Ok);
  CHECK(b.mmio.peek(0x699c + off) == 0x8000 && b.mmio.peek(0x69a4 + off) == 0 && b.mmio.peek(0x69a0 + off) == (31u << 16 | 15));
  CHECK(b.mmio.peek(0x69b8 + off) == 0);
  // Hide: the control word without enable; the lock bracket.
  b.mmio.clear_log();
  cursor.hide();
  CHECK(b.mmio.wrote_in_order({{0x69b8 + off, 0x10000}, {0x0000, 0x6998 + off}, {0x0004, 0x4000200}, {0x69b8 + off, 0}}));
  CHECK(!cursor.visible() && !cursor.placement().hardware_shown);
  b.mmio.clear_log();
  cursor.hide();   // already hidden: nothing
  CHECK(cursor.move(5, 5, view(1024, 768)) == CursorStatus::Ok && b.indexed_writes(0x6998 + off).empty());
}

void avivo() {
  // RV515 CRTC 1: the D2 block at +0x800, no high address register, mode 2 without urgency.
  Board b(Family::RV515);
  AmdRadeonCursor cursor(b.access, 1);
  CHECK(cursor.set_image(0x1000'0000, 64, 64) == CursorStatus::Ok && cursor.show() == CursorStatus::Ok);
  CHECK(b.mmio.peek(0x6c08) == 0x1000'0000 && b.mmio.writes_to(0x640c).empty() && b.mmio.writes_to(0x6c0c).empty());
  CHECK(b.indexed_writes(0x6c00) == (std::vector<uint64_t>{0x201}));
  CHECK(b.mmio.writes_to(0x6c24) == (std::vector<uint64_t>{0x10000, 0}));
  // The AVIVO quirk with two CRTCs on: the end past the frame (1280, a multiple of 128): 64 - 24 - 1.
  CHECK(cursor.move(1240, 0, view(1280, 1024, 0, 0, 2)) == CursorStatus::Ok && b.mmio.peek(0x6c10) == (38u << 16 | 63));
  // The end on a 128-pixel boundary inside the frame: one narrower.
  CHECK(cursor.move(64, 0, view(1280, 1024, 0, 0, 2)) == CursorStatus::Ok && b.mmio.peek(0x6c10) == (62u << 16 | 63));
  // The frame end not a multiple of 128: only cut.
  CHECK(cursor.move(980, 0, view(1000, 1024, 0, 0, 2)) == CursorStatus::Ok && b.mmio.peek(0x6c10) == (19u << 16 | 63));
  // With the pan: the frame end is pan + width (1100, not a multiple of 128); at 1099 one pixel is left.
  CHECK(cursor.move(999, 0, view(1000, 1024, 100, 0, 2)) == CursorStatus::Ok && b.mmio.peek(0x6c10) == (0u << 16 | 63));
  CHECK(cursor.placement().hardware_shown);
  // One CRTC on: no quirk.
  CHECK(cursor.move(64, 0, view(1280, 1024)) == CursorStatus::Ok && b.mmio.peek(0x6c10) == (63u << 16 | 63));
  // Clipped on the left: the end (56) is inside the frame and not on a boundary, so the full width; the hot spot takes the 8 pixels.
  CHECK(cursor.move(-8, 0, view(1280, 1024, 0, 0, 2)) == CursorStatus::Ok && b.mmio.peek(0x6c18) == (8u << 16) &&
        b.mmio.peek(0x6c10) == (63u << 16 | 63));

  // RV770: the high address register first (D1 at 0x6c0c), then the low one.
  Board r(Family::RV770);
  AmdRadeonCursor c770(r.access, 0);
  CHECK(c770.set_image(0x3'0000'1000ull, 64, 64) == CursorStatus::Ok && c770.show() == CursorStatus::Ok);
  CHECK(r.mmio.wrote_in_order({{0x6c0c, 3}, {0x6408, 0x1000}, {0x0000, 0x6400}, {0x0004, 0x201}}));
  AmdRadeonCursor c770b(r.access, 1);
  CHECK(c770b.set_image(0x2000, 64, 64) == CursorStatus::Ok && c770b.show() == CursorStatus::Ok);
  CHECK(r.mmio.writes_to(0x640c) == (std::vector<uint64_t>{0}) && r.mmio.peek(0x6c08) == 0x2000);
  // The quirk is gone on DCE6.
  Board t(Family::Tahiti);
  AmdRadeonCursor tahiti(t.access, 0);
  CHECK(tahiti.set_image(0x1000, 64, 64) == CursorStatus::Ok && tahiti.show() == CursorStatus::Ok);
  CHECK(tahiti.move(64, 0, view(1280, 1024, 0, 0, 2)) == CursorStatus::Ok && t.mmio.peek(0x69a0) == (63u << 16 | 63));
}

void legacy() {
  Board b(Family::R300, flag::kAgp, 0x4144);
  b.mmio.poke(0x0050, 0x02000000 | 0x500000);   // CRTC on, a stale cursor mode
  AmdRadeonCursor cursor(b.access, 0);
  CHECK(cursor.set_image(0x0010'4000, 64, 64) == CursorStatus::Ok);
  CursorCrtcView v = view(1024, 768);
  v.display_base = 0x0010'0000;
  CHECK(cursor.move(-3, -2, v) == CursorStatus::Ok);
  // Lock (CUR_OFFSET bit 31), offsets and position with the lock bit, CUR_OFFSET = image - base + y_origin * 256, unlock.
  CHECK(b.mmio.wrote_in_order({{0x0260, 0x80000000u}, {0x0268, 0x80000000u | 3u << 16 | 2}, {0x0264, 0x80000000u},
                               {0x0260, 0x80000000u | 0x4000 | 2 * 256}, {0x0260, 0x4000 | 2 * 256}}));
  CHECK(cursor.show() == CursorStatus::Ok);
  CHECK(b.mmio.peek(0x0050) == (0x02000000u | 0x10000 | 0x200000) && b.indexed_writes(0x0050).size() == 1);
  // Double scan doubles the programmed y; the pan is not added on legacy chips.
  v.double_scan = true;
  v.pan_x = 500;
  CHECK(cursor.move(10, 20, v) == CursorStatus::Ok && b.mmio.peek(0x0264) == (0x80000000u | 10u << 16 | 40));
  CHECK(b.mmio.peek(0x0260) == 0x4000);
  cursor.hide();
  CHECK(b.mmio.peek(0x0050) == (0x02000000u | 0x200000));
  // CRTC 2: CRTC2_GEN_CNTL and the 0x36x block.
  AmdRadeonCursor second(b.access, 1);
  v = view(800, 600);
  v.display_base = 0x0020'0000;
  CHECK(second.set_image(0x0020'0000, 64, 64) == CursorStatus::Ok && second.move(0, 0, v) == CursorStatus::Ok);
  CHECK(second.show() == CursorStatus::Ok && (b.mmio.peek(0x03f8) & 0x710000) == 0x210000);
  CHECK(b.mmio.peek(0x0364) == 0x80000000u && b.mmio.peek(0x0360) == 0);
  // An image below the display base cannot be addressed.
  CHECK(second.set_image(0x0010'0000, 64, 64) == CursorStatus::BadAddress && b.mmio.peek(0x0360) == 0);
  v.display_base = 0x0030'0000;
  CHECK(second.move(0, 0, v) == CursorStatus::BadAddress);
  // Single-CRTC boards have no CRTC 2.
  Board rn(Family::RV100, flag::kPci | flag::kSingleCrtc, 0x515e);
  AmdRadeonCursor rn_second(rn.access, 1);
  CHECK(rn_second.set_image(0x1000, 64, 64) == CursorStatus::BadCrtc && rn.mmio.writes().empty());
}

void refusals() {
  Board b(Family::RV515);
  AmdRadeonCursor cursor(b.access, 0);
  CHECK(cursor.set_image(0x1000, 0, 64) == CursorStatus::BadSize);
  CHECK(cursor.set_image(0x1000, 65, 64) == CursorStatus::BadSize);
  CHECK(cursor.set_image(0x1001, 64, 64) == CursorStatus::BadAddress);
  CHECK(cursor.set_image(0x1'0000'0000ull, 64, 64) == CursorStatus::BadAddress);   // no high register before RV770
  CHECK(cursor.show() == CursorStatus::BadAddress);                                 // no image
  AmdRadeonCursor third(b.access, 2);
  CHECK(third.set_image(0x1000, 64, 64) == CursorStatus::BadCrtc && third.move(0, 0, view(640, 480)) == CursorStatus::BadCrtc);
  CHECK(b.mmio.writes().empty());
  Board bonaire(Family::Bonaire);
  AmdRadeonCursor big(bonaire.access, 5);
  CHECK(AmdRadeonCursor::max_size(bonaire.access.chip()) == 128);
  CHECK(big.set_image(0x1000, 128, 128) == CursorStatus::Ok && big.set_image(0x1000, 129, 1) == CursorStatus::BadSize);
  CHECK(big.show() == CursorStatus::Ok && bonaire.mmio.peek(0x69a0 + 0xbc00) == (127u << 16 | 127));
  CHECK(big.move(-200, 0, view(1920, 1080)) == CursorStatus::Ok && !big.placement().hardware_shown);
  CHECK(big.move(-127, 0, view(1920, 1080)) == CursorStatus::Ok && bonaire.mmio.peek(0x69ac + 0xbc00) == (127u << 16));
  Board hainan(Family::Hainan);
  AmdRadeonCursor none(hainan.access, 0);
  CHECK(none.set_image(0x1000, 64, 64) == CursorStatus::BadCrtc);
}

void threads() {
  // Four threads move, show and hide one cursor: every write sequence stays inside one lock bracket.
  Board b(Family::Juniper);
  AmdRadeonCursor cursor(b.access, 1);
  CHECK(cursor.set_image(0x4000, 64, 64) == CursorStatus::Ok);
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&cursor, t]() {
      for (int i = 0; i < 200; ++i) {
        if ((i + t) % 7 == 0) cursor.hide();
        else if ((i + t) % 5 == 0) (void)cursor.show();
        else (void)cursor.move((i * 37 + t * 101) % 1400 - 100, (i * 13) % 900 - 50, view(1280, 800));
      }
    });
  }
  for (std::thread& worker : workers) worker.join();
  bool locked = false, nested = false;
  for (const RegisterModel::Write& w : b.mmio.writes()) {
    if (w.offset == 0x69b8 + 0x0c00) {
      nested |= (w.value != 0) == locked;
      locked = w.value != 0;
    } else if (w.offset != 0x0000 && w.offset != 0x0004) {
      nested |= !locked;   // every other cursor write inside the bracket
    }
  }
  CHECK(!nested && !locked);
  const bool enabled = (b.mmio.peek(0x6998 + 0x0c00) & 1) != 0;
  CHECK(enabled == cursor.placement().hardware_shown);
}

}  // namespace

int main() {
  dce4();
  avivo();
  legacy();
  refusals();
  threads();
  if (g_failed != 0) {
    printf("AmdRadeonCursorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonCursorTest: all passed\n");
  return 0;
}
