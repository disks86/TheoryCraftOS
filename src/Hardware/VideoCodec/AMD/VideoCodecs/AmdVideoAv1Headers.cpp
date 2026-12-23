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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoAv1Headers.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoBitstream.hpp"

namespace hardware::amd_video::encode {

namespace {

// AV1 Annex A.3 (Table A.1): seq_level_idx, MaxPicSize, MaxHSize, MaxVSize, MaxDisplayRate. Levels 5.3 and 6.3 repeat the display rate of
// the level before them (they differ in decode rate and bit rate only), so the first match is the smaller level.
struct Av1Level {
  uint8_t idx;
  uint32_t max_pic_size, max_h, max_v;
  uint64_t max_display_rate;
};
constexpr Av1Level kAv1Levels[] = {
    {0, 147456, 2048, 1152, 4423680},           // 2.0
    {1, 278784, 2816, 1584, 8363520},           // 2.1
    {4, 665856, 4352, 2448, 19975680},          // 3.0
    {5, 1065024, 5504, 3096, 31950720},         // 3.1
    {8, 2359296, 6144, 3456, 70778880},         // 4.0
    {9, 2359296, 6144, 3456, 141557760},        // 4.1
    {12, 8912896, 8192, 4352, 267386880},       // 5.0
    {13, 8912896, 8192, 4352, 534773760},       // 5.1
    {14, 8912896, 8192, 4352, 1069547520},      // 5.2
    {16, 35651584, 16384, 8704, 1069547520},    // 6.0
    {17, 35651584, 16384, 8704, 2139095040},    // 6.1
    {18, 35651584, 16384, 8704, 4278190080u},   // 6.2
};

constexpr uint32_t kSuperblock = 64;
constexpr uint32_t kMaxTileWidthSb = 4096 / kSuperblock;                       // MAX_TILE_WIDTH
constexpr uint32_t kMaxTileAreaSb = (4096 * 2304) / (kSuperblock * kSuperblock);   // MAX_TILE_AREA
constexpr uint32_t kMaxTileCols = 64, kMaxTileRows = 64;

// tile_log2(blkSize, target) of 5.9.15: the smallest k with blkSize << k >= target.
uint32_t tile_log2(uint32_t block, uint32_t target) {
  uint32_t k = 0;
  while ((uint64_t{block} << k) < target) ++k;
  return k;
}

// The bits a value needs (at least 1).
uint32_t bit_length(uint32_t value) { return value == 0 ? 1 : 32 - static_cast<uint32_t>(__builtin_clz(value)); }

// The obu_header() of 5.3.2 with obu_has_size_field 1 and no extension: forbidden bit, type, extension flag, has_size_field, reserved.
constexpr uint8_t obu_header(uint32_t type) { return static_cast<uint8_t>((type & 0xF) << 3 | 0x02); }

// The instruction stream of the bitstream-instruction packet (see the header): bits written while no instruction follows collect in one
// COPY, which the next instruction (or finish) closes with its size and bit count.
class InstructionStream {
 public:
  explicit InstructionStream(ArrayView<uint32_t> out) : out_(out) {}

  void bit(uint32_t b) {
    if (!copy_open_) {
      copy_at_ = position_;
      dword(0);   // size, set when the copy is closed
      dword(kRencodeAv1BitstreamInstructionCopy);
      dword(0);   // bit count, set then
      copy_open_ = true;
      copy_bits_ = 0;
    }
    if (copy_bits_ % 32 == 0) dword(0);
    if (failed_) [[unlikely]] return;
    out_[position_ - 1] |= (b & 1u) << (31 - copy_bits_ % 32);
    ++copy_bits_;
  }
  void put(uint32_t value, uint32_t count) {
    for (uint32_t i = count; i-- > 0;) bit((value >> i) & 1u);
  }
  void instruction(uint32_t id) {
    close_copy();
    dword(8);
    dword(id);
  }
  void obu_start(uint32_t start_type) {
    close_copy();
    dword(12);
    dword(kRencodeAv1BitstreamInstructionObuStart);
    dword(start_type);
  }
  // END, then the length. False when the stream did not fit.
  [[nodiscard]] bool finish(uint32_t* dwords) {
    instruction(kRencodeAv1BitstreamInstructionEnd);
    if (failed_) [[unlikely]] return false;
    *dwords = position_;
    return true;
  }

 private:
  void dword(uint32_t value) {
    if (position_ >= out_.size()) [[unlikely]] {
      failed_ = true;
      return;
    }
    out_[position_++] = value;
  }
  void close_copy() {
    if (!copy_open_) return;
    copy_open_ = false;
    if (failed_) [[unlikely]] return;
    out_[copy_at_] = 12 + (copy_bits_ + 31) / 32 * 4;
    out_[copy_at_ + 2] = copy_bits_;
  }

  ArrayView<uint32_t> out_;
  uint32_t position_ = 0, copy_at_ = 0, copy_bits_ = 0;
  bool copy_open_ = false, failed_ = false;
};

bool stream_ok(const Av1StreamParams& s) {
  if (s.width == 0 || s.height == 0 || s.coded_width < s.width || s.coded_height < s.height || s.coded_width > kAv1MaxSide ||
      s.coded_height > kAv1MaxSide || s.level_idx > kAv1MaxLevelIdx) [[unlikely]] {
    return false;
  }
  return true;
}

// read_delta_q() of 5.9.13: delta_coded, then su(1 + 6).
void delta_q(InstructionStream& w, int32_t value) {
  w.bit(value != 0);
  if (value != 0) w.put(static_cast<uint32_t>(value) & 0x7Fu, 7);
}

// The frame header OBU's uncompressed_header() (5.9.2) for the frames of the header comment, with the firmware's instructions in place
// of the syntax it writes.
void uncompressed_header(InstructionStream& w, const Av1StreamParams& s, const Av1FrameParams& f) {
  const bool five = f.generation >= VcnEncodeGeneration::Vcn5;
  w.bit(0);                                    // show_existing_frame
  w.put(f.key ? 0 : 1, 2);                     // frame_type: KEY_FRAME 0, INTER_FRAME 1
  w.bit(1);                                    // show_frame
  if (!f.key) w.bit(0);                        // error_resilient_mode (a shown key frame implies 1)
  w.bit(f.disable_cdf_update);
  // allow_screen_content_tools follows seq_force_screen_content_tools (0); no frame ids.
  w.bit(0);                                    // frame_size_override_flag
  w.put(f.order_hint & ((1u << kAv1OrderHintBits) - 1), kAv1OrderHintBits);
  if (!f.key) {
    w.put(kAv1PrimaryRefNone, 3);              // primary_ref_frame
    w.put(f.refresh_frame_flags, 8);
    // (error_resilient_mode 0: no ref_order_hint)
    w.bit(0);                                  // frame_refs_short_signaling
    for (uint8_t idx : f.ref_frame_idx) w.put(idx, 3);
  }
  // frame_size() with frame_size_override_flag 0 and no super-resolution writes nothing; render_size():
  const bool render = s.width != s.coded_width || s.height != s.coded_height;
  w.bit(render);                               // render_and_frame_size_different
  if (render) {
    w.put(s.width - 1, 16);
    w.put(s.height - 1, 16);
  }
  if (!f.key) {
    // force_integer_mv is 0 (screen content tools off): the firmware writes allow_high_precision_mv, then the interpolation filter.
    w.instruction(kRencodeAv1BitstreamInstructionAllowHighPrecisionMv);
    w.instruction(kRencodeAv1BitstreamInstructionReadInterpolationFilter);
    w.bit(0);                                  // is_motion_mode_switchable
    // use_ref_frame_mvs: 0 (enable_ref_frame_mvs is 0)
  }
  if (!f.disable_cdf_update) w.bit(f.disable_frame_end_update_cdf);

  if (five) {
    // tile_info() (5.9.15), uniform spacing at the layout's smallest counts.
    const Av1TileLayout& t = f.tiles;
    w.bit(1);                                  // uniform_tile_spacing_flag
    if (t.cols_log2 < t.max_log2_cols) w.bit(0);   // increment_tile_cols_log2: stay at minLog2TileCols
    if (t.rows_log2 < t.max_log2_rows) w.bit(0);   // increment_tile_rows_log2
    if (t.cols_log2 > 0 || t.rows_log2 > 0) {
      w.instruction(kRencodeV5Av1BitstreamInstructionContextUpdateTileId);
      w.put(f.tile_size_bytes_minus_1, 2);
    }
    // quantization_params() (5.9.12): the firmware writes base_q_idx; the deltas (separate_uv_delta_q 0) and using_qmatrix 0.
    w.instruction(kRencodeV5Av1BitstreamInstructionBaseQIdx);
    delta_q(w, f.delta_q_y_dc);
    delta_q(w, f.delta_q_u_dc);
    delta_q(w, f.delta_q_u_ac);
    w.bit(0);                                  // using_qmatrix
  } else {
    w.instruction(kRencodeV4Av1BitstreamInstructionTileInfo);
    w.instruction(kRencodeV4Av1BitstreamInstructionQuantizationParams);
  }
  w.bit(0);                                    // segmentation_enabled
  w.instruction(kRencodeAv1BitstreamInstructionDeltaQParams);
  w.instruction(kRencodeAv1BitstreamInstructionDeltaLfParams);
  w.instruction(kRencodeAv1BitstreamInstructionLoopFilterParams);
  w.instruction(kRencodeAv1BitstreamInstructionCdefParams);
  // lr_params(): enable_restoration 0
  w.instruction(kRencodeAv1BitstreamInstructionReadTxMode);
  if (!f.key) w.bit(0);                        // reference_select (skip_mode_params then writes nothing)
  // allow_warped_motion: 0 (enable_warped_motion 0)
  w.bit(0);                                    // reduced_tx_set
  if (!f.key) {
    for (uint32_t ref = 1; ref <= 7; ++ref) w.bit(0);   // is_global
  }
  // film_grain_params(): film_grain_params_present 0
}

}  // namespace

uint32_t av1_level(uint32_t width, uint32_t height, uint32_t fps_numerator, uint32_t fps_denominator) {
  if (width == 0 || height == 0 || fps_numerator == 0 || fps_denominator == 0) [[unlikely]] return 0;
  const uint64_t samples = uint64_t{width} * height;
  for (const Av1Level& level : kAv1Levels) {
    // samples x rate <= MaxDisplayRate, in integers: samples x numerator <= MaxDisplayRate x denominator.
    const bool fits = samples <= level.max_pic_size && width <= level.max_h && height <= level.max_v &&
                      samples * fps_numerator <= level.max_display_rate * fps_denominator;
    if (fits) return level.idx;
  }
  return kAv1MaxLevelIdx;
}

bool av1_tile_layout(uint32_t coded_width, uint32_t coded_height, Av1TileLayout* out) {
  if (coded_width == 0 || coded_height == 0 || coded_width > kAv1MaxSide || coded_height > kAv1MaxSide) [[unlikely]] return false;
  Av1TileLayout t;
  // MiCols / MiRows in 4 x 4 units, then superblocks of 64 (16 MI): (MiCols + 15) >> 4.
  const uint32_t mi_cols = 2 * ((coded_width + 7) >> 3), mi_rows = 2 * ((coded_height + 7) >> 3);
  t.sb_cols = (mi_cols + 15) >> 4;
  t.sb_rows = (mi_rows + 15) >> 4;
  t.max_log2_cols = tile_log2(1, t.sb_cols < kMaxTileCols ? t.sb_cols : kMaxTileCols);
  t.max_log2_rows = tile_log2(1, t.sb_rows < kMaxTileRows ? t.sb_rows : kMaxTileRows);
  t.min_log2_cols = tile_log2(kMaxTileWidthSb, t.sb_cols);
  const uint32_t log2_area = tile_log2(kMaxTileAreaSb, t.sb_rows * t.sb_cols);
  const uint32_t min_log2_tiles = t.min_log2_cols > log2_area ? t.min_log2_cols : log2_area;
  t.cols_log2 = t.min_log2_cols;
  t.col_width_sb = (t.sb_cols + (1u << t.cols_log2) - 1) >> t.cols_log2;
  t.cols = (t.sb_cols + t.col_width_sb - 1) / t.col_width_sb;
  t.min_log2_rows = min_log2_tiles > t.cols_log2 ? min_log2_tiles - t.cols_log2 : 0;
  t.rows_log2 = t.min_log2_rows;
  t.row_height_sb = (t.sb_rows + (1u << t.rows_log2) - 1) >> t.rows_log2;
  t.rows = (t.sb_rows + t.row_height_sb - 1) / t.row_height_sb;
  *out = t;
  return true;
}

bool write_av1_stream_headers(const Av1StreamParams& s, bool sequence_header, ByteView out, uint32_t* bytes) {
  if (!stream_ok(s)) [[unlikely]] return false;
  uint8_t payload[32] = {};
  BitSink b{ByteView(payload)};
  if (sequence_header) {
    // sequence_header_obu() (5.5.1).
    b.put(0, 3);                              // seq_profile: Main
    b.bit(0);                                 // still_picture
    b.bit(0);                                 // reduced_still_picture_header
    b.bit(0);                                 // timing_info_present_flag
    b.bit(0);                                 // initial_display_delay_present_flag
    b.put(0, 5);                              // operating_points_cnt_minus_1
    b.put(0, 12);                             // operating_point_idc[0]
    b.put(s.level_idx, 5);                    // seq_level_idx[0]
    if (s.level_idx > 7) b.bit(0);            // seq_tier[0]: Main
    const uint32_t width_bits = bit_length(s.coded_width - 1), height_bits = bit_length(s.coded_height - 1);
    b.put(width_bits - 1, 4);                 // frame_width_bits_minus_1
    b.put(height_bits - 1, 4);
    b.put(s.coded_width - 1, width_bits);     // max_frame_width_minus_1
    b.put(s.coded_height - 1, height_bits);
    b.bit(0);                                 // frame_id_numbers_present_flag
    b.bit(0);                                 // use_128x128_superblock
    b.bit(0);                                 // enable_filter_intra
    b.bit(0);                                 // enable_intra_edge_filter
    b.bit(0);                                 // enable_interintra_compound
    b.bit(0);                                 // enable_masked_compound
    b.bit(0);                                 // enable_warped_motion
    b.bit(0);                                 // enable_dual_filter
    b.bit(1);                                 // enable_order_hint
    b.bit(0);                                 // enable_jnt_comp
    b.bit(0);                                 // enable_ref_frame_mvs
    b.bit(0);                                 // seq_choose_screen_content_tools
    b.bit(0);                                 // seq_force_screen_content_tools (then seq_force_integer_mv is SELECT, not coded)
    b.put(kAv1OrderHintBits - 1, 3);          // order_hint_bits_minus_1
    b.bit(0);                                 // enable_superres
    b.bit(s.enable_cdef);
    b.bit(0);                                 // enable_restoration
    // color_config() (5.5.2): 8 bits, not monochrome, no colour description, studio range, 4:2:0 (profile 0), chroma position unknown.
    b.bit(0);                                 // high_bitdepth
    b.bit(0);                                 // mono_chrome
    b.bit(0);                                 // color_description_present_flag
    b.bit(0);                                 // color_range
    b.put(0, 2);                              // chroma_sample_position: CSP_UNKNOWN
    b.bit(0);                                 // separate_uv_delta_q
    b.bit(0);                                 // film_grain_params_present
    b.trailing();                             // trailing_bits()
  }
  if (!b.ok()) [[unlikely]] return false;
  const uint32_t payload_bytes = static_cast<uint32_t>(b.position() / 8);
  // obu_size is one leb128 byte for every payload here (below 128 bytes).
  const uint32_t total = 2 + (sequence_header ? 2 + payload_bytes : 0);
  if (out.size() < total) [[unlikely]] return false;
  out[0] = obu_header(kAv1ObuTemporalDelimiter);
  out[1] = 0;                                 // obu_size 0
  if (sequence_header) {
    out[2] = obu_header(kAv1ObuSequenceHeader);
    out[3] = static_cast<uint8_t>(payload_bytes);
    out.subview(4, payload_bytes).copy_from(ConstByteView(payload).first(payload_bytes));
  }
  *bytes = total;
  return true;
}

bool av1_frame_instructions(const Av1StreamParams& s, const Av1FrameParams& f, ArrayView<uint32_t> out, uint32_t* dwords) {
  if (!stream_ok(s)) [[unlikely]] return false;
  if (f.generation != VcnEncodeGeneration::Vcn4 && f.generation != VcnEncodeGeneration::Vcn5) [[unlikely]] return false;
  if (!f.key) {
    for (uint8_t idx : f.ref_frame_idx) {
      if (idx > 7) [[unlikely]] return false;
    }
  }
  if (f.generation == VcnEncodeGeneration::Vcn5) {
    Av1TileLayout expected;
    if (!av1_tile_layout(s.coded_width, s.coded_height, &expected)) [[unlikely]] return false;
    const Av1TileLayout& t = f.tiles;
    if (t.cols_log2 != expected.cols_log2 || t.rows_log2 != expected.rows_log2 || t.max_log2_cols != expected.max_log2_cols ||
        t.max_log2_rows != expected.max_log2_rows || f.tile_size_bytes_minus_1 > 3) [[unlikely]] {
      return false;
    }
    const int32_t deltas[] = {f.delta_q_y_dc, f.delta_q_u_dc, f.delta_q_u_ac};
    for (const int32_t d : deltas) {
      if (d < -64 || d > 63) [[unlikely]] return false;
    }
  }
  InstructionStream w(out);
  if (f.frame_obu) {
    w.obu_start(kRencodeObuStartTypeFrame);
    w.put(obu_header(kAv1ObuFrame), 8);
    w.instruction(kRencodeAv1BitstreamInstructionObuSize);
    uncompressed_header(w, s, f);
    // frame_obu(): byte_alignment() and the tile group follow the header.
    w.instruction(kRencodeAv1BitstreamInstructionTileGroupObu);
    w.instruction(kRencodeAv1BitstreamInstructionObuEnd);
  } else {
    w.obu_start(kRencodeObuStartTypeFrameHeader);
    w.put(obu_header(kAv1ObuFrameHeader), 8);
    w.instruction(kRencodeAv1BitstreamInstructionObuSize);
    uncompressed_header(w, s, f);
    w.instruction(kRencodeAv1BitstreamInstructionObuEnd);   // (the firmware ends the OBU with trailing_bits())
    w.obu_start(kRencodeObuStartTypeTileGroup);
    w.put(obu_header(kAv1ObuTileGroup), 8);
    w.instruction(kRencodeAv1BitstreamInstructionObuSize);
    w.instruction(kRencodeAv1BitstreamInstructionTileGroupObu);
    w.instruction(kRencodeAv1BitstreamInstructionObuEnd);
  }
  return w.finish(dwords);
}

}  // namespace hardware::amd_video::encode
