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

// The PCI side of a Turing-or-later function (docs/Hardware/Nvidia/TuringAndLater.md sections 4.1 and 15):
//
//   - the configuration space (4 KiB, PCI Express) as a register space over IPciBus's dword accesses;
//   - the BAR walk of 4.1: BAR0 (32-bit, 16 MiB of registers) at index 0, BAR1 the next memory BAR, BAR2 the one after it, each 64-bit
//     BAR taking two slots; their sizes found by the PCI sizing rule; the Resizable BAR extended capability read and checked against
//     the sizes (the unit never resizes: nothing in the drivers fixes the sizes, 4.1);
//   - memory decoding and bus mastering;
//   - the whole-GPU reset of 15: a PCI Express function level reset, after which the caller waits for the GFW boot again (7.1);
//   - the MSI capability as the message target of the interrupt routine (NvTuringIrq).
//
// The facts of the PCI and PCI Express specifications this needs (capability IDs, the FLR bit, the Resizable BAR layout, the 100 ms
// after an FLR) are not in the hardware document; they are the bus's, not the GPU's.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"

namespace hardware::nv_turing {

inline constexpr uint16_t kNvTuringVendor = 0x10de;
inline constexpr uint64_t kNvTuringBar0Bytes = 0x1000000;   // 4.1: 16 MiB of registers

inline constexpr uint16_t kNvTuringPciCommand = 0x04;
inline constexpr uint16_t kNvTuringPciCommandMemory = 1u << 1, kNvTuringPciCommandBusMaster = 1u << 2;
inline constexpr uint16_t kNvTuringPciStatusCapabilities = 1u << 4;   // status register (config 0x06) bit 4
inline constexpr uint16_t kNvTuringPciCapabilityPointer = 0x34;
inline constexpr uint8_t kNvTuringPciCapExpress = 0x10;                // PCI Express capability
inline constexpr uint16_t kNvTuringPciExtendedStart = 0x100;
inline constexpr uint16_t kNvTuringPciExtResizableBar = 0x0015;        // Resizable BAR extended capability
inline constexpr uint32_t kNvTuringPcieDevCapFlr = 1u << 28;           // Device Capabilities (cap + 4)
inline constexpr uint16_t kNvTuringPcieDevCtlFlr = 1u << 15;           // Device Control (cap + 8): Initiate Function Level Reset
inline constexpr uint16_t kNvTuringPcieDevStaPending = 1u << 5;        // Device Status (cap + 0xa): Transactions Pending
inline constexpr uint64_t kNvTuringFlrWaitUs = 100'000;                // PCIe: 100 ms after the FLR before the function is used
inline constexpr uint64_t kNvTuringFlrPendingUs = 100'000;             // how long the reset waits for outstanding transactions
inline constexpr uint64_t kNvTuringFlrReadyUs = 1'000'000;             // how long it waits for the function to answer again
inline constexpr uint64_t kNvTuringFlrPollUs = 10'000;
constexpr uint16_t nv_turing_pci_bar_offset(uint8_t index) { return static_cast<uint16_t>(0x10 + 4u * index); }

// The 4 KiB configuration space through IPciBus's dword accesses. A narrower read takes its part of the dword; a narrower write is a
// read-modify-write of the dword in which the other half of a status-carrying dword (command/status at 0x04, the PCI Express device
// control/status) would be written back as read, so a write of 1 or 2 bytes writes zeros into the dword's other bytes when they are
// known to hold write-one-to-clear bits: the status half at 0x06. Elsewhere the other bytes are written back as read. Accesses at or past
// 4 KiB read all-ones and are dropped. Not synchronized: its owner serializes.
class NvTuringPciConfig final : public driver::IRegisterSpace {
 public:
  NvTuringPciConfig() = default;
  NvTuringPciConfig(const IPciBus& bus, PciAddress address) : bus_(&bus), address_(address) {}
  bool valid() const { return bus_ != nullptr; }
  const IPciBus* bus() const { return bus_; }
  PciAddress address() const { return address_; }
  // Write-one-to-clear halves (byte offsets of 16-bit fields) a narrow write must not write back: the status register and, once known,
  // the PCI Express Device Status.
  void set_express_capability(uint16_t offset) { express_ = offset; }

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 4096; }

 private:
  bool clears_on_one(uint64_t half_offset) const;
  const IPciBus* bus_ = nullptr;
  PciAddress address_{};
  uint16_t express_ = 0;
};

struct NvTuringPciBar {
  uint8_t index = 0;          // the BAR register it starts in
  bool wide = false;          // a 64-bit BAR (takes index + 1 too)
  bool prefetchable = false;
  uint64_t base = 0;          // the bus address the firmware assigned
  uint64_t bytes = 0;         // its size, a power of two
  bool valid() const { return bytes != 0; }
};

// One BAR's entry of the Resizable BAR capability: the size it has now and the sizes the function offers (bit n: 2^(n + 20) bytes).
struct NvTuringResizableBar {
  bool present = false;
  uint64_t current_bytes = 0;
  uint64_t supported = 0;
  uint64_t largest_bytes() const;
};

struct NvTuringPciBars {
  NvTuringPciBar bar0, bar1, bar2;          // 4.1: registers, the FB aperture (BAR1 VM), the instance aperture (BAR2 VM)
  NvTuringResizableBar resizable1, resizable2;
};

enum class NvTuringPciStatus : uint8_t {
  Ok,
  NoDevice,         // the configuration space reads all-ones
  NotNvidia,        // another vendor
  BadBar0,          // BAR0 missing, an I/O or 64-bit BAR, unassigned, or smaller than the 16 MiB of registers
  BadBar1,          // no memory BAR after BAR0, or unassigned
  BadBar2,          // no memory BAR after BAR1, or unassigned
  BadResizableBar,  // the Resizable BAR capability is malformed or disagrees with a BAR's size
  NoExpress,        // no PCI Express capability
  NoFlr,            // the function does not offer a function level reset
  ResetTimeout,     // the function did not answer again within 1 s of the reset
};
[[nodiscard]] const char* nv_turing_pci_status_name(NvTuringPciStatus status);

// The size of memory BAR `index` (decoding off while all-ones is written, BAR and command register put back) and what its register says.
// False for an I/O BAR, an index past 5 (or 4 for a 64-bit BAR), an unimplemented BAR or a dead function.
[[nodiscard]] bool nv_turing_pci_read_bar(NvTuringPciConfig& config, uint8_t index, NvTuringPciBar* out);
// The offset of the standard capability `id`, 0 when absent. The list is walked at most 48 times and only through dword-aligned
// pointers at or above 0x40, so a malformed list ends the walk.
[[nodiscard]] uint16_t nv_turing_pci_find_capability(NvTuringPciConfig& config, uint8_t id);
// The offset of the extended capability `id` (from 0x100), 0 when absent; at most (4096 - 256) / 4 steps through aligned pointers.
[[nodiscard]] uint16_t nv_turing_pci_find_extended(NvTuringPciConfig& config, uint16_t id);
// 4.1: vendor check, BAR0 at index 0, BAR1 the next memory BAR, BAR2 the one after, then the Resizable BAR entries of BAR1 and BAR2,
// each checked against the size the BAR itself reports.
[[nodiscard]] NvTuringPciStatus nv_turing_pci_find_bars(NvTuringPciConfig& config, NvTuringPciBars* out);

// Memory decoding and bus mastering on; `*previous` gets the command register as it was. False for a dead function or one that keeps
// either bit off (the command register is then put back as it was).
[[nodiscard]] bool nv_turing_pci_enable(NvTuringPciConfig& config, uint16_t* previous);
// Puts the two bits nv_turing_pci_enable set back as they were in `previous`; every other bit is left as it is now.
void nv_turing_pci_restore(NvTuringPciConfig& config, uint16_t previous);

// 15: the whole-GPU reset. Saves the type 0 header, waits up to 100 ms for outstanding transactions (and resets anyway when they do not
// drain: the reset discards them), sets Initiate FLR, waits 100 ms, waits up to 1 s (every 10 ms) for the ID dword to read the NVIDIA
// vendor again, and writes the header back (BARs first, the command register last). NoExpress / NoFlr leave the function untouched.
// The caller then waits for the GFW boot (nv_turing_wait_firmware_boot) and programs MSI again (the reset clears it).
[[nodiscard]] NvTuringPciStatus nv_turing_pci_function_reset(NvTuringPciConfig& config, driver::ITimeSource& time);

// The x86 message address for core `apic_id` (0xfee00000 | id << 12); false when the id does not fit the 8-bit destination field or the
// architecture has no such address (no platform there hands out message lines: DriverArchitecture.md section 12).
[[nodiscard]] bool nv_turing_msi_address(uint64_t apic_id, uint64_t* address);

// The function's MSI capability (one vector, aimed at core `destination`) as NvTuringIrq's message target.
class NvTuringPciMsi final : public INvTuringMessageTarget {
 public:
  NvTuringPciMsi(const IPciBus& bus, PciAddress function, uint64_t destination) : msi_(bus), function_(function), destination_(destination) {}
  ~NvTuringPciMsi() { clear_message(); }
  NvTuringPciMsi(const NvTuringPciMsi&) = delete;
  NvTuringPciMsi& operator=(const NvTuringPciMsi&) = delete;

  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override { msi_.disable(); }
  bool enabled() const { return msi_.enabled(); }

 private:
  PciMsi msi_;
  PciAddress function_;
  uint64_t destination_;
};

}  // namespace hardware::nv_turing
