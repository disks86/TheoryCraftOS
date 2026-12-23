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

// The DSC encoders (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.12, 12.1): the DSC 1.1 encoder of DPU < 7 (one register block per
// encoder), the DSC 1.2 encoder and control sub-blocks of DPU >= 7, the DSC_CTL source mux of DPU >= 5, and the initial-lines
// computation.
//
// The encoder is programmed from a complete VESA picture parameter set (DscParameters): the panel (DSI) or the sink (DP) supplies it.
// Deriving the rate-control parameters from bits per pixel and bits per component is VESA DSC arithmetic that the hardware document
// does not hold; it is an integration request (a vendor-neutral DSC parameter calculator, see the status file).
//
// One Dsc object per encoder; the display path that owns it serializes the calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

inline constexpr uint32_t kDscBufThresholds = 14;
inline constexpr uint32_t kDscRcRanges = 15;

struct DscRcRange {
  uint8_t min_qp;       // 5 bits
  uint8_t max_qp;       // 5 bits
  int8_t bpg_offset;    // 6-bit two's complement (-32 .. 31)
};

// The fields of a VESA DSC picture parameter set that the encoder registers hold.
struct DscParameters {
  uint8_t version_minor = 1;            // DSC 1.1 or 1.2
  uint8_t bits_per_component = 8;       // 8, 10 or 12
  uint16_t bits_per_pixel = 0;          // in 1/16 bit (U6.4), compressed
  uint8_t line_buf_depth = 0;           // 4 bits
  bool block_pred_enable = false, convert_rgb = true, simple_422 = false, native_422 = false, native_420 = false;
  uint16_t pic_width = 0, pic_height = 0;
  uint16_t slice_width = 0, slice_height = 0;
  uint16_t slice_count = 1;             // slices per line of the whole picture
  uint16_t slice_chunk_size = 0;
  uint16_t initial_xmit_delay = 0, initial_dec_delay = 0;
  uint8_t initial_scale_value = 0;      // 6 bits
  uint16_t scale_increment_interval = 0, scale_decrement_interval = 0;   // 16 / 12 bits (DSC 1.2 holds 11)
  uint8_t first_line_bpg_offset = 0, second_line_bpg_offset = 0;          // 5 bits each
  uint16_t nfl_bpg_offset = 0, slice_bpg_offset = 0, nsl_bpg_offset = 0, second_line_offset_adj = 0;
  uint16_t initial_offset = 0, final_offset = 0;
  uint8_t flatness_min_qp = 0, flatness_max_qp = 0;                       // 5 bits each
  uint16_t rc_model_size = 0;
  uint8_t rc_edge_factor = 0, rc_quant_incr_limit0 = 0, rc_quant_incr_limit1 = 0, rc_tgt_offset_high = 0, rc_tgt_offset_low = 0;
  uint8_t rc_buf_thresh[kDscBufThresholds] = {};   // the PPS values (threshold / 64)
  DscRcRange rc_range[kDscRcRanges] = {};
};

// The encoder mode bits (DSC 1.1 COMMON_MODE, also used to build the DSC 1.2 registers).
namespace dsc_mode {
inline constexpr uint32_t kSplitPanel = 1u << 0, kMultiplex = 1u << 1, kVideo = 1u << 2;
}

namespace dsc_reg {
// DSC 1.1, from the DSC base.
inline constexpr uint32_t kCommonMode = 0x000, kEnc = 0x004, kPicture = 0x008, kSlice = 0x00c, kChunkSize = 0x010, kDelay = 0x014,
                          kScaleInitial = 0x018, kScaleDecInterval = 0x01c, kScaleIncInterval = 0x020, kFirstLineBpgOffset = 0x024,
                          kBpgOffset = 0x028, kDscOffset = 0x02c, kFlatness = 0x030, kRcModelSize = 0x034, kRc = 0x038, kRcBufThresh = 0x03c,
                          kRangeMinQp = 0x074, kRangeMaxQp = 0x0b0, kRangeBpgOffset = 0x0ec;
// DSC_CTL of DSC 1.1 blocks (DPU 5, 6): from the DSC base, `0x1800 - 0x3fc * index`.
constexpr uint32_t ctl_v1(uint32_t index) { return 0x1800u - 0x3fcu * index; }
// DSC 1.2: CMN_MAIN_CNF at the DSC base; encoder and control registers from their catalog sub-block bases.
inline constexpr uint32_t kCmnMainCnf = 0x00;
inline constexpr uint32_t kDfCtrl = 0x00, kMainConf = 0x30, kPictureSize = 0x34, kSliceSize = 0x38, kMiscSize = 0x3c, kHrdDelays = 0x40,
                          kRcScale = 0x44, kRcScaleIncDec = 0x48, kRcOffsets1 = 0x4c, kRcOffsets2 = 0x50, kRcOffsets3 = 0x54, kRcOffsets4 = 0x58,
                          kFlatnessQp = 0x5c, kRcModelSize12 = 0x60, kRcConfig = 0x64, kRcBufThresh0 = 0x68, kRcMinQp0 = 0x78, kRcMaxQp0 = 0x84,
                          kRcRangeBpgOffsets0 = 0x90;
inline constexpr uint32_t kCtl = 0x00, kCfg = 0x04;
inline constexpr uint32_t kCtlNone = 0xf;
// DSC_CFG bits.
inline constexpr uint32_t kCfgEnable = 1u << 0, kCfgNative422 = 1u << 8, kCfgNative420 = 1u << 9, kCfgInputYuv = 1u << 10, kCfg8Bpc = 1u << 11,
                          kCfgSplitPanel = 1u << 12, kCfgMultiplex = 1u << 13, kCfgCommandMode = 1u << 17;
}  // namespace dsc_reg

// 5.12: the lines the encoder buffers before it sends. `encoders` is the number of DSC encoders that share the picture. 0 when the
// parameters cannot give a value (no slice width, more encoders than slices).
uint32_t dsc_initial_lines(const DscParameters& dsc, uint32_t encoders);
// The encoder input width `(pic_width / slice_width) * slice_width / encoders`; 0 for the same bad inputs.
uint32_t dsc_encoder_input_width(const DscParameters& dsc, uint32_t encoders);
// The flatness detection threshold `2 << (bpc - 8)`.
constexpr uint32_t dsc_flatness_det_thresh(uint32_t bits_per_component) { return 2u << (bits_per_component - 8u); }
// Every field against its register width and the rules of 5.12 for the encoder generation (`dsc_1_2`).
[[nodiscard]] BlockError check_dsc_parameters(const DscParameters& dsc, bool dsc_1_2);

class Dsc {
 public:
  Dsc(driver::IRegisterSpace& mdp, const Catalog& catalog, const DscConfig& block) : mdp_(mdp), catalog_(catalog), block_(block) {}

  uint8_t id() const { return block_.id; }
  bool is_1_2() const { return block_.enc_len != 0; }

  // Programs the encoder for `dsc` in `mode` (dsc_mode bits) with `initial_lines` from dsc_initial_lines. DSC 1.1: COMMON_MODE, ENC
  // (command mode adds 1 to the initial lines), the picture and rate-control registers, then the thresholds and the 15 ranges. DSC 1.2:
  // CMN_MAIN_CNF, DF_CTRL, MAIN_CONF .. RC_CONFIG, the packed thresholds and ranges, and DSC_CFG last (it enables the encoder).
  // BadArgument for a parameter that breaks check_dsc_parameters or does not fit the register; Unsupported for native 4:2:x on an
  // encoder without the feature. Nothing is written on an error.
  [[nodiscard]] BlockError configure(const DscParameters& dsc, uint32_t mode, uint32_t initial_lines);
  // DSC 1.1: COMMON_MODE = 0. DSC 1.2: DSC_CFG = 0, DF_CTRL = 0, MAIN_CONF = 0.
  void disable();
  // DSC_CTL (DPU >= 5): the PINGPONG that feeds the encoder, or kNoBlock for none (0xf). Unsupported before DPU 5 (the PINGPONG's own
  // DSC_MODE selects the encoder there); NoSuchBlock for a PINGPONG the catalog does not have; BadArgument when its parity differs
  // from the encoder's (5.12: even with even).
  [[nodiscard]] BlockError bind_pingpong(uint8_t pingpong);

 private:
  void write_thresholds_1_1(const DscParameters& dsc);
  void write_thresholds_1_2(const DscParameters& dsc, uint32_t enc);
  uint32_t reg(uint32_t offset) const { return block_.base + offset; }

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const DscConfig& block_;
};

}  // namespace hardware::qcom_display
