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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcActivity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t page_align(uint32_t v) { return (v + 4095) & ~4095u; }
constexpr uint32_t kMetaTscFrequency = 0, kMetaGlobalChange = 2;   // (dword 1: lag_latency_usec, not needed here)
}  // namespace

uint64_t uc_gpm_timestamp(driver::IRegisterSpace& gt) {
  const uint32_t low = gt.read32(kUcMiscStatus0);
  const uint32_t high = gt.read32(kUcMiscStatus0 + 4);
  const uint32_t ctc_shift = (gt.read32(kUcRpmConfig0) >> 1) & 3;
  return (uint64_t{high} << 32 | low) >> (3 - ctc_shift);
}

UcActivityStatus UcEngineActivity::enable(uint32_t functions) {
  if (functions > kUcMaxActivityFunctions) [[unlikely]] return UcActivityStatus::BadArgument;
  const uint32_t count = functions ? functions : 1;
  kernel::ScopedMutex guard(mutex_);
  if (memory_.valid() && count != functions_) {
    memory_.release();
    words_ = UcSharedDwords();
  }
  const uint32_t activity_offset = page_align(count * kUcActivityMetadataBytes);
  const uint64_t bytes = activity_offset + uint64_t{count} * kUcActivityBytes;
  if (!memory_.valid()) {
    if (!memory_.allocate(ggtt_, bytes, UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcActivityStatus::OutOfMemory;
    words_ = UcSharedDwords(memory_.cpu().first(bytes));
  }
  functions_ = count;
  activity_offset_ = activity_offset;
  words_.fill(0, bytes / 4, 0);
  for (Cached& c : cache_) c = Cached();
  UcSharedDwords::publish_fence();
  memory_.cpu_wrote(memory_.cpu().first(bytes));
  const uint32_t meta = static_cast<uint32_t>(memory_.ggtt()), activity = static_cast<uint32_t>(memory_.ggtt() + activity_offset);
  uint32_t message[6];
  uint32_t n = 0;
  if (functions == 0) {
    message[n++] = hxg_request(HxgType::Request, abi::kActionSetDeviceEngineActivityBuffer);
  } else {
    message[n++] = hxg_request(HxgType::Request, abi::kActionSetFunctionEngineActivityBuffer);
    message[n++] = functions;
  }
  message[n++] = meta;
  message[n++] = 0;
  message[n++] = activity;
  message[n++] = 0;
  UcCtReply reply;
  enabled_ = ct_.send_blocking(ArrayView<const uint32_t>(message, n), ArrayView<uint32_t>(), &reply) == UcCtStatus::Ok;
  return enabled_ ? UcActivityStatus::Ok : UcActivityStatus::Transport;
}

void UcEngineActivity::release() {
  kernel::ScopedMutex guard(mutex_);
  memory_.release();
  words_ = UcSharedDwords();
  enabled_ = false;
}

bool UcEngineActivity::locate(uint32_t function, uint8_t guc_class, uint8_t instance, uint32_t* entry_dword) const {
  if (!enabled_ || function >= functions_ || guc_class >= kUcActivityClasses || instance >= kUcActivityInstances) return false;
  const uint32_t index = uint32_t{guc_class} * kUcActivityInstances + instance;
  *entry_dword = (activity_offset_ + function * kUcActivityBytes + index * kUcActivityEntryBytes) / 4;
  return true;
}

UcEngineActivity::Cached UcEngineActivity::read_locked(uint32_t function, uint32_t entry_dword, uint32_t index) {
  memory_.device_wrote(words_.subview(function * (kUcActivityMetadataBytes / 4), kUcActivityMetadataBytes / 4).bytes());
  UcSharedDwords::consume_fence();
  const uint32_t global = words_.load(function * (kUcActivityMetadataBytes / 4) + kMetaGlobalChange);
  // Nothing changed since the entry was read: the cached copy is current (device-wide buffer only).
  if (function == 0 && cache_[index].seen_global != 0 && (global == 0 || global == cache_[index].seen_global)) return cache_[index];
  memory_.device_wrote(words_.subview(entry_dword, kUcActivityEntryBytes / 4).bytes());
  UcSharedDwords::consume_fence();
  Cached c;
  const uint32_t first = words_.load(entry_dword);
  c.change_num = static_cast<uint16_t>(first);
  c.quanta_ratio = static_cast<uint16_t>(first >> 16);
  c.last_update_tick = words_.load(entry_dword + 1);
  c.active_ticks = words_.load(entry_dword + 2) | uint64_t{words_.load(entry_dword + 3)} << 32;
  c.seen_global = global ? global : 1;
  if (function == 0) cache_[index] = c;
  return c;
}

UcActivityStatus UcEngineActivity::sample(uint32_t function, uint8_t guc_class, uint8_t instance, uint64_t gpm_now, UcActivitySample* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return UcActivityStatus::NotEnabled;
  uint32_t entry = 0;
  if (!locate(function, guc_class, instance, &entry)) [[unlikely]] return UcActivityStatus::BadArgument;
  const Cached c = read_locked(function, entry, uint32_t{guc_class} * kUcActivityInstances + instance);
  out->running = c.last_update_tick != 0;
  // A running engine's open interval: the low 32 bits of the GPM timestamp minus last_update_tick (wrapping).
  out->active_ticks = c.active_ticks + (out->running ? static_cast<uint32_t>(static_cast<uint32_t>(gpm_now) - c.last_update_tick) : 0u);
  out->quanta_ratio = c.quanta_ratio;
  return UcActivityStatus::Ok;
}

UcActivityStatus UcEngineActivity::total_ticks(uint32_t function, uint8_t guc_class, uint8_t instance, uint64_t elapsed_ns, uint64_t* ticks) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return UcActivityStatus::NotEnabled;
  uint32_t entry = 0;
  if (!locate(function, guc_class, instance, &entry)) [[unlikely]] return UcActivityStatus::BadArgument;
  const Cached c = read_locked(function, entry, uint32_t{guc_class} * kUcActivityInstances + instance);
  const uint32_t hz = words_.load(function * (kUcActivityMetadataBytes / 4) + kMetaTscFrequency);
  const unsigned __int128 scaled = static_cast<unsigned __int128>(elapsed_ns) * hz * c.quanta_ratio;
  *ticks = static_cast<uint64_t>(scaled / (static_cast<unsigned __int128>(1'000'000'000) * kUcQuantaRatioFull));
  return UcActivityStatus::Ok;
}

uint32_t UcEngineActivity::tsc_frequency_hz(uint32_t function) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_ || function >= functions_) return 0;
  memory_.device_wrote(words_.subview(function * (kUcActivityMetadataBytes / 4), kUcActivityMetadataBytes / 4).bytes());
  UcSharedDwords::consume_fence();
  return words_.load(function * (kUcActivityMetadataBytes / 4) + kMetaTscFrequency);
}

uint64_t UcEngineActivity::ticks_to_ns(uint32_t function, uint64_t ticks) {
  const uint32_t hz = tsc_frequency_hz(function);
  if (hz == 0) return 0;
  return static_cast<uint64_t>(static_cast<unsigned __int128>(ticks) * 1'000'000'000 / hz);
}

}  // namespace hardware::intel_uc
