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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCdclk.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

using P = Platform;

constexpr bool skylake_class(P p) { return p == P::Skylake || p == P::KabyLake || p == P::CoffeeLake || p == P::CometLake; }
constexpr bool broxton_class(P p) { return p == P::Broxton || p == P::GeminiLake; }
constexpr uint32_t pulses(uint16_t waveform) { return waveform ? uint32_t(__builtin_popcount(waveform)) : 16u; }
template <class T>
constexpr T max_of(T a, T b) { return a > b ? a : b; }

// 12.8.4 operating points. (CD clock kHz, PLL ratio, squash waveform.)
constexpr CdclkPoint kBroxton[] = {{144000, 60, 0}, {288000, 60, 0}, {384000, 60, 0}, {576000, 60, 0}, {624000, 65, 0}};
constexpr CdclkPoint kGeminiLake[] = {{79200, 33, 0}, {158400, 33, 0}, {316800, 33, 0}};
constexpr CdclkPoint kIcl19[] = {{172800, 18, 0}, {192000, 20, 0}, {307200, 32, 0}, {326400, 68, 0}, {556800, 58, 0}, {652800, 68, 0}};
constexpr CdclkPoint kIcl24[] = {{180000, 15, 0}, {192000, 16, 0}, {312000, 26, 0}, {324000, 54, 0}, {552000, 46, 0}, {648000, 54, 0}};
constexpr CdclkPoint kIcl38[] = {{172800, 9, 0}, {192000, 10, 0}, {307200, 16, 0}, {326400, 34, 0}, {556800, 29, 0}, {652800, 34, 0}};
constexpr CdclkPoint kRkl19[] = {{172800, 36, 0}, {192000, 40, 0}, {307200, 64, 0}, {326400, 136, 0}, {556800, 116, 0}, {652800, 136, 0}};
constexpr CdclkPoint kRkl24[] = {{180000, 30, 0}, {192000, 32, 0}, {312000, 52, 0}, {324000, 108, 0}, {552000, 92, 0}, {648000, 108, 0}};
constexpr CdclkPoint kRkl38[] = {{172800, 18, 0}, {192000, 20, 0}, {307200, 32, 0}, {326400, 68, 0}, {556800, 58, 0}, {652800, 68, 0}};
// ADL-P A step (Wa_22011320316). With a 24 MHz reference the 648000 point is listed under 24400 kHz in the reference table and never
// matches, so 552000 is the highest point used (as the document says).
constexpr CdclkPoint kAdlpA19[] = {{307200, 32, 0}, {556800, 58, 0}, {652800, 68, 0}};
constexpr CdclkPoint kAdlpA24[] = {{312000, 26, 0}, {552000, 46, 0}};
constexpr CdclkPoint kAdlpA38[] = {{307200, 16, 0}, {556800, 29, 0}, {652800, 34, 0}};
constexpr CdclkPoint kAdlp19[] = {{172800, 27, 0}, {192000, 20, 0}, {307200, 32, 0}, {556800, 58, 0}, {652800, 68, 0}};
constexpr CdclkPoint kAdlp24[] = {{176000, 22, 0}, {192000, 16, 0}, {312000, 26, 0}, {552000, 46, 0}, {648000, 54, 0}};
constexpr CdclkPoint kAdlp38[] = {{179200, 14, 0}, {192000, 10, 0}, {307200, 16, 0}, {556800, 29, 0}, {652800, 34, 0}};
constexpr CdclkPoint kRplu19[] = {{172800, 27, 0}, {192000, 20, 0}, {307200, 32, 0}, {480000, 50, 0}, {556800, 58, 0}, {652800, 68, 0}};
constexpr CdclkPoint kRplu24[] = {{176000, 22, 0}, {192000, 16, 0}, {312000, 26, 0}, {480000, 40, 0}, {552000, 46, 0}, {648000, 54, 0}};
constexpr CdclkPoint kRplu38[] = {{179200, 14, 0}, {192000, 10, 0}, {307200, 16, 0}, {480000, 25, 0}, {556800, 29, 0}, {652800, 34, 0}};
constexpr CdclkPoint kDg2[] = {{163200, 34, 0x8888}, {204000, 34, 0x9248}, {244800, 34, 0xA4A4}, {285600, 34, 0xA54A}, {326400, 34, 0xAAAA},
                               {367200, 34, 0xAD5A}, {408000, 34, 0xB6B6}, {448800, 34, 0xDBB6}, {489600, 34, 0xEEEE}, {530400, 34, 0xF7DE},
                               {571200, 34, 0xFEFE}, {612000, 34, 0xFFFE}, {652800, 34, 0xFFFF}};
constexpr CdclkPoint kMtl[] = {{172800, 16, 0xAD5A}, {192000, 16, 0xB6B6}, {307200, 16, 0}, {480000, 25, 0}, {556800, 29, 0}, {652800, 34, 0}};
constexpr CdclkPoint kBmg[] = {{652800, 34, 0xFFFF}};
constexpr CdclkPoint kLnl[] = {{153600, 16, 0xAAAA}, {172800, 16, 0xAD5A}, {192000, 16, 0xB6B6}, {211200, 16, 0xDBB6}, {230400, 16, 0xEEEE},
                               {249600, 16, 0xF7DE}, {268800, 16, 0xFEFE}, {288000, 16, 0xFFFE}, {307200, 16, 0xFFFF}, {330000, 25, 0xDBB6},
                               {360000, 25, 0xEEEE}, {390000, 25, 0xF7DE}, {420000, 25, 0xFEFE}, {450000, 25, 0xFFFE}, {480000, 25, 0xFFFF},
                               {487200, 29, 0xFEFE}, {522000, 29, 0xFFFE}, {556800, 29, 0xFFFF}, {571200, 34, 0xFEFE}, {612000, 34, 0xFFFE},
                               {652800, 34, 0xFFFF}};

// Version 30: the nine ratio-16 points of Lunar Lake, then ratios 17-36 unsquashed (ratio x 19200). Version 35: eleven ratio-21 points,
// then ratios 22-41.
template <uint32_t N>
struct Table {
  CdclkPoint points[N];
};
constexpr Table<29> make_xe3() {
  Table<29> t{};
  for (uint32_t i = 0; i < 9; ++i) t.points[i] = kLnl[i];
  for (uint32_t r = 17; r <= 36; ++r) t.points[9 + r - 17] = CdclkPoint{r * 19200u, uint8_t(r), 0xFFFF};
  return t;
}
constexpr Table<31> make_xe3p() {
  constexpr uint16_t wave[11] = {0xA4A4, 0xAA54, 0xAAAA, 0xAD5A, 0xB6B6, 0xDBB6, 0xEEEE, 0xF7DE, 0xFEFE, 0xFFFE, 0xFFFF};
  Table<31> t{};
  for (uint32_t i = 0; i < 11; ++i) t.points[i] = CdclkPoint{151200u + 25200u * i, 21, wave[i]};
  for (uint32_t r = 22; r <= 41; ++r) t.points[11 + r - 22] = CdclkPoint{r * 19200u, uint8_t(r), 0xFFFF};
  return t;
}
constexpr Table<29> kXe3 = make_xe3();
constexpr Table<31> kXe3p = make_xe3p();
static_assert(kXe3.points[28].cdclk_khz == 691200 && kXe3p.points[30].cdclk_khz == 787200 && kXe3p.points[10].cdclk_khz == 403200);

template <uint32_t N>
constexpr ArrayView<const CdclkPoint> view(const CdclkPoint (&a)[N]) { return ArrayView<const CdclkPoint>(a); }
ArrayView<const CdclkPoint> by_ref(uint32_t ref, ArrayView<const CdclkPoint> r19, ArrayView<const CdclkPoint> r24, ArrayView<const CdclkPoint> r38) {
  return ref == 19200 ? r19 : ref == 24000 ? r24 : ref == 38400 ? r38 : ArrayView<const CdclkPoint>();
}

// Skylake class: CDCLK_CTL [27:26] 0..3 for VCO 8100 and 8640 MHz.
constexpr uint32_t kSkl8100[4] = {450000, 540000, 337500, 675000};
constexpr uint32_t kSkl8640[4] = {432000, 540000, 308571, 617143};
constexpr uint32_t kSklBypass = 24000;
constexpr uint32_t kDpll0LinkRateShift = 1, kDpll0LinkRateMask = 7u << 1;

bool in_table(const DisplayInfo& info, const CdclkConfig& c) {
  if (skylake_class(info.platform)) {
    for (uint32_t s = 0; s < 4; ++s) {
      if (cdclk_skl_frequency(c.vco_khz, s) == c.cdclk_khz) return true;
    }
    return false;
  }
  for (const CdclkPoint& p : cdclk_points(info, c.ref_khz)) {
    if (p.cdclk_khz == c.cdclk_khz && uint32_t(p.ratio) * c.ref_khz == c.vco_khz && pulses(p.waveform) == pulses(c.waveform)) return true;
  }
  return false;
}

}  // namespace

const char* cdclk_status_name(CdclkStatus status) {
  switch (status) {
    case CdclkStatus::Ok: return "ok";
    case CdclkStatus::NotInTable: return "CD clock configuration not in the platform's table";
    case CdclkStatus::PllTimeout: return "CD clock PLL did not lock or unlock";
    case CdclkStatus::PcodeFailed: return "pcode refused the CD clock change";
    case CdclkStatus::PmDemand: return "PM demand failed";
    case CdclkStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

uint32_t cdclk_reference_khz(const DisplayInfo& info) {
  if (broxton_class(info.platform)) return 19200;
  if (skylake_class(info.platform)) return 24000;
  if (info.platform == P::Dg2 || info.version >= 14) return 38400;
  return info.reference_khz;
}

ArrayView<const CdclkPoint> cdclk_points(const DisplayInfo& info, uint32_t ref) {
  switch (info.platform) {
    case P::Broxton: return view(kBroxton);
    case P::GeminiLake: return view(kGeminiLake);
    case P::RocketLake: return by_ref(ref, view(kRkl19), view(kRkl24), view(kRkl38));
    case P::AlderLakeP:
      if (info.subplatform == Subplatform::RaptorLakeU) return by_ref(ref, view(kRplu19), view(kRplu24), view(kRplu38));
      if (info.stepping.letter == 'A') return by_ref(ref, view(kAdlpA19), view(kAdlpA24), view(kAdlpA38));
      return by_ref(ref, view(kAdlp19), view(kAdlp24), view(kAdlp38));
    case P::Dg2: return ref == 38400 ? view(kDg2) : ArrayView<const CdclkPoint>();
    case P::MeteorLake: return ref == 38400 ? view(kMtl) : ArrayView<const CdclkPoint>();
    case P::Battlemage: return ref == 38400 ? view(kBmg) : ArrayView<const CdclkPoint>();
    case P::LunarLake: return ref == 38400 ? view(kLnl) : ArrayView<const CdclkPoint>();
    case P::PantherLake: return ref == 38400 ? view(kXe3.points) : ArrayView<const CdclkPoint>();
    case P::NovaLake: return ref == 38400 ? view(kXe3p.points) : ArrayView<const CdclkPoint>();
    case P::IceLake:
    case P::JasperLake:
    case P::ElkhartLake:
    case P::TigerLake:
    case P::Dg1:
    case P::AlderLakeS: return by_ref(ref, view(kIcl19), view(kIcl24), view(kIcl38));
    default: return ArrayView<const CdclkPoint>();
  }
}

uint32_t cdclk_skl_frequency(uint32_t vco, uint32_t select) {
  if (select > 3) return 0;
  return vco == 8100000 ? kSkl8100[select] : vco == 8640000 ? kSkl8640[select] : 0u;
}

uint32_t cdclk_max_khz(const DisplayInfo& info, uint32_t ref, uint32_t vco) {
  if (skylake_class(info.platform)) {
    constexpr uint32_t kSelectOfLimit[4] = {3, 1, 0, 2};   // fuse code 0: 675 class, 1: 540, 2: 450, 3: 337.5
    return cdclk_skl_frequency(vco, kSelectOfLimit[info.cdclk_limit_code & 3u]);
  }
  if (info.platform == P::Broxton) return 624000;
  if (info.platform == P::GeminiLake) return 316800;
  if (info.version >= 35) return 787200;
  if (info.version >= 30) return info.release == 2 ? 480000 : 691200;   // 30.02 (Wildcat Lake): 480000
  if (info.platform == P::JasperLake || info.platform == P::ElkhartLake) return ref == 24000 ? 552000 : 556800;
  return ref == 24000 ? 648000 : 652800;
}

uint8_t cdclk_voltage_level(const DisplayInfo& info, uint32_t cdclk) {
  auto level = [cdclk](const uint32_t (&limits)[4], uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
      if (limits[i] >= cdclk) return uint8_t(i);
    }
    return uint8_t(count);
  };
  if (skylake_class(info.platform)) return level({337500, 450000, 540000, 0}, 3);
  if (broxton_class(info.platform)) return uint8_t((cdclk + 24999u) / 25000u);
  if (info.version >= 30) return 0;
  if (info.platform == P::IceLake) return level({312000, 556800, 652800, 0}, 3);
  if (info.platform == P::JasperLake || info.platform == P::ElkhartLake) return level({180000, 312000, 326400, 652800}, 4);
  if (info.subplatform == Subplatform::RaptorLakeU || info.version >= 14) return level({312000, 480000, 556800, 652800}, 4);
  return level({312000, 326400, 556800, 652800}, 4);
}

uint32_t cdclk_divider(uint32_t vco, uint32_t cdclk, uint16_t waveform) {
  if (cdclk == 0) return 0;
  const uint64_t num = uint64_t(vco) * pulses(waveform);
  const uint64_t den = uint64_t(cdclk) * 16u;
  constexpr uint32_t kDividers[4] = {2, 3, 4, 8};
  for (uint32_t d : kDividers) {
    if (den * d == num) return d;
  }
  return 0;
}

uint32_t cdclk_pipe_minimum(const DisplayInfo& info, const CdclkPipeLoad& load) {
  if (load.pixel_rate_khz == 0) return 0;
  const uint32_t ppc = info.version >= 10 ? 2u : 1u;
  uint64_t minimum = (uint64_t(load.pixel_rate_khz) + ppc - 1u) / ppc;
  uint64_t data_rate = 0;
  for (const CdclkPlaneLoad& plane : load.planes) {
    if (plane.cursor) continue;
    data_rate += uint64_t(load.pixel_rate_khz) * plane.bytes_per_pixel;
    const uint64_t h = plane.h_scale_16 < (1u << 16) ? (1u << 16) : plane.h_scale_16;
    const uint64_t v = plane.v_scale_16 < (1u << 16) ? (1u << 16) : plane.v_scale_16;
    const uint64_t frac = h & 0xFFFFu;
    const uint64_t h_prime = (h & ~uint64_t(0xFFFF)) + (ppc * frac < 0x10000u ? ppc * frac : 0x10000u);
    const uint64_t scale = max_of(h_prime, (h * v) >> 16);
    uint64_t rate = (uint64_t(load.pixel_rate_khz) * scale + 0xFFFFu) >> 16;
    const bool wide = plane.bytes_per_pixel == 8;
    if (info.version < 10) rate = wide ? (rate * 9u + 7u) / 8u : rate;
    else if (info.version == 10) rate = ((wide ? (rate * 10u + 7u) / 8u : rate) + 1u) / 2u;
    else rate = (rate + 1u) / 2u;
    minimum = max_of(minimum, rate);
  }
  if (info.version >= 12) minimum = max_of(minimum, (data_rate * 10u + 511u) / 512u);
  minimum = max_of<uint64_t>(minimum, load.other_min_khz);
  if (load.audio) {
    minimum = max_of<uint64_t>(minimum, 2u * 96000u);
    if (load.dp_hbr2_4_lanes) {
      if (info.platform == P::GeminiLake) minimum = max_of<uint64_t>(minimum, 316800);         // WA #1145
      else if (info.version == 9) minimum = max_of<uint64_t>(minimum, 432000);                 // WA #1144
    }
  }
  return minimum > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(minimum);
}

bool cdclk_choose(const DisplayInfo& info, uint32_t ref, uint32_t min_khz, uint32_t active_pipes, uint32_t vco, CdclkConfig* out) {
  if (info.platform == P::GeminiLake && active_pipes > 1) min_khz = max_of(min_khz, 2u * 96000u);
  const uint32_t limit = cdclk_max_khz(info, ref, vco);
  CdclkConfig c;
  c.ref_khz = ref;
  if (skylake_class(info.platform)) {
    uint32_t best = 0;
    for (uint32_t s = 0; s < 4; ++s) {
      const uint32_t f = cdclk_skl_frequency(vco, s);
      if (f >= min_khz && f <= limit && (best == 0 || f < best)) best = f;
    }
    if (best == 0) [[unlikely]] return false;
    c.cdclk_khz = best;
    c.vco_khz = vco;
  } else {
    bool found = false;
    for (const CdclkPoint& p : cdclk_points(info, ref)) {
      if (p.cdclk_khz < min_khz || p.cdclk_khz > limit) continue;
      c.cdclk_khz = p.cdclk_khz;
      c.vco_khz = p.ratio * ref;
      c.waveform = p.waveform;
      found = true;
      break;
    }
    if (!found) [[unlikely]] return false;
  }
  c.voltage = cdclk_voltage_level(info, c.cdclk_khz);
  *out = c;
  return true;
}

CdclkConfig cdclk_lowest(const DisplayInfo& info, uint32_t ref, uint32_t vco) {
  CdclkConfig c;
  if (!cdclk_choose(info, ref, 0, 0, vco, &c)) c = cdclk_bypass(info, ref);
  return c;
}

CdclkConfig cdclk_bypass(const DisplayInfo& info, uint32_t ref) {
  CdclkConfig c;
  c.ref_khz = ref;
  c.cdclk_khz = skylake_class(info.platform) ? kSklBypass : ref;
  c.voltage = cdclk_voltage_level(info, c.cdclk_khz);
  return c;
}

bool cdclk_has_crawl(const DisplayInfo& info) { return info.platform == P::AlderLakeP || info.version >= 14; }
bool cdclk_has_squash(const DisplayInfo& info) { return info.platform == P::Dg2 || info.version >= 14; }

bool cdclk_change_without_modeset(const DisplayInfo& info, const CdclkConfig& a, const CdclkConfig& b) {
  if (a.ref_khz != b.ref_khz || a.vco_khz == 0 || b.vco_khz == 0) return false;
  const bool squash = cdclk_has_squash(info), crawl = cdclk_has_crawl(info);
  if (squash && a.vco_khz == b.vco_khz) return true;                       // squash only
  if (crawl && a.vco_khz != b.vco_khz && (squash || a.waveform == b.waveform)) return true;   // crawl, or crawl + squash
  // A divider-only change synchronised to the active pipe: a CD2X pipe select and no squasher.
  const bool pipe_select = !skylake_class(info.platform) && info.version < 30;
  return pipe_select && !squash && a.vco_khz == b.vco_khz;
}

IntelDisplaySklCdclk::IntelDisplaySklCdclk(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info,
                                           IntelDisplaySklPcode& pcode, IntelDisplaySklDbuf* dbuf, ICdclkHooks& hooks)
    : r_(registers), time_(time), info_(info), pcode_(pcode), dbuf_(dbuf), hooks_(hooks) {
  current_ = cdclk_bypass(info_, cdclk_reference_khz(info_));
}

CdclkStatus IntelDisplaySklCdclk::read_out(CdclkConfig* out) {
  const uint32_t ref = cdclk_reference_khz(info_);
  CdclkConfig c = cdclk_bypass(info_, ref);
  const uint32_t ctl = r_.read32(reg::kCdclkCtl);
  if (ctl == 0xFFFFFFFFu) [[unlikely]] return CdclkStatus::DeviceNotAnswering;
  if (skylake_class(info_.platform)) {
    const uint32_t lcpll = r_.read32(reg::kLcpll1Ctl), dpll = r_.read32(reg::kDpllCtrl1);
    const bool locked = (lcpll & reg::kLcpllPllEnable.mask()) && (lcpll & reg::kLcpllPllLock.mask());
    const bool ours = (dpll & reg::DpllCtrl1Override(0)) && !(dpll & reg::DpllCtrl1HdmiMode(0));
    const uint32_t rate = (dpll & kDpll0LinkRateMask) >> kDpll0LinkRateShift;
    if (locked && ours) c.vco_khz = rate == reg::kDpllCtrl1LinkRate810 ? 8100000u : rate == reg::kDpllCtrl1LinkRate1080 ? 8640000u : 0u;
    if (c.vco_khz) c.cdclk_khz = cdclk_skl_frequency(c.vco_khz, reg::kCdclkFreqSelMask.take(ctl));
  } else {
    const uint32_t enable = r_.read32(reg::kBxtDePllEnable);
    if ((enable & reg::kBxtDePllLock.mask()) && (enable & reg::kBxtDePllPllEnable.mask())) {
      const uint32_t ratio = broxton_class(info_.platform) ? reg::kBxtDePllRatioMask.take(r_.read32(reg::kBxtDePllCtl))
                                                           : reg::kBxtDePllRatioMask.take(enable);
      c.vco_khz = ratio * ref;
      if (cdclk_has_squash(info_)) {
        const uint32_t squash = r_.read32(reg::kCdclkSquashCtl);
        c.waveform = (squash & reg::kCdclkSquashEnable.mask()) ? uint16_t(reg::kCdclkSquashWaveformMask.take(squash)) : 0;
      }
      constexpr uint32_t kDividers[4] = {2, 3, 4, 8};
      const uint32_t divider = info_.version >= 30 ? 2u : kDividers[reg::kBxtCdclkCd2xDivSelMask.take(ctl)];
      c.cdclk_khz = uint32_t(uint64_t(c.vco_khz) * pulses(c.waveform) / (16u * divider));
    }
  }
  c.voltage = cdclk_voltage_level(info_, c.cdclk_khz);
  *out = c;
  return CdclkStatus::Ok;
}

uint32_t IntelDisplaySklCdclk::expected_ctl(const CdclkConfig& c, uint8_t pipe) const {
  uint32_t value = 0;
  if (info_.version < 30) {
    constexpr uint32_t kField[9] = {0, 0, 0, 1, 2, 0, 0, 0, 3};
    const uint32_t divider = c.vco_khz ? cdclk_divider(c.vco_khz, c.cdclk_khz, c.waveform) : 2u;
    value |= reg::kBxtCdclkCd2xDivSelMask.place(divider <= 8 ? kField[divider] : 0u);
    if (broxton_class(info_.platform)) value |= pipe < 4 ? reg::BxtCdclkCd2xPipe(pipe) : reg::kBxtCdclkCd2xPipeNone;
    else value |= pipe < 4 ? reg::kIclCdclkCd2xPipeMask.place(uint32_t(pipe) * 2u) : reg::kIclCdclkCd2xPipeNone;
  }
  if (broxton_class(info_.platform) && c.cdclk_khz >= 500000) value |= reg::kBxtCdclkSsaPrechargeEnable.mask();
  if (info_.version >= 20) {
    const bool wa = (info_.version == 30 || info_.version == 35) && info_.release == 0 && c.vco_khz == 0;   // Wa_13012396614
    value |= wa ? reg::kMdclkSourceSelCd2xclk : reg::kMdclkSourceSelCdclkPll;
  } else {
    value |= reg::kCdclkFreqDecimalMask.place(cdclk_decimal(c.cdclk_khz));
  }
  return value;
}

CdclkStatus IntelDisplaySklCdclk::program_skl(const CdclkConfig& c) {
  const CdclkConfig& cur = current_;
  uint32_t select = 2;   // the bypass uses the 337.5/308.57 code
  for (uint32_t s = 0; s < 4; ++s) {
    if (c.vco_khz && cdclk_skl_frequency(c.vco_khz, s) == c.cdclk_khz) select = s;
  }
  const uint32_t freq = reg::kCdclkFreqSelMask.place(select) | reg::kCdclkFreqDecimalMask.place(cdclk_decimal(c.cdclk_khz));
  const uint32_t freq_mask = reg::kCdclkFreqSelMask.mask() | reg::kCdclkFreqDecimalMask.mask();
  const uint32_t override_bit = reg::kCdclkDivmuxCdOverride.mask();
  if (cur.vco_khz != 0 && cur.vco_khz != c.vco_khz) {
    r_.clear_bits32(reg::kLcpll1Ctl, reg::kLcpllPllEnable.mask());
    if (!r_.poll32(reg::kLcpll1Ctl, reg::kLcpllPllLock.mask(), 0, time_, kPllTimeoutUs, 10)) [[unlikely]] return CdclkStatus::PllTimeout;
  }
  uint32_t ctl = r_.read32(reg::kCdclkCtl);
  if (ctl == 0xFFFFFFFFu) [[unlikely]] return CdclkStatus::DeviceNotAnswering;
  if (cur.vco_khz != c.vco_khz) {
    ctl = (ctl & ~freq_mask) | freq;
    r_.write32(reg::kCdclkCtl, ctl);
  }
  ctl |= override_bit;   // Wa #1183
  r_.write32(reg::kCdclkCtl, ctl);
  (void)r_.read32(reg::kCdclkCtl);
  if (cur.vco_khz != c.vco_khz && c.vco_khz) {
    const uint32_t rate = c.vco_khz == 8640000 ? reg::kDpllCtrl1LinkRate1080 : reg::kDpllCtrl1LinkRate810;
    r_.update32(reg::kDpllCtrl1, reg::DpllCtrl1HdmiMode(0) | reg::DpllCtrl1Ssc(0) | kDpll0LinkRateMask | reg::DpllCtrl1Override(0),
                reg::DpllCtrl1Override(0) | (rate << kDpll0LinkRateShift));
    (void)r_.read32(reg::kDpllCtrl1);
    r_.set_bits32(reg::kLcpll1Ctl, reg::kLcpllPllEnable.mask());
    if (!r_.poll32(reg::kLcpll1Ctl, reg::kLcpllPllLock.mask(), reg::kLcpllPllLock.mask(), time_, kDpll0LockUs, 10)) [[unlikely]] {
      return CdclkStatus::PllTimeout;
    }
  }
  ctl &= ~freq_mask;
  r_.write32(reg::kCdclkCtl, ctl);
  ctl |= freq;
  r_.write32(reg::kCdclkCtl, ctl);
  ctl &= ~override_bit;
  r_.write32(reg::kCdclkCtl, ctl);
  (void)r_.read32(reg::kCdclkCtl);
  return CdclkStatus::Ok;
}

CdclkStatus IntelDisplaySklCdclk::program_bxt_step(const CdclkConfig& c, uint8_t pipe) {
  const CdclkConfig& cur = current_;
  const uint32_t ratio = c.ref_khz ? c.vco_khz / c.ref_khz : 0u;
  const uint32_t enable = reg::kBxtDePllPllEnable.mask(), lock = reg::kBxtDePllLock.mask();
  if (cdclk_has_crawl(info_) && cur.vco_khz && c.vco_khz && cur.vco_khz != c.vco_khz) {
    r_.write32(reg::kBxtDePllEnable, ratio | enable);
    r_.write32(reg::kBxtDePllEnable, ratio | enable | reg::kBxtDePllFreqReq.mask());
    const uint32_t both = lock | reg::kBxtDePllFreqReqAck.mask();
    if (!r_.poll32(reg::kBxtDePllEnable, both, both, time_, kPllTimeoutUs, 10)) [[unlikely]] return CdclkStatus::PllTimeout;
    r_.write32(reg::kBxtDePllEnable, ratio | enable);
  } else if (info_.version >= 11) {
    const bool squash_first = info_.platform == P::Dg2 || ((info_.version == 14 || info_.version == 20) && info_.release == 0);
    if (squash_first && cur.vco_khz) r_.write32(reg::kCdclkSquashCtl, 0);
    if (cur.vco_khz && cur.vco_khz != c.vco_khz) {
      if ((info_.version == 30 || info_.version == 35) && info_.release == 0) {   // Wa_13012396614
        r_.update32(reg::kCdclkCtl, reg::kMdclkSourceSelMask.mask(), reg::kMdclkSourceSelCd2xclk);
      }
      r_.clear_bits32(reg::kBxtDePllEnable, enable);
      if (!r_.poll32(reg::kBxtDePllEnable, lock, 0, time_, kPllTimeoutUs, 10)) [[unlikely]] return CdclkStatus::PllTimeout;
    }
    if (c.vco_khz && c.vco_khz != cur.vco_khz) {
      r_.write32(reg::kBxtDePllEnable, ratio);
      r_.write32(reg::kBxtDePllEnable, ratio | enable);
      if (!r_.poll32(reg::kBxtDePllEnable, lock, lock, time_, kPllTimeoutUs, 10)) [[unlikely]] return CdclkStatus::PllTimeout;
    }
  } else {
    if (cur.vco_khz && cur.vco_khz != c.vco_khz) {
      r_.write32(reg::kBxtDePllEnable, 0);
      if (!r_.poll32(reg::kBxtDePllEnable, lock, 0, time_, kPllTimeoutUs, 10)) [[unlikely]] return CdclkStatus::PllTimeout;
    }
    if (c.vco_khz && c.vco_khz != cur.vco_khz) {
      r_.update32(reg::kBxtDePllCtl, reg::kBxtDePllRatioMask.mask(), reg::kBxtDePllRatioMask.place(ratio));
      r_.write32(reg::kBxtDePllEnable, enable);
      if (!r_.poll32(reg::kBxtDePllEnable, lock, lock, time_, kPllTimeoutUs, 10)) [[unlikely]] return CdclkStatus::PllTimeout;
    }
  }
  if (cdclk_has_squash(info_)) {
    r_.write32(reg::kCdclkSquashCtl, c.waveform ? reg::kCdclkSquashEnable.mask() | reg::CdclkSquashWindowSize(15) | c.waveform : 0u);
  }
  const bool has_select = info_.version < 30;
  const uint8_t select = has_select ? pipe : kNoPipe;
  r_.write32(reg::kCdclkCtl, expected_ctl(c, select));
  if (select < 4) hooks_.wait_vblank(select);
  return CdclkStatus::Ok;
}

CdclkStatus IntelDisplaySklCdclk::program(const CdclkConfig& c, uint8_t pipe) {
  CdclkStatus status = CdclkStatus::Ok;
  if (skylake_class(info_.platform)) {
    status = program_skl(c);
  } else {
    const CdclkConfig cur = current_;
    if (cdclk_has_crawl(info_) && cdclk_has_squash(info_) && cur.vco_khz && c.vco_khz && cur.vco_khz != c.vco_khz &&
        pulses(cur.waveform) != pulses(c.waveform)) {
      // Mid point: the CD clock never exceeds the higher of old and new.
      CdclkConfig mid = c;
      if (pulses(c.waveform) > pulses(cur.waveform)) {
        mid.vco_khz = cur.vco_khz;
      } else {
        mid.waveform = cur.waveform;
      }
      mid.cdclk_khz = uint32_t(uint64_t(mid.vco_khz) * pulses(mid.waveform) / 32u);
      status = program_bxt_step(mid, pipe);
      if (status == CdclkStatus::Ok) current_ = mid;
    }
    if (status == CdclkStatus::Ok) status = program_bxt_step(c, pipe);
  }
  if (status == CdclkStatus::Ok) current_ = c;
  return status;
}

CdclkStatus IntelDisplaySklCdclk::notify_before(const CdclkConfig& c, uint8_t active_pipes) {
  if (info_.version >= 14) return CdclkStatus::Ok;
  PcodeStatus status = PcodeStatus::Ok;
  if (broxton_class(info_.platform)) {
    status = pcode_.write(pcode::kDeWriteFreqReq, 0x80000000u, kBxtPcodeTimeoutUs);
  } else if (info_.platform == P::Dg2) {
    const bool cd_changes = c.cdclk_khz != current_.cdclk_khz;
    const uint32_t mhz = (max_of(c.cdclk_khz, current_.cdclk_khz) + 999u) / 1000u;
    const bool pipes_rise = active_pipes > pipes_;
    status = pcode_.request(pcode::kCdclkControl, pcode::display_to_pcode(mhz, cd_changes, active_pipes, pipes_rise, 3),
                            pcode::kCdclkReadyForChange, pcode::kCdclkReadyForChange, kPcodeReadyMs);
  } else {
    status = pcode_.request(pcode::kCdclkControl, pcode::kCdclkPrepareForChange, pcode::kCdclkReadyForChange, pcode::kCdclkReadyForChange,
                            kPcodeReadyMs);
  }
  return status == PcodeStatus::Ok ? CdclkStatus::Ok : status == PcodeStatus::DeviceNotAnswering ? CdclkStatus::DeviceNotAnswering
                                                                                                    : CdclkStatus::PcodeFailed;
}

CdclkStatus IntelDisplaySklCdclk::notify_after(const CdclkConfig& c, const CdclkConfig& old, uint8_t active_pipes) {
  if (info_.version >= 14) return CdclkStatus::Ok;
  PcodeStatus status = PcodeStatus::Ok;
  if (broxton_class(info_.platform)) {
    status = pcode_.write(pcode::kDeWriteFreqReq, c.voltage, kBxtPcodeTimeoutUs);
  } else if (info_.platform == P::Dg2) {
    status = pcode_.request(pcode::kCdclkControl,
                            pcode::display_to_pcode((c.cdclk_khz + 999u) / 1000u, c.cdclk_khz != old.cdclk_khz, active_pipes, active_pipes < pipes_, c.voltage),
                            pcode::kCdclkReadyForChange, pcode::kCdclkReadyForChange, kPcodeReadyMs);
  } else {
    status = pcode_.write(pcode::kCdclkControl, c.voltage);
  }
  return status == PcodeStatus::Ok ? CdclkStatus::Ok : status == PcodeStatus::DeviceNotAnswering ? CdclkStatus::DeviceNotAnswering
                                                                                                    : CdclkStatus::PcodeFailed;
}

CdclkStatus IntelDisplaySklCdclk::set(const CdclkConfig& config, uint8_t sync_pipe, uint8_t active_pipes, bool joined) {
  const bool bypass = config.vco_khz == 0;
  if (!bypass && !in_table(info_, config)) [[unlikely]] return CdclkStatus::NotInTable;
  if (config == current_ && active_pipes == pipes_) return CdclkStatus::Ok;
  const CdclkConfig old = current_;
  CdclkStatus status = notify_before(config, active_pipes);
  if (status != CdclkStatus::Ok) [[unlikely]] return status;
  if (info_.version >= 13) r_.clear_bits32(reg::kAudTsCdclkM, reg::kAudTsCdclkMEn.mask());
  const uint32_t mdclk = config.vco_khz ? config.vco_khz : 2u * config.cdclk_khz;
  if (info_.version >= 20 && dbuf_ && config.cdclk_khz < old.cdclk_khz) (void)dbuf_->program_mdclk_ratio(mdclk, config.cdclk_khz, joined);
  // The CD2X pipe select only applies to a divider-only change (same PLL, no squasher): anything else is done with "none".
  const uint8_t pipe = (old.vco_khz == config.vco_khz && old.ref_khz == config.ref_khz && !cdclk_has_squash(info_)) ? sync_pipe : kNoPipe;
  status = program(config, pipe);
  if (status != CdclkStatus::Ok) [[unlikely]] return status;
  if (info_.version >= 20 && dbuf_ && config.cdclk_khz > old.cdclk_khz) (void)dbuf_->program_mdclk_ratio(mdclk, config.cdclk_khz, joined);
  if (info_.version >= 13) {
    r_.write32(reg::kAudTsCdclkN, uint32_t(uint64_t(config.cdclk_khz) * 60u / 24000u));
    r_.write32(reg::kAudTsCdclkM, 60u | reg::kAudTsCdclkMEn.mask());
  }
  status = notify_after(config, old, active_pipes);
  pipes_ = active_pipes;
  return status;
}

CdclkStatus IntelDisplaySklCdclk::init(bool* kept) {
  if (kept) *kept = false;
  CdclkConfig hw;
  CdclkStatus status = read_out(&hw);
  if (status != CdclkStatus::Ok) [[unlikely]] return status;
  current_ = hw;
  const bool valid = hw.vco_khz != 0 && in_table(info_, hw);
  if (valid) {
    const uint32_t ctl = r_.read32(reg::kCdclkCtl);
    // What the driver would write, ignoring the CD2X pipe select; the decimal (below version 20) is the one field corrected in place.
    uint32_t want = 0, ignore = 0;
    if (skylake_class(info_.platform)) {
      want = (ctl & reg::kCdclkFreqSelMask.mask()) | reg::kCdclkFreqDecimalMask.place(cdclk_decimal(hw.cdclk_khz));
    } else {
      ignore = broxton_class(info_.platform) ? reg::kBxtCdclkCd2xPipeMask.mask() : info_.version < 30 ? reg::kIclCdclkCd2xPipeMask.mask() : 0u;
      want = expected_ctl(hw, kNoPipe) & ~ignore;
    }
    const uint32_t have = ctl & ~ignore;
    const uint32_t decimal = info_.version < 20 ? reg::kCdclkFreqDecimalMask.mask() : 0u;
    if ((have & ~decimal) == (want & ~decimal)) {
      if (have != want) r_.write32(reg::kCdclkCtl, (ctl & ~decimal) | (want & decimal));
      if (kept) *kept = true;
      return CdclkStatus::Ok;
    }
  }
  return set(cdclk_lowest(info_, cdclk_reference_khz(info_), hw.vco_khz ? hw.vco_khz : 8100000u));
}

CdclkStatus IntelDisplaySklCdclk::uninit() { return set(cdclk_bypass(info_, cdclk_reference_khz(info_))); }

CdclkStatus IntelDisplaySklCdclk::program_rawclk(PchType pch, uint32_t* khz) {
  switch (pch) {
    case PchType::Spt: {
      const uint32_t value = r_.read32(reg::kPchRawclkFreq);
      if (value == 0xFFFFFFFFu) [[unlikely]] return CdclkStatus::DeviceNotAnswering;
      *khz = reg::kRawclkFreqMask.take(value) * 1000u;
      return CdclkStatus::Ok;
    }
    case PchType::Cnp:
    case PchType::Icp:
    case PchType::Mcc:
    case PchType::Tgp:
    case PchType::Adp: {
      const uint32_t strap = r_.read32(reg::kSfuseStrap);
      if (strap == 0xFFFFFFFFu) [[unlikely]] return CdclkStatus::DeviceNotAnswering;
      const bool mhz24 = strap & reg::kSfuseStrapRawFrequency.mask();
      uint32_t value = reg::kCnpRawclkDivMask.place(mhz24 ? 24u : 19u);
      if (!mhz24) {
        value |= reg::kCnpRawclkFracMask.place(4u);                     // round(1000 / 200) - 1
        if (pch_at_least(pch, PchType::Icp)) value |= 1u << 11;         // numerator 1
      }
      r_.write32(reg::kPchRawclkFreq, value);
      *khz = mhz24 ? 24000u : 19200u;
      return CdclkStatus::Ok;
    }
    case PchType::Dg1:
    case PchType::Dg2:
      r_.write32(reg::kPchRawclkFreq, reg::kCnpRawclkDivMask.place(37u) | reg::kCnpRawclkFracMask.place(4u) | (2u << 11));
      *khz = 38400;
      return CdclkStatus::Ok;
    case PchType::Mtl:
    case PchType::Lnl:
      *khz = 38400;
      return CdclkStatus::Ok;
    case PchType::None:
      // Broxton/Gemini Lake have no PCH: their panel power sequencer and PWM run from the 19.2 MHz display reference.
      if (broxton_class(info_.platform)) {
        *khz = 19200;
        return CdclkStatus::Ok;
      }
      if (info_.version >= 14) {
        *khz = 38400;
        return CdclkStatus::Ok;
      }
      return CdclkStatus::NotInTable;
  }
  return CdclkStatus::NotInTable;
}

}  // namespace hardware::intel_display_skl
