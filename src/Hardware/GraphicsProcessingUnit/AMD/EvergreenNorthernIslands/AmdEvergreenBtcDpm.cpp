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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace btc = reg::btc;
namespace eg = reg::eg;
namespace pt = power_tables;

uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
uint16_t max_u16(uint16_t a, uint16_t b) { return a > b ? a : b; }
uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
uint16_t min_u16(uint16_t a, uint16_t b) { return a < b ? a : b; }

bool blacklisted(uint32_t sclk, uint32_t mclk) {
  for (const pt::BlacklistEntry& e : pt::kBtcBlacklistClocks) {
    if (e.sclk_10khz == sclk && e.mclk_10khz == mclk) return true;
  }
  return false;
}

// The smallest step of `table` at or above `target`; `max` when no step is (or there is no table: the target, capped at `max`).
uint16_t step_at_or_above(const CyVoltageTable* table, uint16_t target, uint16_t max) {
  const uint32_t count = table ? (table->count < cy_dpm::kMaxVoltageSteps ? table->count : cy_dpm::kMaxVoltageSteps) : 0;
  if (count == 0) return max != 0 && target > max ? max : target;
  uint16_t best = 0;
  bool found = false;
  for (uint32_t i = 0; i < count; ++i) {
    const uint16_t mv = table->entries[i].mv;
    if (mv >= target && (!found || mv < best)) {
      best = mv;
      found = true;
    }
  }
  if (!found) return max != 0 ? max : target;
  return max != 0 && best > max ? max : best;
}

// Rule 7 on one level.
void voltage_delta(const BtcAdjustInput& in, CyLevel* level) {
  const uint16_t max_vddc = in.on_dc && in.dc_limits ? in.dc.vddc : in.ac.vddc;
  const uint16_t max_vddci = in.on_dc && in.dc_limits ? in.dc.vddci : in.ac.vddci;
  if (max_vddc == 0 || max_vddci == 0 || level->vddc == 0 || level->vddci == 0) return;   // one rail is not controlled
  const uint16_t delta = btc_dpm::kVddcVddciDelta;
  if (level->vddc > level->vddci && level->vddc - level->vddci > delta) {
    level->vddci = max_u16(level->vddci, step_at_or_above(in.vddci_table, static_cast<uint16_t>(level->vddc - delta), max_vddci));
  } else if (level->vddci > level->vddc && level->vddci - level->vddc > delta) {
    level->vddc = max_u16(level->vddc, step_at_or_above(in.vddc_table, static_cast<uint16_t>(level->vddci - delta), max_vddc));
  }
}

}  // namespace

CyActivity btc_activity(bool uvd_state, bool uvd_high_speed) {
  CyActivity a;
  if (!uvd_state) return a;
  if (uvd_high_speed) {
    a.rlp = 20, a.rmp = 50, a.lhp = 50, a.lmp = 20;
  } else {
    a.rlp = 10, a.rmp = 100, a.lhp = 100, a.lmp = 10;
  }
  return a;
}

bool btc_is_uvd_state(uint16_t classification, uint16_t classification2) {
  constexpr uint16_t kUvd = power_state::kClassUvd | power_state::kClassHd | power_state::kClassHd2 | power_state::kClassSd;
  return (classification & kUvd) != 0 || (classification2 & btc_dpm::kClass2Mvc) != 0;
}

BtcDependencyTable btc_dispclk_dependency() {
  BtcDependencyTable t;
  t.count = 4;
  t.entries[0] = {0, 0};
  t.entries[1] = {36000, 800};
  t.entries[2] = {54000, 800};
  t.entries[3] = {72000, 800};
  return t;
}

BtcDependencyTable ni_dispclk_dependency() {
  BtcDependencyTable t;
  t.count = 4;
  t.entries[0] = {0, 0};
  t.entries[1] = {36000, 720};
  t.entries[2] = {54000, 810};
  t.entries[3] = {72000, 900};
  return t;
}

uint32_t btc_delta_limit(const AmdEvergreenChip& chip) {
  if (chip.is(Family::Cayman)) return btc_dpm::kDeltaCayman;
  return chip.is(Family::Turks) ? btc_dpm::kDeltaTurks : btc_dpm::kDeltaBartsCaicos;
}

uint32_t btc_ratio_limit(const AmdEvergreenChip& chip) {
  return chip.is(Family::Cayman) ? btc_dpm::kRatioLimitCayman : btc_dpm::kRatioLimit;
}

uint32_t btc_valid_sclk(uint32_t max_sclk, uint32_t request) {
  for (const uint32_t v : pt::kBtcValidSclk) {
    if (v >= request) return v < max_sclk ? v : max_sclk;
  }
  return max_sclk;
}

void btc_skip_blacklist(uint32_t max_sclk, uint32_t mclk, uint32_t* sclk) {
  // Bounded: each step moves sclk to a larger grid value or to the maximum, and the loop ends at the maximum.
  while (*sclk < max_sclk && blacklisted(*sclk, mclk)) {
    const uint32_t next = btc_valid_sclk(max_sclk, *sclk + 1);
    if (next <= *sclk) break;
    *sclk = next;
  }
}

void btc_apply_dependency(const BtcDependencyTable* table, uint32_t clock_10khz, uint16_t max_mv, uint16_t* mv) {
  if (!table || table->count == 0) return;
  const uint32_t count = table->count < btc_dpm::kMaxDependencyEntries ? table->count : btc_dpm::kMaxDependencyEntries;
  for (uint32_t i = 0; i < count; ++i) {
    if (clock_10khz <= table->entries[i].clock_10khz) {
      const uint16_t want = max_mv != 0 ? min_u16(table->entries[i].mv, max_mv) : table->entries[i].mv;
      *mv = max_u16(*mv, want);
      return;
    }
  }
  if (max_mv != 0) *mv = max_u16(*mv, max_mv);   // the clock is above every entry
}

BtcAdjustResult btc_adjust_state(const BtcAdjustInput& in, CyState* state) {
  return btc_adjust_levels(in, ArrayView<CyLevel>(state->levels, cy_dpm::kLevels));
}

BtcAdjustResult btc_adjust_levels(const BtcAdjustInput& in, ArrayView<CyLevel> l) {
  BtcAdjustResult result;
  const uint64_t n = l.size();
  if (n == 0) [[unlikely]] return result;
  const uint64_t high = n - 1;
  const BtcLimits& max = in.on_dc && in.dc_limits ? in.dc : in.ac;
  // 1. The DC clamp.
  if (in.on_dc && in.dc_limits) {
    for (CyLevel& level : l) {
      level.sclk_10khz = min_u32(level.sclk_10khz, in.dc.sclk_10khz);
      level.mclk_10khz = min_u32(level.mclk_10khz, in.dc.mclk_10khz);
      level.vddc = min_u16(level.vddc, in.dc.vddc);
      level.vddci = min_u16(level.vddci, in.dc.vddci);
    }
  }
  // 2. Memory-clock switching.
  const uint32_t vblank_min = in.gddr5 ? btc_dpm::kVblankGddr5Us : btc_dpm::kVblankOtherUs;
  result.mclk_switching = !(in.active_crtcs > 1 || in.vblank_us < vblank_min);
  if (!result.mclk_switching) {
    l[0].mclk_10khz = l[high].mclk_10khz;
    l[0].vddci = l[high].vddci;
  }
  // 3. The blacklist on the low level.
  btc_skip_blacklist(max.sclk_10khz, l[0].mclk_10khz, &l[0].sclk_10khz);
  // 4. Monotonic levels (engine clock and VDDC first, then the memory side), then the blacklist on the others.
  for (uint64_t i = 1; i < n; ++i) l[i].sclk_10khz = max_u32(l[i].sclk_10khz, l[i - 1].sclk_10khz);
  for (uint64_t i = 1; i < n; ++i) l[i].vddc = max_u16(l[i].vddc, l[i - 1].vddc);
  for (uint64_t i = 1; i < n; ++i) {
    if (!result.mclk_switching) {
      l[i].mclk_10khz = l[0].mclk_10khz;
      l[i].vddci = l[0].vddci;
    } else {
      l[i].mclk_10khz = max_u32(l[i].mclk_10khz, l[i - 1].mclk_10khz);
      l[i].vddci = max_u16(l[i].vddci, l[i - 1].vddci);
    }
  }
  for (uint64_t i = 1; i < n; ++i) btc_skip_blacklist(max.sclk_10khz, l[i].mclk_10khz, &l[i].sclk_10khz);
  const uint32_t ratio_limit = in.ratio_limit != 0 ? in.ratio_limit : btc_dpm::kRatioLimit;
  for (CyLevel& level : l) {
    // 5. The clock ratio and delta rules.
    if (level.sclk_10khz != 0 && level.mclk_10khz > level.sclk_10khz) {
      const uint32_t ratio = (level.mclk_10khz + level.sclk_10khz - 1) / level.sclk_10khz;
      if (ratio > ratio_limit) {
        const uint32_t need = (level.mclk_10khz + ratio_limit - 1) / ratio_limit;
        level.sclk_10khz = btc_valid_sclk(max.sclk_10khz, need);
      }
    }
    if (level.sclk_10khz > level.mclk_10khz && level.sclk_10khz - level.mclk_10khz > in.delta_limit) {
      const uint32_t want = level.sclk_10khz - in.delta_limit;
      level.mclk_10khz = max.mclk_10khz != 0 ? min_u32(want, max.mclk_10khz) : want;
    }
    // 6. The voltage dependencies.
    btc_apply_dependency(in.vddc_on_sclk, level.sclk_10khz, max.vddc, &level.vddc);
    btc_apply_dependency(in.vddc_on_mclk, level.mclk_10khz, max.vddc, &level.vddc);
    btc_apply_dependency(in.vddc_on_dispclk, in.dispclk_10khz, max.vddc, &level.vddc);
    btc_apply_dependency(in.vddci_on_mclk, level.mclk_10khz, max.vddci, &level.vddci);
    // 7. The VDDC-VDDCI delta.
    voltage_delta(in, &level);
  }
  // 8. DC compatibility and the PCIe gen 2 voltage.
  if (in.dc_limits) {
    for (const CyLevel& level : l) result.dc_compatible &= level.vddc <= in.dc.vddc;
  }
  for (CyLevel& level : l) {
    if (level.vddc < btc_dpm::kPcieGen2MinVddc) level.flags &= ~power_state::kFlagPcieGen2;
  }
  return result;
}

bool btc_is_lombok(uint16_t device_id) {
  switch (device_id) {
    case 0x6840: case 0x6841: case 0x6842: case 0x6843: case 0x6849: case 0x6850: case 0x6858: case 0x6859: return true;
    default: return false;
  }
}

uint32_t btc_stutter_threshold(uint16_t device_id) { return btc_is_lombok(device_id) ? btc_dpm::kStutterThresholdLombok : 0; }

bool btc_pmg_auto_cfg(uint32_t current, bool gddr5, uint32_t stutter_threshold, uint32_t* out) {
  if (stutter_threshold == 0 || !gddr5 || (current & btc_dpm::kPmgAutoCfgEnabled) != 0) return false;
  *out = (current & btc_dpm::kPmgAutoCfgKeep) | btc_dpm::kPmgAutoCfgSet;
  return true;
}

const char* btc_mc_status_name(BtcMcStatus status) {
  switch (status) {
    case BtcMcStatus::Ok: return "ok";
    case BtcMcStatus::NoRanges: return "no memory-clock range";
    case BtcMcStatus::TooManyRanges: return "too many memory-clock ranges";
    case BtcMcStatus::TooManyRegisters: return "more than 16 changing registers";
  }
  return "?";
}

uint16_t btc_lp_shadow(uint16_t index) {
  struct Pair {
    uint32_t reg, lp;
  };
  static constexpr Pair kShadows[] = {
      {btc::kMcSeqRasTiming, btc::kMcSeqRasTimingLp},   {btc::kMcSeqCasTiming, btc::kMcSeqCasTimingLp},
      {btc::kMcSeqMiscTiming, btc::kMcSeqMiscTimingLp}, {btc::kMcSeqMiscTiming2, btc::kMcSeqMiscTiming2Lp},
      {btc::kMcSeqRdCtlD0, btc::kMcSeqRdCtlD0Lp},       {btc::kMcSeqRdCtlD1, btc::kMcSeqRdCtlD1Lp},
      {btc::kMcSeqWrCtlD0, btc::kMcSeqWrCtlD0Lp},       {btc::kMcSeqWrCtlD1, btc::kMcSeqWrCtlD1Lp},
      {btc::kMcPmgCmdEmrs, btc::kMcSeqPmgCmdEmrsLp},    {btc::kMcPmgCmdMrs, btc::kMcSeqPmgCmdMrsLp},
      {btc::kMcPmgCmdMrs1, btc::kMcSeqPmgCmdMrs1Lp},
  };
  for (const Pair& p : kShadows) {
    if (index == (p.reg >> 2)) return static_cast<uint16_t>(p.lp >> 2);
  }
  return index;
}

BtcMcStatus btc_mc_table(const amd_atom::AtomMcRegisterTable& vbios, const BtcMcInputs& in, CyMcRegisterTable* out) {
  *out = CyMcRegisterTable();
  const uint32_t ranges = vbios.range_count;
  if (ranges == 0) [[unlikely]] return BtcMcStatus::NoRanges;
  if (ranges > cy_dpm::kMaxMcEntries || ranges > amd_atom::kMaxMcRanges) [[unlikely]] return BtcMcStatus::TooManyRanges;
  const uint32_t registers = vbios.register_count < amd_atom::kMaxMcRegisters ? vbios.register_count : amd_atom::kMaxMcRegisters;
  // The whole list: the VBIOS registers in order, then the derived ones, each naming the VBIOS register its value comes from.
  enum class Kind : uint8_t { Plain, Emrs, Mrs, Mrs1 };
  struct Item {
    uint8_t source = 0;
    Kind kind = Kind::Plain;
  };
  Item items[btc_dpm::kMaxVbiosMcRegisters];
  uint32_t n = 0;
  for (uint32_t r = 0; r < registers; ++r) items[n++] = {static_cast<uint8_t>(r), Kind::Plain};
  for (uint32_t r = 0; r < registers; ++r) {
    const uint32_t reg = uint32_t{vbios.registers[r].index} << 2;
    if (reg == btc::kMcSeqMisc1 && n + 2 <= btc_dpm::kMaxVbiosMcRegisters) {
      items[n++] = {static_cast<uint8_t>(r), Kind::Emrs};
      items[n++] = {static_cast<uint8_t>(r), Kind::Mrs};
    } else if (reg == btc::kMcSeqReserveM && n + 1 <= btc_dpm::kMaxVbiosMcRegisters) {
      items[n++] = {static_cast<uint8_t>(r), Kind::Mrs1};
    }
  }
  auto value = [&](const Item& item, uint32_t e) -> uint32_t {
    const uint32_t v = vbios.ranges[e].values[item.source];
    switch (item.kind) {
      case Kind::Emrs: return (in.pmg_cmd_emrs & 0xFFFF0000u) | (v >> 16);
      case Kind::Mrs: return (in.pmg_cmd_mrs & 0xFFFF0000u) | (v & 0xFFFFu) | (in.gddr5 ? 0 : btc_dpm::kMrsNotGddr5);
      case Kind::Mrs1: return (in.pmg_cmd_mrs1 & 0xFFFF0000u) | (v & 0xFFFFu);
      case Kind::Plain: break;
    }
    return v;
  };
  auto address = [&](const Item& item, uint16_t* s0, uint16_t* s1) {
    uint32_t reg = 0;
    switch (item.kind) {
      case Kind::Emrs: reg = btc::kMcPmgCmdEmrs; break;
      case Kind::Mrs: reg = btc::kMcPmgCmdMrs; break;
      case Kind::Mrs1: reg = btc::kMcPmgCmdMrs1; break;
      case Kind::Plain: reg = uint32_t{vbios.registers[item.source].index} << 2; break;
    }
    *s1 = static_cast<uint16_t>(reg >> 2);
    *s0 = btc_lp_shadow(*s1);
  };
  // The valid registers (a change between two adjacent ranges), packed.
  uint32_t kept = 0;
  for (uint32_t r = 0; r < n; ++r) {
    bool changes = false;
    for (uint32_t e = 1; e < ranges; ++e) changes |= value(items[r], e - 1) != value(items[r], e);
    if (!changes) continue;
    if (kept == cy_dpm::kMcSetRegisters) [[unlikely]] {
      *out = CyMcRegisterTable();
      return BtcMcStatus::TooManyRegisters;
    }
    address(items[r], &out->addresses[kept].s0, &out->addresses[kept].s1);
    for (uint32_t e = 0; e < ranges; ++e) out->entries[e].data[kept] = value(items[r], e);
    ++kept;
  }
  for (uint32_t e = 0; e < ranges; ++e) out->entries[e].mclk_max = vbios.ranges[e].max_mclk_10khz;
  out->last = kept;
  out->entry_count = ranges;
  out->valid = cy_mc_valid_mask(*out);
  return BtcMcStatus::Ok;
}

BtcCgSequences btc_cg_sequences(const AmdEvergreenChip& chip) {
  BtcCgSequences s;
  if (chip.is(Family::Barts)) {
    s = {pt::kBartsCgcgCglsDefault, pt::kBartsCgcgCglsEnable, pt::kBartsCgcgCglsDisable, pt::kBartsMgcgDefault, pt::kBartsMgcgEnable,
         pt::kBartsMgcgDisable,     pt::kBartsSyslsDefault,   pt::kBartsSyslsEnable,     pt::kBartsSyslsDisable};
  } else if (chip.is(Family::Turks)) {
    s = {pt::kTurksCgcgCglsDefault, pt::kTurksCgcgCglsEnable, pt::kTurksCgcgCglsDisable, pt::kTurksMgcgDefault, pt::kTurksMgcgEnable,
         pt::kTurksMgcgDisable,     pt::kTurksSyslsDefault,   pt::kTurksSyslsEnable,     pt::kTurksSyslsDisable};
  } else if (chip.is(Family::Caicos)) {
    s = {pt::kCaicosCgcgCglsDefault, pt::kCaicosCgcgCglsEnable, pt::kCaicosCgcgCglsDisable,
         pt::kCaicosMgcgDefault,     pt::kCaicosMgcgEnable,     pt::kCaicosMgcgDisable,
         pt::kCaicosSyslsDefault,    pt::kCaicosSyslsEnable,    pt::kCaicosSyslsDisable};
  } else if (chip.is(Family::Cayman)) {
    s = {pt::kCaymanCgcgCglsDefault, pt::kCaymanCgcgCglsEnable, pt::kCaymanCgcgCglsDisable,
         pt::kCaymanMgcgDefault,     pt::kCaymanMgcgEnable,     pt::kCaymanMgcgDisable,
         pt::kCaymanSyslsDefault,    pt::kCaymanSyslsEnable,    pt::kCaymanSyslsDisable};
  }
  return s;
}

void btc_apply_sequence(driver::IRegisterSpace& mmio, ArrayView<const pt::CgEntry> sequence) {
  for (const pt::CgEntry& e : sequence) {
    if (e.mask == 0xFFFFFFFFu) {
      mmio.write32(e.offset, e.value);
      continue;
    }
    const uint32_t old = mmio.read32(e.offset);
    mmio.write32(e.offset, (old & ~e.mask) | (e.value & e.mask));
  }
}

}  // namespace hardware::amd_evergreen
