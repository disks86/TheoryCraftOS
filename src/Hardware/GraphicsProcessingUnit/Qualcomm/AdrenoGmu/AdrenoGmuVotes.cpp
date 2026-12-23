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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_gmu {
namespace {

constexpr uint32_t kDependencyLevelZero = 0xffffffffu;
constexpr uint32_t kGbxShift = 20, kGbxMask = 0x3fu << kGbxShift;
constexpr uint32_t kCnocOff = 0x40000000u, kCnocOn = 0x60000001u;

}  // namespace

const char* vote_status_name(VoteStatus status) {
  switch (status) {
    case VoteStatus::Ok: return "ok";
    case VoteStatus::NoResource: return "resource missing from cmd-db";
    case VoteStatus::BadAuxData: return "bad cmd-db auxiliary data";
    case VoteStatus::LevelTooHigh: return "operating point above the rail's highest corner";
    case VoteStatus::NoLevels: return "empty frequency table";
    case VoteStatus::TooManyLevels: return "more levels than the HFI message holds";
  }
  return "unknown";
}

bool build_frequency_table(ArrayView<const OperatingPoint> points, uint32_t hw_mask, uint32_t capacity, FrequencyTable* out) {
  *out = FrequencyTable{};
  if (capacity == 0 || capacity > FrequencyTable::kMaxEntries) [[unlikely]] return false;
  out->entry[0] = OperatingPoint{};
  out->count = 1;
  // Insertion into the sorted table, one allowed point at a time; the table never holds more than `capacity` entries, and a point above the
  // highest kept one when the table is full is left out (the ascending walk of section 7.1 stops at the limit).
  for (const OperatingPoint& point : points) {
    if (point.hz == 0) continue;
    if (hw_mask != 0 && point.supported_hw != 0 && (point.supported_hw & hw_mask) == 0) continue;
    uint32_t at = 1;
    while (at < out->count && out->entry[at].hz < point.hz) ++at;
    if (at < out->count && out->entry[at].hz == point.hz) continue;   // a duplicate frequency
    if (out->count == capacity) {
      out->truncated = true;
      if (at == out->count) continue;   // higher than every kept point: dropped
      --out->count;                     // the highest kept point makes room
    }
    for (uint32_t i = out->count; i > at; --i) out->entry[i] = out->entry[i - 1];
    out->entry[at] = point;
    ++out->count;
  }
  return true;
}

uint32_t BandwidthLevels::max_kbps() const {
  uint32_t best = 0;
  for (uint32_t i = 0; i < count; ++i) best = kbps[i] > best ? kbps[i] : best;
  return best;
}

uint32_t BandwidthLevels::index_of(uint32_t value) const {
  for (uint32_t i = 0; i < count; ++i)
    if (kbps[i] == value) return i;
  return count ? count - 1 : 0;
}

void build_bandwidth_levels(const FrequencyTable& gpu, BandwidthLevels* out) {
  *out = BandwidthLevels{};
  out->count = gpu.count < kMaxBandwidthLevels ? gpu.count : kMaxBandwidthLevels;
  for (uint32_t i = 1; i < out->count; ++i) out->kbps[i] = gpu.entry[i].peak_kbps;
}

bool gmu_scales_bandwidth(const ChipInfo& chip, const BandwidthLevels& levels) { return chip.bcms.count != 0 && levels.count > 1; }

VoteStatus parse_rail_levels(ConstByteView aux, RailLevels* out) {
  *out = RailLevels{};
  if (aux.size() % 2 != 0) [[unlikely]] return VoteStatus::BadAuxData;
  ByteReader reader(aux);
  uint32_t count = 0, last_nonzero = 0;
  uint16_t levels[RailLevels::kMaxLevels] = {};
  while (!reader.at_end()) {
    const uint16_t level = reader.le16();
    if (count == RailLevels::kMaxLevels) {
      if (level != 0) [[unlikely]] return VoteStatus::BadAuxData;   // more corners than any rail has: not a corner list
      continue;
    }
    levels[count++] = level;
    if (level != 0) last_nonzero = count;
  }
  if (!reader.ok() || last_nonzero == 0) [[unlikely]] return VoteStatus::BadAuxData;
  for (uint32_t i = 0; i < last_nonzero; ++i) out->level[i] = levels[i];
  out->count = last_nonzero;
  return VoteStatus::Ok;
}

VoteStatus read_rail(IAdrenoGmuCommandDb& db, StringView name, RailLevels* out) {
  ConstByteView aux;
  if (!db.aux_data(name, &aux)) {   // (gmxc.lvl and gbx.lvl are optional: the caller decides)
    *out = RailLevels{};
    return VoteStatus::NoResource;
  }
  return parse_rail_levels(aux, out);
}

int32_t first_corner_at_least(const RailLevels& rail, uint32_t corner) {
  for (uint32_t i = 0; i < rail.count; ++i)
    if (rail.level[i] >= corner) return static_cast<int32_t>(i);
  return -1;
}

VoteStatus arc_vote(uint32_t level, const RailLevels& primary, const RailLevels& secondary, uint32_t* vote) {
  *vote = 0;
  const int32_t p = first_corner_at_least(primary, level);
  if (p < 0) [[unlikely]] return VoteStatus::LevelTooHigh;
  if (secondary.count == 0) [[unlikely]] return VoteStatus::BadAuxData;
  int32_t s = first_corner_at_least(secondary, primary.level[p]);
  if (s < 0) s = static_cast<int32_t>(secondary.count) - 1;
  *vote = (uint32_t{primary.level[p]} << 16) | (static_cast<uint32_t>(s) << 8) | static_cast<uint32_t>(p);
  return VoteStatus::Ok;
}

namespace {

VoteStatus votes_for(const FrequencyTable& table, const RailLevels& primary, const RailLevels& secondary, ArrayView<uint32_t> votes) {
  if (table.count == 0) [[unlikely]] return VoteStatus::NoLevels;
  if (votes.size() < table.count) [[unlikely]] return VoteStatus::TooManyLevels;
  for (uint32_t i = 0; i < table.count; ++i) {
    const VoteStatus status = arc_vote(table.entry[i].level, primary, secondary, &votes[i]);
    if (status != VoteStatus::Ok) [[unlikely]] return status;
  }
  return VoteStatus::Ok;
}

}  // namespace

VoteStatus build_gx_votes(IAdrenoGmuCommandDb& db, const FrequencyTable& gpu, ArrayView<uint32_t> votes) {
  RailLevels gfx, secondary;
  VoteStatus status = read_rail(db, "gfx.lvl", &gfx);
  if (status != VoteStatus::Ok) [[unlikely]] return status;
  status = read_rail(db, "gmxc.lvl", &secondary);
  if (status == VoteStatus::NoResource) status = read_rail(db, "mx.lvl", &secondary);
  if (status != VoteStatus::Ok) [[unlikely]] return status;
  return votes_for(gpu, gfx, secondary, votes);
}

VoteStatus build_cx_votes(IAdrenoGmuCommandDb& db, const FrequencyTable& gmu, ArrayView<uint32_t> votes) {
  RailLevels cx, mx;
  VoteStatus status = read_rail(db, "cx.lvl", &cx);
  if (status != VoteStatus::Ok) [[unlikely]] return status;
  status = read_rail(db, "mx.lvl", &mx);
  if (status != VoteStatus::Ok) [[unlikely]] return status;
  return votes_for(gmu, cx, mx, votes);
}

VoteStatus build_dependency_votes(IAdrenoGmuCommandDb& db, const FrequencyTable& gpu, ArrayView<uint32_t> votes) {
  if (gpu.count == 0) [[unlikely]] return VoteStatus::NoLevels;
  if (votes.size() < gpu.count) [[unlikely]] return VoteStatus::TooManyLevels;
  RailLevels mx, gfx, gbx;
  VoteStatus status = read_rail(db, "mx.lvl", &mx);
  if (status != VoteStatus::Ok) [[unlikely]] return status;
  status = read_rail(db, "gbx.lvl", &gbx);
  const bool has_gbx = status == VoteStatus::Ok;
  if (!has_gbx && status != VoteStatus::NoResource) [[unlikely]] return status;
  if (has_gbx) {
    status = read_rail(db, "gfx.lvl", &gfx);
    if (status != VoteStatus::Ok) [[unlikely]] return status;
  }
  votes[0] = kDependencyLevelZero;
  for (uint32_t i = 1; i < gpu.count; ++i) {
    const uint32_t level = gpu.entry[i].level;
    int32_t mxi = first_corner_at_least(mx, level);
    if (mxi < 0) mxi = static_cast<int32_t>(mx.count) - 1;
    uint32_t vote = (0x3fffu << 14) | (static_cast<uint32_t>(mxi) << 8) | 0xffu;
    if (has_gbx) {
      const int32_t gi = first_corner_at_least(gfx, level);
      if (gi < 0) [[unlikely]] return VoteStatus::LevelTooHigh;
      int32_t bi = first_corner_at_least(gbx, gfx.level[gi]);
      if (bi < 0) bi = static_cast<int32_t>(gbx.count) - 1;
      // The gbx index replaces bits 25:20 (they are all ones from the 0x3fff above).
      vote = (vote & ~kGbxMask) | ((static_cast<uint32_t>(bi) << kGbxShift) & kGbxMask);
    }
    votes[i] = vote;
  }
  return VoteStatus::Ok;
}

VoteStatus parse_bcm(ConstByteView aux, BcmDescription* out) {
  const uint32_t address = out->address;
  *out = BcmDescription{};
  out->address = address;
  ByteReader reader(aux);
  out->unit = reader.le32();
  out->width = reader.le16();
  out->vcd = reader.u8();
  (void)reader.u8();   // reserved
  if (!reader.ok() || out->unit == 0) [[unlikely]] return VoteStatus::BadAuxData;
  return VoteStatus::Ok;
}

uint32_t bcm_vote(const ChipInfo& chip, ArrayView<const BcmDescription> bcm, uint32_t n, uint32_t kbps) {
  const BcmInfo& info = chip.bcms.bcm[n];
  const bool commit = n + 1 >= chip.bcms.count || bcm[n + 1].vcd != bcm[n].vcd;
  if (kbps == 0) return bcm_command(commit, false, 0, 0);
  if (info.fixed) {
    const bool perfmode = generation(chip) == Generation::A6xx || (chip.bcms.perfmode_threshold != 0 && kbps >= chip.bcms.perfmode_threshold);
    return bcm_command(commit, true, 0, perfmode ? info.perfmode : 0);
  }
  // peak = bw * width / buswidth * 1000 / unit, in that order (integer), clamped to 1..0x3fff. bw < 2^32 and width < 2^16 keep it in 64 bits.
  uint64_t peak = uint64_t{kbps} * bcm[n].width;
  peak = info.bus_width ? peak / info.bus_width : peak;
  peak = peak * 1000 / bcm[n].unit;
  peak = peak < 1 ? 1 : peak > kBcmVoteMax ? kBcmVoteMax : peak;
  const uint32_t y = static_cast<uint32_t>(peak);
  const uint32_t x = generation(chip) == Generation::A6xx ? 0 : y;
  return bcm_command(commit, true, x, y);
}

VoteStatus build_generated_bandwidth_table(IAdrenoGmuCommandDb& db, const ChipInfo& chip, const BandwidthLevels& levels, BandwidthTable* out) {
  *out = BandwidthTable{};
  if (chip.bcms.count == 0 || chip.bcms.count > BandwidthTable::kMaxDdrCommands) [[unlikely]] return VoteStatus::NoResource;
  if (levels.count == 0) [[unlikely]] return VoteStatus::NoLevels;
  if (levels.count > BandwidthTable::kMaxDdrLevels) [[unlikely]] return VoteStatus::TooManyLevels;
  BcmDescription bcm[BandwidthTable::kMaxDdrCommands];
  for (uint32_t n = 0; n < chip.bcms.count; ++n) {
    const StringView name(chip.bcms.bcm[n].name);
    ConstByteView aux;
    bcm[n].address = db.address(name);
    if (bcm[n].address == 0 || !db.aux_data(name, &aux)) [[unlikely]] return VoteStatus::NoResource;
    const VoteStatus status = parse_bcm(aux, &bcm[n]);
    if (status != VoteStatus::Ok) [[unlikely]] return status;
  }
  const ArrayView<const BcmDescription> view(bcm, chip.bcms.count);
  out->levels = levels.count;
  out->ddr_commands = chip.bcms.count;
  for (uint32_t n = 0; n < chip.bcms.count; ++n) out->ddr_address[n] = bcm[n].address;
  for (uint32_t level = 0; level < levels.count; ++level)
    for (uint32_t n = 0; n < chip.bcms.count; ++n) out->ddr_data[level][n] = bcm_vote(chip, view, n, levels.kbps[level]);
  for (uint32_t n = 0; n < chip.bcms.count; ++n) out->ddr_wait |= ((out->ddr_data[0][n] & kBcmCommit) != 0 ? 1u : 0u) << n;
  const uint32_t cn0 = db.address("CN0");
  if (cn0 == 0) [[unlikely]] return VoteStatus::NoResource;
  out->cnoc_commands = 1;
  out->cnoc_wait = 1;
  out->cnoc_address[0] = cn0;
  out->cnoc_data[0][0] = kCnocOff;
  out->cnoc_data[1][0] = kCnocOn;
  return VoteStatus::Ok;
}

VoteStatus build_fixed_bandwidth_table(IAdrenoGmuCommandDb& db, const tables::FixedBandwidthTable& fixed, BandwidthTable* out) {
  *out = BandwidthTable{};
  if (fixed.levels == 0) [[unlikely]] return VoteStatus::NoLevels;
  if (fixed.levels > BandwidthTable::kMaxDdrLevels || fixed.ddr_commands > BandwidthTable::kMaxDdrCommands ||
      fixed.cnoc_commands > BandwidthTable::kMaxCnocCommands) [[unlikely]] {
    return VoteStatus::TooManyLevels;
  }
  const auto resolve = [&db](const tables::RpmhAddress& address, uint32_t* value) {
    *value = address.command_db_name ? db.address(address.command_db_name) : address.address;
    return *value != 0;
  };
  out->levels = fixed.levels;
  out->ddr_commands = fixed.ddr_commands;
  out->ddr_wait = fixed.ddr_wait;
  out->cnoc_commands = fixed.cnoc_commands;
  out->cnoc_wait = fixed.cnoc_wait;
  for (uint32_t n = 0; n < fixed.ddr_commands; ++n)
    if (!resolve(fixed.ddr_address[n], &out->ddr_address[n])) [[unlikely]] return VoteStatus::NoResource;
  for (uint32_t n = 0; n < fixed.cnoc_commands; ++n)
    if (!resolve(fixed.cnoc_address[n], &out->cnoc_address[n])) [[unlikely]] return VoteStatus::NoResource;
  for (uint32_t level = 0; level < BandwidthTable::kMaxDdrLevels; ++level)
    for (uint32_t n = 0; n < BandwidthTable::kMaxDdrCommands; ++n) out->ddr_data[level][n] = fixed.ddr_data[level][n];
  for (uint32_t level = 0; level < BandwidthTable::kMaxCnocLevels; ++level)
    for (uint32_t n = 0; n < BandwidthTable::kMaxCnocCommands; ++n) out->cnoc_data[level][n] = fixed.cnoc_data[level][n];
  return VoteStatus::Ok;
}

uint32_t bandwidth_vote_word(const ChipInfo& chip, uint32_t index, uint32_t kbps, uint32_t max_kbps) {
  const uint32_t word = index & 0xff;
  if (!is_a750_family(chip) || kbps == 0 || max_kbps == 0) return word;
  uint64_t ab = uint64_t{kbps} * 25 / 100 * 65534 / max_kbps;
  ab = ab < 1 ? 1 : ab > 65534 ? 65534 : ab;
  return word | (1u << 8) | (static_cast<uint32_t>(ab) << 16);
}

}  // namespace hardware::adreno_gmu
