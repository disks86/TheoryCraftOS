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

// The copy engines of GFX6 (two DMA engines) and GFX7 (two SDMA engines), docs/Hardware/AMD/SouthernSeaIslands.md sections 5.6, 7.10,
// 7.11, 10.2:
//   - stop: GFX6 ring disable and the soft reset of both engines; GFX7 halt, ring and IB disable, soft reset;
//   - GFX7 microcode load into each halted engine (radeon's one image for both, amdgpu's sdma1 for engine 1) and the un-halt;
//   - a ring per engine: memory through the GART, the register set-up of 7.10 with the read pointer reported into the write-back page,
//     submission padded to 8 words and committed as a byte offset, free space from the reported read pointer;
//   - the DMA ring test of 7.11 and an IB test (the same WRITE in an indirect buffer, followed by the fence of 10.8 / 10.9);
//   - start_dma_engines(): the whole bring-up of 7.10 with the ring tests.
//
// Submission is serialised per ring by a mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kDmaEngineCount = 2;
// 5.6: engine 1's registers are engine 0's plus 0x800 on both generations.
inline constexpr uint32_t kDmaEngineStride = 0x800;
// 7.10: the legacy SDMA firmware version written after the image.
inline constexpr uint32_t kSdmaUcodeVersion = 64;

class AmdSiDmaRing {
 public:
  static constexpr uint32_t kMinBytes = 4096;
  // 7.10: pointer in words = (register & 0x3FFFC) >> 2, so the pointers cover 256 KiB.
  static constexpr uint32_t kMaxBytes = 256u << 10;
  static constexpr uint32_t kDefaultBytes = 64u << 10;   // 10.2: Linux's DMA ring size

  AmdSiDmaRing(AmdSiRegisterAccess& access, uint32_t engine) : access_(access), engine_(engine) {}
  ~AmdSiDmaRing() { destroy(); }
  AmdSiDmaRing(const AmdSiDmaRing&) = delete;
  AmdSiDmaRing& operator=(const AmdSiDmaRing&) = delete;

  // Ring memory (a power of two from 4 KiB to 256 KiB) through `gart`. False for an engine beyond 1 and when memory or the GART runs out.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t bytes = kDefaultBytes);
  void destroy();
  bool ready() const { return gart_ != nullptr; }
  uint32_t engine() const { return engine_; }
  uint64_t gpu() const { return gpu_; }
  uint32_t bytes() const { return bytes_; }
  ByteView memory() const { return ring_.view(); }   // for the test models

  // 7.10 GFX6 steps 2 to 8 / GFX7 steps 5 and 6 for this engine, the read pointer reported into `writeback` (or no reports when null).
  // Leaves the ring enabled with both pointers at 0.
  void program(AmdSiWriteback* writeback);
  // Clears the ring enable (and on GFX7 the IB enable); submissions fail until program() runs again.
  void disable();
  bool enabled() const { return enabled_; }
  // Copies `packets` (built with AmdSiDmaWriter, word 0 landing on an 8-word boundary) to the ring, pads to 8 words with NOPs and commits
  // (write pointer << 2). False (nothing written) when disabled, empty, or the ring has no room yet.
  [[nodiscard]] bool submit(ArrayView<const uint32_t> packets);
  uint32_t free_words();
  uint32_t write_pointer() const { return wptr_; }
  uint32_t read_pointer();

  uint32_t register_offset(uint32_t engine0_register) const { return engine0_register + kDmaEngineStride * engine_; }

 private:
  AmdSiRegisterAccess& access_;
  uint32_t engine_;
  AmdSiGart* gart_ = nullptr;
  AmdSiWriteback* writeback_ = nullptr;
  driver::DmaBuffer ring_;
  uint64_t gpu_ = 0;
  uint32_t bytes_ = 0;
  uint32_t wptr_ = 0;   // in words, a multiple of 8
  bool enabled_ = false;
  kernel::Mutex mutex_;
};

// 7.10 GFX6 step 1 / GFX7 steps 1 and 2: both engines stopped and soft reset. GFX7 leaves them halted.
void stop_dma_engines(AmdSiRegisterAccess& access);
// GFX7 7.10 step 3 for both engines (halted): SDMA0_UCODE_ADDR = 0, every word to SDMA0_UCODE_DATA, then kSdmaUcodeVersion. Engine 1 takes
// the Sdma1 image (which falls back to Sdma). False on GFX6 or when an image is missing or empty (nothing written).
[[nodiscard]] bool load_sdma_microcode(AmdSiRegisterAccess& access, const AmdSiFirmware& firmware);
// GFX7 7.10 step 4 (or the halt of step 1 when `halt`).
void halt_sdma(AmdSiRegisterAccess& access, bool halt);
// 15.6 step 1 for one engine being reset: GFX6 clears DMA_RB_ENABLE, GFX7 sets SDMA_HALT. Nothing for an engine beyond 1.
void stop_dma_engine(AmdSiRegisterAccess& access, uint32_t engine);
// 5.6: DMA_STATUS_REG / SDMA0_STATUS_REG bit 0.
[[nodiscard]] bool dma_engine_idle(AmdSiRegisterAccess& access, uint32_t engine);

// 7.11: the write-back word of the engine preset to 0xCAFEDEAD, a WRITE of 0xDEADBEEF, polled 1 us per step (6.6 time-out).
[[nodiscard]] RingTestStatus dma_ring_test(AmdSiRegisterAccess& access, AmdSiDmaRing& ring, AmdSiWriteback& writeback);
// The same WRITE in an indirect buffer (system memory through `gart`, 8-word padded) followed by the fence of 10.8 / 10.9 into fence slot
// `fence_slot` with `sequence`; the fence word is polled for up to 1 s, then the test word checked.
// `waiter` as for ib_test (the trap interrupt through the device's fence driver); without one the fence word is polled.
[[nodiscard]] RingTestStatus dma_ib_test(AmdSiRegisterAccess& access, AmdSiDmaRing& ring, allocators::IAllocator& allocator, AmdSiGart& gart,
                           AmdSiWriteback& writeback, uint32_t fence_slot, uint32_t sequence, const IbFenceWaiter* waiter = nullptr);

struct DmaStartResult {
  bool ok = false;
  bool microcode_missing = false;   // GFX7: an SDMA image was missing; nothing past the stop ran
  RingTestStatus ring_test[kDmaEngineCount] = {RingTestStatus::Passed, RingTestStatus::Passed};
};
// 7.10 and the DMA ring tests of 7.11: `rings` are the two engines' rings (created); `firmware` is used on GFX7.
DmaStartResult start_dma_engines(AmdSiRegisterAccess& access, AmdSiDmaRing* const (&rings)[kDmaEngineCount], AmdSiWriteback& writeback,
                                 const AmdSiFirmware& firmware);

}  // namespace hardware::amd_si
