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

// H.264 encoding on a Gen9 VDBox in VDEnc (low-power) mode with a constant quantiser (docs/Hardware/Intel/Gen9Skylake.md 13; the Media
// companion 1, 3.1 without BRC, and 5; the MFX and VDENC commands of the Commands companion).
//
// Media 1: VDEnc H.264 encode on every Gen9 part. A picture is one job on the session's client context (VCS0 or VCS1: MFX work goes to
// either VDBox, 13), 3.1 step 3 without the HuC steps: MI_FLUSH_DW (video bit); MFX_PIPE_MODE_SELECT (AVC, encoder, VDEnc);
// MFX_SURFACE_STATE three times (id 0 the reconstruction, 4 the source, 5 the 4x down-scaled reconstruction); MFX_PIPE_BUF_ADDR_STATE,
// MFX_IND_OBJ_BASE_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE; VDENC_PIPE_MODE_SELECT, VDENC_SRC_SURFACE_STATE, VDENC_REF_SURFACE_STATE,
// VDENC_DS_REF_SURFACE_STATE, VDENC_PIPE_BUF_ADDR_STATE, VDENC_CONST_QPT_STATE; MFX_AVC_IMG_STATE and VDENC_IMG_STATE directly (no BRC);
// MFX_QM_STATE and MFX_FQM_STATE; for the slice MFX_AVC_REF_IDX_STATE (P), MFX_AVC_SLICE_STATE, the headers through
// MFX_PAK_INSERT_OBJECT (SPS and PPS before an IDR picture, then the slice header, with the engine's emulation prevention), one
// VDENC_WALKER_STATE and VD_PIPELINE_FLUSH; then the session's MI_FLUSH_DW and the Media 5 encode status stores
// (MFC_BITSTREAM_BYTECOUNT_FRAME and the others, SklStatusSet::MfcEncode). On Kaby Lake, Coffee Lake, Comet Lake and Gemini Lake (the
// per-slice VDEnc parts of 3.1) a picture without parameter sets gets the single zero byte 3.1 asks for in front of the slice header.
//
// The commands come from the existing emitters of VideoCodec/Intel/IntelEncodeCommands (the Gen9 forms, with their tuning tables: the
// document does not give the cost and threshold tables, Media 4.1 "tuning data ... not reproduced"); avc_vdenc_job() takes their output and
// sends MFX_PIPE_BUF_ADDR_STATE in the 65-dword form the Commands companion gives for Gen9 (the emitter writes the 68-dword form of a
// later generation), everything else as it is.
//
// The stream: Baseline profile (CAVLC, progressive), one slice per picture, I and P pictures with one reference (Gen9's VDENC_IMG_STATE
// knows I and P only: no B pictures, EncoderConfig::b_frames is ignored), the quantiser fixed from the quality (1 .. 100 -> QP 51 .. 15),
// a keyframe (IDR with SPS and PPS) every keyframe_interval pictures, the level the smallest one whose frame size and macroblock rate
// (H.264 Table A-1) take the picture. Up to 4096 x 4096. Nothing is held back: each submit() gives one packet.
//
// A picture that fails on the engine (refused, timed out, lost to a reset, suspended, out of memory, a byte count beyond the bitstream
// buffer) is refused (Invalid) and counted; the next picture is an IDR picture, so the stream never refers to a lost reconstruction.
// While a timed-out picture is still on the engine nothing of the session's memory is touched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelAvcHeaders.hpp"
#include "Hardware/VideoCodec/Intel/IntelEncodeCommands.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_skl {

// Commands companion: MFX_PIPE_BUF_ADDR_STATE of Gen9 is 65 dwords.
inline constexpr uint32_t kGen9MfxPipeBufAddrDwords = 65;
inline constexpr uint32_t kAvcEncodeMaxSide = 4096;

// Media 3.1: the parts whose VDEnc works per slice (Kaby Lake and Gemini Lake in the document; Coffee Lake and Comet Lake are Kaby Lake
// derivatives): a picture whose slice header is the only inserted header gets one zero byte first.
bool avc_encode_zero_byte(const IntelSklIdentity& identity);
// quality 1 .. 100 (clamped) -> the slice quantiser 51 .. 15.
uint32_t avc_encode_qp(uint32_t quality);
// H.264 Table A-1: the smallest level_idc whose MaxFS and MaxMBPS take `width_mbs` x `height_mbs` macroblocks at `fps` (rounded up) and
// whose frame width and height stay within sqrt(8 * MaxFS) macroblocks; 0 when none does.
uint32_t avc_encode_level(uint32_t width_mbs, uint32_t height_mbs, uint32_t fps);

// One picture's job as the Gen9 engine takes it: `picture` (emit_avc_vdenc_picture's output, MI_FLUSH_DW in front) copied command by
// command into `out` with MFX_PIPE_BUF_ADDR_STATE cut to its 65-dword Gen9 form (the dwords beyond it must be zero: they are the
// slice-size stream-out of a later generation), then `slice`. `*dwords` the count. False when a command runs past its input, a dropped
// dword is not zero, or `out` is too small (nothing written past it).
[[nodiscard]] bool avc_vdenc_job(ArrayView<const uint32_t> picture, ArrayView<const uint32_t> slice, ArrayView<uint32_t> out, uint64_t* dwords);

class IntelSklAvcEncoder final : public IVideoEncoder, private ISklVideoSessionOwner {
 public:
  static constexpr uint32_t kPictureDwords = 1024;   // the picture state (about 520 dwords) with room to spare
  static constexpr uint32_t kSliceDwords = 256;      // reference list, slice state, the headers (under 100 bytes), walker, flush
  static constexpr uint64_t kMinBitstreamBytes = 64 * 1024;

  IntelSklAvcEncoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const EncoderConfig& config,
                     const IntelSklIdentity& identity);
  ~IntelSklAvcEncoder();
  IntelSklAvcEncoder(const IntelSklAvcEncoder&) = delete;
  IntelSklAvcEncoder& operator=(const IntelSklAvcEncoder&) = delete;

  // Registers with the device. False for a configuration the engine does not take (not H.264, 16 .. 4096 samples a side, an input
  // other than I420, NV12 or BGRA, no level fits), when the device is not open or memory runs out.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}
  VideoCodecStatistics statistics() const override { return stats_; }

  uint32_t quantiser() const { return qp_; }
  uint32_t level_idc() const { return stream_.level_idc; }
  uint64_t pictures_encoded() const { return encoded_; }
  uint64_t pictures_failed() const { return failed_; }
  const SklDecodeStatus& last_status() const { return last_status_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  // ISklVideoSessionOwner
  void release_engine() override;

  // With the lease held.
  [[nodiscard]] bool buffers(IntelSklGt& gt);
  [[nodiscard]] bool engine_picture(IntelSklGt& gt, bool idr, int64_t pts);
  [[nodiscard]] bool build(bool idr, ArrayView<uint32_t> space, uint64_t* dwords);

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  EncoderConfig config_;
  bool zero_byte_ = false;
  SklVideoSession session_;
  bool prepared_ = false;
  uint32_t width_mbs_ = 0, height_mbs_ = 0, qp_ = 24;
  uint64_t bitstream_bytes_ = 0;
  intel_enc::AvcEncodeLayout layout_;
  intel_enc::AvcStreamHeaders stream_;
  // The engine's memory: the tiled source, the reconstructions and their 4x copies (two each: the one written and the reference), the
  // row stores and statistics, the bitstream the PAK writes.
  IntelSklClientBuffer source_, recon_[2], ds4_[2], vdenc_rows_, vdenc_stats_, pak_stats_, intra_rows_, deblock_rows_, mpc_rows_, bitstream_;
  VideoFrameBuffer yuv_;
  ByteBuffer headers_, out_;
  uint32_t picture_[kPictureDwords] = {};
  uint32_t slice_[kSliceDwords] = {};
  // The group: the reconstruction slot of the last picture (the next P picture's reference), its frame_num, the IDR picture id.
  uint32_t anchor_slot_ = 0, frame_num_ = 0, idr_id_ = 0, gop_position_ = 0;
  bool force_idr_ = true;
  bool queued_ = false, queued_key_ = false;
  int64_t queued_pts_ = 0;
  uint64_t encoded_ = 0, failed_ = 0;
  SklDecodeStatus last_status_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
