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

// HEVC decoding on the HCP pipeline of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 1, 2, 2.3 and 5; the HCP
// commands of the Commands companion and their structures in the Structures companion).
//
//  - The CPU decoder (H265Decoder) reads every parameter set and slice header, orders the pictures, derives the reference picture sets
//    and the final reference lists, keeps the output queue and checks the decoded picture hashes. What it hands over through its offload
//    interface (h265::IOffload) is each picture: its parameter sets, its slice segments (NAL unit and parsed header) and its references
//    as picture buffer slots.
//  - IntelSklHevcDecoder builds one job per picture in the order of 2.3: HCP_PIPE_MODE_SELECT, HCP_SURFACE_STATE, HCP_PIPE_BUF_ADDR_STATE,
//    HCP_IND_OBJ_BASE_ADDR_STATE, the HCP_QM_STATEs, HCP_PIC_STATE, HCP_TILE_STATE when tiles are on, then per slice segment
//    HCP_SLICE_STATE, HCP_REF_IDX_STATE (L0, and L1 for B), HCP_WEIGHTOFFSET_STATE when weighted (L0, and L1 for B) and HCP_BSD_OBJECT
//    (the long format: no HuC). It runs on VCS0, the only VDBox with HCP (13), and stores HCP_CABAC_STATUS and HCP_DEC_STATUS (Media 5).
//  - The engine decodes into a Y-tiled surface of its own per picture buffer slot of the CPU decoder (NV12, or P010 for 10-bit content),
//    which is also what later pictures predict from, and keeps each picture's collocated motion vectors in a buffer of the same slot;
//    the surface is read back into the CPU decoder's picture.
//
// What goes to the engine: 4:2:0 sequences of 8-bit samples (Main) on every part, of 10-bit samples (Main 10) on every part but
// Skylake (13, Media 1), up to 4096 x 4096 (Media 1), without range extension tools. Everything else is decoded by the CPU decoder,
// whole sequences at a time. The command lengths differ between the parts (SklHcpLayout).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"
#include "Hardware/VideoCodec/Software/H265Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_skl {

// The lengths (in dwords) of the HCP commands whose layout grew within Gen9, and whether the part decodes 10-bit HEVC (13). The Commands
// companion gives the Kaby Lake layouts (HCP_PIPE_MODE_SELECT 6, HCP_PIPE_BUF_ADDR_STATE 104, HCP_PIC_STATE 32, HCP_SLICE_STATE 11);
// the shorter forms of Skylake, Broxton and Gemini Lake are a gap the companion leaves open (status file).
struct SklHcpLayout {
  uint32_t pipe_mode_select = 4;
  uint32_t pipe_buf_addr = 95;
  uint32_t pic_state = 19;
  uint32_t slice_state = 9;
  bool main10 = false;
};
SklHcpLayout hcp_layout(const IntelSklIdentity& identity);

// The scratch buffers of one picture (Media 2.3), in bytes: computed in 64-byte lines, then multiplied by 64. `deep`: 10-bit content.
struct SklHevcBufferBytes {
  uint64_t deblocking_line = 0, deblocking_tile_line = 0, deblocking_tile_column = 0;
  uint64_t metadata_line = 0, metadata_tile_line = 0, metadata_tile_column = 0;
  uint64_t sao_line = 0, sao_tile_line = 0, sao_tile_column = 0;
  uint64_t motion_vector = 0;   // per picture
};
SklHevcBufferBytes hevc_buffer_bytes(uint32_t width, uint32_t height, uint32_t log2_ctb, bool deep);

// Where byte `unescaped` of a NAL unit without its emulation prevention bytes lies in the NAL unit as stored. False when it is past the
// end or the offset does not fit 32 bits.
[[nodiscard]] bool hevc_stored_offset(ConstByteView nal, uint64_t unescaped, uint32_t* stored);

// HCP_REF_LIST_ENTRY (Structures companion) of a frame picture: the order count difference (current minus reference, clipped to
// -128..127), the frame store, long-term; top field set and field off as for a frame; the weighted prediction bits off (the weights
// travel in HCP_WEIGHTOFFSET_STATE).
constexpr uint32_t hevc_ref_list_entry(uint32_t frame_store, bool long_term, int32_t poc_delta) {
  const int32_t d = poc_delta < -128 ? -128 : poc_delta > 127 ? 127 : poc_delta;
  return (1u << 15) | (long_term ? 1u << 13 : 0u) | ((frame_store & 7u) << 8) | (static_cast<uint32_t>(d) & 0xFFu);
}

// The engine's frame store of eight (HCP_PIPE_BUF_ADDR_STATE's reference and collocated groups) for a picture: its current reference
// sets in order (before, after, long-term), each picture once. False when more than eight pictures are used or an index is bad.
struct SklHevcFrameStore {
  static constexpr uint32_t kEntries = 8;
  int8_t of[h265::kMaxRefs];   // the frame store of each of OffloadPicture::refs, -1: none
  uint8_t ref[kEntries];       // the reference in each frame store
  uint32_t count = 0;
};
[[nodiscard]] bool hevc_frame_store(const h265::OffloadPicture& picture, SklHevcFrameStore* store);

// A Y-tiled P010 surface of `layout` (luma rows of `width` 16-bit samples, then the interleaved chroma) into deep planes of the CPU
// decoder: 16-bit little-endian words holding the value in their low ten bits (P010 holds it in the top ten). `width` and `height`
// are the coded picture, even. False when they do not fit the layout or a plane is too small.
[[nodiscard]] bool detile_p010_to_planes(ConstByteView tiled, const intel_mfx::Nv12TiledLayout& layout, uint32_t width, uint32_t height,
                                         ByteView y, uint32_t y_stride, ByteView u, uint32_t u_stride, ByteView v, uint32_t v_stride);

// One slice segment as its commands take it.
struct SklHevcSlice {
  uint32_t hor = 0, ver = 0, next_hor = 0, next_ver = 0;   // first coding tree block of this and of the next segment (0, 0 for the last)
  bool last = false;
  uint32_t collocated_frame_store = 0;
  bool collocated_from_l0 = true;
  bool low_delay = false;
  uint32_t header_bytes = 0;                // the NAL unit as stored up to the slice segment data (Slice Header Length)
  uint32_t data_offset = 0, data_size = 0;  // the NAL unit in the bitstream buffer
};

class IntelSklHevcDecoder final : public IVideoDecoder, private h265::IOffload, private ISklVideoSessionOwner {
 public:
  static constexpr uint32_t kSurfaces = h265::kMaxPics;   // one per picture buffer slot of the CPU decoder
  // The fixed part of a job (MI_FLUSH_DW 5, pipe mode 6, surface 3, buffer addresses 104, indirect object 14, 20 QM states of 18,
  // picture state 32, tile state 13 = 537) with room to spare, and the most one slice segment takes (slice state 11, two reference lists
  // of 18, two weight tables of 34, bitstream object 3).
  static constexpr uint64_t kFixedJobDwords = 600;
  static constexpr uint64_t kSliceDwords = 11 + 2 * 18 + 2 * 34 + 3;
  // A picture is one job (Media 2): the most slice segments one batch holds.
  static constexpr uint64_t kMaxSlices = (SklVideoSession::kMaxBatchDwords - kFixedJobDwords) / kSliceDwords;

  IntelSklHevcDecoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config,
                      const SklHcpLayout& layout);
  ~IntelSklHevcDecoder();
  IntelSklHevcDecoder(const IntelSklHevcDecoder&) = delete;
  IntelSklHevcDecoder& operator=(const IntelSklHevcDecoder&) = delete;

  // Registers with the device on VCS0 and gives the CPU decoder the codec configuration (an hvcC record) if there is one. False when
  // the device is not open, memory runs out or the record is not readable.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Hevc; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // The stream's picture hashes (SEI), checked by the CPU decoder against the pictures the engine makes.
  void set_plane_hasher(IPlaneHasher* hasher) { cpu_.set_plane_hasher(hasher); }
  H265Decoder::HashStatistics hash_statistics() const { return cpu_.hash_statistics(); }

  uint64_t pictures_decoded() const { return decoded_; }   // on the engine
  uint64_t pictures_failed() const { return failed_; }
  uint64_t pictures_flagged() const { return flagged_; }   // HCP_CABAC_STATUS was not zero
  // References the engine did not hold (a picture the CPU decoder made up for a missing one): given as mid-grey without motion.
  uint64_t grey_references() const { return grey_references_; }
  const SklDecodeStatus& last_status() const { return last_status_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  struct Surface {
    IntelSklClientBuffer picture;
    IntelSklClientBuffer motion;   // the collocated motion vectors the picture left
    uint64_t generation = 0;       // the stream generation the contents belong to
    int poc = 0;
    bool valid = false;            // holds the engine's picture `poc` (or the grey stand-in) of this generation
  };

  // h265::IOffload
  bool accepts(const h265::Sps& sps, const h265::Pps& pps) override;
  bool decode_picture(const h265::OffloadPicture& picture) override;
  // ISklVideoSessionOwner
  void release_engine() override;

  // With the lease held.
  [[nodiscard]] bool engine_picture(IntelSklGt& gt, const h265::OffloadPicture& picture);
  [[nodiscard]] bool open_surfaces(uint32_t width, uint32_t height, uint32_t log2_ctb, bool deep);
  [[nodiscard]] bool surface(IntelSklGt& gt, int slot);
  void fill_grey(Surface& s) const;
  void grey(int slot);
  [[nodiscard]] bool build_slices(const h265::OffloadPicture& picture, const SklHevcFrameStore& store);
  [[nodiscard]] bool read_back(int slot, const h265::OffloadPicture& picture);
  void invalidate_surfaces() { ++generation_; }

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  DecoderConfig config_;
  SklHcpLayout layout_;
  SklVideoSession session_;
  H265Decoder cpu_;
  bool prepared_ = false;
  bool engine_stream_ = false;      // the current sequence runs on the engine
  uint32_t width_ = 0, height_ = 0, log2_ctb_ = 0;
  bool deep_ = false;
  uint64_t generation_ = 1;
  intel_mfx::Nv12TiledLayout surface_layout_;
  SklHevcBufferBytes sizes_;
  Surface surfaces_[kSurfaces];
  IntelSklClientBuffer scratch_[9];   // deblocking line, tile line, tile column; metadata the same; SAO the same
  ByteBuffer bits_;                   // the picture's slice segment NAL units, as the engine reads them
  List<SklHevcSlice> jobs_;
  uint64_t decoded_ = 0, failed_ = 0, flagged_ = 0, grey_references_ = 0;
  SklDecodeStatus last_status_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
