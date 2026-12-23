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

// The GFX9 chips and every per-chip fact of docs/Hardware/AMD/Vega.md that a driver decides before (or without) touching the device:
// identification by PCI ID and revision (1.1), the external revision and family (1.2, 17), the IP versions (1.3), the doorbell layouts
// (4.3), GB_ADDR_CONFIG (5.3), the golden-table order (6.5), firmware names and version gates (8.1, 8.3), the memory parameters (9.1,
// 9.3), GDS (11.8), the user-mode limits and flags (11.9), the reference clock (15.1), clock/power gating (15.2), GFXOFF board quirks
// (15.5) and the reset method (15.6).
//
// Everything here is a pure function of its arguments: no state, no allocation, usable from any context.
//
// Two revisions are involved and must not be confused (status file, decision D1): `rev_id` is the 4-bit STRAP_ATI_REV_ID field of
// RCC_DEV0_EPF0_STRAP0 read through NBIO (it tells Raven2 from Raven and Picasso and is the base of the external revision), while
// `pci_revision` is the configuration-space revision byte (it tells the Picasso AM4 parts, the Vega 10 ACG boards and the GFXOFF
// quirk boards apart).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_gfx9 {

using amd_core::IpVersion;
using amd_core::ip_version;

inline constexpr uint16_t kAmdVendorId = 0x1002;

// The chips of 1.1. GC 9.4.3 and later (MI300) are summarised in 1.5 and brought up by Vega.Mi300.md; they are not identified here.
enum class Chip : uint8_t {
  kVega10,
  kVega12,
  kVega20,
  kRaven,
  kPicasso,
  kRaven2,
  kRenoir,
  kGreenSardine,
  kArcturus,
  kAldebaran,
};
inline constexpr uint32_t kChipCount = 10;

// The PCI device ID decides the "base" chip: Raven2 is a Raven (0x15DD) or Picasso (0x15D8) whose rev_id is 8 or more.
enum class PciChip : uint8_t { kNone, kVega10, kVega12, kVega20, kRaven, kPicasso, kRenoir, kGreenSardine, kArcturus, kAldebaran };
PciChip pci_chip(uint16_t device);

// Every device ID of 1.1 (sorted), for the registration's match table.
inline constexpr uint16_t kPciDeviceIds[] = {
    0x15D8, 0x15DD, 0x15E7, 0x1636, 0x1638, 0x164C, 0x66A0, 0x66A1, 0x66A2, 0x66A3, 0x66A4, 0x66A7, 0x66AF, 0x6860,
    0x6861, 0x6862, 0x6863, 0x6864, 0x6867, 0x6868, 0x6869, 0x686A, 0x686B, 0x686C, 0x686D, 0x686E, 0x686F, 0x687F,
    0x69A0, 0x69A1, 0x69A2, 0x69A3, 0x69AF, 0x7388, 0x738C, 0x738E, 0x7390, 0x7408, 0x740C, 0x740F, 0x7410,
};
inline constexpr uint32_t kPciDeviceIdCount = sizeof(kPciDeviceIds) / sizeof(kPciDeviceIds[0]);
ArrayView<const uint16_t> pci_device_ids();

// Mesa / kernel family IDs (17).
inline constexpr uint32_t kFamilyAi = 141;   // 0x8D: Vega 10/12/20, Arcturus, Aldebaran
inline constexpr uint32_t kFamilyRv = 142;   // 0x8E: Raven and Renoir families

enum class DoorbellLayout : uint8_t { kVega10, kVega20 };
enum class Display : uint8_t { kNone, kDce12, kDce12_1, kDcn1_0, kDcn1_0_1, kDcn2_1 };   // DCE 12 = DCI 12.0.0 / 12.0.1
enum class Video : uint8_t { kUvd7Vce4, kUvd7x2Vce4_1, kVcn1_0, kVcn1_0_1, kVcn2_2, kVcn2_5x2, kVcn2_6x2 };

// The IP versions of 1.3 (encoded as amd_core::ip_version). A zero means "not present" or, for Renoir / Green Sardine, "taken from the
// on-chip discovery table" (DF and UMC there; 1.3 says a driver needs neither value).
struct IpVersions {
  uint32_t gc, sdma, mmhub, athub, osssys, hdp, nbio, df, umc, mp0, mp1, thm, smuio;
  uint8_t sdma_count;
  uint8_t umc_count;
};

struct ChipInfo {
  Chip chip;
  const char* name;            // "Vega 10"
  const char* prefix;          // firmware prefix (8.1): "vega10"
  uint32_t family;             // kFamilyAi or kFamilyRv
  bool apu;
  bool graphics;               // has the graphics pipe (CE/PFP/ME, RBs); Arcturus and Aldebaran do not
  bool ras;                    // Vega 20, Arcturus, Aldebaran (9.8, 15.8)
  bool xgmi;                   // Vega 20, Arcturus, Aldebaran (9.2)
  uint8_t max_hive_nodes;      // 4, 8, 16 (9.2); 0 without XGMI
  DoorbellLayout doorbells;
  Display display;
  Video video;
  IpVersions ip;
};

const ChipInfo& chip_info(Chip chip);
const char* chip_name(Chip chip);

// What identification decided.
struct Identity {
  Chip chip = Chip::kVega10;
  uint16_t device = 0;
  uint8_t rev_id = 0;          // STRAP_ATI_REV_ID (0..15)
  uint8_t pci_revision = 0;    // configuration-space revision
  uint16_t subsystem_vendor = 0, subsystem_device = 0;
};

// 1.1: the chip of a device ID and its rev_id. False for another vendor or a device ID that is not a GFX9 chip of 1.1.
[[nodiscard]] bool identify(uint16_t vendor, uint16_t device, uint8_t rev_id, uint8_t pci_revision, Identity* out);
// The rev_id field of RCC_DEV0_EPF0_STRAP0 (bits 27:24).
constexpr uint8_t rev_id_from_strap(uint32_t strap0) { return static_cast<uint8_t>((strap0 >> 24) & 0xF); }
// Where RCC_DEV0_EPF0_STRAP0 is for a chip's NBIO (7.1a): segment 2 index 0x0F on NBIO 6.1 and 7.0, 0x11 on NBIO 7.4.0/7.4.1, 0x15 on
// Aldebaran (NBIO 7.4.4).
uint32_t strap0_index(Chip chip);

// 1.2: the external revision user space selects the chip with.
uint32_t external_revision(Chip chip, uint8_t rev_id);

// 1.1 / 8.1: the Picasso desktop (AM4) parts need picasso_rlc_am4.bin: revisions 0xC8-0xCF and 0xD8-0xDF of device 0x15D8.
bool picasso_am4(const Identity& identity);
// 8.1: the Vega 10 ACG board (device 0x687F with PCI revision 0xC0, 0xC1 or 0xC3) uses vega10_acg_smc.bin.
bool vega10_acg(const Identity& identity);

// 5.3: GB_ADDR_CONFIG. Fixed chips give their value; the others read the register and replace every field but NUM_SHADER_ENGINES and
// NUM_RB_PER_SE.
inline constexpr uint32_t kGbAddrConfigKeepMask = 0xF3E777FFu;   // the bits that are replaced
struct GbAddrConfigRule {
  bool fixed;
  uint32_t value;              // the fixed value, or the OR value
};
GbAddrConfigRule gb_addr_config_rule(Chip chip);
uint32_t gb_addr_config(Chip chip, uint32_t register_value);
struct GbAddrConfigFields {
  uint32_t pipes, pipe_interleave_bytes, max_compressed_frags, bank_interleave_size, banks, shader_engine_tile_size, shader_engines,
      num_gpus, multi_gpu_tile_size, rbs_per_se, row_size, num_lower_pipes, se_enable;
  uint32_t log2_pipes, log2_banks, log2_shader_engines, log2_rbs_per_se, log2_max_compressed_frags;
};
GbAddrConfigFields decode_gb_addr_config(uint32_t value);

// 6.5: the golden tables of a chip, in order. Aldebaran's die-specific table is chosen by the die ID (bit 0 of the SMUIO die ID).
enum class GoldenStep : uint8_t { kGc, kSdma, kMmhubAthub };
struct GoldenOrder {
  const char* tables[3];       // companion names (golden_settings_<name>), up to three
  uint32_t count;
};
GoldenOrder golden_order(Chip chip, GoldenStep step, uint32_t die_id, bool virtual_function);

// 4.2: the segment bases (dword units) of the blocks this unit addresses. A zero means "not present". SDMA engines are given by the
// base their (SDMA0-indexed) registers are added to: engines 0 and 1 in segment 0 of their block, Arcturus engines 2-7 and Aldebaran
// engines 2-4 in segment 1 (4.2). Renoir and Green Sardine take their bases from the discovery table; the values here are those 4.2
// says that table holds, and the device checks the two agree before using them.
struct Bases {
  uint32_t gc[3];
  uint32_t sdma[8];
  uint32_t mmhub[3];
  uint32_t athub;
  uint32_t hdp;
  uint32_t osssys;
  uint32_t nbio[4];
  uint32_t mp0, mp1;
  uint32_t smuio[2];
  uint32_t pwr;
  uint32_t thm;
  uint32_t df;
};
Bases bases(Chip chip);
// 4 * (base[segment] + index): the byte offset in the register BAR, or false for a segment the block does not have.
[[nodiscard]] bool register_byte(ArrayView<const uint32_t> segment_bases, uint8_t segment, uint32_t index, uint64_t* out);

// 4.3: doorbell indices (64-bit units).
struct DoorbellIndices {
  uint32_t kiq, hiq, diq, mec_ring0, mec_ring_count, user_queue_start, user_queue_end, gfx_ring0;
  uint32_t sdma_engine[8];
  uint32_t sdma_count;
  uint32_t sdma_high_priority[2];   // Vega 10 layout only (0 otherwise)
  uint32_t ih, uvd_vcn_ring0_1, vce_ring0_1, vcn_vce_first, vcn_vce_last;
  uint32_t max_assignment;
  uint32_t sdma_range_size;         // dwords: 4 (Vega 10 layout) or 20
};
DoorbellIndices doorbell_indices(Chip chip);
// The value written into engine registers is the dword index (index << 1); the BAR byte offset is index * 8.
constexpr uint32_t doorbell_dword(uint32_t index) { return index << 1; }
constexpr uint64_t doorbell_bar_offset(uint32_t index) { return uint64_t{index} * 8; }
// 10.12: the SDMA page-queue doorbell (dword index).
uint32_t sdma_page_doorbell_dword(Chip chip, uint32_t engine);
// 7.1 step 5 / 14.2 step 5: the IH doorbell range SIZE field per NBIO version (6 on NBIO 6.1, 2 on 7.0, 8 on 7.4).
uint32_t ih_doorbell_range_size(Chip chip);

// 9.1, 9.3: memory parameters.
struct VmGeometry {
  uint64_t vm_bytes;           // the VM size the driver requests
  uint32_t levels;             // page-table levels, root first (PDB2, PDB1, PDB0, PTB = 4)
  uint32_t block_bits;         // 9
  bool translate_further;
};
VmGeometry vm_geometry(Chip chip, uint8_t rev_id);
uint64_t gart_bytes(Chip chip);              // 1 GiB on GC 9.1.0, 9.2.2, 9.3.0; 512 MiB otherwise
uint32_t dma_mask_bits(Chip chip);           // 44; 48 on GC 9.4.2
uint32_t first_kfd_vmid(Chip chip);          // 3 on GC 9.4.1 and 9.4.2; 8 otherwise
inline constexpr uint32_t kVmidCount = 16;
inline constexpr uint64_t kSharedAperture = 0x2000000000000000ull;    // LDS (9.1)
inline constexpr uint64_t kPrivateAperture = 0x1000000000000000ull;   // scratch
inline constexpr uint64_t kPteAddressMask = 0x0000FFFFFFFFF000ull;

// 11.8: GDS, GWS, OA.
struct GdsInfo {
  uint32_t gds_bytes;
  uint32_t compute_max_wave_id;
  uint32_t gws_entries;        // 64
  uint32_t oa_counters;        // 16
};
GdsInfo gds_info(Chip chip);

// 11.9: limits user-mode drivers need.
struct UserModeLimits {
  uint32_t parameter_cache_lines;          // 0 on the compute-only chips
  uint32_t tess_workgroups_per_se;
  uint32_t max_hw_contexts;                // 8
  uint32_t prim_fifo, backend_fifo, hiz_tile_fifo, earlyz_tile_fifo;
};
UserModeLimits user_mode_limits(Chip chip);
// pbb_max_alloc_count = min(128, pc_lines / (4 x SEs)).
uint32_t pbb_max_alloc_count(uint32_t pc_lines, uint32_t shader_engines);

// 11.9 flags (bit set of UserModeFlag).
enum UserModeFlag : uint32_t {
  kLsVgprInitBug = 1u << 0,
  kScissorBug = 1u << 1,
  kSmallPrimFilterSampleLocBug = 1u << 2,
  kPopsMissedOverlapBug = 1u << 3,
  kSmemPartialOobBug = 1u << 4,
  kHtileTcZClearStencilBug = 1u << 5,
  kSramEcc = 1u << 6,
  kFmaMix = 1u << 7,
  kDccConstantEncode = 1u << 8,
  kEtc2 = 1u << 9,
  kRbPlus = 1u << 10,
  kSdmaSparse = 1u << 11,
};
uint32_t user_mode_flags(Chip chip);
// Out-of-order rasterization: GFX9 with two or more shader engines.
constexpr bool out_of_order_rasterization(uint32_t shader_engines) { return shader_engines >= 2; }

// 8.1: firmware file names (amdgpu/<prefix>_<engine>.bin).
enum class Firmware : uint8_t { kPfp, kMe, kCe, kMec, kMec2, kRlc, kSdma0, kSdma1, kSos, kAsd, kTa, kCap, kSmc, kUvd, kVce, kVcn, kDmcu,
                                kDmcub, kGpuInfo };
struct FirmwareOptions {
  bool virtual_function = false;   // Aldebaran under SR-IOV: the sjt MEC images
  uint32_t smu_version = 0;        // Raven kicker detection (SMU firmware >= 0x41E2B)
};
// "amdgpu/<file>", or empty when the chip loads no such image (no graphics pipe, APU PSP images in the platform firmware, no SDMA1
// file, no separate MEC2 image, ...). The MEC2 image is optional where it exists (8.1): a missing file is not an error.
using FirmwareName = FixedString<64>;
Optional<FirmwareName> firmware_name(const Identity& identity, Firmware firmware, const FirmwareOptions& options);
// 8.1: GC 9.3.0, 9.4.1 and 9.4.2 do not load a separate MEC2 image.
bool has_mec2_image(Chip chip);
// 8.4: number of jump tables in the CP table buffer (5 with a MEC2 image, else 4), and the buffer size.
uint32_t cp_jump_table_count(Chip chip);
uint32_t cp_table_bytes(Chip chip);

// 8.3: firmware version gates.
struct CpVersions {
  uint32_t me = 0, me_feature = 0, pfp = 0, pfp_feature = 0, mec = 0, mec_feature = 0, rlc = 0, rlc_feature = 0;
  bool rlc_v2_1 = false;
};
bool cp_firmware_too_old(Chip chip, const CpVersions& v);      // the "warning" row (never on 9.4.1, 9.4.2)
bool me_write_wait_supported(Chip chip, const CpVersions& v);
bool mec_write_wait_supported(Chip chip, const CpVersions& v);
bool cleaner_shader_supported(Chip chip, const CpVersions& v);   // 7.5 step 1 / 10.10 (never on 9.4.1)
bool enlarged_mec_doorbell_range(Chip chip, const CpVersions& v);
bool sdma_page_queue_supported(Chip chip, uint32_t sdma_firmware, bool virtual_function);
bool sdma_context_switch_flag(Chip chip, uint32_t sdma_firmware);   // SDMA 4.2.2 firmware >= 14: PUB_DUMMY_REG2 = 1
bool predication32_supported(const CpVersions& v);                  // ME feature >= 52
bool aldebaran_xnack_chaining(Chip chip, const CpVersions& v);      // GC 9.4.2 with MEC >= 98

// 15.5: GFXOFF. Whether the driver uses it at all, and the boards on which it stays off.
bool gfxoff_used(Chip chip);                                        // Raven family, Renoir family (Vega 12 through the SMU only)
bool gfxoff_board_quirk(const Identity& identity);
// 8.3: GFXOFF on Raven (not Picasso, not Raven2) needs RLC >= 531 (unless kicker), RLC feature >= 1 and an RLC v2.1 header.
bool gfxoff_rlc_ok(const Identity& identity, const CpVersions& v, bool kicker);
bool raven_kicker(Chip chip, uint32_t smu_version);

// 15.1: the GPU timestamp counter frequency in 10 kHz units, from the VBIOS SPLL reference clock (also 10 kHz units).
uint32_t timestamp_clock_10khz(Chip chip, uint32_t vbios_reference_10khz);

// 15.2: clock-gating and power-gating features (bit sets).
enum ClockGate : uint32_t {
  kCgGfxMgcg = 1u << 0, kCgGfxMgls = 1u << 1, kCgGfxRlcLs = 1u << 2, kCgGfxCpLs = 1u << 3, kCgGfx3dCgcg = 1u << 4, kCgGfx3dCgls = 1u << 5,
  kCgGfxCgcg = 1u << 6, kCgGfxCgls = 1u << 7, kCgBifMgcg = 1u << 8, kCgBifLs = 1u << 9, kCgHdpMgcg = 1u << 10, kCgHdpLs = 1u << 11,
  kCgDrmMgcg = 1u << 12, kCgDrmLs = 1u << 13, kCgRomMgcg = 1u << 14, kCgDfMgcg = 1u << 15, kCgSdmaMgcg = 1u << 16, kCgSdmaLs = 1u << 17,
  kCgMcMgcg = 1u << 18, kCgMcLs = 1u << 19, kCgVceMgcg = 1u << 20, kCgUvdMgcg = 1u << 21, kCgVcnMgcg = 1u << 22, kCgJpegMgcg = 1u << 23,
  kCgIhCg = 1u << 24, kCgAthubLs = 1u << 25, kCgAthubMgcg = 1u << 26,
};
uint32_t clock_gating_flags(Chip chip);
enum PowerGate : uint32_t {
  kPgSdma = 1u << 0, kPgVcn = 1u << 1, kPgJpeg = 1u << 2, kPgVcnDpg = 1u << 3,
  kPgGfx = 1u << 4, kPgCp = 1u << 5, kPgRlcSmuHandshake = 1u << 6,   // added when GFXOFF is enabled (15.5)
};
uint32_t power_gating_flags(Chip chip, bool gfxoff_enabled);

// 15.6: reset method.
enum class ResetMethod : uint8_t { kMode1, kMode2, kBaco, kNone };
struct ResetInputs {
  bool smu_supports_baco = false;
  uint32_t psp_sos_version = 0;      // Vega 20 BACO needs >= 0x80067
  bool ras_enabled = false;
  uint32_t smu_version = 0;          // Vega 20 with RAS: no BACO when <= 0x283400
  bool cpu_attached_xgmi = false;    // a GPU attached to the CPU over XGMI always uses mode 2
};
ResetMethod reset_method(Chip chip, const ResetInputs& inputs);
// 15.6: whether an ASIC reset request is carried out on this part (device 0x15DD never; 0x15D8 with rev_id >= 8 only when resuming
// from an aborted S3).
bool asic_reset_performed(const Identity& identity, bool aborted_s3_resume);

// 7.2 / 9.5 helpers that depend only on the chip.
bool system_aperture_last_256k_bug(Chip chip);    // Raven2, Renoir, Green Sardine (9.5 step 2)
bool hdp_invalidate_needed(Chip chip);            // not on HDP 4.4.0 (10.4)
bool mmhub_power_gating(Chip chip);               // Raven family except Picasso (7.2 step 5.3)

}  // namespace hardware::amd_gfx9
