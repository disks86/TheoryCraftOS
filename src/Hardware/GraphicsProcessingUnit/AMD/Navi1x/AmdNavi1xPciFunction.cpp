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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPciFunction.hpp"

namespace hardware::amd_navi1x {
namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kLowHalf = 0xFFFFu;
}  // namespace

void AmdNavi1xPciConfig::set_bus_master(bool enable) {
  // The command half only: a write of the status half would clear its error bits.
  const uint32_t command = pci_.read32(address_, kPciFnCommand) & kLowHalf;
  const uint32_t wanted = enable ? command | kPciFnCommandBusMaster : command & ~kPciFnCommandBusMaster;
  if (wanted != command) pci_.write32(address_, kPciFnCommand, wanted);
}

bool AmdNavi1xPciConfig::save_config() {
  saved_ = false;
  if (pci_.read32(address_, 0x00) == kAllOnes) [[unlikely]] return false;
  command_ = pci_.read32(address_, kPciFnCommand) & kLowHalf;
  for (size_t i = 0; i < sizeof(kSavedHeader) / sizeof(kSavedHeader[0]); ++i) header_[i] = pci_.read32(address_, kSavedHeader[i]);
  pcie_ = pci_.find_capability(address_, kPciFnExpressCapability);
  for (size_t i = 0; i < sizeof(kSavedPcie) / sizeof(kSavedPcie[0]); ++i) {
    pcie_control_[i] = pcie_ != 0 ? pci_.read32(address_, static_cast<uint16_t>(pcie_ + kSavedPcie[i])) & kLowHalf : 0;
  }
  saved_ = true;
  return true;
}

bool AmdNavi1xPciConfig::restore_config() {
  if (!saved_) [[unlikely]] return false;
  if (pci_.read32(address_, 0x00) == kAllOnes) [[unlikely]] return false;
  // Decode off while the BARs are written back, so no half-written address decodes.
  pci_.write32(address_, kPciFnCommand, command_ & ~(kPciFnCommandMemory | kPciFnCommandBusMaster | 1u));
  for (size_t i = 0; i < sizeof(kSavedHeader) / sizeof(kSavedHeader[0]); ++i) pci_.write32(address_, kSavedHeader[i], header_[i]);
  if (pcie_ != 0) {
    for (size_t i = 0; i < sizeof(kSavedPcie) / sizeof(kSavedPcie[0]); ++i) {
      pci_.write32(address_, static_cast<uint16_t>(pcie_ + kSavedPcie[i]), pcie_control_[i]);   // status halves written as 0: unchanged
    }
  }
  pci_.write32(address_, kPciFnCommand, command_);
  return true;
}

bool AmdNavi1xPciConfig::function_reset() {
  const uint16_t pcie = pci_.find_capability(address_, kPciFnExpressCapability);
  if (pcie == 0) [[unlikely]] return false;
  const uint32_t capabilities = pci_.read32(address_, static_cast<uint16_t>(pcie + kPcieDeviceCapabilities));
  if (capabilities == kAllOnes || (capabilities & kPcieFlrCapable) == 0) [[unlikely]] return false;
  const uint16_t control = static_cast<uint16_t>(pcie + kPcieDeviceControl);
  // Outstanding requests finish first (the reset would drop their completions). A function that keeps them pending is reset anyway, as
  // the specification allows once the wait has run out.
  (void)driver::IRegisterSpace::poll(time_, kFlrPendingTimeoutUs, 1000, [this, control] {
    return (pci_.read32(address_, control) & kPcieTransactionsPending) == 0;
  });
  pci_.write32(address_, control, (pci_.read32(address_, control) & kLowHalf) | kPcieInitiateFlr);
  time_.delay_us(kFlrRecoveryUs);
  return pci_.read32(address_, 0x00) != kAllOnes;
}

}  // namespace hardware::amd_navi1x
