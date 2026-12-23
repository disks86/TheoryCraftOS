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

// Vc4DisplayModes: the detailed timings of an EDID (base block and CTA extension), the fallback lists, refresh rates; truncation at every length and
// single bit flips over every byte must give a subset of sane modes or nothing, never a read outside the input (ASan) or a mode out of order.
#include <stdio.h>
#include <vector>
#include "FakeVc4DisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayModes.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"

using namespace hardware::vc4_display;

static int g_failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
      ++g_failures;                                                    \
    }                                                                  \
  } while (0)

static ConstByteView view_of(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

static void test_dtd_1080p() {
  const std::vector<uint8_t> edid = drivertest::make_edid({drivertest::k1080p60});
  DisplayMode mode;
  CHECK(decode_detailed_timing(ConstByteView(edid.data() + 54, 18), &mode));
  CHECK(mode.clock_khz == 148500);
  CHECK(mode.hdisplay == 1920 && mode.hsync_start == 2008 && mode.hsync_end == 2052 && mode.htotal == 2200);
  CHECK(mode.vdisplay == 1080 && mode.vsync_start == 1084 && mode.vsync_end == 1089 && mode.vtotal == 1125);
  CHECK(!mode.interlaced && !mode.hsync_negative && !mode.vsync_negative);
  CHECK(mode_refresh_millihz(mode) == 60000);
  // A display descriptor (clock 0) and a short view are not timings.
  CHECK(!decode_detailed_timing(ConstByteView(edid.data() + 72, 18), &mode));
  CHECK(!decode_detailed_timing(ConstByteView(edid.data() + 54, 17), &mode));
}

static void test_dtd_flags() {
  std::vector<uint8_t> edid = drivertest::make_edid({drivertest::k1080p60});
  uint8_t* d = &edid[54];
  d[17] = 0x18 | 0x80;   // interlaced, digital separate, both negative
  d[5] = 540 & 0xff;     // 1080i: 540 lines per field
  d[7] = (540 >> 8) << 4 | (22 >> 8);
  d[6] = 22;
  DisplayMode mode;
  CHECK(decode_detailed_timing(ConstByteView(d, 18), &mode));
  CHECK(mode.interlaced);
  CHECK(mode.vdisplay == 1080);
  CHECK(mode.vtotal == (540 + 22) * 2 + 1);
  CHECK(mode.hsync_negative && mode.vsync_negative);
  CHECK(mode_is_ordered(mode));
  // Interlaced: the field rate is twice the frame rate.
  CHECK(mode_refresh_millihz(mode) > 50000);
}

static void test_edid_lists() {
  const std::vector<uint8_t> two = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60});
  DisplayMode modes[8];
  CHECK(edid_detailed_modes(view_of(two), ArrayView<DisplayMode>(modes, 8)) == 2);
  CHECK(modes[0].hdisplay == 1920 && modes[1].hdisplay == 1280);
  // Capacity 1: only the preferred mode.
  CHECK(edid_detailed_modes(view_of(two), ArrayView<DisplayMode>(modes, 1)) == 1);
  // The same timing twice is listed once.
  const std::vector<uint8_t> dup = drivertest::make_edid({drivertest::k720p60, drivertest::k720p60});
  CHECK(edid_detailed_modes(view_of(dup), ArrayView<DisplayMode>(modes, 8)) == 1);
  // A bad checksum or header: nothing.
  std::vector<uint8_t> bad = two;
  bad[127] ^= 1;
  CHECK(edid_detailed_modes(view_of(bad), ArrayView<DisplayMode>(modes, 8)) == 0);
  bad = two;
  bad[0] = 1;
  CHECK(edid_detailed_modes(view_of(bad), ArrayView<DisplayMode>(modes, 8)) == 0);
  // A CTA extension's timings follow the base block's.
  std::vector<uint8_t> cta = drivertest::make_edid({drivertest::k1080p60}, true);
  uint8_t* x = &cta[128];
  x[2] = 4 + 6;
  const std::vector<uint8_t> t720 = drivertest::make_edid({drivertest::k720p60});
  for (int i = 0; i < 18; ++i) x[10 + i] = t720[54 + i];
  uint32_t sum = 0;
  for (int i = 0; i < 127; ++i) sum += x[i];
  x[127] = static_cast<uint8_t>(0x100 - (sum & 0xff));
  CHECK(edid_detailed_modes(view_of(cta), ArrayView<DisplayMode>(modes, 8)) == 2);
  CHECK(modes[1].hdisplay == 1280);
  // The base block alone (the extension not read) still gives its own.
  CHECK(edid_detailed_modes(ConstByteView(cta.data(), 128), ArrayView<DisplayMode>(modes, 8)) == 1);
}

static void test_fallbacks() {
  const ArrayView<const DisplayMode> hdmi = hdmi_fallback_modes();
  CHECK(hdmi.size() == 4);
  CHECK(hdmi[0].hdisplay == 640 && hdmi[0].vdisplay == 480);   // VIC 1: every sink takes it
  bool has_1080 = false;
  for (const DisplayMode& m : hdmi) {
    CHECK(mode_is_ordered(m));
    has_1080 |= m.hdisplay == 1920;
  }
  CHECK(has_1080);
  CHECK(tv_mode_525().interlaced && tv_mode_525().htotal == 858 && tv_mode_525().vdisplay == 480);
  CHECK(tv_mode_625().interlaced && tv_mode_625().htotal == 864 && tv_mode_625().vdisplay == 576);
  CHECK(mode_refresh_millihz(tv_mode_625()) == 50000);
  CHECK(same_timing(hdmi[0], hdmi[0]) && !same_timing(hdmi[0], hdmi[1]));
}

// Every prefix, and every single bit flipped: whatever is returned is ordered and within the 12-bit fields.
static void test_truncation_and_flips() {
  std::vector<uint8_t> cta = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60}, true);
  DisplayMode modes[24];
  for (uint64_t n = 0; n <= cta.size(); ++n) {
    const std::vector<uint8_t> prefix(cta.begin(), cta.begin() + static_cast<long>(n));
    const uint32_t count = edid_detailed_modes(view_of(prefix), ArrayView<DisplayMode>(modes, 24));
    CHECK(n >= 128 || count == 0);
    for (uint32_t i = 0; i < count; ++i) CHECK(mode_is_ordered(modes[i]));
  }
  uint32_t accepted = 0;
  for (uint64_t byte = 0; byte < cta.size(); ++byte)
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = cta;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const uint32_t count = edid_detailed_modes(view_of(flipped), ArrayView<DisplayMode>(modes, 24));
      accepted += count != 0;
      for (uint32_t i = 0; i < count; ++i) {
        CHECK(mode_is_ordered(modes[i]));
        CHECK(modes[i].hdisplay < 4096 && modes[i].htotal < 8192 && modes[i].vtotal < 8192 + 1);
      }
      // A flip inside the base block breaks its checksum: nothing from it (the extension's own checksum stands alone).
      if (byte < 128) CHECK(count == 0);
    }
  CHECK(accepted > 0);   // (flips inside the extension leave the base block's modes)
}

int main() {
  test_dtd_1080p();
  test_dtd_flags();
  test_edid_lists();
  test_fallbacks();
  test_truncation_and_flips();
  if (g_failures) {
    printf("Vc4DisplayModesTest: %d failures\n", g_failures);
    return 1;
  }
  printf("Vc4DisplayModesTest: all passed\n");
  return 0;
}
