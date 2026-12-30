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

// VP9 decoding on the HCP pipeline of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 1, 2, 2.4 and 5; the HCP
// commands of the Commands companion).
//
//  - The CPU decoder (Vp9Decoder) splits superframes, reads every uncompressed header (sizes, loop filter, quantizer and segmentation
//    parameters, the reference slots), keeps the eight reference slots and the output, and answers show_existing_frame itself. What it
//    hands over through its offload interface (vp9::IOffload) is each coded frame: those parameters and the frame's bytes.
//  - IntelSklVp9Decoder builds one job per frame in the order of 2.4: HCP_PIPE_MODE_SELECT (VP9, decode), HCP_SURFACE_STATE four times
//    (the destination, then LAST, GOLDEN and ALTREF, each with its own pitch so a reference of another size is scaled; a missing one
//    repeats the destination), HCP_PIPE_BUF_ADDR_STATE, HCP_IND_OBJ_BASE_ADDR_STATE, HCP_VP9_SEGMENT_STATE for each of the eight
//    segments (once, for segment 0, without segmentation), HCP_VP9_PIC_STATE, then one HCP_BSD_OBJECT for the compressed header and the
//    tiles (the engine parses both and finds the tiles itself). It runs on VCS0 (13: HCP is in VDBox 0 alone).
//  - The engine decodes into a Y-tiled surface (NV12, or P010 for 10-bit content) of the frame's own size; the eight reference slots
//    name such surfaces, so later frames predict from what the engine made. The surface is read back into the CPU decoder's picture.
//  - The probabilities (2.4): the four saved frame contexts are kept in host memory (intel_vp9::ProbabilityContexts, the existing
//    driver's): before each frame the 2048-byte buffer is built from the selected context with the reset rules 1 to 4, the engine
//    adapts it in place, and the context `refresh_frame_context` names takes it back before the next frame (only bytes 0-1666 after a
//    key or intra-only frame). The segment ID buffer is cleared on key, intra-only and error-resilient frames and on a size change; the
//    motion vectors of the frame before are used under the rule of 2.4.
//
// What goes to the engine: profile 0 (8-bit 4:2:0) on Broxton, Kaby Lake, Gemini Lake, Coffee Lake and Comet Lake; profile 2 (10-bit
// 4:2:0) on Kaby Lake, Gemini Lake, Coffee Lake and Comet Lake (13, Media 1); up to 4096 x 4096 (Media 1). Skylake has no VP9 decoding,
// and profiles 1 and 3, 12-bit and other chroma formats are decoded by the CPU decoder, whole streams at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Intel/IntelVp9Probs.hpp"
#include "Hardware/VideoCodec/Software/Vp9.hpp"
#include "Hardware/VideoCodec/Software/Vp9Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::intel_skl {

// Which VP9 profiles the part decodes (13, Media 1).
struct SklVp9Support {
  bool profile0 = false;   // 8-bit 4:2:0
  bool profile2 = false;   // 10-bit 4:2:0
};
SklVp9Support vp9_support(const IntelSklIdentity& identity);

// The scratch buffers of a frame (Media 2.4), in bytes: computed in 64-byte lines from the size in 64 x 64 superblocks, then multiplied by
// 64. `deep` (profile 2) doubles the deblocking buffers.
struct SklVp9BufferBytes {
  uint64_t deblocking_line = 0, deblocking_tile_line = 0, deblocking_tile_column = 0;
  uint64_t metadata_line = 0, metadata_tile_line = 0, metadata_tile_column = 0;
  uint64_t hvd_line = 0, hvd_tile = 0;
  uint64_t probability = 0, segment_id = 0;
  uint64_t motion_vector = 0;   // each of the current and the previous frame's
};
SklVp9BufferBytes vp9_scratch_bytes(uint32_t width, uint32_t height, bool deep);

// How a reference of `reference` samples is scaled to a frame of `frame` samples (HCP_VP9_PIC_STATE dwords 4-6): the ratio in 2.14 fixed
// point. False when the reference is outside the range VP9 allows (at most twice as large, at most sixteen times smaller).
[[nodiscard]] bool vp9_scale_factor(uint32_t reference, uint32_t frame, uint32_t* factor);

// What the frame before left that the flags of the next one depend on (2.4).
struct SklVp9LastFrame {
  bool valid = false;
  bool key = false, intra_only = false, shown = false;
  uint32_t width = 0, height = 0;
};

// The per-frame decisions of 2.4 and of the picture state, from the frame's header and the frame before.
struct SklVp9FrameFlags {
  bool use_previous_mvs = false;   // "use previous frame MVs" (dword 2 bit 10)
  bool clear_segment_ids = false;  // the segment ID buffer starts at zero
  bool segment_ids_in = false;     // Segment ID Stream-In Enable
  bool segment_ids_out = false;    // Segment ID Stream-Out Enable
  bool temporal_update = false;    // Segmentation Temporal Update (off for key and intra-only frames)
  bool adapt_probabilities = false;
  bool lossless = false;
  bool last_was_key = true;        // Last Frame Type 0 (before the first frame too)
};
SklVp9FrameFlags vp9_frame_flags(const vp9::OffloadFrame& frame, const SklVp9LastFrame& last);

// A Y-tiled NV12 (8-bit) or P010 (`deep`) surface of `layout` into the CPU decoder's 16-bit planes: each plane `width` x `height` samples
// (the crop sizes of the luma and the two chroma planes) at its stride in samples. False when a size does not fit the layout or a plane
// is too small.
[[nodiscard]] bool vp9_detile_to_samples(ConstByteView tiled, const intel_mfx::Nv12TiledLayout& layout, bool deep, const ArrayView<uint16_t> (&plane)[3],
                                         const uint32_t (&stride)[3], const int (&width)[3], const int (&height)[3]);

class IntelSklVp9Decoder final : public IVideoDecoder, private vp9::IOffload, private ISklVideoSessionOwner {
 public:
  static constexpr uint32_t kSlots = 8;                  // VP9's reference slots
  // The slots' surfaces, the frame being decoded and the grey stand-ins a frame may need for its three references.
  static constexpr uint32_t kSurfaces = kSlots + 1 + 3;
  static constexpr uint32_t kMaxSide = 4096;             // Media 1
  static constexpr uint32_t kMaxHeaderBytes = 0xFF;      // HCP_VP9_PIC_STATE: Uncompressed Header Length, 8 bits
  static constexpr uint32_t kMaxFirstPartition = 0xFFFF; // First Partition Size, 16 bits
  // MI_FLUSH_DW 5, pipe mode 6, four surface states of 3, buffer addresses 104, indirect object 14, eight segment states of 7, the
  // picture state 12, the bitstream object 3 = 212, with room to spare.
  static constexpr uint64_t kJobDwords = 256;

  IntelSklVp9Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config,
                     const SklHcpLayout& layout, const SklVp9Support& support);
  ~IntelSklVp9Decoder();
  IntelSklVp9Decoder(const IntelSklVp9Decoder&) = delete;
  IntelSklVp9Decoder& operator=(const IntelSklVp9Decoder&) = delete;

  // Registers with the device on VCS0. False when the device is not open or memory runs out.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vp9; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t frames_decoded() const { return decoded_; }   // on the engine
  uint64_t frames_failed() const { return failed_; }
  // References the engine did not hold (a slot whose frame failed or was never decoded here): given as a mid-grey picture.
  uint64_t grey_references() const { return grey_references_; }
  const SklDecodeStatus& last_status() const { return last_status_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  struct Surface {
    IntelSklClientBuffer picture;
    intel_mfx::Nv12TiledLayout layout;
    uint32_t width = 0, height = 0;   // the frame it holds, as coded
    bool deep = false;
    uint64_t generation = 0;          // the stream generation the contents belong to (0: none)
  };

  // vp9::IOffload
  bool accepts(const vp9::FrameHeaderInfo& info, int ss_x, int ss_y) override;
  bool decode_frame(const vp9::OffloadFrame& frame) override;
  // ISklVideoSessionOwner
  void release_engine() override;

  // With the lease held.
  [[nodiscard]] bool engine_frame(IntelSklGt& gt, const vp9::OffloadFrame& frame, int current);
  [[nodiscard]] bool shape(IntelSklGt& gt, Surface& s, uint32_t width, uint32_t height, bool deep);
  [[nodiscard]] int free_surface(const int (&taken)[3], int current) const;
  [[nodiscard]] int reference(IntelSklGt& gt, int slot, const vp9::OffloadFrame& frame, const int (&taken)[3], int current);
  void install(const vp9::OffloadFrame& frame, int current, bool decoded);
  void forget_stream();

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  DecoderConfig config_;
  SklHcpLayout layout_;
  SklVp9Support support_;
  SklVideoSession session_;
  Vp9Decoder cpu_;
  bool prepared_ = false;
  bool engine_stream_ = false;   // the current stream runs on the engine
  uint64_t generation_ = 1;
  Surface surfaces_[kSurfaces];
  int slot_[kSlots];             // the surface each reference slot holds (-1: none)
  IntelSklClientBuffer scratch_[8];   // deblocking line, tile line, tile column; metadata the same; HVD line and tile
  IntelSklClientBuffer probability_, segment_ids_, motion_[2];
  uint32_t current_motion_ = 0;
  uint32_t segment_width_ = 0, segment_height_ = 0;   // the frame size the segment IDs are of
  bool probabilities_valid_ = false;   // the probability buffer holds the last frame's adapted probabilities
  intel_vp9::ProbabilityContexts contexts_;
  SklVp9LastFrame last_;
  uint64_t decoded_ = 0, failed_ = 0, grey_references_ = 0;
  SklDecodeStatus last_status_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
