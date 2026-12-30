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

// An H.264 / AVC encoding session on Ivy Bridge, Bay Trail and Haswell (status file I3; Video companion section 7): motion estimation
// on the render engine, packing on the video (BSD) engine.
//
// Per picture:
//  1. the picture is converted to limited-range 4:2:0 (BT.601), its edges repeated out to whole macroblocks, and tiled into the
//     session's NV12 source surface (Y-tiled, rules 4 and 5);
//  2. step 1: the VME batch (IntelGen7Vme) runs on the render ring in the session's own render context (an image of its own,
//     started from the golden image, and the privileged start-up batch of section 11 before each run); its records become the
//     PAK objects (vme_macroblock: the intra modes, or for a P picture the vectors and the intra / inter choice);
//  3. steps 2 to 4: the picture batch and the slice batch (IntelGen7Mfc) with the packed SPS and PPS (keyframes) and slice header
//     (IntelGen7AvcHeaders) run on the video ring; the engine codes the slice into the coded buffer and writes the reconstructed
//     picture, which the next P picture refers to; the coded size is found by the end marker;
//  4. step 5: when the coded picture does not fit its buffer (no end marker: the size violates the buffer the session gives the
//     engine), steps 2 to 4 are repeated for the same frame with a QP kQpStep higher and AVC_IMG_STATE's non-first-pass bit, up to
//     QP 51. The VME results are kept: only the macroblocks' QP changes.
//
// The stream: Main profile, CAVLC, one slice per picture, I (IDR) and P pictures with one reference (the previous picture), sliding
// window marking, picture order count type 0, the quantiser fixed from EncoderConfig::quality (CQP: 1 .. 100 gives QP 51 .. 15).
// A keyframe is an IDR picture preceded by the parameter sets; `keyframe_interval` pictures make a group (0 or 1: every picture is a
// keyframe). B pictures are not coded (the VME kernels search list 0 only): `b_frames` is ignored, as EncoderConfig allows. Nothing is
// held back: every accepted picture gives one packet.
//
// Sizes: even widths and heights, 16 to 4096 wide and up to 4080 high (AVC_SLICE_STATE's next-slice row field holds 255 rows); other
// sizes are refused at prepare() (the system's software encoder serves them). Inputs: Bgra8888, I420, Nv12 and P010.
//
// A picture the engines could not code (a hung batch, a suspended engine, a batch that could not be built, QP 51 still too big) is
// counted in statistics().errors and submit() returns Invalid; the next picture is an IDR picture (its reference is not known).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcHeaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vme.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_gen7 {

namespace avc_encoder {
inline constexpr uint32_t kProfileIdc = 77;             // Main
inline constexpr uint32_t kLog2MaxFrameNum = 8;
inline constexpr uint32_t kLog2MaxPocLsb = 8;           // the order count is 2 x the picture's place in its group
inline constexpr uint32_t kMaxRows = 255;               // AVC_SLICE_STATE's next-slice row of the last slice
inline constexpr uint32_t kMinDimension = 16;
inline constexpr uint32_t kQpStep = 6;                  // step 5: the QP rise of each further pass
inline constexpr uint32_t kMaxQp = 51;
inline constexpr uint32_t kPictureBatchBytes = 4096;
inline constexpr uint32_t kVmeBatchBytes = 4096;
inline constexpr uint32_t kHeaderBytes = 3 * kAvcPackedHeaderMaxBytes;
inline constexpr uint64_t kCodedSlackBytes = 64u << 10; // the coded buffer: the raw 4:2:0 picture and this
}  // namespace avc_encoder

// quality 1 .. 100 -> QP 51 .. 15 (75 is 24)
constexpr uint32_t avc_encoder_qp(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1 : (quality > 100 ? 100 : quality);
  return 51u - q * 36u / 100u;
}
// H.264 Table A-1: the lowest level whose frame size (MaxFS, macroblocks) takes the picture: 3.0 (1620), 3.1 (3600), 3.2 (5120),
// 4.0 (8192), 5.0 (22080), 5.1 (36864), else 5.2.
constexpr uint32_t avc_encoder_level(uint32_t macroblocks) {
  return macroblocks <= 1620 ? 30u : macroblocks <= 3600 ? 31u : macroblocks <= 5120 ? 32u : macroblocks <= 8192 ? 40u : macroblocks <= 22080 ? 50u
         : macroblocks <= 36864 ? 51u : 52u;
}

class IntelGen7AvcEncoder final : public IVideoEncoder {
 public:
  // `engine` is shared with the device and the other sessions (a session may outlive the device: the engine is then not usable).
  IntelGen7AvcEncoder(allocators::IAllocator& allocator, const SharedPointer<IntelGen7VideoEngine>& engine, const EncoderConfig& config);
  ~IntelGen7AvcEncoder();
  IntelGen7AvcEncoder(const IntelGen7AvcEncoder&) = delete;
  IntelGen7AvcEncoder& operator=(const IntelGen7AvcEncoder&) = delete;

  // Checks the configuration, builds the VME kernels, allocates the surfaces, scratch buffers and batches and the render context.
  // False (last_failure() says why, Refused for a configuration the session does not take) leaves nothing allocated.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}
  VideoCodecStatistics statistics() const override { return stats_; }

  // For tests and the log.
  uint32_t quantiser() const { return qp_; }
  uint32_t last_qp() const { return last_qp_; }        // the QP of the last coded picture (higher than quantiser() after step 5)
  uint32_t last_passes() const { return last_passes_; }
  uint64_t pictures_encoded() const { return encoded_; }
  uint64_t render_jobs() const { return render_jobs_; }
  Gen7VideoFailure last_failure() const { return last_failure_; }
  const Gen7Nv12Layout& layout() const { return layout_; }

 private:
  [[nodiscard]] bool allocate_buffers();
  void release_buffers();
  [[nodiscard]] bool load_picture(const VideoFrame& frame);
  [[nodiscard]] Gen7VideoFailure motion_estimation(bool inter);
  [[nodiscard]] Gen7VideoFailure pack(bool idr, uint32_t qp, bool non_first_pass, MfcCodedStatus* coded, uint32_t* size);
  [[nodiscard]] Gen7VideoFailure encode(bool idr, int64_t pts);

  allocators::IAllocator& allocator_;
  SharedPointer<IntelGen7VideoEngine> owner_;
  IntelGen7VideoEngine& engine_;
  EncoderConfig config_;
  bool prepared_ = false;
  uint32_t width_mbs_ = 0, height_mbs_ = 0;
  uint32_t qp_ = 24, last_qp_ = 0, last_passes_ = 0;
  AvcEncodeSequence sequence_;
  Gen7Nv12Layout layout_;
  IntelGen7VmeKernels kernels_;
  Gen7VideoRenderContext render_;
  Gen7ContextHangState render_hang_, video_hang_;
  // The source, the two reconstructed pictures (the current one and the reference) and their direct MV buffers.
  Gen7VideoBuffer source_, recon_[2], direct_mv_[2];
  Gen7VideoBuffer intra_row_, deblocking_row_, bsd_mpc_, mb_status_;
  Gen7VideoBuffer vme_output_, vme_state_, vme_kernels_, vme_objects_, vme_batch_;
  Gen7VideoBuffer picture_batch_, slice_batch_, coded_;
  uint64_t coded_bytes_ = 0;
  VideoFrameBuffer converted_;          // the input as I420, the picture's size
  ByteBuffer planes_;                   // the padded, limited-range Y, U and V planes (whole macroblocks)
  ByteBuffer headers_;                  // SPS, PPS and slice header
  List<AvcPakMacroblock> macroblocks_;
  ByteBuffer packet_;
  bool has_packet_ = false, packet_key_ = false;
  int64_t packet_pts_ = 0;
  uint32_t current_ = 0;                // the reconstruction slot of the next picture (the other one is its reference)
  bool have_reference_ = false;
  uint32_t group_position_ = 0, frame_num_ = 0, idr_id_ = 0;
  uint64_t encoded_ = 0, render_jobs_ = 0;
  Gen7VideoFailure last_failure_ = Gen7VideoFailure::None;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen7
