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

// Frequency tables and RPMh votes of the Adreno GMU unit (docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.1 steps 2-3, 10.6, 15.1 and 15.2):
//
// - the GPU, GMU and bandwidth tables built from the operating points the family unit read from the device tree (entry 0 is "off", then every
//   allowed point in ascending order, at most 32 / 6 / 32 entries);
// - ARC votes for the GX and CX rails and the A8xx dependency votes, from the corner lists in the RPMh command database (cmd-db);
// - BCM votes and the generated BW_TABLE for chips whose catalog lists BCMs, and the fixed tables of the other chips with their cmd-db names
//   resolved.
//
// The command database is a table the boot firmware leaves in memory; its in-memory format is not in the hardware document, so the unit reads
// it through IAdrenoGmuCommandDb, which a SoC support unit implements (an open gap of the status file). Everything here is pure computation on
// that interface: no registers, no allocation. No floating point (the AArch64 kernel has none): bandwidth arithmetic is 64-bit integer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_gmu {

// Lookups in the RPMh command database. Resource names are cmd-db's ("gfx.lvl", "mx.lvl", "SH0", "CN0", ...).
class IAdrenoGmuCommandDb {
 public:
  // The auxiliary data of `resource`. False: cmd-db has no such resource. The view must stay valid while the unit uses it (cmd-db is static).
  [[nodiscard]] virtual bool aux_data(StringView resource, ConstByteView* out) = 0;
  // The RPMh address of `resource`; 0: no such resource.
  virtual uint32_t address(StringView resource) = 0;

 protected:
  IAdrenoGmuCommandDb() = default;
  ~IAdrenoGmuCommandDb() = default;
};

enum class VoteStatus : uint8_t {
  Ok,
  NoResource,      // a rail or BCM the chip needs is not in cmd-db
  BadAuxData,      // auxiliary data of the wrong length, an empty corner list, a BCM unit of 0
  LevelTooHigh,    // an operating point asks for a corner above the primary rail's highest
  NoLevels,        // an empty frequency table
  TooManyLevels,   // more levels than the HFI message can carry
};
const char* vote_status_name(VoteStatus status);

// One operating point as the device tree gives it: `opp-hz`, `opp-level` (the RPMh corner), `opp-peak-kBps`, `qcom,opp-acd-level` and the
// `opp-supported-hw` mask (0: the property is absent, the point is allowed on every speed bin).
struct OperatingPoint {
  uint64_t hz = 0;
  uint32_t level = 0;
  uint32_t peak_kbps = 0;
  uint32_t acd_level = 0;
  uint32_t supported_hw = 0;
};

// A frequency table: entry 0 is the 0 Hz "off" level, then the allowed operating points in ascending order of frequency.
struct FrequencyTable {
  static constexpr uint32_t kMaxEntries = 32;
  OperatingPoint entry[kMaxEntries];
  uint32_t count = 0;
  bool truncated = false;   // the device tree had more points than the table holds; the highest ones were left out
  uint64_t max_hz() const { return count ? entry[count - 1].hz : 0; }
};
inline constexpr uint32_t kMaxGpuLevels = 32;
inline constexpr uint32_t kMaxGmuLevels = 6;
inline constexpr uint32_t kMaxBandwidthLevels = 32;

// Builds a table of at most `capacity` entries (kMaxGpuLevels, kMaxGmuLevels) from `points`: 0 Hz first, then every point whose supported-hw
// mask overlaps `hw_mask` (hw_mask 0: no speed-bin filtering) in ascending order; duplicate frequencies and 0 Hz points are dropped. False when
// `capacity` is 0 or larger than the table.
[[nodiscard]] bool build_frequency_table(ArrayView<const OperatingPoint> points, uint32_t hw_mask, uint32_t capacity, FrequencyTable* out);

// The bandwidth table built from a GPU table (section 7.1 step 2): entry 0 is 0 kBps, then the peak bandwidth of each GPU level in order.
struct BandwidthLevels {
  uint32_t kbps[kMaxBandwidthLevels] = {};
  uint32_t count = 0;
  uint32_t max_kbps() const;
  // The index of `kbps` in the table, the last index when no entry matches (section 15.3 step 3).
  uint32_t index_of(uint32_t kbps) const;
};
void build_bandwidth_levels(const FrequencyTable& gpu, BandwidthLevels* out);
// The GMU votes bandwidth itself (and gets the generated table): the chip lists BCMs and the table has more than one level (section 15.2).
bool gmu_scales_bandwidth(const ChipInfo& chip, const BandwidthLevels& levels);

// ------------------------------------------------------------------------------------------------------------------------------ ARC votes

// The corner list of one rail: cmd-db's 16-bit little-endian levels with the trailing zeros dropped.
struct RailLevels {
  static constexpr uint32_t kMaxLevels = 32;
  uint16_t level[kMaxLevels] = {};
  uint32_t count = 0;
};
// BadAuxData: odd length, more than kMaxLevels non-zero-padded levels, or nothing left after dropping the trailing zeros.
[[nodiscard]] VoteStatus parse_rail_levels(ConstByteView aux, RailLevels* out);
// Looks `name` up in cmd-db and parses it. NoResource when absent.
[[nodiscard]] VoteStatus read_rail(IAdrenoGmuCommandDb& db, StringView name, RailLevels* out);

// The first index of `rail` whose corner is at least `corner`; -1 when there is none.
int32_t first_corner_at_least(const RailLevels& rail, uint32_t corner);

// One ARC vote (section 15.1): primary index = first corner of P at least `level` (none: LevelTooHigh), secondary index = first corner of S at
// least the chosen primary corner (none: the last); vote = P[p] << 16 | s << 8 | p.
[[nodiscard]] VoteStatus arc_vote(uint32_t level, const RailLevels& primary, const RailLevels& secondary, uint32_t* vote);

// GX votes per GPU level: P = gfx.lvl, S = gmxc.lvl when cmd-db has it, else mx.lvl. `votes` must hold gpu.count entries.
[[nodiscard]] VoteStatus build_gx_votes(IAdrenoGmuCommandDb& db, const FrequencyTable& gpu, ArrayView<uint32_t> votes);
// CX votes per GMU level: P = cx.lvl, S = mx.lvl.
[[nodiscard]] VoteStatus build_cx_votes(IAdrenoGmuCommandDb& db, const FrequencyTable& gmu, ArrayView<uint32_t> votes);
// A8xx dependency votes per GPU level: level 0 is 0xffffffff; otherwise 0x3fff << 14 | mx index << 8 | 0xff with the mx index clamped to the
// last corner; when cmd-db has gbx.lvl, bits 25:20 are replaced by the gbx index of the chosen gfx corner (clamped; a level above every gfx
// corner is LevelTooHigh).
[[nodiscard]] VoteStatus build_dependency_votes(IAdrenoGmuCommandDb& db, const FrequencyTable& gpu, ArrayView<uint32_t> votes);

// ------------------------------------------------------------------------------------------------------------------------------ BCM votes

// A BCM as cmd-db describes it: auxiliary data unit (32-bit LE), width (16-bit LE), VCD (8-bit), reserved (8 bytes in all).
struct BcmDescription {
  uint32_t address = 0;
  uint32_t unit = 0;
  uint16_t width = 0;
  uint8_t vcd = 0;
};
[[nodiscard]] VoteStatus parse_bcm(ConstByteView aux, BcmDescription* out);

// The TCS command word of a BCM vote: bit 30 commit, bit 29 valid, 27:14 x (AB), 13:0 y (IB).
inline constexpr uint32_t kBcmCommit = 1u << 30, kBcmValid = 1u << 29, kBcmVoteMax = 0x3fff;
constexpr uint32_t bcm_command(bool commit, bool valid, uint32_t x, uint32_t y) {
  return (commit ? kBcmCommit : 0) | (valid ? kBcmValid : 0) | ((x & kBcmVoteMax) << 14) | (y & kBcmVoteMax);
}
// The vote of BCM `n` of `chip.bcms` for `kbps` (section 15.2 steps 1-4); `bcm` holds the cmd-db description of every BCM of the chip.
uint32_t bcm_vote(const ChipInfo& chip, ArrayView<const BcmDescription> bcm, uint32_t n, uint32_t kbps);

// The contents of a BW_TABLE message (section 10.6).
struct BandwidthTable {
  static constexpr uint32_t kMaxDdrLevels = 16, kMaxDdrCommands = 8, kMaxCnocLevels = 2, kMaxCnocCommands = 6;
  uint32_t levels = 0, cnoc_commands = 0, ddr_commands = 0, cnoc_wait = 0, ddr_wait = 0;
  uint32_t cnoc_address[kMaxCnocCommands] = {};
  uint32_t cnoc_data[kMaxCnocLevels][kMaxCnocCommands] = {};
  uint32_t ddr_address[kMaxDdrCommands] = {};
  uint32_t ddr_data[kMaxDdrLevels][kMaxDdrCommands] = {};
};
// The generated table (section 10.6): one DDR command per BCM at its cmd-db address, a vote per bandwidth level, the wait mask from level 0's
// commit bits, one CNOC command at CN0 (0x40000000 / 0x60000001, wait 1). TooManyLevels: more bandwidth levels than the message holds (16).
[[nodiscard]] VoteStatus build_generated_bandwidth_table(IAdrenoGmuCommandDb& db, const ChipInfo& chip, const BandwidthLevels& levels,
                                                         BandwidthTable* out);
// A fixed table of AdrenoGmu.Tables.md section 1 with the addresses it names by cmd-db resource (A730, A740) looked up.
[[nodiscard]] VoteStatus build_fixed_bandwidth_table(IAdrenoGmuCommandDb& db, const tables::FixedBandwidthTable& fixed, BandwidthTable* out);

// The AB part of a GX_BW_PERF_VOTE on the A750 family (section 10.10): bw = clamp(kbps * 25 / 100 * 65534 / max_kbps, 1, 65534) in bits
// 31:16 and bit 8 set, with the bandwidth index in bits 7:0. Other chips, or kbps 0: the index alone.
uint32_t bandwidth_vote_word(const ChipInfo& chip, uint32_t index, uint32_t kbps, uint32_t max_kbps);

}  // namespace hardware::adreno_gmu
