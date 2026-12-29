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

// The command processor's rings (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.8 "Ring set-up", 7.11, 10.2, 10.3):
//   - the write-back page (read-pointer reports, the scratch area SCRATCH_ADDR points at, fence words), system memory through the GART;
//   - a CP ring: memory through the GART, the register set-up of 7.8 step 2 (GFX6 rings 0 to 2, GFX7 ring 0), submission with the 16-word
//     padding of 10.2 and the write-pointer commit, free space from the reported read pointer;
//   - the start of the graphics block's rings (7.8 steps 1, 3 and 4 for GFX6; 1 and 3 for GFX7) with the start-up state of 7.12;
//   - the ring test and the indirect-buffer test of 7.11.
//
// Submission is serialised per ring by a mutex (several threads may submit); the packets are built by the caller into its own buffer with
// AmdSiPm4Writer and copied into the ring, wrapping at its end.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

// The write-back page. Byte offsets: the scratch area at 0 (SCRATCH_ADDR takes the address >> 8; 8 registers, 32 bytes), the read-pointer
// report of DMA engine n at 512 + 128 * n and its self-test word at 768 + 128 * n (each on its own line, the engines write them), the
// read-pointer report of CP ring n at 1024 + 256 * n (compute queues take the last slot), fence words from 2048 in 8-byte slots.
class AmdSiWriteback {
 public:
  static constexpr uint32_t kScratchOffset = 0;
  static constexpr uint32_t kDmaRptrOffset = 512;
  static constexpr uint32_t kDmaTestOffset = 768;
  static constexpr uint32_t kDmaStride = 128;
  static constexpr uint32_t kRptrOffset = 1024;
  static constexpr uint32_t kRptrStride = 256;
  static constexpr uint32_t kFenceOffset = 2048;
  static constexpr uint32_t kPageWords = 1024;
  static constexpr uint32_t kFenceSlots = (4 * kPageWords - kFenceOffset) / 8;
  static_assert(kDmaRptrOffset + kDmaStride * 2 <= kDmaTestOffset && kDmaTestOffset + kDmaStride * 2 <= kRptrOffset);

  AmdSiWriteback() = default;
  ~AmdSiWriteback() { destroy(); }
  AmdSiWriteback(const AmdSiWriteback&) = delete;
  AmdSiWriteback& operator=(const AmdSiWriteback&) = delete;

  // One zeroed page mapped through `gart`. False (nothing kept) when memory or the GART runs out.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, AmdSiGart& gart);
  void destroy();
  bool ready() const { return gart_ != nullptr; }
  uint64_t gpu() const { return gpu_; }
  uint64_t rptr_gpu(uint32_t ring) const { return gpu_ + kRptrOffset + uint64_t{kRptrStride} * ring; }
  uint64_t fence_gpu(uint32_t slot) const { return gpu_ + kFenceOffset + uint64_t{8} * slot; }
  // The words as the GPU left them (atomic loads: the GPU writes them behind the CPU's back). Out-of-page offsets read 0.
  uint32_t read32(uint32_t offset) const;
  void write32(uint32_t offset, uint32_t value);
  uint32_t rptr(uint32_t ring) const { return read32(kRptrOffset + kRptrStride * ring); }
  uint64_t dma_rptr_gpu(uint32_t engine) const { return gpu_ + kDmaRptrOffset + uint64_t{kDmaStride} * engine; }
  uint64_t dma_test_gpu(uint32_t engine) const { return gpu_ + kDmaTestOffset + uint64_t{kDmaStride} * engine; }
  uint32_t fence(uint32_t slot) const { return read32(kFenceOffset + 8 * slot); }
  ByteView memory() const { return page_.view(); }   // for the test models

 private:
  AmdSiGart* gart_ = nullptr;
  driver::DmaBuffer page_;
  uint64_t gpu_ = 0;
};

// One aligned 32-bit word of memory the GPU also reads or writes (rings, write-back page, IBs): `offset` a multiple of 4 inside `memory`,
// which must be 4-byte aligned. Loads invalidate the CPU's copy first, stores clean it after (DmaMemory.hpp).
uint32_t load_device_word(ByteView memory, uint32_t offset);
void store_device_word(ByteView memory, uint32_t offset, uint32_t value);

class AmdSiCpRing {
 public:
  static constexpr uint32_t kMinBytes = 4096;
  static constexpr uint32_t kMaxBytes = 8u << 20;   // RB_BUFSZ is 6 bits of log2(bytes / 8); the drivers use 1 MiB
  static constexpr uint32_t kDefaultBytes = 1u << 20;
  static constexpr uint32_t kAlignWords = 16;       // 10.2

  AmdSiCpRing(AmdSiRegisterAccess& access, uint32_t index) : access_(access), index_(index) {}
  ~AmdSiCpRing() { destroy(); }
  AmdSiCpRing(const AmdSiCpRing&) = delete;
  AmdSiCpRing& operator=(const AmdSiCpRing&) = delete;

  // Ring memory (a power of two from 4 KiB to 8 MiB) through `gart`. False for a ring the generation lacks (GFX6 0-2, GFX7 0) and when
  // memory or the GART runs out.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t bytes);
  void destroy();
  bool ready() const { return gart_ != nullptr; }
  uint32_t index() const { return index_; }
  uint64_t gpu() const { return gpu_; }
  uint32_t bytes() const { return bytes_; }
  ByteView memory() const { return ring_.view(); }   // for the test models

  // 7.8 step 2 for this ring, with the read pointer reported into `writeback` (or no reports when null: RB_NO_UPDATE).
  void program(AmdSiWriteback* writeback);
  // Copies `packets` to the ring at the write pointer, pads to 16 words with the generation's filler and commits (CP_RBn_WPTR, read back).
  // False (nothing written) when the ring has not room for them: the read pointer has not moved on far enough.
  [[nodiscard]] bool submit(ArrayView<const uint32_t> packets);
  // Words free between the write pointer and the reported read pointer (one word is always kept back so that full != empty).
  uint32_t free_words();
  uint32_t write_pointer() const { return wptr_; }
  uint32_t read_pointer();

  uint32_t rptr_register() const;
  uint32_t wptr_register() const;
  uint32_t cntl_register() const;

 private:
  AmdSiRegisterAccess& access_;
  uint32_t index_;
  AmdSiGart* gart_ = nullptr;
  AmdSiWriteback* writeback_ = nullptr;
  driver::DmaBuffer ring_;
  uint64_t gpu_ = 0;
  uint32_t bytes_ = 0;
  uint32_t wptr_ = 0;   // in words
  kernel::Mutex mutex_;
};

enum class RingTestStatus : uint8_t {
  Passed,
  SubmitFailed,   // the ring had no room (or the packet did not encode)
  Timeout,        // the scratch register never took the value (ring test) or the fence never arrived (IB test)
  WrongValue,     // IB test: the fence arrived but the scratch register does not hold the value
  NoMemory,       // IB test: the indirect buffer could not be allocated or mapped
};
const char* ring_test_status_name(RingTestStatus status);

// 7.11: 0xCAFEDEAD to SCRATCH_REG0 by MMIO, a packet setting 0xDEADBEEF, polled 1 us per step up to the time-out.
[[nodiscard]] RingTestStatus ring_test(AmdSiRegisterAccess& access, AmdSiCpRing& ring);
// How an indirect-buffer test waits for its fence. Without one the fence word is polled, 1 us per step for 1 s. A device whose fences are
// signalled from the IH (the fence interrupt of 7.11) passes its own: `wait` returns true once the fence arrived within `timeout_us`.
struct IbFenceWaiter {
  bool (*wait)(void* context, uint64_t timeout_us) = nullptr;
  void* context = nullptr;
};
inline constexpr uint64_t kIbFenceTimeoutUs = 1000000;   // 7.11: 1 s

// 7.11: the same packet in an indirect buffer (system memory through `gart`), submitted with a fence (and its interrupt) into `writeback`
// fence slot `fence_slot` with sequence `sequence`; the fence is waited for up to 1 s (by `waiter`, or by polling the word), then the
// register is checked.
[[nodiscard]] RingTestStatus ib_test(AmdSiRegisterAccess& access, AmdSiCpRing& ring, allocators::IAllocator& allocator, AmdSiGart& gart,
                       AmdSiWriteback& writeback, uint32_t fence_slot, uint32_t sequence, uint8_t ib_opcode,
                       const IbFenceWaiter* waiter = nullptr);

// 7.8: the graphics block's rings, after the CP microcode is loaded (the engines halted).
struct CpStartResult {
  bool ok = false;
  RingTestStatus ring_test[3] = {RingTestStatus::Passed, RingTestStatus::Passed, RingTestStatus::Passed};
};
// GFX6: `rings` are rings 0 to 2 (all created); GFX7: ring 0 only (`rings[1]`, `rings[2]` unused, may be null). `style` picks the start-up
// state of 7.12; `allocator` gives the scratch buffer the start-up frame is built in. Steps 1 to 5 (ring tests included); ok is false when
// a ring is missing, memory runs out, or a submission or a ring test fails.
CpStartResult start_cp_rings(AmdSiRegisterAccess& access, Chip chip, AmdSiCpRing* const (&rings)[3], AmdSiWriteback& writeback,
                             StartStateStyle style, allocators::IAllocator& allocator);

}  // namespace hardware::amd_si
