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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace tn = reg::tn;

constexpr uint8_t kSystemInfoCrev = 7;
constexpr uint32_t kMaxClock = 0xFFFFFF;
constexpr uint8_t kMaxVoltageIndex = 3;
constexpr uint32_t kDefaultDispclk = 60000;   // 10 kHz: the DCE6 default display clock when FirmwareInfo gives none

uint32_t popcount(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

}  // namespace

const char* tn_pm_status_name(TnPmStatus status) {
  switch (status) {
    case TnPmStatus::Ok: return "ok";
    case TnPmStatus::NotTrinity: return "not a Trinity chip";
    case TnPmStatus::NoImage: return "the BIOS image does not open";
    case TnPmStatus::NoSystemInfo: return "no IntegratedSystemInfo";
    case TnPmStatus::BadSystemInfo: return "unusable IntegratedSystemInfo";
    case TnPmStatus::NoBootState: return "no usable state";
    case TnPmStatus::NoMemory: return "out of memory";
    case TnPmStatus::SetupFailed: return "DPM set-up failed";
    case TnPmStatus::EnableFailed: return "DPM enable failed";
    case TnPmStatus::NotEnabled: return "DPM is not enabled";
    case TnPmStatus::RingsBusy: return "the rings did not go idle";
    case TnPmStatus::StateFailed: return "the state change failed";
    case TnPmStatus::Unchanged: return "unchanged";
    case TnPmStatus::NoVce: return "no VCE state";
    case TnPmStatus::VceClocksFailed: return "the VCE clocks could not be set";
  }
  return "?";
}

TnPmStatus tn_board_from_info(const amd_atom::AtomLegacyIntegratedInfo& info, Family family, uint32_t hw_rev, uint32_t xclk_10khz,
                              uint16_t subsystem_vendor, TnBoardFacts* out) {
  if (family != Family::Aruba) [[unlikely]] return TnPmStatus::NotTrinity;
  if (info.crev != kSystemInfoCrev || xclk_10khz == 0) [[unlikely]] return TnPmStatus::BadSystemInfo;
  const amd_atom::AtomFusionInfo& f = info.fusion;
  TnBoardFacts b;
  TnAdjustInput& a = b.adjust;
  TnDpmConfig& c = b.dpm;
  const uint32_t n = f.available_sclk_count < amd_atom::kAvailableSclkLevels ? f.available_sclk_count : amd_atom::kAvailableSclkLevels;
  a.vids = tn_vid_mapping(ArrayView<const amd_atom::AtomAvailableSclk>(f.available_sclk, n));
  // The valid engine clocks: the entries that rise above the one before.
  uint32_t previous = 0;
  for (uint32_t i = 0; i < n && a.valid_sclk_count < tn_dpm::kStateLevels; ++i) {
    const uint32_t clock = f.available_sclk[i].sclk_10khz;
    if (clock > previous) {
      a.valid_sclk_10khz[a.valid_sclk_count++] = clock;
      previous = clock;
    }
  }
  a.min_sclk_10khz = f.min_engine_clock_10khz;
  a.deep_sleep = true;
  a.uvd_dpm = true;
  tn_uvd_clock_table(f.dpm_vclk_fid, f.dpm_dclk_fid, info.dentist_vco_freq, a.uvd_table);
  a.nb_dpm_enable = f.nb_dpm_enable != 0;   // the NB P-state policy is on
  a.uma_channels = info.uma_channel_number;
  // The boot level: no sleep dividers, GNB slow allowed.
  if (info.boot_engine_clock_10khz == 0 || info.boot_engine_clock_10khz > kMaxClock || info.boot_nb_voltage > kMaxVoltageIndex) [[unlikely]] {
    return TnPmStatus::BadSystemInfo;
  }
  c.boot.sclk_10khz = info.boot_engine_clock_10khz;
  if (!tn_vid_7bit(a.vids, static_cast<uint8_t>(info.boot_nb_voltage), &c.boot.vid)) [[unlikely]] return TnPmStatus::BadSystemInfo;
  c.boot.ds_divider = c.boot.ss_divider = 0;
  c.boot.gnb_slow = true;
  c.boot.force_nbps1 = false;
  c.boot.display_wm = c.boot.vce_wm = 0;
  const uint32_t htc = f.htc_tmp_limit == 0 ? tn_dpm::kDefaultHtc : f.htc_tmp_limit;
  const uint32_t hysteresis = f.htc_hyst_limit == 0 ? tn_dpm::kDefaultHysteresis : f.htc_hyst_limit;
  // LT = (HTC + 49 - hysteresis) x 8 would run below the high threshold's meaning (or wrap) for a hysteresis at or above the limit.
  if (htc <= hysteresis) [[unlikely]] return TnPmStatus::BadSystemInfo;
  c.xclk_10khz = xclk_10khz;
  c.auto_thermal_throttle = true;
  c.htc_celsius = htc;
  c.htc_hysteresis = hysteresis;
  c.bapm = subsystem_vendor == tn_dpm::kBapmVendor;
  c.uvd_dpm = a.uvd_dpm;
  c.nb_dpm_enable = a.nb_dpm_enable;
  c.hw_rev = hw_rev;
  *out = b;
  return TnPmStatus::Ok;
}

bool tn_request_from_power_state(const PowerState& state, TnRequest* out) {
  if (state.mode_count == 0 || state.mode_count > tn_dpm::kStateLevels) return false;
  TnRequest r;
  r.count = state.mode_count;
  for (uint32_t i = 0; i < r.count; ++i) {
    const PowerClockMode& m = state.modes[i];
    if (m.sclk_10khz == 0 || m.sclk_10khz > kMaxClock || m.vddc_index > kMaxVoltageIndex) return false;
    r.levels[i].sclk_10khz = m.sclk_10khz;
    r.levels[i].vddc_index = m.vddc_index;
  }
  r.classification = state.classification;
  r.classification2 = state.classification2;
  r.vclk_10khz = state.vclk_10khz;
  r.dclk_10khz = state.dclk_10khz;
  *out = r;
  return true;
}

bool tn_state_converts(const PowerState& state, uint16_t) {
  TnRequest request;
  return tn_request_from_power_state(state, &request);
}

uint16_t tn_vce_voltage(const amd_atom::AtomPplibVceTable& vce, uint32_t evclk_10khz, uint32_t ecclk_10khz) {
  if ((evclk_10khz == 0 && ecclk_10khz == 0) || vce.limit_count == 0) return 0;
  for (uint32_t i = 0; i < vce.limit_count; ++i) {
    const amd_atom::AtomPplibVceTable::Limit& l = vce.limits[i];
    if (evclk_10khz <= l.evclk_10khz && ecclk_10khz <= l.ecclk_10khz) return l.voltage;
  }
  return vce.limits[vce.limit_count - 1].voltage;
}

bool tn_vce_level(const amd_atom::AtomPplibVceTable& vce, const amd_atom::AmdAtomPowerPlay& powerplay, TnVceLevel* out) {
  if (vce.state_count == 0) return false;
  const amd_atom::AtomPplibVceTable::State& state = vce.states[0];
  constexpr uint8_t kClockIndexMask = 0x3F;   // bits 7:6 are the state's P-state
  amd_atom::AtomPplibClockInfo clock;
  if (powerplay.clock_info(state.clock_info_index & kClockIndexMask, amd_atom::AtomPplibClockKind::Sumo, &clock) !=
      amd_atom::AtomError::None) [[unlikely]] {
    return false;
  }
  if (clock.sclk_10khz == 0 || clock.sclk_10khz > kMaxClock) [[unlikely]] return false;
  const uint16_t voltage = tn_vce_voltage(vce, state.evclk_10khz, state.ecclk_10khz);
  if (voltage > kMaxVoltageIndex) [[unlikely]] return false;
  TnVceLevel l;
  l.sclk_10khz = clock.sclk_10khz;
  l.evclk_10khz = state.evclk_10khz;
  l.ecclk_10khz = state.ecclk_10khz;
  l.vddc_index = static_cast<uint8_t>(voltage);
  *out = l;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------

AmdEvergreenTrinityPm::AmdEvergreenTrinityPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll,
                                             IAmdEvergreenCypressPmEnvironment& env)
    : allocator_(allocator), hw_(hw), pll_(pll), env_(env) {}

AmdEvergreenTrinityPm::~AmdEvergreenTrinityPm() = default;

TnPmStatus AmdEvergreenTrinityPm::init(ConstByteView bios, const PowerStateTable& table, uint32_t xclk_10khz, uint16_t subsystem_vendor) {
  kernel::ScopedMutex guard(lock_);
  if (!hw_.chip.is(Family::Aruba)) [[unlikely]] return TnPmStatus::NotTrinity;
  amd_atom::AmdAtomImage image;
  if (image.open(bios) != amd_atom::AtomError::None) [[unlikely]] return TnPmStatus::NoImage;
  // The table is large (the external display block): it goes on the heap, not the kernel stack.
  UniquePointer<amd_atom::AtomLegacyIntegratedInfo> info = UniquePointer<amd_atom::AtomLegacyIntegratedInfo>::make(allocator_);
  if (!info) [[unlikely]] return TnPmStatus::NoMemory;
  if (amd_atom::read_legacy_integrated_info(image, info.get()) != amd_atom::AtomError::None) [[unlikely]] return TnPmStatus::NoSystemInfo;
  amd_atom::AtomFirmwareInfo firmware;
  uint32_t dispclk = 0;
  if (amd_atom::read_firmware_info(image, &firmware) == amd_atom::AtomError::None && !firmware.atomfirmware) {
    dispclk = firmware.legacy.default_display_clock;
  }
  dispclk_10khz_ = dispclk != 0 ? dispclk : kDefaultDispclk;
  const uint32_t hw_rev = tn::kHwRev_AtiRevId.take(hw_.mmio.read32(tn::kHwRev));
  TnBoardFacts board;
  const TnPmStatus status = tn_board_from_info(*info, hw_.chip.family(), hw_rev, xclk_10khz, subsystem_vendor, &board);
  if (status != TnPmStatus::Ok) [[unlikely]] return status;
  table_ = UniquePointer<PowerStateTable>::make(allocator_);
  if (!table_) [[unlikely]] return TnPmStatus::NoMemory;
  *table_ = table;
  uint32_t index = 0;
  if (!cy_pick_state(*table_, pick_, &index, tn_state_converts)) [[unlikely]] return TnPmStatus::NoBootState;
  uvd_clocks_ = UniquePointer<AmdEvergreenIgpUvdClocks>::make(allocator_, hw_, pll_);
  if (!uvd_clocks_) [[unlikely]] return TnPmStatus::NoMemory;
  dpm_ = UniquePointer<AmdEvergreenTrinityDpm>::make(allocator_, hw_, pll_, *uvd_clocks_);
  if (!dpm_) [[unlikely]] return TnPmStatus::NoMemory;
  // The VCE state, when the extended PowerPlay header has a VCE table (several KB: on the heap).
  vce_available_ = false;
  amd_atom::AmdAtomPowerPlay powerplay;
  if (powerplay.open(image) == amd_atom::AtomError::None) {
    UniquePointer<amd_atom::AtomPplibVceTable> vce = UniquePointer<amd_atom::AtomPplibVceTable>::make(allocator_);
    if (!vce) [[unlikely]] return TnPmStatus::NoMemory;
    if (powerplay.vce_table(vce.get()) == amd_atom::AtomError::None) vce_available_ = tn_vce_level(*vce, powerplay, &vce_level_);
  }
  board_ = board;
  return enable_locked();
}

TnPmStatus AmdEvergreenTrinityPm::enable_locked() {
  dpm_status_ = dpm_->setup(board_.dpm);
  if (dpm_status_ != TnDpmStatus::Ok) [[unlikely]] return TnPmStatus::SetupFailed;
  dpm_status_ = dpm_->enable();
  if (dpm_status_ == TnDpmStatus::AlreadyEnabled || dpm_status_ == TnDpmStatus::NoDivider || dpm_status_ == TnDpmStatus::BadLevels ||
      dpm_status_ == TnDpmStatus::MutexTimeout || dpm_status_ == TnDpmStatus::NotSetUp ||
      dpm_status_ == TnDpmStatus::NoInterval) [[unlikely]] {
    // Refused before DPM was touched: nothing to stop.
    return TnPmStatus::EnableFailed;
  }
  if (dpm_status_ != TnDpmStatus::Ok) [[unlikely]] {
    // DPM started but did not come up or a message failed: stop it again, the profile method takes
    // over.
    (void)dpm_->disable();
    return TnPmStatus::EnableFailed;
  }
  enabled_ = true;
  current_known_ = false;
  display_known_ = false;
  vce_applied_ = false;   // the boot level carries no VCE floors
  return TnPmStatus::Ok;
}

TnPmStatus AmdEvergreenTrinityPm::resume() {
  kernel::ScopedMutex guard(lock_);
  if (!dpm_) [[unlikely]] return TnPmStatus::NotEnabled;
  if (enabled_) {
    (void)dpm_->disable();
    enabled_ = false;
  }
  return enable_locked();
}

TnPmStatus AmdEvergreenTrinityPm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnPmStatus::NotEnabled;
  dpm_status_ = dpm_->late_enable();
  if (dpm_status_ != TnDpmStatus::Ok) [[unlikely]] return TnPmStatus::StateFailed;
  return TnPmStatus::Ok;
}

TnPmStatus AmdEvergreenTrinityPm::apply() {
  kernel::ScopedMutex guard(lock_);
  return apply_locked();
}

TnPmStatus AmdEvergreenTrinityPm::set_user_state(CyUserState user) {
  kernel::ScopedMutex guard(lock_);
  pick_.user = user;
  return apply_locked();
}

TnPmStatus AmdEvergreenTrinityPm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  pick_.on_ac = on_ac;
  if (enabled_) {
    dpm_status_ = dpm_->set_power_source(on_ac);
    if (dpm_status_ != TnDpmStatus::Ok) [[unlikely]] return TnPmStatus::StateFailed;
  }
  return apply_locked();
}

TnPmStatus AmdEvergreenTrinityPm::set_uvd_active(bool active) {
  kernel::ScopedMutex guard(lock_);
  pick_.uvd_active = active;
  return apply_locked();
}

TnPmStatus AmdEvergreenTrinityPm::set_vce_active(bool active) {
  kernel::ScopedMutex guard(lock_);
  if (active && (!vce_available_ || vce_control_ == nullptr)) [[unlikely]] return TnPmStatus::NoVce;
  vce_active_ = active;
  return apply_locked();
}

void AmdEvergreenTrinityPm::attach_vce(IAmdEvergreenVceClockControl* control) {
  kernel::ScopedMutex guard(lock_);
  vce_control_ = control;
  if (control == nullptr) {
    vce_active_ = false;
    vce_evclk_ = vce_ecclk_ = 0;
  }
}

bool AmdEvergreenTrinityPm::vce_available() const {
  kernel::ScopedMutex guard(lock_);
  return vce_available_;
}

TnVceLevel AmdEvergreenTrinityPm::vce_level() const {
  kernel::ScopedMutex guard(lock_);
  return vce_level_;
}

TnPmStatus AmdEvergreenTrinityPm::force_level(TnForcedLevel level) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnPmStatus::NotEnabled;
  dpm_status_ = dpm_->force_level(level);
  return dpm_status_ == TnDpmStatus::Ok ? TnPmStatus::Ok : TnPmStatus::StateFailed;
}

void AmdEvergreenTrinityPm::display_changed() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) return;
  display_locked(env_.active_crtc_mask());
}

void AmdEvergreenTrinityPm::display_locked(uint32_t active_crtcs) {
  dpm_->update_dc_cac(dispclk_10khz_, popcount(active_crtcs));
  display_mask_ = active_crtcs;
  display_known_ = true;
}

TnPmStatus AmdEvergreenTrinityPm::apply_locked() {
  if (!enabled_) return TnPmStatus::NotEnabled;
  pick_.active_crtcs = env_.active_crtc_mask();
  uint32_t index = 0;
  if (!cy_pick_state(*table_, pick_, &index, tn_state_converts)) [[unlikely]] return TnPmStatus::NoBootState;
  if (!display_known_ || pick_.active_crtcs != display_mask_) display_locked(pick_.active_crtcs);
  // The same state is applied again when VCE started or stopped, or when the VCE clocks it wants were not set.
  const uint32_t want_evclk = vce_active_ ? vce_level_.evclk_10khz : 0, want_ecclk = vce_active_ ? vce_level_.ecclk_10khz : 0;
  const bool vce_pending = vce_control_ != nullptr && (want_evclk != vce_evclk_ || want_ecclk != vce_ecclk_);
  if (current_known_ && index == current_ && vce_active_ == vce_applied_ && !vce_pending) return TnPmStatus::Unchanged;
  TnRequest request;
  if (!tn_request_from_power_state(table_->states[index], &request)) [[unlikely]] return TnPmStatus::NoBootState;
  const TnState running = dpm_->current();
  TnAdjustInput input = board_.adjust;
  input.active_displays = popcount(pick_.active_crtcs);
  if (vce_active_) {
    input.vce_active = true;
    input.vce_sclk_10khz = vce_level_.sclk_10khz;
    input.vce_vddc_index = vce_level_.vddc_index;
    input.evclk_10khz = vce_level_.evclk_10khz;
    input.ecclk_10khz = vce_level_.ecclk_10khz;
  }
  TnState next;
  if (tn_adjust_state(input, request, &running, board_.dpm.boot, &next) != TnAdjustStatus::Ok) [[unlikely]] return TnPmStatus::NoBootState;
  if (!env_.wait_rings_idle()) [[unlikely]] return TnPmStatus::RingsBusy;
  // The watermarks of the state about to run (the IGP's memory clock does not change).
  WatermarkClocks high, low;
  high.sclk_khz = next.levels[next.count - 1].sclk_10khz * 10;
  low.sclk_khz = next.levels[0].sclk_10khz * 10;
  high.mclk_khz = low.mclk_khz = table_->default_mclk_10khz * 10;
  env_.dpm_bandwidth_update(high, low);
  dpm_status_ = dpm_->set_state(next, pick_.on_ac);
  // A refusal (no divider, bad levels, the SMU mutex) changed nothing; after any other answer the engine runs the new levels.
  const bool refused = dpm_status_ == TnDpmStatus::NoDivider || dpm_status_ == TnDpmStatus::BadLevels ||
                       dpm_status_ == TnDpmStatus::NotEnabled || dpm_status_ == TnDpmStatus::MutexTimeout;
  if (refused) [[unlikely]] return TnPmStatus::StateFailed;
  current_ = index;
  current_known_ = true;
  vce_applied_ = vce_active_;
  // The VCE clocks follow the engine change: gating off while VCE encodes, on when it goes idle.
  bool vce_ok = true;
  if (vce_control_ != nullptr && (next.evclk_10khz != vce_evclk_ || next.ecclk_10khz != vce_ecclk_)) {
    vce_control_->vce_mgcg(next.evclk_10khz == 0 && next.ecclk_10khz == 0);
    vce_ok = vce_control_->vce_clocks(next.evclk_10khz, next.ecclk_10khz);
    if (vce_ok) {   // a failure is tried again at the next change
      vce_evclk_ = next.evclk_10khz;
      vce_ecclk_ = next.ecclk_10khz;
    }
  }
  if (dpm_status_ != TnDpmStatus::Ok) [[unlikely]] return TnPmStatus::StateFailed;
  if (!vce_ok) [[unlikely]] return TnPmStatus::VceClocksFailed;
  return TnPmStatus::Ok;
}

void AmdEvergreenTrinityPm::disable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) return;
  (void)dpm_->disable();   // a level-0 wait that ran out still leaves DPM stopped
  enabled_ = false;
  current_known_ = false;
}

bool AmdEvergreenTrinityPm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

TnDpmStatus AmdEvergreenTrinityPm::dpm_status() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_status_;
}

uint32_t AmdEvergreenTrinityPm::current_state() const {
  kernel::ScopedMutex guard(lock_);
  return current_known_ ? current_ : (table_ ? table_->default_state : 0);
}

TnState AmdEvergreenTrinityPm::current_levels() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_ ? dpm_->current() : TnState();
}

uint32_t AmdEvergreenTrinityPm::current_sclk() {
  kernel::ScopedMutex guard(lock_);
  if (!dpm_) return 0;
  if (!enabled_) return board_.dpm.boot.sclk_10khz;
  return dpm_->current_sclk();
}

void AmdEvergreenTrinityPm::watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const {
  kernel::ScopedMutex guard(lock_);
  const TnState s = dpm_ ? dpm_->current() : TnState();
  const uint32_t mclk = table_ ? table_->default_mclk_10khz * 10 : 0;
  high->sclk_khz = s.count ? s.levels[s.count - 1].sclk_10khz * 10 : 0;
  low->sclk_khz = s.count ? s.levels[0].sclk_10khz * 10 : 0;
  high->mclk_khz = low->mclk_khz = mclk;
}

TnBoardFacts AmdEvergreenTrinityPm::board() const {
  kernel::ScopedMutex guard(lock_);
  return board_;
}

}  // namespace hardware::amd_evergreen
