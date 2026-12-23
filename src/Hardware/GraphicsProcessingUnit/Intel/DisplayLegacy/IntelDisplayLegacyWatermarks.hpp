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

// Display FIFO watermarks and memory self-refresh (docs/Hardware/Intel/DisplayLegacy.md sections 12.19 and 15.3):
//   - Gen2, Gen3 and Pineview: the DSPARB FIFO split, the plane watermarks of FW_BLC, the CxSR watermark, Pineview's four
//     self-refresh values from the latency table;
//   - i965: the fixed plane watermarks and the self-refresh values;
//   - G4x: the normal, self-refresh and HPLL-off levels with the TLB miss allowance and the FBC watermarks;
//   - Ironlake to Broadwell: the latencies from MLTR/SSKPD, the level 0 and LP1 to LP3 values with their maxima, the 5/6 data
//     partition, the write order of the LP registers and WM_LINETIME;
//   - turning CxSR on and off on every platform that has it.
//
// The compute_* functions are pure: the state of the pipes in, the register values out, so every rule is tested on its own. The
// write_* functions program the values in the document's order. The caller turns CxSR off (and waits for a vblank) before a change
// that shrinks a FIFO or adds a pipe, and turns it on again afterwards when the new plan allows it (section 15.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// One plane of a pipe as the watermarks see it.
struct WmPlane {
  bool enabled = false;
  uint32_t width = 0;       // source width in pixels (cursor: the cursor width)
  uint8_t cpp = 4;          // bytes per pixel
};

// One pipe: its pixel rate (after panel fitter downscaling) and line length, and its planes.
struct WmPipe {
  bool active = false;
  uint32_t pixel_rate_khz = 0;
  uint32_t htotal = 0;
  WmPlane primary;
  WmPlane sprite;            // G4x video sprite, Ironlake+ sprite
  WmPlane cursor;
  bool primary_tiled = true; // i915GM: no CxSR with a linear framebuffer
  bool sprite_scaled = false;
  bool fbc = false;          // frame buffer compression runs on this pipe's primary
};

namespace wm {
// Method 1: bytes fetched during the latency, ceil(clock * cpp * latency / 10000), latency in 0.1 us.
[[nodiscard]] uint64_t method1(uint32_t clock_khz, uint32_t cpp, uint32_t latency_01us);
// Method 2: whole lines, (latency * clock / (htotal * 10000) + 1) * width * cpp. 0 when htotal is 0.
[[nodiscard]] uint64_t method2(uint32_t clock_khz, uint32_t htotal, uint32_t width, uint32_t cpp, uint32_t latency_01us);

// One parameter set of the Gen2/Gen3/Pineview/i965 table.
struct FifoParameters {
  uint16_t fifo_size;
  uint16_t max_wm;
  uint16_t default_wm;
  uint8_t guard;
  uint8_t cacheline;
};
inline constexpr FifoParameters kI945{127, 63, 1, 2, 64};
inline constexpr FifoParameters kI915{95, 63, 1, 2, 64};
inline constexpr FifoParameters kI830PlaneA{127, 63, 1, 2, 32};
inline constexpr FifoParameters kI830PlanesBC{127, 31, 1, 2, 32};
inline constexpr FifoParameters kI845{95, 63, 1, 2, 32};
inline constexpr FifoParameters kPineviewDisplay{512, 511, 63, 10, 64};
inline constexpr FifoParameters kPineviewDisplayHpllOff{512, 511, 0, 10, 64};
inline constexpr FifoParameters kPineviewCursor{64, 63, 0, 5, 64};
inline constexpr FifoParameters kI965Cursor{64, 32, 8, 2, 64};

// wm = fifo_size - (ceil(method1 / cacheline) + guard), clamped to max_wm, default_wm when not positive, at least 8.
[[nodiscard]] uint32_t gmch_plane_wm(uint32_t clock_khz, const FifoParameters& parameters, uint32_t fifo_size, uint32_t cpp,
                                     uint32_t latency_01us);
// The FIFO entries of plane 0 (A) or 1 (B) from DSPARB: Gen3 7-bit fields, i830/i85x 9-bit fields, i845G/i865G plane A only.
[[nodiscard]] uint32_t gmch_fifo_size(Platform platform, uint32_t dsparb, uint8_t plane);
}  // namespace wm

// --- Register writes produced by the compute functions

struct WmRegisterWrite {
  reg::Reg reg;
  uint32_t value;
  uint32_t mask;     // the bits written; a mask other than all ones is a read-modify-write
  uint8_t index;     // instance of the register (pipe)
};

struct WmPlan {
  static constexpr uint32_t kMaxWrites = 16;
  WmRegisterWrite writes[kMaxWrites]{};
  uint8_t count = 0;
  bool cxsr = false;           // self-refresh may be enabled with these values
  bool level0_overflow = false;  // some active plane's level 0 value did not fit and was clamped (the mode should be refused)

  void add(const reg::Reg& r, uint32_t value, uint32_t mask = 0xFFFFFFFFu, uint8_t index = 0) {
    if (count < kMaxWrites) writes[count++] = WmRegisterWrite{r, value, mask, index};
  }
};

// --- Gen2, Gen3, Pineview, i965 (section 12.19)

// The Pineview latency row for the memory configuration (DisplayLegacy.Tables.md table 3); empty when no row matches.
[[nodiscard]] Optional<tables::PineviewLatency> pineview_latency(bool desktop, bool ddr3, uint32_t fsb_mhz, uint32_t memory_mhz);

// Section 12.19: the watermarks of i830 to G33, Pineview and i965G/i965GM for up to two pipes. `dsparb` is the FIFO split as read
// (i830 to G33). `pineview` is the latency row (Pineview only; without one CxSR stays off). Empty for any other platform.
[[nodiscard]] Optional<WmPlan> compute_gmch_watermarks(Platform platform, ArrayView<const WmPipe> pipes, uint32_t dsparb,
                                                      const tables::PineviewLatency* pineview);

// --- G4x (section 12.19)

enum class G4xLevel : uint8_t { Normal, SelfRefresh, HpllOff };
struct G4xPlaneValues {
  uint16_t primary = 0, sprite = 0, cursor = 0;
};
// The value of one plane at one level, or empty when it does not fit the level's FIFO.
[[nodiscard]] Optional<uint16_t> g4x_plane_wm(const WmPipe& pipe, uint8_t plane /* 0 primary, 1 sprite, 2 cursor */, G4xLevel level);
// The FBC watermark (in lines) from the primary watermark of a level, or empty when it exceeds 7 (SR) or 15 (HPLL).
[[nodiscard]] Optional<uint16_t> g4x_fbc_wm(const WmPipe& pipe, uint16_t primary_wm, G4xLevel level);
[[nodiscard]] Optional<WmPlan> compute_g4x_watermarks(ArrayView<const WmPipe> pipes);

// --- Ironlake to Broadwell (section 12.19)

// Latencies of every level, in 0.1 us (levels 1 and up already multiplied by 5), and the raw value of each level as the latency field
// of the LP registers wants it on Ironlake to Ivy Bridge.
struct IlkLatencies {
  uint16_t primary[5]{};
  uint16_t sprite[5]{};
  uint16_t cursor[5]{};
  uint8_t raw[5]{};
  uint8_t levels = 0;   // usable levels including level 0 (Ironlake 3, Sandy Bridge 3, Ivy Bridge 4, Haswell/Broadwell 4 or 5)
};
// Decodes the latency registers: `mltr` (MLTR_ILK, Ironlake) or `sskpd` (SSKPD: 32 bits on Sandy/Ivy Bridge, 64 on Haswell/Broadwell).
[[nodiscard]] Optional<IlkLatencies> decode_ilk_latencies(Platform platform, uint16_t mltr, uint64_t sskpd);
[[nodiscard]] Optional<IlkLatencies> read_ilk_latencies(const DisplayIo& io);

struct IlkLevel {
  bool enable = false;
  uint16_t primary = 0, sprite = 0, cursor = 0, fbc = 0;
};
// The register maximum of each plane type at a level (section 12.19 "Register limits").
struct IlkMaxima {
  uint16_t primary = 0, sprite = 0, cursor = 0, fbc = 0;
};
[[nodiscard]] IlkMaxima ilk_maxima(const Chip& chip, uint8_t level, uint32_t active_pipes, bool sprites_enabled, bool partition_5_6);
// The values of one pipe at one level (not checked against the maxima; `enable` false when the latency is 0).
[[nodiscard]] IlkLevel ilk_pipe_level(const IlkLatencies& latencies, uint8_t level, const WmPipe& pipe);

struct IlkWatermarks {
  uint32_t wm0[3]{};          // WM0_PIPE_ILK per pipe
  uint32_t lp[3]{};           // WM1_LP, WM2_LP, WM3_LP
  uint32_t lp_sprite[3]{};    // WM1S_LP, WM2S_LP, WM3S_LP
  bool fbc_wm_disabled = true;
  bool partition_5_6 = false;
  bool level0_overflow = false;
  uint8_t lp_levels[3]{};     // the level each LP register holds (1, 2, 3 or 1, 3, 4)
};
// Empty when there are more pipes than the platform has or the platform is not Ironlake to Broadwell.
[[nodiscard]] Optional<IlkWatermarks> compute_ilk_watermarks(const Chip& chip, const IlkLatencies& latencies, ArrayView<const WmPipe> pipes);
// The write order of section 12.19 against what the registers hold now: LP enables off (3, 2, 1) where an LP register changes,
// WM0 of each changed pipe, the partition bit, DISP_ARB_CTL, the sprite LP registers, the LP registers.
[[nodiscard]] DisplayStatus write_ilk_watermarks(const DisplayIo& io, const IlkWatermarks& watermarks);

// WM_LINETIME(pipe) on Haswell/Broadwell: line time in 1/8 us of the pipe (bits 8:0) and at the CDCLK for IPS (bits 24:16).
[[nodiscard]] uint32_t linetime_value(uint32_t htotal, uint32_t pixel_rate_khz, uint32_t cdclk_khz);
[[nodiscard]] DisplayStatus write_linetime(const DisplayIo& io, uint8_t pipe, uint32_t htotal, uint32_t pixel_rate_khz, uint32_t cdclk_khz);

// --- Applying a GMCH or G4x plan, and CxSR (section 15.3)

// Writes the plan's registers in order (read-modify-write where the mask asks for it). CxSR is not touched: see set_cxsr.
[[nodiscard]] DisplayStatus write_watermark_plan(const DisplayIo& io, const WmPlan& plan);
// Turns memory self-refresh on or off: i945G/i945GM FW_BLC_SELF masked bit 15, i915GM INSTPM masked bit 12, i965GM and G4x
// FW_BLC_SELF bit 15, Pineview DSPFW3 bit 30, Valleyview/Cherryview FW_BLC_SELF_VLV bit 15. `was_enabled` receives the previous
// state: when it was on and is turned off, the caller waits for a vblank before shrinking a FIFO. WrongPlatform where there is no
// CxSR.
[[nodiscard]] DisplayStatus set_cxsr(const DisplayIo& io, bool enable, bool* was_enabled = nullptr);
[[nodiscard]] bool has_cxsr(Platform platform);

}  // namespace hardware::intel_display_legacy
