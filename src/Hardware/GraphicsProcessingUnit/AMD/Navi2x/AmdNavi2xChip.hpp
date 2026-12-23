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

// What a GFX10.3 chip is (docs/Hardware/AMD/Navi2x.md sections 1, 3, 4, 8, 9.1, 12, 13, 15 and 16): identification from the GC version of
// the IP discovery table or from the PCI ID, the external revision, the per-chip facts the bring-up and user mode need, the choice of
// register sequence by IP version, the firmware file names and the firmware-version gates, the video capability lists, the reset method
// and the clock- and power-gating feature flags.
//
// Everything here is a pure function of its arguments (static tables, no state, no allocation), usable from any context.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::amd_navi2x {

using amd_core::IpVersion;
using amd_core::ip_version;

inline constexpr uint16_t kAmdVendorId = 0x1002;

// Clock- and power-gating features (15.3), one bit each.
enum CgFlag : uint32_t {
  kCgGfxMgcg = 1u << 0, kCgGfxMgls = 1u << 1, kCgGfxCgcg = 1u << 2, kCgGfxCgls = 1u << 3, kCgGfx3dCgcg = 1u << 4, kCgGfx3dCgls = 1u << 5,
  kCgGfxCpLs = 1u << 6, kCgGfxRlcLs = 1u << 7, kCgGfxFgcg = 1u << 8, kCgMcMgcg = 1u << 9, kCgMcLs = 1u << 10, kCgVcnMgcg = 1u << 11,
  kCgJpegMgcg = 1u << 12, kCgHdpMgcg = 1u << 13, kCgHdpLs = 1u << 14, kCgIh = 1u << 15, kCgSdmaMgcg = 1u << 16, kCgSdmaLs = 1u << 17,
  kCgAthubMgcg = 1u << 18, kCgAthubLs = 1u << 19,
};
enum PgFlag : uint32_t {
  kPgGfx = 1u << 0, kPgVcn = 1u << 1, kPgVcnDpg = 1u << 2, kPgJpeg = 1u << 3, kPgAthub = 1u << 4, kPgMmhub = 1u << 5,
};

// The reset method of 15.1.
enum class ResetMethod : uint8_t { kMode1, kMode2, kBacoOrMode1 };

// Where the 100 MHz GPU clock counter lives (15.2): SMUIO segment 1 and the offsets of its upper and lower half.
struct ClockCounterLocation {
  uint32_t upper_offset;   // dword offset inside SMUIO segment 1
  uint32_t lower_offset;
};

// One golden table (Navi2x.GoldenRegisters.md): a table and the optional second part applied after it.
struct AmdNavi2xGoldenTable {
  const GoldenEntry* first;
  uint32_t first_count;
  const char* first_name;
  const GoldenEntry* second;
  uint32_t second_count;
  const char* second_name;
};

// The facts of one chip.
struct ChipInfo {
  Chip chip;
  const char* name;                 // "Navi 21"
  const char* code_name;            // "Sienna Cichlid"
  uint32_t gc;                      // ip_version() of GC
  uint32_t family;                  // kernel family number reported to user mode (1.1, 17)
  bool apu;
  uint8_t sdma_instances;           // 1.3
  uint32_t sdma;                    // SDMA ip_version()
  uint32_t mall_mib;                // Infinity Cache size, 0 on the APUs (3)
  uint16_t pc_lines;                // parameter-cache lines (3)
  uint16_t l2_per_channel_kib;      // GL2 per TCC (3)
  uint8_t external_revision_offset; // added to the strap revision (1.2)
  uint32_t dcn;                     // DCN ip_version() of the table of 1.3 (Rembrandt: 3.1.2, also 3.1.3)
  uint8_t display_pipes;            // 12
  uint32_t gart_mib;                // 9.1
  const char* firmware_prefix;      // 8: graphics images <prefix>_pfp.bin ...
  const char* sdma_firmware;
  const char* psp_sos;              // nullptr on the TOC chips
  const char* psp_toc;              // nullptr on the SOS chips
  const char* psp_ta;               // nullptr where the chip has none (Van Gogh)
  const char* psp_asd;              // Van Gogh only
  const char* psp_cap;              // Navi 21 SR-IOV only
  const char* smu_firmware;         // nullptr: the SMU firmware is part of the system firmware (APUs)
  const char* dmcub_firmware;
  const AmdNavi2xGoldenTable* golden;   // filled from the generated tables (golden_table())
  uint32_t cg_flags;                // 15.3
  uint32_t pg_flags;
  ClockCounterLocation clock_counter;
  bool clock_counter_needs_discovery;   // GC 10.3.6/10.3.7: no base header, SMUIO segment 1 from discovery (15.2, 19)
  bool bases_need_discovery;            // GC 10.3.6/10.3.7 (4.2)
};

// The info of a chip, or nullptr for kUnknown.
const ChipInfo* chip_info(Chip chip);
const char* chip_name(Chip chip);

// The chip of a GC version (major.minor.revision compared; 10.3.0 to 10.3.7), or kUnknown.
Chip chip_from_gc(IpVersion gc);
// The chip of a device ID: one listed in 1.1, or one of the IDs seen in practice; kUnknown otherwise (identify through discovery then).
Chip chip_from_pci(uint16_t device);
bool pci_id_listed(uint16_t device);

// The kernel family of a chip (143 NV, 144 VGH, 146 YC, 149, 151).
inline constexpr uint32_t kFamilyNv = 143, kFamilyVgh = 144, kFamilyYc = 146, kFamilyGc1036 = 149, kFamilyGc1037 = 151;

// 1.2: the strap register at the location the NBIO version uses and the revision field [27:24] of its value.
uint32_t revision_strap_mmio(IpVersion nbio);
constexpr uint32_t strap_revision(uint32_t strap) { return (strap >> 24) & 0xF; }
// The external revision: strap revision + the chip's offset; Rembrandt device 0x1681 always reports 0x20.
uint32_t external_revision(Chip chip, uint32_t strap_revision_value, uint16_t device);
// The range user mode recognises a discrete chip's external revision in (1.2): lower bound inclusive, upper exclusive. False for an APU.
bool external_revision_range(Chip chip, uint32_t* low, uint32_t* high);

// 1.2 / 16: a Navi 22 board whose PCI revision is one of the listed and whose discovery table reports VCN instance 1 as 3.0.1 has a wrong
// harvest table: VCN instance 1 is harvested.
bool vcn1_harvest_quirk(Chip chip, uint8_t pci_revision, IpVersion vcn1);

// The product name for a (device, revision), or nullptr (display only: never used to identify the chip).
const char* product_name(uint16_t device, uint8_t revision);

// --- Sequence selection by IP version (1.3). kUnknown: a version the document does not list; the block is refused.
enum class HdpSequences : uint8_t { kUnknown, kHdp50, kHdp52 };
enum class MmhubSequences : uint8_t { kUnknown, kMmhub21, kMmhub23 };
enum class MmhubClients : uint8_t { kUnknown, kMmhub21, kMmhub212, kMmhubApu };
enum class NbioSequences : uint8_t { kUnknown, kNbio23, kNbio72 };
enum class SmuioSequences : uint8_t { kUnknown, kSmuio110, kSmuio1106, kSmuio1303 };
HdpSequences hdp_sequences(IpVersion hdp);
MmhubSequences mmhub_sequences(IpVersion mmhub);
MmhubClients mmhub_clients(IpVersion mmhub);
NbioSequences nbio_sequences(IpVersion nbio);
SmuioSequences smuio_sequences(IpVersion smuio);
// IH: OSSSYS 5.x. Whether IH_CHICKEN.MC_SPACE_GPA_ENABLE applies (direct loading only: 5.0.3, 5.2.0, 5.2.1; 14.2 step 1).
bool osssys_supported(IpVersion oss);
bool ih_needs_gpa_chicken(IpVersion oss);

// NBIO 7.x variants (7.2.1): which location / register each version uses.
struct Nbio72Variant {
  bool yc_locations;          // 7.2.1, 7.3.0, 7.5.0: strap at 0x034D4, BIF_FB_EN at 0x03880, BIF1_PCIE_MST_CTRL_3, BIF1 light sleep
  bool clear_no_soft_reset;   // 7.3.0, 7.5.1: clear STRAP_NO_SOFT_RESET_DEV2_F0
};
bool nbio72_variant(IpVersion nbio, Nbio72Variant* out);

// --- 15.1 reset method by MP1 version.
ResetMethod reset_method(IpVersion mp1);
const char* reset_method_name(ResetMethod method);

// --- 15.2 clock counter: the dword index of the upper and lower half. The base is SMUIO segment 1 (0x16A00 on every chip with a base
// header; from the discovery table on GC 10.3.6/10.3.7).
inline constexpr uint32_t kSmuioSegment1Base = 0x16A00;
void clock_counter_words(const ChipInfo& chip, uint32_t smuio_segment1_base, uint32_t* upper, uint32_t* lower);

// --- 8 firmware.
enum class GfxImage : uint8_t { kPfp, kMe, kCe, kMec, kMec2, kRlc };
// "amdgpu/<prefix>_pfp.bin" and so on. False only if the name does not fit.
[[nodiscard]] bool graphics_firmware_name(const ChipInfo& chip, GfxImage image, FixedString<64>* out);
// "amdgpu/<file>" for a bare file name of ChipInfo.
[[nodiscard]] bool firmware_path(const char* file, FixedString<64>* out);
// The VCN image by VCN version (13 and 8: GC 10.3.7 picks by the reported version). nullptr: not a version of these chips.
const char* vcn_firmware(Chip chip, IpVersion vcn);
// The DMCUB image by DCN version (8: DCN 3.0.0 with GC 10.3.0 is Navi 21's image, with any other GC Navi 22's). nullptr: unknown.
const char* dmcub_firmware(IpVersion dcn, IpVersion gc);
// Display pipes by DCN version (12); 0 for an unknown version.
uint32_t display_pipes(IpVersion dcn);

// Firmware-version gates (7.10, 8, 11.7, 16).
struct CpFirmwareVersions {
  uint32_t me = 0, pfp = 0, mec = 0;
  uint32_t me_feature = 0;
};
bool cleaner_shader_supported(Chip chip, const CpFirmwareVersions& versions);
bool sdma_mgcg_allowed(IpVersion sdma, uint32_t sdma_firmware_version);
bool sdma_ls_allowed(IpVersion sdma, uint32_t sdma_firmware_version);
bool predication_32bit_supported(const CpFirmwareVersions& versions);
// 11.1 / 16: an indirect DISPATCH_TASKMESH_INDIRECT_MULTI_ACE with a zero count is safe only on MEC >= 100 (>= 18 on Raphael, Mendocino).
bool taskmesh_zero_count_safe(Chip chip, uint32_t mec_version);

// --- 13 video capabilities.
enum class VideoCodec : uint8_t { kMpeg2, kMpeg4, kH264, kVc1, kHevc, kJpeg, kVp9, kAv1 };
struct VideoCap {
  VideoCodec codec;
  uint16_t max_width, max_height;
  uint16_t max_level;   // 0: not given
};
struct VideoCaps {
  ArrayView<const VideoCap> decode;
  ArrayView<const VideoCap> encode;
};
// The lists reported for a VCN version. `instance0_harvested`: Navi 21/22 with VCN instance 0 harvested (no AV1). False for an unknown
// version.
bool video_caps(IpVersion vcn, bool instance0_harvested, VideoCaps* out);
// Navi 24 has no JPEG engine (1.3, 13).
bool has_jpeg(Chip chip);

// --- Per-chip behaviour switches the bring-up and user mode consult (7.5, 6.1, 11, 16).
bool cam_probe_needed(Chip chip);              // 6.1: discrete chips only
bool rb_map_skips_disabled_sa(Chip chip);      // 7.5 step 4: GC 10.3.0, 10.3.3, 10.3.6
bool wgp_map_skips_disabled_sa(Chip chip);     // 7.5 step 5: GC 10.3.0, 10.3.3, 10.3.6, 10.3.7
bool utcl2_harvest_needed(Chip chip);          // 9.3: Van Gogh and Rembrandt
bool ngg_passthrough_no_msg(Chip chip);        // 11.1: Navi 23, 24, Rembrandt, Raphael, Mendocino
bool vrs_coarse_depth_bug(Chip chip);          // 11.11: Navi 21, 22, Van Gogh
bool vrs_ds_export_bug(Chip chip);             // 11.11: Navi 21, 22, Van Gogh (the safe choice)
bool dcc_write_compress_read_bug(Chip chip);   // 11.6: Navi 23, Van Gogh, Rembrandt
// 11.9: whether the thread-trace stop replaces the FINISH_DONE wait by a full idle wait (Navi 23, 24, Rembrandt always; Van Gogh when
// render backends are harvested).
bool sqtt_idle_wait_instead_of_finish(Chip chip, bool rbs_harvested);
bool displayable_dcc_allowed(Chip chip, uint32_t cu_count);   // 11.4: more than 4 CUs

// The binning max allocation count of 3 (pc_lines / 3).
constexpr uint32_t binning_max_alloc_count(const ChipInfo& chip) { return chip.pc_lines / 3u; }
// The "L3" size user mode reports when the kernel reports no MALL size (3): num_tcc x 8 MiB on Navi 21/22, x 4 MiB on the others.
uint32_t user_mode_l3_mib_fallback(Chip chip, uint32_t num_tcc);

}  // namespace hardware::amd_navi2x
