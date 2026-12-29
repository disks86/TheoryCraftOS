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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Soc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

static_assert(reg::kSgRemapIndex1 == 0x280008);
static_assert(kPmtDiscoveryBase == reg::kBmgDiscoveryOffset && kPmtPowerUnitGuid == reg::kPunitTelemetryGuid);
static_assert(kPmtWindowBase == reg::kBmgTelemetryOffset);
static_assert(kDeviceUidLow == reg::kCriDeviceUid);
static_assert(kMertErrorPort == reg::kMertTlbCtIntrErrIdPort && kMertInvalidate == reg::kMertTlbInvDescA);
static_assert(kMertInvalidateValid == reg::kMertTlbInvDescAValid);
static_assert(kMertCodeUnmappedGgtt == reg::kCaterrUnmappedGgtt && kMertCodeLmttFault == reg::kCaterrLmttFault);

// --- SoC remapper

IntelXe2SocRemapper::IntelXe2SocRemapper(IntelXe2Mmio& mmio, Xe2Platform platform)
    : mmio_(mmio),
      telemetry_(platform_properties(platform).soc_remapper_telemetry),
      sysctrl_(platform_properties(platform).soc_remapper_sysctrl) {}

void IntelXe2SocRemapper::update(uint32_t shift, uint8_t index) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t old = mmio_.read32(reg::kSgRemapIndex1);
  const uint32_t mask = uint32_t{0xFF} << shift;
  mmio_.write32(reg::kSgRemapIndex1, (old & ~mask) | (uint32_t{index} << shift));
}

bool IntelXe2SocRemapper::set_telemetry_index(uint8_t index) {
  if (!telemetry_) [[unlikely]] return false;
  update(kRemapTelemetryShift, index);
  return true;
}

bool IntelXe2SocRemapper::set_sysctrl_index(uint8_t index) {
  if (!sysctrl_) [[unlikely]] return false;
  update(kRemapSysctrlShift, index);
  return true;
}

// --- PMT

namespace {

constexpr PmtCapabilityHeader kPmtHeaders[] = {
    {2, 1, 0x10, 2, 4, 0, kPmtDiscoveryBase},          // telemetry
    {4, 1, 0x10, 2, 6, 0, kPmtDiscoveryBase + 0x60},   // crash log
};

struct PmtRow {
  PmtRecord record;
  PmtCapability capability;
  uint8_t index;
  uint32_t offset;
};
// 14.7, crash logs aside (they depend on the record alone).
constexpr PmtRow kPmtRows[] = {
    {PmtRecord::PowerUnit, PmtCapability::Telemetry, 0, 0x200},
    {PmtRecord::PowerUnit, PmtCapability::Watcher, 0, 0x14A0},
    {PmtRecord::Oobmsm0, PmtCapability::Watcher, 1, 0x18D8},
    {PmtRecord::Oobmsm0, PmtCapability::Telemetry, 1, 0},
    {PmtRecord::Oobmsm1, PmtCapability::Telemetry, 1, 0x1000},
    {PmtRecord::Oobmsm1, PmtCapability::Watcher, 1, 0},
};

constexpr uint32_t kPmtCounterOffsets[] = {
    static_cast<uint32_t>(reg::kBmgEnergyStatusPmtOffset), static_cast<uint32_t>(reg::kPunitVersionOffset),
    static_cast<uint32_t>(reg::kBmgG7ResidencyOffset),     static_cast<uint32_t>(reg::kBmgModsResidencyOffset),
    static_cast<uint32_t>(reg::kBmgG2ResidencyOffset),     static_cast<uint32_t>(reg::kBmgG6ResidencyOffset),
    static_cast<uint32_t>(reg::kBmgG8ResidencyOffset),     static_cast<uint32_t>(reg::kBmgG10ResidencyOffset),
    static_cast<uint32_t>(reg::kBmgPcieLinkL0ResidencyOffset), static_cast<uint32_t>(reg::kBmgPcieLinkL1ResidencyOffset),
    static_cast<uint32_t>(reg::kBmgPcieLinkL1_2ResidencyOffset),
};
static_assert(sizeof(kPmtCounterOffsets) / sizeof(kPmtCounterOffsets[0]) == static_cast<uint32_t>(PmtCounter::Count));

}  // namespace

ArrayView<const PmtCapabilityHeader> pmt_capability_headers() { return ArrayView<const PmtCapabilityHeader>(kPmtHeaders); }

const char* pmt_status_name(PmtStatus status) {
  switch (status) {
    case PmtStatus::Ok: return "ok";
    case PmtStatus::Unsupported: return "unsupported";
    case PmtStatus::Suspended: return "runtime suspended";
    case PmtStatus::BadGuid: return "bad GUID";
    case PmtStatus::OutOfRange: return "out of range";
  }
  return "?";
}

PmtStatus pmt_location(uint32_t guid, PmtLocation* out) {
  const PmtGuid g = decode_pmt_guid(guid);
  if (g.device != kPmtBattlemageDevice) [[unlikely]] return PmtStatus::BadGuid;
  if (g.capability == static_cast<uint8_t>(PmtCapability::CrashLog)) {
    // "power unit, crash log" at index 2; "any other record, crash log" at index 4 (record 3 included).
    out->remap_index = g.record == static_cast<uint8_t>(PmtRecord::PowerUnit) ? 2 : 4;
    out->offset = 0;
    return PmtStatus::Ok;
  }
  for (const PmtRow& row : kPmtRows) {
    if (static_cast<uint8_t>(row.record) == g.record && static_cast<uint8_t>(row.capability) == g.capability) {
      out->remap_index = row.index;
      out->offset = row.offset;
      return PmtStatus::Ok;
    }
  }
  return PmtStatus::BadGuid;   // capability 3, or record 3 with telemetry or watcher
}

uint32_t pmt_counter_offset(PmtCounter counter) {
  const uint32_t i = static_cast<uint32_t>(counter);
  return i < static_cast<uint32_t>(PmtCounter::Count) ? kPmtCounterOffsets[i] : 0;
}

IntelXe2Pmt::IntelXe2Pmt(IntelXe2Mmio& mmio, IntelXe2SocRemapper& remapper, Xe2Platform platform)
    : mmio_(mmio), remapper_(remapper), supported_(platform == Xe2Platform::Battlemage && remapper.has_telemetry()) {}

void IntelXe2Pmt::set_runtime_suspended(bool suspended) {
  kernel::ScopedMutex guard(lock_);
  suspended_ = suspended;
}

namespace {

// The record's location and the start of the read in the window, checked without wrapping (record offset + caller's offset + length
// must not pass the window's end).
PmtStatus locate(uint32_t guid, uint32_t offset, uint64_t length, PmtLocation* location, uint64_t* start) {
  const PmtStatus located = pmt_location(guid, location);
  if (located != PmtStatus::Ok) [[unlikely]] return located;
  *start = uint64_t{location->offset} + offset;
  if (*start > kPmtWindowBytes || length > kPmtWindowBytes - *start) [[unlikely]] return PmtStatus::OutOfRange;
  return PmtStatus::Ok;
}

}  // namespace

PmtStatus IntelXe2Pmt::read_locked(const PmtLocation& location, uint64_t start, ArrayView<uint8_t> out) {
  if (!remapper_.set_telemetry_index(location.remap_index)) [[unlikely]] return PmtStatus::Unsupported;
  // Dword reads (the window is a register range); the bytes of each dword that fall inside the request are copied out.
  uint64_t done = 0;
  while (done < out.size()) {
    const uint64_t at = start + done;
    const uint64_t aligned = at & ~uint64_t{3};
    const uint32_t word = mmio_.read32(kPmtWindowBase + aligned);
    const uint64_t skip = at - aligned;
    const uint64_t take = (4 - skip) < (out.size() - done) ? (4 - skip) : (out.size() - done);
    for (uint64_t b = 0; b < take; ++b) out[done + b] = static_cast<uint8_t>(word >> (8 * (skip + b)));
    done += take;
  }
  return PmtStatus::Ok;
}

PmtStatus IntelXe2Pmt::read(uint32_t guid, uint32_t offset, ArrayView<uint8_t> out) {
  if (!supported_) [[unlikely]] return PmtStatus::Unsupported;
  PmtLocation location;
  uint64_t start = 0;
  const PmtStatus located = locate(guid, offset, out.size(), &location, &start);
  if (located != PmtStatus::Ok) [[unlikely]] return located;
  kernel::ScopedMutex guard(lock_);
  if (suspended_) [[unlikely]] return PmtStatus::Suspended;
  return read_locked(location, start, out);
}

PmtStatus IntelXe2Pmt::read_counter(PmtCounter counter, uint64_t* out) {
  if (static_cast<uint32_t>(counter) >= static_cast<uint32_t>(PmtCounter::Count)) [[unlikely]] return PmtStatus::OutOfRange;
  if (!supported_) [[unlikely]] return PmtStatus::Unsupported;
  uint8_t bytes[8] = {};
  kernel::ScopedMutex guard(lock_);
  if (suspended_) [[unlikely]] return PmtStatus::Suspended;   // not even the GUID is read from a sleeping device
  PmtLocation location;
  uint64_t start = 0;
  const PmtStatus located = locate(power_unit_guid(), pmt_counter_offset(counter), sizeof(bytes), &location, &start);
  if (located != PmtStatus::Ok) [[unlikely]] return located;
  const PmtStatus status = read_locked(location, start, ArrayView<uint8_t>(bytes));
  if (status != PmtStatus::Ok) [[unlikely]] return status;
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{bytes[i]} << (8 * i);
  *out = value;
  return PmtStatus::Ok;
}

// --- Device UID

DeviceUidStatus read_device_uid(IntelXe2Mmio& mmio, Xe2Platform platform, bool virtual_function, uint64_t* out) {
  if (platform != Xe2Platform::CrescentIsland || virtual_function) [[unlikely]] return DeviceUidStatus::Unsupported;
  const Read64Result r = mmio.read64_halves(kDeviceUidLow);   // high, low, high; at most kRead64Tries (5) times
  *out = r.value;
  return r.consistent ? DeviceUidStatus::Ok : DeviceUidStatus::Inconsistent;
}

bool format_device_uid(uint64_t uid, ArrayView<char> out) {
  if (out.size() < kDeviceUidTextBytes) [[unlikely]] return false;
  constexpr char kHex[] = "0123456789abcdef";
  out[0] = '0';
  out[1] = 'x';
  for (uint32_t i = 0; i < 16; ++i) out[2 + i] = kHex[(uid >> (4 * (15 - i))) & 0xF];
  out[18] = '\0';
  return true;
}

// --- MERT

const char* mert_status_name(MertStatus status) {
  switch (status) {
    case MertStatus::Ok: return "ok";
    case MertStatus::Unsupported: return "unsupported";
    case MertStatus::TimedOut: return "timed out";
  }
  return "?";
}

IntelXe2Mert::IntelXe2Mert(IntelXe2Mmio& mmio, driver::ITimeSource& time, IXe2WedgeSink& wedge, Xe2Platform platform)
    : mmio_(mmio), time_(time), wedge_(wedge), supported_(platform_properties(platform).sysctrl_ras_mert) {}

void IntelXe2Mert::handle_interrupt() {
  if (!supported_) [[unlikely]] return;
  // Step 1: the error register.
  const uint32_t error = mmio_.read32(kMertErrorPort);
  if (error == 0xFFFFFFFFu) [[unlikely]] {
    bump(dead_reads_);   // the device is gone: no write, no wedge from a value nobody wrote
    return;
  }
  if (error != 0) {
    mmio_.write32(kMertErrorPort, 0);
    const uint32_t code = reg::kCaterrCodes.take(error);
    if (code == kMertCodeLmttFault) {
      bump(lmtt_faults_);   // a VF touched memory it does not own: logged at debug level only
      __atomic_store_n(&last_fault_vf_, reg::kCaterrVfid.take(error), __ATOMIC_RELAXED);
    } else if (code != kMertCodeNone) {
      bump(fatal_errors_);
      __atomic_store_n(&last_fatal_code_, code, __ATOMIC_RELAXED);
      __atomic_store_n(&wedge_pending_, true, __ATOMIC_RELEASE);
    }
  }
  // Step 2: an outstanding invalidation whose valid bit has cleared is finished.
  if (__atomic_load_n(&outstanding_, __ATOMIC_ACQUIRE) && (mmio_.read32(kMertInvalidate) & kMertInvalidateValid) == 0) {
    __atomic_store_n(&completed_, __atomic_load_n(&requested_, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    __atomic_store_n(&outstanding_, false, __ATOMIC_RELEASE);
    bump(finished_);
  }
}

bool IntelXe2Mert::process_pending() {
  if (!__atomic_exchange_n(&wedge_pending_, false, __ATOMIC_ACQ_REL)) return false;
  if (__atomic_exchange_n(&wedged_, true, __ATOMIC_ACQ_REL)) return false;   // already wedged: once is enough
  wedge_.declare_wedged(WedgeRecovery::RebindOrBusReset);
  return true;
}

MertStatus IntelXe2Mert::invalidate_lmtt(uint64_t timeout_us) {
  if (!supported_) [[unlikely]] return MertStatus::Unsupported;
  uint32_t target;
  {
    kernel::ScopedMutex guard(start_lock_);
    if (!__atomic_load_n(&outstanding_, __ATOMIC_ACQUIRE)) {
      // A new invalidation: its generation is published before it is marked outstanding, so the interrupt finishes this one.
      __atomic_store_n(&requested_, requested_ + 1, __ATOMIC_RELEASE);
      __atomic_store_n(&outstanding_, true, __ATOMIC_RELEASE);
      bump(started_);
      mmio_.write32(kMertInvalidate, kMertInvalidateValid);
    }
    target = __atomic_load_n(&requested_, __ATOMIC_ACQUIRE);   // join the outstanding one
  }
  const uint64_t start = time_.now_us();
  uint64_t step = kMertPollFirstUs;
  for (;;) {
    // Generations wrap: finished when completed_ has reached target.
    if (static_cast<int32_t>(__atomic_load_n(&completed_, __ATOMIC_ACQUIRE) - target) >= 0) return MertStatus::Ok;
    const uint64_t elapsed = time_.now_us() - start;
    if (elapsed >= timeout_us) [[unlikely]] return MertStatus::TimedOut;
    const uint64_t left = timeout_us - elapsed;
    time_.delay_us(step < left ? step : left);
    step = step * 2 < kMertPollMaxUs ? step * 2 : kMertPollMaxUs;
  }
}

}  // namespace hardware::intel_xe2
