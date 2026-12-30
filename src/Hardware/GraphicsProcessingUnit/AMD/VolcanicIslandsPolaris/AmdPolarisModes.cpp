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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisModes.hpp"

namespace hardware::amd_polaris {
namespace {

// E-EDID 1.4: the descriptor slots of the base block, the established timings, the extension count; CTA-861: the extension tag and the
// offset of its detailed timing descriptors.
constexpr uint32_t kBaseDescriptorOffset = 54;
constexpr uint32_t kBaseDescriptors = 4;
constexpr uint32_t kEstablishedTimings1 = 35;
constexpr uint32_t kEstablishedTimings2 = 36;
constexpr uint32_t kExtensionCount = 126;
constexpr uint8_t kCtaExtensionTag = 0x02;
constexpr uint32_t kCtaDescriptorOffset = 2;
constexpr uint32_t kChecksumByte = kEdidBlockBytes - 1;
constexpr uint8_t kEdidHeader[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

// Byte 17 of a descriptor.
constexpr uint8_t kFlagInterlaced = 0x80;
constexpr uint8_t kFlagStereoMask = 0x61;          // bits 6:5 and 0
constexpr uint8_t kFlagSyncMask = 0x18;            // bits 4:3
constexpr uint8_t kFlagDigitalSeparate = 0x18;
constexpr uint8_t kFlagVsyncPositive = 0x04;
constexpr uint8_t kFlagHsyncPositive = 0x02;

// Established timing bits (byte 35 bit 5: 640x480 at 60 Hz, bit 0: 800x600 at 60 Hz; byte 36 bit 3: 1024x768 at 60 Hz).
struct Established {
  uint32_t byte;
  uint8_t bit;
  DmtMode mode;
};
constexpr Established kEstablished[] = {
    {kEstablishedTimings1, 5, DmtMode::Vga640x480At60},
    {kEstablishedTimings1, 0, DmtMode::Svga800x600At60},
    {kEstablishedTimings2, 3, DmtMode::Xga1024x768At60},
};

// VESA DMT: pixel clock, horizontal active / front porch / sync / total, vertical the same, the sync polarities.
struct Dmt {
  uint32_t clock_khz;
  uint16_t h_active, h_front, h_sync, h_total;
  uint16_t v_active, v_front, v_sync, v_total;
  bool h_negative, v_negative;
};
constexpr Dmt kDmt[kDmtModeCount] = {
    {25175, 640, 16, 96, 800, 480, 10, 2, 525, true, true},
    {40000, 800, 40, 128, 1056, 600, 1, 4, 628, false, false},
    {65000, 1024, 24, 136, 1344, 768, 3, 6, 806, true, true},
};

bool same_size(const DisplayOutputMode& a, const DisplayOutputMode& b) {
  return a.timing.h_active == b.timing.h_active && a.timing.v_active == b.timing.v_active;
}

// Appends `mode` unless its size is listed; false when `out` is full.
bool add(const DisplayOutputMode& mode, ArrayView<DisplayOutputMode> out, uint32_t* count) {
  for (uint32_t i = 0; i < *count; ++i) {
    if (same_size(out[i], mode)) return true;
  }
  if (*count >= out.size()) return false;
  out[*count] = mode;
  ++*count;
  return true;
}

bool is_edid_header(ConstByteView block) {
  for (uint32_t i = 0; i < sizeof(kEdidHeader); ++i) {
    if (block[i] != kEdidHeader[i]) return false;
  }
  return true;
}

}  // namespace

bool edid_descriptor_mode(ConstByteView d, DisplayOutputMode* out) {
  if (d.size() < kEdidDescriptorBytes || out == nullptr) [[unlikely]] return false;
  const uint32_t clock_10khz = d[0] | (uint32_t{d[1]} << 8);
  if (clock_10khz == 0) return false;   // a display descriptor (name, range limits, ...), not a timing
  const uint8_t flags = d[17];
  if ((flags & kFlagInterlaced) != 0 || (flags & kFlagStereoMask) != 0 || (flags & kFlagSyncMask) != kFlagDigitalSeparate) return false;
  const uint32_t h_active = d[2] | (static_cast<uint32_t>(d[4] >> 4) << 8);
  const uint32_t h_blank = d[3] | (static_cast<uint32_t>(d[4] & 0xFu) << 8);
  const uint32_t v_active = d[5] | (static_cast<uint32_t>(d[7] >> 4) << 8);
  const uint32_t v_blank = d[6] | (static_cast<uint32_t>(d[7] & 0xFu) << 8);
  const uint32_t h_front = d[8] | (static_cast<uint32_t>((d[11] >> 6) & 3u) << 8);
  const uint32_t h_sync = d[9] | (static_cast<uint32_t>((d[11] >> 4) & 3u) << 8);
  const uint32_t v_front = (d[10] >> 4) | (static_cast<uint32_t>((d[11] >> 2) & 3u) << 4);
  const uint32_t v_sync = (d[10] & 0xFu) | (static_cast<uint32_t>(d[11] & 3u) << 4);
  // (Every field is at most 12 bits: the sums below cannot wrap.)
  if ((h_active == 0) | (v_active == 0) | (h_sync == 0) | (v_sync == 0)) [[unlikely]] return false;
  if ((h_front + h_sync > h_blank) | (v_front + v_sync > v_blank)) [[unlikely]] return false;
  DisplayOutputMode m;
  m.pixel_clock_khz = clock_10khz * 10;
  m.timing.h_active = h_active;
  m.timing.h_total = h_active + h_blank;
  m.timing.h_front_porch = h_front;
  m.timing.h_sync_width = h_sync;
  m.timing.v_active = v_active;
  m.timing.v_total = v_active + v_blank;
  m.timing.v_front_porch = v_front;
  m.timing.v_sync_width = v_sync;
  m.timing.h_sync_negative = (flags & kFlagHsyncPositive) == 0;
  m.timing.v_sync_negative = (flags & kFlagVsyncPositive) == 0;
  *out = m;
  return true;
}

uint32_t mode_refresh_millihz(const DisplayOutputMode& mode) {
  const uint64_t pixels = uint64_t{mode.timing.h_total} * mode.timing.v_total;
  if (pixels == 0) [[unlikely]] return 0;
  // Rounded to the nearest; kHz x 10^6 / pixels per frame = millihertz.
  return static_cast<uint32_t>((uint64_t{mode.pixel_clock_khz} * 1000000u + pixels / 2) / pixels);
}

DisplayOutputMode dmt_mode(DmtMode mode) {
  const Dmt& t = kDmt[static_cast<uint32_t>(mode) < kDmtModeCount ? static_cast<uint32_t>(mode) : 0];
  DisplayOutputMode m;
  m.pixel_clock_khz = t.clock_khz;
  m.timing.h_active = t.h_active;
  m.timing.h_front_porch = t.h_front;
  m.timing.h_sync_width = t.h_sync;
  m.timing.h_total = t.h_total;
  m.timing.v_active = t.v_active;
  m.timing.v_front_porch = t.v_front;
  m.timing.v_sync_width = t.v_sync;
  m.timing.v_total = t.v_total;
  m.timing.h_sync_negative = t.h_negative;
  m.timing.v_sync_negative = t.v_negative;
  return m;
}

uint32_t edid_modes(ConstByteView edid, ArrayView<DisplayOutputMode> out, bool* preferred) {
  if (preferred != nullptr) *preferred = false;
  uint32_t count = 0;
  ConstByteView base;
  if (!edid.try_subview(0, kEdidBlockBytes, &base) || !is_edid_header(base)) [[unlikely]] return 0;
  for (uint32_t slot = 0; slot < kBaseDescriptors; ++slot) {
    DisplayOutputMode m;
    if (!edid_descriptor_mode(base.subview(kBaseDescriptorOffset + slot * kEdidDescriptorBytes, kEdidDescriptorBytes), &m)) continue;
    if (slot == 0 && count == 0 && out.size() > 0 && preferred != nullptr) *preferred = true;
    if (!add(m, out, &count)) return count;
  }
  // The CTA-861 extensions that are present in full (a block cut short is skipped).
  const uint32_t extensions = base[kExtensionCount];
  for (uint32_t b = 1; b <= extensions; ++b) {
    ConstByteView block;
    if (!edid.try_subview(uint64_t{b} * kEdidBlockBytes, kEdidBlockBytes, &block)) break;
    if (block[0] != kCtaExtensionTag) continue;
    const uint32_t start = block[kCtaDescriptorOffset];
    if (start < 4) continue;   // 0: no descriptors (and the header bytes are not descriptors)
    for (uint32_t at = start; at <= kChecksumByte - kEdidDescriptorBytes; at += kEdidDescriptorBytes) {
      const ConstByteView d = block.subview(at, kEdidDescriptorBytes);
      if (d[0] == 0 && d[1] == 0) break;   // the padding after the last descriptor
      DisplayOutputMode m;
      if (!edid_descriptor_mode(d, &m)) continue;
      if (!add(m, out, &count)) return count;
    }
  }
  for (const Established& e : kEstablished) {
    if ((base[e.byte] & (1u << e.bit)) == 0) continue;
    if (!add(dmt_mode(e.mode), out, &count)) return count;
  }
  return count;
}

}  // namespace hardware::amd_polaris
