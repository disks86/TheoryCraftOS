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

// VP9 decode on the HCP pipe (docs/Hardware/Intel/XeHPG.VideoProgramming.md section 5), one VDBOX (legacy pipe working mode):
//
//  picture: HCP_PIPE_MODE_SELECT (decode, VP9) through the frame (VD_CONTROL_STATE initialization, two MFX_WAIT), HCP_SURFACE_STATE
//           for the decoded picture (surface ID 0) and, in an inter frame, the last, golden and alternate references (IDs 2, 3, 4),
//           HCP_PIPE_BUF_ADDR_STATE (destination, the row and column stores of 5.1, the current and collocated MV buffers, the three
//           references, the probability buffer of the frame's context, the segment ID buffer, the HVD row stores),
//           HCP_IND_OBJ_BASE_ADDR_STATE (the frame), HCP_VP9_SEGMENT_STATE for each of the 8 segments (one without segmentation: the
//           filter levels of every reference and mode and the four dequantizer steps), HCP_VP9_PIC_STATE, and HCP_BSD_OBJECT with the
//           compressed header and the tiles.
//
// The hardware parses the compressed header (the forward probability updates) and the tiles, and with refresh_frame_context writes the
// adapted probabilities back into the probability buffer it was given. What section 5 leaves to software ("the probability tables are
// updated before decoding") is this file's XeHpgVp9Decoder: it keeps the four frame contexts in the HCP layout (2048 bytes each,
// kVp9Probability*), writes the VP9 defaults into them when the frame header resets them (keyframes, error resilience, reset_frame_context
// of an intra-only frame), the keyframe partition and UV-mode tables an intra frame decodes with and the segmentation tree probabilities,
// resets the segment ID map, keeps the previous frame's MVs for the next one, and after the frame restores what an intra frame borrowed.
// It writes through the CPU's mapping of those buffers, so prepare() is called when the previous frame has finished (the decoder runs
// one VP9 frame at a time) and complete() when this one has.
//
// The inputs are the VP9 uncompressed header's syntax elements as a parser has them (the same names; interp_filter as the decoder's
// filter type after the literal-to-type mapping: 0 eight-tap, 1 smooth, 2 sharp, 3 bilinear, 4 switchable) and the sizes of the
// uncompressed and compressed headers. Not decoded: 4:2:2 and 4:4:0 (5.1 rejects every chroma format but 4:2:0 and 4:4:4): Unsupported.
// Scalable decode over several VDBOXes (HCP_TILE_CODING per tile column) is not part of this file (status file, K1b2s).
//
// Every call checks everything first and then writes whole or nothing: BadArgument for an input against VP9 or a command field,
// Unsupported for the streams above, NoSpace when the writer is short, NotReady when the decoder or the frame is not at the step.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint32_t kVp9Segments = 8;
inline constexpr uint32_t kVp9References = 3;          // last, golden, alternate
inline constexpr uint32_t kVp9FrameContexts = 4;
inline constexpr uint32_t kVp9MaxUncompressedHeader = 255;   // HCP_VP9_PIC_STATE Uncompressed Header Length: 8 bits

// One frame context in the layout the HCP reads and writes (status file, Open gaps: the layout is not in the document).
inline constexpr uint32_t kVp9ProbabilityBytes = 2048;
inline constexpr uint32_t kVp9ProbabilityTxOffset = 0;            // tx 8x8 [2][1], 16x16 [2][2], 32x32 [2][3]
inline constexpr uint32_t kVp9ProbabilityCoefOffset = 64;         // 4x4, 8x8, 16x16, 32x32: [plane][ref][band 0: 3, bands 1-5: 6][3]
inline constexpr uint32_t kVp9ProbabilityCoefBytes = 132 * 3;     // per transform size
inline constexpr uint32_t kVp9ProbabilitySkipOffset = 1664;
inline constexpr uint32_t kVp9ProbabilityInterOffset = 1667;      // inter mode ... UV mode: what an intra frame borrows
inline constexpr uint32_t kVp9ProbabilityInterBytes = 343;
inline constexpr uint32_t kVp9ProbabilitySegmentOffset = 2010;    // segmentation tree [7], prediction [3]
inline constexpr uint32_t kVp9ProbabilitySegmentBytes = 10;

// The default probabilities as one context image: Inter is the VP9 default frame context; Intra is what an intra frame decodes with
// (the same tx, coefficient and skip tables, the keyframe partition and UV-mode tables at the inter-frame tables' places and the rest of
// the inter region zero). Both have zero segmentation probabilities. False (nothing written) unless `out` is kVp9ProbabilityBytes.
enum class Vp9ProbabilityImage : uint8_t { Inter, Intra };
[[nodiscard]] bool vp9_default_probabilities(Vp9ProbabilityImage image, ByteView out);

struct Vp9LoopFilter {
  uint8_t level = 0;               // loop_filter_level, 0 to 63
  uint8_t sharpness = 0;           // 0 to 7
  bool delta_enabled = false;      // loop_filter_delta_enabled
  int8_t ref_deltas[4] = {1, 0, -1, -1};   // intra, last, golden, altref: -63 to 63 (the values in force after any update)
  int8_t mode_deltas[2] = {0, 0};
};

enum class Vp9SegmentFeature : uint8_t { AltQ = 0, AltLf = 1, RefFrame = 2, Skip = 3 };
struct Vp9Segmentation {
  bool enabled = false;
  bool update_map = false;
  bool temporal_update = false;    // only with update_map, and not in an intra frame
  bool abs_or_delta_update = false;   // segmentation_abs_or_delta_update: the data replaces (1) or adjusts (0) the frame's value
  uint8_t tree_probs[7] = {255, 255, 255, 255, 255, 255, 255};   // with update_map
  uint8_t pred_probs[3] = {255, 255, 255};                       // with temporal_update
  bool feature_enabled[kVp9Segments][4] = {};
  int16_t feature_data[kVp9Segments][4] = {};   // AltQ -255 to 255, AltLf -63 to 63, RefFrame 0 to 3, Skip 0
};

struct Vp9PictureParams {
  uint8_t profile = 0;             // 0 to 3
  uint8_t bit_depth = 8;           // 8 (profiles 0, 1), 10 or 12 (2, 3)
  bool subsampling_x = true, subsampling_y = true;   // 4:2:0 (1, 1) in profiles 0 and 2; 4:4:4 (0, 0) in 1 and 3
  uint16_t width = 0, height = 0;  // the frame size, 1 to 16384
  bool key_frame = true;           // frame_type == KEY_FRAME
  bool show_frame = true;
  bool intra_only = false;         // only in a frame that is not shown and not a keyframe
  bool error_resilient = false;    // implies refresh_frame_context 0 and frame_parallel_decoding_mode 1
  uint8_t reset_frame_context = 0; // 0 to 3 (it acts in an intra-only frame)
  bool refresh_frame_context = false;
  bool frame_parallel = false;     // frame_parallel_decoding_mode
  uint8_t frame_context_idx = 0;   // 0 to 3
  bool allow_high_precision_mv = false;
  uint8_t interp_filter = 0;       // 0 to 4 (see above)
  uint8_t sign_bias = 0;           // ref_frame_sign_bias: bit 0 last, 1 golden, 2 altref
  bool use_prev_frame_mvs = false; // UsePrevFrameMvs as the parser derives it (the decoder also clears it on a size change)
  Vp9LoopFilter loop_filter;
  uint8_t base_q_idx = 0;
  int8_t delta_q_y_dc = 0, delta_q_uv_dc = 0, delta_q_uv_ac = 0;   // -15 to 15
  Vp9Segmentation segmentation;
  uint8_t tile_cols_log2 = 0, tile_rows_log2 = 0;   // within the VP9 limits for the width; rows 0 to 2
  uint32_t uncompressed_header_bytes = 0;   // up to and including trailing_bits(): 1 to 255
  uint32_t compressed_header_bytes = 0;     // header_size_in_bytes: 1 to 65535
};

struct Vp9Surface {
  uint64_t address = 0;            // 64-byte aligned
  uint32_t pitch = 0;              // bytes per row (1 to 2^17)
  uint32_t uv_row = 0;             // 4:2:0: the chroma plane's row, a multiple of 8 and at least the height rounded up to 8; 4:4:4: 0
  bool tiled = false;              // Tile4 (Tiled Resource Mode TILEF) rather than linear
};

// One of the three references of an inter frame: an earlier output and its size.
struct Vp9Reference {
  Vp9Surface surface;
  uint16_t width = 0, height = 0;  // 2 * width >= its width, width <= 16 * its width (the same for the heights)
};

// The decoder's own buffers, sized for the largest frame of the stream. The probability, segment ID and zero-MV buffers are also
// mapped for the CPU (`*_cpu`, the same memory); every buffer is 64-byte aligned below 2^48.
struct Vp9DecoderBuffers {
  uint32_t max_width = 0, max_height = 0;   // 1 to 16384
  uint8_t max_bit_depth = 8;
  ChromaFormat chroma = ChromaFormat::Yuv420;   // 4:2:0 or 4:4:4
  VideoBuffer probability[kVp9FrameContexts];   // kVp9ProbabilityBytes each
  ByteView probability_cpu[kVp9FrameContexts];
  VideoBuffer segment_id;          // vp9_buffer_size SegmentId
  ByteView segment_id_cpu;
  VideoBuffer mv[2];               // vp9_buffer_size MvTemporal each: this frame's and the previous frame's, by turns
  VideoBuffer mv_zero;             // the same size, kept zero: the collocated MVs after an intra frame
  ByteView mv_zero_cpu;
  VideoBuffer deblocking_line, deblocking_tile_line, deblocking_tile_column;
  VideoBuffer metadata_line, metadata_tile_line, metadata_tile_column;
  VideoBuffer hvd_line, hvd_tile;
  uint8_t mocs = 0;                // MEMORYADDRESSATTRIBUTES MOCS of every buffer (0 to 127)
};

struct Vp9DecodeTarget {
  Vp9Surface output;
  VideoBuffer bitstream;           // the whole frame (any byte alignment): uncompressed header, compressed header, tiles
};

// What prepare() decided for one frame; complete() takes it back.
struct Vp9FramePlan {
  uint8_t context = 0;             // the probability buffer the frame decodes with (0 for intra and error-resilient frames)
  bool intra = false;              // keyframe or intra-only
  bool key_frame = false;
  bool show_frame = false;
  bool size_changed = false;       // not the previous frame's size: no previous MVs, the segment map was reset
  bool restore_inter = false;      // complete() puts back context 0's inter region saved before the frame
  bool reset_inter = false;        // complete() writes the default inter region into context 0
  bool use_prev_mvs = false;
  uint8_t last_frame_type = 0;     // HCP_VP9_PIC_STATE Last Frame Type: 0 the previous frame was a keyframe (or none), 1 not
  uint8_t mv_current = 0;          // index of the MV buffer this frame writes
  bool collocated_zero = true;     // the collocated MVs are mv_zero (else the other MV buffer)
  uint16_t width = 0, height = 0;
};

// The values of one segment's HCP_VP9_SEGMENT_STATE (VP9 8.6.1 and the loop filter level of 8.8.1 as libvpx computes it).
struct Vp9SegmentValues {
  uint8_t filter_level[4][2] = {};   // reference (intra, last, golden, altref), mode (0: ZEROMV, 1: the others)
  uint16_t luma_dc = 0, luma_ac = 0, chroma_dc = 0, chroma_ac = 0;
  bool skip = false;
  bool reference_enabled = false;
  uint8_t reference = 0;
};
[[nodiscard]] XeHpgStatus vp9_segment_values(const Vp9PictureParams& picture, uint32_t segment, Vp9SegmentValues* out);
// The tile-column limits of VP9 for a frame width (calc_min_log2_tile_cols / calc_max_log2_tile_cols).
void vp9_tile_column_limits(uint32_t width, uint32_t* min_log2, uint32_t* max_log2);
// Checks the picture alone (BadArgument / Unsupported as above).
[[nodiscard]] XeHpgStatus vp9_check_picture(const Vp9PictureParams& picture);
// Dwords emit() writes after the pipe-mode select.
uint32_t vp9_picture_dwords(const Vp9PictureParams& picture);

class XeHpgVp9Decoder {
 public:
  // Checks the buffers against 5.1 and the rules above, writes the default frame context into the four probability buffers and
  // zeroes the segment ID map and the zero-MV buffer. BadArgument for a buffer against those rules.
  [[nodiscard]] XeHpgStatus init(const Vp9DecoderBuffers& buffers);

  // Before the frame's batch is built, with every earlier frame finished: checks the picture and references (an inter frame has
  // kVp9References, an intra frame none), applies the header's context resets, the intra frame's tables and the segmentation
  // probabilities to the probability buffers, resets the segment map where the frame needs it, and fills `plan`. NotReady before
  // init() or while a prepared frame has not completed. Nothing is changed on failure.
  [[nodiscard]] XeHpgStatus prepare(const Vp9PictureParams& picture, ArrayView<const Vp9Reference> refs, Vp9FramePlan* plan);

  // Section 5 steps 2 to 8 for the prepared frame: the pipe-mode select through `frame` and the picture commands. NotReady when
  // no frame is prepared (or the frame is not at the step); `picture` and `refs` are prepare()'s.
  [[nodiscard]] XeHpgStatus emit(XeHpgVideoFrame& frame, intel_mem::IntelMemCommandWriter& w, const Vp9PictureParams& picture,
                                 ArrayView<const Vp9Reference> refs, const Vp9DecodeTarget& target, const Vp9FramePlan& plan);

  // After the frame has finished on the engine (or was dropped after prepare): restores context 0's inter region where the plan says
  // so and moves the frame state on (the previous size and frame type, which MV buffer holds the previous frame's MVs). NotReady
  // without a prepared frame; BadArgument for a plan that is not the prepared one.
  [[nodiscard]] XeHpgStatus complete(const Vp9FramePlan& plan);

  bool ready() const { return ready_; }
  bool prepared() const { return prepared_; }

 private:
  Vp9DecoderBuffers b_{};
  bool ready_ = false;
  bool prepared_ = false;
  Vp9FramePlan pending_{};
  bool seg_copied_[kVp9FrameContexts] = {};   // the segmentation probabilities were written into that context
  uint8_t saved_inter_[kVp9ProbabilityInterBytes] = {};
  uint16_t last_width_ = 0, last_height_ = 0;  // 0: no frame decoded yet
  uint8_t last_frame_type_ = 0;
  uint8_t mv_current_ = 0;
  bool prev_mvs_valid_ = false;
};

// The single commands, for tests and other users (each checks its inputs; `out` is the command's whole length).
[[nodiscard]] XeHpgStatus encode_vp9_pipe_mode_select(ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_vp9_segment_state(const Vp9PictureParams& picture, uint32_t segment, ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_vp9_pic_state(const Vp9PictureParams& picture, ArrayView<const Vp9Reference> refs, const Vp9FramePlan& plan,
                                               ArrayView<uint32_t> out);

}  // namespace hardware::intel_xehpg
