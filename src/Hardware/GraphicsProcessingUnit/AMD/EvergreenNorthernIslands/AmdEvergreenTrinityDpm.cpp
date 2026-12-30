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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace tn = reg::tn;
namespace sumo = reg::sumo;
namespace pt = power_tables;
using amd_radeon::IndexSpace;

constexpr uint32_t kMaxClock = 0xFFFFFF;
constexpr uint32_t kMaxVid = 0x7F;
constexpr uint64_t kPollUs = 1;
constexpr uint16_t kClass2Mvc = 0x0004;   // ATOM_PPLIB_CLASSIFICATION2_MVC
// The graphics CG values Trinity shares with Sumo (15.7.3: GIT with GICST 19, GRSD with PHC 64 and the u/p of 1 with prescale 14).
constexpr uint32_t kGicst = 19;
constexpr uint32_t kGrs = 256 * 25 / 100;

uint32_t block(uint32_t base, uint32_t index) { return base + index * tn_dpm::kLevelStride; }

// A PowerTables companion sequence: each entry a read-modify-write (the mask bits take the value's bits); a full mask is a plain
// write (nothing of the old value survives), as AmdEvergreenBtcDpm applies them.
void apply_sequence(driver::IRegisterSpace& mmio, ArrayView<const pt::CgEntry> sequence) {
  for (const pt::CgEntry& e : sequence) {
    if (e.mask == 0xFFFFFFFFu) {
      mmio.write32(e.offset, e.value);
    } else {
      mmio.update32(e.offset, e.mask, e.value & e.mask);
    }
  }
}

bool level_ok(const TnLevel& level) {
  return level.sclk_10khz != 0 && level.sclk_10khz <= kMaxClock && level.vid <= kMaxVid &&
         level.ds_divider <= tn_dpm::kMaxDeepSleepDividerId && level.ss_divider <= tn_dpm::kMaxDeepSleepDividerId &&
         level.display_wm <= 1 && level.vce_wm <= 1;
}

}  // namespace

UAndP calculate_u_and_p(uint32_t i, uint32_t r, uint32_t b) {
  const uint64_t ic = uint64_t{i} * r / 100;
  const uint64_t shifted = b >= 64 ? 0 : ic >> b;
  const uint32_t bits = shifted == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(shifted));
  UAndP out;
  out.u = (bits + 1) / 2;
  const uint64_t p = out.u >= 32 ? 0 : ic >> (2 * out.u);
  out.p = p > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(p);
  return out;
}

uint8_t tn_display_watermark(uint32_t level, uint32_t level_count, uint32_t sclk_10khz) {
  if (level_count <= 1) return 0;
  if (level_count == 2) return level == 0 ? 0 : 1;
  return level == 0 || sclk_10khz < tn_dpm::kDisplayWmSclk ? 0 : 1;
}

uint8_t tn_sleep_divider_id(uint32_t sclk_10khz, uint32_t min_sclk_in_sr_10khz, bool deep_sleep) {
  const uint32_t minimum = min_sclk_in_sr_10khz > tn_dpm::kMinimumEngineClock ? min_sclk_in_sr_10khz : tn_dpm::kMinimumEngineClock;
  if (sclk_10khz < minimum || !deep_sleep) return 0;
  uint8_t id = tn_dpm::kMaxDeepSleepDividerId;
  while (id > 0 && (sclk_10khz >> id) < minimum) --id;
  return id;
}

uint32_t TnNbPstates::register_value() const {
  return tn::kNbPstateConfig_Dpm0pgnbpslo.place(dpm0_pg_lo) | tn::kNbPstateConfig_Dpm0pgnbpshi.place(dpm0_pg_hi) |
         tn::kNbPstateConfig_Dpmxnbpslo.place(dpmx_lo) | tn::kNbPstateConfig_Dpmxnbpshi.place(dpmx_hi);
}

TnNbPstates tn_nb_pstates(bool battery_or_video, bool force_high) {
  TnNbPstates out;
  if (!battery_or_video) return out;
  out.top_level_gnb_slow_off = true;
  if (force_high) {
    out.dpm0_pg_lo = 2, out.dpm0_pg_hi = 1, out.dpmx_lo = 2, out.dpmx_hi = 2;
  } else {
    out.dpm0_pg_lo = 3, out.dpm0_pg_hi = 1, out.dpmx_lo = 3, out.dpmx_hi = 2;
  }
  return out;
}

uint32_t tn_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays, uint32_t window_size) {
  const uint64_t mhz = default_dispclk_10khz / 100;
  const uint32_t window = window_size > 32 ? 32 : window_size;
  // 14213 x mhz^2 fits 64 bits for any 24-bit clock (mhz <= 167772); the display count could take it past, so saturate.
  uint64_t product = 0;
  if (__builtin_mul_overflow(tn_dpm::kDcCacFactor * mhz * mhz, uint64_t{active_displays}, &product)) [[unlikely]] {
    product = ~uint64_t{0};
  }
  const uint64_t value = product >> (32 - window);
  return value > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(value);
}

uint32_t tn_ttt_value(uint32_t htc_celsius, uint32_t hysteresis) {
  const uint32_t high = htc_celsius + tn_dpm::kThermalOffset;
  const uint32_t low = hysteresis > high ? 0 : high - hysteresis;
  return tn::kSmuSclkDpmTtt_Ht.place(high * 8) | tn::kSmuSclkDpmTtt_Lt.place(low * 8);
}

bool tn_sclk_dpm_interval(uint32_t xclk_10khz, uint32_t pm_tp, uint32_t* interval) {
  if (pm_tp == 0) [[unlikely]] return false;
  const UAndP up = calculate_u_and_p(tn_dpm::kIntervalValue, xclk_10khz, tn_dpm::kIntervalPrescale);
  const uint64_t value = (uint64_t{up.p} + pm_tp - 1) / pm_tp;
  if (value > tn::kPmICntl1_SclkDpm.take(~0u)) [[unlikely]] return false;   // would not fit the 8-bit field
  *interval = static_cast<uint32_t>(value);
  return true;
}

bool tn_uvd_dpm_interval(uint32_t interval, uint32_t xclk_10khz, uint32_t pm_tp, uint32_t* value) {
  if (pm_tp == 0) [[unlikely]] return false;
  const UAndP up = calculate_u_and_p(interval, xclk_10khz, tn_dpm::kIntervalPrescale);
  *value = static_cast<uint32_t>((uint64_t{up.p} + pm_tp - 1) / pm_tp);   // p and pm_tp are 32 bits: the quotient fits
  return true;
}

uint32_t tn_did_to_freq(uint32_t dentist_vco_10khz, uint8_t did) {
  uint32_t divider = 0;
  if (did >= 8 && did <= 0x3F) {
    divider = did * 25u;
  } else if (did > 0x3F && did <= 0x5F) {
    divider = (did - 64u) * 50u + 1600u;
  } else if (did > 0x5F && did <= 0x7E) {
    divider = (did - 96u) * 100u + 3200u;
  } else if (did == 0x7F) {
    divider = 128u * 100u;
  } else {
    return 10000;
  }
  return static_cast<uint32_t>((uint64_t{dentist_vco_10khz} * 100 + (divider - 1)) / divider);
}

TnVidMapping tn_vid_mapping(ArrayView<const amd_atom::AtomAvailableSclk> entries) {
  TnVidMapping m;
  for (const amd_atom::AtomAvailableSclk& e : entries) {
    if (e.sclk_10khz == 0 || e.voltage_index >= tn_dpm::kVoltages) continue;
    m.vid_7bit[e.voltage_index] = e.voltage_id;
    m.vid_2bit[e.voltage_index] = static_cast<uint8_t>(e.voltage_index);
  }
  // Compact: an empty slot takes the next filled one; the first slot that stays empty ends the table.
  uint32_t i = 0;
  for (; i < tn_dpm::kVoltages; ++i) {
    if (m.vid_7bit[i] != 0) continue;
    uint32_t j = i + 1;
    while (j < tn_dpm::kVoltages && m.vid_7bit[j] == 0) ++j;
    if (j == tn_dpm::kVoltages) break;
    m.vid_7bit[i] = m.vid_7bit[j];
    m.vid_2bit[i] = m.vid_2bit[j];
    m.vid_7bit[j] = 0;
  }
  m.count = i;
  return m;
}

bool tn_vid_7bit(const TnVidMapping& mapping, uint8_t vid_2bit, uint8_t* vid) {
  if (mapping.count == 0 || mapping.count > tn_dpm::kVoltages) [[unlikely]] return false;
  uint16_t value = mapping.vid_7bit[mapping.count - 1];
  for (uint32_t i = 0; i < mapping.count; ++i) {
    if (mapping.vid_2bit[i] == vid_2bit) {
      value = mapping.vid_7bit[i];
      break;
    }
  }
  if (value > kMaxVid) [[unlikely]] return false;
  *vid = static_cast<uint8_t>(value);
  return true;
}

uint32_t tn_vid_to_mv(uint8_t vid, bool svi2) {
  const uint32_t step = svi2 ? 625 : 1250;
  const uint32_t delta = vid * step + 50;
  return delta > 155000 ? 0 : (155000 - delta) / 100;
}

void tn_uvd_clock_table(const uint8_t vclk_did[tn_dpm::kUvdClockEntries], const uint8_t dclk_did[tn_dpm::kUvdClockEntries],
                        uint32_t dentist_vco_10khz, TnUvdClock out[tn_dpm::kUvdClockEntries]) {
  for (uint32_t i = 0; i < tn_dpm::kUvdClockEntries; ++i) {
    out[i].vclk_did = vclk_did[i];
    out[i].dclk_did = dclk_did[i];
    out[i].vclk_10khz = tn_did_to_freq(dentist_vco_10khz, vclk_did[i]);
    out[i].dclk_10khz = tn_did_to_freq(dentist_vco_10khz, dclk_did[i]);
  }
}

uint32_t TnUvdDividers::register_value() const {
  return uint32_t{vclk_low} | (uint32_t{vclk_high} << 8) | (uint32_t{dclk_low} << 16) | (uint32_t{dclk_high} << 24);
}

TnUvdDividers tn_uvd_dividers(const TnUvdClock table[tn_dpm::kUvdClockEntries], uint32_t vclk_10khz, uint32_t dclk_10khz) {
  uint32_t high = tn_dpm::kUvdClockEntries - 1;
  for (uint32_t i = 0; i < tn_dpm::kUvdClockEntries; ++i) {
    if (table[i].vclk_10khz == vclk_10khz && table[i].dclk_10khz == dclk_10khz) {
      high = i;
      break;
    }
  }
  const uint32_t low = high >= 2 ? 1 : 0;
  TnUvdDividers d;
  d.vclk_low = table[high].vclk_did;
  d.dclk_low = table[high].dclk_did;
  d.vclk_high = table[low].vclk_did;
  d.dclk_high = table[low].dclk_did;
  return d;
}

bool tn_is_uvd_state(uint16_t classification, uint16_t classification2) {
  constexpr uint16_t kUvdClasses = power_state::kClassUvd | power_state::kClassHd2 | power_state::kClassHd | power_state::kClassSd;
  return (classification & kUvdClasses) != 0 || (classification2 & kClass2Mvc) != 0;
}

TnAdjustStatus tn_adjust_state(const TnAdjustInput& in, const TnRequest& request, const TnState* current, const TnLevel& boot,
                               TnState* out) {
  if (request.count == 0 || request.count > tn_dpm::kStateLevels) [[unlikely]] return TnAdjustStatus::BadLevels;
  TnState s;
  s.count = request.count;
  s.vclk_10khz = request.vclk_10khz;
  s.dclk_10khz = request.dclk_10khz;
  s.evclk_10khz = in.vce_active ? in.evclk_10khz : 0;
  s.ecclk_10khz = in.vce_active ? in.ecclk_10khz : 0;
  // Every level as parsed first: the clock, the mapped VID, the parsed sleep dividers.
  for (uint32_t i = 0; i < s.count; ++i) {
    TnLevel& l = s.levels[i];
    l.sclk_10khz = request.levels[i].sclk_10khz;
    if (!tn_vid_7bit(in.vids, request.levels[i].vddc_index, &l.vid)) [[unlikely]] return TnAdjustStatus::BadLevels;
    l.ds_divider = l.ss_divider = in.deep_sleep ? tn_dpm::kParsedSleepDividerId : 0;
    l.gnb_slow = false;
    l.force_nbps1 = false;
    l.display_wm = l.vce_wm = 0;
  }
  const uint32_t sclk_in_sr = in.min_sclk_10khz;
  if ((request.classification & power_state::kClassThermal) != 0) {
    // The thermal state: level 0 at the running level 0's voltage, no faster than it.
    const TnLevel& running = current != nullptr && current->count != 0 ? current->levels[0] : boot;
    TnLevel& l = s.levels[0];
    l.vid = running.vid;
    if (l.sclk_10khz > running.sclk_10khz) l.sclk_10khz = running.sclk_10khz;
    l.ds_divider = l.ss_divider = tn_sleep_divider_id(l.sclk_10khz, sclk_in_sr, in.deep_sleep);
    l.gnb_slow = true;
    l.force_nbps1 = false;
    l.display_wm = 0;
    l.vce_wm = tn_vce_watermark(l.sclk_10khz);
    for (uint32_t i = 0; i < s.count; ++i) {
      if (s.levels[i].sclk_10khz == 0 || s.levels[i].sclk_10khz > kMaxClock) [[unlikely]] return TnAdjustStatus::BadLevels;
    }
    *out = s;
    return TnAdjustStatus::Ok;
  }
  if (in.uvd_dpm && tn_is_uvd_state(request.classification, request.classification2)) {
    s.uvd = tn_uvd_dividers(in.uvd_table, request.vclk_10khz, request.dclk_10khz);
  }
  for (uint32_t i = 0; i < s.count; ++i) {
    TnLevel& l = s.levels[i];
    if (l.sclk_10khz < in.min_sclk_10khz) {
      // The first valid clock at or above the minimum.
      uint32_t clock = 0;
      for (uint32_t v = 0; v < in.valid_sclk_count && v < tn_dpm::kStateLevels; ++v) {
        if (in.valid_sclk_10khz[v] >= in.min_sclk_10khz) {
          clock = in.valid_sclk_10khz[v];
          break;
        }
      }
      if (clock == 0) [[unlikely]] return TnAdjustStatus::BadLevels;
      l.sclk_10khz = clock;
    }
    if (in.vce_active) {
      // The VCE state's engine clock and voltage index as floors.
      l.sclk_10khz = l.sclk_10khz < in.vce_sclk_10khz ? in.vce_sclk_10khz : l.sclk_10khz;
      if (request.levels[i].vddc_index < in.vce_vddc_index &&
          !tn_vid_7bit(in.vids, in.vce_vddc_index, &l.vid)) [[unlikely]] {
        return TnAdjustStatus::BadLevels;
      }
    }
    if (l.sclk_10khz == 0 || l.sclk_10khz > kMaxClock) [[unlikely]] return TnAdjustStatus::BadLevels;
    l.ds_divider = l.ss_divider = tn_sleep_divider_id(l.sclk_10khz, sclk_in_sr, in.deep_sleep);
    l.gnb_slow = true;
    l.force_nbps1 = false;
    l.display_wm = tn_display_watermark(i, s.count, l.sclk_10khz);
    l.vce_wm = tn_vce_watermark(s.levels[0].sclk_10khz);   // level 0's clock for every level
  }
  if (in.nb_dpm_enable) {
    const uint16_t c = request.classification;
    const bool video = (c & (power_state::kClassHd | power_state::kClassSd)) != 0;
    const bool battery = (c & power_state::kClassUiMask) == power_state::kClassUiBattery;
    bool force_high = (c & power_state::kClassHd) != 0 || ((c & power_state::kClassSd) != 0 && in.uma_channels == 1);
    force_high = in.active_displays >= 3 || force_high;
    s.nb = tn_nb_pstates(video || battery, force_high);
    if (s.nb.top_level_gnb_slow_off) s.levels[s.count - 1].gnb_slow = false;
  }
  *out = s;
  return TnAdjustStatus::Ok;
}

const char* tn_dpm_status_name(TnDpmStatus status) {
  switch (status) {
    case TnDpmStatus::Ok: return "ok";
    case TnDpmStatus::NotSetUp: return "DPM not set up";
    case TnDpmStatus::AlreadyEnabled: return "DPM already enabled";
    case TnDpmStatus::NotEnabled: return "DPM not enabled";
    case TnDpmStatus::BadLevels: return "bad levels";
    case TnDpmStatus::NoDivider: return "no engine PLL divider";
    case TnDpmStatus::NoInterval: return "no sclk DPM interval";
    case TnDpmStatus::MutexTimeout: return "SMU mutex not granted";
    case TnDpmStatus::SmuFailed: return "SMU message failed";
    case TnDpmStatus::NotEntered: return "DPM did not start";
    case TnDpmStatus::UvdClocksFailed: return "UVD clocks not set";
    case TnDpmStatus::BadThermalRange: return "empty thermal range";
    case TnDpmStatus::NotSupported: return "not supported by the hardware";
  }
  return "?";
}

// ---- register helpers

uint32_t AmdEvergreenTrinityDpm::smc_read(uint32_t reg) { return hw_.windows.indexed_read(IndexSpace::Smc, reg); }

void AmdEvergreenTrinityDpm::smc_write(uint32_t reg, uint32_t value) { hw_.windows.indexed_write(IndexSpace::Smc, reg, value); }

void AmdEvergreenTrinityDpm::smc_update(uint32_t reg, uint32_t mask, uint32_t value) {
  (void)hw_.windows.indexed_update(IndexSpace::Smc, reg, mask, value & mask);
}

TnDpmStatus AmdEvergreenTrinityDpm::message(uint32_t id) {
  return tn_smu_message(hw_, id) == TnSmuResult::Ok ? TnDpmStatus::Ok : TnDpmStatus::SmuFailed;
}

TnDpmStatus AmdEvergreenTrinityDpm::message(uint32_t id, uint32_t argument) {
  return tn_smu_message_with_argument(hw_, id, argument) == TnSmuResult::Ok ? TnDpmStatus::Ok : TnDpmStatus::SmuFailed;
}

bool AmdEvergreenTrinityDpm::wait_level_0() {
  return hw_.mmio.poll32(tn::kTargetAndCurrentProfileIndex, tn::kTargetAndCurrentProfileIndex_CurrentState.mask(), 0, hw_.time,
                         defs::kUsecTimeout, kPollUs);
}

// ---- levels

TnDpmStatus AmdEvergreenTrinityDpm::level_values(const TnLevel& level, TnLevelValues* out) {
  if (!level_ok(level)) [[unlikely]] return TnDpmStatus::BadLevels;
  uint32_t divider = 0, pd_divider = 0;
  if (!pll_.engine_post_divider(level.sclk_10khz, &divider) || !pll_.engine_post_divider(level.sclk_10khz / 2, &pd_divider)) [[unlikely]] {
    return TnDpmStatus::NoDivider;
  }
  TnLevelValues v;
  v.divider = static_cast<uint8_t>(divider);
  v.pd_divider = static_cast<uint8_t>(pd_divider);
  v.vid = level.vid;
  v.ds_divider = level.ds_divider;
  v.ss_divider = level.ss_divider;
  v.display_wm = level.display_wm;
  v.vce_wm = level.vce_wm;
  v.gnb_slow = level.gnb_slow ? 1 : 0;
  v.force_nbps1 = level.force_nbps1 ? 1 : 0;
  v.at = tn_dpm::kDefaultAt;
  *out = v;
  return TnDpmStatus::Ok;
}

void AmdEvergreenTrinityDpm::program_level(uint32_t index, const TnLevelValues& v) {
  if (index >= tn_dpm::kLevels) [[unlikely]] return;
  smc_update(block(tn::kSmuSclkDpmState0Cntl0, index),
             tn::kSmuSclkDpmState0Cntl0_ClkDivider.mask() | tn::kSmuSclkDpmState0Cntl0_Vid.mask() |
                 tn::kSmuSclkDpmState0Cntl0_Lvrt.mask(),
             tn::kSmuSclkDpmState0Cntl0_ClkDivider.place(v.divider) | tn::kSmuSclkDpmState0Cntl0_Vid.place(v.vid));
  smc_update(block(tn::kSmuSclkDpmState0PgCntl, index), tn::kSmuSclkDpmState0PgCntl_PdSclkDivider.mask(),
             tn::kSmuSclkDpmState0PgCntl_PdSclkDivider.place(v.pd_divider));
  smc_update(block(tn::kSmuSclkDpmState0Cntl1, index),
             tn::kSmuSclkDpmState0Cntl1_DsDiv.mask() | tn::kSmuSclkDpmState0Cntl1_DsShDiv.mask() |
                 tn::kSmuSclkDpmState0Cntl1_DisplayWm.mask() | tn::kSmuSclkDpmState0Cntl1_VceWm.mask(),
             tn::kSmuSclkDpmState0Cntl1_DsDiv.place(v.ds_divider) | tn::kSmuSclkDpmState0Cntl1_DsShDiv.place(v.ss_divider) |
                 tn::kSmuSclkDpmState0Cntl1_DisplayWm.place(v.display_wm) | tn::kSmuSclkDpmState0Cntl1_VceWm.place(v.vce_wm));
  smc_update(block(tn::kSmuSclkDpmState0Cntl3, index),
             tn::kSmuSclkDpmState0Cntl3_GnbSlow.mask() | tn::kSmuSclkDpmState0Cntl3_ForceNbps1.mask(),
             tn::kSmuSclkDpmState0Cntl3_GnbSlow.place(v.gnb_slow) | tn::kSmuSclkDpmState0Cntl3_ForceNbps1.place(v.force_nbps1));
  smc_update(block(tn::kSmuSclkDpmState0At, index), tn::kSmuSclkDpmState0At_At.mask(), tn::kSmuSclkDpmState0At_At.place(v.at));
  values_[index] = v;
}

void AmdEvergreenTrinityDpm::set_level_valid(uint32_t index, bool valid) {
  smc_update(block(tn::kSmuSclkDpmState0Cntl0, index), tn::kSmuSclkDpmState0Cntl0_StateValid.mask(),
             tn::kSmuSclkDpmState0Cntl0_StateValid.place(valid ? 1 : 0));
}

// ---- clock and power gating

void AmdEvergreenTrinityDpm::gfx_clock_gating(bool enable) {
  const uint32_t off_en = tn::kSclkPwrmgtCntl_DynGfxClkOffEn.mask(), force_on = tn::kSclkPwrmgtCntl_GfxClkForceOn.mask();
  if (enable) {
    hw_.mmio.update32(tn::kSclkPwrmgtCntl, off_en, off_en);
    return;
  }
  hw_.mmio.update32(tn::kSclkPwrmgtCntl, off_en, 0);
  hw_.mmio.update32(tn::kSclkPwrmgtCntl, force_on, force_on);
  hw_.mmio.update32(tn::kSclkPwrmgtCntl, force_on, 0);
  (void)hw_.mmio.read32(tn::kGbAddrConfig);   // posting read
}

void AmdEvergreenTrinityDpm::mg_clock_gating(bool enable) {
  // CG_CGTT_LOCAL_0/1 through the CG window: the mask bits take the enable values (on) or all ones (off); CGTS_SM_CTRL_REG first when
  // turning off, last when turning on.
  amd_radeon::AmdRadeonRegisterAccess& w = hw_.windows;
  if (!enable) hw_.mmio.write32(tn::kCgtsSmCtrlReg, tn_dpm::kCgtsSmCtrlOff);
  const uint32_t l0 = enable ? tn_dpm::kMgcgLocal0On : tn_dpm::kMgcgLocal0Mask;
  const uint32_t l1 = enable ? tn_dpm::kMgcgLocal1On : tn_dpm::kMgcgLocal1Mask;
  (void)w.indexed_update(IndexSpace::Cg, tn::kCgCgttLocal0, tn_dpm::kMgcgLocal0Mask, l0 & tn_dpm::kMgcgLocal0Mask);
  (void)w.indexed_update(IndexSpace::Cg, tn::kCgCgttLocal1, tn_dpm::kMgcgLocal1Mask, l1 & tn_dpm::kMgcgLocal1Mask);
  if (enable) hw_.mmio.write32(tn::kCgtsSmCtrlReg, tn_dpm::kCgtsSmCtrlOn);
}

void AmdEvergreenTrinityDpm::ls_clock_gating(bool enable) {
  if (enable) {
    apply_sequence(hw_.mmio, ArrayView<const pt::CgEntry>(pt::kTrinitySyslsEnable));
  } else {
    apply_sequence(hw_.mmio, ArrayView<const pt::CgEntry>(pt::kTrinitySyslsDisable));
  }
}

bool AmdEvergreenTrinityDpm::gfx_power_gating_init() {
  uint32_t post_divider = 0;
  if (!pll_.engine_post_divider(tn_dpm::kPgSclk, &post_divider)) [[unlikely]] return false;
  smc_update(tn::kGfxPowerGatingCntl, tn::kGfxPowerGatingCntl_Sssd.mask() | tn::kGfxPowerGatingCntl_PdsDiv.mask(),
             tn::kGfxPowerGatingCntl_Sssd.place(1) | tn::kGfxPowerGatingCntl_PdsDiv.place(post_divider));
  const UAndP up = calculate_u_and_p(tn_dpm::kPgInterval, config_.xclk_10khz, tn_dpm::kIntervalPrescale);
  hw_.mmio.write32(tn::kCgPgCtrl, tn::kCgPgCtrl_Sp.place(up.p) | tn::kCgPgCtrl_Su.place(up.u));
  hw_.mmio.update32(tn::kCgGipots, tn::kCgGipots_CgGipot.mask(), tn::kCgGipots_CgGipot.place(up.p));
  if (config_.override_mgpg && config_.hw_rev == 0) {
    for (const pt::RegValue& e : pt::kTrinityOverrideMgpgSequences) hw_.mmio.write32(e.offset, e.value);
  }
  return true;
}

void AmdEvergreenTrinityDpm::gfx_power_gating(bool enable) {
  const uint32_t bit = tn::kSclkPwrmgtCntl_DynPwrDownEn.mask();
  if (enable) {
    // A part with render backends fused off tells the SMU through SMU_SCRATCH_A bit 0.
    if (tn::kCcSmuTstEfuse1Misc_RbBackendDisable.take(smc_read(tn::kCcSmuTstEfuse1Misc)) != 0) {
      smc_write(tn::kSmuScratchA, smc_read(tn::kSmuScratchA) | 1u);
    }
    hw_.mmio.update32(tn::kSclkPwrmgtCntl, bit, bit);
    return;
  }
  hw_.mmio.update32(tn::kSclkPwrmgtCntl, bit, 0);
  (void)hw_.mmio.read32(tn::kGbAddrConfig);
}

TnDpmStatus AmdEvergreenTrinityDpm::dynamic_mgpg(bool enable) {
  if (enable) {
    smc_update(tn::kPmICntl1, tn::kPmICntl1_DsPgCntl.mask(), tn::kPmICntl1_DsPgCntl.place(1));
    smc_update(tn::kSmuSPgCntl, tn::kSmuSPgCntl_DsPgEn.mask(), tn::kSmuSPgCntl_DsPgEn.place(1));
  } else {
    smc_update(tn::kSmuSPgCntl, tn::kSmuSPgCntl_DsPgEn.mask(), 0);
    smc_update(tn::kPmICntl1, tn::kPmICntl1_DsPgCntl.mask(), 0);
  }
  return message(smu::kMsgPgSimdConfig);
}

void AmdEvergreenTrinityDpm::gating_off() {
  if (config_.gfx_power_gating && pg_ready_) gfx_power_gating(false);
  if (config_.gfx_dynamic_mgpg) (void)dynamic_mgpg(false);
  if (config_.gfx_clock_gating) gfx_clock_gating(false);
  if (config_.mg_clock_gating) {
    mg_clock_gating(false);
    ls_clock_gating(false);
  }
  gating_ = false;
}

// UVD clocks of a state change (graphics power gating off around it).
TnDpmStatus AmdEvergreenTrinityDpm::uvd_clocks(const TnState& next, const TnState& old) {
  const bool pg = config_.gfx_power_gating && pg_ready_ && gating_;
  if (pg) gfx_power_gating(false);
  TnDpmStatus status = TnDpmStatus::Ok;
  if (config_.uvd_dpm) {
    uint32_t interval = 0;
    if (next.uvd_clocks_zero() && !old.uvd_clocks_zero()) {
      if (!tn_uvd_dpm_interval(0, config_.xclk_10khz, smc_read(tn::kPmTp), &interval)) [[unlikely]] status = TnDpmStatus::NoInterval;
      else smc_write(tn::kSmuUvdDpmCntl, interval);
    } else if (!next.uvd_clocks_zero()) {
      smc_write(tn::kSmuUvdDpmStates, next.uvd.register_value());
      if (old.uvd_clocks_zero()) {
        hw_.mmio.update32(tn::kCgMiscReg, tn_dpm::kUvdClockOffBit, 0);
        if (!uvd_clocks_.set_uvd_clocks(next.vclk_10khz, next.dclk_10khz)) [[unlikely]] status = TnDpmStatus::UvdClocksFailed;
        if (!tn_uvd_dpm_interval(tn_dpm::kUvdDpmInterval, config_.xclk_10khz, smc_read(tn::kPmTp), &interval)) [[unlikely]] {
          if (status == TnDpmStatus::Ok) status = TnDpmStatus::NoInterval;
        } else {
          smc_write(tn::kSmuUvdDpmCntl, interval);
        }
      }
    }
    const TnDpmStatus config = message(smu::kMsgUvdDpmConfig);
    if (status == TnDpmStatus::Ok) status = config;
  } else if (!next.uvd_clocks_zero() && (next.vclk_10khz != old.vclk_10khz || next.dclk_10khz != old.dclk_10khz || !(next.uvd == old.uvd))) {
    if (!uvd_clocks_.set_uvd_clocks(next.vclk_10khz, next.dclk_10khz)) [[unlikely]] status = TnDpmStatus::UvdClocksFailed;
  }
  if (pg) gfx_power_gating(true);
  return status;
}

// ---- public

TnDpmStatus AmdEvergreenTrinityDpm::setup(const TnDpmConfig& config) {
  kernel::ScopedMutex guard(lock_);
  if (!level_ok(config.boot)) [[unlikely]] return TnDpmStatus::BadLevels;
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  const UAndP up = calculate_u_and_p(tn_dpm::kSst, config.xclk_10khz, tn_dpm::kIntervalPrescale);
  hw_.mmio.write32(sumo::kCgSsp, sumo::kCgSsp_Sst.place(up.p) | sumo::kCgSsp_Sstu.place(up.u));
  min_sclk_did_ = static_cast<uint8_t>(tn::kCcSmuMiscFuses_Minsclkdid.take(smc_read(tn::kCcSmuMiscFuses)));
  config_ = config;
  current_ = TnState();
  current_.count = 1;
  current_.levels[0] = config.boot;
  set_up_ = true;
  return TnDpmStatus::Ok;
}

TnDpmStatus AmdEvergreenTrinityDpm::enable() {
  kernel::ScopedMutex guard(lock_);
  if (!set_up_) [[unlikely]] return TnDpmStatus::NotSetUp;
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  if (tn::kSmuSclkDpmCntl_SclkDpmEn.take(smc_read(tn::kSmuSclkDpmCntl)) != 0) [[unlikely]] return TnDpmStatus::AlreadyEnabled;
  // Boot state: level 0 the only valid one.
  TnLevelValues values;
  TnDpmStatus status = level_values(config_.boot, &values);
  if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  uint32_t interval = 0;
  // Without an interval DPM cannot start: refuse before anything is written, so no throttle or monitor is left on without DPM.
  if (!tn_sclk_dpm_interval(config_.xclk_10khz, smc_read(tn::kPmTp), &interval)) [[unlikely]] return TnDpmStatus::NoInterval;
  program_level(0, values);
  set_level_valid(0, true);
  for (uint32_t i = 1; i < tn_dpm::kLevels; ++i) set_level_valid(i, false);
  levels_ = 1;
  current_ = TnState();
  current_.count = 1;
  current_.levels[0] = config_.boot;
  // VC, then start the activity monitor.
  hw_.mmio.write32(sumo::kCgFtv, tn_dpm::kVoltageChangeTiming);
  const uint32_t am_reset = tn::kSclkPwrmgtCntl_ResetSclkCnt.mask() | tn::kSclkPwrmgtCntl_ResetBusyCnt.mask();
  hw_.mmio.update32(tn::kSclkPwrmgtCntl, am_reset, 0);
  if (config_.auto_thermal_throttle) {
    smc_update(tn::kSmuSclkDpmTtt, tn::kSmuSclkDpmTtt_Ht.mask() | tn::kSmuSclkDpmTtt_Lt.mask(),
               tn_ttt_value(config_.htc_celsius, config_.htc_hysteresis));
    smc_update(tn::kSmuSclkDpmTtCntl, tn::kSmuSclkDpmTtCntl_SclkTtEn.mask(), tn::kSmuSclkDpmTtCntl_SclkTtEn.place(1));
  }
  smc_update(tn::kPmICntl1, tn::kPmICntl1_SclkDpm.mask(), tn::kPmICntl1_SclkDpm.place(interval));
  // Start.
  smc_update(tn::kSmuSclkDpmCntl,
             tn::kSmuSclkDpmCntl_SclkDpmEn.mask() | tn::kSmuSclkDpmCntl_SclkDpmBootState.mask() |
                 tn::kSmuSclkDpmCntl_VoltageChgEn.mask(),
             tn::kSmuSclkDpmCntl_SclkDpmEn.place(1) | tn::kSmuSclkDpmCntl_VoltageChgEn.place(1));
  hw_.mmio.update32(tn::kGeneralPwrmgt, tn::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), tn::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  hw_.mmio.update32(tn::kCgCgVoltageCntl, tn::kCgCgVoltageCntl_En.mask(), 0);
  enabled_ = true;
  status = message(smu::kMsgDpmConfig, 1);
  // Wait for DYNAMIC_PM_EN, then for the target and the current level to be 0.
  const uint32_t target = tn::kTargetAndCurrentProfileIndex_TargetState.mask();
  const uint32_t dynamic = tn::kSclkPwrmgtCntl_DynamicPmEn.mask();
  bool entered = hw_.mmio.poll32(tn::kSclkPwrmgtCntl, dynamic, dynamic, hw_.time, defs::kUsecTimeout, kPollUs);
  entered = hw_.mmio.poll32(tn::kTargetAndCurrentProfileIndex, target, 0, hw_.time, defs::kUsecTimeout, kPollUs) && entered;
  entered = wait_level_0() && entered;
  const TnDpmStatus bapm_off = message(smu::kMsgDisableBapm);
  if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  if (!entered) [[unlikely]] return TnDpmStatus::NotEntered;
  return bapm_off;
}

TnDpmStatus AmdEvergreenTrinityDpm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  TnDpmStatus status = TnDpmStatus::Ok;
  {
    TnSmuMutexGuard smu(hw_);
    if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
    if (config_.gfx_clock_gating) {
      // GIT and GRSD (the Sumo graphics CG set-up; PHC 64 is written past its 5-bit field, as the driver's macros do).
      hw_.mmio.update32(sumo::kCgGit, sumo::kCgGit_CgGicst.mask(),
                        sumo::kCgGit_CgGicst.place(calculate_u_and_p(kGicst, config_.xclk_10khz, 16).p));
      const UAndP up = calculate_u_and_p(1, config_.xclk_10khz, 14);
      hw_.mmio.write32(sumo::kCgGcoor, (kGrs << sumo::kCgGcoor_Phc.shift) | sumo::kCgGcoor_Sdc.place(up.p) | sumo::kCgGcoor_Su.place(up.u));
    }
    if (config_.mg_clock_gating) apply_sequence(hw_.mmio, ArrayView<const pt::CgEntry>(pt::kTrinityMgcgShlsDefault));
    pg_ready_ = false;
    if (config_.gfx_power_gating) {
      pg_ready_ = gfx_power_gating_init();
      if (!pg_ready_) [[unlikely]] status = TnDpmStatus::NoDivider;   // graphics power gating stays off
    }
    if (config_.mg_clock_gating) {
      ls_clock_gating(true);
      mg_clock_gating(true);
    }
    if (config_.gfx_clock_gating) gfx_clock_gating(true);
    if (config_.gfx_dynamic_mgpg) {
      const TnDpmStatus mgpg = dynamic_mgpg(true);
      if (status == TnDpmStatus::Ok) status = mgpg;
    }
    if (config_.gfx_power_gating && pg_ready_) gfx_power_gating(true);
    gating_ = true;
  }
  // The thermal interrupt range (the SMU mutex is not needed for it).
  int32_t low = 0, high = 255 * 1000;
  if (low < tn_dpm::kThermalMinMilliC) low = tn_dpm::kThermalMinMilliC;
  if (high > tn_dpm::kThermalMaxMilliC) high = tn_dpm::kThermalMaxMilliC;
  hw_.mmio.update32(tn::kCgThermalIntCtrl, tn::kCgThermalIntCtrl_DigThermInth.mask() | tn::kCgThermalIntCtrl_DigThermIntl.mask(),
                    tn::kCgThermalIntCtrl_DigThermInth.place(tn_dpm::kThermalOffset + static_cast<uint32_t>(high / 1000)) |
                        tn::kCgThermalIntCtrl_DigThermIntl.place(tn_dpm::kThermalOffset + static_cast<uint32_t>(low / 1000)));
  return status;
}

TnDpmStatus AmdEvergreenTrinityDpm::disable() {
  kernel::ScopedMutex guard(lock_);
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  if (tn::kSmuSclkDpmCntl_SclkDpmEn.take(smc_read(tn::kSmuSclkDpmCntl)) == 0) [[unlikely]] {
    enabled_ = false;
    return TnDpmStatus::NotEnabled;
  }
  const TnDpmStatus bapm_off = message(smu::kMsgDisableBapm);
  if (gating_) gating_off();
  hw_.mmio.write32(sumo::kCgFtv, 0);   // VC cleared
  const bool entered = wait_level_0();
  hw_.mmio.update32(tn::kCgCgVoltageCntl, tn::kCgCgVoltageCntl_En.mask(), tn::kCgCgVoltageCntl_En.mask());
  smc_update(tn::kSmuSclkDpmCntl, tn::kSmuSclkDpmCntl_SclkDpmEn.mask() | tn::kSmuSclkDpmCntl_VoltageChgEn.mask(), 0);
  const TnDpmStatus config_off = message(smu::kMsgDpmConfig, 0);
  const uint32_t am_reset = tn::kSclkPwrmgtCntl_ResetSclkCnt.mask() | tn::kSclkPwrmgtCntl_ResetBusyCnt.mask();
  hw_.mmio.update32(tn::kSclkPwrmgtCntl, am_reset, am_reset);
  enabled_ = false;
  current_ = TnState();
  current_.count = 1;
  current_.levels[0] = config_.boot;
  if (bapm_off != TnDpmStatus::Ok) [[unlikely]] return bapm_off;
  if (config_off != TnDpmStatus::Ok) [[unlikely]] return config_off;
  if (!entered) [[unlikely]] return TnDpmStatus::NotEntered;
  return TnDpmStatus::Ok;
}

bool AmdEvergreenTrinityDpm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

TnDpmStatus AmdEvergreenTrinityDpm::set_state(const TnState& state, bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  if (state.count == 0 || state.count > tn_dpm::kStateLevels) [[unlikely]] return TnDpmStatus::BadLevels;
  // Every level's values first, so that a bad level changes nothing.
  TnLevelValues values[tn_dpm::kStateLevels];
  for (uint32_t i = 0; i < state.count; ++i) {
    const TnDpmStatus status = level_values(state.levels[i], &values[i]);
    if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  }
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  const TnState old = current_;
  TnDpmStatus result = TnDpmStatus::Ok;
  if (config_.bapm) result = message(on_ac ? smu::kMsgEnableBapm : smu::kMsgDisableBapm);
  TnDpmStatus uvd = TnDpmStatus::Ok;
  if (state.top_sclk() < old.top_sclk()) uvd = uvd_clocks(state, old);
  set_level_valid(0, true);
  TnDpmStatus forced = message(smu::kMsgDpmForceState, 0);
  const bool entered = wait_level_0();
  if (config_.nb_dpm_enable) {
    smc_update(tn::kNbPstateConfig,
               tn::kNbPstateConfig_Dpm0pgnbpslo.mask() | tn::kNbPstateConfig_Dpm0pgnbpshi.mask() |
                   tn::kNbPstateConfig_Dpmxnbpslo.mask() | tn::kNbPstateConfig_Dpmxnbpshi.mask(),
               state.nb.register_value());
  }
  for (uint32_t i = 0; i < state.count; ++i) {
    program_level(i, values[i]);
    set_level_valid(i, true);
  }
  for (uint32_t i = state.count; i < levels_; ++i) set_level_valid(i, false);
  levels_ = state.count;
  const TnDpmStatus forced_again = message(smu::kMsgDpmForceState, 0);
  if (forced == TnDpmStatus::Ok) forced = forced_again;
  const TnDpmStatus unforce = message(smu::kMsgNoForcedLevel);
  if (forced == TnDpmStatus::Ok) forced = unforce;
  if (state.top_sclk() >= old.top_sclk()) uvd = uvd_clocks(state, old);
  current_ = state;
  if (result == TnDpmStatus::Ok) result = forced;
  if (result != TnDpmStatus::Ok) [[unlikely]] return result;
  if (!entered) [[unlikely]] return TnDpmStatus::NotEntered;
  return uvd;
}

TnDpmStatus AmdEvergreenTrinityDpm::force_level(TnForcedLevel level) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  if (current_.count <= 1) return TnDpmStatus::Ok;
  if (level == TnForcedLevel::High) [[unlikely]] return TnDpmStatus::NotSupported;
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  return message(smu::kMsgDpmNLevelsDisabled, level == TnForcedLevel::Low ? current_.count - 1 : 0);
}

TnDpmStatus AmdEvergreenTrinityDpm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  if (!config_.bapm) return TnDpmStatus::Ok;
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  return message(on_ac ? smu::kMsgEnableBapm : smu::kMsgDisableBapm);
}

void AmdEvergreenTrinityDpm::update_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t window = tn::kGpuCacAvrgCntl_WindowSize.take(smc_read(tn::kGpuCacAvrgCntl));
  smc_write(tn::kDcCacValue, tn_dc_cac(default_dispclk_10khz, active_displays, window));
}

TnDpmStatus AmdEvergreenTrinityDpm::set_thermal_range(int32_t min_millicelsius, int32_t max_millicelsius) {
  kernel::ScopedMutex guard(lock_);
  int32_t low = 0, high = 255 * 1000;
  if (low < min_millicelsius) low = min_millicelsius;
  if (high > max_millicelsius) high = max_millicelsius;
  if (high < low) [[unlikely]] return TnDpmStatus::BadThermalRange;
  // The fields are 8 bits and the high limit + 49 may exceed them; the field keeps its low byte, as the driver's macro does.
  hw_.mmio.update32(tn::kCgThermalIntCtrl, tn::kCgThermalIntCtrl_DigThermInth.mask() | tn::kCgThermalIntCtrl_DigThermIntl.mask(),
                    tn::kCgThermalIntCtrl_DigThermInth.place(tn_dpm::kThermalOffset + static_cast<uint32_t>(high / 1000)) |
                        tn::kCgThermalIntCtrl_DigThermIntl.place(tn_dpm::kThermalOffset + static_cast<uint32_t>(low / 1000)));
  return TnDpmStatus::Ok;
}

uint32_t AmdEvergreenTrinityDpm::current_sclk() {
  kernel::ScopedMutex guard(lock_);
  const uint32_t index = tn::kTargetAndCurrentProfileIndex_CurrentState.take(hw_.mmio.read32(tn::kTargetAndCurrentProfileIndex));
  return index < current_.count ? current_.levels[index].sclk_10khz : 0;
}

TnState AmdEvergreenTrinityDpm::current() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}

uint8_t AmdEvergreenTrinityDpm::min_sclk_did() const {
  kernel::ScopedMutex guard(lock_);
  return min_sclk_did_;
}

uint32_t AmdEvergreenTrinityDpm::level_count() const {
  kernel::ScopedMutex guard(lock_);
  return levels_;
}

TnLevelValues AmdEvergreenTrinityDpm::level(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < tn_dpm::kLevels ? values_[index] : TnLevelValues{};
}

}  // namespace hardware::amd_evergreen
