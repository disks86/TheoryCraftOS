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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAvcEncode.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// Commands companion: the opcode of MFX_PIPE_BUF_ADDR_STATE (bits 31:16) and the DWord Length field of video commands (bits 11:0).
constexpr uint32_t kMfxPipeBufAddrOpcode = 0x70020000u;
constexpr uint32_t kVideoLengthMask = 0xFFFu;
// MI commands (bits 31:29 = 0): MI_FLUSH_DW's length is in bits 5:0; the one-dword ones (opcode below 0x10) have none.
constexpr uint32_t mi_length(uint32_t header) {
  const uint32_t op = (header >> 23) & 0x3F;
  return op < 0x10 ? 1u : (header & 0x3Fu) + 2u;
}

// H.264 Table A-1: level_idc, MaxMBPS, MaxFS (macroblocks).
struct LevelLimit {
  uint8_t level;
  uint32_t max_mbps, max_fs;
};
constexpr LevelLimit kLevels[] = {
    {10, 1485, 99},       {11, 3000, 396},      {12, 6000, 396},       {13, 11880, 396},      {20, 11880, 396},      {21, 19800, 792},
    {22, 20250, 1620},    {30, 40500, 1620},    {31, 108000, 3600},    {32, 216000, 5120},    {40, 245760, 8192},    {41, 245760, 8192},
    {42, 522240, 8704},   {50, 589824, 22080},  {51, 983040, 36864},   {52, 2073600, 36864},  {60, 4177920, 139264}, {61, 8355840, 139264},
    {62, 16711680, 139264},
};

// sqrt(8 * MaxFS) rounded down, the largest frame side in macroblocks (A.3.1 f/g).
uint32_t max_side(uint32_t max_fs) {
  uint32_t r = 0;
  while ((r + 1) * (r + 1) <= 8 * max_fs) ++r;
  return r;
}

}  // namespace

bool avc_encode_zero_byte(const IntelSklIdentity& identity) {
  return identity.kaby_lake() || identity.coffee_or_comet() || identity.gemini_lake();
}

uint32_t avc_encode_qp(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1 : quality > 100 ? 100 : quality;
  return 51 - q * 36 / 100;
}

uint32_t avc_encode_level(uint32_t width_mbs, uint32_t height_mbs, uint32_t fps) {
  const uint64_t frame = uint64_t{width_mbs} * height_mbs, rate = frame * fps;
  if (frame == 0) [[unlikely]] return 0;
  for (const LevelLimit& l : kLevels) {
    const uint32_t side = max_side(l.max_fs);
    if (frame <= l.max_fs && rate <= l.max_mbps && width_mbs <= side && height_mbs <= side) return l.level;
  }
  return 0;
}

bool avc_vdenc_job(ArrayView<const uint32_t> picture, ArrayView<const uint32_t> slice, ArrayView<uint32_t> out, uint64_t* dwords) {
  uint64_t at = 0, written = 0;
  auto put = [&](uint32_t dword) {
    if (written >= out.size()) [[unlikely]] return false;
    out[written++] = dword;
    return true;
  };
  while (at < picture.size()) {
    const uint32_t header = picture[at];
    const uint32_t type = header >> 29;
    uint64_t length = 0;
    if (type == 0) length = mi_length(header);
    else if (type == 3 && (header >> 27) == 0xEu) length = uint64_t{header & kVideoLengthMask} + 2;
    else if ((header & 0xFFFF0000u) == 0x68000000u) length = 1;   // MFX_WAIT (not on Gen9, accepted)
    else [[unlikely]] return false;
    if (length > picture.size() - at) [[unlikely]] return false;
    uint64_t keep = length;
    if ((header & 0xFFFF0000u) == kMfxPipeBufAddrOpcode && length > kGen9MfxPipeBufAddrDwords) {
      // The later generation's slice-size stream-out: nothing the Gen9 engine has, so nothing may be in it.
      for (uint64_t i = kGen9MfxPipeBufAddrDwords; i < length; ++i)
        if (picture[at + i] != 0) [[unlikely]] return false;
      keep = kGen9MfxPipeBufAddrDwords;
      if (!put((header & ~kVideoLengthMask) | (kGen9MfxPipeBufAddrDwords - 2))) [[unlikely]] return false;
      for (uint64_t i = 1; i < keep; ++i)
        if (!put(picture[at + i])) [[unlikely]] return false;
    } else {
      for (uint64_t i = 0; i < keep; ++i)
        if (!put(picture[at + i])) [[unlikely]] return false;
    }
    at += length;
  }
  for (const uint32_t d : slice)
    if (!put(d)) [[unlikely]] return false;
  *dwords = written;
  return true;
}

// ---------------------------------------------------------------- IntelSklAvcEncoder

IntelSklAvcEncoder::IntelSklAvcEncoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared,
                                       const EncoderConfig& config, const IntelSklIdentity& identity)
    : allocator_(allocator), shared_(shared), config_(config), zero_byte_(avc_encode_zero_byte(identity)), session_(allocator, shared),
      yuv_(allocator), headers_(allocator), out_(allocator) {}

// The session first: it drains the context and frees the buffers (release_engine) before they would go by themselves.
IntelSklAvcEncoder::~IntelSklAvcEncoder() { session_.detach(); }

bool IntelSklAvcEncoder::prepare() {
  if (prepared_) return true;
  if (config_.codec != VideoCodec::H264) [[unlikely]] return false;
  if (config_.input != PixelFormat::I420 && config_.input != PixelFormat::Nv12 && config_.input != PixelFormat::Bgra8888) [[unlikely]] return false;
  // 4:2:0 crops in units of two samples (7.4.2.1.1): an odd size has no exact description.
  if (config_.width < 16 || config_.height < 16 || config_.width > kAvcEncodeMaxSide || config_.height > kAvcEncodeMaxSide ||
      (config_.width & 1) != 0 || (config_.height & 1) != 0) [[unlikely]] {
    return false;
  }
  if (config_.fps_denominator == 0 || config_.fps_numerator == 0) [[unlikely]] return false;
  width_mbs_ = (config_.width + 15) / 16;
  height_mbs_ = (config_.height + 15) / 16;
  if (!intel_enc::avc_encode_layout(width_mbs_, height_mbs_, &layout_)) [[unlikely]] return false;
  const uint32_t fps = (config_.fps_numerator + config_.fps_denominator - 1) / config_.fps_denominator;
  const uint32_t level = avc_encode_level(width_mbs_, height_mbs_, fps);
  if (level == 0) [[unlikely]] return false;
  qp_ = avc_encode_qp(config_.quality);
  stream_.width = config_.width;
  stream_.height = config_.height;
  stream_.level_idc = level;
  stream_.log2_max_frame_num = 8;
  stream_.chroma_qp_offset = 0;
  stream_.b_pictures = false;
  // The PAK's output is at most the PCM size (384 bytes a macroblock) with emulation prevention bytes and the headers: three bytes a
  // sample covers both.
  const uint64_t samples = uint64_t{layout_.width} * layout_.height;
  bitstream_bytes_ = samples * 3 > kMinBitstreamBytes ? samples * 3 : kMinBitstreamBytes;
  if (!yuv_.allocate({config_.width, config_.height, PixelFormat::I420})) [[unlikely]] return false;
  if (!session_.attach(*this)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

void IntelSklAvcEncoder::release_engine() {
  source_.release();
  for (IntelSklClientBuffer& b : recon_) b.release();
  for (IntelSklClientBuffer& b : ds4_) b.release();
  vdenc_rows_.release();
  vdenc_stats_.release();
  pak_stats_.release();
  intra_rows_.release();
  deblock_rows_.release();
  mpc_rows_.release();
  bitstream_.release();
  force_idr_ = true;   // the reconstructions are gone
}

bool IntelSklAvcEncoder::buffers(IntelSklGt& gt) {
  const intel_enc::AvcEncodeScratchSizes sizes = intel_enc::avc_encode_scratch_sizes(width_mbs_, height_mbs_);
  // Media 2.1's MPR row store size; the encoder gives none (the emitter leaves it out), so only the others are made.
  struct Want {
    IntelSklClientBuffer* buffer;
    uint64_t bytes;
  };
  const Want wants[] = {
      {&source_, layout_.full.size},       {&recon_[0], layout_.full.size},  {&recon_[1], layout_.full.size},
      {&ds4_[0], layout_.quarter.size},    {&ds4_[1], layout_.quarter.size}, {&vdenc_rows_, sizes.vdenc_row_store},
      {&vdenc_stats_, sizes.vdenc_statistics}, {&pak_stats_, sizes.pak_statistics}, {&intra_rows_, sizes.intra_row_store},
      {&deblock_rows_, sizes.deblocking_row_store}, {&mpc_rows_, sizes.bsd_mpc_row_store}, {&bitstream_, bitstream_bytes_},
  };
  for (const Want& w : wants) {
    if (w.buffer->valid()) continue;
    if (session_.ensure_buffer(gt, *w.buffer, w.bytes) != MemStatus::Ok) [[unlikely]] return false;
    // The commands carry 32-bit addresses (the GGTT is at most 4 GiB, 9.1).
    if ((w.buffer->address() >> 32) != 0) [[unlikely]] return false;
  }
  return true;
}

bool IntelSklAvcEncoder::build(bool idr, ArrayView<uint32_t> space, uint64_t* dwords) {
  using namespace intel_enc;
  const uint32_t recon = idr ? 0u : 1u - anchor_slot_, reference = anchor_slot_;
  AvcEncodeBuffers b;
  b.source = static_cast<uint32_t>(source_.address());
  b.recon = static_cast<uint32_t>(recon_[recon].address());
  b.recon_ds4 = static_cast<uint32_t>(ds4_[recon].address());
  if (!idr) {
    b.reference = static_cast<uint32_t>(recon_[reference].address());
    b.reference_ds4 = static_cast<uint32_t>(ds4_[reference].address());
  }
  b.bitstream = static_cast<uint32_t>(bitstream_.address());
  b.bitstream_bytes = static_cast<uint32_t>(bitstream_bytes_);
  b.vdenc_row_store = static_cast<uint32_t>(vdenc_rows_.address());
  b.vdenc_statistics = static_cast<uint32_t>(vdenc_stats_.address());
  b.pak_statistics = static_cast<uint32_t>(pak_stats_.address());
  b.intra_row_store = static_cast<uint32_t>(intra_rows_.address());
  b.deblocking_row_store = static_cast<uint32_t>(deblock_rows_.address());
  b.bsd_mpc_row_store = static_cast<uint32_t>(mpc_rows_.address());

  AvcEncodePicture p;
  p.generation = EncodeGeneration::Gen9;
  p.width_mbs = width_mbs_;
  p.height_mbs = height_mbs_;
  p.p_picture = !idr;
  p.qp = static_cast<int32_t>(qp_);
  p.deblocking = true;
  p.level_idc = stream_.level_idc;
  p.reference_frame_store = reference;
  p.log2_max_frame_num = stream_.log2_max_frame_num;

  // The headers: the parameter sets in front of an IDR picture, then the slice header (the engine adds its emulation prevention bytes
  // past the start code). Media 3.1: on the per-slice parts, a zero byte first when the slice header would be alone.
  headers_.clear();
  uint32_t sps_bits = 0, pps_bits = 0, slice_bits = 0;
  if (idr && (!write_avc_sps(stream_, &headers_, &sps_bits) || !write_avc_pps(stream_, &headers_, &pps_bits))) [[unlikely]] return false;
  const uint64_t zero_at = headers_.size();
  const bool zero = !idr && zero_byte_;
  if (zero && !headers_.put8(0)) [[unlikely]] return false;
  const uint64_t slice_at = headers_.size();
  AvcSliceHeader sh;
  sh.idr = idr;
  sh.p_slice = !idr;
  sh.frame_num = frame_num_;
  sh.idr_pic_id = idr_id_;
  sh.qp = p.qp;
  sh.deblocking = p.deblocking;
  if (!write_avc_slice_header(stream_, sh, &headers_, &slice_bits)) [[unlikely]] return false;
  const ConstByteView all = headers_.view();
  AvcHeaderInsert inserts[4];
  uint32_t count = 0;
  if (idr) {
    inserts[count].data = all.subview(0, sps_bits / 8);
    inserts[count++].bits = sps_bits;
    inserts[count].data = all.subview(sps_bits / 8, pps_bits / 8);
    inserts[count++].bits = pps_bits;
  }
  if (zero) {
    inserts[count].data = all.subview(zero_at, 1);
    inserts[count++].bits = 8;
  }
  inserts[count].data = all.subview(slice_at, headers_.size() - slice_at);
  inserts[count].bits = slice_bits;
  inserts[count].emulation_prevention = true;
  inserts[count].skip_emulation_bytes = 4;   // the start code
  inserts[count].slice_header = true;
  ++count;

  intel_mfx::DwordWriter pw{ArrayView<uint32_t>(picture_, kPictureDwords)};
  intel_mfx::emit_mi_flush(pw);
  emit_avc_vdenc_picture(pw, p, b, layout_);
  if (!pw.ok()) [[unlikely]] return false;
  intel_mfx::DwordWriter sw{ArrayView<uint32_t>(slice_, kSliceDwords)};
  if (!emit_avc_vdenc_slice(sw, p, ArrayView<const AvcHeaderInsert>(inserts, count)) || !sw.ok()) [[unlikely]] return false;
  return avc_vdenc_job(ArrayView<const uint32_t>(picture_, pw.count()), ArrayView<const uint32_t>(slice_, sw.count()), space, dwords);
}

bool IntelSklAvcEncoder::engine_picture(IntelSklGt& gt, bool idr, int64_t pts) {
  // An earlier picture that timed out still owns the memory: nothing of it is touched until the GT ended it.
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  if (!buffers(gt)) [[unlikely]] return false;
  if (!intel_mfx::tile_i420_to_nv12(yuv_, layout_.width, layout_.height, layout_.full, source_.view())) [[unlikely]] return false;
  source_.clean();
  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kPictureDwords + kSliceDwords, &space) != MemStatus::Ok) [[unlikely]] return false;
  uint64_t dwords = 0;
  if (!build(idr, space, &dwords)) [[unlikely]] return false;
  SklDecodeStatus status;
  if (session_.run(gt, dwords, &status, SklStatusSet::MfcEncode) != MemStatus::Ok) [[unlikely]] return false;
  last_status_ = status;
  const uint64_t bytes = status.encoded_bytes;
  // At least a start code and a NAL unit header; never more than the buffer holds.
  if (bytes < 5 || bytes > bitstream_bytes_) [[unlikely]] return false;
  bitstream_.invalidate();
  out_.clear();
  if (!out_.put_zeros(bytes)) [[unlikely]] return false;
  out_.writable_view().copy_from(bitstream_.view().first(bytes));
  queued_ = true;
  queued_key_ = idr;
  queued_pts_ = pts;
  return true;
}

SubmitResult IntelSklAvcEncoder::submit(const VideoFrame& frame) {
  if (!prepared_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (queued_) return SubmitResult::Full;
  if (frame.format.width != config_.width || frame.format.height != config_.height || frame.format.pixel_format != config_.input) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (!convert_frame(frame, yuv_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const uint32_t interval = config_.keyframe_interval < 1 ? 1 : config_.keyframe_interval;
  const bool idr = force_idr_ || gop_position_ + 1 >= interval;
  const uint32_t mask = (1u << stream_.log2_max_frame_num) - 1;
  if (idr) frame_num_ = 0;
  else frame_num_ = (frame_num_ + 1) & mask;
  bool ok = false;
  {
    SklVideoLease lease(*shared_, session_);
    ok = lease.usable() && engine_picture(lease.gt(), idr, frame.pts_us);
  }
  if (!ok) [[unlikely]] {
    // The reconstruction this picture was to leave may be incomplete: the next picture starts a new group.
    force_idr_ = true;
    ++failed_;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (idr) {
    gop_position_ = 0;
    anchor_slot_ = 0;
    idr_id_ ^= 1u;   // consecutive IDR pictures name themselves differently (7.4.3)
    force_idr_ = false;
  } else {
    ++gop_position_;
    anchor_slot_ = 1u - anchor_slot_;
  }
  ++encoded_;
  ++stats_.frames;
  return SubmitResult::Accepted;
}

bool IntelSklAvcEncoder::receive(VideoPacket* packet) {
  if (!queued_) return false;
  queued_ = false;
  packet->data = out_.view();
  packet->pts_us = queued_pts_;
  packet->keyframe = queued_key_;
  ++stats_.packets;
  stats_.bytes += packet->data.size();
  return true;
}

}  // namespace hardware::intel_skl
