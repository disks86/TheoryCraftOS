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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"

namespace hardware::amd_atom {

namespace {

// SET_PIXEL_CLOCK_PS_ALLOCATION is 20 bytes, the V5-V7 structures 16, ADJUST_DISPLAY_PLL_PS_ALLOCATION_V3 8, SET_DCE_CLOCK_PS_ALLOCATION_V2_1
// 16: 32 bytes hold every one of them (8.7: extra zeroed dwords are harmless).
using Params = AtomParams<32>;

static_assert(legacy::ASIC_INTERNAL_SS_ON_TMDS == static_cast<uint32_t>(AtomSsClock::Tmds) &&
              legacy::ASIC_INTERNAL_SS_ON_HDMI == static_cast<uint32_t>(AtomSsClock::Hdmi) &&
              legacy::ASIC_INTERNAL_SS_ON_DP == static_cast<uint32_t>(AtomSsClock::Dp));

AtomError table_of(const AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  *table = image.command_table(index);
  return table->error;
}

AtomError execute(AmdAtomInterpreter& interpreter, uint32_t index, Params& ps, AtomRun* out) {
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  const AtomRun result = interpreter.execute(index, ps.view());
  if (out) *out = result;
  return result.error;
}

bool is_dp_mode(uint8_t mode) { return mode == legacy::ATOM_ENCODER_MODE_DP || mode == legacy::ATOM_ENCODER_MODE_DP_MST; }

bool u16_10khz(uint64_t khz, uint32_t* out) {
  if (khz / 10 > 0xFFFF) [[unlikely]] return false;
  *out = static_cast<uint32_t>(khz / 10);
  return true;
}

// The clock SetPixelClock crev 1-6 are given: the deep-colour scaled one for HDMI above 8 bpc.
uint32_t table_clock_khz(const AtomPixelClockArgs& a) {
  return (a.encoder_mode == legacy::ATOM_ENCODER_MODE_HDMI && a.bpc > 8) ? a.adjusted_clock_khz : a.pixel_clock_khz;
}

AtomError pixel_clock_v1(const AtomPixelClockArgs& a, Params& ps) {
  namespace p = legacy::PIXEL_CLOCK_PARAMETERS;   // crev 2 has the same layout, ucMiscInfo in the padding byte
  static_assert(p::ucCRTC.offset == legacy::PIXEL_CLOCK_PARAMETERS_V2::ucCRTC.offset &&
                p::ucRefDivSrc.offset == legacy::PIXEL_CLOCK_PARAMETERS_V2::ucRefDivSrc.offset);
  uint32_t clock = 0;
  if (!u16_10khz(table_clock_khz(a), &clock)) [[unlikely]] return AtomError::BadArgument;
  ps.set(p::usPixelClock, clock);
  ps.set(p::usRefDiv, a.dividers.ref_div);
  ps.set(p::usFbDiv, a.dividers.fb_div);
  ps.set(p::ucPostDiv, a.dividers.post_div);
  ps.set(p::ucFracFbDiv, a.dividers.frac_fb_div);
  ps.set(p::ucPpll, a.pll);
  ps.set(p::ucRefDivSrc, 1);
  ps.set(p::ucCRTC, a.crtc);
  return AtomError::None;
}

AtomError pixel_clock_v3(const AtomPixelClockArgs& a, Params& ps) {
  namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V3;
  uint32_t clock = 0;
  if (!u16_10khz(table_clock_khz(a), &clock) || a.crtc > 1) [[unlikely]] return AtomError::BadArgument;
  uint32_t misc = a.crtc == 1 ? legacy::PIXEL_CLOCK_MISC_CRTC_SEL_CRTC2 : legacy::PIXEL_CLOCK_MISC_CRTC_SEL_CRTC1;
  misc |= a.external_ss ? legacy::PIXEL_CLOCK_MISC_REF_DIV_SRC : 0;
  ps.set(p::usPixelClock, clock);
  ps.set(p::usRefDiv, a.dividers.ref_div);
  ps.set(p::usFbDiv, a.dividers.fb_div);
  ps.set(p::ucPostDiv, a.dividers.post_div);
  ps.set(p::ucFracFbDiv, a.dividers.frac_fb_div);
  ps.set(p::ucPpll, a.pll);
  ps.set(p::ucTransmitterId, a.encoder_object_id);
  ps.set(p::ucEncoderMode, a.encoder_mode);
  ps.set(p::ucMiscInfo, misc);
  return AtomError::None;
}

// The fields crev 5 and 6 share after their first dword.
void pixel_clock_v5_tail(const AtomPixelClockArgs& a, uint32_t misc, Params& ps) {
  namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V5;
  static_assert(p::usFbDiv.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::usFbDiv.offset &&
                p::ucPostDiv.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ucPostDiv.offset &&
                p::ucRefDiv.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ucRefDiv.offset &&
                p::ucPpll.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ucPpll.offset &&
                p::ucTransmitterID.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ucTransmitterID.offset &&
                p::ucEncoderMode.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ucEncoderMode.offset &&
                p::ucMiscInfo.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ucMiscInfo.offset &&
                p::ulFbDivDecFrac.offset == legacy::PIXEL_CLOCK_PARAMETERS_V6::ulFbDivDecFrac.offset);
  ps.set(p::usFbDiv, a.dividers.fb_div);
  ps.set(p::ucPostDiv, a.dividers.post_div);
  ps.set(p::ucRefDiv, a.dividers.ref_div);
  ps.set(p::ucPpll, a.pll);
  ps.set(p::ucTransmitterID, a.encoder_object_id);
  ps.set(p::ucEncoderMode, a.encoder_mode);
  ps.set(p::ucMiscInfo, misc);
  ps.set(p::ulFbDivDecFrac, uint32_t{a.dividers.frac_fb_div} * 100000u);
}

AtomError pixel_clock_v5(const AtomPixelClockArgs& a, Params& ps) {
  namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V5;
  uint32_t clock = 0;
  if (!u16_10khz(table_clock_khz(a), &clock) || a.dividers.ref_div > 0xFF || a.dividers.frac_fb_div > 9) [[unlikely]] {
    return AtomError::BadArgument;
  }
  uint32_t misc = 0;
  if (a.encoder_mode == legacy::ATOM_ENCODER_MODE_HDMI) {
    // Section 16: the V5 flag names are swapped relative to their meaning.
    switch (a.bpc) {
      case 0:
      case 6:
      case 8: misc = legacy::PIXEL_CLOCK_V5_MISC_HDMI_24BPP; break;
      case 10: misc = legacy::PIXEL_CLOCK_V5_MISC_HDMI_32BPP; break;
      case 12: misc = legacy::PIXEL_CLOCK_V5_MISC_HDMI_30BPP; break;
      default: return AtomError::BadArgument;
    }
  }
  misc |= (a.external_ss && a.pll < legacy::ATOM_EXT_PLL1) ? legacy::PIXEL_CLOCK_V5_MISC_REF_DIV_SRC : 0;
  ps.set(p::ucCRTC, a.crtc);
  ps.set(p::usPixelClock, clock);
  pixel_clock_v5_tail(a, misc, ps);
  return AtomError::None;
}

AtomError pixel_clock_v6(const AtomPixelClockArgs& a, Params& ps) {
  namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V6;
  namespace f = legacy::CRTC_PIXEL_CLOCK_FREQ;
  const uint32_t clock = table_clock_khz(a) / 10;
  if (clock > 0xFFFFFF || a.dividers.ref_div > 0xFF || a.dividers.frac_fb_div > 9) [[unlikely]] return AtomError::BadArgument;
  uint32_t misc = 0;
  if (a.encoder_mode == legacy::ATOM_ENCODER_MODE_HDMI) {
    switch (a.bpc) {
      case 0:
      case 6:
      case 8: misc = legacy::PIXEL_CLOCK_V6_MISC_HDMI_24BPP; break;
      case 10: misc = legacy::PIXEL_CLOCK_V6_MISC_HDMI_30BPP_V6; break;
      case 12: misc = legacy::PIXEL_CLOCK_V6_MISC_HDMI_36BPP_V6; break;
      case 16: misc = legacy::PIXEL_CLOCK_V6_MISC_HDMI_48BPP; break;
      default: return AtomError::BadArgument;
    }
  }
  misc |= (a.external_ss && a.pll < legacy::ATOM_EXT_PLL1) ? legacy::PIXEL_CLOCK_V6_MISC_REF_DIV_SRC : 0;
  ps.set(p::ulCrtcPclkFreq, f::ulPixelClock.place(clock) | f::ucCRTC.place(a.crtc));
  pixel_clock_v5_tail(a, misc, ps);
  return AtomError::None;
}

AtomError pixel_clock_v7(const AtomPixelClockArgs& a, Params& ps) {
  namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V7;
  if (uint64_t{a.pixel_clock_khz} * 10 > 0xFFFFFFFFull) [[unlikely]] return AtomError::BadArgument;
  uint32_t ratio = legacy::PIXEL_CLOCK_V7_DEEPCOLOR_RATIO_DIS;
  if (a.encoder_mode == legacy::ATOM_ENCODER_MODE_HDMI) {
    switch (a.bpc) {
      case 0:
      case 6:
      case 8: break;
      case 10: ratio = legacy::PIXEL_CLOCK_V7_DEEPCOLOR_RATIO_5_4; break;
      case 12: ratio = legacy::PIXEL_CLOCK_V7_DEEPCOLOR_RATIO_3_2; break;
      case 16: ratio = legacy::PIXEL_CLOCK_V7_DEEPCOLOR_RATIO_2_1; break;
      default: return AtomError::BadArgument;
    }
  }
  const bool dual = a.encoder_mode == legacy::ATOM_ENCODER_MODE_DVI && a.pixel_clock_khz > kSingleLinkTmdsMaxKhz;
  ps.set(p::ulPixelClock, a.pixel_clock_khz * 10);   // 100 Hz units
  ps.set(p::ucPpll, a.pll);
  ps.set(p::ucTransmitterID, a.encoder_object_id);
  ps.set(p::ucEncoderMode, a.encoder_mode);
  ps.set(p::ucMiscInfo, dual ? legacy::PIXEL_CLOCK_V7_MISC_DVI_DUALLINK_EN : 0);
  ps.set(p::ucCRTC, a.crtc);
  ps.set(p::ucDeepColorRatio, ratio);
  return AtomError::None;
}

}  // namespace

bool display_ss_request(uint8_t encoder_mode, uint32_t pixel_clock_khz, uint32_t dp_link_rate_khz, uint8_t lcd_ss_id, uint8_t* id,
                        uint32_t* clock_10khz) {
  switch (encoder_mode) {
    case legacy::ATOM_ENCODER_MODE_DP:
    case legacy::ATOM_ENCODER_MODE_DP_MST:
      *id = legacy::ASIC_INTERNAL_SS_ON_DP;
      *clock_10khz = dp_link_rate_khz / 10;
      return true;
    case legacy::ATOM_ENCODER_MODE_LVDS:
      *id = lcd_ss_id;
      *clock_10khz = pixel_clock_khz / 10;
      return true;
    case legacy::ATOM_ENCODER_MODE_DVI:
      *id = legacy::ASIC_INTERNAL_SS_ON_TMDS;
      *clock_10khz = pixel_clock_khz / 10;
      return true;
    case legacy::ATOM_ENCODER_MODE_HDMI:
      *id = legacy::ASIC_INTERNAL_SS_ON_HDMI;
      *clock_10khz = pixel_clock_khz / 10;
      return true;
    default: return false;
  }
}

uint64_t pll_input_clock_khz(uint32_t pixel_clock_khz, uint8_t encoder_mode, uint8_t bpc, bool dvo_12bit) {
  uint64_t khz = encoder_mode == legacy::ATOM_ENCODER_MODE_HDMI ? hdmi_deep_colour_khz(pixel_clock_khz, bpc) : pixel_clock_khz;
  if (dvo_12bit) khz *= 2;
  return khz;
}

AtomError adjust_display_pll(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomAdjustPllArgs& a, AtomAdjustedPll* out,
                             AtomRun* run) {
  *out = AtomAdjustedPll();
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kAdjustDisplayPll, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || table.crev < 1 || table.crev > 3) [[unlikely]] return AtomError::BadRevision;
  Params ps;
  if (table.crev <= 2) {
    namespace p = legacy::ADJUST_DISPLAY_PLL_PARAMETERS;
    uint32_t clock = 0;
    if (!u16_10khz(a.clock_khz, &clock)) [[unlikely]] return AtomError::BadArgument;
    ps.set(p::usPixelClock, clock);
    ps.set(p::ucTransmitterID, a.encoder_object_id);
    ps.set(p::ucEncodeMode, a.encoder_mode);
    ps.set(p::ucConfig, a.spread_spectrum ? legacy::ADJUST_DISPLAY_CONFIG_SS_ENABLE : 0);
    if (const AtomError e = execute(interpreter, command::kAdjustDisplayPll, ps, run); e != AtomError::None) [[unlikely]] return e;
    out->clock_khz = ps.get(p::usPixelClock) * 10;
    return AtomError::None;
  }
  namespace in = legacy::ADJUST_DISPLAY_PLL_INPUT_PARAMETERS_V3;
  namespace o = legacy::ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3;
  const bool dp = is_dp_mode(a.encoder_mode);
  uint32_t clock = 0;
  if (!u16_10khz(dp ? a.dp_link_rate_khz : a.clock_khz, &clock)) [[unlikely]] return AtomError::BadArgument;
  uint32_t config = a.spread_spectrum ? legacy::DISPPLL_CONFIG_SS_ENABLE : 0;
  config |= (dp || a.coherent) ? legacy::DISPPLL_CONFIG_COHERENT_MODE : 0;
  config |= a.dual_link ? legacy::DISPPLL_CONFIG_DUAL_LINK : 0;
  ps.set(in::usPixelClock, clock);
  ps.set(in::ucTransmitterID, a.encoder_object_id);
  ps.set(in::ucEncodeMode, a.encoder_mode);
  ps.set(in::ucDispPllConfig, config);
  ps.set(in::ucExtTransmitterID, a.external_encoder_id);
  if (const AtomError e = execute(interpreter, command::kAdjustDisplayPll, ps, run); e != AtomError::None) [[unlikely]] return e;
  const uint64_t khz = uint64_t{ps.get(o::ulDispPllFreq)} * 10;
  if (khz > 0xFFFFFFFFull) [[unlikely]] return AtomError::BadArgument;
  out->clock_khz = static_cast<uint32_t>(khz);
  out->ref_div = static_cast<uint8_t>(ps.get(o::ucRefDiv));
  out->post_div = static_cast<uint8_t>(ps.get(o::ucPostDiv));
  return AtomError::None;
}

AtomError set_pixel_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomPixelClockArgs& args, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kSetPixelClock, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  AtomError e = AtomError::BadRevision;
  if (table.frev == 1) {
    switch (table.crev) {
      case 1:
      case 2: e = pixel_clock_v1(args, ps); break;
      case 3: e = pixel_clock_v3(args, ps); break;
      case 5: e = pixel_clock_v5(args, ps); break;
      case 6: e = pixel_clock_v6(args, ps); break;
      case 7: e = pixel_clock_v7(args, ps); break;
      default: break;   // crev 4 is not described by the document
    }
  }
  if (e != AtomError::None) [[unlikely]] return e;
  return execute(interpreter, command::kSetPixelClock, ps, run);
}

AtomError program_pixel_clock(AmdAtomInterpreter& interpreter, IAmdAtomHost& host, const AmdAtomImage& image, const AtomPixelClockPlan& plan,
                              IAtomPllDividers& dividers, AtomPixelClockResult* result) {
  *result = AtomPixelClockResult();
  const bool ss_on = plan.ss_found && plan.ss.percentage != 0 && !plan.ss.external();
  const uint64_t input = pll_input_clock_khz(plan.clock.pixel_clock_khz, plan.clock.encoder_mode, plan.clock.bpc, plan.dvo_12bit);
  if (input > 0xFFFFFFFFull) [[unlikely]] return AtomError::BadArgument;
  AtomAdjustedPll adjusted;
  adjusted.clock_khz = static_cast<uint32_t>(input);
  if (plan.adjust) {
    AtomAdjustPllArgs args = plan.adjust_args;
    args.clock_khz = static_cast<uint32_t>(input);
    args.spread_spectrum = ss_on;
    if (const AtomError e = adjust_display_pll(interpreter, image, args, &adjusted); e != AtomError::None) [[unlikely]] return e;
  }
  result->adjusted = adjusted;
  AtomPllDividers div;
  if (const AtomError e = dividers.compute(adjusted.clock_khz, adjusted, &div); e != AtomError::None) [[unlikely]] return e;
  result->dividers = div;
  AtomSsPll pll;
  pll.pll = plan.clock.pll;
  pll.fb_div = div.fb_div;
  pll.frac_fb_div = div.frac_fb_div;
  pll.ref_div = div.ref_div;
  pll.reference_clock = plan.reference_clock_10khz;
  // Step 4: spread spectrum off on the PLL whether or not the new mode uses it (program_ss leaves a PLL that another CRTC uses alone).
  const AtomSpreadSpectrum none;
  if (const AtomError e = program_ss(interpreter, host, plan.ss_generation, false, plan.ss_found ? plan.ss : none, pll, plan.pll_shared,
                                     &result->ss_disable);
      e != AtomError::None) [[unlikely]] {
    return e;
  }
  AtomPixelClockArgs args = plan.clock;
  args.dividers = div;
  args.adjusted_clock_khz = static_cast<uint32_t>(input);
  if (const AtomError e = set_pixel_clock(interpreter, image, args); e != AtomError::None) [[unlikely]] return e;
  if (ss_on) {
    if (const AtomError e = program_ss(interpreter, host, plan.ss_generation, true, plan.ss, pll, plan.pll_shared, &result->ss_enable);
        e != AtomError::None) [[unlikely]] {
      return e;
    }
  }
  return AtomError::None;
}

uint8_t dce6_display_clock_pll(bool tahiti_pitcairn_verde_oland) {
  return static_cast<uint8_t>(tahiti_pitcairn_verde_oland ? legacy::ATOM_PPLL0 : legacy::ATOM_EXT_PLL1);
}

AtomError set_display_engine_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t clock_khz, uint8_t dce6_pll, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kSetPixelClock, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  if (table.frev == 1 && table.crev == 5) {
    namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V5;
    uint32_t clock = 0;
    if (!u16_10khz(clock_khz, &clock)) [[unlikely]] return AtomError::BadArgument;
    ps.set(p::ucCRTC, legacy::ATOM_CRTC_INVALID);
    ps.set(p::usPixelClock, clock);
    ps.set(p::ucPpll, legacy::ATOM_DCPLL);
    return execute(interpreter, command::kSetPixelClock, ps, run);
  }
  if (table.frev == 1 && table.crev == 6) {
    namespace p = legacy::PIXEL_CLOCK_PARAMETERS_V6;
    ps.set(p::ulDispEngClkFreq, clock_khz / 10);
    ps.set(p::ucPpll, dce6_pll);
    return execute(interpreter, command::kSetPixelClock, ps, run);
  }
  return AtomError::BadRevision;
}

AtomError set_dce_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDceClockArgs& a, uint32_t* actual_khz, AtomRun* run) {
  *actual_khz = 0;
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kSetDCEClock, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 2 || table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  namespace p = legacy::SET_DCE_CLOCK_PARAMETERS_V2_1;
  Params ps;
  ps.set(p::ulDCEClkFreq, a.clock_khz / 10);
  ps.set(p::ucDCEClkType, a.type);
  ps.set(p::ucDCEClkSrc, a.source);
  ps.set(p::ucDCEClkFlag, a.flags);
  ps.set(p::ucCRTC, a.crtc);
  if (const AtomError e = execute(interpreter, command::kSetDCEClock, ps, run); e != AtomError::None) [[unlikely]] return e;
  const uint64_t khz = uint64_t{ps.get(p::ulDCEClkFreq)} * 10;
  *actual_khz = khz > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(khz);
  return AtomError::None;
}

}  // namespace hardware::amd_atom
