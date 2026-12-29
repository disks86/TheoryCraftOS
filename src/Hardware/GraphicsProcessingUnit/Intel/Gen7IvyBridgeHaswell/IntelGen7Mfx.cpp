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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7MediaLayouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using layout::Field;

namespace {

namespace m7 = media::gen7;
namespace m75 = media::gen75;

constexpr uint32_t kBatchBufferEnd = 0x05000000u, kNoop = 0;
constexpr uint32_t kMaxWords = 128;   // the longest command built on the stack (JPEG_HUFF_TABLE_STATE: 53, WEIGHTOFFSET: 98)

bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1u)) == 0; }
bool buffer_ok(uint32_t address) { return aligned(address, mfx::kBufferAlign); }   // 0 (none) passes

// A command under construction: dwords zeroed, the header with its length, fields placed only when they fit.
struct Command {
  uint32_t words[kMaxWords] = {};
  uint32_t dwords = 0;
  bool fits = true;

  Command(uint32_t header, uint32_t length) : dwords(length) { words[0] = header | (length - 2u); }
  void put(const Field& field, uint32_t value) {
    if (!field.fits(value)) [[unlikely]] {
      fits = false;
      return;
    }
    words[field.dword] |= field.place(value);
  }
  // A signed value in a two's-complement field.
  void put_signed(const Field& field, int32_t value) {
    const int32_t lo = -(int32_t(1) << (field.bits - 1)), hi = (int32_t(1) << (field.bits - 1)) - 1;
    if (value < lo || value > hi) [[unlikely]] {
      fits = false;
      return;
    }
    words[field.dword] |= field.place(uint32_t(value) & ((1u << field.bits) - 1u));
  }
  [[nodiscard]] MemStatus emit(IntelMemCommandWriter& w) const {
    if (!fits) [[unlikely]] return MemStatus::BadArgument;
    if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
    return w.emit(ArrayView<const uint32_t>(words, dwords)) ? MemStatus::Ok : MemStatus::NoSpace;
  }
};

uint32_t end_dwords(uint64_t count_before_end) { return ((count_before_end + 1u) & 1u) != 0 ? 2u : 1u; }

uint32_t pipe_buf_dwords(MfxForm f) { return mfx_long(f) ? mfx::kPipeBufLongDwords : mfx::kPipeBufShortDwords; }
uint32_t ind_obj_dwords(MfxForm f) { return mfx_long(f) ? mfx::kIndObjLongDwords : mfx::kIndObjShortDwords; }
uint32_t bsp_dwords(MfxForm f) { return mfx_long(f) ? mfx::kBspLongDwords : mfx::kBspShortDwords; }
uint32_t img_dwords(MfxForm f) { return mfx_gen75(f) ? mfx::kAvcImgStateGen75Dwords : mfx::kAvcImgStateGen7Dwords; }
uint32_t direct_dwords(MfxForm f) { return mfx_long(f) ? mfx::kAvcDirectModeLongDwords : mfx::kAvcDirectModeShortDwords; }

uint32_t round_scratch(uint64_t bytes) {
  return uint32_t((bytes + mfx::kScratchAlign - 1u) & ~uint64_t(mfx::kScratchAlign - 1u));
}

// ---------------------------------------------------------------------------------------------------------- AVC helpers

bool avc_field(const AvcPicture& p) { return p.structure != AvcStructure::Frame; }
// Macroblock rows of the picture being decoded (a field has half the frame's).
uint32_t avc_rows(const AvcPicture& p) { return avc_field(p) ? p.height_mbs / 2u : p.height_mbs; }
// Addressable slice starts: first_mb_in_slice counts macroblock pairs in an MBAFF frame.
uint32_t avc_slice_units(const AvcPicture& p) { return p.width_mbs * (p.mbaff ? avc_rows(p) / 2u : avc_rows(p)); }

struct MbPosition {
  uint32_t horizontal, vertical;
};
MbPosition avc_position(const AvcPicture& p, uint32_t first_mb) {
  MbPosition pos{first_mb % p.width_mbs, first_mb / p.width_mbs};
  if (p.mbaff) pos.vertical <<= 1;
  return pos;
}

bool avc_picture_ok(const AvcPicture& p) {
  if (p.width_mbs == 0 || p.width_mbs > mfx::kMaxMbs || p.height_mbs == 0 || p.height_mbs > mfx::kMaxMbs) [[unlikely]] return false;
  if (p.chroma_format_idc > 1 || p.weighted_bipred_idc > 2 || uint32_t(p.structure) > uint32_t(AvcStructure::BottomField)) [[unlikely]]
    return false;
  if (p.chroma_qp_index_offset < -12 || p.chroma_qp_index_offset > 12 || p.second_chroma_qp_index_offset < -12 ||
      p.second_chroma_qp_index_offset > 12) [[unlikely]]
    return false;
  // Fields and MBAFF frames exist only in sequences without frame_mbs_only, and both need an even number of frame rows.
  if ((avc_field(p) || p.mbaff) && (p.frame_mbs_only || (p.height_mbs & 1u) != 0)) [[unlikely]] return false;
  if (p.mbaff && avc_field(p)) [[unlikely]] return false;
  return true;
}

bool avc_slice_ok(const AvcPicture& p, const AvcSlice& s) {
  if (s.slice_type > 9 || s.first_mb >= avc_slice_units(p)) [[unlikely]] return false;
  if (s.num_ref_idx_l0 > mfx::kRefIdxEntries || s.num_ref_idx_l1 > mfx::kRefIdxEntries) [[unlikely]] return false;
  if (s.luma_log2_weight_denom > 7 || s.chroma_log2_weight_denom > 7) [[unlikely]] return false;
  if (s.disable_deblocking_filter_idc > 2 || s.cabac_init_idc > 2) [[unlikely]] return false;
  if (s.slice_alpha_c0_offset_div2 < -6 || s.slice_alpha_c0_offset_div2 > 6 || s.slice_beta_offset_div2 < -6 ||
      s.slice_beta_offset_div2 > 6) [[unlikely]]
    return false;
  if (avc_slice_qp(s) < 0) [[unlikely]] return false;
  // The slice must reach past its header, and its offset fits the 29-bit field.
  const uint32_t bits = p.cabac ? (s.header_bit_offset + 7u) & ~7u : s.header_bit_offset;
  if (s.data_size == 0 || (bits >> 3) >= s.data_size || (bits >> 3) > 0xFFFFu || s.data_offset >= (1u << 29)) [[unlikely]] return false;
  return true;
}

bool avc_weighted_list(const AvcPicture& p, uint32_t engine_type, uint32_t list) {
  if (engine_type == 0) return list == 0 && p.weighted_pred;
  if (engine_type == 1) return p.weighted_bipred_idc == 1;
  return false;
}
uint32_t avc_ref_lists(uint32_t engine_type) { return engine_type == 0 ? 1u : engine_type == 1 ? 2u : 0u; }

// ---------------------------------------------------------------------------------------------------------- MPEG-2 helpers

uint32_t mpeg2_rows(const Mpeg2Picture& p) { return p.field() ? p.height_mbs / 2u : p.height_mbs; }

bool mpeg2_picture_ok(const Mpeg2Picture& p) {
  if (p.width_mbs == 0 || p.width_mbs > mfx::kMaxMbs || p.height_mbs == 0 || p.height_mbs > mfx::kMaxMbs) [[unlikely]] return false;
  if (p.picture_coding_type < 1 || p.picture_coding_type > 3 || p.picture_structure < 1 || p.picture_structure > 3) [[unlikely]]
    return false;
  if (p.intra_dc_precision > 3) [[unlikely]] return false;
  for (const auto& pair : p.f_code)
    for (uint32_t f : pair)
      if (f == 0 || f > 15) [[unlikely]] return false;
  if (p.field() && (p.height_mbs & 1u) != 0) [[unlikely]] return false;
  if (p.second_field && !p.field()) [[unlikely]] return false;
  return true;
}

struct Mpeg2Position {
  uint32_t horizontal, vertical;
};

}  // namespace

// ---------------------------------------------------------------------------------------------------------- forms and sizes

MfxForm mfx_form(const Gen7Variant& v) {
  if (!v.hsw()) return MfxForm::Gen7;
  return v.revision < 2 ? MfxForm::Gen75Short : MfxForm::Gen75Long;
}

bool mfx_scratch_sizes(MfxCodec codec, const Gen7Variant& v, uint32_t w, uint32_t h, bool interlaced, MfxScratchSizes* out) {
  if (w == 0 || w > mfx::kMaxMbs || h == 0 || h > mfx::kMaxMbs) [[unlikely]] return false;
  MfxScratchSizes s;
  switch (codec) {
    case MfxCodec::Avc:
      s.intra_row = round_scratch(uint64_t(w) * 64u);
      s.deblocking_row = round_scratch(uint64_t(w) * 256u);
      s.bsd_mpc_row = round_scratch(uint64_t(w) * 128u);
      s.mpr_row = round_scratch(uint64_t(w) * 128u);
      if (v.hsw()) {
        s.direct_mv = round_scratch(uint64_t(w) * h * 128u);
      } else {
        s.direct_mv = round_scratch(uint64_t(w) * (h + 1u) * 64u);
        s.direct_mv_bottom = s.direct_mv;
      }
      break;
    case MfxCodec::Mpeg2:
      s.bsd_mpc_row = round_scratch(uint64_t(w) * 96u);
      break;
    case MfxCodec::Vc1:
      s.intra_row = round_scratch(uint64_t(w) * 64u);
      s.deblocking_row = round_scratch(uint64_t(w) * 448u);
      s.bsd_mpc_row = round_scratch(uint64_t(w) * 96u);
      // One 4-bit value per macroblock, rows starting on a byte; the frame's height covers a field's too.
      s.bitplane = round_scratch(uint64_t((w + 1u) / 2u) * h);
      // The engine assumes 128 macroblocks per row whatever the width; the bottom-field buffer counts 32-line units.
      s.direct_mv = round_scratch(uint64_t(8192u) * h);
      if (interlaced) s.direct_mv_bottom = round_scratch(uint64_t(8192u) * ((h + 1u) / 2u));
      break;
    case MfxCodec::Jpeg:
      break;
    default:
      return false;
  }
  *out = s;
  return true;
}

// ---------------------------------------------------------------------------------------------------------- common commands

MemStatus mfx_flush(IntelMemCommandWriter& w) {
  namespace f = layout::gen7::mi_flush_dw;
  if (!w.room(f::kDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t words[f::kDwords] = {f::kHeader | (f::kDwords - f::kBias) | f::kVideoPipelineCacheInvalidate.place(1), 0, 0, 0};
  return w.emit(ArrayView<const uint32_t>(words, f::kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus mfx_batch_end(IntelMemCommandWriter& w) {
  const uint32_t n = end_dwords(w.count());
  if (!w.room(n)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t words[2] = {kBatchBufferEnd, kNoop};
  return w.emit(ArrayView<const uint32_t>(words, n)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus mfx_pipe_mode_select(IntelMemCommandWriter& w, uint32_t standard, bool post, bool pre) {
  namespace c = m7::mfx_pipe_mode_select;
  if (standard > mfx::kStandardJpeg || post == pre) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kPipeModeSelectDwords);
  cmd.put(c::kStandardSelect, standard);
  cmd.put(c::kCodecSelect, c::kCodecSelect_Decode);
  cmd.put(c::kPreDeblockingOutputEnable, pre ? 1u : 0u);
  cmd.put(c::kPostDeblockingOutputEnable, post ? 1u : 0u);
  cmd.put(c::kDecoderModeSelect, c::kDecoderModeSelect_VldMode);
  cmd.put(c::kDecoderShortFormatMode, c::kDecoderShortFormatMode_LongFormatDriverInterface);
  return cmd.emit(w);
}

MemStatus check_mfx_surface(const MfxSurface& s) {
  uint32_t bytes_per_pixel = 1;
  bool planar = false;
  switch (s.format) {
    case mfx::kFormatYcrcbNormal:
    case mfx::kFormatYcrcbSwapY:
      bytes_per_pixel = 2;
      break;
    case mfx::kFormatR8g8b8a8:
      bytes_per_pixel = 4;
      break;
    case mfx::kFormatPlanar420:
    case mfx::kFormatPlanar411:
    case mfx::kFormatPlanar422:
      planar = true;
      break;
    case mfx::kFormatMonochrome:
      break;
    default:
      return MemStatus::BadArgument;
  }
  if (s.address == 0 || !aligned(s.address, mfx::kTileBytes)) [[unlikely]] return MemStatus::BadArgument;
  if (s.width == 0 || s.height == 0 || s.width > mfx::kMaxDimension || s.height > mfx::kMaxDimension) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.pitch == 0 || s.pitch % mfx::kYTileWidth != 0 || s.pitch > (1u << 17) || s.pitch < uint64_t(s.width) * bytes_per_pixel)
      [[unlikely]]
    return MemStatus::BadArgument;
  uint64_t rows = s.height;
  const uint32_t chroma_rows = s.format == mfx::kFormatPlanar420 ? (s.height + 1u) / 2u : s.height;
  if (s.interleave_chroma) {
    // NV12: the CbCr plane below the luma; no separate Cr offset.
    if (s.format != mfx::kFormatPlanar420 || s.cb_row < s.height || s.cb_row >= (1u << 15) || s.cr_row != 0) [[unlikely]]
      return MemStatus::BadArgument;
    rows = uint64_t(s.cb_row) + chroma_rows;
  } else if (planar) {
    if (s.cb_row < s.height || s.cb_row >= (1u << 15) || s.cr_row < uint64_t(s.cb_row) + chroma_rows || s.cr_row >= (1u << 16))
        [[unlikely]]
      return MemStatus::BadArgument;
    rows = uint64_t(s.cr_row) + chroma_rows;
  } else if (s.cb_row != 0 || s.cr_row != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (uint64_t(s.address) + rows * s.pitch > (uint64_t(1) << 32)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus mfx_surface_state(IntelMemCommandWriter& w, const MfxSurface& s) {
  namespace c = m7::mfx_surface_state;
  if (const MemStatus st = check_mfx_surface(s); st != MemStatus::Ok) [[unlikely]] return st;
  Command cmd(c::kHeader, mfx::kSurfaceStateDwords);
  cmd.put(c::kHeight, s.height - 1u);
  cmd.put(c::kWidth, s.width - 1u);
  cmd.put(c::kSurfaceFormat, s.format);
  cmd.put(c::kInterleaveChroma, s.interleave_chroma ? 1u : 0u);
  cmd.put(c::kSurfacePitch, s.pitch - 1u);
  cmd.put(c::kTiledSurface, 1);
  cmd.put(c::kTileWalk, c::kTileWalk_Ymajor);
  cmd.put(c::kYOffsetForUCb, s.cb_row);
  cmd.put(c::kYOffsetForVCr, s.cr_row);
  return cmd.emit(w);
}

MemStatus mfx_pipe_buf_addr_state(IntelMemCommandWriter& w, MfxForm form, const MfxPipeBuffers& b) {
  if (!buffer_ok(b.pre_deblocking) || !buffer_ok(b.post_deblocking) || !buffer_ok(b.intra_row) || !buffer_ok(b.deblocking_row))
      [[unlikely]]
    return MemStatus::BadArgument;
  for (uint32_t r : b.reference)
    if (!buffer_ok(r)) [[unlikely]] return MemStatus::BadArgument;
  if (mfx_long(form)) {
    namespace c = m75::mfx_pipe_buf_addr_state;
    Command cmd(c::kHeader, mfx::kPipeBufLongDwords);
    // Each address is a 64-bit pair followed by an attribute dword (0: the page table's caching); the high halves are 0 in the
    // 32-bit space. The 16 references take two dwords each and share the attribute dword DW51.
    cmd.words[c::kPreDeblockingDestinationAddress.dword] = b.pre_deblocking;
    cmd.words[c::kPostDeblockingDestinationAddress.dword] = b.post_deblocking;
    cmd.words[c::kIntraRowStoreScratchBufferAddress.dword] = b.intra_row;
    cmd.words[c::kDeblockingFilterRowStoreScratchAddress.dword] = b.deblocking_row;
    for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) cmd.words[c::kGroup0.first_dword + 2u * i] = b.reference[i];
    return cmd.emit(w);
  }
  namespace c = m7::mfx_pipe_buf_addr_state;
  Command cmd(c::kHeader, mfx::kPipeBufShortDwords);
  cmd.words[c::kPreDeblockingDestinationAddress.dword] = b.pre_deblocking;
  cmd.words[c::kPostDeblockingDestinationAddress.dword] = b.post_deblocking;
  cmd.words[c::kIntraRowStoreScratchBufferAddress.dword] = b.intra_row;
  cmd.words[c::kDeblockingFilterRowStoreScratchBufferAddress.dword] = b.deblocking_row;
  for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) cmd.words[c::kGroup0.first_dword + i] = b.reference[i];
  return cmd.emit(w);
}

MemStatus mfx_ind_obj_base_addr_state(IntelMemCommandWriter& w, MfxForm form, uint32_t bitstream) {
  if (bitstream == 0 || !aligned(bitstream, mfx::kTileBytes)) [[unlikely]] return MemStatus::BadArgument;
  if (mfx_long(form)) {
    namespace c = m75::mfx_ind_obj_base_addr_state;
    Command cmd(c::kHeader, mfx::kIndObjLongDwords);
    cmd.words[c::kMfxIndirectBitstreamObjectAddress.dword] = bitstream;
    cmd.words[c::kMfxIndirectBitstreamObjectAccessUpperBound.dword] = mfx::kBitstreamBound;
    return cmd.emit(w);
  }
  namespace c = m7::mfx_ind_obj_base_addr_state;
  Command cmd(c::kHeader, mfx::kIndObjShortDwords);
  cmd.words[c::kMfxIndirectBitstreamObjectAddress.dword] = bitstream;
  cmd.words[c::kMfxIndirectBitstreamObjectAccessUpperBound.dword] = mfx::kBitstreamBound;
  return cmd.emit(w);
}

MemStatus mfx_bsp_buf_base_addr_state(IntelMemCommandWriter& w, MfxForm form, uint32_t bsd_mpc, uint32_t mpr, uint32_t bitplane) {
  if (!buffer_ok(bsd_mpc) || !buffer_ok(mpr) || !buffer_ok(bitplane)) [[unlikely]] return MemStatus::BadArgument;
  if (mfx_long(form)) {
    namespace c = m75::mfx_bsp_buf_base_addr_state;
    Command cmd(c::kHeader, mfx::kBspLongDwords);
    cmd.words[c::kBsdMpcRowStoreScratchBufferAddress.dword] = bsd_mpc;
    cmd.words[c::kMprRowStoreScratchBufferAddress.dword] = mpr;
    cmd.words[c::kBitplaneReadBufferAddress.dword] = bitplane;
    return cmd.emit(w);
  }
  namespace c = m7::mfx_bsp_buf_base_addr_state;
  Command cmd(c::kHeader, mfx::kBspShortDwords);
  cmd.words[c::kBsdMpcRowStoreScratchBufferAddress.dword] = bsd_mpc;
  cmd.words[c::kMprRowStoreScratchBufferAddress.dword] = mpr;
  cmd.words[c::kBitplaneReadBufferAddress.dword] = bitplane;
  return cmd.emit(w);
}

MemStatus mfx_qm_state(IntelMemCommandWriter& w, uint32_t type, ArrayView<const uint8_t> entries) {
  namespace c = media::common::mfx_qm_state;
  if (type > 3 || entries.size() > c::kGroup0.count) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kQmStateDwords);
  cmd.put(c::kAvc, type);
  uint32_t i = 0;
  for (uint8_t e : entries) {
    cmd.words[c::kGroup0.first_dword + i / 4u] |= uint32_t(e) << (8u * (i % 4u));
    ++i;
  }
  return cmd.emit(w);
}

namespace {
// The zigzag scans, walked along the anti-diagonals: odd diagonals downwards, even ones upwards.
template <uint32_t N>
struct Zigzag {
  uint8_t order[N * N] = {};
  constexpr Zigzag() {
    uint32_t i = 0;
    for (uint32_t d = 0; d < 2 * N - 1; ++d) {
      const uint32_t lo = d < N ? 0 : d - (N - 1), hi = d < N ? d : N - 1;
      for (uint32_t k = lo; k <= hi; ++k) {
        const uint32_t row = (d & 1u) != 0 ? k : d - k;
        order[i++] = uint8_t(row * N + (d - row));
      }
    }
  }
};
constexpr Zigzag<8> kZigzag8{};
constexpr Zigzag<4> kZigzag4{};
static_assert(kZigzag8.order[0] == 0 && kZigzag8.order[1] == 1 && kZigzag8.order[2] == 8 && kZigzag8.order[3] == 16 &&
                  kZigzag8.order[63] == 63,
              "the 8x8 zigzag scan starts right, then down-left");
static_assert(kZigzag4.order[2] == 4 && kZigzag4.order[15] == 15, "the 4x4 zigzag scan");
}  // namespace

const uint8_t kZigzag8x8[64] = {
#define Z(i) kZigzag8.order[i]
    Z(0),  Z(1),  Z(2),  Z(3),  Z(4),  Z(5),  Z(6),  Z(7),  Z(8),  Z(9),  Z(10), Z(11), Z(12), Z(13), Z(14), Z(15),
    Z(16), Z(17), Z(18), Z(19), Z(20), Z(21), Z(22), Z(23), Z(24), Z(25), Z(26), Z(27), Z(28), Z(29), Z(30), Z(31),
    Z(32), Z(33), Z(34), Z(35), Z(36), Z(37), Z(38), Z(39), Z(40), Z(41), Z(42), Z(43), Z(44), Z(45), Z(46), Z(47),
    Z(48), Z(49), Z(50), Z(51), Z(52), Z(53), Z(54), Z(55), Z(56), Z(57), Z(58), Z(59), Z(60), Z(61), Z(62), Z(63),
#undef Z
};
const uint8_t kZigzag4x4[16] = {
#define Z(i) kZigzag4.order[i]
    Z(0), Z(1), Z(2), Z(3), Z(4), Z(5), Z(6), Z(7), Z(8), Z(9), Z(10), Z(11), Z(12), Z(13), Z(14), Z(15),
#undef Z
};

void zigzag_to_raster_8x8(const uint8_t in[64], uint8_t out[64]) {
  for (uint32_t i = 0; i < 64; ++i) out[kZigzag8x8[i]] = in[i];
}
void zigzag_to_raster_4x4(const uint8_t in[16], uint8_t out[16]) {
  for (uint32_t i = 0; i < 16; ++i) out[kZigzag4x4[i]] = in[i];
}

// ---------------------------------------------------------------------------------------------------------- AVC

MemStatus avc_img_state(IntelMemCommandWriter& w, MfxForm form, const AvcPicture& p) {
  namespace c = m7::mfx_avc_img_state;   // DW1 to DW15 are placed alike in both generations
  static_assert(c::kFrameWidth.dword == m75::mfx_avc_img_state::kFrameWidth.dword &&
                    c::kChromaFormatIdc.shift == m75::mfx_avc_img_state::kChromaFormatIdc.shift &&
                    c::kEntropyCodingSyncEnable.shift == m75::mfx_avc_img_state::kEntropyCodingSyncEnable.shift,
                "the Gen7 and Gen7.5 AVC_IMG_STATE share DW1 to DW4");
  if (!avc_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, img_dwords(form));
  cmd.put(c::kFrameSize, p.width_mbs * p.height_mbs - 1u);
  cmd.put(c::kFrameWidth, p.width_mbs - 1u);
  cmd.put(c::kFrameHeight, p.height_mbs - 1u);
  const uint32_t structure = p.structure == AvcStructure::Frame      ? c::kImageStructure_FramePicture
                             : p.structure == AvcStructure::TopField ? c::kImageStructure_TopFieldPicture
                                                                     : c::kImageStructure_BottomFieldPicture;
  cmd.put(c::kImageStructure, structure);
  cmd.put(c::kWeightedBipredictionIdc, p.weighted_bipred_idc);
  cmd.put(c::kWeightedPredictionEnable, p.weighted_pred ? 1u : 0u);
  cmd.put_signed(c::kFirstChromaQpOffset, p.chroma_qp_index_offset);
  cmd.put_signed(c::kSecondChromaQpOffset, p.second_chroma_qp_index_offset);
  cmd.put(c::kFieldPicture, avc_field(p) ? 1u : 0u);
  cmd.put(c::kMbaffMode, p.mbaff ? 1u : 0u);
  cmd.put(c::kFrameMbOnly, p.frame_mbs_only ? 1u : 0u);
  cmd.put(c::kF8x8IdctTransformMode, p.transform_8x8_mode ? 1u : 0u);
  cmd.put(c::kDirect8x8Inference, p.direct_8x8_inference ? 1u : 0u);
  cmd.put(c::kConstrainedIntraPrediction, p.constrained_intra_pred ? 1u : 0u);
  cmd.put(c::kNonReferencePicture, p.reference ? 0u : 1u);
  // The description file names bit 7 "Entropy Coding Sync Enable"; the engine reads it as the CABAC flag.
  cmd.put(c::kEntropyCodingSyncEnable, p.cabac ? 1u : 0u);
  cmd.put(c::kChromaFormatIdc, p.chroma_format_idc);
  return cmd.emit(w);
}

MemStatus avc_directmode_state(IntelMemCommandWriter& w, MfxForm form, const AvcDirectMode& d) {
  for (const AvcFrameStore& s : d.slots)
    if (!buffer_ok(s.direct_mv_top) || !buffer_ok(s.direct_mv_bottom) || (s.used && s.direct_mv_top == 0)) [[unlikely]]
      return MemStatus::BadArgument;
  if (!buffer_ok(d.current_top) || !buffer_ok(d.current_bottom)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t current_bottom = d.current_bottom != 0 ? d.current_bottom : d.current_top;
  if (mfx_long(form)) {
    namespace c = m75::mfx_avc_directmode_state;
    // One 64-bit buffer per slot (the Haswell buffer holds both fields), DW33 their attribute; the current picture's buffer in
    // DW34-35, DW36 its attribute; the order counts from DW37.
    Command cmd(c::kHeader, mfx::kAvcDirectModeLongDwords);
    for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) {
      const AvcFrameStore& s = d.slots[i];
      cmd.words[c::kGroup0.first_dword + 2u * i] = s.used ? s.direct_mv_top : 0u;
      cmd.words[c::kGroup1.first_dword + 2u * i] = s.used ? uint32_t(s.poc_top) : 0u;
      cmd.words[c::kGroup1.first_dword + 2u * i + 1u] = s.used ? uint32_t(s.poc_bottom) : 0u;
    }
    cmd.words[c::kDirectMvBufferWriteAddress.dword] = d.current_top;
    cmd.words[c::kGroup1.first_dword + 32u] = uint32_t(d.current_poc_top);
    cmd.words[c::kGroup1.first_dword + 33u] = uint32_t(d.current_poc_bottom);
    return cmd.emit(w);
  }
  namespace c = m7::mfx_avc_directmode_state;
  // DW1 to DW32 the top and bottom buffer of each slot (the top one twice when the surface has no separate bottom buffer),
  // DW33-34 the current picture's, DW35 to DW66 the slots' order counts, DW67-68 the current ones.
  Command cmd(c::kHeader, mfx::kAvcDirectModeShortDwords);
  for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) {
    const AvcFrameStore& s = d.slots[i];
    if (!s.used) continue;
    cmd.words[1u + 2u * i] = s.direct_mv_top;
    cmd.words[2u + 2u * i] = s.direct_mv_bottom != 0 ? s.direct_mv_bottom : s.direct_mv_top;
    cmd.words[c::kGroup2.first_dword + 2u * i] = uint32_t(s.poc_top);
    cmd.words[c::kGroup2.first_dword + 2u * i + 1u] = uint32_t(s.poc_bottom);
  }
  cmd.words[c::kGroup1.first_dword] = d.current_top;
  cmd.words[c::kGroup1.first_dword + 1u] = d.current_top != 0 ? current_bottom : 0u;
  cmd.words[c::kGroup2.first_dword + 32u] = uint32_t(d.current_poc_top);
  cmd.words[c::kGroup2.first_dword + 33u] = uint32_t(d.current_poc_bottom);
  return cmd.emit(w);
}

bool avc_ref_idx_entry(const AvcRefPicture& p, uint8_t* out) {
  if (p.slot >= mfx::kReferenceSlots || (p.frame && p.bottom_field)) [[unlikely]] return false;
  *out = uint8_t((p.long_term ? 1u << 6 : 0u) | (p.frame ? 1u << 5 : 0u) | (uint32_t(p.slot) << 1) | (p.bottom_field ? 1u : 0u));
  return true;
}

MemStatus avc_ref_idx_state(IntelMemCommandWriter& w, uint32_t list, const uint8_t entries[mfx::kRefIdxEntries]) {
  namespace c = media::common::mfx_avc_ref_idx_state;
  if (list > 1) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kAvcRefIdxDwords);
  cmd.put(c::kReferencePictureListSelect, list);
  for (uint32_t i = 0; i < mfx::kRefIdxEntries; ++i) cmd.words[c::kGroup0.first_dword + i / 4u] |= uint32_t(entries[i]) << (8u * (i % 4u));
  return cmd.emit(w);
}

MemStatus avc_weightoffset_state(IntelMemCommandWriter& w, uint32_t list, const AvcWeightTable& t) {
  namespace c = media::common::mfx_avc_weightoffset_state;
  if (list > 1) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kAvcWeightOffsetDwords);
  cmd.put(c::kWeightAndOffsetSelect, list);
  for (uint32_t i = 0; i < mfx::kRefIdxEntries; ++i)
    for (uint32_t k = 0; k < 3; ++k)
      cmd.words[c::kGroup0.first_dword + 3u * i + k] =
          uint32_t(uint16_t(t.entry[i][2u * k])) | (uint32_t(uint16_t(t.entry[i][2u * k + 1u])) << 16);
  return cmd.emit(w);
}

uint32_t avc_engine_slice_type(uint32_t slice_type) {
  constexpr uint32_t kEngine[5] = {0, 1, 2, 0, 2};   // P, B, I, SP as P, SI as I
  return kEngine[slice_type % 5u];
}

int32_t avc_slice_qp(const AvcSlice& s) {
  const int32_t qp = s.pic_init_qp + s.slice_qp_delta;
  return qp >= 0 && qp <= 51 ? qp : -1;
}

MemStatus avc_slice_state(IntelMemCommandWriter& w, const AvcPicture& p, const AvcSlice& s, const AvcSlice* next, bool references_bound) {
  namespace c = media::common::mfx_avc_slice_state;
  if (!avc_picture_ok(p) || !avc_slice_ok(p, s) || (next != nullptr && (!avc_slice_ok(p, *next) || next->first_mb <= s.first_mb)))
      [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t type = avc_engine_slice_type(s.slice_type);
  uint32_t l0 = type == 2 ? 0u : s.num_ref_idx_l0, l1 = type == 1 ? s.num_ref_idx_l1 : 0u;
  if (!references_bound) l0 = l1 = 0;   // rule 8: named references with no surface bound hang the engine
  Command cmd(c::kHeader, mfx::kAvcSliceStateDwords);
  cmd.put(c::kSliceType, type);
  cmd.put(c::kNumberOfReferencePicturesInInterPredictionList1, l1);
  cmd.put(c::kNumberOfReferencePicturesInInterPredictionList0, l0);
  cmd.put(c::kLog2WeightDenominatorChroma, s.chroma_log2_weight_denom);
  cmd.put(c::kLog2WeightDenominatorLuma, s.luma_log2_weight_denom);
  cmd.put(c::kDirectPredictionType, s.direct_spatial_mv_pred ? 1u : 0u);
  cmd.put(c::kDisableDeblockingFilterIndicator, s.disable_deblocking_filter_idc);
  cmd.put(c::kCabacInitIdc, s.cabac_init_idc);
  cmd.put(c::kSliceQuantizationParameter, uint32_t(avc_slice_qp(s)));
  cmd.put_signed(c::kSliceBetaOffsetDiv2, s.slice_beta_offset_div2);
  cmd.put_signed(c::kSliceAlphaC0OffsetDiv2, s.slice_alpha_c0_offset_div2);
  const MbPosition pos = avc_position(p, s.first_mb);
  cmd.put(c::kSliceVerticalPosition, pos.vertical);
  cmd.put(c::kSliceHorizontalPosition, pos.horizontal);
  cmd.put(c::kSliceStartMbNumber, s.first_mb);
  const MbPosition after = next != nullptr ? avc_position(p, next->first_mb) : MbPosition{0, avc_rows(p)};
  cmd.put(c::kNextSliceVerticalPosition, after.vertical);
  cmd.put(c::kNextSliceHorizontalPosition, after.horizontal);
  cmd.put(c::kLastSliceGroup, next == nullptr ? 1u : 0u);
  return cmd.emit(w);
}

MemStatus avc_bsd_object(IntelMemCommandWriter& w, const AvcPicture& p, const AvcSlice& s, bool last_slice) {
  namespace c = media::common::mfd_avc_bsd_object;
  namespace in = m7::inline_data_description_for_mfd_avc_bsd_object;   // DW3 and DW4 alike in both generations
  static_assert(in::kFirstMbByteOffsetOfSliceDataOrSliceHeader.shift ==
                        m75::inline_data_description_for_mfd_avc_bsd_object::kFirstMbByteOffsetOfSliceDataOrSliceHeader.shift &&
                    in::kFixPrevMbSkipped.shift == m75::inline_data_description_for_mfd_avc_bsd_object::kFixPrevMbSkipped.shift,
                "the inline data's second dword is placed alike");
  if (!avc_picture_ok(p) || !avc_slice_ok(p, s)) [[unlikely]] return MemStatus::BadArgument;
  // CABAC: the macroblock data starts after the cabac_alignment_one_bit padding, on a byte.
  const uint32_t bits = p.cabac ? (s.header_bit_offset + 7u) & ~7u : s.header_bit_offset;
  Command cmd(c::kHeader, mfx::kAvcBsdObjectDwords);
  cmd.put(c::kIndirectBsdDataLength, s.data_size);
  cmd.put(c::kIndirectBsdDataStartAddress, s.data_offset);
  constexpr uint32_t kInline = c::kInlineData.dword;   // DW3: no concealment options
  Field byte_offset = in::kFirstMbByteOffsetOfSliceDataOrSliceHeader;
  Field fix = in::kFixPrevMbSkipped, last = in::kLastSlice, bit = in::kFirstMbBitOffset;
  byte_offset.dword = fix.dword = last.dword = bit.dword = uint16_t(kInline + 1u);
  cmd.put(byte_offset, bits >> 3);
  cmd.put(fix, 1);
  cmd.put(last, last_slice ? 1u : 0u);
  cmd.put(bit, bits & 7u);
  return cmd.emit(w);
}

MemStatus avc_phantom_head(IntelMemCommandWriter& w, const AvcPicture& p, uint32_t first_real_mb) {
  namespace s = media::common::mfx_avc_slice_state;
  namespace b = media::common::mfd_avc_bsd_object;
  if (!avc_picture_ok(p) || first_real_mb == 0 || first_real_mb >= avc_slice_units(p)) [[unlikely]] return MemStatus::BadArgument;
  Command slice(s::kHeader, mfx::kAvcSliceStateDwords);
  const MbPosition next = avc_position(p, first_real_mb);
  slice.put(s::kNextSliceVerticalPosition, next.vertical);
  slice.put(s::kNextSliceHorizontalPosition, next.horizontal);
  const Command bsd(b::kHeader, mfx::kAvcBsdObjectDwords);
  if (!slice.fits) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(uint64_t(slice.dwords) + bsd.dwords)) [[unlikely]] return MemStatus::NoSpace;
  if (const MemStatus st = slice.emit(w); st != MemStatus::Ok) [[unlikely]] return st;
  return bsd.emit(w);
}

MemStatus avc_phantom_tail(IntelMemCommandWriter& w, const AvcPicture& p) {
  namespace s = media::common::mfx_avc_slice_state;
  namespace b = media::common::mfd_avc_bsd_object;
  if (!avc_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  Command slice(s::kHeader, mfx::kAvcSliceStateDwords);
  slice.put(s::kSliceVerticalPosition, avc_rows(p));
  slice.put(s::kSliceStartMbNumber, p.width_mbs * avc_rows(p));
  const Command bsd(b::kHeader, mfx::kAvcBsdObjectDwords);
  if (!slice.fits) [[unlikely]] return MemStatus::BadArgument;   // a picture whose end does not fit the position fields
  if (!w.room(uint64_t(slice.dwords) + bsd.dwords)) [[unlikely]] return MemStatus::NoSpace;
  if (const MemStatus st = slice.emit(w); st != MemStatus::Ok) [[unlikely]] return st;
  return bsd.emit(w);
}

void avc_flat_matrices(AvcMatrices* out) {
  for (auto& list : out->list4x4)
    for (uint8_t& e : list) e = 16;
  for (auto& list : out->list8x8)
    for (uint8_t& e : list) e = 16;
}

namespace {

bool avc_references_bound(const AvcDecodeJob& job) {
  for (uint32_t r : job.reference)
    if (r != 0) return true;
  return false;
}

bool avc_job_ok(const AvcDecodeJob& job) {
  const AvcPicture& p = job.picture;
  if (!avc_picture_ok(p) || job.slices.size() == 0) [[unlikely]] return false;
  const MfxSurface& o = job.output;
  if (check_mfx_surface(o) != MemStatus::Ok || o.format != mfx::kFormatPlanar420 || !o.interleave_chroma) [[unlikely]] return false;
  // The surface holds the decoded frame: at most its macroblocks, more than all but the last row and column of them.
  if (o.width > p.width_mbs * 16u || o.width <= (p.width_mbs - 1u) * 16u || o.height > p.height_mbs * 16u ||
      o.height <= (p.height_mbs - 1u) * 16u) [[unlikely]]
    return false;
  if (job.bitstream == 0 || !aligned(job.bitstream, mfx::kTileBytes)) [[unlikely]] return false;
  const uint32_t scratch[4] = {job.intra_row, job.deblocking_row, job.bsd_mpc_row, job.mpr_row};
  for (uint32_t a : scratch)
    if (a == 0 || !buffer_ok(a)) [[unlikely]] return false;
  for (uint32_t r : job.reference)
    if (!buffer_ok(r)) [[unlikely]] return false;
  if (job.direct.current_top == 0) [[unlikely]] return false;
  for (const AvcFrameStore& s : job.direct.slots)
    if (s.used && s.direct_mv_top == 0) [[unlikely]] return false;
  uint32_t previous = 0;
  bool first = true;
  for (const AvcSlice& s : job.slices) {
    if (!avc_slice_ok(p, s) || (!first && s.first_mb <= previous)) [[unlikely]] return false;
    previous = s.first_mb;
    first = false;
  }
  return true;
}

}  // namespace

uint64_t avc_decode_dwords(const AvcDecodeJob& job) {
  if (!avc_job_ok(job)) [[unlikely]] return 0;
  const MfxForm f = job.form;
  uint64_t n = mfx::kFlushDwords + mfx::kPipeModeSelectDwords + mfx::kSurfaceStateDwords + pipe_buf_dwords(f) + bsp_dwords(f) +
               2u * mfx::kQmStateDwords + (job.picture.transform_8x8_mode ? 2u * mfx::kQmStateDwords : 0u) + img_dwords(f) +
               ind_obj_dwords(f);
  if (job.slices[0].first_mb != 0) n += mfx::kAvcSliceStateDwords + mfx::kAvcBsdObjectDwords;
  for (const AvcSlice& s : job.slices) {
    const uint32_t type = avc_engine_slice_type(s.slice_type);
    n += direct_dwords(f) + uint64_t(avc_ref_lists(type)) * mfx::kAvcRefIdxDwords + mfx::kAvcSliceStateDwords + mfx::kAvcBsdObjectDwords;
    for (uint32_t list = 0; list < 2; ++list)
      if (avc_weighted_list(job.picture, type, list)) n += mfx::kAvcWeightOffsetDwords;
  }
  if (job.tail_missing) n += mfx::kAvcSliceStateDwords + mfx::kAvcBsdObjectDwords;
  return n;
}

MemStatus build_avc_decode(IntelMemCommandWriter& w, const AvcDecodeJob& job) {
  const uint64_t body = avc_decode_dwords(job);
  if (body == 0) [[unlikely]] return MemStatus::BadArgument;
  // The position fields a large picture can overflow (the next-slice row of the last slice is the picture's row count, and the
  // tail phantom's macroblock number its size), checked before anything is written.
  const AvcPicture& p = job.picture;
  if (avc_rows(p) > 0xFFu || (job.tail_missing && p.width_mbs * avc_rows(p) > 0x7FFFu)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(body + end_dwords(w.count() + body))) [[unlikely]] return MemStatus::NoSpace;

  // Step 1: the in-loop filter runs when any slice has it on; the picture then goes to the post-deblocking output.
  bool deblock = false;
  for (const AvcSlice& s : job.slices) deblock |= s.disable_deblocking_filter_idc != 1;
  const bool bound = avc_references_bound(job);

  MemStatus st = mfx_flush(w);
  const auto step = [&](MemStatus next) {
    if (st == MemStatus::Ok) st = next;
  };
  step(mfx_pipe_mode_select(w, mfx::kStandardAvc, deblock, !deblock));
  step(mfx_surface_state(w, job.output));
  MfxPipeBuffers buffers;
  buffers.pre_deblocking = buffers.post_deblocking = job.output.address;   // both name the surface; one is enabled
  buffers.intra_row = job.intra_row;
  buffers.deblocking_row = job.deblocking_row;
  for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) buffers.reference[i] = job.reference[i];
  step(mfx_pipe_buf_addr_state(w, job.form, buffers));
  step(mfx_bsp_buf_base_addr_state(w, job.form, job.bsd_mpc_row, job.mpr_row, 0));
  AvcMatrices flat;
  avc_flat_matrices(&flat);
  const AvcMatrices& m = job.matrices != nullptr ? *job.matrices : flat;
  uint8_t packed[48];
  for (uint32_t i = 0; i < 48; ++i) packed[i] = m.list4x4[i / 16u][i % 16u];
  step(mfx_qm_state(w, mfx::kQmAvc4x4Intra, ArrayView<const uint8_t>(packed, 48)));
  for (uint32_t i = 0; i < 48; ++i) packed[i] = m.list4x4[3u + i / 16u][i % 16u];
  step(mfx_qm_state(w, mfx::kQmAvc4x4Inter, ArrayView<const uint8_t>(packed, 48)));
  if (p.transform_8x8_mode) {
    step(mfx_qm_state(w, mfx::kQmAvc8x8Intra, ArrayView<const uint8_t>(m.list8x8[0], 64)));
    step(mfx_qm_state(w, mfx::kQmAvc8x8Inter, ArrayView<const uint8_t>(m.list8x8[1], 64)));
  }
  step(avc_img_state(w, job.form, p));
  step(mfx_ind_obj_base_addr_state(w, job.form, job.bitstream));
  if (job.slices[0].first_mb != 0) step(avc_phantom_head(w, p, job.slices[0].first_mb));
  for (uint64_t i = 0; i < job.slices.size(); ++i) {
    const AvcSlice& s = job.slices[i];
    const AvcSlice* next = i + 1 < job.slices.size() ? &job.slices[i + 1] : nullptr;
    const uint32_t type = avc_engine_slice_type(s.slice_type);
    step(avc_directmode_state(w, job.form, job.direct));
    for (uint32_t list = 0; list < avc_ref_lists(type); ++list) step(avc_ref_idx_state(w, list, s.ref_list[list]));
    for (uint32_t list = 0; list < 2; ++list)
      if (avc_weighted_list(p, type, list)) step(avc_weightoffset_state(w, list, s.weights[list]));
    step(avc_slice_state(w, p, s, next, bound));
    step(avc_bsd_object(w, p, s, next == nullptr));
  }
  if (job.tail_missing) step(avc_phantom_tail(w, p));
  step(mfx_batch_end(w));
  return st;
}

// ---------------------------------------------------------------------------------------------------------- MPEG-2

MemStatus mpeg2_pic_state(IntelMemCommandWriter& w, const Gen7Variant& v, const Mpeg2Picture& p) {
  namespace c = m7::mfx_mpeg2_pic_state;
  if (!mpeg2_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kMpeg2PicStateDwords);
  cmd.put(c::kFCode11, p.f_code[1][1]);
  cmd.put(c::kFCode10, p.f_code[1][0]);
  cmd.put(c::kFCode01, p.f_code[0][1]);
  cmd.put(c::kFCode00, p.f_code[0][0]);
  cmd.put(c::kIntraDcPrecision, p.intra_dc_precision);
  cmd.put(c::kPictureStructure, p.picture_structure);
  cmd.put(c::kTopFieldFirst, p.top_field_first ? 1u : 0u);
  cmd.put(c::kFramePredictionFrameDct, p.frame_pred_frame_dct ? 1u : 0u);
  cmd.put(c::kConcealmentMv, p.concealment_motion_vectors ? 1u : 0u);
  cmd.put(c::kQuantizerScaleType, p.q_scale_type ? 1u : 0u);
  cmd.put(c::kIntraVlcFormat, p.intra_vlc_format ? 1u : 0u);
  cmd.put(c::kScanOrder, p.alternate_scan ? 1u : 0u);
  cmd.put(c::kPictureCodingType, p.picture_coding_type);
  cmd.put(c::kFrameHeightInMbs, p.height_mbs - 1u);
  cmd.put(c::kFrameWidthInMbs, p.width_mbs - 1u);
  if (v.hsw()) cmd.put(m75::mfx_mpeg2_pic_state::kSliceConcealmentDisable, 1);
  return cmd.emit(w);
}

bool mpeg2_reference_slots(const Mpeg2Picture& p, uint32_t forward, uint32_t backward, uint32_t current,
                           uint32_t out[mfx::kReferenceSlots]) {
  if (!mpeg2_picture_ok(p) || !buffer_ok(forward) || !buffer_ok(backward) || !buffer_ok(current)) [[unlikely]] return false;
  uint32_t slots[mfx::kReferenceSlots] = {};
  if (p.picture_coding_type != 1) {
    if (forward == 0 || (p.picture_coding_type == 3 && backward == 0)) [[unlikely]] return false;
    // P: the forward reference twice; B: forward, then backward.
    const uint32_t second = p.picture_coding_type == 3 ? backward : forward;
    slots[0] = forward;
    slots[1] = second;
    if (!p.frame_pred_frame_dct) {
      slots[2] = forward;
      slots[3] = second;
    }
    // The second field of a P field pair predicts from its first field: the current picture comes first in the pair of the
    // opposite parity (slot 0 when this is the bottom field, slot 2 when it is the top field).
    if (p.picture_coding_type == 2 && p.second_field) {
      if (current == 0) [[unlikely]] return false;
      const uint32_t pair = p.picture_structure == 2 ? 0u : 2u;
      slots[pair] = current;
      slots[pair + 1u] = forward;
    }
  }
  for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) out[i] = slots[i];
  return true;
}

bool mpeg2_rows_in_frame_units(const Mpeg2Picture& p, ArrayView<const Mpeg2Slice> slices) {
  if (!p.field()) return false;
  const uint32_t field_rows = p.height_mbs / 2u;
  bool frame_units = false;
  for (uint64_t i = 0; i < slices.size(); ++i) {
    frame_units |= slices[i].vertical_position >= field_rows;
    if (i > 0) frame_units |= slices[i].vertical_position == slices[i - 1].vertical_position + 2u;
  }
  return frame_units;
}

bool mpeg2_slice_length(const Gen7Variant& v, ConstByteView buffer, const Mpeg2Slice& s, uint32_t* out) {
  const uint32_t skip = s.mb_bit_offset >> 3;
  if (s.data_size == 0 || skip >= s.data_size || s.data_offset > buffer.size() || s.data_size > buffer.size() - s.data_offset) [[unlikely]]
    return false;
  uint32_t length = s.data_size - skip;
  if (!v.hsw()) {
    // Ivy Bridge and Bay Trail: stop at the next start code inside the slice's bytes.
    const ConstByteView bytes = buffer.subview(uint64_t(s.data_offset) + skip, length);
    for (uint64_t i = 0; i + 2 < bytes.size(); ++i) {
      if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) {
        length = uint32_t(i);
        break;
      }
    }
    if (length == 0) [[unlikely]] return false;
  }
  *out = length;
  return true;
}

namespace {

bool mpeg2_job_ok(const Mpeg2DecodeJob& job, bool* halve) {
  if (job.variant == nullptr || !mpeg2_picture_ok(job.picture) || job.slices.size() == 0) [[unlikely]] return false;
  const Mpeg2Picture& p = job.picture;
  const MfxSurface& o = job.output;
  if (check_mfx_surface(o) != MemStatus::Ok || o.format != mfx::kFormatPlanar420 || !o.interleave_chroma) [[unlikely]] return false;
  if (o.width > p.width_mbs * 16u || o.width <= (p.width_mbs - 1u) * 16u || o.height > p.height_mbs * 16u ||
      o.height <= (p.height_mbs - 1u) * 16u) [[unlikely]]
    return false;
  if (job.bitstream == 0 || !aligned(job.bitstream, mfx::kTileBytes) || job.bsd_mpc_row == 0 || !buffer_ok(job.bsd_mpc_row)) [[unlikely]]
    return false;
  uint32_t slots[mfx::kReferenceSlots];
  if (!mpeg2_reference_slots(p, job.forward, job.backward, o.address, slots)) [[unlikely]] return false;
  *halve = mpeg2_rows_in_frame_units(p, job.slices);
  const uint32_t rows = mpeg2_rows(p);
  uint64_t previous = 0;
  bool first = true;
  for (const Mpeg2Slice& s : job.slices) {
    const uint32_t row = *halve ? s.vertical_position / 2u : s.vertical_position;
    if (row >= rows || s.horizontal_position >= p.width_mbs || s.quantiser_scale_code == 0 || s.quantiser_scale_code > 31) [[unlikely]]
      return false;
    const uint64_t at = uint64_t(row) * p.width_mbs + s.horizontal_position;
    if (!first && at <= previous) [[unlikely]] return false;
    previous = at;
    first = false;
    uint32_t length = 0;
    if (!mpeg2_slice_length(*job.variant, job.bitstream_bytes, s, &length)) [[unlikely]] return false;
    if (uint64_t(s.data_offset) + (s.mb_bit_offset >> 3) >= (1u << 29)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

uint64_t mpeg2_decode_dwords(const Mpeg2DecodeJob& job) {
  bool halve = false;
  if (!mpeg2_job_ok(job, &halve)) [[unlikely]] return 0;
  const MfxForm f = mfx_form(*job.variant);
  return mfx::kFlushDwords + mfx::kPipeModeSelectDwords + mfx::kSurfaceStateDwords + pipe_buf_dwords(f) + bsp_dwords(f) +
         mfx::kMpeg2PicStateDwords + (job.intra_matrix != nullptr ? mfx::kQmStateDwords : 0u) +
         (job.non_intra_matrix != nullptr ? mfx::kQmStateDwords : 0u) + ind_obj_dwords(f) +
         uint64_t(job.slices.size()) * mfx::kMpeg2BsdObjectDwords;
}

MemStatus build_mpeg2_decode(IntelMemCommandWriter& w, const Mpeg2DecodeJob& job) {
  const uint64_t body = mpeg2_decode_dwords(job);
  if (body == 0) [[unlikely]] return MemStatus::BadArgument;
  const Gen7Variant& v = *job.variant;
  const MfxForm f = mfx_form(v);
  const Mpeg2Picture& p = job.picture;
  const bool halve = mpeg2_rows_in_frame_units(p, job.slices);
  const uint32_t rows = mpeg2_rows(p);

  // Encode the slice objects first (all of their fields are checked before anything is written).
  namespace c = media::common::mfd_mpeg2_bsd_object;
  constexpr uint32_t kInline = c::kInlineData.dword;
  const auto inline_field = [](Field field, uint32_t dword) {
    field.dword = uint16_t(field.dword + dword);
    return field;
  };
  for (uint64_t i = 0; i < job.slices.size(); ++i) {
    const Mpeg2Slice& s = job.slices[i];
    const uint32_t row = halve ? s.vertical_position / 2u : s.vertical_position;
    const bool last = i + 1 == job.slices.size();
    const uint32_t next_row = last ? rows : (halve ? job.slices[i + 1].vertical_position / 2u : job.slices[i + 1].vertical_position);
    const uint32_t next_col = last ? 0u : job.slices[i + 1].horizontal_position;
    const uint64_t count = (uint64_t(next_row) * p.width_mbs + next_col) - (uint64_t(row) * p.width_mbs + s.horizontal_position);
    Command probe(c::kHeader, mfx::kMpeg2BsdObjectDwords);
    if (v.hsw()) {
      namespace in = m75::mfd_mpeg2_bsd_object_inline_data_description;
      probe.put(inline_field(in::kMbCount, kInline), uint32_t(count));
      probe.put(inline_field(in::kSliceVerticalPosition, kInline), row);
      probe.put(inline_field(in::kSliceHorizontalPosition, kInline), s.horizontal_position);
      probe.put(inline_field(in::kNextSliceVerticalPosition, kInline), next_row);
      probe.put(inline_field(in::kNextSliceHorizontalPosition, kInline), next_col);
    } else {
      namespace in = m7::mfd_mpeg2_bsd_object_inline_data_description;
      probe.put(inline_field(in::kMbCount, kInline), uint32_t(count));
      probe.put(inline_field(in::kSliceVerticalPosition, kInline), row);
      probe.put(inline_field(in::kSliceHorizontalPosition, kInline), s.horizontal_position);
    }
    if (!probe.fits) [[unlikely]] return MemStatus::BadArgument;   // the 7-bit (Ivy Bridge) or 8-bit (Haswell) fields
  }
  if (!w.room(body + end_dwords(w.count() + body))) [[unlikely]] return MemStatus::NoSpace;

  MemStatus st = mfx_flush(w);
  const auto step = [&](MemStatus next) {
    if (st == MemStatus::Ok) st = next;
  };
  step(mfx_pipe_mode_select(w, mfx::kStandardMpeg2, false, true));
  step(mfx_surface_state(w, job.output));
  MfxPipeBuffers buffers;
  buffers.pre_deblocking = job.output.address;
  if (!mpeg2_reference_slots(p, job.forward, job.backward, job.output.address, buffers.reference)) [[unlikely]] return MemStatus::BadArgument;
  step(mfx_pipe_buf_addr_state(w, f, buffers));
  step(mfx_bsp_buf_base_addr_state(w, f, job.bsd_mpc_row, 0, 0));
  step(mpeg2_pic_state(w, v, p));
  uint8_t raster[64];
  if (job.intra_matrix != nullptr) {
    zigzag_to_raster_8x8(job.intra_matrix, raster);
    step(mfx_qm_state(w, mfx::kQmMpeg2Intra, ArrayView<const uint8_t>(raster, 64)));
  }
  if (job.non_intra_matrix != nullptr) {
    zigzag_to_raster_8x8(job.non_intra_matrix, raster);
    step(mfx_qm_state(w, mfx::kQmMpeg2NonIntra, ArrayView<const uint8_t>(raster, 64)));
  }
  step(mfx_ind_obj_base_addr_state(w, f, job.bitstream));
  for (uint64_t i = 0; i < job.slices.size(); ++i) {
    const Mpeg2Slice& s = job.slices[i];
    const uint32_t row = halve ? s.vertical_position / 2u : s.vertical_position;
    const bool last = i + 1 == job.slices.size();
    const uint32_t next_row = last ? rows : (halve ? job.slices[i + 1].vertical_position / 2u : job.slices[i + 1].vertical_position);
    const uint32_t next_col = last ? 0u : job.slices[i + 1].horizontal_position;
    const uint64_t count = (uint64_t(next_row) * p.width_mbs + next_col) - (uint64_t(row) * p.width_mbs + s.horizontal_position);
    uint32_t length = 0;
    if (!mpeg2_slice_length(v, job.bitstream_bytes, s, &length)) [[unlikely]] return MemStatus::BadArgument;
    Command cmd(c::kHeader, mfx::kMpeg2BsdObjectDwords);
    cmd.put(c::kIndirectBsdDataLength, length);
    cmd.put(c::kIndirectBsdDataStartAddress, s.data_offset + (s.mb_bit_offset >> 3));
    if (v.hsw()) {
      namespace in = m75::mfd_mpeg2_bsd_object_inline_data_description;
      cmd.put(inline_field(in::kSliceHorizontalPosition, kInline), s.horizontal_position);
      cmd.put(inline_field(in::kSliceVerticalPosition, kInline), row);
      cmd.put(inline_field(in::kMbCount, kInline), uint32_t(count));
      cmd.put(inline_field(in::kLastPicSlice, kInline), last ? 1u : 0u);
      cmd.put(inline_field(in::kLastMb, kInline), last ? 1u : 0u);
      cmd.put(inline_field(in::kFirstMbBitOffset, kInline), s.mb_bit_offset & 7u);
      cmd.put(inline_field(in::kQuantizerScaleCode, kInline), s.quantiser_scale_code);
      cmd.put(inline_field(in::kNextSliceVerticalPosition, kInline), next_row);
      cmd.put(inline_field(in::kNextSliceHorizontalPosition, kInline), next_col);
    } else {
      namespace in = m7::mfd_mpeg2_bsd_object_inline_data_description;
      cmd.put(inline_field(in::kSliceHorizontalPosition, kInline), s.horizontal_position);
      cmd.put(inline_field(in::kSliceVerticalPosition, kInline), row);
      cmd.put(inline_field(in::kMbCount, kInline), uint32_t(count));
      cmd.put(inline_field(in::kLastPicSlice, kInline), last ? 1u : 0u);
      cmd.put(inline_field(in::kLastMb, kInline), last ? 1u : 0u);
      cmd.put(inline_field(in::kFirstMbBitOffset, kInline), s.mb_bit_offset & 7u);
      cmd.put(inline_field(in::kQuantizerScaleCode, kInline), s.quantiser_scale_code);
    }
    step(cmd.emit(w));
  }
  step(mfx_batch_end(w));
  return st;
}

// ---------------------------------------------------------------------------------------------------------- JPEG

bool jpeg_blocks(JpegSampling sampling, uint32_t width, uint32_t height, uint32_t* wb, uint32_t* hb) {
  if (width == 0 || height == 0 || width > mfx::kMaxDimension || height > mfx::kMaxDimension || uint32_t(sampling) > 7) [[unlikely]]
    return false;
  uint32_t unit = 16, blocks = 2;   // 2 x ceil(size / 16)
  if (sampling == JpegSampling::Yuv400 || sampling == JpegSampling::Yuv444 || sampling == JpegSampling::Yuv422V2Y) {
    unit = 8;
    blocks = 1;
  } else if (sampling == JpegSampling::Yuv411) {
    unit = 32;
    blocks = 4;
  }
  *wb = (width + unit - 1u) / unit * blocks;
  *hb = (height + unit - 1u) / unit * blocks;
  return true;
}

MemStatus jpeg_pic_state(IntelMemCommandWriter& w, JpegSampling sampling, JpegRotation rotation, uint32_t width, uint32_t height) {
  namespace c = m7::mfx_jpeg_pic_state;
  uint32_t wb = 0, hb = 0;
  if (!jpeg_blocks(sampling, width, height, &wb, &hb) || uint32_t(rotation) > 3) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kJpegPicStateDwords);
  cmd.put(c::kInputFormatYuv, uint32_t(sampling));
  cmd.put(c::kRotation, uint32_t(rotation));
  cmd.put(c::kFrameHeightInBlocks, hb - 1u);
  cmd.put(c::kFrameWidthInBlocks, wb - 1u);
  return cmd.emit(w);
}

MemStatus jpeg_huff_table_state(IntelMemCommandWriter& w, uint32_t id, const JpegHuffmanTable& t) {
  namespace c = media::common::mfx_jpeg_huff_table_state;
  if (id > 1) [[unlikely]] return MemStatus::BadArgument;
  // The codes a table describes must fit its values: at most 12 DC and 162 AC values.
  uint32_t dc = 0, ac = 0;
  for (uint8_t n : t.dc_bits) dc += n;
  for (uint8_t n : t.ac_bits) ac += n;
  if (dc > 12 || ac > 162) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kJpegHuffTableDwords);
  cmd.put(c::kHuffmanTableId, id);
  const auto bytes = [&cmd](uint32_t first_dword, const uint8_t* values, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) cmd.words[first_dword + i / 4u] |= uint32_t(values[i]) << (8u * (i % 4u));
  };
  bytes(c::kGroup0.first_dword, t.dc_bits, 12);
  bytes(c::kGroup1.first_dword, t.dc_values, 12);
  bytes(c::kGroup2.first_dword, t.ac_bits, 16);
  bytes(c::kGroup3.first_dword, t.ac_values, 162);   // 160 in the group, the last two in DW52; DW52's top half stays 0
  return cmd.emit(w);
}

namespace {
bool jpeg_scan_ok(const JpegScan& s) {
  if (s.data_size == 0 || s.data_offset >= (1u << 29) || s.component_mask == 0 || s.component_mask > 7 || s.mcu_count == 0) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < 3; ++i)
    if (s.dc_table[i] > 1 || s.ac_table[i] > 1) [[unlikely]] return false;
  return true;
}
}  // namespace

MemStatus jpeg_bsd_object(IntelMemCommandWriter& w, const JpegScan& s) {
  namespace c = media::common::mfd_jpeg_bsd_object;
  if (!jpeg_scan_ok(s)) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kJpegBsdObjectDwords);
  cmd.put(c::kIndirectDataLength, s.data_size);
  cmd.put(c::kIndirectDataStartAddress, s.data_offset);
  cmd.put(c::kScanHorizontalPosition, s.mcu_x);
  cmd.put(c::kScanVerticalPosition, s.mcu_y);
  cmd.put(c::kInterleaved, __builtin_popcount(s.component_mask) > 1 ? 1u : 0u);
  cmd.put(c::kScanComponents, s.component_mask);
  cmd.put(c::kMcuCount, s.mcu_count);
  cmd.put(c::kRestartInterval, s.restart_interval);
  return cmd.emit(w);
}

// The workaround's slice: a fixed 14-byte intra slice of one 16x16 macroblock (the source's clip; no source gives its meaning).
const uint8_t kJpegWorkaroundSlice[kJpegWorkaroundSliceBytes] = {0x65, 0xb8, 0x40, 0x32, 0x13, 0xfd, 0x06,
                                                                  0x6c, 0xfc, 0x0a, 0x50, 0x71, 0x5c, 0x00};

namespace {

AvcPicture workaround_picture() {
  AvcPicture p;
  p.width_mbs = p.height_mbs = 1;
  p.cabac = true;
  p.frame_mbs_only = true;
  p.chroma_format_idc = 1;
  return p;
}

AvcSlice workaround_slice() {
  AvcSlice s;
  s.slice_type = 2;
  s.pic_init_qp = int32_t(kJpegWorkaroundQp);
  s.disable_deblocking_filter_idc = 1;
  s.data_offset = 0;
  s.data_size = kJpegWorkaroundSliceBytes;
  s.header_bit_offset = kJpegWorkaroundSliceBitOffset;
  return s;
}

bool workaround_ok(const JpegWorkaround& wa) {
  const MfxSurface& s = wa.surface;
  if (check_mfx_surface(s) != MemStatus::Ok || s.width != 16 || s.height != 16 || s.format != mfx::kFormatPlanar420 ||
      !s.interleave_chroma) [[unlikely]]
    return false;
  if (wa.slice == 0 || !aligned(wa.slice, mfx::kTileBytes)) [[unlikely]] return false;
  const uint32_t scratch[3] = {wa.intra_row, wa.bsd_mpc_row, wa.mpr_row};
  for (uint32_t a : scratch)
    if (a == 0 || !buffer_ok(a)) [[unlikely]] return false;
  return true;
}

}  // namespace

uint64_t jpeg_workaround_dwords(MfxForm f) {
  return mfx::kFlushDwords + mfx::kPipeModeSelectDwords + mfx::kSurfaceStateDwords + pipe_buf_dwords(f) + bsp_dwords(f) +
         2u * mfx::kQmStateDwords + img_dwords(f) + ind_obj_dwords(f) + direct_dwords(f) + mfx::kAvcSliceStateDwords +
         mfx::kAvcBsdObjectDwords;
}

MemStatus jpeg_workaround(IntelMemCommandWriter& w, MfxForm form, const JpegWorkaround& wa) {
  if (!workaround_ok(wa)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(jpeg_workaround_dwords(form))) [[unlikely]] return MemStatus::NoSpace;
  const AvcPicture p = workaround_picture();
  const AvcSlice s = workaround_slice();
  MemStatus st = mfx_flush(w);
  const auto step = [&](MemStatus next) {
    if (st == MemStatus::Ok) st = next;
  };
  step(mfx_pipe_mode_select(w, mfx::kStandardAvc, false, true));
  step(mfx_surface_state(w, wa.surface));
  MfxPipeBuffers buffers;
  buffers.pre_deblocking = wa.surface.address;
  buffers.intra_row = wa.intra_row;
  step(mfx_pipe_buf_addr_state(w, form, buffers));
  step(mfx_bsp_buf_base_addr_state(w, form, wa.bsd_mpc_row, wa.mpr_row, 0));
  // An AVC picture takes the 4x4 matrices always (section 3 step 4): flat.
  uint8_t flat[48];
  for (uint8_t& e : flat) e = 16;
  step(mfx_qm_state(w, mfx::kQmAvc4x4Intra, ArrayView<const uint8_t>(flat, 48)));
  step(mfx_qm_state(w, mfx::kQmAvc4x4Inter, ArrayView<const uint8_t>(flat, 48)));
  step(avc_img_state(w, form, p));
  step(mfx_ind_obj_base_addr_state(w, form, wa.slice));
  const AvcDirectMode none;
  step(avc_directmode_state(w, form, none));
  step(avc_slice_state(w, p, s, nullptr, false));
  step(avc_bsd_object(w, p, s, true));
  return st;
}

namespace {

bool jpeg_job_ok(const JpegDecodeJob& job) {
  uint32_t wb = 0, hb = 0;
  if (!jpeg_blocks(job.sampling, job.width, job.height, &wb, &hb) || uint32_t(job.rotation) > 3 || job.scans.size() == 0) [[unlikely]]
    return false;
  if (!workaround_ok(job.workaround)) [[unlikely]] return false;
  const MfxSurface& o = job.output;
  if (check_mfx_surface(o) != MemStatus::Ok || o.interleave_chroma) [[unlikely]] return false;
  const bool mono = job.sampling == JpegSampling::Yuv400;
  if (mono != (o.format == mfx::kFormatMonochrome)) [[unlikely]] return false;
  if (!mono && o.format != mfx::kFormatPlanar420 && o.format != mfx::kFormatPlanar411 && o.format != mfx::kFormatPlanar422) [[unlikely]]
    return false;
  if (o.width < job.width || o.height < job.height) [[unlikely]] return false;
  if (job.bitstream == 0 || !aligned(job.bitstream, mfx::kTileBytes)) [[unlikely]] return false;
  for (const JpegScan& s : job.scans) {
    if (!jpeg_scan_ok(s)) [[unlikely]] return false;
    // Every table a component of the scan selects must be there.
    for (uint32_t i = 0; i < 3; ++i)
      if ((s.component_mask >> i) & 1u)
        if (job.huffman[s.dc_table[i]] == nullptr || job.huffman[s.ac_table[i]] == nullptr) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

uint64_t jpeg_decode_dwords(const JpegDecodeJob& job) {
  if (!jpeg_job_ok(job)) [[unlikely]] return 0;
  const MfxForm f = job.form;
  uint64_t n = jpeg_workaround_dwords(f) + mfx::kFlushDwords + mfx::kPipeModeSelectDwords + mfx::kSurfaceStateDwords +
               pipe_buf_dwords(f) + mfx::kJpegPicStateDwords;
  for (const uint8_t* q : job.quant) n += q != nullptr ? mfx::kQmStateDwords : 0u;
  for (const JpegHuffmanTable* t : job.huffman) n += t != nullptr ? mfx::kJpegHuffTableDwords : 0u;
  n += uint64_t(job.scans.size()) * (ind_obj_dwords(f) + mfx::kJpegBsdObjectDwords);
  return n;
}

MemStatus build_jpeg_decode(IntelMemCommandWriter& w, const JpegDecodeJob& job) {
  const uint64_t body = jpeg_decode_dwords(job);
  if (body == 0) [[unlikely]] return MemStatus::BadArgument;
  for (const JpegHuffmanTable* t : job.huffman) {
    if (t == nullptr) continue;
    uint32_t dc = 0, ac = 0;
    for (uint8_t n : t->dc_bits) dc += n;
    for (uint8_t n : t->ac_bits) ac += n;
    if (dc > 12 || ac > 162) [[unlikely]] return MemStatus::BadArgument;
  }
  for (const JpegScan& s : job.scans) {
    // The position, count and restart fields (13, 26 and 16 bits).
    if (s.mcu_x >= (1u << 13) || s.mcu_y >= (1u << 13) || s.mcu_count >= (1u << 26) || s.restart_interval >= (1u << 16)) [[unlikely]]
      return MemStatus::BadArgument;
  }
  if (!w.room(body + end_dwords(w.count() + body))) [[unlikely]] return MemStatus::NoSpace;

  MemStatus st = jpeg_workaround(w, job.form, job.workaround);
  const auto step = [&](MemStatus next) {
    if (st == MemStatus::Ok) st = next;
  };
  step(mfx_flush(w));
  step(mfx_pipe_mode_select(w, mfx::kStandardJpeg, false, true));
  step(mfx_surface_state(w, job.output));
  MfxPipeBuffers buffers;
  buffers.pre_deblocking = job.output.address;
  step(mfx_pipe_buf_addr_state(w, job.form, buffers));
  step(jpeg_pic_state(w, job.sampling, job.rotation, job.width, job.height));
  uint8_t raster[64];
  for (uint32_t i = 0; i < 4; ++i) {
    if (job.quant[i] == nullptr) continue;
    zigzag_to_raster_8x8(job.quant[i], raster);
    step(mfx_qm_state(w, i, ArrayView<const uint8_t>(raster, 64)));
  }
  for (uint32_t id = 0; id < 2; ++id)
    if (job.huffman[id] != nullptr) step(jpeg_huff_table_state(w, id, *job.huffman[id]));
  for (const JpegScan& s : job.scans) {
    step(mfx_ind_obj_base_addr_state(w, job.form, job.bitstream));
    step(jpeg_bsd_object(w, s));
  }
  step(mfx_batch_end(w));
  return st;
}

}  // namespace hardware::intel_gen7
