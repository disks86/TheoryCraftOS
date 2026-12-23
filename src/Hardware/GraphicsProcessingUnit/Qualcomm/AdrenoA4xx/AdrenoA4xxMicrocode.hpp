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

// How the A4xx microcode reaches the CP (docs/Hardware/Qualcomm/AdrenoA4xx.md 7 steps 21-22, 8, 16).
//
// Three ways, chosen per power-up by choose_microcode_load():
//   - Registers: both images through the address/data ports from address 0 (mainline, every part; 7 steps 21-22).
//   - Bootstrap (KGSL USE_BOOTSTRAP: A420, A430, A418 with a PFP image of version 0x004ff083 or later): the small loaders through the ports, the
//     bootstrap opcode registered in the first PFP jump-table entry, then the CP loads the rest of both images itself from one CP_BOOTSTRAP_UCODE
//     packet in the ring. The PFP must not fetch while its instruction RAM is written, so the packet is followed by a CP_REG_RMW that moves WPTR over
//     a CP_INTERRUPT the CPU wrote but did not publish (8 steps 5-6).
//   - Warm (KGSL WARM_START: A420, A430, A418, after a soft reset that kept the instruction RAMs): only the jump tables, through the ports. The document
//     allows the bootstrap packet or the ports for it (8); the unit uses the ports, which need no ring traffic before CP_ME_INIT.
//
// Every function here is a sequence of register writes or PM4 packets; the CP start in AdrenoA4xxInit.cpp runs them in order.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a4xx {

// The per-part constants of section 8 (identical for A420, A430 and A418).
inline constexpr uint32_t kPm4BootstrapDwords = 6;          // PM4 file dwords 1..6: the dispatcher and loader
inline constexpr uint32_t kPfpBootstrapDwords = 0x28;       // PFP file dwords 1..0x28
inline constexpr uint32_t kPm4JumpTableIndex = 0x901, kPm4JumpTableAddress = 0x300;
inline constexpr uint32_t kPfpJumpTableIndex = 0x401, kPfpJumpTableAddress = 0x400;
inline constexpr uint32_t kPfpBootstrapMinVersion = 0x004ff083;   // PFP file dword 5
inline constexpr uint32_t kPfpBootstrapOpcodeAddress = 0x400, kPfpBootstrapRegistration = 0x006f0009;
// The CP_REG_RMW trailer (8 step 6): SRC1_ADD (bit 29) on CP_RB_WPTR, AND mask all-ones, add 2 (the CP_INTERRUPT that follows).
inline constexpr uint32_t kRmwSrc1Add = 1u << 29;
inline constexpr uint32_t kRmwAndMask = 0xffffffffu, kRmwWptrStep = 2;
inline constexpr uint32_t kTrailerInterruptDwords = 2;     // CP_INTERRUPT header + payload 0

enum class MicrocodeLoad : uint8_t { Registers, Bootstrap, Warm };
const char* microcode_load_name(MicrocodeLoad load);

// True when the part bootstraps (USE_BOOTSTRAP), the PFP image is new enough, and both images are long enough to hold the loaders and the jump tables.
[[nodiscard]] bool bootstrap_usable(const ChipInfo& chip, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp);
// True when the part may reload only the jump tables after a soft reset (WARM_START) and both images hold them.
[[nodiscard]] bool warm_start_usable(const ChipInfo& chip, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp);
// The load for this power-up: Warm after a soft reset that kept the RAMs (when usable), Bootstrap when usable, Registers otherwise.
MicrocodeLoad choose_microcode_load(const ChipInfo& chip, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp, bool rams_kept);

// Section 8 cold start step 2-3: PM4 dwords 1..6 to ME 0, PFP dwords 1..0x28 to PFP 0, then CP_PFP_UCODE_ADDR = 0x400, DATA = 0x006f0009.
// False (nothing written) when the images are too short.
[[nodiscard]] bool upload_bootstrap_loaders(driver::IRegisterSpace& registers, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp);
// Step 5: the CP_BOOTSTRAP_UCODE packet. Payload: PFP count, PFP address 0, PM4 count, PM4 address 0, the PM4 dwords 1..end, the PFP dwords 1..end
// (the A4xx order: PM4 data first). Fails the writer (BadArgument) when the images are too short or the packet does not fit a type-3 count.
// The payload is built in a buffer from `allocator` (OutOfMemory on the writer when that fails).
void write_bootstrap_packet(adreno_cs::StreamWriter& writer, allocators::IAllocator& allocator, const adreno_cs::FirmwareImage& pm4,
                            const adreno_cs::FirmwareImage& pfp);
// Step 6: the CP_REG_RMW on CP_RB_WPTR that moves WPTR over the trailer interrupt.
void write_wptr_step(adreno_cs::StreamWriter& writer);
// Step 6: the CP_INTERRUPT with payload 0 that the RMW publishes.
void write_trailer_interrupt(adreno_cs::StreamWriter& writer);
// Warm start through the ports: PM4 dwords 0x901..end to ME 0x300, PFP dwords 0x401..end to PFP 0x400. False (nothing written) when too short.
[[nodiscard]] bool upload_jump_tables(driver::IRegisterSpace& registers, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp);

}  // namespace hardware::adreno_a4xx
