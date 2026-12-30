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

// VP8 decode on a Gen8 video engine (docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3 "VP8", 13.5; the frame format is RFC 6386).
//
// The engine decodes the macroblocks; the driver reads the frame header. For each frame this class
//   1. reads the uncompressed chunk and the frame header of the first partition with a boolean decoder of its own
//      (gen8_vp8_parse), keeping what VP8 carries from frame to frame (Gen8Vp8Stream: the size, the segment and loop-filter
//      adjustments, the token, mode and motion vector probabilities, restored after a frame that does not refresh them);
//   2. keeps four Y-tiled NV12 surfaces in the GGTT (13.1 rule 4): the last, golden and alternate references and the frame being
//      decoded, which always goes into a surface no reference uses; plus the coefficient probability buffer, the segmentation map
//      (streamed in when the frame keeps the map, out when it codes a new one; cleared on a key frame that codes none, which resets
//      every segment to 0) and the four row stores of 13.1's table;
//   3. builds MFX_VP8_PIC_STATE (the dequantisation factors of each segment, the probabilities in force) and MFD_VP8_BSD_OBJECT
//      (partition 0 from the first macroblock on, with the boolean decoder's state at that point, and every token partition) and
//      runs the picture with gen8_mfx_vp8_picture, ending with the decode status set of 13.5;
//   4. moves the references as the header says (the copies to the alternate, then to the golden reference, then the refreshes, as
//      the CPU decoder Vp8Decoder does) and reads a shown frame back as I420, cropped to the coded size.
//
// A frame the engine fails on (memory, a hang, the device suspended or closed, a reference that was itself not decoded) gives no
// picture and is counted; the frames that predict from it fail the same way until the next key frame. A frame wider or taller than
// 256 macroblocks (the engine's fields) and a frame whose header cannot be read are refused (Invalid) and the stream waits for the
// next key frame, as Vp8Decoder does. An empty packet repeats the last picture (a dropped frame).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxCodecs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::intel_gen8 {

inline constexpr uint32_t kGen8Vp8CoefProbBytes = 4 * 8 * 3 * 11;   // [type][band][context][token], the order of RFC 6386 13.4

// The probabilities VP8 carries between frames (RFC 6386 9.7 to 9.10, 13.4, 16.2, 17.2).
struct Gen8Vp8Probabilities {
  uint8_t coef[kGen8Vp8CoefProbBytes];
  uint8_t y_mode[4];
  uint8_t uv_mode[3];
  uint8_t mv[2][19];   // rows, columns
};

// The rest of what persists from frame to frame.
struct Gen8Vp8Persistent {
  bool have_key = false;                 // a key frame was read: inter frames can follow
  uint32_t width = 0, height = 0;        // pixels (14 bits each), from the last key frame
  uint8_t horizontal_scale = 0, vertical_scale = 0;
  bool segment_absolute = false;         // segment values replace the frame's (true) or add to them
  int8_t segment_quant[4] = {};          // -127 to 127
  int8_t segment_filter[4] = {};         // -63 to 63
  uint8_t segment_tree_probs[3] = {255, 255, 255};
  int8_t ref_lf_delta[4] = {};           // intra, last, golden, altref
  int8_t mode_lf_delta[4] = {};          // B_PRED, ZEROMV, NEARESTMV/NEARMV/NEWMV, SPLITMV
};

struct Gen8Vp8Stream {
  Gen8Vp8Persistent persistent;
  Gen8Vp8Probabilities probs;
};

// One frame's header, and the boolean decoder of partition 0 where the macroblock data begins.
struct Gen8Vp8Header {
  bool key_frame = false, show_frame = false;
  uint8_t version = 0;                   // 0 to 7 (4 to 7 decode as 0, as Vp8Decoder does)
  uint32_t header_bytes = 0;             // 10 for a key frame, 3 otherwise
  uint32_t first_partition_size = 0;
  bool color_space = false, clamping_type = false;
  bool segmentation = false, update_map = false, update_data = false;
  bool simple_filter = false;
  uint8_t filter_level = 0, sharpness = 0;
  bool lf_delta_enabled = false, lf_delta_update = false;
  uint8_t log2_partitions = 0;
  uint8_t q_index = 0;
  int8_t q_delta[5] = {};                // Y1 DC, Y2 DC, Y2 AC, UV DC, UV AC: -15 to 15
  bool refresh_golden = false, refresh_alt = false, refresh_last = false, refresh_entropy = false;
  uint8_t copy_to_golden = 0, copy_to_alt = 0;   // 0 none, 1 last, 2 the other of golden and altref
  bool sign_bias_golden = false, sign_bias_alt = false;
  bool mb_no_coeff_skip = false;
  uint8_t prob_skip_false = 0, prob_intra = 0, prob_last = 0, prob_golden = 0;
  // The persistent state after this header, and the probabilities this frame decodes with.
  Gen8Vp8Persistent persistent;
  Gen8Vp8Probabilities probs;
  // Partition 0's boolean decoder after the header: `window` is the 8-bit value it compares, `range` (128 to 255) its range, and
  // `next_bit` the bit of the frame (counted from its first byte) that comes into the window next.
  uint32_t next_bit = 0;
  uint8_t window = 0, range = 0;
  uint32_t partition0_end = 0;           // byte after the first partition
  uint32_t partition_offset[8] = {};     // the token partitions: first byte in the frame, size
  uint32_t partition_size[8] = {};
};

// Reads `frame` against `stream` (not changed). False for a frame that is not VP8, is cut short, codes a reference copy 3, or is
// an inter frame with no key frame before it.
[[nodiscard]] bool gen8_vp8_parse(ConstByteView frame, const Gen8Vp8Stream& stream, Gen8Vp8Header* out);
// What the frame leaves for the next one: the persistent state, and the probabilities if the frame refreshes them (otherwise those
// before it, which a key frame first resets to the defaults).
void gen8_vp8_commit(const Gen8Vp8Header& header, Gen8Vp8Stream* stream);
// Forgets the stream (all of its state): the next frame must be a key frame.
void gen8_vp8_forget(Gen8Vp8Stream* stream);

// The picture state of the frame without its addresses (coefficient probabilities, segmentation map), and the partitions of the BSD
// object. False when the frame is larger than the engine's 256 x 256 macroblocks or a partition is 2^24 bytes or more.
[[nodiscard]] bool gen8_vp8_picture_from_header(const Gen8Vp8Header& header, Gen8Vp8Picture* out);
[[nodiscard]] bool gen8_vp8_partitions_from_header(const Gen8Vp8Header& header, Gen8Vp8Partitions* out);

class IntelGen8Vp8Decoder final : public IVideoDecoder, private IGen8VideoSession {
 public:
  static constexpr int kSurfaces = 4;   // last, golden, altref and the frame being decoded

  IntelGen8Vp8Decoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config);
  ~IntelGen8Vp8Decoder();
  IntelGen8Vp8Decoder(const IntelGen8Vp8Decoder&) = delete;
  IntelGen8Vp8Decoder& operator=(const IntelGen8Vp8Decoder&) = delete;

  // Joins the device. False for a codec configuration (VP8 has none), an output format that does not exist, a device that is not
  // open, or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vp8; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override {}   // nothing is held back
  void reset() override;
  VideoFormat output_format() const override { return out_.valid() ? out_.format() : VideoFormat{}; }
  VideoCodecStatistics statistics() const override;

  // For tests and the Properties window.
  uint64_t frames_decoded() const { return decoded_; }      // by the engine
  uint64_t frames_failed() const { return failed_; }        // read, but the engine did not decode them
  uint64_t error_reports() const { return error_reports_; }
  uint32_t last_error_status() const { return last_error_status_; }
  Gen8Engine engine() const { return core_.engine(); }

 private:
  // IGen8VideoSession (engine lock held)
  void release_engine() override { release_surfaces(); }

  [[nodiscard]] MemStatus decode_locked(IntelGen8Gt& gt, ConstByteView frame, int slot);
  [[nodiscard]] MemStatus open_surfaces(IntelGen8Gt& gt, uint32_t mb_width, uint32_t mb_height);
  void release_surfaces();
  void update_references(int slot);
  int free_slot() const;

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  DecoderConfig config_;
  Gen8VideoEngineSession core_;
  Gen8Vp8Stream stream_;
  Gen8Vp8Header header_;
  VideoFrameBuffer i420_, out_;
  Gen8GgttBuffer surfaces_[kSurfaces];
  bool holds_picture_[kSurfaces] = {};   // the surface holds a frame the engine decoded
  int8_t last_ = -1, golden_ = -1, alt_ = -1;
  Gen8GgttBuffer coef_probs_, segmentation_, intra_row_, deblocking_row_, bsd_mpc_row_, mpr_row_;
  intel_mfx::Nv12TiledLayout layout_;
  Gen8MfxScratch scratch_;
  uint32_t mb_width_ = 0, mb_height_ = 0;
  bool pending_ = false, have_picture_ = false, keyframe_ = false;
  int64_t pts_ = 0;
  uint64_t decoded_ = 0, failed_ = 0, error_reports_ = 0;
  uint32_t last_error_status_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen8
