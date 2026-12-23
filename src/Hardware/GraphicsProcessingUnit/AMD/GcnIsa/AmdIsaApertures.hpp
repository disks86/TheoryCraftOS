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

// The shader's address spaces (docs/Hardware/AMD/GcnShaderIsa.md section 9 and 5.9.7): the FLAT apertures that route an address to LDS,
// scratch or memory, the SH_MEM_BASES and SH_MEM_CONFIG values amdgpu and amdkfd program per VMID, the GPU virtual address width, and the
// GFX12.5/GFX13 conversion between private (scratch) offsets and generic addresses, which goes through the flat scratch base instead of
// a private aperture.
//
// SH_MEM_BASES and SH_MEM_CONFIG are per-VMID GC registers: the device-family unit selects the VMID (SRBM/GRBM_GFX_CNTL) and writes them
// inside the RLC safe mode where its own document asks for it.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

// Bits of a GPU virtual address: 40 on GFX6 to GFX8, 48 on GFX9 to GFX12 (and the CDNA cores), 57 on GFX12.5 (five-level page tables;
// canonical addresses sign-extend from bit 56). Empty for GFX13, which the document does not give.
[[nodiscard]] Optional<uint32_t> gpu_va_bits(const IsaTarget& target);

// Who programs the apertures: the graphics driver for its VMIDs, or the compute driver per process.
enum class ApertureOwner : uint8_t { Amdgpu, Amdkfd };

struct FlatApertures {
  uint64_t shared_base = 0, shared_size = 0;     // LDS
  uint64_t private_base = 0, private_size = 0;   // scratch
};
inline constexpr uint64_t kApertureSize = 1ull << 32;   // 4 GiB, every aperture except the GFX12.5 private one (2^57 bytes)

// The table of section 9:
//   GFX7, GFX8 (both owners)   shared 0x2000_0000_0000_0000, private 0x2000_0001_0000_0000
//   GFX9 to GFX12 amdgpu       private 0x1000_0000_0000_0000, shared 0x2000_0000_0000_0000
//   GFX9 to GFX12 amdkfd       shared 0x0001_0000_0000_0000, private 0x0002_0000_0000_0000
//   GFX12.5 (both owners)      private 0x1000_0000_0000_0000 (2^57 bytes), shared 0x2000_0000_0000_0000
// Empty on GFX6 (no FLAT) and GFX13 (not known: no driver programs it yet).
[[nodiscard]] Optional<FlatApertures> flat_apertures(const IsaTarget& target, ApertureOwner owner);

// Where a FLAT access goes: inside the shared aperture to LDS, inside the private aperture to scratch, elsewhere to memory.
enum class FlatSegment : uint8_t { Global, Shared, Private };
FlatSegment classify_flat_address(const FlatApertures& apertures, uint64_t address);

// SH_MEM_BASES for the apertures: PRIVATE_BASE [15:0] = private >> 48 and SHARED_BASE [31:16] = shared >> 48 (GFX7 to GFX12); on GFX12.5
// PRIVATE_BASE is [15:10] = private >> 58. Empty when a base has bits below the field (not 2^48 or, for the GFX12.5 private base, 2^58
// aligned), or the level has no apertures (GFX6, GFX13).
[[nodiscard]] Optional<uint32_t> sh_mem_bases(const IsaTarget& target, const FlatApertures& apertures);
// SH_MEM_BASES of the VMIDs reserved for amdkfd at init, before a process is mapped: 0x6000 | 0x6000 << 16 (GFX8 to GFX10.3 and the
// CDNA cores; the per-process value replaces it when a queue is mapped). Empty elsewhere.
[[nodiscard]] Optional<uint32_t> sh_mem_bases_kfd_init(const IsaTarget& target);

// SH_MEM_CONFIG as amdgpu and amdkfd write it:
//   GFX9 (CDNA)            ADDRESS_MODE [0] = 0 (64-bit), ALIGNMENT_MODE [4:3] = 3 (unaligned), RETRY_DISABLE [12] = noretry
//   GFX10 to GFX12         ADDRESS_MODE 0, ALIGNMENT_MODE [3:2] = 3, INITIAL_INST_PREFETCH [15:14] = 3        (0x0000C00C)
//   GFX12.5                ADDRESS_MODE 0, ALIGNMENT_MODE [2] = 1, INITIAL_INST_PREFETCH 3, RETRY_DISABLE [19] = 1 (always: no
//                          XNACK on GC 12.1), and for amdkfd F8_MODE [8] = 1                                    (0x0008C004 / 0x0008C104)
// `noretry` is the amdgpu noretry option; it changes only GFX9. Empty on GFX6 to GFX8 (the MTYPE fields belong to the family units),
// GFX11.7 and GFX13 (not given).
[[nodiscard]] Optional<uint32_t> sh_mem_config(const IsaTarget& target, ApertureOwner owner, bool noretry);

// The register offsets: GFX7/8 0x230A / 0x230D (MMIO 0x8C28 / 0x8C34), GFX9 0x030A / 0x030D, GFX10/10.3 0x10AA / 0x10AD (base index 0),
// GFX11, GFX11.5, GFX12, GFX12.5 0x09E3 / 0x09E4 (base index 1). Empty where the level has no apertures or the offset is not given.
[[nodiscard]] Optional<GcRegister> sh_mem_bases_register(const IsaTarget& target);
[[nodiscard]] Optional<GcRegister> sh_mem_config_register(const IsaTarget& target);

// ---------------------------------------------------------------- 5.9.7 globally addressable scratch (GFX12.5, GFX13)

// The generic address of lane `lane`'s private byte `private_offset`: (lane << (57 - log2(wave size))) + flat_scratch_base +
// private_offset, the lane at bits [56:52] in wave32 and [56:51] in wave64. Empty on other levels, for wave64 on GFX12.5 (wave32 only),
// a lane outside the wave, or a sum that leaves 57 bits.
[[nodiscard]] Optional<uint64_t> private_to_generic(const IsaTarget& target, uint64_t flat_scratch_base, uint32_t lane, bool wave32, uint32_t private_offset);
// A generic address back to the private offset: its low word minus the low word of the scratch base (the lane bits are above it).
[[nodiscard]] Optional<uint32_t> generic_to_private(const IsaTarget& target, uint64_t flat_scratch_base, uint64_t generic);

}  // namespace hardware::amd_isa
