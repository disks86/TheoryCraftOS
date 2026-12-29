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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace egd = reg::egd;
namespace cmd = amd_radeon::atom::cmd;
namespace def = amd_radeon::atom::def;
using amd_radeon::AtomArgs;
using amd_radeon::AtomCall;
using amd_radeon::PmChangeStatus;
using amd_radeon::PmProfileIndex;

// RadeonKmsCore.md 15.2: boards on which DPM stays off unless the user asks for it.
struct DpmQuirk {
  uint16_t device, subsystem_vendor, subsystem_device;
};
constexpr DpmQuirk kDpmQuirks[] = {{0x6759, 0x1682, 0x3195}, {0x6840, 0x1179, 0xFB81}};

// SET_VOLTAGE_PARAMETERS_V2 / _V1_3 (AtomBios.CommandParams): type, mode, usVoltageLevel.
constexpr uint32_t kVoltageType = 0, kVoltageMode = 1, kVoltageLevel = 2, kVoltageArgs = 4;
// SET_ENGINE_CLOCK_PS_ALLOCATION / SET_MEMORY_CLOCK_PS_ALLOCATION: the target clock, then the reserved PLL parameter space.
constexpr uint32_t kClockArgs = 12;

uint32_t crtc_mask_of(const AmdEvergreenChip& chip) { return (1u << chip.crtc_count()) - 1; }

}  // namespace

DpmImplementation dpm_implementation(const AmdEvergreenChip& chip) {
  if (chip.is(Family::Aruba)) return DpmImplementation::Trinity;
  if (chip.is(Family::Cayman)) return DpmImplementation::Ni;
  if (chip.btc()) return DpmImplementation::Btc;
  if (chip.fusion()) return DpmImplementation::Sumo;
  return DpmImplementation::Cypress;
}

const char* dpm_implementation_name(DpmImplementation dpm) {
  switch (dpm) {
    case DpmImplementation::Cypress: return "Cypress DPM";
    case DpmImplementation::Sumo: return "Sumo DPM";
    case DpmImplementation::Btc: return "BTC DPM";
    case DpmImplementation::Ni: return "NI DPM";
    case DpmImplementation::Trinity: return "Trinity DPM";
  }
  return "?";
}

PmSelection select_pm_method(const AmdEvergreenChip& chip, const PmSelectionInput& input) {
  PmSelection out;
  out.dpm = dpm_implementation(chip);
  for (const DpmQuirk& q : kDpmQuirks) {
    out.quirk |= q.device == chip.device_id() && q.subsystem_vendor == input.subsystem_vendor && q.subsystem_device == input.subsystem_device;
  }
  const bool firmware = input.rlc_firmware && (chip.igp() || input.smc_firmware);
  const bool wanted = input.option == DpmOption::On || (input.option == DpmOption::Auto && !out.quirk);
  out.dpm_selected = firmware && wanted;
  return out;
}

const char* pm_init_status_name(PmInitStatus status) {
  switch (status) {
    case PmInitStatus::Ok: return "ok";
    case PmInitStatus::NoProfiles: return "no power state for the profiles";
    case PmInitStatus::DefaultsFailed: return "the default voltages and clocks could not be programmed";
  }
  return "?";
}

AmdEvergreenPm::AmdEvergreenPm(AmdEvergreenHardware& hw, amd_radeon::IAmdRadeonAtomRunner& runner, IAmdEvergreenPmEnvironment& env)
    : hw_(hw), runner_(runner), env_(env), radeon_chip_(hw.chip.radeon()) {}

// ---------------------------------------------------------------------------------------------------------------------------------
// The ATOM calls.

bool AmdEvergreenPm::set_voltage(uint8_t type, uint16_t mv) {
  amd_radeon::AtomRevision revision;
  if (amd_radeon::atom_revision(runner_, cmd::kSetVoltage, &revision) != AtomCall::Ok) [[unlikely]] {
    ++failures_;
    return false;
  }
  // crev 2 (SET_ASIC_VOLTAGE_MODE_SET_VOLTAGE) and crev 3 (ATOM_SET_VOLTAGE) take millivolts; crev 1 takes a voltage index of the
  // pre-PPLib tables, which a PPLib state does not have (status file, open gaps).
  if (revision.crev != 2 && revision.crev != 3) [[unlikely]] {
    ++failures_;
    return false;
  }
  AtomArgs args(kVoltageArgs);
  args.put8(kVoltageType, type);
  args.put8(kVoltageMode, revision.crev == 2 ? def::kSetAsicVoltageModeSetVoltage : def::kAtomSetVoltage);
  args.put16(kVoltageLevel, mv);
  if (runner_.run(cmd::kSetVoltage, args) != AtomCall::Ok) [[unlikely]] {
    ++failures_;
    return false;
  }
  return true;
}

bool AmdEvergreenPm::voltage_level(uint8_t type, uint16_t id, uint16_t* mv) {
  amd_radeon::AtomRevision revision;
  // AtomBios.md 15.5: only crev 3 answers ATOM_GET_VOLTAGE_LEVEL.
  if (amd_radeon::atom_revision(runner_, cmd::kSetVoltage, &revision) != AtomCall::Ok || revision.crev != 3) return false;
  AtomArgs args(kVoltageArgs);
  args.put8(kVoltageType, type);
  args.put8(kVoltageMode, def::kAtomGetVoltageLevel);
  args.put16(kVoltageLevel, id);
  if (runner_.run(cmd::kSetVoltage, args) != AtomCall::Ok) [[unlikely]] {
    ++failures_;
    return false;
  }
  *mv = static_cast<uint16_t>(args.get16(kVoltageLevel));
  return true;
}

bool AmdEvergreenPm::clock_table(uint32_t table, uint32_t clock_10khz) {
  if (clock_10khz == 0 || clock_10khz > pm::kMaxClock10khz) [[unlikely]] {
    ++failures_;
    return false;
  }
  AtomArgs args(kClockArgs);
  args.put32(0, clock_10khz);
  if (runner_.run(table, args) != AtomCall::Ok) [[unlikely]] {
    ++failures_;
    return false;
  }
  return true;
}

uint16_t AmdEvergreenPm::translate(uint8_t type, uint16_t value) {
  if (!voltage_is_flag(value)) return value;
  uint16_t mv = 0;
  if (voltage_level(type, value, &mv) && mv != 0 && !voltage_is_flag(mv)) return mv;
  return value;   // stays a flag: never programmed
}

bool AmdEvergreenPm::restore_defaults() {
  bool ok = true;
  if (table_.default_vddc != 0 && !voltage_is_flag(table_.default_vddc)) {
    if (set_voltage(pm::kTypeVddc, table_.default_vddc)) {
      vddc_ = table_.default_vddc;
    } else [[unlikely]] {
      ok = false;
    }
  }
  if (table_.default_vddci != 0 && !voltage_is_flag(table_.default_vddci)) {
    if (set_voltage(pm::kTypeVddci, table_.default_vddci)) {
      vddci_ = table_.default_vddci;
    } else [[unlikely]] {
      ok = false;
    }
  }
  if (table_.default_sclk_10khz != 0) {
    if (clock_table(cmd::kSetEngineClock, table_.default_sclk_10khz)) {
      current_.engine = table_.default_sclk_10khz;
    } else [[unlikely]] {
      ok = false;
    }
  }
  if (table_.default_mclk_10khz != 0) {
    if (clock_table(cmd::kSetMemoryClock, table_.default_mclk_10khz)) {
      current_.memory = table_.default_mclk_10khz;
    } else [[unlikely]] {
      ok = false;
    }
  }
  return ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Set-up.

PmInitStatus AmdEvergreenPm::init(const PmSelection& selection, const PowerStateTable& table, bool mc_firmware) {
  kernel::ScopedMutex guard(lock_);
  ready_ = false;
  selection_ = selection;
  table_ = table;
  mc_firmware_ = mc_firmware;
  // Leakage ids (0xFF01 ..) become millivolts where the BIOS can say; anything left with the flag bits is never programmed.
  for (uint32_t s = 0; s < table_.count; ++s) {
    PowerState& state = table_.states[s];
    for (uint32_t m = 0; m < state.mode_count; ++m) {
      state.modes[m].vddc = translate(pm::kTypeVddc, state.modes[m].vddc);
      state.modes[m].vddci = translate(pm::kTypeVddci, state.modes[m].vddci);
    }
  }
  table_.default_vddc = translate(pm::kTypeVddc, table_.default_vddc);
  table_.default_vddci = translate(pm::kTypeVddci, table_.default_vddci);
  amd_radeon::PmPowerState states[power_state::kMaxStates];
  const uint32_t n = table_.profile_states(ArrayView<amd_radeon::PmPowerState>(states, power_state::kMaxStates));
  if (!amd_radeon::pm_init_profiles(radeon_chip_, ArrayView<const amd_radeon::PmPowerState>(states, n), table_.default_state, &profiles_))
      [[unlikely]] {
    return PmInitStatus::NoProfiles;
  }
  current_ = amd_radeon::PmClockState();
  current_.engine = table_.default_sclk_10khz;
  current_.memory = table_.default_mclk_10khz;
  current_.state = table_.default_state;
  current_.mode = 0;
  vddc_ = vddci_ = 0;
  ready_ = true;
  if (amd_radeon::pm_restore_btc_defaults(radeon_chip_, mc_firmware_) && !restore_defaults()) [[unlikely]] {
    return PmInitStatus::DefaultsFailed;
  }
  return PmInitStatus::Ok;
}

bool AmdEvergreenPm::ready() const {
  kernel::ScopedMutex guard(lock_);
  return ready_;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Changing the state.

const PowerClockMode* AmdEvergreenPm::mode_of(uint32_t state, uint32_t mode) const {
  if (state >= table_.count || mode >= table_.states[state].mode_count) [[unlikely]] return nullptr;
  return &table_.states[state].modes[mode];
}

void AmdEvergreenPm::read_requests(uint32_t crtc_mask, bool disable) {
  // 15.7: CRTC_DISP_READ_REQUEST_DISABLE on the active CRTCs around the clock change.
  const uint32_t bit = egd::kEvergreenCrtcControl_EvergreenCrtcDispReadRequestDisable.mask();
  for (uint32_t crtc = 0; crtc < hw_.chip.crtc_count(); ++crtc) {
    if ((crtc_mask & (1u << crtc)) == 0) continue;
    const uint32_t reg = egd::kEvergreenCrtcControl + crtc_offset(crtc);
    const uint32_t old = hw_.mmio.read32(reg);
    hw_.mmio.write32(reg, disable ? old | bit : old & ~bit);
  }
}

void AmdEvergreenPm::vblank_hold(uint32_t crtc_mask, bool hold) {
  // The blank is waited for by polling CRTC_STATUS (wait_vblank), which needs no vertical-blank interrupt to be held on.
  (void)crtc_mask;
  (void)hold;
}

bool AmdEvergreenPm::in_vblank(uint32_t crtc_mask) {
  const uint32_t bit = egd::kEvergreenCrtcStatus_EvergreenCrtcVBlank.mask();
  bool any = false;
  for (uint32_t crtc = 0; crtc < hw_.chip.crtc_count(); ++crtc) {
    if ((crtc_mask & (1u << crtc)) == 0) continue;
    any |= (hw_.mmio.read32(egd::kEvergreenCrtcStatus + crtc_offset(crtc)) & bit) != 0;
  }
  return any;
}

bool AmdEvergreenPm::wait_vblank(uint32_t crtc_mask, uint64_t timeout_us) {
  return driver::IRegisterSpace::poll(hw_.time, timeout_us, 1, [&] { return in_vblank(crtc_mask); });
}

void AmdEvergreenPm::set_voltage_misc(uint32_t state, uint32_t mode) {
  voltage_held_ = false;
  const PowerClockMode* m = mode_of(state, mode);
  if (!m) [[unlikely]] return;
  if (m->vddc != 0 && !voltage_is_flag(m->vddc) && m->vddc != vddc_) {
    if (set_voltage(pm::kTypeVddc, m->vddc)) {
      vddc_ = m->vddc;
    } else [[unlikely]] {
      voltage_held_ = true;
    }
  }
  // Barts .. Cayman: one state serves single and multi head, and the low and mid multi-head profiles run the memory clock of the high one
  // (RadeonKmsCore.md 15.2 step 4), so their VDDCI is the high multi-head mode's too.
  const PowerClockMode* vddci_mode = m;
  const bool multi_head_low = index_ == PmProfileIndex::LowMh || index_ == PmProfileIndex::MidMh;
  if (hw_.chip.at_least(Family::Barts) && active_crtcs_ != 0 && multi_head_low) {
    const PowerClockMode* high = mode_of(state, profiles_[PmProfileIndex::HighMh].on_mode);
    if (high) vddci_mode = high;
  }
  const uint16_t vddci = vddci_mode->vddci;
  if (vddci != 0 && !voltage_is_flag(vddci) && vddci != vddci_) {
    if (set_voltage(pm::kTypeVddci, vddci)) {
      vddci_ = vddci;
    } else [[unlikely]] {
      voltage_held_ = true;
    }
  }
}

bool AmdEvergreenPm::set_engine_clock(uint32_t clock) {
  // A clock is never raised over a voltage that did not change with it.
  if (voltage_held_ && clock > current_.engine) [[unlikely]] return false;
  return clock_table(cmd::kSetEngineClock, clock);
}

bool AmdEvergreenPm::set_memory_clock(uint32_t clock) {
  if (voltage_held_ && clock > current_.memory) [[unlikely]] return false;
  return clock_table(cmd::kSetMemoryClock, clock);
}

void AmdEvergreenPm::bandwidth_update() {
  WatermarkClocks clocks;
  clocks.sclk_khz = current_.engine * 10;
  clocks.mclk_khz = current_.memory * 10;
  env_.bandwidth_update(clocks);
}

PmChangeStatus AmdEvergreenPm::apply_locked() {
  if (!ready_) [[unlikely]] return PmChangeStatus::Unchanged;
  const uint32_t mask = env_.active_crtc_mask() & crtc_mask_of(hw_.chip);
  const uint32_t active = static_cast<uint32_t>(__builtin_popcount(mask));
  index_ = amd_radeon::pm_profile_index(choice_, on_ac_, active);
  uint32_t state = 0, mode = 0;
  amd_radeon::pm_profile_target(profiles_, index_, active, &state, &mode);
  const PowerClockMode* m = mode_of(state, mode);
  if (!m) [[unlikely]] return PmChangeStatus::Unchanged;   // pm_init_profiles keeps every entry inside the table
  amd_radeon::PmChangeRequest request;
  request.method = amd_radeon::PmMethod::Profile;
  request.target.engine = m->sclk_10khz;
  request.target.memory = m->mclk_10khz;
  request.target.state = state;
  request.target.mode = mode;
  request.profile = index_;
  const amd_radeon::PmProfileEntry& high = profiles_[PmProfileIndex::HighMh];
  const PowerClockMode* high_mode = mode_of(high.on_state, high.on_mode);
  request.high_mh_memory = high_mode ? high_mode->mclk_10khz : m->mclk_10khz;
  request.crtc_mask = mask;
  amd_radeon::PmChangeLimits limits;
  limits.default_engine = table_.default_sclk_10khz;
  limits.default_memory = table_.default_mclk_10khz;
  limits.memory_clock_changeable = !hw_.chip.igp();
  limits.mc_firmware = mc_firmware_;
  // pm_change_clocks's own test, made first so that an unchanged state does not stop the display reads.
  const amd_radeon::PmClockState target = amd_radeon::pm_clamp_target(radeon_chip_, request, limits);
  const bool memory_changes = limits.memory_clock_changeable && target.memory != current_.memory;
  if (target.engine == current_.engine && !memory_changes && target.state == current_.state && target.mode == current_.mode) {
    return PmChangeStatus::Unchanged;
  }
  active_crtcs_ = active;
  read_requests(mask, true);
  const PmChangeStatus status = amd_radeon::pm_change_clocks(radeon_chip_, *this, request, limits, &current_);
  read_requests(mask, false);
  voltage_held_ = false;
  return status;
}

PmChangeStatus AmdEvergreenPm::apply() {
  kernel::ScopedMutex guard(lock_);
  return apply_locked();
}

PmChangeStatus AmdEvergreenPm::set_profile(amd_radeon::PmProfileChoice choice) {
  kernel::ScopedMutex guard(lock_);
  choice_ = choice;
  return apply_locked();
}

PmChangeStatus AmdEvergreenPm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  on_ac_ = on_ac;
  return apply_locked();
}

PmChangeStatus AmdEvergreenPm::resume() {
  kernel::ScopedMutex guard(lock_);
  if (!ready_) [[unlikely]] return PmChangeStatus::Unchanged;
  current_ = amd_radeon::PmClockState();
  current_.engine = table_.default_sclk_10khz;
  current_.memory = table_.default_mclk_10khz;
  current_.state = table_.default_state;
  vddc_ = vddci_ = 0;
  if (amd_radeon::pm_restore_btc_defaults(radeon_chip_, mc_firmware_)) (void)restore_defaults();   // failures are counted
  return apply_locked();
}

amd_radeon::PmClockState AmdEvergreenPm::current() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}
uint16_t AmdEvergreenPm::current_vddc() const {
  kernel::ScopedMutex guard(lock_);
  return vddc_;
}
uint16_t AmdEvergreenPm::current_vddci() const {
  kernel::ScopedMutex guard(lock_);
  return vddci_;
}
PmSelection AmdEvergreenPm::selection() const {
  kernel::ScopedMutex guard(lock_);
  return selection_;
}
PmProfileIndex AmdEvergreenPm::profile_index() const {
  kernel::ScopedMutex guard(lock_);
  return index_;
}
uint32_t AmdEvergreenPm::atom_failures() const {
  kernel::ScopedMutex guard(lock_);
  return failures_;
}

}  // namespace hardware::amd_evergreen
