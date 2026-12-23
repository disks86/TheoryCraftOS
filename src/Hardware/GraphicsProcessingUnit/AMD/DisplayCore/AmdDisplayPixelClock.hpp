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

// Pixel clock sources and the DCCG clock routing (docs/Hardware/AMD/DisplayCore.md 12.7 and 15.2, DisplayCore.Sequences.md 8,
// DisplayCore.Tables.md 5, DisplayCore.Dcn60.md 6):
//  - the PLL target of a stream (deep colour, 4:2:0, the DP symbol clock), the DCE PLL divider search and the delta-sigma spread
//    spectrum values (arithmetic: the VBIOS SetPixelClock / EnableSpreadSpectrumOnPPLL calls that take them are the AtomBios unit's);
//  - the DP DTO (DCE 11.2 to DCN 3.6, with the video-optimised 1000/1001 rates of DCN 3.0 to 3.6), the DTBCLK DTO of 128b/132b DP and
//    HDMI FRL (the two DCN 3.1+ rule sets), the DCN 4.0.1/4.2/6.0 DP DTO with integer part, the OTG pixel-rate dividers, and the choice
//    per signal and version of 12.7's table (`select_source`);
//  - the deep-colour pixel clock resync, clock gating, the memory power request and the DCN 3.0+ symbol, stream and character clocks.
// No state is kept: each OTG's clocks have one caller at a time (the display's commit path).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

// The signal as the clock layer sees it (12.7: 8b/10b DP and eDP, 128b/132b DP, TMDS, FRL). Distinct from AmdDisplaySignal of
// AmdDisplayOtg.hpp, which names the connector-level signal of a timing.
enum class AmdDisplayClockSignal : uint8_t { DisplayPort, Edp, DisplayPort128b132b, HdmiTmds, Dvi, HdmiFrl };
enum class AmdPixelEncoding : uint8_t { Rgb, YCbCr444, YCbCr422, YCbCr420 };

[[nodiscard]] constexpr bool amd_signal_is_tmds(AmdDisplayClockSignal s) { return s == AmdDisplayClockSignal::HdmiTmds || s == AmdDisplayClockSignal::Dvi; }

// 12.7 step 1 / Sequences 8.2 step 2: the clock the PLL is asked for, in 100 Hz units. HDMI (TMDS) deep colour multiplies by 5/4, 6/4 or
// 2 for 10, 12 or 16 bpc except 4:2:2; 4:2:0 halves the pixel clock (on every signal); DP and eDP use the link symbol clock, the DPCD
// link-rate code x 27 MHz. False for a colour depth other than 6, 8, 10, 12, 16, a DP rate code of 0, or a result above 32 bits.
[[nodiscard]] bool amd_display_pll_requested_clock(AmdDisplayClockSignal signal, uint32_t pixel_clock_100hz, uint32_t bpc, AmdPixelEncoding encoding,
                                                   uint32_t dp_link_rate_code, uint32_t* out_100hz);

// Sequences 8.1: the limits of one PLL from the VBIOS firmware info (kHz), and the field maxima. A fixed divider (non-zero) comes from
// AdjustDisplayPll.
struct AmdPllLimits {
  uint32_t crystal_khz = 0;
  uint32_t vco_min_khz = 0, vco_max_khz = 0;
  uint32_t input_min_khz = 0, input_max_khz = 0;
  uint32_t post_div_max = 0;   // PLL_POST_DIV_PIXCLK maximum
  uint32_t ref_div_max = 0;    // PLL_REF_DIV maximum
  uint32_t fixed_ref_div = 0, fixed_post_div = 0;
};
// The HDMI set: input range crystal / 2 .. crystal.
[[nodiscard]] AmdPllLimits amd_display_pll_hdmi_limits(const AmdPllLimits& normal);

struct AmdPllDividers {
  uint32_t ref_div = 0, post_div = 0;
  uint32_t feedback = 0, fraction = 0;   // fraction in 10^-6
  uint32_t actual_100hz = 0;             // the clock these dividers give
  uint64_t vco_100hz = 0;                // actual x post divider
};
// Sequences 8.2 steps 3 to 5: the first divider set (post divider high to low, reference divider low to high) within the tolerance
// max(1, clock x error / 100000); `error` grows by 10 % (at least 1) while nothing is found, up to a tolerance of the clock itself.
// `error` 0xFFFFFFFF accepts the first set. False when the limits are inconsistent or no set exists.
[[nodiscard]] bool amd_display_pll_dividers(const AmdPllLimits& limits, uint32_t clock_100hz, uint32_t error, AmdPllDividers* out);

// Sequences 8.3: the delta-sigma spread spectrum values for the chosen dividers.
struct AmdSpreadSpectrumEntry {
  uint32_t percentage = 0, percentage_divider = 0;   // spread = percentage / percentage_divider %
  uint32_t modulation_hz = 0;
  bool centre = false;                               // centre spread (else down spread)
};
struct AmdSpreadSpectrumValues {
  uint32_t feedback_amount = 0;   // integer part of the spread amount
  uint32_t nfrac = 0;             // first decimal digit of its fraction
  uint32_t ds_frac_amount = 0;    // the rest of the fraction x 65536
  uint32_t ds_frac_size = 0;      // amount / modulation time x 65536 x 10
};
[[nodiscard]] bool amd_display_pll_spread_spectrum(const AmdPllDividers& dividers, uint32_t crystal_khz, const AmdSpreadSpectrumEntry& ss,
                                                   AmdSpreadSpectrumValues* out);

// Tables section 5 (generated: AmdDisplayClockTables.cpp).
struct AmdDisplayVideoRate {
  uint32_t min_khz, max_khz, target_khz, mult, div;
};
extern const AmdDisplayVideoRate kAmdDisplayVideoRates[];
extern const uint32_t kAmdDisplayVideoRateCount;
// The row whose range holds `pixel_khz`, or nullptr.
[[nodiscard]] const AmdDisplayVideoRate* amd_display_video_rate(uint32_t pixel_khz);

// The DTBCLK DTO of one OTG (12.7).
struct AmdDtbclkDtoRequest {
  uint32_t pixel_khz = 0;            // the stream's pixel rate
  uint32_t dtbclk_khz = 0;           // the DTBCLK reference
  uint32_t odm_segments = 1;         // 1, 2 or 4
  AmdPixelEncoding encoding = AmdPixelEncoding::Rgb;
  bool dsc_native_422 = false;       // DSC with native (not simple) 4:2:2
  bool hdmi = false;                 // HDMI FRL (the disable rule of DCN 3.2/3.5/3.6 differs)
};
// DCN 3.1.2/3.1.3, 3.1.5, 3.1.6: the DTO rate (kHz) and DTBCLK_DTO_DIV.
struct AmdDtbclkRate {
  uint32_t rate_khz, div;
};
[[nodiscard]] AmdDtbclkRate amd_display_dtbclk_rate(const AmdDtbclkDtoRequest& request);

// What select_source left to the VBIOS (SetPixelClock through the AtomBios unit, or through DMUB on DMUB parts).
struct AmdPixelClockPlan {
  bool vbios_pixel_clock = false;   // SetPixelClock must still program the PLL / DTO
  uint32_t vbios_clock_100hz = 0;   // the clock to ask for (DCN 3.0 TMDS: adjusted for deep colour)
  // DCE 6 to 11.0 with a non-DP signal: turn spread spectrum off on the PLL before SetPixelClock programs it (12.7 step 3, section 16).
  bool spread_spectrum_off_first = false;
};

// DCE 6.0 to 11.0 (the "DCE <= 11.0" of 12.7 and section 16).
[[nodiscard]] bool amd_display_dce_up_to_110(AmdDisplayVersion version);

class AmdDisplayPixelClock {
 public:
  AmdDisplayPixelClock(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version) {}

  // DP DTO (12.7): PHASE = pixel clock in Hz, MODULO = DPREFCLK in Hz (on DCN 3.0 to 3.6 a rate in a video range of Tables 5 is
  // programmed exactly), PIPE_DTO_SRC_SEL = 1 where the version has it, then DP_DTO_ENABLE = 1. `dprefclk_khz` is the clock manager's
  // DTO source (on DCN 3.1+ the spread DPREFCLK when it has one). BadArgument when the phase would exceed the modulo.
  [[nodiscard]] AmdDisplayStatus program_dp_dto(uint32_t otg, uint32_t pixel_clock_100hz, uint32_t dprefclk_khz);
  [[nodiscard]] AmdDisplayStatus disable_dp_dto(uint32_t otg);
  // DCN 2.0 with vblank synchronisation: MODULO = DPREFCLK Hz again after the VBIOS call.
  [[nodiscard]] AmdDisplayStatus reset_dp_dto_modulo(uint32_t otg, uint32_t dprefclk_khz);

  // DTBCLK DTO (DCN 3.1+, 12.7): enable with the version's rule, waiting for DTBCLKDTO_ENABLE_STATUS (1 us x 100) before the source
  // select; disable.
  [[nodiscard]] AmdDisplayStatus enable_dtbclk_dto(uint32_t otg, const AmdDtbclkDtoRequest& request);
  [[nodiscard]] AmdDisplayStatus disable_dtbclk_dto(uint32_t otg, const AmdDtbclkDtoRequest& request);

  // DCN 4.0.1 (and 4.2, 6.0): the DP DTO with integer part for every non-TMDS signal, the DTBCLK_P and SYMCLK32 gating kept off
  // first; `reference_khz` is the DTO reference (DTBCLK_P / DTBCLK, about 100 MHz). For TMDS, DP_DTO_ENABLE and PIPE_DTO_SRC_SEL are 0.
  [[nodiscard]] AmdDisplayStatus program_dcn401_dto(uint32_t otg, AmdDisplayClockSignal signal, uint32_t pixel_clock_100hz, uint32_t reference_khz);

  // The clock source of one OTG for a signal, per 12.7's table: programs what the driver programs on this version and says what is left
  // to the VBIOS. `dtbclk` is used for 128b/132b DP (its DTBCLK DTO); FRL's DTBCLK DTO follows FRL link training (enable_dtbclk_dto).
  [[nodiscard]] AmdDisplayStatus select_source(uint32_t otg, AmdDisplayClockSignal signal, uint32_t pixel_clock_100hz, uint32_t bpc,
                                               AmdPixelEncoding encoding, uint32_t dprefclk_khz, const AmdDtbclkDtoRequest& dtbclk,
                                               AmdPixelClockPlan* plan);

  // OTG_PIXEL_RATE_DIV (DCN 3.1.4+): K1 is 1 or 2, K2 is 1, 2 or 4 pixels per clock.
  [[nodiscard]] AmdDisplayStatus set_pixel_rate_divider(uint32_t otg, uint32_t k1, uint32_t k2);
  // DCN 6.0 OTGn_TMDS_PIXEL_RATE_DIV: 2 or 4 (Dcn60.md 6); written only when it changes.
  [[nodiscard]] AmdDisplayStatus set_tmds_pixel_rate_divider(uint32_t otg, uint32_t divider);

  // 12.7 step 4: deep-colour resync. DCE: PIXCLK<pll>_RESYNC_CNTL.DCCG_DEEP_COLOR_CNTL; DCN: PHYPLL<pll>_PIXCLK_RESYNC_CNTL with
  // DOUBLE_RATE_ENABLE for 4:2:0 (pll 0..6 = A..G).
  [[nodiscard]] AmdDisplayStatus set_deep_color_resync(uint32_t pll, uint32_t bpc, bool yuv420);

  // 15.2 clock gating: DCCG_GATE_DISABLE_CNTL and CNTL2..6 where present, 0 (gating allowed) or all ones (clocks forced on).
  [[nodiscard]] AmdDisplayStatus set_clock_gating(bool allow);
  [[nodiscard]] AmdDisplayStatus set_memory_power_requests(bool disable);

  // 15.2 symbol clocks (DCN 3.0+). The source codes are the caller's (the link and stream encoder code that owns the routing).
  // PHY<x>SYMCLK: FORCE_EN/FORCE_SRC_SEL (DCN 3.0 to 3.2) or EN/SRC_SEL (later); x = 0..4 for A..E.
  [[nodiscard]] AmdDisplayStatus set_phy_symclk(uint32_t phy, bool enable, uint32_t source);
  [[nodiscard]] AmdDisplayStatus set_symclk32_se(uint32_t encoder, bool enable, uint32_t source);
  [[nodiscard]] AmdDisplayStatus set_symclk32_le(uint32_t encoder, bool enable, uint32_t source);
  // DPSTREAMCLK of one pipe: DCN 3.1.2 has an enable bit per pipe only (`source` must be 0), later versions EN and SRC_SEL.
  [[nodiscard]] AmdDisplayStatus set_dpstreamclk(uint32_t pipe, bool enable, uint32_t source);
  // HDMISTREAMCLK0: source 0 refclk, 1 DTBCLK; DTO_FORCE_DIS = 1 where it exists; EN where it exists.
  [[nodiscard]] AmdDisplayStatus set_hdmistreamclk(bool enable, uint32_t source);
  [[nodiscard]] AmdDisplayStatus set_hdmicharclk(uint32_t instance, bool enable, uint32_t source);
  // DTBCLK_P<n>: enabled on DTBCLK `source` (0 = DTBCLK0), or disabled (the reference clock).
  [[nodiscard]] AmdDisplayStatus set_dtbclk_p(uint32_t otg, bool enable, uint32_t source);
  // DCN 3.1 init: every SYMCLK32 stream-encoder clock routed to the reference clock and disabled.
  [[nodiscard]] AmdDisplayStatus init_symclk32();

 private:
  enum class DtbclkRule : uint8_t { None, Dcn31, Dcn314 };
  [[nodiscard]] DtbclkRule dtbclk_rule() const;
  [[nodiscard]] bool video_rates_apply() const;
  [[nodiscard]] bool dcn401_dto() const;
  [[nodiscard]] AmdDisplayStatus write_phase_modulo(uint32_t otg, uint32_t phase, uint32_t modulo);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
};

}  // namespace hardware::amd_display
