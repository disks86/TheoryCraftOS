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

// The video BIOS of a GFX9 GPU and the memory width of docs/Hardware/AMD/Vega.md 9.8 / 16:
//   - the image, fetched in the AtomBios unit's amdgpu order (AtomBios.md 7.1.1: the APU order on the Raven and Renoir families, the
//     discrete order elsewhere). The sources this unit reaches itself are the first 256 KiB of VRAM (through the BAR 0 aperture or
//     MM_INDEX, AmdGfx9VramAccess; a candidate only on a posted discrete GPU and always on an APU) and, on a discrete GPU, the SMUIO ROM
//     index/data port of its SMUIO version (AtomBios.md 5.2, 7.1.2; NBIO 6.1 / 7.4 have no REGS_ROM_OFFSET_CTRL, so the flash is read
//     from 0). ATRM, VFCT, SPM, the ROM BAR and the platform ROM need services the driver contract does not lend (request R5): they read
//     as absent and the next source is tried;
//   - what the device takes from it: the BIOS_SCRATCH base and the firmware capability (AtomBios.md 7.5), the boot clocks (7.6), and the
//     memory type and width from the integrated-system table (APUs) or the VRAM-info table (discrete), with BIOS_SCRATCH_4 choosing
//     the VRAM-info module (AtomBios.md 9.2);
//   - the width rule of 9.8: the VBIOS width; when it gives none, the data fabric's HBM channel count x 128 bits (x 64 on an APU); a
//     Vega 10 VF assumes 2048 bits (16).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_gfx9 {

// The fetch order the device uses (AtomBios.md 7.1.1).
amd_atom::AtomFetchPolicy vbios_policy(Chip chip);

// The fetched image and the parser over it (the parser keeps a view of the bytes, so the two live together).
struct Gfx9Vbios {
  explicit Gfx9Vbios(allocators::IAllocator& allocator) : bytes(allocator) {}
  Gfx9Vbios(const Gfx9Vbios&) = delete;
  Gfx9Vbios& operator=(const Gfx9Vbios&) = delete;
  ByteBuffer bytes;
  amd_atom::AmdAtomImage image;
};

// The image sources this unit can read. `vram` may be null (no VRAM access yet): the VRAM copy then reads as absent.
class AmdGfx9VbiosSources final : public amd_atom::IAtomImageSources {
 public:
  AmdGfx9VbiosSources(allocators::IAllocator& allocator, driver::IRegisterSpace& registers, AmdGfx9VramAccess* vram, Chip chip)
      : allocator_(allocator), registers_(registers), vram_(vram), chip_(chip) {}
  [[nodiscard]] bool read(amd_atom::AtomSource source, ByteBuffer& out) override;
  // How often each source was asked for (tests).
  uint32_t reads(amd_atom::AtomSource source) const { return reads_[static_cast<uint32_t>(source) & 7]; }

 private:
  [[nodiscard]] bool read_vram(ByteBuffer& out);
  [[nodiscard]] bool read_rom_port(ByteBuffer& out);

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& registers_;
  AmdGfx9VramAccess* vram_;
  Chip chip_;
  uint32_t reads_[8] = {};
};

// Fetches the image into `out` and opens `image` over it (the image keeps a view: `out` must outlive it). `posted`: the GPU ran its
// VBIOS (RCC_CONFIG_MEMSIZE is not 0), which makes the VRAM copy a candidate on a discrete GPU (7.1.1).
[[nodiscard]] amd_atom::AtomFetchResult fetch_vbios(allocators::IAllocator& allocator, driver::IRegisterSpace& registers,
                                                    AmdGfx9VramAccess* vram, Chip chip, bool posted, ByteBuffer& out,
                                                    amd_atom::AmdAtomImage* image);

// What the device reads from an opened image.
struct VbiosFacts {
  uint32_t scratch_base = 0;          // BIOS_SCRATCH_0 as a dword index of the register BAR (firmware_info bios_scratch_reg_startaddr)
  uint32_t firmware_capability = 0;
  bool scratch_readable = false;      // BIOS_SCRATCH_0..7 lie inside the register BAR
  uint32_t bios_scratch4 = 0;         // read when readable (the VRAM-info module ID in bits 23:16, the vendor in bits 3:0)
  bool memory_present = false;        // the memory table was read
  amd_atom::AtomError memory_error = amd_atom::AtomError::TableMissing;
  amd_atom::AtomMemoryInfo memory;
  uint32_t boot_sclk_10khz = 0, boot_mclk_10khz = 0;   // 0 when the image gives none
};
// The scratch plan must succeed (an atomfirmware image without a usable firmware_info is refused: BadRevision / TableMissing);
// the memory table and the boot clocks are optional and reported in the facts.
[[nodiscard]] amd_atom::AtomError read_vbios_facts(const amd_atom::AmdAtomImage& image, driver::IRegisterSpace& registers, Chip chip,
                                                  VbiosFacts* out);

// 9.8: the HBM channel count from DF_CS_UMC_AON0_DramBaseAddress0.IntLvNumChan. Only DF 3.6 (Vega 20, Arcturus, Aldebaran) has the
// register in a companion (Vega.KernelRegisters.md); the field's encoding is G-DFCHAN. 0 when the chip has no documented DF register
// or the field holds an encoding that names no channel count.
uint32_t df_hbm_channels(Chip chip, uint32_t dram_base_address0);
bool df_channel_register_known(Chip chip);
// Reads the register (DF segment 0) and decodes it; 0 as above, also for an all-ones read.
uint32_t read_df_hbm_channels(amd_core::AmdCoreMmio& mmio, Chip chip);


enum class VramWidthSource : uint8_t { kNone, kVbios, kDataFabric, kVfDefault };
const char* vram_width_source_name(VramWidthSource source);
struct VramWidth {
  uint32_t bits = 0;
  VramWidthSource source = VramWidthSource::kNone;
};
inline constexpr uint32_t kVega10VfVramWidthBits = 2048;    // 9.8, 16
inline constexpr uint32_t kHbmChannelBitsDiscrete = 128;    // 9.8
inline constexpr uint32_t kHbmChannelBitsApu = 64;
// 9.8 / 16. `vbios` is null when no image was read (or a VF, which cannot read the table); `df_channels` from read_df_hbm_channels.
VramWidth vram_width(Chip chip, bool sriov_vf, const VbiosFacts* vbios, uint32_t df_channels);

}  // namespace hardware::amd_gfx9
