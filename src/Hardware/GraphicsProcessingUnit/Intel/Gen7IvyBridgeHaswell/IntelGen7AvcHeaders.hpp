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

// The packed headers an AVC encode batch inserts before the PAK objects (Video companion section 7 step 3: "SPS, PPS, SEI and
// slice header bits, with the emulation-prevention flag"): each NAL unit written as a 4-byte start code, its header byte and the
// RBSP bits of H.264 7.3.2.1 (sequence parameter set), 7.3.2.2 (picture parameter set) and 7.3.3 (slice header), not escaped: the
// engine inserts the emulation-prevention bytes itself past the first `skip_bytes` (the start code and the NAL header byte).
//
// What is written is what the PAK engine codes: progressive frames (frame_mbs_only), 4:2:0, 8 bits, picture order count type 0,
// one slice group, no scaling matrices, no weighted prediction, no reference list modification and sliding-window marking.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// A bounded MSB-first bit writer (H.264 7.2: u(n), ue(v), se(v)). Once a write does not fit, every later write fails too.
class AvcBitWriter {
 public:
  explicit AvcBitWriter(ByteView out) : out_(out) {}
  void bits(uint32_t value, uint32_t count);   // count 0 .. 32; the low `count` bits of value
  void bit(bool value) { bits(value ? 1u : 0u, 1); }
  void ue(uint32_t value);                     // 0 .. 2^32 - 2
  void se(int32_t value);                      // -(2^31 - 1) .. 2^31 - 1
  void trailing();                             // rbsp_trailing_bits(): a 1, then zeroes to the byte boundary
  bool ok() const { return ok_; }
  uint64_t bit_count() const { return bits_; }
  uint64_t byte_count() const { return (bits_ + 7u) >> 3; }

 private:
  ByteView out_;
  uint64_t bits_ = 0;
  bool ok_ = true;
};

struct AvcEncodeSequence {
  uint32_t width = 0, height = 0;          // the picture in pixels (even; at most 4096 x 4096)
  uint32_t profile_idc = 77;               // 66 Baseline, 77 Main, 100 High
  uint32_t level_idc = 40;
  uint32_t sps_id = 0, pps_id = 0;
  uint32_t log2_max_frame_num = 4;         // 4 .. 16
  uint32_t log2_max_poc_lsb = 4;           // 4 .. 16
  uint32_t max_num_ref_frames = 1;         // 0 .. 16
  bool cabac = false;                      // PPS entropy_coding_mode_flag (Main and High)
  bool transform_8x8 = false;              // PPS transform_8x8_mode_flag (High)
  bool direct_8x8_inference = true;        // must be 1 with transform_8x8 (7.4.2.1.1 with frame_mbs_only: any; the engine's B direct
                                           // mode is written for 8x8 inference)
  uint32_t num_ref_idx_default_l0 = 1, num_ref_idx_default_l1 = 1;   // 1 .. 32
  int32_t pic_init_qp = 26;                // 0 .. 51
  int32_t chroma_qp_index_offset = 0;      // -12 .. 12 (also the second offset in a High PPS)
  bool deblocking_filter_control_present = true;
  bool constrained_intra_pred = false;
  uint32_t width_mbs() const { return (width + 15u) / 16u; }
  uint32_t height_mbs() const { return (height + 15u) / 16u; }
};
// False for a sequence the writers refuse (sizes, ranges, a tool the profile does not have).
[[nodiscard]] bool avc_sequence_ok(const AvcEncodeSequence& s);

enum class AvcEncodeSliceType : uint8_t { P = 0, B = 1, I = 2 };   // slice_type 0 .. 2 (the engine's numbering too)

struct AvcEncodeSliceHeader {
  bool idr = false;
  bool reference = true;                   // nal_ref_idc != 0 (an IDR slice always is)
  AvcEncodeSliceType type = AvcEncodeSliceType::I;
  uint32_t first_mb = 0;
  uint32_t frame_num = 0;                  // below 2^log2_max_frame_num (0 for an IDR picture)
  uint32_t idr_pic_id = 0;                 // 0 .. 65535
  uint32_t poc_lsb = 0;                    // below 2^log2_max_poc_lsb
  bool direct_spatial_mv_pred = true;      // B slices
  uint32_t num_ref_idx_l0 = 1, num_ref_idx_l1 = 1;   // active counts; overridden in the header when they differ from the PPS
  uint32_t cabac_init_idc = 0;             // 0 .. 2 (P and B slices of a CABAC picture)
  int32_t slice_qp = 26;                   // 0 .. 51 (slice_qp_delta = slice_qp - pic_init_qp)
  uint32_t disable_deblocking_filter_idc = 0;   // 0 .. 2
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;   // -6 .. 6
};
[[nodiscard]] bool avc_slice_header_ok(const AvcEncodeSequence& s, const AvcEncodeSliceHeader& h);

inline constexpr uint32_t kAvcStartCodeBytes = 4;          // 00 00 00 01
inline constexpr uint32_t kAvcNalPrefixBytes = kAvcStartCodeBytes + 1u;   // the bytes the engine must not escape
inline constexpr uint32_t kAvcNalSps = 7, kAvcNalPps = 8, kAvcNalIdr = 5, kAvcNalSlice = 1;

// One packed header: its bytes (start code, NAL header, RBSP) and how many bits of them are valid (a slice header ends where the
// slice data starts, not on a byte).
struct AvcPackedHeader {
  uint32_t bytes = 0;
  uint64_t bits = 0;
};
// Each writer fills `out` and returns false (with `*header` untouched) for a refused input or when `out` is too small.
[[nodiscard]] bool avc_write_sps(const AvcEncodeSequence& s, ByteView out, AvcPackedHeader* header);
[[nodiscard]] bool avc_write_pps(const AvcEncodeSequence& s, ByteView out, AvcPackedHeader* header);
[[nodiscard]] bool avc_write_slice_header(const AvcEncodeSequence& s, const AvcEncodeSliceHeader& h, ByteView out,
                                          AvcPackedHeader* header);
// The most bytes any of the three writers needs (a slice header with every field at its largest is below 64 bytes).
inline constexpr uint32_t kAvcPackedHeaderMaxBytes = 96;

// H.264 7.4.1 / B.1: the bytes as they appear in the stream once the emulation-prevention bytes are inserted from byte `skip` on
// (03 after two zeroes that a byte of 0 to 3 follows); what the engine does to a header object with the emulation flag. The test
// and the CPU fall-back use it. False when `out` is too small; `*written` the bytes written.
[[nodiscard]] bool avc_escape(ConstByteView in, uint32_t skip, ByteView out, uint32_t* written);

}  // namespace hardware::intel_gen7
