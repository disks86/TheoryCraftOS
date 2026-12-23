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

// Which V3D 2.x this is and how it sees memory (docs/Hardware/Broadcom/VideoCoreIV.md sections 1 and 4): the devicetree compatibles, the SoC's
// DMA window (every address in a control list, shader record, uniform or texture parameter is a 32-bit bus address of contiguous memory), and the
// identification registers with the checks a driver makes before it uses the block. Pure functions plus the reads of IDENT0..2.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::vc4_v3d {

inline constexpr StringView kCompatibleBcm2835 = "brcm,bcm2835-v3d";   // V3D 2.1 on BCM2835/6/7
inline constexpr StringView kCompatibleCygnus = "brcm,cygnus-v3d";     // V3D 2.6 on Cygnus
inline constexpr uint64_t kRegisterWindowBytes = 0x1000;               // section 4: the block is 4 KiB

enum class Variant : uint8_t { Bcm283x, Cygnus };
[[nodiscard]] Optional<Variant> variant_from_compatible(StringView compatible);

// How the GPU sees RAM: CPU physical [0, bytes) is at bus [bus_offset, bus_offset + bytes).
struct DmaWindow {
  uint64_t bus_offset = 0;
  uint64_t bytes = 0;
};

// Section 4, "DMA addressing": BCM2835 bus 0x40000000 (the L2-cached alias) over 512 MiB, BCM2836/7 bus 0xC0000000 (uncached) over 0x3f000000
// bytes. The SoC comes from the Vc4Display unit's table (vc4_display::chip_from_soc_compatible). Cygnus: the document has no dma-ranges for it; the
// unit takes bus = physical over the 32-bit space (an open gap in the status file). Empty for a SoC whose GPU is not a V3D 2.x (BCM2711, BCM2712).
[[nodiscard]] Optional<DmaWindow> dma_window(vc4_display::Chip chip);

// The bus address of [physical, physical + bytes): empty if any of it lies outside the window or the address does not fit 32 bits.
[[nodiscard]] Optional<uint32_t> bus_address(const DmaWindow& window, uint64_t physical, uint64_t bytes);
// The CPU physical address of [bus, bus + bytes) (what a device model and the job checks need): empty outside the window.
[[nodiscard]] Optional<uint64_t> physical_address(const DmaWindow& window, uint32_t bus, uint64_t bytes);

// The identification registers, decoded (section 1).
struct Identity {
  uint32_t ident0 = 0, ident1 = 0, ident2 = 0;   // the raw values (IDENT2 is not decoded by any source)
  uint8_t technology = 0;        // IDENT0[31:24]
  uint8_t revision = 0;          // IDENT1[3:0]
  uint8_t slices = 0;            // NSLC
  uint8_t qpus_per_slice = 0;    // QUPS
  uint8_t tmus_per_slice = 0;    // TUPS
  uint8_t semaphores = 0;        // NSEM
  uint8_t vpm_kib = 0;           // VPMSZ (the unit is inferred: unverified)
  uint8_t version = 0;           // technology * 10 + revision: 21 or 26
};

enum class IdentifyError : uint8_t {
  None,
  WrongIdent0,    // not exactly 0x02443356 (Linux fails the bind with -EINVAL)
  WrongVersion,   // a version other than 21 and 26 (Mesa refuses it)
};
const char* identify_error_name(IdentifyError error);

// Decodes the three values; `*error` says why a set is refused.
[[nodiscard]] Optional<Identity> decode_identity(uint32_t ident0, uint32_t ident1, uint32_t ident2, IdentifyError* error = nullptr);
// Reads IDENT0..2 (the block must be powered and clocked) and decodes them.
[[nodiscard]] Optional<Identity> read_identity(driver::IRegisterSpace& v3d, IdentifyError* error = nullptr);
// The version the compatible implies (21 for brcm,bcm2835-v3d, 26 for brcm,cygnus-v3d), to report a mismatch.
constexpr uint8_t expected_version(Variant variant) { return variant == Variant::Cygnus ? 26 : 21; }

}  // namespace hardware::vc4_v3d
