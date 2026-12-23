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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWakelock.hpp"

namespace hardware::intel_display_skl {
namespace {

struct Range {
  uint32_t first, last;   // inclusive
};

// 6.5: powered off in every DC state (pipe interrupt registers; transcoders, ports, pipes, planes).
constexpr Range kAlways[] = {{0x44400, 0x4447F}, {0x60000, 0x7FFFF}};
// 6.5: also with DC5 or DC6 enabled.
constexpr Range kDc5Dc6[] = {
    {0x45500, 0x45500}, {0x457A0, 0x457B0}, {0x45504, 0x45504}, {0x45400, 0x4540C}, {0x454F0, 0x454F0},   // DC state, counters, wells
    {0x44300, 0x44300}, {0x44304, 0x44304}, {0x44F00, 0x44F00}, {0x44F04, 0x44F04}, {0x44FE8, 0x44FE8}, {0x45008, 0x45008},   // DBUF/MBUS
    {0x46070, 0x46070}, {0x46000, 0x46000}, {0x46008, 0x46008}, {0x6FA88, 0x6FA88}, {0x6FB88, 0x6FB88},   // CD clock
    {0x46430, 0x46430}, {0x46434, 0x46434}, {0x454A0, 0x454A0}, {0x42084, 0x42084}, {0x42088, 0x42088},   // chicken bits
    {0x46160, 0x46160}, {0x8F000, 0x8FFFF}, {0x45230, 0x45230},                                           // CMTG, DMC, PM demand
};
// 6.5: also with DC3CO enabled (instead of DC5/DC6).
constexpr Range kDc3co[] = {
    {0x454A0, 0x454A0}, {0x45504, 0x45504},
    {0x44300, 0x44300}, {0x44304, 0x44304}, {0x44F00, 0x44F00}, {0x44F04, 0x44F04}, {0x44FE8, 0x44FE8}, {0x45008, 0x45008},
    {0x46070, 0x46070}, {0x46000, 0x46000}, {0x46008, 0x46008}, {0x8F000, 0x8FFFF},
    // the first registers of each pipe's timing block (also inside the 0x60000-0x7FFFF range of kAlways)
    {0x70000, 0x70004}, {0x70014, 0x70018}, {0x71000, 0x71004}, {0x71014, 0x71018}, {0x72000, 0x72004}, {0x72014, 0x72018},
    {0x73000, 0x73004}, {0x73014, 0x73018}, {0x7B000, 0x7B004}, {0x7B014, 0x7B018}, {0x7C000, 0x7C004}, {0x7C014, 0x7C018},
};

template <uint32_t N>
bool in(const Range (&ranges)[N], uint64_t offset) {
  bool hit = false;
  for (const Range& r : ranges) hit |= (offset >= r.first) & (offset <= r.last);
  return hit;
}

}  // namespace

const char* wakelock_status_name(WakelockStatus status) {
  switch (status) {
    case WakelockStatus::Ok: return "ok";
    case WakelockStatus::AckTimeout: return "wakelock acknowledge timed out";
    case WakelockStatus::ReleaseTimeout: return "wakelock release timed out";
    case WakelockStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

WakelockDcMode wakelock_mode_of(uint32_t dc_state_en) {
  switch (dc_state_en & 3u) {
    case 1:
    case 2: return WakelockDcMode::Dc5Dc6;
    case 3: return WakelockDcMode::Dc3co;
    default: return WakelockDcMode::None;
  }
}

bool wakelock_covers(uint32_t offset, WakelockDcMode mode) {
  switch (mode) {
    case WakelockDcMode::None: return false;
    case WakelockDcMode::Dc5Dc6: return in(kAlways, offset) || in(kDc5Dc6, offset);
    case WakelockDcMode::Dc3co: return in(kAlways, offset) || in(kDc3co, offset);
  }
  return false;
}

WakelockDcMode IntelDisplaySklWakelock::mode() const {
  kernel::ScopedMutex hold(mutex_);
  return mode_;
}
bool IntelDisplaySklWakelock::held() const {
  kernel::ScopedMutex hold(mutex_);
  return held_;
}
uint32_t IntelDisplaySklWakelock::users() const {
  kernel::ScopedMutex hold(mutex_);
  return users_;
}

WakelockStatus IntelDisplaySklWakelock::take_locked() {
  // The register holds only REQ (written) and ACK (read-only) for the driver: it is written whole.
  r_.write32(kCtl, kReq);
  uint32_t last = 0;
  const bool acknowledged = r_.poll32(kCtl, kAck, kAck, time_, kAckTimeoutUs, 10, &last);
  if (!acknowledged || last == 0xFFFFFFFFu) [[unlikely]] {
    // Withdraw the request so that the DMC is not left half-woken.
    r_.write32(kCtl, 0);
    return last == 0xFFFFFFFFu ? WakelockStatus::DeviceNotAnswering : WakelockStatus::AckTimeout;
  }
  held_ = true;
  return WakelockStatus::Ok;
}

WakelockStatus IntelDisplaySklWakelock::release_locked() {
  r_.write32(kCtl, 0);
  held_ = false;
  uint32_t last = 0;
  if (!r_.poll32(kCtl, kAck, 0, time_, kAckTimeoutUs, 10, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? WakelockStatus::DeviceNotAnswering : WakelockStatus::ReleaseTimeout;
  }
  return WakelockStatus::Ok;
}

WakelockStatus IntelDisplaySklWakelock::before_dc_enable(uint32_t dc_state_en) {
  if (!use_) return WakelockStatus::Ok;
  const WakelockDcMode mode = wakelock_mode_of(dc_state_en);
  if (mode == WakelockDcMode::None) return WakelockStatus::Ok;
  kernel::ScopedMutex hold(mutex_);
  r_.update32(kCfg, kCfgEnable, kCfgEnable);
  mode_ = mode;
  if (users_ > 0 && !held_) return take_locked();
  return WakelockStatus::Ok;
}

WakelockStatus IntelDisplaySklWakelock::begin_dc_disable() {
  if (!use_) return WakelockStatus::Ok;
  kernel::ScopedMutex hold(mutex_);
  if (mode_ == WakelockDcMode::None || disable_user_) return WakelockStatus::Ok;
  if (!held_) {
    const WakelockStatus status = take_locked();
    if (status != WakelockStatus::Ok) [[unlikely]] return status;
  }
  ++users_;
  disable_user_ = true;
  return WakelockStatus::Ok;
}

WakelockStatus IntelDisplaySklWakelock::end_dc_disable() {
  if (!use_) return WakelockStatus::Ok;
  kernel::ScopedMutex hold(mutex_);
  if (disable_user_) {
    --users_;
    disable_user_ = false;
  }
  WakelockStatus status = WakelockStatus::Ok;
  // Release first (allowed with users outstanding), then clear ENABLE.
  if (held_) status = release_locked();
  mode_ = WakelockDcMode::None;
  r_.update32(kCfg, kCfgEnable, 0);
  return status;
}

WakelockStatus IntelDisplaySklWakelock::get() {
  if (!use_) return WakelockStatus::Ok;
  kernel::ScopedMutex hold(mutex_);
  if (mode_ != WakelockDcMode::None && !held_) {
    const WakelockStatus status = take_locked();
    if (status != WakelockStatus::Ok) [[unlikely]] return status;
  }
  ++users_;
  return WakelockStatus::Ok;
}

WakelockStatus IntelDisplaySklWakelock::get_if_covered(uint64_t offset, bool* counted) {
  *counted = false;
  if (!use_) return WakelockStatus::Ok;
  kernel::ScopedMutex hold(mutex_);
  if (offset > 0xFFFFFFFFu || !wakelock_covers(uint32_t(offset), mode_)) return WakelockStatus::Ok;
  if (!held_) {
    const WakelockStatus status = take_locked();
    if (status != WakelockStatus::Ok) [[unlikely]] return status;
  }
  ++users_;
  *counted = true;
  return WakelockStatus::Ok;
}

WakelockStatus IntelDisplaySklWakelock::put() {
  if (!use_) return WakelockStatus::Ok;
  kernel::ScopedMutex hold(mutex_);
  if (users_ == 0) [[unlikely]] return WakelockStatus::Ok;   // an unbalanced put: nothing to drop
  --users_;
  if (users_ == 0 && held_) return release_locked();
  return WakelockStatus::Ok;
}

bool IntelDisplaySklWakelockedRegisters::wake(uint64_t offset) {
  bool counted = false;
  if (wakelock_.get_if_covered(offset, &counted) != WakelockStatus::Ok) [[unlikely]] {
    __atomic_fetch_add(&wake_failures_, 1, __ATOMIC_RELAXED);
  }
  return counted;
}

void IntelDisplaySklWakelockedRegisters::sleep(bool counted) {
  if (counted && wakelock_.put() != WakelockStatus::Ok) [[unlikely]] __atomic_fetch_add(&wake_failures_, 1, __ATOMIC_RELAXED);
}

uint64_t IntelDisplaySklWakelockedRegisters::read(uint64_t offset, uint8_t bytes) {
  const bool counted = wake(offset);
  const uint64_t value = raw_.read(offset, bytes);
  sleep(counted);
  return value;
}

void IntelDisplaySklWakelockedRegisters::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  const bool counted = wake(offset);
  raw_.write(offset, bytes, value);
  sleep(counted);
}

}  // namespace hardware::intel_display_skl
