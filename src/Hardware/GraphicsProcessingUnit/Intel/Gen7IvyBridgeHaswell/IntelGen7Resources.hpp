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

// The bus resources of a Gen7 GPU (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 4, section 7 steps 1 and 7):
//
//   IntelGen7PciConfig  the GPU's PCI configuration space as a driver::IRegisterSpace over hardware::IPciBus (dword accesses; narrower
//                       ones are shifted out of, or merged into, the dword; a write to the command word never writes back the status
//                       word's write-one-to-clear bits).
//   size_bar            the type and size of one memory BAR (memory and I/O decoding off while all-ones is written, everything restored).
//   probe_resources     BAR 0 (4 MiB of registers and GGTT entries), BAR 2 (the 64 to 512 MiB aperture), the GMCH control word and BSM,
//                       the stolen layout with the reserved range of each chip (through intel_mem::probe_stolen, whose Gen7 rows are
//                       those of section 4), and Haswell's eDRAM from HSW_EDRAM_CAP.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"

namespace hardware::intel_gen7 {

// Configuration-space offsets of section 4 and of the PCI header.
inline constexpr uint32_t kPciCommand = 0x04;
inline constexpr uint16_t kPciCommandIo = 1u << 0, kPciCommandMemory = 1u << 1, kPciCommandMaster = 1u << 2;
inline constexpr uint32_t kBar0 = 0x10, kBar2 = 0x18;
inline constexpr uint32_t kGmchControl = 0x50;   // 16 bits
inline constexpr uint32_t kBsm = 0x5c;           // 32 bits, bits 31:20
inline constexpr uint64_t kRegisterBarBytes = 4ull << 20;
inline constexpr uint64_t kGttWindowOffset = 0x200000;   // BAR 0: the GGTT entries from here
inline constexpr uint64_t kGttWindowBytes = 0x200000;
inline constexpr uint64_t kApertureMinBytes = 64ull << 20, kApertureMaxBytes = 512ull << 20;
// Section 7 step 7: HSW_EDRAM_CAP, outside the forcewake range; bit 0 eDRAM present and enabled; 128 MiB on Haswell.
inline constexpr uint32_t kHswEdramCap = 0x120010;
inline constexpr uint32_t kHswEdramPresent = 1u << 0;
inline constexpr uint64_t kHswEdramBytes = 128ull << 20;

class IntelGen7PciConfig final : public driver::IRegisterSpace {
 public:
  IntelGen7PciConfig(const IPciBus& bus, PciAddress address) : bus_(bus), address_(address) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 256; }

 private:
  const IPciBus& bus_;
  PciAddress address_;
};

struct BarInfo {
  uint64_t base = 0;      // bus address (bits 63:4 of the BAR pair)
  uint64_t bytes = 0;     // the decoded size (a power of two)
  bool memory = false;    // a memory BAR (bit 0 clear)
  bool is64 = false;      // type 2 (bits 2:1)
  bool prefetchable = false;
};

// Sizes the BAR at `offset` (0x10 to 0x24): writes all-ones to it (and to the upper half of a 64-bit BAR) with I/O and memory decoding
// switched off, reads the size mask, restores the BAR and the command word. Dead if the BAR reads all-ones before sizing, Invalid for an
// I/O BAR, an unimplemented one (size 0), a reserved type, or a 64-bit BAR in the last slot.
[[nodiscard]] intel_mem::MemStatus size_bar(driver::IRegisterSpace& config, uint32_t offset, BarInfo* out);

struct Gen7Resources {
  BarInfo registers;                 // BAR 0: registers 0x0-0x1fffff, GGTT entries 0x200000-0x3fffff
  BarInfo aperture;                  // BAR 2: the CPU window onto the start of the GGTT address space
  uint16_t gmch_control = 0;
  uint32_t bsm = 0;
  uint64_t gtt_bytes = 0;            // GGMS x 1 MiB
  uint64_t ggtt_entries = 0;         // gtt_bytes / 4
  uint64_t ggtt_bytes = 0;           // entries x 4 KiB: 1 or 2 GiB
  uint64_t mappable_bytes = 0;       // the size of BAR 2
  intel_mem::StolenLayout stolen;    // stolen base and size, the reserved range at its top
  bool edram = false;                // Haswell: HSW_EDRAM_CAP bit 0
  uint64_t edram_bytes = 0;
  uint64_t gtt_window_base() const { return registers.base + kGttWindowOffset; }
};

// The GMCH control word of section 4: GGMS bits 9:8 (1 or 2 MiB of entries; anything else Invalid), GMS bits 7:3 x 32 MiB.
[[nodiscard]] intel_mem::MemStatus decode_gmch(uint16_t control, uint64_t* gtt_bytes, uint64_t* stolen_bytes);

// Section 7 step 1 (and the eDRAM probe of step 7). `config` is the GPU's configuration space, `uncore` reaches BAR 0 (GEN6_STOLEN_RESERVED
// and HSW_EDRAM_CAP are outside the forcewake wells). Dead when a register reads all-ones; Invalid when a BAR is not as section 4 gives
// it (BAR 0 a 4 MiB memory BAR, BAR 2 a 64-bit prefetchable memory BAR of 64 to 512 MiB), the control word holds a size section 4 does
// not list, or the aperture is larger than the GGTT address space. A reserved range that does not lie in stolen memory is not an
// error: stolen.stolen_usable is false then and nothing may be placed in stolen memory.
[[nodiscard]] intel_mem::MemStatus probe_resources(const Gen7Variant& variant, driver::IRegisterSpace& config, intel_mem::IntelMemUncore& uncore,
                                                   bool virtualized, Gen7Resources* out);

}  // namespace hardware::intel_gen7
