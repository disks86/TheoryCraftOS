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

// The output modes of the display device: EDID detailed timing descriptors of the base block and of CTA-861 extensions, sync polarity,
// rejected descriptors (display descriptors, interlaced, zero sizes, sync beyond the blanking), duplicates, the capacity, the
// DisplayPort fail-safe mode, the refresh rounding, and every truncation and single-bit flip of a two-block EDID (device data).
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayModes.hpp"

using namespace hardware::qcom_display;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Timing {
  uint32_t pixel_khz, hactive, hblank, hoffset, hwidth, vactive, vblank, voffset, vwidth;
  uint8_t flags;
};

// Writes an 18-byte detailed timing descriptor (EDID 1.4 section 3.10.2) at `at`.
void put_dtd(Bytes& edid, uint32_t at, const Timing& t) {
  const uint32_t clock = t.pixel_khz / 10;
  edid[at + 0] = clock & 0xff, edid[at + 1] = clock >> 8;
  edid[at + 2] = t.hactive & 0xff, edid[at + 3] = t.hblank & 0xff, edid[at + 4] = ((t.hactive >> 8) << 4) | (t.hblank >> 8);
  edid[at + 5] = t.vactive & 0xff, edid[at + 6] = t.vblank & 0xff, edid[at + 7] = ((t.vactive >> 8) << 4) | (t.vblank >> 8);
  edid[at + 8] = t.hoffset & 0xff, edid[at + 9] = t.hwidth & 0xff;
  edid[at + 10] = ((t.voffset & 0xf) << 4) | (t.vwidth & 0xf);
  edid[at + 11] = ((t.hoffset >> 8) << 6) | ((t.hwidth >> 8) << 4) | ((t.voffset >> 4) << 2) | (t.vwidth >> 4);
  edid[at + 17] = t.flags;
}

constexpr Timing k1080p60{148'500, 1920, 280, 88, 44, 1080, 45, 4, 5, 0x1e};    // separate digital sync, both positive
constexpr Timing k1440p60{241'500, 2560, 160, 48, 32, 1440, 41, 3, 5, 0x1a};    // hsync positive, vsync negative
constexpr Timing k2160p30{297'000, 3840, 560, 176, 88, 2160, 90, 8, 10, 0x1e};
constexpr Timing k720p60{74'250, 1280, 370, 110, 40, 720, 30, 5, 5, 0x18};       // both negative

Bytes two_block_edid() {
  Bytes e(256, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  e[20] = 0xa5;   // digital, 8 bpc, DisplayPort
  put_dtd(e, 54, k1440p60);
  put_dtd(e, 72, k1080p60);
  // A display descriptor (monitor name): clock 0.
  e[90 + 3] = 0xfc;
  put_dtd(e, 108, k1440p60);   // a duplicate
  e[126] = 1;
  // CTA-861 extension: tag 2, revision 3, DTDs from byte 4.
  e[128] = 0x02, e[129] = 0x03, e[130] = 4;
  put_dtd(e, 128 + 4, k2160p30);
  put_dtd(e, 128 + 22, k720p60);
  return e;
}

bool same(const DisplayMode& m, const Timing& t) {
  return m.hdisplay == t.hactive && m.htotal == t.hactive + t.hblank && m.hsync_start == t.hactive + t.hoffset &&
         m.hsync_end == t.hactive + t.hoffset + t.hwidth && m.vdisplay == t.vactive && m.vtotal == t.vactive + t.vblank &&
         m.vsync_start == t.vactive + t.voffset && m.vsync_end == t.vactive + t.voffset + t.vwidth;
}

bool sane(const OutputMode& m) {
  const DisplayMode& t = m.timing;
  return m.pixel_khz != 0 && t.hdisplay != 0 && t.vdisplay != 0 && t.hdisplay < t.hsync_start + 1 && t.hsync_start < t.hsync_end &&
         t.hsync_end <= t.htotal && t.vdisplay <= t.vsync_start && t.vsync_start < t.vsync_end && t.vsync_end <= t.vtotal &&
         t.htotal <= 4095 + 4095 && t.vtotal <= 4095 + 4095;
}

}  // namespace

static void test_descriptor() {
  Bytes d(18, 0);
  put_dtd(d, 0, k1080p60);
  OutputMode m;
  CHECK(decode_detailed_timing(ConstByteView(d.data(), 18), &m));
  CHECK(same(m.timing, k1080p60) && m.pixel_khz == 148'500 && m.timing.refresh_hz == 60);
  CHECK(!m.timing.hsync_negative && !m.timing.vsync_negative);
  put_dtd(d, 0, k1440p60);
  CHECK(decode_detailed_timing(ConstByteView(d.data(), 18), &m) && !m.timing.hsync_negative && m.timing.vsync_negative);
  put_dtd(d, 0, k720p60);
  CHECK(decode_detailed_timing(ConstByteView(d.data(), 18), &m) && m.timing.hsync_negative && m.timing.vsync_negative);
  // Analog / composite sync (bits 4:3 not 11): both negative whatever bits 2:1 say.
  d[17] = 0x06;
  CHECK(decode_detailed_timing(ConstByteView(d.data(), 18), &m) && m.timing.hsync_negative && m.timing.vsync_negative);
  // The 12-bit fields: 3840 active, 560 blanking.
  put_dtd(d, 0, k2160p30);
  CHECK(decode_detailed_timing(ConstByteView(d.data(), 18), &m) && same(m.timing, k2160p30) && m.timing.refresh_hz == 30);

  // Refused.
  Bytes bad = d;
  bad[0] = bad[1] = 0;   // a display descriptor
  CHECK(!decode_detailed_timing(ConstByteView(bad.data(), 18), &m));
  bad = d;
  bad[17] |= 0x80;   // interlaced
  CHECK(!decode_detailed_timing(ConstByteView(bad.data(), 18), &m));
  bad = d;
  bad[2] = 0, bad[4] &= 0x0f;   // no active pixels
  CHECK(!decode_detailed_timing(ConstByteView(bad.data(), 18), &m));
  bad = d;
  bad[10] &= 0xf0, bad[11] &= ~0x03;   // no vsync width
  CHECK(!decode_detailed_timing(ConstByteView(bad.data(), 18), &m));
  bad = d;
  bad[9] = 0xff, bad[11] |= 0x30;   // hsync wider than the blanking
  CHECK(!decode_detailed_timing(ConstByteView(bad.data(), 18), &m));
  CHECK(!decode_detailed_timing(ConstByteView(d.data(), 17), &m));   // truncated

  // Refresh: rounded to the nearest hertz; zero totals give 0.
  CHECK(mode_refresh_hz(148'352, 2200, 1125) == 60 && mode_refresh_hz(25'175, 800, 525) == 60 && mode_refresh_hz(1, 0, 0) == 0);
}

static void test_edid() {
  const Bytes e = two_block_edid();
  OutputMode modes[8];
  const uint32_t n = edid_detailed_modes(ConstByteView(e.data(), e.size()), ArrayView<OutputMode>(modes, 8));
  CHECK(n == 4);
  CHECK(same(modes[0].timing, k1440p60) && modes[0].preferred);
  CHECK(same(modes[1].timing, k1080p60) && !modes[1].preferred);
  CHECK(same(modes[2].timing, k2160p30) && same(modes[3].timing, k720p60));
  // Only the base block read: the extension's modes are not offered.
  CHECK(edid_detailed_modes(ConstByteView(e.data(), 128), ArrayView<OutputMode>(modes, 8)) == 2);
  // The capacity: the first ones, still with the preferred mark.
  CHECK(edid_detailed_modes(ConstByteView(e.data(), e.size()), ArrayView<OutputMode>(modes, 1)) == 1 && modes[0].preferred &&
        same(modes[0].timing, k1440p60));
  CHECK(edid_detailed_modes(ConstByteView(e.data(), e.size()), ArrayView<OutputMode>()) == 0);
  // A block that is not CTA is skipped; a CTA block with no timings (byte 2 = 0) too.
  Bytes other = e;
  other[128] = 0x70;   // DisplayID
  CHECK(edid_detailed_modes(ConstByteView(other.data(), other.size()), ArrayView<OutputMode>(modes, 8)) == 2);
  other = e;
  other[130] = 0;
  CHECK(edid_detailed_modes(ConstByteView(other.data(), other.size()), ArrayView<OutputMode>(modes, 8)) == 2);
  // Padding ends the extension's list.
  other = e;
  other[128 + 4] = other[128 + 5] = 0;
  CHECK(edid_detailed_modes(ConstByteView(other.data(), other.size()), ArrayView<OutputMode>(modes, 8)) == 2);
  // No EDID.
  CHECK(edid_detailed_modes(ConstByteView(), ArrayView<OutputMode>(modes, 8)) == 0);
  // The fail-safe mode (DisplayPort 1.4 5.2.1.2: 640x480 at 60 Hz, VESA DMT).
  const OutputMode safe = dp_failsafe_mode();
  CHECK(safe.timing.hdisplay == 640 && safe.timing.vdisplay == 480 && safe.pixel_khz == 25'175 && safe.timing.refresh_hz == 60);
  CHECK(safe.timing.hsync_negative && safe.timing.vsync_negative && sane(safe));
}

static void test_fuzz() {
  const Bytes e = two_block_edid();
  OutputMode modes[6];
  for (uint64_t length = 0; length <= e.size(); ++length) {
    const uint32_t n = edid_detailed_modes(ConstByteView(e.data(), length), ArrayView<OutputMode>(modes, 6));
    CHECK(n <= 6);
    CHECK(length >= 128 || n == 0);
    for (uint32_t i = 0; i < n; ++i) CHECK(sane(modes[i]));
  }
  uint32_t failures = 0;
  for (uint64_t bit = 0; bit < e.size() * 8; ++bit) {
    Bytes flipped = e;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t n = edid_detailed_modes(ConstByteView(flipped.data(), flipped.size()), ArrayView<OutputMode>(modes, 6));
    bool ok = n <= 6 && (n == 0 || modes[0].preferred);
    for (uint32_t i = 0; i < n; ++i) ok &= sane(modes[i]) && (i == 0 || !modes[i].preferred);
    failures += !ok;
  }
  CHECK(failures == 0);
}

int main() {
  test_descriptor();
  test_edid();
  test_fuzz();
  if (g_failed) {
    printf("QcomDisplayModesTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayModesTest: all tests passed\n");
  return 0;
}
