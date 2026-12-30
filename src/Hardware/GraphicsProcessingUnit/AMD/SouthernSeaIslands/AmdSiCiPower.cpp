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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

namespace hardware::amd_si {
namespace {

namespace g7 = reg::gfx7;
namespace msg = smc::msg;
namespace soft = smc::ci::SMU7_SoftRegisters;
namespace pin = amd_atom::legacy::ATOM_GPIO_PIN_ASSIGNMENT;
using amd_atom::AtomError;

constexpr uint32_t kCommonHeader = 4;   // ATOM_COMMON_TABLE_HEADER

// SMC_SCRATCH9 bits 15:8: the arbiter set the firmware left in use.
constexpr driver::RegisterField kScratch9ArbSet{8, 8};

// Voltage change control (CISLANDS_VRC_DFLT0..7, into CG_FTV_0..7) and the other start-up constants the reference drivers use.
constexpr uint32_t kCgFtv[8] = {g7::kCgFtv0, g7::kCgFtv1, g7::kCgFtv2, g7::kCgFtv3, g7::kCgFtv4, g7::kCgFtv5, g7::kCgFtv6, g7::kCgFtv7};
constexpr uint32_t kVrcDefault[8] = {0x3FFFC000, 0x00000400, 0x00C00080, 0x00C00200, 0x00C01680, 0x00C00033, 0x00C00033, 0x3FFFC000};
constexpr uint32_t kSstDefault = 0xC8, kSstuDefault = 0;                // R600_SST_DFLT / R600_SSTU_DFLT
constexpr uint32_t kDisplayGapIgnore = 3, kDisplayGapVblankOrWm = 0, kDisplayGapVblank = 1;   // R600_PM_DISPLAY_GAP_*
constexpr uint32_t kVoltageChangeTimeout = 0x1000;
constexpr uint32_t kDpmEventSourceDigital = 2;                          // RADEON_DPM_EVENT_SRC_DIGITAL
constexpr uint32_t kLcacMcStart = 0x05, kLcacCplStart = 0x100005;       // ci_enable_sclk_mclk_dpm
constexpr uint32_t kLcacMcRun = 0x400005, kLcacCplRun = 0x500005;
constexpr uint32_t kLcacSettleUs = 10;
constexpr uint32_t kPreVBlankGap = 0x64;
constexpr uint32_t kDefaultRefreshHz = 60, kNoDisplayVblankUs = 500, kVblankMargin = 200;
// ci_dpm_vblank_too_short.
constexpr uint32_t kSwitchLimitGddr5Us = 450, kSwitchLimitUs = 300, kSwitchMaxRefreshHz = 120;

constexpr uint32_t kMvddCap = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_MVDDCONTROL;
constexpr uint32_t kVddciCap = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL;
constexpr uint32_t kRegulatorHotCap = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_REGULATOR_HOT;
constexpr uint32_t kHardwareDcCap = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_HARDWAREDC;

bool is_ci(Chip chip) { return chip == Chip::Bonaire || chip == Chip::Hawaii; }

// The GPIO LUT and SVID2 objects of one voltage type: which exists (GPIO first), and the LUT. A missing voltage object table is "neither".
CiPowerStatus probe_rail(const amd_atom::AmdAtomImage& image, uint8_t type, CiVoltageControl* control, amd_atom::AtomGpioVoltageLut* lut) {
  *control = CiVoltageControl::None;
  bool found = false;
  amd_atom::AtomVoltageObject object;
  AtomError e = amd_atom::find_voltage_object(image, type, amd_atom::kVoltageObjGpioLut, &found, &object);
  if (e == AtomError::TableMissing) return CiPowerStatus::Ok;
  if (e != AtomError::None) [[unlikely]] return CiPowerStatus::BadBios;
  if (found) {
    if (amd_atom::read_gpio_voltage_lut(image, object, lut) != AtomError::None) [[unlikely]] return CiPowerStatus::BadBios;
    *control = CiVoltageControl::Gpio;
    return CiPowerStatus::Ok;
  }
  e = amd_atom::find_voltage_object(image, type, amd_atom::kVoltageObjSvid2, &found, &object);
  if (e != AtomError::None) [[unlikely]] return CiPowerStatus::BadBios;
  if (found) *control = CiVoltageControl::Svi2;
  return CiPowerStatus::Ok;
}

// A GPIO voltage table from the LUT, the `slots` highest entries kept (si_trim_voltage_table_to_fit_state_table).
CiPowerStatus gpio_table(const amd_atom::AtomGpioVoltageLut& lut, uint32_t slots, CiVoltageTable* out) {
  *out = CiVoltageTable();
  const uint32_t skip = lut.count > slots ? lut.count - slots : 0;
  for (uint32_t i = skip; i < lut.count; ++i) {
    if (lut.entries[i].gpio_pattern > 0xFF) [[unlikely]] return CiPowerStatus::BadTable;
    out->entries[out->count] = CiVoltageEntry{lut.entries[i].mv, lut.entries[i].gpio_pattern};
    ++out->count;
  }
  if (lut.gpio_mask > 0xFF) [[unlikely]] return CiPowerStatus::BadTable;
  out->mask_low = lut.gpio_mask;
  return CiPowerStatus::Ok;
}

CiPowerStatus rail_table(CiVoltageControl control, const amd_atom::AtomGpioVoltageLut& lut, const CiDependencyTable& dependency, uint32_t slots,
                         CiVoltageTable* out) {
  *out = CiVoltageTable();
  if (control == CiVoltageControl::Gpio) return gpio_table(lut, slots, out);
  if (control == CiVoltageControl::Svi2) *out = ci_svi2_voltage_table(dependency, slots);
  return CiPowerStatus::Ok;
}

constexpr bool valid_lanes(uint32_t lanes) {
  return lanes == 1 || lanes == 2 || lanes == 4 || lanes == 8 || lanes == 12 || lanes == 16;
}

void widen(uint8_t gen, uint16_t lanes, uint8_t* min_gen, uint8_t* max_gen, uint16_t* min_lanes, uint16_t* max_lanes) {
  *max_gen = gen > *max_gen ? gen : *max_gen;
  *min_gen = gen < *min_gen ? gen : *min_gen;
  *max_lanes = lanes > *max_lanes ? lanes : *max_lanes;
  *min_lanes = lanes < *min_lanes ? lanes : *min_lanes;
}

uint32_t highest_bit(uint32_t mask) { return 31u - static_cast<uint32_t>(__builtin_clz(mask)); }
uint32_t lowest_bit(uint32_t mask) { return static_cast<uint32_t>(__builtin_ctz(mask)); }

}  // namespace

const char* ci_power_status_name(CiPowerStatus status) {
  switch (status) {
    case CiPowerStatus::Ok: return "ok";
    case CiPowerStatus::NotCi: return "not Bonaire or Hawaii";
    case CiPowerStatus::BadBios: return "bad BIOS table";
    case CiPowerStatus::NoStates: return "no PowerPlay states";
    case CiPowerStatus::BadState: return "state without levels";
    case CiPowerStatus::BadTable: return "GPIO voltage table does not fit";
    case CiPowerStatus::SmcRunning: return "SMC already running";
    case CiPowerStatus::NoFirmware: return "no SMC firmware";
    case CiPowerStatus::SmcFailed: return "SMC failed";
    case CiPowerStatus::StartTimeout: return "SMC interrupts never enabled";
    case CiPowerStatus::DpmFailed: return "DPM tables failed";
    case CiPowerStatus::ThermalFailed: return "thermal controller failed";
    case CiPowerStatus::NotEnabled: return "DPM not enabled";
    case CiPowerStatus::LevelTimeout: return "forced level not reached";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// From the video BIOS

CiPowerStatus ci_voltage_setup(const amd_atom::AmdAtomImage& image, const CiPowerPlay& powerplay, CiVoltageSetup* out) {
  CiVoltageSetup s;
  s.platform_caps = powerplay.platform_caps;
  // The LUTs are about 200 bytes each: one at a time.
  amd_atom::AtomGpioVoltageLut lut;
  if (const CiPowerStatus r = probe_rail(image, amd_atom::kVoltageTypeVddc, &s.vddc, &lut); r != CiPowerStatus::Ok) [[unlikely]] return r;
  if (const CiPowerStatus r = rail_table(s.vddc, lut, powerplay.vddc_on_mclk, kCiVddcLevels, &s.vddc_table); r != CiPowerStatus::Ok) [[unlikely]] {
    return r;
  }
  if ((s.platform_caps & kVddciCap) != 0) {
    if (const CiPowerStatus r = probe_rail(image, amd_atom::kVoltageTypeVddci, &s.vddci, &lut); r != CiPowerStatus::Ok) [[unlikely]] return r;
    if (s.vddci == CiVoltageControl::None) s.platform_caps &= ~kVddciCap;
    if (const CiPowerStatus r = rail_table(s.vddci, lut, powerplay.vddci_on_mclk, kCiVddciLevels, &s.vddci_table); r != CiPowerStatus::Ok)
        [[unlikely]] {
      return r;
    }
  }
  if ((s.platform_caps & kMvddCap) != 0) {
    if (const CiPowerStatus r = probe_rail(image, amd_atom::kVoltageTypeMvddc, &s.mvdd, &lut); r != CiPowerStatus::Ok) [[unlikely]] return r;
    if (s.mvdd == CiVoltageControl::None) s.platform_caps &= ~kMvddCap;
    if (const CiPowerStatus r = rail_table(s.mvdd, lut, powerplay.mvdd_on_mclk, kCiMvddLevels, &s.mvdd_table); r != CiPowerStatus::Ok)
        [[unlikely]] {
      return r;
    }
  }
  *out = s;
  return CiPowerStatus::Ok;
}

void ci_apply_voltage_setup(const CiVoltageSetup& setup, CiDpmInputs* in) {
  in->vddc = setup.vddc_table;
  in->vddci = setup.vddci_table;
  in->mvdd = setup.mvdd_table;
  in->options.voltage_control = setup.vddc;
  in->options.vddci_control = setup.vddci;
  in->options.mvdd_control = setup.mvdd;
  in->options.vddci_controlled = setup.vddci != CiVoltageControl::None;
  in->options.mvdd_controlled = setup.mvdd != CiVoltageControl::None;
  in->powerplay.platform_caps = setup.platform_caps;
}

CiPowerStatus ci_gpio_pins(const amd_atom::AmdAtomImage& image, uint32_t platform_caps, CiGpioPins* out) {
  CiGpioPins p;
  const amd_atom::AtomTable table = image.data_table(amd_atom::data::kGPIO_Pin_LUT);
  if (table.error != AtomError::None && table.error != AtomError::TableMissing) [[unlikely]] return CiPowerStatus::BadBios;
  if (table.present()) {
    const amd_atom::AtomTableReader t(image, table);
    const uint32_t count = table.size < kCommonHeader ? 0 : (table.size - kCommonHeader) / pin::kSize;
    for (uint32_t i = 0; i < count; ++i) {
      const amd_atom::AtomTableReader e = t.at(kCommonHeader + i * pin::kSize);
      uint8_t shift = 0, id = 0;
      if (!e.u8(pin::ucGpioPinBitShift, &shift) || !e.u8(pin::ucGPIO_ID, &id)) [[unlikely]] return CiPowerStatus::BadBios;
      // radeon_atombios_lookup_gpio: the first entry with the id.
      if (id == amd_atom::fw::VDDC_VRHOT_GPIO_PINID && p.vr_hot == kCiNoGpio) p.vr_hot = shift;
      if (id == amd_atom::fw::PP_AC_DC_SWITCH_GPIO_PINID && p.ac_dc == kCiNoGpio) p.ac_dc = shift;
      if (id == amd_atom::fw::VDDC_PCC_GPIO_PINID && p.pcc == kCiNoGpio) p.pcc = shift;
    }
  }
  p.platform_caps = platform_caps & ~(kRegulatorHotCap | kHardwareDcCap);
  if (p.vr_hot != kCiNoGpio) p.platform_caps |= kRegulatorHotCap;
  if (p.ac_dc != kCiNoGpio) p.platform_caps |= kHardwareDcCap;
  *out = p;
  return CiPowerStatus::Ok;
}

void ci_apply_gpio_pins(const CiGpioPins& pins, CiDpmInputs* in) {
  in->options.vr_hot_gpio = pins.vr_hot;
  in->options.ac_dc_gpio = pins.ac_dc;
  in->powerplay.platform_caps = (in->powerplay.platform_caps & ~(kRegulatorHotCap | kHardwareDcCap)) |
                                (pins.platform_caps & (kRegulatorHotCap | kHardwareDcCap));
}

uint32_t ci_pcc_cnb_pwrmgt(uint8_t pcc_shift, uint32_t v) {
  switch (pcc_shift) {
    case 0: return (v & ~g7::kCnbPwrmgtCntl_GnbSlowMode.mask()) | g7::kCnbPwrmgtCntl_GnbSlowMode.place(1);
    case 1: return (v & ~g7::kCnbPwrmgtCntl_GnbSlowMode.mask()) | g7::kCnbPwrmgtCntl_GnbSlowMode.place(2);
    case 2: return v | g7::kCnbPwrmgtCntl_GnbSlow.mask();
    case 3: return v | g7::kCnbPwrmgtCntl_ForceNbPs1.mask();
    case 4: return v | g7::kCnbPwrmgtCntl_DpmEnabled.mask();
    default: return v;
  }
}

uint16_t ci_lanes_from_link_width(uint32_t code) {
  constexpr uint16_t kLanes[6] = {16, 1, 2, 4, 8, 12};
  return code < 6 ? kLanes[code] : 16;
}

uint8_t ci_system_gen_mask(uint32_t max_link_speed) {
  uint8_t mask = kCiSystemGen1;
  mask |= max_link_speed >= 2 ? kCiSystemGen2 : 0;
  mask |= max_link_speed >= 3 ? kCiSystemGen3 : 0;
  return mask;
}

uint8_t ci_level_pcie_gen(uint8_t system_gen_mask, uint8_t table_gen) {
  const uint8_t wanted = table_gen > kCiPcieGen3 ? kCiPcieGen3 : table_gen;
  for (uint8_t gen = wanted; gen > kCiPcieGen1; --gen) {
    if ((system_gen_mask & (1u << gen)) != 0) return gen;
  }
  return kCiPcieGen1;
}

uint16_t ci_level_pcie_lanes(uint16_t boot_lanes, uint16_t table_lanes) { return valid_lanes(table_lanes) ? table_lanes : boot_lanes; }

CiPowerStatus ci_power_states(const amd_atom::AmdAtomPowerPlay& powerplay, const CiBootLink& boot, uint8_t system_gen_mask, CiPowerStates* out) {
  CiPowerStates s;
  // ci_dpm_init: the ranges start empty (minimum generation 3 and 16 lanes, maximum generation 1 and 0 lanes).
  uint8_t ps_min_gen = kCiPcieGen3, ps_max_gen = kCiPcieGen1, perf_min_gen = kCiPcieGen3, perf_max_gen = kCiPcieGen1;
  uint16_t ps_min_lanes = 16, ps_max_lanes = 0, perf_min_lanes = 16, perf_max_lanes = 0;
  bool use_ps = false, use_perf = false;
  const uint32_t clock_infos = powerplay.header().clock_info_count;
  amd_atom::AtomPplibState state;
  for (uint32_t i = 0; i < powerplay.state_count(); ++i) {
    if (powerplay.state(i, &state) != AtomError::None) [[unlikely]] return CiPowerStatus::BadBios;
    amd_atom::AtomPplibNonClockInfo info;
    if (powerplay.non_clock_info(state.non_clock_index, &info) != AtomError::None) [[unlikely]] return CiPowerStatus::BadBios;
    CiPowerState ps;
    ps.classification = info.classification;
    ps.classification2 = info.classification2;
    for (uint32_t j = 0; j < state.level_count; ++j) {
      const uint8_t index = state.clock_indices[j];
      if (clock_infos != 0 && index >= clock_infos) continue;
      if (ps.level_count >= kCiStateLevels) break;
      amd_atom::AtomPplibClockInfo clock;
      if (powerplay.clock_info(index, amd_atom::AtomPplibClockKind::SeaIslands, &clock) != AtomError::None) [[unlikely]] {
        return CiPowerStatus::BadBios;
      }
      CiPowerLevel level{clock.sclk_10khz, clock.mclk_10khz, ci_level_pcie_gen(system_gen_mask, clock.pcie_gen),
                         ci_level_pcie_lanes(boot.pcie_lanes, clock.pcie_lanes)};
      if ((ps.classification & amd_atom::pplib::ATOM_PPLIB_CLASSIFICATION_ACPI) != 0) s.acpi_pcie_gen = level.pcie_gen;
      if (ps.boot()) level = CiPowerLevel{boot.sclk_10khz, boot.mclk_10khz, boot.pcie_gen, boot.pcie_lanes};
      const uint8_t ui = ps.ui_class();
      if (ui == amd_atom::pplib::ATOM_PPLIB_CLASSIFICATION_UI_BATTERY) {
        use_ps = true;
        widen(level.pcie_gen, level.pcie_lanes, &ps_min_gen, &ps_max_gen, &ps_min_lanes, &ps_max_lanes);
      } else if (ui == amd_atom::pplib::ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE) {
        use_perf = true;
        widen(level.pcie_gen, level.pcie_lanes, &perf_min_gen, &perf_max_gen, &perf_min_lanes, &perf_max_lanes);
      }
      ps.levels[ps.level_count] = level;
      ++ps.level_count;
    }
    const uint8_t ui = ps.ui_class();
    if (ui == amd_atom::pplib::ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE && !s.has_performance) {
      s.performance = ps;
      s.has_performance = true;
    } else if (ui == amd_atom::pplib::ATOM_PPLIB_CLASSIFICATION_UI_BATTERY && !s.has_battery) {
      s.battery = ps;
      s.has_battery = true;
    }
    if (ps.boot() && !s.has_boot) {
      s.boot = ps;
      s.has_boot = true;
    }
  }
  // ci_setup_default_pcie_tables: one kind stands in for the other; neither cannot be run.
  if (!use_ps && !use_perf) [[unlikely]] return CiPowerStatus::NoStates;
  if (!use_ps) {
    ps_min_gen = perf_min_gen;
    ps_max_gen = perf_max_gen;
    ps_min_lanes = perf_min_lanes;
    ps_max_lanes = perf_max_lanes;
  } else if (!use_perf) {
    perf_min_gen = ps_min_gen;
    perf_max_gen = ps_max_gen;
    perf_min_lanes = ps_min_lanes;
    perf_max_lanes = ps_max_lanes;
  }
  s.pcie = CiPcieCaps{ps_min_gen, ps_max_gen, perf_min_gen, perf_max_gen, ps_min_lanes, ps_max_lanes, perf_min_lanes, perf_max_lanes};
  *out = s;
  return CiPowerStatus::Ok;
}

bool ci_vblank_too_short(bool gddr5, uint32_t refresh_hz, uint32_t vblank_us) {
  if (refresh_hz > kSwitchMaxRefreshHz) return true;
  return vblank_us < (gddr5 ? kSwitchLimitGddr5Us : kSwitchLimitUs);
}

CiPowerStatus ci_adjust_state(const CiPowerState& requested, const CiAdjustInputs& in, CiPowerState* out) {
  if (requested.level_count == 0 || requested.level_count > kCiStateLevels) [[unlikely]] return CiPowerStatus::BadState;
  CiPowerState s = requested;
  if (!s.vce_active) s.evclk_10khz = s.ecclk_10khz = 0;
  const bool no_mclk_switching = in.active_crtcs > 1 || in.vblank_too_short;
  if (!in.ac_power) {
    for (uint32_t i = 0; i < s.level_count; ++i) {
      CiPowerLevel& l = s.levels[i];
      if (in.dc_max_mclk_10khz != 0 && l.mclk_10khz > in.dc_max_mclk_10khz) l.mclk_10khz = in.dc_max_mclk_10khz;
      if (in.dc_max_sclk_10khz != 0 && l.sclk_10khz > in.dc_max_sclk_10khz) l.sclk_10khz = in.dc_max_sclk_10khz;
    }
  }
  const uint32_t top = s.level_count - 1;
  uint32_t sclk = s.levels[0].sclk_10khz;
  uint32_t mclk = no_mclk_switching ? s.levels[top].mclk_10khz : s.levels[0].mclk_10khz;
  if (s.vce_active) {
    sclk = sclk < s.vce_sclk_10khz ? s.vce_sclk_10khz : sclk;
    mclk = mclk < s.vce_mclk_10khz ? s.vce_mclk_10khz : mclk;
  }
  s.levels[0].sclk_10khz = sclk;
  s.levels[0].mclk_10khz = mclk;
  if (s.level_count > 1) {
    CiPowerLevel& l0 = s.levels[0];
    CiPowerLevel& l1 = s.levels[1];
    if (l1.sclk_10khz < l0.sclk_10khz) l1.sclk_10khz = l0.sclk_10khz;
    if (no_mclk_switching) {
      if (l0.mclk_10khz < l1.mclk_10khz) l0.mclk_10khz = l1.mclk_10khz;
    } else if (l1.mclk_10khz < l0.mclk_10khz) {
      l1.mclk_10khz = l0.mclk_10khz;
    }
  }
  *out = s;
  return CiPowerStatus::Ok;
}

CiLevelMasks ci_level_masks(const CiTables& tables, const CiPowerState& state) {
  CiLevelMasks m;
  if (state.level_count == 0) return m;
  const CiPowerLevel& lo = state.levels[0];
  const CiPowerLevel& hi = state.levels[state.level_count > 1 ? 1 : 0];
  auto single = [](const CiDpmLevels& levels, uint32_t low, uint32_t high) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < levels.count && i < kCiGraphicsLevels; ++i) {
      const uint32_t v = levels.levels[i].value;
      mask |= uint32_t{v >= low && v <= high} << i;
    }
    return mask;
  };
  m.sclk = single(tables.sclk, lo.sclk_10khz, hi.sclk_10khz);
  m.mclk = single(tables.mclk, lo.mclk_10khz, hi.mclk_10khz);
  const CiDpmLevels& p = tables.pcie;
  for (uint32_t i = 0; i < p.count && i < kCiGraphicsLevels; ++i) {
    const CiDpmLevel& l = p.levels[i];
    const bool in_range = l.value >= lo.pcie_gen && l.value <= hi.pcie_gen && l.param >= lo.pcie_lanes && l.param <= hi.pcie_lanes;
    bool duplicate = false;
    for (uint32_t j = 0; j < i; ++j) {
      duplicate |= (m.pcie & (1u << j)) != 0 && p.levels[j].value == l.value && p.levels[j].param == l.param;
    }
    m.pcie |= uint32_t{in_range && !duplicate} << i;
  }
  return m;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

AmdSiCiPower::AmdSiCiPower(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, IAmdSiCiEngineHooks* hooks)
    : access_(access), smc_(smc), chip_(chip), dpm_(access, smc, chip, hooks), thermal_(access, smc, chip) {}

CiPowerStatus AmdSiCiPower::send(uint32_t message) {
  if (smc_.send(message) != SmcStatus::Ok) [[unlikely]] return CiPowerStatus::SmcFailed;
  return CiPowerStatus::Ok;
}

CiPowerStatus AmdSiCiPower::send(uint32_t message, uint32_t argument) {
  if (smc_.send(message, argument) != SmcStatus::Ok) [[unlikely]] return CiPowerStatus::SmcFailed;
  return CiPowerStatus::Ok;
}

CiPowerStatus AmdSiCiPower::dpm_status(CiDpmStatus status) {
  if (status == CiDpmStatus::Ok) return CiPowerStatus::Ok;
  dpm_error_ = status;
  return CiPowerStatus::DpmFailed;
}

bool AmdSiCiPower::enabled() {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

bool AmdSiCiPower::snapshot(CiPowerState* state) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return false;
  *state = current_;
  return true;
}

bool AmdSiCiPower::current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return false;
  const uint32_t index = access_.smc_read(g7::kTargetAndCurrentProfileIndex);
  const uint32_t s = g7::kTargetAndCurrentProfileIndex_CurrSclkIndex.take(index);
  const uint32_t m = g7::kTargetAndCurrentProfileIndex_CurrMclkIndex.take(index);
  // The table counts never exceed kCiGraphicsLevels (ci_default_dpm_tables), so a known index is inside the arrays.
  *sclk_10khz = s < tables_.sclk.count ? tables_.sclk.levels[s].value : 0;
  *mclk_10khz = m < tables_.mclk.count ? tables_.mclk.levels[m].value : 0;
  return true;
}

// CG_MULT_THERMAL_STATUS.CTF_TEMP decoded by AmdSiSmc (15.5).
bool AmdSiCiPower::temperature(int32_t* millicelsius) {
  *millicelsius = smc_.temperature_millicelsius();
  return true;
}

bool AmdSiCiPower::copy_arbiter_set(uint8_t from, uint8_t to) { return mc_copy_and_switch_arbiter_set(access_, from, to); }

// ci_program_vc / ci_clear_vc.
void AmdSiCiPower::program_vc(bool on) {
  const uint32_t resets = g7::kSclkPwrmgtCntl_ResetSclkCnt.mask() | g7::kSclkPwrmgtCntl_ResetBusyCnt.mask();
  (void)access_.smc_update(g7::kSclkPwrmgtCntl, resets, on ? 0 : resets);
  for (uint32_t i = 0; i < 8; ++i) access_.smc_write(kCgFtv[i], on ? kVrcDefault[i] : 0);
}

CiMcLevelClocks AmdSiCiPower::mc_levels(const CiTables& tables) const {
  CiMcLevelClocks levels;
  levels.count = tables.mclk.count < kCiMcSets ? tables.mclk.count : kCiMcSets;
  for (uint32_t i = 0; i < levels.count; ++i) levels.mclk_10khz[i] = tables.mclk.levels[i].value;
  return levels;
}

CiPowerStatus AmdSiCiPower::start_dpm() {
  (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  (void)access_.smc_update(g7::kSclkPwrmgtCntl, g7::kSclkPwrmgtCntl_DynamicPmEn.mask(), g7::kSclkPwrmgtCntl_DynamicPmEn.mask());
  if (const CiPowerStatus s = dpm_status(dpm_.write_soft_register(soft::kVoltageChangeTimeout, kVoltageChangeTimeout)); s != CiPowerStatus::Ok)
      [[unlikely]] {
    return s;
  }
  (void)access_.update(g7::kBifLncntReset, g7::kBifLncntReset_ResetLncntEn.mask(), 0);
  if (const CiPowerStatus s = send(msg::kVoltage_Cntl_Enable); s != CiPowerStatus::Ok) [[unlikely]] return s;
  if (const CiPowerStatus s = send(msg::kDPM_Enable); s != CiPowerStatus::Ok) [[unlikely]] return s;
  if (setup_.inputs.options.mclk_dpm) {
    if (const CiPowerStatus s = send(msg::kMCLKDPM_Enable); s != CiPowerStatus::Ok) [[unlikely]] return s;
    (void)access_.update(g7::kMcSeqCntl3, g7::kMcSeqCntl3_CacEn.mask(), g7::kMcSeqCntl3_CacEn.mask());
    access_.smc_write(g7::kLcacMc0Cntl, kLcacMcStart);
    access_.smc_write(g7::kLcacMc1Cntl, kLcacMcStart);
    access_.smc_write(g7::kLcacCplCntl, kLcacCplStart);
    access_.time().delay_us(kLcacSettleUs);
    access_.smc_write(g7::kLcacMc0Cntl, kLcacMcRun);
    access_.smc_write(g7::kLcacMc1Cntl, kLcacMcRun);
    access_.smc_write(g7::kLcacCplCntl, kLcacCplRun);
  }
  return send(msg::kPCIeDPM_Enable);
}

CiPowerStatus AmdSiCiPower::stop_dpm() {
  (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), 0);
  (void)access_.smc_update(g7::kSclkPwrmgtCntl, g7::kSclkPwrmgtCntl_DynamicPmEn.mask(), 0);
  CiPowerStatus first = send(msg::kPCIeDPM_Disable);
  auto keep = [&first](CiPowerStatus s) {
    if (first == CiPowerStatus::Ok) first = s;
  };
  keep(send(msg::kDPM_Disable));
  if (setup_.inputs.options.mclk_dpm) keep(send(msg::kMCLKDPM_Disable));
  keep(send(msg::kVoltage_Cntl_Disable));
  return first;
}

CiPowerStatus AmdSiCiPower::enable(const CiPowerSetup& setup, const AmdSiFirmwareImage& smc_image, IAmdSiCiPmBios& bios,
                                   IAmdSiClockDividers& dividers) {
  kernel::ScopedMutex lock(mutex_);
  if (enabled_) return CiPowerStatus::Ok;
  if (!is_ci(chip_)) [[unlikely]] return CiPowerStatus::NotCi;
  if (smc_.running()) [[unlikely]] return CiPowerStatus::SmcRunning;
  if (!smc_image.present() || smc_image.kind() != FirmwareKind::Smc) [[unlikely]] return CiPowerStatus::NoFirmware;
  bios_ = &bios;
  dividers_ = &dividers;
  dpm_error_ = CiDpmStatus::Ok;
  thermal_error_ = ThermalStatus::Ok;
  const CiPowerStatus s = enable_locked(setup, smc_image);
  if (s != CiPowerStatus::Ok) [[unlikely]] {
    // Leave nothing half-started: a running SMC is shut down in the disable order, a loaded one held in reset again.
    if (smc_.running()) {
      (void)disable_locked();
    } else {
      (void)smc_.stop();
    }
    enabled_ = false;
  }
  return s;
}

CiPowerStatus AmdSiCiPower::enable_locked(const CiPowerSetup& setup, const AmdSiFirmwareImage& smc_image) {
  setup_ = setup;
  setup_.inputs.overdrive_sclk_10khz = setup_.inputs.overdrive_mclk_10khz = 0;
  overdrive_sclk_ = overdrive_mclk_ = 0;
  forced_ = CiForcedLevel::Auto;
  const CiDpmOptions& o = setup_.inputs.options;
  // 5.1: the PCC pin's field.
  if (setup_.pins.pcc != kCiNoGpio) {
    const uint32_t old = access_.smc_read(g7::kCnbPwrmgtCntl);
    const uint32_t pcc = ci_pcc_cnb_pwrmgt(setup_.pins.pcc, old);
    if (pcc != old) access_.smc_write(g7::kCnbPwrmgtCntl, pcc);
  }
  // Step 1: voltage control (the tables are in the inputs).
  if (o.voltage_control != CiVoltageControl::None) {
    (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_VoltPwrmgtEn.mask(), g7::kGeneralPwrmgt_VoltPwrmgtEn.mask());
  }
  // Step 2: the MC register table the caller prepared; without one, dynamic AC timing is off.
  dynamic_ac_timing_ = setup_.dynamic_ac_timing && setup_.mc.range_count != 0;
  // Step 3: spread spectrum, thermal protection, SSTP, display gap, voltage change control.
  if (o.sclk_spread) {
    (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), g7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask());
  }
  if (setup_.thermal_protection) (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_ThermalProtectionDis.mask(), 0);
  access_.smc_write(g7::kCgSsp, g7::kCgSsp_Sst.place(kSstDefault) | g7::kCgSsp_Sstu.place(kSstuDefault));
  (void)access_.smc_update(g7::kCgDisplayGapCntl, g7::kCgDisplayGapCntl_DispGap.mask() | g7::kCgDisplayGapCntl_DispGapMchg.mask(),
                           g7::kCgDisplayGapCntl_DispGap.place(kDisplayGapIgnore) | g7::kCgDisplayGapCntl_DispGapMchg.place(kDisplayGapVblank));
  program_vc(true);
  // Step 4: the firmware (the SMC stays in reset), then the arbiter's boot timings moved to set F1.
  if (smc_.load(smc_image) != SmcStatus::Ok) [[unlikely]] return CiPowerStatus::SmcFailed;
  if (!copy_arbiter_set(kCiArbF0, kCiArbF1)) [[unlikely]] return CiPowerStatus::SmcFailed;
  // Step 5: the SMC tables (the firmware header is read by the upload), the arbiter index, the MC register slots; PmFuses go with the upload.
  if (const CiPowerStatus s = dpm_status(ci_build_tables(setup_.inputs, *bios_, *dividers_, &tables_)); s != CiPowerStatus::Ok) [[unlikely]] {
    return s;
  }
  if (const CiPowerStatus s = dpm_status(dpm_.upload(setup_.inputs, tables_)); s != CiPowerStatus::Ok) [[unlikely]] return s;
  uint32_t index = 0;
  if (smc_.read_ram_word(dpm_.arbiter_table_start(), &index) != SmcStatus::Ok) [[unlikely]] return CiPowerStatus::SmcFailed;
  if (smc_.write_ram_word(dpm_.arbiter_table_start(), (index & 0x00FFFFFFu) | (uint32_t{kCiArbF1} << 24)) != SmcStatus::Ok) [[unlikely]] {
    return CiPowerStatus::SmcFailed;
  }
  if (dynamic_ac_timing_ && ci_mc_upload(smc_, setup_.mc, mc_levels(tables_)) != McRegisterStatus::Ok) [[unlikely]] {
    return CiPowerStatus::SmcFailed;
  }
  // Step 6: the SMC start, the VR-hot interrupt, no display yet, engine-clock control.
  if (smc_.start() != SmcStatus::Ok) [[unlikely]] return CiPowerStatus::SmcFailed;
  if (!access_.wait_smc(g7::kFirmwareFlags, g7::kFirmwareFlags_InterruptsEnabled.mask(), g7::kFirmwareFlags_InterruptsEnabled.mask()))
      [[unlikely]] {
    return CiPowerStatus::StartTimeout;
  }
  if ((setup_.inputs.powerplay.platform_caps & kRegulatorHotCap) != 0) {
    if (const CiPowerStatus s = send(msg::kEnableVRHotGPIOInterrupt); s != CiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (const CiPowerStatus s = send(msg::kNoDisplay); s != CiPowerStatus::Ok) [[unlikely]] return s;
  (void)access_.smc_update(g7::kSclkPwrmgtCntl, g7::kSclkPwrmgtCntl_SclkPwrmgtOff.mask(), 0);
  // Step 7: ULV, the deep-sleep master switch, the DPM start.
  if (const CiPowerStatus s = dpm_status(dpm_.enable_ulv(true)); s != CiPowerStatus::Ok) [[unlikely]] return s;
  if (const CiPowerStatus s = send(setup_.sclk_deep_sleep ? msg::kMASTER_DeepSleep_ON : msg::kMASTER_DeepSleep_OFF); s != CiPowerStatus::Ok)
      [[unlikely]] {
    return s;
  }
  if (const CiPowerStatus s = start_dpm(); s != CiPowerStatus::Ok) [[unlikely]] return s;
  // Step 8: DIDT stays off (5.1: no ramping cap), CAC, power containment, its level (no adjustment).
  if (const CiPowerStatus s = dpm_status(dpm_.enable_cac(true)); s != CiPowerStatus::Ok) [[unlikely]] return s;
  if (const CiPowerStatus s = dpm_status(dpm_.enable_power_containment(true)); s != CiPowerStatus::Ok) [[unlikely]] return s;
  if (const CiPowerStatus s = dpm_status(dpm_.set_power_level(0)); s != CiPowerStatus::Ok) [[unlikely]] return s;
  // Step 9: the thermal auto-throttle source (the digital sensor); thermal-based engine DPM stays off as in both drivers.
  (void)access_.smc_update(g7::kCgThermalCtrl, g7::kCgThermalCtrl_DpmEventSrc.mask(), g7::kCgThermalCtrl_DpmEventSrc.place(kDpmEventSourceDigital));
  (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_ThermalProtectionDis.mask(),
                           setup_.thermal_protection ? 0 : g7::kGeneralPwrmgt_ThermalProtectionDis.mask());
  // Step 10: the thermal controller.
  thermal_error_ = thermal_.start(setup_.fan, setup_.xclk_10khz);
  if (thermal_error_ != ThermalStatus::Ok) [[unlikely]] return CiPowerStatus::ThermalFailed;
  // The boot state is current; the masks are the ones the tables start with.
  const CiPowerStates& st = setup_.states;
  current_ = CiPowerState();
  if (st.has_boot && st.boot.level_count != 0) {
    current_ = st.boot;
  } else {
    current_.level_count = 1;
    current_.levels[0] = CiPowerLevel{setup_.inputs.boot.sclk_10khz, setup_.inputs.boot.mclk_10khz, 0, 16};
  }
  state_masks_ = CiLevelMasks{tables_.sclk.enabled_mask(), tables_.mclk.enabled_mask(), tables_.pcie.enabled_mask()};
  masks_ = state_masks_;
  enabled_ = true;
  return CiPowerStatus::Ok;
}

CiPowerStatus AmdSiCiPower::disable() {
  kernel::ScopedMutex lock(mutex_);
  return disable_locked();
}

CiPowerStatus AmdSiCiPower::disable_locked() {
  CiPowerStatus first = CiPowerStatus::Ok;
  auto keep = [&first](CiPowerStatus s) {
    if (first == CiPowerStatus::Ok) first = s;
  };
  if (dpm_.uploaded() && dpm_.uvd_on()) keep(dpm_status(dpm_.uvd_dpm(false, true)));
  if (!smc_.running()) {
    enabled_ = false;
    return first;
  }
  const uint32_t protection = g7::kGeneralPwrmgt_ThermalProtectionDis.mask();
  if (thermal_.stop() != ThermalStatus::Ok) [[unlikely]] keep(CiPowerStatus::ThermalFailed);
  if (setup_.thermal_protection) (void)access_.smc_update(g7::kGeneralPwrmgt, protection, protection);
  if (dpm_.uploaded()) {
    keep(dpm_status(dpm_.enable_power_containment(false)));
    keep(dpm_status(dpm_.enable_cac(false)));
  }
  // Spread spectrum off.
  (void)access_.smc_update(g7::kCgSpllSpreadSpectrum, g7::kCgSpllSpreadSpectrum_Ssen.mask(), 0);
  (void)access_.smc_update(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), 0);
  // The auto-throttle source off.
  (void)access_.smc_update(g7::kGeneralPwrmgt, protection, protection);
  keep(stop_dpm());
  if (setup_.sclk_deep_sleep) keep(send(msg::kMASTER_DeepSleep_OFF));
  if (dpm_.uploaded()) keep(dpm_status(dpm_.enable_ulv(false)));
  program_vc(false);
  keep(send(msg::kResetToDefaults));
  if (smc_.stop() != SmcStatus::Ok) [[unlikely]] keep(CiPowerStatus::SmcFailed);
  // The arbiter back on F0 (from the set the firmware left in SMC_SCRATCH9; an unknown set cannot be copied from and is left as it is).
  const uint8_t set = static_cast<uint8_t>(kScratch9ArbSet.take(access_.smc_read(g7::kSmcScratch9)));
  if (set != kCiArbF0) (void)copy_arbiter_set(set, kCiArbF0);
  enabled_ = false;
  forced_ = CiForcedLevel::Auto;
  return first;
}

CiPowerStatus AmdSiCiPower::upload_masks() {
  masks_ = state_masks_;
  return dpm_status(dpm_.set_enabled_masks(state_masks_.sclk, setup_.inputs.options.mclk_dpm ? state_masks_.mclk : 0));
}

CiPowerStatus AmdSiCiPower::set_power_state(const CiPowerState& requested, const CiAdjustInputs& adjust) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return CiPowerStatus::NotEnabled;
  CiPowerState next;
  if (const CiPowerStatus s = ci_adjust_state(requested, adjust, &next); s != CiPowerStatus::Ok) [[unlikely]] return s;
  // ci_find_dpm_states_clocks_in_dpm_table: a top clock that is not a level of the default tables replaces the top level.
  CiDpmInputs& in = setup_.inputs;
  const CiPowerLevel& top = next.levels[next.level_count - 1];
  auto overdrive = [](const CiDpmLevels& levels, uint32_t clock) {
    for (uint32_t i = 0; i < levels.count; ++i) {
      if (levels.levels[i].value == clock) return uint32_t{0};
    }
    return clock;
  };
  // (The default tables are built without overdrive: ci_default_dpm_tables replaces the top level only when the inputs ask for it.)
  const uint32_t saved_sclk = in.overdrive_sclk_10khz, saved_mclk = in.overdrive_mclk_10khz;
  in.overdrive_sclk_10khz = in.overdrive_mclk_10khz = 0;
  CiPowerStatus status = dpm_status(ci_default_dpm_tables(in, &rebuilt_));
  in.overdrive_sclk_10khz = saved_sclk;
  in.overdrive_mclk_10khz = saved_mclk;
  if (status != CiPowerStatus::Ok) [[unlikely]] return status;
  const uint32_t od_sclk = overdrive(rebuilt_.sclk, top.sclk_10khz);
  const uint32_t od_mclk = overdrive(rebuilt_.mclk, top.mclk_10khz);
  const bool update_sclk = od_sclk != overdrive_sclk_;
  const bool od_mclk_changed = od_mclk != overdrive_mclk_;
  // The memory levels carry the display watermark and stutter choice: a new CRTC count rebuilds them too (DPMTABLE_UPDATE_MCLK).
  const bool update_mclk = od_mclk_changed || in.memory.active_crtcs != adjust.active_crtcs;
  const bool mclk_dpm = in.options.mclk_dpm;
  if (update_sclk) {
    if (const CiPowerStatus s = send(msg::kSCLKDPM_FreezeLevel); s != CiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (od_mclk_changed && mclk_dpm) {
    if (const CiPowerStatus s = send(msg::kMCLKDPM_FreezeLevel); s != CiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (update_sclk || update_mclk) {
    const CiDpmInputs before = in;
    in.overdrive_sclk_10khz = od_sclk;
    in.overdrive_mclk_10khz = od_mclk;
    in.memory.active_crtcs = adjust.active_crtcs;
    status = dpm_status(ci_build_tables(in, *bios_, *dividers_, &rebuilt_));
    if (status == CiPowerStatus::Ok) status = dpm_status(dpm_.upload_levels(rebuilt_, update_sclk, update_mclk));
    if (status != CiPowerStatus::Ok) [[unlikely]] {
      in = before;
      return status;
    }
    tables_ = rebuilt_;
    overdrive_sclk_ = od_sclk;
    overdrive_mclk_ = od_mclk;
    if (od_mclk_changed && dynamic_ac_timing_ && ci_mc_update_sets(smc_, setup_.mc, mc_levels(tables_)) != McRegisterStatus::Ok) [[unlikely]] {
      return CiPowerStatus::SmcFailed;
    }
  }
  // VCE follows the state (5.10).
  if (next.vce_active != dpm_.vce_on()) {
    if (const CiPowerStatus s = dpm_status(dpm_.vce_dpm(next.vce_active, adjust.ac_power)); s != CiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (update_sclk) {
    if (const CiPowerStatus s = send(msg::kSCLKDPM_UnfreezeLevel); s != CiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (od_mclk_changed && mclk_dpm) {
    if (const CiPowerStatus s = send(msg::kMCLKDPM_UnfreezeLevel); s != CiPowerStatus::Ok) [[unlikely]] return s;
  }
  state_masks_ = ci_level_masks(tables_, next);
  current_ = next;
  // A forced level stays forced over the new state's levels (radeon_dpm_change_power_state_locked forces it again).
  if (forced_ != CiForcedLevel::Auto) return force_locked(forced_);
  return upload_masks();
}

CiPowerStatus AmdSiCiPower::wait_index(uint32_t address, driver::RegisterField field, uint32_t level) {
  if (!access_.wait_smc(address, field.mask(), field.place(level))) [[unlikely]] return CiPowerStatus::LevelTimeout;
  return CiPowerStatus::Ok;
}

CiPowerStatus AmdSiCiPower::force_locked(CiForcedLevel level) {
  const bool mclk_dpm = setup_.inputs.options.mclk_dpm;
  const CiLevelMasks m = state_masks_;
  if (level == CiForcedLevel::Auto) {
    if (const CiPowerStatus s = send(msg::kPCIeDPM_UnForceLevel); s != CiPowerStatus::Ok) [[unlikely]] return s;
    forced_ = level;
    return upload_masks();
  }
  CiLevelMasks forced = m;
  auto pcie = [&](uint32_t n) {
    if (const CiPowerStatus s = send(msg::kPCIeDPM_ForceLevel, n); s != CiPowerStatus::Ok) [[unlikely]] return s;
    forced.pcie = 1u << n;
    return wait_index(g7::kTargetAndCurrentProfileIndex1, g7::kTargetAndCurrentProfileIndex1_CurrPcieIndex, n);
  };
  auto sclk = [&](uint32_t n) {
    if (const CiPowerStatus s = send(msg::kSCLKDPM_SetEnabledMask, 1u << n); s != CiPowerStatus::Ok) [[unlikely]] return s;
    forced.sclk = 1u << n;
    return wait_index(g7::kTargetAndCurrentProfileIndex, g7::kTargetAndCurrentProfileIndex_CurrSclkIndex, n);
  };
  auto mclk = [&](uint32_t n) {
    if (const CiPowerStatus s = send(msg::kMCLKDPM_SetEnabledMask, 1u << n); s != CiPowerStatus::Ok) [[unlikely]] return s;
    forced.mclk = 1u << n;
    return wait_index(g7::kTargetAndCurrentProfileIndex, g7::kTargetAndCurrentProfileIndex_CurrMclkIndex, n);
  };
  CiPowerStatus s = CiPowerStatus::Ok;
  if (level == CiForcedLevel::High) {
    // The highest allowed level of each (a single level 0 needs no forcing).
    if (m.pcie != 0 && highest_bit(m.pcie) != 0) s = pcie(highest_bit(m.pcie));
    if (s == CiPowerStatus::Ok && m.sclk != 0 && highest_bit(m.sclk) != 0) s = sclk(highest_bit(m.sclk));
    if (s == CiPowerStatus::Ok && mclk_dpm && m.mclk != 0 && highest_bit(m.mclk) != 0) s = mclk(highest_bit(m.mclk));
  } else {
    if (m.sclk != 0) s = sclk(lowest_bit(m.sclk));
    if (s == CiPowerStatus::Ok && mclk_dpm && m.mclk != 0) s = mclk(lowest_bit(m.mclk));
    if (s == CiPowerStatus::Ok && m.pcie != 0) s = pcie(lowest_bit(m.pcie));
  }
  masks_ = forced;
  if (s != CiPowerStatus::Ok) [[unlikely]] return s;
  forced_ = level;
  return CiPowerStatus::Ok;
}

CiPowerStatus AmdSiCiPower::force_level(CiForcedLevel level) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return CiPowerStatus::NotEnabled;
  return force_locked(level);
}

CiPowerStatus AmdSiCiPower::display_changed(const CiDisplayConfig& display) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return CiPowerStatus::NotEnabled;
  (void)access_.smc_update(g7::kCgDisplayGapCntl, g7::kCgDisplayGapCntl_DispGap.mask(),
                           g7::kCgDisplayGapCntl_DispGap.place(display.active_crtcs > 0 ? kDisplayGapVblankOrWm : kDisplayGapIgnore));
  const uint32_t refresh = display.refresh_hz != 0 ? display.refresh_hz : kDefaultRefreshHz;
  const uint32_t vblank = display.vblank_us == 0xFFFFFFFFu ? kNoDisplayVblankUs : display.vblank_us;
  const uint32_t frame = 1000000u / refresh;
  // The time before the blank; a blank longer than the frame leaves none (the drivers' unsigned subtraction would wrap).
  const uint32_t pre_vbi = frame > kVblankMargin && frame - kVblankMargin > vblank ? frame - kVblankMargin - vblank : 0;
  const uint64_t gap = uint64_t{pre_vbi} * (setup_.inputs.spll_reference_10khz / 100);
  access_.smc_write(g7::kCgDisplayGapCntl2, gap > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(gap));
  if (const CiPowerStatus s = dpm_status(dpm_.write_soft_register(soft::kPreVBlankGap, kPreVBlankGap)); s != CiPowerStatus::Ok) [[unlikely]] {
    return s;
  }
  if (const CiPowerStatus s = dpm_status(dpm_.write_soft_register(soft::kVBlankTimeout, frame - pre_vbi)); s != CiPowerStatus::Ok) [[unlikely]] {
    return s;
  }
  return send(display.active_crtcs == 1 ? msg::kHasDisplay : msg::kNoDisplay);
}

CiPowerStatus AmdSiCiPower::uvd_dpm(bool on, bool ac_power) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return CiPowerStatus::NotEnabled;
  // AmdSiCiDpm keeps memory level 0 off while UVD runs and gives it back after (ci_update_uvd_dpm).
  return dpm_status(dpm_.uvd_dpm(on, ac_power));
}

CiPowerStatus AmdSiCiPower::vce_dpm(bool on, bool ac_power) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return CiPowerStatus::NotEnabled;
  return dpm_status(dpm_.vce_dpm(on, ac_power));
}

}  // namespace hardware::amd_si
