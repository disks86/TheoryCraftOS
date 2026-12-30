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
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTimingFormula.hpp"

namespace hardware::amd_evergreen {
namespace {

constexpr uint8_t kEdidHeader[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

constexpr DisplayTiming dmt(uint32_t clock, uint16_t h, uint16_t hss, uint16_t hse, uint16_t ht, uint16_t v, uint16_t vss, uint16_t vse,
                            uint16_t vt, bool nhsync, bool nvsync) {
  DisplayTiming t;
  t.clock_khz = clock;
  t.hdisplay = h, t.hsync_start = hss, t.hsync_end = hse, t.htotal = ht;
  t.vdisplay = v, t.vsync_start = vss, t.vsync_end = vse, t.vtotal = vt;
  t.nhsync = nhsync, t.nvsync = nvsync;
  return t;
}

struct DmtMode {
  uint8_t refresh_hz;
  DisplayTiming timing;
};

// VESA DMT 1.0 revision 13: the progressive modes it defines by their own timings (not by CVT), with their nominal rates. The DMT
// modes defined by CVT are kDmtCvt below; the reduced-blanking variants (other than 1600x900, whose only DMT form is reduced) are not
// listed, since a standard timing names the standard form.
constexpr DmtMode kDmt[] = {
    {60, dmt(25175, 640, 656, 752, 800, 480, 490, 492, 525, true, true)},             //  0
    {72, dmt(31500, 640, 664, 704, 832, 480, 489, 492, 520, true, true)},             //  1
    {75, dmt(31500, 640, 656, 720, 840, 480, 481, 484, 500, true, true)},             //  2
    {85, dmt(36000, 640, 696, 752, 832, 480, 481, 484, 509, true, true)},             //  3
    {56, dmt(36000, 800, 824, 896, 1024, 600, 601, 603, 625, false, false)},          //  4
    {60, dmt(40000, 800, 840, 968, 1056, 600, 601, 605, 628, false, false)},          //  5
    {72, dmt(50000, 800, 856, 976, 1040, 600, 637, 643, 666, false, false)},          //  6
    {75, dmt(49500, 800, 816, 896, 1056, 600, 601, 604, 625, false, false)},          //  7
    {85, dmt(56250, 800, 832, 896, 1048, 600, 601, 604, 631, false, false)},          //  8
    {60, dmt(65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, true, true)},         //  9
    {70, dmt(75000, 1024, 1048, 1184, 1328, 768, 771, 777, 806, true, true)},         // 10
    {75, dmt(78750, 1024, 1040, 1136, 1312, 768, 769, 772, 800, false, false)},       // 11
    {85, dmt(94500, 1024, 1072, 1168, 1376, 768, 769, 772, 808, false, false)},       // 12
    {75, dmt(108000, 1152, 1216, 1344, 1600, 864, 865, 868, 900, false, false)},      // 13
    {60, dmt(74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, false, false)},       // 14
    {60, dmt(108000, 1280, 1376, 1488, 1800, 960, 961, 964, 1000, false, false)},     // 15
    {85, dmt(148500, 1280, 1344, 1504, 1728, 960, 961, 964, 1011, false, false)},     // 16
    {60, dmt(108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, false, false)},  // 17
    {75, dmt(135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, false, false)},  // 18
    {85, dmt(157500, 1280, 1344, 1504, 1728, 1024, 1025, 1028, 1072, false, false)},  // 19
    {60, dmt(85500, 1360, 1424, 1536, 1792, 768, 771, 777, 795, false, false)},       // 20
    {60, dmt(108000, 1600, 1624, 1704, 1800, 900, 901, 904, 1000, false, false)},     // 21 (reduced blanking)
    {60, dmt(162000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, false, false)},  // 22
    {65, dmt(175500, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, false, false)},  // 23
    {70, dmt(189000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, false, false)},  // 24
    {75, dmt(202500, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, false, false)},  // 25
    {85, dmt(229500, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, false, false)},  // 26
    {60, dmt(204750, 1792, 1920, 2120, 2448, 1344, 1345, 1348, 1394, true, false)},   // 27
    {75, dmt(261000, 1792, 1888, 2104, 2456, 1344, 1345, 1348, 1417, true, false)},   // 28
    {60, dmt(218250, 1856, 1952, 2176, 2528, 1392, 1393, 1396, 1439, true, false)},   // 29
    {75, dmt(288000, 1856, 1984, 2208, 2560, 1392, 1393, 1396, 1500, true, false)},   // 30
    {60, dmt(148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false)},  // 31
    {60, dmt(234000, 1920, 2048, 2256, 2600, 1440, 1441, 1444, 1500, true, false)},   // 32
    {75, dmt(297000, 1920, 2064, 2288, 2640, 1440, 1441, 1444, 1500, true, false)},   // 33
};

// The DMT modes DMT defines as the CVT standard-blanking timing, at 60, 75 and 85 Hz.
struct DmtCvtSize {
  uint16_t width, height;
  CvtAspect aspect;
};
constexpr DmtCvtSize kDmtCvt[] = {
    {1280, 768, CvtAspect::R15x9},  {1280, 800, CvtAspect::R16x10},  {1400, 1050, CvtAspect::R4x3},  {1440, 900, CvtAspect::R16x10},
    {1680, 1050, CvtAspect::R16x10}, {1920, 1200, CvtAspect::R16x10}, {2560, 1600, CvtAspect::R16x10},
};
constexpr uint8_t kDmtCvtRates[] = {60, 75, 85};

// The established timing bits (byte 35 bit 7 = 0 .. byte 36 bit 0 = 15) as indices into kDmt; -1 marks a bit without a progressive
// DMT mode (720x400 at 70 and 88 Hz, IBM VGA text; 640x480 at 67 Hz and 832x624 at 75 Hz, Apple Mac II; 1024x768 at 87 Hz
// interlaced).
constexpr int8_t kEstablished[16] = {-1, -1, 0, -1, 1, 2, 4, 5, 6, 7, -1, -1, 9, 10, 11, 18};

constexpr uint32_t kFallback[3] = {0, 5, 9};   // 640x480, 800x600 and 1024x768 at 60 Hz
constexpr DisplayTiming kFallbackTimings[3] = {kDmt[kFallback[0]].timing, kDmt[kFallback[1]].timing, kDmt[kFallback[2]].timing};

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
  const EdidFormulaRules rules = edid_formula_rules(edid);
  for (uint32_t i = 0; i < edid::kStandardCount; ++i) {
    DisplayTiming t;
    const uint32_t at = edid::kStandardOffset + 2 * i;
    if (!edid_standard_timing(edid[at], edid[at + 1], rules, &t)) continue;
    if (!add_unique(out, &count, t)) return count;
  }
  // The display descriptors of the base block (bytes 0-2 zero, byte 3 the tag): standard timing identifiers, then CVT 3-byte codes
  // (byte 5 the CVT version, 1).
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t slot = 0; slot < edid::kBaseDtdCount; ++slot) {
      const ConstByteView d = edid.subview(edid::kBaseDtdOffset + slot * edid::kDtdBytes, edid::kDtdBytes);
      if (d[0] != 0 || d[1] != 0 || d[2] != 0) continue;
      if (pass == 0 && d[3] == edid::kTagStandardTimings) {
        for (uint32_t i = 0; i < edid::kDescriptorStandardCount; ++i) {
          DisplayTiming t;
          if (!edid_standard_timing(d[5 + 2 * i], d[6 + 2 * i], rules, &t)) continue;
          if (!add_unique(out, &count, t)) return count;
        }
      } else if (pass == 1 && d[3] == edid::kTagCvtCodes && d[5] == 1) {
        for (uint32_t i = 0; i < edid::kDescriptorCvtCount; ++i) {
          DisplayTiming modes[5];
          const uint32_t n = edid_cvt_code_timings(d.subview(6 + 3 * i, 3), ArrayView<DisplayTiming>(modes, 5));
          for (uint32_t m = 0; m < n; ++m)
            if (!add_unique(out, &count, modes[m])) return count;
        }
      }
    }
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
  if (bit >= 16 || kEstablished[bit] < 0) return false;
  *out = kDmt[kEstablished[bit]].timing;
  return true;
}

ArrayView<const DisplayTiming> fallback_timings() { return ArrayView<const DisplayTiming>(kFallbackTimings, 3); }

bool dmt_timing(uint32_t width, uint32_t height, uint32_t refresh_hz, DisplayTiming* out) {
  for (const DmtMode& m : kDmt) {
    if (m.timing.hdisplay == width && m.timing.vdisplay == height && m.refresh_hz == refresh_hz) {
      *out = m.timing;
      return true;
    }
  }
  for (const DmtCvtSize& c : kDmtCvt) {
    if (c.width != width || c.height != height) continue;
    for (uint8_t rate : kDmtCvtRates)
      if (rate == refresh_hz) return cvt_timing(width, height, refresh_hz, c.aspect, CvtBlanking::Standard, out);
  }
  return false;
}

EdidFormulaRules edid_formula_rules(ConstByteView base) {
  EdidFormulaRules r;
  if (base.size() < edid::kBlockBytes || base[18] != 1) [[unlikely]] return r;
  r.revision = base[19];
  r.gtf = r.revision < 4 && (base[edid::kFeatureOffset] & 1) != 0;
  for (uint32_t i = 0; i < edid::kBaseDtdCount; ++i) {
    const ConstByteView d = base.subview(edid::kBaseDtdOffset + i * edid::kDtdBytes, edid::kDtdBytes);
    // A display descriptor: bytes 0-2 zero, byte 3 the tag. A range-limits descriptor with byte 10 = 0x02 carries the secondary curve:
    // byte 12 the start frequency / 2 kHz, 13 C x 2, 14-15 M, 16 K, 17 J x 2.
    if (d[0] != 0 || d[1] != 0 || d[2] != 0 || d[3] != edid::kTagRangeLimits || d[10] != 0x02) continue;
    r.secondary_gtf = true;
    r.secondary_start_hz = uint32_t{d[12]} * 2000;
    r.secondary.c_x2 = d[13];
    r.secondary.m = static_cast<uint16_t>(d[14] | (uint32_t{d[15]} << 8));
    r.secondary.k = d[16];
    r.secondary.j_x2 = d[17];
    break;
  }
  return r;
}

bool edid_standard_timing(uint8_t byte0, uint8_t byte1, const EdidFormulaRules& rules, DisplayTiming* out) {
  const uint32_t code = (uint32_t{byte0} << 8) | byte1;
  if (code == 0x0101 || code == 0x0000 || code == 0x2020 || byte0 == 0) return false;   // unused
  const uint32_t width = (uint32_t{byte0} + 31) * 8;
  const uint32_t rate = (byte1 & 0x3Fu) + 60;
  uint32_t height = 0;
  CvtAspect aspect = CvtAspect::Other;
  switch (byte1 >> 6) {
    case 0:
      if (rules.revision >= 3) {
        height = width * 10 / 16, aspect = CvtAspect::R16x10;
      } else {
        height = width;   // 1:1 before EDID 1.3
      }
      break;
    case 1: height = width * 3 / 4, aspect = CvtAspect::R4x3; break;
    case 2: height = width * 4 / 5, aspect = CvtAspect::R5x4; break;
    default: height = width * 9 / 16, aspect = CvtAspect::R16x9; break;
  }
  if (dmt_timing(width, height, rate, out)) return true;
  if (rules.revision >= 4) return cvt_timing(width, height, rate, aspect, CvtBlanking::Standard, out);
  if (!rules.gtf) return false;
  const bool secondary = rules.secondary_gtf && gtf_line_rate_hz(height, rate) >= rules.secondary_start_hz;
  return gtf_timing(width, height, rate, secondary ? rules.secondary : GtfParameters(), out);
}

uint32_t edid_cvt_code_timings(ConstByteView code, ArrayView<DisplayTiming> out) {
  if (code.size() < 3) [[unlikely]] return 0;
  if (code[0] == 0 && code[1] == 0 && code[2] == 0) return 0;          // unused
  if ((code[1] & 0x03) != 0 || (code[2] & 0x80) != 0) [[unlikely]] return 0;   // reserved bits
  const uint32_t height = ((uint32_t{code[0]} | ((uint32_t{code[1]} & 0xF0) << 4)) + 1) * 2;
  uint32_t width = 0;
  CvtAspect aspect = CvtAspect::R4x3;
  switch ((code[1] >> 2) & 3) {
    case 0: width = height * 4 / 3; break;
    case 1: width = height * 16 / 9, aspect = CvtAspect::R16x9; break;
    case 2: width = height * 16 / 10, aspect = CvtAspect::R16x10; break;
    default: width = height * 15 / 9, aspect = CvtAspect::R15x9; break;
  }
  struct Rate {
    uint8_t bit, hz;
    CvtBlanking blanking;
  };
  constexpr Rate kRates[] = {{0x10, 50, CvtBlanking::Standard}, {0x08, 60, CvtBlanking::Standard}, {0x04, 75, CvtBlanking::Standard},
                             {0x02, 85, CvtBlanking::Standard}, {0x01, 60, CvtBlanking::Reduced}};
  uint32_t count = 0;
  for (const Rate& r : kRates) {
    if ((code[2] & r.bit) == 0 || count >= out.size()) continue;
    DisplayTiming t;
    if (cvt_timing(width, height, r.hz, aspect, r.blanking, &t)) out[count++] = t;
  }
  return count;
}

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
