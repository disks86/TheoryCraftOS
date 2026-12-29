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

// The interrupt handler of a GC 11 part (Navi3x.md 14.1, 14.3, 14.6): the OSSSYS 6.0 and 6.1 register layouts for AmdgpuCore's IH
// controller (built from the generated OSSSYS tables of Navi3x.KernelRegisters.md), the rings a chip uses (ring 0 everywhere, ring 1 on
// the discrete parts, bus or GPU addressing by the firmware load type), the NBIO side of 14.3 (the interrupt control with the dummy page,
// the IH doorbell range of the chip's NBIO model), bring-up, disable (with the NBIO range off last), resume, and the IH clock gating and
// SRAM power gating of 14.3.
//
// The ring memory and the AmdCoreIhRing objects are the caller's (the device allocates them from DMA memory); AmdCoreIh processes them.
// Locking: init, disable, resume and the gating calls run on the device's bring-up thread; process() is AmdCoreIh's (one processor per
// ring at a time).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

// 14.1: OSSSYS 6.0 on GC 11.0.x, 6.1 on GFX11.5. OSSSYS 6.4 (the newest parts) has no registers in the companion: null (Open gaps).
const amd_core::reg::IhLayout* ih_layout(IpVersion osssys);
// 14.3 step 8: only OSSSYS 6.0 pulses WPTR_OVERFLOW_CLEAR before enabling.
bool ih_pulses_overflow_clear(IpVersion osssys);

// The rings of 14.1 and their configuration for AmdCoreIhRing.
struct IhRingPlan {
  bool has_ring1 = false;                // discrete parts only: the page-fault ring
  uint32_t ring0_bytes = amd_core::kIhRing0Bytes, ring1_bytes = amd_core::kIhRing1Bytes;
  // Bus addresses unless the PSP loads the firmware (14.3 step 3); doorbells 0x178 / 0x179 as 32-bit slots.
  amd_core::IhRingConfig ring0_config, ring1_config;
  amd_core::IhInitConfig init;           // the IH doorbell 0x178, MSI, the load type, discrete, the retry CAM (discrete, OSSSYS 6.0)
};
[[nodiscard]] IhRingPlan ih_ring_plan(const ChipInfo& chip, IpVersion osssys, bool psp_load, bool msi);

// Step 8 of 14.3 (bus mastering) is the PCI function's.
class IIhBusMaster {
 public:
  [[nodiscard]] virtual bool enable_bus_mastering() = 0;

 protected:
  constexpr IIhBusMaster() = default;
  ~IIhBusMaster() = default;
};

enum class IhStatus : uint8_t {
  kOk,
  kUnsupported,   // an OSSSYS version without a layout (6.4), or an NBIO model without the interrupt registers (7.11.4, 7.11.5)
  kBadConfig,     // a dummy page that is not 256-byte aligned or beyond 40 bits, rings that do not match the plan
  kNbio,          // an NBIO write failed (the IH doorbell range)
  kController,    // AmdCoreIh refused the rings (missing register, bad ring)
  kBusMaster,     // bus mastering could not be enabled
};
const char* ih_status_name(IhStatus status);

struct IhSetup {
  uint64_t dummy_page_bus = 0;   // the page the IH reads for an invalid address: bus address, 256-byte aligned, below 2^40
  bool psp_load = true;
  bool msi = true;
};

class AmdNavi3xIh final : private amd_core::IIhPlatform {
 public:
  // `bases` are the OSSSYS instance's segment bases from the discovery table.
  AmdNavi3xIh(amd_core::AmdCoreMmio& mmio, AmdNavi3xNbio& nbio, const ChipInfo& chip, IpVersion osssys, ArrayView<const uint32_t> bases,
              IIhBusMaster& bus);
  AmdNavi3xIh(const AmdNavi3xIh&) = delete;
  AmdNavi3xIh& operator=(const AmdNavi3xIh&) = delete;

  bool supported() const { return layout_ != nullptr; }
  const IhRingPlan& plan() const { return plan_; }
  // The plan init() will check the rings against, for this chip and OSSSYS version (the rings must be built from it).
  IhRingPlan plan_for(bool psp_load, bool msi) const { return ih_ring_plan(chip_, osssys_, psp_load, msi); }
  amd_core::AmdCoreIh* controller() { return controller_valid_ ? &controller_ : nullptr; }

  // 14.3 on `ring0` (and `ring1` on a discrete part; it must be null on an APU). The rings must have been built with the plan's
  // configurations for `setup` and initialized. Everything that can be refused is checked before the first write.
  [[nodiscard]] IhStatus init(const IhSetup& setup, amd_core::AmdCoreIhRing& ring0, amd_core::AmdCoreIhRing* ring1);
  // 14.6: every ring off (AmdCoreIh: self-interrupt update off, ENABLE_INTR and RB_ENABLE cleared, 1 ms), the read and write pointers
  // and their copies zeroed, then the NBIO IH doorbell range off last.
  void disable();
  // 14.3 again on the rings of the last init() (after a suspend or a reset).
  [[nodiscard]] IhStatus resume();
  bool enabled() const { return controller_valid_ && controller_.enabled(); }
  uint32_t process(const amd_core::AmdCoreIrqTable& table) { return controller_valid_ ? controller_.process_all(table) : 0; }

  // 14.3 clock gating: the five soft overrides of IH_CLK_CTRL (DBUS_MUX, OSSSYS_SHARE, LIMIT_SMN, DYN, REG) = 0 to allow gating, 1 to
  // force the clocks on. The register is written only when it changes.
  [[nodiscard]] IhStatus set_clock_gating(bool gate);
  // 14.3 SRAM power gating: MEM_POWER_CTRL_EN cleared, the ring-buffer and retry-CAM deep-sleep enables set with light sleep and shut
  // down off, then MEM_POWER_CTRL_EN set again.
  [[nodiscard]] IhStatus enable_sram_power_gating();
  // The way back (power gating off): MEM_POWER_CTRL_EN of the ring buffer and the retry CAM cleared, the first step of the enable
  // sequence. 14.3 gives only the enable sequence; with the control enables off the memories stay powered whatever sleep bits are set
  // (status file, Open gaps). The deep-sleep selection is left as it is, so enable_sram_power_gating() restores the same state.
  [[nodiscard]] IhStatus disable_sram_power_gating();
  // disable(), then the rings of the last init() forgotten (their owner is about to destroy them); resume() is refused until init().
  void release();

 private:
  // amd_core::IIhPlatform
  void nbio_interrupt_control() override;
  void nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t size) override;
  [[nodiscard]] bool enable_bus_mastering() override;
  [[nodiscard]] bool word(reg::Reg r, uint32_t* out) const;

  amd_core::AmdCoreMmio& mmio_;
  AmdNavi3xNbio& nbio_;
  const ChipInfo& chip_;
  IpVersion osssys_;
  ArrayView<const uint32_t> bases_;
  IIhBusMaster& bus_;
  const amd_core::reg::IhLayout* layout_;
  amd_core::AmdCoreIh controller_;
  bool controller_valid_;
  IhRingPlan plan_{};
  IhSetup setup_{};
  amd_core::AmdCoreIhRing* ring0_ = nullptr;
  amd_core::AmdCoreIhRing* ring1_ = nullptr;
  NbioStatus range_status_ = NbioStatus::kOk;
  uint32_t ih_slot_ = 0;
};

}  // namespace hardware::amd_navi3x
