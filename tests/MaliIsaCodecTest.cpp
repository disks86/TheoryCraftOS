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

// Host test of the table-driven instruction word codec of the Mali instruction sets (src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.*)
// over the tables generated from docs/Hardware/Arm/MaliShaderIsa.{Bifrost,Valhall1,Valhall2,V15}.md:
//
//   - words the document spells out (the Valhall and v15 NOPs, match values with every field zero, ADR's fixed program-counter source);
//   - every instruction of every table encoded with random values on every architecture it exists on, decoded again, and encoded again to the same
//     word (the decoder recovers virtual values and per-state fields by itself);
//   - every single-bit flip of those words: the decoder never fails badly, and whatever it accepts encodes back to the flipped word;
//   - the expression evaluator on hand-made code, and the refusals (values outside an enumeration, `only`, `max`, width, alignment).
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"

using namespace hardware::mali_isa;
using table::Kind;
using table::Role;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x9E3779B97F4A7C15ULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

std::string str(StringView v) { return std::string(v.data(), v.size()); }

bool user_slot(const table::Slot& s) {
  return s.role == Role::Field || s.role == Role::Virtual || s.role == Role::StateField ||
         (s.role == Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0);
}

// A random value a slot might take: from its enumeration, or of its width.
int64_t random_value(const Codec& codec, const table::Slot& s, uint8_t arch) {
  if (s.kind == Kind::Enum) {
    const table::EnumVersion* e = codec.enum_version(s.enum_name, arch);
    if (!e || e->count == 0) return 0;
    return codec.tables().enum_values[e->first + next_random() % e->count].value;
  }
  uint32_t width = s.width;
  if (width == 0) width = (s.kind == Kind::Source || s.kind == Kind::Source64) ? 9 : 12;   // a virtual value: v15's 9-bit sources, or a split offset
  int64_t v;
  if (s.kind == Kind::Int || s.kind == Kind::PcRelSigned) {
    v = bits::sign_extend(next_random(), width);
  } else {
    v = static_cast<int64_t>(next_random() & bits::ones(width));
    if (s.max != 0) v %= s.max + 1;
    if (s.align > 1) v -= v % s.align;
  }
  return static_cast<int64_t>(static_cast<uint64_t>(v) << s.shr);
}

struct Sweep {
  uint32_t instructions = 0, encodable = 0, words = 0, flips = 0, flips_decoded = 0;
};

void sweep(const Codec& codec, const uint8_t* arches, uint32_t arch_count, bool per_unit, Sweep* out) {
  const table::TableSet& t = codec.tables();
  for (uint32_t index = 0; index < codec.instruction_count(); ++index) {
    const table::Instruction& ins = t.instructions[index];
    ++out->instructions;
    bool any = false;
    for (uint32_t a = 0; a < arch_count; ++a) {
      const uint8_t arch = arches[a];
      if (!Codec::exists_on(ins, arch)) continue;
      for (uint32_t attempt = 0; attempt < 48; ++attempt) {
        int64_t values[kMaxSlots];
        codec.set_defaults(static_cast<uint16_t>(index), values);
        for (uint32_t i = 0; i < ins.slot_count; ++i) {
          const table::Slot& s = t.slot(ins, i);
          // Half the attempts keep the defaults of the modifiers, so that the common forms are tried too.
          if (user_slot(s) && (attempt < 8 || (s.flags & table::kSlotHasDefault) == 0 || (next_random() & 1)))
            values[s.canon] = random_value(codec, s, arch);
          if (attempt == 0 && user_slot(s) && (s.flags & table::kSlotHasDefault) != 0) values[s.canon] = s.value;
        }
        uint64_t word = 0;
        if (codec.encode(static_cast<uint16_t>(index), arch, values, &word) != CodecStatus::Ok) continue;
        any = true;
        ++out->words;
        CHECK((word & ins.mask) == ins.match);
        DecodedWord d;
        const Optional<table::Unit> unit = per_unit ? Optional<table::Unit>(ins.unit) : Optional<table::Unit>();
        const CodecStatus st = codec.decode(word, arch, unit, &d);
        if (st != CodecStatus::Ok) {
          printf("  %s arch %02X: word 0x%llX does not decode\n", str(t.name(ins.name)).c_str(), arch, static_cast<unsigned long long>(word));
          CHECK(st == CodecStatus::Ok);
          continue;
        }
        uint64_t again = 0;
        CHECK(codec.encode(d.index, arch, d.values, &again) == CodecStatus::Ok);
        const uint64_t keep = ~t.instructions[d.index].ignore;
        if (((again ^ word) & keep) != 0) {
          printf("  %s arch %02X: 0x%llX decodes as %s and encodes to 0x%llX\n", str(t.name(ins.name)).c_str(), arch,
                 static_cast<unsigned long long>(word), str(t.name(t.instructions[d.index].name)).c_str(), static_cast<unsigned long long>(again));
          CHECK(((again ^ word) & keep) == 0);
        }
        if (attempt == 0 || attempt == 9) {
          // Every single-bit flip: rejected, or decoded into something that encodes back to the flipped word.
          for (uint32_t b = 0; b < ins.bits; ++b) {
            const uint64_t flipped = word ^ (uint64_t{1} << b);
            ++out->flips;
            DecodedWord f;
            if (codec.decode(flipped, arch, unit, &f) != CodecStatus::Ok) continue;
            ++out->flips_decoded;
            uint64_t back = 0;
            CHECK(codec.encode(f.index, arch, f.values, &back) == CodecStatus::Ok);
            CHECK(((back ^ flipped) & ~t.instructions[f.index].ignore) == 0);
          }
        }
      }
    }
    if (any) {
      ++out->encodable;
    } else {
      printf("  %s (%u): no random values encode\n", str(t.name(ins.name)).c_str(), index);
    }
  }
}

uint16_t find(const Codec& codec, const char* mnemonic, uint8_t arch, uint32_t nth = 0) {
  uint16_t from = 0;
  for (;;) {
    const Optional<uint16_t> i = codec.find(mnemonic, arch, {}, from);
    if (!i.has_value()) return table::kNone;
    if (nth-- == 0) return i.value();
    from = static_cast<uint16_t>(i.value() + 1);
  }
}

void test_known_words() {
  const Codec valhall(table::kValhallTables), v15(table::kV15Tables), bifrost(table::kBifrostTables);
  int64_t values[kMaxSlots];
  uint64_t word = 0;

  // Valhall NOP: 0x0000C00000000000 with only the flow field set (MaliShaderIsa.md 9.1).
  const uint16_t nop = find(valhall, "NOP", 0x90);
  CHECK(nop != table::kNone);
  valhall.set_defaults(nop, values);
  CHECK(valhall.encode(nop, 0x90, values, &word) == CodecStatus::Ok);
  CHECK(word == 0x0000C00000000000ULL);
  const Optional<uint32_t> flow = valhall.slot_named(nop, "flow");
  CHECK(flow.has_value());
  values[flow.value()] = 15;   // end of shader
  CHECK(valhall.encode(nop, 0xE0, values, &word) == CodecStatus::Ok);
  CHECK(word == (0x0000C00000000000ULL | (uint64_t{15} << 59)));
  DecodedWord d;
  CHECK(valhall.decode(word, 0xB0, {}, &d) == CodecStatus::Ok && str(valhall.tables().name(valhall.instruction(d.index).name)) == "NOP");
  CHECK(d.values[flow.value()] == 15);
  CHECK(valhall.encode(nop, 0xF0, values, &word) == CodecStatus::WrongArchitecture);

  // v15 NOP: 0x02A10000_01E000C0 plus the flow at bits 61:58 (MaliShaderIsa.md 9.6).
  const uint16_t nop15 = find(v15, "NOP", 0xF0);
  CHECK(nop15 != table::kNone);
  v15.set_defaults(nop15, values);
  CHECK(v15.encode(nop15, 0xF0, values, &word) == CodecStatus::Ok);
  CHECK(word == 0x02A1000001E000C0ULL);
  values[v15.slot_named(nop15, "flow").value()] = 9;
  CHECK(v15.encode(nop15, 0xF0, values, &word) == CodecStatus::Ok);
  CHECK(word == (0x02A1000001E000C0ULL | (uint64_t{9} << 58)));

  // ACMPXCHG.i32 with every field zero is its match value; the message slot may only be 0, 1 or 2 and the offset is 4-byte aligned.
  const uint16_t cx = find(valhall, "ACMPXCHG.i32", 0x90);
  valhall.set_defaults(cx, values);
  CHECK(valhall.encode(cx, 0x90, values, &word) == CodecStatus::Ok);
  CHECK(word == 0x0120C0041FC00000ULL);
  const uint32_t slot = valhall.slot_named(cx, "message_slot_index").value();
  const uint32_t offset = valhall.slot_named(cx, "offset").value();
  values[slot] = 2;
  values[offset] = 8;
  CHECK(valhall.encode(cx, 0x90, values, &word) == CodecStatus::Ok);
  CHECK(bits::field(word, 30, 3) == 2 && bits::field(word, 8, 8) == 8);
  values[slot] = 7;
  CHECK(valhall.encode(cx, 0x90, values, &word) == CodecStatus::BadValue);
  values[slot] = 0;
  values[offset] = 6;
  CHECK(valhall.encode(cx, 0x90, values, &word) == CodecStatus::BadValue);
  values[offset] = 256;
  CHECK(valhall.encode(cx, 0x90, values, &word) == CodecStatus::BadValue);

  // ADR: source 0 fixed at 0xFE (the program counter) with FAU page 3.
  const uint16_t adr = find(valhall, "ADR", 0x90);
  valhall.set_defaults(adr, values);
  values[valhall.slot_named(adr, "dest_register_index").value()] = 5;
  values[valhall.slot_named(adr, "imm1w").value()] = -16;
  CHECK(valhall.encode(adr, 0x90, values, &word) == CodecStatus::Ok);
  CHECK((word & 0xFF) == 0xFE && bits::field(word, 57, 2) == 3 && bits::field(word, 40, 6) == 5);
  CHECK(bits::sign_extend(bits::field(word, 8, 32), 32) == -16);

  // The branch offset is a byte offset stored in instructions (encoded shr(3)): a misaligned one is refused.
  const uint16_t br = find(valhall, "BRANCH", 0x90);
  valhall.set_defaults(br, values);
  const uint32_t off = valhall.slot_named(br, "offset").value();
  values[off] = -24;
  CHECK(valhall.encode(br, 0x90, values, &word) == CodecStatus::Ok);
  CHECK(bits::sign_extend(bits::field(word, 8, 27), 27) == -3);
  CHECK(valhall.decode(word, 0x90, {}, &d) == CodecStatus::Ok && d.values[off] == -24);
  values[off] = 12;
  CHECK(valhall.encode(br, 0x90, values, &word) == CodecStatus::BadValue);

  // Bifrost: the FMA and ADD halves share bit patterns, so the unit decides.
  const uint16_t at = find(bifrost, "ATEST", 0x72);
  CHECK(at != table::kNone);
  bifrost.set_defaults(at, values);
  CHECK(bifrost.encode(at, 0x72, values, &word) == CodecStatus::Ok);
  CHECK(word == (0xC8F00 | (1u << 6)));   // widen defaults to none, which widen_f_enc123_m numbers 1
  CHECK(bifrost.decode(word, 0x72, Optional<table::Unit>(table::Unit::Add), &d) == CodecStatus::Ok);
  CHECK(str(bifrost.tables().name(bifrost.instruction(d.index).name)) == "ATEST");
  CHECK(bifrost.decode(uint64_t{1} << 23, 0x72, Optional<table::Unit>(table::Unit::Fma), &d) == CodecStatus::NoInstruction);

  // CLPER: the old form on v6 and v7.0, the full form from 7.2 (MaliShaderIsa.md 8.9).
  uint32_t clper_old = 0, clper_full = 0;
  for (uint32_t i = 0; i < bifrost.instruction_count(); ++i) {
    const table::Instruction& ins = bifrost.instruction(static_cast<uint16_t>(i));
    if (str(bifrost.tables().name(ins.name)) != "CLPER.i32") continue;
    // Arm's description starts the old form at 6.2: Mali-G71 has no CLPER at all (an open gap against the main document's text).
    if (ins.match == 0x3F0C0) clper_old += !Codec::exists_on(ins, 0x61) && Codec::exists_on(ins, 0x62) && Codec::exists_on(ins, 0x70) && !Codec::exists_on(ins, 0x72);
    if (ins.match == 0x7C000) clper_full += !Codec::exists_on(ins, 0x70) && Codec::exists_on(ins, 0x72) && Codec::exists_on(ins, 0x74);
  }
  CHECK(clper_old == 1 && clper_full == 1);
}

void test_enumerations() {
  const Codec valhall(table::kValhallTables);
  // flow_control_m names, R1_mov_opcode2_t versions differing by architecture (NOT_OLD gone on v14).
  uint16_t flow_enum = table::kNone, mov_enum = table::kNone;
  for (uint32_t i = 0; i < valhall.tables().names.size(); ++i) {
    if (valhall.tables().name(static_cast<uint16_t>(i)) == "flow_control_m") flow_enum = static_cast<uint16_t>(i);
    if (valhall.tables().name(static_cast<uint16_t>(i)) == "R1_mov_opcode2_t") mov_enum = static_cast<uint16_t>(i);
  }
  CHECK(flow_enum != table::kNone && mov_enum != table::kNone);
  CHECK(valhall.enum_value(mov_enum, 0x90, "NOT_OLD").has_value() && valhall.enum_value(mov_enum, 0x90, "NOT_OLD").value() == 14);
  CHECK(!valhall.enum_value(mov_enum, 0xE0, "NOT_OLD").has_value());
  CHECK(valhall.enum_value(mov_enum, 0xA0, "IABS_V4S8").has_value() && !valhall.enum_value(mov_enum, 0xB0, "IABS_V4S8").has_value());
  CHECK(!valhall.enum_symbol(flow_enum, 0x90, 1000).has_value());
}

void test_evaluator() {
  const Codec valhall(table::kValhallTables);
  // The evaluator through the tables' own code is covered by the sweeps; here the bounds: an empty or out-of-range code has no value.
  int64_t values[kMaxSlots] = {};
  int64_t out = 0;
  CHECK(!valhall.evaluate(0, 0, values, &out));
  CHECK(!valhall.evaluate(static_cast<uint32_t>(valhall.tables().expr.size()), 1, values, &out));
  CHECK(!valhall.evaluate(0xFFFFFFF0u, 100, values, &out));
  CHECK(bits::popcount(0) == 0 && bits::popcount(~uint64_t{0}) == 64 && bits::popcount(0x8000000000000001ULL) == 2);
  CHECK(bits::sign_extend(0x4, 3) == -4 && bits::sign_extend(0x3, 3) == 3 && bits::fits_signed(-4, 3) && !bits::fits_signed(4, 3));
  CHECK(bits::insert(0xFFFF, 4, 4, 0) == 0xFF0F && bits::field(0xABCD, 4, 8) == 0xBC);
}

}  // namespace

int main() {
  test_known_words();
  test_enumerations();
  test_evaluator();

  static constexpr uint8_t kBifrostArches[] = {0x61, 0x62, 0x70, 0x72, 0x74};
  static constexpr uint8_t kValhallArches[] = {0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0};
  static constexpr uint8_t kV15Arches[] = {0xF8, 0xFE};
  struct Set {
    const table::TableSet* tables;
    const uint8_t* arches;
    uint32_t arch_count;
    bool per_unit;
    const char* label;
  };
  const Set sets[] = {
      {&table::kBifrostTables, kBifrostArches, 5, true, "Bifrost"},
      {&table::kValhallTables, kValhallArches, 6, false, "Valhall"},
      {&table::kV15Tables, kV15Arches, 2, false, "v15"},
  };
  for (const Set& set : sets) {
    const Codec codec(*set.tables);
    Sweep s;
    sweep(codec, set.arches, set.arch_count, set.per_unit, &s);
    printf("%s: %u instructions, %u encodable, %u words round-tripped, %u bit flips (%u decoded)\n", set.label, s.instructions, s.encodable,
           s.words, s.flips, s.flips_decoded);
    CHECK(s.encodable == s.instructions);
  }

  if (g_failed) {
    printf("MaliIsaCodecTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaCodecTest: all passed\n");
  return 0;
}
