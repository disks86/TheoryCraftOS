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

// AV1 decode on the AVP pipe (docs/Hardware/Intel/XeHPG.VideoProgramming.md section 6), one VDBOX:
//
//  for every tile: the picture state of section 6 again (VD_CONTROL_STATE initialization, MFX_WAIT, AVP_PIPE_MODE_SELECT, MFX_WAIT
//                  through the frame; AVP_SURFACE_STATE for the destination (ID 0) and, in a frame that is not a key or intra-only
//                  frame, the eight reference slots (IDs 6 to 13: the current frame, then LAST to ALTREF), and the intra-block-copy
//                  picture (ID 14) when intra BC is allowed; AVP_PIPE_BUF_ADDR_STATE; AVP_IND_OBJ_BASE_ADDR_STATE; AVP_PIC_STATE;
//                  AVP_INTER_PRED_STATE; AVP_SEGMENT_STATE for each segment, or segment 0 alone without segmentation), then the tile's
//                  AVP_INLOOP_FILTER_STATE, AVP_TILE_CODING and AVP_BSD_OBJECT. The document runs the picture state from a
//                  second-level batch per tile; this file writes it inline per tile, the same commands in the same order.
//
// The engine parses the tiles and, unless the frame header disables it, writes the adapted CDFs into the backward-adaptation buffer.
// What section 6 leaves to software is this file's XeHpgAv1Decoder: it keeps the eight reference slots of the AV1 decoding process
// (7.20 reference frame update): each slot's picture, MV buffer, saved CDFs, segment map, sizes, order hints and frame type, and from
// them derives the per-frame values (the CDF tables to start from, the segment map to read, the motion-field projection mask of
// 7.9, the sign bias, the reference scale factors). The inputs are the AV1 sequence and frame header syntax elements, and the values
// the decoding process derives from them, as a parser has them (the same names; the loop filter, segmentation and delta values those
// in force for the frame after any update from the primary reference frame).
//
// Not decoded (Unsupported): profiles 1 and 2 (4:4:4, 4:2:2, 12-bit), monochrome, film grain (no AVP_FILM_GRAIN_STATE before Xe2,
// status file, Open gaps), and the large-scale tile mode. Scalable decode over several VDBOXes is not part of this file (K1b2s).
//
// Every call checks everything first and then writes whole or nothing: BadArgument for an input against AV1 or a command field,
// Unsupported for the streams above, NoSpace when the writer is short, NotReady when the decoder is not at the step.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint32_t kAv1Slots = 8;              // NUM_REF_FRAMES
inline constexpr uint32_t kAv1References = 7;         // REFS_PER_FRAME: LAST, LAST2, LAST3, GOLDEN, BWDREF, ALTREF2, ALTREF
inline constexpr uint32_t kAv1Segments = 8;
inline constexpr uint32_t kAv1SegmentFeatures = 8;
inline constexpr uint32_t kAv1MaxTileColumns = 64, kAv1MaxTileRows = 64;
inline constexpr uint8_t kAv1PrimaryRefNone = 7;
inline constexpr uint32_t kAv1CdfBytes = 15104;       // one CDF table set, 236 cache lines (status file, Open gaps)
inline constexpr uint32_t kAv1DefaultCdfSets = 4;     // by base_q_idx: up to 20, 60, 120, above

enum class Av1FrameType : uint8_t { Key = 0, Inter = 1, IntraOnly = 2, Switch = 3 };
enum class Av1GlobalMotion : uint8_t { Identity = 0, Translation = 1, RotZoom = 2, Affine = 3 };
enum class Av1Restoration : uint8_t { None = 0, Wiener = 1, Sgrproj = 2, Switchable = 3 };   // FrameRestorationType

struct Av1SequenceParams {
  uint8_t seq_profile = 0;              // 0 only (1 and 2: Unsupported)
  uint8_t bit_depth = 8;                // BitDepth: 8 or 10
  bool mono_chrome = false;             // Unsupported
  bool use_128x128_superblock = false;
  bool enable_filter_intra = false, enable_intra_edge_filter = false, enable_interintra_compound = false;
  bool enable_masked_compound = false, enable_dual_filter = false, enable_jnt_comp = false;
  bool enable_order_hint = false;
  uint8_t order_hint_bits = 0;          // OrderHintBits: 1 to 8 with enable_order_hint, else 0
  bool enable_superres = false, enable_cdef = false, enable_restoration = false;
};

struct Av1Quantization {
  uint8_t base_q_idx = 0;
  int8_t delta_q_y_dc = 0, delta_q_u_dc = 0, delta_q_u_ac = 0, delta_q_v_dc = 0, delta_q_v_ac = 0;   // -64 to 63
  bool using_qmatrix = false;
  uint8_t qm_y = 0, qm_u = 0, qm_v = 0;  // 0 to 15
  bool delta_q_present = false;
  uint8_t delta_q_res = 0;               // log2: 0 to 3
};

// Feature indices of 5.9.14: 0 ALT_Q, 1 to 4 the loop filter deltas (Y vertical, Y horizontal, U, V), 5 REF_FRAME, 6 SKIP, 7 GLOBALMV.
struct Av1Segmentation {
  bool enabled = false, update_map = false, temporal_update = false;
  bool feature_enabled[kAv1Segments][kAv1SegmentFeatures] = {};
  int16_t feature_data[kAv1Segments][kAv1SegmentFeatures] = {};   // ALT_Q -255 to 255, the deltas -63 to 63, REF_FRAME 0 to 7, the others 0
};

struct Av1LoopFilter {
  uint8_t level[4] = {};                 // loop_filter_level[0..3]: 0 to 63
  uint8_t sharpness = 0;                 // 0 to 7
  bool delta_enabled = false;
  int8_t ref_deltas[kAv1Slots] = {1, 0, 0, 0, -1, 0, -1, -1};   // INTRA_FRAME .. ALTREF: -63 to 63
  int8_t mode_deltas[2] = {};
  bool delta_lf_present = false;
  uint8_t delta_lf_res = 0;              // log2: 0 to 3
  bool delta_lf_multi = false;
};

struct Av1Cdef {
  uint8_t damping_minus_3 = 0;           // 0 to 3
  uint8_t bits = 0;                      // cdef_bits: 0 to 3
  uint8_t y_pri[8] = {}, y_sec[8] = {}, uv_pri[8] = {}, uv_sec[8] = {};   // primary 0 to 15, secondary as coded: 0 to 3
};

struct Av1LoopRestoration {
  Av1Restoration type[3] = {};           // Y, U, V
  uint8_t unit_shift = 0;                // lr_unit_shift after its extra bit: 0 to 2 (1 to 2 with 128x128 superblocks)
  uint8_t uv_shift = 0;                  // lr_uv_shift: 0 or 1
};

struct Av1GlobalMotionParams {
  Av1GlobalMotion type[kAv1Slots] = {};  // GmType[LAST .. ALTREF] at 1 to 7 (index 0 unused)
  int32_t params[kAv1Slots][6] = {};     // gm_params as decoded (WARPEDMODEL_PREC_BITS 16)
  bool invalid[kAv1Slots] = {};          // the parser found the warp of that reference invalid (shear check)
};

// Tile layout of 5.9.15 as MiColStarts / MiRowStarts in superblocks: col_start_sb[0] = 0 .. col_start_sb[columns] = the frame's
// superblock columns.
struct Av1TileInfo {
  uint8_t columns = 1, rows = 1;
  uint16_t col_start_sb[kAv1MaxTileColumns + 1] = {};
  uint16_t row_start_sb[kAv1MaxTileRows + 1] = {};
  uint16_t context_update_tile_id = 0;
};

struct Av1FrameParams {
  Av1FrameType frame_type = Av1FrameType::Key;
  bool show_frame = true;
  bool error_resilient_mode = false;
  bool disable_cdf_update = false;
  bool allow_screen_content_tools = false;
  bool force_integer_mv = false;
  uint16_t width = 0, height = 0;        // UpscaledWidth (the frame width before superres) and FrameHeight: 1 to 16384
  bool use_superres = false;
  uint8_t coded_denom = 0;               // SuperresDenom = coded_denom + 9
  uint8_t order_hint = 0;
  uint8_t primary_ref_frame = kAv1PrimaryRefNone;
  uint8_t refresh_frame_flags = 0;
  uint8_t ref_frame_idx[kAv1References] = {};
  bool allow_intrabc = false;
  bool allow_high_precision_mv = false;
  bool is_motion_mode_switchable = false;
  bool use_ref_frame_mvs = false;
  bool allow_warped_motion = false;
  bool reduced_tx_set = false;
  uint8_t interpolation_filter = 0;      // 0 to 4 (4 switchable)
  bool reference_select = false;
  bool skip_mode_present = false;
  uint8_t skip_mode_frame[2] = {};       // SkipModeFrame[0..1]: LAST (1) to ALTREF (7) with skip_mode_present
  uint8_t tx_mode = 0;                   // TxMode: 0 ONLY_4X4, 1 TX_MODE_LARGEST, 2 TX_MODE_SELECT
  bool disable_frame_end_update_cdf = false;
  bool apply_grain = false;              // Unsupported
  Av1Quantization quantization;
  Av1Segmentation segmentation;
  Av1LoopFilter loop_filter;
  Av1Cdef cdef;
  Av1LoopRestoration restoration;
  Av1GlobalMotionParams global_motion;
  Av1TileInfo tiles;
};

struct Av1Surface {
  uint64_t address = 0;                  // 64-byte aligned, NV12 (8-bit) or P010 (10-bit)
  uint32_t pitch = 0;                    // bytes per row: 1 to 2^16, at least the width's bytes
  uint32_t uv_row = 0;                   // the chroma plane's row: a multiple of 8, at least the height rounded up to 8, below 2^15
  bool tiled = false;                    // Tile4 rather than linear (the destination and the references alike)
};

// One tile's data inside the target's bitstream.
struct Av1Tile {
  uint32_t offset = 0;                   // from the bitstream address
  uint32_t bytes = 0;                    // not 0
  uint8_t group = 0;                     // tile group: 0 for the first, then one more for each new group
};

struct Av1DecodeTarget {
  Av1Surface output;
  VideoBuffer mv;                        // av1_buffer_size 1 (mvTemporalBuffer) for this frame: its MVs for later frames
  VideoBuffer cdf;                       // kAv1CdfBytes: the adapted CDFs (not used with disable_frame_end_update_cdf)
  VideoBuffer segment_map;               // av1_buffer_size 0: written when segmentation updates the map (else unused)
  VideoBuffer bitstream;                 // the frame's tile data (any byte alignment)
};

// The decoder's buffers: the internal buffers of 6.1, sized with av1_buffer_size for the largest frame and tile layout of the stream,
// and the four default CDF table sets in the AVP layout (the caller writes them; status file, Open gaps).
struct Av1DecoderBuffers {
  uint32_t max_width = 0, max_height = 0;   // 1 to 16384 (upscaled)
  bool sb128 = false;                       // the sequence's superblock size
  uint8_t max_bit_depth = 8;                // 8 or 10
  uint32_t max_tile_columns = 1, max_tiles = 1;
  VideoBuffer internal[video_tables::kAvpBufferCount];   // indices 2 to 34 of 6.1 (0, 1 are per frame; 35 to 37 are not used)
  VideoBuffer default_cdf[kAv1DefaultCdfSets];
  uint8_t mocs = 0;                         // MEMORYADDRESSATTRIBUTES MOCS of every buffer (0 to 127)
};

// What one reference slot holds (7.20).
struct Av1Slot {
  bool valid = false;
  Av1Surface surface;
  uint64_t mv = 0;
  uint64_t cdf = 0;                      // the saved CDFs: the frame's adapted tables, or the ones it started from
  uint64_t segment_map = 0;              // 0: all segment IDs zero
  uint16_t upscaled_width = 0, frame_width = 0, height = 0;
  uint16_t mi_cols = 0, mi_rows = 0;
  uint8_t order_hint = 0;
  uint8_t saved_order_hints[kAv1Slots] = {};   // the order hints of the frame's references (LAST .. ALTREF at 1 to 7)
  Av1FrameType frame_type = Av1FrameType::Key;
  uint8_t bit_depth = 8;
};

// What emit() decided; complete() applies it.
struct Av1FramePlan {
  uint32_t sequence = 0;                 // the decoder's frame counter
  uint8_t refresh_frame_flags = 0;
  Av1Slot slot;                          // what the refreshed slots receive
  uint64_t cdf_init = 0;                 // the CDF tables the frame started from
  uint64_t segment_read = 0;             // the segment map read (0: none)
  bool segment_stream_in = false, segment_stream_out = false, segment_map_zero = false;
  uint8_t active_references = 0;         // AVP_INTER_PRED_STATE Active Reference Bitmask (bit r - LAST)
  uint8_t sign_bias = 0, frame_side = 0; // AVP_PIC_STATE, bit r for reference r
  bool coded_lossless = false;
};

// The x_step_qn and x0_qn of superres for one plane and tile column (7.16, the upscaling process): 0 without superres.
struct Av1SuperresStep {
  uint32_t step = 0;
  uint32_t x0 = 0;
};
[[nodiscard]] XeHpgStatus av1_superres_step(const Av1SequenceParams& seq, const Av1FrameParams& frame, bool chroma, uint32_t column,
                                            Av1SuperresStep* out);
// The frame width the decoder works at: UpscaledWidth, or (UpscaledWidth * 8 + denom / 2) / denom with superres.
uint32_t av1_frame_width(const Av1FrameParams& frame);
// The index of the default CDF table set for base_q_idx.
uint32_t av1_default_cdf_set(uint8_t base_q_idx);
// get_relative_dist of 7.12.3 (0 without order hints).
int32_t av1_relative_dist(const Av1SequenceParams& seq, uint32_t a, uint32_t b);
// Checks the sequence and frame alone (BadArgument / Unsupported as above).
[[nodiscard]] XeHpgStatus av1_check_frame(const Av1SequenceParams& seq, const Av1FrameParams& frame);
// Dwords emit() writes for one tile after the frame's first pipe-mode select, and for the whole frame (every tile, the first tile's
// pipe-mode select included).
uint32_t av1_tile_dwords(const Av1FrameParams& frame);
uint64_t av1_frame_dwords(const Av1FrameParams& frame);

class XeHpgAv1Decoder {
 public:
  // Checks the buffers against 6.1 (each internal buffer at least av1_buffer_size for the maxima, the CDF sets kAv1CdfBytes) and empties
  // the slots. BadArgument for a buffer against those rules.
  [[nodiscard]] XeHpgStatus init(const Av1DecoderBuffers& buffers);

  // Section 6 for one frame and all its tiles (columns x rows, in tile order). NotReady before init() or while an emitted frame has not
  // completed. `plan` receives what complete() applies.
  [[nodiscard]] XeHpgStatus emit(XeHpgVideoFrame& frame, intel_mem::IntelMemCommandWriter& w, const Av1SequenceParams& seq,
                                 const Av1FrameParams& params, const Av1DecodeTarget& target, ArrayView<const Av1Tile> tiles,
                                 Av1FramePlan* plan);

  // After the frame has finished on the engine: the reference frame update of 7.20 for refresh_frame_flags. NotReady without an
  // emitted frame; BadArgument for a plan that is not the emitted one.
  [[nodiscard]] XeHpgStatus complete(const Av1FramePlan& plan);
  // The emitted frame was not submitted: forget it, leaving the slots as they were. NotReady without an emitted frame.
  [[nodiscard]] XeHpgStatus cancel();
  // show_existing_frame of a key frame (7.21): the slot's frame becomes the content of every slot. NotReady before init() or while a
  // frame is pending; BadArgument for an empty slot or one that does not hold a key frame.
  [[nodiscard]] XeHpgStatus show_existing_key_frame(uint8_t slot);

  const Av1Slot& slot(uint32_t i) const { return slots_[i < kAv1Slots ? i : 0]; }
  bool ready() const { return ready_; }
  bool pending() const { return pending_; }

 private:
  Av1DecoderBuffers b_{};
  Av1Slot slots_[kAv1Slots] = {};
  bool ready_ = false;
  bool pending_ = false;
  uint32_t sequence_ = 0;
  Av1FramePlan plan_{};
};

// The single commands, for tests and other users (each checks its inputs; `out` is the command's whole length).
[[nodiscard]] XeHpgStatus encode_av1_pipe_mode_select(ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_av1_segment_state(const Av1FrameParams& frame, uint32_t segment, ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_av1_inloop_filter_state(const Av1SequenceParams& seq, const Av1FrameParams& frame, uint32_t column,
                                                         ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_av1_tile_coding(const Av1FrameParams& frame, ArrayView<const Av1Tile> tiles, uint32_t tile,
                                                 ArrayView<uint32_t> out);

}  // namespace hardware::intel_xehpg
