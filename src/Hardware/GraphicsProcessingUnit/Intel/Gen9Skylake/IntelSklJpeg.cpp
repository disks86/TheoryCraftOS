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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPackets.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// The raster index of each coefficient in zig-zag order (T.81 Figure A.6): DQT gives the quantizers in zig-zag order, MFX_QM_STATE takes
// them in raster order.
constexpr uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                 41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

constexpr uint32_t ceil_div(uint32_t v, uint32_t d) { return (v + d - 1) / d; }
constexpr uint32_t align_up(uint32_t v, uint32_t a) { return ceil_div(v, a) * a; }

// The fixed part of a job: the workaround (flush 4, pipe mode 5, surface 6, buffer addresses 61, indirect object 26, BSP 10, picture
// IDs, image state, four matrices of 18, direct mode 71, slice state, bitstream object) and the JPEG commands (flush 4, pipe mode 5,
// surface 6, buffer addresses 61, indirect object 26, BSP 10, picture state 3, three matrices of 18, two Huffman tables of 53, three
// bitstream objects of 6), with room to spare.
constexpr uint64_t kJobDwords = 768;
constexpr uint64_t kWorkaroundRowBytes = 4096;   // the four row stores of the 1-macroblock-wide workaround picture, 1 KiB each
constexpr uint8_t kGrey = 0x80;

// --- The marker parser (T.81 Annex B).

struct ParseState {
  uint16_t quant[4][64] = {};   // zig-zag order
  bool quant_defined[4] = {};
  SklJpegHuffman dc[4], ac[4];
  bool dc_defined[4] = {}, ac_defined[4] = {};
  uint16_t restart_interval = 0;
  bool frame = false;
  bool coded[3] = {};
  bool slot_set[2] = {};
  bool cpu = false;              // a correct file the engine cannot take
};

constexpr uint8_t kSof0 = 0xC0, kSof1 = 0xC1, kDht = 0xC4, kDac = 0xCC, kRst0 = 0xD0, kRst7 = 0xD7, kSoi = 0xD8, kEoi = 0xD9, kSos = 0xDA,
                  kDqt = 0xDB, kDnl = 0xDC, kDri = 0xDD, kTem = 0x01;

bool is_other_sof(uint8_t code) {
  return (code >= 0xC2 && code <= 0xCF) && code != kDht && code != 0xC8 && code != kDac;
}

// The code counts must leave every code inside its length (T.81 Annex C: codes assigned in order of length).
bool huffman_fits(const uint8_t (&bits)[16]) {
  uint32_t code = 0;
  for (uint32_t l = 0; l < 16; ++l) {
    code += bits[l];
    if (code > (1u << (l + 1))) [[unlikely]] return false;
    code <<= 1;
  }
  return true;
}

bool same_table(const SklJpegHuffman& a, const SklJpegHuffman& b) {
  if (a.count != b.count) return false;
  for (uint32_t i = 0; i < 16; ++i)
    if (a.bits[i] != b.bits[i]) return false;
  for (uint32_t i = 0; i < a.count; ++i)
    if (a.values[i] != b.values[i]) return false;
  return true;
}

// What the engine's slots can hold: DC codes up to 12 bits and 12 symbols of at most category 11 (8-bit samples), AC up to 162 symbols.
bool dc_fits_engine(const SklJpegHuffman& t) {
  for (uint32_t l = kJpegDcBitsLengths; l < 16; ++l)
    if (t.bits[l] != 0) return false;
  if (t.count > kJpegDcValues) return false;
  for (uint32_t i = 0; i < t.count; ++i)
    if (t.values[i] > 11) return false;
  return true;
}
bool ac_fits_engine(const SklJpegHuffman& t) { return t.count <= kJpegAcValues; }

SklJpegVerdict parse_dht(ConstByteView segment, ParseState& s) {
  ByteReader r(segment);
  while (!r.at_end()) {
    const uint8_t tc_th = r.u8();
    const uint32_t tc = tc_th >> 4, th = tc_th & 0xF;
    if (!r.ok() || tc > 1 || th > 3) [[unlikely]] return SklJpegVerdict::Invalid;
    SklJpegHuffman t;
    uint32_t total = 0;
    for (uint8_t& b : t.bits) {
      b = r.u8();
      total += b;
    }
    if (!r.ok() || total > sizeof(t.values) || total > r.remaining() || !huffman_fits(t.bits)) [[unlikely]] return SklJpegVerdict::Invalid;
    t.count = total;
    if (!r.read_into(ByteView(t.values, total))) [[unlikely]] return SklJpegVerdict::Invalid;
    (tc == 0 ? s.dc : s.ac)[th] = t;
    (tc == 0 ? s.dc_defined : s.ac_defined)[th] = true;
  }
  return SklJpegVerdict::Engine;
}

SklJpegVerdict parse_dqt(ConstByteView segment, ParseState& s) {
  ByteReader r(segment);
  while (!r.at_end()) {
    const uint8_t pq_tq = r.u8();
    const uint32_t pq = pq_tq >> 4, tq = pq_tq & 0xF;
    if (!r.ok() || pq > 1 || tq > 3) [[unlikely]] return SklJpegVerdict::Invalid;
    for (uint16_t& q : s.quant[tq]) {
      q = pq == 0 ? r.u8() : r.be16();
      if (q == 0) [[unlikely]] return SklJpegVerdict::Invalid;   // (B.2.4.1: Qk is 1 to 255, or 1 to 65535)
    }
    if (!r.ok()) [[unlikely]] return SklJpegVerdict::Invalid;
    s.quant_defined[tq] = true;
  }
  return SklJpegVerdict::Engine;
}

// The chroma type of three components' sampling factors (SklJpegChroma); false for any other combination.
bool chroma_of(const SklJpegComponent (&c)[3], SklJpegChroma* out) {
  struct Row {
    uint8_t h0, v0, h1, v1;
    SklJpegChroma chroma;
  };
  static constexpr Row kRows[] = {
      {2, 2, 1, 1, SklJpegChroma::Yuv420},    {2, 1, 1, 1, SklJpegChroma::Yuv422H2Y}, {1, 1, 1, 1, SklJpegChroma::Yuv444},
      {4, 1, 1, 1, SklJpegChroma::Yuv411},    {1, 2, 1, 1, SklJpegChroma::Yuv422V2Y}, {2, 2, 1, 2, SklJpegChroma::Yuv422H4Y},
      {2, 2, 2, 1, SklJpegChroma::Yuv422V4Y},
  };
  if (c[1].h != c[2].h || c[1].v != c[2].v) return false;
  for (const Row& row : kRows) {
    if (c[0].h == row.h0 && c[0].v == row.v0 && c[1].h == row.h1 && c[1].v == row.v1) {
      *out = row.chroma;
      return true;
    }
  }
  return false;
}

// MFX_JPEG_PIC_STATE's frame size in blocks (the reference driver's rule, status file): the luma in 8 x 8 blocks for the chroma types
// whose MCU is one block wide and tall in the luma, in 32 x 32 areas of 4 x 4 blocks for 4:1:1, and in 16 x 16 areas of 2 x 2 blocks
// for the others.
void frame_blocks(SklJpegFrame& f) {
  switch (f.chroma) {
    case SklJpegChroma::Yuv400:
    case SklJpegChroma::Yuv444:
    case SklJpegChroma::Yuv422V2Y:
      f.width_blocks = ceil_div(f.width, 8);
      f.height_blocks = ceil_div(f.height, 8);
      return;
    case SklJpegChroma::Yuv411:
      f.width_blocks = ceil_div(f.width, 32) * 4;
      f.height_blocks = ceil_div(f.height, 32) * 4;
      return;
    default:
      f.width_blocks = ceil_div(f.width, 16) * 2;
      f.height_blocks = ceil_div(f.height, 16) * 2;
      return;
  }
}

SklJpegVerdict parse_sof(uint8_t code, ConstByteView segment, ParseState& s, SklJpegFrame& f) {
  if (s.frame) [[unlikely]] return SklJpegVerdict::Invalid;   // one frame per file (no hierarchical coding here)
  ByteReader r(segment);
  const uint8_t precision = r.u8();
  const uint16_t height = r.be16(), width = r.be16();
  const uint8_t nf = r.u8();
  if (!r.ok() || width == 0 || nf == 0 || r.remaining() != uint64_t{nf} * 3) [[unlikely]] return SklJpegVerdict::Invalid;
  if (precision != 8 && !(precision == 12 && code == kSof1)) [[unlikely]] return SklJpegVerdict::Invalid;
  s.frame = true;
  if (precision != 8 || height == 0 || (nf != 1 && nf != 3)) return SklJpegVerdict::Cpu;   // 12-bit, DNL, two or four components
  f.width = width;
  f.height = height;
  f.component_count = nf;
  for (uint32_t i = 0; i < nf; ++i) {
    SklJpegComponent& c = f.components[i];
    c.id = r.u8();
    const uint8_t hv = r.u8();
    c.h = hv >> 4;
    c.v = hv & 0xF;
    c.quant_table = r.u8();
    if (c.h < 1 || c.h > 4 || c.v < 1 || c.v > 4 || c.quant_table > 3) [[unlikely]] return SklJpegVerdict::Invalid;
    for (uint32_t j = 0; j < i; ++j)
      if (f.components[j].id == c.id) [[unlikely]] return SklJpegVerdict::Invalid;
    f.max_h = c.h > f.max_h ? c.h : f.max_h;
    f.max_v = c.v > f.max_v ? c.v : f.max_v;
  }
  if (nf == 1) {
    f.chroma = SklJpegChroma::Yuv400;
    f.max_h = f.max_v = 1;   // a single component is coded block by block whatever its factors (A.2.2)
    f.components[0].h = f.components[0].v = 1;
    f.slots = 1;
  } else {
    if (!chroma_of(f.components, &f.chroma)) return SklJpegVerdict::Cpu;
    f.slots = 2;
  }
  if (width > kJpegMaxSide || height > kJpegMaxSide) return SklJpegVerdict::Cpu;
  frame_blocks(f);
  return SklJpegVerdict::Engine;
}

// The scan header, then its entropy-coded data: everything up to the first marker that is not a restart marker (a stuffed FF 00 is
// data). `*end` is where the next marker starts (the file's end when the data runs to it).
SklJpegVerdict parse_sos(ConstByteView file, uint64_t header_start, ConstByteView segment, ParseState& s, SklJpegFrame& f, uint64_t* end) {
  if (!s.frame) [[unlikely]] return SklJpegVerdict::Invalid;
  ByteReader r(segment);
  const uint8_t ns = r.u8();
  if (!r.ok() || ns == 0 || ns > f.component_count || ns > 4 || r.remaining() != uint64_t{ns} * 2 + 3) [[unlikely]] {
    return SklJpegVerdict::Invalid;
  }
  if (f.scan_count >= 3) [[unlikely]] return SklJpegVerdict::Invalid;   // each of at most three components is in exactly one scan
  SklJpegScan& scan = f.scans[f.scan_count];
  scan = SklJpegScan{};
  uint8_t in_scan[4] = {};
  for (uint32_t k = 0; k < ns; ++k) {
    const uint8_t id = r.u8(), tables = r.u8();
    uint32_t index = f.component_count;
    for (uint32_t i = 0; i < f.component_count; ++i)
      if (f.components[i].id == id) index = i;
    const uint8_t td = tables >> 4, ta = tables & 0xF;
    if (index == f.component_count || (scan.components & (1u << index)) != 0 || s.coded[index] || td > 3 || ta > 3) [[unlikely]] {
      return SklJpegVerdict::Invalid;
    }
    SklJpegComponent& c = f.components[index];
    if (!s.dc_defined[td] || !s.ac_defined[ta] || !s.quant_defined[c.quant_table]) [[unlikely]] return SklJpegVerdict::Invalid;
    c.dc_table = td;
    c.ac_table = ta;
    scan.components = static_cast<uint8_t>(scan.components | (1u << index));
    in_scan[k] = static_cast<uint8_t>(index);
  }
  if (ns > 1) {
    uint32_t blocks = 0;
    for (uint32_t k = 0; k < ns; ++k) blocks += uint32_t{f.components[in_scan[k]].h} * f.components[in_scan[k]].v;
    if (blocks > 10) [[unlikely]] return SklJpegVerdict::Invalid;   // B.2.3: at most ten blocks in an MCU
  }
  const uint8_t ss = r.u8(), se = r.u8(), ah_al = r.u8();
  if (!r.ok() || ss != 0 || se != 63 || ah_al != 0) [[unlikely]] return SklJpegVerdict::Invalid;   // sequential: the whole block, no
                                                                                                    // successive approximation
  // The tables in force for this scan into the engine's slots and matrices (B.2.4: a table is used as defined when its scan starts).
  for (uint32_t k = 0; k < ns; ++k) {
    const uint32_t index = in_scan[k];
    const SklJpegComponent& c = f.components[index];
    s.coded[index] = true;
    bool fits = true;
    for (uint32_t i = 0; i < 64; ++i) {
      const uint16_t q = s.quant[c.quant_table][i];
      fits = fits && q <= 255;
      f.quant[index][kZigzag[i]] = static_cast<uint8_t>(q);
    }
    const SklJpegHuffman& dc = s.dc[c.dc_table];
    const SklJpegHuffman& ac = s.ac[c.ac_table];
    fits = fits && dc_fits_engine(dc) && ac_fits_engine(ac);
    const uint32_t slot = index == 0 ? 0 : 1;
    if (s.slot_set[slot]) {
      fits = fits && same_table(f.dc[slot], dc) && same_table(f.ac[slot], ac);   // Cb and Cr share the engine's second pair
    } else {
      f.dc[slot] = dc;
      f.ac[slot] = ac;
      s.slot_set[slot] = true;
    }
    if (!fits) s.cpu = true;
  }
  scan.count = ns;
  scan.restart_interval = s.restart_interval;
  if (ns > 1) {
    scan.mcus = ceil_div(f.width, 8u * f.max_h) * ceil_div(f.height, 8u * f.max_v);
  } else {
    const SklJpegComponent& c = f.components[in_scan[0]];
    scan.mcus = ceil_div(ceil_div(f.width * c.h, f.max_h), 8) * ceil_div(ceil_div(f.height * c.v, f.max_v), 8);
  }
  // The entropy-coded data.
  const uint64_t data = header_start + segment.size();
  uint64_t at = data;
  while (at + 1 < file.size()) {
    if (file[at] == 0xFF) {
      const uint8_t next = file[at + 1];
      if (next != 0x00 && !(next >= kRst0 && next <= kRst7) && next != 0xFF) break;
      at += next == 0xFF ? 1 : 2;
      continue;
    }
    ++at;
  }
  if (at + 1 >= file.size()) at = file.size();   // the data runs to the end of the file
  if (at - data > 0xFFFFFFFFull) [[unlikely]] return SklJpegVerdict::Invalid;
  scan.offset = static_cast<uint32_t>(data);
  scan.length = static_cast<uint32_t>(at - data);
  ++f.scan_count;
  *end = at;
  return SklJpegVerdict::Engine;
}

// The Y-tiled position of byte `x` of `row` (rows of the whole surface).
inline uint64_t tiled_at(const SklJpegLayout& layout, uint32_t plane, uint32_t x, uint32_t y) {
  return intel_mfx::y_tile_offset(layout.pitch, x, layout.plane_offset_rows[plane] + y);
}

// `count` samples of a plane's row into `out`, 16 bytes (one tile row piece) at a time.
void read_row(ConstByteView tiled, const SklJpegLayout& layout, uint32_t plane, uint32_t y, ByteView out) {
  const uint32_t count = static_cast<uint32_t>(out.size());
  for (uint32_t x = 0; x < count; x += 16) {
    const uint32_t n = count - x < 16 ? count - x : 16;
    out.subview(x, n).copy_from(tiled.subview(tiled_at(layout, plane, x, y), n));
  }
}

// --- The commands (Commands companion).

// One of the shared builders (VideoCodec/Intel/IntelMfxCommands) into the packet builder's writer.
template <typename Emit>
void shared_command(PacketBuilder& b, Emit&& emit) {
  uint32_t dwords[96];
  intel_mfx::DwordWriter d{ArrayView<uint32_t>(dwords)};
  emit(d);
  if (!d.ok()) [[unlikely]] {
    b.raw(MemStatus::BadArgument);
    return;
  }
  if (!b.ok()) return;
  b.raw(b.writer().emit(ArrayView<const uint32_t>(dwords, d.count())) ? MemStatus::Ok : MemStatus::NoSpace);
}

void emit_surface_state(PacketBuilder& b, const SklJpegFrame& f, const SklJpegLayout& layout) {
  using C = packet::MfxSurfaceState;
  b.begin<C>();
  b.set(C::kSurfaceId, C::kSurfaceIdReferencePicture);
  b.set(C::kWidth, f.width - 1);
  b.set(C::kHeight, f.height - 1);
  b.set(C::kTileWalk, C::kTileWalkYmajor);
  b.set(C::kTiledSurface, 1);
  b.set(C::kSurfacePitch, layout.pitch - 1);
  b.set(C::kInterleaveChroma, 0);   // three planes
  const bool grey = f.chroma == SklJpegChroma::Yuv400;
  b.set(C::kSurfaceFormat, grey ? C::kSurfaceFormatY8Unorm : C::kSurfaceFormatPlanar4208);
  b.set(C::kYOffsetForUCb, grey ? 0 : layout.plane_offset_rows[1]);
  b.set(C::kYOffsetForVCr, grey ? 0 : layout.plane_offset_rows[2]);
}

void emit_pic_state(PacketBuilder& b, const SklJpegFrame& f) {
  using C = packet::MfxJpegPicState;
  b.begin<C>();
  b.set(C::kInputFormatYuv, static_cast<uint64_t>(f.chroma));
  b.set(C::kRotation, 0);
  b.set(C::kFrameWidthInBlocks, f.width_blocks - 1);
  b.set(C::kFrameHeightInBlocks, f.height_blocks - 1);
}

void emit_huffman(PacketBuilder& b, uint32_t slot, const SklJpegHuffman& dc, const SklJpegHuffman& ac) {
  using C = packet::MfxJpegHuffTableState;
  b.begin<C>(kJpegHuffTableDwords);
  b.set(C::kHuffmanTableId, slot);
  // Byte fields four to a dword: DC_BITS from dword 2, DC_HUFFVAL from 5, AC_BITS from 8, AC_HUFFVAL from 12 (its last two bytes,
  // AC_HUFFVAL2, in dword 52). The companion's AC_BITS entries are bytes as well (the group's stride; status file).
  auto byte_at = [&](uint32_t first_dword, uint32_t i, uint8_t value) {
    b.set(packet::Field{static_cast<uint8_t>(first_dword + i / 4), static_cast<uint8_t>((i % 4) * 8), 8}, value);
  };
  for (uint32_t i = 0; i < kJpegDcBitsLengths; ++i) byte_at(C::kGroup0.dword, i, dc.bits[i]);
  for (uint32_t i = 0; i < kJpegDcValues; ++i) byte_at(C::kGroup1.dword, i, i < dc.count ? dc.values[i] : 0);
  for (uint32_t i = 0; i < 16; ++i) byte_at(C::kGroup2.dword, i, ac.bits[i]);
  for (uint32_t i = 0; i < kJpegAcValues; ++i) byte_at(C::kGroup3.dword, i, i < ac.count ? ac.values[i] : 0);
}

void emit_bsd_object(PacketBuilder& b, const SklJpegScan& scan) {
  using C = packet::MfdJpegBsdObject;
  b.begin<C>();
  b.set(C::kIndirectDataLength, scan.length);
  b.set_address(C::kIndirectDataStartAddress, scan.offset);
  b.set(C::kScanVerticalPosition, 0);
  b.set(C::kScanHorizontalPosition, 0);
  b.set(C::kMcuCount, scan.mcus);
  b.set(C::kScanComponents, scan.components);
  b.set(C::kInterleaved, scan.count > 1);
  b.set(C::kRestartInterval, scan.restart_interval);
}

}  // namespace

SklJpegVerdict jpeg_parse(ConstByteView file, SklJpegFrame* out) {
  if (!out) [[unlikely]] return SklJpegVerdict::Invalid;
  *out = SklJpegFrame{};
  SklJpegFrame& f = *out;
  ParseState s;
  if (file.size() < 4 || file[0] != 0xFF || file[1] != kSoi) [[unlikely]] return SklJpegVerdict::Invalid;
  uint64_t at = 2;
  bool cpu = false, ended = false;
  while (!ended) {
    if (at >= file.size()) break;   // no EOI: what the file has is used
    if (file[at] != 0xFF) [[unlikely]] return SklJpegVerdict::Invalid;
    while (at < file.size() && file[at] == 0xFF) ++at;   // fill bytes (B.1.1.2)
    if (at >= file.size()) [[unlikely]] return SklJpegVerdict::Invalid;
    const uint8_t code = file[at++];
    if (code == kEoi) {
      ended = true;
      continue;
    }
    if (code == kTem) continue;
    if (code == kSoi || code == 0x00 || (code >= kRst0 && code <= kRst7)) [[unlikely]] return SklJpegVerdict::Invalid;
    if (file.size() - at < 2) [[unlikely]] return SklJpegVerdict::Invalid;
    const uint32_t length = uint32_t{file[at]} << 8 | file[at + 1];
    if (length < 2 || length - 2 > file.size() - at - 2) [[unlikely]] return SklJpegVerdict::Invalid;
    const uint64_t body = at + 2;
    const ConstByteView segment = file.subview(body, length - 2);
    at = body + segment.size();
    SklJpegVerdict v = SklJpegVerdict::Engine;
    if (code == kSof0 || code == kSof1) {
      v = parse_sof(code, segment, s, f);
    } else if (is_other_sof(code) || code == kDac || code == kDnl) {
      return SklJpegVerdict::Cpu;   // progressive, lossless, arithmetic coding or a height given by DNL: the CPU decoder's
    } else if (code == kDht) {
      v = parse_dht(segment, s);
    } else if (code == kDqt) {
      v = parse_dqt(segment, s);
    } else if (code == kDri) {
      if (segment.size() != 2) [[unlikely]] return SklJpegVerdict::Invalid;
      s.restart_interval = static_cast<uint16_t>(uint32_t{segment[0]} << 8 | segment[1]);
    } else if (code == kSos) {
      if (cpu) return SklJpegVerdict::Cpu;   // the frame is the CPU decoder's already
      v = parse_sos(file, body, segment, s, f, &at);
    }
    // Anything else (APPn, COM, the reserved codes) is skipped by its length.
    if (v == SklJpegVerdict::Invalid) [[unlikely]] return v;
    if (v == SklJpegVerdict::Cpu) cpu = true;
  }
  if (!s.frame || f.scan_count == 0) [[unlikely]] return cpu && s.frame ? SklJpegVerdict::Cpu : SklJpegVerdict::Invalid;
  if (cpu || s.cpu) return SklJpegVerdict::Cpu;
  for (uint32_t i = 0; i < f.component_count; ++i)
    if (!s.coded[i]) return SklJpegVerdict::Cpu;   // a component no scan codes: left to the CPU decoder to judge
  return SklJpegVerdict::Engine;
}

bool jpeg_layout(const SklJpegFrame& f, SklJpegLayout* out) {
  if (!out || f.width == 0 || f.height == 0 || f.width > kJpegMaxSide || f.height > kJpegMaxSide ||
      (f.component_count != 1 && f.component_count != 3)) [[unlikely]] {
    return false;
  }
  SklJpegLayout l;
  // The frame padded to whole MCUs, and at least the blocks MFX_JPEG_PIC_STATE gives the engine.
  const uint32_t mcu_w = 8u * f.max_h, mcu_h = 8u * f.max_v;
  uint32_t padded_w = align_up(f.width, mcu_w), padded_h = align_up(f.height, mcu_h);
  padded_w = padded_w > f.width_blocks * 8 ? padded_w : f.width_blocks * 8;
  padded_h = padded_h > f.height_blocks * 8 ? padded_h : f.height_blocks * 8;
  padded_w = align_up(padded_w, mcu_w);
  padded_h = align_up(padded_h, mcu_h);
  l.pitch = align_up(padded_w, 128);   // a Y tile is 128 bytes wide
  l.planes = f.component_count;
  uint32_t rows = 0;
  for (uint32_t p = 0; p < l.planes; ++p) {
    const SklJpegComponent& c = f.components[p];
    l.plane_width[p] = padded_w * c.h / f.max_h;
    l.plane_rows[p] = padded_h * c.v / f.max_v;
    l.plane_offset_rows[p] = rows;
    rows += align_up(l.plane_rows[p], 32);   // a Y tile is 32 rows tall
  }
  // MFX_SURFACE_STATE: the Cb offset is 15 bits, the Cr offset 16.
  if (l.plane_offset_rows[1] >= (1u << 15) || l.plane_offset_rows[2] >= (1u << 16)) [[unlikely]] return false;
  l.size = uint64_t{l.pitch} * rows;
  *out = l;
  return true;
}

bool jpeg_to_i420(ConstByteView tiled, const SklJpegLayout& layout, const SklJpegFrame& f, const VideoFrameBuffer& out) {
  const VideoFormat& fmt = out.format();
  if (!out.valid() || fmt.pixel_format != PixelFormat::I420 || fmt.width != f.width || fmt.height != f.height || tiled.size() < layout.size ||
      layout.planes != f.component_count || f.width > layout.plane_width[0] || f.height > layout.plane_rows[0]) [[unlikely]] {
    return false;
  }
  for (uint32_t y = 0; y < f.height; ++y) read_row(tiled, layout, 0, y, out.plane(0).subview(uint64_t{y} * fmt.plane_stride(0), f.width));
  const uint32_t cw = fmt.chroma_width(), ch = fmt.chroma_height();
  const ByteView u = out.plane(1), v = out.plane(2);
  const uint32_t us = fmt.plane_stride(1), vs = fmt.plane_stride(2);
  if (f.component_count == 1) {
    for (uint32_t y = 0; y < ch; ++y) {
      u.subview(uint64_t{y} * us, cw).fill(kGrey);
      v.subview(uint64_t{y} * vs, cw).fill(kGrey);
    }
    return true;
  }
  const SklJpegComponent& c = f.components[1];
  if (c.h * 2 == f.max_h && c.v * 2 == f.max_v) {
    // 4:2:0: the planes are the output's chroma.
    for (uint32_t y = 0; y < ch; ++y) {
      read_row(tiled, layout, 1, y, u.subview(uint64_t{y} * us, cw));
      read_row(tiled, layout, 2, y, v.subview(uint64_t{y} * vs, cw));
    }
    return true;
  }
  // Each output chroma sample: the mean of the native samples under its 2 x 2 pixels (each pixel's sample: the one whose area holds it).
  const uint32_t last_x = f.width - 1, last_y = f.height - 1;
  for (uint32_t cy = 0; cy < ch; ++cy) {
    const uint32_t py0 = 2 * cy, py1 = 2 * cy + 1 <= last_y ? 2 * cy + 1 : last_y;
    const uint32_t sy0 = py0 * c.v / f.max_v, sy1 = py1 * c.v / f.max_v;
    for (uint32_t cx = 0; cx < cw; ++cx) {
      const uint32_t px0 = 2 * cx, px1 = 2 * cx + 1 <= last_x ? 2 * cx + 1 : last_x;
      const uint32_t sx0 = px0 * c.h / f.max_h, sx1 = px1 * c.h / f.max_h;
      for (uint32_t p = 1; p < 3; ++p) {
        const uint32_t sum = uint32_t{tiled[tiled_at(layout, p, sx0, sy0)]} + tiled[tiled_at(layout, p, sx1, sy0)] +
                             tiled[tiled_at(layout, p, sx0, sy1)] + tiled[tiled_at(layout, p, sx1, sy1)];
        const uint8_t mean = static_cast<uint8_t>((sum + 2) / 4);
        if (p == 1) u[uint64_t{cy} * us + cx] = mean;
        else v[uint64_t{cy} * vs + cx] = mean;
      }
    }
  }
  return true;
}

// --- The session.

IntelSklJpegDecoder::IntelSklJpegDecoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared,
                                         const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), session_(allocator, shared), cpu_(allocator), i420_(allocator), out_(allocator) {}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklJpegDecoder::~IntelSklJpegDecoder() { session_.detach(); }

bool IntelSklJpegDecoder::prepare() {
  if (prepared_) return true;
  if (!config_.codec_config.empty()) [[unlikely]] return false;   // (MJPEG has no configuration record)
  if (!session_.attach(*this)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

void IntelSklJpegDecoder::release_engine() {
  surface_.release();
  wa_surface_.release();
  wa_bits_.release();
  wa_rows_.release();
}

bool IntelSklJpegDecoder::prepare_workaround(IntelSklGt& gt) {
  if (wa_surface_.valid() && wa_bits_.valid() && wa_rows_.valid()) return true;
  if (!intel_mfx::nv12_tiled_layout(16, 16, &wa_layout_)) [[unlikely]] return false;
  if (session_.ensure_buffer(gt, wa_surface_, wa_layout_.size) != MemStatus::Ok ||
      session_.ensure_buffer(gt, wa_bits_, sizeof(kJpegWorkaroundSlice) + SklVideoSession::kBitstreamPadding) != MemStatus::Ok ||
      session_.ensure_buffer(gt, wa_rows_, kWorkaroundRowBytes) != MemStatus::Ok) [[unlikely]] {
    return false;
  }
  wa_bits_.view().fill(0);
  wa_bits_.view().copy_from(ConstByteView(kJpegWorkaroundSlice, sizeof(kJpegWorkaroundSlice)));
  wa_bits_.clean();
  return true;
}

bool IntelSklJpegDecoder::engine_picture(IntelSklGt& gt, ConstByteView file) {
  using namespace intel_mfx;
  // An earlier picture that timed out still owns the memory: nothing of it is touched until the GT ended it.
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  SklJpegLayout layout;
  if (!jpeg_layout(frame_, &layout)) [[unlikely]] return false;
  if (session_.ensure_buffer(gt, surface_, layout.size) != MemStatus::Ok) [[unlikely]] return false;
  layout_ = layout;
  if (!prepare_workaround(gt)) [[unlikely]] return false;
  uint64_t bytes = 0;
  const ConstByteView pieces[1] = {file};
  if (session_.upload_bitstream(gt, ArrayView<const ConstByteView>(pieces), &bytes) != MemStatus::Ok) [[unlikely]] return false;
  const uint32_t mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kJobDwords, &space) != MemStatus::Ok) [[unlikely]] return false;
  intel_mem::IntelMemCommandWriter w(space);
  PacketBuilder b(w);

  // Media 2.2's workaround: steps 1-10 of 2.1 for the built-in slice (no phantom slice, no reference lists, no weights).
  {
    AvcBuffers wa;
    wa.current_picture = wa_surface_.address();
    wa.deblocking_enabled = false;   // the slice turns the filter off: the pre-deblocking output
    wa.intra_row_store = wa_rows_.address();
    wa.deblocking_row_store = wa_rows_.address() + 1024;
    wa.bsd_mpc_row_store = wa_rows_.address() + 2048;
    wa.mpr_row_store = wa_rows_.address() + 3072;
    wa.bitstream = wa_bits_.address();
    wa.mocs = mocs;
    AvcPicture p;
    p.width_in_mbs = 1;
    p.height_in_mbs = 1;
    AvcSlice s;
    s.slice_type = 2;
    s.last_slice = true;
    s.disable_deblocking_filter_idc = 1;
    s.slice_qp = kJpegWorkaroundQp;
    s.data_size = sizeof(kJpegWorkaroundSlice);
    s.data_offset = 0;
    s.first_mb_bit_offset = kJpegWorkaroundMbBit;
    uint8_t flat[64];
    ByteView(flat).fill(16);
    shared_command(b, [](DwordWriter& d) { emit_mi_flush(d); });
    shared_command(b, [](DwordWriter& d) { emit_pipe_mode_select(d, kFormatAvc, false, true); });
    shared_command(b, [&](DwordWriter& d) { emit_surface_state(d, 16, 16, wa_layout_); });
    shared_command(b, [&](DwordWriter& d) { emit_pipe_buf_addr_state(d, wa); });
    shared_command(b, [&](DwordWriter& d) { emit_ind_obj_base_addr_state(d, wa.bitstream, mocs); });
    shared_command(b, [&](DwordWriter& d) { emit_bsp_buf_base_addr_state(d, wa); });
    shared_command(b, [](DwordWriter& d) { emit_avc_picid_state(d); });
    shared_command(b, [&](DwordWriter& d) { emit_avc_img_state(d, p); });
    shared_command(b, [&](DwordWriter& d) { emit_qm_state(d, kQmAvc4x4Intra, ConstByteView(flat, 48)); });
    shared_command(b, [&](DwordWriter& d) { emit_qm_state(d, kQmAvc4x4Inter, ConstByteView(flat, 48)); });
    shared_command(b, [&](DwordWriter& d) { emit_qm_state(d, kQmAvc8x8Intra, ConstByteView(flat, 64)); });
    shared_command(b, [&](DwordWriter& d) { emit_qm_state(d, kQmAvc8x8Inter, ConstByteView(flat, 64)); });
    shared_command(b, [&](DwordWriter& d) { emit_avc_directmode_state(d, wa); });
    shared_command(b, [&](DwordWriter& d) { emit_avc_slice_state(d, p, s); });
    shared_command(b, [&](DwordWriter& d) { emit_avc_bsd_object(d, s); });
  }

  // The JPEG job of 2.2.
  AvcBuffers jb;
  jb.current_picture = surface_.address();
  jb.deblocking_enabled = false;   // the pre-deblocking output (JPEG has no in-loop filter)
  jb.bitstream = session_.bitstream_address();
  jb.mocs = mocs;
  shared_command(b, [](DwordWriter& d) { emit_mi_flush(d); });
  shared_command(b, [](DwordWriter& d) { emit_pipe_mode_select(d, 3 /* JPEG */, false, true); });
  emit_surface_state(b, frame_, layout_);
  shared_command(b, [&](DwordWriter& d) { emit_pipe_buf_addr_state(d, jb); });
  shared_command(b, [&](DwordWriter& d) { emit_ind_obj_base_addr_state(d, jb.bitstream, mocs); });
  shared_command(b, [&](DwordWriter& d) { emit_bsp_buf_base_addr_state(d, jb); });   // (no row stores)
  emit_pic_state(b, frame_);
  for (uint32_t c = 0; c < frame_.component_count; ++c) {
    shared_command(b, [&](DwordWriter& d) { emit_qm_state(d, c, ConstByteView(frame_.quant[c], 64)); });
  }
  for (uint32_t slot = 0; slot < frame_.slots; ++slot) emit_huffman(b, slot, frame_.dc[slot], frame_.ac[slot]);
  for (uint32_t k = 0; k < frame_.scan_count; ++k) emit_bsd_object(b, frame_.scans[k]);
  if (!b.ok()) [[unlikely]] return false;

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, w.count(), &status);
  if (st != MemStatus::Ok) [[unlikely]] return false;   // a timed-out picture's memory stays the engine's (see quiescent())
  last_status_ = status;
  if (status.error_flags != 0) ++flagged_;   // the engine concealed what it could not decode; the picture is kept
  surface_.invalidate();
  // The picture as I420 (straight into the output when that is what is asked for), then converted.
  const bool direct = config_.output == PixelFormat::I420;
  VideoFrameBuffer& planar = direct ? out_ : i420_;
  if (!planar.allocate({frame_.width, frame_.height, PixelFormat::I420}) || !jpeg_to_i420(surface_.view(), layout_, frame_, planar)) [[unlikely]] {
    return false;
  }
  if (!direct && (!out_.allocate({frame_.width, frame_.height, config_.output}) || !convert_frame(i420_.frame(), out_))) [[unlikely]] return false;
  return true;
}

bool IntelSklJpegDecoder::cpu_picture(ConstByteView file) {
  return cpu_.decode(file) && out_.allocate({cpu_.width(), cpu_.height(), config_.output}) && cpu_.output(out_);
}

SubmitResult IntelSklJpegDecoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  const SklJpegVerdict verdict = jpeg_parse(packet.data, &frame_);
  bool done = false;
  if (verdict == SklJpegVerdict::Engine) {
    {
      SklVideoLease lease(*shared_, session_);
      done = lease.usable() && engine_picture(lease.gt(), packet.data);
    }
    if (done) ++decoded_;
    else ++failed_;
  } else if (verdict == SklJpegVerdict::Cpu) {
    ++cpu_files_;
  }
  if (!done && (verdict == SklJpegVerdict::Invalid || !cpu_picture(packet.data))) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  pts_ = packet.pts_us;
  pending_ = true;
  return SubmitResult::Accepted;
}

bool IntelSklJpegDecoder::receive(VideoFrame* frame) {
  if (!pending_) return false;
  pending_ = false;
  *frame = out_.frame(pts_, true);
  ++stats_.frames;
  return true;
}

VideoCodecStatistics IntelSklJpegDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += flagged_;
  return s;
}

}  // namespace hardware::intel_skl
