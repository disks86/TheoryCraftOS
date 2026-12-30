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

// The PCI function of an Evergreen / Northern Islands GPU (docs/Hardware/AMD/EvergreenNorthernIslands.md 4, 15.3 - 15.5): its BARs
// (BAR0 the VRAM aperture, BAR2 the registers), the command register, the 15.3 config reset, the PCIe capability's max read request,
// the upstream bridge's link speeds for 15.4, and the expansion ROM. Everything goes through configuration space (IPciBus), which the
// PCI specification defines; nothing here is specific to a host architecture.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenReset.hpp"

namespace hardware::amd_evergreen {

namespace pci {
inline constexpr uint16_t kCommand = 0x04;
inline constexpr uint32_t kCommandMemory = 1u << 1, kCommandBusMaster = 1u << 2;
inline constexpr uint16_t kHeaderType = 0x0C;     // byte 2 of the dword: header type (bits 6:0)
inline constexpr uint16_t kBar0 = 0x10;
inline constexpr uint16_t kBusNumbers = 0x18;     // type 1 header: primary, secondary, subordinate
inline constexpr uint16_t kRomAddress = 0x30;     // type 0 header
inline constexpr uint32_t kRomEnable = 1u, kRomAddressMask = 0xFFFFF800u;
inline constexpr uint8_t kCapabilityPcie = 0x10;
inline constexpr uint16_t kPcieDeviceControl = 0x08;   // from the capability
inline constexpr uint16_t kPcieLinkCapabilities = 0x0C;
inline constexpr uint32_t kMaxReadRequestShift = 12, kMaxReadRequestMask = 7u << 12;
inline constexpr uint16_t kConfigResetOffset = 0x7C;   // 15.3 step 4
inline constexpr uint32_t kConfigResetValue = 0x39D5E86Bu;
}  // namespace pci

struct PciBarInfo {
  uint64_t base = 0;
  uint64_t bytes = 0;
  bool wide = false;
};

// The function at `address` of `bus`. Configuration accesses are dword-wide (IPciBus); a sub-dword write keeps the other bytes, and a
// write to the command register never writes ones into the status half (write-one-to-clear bits).
class AmdEvergreenPciFunction final : public IAmdEvergreenPciFunction, public IAmdEvergreenPcieCapability {
 public:
  AmdEvergreenPciFunction(const IPciBus& bus, PciAddress address) : bus_(bus), address_(address) {}

  // Memory BAR `index` (0 - 5) sized by the all-ones probe with decoding off meanwhile. False for an I/O BAR, an unimplemented one, or
  // a 64-bit BAR at index 5.
  [[nodiscard]] bool read_bar(uint8_t index, PciBarInfo* out);
  // 4: BAR0 is the VRAM aperture and BAR2 the registers (both 64-bit); the register BAR follows the aperture.
  [[nodiscard]] bool find_bars(PciBarInfo* vram, PciBarInfo* registers);

  // Memory decoding on (needed for the BARs) and bus mastering as asked. False if the function does not take the bits.
  [[nodiscard]] bool enable_memory();
  [[nodiscard]] bool set_bus_master(bool on);

  // 15.3 steps 3 and 4.
  bool clear_bus_master() override { return set_bus_master(false); }
  [[nodiscard]] bool config_reset() override;

  // The PCIe Device Control register's max read request size (15.5).
  [[nodiscard]] bool max_read_request(uint32_t* bytes) override;
  [[nodiscard]] bool set_max_read_request(uint32_t bytes) override;

  // 15.4: whether the function has a PCIe capability, and the link speeds its upstream bridge supports (Link Capabilities max speed:
  // 2 is 5 GT/s, 3 or more 8 GT/s). Without a bridge found the speeds stay false (gen 2 is then left alone).
  PcieLinkFacts link_facts();

  // The expansion ROM: its base and size from the ROM BAR, or false if it has none assigned.
  [[nodiscard]] bool rom_bar(uint64_t* base, uint64_t* bytes);
  // Decoding of the ROM on or off (the address bits stay as assigned).
  void set_rom_enabled(bool on);

  const IPciBus& bus() const { return bus_; }
  PciAddress address() const { return address_; }

 private:
  uint32_t read32(uint16_t offset) const { return bus_.read32(address_, offset); }
  void write32(uint16_t offset, uint32_t value) const { bus_.write32(address_, offset, value); }
  void write_command(uint32_t command_bits);
  [[nodiscard]] bool find_upstream_bridge(PciAddress* out) const;

  const IPciBus& bus_;
  PciAddress address_;
};

}  // namespace hardware::amd_evergreen
