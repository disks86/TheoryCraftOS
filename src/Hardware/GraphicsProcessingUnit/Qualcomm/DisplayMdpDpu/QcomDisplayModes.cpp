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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayModes.hpp"

namespace hardware::qcom_display {

namespace {

constexpr uint8_t kCtaExtensionTag = 0x02;
constexpr uint32_t kBaseDescriptorFirst = 54, kBaseDescriptorCount = 4;
constexpr uint32_t kExtensionCountByte = 126;

bool same_mode(const OutputMode& a, const OutputMode& b) {
  const DisplayMode& x = a.timing;
  const DisplayMode& y = b.timing;
  return a.pixel_khz == b.pixel_khz && x.hdisplay == y.hdisplay && x.hsync_start == y.hsync_start && x.hsync_end == y.hsync_end &&
         x.htotal == y.htotal && x.vdisplay == y.vdisplay && x.vsync_start == y.vsync_start && x.vsync_end == y.vsync_end &&
         x.vtotal == y.vtotal && x.hsync_negative == y.hsync_negative && x.vsync_negative == y.vsync_negative;
}

// Adds `mode` unless it is already there; false when `out` is full.
bool add_mode(const OutputMode& mode, ArrayView<OutputMode> out, uint32_t* count) {
  for (uint32_t i = 0; i < *count; ++i)
    if (same_mode(out[i], mode)) return true;
  if (*count >= out.size()) return false;
  out[(*count)++] = mode;
  return true;
}

// EDID 1.4: the first detailed timing is the preferred timing mode.
uint32_t finish(ArrayView<OutputMode> out, uint32_t count) {
  if (count != 0) out[0].preferred = true;
  return count;
}

}  // namespace

uint32_t mode_refresh_hz(uint32_t pixel_khz, uint32_t htotal, uint32_t vtotal) {
  const uint64_t frame = uint64_t{htotal} * vtotal;
  if (frame == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{pixel_khz} * 1000 + frame / 2) / frame);
}

bool decode_detailed_timing(ConstByteView d, OutputMode* out) {
  if (d.size() < kDetailedTimingBytes) [[unlikely]] return false;
  const uint32_t clock_10khz = uint32_t{d[0]} | uint32_t{d[1]} << 8;
  if (clock_10khz == 0) return false;   // a display descriptor (name, range limits, ...), not a timing
  const uint32_t hactive = d[2] | static_cast<uint32_t>(d[4] >> 4) << 8;
  const uint32_t hblank = d[3] | static_cast<uint32_t>(d[4] & 0xfu) << 8;
  const uint32_t vactive = d[5] | static_cast<uint32_t>(d[7] >> 4) << 8;
  const uint32_t vblank = d[6] | static_cast<uint32_t>(d[7] & 0xfu) << 8;
  const uint32_t hsync_offset = d[8] | static_cast<uint32_t>((d[11] >> 6) & 3u) << 8;
  const uint32_t hsync_width = d[9] | static_cast<uint32_t>((d[11] >> 4) & 3u) << 8;
  const uint32_t vsync_offset = (d[10] >> 4) | static_cast<uint32_t>((d[11] >> 2) & 3u) << 4;
  const uint32_t vsync_width = (d[10] & 0xfu) | static_cast<uint32_t>(d[11] & 3u) << 4;
  const uint8_t flags = d[17];
  if (flags & 0x80) return false;   // interlaced
  // The sync must start after the active area and end inside the blanking; an empty picture is no timing.
  if (hactive == 0 || vactive == 0 || hsync_width == 0 || vsync_width == 0) [[unlikely]] return false;
  if (hsync_offset + hsync_width > hblank || vsync_offset + vsync_width > vblank) [[unlikely]] return false;
  OutputMode mode;
  DisplayMode& t = mode.timing;
  t.hdisplay = hactive;
  t.hsync_start = hactive + hsync_offset;
  t.hsync_end = t.hsync_start + hsync_width;
  t.htotal = hactive + hblank;
  t.vdisplay = vactive;
  t.vsync_start = vactive + vsync_offset;
  t.vsync_end = t.vsync_start + vsync_width;
  t.vtotal = vactive + vblank;
  // Bits 4:3 = 11: digital separate sync, bit 2 vsync and bit 1 hsync positive. Every other sync type (analog or digital composite) has no
  // separate vsync polarity: both are taken as negative, the DMT default of such timings.
  const bool separate = (flags & 0x18) == 0x18;
  t.hsync_negative = !separate || (flags & 0x02) == 0;
  t.vsync_negative = !separate || (flags & 0x04) == 0;
  mode.pixel_khz = clock_10khz * 10;
  t.refresh_hz = mode_refresh_hz(mode.pixel_khz, t.htotal, t.vtotal);
  *out = mode;
  return true;
}

uint32_t edid_detailed_modes(ConstByteView edid, ArrayView<OutputMode> out) {
  uint32_t count = 0;
  ConstByteView base;
  if (!edid.try_subview(0, kEdidBlockBytes, &base)) [[unlikely]] return 0;
  for (uint32_t i = 0; i < kBaseDescriptorCount; ++i) {
    OutputMode mode;
    if (!decode_detailed_timing(base.subview(kBaseDescriptorFirst + i * kDetailedTimingBytes, kDetailedTimingBytes), &mode)) continue;
    if (!add_mode(mode, out, &count)) return finish(out, count);
  }
  const uint32_t extensions = base[kExtensionCountByte];
  for (uint32_t b = 1; b <= extensions; ++b) {
    ConstByteView block;
    if (!edid.try_subview(uint64_t{b} * kEdidBlockBytes, kEdidBlockBytes, &block)) break;   // blocks the caller did not read
    if (block[0] != kCtaExtensionTag) continue;
    // CTA-861 byte 2: where the detailed timings start (0: none; 4: no data blocks). They run up to byte 126 (127 is the checksum).
    const uint32_t first = block[2];
    if (first < 4) continue;
    for (uint32_t at = first; at + kDetailedTimingBytes <= kEdidBlockBytes - 1; at += kDetailedTimingBytes) {
      OutputMode mode;
      const ConstByteView descriptor = block.subview(at, kDetailedTimingBytes);
      if (descriptor[0] == 0 && descriptor[1] == 0) break;   // padding: no more timings in this block
      if (!decode_detailed_timing(descriptor, &mode)) continue;
      if (!add_mode(mode, out, &count)) return finish(out, count);
    }
  }
  return finish(out, count);
}

OutputMode dp_failsafe_mode() {
  OutputMode mode;
  mode.timing = DisplayMode{640, 656, 752, 800, 480, 490, 492, 525, 60, true, true};
  mode.pixel_khz = 25'175;
  return mode;
}

}  // namespace hardware::qcom_display
