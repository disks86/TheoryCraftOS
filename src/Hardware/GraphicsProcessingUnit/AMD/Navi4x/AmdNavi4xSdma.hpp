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

// The two SDMA 7.0 engines of GC 12.0.x (docs/Hardware/AMD/Navi4x.md 7.5, 10.1, 10.6, 10.7):
//
// - the register sequences: queue 0 (the kernel ring) of one engine, steps 3.1 to 3.10 of 7.5 with the NBIF SDMA doorbell range on
//   engine 0, the trap enable (step 4), the stop, the idle test and the soft reset of one engine;
// - AmdNavi4xSdmaRing: the kernel ring of one engine in system memory mapped through the GART, with a write-back page (read-pointer
//   report, write-pointer shadow, the test slot, the fence and the test indirect buffer); packets are formed by amd_core's SDMA writer
//   (SDMA 7.0 takes the SDMA 6 layout, 10.6), the ring is padded to 16 dwords and advanced through the shadow and the 64-bit doorbell
//   with the pointer in bytes (10.1); the ring test and the indirect-buffer test of 10.7. The packets whose SDMA 7.0 form differs from
//   SDMA 6 (linear copy, constant fill, PTEPDE GEN, GCR request) come from AmdNavi4xSdmaPackets.hpp through submit_words(): do not
//   use the writer's copy() or fill() on this ring.
//
// Engine 1's registers are engine 0's + 0x600 (+0x20 in the hypervisor range, see sdma_reg in AmdNavi4xUcode.hpp).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xResetStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUcode.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi4x {

enum class SdmaStatus : uint8_t {
  kOk,
  kBadConfig,    // a ring size that is not a power of two in range, a misaligned address, a pointer or time-out that does not fit
  kTimeout,      // a test did not see its value, or a wait for idle / reset ran out
  kNoMemory,     // system memory or GART pages for the ring
  kNotReady,     // the ring is not set up / not started, or already set up
  kFull,         // not enough room in the ring for the submission
};
const char* sdma_status_name(SdmaStatus status);

inline constexpr amd_core::SdmaVersion kSdmaPacketVersion = amd_core::SdmaVersion::k6;   // SDMA 7.0 uses the SDMA 6 packet layout
inline constexpr uint32_t kSdmaMinRingDwords = 256, kSdmaMaxRingDwords = 1u << 16;
inline constexpr uint32_t kSdmaRingAlignDwords = 16;   // 10.6: the ring is padded with mask 0xF
inline constexpr uint32_t kSdmaDefaultHangTimeoutMs = 10'000;
inline constexpr uint32_t kSdmaRbPolicyNoAllocate = 2, kSdmaWbPolicyBypass = 3;

// --- 7.5 register sequences ---------------------------------------------------------------------------------------------------------
struct SdmaQueueConfig {
  uint64_t ring_address = 0;        // GPU address, 256-byte aligned
  uint32_t ring_dwords = 0;         // power of two, kSdmaMinRingDwords..kSdmaMaxRingDwords
  uint64_t rptr_report_address = 0; // 4-byte aligned
  uint64_t wptr_shadow_address = 0; // 4-byte aligned
  uint32_t doorbell_index = 0;      // in 64-bit doorbell units (section 4); the engine is given the dword index
  uint64_t wptr_dwords = 0;         // 0, or the saved write pointer when restoring after a queue reset
  uint32_t hang_timeout_ms = kSdmaDefaultHangTimeoutMs;
};
// 7.5 step 3 (3.1-3.10) on queue 0 of `engine`, and on engine 0 the NBIF SDMA doorbell range for both engines. kBadConfig, with nothing
// written, when the configuration does not fit the registers.
[[nodiscard]] SdmaStatus sdma_queue_start(AmdNavi4xMmio& mmio, uint32_t engine, const SdmaQueueConfig& config);
// 7.5 step 4: SDMA0_CNTL.TRAP_ENABLE.
void sdma_set_trap(AmdNavi4xMmio& mmio, uint32_t engine, bool enable);
// 7.5 "To stop": RB_ENABLE and IB_ENABLE of queue 0 cleared on both engines, then HALT on both.
void sdma_stop(AmdNavi4xMmio& mmio);
// STATUS_REG.IDLE on both engines.
bool sdma_idle(AmdNavi4xMmio& mmio);
// 7.5 soft reset of one engine: its queue stopped, HALT and RESET, QUEUE0_PREEMPT = 0, 100 us, GRBM_SOFT_RESET = SOFT_RESET_SDMA0 <<
// engine (read back), 100 us, 0 (read back), 100 us. The bring-up must then be run again.
void sdma_soft_reset(AmdNavi4xMmio& mmio, uint32_t engine);
// The 8-bit QUEUE_HANG_COUNT for a time-out: max(ms / 100, 1), at most 255.
constexpr uint32_t sdma_hang_count(uint32_t timeout_ms) {
  const uint32_t units = timeout_ms / 100;
  return units == 0 ? 1 : (units > 255 ? 255 : units);
}

// --- kernel ring ------------------------------------------------------------------------------------------------------------------------
class AmdNavi4xSdmaRing {
 public:
  // The write-back page that follows the ring (byte offsets).
  static constexpr uint64_t kRptrOffset = 0x00, kWptrShadowOffset = 0x08, kTestSlotOffset = 0x20, kFenceOffset = 0x40,
                            kTrailingFenceOffset = 0x60, kTableFenceOffset = 0x80, kIbOffset = 0x100;
  static constexpr uint32_t kIbDwords = 8;
  static constexpr uint32_t kTestValue = 0xDEADBEEF, kTestSeed = 0xCAFEDEAD;

  AmdNavi4xSdmaRing(AmdNavi4xMmio& mmio, allocators::IAllocator& allocator, AmdNavi4xGart& gart, driver::IRegisterSpace& doorbells,
                    uint32_t engine)
      : mmio_(mmio), allocator_(allocator), gart_(gart), doorbells_(doorbells), engine_(engine) {}
  ~AmdNavi4xSdmaRing() { shutdown(); }
  AmdNavi4xSdmaRing(const AmdNavi4xSdmaRing&) = delete;
  AmdNavi4xSdmaRing& operator=(const AmdNavi4xSdmaRing&) = delete;

  // The ring (`dwords`, a power of two in range) and the write-back page in one DMA buffer, mapped into consecutive GART pages.
  [[nodiscard]] SdmaStatus initialize(uint32_t dwords);
  // 7.5 step 3 for this ring (pointers from 0, or from the saved write pointer when `restore`) and step 4's trap enable.
  [[nodiscard]] SdmaStatus start(bool restore = false, uint32_t hang_timeout_ms = kSdmaDefaultHangTimeoutMs);
  // GART pages unmapped and given back, the buffer freed (the engine must be stopped first).
  void shutdown();

  // Forms packets with `fill` (called with an amd_core::AmdCoreSdmaWriter at the write pointer), pads to 16 dwords and commits: the
  // shadow, then the doorbell, both with the pointer << 2. kFull when the writer ran out of room (nothing is committed).
  template <class Fill>
  [[nodiscard]] SdmaStatus submit(Fill&& fill) {
    kernel::ScopedMutex guard(lock_);
    if (!started_) [[unlikely]] return SdmaStatus::kNotReady;
    amd_core::AmdCoreSdmaWriter writer(ring_words(), static_cast<uint32_t>(wptr_), room(), kSdmaPacketVersion);
    fill(writer);
    return commit(writer);
  }
  // Puts pre-formed packets (the SDMA 7.0 forms of AmdNavi4xSdmaPackets.hpp: copy, fill, PTE generation, cache request) at the write
  // pointer, then pads and commits as submit() does. kBadConfig for no words, kFull (nothing written or committed) when they and the
  // padding do not fit.
  [[nodiscard]] SdmaStatus submit_words(ArrayView<const uint32_t> packets);
  // Puts `packets` (as submit_words) and a FENCE of the next table sequence number to the write-back slot kTableFenceOffset on the ring,
  // commits, and waits (device time-out) until the engine has written that fence, so every packet before it has completed (the page
  // table updates of 9.2). While the ring has no room the call waits for it, up to the device time-out (then kFull, nothing committed).
  // kBadConfig for no packets or more than the ring can ever hold with the fence and the padding; kTimeout when the fence never came.
  [[nodiscard]] SdmaStatus submit_fenced(ArrayView<const uint32_t> packets);
  // The largest `packets` submit_fenced() can take on this ring (0 before initialize()).
  uint32_t max_fenced_dwords() const;

  // 10.7: the slot set to 0xCAFEDEAD, a one-dword literal write of 0xDEADBEEF, the slot polled (device time-out).
  [[nodiscard]] SdmaStatus ring_test();
  // 10.7: the same write in an 8-dword indirect buffer (the write and three NOPs), then a fence; the fence polled.
  [[nodiscard]] SdmaStatus ib_test();
  // 10.6: preemption of the kernel ring: a fence of the next sequence number to the trailing-fence slot, SDMA0_QUEUE0_PREEMPT = 1, the
  // slot polled (device time-out), PREEMPT = 0 (written on a time-out too).
  [[nodiscard]] SdmaStatus preempt();

  uint64_t gpu_address() const { return gpu_address_; }
  uint64_t writeback_gpu(uint64_t offset) const { return gpu_address_ + ring_bytes() + offset; }
  uint32_t ring_dwords() const { return dwords_; }
  uint64_t wptr() const { return wptr_; }
  uint64_t rptr() const;   // the reported read pointer in dwords
  uint32_t engine() const { return engine_; }
  bool started() const { return started_; }
  // The memory as the CPU sees it (for the bring-up and tests).
  ArrayView<uint32_t> ring_words() const;
  ByteView writeback() const;

 private:
  uint64_t ring_bytes() const { return uint64_t{dwords_} * 4; }
  uint32_t room() const;
  [[nodiscard]] SdmaStatus commit(amd_core::AmdCoreSdmaWriter& writer);
  // submit_fenced's placement under the lock: kFull when there is no room now.
  [[nodiscard]] SdmaStatus place_fenced(ArrayView<const uint32_t> packets, uint32_t* sequence);
  uint32_t load32(uint64_t offset) const;
  void store32(uint64_t offset, uint32_t value);
  [[nodiscard]] bool wait_word(uint64_t offset, uint32_t value);

  AmdNavi4xMmio& mmio_;
  allocators::IAllocator& allocator_;
  AmdNavi4xGart& gart_;
  driver::IRegisterSpace& doorbells_;
  uint32_t engine_;
  kernel::Mutex lock_;
  driver::DmaBuffer memory_;
  uint64_t gpu_address_ = 0, first_page_ = 0, pages_ = 0, wptr_ = 0;
  uint32_t dwords_ = 0, fence_sequence_ = 0, trailing_sequence_ = 0, table_sequence_ = 0;
  bool mapped_ = false, started_ = false;
};

// --- 15.4 SDMA queue recovery -----------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kSdmaResetQueues = 8;
// Inside RLC safe mode: 1 << queue to SDMA0/1_QUEUE_RESET_REQ, polled (1 us steps) until the bit clears.
[[nodiscard]] QueueResetStatus reset_sdma_queue(AmdNavi4xMmio& mmio, RlcSafeMode& safe_mode, uint32_t engine, uint32_t queue,
                                                uint64_t timeout_us = kDeviceTimeoutUs);
// An SDMA kernel ring (queue 0 of its engine): the queue reset, then the queue reprogrammed from its saved pointers (start with restore)
// and its ring test (10.7). kBadQueue for a ring that was not started.
[[nodiscard]] QueueResetStatus recover_sdma_ring(AmdNavi4xMmio& mmio, RlcSafeMode& safe_mode, AmdNavi4xSdmaRing& ring,
                                                 uint64_t timeout_us = kDeviceTimeoutUs);

}  // namespace hardware::amd_navi4x
