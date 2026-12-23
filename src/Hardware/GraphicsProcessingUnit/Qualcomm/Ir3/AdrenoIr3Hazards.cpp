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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Hazards.hpp"

namespace hardware::adreno_ir3 {
namespace {

// Per-encoding hazard traits, computed at compile time from the encoding list so that a query is one table load.
enum Trait : uint8_t {
  kShort = 1u << 0,          // result tracked by (ss)
  kLong = 1u << 1,           // result tracked by (sy)
  kNeedsRealDst = 1u << 2,   // tracked only when it writes a real destination (resinfo, resbase, ldc)
  kLateSources = 1u << 3,    // reads its sources late (write-after-read needs a flag)
  kLateSrc3 = 1u << 4,       // cat3 mad*/madsh*: source 3 is read late
  kSfuOrLocal = 1u << 5,     // SFU result or local-memory load (soft latency 10)
  kTexture = 1u << 6,
  kConstLoad = 1u << 7,      // ldc
};

constexpr bool starts_with(const char* text, const char* prefix) {
  for (; *prefix; ++text, ++prefix)
    if (*text != *prefix) return false;
  return true;
}

constexpr uint8_t traits_of(uint32_t index) {
  const Encoding e = static_cast<Encoding>(index);
  const uint64_t category = kEncodingValue[index] >> 61;
  const char* name = kEncodingMnemonic[index];
  if (category == 3 && starts_with(name, "mad")) return kLateSrc3;
  if (category == 4) return kShort | kLateSources | kSfuOrLocal;
  if (category == 5) return kLong | kLateSources | kTexture;
  if (category != 6) return 0;
  switch (e) {
    case Encoding::Ldl:
    case Encoding::Ldlv:
    case Encoding::Ldlw:
      return kShort | kLateSources | kSfuOrLocal;
    case Encoding::AtomicAdd: case Encoding::AtomicSub: case Encoding::AtomicXchg: case Encoding::AtomicInc: case Encoding::AtomicDec:
    case Encoding::AtomicCmpxchg: case Encoding::AtomicMin: case Encoding::AtomicMax: case Encoding::AtomicAnd: case Encoding::AtomicOr:
    case Encoding::AtomicXor:
      return kShort | kLateSources | kSfuOrLocal;   // local-memory atomics
    case Encoding::Shfl:
    case Encoding::Stc:
    case Encoding::Stsc:
      return kShort | kLateSources;
    case Encoding::Resinfo:
    case Encoding::ResinfoB:
    case Encoding::Resbase:
      return kShort | kNeedsRealDst | kLateSources;
    case Encoding::LdcA4:
    case Encoding::LdcA5:
    case Encoding::LdcA6p:
      return kLong | kNeedsRealDst | kLateSources | kConstLoad;
    case Encoding::Getspid:
    case Encoding::Getwid:
    case Encoding::Getfiberid:
      return 0;
    case Encoding::Stg: case Encoding::StgAA5A6: case Encoding::StgAA7p: case Encoding::Stl: case Encoding::Stp: case Encoding::Stlw:
    case Encoding::StgbA5: case Encoding::StibA5: case Encoding::StgbUpToA4: case Encoding::StibUpToA4: case Encoding::StibB:
    case Encoding::G2l:
      return kLateSources;   // stores: no register result, but their sources are read late
    default:
      return kLong | kLateSources;   // ldg*, ldgb, ldib, ldp, l2g, ldc.k, ldg.k, the non-local atomics, ray_intersection
  }
}

struct TraitTable {
  uint8_t traits[kEncodingCount];
};

constexpr TraitTable build_traits() {
  TraitTable table{};
  for (uint32_t i = 0; i < kEncodingCount; ++i) table.traits[i] = traits_of(i);
  return table;
}

constexpr TraitTable kTraits = build_traits();

uint8_t traits(Encoding e) {
  const uint32_t index = static_cast<uint16_t>(e);
  return index < kEncodingCount ? kTraits.traits[index] : 0;
}

uint32_t category(Encoding e) {
  const uint32_t index = static_cast<uint16_t>(e);
  return index < kEncodingCount ? static_cast<uint32_t>(kEncodingValue[index] >> 61) : 8;
}

constexpr uint64_t kSrc1RBit = uint64_t{1} << 43;
constexpr uint64_t kCat2Src2RBit = uint64_t{1} << 51;
constexpr uint64_t kCat3Src2RBit = uint64_t{1} << 15;
constexpr uint64_t kAluRepeatMask = uint64_t{3} << 40;

}  // namespace

Sync result_sync(Encoding e, bool real_destination) {
  const uint8_t t = traits(e);
  if ((t & kNeedsRealDst) && !real_destination) return Sync::None;
  return (t & kLong) ? Sync::Long : (t & kShort) ? Sync::Short : Sync::None;
}

Sync write_after_read_sync(Encoding reader) {
  const uint8_t t = traits(reader);
  return (t & kLong) ? Sync::Long : (t & kLateSources) ? Sync::Short : Sync::None;
}

bool has_ss_bit(Encoding e) {
  const uint32_t c = category(e);
  return c <= 4 || c == 7;
}

bool is_alu(Encoding e) {
  const uint32_t c = category(e);
  return c >= 1 && c <= 3;
}

uint32_t required_delay(const ChipInfo& chip, const DelayQuery& query) {
  if (!is_alu(query.producer)) return 0;
  if (query.consumer == Encoding::End || query.consumer == Encoding::Chmask) return 0;
  if (query.address_register) return chip.other_delay;
  if (query.scalar_alu_same_size && chip.has(kFeatureScalarAlu)) return 0;
  const bool alu_consumer = is_alu(query.consumer);
  uint32_t delay = alu_consumer ? chip.alu_delay : chip.other_delay;
  if ((traits(query.consumer) & kLateSrc3) && query.source == 3) {
    const uint32_t less = chip.generation == Generation::A7xx ? 1 : 2;
    delay = delay > less ? delay - less : 0;
  }
  if (alu_consumer && query.half_full_mismatch && chip.has(kFeatureMergedRegisters)) delay += 3;
  return delay;
}

bool nop_for_slots(uint32_t slots, uint64_t* word) {
  if (slots == 0 || slots > 6) [[unlikely]] return false;
  *word = kEncodingValue[static_cast<uint16_t>(Encoding::Nop)] | (uint64_t{slots - 1} << 40);
  return true;
}

bool set_nop_modifier(const ChipInfo& chip, Encoding e, uint32_t n, uint64_t* word) {
  const uint32_t c = category(e);
  if (chip.generation < Generation::A6xx || (c != 2 && c != 3) || n > 3) [[unlikely]] return false;
  const uint64_t src2_bit = c == 2 ? kCat2Src2RBit : kCat3Src2RBit;
  if ((*word & (kAluRepeatMask | kSrc1RBit | src2_bit)) != 0) [[unlikely]] return false;
  *word |= ((n & 1) ? kSrc1RBit : 0) | ((n & 2) ? src2_bit : 0);
  return true;
}

uint32_t nop_modifier(const ChipInfo& chip, Encoding e, uint64_t word) {
  const uint32_t c = category(e);
  if (chip.generation < Generation::A6xx || (c != 2 && c != 3) || (word & kAluRepeatMask) != 0) return 0;
  const uint64_t src2_bit = c == 2 ? kCat2Src2RBit : kCat3Src2RBit;
  return static_cast<uint32_t>((word & kSrc1RBit) != 0) | (static_cast<uint32_t>((word & src2_bit) != 0) << 1);
}

uint32_t soft_latency(Encoding producer, bool fragment_or_compute, uint32_t components) {
  const uint8_t t = traits(producer);
  const uint32_t n = components < 1 ? 1 : components > 4 ? 4 : components;
  if (t & kSfuOrLocal) return 10;
  if (t & kTexture) {
    static constexpr uint8_t kGeometry[4] = {51, 53, 62, 64};
    static constexpr uint8_t kFragment[4] = {58, 60, 77, 79};
    return fragment_or_compute ? kFragment[n - 1] / 2u : kGeometry[n - 1];
  }
  if (t & kConstLoad) return fragment_or_compute ? (21 + 8 * n) / 2 : 18 + 4 * n;
  if (t & kLong) return fragment_or_compute ? (172 + n) / 2 : 109 + n;
  if (t & kShort) return 6;
  return 0;
}

}  // namespace hardware::adreno_ir3
