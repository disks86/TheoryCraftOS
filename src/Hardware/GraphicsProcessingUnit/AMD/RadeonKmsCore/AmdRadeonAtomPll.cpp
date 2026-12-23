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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"

namespace hardware::amd_radeon {

namespace {
using namespace atom::def;

bool dp_mode(uint8_t mode) { return mode == kAtomEncoderModeDp || mode == kAtomEncoderModeDpMst; }

// Another enabled CRTC runs this PLL.
bool pll_shared(RadeonPll pll, uint32_t crtc, ArrayView<const PllUser> others) {
  for (const PllUser& u : others)
    if (u.enabled && u.crtc != crtc && u.pll == pll) return true;
  return false;
}

// The PLL-select bits of the v2 and v3 spread-spectrum forms; false for "no PLL".
bool ss_pll_select(RadeonPll pll, uint32_t* bits) {
  switch (pll) {
    case RadeonPll::Ppll1: *bits = kAtomPpllSsTypeV3P1pll; return true;
    case RadeonPll::Ppll2: *bits = kAtomPpllSsTypeV3P2pll; return true;
    case RadeonPll::Ppll0:
    case RadeonPll::Dcpll: *bits = kAtomPpllSsTypeV3Dcpll; return true;
    case RadeonPll::None: return false;
  }
  return false;
}
}  // namespace

SsLookup atom_ss_lookup(const AmdRadeonChip& chip, uint8_t mode, uint32_t mode_clock_khz, uint32_t dp_link_khz, uint8_t lcd_ss_id) {
  SsLookup l;
  if (dp_mode(mode)) {
    if (chip.dce4()) l = {SsTable::AsicInternal, kAsicInternalSsOnDp, dp_link_khz / 10};
  } else if (mode == kAtomEncoderModeLvds) {
    if (chip.dce4())
      l = {SsTable::AsicInternal, lcd_ss_id, mode_clock_khz / 10};
    else
      l = {SsTable::Ppll, lcd_ss_id, 0};
  } else if (mode == kAtomEncoderModeDvi) {
    if (chip.dce4()) l = {SsTable::AsicInternal, kAsicInternalSsOnTmds, mode_clock_khz / 10};
  } else if (mode == kAtomEncoderModeHdmi) {
    if (chip.dce4()) l = {SsTable::AsicInternal, kAsicInternalSsOnHdmi, mode_clock_khz / 10};
  }
  return l;
}

void atom_pll_flags(const AmdRadeonChip& chip, const AtomPllRequest& r, PllLimits* limits) {
  uint32_t flags = 0;
  const uint32_t clock = r.mode_clock_khz;
  if (chip.avivo()) {
    if (chip.is(Family::RS600) || chip.is(Family::RS690) || chip.is(Family::RS740)) flags |= pll_flag::kPreferClosestLower;
    flags |= (chip.dce32() && clock > 200000) ? pll_flag::kPreferHighFbDiv : pll_flag::kPreferLowRefDiv;
    if (chip.before(Family::RV770)) flags |= pll_flag::kPreferMinmOverMaxp;
    if (chip.dce41() || chip.dce61() || chip.dce8()) flags |= pll_flag::kUseFracFbDiv;
    if ((chip.is(Family::RS780) || chip.is(Family::RS880)) && !r.ss_enabled) flags |= pll_flag::kUseFracFbDiv;
    if ((chip.dce32() || r.imac11_1) && clock > 165000) flags |= pll_flag::kUseFracFbDiv;
  } else {
    flags |= pll_flag::kLegacy;
    flags |= clock > 200000 ? pll_flag::kPreferHighFbDiv : pll_flag::kPreferLowRefDiv;
  }
  if (r.lcd && r.ss_enabled && r.ss.refdiv != 0) {
    flags |= pll_flag::kUseRefDiv;
    limits->reference_div = r.ss.refdiv;
    if (chip.avivo() && !chip.is(Family::RS780) && !chip.is(Family::RS880)) flags |= pll_flag::kUseFracFbDiv;
  }
  if (chip.avivo()) {
    if (r.tv) flags |= pll_flag::kPreferClosestLower;
    if (r.lcd) flags |= pll_flag::kIsLcd;
  } else {
    if (!r.dac_encoder) flags |= pll_flag::kNoOddPostDiv;
    if (r.lvds_encoder) flags |= pll_flag::kUseRefDiv;
  }
  limits->flags = flags;
}

uint32_t atom_deep_colour_clock(uint8_t mode, uint32_t bpc, uint32_t clock_khz) {
  if (mode != kAtomEncoderModeHdmi) return clock_khz;
  switch (bpc) {
    case 10: return static_cast<uint32_t>(uint64_t{clock_khz} * 5 / 4);
    case 12: return static_cast<uint32_t>(uint64_t{clock_khz} * 3 / 2);
    case 16: return static_cast<uint32_t>(uint64_t{clock_khz} * 2);
    default: return clock_khz;
  }
}

AtomCall atom_adjust_pll(IAmdRadeonAtomRunner& runner, const AmdRadeonChip& chip, const AtomPllRequest& r, PllLimits* limits,
                         uint32_t* adjusted_khz) {
  // Without the table the mode clock is programmed; the AVIVO DVO1 encoder in 12-bit mode wants it doubled.
  uint32_t adjusted = r.mode_clock_khz;
  if (chip.avivo() && r.encoder_object_id == kEncoderObjectIdInternalKldscpDvo1) adjusted = r.mode_clock_khz * 2;
  *adjusted_khz = adjusted;
  if (!chip.dce3()) return AtomCall::NotApplicable;
  const uint32_t clock = atom_deep_colour_clock(r.encoder_mode, r.bpc, r.mode_clock_khz);
  AtomRevision rev;
  if (atom_revision(runner, atom::cmd::kAdjustDisplayPll, &rev) != AtomCall::Ok) return AtomCall::NoTable;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  const bool ss_on = r.ss_enabled && r.ss.percentage != 0;
  if (rev.crev == 1 || rev.crev == 2) {
    using P = atom::ps::AdjustDisplayPllParameters;
    AtomArgs args(P::kSize);
    args.put16(P::kUsPixelClock, clock / 10);
    args.put8(P::kUcTransmitterID, r.encoder_object_id);
    args.put8(P::kUcEncodeMode, r.encoder_mode);
    if (ss_on) args.put8(P::kUcConfig, kAdjustDisplayConfigSsEnable);
    const AtomCall run = runner.run(atom::cmd::kAdjustDisplayPll, args);
    if (run != AtomCall::Ok) [[unlikely]] return run;
    *adjusted_khz = args.get16(P::kUsPixelClock) * 10;
    return AtomCall::Ok;
  }
  if (rev.crev != 3) [[unlikely]] return AtomCall::UnknownRevision;
  using In = atom::ps::AdjustDisplayPllInputParametersV3;
  using Out = atom::ps::AdjustDisplayPllOutputParametersV3;
  AtomArgs args(In::kSize);
  uint32_t config = ss_on ? kDisppllConfigSsEnable : 0;
  uint32_t input_clock = clock;
  if (dp_mode(r.encoder_mode)) {
    // DP: the link clock in place of the pixel clock, and always coherent.
    config |= kDisppllConfigCoherentMode;
    input_clock = r.dp_link_khz;
  } else if (r.dfp) {
    config |= r.coherent ? kDisppllConfigCoherentMode : 0;
    config |= r.dual_link ? kDisppllConfigDualLink : 0;
  }
  args.put16(In::kUsPixelClock, input_clock / 10);
  args.put8(In::kUcTransmitterID, r.encoder_object_id);
  args.put8(In::kUcEncodeMode, r.encoder_mode);
  args.put8(In::kUcDispPllConfig, config);
  args.put8(In::kUcExtTransmitterID, r.bridge_object_id);
  const AtomCall run = runner.run(atom::cmd::kAdjustDisplayPll, args);
  if (run != AtomCall::Ok) [[unlikely]] return run;
  const uint64_t freq = uint64_t{args.get32(Out::kUlDispPllFreq)} * 10;
  if (freq > 0xffffffffull) [[unlikely]] return AtomCall::BadArgument;
  *adjusted_khz = static_cast<uint32_t>(freq);
  const uint32_t ref_div = args.get8(Out::kUcRefDiv), post_div = args.get8(Out::kUcPostDiv);
  if (ref_div != 0) {
    limits->flags |= pll_flag::kUseFracFbDiv | pll_flag::kUseRefDiv;
    limits->reference_div = ref_div;
  }
  if (post_div != 0) {
    limits->flags |= pll_flag::kUseFracFbDiv | pll_flag::kUsePostDiv;
    limits->post_div = post_div;
  }
  return AtomCall::Ok;
}

AtomCall atom_set_pixel_clock(IAmdRadeonAtomRunner& runner, const AtomPixelClock& c) {
  AtomRevision rev;
  const AtomCall found = atom_revision(runner, atom::cmd::kSetPixelClock, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  const PllResult& d = c.dividers;
  const bool hdmi = c.encoder_mode == kAtomEncoderModeHdmi;
  switch (rev.crev) {
    case 1:
    case 2: {
      // v1.1 cannot turn a PLL off.
      if (rev.crev == 1 && c.clock_khz == 0) return AtomCall::NotApplicable;
      using P = atom::ps::PixelClockParametersV2;   // v1.1 is the same layout with byte 11 as padding
      static_assert(atom::ps::PixelClockParameters::kUcCRTC == P::kUcCRTC && atom::ps::PixelClockParameters::kUcRefDivSrc == P::kUcRefDivSrc);
      AtomArgs args(P::kSize);
      args.put16(P::kUsPixelClock, c.clock_khz / 10);
      args.put16(P::kUsRefDiv, d.ref_div);
      args.put16(P::kUsFbDiv, d.fb_div);
      args.put8(P::kUcFracFbDiv, d.frac_fb_div);
      args.put8(P::kUcPostDiv, d.post_div);
      args.put8(P::kUcPpll, c.pll_id);
      args.put8(P::kUcCRTC, c.crtc);
      args.put8(P::kUcRefDivSrc, 1);
      return runner.run(atom::cmd::kSetPixelClock, args);
    }
    case 3: {
      using P = atom::ps::PixelClockParametersV3;
      AtomArgs args(P::kSize);
      args.put16(P::kUsPixelClock, c.clock_khz / 10);
      args.put16(P::kUsRefDiv, d.ref_div);
      args.put16(P::kUsFbDiv, d.fb_div);
      args.put8(P::kUcFracFbDiv, d.frac_fb_div);
      args.put8(P::kUcPostDiv, d.post_div);
      args.put8(P::kUcPpll, c.pll_id);
      uint32_t misc = c.crtc == 1 ? kPixelClockMiscCrtcSelCrtc2 : kPixelClockMiscCrtcSelCrtc1;
      misc |= c.external_ss ? kPixelClockMiscRefDivSrc : 0;
      args.put8(P::kUcMiscInfo, misc);
      args.put8(P::kUcTransmitterId, c.encoder_id);
      args.put8(P::kUcEncoderMode, c.encoder_mode);
      return runner.run(atom::cmd::kSetPixelClock, args);
    }
    case 5: {
      using P = atom::ps::PixelClockParametersV5;
      AtomArgs args(P::kSize);
      args.put8(P::kUcCRTC, c.crtc);
      args.put16(P::kUsPixelClock, c.clock_khz / 10);
      args.put8(P::kUcRefDiv, d.ref_div);
      args.put16(P::kUsFbDiv, d.fb_div);
      args.put32(P::kUlFbDivDecFrac, d.frac_fb_div * 100000u);
      args.put8(P::kUcPostDiv, d.post_div);
      uint32_t misc = c.external_ss ? kPixelClockV5MiscRefDivSrc : 0;
      // The v1.5 depth codes: 10 bpc takes the code named 32 bpp and 12 bpc the one named 30 bpp.
      if (hdmi) misc |= c.bpc == 10 ? kPixelClockV5MiscHdmi32bpp : c.bpc == 12 ? kPixelClockV5MiscHdmi30bpp : kPixelClockV5MiscHdmi24bpp;
      args.put8(P::kUcMiscInfo, misc);
      args.put8(P::kUcTransmitterID, c.encoder_id);
      args.put8(P::kUcEncoderMode, c.encoder_mode);
      args.put8(P::kUcPpll, c.pll_id);
      return runner.run(atom::cmd::kSetPixelClock, args);
    }
    case 6: {
      using P = atom::ps::PixelClockParametersV6;
      const uint32_t clock = c.clock_khz / 10;
      if (clock > 0xffffff || c.crtc > 0xff) [[unlikely]] return AtomCall::BadArgument;
      AtomArgs args(P::kSize);
      args.put32(P::kUlDispEngClkFreq, c.crtc << 24 | clock);
      args.put8(P::kUcRefDiv, d.ref_div);
      args.put16(P::kUsFbDiv, d.fb_div);
      args.put32(P::kUlFbDivDecFrac, d.frac_fb_div * 100000u);
      args.put8(P::kUcPostDiv, d.post_div);
      uint32_t misc = c.external_ss ? kPixelClockV6MiscRefDivSrc : 0;
      if (hdmi) {
        misc |= c.bpc == 10   ? kPixelClockV6MiscHdmi30bppV6
                : c.bpc == 12 ? kPixelClockV6MiscHdmi36bppV6
                : c.bpc == 16 ? kPixelClockV6MiscHdmi48bpp
                              : kPixelClockV6MiscHdmi24bpp;
      }
      args.put8(P::kUcMiscInfo, misc);
      args.put8(P::kUcTransmitterID, c.encoder_id);
      args.put8(P::kUcEncoderMode, c.encoder_mode);
      args.put8(P::kUcPpll, c.pll_id);
      return runner.run(atom::cmd::kSetPixelClock, args);
    }
    default: return AtomCall::UnknownRevision;
  }
}

bool atom_ss_amount_step(const PllResult& d, uint32_t reference_freq, RadeonSpreadSpectrum* ss) {
  const uint64_t divider = uint64_t{100} * ss->percentage_divider;
  const uint64_t step_divisor = uint64_t{125} * 25 * reference_freq / 100;
  if (divider == 0 || step_divisor == 0) [[unlikely]] return false;
  const uint64_t amount = ((uint64_t{d.fb_div} * 10 + d.frac_fb_div) * ss->percentage) / divider;
  // The integer part in bits 7:0 and (as the driver computes it) amount - amount / 10 in bits 11:8.
  uint64_t field = (amount / 10) & kAtomPpllSsAmountV2FbdivMask;
  field |= ((amount - amount / 10) << kAtomPpllSsAmountV2NfracShift) & kAtomPpllSsAmountV2NfracMask;
  const uint64_t k = (ss->type & kAtomPpllSsTypeV2CentreSpread) ? 4 : 2;
  const uint64_t step = (k * amount * d.ref_div * (uint64_t{ss->rate} * 2048)) / step_divisor;
  if (step > 0xffff) [[unlikely]] return false;
  ss->amount = static_cast<uint32_t>(field);
  ss->step16 = static_cast<uint32_t>(step);
  return true;
}

void atom_disable_ss_registers(AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip, RadeonPll pll) {
  if (pll != RadeonPll::Ppll1 && pll != RadeonPll::Ppll2) return;
  const bool first = pll == RadeonPll::Ppll1;
  if (chip.dce4()) {
    access.update(first ? reg::evergreen_reg::kEvergreenP1pllSsCntl : reg::evergreen_reg::kEvergreenP2pllSsCntl,
                  reg::evergreen_reg::kEvergreenPxpllSsEn, 0);
  } else if (chip.avivo()) {
    access.update(first ? reg::r500_reg::kAvivoP1pllIntSsCntl : reg::r500_reg::kAvivoP2pllIntSsCntl, 1u, 0);   // bit 0: SS enable
  }
}

AtomCall atom_program_ss(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip, bool enable,
                         RadeonPll pll, uint32_t crtc, const RadeonSpreadSpectrum& ss, ArrayView<const PllUser> others) {
  if (enable) {
    // Turning it on again over an already programmed PLL can upset the picture: a zero or external entry is left alone.
    if (ss.percentage == 0 || (ss.type & kAtomExternalSsMask) != 0) return AtomCall::NotApplicable;
  } else if (pll_shared(pll, crtc, others)) {
    return AtomCall::NotApplicable;
  }
  const uint32_t on = enable ? kAtomEnable : kAtomDisable;
  const uint32_t centre = ss.type & kAtomSsCentreSpreadModeMask;
  if (chip.dce5()) {
    uint32_t select = 0;
    if (!ss_pll_select(pll, &select)) return AtomCall::NotApplicable;
    using P = atom::ps::EnableSpreadSpectrumOnPpllV3;
    AtomArgs args(P::kSize);
    args.put16(P::kUsSpreadSpectrumAmountFrac, 0);
    args.put8(P::kUcSpreadSpectrumType, centre | select);
    args.put16(P::kUsSpreadSpectrumAmount, ss.amount);
    args.put16(P::kUsSpreadSpectrumStep, ss.step16);
    args.put8(P::kUcEnable, on);
    return runner.run(atom::cmd::kEnableSpreadSpectrumOnPPLL, args);
  }
  if (chip.dce4()) {
    uint32_t select = 0;
    if (!ss_pll_select(pll, &select)) return AtomCall::NotApplicable;
    using P = atom::ps::EnableSpreadSpectrumOnPpllV2;
    AtomArgs args(P::kSize);
    args.put16(P::kUsSpreadSpectrumPercentage, ss.percentage);
    args.put8(P::kUcSpreadSpectrumType, centre | select);
    args.put16(P::kUsSpreadSpectrumAmount, ss.amount);
    args.put16(P::kUsSpreadSpectrumStep, ss.step16);
    args.put8(P::kUcEnable, on);
    return runner.run(atom::cmd::kEnableSpreadSpectrumOnPPLL, args);
  }
  if (chip.dce3()) {
    using P = atom::ps::EnableSpreadSpectrumOnPpll;
    AtomArgs args(P::kSize);
    args.put16(P::kUsSpreadSpectrumPercentage, ss.percentage);
    args.put8(P::kUcSpreadSpectrumType, centre);
    args.put8(P::kUcSpreadSpectrumStep, ss.step);
    args.put8(P::kUcSpreadSpectrumDelay, ss.delay);
    args.put8(P::kUcSpreadSpectrumRange, ss.range);
    args.put8(P::kUcPpll, atom_pll_id(pll));
    args.put8(P::kUcEnable, on);
    return runner.run(atom::cmd::kEnableSpreadSpectrumOnPPLL, args);
  }
  if (chip.avivo()) {
    if (!enable || ss.percentage == 0 || (ss.type & kAtomExternalSsMask) != 0) {
      atom_disable_ss_registers(access, chip, pll);
      return AtomCall::Ok;
    }
    using P = atom::ps::EnableLvdsSsParametersV2;
    AtomArgs args(P::kSize);
    args.put16(P::kUsSpreadSpectrumPercentage, ss.percentage);
    args.put8(P::kUcSpreadSpectrumType, centre);
    args.put8(P::kUcSpreadSpectrumStep, ss.step);
    args.put8(P::kUcSpreadSpectrumDelay, ss.delay);
    args.put8(P::kUcSpreadSpectrumRange, ss.range);
    args.put8(P::kUcEnable, on);
    return runner.run(atom::cmd::kEnableSpreadSpectrumOnPPLL, args);
  }
  // The r4xx ATOM path: the first LVDS form; nothing turns it off there (no PLL SS register of these chips is known).
  if (!enable) return AtomCall::NotApplicable;
  using P = atom::ps::EnableLvdsSsParameters;
  AtomArgs args(P::kSize);
  args.put16(P::kUsSpreadSpectrumPercentage, ss.percentage);
  args.put8(P::kUcSpreadSpectrumType, centre);
  args.put8(P::kUcSpreadSpectrumStepSize_Delay, ((ss.step & 3u) << 2) | ((ss.delay & 7u) << 4));
  args.put8(P::kUcEnable, on);
  return runner.run(atom::cmd::kEnableSpreadSpectrumOnPPLL, args);
}

AtomCall atom_set_pll(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip, const AtomPllRequest& r,
                      const PllLimits& base, ArrayView<const PllUser> others, AtomPllOutcome* out) {
  if (r.mode_clock_khz == 0) [[unlikely]] return AtomCall::BadArgument;
  // "No PLL" (12.7: DisplayPort from the external or DCPLL clock): there is nothing to program.
  if (r.pll == RadeonPll::None) return AtomCall::NotApplicable;
  PllLimits limits = base;   // its reference_div stays the BIOS value that USE_REF_DIV refers to (the pre-AVIVO LVDS panel)
  atom_pll_flags(chip, r, &limits);
  AtomPllOutcome o;
  const AtomCall adjust = atom_adjust_pll(runner, chip, r, &limits, &o.adjusted_khz);
  if (adjust != AtomCall::Ok && adjust != AtomCall::NotApplicable && adjust != AtomCall::NoTable) [[unlikely]] return adjust;
  // TV outputs take the legacy search on every chip (it suits their clocks on some boards).
  const bool found = (r.tv || !chip.avivo()) ? compute_pll_legacy(limits, o.adjusted_khz, &o.dividers)
                                             : compute_pll_avivo(limits, o.adjusted_khz, &o.dividers);
  if (!found) [[unlikely]] return AtomCall::BadArgument;
  const AtomCall off = atom_program_ss(runner, access, chip, false, r.pll, r.crtc, r.ss, others);
  if (off != AtomCall::Ok && off != AtomCall::NotApplicable) [[unlikely]] return off;
  AtomPixelClock clock;
  clock.crtc = r.crtc;
  clock.pll_id = atom_pll_id(r.pll);
  // DCE5 and later get the deep-colour (adjusted) clock for HDMI above 8 bpc, everything else the mode clock.
  clock.clock_khz = (chip.dce5() && r.encoder_mode == kAtomEncoderModeHdmi && r.bpc > 8) ? o.adjusted_khz : r.mode_clock_khz;
  clock.dividers = o.dividers;
  clock.encoder_mode = r.encoder_mode;
  clock.encoder_id = r.encoder_object_id;
  clock.bpc = r.bpc;
  clock.external_ss = r.ss_enabled && (r.ss.type & kAtomExternalSsMask) != 0;
  const AtomCall set = atom_set_pixel_clock(runner, clock);
  if (set != AtomCall::Ok) [[unlikely]] return set;
  if (r.ss_enabled) {
    RadeonSpreadSpectrum ss = r.ss;
    if (chip.dce4() && !atom_ss_amount_step(o.dividers, limits.reference_freq, &ss)) [[unlikely]] return AtomCall::BadArgument;
    const AtomCall on = atom_program_ss(runner, access, chip, true, r.pll, r.crtc, ss, others);
    if (on != AtomCall::Ok && on != AtomCall::NotApplicable) [[unlikely]] return on;
    o.ss_programmed = on == AtomCall::Ok;
  }
  *out = o;
  return AtomCall::Ok;
}

AtomCall atom_disp_eng_pll_init(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip,
                                uint32_t dispclk_10khz, const RadeonSpreadSpectrum* dcpll_ss) {
  if (!chip.dce4()) return AtomCall::NotApplicable;
  const bool around_ss = !chip.dce6() && dcpll_ss != nullptr;
  constexpr uint32_t kNoCrtc = 0xffffffffu;   // "no CRTC": the DCPLL is nobody's, so nothing can share it
  if (around_ss) {
    const AtomCall off = atom_program_ss(runner, access, chip, false, RadeonPll::Dcpll, kNoCrtc, *dcpll_ss, ArrayView<const PllUser>());
    if (off != AtomCall::Ok && off != AtomCall::NotApplicable) [[unlikely]] return off;
  }
  AtomRevision rev;
  const AtomCall found = atom_revision(runner, atom::cmd::kSetPixelClock, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1 || (rev.crev != 5 && rev.crev != 6)) [[unlikely]] return AtomCall::UnknownRevision;
  AtomCall set;
  if (rev.crev == 5) {
    using P = atom::ps::PixelClockParametersV5;
    AtomArgs args(P::kSize);
    args.put8(P::kUcCRTC, kAtomCrtcInvalid);
    args.put16(P::kUsPixelClock, dispclk_10khz);
    args.put8(P::kUcPpll, kAtomDcpll);
    set = runner.run(atom::cmd::kSetPixelClock, args);
  } else {
    using P = atom::ps::PixelClockParametersV6;
    AtomArgs args(P::kSize);
    args.put32(P::kUlDispEngClkFreq, dispclk_10khz);
    args.put8(P::kUcPpll, (chip.dce61() || chip.dce8()) ? kAtomExtPll1 : chip.dce6() ? kAtomPpll0 : kAtomDcpll);
    set = runner.run(atom::cmd::kSetPixelClock, args);
  }
  if (set != AtomCall::Ok) [[unlikely]] return set;
  if (around_ss) {
    const AtomCall on = atom_program_ss(runner, access, chip, true, RadeonPll::Dcpll, kNoCrtc, *dcpll_ss, ArrayView<const PllUser>());
    if (on != AtomCall::Ok && on != AtomCall::NotApplicable) [[unlikely]] return on;
  }
  return AtomCall::Ok;
}

AtomCall atom_pll_off(IAmdRadeonAtomRunner& runner, const AmdRadeonChip& chip, uint32_t crtc, RadeonPll pll,
                      ArrayView<const PllUser> others) {
  // Only the other CRTCs count: the one being disabled is not a user any more.
  for (const PllUser& u : others)
    if (u.enabled && u.crtc != crtc && u.pll == pll) return AtomCall::NotApplicable;
  if (!pll_turn_off(chip, pll, ArrayView<const PllUser>())) return AtomCall::NotApplicable;
  AtomPixelClock c;
  c.crtc = crtc;
  c.pll_id = atom_pll_id(pll);
  c.clock_khz = 0;
  c.bpc = 0;
  return atom_set_pixel_clock(runner, c);
}

}  // namespace hardware::amd_radeon
