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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_r600::uvd_decode {

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

bool size_ok(uint32_t width, uint32_t height) {
  return width != 0 && height != 0 && width <= kMaxWidth && height <= kMaxHeight;
}

// Little-endian stores into the cleared message (6.7: the firmware reads little-endian structures). Offsets are the layout's, all
// inside kMessageBytes, which the callers checked.
void put32(ByteView message, uint32_t offset, uint32_t value) {
  ByteWriter writer(message.subview(offset, 4));
  writer.le32(value);
}
void put16(ByteView message, uint32_t offset, uint32_t value) {
  ByteWriter writer(message.subview(offset, 2));
  writer.le16(static_cast<uint16_t>(value));
}
void put8(ByteView message, uint32_t offset, uint32_t value) { message[offset] = static_cast<uint8_t>(value); }

bool fits_u8(uint32_t value) { return value <= 0xFF; }
bool fits_i8(int32_t value) { return value >= -128 && value <= 127; }

void header(ByteView message, uint32_t type, uint32_t handle) {
  message.first(kMessageBytes).fill(0);
  put32(message, 0x000, kMessageBytes);
  put32(message, 0x004, type);
  put32(message, 0x008, handle);
}

// 13.2 width_in_samples / height_in_samples.
void message_size(Codec codec, bool vc1_macroblocks, uint32_t width, uint32_t height, uint32_t* w, uint32_t* h) {
  if (codec == Codec::H264) {
    *w = static_cast<uint32_t>(align_up(width, 16));
    *h = static_cast<uint32_t>(align_up(height, 16));
  } else if (vc1_macroblocks) {
    *w = static_cast<uint32_t>(align_up(width, 16) / 16);
    *h = static_cast<uint32_t>(align_up(height, 16) / 16);
  } else {
    *w = width;
    *h = height;
  }
}

Status decode_common(ByteView out, const DecodeCommon& common, uint32_t stream, uint32_t width, uint32_t height) {
  if (out.size() < kMessageBytes) [[unlikely]] return Status::ShortBuffer;
  if (common.handle == 0) [[unlikely]] return Status::BadHandle;
  if (!size_ok(common.width, common.height) || common.target == nullptr) [[unlikely]] return Status::BadSize;
  const Target& target = *common.target;
  if (common.bitstream_bytes == 0 || common.bitstream_bytes > 0xFFFFFFFFu || common.bitstream_bytes % kBitstreamAlignment != 0 ||
      target.chroma_bottom > 0xFFFFFFFFu || target.luma_bottom > 0xFFFFFFFFu || target.luma_pitch == 0 || common.dpb_bytes == 0)
      [[unlikely]] {
    return Status::BadSize;
  }
  header(out, kMsgDecode, common.handle);
  put32(out, 0x00C, common.feedback_number);
  put32(out, 0x010, stream);
  put32(out, 0x014, 1);                                           // decode_flags
  put32(out, 0x018, width);
  put32(out, 0x01C, height);
  put32(out, 0x024, common.dpb_bytes);
  put32(out, 0x034, static_cast<uint32_t>(align_up(common.width, 16)));   // db_pitch
  put32(out, 0x044, common.surf_tile_config);                     // db_surf_tile_config: a copy of dt_surf_tile_config
  put32(out, 0x058, static_cast<uint32_t>(common.bitstream_bytes));
  put32(out, 0x070, target.luma_pitch);
  put32(out, 0x074, 0);                                           // dt_tiling_mode: linear
  put32(out, 0x078, 0);                                           // dt_array_mode: linear
  put32(out, 0x07C, target.interlaced ? 1u : 0u);
  put32(out, 0x080, static_cast<uint32_t>(target.luma_top));
  put32(out, 0x084, static_cast<uint32_t>(target.luma_bottom));
  put32(out, 0x088, static_cast<uint32_t>(target.chroma_top));
  put32(out, 0x08C, static_cast<uint32_t>(target.chroma_bottom));
  put32(out, 0x090, common.surf_tile_config);
  put8(out, kExtensionSupportOffset, 1);
  return Status::Ok;
}

void write_ref(ArrayView<uint32_t> out, uint32_t* at, BufferRef ref, uint32_t command) {
  const uint32_t words[6] = {kRegData0 >> 2, ref.offset, kRegData1 >> 2, ref.reloc * kRelocEntryWords, kRegCmd >> 2, command << 1};
  for (uint32_t word : words) out[(*at)++] = word;
}

void pad(ArrayView<uint32_t> out, uint32_t* at, uint32_t total) {
  while (*at < total) out[(*at)++] = kType2Filler;
}

}  // namespace

uint64_t initial_bitstream_bytes(uint32_t width, uint32_t height) { return uint64_t{width} * height * 2; }

bool padded_bitstream_bytes(uint64_t bytes, uint64_t* out) {
  if (bytes > ~uint64_t{0} - (kBitstreamAlignment - 1)) [[unlikely]] return false;
  *out = align_up(bytes, kBitstreamAlignment);
  return true;
}

bool dpb_bytes(Codec codec, uint32_t width, uint32_t height, uint32_t max_references, uint32_t* out) {
  if (!size_ok(width, height) || max_references > 32) [[unlikely]] return false;
  const uint64_t w = align_up(width, 16), h = align_up(height, 16);
  const uint64_t image = align_up(align_up(w, 16) * h * 3 / 2, 1024);
  const uint64_t wmb = w / 16, hmb = align_up(h / 16, 2);
  uint64_t refs = uint64_t{max_references} + 1;
  uint64_t bytes = 0;
  if (codec == Codec::H264) {
    refs = refs < 17 ? 17 : refs;
    bytes = image * refs + wmb * hmb * refs * 192 + wmb * hmb * 32;
  } else {
    refs = refs < 5 ? 5 : refs;
    const uint64_t larger = wmb > hmb ? wmb : hmb;
    bytes = image * refs + wmb * hmb * 128 + wmb * 64 + wmb * 128 + align_up(larger * 7 * 16, 64);
  }
  if (bytes > 0xFFFFFFFFu) [[unlikely]] return false;
  *out = static_cast<uint32_t>(bytes);
  return true;
}

bool target_layout(uint32_t width, uint32_t height, bool interlaced, const AmdR600EngineConfig& engine, Target* out) {
  if (!size_ok(width, height)) [[unlikely]] return false;
  const AmdR600Tiling tiling = AmdR600Tiling::from(engine);
  const uint32_t w = static_cast<uint32_t>(align_up(width, 16));
  const uint32_t field = static_cast<uint32_t>(align_up(interlaced ? (height + 1) / 2 : height, 16));
  AmdR600SurfaceDesc luma;
  luma.mode = AmdR600ArrayMode::LinearAligned;
  luma.kind = interlaced ? AmdR600SurfaceKind::Array : AmdR600SurfaceKind::Plain2D;
  luma.block = AmdR600Block{1, 1, 1};   // R8
  luma.width = w;
  luma.height = field;
  luma.depth = interlaced ? 2 : 1;
  AmdR600SurfaceDesc chroma = luma;
  chroma.block = AmdR600Block{1, 1, 2};   // R8G8 pairs at half width and height
  chroma.width = w / 2;
  chroma.height = field / 2;
  AmdR600SurfaceLayout luma_layout, chroma_layout;
  if (surface_layout(luma, tiling, &luma_layout) != AmdR600SurfaceStatus::Ok ||
      surface_layout(chroma, tiling, &chroma_layout) != AmdR600SurfaceStatus::Ok) [[unlikely]] {
    return false;
  }
  Target target;
  target.width = w;
  target.height = interlaced ? field * 2 : field;
  target.interlaced = interlaced;
  target.luma_pitch = luma_layout.levels[0].pitch;
  target.chroma_pitch = chroma_layout.levels[0].pitch;
  target.luma_rows = luma_layout.levels[0].aligned_height;
  target.chroma_rows = chroma_layout.levels[0].aligned_height;
  target.luma_layer_bytes = uint64_t{target.luma_pitch} * target.luma_rows;
  target.chroma_layer_bytes = uint64_t{target.chroma_pitch} * target.chroma_rows * 2;
  target.luma_top = 0;
  target.luma_bottom = interlaced ? target.luma_layer_bytes : 0;
  target.chroma_top = align_up(luma_layout.total_bytes, chroma_layout.align.base);
  target.chroma_bottom = target.chroma_top + (interlaced ? target.chroma_layer_bytes : 0);
  target.bytes = target.chroma_top + chroma_layout.total_bytes;
  *out = target;
  return true;
}

uint32_t surface_tile_config(const AmdR600EngineConfig& engine) {
  uint32_t banks = 2;   // 8 banks for any other count
  switch (engine.banks) {
    case 2: banks = 0; break;
    case 4: banks = 1; break;
    case 8: banks = 2; break;
    case 16: banks = 3; break;
    default: break;
  }
  // Bank width (2:0), bank height (5:3) and macro-tile aspect (8:6) of a linear target are 1, encoded 0.
  return banks << 9;
}

bool h264_profile_code(uint32_t profile_idc, uint32_t* out) {
  switch (profile_idc) {
    case 66: *out = 0; return true;    // baseline and constrained baseline
    case 77: *out = 1; return true;    // main
    case 100: *out = 2; return true;   // high
    default: return false;
  }
}

uint32_t h264_sps_flags(const H264Picture& p) {
  return uint32_t{p.direct_8x8_inference} | uint32_t{p.mb_adaptive_frame_field} << 1 | uint32_t{p.frame_mbs_only} << 2 |
         uint32_t{p.delta_pic_order_always_zero} << 3;
}

uint32_t h264_pps_flags(const H264Picture& p) {
  return uint32_t{p.transform_8x8_mode} | uint32_t{p.redundant_pic_cnt_present} << 1 | uint32_t{p.constrained_intra_pred} << 2 |
         uint32_t{p.deblocking_filter_control_present} << 3 | (p.weighted_bipred_idc & 3) << 4 | uint32_t{p.weighted_pred} << 6 |
         uint32_t{p.bottom_field_pic_order_in_frame_present} << 7 | uint32_t{p.entropy_coding_mode} << 8;
}

uint32_t vc1_level(Vc1Profile profile) {
  switch (profile) {
    case Vc1Profile::Simple: return 1;
    case Vc1Profile::Main: return 2;
    case Vc1Profile::Advanced: return 4;
  }
  return 1;
}

uint32_t vc1_sps_flags(const Vc1Picture& p) {
  return uint32_t{p.postprocflag} << 7 | uint32_t{p.pulldown} << 6 | uint32_t{p.interlace} << 5 | uint32_t{p.tfcntrflag} << 4 |
         uint32_t{p.finterpflag} << 3 | uint32_t{p.psf} << 1;
}

uint32_t vc1_pps_flags(const Vc1Picture& p) {
  uint32_t flags = uint32_t{p.range_mapy_flag} << 31 | (p.range_mapy & 7) << 28 | uint32_t{p.range_mapuv_flag} << 27 |
                   (p.range_mapuv & 7) << 24 | uint32_t{p.multires} << 21 | (p.maxbframes & 7) << 16 | uint32_t{p.overlap} << 11 |
                   (p.quantizer & 3) << 9 | uint32_t{p.panscan_flag} << 7 | uint32_t{p.refdist_flag} << 6 | uint32_t{p.vstransform};
  if (p.profile != Vc1Profile::Simple) {
    flags |= uint32_t{p.syncmarker} << 20 | uint32_t{p.rangered} << 19 | uint32_t{p.extended_dmv} << 8 | uint32_t{p.loopfilter} << 5 |
             uint32_t{p.fastuvmc} << 4 | uint32_t{p.extended_mv} << 3 | (p.dquant & 3) << 1;
  }
  return flags;
}

Status create_message(ByteView out, uint32_t handle, Codec codec, uint32_t width, uint32_t height, uint32_t dpb) {
  if (out.size() < kMessageBytes) [[unlikely]] return Status::ShortBuffer;
  if (handle == 0) [[unlikely]] return Status::BadHandle;
  if (!size_ok(width, height) || dpb == 0) [[unlikely]] return Status::BadSize;
  header(out, kMsgCreate, handle);
  put32(out, 0x010, codec == Codec::H264 ? kStreamH264 : kStreamVc1);
  put32(out, 0x014, 0);   // session_flags
  uint32_t w = 0, h = 0;
  // The create message does not know the VC-1 profile; Mesa's create carries the decoder's size as the decode does for H.264, and the
  // plain size for VC-1 (the macroblock form is a decode-message rule of simple and main profile).
  message_size(codec, false, width, height, &w, &h);
  put32(out, 0x01C, w);
  put32(out, 0x020, h);
  put32(out, 0x028, dpb);
  return Status::Ok;
}

Status destroy_message(ByteView out, uint32_t handle) {
  if (out.size() < kMessageBytes) [[unlikely]] return Status::ShortBuffer;
  if (handle == 0) [[unlikely]] return Status::BadHandle;
  header(out, kMsgDestroy, handle);
  return Status::Ok;
}

Status h264_decode_message(ByteView out, const DecodeCommon& common, const H264Picture& p) {
  uint32_t profile = 0;
  if (!h264_profile_code(p.profile_idc, &profile)) [[unlikely]] return Status::BadProfile;
  if (!fits_u8(p.bit_depth_luma_minus8) || !fits_u8(p.bit_depth_chroma_minus8) || !fits_u8(p.log2_max_frame_num_minus4) ||
      !fits_u8(p.pic_order_cnt_type) || !fits_u8(p.log2_max_pic_order_cnt_lsb_minus4) || !fits_u8(p.chroma_format) ||
      !fits_u8(p.num_slice_groups_minus1) || !fits_u8(p.slice_group_map_type) || p.slice_group_change_rate_minus1 > 0xFFFF ||
      !fits_i8(p.pic_init_qp_minus26) || !fits_i8(p.chroma_qp_index_offset) || !fits_i8(p.second_chroma_qp_index_offset) ||
      p.num_ref_frames > 16 || p.num_ref_idx_l0_active_minus1 > 31 || p.num_ref_idx_l1_active_minus1 > 31 || p.weighted_bipred_idc > 2)
      [[unlikely]] {
    return Status::BadValue;
  }
  uint32_t w = 0, h = 0;
  message_size(Codec::H264, false, common.width, common.height, &w, &h);
  const Status status = decode_common(out, common, kStreamH264, w, h);
  if (status != Status::Ok) [[unlikely]] return status;
  ByteView block = out.subview(kCodecBlockOffset, kH264BlockBytes);
  put32(block, 0x000, profile);
  put32(block, 0x004, p.level_idc);
  put32(block, 0x008, h264_sps_flags(p));
  put32(block, 0x00C, h264_pps_flags(p));
  put8(block, 0x010, p.chroma_format);
  put8(block, 0x011, p.bit_depth_luma_minus8);
  put8(block, 0x012, p.bit_depth_chroma_minus8);
  put8(block, 0x013, p.log2_max_frame_num_minus4);
  put8(block, 0x014, p.pic_order_cnt_type);
  put8(block, 0x015, p.log2_max_pic_order_cnt_lsb_minus4);
  put8(block, 0x016, p.num_ref_frames);
  put8(block, 0x018, static_cast<uint32_t>(p.pic_init_qp_minus26) & 0xFF);
  put8(block, 0x01A, static_cast<uint32_t>(p.chroma_qp_index_offset) & 0xFF);
  put8(block, 0x01B, static_cast<uint32_t>(p.second_chroma_qp_index_offset) & 0xFF);
  put8(block, 0x01C, p.num_slice_groups_minus1);
  put8(block, 0x01D, p.slice_group_map_type);
  put8(block, 0x01E, p.num_ref_idx_l0_active_minus1);
  put8(block, 0x01F, p.num_ref_idx_l1_active_minus1);
  put16(block, 0x020, p.slice_group_change_rate_minus1);
  for (uint32_t list = 0; list < 6; ++list) {
    for (uint32_t i = 0; i < 16; ++i) put8(block, 0x024 + list * 16 + i, p.scaling_list_4x4[list][i]);
  }
  for (uint32_t list = 0; list < 2; ++list) {
    for (uint32_t i = 0; i < 64; ++i) put8(block, 0x084 + list * 64 + i, p.scaling_list_8x8[list][i]);
  }
  put32(block, 0x104, p.frame_num);
  for (uint32_t i = 0; i < 16; ++i) put32(block, 0x108 + i * 4, p.frame_num_list[i]);
  put32(block, 0x148, static_cast<uint32_t>(p.curr_field_order_cnt[0]));
  put32(block, 0x14C, static_cast<uint32_t>(p.curr_field_order_cnt[1]));
  for (uint32_t i = 0; i < 16; ++i) {
    put32(block, 0x150 + i * 8, static_cast<uint32_t>(p.field_order_cnt_list[i][0]));
    put32(block, 0x154 + i * 8, static_cast<uint32_t>(p.field_order_cnt_list[i][1]));
  }
  put32(block, 0x1D0, p.frame_num);   // decoded_pic_idx; ref_frame_list and curr_pic_ref_frame_num stay 0 (13.2)
  return Status::Ok;
}

Status vc1_decode_message(ByteView out, const DecodeCommon& common, const Vc1Picture& p) {
  if (p.range_mapy > 7 || p.range_mapuv > 7 || p.maxbframes > 7 || p.quantizer > 3 || p.dquant > 3) [[unlikely]] return Status::BadValue;
  if (p.profile != Vc1Profile::Simple && p.profile != Vc1Profile::Main && p.profile != Vc1Profile::Advanced) [[unlikely]] {
    return Status::BadProfile;
  }
  uint32_t w = 0, h = 0;
  message_size(Codec::Vc1, p.profile != Vc1Profile::Advanced, common.width, common.height, &w, &h);
  const Status status = decode_common(out, common, kStreamVc1, w, h);
  if (status != Status::Ok) [[unlikely]] return status;
  ByteView block = out.subview(kCodecBlockOffset, kVc1BlockBytes);
  put32(block, 0x000, static_cast<uint32_t>(p.profile));
  put32(block, 0x004, vc1_level(p.profile));
  put32(block, 0x008, vc1_sps_flags(p));
  put32(block, 0x00C, vc1_pps_flags(p));
  put32(block, 0x010, 0);   // pic_structure
  put32(block, 0x014, 1);   // chroma_format
  return Status::Ok;
}

bool message_ib(ArrayView<uint32_t> out, BufferRef message, uint32_t* words) {
  if (out.size() < kMessageIbWords) [[unlikely]] return false;
  uint32_t at = 0;
  write_ref(out, &at, message, kCmdMessage);
  pad(out, &at, kMessageIbWords);
  *words = at;
  return true;
}

bool decode_ib(ArrayView<uint32_t> out, const DecodeBuffers& buffers, uint32_t* words) {
  if (out.size() < kDecodeIbWords) [[unlikely]] return false;
  uint32_t at = 0;
  write_ref(out, &at, buffers.message, kCmdMessage);
  write_ref(out, &at, buffers.dpb, kCmdDpb);
  write_ref(out, &at, buffers.bitstream, kCmdBitstream);
  write_ref(out, &at, buffers.target, kCmdTarget);
  write_ref(out, &at, buffers.feedback, kCmdFeedback);
  out[at++] = kRegEngineCntl >> 2;
  out[at++] = 1;
  pad(out, &at, kDecodeIbWords);
  *words = at;
  return true;
}

uint32_t HandleSource::reverse_bits(uint32_t value) {
  value = (value & 0x55555555u) << 1 | (value >> 1 & 0x55555555u);
  value = (value & 0x33333333u) << 2 | (value >> 2 & 0x33333333u);
  value = (value & 0x0F0F0F0Fu) << 4 | (value >> 4 & 0x0F0F0F0Fu);
  return __builtin_bswap32(value);
}

uint32_t HandleSource::next() {
  uint32_t handle = 0;
  do {
    handle = base_ ^ ++counter_;
  } while (handle == 0);
  return handle;
}

}  // namespace hardware::amd_r600::uvd_decode
