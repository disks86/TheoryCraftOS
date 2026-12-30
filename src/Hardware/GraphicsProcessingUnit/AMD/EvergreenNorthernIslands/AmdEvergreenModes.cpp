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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenModes.hpp"

namespace hardware::amd_evergreen {
namespace {

constexpr uint8_t kEdidHeader[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

constexpr DisplayTiming dmt(uint32_t clock, uint16_t h, uint16_t hss, uint16_t hse, uint16_t ht, uint16_t v, uint16_t vss, uint16_t vse,
                            uint16_t vt, bool negative) {
  DisplayTiming t;
  t.clock_khz = clock;
  t.hdisplay = h, t.hsync_start = hss, t.hsync_end = hse, t.htotal = ht;
  t.vdisplay = v, t.vsync_start = vss, t.vsync_end = vse, t.vtotal = vt;
  t.nhsync = t.nvsync = negative;
  return t;
}

// VESA DMT 1.0: the progressive modes the established timings name, indexed by bit (byte 35 bit 7 = 0 .. byte 36 bit 0 = 15). A zero
// clock marks a bit without a progressive DMT mode.
constexpr DisplayTiming kEstablished[16] = {
    DisplayTiming(),                                              // 720x400 at 70 Hz (IBM VGA text: no DMT mode)
    DisplayTiming(),                                              // 720x400 at 88 Hz
    dmt(25175, 640, 656, 752, 800, 480, 490, 492, 525, true),     // 640x480 at 60 Hz
    DisplayTiming(),                                              // 640x480 at 67 Hz (Apple Mac II)
    dmt(31500, 640, 664, 704, 832, 480, 489, 492, 520, true),     // 640x480 at 72 Hz
    dmt(31500, 640, 656, 720, 840, 480, 481, 484, 500, true),     // 640x480 at 75 Hz
    dmt(36000, 800, 824, 896, 1024, 600, 601, 603, 625, false),   // 800x600 at 56 Hz
    dmt(40000, 800, 840, 968, 1056, 600, 601, 605, 628, false),   // 800x600 at 60 Hz
    dmt(50000, 800, 856, 976, 1040, 600, 637, 643, 666, false),   // 800x600 at 72 Hz
    dmt(49500, 800, 816, 896, 1056, 600, 601, 604, 625, false),   // 800x600 at 75 Hz
    DisplayTiming(),                                              // 832x624 at 75 Hz (Apple Mac II)
    DisplayTiming(),                                              // 1024x768 at 87 Hz interlaced
    dmt(65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, true),   // 1024x768 at 60 Hz
    dmt(75000, 1024, 1048, 1184, 1328, 768, 771, 777, 806, true),   // 1024x768 at 70 Hz
    dmt(78750, 1024, 1040, 1136, 1312, 768, 769, 772, 800, false),  // 1024x768 at 75 Hz
    dmt(135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, false),   // 1280x1024 at 75 Hz
};

constexpr DisplayTiming kFallback[3] = {kEstablished[2], kEstablished[7], kEstablished[12]};

// Appends `t` unless the list holds it already; false when the list is full.
bool add_unique(ArrayView<DisplayTiming> out, uint32_t* count, const DisplayTiming& t) {
  for (uint32_t i = 0; i < *count; ++i)
    if (out[i].same(t)) return true;
  if (*count >= out.size()) return false;
  out[(*count)++] = t;
  return true;
}

}  // namespace

uint32_t DisplayTiming::refresh_millihz() const {
  const uint64_t frame = uint64_t{htotal} * vtotal;
  if (frame == 0) return 0;
  return static_cast<uint32_t>((uint64_t{clock_khz} * 1000000u + frame / 2) / frame);
}

bool DisplayTiming::sane() const {
  const bool h = hdisplay != 0 && hdisplay < hsync_start && hsync_start < hsync_end && hsync_end <= htotal;
  const bool v = vdisplay != 0 && vdisplay < vsync_start && vsync_start < vsync_end && vsync_end <= vtotal;
  return clock_khz != 0 && h && v;
}

amd_radeon::AtomCrtcTiming DisplayTiming::crtc_timing() const {
  amd_radeon::AtomCrtcTiming t;
  t.hdisplay = hdisplay, t.hsync_start = hsync_start, t.hsync_end = hsync_end, t.htotal = htotal, t.hblank_end = htotal;
  t.vdisplay = vdisplay, t.vsync_start = vsync_start, t.vsync_end = vsync_end, t.vtotal = vtotal, t.vblank_end = vtotal;
  t.nhsync = nhsync, t.nvsync = nvsync;
  return t;
}

bool DisplayTiming::same(const DisplayTiming& o) const {
  return clock_khz == o.clock_khz && hdisplay == o.hdisplay && hsync_start == o.hsync_start && hsync_end == o.hsync_end &&
         htotal == o.htotal && vdisplay == o.vdisplay && vsync_start == o.vsync_start && vsync_end == o.vsync_end &&
         vtotal == o.vtotal && nhsync == o.nhsync && nvsync == o.nvsync;
}

bool edid_block_valid(ConstByteView block, bool base) {
  if (block.size() < edid::kBlockBytes) [[unlikely]] return false;
  if (base) {
    for (uint32_t i = 0; i < sizeof(kEdidHeader); ++i)
      if (block[i] != kEdidHeader[i]) [[unlikely]] return false;
  }
  uint32_t sum = 0;
  for (uint32_t i = 0; i < edid::kBlockBytes; ++i) sum += block[i];
  return (sum & 0xFF) == 0;
}

bool edid_dtd_timing(ConstByteView d, DisplayTiming* out) {
  if (d.size() < edid::kDtdBytes) [[unlikely]] return false;
  const uint32_t clock = uint32_t{d[0]} | (uint32_t{d[1]} << 8);   // 10 kHz units
  if (clock == 0) return false;                                     // a display descriptor
  const uint32_t flags = d[17];
  // Bit 7 interlaced; bits 6:5 and 0 stereo; bits 4:3 the sync type, 3 = digital separate (bit 2 V polarity, bit 1 H polarity),
  // 2 = digital composite (bit 1 H polarity, V serrated), 0 and 1 analog composite.
  const bool interlaced = (flags & 0x80) != 0;
  const bool stereo = (flags & 0x60) != 0;
  const uint32_t sync = (flags >> 3) & 3;
  if (interlaced || stereo || sync < 2) return false;
  const uint32_t hactive = d[2] | ((uint32_t{d[4]} & 0xF0) << 4), hblank = d[3] | ((uint32_t{d[4]} & 0x0F) << 8);
  const uint32_t vactive = d[5] | ((uint32_t{d[7]} & 0xF0) << 4), vblank = d[6] | ((uint32_t{d[7]} & 0x0F) << 8);
  const uint32_t hoffset = d[8] | ((uint32_t{d[11]} & 0xC0) << 2), hwidth = d[9] | ((uint32_t{d[11]} & 0x30) << 4);
  const uint32_t voffset = (d[10] >> 4) | ((uint32_t{d[11]} & 0x0C) << 2), vwidth = (d[10] & 0x0F) | ((uint32_t{d[11]} & 0x03) << 4);
  // Every field is at most 12 bits, so the sums fit 16 bits.
  DisplayTiming t;
  t.clock_khz = clock * 10;
  t.hdisplay = static_cast<uint16_t>(hactive);
  t.hsync_start = static_cast<uint16_t>(hactive + hoffset);
  t.hsync_end = static_cast<uint16_t>(hactive + hoffset + hwidth);
  t.htotal = static_cast<uint16_t>(hactive + hblank);
  t.vdisplay = static_cast<uint16_t>(vactive);
  t.vsync_start = static_cast<uint16_t>(vactive + voffset);
  t.vsync_end = static_cast<uint16_t>(vactive + voffset + vwidth);
  t.vtotal = static_cast<uint16_t>(vactive + vblank);
  t.nhsync = (flags & 0x02) == 0;
  t.nvsync = sync == 3 ? (flags & 0x04) == 0 : false;
  if (!t.sane()) [[unlikely]] return false;
  *out = t;
  return true;
}

uint32_t edid_timings(ConstByteView edid, ArrayView<DisplayTiming> out) {
  if (!edid_block_valid(edid, true)) [[unlikely]] return 0;
  uint32_t count = 0;
  bool first = true;
  for (uint32_t i = 0; i < edid::kBaseDtdCount; ++i) {
    DisplayTiming t;
    if (!edid_dtd_timing(edid.subview(edid::kBaseDtdOffset + i * edid::kDtdBytes, edid::kDtdBytes), &t)) continue;
    t.preferred = first;   // E-EDID 1.3 and later: the first DTD is the preferred timing
    first = false;
    if (!add_unique(out, &count, t)) return count;
  }
  const uint32_t extensions = edid[edid::kExtensionCountOffset];
  for (uint32_t e = 1; e <= extensions && e < edid::kMaxBlocks; ++e) {
    if (edid.size() / edid::kBlockBytes <= e) break;   // the extension was not read
    const ConstByteView block = edid.subview(e * edid::kBlockBytes, edid::kBlockBytes);
    if (block[0] != edid::kCtaTag || !edid_block_valid(block, false)) continue;
    const uint32_t start = block[2];
    // CTA-861 7.5: d = 0 no descriptors; otherwise they run from byte d to the padding before the checksum (byte 127).
    if (start < 4) continue;
    for (uint32_t at = start; at + edid::kDtdBytes <= edid::kBlockBytes - 1; at += edid::kDtdBytes) {
      const ConstByteView dtd = block.subview(at, edid::kDtdBytes);
      if (dtd[0] == 0 && dtd[1] == 0) break;   // the padding
      DisplayTiming t;
      if (!edid_dtd_timing(dtd, &t)) continue;
      if (!add_unique(out, &count, t)) return count;
    }
  }
  const uint32_t established = (uint32_t{edid[edid::kEstablishedOffset]} << 8) | edid[edid::kEstablishedOffset + 1];
  for (uint32_t bit = 0; bit < 16; ++bit) {
    DisplayTiming t;
    if ((established & (0x8000u >> bit)) == 0 || !established_timing(bit, &t)) continue;
    if (!add_unique(out, &count, t)) return count;
  }
  return count;
}

bool edid_sink_facts(ConstByteView edid, EdidSinkFacts* out) {
  if (!edid_block_valid(edid, true)) [[unlikely]] return false;
  EdidSinkFacts f;
  const uint32_t input = edid[20];
  f.digital = (input & 0x80) != 0;
  const uint32_t version = edid[18], revision = edid[19];
  // EDID 1.4 digital input: bits 6:4 the colour depth, 1 = 6 bits .. 6 = 16 bits (0 undefined, 7 reserved).
  const uint32_t depth = (input >> 4) & 7;
  if (f.digital && version == 1 && revision >= 4 && depth >= 1 && depth <= 6) f.bpc = 4 + 2 * depth;
  const uint32_t extensions = edid[edid::kExtensionCountOffset];
  for (uint32_t e = 1; e <= extensions && e < edid::kMaxBlocks; ++e) {
    if (edid.size() / edid::kBlockBytes <= e) break;
    const ConstByteView block = edid.subview(e * edid::kBlockBytes, edid::kBlockBytes);
    if (block[0] != edid::kCtaTag || !edid_block_valid(block, false)) continue;
    if (block[1] >= 2 && (block[3] & 0x40) != 0) f.audio = true;   // basic audio (revision 2 and later)
    // The data block collection runs from byte 4 to the first DTD (byte 2); 0 or a value below 4 means none.
    const uint32_t end = block[2] >= 4 && block[2] <= edid::kBlockBytes - 1 ? block[2] : 4;
    for (uint32_t at = 4; at < end;) {
      const uint32_t tag = block[at] >> 5, length = block[at] & 0x1F;
      if (at + 1 + length > end) break;   // a block that runs past the collection ends it
      const ConstByteView payload = block.subview(at + 1, length);
      if (tag == 1 && length >= 3) f.audio = true;   // an audio data block with a short audio descriptor
      if (tag == 3 && length >= 3 && payload[0] == 0x03 && payload[1] == 0x0C && payload[2] == 0x00) {
        f.hdmi = true;
        if (length >= 6) f.deep_colour_30 = (payload[5] & 0x10) != 0;
        if (length >= 7) f.max_tmds_khz = uint32_t{payload[6]} * 5000;
      }
      at += 1 + length;
    }
  }
  *out = f;
  return true;
}

bool established_timing(uint32_t bit, DisplayTiming* out) {
  if (bit >= 16 || kEstablished[bit].clock_khz == 0) return false;
  *out = kEstablished[bit];
  return true;
}

ArrayView<const DisplayTiming> fallback_timings() { return ArrayView<const DisplayTiming>(kFallback, 3); }

DisplayTiming timing_of(const amd_atom::AtomMode& m) {
  DisplayTiming t;
  if (m.interlace || m.doublescan) return t;   // not a progressive mode: left empty (not sane)
  t.clock_khz = m.clock_khz;
  t.hdisplay = m.hdisplay, t.hsync_start = m.hsync_start, t.hsync_end = m.hsync_end, t.htotal = m.htotal;
  t.vdisplay = m.vdisplay, t.vsync_start = m.vsync_start, t.vsync_end = m.vsync_end, t.vtotal = m.vtotal;
  t.nhsync = m.nhsync, t.nvsync = m.nvsync;
  t.preferred = true;
  return t;
}

}  // namespace hardware::amd_evergreen
