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

// The picture header of an interlaced VC-1 Advanced profile picture as the MFX engine needs it (docs/Hardware/Intel/Gen9Skylake.md 13,
// the Media companion 2.2: the engine reads no picture header, MFD_VC1_LONG_PIC_STATE carries what it says).
//
// The CPU decoder's offload interface (Vc1Core.hpp) reads an interlaced picture header only as far as UVSAMP and leaves the rest, the
// bit planes and the macroblocks to the engine. This reader takes the whole header of SMPTE 421M 9.1: the frame layer (FCM, FPTYPE or
// PTYPE, TFCNTR, TFF/RFF/RPTFRM, RNDCTRL, UVSAMP, REFDIST, BFRACTION) and the picture layer of a field or an interlaced frame (PQINDEX to
// VOPDQUANT, with the bit planes FIELDTX, ACPRED, OVERFLAGS, SKIPMB, DIRECTMB and FORWARDMB), and gives where the macroblock layer
// starts. A second field (the field unit, start code 0x0C) starts at PQINDEX and inherits the frame layer of the first field.
//
// Its results go into the same vc1::PictureHeader the CPU decoder fills for the pictures it parses itself, so the engine state is built
// from one structure whoever read the header. The variable length codes (IMODE, NORM-2, NORM-6) and the tables of the standard come from
// the CPU decoder's table file (Vc1Tables.inc); the parsing is this unit's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_skl {

// The bit planes of one picture (a frame or a field) in the order of the engine's nibble (MFX_BSP_BUF_BASE_ADDR_STATE's bit plane
// buffer): plane 0 is bit 0 (FIELDTX of an intra picture, DIRECTMB of a B picture), plane 1 bit 1 (ACPRED, SKIPMB), plane 2 bit 2
// (OVERFLAGS, MVTYPEMB, FORWARDMB). One byte per macroblock, 0 or 1, raster order; `coded[k]` false when plane k is not in the header
// (absent, or coded raw in the macroblock layer).
struct SklVc1Planes {
  explicit SklVc1Planes(allocators::IAllocator& allocator) : plane{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)} {}
  ByteBuffer plane[3];
  bool coded[3] = {false, false, false};
  uint32_t width = 0, rows = 0;   // in macroblocks (a field: the field's rows)
  void clear() {
    for (bool& c : coded) c = false;
  }
  bool any() const { return coded[0] || coded[1] || coded[2]; }
  ArrayView<const uint8_t> view(uint32_t k) const {
    return coded[k] ? ArrayView<const uint8_t>(plane[k].view().data(), plane[k].size()) : ArrayView<const uint8_t>();
  }
};

// The type of each field of a field interlace frame from FPTYPE (9.1.1.4): bit 2 B fields, bit 1 the first field is the second kind
// (P, or BI), bit 0 the same for the second field.
constexpr int vc1_field_type(int fptype, bool second) {
  const bool other = second ? (fptype & 1) != 0 : (fptype & 2) != 0;
  return (fptype & 4) ? (other ? vc1::kPictureBI : vc1::kPictureB) : (other ? vc1::kPictureP : vc1::kPictureI);
}

// The emulation prevention bytes taken out of an Advanced profile unit (after its start code): 00 00 03 followed by a byte below 4 is
// 00 00 and that byte. The rule of the CPU decoder, so that bit positions agree with its. False when memory runs out.
[[nodiscard]] bool vc1_unescape(ConstByteView stored, ByteBuffer* out);

class SklVc1HeaderReader {
 public:
  explicit SklVc1HeaderReader(allocators::IAllocator& allocator);
  SklVc1HeaderReader(const SklVc1HeaderReader&) = delete;
  SklVc1HeaderReader& operator=(const SklVc1HeaderReader&) = delete;

  // The variable length codes. False when memory runs out.
  [[nodiscard]] bool init();
  bool ready() const { return ready_; }

  // A frame unit (or a slice's repeated picture header): from FCM to the end of the first field's (or the interlaced frame's) picture
  // layer. `last_refdist`: the REFDIST of the last field pair that had one (a B field pair uses it). The header, the planes (of the
  // field's rows for a field picture) and `*mb_bits`, the bit position of the first macroblock, are written. False for a damaged or
  // refused header (a reserved value, a BFRACTION of 0 in an interlaced frame B picture, a progressive frame: the CPU decoder reads
  // those) and for a sequence that is not interlaced Advanced profile.
  [[nodiscard]] bool read_frame(const vc1::SequenceHeader& seq, ConstByteView unit, int last_refdist, vc1::PictureHeader* h, SklVc1Planes* planes,
                                uint32_t* mb_bits);
  // A slice unit (start code 0x0B): SLICE_ADDR (`*address`, a frame macroblock row, or for a field picture counted on from the first
  // field's rows) and PIC_HEADER_FLAG; when that is set, the picture header that follows is read as read_frame() reads it into `h` and
  // `planes`, which are otherwise left alone. `*mb_bits` as read_frame().
  [[nodiscard]] bool read_slice(const vc1::SequenceHeader& seq, ConstByteView unit, int last_refdist, vc1::PictureHeader* h, SklVc1Planes* planes,
                                uint32_t* address, uint32_t* mb_bits);
  // A field unit: the second field's picture layer from PQINDEX on; `first` is the first field's header (its frame layer is the frame's).
  [[nodiscard]] bool read_second_field(const vc1::SequenceHeader& seq, const vc1::PictureHeader& first, ConstByteView unit, vc1::PictureHeader* h,
                                       SklVc1Planes* planes, uint32_t* mb_bits);
  // 8.7 one bit plane of `width` x `rows` macroblocks into `plane` (resized): INVERT, IMODE and the data. `*raw` true for the raw mode (the
  // plane is in the macroblock layer: nothing written). False when the bits are no code or run out.
  [[nodiscard]] bool read_bitplane(vc1::BitReader& br, uint32_t width, uint32_t rows, ByteBuffer* plane, bool* raw);

 private:
  [[nodiscard]] bool frame_layer(const vc1::SequenceHeader& seq, vc1::BitReader& br, int last_refdist, vc1::PictureHeader* h, SklVc1Planes* planes);
  [[nodiscard]] bool picture_layer(const vc1::SequenceHeader& seq, vc1::BitReader& br, bool field, vc1::PictureHeader* h, SklVc1Planes* planes);
  [[nodiscard]] bool plane(vc1::BitReader& br, SklVc1Planes* planes, uint32_t k, bool* raw);
  [[nodiscard]] static bool vopdquant(const vc1::SequenceHeader& seq, vc1::BitReader& br, vc1::PictureHeader* h);
  static void transform_info(const vc1::SequenceHeader& seq, vc1::BitReader& br, vc1::PictureHeader* h);

  allocators::IAllocator& allocator_;
  ByteBuffer bits_;   // the unit without its emulation prevention bytes
  vc1::Vlc imode_, norm2_, norm6_;
  bool ready_ = false;
};

}  // namespace hardware::intel_skl
