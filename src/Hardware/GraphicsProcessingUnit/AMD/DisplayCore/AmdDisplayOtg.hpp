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

// The DCN timing generator (OTG/OPTC, docs/Hardware/AMD/DisplayCore.md sections 6, 12.2, 14, 15.6; DCN 6.0 from DisplayCore.Dcn60.md
// section 12): the update lock, timing and VTG programming, enable and the three disable forms, blanking, the OTG and OPTC clocks,
// variable refresh with the manual trigger, the static-screen mask, ODM combine, synchronising OTGs, the OTG interrupts and the
// position read-back used for hang detection. One object serves every OTG of the engine; it keeps no per-OTG state, so calls on
// different OTGs may run on different threads as long as each OTG has one caller (the registers of one OTG are not shared).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// The signal a stream drives: decides OTG_START_POINT_CNTL and OTG_FIELD_NUMBER_CNTL (12.2.1 step 7).
enum class AmdDisplaySignal : uint8_t { DisplayPort, DisplayPortMst, Edp, Hdmi, HdmiFrl, Dvi, Virtual };
[[nodiscard]] constexpr bool amd_display_signal_is_dp(AmdDisplaySignal s) {
  return s == AmdDisplaySignal::DisplayPort || s == AmdDisplaySignal::DisplayPortMst || s == AmdDisplaySignal::Edp;
}

enum class AmdDisplayPixelEncoding : uint8_t { Rgb, YCbCr444, YCbCr422, YCbCr420 };

// A timing as a mode describes it (pixels and lines; totals include everything).
struct AmdDisplayTiming {
  uint32_t h_total = 0, h_active = 0, h_front_porch = 0, h_sync_width = 0, h_border_left = 0, h_border_right = 0;
  uint32_t v_total = 0, v_active = 0, v_front_porch = 0, v_sync_width = 0, v_border_top = 0, v_border_bottom = 0;
  bool h_sync_negative = false, v_sync_negative = false, interlaced = false;
  AmdDisplayPixelEncoding encoding = AmdDisplayPixelEncoding::Rgb;
  AmdDisplaySignal signal = AmdDisplaySignal::DisplayPort;
  uint8_t odm_segments = 1;            // 1, 2, 3 (DCN 4.0.1 and 6.0 only) or 4 OPPs feeding the OTG
  bool two_pixels_per_clock = false;   // 4:2:0 always; 4:2:2 over HDMI/DP in two-pixel mode, as the stream encoder runs it
};

// Global sync from the bandwidth model (12.2.1 step 8). VSTARTUP_START must not be 0.
struct AmdDisplayGlobalSync {
  uint32_t vstartup_start = 0, vupdate_offset = 0, vupdate_width = 0, vready_offset = 0;
};

// The register values 12.2.1 derives from a timing (computed by amd_display_otg_timing_values, written by program_timing).
struct AmdDisplayOtgTimingValues {
  uint32_t h_total_minus_1, h_blank_start, h_blank_end, h_sync_end;
  uint32_t v_total_minus_1, v_blank_start, v_blank_end, v_sync_end, v_front_porch;
  uint32_t vtg_fp2, vtg_vcount_init;
  uint32_t h_div_mode;                 // 0 none, 1 by 2, 3 by 4
  uint32_t data_format;                // OPTC_DATA_FORMAT: 0 4:4:4, 1 4:2:2, 2 4:2:0
};
// The arithmetic of 12.2.1 (front-porch minimum, blank positions, VTG FP2 and VCOUNT_INIT: the DCN 6.0 form of DisplayCore.Dcn60.md 12
// for DCN 6.0, section 12.2.1 step 9 otherwise; the horizontal divide). BadArgument when the timing is inconsistent (porches and syncs
// that do not fit the totals, a back porch shorter than the sync, VSTARTUP 0, ODM 3:1 before DCN 4.0.1, by-4 on DCN 1/2), or below the
// DCN 6.0 limits (horizontal blank 32, vertical blank 3 or 5 interlaced, HSYNC 4, VSYNC 1).
[[nodiscard]] AmdDisplayStatus amd_display_otg_timing_values(AmdDisplayVersion version, const AmdDisplayTiming& timing,
                                                             const AmdDisplayGlobalSync& sync, AmdDisplayOtgTimingValues* out);

// Variable refresh (12.2.3).
struct AmdDisplayDrr {
  uint32_t v_total_min = 0, v_total_max = 0;   // lines (not minus one)
  uint32_t v_total_mid = 0;                    // 0: no mid-frame step
  uint32_t mid_frame_count = 0;                // OTG_VTOTAL_MID_FRAME_NUM when v_total_mid is set
};

// The OTG interrupts of section 14 (DCN).
enum class AmdDisplayOtgInterrupt : uint8_t { VStartup, VUpdateNoLock, VerticalLine0 };

// ODM memory selection of 12.2.4, as a pure function: the OPTC_MEM_SEL mask for these OPPs. 0 when the version gives no rule.
[[nodiscard]] uint32_t amd_display_odm_memory_mask(AmdDisplayVersion version, ArrayView<const uint8_t> opps, uint32_t h_active);

class AmdDisplayOtg {
 public:
  AmdDisplayOtg(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version), group_(amd_dcn_group(version)) {}

  // Section 6: take this OTG's update lock (OTG_MASTER_UPDATE_LOCK_SEL = otg, LOCK = 1, UPDATE_LOCK_STATUS polled every 1 us up to 10
  // times; the reference driver carries on when it does not appear, so `*acknowledged`, if given, says whether it did) and release it.
  [[nodiscard]] AmdDisplayStatus lock(uint32_t otg, bool* acknowledged = nullptr);
  [[nodiscard]] AmdDisplayStatus unlock(uint32_t otg);

  // 12.2.1 steps 1 to 11 (the OTG is not enabled here).
  [[nodiscard]] AmdDisplayStatus program_timing(uint32_t otg, const AmdDisplayTiming& timing, const AmdDisplayGlobalSync& sync);

  // 7.3 step 4: OPTC input clock then OTG clock, each waited for (1 us x 1000).
  [[nodiscard]] AmdDisplayStatus enable_clocks(uint32_t otg);
  // 12.2.2: clear the underflow, then OTG clock and OPTC input clock off (gating allowed).
  [[nodiscard]] AmdDisplayStatus disable_clocks(uint32_t otg);

  // 12.2.2 enable: the OPP source when there is no ODM (OPTC_SEG0_SRC_SEL, OPTC_SRC_SEL on DCN 1.x; skipped for `opp` = 0xFF when
  // set_odm already routed the OPPs), VTG0_ENABLE = 1, then OTG_CONTROL {DISABLE_POINT_CNTL 3 (DCN 1.0 to 3.0.x) or 2 (3.1+), MASTER_EN}.
  [[nodiscard]] AmdDisplayStatus enable(uint32_t otg, uint32_t opp);
  // 12.2.2 disable: the DCN 1.x to 3.0 form or the DCN 3.1+ form (ODM routing and memory cleared, OTG_BUSY up to 100 ms, 150 ms on
  // DCN 3.2; DCN 3.1.x also clears the underflow and OTG_AUTO_FORCE_VSYNC_MODE).
  [[nodiscard]] AmdDisplayStatus disable(uint32_t otg);
  // 12.2.2 immediate disable (DCN 3.1+): stop without touching the ODM routing.
  [[nodiscard]] AmdDisplayStatus disable_immediately(uint32_t otg);
  // Whether the OTG runs (OTG_CONTROL.OTG_MASTER_EN).
  [[nodiscard]] AmdDisplayStatus running(uint32_t otg, bool* on);

  // 12.2.2 blank through the OTG (applied at once) and unblank (with the underflow cleared).
  [[nodiscard]] AmdDisplayStatus set_blank(uint32_t otg, bool blank);
  // OTG_BLACK_COLOR (10-bit components) shown while blanked.
  [[nodiscard]] AmdDisplayStatus set_black_color(uint32_t otg, uint16_t r_cr, uint16_t g_y, uint16_t b_cb);

  // 12.2.3: DRR range (and the optional mid-frame step). clear_drr returns to a fixed `v_total`.
  [[nodiscard]] AmdDisplayStatus set_drr(uint32_t otg, const AmdDisplayDrr& drr);
  [[nodiscard]] AmdDisplayStatus clear_drr(uint32_t otg, uint32_t v_total);
  // 12.2.3 manual trigger set-up (trigger A from manual flow control) and firing.
  [[nodiscard]] AmdDisplayStatus setup_manual_trigger(uint32_t otg);
  [[nodiscard]] AmdDisplayStatus manual_trigger(uint32_t otg);
  // 12.2.3 static screen: event mask (bit 8 refused) and frame count (<= 255).
  [[nodiscard]] AmdDisplayStatus set_static_screen(uint32_t otg, uint32_t event_mask, uint32_t frames);

  // 12.2.4: route two, three (DCN 4.0.1, 6.0) or four OPPs into the OTG, with the slice width (and the last slice's for 3:1).
  [[nodiscard]] AmdDisplayStatus set_odm(uint32_t otg, ArrayView<const uint8_t> opps, uint32_t h_active, uint32_t segment_width,
                                         uint32_t last_segment_width = 0);
  // 12.2.4 DSC fields of the OTG: OPTC_DSC_MODE (0 off, 1 4:4:4 / simple 4:2:2, 2 native 4:2:x), bytes per pixel (U3.28), slice width.
  [[nodiscard]] AmdDisplayStatus set_dsc(uint32_t otg, uint32_t dsc_mode, uint32_t bytes_per_pixel_u3_28, uint32_t slice_width);

  // 12.2.5: restart `slave`'s counters at `master`'s vsync, wait for the reset (OTG_FORCE_COUNT_NOW_OCCURRED, every 1 us up to
  // timeout_us: the document gives no limit, a frame or two of the master is the caller's choice), then clear the trigger and the
  // mode. `master_vsync_negative` picks the falling edge. On a timeout the trigger is cleared all the same.
  [[nodiscard]] AmdDisplayStatus synchronize(uint32_t slave, uint32_t master, bool master_vsync_negative, uint64_t timeout_us);

  // Section 14 (DCN): enable or disable one OTG interrupt, and acknowledge it.
  [[nodiscard]] AmdDisplayStatus set_interrupt(uint32_t otg, AmdDisplayOtgInterrupt which, bool enable);
  [[nodiscard]] AmdDisplayStatus acknowledge_interrupt(uint32_t otg, AmdDisplayOtgInterrupt which);
  // OTG_VERTICAL_INTERRUPT0_POSITION: the line window of vertical interrupt 0.
  [[nodiscard]] AmdDisplayStatus set_vertical_line0(uint32_t otg, uint32_t line_start, uint32_t line_end);

  // Position and frame counter; 15.6 hang detection: whether the position changes within `frame_us` (one frame).
  [[nodiscard]] AmdDisplayStatus position(uint32_t otg, uint32_t* horizontal, uint32_t* vertical);
  [[nodiscard]] AmdDisplayStatus frame_count(uint32_t otg, uint32_t* count);
  [[nodiscard]] AmdDisplayStatus moving(uint32_t otg, uint64_t frame_us, bool* moves);
  // 12.4 / 7.2: OPTC underflow status and its clear.
  [[nodiscard]] AmdDisplayStatus underflow(uint32_t otg, bool* occurred);
  [[nodiscard]] AmdDisplayStatus clear_underflow(uint32_t otg);

 private:
  [[nodiscard]] AmdDisplayStatus wait_not_busy(uint32_t otg);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
  AmdDcnGroup group_;
};

}  // namespace hardware::amd_display
