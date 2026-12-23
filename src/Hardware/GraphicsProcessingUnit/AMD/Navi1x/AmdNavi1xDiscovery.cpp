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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

namespace hardware::amd_navi1x {
namespace {

using amd_core::Ip;

// 5.1 for VCN (the fixed layout only: the unit addresses no VCN register itself).
constexpr uint32_t kVcnBases[] = {0x7800, 0x7E00};

// One row per block: where amd_core files it, the 1.3 column, the bases the generated registers were computed from, the segments they
// use (checked against a table), how many bases 5.1 lists (the fixed layout), and whether the unit cannot run without it.
struct Rule {
  Block block;
  Ip ip;
  IpVersion ChipInfo::*version;
  const uint32_t* bases;
  uint32_t used_segments;
  uint8_t fixed_count;
  bool required;
};
constexpr Rule kRules[] = {
    {Block::kGc, Ip::kGc, &ChipInfo::gc, reg::gc::kSegmentBases, reg::gc::kUsedSegments, 2, true},
    {Block::kSdma0, Ip::kSdma0, &ChipInfo::sdma, reg::gc::kSegmentBases, reg::gc::kUsedSegments, 2, true},
    {Block::kSdma1, Ip::kSdma1, &ChipInfo::sdma, reg::gc::kSegmentBases, reg::gc::kUsedSegments, 2, true},
    {Block::kMmhub, Ip::kMmhub, &ChipInfo::mmhub, reg::mmhub::kSegmentBases, reg::mmhub::kUsedSegments, 1, true},
    {Block::kAthub, Ip::kAthub, &ChipInfo::athub, reg::athub::kSegmentBases, reg::athub::kUsedSegments, 1, true},
    {Block::kOsssys, Ip::kOsssys, &ChipInfo::osssys, reg::osssys::kSegmentBases, reg::osssys::kUsedSegments, 1, true},
    {Block::kHdp, Ip::kHdp, &ChipInfo::hdp, reg::hdp::kSegmentBases, reg::hdp::kUsedSegments, 1, true},
    {Block::kNbio, Ip::kNbio, &ChipInfo::nbio, reg::nbio::kSegmentBases, reg::nbio::kUsedSegments, 4, true},
    {Block::kMp0, Ip::kMp0, &ChipInfo::mp, reg::mp::kSegmentBases, reg::mp::kUsedSegments, 1, true},
    {Block::kMp1, Ip::kMp1, &ChipInfo::mp, reg::mp::kSegmentBases, reg::mp::kUsedSegments, 1, true},
    {Block::kThm, Ip::kThm, &ChipInfo::thm, reg::thm::kSegmentBases, reg::thm::kUsedSegments, 1, true},
    {Block::kSmuio, Ip::kSmuio, &ChipInfo::smuio, reg::smuio::kSegmentBases, reg::smuio::kUsedSegments, 2, true},
    // VCN and DCN belong to the VideoCodecs and DisplayCore units: recorded, not base-checked, and optional (harvest, the fixed table).
    {Block::kVcn, Ip::kVcn, &ChipInfo::vcn, kVcnBases, 0, 2, false},
    {Block::kDcn, Ip::kDce, &ChipInfo::dcn, nullptr, 0, 0, false},
};
static_assert(sizeof(kRules) / sizeof(kRules[0]) == kBlockCount);

constexpr uint32_t bit(Block b) { return 1u << static_cast<uint32_t>(b); }

// GC must be the chip's own version (the GC version is what tells the chips apart); Cyan Skillfish also comes as 10.1.4 (1.3). Every other
// block must have 1.3's major and minor.
bool version_accepted(const ChipInfo& chip, Block block, IpVersion expected, IpVersion found) {
  if (found.major != expected.major || found.minor != expected.minor) [[unlikely]] return false;
  if (block != Block::kGc) return true;
  if (found.revision == expected.revision) return true;
  return chip.chip == Chip::kCyanSkillfish && found.revision == 4;
}

amd_core::Chip core_chip(Chip chip) {
  switch (chip) {
    case Chip::kNavi10: return amd_core::Chip::kNavi10;
    case Chip::kNavi14: return amd_core::Chip::kNavi14;
    case Chip::kNavi12: return amd_core::Chip::kNavi12;
    case Chip::kCyanSkillfish: return amd_core::Chip::kCyanSkillfish;
  }
  return amd_core::Chip::kUnknown;
}

DiscoveryReport failure(DiscoveryStatus status, Block block, uint8_t segment, uint32_t expected, uint32_t found) {
  DiscoveryReport report;
  report.status = status;
  report.block = block;
  report.segment = segment;
  report.expected = expected;
  report.found = found;
  return report;
}

}  // namespace

const char* discovery_status_name(DiscoveryStatus status) {
  switch (status) {
    case DiscoveryStatus::kOk: return "ok";
    case DiscoveryStatus::kLoadFailed: return "IP discovery table not read";
    case DiscoveryStatus::kBlockMissing: return "IP block missing from the discovery table";
    case DiscoveryStatus::kVersionMismatch: return "IP version not a Navi 1x one";
    case DiscoveryStatus::kBaseMismatch: return "segment base differs from Navi1x.md 5.1";
    case DiscoveryStatus::kNotNavi1x: return "not a Navi 1x device";
  }
  return "unknown";
}

bool IpLayout::segment_base(Block b, uint8_t segment, uint32_t* out) const {
  const BlockLayout& layout = (*this)[b];
  if (!layout.present || segment >= layout.base_count) [[unlikely]] return false;
  *out = layout.base[segment];
  return true;
}

void fixed_layout(const ChipInfo& chip, IpLayout* out) {
  *out = IpLayout{};
  out->source = LayoutSource::kFixed;
  for (const Rule& rule : kRules) {
    if (rule.block == Block::kDcn) continue;   // 1.3: the fixed table of Cyan Skillfish non-"2" lists no display block
    BlockLayout& block = (*out)[rule.block];
    block.present = true;
    block.version = chip.*(rule.version);
    block.base_count = rule.fixed_count;
    for (uint32_t s = 0; s < rule.fixed_count; ++s) block.base[s] = rule.bases[s];
  }
}

DiscoveryReport check_discovery_table(const ChipInfo& chip, const amd_core::DiscoveryTable& table, const amd_core::PciIdentity& identity,
                                      IpLayout* out) {
  *out = IpLayout{};
  if (!table.valid) [[unlikely]] return failure(DiscoveryStatus::kLoadFailed, Block::kCount, 0, 0, 0);
  IpLayout layout;
  layout.source = LayoutSource::kDiscoveryTable;
  for (const Rule& rule : kRules) {
    const uint8_t instance = 0;   // SDMA1 has its own hardware ID (amd_core slot kSdma1), so every block is instance 0
    const amd_core::IpEntry* entry = table.find(rule.ip, instance);
    if (entry == nullptr) {
      if (rule.required) [[unlikely]] return failure(DiscoveryStatus::kBlockMissing, rule.block, 0, 0, 0);
      continue;
    }
    const IpVersion expected = chip.*(rule.version);
    if (!version_accepted(chip, rule.block, expected, entry->version)) [[unlikely]] {
      return failure(DiscoveryStatus::kVersionMismatch, rule.block, 0, expected.base(), entry->version.base());
    }
    if (rule.block != Block::kGc && entry->version.revision != expected.revision) layout.revision_differs |= bit(rule.block);
    for (uint32_t used = rule.used_segments; used != 0; used &= used - 1) {
      const uint32_t s = static_cast<uint32_t>(__builtin_ctz(used));
      const uint32_t found = s < entry->base_count ? entry->base[s] : 0;
      if (s >= entry->base_count || found != rule.bases[s]) [[unlikely]] {
        return failure(DiscoveryStatus::kBaseMismatch, rule.block, static_cast<uint8_t>(s), rule.bases[s], found);
      }
    }
    BlockLayout& block = layout[rule.block];
    block.present = true;
    block.version = entry->version;
    block.base_count = entry->base_count < kLayoutSegments ? entry->base_count : static_cast<uint8_t>(kLayoutSegments);
    for (uint32_t s = 0; s < block.base_count; ++s) block.base[s] = entry->base[s];
  }
  layout.gc_info = table.gc;
  layout.harvest = amd_core::discovery_harvest(table, identity);
  *out = layout;
  return DiscoveryReport{};
}

DiscoveryReport discover(amd_core::AmdCoreMmio& mmio, const DiscoverInputs& inputs, ByteBuffer& binary, amd_core::DiscoveryTable& table,
                         IpLayout* out) {
  *out = IpLayout{};
  const ChipInfo* chip = inputs.identity.vendor == 0x1002 ? chip_for_device(inputs.identity.device) : nullptr;
  if (chip == nullptr) [[unlikely]] return failure(DiscoveryStatus::kNotNavi1x, Block::kCount, 0, 0, 0);
  if (!has_discovery_table(inputs.identity.device)) {
    // 7.1 step 1: no table on Cyan Skillfish non-"2"; the device is not touched and `binary` and `table` are left as they are.
    fixed_layout(*chip, out);
    return DiscoveryReport{};
  }
  amd_core::DiscoveryLoadInputs load;
  load.chip = core_chip(chip->chip);
  load.identity = inputs.identity;
  load.forced_override = inputs.forced_override;
  load.firmware = inputs.firmware;
  load.locate.bare_metal = !inputs.virtual_function;
  load.locate.virtual_function = inputs.virtual_function;
  load.locate.aperture = inputs.aperture;
  const amd_core::DiscoveryLoadResult loaded = amd_core::load_discovery(mmio, load, binary, table);
  if (loaded.error != amd_core::DiscoveryLoadError::kNone) [[unlikely]] {
    DiscoveryReport report = failure(DiscoveryStatus::kLoadFailed, Block::kCount, 0, 0, 0);
    report.load = loaded;
    return report;
  }
  DiscoveryReport report = check_discovery_table(*chip, table, inputs.identity, out);
  report.load = loaded;
  return report;
}

}  // namespace hardware::amd_navi1x
