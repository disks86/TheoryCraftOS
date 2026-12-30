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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8JpegDecoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_gen8 {

namespace {

// ---------------------------------------------------------------- T.81 K.3: the tables of a file without DHT
// Code counts of lengths 1 to 16, then the values.
constexpr uint8_t kDcLumaBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr uint8_t kDcChromaBits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
constexpr uint8_t kDcValues[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr uint8_t kAcLumaBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D};
constexpr uint8_t kAcLumaValues[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
    0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
    0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};
constexpr uint8_t kAcChromaBits[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
constexpr uint8_t kAcChromaValues[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
    0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};

constexpr uint32_t kMaxPixels = IntelGen8VideoDevice::kMaxWidthMbs * 16;   // the device's limit (4096) in both directions
constexpr uint32_t kOffsetLimit = 1u << 29;                               // MFD_JPEG_BSD_OBJECT DW2 28:0

// A Huffman table as a DHT segment defines it.
struct Table {
  bool defined = false;
  uint8_t bits[16] = {};
  uint8_t values[256] = {};
  uint32_t count = 0;
};
struct Quant {
  bool defined = false, wide = false;   // 16-bit entries (Pq = 1)
  uint8_t zigzag[64] = {};
};

void set_table(Table& t, const uint8_t (&bits)[16], ConstByteView values) {
  t.defined = true;
  t.count = static_cast<uint32_t>(values.size());
  for (uint32_t i = 0; i < 16; ++i) t.bits[i] = bits[i];
  for (uint32_t i = 0; i < t.count; ++i) t.values[i] = values[i];
}

uint32_t be16(ConstByteView d, uint64_t at) { return (uint32_t{d[at]} << 8) | d[at + 1]; }

constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
constexpr uint32_t align_up(uint32_t a, uint32_t b) { return (a + b - 1) / b * b; }

struct Parser {
  Table dc[4], ac[4];
  Quant quant[4];
  bool frame = false, sequential = false;
  uint32_t restart = 0;
  uint32_t hmax = 1, vmax = 1;
  bool coded[3] = {false, false, false};
  bool huffman_set[2] = {false, false};
  Gen8JpegStream* out = nullptr;
  Gen8JpegVerdict verdict = Gen8JpegVerdict::Engine;

  void cpu() {
    if (verdict == Gen8JpegVerdict::Engine) verdict = Gen8JpegVerdict::Cpu;
  }

  // B.2.4.2. False: the segment is malformed.
  bool parse_dht(ConstByteView s) {
    uint64_t at = 0;
    while (at < s.size()) {
      if (s.size() - at < 17) [[unlikely]] return false;
      const uint32_t tc = s[at] >> 4, th = s[at] & 15;
      if (tc > 1 || th > 3) [[unlikely]] return false;
      uint8_t bits[16];
      uint32_t total = 0;
      for (uint32_t i = 0; i < 16; ++i) {
        bits[i] = s[at + 1 + i];
        total += bits[i];
      }
      at += 17;
      if (total > 256 || s.size() - at < total) [[unlikely]] return false;
      set_table(tc == 0 ? dc[th] : ac[th], bits, s.subview(at, total));
      at += total;
    }
    return true;
  }

  // B.2.4.1.
  bool parse_dqt(ConstByteView s) {
    uint64_t at = 0;
    while (at < s.size()) {
      const uint32_t pq = s[at] >> 4, tq = s[at] & 15;
      if (pq > 1 || tq > 3) [[unlikely]] return false;
      const uint64_t bytes = pq == 0 ? 64 : 128;
      if (s.size() - at - 1 < bytes) [[unlikely]] return false;
      Quant& q = quant[tq];
      q.defined = true;
      q.wide = pq == 1;
      // A 16-bit table's entries are kept only as "wide": the engine's MFX_QM_STATE carries bytes, so such a table goes to the CPU.
      for (uint32_t i = 0; i < 64; ++i) q.zigzag[i] = pq == 0 ? s[at + 1 + i] : 0;
      at += 1 + bytes;
    }
    return true;
  }

  // B.2.2.
  bool parse_sof(uint32_t marker, ConstByteView s) {
    if (frame) [[unlikely]] return false;   // one frame per file (no hierarchical mode)
    frame = true;
    if (s.size() < 6) [[unlikely]] return false;
    const uint32_t precision = s[0], height = be16(s, 1), width = be16(s, 3), count = s[5];
    if (width == 0 || count == 0 || count > 4 || s.size() != 6 + 3 * uint64_t{count}) [[unlikely]] return false;
    // SOF0 baseline and SOF1 extended sequential, both Huffman coded; the others (progressive, lossless, hierarchical, arithmetic) are
    // the CPU decoder's.
    sequential = marker == 0xC0 || marker == 0xC1;
    if (!sequential || precision != 8 || height == 0 || (count != 1 && count != 3)) cpu();
    if (width > kMaxPixels || height > kMaxPixels) cpu();
    out->width = width;
    out->height = height;
    out->component_count = count < 3 ? count : 3;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t h = s[6 + 3 * i + 1] >> 4, v = s[6 + 3 * i + 1] & 15, tq = s[6 + 3 * i + 2];
      if (h < 1 || h > 4 || v < 1 || v > 4 || tq > 3) [[unlikely]] return false;
      for (uint32_t j = 0; j < i && j < 3; ++j)
        if (out->components[j].id == s[6 + 3 * i]) [[unlikely]] return false;
      if (i < 3) out->components[i] = Gen8JpegComponent{s[6 + 3 * i], static_cast<uint8_t>(h), static_cast<uint8_t>(v), static_cast<uint8_t>(tq)};
      hmax = h > hmax ? h : hmax;
      vmax = v > vmax ? v : vmax;
    }
    if (verdict == Gen8JpegVerdict::Engine) choose_format();
    return true;
  }

  // The engine's input format from the sampling factors, and the picture's size in blocks (the MCU grid of the format).
  void choose_format() {
    Gen8JpegStream& o = *out;
    if (o.component_count == 1) {
      o.format = Gen8JpegInputFormat::Yuv400;
    } else {
      const Gen8JpegComponent &y = o.components[0], &cb = o.components[1], &cr = o.components[2];
      if (cb.h != cr.h || cb.v != cr.v) return cpu();
      struct Row {
        uint8_t yh, yv, ch, cv;
        Gen8JpegInputFormat format;
      };
      static constexpr Row kRows[] = {
          {2, 2, 1, 1, Gen8JpegInputFormat::Yuv420},    {2, 1, 1, 1, Gen8JpegInputFormat::Yuv422H2Y}, {1, 1, 1, 1, Gen8JpegInputFormat::Yuv444},
          {4, 1, 1, 1, Gen8JpegInputFormat::Yuv411},    {1, 2, 1, 1, Gen8JpegInputFormat::Yuv422V2Y}, {2, 2, 1, 2, Gen8JpegInputFormat::Yuv422H4Y},
          {2, 2, 2, 1, Gen8JpegInputFormat::Yuv422V4Y},
      };
      bool found = false;
      for (const Row& r : kRows) {
        if (r.yh != y.h || r.yv != y.v || r.ch != cb.h || r.cv != cb.v) continue;
        o.format = r.format;
        found = true;
        break;
      }
      if (!found) return cpu();
    }
    uint32_t wb = 0, hb = 0;
    switch (o.format) {
      case Gen8JpegInputFormat::Yuv400:
      case Gen8JpegInputFormat::Yuv444:
      case Gen8JpegInputFormat::Yuv422V2Y:
        wb = ceil_div(o.width, 8);
        hb = ceil_div(o.height, 8);
        break;
      case Gen8JpegInputFormat::Yuv411:
        wb = ceil_div(o.width, 32) * 4;
        hb = ceil_div(o.height, 32) * 4;
        break;
      default:
        wb = ceil_div(o.width, 16) * 2;
        hb = ceil_div(o.height, 16) * 2;
        break;
    }
    o.picture = Gen8JpegPicture{};
    o.picture.input_format = static_cast<uint8_t>(o.format);
    o.picture.width_blocks = wb;
    o.picture.height_blocks = hb;
    o.luma_width = wb * 8;
    o.luma_height = hb * 8;
  }

  // One engine table ID from DHT tables: the first scan that uses the ID fixes it, a later scan must use the same tables (13.3: the
  // tables are sent once for the picture here).
  void use_huffman(uint32_t id, const Table& d, const Table& a) {
    uint32_t dc_count = 0;
    for (uint32_t i = 12; i < 16; ++i) dc_count += d.bits[i];
    // The command holds DC codes of lengths 1 to 12 with at most 12 values and AC codes with at most 162 values.
    if (dc_count != 0 || d.count > 12 || a.count > 162) return cpu();
    Gen8JpegHuffman h;
    h.id = static_cast<uint8_t>(id);
    for (uint32_t i = 0; i < 12; ++i) h.dc_bits[i] = d.bits[i];
    for (uint32_t i = 0; i < d.count; ++i) h.dc_values[i] = d.values[i];
    for (uint32_t i = 0; i < 16; ++i) h.ac_bits[i] = a.bits[i];
    for (uint32_t i = 0; i < a.count; ++i) h.ac_values[i] = a.values[i];
    Gen8JpegHuffman& slot = out->huffman[id];
    if (!huffman_set[id]) {
      slot = h;
      huffman_set[id] = true;
      return;
    }
    const auto same = [](const uint8_t* x, const uint8_t* y, uint32_t n) {
      for (uint32_t i = 0; i < n; ++i)
        if (x[i] != y[i]) return false;
      return true;
    };
    if (!same(slot.dc_bits, h.dc_bits, 12) || !same(slot.dc_values, h.dc_values, 12) || !same(slot.ac_bits, h.ac_bits, 16) ||
        !same(slot.ac_values, h.ac_values, 162))
      cpu();
  }

  // B.2.3: the scan header; `data` the rest of the file after it, where the entropy-coded segment is found. `*used` its length.
  bool parse_sos(ConstByteView s, uint64_t scan_start, ConstByteView rest, uint64_t* used) {
    if (!frame || s.size() < 1) [[unlikely]] return false;
    const uint32_t ns = s[0];
    if (ns < 1 || ns > 4 || s.size() != 4 + 2 * uint64_t{ns}) [[unlikely]] return false;
    // The entropy-coded segment: up to the first marker that is neither a stuffed zero nor a restart marker.
    uint64_t end = 0;
    bool found = false;
    for (uint64_t i = 0; i + 1 < rest.size(); ++i) {
      if (rest[i] != 0xFF) continue;
      const uint8_t next = rest[i + 1];
      if (next == 0x00 || (next >= 0xD0 && next <= 0xD7) || next == 0xFF) continue;
      end = i;
      found = true;
      break;
    }
    if (!found || end == 0) [[unlikely]] return false;   // cut short, or a scan without data
    *used = end;
    if (verdict != Gen8JpegVerdict::Engine) return true;
    Gen8JpegStream& o = *out;
    if (!sequential || s[1 + 2 * ns] != 0 || s[2 + 2 * ns] != 63 || s[3 + 2 * ns] != 0) {   // Ss, Se, Ah/Al of a sequential scan
      cpu();
      return true;
    }
    if (o.scan_count >= Gen8JpegStream::kMaxScans || scan_start >= kOffsetLimit || end > UINT32_MAX) [[unlikely]] return false;
    uint8_t mask = 0;
    uint32_t single = 0;
    for (uint32_t i = 0; i < ns; ++i) {
      const uint8_t id = s[1 + 2 * i], td = s[2 + 2 * i] >> 4, ta = s[2 + 2 * i] & 15;
      uint32_t k = 0;
      while (k < o.component_count && o.components[k].id != id) ++k;
      if (k == o.component_count || coded[k] || (mask & (1u << k)) != 0 || td > 3 || ta > 3) [[unlikely]] return false;
      if (!dc[td].defined || !ac[ta].defined) [[unlikely]] return false;
      use_huffman(k == 0 ? 0 : 1, dc[td], ac[ta]);
      const Quant& q = quant[o.components[k].tq];   // the table in force when the component's scan starts (B.2.4.1)
      if (!q.defined) [[unlikely]] return false;
      if (q.wide) cpu();
      o.quant[k].type = static_cast<uint8_t>(k);
      gen8_mpeg2_raster_from_zigzag(q.zigzag, o.quant[k].raster);
      mask = static_cast<uint8_t>(mask | (1u << k));
      single = k;
    }
    Gen8JpegScan& scan = o.scans[o.scan_count++];
    scan = Gen8JpegScan{};
    scan.offset = static_cast<uint32_t>(scan_start);
    scan.size = static_cast<uint32_t>(end);
    scan.interleaved = ns != 1;
    scan.components = mask;
    scan.restart_interval = static_cast<uint16_t>(restart);
    if (ns != 1) {   // A.2.3: the MCUs of the whole picture
      scan.mcu_count = ceil_div(o.width, 8 * hmax) * ceil_div(o.height, 8 * vmax);
    } else {         // A.2.2: the component's own blocks
      const Gen8JpegComponent& c = o.components[single];
      scan.mcu_count = ceil_div(ceil_div(o.width * c.h, hmax), 8) * ceil_div(ceil_div(o.height * c.v, vmax), 8);
    }
    for (uint32_t k = 0; k < 3; ++k) coded[k] = coded[k] || (mask & (1u << k)) != 0;
    return true;
  }
};

}  // namespace

Gen8JpegChromaDivisor gen8_jpeg_chroma_divisor(Gen8JpegInputFormat format) {
  switch (format) {
    case Gen8JpegInputFormat::Yuv420: return {2, 2};
    case Gen8JpegInputFormat::Yuv422H2Y:
    case Gen8JpegInputFormat::Yuv422H4Y: return {2, 1};
    case Gen8JpegInputFormat::Yuv411: return {4, 1};
    case Gen8JpegInputFormat::Yuv422V2Y:
    case Gen8JpegInputFormat::Yuv422V4Y: return {1, 2};
    default: return {1, 1};
  }
}

Gen8JpegVerdict gen8_jpeg_parse(ConstByteView data, Gen8JpegStream* out) {
  *out = Gen8JpegStream{};
  Parser p;
  p.out = out;
  set_table(p.dc[0], kDcLumaBits, ConstByteView(kDcValues, 12));
  set_table(p.dc[1], kDcChromaBits, ConstByteView(kDcValues, 12));
  set_table(p.ac[0], kAcLumaBits, ConstByteView(kAcLumaValues, 162));
  set_table(p.ac[1], kAcChromaBits, ConstByteView(kAcChromaValues, 162));
  if (data.size() < 4 || data[0] != 0xFF || data[1] != 0xD8) [[unlikely]] return Gen8JpegVerdict::Invalid;
  uint64_t at = 2;
  bool ended = false;
  while (at + 2 <= data.size()) {
    if (data[at] != 0xFF) [[unlikely]] return Gen8JpegVerdict::Invalid;
    const uint32_t marker = data[at + 1];
    if (marker == 0xFF) {   // fill byte
      ++at;
      continue;
    }
    if (marker == 0xD9) {   // EOI
      ended = true;
      break;
    }
    if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) {   // TEM, RSTn, a second SOI: no length
      if (marker == 0xD8) [[unlikely]] return Gen8JpegVerdict::Invalid;
      at += 2;
      continue;
    }
    if (data.size() - at < 4) [[unlikely]] return Gen8JpegVerdict::Invalid;
    const uint32_t length = be16(data, at + 2);
    if (length < 2 || data.size() - at - 2 < length) [[unlikely]] return Gen8JpegVerdict::Invalid;
    const ConstByteView segment = data.subview(at + 4, length - 2);
    const uint64_t after = at + 2 + length;
    bool ok = true;
    if (marker == 0xC4) {
      ok = p.parse_dht(segment);
    } else if (marker == 0xDB) {
      ok = p.parse_dqt(segment);
    } else if (marker == 0xDD) {
      ok = length == 4;
      if (ok) p.restart = be16(segment, 0);
    } else if (marker == 0xCC) {   // DAC: arithmetic coding
      p.cpu();
    } else if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC8) {
      ok = p.parse_sof(marker, segment);
    } else if (marker == 0xDA) {
      uint64_t used = 0;
      ok = p.parse_sos(segment, after, data.subview(after), &used);
      if (ok) {
        at = after + used;
        continue;
      }
    } else if (marker == 0xDC) {   // DNL: the height comes after the first scan
      p.cpu();
    }
    // APPn, COM and the reserved markers are skipped by their length.
    if (!ok) [[unlikely]] return Gen8JpegVerdict::Invalid;
    at = after;
  }
  (void)ended;   // a file cut after its last scan is still whole for the engine: every scan's data ended at a marker
  if (!p.frame) [[unlikely]] return Gen8JpegVerdict::Invalid;
  if (p.verdict != Gen8JpegVerdict::Engine) return p.verdict;
  for (uint32_t k = 0; k < out->component_count; ++k)
    if (!p.coded[k]) [[unlikely]] return Gen8JpegVerdict::Invalid;   // a component without a scan
  out->huffman_count = p.huffman_set[1] ? 2 : 1;
  out->quant_count = out->component_count;
  return Gen8JpegVerdict::Engine;
}

bool gen8_jpeg_layout(const Gen8JpegStream& s, Gen8JpegLayout* out) {
  if (s.luma_width == 0 || s.luma_height == 0 || s.luma_width > 2 * kMaxPixels || s.luma_height > 2 * kMaxPixels) [[unlikely]] return false;
  Gen8JpegLayout l;
  l.luma_width = s.luma_width;
  l.luma_height = s.luma_height;
  l.pitch = align_up(s.luma_width, 128);
  const uint32_t luma_rows = align_up(s.luma_height, 32);
  uint32_t rows = luma_rows;
  if (s.component_count == 3) {
    const Gen8JpegChromaDivisor d = gen8_jpeg_chroma_divisor(s.format);
    l.chroma_width = ceil_div(s.luma_width, d.x);
    l.chroma_height = ceil_div(s.luma_height, d.y);
    const uint32_t chroma_rows = align_up(l.chroma_height, 32);
    l.cb_row = luma_rows;
    l.cr_row = luma_rows + chroma_rows;
    rows = luma_rows + 2 * chroma_rows;
  }
  l.bytes = uint64_t{l.pitch} * rows;
  *out = l;
  return true;
}

namespace {
// The `width` bytes of row `row` of a Y-tiled plane into `dest`, a 16-byte span at a time (a span never crosses a tile column).
bool read_tiled_row(ConstByteView tiled, uint32_t pitch, uint32_t row, uint32_t width, ByteView dest) {
  if (dest.size() < width) [[unlikely]] return false;
  for (uint32_t x = 0; x < width; x += 16) {
    const uint32_t n = width - x < 16 ? width - x : 16;
    ConstByteView span;
    if (!tiled.try_subview(intel_mfx::y_tile_offset(pitch, x, row), n, &span)) [[unlikely]] return false;
    (void)dest.subview(x, n).copy_from(span);
  }
  return true;
}
}  // namespace

bool gen8_jpeg_planes_to_i420(ConstByteView tiled, const Gen8JpegLayout& l, const Gen8JpegStream& s, ByteView scratch,
                              const VideoFrameBuffer& out) {
  const VideoFormat& f = out.format();
  if (!out.valid() || f.pixel_format != PixelFormat::I420 || f.width != s.width || f.height != s.height || s.width > l.luma_width ||
      s.height > l.luma_height || uint64_t{l.pitch} * l.luma_height > tiled.size()) [[unlikely]]
    return false;
  const ByteView y = out.plane(0), u = out.plane(1), v = out.plane(2);
  for (uint32_t row = 0; row < s.height; ++row)
    if (!read_tiled_row(tiled, l.pitch, row, s.width, y.subview(uint64_t{row} * f.plane_stride(0), s.width))) [[unlikely]] return false;
  const uint32_t cw = f.chroma_width(), ch = f.chroma_height();
  if (s.component_count != 3) {
    u.fill(128);
    v.fill(128);
    return true;
  }
  const Gen8JpegChromaDivisor d = gen8_jpeg_chroma_divisor(s.format);
  // Two rows of each chroma plane at a time: the picture rows 2 cy and 2 cy + 1 (the last one repeated at the bottom edge) map to
  // plane rows (2 cy) / dy and (2 cy + 1) / dy.
  const uint32_t plane_width = l.chroma_width;
  if (scratch.size() < 4 * uint64_t{plane_width}) [[unlikely]] return false;
  const ByteView rows[4] = {scratch.subview(0, plane_width), scratch.subview(plane_width, plane_width),
                            scratch.subview(2 * uint64_t{plane_width}, plane_width), scratch.subview(3 * uint64_t{plane_width}, plane_width)};
  for (uint32_t cy = 0; cy < ch; ++cy) {
    const uint32_t py0 = 2 * cy, py1 = 2 * cy + 1 < s.height ? 2 * cy + 1 : s.height - 1;
    const uint32_t r0 = py0 / d.y, r1 = py1 / d.y;
    if (r1 >= l.chroma_height) [[unlikely]] return false;
    if (!read_tiled_row(tiled, l.pitch, l.cb_row + r0, plane_width, rows[0]) ||
        !read_tiled_row(tiled, l.pitch, l.cb_row + r1, plane_width, rows[1]) ||
        !read_tiled_row(tiled, l.pitch, l.cr_row + r0, plane_width, rows[2]) ||
        !read_tiled_row(tiled, l.pitch, l.cr_row + r1, plane_width, rows[3])) [[unlikely]]
      return false;
    for (uint32_t cx = 0; cx < cw; ++cx) {
      const uint32_t px0 = 2 * cx, px1 = 2 * cx + 1 < s.width ? 2 * cx + 1 : s.width - 1;
      const uint32_t c0 = px0 / d.x, c1 = px1 / d.x;   // below plane_width: px < width <= luma_width
      const uint32_t su = uint32_t{rows[0][c0]} + rows[0][c1] + rows[1][c0] + rows[1][c1];
      const uint32_t sv = uint32_t{rows[2][c0]} + rows[2][c1] + rows[3][c0] + rows[3][c1];
      u[uint64_t{cy} * f.plane_stride(1) + cx] = static_cast<uint8_t>((su + 2) >> 2);
      v[uint64_t{cy} * f.plane_stride(2) + cx] = static_cast<uint8_t>((sv + 2) >> 2);
    }
  }
  return true;
}

// ---------------------------------------------------------------- IntelGen8JpegDecoder

namespace {
bool valid_output(PixelFormat format) {
  return format == PixelFormat::Bgra8888 || format == PixelFormat::I420 || format == PixelFormat::Nv12 || format == PixelFormat::P010;
}
}  // namespace

IntelGen8JpegDecoder::IntelGen8JpegDecoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), core_(allocator, shared), cpu_(allocator), i420_(allocator), out_(allocator), scratch_(allocator) {}

IntelGen8JpegDecoder::~IntelGen8JpegDecoder() { core_.detach(); }

bool IntelGen8JpegDecoder::prepare() {
  if (config_.codec != VideoCodec::Mjpeg || !config_.codec_config.empty() || !valid_output(config_.output)) [[unlikely]] return false;
  return core_.attach(*this);
}

MemStatus IntelGen8JpegDecoder::decode_on_engine(IntelGen8Gt& gt, ConstByteView data, const Gen8JpegStream& stream) {
  Gen8JpegLayout layout;
  if (!gen8_jpeg_layout(stream, &layout)) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = core_.ensure_buffer(gt, surface_, layout.bytes);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uint64_t bytes = 0;
  const ConstByteView pieces[1] = {data};
  if ((s = core_.upload_bitstream(gt, ArrayView<const ConstByteView>(pieces), &bytes)) != MemStatus::Ok) [[unlikely]] return s;

  Gen8JpegDecode d;
  d.picture = stream.picture;
  d.output = Gen8MfxSurface{0,
                            stream.width,
                            stream.height,
                            layout.pitch,
                            stream.component_count == 1 ? Gen8MfxSurfaceFormat::Monochrome : Gen8MfxSurfaceFormat::Planar420,
                            false,
                            layout.cb_row,
                            layout.cr_row};
  d.output_address = surface_.ggtt();
  d.bitstream = Gen8MfxAddress{core_.bitstream_ggtt(), 0};
  d.bitstream_end = core_.bitstream_ggtt() + core_.bitstream_buffer_bytes();
  d.huffman = ArrayView<const Gen8JpegHuffman>(stream.huffman, stream.huffman_count);
  d.quant = ArrayView<const Gen8JpegQuant>(stream.quant, stream.quant_count);
  d.scans = ArrayView<const Gen8JpegScan>(stream.scans, stream.scan_count);
  const uint64_t dwords = gen8_mfx_jpeg_picture_dwords(d);
  if (dwords == 0) [[unlikely]] return MemStatus::BadArgument;

  intel_mem::IntelMemCommandWriter w;
  if ((s = core_.begin_batch(gt, dwords, &w)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_mfx_jpeg_picture(w, d)) != MemStatus::Ok) [[unlikely]] return s;
  Gen8VideoStatusBlock status;
  if ((s = core_.run(gt, w, Gen8VideoStatusSet::Decode, &status)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t error_status = 0;
  if (status.value(Gen8VideoStatusRegister::MfdErrorStatus, &error_status) && error_status != 0) [[unlikely]] {
    ++error_reports_;
    last_error_status_ = error_status;
  }
  surface_.invalidate();
  if (!scratch_.resize(4 * uint64_t{layout.chroma_width}) || !i420_.allocate({stream.width, stream.height, PixelFormat::I420})) [[unlikely]]
    return MemStatus::OutOfMemory;
  if (!gen8_jpeg_planes_to_i420(surface_.view(), layout, stream, scratch_.view(), i420_)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

bool IntelGen8JpegDecoder::decode_on_cpu(ConstByteView data) {
  if (!cpu_.decode(data)) return false;
  return i420_.allocate({cpu_.width(), cpu_.height(), PixelFormat::I420}) && cpu_.output(i420_);
}

SubmitResult IntelGen8JpegDecoder::submit(const VideoPacket& packet) {
  if (!core_.attached()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  Gen8JpegStream stream;
  const Gen8JpegVerdict verdict = gen8_jpeg_parse(packet.data, &stream);
  bool done = false;
  if (verdict == Gen8JpegVerdict::Engine) {
    Gen8VideoEngineLease lease(*shared_, core_);
    if (lease.usable() && decode_on_engine(lease.gt(), packet.data, stream) == MemStatus::Ok) {
      ++decoded_;
      done = true;
    } else {
      ++failed_;   // the CPU decodes it instead
    }
  }
  if (!done) {
    if (!decode_on_cpu(packet.data)) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (verdict != Gen8JpegVerdict::Engine) ++on_cpu_;
  }
  const VideoFormat& f = i420_.format();
  if (!out_.allocate({f.width, f.height, config_.output}) || !convert_frame(i420_.frame(packet.pts_us, true), out_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  pts_ = packet.pts_us;
  pending_ = true;
  return SubmitResult::Accepted;
}

bool IntelGen8JpegDecoder::receive(VideoFrame* frame) {
  if (!pending_) return false;
  pending_ = false;
  *frame = out_.frame(pts_, true);
  frame->limited_range = false;   // JPEG (JFIF) samples are full range
  ++stats_.frames;
  return true;
}

VideoCodecStatistics IntelGen8JpegDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += error_reports_;   // (a picture that failed on the engine was decoded by the CPU: not an error)
  return s;
}

}  // namespace hardware::intel_gen8
