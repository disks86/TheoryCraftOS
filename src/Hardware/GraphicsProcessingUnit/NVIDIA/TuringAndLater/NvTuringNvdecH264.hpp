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

// An H.264 decoding session on NVDEC (docs/Hardware/Nvidia/TuringAndLater.md 13.2 and 13.3, status file item I6), an IVideoDecoder.
//
// Packets are access units (Annex B, or length-prefixed after an avcC record). The stream's syntax is read by the CPU (the parser the
// CPU decoder uses, H264StreamParser), and the decoded picture buffer rules (order counts, reference marking, frame_num gaps, output
// order) are those of the CPU decoder (h264::Dpb), so the engine only decodes slices: for every picture the session fills the
// 13.3 picture structure with the SPS, PPS and slice header fields, the field order counts and the references, writes the slices behind
// start codes with their offset table, and pushes the 13.3 step 5 method group with the completion semaphore (13.2) after EXECUTE. The
// engine reads the references' samples from the picture slots the session gave them and writes the picture into the current one.
//
// Picture slots and surfaces. The engine has 17 picture slots (16 references and the current picture). The decoded picture buffer works
// on 18 entries (h264::kMaxPictures: one more waits to be received); a picture holds one of the 17 surfaces only while it is a
// reference or being decoded, which never exceeds 17 (max_num_ref_frames <= 16), and its samples are copied to the CPU as soon as it is
// decoded. Surfaces are NV12 in block linear layout with the video block height (9.8 step 4, y_log2 = 1), luma and chroma one plane each
// in one block of memory; the CPU reads them back through the 9.8 GOB arrangement (nv_turing_untile) into the cropped frame.
//
// Decisions where 13.3 is silent (status file, Open gaps): the current picture's first field is among the references of its second
// field (as a Vulkan or NVCUVID client gives it); a field picture's missing field order count is the present one (NVK); the scaling
// lists are written in raster order (NVK always writes the flat lists, so no driver shows the order); a "non-existing" frame of a
// frame_num gap gets a surface holding a copy of the reference decoded before it (what the CPU decoder conceals with) and not_existing
// set in its DPB entry.
//
// Failures. A picture the engine reports errors for (nvdec_status_s) is output as written, with errors counted (error concealment is on).
// A picture the engine did not finish (timeout, the channel killed by RC, the engine stopped or restarted since the session mapped its
// memory) is shown mid-grey, as the CPU decoder shows what it cannot decode, and the session is broken: every later packet is Invalid
// (the engine's references are lost; the caller starts a new session or falls back to the CPU).
//
// Threading: one session is used by one thread at a time; sessions on the same engine may run on different threads (the engine
// serializes them). The session must be destroyed before the engine object.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_turing {

// The picture size the session takes (DecoderConfig and the stream): the CPU parser's limit (h264::kMaxMbs, 4096 x 2304 in area) and
// 4096 in either direction. The engine's own limit is not in the document (status file).
inline constexpr uint32_t kNvTuringNvdecMaxDimension = 4096;
// How long one picture may take before the session gives the engine up.
inline constexpr uint64_t kNvTuringNvdecTimeoutUs = 2'000'000;

class NvTuringNvdecH264Decoder final : public IVideoDecoder {
 public:
  NvTuringNvdecH264Decoder(allocators::IAllocator& allocator, INvTuringVideoEngine& engine, const nv_memfifo::NvMemFifoChip& push_chip,
                           const DecoderConfig& config);
  ~NvTuringNvdecH264Decoder();
  NvTuringNvdecH264Decoder(const NvTuringNvdecH264Decoder&) = delete;
  NvTuringNvdecH264Decoder& operator=(const NvTuringNvdecH264Decoder&) = delete;

  // Checks the configuration and reads the avcC record; with a usable sequence parameter set in it the session's buffers are made
  // right away (so a stream the engine cannot take is refused here and the caller can fall back to the CPU). False when refused.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override { return stats_; }

  // Diagnostics: what the engine reported for the last picture, and whether the session gave the engine up.
  const NvTuringNvdecStatus& last_status() const { return status_; }
  bool broken() const { return broken_; }
  uint32_t pictures_decoded() const { return frame_counter_; }

 private:
  struct Plane {
    uint64_t offset = 0;      // in the surface block
    uint64_t pitch = 0;
    uint32_t rows = 0;        // padded to the block height
    uint64_t bytes = 0;
  };

  [[nodiscard]] bool configure_stream(const h264::Sps& sps);
  void release_buffers();
  [[nodiscard]] bool ensure_frame(int slot);
  [[nodiscard]] int surface_for(const h264::PictureInfo& picture);
  static bool prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);
  [[nodiscard]] bool gather_bitstream(ConstByteView packet, ArrayView<const H264Slice> slices, uint32_t* slice_count);
  [[nodiscard]] bool fill_picture(const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& header, const h264::PictureInfo& cur,
                                  int current_surface, uint32_t slice_count);
  [[nodiscard]] bool run_picture();
  [[nodiscard]] bool same_sequence(const h264::Sps& sps) const;
  void read_back(const h264::PictureInfo& picture, int surface);
  void paint_grey(int slot);
  bool decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] bool all_mapped() const;

  allocators::IAllocator& allocator_;
  INvTuringVideoEngine& engine_;
  nv_memfifo::NvMemFifoChip push_chip_;
  DecoderConfig config_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  UniquePointer<VideoFrameBuffer> frames_[h264::kMaxPictures];   // decoded pictures, NV12, cropped to what is shown
  int8_t surface_of_[h264::kMaxPictures];                         // the surface a picture holds, -1 none
  int8_t owner_[kNvTuringH264Slots];                              // the picture holding a surface, -1 none
  NvTuringVideoMemory surfaces_[kNvTuringH264Slots];
  NvTuringVideoMemory setup_, slice_table_, bitstream_, coloc_, history_, mbhist_, status_buffer_, semaphore_;
  NvTuringH264SessionSizes sizes_;
  Plane luma_, chroma_;
  uint32_t gob_height_log2_ = 1;
  uint64_t surface_bytes_ = 0;
  uint32_t video_class_ = 0;

  const h264::Sps* sps_ = nullptr;
  int mb_w_ = 0, mb_h_ = 0;
  bool frame_mbs_only_ = true;
  uint32_t map_units_ = 0;
  uint32_t max_refs_ = 1;
  bool monochrome_ = false;
  uint32_t crop_x_ = 0, crop_y_ = 0, shown_w_ = 0, shown_h_ = 0;
  bool configured_ = false;
  bool broken_ = false;
  bool waiting_for_idr_ = true;

  NvTuringH264Reference references_[kNvTuringH264DpbEntries];
  List<uint32_t> starts_;
  uint32_t words_[512];
  uint32_t frame_counter_ = 0;
  uint32_t payload_ = 0;
  NvTuringNvdecStatus status_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::nv_turing
