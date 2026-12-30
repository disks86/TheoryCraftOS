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

// The display timings of AmdEvergreenModes: the EDID detailed timing descriptor decode (sizes, sync positions, polarities, the refused
// kinds), the timing list of a whole EDID (base DTDs with the preferred mark, CTA extension DTDs, the established DMT modes, duplicates),
// the sink facts (digital input depth, HDMI vendor block, deep colour, maximum TMDS clock, audio), the DMT fallback and the BIOS panel
// mode; and, for the untrusted EDID bytes, every truncation and every single-bit flip of a two-block EDID.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdEvergreenBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenModes.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using amdevgtest::EdidBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

// 1920x1080 at 60 Hz (CTA-861 VIC 16): 148.5 MHz, front porch 88, sync 44, blanking 280; 4, 5, 45; both polarities positive.
EdidBuilder monitor() {
  EdidBuilder e;
  e.base_dtd(0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);
  e.base_dtd(1, 65000, 1024, 24, 136, 320, 768, 3, 6, 38, false, false);   // DMT 1024x768 at 60 Hz
  e.bytes[35] = 0x21;   // established: 640x480 at 60 Hz (bit 2) and 800x600 at 60 Hz (bit 7)
  e.bytes[36] = 0x08;   // 1024x768 at 60 Hz (bit 12): a duplicate of the second DTD
  return e;
}

void test_dtd() {
  std::vector<uint8_t> d(18, 0);
  EdidBuilder::dtd(d, 0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, false);
  DisplayTiming t;
  CHECK(edid_dtd_timing(view(d), &t));
  CHECK(t.clock_khz == 148500 && t.hdisplay == 1920 && t.hsync_start == 2008 && t.hsync_end == 2052 && t.htotal == 2200);
  CHECK(t.vdisplay == 1080 && t.vsync_start == 1084 && t.vsync_end == 1089 && t.vtotal == 1125);
  CHECK(!t.nhsync && t.nvsync && t.sane());
  CHECK(t.refresh_millihz() == 60000);
  const amd_radeon::AtomCrtcTiming c = t.crtc_timing();
  CHECK(c.hblank_end == 2200 && c.vblank_end == 1125 && c.nvsync && !c.nhsync && !c.interlace);
  // The 12-bit and 10-bit fields: a 3840-wide mode with large porches.
  EdidBuilder::dtd(d, 0, 556740, 3840, 300, 400, 1000, 2160, 20, 30, 100, false, false);
  CHECK(edid_dtd_timing(view(d), &t) && t.hdisplay == 3840 && t.hsync_start == 4140 && t.hsync_end == 4540 && t.htotal == 4840);
  CHECK(t.vsync_start == 2180 && t.vsync_end == 2210 && t.vtotal == 2260);
  // Refused: a display descriptor, interlaced, stereo, analog composite, a short slot, a sync past the total.
  std::vector<uint8_t> desc(18, 0);
  desc[3] = 0xFC;
  CHECK(!edid_dtd_timing(view(desc), &t));
  EdidBuilder::dtd(d, 0, 74250, 1920, 88, 44, 280, 540, 2, 5, 22, true, true, 0x80);
  CHECK(!edid_dtd_timing(view(d), &t));
  EdidBuilder::dtd(d, 0, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true, 0x20);
  CHECK(!edid_dtd_timing(view(d), &t));
  EdidBuilder::dtd(d, 0, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  d[17] = 0x00;   // analog composite
  CHECK(!edid_dtd_timing(view(d), &t));
  d[17] = 0x10 | 0x02;   // digital composite: the H polarity only (the V sync is serrated into it)
  CHECK(edid_dtd_timing(view(d), &t) && !t.nhsync && !t.nvsync);
  CHECK(!edid_dtd_timing(ConstByteView(d.data(), 17), &t));
  EdidBuilder::dtd(d, 0, 74250, 1280, 300, 100, 370, 720, 5, 5, 30, true, true);   // sync ends past the total
  CHECK(!edid_dtd_timing(view(d), &t));
  // Sanity limits.
  DisplayTiming bad = fallback_timings()[0];
  bad.hsync_start = bad.hdisplay;
  CHECK(!bad.sane());
  CHECK(DisplayTiming().refresh_millihz() == 0 && !DisplayTiming().sane());
}

void test_edid_list() {
  std::vector<uint8_t> e = monitor().build();
  DisplayTiming list[16];
  uint32_t n = edid_timings(view(e), ArrayView<DisplayTiming>(list, 16));
  CHECK(n == 4);
  CHECK(list[0].hdisplay == 1920 && list[0].preferred);
  CHECK(list[1].hdisplay == 1024 && !list[1].preferred && list[1].nhsync && list[1].nvsync);
  CHECK(list[2].hdisplay == 640 && list[2].clock_khz == 25175 && list[3].hdisplay == 800 && list[3].clock_khz == 40000);
  // A short output list is filled and stops.
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 2)) == 2);
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>()) == 0);
  // A CTA extension's DTDs follow the base block's; one with a bad checksum is skipped.
  EdidBuilder m = monitor();
  m.add_cta(true);
  m.cta_dtd(74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  m.cta_dtd(148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);   // the same as the preferred one: left out
  e = m.build();
  n = edid_timings(view(e), ArrayView<DisplayTiming>(list, 16));
  CHECK(n == 5 && list[2].hdisplay == 1280 && list[2].vdisplay == 720);
  e[200] ^= 1;
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 16)) == 4);
  // Only the base block given: the extension count is not trusted past the bytes there are.
  e = m.build();
  CHECK(edid_timings(ConstByteView(e.data(), 128), ArrayView<DisplayTiming>(list, 16)) == 4);
  // A base block with a bad header or checksum is no EDID.
  e = monitor().build();
  e[1] = 0;
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 16)) == 0);
  e = monitor().build();
  e[60] ^= 0x40;
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 16)) == 0);
  // Established bits without a DMT mode (720x400, 640x480 at 67 Hz, 832x624, 1024x768 interlaced).
  DisplayTiming t;
  CHECK(!established_timing(0, &t) && !established_timing(1, &t) && !established_timing(3, &t) && !established_timing(10, &t) &&
        !established_timing(11, &t) && !established_timing(16, &t));
  for (uint32_t bit : {2u, 4u, 5u, 6u, 7u, 8u, 9u, 12u, 13u, 14u, 15u}) CHECK(established_timing(bit, &t) && t.sane());
  CHECK(established_timing(15, &t) && t.hdisplay == 1280 && t.vdisplay == 1024 && t.refresh_millihz() / 1000 == 75);
}

void test_sink_facts() {
  EdidSinkFacts f;
  std::vector<uint8_t> e = monitor().build();
  CHECK(edid_sink_facts(view(e), &f) && f.digital && f.bpc == 8 && !f.hdmi && !f.audio && f.max_tmds_khz == 0);
  EdidBuilder m = monitor();
  m.bytes[20] = 0xB5;   // 10 bits per colour
  m.add_cta(true, true, 300);
  e = m.build();
  CHECK(edid_sink_facts(view(e), &f) && f.bpc == 10 && f.hdmi && f.audio && f.deep_colour_30 && f.max_tmds_khz == 300000);
  // An analog EDID 1.3: no depth.
  EdidBuilder a(false);
  a.bytes[19] = 3;
  e = a.build();
  CHECK(edid_sink_facts(view(e), &f) && !f.digital && f.bpc == 0);
  // A vendor block running past the collection ends the walk; a bad extension checksum hides the HDMI block.
  m = monitor();
  m.add_cta(true);
  m.cta[4] = 0x7F;   // length 31 past byte 2
  e = m.build();
  CHECK(edid_sink_facts(view(e), &f) && !f.hdmi);
  m = monitor();
  m.add_cta(true);
  e = m.build();
  e[130] ^= 0x10;
  CHECK(edid_sink_facts(view(e), &f) && !f.hdmi);
  CHECK(!edid_sink_facts(ConstByteView(e.data(), 127), &f));
}

void test_fallback_and_panel() {
  const ArrayView<const DisplayTiming> f = fallback_timings();
  CHECK(f.size() == 3 && f[0].hdisplay == 640 && f[1].hdisplay == 800 && f[2].hdisplay == 1024);
  for (const DisplayTiming& t : f) CHECK(t.sane() && t.refresh_millihz() > 59000 && t.refresh_millihz() < 61000);
  amd_atom::AtomMode m;
  m.clock_khz = 71000;
  m.hdisplay = 1280, m.hsync_start = 1328, m.hsync_end = 1360, m.htotal = 1440;
  m.vdisplay = 800, m.vsync_start = 803, m.vsync_end = 809, m.vtotal = 823;
  m.nvsync = true;
  DisplayTiming t = timing_of(m);
  CHECK(t.sane() && t.preferred && t.nvsync && !t.nhsync && t.htotal == 1440);
  m.interlace = true;
  CHECK(!timing_of(m).sane());
}

// Untrusted input: every prefix and every single-bit flip of a two-block EDID gives only sane timings and never reads out of bounds
// (ASan watches the reads).
void test_truncation_and_flips() {
  EdidBuilder m = monitor();
  m.add_cta(true, true, 340);
  m.cta_dtd(74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  const std::vector<uint8_t> e = m.build();
  DisplayTiming list[24];
  EdidSinkFacts f;
  for (size_t len = 0; len <= e.size(); ++len) {
    std::vector<uint8_t> cut(e.begin(), e.begin() + static_cast<long>(len));   // its own allocation: ASan sees an overrun
    const uint32_t n = edid_timings(view(cut), ArrayView<DisplayTiming>(list, 24));
    CHECK(len >= 128 || n == 0);
    for (uint32_t i = 0; i < n; ++i) CHECK(list[i].sane());
    (void)edid_sink_facts(view(cut), &f);
  }
  uint32_t still_valid = 0;
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = e;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const uint32_t n = edid_timings(view(flipped), ArrayView<DisplayTiming>(list, 24));
      for (uint32_t i = 0; i < n; ++i) CHECK(list[i].sane());
      if (edid_sink_facts(view(flipped), &f)) ++still_valid;
      // A flip in the base block breaks its checksum: nothing is taken from it.
      if (byte < 128) CHECK(n == 0);
    }
  }
  CHECK(still_valid == 128 * 8);   // flips in the extension leave the base block's facts
}

}  // namespace

int main() {
  test_dtd();
  test_edid_list();
  test_sink_facts();
  test_fallback_and_panel();
  test_truncation_and_flips();
  if (g_failed) {
    printf("AmdEvergreenModesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenModesTest: all passed\n");
  return 0;
}
