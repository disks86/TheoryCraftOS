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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClockRequests.hpp"

namespace hardware::amd_display {

namespace {

using V = AmdDisplayVersion;
using M = AmdSmuMsg;
using C = AmdPpClock;

constexpr uint64_t kConfirmPollUs = 500, kConfirmTimeoutUs = 1'000'000;   // Dcn60.md 5.5: every 500 us, up to 1 s
constexpr uint32_t kDidSlowest = 0x7F;
constexpr uint32_t kNoClock = 0xFF;

// The PPCLK lists of 15.1, indexed by AmdPpClock (kNoClock: the version has no such id).
constexpr uint8_t kPpDcn30[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, kNoClock, kNoClock, 10, 11, 12};
constexpr uint8_t kPpDcn32[] = {0, 1, 2, 3, 4, 5, 6, 7, 11, 8, 9, 10, kNoClock, kNoClock, 12};
constexpr uint8_t kPpDcn401[] = {0, 1, 2, 3, 4, 5, kNoClock, kNoClock, 9, 6, 7, 8, kNoClock, kNoClock, 10};
static_assert(sizeof(kPpDcn30) == uint32_t(C::Dtbclk) + 1 && sizeof(kPpDcn32) == sizeof(kPpDcn30) && sizeof(kPpDcn401) == sizeof(kPpDcn30));

bool is_dcn32(V v) { return v == V::Dcn32 || v == V::Dcn321; }

}  // namespace

Optional<AmdDisplaySmuRoute> amd_display_smu_route(AmdDisplayVersion version) {
  using K = SmuMailboxKind;
  using S = AmdSmuMessageSet;
  switch (version) {
    case V::Dcn10: case V::Dcn101: return AmdDisplaySmuRoute{K::Apu, S::Dcn10};
    case V::Dcn21: return AmdDisplaySmuRoute{K::Apu, S::Dcn21};
    case V::Dcn301: return AmdDisplaySmuRoute{K::Apu, S::Dcn301};
    case V::Dcn31: return AmdDisplaySmuRoute{K::Apu, S::Dcn31};
    case V::Dcn314: return AmdDisplaySmuRoute{K::Apu, S::Dcn314};
    case V::Dcn315: return AmdDisplaySmuRoute{K::Apu, S::Dcn315};
    case V::Dcn316: return AmdDisplaySmuRoute{K::Apu, S::Dcn316};
    case V::Dcn35: case V::Dcn351: case V::Dcn36: return AmdDisplaySmuRoute{K::Apu, S::Dcn35};
    case V::Dcn30: case V::Dcn302: case V::Dcn303: return AmdDisplaySmuRoute{K::DiscreteGpu, S::Dcn30Dgpu};
    case V::Dcn32: case V::Dcn321: return AmdDisplaySmuRoute{K::DiscreteGpu, S::Dcn32Dgpu};
    case V::Dcn401: return AmdDisplaySmuRoute{K::DiscreteGpu, S::Dcn401Dgpu};
    case V::Dcn60: return AmdDisplaySmuRoute{K::Dalsmc, S::Dcn60};
    // DCN 2.0/2.0.1: the SMU driver's messages. DCN 4.2/4.2.1: the message set is known (Tables 4) but not its mailbox registers.
    // DCE: the VBIOS. None of them is reached through this class.
    default: return {};
  }
}

int32_t amd_display_pp_clock_id(AmdDisplayVersion version, AmdPpClock clock) {
  const uint8_t* list = nullptr;
  if (version == V::Dcn30 || version == V::Dcn302 || version == V::Dcn303) list = kPpDcn30;
  else if (is_dcn32(version)) list = kPpDcn32;
  else if (version == V::Dcn401) list = kPpDcn401;
  if (list == nullptr || uint32_t(clock) > uint32_t(C::Dtbclk)) [[unlikely]] return -1;
  const uint8_t id = list[uint32_t(clock)];
  return id == kNoClock ? -1 : int32_t(id);
}

AmdDisplayClockRequests::AmdDisplayClockRequests(driver::IRegisterSpace& mmio, driver::ITimeSource& time, AmdDisplayVersion version)
    : time_(time), version_(version), route_(amd_display_smu_route(version)),
      mailbox_(mmio, time, route_.has_value() ? route_.value().mailbox : SmuMailboxKind::Apu) {}

uint32_t AmdDisplayClockRequests::message_id(AmdSmuMsg message) const {
  if (!route_.has_value()) [[unlikely]] return 0;
  return amd_display_smu_message_id(route_.value().set, message);
}

ClockStatus AmdDisplayClockRequests::send(AmdSmuMsg message, uint32_t argument, uint32_t* value) {
  const uint32_t id = message_id(message);
  if (id == 0) [[unlikely]] return ClockStatus::NotSupported;
  return mailbox_.send(id, argument, value);
}

ClockStatus AmdDisplayClockRequests::send4(AmdSmuMsg message, const uint32_t (&arguments)[4], uint32_t* value) {
  const uint32_t id = message_id(message);
  if (id == 0) [[unlikely]] return ClockStatus::NotSupported;
  return mailbox_.send4(id, arguments, value);
}

ClockStatus AmdDisplayClockRequests::set_through_hard_min(AmdPpClock clock, uint32_t khz) {
  return set_hard_min(clock, amd_display_khz_to_mhz_ceil(khz));
}

ClockStatus AmdDisplayClockRequests::dalsmc_poll(AmdSmuMsg get, uint32_t khz) {
  // Get*Freq returns kHz on DCN 6.0 (the clock manager's reading, Dcn60.md 5.1); compared rounded up to MHz.
  const uint32_t wanted_mhz = amd_display_khz_to_mhz_ceil(khz);
  ClockStatus last = ClockStatus::Ok;
  const bool reached = driver::IRegisterSpace::poll(time_, kConfirmTimeoutUs, kConfirmPollUs, [&] {
    uint32_t reported = 0;
    last = send(get, 0, &reported);
    return last != ClockStatus::Ok || amd_display_khz_to_mhz_ceil(reported) >= wanted_mhz;   // a failed Get ends the wait
  });
  if (last != ClockStatus::Ok) [[unlikely]] return last;
  return reached ? ClockStatus::Ok : ClockStatus::Timeout;
}

ClockStatus AmdDisplayClockRequests::dalsmc_set_and_confirm(AmdSmuMsg set, AmdSmuMsg get, uint32_t mhz, uint32_t khz, uint32_t* actual_khz) {
  uint32_t actual = 0;
  const ClockStatus status = send(set, mhz, &actual);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  if (actual_khz != nullptr) *actual_khz = actual;
  return dalsmc_poll(get, khz);
}

ClockStatus AmdDisplayClockRequests::set_dispclk(uint32_t khz, uint32_t* actual_khz) {
  if (actual_khz != nullptr) *actual_khz = 0;
  if (!route_.has_value()) [[unlikely]] return ClockStatus::NotSupported;
  switch (route_.value().mailbox) {
    case SmuMailboxKind::DiscreteGpu: return set_through_hard_min(C::Dispclk, khz);
    case SmuMailboxKind::Apu: {
      uint32_t mhz = 0;
      const ClockStatus status = send(M::SetDispclkFreq, amd_display_khz_to_mhz_ceil(khz), &mhz);
      if (status == ClockStatus::Ok && actual_khz != nullptr) *actual_khz = mhz * 1000;
      return status;
    }
    case SmuMailboxKind::Dalsmc: {
      // The "optimised" request: rounded down first, rounded up when the clock that came back is short of the request.
      uint32_t actual = 0;
      ClockStatus status = send(M::SetDispclkFreq, khz / 1000, &actual);
      if (status != ClockStatus::Ok) [[unlikely]] return status;
      if (actual < khz) {
        status = send(M::SetDispclkFreq, amd_display_khz_to_mhz_ceil(khz), &actual);
        if (status != ClockStatus::Ok) [[unlikely]] return status;
      }
      if (actual_khz != nullptr) *actual_khz = actual;
      return dalsmc_poll(M::GetDispclkFreq, khz);
    }
  }
  return ClockStatus::NotSupported;
}

ClockStatus AmdDisplayClockRequests::set_dppclk(uint32_t khz, uint32_t* actual_khz) {
  if (actual_khz != nullptr) *actual_khz = 0;
  if (!route_.has_value()) [[unlikely]] return ClockStatus::NotSupported;
  switch (route_.value().mailbox) {
    case SmuMailboxKind::DiscreteGpu:
      if (amd_display_pp_clock_id(version_, C::Dppclk) < 0) [[unlikely]] return ClockStatus::NotSupported;   // DCN 3.0: none
      return set_through_hard_min(C::Dppclk, khz);
    case SmuMailboxKind::Apu: {
      uint32_t mhz = 0;
      const ClockStatus status = send(M::SetDppclkFreq, amd_display_khz_to_mhz_ceil(khz), &mhz);
      if (status == ClockStatus::Ok && actual_khz != nullptr) *actual_khz = mhz * 1000;
      return status;
    }
    case SmuMailboxKind::Dalsmc:
      return dalsmc_set_and_confirm(M::SetDppclkFreq, M::GetDppclkFreq, amd_display_khz_to_mhz_ceil(khz), khz, actual_khz);
  }
  return ClockStatus::NotSupported;
}

ClockStatus AmdDisplayClockRequests::set_dprefclk(uint32_t khz, uint32_t* actual_khz) {
  if (actual_khz != nullptr) *actual_khz = 0;
  if (!route_.has_value() || route_.value().mailbox != SmuMailboxKind::Apu) [[unlikely]] return ClockStatus::NotSupported;
  uint32_t mhz = 0;
  const ClockStatus status = send(M::SetDprefclkFreq, amd_display_khz_to_mhz_ceil(khz), &mhz);
  if (status == ClockStatus::Ok && actual_khz != nullptr) *actual_khz = mhz * 1000;
  return status;
}

ClockStatus AmdDisplayClockRequests::set_hard_min_dcfclk(uint32_t khz) {
  if (!route_.has_value()) [[unlikely]] return ClockStatus::NotSupported;
  const uint32_t mhz = amd_display_khz_to_mhz_ceil(khz);
  switch (route_.value().mailbox) {
    case SmuMailboxKind::DiscreteGpu: return set_hard_min(C::Dcfclk, mhz);
    case SmuMailboxKind::Apu: return send(M::SetHardMinDcfclkByFreq, mhz);
    case SmuMailboxKind::Dalsmc: {
      const ClockStatus status = send(M::SetHardMinDcfclkByFreq, mhz);
      if (status != ClockStatus::Ok) [[unlikely]] return status;
      ClockStatus last = ClockStatus::Ok;
      const bool done = driver::IRegisterSpace::poll(time_, kConfirmTimeoutUs, kConfirmPollUs, [&] {
        uint32_t taken = 0;
        last = send(M::ReturnHardMinStatus, 0, &taken);
        return last != ClockStatus::Ok || taken != 0;
      });
      if (last != ClockStatus::Ok) [[unlikely]] return last;
      return done ? ClockStatus::Ok : ClockStatus::Timeout;
    }
  }
  return ClockStatus::NotSupported;
}

ClockStatus AmdDisplayClockRequests::set_deep_sleep_dcfclk(uint32_t khz) {
  return send(M::SetMinDeepSleepDcfclk, amd_display_khz_to_mhz_ceil(khz));
}

ClockStatus AmdDisplayClockRequests::set_dtbclk(uint32_t khz) {
  if (!route_.has_value()) [[unlikely]] return ClockStatus::NotSupported;
  switch (route_.value().mailbox) {
    case SmuMailboxKind::DiscreteGpu: return set_through_hard_min(C::Dtbclk, khz);
    case SmuMailboxKind::Apu: return send(M::SetDtbClk, khz != 0 ? 1 : 0);
    case SmuMailboxKind::Dalsmc:
      return dalsmc_set_and_confirm(M::SetDtbClk, M::GetDtbclkFreq, amd_display_khz_to_mhz_ceil(khz), khz, nullptr);
  }
  return ClockStatus::NotSupported;
}

ClockStatus AmdDisplayClockRequests::set_display_count(uint32_t displays) { return send(M::SetDisplayCount, displays); }

ClockStatus AmdDisplayClockRequests::set_idle_optimizations(uint32_t bits) { return send(M::SetDisplayIdleOptimizations, bits); }

ClockStatus AmdDisplayClockRequests::firmware_version(uint32_t* version) {
  *version = 0;
  return send(M::GetSmuVersion, 0, version);
}

ClockStatus AmdDisplayClockRequests::set_hard_min(AmdPpClock clock, uint32_t mhz) {
  const int32_t id = amd_display_pp_clock_id(version_, clock);
  if (id < 0) [[unlikely]] return ClockStatus::NotSupported;
  if (mhz > 0xFFFF) [[unlikely]] return ClockStatus::BadArgument;
  return send(M::SetHardMinByFreq, amd_display_smu_clock_argument(uint32_t(id), mhz));
}

ClockStatus AmdDisplayClockRequests::set_hard_max(AmdPpClock clock, uint32_t mhz) {
  const int32_t id = amd_display_pp_clock_id(version_, clock);
  if (id < 0) [[unlikely]] return ClockStatus::NotSupported;
  if (mhz > 0xFFFF) [[unlikely]] return ClockStatus::BadArgument;
  return send(M::SetHardMaxByFreq, amd_display_smu_clock_argument(uint32_t(id), mhz));
}

ClockStatus AmdDisplayClockRequests::dpm_frequency(AmdPpClock clock, uint32_t level, uint32_t* mhz) {
  *mhz = 0;
  const int32_t id = amd_display_pp_clock_id(version_, clock);
  if (id < 0) [[unlikely]] return ClockStatus::NotSupported;
  if (level > 0xFFFF) [[unlikely]] return ClockStatus::BadArgument;
  return send(M::GetDpmFreqByIndex, uint32_t(id) << 16 | level, mhz);
}

ClockStatus AmdDisplayClockRequests::dc_mode_max_frequency(AmdPpClock clock, uint32_t* mhz) {
  *mhz = 0;
  const int32_t id = amd_display_pp_clock_id(version_, clock);
  if (id < 0) [[unlikely]] return ClockStatus::NotSupported;
  return send(M::GetDcModeMaxDpmFreq, uint32_t(id) << 16, mhz);
}

ClockStatus AmdDisplayClockRequests::set_display_refresh_from_mall(bool enable, uint32_t delay, uint32_t timer_scale) {
  if (delay > 0x3F || timer_scale > 0x1FFFFFF) [[unlikely]] return ClockStatus::BadArgument;
  return send(M::SetDisplayRefreshFromMall, timer_scale << 7 | delay << 1 | (enable ? 1u : 0u));
}

ClockStatus AmdDisplayClockRequests::set_dispclk_with_fifo_correction(AmdDisplayClocks& clocks, uint32_t khz, uint32_t vco_khz,
                                                                      ArrayView<const AmdDisplayActiveStream> streams) {
  if (!is_dcn32(version_)) [[unlikely]] return ClockStatus::NotSupported;
  if (vco_khz == 0 || khz == 0) [[unlikely]] return ClockStatus::BadArgument;
  uint32_t current = 0;
  ClockStatus status = clocks.read_dispclk_did(&current);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  const uint32_t target = amd_display_dentist_did(vco_khz, khz);
  const bool crossing = (current == kDidSlowest) != (target == kDidSlowest);
  if (crossing && !clocks.fifo_correction_possible(streams)) [[unlikely]] return ClockStatus::MissingRegister;   // before any request
  if (current == kDidSlowest && target != kDidSlowest) {
    status = clocks.fifo_correction(streams, false);
  } else if (current != kDidSlowest && target == kDidSlowest) {
    // The DID-126 clock, in MHz rounded down (15.1).
    status = set_hard_min(C::Dispclk, amd_display_dentist_clock_khz(vco_khz, kDidSlowest - 1) / 1000);
    if (status == ClockStatus::Ok) status = clocks.fifo_correction(streams, true);
  }
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  return set_through_hard_min(C::Dispclk, khz);
}

}  // namespace hardware::amd_display
