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

// The third block of the GC 11 bring-up (Navi3x.md 7.1 step 3) as amd_core::IAmdBlock for AmdCore's sequencer: the interrupt handler
// of section 14 over AmdNavi3xIh.
//
//   - sw_init: the ring memory of 14.1 from the kernel GTT memory (AmdNavi3xMemory, so after GMC's software init): ring 0 everywhere and
//     ring 1 on the discrete parts, each with the two pointer-copy words after it in bus-address mode;
//   - hw_init: the AmdCoreIhRing objects over that memory (their write-pointer slots come from the device's write-back page, which exists
//     once GMC's hardware init has run, IBringUpPlatform::after_gmc_hw_init), then 14.3 with the dummy page of AmdNavi3xMemory. The ring
//     address is the GART address when the PSP loads firmware and the bus address otherwise (14.3 step 3);
//   - clock gating: IH_CLK_CTRL (14.3); power gating: the IH SRAM power gating of 14.3 (on), MEM_POWER_CTRL_EN cleared (off);
//   - suspend: 14.6 disable; resume: 14.3 again on the same rings (the sequencer resumes IH in phase 1, with COMMON and GMC);
//   - hw_fini: 14.6 disable and the rings destroyed (their write-back slots freed); sw_fini: the ring memory released.
//
// Not thread-safe: the device's bring-up thread runs the block. The rings it builds are processed by AmdCoreIh (controller()).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

// The device's write-back page, which the platform creates after GMC's hardware init; null before (or after it is gone).
class IIhWritebackSource {
 public:
  virtual amd_core::AmdCoreWriteback* ih_writeback() = 0;

 protected:
  constexpr IIhWritebackSource() = default;
  ~IIhWritebackSource() = default;
};

// Why the block's last call failed.
enum class IhBlockStatus : uint8_t {
  kOk,
  kUnsupported,   // an OSSSYS version without a layout (AmdNavi3xIh::supported() false)
  kMemory,        // the ring memory could not be allocated (see memory_status) or is not word-aligned
  kNoWriteback,   // no write-back page yet, or no free slot in it for a ring's pointers
  kRing,          // AmdCoreIhRing refused its memory or configuration
  kIh,            // 14.3 / the gating failed in AmdNavi3xIh (see ih_status)
  kNotReady,      // a stage ran out of order (hw_init before sw_init, resume without a hardware init)
};
const char* ih_block_status_name(IhBlockStatus status);

struct IhBlockConfig {
  bool psp_load = true;                         // the PSP loads firmware: rings at GART addresses (14.3 step 3)
  bool msi = true;
  driver::IRegisterSpace* doorbells = nullptr;  // BAR 2: the rings' read pointers are written through it (14.3 step 4.5)
};

class AmdNavi3xIhBlock final : public amd_core::IAmdBlock {
 public:
  AmdNavi3xIhBlock(AmdNavi3xIh& ih, AmdNavi3xMemory& memory, amd_core::AmdCoreMmio& mmio, IIhWritebackSource& writeback,
                   const IhBlockConfig& config)
      : ih_(ih), memory_(memory), mmio_(mmio), writeback_(writeback), config_(config) {}
  ~AmdNavi3xIhBlock();
  AmdNavi3xIhBlock(const AmdNavi3xIhBlock&) = delete;
  AmdNavi3xIhBlock& operator=(const AmdNavi3xIhBlock&) = delete;

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kIh; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }   // nothing of 14 waits for late init
  void set_clock_gating(bool enable) override;
  void set_power_gating(bool enable) override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  const IhRingPlan& plan() const { return plan_; }
  amd_core::AmdCoreIhRing* ring0() { return ring0_.ring.get(); }
  amd_core::AmdCoreIhRing* ring1() { return ring1_.ring.get(); }
  const GttBuffer& ring0_memory() const { return ring0_.buffer; }
  const GttBuffer& ring1_memory() const { return ring1_.buffer; }
  bool enabled() const { return ih_.enabled(); }
  IhBlockStatus status() const { return status_; }
  IhStatus ih_status() const { return ih_status_; }
  MemoryStatus memory_status() const { return memory_status_; }

 private:
  struct RingSlot {
    GttBuffer buffer;
    Optional<amd_core::AmdCoreIhRing> ring;
  };

  [[nodiscard]] bool fail(IhBlockStatus status);
  [[nodiscard]] bool allocate(uint32_t ring_bytes, bool bus_address, RingSlot* slot);
  [[nodiscard]] bool build_ring(const amd_core::IhRingConfig& ring_config, uint32_t ring_bytes, amd_core::AmdCoreWriteback& wb,
                                RingSlot* slot);
  void release(RingSlot* slot);

  AmdNavi3xIh& ih_;
  AmdNavi3xMemory& memory_;
  amd_core::AmdCoreMmio& mmio_;
  IIhWritebackSource& writeback_;
  const IhBlockConfig& config_;
  IhRingPlan plan_{};
  RingSlot ring0_, ring1_;
  bool hw_up_ = false;
  IhBlockStatus status_ = IhBlockStatus::kOk;
  IhStatus ih_status_ = IhStatus::kOk;
  MemoryStatus memory_status_ = MemoryStatus::kOk;
};

}  // namespace hardware::amd_navi3x
