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

// The Radeon GEM buffer requests (docs/Hardware/AMD/RadeonKmsCore.md section 17, the Uapi companion's structure layouts): GEM_INFO,
// GEM_CREATE, GEM_USERPTR, GEM_MMAP, GEM_SET_DOMAIN, GEM_WAIT_IDLE, GEM_BUSY, GEM_SET_TILING, GEM_GET_TILING, GEM_OP, the two that
// have no function (GEM_PREAD, GEM_PWRITE), and the generic handle close; GEM_VA's checks are AmdRadeonInfo's gem_va_check.
//
// This object owns the buffer objects and every client's handle table: the checks of each request, the order they run in, the errno
// each failure gives, the size and alignment rounding, the VRAM-to-GTT retry, the flag masking of each chip and platform, the 30 s
// fence waits, the lockup handling (-EDEADLK: reset the GPU, then -EAGAIN), and lowest-free handle numbers from 1. Placing the
// backing store, its fences and the mmap offset are the memory manager's (IAmdRadeonGemBackend), which the family unit builds over
// AmdRadeonMemory and its TTM-like placement.
//
// Requests from any number of threads: one kernel::Mutex guards the tables; the fence waits and every backend call run outside it,
// with a reference held on the object, so a handle closed meanwhile frees the object only when the last request on it ends.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

namespace gem {
// Negative errno values the requests return (Linux numbering).
inline constexpr int32_t kOk = 0, kEPERM = -1, kENOENT = -2, kEINTR = -4, kEAGAIN = -11, kENOMEM = -12, kEACCES = -13,
                         kEBUSY = -16, kEINVAL = -22, kENOSPC = -28, kEDEADLK = -35, kERESTARTSYS = -512;
inline constexpr uint32_t kDomainCpu = 0x1, kDomainGtt = 0x2, kDomainVram = 0x4, kDomainMask = 0x7;
inline constexpr uint32_t kFlagGttUc = 0x2, kFlagGttWc = 0x4;
inline constexpr uint32_t kUserptrReadonly = 0x1, kUserptrAnononly = 0x2, kUserptrValidate = 0x4, kUserptrRegister = 0x8,
                          kUserptrKnown = 0xf;
inline constexpr uint32_t kOpGetInitialDomain = 0, kOpSetInitialDomain = 1;
inline constexpr uint64_t kPageBytes = 4096;
inline constexpr uint32_t kWaitTimeoutMs = 30000;        // 30 * HZ in the reference
inline constexpr uint32_t kMaxHandle = 0x7fffffff;       // handles are 1 to INT_MAX
}  // namespace gem

// The sizes the requests report and limit with (read at every request: pinning moves them).
struct GemMemoryState {
  uint64_t gtt_size = 0, gart_pin_size = 0;         // the GTT aperture and what is pinned in it
  uint64_t vram_manager_size = 0;                   // the VRAM the placement manager hands out
  uint64_t visible_vram_size = 0, vram_pin_size = 0;
};

// What the platform allows for CPU mappings of GTT memory (radeon_bo_create's masking).
struct GemPlatform {
  bool x86_32 = false;             // 32-bit x86: write-combined and uncached GTT mappings are refused
  bool x86_without_pat = false;    // x86 without PAT: the same
  bool can_write_combine = true;   // other architectures: false clears the write-combined flag only
  uint8_t address_tag_bits = 0;    // top bits of a user address that carry a tag (arm64 top-byte ignore: 8); cleared before use
};

// Which fences a wait covers: Read = the kernel, write and read fences (DMA_RESV_USAGE_READ); All = also the bookkeeping ones.
enum class GemFenceUsage : uint8_t { Read, All };

class IAmdRadeonGemBackend {
 public:
  virtual GemMemoryState memory_state() = 0;
  // Backing store of `size` bytes (a page multiple) aligned to `alignment` (a page multiple) placed in `domain` (one or more of the
  // three domains; 0 is system memory), with the masked creation flags. 0, or a negative errno (-ENOMEM no room, -EDEADLK the GPU
  // locked up, -ERESTARTSYS interrupted).
  [[nodiscard]] virtual int32_t create(uint64_t size, uint64_t alignment, uint32_t domain, uint32_t flags, uint64_t* backing) = 0;
  // Attach the user range to a CPU-domain object (radeon_ttm_tt_set_userptr), install the MMU notifier, place it in `domain`.
  [[nodiscard]] virtual int32_t set_userptr(uint64_t backing, uint64_t address, uint32_t flags) = 0;
  [[nodiscard]] virtual int32_t register_notifier(uint64_t backing, uint64_t address) = 0;
  [[nodiscard]] virtual int32_t validate(uint64_t backing, uint32_t domain) = 0;
  virtual void release(uint64_t backing) = 0;
  virtual uint64_t mmap_offset(uint64_t backing) = 0;
  // The GEM domain of the current placement (VRAM, GTT or CPU; 0 for none).
  virtual uint32_t placement(uint64_t backing) = 0;
  // dma_resv_wait_timeout: > 0 the fences signalled, 0 the time ran out, < 0 an errno (-ERESTARTSYS: a signal).
  virtual int64_t wait(uint64_t backing, GemFenceUsage usage, uint32_t timeout_ms) = 0;
  virtual bool signaled(uint64_t backing, GemFenceUsage usage) = 0;
  virtual bool prime_shared(uint64_t backing) = 0;      // exported as a dma-buf
  // The family's mmio_hdp_flush (false: the family has none).
  virtual bool hdp_flush() = 0;
  // radeon_gpu_reset for a request that saw -EDEADLK: 0 when the GPU was reset.
  [[nodiscard]] virtual int32_t gpu_reset() = 0;

 protected:
  IAmdRadeonGemBackend() = default;
  ~IAmdRadeonGemBackend() = default;
};

// 17: the creation flags a buffer keeps on this chip and platform (non-PCIe GART is snooped; RV610 to RV635 hang on write-combined GTT).
uint32_t gem_effective_flags(const AmdRadeonChip& chip, const GemPlatform& platform, uint32_t flags);
// 17: whether the Evergreen tiling fields of `tiling_flags` are allowed (bank width, bank height and macro-tile aspect 0, 1, 2, 4 or 8;
// tile split and stencil tile split at most 6). Always true before Evergreen.
bool gem_tiling_valid(const AmdRadeonChip& chip, uint32_t tiling_flags);

// A copy of what the object table knows of a handle (for the CS relocations and the family unit's logs).
struct GemObjectView {
  uint64_t backing = 0, size = 0;
  uint32_t initial_domain = 0, flags = 0, tiling_flags = 0, pitch = 0;
  bool userptr = false;
};

class AmdRadeonGem {
 public:
  AmdRadeonGem(allocators::IAllocator& allocator, const AmdRadeonChip& chip, const GemPlatform& platform, IAmdRadeonGemBackend& backend)
      : chip_(chip), platform_(platform), backend_(backend), objects_(allocator), handles_(allocator), clients_(allocator) {}
  AmdRadeonGem(const AmdRadeonGem&) = delete;
  AmdRadeonGem& operator=(const AmdRadeonGem&) = delete;
  ~AmdRadeonGem();

  // One request: `command` is the DRM_RADEON_* number (0x1c to 0x2d), `args` the request structure, read and then written back in
  // place (the DRM dispatch copies it back whatever the result, and zero-extends a shorter user structure). `client` is the open file
  // (never 0). Returns 0 or a negative errno; a command that is no GEM buffer request, or `args` shorter than its structure, is -EINVAL.
  [[nodiscard]] int32_t request(uint32_t command, ByteView args, uint64_t client);

  [[nodiscard]] int32_t info(ByteView args);
  [[nodiscard]] int32_t create(ByteView args, uint64_t client);
  [[nodiscard]] int32_t userptr(ByteView args, uint64_t client);
  [[nodiscard]] int32_t mmap(ByteView args, uint64_t client);
  [[nodiscard]] int32_t set_domain(ByteView args, uint64_t client);
  [[nodiscard]] int32_t wait_idle(ByteView args, uint64_t client);
  [[nodiscard]] int32_t busy(ByteView args, uint64_t client);
  [[nodiscard]] int32_t set_tiling(ByteView args, uint64_t client);
  [[nodiscard]] int32_t get_tiling(ByteView args, uint64_t client);
  [[nodiscard]] int32_t op(ByteView args, uint64_t client);

  // DRM_IOCTL_GEM_CLOSE: -EINVAL for a handle the client does not have.
  [[nodiscard]] int32_t close_handle(uint64_t client, uint32_t handle);
  // The client closed the device: every handle it holds is closed.
  void forget_client(uint64_t client);
  // A copy of the object behind a handle; false if the client has no such handle.
  [[nodiscard]] bool describe(uint64_t client, uint32_t handle, GemObjectView* out);

  uint64_t live_objects() const;
  uint64_t live_handles() const;

 private:
  struct Object {
    uint64_t backing = 0, size = 0;
    uint32_t initial_domain = 0, flags = 0, tiling_flags = 0, pitch = 0;
    uint32_t references = 0;      // handles plus requests running on it
    bool userptr = false;
  };
  struct Client {
    uint32_t index = 0;           // the upper half of the handle keys
    uint32_t lowest_free = 1;     // no handle below this is free
    uint32_t count = 0;
  };
  static uint64_t key(uint32_t client_index, uint32_t handle) { return uint64_t{client_index} << 32 | handle; }

  // Under lock_: a new object holding one reference, or null.
  Object* new_object_locked(uint64_t backing, uint64_t size, uint32_t initial_domain, uint32_t flags, bool userptr);
  // Takes a reference on the object behind (client, handle); null if there is none.
  Object* acquire(uint64_t client, uint32_t handle);
  // Drops a reference; the last one frees the object and releases its backing.
  void release(Object* object);
  // A handle for `object` (the client gets one if it has none yet); the handle holds the creation's reference. 0 or an errno.
  [[nodiscard]] int32_t add_handle(uint64_t client, Object* object, uint32_t* handle);
  [[nodiscard]] int32_t create_object(uint64_t size, uint64_t alignment, uint32_t domain, uint32_t flags, bool userptr, Object** out);
  [[nodiscard]] int32_t handle_lockup(int32_t result);

  AmdRadeonChip chip_;
  GemPlatform platform_;
  IAmdRadeonGemBackend& backend_;
  mutable kernel::Mutex lock_;
  Hive<Object> objects_;
  Dictionary<uint64_t, Object*> handles_;
  Dictionary<uint64_t, Client> clients_;
  uint64_t next_client_index_ = 1;
};

}  // namespace hardware::amd_radeon
