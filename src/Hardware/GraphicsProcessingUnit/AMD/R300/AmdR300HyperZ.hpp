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

// HyperZ and CMASK of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 11.16): the ZMASK, HiZ and CMASK sizes with their block
// and alignment tables and the RAM limits of 3.2, the register state (ZB_BW_CNTL, SC_HYPERZ, GB_Z_PEQ_CONFIG, the RAM pitches), the
// clear values and the fast-clear packets (3D_CLEAR_ZMASK, 3D_CLEAR_HIZ split at 0x3FFF dwords, 3D_CLEAR_CMASK), the decompression
// state, and the HiZ direction rules (AmdR300HizTracker). The RAMs belong to one client at a time; ownership is AmdR300HyperZOwnership
// of the command-stream checker (17.4).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300State.hpp"

namespace hardware::amd_r300 {

namespace hyperz_reg {
inline constexpr uint32_t kGbZPeqConfig = 0x4028, kScHyperz = 0x43A4, kUsColorClearAr = 0x46C0, kUsColorClearGb = 0x46C4;
inline constexpr uint32_t kRb3dColorClearValue = 0x4E14, kRb3dCmaskOffset0 = 0x4E54, kRb3dCmaskPitch0 = 0x4E64;
inline constexpr uint32_t kZbBwCntl = 0x4F1C, kZbDepthClearValue = 0x4F28, kZbZmaskOffset = 0x4F30, kZbZmaskPitch = 0x4F34;
inline constexpr uint32_t kZbHizOffset = 0x4F44, kZbHizPitch = 0x4F54;
// ZB_BW_CNTL.
inline constexpr uint32_t kHizEnable = 1u << 0, kHizMin = 1u << 1, kFastFill = 1u << 2, kReadCompression = 1u << 3;
inline constexpr uint32_t kWriteCompression = 1u << 4, kClearWholeLines = 1u << 5, kHizRejectEqual = 1u << 11;
inline constexpr uint32_t kPeqPacking = 1u << 18, kCoveredPointerMask = 1u << 19;
// SC_HYPERZ.
inline constexpr uint32_t kScHyperzEnable = 1u << 0, kScHyperzMax = 1u << 1, kScHyperzAdjust2 = 7u << 2;
}  // namespace hyperz_reg

// The pipes and the depth buffer a HyperZ layout is computed for.
struct HyperZTarget {
  uint32_t pipes = 1;                 // raster pipes, 1 to 4
  uint32_t width = 0, height = 0;     // pixels
  uint32_t pitch_pixels = 0;          // the depth buffer's stride
  DepthFormat format = DepthFormat::Z24S8;
  bool macro = false;
  MicroTile micro = MicroTile::Tiled;
  uint32_t samples = 1;
};

struct ZmaskLayout {
  uint32_t tile = 4;                  // compression tile edge: 8 with 8x8 compression, else 4
  uint32_t block_width = 0, block_height = 0;
  uint32_t aligned_width = 0, aligned_height = 0;
  uint32_t dwords = 0;
  bool compression_8x8 = false;       // GB_Z_PEQ_CONFIG bit 0
};
// False when ZMASK cannot be used for the target: no ZMASK RAM, not the 32-bit depth/stencil format, not micro-tiled, a pipe count
// outside 1-4, or more dwords than the RAM holds (ZMASK RAM x pipes).
[[nodiscard]] bool zmask_layout(const AmdR300Chip& chip, const HyperZTarget& target, ZmaskLayout* out);

struct HizLayout {
  uint32_t aligned_stride = 0, aligned_height = 0;
  uint32_t dwords = 0;
};
// False when the chip has no HiZ RAM or the buffer needs more than it holds.
[[nodiscard]] bool hiz_layout(const AmdR300Chip& chip, const HyperZTarget& target, HizLayout* out);

struct CmaskTarget {
  uint32_t pipes = 1;
  uint32_t width = 0, height = 0;     // pixels of the colour buffer
  uint32_t samples = 1;
  uint32_t levels = 1;
};
struct CmaskLayout {
  uint32_t block_width = 0, block_height = 0;
  uint32_t aligned_width = 0, aligned_height = 0;
  uint32_t dwords = 0;
};
// False when the chip has no CMASK, the buffer is not multisampled or has mip levels (the only use of 11.16), or the dwords exceed
// the limit (5120 with one raster pipe, else 4096 per pipe).
[[nodiscard]] bool cmask_layout(const AmdR300Chip& chip, const CmaskTarget& target, CmaskLayout* out);
uint32_t cmask_dword_limit(uint32_t pipes);

enum class HizMode : uint8_t { Off, Max, Min };

struct HyperZState {
  bool zmask = false;                 // fast fill, read and write compression
  bool hiz = false;
  HizMode hiz_mode = HizMode::Off;    // from AmdR300HizTracker
  bool hiz_reject_equal = false;      // R500: ZB_BW_CNTL bit 11 (a strict less or greater depth function)
  bool clear_whole_lines = false;     // colour and Z cleared together
  bool compression_8x8 = false;
  uint32_t zmask_pitch = 0;           // ZmaskLayout::aligned_width
  uint32_t hiz_pitch = 0;             // HizLayout::aligned_stride
};
struct HyperZRegisters {
  uint32_t zb_bw_cntl = 0, sc_hyperz = 0, gb_z_peq_config = 0, zmask_pitch = 0, hiz_pitch = 0;
  bool has_peq = false;               // GB_Z_PEQ_CONFIG exists (RV350 and later)
};
[[nodiscard]] StateStatus encode_hyperz(const AmdR300Chip& chip, const HyperZState& state, HyperZRegisters* out);
// ZB_BW_CNTL, SC_HYPERZ, GB_Z_PEQ_CONFIG (RV350 and later), ZB_ZMASK_OFFSET = 0, ZB_ZMASK_PITCH, ZB_HIZ_OFFSET = 0, ZB_HIZ_PITCH. With
// no HyperZ state every value is 0 (SC_HYPERZ keeps the adjustment), which a client that does not own HyperZ may write.
void append_hyperz(AmdR300CommandWriter& writer, const HyperZRegisters& regs);
// The decompression pass state: ZB_BW_CNTL = fast fill | read decompression (draw a full-target quad with depth writes, then stop
// using ZMASK).
void append_zmask_decompress(AmdR300CommandWriter& writer);

// ZB_DEPTHCLEARVALUE of a depth (and stencil) clear in the buffer's format: 24/8 packs round(z x 0xFFFFFF) in bits 31:8 (0xFFFFFF00
// for z >= 1) and the stencil in 7:0; 16-bit is round(z x 0xFFFF). False for the 13E3 format (no documented clear value).
[[nodiscard]] bool depth_clear_value(DepthFormat format, uint32_t depth_f32, uint8_t stencil, uint32_t* out);
// The R500 combined clear that writes a colour buffer through the depth unit: a 32-bit colour as is, a 16-bit colour in both halves.
uint32_t combined_clear_value(uint32_t color, uint32_t bytes_per_pixel);
// The HiZ clear byte (depth x 255.5, truncated) in all four bytes.
uint32_t hiz_clear_value(uint32_t depth_f32);

// ZB_DEPTHCLEARVALUE then 3D_CLEAR_ZMASK (0, dwords, 0).
[[nodiscard]] StateStatus append_zmask_clear(AmdR300CommandWriter& writer, const ZmaskLayout& layout, uint32_t clear_value);
// 3D_CLEAR_HIZ (start, count, value) in packets of at most 0x3FFF dwords.
[[nodiscard]] StateStatus append_hiz_clear(AmdR300CommandWriter& writer, const HizLayout& layout, uint32_t depth_f32);
// RB3D_COLOR_CLEAR_VALUE (ARGB8888) then 3D_CLEAR_CMASK (0, dwords, 0).
[[nodiscard]] StateStatus append_cmask_clear(AmdR300CommandWriter& writer, const CmaskLayout& layout, uint32_t argb8888);
// The R500 FP16 form: RB3D_COLOR_CLEAR_VALUE_AR / _GB as half floats (red low and alpha high, blue low and green high).
[[nodiscard]] StateStatus append_cmask_clear_fp16(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const CmaskLayout& layout,
                                                  const uint32_t rgba_f32[4]);
// RB3D_CMASK_OFFSET0 = 0 and RB3D_CMASK_PITCH0 = the aligned pitch.
void append_cmask(AmdR300CommandWriter& writer, const CmaskLayout& layout);

// What the HiZ direction rules (11.16) look at for one draw.
struct HizInputs {
  bool depth_test = false, depth_write = false;
  CompareFunc func = CompareFunc::Less;
  bool shader_writes_depth = false;
  bool stencil_may_change = false;    // stencil on with a fail or Z-fail operation other than keep
  bool exact_query = false;           // an occlusion query that needs exact counts on this chip
};

// The HiZ direction state of one depth buffer between clears. Not thread-safe: one per depth buffer, used by the context that
// renders into it.
class AmdR300HizTracker {
 public:
  explicit AmdR300HizTracker(bool r500) : r500_(r500) {}
  // A HiZ clear: any direction may be used again.
  void cleared() {
    direction_ = HizMode::Off;
    usable_ = true;
  }
  // The mode for the next draw, updating the state: less/less-equal use max, greater/greater-equal min; the other direction after
  // one was used, or a disabling condition with depth writes, leaves HiZ unusable until the next clear.
  HizMode evaluate(const HizInputs& inputs);
  bool usable() const { return usable_; }
  HizMode direction() const { return direction_; }

 private:
  bool r500_;
  bool usable_ = false;               // nothing is known before the first clear
  HizMode direction_ = HizMode::Off;
};

}  // namespace hardware::amd_r300
