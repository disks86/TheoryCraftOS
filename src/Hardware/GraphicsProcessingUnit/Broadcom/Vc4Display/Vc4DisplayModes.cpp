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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayModes.hpp"

namespace hardware::vc4_display {

namespace {

constexpr uint8_t kEdidHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
constexpr uint32_t kBaseDescriptors = 54;      // four 18-byte descriptors at 54, 72, 90, 108
constexpr uint32_t kExtensionCount = 126;
constexpr uint8_t kCtaTag = 0x02;

// CTA-861 VIC 1, 2, 4 and 16: clock, horizontal and vertical timings, sync polarities (VIC 1 and 2 negative, 4 and 16 positive).
constexpr DisplayMode kHdmiFallback[] = {
    {25175, 640, 656, 752, 800, 480, 490, 492, 525, false, false, true, true},
    {27000, 720, 736, 798, 858, 480, 489, 495, 525, false, false, true, true},
    {74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, false, false, false, false},
    {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false, false, false},
};
// 12.13: htotal 858 / 864 at 13.5 MHz, interlaced, the vsync right after the active lines of each field.
constexpr DisplayMode kTv525 = {13500, 720, 734, 798, 858, 480, 486, 492, 525, true, false, false, false};
constexpr DisplayMode kTv625 = {13500, 720, 732, 796, 864, 576, 581, 586, 625, true, false, false, false};

bool block_checksum_ok(ConstByteView block) {
  uint32_t sum = 0;
  for (const uint8_t byte : block) sum += byte;
  return (sum & 0xff) == 0;
}

// Adds `mode` unless it is already there. Returns the new count.
uint32_t add_unique(ArrayView<DisplayMode> out, uint32_t count, const DisplayMode& mode) {
  if (count >= out.size()) return count;
  for (uint32_t i = 0; i < count; ++i)
    if (same_timing(out[i], mode)) return count;
  out[count] = mode;
  return count + 1;
}

uint32_t add_descriptors(ConstByteView block, uint32_t first, uint32_t end, ArrayView<DisplayMode> out, uint32_t count) {
  for (uint32_t at = first; at + kDetailedTimingBytes <= end && count < out.size(); at += kDetailedTimingBytes) {
    const ConstByteView descriptor = block.subview(at, kDetailedTimingBytes);
    if (descriptor[0] == 0 && descriptor[1] == 0) {
      if (first != kBaseDescriptors) break;   // CTA blocks end their list with a zero clock; base blocks mix display descriptors in
      continue;
    }
    DisplayMode mode;
    if (decode_detailed_timing(descriptor, &mode)) count = add_unique(out, count, mode);
  }
  return count;
}

}  // namespace

bool decode_detailed_timing(ConstByteView d, DisplayMode* out) {
  if (d.size() < kDetailedTimingBytes || !out) [[unlikely]] return false;
  const uint32_t clock_10khz = uint32_t{d[0]} | uint32_t{d[1]} << 8;
  if (clock_10khz == 0) return false;   // a display descriptor, not a timing
  // (Each nibble or bit pair widened before the shift: the bytes promote to int.)
  const uint32_t hactive = d[2] | (uint32_t{d[4]} >> 4) << 8;
  const uint32_t hblank = d[3] | (uint32_t{d[4]} & 0x0f) << 8;
  const uint32_t vactive = d[5] | (uint32_t{d[7]} >> 4) << 8;
  const uint32_t vblank = d[6] | (uint32_t{d[7]} & 0x0f) << 8;
  const uint32_t hsync_offset = d[8] | ((uint32_t{d[11]} >> 6) & 3) << 8;
  const uint32_t hsync_width = d[9] | ((uint32_t{d[11]} >> 4) & 3) << 8;
  const uint32_t vsync_offset = (uint32_t{d[10]} >> 4) | ((uint32_t{d[11]} >> 2) & 3) << 4;
  const uint32_t vsync_width = (uint32_t{d[10]} & 0x0f) | (uint32_t{d[11]} & 3) << 4;
  const uint8_t flags = d[17];
  const bool interlaced = (flags & 0x80) != 0;
  // Sync polarity is defined for digital separate sync (bits 4..3 = 11): bit 2 vsync, bit 1 hsync, set = positive. Digital composite (10) has the hsync
  // polarity in bit 1 and no vsync polarity; analogue syncs have none. Without a stated polarity the sync is taken as negative.
  const uint32_t sync_type = (flags >> 3) & 3;
  const bool hsync_positive = sync_type >= 2 && (flags & 0x02) != 0;
  const bool vsync_positive = sync_type == 3 && (flags & 0x04) != 0;

  DisplayMode mode;
  mode.clock_khz = clock_10khz * 10;
  mode.hdisplay = hactive;
  mode.hsync_start = hactive + hsync_offset;
  mode.hsync_end = mode.hsync_start + hsync_width;
  mode.htotal = hactive + hblank;
  mode.vdisplay = vactive;
  mode.vsync_start = vactive + vsync_offset;
  mode.vsync_end = mode.vsync_start + vsync_width;
  mode.vtotal = vactive + vblank;
  if (interlaced) {
    mode.vdisplay *= 2;
    mode.vsync_start *= 2;
    mode.vsync_end *= 2;
    mode.vtotal = mode.vtotal * 2 + 1;
  }
  mode.interlaced = interlaced;
  mode.hsync_negative = !hsync_positive;
  mode.vsync_negative = !vsync_positive;
  // A sync that runs past the blanking (sync offset + width beyond hblank) is out of order: mode_is_ordered refuses it.
  if (!mode_is_ordered(mode) || mode.hsync_end == mode.hsync_start || mode.vsync_end == mode.vsync_start) [[unlikely]] return false;
  *out = mode;
  return true;
}

uint32_t edid_detailed_modes(ConstByteView edid, ArrayView<DisplayMode> out) {
  if (edid.size() < kEdidBlock || out.empty()) return 0;
  const ConstByteView base = edid.first(kEdidBlock);
  for (uint32_t i = 0; i < sizeof(kEdidHeader); ++i)
    if (base[i] != kEdidHeader[i]) [[unlikely]] return 0;
  if (!block_checksum_ok(base)) [[unlikely]] return 0;
  uint32_t count = add_descriptors(base, kBaseDescriptors, kBaseDescriptors + 4 * kDetailedTimingBytes, out, 0);
  const uint32_t extensions = base[kExtensionCount];
  for (uint32_t e = 1; e <= extensions && count < out.size(); ++e) {
    if (edid.size() / kEdidBlock <= e) break;   // the EDID read stopped short: use what came
    const ConstByteView block = edid.subview(uint64_t{e} * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag || !block_checksum_ok(block)) continue;
    const uint32_t first = block[2];
    // d = 0: no descriptors and no data blocks; d < 4 or d past the checksum byte is malformed.
    if (first < 4 || first >= kEdidBlock - 1) continue;
    count = add_descriptors(block, first, kEdidBlock - 1, out, count);
  }
  return count;
}

ArrayView<const DisplayMode> hdmi_fallback_modes() { return ArrayView<const DisplayMode>(kHdmiFallback, sizeof(kHdmiFallback) / sizeof(kHdmiFallback[0])); }
const DisplayMode& tv_mode_525() { return kTv525; }
const DisplayMode& tv_mode_625() { return kTv625; }

uint32_t mode_refresh_millihz(const DisplayMode& mode) {
  const uint64_t pixels = uint64_t{mode.htotal} * mode.vtotal;
  if (pixels == 0) [[unlikely]] return 0;
  uint64_t rate = (uint64_t{mode.clock_khz} * 1'000'000 + pixels / 2) / pixels;
  if (mode.interlaced) rate *= 2;
  return static_cast<uint32_t>(rate);
}

bool same_timing(const DisplayMode& a, const DisplayMode& b) {
  return a.clock_khz == b.clock_khz && a.hdisplay == b.hdisplay && a.hsync_start == b.hsync_start && a.hsync_end == b.hsync_end &&
         a.htotal == b.htotal && a.vdisplay == b.vdisplay && a.vsync_start == b.vsync_start && a.vsync_end == b.vsync_end && a.vtotal == b.vtotal &&
         a.interlaced == b.interlaced && a.double_clock == b.double_clock && a.hsync_negative == b.hsync_negative && a.vsync_negative == b.vsync_negative;
}

}  // namespace hardware::vc4_display
