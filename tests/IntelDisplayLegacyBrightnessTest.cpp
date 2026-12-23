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

// The brightness mapping of IntelDisplayLegacyBrightness (DisplayLegacy.md 12.17, 12.17.1): the PWM range with the VBT minimum, the
// percentage to level and back, the CTA luminance codes (values worked out with 50 * 2^(CV/32)), and the HDR static metadata parse of
// an EDID with every truncation and every single-bit flip of the extension (no read outside the EDID, under ASan).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBrightness.hpp"

using namespace hardware::intel_display_legacy;

static int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

namespace {

// A 256-byte EDID: a base block and a CTA extension whose data block collection holds `blocks`.
std::vector<uint8_t> edid_with(const std::vector<uint8_t>& blocks) {
  std::vector<uint8_t> e(256, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[126] = 1;
  e[128] = 0x02;
  e[129] = 3;
  e[130] = static_cast<uint8_t>(4 + blocks.size());
  for (size_t i = 0; i < blocks.size(); ++i) e[132 + i] = blocks[i];
  return e;
}

// HDR static metadata: extended tag 6, EOTF SDR, descriptor 1, then the codes given.
std::vector<uint8_t> hdr_block(std::vector<uint8_t> codes) {
  std::vector<uint8_t> b = {static_cast<uint8_t>(7u << 5 | (3 + codes.size())), 6, 0x01, 0x01};
  b.insert(b.end(), codes.begin(), codes.end());
  return b;
}

}  // namespace

static void test_ranges() {
  // VBT minimum 0: the whole PWM range; 25 of 255 of a 1000-level PWM is 98 (rounded).
  BrightnessRange r = pwm_brightness_range(1000, 0);
  CHECK(r.min == 0 && r.max == 1000 && r.steps() == 1001 && r.adjustable());
  r = pwm_brightness_range(1000, 25);
  CHECK(r.min == 98 && r.max == 1000);
  // A minimum at the maximum leaves nothing to adjust: the full range instead.
  r = pwm_brightness_range(10, 255);
  CHECK(r.min == 0 && r.max == 10);
  CHECK(!pwm_brightness_range(0, 0).adjustable() && pwm_brightness_range(0, 0).steps() == 0);

  r = pwm_brightness_range(1000, 25);
  CHECK(brightness_level(r, 0) == 98 && brightness_level(r, 100) == 1000);
  CHECK(brightness_level(r, 50) == 98 + 451);   // 902 * 50 / 100 = 451
  CHECK(brightness_level(r, 200) == 1000);      // clamped to 100 %
  CHECK(brightness_percent(r, 98) == 0 && brightness_percent(r, 1000) == 100 && brightness_percent(r, 549) == 50);
  CHECK(brightness_percent(r, 0) == 0 && brightness_percent(r, 5000) == 100);   // clamped to the range
  // Every percentage survives the round trip on a range wider than 100 levels.
  bool round_trip = true;
  for (uint32_t p = 0; p <= 100; ++p) round_trip &= brightness_percent(r, brightness_level(r, static_cast<uint8_t>(p))) == p;
  CHECK(round_trip);
  // A narrow range (8 levels): nearest level, and monotonic.
  const BrightnessRange narrow{1, 8};
  CHECK(brightness_level(narrow, 0) == 1 && brightness_level(narrow, 50) == 5 && brightness_level(narrow, 100) == 8);
  uint32_t last = 0;
  bool monotonic = true;
  for (uint32_t p = 0; p <= 100; ++p) {
    const uint32_t l = brightness_level(narrow, static_cast<uint8_t>(p));
    monotonic &= l >= last;
    last = l;
  }
  CHECK(monotonic);
  // No range: the maximum, 100 %.
  CHECK(brightness_level(BrightnessRange{}, 30) == 0 && brightness_percent(BrightnessRange{5, 5}, 5) == 100);
}

static void test_luminance_codes() {
  // 50 * 2^(CV/32): 50, 51.09, 97.86, 100, 436.2, 12525.7 (rounded down).
  CHECK(cta_max_luminance_nits(0) == 50);
  CHECK(cta_max_luminance_nits(1) == 51);
  CHECK(cta_max_luminance_nits(31) == 97);
  CHECK(cta_max_luminance_nits(32) == 100);
  CHECK(cta_max_luminance_nits(100) == 436);
  CHECK(cta_max_luminance_nits(255) == 12525);
  bool rising = true;
  for (uint32_t c = 1; c < 256; ++c) rising &= cta_max_luminance_nits(static_cast<uint8_t>(c)) >= cta_max_luminance_nits(static_cast<uint8_t>(c - 1));
  CHECK(rising);
}

static void test_edid_range() {
  // Maximum 100 (code 32), frame average, minimum code 128: 100 * 128^2 / 255^2 / 100 = 0 nits.
  std::vector<uint8_t> e = edid_with(hdr_block({32, 30, 128}));
  Optional<LuminanceRange> r = edid_luminance_range(ConstByteView(e.data(), e.size()));
  CHECK(r.has_value() && r->max_nits == 100 && r->min_nits == 0);
  // Maximum 436 (code 100), minimum code 255: 436 * 255^2 / 255^2 / 100 = 4 nits.
  e = edid_with(hdr_block({100, 90, 255}));
  r = edid_luminance_range(ConstByteView(e.data(), e.size()));
  CHECK(r.has_value() && r->max_nits == 436 && r->min_nits == 4);
  // The maximum alone (no minimum byte): minimum 0.
  e = edid_with(hdr_block({255}));
  r = edid_luminance_range(ConstByteView(e.data(), e.size()));
  CHECK(r.has_value() && r->max_nits == 12525 && r->min_nits == 0);
  // After another data block (an audio block of 3 bytes).
  std::vector<uint8_t> blocks = {static_cast<uint8_t>(1u << 5 | 3), 0x09, 0x07, 0x07};
  const std::vector<uint8_t> hdr = hdr_block({64, 0, 0});
  blocks.insert(blocks.end(), hdr.begin(), hdr.end());
  e = edid_with(blocks);
  r = edid_luminance_range(ConstByteView(e.data(), e.size()));
  CHECK(r.has_value() && r->max_nits == 200);
  // No maximum code (descriptors only), a maximum code of 0, no HDR block, no extension, a non-CTA extension.
  e = edid_with(hdr_block({}));
  CHECK(!edid_luminance_range(ConstByteView(e.data(), e.size())).has_value());
  e = edid_with(hdr_block({0, 0, 0}));
  CHECK(!edid_luminance_range(ConstByteView(e.data(), e.size())).has_value());
  e = edid_with({static_cast<uint8_t>(1u << 5 | 3), 0x09, 0x07, 0x07});
  CHECK(!edid_luminance_range(ConstByteView(e.data(), e.size())).has_value());
  e = edid_with(hdr_block({32}));
  CHECK(!edid_luminance_range(ConstByteView(e.data(), 128)).has_value());
  e[128] = 0x70;
  CHECK(!edid_luminance_range(ConstByteView(e.data(), e.size())).has_value());
  // A block whose length runs past the collection: not read.
  e = edid_with(hdr_block({32, 0, 0}));
  e[130] = 4 + 5;   // the collection ends inside the HDR block
  CHECK(!edid_luminance_range(ConstByteView(e.data(), e.size())).has_value());

  // Truncation at every length and every single-bit flip of the extension: no read outside the EDID (ASan), and an answer always
  // inside the code range.
  const std::vector<uint8_t> good = edid_with(blocks);
  for (size_t n = 0; n <= good.size(); ++n) {
    const Optional<LuminanceRange> t = edid_luminance_range(ConstByteView(good.data(), n));
    CHECK(n == good.size() ? t.has_value() : !t.has_value());
  }
  uint32_t found = 0;
  for (size_t byte = 128; byte < 256; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = good;
      f[byte] = static_cast<uint8_t>(f[byte] ^ (1u << bit));
      const Optional<LuminanceRange> t = edid_luminance_range(ConstByteView(f.data(), f.size()));
      if (t.has_value()) {
        ++found;
        CHECK(t->max_nits >= 50 && t->max_nits <= 12525 && t->min_nits < t->max_nits);
      }
    }
  }
  CHECK(found > 0);
}

int main() {
  test_ranges();
  test_luminance_codes();
  test_edid_range();
  if (g_failed) {
    printf("IntelDisplayLegacyBrightnessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyBrightnessTest: all passed\n");
  return 0;
}
