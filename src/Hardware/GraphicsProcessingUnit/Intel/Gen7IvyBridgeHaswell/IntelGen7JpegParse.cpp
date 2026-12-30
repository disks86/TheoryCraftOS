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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7JpegParse.hpp"

namespace hardware::intel_gen7 {

const char* gen7_jpeg_parse_name(Gen7JpegParse result) {
  switch (result) {
    case Gen7JpegParse::Ok: return "ok";
    case Gen7JpegParse::Truncated: return "truncated";
    case Gen7JpegParse::Malformed: return "malformed";
    case Gen7JpegParse::Unsupported: return "unsupported";
  }
  return "?";
}

const char* gen7_jpeg_refusal_name(Gen7JpegRefusal refusal) {
  switch (refusal) {
    case Gen7JpegRefusal::None: return "none";
    case Gen7JpegRefusal::NotBaseline: return "not baseline";
    case Gen7JpegRefusal::Precision: return "sample precision";
    case Gen7JpegRefusal::QuantPrecision: return "16-bit quantiser table";
    case Gen7JpegRefusal::Components: return "component count";
    case Gen7JpegRefusal::Sampling: return "sampling";
    case Gen7JpegRefusal::Size: return "size";
    case Gen7JpegRefusal::NumberOfLines: return "DNL height";
    case Gen7JpegRefusal::Scans: return "scans";
    case Gen7JpegRefusal::TableSlots: return "Huffman table slots";
  }
  return "?";
}

namespace {

// A Huffman table as a DHT segment defines it.
struct Table {
  bool defined = false;
  uint8_t bits[16] = {};
  uint8_t values[256] = {};
  uint32_t count = 0;
};

// The tables of ITU T.81 Annex K.3 as one DHT segment's body (class << 4 | ID, 16 counts, the values).
constexpr uint8_t kAnnexK3[] = {
    0x00, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x01, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D,
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
    0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
    0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
    0x11, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77,
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
    0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
};

uint32_t be16(ConstByteView v, uint64_t at) { return uint32_t(v[at]) << 8 | v[at + 1]; }

// The state of the walk: the tables in force and the frame.
struct Walk {
  Table dc[4], ac[4];
  uint8_t quant[4][64] = {};
  bool quant_defined[4] = {};
  uint32_t restart_interval = 0;
  bool frame = false, scanned = false;
};

Gen7JpegParse unsupported(Gen7JpegPicture* out, Gen7JpegRefusal why) {
  out->refusal = why;
  return Gen7JpegParse::Unsupported;
}

// DHT (B.2.4.2): one or more tables. Each must have a code space that fits (the counts of every length within what the shorter codes
// leave), at most 256 values.
Gen7JpegParse parse_dht(ConstByteView s, Walk& w) {
  uint64_t at = 0;
  while (at < s.size()) {
    if (s.size() - at < 17) [[unlikely]] return Gen7JpegParse::Malformed;
    const uint32_t tc = s[at] >> 4, th = s[at] & 15u;
    if (tc > 1 || th > 3) [[unlikely]] return Gen7JpegParse::Malformed;
    Table t;
    uint32_t count = 0, code = 0;
    for (uint32_t l = 0; l < 16; ++l) {
      t.bits[l] = s[at + 1 + l];
      count += t.bits[l];
      code += t.bits[l];
      if (code > (1u << (l + 1))) [[unlikely]] return Gen7JpegParse::Malformed;
      code <<= 1;
    }
    if (count > 256 || count > s.size() - at - 17) [[unlikely]] return Gen7JpegParse::Malformed;
    for (uint32_t k = 0; k < count; ++k) t.values[k] = s[at + 17 + k];
    if (tc == 0)
      for (uint32_t k = 0; k < count; ++k)
        if (t.values[k] > 11) [[unlikely]] return Gen7JpegParse::Malformed;   // a DC difference of 8-bit samples has at most 11 bits
    t.count = count;
    t.defined = true;
    (tc == 0 ? w.dc : w.ac)[th] = t;
    at += 17 + count;
  }
  return Gen7JpegParse::Ok;
}

// DQT (B.2.4.1).
Gen7JpegParse parse_dqt(ConstByteView s, Walk& w, Gen7JpegPicture* out) {
  uint64_t at = 0;
  while (at < s.size()) {
    const uint32_t pq = s[at] >> 4, tq = s[at] & 15u;
    if (pq > 1 || tq > 3) [[unlikely]] return Gen7JpegParse::Malformed;
    const uint64_t bytes = pq == 0 ? 64u : 128u;
    if (s.size() - at - 1 < bytes) [[unlikely]] return Gen7JpegParse::Malformed;
    if (pq != 0) [[unlikely]] return unsupported(out, Gen7JpegRefusal::QuantPrecision);   // QM_STATE takes byte entries
    for (uint32_t k = 0; k < 64; ++k) {
      w.quant[tq][k] = s[at + 1 + k];
      if (w.quant[tq][k] == 0) [[unlikely]] return Gen7JpegParse::Malformed;
    }
    w.quant_defined[tq] = true;
    at += 1 + bytes;
  }
  return Gen7JpegParse::Ok;
}

struct SamplingRow {
  uint8_t yh, yv, ch, cv;
  JpegSampling sampling;
};
// The three-component samplings the engine is given (the header's comment says why the others are not).
constexpr SamplingRow kSamplings[] = {
    {2, 2, 1, 1, JpegSampling::Yuv420},
    {2, 1, 1, 1, JpegSampling::Yuv422H2Y},
    {2, 2, 1, 2, JpegSampling::Yuv422H4Y},
    {4, 1, 1, 1, JpegSampling::Yuv411},
};

// SOF0 (B.2.2).
Gen7JpegParse parse_sof0(ConstByteView s, Walk& w, Gen7JpegPicture* out) {
  if (w.frame) [[unlikely]] return Gen7JpegParse::Malformed;
  if (s.size() < 6) [[unlikely]] return Gen7JpegParse::Malformed;
  const uint32_t precision = s[0], height = be16(s, 1), width = be16(s, 3), n = s[5];
  if (n == 0 || s.size() != 6u + 3u * n || width == 0) [[unlikely]] return Gen7JpegParse::Malformed;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t h = s[6 + 3 * i + 1] >> 4, v = s[6 + 3 * i + 1] & 15u, tq = s[6 + 3 * i + 2];
    if (h < 1 || h > 4 || v < 1 || v > 4 || tq > 3) [[unlikely]] return Gen7JpegParse::Malformed;
    for (uint32_t k = 0; k < i; ++k)
      if (s[6 + 3 * k] == s[6 + 3 * i]) [[unlikely]] return Gen7JpegParse::Malformed;
  }
  w.frame = true;
  if (precision != 8) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Precision);
  if (height == 0) [[unlikely]] return unsupported(out, Gen7JpegRefusal::NumberOfLines);
  if (n != 1 && n != 3) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Components);
  if (width > mfx::kMaxDimension || height > mfx::kMaxDimension) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Size);
  out->width = width;
  out->height = height;
  out->component_count = n;
  for (uint32_t i = 0; i < n; ++i) {
    Gen7JpegComponent& c = out->components[i];
    c.id = s[6 + 3 * i];
    c.h = uint8_t(s[6 + 3 * i + 1] >> 4);
    c.v = uint8_t(s[6 + 3 * i + 1] & 15u);
    c.quant = s[6 + 3 * i + 2];
  }
  if (n == 1) {
    // One component: the scan is not interleaved, its MCU is one block whatever the factors say (A.2.2).
    out->sampling = JpegSampling::Yuv400;
    out->max_h = out->max_v = 1;
    out->mcus_x = (width + 7u) / 8u;
    out->mcus_y = (height + 7u) / 8u;
    return Gen7JpegParse::Ok;
  }
  const Gen7JpegComponent* c = out->components;
  if (c[1].h != c[2].h || c[1].v != c[2].v) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Sampling);
  for (const SamplingRow& row : kSamplings) {
    if (c[0].h == row.yh && c[0].v == row.yv && c[1].h == row.ch && c[1].v == row.cv) {
      out->sampling = row.sampling;
      out->max_h = row.yh;
      out->max_v = row.yv;
      out->mcus_x = (width + 8u * row.yh - 1u) / (8u * row.yh);
      out->mcus_y = (height + 8u * row.yv - 1u) / (8u * row.yv);
      return Gen7JpegParse::Ok;
    }
  }
  return unsupported(out, Gen7JpegRefusal::Sampling);
}

bool same_table(const Table& a, const Table& b) {
  if (a.count != b.count) return false;
  for (uint32_t l = 0; l < 16; ++l)
    if (a.bits[l] != b.bits[l]) return false;
  for (uint32_t k = 0; k < a.count; ++k)
    if (a.values[k] != b.values[k]) return false;
  return true;
}

// One engine slot (JPEG_HUFF_TABLE_STATE) from a DC and an AC table: the DC codes of 1 to 12 bits and at most 12 values, at most
// 162 AC values.
bool fill_slot(const Table& dc, const Table& ac, JpegHuffmanTable* slot) {
  for (uint32_t l = 12; l < 16; ++l)
    if (dc.bits[l] != 0) return false;
  if (dc.count > 12 || ac.count > 162) return false;
  *slot = JpegHuffmanTable{};
  for (uint32_t l = 0; l < 12; ++l) slot->dc_bits[l] = dc.bits[l];
  for (uint32_t k = 0; k < dc.count; ++k) slot->dc_values[k] = dc.values[k];
  for (uint32_t l = 0; l < 16; ++l) slot->ac_bits[l] = ac.bits[l];
  for (uint32_t k = 0; k < ac.count; ++k) slot->ac_values[k] = ac.values[k];
  return true;
}

// SOS (B.2.3) with the tables in force; `header` is the segment.
Gen7JpegParse parse_sos(ConstByteView s, Walk& w, Gen7JpegPicture* out) {
  if (!w.frame) [[unlikely]] return Gen7JpegParse::Malformed;
  if (s.size() < 1) [[unlikely]] return Gen7JpegParse::Malformed;
  const uint32_t n = s[0];
  if (n == 0 || n > out->component_count || s.size() != 4u + 2u * n) [[unlikely]] return Gen7JpegParse::Malformed;
  uint32_t index[kJpegMaxComponents] = {}, dc[kJpegMaxComponents] = {}, ac[kJpegMaxComponents] = {};
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t id = s[1 + 2 * i];
    uint32_t found = kJpegMaxComponents;
    for (uint32_t k = 0; k < out->component_count; ++k)
      if (out->components[k].id == id) found = k;
    if (found == kJpegMaxComponents) [[unlikely]] return Gen7JpegParse::Malformed;
    for (uint32_t k = 0; k < i; ++k)
      if (index[k] == found) [[unlikely]] return Gen7JpegParse::Malformed;
    index[i] = found;
    dc[found] = s[2 + 2 * i] >> 4;
    ac[found] = s[2 + 2 * i] & 15u;
    if (dc[found] > 3 || ac[found] > 3) [[unlikely]] return Gen7JpegParse::Malformed;
  }
  const uint32_t ss = s[1 + 2 * n], se = s[2 + 2 * n], ah = s[3 + 2 * n] >> 4, al = s[3 + 2 * n] & 15u;
  if (ss != 0 || se != 63 || ah != 0 || al != 0) [[unlikely]] return Gen7JpegParse::Malformed;   // sequential DCT
  // One scan holding every component (interleaved, or the only one), in frame order.
  if (n != out->component_count) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Scans);
  for (uint32_t i = 0; i < n; ++i) {
    if (index[i] != i) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Scans);
    if (dc[i] > 1 || ac[i] > 1) [[unlikely]] return Gen7JpegParse::Malformed;   // baseline: two tables of each class
    if (!w.dc[dc[i]].defined || !w.ac[ac[i]].defined || !w.quant_defined[out->components[i].quant]) [[unlikely]] return Gen7JpegParse::Malformed;
  }
  // The engine's slots: ID 0 the luma pair, ID 1 the chroma pair, which Cr must share with Cb.
  if (!fill_slot(w.dc[dc[0]], w.ac[ac[0]], &out->huffman[0])) [[unlikely]] return unsupported(out, Gen7JpegRefusal::TableSlots);
  if (n == 3) {
    if (!same_table(w.dc[dc[1]], w.dc[dc[2]]) || !same_table(w.ac[ac[1]], w.ac[ac[2]])) [[unlikely]]
      return unsupported(out, Gen7JpegRefusal::TableSlots);
    if (!fill_slot(w.dc[dc[1]], w.ac[ac[1]], &out->huffman[1])) [[unlikely]] return unsupported(out, Gen7JpegRefusal::TableSlots);
  }
  for (uint32_t i = 0; i < n; ++i)
    for (uint32_t k = 0; k < 64; ++k) out->quant[i][k] = w.quant[out->components[i].quant][k];
  out->restart_interval = w.restart_interval;
  return Gen7JpegParse::Ok;
}

// The end of the scan's entropy-coded data at or after `at`: the first marker that is neither a stuffed zero nor a restart marker.
// Fill bytes (0xFF runs) before a marker belong to it. Returns the file size when no marker follows.
uint64_t scan_end(ConstByteView f, uint64_t at) {
  while (at + 1 < f.size()) {
    if (f[at] != 0xFF) {
      ++at;
      continue;
    }
    uint64_t m = at + 1;
    while (m < f.size() && f[m] == 0xFF) ++m;
    if (m >= f.size()) return f.size();
    const uint8_t code = f[m];
    if (code == 0x00 || (code >= 0xD0 && code <= 0xD7)) {
      at = m + 1;
      continue;
    }
    return at;
  }
  return f.size();
}

}  // namespace

Gen7JpegParse gen7_parse_jpeg(ConstByteView f, Gen7JpegPicture* out) {
  *out = Gen7JpegPicture{};
  if (f.size() < 4) [[unlikely]] return Gen7JpegParse::Truncated;
  if (f[0] != 0xFF || f[1] != 0xD8) [[unlikely]] return Gen7JpegParse::Malformed;
  if (f.size() > (1u << 29)) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Size);   // the BSD object's offset field
  Walk w;
  if (parse_dht(ConstByteView(kAnnexK3, sizeof kAnnexK3), w) != Gen7JpegParse::Ok) [[unlikely]] return Gen7JpegParse::Malformed;
  uint64_t at = 2;
  for (;;) {
    if (at >= f.size()) [[unlikely]] return Gen7JpegParse::Truncated;
    if (f[at] != 0xFF) [[unlikely]] return Gen7JpegParse::Malformed;
    while (at < f.size() && f[at] == 0xFF) ++at;   // fill bytes
    if (at >= f.size()) [[unlikely]] return Gen7JpegParse::Truncated;
    const uint8_t marker = f[at++];
    if (marker == 0xD9) {   // EOI
      if (!w.scanned) [[unlikely]] return Gen7JpegParse::Malformed;
      return Gen7JpegParse::Ok;
    }
    if (marker == 0x01) continue;   // TEM: no segment
    if (marker == 0x00 || marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) [[unlikely]] return Gen7JpegParse::Malformed;
    if (f.size() - at < 2) [[unlikely]] return Gen7JpegParse::Truncated;
    const uint32_t length = be16(f, at);
    if (length < 2) [[unlikely]] return Gen7JpegParse::Malformed;
    if (f.size() - at < length) [[unlikely]] return Gen7JpegParse::Truncated;
    const ConstByteView segment = f.subview(at + 2, length - 2u);
    at += length;
    Gen7JpegParse r = Gen7JpegParse::Ok;
    switch (marker) {
      case 0xC0: r = parse_sof0(segment, w, out); break;
      case 0xC4: r = parse_dht(segment, w); break;
      case 0xDB: r = parse_dqt(segment, w, out); break;
      case 0xDD:
        if (segment.size() != 2) [[unlikely]] return Gen7JpegParse::Malformed;
        w.restart_interval = be16(segment, 0);
        break;
      case 0xDC: return unsupported(out, Gen7JpegRefusal::NumberOfLines);
      case 0xDA: {
        if (w.scanned) [[unlikely]] return unsupported(out, Gen7JpegRefusal::Scans);
        r = parse_sos(segment, w, out);
        if (r != Gen7JpegParse::Ok) [[unlikely]] return r;
        const uint64_t end = scan_end(f, at);
        if (end <= at) [[unlikely]] return Gen7JpegParse::Malformed;   // no entropy-coded data
        out->scan_offset = uint32_t(at);
        out->scan_size = uint32_t(end - at);
        w.scanned = true;
        at = end;
        break;
      }
      case 0xC1: case 0xC2: case 0xC3: case 0xC5: case 0xC6: case 0xC7: case 0xC8:
      case 0xC9: case 0xCA: case 0xCB: case 0xCC: case 0xCD: case 0xCE: case 0xCF:
        // Extended, progressive, lossless, hierarchical, arithmetic (DAC) or the reserved JPG marker.
        return unsupported(out, Gen7JpegRefusal::NotBaseline);
      default: break;   // APPn, COM, reserved: skipped
    }
    if (r != Gen7JpegParse::Ok) [[unlikely]] return r;
  }
}

bool gen7_jpeg_layout(const Gen7JpegPicture& p, Gen7JpegLayout* out) {
  uint32_t wb = 0, hb = 0;
  if (p.component_count != 1 && p.component_count != 3) [[unlikely]] return false;
  if (!jpeg_blocks(p.sampling, p.width, p.height, &wb, &hb)) [[unlikely]] return false;
  Gen7JpegLayout l;
  // The luma plane covers the MCU grid and JPEG_PIC_STATE's frame size (the larger of each).
  const uint32_t grid_w = p.mcus_x * 8u * p.max_h, grid_h = p.mcus_y * 8u * p.max_v;
  l.width = grid_w > wb * 8u ? grid_w : wb * 8u;
  l.height = grid_h > hb * 8u ? grid_h : hb * 8u;
  if (l.width > mfx::kMaxDimension || l.height > mfx::kMaxDimension) [[unlikely]] return false;
  l.pitch = (l.width + mfx::kYTileWidth - 1u) / mfx::kYTileWidth * mfx::kYTileWidth;
  const uint32_t luma_rows = (l.height + 31u) / 32u * 32u;
  if (p.component_count == 1) {
    l.format = mfx::kFormatMonochrome;
    l.bytes = uint64_t(l.pitch) * luma_rows;
    *out = l;
    return true;
  }
  const Gen7JpegComponent& c = p.components[1];
  l.chroma_width = l.width / p.max_h * c.h;
  l.chroma_height = l.height / p.max_v * c.v;
  l.format = p.sampling == JpegSampling::Yuv420 ? mfx::kFormatPlanar420 : p.sampling == JpegSampling::Yuv411 ? mfx::kFormatPlanar411
                                                                                                           : mfx::kFormatPlanar422;
  const uint32_t chroma_rows = (l.chroma_height + 31u) / 32u * 32u;
  l.cb_row = luma_rows;
  l.cr_row = luma_rows + chroma_rows;
  l.bytes = uint64_t(l.pitch) * (l.cr_row + chroma_rows);
  *out = l;
  return true;
}

MfxSurface gen7_jpeg_surface(const Gen7JpegLayout& l, uint32_t address) {
  MfxSurface s;
  s.address = address;
  s.width = l.width;
  s.height = l.height;
  s.pitch = l.pitch;
  s.format = l.format;
  s.interleave_chroma = false;
  s.cb_row = l.cb_row;
  s.cr_row = l.cr_row;
  return s;
}

}  // namespace hardware::intel_gen7
