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

// The kernel-to-user items of document section 17: I915_SET_SPRITE_COLORKEY with every flag rule, the overlay and plane-2 rules and
// the values that reach PLANE_KEYVAL / PLANE_KEYMAX / PLANE_KEYMSK and PLANE_CTL through the plane layer; the obsolete GET; the pipe of
// a CRTC; CRC capture with its source names, the two dropped results, the ring with overflow, close/reopen, busy, a missing plane and
// a dead device, against a register model of PIPE_CRC_CTL / PIPE_CRC_RES.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklUserApi.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t planes) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.pipe_mask = 0x7;
  for (uint8_t& p : info.planes_per_pipe) p = planes;
  return info;
}

// Plane ids: 100 + pipe * 10 + plane index; CRTC ids 50 + pipe.
struct Ids final : IUserObjectIds {
  bool plane_of(uint32_t id, uint8_t* pipe, uint8_t* plane) const override {
    if (id < 100 || id >= 140) return false;
    *pipe = uint8_t((id - 100) / 10);
    *plane = uint8_t((id - 100) % 10);
    return true;
  }
  bool pipe_of_crtc(uint32_t id, uint8_t* pipe) const override {
    if (id < 50 || id > 52) return false;
    *pipe = uint8_t(id - 50);
    return true;
  }
};

void test_colorkey() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9, 3);
  const Ids ids;
  PlaneState s;
  SpriteColorKey k;
  k.plane_id = 101;   // pipe A plane 2
  k.min_value = 0x00102030, k.max_value = 0xAA405060, k.channel_mask = 0x80FFFFFF;
  k.flags = uapi::kKeySource;
  uint8_t pipe = 9, plane = 9;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s, &pipe, &plane) == 0 && pipe == 0 && plane == 1);
  CHECK(s.key == ColorKey::Source && s.key_value == 0x00102030 && s.key_max == 0xFF405060 && s.key_mask == 0x00FFFFFF);
  // A translucent plane: the alpha goes into KEYMAX and KEYMSK enables it.
  CHECK(set_sprite_colorkey(skl, ids, k, 0x80, &s) == 0 && s.key_max == 0x80405060 && s.key_mask == 0x80FFFFFF);
  // Destination on plane 2; "none" alone, or with another flag, is ignored.
  k.flags = uapi::kKeyDestination | uapi::kKeyNone;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == 0 && s.key == ColorKey::Destination);
  k.flags = uapi::kKeyNone;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == 0 && s.key == ColorKey::None);
  k.flags = 0;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == 0 && s.key == ColorKey::None);
  // Refusals, each leaving the state as it was.
  const PlaneState before = s;
  k.flags = uapi::kKeyDestination | uapi::kKeySource;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEinval);
  k.flags = 8;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEinval);
  k.flags = uapi::kKeyDestination;
  k.plane_id = 102;   // plane 3: destination keying only on plane 2 from version 9
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEinval);
  k.flags = uapi::kKeySource;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == 0);   // a source key there is fine
  s = before;
  k.plane_id = 100;   // the primary
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEnoent);
  k.plane_id = 103;   // plane 4 on a three-plane pipe
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEnoent);
  k.plane_id = 131;   // pipe D does not exist
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEnoent);
  k.plane_id = 7;     // no such object
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &s) == uapi::kEnoent);
  CHECK(s.key == before.key && s.key_value == before.key_value && s.key_max == before.key_max);
  k.plane_id = 101;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, nullptr) == uapi::kEinval);

  // Through the plane layer: the key registers and the PLANE_CTL key bits (source [21], destination [22:21] = 2).
  PlaneState p;
  p.format = PixelFormat::Xrgb8888;
  p.fb_width = 256, p.fb_height = 64, p.pitch = 1024, p.src_w = 256, p.src_h = 64, p.surface = 0x100000;
  k.flags = uapi::kKeySource;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &p) == 0);
  PlaneRegisters r;
  CHECK(plane_regs(skl, PchType::Spt, 0, 1, p, 0xFF, false, &r) == PlaneStatus::Ok);
  CHECK(r.keyval == 0x00102030 && r.keymax == 0xFF405060 && r.keymsk == 0x00FFFFFF && (r.ctl & (3u << 21)) == (1u << 21));
  k.flags = uapi::kKeyDestination;
  CHECK(set_sprite_colorkey(skl, ids, k, 0xFF, &p) == 0);
  CHECK(plane_regs(skl, PchType::Spt, 0, 1, p, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl & (3u << 21)) == (2u << 21));

  // The obsolete GET succeeds and touches nothing; the pipe of a CRTC.
  SpriteColorKey g = k;
  CHECK(get_sprite_colorkey(&g) == 0 && g.flags == k.flags && g.max_value == k.max_value && get_sprite_colorkey(nullptr) == 0);
  PipeFromCrtcId q;
  q.crtc_id = 52;
  CHECK(get_pipe_from_crtc_id(ids, &q) == 0 && q.pipe == 2);
  q.crtc_id = 53;
  q.pipe = 7;
  CHECK(get_pipe_from_crtc_id(ids, &q) == uapi::kEnoent && q.pipe == 7);
  CHECK(get_pipe_from_crtc_id(ids, nullptr) == uapi::kEinval);
  CHECK(uapi::kDrmCommandBase + uapi::kSetSpriteColorkey == 0x6B && uapi::kDrmCommandBase + uapi::kGetPipeFromCrtcId == 0x65);
}

void test_crc_sources() {
  CrcSource s = CrcSource::Plane1;
  CHECK(parse_crc_source("pipe", &s) && s == CrcSource::PipeOutput);
  CHECK(parse_crc_source("auto", &s) && s == CrcSource::PipeOutput);
  CHECK(parse_crc_source("plane1", &s) && s == CrcSource::Plane1);
  CHECK(parse_crc_source("plane7", &s) && s == CrcSource::Plane7);
  CHECK(parse_crc_source("plane4", &s) && s == CrcSource::Plane4);
  CHECK(!parse_crc_source("plane0", &s) && !parse_crc_source("plane8", &s) && !parse_crc_source("plane", &s));
  CHECK(!parse_crc_source("plane10", &s) && !parse_crc_source("", &s) && !parse_crc_source("none", &s) && !parse_crc_source("Pipe", &s));
}

void test_crc_capture() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12, 5);
  RegisterModel r("display", 0x200000);
  IntelDisplaySklCrc crc(r, tgl);
  IntelDisplaySklCrcCapture cap(crc, tgl);
  constexpr uint32_t kCtlB = 0x61050, kResB = 0x61064;
  // Unknown source, pipe D, plane 6 of five.
  CHECK(cap.open(1, "planeX") == uapi::kEinval && cap.open(3, "pipe") == uapi::kEinval && cap.open(1, "plane6") == uapi::kEnoent);
  CHECK(!cap.capturing(1));
  CHECK(cap.open(1, "plane2") == 0 && cap.capturing(1) && r.peek(kCtlB) == (1u << 31 | 2u << 28));
  CHECK(cap.open(1, "pipe") == uapi::kEbusy);
  // The first two results are dropped; then (frame, CRC) pairs in order.
  for (uint32_t f = 0; f < 6; ++f) {
    r.poke(kResB, 0xC0DE0000u + f);
    cap.on_crc_done(1, 100 + f);
  }
  CrcEntry e[8];
  CHECK(cap.read(1, ArrayView<CrcEntry>(e, 3)) == 3 && e[0].frame == 102 && e[0].crc == 0xC0DE0002u && e[2].frame == 104);
  CHECK(cap.read(1, ArrayView<CrcEntry>(e, 8)) == 1 && e[0].frame == 105 && cap.read(1, ArrayView<CrcEntry>(e, 8)) == 0);
  CHECK(cap.read(0, ArrayView<CrcEntry>(e, 8)) == 0 && cap.read(7, ArrayView<CrcEntry>(e, 8)) == 0);
  // A reader that falls behind loses the oldest.
  for (uint32_t f = 0; f < IntelDisplaySklCrcCapture::kEntries + 5; ++f) {
    r.poke(kResB, f);
    cap.on_crc_done(1, 1000 + f);
  }
  CHECK(cap.dropped(1) == 5);
  CHECK(cap.read(1, ArrayView<CrcEntry>(e, 1)) == 1 && e[0].frame == 1005 && e[0].crc == 5);
  // Close: the hardware stops, results after it are not kept, what was captured can still be read.
  cap.close(1);
  CHECK(!cap.capturing(1) && r.peek(kCtlB) == 0);
  cap.on_crc_done(1, 5000);
  uint32_t left = 0;
  CrcEntry last;
  while (cap.read(1, ArrayView<CrcEntry>(&last, 1)) == 1) ++left;
  CHECK(left == IntelDisplaySklCrcCapture::kEntries - 1 && last.frame != 5000);
  cap.close(1);   // twice: nothing
  // Reopen ("auto" = pipe output, code 4): the ring and the drop count start afresh, two results are skipped again.
  CHECK(cap.open(1, "auto") == 0 && r.peek(kCtlB) == (1u << 31 | 4u << 28) && cap.dropped(1) == 0);
  cap.on_crc_done(1, 1);
  cap.on_crc_done(1, 2);
  CHECK(cap.read(1, ArrayView<CrcEntry>(e, 8)) == 0);
  cap.on_crc_done(1, 3);
  CHECK(cap.read(1, ArrayView<CrcEntry>(e, 8)) == 1 && e[0].frame == 3);
  cap.close(1);
  // A dead device.
  r.set_dead(true);
  CHECK(cap.open(0, "pipe") == uapi::kEio && !cap.capturing(0));
}

}  // namespace

int main() {
  test_colorkey();
  test_crc_sources();
  test_crc_capture();
  if (g_failed) {
    printf("IntelDisplaySklUserApiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklUserApiTest: passed\n");
  return 0;
}
