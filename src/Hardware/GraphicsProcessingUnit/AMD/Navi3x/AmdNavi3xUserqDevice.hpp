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

// The device side of GC 11 user queues (M2; Navi3x.md 17.2, 14.4, 15.4, AmdgpuCore.md 10.11): what every process's
// amd_core::AmdCoreUserqManager shares on one GPU.
//
//   - AmdNavi3xUserqPool: the GTT pages of the queues' MQDs and the process and gang context pages. The kernel memory hands out at most
//     AmdNavi3xMemory::kMaxBuffers buffers, so the pool takes chunks of kChunkPages pages from it (at most kMaxChunks, enough for the
//     512 gangs of the MES and 128 processes) and gives out runs of whole pages inside a chunk, zeroed, lowest first. A chunk that becomes
//     empty goes back to the kernel memory;
//   - the seq64 area (AmdCoreSeq64, 2 MiB of 64-bit fence slots in one GTT buffer at the reserved VA of a 48-bit process VM, 9.1);
//   - amd_core::AmdCoreUserqDevice over it (the doorbell table of the end-of-pipe interrupt, the MES context indices, the registry the
//     watchdog walks), and the amd_core::IUserqMes of every manager: ADD_QUEUE / REMOVE_QUEUE through amd_core::AmdCoreMesUserq over the
//     MES block's current AmdCoreMes. The MES block rebuilds its AmdCoreMes on every suspend / resume and every full reset, so the
//     device holds no fixed reference: the instance sets it (set_mes) and holds MES traffic off for a whole recovery (pause_mes, then
//     resume_mes with the new one), so a create or free during a reset waits for it. Without a MES a call fails with ENODEV;
//   - the interrupt side (IUserQueueInterrupts, which AmdNavi3xInterrupts calls from its IH thread): a CP end-of-pipe interrupt of a user
//     queue (src_data[0] = its doorbell offset, 14.4) and an SDMA fence interrupt (doorbell = SDMA0_QUEUE0_DOORBELL_OFFSET >> 2) signal
//     that queue's fences;
//   - the hang side: check_watchdog() reads the watchdog of every queue, and a queue without progress within its job time-out, or a queue
//     that could not be removed from the MES (request_reset()), leaves a reset request that the instance turns into the full reset of 15.4
//     (amd_core::RecoveryTrigger::kUserQueueHang: a hung user queue goes straight to the full reset);
//   - AmdNavi3xUserqPlatform: the device half of amd_core::IUserqPlatform (the MQD sizes and builder of AmdNavi3xUserq, the shadow
//     info, GTT from the pool, the reset request). The process half (the process VM, user copies, the GEM doorbell buffer, the
//     write-pointer page's GART binding) belongs to the render-node file, which is not built yet (status file R14).
//
// Locking: the pool takes its own mutex around its chunk table (it calls the kernel memory, which locks its own, under it: pool, then
// memory). AmdCoreUserqDevice locks itself. The request flags are atomics. init() and fini() run on the device's bring-up thread. Every
// process's manager must be gone before fini() (which refuses while a queue is registered) and before the object is destroyed (the
// destructor releases everything: the render-node files hold the device, so they are closed before it stops).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSeq64.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqManager.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xUserq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

// GTT pages for the user queues' kernel buffers.
class AmdNavi3xUserqPool {
 public:
  static constexpr uint32_t kChunkPages = 64;
  static constexpr uint32_t kMaxChunks = 20;
  explicit AmdNavi3xUserqPool(AmdNavi3xMemory& memory) : memory_(memory) {}
  ~AmdNavi3xUserqPool() { release_all(); }
  AmdNavi3xUserqPool(const AmdNavi3xUserqPool&) = delete;
  AmdNavi3xUserqPool& operator=(const AmdNavi3xUserqPool&) = delete;

  // `bytes` (1 to kChunkPages pages) of zeroed GTT, page aligned. False: a size of 0 or above a chunk, every chunk full and no new chunk
  // (kMaxChunks reached, or the kernel memory refused).
  [[nodiscard]] bool allocate(uint64_t bytes, amd_core::UserqBuffer* out);
  // Gives the pages back; a buffer this pool did not hand out (or already gave back) is ignored and counted in stray_frees().
  void free(const amd_core::UserqBuffer& buffer);
  // Every chunk back to the kernel memory (the buffers handed out become invalid).
  void release_all();
  uint32_t pages_used() const;
  uint32_t chunks() const;
  uint32_t stray_frees() const { return __atomic_load_n(&stray_, __ATOMIC_RELAXED); }

 private:
  struct Chunk {
    GttBuffer buffer;
    uint64_t used = 0;   // a bit per page
  };
  static uint64_t run_mask(uint32_t pages) { return pages >= 64 ? ~uint64_t{0} : (uint64_t{1} << pages) - 1; }
  [[nodiscard]] bool take(uint32_t chunk, uint32_t pages, amd_core::UserqBuffer* out);

  AmdNavi3xMemory& memory_;
  mutable kernel::Mutex lock_;
  Chunk chunks_[kMaxChunks];
  uint32_t stray_ = 0;
};

enum class UserqDeviceStatus : uint8_t {
  kOk,
  kNotReady,   // the kernel memory has not been initialised
  kNoMemory,   // the seq64 buffer or an object could not be allocated
  kBusy,       // init() while ready, or fini() while queues are registered
};
const char* userq_device_status_name(UserqDeviceStatus status);

struct UserqDeviceConfig {
  bool context_indices = false;   // the MES firmware keeps the contexts (MesBlockConfig::firmware_contexts)
  uint8_t va_bits = 48;           // the process VM width (9.1): the seq64 area's reserved VA
};

class AmdNavi3xUserqDevice final : public IUserQueueInterrupts, private amd_core::IUserqMes {
 public:
  // `mes` the running MES (null: none yet, set_mes later).
  AmdNavi3xUserqDevice(allocators::IAllocator& allocator, AmdNavi3xMemory& memory, amd_core::AmdCoreMes* mes, driver::ITimeSource& time,
                       const UserqDeviceConfig& config);
  ~AmdNavi3xUserqDevice();
  AmdNavi3xUserqDevice(const AmdNavi3xUserqDevice&) = delete;
  AmdNavi3xUserqDevice& operator=(const AmdNavi3xUserqDevice&) = delete;

  // The seq64 buffer and the shared objects. `defaults`: the register values the descriptors take (read once the GC runs).
  [[nodiscard]] UserqDeviceStatus init(const UserqRegisterDefaults& defaults);
  // Gives everything back. kBusy (nothing released) while a queue is still registered.
  [[nodiscard]] UserqDeviceStatus fini();
  bool ready() const { return core_.get() != nullptr; }

  // What a process's AmdCoreUserqManager is built over (valid while ready()).
  amd_core::AmdCoreUserqDevice& core() { return *core_; }
  amd_core::IUserqMes& mes() { return *this; }

  // The MES the queue frames go to (null: none, ENODEV). Waits for a call in progress.
  void set_mes(amd_core::AmdCoreMes* mes);
  // Holds every ADD_QUEUE / REMOVE_QUEUE off (they wait) until resume_mes(), which sets the MES the recovery left (null: none). Called
  // in pairs by the thread that runs the recovery; nothing between them may create or free a user queue on that thread.
  void pause_mes();
  void resume_mes(amd_core::AmdCoreMes* mes);
  bool has_mes();
  AmdNavi3xUserqPool& pool() { return pool_; }
  const amd_core::AmdCoreSeq64* seq64() const { return seq64_.get(); }
  uint64_t seq64_gpu_address() const { return seq64_buffer_.gpu; }
  // The area as the CPU maps it (the slots the CP writes; for diagnostics and the host model).
  ByteView seq64_cpu() const { return seq64_buffer_.cpu; }
  const UserqRegisterDefaults& defaults() const { return defaults_; }

  // IUserQueueInterrupts.
  void user_end_of_pipe(uint32_t doorbell) override;
  void user_sdma_fence(uint32_t doorbell) override;
  uint64_t signalled_fences() const { return __atomic_load_n(&signalled_, __ATOMIC_RELAXED); }
  uint64_t unknown_doorbells() const { return __atomic_load_n(&unknown_, __ATOMIC_RELAXED); }

  // The watchdog: the queues whose fences made no progress within their job time-out leave a reset request. Returns how many expired.
  uint32_t check_watchdog();
  // A queue could not be removed from the MES (IUserqPlatform::request_reset).
  void request_reset() { __atomic_store_n(&reset_requested_, true, __ATOMIC_RELEASE); }
  // A full reset is wanted for a user queue; take_reset_request() clears the request and returns whether there was one.
  bool reset_requested() const { return __atomic_load_n(&reset_requested_, __ATOMIC_ACQUIRE); }
  [[nodiscard]] bool take_reset_request() { return __atomic_exchange_n(&reset_requested_, false, __ATOMIC_ACQ_REL); }
  // The global ID of the last queue the watchdog found hung (0: none yet).
  uint32_t last_hung_queue() const { return __atomic_load_n(&last_hung_, __ATOMIC_RELAXED); }

 private:
  // amd_core::IUserqMes (under mes_lock_).
  [[nodiscard]] int add_queue(amd_core::MesUserQueue& queue, uint32_t userq_flags) override;
  [[nodiscard]] int remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, amd_core::MesQueueType type, bool context_indices,
                                 uint32_t gang_index) override;
  bool context_indices() const override { return config_.context_indices; }
  void release();

  allocators::IAllocator& allocator_;
  AmdNavi3xMemory& memory_;
  driver::ITimeSource& time_;
  UserqDeviceConfig config_;
  AmdNavi3xUserqPool pool_;
  kernel::Mutex mes_lock_;
  amd_core::AmdCoreMes* mes_ = nullptr;   // (under mes_lock_)
  UserqRegisterDefaults defaults_;
  GttBuffer seq64_buffer_;
  UniquePointer<amd_core::AmdCoreSeq64> seq64_;
  UniquePointer<amd_core::AmdCoreUserqDevice> core_;
  bool reset_requested_ = false;
  uint32_t last_hung_ = 0;
  uint64_t signalled_ = 0, unknown_ = 0;
};

// The device half of amd_core::IUserqPlatform; the render-node file derives from it and adds the process half.
class AmdNavi3xUserqPlatform : public amd_core::IUserqPlatform {
 public:
  explicit AmdNavi3xUserqPlatform(AmdNavi3xUserqDevice& device) : device_(device) {}
  amd_core::UserqGfxShadowInfo gfx_shadow_info() override { return userq_gfx_shadow_info(); }
  uint32_t mqd_bytes(uint32_t ip_type) override { return userq_mqd_bytes(ip_type, device_.ready()); }
  [[nodiscard]] bool allocate_gtt(uint64_t bytes, amd_core::UserqBuffer* out) override { return device_.pool().allocate(bytes, out); }
  void free_gtt(const amd_core::UserqBuffer& buffer) override { device_.pool().free(buffer); }
  [[nodiscard]] int build_mqd(const amd_core::UserqMqdProperties& properties, ByteView mqd) override {
    return userq_build_mqd(properties, device_.defaults(), mqd);
  }
  void request_reset() override { device_.request_reset(); }
  AmdNavi3xUserqDevice& device() { return device_; }

 protected:
  ~AmdNavi3xUserqPlatform() = default;

 private:
  AmdNavi3xUserqDevice& device_;
};

}  // namespace hardware::amd_navi3x
