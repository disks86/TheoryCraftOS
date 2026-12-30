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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVc1Header.hpp"

namespace hardware::intel_skl {

namespace {
// The standard's tables (IMODE, NORM-2, NORM-6, the PQUANT mapping, BFRACTION, MVMODE, TTFRM) as the CPU decoder carries them.
#include "Hardware/VideoCodec/Software/Vc1Tables.inc"

using vc1::BitReader;
using vc1::PictureHeader;
using vc1::SequenceHeader;

enum Imode : int { kImodeRaw = 0, kImodeNorm2, kImodeDiff2, kImodeNorm6, kImodeDiff6, kImodeRowSkip, kImodeColSkip };

// BFRACTION (7.1.1.14): 3 bits, or 7 and 4 more. False for the reserved code (index 21) and anything above 22.
bool read_bfraction(BitReader& br, PictureHeader* h) {
  int index = static_cast<int>(br.get(3));
  if (index == 7) index = 7 + static_cast<int>(br.get(4));
  if (index == 21 || index > 22) [[unlikely]] return false;
  h->bfraction_index = index;
  h->bfraction = kBfraction[index];
  return true;
}

// MVRANGE and DMVRANGE (9.1.1.x): 0, 10, 110, 111 as 0 to 3, each only when the entry point allows it.
void read_ranges(const SequenceHeader& seq, BitReader& br, PictureHeader* h) {
  h->mvrange = seq.extended_mv ? br.unary(0, 3) : 0;
  h->dmvrange = seq.extended_dmv ? br.unary(0, 3) : 0;
  h->k_x = h->mvrange + 9 + (h->mvrange >> 1);
  h->k_y = h->mvrange + 8;
  h->range_x = 1 << (h->k_x - 1);
  h->range_y = 1 << (h->k_y - 1);
}

}  // namespace

bool vc1_unescape(ConstByteView stored, ByteBuffer* out) {
  out->clear();
  const uint64_t n = stored.size();
  if (!out->reserve_more(n)) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i) {
    const bool prevention = n >= 4 && stored[i] == 3 && i >= 2 && stored[i - 1] == 0 && stored[i - 2] == 0 && i + 1 < n && stored[i + 1] < 4;
    if (prevention) continue;
    if (!out->put8(stored[i])) [[unlikely]] return false;
  }
  return true;
}

SklVc1HeaderReader::SklVc1HeaderReader(allocators::IAllocator& allocator) : allocator_(allocator), bits_(allocator) {}

bool SklVc1HeaderReader::init() {
  if (ready_) return true;
  ready_ = imode_.build(allocator_, kImodeCode, kImodeBits, 7, 4) && norm2_.build(allocator_, kNorm2Code, kNorm2Bits, 4, 3) &&
           norm6_.build(allocator_, kNorm6Code, kNorm6Bits, 64, 9);
  return ready_;
}

bool SklVc1HeaderReader::read_bitplane(BitReader& br, uint32_t width, uint32_t rows, ByteBuffer* plane, bool* raw) {
  *raw = false;
  const uint64_t count = uint64_t{width} * rows;
  if (width == 0 || rows == 0) [[unlikely]] return false;
  plane->clear();
  if (!plane->put_zeros(count)) [[unlikely]] return false;
  ByteView p = plane->writable_view();
  const uint8_t invert = static_cast<uint8_t>(br.bit());
  const int imode = imode_.decode(br);
  if (imode < 0) [[unlikely]] return false;
  if (imode == kImodeRaw) {
    *raw = true;
    return !br.error();
  }
  auto at = [&](uint32_t x, uint32_t y) -> uint8_t& { return p[uint64_t{y} * width + x]; };
  // Rows (or columns) each led by a bit: 0 all zero, 1 one bit per macroblock follows.
  auto rowskip = [&](uint32_t x0, uint32_t w, uint32_t y0, uint32_t h) {
    for (uint32_t y = y0; y < y0 + h; ++y) {
      if (!br.bit()) continue;
      for (uint32_t x = x0; x < x0 + w; ++x) at(x, y) = static_cast<uint8_t>(br.bit());
    }
  };
  auto colskip = [&](uint32_t x0, uint32_t w, uint32_t y0, uint32_t h) {
    for (uint32_t x = x0; x < x0 + w; ++x) {
      if (!br.bit()) continue;
      for (uint32_t y = y0; y < y0 + h; ++y) at(x, y) = static_cast<uint8_t>(br.bit());
    }
  };
  switch (imode) {
    case kImodeNorm2:
    case kImodeDiff2: {
      // Pairs in raster order; an odd count starts with one plain bit.
      uint64_t i = 0;
      auto put = [&](uint8_t v) {
        p[i] = v;
        ++i;
      };
      if (count & 1) put(static_cast<uint8_t>(br.bit()));
      while (i < count) {
        const int code = norm2_.decode(br);
        if (code < 0) [[unlikely]] return false;
        put(static_cast<uint8_t>(code & 1));
        put(static_cast<uint8_t>((code >> 1) & 1));
      }
      break;
    }
    case kImodeNorm6:
    case kImodeDiff6: {
      // 2x3 tiles (two wide, three high) when the rows are a multiple of 3 and the columns are not, else 3x2 tiles; what the tiles leave
      // (the left columns, the top row) is column- and row-skip coded.
      if (rows % 3 == 0 && width % 3 != 0) {
        for (uint32_t y = 0; y < rows; y += 3) {
          for (uint32_t x = width & 1; x < width; x += 2) {
            const int code = norm6_.decode(br);
            if (code < 0) [[unlikely]] return false;
            for (uint32_t b = 0; b < 6; ++b) at(x + (b & 1), y + b / 2) = static_cast<uint8_t>((code >> b) & 1);
          }
        }
        if (width & 1) colskip(0, 1, 0, rows);
      } else {
        const uint32_t left = width % 3;
        for (uint32_t y = rows & 1; y < rows; y += 2) {
          for (uint32_t x = left; x < width; x += 3) {
            const int code = norm6_.decode(br);
            if (code < 0) [[unlikely]] return false;
            for (uint32_t b = 0; b < 6; ++b) at(x + b % 3, y + b / 3) = static_cast<uint8_t>((code >> b) & 1);
          }
        }
        if (left != 0) colskip(0, left, 0, rows);
        if (rows & 1) rowskip(left, width - left, 0, 1);
      }
      break;
    }
    case kImodeRowSkip: rowskip(0, width, 0, rows); break;
    case kImodeColSkip: colskip(0, width, 0, rows); break;
    default: [[unlikely]] return false;
  }
  if (imode == kImodeDiff2 || imode == kImodeDiff6) {
    // The differential modes (8.7.3.7): each bit is coded against a prediction from its left and upper neighbours, INVERT standing for
    // the prediction where the two disagree and at the first macroblock.
    for (uint32_t y = 0; y < rows; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        uint8_t predicted;
        if (x == 0 && y == 0) predicted = invert;
        else if (y == 0) predicted = at(x - 1, 0);
        else if (x == 0) predicted = at(0, y - 1);
        else predicted = at(x - 1, y) != at(x, y - 1) ? invert : at(x - 1, y);
        at(x, y) ^= predicted;
      }
    }
  } else if (invert) {
    for (uint8_t& v : p) v ^= 1;
  }
  return !br.error();
}

bool SklVc1HeaderReader::plane(BitReader& br, SklVc1Planes* planes, uint32_t k, bool* raw) {
  if (!read_bitplane(br, planes->width, planes->rows, &planes->plane[k], raw)) [[unlikely]] return false;
  planes->coded[k] = !*raw;
  return true;
}

// VOPDQUANT (7.1.1.31): the quantizer of the edges or of single macroblocks.
bool SklVc1HeaderReader::vopdquant(const SequenceHeader& seq, BitReader& br, PictureHeader* h) {
  if (seq.dquant != 2) {
    h->dquantfrm = br.bit() != 0;
    if (!h->dquantfrm) return !br.error();
    h->dqprofile = static_cast<int>(br.get(2));
    if (h->dqprofile == vc1::kDqSingleEdge || h->dqprofile == vc1::kDqDoubleEdges) {
      h->dqsbedge = static_cast<int>(br.get(2));
    } else if (h->dqprofile == vc1::kDqAllMbs) {
      h->dqbilevel = br.bit() != 0;
      if (!h->dqbilevel) {
        // (every macroblock codes its own quantizer: no ALTPQUANT; as the CPU decoder, no half step either)
        h->halfpq = false;
        return !br.error();
      }
    }
  }
  const int pqdiff = static_cast<int>(br.get(3));
  h->altpq = pqdiff == 7 ? static_cast<int>(br.get(5)) : h->pq + pqdiff + 1;
  return !br.error();
}

// TTMBF and TTFRM (7.1.1.40, 7.1.1.41): without variable-sized transforms every block is 8x8.
void SklVc1HeaderReader::transform_info(const SequenceHeader& seq, BitReader& br, PictureHeader* h) {
  if (seq.vstransform) {
    h->ttmbf = br.bit() != 0;
    h->ttfrm = h->ttmbf ? static_cast<int>(kTtfrmToTt[br.get(2)]) : static_cast<int>(vc1::kTt8x8);
  } else {
    h->ttmbf = true;
    h->ttfrm = vc1::kTt8x8;
  }
}

// 9.1.1: from FCM to UVSAMP, then REFDIST and BFRACTION of a field pair, then the first field's (or the frame's) picture layer.
bool SklVc1HeaderReader::frame_layer(const SequenceHeader& seq, BitReader& br, int last_refdist, PictureHeader* out, SklVc1Planes* planes) {
  if (seq.profile != vc1::kAdvanced || !seq.interlace || seq.mb_width <= 0 || seq.mb_height <= 0) [[unlikely]] return false;
  PictureHeader h;
  h.fcm = br.decode012();
  if (h.fcm == vc1::kFcmProgressive) [[unlikely]] return false;   // (the CPU decoder reads progressive pictures itself)
  const bool field = h.fcm == vc1::kFcmFieldInterlace;
  if (field) {
    h.fptype = static_cast<int>(br.get(3));
    h.type = vc1_field_type(h.fptype, false);
  } else {
    switch (br.unary(0, 4)) {
      case 0: h.type = vc1::kPictureP; break;
      case 1: h.type = vc1::kPictureB; break;
      case 2: h.type = vc1::kPictureI; break;
      case 3: h.type = vc1::kPictureBI; break;
      default:
        h.type = vc1::kPictureP;
        h.skipped = true;
        break;
    }
  }
  if (seq.tfcntrflag) br.skip(8);
  if (seq.broadcast) {
    if (seq.psf) {
      h.rptfrm = static_cast<int>(br.get(2));
    } else {
      h.tff = br.bit() != 0;
      h.rff = br.bit() != 0;
    }
  }
  if (h.skipped) {
    *out = h;
    return !br.error();
  }
  h.rnd = br.bit();
  h.uvsamp = br.bit() != 0;
  const bool b_frame = h.type == vc1::kPictureB || h.type == vc1::kPictureBI;
  if (field) {
    // REFDIST in a frame of I and P fields (0 without REFDIST_FLAG); a B field pair uses the last one sent.
    if (!seq.refdist_flag) {
      h.refdist = 0;
    } else if (!b_frame) {
      int refdist = static_cast<int>(br.get(2));
      if (refdist == 3) refdist += br.unary(0, 14);
      if (refdist > 16) [[unlikely]] return false;
      h.refdist = refdist;
    } else {
      h.refdist = last_refdist;
    }
    if (b_frame) {
      if (!read_bfraction(br, &h)) [[unlikely]] return false;
      h.frfd = (h.bfraction * h.refdist) >> 8;
      h.brfd = h.refdist - h.frfd - 1;
      if (h.brfd < 0) h.brfd = 0;
    }
  }
  planes->width = static_cast<uint32_t>(seq.mb_width);
  planes->rows = field ? static_cast<uint32_t>(seq.mb_height + 1) / 2 : static_cast<uint32_t>(seq.mb_height);
  if (!picture_layer(seq, br, field, &h, planes)) [[unlikely]] return false;
  *out = h;
  return true;
}

// 9.1.1 from PQINDEX: one field's (or an interlaced frame's) picture layer.
bool SklVc1HeaderReader::picture_layer(const SequenceHeader& seq, BitReader& br, bool field, PictureHeader* h, SklVc1Planes* planes) {
  planes->clear();
  const int pqindex = static_cast<int>(br.get(5));
  if (pqindex == 0) [[unlikely]] return false;
  h->pqindex = pqindex;
  h->pq = kPquantTable[(seq.quantizer_mode == vc1::kQuantFrameImplicit ? 0 : 32) + pqindex];
  h->halfpq = pqindex < 9 ? br.bit() != 0 : false;
  switch (seq.quantizer_mode) {
    case vc1::kQuantFrameImplicit: h->pquantizer = pqindex < 9; break;
    case vc1::kQuantNonUniform: h->pquantizer = false; break;
    case vc1::kQuantFrameExplicit: h->pquantizer = br.bit() != 0; break;
    default: h->pquantizer = true; break;
  }
  if (seq.postprocflag) h->postproc = static_cast<int>(br.get(2));
  const int type = h->type;
  const int lowquant = h->pq > 12 ? 0 : 1;
  bool raw = false;
  h->mv_type_raw = h->skip_raw = h->direct_raw = h->acpred_raw = h->overflags_raw = h->forward_raw = h->fieldtx_raw = false;
  if (type == vc1::kPictureP) {
    if (field) {
      h->numref = br.bit();
      if (!h->numref) h->reffield = br.bit();
    }
    read_ranges(seq, br, h);
    if (!field) {
      // 9.1.1.x an interlaced frame P picture: 4MVSWITCH, INTCOMP with LUMSCALE and LUMSHIFT (both fields of the reference), SKIPMB, the
      // tables of the macroblock modes, vectors, coded blocks and block patterns.
      h->fourmvswitch = br.bit() != 0;
      h->mv_mode = h->mv_mode2 = vc1::kMv1Mv;
      if (br.bit()) {
        h->lumscale = h->lumscale2 = static_cast<int>(br.get(6));
        h->lumshift = h->lumshift2 = static_cast<int>(br.get(6));
        h->intcompfield = 3;
        h->use_ic = true;
      }
      if (!plane(br, planes, 1, &raw)) [[unlikely]] return false;
      h->skip_raw = raw;
      h->mbmodetab = static_cast<int>(br.get(2));
      h->imvtab = static_cast<int>(br.get(2));
      h->icbptab = static_cast<int>(br.get(3));
      h->twomvbptab = static_cast<int>(br.get(2));
      if (h->fourmvswitch) h->fourmvbptab = static_cast<int>(br.get(2));
    } else {
      h->mv_mode = kMvPmodeTable[lowquant * 5 + br.unary(1, 4)];
      if (h->mv_mode == vc1::kMvIntensityComp) {
        h->mv_mode2 = kMvPmodeTable2[lowquant * 4 + br.unary(1, 3)];
        // INTCOMPFIELD: 1 both reference fields, 01 the bottom one, 00 the top one. The top field's LUMSCALE/LUMSHIFT come first.
        const int code = br.bit() ? 0 : 2 - br.bit();
        h->intcompfield = code ^ 3;
        h->lumscale = h->lumscale2 = 32;
        h->lumshift = h->lumshift2 = 0;
        if (h->intcompfield & 1) {
          h->lumscale = static_cast<int>(br.get(6));
          h->lumshift = static_cast<int>(br.get(6));
        }
        if (h->intcompfield & 2) {
          h->lumscale2 = static_cast<int>(br.get(6));
          h->lumshift2 = static_cast<int>(br.get(6));
        }
        h->use_ic = true;
      }
      const int mode = h->mv_mode == vc1::kMvIntensityComp ? h->mv_mode2 : h->mv_mode;
      h->quarter_sample = mode != vc1::kMv1MvHpel && mode != vc1::kMv1MvHpelBilin;
      h->mspel = mode != vc1::kMv1MvHpelBilin;
      h->mbmodetab = static_cast<int>(br.get(3));
      h->imvtab = static_cast<int>(br.get(2 + h->numref));
      h->icbptab = static_cast<int>(br.get(3));
      if (mode == vc1::kMvMixed) h->fourmvbptab = static_cast<int>(br.get(2));
    }
    if (seq.dquant && !vopdquant(seq, br, h)) [[unlikely]] return false;
    transform_info(seq, br, h);
  } else if (type == vc1::kPictureB) {
    if (!field) {
      // An interlaced frame B picture: BFRACTION here (a value of 0, a BI picture, is refused as by the CPU decoder), then MVRANGE,
      // DMVRANGE, INTCOMP (always 0), DIRECTMB, SKIPMB and the tables.
      if (!read_bfraction(br, h) || h->bfraction == 0) [[unlikely]] return false;
      read_ranges(seq, br, h);
      br.skip(1);
      h->mv_mode = h->mv_mode2 = vc1::kMv1Mv;
      if (!plane(br, planes, 0, &raw)) [[unlikely]] return false;
      h->direct_raw = raw;
      if (!plane(br, planes, 1, &raw)) [[unlikely]] return false;
      h->skip_raw = raw;
      h->mbmodetab = static_cast<int>(br.get(2));
      h->imvtab = static_cast<int>(br.get(2));
      h->icbptab = static_cast<int>(br.get(3));
      h->twomvbptab = static_cast<int>(br.get(2));
      h->fourmvbptab = static_cast<int>(br.get(2));
    } else {
      read_ranges(seq, br, h);
      h->mv_mode = kMvPmodeTable2[lowquant * 4 + br.unary(1, 3)];
      h->quarter_sample = h->mv_mode == vc1::kMv1Mv || h->mv_mode == vc1::kMvMixed;
      h->mspel = h->mv_mode != vc1::kMv1MvHpelBilin;
      if (!plane(br, planes, 2, &raw)) [[unlikely]] return false;
      h->forward_raw = raw;
      h->mbmodetab = static_cast<int>(br.get(3));
      h->imvtab = static_cast<int>(br.get(3));
      h->icbptab = static_cast<int>(br.get(3));
      if (h->mv_mode == vc1::kMvMixed) h->fourmvbptab = static_cast<int>(br.get(2));
      h->numref = 1;   // (a B field always has two reference fields per direction)
    }
    if (seq.dquant && !vopdquant(seq, br, h)) [[unlikely]] return false;
    transform_info(seq, br, h);
  } else {
    // I and BI: FIELDTX (interlaced frames), ACPRED, CONDOVER and OVERFLAGS.
    if (!field) {
      if (!plane(br, planes, 0, &raw)) [[unlikely]] return false;
      h->fieldtx_raw = raw;
    }
    if (!plane(br, planes, 1, &raw)) [[unlikely]] return false;
    h->acpred_raw = raw;
    h->condover = vc1::kCondOverNone;
    if (seq.overlap && h->pq <= 8) {
      h->condover = br.decode012();
      if (h->condover == vc1::kCondOverSelect) {
        if (!plane(br, planes, 2, &raw)) [[unlikely]] return false;
        h->overflags_raw = raw;
      }
    }
  }
  h->c_ac_table_index = br.decode012();
  if (type == vc1::kPictureI || type == vc1::kPictureBI) h->y_ac_table_index = br.decode012();
  h->dc_table_index = br.bit();
  if ((type == vc1::kPictureI || type == vc1::kPictureBI) && seq.dquant && !vopdquant(seq, br, h)) [[unlikely]] return false;
  return !br.error();
}

bool SklVc1HeaderReader::read_frame(const SequenceHeader& seq, ConstByteView unit, int last_refdist, PictureHeader* h, SklVc1Planes* planes,
                                    uint32_t* mb_bits) {
  if (!ready_ || !vc1_unescape(unit, &bits_)) [[unlikely]] return false;
  BitReader br(bits_.view());
  if (!frame_layer(seq, br, last_refdist, h, planes) || br.position() > UINT32_MAX) [[unlikely]] return false;
  *mb_bits = static_cast<uint32_t>(br.position());
  return true;
}

bool SklVc1HeaderReader::read_slice(const SequenceHeader& seq, ConstByteView unit, int last_refdist, PictureHeader* h, SklVc1Planes* planes,
                                    uint32_t* address, uint32_t* mb_bits) {
  if (!ready_ || !vc1_unescape(unit, &bits_)) [[unlikely]] return false;
  BitReader br(bits_.view());
  *address = br.get(9);
  if (br.bit() && !frame_layer(seq, br, last_refdist, h, planes)) [[unlikely]] return false;
  if (br.error() || br.position() > UINT32_MAX) [[unlikely]] return false;
  *mb_bits = static_cast<uint32_t>(br.position());
  return true;
}

bool SklVc1HeaderReader::read_second_field(const SequenceHeader& seq, const PictureHeader& first, ConstByteView unit, PictureHeader* out,
                                           SklVc1Planes* planes, uint32_t* mb_bits) {
  if (!ready_ || first.fcm != vc1::kFcmFieldInterlace || !vc1_unescape(unit, &bits_)) [[unlikely]] return false;
  // The frame layer is the first field's; the type is FPTYPE's second.
  PictureHeader h;
  h.fcm = first.fcm;
  h.fptype = first.fptype;
  h.tff = first.tff;
  h.rff = first.rff;
  h.rptfrm = first.rptfrm;
  h.uvsamp = first.uvsamp;
  h.rnd = first.rnd;
  h.bfraction_index = first.bfraction_index;
  h.bfraction = first.bfraction;
  h.refdist = first.refdist;
  h.frfd = first.frfd;
  h.brfd = first.brfd;
  h.type = vc1_field_type(first.fptype, true);
  planes->width = static_cast<uint32_t>(seq.mb_width);
  planes->rows = static_cast<uint32_t>(seq.mb_height + 1) / 2;
  BitReader br(bits_.view());
  if (!picture_layer(seq, br, true, &h, planes) || br.position() > UINT32_MAX) [[unlikely]] return false;
  *out = h;
  *mb_bits = static_cast<uint32_t>(br.position());
  return true;
}

}  // namespace hardware::intel_skl
