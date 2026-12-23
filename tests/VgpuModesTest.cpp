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

// The mode list of a virtio-gpu scanout (VgpuModes, docs/Hardware/Virtual/VirtioGpu.md section 12): standard modes without EDID, the
// preferred mode at the reported size (or 1024x768 at 0x0), the preferred-mode filter, the 32..8192 limits, EDID modes from hand-built
// EDID blocks, and every truncated prefix and single-bit flip of an EDID.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuModes.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A detailed timing descriptor for w x h at about 60 Hz (blanking 160 x 30).
void put_dtd(uint8_t* d, uint32_t w, uint32_t h) {
  const uint32_t hblank = 160, vblank = 30;
  const uint32_t clock_10khz = static_cast<uint32_t>((uint64_t{w + hblank} * (h + vblank) * 60 + 9999) / 10000);
  d[0] = clock_10khz & 0xFF;
  d[1] = (clock_10khz >> 8) & 0xFF;
  d[2] = w & 0xFF;
  d[3] = hblank & 0xFF;
  d[4] = static_cast<uint8_t>(((w >> 8) & 0xF) << 4 | ((hblank >> 8) & 0xF));
  d[5] = h & 0xFF;
  d[6] = vblank & 0xFF;
  d[7] = static_cast<uint8_t>(((h >> 8) & 0xF) << 4 | ((vblank >> 8) & 0xF));
  d[8] = 48;
  d[9] = 32;
  d[10] = 0x35;
  d[17] = 0x18;
}

// A 128-byte EDID 1.4 with a preferred detailed timing of w x h and the established 640x480, 800x600 and 1024x768 at 60 Hz.
std::vector<uint8_t> make_edid(uint32_t w, uint32_t h, bool established = true) {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
  memcpy(e.data(), header, 8);
  e[8] = 0x52;   // "TCO"-ish PNP id
  e[9] = 0x6F;
  e[18] = 1;
  e[19] = 4;
  e[20] = 0x80;
  e[21] = 52;
  e[22] = 32;
  e[23] = 120;
  e[24] = 0x0A;
  if (established) {
    e[35] = 0x20 | 0x01;   // 640x480@60, 800x600@60
    e[36] = 0x08;          // 1024x768@60
  }
  for (int i = 0; i < 8; ++i) e[38 + 2 * i] = e[39 + 2 * i] = 0x01;   // standard timings unused
  put_dtd(&e[54], w, h);
  for (int i = 1; i < 4; ++i) e[54 + 18 * i + 3] = 0x10;           // dummy descriptors
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

VgpuScanout scanout(uint32_t w, uint32_t h, const std::vector<uint8_t>& edid = {}) {
  VgpuScanout s;
  s.enabled = w != 0;
  s.width = w;
  s.height = h;
  s.edid_bytes = static_cast<uint32_t>(edid.size() < 1024 ? edid.size() : 1024);
  if (!edid.empty()) memcpy(s.edid, edid.data(), s.edid_bytes);
  return s;
}

struct List {
  MonitorMode modes[VgpuModeLimits::kMaxModes];
  uint32_t count = 0;
  int find(uint32_t w, uint32_t h) const {
    for (uint32_t i = 0; i < count; ++i)
      if (modes[i].width == w && modes[i].height == h) return static_cast<int>(i);
    return -1;
  }
  uint32_t preferred() const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) n += modes[i].preferred;
    return n;
  }
};

List build(const VgpuScanout& s) {
  List l;
  l.count = vgpu_build_modes(s, ArrayView<MonitorMode>(l.modes));
  return l;
}

// Invariants every list must meet, whatever the input.
void check_invariants(const List& l, const VgpuScanout& s) {
  CHECK(l.count <= VgpuModeLimits::kMaxModes);
  const bool reported = s.width && s.height && vgpu_mode_size_ok(s.width, s.height);
  for (uint32_t i = 0; i < l.count; ++i) {
    const MonitorMode& m = l.modes[i];
    CHECK(vgpu_mode_size_ok(m.width, m.height));
    if (m.preferred) {
      const bool fallback = m.width == 1024 && m.height == 768;
      const bool near = reported && m.width <= s.width && s.width <= m.width + 16 && m.height <= s.height && s.height <= m.height + 16;
      CHECK(fallback || near);
      CHECK(i == 0 || l.modes[i - 1].preferred);   // preferred ones first
    }
    for (uint32_t j = 0; j < i; ++j)
      CHECK(!(l.modes[j].width == m.width && l.modes[j].height == m.height && l.modes[j].refresh_millihz == m.refresh_millihz &&
              l.modes[j].interlaced == m.interlaced));
  }
}

void test_no_edid() {
  // Reported 1280x800: the standard modes, 1280x800 (a standard size) marked preferred and first.
  List l = build(scanout(1280, 800));
  CHECK(l.count == vgpu_standard_modes().size());
  CHECK(l.modes[0].width == 1280 && l.modes[0].height == 800 && l.modes[0].preferred && l.modes[0].refresh_millihz == 60000);
  CHECK(l.preferred() == 1);
  CHECK(l.find(8192, 8192) == 1);   // then the largest
  CHECK(l.find(640, 480) == static_cast<int>(l.count) - 1);
  check_invariants(l, scanout(1280, 800));
  // A size that is not standard: a CVT mode of it is added, preferred.
  l = build(scanout(1300, 810));
  CHECK(l.count == vgpu_standard_modes().size() + 1);
  CHECK(l.modes[0].width == 1300 && l.modes[0].height == 810 && l.modes[0].preferred);
  // Reported 0x0 (disconnected, or not known yet): 1024x768 preferred.
  l = build(scanout(0, 0));
  CHECK(l.modes[0].width == 1024 && l.modes[0].height == 768 && l.modes[0].preferred && l.preferred() == 1);
  // Beyond the limits: as if no size were reported; nothing beyond 8192 or below 32 appears.
  l = build(scanout(9000, 9000));
  CHECK(l.modes[0].width == 1024 && l.modes[0].preferred && l.find(9000, 9000) < 0);
  l = build(scanout(20, 20));
  CHECK(l.modes[0].width == 1024 && l.find(20, 20) < 0);
  l = build(scanout(32, 32));
  CHECK(l.modes[0].width == 32 && l.modes[0].height == 32 && l.modes[0].preferred);
  // A short output view: the preferred mode and the largest ones.
  MonitorMode three[3];
  CHECK(vgpu_build_modes(scanout(1280, 800), ArrayView<MonitorMode>(three, 3)) == 3);
  CHECK(three[0].width == 1280 && three[1].width == 8192 && three[2].width == 7680);
  CHECK(vgpu_build_modes(scanout(1280, 800), ArrayView<MonitorMode>()) == 0);
  CHECK(vgpu_mode_size_ok(32, 8192) && !vgpu_mode_size_ok(31, 100) && !vgpu_mode_size_ok(100, 8193));
}

void test_edid() {
  const std::vector<uint8_t> edid = make_edid(1920, 1080);
  // EDID present, reported size matches its preferred mode: EDID modes only, 1920x1080 (the EDID's 59.9x Hz timing) preferred first.
  List l = build(scanout(1920, 1080, edid));
  CHECK(l.count == 4);
  CHECK(l.modes[0].width == 1920 && l.modes[0].height == 1080 && l.modes[0].preferred && l.preferred() == 1);
  CHECK(l.modes[0].refresh_millihz > 59'000 && l.modes[0].refresh_millihz < 61'000);
  CHECK(l.find(1024, 768) > 0 && l.find(800, 600) > 0 && l.find(640, 480) > 0);
  CHECK(l.find(8192, 8192) < 0);   // no standard modes when the EDID gives modes
  check_invariants(l, scanout(1920, 1080, edid));
  // The host window is smaller than the EDID's preferred mode: that one is dropped, the reported size is preferred instead.
  l = build(scanout(1280, 800, edid));
  CHECK(l.find(1920, 1080) < 0);
  CHECK(l.modes[0].width == 1280 && l.modes[0].height == 800 && l.modes[0].preferred && l.preferred() == 1);
  CHECK(l.find(1024, 768) > 0);
  check_invariants(l, scanout(1280, 800, edid));
  // Within 16 pixels above the EDID's preferred mode: both preferred (the reported CVT mode and the EDID's), larger first.
  l = build(scanout(1925, 1090, edid));
  CHECK(l.preferred() == 2 && l.modes[0].width == 1925 && l.modes[1].width == 1920);
  check_invariants(l, scanout(1925, 1090, edid));
  // Just below the EDID's preferred mode: it does not fit the window, dropped.
  l = build(scanout(1910, 1075, edid));
  CHECK(l.find(1920, 1080) < 0 && l.modes[0].width == 1910);
  // 0x0 reported with an EDID: the EDID's preferred mode is dropped, 1024x768 (in the EDID) preferred.
  l = build(scanout(0, 0, edid));
  CHECK(l.find(1920, 1080) < 0 && l.modes[0].width == 1024 && l.modes[0].preferred && l.count == 3);
  // An EDID whose preferred 1024x768 is always kept.
  const std::vector<uint8_t> xga = make_edid(1024, 768, false);
  l = build(scanout(1600, 900, xga));
  CHECK(l.find(1024, 768) >= 0 && l.modes[l.find(1024, 768)].preferred && l.find(1600, 900) >= 0);
  // An EDID that is not one (bad header): the standard modes.
  std::vector<uint8_t> junk = edid;
  junk[1] = 0;
  l = build(scanout(1280, 800, junk));
  CHECK(l.count == vgpu_standard_modes().size());
  // edid_bytes larger than the buffer (a record filled wrongly) is held to the buffer.
  VgpuScanout big = scanout(1920, 1080, edid);
  big.edid_bytes = 5000;
  l = build(big);
  CHECK(l.count == 4);
}

void test_edid_damage() {
  const std::vector<uint8_t> edid = make_edid(1920, 1080);
  for (size_t n = 0; n <= edid.size(); ++n) {   // every truncated prefix
    std::vector<uint8_t> part(edid.begin(), edid.begin() + n);
    const VgpuScanout s = scanout(1920, 1080, part);
    const List l = build(s);
    CHECK(l.count > 0);
    check_invariants(l, s);
  }
  for (size_t byte = 0; byte < edid.size(); ++byte) {   // every single-bit flip
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = edid;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const VgpuScanout s = scanout(1280, 800, flipped);
      const List l = build(s);
      CHECK(l.count > 0);
      check_invariants(l, s);
    }
  }
}

}  // namespace

int main() {
  test_no_edid();
  test_edid();
  test_edid_damage();
  if (g_failed) {
    printf("VgpuModesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuModesTest: all passed\n");
  return 0;
}
