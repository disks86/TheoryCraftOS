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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCaymanPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace r7 = reg::r7;
namespace ni = reg::ni;

uint32_t state_count(const PowerStateTable& table) { return table.count < power_state::kMaxStates ? table.count : power_state::kMaxStates; }

// A level voltage: millivolts, or the 0xFF01 flag for the board's maximum VDDC; any other flag is refused.
bool level_voltage(uint16_t raw, uint16_t max_vddc, uint16_t* mv) {
  if (!voltage_is_flag(raw)) {
    *mv = raw;
    return true;
  }
  if (raw != cy_atom::kMaxVddcFlag || max_vddc == 0) [[unlikely]] return false;
  *mv = max_vddc;
  return true;
}

bool same_levels(const NiState& a, const NiState& b) {
  if (a.count != b.count || a.disallow_on_dc != b.disallow_on_dc || a.uvd != b.uvd || a.vclk_10khz != b.vclk_10khz ||
      a.dclk_10khz != b.dclk_10khz) {
    return false;
  }
  const uint32_t n = a.count < ni_dpm::kMaxLevels ? a.count : ni_dpm::kMaxLevels;
  for (uint32_t i = 0; i < n; ++i) {
    const CyLevel& x = a.levels[i];
    const CyLevel& y = b.levels[i];
    if (x.sclk_10khz != y.sclk_10khz || x.mclk_10khz != y.mclk_10khz || x.vddc != y.vddc || x.vddci != y.vddci || x.flags != y.flags) {
      return false;
    }
  }
  return true;
}

uint32_t top_level(const NiState& s) { return s.count == 0 ? 0 : (s.count <= ni_dpm::kMaxLevels ? s.count : ni_dpm::kMaxLevels) - 1; }

void clocks_of(const NiState& s, WatermarkClocks* high, WatermarkClocks* low) {
  const CyLevel& h = s.levels[top_level(s)];
  high->sclk_khz = h.sclk_10khz * 10;
  high->mclk_khz = h.mclk_10khz * 10;
  low->sclk_khz = s.levels[0].sclk_10khz * 10;
  low->mclk_khz = s.levels[0].mclk_10khz * 10;
}

}  // namespace

bool ni_state_from_power_state(const PowerState& state, uint16_t max_vddc_mv, NiState* out) {
  *out = NiState();
  const uint32_t modes = state.mode_count < power_state::kMaxModes ? state.mode_count : power_state::kMaxModes;
  if (modes == 0) [[unlikely]] return false;
  static_assert(power_state::kMaxModes <= ni_dpm::kMaxLevels, "a PowerPlay state fits the SMC's levels");
  for (uint32_t i = 0; i < modes; ++i) {
    const PowerClockMode& mode = state.modes[i];
    CyLevel& level = out->levels[i];
    level.sclk_10khz = mode.sclk_10khz;
    level.mclk_10khz = mode.mclk_10khz;
    level.flags = mode.flags;
    if (!level_voltage(mode.vddc, max_vddc_mv, &level.vddc) || !level_voltage(mode.vddci, max_vddc_mv, &level.vddci)) [[unlikely]] {
      *out = NiState();
      return false;
    }
  }
  out->count = modes;
  out->disallow_on_dc = (state.caps & power_state::kCapsDisallowOnDc) != 0;
  out->vclk_10khz = state.vclk_10khz;
  out->dclk_10khz = state.dclk_10khz;
  out->uvd = btc_is_uvd_state(state.classification, state.classification2);
  return true;
}

bool ni_state_converts(const PowerState& state, uint16_t max_vddc_mv) {
  NiState levels;
  return ni_state_from_power_state(state, max_vddc_mv, &levels);
}

BtcAdjustResult ni_adjust_state(const BtcAdjustInput& in, NiState* state) {
  const uint32_t n = state->count < ni_dpm::kMaxLevels ? state->count : ni_dpm::kMaxLevels;
  const BtcAdjustResult result = btc_adjust_levels(in, ArrayView<CyLevel>(state->levels, n));
  if (!result.dc_compatible) state->disallow_on_dc = true;
  return result;
}

bool ni_board_from_powerplay(const amd_atom::AmdAtomImage& image, amd_atom::AtomCacLeakageTable* scratch, NiBoard* board) {
  board->tdp_limit = board->near_tdp_limit = board->sq_ramping_threshold = board->cac_leakage = 0;
  board->tdp_od_limit = 0;
  board->leakage = NiLeakageTable();
  amd_atom::AmdAtomPowerPlay pp;
  if (pp.open(image) != amd_atom::AtomError::None) [[unlikely]] return false;
  const amd_atom::AtomPplibHeader& h = pp.header();
  if (h.header_version < 5) return true;   // no power-tune values: power containment and CAC stay off
  board->tdp_limit = h.tdp_limit;
  board->near_tdp_limit = h.near_tdp_limit;
  board->sq_ramping_threshold = h.sq_ramping_threshold;
  board->cac_leakage = h.cac_leakage;
  board->tdp_od_limit = h.tdp_od_limit;
  const amd_atom::AtomError err = pp.cac_leakage_table(scratch);
  if (err == amd_atom::AtomError::TableMissing) return true;
  if (err != amd_atom::AtomError::None) [[unlikely]] return false;
  if (scratch->new_format) return true;   // three VDDC values per record, no leakage values
  const uint32_t n = scratch->count < ni_dpm::kMaxLeakageEntries ? scratch->count : ni_dpm::kMaxLeakageEntries;
  for (uint32_t i = 0; i < n; ++i) board->leakage.entries[i] = {scratch->records[i].vddc, scratch->records[i].leakage};
  board->leakage.count = n;
  return true;
}

const char* ni_pm_status_name(NiPmStatus status) {
  switch (status) {
    case NiPmStatus::Ok: return "ok";
    case NiPmStatus::NotCayman: return "not a Cayman";
    case NiPmStatus::NoImage: return "the BIOS image does not open";
    case NiPmStatus::NoFirmwareInfo: return "no FirmwareInfo 2.x";
    case NiPmStatus::NoReference: return "no PLL reference clock";
    case NiPmStatus::BadBoard: return "the board facts do not read";
    case NiPmStatus::NoBootState: return "the boot state is not usable";
    case NiPmStatus::NoMemory: return "out of memory";
    case NiPmStatus::EnableFailed: return "DPM enable failed";
    case NiPmStatus::NotEnabled: return "DPM is not enabled";
    case NiPmStatus::RingsBusy: return "the rings did not go idle";
    case NiPmStatus::StateFailed: return "the state change failed";
    case NiPmStatus::Unchanged: return "unchanged";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------------

AmdEvergreenCaymanPm::AmdEvergreenCaymanPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw,
                                           amd_radeon::IAmdRadeonAtomRunner& runner, IAmdEvergreenCypressPmEnvironment& env)
    : allocator_(allocator), hw_(hw), runner_(runner), env_(env) {}

AmdEvergreenCaymanPm::~AmdEvergreenCaymanPm() { disable(); }

NiPmStatus AmdEvergreenCaymanPm::init(ConstByteView bios, const PowerStateTable& table, const AmdEvergreenFirmware& firmware) {
  kernel::ScopedMutex guard(lock_);
  disable_locked();
  if (!hw_.chip.is(Family::Cayman)) [[unlikely]] return NiPmStatus::NotCayman;
  if (image_.open(bios) != amd_atom::AtomError::None) [[unlikely]] return NiPmStatus::NoImage;
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image_, &info) != amd_atom::AtomError::None || info.atomfirmware || info.frev != 2) [[unlikely]] {
    return NiPmStatus::NoFirmwareInfo;
  }
  CyBiosInputs inputs;
  inputs.spll_reference_10khz = info.legacy.reference_clock;
  inputs.mpll_reference_10khz = info.legacy.memory_reference_clock;
  if (inputs.spll_reference_10khz == 0 || inputs.mpll_reference_10khz == 0) [[unlikely]] return NiPmStatus::NoReference;
  inputs.firmware_capability = info.capability;
  inputs.bios_scratch4 = hw_.mmio.read32(r7::kBiosScratch4);
  inputs.gddr5 = r7::kMcSeqMisc0_McSeqMisc0Gddr5Mask.take(hw_.mmio.read32(r7::kMcSeqMisc0)) == r7::kMcSeqMisc0_McSeqMisc0Gddr5Value;
  gddr5_ = inputs.gddr5;
  max_vddc_ = cy_query_max_vddc(runner_);
  inputs.max_vddc_mv = max_vddc_;

  table_ = UniquePointer<PowerStateTable>::make(allocator_, table);
  board_ = UniquePointer<NiBoard>::make(allocator_);
  tables_ = UniquePointer<BtcPmTables>::make(allocator_);
  vbios_mc_ = UniquePointer<amd_atom::AtomMcRegisterTable>::make(allocator_);
  UniquePointer<amd_atom::AtomClockVoltageTable> scratch = UniquePointer<amd_atom::AtomClockVoltageTable>::make(allocator_);
  UniquePointer<amd_atom::AtomCacLeakageTable> leakage = UniquePointer<amd_atom::AtomCacLeakageTable>::make(allocator_);
  if (!table_ || !board_ || !tables_ || !vbios_mc_ || !scratch || !leakage) [[unlikely]] return NiPmStatus::NoMemory;
  NiBoard& board = *board_;
  board = NiBoard();
  if (cy_board_from_bios(image_, inputs, *table_, &board.base) != CyBoardStatus::Ok) [[unlikely]] return NiPmStatus::BadBoard;
  // PowerPlay header 5 and its CAC leakage table.
  if (!ni_board_from_powerplay(image_, leakage.get(), &board)) [[unlikely]] return NiPmStatus::BadBoard;
  // The VBIOS MC register table; without it the engine runs without dynamic AC timing.
  if (amd_atom::read_mc_register_table(image_, inputs.bios_scratch4, vbios_mc_.get()) != amd_atom::AtomError::None) vbios_mc_.reset();
  board.vbios_mc = vbios_mc_.get();
  board.stutter_threshold_10khz = 0;   // 15.7.2: stutter off on Cayman
  // The boot state: the default state with the FirmwareInfo boot voltages.
  if (table_->default_state >= state_count(*table_) ||
      !ni_state_from_power_state(table_->states[table_->default_state], max_vddc_, &boot_)) [[unlikely]] {
    return NiPmStatus::NoBootState;
  }
  for (uint32_t i = 0; i < boot_.count; ++i) {
    CyLevel& level = boot_.levels[i];
    if (info.boot_vddc_mv != 0 && !voltage_is_flag(info.boot_vddc_mv)) level.vddc = info.boot_vddc_mv;
    if (info.boot_vddci_mv != 0 && !voltage_is_flag(info.boot_vddci_mv)) level.vddci = info.boot_vddci_mv;
  }
  // The adjust-rule inputs.
  if (!btc_read_pm_tables(image_, *table_, max_vddc_, board.base.max_vddc, ni_dispclk_dependency(), info.legacy.default_display_clock,
                          scratch.get(), tables_.get())) [[unlikely]] {
    return NiPmStatus::BadBoard;
  }

  sram_ = UniquePointer<AmdEvergreenSmcSram>::make(allocator_, hw_.mmio, hw_.chip.smc_sram_bytes());
  if (!sram_) [[unlikely]] return NiPmStatus::NoMemory;
  smc_ = UniquePointer<AmdEvergreenSmc>::make(allocator_, hw_, *sram_);
  atom_ = UniquePointer<AmdEvergreenCypressAtom>::make(allocator_, runner_, image_, inputs.firmware_capability);
  upll_ = UniquePointer<AmdEvergreenUpll>::make(allocator_, hw_, board.base.spll_reference_10khz);
  if (!smc_ || !atom_ || !upll_) [[unlikely]] return NiPmStatus::NoMemory;
  dpm_ = UniquePointer<AmdEvergreenCaymanDpm>::make(allocator_, hw_, *smc_, *sram_, *atom_);
  if (!dpm_) [[unlikely]] return NiPmStatus::NoMemory;
  return enable_locked(firmware);
}

NiPmStatus AmdEvergreenCaymanPm::enable_locked(const AmdEvergreenFirmware& firmware) {
  dpm_->setup(*board_, upll_.get());
  dpm_status_ = dpm_->enable(firmware, boot_);
  if (dpm_status_ != NiDpmStatus::Ok) [[unlikely]] return NiPmStatus::EnableFailed;
  enabled_ = true;
  current_ = table_->default_state;
  current_levels_ = boot_;
  display_known_ = false;
  return NiPmStatus::Ok;
}

NiPmStatus AmdEvergreenCaymanPm::resume(const AmdEvergreenFirmware& firmware) {
  kernel::ScopedMutex guard(lock_);
  if (!dpm_) [[unlikely]] return NiPmStatus::NotEnabled;
  disable_locked();
  return enable_locked(firmware);
}

NiPmStatus AmdEvergreenCaymanPm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return NiPmStatus::NotEnabled;
  dpm_status_ = dpm_->late_enable();
  if (dpm_status_ != NiDpmStatus::Ok) [[unlikely]] return NiPmStatus::StateFailed;
  return NiPmStatus::Ok;
}

NiPmStatus AmdEvergreenCaymanPm::apply() {
  kernel::ScopedMutex guard(lock_);
  return apply_locked();
}

NiPmStatus AmdEvergreenCaymanPm::set_user_state(CyUserState user) {
  kernel::ScopedMutex guard(lock_);
  pick_.user = user;
  return apply_locked();
}

NiPmStatus AmdEvergreenCaymanPm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  pick_.on_ac = on_ac;
  return apply_locked();
}

NiPmStatus AmdEvergreenCaymanPm::set_uvd_active(bool active) {
  kernel::ScopedMutex guard(lock_);
  pick_.uvd_active = active;
  return apply_locked();
}

bool AmdEvergreenCaymanPm::set_tdp_adjustment(uint32_t percent) {
  kernel::ScopedMutex guard(lock_);
  if (!board_ || percent > board_->tdp_od_limit) [[unlikely]] return false;
  board_->tdp_adjustment = percent;
  board_->tdp_adjust_up = false;
  return true;
}

NiPmStatus AmdEvergreenCaymanPm::apply_locked() {
  if (!enabled_) return NiPmStatus::NotEnabled;
  pick_.active_crtcs = env_.active_crtc_mask();
  pick_.max_vddc_mv = max_vddc_;
  uint32_t index = 0;
  if (!cy_pick_state(*table_, pick_, &index, &ni_state_converts)) [[unlikely]] return NiPmStatus::NoBootState;
  NiState next = boot_;
  if (index != table_->default_state && !ni_state_from_power_state(table_->states[index], max_vddc_, &next)) [[unlikely]] {
    return NiPmStatus::NoBootState;   // cy_pick_state only returns states that convert
  }
  // 15.7.1 with the Cayman constants: the adjust rules for the displays and the power source of now.
  const BtcAdjustInput in = btc_adjust_input(*tables_, hw_.chip, board_->base, pick_, env_.vblank_time_us(), gddr5_);
  last_adjust_ = ni_adjust_state(in, &next);
  const bool state_changes = index != current_ || !same_levels(next, current_levels_);
  const bool display_changes = !display_known_ || pick_.active_crtcs != display_mask_;
  if (!state_changes && !display_changes) return NiPmStatus::Unchanged;
  if (state_changes && !env_.wait_rings_idle()) [[unlikely]] return NiPmStatus::RingsBusy;
  // The watermarks of the state about to run, then the displays, then the state.
  WatermarkClocks high, low;
  clocks_of(next, &high, &low);
  env_.dpm_bandwidth_update(high, low);
  if (display_changes) {
    dpm_status_ = dpm_->display_changed(pick_.active_crtcs);
    if (dpm_status_ != NiDpmStatus::Ok) [[unlikely]] return NiPmStatus::StateFailed;
    display_mask_ = pick_.active_crtcs;
    display_known_ = true;
  }
  if (state_changes) {
    dpm_status_ = dpm_->set_state(next);
    if (dpm_status_ != NiDpmStatus::Ok) [[unlikely]] {
      current_levels_ = dpm_->current();   // whatever the engine reached
      return NiPmStatus::StateFailed;
    }
    current_ = index;
    current_levels_ = next;
  }
  return NiPmStatus::Ok;
}

void AmdEvergreenCaymanPm::disable() {
  kernel::ScopedMutex guard(lock_);
  disable_locked();
}

void AmdEvergreenCaymanPm::disable_locked() {
  if (!enabled_) return;
  dpm_->disable();
  enabled_ = false;
  if (table_) current_ = table_->default_state;
  current_levels_ = boot_;
  display_known_ = false;
}

bool AmdEvergreenCaymanPm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

NiDpmStatus AmdEvergreenCaymanPm::dpm_status() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_status_;
}

uint32_t AmdEvergreenCaymanPm::current_state() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}

NiState AmdEvergreenCaymanPm::current_levels() const {
  kernel::ScopedMutex guard(lock_);
  return current_levels_;
}

void AmdEvergreenCaymanPm::current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) {
  kernel::ScopedMutex guard(lock_);
  uint32_t level = 0;
  if (enabled_) {
    // Registers companion (NI): TARGET_AND_CURRENT_PROFILE_INDEX.CURRENT_STATE_INDEX names the level of the state the SMC runs.
    level = ni::kTargetAndCurrentProfileIndex_CurrentStateIndex.take(hw_.mmio.read32(ni::kTargetAndCurrentProfileIndex));
    const uint32_t top = top_level(current_levels_);
    level = level < top ? level : top;
  }
  *sclk_10khz = current_levels_.levels[level].sclk_10khz;
  *mclk_10khz = current_levels_.levels[level].mclk_10khz;
}

void AmdEvergreenCaymanPm::watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const {
  kernel::ScopedMutex guard(lock_);
  clocks_of(current_levels_, high, low);
}

NiBoard AmdEvergreenCaymanPm::board() const {
  kernel::ScopedMutex guard(lock_);
  return board_ ? *board_ : NiBoard();
}

BtcPmTables AmdEvergreenCaymanPm::adjust_tables() const {
  kernel::ScopedMutex guard(lock_);
  return tables_ ? *tables_ : BtcPmTables();
}

BtcAdjustResult AmdEvergreenCaymanPm::last_adjust() const {
  kernel::ScopedMutex guard(lock_);
  return last_adjust_;
}

uint16_t AmdEvergreenCaymanPm::max_vddc() const {
  kernel::ScopedMutex guard(lock_);
  return max_vddc_;
}

}  // namespace hardware::amd_evergreen
