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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"

namespace hardware::amd_display {

namespace {
using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using V = AmdDisplayVersion;
using Sig = AmdDisplayClockSignal;

constexpr uint64_t kMillion = 1'000'000;

// floor(a x b / c) with a 128-bit product; false when c is 0 or the quotient does not fit 64 bits. The division is a 64-step long
// division so that no compiler runtime routine (__udivti3) is needed in the kernel.
[[nodiscard]] bool mul_div(uint64_t a, uint64_t b, uint64_t c, uint64_t* out) {
  if (c == 0) [[unlikely]] return false;
  const unsigned __int128 product = static_cast<unsigned __int128>(a) * b;
  const uint64_t high = uint64_t(product >> 64), low = uint64_t(product);
  if (high >= c) [[unlikely]] return false;
  uint64_t remainder = high, quotient = 0;
  for (int bit = 63; bit >= 0; --bit) {
    const uint64_t carry = remainder >> 63;
    remainder = remainder << 1 | ((low >> bit) & 1);
    const bool take = (carry != 0) | (remainder >= c);
    remainder -= take ? c : 0;
    quotient |= uint64_t(take) << bit;
  }
  *out = quotient;
  return true;
}

// The per-OTG / per-encoder fields of the shared DCCG registers, by instance 0..3.
constexpr Fd kDtbclkPGate[4] = {Fd::DccgGateDisableCntl5_DtbclkP0GateDisable, Fd::DccgGateDisableCntl5_DtbclkP1GateDisable,
                                Fd::DccgGateDisableCntl5_DtbclkP2GateDisable, Fd::DccgGateDisableCntl5_DtbclkP3GateDisable};
constexpr Fd kSymclk32SeGate[4] = {Fd::DccgGateDisableCntl3_Symclk32Se0GateDisable, Fd::DccgGateDisableCntl3_Symclk32Se1GateDisable,
                                   Fd::DccgGateDisableCntl3_Symclk32Se2GateDisable, Fd::DccgGateDisableCntl3_Symclk32Se3GateDisable};
constexpr Fd kSymclk32RootSeGate[4] = {Fd::DccgGateDisableCntl3_Symclk32RootSe0GateDisable, Fd::DccgGateDisableCntl3_Symclk32RootSe1GateDisable,
                                       Fd::DccgGateDisableCntl3_Symclk32RootSe2GateDisable, Fd::DccgGateDisableCntl3_Symclk32RootSe3GateDisable};
constexpr Fd kSymclk32LeGate[4] = {Fd::DccgGateDisableCntl3_Symclk32Le0GateDisable, Fd::DccgGateDisableCntl3_Symclk32Le1GateDisable,
                                   Fd::DccgGateDisableCntl3_Symclk32Le2GateDisable, Fd::DccgGateDisableCntl3_Symclk32Le3GateDisable};
constexpr Fd kSymclk32RootLeGate[4] = {Fd::DccgGateDisableCntl3_Symclk32RootLe0GateDisable, Fd::DccgGateDisableCntl3_Symclk32RootLe1GateDisable,
                                       Fd::DccgGateDisableCntl3_Symclk32RootLe2GateDisable, Fd::DccgGateDisableCntl3_Symclk32RootLe3GateDisable};
constexpr Fd kDpdtoInt[4] = {Fd::OtgPixelRateDiv_Dpdto0Int, Fd::OtgPixelRateDiv_Dpdto1Int, Fd::OtgPixelRateDiv_Dpdto2Int, Fd::OtgPixelRateDiv_Dpdto3Int};
constexpr Fd kDivk1[4] = {Fd::OtgPixelRateDiv_Otg0PixelRateDivk1, Fd::OtgPixelRateDiv_Otg1PixelRateDivk1, Fd::OtgPixelRateDiv_Otg2PixelRateDivk1,
                          Fd::OtgPixelRateDiv_Otg3PixelRateDivk1};
constexpr Fd kDivk2[4] = {Fd::OtgPixelRateDiv_Otg0PixelRateDivk2, Fd::OtgPixelRateDiv_Otg1PixelRateDivk2, Fd::OtgPixelRateDiv_Otg2PixelRateDivk2,
                          Fd::OtgPixelRateDiv_Otg3PixelRateDivk2};
constexpr Fd kTmdsDiv[4] = {Fd::OtgPixelRateDiv_Otg0TmdsPixelRateDiv, Fd::OtgPixelRateDiv_Otg1TmdsPixelRateDiv, Fd::OtgPixelRateDiv_Otg2TmdsPixelRateDiv,
                            Fd::OtgPixelRateDiv_Otg3TmdsPixelRateDiv};
constexpr Fd kDtbclkPEn[4] = {Fd::DtbclkPCntl_DtbclkP0En, Fd::DtbclkPCntl_DtbclkP1En, Fd::DtbclkPCntl_DtbclkP2En, Fd::DtbclkPCntl_DtbclkP3En};
constexpr Fd kDtbclkPSrc[4] = {Fd::DtbclkPCntl_DtbclkP0SrcSel, Fd::DtbclkPCntl_DtbclkP1SrcSel, Fd::DtbclkPCntl_DtbclkP2SrcSel, Fd::DtbclkPCntl_DtbclkP3SrcSel};
constexpr Fd kSymclk32SeEn[4] = {Fd::Symclk32SeCntl_Symclk32Se0En, Fd::Symclk32SeCntl_Symclk32Se1En, Fd::Symclk32SeCntl_Symclk32Se2En,
                                 Fd::Symclk32SeCntl_Symclk32Se3En};
constexpr Fd kSymclk32SeSrc[4] = {Fd::Symclk32SeCntl_Symclk32Se0SrcSel, Fd::Symclk32SeCntl_Symclk32Se1SrcSel, Fd::Symclk32SeCntl_Symclk32Se2SrcSel,
                                  Fd::Symclk32SeCntl_Symclk32Se3SrcSel};
constexpr Fd kSymclk32LeEn[4] = {Fd::Symclk32LeCntl_Symclk32Le0En, Fd::Symclk32LeCntl_Symclk32Le1En, Fd::Symclk32LeCntl_Symclk32Le2En,
                                 Fd::Symclk32LeCntl_Symclk32Le3En};
constexpr Fd kSymclk32LeSrc[4] = {Fd::Symclk32LeCntl_Symclk32Le0SrcSel, Fd::Symclk32LeCntl_Symclk32Le1SrcSel, Fd::Symclk32LeCntl_Symclk32Le2SrcSel,
                                  Fd::Symclk32LeCntl_Symclk32Le3SrcSel};
constexpr Fd kDpstreamEn[4] = {Fd::DpstreamclkCntl_Dpstreamclk0En, Fd::DpstreamclkCntl_Dpstreamclk1En, Fd::DpstreamclkCntl_Dpstreamclk2En,
                               Fd::DpstreamclkCntl_Dpstreamclk3En};
constexpr Fd kDpstreamSrc[4] = {Fd::DpstreamclkCntl_Dpstreamclk0SrcSel, Fd::DpstreamclkCntl_Dpstreamclk1SrcSel, Fd::DpstreamclkCntl_Dpstreamclk2SrcSel,
                                Fd::DpstreamclkCntl_Dpstreamclk3SrcSel};
constexpr Fd kDpstreamPipeEn[4] = {Fd::DpstreamclkCntl_DpstreamclkPipe0En, Fd::DpstreamclkCntl_DpstreamclkPipe1En, Fd::DpstreamclkCntl_DpstreamclkPipe2En,
                                   Fd::DpstreamclkCntl_DpstreamclkPipe3En};

// PHYPLL A..G pixel clock resync and PHY A..E symbol clock fields.
struct PhyPllFields {
  Fd deep_color, double_rate;
};
constexpr PhyPllFields kPhyPll[7] = {
    {Fd::PhypllaPixclkResyncCntl_PhypllaDccgDeepColorCntl, Fd::PhypllaPixclkResyncCntl_PhypllaPixclkDoubleRateEnable},
    {Fd::PhypllbPixclkResyncCntl_PhypllbDccgDeepColorCntl, Fd::PhypllbPixclkResyncCntl_PhypllbPixclkDoubleRateEnable},
    {Fd::PhypllcPixclkResyncCntl_PhypllcDccgDeepColorCntl, Fd::PhypllcPixclkResyncCntl_PhypllcPixclkDoubleRateEnable},
    {Fd::PhyplldPixclkResyncCntl_PhyplldDccgDeepColorCntl, Fd::PhyplldPixclkResyncCntl_PhyplldPixclkDoubleRateEnable},
    {Fd::PhypllePixclkResyncCntl_PhyplleDccgDeepColorCntl, Fd::PhypllePixclkResyncCntl_PhypllePixclkDoubleRateEnable},
    {Fd::PhypllfPixclkResyncCntl_PhypllfDccgDeepColorCntl, Fd::PhypllfPixclkResyncCntl_PhypllfPixclkDoubleRateEnable},
    {Fd::PhypllgPixclkResyncCntl_PhypllgDccgDeepColorCntl, Fd::PhypllgPixclkResyncCntl_PhypllgPixclkDoubleRateEnable},
};
struct PhySymclkFields {
  Fd force_en, force_src, en, src;
};
constexpr PhySymclkFields kPhySymclk[5] = {
    {Fd::PhyaSymclkClockCntl_PhyasymclkForceEn, Fd::PhyaSymclkClockCntl_PhyasymclkForceSrcSel, Fd::PhyaSymclkClockCntl_PhyasymclkEn,
     Fd::PhyaSymclkClockCntl_PhyasymclkSrcSel},
    {Fd::PhybSymclkClockCntl_PhybsymclkForceEn, Fd::PhybSymclkClockCntl_PhybsymclkForceSrcSel, Fd::PhybSymclkClockCntl_PhybsymclkEn,
     Fd::PhybSymclkClockCntl_PhybsymclkSrcSel},
    {Fd::PhycSymclkClockCntl_PhycsymclkForceEn, Fd::PhycSymclkClockCntl_PhycsymclkForceSrcSel, Fd::PhycSymclkClockCntl_PhycsymclkEn,
     Fd::PhycSymclkClockCntl_PhycsymclkSrcSel},
    {Fd::PhydSymclkClockCntl_PhydsymclkForceEn, Fd::PhydSymclkClockCntl_PhydsymclkForceSrcSel, Fd::PhydSymclkClockCntl_PhydsymclkEn,
     Fd::PhydSymclkClockCntl_PhydsymclkSrcSel},
    {Fd::PhyeSymclkClockCntl_PhyesymclkForceEn, Fd::PhyeSymclkClockCntl_PhyesymclkForceSrcSel, Fd::PhyeSymclkClockCntl_PhyesymclkEn,
     Fd::PhyeSymclkClockCntl_PhyesymclkSrcSel},
};

// DCCG_DEEP_COLOR_CNTL: 0 = 8 bpc (and 6), 1 = 10, 2 = 12, 3 = 16.
[[nodiscard]] bool deep_color_code(uint32_t bpc, uint32_t* code) {
  switch (bpc) {
    case 6: case 8: *code = 0; return true;
    case 10: *code = 1; return true;
    case 12: *code = 2; return true;
    case 16: *code = 3; return true;
    default: return false;
  }
}

[[nodiscard]] bool dce_before_112(V v) {
  switch (v) {
    case V::Dce60: case V::Dce61: case V::Dce64: case V::Dce80: case V::Dce81: case V::Dce83: case V::Dce100: case V::Dce110: return true;
    default: return false;
  }
}
}  // namespace

// ---- arithmetic

bool amd_display_pll_requested_clock(AmdDisplayClockSignal signal, uint32_t pixel_clock_100hz, uint32_t bpc, AmdPixelEncoding encoding,
                                     uint32_t dp_link_rate_code, uint32_t* out_100hz) {
  uint32_t code = 0;
  if (!deep_color_code(bpc, &code)) [[unlikely]] return false;
  if (signal == Sig::DisplayPort || signal == Sig::Edp) {
    if (dp_link_rate_code == 0 || dp_link_rate_code > 0xFF) [[unlikely]] return false;
    *out_100hz = dp_link_rate_code * 270'000;   // 27 MHz per rate unit, in 100 Hz
    return true;
  }
  uint64_t clock = pixel_clock_100hz;
  if (encoding == AmdPixelEncoding::YCbCr420) clock /= 2;
  if (signal == Sig::HdmiTmds && encoding != AmdPixelEncoding::YCbCr422) {
    constexpr uint32_t kNumerator[4] = {4, 5, 6, 8};   // x 1, 5/4, 6/4, 2
    clock = clock * kNumerator[code] / 4;
  }
  if (clock > 0xFFFFFFFFu) [[unlikely]] return false;
  *out_100hz = uint32_t(clock);
  return true;
}

AmdPllLimits amd_display_pll_hdmi_limits(const AmdPllLimits& normal) {
  AmdPllLimits hdmi = normal;
  hdmi.input_min_khz = normal.crystal_khz / 2;
  hdmi.input_max_khz = normal.crystal_khz;
  return hdmi;
}

bool amd_display_pll_dividers(const AmdPllLimits& l, uint32_t clock_100hz, uint32_t error, AmdPllDividers* out) {
  if (clock_100hz == 0 || l.crystal_khz == 0 || l.input_min_khz == 0 || l.input_max_khz < l.input_min_khz || l.vco_max_khz < l.vco_min_khz ||
      l.post_div_max == 0 || l.ref_div_max == 0 || l.post_div_max > 0xFFFF || l.ref_div_max > 0xFFFF || l.fixed_post_div > 0xFFFF ||
      l.fixed_ref_div > 0xFFFF) [[unlikely]]
    return false;
  // Step 3: the divider ranges (the VCO limits in 100 Hz).
  const uint64_t vco_min = uint64_t(l.vco_min_khz) * 10, vco_max = uint64_t(l.vco_max_khz) * 10;
  uint64_t post_min = (vco_min + clock_100hz - 1) / clock_100hz, post_max = vco_max / clock_100hz;
  post_min = post_min < 1 ? 1 : post_min;
  post_max = post_max < l.post_div_max ? post_max : l.post_div_max;
  if (l.fixed_post_div != 0) post_min = post_max = l.fixed_post_div;
  uint64_t ref_min = l.crystal_khz / l.input_max_khz, ref_max = l.crystal_khz / l.input_min_khz;
  ref_min = ref_min < 1 ? 1 : ref_min;
  ref_max = ref_max < l.ref_div_max ? ref_max : l.ref_div_max;
  if (l.fixed_ref_div != 0) ref_min = ref_max = l.fixed_ref_div;
  if (post_min > post_max || ref_min > ref_max) [[unlikely]] return false;

  uint64_t grow = error;
  for (;;) {
    // Step 4: the tolerance, at least 1.
    uint64_t tolerance = 0;
    if (!mul_div(clock_100hz, grow, 100'000, &tolerance)) tolerance = ~uint64_t{0};
    tolerance = tolerance < 1 ? 1 : tolerance;
    // Step 5: post divider from high to low, reference divider from low to high.
    for (uint64_t post = post_max; post >= post_min; --post) {
      for (uint64_t ref = ref_min; ref <= ref_max; ++ref) {
        // feedback (10^-6) = round(clock x ref x post x 10^6 / (crystal x 10)): ten times that, plus 5, over 10.
        uint64_t ten_times = 0;
        if (!mul_div(uint64_t(clock_100hz) * ref * post, 10 * kMillion, uint64_t(l.crystal_khz) * 10, &ten_times)) [[unlikely]] continue;
        const uint64_t feedback = (ten_times + 5) / 10;
        if (feedback == 0 || feedback / kMillion > 0xFFFFFFFFu) [[unlikely]] continue;
        uint64_t actual = 0;
        if (!mul_div(feedback, uint64_t(l.crystal_khz) * 10, ref * post * kMillion, &actual)) [[unlikely]] continue;
        const uint64_t vco = actual * post;
        if (vco < vco_min || vco > vco_max) continue;
        const uint64_t distance = actual > clock_100hz ? actual - clock_100hz : clock_100hz - actual;
        if (distance > tolerance) continue;
        out->ref_div = uint32_t(ref);
        out->post_div = uint32_t(post);
        out->feedback = uint32_t(feedback / kMillion);
        out->fraction = uint32_t(feedback % kMillion);
        out->actual_100hz = uint32_t(actual);
        out->vco_100hz = vco;
        return true;
      }
    }
    if (tolerance >= clock_100hz) return false;   // nothing in range at any tolerance
    const uint64_t step = grow / 10;
    grow += step < 1 ? 1 : step;
  }
}

bool amd_display_pll_spread_spectrum(const AmdPllDividers& d, uint32_t crystal_khz, const AmdSpreadSpectrumEntry& ss, AmdSpreadSpectrumValues* out) {
  if (crystal_khz == 0 || ss.percentage_divider == 0 || ss.modulation_hz == 0 || d.ref_div == 0 || d.fraction >= kMillion) [[unlikely]]
    return false;
  // fb (10^-6 units); amount = fb x percentage / (100 x divider), kept as the fraction N / D with D = 100 x divider x 10^6.
  const uint64_t fb = uint64_t(d.feedback) * kMillion + d.fraction;
  uint64_t numerator = 0;
  if (__builtin_mul_overflow(fb, uint64_t{ss.percentage}, &numerator)) [[unlikely]] return false;
  const uint64_t denominator = uint64_t(100) * ss.percentage_divider * kMillion;
  const uint64_t whole = numerator / denominator, rest = numerator % denominator;
  // nfrac = first decimal digit of the fraction; ds_frac_amount = the remainder after it x 65536.
  const uint64_t tenths = rest * 10;   // rest < denominator < 2^59
  const uint64_t nfrac = tenths / denominator;
  uint64_t frac_amount = 0;
  if (!mul_div(tenths - nfrac * denominator, 65536, denominator, &frac_amount)) [[unlikely]] return false;
  // modulation time = crystal kHz x 1000 / (ref x modulation Hz) / (4 centre, 2 down);
  // ds_frac_size = amount / modulation time x 65536 x 10 = fb x pct x ref x mod x k x 64 / (divider x crystal x 9765625)
  // (65536 x 10 / (100 x 10^6 x 1000) reduces to 64 / 9765625).
  const uint64_t k = ss.centre ? 4 : 2;
  uint64_t scale = 0, divisor = 0, size = 0;
  if (__builtin_mul_overflow(uint64_t(d.ref_div) * ss.modulation_hz, k * 64, &scale) ||
      __builtin_mul_overflow(uint64_t(ss.percentage_divider) * crystal_khz, uint64_t{9'765'625}, &divisor)) [[unlikely]]
    return false;
  if (!mul_div(numerator, scale, divisor, &size)) [[unlikely]] return false;
  if (whole > 0xFFFFFFFFu || size > 0xFFFFFFFFu) [[unlikely]] return false;
  out->feedback_amount = uint32_t(whole);
  out->nfrac = uint32_t(nfrac);
  out->ds_frac_amount = uint32_t(frac_amount);
  out->ds_frac_size = uint32_t(size);
  return true;
}

const AmdDisplayVideoRate* amd_display_video_rate(uint32_t pixel_khz) {
  for (uint32_t i = 0; i < kAmdDisplayVideoRateCount; ++i) {   // (index: the table is an extern array of known count)
    const AmdDisplayVideoRate& row = kAmdDisplayVideoRates[i];
    if (pixel_khz >= row.min_khz && pixel_khz <= row.max_khz) return &row;
  }
  return nullptr;
}

AmdDtbclkRate amd_display_dtbclk_rate(const AmdDtbclkDtoRequest& r) {
  if (r.odm_segments == 4) return {r.pixel_khz / 4, 2};
  if (r.odm_segments == 2 || r.encoding == AmdPixelEncoding::YCbCr420 || r.dsc_native_422) return {r.pixel_khz / 2, 4};
  return {r.pixel_khz, 8};
}

// ---- registers

AmdDisplayPixelClock::DtbclkRule AmdDisplayPixelClock::dtbclk_rule() const {
  switch (version_) {
    case V::Dcn31: case V::Dcn315: case V::Dcn316: return DtbclkRule::Dcn31;
    case V::Dcn314: case V::Dcn32: case V::Dcn321: case V::Dcn35: case V::Dcn351: case V::Dcn36: return DtbclkRule::Dcn314;
    default: return DtbclkRule::None;
  }
}

bool AmdDisplayPixelClock::video_rates_apply() const {
  const AmdDcnGroup g = amd_dcn_group(version_);
  return g == AmdDcnGroup::Dcn30 || g == AmdDcnGroup::Dcn31 || g == AmdDcnGroup::Dcn32 || g == AmdDcnGroup::Dcn35;
}

bool AmdDisplayPixelClock::dcn401_dto() const {
  const AmdDcnGroup g = amd_dcn_group(version_);
  return g == AmdDcnGroup::Dcn401 || g == AmdDcnGroup::Dcn42 || g == AmdDcnGroup::Dcn60;
}

AmdDisplayStatus AmdDisplayPixelClock::write_phase_modulo(uint32_t otg, uint32_t phase, uint32_t modulo) {
  if (!registers_.has(R::DpDtoPhase, otg) || !registers_.has(R::DpDtoModulo, otg)) [[unlikely]] return S::MissingRegister;
  if (!registers_.write(R::DpDtoPhase, otg, phase) || !registers_.write(R::DpDtoModulo, otg, modulo)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPixelClock::program_dp_dto(uint32_t otg, uint32_t pixel_clock_100hz, uint32_t dprefclk_khz) {
  if (dce_before_112(version_) || dcn401_dto()) [[unlikely]] return S::NotSupported;   // DCPLL on DCE <= 11.0; the integer DTO on 4.0.1+
  const bool dce = !amd_display_is_dcn(version_);
  const R control = dce ? R::CrtcPixelRateCntl : R::OtgPixelRateCntl;
  if (!registers_.has(control, otg)) [[unlikely]] return S::MissingRegister;
  uint64_t phase = uint64_t(pixel_clock_100hz) * 100;
  uint64_t modulo = uint64_t(dprefclk_khz) * 1000;
  if (video_rates_apply()) {
    if (const AmdDisplayVideoRate* row = amd_display_video_rate(pixel_clock_100hz / 10)) {
      phase = uint64_t(row->target_khz) * row->mult;
      modulo = uint64_t(dprefclk_khz) * row->div;
    }
  }
  if (phase == 0 || modulo > 0xFFFFFFFFu || phase > modulo) [[unlikely]] return S::BadArgument;
  const S status = write_phase_modulo(otg, uint32_t(phase), uint32_t(modulo));
  if (status != S::Ok) [[unlikely]] return status;
  if (dce) return amd_update_field(registers_, Fd::CrtcPixelRateCntl_DpDto0Enable, otg, 1);
  if (registers_.has_field(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel))
    return amd_update(registers_, R::OtgPixelRateCntl, otg, {{Fd::OtgPixelRateCntl_DpDto0Enable, 1}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1}});
  return amd_update_field(registers_, Fd::OtgPixelRateCntl_DpDto0Enable, otg, 1);
}

AmdDisplayStatus AmdDisplayPixelClock::disable_dp_dto(uint32_t otg) {
  if (dce_before_112(version_)) [[unlikely]] return S::NotSupported;
  if (!amd_display_is_dcn(version_)) return amd_update_field(registers_, Fd::CrtcPixelRateCntl_DpDto0Enable, otg, 0);
  return amd_update_field(registers_, Fd::OtgPixelRateCntl_DpDto0Enable, otg, 0);
}

AmdDisplayStatus AmdDisplayPixelClock::reset_dp_dto_modulo(uint32_t otg, uint32_t dprefclk_khz) {
  if (amd_dcn_group(version_) != AmdDcnGroup::Dcn2) [[unlikely]] return S::NotSupported;
  const uint64_t modulo = uint64_t(dprefclk_khz) * 1000;
  if (modulo == 0 || modulo > 0xFFFFFFFFu) [[unlikely]] return S::BadArgument;
  return registers_.write(R::DpDtoModulo, otg, uint32_t(modulo)) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayPixelClock::enable_dtbclk_dto(uint32_t otg, const AmdDtbclkDtoRequest& request) {
  const DtbclkRule rule = dtbclk_rule();
  if (rule == DtbclkRule::None) [[unlikely]] return S::NotSupported;
  if (request.pixel_khz == 0 || request.dtbclk_khz == 0 || (request.odm_segments != 1 && request.odm_segments != 2 && request.odm_segments != 4))
    [[unlikely]]
    return S::BadArgument;
  const uint64_t modulo = uint64_t(request.dtbclk_khz) * 1000;
  uint64_t phase = 0;
  uint32_t div = 0;
  if (rule == DtbclkRule::Dcn31) {
    const AmdDtbclkRate rate = amd_display_dtbclk_rate(request);
    phase = uint64_t(rate.rate_khz) * 1000;
    div = rate.div;
  } else {
    phase = uint64_t(request.pixel_khz / 4) * 1000;
  }
  if (modulo > 0xFFFFFFFFu || phase == 0 || phase > modulo) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::OtgPixelRateCntl, otg) || !registers_.has(R::DtbclkDtoModulo, otg) || !registers_.has(R::DtbclkDtoPhase, otg)) [[unlikely]]
    return S::MissingRegister;
  S status = S::Ok;
  if (rule == DtbclkRule::Dcn31) {
    if ((status = amd_update_field(registers_, Fd::OtgPixelRateCntl_DtbclkDto0Div, otg, div)) != S::Ok) [[unlikely]] return status;
  } else if (amd_dcn_group(version_) == AmdDcnGroup::Dcn35) {
    if ((status = set_dtbclk_p(otg, true, 0)) != S::Ok) [[unlikely]] return status;   // DTBCLK_P<n> on DTBCLK0
  }
  if (!registers_.write(R::DtbclkDtoModulo, otg, uint32_t(modulo)) || !registers_.write(R::DtbclkDtoPhase, otg, uint32_t(phase))) [[unlikely]]
    return S::MissingRegister;
  if ((status = amd_update_field(registers_, Fd::OtgPixelRateCntl_DtbclkDto0Enable, otg, 1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_poll(registers_, Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus, otg, 1, time_, 100, 1)) != S::Ok) [[unlikely]] return status;
  if (rule == DtbclkRule::Dcn31) return amd_update_field(registers_, Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, otg, 1);
  if ((status = set_pixel_rate_divider(otg, 1, 1)) != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, otg, 2);
}

AmdDisplayStatus AmdDisplayPixelClock::disable_dtbclk_dto(uint32_t otg, const AmdDtbclkDtoRequest& request) {
  const DtbclkRule rule = dtbclk_rule();
  if (rule == DtbclkRule::None) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::OtgPixelRateCntl, otg) || !registers_.has(R::DtbclkDtoModulo, otg) || !registers_.has(R::DtbclkDtoPhase, otg)) [[unlikely]]
    return S::MissingRegister;
  S status = S::Ok;
  if (rule == DtbclkRule::Dcn31) {
    status = amd_update(registers_, R::OtgPixelRateCntl, otg,
                        {{Fd::OtgPixelRateCntl_DtbclkDto0Enable, 0}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0},
                         {Fd::OtgPixelRateCntl_DtbclkDto0Div, amd_display_dtbclk_rate(request).div}});
  } else {
    // DCN 3.1.4: back to the DP DTO always; DCN 3.2/3.5/3.6: the reference clock for HDMI, the DP DTO otherwise.
    const uint32_t source = version_ == V::Dcn314 ? 1 : request.hdmi ? 0 : 1;
    status = amd_update(registers_, R::OtgPixelRateCntl, otg, {{Fd::OtgPixelRateCntl_DtbclkDto0Enable, 0}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, source}});
  }
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.write(R::DtbclkDtoModulo, otg, 0) || !registers_.write(R::DtbclkDtoPhase, otg, 0)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPixelClock::program_dcn401_dto(uint32_t otg, AmdDisplayClockSignal signal, uint32_t pixel_clock_100hz, uint32_t reference_khz) {
  if (!dcn401_dto()) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::OtgPixelRateCntl, otg)) [[unlikely]] return S::MissingRegister;
  if (amd_signal_is_tmds(signal))
    return amd_update(registers_, R::OtgPixelRateCntl, otg, {{Fd::OtgPixelRateCntl_DpDto0Enable, 0}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0}});
  if (otg >= 4) [[unlikely]] return S::BadArgument;   // DTBCLK_P0..3 and DPDTO0..3_INT only
  const uint64_t pixel_hz = uint64_t(pixel_clock_100hz) * 100, reference_hz = uint64_t(reference_khz) * 1000;
  if (pixel_hz == 0 || reference_hz == 0 || reference_hz > 0xFFFFFFFFu) [[unlikely]] return S::BadArgument;
  const uint64_t integer = pixel_hz / reference_hz, phase = pixel_hz - integer * reference_hz;
  if (!amd_fits(registers_, kDpdtoInt[otg], uint32_t(integer < 0xFFFFFFFFu ? integer : 0xFFFFFFFFu))) [[unlikely]] return S::BadArgument;
  // Gating of DTBCLK_P<n> and the SYMCLK32 SE/LE clocks of this pipe kept off.
  S status = amd_update_field(registers_, kDtbclkPGate[otg], 0, 1);
  if (status != S::Ok) [[unlikely]] return status;
  const AmdFieldValue gates[] = {{kSymclk32SeGate[otg], 1}, {kSymclk32RootSeGate[otg], 1}, {kSymclk32LeGate[otg], 1}, {kSymclk32RootLeGate[otg], 1}};
  if ((status = amd_update(registers_, R::DccgGateDisableCntl3, 0, gates)) != S::Ok) [[unlikely]] return status;
  if ((status = set_dtbclk_p(otg, true, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = write_phase_modulo(otg, uint32_t(phase), uint32_t(reference_hz))) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, kDpdtoInt[otg], 0, uint32_t(integer))) != S::Ok) [[unlikely]] return status;
  return amd_update(registers_, R::OtgPixelRateCntl, otg, {{Fd::OtgPixelRateCntl_DpDto0Enable, 1}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1}});
}

bool amd_display_dce_up_to_110(AmdDisplayVersion version) {
  using V = AmdDisplayVersion;
  switch (version) {
    case V::Dce60: case V::Dce61: case V::Dce64: case V::Dce80: case V::Dce81: case V::Dce83: case V::Dce100: case V::Dce110:
      return true;
    default:
      return false;
  }
}

AmdDisplayStatus AmdDisplayPixelClock::select_source(uint32_t otg, AmdDisplayClockSignal signal, uint32_t pixel_clock_100hz, uint32_t bpc,
                                                     AmdPixelEncoding encoding, uint32_t dprefclk_khz, const AmdDtbclkDtoRequest& dtbclk,
                                                     AmdPixelClockPlan* plan) {
  uint32_t depth = 0;
  if (pixel_clock_100hz == 0 || !deep_color_code(bpc, &depth)) [[unlikely]] return S::BadArgument;
  *plan = AmdPixelClockPlan{};
  const bool tmds = amd_signal_is_tmds(signal);
  const AmdDcnGroup group = amd_dcn_group(version_);
  // DCE 6 to DCN 2.x: the VBIOS programs the PLL or the DP DTO; TMDS asks for the deep-colour adjusted clock (12.7 step 1).
  if (group == AmdDcnGroup::None || group == AmdDcnGroup::Dcn1 || group == AmdDcnGroup::Dcn2) {
    if (signal == Sig::DisplayPort128b132b || signal == Sig::HdmiFrl) [[unlikely]] return S::NotSupported;
    plan->vbios_pixel_clock = true;
    const bool dp = signal == Sig::DisplayPort || signal == Sig::Edp;
    plan->spread_spectrum_off_first = !dp && amd_display_dce_up_to_110(version_);
    if (tmds) return amd_display_pll_requested_clock(signal, pixel_clock_100hz, bpc, encoding, 0, &plan->vbios_clock_100hz) ? S::Ok : S::BadArgument;
    plan->vbios_clock_100hz = pixel_clock_100hz;
    return S::Ok;
  }
  if (dcn401_dto()) {
    if (tmds) {
      plan->vbios_pixel_clock = true;
      plan->vbios_clock_100hz = pixel_clock_100hz;
    }
    const uint32_t reference = signal == Sig::DisplayPort || signal == Sig::Edp ? dprefclk_khz : dtbclk.dtbclk_khz;
    return program_dcn401_dto(otg, signal, pixel_clock_100hz, reference);
  }
  if (group == AmdDcnGroup::Dcn30) {
    if (signal == Sig::DisplayPort128b132b) [[unlikely]] return S::NotSupported;   // 128b/132b from DCN 3.1
    if (tmds) {
      // VBIOS SetPixelClock with the target adjusted for deep colour (x 5/4, 6/4, 2).
      plan->vbios_pixel_clock = true;
      return amd_display_pll_requested_clock(signal, pixel_clock_100hz, bpc, encoding, 0, &plan->vbios_clock_100hz) ? S::Ok : S::BadArgument;
    }
    return program_dp_dto(otg, pixel_clock_100hz, dprefclk_khz);   // DP, eDP and FRL: the DP DTO
  }
  // DCN 3.1 to 3.6.
  const uint32_t dtbclk_source = dtbclk_rule() == DtbclkRule::Dcn31 ? 1 : 2;
  switch (signal) {
    case Sig::DisplayPort:
    case Sig::Edp:
      return program_dp_dto(otg, pixel_clock_100hz, dprefclk_khz);
    case Sig::DisplayPort128b132b: {
      S status = program_dp_dto(otg, pixel_clock_100hz, dprefclk_khz);
      if (status != S::Ok) [[unlikely]] return status;
      if ((status = amd_update_field(registers_, Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, otg, dtbclk_source)) != S::Ok) [[unlikely]] return status;
      return enable_dtbclk_dto(otg, dtbclk);
    }
    case Sig::HdmiFrl:
      return amd_update(registers_, R::OtgPixelRateCntl, otg,
                        {{Fd::OtgPixelRateCntl_DpDto0Enable, 0}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, dtbclk_source}});
    case Sig::HdmiTmds:
    case Sig::Dvi:
      plan->vbios_pixel_clock = true;
      plan->vbios_clock_100hz = pixel_clock_100hz;   // the colour depth goes to SetPixelClock separately on DCN 3.1+
      return amd_update(registers_, R::OtgPixelRateCntl, otg, {{Fd::OtgPixelRateCntl_DpDto0Enable, 0}, {Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0}});
  }
  return S::BadArgument;
}

AmdDisplayStatus AmdDisplayPixelClock::set_pixel_rate_divider(uint32_t otg, uint32_t k1, uint32_t k2) {
  if (otg >= 4 || (k1 != 1 && k1 != 2) || (k2 != 1 && k2 != 2 && k2 != 4)) [[unlikely]] return S::BadArgument;
  if (!registers_.has_field(kDivk1[otg]) || !registers_.has_field(kDivk2[otg])) [[unlikely]] return S::NotSupported;
  // K1: 0 = /1, 1 = /2; K2: 0 = /1, 1 = /2, 3 = /4.
  const uint32_t code1 = k1 - 1, code2 = k2 == 4 ? 3 : k2 - 1;
  const AmdFieldValue fields[] = {{kDivk1[otg], code1}, {kDivk2[otg], code2}};
  return amd_update(registers_, R::OtgPixelRateDiv, 0, fields);
}

AmdDisplayStatus AmdDisplayPixelClock::set_tmds_pixel_rate_divider(uint32_t otg, uint32_t divider) {
  if (version_ != V::Dcn60) [[unlikely]] return S::NotSupported;
  if (otg >= 4 || (divider != 2 && divider != 4)) [[unlikely]] return S::BadArgument;
  uint32_t current = 0;
  if (!registers_.read_field(kTmdsDiv[otg], 0, &current)) [[unlikely]] return S::MissingRegister;
  const uint32_t wanted = divider == 4 ? 1 : 0;
  if (current == wanted) return S::Ok;
  return amd_update_field(registers_, kTmdsDiv[otg], 0, wanted);
}

AmdDisplayStatus AmdDisplayPixelClock::set_deep_color_resync(uint32_t pll, uint32_t bpc, bool yuv420) {
  uint32_t code = 0;
  if (!deep_color_code(bpc, &code)) [[unlikely]] return S::BadArgument;
  if (!amd_display_is_dcn(version_)) {
    if (yuv420) [[unlikely]] return S::NotSupported;   // 4:2:0 double rate is a PHYPLL (DCN) field
    return amd_update_field(registers_, Fd::PixclkResyncCntl_DccgDeepColorCntl0, pll, code);
  }
  if (pll >= 7) [[unlikely]] return S::BadArgument;
  const PhyPllFields& f = kPhyPll[pll];
  if (registers_.has_field(f.double_rate)) {
    const AmdFieldValue fields[] = {{f.deep_color, code}, {f.double_rate, yuv420 ? 1u : 0u}};
    return amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(f.deep_color)], 0, fields);
  }
  if (yuv420) [[unlikely]] return S::MissingRegister;
  return amd_update_field(registers_, f.deep_color, 0, code);
}

AmdDisplayStatus AmdDisplayPixelClock::set_clock_gating(bool allow) {
  if (!registers_.has(R::DccgGateDisableCntl)) [[unlikely]] return S::MissingRegister;
  const uint32_t value = allow ? 0 : 0xFFFFFFFFu;
  static constexpr R kGates[] = {R::DccgGateDisableCntl, R::DccgGateDisableCntl2, R::DccgGateDisableCntl3, R::DccgGateDisableCntl4,
                                 R::DccgGateDisableCntl5, R::DccgGateDisableCntl6};
  for (const R reg : kGates) {
    if (!registers_.has(reg)) continue;   // CNTL3..6 exist on later versions only
    if (!registers_.write(reg, 0, value)) [[unlikely]] return S::MissingRegister;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPixelClock::set_memory_power_requests(bool disable) {
  return amd_update_field(registers_, Fd::DcMemGlobalPwrReqCntl_DcMemGlobalPwrReqDis, 0, disable ? 1 : 0);
}

AmdDisplayStatus AmdDisplayPixelClock::set_phy_symclk(uint32_t phy, bool enable, uint32_t source) {
  if (phy >= 5) [[unlikely]] return S::BadArgument;
  const PhySymclkFields& f = kPhySymclk[phy];
  const bool forced = registers_.has_field(f.force_en);
  const Fd en = forced ? f.force_en : f.en, src = forced ? f.force_src : f.src;
  if (!registers_.has_field(en) || !registers_.has_field(src)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, src, source)) [[unlikely]] return S::BadArgument;
  const AmdFieldValue fields[] = {{src, source}, {en, enable ? 1u : 0u}};
  return amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(en)], 0, fields);
}

AmdDisplayStatus AmdDisplayPixelClock::set_symclk32_se(uint32_t encoder, bool enable, uint32_t source) {
  if (encoder >= 4) [[unlikely]] return S::BadArgument;
  if (!registers_.has_field(kSymclk32SeEn[encoder])) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, kSymclk32SeSrc[encoder], source)) [[unlikely]] return S::BadArgument;
  const AmdFieldValue fields[] = {{kSymclk32SeSrc[encoder], source}, {kSymclk32SeEn[encoder], enable ? 1u : 0u}};
  return amd_update(registers_, R::Symclk32SeCntl, 0, fields);
}

AmdDisplayStatus AmdDisplayPixelClock::set_symclk32_le(uint32_t encoder, bool enable, uint32_t source) {
  if (encoder >= 4) [[unlikely]] return S::BadArgument;
  if (!registers_.has_field(kSymclk32LeEn[encoder])) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, kSymclk32LeSrc[encoder], source)) [[unlikely]] return S::BadArgument;
  const AmdFieldValue fields[] = {{kSymclk32LeSrc[encoder], source}, {kSymclk32LeEn[encoder], enable ? 1u : 0u}};
  return amd_update(registers_, R::Symclk32LeCntl, 0, fields);
}

AmdDisplayStatus AmdDisplayPixelClock::set_dpstreamclk(uint32_t pipe, bool enable, uint32_t source) {
  if (pipe >= 4) [[unlikely]] return S::BadArgument;
  if (registers_.has_field(kDpstreamPipeEn[pipe])) {   // DCN 3.1.2: an enable bit per pipe, no source
    if (source != 0) [[unlikely]] return S::BadArgument;
    return amd_update_field(registers_, kDpstreamPipeEn[pipe], 0, enable ? 1 : 0);
  }
  if (!registers_.has_field(kDpstreamEn[pipe])) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, kDpstreamSrc[pipe], source)) [[unlikely]] return S::BadArgument;
  const AmdFieldValue fields[] = {{kDpstreamSrc[pipe], source}, {kDpstreamEn[pipe], enable ? 1u : 0u}};
  return amd_update(registers_, R::DpstreamclkCntl, 0, fields);
}

AmdDisplayStatus AmdDisplayPixelClock::set_hdmistreamclk(bool enable, uint32_t source) {
  if (source > 1) [[unlikely]] return S::BadArgument;   // 0 refclk, 1 DTBCLK
  if (!registers_.has_field(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel)) [[unlikely]] return S::MissingRegister;
  S status = amd_update_field(registers_, Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel, 0, source);
  if (status == S::Ok && registers_.has_field(Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis))
    status = amd_update_field(registers_, Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis, 0, 1);
  if (status == S::Ok && registers_.has_field(Fd::HdmistreamclkCntl_Hdmistreamclk0En))
    status = amd_update_field(registers_, Fd::HdmistreamclkCntl_Hdmistreamclk0En, 0, enable ? 1 : 0);
  return status;
}

AmdDisplayStatus AmdDisplayPixelClock::set_hdmicharclk(uint32_t instance, bool enable, uint32_t source) {
  if (!registers_.has(R::HdmicharclkClockCntl, instance)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::HdmicharclkClockCntl_HdmicharclkNSrcSel, source)) [[unlikely]] return S::BadArgument;
  return amd_update(registers_, R::HdmicharclkClockCntl, instance,
                    {{Fd::HdmicharclkClockCntl_HdmicharclkNSrcSel, source}, {Fd::HdmicharclkClockCntl_HdmicharclkNEn, enable ? 1u : 0u}});
}

AmdDisplayStatus AmdDisplayPixelClock::set_dtbclk_p(uint32_t otg, bool enable, uint32_t source) {
  if (otg >= 4) [[unlikely]] return S::BadArgument;
  if (!registers_.has_field(kDtbclkPEn[otg])) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, kDtbclkPSrc[otg], source)) [[unlikely]] return S::BadArgument;
  const AmdFieldValue fields[] = {{kDtbclkPSrc[otg], enable ? source : 0u}, {kDtbclkPEn[otg], enable ? 1u : 0u}};
  return amd_update(registers_, R::DtbclkPCntl, 0, fields);
}

AmdDisplayStatus AmdDisplayPixelClock::init_symclk32() {
  if (!registers_.has(R::Symclk32SeCntl)) [[unlikely]] return S::NotSupported;
  for (uint32_t se = 0; se < 4; ++se) {   // (index: the field tables are per encoder)
    if (!registers_.has_field(kSymclk32SeEn[se])) continue;
    const S status = set_symclk32_se(se, false, 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

}  // namespace hardware::amd_display
