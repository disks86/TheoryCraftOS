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

// Submission on the CP and DMA rings through RadeonKmsCore's ring and scheduler (docs/Hardware/AMD/EvergreenNorthernIslands.md
// 10.1, 10.5, 10.6, 10.8; R600R700.md 10.4 and 10.6 for what the Evergreen path shares with R700):
//
// - AmdEvergreenGfxRing: the CP ring's pointer registers (ring 0, and on the Cayman path the banked CP1/CP2 registers), the write
//   pointer read back after every write (6.2), the read pointer from the write-back mirror at wb + 1024 or the register, and the HDP flush
//   by register;
// - AmdEvergreenGfxScratch: the GFX ring and IB tests through a CP scratch register (SET_CONFIG_REG);
// - AmdEvergreenRingPackets: RadeonKmsCore's IAmdRadeonCpPackets for the GFX and DMA rings: IB calls, fences, semaphores, VM flushes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"

namespace hardware::amd_evergreen {

class AmdEvergreenGfxRing final : public amd_radeon::IAmdRadeonRingHardware {
 public:
  // `ring` 0 (GFX), 1 or 2 (CP1, CP2 on the Cayman path). `writeback`: the CPU view of the write-back page, empty when write-back is off.
  AmdEvergreenGfxRing(AmdEvergreenHardware& hw, uint32_t ring, ArrayView<uint32_t> writeback)
      : hw_(hw), ring_(ring <= 2 ? ring : 0), writeback_(writeback) {}
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;
  void hdp_flush_register() override;
  static constexpr uint32_t kNopWord = pm4::kType2Nop;   // 7.2 step 11
  static constexpr uint32_t kAlignWords = 16;            // R600R700.md 10.4: commits are padded to 16 dwords

 private:
  AmdEvergreenHardware& hw_;
  uint32_t ring_;
  ArrayView<uint32_t> writeback_;
};

// Ring and IB tests of the GFX ring (R600R700.md 10.4 step 10, 10.6): a scratch register written by SET_CONFIG_REG.
class AmdEvergreenGfxScratch final : public amd_radeon::IAmdRadeonScratchTest {
 public:
  // `scratch_register`: one of SCRATCH_REG0..7 that nothing else uses.
  AmdEvergreenGfxScratch(driver::IRegisterSpace& mmio, uint32_t scratch_register) : mmio_(mmio), register_(scratch_register) {}
  uint32_t read_scratch() override { return mmio_.read32(register_); }
  void write_scratch(uint32_t value) override { mmio_.write32(register_, value); }
  uint32_t scratch_write_words() const override { return pm4::kSetConfigRegWords; }
  void emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) override;
  uint32_t ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) override;

 private:
  driver::IRegisterSpace& mmio_;
  uint32_t register_;
};

// The fence slot of one ring for RadeonKmsCore's AmdRadeonFenceRing: the write-back event slot (3072 + 4 * ring) or, on the Evergreen
// path without write-back, the GFX fence's scratch register; the lockup test of RadeonKmsCore's ring (10.1) on the ring's read pointer.
class AmdEvergreenFenceSource final : public amd_radeon::AmdRadeonFenceRing::ISource {
 public:
  AmdEvergreenFenceSource(amd_radeon::AmdRadeonRing& ring, amd_radeon::IAmdRadeonRingHardware& pointers, driver::ITimeSource& time,
                          ArrayView<uint32_t> writeback, amd_radeon::RingIndex index, driver::IRegisterSpace* mmio = nullptr,
                          uint32_t scratch_register = 0)
      : ring_(ring), pointers_(pointers), time_(time), writeback_(writeback), slot_(wb::fence_slot(static_cast<uint32_t>(index))),
        mmio_(mmio), scratch_(scratch_register) {}
  // A fence word somewhere else: the UVD ring's, inside the UVD firmware buffer (byte `slot_offset` of `words`, RadeonKmsCore.md 10.3).
  AmdEvergreenFenceSource(amd_radeon::AmdRadeonRing& ring, amd_radeon::IAmdRadeonRingHardware& pointers, driver::ITimeSource& time,
                          ArrayView<uint32_t> words, uint32_t slot_offset)
      : ring_(ring), pointers_(pointers), time_(time), writeback_(words), slot_(slot_offset), mmio_(nullptr), scratch_(0) {}
  uint32_t read_fence_slot() override;
  bool locked_up() override;
  // The "lockup timeout" (10 s by default, the radeon option).
  void set_lockup_timeout(uint64_t timeout_us) { lockup_timeout_us_ = timeout_us; }

 private:
  amd_radeon::AmdRadeonRing& ring_;
  amd_radeon::IAmdRadeonRingHardware& pointers_;
  driver::ITimeSource& time_;
  ArrayView<uint32_t> writeback_;
  uint32_t slot_;
  driver::IRegisterSpace* mmio_;
  uint32_t scratch_;
  uint64_t lockup_timeout_us_ = 10'000'000;
};

// What the packets need to know besides the chip.
struct RingPacketConfig {
  uint64_t writeback_address = 0;     // MC address of the write-back page; 0: write-back off (fences through a scratch register)
  uint32_t fence_scratch_register = 0;   // Evergreen path without write-back: the GFX fence's scratch register
  uint32_t rptr_save_register = 0;    // non-zero: the GFX next-rptr bookkeeping through this register instead of the write-back slot
};

class AmdEvergreenRingPackets final : public amd_radeon::IAmdRadeonCpPackets {
 public:
  AmdEvergreenRingPackets(const AmdEvergreenChip& chip, const RingPacketConfig& config) : chip_(chip), config_(config) {}

  bool semaphores() const override { return true; }
  bool emit_semaphore(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, uint64_t address, bool wait) override;
  // The Evergreen path has no VM (9.4): RadeonKmsCore's scheduler is given no VM IDs there, so this is only reached on the Cayman path;
  // a call on the Evergreen path writes nothing and counts as refused.
  void emit_vm_flush(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, uint32_t vm_id, uint64_t directory_address) override;
  void emit_ib(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, const amd_radeon::IbCall& call) override;
  void emit_fence(amd_radeon::AmdRadeonRing& ring, amd_radeon::RingIndex index, uint64_t seq) override;

  // Calls whose arguments broke a rule of the document (nothing was written for them). The interface cannot return the refusal, so
  // the device checks this after each submission and treats a change as a lost job.
  uint32_t refused() const { return __atomic_load_n(&refused_, __ATOMIC_RELAXED); }
  // The worst-case ring words of one emit_ib on `index` (for the scheduler's reservation, AmdRadeonScheduler::kIbRingWords).
  uint32_t ib_words(amd_radeon::RingIndex index) const;
  uint32_t fence_words(amd_radeon::RingIndex index) const;
  // 13.1: the UVD ring's packets (RadeonKmsCore's AmdRadeonUvdPackets) once UVD is up; null: calls on the UVD ring are refused.
  void set_uvd_packets(amd_radeon::IAmdRadeonCpPackets* uvd) { uvd_ = uvd; }
  // 13.2 (Aruba): the two VCE rings' packets (RadeonKmsCore's AmdRadeonVcePackets, one per ring for its fence slot) once VCE is up;
  // null: calls on that ring are refused. `ring` 0 is Vce1, 1 is Vce2.
  void set_vce_packets(uint32_t ring, amd_radeon::IAmdRadeonCpPackets* vce) {
    if (ring < 2) vce_[ring] = vce;
  }
  // The VCE command sizes (RadeonKmsCore.md 13.2: IB = command, address low, address high, size; fence = command, address low,
  // address high, sequence, trap, end).
  static constexpr uint32_t kVceIbWords = 4, kVceFenceWords = 6;

 private:
  bool gfx(amd_radeon::RingIndex index) const;
  int dma_engine(amd_radeon::RingIndex index) const;   // 0, 1, or -1
  pm4::IbCallConfig ib_config(amd_radeon::RingIndex index) const;
  pm4::FenceConfig fence_config(amd_radeon::RingIndex index) const;
  void refuse() { __atomic_add_fetch(&refused_, 1, __ATOMIC_RELAXED); }

  AmdEvergreenChip chip_;
  RingPacketConfig config_;
  amd_radeon::IAmdRadeonCpPackets* vce(amd_radeon::RingIndex index) const {
    return index == amd_radeon::RingIndex::Vce1 ? vce_[0] : index == amd_radeon::RingIndex::Vce2 ? vce_[1] : nullptr;
  }

  amd_radeon::IAmdRadeonCpPackets* uvd_ = nullptr;
  amd_radeon::IAmdRadeonCpPackets* vce_[2] = {};
  uint32_t refused_ = 0;
};

}  // namespace hardware::amd_evergreen
