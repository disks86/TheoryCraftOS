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

// VP9 decoding on NVDEC (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.4, the C5B0 VP9 methods, nvdec_vp9_pic_s and the entropy structures of 5).
//
// The CPU decoder (Vp9Decoder) reads every uncompressed header, keeps the eight reference slots and the output order, and hands each frame (hidden ones
// included) through its offload interface. This class does the rest of the host's work and gives the frame to the engine:
//
//   - the probabilities: the four saved frame contexts (reset as VP9 8.4.1 says for intra and error-resilient frames), the compressed header applied to
//     the frame's context (NvTegraVp9Probs.hpp), nvdec_vp9EntropyProbs_t in VP9_SET_PROB_TAB_BUF_OFFSET; after the job the engine's
//     nvdec_vp9EntropyCounts_t (VP9_SET_CTX_COUNTER_BUF_OFFSET) adapts them, and refresh_frame_context saves them;
//   - nvdec_vp9_pic_s: sizes and strides of the frame and its three references, the frame type and the previous frame's, the quantizer, loop
//     filter (with the reference and mode deltas the stream carries), segmentation and tile parameters, and the compressed header's results;
//   - the tile data (the frame behind its two headers) in SET_IN_BUF_BASE_OFFSET with its tile sizes in VP9_SET_TILE_SIZE_BUF_OFFSET;
//   - the segmentation map of the previous frame (SEGMENT_READ) and of this one (SEGMENT_WRITE), and the co-located motion vectors of the previous frame
//     (COL_MVREAD) and of this one (COL_MVWRITE), each pair swapped after the frame as the VP9 decoding process says;
//   - the surfaces by VP9_FRAME_SFC_ID: SET_PICTURE_LUMA/CHROMA_OFFSET0-2 the last, golden and alt-ref references, 3 the frame itself.
//
// The engine writes pitch linear NV12 into the frame's surface, which is read back into the CPU decoder's picture (so the pictures come out, cropped and
// converted, like any other, and a show_existing_frame needs nothing from the engine). A surface per picture the slots hold (at most nine with the
// frame being decoded) is kept with its own size, so a frame may predict from references of another size (reference scaling). 8-bit 4:2:0 streams
// (profile 0) up to 4096 x 4096 are given to the engine; anything else is decoded by the CPU, the whole stream.
//
// The buffers whose layout the document does not give (the tile sizes, the segmentation maps, the motion vectors, the filter buffer) are sized and
// filled as the status file says (E10c); they are what a real engine would need checking first.
//
// Concurrency: as NvTegraMpeg2Decoder (one thread per decoder; the link serializes the engine; a device shut down under a live decoder makes it refuse
// every packet).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVp9Probs.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Vp9.hpp"
#include "Hardware/VideoCodec/Software/Vp9Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::nv_tegra {

// A picture surface of the engine and the frame it holds.
struct NvTegraVp9SurfaceInfo {
  uint32_t width = 0, height = 0;   // the frame, as coded
  NvTegraNvdecSurface layout;
};

// Everything nvdec_vp9_picture_setup() is given about one frame.
struct NvTegraVp9Picture {
  const vp9::OffloadFrame* frame = nullptr;
  NvTegraVp9Compressed compressed;
  NvTegraVp9LoopFilterDeltas deltas;
  bool prev_key = false, prev_show = false, resolution_change = false;
  NvTegraVp9SurfaceInfo current, ref[3];   // the references by VP9_FRAME_SFC_ID (last, golden, alt-ref)
  uint32_t stream_bytes = 0;
  uint32_t filter_above_offset = 0;        // Vp9FltAboveOffset: inside the filter buffer
};

// nvdec_vp9_pic_s for `picture` (zeroed first). False when `out` is smaller than the structure or a value does not fit its field.
[[nodiscard]] bool nvdec_vp9_picture_setup(const NvTegraVp9Picture& picture, ByteView out);

// The sizes of the buffers whose layout is the unit's choice (status file E10c), for a frame of `width` x `height`.
struct NvTegraVp9BufferSizes {
  uint64_t segment_map = 0;   // one byte per 8 x 8 block of the frame rounded to 64 x 64
  uint64_t motion = 0;        // 16 bytes per 8 x 8 block
  uint64_t filter = 0;        // 16 KiB per 64-pixel column
  uint64_t filter_above = 0;  // where Vp9FltAboveOffset points: the second half
};
[[nodiscard]] NvTegraVp9BufferSizes nvdec_vp9_buffer_sizes(uint32_t width, uint32_t height);

class NvTegraVp9Decoder final : public IVideoDecoder, private vp9::IOffload {
 public:
  static constexpr uint32_t kSurfaces = 10;   // eight slots, the frame being decoded, one spare

  NvTegraVp9Decoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config);
  ~NvTegraVp9Decoder() = default;
  NvTegraVp9Decoder(const NvTegraVp9Decoder&) = delete;
  NvTegraVp9Decoder& operator=(const NvTegraVp9Decoder&) = delete;

  // The session's hardware. False (and the decoder must not be used) when the configuration is not VP9 or the engine, a channel, a syncpoint or memory
  // is not to be had; error() says which.
  [[nodiscard]] bool prepare();
  NvTegraNvdecSession::Error error() const { return error_; }

  VideoCodec codec() const override { return VideoCodec::Vp9; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  const NvTegraVideoStatistics& engine_statistics() const { return engine_stats_; }
  const NvTegraNvdecStatus& last_status() const { return last_status_; }

 private:
  // vp9::IOffload
  bool accepts(const vp9::FrameHeaderInfo& info, int ss_x, int ss_y) override;
  bool decode_frame(const vp9::OffloadFrame& frame) override;

  // (inside the session's Use)
  bool run_frame(const vp9::OffloadFrame& frame);
  [[nodiscard]] bool buffer(NvTegraBuffer*& buffer, uint32_t index, uint64_t bytes);
  [[nodiscard]] int pick_surface(const NvTegraNvdecSurface& layout);
  void read_back(const vp9::OffloadFrame& frame, const NvTegraBuffer& surface, const NvTegraNvdecSurface& layout);
  void forget_stream();
  void finish_frame(const vp9::OffloadFrame& frame, int surface);

  DecoderConfig config_;
  Vp9Decoder cpu_;
  NvTegraNvdecSession session_;
  NvTegraNvdecSession::Error error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;

  // The engine's surfaces and which picture each reference slot holds (-1: none the engine decoded). Every buffer is the session's (its buffers 0 to
  // kSurfaces - 1 the surfaces, then those of kBuffer*), so a device shut down under the decoder frees them; the pointers are used only inside a Use.
  NvTegraBuffer* surfaces_[kSurfaces] = {};
  NvTegraVp9SurfaceInfo surface_info_[kSurfaces];
  int ref_surface_[vp9::REF_FRAMES] = {-1, -1, -1, -1, -1, -1, -1, -1};
  // The per-frame buffers; the maps and motion vectors are pairs (this frame's, the previous frame's).
  static constexpr uint32_t kBufferProbabilities = kSurfaces, kBufferCounts = kSurfaces + 1, kBufferTiles = kSurfaces + 2, kBufferFilter = kSurfaces + 3,
                            kBufferSegment = kSurfaces + 4, kBufferMotion = kSurfaces + 6;
  static_assert(kBufferMotion + 2 <= NvTegraNvdecSession::kMaxBuffers);
  NvTegraBuffer* probabilities_ = nullptr;
  NvTegraBuffer* counts_ = nullptr;
  NvTegraBuffer* tiles_ = nullptr;
  NvTegraBuffer* filter_ = nullptr;
  NvTegraBuffer* segment_[2] = {};
  NvTegraBuffer* motion_[2] = {};
  uint32_t segment_write_ = 0, motion_write_ = 0;
  uint32_t buffer_width_ = 0, buffer_height_ = 0;   // the frame size the maps and motion vectors are for

  // The probabilities: the saved contexts (initialized: a key frame or a resetting intra frame set them up) and the frame's.
  vp9::FrameContext contexts_[vp9::FRAME_CONTEXTS] = {};
  vp9::FrameContext fc_ = {};
  vp9::FrameCounts frame_counts_ = {};
  NvTegraVp9Tile tiles_found_[kNvVp9MaxTiles];
  NvTegraVp9LoopFilterDeltas deltas_;
  // The frame before: what the engine's flags for this one depend on.
  bool have_last_ = false, last_key_ = false, last_show_ = false;
  uint32_t last_width_ = 0, last_height_ = 0;

  uint32_t picture_index_ = 0;
  NvTegraNvdecStatus last_status_;
  NvTegraVideoStatistics engine_stats_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::nv_tegra
