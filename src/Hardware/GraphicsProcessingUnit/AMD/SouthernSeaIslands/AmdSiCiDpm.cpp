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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_si {
namespace {

namespace g7 = reg::gfx7;
namespace msg = smc::msg;
namespace dt = smc::ci::SMU7_Discrete_DpmTable;
namespace gl = smc::ci::SMU7_Discrete_GraphicsLevel;
namespace ml = smc::ci::SMU7_Discrete_MemoryLevel;
namespace al = smc::ci::SMU7_Discrete_ACPILevel;
namespace ll = smc::ci::SMU7_Discrete_LinkLevel;
namespace ul = smc::ci::SMU7_Discrete_Ulv;
namespace uv = smc::ci::SMU7_Discrete_UvdLevel;
namespace ex = smc::ci::SMU7_Discrete_ExtClkLevel;
namespace vl = smc::ci::SMU7_Discrete_VoltageLevel;
namespace ae = smc::ci::SMU7_Discrete_MCArbDramTimingTableEntry;
namespace pf = smc::ci::SMU7_Discrete_PmFuses;
namespace pplib = amd_atom::pplib;

static_assert(dt::kSize == sizeof(CiTables::dpm));
static_assert(smc::ci::SMU7_Discrete_MCArbDramTimingTable::kSize == sizeof(CiTables::arbiter));
static_assert(pf::kSize == sizeof(CiTables::fuses));
static_assert(dt::kGraphicsLevelElements == kCiGraphicsLevels && dt::kMemoryLevelElements == kCiMemoryLevels);
static_assert(dt::kLinkLevelElements == kCiLinkLevels && dt::kUvdLevelElements == kCiMultimediaLevels);
static_assert(dt::kVddcLevelElements == kCiVddcLevels && dt::kVddciLevelElements == kCiVddciLevels && dt::kMvddLevelElements == kCiMvddLevels);
static_assert(pf::kVddCVidElements == kCiFuseEntries);

// The DPM table from SystemFlags on is what the SMC takes (2.5).
constexpr uint32_t kUploadStart = dt::kSystemFlags;
static_assert(kUploadStart == 3 * smc::ci::SMU7_PIDController::kSize);

// Register fields of Dpm.md 1.4 step 2 / step 6 and 5.7.
constexpr uint32_t kSpllFbDivMask = 0x03FFFFFF;     // CG_SPLL_FUNC_CNTL_3 SPLL_FB_DIV 25:0
constexpr uint32_t kSpllDithen = 1u << 28;          // CG_SPLL_FUNC_CNTL_3 SPLL_DITHEN
constexpr uint32_t kClkSShift = 4, kClkSMask = 0xFFFu << 4;   // CG_SPLL_SPREAD_SPECTRUM CLK_S 15:4
constexpr uint32_t kSsen = 1u << 0;                 // CG_SPLL_SPREAD_SPECTRUM SSEN
constexpr uint32_t kClkVMask = 0x03FFFFFF;          // CG_SPLL_SPREAD_SPECTRUM_2 CLK_V 25:0
constexpr uint32_t kSpllPwron = 1u << 1, kSpllReset = 1u << 0;   // CG_SPLL_FUNC_CNTL (5.7)
constexpr uint32_t kSclkMuxSelMask = 0x1FF;         // CG_SPLL_FUNC_CNTL_2 SCLK_MUX_SEL 8:0
constexpr uint32_t kBwctrlShift = 20, kBwctrlMask = 0xFFu << 20;            // MPLL_FUNC_CNTL BWCTRL 27:20
constexpr uint32_t kVcoModeMask = 0x3;                                     // MPLL_FUNC_CNTL_1 VCO_MODE 1:0
constexpr uint32_t kClkfracShift = 4, kClkfracMask = 0xFFFu << 4;          // CLKFRAC 15:4
constexpr uint32_t kClkfShift = 16, kClkfMask = 0xFFFu << 16;              // CLKF 27:16
constexpr uint32_t kYclkPostDivMask = 0x7;                                 // MPLL_AD / DQ_FUNC_CNTL YCLK_POST_DIV 2:0
constexpr uint32_t kYclkSel = 1u << 4;                                     // MPLL_DQ_FUNC_CNTL YCLK_SEL
constexpr uint32_t kMpllClkvMask = 0x03FFFFFF;                             // MPLL_SS1 CLKV 25:0
constexpr uint32_t kMpllClksMask = 0xFFF;                                  // MPLL_SS2 CLKS 11:0
constexpr uint32_t kDllSpeedMask = 0x1F;                                   // MCLK_PWRMGT_CNTL DLL_SPEED 4:0
constexpr uint32_t kMrdck0Pdnb = 1u << 8, kMrdck1Pdnb = 1u << 9;
constexpr uint32_t kMrdck0Reset = 1u << 16, kMrdck1Reset = 1u << 17;
constexpr uint32_t kMrdck0Bypass = 1u << 24, kMrdck1Bypass = 1u << 25;     // DLL_CNTL

constexpr uint16_t kClassification2Ulv = 0x0002;   // ATOM_PPLIB_CLASSIFICATION2_ULV

// 2.1 thermal limits (m°C).
struct ThermalLimits {
  int32_t low, high;
};
ThermalLimits thermal_limits(Chip chip) { return chip == Chip::Hawaii ? ThermalLimits{94500, 95000} : ThermalLimits{99500, 100000}; }

void put_be16(ByteView out, uint32_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value >> 8);
  out[at + 1] = static_cast<uint8_t>(value);
}
void put_be32(ByteView out, uint32_t at, uint32_t value) {
  put_be16(out, at, value >> 16);
  put_be16(out, at + 2, value);
}

// ci_get_dependency_volt_by_clk: the first entry whose clock is at least `clock`, the last when none is.
uint16_t voltage_for_clock(const CiDependencyTable& table, uint32_t clock) {
  for (uint32_t i = 0; i < table.count; ++i) {
    if (clock <= table.entries[i].clock_10khz) return table.entries[i].voltage_mv;
  }
  return table.entries[table.count - 1].voltage_mv;
}

// The phase-shedding index by engine or memory clock: the first entry whose clock is above it, 1 when none is.
uint32_t phases_by_sclk(const CiPowerPlay& pp, uint32_t sclk) {
  for (uint32_t i = 0; i < pp.phase_count; ++i) {
    if (sclk < pp.phase[i].sclk_10khz) return i;
  }
  return 1;
}
uint32_t phases_by_mclk(const CiPowerPlay& pp, uint32_t mclk) {
  for (uint32_t i = 0; i < pp.phase_count; ++i) {
    if (mclk < pp.phase[i].mclk_10khz) return i;
  }
  return 1;
}

[[nodiscard]] bool scaled(uint32_t mv, uint32_t limit, uint32_t* out) {
  if (mv > limit / kCiVoltageScale) [[unlikely]] return false;
  *out = mv * kCiVoltageScale;
  return true;
}

bool hawaii_rev0(const CiDpmInputs& in) { return (in.device_id == 0x67B0 || in.device_id == 0x67B1) && in.revision == 0; }

// The BIOS scratch space of ci_powerplay_from_bios.
struct PowerPlayScratch {
  amd_atom::AtomClockVoltageTable clock_voltage;
  amd_atom::AtomCacLeakageTable cac;
  amd_atom::AtomPplibUvdTable uvd;
  amd_atom::AtomPplibVceTable vce;
};

}  // namespace

const char* ci_dpm_status_name(CiDpmStatus status) {
  switch (status) {
    case CiDpmStatus::Ok: return "ok";
    case CiDpmStatus::NotCi: return "not Bonaire or Hawaii";
    case CiDpmStatus::BadTable: return "bad BIOS table";
    case CiDpmStatus::NoLevels: return "no DPM levels";
    case CiDpmStatus::TooManyLevels: return "more levels than the SMC table holds";
    case CiDpmStatus::BadClock: return "bad clock";
    case CiDpmStatus::NoDivider: return "no divider from the video BIOS";
    case CiDpmStatus::DoesNotFit: return "value does not fit its field";
    case CiDpmStatus::BadSpread: return "bad spread-spectrum entry";
    case CiDpmStatus::NoArbiterTiming: return "no arbiter timing";
    case CiDpmStatus::EmptyMultimedia: return "empty VCE or ACP table";
    case CiDpmStatus::BadFuses: return "bad PmFuses inputs";
    case CiDpmStatus::NoMemory: return "out of memory";
    case CiDpmStatus::SmcFailed: return "SMC failed";
    case CiDpmStatus::NoFirmwareTable: return "no table in the firmware header";
    case CiDpmStatus::NotUploaded: return "tables not uploaded";
  }
  return "unknown";
}

uint32_t CiDpmLevels::enabled_mask() const {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < count && i < kCiGraphicsLevels; ++i) mask |= uint32_t{levels[i].enabled} << i;
  return mask;
}

uint8_t ci_deep_sleep_divider_id(uint32_t sclk) {
  if (sclk < kCiDeepSleepMinimum) return 0;
  for (uint32_t id = kCiMaxDeepSleepDividerId; id >= 1; --id) {
    if ((sclk >> id) >= kCiDeepSleepMinimum) return static_cast<uint8_t>(id);
  }
  return 0;
}

uint8_t ci_encode_lanes(uint32_t lanes) {
  constexpr uint8_t kEncoding[17] = {0, 1, 2, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5, 0, 0, 0, 6};
  return lanes <= 16 ? kEncoding[lanes] : 0;
}

uint32_t ci_patch_arb_timing2(uint16_t device_id, uint8_t revision, uint32_t misc0, uint32_t sclk, uint32_t mclk, uint32_t timing2) {
  if ((device_id != 0x67B0 && device_id != 0x67B1) || revision != 0 || ((misc0 >> 8) & 0xF) != 3) return timing2;
  uint32_t value;
  if (mclk > 100000 && mclk <= 125000) {
    value = ((0x31 * sclk) / 125000 - 1) & 0xFF;
  } else if (mclk > 125000 && mclk <= 137500) {
    value = ((0x36 * sclk) / 137500 - 1) & 0xFF;
  } else {
    return timing2;
  }
  return (timing2 & ~0x00FF0000u) | (value << 16);
}

CiVoltageTable ci_svi2_voltage_table(const CiDependencyTable& dependency, uint32_t slots) {
  CiVoltageTable t;
  // si_trim_voltage_table_to_fit_state_table: the lowest entries go.
  const uint32_t drop = dependency.count > slots ? dependency.count - slots : 0;
  for (uint32_t i = drop; i < dependency.count; ++i) t.entries[t.count++].value_mv = dependency.entries[i].voltage_mv;
  return t;
}

CiDpmOptions ci_default_options(Chip chip, uint16_t device_id, bool old_mc_firmware) {
  CiDpmOptions o;
  o.bapm = chip != Chip::Hawaii;
  o.mclk_dpm = !(device_id == 0x6658 && old_mc_firmware);
  return o;
}

const tables::CiPowerTuneDefaults& ci_power_tune_defaults(uint16_t device_id) {
  switch (device_id) {
    case 0x67B8:
    case 0x67B0: return tables::kCiPtHawaiiXt;
    case 0x67BA:
    case 0x67B1: return tables::kCiPtHawaiiPro;
    case 0x6640:
    case 0x6641:
    case 0x6646:
    case 0x6647: return tables::kCiPtSaturnXt;
    default: return tables::kCiPtBonaireXt;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// PowerPlay facts

CiDpmStatus ci_powerplay_from_bios(const amd_atom::AmdAtomPowerPlay& pp, allocators::IAllocator& allocator, CiPowerPlay* out) {
  UniquePointer<PowerPlayScratch> scratch = UniquePointer<PowerPlayScratch>::make(allocator);
  if (!scratch) [[unlikely]] return CiDpmStatus::NoMemory;
  CiPowerPlay p;
  p.platform_caps = pp.header().platform_caps;
  p.ulv_voltage_mv = pp.header().backbias_time;
  using amd_atom::AtomError;
  using Kind = amd_atom::AtomPplibTableKind;
  // A table the header does not carry reads TableMissing: an empty one.
  auto read_table = [&](Kind kind, CiDependencyTable* t, uint32_t slots) -> CiDpmStatus {
    const AtomError e = pp.clock_voltage_table(kind, &scratch->clock_voltage);
    if (e == AtomError::TableMissing) return CiDpmStatus::Ok;
    if (e != AtomError::None) [[unlikely]] return CiDpmStatus::BadTable;
    if (scratch->clock_voltage.count > slots) [[unlikely]] return CiDpmStatus::BadTable;
    t->count = scratch->clock_voltage.count;
    for (uint32_t i = 0; i < t->count; ++i) {
      t->entries[i].clock_10khz = scratch->clock_voltage.records[i].clock_10khz;
      t->entries[i].voltage_mv = scratch->clock_voltage.records[i].voltage;
    }
    return CiDpmStatus::Ok;
  };
  struct Want {
    Kind kind;
    CiDependencyTable* table;
    uint32_t slots;
  };
  const Want wants[] = {{Kind::VddcOnSclk, &p.vddc_on_sclk, kCiDependencyEntries}, {Kind::VddciOnMclk, &p.vddci_on_mclk, kCiDependencyEntries},
                        {Kind::VddcOnMclk, &p.vddc_on_mclk, kCiDependencyEntries},  {Kind::MvddOnMclk, &p.mvdd_on_mclk, kCiDependencyEntries},
                        {Kind::Samu, &p.samu, kCiMultimediaLevels},                 {Kind::Acp, &p.acp, kCiMultimediaLevels}};
  for (const Want& w : wants) {
    if (const CiDpmStatus s = read_table(w.kind, w.table, w.slots); s != CiDpmStatus::Ok) [[unlikely]] return s;
  }
  // Phase shedding (voltage, engine clock, memory clock) and the DC limit.
  AtomError e = pp.clock_voltage_table(Kind::PhaseShedding, &scratch->clock_voltage);
  if (e == AtomError::None) {
    if (scratch->clock_voltage.count > kCiDependencyEntries) [[unlikely]] return CiDpmStatus::BadTable;
    p.phase_count = scratch->clock_voltage.count;
    for (uint32_t i = 0; i < p.phase_count; ++i) {
      const amd_atom::AtomClockVoltageRecord& r = scratch->clock_voltage.records[i];
      p.phase[i] = CiPhaseShedding{r.voltage, r.clock_10khz, r.mclk_10khz};
    }
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  e = pp.clock_voltage_table(Kind::MaxOnDc, &scratch->clock_voltage);
  if (e == AtomError::None) {
    if (scratch->clock_voltage.count != 0) {
      const amd_atom::AtomClockVoltageRecord& r = scratch->clock_voltage.records[0];
      p.dc_max_vddc = r.voltage;
      p.dc_max_vddci = r.vddci;
      p.dc_max_sclk_10khz = r.clock_10khz;
      p.dc_max_mclk_10khz = r.mclk_10khz;
    }
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  // CAC leakage.
  e = pp.cac_leakage_table(&scratch->cac);
  if (e == AtomError::None) {
    if (scratch->cac.count > kCiDependencyEntries) [[unlikely]] return CiDpmStatus::BadTable;
    p.cac_count = scratch->cac.count;
    p.cac_three_voltages = scratch->cac.new_format;
    for (uint32_t i = 0; i < p.cac_count; ++i) {
      const auto& r = scratch->cac.records[i];
      p.cac[i] = CiCacLeakage{r.vddc, r.leakage, r.vddc1, r.vddc2, r.vddc3};
    }
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  // The UVD and VCE limits.
  e = pp.uvd_table(&scratch->uvd);
  if (e == AtomError::None) {
    if (scratch->uvd.limit_count > kCiMultimediaLevels) [[unlikely]] return CiDpmStatus::BadTable;
    p.uvd_count = scratch->uvd.limit_count;
    for (uint32_t i = 0; i < p.uvd_count; ++i) {
      const auto& l = scratch->uvd.limits[i];
      p.uvd[i] = CiUvdLimit{l.vclk_10khz, l.dclk_10khz, l.voltage};
    }
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  e = pp.vce_table(&scratch->vce);
  if (e == AtomError::None) {
    if (scratch->vce.limit_count > kCiMultimediaLevels) [[unlikely]] return CiDpmStatus::BadTable;
    p.vce.count = scratch->vce.limit_count;
    for (uint32_t i = 0; i < p.vce.count; ++i) p.vce.entries[i] = CiClockVoltage{scratch->vce.limits[i].evclk_10khz, scratch->vce.limits[i].voltage};
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  amd_atom::AtomPplibPowerTune tune;
  e = pp.power_tune_table(&tune);
  if (e == AtomError::None) {
    p.power_tune.present = true;
    p.power_tune.revision = tune.revision;
    p.power_tune.tdp = tune.tdp;
    p.power_tune.configurable_tdp = tune.configurable_tdp;
    p.power_tune.tdc = tune.tdc;
    p.power_tune.low_cac_leakage = tune.low_cac_leakage;
    p.power_tune.high_cac_leakage = tune.high_cac_leakage;
    p.power_tune.maximum_power_delivery_limit = tune.has_v1 ? tune.maximum_power_delivery_limit : 0;
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  amd_atom::AtomPplibPpm ppm;
  e = pp.ppm_table(&ppm);
  if (e == AtomError::None) {
    p.ppm.present = true;
    p.ppm.dgpu_tdp = ppm.dgpu_tdp;
    p.ppm.tj_max = ppm.tj_max;
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  // 5.1: ULV needs a state of the ULV class.
  for (uint32_t i = 0; i < pp.state_count() && !p.ulv_state; ++i) {
    amd_atom::AtomPplibState state;
    amd_atom::AtomPplibNonClockInfo info;
    if (pp.state(i, &state) != AtomError::None || pp.non_clock_info(state.non_clock_index, &info) != AtomError::None) [[unlikely]] {
      return CiDpmStatus::BadTable;
    }
    p.ulv_state = (info.classification2 & kClassification2Ulv) != 0;
  }
  amd_atom::AtomFanTable fan;
  e = pp.fan_table(&fan);
  if (e == AtomError::None) {
    p.fan_output_sensitivity = fan.output_sensitivity;
  } else if (e != AtomError::TableMissing) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  *out = p;
  return CiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The video BIOS services

bool AmdSiAtomCiPmBios::engine_dividers(uint32_t sclk, CiEngineDividers* out) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  amd_atom::AtomPllRequest request;
  request.clock = amd_atom::AtomPllClock::Engine;
  request.clock_10khz = sclk;
  request.gpu_clock_flag = 1;   // COMPUTE_GPUCLK_INPUT_FLAG_SCLK
  amd_atom::AtomPllResult r;
  if (amd_atom::compute_pll(*interpreter_, image_, request, &r) != amd_atom::AtomError::None) [[unlikely]] return false;
  // The GFX7 images carry crev 6 (COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6); no other layout gives an SPLL feedback divider.
  if (r.crev != 6) [[unlikely]] return false;
  out->fb_div = (uint32_t{r.fb_div} << 16) | r.fb_div_frac;
  out->ref_div = r.ref_div;
  out->pll_post_div = r.post_div;
  out->post_divider = r.clock_post_div;
  return true;
}

bool AmdSiAtomCiPmBios::memory_pll(uint32_t mclk, bool strobe, CiMemoryPll* out) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  amd_atom::AtomMemoryClockParam m;
  if (amd_atom::compute_memory_clock_param(*interpreter_, image_, mclk, strobe, &m) != amd_atom::AtomError::None) [[unlikely]] return false;
  out->clkf = m.fb_div;
  out->clkfrac = m.fb_div_frac;
  out->vco_mode = m.vco_mode();
  out->bwcntl = m.bw_control;
  out->post_div = m.post_div;
  out->yclk_sel = m.yclk_bypass_dq_pll() ? 1 : 0;
  out->dll_speed = m.dll_speed;
  out->qdr = m.qdr();
  return true;
}

bool AmdSiAtomCiPmBios::engine_spread(uint32_t vco, CiSpread* out) {
  bool found = false;
  amd_atom::AtomSpreadSpectrum ss;
  if (amd_atom::find_internal_ss(image_, amd_atom::AtomSsClock::Engine, vco, firmware_capability_, &found, &ss) != amd_atom::AtomError::None || !found) {
    return false;
  }
  *out = CiSpread{ss.rate, ss.percentage};
  return true;
}

bool AmdSiAtomCiPmBios::memory_spread(uint32_t nominal, CiSpread* out) {
  bool found = false;
  amd_atom::AtomSpreadSpectrum ss;
  if (amd_atom::find_internal_ss(image_, amd_atom::AtomSsClock::Memory, nominal, firmware_capability_, &found, &ss) != amd_atom::AtomError::None ||
      !found) {
    return false;
  }
  *out = CiSpread{ss.rate, ss.percentage};
  return true;
}

bool AmdSiAtomCiPmBios::arbiter_timing(uint32_t sclk, uint32_t mclk, CiArbTiming* out) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  if (amd_atom::dynamic_memory_settings_engine(*interpreter_, image_, sclk, mclk) != amd_atom::AtomError::None) [[unlikely]] return false;
  out->dram_timing = access_.read(g7::kMcArbDramTiming);
  out->dram_timing2 = access_.read(g7::kMcArbDramTiming2);
  out->burst_time = static_cast<uint8_t>(access_.read(g7::kMcArbBurstTime) & 0x1F);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The default DPM tables (2.2)

CiDpmStatus ci_default_dpm_tables(const CiDpmInputs& in, CiTables* out) {
  const CiPowerPlay& pp = in.powerplay;
  if (pp.vddc_on_sclk.count == 0 || pp.vddc_on_mclk.count == 0) [[unlikely]] return CiDpmStatus::NoLevels;
  auto distinct = [](const CiDependencyTable& t, CiDpmLevels* levels, uint32_t slots) {
    levels->count = 0;
    for (uint32_t i = 0; i < t.count; ++i) {
      const uint32_t clock = t.entries[i].clock_10khz;
      if (levels->count != 0 && levels->levels[levels->count - 1].value == clock) continue;
      if (levels->count == slots) [[unlikely]] return false;
      levels->levels[levels->count] = CiDpmLevel{clock, 0, levels->count == 0};
      ++levels->count;
    }
    return true;
  };
  if (!distinct(pp.vddc_on_sclk, &out->sclk, kCiGraphicsLevels)) [[unlikely]] return CiDpmStatus::TooManyLevels;
  if (!distinct(pp.vddc_on_mclk, &out->mclk, kCiMemoryLevels)) [[unlikely]] return CiDpmStatus::TooManyLevels;
  if (in.overdrive_sclk_10khz != 0) out->sclk.levels[out->sclk.count - 1].value = in.overdrive_sclk_10khz;
  if (in.overdrive_mclk_10khz != 0) out->mclk.levels[out->mclk.count - 1].value = in.overdrive_mclk_10khz;
  // Step 2: the six PCIe levels (generation, lanes).
  const CiPcieCaps& c = in.pcie;
  const uint16_t first_lanes = in.chip == Chip::Bonaire ? c.powersave_max_lanes : c.powersave_min_lanes;
  const CiDpmLevel pcie[kCiPcieLevels] = {
      {c.powersave_min_gen, first_lanes, true},
      {c.performance_min_gen, c.performance_min_lanes, true},
      {c.powersave_min_gen, c.powersave_max_lanes, true},
      {c.performance_min_gen, c.performance_max_lanes, true},
      {c.powersave_max_gen, c.powersave_max_lanes, true},
      {c.performance_max_gen, c.performance_max_lanes, true},
  };
  out->pcie.count = kCiPcieLevels;
  for (uint32_t i = 0; i < kCiPcieLevels; ++i) out->pcie.levels[i] = pcie[i];
  // Step 3: the levels whose clocks are the BIOS boot clocks (level 0 when none is).
  out->graphics_boot_level = 0;
  out->memory_boot_level = 0;
  for (uint32_t i = 0; i < out->sclk.count; ++i) {
    if (out->sclk.levels[i].value == in.boot.sclk_10khz) {
      out->graphics_boot_level = static_cast<uint8_t>(i);
      break;
    }
  }
  for (uint32_t i = 0; i < out->mclk.count; ++i) {
    if (out->mclk.levels[i].value == in.boot.mclk_10khz) {
      out->memory_boot_level = static_cast<uint8_t>(i);
      break;
    }
  }
  return CiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The level builders

namespace {

struct Builder {
  const CiDpmInputs& in;
  IAmdSiCiPmBios& bios;
  IAmdSiClockDividers& dividers;
  CiTables& t;
  ByteView dpm;
  DpmMemoryType memory;

  [[nodiscard]] CiDpmStatus voltage_tables();
  [[nodiscard]] CiDpmStatus graphics_level(uint32_t index);
  [[nodiscard]] CiDpmStatus memory_level(uint32_t index);
  [[nodiscard]] CiDpmStatus mclk_words(uint32_t mclk, bool strobe, bool dll_on, ByteView level);
  [[nodiscard]] CiDpmStatus acpi_level();
  [[nodiscard]] CiDpmStatus ulv_level();
  [[nodiscard]] CiDpmStatus multimedia_levels();
  [[nodiscard]] CiDpmStatus arbiter_table();
  [[nodiscard]] CiDpmStatus header_fields();
  [[nodiscard]] CiDpmStatus bapm_fields();
  [[nodiscard]] CiDpmStatus fuses();
  void link_levels();
  void boot_levels();
  [[nodiscard]] CiDpmStatus divider(uint32_t clock, uint8_t* out);
  // ci_get_std_voltage_value_sidd: the CAC leakage entry of the VDDC-on-engine-clock entry with this voltage (exact, then the first at or above).
  void std_voltage(uint16_t mv, uint32_t* hi, uint32_t* lo) const;
};

CiDpmStatus Builder::divider(uint32_t clock, uint8_t* out) {
  uint32_t d = 0;
  if (!dividers.post_divider(clock, &d)) [[unlikely]] return CiDpmStatus::NoDivider;
  if (d > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
  *out = static_cast<uint8_t>(d);
  return CiDpmStatus::Ok;
}

void Builder::std_voltage(uint16_t mv, uint32_t* hi, uint32_t* lo) const {
  const CiPowerPlay& pp = in.powerplay;
  *hi = *lo = uint32_t{mv} * kCiVoltageScale;
  if (pp.cac_count == 0) return;
  auto take = [&](uint32_t v_index) {
    const uint32_t idx = v_index < pp.cac_count ? v_index : pp.cac_count - 1;
    *lo = uint32_t{pp.cac[idx].vddc} * kCiVoltageScale;
    *hi = pp.cac[idx].leakage * kCiVoltageScale;
  };
  for (uint32_t i = 0; i < pp.vddc_on_sclk.count; ++i) {
    if (pp.vddc_on_sclk.entries[i].voltage_mv == mv) return take(i);
  }
  for (uint32_t i = 0; i < pp.vddc_on_sclk.count; ++i) {
    if (mv <= pp.vddc_on_sclk.entries[i].voltage_mv) return take(i);
  }
}

CiDpmStatus Builder::voltage_tables() {
  if (in.options.voltage_control == CiVoltageControl::None) return CiDpmStatus::Ok;
  struct Rail {
    const CiVoltageTable& table;
    bool gpio;
    uint32_t count_at, level_at, stride, slots, mask_at;
  };
  const bool gpio = in.options.voltage_control == CiVoltageControl::Gpio;
  const Rail rails[] = {
      {in.vddc, gpio, dt::kVddcLevelCount, dt::kVddcLevel, dt::kVddcLevelStride, kCiVddcLevels, dt::kSmioMaskVddcVid},
      {in.vddci, in.options.vddci_control == CiVoltageControl::Gpio, dt::kVddciLevelCount, dt::kVddciLevel, dt::kVddciLevelStride, kCiVddciLevels,
       dt::kSmioMaskVddciVid},
      {in.mvdd, in.options.mvdd_control == CiVoltageControl::Gpio, dt::kMvddLevelCount, dt::kMvddLevel, dt::kMvddLevelStride, kCiMvddLevels, dt::kSmioMaskMvddVid},
  };
  for (const Rail& r : rails) {
    if (r.table.count > r.slots) [[unlikely]] return CiDpmStatus::TooManyLevels;
    put_be32(dpm, r.count_at, r.table.count);
    for (uint32_t i = 0; i < r.table.count; ++i) {
      ByteView level = dpm.subview(r.level_at + i * r.stride, vl::kSize);
      const uint16_t mv = r.table.entries[i].value_mv;
      uint32_t voltage = 0, hi = 0, lo = 0;
      if (!scaled(mv, 0xFFFF, &voltage)) [[unlikely]] return CiDpmStatus::DoesNotFit;
      std_voltage(mv, &hi, &lo);
      if (hi > 0xFFFF || lo > 0xFFFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
      put_be16(level, vl::kVoltage, voltage);
      put_be16(level, vl::kStdVoltageHiSidd, hi);
      put_be16(level, vl::kStdVoltageLoSidd, lo);
      if (r.gpio && r.table.entries[i].smio_low > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
      level[vl::kSmio] = r.gpio ? static_cast<uint8_t>(r.table.entries[i].smio_low) : 0;
    }
    put_be32(dpm, r.mask_at, r.gpio ? r.table.mask_low : 0);
  }
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::graphics_level(uint32_t i) {
  const uint32_t sclk = t.sclk.levels[i].value;
  if (sclk == 0) [[unlikely]] return CiDpmStatus::BadClock;
  CiEngineDividers d;
  if (!bios.engine_dividers(sclk, &d)) [[unlikely]] return CiDpmStatus::NoDivider;
  if (d.post_divider > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
  const uint32_t fbdiv = d.fb_div & kSpllFbDivMask;
  uint32_t cntl3 = (in.clocks.spll_func_cntl_3 & ~kSpllFbDivMask) | fbdiv | kSpllDithen;
  uint32_t spread = in.clocks.spll_spread, spread2 = in.clocks.spll_spread_2;
  CiSpread ss;
  if (in.options.sclk_spread && bios.engine_spread(sclk * d.pll_post_div, &ss)) {
    const uint64_t divisor = uint64_t{1 + d.ref_div} * ss.rate;
    if (divisor == 0) [[unlikely]] return CiDpmStatus::BadSpread;
    const uint64_t clk_s = uint64_t{in.spll_reference_10khz} * 5 / divisor;
    if (clk_s == 0) [[unlikely]] return CiDpmStatus::BadSpread;
    const uint64_t clk_v = 4 * uint64_t{ss.percentage} * fbdiv / (clk_s * 10000);
    if (clk_s > (kClkSMask >> kClkSShift) || clk_v > kClkVMask) [[unlikely]] return CiDpmStatus::DoesNotFit;
    spread = (spread & ~kClkSMask) | (static_cast<uint32_t>(clk_s) << kClkSShift) | kSsen;
    spread2 = (spread2 & ~kClkVMask) | static_cast<uint32_t>(clk_v);
  }
  uint32_t min_vddc = 0;
  if (!scaled(voltage_for_clock(in.powerplay.vddc_on_sclk, sclk), 0xFFFFFFFF, &min_vddc)) [[unlikely]] return CiDpmStatus::DoesNotFit;
  ByteView level = dpm.subview(dt::kGraphicsLevel + i * gl::kSize, gl::kSize);
  put_be32(level, gl::kFlags, 0);
  put_be32(level, gl::kMinVddc, min_vddc);
  put_be32(level, gl::kMinVddcPhases, in.options.phase_shed_control ? phases_by_sclk(in.powerplay, sclk) : 1);
  put_be32(level, gl::kSclkFrequency, sclk);
  put_be16(level, gl::kActivityLevel, kCiGraphicsActivity);
  put_be32(level, gl::kCgSpllFuncCntl3, cntl3);
  put_be32(level, gl::kCgSpllFuncCntl4, in.clocks.spll_func_cntl_4);
  put_be32(level, gl::kSpllSpreadSpectrum, spread);
  put_be32(level, gl::kSpllSpreadSpectrum2, spread2);
  put_be32(level, gl::kCcPwrDynRm, 0);
  put_be32(level, gl::kCcPwrDynRm1, 0);
  level[gl::kSclkDid] = static_cast<uint8_t>(d.post_divider);
  level[gl::kDisplayWatermark] = static_cast<uint8_t>(i + 1 == t.sclk.count ? msg::kPPSMC_DISPLAY_WATERMARK_HIGH : msg::kPPSMC_DISPLAY_WATERMARK_LOW);
  level[gl::kEnabledForActivity] = i == 0 ? 1 : 0;
  level[gl::kEnabledForThrottle] = 1;
  level[gl::kUpH] = 0;
  level[gl::kDownH] = 0;
  level[gl::kVoltageDownH] = 0;
  level[gl::kPowerThrottle] = 0;
  level[gl::kDeepSleepDivId] = in.options.sclk_deep_sleep && i <= 1 ? ci_deep_sleep_divider_id(sclk) : 0;
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::mclk_words(uint32_t mclk, bool strobe, bool dll_on, ByteView level) {
  const CiClockRegisters& r = in.clocks;
  CiMemoryPll p;
  if (!bios.memory_pll(mclk, strobe, &p)) [[unlikely]] return CiDpmStatus::NoDivider;
  if (p.bwcntl > 0xFF || p.clkf > 0xFFF || p.clkfrac > 0xFFF || p.vco_mode > kVcoModeMask || p.post_div > kYclkPostDivMask || p.yclk_sel > 1 ||
      p.dll_speed > kDllSpeedMask) [[unlikely]] {
    return CiDpmStatus::DoesNotFit;
  }
  const uint32_t func = (r.mpll_func_cntl & ~kBwctrlMask) | (p.bwcntl << kBwctrlShift);
  const uint32_t func1 = (r.mpll_func_cntl_1 & ~(kClkfMask | kClkfracMask | kVcoModeMask)) | (p.clkf << kClkfShift) | (p.clkfrac << kClkfracShift) |
                         p.vco_mode;
  const uint32_t ad = (r.mpll_ad_func_cntl & ~kYclkPostDivMask) | p.post_div;
  uint32_t dq = r.mpll_dq_func_cntl;
  if (memory == DpmMemoryType::Gddr5) dq = (dq & ~(kYclkSel | kYclkPostDivMask)) | (p.yclk_sel != 0 ? kYclkSel : 0) | p.post_div;
  uint32_t ss1 = r.mpll_ss1, ss2 = r.mpll_ss2;
  if (in.options.mclk_spread) {
    const uint64_t nominal = uint64_t{mclk} * (p.qdr ? 4 : 2) * (uint64_t{1} << p.post_div);
    CiSpread ss;
    if (nominal <= 0xFFFFFFFFu && bios.memory_spread(static_cast<uint32_t>(nominal), &ss)) {
      if (ss.rate == 0 || in.mpll_reference_10khz == 0) [[unlikely]] return CiDpmStatus::BadSpread;
      const uint64_t ratio = nominal / in.mpll_reference_10khz;
      const uint64_t clks = uint64_t{in.mpll_reference_10khz} * 5 / ss.rate;
      const uint64_t clkv = ((131 * uint64_t{ss.percentage} * ss.rate) / 100) * (ratio * ratio) / nominal;
      if (clks > kMpllClksMask || clkv > kMpllClkvMask) [[unlikely]] return CiDpmStatus::DoesNotFit;
      ss1 = (ss1 & ~kMpllClkvMask) | static_cast<uint32_t>(clkv);
      ss2 = (ss2 & ~kMpllClksMask) | static_cast<uint32_t>(clks);
    }
  }
  uint32_t pwrmgt = (r.mclk_pwrmgt_cntl & ~kDllSpeedMask) | p.dll_speed;
  pwrmgt = dll_on ? pwrmgt | kMrdck0Pdnb | kMrdck1Pdnb : pwrmgt & ~(kMrdck0Pdnb | kMrdck1Pdnb);
  put_be32(level, ml::kMclkFrequency, mclk);
  put_be32(level, ml::kMpllFuncCntl, func);
  put_be32(level, ml::kMpllFuncCntl_1, func1);
  put_be32(level, ml::kMpllFuncCntl_2, r.mpll_func_cntl_2);
  put_be32(level, ml::kMpllAdFuncCntl, ad);
  put_be32(level, ml::kMpllDqFuncCntl, dq);
  put_be32(level, ml::kMclkPwrmgtCntl, pwrmgt);
  put_be32(level, ml::kDllCntl, r.dll_cntl);
  put_be32(level, ml::kMpllSs1, ss1);
  put_be32(level, ml::kMpllSs2, ss2);
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::memory_level(uint32_t i) {
  const CiPowerPlay& pp = in.powerplay;
  const CiMemoryFacts& m = in.memory;
  const uint32_t mclk = t.mclk.levels[i].value;
  if (mclk == 0) [[unlikely]] return CiDpmStatus::BadClock;
  ByteView level = dpm.subview(dt::kMemoryLevel + i * ml::kSize, ml::kSize);
  uint32_t vddc = 0, vddci = 0, mvdd = 0;
  if (!scaled(voltage_for_clock(pp.vddc_on_mclk, mclk), 0xFFFFFFFF, &vddc)) [[unlikely]] return CiDpmStatus::DoesNotFit;
  if (pp.vddci_on_mclk.count != 0 && !scaled(voltage_for_clock(pp.vddci_on_mclk, mclk), 0xFFFFFFFF, &vddci)) [[unlikely]] return CiDpmStatus::DoesNotFit;
  if (pp.mvdd_on_mclk.count != 0 && !scaled(voltage_for_clock(pp.mvdd_on_mclk, mclk), 0xFFFFFFFF, &mvdd)) [[unlikely]] return CiDpmStatus::DoesNotFit;
  uint32_t phases = in.options.phase_shed_control ? phases_by_mclk(pp, mclk) : 1;
  // Hawaii 0x67B0 / 0x67B1 revision 0: level 1 takes level 0's MinVddc and phases.
  if (i == 1 && hawaii_rev0(in)) {
    const ByteView first = dpm.subview(dt::kMemoryLevel, ml::kSize);
    vddc = (uint32_t{first[ml::kMinVddc]} << 24) | (uint32_t{first[ml::kMinVddc + 1]} << 16) | (uint32_t{first[ml::kMinVddc + 2]} << 8) |
           first[ml::kMinVddc + 3];
    phases = (uint32_t{first[ml::kMinVddcPhases]} << 24) | (uint32_t{first[ml::kMinVddcPhases + 1]} << 16) |
             (uint32_t{first[ml::kMinVddcPhases + 2]} << 8) | first[ml::kMinVddcPhases + 3];
  }
  const uint32_t stutter = in.options.stutter ? kCiMclkThreshold : 0;
  const bool stutter_on = stutter != 0 && mclk <= stutter && !m.uvd_active && (m.dpg_pipe_stutter_control & 1) != 0 && m.active_crtcs <= 2;
  const bool strobe = mclk <= kCiMclkThreshold;
  const bool gddr5 = memory == DpmMemoryType::Gddr5;
  bool dll_on;
  uint8_t ratio;
  if (gddr5) {
    ratio = mclk_ratio_index(DpmMemoryType::Gddr5, strobe, mclk);
    dll_on = strobe ? dpm_dll_on(DpmMemoryType::Gddr5, mclk, m.mc_seq_misc5, m.mc_seq_misc6, m.mc_seq_misc7) : m.dll_default_on;
  } else {
    ratio = mclk_ratio_index(DpmMemoryType::Ddr3, strobe, mclk);
    dll_on = dpm_dll_on(DpmMemoryType::Ddr3, mclk, m.mc_seq_misc5, m.mc_seq_misc6, m.mc_seq_misc7);
  }
  put_be32(level, ml::kMinVddc, vddc);
  put_be32(level, ml::kMinVddcPhases, phases);
  put_be32(level, ml::kMinVddci, vddci);
  put_be32(level, ml::kMinMvdd, mvdd);
  level[ml::kEdcReadEnable] = gddr5 && mclk > kCiMclkThreshold ? 1 : 0;
  level[ml::kEdcWriteEnable] = gddr5 && mclk > kCiMclkThreshold ? 1 : 0;
  level[ml::kRttEnable] = 0;
  level[ml::kStutterEnable] = stutter_on ? 1 : 0;
  level[ml::kStrobeEnable] = strobe ? 1 : 0;
  level[ml::kStrobeRatio] = ratio;
  level[ml::kEnabledForThrottle] = 1;
  level[ml::kEnabledForActivity] = i == 0 ? 1 : 0;
  level[ml::kUpH] = 0;
  level[ml::kDownH] = 100;
  level[ml::kVoltageDownH] = 0;
  put_be16(level, ml::kActivityLevel, i == 0 ? kCiMemoryLevel0Activity : kCiMemoryActivity);
  level[ml::kDisplayWatermark] = static_cast<uint8_t>(i + 1 == t.mclk.count ? msg::kPPSMC_DISPLAY_WATERMARK_HIGH : msg::kPPSMC_DISPLAY_WATERMARK_LOW);
  return mclk_words(mclk, strobe, dll_on, level);
}

void Builder::link_levels() {
  for (uint32_t i = 0; i < t.pcie.count; ++i) {
    ByteView level = dpm.subview(dt::kLinkLevel + i * ll::kSize, ll::kSize);
    level[ll::kPcieGenSpeed] = static_cast<uint8_t>(t.pcie.levels[i].value);
    level[ll::kPcieLaneCount] = ci_encode_lanes(t.pcie.levels[i].param);
    level[ll::kEnabledForActivity] = 1;
    put_be32(level, ll::kDownT, kCiLinkDownT);
    put_be32(level, ll::kUpT, kCiLinkUpT);
  }
  dpm[dt::kLinkLevelCount] = static_cast<uint8_t>(t.pcie.count);
}

CiDpmStatus Builder::acpi_level() {
  const CiPowerPlay& pp = in.powerplay;
  const CiClockRegisters& r = in.clocks;
  // Graphics ACPI level.
  ByteView g = dpm.subview(dt::kACPILevel, al::kSize);
  const uint16_t vddc_mv = in.acpi_vddc_mv != 0 ? in.acpi_vddc_mv : pp.vddc_on_sclk.entries[0].voltage_mv;
  uint32_t vddc = 0;
  if (!scaled(vddc_mv, 0xFFFFFFFF, &vddc)) [[unlikely]] return CiDpmStatus::DoesNotFit;
  const uint32_t phases = in.options.phase_shed_control ? 0 : 1;
  if (in.spll_reference_10khz == 0) [[unlikely]] return CiDpmStatus::BadClock;
  CiEngineDividers d;
  if (!bios.engine_dividers(in.spll_reference_10khz, &d)) [[unlikely]] return CiDpmStatus::NoDivider;
  if (d.post_divider > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
  put_be32(g, al::kFlags, 0);
  put_be32(g, al::kMinVddc, vddc);
  put_be32(g, al::kMinVddcPhases, phases);
  put_be32(g, al::kSclkFrequency, in.spll_reference_10khz);
  g[al::kSclkDid] = static_cast<uint8_t>(d.post_divider);
  g[al::kDisplayWatermark] = static_cast<uint8_t>(msg::kPPSMC_DISPLAY_WATERMARK_LOW);
  g[al::kDeepSleepDivId] = 0;
  put_be32(g, al::kCgSpllFuncCntl, (r.spll_func_cntl & ~kSpllPwron) | kSpllReset);
  put_be32(g, al::kCgSpllFuncCntl2, (r.spll_func_cntl_2 & ~kSclkMuxSelMask) | 4);
  put_be32(g, al::kCgSpllFuncCntl3, r.spll_func_cntl_3);
  put_be32(g, al::kCgSpllFuncCntl4, r.spll_func_cntl_4);
  put_be32(g, al::kSpllSpreadSpectrum, r.spll_spread);
  put_be32(g, al::kSpllSpreadSpectrum2, r.spll_spread_2);
  put_be32(g, al::kCcPwrDynRm, 0);
  put_be32(g, al::kCcPwrDynRm1, 0);
  // Memory ACPI level.
  ByteView m = dpm.subview(dt::kMemoryACPILevel, ml::kSize);
  put_be32(m, ml::kMinVddc, vddc);
  put_be32(m, ml::kMinVddcPhases, phases);
  uint32_t vddci = vddc;   // amdgpu: MinVddc when VDDCI is not controlled
  if (in.options.vddci_controlled) {
    const uint16_t mv = in.acpi_vddci_mv != 0 ? in.acpi_vddci_mv : (pp.vddci_on_mclk.count != 0 ? pp.vddci_on_mclk.entries[0].voltage_mv : 0);
    if (!scaled(mv, 0xFFFFFFFF, &vddci)) [[unlikely]] return CiDpmStatus::DoesNotFit;
  }
  put_be32(m, ml::kMinVddci, vddci);
  // MinMvdd: the MVDD for memory clock 0, the first MVDD-on-memory-clock entry (radeon's lookup always fails; section 7).
  uint32_t mvdd = 0;
  if (in.options.mvdd_controlled && pp.mvdd_on_mclk.count != 0 && !scaled(pp.mvdd_on_mclk.entries[0].voltage_mv, 0xFFFFFFFF, &mvdd)) [[unlikely]] {
    return CiDpmStatus::DoesNotFit;
  }
  put_be32(m, ml::kMinMvdd, mvdd);
  put_be32(m, ml::kMclkFrequency, 0);
  put_be32(m, ml::kMclkPwrmgtCntl, (r.mclk_pwrmgt_cntl | kMrdck0Reset | kMrdck1Reset) & ~(kMrdck0Pdnb | kMrdck1Pdnb));
  put_be32(m, ml::kDllCntl, r.dll_cntl & ~(kMrdck0Bypass | kMrdck1Bypass));
  put_be32(m, ml::kMpllAdFuncCntl, r.mpll_ad_func_cntl);
  put_be32(m, ml::kMpllDqFuncCntl, r.mpll_dq_func_cntl);
  put_be32(m, ml::kMpllFuncCntl, r.mpll_func_cntl);
  put_be32(m, ml::kMpllFuncCntl_1, r.mpll_func_cntl_1);
  put_be32(m, ml::kMpllFuncCntl_2, r.mpll_func_cntl_2);
  put_be32(m, ml::kMpllSs1, r.mpll_ss1);
  put_be32(m, ml::kMpllSs2, r.mpll_ss2);
  m[ml::kEnabledForThrottle] = 0;
  m[ml::kEnabledForActivity] = 0;
  m[ml::kUpH] = 0;
  m[ml::kDownH] = 100;
  m[ml::kVoltageDownH] = 0;
  put_be16(m, ml::kActivityLevel, kCiMemoryActivity);
  m[ml::kStutterEnable] = 0;
  m[ml::kStrobeEnable] = 0;
  m[ml::kEdcReadEnable] = 0;
  m[ml::kEdcWriteEnable] = 0;
  m[ml::kRttEnable] = 0;
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::ulv_level() {
  const CiPowerPlay& pp = in.powerplay;
  t.ulv = pp.ulv_voltage_mv != 0 && pp.ulv_state;
  if (!t.ulv) return CiDpmStatus::Ok;
  ByteView u = dpm.subview(dt::kUlv, ul::kSize);
  const uint16_t top = pp.vddc_on_sclk.entries[0].voltage_mv;
  const uint32_t d = pp.ulv_voltage_mv > top ? 0 : top - pp.ulv_voltage_mv;
  put_be32(u, ul::kCcPwrDynRm, 0);
  put_be32(u, ul::kCcPwrDynRm1, 0);
  if (in.options.voltage_control == CiVoltageControl::Svi2) {
    const uint32_t vid = d * 100 / 625;
    if (vid > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
    u[ul::kVddcOffsetVid] = static_cast<uint8_t>(vid);
  } else {
    put_be16(u, ul::kVddcOffset, d);
  }
  u[ul::kVddcPhase] = in.options.phase_shed_control ? 0 : 1;
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::multimedia_levels() {
  const CiPowerPlay& pp = in.powerplay;
  // VCE, ACP, SAMU (5.9 step 8), then UVD after the arbiter table (step 10); the order only matters for the BIOS calls.
  if (pp.vce.count == 0 || pp.acp.count == 0) [[unlikely]] return CiDpmStatus::EmptyMultimedia;
  auto ext = [&](const CiDependencyTable& table, uint32_t at, uint32_t count_at, bool scale) -> CiDpmStatus {
    for (uint32_t i = 0; i < table.count; ++i) {
      ByteView level = dpm.subview(at + i * ex::kSize, ex::kSize);
      uint32_t v = table.entries[i].voltage_mv;
      if (scale && !scaled(table.entries[i].voltage_mv, 0xFFFF, &v)) [[unlikely]] return CiDpmStatus::DoesNotFit;
      uint8_t div = 0;
      if (const CiDpmStatus s = divider(table.entries[i].clock_10khz, &div); s != CiDpmStatus::Ok) [[unlikely]] return s;
      put_be32(level, ex::kFrequency, table.entries[i].clock_10khz);
      put_be16(level, ex::kMinVoltage, v);
      level[ex::kMinPhases] = 1;
      level[ex::kDivider] = div;
    }
    dpm[count_at] = static_cast<uint8_t>(table.count);
    return CiDpmStatus::Ok;
  };
  if (const CiDpmStatus s = ext(pp.vce, dt::kVceLevel, dt::kVceLevelCount, true); s != CiDpmStatus::Ok) [[unlikely]] return s;
  // Section 7: both drivers leave the ACP voltage unscaled.
  if (const CiDpmStatus s = ext(pp.acp, dt::kAcpLevel, dt::kAcpLevelCount, false); s != CiDpmStatus::Ok) [[unlikely]] return s;
  if (const CiDpmStatus s = ext(pp.samu, dt::kSamuLevel, dt::kSamuLevelCount, true); s != CiDpmStatus::Ok) [[unlikely]] return s;
  t.vce_count = pp.vce.count;
  t.acp_count = pp.acp.count;
  t.samu_count = pp.samu.count;
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::arbiter_table() {
  ByteView arb(t.arbiter, sizeof(t.arbiter));
  for (uint32_t i = 0; i < t.sclk.count; ++i) {
    for (uint32_t j = 0; j < t.mclk.count; ++j) {
      const uint32_t sclk = t.sclk.levels[i].value, mclk = t.mclk.levels[j].value;
      CiArbTiming a;
      if (!bios.arbiter_timing(sclk, mclk, &a)) [[unlikely]] return CiDpmStatus::NoArbiterTiming;
      if (a.burst_time > 0x1F) [[unlikely]] return CiDpmStatus::DoesNotFit;
      ByteView entry = arb.subview((i * kCiMemoryLevels + j) * ae::kSize, ae::kSize);
      put_be32(entry, ae::kMcArbDramTiming, a.dram_timing);
      put_be32(entry, ae::kMcArbDramTiming2, ci_patch_arb_timing2(in.device_id, in.revision, in.memory.mc_seq_misc0, sclk, mclk, a.dram_timing2));
      entry[ae::kMcArbBurstTime] = a.burst_time;
    }
  }
  return CiDpmStatus::Ok;
}

void Builder::boot_levels() {
  const CiPowerPlay& pp = in.powerplay;
  // ci_populate_smc_initial_state: the first dependency entry at or above the boot state's level-0 clock replaces the 2.2 choice.
  for (uint32_t i = 0; i < pp.vddc_on_sclk.count; ++i) {
    if (pp.vddc_on_sclk.entries[i].clock_10khz >= in.boot.state_sclk_10khz) {
      t.graphics_boot_level = static_cast<uint8_t>(i);
      break;
    }
  }
  for (uint32_t i = 0; i < pp.vddc_on_mclk.count; ++i) {
    if (pp.vddc_on_mclk.entries[i].clock_10khz >= in.boot.state_mclk_10khz) {
      t.memory_boot_level = static_cast<uint8_t>(i);
      break;
    }
  }
  dpm[dt::kUvdBootLevel] = 0;
  dpm[dt::kVceBootLevel] = 0;
  dpm[dt::kAcpBootLevel] = 0;
  dpm[dt::kSamuBootLevel] = 0;
  dpm[dt::kGraphicsBootLevel] = t.graphics_boot_level;
  dpm[dt::kMemoryBootLevel] = t.memory_boot_level;
}

CiDpmStatus Builder::bapm_fields() {
  const CiPowerPlay& pp = in.powerplay;
  const tables::CiPowerTuneDefaults& defaults = ci_power_tune_defaults(in.device_id);
  if (pp.power_tune.present) {
    if (pp.power_tune.tdp > 0xFF || pp.power_tune.configurable_tdp > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
    put_be16(dpm, dt::kDefaultTdp, uint32_t{pp.power_tune.tdp} * 256);
    put_be16(dpm, dt::kTargetTdp, uint32_t{pp.power_tune.configurable_tdp} * 256);
  }
  dpm[dt::kDTETjOffset] = 0;
  dpm[dt::kGpuTjMax] = static_cast<uint8_t>(thermal_limits(in.chip).high / 1000);
  dpm[dt::kGpuTjHyst] = kCiGpuTjHyst;
  dpm[dt::kDTEAmbientTempBase] = static_cast<uint8_t>(defaults.dte_ambient_temp_base);
  if (pp.ppm.present) {
    const uint64_t limit = uint64_t{pp.ppm.dgpu_tdp} * 256 / 1000;
    const uint64_t temperature = uint64_t{pp.ppm.tj_max} * 256;
    if (limit > 0xFFFF || temperature > 0xFFFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
    put_be16(dpm, dt::kPPM_PkgPwrLimit, static_cast<uint32_t>(limit));
    put_be16(dpm, dt::kPPM_TemperatureLimit, static_cast<uint32_t>(temperature));
  }
  put_be32(dpm, dt::kBAPM_TEMP_GRADIENT, defaults.bapm_temp_gradient);
  for (uint32_t i = 0; i < dt::kBAPMTI_RElements; ++i) {
    put_be16(dpm, dt::kBAPMTI_R + i * dt::kBAPMTI_RStride, defaults.bapmti_r[i]);
    put_be16(dpm, dt::kBAPMTI_RC + i * dt::kBAPMTI_RCStride, defaults.bapmti_rc[i]);
  }
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::header_fields() {
  const CiPowerPlay& pp = in.powerplay;
  uint32_t flags = 0;
  if ((pp.platform_caps & pplib::ATOM_PP_PLATFORM_CAP_HARDWAREDC) != 0) flags |= msg::kPPSMC_SYSTEMFLAG_GPIO_DC;
  if ((pp.platform_caps & pplib::ATOM_PP_PLATFORM_CAP_STEPVDDC) != 0) flags |= msg::kPPSMC_SYSTEMFLAG_STEPVDDC;
  if (memory == DpmMemoryType::Gddr5) flags |= msg::kPPSMC_SYSTEMFLAG_GDDR5;
  put_be32(dpm, dt::kSystemFlags, flags);
  if (in.options.fps_limits) {
    put_be16(dpm, dt::kFpsHighT, 45);
    put_be16(dpm, dt::kFpsLowT, 30);
  }
  dpm[dt::kUVDInterval] = 1;
  dpm[dt::kVCEInterval] = 1;
  dpm[dt::kACPInterval] = 1;
  dpm[dt::kSAMUInterval] = 1;
  dpm[dt::kGraphicsVoltageChangeEnable] = 1;
  dpm[dt::kGraphicsThermThrottleEnable] = 1;
  dpm[dt::kGraphicsInterval] = 1;
  dpm[dt::kVoltageInterval] = 1;
  dpm[dt::kThermalInterval] = 1;
  const ThermalLimits limits = thermal_limits(in.chip);
  put_be16(dpm, dt::kTemperatureLimitHigh, static_cast<uint32_t>(limits.high) * 256 / 1000);
  put_be16(dpm, dt::kTemperatureLimitLow, static_cast<uint32_t>(limits.low) * 256 / 1000);
  dpm[dt::kMemoryVoltageChangeEnable] = 1;
  dpm[dt::kMemoryInterval] = 1;
  dpm[dt::kMemoryThermThrottleEnable] = 1;
  put_be16(dpm, dt::kVddcVddciDelta, kCiVddcVddciDelta);
  put_be16(dpm, dt::kVoltageResponseTime, 0);
  put_be16(dpm, dt::kPhaseResponseTime, 0);
  dpm[dt::kPCIeBootLinkLevel] = static_cast<uint8_t>(t.pcie.count - 1);
  dpm[dt::kPCIeGenInterval] = 1;
  dpm[dt::kSVI2Enable] = in.options.voltage_control == CiVoltageControl::Svi2 ? 1 : 0;
  dpm[dt::kThermGpio] = kCiThermGpio;
  put_be32(dpm, dt::kSclkStepSize, kCiSclkStepSize);
  uint32_t vddc = 0, vddci = 0, mvdd = 0;
  if (!scaled(in.boot.vddc_mv, 0xFFFF, &vddc) || !scaled(in.boot.vddci_mv, 0xFFFF, &vddci) || !scaled(in.boot.mvdd_mv, 0xFFFF, &mvdd)) [[unlikely]] {
    return CiDpmStatus::DoesNotFit;
  }
  put_be16(dpm, dt::kBootVddc, vddc);
  put_be16(dpm, dt::kBootVddci, vddci);
  put_be16(dpm, dt::kBootMVdd, mvdd);
  dpm[dt::kVRHotGpio] = in.options.vr_hot_gpio;
  dpm[dt::kAcDcGpio] = in.options.ac_dc_gpio;
  dpm[dt::kGraphicsDpmLevelCount] = static_cast<uint8_t>(t.sclk.count);
  dpm[dt::kMemoryDpmLevelCount] = static_cast<uint8_t>(t.mclk.count);
  return CiDpmStatus::Ok;
}

CiDpmStatus Builder::fuses() {
  const CiPowerPlay& pp = in.powerplay;
  t.fuses_valid = false;
  if (!in.options.power_containment) return CiDpmStatus::Ok;
  if (!pp.power_tune.present) [[unlikely]] return CiDpmStatus::BadFuses;
  ByteView f(t.fuses, sizeof(t.fuses));
  f.fill(0);
  const tables::CiPowerTuneDefaults& defaults = ci_power_tune_defaults(in.device_id);
  // BapmVddCVid*Sidd: one per CAC leakage entry, which must pair with the VDDC-on-engine-clock entries.
  if (pp.cac_count > kCiFuseEntries || pp.cac_count != pp.vddc_on_sclk.count) [[unlikely]] return CiDpmStatus::BadFuses;
  const bool evv = (pp.platform_caps & pplib::ATOM_PP_PLATFORM_CAP_EVV) != 0 && pp.cac_three_voltages;
  for (uint32_t i = 0; i < pp.cac_count; ++i) {
    const CiCacLeakage& c = pp.cac[i];
    if (evv) {
      f[pf::kBapmVddCVidLoSidd + i] = ci_convert_to_vid(c.vddc1);
      f[pf::kBapmVddCVidHiSidd + i] = ci_convert_to_vid(c.vddc2);
      f[pf::kBapmVddCVidHiSidd2 + i] = ci_convert_to_vid(c.vddc3);
    } else {
      f[pf::kBapmVddCVidLoSidd + i] = ci_convert_to_vid(c.vddc);
      f[pf::kBapmVddCVidHiSidd + i] = ci_convert_to_vid(c.leakage > 0xFFFF ? 0xFFFF : c.leakage);
    }
  }
  // VddCVid: the VDDC voltage table.
  for (uint32_t i = 0; i < in.vddc.count && i < kCiFuseEntries; ++i) f[pf::kVddCVid + i] = ci_convert_to_vid(in.vddc.entries[i].value_mv);
  f[pf::kSviLoadLineEn] = static_cast<uint8_t>(defaults.svi_load_line_en);
  f[pf::kSviLoadLineVddC] = static_cast<uint8_t>(defaults.svi_load_line_vddc);
  f[pf::kSviLoadLineTrimVddC] = kCiSviLoadLineTrim;
  f[pf::kSviLoadLineOffsetVddC] = 0;
  if (pp.power_tune.tdc > 0xFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
  put_be16(f, pf::kTDC_VDDC_PkgLimit, uint32_t{pp.power_tune.tdc} * 256);
  f[pf::kTDC_VDDC_ThrottleReleaseLimitPerc] = static_cast<uint8_t>(defaults.tdc_vddc_throttle_release_limit_perc);
  f[pf::kTDC_MAWt] = static_cast<uint8_t>(defaults.tdc_mawt);
  f[pf::kTdcWaterfallCtl] = static_cast<uint8_t>(defaults.tdc_waterfall_ctl);
  // FuzzyFan_PwmSetDelta: the BIOS sensitivity, or the default when it is 0 or has bit 15 set (radeon).
  const uint16_t sensitivity = pp.fan_output_sensitivity;
  put_be16(f, pf::kFuzzyFan_PwmSetDelta, sensitivity == 0 || (sensitivity & 0x8000) != 0 ? kCiFuzzyFanDefault : sensitivity);
  // GnbLPMLMaxVid / MinVid over the non-zero Hi and Lo VIDs of the 8 entries.
  uint8_t max_vid = 0, min_vid = 0xFF;
  for (uint32_t i = 0; i < kCiFuseEntries; ++i) {
    const uint8_t vids[2] = {f[pf::kBapmVddCVidHiSidd + i], f[pf::kBapmVddCVidLoSidd + i]};
    for (const uint8_t v : vids) {
      if (v == 0) continue;
      max_vid = v > max_vid ? v : max_vid;
      min_vid = v < min_vid ? v : min_vid;
    }
  }
  if (max_vid == 0 || min_vid == 0xFF) [[unlikely]] return CiDpmStatus::BadFuses;
  f[pf::kGnbLPMLMaxVid] = max_vid;
  f[pf::kGnbLPMLMinVid] = min_vid;
  const uint32_t hi = uint32_t{pp.power_tune.high_cac_leakage} / 100 * 256, lo = uint32_t{pp.power_tune.low_cac_leakage} / 100 * 256;
  if (hi > 0xFFFF || lo > 0xFFFF) [[unlikely]] return CiDpmStatus::DoesNotFit;
  put_be16(f, pf::kBapmVddCBaseLeakageHiSidd, hi);
  put_be16(f, pf::kBapmVddCBaseLeakageLoSidd, lo);
  t.fuses_valid = true;
  return CiDpmStatus::Ok;
}

}  // namespace

CiDpmStatus ci_build_tables(const CiDpmInputs& in, IAmdSiCiPmBios& bios, IAmdSiClockDividers& dividers, CiTables* out) {
  if (in.chip != Chip::Bonaire && in.chip != Chip::Hawaii) [[unlikely]] return CiDpmStatus::NotCi;
  const CiPowerPlay& pp = in.powerplay;
  if (pp.vddc_on_sclk.count > kCiDependencyEntries || pp.vddc_on_mclk.count > kCiDependencyEntries || pp.vddci_on_mclk.count > kCiDependencyEntries ||
      pp.mvdd_on_mclk.count > kCiDependencyEntries || pp.phase_count > kCiDependencyEntries || pp.cac_count > kCiDependencyEntries ||
      pp.uvd_count > kCiMultimediaLevels || pp.vce.count > kCiMultimediaLevels || pp.acp.count > kCiMultimediaLevels ||
      pp.samu.count > kCiMultimediaLevels || in.vddc.count > kCiDependencyEntries || in.vddci.count > kCiDependencyEntries ||
      in.mvdd.count > kCiDependencyEntries) [[unlikely]] {
    return CiDpmStatus::BadTable;
  }
  CiTables& t = *out;
  t = CiTables();
  // 5.9 steps 1 to 14.
  if (const CiDpmStatus s = ci_default_dpm_tables(in, &t); s != CiDpmStatus::Ok) [[unlikely]] return s;
  Builder b{in, bios, dividers, t, ByteView(t.dpm, sizeof(t.dpm)), dpm_memory_type(in.memory.mc_seq_misc0)};
  if (const CiDpmStatus s = b.voltage_tables(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  if (const CiDpmStatus s = b.ulv_level(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < t.sclk.count; ++i) {
    if (const CiDpmStatus s = b.graphics_level(i); s != CiDpmStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 0; i < t.mclk.count; ++i) {
    if (const CiDpmStatus s = b.memory_level(i); s != CiDpmStatus::Ok) [[unlikely]] return s;
  }
  b.link_levels();
  if (const CiDpmStatus s = b.acpi_level(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  if (const CiDpmStatus s = b.multimedia_levels(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  if (const CiDpmStatus s = b.arbiter_table(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  // UVD levels.
  for (uint32_t i = 0; i < pp.uvd_count; ++i) {
    ByteView level = b.dpm.subview(dt::kUvdLevel + i * uv::kSize, uv::kSize);
    uint32_t v = 0;
    if (!scaled(pp.uvd[i].voltage_mv, 0xFFFF, &v)) [[unlikely]] return CiDpmStatus::DoesNotFit;
    uint8_t vdiv = 0, ddiv = 0;
    if (const CiDpmStatus s = b.divider(pp.uvd[i].vclk_10khz, &vdiv); s != CiDpmStatus::Ok) [[unlikely]] return s;
    if (const CiDpmStatus s = b.divider(pp.uvd[i].dclk_10khz, &ddiv); s != CiDpmStatus::Ok) [[unlikely]] return s;
    put_be32(level, uv::kVclkFrequency, pp.uvd[i].vclk_10khz);
    put_be32(level, uv::kDclkFrequency, pp.uvd[i].dclk_10khz);
    put_be16(level, uv::kMinVddc, v);
    level[uv::kMinVddcPhases] = 1;
    level[uv::kVclkDivider] = vdiv;
    level[uv::kDclkDivider] = ddiv;
  }
  b.dpm[dt::kUvdLevelCount] = static_cast<uint8_t>(pp.uvd_count);
  t.uvd_count = pp.uvd_count;
  b.boot_levels();
  if (const CiDpmStatus s = b.bapm_fields(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  if (const CiDpmStatus s = b.header_fields(); s != CiDpmStatus::Ok) [[unlikely]] return s;
  return b.fuses();
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

AmdSiCiDpm::AmdSiCiDpm(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, IAmdSiCiEngineHooks* hooks)
    : access_(access), smc_(smc), chip_(chip), hooks_(hooks) {}

CiDpmStatus AmdSiCiDpm::send(uint32_t message) {
  if (smc_.send(message) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::send(uint32_t message, uint32_t argument) {
  if (smc_.send(message, argument) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::header_table(Smu7HeaderField field, uint32_t bytes, uint32_t* address) {
  uint32_t a = 0;
  if (smc_.smu7_header_word(field, &a) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
  const uint32_t limit = smc_.ram_limit();
  if (a == 0 || (a & 3) != 0 || a > limit || limit - a < bytes) [[unlikely]] return CiDpmStatus::NoFirmwareTable;
  *address = a;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::upload(const CiDpmInputs& in, const CiTables& t) {
  kernel::ScopedMutex lock(mutex_);
  if (chip_ != Chip::Bonaire && chip_ != Chip::Hawaii) [[unlikely]] return CiDpmStatus::NotCi;
  uploaded_ = false;
  if (const CiDpmStatus s = header_table(Smu7HeaderField::DpmTable, dt::kSize, &dpm_table_); s != CiDpmStatus::Ok) [[unlikely]] return s;
  if (const CiDpmStatus s = header_table(Smu7HeaderField::SoftRegisters, smc::ci::SMU7_SoftRegisters::kSize, &soft_registers_); s != CiDpmStatus::Ok)
      [[unlikely]] {
    return s;
  }
  if (const CiDpmStatus s = header_table(Smu7HeaderField::McArbDramTimingTable, sizeof(t.arbiter), &arbiter_table_); s != CiDpmStatus::Ok) [[unlikely]] {
    return s;
  }
  if (t.fuses_valid) {
    if (const CiDpmStatus s = header_table(Smu7HeaderField::PmFuseTable, sizeof(t.fuses), &fuse_table_); s != CiDpmStatus::Ok) [[unlikely]] return s;
  }
  if (t.ulv) access_.smc_write(g7::kCgUlvParameter, kCiUlvParameter);
  const ConstByteView dpm(t.dpm, sizeof(t.dpm));
  if (smc_.write_ram(dpm_table_ + kUploadStart, dpm.subview(kUploadStart, dt::kSize - kUploadStart)) != SmcStatus::Ok) [[unlikely]] {
    return CiDpmStatus::SmcFailed;
  }
  if (smc_.write_ram(arbiter_table_, ConstByteView(t.arbiter, sizeof(t.arbiter))) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
  if (t.fuses_valid) {
    // TdcWaterfallCtl is the first byte of its dword; LPMLTemperatureMin, Max and Reserved keep what the firmware has there.
    static_assert(pf::kTdcWaterfallCtl % 4 == 0);
    uint32_t word = 0;
    if (smc_.read_ram_word(fuse_table_ + pf::kTdcWaterfallCtl, &word) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
    uint8_t fuses[sizeof(t.fuses)];
    ByteView f(fuses, sizeof(fuses));
    f.copy_from(ConstByteView(t.fuses, sizeof(t.fuses)));
    f[pf::kLPMLTemperatureMin] = static_cast<uint8_t>(word >> 16);
    f[pf::kLPMLTemperatureMax] = static_cast<uint8_t>(word >> 8);
    f[pf::kReserved] = static_cast<uint8_t>(word);
    if (smc_.write_ram(fuse_table_, ConstByteView(fuses, sizeof(fuses))) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
  }
  options_ = in.options;
  power_tune_ = in.powerplay.power_tune;
  const CiPowerPlay& pp = in.powerplay;
  ac_max_vddc_ = pp.vddc_on_sclk.count != 0 ? pp.vddc_on_sclk.entries[pp.vddc_on_sclk.count - 1].voltage_mv : 0;
  dc_max_vddc_ = pp.dc_max_vddc != 0 ? pp.dc_max_vddc : ac_max_vddc_;
  uvd_count_ = pp.uvd_count;
  for (uint32_t i = 0; i < uvd_count_; ++i) uvd_voltage_[i] = pp.uvd[i].voltage_mv;
  vce_count_ = pp.vce.count;
  for (uint32_t i = 0; i < vce_count_; ++i) {
    vce_voltage_[i] = pp.vce.entries[i].voltage_mv;
    vce_clock_[i] = pp.vce.entries[i].clock_10khz;
  }
  has_ulv_ = t.ulv;
  ulv_enabled_ = false;
  containment_ = 0;
  cac_enabled_ = false;
  mclk_mask_ = t.mclk.enabled_mask();
  sclk_mask_ = t.sclk.enabled_mask();
  mclk_level0_cleared_ = false;
  uvd_on_ = vce_on_ = false;
  uvd_mask_ = vce_mask_ = 0;
  vce_boot_level_ = 0;
  uploaded_ = true;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::upload_levels(const CiTables& t, bool graphics, bool memory) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  const ConstByteView dpm(t.dpm, sizeof(t.dpm));
  static_assert(dt::kGraphicsLevel % 4 == 0 && dt::kMemoryLevel % 4 == 0);
  if (graphics) {
    if (smc_.write_ram(dpm_table_ + dt::kGraphicsLevel, dpm.subview(dt::kGraphicsLevel, dt::kGraphicsLevelElements * dt::kGraphicsLevelStride)) !=
            SmcStatus::Ok ||
        smc_.write_ram_bytes(dpm_table_ + dt::kGraphicsDpmLevelCount, dpm.subview(dt::kGraphicsDpmLevelCount, 1)) != SmcStatus::Ok) [[unlikely]] {
      return CiDpmStatus::SmcFailed;
    }
  }
  if (memory) {
    if (smc_.write_ram(dpm_table_ + dt::kMemoryLevel, dpm.subview(dt::kMemoryLevel, dt::kMemoryLevelElements * dt::kMemoryLevelStride)) !=
            SmcStatus::Ok ||
        smc_.write_ram_bytes(dpm_table_ + dt::kMemoryDpmLevelCount, dpm.subview(dt::kMemoryDpmLevelCount, 1)) != SmcStatus::Ok) [[unlikely]] {
      return CiDpmStatus::SmcFailed;
    }
  }
  if ((graphics || memory) && smc_.write_ram(arbiter_table_, ConstByteView(t.arbiter, sizeof(t.arbiter))) != SmcStatus::Ok) [[unlikely]] {
    return CiDpmStatus::SmcFailed;
  }
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::set_enabled_masks(uint32_t sclk_mask, uint32_t mclk_mask) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (sclk_mask != 0) {
    if (const CiDpmStatus s = send(msg::kSCLKDPM_SetEnabledMask, sclk_mask); s != CiDpmStatus::Ok) [[unlikely]] return s;
    sclk_mask_ = sclk_mask;
  }
  if (!options_.mclk_dpm || mclk_mask == 0) return CiDpmStatus::Ok;
  // ci_generate_dpm_level_enable_mask: while UVD runs, memory level 0 stays off (and is given back when UVD stops).
  uint32_t mask = mclk_mask;
  mclk_level0_cleared_ = false;
  if (uvd_on_ && (mask & 1) != 0) {
    mask &= ~1u;
    mclk_level0_cleared_ = true;
  }
  if (mask == 0) return CiDpmStatus::Ok;
  if (const CiDpmStatus s = send(msg::kMCLKDPM_SetEnabledMask, mask); s != CiDpmStatus::Ok) [[unlikely]] return s;
  mclk_mask_ = mask;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::write_soft_register(uint32_t offset, uint32_t value) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if ((offset & 3) != 0 || offset > smc::ci::SMU7_SoftRegisters::kSize - 4) [[unlikely]] return CiDpmStatus::NoFirmwareTable;
  if (smc_.write_ram_word(soft_registers_ + offset, value) != SmcStatus::Ok) [[unlikely]] return CiDpmStatus::SmcFailed;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::enable_ulv(bool enable) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (!has_ulv_) return CiDpmStatus::Ok;
  if (const CiDpmStatus s = send(enable ? msg::kEnableULV : msg::kDisableULV); s != CiDpmStatus::Ok) [[unlikely]] return s;
  ulv_enabled_ = enable;
  return CiDpmStatus::Ok;
}

CiDpmStatus AmdSiCiDpm::enable_cac(bool enable) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (!options_.cac) return CiDpmStatus::Ok;
  if (enable) {
    if (const CiDpmStatus s = send(msg::kEnableCac); s != CiDpmStatus::Ok) [[unlikely]] return s;
    cac_enabled_ = true;
    return CiDpmStatus::Ok;
  }
  if (!cac_enabled_) return CiDpmStatus::Ok;
  cac_enabled_ = false;
  return send(msg::kDisableCac);
}

CiDpmStatus AmdSiCiDpm::enable_power_containment(bool enable) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (!options_.power_containment) return CiDpmStatus::Ok;
  if (enable) {
    if (options_.bapm) {
      if (const CiDpmStatus s = send(msg::kEnableDTE); s != CiDpmStatus::Ok) [[unlikely]] return s;
      containment_ |= kCiContainmentBapm;
    }
    if (options_.tdc_limit) {
      if (const CiDpmStatus s = send(msg::kTDCLimitEnable); s != CiDpmStatus::Ok) [[unlikely]] return s;
      containment_ |= kCiContainmentTdc;
    }
    if (options_.pkg_pwr_limit) {
      if (const CiDpmStatus s = send(msg::kPkgPwrLimitEnable); s != CiDpmStatus::Ok) [[unlikely]] return s;
      containment_ |= kCiContainmentPkgPwr;
      // The maximum power delivery limit of a revision 1 table, 255 W for revision 0.
      const uint32_t limit = power_tune_.revision >= 1 ? power_tune_.maximum_power_delivery_limit : 255;
      if (const CiDpmStatus s = send(msg::kPkgPwrSetLimit, limit * 256); s != CiDpmStatus::Ok) [[unlikely]] return s;
    }
    return CiDpmStatus::Ok;
  }
  CiDpmStatus first = CiDpmStatus::Ok;
  auto off = [&](uint32_t flag, uint32_t message) {
    if ((containment_ & flag) == 0) return;
    const CiDpmStatus s = send(message);
    if (s != CiDpmStatus::Ok && first == CiDpmStatus::Ok) first = s;
  };
  off(kCiContainmentTdc, msg::kTDCLimitDisable);
  off(kCiContainmentBapm, msg::kDisableDTE);
  off(kCiContainmentPkgPwr, msg::kPkgPwrLimitDisable);
  containment_ = 0;
  return first;
}

CiDpmStatus AmdSiCiDpm::set_power_level(uint32_t adjustment) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (!options_.power_containment) return CiDpmStatus::Ok;
  const uint32_t a = adjustment > 100 ? 100 : adjustment;
  return send(msg::kOverDriveSetTargetTdp, (100 - a) * uint32_t{power_tune_.configurable_tdp} / 100);
}

uint32_t AmdSiCiDpm::multimedia_mask(const uint16_t* voltages, uint32_t count, bool ac_power, bool all) const {
  const uint16_t limit = ac_power ? ac_max_vddc_ : dc_max_vddc_;
  uint32_t mask = 0;
  for (uint32_t i = count; i-- > 0;) {
    if (voltages[i] > limit) continue;
    mask |= 1u << i;
    if (!all) break;
  }
  return mask;
}

void AmdSiCiDpm::set_boot_level_field(uint32_t shift, uint8_t level) {
  const uint32_t value = access_.smc_read(g7::kDpmTable475);
  access_.smc_write(g7::kDpmTable475, (value & ~(0xFFu << shift)) | (uint32_t{level} << shift));
}

CiDpmStatus AmdSiCiDpm::uvd_dpm(bool on, bool ac_power) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (on) {
    const uint8_t boot = options_.uvd_dpm || uvd_count_ == 0 ? 0 : static_cast<uint8_t>(uvd_count_ - 1);
    set_boot_level_field(g7::kDpmTable475_UvdbootlevelShift, boot);
    uvd_mask_ = multimedia_mask(uvd_voltage_, uvd_count_, ac_power, options_.uvd_dpm);
    if (const CiDpmStatus s = send(msg::kUVDDPM_SetEnabledMask, uvd_mask_); s != CiDpmStatus::Ok) [[unlikely]] return s;
    if ((mclk_mask_ & 1) != 0) {
      mclk_mask_ &= ~1u;
      mclk_level0_cleared_ = true;
      if (const CiDpmStatus s = send(msg::kMCLKDPM_SetEnabledMask, mclk_mask_); s != CiDpmStatus::Ok) [[unlikely]] return s;
    }
    if (const CiDpmStatus s = send(msg::kUVDDPM_Enable); s != CiDpmStatus::Ok) [[unlikely]] return s;
    uvd_on_ = true;
    return CiDpmStatus::Ok;
  }
  if (mclk_level0_cleared_) {
    mclk_mask_ |= 1;
    mclk_level0_cleared_ = false;
    if (const CiDpmStatus s = send(msg::kMCLKDPM_SetEnabledMask, mclk_mask_); s != CiDpmStatus::Ok) [[unlikely]] return s;
  }
  uvd_on_ = false;
  return send(msg::kUVDDPM_Disable);
}

CiDpmStatus AmdSiCiDpm::vce_dpm(bool on, bool ac_power) {
  kernel::ScopedMutex lock(mutex_);
  if (!uploaded_) [[unlikely]] return CiDpmStatus::NotUploaded;
  if (on) {
    if (hooks_ != nullptr) hooks_->vce_clock_gating(false);
    // The first entry with evclk at or above 30000, else the last.
    uint8_t boot = vce_count_ != 0 ? static_cast<uint8_t>(vce_count_ - 1) : 0;
    for (uint32_t i = 0; i < vce_count_; ++i) {
      if (vce_clock_[i] >= kCiVceEncodeMinimum) {
        boot = static_cast<uint8_t>(i);
        break;
      }
    }
    vce_boot_level_ = boot;
    set_boot_level_field(g7::kDpmTable475_VcebootlevelShift, boot);
    vce_mask_ = multimedia_mask(vce_voltage_, vce_count_, ac_power, true);
    if (const CiDpmStatus s = send(msg::kVCEDPM_SetEnabledMask, vce_mask_); s != CiDpmStatus::Ok) [[unlikely]] return s;
    if (const CiDpmStatus s = send(msg::kVCEDPM_Enable); s != CiDpmStatus::Ok) [[unlikely]] return s;
    vce_on_ = true;
    return CiDpmStatus::Ok;
  }
  if (hooks_ != nullptr) hooks_->vce_clock_gating(true);
  vce_on_ = false;
  return send(msg::kVCEDPM_Disable);
}

}  // namespace hardware::amd_si
