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

// The PCI function of a Navi 1x GPU as the reset of 15.1 needs it (IAmdNavi1xPciFunction), over the configuration space the PCI layer lends
// (IPciBus): bus mastering (command bit 2), the save and restore around a reset, and the function-level reset of the PCI Express
// capability.
//
// What is saved: the type-0 header words a reset clears and the driver relies on (command, cache line / latency, BARs 0-5, the expansion
// ROM, the interrupt line), and the control registers of the PCI Express capability (device control, link control, device control 2, link
// control 2). The status halves are never written back (their error bits clear on a 1). The command register is restored last, so the BARs
// hold their addresses before decode comes back. MSI is not saved: the interrupt handler programs it again in the bring-up that follows
// every reset.
//
// The function-level reset (PCI Express base specification, device capabilities bit 28 "Function Level Reset Capability", device control
// bit 15 "Initiate Function Level Reset"): the transactions-pending bit (device status bit 5) is waited out for up to 100 ms, the reset is
// started, and the function is given the 100 ms the specification grants before it must answer configuration requests again. A function
// without the capability, or without a PCI Express capability, answers false: the platform has no way to reset it.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint16_t kPciFnCommand = 0x04;
inline constexpr uint32_t kPciFnCommandMemory = 1u << 1;
inline constexpr uint32_t kPciFnCommandBusMaster = 1u << 2;
inline constexpr uint8_t kPciFnExpressCapability = 0x10;
inline constexpr uint16_t kPcieDeviceCapabilities = 0x04, kPcieDeviceControl = 0x08, kPcieLinkControl = 0x10;
inline constexpr uint16_t kPcieDeviceControl2 = 0x28, kPcieLinkControl2 = 0x30;
inline constexpr uint32_t kPcieFlrCapable = 1u << 28;
inline constexpr uint32_t kPcieInitiateFlr = 1u << 15;
inline constexpr uint32_t kPcieTransactionsPending = 1u << (16 + 5);   // device status bit 5, in the upper half of the control dword
inline constexpr uint64_t kFlrPendingTimeoutUs = 100'000;
inline constexpr uint64_t kFlrRecoveryUs = 100'000;

class AmdNavi1xPciConfig final : public IAmdNavi1xPciFunction {
 public:
  AmdNavi1xPciConfig(const IPciBus& pci, PciAddress address, driver::ITimeSource& time) : pci_(pci), address_(address), time_(time) {}
  AmdNavi1xPciConfig(const AmdNavi1xPciConfig&) = delete;
  AmdNavi1xPciConfig& operator=(const AmdNavi1xPciConfig&) = delete;

  void set_bus_master(bool enable) override;
  // False when the function does not answer (its vendor/device dword reads all-ones).
  [[nodiscard]] bool save_config() override;
  // False without an earlier save, or when the function no longer answers.
  [[nodiscard]] bool restore_config() override;
  [[nodiscard]] bool function_reset() override;

  bool saved() const { return saved_; }

 private:
  // The header dwords kept across a reset (offsets in configuration space).
  static constexpr uint16_t kSavedHeader[] = {0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x30, 0x3C};
  static constexpr uint16_t kSavedPcie[] = {kPcieDeviceControl, kPcieLinkControl, kPcieDeviceControl2, kPcieLinkControl2};

  const IPciBus& pci_;
  PciAddress address_;
  driver::ITimeSource& time_;
  bool saved_ = false;
  uint16_t pcie_ = 0;   // the PCI Express capability's offset at the save, 0 without one
  uint32_t command_ = 0;
  uint32_t header_[sizeof(kSavedHeader) / sizeof(kSavedHeader[0])] = {};
  uint32_t pcie_control_[sizeof(kSavedPcie) / sizeof(kSavedPcie[0])] = {};
};

}  // namespace hardware::amd_navi1x
