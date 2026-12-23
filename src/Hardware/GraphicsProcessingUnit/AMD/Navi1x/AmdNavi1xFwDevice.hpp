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

// What the AMD firmware unit (FirmwarePspSmu, hardware::amd_fw) needs from a Navi 1x device (FirmwarePspSmu.md section 4): the register BAR,
// the segment bases of the IP layout (AmdNavi1xDiscovery: the discovery table or the fixed 5.1 bases), SMN access through the PCIE pair of
// 6.2, the HDP flush and invalidate of 9.4, GPU buffers, and the VRAM size of section 4. Also the SMU setup of 15.6 for this family: the
// swsmu mailbox (MP1 C2PMSG_66/90/82), the back end the MP1 version selects, and the THM layout BACO needs on MP1 11.
//
// GPU buffers come from an IAmdNavi1xGpuMemory the caller lends (the memory layer of section 9 places them in VRAM or GTT). Without one
// allocate() fails, which the firmware unit reports as "no memory"; reset (15.1) and the SMU messages need no buffer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"

namespace hardware::amd_navi1x {

// GPU-visible buffers for the firmware unit (VRAM or GTT, VMID 0). Implemented by the memory layer; a test lends a fake.
class IAmdNavi1xGpuMemory {
 public:
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) = 0;
  virtual void release(amd_fw::GpuBuffer& buffer) = 0;

 protected:
  constexpr IAmdNavi1xGpuMemory() = default;
  ~IAmdNavi1xGpuMemory() = default;
};

// The firmware unit's block of a layout block (Pwr has none on Navi 1x: false).
[[nodiscard]] bool fw_block(amd_fw::Ip ip, Block* out);
amd_fw::IpVersion fw_version(IpVersion version);

class AmdNavi1xFwDevice final : public amd_fw::IAmdFwDevice {
 public:
  AmdNavi1xFwDevice(AmdNavi1xGc& gc, AmdNavi1xGmc& gmc, const IpLayout& layout, IAmdNavi1xGpuMemory* memory = nullptr)
      : gc_(gc), gmc_(gmc), layout_(layout), memory_(memory) {}
  AmdNavi1xFwDevice(const AmdNavi1xFwDevice&) = delete;
  AmdNavi1xFwDevice& operator=(const AmdNavi1xFwDevice&) = delete;

  void set_memory(IAmdNavi1xGpuMemory* memory) { memory_ = memory; }

  driver::IRegisterSpace& registers() override { return gc_.space(); }
  // Navi 1x has one instance of each block the firmware unit names (SDMA, which has two, is not among them).
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override;
  // SMN through the PCIE pair; a failed access reads 0xFFFFFFFF and drops a write (the device is gone).
  uint32_t smn_read32(uint32_t address) override;
  void smn_write32(uint32_t address, uint32_t value) override;
  void hdp_flush() override { gmc_.hdp_flush(); }
  void hdp_invalidate() override { gmc_.hdp_invalidate(); }
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;
  // RCC_CONFIG_MEMSIZE in MiB (0 while it reads 0xFFFFFFFF: the chip has not come out of reset, section 4).
  uint64_t vram_bytes() const override;

 private:
  AmdNavi1xGc& gc_;
  AmdNavi1xGmc& gmc_;
  const IpLayout& layout_;
  IAmdNavi1xGpuMemory* memory_;
};

// The THM layout of Navi 1x for the firmware unit (BACO on MP1 11 needs THM_BACO_CNTL). The firmware unit keys its THM layouts by version and
// has 11.0.2; Navi 1x's THM is 11.0.x with an unstated minor (1.3), so the 11.0.2 layout is used only after its offsets of the three
// registers Navi1x.md names (THM_BACO_CNTL 0x81, THM_THERMAL_INT_ENA 0x0A, THM_THERMAL_INT_CTRL 0x0B, THM segment 0) are checked against
// the generated registers at compile time.
const amd_fw::thm::ThmLayout* navi1x_thm_layout();

// 15.6: the swsmu mailbox and back end of the device's MP1 version (11.0.0 Navi 10, 11.0.5 Navi 14, 11.0.9 Navi 12, 11.0.8 Cyan Skillfish).
struct SmuSetup {
  amd_fw::IpVersion mp1;
  amd_fw::SmuTraits traits;
  amd_fw::ResolvedMailbox mailbox;
  const amd_fw::thm::ThmLayout* thm = nullptr;
};
[[nodiscard]] bool smu_setup(amd_fw::IAmdFwDevice& device, const ChipInfo& chip, uint16_t pci_device, const IpLayout& layout, SmuSetup* out);

// The SMU objects of the firmware unit over one device: the mailbox, the control layer and the power transitions (BACO, mode 1).
// `bios_scratch0_dword` is BIOS_SCRATCH_0 (AtomBios firmware_info, 0x05C9 on legacy images): BACO exit clears scratch 6 and 7.
class AmdNavi1xSmu {
 public:
  AmdNavi1xSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, const SmuSetup& setup, uint32_t bios_scratch0_dword)
      : mailbox_(device.registers(), time, setup.mailbox, amd_fw::swsmu::kBackends[static_cast<uint32_t>(setup.traits.backend)]),
        control_(mailbox_, setup.mp1, setup.traits.backend),
        power_(device, time, control_, setup.thm, nullptr, bios_scratch0_dword) {}
  AmdNavi1xSmu(const AmdNavi1xSmu&) = delete;
  AmdNavi1xSmu& operator=(const AmdNavi1xSmu&) = delete;

  amd_fw::SwsmuMailbox& mailbox() { return mailbox_; }
  amd_fw::AmdFwSmuControl& control() { return control_; }
  amd_fw::AmdFwSmuPower& power() { return power_; }
  // Whether this back end has a message (absent ones are never sent).
  bool has(amd_fw::swsmu::Message message) const {
    return mailbox_.map().messages[static_cast<uint32_t>(message)].number != amd_fw::swsmu::kAbsent;
  }

 private:
  amd_fw::SwsmuMailbox mailbox_;
  amd_fw::AmdFwSmuControl control_;
  amd_fw::AmdFwSmuPower power_;
};

}  // namespace hardware::amd_navi1x
