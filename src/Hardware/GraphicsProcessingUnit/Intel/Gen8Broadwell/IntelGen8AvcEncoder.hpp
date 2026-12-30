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

// H.264 encode on a Gen8 video engine (docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.4, 13.5): an IVideoEncoder session of
// IntelGen8VideoDevice.
//
// For each picture this class
//   1. converts it to I420 (ColorConvert) and writes it as limited-range NV12 into a Y-tiled source surface in the GGTT (13.1 rule 4);
//   2. makes the motion search and mode decisions on the CPU in place of the VME kernels (IntelGen8AvcEncodeDecide), on the samples
//      of that surface and, for a P picture, on the reconstruction of the previous picture read back from its surface;
//   3. writes each macroblock's vectors into the motion vector object and its MFC_AVC_PAK_OBJECT into the slice batch, with the
//      headers in front as MFX_PAK_INSERT_OBJECT (an IDR picture: the sequence and picture parameter sets, which carry their
//      emulation prevention bytes; every picture: its slice header, whose emulation prevention the PAK inserts behind the start code
//      and NAL header) and the tail behind (13.4 step 6);
//   4. runs the picture batch of 13.4 steps 1 to 6 (gen8_mfc_avc_picture) with the AVC encode status set of 13.5 on the session's
//      VCS context, and reads MFC_BITSTREAM_BYTECOUNT_FRAME back. A picture that does not fit the coded buffer is coded again by the
//      PAK alone with a higher QP (the rate control loop of 13.4: VideoRateControl with the buffer as the maximum frame size; the
//      decisions are kept, IMG_STATE says non-first pass), up to kRateControlMaxRetries times;
//   5. hands the coded buffer's bytes out as the access unit (Annex B, four-byte start codes).
//
// The stream (IntelAvcHeaders): Constrained Baseline, CAVLC, one slice per picture, pic_order_cnt_type 2, one reference frame, I and
// P pictures in display order, every picture a reference. Intra macroblocks are Intra16x16, inter ones P_L0_16x16 with quarter-sample
// vectors (the PAK codes P_Skip where the vector and residual allow). The QP comes from EncoderConfig::quality (1 to 100 to QP 51 to
// 15, 75 is 24); a keyframe is an IDR picture with the parameter sets in front, every keyframe_interval pictures (0 or 1: every
// picture). b_frames is not taken (no B pictures: the CPU decisions here have no bidirectional search). A picture that fails on the
// engine (memory, a hang, the device suspended or gone, a picture too big at QP 51) gives no packet, is counted in
// statistics().errors and makes the next picture an IDR picture, since its reconstruction is not there to predict from.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcEncodeDecide.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelAvcHeaders.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/VideoRateControl.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen8 {

// QP 51 to 15 over quality 1 to 100 (75 gives 24), as the other Intel encoders of this repository.
[[nodiscard]] uint32_t gen8_avc_encode_qp(uint32_t quality);
// The level_idc of the stream: 40 (as the other Intel encoders here), or the lowest level above it whose maximum frame size (H.264
// Table A-1 MaxFS, with A.3.1's limit of sqrt(8 x MaxFS) macroblocks a side) holds the picture: 42, 50, 51 or 60.
[[nodiscard]] uint32_t gen8_avc_encode_level(uint32_t width_mbs, uint32_t height_mbs);

class IntelGen8AvcEncoder final : public IVideoEncoder, private IGen8VideoSession {
 public:
  static constexpr uint32_t kMinSize = 16;
  static constexpr uint64_t kMvBlockBytes = kGen8AvcMvBlockDwords * 4;   // per macroblock in the motion vector object
  static constexpr uint64_t kCodedSlack = 64 * 1024;                      // headers and the worst macroblocks past 384 bytes each
  static constexpr uint32_t kLog2MaxFrameNum = 8;

  IntelGen8AvcEncoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const EncoderConfig& config);
  ~IntelGen8AvcEncoder();
  IntelGen8AvcEncoder(const IntelGen8AvcEncoder&) = delete;
  IntelGen8AvcEncoder& operator=(const IntelGen8AvcEncoder&) = delete;

  // Joins the device (an engine is picked) and allocates the CPU's buffers. False for another codec, an input format other than
  // I420, NV12 or BGRA, a size outside 16 to 4096 samples a side, a device that is not open, or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}   // nothing is held back
  VideoCodecStatistics statistics() const override { return stats_; }

  // For tests and the Properties window.
  uint64_t pictures_encoded() const { return encoded_; }
  uint64_t pictures_failed() const { return failed_; }
  uint64_t repaks() const { return repaks_; }           // PAK passes after the first
  uint32_t last_qp() const { return last_qp_; }
  uint64_t coded_buffer_bytes() const { return coded_bytes_; }
  Gen8Engine engine() const { return core_.engine(); }

 private:
  struct Picture {
    bool idr = false;
    uint32_t frame_num = 0, idr_pic_id = 0, poc = 0;
  };
  // IGen8VideoSession (engine lock held)
  void release_engine() override;
  void release_buffers();

  [[nodiscard]] MemStatus open_buffers(IntelGen8Gt& gt);
  [[nodiscard]] MemStatus encode_locked(IntelGen8Gt& gt, const Picture& picture);
  [[nodiscard]] MemStatus run_pass(IntelGen8Gt& gt, const Picture& picture, uint32_t qp, bool first_pass, uint64_t* bytes);
  [[nodiscard]] MemStatus build_slice_batch(IntelGen8Gt& gt, const Picture& picture, const Gen8AvcPicture& p, uint32_t qp);
  Gen8AvcEncPlanes planes(List<uint8_t>& storage) const;

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  EncoderConfig config_;
  Gen8VideoEngineSession core_;
  VideoFrameBuffer yuv_;
  intel_enc::AvcStreamHeaders stream_;
  RateControlConfig rate_;
  RateControlState rate_state_;
  uint32_t width_mbs_ = 0, height_mbs_ = 0;
  intel_mfx::Nv12TiledLayout layout_;
  uint64_t coded_bytes_ = 0;

  // Engine memory (released by release_engine).
  bool buffers_open_ = false;
  Gen8GgttBuffer input_, recon_[2], direct_[2], mv_, coded_, slices_;
  Gen8GgttBuffer intra_row_, deblocking_row_, bsd_mpc_row_, mpr_row_, mb_status_;

  // CPU memory.
  List<uint8_t> source_, reference_;          // the source surface's and the reference's samples, coded size, I420
  List<Gen8AvcMbDecision> decisions_;
  List<MotionBlockResult> motion_;
  List<Gen8AvcPakMacroblock> macroblocks_;
  ByteBuffer headers_;
  ByteBuffer out_;

  bool prepared_ = false, queued_ = false, key_ = false, need_idr_ = true;
  int64_t pts_ = 0;
  uint32_t qp_ = 24, last_qp_ = 0;
  uint32_t frame_num_ = 0, idr_pic_id_ = 0, gop_position_ = 0, poc_ = 0;
  uint32_t reference_slot_ = 0;               // recon_ holding the last picture's reconstruction
  uint64_t pictures_ = 0, encoded_ = 0, failed_ = 0, repaks_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen8
