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
// The hardware cursor (Svga.md 12.5) against the device model: each image path (cursor MOB with its header and the MOB cache, DEFINE_ALPHA_CURSOR with
// its three limits, DEFINE_CURSOR with the AND/XOR masks worked out by hand) and each position path (CURSOR4 + SUBMIT, FIFO bypass 3 with
// CURSOR_COUNT, the legacy registers), premultiplied alpha, every refusal, memory running out, and stop() hiding the cursor and giving the MOBs back.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCursor.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_helpers() {
  CHECK(premultiply_argb(0xFF123456) == 0xFF123456);
  CHECK(premultiply_argb(0x00FFFFFF) == 0x00000000);
  // alpha 0x80 = 128: 0xFF * 128 / 255 = 128 (0x80), 0x40 * 128 / 255 = 32.1 -> 32 (0x20).
  CHECK(premultiply_argb(0x80FF4000) == 0x80802000);
  CHECK(cursor_mask_bytes(3, 2, 1) == 8);      // one 32-bit word per line
  CHECK(cursor_mask_bytes(33, 2, 1) == 16);    // two
  CHECK(cursor_mask_bytes(3, 2, 32) == 24);
  CHECK(cursor_mask_bytes(64, 64, 32) == 16384);
}

struct MobRig : CbRig {
  explicit MobRig(const DeviceConfig& c) : CbRig(c), mobs(arena, cbs, fences), cursor(arena, registers, nullptr, cbs, fences, &mobs, true) {}
  ~MobRig() { mobs.release_all(); }
  bool up() { return bring_up() && mobs.start(info) == MobLifeStatus::Ok && mobs.setup_otables() == MobLifeStatus::Ok; }
  VmwSvgaMobs mobs;
  VmwSvgaCursor cursor;
};

std::vector<uint32_t> image(uint32_t w, uint32_t h, uint32_t base) {
  std::vector<uint32_t> px(uint64_t{w} * h);
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = base + i;
  return px;
}

void test_cursor_mob() {
  DeviceConfig c = svga3_gb_config();
  c.capabilities2 |= reg::kCap2CursorMob | reg::kCap2ExtraRegs;
  c.cursor_max_dimension = 64;
  MobRig rig(c);
  CHECK(rig.up());
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(), 1, 1, 0, 0) == CursorStatus::NotStarted);
  CHECK(rig.cursor.start(rig.info) == CursorStatus::Ok);
  CHECK(rig.cursor.image_path() == CursorImagePath::CursorMob && rig.cursor.position_path() == CursorPositionPath::Cursor4);
  CHECK(rig.cursor.max_dimension() == 64);
  const uint32_t base_mobs = rig.mobs.live();

  std::vector<uint32_t> a = image(16, 8, 0xFF000000u);
  a[1] = 0x80FF4000;
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(a.data(), a.size()), 16, 8, 3, 4) == CursorStatus::Ok);
  CHECK(rig.device.cursor.kind == 3 && rig.device.cursor.width == 16 && rig.device.cursor.height == 8);
  CHECK(rig.device.cursor.hot_x == 3 && rig.device.cursor.hot_y == 4 && rig.device.cursor.pixels.size() == 128);
  CHECK(rig.device.cursor.pixels[0] == 0xFF000000u && rig.device.cursor.pixels[1] == 0x80802000);
  const uint32_t first = rig.cursor.current_mob();
  CHECK(rig.device.reg_value(reg::kRegCursorMobid) == first && rig.mobs.live() == base_mobs + 1);
  // A second image: a new MOB, the first one cached; a third (smaller) re-uses the cached one.
  std::vector<uint32_t> b = image(32, 32, 0xFF100000u);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(b.data(), b.size()), 32, 32, 31, 31) == CursorStatus::Ok);
  CHECK(rig.cursor.current_mob() != first && rig.cursor.cached_mobs() == 1 && rig.mobs.live() == base_mobs + 2);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(a.data(), a.size()), 16, 8, 0, 0) == CursorStatus::Ok);
  CHECK(rig.cursor.current_mob() == first && rig.cursor.cached_mobs() == 1 && rig.mobs.live() == base_mobs + 2);
  CHECK(rig.device.cursor.defines == 3 && rig.device.cursor.hot_x == 0);

  // Position: CURSOR4 latched by SUBMIT, global coordinates.
  CHECK(rig.cursor.move(100, -5, true) == CursorStatus::Ok);
  CHECK(rig.device.cursor4.submits == 1 && rig.device.cursor4.x == 100 && rig.device.cursor4.y == uint32_t(-5) && rig.device.cursor4.on == 1 &&
        rig.device.cursor4.screen == def::kInvalidId);
  CHECK(rig.cursor.move(1, 2, false) == CursorStatus::Ok && rig.device.cursor4.on == 0 && rig.device.cursor4.submits == 2);

  // Refusals: size above CURSOR_MAX_DIMENSION, a hotspot outside, a short image, a zero size.
  std::vector<uint32_t> big = image(65, 1, 0);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(big.data(), big.size()), 65, 1, 0, 0) == CursorStatus::TooLarge);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(a.data(), a.size()), 16, 8, 16, 0) == CursorStatus::BadImage);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(a.data(), a.size()), 16, 8, 0, 8) == CursorStatus::BadImage);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(a.data(), 10), 16, 8, 0, 0) == CursorStatus::BadImage);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(a.data(), a.size()), 0, 8, 0, 0) == CursorStatus::BadImage);
  // Memory for a new MOB runs out (the cache holds only a small one): nothing changes.
  std::vector<uint32_t> c64 = image(64, 64, 0);
  rig.arena.fail_after(0, true);
  CHECK(rig.cursor.define(ArrayView<const uint32_t>(c64.data(), c64.size()), 64, 64, 0, 0) == CursorStatus::NoMemory);
  rig.arena.clear_failures();
  CHECK(rig.cursor.current_mob() == first && rig.device.cursor.defines == 3);

  // stop(): hidden, every cursor MOB destroyed and freed after its fence.
  rig.cursor.stop();
  CHECK(rig.device.cursor4.on == 0 && rig.device.cursor4.submits == 3);
  (void)rig.mobs.reclaim();
  CHECK(rig.mobs.live() == base_mobs && rig.cursor.current_mob() == def::kInvalidId && rig.cursor.cached_mobs() == 0);
  CHECK(rig.cursor.move(0, 0, true) == CursorStatus::NotStarted);
  CHECK(rig.device.object_errors.empty());

  // CURSOR_MAX_BYTE_SIZE, when the device reports it, bounds the MOB: 32 + 16 * 16 * 4 = 1056 bytes.
  DeviceConfig small = c;
  small.cursor_max_bytes = 1056;
  MobRig rig2(small);
  CHECK(rig2.up() && rig2.cursor.start(rig2.info) == CursorStatus::Ok);
  std::vector<uint32_t> s16 = image(16, 16, 0xFF000000u), s17 = image(17, 16, 0xFF000000u);
  CHECK(rig2.cursor.define(ArrayView<const uint32_t>(s16.data(), s16.size()), 16, 16, 0, 0) == CursorStatus::Ok);
  CHECK(rig2.cursor.define(ArrayView<const uint32_t>(s17.data(), s17.size()), 17, 16, 0, 0) == CursorStatus::TooLarge);
  rig2.cursor.forget();
}

void test_alpha_command() {
  // SVGA II with the FIFO: DEFINE_ALPHA_CURSOR, position through FIFO bypass 3.
  DeviceConfig c;
  c.capabilities |= reg::kCapAlphaCursor;
  FifoRig rig(c);
  CHECK(rig.bring_up());
  VmwSvgaCursor cursor(rig.arena, rig.registers, &rig.fifo, rig.sink, rig.fences, nullptr, false);
  CHECK(cursor.start(rig.info) == CursorStatus::Ok);
  CHECK(cursor.image_path() == CursorImagePath::AlphaCommand && cursor.position_path() == CursorPositionPath::FifoBypass3);
  std::vector<uint32_t> px = image(4, 2, 0xFF000000u);
  px[3] = 0x40FFFFFF;
  CHECK(cursor.define(ArrayView<const uint32_t>(px.data(), px.size()), 4, 2, 1, 1) == CursorStatus::Ok);
  CHECK(rig.device.cursor.kind == 1 && rig.device.cursor.width == 4 && rig.device.cursor.hot_x == 1 && rig.device.cursor.pixels.size() == 8);
  CHECK(rig.device.cursor.pixels[0] == 0xFF000000u && rig.device.cursor.pixels[3] == 0x40404040);
  const auto defs = executed_with(rig.device, cmd::kDefineAlphaCursor);
  CHECK(defs.size() == 1 && defs[0].size() == 6 + 8 && defs[0][1] == 0);
  const uint32_t count = rig.device.fifo_word(reg::kFifoCursorCount);
  CHECK(cursor.move(300, 200, true) == CursorStatus::Ok);
  CHECK(rig.device.fifo_word(reg::kFifoCursorOn) == 1 && rig.device.fifo_word(reg::kFifoCursorX) == 300 &&
        rig.device.fifo_word(reg::kFifoCursorY) == 200 && rig.device.fifo_word(reg::kFifoCursorCount) == count + 1);
  // 40 KiB of pixels: 101 x 101 (40804 bytes) fits, 102 x 101 does not; 1024 per side.
  std::vector<uint32_t> p101 = image(102, 101, 0);
  CHECK(cursor.define(ArrayView<const uint32_t>(p101.data(), 101 * 101), 101, 101, 0, 0) == CursorStatus::Ok);
  CHECK(cursor.define(ArrayView<const uint32_t>(p101.data(), p101.size()), 102, 101, 0, 0) == CursorStatus::TooLarge);
  std::vector<uint32_t> wide = image(1025, 1, 0);
  CHECK(cursor.define(ArrayView<const uint32_t>(wide.data(), wide.size()), 1025, 1, 0, 0) == CursorStatus::TooLarge);
  // The command buffer limit: with commands in buffers 32 KiB - 24 bytes of pixels: 90 x 90 fits, 91 x 90 does not.
  VmwSvgaCursor in_cb(rig.arena, rig.registers, &rig.fifo, rig.sink, rig.fences, nullptr, true);
  CHECK(in_cb.start(rig.info) == CursorStatus::Ok);
  std::vector<uint32_t> p91 = image(91, 90, 0);
  CHECK(in_cb.define(ArrayView<const uint32_t>(p91.data(), 90 * 90), 90, 90, 0, 0) == CursorStatus::Ok);
  CHECK(in_cb.define(ArrayView<const uint32_t>(p91.data(), p91.size()), 91, 90, 0, 0) == CursorStatus::TooLarge);
  // The heap runs out for the command.
  rig.arena.fail_after(0, false);
  CHECK(cursor.define(ArrayView<const uint32_t>(px.data(), px.size()), 4, 2, 1, 1) == CursorStatus::NoMemory);
  rig.arena.clear_failures();
  cursor.stop();
  CHECK(rig.device.fifo_word(reg::kFifoCursorOn) == 0);
  CHECK(rig.device.object_errors.empty() && !rig.device.command_error);
}

void test_mask_command() {
  // Only SVGA_CAP_CURSOR, no FIFO bypass 3: DEFINE_CURSOR and the legacy registers.
  DeviceConfig c;
  c.capabilities |= reg::kCapCursor;
  c.fifo_capabilities &= ~reg::kFifoCapCursorBypass3;
  FifoRig rig(c);
  CHECK(rig.bring_up());
  VmwSvgaCursor cursor(rig.arena, rig.registers, &rig.fifo, rig.sink, rig.fences, nullptr, false);
  CHECK(cursor.start(rig.info) == CursorStatus::Ok);
  CHECK(cursor.image_path() == CursorImagePath::MaskCommand && cursor.position_path() == CursorPositionPath::Registers);
  // 3 x 2: row 0 opaque red, transparent, opaque white; row 1 transparent, opaque blue, half alpha (0x80: opaque) green.
  const uint32_t px[6] = {0xFFFF0000, 0x00000000, 0xFFFFFFFF, 0x7F123456, 0xFF0000FF, 0x8000FF00};
  CHECK(cursor.define(ArrayView<const uint32_t>(px, 6), 3, 2, 2, 1) == CursorStatus::Ok);
  const auto& cur = rig.device.cursor;
  CHECK(cur.kind == 2 && cur.and_depth == 1 && cur.xor_depth == 32 && cur.hot_x == 2 && cur.hot_y == 1);
  // AND: one 32-bit word per line, most significant bit first in each byte: row 0 = 0b010 -> 0x40, row 1 = 0b100 -> 0x80.
  CHECK(cur.and_mask.size() == 8 && cur.and_mask[0] == 0x40 && cur.and_mask[1] == 0 && cur.and_mask[4] == 0x80);
  // XOR: 32 bits per pixel, the colour of opaque pixels, 0 elsewhere.
  CHECK(cur.xor_mask.size() == 24);
  uint32_t x[6];
  memcpy(x, cur.xor_mask.data(), 24);
  CHECK(x[0] == 0x00FF0000 && x[1] == 0 && x[2] == 0x00FFFFFF && x[3] == 0 && x[4] == 0x000000FF && x[5] == 0x0000FF00);
  CHECK(cursor.move(5, 6, true) == CursorStatus::Ok);
  CHECK(rig.device.reg_value(reg::kRegCursorX) == 5 && rig.device.reg_value(reg::kRegCursorY) == 6 && rig.device.reg_value(reg::kRegCursorOn) == 1);
  // At 8 bits per pixel the XOR mask is 1 bit: set for light pixels.
  rig.device.reg_ref(reg::kRegBitsPerPixel) = 8;
  CHECK(cursor.define(ArrayView<const uint32_t>(px, 6), 3, 2, 0, 0) == CursorStatus::Ok);
  CHECK(rig.device.cursor.xor_depth == 1 && rig.device.cursor.xor_mask.size() == 8 && rig.device.cursor.xor_mask[0] == 0x20 &&
        rig.device.cursor.xor_mask[4] == 0);
  rig.device.reg_ref(reg::kRegBitsPerPixel) = 32;
  // One command at most 32 KiB: 64 x 64 at 32 bits (16 KiB + 512) fits; 90 x 90 does not.
  std::vector<uint32_t> big = image(90, 90, 0xFF000000u);
  CHECK(cursor.define(ArrayView<const uint32_t>(big.data(), 64 * 64), 64, 64, 0, 0) == CursorStatus::Ok);
  CHECK(cursor.define(ArrayView<const uint32_t>(big.data(), big.size()), 90, 90, 0, 0) == CursorStatus::TooLarge);
  cursor.stop();
  CHECK(rig.device.reg_value(reg::kRegCursorOn) == 0);
  CHECK(rig.device.object_errors.empty() && !rig.device.command_error);
}

void test_no_cursor() {
  DeviceConfig c;
  FifoRig rig(c);
  CHECK(rig.bring_up());
  VmwSvgaCursor cursor(rig.arena, rig.registers, &rig.fifo, rig.sink, rig.fences, nullptr, false);
  CHECK(cursor.start(rig.info) == CursorStatus::Unsupported && cursor.image_path() == CursorImagePath::None);
  const uint32_t px = 0xFF000000u;
  CHECK(cursor.define(ArrayView<const uint32_t>(&px, 1), 1, 1, 0, 0) == CursorStatus::TooLarge);   // no path: no size fits
  CHECK(std::string(cursor_status_name(CursorStatus::MobFailed)) != "?");
}

}  // namespace

int main() {
  test_helpers();
  test_cursor_mob();
  test_alpha_command();
  test_mask_command();
  test_no_cursor();
  if (g_failed) {
    printf("VmwSvgaCursorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaCursorTest: all passed\n");
  return 0;
}
