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

// The IP discovery binary (docs/Hardware/AMD/AmdgpuCore.md 7.2, structures in AmdgpuCore.IpBlocks.md): validation, the walk of every die and
// IP entry into the per-IP base-address map (5.1), the harvest rules, and the GC, VCN, MALL, NPS and reserved-memory tables. The fixed tables
// of the chips without a usable discovery table (Vega 10/12/20, Raven, Arcturus, Aldebaran, Cyan Skillfish) fill the same map.
//
// The binary is untrusted input (it comes from VRAM or a firmware file): every read is bounds-checked against the view, a failed check rejects
// the whole binary as the reference driver does, and nothing is allocated. The result is a plain value (about 8 KiB): keep it as a member.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kDiscoveryBinarySignature = 0x28211407;
inline constexpr uint32_t kDiscoveryTableSignature = 0x53445049;   // "IPDS"
inline constexpr uint32_t kGcTableId = 0x4347;
inline constexpr uint32_t kHarvestTableSignature = 0x56524148;
inline constexpr uint32_t kVcnInfoTableId = 0x004E4356;
inline constexpr uint32_t kMallInfoTableId = 0x4C4C414D;
inline constexpr uint32_t kNpsInfoTableId = 0x0053504E;
inline constexpr uint32_t kMemReservedSignature = 0x0049524D;
inline constexpr uint32_t kMemReservedVersion = 1;
inline constexpr uint32_t kHarvestTableBytes = 136;
// Where the binary normally lies and how much of it is read (7.2 "Locating it", step 3).
inline constexpr uint64_t kDiscoveryTailBytes = 0x10000;
inline constexpr uint32_t kDiscoveryDefaultBytes = 10 * 1024;
inline constexpr uint32_t kDiscoveryVfMaxBytes = 16 * 1024;

enum class DiscoveryTableIndex : uint8_t { kIpDiscovery = 0, kGc = 1, kHarvest = 2, kVcn = 3, kMall = 4, kNps = 5, kMemReserved = 6 };
inline constexpr uint32_t kDiscoveryTableCount = 7;

enum class DiscoveryError : uint8_t {
  kNone,
  kTruncated,            // the binary (or a table, or an entry) runs past the end of the bytes given
  kBadSignature,         // binary_header.binary_signature
  kBadChecksum,          // binary_checksum
  kBadTableSignature,    // a table's own signature or ID
  kBadTableChecksum,     // a table's byte sum against its table_info entry
  kBadLayout,            // a count or offset that cannot be right (more than 16 dies, a table header shorter than its structure, ...)
  kNoIpTable,            // the IP_DISCOVERY table is absent
};
const char* discovery_error_name(DiscoveryError error);

// Per-entry VCN capability (bits 7:6 of the revision byte of a hw_id 12 entry, 7.2 "Walking it" step 5).
enum class VcnCapability : uint8_t { kNormal = 0, kDecodeDisabled = 1, kEncodeDisabled = 2, kReserved = 3 };

inline constexpr uint32_t kMaxSegments = 8;      // base addresses kept per entry (the fixed tables have at most 6)
inline constexpr uint32_t kMaxInstances = 16;    // the driver's per-IP instance limit
inline constexpr uint32_t kMaxDiscoveryEntries = 160;

struct IpEntry {
  uint16_t hw_id = 0;
  uint8_t die = 0;
  uint8_t instance = 0;
  IpVersion version;
  uint8_t harvest = 0;               // the per-entry harvest nibble (header version up to 2; 0 otherwise)
  uint8_t fixed_slot = 0;            // an entry of a fixed table: its driver slot + 1 (hw_id is then 0); 0 in a discovery table
  VcnCapability vcn = VcnCapability::kNormal;
  uint8_t base_count = 0;            // bases stored (at most kMaxSegments)
  uint8_t bases_listed = 0;          // bases the entry listed
  uint32_t base[kMaxSegments] = {};  // segment bases in 32-bit words
};

// The GC table (7.2 "Other tables").
struct GcInfo {
  bool present = false;
  uint16_t version_major = 0, version_minor = 0;
  uint32_t num_se = 0;
  uint32_t num_sa_per_se = 0;        // shader arrays per engine (v2: gc_num_sh_per_se)
  uint32_t max_cu_per_sa = 0;        // the per-version formula of 7.2
  uint32_t num_rb_per_se = 0;
  uint32_t num_gl2c = 0;             // v2: gc_num_tccs
  uint32_t num_gprs = 0;
  uint32_t wave_size = 0;
  uint32_t max_waves_per_simd = 0;
  uint32_t max_scratch_slots_per_cu = 0;
  uint32_t lds_size = 0;
};

struct VcnInfo {
  bool present = false;
  uint32_t instances = 0;
  struct Instance {
    uint32_t number = 0;
    uint32_t fuse = 0;   // bit 0 AV1, 1 VP9, 2 HEVC, 3 H.264 disabled
  } instance[4];
};
inline constexpr uint32_t kVcnFuseAv1Disabled = 1u << 0, kVcnFuseVp9Disabled = 1u << 1, kVcnFuseHevcDisabled = 1u << 2,
                          kVcnFuseH264Disabled = 1u << 3;

// The tables checked only "when used" (MALL, NPS, reserved memory): their state is kept so that a user can refuse a bad one.
enum class OptionalTableState : uint8_t { kAbsent, kValid, kBadId, kBadChecksum, kTruncated, kBadLayout };

struct MallInfo {
  OptionalTableState state = OptionalTableState::kAbsent;
  uint16_t version_major = 0;
  uint32_t size_per_channel_kib = 0;   // v1 mall_size_per_m, v2 mall_size_per_umc
  uint32_t channels_present = 0;       // v1 m_s_present (0 on v2)
  uint32_t half_use = 0;               // v1 m_half_use
};

struct NpsInfo {
  OptionalTableState state = OptionalTableState::kAbsent;
  uint32_t nps_type = 0;
  uint32_t count = 0;
  struct Range {
    uint64_t base = 0, limit = 0;
  } range[12];
};

enum class ReservedRegionId : uint32_t {
  kNone = 0, kPreOsDisplay = 1, kMasterDieFirmware = 2, kDccMetadata = 3, kVmPageFault = 4, kPstateAperture1 = 5, kPstateAperture2 = 6,
  kPstateMirror = 7, kTrainingData = 8, kSpecialPurpose = 9,
};
struct ReservedMemory {
  OptionalTableState state = OptionalTableState::kAbsent;
  uint32_t count = 0;
  struct Region {
    uint32_t id = 0;
    uint64_t size = 0, start = 0;
  } region[16];
};

// Harvested (fused-off) instances, per kind, as instance bit masks.
struct HarvestState {
  uint16_t vcn = 0, dmu = 0, umc = 0, gc = 0, sdma0 = 0, mmhub = 0, lsdma = 0, isp = 0;
  bool vcn_jpeg_disabled = false;   // every VCN instance harvested: neither VCN nor JPEG is brought up
};

struct DiscoveryTable {
  bool valid = false;
  uint16_t version_major = 0, version_minor = 0;   // of the binary header
  uint16_t binary_size = 0;
  uint16_t ip_header_version = 0;                  // of the IP discovery table
  bool base_addr_64 = false;
  uint16_t dies = 0;
  uint32_t entry_count = 0;
  uint32_t skipped_entries = 0;                    // instance >= 16, unknown hw_id, or past kMaxDiscoveryEntries
  IpEntry entries[kMaxDiscoveryEntries];
  uint32_t harvest_count = 0;                      // harvest-table entries (hw_id, instance), up to 32
  struct HarvestEntry {
    uint16_t hw_id = 0;
    uint8_t instance = 0;
  } harvest_list[32];
  bool harvest_table_present = false;
  GcInfo gc;
  VcnInfo vcn;
  MallInfo mall;
  NpsInfo nps;
  ReservedMemory reserved;

  // The entry of a hardware ID and instance (the first die that lists it), or nullptr.
  const IpEntry* find(uint16_t hw_id, uint8_t instance = 0) const;
  // The same for a driver IP slot (its hardware ID, kIpHardwareId).
  const IpEntry* find(Ip ip, uint8_t instance = 0) const;
  uint32_t instance_count(uint16_t hw_id) const;
};

// 16-bit wrapping sum of the bytes (the discovery checksum).
uint16_t discovery_checksum(ConstByteView bytes);

// Validates and walks a whole binary (7.2 "Validating it" and "Walking it"). On any error `out.valid` is false and the error is returned;
// `out` is fully reset first either way.
[[nodiscard]] DiscoveryError parse_discovery(ConstByteView binary, DiscoveryTable& out);

// The harvest rules of 7.2 for a parsed table: the per-entry nibble on old GC parts (only the listed device/revision pairs), otherwise
// the harvest table; the VCN 3.0.1 quirk; and whether VCN and JPEG remain.
HarvestState discovery_harvest(const DiscoveryTable& table, const PciIdentity& identity);

// The fixed table for a chip without a usable discovery table, or nullptr when the chip uses discovery (or is pre-SOC15). Raven picks its
// Raven2 row by PCI revision; Cyan Skillfish 2 uses discovery.
const FixedChip* fixed_chip_for(Chip chip, const PciIdentity& identity);
// Fills `out` from a fixed table: one entry per slot and instance with the version and the base addresses of the chip, marked with its slot
// (fixed_slot) and found through find(Ip). Never fails for a table of kFixedChips.
void fill_fixed_table(const FixedChip& chip, DiscoveryTable& out);

// The firmware file that may replace the binary (7.2 "A firmware-file override"): "amdgpu/<chip>_ip_discovery.bin" for the chips that
// have one, or nullptr. The forced override "amdgpu/ip_discovery.bin" is kForcedDiscoveryFile.
inline constexpr const char* kForcedDiscoveryFile = "amdgpu/ip_discovery.bin";
const char* discovery_override_file(Chip chip, const PciIdentity& identity);

// Address of the register slot of an IP (5.1): 4 * (base[ip][instance][segment] + offset), or false if the IP, instance or segment is not
// in the table.
[[nodiscard]] bool soc15_register_address(const DiscoveryTable& table, Ip ip, uint8_t instance, uint8_t segment, uint32_t offset,
                                          uint64_t* byte_address);

}  // namespace hardware::amd_core
