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
// What a GFX8 chip is (docs/Hardware/AMD/VolcanicIslandsPolaris.md): identification by PCI ID with the 67FF override (1.2), the
// block versions (1.1), the revisions and variants (1.3), the configuration constants (1.4, with the BIOS values on Polaris and VegaM),
// bus facts (4), memory facts (7.2), the address configuration (7.4.2 step 2), the Mesa limits (11.6), the tiling facts (9.7) and the
// kernel-to-user family numbers (17). Everything here is a pure function of register values the caller read: no register access.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChipId.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

namespace hardware::amd_polaris {

// A block version as the Linux driver registers it (major.minor); 0.0 means the chip has no such block.
struct BlockVersion {
  uint8_t major = 0, minor = 0;
  constexpr bool present() const { return major != 0; }
};

enum class IhKind : uint8_t { Iceland, Tonga, Carrizo };   // section 7.8 (Topaz), 14.1 (the two bring-up forms)

// The display core's version per chip (1.1): DCE 10.0 on Tonga and Fiji, 11.0 on Carrizo and Stoney, 11.2 on Polaris, 11.22 on VegaM.
enum class DisplayVersion : uint8_t { None, Dce10_0, Dce11_0, Dce11_2, Dce11_22 };

// GB_TILE_MODE PIPE_CONFIG of the chip's modes (9.7).
enum class PipeConfig : uint8_t { P2 = 0, P4_16x16 = 5, P8_32x32_16x16 = 12, P16_32x32_16x16 = 17 };

struct ChipInfo {
  Chip chip;
  const char* name;              // "Polaris 10"
  const char* firmware_prefix;   // "polaris10" (8.1)
  bool apu;
  BlockVersion gfx, gmc, sdma, uvd, vce;
  IhKind ih;
  DisplayVersion display;
  uint8_t sdma_engines;          // 2, Stoney 1
  uint8_t smu;                   // 7 (discrete) or 8 (APU)
  uint8_t mec_count;             // 2, Topaz and Stoney 1
  bool mec2_image;               // <chip>_mec2.bin exists (all but Stoney and Topaz; optional even there)
  bool mc_firmware;              // Tonga, Polaris 10/11/12 (8.1) and Topaz (topaz_mc.bin, 7.8)
  bool polaris_names;            // the `_2` CP image names are tried first (8.1)
  // 1.4. config_from_bios: Polaris and VegaM take the six engine counts from the BIOS GFX info table.
  bool config_from_bios;
  uint8_t shader_engines, sh_per_se, backends_per_se, tile_pipes, cu_per_sh, texture_channel_caches, gs_threads;
  uint32_t gb_addr_config_base;
  // 1.3: external revision = rev_id + offset; Topaz is fixed at 0x01.
  uint8_t external_revision_offset;
  bool external_revision_fixed;
  uint32_t gart_mib;             // 9.1 (7.8 for Topaz)
  // 11.6 (Mesa).
  uint8_t waves_per_simd;        // 10; Polaris and VegaM 8
  uint8_t lds_banks;             // 32; Stoney 16
  uint16_t l2_per_channel_kib;
  bool rb_plus, etc2, sparse, tc_compatible_htile, fixed_96_sgprs;
  bool async_compute_threadgroup_bug, streamout_vgt_hang_bug, unpacked_d16, slow_unaligned_cp_dma;
  uint8_t offchip_wg_per_se_limit;   // 127, Carrizo and Stoney 63 (11.2)
  PipeConfig pipe_config;
  uint8_t fallback_pipes;        // 9.7
  const tables::TileTable* tile_table;
  amd_fw::Chip fw_chip;          // the FirmwarePspSmu unit's name for the chip
  uint8_t family_order;          // Mesa amd_family.h order among the GFX8 chips (0 = Tonga ... 8 = VegaM)
};

const ChipInfo& chip_info(Chip chip);
inline bool is_polaris(Chip chip) { return chip == Chip::Polaris10 || chip == Chip::Polaris11 || chip == Chip::Polaris12; }

// 17: AMDGPU_FAMILY_VI (130) for the discrete parts, AMDGPU_FAMILY_CZ (135) for Carrizo and Stoney.
inline constexpr uint32_t kFamilyVi = 130, kFamilyCz = 135;
inline uint32_t family(const ChipInfo& info) { return info.apu ? kFamilyCz : kFamilyVi; }

// ---------------------------------------------------------------------------------------------------------------- identification

struct Identity {
  Chip chip = Chip::Count;
  uint16_t device = 0;
  uint8_t revision = 0;            // PCI revision ID (configuration offset 8)
  uint16_t subsystem_vendor = 0, subsystem_device = 0;
};

// 1.2: the chip of an AMD device ID, with device 67FF revisions E3, E7, F3, F7 taken as Polaris 10 (applied before anything else).
// False: not a GFX8 device.
[[nodiscard]] bool identify(uint16_t vendor, uint16_t device, uint8_t revision, uint16_t subsystem_vendor, uint16_t subsystem_device,
                            Identity* out);

// 1.3: the silicon revision. Discrete parts: PCIE_EFUSE4.STRAP_BIF_ATI_REV_ID; APUs: SMC 0xC0014044 bits 12:9.
inline constexpr uint32_t kApuRevisionSmcAddress = 0xC0014044;
uint32_t silicon_revision_discrete(uint32_t pcie_efuse4);
uint32_t silicon_revision_apu(uint32_t smc_c0014044);
uint32_t external_revision(Chip chip, uint32_t rev_id);

struct Variants {
  bool bristol_ridge = false;   // Carrizo, PCI revision C8..CE or E1..E6
  bool p20 = false, p30 = false, p21 = false, p31 = false, p23 = false, p22 = false;
};
Variants variants(const Identity& identity, uint32_t external_revision);

// ---------------------------------------------------------------------------------------------------------------- configuration (1.4)

struct GfxConfig {
  uint32_t shader_engines = 0, sh_per_se = 0, backends_per_se = 0, tile_pipes = 0, cu_per_sh = 0, texture_channel_caches = 0;
  uint32_t gs_threads = 0, gb_addr_config_base = 0;
  // Common to all (1.4).
  uint32_t gprs = 256, hw_contexts = 8;
  uint32_t sc_prim_fifo_frontend = 0x20, sc_prim_fifo_backend = 0x100, sc_hiz_tile_fifo = 0x30, sc_earlyz_tile_fifo = 0x130;
  uint32_t wave_lanes = 64, simds_per_cu = 4, lds_kib_per_cu = 64, scratch_slots_per_cu = 32;
};
// The BIOS GFX info counts (AtomBios unit, read_gfx_config) the Polaris and VegaM constants come from.
struct BiosGfxCounts {
  uint32_t shader_engines = 0, sh_per_se = 0, backends_per_se = 0, tile_pipes = 0, cu_per_sh = 0, texture_channel_caches = 0;
};
// The fixed constants of the chip, or (Polaris, VegaM) the BIOS counts. False when the chip needs the BIOS and `bios` is null or has
// a zero count (the document gives no fallback values for those chips).
[[nodiscard]] bool gfx_config(const ChipInfo& info, const BiosGfxCounts* bios, GfxConfig* out);
// Out-of-order rasterisation and distributed tessellation (11.6): chips with at least two shader engines.
inline bool has_two_shader_engines(const GfxConfig& config) { return config.shader_engines >= 2; }

// ---------------------------------------------------------------------------------------------------------------- memory (4, 7.2)

// CONFIG_MEMSIZE in MiB with the garbage rule: an upper half that is not zero means only the low 16 bits count, unless those are zero.
uint64_t vram_bytes(uint32_t config_memsize);
// CONFIG_MEMSIZE reads all ones while the chip is in reset.
inline bool config_memsize_valid(uint32_t value) { return value != 0xFFFFFFFFu; }

enum class VramType : uint8_t { Unknown, Gddr1, Ddr2, Gddr3, Gddr4, Gddr5, Hbm, Ddr3 };
const char* vram_type_name(VramType type);
// Which register holds the type: MC_SEQ_MISC0, or dword 0xA71 (MC_SEQ_MISC0_FIJI) on Fiji and VegaM. APUs report Unknown.
inline constexpr uint32_t kMcSeqMisc0Fiji = 0xA71;
uint32_t vram_type_register(Chip chip);
VramType vram_type(const ChipInfo& info, uint32_t misc0);

// MC_ARB_RAMCFG.CHANSIZE ? 64 : 32 bits times the channels of MC_SHARED_CHMAP.NOOFCHAN; 0 for a NOOFCHAN beyond the table.
uint32_t vram_width_bits(uint32_t mc_arb_ramcfg, uint32_t mc_shared_chmap);
uint32_t channel_count(uint32_t noofchan);

// 7.4.2 step 2: the memory row size in KiB (1, 2 or 4). Discrete: 4 * 2^(8 + NOOFCOLS) / 1024 clamped to 4. APU: from the four DIMM
// address-map fields (0, 3, 4 and above 12 absent; any present 11 means 2 KiB, else 1 KiB).
uint32_t row_size_kib_discrete(uint32_t mc_arb_ramcfg);
uint32_t row_size_kib_apu(uint32_t dram0_mapping, uint32_t dram1_mapping);
// GB_ADDR_CONFIG = base with ROW_SIZE (29:28) = 0, 1, 2 for 1, 2, 4 KiB; also written to HDP_ADDR_CONFIG and DMIF_ADDR_CALC.
uint32_t gb_addr_config(uint32_t base, uint32_t row_size_kib);

// VRAM base in the GPU physical space: (MC_VM_FB_LOCATION & 0xFFFF) << 24; top = ((value >> 16) << 24) | 0xFFFFFF.
struct FbRange {
  uint64_t base = 0, top = 0;
};
FbRange fb_range(uint32_t mc_vm_fb_location);
// APU carve-out CPU address (4): MC_VM_FB_OFFSET << 22.
inline uint64_t apu_carveout_address(uint32_t mc_vm_fb_offset) { return uint64_t{mc_vm_fb_offset} << 22; }

// ---------------------------------------------------------------------------------------------------------------- bus (4)

inline constexpr uint8_t kFramebufferBar = 0, kDoorbellBar = 2, kRegisterBar = 5;
inline constexpr uint64_t kRegisterWindowBytes = 0x40000;   // see the status file: every documented register is below 256 KiB
inline constexpr uint32_t kDmaAddressBits = 40;
inline constexpr uint32_t kDoorbellBytes = 4;
inline constexpr uint64_t doorbell_offset(uint32_t index) { return uint64_t{index} * kDoorbellBytes; }

// The graphics reference clock ("xclk") in 10 kHz units (4): Stoney always 10000; Carrizo the BIOS SPLL reference; discrete parts
// 1000 when CG_CLKPIN_CNTL_2.MUX_TCLK_TO_XCLK, else the BIOS reference / 4 when CG_CLKPIN_CNTL.XTALIN_DIVIDE, else the BIOS reference.
uint32_t reference_clock(const ChipInfo& info, uint32_t bios_reference, uint32_t cg_clkpin_cntl, uint32_t cg_clkpin_cntl_2);

// "Polaris 10 (Ellesmere)" style long name for the boot log.
const char* long_name(Chip chip);

}  // namespace hardware::amd_polaris
