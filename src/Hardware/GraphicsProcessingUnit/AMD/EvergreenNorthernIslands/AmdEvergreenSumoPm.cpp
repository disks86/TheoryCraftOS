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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSumoPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace sumo = reg::sumo;

constexpr uint8_t kSystemInfoCrev = 6;
constexpr uint8_t kDefaultHysteresis = 5;
constexpr uint32_t kMaxClock = 0xFFFFFF;

uint32_t popcount(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

uint32_t state_count(const PowerStateTable& table) { return table.count < power_state::kMaxStates ? table.count : power_state::kMaxStates; }

void class_order(CyUserState user, uint8_t out[3]) {
  constexpr uint8_t b = power_state::kClassUiBattery, m = power_state::kClassUiBalanced, p = power_state::kClassUiPerformance;
  switch (user) {
    case CyUserState::Battery: out[0] = b, out[1] = m, out[2] = p; return;
    case CyUserState::Performance: out[0] = p, out[1] = m, out[2] = b; return;
    case CyUserState::Balanced: break;
  }
  out[0] = m, out[1] = p, out[2] = b;
}

bool usable(const PowerStateTable& table, uint32_t i, const CyPickInput& in) {
  const PowerState& s = table.states[i];
  if (s.single_display_only && popcount(in.active_crtcs) > 1) return false;
  if (!in.on_ac && (s.caps & power_state::kCapsDisallowOnDc) != 0) return false;
  SumoRequest request;
  return sumo_request_from_power_state(s, &request);
}

}  // namespace

const char* sumo_pm_status_name(SumoPmStatus status) {
  switch (status) {
    case SumoPmStatus::Ok: return "ok";
    case SumoPmStatus::NotSumo: return "not a Sumo DPM chip";
    case SumoPmStatus::NoImage: return "the BIOS image does not open";
    case SumoPmStatus::NoSystemInfo: return "no IntegratedSystemInfo";
    case SumoPmStatus::BadSystemInfo: return "unusable IntegratedSystemInfo";
    case SumoPmStatus::NoBootState: return "no usable state";
    case SumoPmStatus::NoMemory: return "out of memory";
    case SumoPmStatus::SetupFailed: return "DPM set-up failed";
    case SumoPmStatus::EnableFailed: return "DPM enable failed";
    case SumoPmStatus::NotEnabled: return "DPM is not enabled";
    case SumoPmStatus::RingsBusy: return "the rings did not go idle";
    case SumoPmStatus::StateFailed: return "the state change failed";
    case SumoPmStatus::Unchanged: return "unchanged";
  }
  return "?";
}

SumoPmStatus sumo_config_from_info(const amd_atom::AtomLegacyIntegratedInfo& info, Family family, uint32_t hw_rev, uint32_t xclk_10khz,
                                   SumoDpmConfig* out) {
  if (family != Family::Palm && family != Family::Sumo && family != Family::Sumo2) [[unlikely]] return SumoPmStatus::NotSumo;
  if (info.crev != kSystemInfoCrev) [[unlikely]] return SumoPmStatus::BadSystemInfo;
  SumoDpmConfig c = sumo_default_config(family, hw_rev);
  c.xclk_10khz = xclk_10khz;
  const amd_atom::AtomFusionInfo& f = info.fusion;
  c.boot.sclk_10khz = info.boot_engine_clock_10khz;
  if (c.boot.sclk_10khz == 0 || c.boot.sclk_10khz > kMaxClock || info.boot_nb_voltage > 3 || xclk_10khz == 0) [[unlikely]] {
    return SumoPmStatus::BadSystemInfo;
  }
  c.boot.vddc_index = static_cast<uint8_t>(info.boot_nb_voltage);
  c.boot.allow_gnb_slow = true;
  c.min_sclk_10khz = f.min_engine_clock_10khz;
  const uint32_t htc = f.htc_tmp_limit == 0 ? sumo_dpm::kDefaultHtc : f.htc_tmp_limit;
  const uint32_t hysteresis = f.htc_hyst_limit == 0 ? kDefaultHysteresis : f.htc_hyst_limit;
  // GNB_TT is 8 bits and holds HTC + 49: a larger limit would wrap to a temperature far below the real one (always throttling).
  if (htc <= hysteresis || htc + sumo_dpm::kThermalOffset > 0xFF) [[unlikely]] return SumoPmStatus::BadSystemInfo;
  c.htc_celsius = htc;
  // The valid engine clocks: the entries that rise above the one before.
  uint32_t previous = 0;
  const uint32_t n = f.available_sclk_count < amd_atom::kAvailableSclkLevels ? f.available_sclk_count : amd_atom::kAvailableSclkLevels;
  for (uint32_t i = 0; i < n && c.valid_sclk_count < sumo_dpm::kLevels; ++i) {
    const uint32_t clock = f.available_sclk[i].sclk_10khz;
    if (clock > previous) {
      c.valid_sclk_10khz[c.valid_sclk_count++] = clock;
      previous = clock;
    }
  }
  c.boost.enabled = f.enable_boost != 0;
  c.boost.sclk_10khz = f.boost_engine_clock_10khz;
  c.boost.vid_2bit = f.boost_vid_2bit;
  c.boost.tdp_limit_boost = f.sclk_dpm_tdp_limit_boost;
  c.boost.tdp_limit_pg = f.sclk_dpm_tdp_limit_pg;
  c.boost.gnb_tdp_limit = f.gnb_tdp_limit;
  c.boost.boost_margin = f.sclk_dpm_boost_margin;
  c.boost.throttle_margin = f.sclk_dpm_throttle_margin;
  if (c.boost.enabled && (c.boost.sclk_10khz == 0 || c.boost.sclk_10khz > kMaxClock || c.boost.vid_2bit > 3 ||
                          c.boost.tdp_limit_boost > 0xFFF)) [[unlikely]] {
    return SumoPmStatus::BadSystemInfo;
  }
  *out = c;
  return SumoPmStatus::Ok;
}

bool sumo_request_from_power_state(const PowerState& state, SumoRequest* out) {
  if (state.mode_count == 0 || state.mode_count > sumo_dpm::kLevels) return false;
  SumoRequest r;
  r.count = state.mode_count;
  for (uint32_t i = 0; i < r.count; ++i) {
    const PowerClockMode& m = state.modes[i];
    if (m.sclk_10khz == 0 || m.sclk_10khz > kMaxClock || m.vddc_index > 3 || m.tdp_limit > 0xFFF) return false;
    r.levels[i].sclk_10khz = m.sclk_10khz;
    r.levels[i].vddc_index = m.vddc_index;
    r.levels[i].tdp_limit = m.tdp_limit;
    r.levels[i].ds_divider = sumo_dpm::kDefaultDsDivider;
    r.levels[i].ss_divider = sumo_dpm::kDefaultSsDivider;
  }
  r.classification = state.classification;
  r.classification2 = state.classification2;
  r.vclk_10khz = state.vclk_10khz;
  r.dclk_10khz = state.dclk_10khz;
  *out = r;
  return true;
}

bool sumo_pick_state(const PowerStateTable& table, const CyPickInput& in, uint32_t* index) {
  const uint32_t count = state_count(table);
  if (in.uvd_active) {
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
  constexpr uint16_t kSpecial = power_state::kClassAcpi | power_state::kClassThermal | power_state::kClassUvd | power_state::kClassHd |
                                power_state::kClassSd | power_state::kClassHd2;
  for (const uint8_t c : order) {
    for (uint32_t i = 0; i < count; ++i) {
      const PowerState& s = table.states[i];
      if ((s.classification & power_state::kClassUiMask) != c || (s.classification & kSpecial) != 0) continue;
      if (usable(table, i, in)) {
        *index = i;
        return true;
      }
    }
  }
  SumoRequest request;
  if (table.default_state < count && sumo_request_from_power_state(table.states[table.default_state], &request)) {
    *index = table.default_state;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------------------

AmdEvergreenSumoPm::AmdEvergreenSumoPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll,
                                       IAmdEvergreenCypressPmEnvironment& env)
    : allocator_(allocator), hw_(hw), pll_(pll), env_(env) {}

AmdEvergreenSumoPm::~AmdEvergreenSumoPm() = default;

SumoPmStatus AmdEvergreenSumoPm::init(ConstByteView bios, const PowerStateTable& table, uint32_t xclk_10khz) {
  kernel::ScopedMutex guard(lock_);
  if (!hw_.chip.fusion()) [[unlikely]] return SumoPmStatus::NotSumo;
  amd_atom::AmdAtomImage image;
  if (image.open(bios) != amd_atom::AtomError::None) [[unlikely]] return SumoPmStatus::NoImage;
  // The table is large (the external display block, the redriver registers): it goes on the heap, not the kernel stack.
  UniquePointer<amd_atom::AtomLegacyIntegratedInfo> info = UniquePointer<amd_atom::AtomLegacyIntegratedInfo>::make(allocator_);
  if (!info) [[unlikely]] return SumoPmStatus::NoMemory;
  if (amd_atom::read_legacy_integrated_info(image, info.get()) != amd_atom::AtomError::None) [[unlikely]] return SumoPmStatus::NoSystemInfo;
  const uint32_t hw_rev = sumo::kHwRev_AtiRevId.take(hw_.mmio.read32(sumo::kHwRev));
  SumoDpmConfig config;
  const SumoPmStatus status = sumo_config_from_info(*info, hw_.chip.family(), hw_rev, xclk_10khz, &config);
  if (status != SumoPmStatus::Ok) [[unlikely]] return status;
  table_ = UniquePointer<PowerStateTable>::make(allocator_);
  if (!table_) [[unlikely]] return SumoPmStatus::NoMemory;
  *table_ = table;
  uint32_t index = 0;
  if (!sumo_pick_state(*table_, pick_, &index)) [[unlikely]] return SumoPmStatus::NoBootState;
  uvd_clocks_ = UniquePointer<AmdEvergreenIgpUvdClocks>::make(allocator_, hw_, pll_);
  if (!uvd_clocks_) [[unlikely]] return SumoPmStatus::NoMemory;
  dpm_ = UniquePointer<AmdEvergreenSumoDpm>::make(allocator_, hw_, pll_, *uvd_clocks_);
  if (!dpm_) [[unlikely]] return SumoPmStatus::NoMemory;
  config_ = config;
  return enable_locked();
}

SumoPmStatus AmdEvergreenSumoPm::enable_locked() {
  dpm_status_ = dpm_->setup(config_);
  if (dpm_status_ != SumoDpmStatus::Ok) [[unlikely]] return SumoPmStatus::SetupFailed;
  dpm_status_ = dpm_->enable();
  if (dpm_status_ == SumoDpmStatus::AlreadyEnabled || dpm_status_ == SumoDpmStatus::NoDivider) [[unlikely]] {
    return SumoPmStatus::EnableFailed;
  }
  if (dpm_status_ != SumoDpmStatus::Ok) [[unlikely]] {
    // DPM started but a wait or the boost timer did not complete: stop it again, the profile method takes over.
    (void)dpm_->disable();
    return SumoPmStatus::EnableFailed;
  }
  enabled_ = true;
  current_known_ = false;
  return SumoPmStatus::Ok;
}

SumoPmStatus AmdEvergreenSumoPm::resume() {
  kernel::ScopedMutex guard(lock_);
  if (!dpm_) [[unlikely]] return SumoPmStatus::NotEnabled;
  if (enabled_) {
    (void)dpm_->disable();
    enabled_ = false;
  }
  return enable_locked();
}

SumoPmStatus AmdEvergreenSumoPm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return SumoPmStatus::NotEnabled;
  dpm_status_ = dpm_->late_enable();
  const SumoDpmStatus range = dpm_->set_thermal_range(0, 255 * 1000);
  if (dpm_status_ != SumoDpmStatus::Ok) [[unlikely]] return SumoPmStatus::StateFailed;
  if (range != SumoDpmStatus::Ok) [[unlikely]] {
    dpm_status_ = range;
    return SumoPmStatus::StateFailed;
  }
  return SumoPmStatus::Ok;
}

SumoPmStatus AmdEvergreenSumoPm::apply() {
  kernel::ScopedMutex guard(lock_);
  return apply_locked();
}

SumoPmStatus AmdEvergreenSumoPm::set_user_state(CyUserState user) {
  kernel::ScopedMutex guard(lock_);
  pick_.user = user;
  return apply_locked();
}

SumoPmStatus AmdEvergreenSumoPm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  pick_.on_ac = on_ac;
  return apply_locked();
}

SumoPmStatus AmdEvergreenSumoPm::set_uvd_active(bool active) {
  kernel::ScopedMutex guard(lock_);
  pick_.uvd_active = active;
  return apply_locked();
}

SumoPmStatus AmdEvergreenSumoPm::apply_locked() {
  if (!enabled_) return SumoPmStatus::NotEnabled;
  pick_.active_crtcs = env_.active_crtc_mask();
  uint32_t index = 0;
  if (!sumo_pick_state(*table_, pick_, &index)) [[unlikely]] return SumoPmStatus::NoBootState;
  if (current_known_ && index == current_) return SumoPmStatus::Unchanged;
  SumoRequest request;
  if (!sumo_request_from_power_state(table_->states[index], &request)) [[unlikely]] return SumoPmStatus::NoBootState;
  const SumoState running = dpm_->current();
  SumoState next;
  if (sumo_adjust_state(config_, request, &running, &next) != SumoAdjustStatus::Ok) [[unlikely]] return SumoPmStatus::NoBootState;
  if (!env_.wait_rings_idle()) [[unlikely]] return SumoPmStatus::RingsBusy;
  // The watermarks of the state about to run (the IGP's memory clock does not change).
  WatermarkClocks high, low;
  high.sclk_khz = next.levels[next.count - 1].sclk_10khz * 10;
  low.sclk_khz = next.levels[0].sclk_10khz * 10;
  high.mclk_khz = low.mclk_khz = table_->default_mclk_10khz * 10;
  env_.dpm_bandwidth_update(high, low);
  dpm_status_ = dpm_->set_state(next);
  // A refusal (no divider, bad levels) changed nothing; after any other answer the engine runs the new levels (set_state programs them
  // before it reports a wait that ran out or UVD clocks that did not take).
  const bool refused = dpm_status_ == SumoDpmStatus::NoDivider || dpm_status_ == SumoDpmStatus::BadLevels ||
                       dpm_status_ == SumoDpmStatus::NotEnabled;
  if (!refused) {
    current_ = index;
    current_known_ = true;
  }
  if (dpm_status_ != SumoDpmStatus::Ok) [[unlikely]] return SumoPmStatus::StateFailed;
  return SumoPmStatus::Ok;
}

void AmdEvergreenSumoPm::disable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) return;
  (void)dpm_->disable();   // a level-0 wait that ran out still leaves DPM stopped
  enabled_ = false;
  current_known_ = false;
}

bool AmdEvergreenSumoPm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

SumoDpmStatus AmdEvergreenSumoPm::dpm_status() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_status_;
}

uint32_t AmdEvergreenSumoPm::current_state() const {
  kernel::ScopedMutex guard(lock_);
  return current_known_ ? current_ : (table_ ? table_->default_state : 0);
}

SumoState AmdEvergreenSumoPm::current_levels() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_ ? dpm_->current() : SumoState();
}

uint32_t AmdEvergreenSumoPm::current_sclk() {
  kernel::ScopedMutex guard(lock_);
  if (!dpm_) return 0;
  if (!enabled_) return config_.boot.sclk_10khz;
  return dpm_->current_sclk();
}

void AmdEvergreenSumoPm::watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const {
  kernel::ScopedMutex guard(lock_);
  const SumoState s = dpm_ ? dpm_->current() : SumoState();
  const uint32_t mclk = table_ ? table_->default_mclk_10khz * 10 : 0;
  high->sclk_khz = s.count ? s.levels[s.count - 1].sclk_10khz * 10 : 0;
  low->sclk_khz = s.count ? s.levels[0].sclk_10khz * 10 : 0;
  high->mclk_khz = low->mclk_khz = mclk;
}

SumoDpmConfig AmdEvergreenSumoPm::config() const {
  kernel::ScopedMutex guard(lock_);
  return config_;
}

}  // namespace hardware::amd_evergreen
