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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace msg = smc::msg;
namespace pplib = amd_atom::pplib;
namespace st = smc::si::SISLANDS_SMC_STATETABLE;
using amd_atom::AtomError;

static_assert(st::kULVState + kSiSingleStateBytes == kSiDriverStateOffset);

bool gfx6(Chip chip) {
  return chip == Chip::Tahiti || chip == Chip::Pitcairn || chip == Chip::CapeVerde || chip == Chip::Oland || chip == Chip::Hainan;
}

// A voltage object of one type and mode: none (a missing voltage object table is "none"), or found with its object.
SiPowerStatus find_object(const amd_atom::AmdAtomImage& image, uint8_t type, uint8_t mode, bool* found, amd_atom::AtomVoltageObject* object) {
  *found = false;
  const AtomError e = amd_atom::find_voltage_object(image, type, mode, found, object);
  if (e == AtomError::TableMissing) {
    *found = false;
    return SiPowerStatus::Ok;
  }
  if (e != AtomError::None) [[unlikely]] return SiPowerStatus::BadBios;
  return SiPowerStatus::Ok;
}

// radeon_atom_get_voltage_table for a GPIO or phase LUT: the voltages, their pin patterns, the mask and the phase delay. The phase LUT has
// the GPIO LUT's layout (ATOM_GPIO_VOLTAGE_OBJECT_V3), so it is read as one.
SiPowerStatus lut_table(const amd_atom::AmdAtomImage& image, amd_atom::AtomVoltageObject object, SiVoltageTable* out) {
  object.mode = amd_atom::kVoltageObjGpioLut;
  amd_atom::AtomGpioVoltageLut lut;
  if (amd_atom::read_gpio_voltage_lut(image, object, &lut) != AtomError::None) [[unlikely]] return SiPowerStatus::BadBios;
  SiVoltageTable t;
  for (uint32_t i = 0; i < lut.count && i < kSiMaxVoltageSteps; ++i) t.entries[i] = SiVoltageEntry{lut.entries[i].mv, lut.entries[i].gpio_pattern};
  t.count = lut.count;
  t.mask_low = lut.gpio_mask;
  t.phase_delay = lut.phase_delay_us;
  // The LUT holds at most kMaxGpioVoltageEntries (32) entries, which is what the state table takes: nothing is trimmed in practice.
  if (t.count > kSiMaxVoltageSteps) [[unlikely]] t.count = kSiMaxVoltageSteps;
  *out = t;
  return SiPowerStatus::Ok;
}

bool is_uvd_state(uint16_t classification, uint16_t classification2) {
  return (classification & (pplib::ATOM_PPLIB_CLASSIFICATION_UVDSTATE | pplib::ATOM_PPLIB_CLASSIFICATION_HDSTATE |
                            pplib::ATOM_PPLIB_CLASSIFICATION_SDSTATE)) != 0 ||
         (classification2 & pplib::ATOM_PPLIB_CLASSIFICATION2_MVC) != 0;
}

uint32_t top_sclk(const SiPowerState& s) { return s.level_count == 0 ? 0 : s.levels[s.level_count - 1].sclk_10khz; }

}  // namespace

const char* si_power_status_name(SiPowerStatus status) {
  switch (status) {
    case SiPowerStatus::Ok: return "ok";
    case SiPowerStatus::NotGfx6: return "not a GFX6 discrete part";
    case SiPowerStatus::NoVoltageControl: return "no VDDC voltage control";
    case SiPowerStatus::BadBios: return "bad BIOS table";
    case SiPowerStatus::BadTable: return "empty MVDD voltage table";
    case SiPowerStatus::NoStates: return "no PowerPlay states";
    case SiPowerStatus::BadState: return "bad state";
    case SiPowerStatus::SmcRunning: return "SMC already running";
    case SiPowerStatus::NoFirmware: return "no SMC firmware";
    case SiPowerStatus::SmcFailed: return "SMC failed";
    case SiPowerStatus::NoFirmwareTable: return "firmware header without a table";
    case SiPowerStatus::DpmFailed: return "DPM tables failed";
    case SiPowerStatus::ThermalFailed: return "thermal controller failed";
    case SiPowerStatus::NotEnabled: return "DPM not enabled";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// From the video BIOS

SiPowerStatus si_voltage_setup(const amd_atom::AmdAtomImage& image, const CiPowerPlay& powerplay, SiVoltageSetup* out) {
  SiVoltageSetup s;
  bool found = false;
  amd_atom::AtomVoltageObject object;
  // VDDC: GPIO LUT, else SVI2 (the table from the VDDC-on-memory-clock dependency, the pins from the SVID2 object).
  if (const SiPowerStatus r = find_object(image, amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjGpioLut, &found, &object); r != SiPowerStatus::Ok)
      [[unlikely]] {
    return r;
  }
  if (found) {
    if (const SiPowerStatus r = lut_table(image, object, &s.vddc); r != SiPowerStatus::Ok) [[unlikely]] return r;
    s.vddc_gpio = true;
  } else {
    if (const SiPowerStatus r = find_object(image, amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjSvid2, &found, &object); r != SiPowerStatus::Ok)
        [[unlikely]] {
      return r;
    }
    if (!found) [[unlikely]] return SiPowerStatus::NoVoltageControl;
    amd_atom::AtomSvid2Voltage svid2;
    if (amd_atom::read_svid2_voltage(image, object, &svid2) != AtomError::None) [[unlikely]] return SiPowerStatus::BadBios;
    s.vddc_svi2 = true;
    s.svd_gpio_id = svid2.svd_gpio_id;
    s.svc_gpio_id = svid2.svc_gpio_id;
    s.vddc = si_svi2_voltage_table(powerplay.vddc_on_mclk);
  }
  // VDDCI: GPIO LUT, else SVI2.
  if (const SiPowerStatus r = find_object(image, amd_atom::kVoltageTypeVddci, amd_atom::kVoltageObjGpioLut, &found, &object); r != SiPowerStatus::Ok)
      [[unlikely]] {
    return r;
  }
  if (found) {
    if (const SiPowerStatus r = lut_table(image, object, &s.vddci); r != SiPowerStatus::Ok) [[unlikely]] return r;
    s.vddci_gpio = true;
  } else {
    if (const SiPowerStatus r = find_object(image, amd_atom::kVoltageTypeVddci, amd_atom::kVoltageObjSvid2, &found, &object);
        r != SiPowerStatus::Ok) [[unlikely]] {
      return r;
    }
    if (found) {
      s.vddci_svi2 = true;
      s.vddci = si_svi2_voltage_table(powerplay.vddci_on_mclk);
    }
  }
  // MVDD: GPIO LUT only; an object without entries fails the voltage tables, as in the drivers.
  if (const SiPowerStatus r = find_object(image, amd_atom::kVoltageTypeMvddc, amd_atom::kVoltageObjGpioLut, &found, &object); r != SiPowerStatus::Ok)
      [[unlikely]] {
    return r;
  }
  if (found) {
    if (const SiPowerStatus r = lut_table(image, object, &s.mvdd); r != SiPowerStatus::Ok) [[unlikely]] return r;
    if (s.mvdd.count == 0) [[unlikely]] return SiPowerStatus::BadTable;
    s.mvdd_gpio = true;
  }
  // The VDDC phase-shedding LUT: dropped when it cannot be read or is empty.
  if (const SiPowerStatus r = find_object(image, amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjPhaseLut, &found, &object); r != SiPowerStatus::Ok)
      [[unlikely]] {
    return r;
  }
  if (found && lut_table(image, object, &s.phase) == SiPowerStatus::Ok && s.phase.count != 0) {
    s.phase_lut = true;
  } else {
    s.phase = SiVoltageTable();
  }
  *out = s;
  return SiPowerStatus::Ok;
}

void si_apply_voltage_setup(const SiVoltageSetup& s, SiDpmFacts* f) {
  f->vddc = s.vddc;
  f->vddci = s.vddci;
  f->mvdd = s.mvdd;
  f->phase = s.phase;
  f->options.svi2 = s.vddc_svi2;
  f->options.vddci_control = s.vddci_gpio;
  f->options.mvdd_control = s.mvdd_gpio;
  f->options.phase_shed_control = s.phase_lut;
  f->svd_gpio_id = s.svd_gpio_id;
  f->svc_gpio_id = s.svc_gpio_id;
  si_resolve_phase_shedding(f);
}

uint16_t si_level_vddc(uint16_t vddc, const LeakageList& leakage) {
  uint16_t mv = 0;
  if (si_is_leakage_id(vddc) && leakage.find(vddc, &mv)) return mv;
  return vddc;
}

SiPowerStatus si_power_states(const amd_atom::AmdAtomPowerPlay& powerplay, const SiBootValues& boot, uint8_t system_gen_mask,
                              const LeakageList& leakage, SiPowerStates* out) {
  SiPowerStates s;
  const amd_atom::AtomPplibHeader& header = powerplay.header();
  const uint32_t clock_infos = header.clock_info_count;
  const bool version1_non_clock = header.non_clock_stride != 0 && header.non_clock_stride <= 12;   // ATOM_PPLIB_NONCLOCKINFO_VER1
  amd_atom::AtomPplibState state;
  for (uint32_t i = 0; i < powerplay.state_count(); ++i) {
    if (powerplay.state(i, &state) != AtomError::None) [[unlikely]] return SiPowerStatus::BadBios;
    amd_atom::AtomPplibNonClockInfo info;
    if (powerplay.non_clock_info(state.non_clock_index, &info) != AtomError::None) [[unlikely]] return SiPowerStatus::BadBios;
    SiStateRequest request;
    SiPowerState& ps = request.state;
    ps.classification = info.classification;
    ps.classification2 = info.classification2;
    ps.vclk_10khz = info.vclk;
    ps.dclk_10khz = info.dclk;
    if (version1_non_clock && is_uvd_state(info.classification, info.classification2)) {
      ps.vclk_10khz = kSiUvdDefaultVclk;
      ps.dclk_10khz = kSiUvdDefaultDclk;
    }
    request.pcie_lanes = info.pcie_lanes();
    const bool boot_state = (ps.classification & pplib::ATOM_PPLIB_CLASSIFICATION_BOOT) != 0;
    const bool acpi = (ps.classification & pplib::ATOM_PPLIB_CLASSIFICATION_ACPI) != 0;
    const bool ulv = (ps.classification2 & pplib::ATOM_PPLIB_CLASSIFICATION2_ULV) != 0;
    const uint8_t ui = static_cast<uint8_t>(ps.classification & 0x7);
    for (uint32_t j = 0; j < state.level_count; ++j) {
      const uint8_t index = state.clock_indices[j];
      if (clock_infos != 0 && index >= clock_infos) continue;
      if (ps.level_count >= kSiMaxPerformanceLevels) break;
      amd_atom::AtomPplibClockInfo clock;
      if (powerplay.clock_info(index, amd_atom::AtomPplibClockKind::SouthernIslands, &clock) != AtomError::None) [[unlikely]] {
        return SiPowerStatus::BadBios;
      }
      SiPowerLevel level{clock.sclk_10khz, clock.mclk_10khz, si_level_vddc(clock.vddc, leakage), clock.vddci,
                         ci_level_pcie_gen(system_gen_mask, clock.pcie_gen)};
      if (acpi) {
        s.has_acpi = true;
        s.acpi_vddc_mv = level.vddc_mv;
        s.acpi_vddci_mv = level.vddci_mv;
        s.acpi_pcie_gen = level.pcie_gen;
      }
      if (ulv && ps.level_count == 0) {
        s.ulv_present = true;
        s.ulv = level;
      }
      s.max_vddc_mv = level.vddc_mv > s.max_vddc_mv ? level.vddc_mv : s.max_vddc_mv;
      if (boot_state) {
        level.sclk_10khz = boot.sclk_10khz;
        level.mclk_10khz = boot.mclk_10khz;
        level.vddc_mv = boot.vddc_mv;
        level.vddci_mv = boot.vddci_mv;
        s.boot_mvdd_mv = boot.mvdd_mv;
      }
      if (ui == pplib::ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE) {
        s.has_ac_level = true;
        s.ac_level = level;
      }
      ps.levels[ps.level_count] = level;
      ++ps.level_count;
    }
    if (ps.level_count == 0) continue;
    if (ui == pplib::ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE && !s.has_performance) {
      s.performance = request;
      s.has_performance = true;
    } else if (ui == pplib::ATOM_PPLIB_CLASSIFICATION_UI_BATTERY && !s.has_battery) {
      s.battery = request;
      s.has_battery = true;
    }
    if (boot_state && !s.has_boot) {
      s.boot = request;
      s.has_boot = true;
    }
  }
  *out = s;
  return SiPowerStatus::Ok;
}

SiPowerStatus si_apply_power_states(const SiPowerStates& s, uint8_t boot_pcie_gen, SiDpmFacts* f) {
  if (!s.has_boot || (!s.has_performance && !s.has_battery)) [[unlikely]] return SiPowerStatus::NoStates;
  f->boot = s.boot.state;
  f->boot_mvdd_mv = s.boot_mvdd_mv;
  f->boot_pcie_gen = boot_pcie_gen;
  f->acpi_vddc_mv = s.has_acpi ? s.acpi_vddc_mv : 0;
  f->acpi_vddci_mv = s.has_acpi ? s.acpi_vddci_mv : 0;
  f->acpi_pcie_gen = s.has_acpi ? s.acpi_pcie_gen : 0;
  // Dpm.md 1.9: without a BIOS ACPI VDDC the ACPI state takes the lowest VDDC of the voltage table.
  f->min_vddc_in_table = f->vddc.count != 0 ? f->vddc.entries[0].value_mv : 0;
  f->max_vddc_in_table = s.max_vddc_mv;
  f->ulv_present = s.ulv_present;
  f->ulv = s.ulv;
  f->ulv_one_lane = false;
  SiPowerState performance;
  if (s.has_ac_level) {
    performance.level_count = 1;
    performance.levels[0] = s.ac_level;
  }
  si_clock_voltage_limits(performance, f->powerplay, &f->ac, &f->dc);
  return SiPowerStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

AmdSiSiPower::AmdSiSiPower(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, uint16_t device_id, IAmdSiSiPowerHooks* hooks)
    : access_(access), smc_(smc), chip_(chip), hooks_(hooks), powertune_(access, smc, chip, device_id), thermal_(access, smc, chip) {}

SiPowerStatus AmdSiSiPower::send(uint32_t message) {
  if (smc_.send(message) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::send(uint32_t message, uint32_t argument) {
  if (smc_.send(message, argument) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::dpm_status(SiDpmStatus status) {
  if (status == SiDpmStatus::Ok) return SiPowerStatus::Ok;
  dpm_error_ = status;
  return SiPowerStatus::DpmFailed;
}

// A PowerTune failure turns its features off inside AmdSiPowerTune (4.8); only an SMC that refuses a message stops the sequence.
SiPowerStatus AmdSiSiPower::powertune_status(SiPowerTuneStatus status) {
  if (status == SiPowerTuneStatus::Ok) return SiPowerStatus::Ok;
  if (powertune_error_ == SiPowerTuneStatus::Ok) powertune_error_ = status;
  return status == SiPowerTuneStatus::SmcFailed ? SiPowerStatus::SmcFailed : SiPowerStatus::Ok;
}

bool AmdSiSiPower::enabled() {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

bool AmdSiSiPower::snapshot(SiPowerState* state) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return false;
  *state = current_;
  return true;
}

bool AmdSiSiPower::current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return false;
  const uint32_t index = g6::kTargetAndCurrentProfileIndex_CurrentStateIndex.take(access_.read(g6::kTargetAndCurrentProfileIndex));
  const bool known = index < current_.level_count;
  *sclk_10khz = known ? current_.levels[index].sclk_10khz : 0;
  *mclk_10khz = known ? current_.levels[index].mclk_10khz : 0;
  return true;
}

// CG_MULT_THERMAL_STATUS.CTF_TEMP decoded by AmdSiSmc (15.5); the register read cannot fail.
bool AmdSiSiPower::temperature(int32_t* millicelsius) {
  *millicelsius = smc_.temperature_millicelsius();
  return true;
}

bool AmdSiSiPower::ulv_supported() const {
  const SiDpmFacts& f = setup_.facts;
  return f.options.ulv && f.ulv_present && f.ulv.vddc_mv != 0;
}

SiMcSlotClocks AmdSiSiPower::mc_slots(const SiPowerState& state) const {
  SiMcSlotClocks c;
  const SiDpmFacts& f = setup_.facts;
  c.initial_mclk_10khz = f.boot.levels[0].mclk_10khz;
  c.ulv = ulv_supported();
  c.ulv_mclk_10khz = f.ulv.mclk_10khz;
  c.level_count = state.level_count < kSiMcLevelSlots ? state.level_count : kSiMcLevelSlots;
  for (uint32_t i = 0; i < c.level_count; ++i) c.level_mclk_10khz[i] = state.levels[i].mclk_10khz;
  return c;
}

SiPowerStatus AmdSiSiPower::read_header() {
  struct {
    SmcHeaderField field;
    uint32_t* where;
  } const fields[] = {{SmcHeaderField::StateTable, &state_start_},
                      {SmcHeaderField::SoftRegisters, &soft_start_},
                      {SmcHeaderField::ArbiterTable, &arb_start_},
                      {SmcHeaderField::SpllTable, &spll_start_}};
  for (const auto& f : fields) {
    if (smc_.header_address(f.field, f.where) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
    if (*f.where == 0 || (*f.where & 3) != 0) [[unlikely]] return SiPowerStatus::NoFirmwareTable;
  }
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::write_soft(uint32_t offset, uint32_t value) {
  if (soft_start_ > UINT32_MAX - offset) [[unlikely]] return SiPowerStatus::SmcFailed;
  if (smc_.write_ram_word(soft_start_ + offset, value) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::write_bytes(uint32_t address, ConstByteView bytes) {
  if (smc_.write_ram(address, bytes) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::write_arbiter_set(uint32_t index, const SiArbSet& set) {
  const ByteView view(bytes_, kSiArbSetBytes);
  if (const SiPowerStatus s = dpm_status(si_encode_arbiter_set(set, view)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  return write_bytes(si_arbiter_set_address(arb_start_, index), ConstByteView(bytes_, kSiArbSetBytes));
}

// si_init_smc_table's writes: the soft registers, the boot state's arbiter set 0, ULV's arbiter set 2 and registers, then the whole table.
SiPowerStatus AmdSiSiPower::upload_state_table(const SiStateTable& t) {
  for (uint32_t i = 0; i < t.soft_count && i < kSiMaxTableWrites; ++i) {
    if (const SiPowerStatus s = write_soft(t.soft[i].offset, t.soft[i].value); s != SiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (const SiPowerStatus s = write_arbiter_set(kSiArbInitial, t.arb_initial); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (t.ulv_used) {
    if (const SiPowerStatus s = write_arbiter_set(kSiArbUlv, t.arb_ulv); s != SiPowerStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 0; i < t.register_count && i < 2; ++i) access_.write(t.registers[i].offset, t.registers[i].value);
  const ByteView view(bytes_, kSiStateTableBytes);
  if (const SiPowerStatus s = dpm_status(si_encode_state_table(t, view)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  return write_bytes(state_start_, ConstByteView(bytes_, kSiStateTableBytes));
}

// si_upload_sw_state: the converted state with the PowerTune values of 4.6 / 4.7, into the driver state; the watermark threshold.
SiPowerStatus AmdSiSiPower::upload_driver_state(const SiPowerState& state, const SiLevelContext& ctx) {
  SiDpmFacts& f = setup_.facts;
  f.options.power_containment = powertune_.features().containment;
  SiSmcState smc_state;
  uint32_t threshold = 0;
  if (const SiPowerStatus s = dpm_status(si_convert_state(f, ctx, state, *bios_, &smc_state, &threshold)); s != SiPowerStatus::Ok) [[unlikely]] {
    return s;
  }
  SiLevelClocks clocks[kSiMaxPerformanceLevels];
  SiDpm2Level dpm2[kSiMaxPerformanceLevels];
  SiSqThrottle sq[kSiMaxPerformanceLevels];
  const uint32_t n = smc_state.level_count;
  si_level_clocks(smc_state, ArrayView<SiLevelClocks>(clocks).first(n));
  powertune_.level_values(ArrayView<const SiLevelClocks>(clocks).first(n), state.has_video(), ArrayView<SiDpm2Level>(dpm2).first(n),
                          ArrayView<SiSqThrottle>(sq).first(n));
  si_apply_level_values(&smc_state, ArrayView<const SiDpm2Level>(dpm2).first(n), ArrayView<const SiSqThrottle>(sq).first(n));
  if (const SiPowerStatus s = write_soft(si_soft::kWatermarkThreshold, threshold); s != SiPowerStatus::Ok) [[unlikely]] return s;
  const uint32_t bytes = si_state_bytes(n);
  const ByteView view(bytes_, bytes);
  if (const SiPowerStatus s = dpm_status(si_encode_state(smc_state, view)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  return write_bytes(state_start_ + kSiDriverStateOffset, ConstByteView(bytes_, bytes));
}

// si_restrict_performance_levels_before_switch.
SiPowerStatus AmdSiSiPower::restrict_levels() {
  if (const SiPowerStatus s = send(msg::kNoForcedLevel); s != SiPowerStatus::Ok) [[unlikely]] return s;
  return send(msg::kSetEnabledLevels, 1);
}

SiPowerStatus AmdSiSiPower::halt() {
  if (const SiPowerStatus s = send(msg::kHalt); s != SiPowerStatus::Ok) [[unlikely]] return s;
  return smc_.wait_idle() ? SiPowerStatus::Ok : SiPowerStatus::SmcFailed;
}

SiPowerStatus AmdSiSiPower::resume() {
  if (const SiPowerStatus s = send(msg::kPPSMC_FlushDataCache); s != SiPowerStatus::Ok) [[unlikely]] return s;
  return send(msg::kResume);
}

SiPowerStatus AmdSiSiPower::program_response_times() {
  const uint64_t xclk = setup_.xclk_10khz;
  const uint64_t voltage = setup_.voltage_response_time_us != 0 ? setup_.voltage_response_time_us : kSiVoltageResponseDefaultUs;
  auto ticks = [xclk](uint64_t us) {
    const uint64_t t = us * xclk / 100;
    return t > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(t);
  };
  const SiTableWrite writes[] = {{si_soft::kMvddChgTime, 1},
                                 {si_soft::kDelayVreg, ticks(voltage)},
                                 {si_soft::kDelayAcpi, ticks(kSiAcpiDelayUs)},
                                 {si_soft::kMclkChgTimeout, ticks(kSiVbiTimeoutUs)},
                                 {si_soft::kMcBlockDelay, kSiMcBlockDelay}};
  for (const SiTableWrite& w : writes) {
    if (const SiPowerStatus s = write_soft(w.offset, w.value); s != SiPowerStatus::Ok) [[unlikely]] return s;
  }
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::enable(const SiPowerSetup& setup, const AmdSiFirmwareImage& smc_image, IAmdSiCiPmBios& bios) {
  kernel::ScopedMutex lock(mutex_);
  if (enabled_) return SiPowerStatus::Ok;
  if (!gfx6(chip_) || setup.facts.chip != chip_) [[unlikely]] return SiPowerStatus::NotGfx6;
  if (smc_.running()) [[unlikely]] return SiPowerStatus::SmcRunning;
  if (!smc_image.present() || smc_image.kind() != FirmwareKind::Smc) [[unlikely]] return SiPowerStatus::NoFirmware;
  if (setup.facts.boot.level_count == 0 || setup.facts.boot.level_count > kSiMaxPerformanceLevels) [[unlikely]] return SiPowerStatus::NoStates;
  bios_ = &bios;
  dpm_error_ = SiDpmStatus::Ok;
  thermal_error_ = ThermalStatus::Ok;
  powertune_error_ = SiPowerTuneStatus::Ok;
  const SiPowerStatus s = enable_locked(setup, smc_image);
  if (s != SiPowerStatus::Ok) [[unlikely]] {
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

SiPowerStatus AmdSiSiPower::enable_locked(const SiPowerSetup& setup, const AmdSiFirmwareImage& smc_image) {
  setup_ = setup;
  const uint32_t count = setup_.leakage_vddc_count < kCiDependencyEntries ? setup_.leakage_vddc_count : kCiDependencyEntries;
  setup_.powertune.leakage_vddc = ArrayView<const uint16_t>(setup_.leakage_vddc).first(count);
  SiDpmFacts& f = setup_.facts;
  forced_ = SiForcedLevel::Auto;
  // si_dpm_setup_asic: ACPI power management.
  (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_StaticPmEn.mask(), g6::kGeneralPwrmgt_StaticPmEn.mask());
  // Voltage control (the voltage tables are in the facts).
  if (f.vddc.count != 0) (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_VoltPwrmgtEn.mask(), g6::kGeneralPwrmgt_VoltPwrmgtEn.mask());
  // The MC register table the caller prepared; without one, dynamic AC timing is off (every level's ACIndex 0).
  dynamic_ac_timing_ = setup_.dynamic_ac_timing && setup_.mc.range_count != 0;
  f.options.dynamic_ac_timing = dynamic_ac_timing_;
  // Thermal protection, then the timing registers of 1.2 with the spread spectrum of step 8.
  if (setup_.thermal_protection) (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_ThermalProtectionDis.mask(), 0);
  DpmTimingValues timing;
  if (program_dpm_timing(access_, chip_info(chip_), setup_.xclk_10khz, f.options.sclk_spread, &timing) != DpmTimingStatus::Ok) [[unlikely]] {
    return dpm_status(SiDpmStatus::BadClock);
  }
  f.bsp = calculate_u_and_p(kDpmAsi, setup_.xclk_10khz, kDpmBspShift).p;
  f.pbsp = calculate_u_and_p(kDpmPasi, setup_.xclk_10khz, kDpmBspShift).p;
  f.dsp = timing.dsp;
  f.psp = timing.psp;
  // The firmware (the SMC stays in reset) and its header; the arbiter's boot timings moved to set F1.
  if (smc_.load(smc_image) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  if (const SiPowerStatus s = read_header(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (!mc_copy_and_switch_arbiter_set(access_, kMcArbFreqF0, kMcArbFreqF1)) [[unlikely]] return SiPowerStatus::SmcFailed;
  // The state table, the SPLL table, the arbiter index (the display is assumed off until display_changed()).
  SiLevelContext ctx;
  ctx.dpg_pipe_stutter_control = access_.read(g6::kDpgPipeStutterControl);
  if (const SiPowerStatus s = dpm_status(si_build_state_table(f, ctx, *bios_, &table_)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = upload_state_table(table_); s != SiPowerStatus::Ok) [[unlikely]] return s;
  const ByteView spll(bytes_, kSiSpllTableBytes);
  if (const SiPowerStatus s = dpm_status(si_build_spll_table(f, *bios_, spll)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = write_bytes(spll_start_, ConstByteView(bytes_, kSiSpllTableBytes)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  uint32_t index = 0;
  if (smc_.read_ram_word(arb_start_, &index) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  if (smc_.write_ram_word(arb_start_, si_arbiter_index_word(index)) != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  // 4.8 step 1: the MC register table (4.10 step 7) with the boot state's slots.
  if (dynamic_ac_timing_ && si_mc_upload(smc_, setup_.mc, mc_slots(f.boot)) != McRegisterStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  // 4.8 steps 2 to 5: PowerTune.
  if (const SiPowerStatus s = powertune_status(powertune_.initialize(setup_.powertune, setup_.xclk_10khz)); s != SiPowerStatus::Ok) [[unlikely]] {
    return s;
  }
  // 4.8 step 6: response times, deep sleep, the SMC start.
  if (const SiPowerStatus s = program_response_times(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (f.options.sclk_deep_sleep) {
    (void)access_.update(g6::kMiscClkCntl, g6::kMiscClkCntl_DeepSleepClkSelMask,
                         (kSiDeepSleepClockSelect << g6::kMiscClkCntl_DeepSleepClkSelShift) & g6::kMiscClkCntl_DeepSleepClkSelMask);
    (void)access_.update(g6::kCgSpllAutoscaleCntl, g6::kCgSpllAutoscaleCntl_AutoscaleOnSsClear.mask(),
                         g6::kCgSpllAutoscaleCntl_AutoscaleOnSsClear.mask());
  }
  if (smc_.start() != SmcStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  if (const SiPowerStatus s = send(msg::kNoDisplay); s != SiPowerStatus::Ok) [[unlikely]] return s;
  (void)access_.update(g6::kSclkPwrmgtCntl, g6::kSclkPwrmgtCntl_SclkPwrmgtOff.mask(), 0);
  (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), g6::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  // The thermal auto-throttle source (the digital sensor), with thermal protection on when the board has an internal controller.
  (void)access_.update(g6::kCgThermalCtrl, g6::kCgThermalCtrl_DpmEventSrc.mask(), g6::kCgThermalCtrl_DpmEventSrc.place(kSiDpmEventSourceDigital));
  if (setup_.thermal_protection) (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_ThermalProtectionDis.mask(), 0);
  // 4.8 step 7: the thermal controller after DPM has started (with the temperature range and the alert of si_dpm_late_enable).
  thermal_error_ = thermal_.start(setup_.fan, setup_.xclk_10khz);
  if (thermal_error_ != ThermalStatus::Ok) [[unlikely]] return SiPowerStatus::ThermalFailed;
  current_ = f.boot;
  current_lanes_ = setup_.boot.pcie_lanes;
  enabled_ = true;
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::disable() {
  kernel::ScopedMutex lock(mutex_);
  return disable_locked();
}

SiPowerStatus AmdSiSiPower::disable_locked() {
  SiPowerStatus first = SiPowerStatus::Ok;
  auto keep = [&first](SiPowerStatus s) {
    if (first == SiPowerStatus::Ok) first = s;
  };
  if (!smc_.running()) {
    enabled_ = false;
    return first;
  }
  const uint32_t protection = g6::kGeneralPwrmgt_ThermalProtectionDis.mask();
  if (thermal_.stop() != ThermalStatus::Ok) [[unlikely]] keep(SiPowerStatus::ThermalFailed);
  if (ulv_supported()) keep(send(msg::kDisableULV));
  (void)stop_dpm_timing(access_, chip_info(chip_));   // CG_FTV = 0 (refuses only GFX7)
  if (setup_.thermal_protection) (void)access_.update(g6::kGeneralPwrmgt, protection, protection);
  if (powertune_.disable_containment() == SiPowerTuneStatus::SmcFailed) [[unlikely]] keep(SiPowerStatus::SmcFailed);
  if (powertune_.disable_cac() == SiPowerTuneStatus::SmcFailed) [[unlikely]] keep(SiPowerStatus::SmcFailed);
  // Spread spectrum off.
  (void)access_.update(g6::kCgSpllSpreadSpectrum, g6::kCgSpllSpreadSpectrum_Ssen.mask(), 0);
  (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), 0);
  // The auto-throttle source off: no thermal protection wanted.
  (void)access_.update(g6::kGeneralPwrmgt, protection, protection);
  // The DPM stop, the firmware's defaults, the SMC held in reset.
  (void)access_.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), 0);
  keep(send(msg::kResetToDefaults));
  if (smc_.stop() != SmcStatus::Ok) [[unlikely]] keep(SiPowerStatus::SmcFailed);
  // The arbiter back on F0 from the set the arbiter table's index names (si_force_switch_to_arb_f0).
  uint32_t index = 0;
  if (arb_start_ != 0 && smc_.read_ram_word(arb_start_, &index) == SmcStatus::Ok) {
    const uint8_t set = static_cast<uint8_t>(index >> 24);
    if (set != kMcArbFreqF0 && !mc_copy_and_switch_arbiter_set(access_, set, kMcArbFreqF0)) [[unlikely]] keep(SiPowerStatus::SmcFailed);
  } else {
    keep(SiPowerStatus::SmcFailed);
  }
  enabled_ = false;
  forced_ = SiForcedLevel::Auto;
  current_ = setup_.facts.boot;
  return first;
}

SiPowerStatus AmdSiSiPower::set_power_state(const SiStateRequest& requested, const SiChangeInputs& inputs) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return SiPowerStatus::NotEnabled;
  return change_locked(requested, inputs);
}

SiPowerStatus AmdSiSiPower::change_locked(const SiStateRequest& requested, const SiChangeInputs& in) {
  SiPowerState next;
  if (si_adjust_state(requested.state, setup_.facts, in.adjust, &next) != SiDpmStatus::Ok) [[unlikely]] return SiPowerStatus::BadState;
  const SiPowerState old = current_;
  const bool video_changes = next.vclk_10khz != old.vclk_10khz || next.dclk_10khz != old.dclk_10khz;
  const bool video_before = video_changes && top_sclk(next) < top_sclk(old);
  const bool has_video = next.has_video();
  // 1. ULV off, the levels restricted.
  if (ulv_supported()) {
    if (const SiPowerStatus s = send(msg::kDisableULV); s != SiPowerStatus::Ok) [[unlikely]] return s;
  }
  if (const SiPowerStatus s = restrict_levels(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  // 2. (PCIe performance requests go through ACPI, which is not there: none is made.)
  // 3. The video clocks first when the top engine clock goes down.
  if (video_before && hooks_ != nullptr && !hooks_->set_uvd_clocks(next.vclk_10khz, next.dclk_10khz)) [[unlikely]] return SiPowerStatus::SmcFailed;
  // 4. Containment and CAC off (the old state's).
  if (const SiPowerStatus s = powertune_status(powertune_.disable_containment()); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = powertune_status(powertune_.disable_cac()); s != SiPowerStatus::Ok) [[unlikely]] return s;
  // 5. Halt.
  if (const SiPowerStatus s = halt(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  // 6. The software state, the display values, ULV, the MC slots, the arbiter timings.
  SiLevelContext ctx;
  ctx.active_crtcs = static_cast<uint32_t>(__builtin_popcount(in.display.active_crtc_mask));
  ctx.dpg_pipe_stutter_control = access_.read(g6::kDpgPipeStutterControl);
  ctx.uvd_active = has_video;
  if (const SiPowerStatus s = upload_driver_state(next, ctx); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (in.display.active_crtc_mask != 0 && in.display.line_time != 0) {
    // si_upload_smc_data: the first active CRTC and its watermarks in lines.
    const SiTableWrite writes[] = {{si_soft::kCrtcIndex, in.display.crtc_index},
                                   {si_soft::kMclkChangeBlockCpMin, in.display.wm_high / in.display.line_time},
                                   {si_soft::kMclkChangeBlockCpMax, in.display.wm_low / in.display.line_time}};
    for (const SiTableWrite& w : writes) {
      if (const SiPowerStatus s = write_soft(w.offset, w.value); s != SiPowerStatus::Ok) [[unlikely]] return s;
    }
  }
  if (ulv_supported()) {
    SiSmcState ulv;
    if (const SiPowerStatus s = dpm_status(si_ulv_state(setup_.facts, ctx, *bios_, &ulv)); s != SiPowerStatus::Ok) [[unlikely]] return s;
    const ByteView view(bytes_, kSiSingleStateBytes);
    if (const SiPowerStatus s = dpm_status(si_encode_state(ulv, view)); s != SiPowerStatus::Ok) [[unlikely]] return s;
    if (const SiPowerStatus s = write_bytes(state_start_ + st::kULVState, ConstByteView(bytes_, kSiSingleStateBytes)); s != SiPowerStatus::Ok)
        [[unlikely]] {
      return s;
    }
  }
  if (dynamic_ac_timing_ && si_mc_update_levels(smc_, setup_.mc, mc_slots(next)) != McRegisterStatus::Ok) [[unlikely]] return SiPowerStatus::SmcFailed;
  for (uint32_t i = 0; i < next.level_count; ++i) {
    SiArbSet set;
    if (const SiPowerStatus s = dpm_status(si_arbiter_set(setup_.facts, next.levels[i].sclk_10khz, next.levels[i].mclk_10khz, *bios_, &set));
        s != SiPowerStatus::Ok) [[unlikely]] {
      return s;
    }
    if (const SiPowerStatus s = write_arbiter_set(kSiArbDriver + i, set); s != SiPowerStatus::Ok) [[unlikely]] return s;
  }
  // 7. The PCIe lane width when the state asks for another.
  if (requested.pcie_lanes != current_lanes_ && hooks_ != nullptr) {
    const uint32_t lanes = hooks_->set_pcie_lanes(requested.pcie_lanes);
    if (const SiPowerStatus s = write_soft(si_soft::kNonUlvPcieLinkWidth, lanes); s != SiPowerStatus::Ok) [[unlikely]] return s;
    current_lanes_ = requested.pcie_lanes;
  }
  // 8. Resume and switch to the new software state.
  if (const SiPowerStatus s = resume(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = send(msg::kSwitchToSwState); s != SiPowerStatus::Ok) [[unlikely]] return s;
  current_ = next;
  // 9. The video clocks after the change, then the VCE clocks.
  if (video_changes && !video_before && hooks_ != nullptr && !hooks_->set_uvd_clocks(next.vclk_10khz, next.dclk_10khz)) [[unlikely]] {
    return SiPowerStatus::SmcFailed;
  }
  if ((next.evclk_10khz != old.evclk_10khz || next.ecclk_10khz != old.ecclk_10khz) && hooks_ != nullptr &&
      !hooks_->set_vce_clocks(next.evclk_10khz, next.ecclk_10khz)) [[unlikely]] {
    return SiPowerStatus::SmcFailed;
  }
  // 10. (No PCIe notification without ACPI.) 11. ULV again when the new state allows it.
  if (ulv_supported() && si_ulv_compatible(setup_.facts, next, in.adjust.current_dispclk_10khz)) {
    if (const SiPowerStatus s = send(msg::kEnableULV); s != SiPowerStatus::Ok) [[unlikely]] return s;
  }
  // 12. CAC, then containment.
  if (const SiPowerStatus s = powertune_status(powertune_.enable_cac(has_video)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = powertune_status(powertune_.enable_containment(has_video)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  // 13. si_power_control_set_level: the TDP limits with the SMC halted.
  if (const SiPowerStatus s = restrict_levels(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = halt(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = powertune_status(powertune_.write_tdp_limits(0)); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = resume(); s != SiPowerStatus::Ok) [[unlikely]] return s;
  if (const SiPowerStatus s = send(msg::kSwitchToSwState); s != SiPowerStatus::Ok) [[unlikely]] return s;
  // A forced level stays forced over the new state's levels (radeon_dpm_change_power_state_locked forces it again).
  return forced_ == SiForcedLevel::Auto ? SiPowerStatus::Ok : force_locked(forced_);
}

SiPowerStatus AmdSiSiPower::force_level(SiForcedLevel level) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return SiPowerStatus::NotEnabled;
  return force_locked(level);
}

SiPowerStatus AmdSiSiPower::force_locked(SiForcedLevel level) {
  const uint32_t levels = current_.level_count;
  SiPowerStatus s = SiPowerStatus::Ok;
  switch (level) {
    case SiForcedLevel::High:
      s = send(msg::kSetEnabledLevels, levels);
      if (s == SiPowerStatus::Ok) s = send(msg::kSetForcedLevels, 1);
      break;
    case SiForcedLevel::Low:
      s = send(msg::kSetForcedLevels, 0);
      if (s == SiPowerStatus::Ok) s = send(msg::kSetEnabledLevels, 1);
      break;
    case SiForcedLevel::Auto:
      s = send(msg::kSetForcedLevels, 0);
      if (s == SiPowerStatus::Ok) s = send(msg::kSetEnabledLevels, levels);
      break;
  }
  if (s != SiPowerStatus::Ok) [[unlikely]] return s;
  forced_ = level;
  return SiPowerStatus::Ok;
}

SiPowerStatus AmdSiSiPower::display_changed(uint32_t active_crtc_mask) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return SiPowerStatus::NotEnabled;
  switch (update_display_gap(access_, smc_, chip_info(chip_), active_crtc_mask)) {
    case DpmTimingStatus::Ok: return SiPowerStatus::Ok;
    case DpmTimingStatus::SmcFailed: return SiPowerStatus::SmcFailed;
    default: return SiPowerStatus::BadState;
  }
}

}  // namespace hardware::amd_si
