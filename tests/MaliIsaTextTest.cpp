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

// Host test of the Valhall and v15 operand model (MaliIsaValhall.*) and of the text form of Bifrost, Valhall and v15 instructions
// (MaliIsaText.*), against docs/Hardware/Arm/MaliShaderIsa.md sections 9.3 to 9.6 and the companion syntax lines:
//
//   - source bytes: registers, last use, uniforms with the FAU page, the small constant table (index 21 by architecture), special values;
//   - flow-control waits and how two flow values combine; the FAU limits of one instruction (pages, slots, specials, the 64-bit limit);
//   - known instructions written and read as text;
//   - every instruction of every table, with random values on its architectures: decoded, written as text, read back to the same word;
//   - refusals: unknown mnemonics, modifiers, operands, too many operands, an operand outside its range, two FAU pages, and every truncation of
//     a valid line, which must be refused or read as some instruction without overrunning anything.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhall.hpp"

using namespace hardware::mali_isa;
using table::Kind;
using table::Role;
namespace v = hardware::mali_isa::valhall;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x2545F4914F6CDD1DULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

std::string str(StringView s) { return std::string(s.data(), s.size()); }
StringView view(const char* s) { return StringView(s, strlen(s)); }

void test_sources() {
  // v9 to v14: 8-bit fields.
  v::Source s = v::decode_source(0x05, 0, false);
  CHECK(s.kind == v::SourceKind::Register && s.index == 5 && !s.last_use);
  s = v::decode_source(0x45, 0, false);
  CHECK(s.kind == v::SourceKind::Register && s.index == 5 && s.last_use);
  s = v::decode_source(0x80 | (3 << 1) | 1, 2, false);
  CHECK(s.kind == v::SourceKind::Uniform && s.index == 2 * 32 + 3 && s.word == 1 && s.page == 2);
  s = v::decode_source(0xC0 | 16, 0, false);
  CHECK(s.kind == v::SourceKind::Constant && s.index == 16 && v::small_constant(16, 0x90) == 0x3F800000);
  s = v::decode_source(0xE0 | (1 << 1), 3, false);   // lane_id on page 3
  CHECK(s.kind == v::SourceKind::Special && s.page == 3 && s.index == 1 && str(v::special_name(3, 1)) == "lane_id");
  // Encoding: the page comes from the operand; a second page is refused.
  uint16_t field = 0;
  uint8_t page = 0xFF;
  CHECK(v::encode_source(v::uniform_source(70, 1), false, &field, &page) && field == (0x80 | (6 << 1) | 1) && page == 2);
  CHECK(!v::encode_source(v::special_source(3, 1, 0), false, &field, &page));
  CHECK(v::encode_source(v::uniform_source(64, 0), false, &field, &page) && page == 2);
  CHECK(!v::encode_source(v::register_source(64), false, &field, &page));
  CHECK(v::encode_source(v::register_source(63, true), false, &field, &page) && field == 0x7F);
  CHECK(!v::encode_source(v::uniform_source(128, 0), false, &field, &page));
  CHECK(!v::encode_source(v::constant_source(32), false, &field, &page));
  // v15: 9 bits, 128 registers; constants and specials with bit 8 set.
  page = 0xFF;
  CHECK(v::encode_source(v::register_source(100, true), true, &field, &page) && field == (100 | 0x80) && page == 0xFF);
  s = v::decode_source(field, 0, true);
  CHECK(s.kind == v::SourceKind::Register && s.index == 100 && s.last_use);
  CHECK(v::encode_source(v::constant_source(3), true, &field, &page) && field == 0x1C3);
  s = v::decode_source(0x1C3, 0, true);
  CHECK(s.kind == v::SourceKind::Constant && s.index == 3);
  s = v::decode_source(0x1E2, 1, true);
  CHECK(s.kind == v::SourceKind::Special && s.page == 1 && s.index == 1 && str(v::special_name(1, 1)) == "tls_ptr");
  s = v::decode_source(0x140, 0, true);
  CHECK(s.kind == v::SourceKind::Unknown && s.raw == 0x140);
  CHECK(v::kV15SourceCodingInferred);
  // The small constant table: index 21 changes at v11.
  CHECK(v::small_constant(21, 0xA0) == 0 && v::small_constant(21, 0xB0) == 0x272428E0 && v::small_constant(32, 0x90) == 0);
  CHECK(v::find_small_constant(0, 0xA0).value() == 0 && v::find_small_constant(0x40490FDB, 0x90).value() == 20);
  CHECK(!v::find_small_constant(0x12345678, 0x90).has_value());
  // Specials and their architectures.
  uint8_t p = 0, i = 0;
  CHECK(v::find_special(view("resource_table"), &p, &i) && p == 1 && i == 7);
  CHECK(!v::find_special(view("nonsense"), &p, &i));
  CHECK(!v::special_exists(3, 4, 0xB0) && v::special_exists(3, 4, 0xC0) && !v::special_exists(3, 5, 0xC0) && v::special_exists(3, 5, 0xD0));
  CHECK(v::special_name(2, 9).empty());
}

void test_flow() {
  CHECK(v::flow_waits(v::flow::kWait02) == 5 && v::flow_waits(v::flow::kWait0126) == 0x47 && v::flow_waits(v::flow::kWaitAll) == 0xC7);
  CHECK(v::flow_for_waits(3) == v::flow::kWait01 && v::flow_for_waits(0x41) == v::flow::kWait0126 && v::flow_for_waits(0x80) == v::flow::kWaitAll);
  CHECK(v::combine_flow(v::flow::kWait0, v::flow::kWait2, 0x90).value() == v::flow::kWait02);
  CHECK(v::combine_flow(v::flow::kWait1, v::flow::kEnd, 0x90).value() == v::flow::kEnd);
  CHECK(!v::combine_flow(v::flow::kWaitAll, v::flow::kEnd, 0x90).has_value());   // end does not wait for the barrier slot
  CHECK(!v::combine_flow(v::flow::kReconverge, v::flow::kDiscard, 0x90).has_value());
  CHECK(v::combine_flow(v::flow::kNone, v::flow::kDiscard, 0x90).value() == v::flow::kDiscard);
  CHECK(!v::flow_exists(v::flow::kReserved, 0xE0) && !v::flow_exists(v::flow::kWaitResource, 0x90) && v::flow_exists(v::flow::kWaitResource, 0xA0));
  CHECK(!v::flow_exists(v::flow::kContinue, 0xD0) && v::flow_exists(v::flow::kContinue, 0xE0) && !v::flow_exists(16, 0xE0));
  CHECK(!v::combine_flow(v::flow::kContinue, v::flow::kNone, 0x90).has_value());
}

void test_fau() {
  using E = v::FauError;
  const v::Source two_words[] = {v::uniform_source(5, 0), v::uniform_source(5, 1)};
  CHECK(v::check_fau(ArrayView<const v::Source>(two_words, 2), v::FauUse::Arithmetic, 0x90) == E::None);
  const v::Source two_slots[] = {v::uniform_source(5, 0), v::uniform_source(6, 0)};
  CHECK(v::check_fau(ArrayView<const v::Source>(two_slots, 2), v::FauUse::Arithmetic, 0xA0) == E::TwoUniformSlots);
  CHECK(v::check_fau(ArrayView<const v::Source>(two_slots, 2), v::FauUse::Arithmetic, 0xE0) == E::None);   // v14: words of two slots
  CHECK(v::check_fau(ArrayView<const v::Source>(two_slots, 2), v::FauUse::Message, 0xE0) == E::TwoUniformSlots);
  const v::Source pages[] = {v::uniform_source(5, 0), v::uniform_source(40, 0)};
  CHECK(v::check_fau(ArrayView<const v::Source>(pages, 2), v::FauUse::Arithmetic, 0xE0) == E::TwoPages);
  const v::Source mixed[] = {v::uniform_source(1, 0), v::special_source(0, 2, 0)};
  CHECK(v::check_fau(ArrayView<const v::Source>(mixed, 2), v::FauUse::Arithmetic, 0x90) == E::UniformAndSpecial);
  const v::Source specials[] = {v::special_source(3, 1, 0), v::special_source(3, 3, 0)};
  CHECK(v::check_fau(ArrayView<const v::Source>(specials, 2), v::FauUse::Arithmetic, 0x90) == E::TwoSpecials);
  const v::Source msg_special[] = {v::special_source(0, 2, 0)};
  CHECK(v::check_fau(ArrayView<const v::Source>(msg_special, 1), v::FauUse::Message, 0x90) == E::MessageSpecial);
  const v::Source msg_ok[] = {v::uniform_source(1, 0), v::special_source(0, 4, 0)};   // a uniform and fb_extent, both page 0
  CHECK(v::check_fau(ArrayView<const v::Source>(msg_ok, 2), v::FauUse::Message, 0x90) == E::None);
  // The 64-bit limit counts constants: a uniform word and two constants are too many; zero is free from v12.
  const v::Source three[] = {v::uniform_source(1, 0), v::constant_source(16), v::constant_source(17)};
  CHECK(v::check_fau(ArrayView<const v::Source>(three, 3), v::FauUse::Arithmetic, 0x90) == E::TooManyWords);
  const v::Source zero[] = {v::uniform_source(1, 0), v::uniform_source(1, 1), v::constant_source(0)};
  CHECK(v::check_fau(ArrayView<const v::Source>(zero, 3), v::FauUse::Arithmetic, 0xB0) == E::TooManyWords);
  CHECK(v::check_fau(ArrayView<const v::Source>(zero, 3), v::FauUse::Arithmetic, 0xC0) == E::None);
  v::Source wide = v::uniform_source(2, 0);
  wide.wide = true;
  const v::Source wide_and_constant[] = {wide, v::constant_source(16)};
  CHECK(v::check_fau(ArrayView<const v::Source>(wide_and_constant, 2), v::FauUse::Arithmetic, 0x90) == E::TooManyWords);
  CHECK(strcmp(v::fau_error_name(E::TwoPages), "two FAU pages") == 0);
}

std::string format(const Codec& codec, uint8_t arch, uint64_t word, Optional<table::Unit> unit) {
  DecodedWord d;
  if (codec.decode(word, arch, unit, &d) != CodecStatus::Ok) return "<no decode>";
  char buffer[256];
  TextWriter out(ArrayView<char>(buffer, sizeof(buffer)));
  if (!format_instruction(codec, arch, d, out)) return "<overflow>";
  return str(out.text());
}

void test_known() {
  const Codec valhall(table::kValhallTables);
  const Codec v15(table::kV15Tables);
  CHECK(format(valhall, 0x90, 0x0000C00000000000ULL, {}) == "NOP");
  CHECK(format(v15, 0xF8, 0x02A1000001E000C0ULL, {}) == "NOP");
  ParsedInstruction p = parse_instruction(valhall, 0x90, {}, view("NOP"));
  CHECK(p.error == ParseError::None && p.word == 0x0000C00000000000ULL);
  p = parse_instruction(valhall, 0x90, {}, view("NOP.end"));
  CHECK(p.error == ParseError::None && p.word == (0x0000C00000000000ULL | uint64_t{15} << 59));
  CHECK(format(valhall, 0x90, p.word, {}) == "NOP.end");
  p = parse_instruction(v15, 0xF8, {}, view("NOP.end"));
  CHECK(p.error == ParseError::None && p.word == (0x02A1000001E000C0ULL | uint64_t{15} << 58));
  // A byte load from a uniform address, with an offset: the FAU page comes from the operand (slot 40 is page 1).
  p = parse_instruction(valhall, 0x90, {}, view("LOAD.i8.slot0 @r4, u40.w0, #12"));
  CHECK(p.error == ParseError::None);
  if (p.error == ParseError::None) {
    CHECK(bits::field(p.word, 57, 2) == 1 && bits::field(p.word, 0, 8) == (0x80 | (8 << 1)) && bits::field(p.word, 8, 16) == 12);
    CHECK(bits::field(p.word, 40, 6) == 4);
    const std::string text = format(valhall, 0x90, p.word, {});
    const ParsedInstruction again = parse_instruction(valhall, 0x90, {}, StringView(text.data(), text.size()));
    CHECK(again.error == ParseError::None && again.word == p.word);
  } else {
    printf("  LOAD.i8: %s (%s)\n", parse_error_name(p.error), codec_status_name(p.codec));
  }
  // Refusals.
  CHECK(parse_instruction(valhall, 0x90, {}, view("FROB r0")).error == ParseError::UnknownMnemonic);
  CHECK(parse_instruction(valhall, 0x90, {}, view("NOP.sideways")).error == ParseError::BadModifier);
  CHECK(parse_instruction(valhall, 0x90, {}, view("NOP r1")).error == ParseError::OperandCount);
  CHECK(parse_instruction(valhall, 0x90, {}, view("LOAD.i8.slot0 @r4, u40.w0")).error == ParseError::OperandCount);
  CHECK(parse_instruction(valhall, 0x90, {}, view("LOAD.i8.slot0 @r4, q7, #12")).error == ParseError::BadOperand);
  CHECK(parse_instruction(valhall, 0x90, {}, view("LOAD.i8.slot0 @r4, u40.w0, #99999")).error == ParseError::NotEncodable);
  CHECK(parse_instruction(valhall, 0x90, {}, view("LOAD.i8.slot0 @r4, u40.w0, #12, r1")).error == ParseError::OperandCount);
  CHECK(parse_instruction(valhall, 0x90, {}, view("LOAD.i8.slot0 @r4, r70, #12")).error == ParseError::BadOperand);
  CHECK(parse_instruction(valhall, 0x90, {}, view("")).error == ParseError::UnknownMnemonic);
  // A text buffer too small is reported, never overrun.
  DecodedWord d;
  CHECK(valhall.decode(p.word, 0x90, {}, &d) == CodecStatus::Ok);
  char small[6];
  TextWriter tiny(ArrayView<char>(small, sizeof(small)));
  CHECK(!format_instruction(valhall, 0x90, d, tiny) && tiny.overflow() && tiny.text().size() == sizeof(small));
}

int64_t random_value(const Codec& codec, const table::Slot& s, uint8_t arch) {
  if (s.kind == Kind::Enum) {
    const table::EnumVersion* e = codec.enum_version(s.enum_name, arch);
    if (!e || e->count == 0) return 0;
    return codec.tables().enum_values[e->first + next_random() % e->count].value;
  }
  uint32_t width = s.width;
  if (width == 0) width = (s.kind == Kind::Source || s.kind == Kind::Source64) ? 9 : 12;
  int64_t value;
  if (s.kind == Kind::Int || s.kind == Kind::PcRelSigned) {
    value = bits::sign_extend(next_random(), width);
  } else {
    value = static_cast<int64_t>(next_random() & bits::ones(width));
    if (s.max != 0) value %= s.max + 1;
    if (s.align > 1) value -= value % s.align;
  }
  return static_cast<int64_t>(static_cast<uint64_t>(value) << s.shr);
}

bool user_slot(const table::Slot& s) {
  return s.role == Role::Field || s.role == Role::Virtual || s.role == Role::StateField ||
         (s.role == Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0);
}

struct Totals {
  uint32_t words = 0, texts = 0, truncations = 0;
};

void round_trip(const Codec& codec, const uint8_t* arches, uint32_t arch_count, bool per_unit, Totals* totals) {
  const table::TableSet& t = codec.tables();
  uint32_t reported = 0;
  for (uint32_t index = 0; index < codec.instruction_count(); ++index) {
    const table::Instruction& ins = t.instructions[index];
    for (uint32_t a = 0; a < arch_count; ++a) {
      const uint8_t arch = arches[a];
      if (!Codec::exists_on(ins, arch)) continue;
      for (uint32_t attempt = 0; attempt < 12; ++attempt) {
        int64_t values[kMaxSlots];
        codec.set_defaults(static_cast<uint16_t>(index), values);
        for (uint32_t i = 0; i < ins.slot_count; ++i) {
          const table::Slot& s = t.slot(ins, i);
          if (attempt > 0 && user_slot(s) && ((s.flags & table::kSlotHasDefault) == 0 || (next_random() & 1)))
            values[s.canon] = random_value(codec, s, arch);
        }
        uint64_t word = 0;
        if (codec.encode(static_cast<uint16_t>(index), arch, values, &word) != CodecStatus::Ok) continue;
        ++totals->words;
        const Optional<table::Unit> unit = per_unit ? Optional<table::Unit>(ins.unit) : Optional<table::Unit>();
        DecodedWord d;
        if (codec.decode(word, arch, unit, &d) != CodecStatus::Ok) continue;   // the codec test covers this
        char buffer[512];
        TextWriter out(ArrayView<char>(buffer, sizeof(buffer)));
        CHECK(format_instruction(codec, arch, d, out));
        const StringView text = out.text();
        const ParsedInstruction p = parse_instruction(codec, arch, unit, text);
        const uint64_t keep = ~t.instructions[d.index].ignore;
        const bool ok = p.error == ParseError::None && ((p.word ^ word) & keep) == 0;
        if (!ok && reported < 40) {
          ++reported;
          printf("  %s arch %02X: 0x%llX -> \"%s\" -> %s/%s 0x%llX\n", str(t.name(ins.name)).c_str(), arch, static_cast<unsigned long long>(word),
                 str(text).c_str(), parse_error_name(p.error), codec_status_name(p.codec), static_cast<unsigned long long>(p.word));
          if (getenv("MALI_TEXT_DEBUG")) {
            const table::Instruction& di = t.instructions[d.index];
            for (uint32_t i = 0; i < di.slot_count; ++i) {
              const table::Slot& s = t.slot(di, i);
              printf("    %s role %u = %lld / %lld\n", str(t.name(s.name)).c_str(), unsigned(s.role), (long long)d.values[s.canon],
                     p.index == d.index ? (long long)p.values[s.canon] : -999LL);
            }
          }
        }
        CHECK(ok);
        ++totals->texts;
        if (attempt == 3) {
          // Every truncation of the line is refused or read as something, and never read past.
          for (uint64_t n = 0; n < text.size(); ++n) {
            const ParsedInstruction q = parse_instruction(codec, arch, unit, text.substr(0, n));
            (void)q;
            ++totals->truncations;
          }
        }
      }
    }
  }
}

}  // namespace

int main() {
  test_sources();
  test_flow();
  test_fau();
  test_known();

  Totals bifrost, valhall, v15;
  static const uint8_t kBifrost[] = {0x61, 0x62, 0x70, 0x72, 0x74};
  static const uint8_t kValhall[] = {0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0};
  static const uint8_t kV15[] = {0xF8, 0xFE};
  round_trip(Codec(table::kBifrostTables), kBifrost, sizeof(kBifrost), true, &bifrost);
  round_trip(Codec(table::kValhallTables), kValhall, sizeof(kValhall), false, &valhall);
  round_trip(Codec(table::kV15Tables), kV15, sizeof(kV15), false, &v15);
  printf("Bifrost: %u words, %u texts round-tripped, %u truncations\n", bifrost.words, bifrost.texts, bifrost.truncations);
  printf("Valhall: %u words, %u texts round-tripped, %u truncations\n", valhall.words, valhall.texts, valhall.truncations);
  printf("v15: %u words, %u texts round-tripped, %u truncations\n", v15.words, v15.texts, v15.truncations);
  CHECK(bifrost.texts > 1000 && valhall.texts > 1000 && v15.texts > 1000);

  if (g_failed) {
    printf("MaliIsaTextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaTextTest: all passed\n");
  return 0;
}
