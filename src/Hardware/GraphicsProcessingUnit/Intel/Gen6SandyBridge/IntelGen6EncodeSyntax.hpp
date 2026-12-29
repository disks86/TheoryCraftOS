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

// The bitstream headers the driver inserts in front of the PAK's slice data (Gen6SandyBridge.Video.md 5.3: the slice header goes in
// with MFC_AVC_INSERT_OBJECT; the PAK writes only slice_data()). Clause numbers are ITU-T H.264's.
//
// The stream these headers describe is what the PAK path codes: progressive 4:2:0 8-bit, intra pictures (IDR or I with nal_ref_idc
// 3), Intra16x16 macroblocks with flat matrices, CAVLC (Constrained Baseline) or CABAC (Main), pic_order_cnt_type 2, one reference
// frame, deblocking control in every slice header, slices at whole macroblock rows. Every NAL unit is written with a four-byte start
// code and without emulation prevention (the insert object asks the PAK to add it, skipping the five bytes of start code and NAL
// header); avc_escape() adds it for out-of-band use (an avcC record, a parser).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Encode.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen6 {

struct AvcStreamConfig {
  uint32_t width = 0, height = 0;           // pixels, even, 2 to 2048
  uint32_t fps_numerator = 0, fps_denominator = 0;   // 0: no timing information in the VUI
  bool cabac = false;
  uint64_t bitrate = 0;                     // bits per second, for the level (0: not limited by the rate)
  uint32_t level_idc = 0;                   // 0: the lowest level of table A-1 that holds the stream
  uint32_t width_mbs() const { return (width + 15u) / 16u; }
  uint32_t height_mbs() const { return (height + 15u) / 16u; }
};
// The lowest level of table A-1 (levels 1 to 5.1, not 1b) whose frame size, macroblock rate, frame dimensions and (VCL) bitrate hold
// the stream. Empty when none does.
Optional<uint32_t> avc_level_for(const AvcStreamConfig& config);
[[nodiscard]] bool avc_stream_config_valid(const AvcStreamConfig& config);

// A NAL unit as the insert object takes it: `bytes` the start code, the NAL header and the RBSP (the last byte zero-padded), `bits`
// how many bits of `bytes` are the unit's.
struct AvcHeaderNal {
  explicit AvcHeaderNal(allocators::IAllocator& allocator) : bytes(allocator) {}
  ByteBuffer bytes;
  uint32_t bits = 0;
  // The insert object for it (5.3): emulation prevention after the first five bytes; `last` for the slice header.
  AvcInsert insert(bool last) const;
};
inline constexpr uint32_t kAvcNalPrefixBytes = 5;   // 00 00 00 01 and the NAL header byte

// 7.3.2.1.1 seq_parameter_set_rbsp (sps id 0) and 7.3.2.2 pic_parameter_set_rbsp (pps id 0), with their trailing bits.
[[nodiscard]] bool avc_write_sps(const AvcStreamConfig& config, AvcHeaderNal* out);
[[nodiscard]] bool avc_write_pps(const AvcStreamConfig& config, AvcHeaderNal* out);

struct AvcSliceHeaderInfo {
  bool idr = true;
  uint32_t idr_pic_id = 0;       // 0 to 65535
  uint32_t frame_num = 0;        // modulo 16 (log2_max_frame_num 4)
  uint32_t first_mb = 0;
  uint32_t qp = 26;              // slice_qp_delta = qp - 26
  uint32_t disable_deblocking_filter_idc = 0;
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;
};
// 7.3.3 slice_header() of an I slice (slice_type 7), NAL type 5 or 1 with nal_ref_idc 3, up to where slice_data() starts; with CABAC
// the cabac_alignment_one_bits are included (the header then ends on a byte).
[[nodiscard]] bool avc_write_slice_header(const AvcStreamConfig& config, const AvcSliceHeaderInfo& info, AvcHeaderNal* out);

// Emulation prevention (7.4.1): `nal` a NAL unit from its header byte on, without a start code; a 0x03 goes after every two zero bytes
// that are followed by a byte of 0 to 3. Appends to `out`.
[[nodiscard]] bool avc_escape(ConstByteView nal, ByteBuffer* out);

}  // namespace hardware::intel_gen6
