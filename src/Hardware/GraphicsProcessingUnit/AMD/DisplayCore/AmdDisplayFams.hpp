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

// Firmware-assisted memory clock switching before FAMS2 (docs/Hardware/AMD/DisplayCore.Sequences.md 6.1 and 6.2): the DCN 3.2 FAMS
// ("FPO") set-up command DMUB_CMD__FW_ASSISTED_MCLK_SWITCH / FAMS_SETUP_FW_CTRL (dmub_rb_cmd_fw_assisted_mclk_switch) and the SubVP
// command HANDLE_SUBVP_CMD with its v2 data (dmub_rb_cmd_fw_assisted_mclk_switch_v2) of DCN 3.2 and 4.0.1, with the SubVP main-pipe
// values (vblank start/end, MALL region, the reduced scale factor, prefetch, prefetch-to-MALL and processing-delay lines), the VBLANK
// pipe values and their DRR range (the 7.4 quirks kept: 15 added to the divisor of the prefetch time, 40 subtracted from the maximum
// vtotal in lines), the prefetch balancing of two SubVP pipes and the global fields. Pure functions over 64-byte slots; the caller
// sends them with AmdDisplayDmub::execute. The inputs are DC's pipe assignment (which pipe is an OTG master, its split pipes, the
// phantom stream SubVP created), which the bandwidth model decides.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

inline constexpr uint8_t kDmubFamsSetupFwCtrl = 0, kDmubHandleSubvpCmd = 2;   // dmub_cmd_fams_type
inline constexpr uint32_t kAmdFamsMaxStreams = 4;          // dmub_cmd_fw_assisted_mclk_switch_config.pipe_data[4]
inline constexpr uint32_t kAmdFamsMaxPipesPerStream = 4;   // pipe_index[4]
inline constexpr uint16_t kAmdFamsVactiveStretchMarginUs = 2000;
inline constexpr uint8_t kAmdFamsMaxRampStep = 1;

// --- 6.1 FAMS (FPO) --------------------------------------------------------------------------------------------------------------

// One pipe of DC's pipe assignment, in pipe order.
struct AmdFamsPipe {
  bool has_stream = false;
  uint8_t stream = 0;             // which stream the pipe shows (any id that is equal for the pipes of one stream)
  bool otg_master = false;        // the head pipe of its stream (no MPC top pipe, no previous ODM pipe); others are its splits
  uint8_t hubp = 0;               // the pipe's HUBP instance
  bool fpo = false;               // the stream's status says FPO is in use for it
  uint32_t pixel_clock_100hz = 0; // the stream's timing (read from the OTG master)
  uint64_t min_refresh_uhz = 0;   // the stream's minimum refresh in micro-hertz
};
struct AmdFamsSetup {
  bool fams_enabled = false;      // the firmware should manage memory p-state
  bool visual_confirm = false;
  ArrayView<const AmdFamsPipe> pipes;
};
// FAMS_SETUP_FW_CTRL (payload 52): fams_enabled, visual_confirm_enabled; vactive_stretch_margin_us = 2000 when enabled and a pipe shows a
// stream without FPO (FPO with VActive); per OTG master whose stream uses FPO, in pipe order: pix_clk_100hz, min_refresh_in_hz rounded
// up, max_ramp_step 1, `pipes` = the index of the last pipe showing the stream (the reference's value: the document does not name this
// field), and pipe_index[] = the HUBP instances, the master first and then every split pipe of its stream in pipe order, with their
// count. BadArgument (slot untouched) for a short slot, more than four FPO streams, more than four pipes in one of them, a minimum
// refresh above 255 Hz, or more than 256 pipes.
[[nodiscard]] AmdDisplayStatus dmub_build_fams_setup(ByteView command64, const AmdFamsSetup& setup);

// --- 6.2 SubVP ---------------------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kAmdSubvpNoPipe = 0xF;
inline constexpr uint32_t kAmdSubvpMaxPipes = 2;              // pipe_data[2]
inline constexpr uint32_t kAmdSubvpPrefetchToMallUs = 15;     // subvp_prefetch_end_to_mall_start_us
inline constexpr uint32_t kAmdSubvpProcessingDelayUs = 15;    // subvp_fw_processing_delay_us
inline constexpr uint32_t kAmdSubvpDrrMarginUs = 100;         // the DRR margin and the vblank-start margin
inline constexpr uint32_t kAmdSubvpDrrMaxVblankMargin = 40;   // subtracted from the maximum vtotal (lines, quirk of 7.4)
inline constexpr uint8_t kAmdSubvpDrrWindowMs = 4;
inline constexpr uint8_t kAmdSubvpPstateAllowWidthUs = 20, kAmdSubvpVerticalIntMarginUs = 30;
// mclk_switch_mode
enum class AmdMclkSwitchMode : uint8_t { None = 0, Fpo = 1, Subvp = 2, Vblank = 3 };

struct AmdSubvpTiming {
  uint32_t pixel_clock_100hz = 0;
  uint32_t h_total = 0, v_total = 0, v_active = 0, v_front_porch = 0;
};
// A SubVP main pipe (an OTG master whose stream is SUBVP_MAIN) and its phantom stream.
struct AmdSubvpMainPipe {
  AmdSubvpTiming main, phantom;
  uint32_t stream_src_height = 0, stream_dst_height = 0, plane_src_height = 0, plane_dst_height = 0;
  uint8_t otg_inst = 0;
  bool drr = false;                       // the stream ignores the MSA timing and runs variable refresh
  uint8_t split_pipe = kAmdSubvpNoPipe;   // the bottom (MPC) pipe, else the next ODM pipe
  uint8_t phantom_otg_inst = 0;
  uint8_t phantom_split_hubp = kAmdSubvpNoPipe;   // the HUBP of the phantom pipe's bottom pipe
};
// Another OTG master with a plane (SUBVP_NONE): it switches in its vertical blank, or by DRR.
struct AmdSubvpVblankPipe {
  AmdSubvpTiming timing;
  uint8_t pipe_index = 0;
  uint32_t vstartup_start = 0;
  bool drr = false;                       // variable refresh with the MSA timing ignored
};
struct AmdSubvpPipe {
  AmdMclkSwitchMode mode = AmdMclkSwitchMode::Subvp;   // Subvp (main) or Vblank
  AmdSubvpMainPipe main;
  AmdSubvpVblankPipe vblank;
};
struct AmdSubvpConfig {
  ArrayView<const AmdSubvpPipe> pipes;    // in pipe order; empty disables SubVP
  uint32_t pstate_change_ns = 0;          // watermark set A's p-state change watermark
  uint32_t dchub_ref_khz = 0;             // the DCHUB reference clock
};

// Times of 6.2 in whole microseconds (the integer divisions round down).
// Prefetch time of the phantom: (v_total - v_front) x h_total x 10^6 / (pixel clock in Hz + 15) (7.4: the 15 us goes to the divisor).
[[nodiscard]] uint64_t amd_subvp_prefetch_us(const AmdSubvpTiming& phantom);
// lines x h_total x 10^6 / pixel clock in Hz.
[[nodiscard]] uint64_t amd_subvp_lines_us(uint64_t lines, const AmdSubvpTiming& timing);
// ceil(us x pixel clock in Hz / (h_total x 10^6)): the prefetch-to-MALL and processing-delay line counts.
[[nodiscard]] uint64_t amd_subvp_us_to_lines_ceil(uint64_t us, const AmdSubvpTiming& timing);
// The scale factor (stream src/dst height) x (plane src/dst height) reduced to lowest terms. False for a zero height or a reduced term
// above 255.
[[nodiscard]] bool amd_subvp_scale_factor(const AmdSubvpMainPipe& pipe, uint8_t* numerator, uint8_t* denominator);
// The DRR range of a VBLANK pipe that runs beside SubVP main pipe `subvp`: minimum = (DRR frame + MALL region + 100 us) in DRR lines;
// maximum = the larger of (SubVP active - prefetch - 15 us - DRR active) / 2 + DRR active and SubVP active - prefetch - MALL region -
// 15 us, in DRR lines, minus 40 (negative differences count as 0). False for a timing with a zero clock or h_total, or one whose products would wrap 64 bits.
struct AmdSubvpDrrRange {
  uint64_t min_vtotal = 0, max_vtotal = 0;
};
[[nodiscard]] bool amd_subvp_drr_range(const AmdSubvpMainPipe& subvp, const AmdSubvpTiming& drr, AmdSubvpDrrRange* range);
// Watermark A in DCHUB reference clocks: ns x kHz / 10^6, at most 0xFFFF.
[[nodiscard]] uint16_t amd_subvp_watermark_a(uint32_t pstate_change_ns, uint32_t dchub_ref_khz);

// HANDLE_SUBVP_CMD (payload 60). Per pipe in order: a SUBVP main pipe's subvp_data or a VBLANK pipe's vblank_data (with the DRR fields
// against the SubVP main pipe of the command when it runs DRR); with two SubVP pipes the one with the shorter prefetch gets
// prefetch-to-MALL lines for 15 us plus the difference; then allow width 20 us, interrupt margin 30 us and watermark A. With no pipe the
// command carries only its header and zeros (it disables SubVP). BadArgument (slot untouched) for a short slot, more than two pipes,
// a VBLANK pipe without a SubVP main pipe in the command, a zero clock or h_total, a front porch at or above v_total, an active
// region past the vertical blank start, a value that does not fit its field, or a mode other than Subvp/Vblank.
[[nodiscard]] AmdDisplayStatus dmub_build_subvp(ByteView command64, const AmdSubvpConfig& config);

}  // namespace hardware::amd_display
