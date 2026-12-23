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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

namespace hardware::amd_navi1x {
namespace {

// The 11.0.2 THM layout against the THM registers of Navi1x.KernelRegisters.md (segment 0 base 0x16600).
constexpr uint32_t thm_word(uint32_t mmio) { return mmio / 4 - reg::thm::kSegmentBases[0]; }
static_assert(amd_fw::thm::kThm11_0_2.thm_baco_cntl == thm_word(reg::thm::kThmBacoCntl));
static_assert(amd_fw::thm::kThm11_0_2.thm_thermal_int_ena == thm_word(reg::thm::kThmThermalIntEna));
static_assert(amd_fw::thm::kThm11_0_2.thm_thermal_int_ctrl == thm_word(reg::thm::kThmThermalIntCtrl));

}  // namespace

bool fw_block(amd_fw::Ip ip, Block* out) {
  switch (ip) {
    case amd_fw::Ip::Mp0: *out = Block::kMp0; return true;
    case amd_fw::Ip::Mp1: *out = Block::kMp1; return true;
    case amd_fw::Ip::Thm: *out = Block::kThm; return true;
    case amd_fw::Ip::Smuio: *out = Block::kSmuio; return true;
    case amd_fw::Ip::Gc: *out = Block::kGc; return true;
    case amd_fw::Ip::Nbio: *out = Block::kNbio; return true;
    case amd_fw::Ip::Pwr:
    case amd_fw::Ip::Count: break;
  }
  return false;
}

amd_fw::IpVersion fw_version(IpVersion version) { return amd_fw::ip(version.major, version.minor, version.revision); }

bool AmdNavi1xFwDevice::segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const {
  Block block = Block::kCount;
  if (instance != 0 || !fw_block(ip, &block)) [[unlikely]] return false;
  return layout_.segment_base(block, segment, dword_base);
}

uint32_t AmdNavi1xFwDevice::smn_read32(uint32_t address) {
  uint32_t value = 0xFFFFFFFFu;
  if (!gc_.mmio().pcie_read(address, &value)) [[unlikely]] return 0xFFFFFFFFu;
  return value;
}

void AmdNavi1xFwDevice::smn_write32(uint32_t address, uint32_t value) { (void)gc_.mmio().pcie_write(address, value); }

bool AmdNavi1xFwDevice::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  *out = amd_fw::GpuBuffer{};
  if (memory_ == nullptr) [[unlikely]] return false;
  return memory_->allocate(bytes, alignment, placement, out);
}

void AmdNavi1xFwDevice::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid()) return;
  if (memory_ != nullptr) memory_->release(buffer);
  buffer = amd_fw::GpuBuffer{};
}

uint64_t AmdNavi1xFwDevice::vram_bytes() const {
  const uint32_t mib = gc_.read(reg::nbio::kRccDev0Epf0RccConfigMemsize);
  if (mib == 0xFFFFFFFFu) [[unlikely]] return 0;
  return uint64_t{mib} << 20;
}

const amd_fw::thm::ThmLayout* navi1x_thm_layout() { return &amd_fw::thm::kThm11_0_2; }

bool smu_setup(amd_fw::IAmdFwDevice& device, const ChipInfo& chip, uint16_t pci_device, const IpLayout& layout, SmuSetup* out) {
  *out = SmuSetup{};
  const BlockLayout& mp1 = layout[Block::kMp1];
  if (!mp1.present) [[unlikely]] return false;
  amd_fw::Chip fw_chip = amd_fw::Chip::Other;
  if (chip.chip == Chip::kCyanSkillfish) {
    fw_chip = has_discovery_table(pci_device) ? amd_fw::Chip::CyanSkillfish2 : amd_fw::Chip::CyanSkillfish;
  }
  SmuSetup setup;
  setup.mp1 = fw_version(mp1.version);
  if (!amd_fw::smu_traits(fw_chip, setup.mp1, chip.apu, &setup.traits)) [[unlikely]] return false;
  if (setup.traits.family != amd_fw::SmuFamily::Swsmu || setup.traits.backend == amd_fw::swsmu::Backend::Count) [[unlikely]] return false;
  if (!amd_fw::resolve_mailbox(device, setup.traits.mailbox, &setup.mailbox)) [[unlikely]] return false;
  setup.thm = chip.apu ? nullptr : navi1x_thm_layout();   // Cyan Skillfish has no BACO (15.6)
  *out = setup;
  return true;
}

}  // namespace hardware::amd_navi1x
