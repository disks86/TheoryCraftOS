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

// The interrupts of GC 10.3 (docs/Hardware/AMD/Navi2x.md 14, after Navi1x.md 14; 7.3 step 10):
//   - the IH bring-up of OSSSYS 5.2 through AmdgpuCore's AmdCoreIh (14.2): the OSSSYS 5 register layout with IH_CHICKEN at its GFX10.3
//     location (0x048B4) on the versions that need the GPA bit, the IH doorbell (0x178 x 2), the self-interrupt write-pointer update,
//     RB_USED_INT_THRESHOLD = 0 on rings 1 and 2, and the IH clock-gating overrides;
//   - the NBIO side of the bring-up (interrupt control with the dummy page, the IH doorbell range, bus mastering) for NBIO 2.3 / 3.3
//     and 7.x;
//   - the classification of the GFX10.3 sources (14.4): CP faults and end of pipe, the SDMA sources with Navi 21's client IDs of
//     instances 2 (0x01) and 3 (0x05), VM faults, the DF ECC interrupt;
//   - the CP fault-interrupt enables of 7.3 step 10 and the SDMA trap enable.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio23.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio72.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kIhDoorbellNumber = 0x178;               // 4.1 (64-bit doorbell number)
inline constexpr uint32_t kIhClkSoftOverrides = 0xFC000000u;       // 14.2 step 5: IH_CLK_CTRL [31:26]
// 14.2 step 1: IH_CHICKEN at its GFX10.3 location 0x048B4 (OSSSYS segment 0, index 0x018D; the companion's IH_CHICKEN_Sienna_Cichlid).
inline constexpr uint32_t kIhChickenGfx103Index = reg::oss::kIhChickenSiennaCichlid.index;
static_assert(reg::oss::kIhChickenSiennaCichlid.segment == 0 && reg::oss::kIhChickenSiennaCichlid.index == 0x018D);

// 14.2: the IH register layout of an OSSSYS 5.x version: AmdgpuCore's OSSSYS 5 layout with IH_CHICKEN moved to its GFX10.3 location
// on 5.0.3, 5.2.0 and 5.2.1, and without IH_CHICKEN on the others (their bring-up never sets the GPA bit). nullptr for another version.
const amd_core::reg::IhLayout* ih_layout(IpVersion oss);

// The ring configuration of IH ring `index` (0-2) with its doorbell of 14.2 step 2 (ring 0: 0x178 x 2).
amd_core::IhRingConfig ih_ring_config(uint8_t index, bool virtual_function);

// The NBIO and PCI steps of the IH bring-up (AmdgpuCore's IIhPlatform) for the NBIO class of the chip.
class AmdNavi2xIhPlatform final : public amd_core::IIhPlatform {
 public:
  AmdNavi2xIhPlatform(AmdNavi2xNbio23& nbio, uint64_t dummy_page, amd_core::AmdCorePciFunction& pci)
      : nbio23_(&nbio), dummy_page_(dummy_page), pci_(pci) {}
  AmdNavi2xIhPlatform(AmdNavi2xNbio72& nbio, uint64_t dummy_page, amd_core::AmdCorePciFunction& pci)
      : nbio72_(&nbio), dummy_page_(dummy_page), pci_(pci) {}

  void nbio_interrupt_control() override;
  void nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t size) override;
  [[nodiscard]] bool enable_bus_mastering() override;
  // Whether the last doorbell-range request was refused by the NBIO class (a slot it cannot take).
  bool range_refused() const { return range_refused_; }

 private:
  AmdNavi2xNbio23* nbio23_ = nullptr;
  AmdNavi2xNbio72* nbio72_ = nullptr;
  uint64_t dummy_page_;
  amd_core::AmdCorePciFunction& pci_;
  bool range_refused_ = false;
};

enum class IhStatus : uint8_t { kOk, kUnsupported, kNoRing0, kBadRing, kMissingRegister, kBusMaster, kDoorbellRange };
const char* ih_status_name(IhStatus status);

class AmdNavi2xIh {
 public:
  // The OSSSYS version and segment bases of `id`. supported() is false for an OSSSYS version 14.2 does not cover.
  AmdNavi2xIh(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id);
  AmdNavi2xIh(const AmdNavi2xIh&) = delete;
  AmdNavi2xIh& operator=(const AmdNavi2xIh&) = delete;

  bool supported() const { return layout_ != nullptr; }
  // 14.2 with AmdgpuCore's bring-up, then RB_USED_INT_THRESHOLD = 0 in rings 1 and 2. The rings must be initialized with the
  // configurations of ih_ring_config(). `direct_firmware_load`: the GPA chicken bit of step 1 (with a bus-addressed ring 0).
  [[nodiscard]] IhStatus init(AmdNavi2xIhPlatform& platform, amd_core::AmdCoreIhRing* ring0, amd_core::AmdCoreIhRing* ring1,
                              amd_core::AmdCoreIhRing* ring2, bool direct_firmware_load, bool msi);
  void disable();
  bool enabled() const { return core_.enabled(); }
  // 14.2 step 5: clears (enable) or sets the IH_CLK_CTRL soft overrides [31:26].
  void set_clock_gating(bool enable);
  uint32_t process(const amd_core::AmdCoreIrqTable& table) { return core_.process_all(table); }
  amd_core::AmdCoreIh& core() { return core_; }

 private:
  amd_core::AmdCoreMmio& mmio_;
  const Navi2xIdentity& id_;
  const amd_core::reg::IhLayout* layout_;
  amd_core::AmdCoreIh core_;
};

// --- 14.4 sources --------------------------------------------------------------------------------------------------------------------

namespace navi2x_irq {
inline constexpr uint8_t kClientSdma0 = 0x08, kClientSdma1 = 0x09, kClientSdma2 = 0x01, kClientSdma3 = 0x05;
inline constexpr uint8_t kClientVmc = 0x12, kClientUtcl2 = 0x1B, kClientDf = 0x17, kClientGrbmCp = 0x14, kClientIh = 0x00;
inline constexpr uint8_t kSdmaFirstSource = 217, kSdmaLastSource = 247;
inline constexpr uint8_t kSdmaPageFault = 221, kSdmaPageNull = 222, kSdmaXnack = 223, kSdmaTrap = 224;
inline constexpr uint8_t kCpGeneric0 = 177, kCpGeneric2 = 178, kCpEcc = 197, kCpFatal = 201;
}  // namespace navi2x_irq

enum class Navi2xIrq : uint8_t {
  kOther,
  kCpEndOfPipe,              // 181, ring id = me / pipe / queue
  kCpBadOpcode,              // 183
  kCpPrivilegedRegister,     // 184
  kCpPrivilegedInstruction,  // 185
  kCpGeneric,                // 177
  kKiqFence,                 // 178
  kCpEcc,                    // 197
  kCpFatal,                  // 201
  kSdmaTrap,                 // 224
  kSdmaPageFault,            // 221, 222, 223
  kSdmaError,                // the other SDMA sources of 217-247
  kVmFault,                  // VMC (MMHUB) / UTCL2 (GFXHUB) source 0
  kDfEcc,                    // DF source 0 (Navi 21 with UMC ECC)
  kIhSelf,
};
struct Navi2xIrqClass {
  Navi2xIrq kind = Navi2xIrq::kOther;
  uint8_t instance = 0;   // SDMA: the instance; VM fault: 0 GFXHUB / 1 MMHUB
  uint8_t source = 0;
  bool retry = false;     // VM fault: a retry fault (bit 7 of src_data[1])
};
// 14.4. `sdma_instances` bounds the SDMA clients (instances 2 and 3 exist on Navi 21 only; elsewhere clients 0x01 and 0x05 are not SDMA).
[[nodiscard]] Navi2xIrqClass classify_navi2x(const amd_core::IvEntry& iv, uint32_t sdma_instances);

// 7.3 step 10 / 14.4: PRIV_REG, PRIV_INSTR and OPCODE_ERROR in CP_INT_CNTL_RING0 and _RING1 (graphics pipes 0, 1), and PRIV_REG and
// OPCODE_ERROR in CP_ME1_PIPE0-3_INT_CNTL (the compute pipes of ME 1, which have no PRIV_INSTR enable).
void set_cp_fault_interrupts(AmdNavi2xGfx& gfx, bool enable);
// 14.4: TIME_STAMP_INT_ENABLE of graphics pipe 0 or 1 (end of pipe), or of compute pipe 0-3 of ME 1. False for another pipe.
[[nodiscard]] bool set_cp_end_of_pipe_interrupt(AmdNavi2xGfx& gfx, uint32_t me, uint32_t pipe, bool enable);

}  // namespace hardware::amd_navi2x
