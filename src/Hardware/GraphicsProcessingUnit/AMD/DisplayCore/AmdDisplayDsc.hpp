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

// The DSC encoder of DCN 2.0 and later (docs/Hardware/AMD/DisplayCore.md section 12.6, DisplayCore.Dcn60.md section 13): validation of
// a stream's DSC parameters against the hardware's limits, the values the driver derives (slice size, the BITS_PER_PIXEL encoding,
// ICH reset and alternate ICH encoding, the RGB/4:2:x flags), the defaults of the rate control, and the register programming: DSCC
// configuration, the 23 PPS registers, the input interface, the DSC clock and the forward to an OPP, and the disable order with its
// double-buffer wait.
//
// The rate-control values that depend on the VESA DSC model (the QP ranges and buffer thresholds of the standard tables, the derived
// delays, scale intervals and BPG offsets, the chunk size) are the caller's: the document does not reproduce the standard's tables or
// formulas (status file). The caller powers the DSC first (AmdDisplayClocks::power_gate_block(PgBlock::Dsc, ...)), and programs the OTG's
// DSC fields and the stream encoder's PPS packet. One DSC instance has one writer at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

// DSCCIF_CONFIG0.INPUT_PIXEL_FORMAT codes (the order of the reference driver's dsc_pixel_format; status file).
enum class AmdDscPixelFormat : uint8_t { Rgb, YCbCr444, Simple422, Native422, Native420 };

struct AmdDscStream {
  uint32_t width = 0, height = 0;   // the picture the DSC compresses (one ODM slice's share is the caller's)
  uint32_t padding = 0;             // horizontal padding added before slicing
  uint8_t slices_h = 1, slices_v = 1;
  uint8_t version_minor = 2;        // DSC 1.1 or 1.2
  uint8_t line_buffer_depth = 13;   // 8..13 (1.1), 8..15 or 0 (1.2)
  uint8_t bits_per_component = 8;   // 8, 10, 12
  uint16_t bits_per_pixel_x16 = 0;  // target bits per pixel in 1/16 (96..0x3FF)
  AmdDscPixelFormat format = AmdDscPixelFormat::Rgb;
  bool block_prediction = true;
  bool odm = false;                 // the stream is ODM-combined (ICH reset at the end of every line)
  uint8_t pps_identifier = 0;
};

// The rate-control part of the PPS (VESA DSC 1.2 names). Defaults are the document's; the rest is computed by the caller.
struct AmdDscRateControl {
  struct Range {
    uint8_t min_qp = 0, max_qp = 0;   // 5 bits
    int8_t bpg_offset = 0;            // -32..31
  };
  uint16_t initial_xmit_delay = 170;
  uint16_t initial_dec_delay = 0;
  uint8_t initial_scale_value = 0;          // 6 bits
  uint16_t scale_increment_interval = 0;
  uint16_t scale_decrement_interval = 0;    // 12 bits
  uint8_t first_line_bpg_offset = 0;        // 5 bits
  uint8_t second_line_bpg_offset = 0;       // 5 bits
  uint16_t nfl_bpg_offset = 0, slice_bpg_offset = 0, nsl_bpg_offset = 0, second_line_offset_adj = 0;
  uint16_t initial_offset = 6144;
  uint16_t final_offset = 0;
  uint8_t flatness_min_qp = 3, flatness_max_qp = 12;
  uint16_t rc_model_size = 8192;
  uint8_t rc_edge_factor = 6;
  uint8_t quant_incr_limit0 = 11, quant_incr_limit1 = 11;
  uint8_t tgt_offset_hi = 3, tgt_offset_lo = 3;
  uint16_t buf_thresh[14] = {};             // in bits, written right-shifted by 6
  Range ranges[15] = {};
  uint16_t chunk_size = 0;
  bool vbr_enable = false;
};

// What the driver derives from a stream (12.6).
struct AmdDscDerived {
  uint32_t slice_width = 0, slice_height = 0;
  uint32_t bits_per_pixel_field = 0;   // bpp x 16, or x 32 for native 4:2:2 / 4:2:0
  uint32_t ich_reset_at_end_of_line = 0;   // 0xF (all ones of the field) with ODM or more than one slice per line
  bool alternate_ich = false;          // DSC 1.2
  bool convert_rgb = false, simple_422 = false, native_422 = false, native_420 = false;
};

// Validate and derive. BadArgument for: zero slices or size; a minor version other than 1 or 2; a line buffer depth outside its
// version's range; bpp x 16 outside 96..0x3FF; a bpc other than 8/10/12; a height the vertical slices do not divide; a slice wider than
// the version allows (5184, DCN 6.0 5760); more horizontal slices than the field holds. NotSupported before DCN 2.0.
[[nodiscard]] AmdDisplayStatus amd_display_dsc_derive(AmdDisplayVersion version, const AmdDscStream& stream, AmdDscDerived* out);

class AmdDisplayDsc {
 public:
  AmdDisplayDsc(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version) {}

  // 12.6 enable: DSCC_CONFIG0/1, the PPS registers, DSCCIF_CONFIG0/1 (where the version has them), DSC_CLOCK_EN = 1, then the DSC's
  // forward (DSCRM of this DSC: FORWARD_EN = 1, OPP_PIPE_SOURCE = opp). Every value is checked against its field before the first write.
  [[nodiscard]] AmdDisplayStatus enable(uint32_t dsc, uint32_t opp, const AmdDscStream& stream, const AmdDscRateControl& rc);
  // 12.6 disable: FORWARD_EN = 0, wait DSCRM_DSC_DOUBLE_BUFFER_REG_UPDATE_PENDING = 0 (2 us x 50000), DSC_CLOCK_EN = 0.
  [[nodiscard]] AmdDisplayStatus disable(uint32_t dsc);
  // The forward state (DSCRM_DSC_FORWARD_EN_STATUS where present, else FORWARD_EN).
  [[nodiscard]] AmdDisplayStatus forwarding(uint32_t dsc, bool* enabled);

 private:
  [[nodiscard]] AmdDisplayStatus write_fields(AmdDisplayReg reg, uint32_t instance, const AmdFieldValue* fields, uint32_t count);
  [[nodiscard]] bool fits_all(const AmdFieldValue* fields, uint32_t count) const;

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
};

}  // namespace hardware::amd_display
