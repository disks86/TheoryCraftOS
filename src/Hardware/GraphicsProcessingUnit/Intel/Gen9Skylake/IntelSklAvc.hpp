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

// H.264 decoding on a Gen9 VDBox (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 1, 2.1 and 5; the MFX commands of the
// Commands companion through the existing emitters of VideoCodec/Intel/IntelMfxCommands, put together by this unit's avc_build_batch()).
//
// The stream's syntax is read by the shared H264StreamParser (the half of the CPU decoder that does not make pixels), the pictures are
// ordered and marked by the shared decoded picture buffer (h264::Dpb: order counts, reference marking with MMCO, the reference lists of
// each slice, field pairs, frame_num gaps, display order), so the engine and the CPU decoder see a stream the same way. A picture (a
// frame, an MBAFF frame or one field) is one job on the session's VDBox (MFX work goes to either VDBox of a GT3/GT4, 13): MI_FLUSH_DW
// (video bit), Media 2.1 steps 1 to 10 (pipe mode, surface, buffer addresses with the frame stores, BSP row stores, the scaling
// matrices, PICID, the picture state with the picture structure, the bitstream object base, a phantom slice when the first slice does not
// start at macroblock 0, and per slice direct mode, reference lists, weights, slice state and the bitstream object), then the session's
// closing flush and the Media 5 status stores. Every slot of the buffer has a Y-tiled NV12 surface and a direct motion vector buffer of
// wmb x hmb x 128 bytes (Media 2.1: the whole frame whatever the field coding), kept with the slot while it is a reference; the two fields
// of a frame are decoded into the same surface and buffer. The row stores have the sizes of the table in 2.1. The packet is the
// bitstream (the slices' offsets are into it).
//
// Field pictures: the picture state names the field (structure 1 top, 3 bottom), the surface and sizes stay the frame's; the reference
// lists are lists of fields (an entry names the frame store and the field's parity, frame bit clear); the second field of a pair has
// its own frame among the frame stores when the first field is a reference. MBAFF frames: the picture state's MBAFF bit, the slice
// positions in macroblock pairs; the engine derives the field references itself from frame lists. Monochrome sequences: chroma format
// 0 in the picture state, an NV12 surface whose chroma the engine does not write; the chroma handed out is mid-grey (8.1: monochrome
// pictures have no chroma; the CPU decoder gives 128).
//
// What the engine path takes: 8-bit 4:2:0 or monochrome sequences, progressive or interlaced (fields, MBAFF, both), without lossless
// macroblocks, up to 4096 x 4096 (Media companion 1). A size beyond that is decoded by the CPU decoder (H264Decoder), whole sequences at a
// time: the path is chosen at the first picture and again at every IDR picture, after everything of the other path is out (submit() says
// Full until it is received). A sequence that starts while the device is not open also goes to the CPU. A picture that fails on the
// engine (refused, timed out, lost to a reset, memory) is grey (a field: its own lines) and counted; nothing falls back to the CPU in the
// middle of a sequence (the CPU decoder would not have the reference pictures). MFX_ERROR_FLAG set after a picture counts it as flagged;
// the picture (concealed by the engine) is kept. A "non-existing" frame of a frame_num gap (8.2.5.2) gets a slot with the samples and
// motion vectors of the reference before it, as the CPU decoder gives it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelAvcDecode.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_skl {

// Media companion 1: decoding up to 4096 x 4096; the builder's limit is the same (256 macroblocks a side).
inline constexpr uint32_t kAvcMaxSide = 4096;
inline constexpr uint32_t kAvcMaxMbsPerSide = kAvcMaxSide / 16;
// The most slices one picture's job takes: its fixed part plus this many slices of the largest form stays within a session batch.
inline constexpr uint32_t kAvcMaxSlices = 3000;

// Whether a sequence runs on the engine path (see above).
[[nodiscard]] bool avc_engine_takes(const h264::Sps& sps);
// The picture-level parameters of the commands for the picture `first` (its first slice) starts: the frame size, the structure (a field,
// an MBAFF frame or a frame), the chroma format, the coding tools. False for what avc_engine_takes() refuses.
[[nodiscard]] bool avc_picture_params(const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& first, intel_mfx::AvcPicture* out);
// One MFX_AVC_REF_IDX_STATE entry for a field of the frame in frame store `store` (0-15): bit 6 long-term, bit 5 clear (a field), bits
// 4:1 the store, bit 0 the bottom field. Frames take intel_mfx::avc_ref_idx_entry() (bit 5 set).
constexpr uint8_t avc_field_ref_entry(uint32_t store, bool long_term, bool bottom) {
  return static_cast<uint8_t>((long_term ? 1u << 6 : 0u) | ((store & 15u) << 1) | (bottom ? 1u : 0u));
}

// What one picture's job is built from. `entries0`/`entries1` are one row of kMaxAvcRefIdx encoded entries per slice (0xFF unused): the
// reference lists of every slice as the engine takes them, frames or fields.
struct SklAvcJob {
  const h264::ParameterSets* sets = nullptr;
  const h264::Sps* sps = nullptr;
  const h264::Pps* pps = nullptr;
  ArrayView<const H264Slice> slices;       // all slices of the picture, in stream order
  ConstByteView access_unit;               // the bytes the slices' offsets refer to, as in the bitstream buffer
  uint64_t bitstream_address = 0;
  intel_mfx::AvcFrameStore frames[intel_mfx::kMaxAvcReferenceFrames];
  const uint8_t (*entries0)[intel_mfx::kMaxAvcRefIdx] = nullptr;
  const uint8_t (*entries1)[intel_mfx::kMaxAvcRefIdx] = nullptr;
  intel_mfx::AvcBuffers buffers;           // current picture, its direct motion vectors, the row stores, MOCS
  int32_t current_poc[2] = {};             // top, bottom
};
// Writes the job's commands (Media 2.1 steps 1 to 10, without MI_BATCH_BUFFER_END: the session closes the batch) into `out`.
// BadInput: a slice outside the access unit or the picture, slices out of order, an entry naming a frame store that is not there, a
// frame store without its direct motion vectors, a reference list missing; Unsupported: what avc_picture_params() refuses; NoRoom.
[[nodiscard]] intel_mfx::AvcBatchError avc_build_batch(const SklAvcJob& job, ArrayView<uint32_t> out, uint64_t* dwords);
// The dwords a picture of `slices` slices needs at most (the builder's commands; the session adds its trailer).
uint64_t avc_job_dwords(uint64_t slices);
// The parameter set NAL units (SPS 7, PPS 8) of `access_unit` in its own framing (`nal_length_size` 1-4, or 0 for Annex B start codes)
// appended to `out`. False when memory runs out.
[[nodiscard]] bool avc_parameter_set_units(ConstByteView access_unit, int nal_length_size, ByteBuffer& out);

class IntelSklAvcDecoder final : public IVideoDecoder, private ISklVideoSessionOwner {
 public:
  IntelSklAvcDecoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config);
  ~IntelSklAvcDecoder();
  IntelSklAvcDecoder(const IntelSklAvcDecoder&) = delete;
  IntelSklAvcDecoder& operator=(const IntelSklAvcDecoder&) = delete;

  // Registers with the device and reads the avcC record when one is given. False when the device is not open, memory runs out or the
  // record is bad.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override;
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  enum class Path : uint8_t { None, Engine, Cpu };
  Path path() const { return path_; }
  uint64_t pictures_decoded() const { return decoded_; }   // on the engine
  uint64_t pictures_failed() const { return failed_; }
  uint64_t pictures_flagged() const { return flagged_; }   // MFX_ERROR_FLAG was set
  uint64_t non_existing_frames() const { return non_existing_; }
  const SklDecodeStatus& last_status() const { return last_status_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  struct Slot {
    IntelSklClientBuffer surface, direct_mv;
    // The picture's shape when it was decoded (what receive() crops it to).
    uint32_t width = 0, height = 0, crop_left = 0, crop_top = 0;
    bool full_range = false, video_signal_type = false;
    uint8_t matrix_coefficients = 2;
    bool monochrome = false;   // chroma_format_idc 0: the chroma handed out is mid-grey
    bool grey = true;   // holds no decoded samples (never decoded, or failed): handed out mid-grey
  };
  struct RefRow {
    uint8_t entry[intel_mfx::kMaxAvcRefIdx];
  };
  static_assert(sizeof(RefRow) == intel_mfx::kMaxAvcRefIdx, "rows of reference indices are packed");

  // ISklVideoSessionOwner
  void release_engine() override;

  [[nodiscard]] Path wanted_path(const h264::Sps& sps) const;
  // Lets the pictures of the current path out before switching; true when nothing of it is left.
  [[nodiscard]] bool drained_for_switch();
  SubmitResult submit_cpu(const VideoPacket& packet);
  [[nodiscard]] bool forward_parameter_sets(ConstByteView access_unit);
  // With the lease held.
  [[nodiscard]] bool configure_engine(IntelSklGt& gt, const h264::Sps& sps);
  [[nodiscard]] bool ensure_slot(IntelSklGt& gt, int slot);
  void grey_slot(int slot);
  void grey_field(int slot, bool bottom);
  static bool prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);
  void picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] bool engine_picture(IntelSklGt& gt, ConstByteView packet, ArrayView<const H264Slice> group, h264::PictureInfo& cur);
  void record_shape(int slot, const h264::Sps& sps);

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  DecoderConfig config_;
  SklVideoSession session_;
  H264StreamParser parser_;
  H264Decoder cpu_;
  int nal_length_size_ = 0;
  bool prepared_ = false;
  Path path_ = Path::None;
  bool waiting_for_idr_ = true;
  List<H264Slice> slices_;
  List<RefRow> rows0_, rows1_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  Slot slots_[h264::kMaxPictures];
  // The engine stream: its size, surface layout and row stores (Media 2.1).
  uint32_t mb_width_ = 0, mb_height_ = 0;
  bool configured_ = false;
  intel_mfx::Nv12TiledLayout layout_;
  IntelSklClientBuffer intra_row_, deblock_row_, bsd_mpc_, mpr_;
  IntelSklGt* hook_gt_ = nullptr;   // the leased GT while fill_frame_num_gap() runs its hook
  ByteBuffer parameter_sets_;
  VideoFormat format_;
  uint64_t decoded_ = 0, failed_ = 0, flagged_ = 0, non_existing_ = 0;
  SklDecodeStatus last_status_;
  VideoFrameBuffer i420_, out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
