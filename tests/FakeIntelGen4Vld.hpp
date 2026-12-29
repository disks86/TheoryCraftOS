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

// Host tests only: the media pipeline of the 965GM, G4X and Ironlake in VLD mode, as docs/Hardware/Intel/Gen4Gen5.Media.md 2 and 3.1
// describe it, for the test of the unit's MPEG-2 session (IntelGen4Mpeg2Decoder). It runs a render-ring batch the way the command
// streamer would: it follows PIPELINE_SELECT, STATE_BASE_ADDRESS, URB_FENCE, MEDIA_STATE_POINTERS, CS_URB_STATE and CONSTANT_BUFFER,
// reads VFE_STATE, VLD_STATE, the interface descriptors, the binding table and the surface states from GPU memory through the GTT, and for
// every MEDIA_OBJECT in VLD mode parses the slice's macroblocks (ISO/IEC 13818-2 6.2.5 and 7.1 to 7.6.3: macroblock modes, quantiser
// updates, motion vectors with their predictors, coded block patterns, intra DC prediction, the B.14/B.15 coefficients and the inverse
// scan), selects the kernel through the remap table (Media 3.1 selector table), builds the thread payload of 3.1 (r0 the header, the
// CURBE constants from r1, then R1 and the coefficients) and runs the kernel on the media thread model (FakeIntelGen4MediaThread.hpp)
// with the surfaces of the binding table. Skipped macroblocks become the prediction threads 7.6.6 describes.
//
// Assumptions of this model (the document does not give them in this detail):
//   - The first macroblock of a slice is at the slice position of MEDIA_OBJECT; its macroblock_address_increment is read and not added.
//   - R1.0's motion type is the code of the bitstream (frame pictures: 1 field, 2 frame; field pictures: 1 field, 2 16x8); skipped
//     macroblocks carry frame (frame pictures) or field (field pictures, own parity) prediction, with zero vectors in P pictures and
//     PMV[0] in B pictures (7.6.6).
//   - Dual prime (7.6.3.6) becomes bidirectional field prediction from the forward frame (Media 3.1 says the VFE converts it; the order
//     of the vectors is this model's): in frame pictures each field's forward vector reads the field of its own parity and its backward
//     vector the other one (the derived vector); in field pictures the forward vector is the derived one, reading the field of the other
//     parity (in a second field the first field of the current frame, which the kernel reads from the destination), and the backward
//     vector the coded one, reading the field of the same parity.
//   - The VLD_STATE bit 11 of a field P picture marks the second field (R1.0 bit 27); in other pictures R1.0 bit 27 is 0.
//   - The render cache is written back at MI_FLUSH: the destination planes go back to memory there.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <memory>
#include <vector>
#include "FakeIntelGen4MediaThread.hpp"
#include "FakeIntelGen4Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4MediaTables.hpp"

namespace fake_intel_gen4_vld {

namespace ig = hardware::intel_gen4;
using fake_intel_gen4_media::MediaThread;
using fake_intel_gen4_media::Plane;
using fake_intel_eu_shader::Placed;
using fake_intel_gen4_render::Memory;

namespace tables {
#include "Hardware/VideoCodec/Software/Mpeg2Tables.inc"
}

struct Stats {
  uint32_t batches = 0, slices = 0, threads = 0, skipped = 0, intra = 0, field_dct = 0, field_slices = 0, second_fields = 0, dual_prime = 0, truncated = 0;
  uint32_t selector_use[16] = {};
};

// A bit reader over GPU memory: reads past the slice's length give zeros.
class Bits {
 public:
  Bits(const Memory& m, uint32_t start, uint32_t bytes, uint32_t bit) : m_(m), start_(start), bytes_(bytes), pos_(bit) {}
  uint32_t peek(uint32_t n) const {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v = (v << 1) | bit_at(pos_ + i);
    return v;
  }
  uint32_t get(uint32_t n) {
    const uint32_t v = peek(n);
    pos_ += n;
    return v;
  }
  bool past_end() const { return pos_ > uint64_t{bytes_} * 8; }
  bool exhausted() const { return pos_ + 24 > uint64_t{bytes_} * 8; }
  bool at_slice_end() const { return pos_ >= uint64_t{bytes_} * 8 || peek(23) == 0; }

 private:
  uint32_t bit_at(uint64_t p) const {
    if (p >= uint64_t{bytes_} * 8) return 0;
    const uint8_t* b = m_.byte(start_ + uint32_t(p >> 3));
    return b ? (*b >> (7 - (p & 7))) & 1u : 0u;
  }
  const Memory& m_;
  uint32_t start_, bytes_;
  uint64_t pos_;
};

// A VLC table as (code, length, value) rows, decoded by matching the longest prefix that fits.
struct Vlc {
  uint16_t code;
  uint8_t bits;
  int16_t value;
};
inline bool read_vlc(Bits& b, const Vlc* table, size_t n, int16_t* value) {
  for (size_t i = 0; i < n; ++i)
    if (b.peek(table[i].bits) == table[i].code) {
      b.get(table[i].bits);
      *value = table[i].value;
      return true;
    }
  return false;
}

// B.2, B.3, B.4: macroblock_type as flags: 1 quant, 2 forward, 4 backward, 8 pattern, 16 intra.
enum : int16_t { kQuant = 1, kForward = 2, kBackward = 4, kPattern = 8, kIntra = 16 };
constexpr Vlc kMbTypeI[] = {{1, 1, kIntra}, {1, 2, kIntra | kQuant}};
constexpr Vlc kMbTypeP[] = {{1, 1, kForward | kPattern}, {1, 2, kPattern},        {1, 3, kForward},
                            {3, 5, kIntra},             {2, 5, kQuant | kForward | kPattern}, {1, 5, kQuant | kPattern},
                            {1, 6, kIntra | kQuant}};
constexpr Vlc kMbTypeB[] = {{2, 2, kForward | kBackward},
                            {3, 2, kForward | kBackward | kPattern},
                            {2, 3, kBackward},
                            {3, 3, kBackward | kPattern},
                            {2, 4, kForward},
                            {3, 4, kForward | kPattern},
                            {3, 5, kIntra},
                            {2, 5, kQuant | kForward | kBackward | kPattern},
                            {3, 6, kQuant | kForward | kPattern},
                            {2, 6, kQuant | kBackward | kPattern},
                            {1, 6, kIntra | kQuant}};

struct Picture {
  uint32_t f_code[2][2] = {};
  uint32_t dc_precision = 0, structure = 3, coding_type = 1;
  bool second_field = false, top_field_first = false, frame_pred_frame_dct = false, concealment = false, q_scale_type = false, intra_vlc = false, alternate = false;
  uint8_t remap[16] = {};
};

class VldModel {
 public:
  VldModel(ig::Group group, Memory& memory) : group_(group), gen_(ig::gen_index(group)), mem_(memory) {}

  bool run(const std::vector<uint32_t>& batch) {
    ++stats_.batches;
    size_t i = 0;
    while (i < batch.size()) {
      const uint32_t h = batch[i];
      const uint32_t type = h >> 29;
      uint32_t len = 1;
      if (type == 0) {
        const uint32_t op = (h >> 23) & 0x3F;
        if (op == 0x0A) return flush();   // MI_BATCH_BUFFER_END
        if (op == 0x04 && !flush()) return false;   // MI_FLUSH: the render cache written back
        len = op < 0x10 ? 1u : (h & 0x3Fu) + 2u;
      } else if (type == 3) {
        const uint32_t slot = ig::gen_slot(gen_), top = h & 0xFFFF0000u;
        if (top == ig::cmd::PipelineSelect::kHeader[slot]) {
          media_ = (h & 3u) == 1;
          fence_seen_ = false;
          ++i;
          continue;
        }
        len = top == ig::media::kMediaObjectHeader ? (h & 0xFFFFu) + 2u : (h & 0xFFu) + 2u;
      } else {
        return fail("a command of an unknown client");
      }
      if (i + len > batch.size()) return fail("a command running past the batch");
      std::vector<uint32_t> c(batch.begin() + long(i), batch.begin() + long(i + len));
      if (type == 3 && !command(c)) return false;
      i += len;
    }
    return fail("a batch without MI_BATCH_BUFFER_END");
  }
  const char* error() const { return error_; }
  const Stats& stats() const { return stats_; }

 private:
  bool fail(const char* why) {
    if (!error_) error_ = why;
    return false;
  }
  template <size_t N>
  bool is(const std::vector<uint32_t>& c, const uint32_t (&header)[N]) const {
    const uint32_t want = header[ig::gen_slot(gen_)];
    return want != 0 && (c[0] & 0xFFFF0000u) == (want & 0xFFFF0000u);
  }
  uint64_t field(const std::vector<uint32_t>& c, const ig::GenField& f) const {
    return ig::unpack(ArrayView<const uint32_t>(c.data(), c.size()), gen_, f);
  }
  std::vector<uint32_t> read(uint32_t address, uint32_t dwords) {
    std::vector<uint32_t> out(dwords, 0);
    for (uint32_t k = 0; k < dwords; ++k) out[k] = mem_.r32(address + 4 * k);
    return out;
  }

  bool command(const std::vector<uint32_t>& c) {
    namespace cm = ig::cmd;
    namespace md = ig::media;
    if (is(c, cm::StateBaseAddress::kHeader)) {
      if (!fence_seen_ && media_) return fail("STATE_BASE_ADDRESS before the URB_FENCE of the media pipeline (2.2 step 2)");
      general_ = uint32_t(field(c, cm::StateBaseAddress::kGeneralStateBaseAddress)) << 12;
      surface_ = uint32_t(field(c, cm::StateBaseAddress::kSurfaceStateBaseAddress)) << 12;
      indirect_ = uint32_t(field(c, cm::StateBaseAddress::kIndirectObjectBaseAddress)) << 12;
      if (gen_ == ig::GenIndex::Ironlake) instruction_ = uint32_t(field(c, cm::StateBaseAddress::kInstructionBaseAddress)) << 12;
      sba_seen_ = true;
      return true;
    }
    if (is(c, cm::UrbFence::kHeader)) {
      if (media_) {
        if (fence_seen_) return fail("a second URB_FENCE in the media sequence (2.2 step 3)");
        fence_seen_ = true;
        vfe_fence_ = uint32_t(field(c, cm::UrbFence::kVfeFence));
        cs_fence_ = uint32_t(field(c, cm::UrbFence::kCsFence));
      }
      return true;
    }
    if (is(c, cm::CsUrbState::kHeader)) {
      cs_entries_ = uint32_t(field(c, cm::CsUrbState::kNumberOfUrbEntries));
      cs_rows_ = uint32_t(field(c, cm::CsUrbState::kUrbEntryAllocationSize)) + 1;
      return true;
    }
    if (is(c, cm::ConstantBuffer::kHeader)) {
      curbe_valid_ = field(c, cm::ConstantBuffer::kValid) != 0;
      curbe_ = uint32_t(field(c, cm::ConstantBuffer::kBufferStartingAddress)) << 6;
      curbe_rows_ = uint32_t(field(c, cm::ConstantBuffer::kBufferLength)) + 1;
      return true;
    }
    if ((c[0] & 0xFFFF0000u) == 0x70000000u) {   // MEDIA_STATE_POINTERS (Media 2.7)
      if (!media_ || !sba_seen_) return fail("MEDIA_STATE_POINTERS outside the media pipeline or before STATE_BASE_ADDRESS");
      if (c.size() < 3) return fail("a short MEDIA_STATE_POINTERS");
      extended_ = field(c, md::MediaStatePointers::kExtendedStatePresent) != 0;
      vld_ = general_ + (uint32_t(field(c, md::MediaStatePointers::kExtendedStatePointer)) << 5);
      vfe_ = general_ + (uint32_t(field(c, md::MediaStatePointers::kVfeStatePointer)) << 5);
      return true;
    }
    if ((c[0] & 0xFFFF0000u) == md::kMediaObjectHeader) return media_object(c);
    return true;   // 3D state of the transition, the loader's vertex state, STATE_SIP: not the media model's
  }

  // --- MEDIA_OBJECT in VLD mode --------------------------------------------------------------------------------------------------------

  bool media_object(const std::vector<uint32_t>& c) {
    namespace md = ig::media;
    if (!media_ || !fence_seen_) return fail("MEDIA_OBJECT outside the media pipeline");
    if (c.size() != 6) return fail("a VLD MEDIA_OBJECT is 6 dwords (3.1)");
    const std::vector<uint32_t> vfe = read(vfe_, 3);
    if (uint32_t(ig::unpack(ArrayView<const uint32_t>(vfe.data(), 3), gen_, md::VfeState::kMode)) != 1) return fail("MEDIA_OBJECT VLD without VLD mode");
    const uint32_t entries = uint32_t(ig::unpack(ArrayView<const uint32_t>(vfe.data(), 3), gen_, md::VfeState::kNumberOfUrbEntries));
    const uint32_t rows = uint32_t(ig::unpack(ArrayView<const uint32_t>(vfe.data(), 3), gen_, md::VfeState::kUrbEntryAllocationSize)) + 1;
    if (entries == 0 || entries * rows > vfe_fence_) return fail("the VFE's URB entries do not fit its fence");
    if (cs_fence_ < vfe_fence_ + cs_entries_ * cs_rows_) return fail("the constant entries do not fit the CS fence");
    if (!extended_) return fail("VLD mode without VLD_STATE");
    descriptors_ = general_ + (uint32_t(ig::unpack(ArrayView<const uint32_t>(vfe.data(), 3), gen_, md::VfeState::kInterfaceDescriptorBase)) << 4);
    // VLD_STATE by the bits of 3.1.
    const std::vector<uint32_t> v = read(vld_, 4);
    Picture p;
    p.f_code[1][1] = (v[0] >> 28) & 15;
    p.f_code[1][0] = (v[0] >> 24) & 15;
    p.f_code[0][1] = (v[0] >> 20) & 15;
    p.f_code[0][0] = (v[0] >> 16) & 15;
    p.dc_precision = (v[0] >> 14) & 3;
    p.structure = (v[0] >> 12) & 3;
    const bool bit11 = (v[0] >> 11) & 1;
    p.frame_pred_frame_dct = (v[0] >> 10) & 1;
    p.concealment = (v[0] >> 9) & 1;
    p.q_scale_type = (v[0] >> 8) & 1;
    p.intra_vlc = (v[0] >> 7) & 1;
    p.alternate = (v[0] >> 6) & 1;
    p.coding_type = (v[1] >> 9) & 3;
    for (uint32_t s = 0; s < 8; ++s) p.remap[s] = uint8_t((v[2] >> (4 * s)) & 15);
    for (uint32_t s = 0; s < 8; ++s) p.remap[8 + s] = uint8_t((v[3] >> (4 * s)) & 15);
    if (p.structure == 0 || p.coding_type == 0) return fail("VLD_STATE without a picture structure or coding type");
    p.second_field = p.structure != 3 && p.coding_type == 2 && bit11;
    p.top_field_first = p.structure == 3 && bit11;
    // MEDIA_OBJECT by the bits of 3.1.
    const uint32_t length = c[2] & 0x1FFFF, start = c[3] & 0x1FFFFFFF;
    const uint32_t hpos = (c[4] >> 24) & 0x7F, vpos = (c[4] >> 16) & 0x7F, count = (c[4] >> 8) & 0x7F, bit = c[4] & 7;
    const uint32_t qcode = (c[5] >> 24) & 0x1F;
    if (length == 0 || qcode == 0) return fail("a slice without data or quantiser");
    if (!mem_.in(indirect_ + start, length)) return fail("slice data outside memory");
    ++stats_.slices;
    stats_.field_slices += p.structure != 3;
    return slice(p, Bits(mem_, indirect_ + start, length, bit), hpos, vpos, count, qcode);
  }

  struct Mb {
    int16_t type = 0;
    uint32_t motion = 2;            // bitstream code (frame: 1 field, 2 frame; field: 1 field, 2 16x8)
    bool field_dct = false;
    uint32_t cbp = 0;
    int32_t mv[2][2][2] = {};       // [r][s][t]
    uint32_t select[2][2] = {};     // [r][s]
  };

  int32_t motion_component(Bits& b, uint32_t f_code, int32_t prediction) {
    int16_t code = 0;
    if (b.peek(1) == 1) {
      b.get(1);
    } else {
      bool found = false;
      for (uint32_t m = 1; m <= 16 && !found; ++m)
        if (b.peek(tables::kMotionCodeBits[m]) == tables::kMotionCodeCode[m]) {
          b.get(tables::kMotionCodeBits[m]);
          code = int16_t(b.get(1) ? -int32_t(m) : int32_t(m));
          found = true;
        }
      if (!found) {
        bad_ = "a motion_code that is not in B.10";
        return 0;
      }
    }
    const uint32_t r_size = f_code - 1;
    const int32_t f = 1 << r_size, high = 16 * f - 1, low = -16 * f, range = 32 * f;
    int32_t delta = code;
    if (f != 1 && code != 0) {
      const int32_t residual = int32_t(b.get(r_size));
      delta = ((code < 0 ? -code : code) - 1) * f + residual + 1;
      if (code < 0) delta = -delta;
    }
    int32_t v = prediction + delta;
    if (v < low) v += range;
    if (v > high) v -= range;
    return v;
  }

  // 6.2.5.2 and 7.6.3.1: the vectors of direction s.
  void motion_vectors(Bits& b, const Picture& p, Mb& mb, uint32_t s, int32_t (&pmv)[2][2][2]) {
    const bool frame_pic = p.structure == 3;
    uint32_t count = 1;
    bool field_format = !frame_pic;
    if (frame_pic && mb.motion == 1) count = 2, field_format = true;
    if (!frame_pic && mb.motion == 2) count = 2;
    if (mb.motion == 3) {
      dual_prime(b, p, mb, s, pmv);
      return;
    }
    for (uint32_t r = 0; r < count; ++r) {
      if (field_format) mb.select[r][s] = b.get(1);
      const uint32_t fh = p.f_code[s][0], fv = p.f_code[s][1];
      if (fh == 0 || fh > 9 || fv == 0 || fv > 9) {
        bad_ = "an f_code out of range";
        return;
      }
      mb.mv[r][s][0] = motion_component(b, fh, pmv[r][s][0]);
      pmv[r][s][0] = mb.mv[r][s][0];
      if (frame_pic && field_format) {
        mb.mv[r][s][1] = motion_component(b, fv, pmv[r][s][1] >> 1);
        pmv[r][s][1] = mb.mv[r][s][1] * 2;
      } else {
        mb.mv[r][s][1] = motion_component(b, fv, pmv[r][s][1]);
        pmv[r][s][1] = mb.mv[r][s][1];
      }
    }
    if (count == 1) {
      pmv[1][s][0] = pmv[0][s][0];
      pmv[1][s][1] = pmv[0][s][1];
    }
  }

  // 7.6.3.6: the coded vector, the differential, the derived vectors, as bidirectional field prediction (see the assumptions above).
  void dual_prime(Bits& b, const Picture& p, Mb& mb, uint32_t s, int32_t (&pmv)[2][2][2]) {
    const bool frame_pic = p.structure == 3;
    if (s != 0 || p.coding_type != 2) {
      bad_ = "dual prime outside the forward vectors of a P picture";
      return;
    }
    const uint32_t fh = p.f_code[0][0], fv = p.f_code[0][1];
    if (fh == 0 || fh > 9 || fv == 0 || fv > 9) {
      bad_ = "an f_code out of range";
      return;
    }
    auto dmvector = [&b]() -> int32_t { return b.get(1) ? (b.get(1) ? -1 : 1) : 0; };
    const int32_t x = motion_component(b, fh, pmv[0][0][0]);
    const int32_t dmx = dmvector();
    const int32_t y = motion_component(b, fv, frame_pic ? pmv[0][0][1] >> 1 : pmv[0][0][1]);
    const int32_t dmy = dmvector();
    pmv[0][0][0] = pmv[1][0][0] = x;
    pmv[0][0][1] = pmv[1][0][1] = frame_pic ? y * 2 : y;
    auto set = [&mb](uint32_t r, uint32_t dir, int32_t vx, int32_t vy, uint32_t select) {
      mb.mv[r][dir][0] = vx;
      mb.mv[r][dir][1] = vy;
      mb.select[r][dir] = select;
    };
    if (frame_pic) {
      int32_t m = p.top_field_first ? 1 : 3;
      const int32_t top_x = ((x * m + (x > 0)) >> 1) + dmx, top_y = ((y * m + (y > 0)) >> 1) + dmy - 1;   // top field from the bottom one
      m = 4 - m;
      const int32_t bot_x = ((x * m + (x > 0)) >> 1) + dmx, bot_y = ((y * m + (y > 0)) >> 1) + dmy + 1;   // bottom field from the top one
      set(0, 0, x, y, 0);
      set(0, 1, top_x, top_y, 1);
      set(1, 0, x, y, 1);
      set(1, 1, bot_x, bot_y, 0);
    } else {
      const uint32_t parity = p.structure == 2 ? 1u : 0u;
      const int32_t ox = ((x + (x > 0)) >> 1) + dmx, oy = ((y + (y > 0)) >> 1) + dmy + (p.structure == 1 ? -1 : 1);
      set(0, 0, ox, oy, 1u - parity);
      set(0, 1, x, y, parity);
    }
    mb.type = int16_t(mb.type | kBackward);
    mb.motion = 1;   // field prediction
    ++stats_.dual_prime;
  }

  // B.12 to B.15 and 7.2: one block's coefficients by raster position.
  bool block(Bits& b, const Picture& p, bool intra, uint32_t index, int32_t (&dc_pred)[3], int16_t (&qf)[64]) {
    memset(qf, 0, sizeof(qf));
    const uint8_t* scan = p.alternate ? tables::kAlternateScan : tables::kZigzagScan;
    uint32_t n = 0;
    if (intra) {
      const uint32_t cc = index < 4 ? 0 : index - 3;
      uint32_t size = 0;
      bool found = false;
      for (uint32_t s = 0; s < 12 && !found; ++s) {
        const uint16_t code = cc == 0 ? tables::kDcSizeLumaCode[s] : tables::kDcSizeChromaCode[s];
        const uint8_t bits = cc == 0 ? tables::kDcSizeLumaBits[s] : tables::kDcSizeChromaBits[s];
        if (b.peek(bits) == code) {
          b.get(bits);
          size = s;
          found = true;
        }
      }
      if (!found) return (bad_ = "a dct_dc_size not in B.12/B.13"), false;
      int32_t diff = 0;
      if (size != 0) {
        diff = int32_t(b.get(size));
        if (diff < (1 << (size - 1))) diff = diff + 1 - (1 << size);
      }
      dc_pred[cc] += diff;
      qf[0] = int16_t(dc_pred[cc]);
      n = 1;
    }
    const bool table1 = intra && p.intra_vlc;
    const uint16_t* codes = table1 ? tables::kDctTable1Code : tables::kDctTable0Code;
    const uint8_t* lens = table1 ? tables::kDctTable1Bits : tables::kDctTable0Bits;
    bool first = !intra;
    for (;;) {
      uint32_t run = 0;
      int32_t level = 0;
      if (first && b.peek(1) == 1) {   // B.14 note: the first coefficient of a non-intra block, "1s"
        b.get(1);
        run = 0;
        level = b.get(1) ? -1 : 1;
      } else {
        int found = -1;
        for (int k = 0; k < 113 && found < 0; ++k)
          if (lens[k] != 0 && b.peek(lens[k]) == codes[k]) found = k;
        if (found < 0) return (bad_ = "a DCT coefficient not in B.14/B.15"), false;
        b.get(lens[found]);
        if (found == 112) break;   // end of block
        if (found == 111) {        // escape: 6-bit run, 12-bit signed level
          run = b.get(6);
          level = int32_t(b.get(12));
          if (level >= 2048) level -= 4096;
          if (level == 0 || level == -2048) return (bad_ = "a forbidden escape level"), false;
        } else {
          run = tables::kDctRun[found];
          level = tables::kDctLevel[found];
          if (b.get(1)) level = -level;
        }
      }
      first = false;
      n += run;
      if (n >= 64) return (bad_ = "a coefficient past the block"), false;
      qf[scan[n]] = int16_t(level);
      ++n;
    }
    return true;
  }

  uint32_t selector(const Picture& p, const Mb& mb) const {
    // Media 3.1: frame pictures 1/2 forward frame/field, 4/5 backward, 6/7 both; field pictures 1/2 forward field/16x8, 4/5, 6/7;
    // 8..15 the same with field DCT (frame pictures).
    const bool fwd = mb.type & kForward, bwd = mb.type & kBackward;
    const bool frame_pic = p.structure == 3;
    if (mb.type & kIntra) return frame_pic && mb.field_dct ? 8u : 0u;
    const uint32_t alt = frame_pic ? (mb.motion == 1 ? 1u : 0u) : (mb.motion == 2 ? 1u : 0u);
    uint32_t s = (fwd && bwd ? 6u : (bwd ? 4u : 1u)) + alt;
    if (frame_pic && mb.field_dct) s += 8;
    return s;
  }

  bool thread(const Picture& p, const Mb& mb, uint32_t x, uint32_t y, uint32_t qcode, const int16_t (&qf)[6][64]) {
    namespace md = ig::media;
    const uint32_t sel = selector(p, mb);
    if (sel >= 16 || (p.structure != 3 && sel >= 8)) return fail("a selector the picture does not have");
    ++stats_.selector_use[sel];
    const uint32_t id_index = p.remap[sel];
    const uint32_t id_address = descriptors_ + id_index * 16;
    const std::vector<uint32_t> id = read(id_address, 4);
    const ArrayView<const uint32_t> idv(id.data(), 4);
    const uint32_t kernel = uint32_t(ig::unpack(idv, gen_, md::InterfaceDescriptor::kKernelStartPointer)) << 6;
    const uint32_t const_len = uint32_t(ig::unpack(idv, gen_, md::InterfaceDescriptor::kConstantUrbEntryReadLength));
    const uint32_t const_off = uint32_t(ig::unpack(idv, gen_, md::InterfaceDescriptor::kConstantUrbEntryReadOffset));
    const uint32_t bt = uint32_t(ig::unpack(idv, gen_, md::InterfaceDescriptor::kBindingTablePointer)) << 5;
    const uint32_t bt_entries = uint32_t(ig::unpack(idv, gen_, md::InterfaceDescriptor::kBindingTableEntryCount));
    const uint32_t kernel_base = gen_ == ig::GenIndex::Ironlake ? instruction_ : general_;
    const std::vector<Placed>* code = program(kernel_base + kernel);
    if (!code) return false;

    MediaThread th(ig::eu_generation(group_));
    auto& m = th.t.m;
    m.set_dword(0, 2, id_address - general_);
    m.set_dword(0, 4, bt);
    m.set_dword(0, 5, ++fftid_ & 0xFF);
    uint32_t reg = 1;
    if (const_len != 0) {
      if (!curbe_valid_ || cs_entries_ == 0) return fail("constants without a valid CONSTANT_BUFFER");
      if ((const_off + const_len) * 32 > curbe_rows_ * 64) return fail("a constant read past the CURBE");
      for (uint32_t k = 0; k < const_len * 8; ++k) m.set_dword(1 + k / 8, k % 8, mem_.r32(curbe_ + const_off * 32 + 4 * k));
      reg += const_len;
    }
    const bool intra = mb.type & kIntra, fwd = mb.type & kForward, bwd = mb.type & kBackward;
    uint32_t select = 0;
    for (uint32_t r = 0; r < 2; ++r)
      for (uint32_t s = 0; s < 2; ++s) select |= mb.select[r][s] << (r * 2 + s);
    m.set_dword(reg, 0, (select << 28) | (uint32_t(p.second_field) << 27) | ((mb.motion & 3u) << 24) | (uint32_t(mb.field_dct) << 21) |
                            (uint32_t(bwd) << 18) | (uint32_t(fwd) << 17) | (uint32_t(intra) << 16));
    m.set_dword(reg, 2, (p.coding_type << 18) | (p.structure << 16) | (p.dc_precision << 13) | ((mb.cbp & 0x3F) << 6) |
                            (uint32_t(p.q_scale_type) << 5) | qcode);
    m.set_dword(reg, 3, (y << 20) | (x << 4));
    for (uint32_t r = 0; r < 2; ++r)
      for (uint32_t s = 0; s < 2; ++s)
        m.set_dword(reg, 4 + r * 2 + s, (uint32_t(uint16_t(mb.mv[r][s][1])) << 16) | uint16_t(mb.mv[r][s][0]));
    uint32_t at = reg + 1;
    for (uint32_t blk = 0; blk < 6; ++blk) {
      if (!intra && !((mb.cbp >> (5 - blk)) & 1u)) continue;
      memcpy(&m.grf[at * 32], qf[blk], 128);
      at += 4;
    }
    if ((at - 1 - const_len) * 32 > 63u * 32) return fail("a payload past 63 registers");
    for (uint32_t r = at; r < 128; ++r)
      for (uint32_t d = 0; d < 8; ++d) m.set_dword(r, d, 0xDEADBEEFu ^ (r * 8 + d));
    // The binding table: surface states of 2D R8 planes.
    for (uint32_t e = 0; e < bt_entries; ++e) {
      const uint32_t ss = surface_ + mem_.r32(surface_ + bt + 4 * e);
      Plane* plane = surface(ss);
      if (!plane) return false;
      th.surfaces[e] = plane;
    }
    ++stats_.threads;
    stats_.second_fields += p.second_field;
    if (getenv("VLD_TRACE"))
      printf("      mb %u,%u sel %u type %d motion %u dct %u cbp %02x sel %x mv %d,%d %d,%d %d,%d %d,%d\n", x, y, sel, mb.type, mb.motion,
             mb.field_dct, mb.cbp, select, mb.mv[0][0][0], mb.mv[0][0][1], mb.mv[0][1][0], mb.mv[0][1][1], mb.mv[1][0][0], mb.mv[1][0][1],
             mb.mv[1][1][0], mb.mv[1][1][1]);
    if (!th.run(*code)) return fail(th.error ? th.error : "a kernel did not run to its end");
    if (th.writes != 3) return fail("a macroblock thread that did not write three blocks");
    return true;
  }

  const std::vector<Placed>* program(uint32_t address) {
    auto found = programs_.find(address);
    if (found != programs_.end()) return &found->second;
    std::vector<uint64_t> q;
    for (uint32_t a = address;; a += 8) {
      if (!mem_.in(a, 16)) return fail("a kernel running past memory"), nullptr;
      const uint64_t lo = uint64_t(mem_.r32(a)) | uint64_t(mem_.r32(a + 4)) << 32;
      const uint64_t hi = uint64_t(mem_.r32(a + 8)) | uint64_t(mem_.r32(a + 12)) << 32;
      if (lo == 0 && hi == 0) break;
      q.push_back(lo);
      if (q.size() > 65536) return fail("a kernel without end"), nullptr;
    }
    std::vector<Placed> code;
    if (!fake_intel_gen4_eu::decode_program(ig::eu_device(group_), q.data(), q.size(), code)) return fail("a kernel that does not decode"), nullptr;
    return &(programs_[address] = code);
  }

  // A surface by its state: loaded from memory once per batch, written back at the flush.
  Plane* surface(uint32_t state) {
    namespace rs = ig::state::RenderSurfaceState;
    const uint32_t n = rs::kDwords[ig::gen_slot(gen_)];
    const std::vector<uint32_t> s = read(state, n);
    const ArrayView<const uint32_t> sv(s.data(), n);
    if (ig::unpack(sv, gen_, rs::kSurfaceType) != 1) return fail("a media surface that is not 2D"), nullptr;
    const uint32_t format = uint32_t(ig::unpack(sv, gen_, rs::kSurfaceFormat));
    if (format != 0x142 && format != 0x140) return fail("a media surface that is not R8 (3.2)"), nullptr;
    if (ig::unpack(sv, gen_, rs::kTiledSurface)) return fail("a tiled media surface (not modelled)"), nullptr;
    const uint32_t base = uint32_t(ig::unpack(sv, gen_, rs::kSurfaceBaseAddress));
    const uint32_t width = uint32_t(ig::unpack(sv, gen_, rs::kWidth)) + 1, height = uint32_t(ig::unpack(sv, gen_, rs::kHeight)) + 1;
    const uint32_t pitch = uint32_t(ig::unpack(sv, gen_, rs::kSurfacePitch)) + 1;
    auto found = planes_.find(base);
    if (found != planes_.end()) {
      if (found->second.plane->width != width || found->second.plane->height != height) return fail("one surface with two sizes"), nullptr;
      return found->second.plane.get();
    }
    if (pitch < width || !mem_.in(base, pitch * (height - 1) + width)) return fail("a surface outside memory"), nullptr;
    Loaded l;
    l.base = base;
    l.pitch = pitch;
    l.plane = std::make_unique<Plane>(width, height);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) l.plane->px[size_t(y) * width + x] = *mem_.byte(base + y * pitch + x);
    Plane* out = l.plane.get();
    planes_[base] = std::move(l);
    return out;
  }
  bool flush() {
    for (auto& [base, l] : planes_)
      for (uint32_t y = 0; y < l.plane->height; ++y)
        for (uint32_t x = 0; x < l.plane->width; ++x) *mem_.byte(base + y * l.pitch + x) = l.plane->px[size_t(y) * l.plane->width + x];
    planes_.clear();
    return true;
  }

  // A slice whose data ends inside a macroblock (a truncated stream): the macroblock is dropped and the slice ends, as the VFE's
  // premature-end error (4.1) would end it. False when the data had not run out (a real syntax error).
  bool truncated(const Bits& b) {
    if (!b.exhausted()) return false;
    ++stats_.truncated;
    return true;
  }

  // 6.2.4 to 6.2.6 and 7.6.6: the macroblocks of one slice.
  bool slice(const Picture& p, Bits b, uint32_t hpos, uint32_t vpos, uint32_t count, uint32_t qcode) {
    const bool frame_pic = p.structure == 3;
    int32_t pmv[2][2][2] = {};
    const int32_t dc_reset = 1 << (p.dc_precision + 7);
    int32_t dc_pred[3] = {dc_reset, dc_reset, dc_reset};
    Mb prev;
    bool have_prev = false;
    uint32_t x = hpos, done = 0;
    bool first = true;
    while (count == 127 || done < count) {
      // macroblock_address_increment with escapes
      uint32_t inc = 0;
      for (;;) {
        if (b.peek(tables::kAddressEscapeBits) == tables::kAddressEscapeCode) {
          b.get(tables::kAddressEscapeBits);
          inc += 33;
          continue;
        }
        if (b.peek(11) == 0x0F) {   // macroblock_stuffing (MPEG-1 only): not in a 13818-2 stream
          return fail("macroblock stuffing in an MPEG-2 slice");
        }
        bool found = false;
        for (uint32_t k = 0; k < 33 && !found; ++k)
          if (b.peek(tables::kAddressIncrementBits[k]) == tables::kAddressIncrementCode[k]) {
            b.get(tables::kAddressIncrementBits[k]);
            inc += k + 1;
            found = true;
          }
        if (!found) return truncated(b) || fail("a macroblock_address_increment not in B.1");
        break;
      }
      if (!first) {
        // Skipped macroblocks (7.6.6): prediction threads without residual.
        for (uint32_t k = 1; k < inc; ++k) {
          if (p.coding_type == 1) return fail("a skipped macroblock in an I picture");
          Mb s;
          if (p.coding_type == 2) {
            s.type = kForward;
            s.motion = frame_pic ? 2 : 1;
            s.select[0][0] = frame_pic ? 0 : (p.structure == 2 ? 1u : 0u);
            memset(pmv, 0, sizeof(pmv));
          } else {
            // 7.6.6.4: the directions of the macroblock before, the vectors in PMV[0], and the whole-macroblock prediction of the
            // picture structure (frame prediction in a frame picture, field prediction from the own parity in a field picture).
            if (!have_prev || (prev.type & kIntra)) return fail("a skipped B macroblock after an intra one");
            s.type = int16_t(prev.type & (kForward | kBackward));
            s.motion = frame_pic ? 2u : 1u;
            for (uint32_t dir = 0; dir < 2; ++dir) {
              s.mv[0][dir][0] = pmv[0][dir][0];
              s.mv[0][dir][1] = pmv[0][dir][1];
              s.select[0][dir] = frame_pic ? 0u : (p.structure == 2 ? 1u : 0u);
            }
          }
          dc_pred[0] = dc_pred[1] = dc_pred[2] = dc_reset;
          static const int16_t none[6][64] = {};
          ++stats_.skipped;
          ++x;
          if (x >= 128) return fail("a skipped macroblock past the slice's row");
          if (!thread(p, s, x, vpos, qcode, none)) return false;
        }
        ++x;
      }
      first = false;
      if (x >= 128) return fail("a macroblock past the slice's row");
      // macroblock_modes
      Mb mb;
      int16_t type = 0;
      const Vlc* t = p.coding_type == 1 ? kMbTypeI : (p.coding_type == 2 ? kMbTypeP : kMbTypeB);
      const size_t tn = p.coding_type == 1 ? 2 : (p.coding_type == 2 ? 7 : 11);
      if (!read_vlc(b, t, tn, &type)) return truncated(b) || fail("a macroblock_type not in B.2 to B.4");
      mb.type = type;
      const bool intra = type & kIntra;
      if (type & (kForward | kBackward)) {
        if (frame_pic) mb.motion = p.frame_pred_frame_dct ? 2u : b.get(2);
        else mb.motion = b.get(2);
        if (mb.motion == 0) return fail("a reserved motion type");
      } else {
        mb.motion = frame_pic ? 2u : 1u;
      }
      if (frame_pic && !p.frame_pred_frame_dct && (intra || (type & kPattern))) mb.field_dct = b.get(1);
      if (type & kQuant) qcode = b.get(5);
      if (qcode == 0) return fail("quantiser_scale_code 0");
      // Motion vectors.
      bad_ = nullptr;
      if ((type & kForward) || (intra && p.concealment)) {
        Mb tmp = mb;
        if (intra) tmp.motion = frame_pic ? 2u : 1u;
        motion_vectors(b, p, tmp, 0, pmv);
        if (!intra) mb = tmp;   // (dual prime turns the macroblock into bidirectional field prediction)
      }
      if (type & kBackward) motion_vectors(b, p, mb, 1, pmv);
      if (bad_) return truncated(b) || fail(bad_);
      if (intra && p.concealment) b.get(1);   // marker bit
      // 7.6.3.4: P macroblocks without forward motion predict with a zero vector; intra ones reset the predictors.
      if (intra && !p.concealment) memset(pmv, 0, sizeof(pmv));
      if (p.coding_type == 2 && !intra && !(type & kForward)) {
        memset(pmv, 0, sizeof(pmv));
        mb.type = int16_t(mb.type | kForward);
        mb.motion = frame_pic ? 2u : 1u;
        mb.select[0][0] = frame_pic ? 0u : (p.structure == 2 ? 1u : 0u);
      }
      if (intra) mb.cbp = 0x3F;
      else if (type & kPattern) {
        bool found = false;
        for (uint32_t k = 0; k < 64 && !found; ++k)
          if (b.peek(tables::kCodedBlockPatternBits[k]) == tables::kCodedBlockPatternCode[k]) {
            b.get(tables::kCodedBlockPatternBits[k]);
            mb.cbp = k;
            found = true;
          }
        if (!found) return truncated(b) || fail("a coded_block_pattern not in B.9");
      }
      if (!intra) dc_pred[0] = dc_pred[1] = dc_pred[2] = dc_reset;
      int16_t qf[6][64] = {};
      for (uint32_t blk = 0; blk < 6; ++blk) {
        if (!intra && !((mb.cbp >> (5 - blk)) & 1u)) continue;
        if (!block(b, p, intra, blk, dc_pred, qf[blk])) return truncated(b) || fail(bad_);
      }
      if (b.past_end()) return truncated(b);
      stats_.intra += intra;
      stats_.field_dct += mb.field_dct;
      if (!thread(p, mb, x, vpos, qcode, qf)) return false;
      prev = mb;
      have_prev = true;
      ++done;
      if (b.at_slice_end()) break;
    }
    return true;
  }

  struct Loaded {
    uint32_t base = 0, pitch = 0;
    std::unique_ptr<Plane> plane;
  };

  ig::Group group_;
  ig::GenIndex gen_;
  Memory& mem_;
  const char* error_ = nullptr;
  const char* bad_ = nullptr;
  Stats stats_;
  bool media_ = false, fence_seen_ = false, sba_seen_ = false, extended_ = false, curbe_valid_ = false;
  uint32_t general_ = 0, surface_ = 0, indirect_ = 0, instruction_ = 0;
  uint32_t vfe_fence_ = 0, cs_fence_ = 0, cs_entries_ = 0, cs_rows_ = 0, curbe_ = 0, curbe_rows_ = 0;
  uint32_t vfe_ = 0, vld_ = 0, descriptors_ = 0, fftid_ = 0;
  std::map<uint32_t, std::vector<Placed>> programs_;
  std::map<uint32_t, Loaded> planes_;
};

}  // namespace fake_intel_gen4_vld
