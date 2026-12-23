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

// Display FIFO watermarks and memory-controller priority of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 12.5 and
// R300.Bandwidth.md): the 20.12 fixed-point arithmetic of the companion (rounding multiplication and division, 32-bit wrap), the
// display priority, the legacy critical points with the memory timings and latencies (R300 and R400 groups, RS400/RS480 with their
// fixed request registers), the AVIVO line-buffer split, request FIFO depth, latency tolerance and priority marks of RV515 and the R520
// group, the RS690/RS740 variant with the HyperTransport / sideport bandwidth inputs, and the partial RS600 form.
//
// The computation is split into pure functions of the inputs and register values (tested against the companion's formulas) and one
// update call that reads the memory registers and writes the results. Run it after every mode set, clock change and resume.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"

namespace hardware::amd_r300 {

// Unsigned 20.12 fixed point in 32 bits (R300.Bandwidth.md 0): multiplication and division round to nearest; results wrap at 32 bits
// as in the reference. A division by zero saturates to all ones (the inputs are checked so that it does not happen).
namespace fx {
constexpr uint32_t k(uint32_t integer) { return integer << 12; }
constexpr uint32_t mul(uint32_t a, uint32_t b) { return static_cast<uint32_t>((uint64_t{a} * b + 2048) >> 12); }
constexpr uint32_t div(uint32_t a, uint32_t b) {
  return b == 0 ? 0xFFFFFFFFu : static_cast<uint32_t>(((uint64_t{a} << 13) / b + 1) >> 1);
}
constexpr uint32_t trunc(uint32_t a) { return a >> 12; }
constexpr uint32_t ceil(uint32_t a) { return (a + 0xFFFu) & 0xFFFFF000u; }   // still fixed point
inline constexpr uint32_t kHalf = 2048, kPoint8 = 3277, kAgpStep = (16u << 12) + 2731;   // 0.5, 0.8, 16.666
}  // namespace fx

namespace bw_reg {
inline constexpr uint32_t kMemCntl = 0x0140, kMemTimingCntl = 0x0144, kMemSdramModeReg = 0x0158, kMcReadCntlAb = 0x017C;
inline constexpr uint32_t kMcInitMiscLatTimer = 0x0180, kMcIndIndex = 0x01F8, kMcIndData = 0x01FC, kMcReadCntlCd = 0x24;
inline constexpr uint32_t kGrphBufferCntl = 0x02F0, kGrph2BufferCntl = 0x03F0;
inline constexpr uint32_t kRs400Disp2ReqCntl1 = 0x0E30, kRs400Disp2ReqCntl2 = 0x0E34, kRs400DmifMemCntl1 = 0x0E38;
inline constexpr uint32_t kRs400Disp1ReqCntl1 = 0x0E3C;
inline constexpr uint32_t kDcLbMemorySplit = 0x6520, kD1ModePriorityA = 0x6548, kD1ModePriorityB = 0x654C, kDcpControl = 0x6C9C;
inline constexpr uint32_t kD2ModePriorityA = 0x6D48, kD2ModePriorityB = 0x6D4C, kLbMaxReqOutstanding = 0x6D58;
inline constexpr uint32_t kRv515McMiscLatTimer = 0x09, kRs690McInitMiscLatTimer = 0x104;
inline constexpr uint32_t kPriorityOff = 1u << 16, kPriorityAlwaysOn = 1u << 20;
}  // namespace bw_reg

enum class DisplayPriority : uint8_t { Auto = 0, Normal = 1, High = 2 };
// 0: automatic resolves to high on the R300 and R400 groups and RV515 when the part is not an IGP, else normal.
bool display_priority_high(const AmdR300Chip& chip, DisplayPriority priority);

struct CrtcTiming {
  bool enabled = false;
  uint32_t pixel_clock_khz = 0;     // at least 1000
  uint32_t hdisplay = 0, htotal = 0;
  uint32_t bytes_per_pixel = 4;     // legacy: 1, 2 or 4
  bool scaler = false;              // AVIVO: the scaler is in use
  uint32_t vsc = fx::k(1), hsc = fx::k(1);   // AVIVO: scaler ratios source / destination, 20.12
};

// The RS690/RS740 bandwidth inputs of R300.Bandwidth.md 3, in 20.12.
struct IgpBandwidth {
  uint32_t sideport_mclk = 0, system_mclk = 0, ht_clk = 0, ht_width = 0;
  uint32_t k8_bw = 0, ht_bw = 0, sideport_bw = 0;
};
IgpBandwidth igp_bandwidth(const IgpSystemInfo& info, uint32_t bios_default_mclk_10khz);

struct BandwidthInputs {
  DisplayPriority priority = DisplayPriority::Auto;
  CrtcTiming crtc[2];
  uint32_t sclk_10khz = 0, mclk_10khz = 0;   // current engine and memory clocks
  // Legacy.
  uint32_t vram_width_bits = 0;
  bool ddr = true;
  uint32_t agp_mode = 0;                     // 0 (not AGP), 1, 2, 4 or 8
  // RS690/RS740.
  bool sideport = false;
  IgpBandwidth igp;
};

enum class BandwidthStatus : uint8_t { Ok, BadInputs };

// --- Legacy (R300.Bandwidth.md 1)
struct LegacyMemoryRegisters {
  uint32_t mem_cntl = 0, mem_timing_cntl = 0, mem_sdram_mode = 0, mc_read_cntl_ab = 0, mc_read_cntl_cd = 0;
};
struct LegacyTimings {
  uint32_t trcd = 0, trp = 0, tras = 0, tcas = 0;   // 20.12 memory clocks (tCAS with tRBS added)
};
[[nodiscard]] bool legacy_memory_timings(const AmdR300Chip& chip, const LegacyMemoryRegisters& regs, LegacyTimings* out);
struct LegacyWatermarks {
  bool high = false;
  bool bandwidth_exceeded = false;   // the advisory check of step 2
  uint32_t disp_latency = 0;         // 20.12 microseconds
  uint32_t stop_req[2] = {}, start_req[2] = {}, crit[2] = {};
  uint32_t crit1_ff = 0, drain[2] = {};
};
[[nodiscard]] BandwidthStatus compute_legacy_watermarks(const AmdR300Chip& chip, const BandwidthInputs& inputs,
                                                        const LegacyMemoryRegisters& regs, LegacyWatermarks* out);
// GRPHn_BUFFER_CNTL from its old value (the fields of step 12.6).
uint32_t legacy_buffer_cntl(uint32_t old, uint32_t start_req, uint32_t stop_req, uint32_t crit);

// --- AVIVO (R300.Bandwidth.md 2, 3, 5)
// Bits 1:0 of DC_LB_MEMORY_SPLIT for the enabled CRTCs, and the register value from its old one (bit 2 kept, the rest replaced).
uint32_t line_buffer_preset(const CrtcTiming& crtc1, const CrtcTiming& crtc2);
uint32_t line_buffer_split(uint32_t old, uint32_t preset);

struct AvivoWatermark {
  bool enabled = false;
  uint32_t depth = 4;                // request FIFO depth
  uint32_t nlp = 1;
  uint32_t req_depth = 0;            // 20.12
  uint32_t cons_time = 0, cons = 0, line_time = 0, active_time = 0, chunk_time = 0, worst = 0, tolerable = 0;
  uint32_t mark = 0, mark_max = 0;   // 20.12
};
// One display's watermark. `rs690`: the RS690/RS740 differences (max_bw from `igp`, the chunk time and read delay, mark 10).
[[nodiscard]] BandwidthStatus avivo_watermark(const CrtcTiming& crtc, uint32_t sclk, bool rs690, bool sideport, const IgpBandwidth& igp,
                                              AvivoWatermark* out);
// The two priority counters (display 1 and 2) for one clock set; `fill_clock` is the engine clock in MHz (20.12) standing for the
// reference's unassigned per-display field.
void avivo_priority(const AvivoWatermark& w1, const AvivoWatermark& w2, uint32_t fill_clock, bool rs690, bool high, uint32_t* counter1,
                    uint32_t* counter2);

struct BandwidthResult {
  bool high = false;
  uint32_t line_buffer_lead[2] = {};   // ceil(8192 / hdisplay) per enabled CRTC (vertical-blank timestamps), else 0
  LegacyWatermarks legacy;
  AvivoWatermark avivo[2];
  uint32_t priority_a[2] = {}, priority_b[2] = {};
  uint32_t lb_max_req = 0, lb_split = 0;
};
// Reads what the computation needs, computes, and writes the display's registers (12.5). Every register write happens after every
// input check, so a BadInputs result leaves the hardware as it was.
[[nodiscard]] BandwidthStatus update_display_bandwidth(AmdR300Access& access, const BandwidthInputs& inputs, BandwidthResult* out);

}  // namespace hardware::amd_r300
