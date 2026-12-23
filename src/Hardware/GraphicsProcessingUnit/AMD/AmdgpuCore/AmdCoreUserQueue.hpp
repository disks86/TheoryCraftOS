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

// The kernel side of user-mode queues (docs/Hardware/AMD/AmdgpuCore.md 10.11, AmdgpuCore.Uapi.md): the DRM_AMDGPU_USERQ request
// (`drm_amdgpu_userq_in`, 72 bytes) decoded from the caller's bytes and checked as the reference does (flags, IP type, SECURE, queue
// address and size, read and write pointers, the FREE form, the high-priority permission), the per-IP MQD input (`*_gfx11` structures)
// with its address ranges checked against the process VM, the doorbell inside its DOORBELL-domain buffer, the table that finds a queue
// from the doorbell index an end-of-pipe interrupt carries (lock-free readers, for the interrupt handler), the user fences (signalled
// when the fence slot reaches the write pointer) and the hang watchdog that a queue with pending fences arms.
//
// Building the MQD and adding the queue to the MES are the GFX family units' (the MQD layout) and AmdCoreMes's (ADD_QUEUE).
// Errors are the negative Linux errno values the ioctl returns.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace userq {
inline constexpr uint32_t kOpCreate = 1, kOpFree = 2;
inline constexpr uint32_t kFlagPriorityMask = 0x3, kFlagSecure = 1u << 2;
inline constexpr uint32_t kPriorityNormalLow = 0, kPriorityLow = 1, kPriorityNormalHigh = 2, kPriorityHigh = 3;
inline constexpr uint32_t kIpGfx = 0, kIpCompute = 1, kIpDma = 2;   // AMDGPU_HW_IP_*
inline constexpr uint32_t kInBytes = 72, kOutBytes = 8;
inline constexpr uint32_t kMqdGfxBytes = 16, kMqdSdmaBytes = 8, kMqdComputeBytes = 8;
inline constexpr uint64_t kMinQueueBytes = 4096;      // AMDGPU_GPU_PAGE_SIZE
inline constexpr uint64_t kEopBytes = 2048, kSdmaCsaBytes = 32;
inline constexpr uint64_t kDoorbellBytes = 8;         // doorbell_offset is in 64-bit units for every user-queue IP
inline constexpr uint64_t kInvalidOffset = 0x7FFF'FFFF'FFFF'FFFFull;   // AMDGPU_BO_INVALID_OFFSET (LONG_MAX)
inline constexpr int kEacces = -13, kEfault = -14, kEexist = -17, kEinval = -22, kEnospc = -28, kEnoent = -2;
}  // namespace userq

// drm_amdgpu_userq_in.
struct UserqIn {
  uint32_t op = 0, queue_id = 0, ip_type = 0, doorbell_handle = 0, doorbell_offset = 0, flags = 0;
  uint64_t queue_va = 0, queue_size = 0, rptr_va = 0, wptr_va = 0, mqd = 0, mqd_size = 0;
};
// Reads the structure from the bytes copied from user memory (false when fewer than 72 bytes were given).
[[nodiscard]] bool decode_userq_in(ConstByteView bytes, UserqIn& out);
// drm_amdgpu_userq_out: the queue ID and a zero pad word (false when `out` is shorter than 8 bytes).
[[nodiscard]] bool encode_userq_out(uint32_t queue_id, ByteView out);

// The checks of the request itself (op, flags, IP, SECURE, queue and pointer addresses; FREE with every other input zero), then, for
// CREATE, the high-priority permission (`privileged`: CAP_SYS_NICE or the DRM master). 0, kEinval or kEacces.
[[nodiscard]] int userq_check_request(const UserqIn& in, bool tmz, bool privileged);

// The doorbell: `doorbell_offset` (64-bit units) must leave a whole doorbell inside the DOORBELL-domain buffer of `buffer_bytes`.
[[nodiscard]] int userq_check_doorbell(uint32_t doorbell_offset, uint64_t buffer_bytes);

// The per-IP MQD input. `copied` is the `mqd_size` bytes copied from `mqd` (empty when the copy failed).
struct UserqMqdInput {
  uint64_t shadow_va = 0, csa_va = 0;   // GFX: both; SDMA: csa_va
  uint64_t eop_va = 0;                  // compute
};
[[nodiscard]] int userq_read_mqd(uint32_t ip_type, uint64_t mqd, uint64_t mqd_size, ConstByteView copied, UserqMqdInput& out);
// The bytes to copy for the MQD input of `ip_type` (0 for an IP without one): what `mqd_size` must be.
uint32_t userq_mqd_bytes(uint32_t ip_type);

// The process VM as the checks see it: whether the whole range [first, last] (addresses with the VA hole folded, 9.1) lies in one
// mapping that has a buffer behind it.
class IUserqAddressSpace {
 public:
  [[nodiscard]] virtual bool covered(uint64_t first, uint64_t last) = 0;
  // The VA-hole fold of 9.1 (the GMC hole mask of the process VM).
  virtual uint64_t fold(uint64_t va) const = 0;

 protected:
  constexpr IUserqAddressSpace() = default;
  ~IUserqAddressSpace() = default;
};
// One range check: a size of 0 or a range that wraps is refused.
[[nodiscard]] int userq_check_range(IUserqAddressSpace& vm, uint64_t va, uint64_t bytes);
// Every range of a CREATE: the ring (`queue_size`), the read and write pointers (8 bytes), and the per-IP areas (compute: EOP 2048;
// GFX: shadow and CSA of the sizes the GFX shadow-info query reports; SDMA: CSA 32).
struct UserqGfxShadowInfo {
  uint64_t shadow_bytes = 0, csa_bytes = 0;
};
[[nodiscard]] int userq_check_ranges(IUserqAddressSpace& vm, const UserqIn& in, const UserqMqdInput& mqd, const UserqGfxShadowInfo& gfx);

// --- the doorbell table ---------------------------------------------------------------------------------------------------------------------
// Doorbell index (the global index of the queue's doorbell) to queue ID. Lookups are lock-free and safe from the interrupt handler;
// insert and erase are serialized by an internal mutex. Open addressing with linear probing; erased slots become tombstones that a
// later insert reuses. Queue IDs are below 2^31.
class AmdCoreUserqTable {
 public:
  static constexpr uint32_t kCapacity = 1024;   // power of two; above the 512 gang contexts of the MES
  AmdCoreUserqTable() = default;
  AmdCoreUserqTable(const AmdCoreUserqTable&) = delete;
  AmdCoreUserqTable& operator=(const AmdCoreUserqTable&) = delete;

  // 0, kEexist (the doorbell is taken), kEnospc (full) or kEinval (an ID of 2^31 or more).
  [[nodiscard]] int insert(uint32_t doorbell, uint32_t queue_id);
  // True when the doorbell was there (and its queue ID was `queue_id`).
  bool erase(uint32_t doorbell, uint32_t queue_id);
  [[nodiscard]] Optional<uint32_t> find(uint32_t doorbell) const;
  uint32_t size() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE); }

 private:
  static uint32_t hash(uint32_t doorbell);
  uint64_t slots_[kCapacity] = {};
  uint32_t count_ = 0, used_ = 0;   // live entries; live + tombstones
  kernel::Mutex lock_;
};

// --- fences and the hang watchdog ---------------------------------------------------------------------------------------------------------
// A user fence (USERQ_SIGNAL): it signals when the 64-bit fence slot (the queue's monotonic read pointer in dwords) is at or past the
// write pointer read when the fence was made.
constexpr bool userq_fence_signaled(uint64_t slot_value, uint64_t target) { return slot_value >= target; }

// Per queue: the highest fence target requested and the watchdog deadline. request() is USERQ_SIGNAL; on_fence_interrupt() is the
// end-of-pipe interrupt of the queue (restarts the watchdog while fences are still pending, stops it when none are); expired() is the
// watchdog's check (true: start the reset of 15 for this queue). Thread- and interrupt-safe (atomics only).
class AmdCoreUserqFences {
 public:
  // `timeout_us`: the job time-out of the queue's IP type (GFX, compute or SDMA; 10.6).
  explicit AmdCoreUserqFences(uint64_t timeout_us) : timeout_us_(timeout_us) {}
  // A fence for the write pointer `wptr`; arms the watchdog if it is not running. Returns the target.
  uint64_t request(uint64_t wptr, uint64_t now_us);
  // Returns 1 while fences are pending after `slot_value` (the watchdog restarted), 0 when none are (stopped).
  int on_fence_interrupt(uint64_t slot_value, uint64_t now_us);
  // The hang interrupt of the queue (a reset interrupt naming its PASID and doorbell): arms the watchdog.
  void on_reset_interrupt(uint64_t now_us);
  bool expired(uint64_t now_us) const;
  bool armed() const { return __atomic_load_n(&deadline_us_, __ATOMIC_ACQUIRE) != 0; }
  uint64_t highest_target() const { return __atomic_load_n(&highest_, __ATOMIC_ACQUIRE); }

 private:
  void arm(uint64_t now_us);
  uint64_t timeout_us_;
  uint64_t highest_ = 0;
  uint64_t deadline_us_ = 0;   // 0: not armed
};

}  // namespace hardware::amd_core
