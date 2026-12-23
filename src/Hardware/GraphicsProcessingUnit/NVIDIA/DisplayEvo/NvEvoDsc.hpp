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

// Display stream compression of Turing and later (docs/Hardware/Nvidia/DisplayEvo.md 12.17): the sink's DSC capabilities from DPCD
// 0x060 to 0x06f or the HDMI Forum EDID block, the encoder's from the head capability words, the slice count rule and limits of 12.17.3,
// the VESA DSC 1.2 picture parameter set (the recommended rate-control sets of NvEvoDscTables.hpp and the standard's derived values), the
// core channel methods of the DP sequence (12.17.4 step 5) and the HDMI FRL sequence (12.17.5) for every NVDisplay core class with DSC
// (c57d to cc7d), the HDMI compressed-line targets and HBLANK delay, the disable, and the sink-side DSC_ENABLE write (DPCD 0x160).
//
// FEC (12.17.4 steps 2 and 3) is RM's: the host-side FEC registers are not published, so a DP DSC stream on external DP needs RM; the
// FRL capacity computation of 12.17.5 also runs inside RM, and only its published formulas are here (status file).
//
// Locking: pure functions over caller-owned values, except nv_evo_dsc_dp_sink_enable, which writes the sink through an AUX channel its
// owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// The valid slice counts of 12.17.3 (the DP 2.0 list); a slice mask has bit i set for kNvEvoDscSliceCounts[i].
inline constexpr uint8_t kNvEvoDscSliceCounts[10] = {1, 2, 4, 6, 8, 10, 12, 16, 20, 24};
inline constexpr uint32_t kNvEvoDscPpsBytes = 128;
inline constexpr uint32_t kNvEvoDscRcModelSize = 8192;
inline constexpr uint32_t kNvEvoDscMaxSliceWidth = 5120;   // 12.17.3: nvkms's limit, also the hardware's per head

// What the sink can decompress.
struct NvEvoDscSinkCaps {
  bool supported = false;
  uint8_t version_major = 0, version_minor = 0;   // the DSC revision the decoder implements
  uint16_t slice_mask = 0;                        // bit i: kNvEvoDscSliceCounts[i] slices per line
  uint8_t line_buf_depth = 0;                     // bits, 8 to 16; 0 when the sink does not say (HDMI)
  bool block_prediction = false;
  uint16_t max_bpp_x16 = 0;                       // the largest compressed bits per pixel, in 1/16; 0 when not limited
  uint8_t bpp_increment_x16 = 1;                  // the bpp step the decoder takes, in 1/16 (1 = 1/16 ... 16 = 1)
  bool rgb = false, ycbcr444 = false, simple422 = false, native422 = false, native420 = false;
  uint8_t bpc_mask = 0;                           // bit 0 8 bpc, bit 1 10, bit 2 12, bit 3 16
  uint32_t peak_throughput_mps = 0;               // Mpixel/s for 4:4:4 (one slice); 0 when not given
  uint32_t max_slice_width = 0;                   // pixels; 0 when not given
  uint8_t hdmi_max_frl_rate = 0;                  // HDMI: the DSC_Max_FRL_Rate code (12.18.1 rates)
  uint8_t hdmi_total_chunk_kbytes = 0;            // HDMI: DSC_TotalChunkKBytes
};

inline constexpr uint8_t kNvEvoDscBpc8 = 1, kNvEvoDscBpc10 = 2, kNvEvoDscBpc12 = 4, kNvEvoDscBpc16 = 8;

// DPCD 0x060 to 0x06f (16 bytes, read with one AUX transfer). BadArgument when shorter than 16 bytes. A sink without bit 0 of 0x060
// gives supported = false and the rest decoded as read.
[[nodiscard]] NvEvoStatus nv_evo_dsc_parse_dpcd(ConstByteView dpcd, NvEvoDscSinkCaps& out);
// The HDMI Forum sink capability data block (a CTA vendor block with OUI C4-5D-D8, or the extended block tag 0x79), header byte
// included. BadArgument for another block or a length the view does not hold; a block shorter than the DSC bytes (payload below 11)
// gives supported = false.
[[nodiscard]] NvEvoStatus nv_evo_dsc_parse_hdmi_scds(ConstByteView block, NvEvoDscSinkCaps& out);

// What the head's encoder can do (12.17.1). present and the native flags come from the capability words; the rest from RM's
// NV0073_CTRL_CMD_DP_GET_CAPS, which the caller fills in (there is no register for them: status file).
struct NvEvoDscEncoderCaps {
  bool present = false;
  bool native422 = false, native420 = false;
  uint8_t rate_buffer_size = 0, line_buffer_size = 0;   // CAPE 3:0 and 13:8, as read
  uint32_t max_slices = 0;                              // the GPU's maximum slice number
  uint32_t max_slice_width = kNvEvoDscMaxSliceWidth;
  uint8_t line_buf_bit_depth = 0;                       // 8 to 16
};
// POSTCOMP_HEAD_HDR_CAPA bit 22 and CAPE (12.17.1); max_slices and line_buf_bit_depth stay 0 for the caller.
NvEvoDscEncoderCaps nv_evo_dsc_encoder_caps(uint32_t capa, uint32_t cape);

enum class NvEvoDscMode : uint8_t { Single, Dual };   // one head per OR, or two heads driving one OR ("2Heads1Or")

struct NvEvoDscRequest {
  uint32_t width = 0, height = 0;
  uint32_t pixel_khz = 0;
  uint8_t bpc = 8;                    // bits per component of the uncompressed RGB stream
  uint16_t bpp_x16 = 0;               // the target compressed bits per pixel, in 1/16
  uint32_t slice_height = 0;          // lines per slice: divides height, at least 8
  NvEvoDscMode mode = NvEvoDscMode::Single;
};

struct NvEvoDscRcRangeValue {
  uint8_t min_qp = 0, max_qp = 0;
  int8_t bpg_offset = 0;
};

// Every field of the PPS (VESA DSC 1.2 section 4.3 layout).
struct NvEvoDscConfig {
  uint8_t version_major = 1, version_minor = 2;
  uint8_t pps_identifier = 0;
  uint8_t bits_per_component = 8, line_buf_depth = 9;
  bool block_pred_enable = false, convert_rgb = true, simple422 = false, vbr_enable = false;
  uint16_t bits_per_pixel = 0;        // 1/16 units, 10 bits
  uint16_t pic_height = 0, pic_width = 0, slice_height = 0, slice_width = 0;
  uint16_t slice_chunk_size = 0;
  uint16_t initial_xmit_delay = 0, initial_dec_delay = 0;
  uint8_t initial_scale_value = 0;
  uint16_t scale_increment_interval = 0, scale_decrement_interval = 0;
  uint8_t first_line_bpg_offset = 0;
  uint16_t nfl_bpg_offset = 0, slice_bpg_offset = 0;
  uint16_t initial_offset = 0, final_offset = 0;
  uint8_t flatness_min_qp = 0, flatness_max_qp = 0;
  uint16_t rc_model_size = kNvEvoDscRcModelSize;
  uint8_t rc_edge_factor = 6;
  uint8_t rc_quant_incr_limit0 = 0, rc_quant_incr_limit1 = 0;
  uint8_t rc_tgt_offset_high = 3, rc_tgt_offset_low = 3;
  uint8_t rc_buf_thresh[14] = {};     // the PPS value (bits / 64)
  NvEvoDscRcRangeValue rc_range[15];
  bool native422 = false, native420 = false;
  uint8_t second_line_bpg_offset = 0;
  uint16_t nsl_bpg_offset = 0, second_line_offset_adj = 0;
  // Not in the PPS.
  uint32_t slice_count = 0;           // slices per line
  NvEvoDscMode mode = NvEvoDscMode::Single;
};

// The slice count of 12.17.3: the larger of ceil(width / maximum slice width) and ceil(pixel clock / sink throughput) (340 Mpixel/s per
// slice when the sink gives none), raised to the next count both the GPU and the sink support; dual mode excludes 1, and 6 before AD102.
// Unsupported when no count fits (beyond the GPU's maximum slice number or the sink's mask); BadArgument for a zero width or clock or an
// encoder with no slices.
[[nodiscard]] NvEvoStatus nv_evo_dsc_slice_count(const NvEvoChip& chip, const NvEvoDscEncoderCaps& encoder, const NvEvoDscSinkCaps& sink,
                                                 uint32_t width, uint32_t pixel_khz, NvEvoDscMode mode, uint32_t& count);

// Computes the whole PPS for `request`: the limits of 12.17.3 (picture 32 to 5120 wide single, 64 to 8192 dual, 8 to 8192 high; 8 to 32
// bpp), the slice count and width, the rate-control set of the bpp and bpc, and the derived values (chunk size, delays, scale
// intervals, BPG offsets, final offset). Unsupported for a chip or encoder without DSC, a sink without DSC or RGB input, a bpc or bpp the
// sink does not take, and a bpp without a recommended set (whole 8, 10, 12 and 15 bpp; fractional rates need the standard's
// interpolated tables: status file); BadArgument for a request outside the limits or a slice height that does not divide the picture;
// NoSpace when a derived value overflows its PPS field (the standard's model cannot code that slice).
[[nodiscard]] NvEvoStatus nv_evo_dsc_compute(const NvEvoChip& chip, const NvEvoDscEncoderCaps& encoder, const NvEvoDscSinkCaps& sink,
                                             const NvEvoDscRequest& request, NvEvoDscConfig& out);

// The 128 PPS bytes of `config` (big-endian fields as the standard lays them out). BadArgument for a value wider than its field.
[[nodiscard]] NvEvoStatus nv_evo_dsc_pps(const NvEvoDscConfig& config, ByteView pps);

// HEAD_SET_DSC_CONTROL.FLATNESS_DET_THRESH: 2 << (max(bpc, 8) - 8), with bpc from PPS byte 3 bits 7:4.
constexpr uint32_t nv_evo_dsc_flatness_threshold(uint8_t pps_byte3) {
  const uint32_t bpc = pps_byte3 >> 4;
  return 2u << ((bpc < 8 ? 8u : bpc) - 8u);
}

// 12.17.4 step 5: DSC_CONTROL (enable, single or dual, the flatness threshold, full ICH error precision, no auto reset, forced ICH
// reset), PPS_CONTROL (enable, vsync, every frame, 32 words), the 32 PPS words and the DP PPS SDP header 00 10 7f 00. `pps` is 128 bytes.
// Unsupported for a chip whose core class has no DSC (before c57d), or dual mode on c97d and later (no MODE field); BadArgument for a
// head the class has no methods for or a PPS that is not 128 bytes. NoSpace when the list is full.
[[nodiscard]] NvEvoStatus nv_evo_dsc_dp_methods(const NvEvoChip& chip, uint32_t head, ConstByteView pps, NvEvoDscMode mode, NvEvoMethodList& out);

// The compressed HDMI line (12.17.5): what RM's FRL capacity computation returns.
struct NvEvoHdmiDscLine {
  uint32_t hcactive_bytes = 0, hcactive_tri_bytes = 0;
  uint32_t hcblank_tri_bytes = 0;
};
// 12.17.5 steps 1 to 5: DSC_CONTROL (enable, mode, flatness, full ICH precision, auto reset, no forced reset), PPS_CONTROL (enable,
// vblank, every frame, size 0x21), the PPS words, PPS_HEAD byte 0 = 0x7f, HDMI_DSC_HCACTIVE and _HCBLANK. Unsupported before c67d;
// otherwise as nv_evo_dsc_dp_methods, and BadArgument for a line value wider than its field.
[[nodiscard]] NvEvoStatus nv_evo_dsc_hdmi_methods(const NvEvoChip& chip, uint32_t head, ConstByteView pps, NvEvoDscMode mode,
                                                  const NvEvoHdmiDscLine& line, NvEvoMethodList& out);

// The published FRL formulas of 12.17.5 for the compressed line: hcActive = slices * ceil(bpp * slice width / 8) bytes and
// ceil(bytes / 3) tri-bytes; hcBlank = max(ceil(hcActive * hblank / hactive), the audio minimum), limited to the FRL characters left
// after 1.5 * hcActive, rounded down to a multiple of 4. BadArgument for zero slices, width, bpp or hactive, or when no blank is left.
struct NvEvoHdmiDscLineInput {
  uint32_t slice_count = 0, slice_width = 0;
  uint16_t bpp_x16 = 0;
  uint32_t hactive = 0, hblank = 0;
  uint32_t audio_min_tri_bytes = 0;     // the audio packets' minimum blank
  uint32_t frl_chars_per_line = 0;      // the FRL characters of one line at the chosen rate
};
[[nodiscard]] NvEvoStatus nv_evo_hdmi_dsc_line(const NvEvoHdmiDscLineInput& in, NvEvoHdmiDscLine& out);

// 12.17.5 step 6: HEAD_SET_RASTER_HBLANK_DELAY for an HDMI DSC mode.
struct NvEvoHblankDelayInput {
  uint32_t htotal = 0, blank_start_x = 0, blank_end_x = 0;   // the head raster (12.2.1)
  uint64_t pixel_hz = 0;
  uint32_t hcblank_tri_bytes = 0;
  uint64_t frl_lane_rate_bps = 0;
  uint32_t ratio_x1000 = 0;                                  // blanking-to-total time ratio from the capacity computation
  NvEvoDscMode mode = NvEvoDscMode::Single;
};
// BadArgument for a raster where blank start is not inside the line, a zero clock or lane rate, or a result outside the 16-bit fields.
[[nodiscard]] NvEvoStatus nv_evo_dsc_hblank_delay(const NvEvoHblankDelayInput& in, uint32_t& blank_start, uint32_t& blank_end);
// Writes HEAD_SET_RASTER_HBLANK_DELAY (0 and 0 for a mode that is not HDMI DSC). Unsupported before c67d; BadArgument for a head or a
// value outside the fields.
[[nodiscard]] NvEvoStatus nv_evo_dsc_hblank_delay_method(const NvEvoChip& chip, uint32_t head, uint32_t blank_start, uint32_t blank_end,
                                                         NvEvoMethodList& out);

// 12.17.4 step 6 / 12.17.5 step 7: DSC_CONTROL and PPS_CONTROL with ENABLE = 0. Unsupported before c57d; BadArgument for a head.
[[nodiscard]] NvEvoStatus nv_evo_dsc_disable(const NvEvoChip& chip, uint32_t head, NvEvoMethodList& out);

// DPCD 0x160 (DSC_ENABLE) bit 0 (12.17.4 steps 4 and 6): enable after link training, clear after the head stopped sending PPS packets.
// The other bits of the register are kept. NoDevice when the AUX transfer fails.
inline constexpr uint32_t kNvEvoDpcdDscEnable = 0x160;
[[nodiscard]] NvEvoStatus nv_evo_dsc_dp_sink_enable(IDpcdAux& aux, bool enable);

// Whether the core class of the chip has the DSC methods (c57d on) and the HDMI DSC ones (c67d on).
bool nv_evo_dsc_has_methods(const NvEvoChip& chip);
bool nv_evo_dsc_has_hdmi(const NvEvoChip& chip);

}  // namespace hardware::nv_evo
