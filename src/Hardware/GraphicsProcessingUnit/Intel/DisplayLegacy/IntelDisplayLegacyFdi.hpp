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

// The FDI link between the CPU and the PCH display (docs/Hardware/Intel/DisplayLegacy.md section 12.10) and the PCH transcoders it
// feeds: the FDI PLLs, manual link training on Ironlake (bit/symbol lock), Sandy Bridge (four voltage/pre-emphasis codes, IBX or CPT
// receiver) and Ivy Bridge (each code twice, CPT receiver), the switch to normal pixels, the FDI disable, the Ivy Bridge B/C lane
// bifurcation, the Haswell/Broadwell auto-trained FDI over DDI port E into the Lynx Point receiver, and the PCH transcoders of Ibex
// Peak and Cougar Point and the single Lynx Point transcoder (timings, M/N, enable and disable).
//
// The lane count rules and M/N values are in IntelDisplayLegacyTiming.hpp (fdi_lanes, fdi_lanes_fit, compute_link_mn), the iCLKIP
// synthesiser in IntelDisplayLegacyPllProgram.hpp. The FDI functions take the pipe (0 A, 1 B, 2 C); FDI_TX_CTL(pipe) is on the CPU,
// FDI_RX_CTL(pipe) on the PCH. Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"

namespace hardware::intel_display_legacy {

// Delays of section 12.10, in microseconds.
inline constexpr uint64_t kFdiRxPllDelayUs = 200, kFdiPcdclkDelayUs = 200, kFdiTxPllDelayUs = 100, kFdiPllOffDelayUs = 100;
inline constexpr uint64_t kFdiTrainSettleUs = 150;      // Ironlake and Sandy Bridge, after unmasking and after each pattern change
inline constexpr uint64_t kFdiSnbCodeDelayUs = 500;     // Sandy Bridge, after each voltage code
inline constexpr uint64_t kFdiSnbPollUs = 50;           // Sandy Bridge, between FDI_RX_IIR reads
inline constexpr uint64_t kFdiNormalDelayUs = 1000;
inline constexpr uint64_t kFdiDisableDelayUs = 100;
inline constexpr uint64_t kHswFdiRxPllDelayUs = 220, kHswFdiBufferDelayUs = 600, kHswFdiRxEnableDelayUs = 30, kHswFdiLaneDelayUs = 5;
inline constexpr uint64_t kPchTranscoderOnTimeoutUs = 100000, kPchTranscoderOffTimeoutUs = 50000;

// The four Sandy Bridge/Ivy Bridge FDI_TX_CTL voltage and pre-emphasis codes (bits 27:22): 400 mV/0 dB, 400 mV/6 dB, 600 mV/3.5 dB,
// 800 mV/0 dB, in the order the training tries them.
inline constexpr uint32_t kFdiSnbCodes[4] = {0x00, 0x3A, 0x39, 0x38};

// What a training found (for the log and the tests).
struct FdiTrainResult {
  uint8_t bit_lock_code = 0;      // index into kFdiSnbCodes of the code that got bit lock (Sandy/Ivy Bridge)
  uint8_t symbol_lock_code = 0;   // and symbol lock
  uint8_t attempt = 0;            // Ivy Bridge: the j of step 2 that succeeded; Haswell: the i of step 4
};

// --- Ironlake to Ivy Bridge

// FDI PLL enable (before the CPU transcoder is enabled): FDI_RX_CTL port width and the bpc of TRANSCONF(pipe) with FDI_RX_PLL_ENABLE,
// 200 us; FDI_PCDCLK, 200 us; FDI_TX_PLL_ENABLE if it was clear, 100 us. WrongPlatform off Ironlake to Ivy Bridge; InvalidArgument
// for a pipe without FDI or a lane count other than 1 to 4.
[[nodiscard]] DisplayStatus fdi_pll_enable(const DisplayIo& io, uint8_t pipe, uint32_t lanes);
// FDI PLL disable: FDI_PCDCLK off, FDI_TX_PLL_ENABLE off (100 us), FDI_RX_PLL_ENABLE off (100 us).
[[nodiscard]] DisplayStatus fdi_pll_disable(const DisplayIo& io, uint8_t pipe);

// Manual link training (section 12.10 "FDI training"), after TRANSCONF_ENABLE: Ironlake, Sandy Bridge (IBX or CPT receiver) or Ivy
// Bridge, chosen by the platform. The CPU transcoder must run and both FDI PLLs be on (WrongState). LinkFailed when bit lock or symbol
// lock never comes: the link is left enabled in the pattern that failed, for fdi_disable(). `result` (if given) says which code worked.
[[nodiscard]] DisplayStatus fdi_train(const DisplayIo& io, uint8_t pipe, uint32_t lanes, FdiTrainResult* result = nullptr);
// The switch to normal pixels after training: pattern none and enhanced framing on both sides, 1 ms; Ivy Bridge also turns on the FS
// and FE error correction of the receiver.
[[nodiscard]] DisplayStatus fdi_set_normal(const DisplayIo& io, uint8_t pipe);
// FDI disable: TX off, RX off (keeping the bpc of TRANSCONF), 100 us; IBX: the phase sync pointer override alone; pattern 1 on both
// sides, 100 us. The PLLs stay on (fdi_pll_disable).
[[nodiscard]] DisplayStatus fdi_disable(const DisplayIo& io, uint8_t pipe);

// Ivy Bridge: sets or clears SOUTH_CHICKEN1 FDI_BC_BIFURCATION_SELECT for the lanes pipes B and C use (ivb_fdi_bifurcation). The bit
// may change only while the FDI B and C receivers are off: WrongState when it would change with either on. No write when the bit is
// already right. WrongPlatform off Ivy Bridge.
[[nodiscard]] DisplayStatus ivb_update_fdi_bifurcation(const DisplayIo& io, uint32_t lanes_b, uint32_t lanes_c);

// --- Haswell/Broadwell (DDI port E to the Lynx Point receiver on transcoder A)

struct HswFdiSettings {
  uint32_t lanes = 2;               // 1 or 2 (LPT receives at most 2)
  bool polarity_reversed = false;   // VBT: FDI_RX_POLARITY_REVERSED_LPT
};
// Steps 1 to 5 of section 12.10: port E's FDI buffer translations, FDI_RX_MISC with lanes powered down, the receiver PLL (220 us) and
// FDI_PCDCLK, PORT_CLK_SEL(E) = SPLL (which must already run), then each of the nine buffer levels twice until DP_TP_STATUS(E) reports
// AUTOTRAIN_DONE, undoing a failed attempt before the next; DP_TP_CTL(E) normal at the end. LinkFailed after 18 failed attempts
// (everything but the receiver PLL, FDI_PCDCLK and PORT_CLK_SEL is off again: call hsw_fdi_disable); Timeout when the buffer does not
// go idle during an undo.
[[nodiscard]] DisplayStatus hsw_fdi_train(const DisplayIo& io, const HswFdiSettings& settings, FdiTrainResult* result = nullptr);
// Disable: FDI_RX_ENABLE off, DDI_BUF_CTL(E) off and idle, PORT_CLK_SEL(E) none, the lanes powered down, FDI_PCDCLK and
// FDI_RX_PLL_ENABLE off. Every step runs; Timeout when the buffer does not go idle.
[[nodiscard]] DisplayStatus hsw_fdi_disable(const DisplayIo& io);

// --- PCH transcoders

// Copies the CPU transcoder timings (TRANS_HTOTAL to TRANS_VSYNC and TRANS_VSYNCSHIFT) of `pipe` into PCH transcoder `pch_transcoder`
// (section 12.3 step 6; Lynx Point: CPU transcoder A into PCH transcoder A).
[[nodiscard]] DisplayStatus pch_transcoder_copy_timings(const DisplayIo& io, uint8_t pipe, uint8_t pch_transcoder);
// The PCH data/link M/N of a PCH DisplayPort port (PCH_TRANS_DATA_M1 with the TU size, DATA_N1, LINK_M1, LINK_N1).
[[nodiscard]] DisplayStatus pch_transcoder_set_mn(const DisplayIo& io, uint8_t pch_transcoder, const LinkMN& mn);

struct PchTranscoderSettings {
  bool hdmi = false;   // the port is HDMI/DVI: IBX transcoders run at 8 bpc whatever the pipe
  bool sdvo = false;   // the port is SDVO: IBX takes the legacy interlace mode for an interlaced pipe
};
// Enable (Ibex Peak, Cougar Point): CPT: TRANS_CHICKEN2 timing override and the frame start delay of TRANSCONF(pipe); IBX: frame start
// delay and bpc in PCH_TRANSCONF; the interlace mode from TRANSCONF(pipe); TRANS_ENABLE; up to 100 ms for TRANS_STATE_ENABLE. The FDI
// transmitter and receiver must be enabled (WrongState). WrongPlatform without an IBX or CPT PCH.
[[nodiscard]] DisplayStatus pch_transcoder_enable(const DisplayIo& io, uint8_t pipe, const PchTranscoderSettings& settings);
// Disable: TRANS_ENABLE off, up to 50 ms for the state bit; CPT: the timing override off (also after a timeout, which is returned).
[[nodiscard]] DisplayStatus pch_transcoder_disable(const DisplayIo& io, uint8_t pipe);

// Lynx Point (Haswell/Broadwell VGA): iCLKIP for `clock_khz`, CPU transcoder A's timings into PCH transcoder A, the TRANS_CHICKEN2(A)
// timing override, LPT_TRANSCONF enable with the interlace mode of TRANSCONF(A), up to 100 ms for the state bit. `pixel_clock_khz`
// (if given) receives the clock iCLKIP makes, which the pipe must use. The FDI receiver must be enabled (WrongState).
[[nodiscard]] DisplayStatus lpt_transcoder_enable(const DisplayIo& io, uint32_t clock_khz, uint32_t* pixel_clock_khz = nullptr);
// Disable: LPT_TRANSCONF off, the state bit, the override off. iCLKIP stays as it is (iclkip_disable).
[[nodiscard]] DisplayStatus lpt_transcoder_disable(const DisplayIo& io);

}  // namespace hardware::intel_display_legacy
