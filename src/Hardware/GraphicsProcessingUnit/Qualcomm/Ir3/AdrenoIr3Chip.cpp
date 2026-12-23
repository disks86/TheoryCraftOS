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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"

namespace hardware::adreno_ir3 {
namespace {

using S = SubGeneration;

// Row flags: the per-chip exceptions of section 1.2.
constexpr uint8_t kRowNoDoubleWave = 1u << 0;     // 605, 608, 610, 612, 613
constexpr uint8_t kRowSmallShared = 1u << 1;      // 16 KiB compute shared memory (605/608/610/612/613/702)
constexpr uint8_t kRowA702 = 1u << 2;             // 16-fiber waves, 128 vec4 constants, double wave present
constexpr uint8_t kRowNoTexPrefetch = 1u << 3;    // 810, 812 (A8xx gen2 has it off for the whole group)
constexpr uint8_t kRowWaves32 = 1u << 4;          // 829 and both 840 parts: 32 waves per SP, 16 per work group

// One row of the device table. chip_id 0: matched by GPU id. speed_bin 0xffff: any bin.
struct ChipRow {
  uint32_t chip_id;
  uint16_t speed_bin;
  uint16_t gpu_id;
  const char* name;
  S sub;
  uint8_t reg_size_vec4;
  uint8_t wave_granularity;
  uint8_t sp_count;
  uint8_t flags;
  uint16_t fibers_per_sp;
};

constexpr uint16_t kAny = 0xFFFF;

// Section 1.1 (generations), 1.2 (register budget, wave granularity, fibers per SP, SP counts; A6xx+ SP count = CCU count from the
// family documents' device tables).
constexpr ChipRow kChips[] = {
    // A3xx: register budget 96 (marked "to confirm" in the source), granularity 2, 512 per-fiber units per SP.
    {0, kAny, 305, "A305", S::A3xx, 96, 2, 1, 0, 512},
    {0, kAny, 306, "A306", S::A3xx, 96, 2, 1, 0, 512},
    {0, kAny, 307, "A306A", S::A3xx, 96, 2, 1, 0, 512},
    {0, kAny, 320, "A320", S::A3xx, 96, 2, 4, 0, 512},
    {0, kAny, 330, "A330", S::A3xx, 96, 2, 4, 0, 512},
    // A4xx: budget 48 (not measured), 16 SPs as an upper bound.
    {0, kAny, 405, "A405", S::A4xx, 48, 2, 16, 0, 256},
    {0, kAny, 420, "A420", S::A4xx, 48, 2, 16, 0, 256},
    {0, kAny, 430, "A430", S::A4xx, 48, 2, 16, 0, 256},
    // A5xx: 64 x 16 fibers per SP.
    {0, kAny, 505, "A505", S::A5xx, 64, 1, 1, 0, 1024},
    {0, kAny, 506, "A506", S::A5xx, 64, 1, 1, 0, 1024},
    {0, kAny, 508, "A508", S::A5xx, 64, 2, 1, 0, 1024},
    {0, kAny, 509, "A509", S::A5xx, 96, 1, 2, 0, 1024},
    {0, kAny, 510, "A510", S::A5xx, 64, 1, 2, 0, 1024},
    {0, kAny, 512, "A512", S::A5xx, 96, 1, 2, 0, 1024},
    {0, kAny, 530, "A530", S::A5xx, 64, 2, 4, 0, 1024},
    {0, kAny, 540, "A540", S::A5xx, 96, 2, 4, 0, 1024},
    // A6xx gen1 low.
    {0, kAny, 605, "A605", S::A6xxGen1Low, 48, 1, 1, kRowNoDoubleWave | kRowSmallShared, 2048},
    {0, kAny, 608, "A608", S::A6xxGen1Low, 32, 1, 1, kRowNoDoubleWave | kRowSmallShared, 2048},
    {0, kAny, 610, "A610", S::A6xxGen1Low, 48, 1, 1, kRowNoDoubleWave | kRowSmallShared, 2048},
    {0, kAny, 612, "A612", S::A6xxGen1Low, 32, 1, 1, kRowNoDoubleWave | kRowSmallShared, 2048},
    {0, kAny, 613, "A613", S::A6xxGen1Low, 32, 1, 1, kRowNoDoubleWave | kRowSmallShared, 2048},
    {0x07000200, 0x00b2, 0, "FD702", S::A6xxGen1Low, 64, 1, 1, kRowSmallShared | kRowA702, 2048},
    {0x07000200, kAny, 0, "A702", S::A6xxGen1Low, 64, 1, 1, kRowSmallShared | kRowA702, 2048},
    {0x07000400, kAny, 0, "A704", S::A6xxGen1Low, 64, 1, 1, kRowSmallShared | kRowA702, 2048},
    {0, kAny, 702, "A702", S::A6xxGen1Low, 64, 1, 1, kRowSmallShared | kRowA702, 2048},
    // A6xx gen1.
    {0, kAny, 615, "A615", S::A6xxGen1, 96, 2, 1, 0, 2048},
    {0, kAny, 616, "A616", S::A6xxGen1, 96, 2, 1, 0, 2048},
    {0, kAny, 618, "A618", S::A6xxGen1, 96, 2, 1, 0, 2048},
    {0, kAny, 619, "A619", S::A6xxGen1, 96, 2, 1, 0, 2048},
    {0, kAny, 620, "A620", S::A6xxGen1, 96, 2, 1, 0, 2048},
    {0, kAny, 630, "A630", S::A6xxGen1, 96, 2, 2, 0, 2048},
    // A6xx gen2.
    {0, kAny, 640, "A640", S::A6xxGen2, 96, 2, 2, 0, 8192},
    {0, kAny, 680, "A680", S::A6xxGen2, 96, 2, 4, 0, 8192},
    // A6xx gen3.
    {0x06020100, kAny, 0, "FD621", S::A6xxGen3, 64, 2, 1, 0, 4096},
    {0x06020300, kAny, 0, "A623", S::A6xxGen3, 64, 2, 1, 0, 4096},
    {0, kAny, 650, "A650", S::A6xxGen3, 64, 2, 3, 0, 4096},
    // A6xx gen4.
    {0x06030500, 0x00be, 0, "Adreno 8c Gen 3", S::A6xxGen4, 64, 2, 2, 0, 4096},
    {0x06030500, 0x0075, 0, "Adreno 7c+ Gen 3", S::A6xxGen4, 64, 2, 2, 0, 4096},
    {0x06030500, 0x0060, 0, "Adreno 7c+ Gen 3 Lite", S::A6xxGen4, 64, 2, 2, 0, 4096},
    {0x06030500, 0x00ac, 0, "FD643", S::A6xxGen4, 64, 2, 2, 0, 4096},
    {0x06030500, kAny, 0, "Adreno 7c+ Gen 3", S::A6xxGen4, 64, 2, 2, 0, 4096},
    {0, kAny, 660, "A660", S::A6xxGen4, 64, 2, 3, 0, 4096},
    {0x06060201, 0x0000, 0, "FD644", S::A6xxGen4, 64, 2, 3, 0, 8192},
    {0x06060300, kAny, 0, "FD663", S::A6xxGen4, 64, 2, 3, 0, 8192},
    {0x06090000, kAny, 0, "FD690", S::A6xxGen4, 64, 2, 8, 0, 4096},
    {0, kAny, 690, "A690", S::A6xxGen4, 64, 2, 8, 0, 4096},
    // A7xx gen1.
    {0x07010000, kAny, 0, "A710", S::A7xxGen1, 96, 2, 1, 0, 4096},
    {0x43020000, kAny, 0, "A720", S::A7xxGen1, 96, 2, 2, 0, 4096},
    {0x43020100, kAny, 0, "A722", S::A7xxGen1, 96, 2, 2, 0, 4096},
    {0x07030002, kAny, 0, "A725", S::A7xxGen1, 96, 2, 4, 0, 4096},
    {0x07030001, kAny, 0, "A730", S::A7xxGen1, 96, 2, 4, 0, 4096},
    {0, kAny, 710, "A710", S::A7xxGen1, 96, 2, 1, 0, 4096},
    {0, kAny, 730, "A730", S::A7xxGen1, 96, 2, 4, 0, 4096},
    // A7xx gen2.
    {0x43030b00, kAny, 0, "A735", S::A7xxGen2, 96, 2, 3, 0, 4096},
    {0x43030e01, kAny, 0, "A735", S::A7xxGen2, 96, 2, 3, 0, 4096},
    {0x43030c00, kAny, 0, "X1-45", S::A7xxGen2, 96, 2, 3, 0, 4096},
    {0x43050a01, kAny, 0, "A740", S::A7xxGen2, 96, 2, 6, 0, 4096},
    {0x43050c01, kAny, 0, "X1-85", S::A7xxGen2, 96, 2, 6, 0, 4096},
    {0x43050a00, kAny, 0, "A32", S::A7xxGen2, 96, 2, 6, 0, 4096},
    {0x43050b00, kAny, 0, "A740v3", S::A7xxGen2, 96, 2, 6, 0, 4096},
    // A7xx gen3.
    {0x43051401, kAny, 0, "A750", S::A7xxGen3, 96, 2, 6, 0, 4096},
    {0x43051701, kAny, 0, "A753", S::A7xxGen3, 96, 2, 6, 0, 4096},
    // A8xx gen1 (64 x 2 x 32 fibers per SP).
    {0x44010000, kAny, 0, "A810", S::A8xxGen1, 96, 2, 1, kRowNoTexPrefetch, 4096},
    {0x44010200, kAny, 0, "A812", S::A8xxGen1, 96, 2, 1, kRowNoTexPrefetch, 4096},
    {0x44030000, kAny, 0, "A825", S::A8xxGen1, 96, 2, 4, 0, 4096},
    {0x44050000, kAny, 0, "A830", S::A8xxGen1, 96, 2, 6, 0, 4096},
    {0x44050001, kAny, 0, "A830", S::A8xxGen1, 96, 2, 6, 0, 4096},
    {0x44050100, kAny, 0, "A831", S::A8xxGen1, 96, 2, 6, 0, 4096},
    // A8xx gen2 (texture prefetch off for the whole group).
    {0x44030a20, kAny, 0, "A829", S::A8xxGen2, 128, 2, 4, kRowWaves32, 4096},
    {0x44050a31, kAny, 0, "A840", S::A8xxGen2, 128, 2, 6, kRowWaves32, 4096},
    {0x44050a21, kAny, 0, "A840", S::A8xxGen2, 128, 2, 4, kRowWaves32, 4096},
    {0x44070031, kAny, 0, "X2-85", S::A8xxGen2, 128, 2, 6, 0, 4096},
    {0x44060030, kAny, 0, "X2-85", S::A8xxGen2, 128, 2, 6, 0, 4096},
    {0x44060020, kAny, 0, "X2-45", S::A8xxGen2, 128, 2, 4, 0, 4096},
    {0x44070041, kAny, 0, "X2-90", S::A8xxGen2, 128, 2, 8, 0, 4096},
};
constexpr uint32_t kChipCount = sizeof(kChips) / sizeof(kChips[0]);

constexpr bool in(S sub, S first, S last) { return sub >= first && sub <= last; }

// The model number a product-code id stands for, where it has one (A740 -> 740); 0 for X1/X2 parts.
uint32_t model_number(const char* name) {
  if (name[0] != 'A' && name[0] != 'F') return 0;
  uint32_t i = name[0] == 'F' ? 2 : 1;   // "FD702"
  uint32_t value = 0, digits = 0;
  while (static_cast<uint32_t>(name[i] - '0') < 10 && digits < 3) value = value * 10 + static_cast<uint32_t>(name[i++] - '0'), ++digits;
  return digits == 3 ? value : 0;
}

ChipInfo make_info(const ChipRow& row, uint64_t chip_id) {
  ChipInfo info;
  const S sub = row.sub;
  const Generation gen = generation_of(sub);
  info.chip_id = chip_id;
  info.gpu_id = row.gpu_id != 0 ? row.gpu_id : model_number(row.name);
  info.name = row.name;
  info.sub = sub;
  info.generation = gen;
  info.reg_size_vec4 = row.reg_size_vec4;
  info.wave_granularity = row.wave_granularity;
  info.sp_count = row.sp_count;
  info.fibers_per_sp = row.fibers_per_sp;

  const bool a702 = (row.flags & kRowA702) != 0;
  info.wave_size = gen == Generation::A3xx ? 8 : gen <= Generation::A5xx ? 32 : a702 ? 16 : 64;
  info.instruction_align = gen == Generation::A3xx ? 4 : 16;
  info.const_upload_unit = gen == Generation::A3xx ? 8 : 4;
  info.branch_immediate_bits = gen == Generation::A3xx ? 16 : gen == Generation::A4xx ? 20 : 32;
  info.boolean_bits = gen <= Generation::A4xx ? 32 : 16;
  info.predicate_count = gen >= Generation::A6xx ? 4 : 1;
  info.alu_delay = gen == Generation::A7xx ? 2 : 3;
  info.other_delay = gen == Generation::A7xx ? 5 : 6;
  info.private_unit_bytes = gen == Generation::A3xx ? 128 : 512;
  info.cs_shared_mem_size = (row.flags & kRowSmallShared) ? 16 * 1024 : 32 * 1024;
  info.const_file_vec4 = 512;
  info.max_const_vec4 = gen == Generation::A5xx ? 448 : a702 ? 128 : 512;
  info.max_const_compute_vec4 = gen == Generation::A5xx ? 192 : a702 ? 128 : gen == Generation::A6xx ? 256 : 512;
  info.safe_constlen = gen < Generation::A6xx ? 256 : a702 ? 128 : 100;
  info.instruction_cache_units = gen < Generation::A6xx ? 0 : in(sub, S::A6xxGen1Low, S::A6xxGen2) ? 64 : 127;
  if (gen == Generation::A6xx) {
    info.compute_lb_size = static_cast<uint32_t>(info.max_const_compute_vec4) * 16u * info.wave_granularity + info.cs_shared_mem_size;
  } else if (gen >= Generation::A7xx) {
    info.compute_lb_size = 40 * 1024;
  }
  if (row.flags & kRowWaves32) info.max_waves = 32;

  uint32_t f = 0;
  if (gen >= Generation::A5xx) f |= kFeatureSharedRegisters;
  if (gen >= Generation::A6xx) f |= kFeatureA6xxBase | kFeatureMergedRegisters;
  if (in(sub, S::A6xxGen3, S::A7xxGen3)) f |= kFeatureDp2acc;
  if (sub >= S::A6xxGen4) f |= kFeatureA6xxGen4;
  if (sub >= S::A7xxGen3) f |= kFeatureDp4accSigned;
  if (gen >= Generation::A7xx) f |= kFeatureA7xx;
  if (sub >= S::A7xxGen2) f |= kFeatureA7xxGen2;
  if (sub >= S::A7xxGen3) f |= kFeatureA7xxGen3;
  if (gen >= Generation::A8xx) f |= kFeatureA8xx | kFeatureDualWaveDispatch;
  if (sub == S::A6xxGen3 || gen >= Generation::A7xx) f |= kFeatureEarlyPreamble;
  if (sub >= S::A6xxGen3) f |= kFeatureScalarAlu | kFeaturePreamble;
  if ((gen == Generation::A6xx && !(row.flags & kRowNoDoubleWave)) || gen == Generation::A7xx) f |= kFeatureDoubleWave;
  if (gen >= Generation::A6xx && !(row.flags & kRowNoTexPrefetch) && sub != S::A8xxGen2) f |= kFeatureTexturePrefetch;
  info.features = f;

  uint32_t q = 0;
  if (gen == Generation::A5xx) q |= kQuirkNoJpOnEnd;
  if (gen >= Generation::A6xx) q |= kQuirkSplitSamgq;
  if (gen == Generation::A6xx) q |= kQuirkNoSatOnCat4 | kQuirkMovsHalfToFull;
  if (gen <= Generation::A5xx) q |= kQuirkCat3RelOffset0 | kQuirkMapEveryFsInput;
  if (gen == Generation::A3xx) q |= kQuirkBitfieldMaskBroken;
  if (sub >= S::A6xxGen4) q |= kQuirkPredtfNop;
  if (sub >= S::A6xxGen3) q |= kQuirkPredeNop;
  if (in(sub, S::A6xxGen3, S::A7xxGen3)) q |= kQuirkRoundRobin;
  if (gen >= Generation::A7xx) q |= kQuirkAliasTexCacheLine | kQuirkAliasInPredication | kQuirkPrefetchSamHelpers;
  if (gen == Generation::A7xx) q |= kQuirkFlatLastNeedsDummy | kQuirkAliasAfterMova;
  if (sub == S::A7xxGen1) q |= kQuirkAliasHalfFullClash | kQuirkComputeLockUnlock;
  if (in(sub, S::A7xxGen1, S::A7xxGen2)) q |= kQuirkOddVaryingPad | kQuirkFsMinConstlen | kQuirkShadingRateNeedsSmask;
  if (sub == S::A7xxGen2) q |= kQuirkStscRepeat | kQuirkLdckHighConst;
  if (sub == S::A7xxGen3) q |= kQuirkNoA0InEarlyPreamble;
  if (sub >= S::A7xxGen3) q |= kQuirkSingleAluConst;
  if (sub == S::A8xxGen1) q |= kQuirkPerWavePvtDouble;
  if (gen == Generation::A8xx) q |= kQuirkSaluIntNarrowing;
  info.quirks = q;
  return info;
}

// A decimal chip id: every field of the GPU id formula is a decimal digit and the core is 3 to 7.
bool decimal_chip_id(uint32_t chip_id) {
  const uint32_t core = chip_id >> 24, major = (chip_id >> 16) & 0xFF, minor = (chip_id >> 8) & 0xFF;
  return (core - 3u) < 5u && major < 10 && minor < 10;
}

}  // namespace

Optional<ChipInfo> identify_chip(uint64_t chip_id) {
  if ((chip_id >> 48) != 0) [[unlikely]] return {};
  const uint32_t id = static_cast<uint32_t>(chip_id);
  const uint16_t bin = static_cast<uint16_t>(chip_id >> 32);
  // An exact 48-bit row first (a bin of 0 is a real bin only for rows that name it: FD644 is 0x000006060201).
  for (const ChipRow& row : kChips)
    if (row.chip_id == id && row.chip_id != 0 && row.speed_bin != kAny && row.speed_bin == bin) return make_info(row, chip_id);
  for (const ChipRow& row : kChips)
    if (row.chip_id == id && row.chip_id != 0 && row.speed_bin == kAny) return make_info(row, chip_id);
  if (!decimal_chip_id(id)) return {};
  const uint32_t gpu_id = gpu_id_of_chip(id);
  for (const ChipRow& row : kChips)
    if (row.chip_id == 0 && row.gpu_id == gpu_id) return make_info(row, chip_id);
  return {};
}

Optional<ChipInfo> identify_gpu_id(uint32_t gpu_id) {
  for (const ChipRow& row : kChips)
    if (row.chip_id == 0 && row.gpu_id == gpu_id) return make_info(row, 0);
  return {};
}

uint32_t chip_table_size() { return kChipCount; }

Optional<ChipInfo> chip_table_entry(uint32_t index) {
  if (index >= kChipCount) [[unlikely]] return {};
  const ChipRow& row = kChips[index];
  const uint64_t id = row.chip_id == 0 ? 0 : (uint64_t{row.speed_bin} << 32) | row.chip_id;
  return make_info(row, id);
}

}  // namespace hardware::adreno_ir3
