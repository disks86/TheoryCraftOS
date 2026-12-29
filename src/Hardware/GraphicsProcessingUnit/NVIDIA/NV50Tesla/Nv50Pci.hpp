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

// The PCI side of an NV50-family function (docs/Hardware/Nvidia/NV50Tesla.md section 4): its configuration space as a register space,
// the walk that finds BAR0, BAR1 and BAR3 with their sizes, memory decoding and bus mastering, and the MSI capability with the re-arm
// through the real configuration space (config byte 0x68 = 0xff) that G80, G84, G86, G92 and MCP79/7A need.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kPciId = 0x00, kPciCommand = 0x04, kPciClass = 0x08;
inline constexpr uint16_t kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
inline constexpr uint32_t kPciMsiRearm = 0x68;      // section 4: 0xff written here re-arms the MSI
inline constexpr uint8_t kPciMsiRearmValue = 0xff;
inline constexpr uint16_t kNvidiaVendor = 0x10de;
inline constexpr uint64_t kNv50Bar0Bytes = 0x1000000;   // 16 MiB of registers (section 4)
constexpr uint32_t nv50_pci_bar_offset(uint8_t index) { return 0x10 + 4u * index; }

// The 256-byte configuration space through IPciBus's dword accesses. A byte or half-word read takes its part of the dword; a narrower
// write is a read-modify-write of the dword, with the status half of the command dword written as zeros (its bits clear on a one).
// Not synchronized: its owner serializes.
class Nv50PciConfig final : public driver::IRegisterSpace {
 public:
  Nv50PciConfig() = default;
  Nv50PciConfig(const IPciBus& bus, PciAddress address) : bus_(&bus), address_(address) {}
  bool valid() const { return bus_ != nullptr; }
  const IPciBus* bus() const { return bus_; }
  PciAddress address() const { return address_; }

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 256; }

 private:
  const IPciBus* bus_ = nullptr;
  PciAddress address_{};
};

struct Nv50PciBar {
  uint8_t index = 0;          // the BAR register it starts in
  bool wide = false;          // a 64-bit BAR (takes index + 1 too)
  bool prefetchable = false;
  uint64_t base = 0;          // the bus address the firmware assigned
  uint64_t bytes = 0;         // its size, a power of two
  bool valid() const { return bytes != 0; }
};

struct Nv50PciBars {
  Nv50PciBar bar0, bar1, bar3;   // MMIO, the framebuffer aperture, the instance aperture (section 4 names)
};

enum class Nv50PciStatus : uint8_t {
  Ok,
  NoDevice,      // the configuration space reads all-ones
  NotNvidia,     // another vendor
  BadBar0,       // BAR0 missing, an I/O BAR, unassigned, or smaller than the 16 MiB of registers
  BadBar1,       // no memory BAR after BAR0, or unassigned
  BadBar3,       // no memory BAR after BAR1, or unassigned
};
const char* nv50_pci_status_name(Nv50PciStatus status);

// The size of memory BAR `index` (decoding off while all-ones is written, everything put back) and what its register says. False for an
// I/O BAR, an index past 5 (or 4 for a 64-bit BAR), an unimplemented BAR or a dead function.
[[nodiscard]] bool nv50_pci_read_bar(driver::IRegisterSpace& config, uint8_t index, Nv50PciBar* out);
// Section 4: BAR0 at index 0, BAR1 the first memory BAR after it, BAR3 the first after BAR1, each skipping the upper half of a 64-bit
// BAR before it.
[[nodiscard]] Nv50PciStatus nv50_pci_find_bars(driver::IRegisterSpace& config, Nv50PciBars* out);

// Memory decoding and bus mastering on; `*previous` gets the command register as it was. False for a dead function or one that keeps
// either bit off (the command register is then put back as it was).
[[nodiscard]] bool nv50_pci_enable(driver::IRegisterSpace& config, uint16_t* previous);
// Puts the two bits nv50_pci_enable set back as they were in `previous`; every other bit is left as it is now.
void nv50_pci_restore(driver::IRegisterSpace& config, uint16_t previous);

// 15.5 suspend step 5 and the first steps of resume: the configuration header saved, the function disabled (memory, I/O and bus
// mastering off) and put in D3hot through its PCI power-management capability at `pm` (0: none, it stays in D0), then 200 us. Resume:
// D0 with the PCI PM recovery time (10 ms) when it was in D3hot, the header written back from the top down (only words that differ;
// the command register last). False for a dead function (nothing saved) or one that does not come back to D0 or answer afterwards.
inline constexpr uint8_t kPciCapPowerManagement = 0x01;
inline constexpr uint32_t kPciPmControl = 4;             // PMCSR, relative to the capability
inline constexpr uint16_t kPciPmStateMask = 0x3, kPciPmD3hot = 0x3;
inline constexpr uint64_t kPciD3EntryUs = 200;           // 15.5 step 5
inline constexpr uint64_t kPciD3ExitUs = 10000;          // PCI PM: D3hot to D0 recovery
struct Nv50PciSaved {
  uint32_t header[16] = {};
  uint16_t pm = 0;
  bool d3 = false;
  bool valid = false;
};
[[nodiscard]] bool nv50_pci_suspend(driver::IRegisterSpace& config, driver::ITimeSource& time, uint16_t pm, Nv50PciSaved* out);
[[nodiscard]] bool nv50_pci_resume(driver::IRegisterSpace& config, driver::ITimeSource& time, const Nv50PciSaved& saved);

// Section 4: the MSI re-arm through the real configuration space (byte 0x68 = 0xff).
void nv50_pci_msi_rearm(driver::IRegisterSpace& config);

// Where the device's interrupt message goes and how it is re-armed, so that the device core can be tested without a PCI bus.
class INv50MessageTarget {
 public:
  // Programs the message for `vector` and enables MSI. False: MSI could not be switched on (the unit then polls).
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;
  // Section 4: config byte 0x68 = 0xff (the chips that cannot re-arm through the BAR0 mirror).
  virtual void rearm_through_config() = 0;

 protected:
  constexpr INv50MessageTarget() = default;
  ~INv50MessageTarget() = default;
};

// The x86 message address for core `apic_id` (0xfee00000 | id << 12); false when the id does not fit the 8-bit destination field or
// the architecture has no such message address.
[[nodiscard]] bool nv50_msi_address(uint64_t apic_id, uint64_t* address);

// The function's MSI capability through PciMsi (one vector, aimed at core `destination`).
class Nv50PciMsi final : public INv50MessageTarget {
 public:
  Nv50PciMsi(const IPciBus& bus, PciAddress function, uint64_t destination)
      : msi_(bus), config_(bus, function), function_(function), destination_(destination) {}
  ~Nv50PciMsi() { clear_message(); }
  Nv50PciMsi(const Nv50PciMsi&) = delete;
  Nv50PciMsi& operator=(const Nv50PciMsi&) = delete;

  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override { msi_.disable(); }
  void rearm_through_config() override { nv50_pci_msi_rearm(config_); }
  bool enabled() const { return msi_.enabled(); }

 private:
  PciMsi msi_;
  Nv50PciConfig config_;
  PciAddress function_;
  uint64_t destination_;
};

}  // namespace hardware::nv_nv50
