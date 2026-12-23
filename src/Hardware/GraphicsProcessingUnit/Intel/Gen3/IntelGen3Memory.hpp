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

// The memory configuration of a Gen2/Gen3 device (docs/Hardware/Intel/Gen3.md 4.2, 4.4, 9.1, 9.2): the stolen-memory size and base of
// every chip row, the i830/845G dedicated local memory, the GTT inside stolen memory, the number of GTT entries (mappable and total), and
// the MCHBAR window that the swizzle detection reads through its MMIO mirror.
//
// Configuration spaces are register spaces whose offsets are configuration-space offsets (IntelGen3PciConfig in the kernel, register
// models in tests).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen3 {

using Status = intel_mem::MemStatus;

inline constexpr uint64_t kKiB = 1024, kMiB = 1024 * 1024;

// Free bus address space for windows the firmware did not set up (4.4 step 2: MCHBAR; 9.2: the Gen3 flush page). The kernel's PCI
// resource allocator is not a driver service yet (see the status file, integration requests); without one a window the firmware left
// unassigned cannot be created and the step reports Unsupported.
class IIntelGen3BusSpace {
 public:
  // `bytes` of unused bus address space aligned to `alignment`, below `limit`. False when there is none.
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, uint64_t limit, uint64_t* address) = 0;
  virtual void release(uint64_t address, uint64_t bytes) = 0;
  // Whether the firmware's resources (ACPI/PnP) reserve [address, address + bytes) for the chipset (4.4 step 2).
  virtual bool reserved_by_firmware(uint64_t address, uint64_t bytes) = 0;

 protected:
  constexpr IIntelGen3BusSpace() = default;
  ~IIntelGen3BusSpace() = default;
};

// --- 9.1 / 4.2 stolen memory

// The GMCH_CTRL stolen-size field (4.2). `*bytes` 0 means "no pre-allocated graphics memory"; `*local` is set for the i830/845G value 1
// (dedicated local memory, no stolen RAM). Invalid for a code the table does not list.
[[nodiscard]] Status decode_stolen_size(const Chip& chip, uint16_t gmch_control, uint64_t* bytes, bool* local);
// i830/845G local memory (4.2): size = (bit 5 + 1) * {0, 16, 32, 64}[bits 4:3] MiB from the byte at MMIO 0x3010.
uint64_t local_memory_bytes(uint8_t channel_type);
// The TSEG size (9.1) read from the bridge (and its function 1 on 85x). 0 when TSEG is off or its size code is not listed.
uint64_t tseg_bytes(const Chip& chip, driver::IRegisterSpace& bridge, driver::IRegisterSpace* bridge_function1);

struct MemorySources {
  driver::IRegisterSpace* bridge = nullptr;            // 0:0.0 (all chips)
  driver::IRegisterSpace* bridge_function1 = nullptr;  // 0:0.1 (85x)
  driver::IRegisterSpace* device = nullptr;            // 0:2.0 (Gen3: BSM)
  driver::IRegisterSpace* mmio = nullptr;              // MMADR (PGTBL_CTL; i830/845G local memory size)
  uint64_t aperture_bytes = 0;                         // size of GMADR (Gen3)
  bool vtd_active = false;                             // an IOMMU translates the device's DMA: stolen memory is not used (9.1)
};

struct MemoryLayout {
  uint16_t gmch_control = 0;
  uint32_t pgtbl_ctl = 0;            // as the firmware left it (read once at the first probe, kept for resume: 7 step 6.3)
  // GTT (9.2)
  uint64_t mappable_entries = 0;     // aperture / 4 KiB
  uint64_t total_entries = 0;
  uint64_t mappable_bytes() const { return mappable_entries * 4096; }
  uint64_t address_space() const { return total_entries * 4096; }
  uint64_t gtt_table_bytes() const { return total_entries * 4; }
  uint64_t gtt_bus = 0;              // Gen2, 915, 945: PGTBL_CTL bits 31:12 (where the table lives); 0 on G33/Pineview
  // Stolen memory (9.1)
  uint64_t stolen_field_bytes = 0;   // the size the GMCH_CTRL field gives
  uint64_t stolen_base = 0;          // bus address
  uint64_t stolen_bytes = 0;         // after the GTT exclusion
  uint64_t gtt_in_stolen_base = 0, gtt_in_stolen_bytes = 0;
  bool local_memory = false;         // i830/845G: dedicated graphics memory, no stolen RAM
  uint64_t local_memory_bytes = 0;
  bool stolen_usable = false;        // false with VT-d translating, or without stolen memory
};

// 7 steps 4 and 5 (sizes only): reads the bridge, device and MMIO registers of 4.2, 4.3 and 5.2 and fills `out`. Dead if a register reads
// all-ones, Invalid for an unlisted size code (stolen size, G33 GTT size) or a stolen range that cannot lie below the top of memory,
// BadArgument when a source the chip needs is missing (the aperture size on Gen3, function 1 on 85x).
[[nodiscard]] Status probe_memory(const Chip& chip, const MemorySources& sources, MemoryLayout* out);
// G33/Pineview PGTBL_CTL bits 3:1 (5.2): 0 = 512 KiB, 1 = 256 KiB, 2 = 128 KiB of table. 0 for the codes of later chips (3 to 5) and
// the unlisted ones.
uint64_t g33_gtt_table_bytes(uint32_t pgtbl_ctl);

// --- 4.4 MCHBAR window

class IntelGen3Mchbar {
 public:
  IntelGen3Mchbar(const Chip& chip, driver::IRegisterSpace& bridge) : chip_(chip), bridge_(bridge) {}

  // Steps 1 to 4: on when the window is already on; otherwise an address is kept (or allocated through `space`, 16 KiB aligned, below
  // 4 GiB) and the enable bit set. Unsupported when an address is needed and there is no `space`, NoSpace when it has none.
  [[nodiscard]] Status enable(IIntelGen3BusSpace* space);
  // On unload: clears the bit this driver set and gives back the range it allocated. Nothing if the firmware had the window on.
  void disable();
  bool enabled_by_driver() const { return enabled_by_driver_; }
  uint64_t address() const { return address_; }

 private:
  bool window_on();

  Chip chip_;
  driver::IRegisterSpace& bridge_;
  IIntelGen3BusSpace* space_ = nullptr;
  uint64_t address_ = 0;
  bool enabled_by_driver_ = false;
  bool allocated_ = false;
};

}  // namespace hardware::intel_gen3
