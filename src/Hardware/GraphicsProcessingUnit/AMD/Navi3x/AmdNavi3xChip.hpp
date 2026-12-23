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

// Identification of the GC 11 / 11.5 / 11.7 parts (docs/Hardware/AMD/Navi3x.md sections 1, 3, 4, 15.3, 15.4): the chip of a GC version
// with everything that version selects (level, kind, families, compiler targets, register header, queue topology, VGPRs, MALL, clock and
// power gating flags), the external revision user space tells chips apart by, Mesa's reading of that revision, the display programming
// model, the NBIO model with the place of its silicon-revision strap, the default reset method by MP1 version and the doorbell assignment.
// Everything here is a pure function of version numbers: nothing touches the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"

namespace hardware::amd_navi3x {

using amd_core::IpVersion;
using amd_core::ip_version;

enum class Chip : uint8_t {
  kNavi31,      // GC 11.0.0
  kPhoenix1,    // GC 11.0.1 (also Hawk Point 1)
  kNavi33,      // GC 11.0.2
  kNavi32,      // GC 11.0.3
  kPhoenix2,    // GC 11.0.4 (also Hawk Point 2)
  kStrixPoint,  // GC 11.5.0
  kStrixHalo,   // GC 11.5.1
  kKrackan,     // GC 11.5.2
  kGfx1153,     // GC 11.5.3
  kGc1154,      // GC 11.5.4 (no name in the sources)
  kGfx1156,     // GC 11.5.6
  kGfx1170,     // GC 11.7.0
  kGfx1171,     // GC 11.7.1
  kCount,
};
inline constexpr uint32_t kChipCount = static_cast<uint32_t>(Chip::kCount);

enum class Level : uint8_t { kGfx11, kGfx11_5, kGfx11_7 };

// Clock-gating and power-gating support flags (15.3). Only these are ever enabled on a chip.
enum CgFlag : uint32_t {
  kCgGfxCgcg = 1u << 0, kCgGfxCgls = 1u << 1, kCgGfxMgcg = 1u << 2, kCgGfxRfgcg = 1u << 3, kCgGfxFgcg = 1u << 4, kCgGfxPerf = 1u << 5,
  kCgGfx3dCgcg = 1u << 6, kCgGfx3dCgls = 1u << 7, kCgVcnMgcg = 1u << 8, kCgJpegMgcg = 1u << 9, kCgAthubMgcg = 1u << 10,
  kCgAthubLs = 1u << 11, kCgMcMgcg = 1u << 12, kCgMcLs = 1u << 13, kCgIh = 1u << 14, kCgHdpMgcg = 1u << 15, kCgHdpLs = 1u << 16,
  kCgHdpDs = 1u << 17, kCgHdpSd = 1u << 18, kCgBifMgcg = 1u << 19, kCgBifLs = 1u << 20,
};
enum PgFlag : uint32_t {
  kPgGfx = 1u << 0, kPgVcn = 1u << 1, kPgVcnDpg = 1u << 2, kPgJpeg = 1u << 3, kPgJpegDpg = 1u << 4, kPgAthub = 1u << 5, kPgMmhub = 1u << 6,
};

// What a GC version selects. Queue counts are the hardware's (section 3); the kernel uses fewer gfx pipes with RS64 firmware or TMZ.
struct ChipInfo {
  uint32_t gc;                  // ip_version(11, minor, revision)
  Chip chip;
  const char* name;             // Mesa's chip name
  Level level;
  bool apu;
  uint8_t family;               // kernel family id (145, 148, 150, 154)
  uint8_t display_family;       // what the display core is told (154 for GC 11.5.4, else the family)
  uint16_t llvm_target;         // gfx1100 ... as the compiler is asked for (Mesa's choice; 1150 for GC 11.5.4)
  uint32_t kfd_target;          // the compute driver's target version (110000 ...)
  reg::GcHeader header;         // which GC register header describes the chip (section 5)
  uint16_t vgprs_per_simd;      // physical wave64 VGPRs (3)
  bool mall;                    // a memory-attached last-level cache (3)
  uint8_t gfx_pipes, gfx_queues_per_pipe, compute_pipes, compute_queues_per_pipe, mes_pipes;
  uint32_t cg_flags, pg_flags;  // 15.3
};

// The chip of a GC version (major.minor.revision; variant and sub-revision ignored), or null for a version this document does not cover.
const ChipInfo* chip_info(IpVersion gc);
const ChipInfo& chip_info(Chip chip);
const char* chip_name(Chip chip);

// --- 1.1 external revision -------------------------------------------------------------------------------------------------------------
// The silicon revision is the 4-bit STRAP_ATI_REV_ID_DEV0_F0; the external revision is it plus the chip's offset (GC 11.5.0: 0x01 when
// the silicon revision is 0, otherwise 0x10). False for a silicon revision above 15.
[[nodiscard]] bool external_revision(const ChipInfo& chip, uint32_t silicon_revision, uint8_t* out);

// Mesa's reading of (family, external revision): the chip it names, with Hawk Point folded into Phoenix (1.1). Phoenix1/2 vs Hawk Point is
// reported in `hawk_point`. False for a revision outside every range of the family (0x00, 0xFF, or a family without that range).
struct MesaIdentity {
  Chip chip;
  bool hawk_point;
};
[[nodiscard]] bool mesa_identify(uint8_t family, uint8_t external_rev, MesaIdentity* out);

// --- 1.2 display programming model -----------------------------------------------------------------------------------------------------
enum class DcnModel : uint8_t { kUnknown, kDcn314, kDcn32, kDcn321, kDcn35, kDcn351, kDcn36, kDcn42, kDcn42B };
// From the family the display core is told and the external revision, as the display core picks it (not from the discovery version).
DcnModel dcn_model(uint8_t display_family, uint8_t external_rev);
const char* dcn_model_name(DcnModel model);

// --- 1.1 / 4 / 6 / 15.1 NBIO models ------------------------------------------------------------------------------------------------------
enum class NbioModel : uint8_t {
  kUnknown,
  kNbio43,     // 4.3.x, discrete
  kNbio77,     // 7.7.x, Phoenix
  kNbio711,    // 7.11.0 to 7.11.3
  kNbif631,    // 7.11.4: the NBIF 6.3.1 model with NBIF 4.10 register indices
  kNbio7115,   // 7.11.5
};
NbioModel nbio_model(IpVersion nbio);
const char* nbio_model_name(NbioModel model);

// Where the silicon revision strap is: NBIO segment 2 and the dword index there, with the header's name for the register.
struct StrapLocation {
  uint8_t segment;
  uint32_t index;
  const char* name;
};
[[nodiscard]] bool strap_location(NbioModel model, StrapLocation* out);
// RCC_DEV0_EPF0_STRAP0's fields (4): device id [15:0], major [19:16], minor [23:20], silicon revision [27:24].
struct Strap0 {
  uint16_t device_id;
  uint8_t major, minor, silicon_revision;
};
constexpr Strap0 decode_strap0(uint32_t value) {
  return Strap0{static_cast<uint16_t>(value & 0xFFFF), static_cast<uint8_t>((value >> 16) & 0xF), static_cast<uint8_t>((value >> 20) & 0xF),
                static_cast<uint8_t>((value >> 24) & 0xF)};
}

// The index/data pair for registers beyond the BAR (6), and the S2A doorbell routing model (15.1), per NBIO model.
enum class IndirectPair : uint8_t { kRsmuPf0, kPcieIndex2Bx0, kPcieIndex2Bx1, kPcieIndexBx0, kRsmuPf1 };
IndirectPair indirect_pair(NbioModel model);
const char* indirect_pair_name(IndirectPair pair);
// S2A routing (NBIO 4.3, 7.11.4, 7.11.5) writes the CP entries; the GDC0 range model (7.7, 7.11.0-3) has no CP range register.
bool uses_s2a_routing(NbioModel model);
// The size the IH doorbell range is given: 8 on S2A 4.3 and 7.11.4, 2 on the GDC0 model and on 7.11.5 (14.3 step 5).
uint32_t ih_doorbell_range_size(NbioModel model);

// --- 15.4 reset method -----------------------------------------------------------------------------------------------------------------
enum class ResetMethod : uint8_t { kMode1, kMode2, kBaco };
// The default for an MP1 version; `baco_supported` decides for a version the table does not list (BACO, else mode 1).
ResetMethod default_reset_method(IpVersion mp1, bool baco_supported);

// --- 4.1 doorbell assignment (64-bit indices; the 32-bit slot is index << 1, the BAR byte offset index * 8) -------------------------------
namespace doorbell {
inline constexpr uint32_t kKiq = 0x000;
inline constexpr uint32_t kHiq = 0x001, kDiq = 0x002;
inline constexpr uint32_t kComputeRing0 = 0x003;   // to 0x00A: compute rings 0 to 7
inline constexpr uint32_t kComputeRings = 8;
inline constexpr uint32_t kMesScheduler = 0x00B;
inline constexpr uint32_t kMesKiq = 0x00C;
inline constexpr uint32_t kUserComputeFirst = 0x00D, kUserComputeLast = 0x08A;
inline constexpr uint32_t kGfxRing0 = 0x08B, kGfxRing1 = 0x08C;
inline constexpr uint32_t kUserGfxFirst = 0x08D, kUserGfxLast = 0x0FF;
inline constexpr uint32_t kSdma0 = 0x100, kSdmaPerEngine = 10;   // 0x100 to 0x109, 0x10A to 0x113
inline constexpr uint32_t kFirstNonCp = 0x100;
inline constexpr uint32_t kSdmaSlotsPerEngine = 20;
inline constexpr uint32_t kIhRing0 = 0x178, kIhRing1 = 0x179, kIhRetryCam = 0x17A;
inline constexpr uint32_t kVcnFirst = 0x188, kVcnLast = 0x18F;
inline constexpr uint32_t kVpe = 0x190, kLastAssigned = 0x190;

constexpr uint32_t slot(uint32_t index) { return index << 1; }
constexpr uint64_t bar_byte(uint32_t index) { return uint64_t{index} * 8; }
constexpr uint32_t sdma_engine(uint32_t instance) { return kSdma0 + kSdmaPerEngine * instance; }
// CP_RB_DOORBELL_RANGE_LOWER/UPPER and CP_MEC_DOORBELL_RANGE_LOWER/UPPER (7.3 step 14.3): (index x 2) << 2.
constexpr uint32_t cp_range_value(uint32_t index) { return slot(index) << 2; }
}  // namespace doorbell

}  // namespace hardware::amd_navi3x
