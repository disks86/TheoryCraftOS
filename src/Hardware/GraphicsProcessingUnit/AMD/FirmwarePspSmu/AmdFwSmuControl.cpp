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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"

namespace hardware::amd_fw {

using swsmu::Backend;
using swsmu::Clock;
using swsmu::Feature;
using swsmu::Message;

namespace {

constexpr uint32_t kMhzLimit = 0xFFFE;          // 0xFFFF is "automatic" for the soft maximum
constexpr uint32_t kSoftMaxAutomatic = 0xFFFF;
constexpr uint32_t kLevelCountQuery = 0xFF;
constexpr uint32_t kFineGrainedBit = 0x80000000u;

constexpr uint32_t index_of(auto e) { return static_cast<uint32_t>(e); }

// The deep-sleep features 14.0.2 toggles around the compute profile (status file: taken from the reference driver).
constexpr Feature kDeepSleepFeatures[] = {Feature::DsGfxclk, Feature::DsUclk, Feature::DsFclk, Feature::DsSocclk,
                                          Feature::DsLclk,   Feature::DsVcn,  Feature::DsMp0clk, Feature::DsMp1clk};

}  // namespace

AmdFwSmuControl::AmdFwSmuControl(SwsmuMailbox& mailbox, IpVersion mp1, Backend backend)
    : mailbox_(mailbox), map_(mailbox.map()), mp1_(mp1), backend_(backend) {}

bool AmdFwSmuControl::has_message(Message message) const {
  const uint16_t number = map_.messages[index_of(message)].number;
  return number != swsmu::kAbsent && number != swsmu::kUnknown;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.2

bool AmdFwSmuControl::feature_bit(Feature feature, uint8_t* bit) const {
  const uint32_t index = index_of(feature);
  if (index >= swsmu::kFeatureCount) [[unlikely]] return false;
  const uint8_t b = map_.features[index];
  if (b >= 64) return false;   // 0xFF: the back end has no such feature
  *bit = b;
  return true;
}

SmuStatus AmdFwSmuControl::enabled_features(uint64_t* mask) {
  uint32_t low = 0, high = 0;
  SmuStatus status;
  if (has_message(Message::GetEnabledSmuFeatures)) {
    status = send(Message::GetEnabledSmuFeatures, 0, &low);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    status = send(Message::GetEnabledSmuFeatures, 1, &high);
  } else {
    status = send(Message::GetEnabledSmuFeaturesHigh, 0, &high);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    status = send(Message::GetEnabledSmuFeaturesLow, 0, &low);
  }
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *mask = (uint64_t{high} << 32) | low;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::feature_enabled(Feature feature, bool* enabled) {
  uint8_t bit = 0;
  if (!feature_bit(feature, &bit)) [[unlikely]] return SmuStatus::NotSupported;
  uint64_t mask = 0;
  const SmuStatus status = enabled_features(&mask);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *enabled = ((mask >> bit) & 1) != 0;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::set_features(uint64_t mask, bool enable) {
  const SmuStatus status = send(enable ? Message::EnableSmuFeaturesLow : Message::DisableSmuFeaturesLow, static_cast<uint32_t>(mask));
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(enable ? Message::EnableSmuFeaturesHigh : Message::DisableSmuFeaturesHigh, static_cast<uint32_t>(mask >> 32));
}

SmuStatus AmdFwSmuControl::set_feature(Feature feature, bool enable) {
  uint8_t bit = 0;
  if (!feature_bit(feature, &bit)) [[unlikely]] return SmuStatus::NotSupported;
  return set_features(uint64_t{1} << bit, enable);
}

SmuStatus AmdFwSmuControl::set_allowed_features(uint64_t mask) {
  if (scpm_) [[unlikely]] return SmuStatus::NotSupported;
  SmuStatus status = send(Message::SetAllowedFeaturesMaskHigh, static_cast<uint32_t>(mask >> 32));
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = send(Message::SetAllowedFeaturesMaskLow, static_cast<uint32_t>(mask));
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  allowed_ = mask;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::enable_all_features() {
  if (scpm_) [[unlikely]] return SmuStatus::NotSupported;
  return send(Message::EnableAllSmuFeatures, 0);
}

SmuStatus AmdFwSmuControl::disable_all_features() {
  if (scpm_) [[unlikely]] return SmuStatus::NotSupported;
  return send(Message::DisableAllSmuFeatures, 0);
}

SmuStatus AmdFwSmuControl::disable_all_features_but(Feature keep) {
  uint8_t bit = 0;
  if (!feature_bit(keep, &bit)) [[unlikely]] return SmuStatus::NotSupported;
  return set_features(~(uint64_t{1} << bit), false);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.3

SmuStatus AmdFwSmuControl::clock_id(Clock clock, uint32_t* id) const {
  const uint32_t index = index_of(clock);
  if (index >= swsmu::kClockCount) [[unlikely]] return SmuStatus::NotSupported;
  const uint8_t value = map_.clocks[index];
  if (value >= 0xFE) [[unlikely]] return SmuStatus::NotSupported;   // absent, or listed with an unknown number
  *id = value;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::clock_message(Message message, Clock clock, uint32_t low16, uint32_t* output) {
  uint32_t id = 0;
  const SmuStatus status = clock_id(clock, &id);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(message, (id << 16) | (low16 & 0xFFFF), output);
}

SmuStatus AmdFwSmuControl::dpm_level_count(Clock clock, uint32_t* count, bool* fine_grained) {
  uint32_t value = 0;
  const SmuStatus status = clock_message(Message::GetDpmFreqByIndex, clock, kLevelCountQuery, &value);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *count = value & ~kFineGrainedBit;
  *fine_grained = (value & kFineGrainedBit) != 0;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::dpm_frequency(Clock clock, uint32_t level, uint32_t* mhz) {
  if (level >= kLevelCountQuery) [[unlikely]] return SmuStatus::InvalidArgument;
  uint32_t value = 0;
  const SmuStatus status = clock_message(Message::GetDpmFreqByIndex, clock, level, &value);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *mhz = value & ~kFineGrainedBit;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::dpm_max(Clock clock, bool on_dc, uint32_t* mhz) {
  return clock_message(on_dc ? Message::GetDcModeMaxDpmFreq : Message::GetMaxDpmFreq, clock, 0, mhz);
}

SmuStatus AmdFwSmuControl::dpm_min(Clock clock, uint32_t* mhz) { return clock_message(Message::GetMinDpmFreq, clock, 0, mhz); }

SmuStatus AmdFwSmuControl::clock_range(Clock clock, Feature dpm_feature, uint32_t boot_10khz, bool on_dc, uint32_t* min_mhz, uint32_t* max_mhz) {
  bool enabled = false;
  SmuStatus status = feature_enabled(dpm_feature, &enabled);
  if (status == SmuStatus::NotSupported) {
    enabled = false;   // a back end without that DPM feature reports the boot clock as well
  } else if (status != SmuStatus::Ok) [[unlikely]] {
    return status;
  }
  if (!enabled) {
    *min_mhz = *max_mhz = boot_10khz / 100;
    return SmuStatus::Ok;
  }
  uint32_t low = 0, high = 0;
  status = dpm_min(clock, &low);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = dpm_max(clock, on_dc, &high);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *min_mhz = low;
  *max_mhz = high;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::set_soft_max(Clock clock, uint32_t mhz) {
  // SMU 13 rounds the soft maximum up by one MHz so the firmware does not land one level below the request.
  const uint32_t round = mp1_.major == 13 ? 1 : 0;
  if (mhz > kMhzLimit - round) [[unlikely]] return SmuStatus::InvalidArgument;
  return clock_message(Message::SetSoftMaxByFreq, clock, mhz + round);
}

SmuStatus AmdFwSmuControl::set_soft_min(Clock clock, uint32_t mhz) {
  if (mhz > kMhzLimit) [[unlikely]] return SmuStatus::InvalidArgument;
  return clock_message(Message::SetSoftMinByFreq, clock, mhz);
}

SmuStatus AmdFwSmuControl::set_soft_max_automatic(Clock clock) { return clock_message(Message::SetSoftMaxByFreq, clock, kSoftMaxAutomatic); }
SmuStatus AmdFwSmuControl::set_soft_min_automatic(Clock clock) { return clock_message(Message::SetSoftMinByFreq, clock, 0); }

SmuStatus AmdFwSmuControl::set_soft_range(Clock clock, uint32_t min_mhz, uint32_t max_mhz) {
  if (min_mhz > kMhzLimit || (max_mhz != 0 && min_mhz > max_mhz)) [[unlikely]] return SmuStatus::InvalidArgument;
  if (max_mhz != 0) {
    const SmuStatus status = set_soft_max(clock, max_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (min_mhz != 0) return set_soft_min(clock, min_mhz);
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::set_hard_min(Clock clock, uint32_t mhz) {
  if (mhz > kMhzLimit) [[unlikely]] return SmuStatus::InvalidArgument;
  return clock_message(Message::SetHardMinByFreq, clock, mhz);
}

SmuStatus AmdFwSmuControl::set_hard_max(Clock clock, uint32_t mhz) {
  if (mhz > kMhzLimit) [[unlikely]] return SmuStatus::InvalidArgument;
  return clock_message(Message::SetHardMaxByFreq, clock, mhz);
}

SmuStatus AmdFwSmuControl::set_hard_range(Clock clock, uint32_t min_mhz, uint32_t max_mhz) {
  if (min_mhz > max_mhz) [[unlikely]] return SmuStatus::InvalidArgument;
  const SmuStatus status = set_hard_max(clock, max_mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return set_hard_min(clock, min_mhz);
}

SmuStatus AmdFwSmuControl::set_power_limit(swsmu::PowerSource source, uint32_t watts) {
  const uint32_t index = index_of(source);
  if (index >= swsmu::kPowerSourceCount) [[unlikely]] return SmuStatus::InvalidArgument;
  if (mp1_.major == 11) {
    const uint8_t src = map_.power_sources[index];
    if (src >= 0xFE) [[unlikely]] return SmuStatus::NotSupported;
    if (watts > 0xFFFF) [[unlikely]] return SmuStatus::InvalidArgument;
    return send(Message::SetPptLimit, (uint32_t{0} << 24) | (uint32_t{src} << 16) | watts);
  }
  if (mp1_.major == 13 || mp1_.major == 14) return send(Message::SetPptLimit, watts);
  return SmuStatus::NotSupported;   // the document gives no encoding for MP1 12 and 15 (status file, open gaps)
}

SmuStatus AmdFwSmuControl::power_limit(swsmu::PowerSource source, uint32_t* watts) {
  const uint32_t index = index_of(source);
  if (index >= swsmu::kPowerSourceCount) [[unlikely]] return SmuStatus::InvalidArgument;
  if (mp1_.major != 11 && mp1_.major != 13 && mp1_.major != 14) [[unlikely]] return SmuStatus::NotSupported;
  const uint8_t src = map_.power_sources[index];
  if (src >= 0xFE) [[unlikely]] return SmuStatus::NotSupported;
  // MP1 11: (controller 0 << 24) | (source << 16); MP1 13/14: source << 16. The same value with controller 0.
  return send(Message::GetPptLimit, uint32_t{src} << 16, watts);
}

SmuStatus AmdFwSmuControl::notify_power_source(swsmu::PowerSource source) {
  const uint32_t index = index_of(source);
  if (index >= swsmu::kPowerSourceCount) [[unlikely]] return SmuStatus::InvalidArgument;
  const uint8_t src = map_.power_sources[index];
  if (src >= 0xFE) [[unlikely]] return SmuStatus::NotSupported;
  return send(Message::NotifyPowerSource, src);
}

SmuStatus AmdFwSmuControl::set_xgmi_d0(bool d0) { return send(Message::SetXgmiMode, d0 ? 1u : 0u); }

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.3.1

SmuStatus AmdFwSmuControl::backend_workload_mask(uint32_t profiles, uint32_t* mask) const {
  if (profiles >> swsmu::kWorkloadCount) [[unlikely]] return SmuStatus::InvalidArgument;
  uint32_t out = 0;
  for (uint32_t w = 0; w < swsmu::kWorkloadCount; ++w) {
    if (!((profiles >> w) & 1)) continue;
    const uint8_t bit = map_.workloads[w];
    if (bit >= 32) [[unlikely]] return SmuStatus::NotSupported;
    out |= uint32_t{1} << bit;
  }
  *mask = out;
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::deep_sleep(bool enable) {
  uint64_t mask = 0;
  for (const Feature feature : kDeepSleepFeatures) {
    uint8_t bit = 0;
    if (feature_bit(feature, &bit) && ((allowed_ >> bit) & 1)) mask |= uint64_t{1} << bit;
  }
  if (mask == 0) return SmuStatus::Ok;
  return set_features(mask, enable);
}

SmuStatus AmdFwSmuControl::set_workloads(uint32_t profiles) {
  Message message;
  switch (backend_) {
    case Backend::Navi10: case Backend::SiennaCichlid: case Backend::Arcturus: case Backend::Smu13_0_0: case Backend::Smu13_0_7:
    case Backend::Smu14_0_2:
      message = Message::SetWorkloadMask;
      break;
    case Backend::Renoir: case Backend::Vangogh:
      message = Message::ActiveProcessNotify;
      break;
    default:
      return SmuStatus::NotSupported;
  }
  const bool custom = (profiles & workload_bit(swsmu::Workload::Custom)) != 0;
  const bool compute = (profiles & workload_bit(swsmu::Workload::Compute)) != 0;
  if (backend_ == Backend::Arcturus && custom && smu_version_ < 0x360D00) [[unlikely]] return SmuStatus::NotSupported;
  uint32_t mask = 0;
  SmuStatus status = backend_workload_mask(profiles, &mask);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (backend_ == Backend::Smu13_0_0 && compute) {
    const bool v13_0_0 = mp1_.is(13, 0, 0) && (smu_version_ == 0x004E6601 || smu_version_ >= 0x004E7300);
    const bool v13_0_10 = mp1_.is(13, 0, 10) && smu_version_ >= 0x00504500;
    if (v13_0_0 || v13_0_10) {
      uint32_t saving = 0;
      status = backend_workload_mask(workload_bit(swsmu::Workload::Powersaving), &saving);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      mask |= saving;
    }
  }
  if (backend_ == Backend::Smu14_0_2) {
    status = deep_sleep(!compute);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  return send(message, mask);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.3.2

namespace {

enum class VcnEncoding : uint8_t { None, Unshifted, VclkShifted };

struct ApuMessages {
  Message gfx_min, gfx_max, fclk_min, fclk_max, soc_min, soc_max, vcn_min, vcn_max, vcn1_min, vcn1_max;
  VcnEncoding vcn;
  bool memory_as_fclk;   // Renoir: MCLK and UCLK through the FCLK pair
  bool skip_zero;        // 14.0.0
  bool isp;              // 14.0.0
  bool dclk;             // a DCLK limit exists
};

constexpr Message kNone = Message::Count;

bool apu_messages(Backend backend, ApuMessages* out) {
  switch (backend) {
    case Backend::Renoir:
      *out = {Message::SetHardMinGfxClk, Message::SetSoftMaxGfxClk, Message::SetHardMinFclkByFreq, Message::SetSoftMaxFclkByFreq,
              Message::SetHardMinSocclkByFreq, Message::SetSoftMaxSocclkByFreq, Message::SetHardMinVcn, Message::SetSoftMaxVcn, kNone, kNone,
              VcnEncoding::Unshifted, true, false, false, false};
      return true;
    case Backend::Vangogh: case Backend::YellowCarp: case Backend::Smu13_0_4:
      *out = {Message::SetHardMinGfxClk, Message::SetSoftMaxGfxClk, Message::SetHardMinFclkByFreq, Message::SetSoftMaxFclkByFreq,
              Message::SetHardMinSocclkByFreq, Message::SetSoftMaxSocclkByFreq, Message::SetHardMinVcn, Message::SetSoftMaxVcn, kNone, kNone,
              VcnEncoding::VclkShifted, false, false, false, true};
      return true;
    case Backend::Smu13_0_5:
      *out = {Message::SetHardMinGfxClk, Message::SetSoftMaxGfxClk, kNone, kNone, kNone, kNone, Message::SetHardMinVcn, Message::SetSoftMaxVcn,
              kNone, kNone, VcnEncoding::VclkShifted, false, false, false, true};
      return true;
    case Backend::Smu14_0_0:
      *out = {Message::SetSoftMinGfxclk, Message::SetSoftMaxGfxClk, Message::SetHardMinFclkByFreq, Message::SetSoftMaxFclkByFreq,
              Message::SetHardMinSocclkByFreq, Message::SetSoftMaxSocclkByFreq, Message::SetHardMinVcn0, Message::SetSoftMaxVcn0,
              Message::SetHardMinVcn1, Message::SetSoftMaxVcn1, VcnEncoding::Unshifted, false, true, true, true};
      return true;
    case Backend::Smu15_0_0:
      *out = {Message::SetSoftMinGfxclk, Message::SetSoftMaxGfxClk, Message::SetSoftMinFclk, Message::SetSoftMaxFclkByFreq,
              Message::SetSoftMinSocclkByFreq, Message::SetSoftMaxSocclkByFreq, Message::SetSoftMinVcn, Message::SetSoftMaxVcn, kNone, kNone,
              VcnEncoding::Unshifted, false, false, false, true};
      return true;
    default:
      return false;
  }
}

}  // namespace

SmuStatus AmdFwSmuControl::set_apu_clock_limits(ApuClock clock, uint32_t min_mhz, uint32_t max_mhz, uint8_t instance) {
  ApuMessages m;
  if (!apu_messages(backend_, &m)) [[unlikely]] return SmuStatus::NotSupported;
  if (min_mhz > kMhzLimit || max_mhz > kMhzLimit) [[unlikely]] return SmuStatus::InvalidArgument;
  if (instance > 1 || (instance == 1 && m.vcn1_min == kNone)) [[unlikely]] return SmuStatus::InvalidArgument;
  Message lo = kNone, hi = kNone;
  uint32_t min_arg = min_mhz, max_arg = max_mhz;
  switch (clock) {
    case ApuClock::Gfxclk:
      lo = m.gfx_min, hi = m.gfx_max;
      break;
    case ApuClock::Mclk: case ApuClock::Uclk:
      if (!m.memory_as_fclk) [[unlikely]] return SmuStatus::NotSupported;
      lo = m.fclk_min, hi = m.fclk_max;
      break;
    case ApuClock::Fclk:
      lo = m.fclk_min, hi = m.fclk_max;
      break;
    case ApuClock::Socclk:
      lo = m.soc_min, hi = m.soc_max;
      break;
    case ApuClock::Vclk: case ApuClock::Dclk:
      if (clock == ApuClock::Dclk && !m.dclk) [[unlikely]] return SmuStatus::NotSupported;
      lo = instance == 1 ? m.vcn1_min : m.vcn_min;
      hi = instance == 1 ? m.vcn1_max : m.vcn_max;
      if (m.vcn == VcnEncoding::VclkShifted && clock == ApuClock::Vclk) {
        min_arg <<= 16;
        max_arg <<= 16;
      }
      break;
    case ApuClock::Ispiclk: case ApuClock::Ispxclk:
      if (!m.isp) [[unlikely]] return SmuStatus::NotSupported;
      if (max_mhz != 0) [[unlikely]] return SmuStatus::InvalidArgument;   // a minimum only
      return send(clock == ApuClock::Ispiclk ? Message::SetHardMinIspiclkByFreq : Message::SetHardMinIspxclkByFreq, min_arg);
  }
  if (lo == kNone || hi == kNone) [[unlikely]] return SmuStatus::NotSupported;
  if (!(m.skip_zero && min_mhz == 0)) {
    const SmuStatus status = send(lo, min_arg);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (m.skip_zero && max_mhz == 0) return SmuStatus::Ok;
  return send(hi, max_arg);
}

SmuStatus AmdFwSmuControl::commit_apu_gfx_limits(uint32_t min_mhz, uint32_t max_mhz) {
  if (min_mhz > kMhzLimit || max_mhz > kMhzLimit || min_mhz > max_mhz) [[unlikely]] return SmuStatus::InvalidArgument;
  Message lo;
  switch (backend_) {
    case Backend::Renoir: case Backend::Vangogh: case Backend::YellowCarp: case Backend::Smu13_0_4: case Backend::Smu13_0_5:
    case Backend::Smu14_0_0:
      lo = Message::SetHardMinGfxClk;
      break;
    case Backend::Smu15_0_0:
      lo = Message::SetSoftMinGfxclk;
      break;
    case Backend::Aldebaran:
      return set_soft_range(Clock::Gfxclk, min_mhz, max_mhz);
    default:
      return SmuStatus::NotSupported;
  }
  const SmuStatus status = send(lo, min_mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(Message::SetSoftMaxGfxClk, max_mhz);
}

SmuStatus AmdFwSmuControl::commit_apu_overdrive(const ApuOverdrive& od) {
  if (backend_ != Backend::Smu13_0_6 && backend_ != Backend::Smu13_0_12 && backend_ != Backend::Smu15_0_8) [[unlikely]]
    return SmuStatus::NotSupported;
  if (od.gfx_min_mhz > kMhzLimit || od.gfx_max_mhz > kMhzLimit || (od.gfx_max_mhz != 0 && od.gfx_min_mhz > od.gfx_max_mhz)) [[unlikely]]
    return SmuStatus::InvalidArgument;
  SmuStatus status;
  if (od.gfx_min_mhz != 0) {
    status = send(Message::SetSoftMinGfxclk, od.gfx_min_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (od.gfx_max_mhz != 0) {
    status = send(Message::SetSoftMaxGfxClk, od.gfx_max_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  // The maximum UCLK and FCLK go through the common soft maximum (status file: taken from the reference driver).
  if (od.uclk_max_mhz != 0) {
    status = set_soft_max(Clock::Uclk, od.uclk_max_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (od.fclk_max_mhz != 0) return set_soft_max(Clock::Fclk, od.fclk_max_mhz);
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuControl::set_cclk_limits(uint32_t core, uint32_t min_mhz, uint32_t max_mhz, bool manual_level) {
  if (backend_ != Backend::Vangogh || smu_version_ < 0x43F1B00 || !manual_level) [[unlikely]] return SmuStatus::NotSupported;
  // (core << 20) | MHz: the core number must fit the 12 bits above bit 20, the clock the 20 bits below it.
  if (core >= (1u << 12) || min_mhz >= (1u << 20) || max_mhz >= (1u << 20) || min_mhz > max_mhz) [[unlikely]] return SmuStatus::InvalidArgument;
  const SmuStatus status = send(Message::SetSoftMinCclk, (core << 20) | min_mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(Message::SetSoftMaxCclk, (core << 20) | max_mhz);
}

SmuStatus AmdFwSmuControl::request_gfxclk(uint32_t mhz) {
  if (backend_ != Backend::CyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  if (mhz < 1000 || mhz > 2000) [[unlikely]] return SmuStatus::InvalidArgument;
  return send(Message::RequestGfxclk, mhz);
}

SmuStatus AmdFwSmuControl::set_gfx_voltage(uint32_t millivolts) {
  if (backend_ != Backend::CyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  if (millivolts == kNoVoltageOverride) return send(Message::UnforceGfxVid, 0);
  if (millivolts < 700 || millivolts > 1129) [[unlikely]] return SmuStatus::InvalidArgument;
  return send(Message::ForceGfxVid, (1550 - millivolts) * 160 / 1000);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.6

bool AmdFwSmuControl::gfxoff_by_message(IpVersion mp1) {
  if (mp1.major == 11 && mp1.minor == 0) {
    switch (mp1.revision) {
      case 0: case 5: case 7: case 9: case 11: case 12: case 13: return true;
      default: return false;
    }
  }
  if (mp1.major == 11 && mp1.minor == 5) return mp1.revision == 0 || mp1.revision == 2;
  if (mp1.major == 13 && mp1.minor == 0) {
    switch (mp1.revision) {
      case 0: case 1: case 3: case 4: case 5: case 7: case 8: case 10: case 11: return true;
      default: return false;
    }
  }
  return false;
}

SmuStatus AmdFwSmuControl::set_gfxoff(bool allow) {
  if (!gfxoff_by_message(mp1_)) [[unlikely]] return SmuStatus::NotSupported;
  return send(allow ? Message::AllowGfxOff : Message::DisallowGfxOff, 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 7.3 step 9

SmuStatus AmdFwSmuControl::override_pcie(ArrayView<const PcieLevel> levels, PcieLevel cap, bool pcie_dpm) {
  if (levels.empty() || levels.size() > 0xFF) [[unlikely]] return SmuStatus::InvalidArgument;
  if (cap.generation > kPcieMaxGeneration || cap.width == 0 || cap.width > kPcieMaxWidth) [[unlikely]] return SmuStatus::InvalidArgument;
  for (const PcieLevel& level : levels) {
    if (level.generation > kPcieMaxGeneration || level.width == 0 || level.width > kPcieMaxWidth) [[unlikely]] return SmuStatus::InvalidArgument;
  }
  const PcieLevel top = levels[levels.size() - 1];
  for (uint32_t i = 0; i < levels.size(); ++i) {
    const PcieLevel from = pcie_dpm ? levels[i] : top;
    const uint8_t generation = from.generation < cap.generation ? from.generation : cap.generation;
    const uint8_t width = from.width < cap.width ? from.width : cap.width;
    // With PCIe DPM the firmware's own levels stand unless the cap changed them.
    if (pcie_dpm && generation == levels[i].generation && width == levels[i].width) continue;
    const SmuStatus status = send(Message::OverridePcieParameters, (i << 16) | (uint32_t{generation} << 8) | width);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  return SmuStatus::Ok;
}

}  // namespace hardware::amd_fw
