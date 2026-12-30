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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace r7 = reg::r7;
namespace cmd = amd_radeon::atom::cmd;
namespace def = amd_radeon::atom::def;
using amd_radeon::AtomArgs;
using amd_radeon::AtomCall;

// SET_VOLTAGE_PARAMETERS_V2 / _V1_3 (AtomBios.CommandParams): type, mode, usVoltageLevel.
constexpr uint32_t kVoltageType = 0, kVoltageMode = 1, kVoltageLevel = 2, kVoltageArgs = 4;

// The user's UI class, then the other two in a fixed order.
void class_order(CyUserState user, uint8_t out[3]) {
  constexpr uint8_t b = power_state::kClassUiBattery, m = power_state::kClassUiBalanced, p = power_state::kClassUiPerformance;
  switch (user) {
    case CyUserState::Battery: out[0] = b, out[1] = m, out[2] = p; return;
    case CyUserState::Performance: out[0] = p, out[1] = m, out[2] = b; return;
    case CyUserState::Balanced: break;
  }
  out[0] = m, out[1] = p, out[2] = b;
}

uint32_t popcount(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

// Whether state `i` may run now (the display, power-source and conversion rules).
bool usable(const PowerStateTable& table, uint32_t i, const CyPickInput& in) {
  const PowerState& s = table.states[i];
  if (s.single_display_only && popcount(in.active_crtcs) > 1) return false;
  if (!in.on_ac && (s.caps & power_state::kCapsDisallowOnDc) != 0) return false;
  CyState levels;
  return cy_state_from_power_state(s, in.max_vddc_mv, &levels);
}

uint32_t state_count(const PowerStateTable& table) { return table.count < power_state::kMaxStates ? table.count : power_state::kMaxStates; }

}  // namespace

const char* cy_pm_status_name(CyPmStatus status) {
  switch (status) {
    case CyPmStatus::Ok: return "ok";
    case CyPmStatus::NotCypress: return "not a Cypress DPM chip";
    case CyPmStatus::NoImage: return "the BIOS image does not open";
    case CyPmStatus::NoFirmwareInfo: return "no FirmwareInfo 2.x";
    case CyPmStatus::NoReference: return "no PLL reference clock";
    case CyPmStatus::BadBoard: return "the board facts do not read";
    case CyPmStatus::NoBootState: return "the boot state is not usable";
    case CyPmStatus::NoMemory: return "out of memory";
    case CyPmStatus::EnableFailed: return "DPM enable failed";
    case CyPmStatus::NotEnabled: return "DPM is not enabled";
    case CyPmStatus::RingsBusy: return "the rings did not go idle";
    case CyPmStatus::StateFailed: return "the state change failed";
    case CyPmStatus::Unchanged: return "unchanged";
  }
  return "?";
}

bool cy_pick_state(const PowerStateTable& table, const CyPickInput& in, uint32_t* index) {
  const uint32_t count = state_count(table);
  if (in.uvd_active) {
    // UVDSTATE, then the HD and SD classes.
    constexpr uint16_t kUvdClasses[] = {power_state::kClassUvd, power_state::kClassHd, power_state::kClassSd};
    for (const uint16_t c : kUvdClasses) {
      for (uint32_t i = 0; i < count; ++i) {
        if ((table.states[i].classification & c) != 0 && usable(table, i, in)) {
          *index = i;
          return true;
        }
      }
    }
  }
  uint8_t order[3];
  class_order(in.user, order);
  for (const uint8_t c : order) {
    for (uint32_t i = 0; i < count; ++i) {
      const PowerState& s = table.states[i];
      // States classed for a special purpose (ACPI, thermal, UVD) are not UI states even when their UI bits are set.
      constexpr uint16_t kSpecial = power_state::kClassAcpi | power_state::kClassThermal | power_state::kClassUvd | power_state::kClassHd |
                                    power_state::kClassSd | power_state::kClassHd2;
      if ((s.classification & power_state::kClassUiMask) != c || (s.classification & kSpecial) != 0) continue;
      if (usable(table, i, in)) {
        *index = i;
        return true;
      }
    }
  }
  if (table.default_state < count) {
    CyState levels;
    if (cy_state_from_power_state(table.states[table.default_state], in.max_vddc_mv, &levels)) {
      *index = table.default_state;
      return true;
    }
  }
  return false;
}

uint16_t cy_query_max_vddc(amd_radeon::IAmdRadeonAtomRunner& runner) {
  amd_radeon::AtomRevision revision;
  if (amd_radeon::atom_revision(runner, cmd::kSetVoltage, &revision) != AtomCall::Ok) return 0;
  AtomArgs args(kVoltageArgs);
  if (revision.crev == 2) {
    args.put8(kVoltageType, def::kSetVoltageGetMaxVoltage);
    args.put8(kVoltageMode, 0);
    args.put16(kVoltageLevel, 0);
  } else if (revision.crev == 3) {
    args.put8(kVoltageType, def::kVoltageTypeVddc);
    args.put8(kVoltageMode, def::kAtomGetVoltageLevel);
    args.put16(kVoltageLevel, def::kAtomVirtualVoltageId0);
  } else {
    return 0;   // crev 1 has no query (AtomBios.md 15.5)
  }
  if (runner.run(cmd::kSetVoltage, args) != AtomCall::Ok) [[unlikely]] return 0;
  const uint16_t mv = static_cast<uint16_t>(args.get16(kVoltageLevel));
  return voltage_is_flag(mv) ? 0 : mv;
}

// ---------------------------------------------------------------------------------------------------------------------------------

AmdEvergreenCypressPm::AmdEvergreenCypressPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw,
                                             amd_radeon::IAmdRadeonAtomRunner& runner, IAmdEvergreenCypressPmEnvironment& env)
    : allocator_(allocator), hw_(hw), runner_(runner), env_(env) {}

AmdEvergreenCypressPm::~AmdEvergreenCypressPm() { disable(); }

CyPmStatus AmdEvergreenCypressPm::init(ConstByteView bios, const PowerStateTable& table, const AmdEvergreenFirmware& firmware) {
  kernel::ScopedMutex guard(lock_);
  disable_locked();
  if (!hw_.chip.evergreen_discrete()) [[unlikely]] return CyPmStatus::NotCypress;
  if (image_.open(bios) != amd_atom::AtomError::None) [[unlikely]] return CyPmStatus::NoImage;
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image_, &info) != amd_atom::AtomError::None || info.atomfirmware || info.frev != 2) [[unlikely]] {
    return CyPmStatus::NoFirmwareInfo;
  }
  CyBiosInputs inputs;
  inputs.spll_reference_10khz = info.legacy.reference_clock;
  inputs.mpll_reference_10khz = info.legacy.memory_reference_clock;
  if (inputs.spll_reference_10khz == 0 || inputs.mpll_reference_10khz == 0) [[unlikely]] return CyPmStatus::NoReference;
  inputs.firmware_capability = info.capability;
  inputs.bios_scratch4 = hw_.mmio.read32(r7::kBiosScratch4);
  inputs.gddr5 = r7::kMcSeqMisc0_McSeqMisc0Gddr5Mask.take(hw_.mmio.read32(r7::kMcSeqMisc0)) == r7::kMcSeqMisc0_McSeqMisc0Gddr5Value;
  max_vddc_ = cy_query_max_vddc(runner_);
  inputs.max_vddc_mv = max_vddc_;

  table_ = UniquePointer<PowerStateTable>::make(allocator_, table);
  if (!table_) [[unlikely]] return CyPmStatus::NoMemory;
  if (cy_board_from_bios(image_, inputs, *table_, &board_) != CyBoardStatus::Ok) [[unlikely]] return CyPmStatus::BadBoard;
  // The boot state: the default state (already at the FirmwareInfo clocks) with the FirmwareInfo boot voltages.
  if (table_->default_state >= state_count(*table_) ||
      !cy_state_from_power_state(table_->states[table_->default_state], max_vddc_, &boot_)) [[unlikely]] {
    return CyPmStatus::NoBootState;
  }
  for (CyLevel& level : boot_.levels) {
    if (info.boot_vddc_mv != 0 && !voltage_is_flag(info.boot_vddc_mv)) level.vddc = info.boot_vddc_mv;
    if (info.boot_vddci_mv != 0 && !voltage_is_flag(info.boot_vddci_mv)) level.vddci = info.boot_vddci_mv;
  }

  sram_ = UniquePointer<AmdEvergreenSmcSram>::make(allocator_, hw_.mmio, hw_.chip.smc_sram_bytes());
  if (!sram_) [[unlikely]] return CyPmStatus::NoMemory;
  smc_ = UniquePointer<AmdEvergreenSmc>::make(allocator_, hw_, *sram_);
  atom_ = UniquePointer<AmdEvergreenCypressAtom>::make(allocator_, runner_, image_, inputs.firmware_capability);
  upll_ = UniquePointer<AmdEvergreenUpll>::make(allocator_, hw_, board_.spll_reference_10khz);
  if (!smc_ || !atom_ || !upll_) [[unlikely]] return CyPmStatus::NoMemory;
  dpm_ = UniquePointer<AmdEvergreenCypressDpm>::make(allocator_, hw_, *smc_, *sram_, *atom_);
  if (!dpm_) [[unlikely]] return CyPmStatus::NoMemory;
  return enable_locked(firmware);
}

CyPmStatus AmdEvergreenCypressPm::enable_locked(const AmdEvergreenFirmware& firmware) {
  dpm_->setup(board_, upll_.get());
  dpm_status_ = dpm_->enable(firmware, boot_);
  if (dpm_status_ != CyDpmStatus::Ok) [[unlikely]] return CyPmStatus::EnableFailed;
  enabled_ = true;
  current_ = table_->default_state;
  current_levels_ = boot_;
  display_known_ = false;
  return CyPmStatus::Ok;
}

CyPmStatus AmdEvergreenCypressPm::resume(const AmdEvergreenFirmware& firmware) {
  kernel::ScopedMutex guard(lock_);
  if (!dpm_) [[unlikely]] return CyPmStatus::NotEnabled;
  disable_locked();
  return enable_locked(firmware);
}

CyPmStatus AmdEvergreenCypressPm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return CyPmStatus::NotEnabled;
  dpm_status_ = dpm_->late_enable();
  if (dpm_status_ != CyDpmStatus::Ok) [[unlikely]] return CyPmStatus::StateFailed;
  return CyPmStatus::Ok;
}

CyPmStatus AmdEvergreenCypressPm::apply() {
  kernel::ScopedMutex guard(lock_);
  return apply_locked();
}

CyPmStatus AmdEvergreenCypressPm::set_user_state(CyUserState user) {
  kernel::ScopedMutex guard(lock_);
  pick_.user = user;
  return apply_locked();
}

CyPmStatus AmdEvergreenCypressPm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  pick_.on_ac = on_ac;
  return apply_locked();
}

CyPmStatus AmdEvergreenCypressPm::set_uvd_active(bool active) {
  kernel::ScopedMutex guard(lock_);
  pick_.uvd_active = active;
  return apply_locked();
}

CyPmStatus AmdEvergreenCypressPm::apply_locked() {
  if (!enabled_) return CyPmStatus::NotEnabled;
  pick_.active_crtcs = env_.active_crtc_mask();
  pick_.max_vddc_mv = max_vddc_;
  uint32_t index = 0;
  if (!cy_pick_state(*table_, pick_, &index)) [[unlikely]] return CyPmStatus::NoBootState;
  CyState next = boot_;
  if (index != table_->default_state && !cy_state_from_power_state(table_->states[index], max_vddc_, &next)) [[unlikely]] {
    return CyPmStatus::NoBootState;   // cy_pick_state only returns states that convert
  }
  const bool state_changes = index != current_;
  const bool display_changes = !display_known_ || pick_.active_crtcs != display_mask_;
  if (!state_changes && !display_changes) return CyPmStatus::Unchanged;
  if (state_changes && !env_.wait_rings_idle()) [[unlikely]] return CyPmStatus::RingsBusy;
  // The watermarks of the state about to run, then the displays, then the state.
  WatermarkClocks high, low;
  high.sclk_khz = next.levels[cy_dpm::kLevels - 1].sclk_10khz * 10;
  high.mclk_khz = next.levels[cy_dpm::kLevels - 1].mclk_10khz * 10;
  low.sclk_khz = next.levels[0].sclk_10khz * 10;
  low.mclk_khz = next.levels[0].mclk_10khz * 10;
  env_.dpm_bandwidth_update(high, low);
  if (display_changes) {
    dpm_status_ = dpm_->display_changed(pick_.active_crtcs);
    if (dpm_status_ != CyDpmStatus::Ok) [[unlikely]] return CyPmStatus::StateFailed;
    display_mask_ = pick_.active_crtcs;
    display_known_ = true;
  }
  if (state_changes) {
    dpm_status_ = dpm_->set_state(next);
    if (dpm_status_ != CyDpmStatus::Ok) [[unlikely]] {
      // The engine's state is whatever it reached; the running state is the one it reports.
      current_levels_ = dpm_->current();
      return CyPmStatus::StateFailed;
    }
    current_ = index;
    current_levels_ = next;
  }
  return CyPmStatus::Ok;
}

void AmdEvergreenCypressPm::disable() {
  kernel::ScopedMutex guard(lock_);
  disable_locked();
}

void AmdEvergreenCypressPm::disable_locked() {
  if (!enabled_) return;
  dpm_->disable();
  enabled_ = false;
  if (table_) current_ = table_->default_state;
  current_levels_ = boot_;
  display_known_ = false;
}

bool AmdEvergreenCypressPm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

CyDpmStatus AmdEvergreenCypressPm::dpm_status() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_status_;
}

uint32_t AmdEvergreenCypressPm::current_state() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}

CyState AmdEvergreenCypressPm::current_levels() const {
  kernel::ScopedMutex guard(lock_);
  return current_levels_;
}

void AmdEvergreenCypressPm::current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) {
  kernel::ScopedMutex guard(lock_);
  uint32_t level = 0;
  if (enabled_) {
    // R600R700.Dpm.md 7.11: CURRENT_PROFILE_INDEX 0 .. 2 is the low, medium or high level of the current state.
    level = r7::kTargetAndCurrentProfileIndex_CurrentProfileIndexMask.take(hw_.mmio.read32(r7::kTargetAndCurrentProfileIndex));
    level = level < cy_dpm::kLevels ? level : cy_dpm::kLevels - 1;
  }
  *sclk_10khz = current_levels_.levels[level].sclk_10khz;
  *mclk_10khz = current_levels_.levels[level].mclk_10khz;
}

void AmdEvergreenCypressPm::watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const {
  kernel::ScopedMutex guard(lock_);
  high->sclk_khz = current_levels_.levels[cy_dpm::kLevels - 1].sclk_10khz * 10;
  high->mclk_khz = current_levels_.levels[cy_dpm::kLevels - 1].mclk_10khz * 10;
  low->sclk_khz = current_levels_.levels[0].sclk_10khz * 10;
  low->mclk_khz = current_levels_.levels[0].mclk_10khz * 10;
}

CyBoard AmdEvergreenCypressPm::board() const {
  kernel::ScopedMutex guard(lock_);
  return board_;
}

uint16_t AmdEvergreenCypressPm::max_vddc() const {
  kernel::ScopedMutex guard(lock_);
  return max_vddc_;
}

}  // namespace hardware::amd_evergreen
