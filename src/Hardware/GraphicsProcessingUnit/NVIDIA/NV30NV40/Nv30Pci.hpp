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

// The PCI side of an NV30/NV40 board (docs/Hardware/Nvidia/NV30NV40.md section 4, section 7 step 1):
//   - the BARs: BAR0 (16 MiB of registers), BAR1 (the VRAM aperture, whose size bounds the VRAM the CPU sees and is PGRAPH's VRAM limit),
//     and on Curie the instance-memory aperture BAR2, or BAR3 when BAR1 is 64-bit; memory decoding and bus mastering switched on;
//   - AGP: the host-bridge combinations the document marks bad (VIA 0x0691 with an 0x0311 GPU: AGP 2x at most; SiS 0x0761: no AGP), and
//     the card's AGP reset sequence through the configuration mirror in BAR0;
//   - MSI: whether it may be used (Nv30Chip, nv30_msi_allowed) and the re-arm after each message, through the mirror (0x088068) or, on
//     NV46, through real configuration space.
//
// The BAR sizing here is the PCI specification's (decoding off, ones written, the read-back mask, everything restored) over the const
// IPciBus the driver services hand out; the shared pci_read_bar() takes a non-const bus (integration request R4 in the status file).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint64_t kNv30Bar0Bytes = 16ull << 20;
inline constexpr uint16_t kNv30PciVendorNvidia = 0x10de;

struct Nv30PciBar {
  uint8_t index = 0;
  uint64_t base = 0;
  uint64_t bytes = 0;
  bool is64 = false;
  bool prefetchable = false;
};

struct Nv30PciBars {
  Nv30PciBar registers;     // BAR0
  Nv30PciBar vram;          // BAR1
  Nv30PciBar instance;      // BAR2 (BAR3 behind a 64-bit BAR1); bytes 0 on Rankine or when the board does not have it
  bool has_instance = false;
};

// Sizes one memory BAR. False for an I/O BAR, an unimplemented one, or one the firmware left unassigned.
[[nodiscard]] bool nv30_pci_size_bar(const IPciBus& pci, PciAddress function, uint8_t index, Nv30PciBar* out);
// Section 4, "PCI BARs": BAR0 at least 16 MiB, BAR1, and on Curie the instance aperture. NoDevice when BAR0 or BAR1 is missing or
// BAR0 is smaller than the register file.
[[nodiscard]] Nv30Status nv30_pci_bars(const Nv30Chip& chip, const IPciBus& pci, PciAddress function, Nv30PciBars* out);
// Section 7 step 1: memory decoding (command bit 1) and bus mastering (bit 2) on; the status half is written as 0 (write-one-to-clear).
void nv30_pci_enable(const IPciBus& pci, PciAddress function);

// ---- AGP ----
enum class Nv30AgpMode : uint8_t { NotAgp, Normal, Limit2x, Disabled };
// The board's AGP choice: NotAgp without an AGP capability (id 0x02); Disabled behind a SiS 0x0761 host bridge; Limit2x for a VIA 0x0691
// host bridge with an NVIDIA 0x0311 GPU; else Normal. The host bridge is the first function of class 0x06/0x00 on the bus.
Nv30AgpMode nv30_agp_mode(const IPciBus& pci, PciAddress gpu, uint16_t gpu_device);
// Section 4: the card's AGP state reset, through the configuration mirror in BAR0: fast writes off (AGP command bit 4), bus mastering
// off (0x04 bit 2), AGP command (0x4c) = 0, PMC ENABLE bits 0x00011100 off and back to what they were, then 0x04 restored (status
// half written as 0).
void nv30_agp_reset(const Nv30Chip& chip, driver::IRegisterSpace& bar0);

// ---- MSI re-arm (section 4, "Interrupt") ----
// Writes 0xff to configuration byte 0x68: through the BAR0 mirror (8-bit write at 0x088068) or, on NV46, through real configuration
// space (`pci` and `function`; a read-modify-write of the dword at 0x68, which keeps bytes 0x69-0x6b). Unsupported for a chip without
// a known method, or a configuration-space chip when `pci` is null.
[[nodiscard]] Nv30Status nv30_msi_rearm(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const IPciBus* pci, PciAddress function);

}  // namespace hardware::nv_nv30
