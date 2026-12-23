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

// Display Stream Compression (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.10, rate-control tables in the DscTables companion,
// generated into IntelDisplaySklDscTables.hpp by generate_dsc_tables.py).
//
//   source limits      12.10.1: availability, input bpc, compressed bpp (range, the VESA values below 13, fractional steps on 14+),
//                      DSC minor version, the small joiner / big joiner / ultra joiner bandwidth bounds on the bpp
//   slices             12.10.1: the minimum slice count (eDP panel, sink throughput, 85 % of the CD clock, maximum slice width,
//                      branch limits) and the slice count and engines per pipe chosen from the sink's supported counts
//   parameters         12.10.3: slice width/height with their checks, PPS flags, the rate-control set (computed on 13+, the
//                      recommended tables below 13 and for DSI DSC 1.1 panels), the RC thresholds and the derived VESA values
//   registers          12.10.2: PPS0-10, 16, 17-18 (14+), RC_BUF_THRESH x 4 and RC_RANGE_PARAMETERS x 8 of every engine in use
//                      (transcoder-level DSC A / C for the eDP and DSI transcoders on 11, per pipe otherwise, DSC2 on Battlemage)
//   enable/disable     12.10.4: DSS_CTL2 engine enables, the small joiner bit of DSS_CTL1 (the big/ultra/uncompressed joiner
//                      bits are IntelDisplaySklTranscoder::write_joiner's), both registers cleared after the transcoder is off
//   sink               the 128-byte VESA picture parameter set and its PPS SDP header (12.16.6 sends it), the minimum CD clock
//
// DSC A/C PPS registers 16-18 are at 0x6B200 + 4 x (n + 12) (after the RC registers of the block), a fact the document leaves open
// (status file). The 128-byte PPS layout is the VESA DSC 1.2a one. Free functions are pure; IntelDisplaySklDsc only writes registers
// and is used under the mode-set lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDscTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] DscStatus : uint8_t {
  Ok,
  NotSupported,        // no DSC on this part (version below 11, or fused off)
  BadBpc,              // input bpc outside the source's range
  BadBpp,              // compressed bpp outside the source's range or step
  BadFormat,           // native 4:2:0 below version 14
  BadSliceCount,       // no slice count fits the sink, the width and the engines
  SliceTooSmall,       // slice width x height below 15000 (30000 for 4:2:0), or an odd 4:2:0 slice
  SliceTooTall,        // slice height above 4095 (4094 for 4:2:0)
  NoRcParameters,      // no recommended rate-control set for this bpp/bpc (below 13), or a bpp outside the QP tables (13+)
  RcOutOfRange,        // a derived value does not fit its PPS field (final offset >= model size, scale intervals, delays)
  BranchLimit,         // a branch device's throughput or line width is exceeded
  NoEngine,            // version 11 pipe A, or transcoder A, has no DSC engine
  NoSuchPipe,
  DeviceNotAnswering,
};
const char* dsc_status_name(DscStatus status);

enum class DscOutput : uint8_t { Rgb, Ycbcr444, Ycbcr420 };

// ------------------------------------------------------------------ source limits (12.10.1)
[[nodiscard]] bool dsc_supported(const DisplayInfo& info);
[[nodiscard]] bool dsc_bpc_supported(const DisplayInfo& info, uint8_t bpc);
// The source's DSC minor version (1 below 14, 2 from 14).
[[nodiscard]] uint8_t dsc_source_minor(const DisplayInfo& info);
// Compressed bpp in 1/16 units (the target bpp, not doubled for 4:2:0). `sink_step_x16` is the sink's bpp increment in 1/16 units
// (1 = 1/16 ... 16 = whole bits); version 14+ takes fractional values in that step.
[[nodiscard]] bool dsc_bpp_supported(const DisplayInfo& info, uint32_t bpp_x16, uint32_t sink_step_x16);
// The highest compressed bpp (1/16 units) the joiners carry: the small joiner RAM for `joined_pipes` (1, 2 or 4), the big joiner
// interface when joined (`clock_khz` the mode clock with FEC overhead), the ultra joiner with 4 pipes. 0 when the inputs are invalid.
[[nodiscard]] uint32_t dsc_max_bpp_x16(const DisplayInfo& info, uint32_t hdisplay, uint8_t joined_pipes, uint32_t clock_khz,
                                       uint32_t max_cdclk_khz);

// ------------------------------------------------------------------ slices (12.10.1)
struct DscSliceRequest {
  uint32_t clock_khz = 0, hdisplay = 0;
  uint32_t max_cdclk_khz = 0;
  uint8_t joined_pipes = 1;            // 1, 2 or 4
  bool edp = false;
  uint8_t edp_max_slices = 0;          // eDP: the panel's maximum slice count
  uint32_t sink_slice_throughput_khz = 0;   // DP: pixels per second per slice, in kHz
  uint32_t sink_max_slice_width = 0;
  uint32_t sink_slice_mask = 0;        // bit n: the sink decodes n slices per line (n < 32)
  uint32_t branch_throughput_khz = 0;  // 0: no branch limit
  uint32_t branch_max_line_width = 0;  // 0: no branch limit
};
// The minimum slice count of 12.10.1 (0 with a failure status).
[[nodiscard]] DscStatus dsc_min_slices(const DscSliceRequest& request, uint32_t* slices);
// The engines per pipe a slice count needs with `joined_pipes`: 1 (one slice per pipe), 2 (2 or 4 slices per pipe), 3 (3 slices per
// pipe, Battlemage ultra joiner only); 0 when the count cannot be split that way (or joined pipes would get one slice each).
[[nodiscard]] uint8_t dsc_engines_per_pipe(const DisplayInfo& info, uint32_t slices, uint8_t joined_pipes);
// The smallest slice count at or above the minimum that the sink decodes, divides hdisplay and the engines can split.
[[nodiscard]] DscStatus dsc_choose_slices(const DisplayInfo& info, const DscSliceRequest& request, uint32_t* slices,
                                          uint8_t* engines_per_pipe);

// ------------------------------------------------------------------ parameters (12.10.3)
struct DscInput {
  uint32_t width = 0, height = 0;   // active
  uint8_t bpc = 8;                  // input bits per component (pipe bpp / 3)
  uint32_t bpp_x16 = 0;             // compressed target bpp in 1/16 units
  DscOutput output = DscOutput::Rgb;
  uint32_t slices = 1;              // per line
  uint8_t engines_per_pipe = 1;
  uint8_t joined_pipes = 1;
  uint8_t sink_minor = 1;           // the sink's DSC minor version
  uint8_t line_buf_depth = 13;      // DP: the sink's depth (capped at 13); DSI: the VBT's (used as is)
  bool block_prediction = false;    // the sink supports it
  bool dsi = false;
  uint32_t vbt_slice_height = 0;    // DSI / eDP: from the VBT (0: computed)
};

struct DscConfig {
  uint8_t version_minor = 1, bpc = 8, line_buf_depth = 0;
  bool block_prediction = false, convert_rgb = false, simple_422 = false, native_420 = false, native_422 = false, vbr = false;
  uint16_t bits_per_pixel = 0;      // 1/16 units as in the PPS (doubled for native 4:2:0)
  uint16_t pic_width = 0, pic_height = 0, slice_width = 0, slice_height = 0, slice_chunk_size = 0;
  uint16_t initial_xmit_delay = 0, initial_dec_delay = 0;
  uint8_t initial_scale_value = 0;
  uint16_t scale_increment_interval = 0, scale_decrement_interval = 0;
  uint8_t first_line_bpg_offset = 0;
  uint16_t nfl_bpg_offset = 0, slice_bpg_offset = 0, initial_offset = 0, final_offset = 0;
  uint8_t flatness_min_qp = 0, flatness_max_qp = 0;
  uint16_t rc_model_size = 0;
  uint8_t rc_edge_factor = 0, rc_quant_incr_limit0 = 0, rc_quant_incr_limit1 = 0, rc_tgt_offset_high = 0, rc_tgt_offset_low = 0;
  uint16_t rc_buf_thresh[14] = {};  // in bits / 64
  dsc::DscRangeEntry rc_range[15] = {};
  uint8_t second_line_bpg_offset = 0;
  uint16_t nsl_bpg_offset = 0, second_line_offset_adj = 0;
  uint8_t mux_word_size = 0;
  uint32_t slices = 0;              // per line
  uint8_t engines_per_pipe = 1, joined_pipes = 1;
  uint32_t engines() const { return uint32_t(engines_per_pipe) * joined_pipes; }
};

// The DP slice height: the smallest even divisor of the height from 108 up, else 2.
[[nodiscard]] uint32_t dsc_dp_slice_height(uint32_t height);
// Every field of the configuration.
[[nodiscard]] DscStatus dsc_compute(const DisplayInfo& info, const DscInput& input, DscConfig* out);

// ------------------------------------------------------------------ registers (12.10.2)
struct DscRegisters {
  uint32_t pps[19] = {};        // PPS0-10 and 16-18 (11-15 unused; 17-18 written on 14+ only)
  uint32_t rc_buf_thresh[4] = {};   // _0, _0_UDW, _1, _1_UDW
  uint32_t rc_range[8] = {};        // _0, _0_UDW, _1, _1_UDW, ... _3_UDW
};
[[nodiscard]] DscRegisters dsc_registers(const DisplayInfo& info, const DscConfig& config);

// ------------------------------------------------------------------ the sink (12.10.4, 12.16.6)
// The sink's DSC capability block, DPCD 0x060-0x06F (DisplayPort 1.4 / VESA layout; the document only names the fields it uses).
struct DscSinkCaps {
  bool supported = false;
  uint8_t major = 0, minor = 0;
  uint32_t slice_mask = 0;            // bit n: n slices per line (1, 2, 4, 6, 8, 10, 12, 16, 20, 24)
  uint8_t line_buf_depth = 0;         // bits (8 to 16)
  bool block_prediction = false;
  uint32_t max_bpp_x16 = 0;           // 0: no limit given
  bool rgb = false, ycbcr444 = false, simple_422 = false, native_422 = false, native_420 = false;
  uint8_t bpc_mask = 0;               // bit 0: 8 bpc, bit 1: 10, bit 2: 12
  uint32_t throughput_444_khz = 0, throughput_422_420_khz = 0;   // per slice, 0: not given
  uint32_t max_slice_width = 0;
  uint8_t bpp_step_x16 = 0;           // the bpp increment in 1/16 units (1, 2, 4, 8, 16)
};
inline constexpr uint32_t kDpcdDscCaps = 0x060, kDpcdDscCapsBytes = 16, kDpcdDscEnable = 0x160;
// Decodes the 16 bytes; false for a short block or a reserved encoding (line buffer depth, bpp increment).
[[nodiscard]] bool dsc_parse_sink_caps(ConstByteView dpcd, DscSinkCaps* out);
[[nodiscard]] bool dsc_read_sink_caps(IDpcdAux& aux, DscSinkCaps* out);
// DPCD 0x160 bit 0: the sink decompresses (set before link training, cleared after the link is off).
[[nodiscard]] bool dsc_sink_enable(IDpcdAux& aux, bool enable);

inline constexpr uint32_t kDscPpsBytes = 128, kDscPpsSdpBytes = 4 + kDscPpsBytes;
// The VESA picture parameter set; false if `out` is shorter than 128 bytes.
[[nodiscard]] bool dsc_pps_payload(const DscConfig& config, ArrayView<uint8_t> out);
// Header bytes 0x00, 0x10, 0x7F, 0x00 and the payload.
[[nodiscard]] bool dsc_pps_sdp(const DscConfig& config, ArrayView<uint8_t> out);

// The minimum CD clock (kHz) the compressed pipes need (12.10.1, 12.8.1): the bubble-adjusted pixel rate over the engines in use and,
// with a joiner, the interface bound. `pixel_rate_khz` is the pipe set's pixel rate, `clock_khz` the FEC-adjusted mode clock.
[[nodiscard]] uint32_t dsc_min_cdclk_khz(const DisplayInfo& info, const DscConfig& config, uint32_t pixel_rate_khz, uint32_t htotal,
                                         uint32_t clock_khz);

// ------------------------------------------------------------------ engines (12.10.2, 12.10.4)
class IntelDisplaySklDsc {
 public:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  IntelDisplaySklDsc(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  // Whether `transcoder` on `pipe` uses the version 11 transcoder-level engines (DSC A and C).
  [[nodiscard]] bool transcoder_engines(uint8_t transcoder) const;
  // Register offsets of engine `engine` (0, 1, 2) for `pipe` / `transcoder`; kNone where there is none.
  [[nodiscard]] uint32_t pps_offset(uint8_t pipe, uint8_t transcoder, uint8_t engine, uint32_t pps) const;
  [[nodiscard]] uint32_t rc_buf_thresh_offset(uint8_t pipe, uint8_t transcoder, uint8_t engine, uint32_t index) const;
  [[nodiscard]] uint32_t rc_range_offset(uint8_t pipe, uint8_t transcoder, uint8_t engine, uint32_t index) const;
  [[nodiscard]] uint32_t dss_ctl1(uint8_t pipe, uint8_t transcoder) const;
  [[nodiscard]] uint32_t dss_ctl2(uint8_t pipe, uint8_t transcoder) const;

  // Step 3 of the mode-set on one pipe of the set: every PPS and RC register of the engines in use, then DSS_CTL2 and the small
  // joiner bit of DSS_CTL1.
  [[nodiscard]] DscStatus enable(uint8_t pipe, uint8_t transcoder, const DscConfig& config);
  // After the transcoder is off: both control registers 0.
  void disable(uint8_t pipe, uint8_t transcoder);
  // Whether the engines of a pipe are on (DSS_CTL2 engine 0), for the firmware take-over (7.2).
  [[nodiscard]] bool enabled(uint8_t pipe, uint8_t transcoder);

 private:
  driver::IRegisterSpace& r_;
  const DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl
