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

// An H.264 / AVC decoding session on the video (BSD) engine of Ivy Bridge, Bay Trail and Haswell (status file I2; Video companion
// sections 1 to 3). The stream's syntax is read by the same parser the CPU decoder uses (H264StreamParser), and the same decoded
// picture buffer (h264::Dpb) decides order counts, reference marking, the reference lists of every slice, the "non-existing" frames
// of a gap in frame_num and the display order; for every picture the batch of section 3 is built with build_avc_decode()
// (IntelGen7Mfx) and run on the engine:
//
//  - every DPB slot owns its NV12 surface (Y-tiled, rules 4 and 5) and its direct MV buffers (section 2: on Ivy Bridge and Bay Trail a
//    top-field and a bottom-field buffer, the bottom one used when the picture was decoded as fields or the sequence has
//    direct_8x8_inference off; on Haswell one buffer for both), kept with the surface while it is a reference;
//  - step 2: each reference keeps a frame-store slot (0 to 15) from the picture where it first is a reference until it leaves the DPB;
//  - the slices' bytes go into the bitstream buffer as the packet holds them (Annex B or length-prefixed), and each slice object points
//    at its NAL unit with the macroblock data's bit offset counted on the stored bytes;
//  - the reference lists become AVC_REF_IDX_STATE entries (frames for a frame or MBAFF picture, fields with their parity for a field
//    picture, the long-term bit from the marking of the field or frame named), the explicit weights AVC_WEIGHTOFFSET_STATE, the
//    scaling lists in force (after the fall-back rules) the QM states in raster order.
//
// Progressive, field (PAFF) and MBAFF pictures of 8-bit 4:2:0 and monochrome Baseline, Main and High streams up to 4096 x 4080 are
// taken (the slice state's 8-bit row fields stop at 255 macroblock rows); what the parser refuses (4:2:2, high bit depths, FMO, data
// partitioning, SP/SI) is refused here too. A picture the engine could not decode (a hung batch, a suspended engine, a batch that
// could not be built) is mid-grey, counted in statistics().errors, and keeps its place in the DPB, as the CPU decoder does with what it
// cannot decode. Nothing moves to the CPU in the middle of a stream: the CPU decoder would not have the reference pictures.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/H264Core.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_gen7 {

class IntelGen7AvcDecoder final : public IVideoDecoder {
 public:
  static constexpr uint64_t kBitstreamPadding = 64;   // zeros behind the packet (the engine reads ahead)
  static constexpr uint32_t kMaxRows = 255;           // AVC_SLICE_STATE's next-slice row of the last slice holds the row count
  static constexpr int kNoStore = -1;

  // `engine` is shared with the device and the other sessions (a session may outlive the device: the engine is then not usable).
  IntelGen7AvcDecoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config);
  ~IntelGen7AvcDecoder();
  IntelGen7AvcDecoder(const IntelGen7AvcDecoder&) = delete;
  IntelGen7AvcDecoder& operator=(const IntelGen7AvcDecoder&) = delete;

  // Reads the avcC record when one was given. False when it is bad or the engine is not usable.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the log.
  uint64_t pictures_decoded() const { return decoded_; }
  uint64_t pictures_failed() const { return failed_; }
  uint64_t non_existing_frames() const { return non_existing_; }
  Gen7VideoFailure last_failure() const { return last_failure_; }
  // The frame-store slot of DPB slot `slot` (kNoStore when it holds no reference).
  int frame_store_of(int slot) const { return slot >= 0 && slot < h264::kMaxPictures ? store_[slot] : kNoStore; }

 private:
  struct Slot {
    Gen7VideoBuffer surface, mv_top, mv_bottom;
  };
  // What the pictures of the current sequence are given out with (a copy: the parser overwrites a parameter set that is sent again).
  struct Geometry {
    uint32_t mb_w = 0, mb_h = 0;
    uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    bool monochrome = false, full_range = false, video_signal_type = false;
    uint8_t matrix_coefficients = 2;
  };

  [[nodiscard]] bool open_stream(const h264::Sps& sps);
  void release_buffers();
  [[nodiscard]] bool ensure_slot(int slot);
  [[nodiscard]] bool assign_stores(const h264::PictureInfo* cur, bool second_field);
  void decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] Gen7VideoFailure run_picture(ConstByteView packet, ArrayView<const H264Slice> group, const h264::Sps& sps,
                                             const h264::Pps& pps, const h264::PictureInfo& cur);
  void grey(int slot);
  void take_geometry(const h264::Sps& sps);
  static bool prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);

  SharedPointer<IntelGen7VideoEngine> owner_;
  IntelGen7VideoEngine& engine_;
  DecoderConfig config_;
  bool prepared_ = false;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  List<AvcSlice> job_slices_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  Slot slots_[h264::kMaxPictures];
  int8_t store_[h264::kMaxPictures];   // frame-store slot of each DPB slot, kNoStore
  uint16_t stores_used_ = 0;
  bool configured_ = false;
  bool waiting_for_idr_ = true;
  bool bottom_buffers_ = false;        // the surfaces have a bottom-field direct MV buffer
  bool direct_8x8_ = true;
  Geometry geometry_;
  Gen7Nv12Layout layout_;
  MfxScratchSizes sizes_;
  Gen7VideoBuffer intra_row_, deblocking_row_, bsd_mpc_, mpr_, bitstream_, batch_;
  Gen7ContextHangState hang_;
  Gen7VideoFailure last_failure_ = Gen7VideoFailure::None;
  uint64_t decoded_ = 0, failed_ = 0, non_existing_ = 0;
  VideoFrameBuffer coded_, out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen7
