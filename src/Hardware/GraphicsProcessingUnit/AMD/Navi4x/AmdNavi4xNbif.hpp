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

// NBIF 6.3.1, HDP 7.0 and PCIE 6.1 programming of docs/Hardware/AMD/Navi4x.md: the doorbell routing entries (section 4), the strap fix
// and HDP remap of the common bring-up (7.2 step 1), the self-ring aperture (section 4), the HDP flush and memory power (6.5), PCIe
// ASPM (15.3), the IH interrupt control (14.2 step 2), the video memory size (section 4) and the security-OS check of 7.1.
//
// The doorbell aperture enable (RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN) is in neither Navi4x.KernelRegisters.md nor the AmdgpuCore NBIF 6.3.1
// layout; its place is taken from the NBIO 6.3.2 table of Navi4x.Gc121Registers.md (see kDoorbellAperEn below and the status file).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"

namespace hardware::amd_navi4x {

// --- Section 4: GDC_S2A0_S2A_DOORBELL_ENTRY_n_CTRL (every entry has the field layout of entry 0).
inline constexpr uint32_t kS2aEntryGfx = 0x30000007u;      // entry 0, whole register
inline constexpr uint32_t kS2aEntryGfx2 = 0x3000000Du;     // entry 3, whole register
inline constexpr uint32_t kS2aIhRangeSize = 8, kS2aVcnRangeSize = 8;
enum class S2aEntry : uint8_t { kGfx = 0, kIh = 1, kSdma = 2, kGfx2 = 3, kVcn0 = 4, kVcn1OrVpe = 5 };
reg::Reg s2a_register(S2aEntry entry);
// The value of a read-modify-written entry: ENABLE, AWID, RANGE_OFFSET, RANGE_SIZE and AWADDR replaced in `old`, the other bits kept.
uint32_t s2a_value(uint32_t old, uint32_t awid, uint32_t range_offset, uint32_t range_size, uint32_t awaddr);

enum class S2aStatus : uint8_t { kOk, kBadValue };
// Entries 0 and 3 (whole-register values).
void s2a_program_gfx(AmdNavi4xMmio& mmio);
// Entry 1: AWID 0, offset = IH doorbell dword index, size 8, AWADDR 0.
[[nodiscard]] S2aStatus s2a_program_ih(AmdNavi4xMmio& mmio, uint32_t ih_doorbell_index);
// Entry 2: AWID 0xE, offset = SDMA 0 doorbell dword index, size 20 x engines, AWADDR 3.
[[nodiscard]] S2aStatus s2a_program_sdma(AmdNavi4xMmio& mmio, uint32_t sdma0_doorbell_index, uint32_t engines);
// Entry 4 (VCN 0: AWID 4, AWADDR 4) and 5 (VCN 1: AWID 7, AWADDR 7; VPE: AWID 0xF, AWADDR 0xF), size 8.
enum class S2aSecondEngine : uint8_t { kVcn1, kVpe };
[[nodiscard]] S2aStatus s2a_program_vcn0(AmdNavi4xMmio& mmio, uint32_t doorbell_index);
[[nodiscard]] S2aStatus s2a_program_entry5(AmdNavi4xMmio& mmio, S2aSecondEngine engine, uint32_t doorbell_index);
// Disable a range: RANGE_SIZE = 0, the enable bit as it was.
void s2a_disable(AmdNavi4xMmio& mmio, S2aEntry entry);

// --- 7.2 step 1
// Section 4: RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN, NBIO segment 2 index 0xC0, BIF_DOORBELL_APER_EN bit 0. Navi4x.Gc121Registers.md lists it
// for NBIO 6.3.2, whose other NBIF registers this unit uses (RCC_CONFIG_MEMSIZE 2:0xC3, BIF_BX0_INTERRUPT_CNTL 2:0xF1, the self-ring
// registers 2:0xF3..0xF5) sit where the NBIF 6.3.1 companion puts them; the 6.3.1 place is assumed to be the same (status file).
inline constexpr reg::Reg kDoorbellAperEn{reg::Block::kNbio, 2, 0x00C0};
inline constexpr driver::RegisterField kDoorbellAperEn_BifDoorbellAperEn{0, 1};
// Sets or clears BIF_DOORBELL_APER_EN (read-modify-write, the other bits kept). False when the NBIO segment 2 base is unknown.
[[nodiscard]] bool set_doorbell_aperture(AmdNavi4xMmio& mmio, bool enable);
// Clear RCC_DEV0_EPF2_STRAP2.STRAP_NO_SOFT_RESET_DEV0_F2.
void clear_no_soft_reset_strap(AmdNavi4xMmio& mmio);
// The remap hole of section 4: 0x80000 - 0x1000 with 4 KiB CPU pages on a physical function; otherwise none, and the "remap" offset is
// the byte offset of BIF_BX_PF0_HDP_MEM_COHERENCY_FLUSH_CNTL.
struct HdpRemap {
  bool hole = false;             // user space can map the flush page
  uint32_t mem_flush_byte = 0;   // byte offset of the memory flush register in the register BAR
  uint32_t reg_flush_byte = 0;
};
inline constexpr uint32_t kHdpRemapHole = 0x80000u - 0x1000u;
HdpRemap hdp_remap(AmdNavi4xMmio& mmio, uint32_t cpu_page_bytes, bool virtual_function);
// Writes BIF_BX0_REMAP_HDP_MEM/REG_FLUSH_CNTL with the remap offsets (only with a hole).
void program_hdp_remap(AmdNavi4xMmio& mmio, const HdpRemap& remap);
// 6.5: the CPU-side HDP flush: write 1 to the memory flush register (remapped or not), then read it back to post the write.
void hdp_flush(AmdNavi4xMmio& mmio, const HdpRemap& remap);

// Section 4: the self-ring aperture at the doorbell BAR's bus address (EN 1, MODE 1, SIZE 0); disabling writes CNTL 0.
void set_selfring_aperture(AmdNavi4xMmio& mmio, bool enable, uint64_t doorbell_bus_address);

// 6.5: HDP memory power. Shut-down mode for both memories when `gate`, nothing enabled otherwise.
void set_hdp_memory_power(AmdNavi4xMmio& mmio, bool gate);

// 15.3 steps 5 and 9: the configuration-space half of ASPM, on the GPU's PCI function.
class IAmdNavi4xPcieConfig {
 public:
  // Step 5: clear "LTR mechanism enable" in Device Control 2; with the LTR extended capability write kLtrMaxLatency to its maximum
  // snoop latency dword.
  virtual void disable_ltr() = 0;
  // Step 9's condition: the root complex and every switch above the device support LTR.
  [[nodiscard]] virtual bool ltr_path_supported() const = 0;
  // Step 9's last part: set "LTR mechanism enable" in Device Control 2.
  virtual void enable_ltr() = 0;

 protected:
  constexpr IAmdNavi4xPcieConfig() = default;
  ~IAmdNavi4xPcieConfig() = default;
};

// IAmdNavi4xPcieConfig on a function of a PCI bus (PCI Express capability 0x10 version 2 or later; LTR extended capability 0x18). The
// path check walks the bridges whose secondary bus is the child's up to the root port: each needs a version 2 PCI Express capability with
// DEVCAP2 "LTR mechanism supported" (bit 11), and so does the device. Without a bus, a PCI Express capability or a version 2 one, nothing
// is written and the path counts as not supporting LTR.
class AmdNavi4xPcieConfig final : public IAmdNavi4xPcieConfig {
 public:
  AmdNavi4xPcieConfig(const IPciBus* bus, PciAddress address) : bus_(bus), address_(address) {}
  void disable_ltr() override;
  [[nodiscard]] bool ltr_path_supported() const override;
  void enable_ltr() override;

 private:
  // The offset of a version 2+ PCI Express capability of `at`, 0 without one; `type` gets the device/port type.
  uint16_t pcie_v2(PciAddress at, uint8_t* type) const;
  // The offset of the LTR extended capability, 0 when absent.
  uint16_t ltr_capability() const;
  void set_ltr_enable(bool enable);

  const IPciBus* bus_;
  PciAddress address_;
};
inline constexpr uint8_t kPciCapPcie = 0x10;
inline constexpr uint16_t kPciExtCapLtr = 0x0018;
inline constexpr uint16_t kPcieDevCap2Offset = 0x24, kPcieDevCtl2Offset = 0x28;
inline constexpr uint32_t kDevCap2LtrSupported = 1u << 11, kDevCtl2LtrEnable = 1u << 10;
inline constexpr uint32_t kLtrMaxLatency = 0x10011001;   // step 5: both the snoop and the no-snoop latency
inline constexpr uint8_t kPciePortRoot = 4;

// 15.3: PCIe ASPM. Every register step read-modify-write, skipped when unchanged. The configuration-space steps 5 and 9 go through
// `config` (null: skipped, and step 9 is not done). False when the PCIE block is absent from the discovery table (ASPM is then left as
// firmware set it); nothing is written then.
[[nodiscard]] bool program_aspm(AmdNavi4xMmio& mmio, IAmdNavi4xPcieConfig* config);
inline constexpr uint32_t kLtrControlValue = 0x35EB;

// 14.2 step 2: BIF_BX0_INTERRUPT_CNTL2 = dummy page >> 8; IH_DUMMY_RD_OVERRIDE and IH_REQ_NONSNOOP_EN cleared. False for an address that
// is not 256-byte aligned or does not fit 40 bits.
[[nodiscard]] bool program_interrupt_control(AmdNavi4xMmio& mmio, uint64_t dummy_page_bus_address);

// Section 4: the video memory size in MiB from RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE (0xFFFFFFFF while the memory is not ready).
uint32_t vram_mib(AmdNavi4xMmio& mmio);

// 15.9 / AmdgpuCore.md 7.1 step 2: RCC_DEV0_EPF0_RCC_IOV_FUNC_IDENTIFIER (bit 0 this function is a VF, bit 31 IOV enabled). Neither
// Navi4x.md nor AmdgpuCore.md gives its word offset ("per NBIO version"); NBIO segment 2 index 0xC5 is taken from the NBIF 6.3.1 register
// header of the reference tree (a fact, recorded in the status file), next to RCC_CONFIG_MEMSIZE 2:0xC3 and the aperture enable 2:0xC0.
inline constexpr reg::Reg kRccIovFuncIdentifier{reg::Block::kNbio, 2, 0x00C5};
// The amd_core SR-IOV capability word (amd_core::sriov_cap) of this function. `hypervisor_present` marks a function passed through to a
// guest (no IOV bit set). A register that reads all ones gives 0 (or pass-through), as amd_core::detect_virtualization does.
uint32_t virtualization_caps(AmdNavi4xMmio& mmio, bool hypervisor_present);

// 7.1: MPASP_SMN_C2PMSG_81 non-zero means the security OS is alive (the card needs a reset before bring-up on a discrete card).
bool sos_alive(AmdNavi4xMmio& mmio);
// 7.1 / 15.5: on resume from S3 the register is read twice 100 ms apart; a change means the security OS kept running (reset needed).
bool sos_changed_across_resume(AmdNavi4xMmio& mmio);

}  // namespace hardware::amd_navi4x
