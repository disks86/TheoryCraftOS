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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Encode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoStatusTables.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 32;
constexpr uint32_t kOffsetLimit = 1u << 29;

constexpr cmd::Field field(uint32_t dword, uint32_t shift, uint32_t bits) {
  return cmd::Field{static_cast<uint8_t>(dword), static_cast<uint8_t>(shift), static_cast<uint8_t>(bits)};
}
constexpr cmd::Field address64(uint32_t dword) { return field(dword, 6, 26); }
constexpr bool aligned(uint64_t value, uint64_t alignment) { return (value & (alignment - 1u)) == 0; }
constexpr bool buffer_ok(uint64_t address) { return address < kAddressLimit && aligned(address, 64); }
constexpr bool mbs_ok(uint32_t w, uint32_t h) { return (w - 1u) < mfx::kMaxWidthMbs && (h - 1u) < mfx::kMaxHeightMbs; }

// A little-endian dword of a byte view at `offset` (the caller checked the bounds).
uint32_t load32(ConstByteView bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} | (uint32_t{bytes[offset + 1]} << 8) | (uint32_t{bytes[offset + 2]} << 16) |
         (uint32_t{bytes[offset + 3]} << 24);
}
void store32(ArrayView<uint8_t> bytes, uint64_t offset, uint32_t value) {
  for (uint32_t b = 0; b < 4; ++b) bytes[offset + b] = static_cast<uint8_t>(value >> (8u * b));
}

}  // namespace

// ---------------------------------------------------------------- sizes and the coded buffer

bool mfx_encode_sizes(uint32_t w, uint32_t h, MfxEncodeSizes* out) {
  if (!mbs_ok(w, h)) [[unlikely]] return false;
  MfxEncodeSizes s;
  s.intra_row_store = 64u * w;
  s.deblocking_row_store = 4u * 64u * w;
  s.bsd_row_store = 128u * w;
  s.direct_mv_per_field = 68u * w * h;
  s.direct_mv_per_picture = 2u * s.direct_mv_per_field;
  s.mb_status = 16u * w * h;
  s.vme_output_intra = kAvcIntraRecordBytes * w * h;
  s.vme_output_inter = kAvcInterRecordBytes * w * h;
  *out = s;
  return true;
}

bool avc_coded_layout(uint64_t address, uint64_t bytes, AvcCodedLayout* out) {
  if (address == 0 || !aligned(address, 4096) || bytes < 2u * kAvcCodedHeaderBytes || address >= kAddressLimit ||
      bytes > kAddressLimit - address) [[unlikely]]
    return false;
  AvcCodedLayout l;
  l.status = address;
  l.bitstream = address + kAvcCodedHeaderBytes;
  l.bitstream_end = address + (bytes & ~uint64_t{4095});
  l.capacity = static_cast<uint32_t>(l.bitstream_end - l.bitstream);
  *out = l;
  return true;
}

// ---------------------------------------------------------------- picture state

bool avc_encode_picture_valid(const AvcEncodePicture& p) {
  return mbs_ok(p.width_mbs, p.height_mbs) & (p.minimum_frame_size <= 0xFFFFu) & (p.intra_mb_max_bits <= 0xFFFu) &
         (p.inter_mb_max_bits <= 0xFFFu);
}

MemStatus emit_mfx_avc_img_state_encode(IntelMemCommandWriter& w, const AvcEncodePicture& pic) {
  namespace s = cmd::mfx_avc_img_state;
  if (!avc_encode_picture_valid(pic)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcImgState, mfx::kAvcImgDwords);
  p.set(s::kFrameSize, (pic.width_mbs * pic.height_mbs) & 0xFFFFu);
  p.set(s::kFrameWidth, pic.width_mbs);
  p.set(s::kFrameHeight, pic.height_mbs);
  p.set(s::kMonochromePwtDecodingMode, 1);   // dword 3 bit 12 (5.2)
  p.set(s::kMinimumFrameSize, pic.minimum_frame_size);
  p.set(s::kMvUnpackedEnable, 1);
  p.set(s::kChromaFormatIdc, s::kChromaFormatIdc_X420Picture);
  p.set_if(pic.cabac, s::kEntropyCoding);
  p.set_if(pic.direct_8x8_inference, s::kDirect8x8Inference);
  p.set_if(pic.transform_8x8, s::kX8x8IdctTransformMode);
  p.set(s::kFrameMbOnly, 1);
  p.set_if(pic.intra_mb_size_report, s::kIntraMbMaxBitControl);
  p.set_if(pic.inter_mb_size_report, s::kInterMbMaxBitControl);
  p.set_if(pic.frame_max_report, s::kFrameBitrateMaxReport);
  p.set_if(pic.frame_min_report, s::kFrameBitrateMinReport);
  p.set_if(pic.mb_rate_control, s::kMbLevelRateControl);
  p.set_if(pic.force_inter_cbp_zero, s::kInterMbForceCbpToZeroControl);
  p.set_if(pic.frame_size_rate_control, s::kFrameSizeRateControl);
  p.set(s::kIntraMbConformanceMaxSize, pic.intra_mb_max_bits);
  p.set(s::kInterMbConformanceMaxSize, pic.inter_mb_max_bits);
  p.set_dword(8, pic.slice_qp_delta_max);
  p.set_dword(9, pic.slice_qp_delta_min);
  p.set_dword(10, pic.frame_bitrate);
  p.set_dword(11, pic.frame_bitrate_delta);
  return p.emit(w);
}

MemStatus emit_mfx_avc_qm_state_flat(IntelMemCommandWriter& w) {
  Packet p = Packet::command(mfx::kAvcQmState, kAvcQmFlatDwords);
  p.set_dword(1, 0xFFu);   // all eight lists follow, no built-in defaults
  for (uint32_t i = 2; i < kAvcQmFlatDwords; ++i) p.set_dword(i, 0x10101010u);
  return p.emit(w);
}

MemStatus emit_mfc_avc_fqm_state_flat(IntelMemCommandWriter& w) {
  Packet p = Packet::command(mfx::kAvcFqmState, mfx::kAvcFqmDwords);
  for (uint32_t i = 1; i < mfx::kAvcFqmDwords; ++i) p.set_dword(i, kAvcFqmFlatValue);
  return p.emit(w);
}

MemStatus emit_mfx_avc_directmode_state_encode(IntelMemCommandWriter& w, const AvcEncodeDirectMode& d) {
  bool ok = true;
  for (uint64_t mv : d.mv) ok &= buffer_ok(mv);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcDirectModeState, mfx::kAvcDirectModeDwords);
  for (uint32_t i = 0; i < 2u * mfx::kFrameStores + 2u; ++i) p.set_offset(address64(1u + i), d.mv[i]);
  for (uint32_t i = 0; i < 2u * mfx::kFrameStores; ++i) p.set_dword(35u + i, i / 2u);
  return p.emit(w);   // dwords 67 and 68 (the current picture's order counts) stay 0
}

// ---------------------------------------------------------------- slice commands

namespace {

bool rate_valid(const AvcSliceRateControl& r) {
  bool ok = (r.trigger_mode <= 2u) & (r.stable_tolerance <= 15u) & (r.max_qp_negative <= 0xFFu) & (r.max_qp_positive <= 0xFFu) &
            (r.shrink_resistance <= 15u) & (r.shrink_init <= 15u) & (r.grow_resistance <= 15u) & (r.grow_init <= 15u);
  for (uint8_t c : r.correct) ok &= c <= 15u;
  return ok;
}

bool encode_slice_valid(const AvcEncodePicture& pic, const AvcEncodeSlice& s) {
  const uint32_t type = static_cast<uint32_t>(s.type);
  const uint32_t mbs = pic.width_mbs * pic.height_mbs;
  const bool l0_ok = s.type == AvcSliceType::I || (s.num_ref_idx_l0 - 1u) < mfx::kRefListEntries;
  const bool l1_ok = s.type != AvcSliceType::B || (s.num_ref_idx_l1 - 1u) < mfx::kRefListEntries;
  const bool span_ok = s.mb_count != 0 && s.first_mb < mbs && s.mb_count <= mbs - s.first_mb;
  return (type <= 2u) & span_ok & l0_ok & l1_ok & (s.qp <= 51u) & (s.cabac_init_idc <= 2u) & (s.disable_deblocking_filter_idc <= 2u) &
         (s.slice_alpha_c0_offset_div2 >= -6) & (s.slice_alpha_c0_offset_div2 <= 6) & (s.slice_beta_offset_div2 >= -6) &
         (s.slice_beta_offset_div2 <= 6) & (s.bitstream_offset < kOffsetLimit) & rate_valid(s.rate);
}

}  // namespace

MemStatus emit_mfx_avc_slice_state_encode(IntelMemCommandWriter& w, const AvcEncodePicture& pic, const AvcEncodeSlice& s) {
  namespace c = cmd::mfx_avc_slice_state;
  if (!avc_encode_picture_valid(pic) || !encode_slice_valid(pic, s)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t mbs = pic.width_mbs * pic.height_mbs;
  const uint32_t next = s.first_mb + s.mb_count;
  const bool last = next == mbs;
  Packet p = Packet::command(mfx::kAvcSliceState, mfx::kAvcSliceDwords);
  p.set(c::kSliceType, static_cast<uint32_t>(s.type));
  p.set(c::kNumberOfReferencePicturesInInterPredictionList0, s.type == AvcSliceType::I ? 0u : s.num_ref_idx_l0);
  p.set(c::kNumberOfReferencePicturesInInterPredictionList1, s.type == AvcSliceType::B ? s.num_ref_idx_l1 : 0u);
  p.set_signed(c::kSliceAlphaC0OffsetDiv2, s.slice_alpha_c0_offset_div2);
  p.set_signed(c::kSliceBetaOffsetDiv2, s.slice_beta_offset_div2);
  p.set(c::kSliceQuantizationParameter, s.qp);
  p.set(c::kCabacInitIdc, s.cabac_init_idc);
  p.set(c::kDisableDeblockingFilterIndicator, s.disable_deblocking_filter_idc);
  p.set_if(s.direct_spatial_mv_pred, c::kDirectPredictionType, c::kDirectPredictionType_Spatial);
  p.set(c::kSliceStartMbNumber, s.first_mb);
  p.set(c::kSliceHorizontalPosition, s.first_mb % pic.width_mbs);
  p.set(c::kSliceVerticalPosition, s.first_mb / pic.width_mbs);
  p.set(c::kNextSliceHorizontalPosition, last ? 0u : next % pic.width_mbs);
  p.set(c::kNextSliceVerticalPosition, last ? pic.height_mbs : next / pic.width_mbs);
  const AvcSliceRateControl& r = s.rate;
  p.set_if(r.counter_enable, c::kRateControlCounterEnable);
  p.set_if(r.reset_counter, c::kResetRateControlCounter);
  p.set(c::kRateControlTriggleMode, r.trigger_mode);
  p.set(c::kRateControlStableTolerance, r.stable_tolerance);
  p.set_if(r.panic_enable, c::kRateControlPanicEnable);
  p.set_if(r.panic_cbp, c::kRateControlPanicType, c::kRateControlPanicType_CbpPanic);
  p.set_if(last, c::kLastSliceGroup);
  p.set_if(s.header_inserted, c::kHeaderInsertionPresent);
  p.set_if(s.data_present, c::kSliceDataInsertionPresent);
  p.set_if(s.tail_inserted, c::kTailInsertionPresent);
  p.set_if(s.emulation_prevention, c::kEmulationByteSliceInsertEnable);
  p.set(c::kIndirectPakBseDataStartAddress, s.bitstream_offset);
  p.set(c::kQpMaxNegativeModifierMagnitude, r.max_qp_negative);
  p.set(c::kQpMaxPositiveModifierMagnitude, r.max_qp_positive);
  p.set(c::kShrinkResistance, r.shrink_resistance);
  p.set(c::kShrinkInit, r.shrink_init);
  p.set(c::kGrowResistance, r.grow_resistance);
  p.set(c::kGrowInit, r.grow_init);
  for (uint32_t i = 0; i < 6; ++i) p.set(field(9, 4u * i, 4), r.correct[i]);
  return p.emit(w);
}

uint32_t avc_insert_dwords(uint32_t bits) { return 2u + (bits + 31u) / 32u; }

MemStatus emit_mfc_avc_insert_object(IntelMemCommandWriter& w, const AvcInsert& in) {
  namespace c = cmd::mfc_avc_pak_insert_object;
  constexpr uint32_t kMaxDataDwords = 0xFFFu;   // the 12-bit length field holds the data dwords (2 + n - 2)
  const uint32_t data_dwords = (in.bits + 31u) / 32u;
  const uint64_t valid_bytes = (uint64_t{in.bits} + 7u) / 8u;
  if (in.bits == 0 || data_dwords > kMaxDataDwords || in.data.size() < valid_bytes || in.skip_emulation_bytes > 15u) [[unlikely]]
    return MemStatus::BadArgument;
  if (!w.room(2u + data_dwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t last_bits = in.bits - 32u * (data_dwords - 1u);   // 1 to 32
  uint32_t flags = (last_bits << c::kDataBitsInLastDw.shift) | (in.skip_emulation_bytes << c::kSkipEmulationByteCount.shift);
  flags |= (in.emulation ? 1u << c::kEmulationByteBitsInsertEnable.shift : 0u) | (in.last_header ? 1u << c::kLastHeader.shift : 0u) |
           (in.end_of_slice ? 1u << c::kEndOfSlice.shift : 0u);
  bool ok = w.emit(mfx::kAvcInsertObject | data_dwords) && w.emit(flags);
  // The data dwords: bytes in bitstream order, the first in the lowest byte; the bits past `bits` are zero.
  const uint32_t tail_bits = in.bits & 7u;
  for (uint32_t d = 0; d < data_dwords && ok; ++d) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      const uint64_t index = uint64_t{d} * 4u + b;
      if (index >= valid_bytes) break;
      uint32_t byte = in.data[index];
      if (index + 1u == valid_bytes && tail_bits != 0) byte &= (0xFFu << (8u - tail_bits)) & 0xFFu;
      value |= byte << (8u * b);
    }
    ok = w.emit(value);
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_mfc_avc_slice_tail(IntelMemCommandWriter& w, bool last_slice) {
  static constexpr uint8_t kZeros[8] = {};
  AvcInsert tail;
  tail.data = ConstByteView(kZeros, sizeof(kZeros));
  tail.bits = last_slice ? 40u : 8u;
  tail.skip_emulation_bytes = last_slice ? 2u : 1u;
  tail.last_header = true;
  tail.end_of_slice = true;
  return emit_mfc_avc_insert_object(w, tail);
}

namespace {

bool position_ok(const AvcPakPosition& at) {
  return (at.x < mfx::kMaxWidthMbs) & (at.y < mfx::kMaxHeightMbs) & (at.qp <= 51u) & (at.max_bytes <= 0xFFu) & (at.target_bytes <= 0xFFu);
}

void set_position(Packet& p, const AvcPakPosition& at) {
  p.set_dword(4, (0xFFFFu << 16) | (at.y << 8) | at.x);
  p.set_dword(5, 0x000F000Fu);
  p.set_dword(6, (at.last_in_slice ? 1u << 26 : 0u) | at.qp);
  p.set_dword(10, (at.max_bytes << 24) | (at.target_bytes << 16));
}

}  // namespace

MemStatus emit_mfc_avc_pak_object_intra(IntelMemCommandWriter& w, const AvcIntraRecord& r, const AvcPakPosition& at) {
  if (!position_ok(at)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcPakObject, mfx::kAvcPakObjectDwords);
  p.set_dword(3, (7u << 17) | (r.msg[0] & 0xFFFFu));   // coded-DC flags Y, Cb, Cr
  set_position(p, at);
  p.set_dword(7, r.msg[1]);
  p.set_dword(8, r.msg[2]);
  p.set_dword(9, r.msg[3] & 0xFCu);
  return p.emit(w);
}

MemStatus emit_mfc_avc_pak_object_inter(IntelMemCommandWriter& w, const AvcInterRecord& r, const AvcPakPosition& at) {
  namespace c = cmd::mfc_avc_pak_object;
  if (!position_ok(at) || r.mv_count > 0x3FFu || r.mv_offset >= kOffsetLimit || !aligned(r.mv_offset, 32)) [[unlikely]]
    return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcPakObject, mfx::kAvcPakObjectDwords);
  p.set(c::kIndirectPakMvDataLength, r.mv_count);
  p.set(c::kIndirectPakMvDataStartAddressOffset, r.mv_offset);
  p.set_dword(3, r.msg0);
  set_position(p, at);
  p.set_dword(7, r.msg1);
  p.set_dword(8, r.ref_index[0]);
  p.set_dword(9, r.ref_index[1]);
  return p.emit(w);
}

// ---------------------------------------------------------------- CPU mode decision

namespace {

constexpr uint32_t kMb = 16;

bool plane_ok(const AvcLumaPlane& plane, uint32_t x, uint32_t y) {
  if (x >= plane.width_mbs || y >= plane.height_mbs || plane.pitch < uint64_t{plane.width_mbs} * kMb) [[unlikely]] return false;
  return plane.samples.size() >= uint64_t{plane.pitch} * (uint64_t{plane.height_mbs} * kMb - 1u) + uint64_t{plane.width_mbs} * kMb;
}

// Sample (px, py) of the plane, with px and py in samples relative to the macroblock's top-left corner (-1 for the neighbours).
struct Neighbourhood {
  const AvcLumaPlane& plane;
  uint64_t origin;   // offset of the macroblock's first sample
  uint8_t at(int32_t px, int32_t py) const {
    return plane.samples[static_cast<uint64_t>(static_cast<int64_t>(origin) + int64_t{py} * plane.pitch + px)];
  }
};

uint8_t clip_pixel(int32_t v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

}  // namespace

uint32_t avc_intra_availability(uint32_t x, uint32_t y, uint32_t width_mbs, uint32_t slice_first_row) {
  const bool left = x != 0;
  const bool top = y > slice_first_row;
  uint32_t avail = left ? kAvcAvailLeft : 0u;
  avail |= top ? kAvcAvailTop : 0u;
  avail |= (left & top) ? kAvcAvailTopLeft : 0u;
  avail |= (top & (x + 1u < width_mbs)) ? kAvcAvailTopRight : 0u;
  return avail;
}

bool avc_intra16_predict(const AvcLumaPlane& plane, uint32_t x, uint32_t y, uint32_t avail, AvcIntra16Mode mode, uint8_t (&out)[256]) {
  if (!plane_ok(plane, x, y)) [[unlikely]] return false;
  const bool left = (avail & kAvcAvailLeft) == kAvcAvailLeft, top = (avail & kAvcAvailTop) != 0, top_left = (avail & kAvcAvailTopLeft) != 0;
  // The availability must be one the macroblock's position allows (the neighbours are read from the plane).
  if ((left && x == 0) || (top && y == 0) || (top_left && (!left || !top))) [[unlikely]] return false;
  const Neighbourhood n{plane, (uint64_t{y} * kMb) * plane.pitch + uint64_t{x} * kMb};
  switch (mode) {
    case AvcIntra16Mode::Vertical:
      if (!top) [[unlikely]] return false;
      for (uint32_t r = 0; r < kMb; ++r)
        for (uint32_t c = 0; c < kMb; ++c) out[r * kMb + c] = n.at(static_cast<int32_t>(c), -1);
      return true;
    case AvcIntra16Mode::Horizontal:
      if (!left) [[unlikely]] return false;
      for (uint32_t r = 0; r < kMb; ++r)
        for (uint32_t c = 0; c < kMb; ++c) out[r * kMb + c] = n.at(-1, static_cast<int32_t>(r));
      return true;
    case AvcIntra16Mode::Dc: {
      // 8.3.3.3.
      uint32_t sum = 0;
      for (uint32_t i = 0; i < kMb; ++i) {
        sum += top ? n.at(static_cast<int32_t>(i), -1) : 0u;
        sum += left ? n.at(-1, static_cast<int32_t>(i)) : 0u;
      }
      const uint32_t dc = (top && left) ? (sum + 16u) >> 5 : (top || left) ? (sum + 8u) >> 4 : 128u;
      for (uint8_t& v : out) v = static_cast<uint8_t>(dc);
      return true;
    }
    case AvcIntra16Mode::Plane: {
      // 8.3.3.4: needs the top, left and top-left neighbours.
      if (!(top && left && top_left)) [[unlikely]] return false;
      int32_t h = 0, v = 0;
      for (int32_t i = 0; i < 8; ++i) {
        h += (i + 1) * (int32_t{n.at(8 + i, -1)} - int32_t{n.at(6 - i, -1)});
        v += (i + 1) * (int32_t{n.at(-1, 8 + i)} - int32_t{n.at(-1, 6 - i)});
      }
      const int32_t a = 16 * (int32_t{n.at(-1, 15)} + int32_t{n.at(15, -1)});
      const int32_t b = (5 * h + 32) >> 6, c = (5 * v + 32) >> 6;
      for (int32_t r = 0; r < 16; ++r)
        for (int32_t col = 0; col < 16; ++col) out[r * 16 + col] = clip_pixel((a + b * (col - 7) + c * (r - 7) + 16) >> 5);
      return true;
    }
  }
  return false;
}

bool avc_intra_decide(const AvcLumaPlane& plane, uint32_t x, uint32_t y, uint32_t slice_first_row, AvcIntraRecord* record, uint32_t* sad) {
  if (!plane_ok(plane, x, y) || slice_first_row > y) [[unlikely]] return false;
  const uint32_t avail = avc_intra_availability(x, y, plane.width_mbs, slice_first_row);
  const Neighbourhood n{plane, (uint64_t{y} * kMb) * plane.pitch + uint64_t{x} * kMb};
  static constexpr AvcIntra16Mode kOrder[4] = {AvcIntra16Mode::Dc, AvcIntra16Mode::Vertical, AvcIntra16Mode::Horizontal,
                                               AvcIntra16Mode::Plane};
  uint32_t best_sad = UINT32_MAX;
  AvcIntra16Mode best = AvcIntra16Mode::Dc;
  for (AvcIntra16Mode mode : kOrder) {
    uint8_t pred[256];
    if (!avc_intra16_predict(plane, x, y, avail, mode, pred)) continue;   // a mode the neighbours do not allow
    uint32_t cost = 0;
    for (uint32_t r = 0; r < kMb; ++r)
      for (uint32_t c = 0; c < kMb; ++c) {
        const int32_t d = int32_t{n.at(static_cast<int32_t>(c), static_cast<int32_t>(r))} - int32_t{pred[r * kMb + c]};
        cost += static_cast<uint32_t>(d < 0 ? -d : d);
      }
    if (cost < best_sad) {
      best_sad = cost;
      best = mode;
    }
  }
  AvcIntraRecord out;
  out.msg[0] = kAvcRecordIntraFlag;   // intra, 16x16 (bits 5:4 = 0)
  out.msg[1] = static_cast<uint32_t>(best);
  out.msg[3] = avail;                 // chroma mode 0 (DC)
  *record = out;
  *sad = best_sad;
  return true;
}

bool avc_intra_records(const AvcLumaPlane& plane, uint32_t rows_per_slice, ArrayView<uint8_t> out) {
  if (rows_per_slice == 0 || !plane_ok(plane, plane.width_mbs - 1u, plane.height_mbs - 1u) ||
      out.size() < uint64_t{plane.width_mbs} * plane.height_mbs * kAvcIntraRecordBytes) [[unlikely]]
    return false;
  uint64_t offset = 0;
  for (uint32_t y = 0; y < plane.height_mbs; ++y) {
    const uint32_t first_row = y - y % rows_per_slice;
    for (uint32_t x = 0; x < plane.width_mbs; ++x) {
      AvcIntraRecord r;
      uint32_t sad = 0;
      if (!avc_intra_decide(plane, x, y, first_row, &r, &sad)) [[unlikely]] return false;
      for (uint32_t i = 0; i < 4; ++i) store32(out, offset + 4u * i, r.msg[i]);
      offset += kAvcIntraRecordBytes;
    }
  }
  return true;
}

// ---------------------------------------------------------------- status registers

static_assert(video_status::kVideoStatusRegisterCount == kAvcStatusDwords, "one status dword per register of 5.5");

MemStatus emit_avc_status_reads(IntelMemCommandWriter& w, uint64_t block) {
  if (block == 0 || !aligned(block, 64) || block > kAddressLimit - kAvcStatusBytes) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kAvcStatusReadDwords)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus status = emit_mfx_flush(w);
  for (uint32_t i = 0; i < kAvcStatusDwords && status == MemStatus::Ok; ++i) {
    const uint32_t store[3] = {mi::kStoreRegisterMem | mi::kStoreRegisterMemGgtt, video_status::kVideoStatusRegisters[i].offset,
                               static_cast<uint32_t>(block + 4u * i)};
    status = w.emit(ArrayView<const uint32_t>(store, 3)) ? MemStatus::Ok : MemStatus::NoSpace;
  }
  return status;
}

bool avc_parse_status(ConstByteView block, AvcEncodeStatus* out) {
  if (block.size() < kAvcStatusBytes) [[unlikely]] return false;
  AvcEncodeStatus s;
  s.error_flags = load32(block, 0);
  s.error_count = load32(block, 4) & 0xFFFu;
  s.slice_bytes = load32(block, 8);
  s.slice_bits = load32(block, 12);
  s.cabac_zero_words = load32(block, 16);
  s.padding_bytes = load32(block, 20);
  s.status_mask = load32(block, 24);
  s.status_control = load32(block, 28);
  s.frame_bytes = load32(block, 32);
  s.frame_bits = load32(block, 36);
  s.cabac_bins = load32(block, 40);
  *out = s;
  return true;
}

// ---------------------------------------------------------------- rate control

namespace {

// The QP step (6 per doubling, 2^(1/6) per step) that takes `small` to at least `big`: whole doublings first, then the sixths by
// comparison with 2^(i/6) in 16.16 (exact for whole ratios). At least 1, at most 51.
uint32_t qp_step(uint64_t big, uint64_t small) {
  static constexpr uint64_t kSixths[7] = {65536, 73562, 82570, 92682, 104032, 116772, 131072};
  constexpr uint64_t kLimit = uint64_t{1} << 40;   // keeps the products below 2^57
  if (big > kLimit) big = kLimit;
  uint64_t s = small == 0 ? 1u : small;
  if (s >= big) return 1;
  uint32_t step = 0;
  while (s * 2u <= big && step < 51u) {
    s *= 2u;
    step += 6u;
  }
  uint32_t i = 0;
  while (i < 6u && s * kSixths[i] < big * 65536u) ++i;
  step += i;
  return step == 0 ? 1u : step > 51u ? 51u : step;
}

void commit(AvcRateState* st, uint64_t bits) {
  st->fullness = bits >= st->fullness ? 0u : st->fullness - bits;
  st->fullness += st->per_picture;
  if (st->fullness > st->buffer_bits) st->fullness = st->buffer_bits;   // VBR: a full buffer stops filling; CBR re-encoded before
  st->attempt = 0;
}

}  // namespace

bool avc_rate_start(const AvcRateConfig& c, AvcRateState* state) {
  if (c.min_qp > c.max_qp || c.max_qp > 51u || c.qp > 51u || c.max_attempts == 0) [[unlikely]] return false;
  AvcRateState s;
  s.config = c;
  s.qp = c.qp < c.min_qp ? c.min_qp : c.qp > c.max_qp ? c.max_qp : c.qp;
  if (c.mode != AvcRateMode::Cqp) {
    if (c.bitrate == 0 || c.fps_numerator == 0 || c.fps_denominator == 0 || c.bitrate > (uint64_t{1} << 40)) [[unlikely]] return false;
    s.per_picture = c.bitrate * c.fps_denominator / c.fps_numerator;
    s.buffer_bits = c.buffer_bits != 0 ? c.buffer_bits : c.bitrate;
    if (s.per_picture == 0 || s.buffer_bits < s.per_picture || c.initial_fullness > s.buffer_bits) [[unlikely]] return false;
    s.fullness = c.initial_fullness != 0 ? c.initial_fullness : s.buffer_bits / 2u;
  }
  *state = s;
  return true;
}

AvcRateVerdict avc_rate_update(AvcRateState* st, uint64_t bits, int32_t suggested) {
  const AvcRateConfig& c = st->config;
  if (c.mode == AvcRateMode::Cqp) {
    st->attempt = 0;
    return AvcRateVerdict::Accept;
  }
  ++st->attempt;
  const uint32_t hint = static_cast<uint32_t>(suggested < 0 ? -suggested : suggested);
  const bool too_big = bits > st->fullness;
  // CBR: the buffer must not overflow after the next interval, so a picture must take at least this much.
  const uint64_t fill = st->fullness + st->per_picture;
  const uint64_t needed = fill > st->buffer_bits ? fill - st->buffer_bits : 0u;
  const bool too_small = c.mode == AvcRateMode::Cbr && !too_big && bits < needed;
  if (!too_big && !too_small) {
    commit(st, bits);
    // Steer the next picture towards a half-full buffer.
    const uint64_t quarter = st->buffer_bits / 4u;
    if (st->fullness < quarter && st->qp < c.max_qp) ++st->qp;
    else if (st->fullness > st->buffer_bits - quarter && st->qp > c.min_qp && c.mode == AvcRateMode::Cbr) --st->qp;
    return AvcRateVerdict::Accept;
  }
  const bool spent = st->attempt >= c.max_attempts;
  if (too_big) {
    if (st->qp >= c.max_qp || spent) {
      commit(st, bits);
      return AvcRateVerdict::GiveUp;
    }
    const uint32_t step = hint != 0 ? hint : qp_step(bits, st->fullness);
    st->qp = step >= c.max_qp - st->qp ? c.max_qp : st->qp + step;
    return AvcRateVerdict::Reencode;
  }
  if (st->qp <= c.min_qp || spent) {
    commit(st, bits);
    return AvcRateVerdict::GiveUp;
  }
  const uint32_t step = hint != 0 ? hint : qp_step(needed, bits);
  st->qp = step >= st->qp - c.min_qp ? c.min_qp : st->qp - step;
  return AvcRateVerdict::Reencode;
}

// ---------------------------------------------------------------- batches

namespace {

class Steps {
 public:
  explicit Steps(ArrayView<uint32_t> space) : w_(space) {}
  IntelMemCommandWriter& w() { return w_; }
  bool step(MemStatus status) {
    if (status_ == MemStatus::Ok) status_ = status;
    return status_ == MemStatus::Ok;
  }
  bool ok() const { return status_ == MemStatus::Ok; }
  MemStatus finish(uint32_t* dwords) {
    if (ok()) step(emit_batch_end(w_));
    *dwords = ok() ? static_cast<uint32_t>(w_.count()) : 0u;
    return status_;
  }

 private:
  IntelMemCommandWriter w_;
  MemStatus status_ = MemStatus::Ok;
};

bool same_layout(const MfxSurface& a, const MfxSurface& b) {
  return a.width == b.width && a.height == b.height && a.pitch == b.pitch && a.chroma_row == b.chroma_row;
}

}  // namespace

MemStatus build_avc_pak_batch(const AvcPakJob& job, ArrayView<uint32_t> space, uint32_t* dwords) {
  *dwords = 0;
  const AvcPakTarget& t = job.target;
  const AvcEncodePicture& pic = job.picture;
  if (!avc_encode_picture_valid(pic) || !mfx_surface_valid(t.reconstructed) || !mfx_surface_valid(t.source) ||
      !same_layout(t.reconstructed, t.source) || t.reconstructed.width > pic.width_mbs * 16u ||
      t.reconstructed.height > pic.height_mbs * 16u) [[unlikely]]
    return MemStatus::BadArgument;
  if (t.intra_row_store == 0 || t.deblocking_row_store == 0 || t.bsd_row_store == 0 || t.mb_status == 0 || t.vme_output == 0 ||
      t.coded.bitstream == 0 || job.slice_batch == 0 || !aligned(job.slice_batch, 8)) [[unlikely]]
    return MemStatus::BadArgument;

  Steps b(space);
  MfxPipeMode mode;
  mode.codec = MfxCodec::Avc;
  mode.encode = true;
  mode.post_deblocking_output = true;
  mode.stream_out = true;
  MfxPipeBuffers buffers;
  buffers.post_deblocking = t.reconstructed.address;
  buffers.source = t.source.address;
  buffers.stream_out = t.stream_out;
  buffers.intra_row_store = t.intra_row_store;
  buffers.deblocking_row_store = t.deblocking_row_store;
  bool any_reference = false;
  for (uint32_t i = 0; i < mfx::kFrameStores; ++i) {
    buffers.references[i] = t.references[i];
    any_reference |= t.references[i] != 0;
  }
  buffers.mb_status = t.mb_status;
  b.step(emit_mfx_flush(b.w())) && b.step(emit_mfx_pipe_mode_select(b.w(), mode)) &&
      b.step(emit_mfx_surface_state(b.w(), t.reconstructed)) && b.step(emit_mfx_pipe_buf_addr_state(b.w(), buffers)) &&
      b.step(emit_mfx_ind_obj_base_encode(b.w(), t.vme_output, t.coded.bitstream, t.coded.bitstream_end)) &&
      b.step(emit_mfx_bsp_buf_base_addr_state(b.w(), t.bsd_row_store, 0, 0)) && b.step(emit_mfx_avc_img_state_encode(b.w(), pic)) &&
      b.step(emit_mfx_avc_qm_state_flat(b.w())) && b.step(emit_mfc_avc_fqm_state_flat(b.w())) &&
      b.step(emit_mfx_avc_directmode_state_encode(b.w(), t.direct));
  if (any_reference && b.ok()) {
    // List 0: the bound stores in slot order as short-term frames; the rest unused (3.3: never an entry naming an empty slot).
    uint8_t entries[mfx::kRefListEntries];
    uint32_t n = 0;
    for (uint8_t& e : entries) e = kAvcRefUnused;
    for (uint32_t slot = 0; slot < mfx::kFrameStores; ++slot) {
      if (t.references[slot] == 0) continue;
      AvcRefEntry e;
      e.present = true;
      e.slot = slot;
      if (!avc_ref_entry_byte(e, &entries[n++])) [[unlikely]] b.step(MemStatus::BadArgument);
    }
    b.step(emit_mfx_avc_ref_idx_state(b.w(), 0, entries));
  }
  b.step(emit_batch_start(b.w(), job.slice_batch, false));
  // The jump does not return; the end keeps the batch well formed for the 10.3 rules.
  return b.finish(dwords);
}

uint64_t avc_slice_batch_dwords(const AvcEncodePicture& picture, ArrayView<const AvcPakSlice> slices) {
  uint64_t n = 0;
  for (uint64_t i = 0; i < slices.size(); ++i) {
    const AvcPakSlice& s = slices[i];
    n += mfx::kAvcSliceDwords;
    for (const AvcInsert& h : s.headers) n += avc_insert_dwords(h.bits);
    n += uint64_t{s.state.mb_count} * mfx::kAvcPakObjectDwords;
    n += avc_insert_dwords(i + 1u == slices.size() ? 40u : 8u);
  }
  (void)picture;
  return n + kAvcStatusReadDwords + 1u + 2u;   // the zero dword, MI_BATCH_BUFFER_END and its pad
}

MemStatus build_avc_slice_batch(const AvcEncodePicture& pic, ArrayView<const AvcPakSlice> slices, ConstByteView records,
                                uint64_t status_block, ArrayView<uint32_t> space, uint32_t* dwords) {
  *dwords = 0;
  if (!avc_encode_picture_valid(pic) || slices.size() == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t mbs = pic.width_mbs * pic.height_mbs;
  if (records.size() < uint64_t{mbs} * kAvcIntraRecordBytes) [[unlikely]] return MemStatus::BadArgument;
  uint32_t expected = 0;
  for (const AvcPakSlice& s : slices) {
    // Intra records only (the PAK objects are the intra form), in order and without gaps.
    if (s.state.type != AvcSliceType::I || s.state.first_mb != expected || !encode_slice_valid(pic, s.state)) [[unlikely]]
      return MemStatus::BadArgument;
    expected += s.state.mb_count;
  }
  if (expected != mbs) [[unlikely]] return MemStatus::BadArgument;

  Steps b(space);
  for (uint64_t i = 0; i < slices.size() && b.ok(); ++i) {
    const AvcPakSlice& s = slices[i];
    b.step(emit_mfx_avc_slice_state_encode(b.w(), pic, s.state));
    for (const AvcInsert& h : s.headers) b.step(emit_mfc_avc_insert_object(b.w(), h));
    for (uint32_t k = 0; k < s.state.mb_count && b.ok(); ++k) {
      const uint32_t mb = s.state.first_mb + k;
      AvcIntraRecord r;
      for (uint32_t d = 0; d < 4; ++d) r.msg[d] = load32(records, uint64_t{mb} * kAvcIntraRecordBytes + 4u * d);
      AvcPakPosition at;
      at.x = mb % pic.width_mbs;
      at.y = mb / pic.width_mbs;
      at.last_in_slice = k + 1u == s.state.mb_count;
      at.qp = s.state.qp;
      b.step(emit_mfc_avc_pak_object_intra(b.w(), r, at));
    }
    b.step(emit_mfc_avc_slice_tail(b.w(), i + 1u == slices.size()));
  }
  b.step(emit_avc_status_reads(b.w(), status_block));
  if (b.ok() && !b.w().emit(0u)) [[unlikely]] b.step(MemStatus::NoSpace);   // the zero dword before the end (5.4)
  return b.finish(dwords);
}

}  // namespace hardware::intel_gen6
