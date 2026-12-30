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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiKvDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_si {
namespace {

namespace g7 = reg::gfx7;
namespace msg = smc::msg;
namespace table = smc::kv::SMU7_Fusion_DpmTable;
namespace glevel = smc::kv::SMU7_Fusion_GraphicsLevel;
namespace uvdl = smc::kv::SMU7_Fusion_UvdLevel;
namespace extl = smc::kv::SMU7_Fusion_ExtClkLevel;

static_assert(table::kGraphicsLevelElements == kKvGraphicsLevels && table::kGraphicsLevelStride == glevel::kSize);
static_assert(table::kUvdLevelElements == kKvMultimediaLevels && table::kUvdLevelStride == uvdl::kSize);
static_assert(table::kVceLevelElements == kKvMultimediaLevels && table::kVceLevelStride == extl::kSize);
static_assert(table::kAcpLevelStride == extl::kSize && table::kSamuLevelStride == extl::kSize);

constexpr uint32_t kHtcLimitDefault = 203, kHtcHysteresisDefault = 5;
constexpr uint32_t kBypassWindow = 200;   // 2 MHz

// Section 3's bypass tables: clock, code.
struct BypassCode {
  uint32_t clock;
  uint8_t code;
};
constexpr BypassCode kGraphicsBypass[] = {{40000, 3}, {30000, 2}, {26600, 7}, {20000, 6}, {10000, 8}};
constexpr BypassCode kMultimediaBypass[] = {{40000, 3}, {30000, 2}, {20000, 7}, {15000, 6}, {10000, 8}};

uint8_t bypass_code(ArrayView<const BypassCode> codes, uint32_t clock) {
  for (const BypassCode& c : codes) {
    // |clock - c.clock| <= 200 as one unsigned range test (below c.clock - 200 the difference wraps to a large value).
    if (uint64_t{clock} + kBypassWindow - c.clock <= 2 * kBypassWindow) return c.code;
  }
  return 0;
}

void put_be16(ByteView out, uint32_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value >> 8);
  out[at + 1] = static_cast<uint8_t>(value);
}
void put_be32(ByteView out, uint32_t at, uint32_t value) {
  put_be16(out, at, value >> 16);
  put_be16(out, at + 2, value & 0xFFFF);
}

// 6.1 / the APU code: the SMU's results 0xFE and 0xFF are errors, as are no answer and an SMU that is not there; the others are accepted.
bool smu_accepted(SmcStatus status) {
  return status != SmcStatus::UnknownCommand && status != SmcStatus::Failed && status != SmcStatus::Timeout && status != SmcStatus::NotRunning &&
         status != SmcStatus::NotPresent && status != SmcStatus::BadAddress;
}

bool is_kv_family(Chip chip) { return chip == Chip::Kaveri || chip == Chip::Kabini || chip == Chip::Mullins; }

// The BIOS scratch space of kv_tables_from_powerplay.
struct PowerPlayScratch {
  amd_atom::AtomClockVoltageTable clock_voltage;
  amd_atom::AtomPplibUvdTable uvd;
  amd_atom::AtomPplibVceTable vce;
};

uint16_t patched_mv(uint16_t vid) { return static_cast<uint16_t>(kv_vid_to_mv(vid)); }

}  // namespace

const char* kv_dpm_status_name(KvDpmStatus status) {
  switch (status) {
    case KvDpmStatus::Ok: return "ok";
    case KvDpmStatus::NotApu: return "not a Kaveri, Kabini or Mullins";
    case KvDpmStatus::BadRevision: return "IntegratedSystemInfo is not revision 8";
    case KvDpmStatus::BadLimits: return "HTC limit not above its hysteresis";
    case KvDpmStatus::BadTable: return "bad BIOS table";
    case KvDpmStatus::NoLevels: return "no graphics levels";
    case KvDpmStatus::NoDivider: return "no engine-PLL divider";
    case KvDpmStatus::SmcFailed: return "SMU failed";
    case KvDpmStatus::NoFirmwareTable: return "no DPM table in the firmware header";
    case KvDpmStatus::NotEnabled: return "DPM not enabled";
    case KvDpmStatus::BadState: return "bad power state";
    case KvDpmStatus::NoEnabledLevel: return "no enabled graphics level";
    case KvDpmStatus::BadRange: return "bad thermal range";
    case KvDpmStatus::NoMemory: return "out of memory";
  }
  return "unknown";
}

uint8_t kv_graphics_bypass_code(uint32_t clock_10khz) { return bypass_code(ArrayView<const BypassCode>(kGraphicsBypass), clock_10khz); }
uint8_t kv_multimedia_bypass_code(uint32_t clock_10khz) { return bypass_code(ArrayView<const BypassCode>(kMultimediaBypass), clock_10khz); }

uint8_t kv_deep_sleep_divider_id(uint32_t sclk, bool deep_sleep) {
  if (!deep_sleep || sclk < kKvDeepSleepMinimum) return 0;
  for (uint32_t id = kKvMaxDeepSleepDividerId; id >= 1; --id) {
    if ((sclk >> id) >= kKvDeepSleepMinimum) return static_cast<uint8_t>(id);
  }
  return 0;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Platform facts

KvDpmStatus kv_platform_from_info(const amd_atom::AtomLegacyIntegratedInfo& info, KvPlatform* platform) {
  if (info.crev != 8) [[unlikely]] return KvDpmStatus::BadRevision;
  KvPlatform p;
  const amd_atom::AtomFusionInfo& f = info.fusion;
  p.boot_sclk_10khz = info.boot_engine_clock_10khz;
  p.boot_uma_clock_10khz = info.boot_uma_clock_10khz;
  p.boot_nb_voltage_index = info.boot_nb_voltage;
  p.htc_temperature_limit = f.htc_tmp_limit != 0 ? f.htc_tmp_limit : kHtcLimitDefault;
  p.htc_hysteresis_limit = f.htc_hyst_limit != 0 ? f.htc_hyst_limit : kHtcHysteresisDefault;
  if (p.htc_temperature_limit <= p.htc_hysteresis_limit) [[unlikely]] return KvDpmStatus::BadLimits;
  p.nb_dpm_present = amd_atom::nb_dpm_present(info.system_config);
  p.dfs_bypass_allowed = amd_atom::dfs_bypass_allowed(f.gpu_cap_info);
  for (uint32_t i = 0; i < kKvNbPStates; ++i) {
    p.nb_pstate_memclk_10khz[i] = f.nb_pstate_memclk_10khz[i];
    p.nb_pstate_nclk_10khz[i] = f.nb_pstate_nclk_10khz[i];
  }
  // The engine-clock / voltage mapping: the entries whose clock is above the last one taken.
  const uint32_t available = f.available_sclk_count < kKvSclkMappingEntries ? f.available_sclk_count : kKvSclkMappingEntries;
  uint32_t previous = 0;
  uint8_t vid_by_index[kKvVidMappingEntries] = {};
  for (uint32_t i = 0; i < available; ++i) {
    const amd_atom::AtomAvailableSclk& a = f.available_sclk[i];
    if (a.sclk_10khz == 0) continue;
    if (a.voltage_index >= kKvVidMappingEntries || a.voltage_id > 0xFF) [[unlikely]] return KvDpmStatus::BadTable;
    if (a.sclk_10khz > previous) {
      p.sclk_mapping[p.sclk_mapping_count].sclk_10khz = a.sclk_10khz;
      p.sclk_mapping[p.sclk_mapping_count].vid_2bit = static_cast<uint8_t>(a.voltage_index);
      ++p.sclk_mapping_count;
      previous = a.sclk_10khz;
    }
    // The 2-bit to 7-bit mapping: the slot of the entry's 2-bit index gets its 7-bit VID (a later entry with the same index replaces it).
    vid_by_index[a.voltage_index] = static_cast<uint8_t>(a.voltage_id);
  }
  // Compacted: the slots that hold a VID, in index order (an index with VID 0 is a hole).
  for (uint32_t i = 0; i < kKvVidMappingEntries; ++i) {
    if (vid_by_index[i] == 0) continue;
    p.vid_mapping[p.vid_mapping_count].vid_2bit = static_cast<uint8_t>(i);
    p.vid_mapping[p.vid_mapping_count].vid_7bit = vid_by_index[i];
    ++p.vid_mapping_count;
  }
  *platform = p;
  return KvDpmStatus::Ok;
}

KvDpmOptions kv_default_options(Chip chip, uint16_t subsystem_vendor, int bapm_parameter) {
  KvDpmOptions o;
  o.nb_dpm = subsystem_vendor != kKvNoNbDpmSubsystemVendor;
  const bool kabini_like = chip == Chip::Kabini || chip == Chip::Mullins;
  o.bapm = bapm_parameter < 0 ? kabini_like : bapm_parameter != 0;
  return o;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// PowerPlay tables

KvDpmStatus kv_tables_from_powerplay(const amd_atom::AmdAtomPowerPlay& pp, allocators::IAllocator& allocator, KvTables* out) {
  UniquePointer<PowerPlayScratch> scratch = UniquePointer<PowerPlayScratch>::make(allocator);
  if (!scratch) [[unlikely]] return KvDpmStatus::NoMemory;
  KvTables t;
  auto keep = [&t](uint32_t count, uint32_t slots) {
    t.dropped += count > slots ? count - slots : 0;
    return count < slots ? count : slots;
  };
  // A missing table is an empty one; any other error is a broken BIOS.
  auto read_clock_voltage = [&](amd_atom::AtomPplibTableKind kind, KvClockVoltage* entries, uint32_t* count, bool to_mv) {
    const amd_atom::AtomError e = pp.clock_voltage_table(kind, &scratch->clock_voltage);
    if (e == amd_atom::AtomError::TableMissing) return true;
    if (e != amd_atom::AtomError::None) [[unlikely]] return false;
    *count = keep(scratch->clock_voltage.count, kKvMultimediaLevels);
    for (uint32_t i = 0; i < *count; ++i) {
      entries[i].clock_10khz = scratch->clock_voltage.records[i].clock_10khz;
      const uint16_t v = scratch->clock_voltage.records[i].voltage;
      entries[i].voltage = to_mv ? patched_mv(v) : v;
    }
    return true;
  };
  if (!read_clock_voltage(amd_atom::AtomPplibTableKind::VddcOnSclk, t.vddc_on_sclk, &t.vddc_count, false)) [[unlikely]] return KvDpmStatus::BadTable;
  if (!read_clock_voltage(amd_atom::AtomPplibTableKind::Samu, t.samu, &t.samu_count, true)) [[unlikely]] return KvDpmStatus::BadTable;
  if (!read_clock_voltage(amd_atom::AtomPplibTableKind::Acp, t.acp, &t.acp_count, true)) [[unlikely]] return KvDpmStatus::BadTable;

  amd_atom::AtomError e = pp.uvd_table(&scratch->uvd);
  if (e == amd_atom::AtomError::None) {
    t.uvd_count = keep(scratch->uvd.limit_count, kKvMultimediaLevels);
    for (uint32_t i = 0; i < t.uvd_count; ++i) {
      t.uvd[i].vclk_10khz = scratch->uvd.limits[i].vclk_10khz;
      t.uvd[i].dclk_10khz = scratch->uvd.limits[i].dclk_10khz;
      t.uvd[i].voltage_mv = patched_mv(scratch->uvd.limits[i].voltage);
    }
  } else if (e != amd_atom::AtomError::TableMissing) [[unlikely]] {
    return KvDpmStatus::BadTable;
  }
  e = pp.vce_table(&scratch->vce);
  if (e == amd_atom::AtomError::None) {
    t.vce_count = keep(scratch->vce.limit_count, kKvMultimediaLevels);
    for (uint32_t i = 0; i < t.vce_count; ++i) {
      t.vce[i].evclk_10khz = scratch->vce.limits[i].evclk_10khz;
      t.vce[i].ecclk_10khz = scratch->vce.limits[i].ecclk_10khz;
      t.vce[i].voltage_mv = patched_mv(scratch->vce.limits[i].voltage);
    }
    t.vce_state_count = keep(scratch->vce.state_count, kKvVceStates);
    for (uint32_t i = 0; i < t.vce_state_count; ++i) {
      const amd_atom::AtomPplibVceTable::State& s = scratch->vce.states[i];
      t.vce_states[i].evclk_10khz = s.evclk_10khz;
      t.vce_states[i].ecclk_10khz = s.ecclk_10khz;
      amd_atom::AtomPplibClockInfo clock;
      // The low 6 bits name the clock info (the top two are the state's P-state); its engine clock is the state's.
      if (pp.clock_info(s.clock_info_index & 0x3F, amd_atom::AtomPplibClockKind::Kaveri, &clock) != amd_atom::AtomError::None) [[unlikely]] {
        return KvDpmStatus::BadTable;
      }
      t.vce_states[i].sclk_10khz = clock.sclk_10khz;
    }
  } else if (e != amd_atom::AtomError::TableMissing) [[unlikely]] {
    return KvDpmStatus::BadTable;
  }
  *out = t;
  return KvDpmStatus::Ok;
}

KvDpmStatus kv_state_from_powerplay(const amd_atom::AmdAtomPowerPlay& pp, uint8_t ui_class, KvStateRequest* out) {
  const uint32_t states = pp.state_count();
  int32_t chosen = -1, boot = -1;
  for (uint32_t i = 0; i < states && chosen < 0; ++i) {
    amd_atom::AtomPplibState state;
    amd_atom::AtomPplibNonClockInfo info;
    if (pp.state(i, &state) != amd_atom::AtomError::None || pp.non_clock_info(state.non_clock_index, &info) != amd_atom::AtomError::None)
        [[unlikely]] {
      return KvDpmStatus::BadTable;
    }
    if (info.ui_class() == ui_class) chosen = static_cast<int32_t>(i);
    if (info.boot() && boot < 0) boot = static_cast<int32_t>(i);
  }
  const int32_t pick = chosen >= 0 ? chosen : boot;
  if (pick < 0) [[unlikely]] return KvDpmStatus::BadState;
  amd_atom::AtomPplibState state;
  amd_atom::AtomPplibNonClockInfo info;
  if (pp.state(static_cast<uint32_t>(pick), &state) != amd_atom::AtomError::None ||
      pp.non_clock_info(state.non_clock_index, &info) != amd_atom::AtomError::None) [[unlikely]] {
    return KvDpmStatus::BadTable;
  }
  KvStateRequest r;
  const uint32_t levels = state.level_count < kKvMaxStateLevels ? state.level_count : kKvMaxStateLevels;
  for (uint32_t i = 0; i < levels; ++i) {
    amd_atom::AtomPplibClockInfo clock;
    if (pp.clock_info(state.clock_indices[i], amd_atom::AtomPplibClockKind::Kaveri, &clock) != amd_atom::AtomError::None) [[unlikely]] {
      return KvDpmStatus::BadTable;
    }
    r.levels[i] = {clock.sclk_10khz, clock.vddc_index};
  }
  r.level_count = levels;
  if (r.level_count == 0) [[unlikely]] return KvDpmStatus::BadState;
  r.vclk_10khz = info.vclk;
  r.dclk_10khz = info.dclk;
  r.battery_ui_class = info.ui_class() == kKvUiBattery;
  *out = r;
  return KvDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Levels and states

void kv_encode_graphics_level(const KvGraphicsLevel& l, ByteView out) {
  out.fill(0);
  put_be32(out, glevel::kMinVddNb, l.min_vdd_nb_mv);
  put_be32(out, glevel::kSclkFrequency, l.sclk_10khz);
  out[glevel::kVid] = l.vid;
  out[glevel::kVidOffset] = l.vid_offset;
  put_be16(out, glevel::kAT, l.at);
  out[glevel::kPowerThrottle] = l.power_throttle;
  out[glevel::kGnbSlow] = l.gnb_slow;
  out[glevel::kForceNbPs1] = l.force_nb_ps1;
  out[glevel::kSclkDid] = l.sclk_did;
  out[glevel::kDisplayWatermark] = l.display_watermark;
  out[glevel::kEnabledForActivity] = l.enabled_for_activity;
  out[glevel::kEnabledForThrottle] = l.enabled_for_throttle;
  out[glevel::kUpH] = l.up_h;
  out[glevel::kDownH] = l.down_h;
  out[glevel::kVoltageDownH] = l.voltage_down_h;
  out[glevel::kDeepSleepDivId] = l.deep_sleep_div_id;
  out[glevel::kClkBypassCntl] = l.clk_bypass_cntl;
}

KvDpmStatus kv_adjust_state(Chip chip, const KvPlatform& platform, const KvTables& tables, const KvDpmOptions& options,
                            const KvStateRequest& request, KvAdjustedState* out) {
  if (request.level_count == 0 || request.level_count > kKvMaxStateLevels) [[unlikely]] return KvDpmStatus::BadState;
  if (request.vce_active && request.vce_state >= tables.vce_state_count) [[unlikely]] return KvDpmStatus::BadState;
  KvAdjustedState s;
  s.level_count = request.level_count;
  for (uint32_t i = 0; i < s.level_count; ++i) s.levels[i] = request.levels[i];
  // Step 1.
  if (request.vce_active) {
    s.evclk_10khz = tables.vce_states[request.vce_state].evclk_10khz;
    s.ecclk_10khz = tables.vce_states[request.vce_state].ecclk_10khz;
  }
  // The AC limits of 6.1: the engine clock of the last mapping entry, NB P-state 0's memory clock.
  const uint32_t ac_sclk = platform.sclk_mapping_count != 0 ? platform.sclk_mapping[platform.sclk_mapping_count - 1].sclk_10khz : 0;
  const uint32_t ac_mclk = platform.nb_pstate_memclk_10khz[0];
  const bool dependency = tables.vddc_count != 0;
  auto entry_clock = [&](uint32_t i) { return dependency ? tables.vddc_on_sclk[i].clock_10khz : platform.sclk_mapping[i].sclk_10khz; };
  const uint32_t entries = dependency ? tables.vddc_count : platform.sclk_mapping_count;
  // Steps 2-4.
  uint32_t floor = kKvFloorEngineClock;
  if (options.stable_pstate) {
    const uint32_t target = static_cast<uint32_t>(uint64_t{ac_sclk} * 75 / 100);
    floor = target;
    // Snapped down to the highest entry at or below 75 %. (radeon then takes entry 0 for any match above index 0, section 7; the entry that
    // matched is what the search is for.)
    for (uint32_t i = entries; i-- > 0;) {
      if (entry_clock(i) <= target) {
        floor = entry_clock(i);
        break;
      }
    }
  }
  if (request.vce_active) {
    const uint32_t vce_sclk = tables.vce_states[request.vce_state].sclk_10khz;
    floor = vce_sclk > floor ? vce_sclk : floor;
  }
  // Step 5.
  for (uint32_t i = 0; i < s.level_count; ++i) s.levels[i].sclk_10khz = s.levels[i].sclk_10khz < floor ? floor : s.levels[i].sclk_10khz;
  // Step 6: with a high-voltage limit, a level above it gets the clock of the highest entry within it (entry 0 when none is). A voltage index
  // is a VID with the dependency table and a 2-bit index into the VID mapping without it.
  if (options.high_voltage_mv != 0 && entries != 0) {
    auto index_mv = [&](uint32_t index) {
      if (dependency) return kv_vid_to_mv(index);
      uint32_t vid = 0;
      for (uint32_t m = 0; m < platform.vid_mapping_count; ++m) {
        if (platform.vid_mapping[m].vid_2bit == index) vid = platform.vid_mapping[m].vid_7bit;
      }
      return kv_vid_to_mv(vid);
    };
    uint32_t limit = 0;
    for (uint32_t i = entries; i-- > 0;) {
      const uint32_t index = dependency ? tables.vddc_on_sclk[i].voltage : platform.sclk_mapping[i].vid_2bit;
      if (index_mv(index) <= options.high_voltage_mv) {
        limit = i;
        break;
      }
    }
    for (uint32_t i = 0; i < s.level_count; ++i) {
      if (index_mv(s.levels[i].vddc_index) > options.high_voltage_mv) s.levels[i].sclk_10khz = entry_clock(limit);
    }
  }
  // Step 7.
  s.need_dfs_bypass = true;
  s.video_running = (request.vclk_10khz | request.dclk_10khz | s.evclk_10khz | s.ecclk_10khz) != 0;
  s.battery = request.battery_ui_class;
  // 6.6: the NB P-state indices.
  if (chip == Chip::Kabini || chip == Chip::Mullins) {
    s.nb = {1, 0, 1, 0};
  } else {
    s.nb = {3, 0, 3, 0};
    if (platform.nb_dpm_present) {
      const bool force_high = ac_mclk >= platform.nb_pstate_memclk_10khz[3] || s.video_running || request.active_crtcs >= 3 ||
                              options.disable_nb_ps3_on_battery;
      s.nb.dpm0_pg_lo = force_high ? 2 : 3;
      s.nb.dpm0_pg_hi = 2;
      s.nb.dpmx_lo = force_high ? 2 : 3;
      s.nb.dpmx_hi = 2;
    }
  }
  *out = s;
  return KvDpmStatus::Ok;
}

KvValidRange kv_valid_range(ArrayView<const KvGraphicsLevel> levels, uint32_t count, const KvAdjustedState& state) {
  KvValidRange r;
  if (count == 0 || count > levels.size() || state.level_count == 0) [[unlikely]] return r;
  const uint32_t low = state.levels[0].sclk_10khz, high = state.levels[state.level_count - 1].sclk_10khz;
  r.lowest = count - 1;
  for (uint32_t i = 0; i < count; ++i) {
    if (levels[i].sclk_10khz >= low) {
      r.lowest = i;
      break;
    }
  }
  r.highest = 0;
  for (uint32_t i = count - 1; i > 0; --i) {
    if (levels[i].sclk_10khz <= high) {
      r.highest = i;
      break;
    }
  }
  if (r.lowest > r.highest) {
    // The one closer to the request (signed distances: the request may lie on either side of a level).
    const int64_t below = int64_t{low} - int64_t{levels[r.highest].sclk_10khz};
    const int64_t above = int64_t{levels[r.lowest].sclk_10khz} - int64_t{high};
    if (below > above) {
      r.highest = r.lowest;
    } else {
      r.lowest = r.highest;
    }
  }
  return r;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// AmdSiKvDpm

AmdSiKvDpm::AmdSiKvDpm(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, IAmdSiClockDividers& dividers, IAmdSiKvEngineHooks* hooks)
    : access_(access), smc_(smc), chip_(chip), dividers_(dividers), hooks_(hooks) {}

KvDpmStatus AmdSiKvDpm::send(uint32_t message) {
  if (!smu_accepted(smc_.send(message))) [[unlikely]] return KvDpmStatus::SmcFailed;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::send(uint32_t message, uint32_t argument) {
  if (!smu_accepted(smc_.send(message, argument))) [[unlikely]] return KvDpmStatus::SmcFailed;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::write_table(uint32_t offset, ConstByteView bytes) {
  if (offset > 0xFFFFFFFFu - dpm_table_) [[unlikely]] return KvDpmStatus::SmcFailed;
  if (smc_.write_ram_bytes(dpm_table_ + offset, bytes) != SmcStatus::Ok) [[unlikely]] return KvDpmStatus::SmcFailed;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::write_table_u8(uint32_t offset, uint8_t value) { return write_table(offset, ConstByteView(&value, 1)); }

KvDpmStatus AmdSiKvDpm::write_table_u16(uint32_t offset, uint16_t value) {
  uint8_t bytes[2];
  put_be16(ByteView(bytes, 2), 0, value);
  return write_table(offset, ConstByteView(bytes, 2));
}

KvDpmStatus AmdSiKvDpm::write_table_u32(uint32_t offset, uint32_t value) {
  uint8_t bytes[4];
  put_be32(ByteView(bytes, 4), 0, value);
  return write_table(offset, ConstByteView(bytes, 4));
}

uint32_t AmdSiKvDpm::two_bit_to_mv(uint32_t vid_2bit) const {
  // Section 3 step 4: with the dependency table the 2-bit index selects its entry (the last one past its end); otherwise the mapping entry
  // with that index (the last one when none has it).
  if (tables_.vddc_count != 0) {
    const uint32_t i = vid_2bit < tables_.vddc_count ? vid_2bit : tables_.vddc_count - 1;
    return kv_vid_to_mv(tables_.vddc_on_sclk[i].voltage);
  }
  if (platform_.vid_mapping_count == 0) [[unlikely]] return 0;
  for (uint32_t i = 0; i < platform_.vid_mapping_count; ++i) {
    if (platform_.vid_mapping[i].vid_2bit == vid_2bit) return kv_vid_to_mv(platform_.vid_mapping[i].vid_7bit);
  }
  return kv_vid_to_mv(platform_.vid_mapping[platform_.vid_mapping_count - 1].vid_7bit);
}

uint32_t AmdSiKvDpm::seven_to_two_bit(uint32_t vid_7bit) const {
  // kv_convert_vid7_to_vid2 with the dependency table: the index of its entry with that VID, the last when none has it.
  for (uint32_t i = 0; i < tables_.vddc_count; ++i) {
    if (tables_.vddc_on_sclk[i].voltage == vid_7bit) return i;
  }
  return tables_.vddc_count != 0 ? tables_.vddc_count - 1 : 0;
}

KvDpmStatus AmdSiKvDpm::read_firmware_header() {
  uint32_t dpm = 0, soft = 0;
  if (smc_.smu7_header_word(Smu7HeaderField::DpmTable, &dpm) != SmcStatus::Ok ||
      smc_.smu7_header_word(Smu7HeaderField::SoftRegisters, &soft) != SmcStatus::Ok) [[unlikely]] {
    return KvDpmStatus::SmcFailed;
  }
  // A table that does not fit the SMU RAM, or is not word aligned, is no table.
  if (dpm == 0 || (dpm & 3) != 0 || dpm > smc_.ram_limit() || smc_.ram_limit() - dpm < table::kSize) [[unlikely]] return KvDpmStatus::NoFirmwareTable;
  if (soft == 0) [[unlikely]] return KvDpmStatus::NoFirmwareTable;
  dpm_table_ = dpm;
  soft_registers_ = soft;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::init_graphics_levels() {
  for (KvGraphicsLevel& l : levels_) l = KvGraphicsLevel{};
  level_count_ = 0;
  const bool dependency = tables_.vddc_count != 0;
  const uint32_t entries = dependency ? tables_.vddc_count : platform_.sclk_mapping_count;
  if (entries == 0) [[unlikely]] return KvDpmStatus::NoLevels;
  for (uint32_t i = 0; i < entries && i < kKvGraphicsLevels; ++i) {
    const uint32_t clock = dependency ? tables_.vddc_on_sclk[i].clock_10khz : platform_.sclk_mapping[i].sclk_10khz;
    const uint32_t vid_2bit = dependency ? seven_to_two_bit(tables_.vddc_on_sclk[i].voltage) : platform_.sclk_mapping[i].vid_2bit;
    const uint32_t entry_mv = dependency ? kv_vid_to_mv(tables_.vddc_on_sclk[i].voltage) : two_bit_to_mv(vid_2bit);
    if (options_.high_voltage_mv != 0 && entry_mv > options_.high_voltage_mv) break;   // step 2
    uint32_t divider = 0;
    if (!dividers_.post_divider(clock, &divider) || divider > 0xFF) [[unlikely]] return KvDpmStatus::NoDivider;
    KvGraphicsLevel& l = levels_[i];
    l.sclk_10khz = clock;
    l.sclk_did = static_cast<uint8_t>(divider);
    l.min_vdd_nb_mv = two_bit_to_mv(vid_2bit);
    l.voltage_down_h = 0;
    l.at = static_cast<uint16_t>(kKvActivityTarget);
    l.enabled_for_throttle = 1;
    ++level_count_;
  }
  if (level_count_ == 0) [[unlikely]] return KvDpmStatus::NoLevels;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::upload_graphics_levels() {
  uint8_t bytes[kKvGraphicsLevels * glevel::kSize];
  for (uint32_t i = 0; i < kKvGraphicsLevels; ++i) kv_encode_graphics_level(levels_[i], ByteView(bytes + i * glevel::kSize, glevel::kSize));
  const KvDpmStatus s = write_table(table::kGraphicsLevel, ConstByteView(bytes, sizeof(bytes)));
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  return write_table_u8(table::kGraphicsDpmLevelCount, static_cast<uint8_t>(level_count_));
}

KvDpmStatus AmdSiKvDpm::populate_multimedia_tables() {
  const bool bypass = platform_.dfs_bypass_allowed;
  auto divider_of = [this](uint32_t clock, uint8_t* out) {
    uint32_t d = 0;
    if (!dividers_.post_divider(clock, &d) || d > 0xFF) [[unlikely]] return false;
    *out = static_cast<uint8_t>(d);
    return true;
  };
  auto high_voltage_stop = [this](uint32_t mv) { return options_.high_voltage_mv != 0 && options_.high_voltage_mv < mv; };
  // UVD.
  if (tables_.uvd_count != 0) {
    uint8_t bytes[kKvMultimediaLevels * uvdl::kSize] = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < tables_.uvd_count; ++i) {
      const KvUvdEntry& e = tables_.uvd[i];
      if (high_voltage_stop(e.voltage_mv)) break;
      ByteView l(bytes + i * uvdl::kSize, uvdl::kSize);
      put_be32(l, uvdl::kVclkFrequency, e.vclk_10khz);
      put_be32(l, uvdl::kDclkFrequency, e.dclk_10khz);
      put_be16(l, uvdl::kMinVddNb, e.voltage_mv);
      l[uvdl::kVClkBypassCntl] = bypass ? kv_multimedia_bypass_code(e.vclk_10khz) : 0;
      l[uvdl::kDClkBypassCntl] = bypass ? kv_multimedia_bypass_code(e.dclk_10khz) : 0;
      if (!divider_of(e.vclk_10khz, &l[uvdl::kVclkDivider]) || !divider_of(e.dclk_10khz, &l[uvdl::kDclkDivider])) [[unlikely]] return KvDpmStatus::NoDivider;
      ++count;
    }
    KvDpmStatus s = write_table_u8(table::kUvdLevelCount, static_cast<uint8_t>(count));
    if (s == KvDpmStatus::Ok) s = write_table_u8(table::kUVDInterval, 1);
    if (s == KvDpmStatus::Ok) s = write_table(table::kUvdLevel, ConstByteView(bytes, sizeof(bytes)));
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  // VCE, SAMU, ACP: SMU7_Fusion_ExtClkLevel.
  struct Ext {
    uint32_t clock;
    uint16_t mv;
  };
  auto ext_table = [&](const Ext* entries, uint32_t n, bool with_bypass, bool stop_at_limit, uint32_t level_at, uint32_t count_at,
                       uint32_t interval_at) {
    uint8_t bytes[kKvMultimediaLevels * extl::kSize] = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; ++i) {
      if (stop_at_limit && high_voltage_stop(entries[i].mv)) break;
      ByteView l(bytes + i * extl::kSize, extl::kSize);
      put_be32(l, extl::kFrequency, entries[i].clock);
      put_be16(l, extl::kMinVoltage, entries[i].mv);
      l[extl::kClkBypassCntl] = with_bypass && bypass ? kv_multimedia_bypass_code(entries[i].clock) : 0;
      if (!divider_of(entries[i].clock, &l[extl::kDivider])) [[unlikely]] return KvDpmStatus::NoDivider;
      ++count;
    }
    KvDpmStatus s = write_table_u8(count_at, static_cast<uint8_t>(count));
    if (s == KvDpmStatus::Ok) s = write_table_u8(interval_at, 1);
    if (s == KvDpmStatus::Ok) s = write_table(level_at, ConstByteView(bytes, sizeof(bytes)));
    return s;
  };
  Ext entries[kKvMultimediaLevels];
  if (tables_.vce_count != 0) {
    for (uint32_t i = 0; i < tables_.vce_count; ++i) entries[i] = {tables_.vce[i].evclk_10khz, tables_.vce[i].voltage_mv};
    const KvDpmStatus s = ext_table(entries, tables_.vce_count, true, true, table::kVceLevel, table::kVceLevelCount, table::kVCEInterval);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  if (tables_.samu_count != 0) {
    for (uint32_t i = 0; i < tables_.samu_count; ++i) entries[i] = {tables_.samu[i].clock_10khz, tables_.samu[i].voltage};
    const KvDpmStatus s = ext_table(entries, tables_.samu_count, true, true, table::kSamuLevel, table::kSamuLevelCount, table::kSAMUInterval);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  if (tables_.acp_count != 0) {
    for (uint32_t i = 0; i < tables_.acp_count; ++i) entries[i] = {tables_.acp[i].clock_10khz, tables_.acp[i].voltage};
    // No bypass and no high-voltage stop for ACP (6.3).
    const KvDpmStatus s = ext_table(entries, tables_.acp_count, false, false, table::kAcpLevel, table::kAcpLevelCount, table::kACPInterval);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::enable(const KvPlatform& platform, const KvTables& tables, const KvDpmOptions& options) {
  if (!is_kv_family(chip_)) [[unlikely]] return KvDpmStatus::NotApu;
  kernel::ScopedMutex lock(mutex_);
  platform_ = platform;
  tables_ = tables;
  options_ = options;
  enabled_ = false;
  uvd_gated_ = vce_gated_ = samu_gated_ = acp_gated_ = false;
  nb_dpm_enabled_ = false;
  cac_enabled_ = false;
  current_ = KvAdjustedState{};
  // 1. The firmware header.
  KvDpmStatus s = read_firmware_header();
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  // 2. FPS limits.
  if (options_.fps_cap) {
    s = write_table_u16(table::kFpsHighT, kKvFpsHigh);
    if (s == KvDpmStatus::Ok) s = write_table_u16(table::kFpsLowT, kKvFpsLow);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  // 3. Graphics levels.
  s = init_graphics_levels();
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  // 4. Boot level: from the top, the first level at the boot engine clock, or level 0.
  uint32_t boot = level_count_ - 1;
  while (boot > 0 && levels_[boot].sclk_10khz != platform_.boot_sclk_10khz) --boot;
  boot_level_ = static_cast<uint8_t>(boot);
  levels_[boot].enabled_for_activity = 1;
  // 5. DFS bypass per level.
  for (uint32_t i = 0; i < level_count_; ++i) {
    levels_[i].clk_bypass_cntl = platform_.dfs_bypass_allowed ? kv_graphics_bypass_code(levels_[i].sclk_10khz) : 0;
  }
  // 6, 7.
  s = upload_graphics_levels();
  if (s == KvDpmStatus::Ok) s = populate_multimedia_tables();
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  // 8, 9.
  access_.smc_write(g7::kCgFtv0, kKvVoltageChange);
  (void)access_.smc_update(g7::kSclkPwrmgtCntl,
                           g7::kSclkPwrmgtCntl_ResetSclkCnt.mask() | g7::kSclkPwrmgtCntl_ResetBusyCnt.mask() | g7::kSclkPwrmgtCntl_DynamicPmEn.mask(),
                           g7::kSclkPwrmgtCntl_DynamicPmEn.mask());
  // 10.
  if (options_.auto_thermal_throttling) s = write_table_u8(table::kGraphicsThermThrottleEnable, 1);
  if (s == KvDpmStatus::Ok) s = write_table_u8(table::kGraphicsVoltageChangeEnable, 1);
  if (s == KvDpmStatus::Ok) s = write_table_u8(table::kGraphicsInterval, 1);
  if (s == KvDpmStatus::Ok) s = write_table_u8(table::kGraphicsBootLevel, boot_level_);
  // 11, 12.
  if (s == KvDpmStatus::Ok) s = send(msg::kEnableULV);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  s = send(msg::kDPM_Enable);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  // 13: DIDT is off on these chips (no ramping caps); CAC with its cap.
  if (options_.cac) {
    s = send(msg::kEnableCac);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
    cac_enabled_ = true;
  }
  // 14, 15.
  acp_boot_level_ = kKvAcpBootLevelUnknown;
  s = send(msg::kDisableBAPM);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  // The state now in effect is the boot level.
  current_.level_count = 1;
  current_.levels[0].sclk_10khz = levels_[boot_level_].sclk_10khz;
  range_ = {boot_level_, boot_level_};
  enabled_ = true;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::set_thermal_range_locked(int32_t low_milli, int32_t high_milli) {
  int32_t low = 0, high = 255 * 1000;
  low = low_milli > low ? low_milli : low;
  high = high_milli < high ? high_milli : high;
  if (high < low) [[unlikely]] return KvDpmStatus::BadRange;
  // The fields are 8 bits: 49 + 255 degrees does not fit, so a code above 255 is held at 255 (radeon lets it spill into the next field).
  uint32_t inth = static_cast<uint32_t>(49 + high / 1000), intl = static_cast<uint32_t>(49 + low / 1000);
  inth = inth > 0xFF ? 0xFF : inth;
  intl = intl > 0xFF ? 0xFF : intl;
  (void)access_.smc_update(g7::kCgThermalIntCtrl, g7::kCgThermalIntCtrl_DigThermInthMask | g7::kCgThermalIntCtrl_DigThermIntlMask,
                           (inth << g7::kCgThermalIntCtrl_DigThermInthShift) | (intl << g7::kCgThermalIntCtrl_DigThermIntlShift));
  return KvDpmStatus::Ok;
}

bool AmdSiKvDpm::snapshot(KvAdjustedState* state, KvPlatform* platform) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return false;
  *state = current_;
  *platform = platform_;
  return true;
}

bool AmdSiKvDpm::dpm_running() {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

bool AmdSiKvDpm::current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return false;
  const uint32_t index = g7::kTargetAndCurrentProfileIndex_CurrSclkIndex.take(access_.smc_read(g7::kTargetAndCurrentProfileIndex));
  *sclk_10khz = index < level_count_ ? levels_[index].sclk_10khz : 0;
  *mclk_10khz = platform_.boot_uma_clock_10khz;
  return true;
}

// 15.5: SMC 0xC0300E0C, degrees C = value / 8 - 49 (AmdSiSmc).
bool AmdSiKvDpm::temperature(int32_t* millicelsius) {
  *millicelsius = smc_.temperature_millicelsius();
  return true;
}

KvDpmStatus AmdSiKvDpm::set_thermal_range(int32_t low_milli, int32_t high_milli) {
  kernel::ScopedMutex lock(mutex_);
  return set_thermal_range_locked(low_milli, high_milli);
}

void AmdSiKvDpm::enable_thermal_interrupt_locked(bool enable) {
  // The drivers set the bits named THERM_INTH_MASK / THERM_INTL_MASK to enable the interrupt (section 7).
  const uint32_t bits = g7::kCgThermalIntCtrl_ThermInthMask.mask() | g7::kCgThermalIntCtrl_ThermIntlMask.mask();
  (void)access_.smc_update(g7::kCgThermalIntCtrl, bits, enable ? bits : 0);
}

void AmdSiKvDpm::enable_thermal_interrupt(bool enable) {
  kernel::ScopedMutex lock(mutex_);
  enable_thermal_interrupt_locked(enable);
}

KvDpmStatus AmdSiKvDpm::late_enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  if (options_.thermal_interrupt) {
    const KvDpmStatus s = set_thermal_range_locked(kKvThermalLowMilli, kKvThermalHighMilli);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
    enable_thermal_interrupt_locked(true);
  }
  KvDpmStatus s = powergate_acp_locked(true);
  if (s == KvDpmStatus::Ok) s = powergate_samu_locked(true);
  if (s == KvDpmStatus::Ok) s = powergate_vce_locked(true);
  if (s == KvDpmStatus::Ok) s = powergate_uvd_locked(true);
  return s;
}

KvDpmStatus AmdSiKvDpm::enable_nb_dpm(bool enable) {
  if (!options_.nb_dpm || nb_dpm_enabled_ == enable) return KvDpmStatus::Ok;
  const KvDpmStatus s = send(enable ? msg::kNBDPM_Enable : msg::kNBDPM_Disable);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  nb_dpm_enabled_ = enable;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::disable() {
  if (!is_kv_family(chip_)) [[unlikely]] return KvDpmStatus::NotApu;
  kernel::ScopedMutex lock(mutex_);
  KvDpmStatus first = KvDpmStatus::Ok;
  auto note = [&first](KvDpmStatus s) {
    if (first == KvDpmStatus::Ok) first = s;
  };
  // 1.
  note(send(msg::kDisableBAPM));
  if (chip_ == Chip::Mullins) note(enable_nb_dpm(false));
  // 2.
  note(powergate_acp_locked(false));
  note(powergate_samu_locked(false));
  note(powergate_vce_locked(false));
  note(powergate_uvd_locked(false));
  // 3: CAC off (DIDT never on).
  if (cac_enabled_) {
    const KvDpmStatus s = send(msg::kDisableCac);
    note(s);
    cac_enabled_ = s != KvDpmStatus::Ok;
  }
  // 4-7.
  access_.smc_write(g7::kCgFtv0, 0);
  note(send(msg::kDPM_Disable));
  note(send(msg::kDisableULV));
  const uint32_t reset = g7::kSclkPwrmgtCntl_ResetSclkCnt.mask() | g7::kSclkPwrmgtCntl_ResetBusyCnt.mask();
  (void)access_.smc_update(g7::kSclkPwrmgtCntl, reset, reset);
  enable_thermal_interrupt_locked(false);
  enabled_ = false;
  return first;
}

KvDpmStatus AmdSiKvDpm::enabled_mask(uint32_t* mask) {
  const KvDpmStatus s = send(msg::kSCLKDPM_GetEnabledMask);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  *mask = smc_.reply_argument();
  return KvDpmStatus::Ok;
}

uint32_t AmdSiKvDpm::valid_mask() const {
  uint32_t mask = 0;
  for (uint32_t i = range_.lowest; i <= range_.highest && i < kKvGraphicsLevels; ++i) mask |= 1u << i;
  return mask;
}

KvDpmStatus AmdSiKvDpm::force_locked(KvForcedLevel level) {
  if (level == KvForcedLevel::Auto) return kabini_like() ? send(msg::kNoForcedLevel) : send(msg::kSCLKDPM_SetEnabledMask, valid_mask());
  uint32_t mask = 0;
  const KvDpmStatus s = enabled_mask(&mask);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  mask &= (1u << kKvGraphicsLevels) - 1;
  if (mask == 0) [[unlikely]] return KvDpmStatus::NoEnabledLevel;
  const uint32_t index = level == KvForcedLevel::High ? 31 - static_cast<uint32_t>(__builtin_clz(mask)) : static_cast<uint32_t>(__builtin_ctz(mask));
  return kabini_like() ? send(msg::kDPM_ForceState, index) : send(msg::kSCLKDPM_SetEnabledMask, 1u << index);
}

KvDpmStatus AmdSiKvDpm::force_level(KvForcedLevel level) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  return force_locked(level);
}

KvDpmStatus AmdSiKvDpm::update_vce(const KvAdjustedState& next) {
  if (next.evclk_10khz != 0 && current_.evclk_10khz == 0) {
    KvDpmStatus s = powergate_vce_locked(false);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
    if (hooks_ != nullptr) hooks_->vce_clock_gating(false);
    if (options_.stable_pstate) {
      vce_boot_level_ = static_cast<uint8_t>(tables_.vce_count != 0 ? tables_.vce_count - 1 : 0);
    } else {
      // The first entry at or above the encode clock; the last when none reaches it (radeon would point one past the table, section 7).
      uint32_t i = 0;
      while (i < tables_.vce_count && tables_.vce[i].evclk_10khz < next.evclk_10khz) ++i;
      vce_boot_level_ = static_cast<uint8_t>(i < tables_.vce_count ? i : (tables_.vce_count != 0 ? tables_.vce_count - 1 : 0));
    }
    s = write_table_u8(table::kVceBootLevel, vce_boot_level_);
    if (s == KvDpmStatus::Ok && options_.stable_pstate) s = send(msg::kVCEDPM_SetEnabledMask, 1u << vce_boot_level_);
    if (s == KvDpmStatus::Ok) s = send(msg::kVCEDPM_Enable);
    return s;
  }
  if (next.evclk_10khz == 0 && current_.evclk_10khz != 0) {
    const KvDpmStatus s = send(msg::kVCEDPM_Disable);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
    if (hooks_ != nullptr) hooks_->vce_clock_gating(true);
    return powergate_vce_locked(true);
  }
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::set_power_state(const KvStateRequest& request) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  KvAdjustedState next;
  KvDpmStatus s = kv_adjust_state(chip_, platform_, tables_, options_, request, &next);
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  // BAPM by the power source.
  if (options_.bapm) {
    s = send(request.ac_power ? msg::kEnableBAPM : msg::kDisableBAPM);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  // 6.5: the valid range.
  range_ = kv_valid_range(ArrayView<const KvGraphicsLevel>(levels_), level_count_, next);
  // DFS bypass into the boot level's ClkBypassCntl.
  if (platform_.dfs_bypass_allowed) {
    const uint8_t code = next.need_dfs_bypass ? levels_[boot_level_].clk_bypass_cntl : 0;
    s = write_table_u8(table::kGraphicsLevel + boot_level_ * glevel::kSize + glevel::kClkBypassCntl, code);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  // Deep sleep.
  for (uint32_t i = range_.lowest; i <= range_.highest; ++i) {
    levels_[i].deep_sleep_div_id = kv_deep_sleep_divider_id(levels_[i].sclk_10khz, options_.deep_sleep);
  }
  // 6.6: the NB settings of the valid levels.
  for (uint32_t i = range_.lowest; i <= range_.highest; ++i) {
    levels_[i].gnb_slow = 1;
    levels_[i].force_nb_ps1 = 0;
    levels_[i].up_h = 0;
  }
  const uint32_t ac_mclk = platform_.nb_pstate_memclk_10khz[0];
  if (kabini_like()) {
    if (platform_.nb_dpm_present) {
      const bool force_high = ac_mclk >= platform_.nb_pstate_memclk_10khz[3] || request.active_crtcs >= 3 || next.video_running;
      if (force_high) {
        for (uint32_t i = range_.lowest; i <= range_.highest; ++i) levels_[i].gnb_slow = 0;
      } else {
        if (next.battery) levels_[0].force_nb_ps1 = 1;
        for (uint32_t i = 1; i <= 4; ++i) levels_[i].gnb_slow = 0;
      }
    }
  } else if (platform_.nb_dpm_present && next.battery) {
    KvGraphicsLevel& low = levels_[range_.lowest];
    low.up_h = kKvKaveriBatteryUpH;
    low.gnb_slow = 0;
    low.force_nb_ps1 = range_.highest != range_.lowest ? 1 : 0;
  }
  // Watermarks.
  for (uint32_t i = range_.lowest; i <= range_.highest; ++i) levels_[i].display_watermark = i == range_.highest ? 1 : 0;
  // Enabled for activity: the valid range only (section 3 step 6).
  for (uint32_t i = 0; i < kKvGraphicsLevels; ++i) levels_[i].enabled_for_activity = i >= range_.lowest && i <= range_.highest ? 1 : 0;

  if (kabini_like()) {
    s = force_locked(KvForcedLevel::Low);
    if (s == KvDpmStatus::Ok) s = upload_graphics_levels();
    if (s == KvDpmStatus::Ok) s = send(msg::kNoForcedLevel);
    if (s == KvDpmStatus::Ok) s = send(msg::kSCLKDPM_SetEnabledMask, valid_mask());
    if (s == KvDpmStatus::Ok) s = force_locked(KvForcedLevel::Low);
    if (s == KvDpmStatus::Ok) s = send(msg::kNoForcedLevel);
    if (s == KvDpmStatus::Ok) s = update_vce(next);
    if (s == KvDpmStatus::Ok && options_.sclk_throttle_low_notification) s = write_table_u32(table::kLowSclkInterruptT, options_.low_sclk_interrupt_10khz);
    if (s == KvDpmStatus::Ok && chip_ == Chip::Mullins) s = enable_nb_dpm(true);
  } else {
    s = send(msg::kSCLKDPM_FreezeLevel);
    if (s == KvDpmStatus::Ok) s = upload_graphics_levels();
    if (s == KvDpmStatus::Ok && platform_.nb_dpm_present) access_.smc_write(g7::kNbDpmConfig1, kv_nb_dpm_config(next.nb));
    if (s == KvDpmStatus::Ok) s = send(msg::kSCLKDPM_UnfreezeLevel);
    if (s == KvDpmStatus::Ok) s = send(msg::kSCLKDPM_SetEnabledMask, valid_mask());
    if (s == KvDpmStatus::Ok) s = update_vce(next);
    if (s == KvDpmStatus::Ok && !options_.stable_pstate) {
      // The ACP boot level is always entry 0 (the first clock >= 0); sent when it changed.
      const uint8_t acp = 0;
      if (acp != acp_boot_level_) {
        s = send(msg::kACPDPM_SetEnabledMask, 1u << acp);
        if (s == KvDpmStatus::Ok) acp_boot_level_ = acp;
      }
    }
    if (s == KvDpmStatus::Ok && options_.sclk_throttle_low_notification) s = write_table_u32(table::kLowSclkInterruptT, options_.low_sclk_interrupt_10khz);
    if (s == KvDpmStatus::Ok) s = enable_nb_dpm(true);
  }
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  current_ = next;
  return KvDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 6.4 multimedia power gating

KvDpmStatus AmdSiKvDpm::powergate_uvd_locked(bool gate) {
  if (uvd_gated_ == gate) return KvDpmStatus::Ok;
  KvDpmStatus s = KvDpmStatus::Ok;
  if (gate) {
    if (options_.uvd_power_gating && hooks_ != nullptr) {
      hooks_->uvd_stop();
      hooks_->uvd_clock_gating(false);
    }
    s = send(msg::kUVDDPM_Disable);
    if (s == KvDpmStatus::Ok && options_.uvd_power_gating) s = send(msg::kUVDPowerOFF);
  } else {
    if (options_.uvd_power_gating) {
      s = send(msg::kUVDPowerON);
      if (s == KvDpmStatus::Ok && hooks_ != nullptr) {
        if (!hooks_->uvd_start()) [[unlikely]] return KvDpmStatus::SmcFailed;
        hooks_->uvd_clock_gating(true);
      }
    }
    if (s == KvDpmStatus::Ok) {
      uvd_boot_level_ = static_cast<uint8_t>(tables_.uvd_count != 0 ? tables_.uvd_count - 1 : 0);
      const uint32_t mask = !options_.uvd_dpm || options_.stable_pstate ? 1u << uvd_boot_level_ : 0x1Fu;
      s = write_table_u8(table::kUvdBootLevel, uvd_boot_level_);
      if (s == KvDpmStatus::Ok) s = send(msg::kUVDDPM_SetEnabledMask, mask);
      if (s == KvDpmStatus::Ok) s = send(msg::kUVDDPM_Enable);
    }
  }
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  uvd_gated_ = gate;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::powergate_vce_locked(bool gate) {
  if (vce_gated_ == gate) return KvDpmStatus::Ok;
  if (options_.vce_power_gating) {
    const KvDpmStatus s = send(gate ? msg::kVCEPowerOFF : msg::kVCEPowerON);
    if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  }
  vce_gated_ = gate;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::powergate_samu_locked(bool gate) {
  if (samu_gated_ == gate) return KvDpmStatus::Ok;
  KvDpmStatus s = KvDpmStatus::Ok;
  if (gate) {
    s = send(msg::kSAMUDPM_Disable);
    if (s == KvDpmStatus::Ok && options_.samu_power_gating) s = send(msg::kSAMPowerOFF);
  } else {
    if (options_.samu_power_gating) s = send(msg::kSAMPowerON);
    if (s == KvDpmStatus::Ok) {
      samu_boot_level_ = static_cast<uint8_t>(options_.stable_pstate && tables_.samu_count != 0 ? tables_.samu_count - 1 : 0);
      s = write_table_u8(table::kSamuBootLevel, samu_boot_level_);
      if (s == KvDpmStatus::Ok && options_.stable_pstate) s = send(msg::kSAMUDPM_SetEnabledMask, 1u << samu_boot_level_);
      if (s == KvDpmStatus::Ok) s = send(msg::kSAMUDPM_Enable);
    }
  }
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  samu_gated_ = gate;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::powergate_acp_locked(bool gate) {
  // Every ACP gating call returns at once on Kabini and Mullins.
  if (kabini_like() || acp_gated_ == gate) return KvDpmStatus::Ok;
  KvDpmStatus s = KvDpmStatus::Ok;
  if (gate) {
    s = send(msg::kACPDPM_Disable);
    if (s == KvDpmStatus::Ok && options_.acp_power_gating) s = send(msg::kACPPowerOFF);
  } else {
    if (options_.acp_power_gating) s = send(msg::kACPPowerON);
    if (s == KvDpmStatus::Ok) {
      // The first entry with a clock >= 0 is entry 0; with stable P-state the last.
      const uint8_t level = static_cast<uint8_t>(options_.stable_pstate && tables_.acp_count != 0 ? tables_.acp_count - 1 : 0);
      s = write_table_u8(table::kAcpBootLevel, level);
      if (s == KvDpmStatus::Ok && options_.stable_pstate) s = send(msg::kACPDPM_SetEnabledMask, 1u << level);
      if (s == KvDpmStatus::Ok) s = send(msg::kACPDPM_Enable);
      if (s == KvDpmStatus::Ok) acp_boot_level_ = level;
    }
  }
  if (s != KvDpmStatus::Ok) [[unlikely]] return s;
  acp_gated_ = gate;
  return KvDpmStatus::Ok;
}

KvDpmStatus AmdSiKvDpm::powergate_uvd(bool gate) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  return powergate_uvd_locked(gate);
}
KvDpmStatus AmdSiKvDpm::powergate_vce(bool gate) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  return powergate_vce_locked(gate);
}
KvDpmStatus AmdSiKvDpm::powergate_samu(bool gate) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  return powergate_samu_locked(gate);
}
KvDpmStatus AmdSiKvDpm::powergate_acp(bool gate) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return KvDpmStatus::NotEnabled;
  return powergate_acp_locked(gate);
}

}  // namespace hardware::amd_si
