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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint64_t kMhzInMilliHz = 1'000'000'000;
constexpr uint64_t kPicosecondsPerSecond = 1'000'000'000'000;   // ticks x 10^12 / mHz = ns

// The crystals of RPM_CONFIG0 bits 5:3 (15.5): 24, 19.2, 38.4, 25 MHz.
constexpr uint64_t kGen11Crystals[] = {24'000'000'000, 19'200'000'000, 38'400'000'000, 25'000'000'000};

}  // namespace

uint64_t GtClock::ticks_to_ns(uint64_t ticks) const {
  if (millihertz == 0) [[unlikely]] return 0;
  const unsigned __int128 ns = static_cast<unsigned __int128>(ticks) * kPicosecondsPerSecond / millihertz;
  return ns > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(ns);
}

uint64_t GtClock::ns_to_ticks(uint64_t ns) const {
  const unsigned __int128 ticks = static_cast<unsigned __int128>(ns) * millihertz / kPicosecondsPerSecond;
  return ticks > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(ticks);
}

uint32_t GtClock::us_to_rps_units(uint64_t us) const {
  // us x 10^-6 s x mHz x 10^-3 / 16
  const unsigned __int128 units = static_cast<unsigned __int128>(us) * millihertz / (uint64_t{16} * 1'000'000'000);
  return units > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(units);
}

uint64_t IntelMemClock::divide_logic_millihertz(uint32_t timestamp_override) {
  // (bits 9:0 + 1) MHz + 1 MHz / (bits 15:12 + 1)
  const uint64_t whole = (uint64_t{timestamp_override & 0x3FFu} + 1) * kMhzInMilliHz;
  const uint64_t fraction = kMhzInMilliHz / (((timestamp_override >> 12) & 0xFu) + 1);
  return whole + fraction;
}

uint64_t IntelMemClock::gen11_crystal_millihertz(uint32_t rpm_config0) {
  const uint32_t index = (rpm_config0 >> 3) & 0x7u;
  return index < 4 ? kGen11Crystals[index] : 0;
}

MemStatus IntelMemClock::read(IntelMemUncore& uncore, GtClock* out, uint64_t fsb_hz) {
  *out = GtClock{};
  const IntelMemDevice& d = uncore.device();
  const uint32_t v = d.graphics_version;
  if (v < 400) [[unlikely]] return MemStatus::Unsupported;
  if (d.platform == Platform::I965G || d.platform == Platform::I965GM) {
    if (fsb_hz == 0) [[unlikely]] return MemStatus::BadArgument;
    out->millihertz = fsb_hz * 1000 / 4;   // FSB / 4 (the "divide by 16" of the documentation does not happen)
    return MemStatus::Ok;
  }
  if (d.platform == Platform::G4x) {
    out->millihertz = kPicosecondsPerSecond * 1000 / 1024'000;   // 1 tick = 1024 ns: 976562.5 Hz
    return MemStatus::Ok;
  }
  if (v < 600) {
    out->millihertz = kMhzInMilliHz;   // Ironlake: 1 MHz
    return MemStatus::Ok;
  }
  if (v < 900) {
    out->millihertz = 12'500'000'000;   // gen 6 to 8: 12.5 MHz
    return MemStatus::Ok;
  }
  uint32_t ctc = 0;
  if (!uncore.read32(kCtcMode, &ctc)) [[unlikely]] return MemStatus::NoWake;
  if (ctc == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if (ctc & kCtcSourceDivide) {
    uint32_t override_value = 0;
    if (!uncore.read32(kTimestampOverride, &override_value)) [[unlikely]] return MemStatus::NoWake;
    if (override_value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    out->millihertz = divide_logic_millihertz(override_value);
    return MemStatus::Ok;
  }
  if (v < 1100) {
    const bool lp = d.platform == Platform::Broxton || d.platform == Platform::Geminilake;
    const uint64_t crystal = lp ? 19'200'000'000 : 24'000'000'000;
    out->millihertz = crystal >> (3 - ((ctc >> 1) & 0x3u));
    return MemStatus::Ok;
  }
  uint32_t rpm = 0;
  if (!uncore.read32(kRpmConfig0, &rpm)) [[unlikely]] return MemStatus::NoWake;
  if (rpm == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  const uint64_t crystal = gen11_crystal_millihertz(rpm);
  if (crystal == 0) [[unlikely]] return MemStatus::Invalid;
  out->millihertz = crystal >> (3 - ((rpm >> 1) & 0x3u));
  return MemStatus::Ok;
}

MemStatus IntelMemClock::read_context(IntelMemUncore& uncore, GtClock* out, uint64_t fsb_hz) {
  if (uncore.device().gen() == 11) {   // Ice Lake and its gen 11 siblings (Elkhart Lake, Jasper Lake)
    out->millihertz = kIceLakeContextTimestampMilliHz;
    return MemStatus::Ok;
  }
  return read(uncore, out, fsb_hz);
}

}  // namespace hardware::intel_mem
