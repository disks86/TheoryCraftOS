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

// The GFX ring of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 10.4 to 10.6 and 15.1): starting the command processor with
// ME_INITIALIZE, the write-back page, the ring's read and write pointers for the RadeonKmsCore ring bookkeeping, the kernel's packets
// (IB call with next-rptr bookkeeping, fence with or without the event write-back, semaphores), the scratch register of the ring and
// IB tests, the fence slot, and the engine-busy test of the lockup check.
//
// The ring arithmetic, fence numbers, IB pool and scheduler are RadeonKmsCore's (AmdRadeonRing, AmdRadeonFenceRing, AmdRadeonIbPool,
// AmdRadeonScheduler, run_ring_test, run_ib_test); this file supplies the R600 parts they call.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"

namespace hardware::amd_r600 {

// 7.1 step 4 / 10.5: the scratch registers this unit uses (7 of them at SCRATCH_REG0 + 4n are handed out).
namespace scratch {
inline constexpr uint32_t kCount = 7;
constexpr uint32_t reg(uint32_t index) { return 0x8500 + 4 * index; }
inline constexpr uint32_t kGfxFence = 0;     // the GFX fence without the event write-back
inline constexpr uint32_t kNextRptr = 1;     // next-rptr bookkeeping without write-back
inline constexpr uint32_t kRingTest = 2;     // ring and IB tests
}  // namespace scratch

// 10.5: the write-back page as both sides see it. `cpu` empty: write-back is off (AGP boards, or no page).
struct AmdR600Writeback {
  ByteView cpu;           // the CPU mapping of the 4 KiB page (4 KiB aligned)
  uint64_t gpu = 0;       // its GPU (MC) address
  bool enabled() const { return cpu.size() >= amd_radeon::writeback::kPageBytes; }
  // A word the chip writes, read once from memory (never cached by the compiler). 0 outside the page or when disabled.
  uint32_t read(uint32_t offset) const;
  // Presets a word (the DMA ring test word, 10.8 step 7). False outside the page or when disabled.
  bool write(uint32_t offset, uint32_t value) const;
};

// 15.1: what GRBM_STATUS and DMA_STATUS_REG say about the engines.
struct AmdR600EngineBusy {
  bool gfx = false;    // PA, SC, SH, SX, TA, VGT, DB, CB, SPI, VGT_BUSY_NO_DMA
  bool cp = false;     // CF/PF request pending, CP busy, CP coherency busy
  bool grbm = false;   // GRBM_EE_BUSY (counts for GFX and CP too)
  bool dma = false;    // DMA_STATUS_REG idle bit clear
};
AmdR600EngineBusy read_engine_busy(AmdR600Mmio& mmio);
inline constexpr uint32_t kGrbmGfxBusyMask = (1u << 25) | (1u << 24) | (1u << 21) | (1u << 20) | (1u << 18) | (1u << 17) | (1u << 26) |
                                             (1u << 30) | (1u << 22) | (1u << 16);
inline constexpr uint32_t kGrbmCpBusyMask = (1u << 7) | (1u << 8) | (1u << 29) | (1u << 28);
inline constexpr uint32_t kGrbmEeBusy = 1u << 10;

enum class AmdR600CpStatus : uint8_t { Ok, NotReady, BadRing, NoRoom };
const char* cp_status_name(AmdR600CpStatus status);

inline constexpr uint32_t kRingAlignWords = 16;                 // 10.4 "Committing"
inline constexpr uint64_t kLockupTimeoutUs = 10'000'000;        // RadeonKmsCore 10.1 default
inline constexpr uint64_t kCpSoftResetDelayUs = 15'000;
inline constexpr uint64_t kCpStartDelayUs = 1'000;

class AmdR600GfxRing final : public amd_radeon::IAmdRadeonRingHardware {
 public:
  AmdR600GfxRing(AmdR600Mmio& mmio, const AmdR600Writeback& writeback) : mmio_(mmio), writeback_(writeback), ring_(*this) {}
  AmdR600GfxRing(const AmdR600GfxRing&) = delete;
  AmdR600GfxRing& operator=(const AmdR600GfxRing&) = delete;

  // `words`: the CPU view of the ring (a power of two of at least 4 KiB and at most 8 MiB, so RB_BUFSZ fits); `gpu`: its GPU address
  // (256-byte aligned, CP_RB_BASE counts in 256 bytes).
  [[nodiscard]] AmdR600CpStatus init(ArrayView<uint32_t> words, uint64_t gpu);
  // 10.4 steps 1 to 9 (the CP microcode must be loaded, 8.2). NoRoom cannot happen on a fresh ring but is reported.
  [[nodiscard]] AmdR600CpStatus start();
  // 7.7: halt the CP (R7xx: the PFP too) and stop the scratch write-back.
  void halt();
  amd_radeon::AmdRadeonRing& ring() { return ring_; }
  bool started() const { return started_; }
  // The CP_RB_CNTL value of step 2 (and its RB_NO_UPDATE / swap additions).
  uint32_t rb_cntl() const { return rb_cntl_; }

  // RadeonKmsCore 10.1 / this document 15.1: the ring is locked up when the GFX, CP or GRBM bits say busy and the read pointer has
  // not moved for `timeout_us`.
  bool locked_up(uint64_t timeout_us = kLockupTimeoutUs);

  // --- amd_radeon::IAmdRadeonRingHardware
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;

 private:
  AmdR600Mmio& mmio_;
  const AmdR600Writeback& writeback_;
  amd_radeon::AmdRadeonRing ring_;
  uint64_t gpu_ = 0;
  uint32_t rb_cntl_ = 0;
  bool started_ = false;
};

// The kernel's packets for the scheduler (10.6): the GFX ring here, the DMA ring (RingIndex::Dma0) through the DMA part
// (AmdR600Dma.hpp, 10.8), the UVD ring (RingIndex::Uvd, 13.1) through the UVD packets set_uvd() names (RadeonKmsCore's
// AmdRadeonUvdPackets). A request for another ring, or for UVD while none is set, writes nothing and is counted in misrouted() (the
// scheduler is given only rings this object serves, so the count stays 0; a test checks it).
class AmdR600CpPackets final : public amd_radeon::IAmdRadeonCpPackets {
 public:
  AmdR600CpPackets(const AmdR600Chip& chip, const AmdR600Writeback& writeback) : chip_(chip), writeback_(writeback) {}

  // The event write-back (EVENT_WRITE_EOP into the page) is used whenever write-back is on (R600 and later, RadeonKmsCore 7.4).
  bool event_writeback() const { return writeback_.enabled(); }
  uint32_t misrouted() const { return __atomic_load_n(&misrouted_, __ATOMIC_RELAXED); }
  // The UVD ring's packets (null: none). Set before the UVD ring is attached to the scheduler, cleared after it is detached.
  void set_uvd(amd_radeon::IAmdRadeonCpPackets* uvd) { __atomic_store_n(&uvd_, uvd, __ATOMIC_RELEASE); }

  // Words each packet takes on the ring.
  static constexpr uint32_t kIbWords = 4;
  static constexpr uint32_t kNextRptrMemWriteWords = 5;
  static constexpr uint32_t kNextRptrScratchWords = 3;
  static constexpr uint32_t kFenceEventWords = 5 + 6;
  static constexpr uint32_t kFenceScratchWords = 5 + 2 + 3 + 3 + 2;
  static constexpr uint32_t kSemaphoreWords = 3;

  // --- amd_radeon::IAmdRadeonCpPackets
  bool semaphores() const override { return true; }
  [[nodiscard]] bool emit_semaphore(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, uint64_t address, bool wait) override;
  // R600/R700 have no per-process VM (9.3): the scheduler is built without VM ids, so it refuses VM submissions and never calls this.
  void emit_vm_flush(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, uint32_t vm_id, uint64_t directory_address) override;
  void emit_ib(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, const amd_radeon::IbCall& call) override;
  void emit_fence(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, uint64_t seq) override;

 private:
  bool gfx(amd_radeon::RingIndex index);
  amd_radeon::IAmdRadeonCpPackets* uvd(amd_radeon::RingIndex index);
  const AmdR600Chip& chip_;
  amd_radeon::IAmdRadeonCpPackets* uvd_ = nullptr;   // atomic
  const AmdR600Writeback& writeback_;
  uint32_t misrouted_ = 0;
};

// The scratch register of the ring and IB tests (RadeonKmsCore run_ring_test / run_ib_test, 10.4 step 10 and 10.6).
class AmdR600ScratchTest final : public amd_radeon::IAmdRadeonScratchTest {
 public:
  explicit AmdR600ScratchTest(AmdR600Mmio& mmio) : mmio_(mmio) {}
  uint32_t read_scratch() override;
  void write_scratch(uint32_t value) override;
  uint32_t scratch_write_words() const override { return 3; }
  void emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) override;
  uint32_t ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) override;

 private:
  AmdR600Mmio& mmio_;
};

// The GFX fence slot: the event word of the write-back page, or the fence scratch register; and the lockup test of the ring.
class AmdR600GfxFenceSource final : public amd_radeon::AmdRadeonFenceRing::ISource {
 public:
  AmdR600GfxFenceSource(AmdR600Mmio& mmio, AmdR600GfxRing& ring, const AmdR600Writeback& writeback)
      : mmio_(mmio), ring_(ring), writeback_(writeback) {}
  uint32_t read_fence_slot() override;
  bool locked_up() override { return ring_.locked_up(); }

 private:
  AmdR600Mmio& mmio_;
  AmdR600GfxRing& ring_;
  const AmdR600Writeback& writeback_;
};

}  // namespace hardware::amd_r600
