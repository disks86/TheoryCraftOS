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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Discovery.hpp"

namespace hardware::amd_gfx9 {
namespace {

using amd_core::Ip;

// Vega.md 4.2, the Renoir / Green Sardine table (renoir_ip_offset.h), for the blocks named in the header.
constexpr ExpectedBlock kRenoirBlocks[] = {
    {Ip::kGc, 0, 3, {0x2000, 0xA000, 0x02402C00}},
    {Ip::kSdma0, 0, 2, {0x1260, 0x0240A800}},
    {Ip::kMmhub, 0, 2, {0x1A000, 0x02408800}},
    {Ip::kAthub, 0, 2, {0x0C20, 0x02408C00}},
    {Ip::kHdp, 0, 2, {0x0F20, 0x0240A400}},
    {Ip::kOsssys, 0, 2, {0x10A0, 0x0240A000}},
    {Ip::kNbio, 0, 5, {0x0000, 0x0014, 0x0D20, 0x10400, 0x0241B000}},
    {Ip::kMp0, 0, 5, {0x16000, 0x0243FC00, 0xDC0000, 0xE00000, 0xE40000}},
    {Ip::kMp1, 0, 5, {0x16000, 0x02400400, 0xE80000, 0xEC0000, 0xF00000}},
    {Ip::kSmuio, 0, 4, {0x16800, 0x16A00, 0x02401000, 0x00440000}},
    {Ip::kThm, 0, 2, {0x16600, 0x02400C00}},
    {Ip::kClk, 0, 4, {0x16C00, 0x16E00, 0x17000, 0x17E00}},
    {Ip::kDf, 0, 2, {0x7000, 0x0240B800}},
    {Ip::kUmc, 0, 2, {0x14000, 0x02425800}},
    {Ip::kUmc, 1, 2, {0x54000, 0x02425C00}},
    {Ip::kUvd, 0, 3, {0x7800, 0x7E00, 0x02403000}},
    {Ip::kDce, 0, 5, {0x0012, 0x00C0, 0x34C0, 0x9000, 0x02403C00}},
    {Ip::kIsp, 0, 2, {0x18000, 0x0240B000}},
};

constexpr bool renoir_family(Chip chip) { return chip == Chip::kRenoir || chip == Chip::kGreenSardine; }

DiscoveryCheck refuse(DiscoveryCheck check, DiscoveryCheckError error, Ip ip, uint8_t instance, uint8_t segment, uint32_t expected,
                      uint32_t found) {
  check.error = error;
  check.ip = ip;
  check.instance = instance;
  check.segment = segment;
  check.expected = expected;
  check.found = found;
  return check;
}

// The version of an entry without variant and sub-revision (the form of the 1.3 table).
uint32_t entry_version(const amd_core::IpEntry& entry) { return entry.version.base(); }

}  // namespace

ArrayView<const ExpectedBlock> renoir_expected_blocks() {
  return ArrayView<const ExpectedBlock>(kRenoirBlocks, sizeof(kRenoirBlocks) / sizeof(kRenoirBlocks[0]));
}

const char* discovery_check_error_name(DiscoveryCheckError error) {
  switch (error) {
    case DiscoveryCheckError::kNone: return "ok";
    case DiscoveryCheckError::kNotDiscoveryChip: return "not a discovery chip";
    case DiscoveryCheckError::kInvalidTable: return "invalid table";
    case DiscoveryCheckError::kMissingBlock: return "block missing";
    case DiscoveryCheckError::kTooFewSegments: return "too few segments";
    case DiscoveryCheckError::kBaseMismatch: return "base differs";
    case DiscoveryCheckError::kWrongGc: return "not GC 9.3.0";
  }
  return "?";
}

DiscoveryCheck check_discovery(const amd_core::DiscoveryTable& table, Chip chip) {
  DiscoveryCheck check;
  if (!renoir_family(chip)) [[unlikely]] return refuse(check, DiscoveryCheckError::kNotDiscoveryChip, Ip::kGc, 0, 0, 0, 0);
  if (!table.valid) [[unlikely]] return refuse(check, DiscoveryCheckError::kInvalidTable, Ip::kGc, 0, 0, 0, 0);

  for (const ExpectedBlock& block : kRenoirBlocks) {
    const amd_core::IpEntry* entry = table.find(block.ip, block.instance);
    if (!entry) [[unlikely]] return refuse(check, DiscoveryCheckError::kMissingBlock, block.ip, block.instance, 0, 0, 0);
    if (entry->base_count < block.segment_count) [[unlikely]] {
      return refuse(check, DiscoveryCheckError::kTooFewSegments, block.ip, block.instance, entry->base_count, block.segment_count,
                    entry->base_count);
    }
    for (uint8_t s = 0; s < block.segment_count; ++s) {
      if (entry->base[s] != block.segment[s]) [[unlikely]] {
        return refuse(check, DiscoveryCheckError::kBaseMismatch, block.ip, block.instance, s, block.segment[s], entry->base[s]);
      }
    }
  }

  const IpVersions& want = chip_info(chip).ip;
  const amd_core::IpEntry* gc = table.find(Ip::kGc, 0);
  if (entry_version(*gc) != want.gc) [[unlikely]] {
    return refuse(check, DiscoveryCheckError::kWrongGc, Ip::kGc, 0, 0, want.gc, entry_version(*gc));
  }

  struct VersionCheck {
    CheckedVersion bit;
    Ip ip;
    uint32_t expected;
  };
  const VersionCheck versions[] = {
      {CheckedVersion::kSdma, Ip::kSdma0, want.sdma},   {CheckedVersion::kMmhub, Ip::kMmhub, want.mmhub},
      {CheckedVersion::kAthub, Ip::kAthub, want.athub}, {CheckedVersion::kOsssys, Ip::kOsssys, want.osssys},
      {CheckedVersion::kHdp, Ip::kHdp, want.hdp},       {CheckedVersion::kNbio, Ip::kNbio, want.nbio},
      {CheckedVersion::kMp0, Ip::kMp0, want.mp0},       {CheckedVersion::kMp1, Ip::kMp1, want.mp1},
  };
  for (const VersionCheck& v : versions) {
    const amd_core::IpEntry* entry = table.find(v.ip, 0);
    // Every block of the list is present (checked above); a version of 0 in 1.3 means "from discovery" and is not compared.
    check.version_mismatches |= (v.expected != 0 && entry && entry_version(*entry) != v.expected) ? version_bit(v.bit) : 0u;
  }
  check.sdma_instances = table.instance_count(amd_core::hwid::kSdma0);
  return check;
}

}  // namespace hardware::amd_gfx9
