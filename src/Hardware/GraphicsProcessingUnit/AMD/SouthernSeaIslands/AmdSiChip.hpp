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

// Identification of the Southern Islands (GFX6) and Sea Islands (GFX7) chips (docs/Hardware/AMD/SouthernSeaIslands.md sections 1, 3, 4 and
// 9.7): which chip a PCI device is, the facts the document gives per chip, the revision words, the memory type and the video memory size and
// range. Pure functions of their inputs; nothing here touches a register.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

inline constexpr uint16_t kAmdVendorId = 0x1002;

enum class Generation : uint8_t { Gfx6, Gfx7 };

// Section 3: the gpu-init tables of the Linux drivers.
struct Geometry {
  uint8_t shader_engines;
  uint8_t tile_pipes;
  uint8_t cus_per_sh;
  uint8_t shs_per_se;
  uint8_t rbs_per_se;
  uint8_t texture_channel_caches;
  uint32_t gb_addr_config;          // the per-chip value; ROW_SIZE is replaced at run time (7.6 step 2)
  uint16_t sc_back_end_fifo;        // 0x100, 0x40 on Cape Verde, Oland, Hainan
  uint8_t gs_vertex_table_depth;    // 32, 16 on Oland, Hainan, Kaveri, Kabini, Mullins
};
// Constants of section 3 that are the same on every chip.
inline constexpr uint32_t kShaderGprs = 256;
inline constexpr uint32_t kHardwareContexts = 8;
inline constexpr uint16_t kScFrontEndFifo = 0x20;
inline constexpr uint16_t kScHizTileFifo = 0x30;
inline constexpr uint16_t kScEarlyzTileFifo = 0x130;

struct ChipInfo {
  Chip chip;
  Generation generation;
  const char* name;                 // the Linux family name ("Tahiti", "Cape Verde")
  const char* firmware;             // the lower-case firmware prefix (8.1: "verde" for Cape Verde)
  const char* legacy_firmware;      // the upper-case prefix of the legacy radeon files
  bool apu;                         // integrated: video memory is system RAM, no MC or SMC firmware
  uint8_t dce_major, dce_minor;     // 0.0: no display engine (Hainan)
  uint8_t crtcs;                    // as the Linux drivers configure them
  uint8_t uvd_major, uvd_minor;     // 0.0: none
  uint8_t vce_major, vce_minor;     // 0.0: none
  uint8_t mec_count;                // GFX7 compute micro engines (Kaveri 2, the others 1); 0 on GFX6
  Geometry geometry;
};
const ChipInfo& chip_info(Chip chip);
inline bool has_display(const ChipInfo& info) { return info.dce_major != 0; }
inline bool has_uvd(const ChipInfo& info) { return info.uvd_major != 0; }
inline bool has_vce(const ChipInfo& info) { return info.vce_major != 0; }
inline bool is_gfx7(const ChipInfo& info) { return info.generation == Generation::Gfx7; }

// 7.6 step 5: the render-backend bits per SH (RBs per SE / SHs per SE) and the slot each SH occupies in the disabled mask (4 on Hawaii, 2 else).
uint32_t rb_bits_per_sh(const ChipInfo& info);
uint32_t rb_slot_width(const ChipInfo& info);

struct Identity {
  Chip chip = Chip::Count;
  uint16_t device = 0;
  uint8_t revision = 0;     // PCI revision ID (configuration space offset 8)
  bool mobile = false;
  IdSource source = IdSource::Both;
};
// 1.1: the device ID (vendor 0x1002) of one of the chips, or false.
[[nodiscard]] bool identify(uint16_t vendor, uint16_t device, uint8_t revision, Identity* out);

// 1.2: the internal revision is CC_DRM_ID_STRAPS (0x5564) bits 31:28 on GFX6 and GFX7.
inline constexpr uint32_t kCcDrmIdStraps = 0x5564;
inline constexpr uint32_t internal_revision(uint32_t straps) { return straps >> 28; }
// 1.2: the amdgpu "external revision" user space tells the chips of one family apart by.
uint32_t external_revision(Chip chip, uint16_t device, uint32_t internal);

// libdrm's name for (device, revision), or nullptr when the table has none (ProductNames companion).
const char* product_name(uint16_t device, uint8_t revision);

// 1.2: MC_SEQ_MISC0.
enum class MemoryType : uint8_t { Unknown, Gddr5, Ddr3 };
struct MemoryInfo {
  MemoryType type = MemoryType::Unknown;
  uint8_t vendor = 0;       // bits 11:8
  uint8_t revision = 0;     // bits 15:12
  bool si58 = false;        // GFX6: bits 31:24 == 0x58 select the si58 MC firmware (8.1)
};
MemoryInfo decode_mc_seq_misc0(uint32_t value);

// 4: CONFIG_MEMSIZE (0x5428) in MiB; on GFX6 a value with both 16-bit halves set is a firmware error and only the low half counts. Bytes.
uint64_t vram_bytes(Generation generation, uint32_t config_memsize);

// 7.4: the video memory range the firmware left in MC_VM_FB_LOCATION: start = low 16 bits << 24, end = (high 16 bits << 24) | 0xFFFFFF.
struct FbRange {
  uint64_t start = 0, end = 0;   // first and last byte in the GPU's physical address space
};
FbRange decode_fb_location(uint32_t value);
// 4: on an APU the system-RAM address of the video memory is MC_VM_FB_OFFSET << 22.
inline constexpr uint64_t apu_vram_physical(uint32_t mc_vm_fb_offset) { return uint64_t{mc_vm_fb_offset} << 22; }

// 4: which BARs hold what. The register BAR is 2 before Bonaire and 5 from Bonaire on; GFX7 has doorbells in BAR 2.
inline constexpr uint8_t kFramebufferBar = 0;
inline constexpr uint8_t register_bar(Generation generation) { return generation == Generation::Gfx6 ? 2 : 5; }
inline constexpr int8_t doorbell_bar(Generation generation) { return generation == Generation::Gfx6 ? -1 : 2; }
// 5.1: the register address map ends at 0x3FFFF; the unit maps that window (the BAR's size is not known through IPciBus).
inline constexpr uint64_t kRegisterWindowBytes = 0x40000;
// 4: the chips accept 40-bit bus addresses.
inline constexpr uint32_t kDmaAddressBits = 40;

// 9.7: the bus width for bandwidth estimates. MC_SHARED_CHMAP.NOOFCHAN (bits 15:12) is a code; MC_ARB_RAMCFG.CHANSIZE (bit 8) gives 64-bit
// channels, else 32 (16 with the GFX6 CHANSIZE_OVERRIDE bit 11). 0 for a channel code the document does not list.
uint32_t channel_count(uint32_t mc_shared_chmap);
uint32_t channel_bits(Generation generation, uint32_t mc_arb_ramcfg);
// 7.6 step 2: row kilobytes = 4 * 2^(8 + NOOFCOLS) / 1024, capped at 4; the ROW_SIZE code is 0, 1, 2 for 1, 2, 4 KiB.
uint32_t row_size_kib(uint32_t mc_arb_ramcfg);
uint32_t row_size_code(uint32_t mc_arb_ramcfg);
// GB_ADDR_CONFIG for the chip with its ROW_SIZE (bits 29:28) replaced.
uint32_t gb_addr_config(const ChipInfo& info, uint32_t mc_arb_ramcfg);

}  // namespace hardware::amd_si
