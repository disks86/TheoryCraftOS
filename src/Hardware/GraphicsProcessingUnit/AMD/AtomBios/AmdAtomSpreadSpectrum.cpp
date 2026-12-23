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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

using namespace legacy;   // the atombios.h constants

namespace {

namespace e1 = legacy::ATOM_ASIC_SS_ASSIGNMENT;
namespace e2 = legacy::ATOM_ASIC_SS_ASSIGNMENT_V2;
namespace e3 = legacy::ATOM_ASIC_SS_ASSIGNMENT_V3;
namespace pe = legacy::ATOM_SPREAD_SPECTRUM_ASSIGNMENT;
// The three entry layouts are the same bytes; only the rate's unit differs (15.3).
static_assert(e1::kSize == 12 && e2::kSize == 12 && e3::kSize == 12);
static_assert(e1::ulTargetClockRange.offset == e3::ulTargetClockRange.offset && e1::usSpreadRateInKhz.offset == e2::usSpreadRateIn10Hz.offset &&
              e1::ucClockIndication.offset == e3::ucClockIndication.offset && e1::ucSpreadSpectrumMode.offset == e3::ucSpreadSpectrumMode.offset &&
              e1::usSpreadSpectrumPercentage.offset == e3::usSpreadSpectrumPercentage.offset);
static_assert(pe::kSize == 8);
constexpr uint32_t kHeaderBytes = 4;
constexpr uint8_t kSsModeDivBy1000 = 0x10;
static_assert(kSsModeDivBy1000 == SS_MODE_V3_PERCENTAGE_DIV_BY_1000_MASK);
static_assert(ATOM_BIOS_INFO_ENGINE_CLOCK_SS_SUPPORT == 0x10 && ATOM_BIOS_INFO_MEMORY_CLOCK_SS_SUPPORT == 0x8);
static_assert(static_cast<uint8_t>(AtomSsClock::Tmds) == ASIC_INTERNAL_SS_ON_TMDS && static_cast<uint8_t>(AtomSsClock::Lvds) == ASIC_INTERNAL_SS_ON_LVDS &&
              static_cast<uint8_t>(AtomSsClock::Hdmi) == ASIC_INTERNAL_SS_ON_HDMI && static_cast<uint8_t>(AtomSsClock::Gpupll) == ASIC_INTERNAL_GPUPLL_SS);

AtomError open_table(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

uint32_t entry_count(const AtomTable& table, uint32_t entry_bytes) {
  return table.size > kHeaderBytes ? (table.size - kHeaderBytes) / entry_bytes : 0;
}

}  // namespace

AtomError find_internal_ss(const AmdAtomImage& image, AtomSsClock id, uint32_t clock_10khz, uint32_t firmware_capability, bool* found,
                           AtomSpreadSpectrum* ss) {
  *found = false;
  *ss = AtomSpreadSpectrum();
  // Engine and memory spread spectrum only with the capability bit (15.3).
  if (id == AtomSsClock::Engine && (firmware_capability & ATOM_BIOS_INFO_ENGINE_CLOCK_SS_SUPPORT) == 0) return AtomError::None;
  if (id == AtomSsClock::Memory && (firmware_capability & ATOM_BIOS_INFO_MEMORY_CLOCK_SS_SUPPORT) == 0) return AtomError::None;
  AtomTable table;
  if (const AtomError e = open_table(image, data::kASIC_InternalSS_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev < 1 || table.frev > 3) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader t(image, table);
  const uint32_t count = entry_count(table, e1::kSize);
  const bool engine_or_memory = id == AtomSsClock::Engine || id == AtomSsClock::Memory;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader entry = t.at(kHeaderBytes + i * e1::kSize);
    uint8_t clock_id = 0, mode = 0;
    uint32_t target = 0;
    uint16_t percentage = 0, rate = 0;
    if (!entry.u8(e1::ucClockIndication, &clock_id) || !entry.u32(e1::ulTargetClockRange, &target) || !entry.u8(e1::ucSpreadSpectrumMode, &mode) ||
        !entry.u16(e1::usSpreadSpectrumPercentage, &percentage) || !entry.u16(e1::usSpreadRateInKhz, &rate)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (clock_id != static_cast<uint8_t>(id) || clock_10khz > target) continue;
    AtomSpreadSpectrum s;
    s.id = clock_id;
    s.target_clock = target;
    s.type = mode;
    s.percentage = percentage;
    s.rate = rate;
    if (table.frev == 1) {
      s.rate_in_khz = true;
    } else {
      // 10 Hz units; the engine and memory entries are divided by 100 (frev 2 only when crev 2), which makes them kHz.
      const bool divide = engine_or_memory && (table.frev == 3 || table.crev == 2);
      s.rate = divide ? s.rate / 100 : s.rate;
      s.rate_in_khz = divide;
      if (table.frev == 3 && (mode & kSsModeDivBy1000) != 0) s.percentage_divider = 1000;
    }
    *ss = s;
    *found = true;
    return AtomError::None;
  }
  return AtomError::None;
}

AtomError apply_integrated_ss_override(const AmdAtomImage& image, AtomSpreadSpectrum* ss) {
  AtomField percentage{}, rate{};
  namespace v6 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V6;
  namespace v17 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_7;
  namespace v18 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_8;
  namespace v19 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_9;
  // The four revisions keep the spread-spectrum overrides at the same offsets.
  static_assert(v6::usDVISSPercentage.offset == v17::usDVISSPercentage.offset && v17::usDVISSPercentage.offset == v18::usDVISSPercentage.offset &&
                v18::usDVISSPercentage.offset == v19::usDVISSPercentage.offset);
  static_assert(v6::usLvdsSSpreadRateIn10Hz.offset == v19::usLvdsSSpreadRateIn10Hz.offset &&
                v6::usHDMISSpreadRateIn10Hz.offset == v19::usHDMISSpreadRateIn10Hz.offset);
  switch (ss->id) {
    case ASIC_INTERNAL_SS_ON_TMDS: percentage = v6::usDVISSPercentage; rate = v6::usDVISSpreadRateIn10Hz; break;
    case ASIC_INTERNAL_SS_ON_HDMI: percentage = v6::usHDMISSPercentage; rate = v6::usHDMISSpreadRateIn10Hz; break;
    case ASIC_INTERNAL_SS_ON_LVDS: percentage = v6::usLvdsSSPercentage; rate = v6::usLvdsSSpreadRateIn10Hz; break;
    default: return AtomError::None;
  }
  AtomTable table;
  if (const AtomError e = open_table(image, data::kIntegratedSystemInfo, &table); e != AtomError::None) {
    return e == AtomError::TableMissing ? AtomError::None : e;   // no table: nothing to override
  }
  if (table.frev != 1 || table.crev < 6 || table.crev > 9) return AtomError::None;
  const AtomTableReader t(image, table);
  uint16_t p = 0, r = 0;
  if (!t.u16(percentage, &p) || !t.u16(rate, &r)) [[unlikely]] return AtomError::TableMalformed;
  if (p != 0) ss->percentage = p;
  if (r != 0) {
    ss->rate = r;
    ss->rate_in_khz = false;
  }
  return AtomError::None;
}

AtomError find_ppll_ss(const AmdAtomImage& image, uint8_t ss_id, bool* found, AtomSpreadSpectrum* ss) {
  *found = false;
  *ss = AtomSpreadSpectrum();
  AtomTable table;
  if (const AtomError e = open_table(image, data::kPPLL_SS_Info, &table); e != AtomError::None) [[unlikely]] return e;
  const AtomTableReader t(image, table);
  const uint32_t count = entry_count(table, pe::kSize);
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader entry = t.at(kHeaderBytes + i * pe::kSize);
    AtomSpreadSpectrum s;
    uint16_t percentage = 0;
    if (!entry.u8(pe::ucSS_Id, &s.id) || !entry.u16(pe::usSpreadSpectrumPercentage, &percentage) || !entry.u8(pe::ucSpreadSpectrumType, &s.type) ||
        !entry.u8(pe::ucSS_Step, &s.step) || !entry.u8(pe::ucSS_Delay, &s.delay) || !entry.u8(pe::ucRecommendedRef_Div, &s.recommended_ref_div) ||
        !entry.u8(pe::ucSS_Range, &s.range)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (s.id != ss_id) continue;
    s.percentage = percentage;
    *ss = s;
    *found = true;
    return AtomError::None;
  }
  return AtomError::None;
}

AtomError find_ppll_ss_for_dp(const AmdAtomImage& image, bool link_2_70_gbps, bool* found, AtomSpreadSpectrum* ss) {
  if (!link_2_70_gbps) {
    const AtomError e = find_ppll_ss(image, ATOM_DP_SS_ID2, found, ss);
    if (e != AtomError::None || *found) return e;
  }
  return find_ppll_ss(image, ATOM_DP_SS_ID1, found, ss);
}

AtomSsAction ss_action(AtomSsGeneration generation, bool enable, const AtomSpreadSpectrum& ss, bool pll_shared) {
  if (!enable && pll_shared) return AtomSsAction::Nothing;   // another enabled CRTC uses this PLL: leave its spread on
  const bool usable = ss.percentage != 0 && !ss.external();
  switch (generation) {
    case AtomSsGeneration::PreAvivo:
      return enable && usable ? AtomSsAction::CallTable : AtomSsAction::Nothing;
    case AtomSsGeneration::Avivo:
      return enable && usable ? AtomSsAction::CallTable : AtomSsAction::ClearAvivoRegister;
    case AtomSsGeneration::Dce3:
    case AtomSsGeneration::Dce4:
    case AtomSsGeneration::Dce5:
      return !enable || usable ? AtomSsAction::CallTable : AtomSsAction::Nothing;
  }
  return AtomSsAction::Nothing;
}

AtomError ss_amount(const AtomSpreadSpectrum& ss, const AtomSsPll& pll, AtomSsAmount* out) {
  *out = AtomSsAmount();
  const uint64_t ref_clock_div = pll.reference_clock / 100;
  if (ref_clock_div == 0 || ss.percentage_divider == 0) [[unlikely]] return AtomError::BadArgument;
  const uint64_t amount = ((uint64_t{pll.fb_div} * 10 + pll.frac_fb_div) * ss.percentage) / (100ull * ss.percentage_divider);
  const uint64_t k = ss.centre_spread() ? 4 : 2;
  const uint64_t step = (k * amount * pll.ref_div * (uint64_t{ss.rate} * 2048)) / (125ull * 25 * ref_clock_div);
  if (amount > 0xFFFFFFFFull || step > 0xFFFF) [[unlikely]] return AtomError::BadArgument;
  out->amount = static_cast<uint32_t>(amount);
  out->amount_field = static_cast<uint16_t>(((amount / 10) & ATOM_PPLL_SS_AMOUNT_V2_FBDIV_MASK) |
                                            (((amount - amount / 10) << ATOM_PPLL_SS_AMOUNT_V2_NFRAC_SHIFT) & ATOM_PPLL_SS_AMOUNT_V2_NFRAC_MASK));
  out->step = static_cast<uint16_t>(step);
  return AtomError::None;
}

AtomError build_ss_parameters(AtomSsGeneration generation, bool enable, const AtomSpreadSpectrum& ss, const AtomSsPll& pll, uint32_t ps[2]) {
  ps[0] = ps[1] = 0;
  AtomParams<8> p;
  const uint8_t enable_byte = enable ? 1 : 0;
  switch (generation) {
    case AtomSsGeneration::PreAvivo: {
      namespace s = legacy::ENABLE_LVDS_SS_PARAMETERS;
      p.set(s::usSpreadSpectrumPercentage, ss.percentage);
      p.set(s::ucSpreadSpectrumType, ss.type);
      p.set(s::ucSpreadSpectrumStepSize_Delay, ((ss.step & 3u) << 2) | ((ss.delay & 7u) << 4));
      p.set(s::ucEnable, enable_byte);
      break;
    }
    case AtomSsGeneration::Avivo: {
      namespace s = legacy::ENABLE_LVDS_SS_PARAMETERS_V2;
      p.set(s::usSpreadSpectrumPercentage, ss.percentage);
      p.set(s::ucSpreadSpectrumType, ss.type);
      p.set(s::ucSpreadSpectrumStep, ss.step);
      p.set(s::ucEnable, enable_byte);
      p.set(s::ucSpreadSpectrumDelay, ss.delay);
      p.set(s::ucSpreadSpectrumRange, ss.range);
      break;
    }
    case AtomSsGeneration::Dce3: {
      namespace s = legacy::ENABLE_SPREAD_SPECTRUM_ON_PPLL;
      if (pll.pll > 1) [[unlikely]] return AtomError::BadArgument;   // P1PLL or P2PLL
      p.set(s::usSpreadSpectrumPercentage, ss.percentage);
      p.set(s::ucSpreadSpectrumType, ss.type);
      p.set(s::ucSpreadSpectrumStep, ss.step);
      p.set(s::ucEnable, enable_byte);
      p.set(s::ucSpreadSpectrumDelay, ss.delay);
      p.set(s::ucSpreadSpectrumRange, ss.range);
      p.set(s::ucPpll, pll.pll);
      break;
    }
    case AtomSsGeneration::Dce4:
    case AtomSsGeneration::Dce5: {
      // PLL select of the type byte: P1PLL 0x0, P2PLL 0x4, DCPLL (V3: also P0PLL) 0x8.
      constexpr uint8_t kSelect[3] = {ATOM_PPLL_SS_TYPE_V2_P1PLL, ATOM_PPLL_SS_TYPE_V2_P2PLL, ATOM_PPLL_SS_TYPE_V2_DCPLL};
      static_assert(ATOM_PPLL_SS_TYPE_V2_DCPLL == ATOM_PPLL_SS_TYPE_V3_DCPLL && ATOM_PPLL_SS_TYPE_V3_P0PLL == ATOM_PPLL_SS_TYPE_V3_DCPLL &&
                    ATOM_PPLL_SS_TYPE_V2_P2PLL == ATOM_PPLL_SS_TYPE_V3_P2PLL);
      if (pll.pll > 2) [[unlikely]] return AtomError::BadArgument;
      AtomSsAmount amount;
      if (enable) {
        if (const AtomError e = ss_amount(ss, pll, &amount); e != AtomError::None) [[unlikely]] return e;
      }
      const uint8_t type = static_cast<uint8_t>((ss.type & AtomSpreadSpectrum::kCentreSpread) | kSelect[pll.pll]);
      if (generation == AtomSsGeneration::Dce4) {
        namespace s = legacy::ENABLE_SPREAD_SPECTRUM_ON_PPLL_V2;
        p.set(s::usSpreadSpectrumPercentage, ss.percentage);
        p.set(s::ucSpreadSpectrumType, type);
        p.set(s::ucEnable, enable_byte);
        p.set(s::usSpreadSpectrumAmount, amount.amount_field);
        p.set(s::usSpreadSpectrumStep, amount.step);
      } else {
        namespace s = legacy::ENABLE_SPREAD_SPECTRUM_ON_PPLL_V3;
        p.set(s::ucSpreadSpectrumType, type);   // usSpreadSpectrumAmountFrac stays 0: the document gives it no value
        p.set(s::ucEnable, enable_byte);
        p.set(s::usSpreadSpectrumAmount, amount.amount_field);
        p.set(s::usSpreadSpectrumStep, amount.step);
      }
      break;
    }
  }
  if (!p.ok()) [[unlikely]] return AtomError::BadArgument;
  ps[0] = p.word(0);
  ps[1] = p.word(1);
  return AtomError::None;
}

AtomError program_ss(AmdAtomInterpreter& interpreter, IAmdAtomHost& host, AtomSsGeneration generation, bool enable, const AtomSpreadSpectrum& ss,
                     const AtomSsPll& pll, bool pll_shared, AtomSsAction* action, AtomRun* run) {
  const AtomSsAction what = ss_action(generation, enable, ss, pll_shared);
  if (action) *action = what;
  if (what == AtomSsAction::Nothing) return AtomError::None;
  if (what == AtomSsAction::ClearAvivoRegister) {
    if (pll.pll > 1) [[unlikely]] return AtomError::BadArgument;
    const uint32_t index = (pll.pll == 0 ? kAvivoP1PllIntSsCntl : kAvivoP2PllIntSsCntl) >> 2;
    const uint32_t value = host.read_register(index);
    host.write_register(index, value & ~1u);
    return AtomError::None;
  }
  // The parameters take two dwords; the PS handed to the table is larger and zeroed, since the _PS_ALLOCATION adds a reserved area the
  // table may use as scratch (8.7).
  uint32_t ps[8] = {};
  if (const AtomError e = build_ss_parameters(generation, enable, ss, pll, ps); e != AtomError::None) [[unlikely]] return e;
  const AtomRun result = interpreter.execute(command::kEnableSpreadSpectrumOnPPLL, ArrayView<uint32_t>(ps, 8));
  if (run) *run = result;
  return result.error;
}

}  // namespace hardware::amd_atom
