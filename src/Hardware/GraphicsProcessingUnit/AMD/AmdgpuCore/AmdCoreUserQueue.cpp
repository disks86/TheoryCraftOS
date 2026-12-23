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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserQueue.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_core {

using namespace userq;

bool decode_userq_in(ConstByteView bytes, UserqIn& out) {
  ByteReader r(bytes);
  UserqIn in;
  in.op = r.le32();
  in.queue_id = r.le32();
  in.ip_type = r.le32();
  in.doorbell_handle = r.le32();
  in.doorbell_offset = r.le32();
  in.flags = r.le32();
  in.queue_va = r.le64();
  in.queue_size = r.le64();
  in.rptr_va = r.le64();
  in.wptr_va = r.le64();
  in.mqd = r.le64();
  in.mqd_size = r.le64();
  if (!r.ok()) [[unlikely]] return false;
  out = in;
  return true;
}

bool encode_userq_out(uint32_t queue_id, ByteView out) {
  if (out.size() < kOutBytes) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(queue_id >> (8 * i));
  for (uint32_t i = 4; i < kOutBytes; ++i) out[i] = 0;
  return true;
}

int userq_check_request(const UserqIn& in, bool tmz, bool privileged) {
  if (in.op == kOpFree) {
    const bool clean = (in.ip_type | in.doorbell_handle | in.doorbell_offset | in.flags) == 0 &&
                       (in.queue_va | in.queue_size | in.rptr_va | in.wptr_va | in.mqd | in.mqd_size) == 0;
    return clean ? 0 : kEinval;
  }
  if (in.op != kOpCreate) [[unlikely]] return kEinval;
  if ((in.flags & ~(kFlagPriorityMask | kFlagSecure)) != 0) [[unlikely]] return kEinval;
  const bool gfx_or_compute = in.ip_type == kIpGfx || in.ip_type == kIpCompute;
  if (!gfx_or_compute && in.ip_type != kIpDma) [[unlikely]] return kEinval;
  if ((in.flags & kFlagSecure) != 0 && !gfx_or_compute && !tmz) [[unlikely]] return kEinval;
  if (in.queue_va == kInvalidOffset || in.queue_va == 0 || in.queue_size == 0) [[unlikely]] return kEinval;
  if ((in.queue_size & (in.queue_size - 1)) != 0) [[unlikely]] return kEinval;
  if (in.queue_size < kMinQueueBytes) [[unlikely]] return kEinval;
  if (in.wptr_va == 0 || in.rptr_va == 0) [[unlikely]] return kEinval;
  if (((in.wptr_va | in.rptr_va) & 7) != 0) [[unlikely]] return kEinval;
  if ((in.flags & kFlagPriorityMask) == kPriorityHigh && !privileged) [[unlikely]] return kEacces;
  return 0;
}

int userq_check_doorbell(uint32_t doorbell_offset, uint64_t buffer_bytes) {
  // doorbell_offset * 8 + 8 <= size, without overflow (the offset is 32-bit, so the product fits in 64 bits).
  const uint64_t end = uint64_t{doorbell_offset} * kDoorbellBytes + kDoorbellBytes;
  if (end > buffer_bytes) [[unlikely]] return kEinval;
  return 0;
}

uint32_t userq_mqd_bytes(uint32_t ip_type) {
  switch (ip_type) {
    case kIpGfx: return kMqdGfxBytes;
    case kIpCompute: return kMqdComputeBytes;
    case kIpDma: return kMqdSdmaBytes;
    default: return 0;
  }
}

int userq_read_mqd(uint32_t ip_type, uint64_t mqd, uint64_t mqd_size, ConstByteView copied, UserqMqdInput& out) {
  const uint32_t want = userq_mqd_bytes(ip_type);
  if (want == 0 || mqd_size != want) [[unlikely]] return kEinval;
  // GFX and SDMA refuse a null pointer as invalid; compute finds out when the copy fails.
  if (mqd == 0 && ip_type != kIpCompute) [[unlikely]] return kEinval;
  if (copied.size() < want) [[unlikely]] return kEfault;
  ByteReader r(copied);
  UserqMqdInput in;
  switch (ip_type) {
    case kIpGfx:
      in.shadow_va = r.le64();
      in.csa_va = r.le64();
      break;
    case kIpDma: in.csa_va = r.le64(); break;
    default: in.eop_va = r.le64(); break;
  }
  if (!r.ok()) [[unlikely]] return kEfault;
  out = in;
  return 0;
}

int userq_check_range(IUserqAddressSpace& vm, uint64_t va, uint64_t bytes) {
  if (bytes == 0) [[unlikely]] return kEinval;
  const uint64_t first = vm.fold(va);
  uint64_t last = 0;
  if (__builtin_add_overflow(first, bytes - 1, &last)) [[unlikely]] return kEinval;
  return vm.covered(first, last) ? 0 : kEinval;
}

int userq_check_ranges(IUserqAddressSpace& vm, const UserqIn& in, const UserqMqdInput& mqd, const UserqGfxShadowInfo& gfx) {
  if (userq_check_range(vm, in.queue_va, in.queue_size) != 0 || userq_check_range(vm, in.rptr_va, 8) != 0 ||
      userq_check_range(vm, in.wptr_va, 8) != 0) [[unlikely]] {
    return kEinval;
  }
  switch (in.ip_type) {
    case kIpCompute: return userq_check_range(vm, mqd.eop_va, kEopBytes);
    case kIpGfx: {
      const int shadow = userq_check_range(vm, mqd.shadow_va, gfx.shadow_bytes);
      if (shadow != 0) [[unlikely]] return shadow;
      return userq_check_range(vm, mqd.csa_va, gfx.csa_bytes);
    }
    case kIpDma: return userq_check_range(vm, mqd.csa_va, kSdmaCsaBytes);
    default: return kEinval;
  }
}

// --- the doorbell table ---------------------------------------------------------------------------------------------------------------------
// A slot: 0 empty, kTombstone erased, otherwise kLive | queue_id << 32 | doorbell.

namespace {
constexpr uint64_t kLive = 1ull << 63;
constexpr uint64_t kTombstone = ~0ull;   // (kLive set, ID 0x7FFFFFFF, doorbell 0xFFFFFFFF: never a live entry since IDs are < 2^31 - 1)
constexpr uint32_t kMask = AmdCoreUserqTable::kCapacity - 1;
constexpr bool live(uint64_t slot) { return slot != 0 && slot != kTombstone; }
}  // namespace

uint32_t AmdCoreUserqTable::hash(uint32_t doorbell) { return (doorbell * 0x9E3779B1u) >> 22; }   // top 10 bits: 1024 slots

int AmdCoreUserqTable::insert(uint32_t doorbell, uint32_t queue_id) {
  if (queue_id >= 0x7FFF'FFFFu) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(lock_);
  uint32_t free_slot = kCapacity;
  uint32_t i = hash(doorbell);
  for (uint32_t probe = 0; probe < kCapacity; ++probe, i = (i + 1) & kMask) {
    const uint64_t slot = __atomic_load_n(&slots_[i], __ATOMIC_RELAXED);
    if (slot == 0) {
      if (free_slot == kCapacity) free_slot = i;
      break;
    }
    if (slot == kTombstone) {
      if (free_slot == kCapacity) free_slot = i;
      continue;
    }
    if (static_cast<uint32_t>(slot) == doorbell) [[unlikely]] return kEexist;
  }
  if (free_slot == kCapacity) [[unlikely]] return kEnospc;
  const bool was_empty = __atomic_load_n(&slots_[free_slot], __ATOMIC_RELAXED) == 0;
  // Keep one empty slot so that a lookup always ends.
  if (was_empty && used_ + 1 >= kCapacity) [[unlikely]] return kEnospc;
  __atomic_store_n(&slots_[free_slot], kLive | uint64_t{queue_id} << 32 | doorbell, __ATOMIC_RELEASE);
  used_ += was_empty ? 1 : 0;
  __atomic_store_n(&count_, count_ + 1, __ATOMIC_RELEASE);
  return 0;
}

bool AmdCoreUserqTable::erase(uint32_t doorbell, uint32_t queue_id) {
  kernel::ScopedMutex guard(lock_);
  uint32_t i = hash(doorbell);
  for (uint32_t probe = 0; probe < kCapacity; ++probe, i = (i + 1) & kMask) {
    const uint64_t slot = __atomic_load_n(&slots_[i], __ATOMIC_RELAXED);
    if (slot == 0) return false;
    if (!live(slot) || static_cast<uint32_t>(slot) != doorbell) continue;
    if (static_cast<uint32_t>(slot >> 32 & 0x7FFF'FFFFu) != queue_id) [[unlikely]] return false;
    __atomic_store_n(&slots_[i], kTombstone, __ATOMIC_RELEASE);
    __atomic_store_n(&count_, count_ - 1, __ATOMIC_RELEASE);
    return true;
  }
  return false;
}

Optional<uint32_t> AmdCoreUserqTable::find(uint32_t doorbell) const {
  uint32_t i = hash(doorbell);
  for (uint32_t probe = 0; probe < kCapacity; ++probe, i = (i + 1) & kMask) {
    const uint64_t slot = __atomic_load_n(&slots_[i], __ATOMIC_ACQUIRE);
    if (slot == 0) return {};
    if (live(slot) && static_cast<uint32_t>(slot) == doorbell) return static_cast<uint32_t>(slot >> 32 & 0x7FFF'FFFFu);
  }
  return {};
}

// --- fences and the watchdog ------------------------------------------------------------------------------------------------------------------

void AmdCoreUserqFences::arm(uint64_t now_us) {
  const uint64_t deadline = now_us + timeout_us_;
  __atomic_store_n(&deadline_us_, deadline == 0 ? 1 : deadline, __ATOMIC_RELEASE);
}

uint64_t AmdCoreUserqFences::request(uint64_t wptr, uint64_t now_us) {
  uint64_t seen = __atomic_load_n(&highest_, __ATOMIC_ACQUIRE);
  while (seen < wptr && !__atomic_compare_exchange_n(&highest_, &seen, wptr, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
  }
  uint64_t expected = 0;
  const uint64_t deadline = now_us + timeout_us_;
  (void)__atomic_compare_exchange_n(&deadline_us_, &expected, deadline == 0 ? 1 : deadline, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  return wptr;
}

int AmdCoreUserqFences::on_fence_interrupt(uint64_t slot_value, uint64_t now_us) {
  if (userq_fence_signaled(slot_value, __atomic_load_n(&highest_, __ATOMIC_ACQUIRE))) {
    __atomic_store_n(&deadline_us_, 0, __ATOMIC_RELEASE);
    return 0;
  }
  arm(now_us);
  return 1;
}

void AmdCoreUserqFences::on_reset_interrupt(uint64_t now_us) { arm(now_us); }

bool AmdCoreUserqFences::expired(uint64_t now_us) const {
  const uint64_t deadline = __atomic_load_n(&deadline_us_, __ATOMIC_ACQUIRE);
  return deadline != 0 && now_us >= deadline;
}

}  // namespace hardware::amd_core
