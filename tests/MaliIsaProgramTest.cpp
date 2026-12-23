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

// Host test of the Valhall and v15 program layer (MaliIsaValhallProgram.*, MaliIsaValhallAsm.*) against docs/Hardware/Arm/MaliShaderIsa.md
// sections 4, 9.1, 9.3, 9.7 to 9.9 and 16:
//
//   - analyze() on every instruction of both tables (staging counts, slots, destinations), the NOP carrier, field edits;
//   - validate_instruction(): each refusal (registers, pairs, v15 raw sources, special values, FAU limits, slots, LD_PKA lanes);
//   - resource handles, folded tables, the LD_VAR_BUF offset limit; the program layout and placement rules;
//   - the dependency pass on hand-written programs (exact flows and NOPs), on the blend call sequence, and on thousands of random programs with
//     branches and loops, each checked by the independent scoreboard model of tests/FakeMaliIsaScoreboard.hpp;
//   - its failure paths: allocation failure at every index (the input left as it was, nothing leaked), undecodable words, bad targets, offsets out
//     of range, a split of the blend return address and its jump;
//   - the program assembler and disassembler: labels, round trips, every refusal, every truncation of a program text.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaScoreboard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallAsm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"

using namespace hardware::mali_isa;
namespace v = hardware::mali_isa::valhall;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const Codec kValhall(table::kValhallTables);
const Codec kV15(table::kV15Tables);

uint64_t g_seed = 0xD1B54A32D192ED03ULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

std::string str(StringView s) { return std::string(s.data(), s.size()); }
StringView view(const char* s) { return StringView(s, strlen(s)); }
StringView view(const std::string& s) { return StringView(s.data(), s.size()); }

const Codec& codec_for(uint8_t arch) { return v::is_v15(arch) ? kV15 : kValhall; }

uint64_t asm1(uint8_t arch, const char* text) {
  const Optional<uint64_t> w = v::assemble_one(codec_for(arch), arch, view(text));
  if (!w.has_value()) {
    const ParsedInstruction p = parse_instruction(codec_for(arch), arch, Optional<table::Unit>(), view(text));
    printf("  does not assemble on %02X: %s (%s, %s)\n", arch, text, parse_error_name(p.error), codec_status_name(p.codec));
  }
  CHECK(w.has_value());
  return w.has_value() ? w.value() : 0;
}

std::string disasm(uint8_t arch, uint64_t word) {
  DecodedWord d;
  if (codec_for(arch).decode(word, arch, Optional<table::Unit>(), &d) != CodecStatus::Ok) return "?";
  char buffer[256];
  TextWriter out(ArrayView<char>(buffer, sizeof(buffer)));
  if (!format_instruction(codec_for(arch), arch, d, out)) return "?";
  return str(out.text());
}

std::string program_text(uint8_t arch, drivertest::DmaArena& arena, const List<v::ProgramItem>& items) {
  std::vector<uint64_t> words;
  for (const v::ProgramItem& i : items) words.push_back(i.word);
  static char buffer[1 << 16];
  TextWriter out(ArrayView<char>(buffer, sizeof(buffer)));
  if (!v::disassemble_program(codec_for(arch), arch, arena, ArrayView<const uint64_t>(words.data(), words.size()), out)) return "?";
  return str(out.text());
}

bool user_slot(const table::Slot& s) {
  return s.role == table::Role::Field || s.role == table::Role::Virtual || s.role == table::Role::StateField ||
         (s.role == table::Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0);
}

int64_t random_value(const Codec& codec, const table::Slot& s, uint8_t arch) {
  if (s.kind == table::Kind::Enum) {
    const table::EnumVersion* e = codec.enum_version(s.enum_name, arch);
    if (!e || e->count == 0) return 0;
    return codec.tables().enum_values[e->first + next_random() % e->count].value;
  }
  uint32_t width = s.width;
  if (width == 0) width = (s.kind == table::Kind::Source || s.kind == table::Kind::Source64) ? 9 : 12;
  int64_t value;
  if (s.kind == table::Kind::Int || s.kind == table::Kind::PcRelSigned) {
    value = bits::sign_extend(next_random(), width);
  } else {
    value = static_cast<int64_t>(next_random() & bits::ones(width));
    if (s.max != 0) value %= s.max + 1;
    if (s.align > 1) value -= value % s.align;
  }
  return static_cast<int64_t>(static_cast<uint64_t>(value) << s.shr);
}

// ---- analyze() over every instruction of both tables

void test_analyze_sweep() {
  const uint8_t valhall_arches[] = {0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0};
  const uint8_t v15_arches[] = {0xF0};
  struct Set {
    const Codec* codec;
    const uint8_t* arches;
    uint32_t count;
  } sets[] = {{&kValhall, valhall_arches, 6}, {&kV15, v15_arches, 1}};
  uint32_t analyzed = 0, messages = 0, staged = 0;
  for (const Set& set : sets) {
    const table::TableSet& t = set.codec->tables();
    for (uint16_t index = 0; index < set.codec->instruction_count(); ++index) {
      const table::Instruction& ins = t.instructions[index];
      for (uint32_t a = 0; a < set.count; ++a) {
        const uint8_t arch = set.arches[a];
        if (!Codec::exists_on(ins, arch)) continue;
        for (uint32_t attempt = 0; attempt < 12; ++attempt) {
          int64_t values[kMaxSlots];
          set.codec->set_defaults(index, values);
          for (uint32_t i = 0; i < ins.slot_count; ++i) {
            const table::Slot& s = t.slot(ins, i);
            if (user_slot(s) && (attempt > 0 || (s.flags & table::kSlotHasDefault) == 0)) values[s.canon] = random_value(*set.codec, s, arch);
          }
          uint64_t word = 0;
          if (set.codec->encode(index, arch, values, &word) != CodecStatus::Ok) continue;
          v::InstructionInfo info;
          CHECK(v::analyze(*set.codec, arch, word, &info));
          ++analyzed;
          const table::Instruction& found = t.instructions[info.index];
          CHECK(info.message == (found.unit == table::Unit::Msg));
          messages += info.message;
          bool has_read = false, has_write = false, has_dest = false;
          for (uint32_t k = 0; k < found.operand_count; ++k) {
            const table::OperandKind kind = t.operands[found.operand_first + k].kind;
            has_read = has_read || kind == table::OperandKind::StagingRead;
            has_write = has_write || kind == table::OperandKind::StagingWrite;
            has_dest = has_dest || kind == table::OperandKind::Dest;
          }
          // Every staging operand has a count from 1 to 8 (sr_count, the texture form, LD_MULTI's up to 64 words).
          if (has_read) CHECK(info.staging_read.count >= 1 && info.staging_read.count <= 64);
          if (has_write) CHECK(info.staging_write.count >= 1 && info.staging_write.count <= 64);
          if (!has_read) CHECK(info.staging_read.count == 0);
          if (has_dest) CHECK(info.dest.count == 1 || info.dest.count == 2);
          staged += has_read || has_write;
          // Message instructions with a slot field have slots 0, 1, 2 or 7.
          if (info.message_slot != v::kNoMessageSlot) CHECK(info.message_slot <= 2 || info.message_slot == 7);
          if (info.role == v::Role::Barrier) CHECK(info.message_slot == 7 && !info.slot_assignable);
          if (info.role == v::Role::Atest || info.role == v::Role::ZsEmit) CHECK(info.message_slot == 0 && !info.slot_assignable);
          // v9 to v14: no result means write width 3 (section 9.1), and the validator agrees with the tables.
          if (!v::is_v15(arch) && !has_read && !has_write && !has_dest && !set.codec->slot_named(info.index, "staging_register_control_32").has_value())
            CHECK(bits::field(word, 46, 2) == 3);
          const v::InstructionCheck check = v::validate_instruction(*set.codec, arch, word);
          CHECK(check.error != v::InstructionError::NotDecodable && check.error != v::InstructionError::DestinationByte &&
                check.error != v::InstructionError::MessageSlot);
        }
      }
    }
  }
  printf("analyze: %u words (%u messages, %u with staging registers)\n", analyzed, messages, staged);
  CHECK(analyzed > 3000 && messages > 500 && staged > 400);
}

void test_analyze_known() {
  v::InstructionInfo info;
  // TEX_SINGLE 2D with an explicit LOD writing rgba: sr_count 3 (2 coordinates + LOD), 4 registers written.
  const uint64_t tex = asm1(0x90, "TEX_SINGLE.slot1.tex2d.dst32.explicit @r4, @r8, r10");
  CHECK(v::analyze(kValhall, 0x90, tex, &info));
  CHECK(info.message && info.message_slot == 1 && info.slot_assignable);
  CHECK(info.staging_read.first == 8 && info.staging_read.count == 3);
  CHECK(info.staging_write.first == 4 && info.staging_write.count == 4);
  CHECK(info.source_count == 1 && info.sources[0].wide && info.sources[0].index == 10);
  CHECK(!info.needs_helpers);
  const uint64_t tex_implicit = asm1(0x90, "TEX_SINGLE.slot1.tex2d.dst32.computed @r4, @r8, r10");
  CHECK(v::analyze(kValhall, 0x90, tex_implicit, &info) && info.needs_helpers && info.staging_read.count == 2);
  // Texture sr_count 0 means 8 (v11 and later reach it): a 3D array lookup with offset, compare and gradient descriptor: 3 + 1 + 1 + 1 + 2 = 8.
  const uint64_t tex8 = asm1(0xB0, "TEX_SINGLE.slot0.tex3d.dst32.array.texel_offset.compare.grdesc @r0, @r8, r10");
  CHECK(bits::field(tex8, 33, 3) == 0);
  CHECK(v::analyze(kValhall, 0xB0, tex8, &info) && info.staging_read.count == 8);
  CHECK(v::validate_instruction(kValhall, 0xB0, tex8).error == v::InstructionError::None);
  CHECK(v::validate_instruction(kValhall, 0xB0, asm1(0xB0, "TEX_SINGLE.slot0.tex3d.dst32.array.texel_offset.compare.grdesc @r0, @r57, r10")).error ==
        v::InstructionError::RegisterRange);   // r57 to r64
  // A 64-bit destination.
  CHECK(v::analyze(kValhall, 0x90, asm1(0x90, "IADD.u64 r6, r2, r4"), &info) && info.dest.first == 6 && info.dest.count == 2);
  CHECK(info.sources[0].wide && info.sources[1].wide);
  // ATOM_RETURN-style read and write ranges of different sizes (ACMPXCHG.i32: reads 2, writes 1).
  CHECK(v::analyze(kValhall, 0x90, asm1(0x90, "ACMPXCHG.i32.slot2 @r3, @r4, r10, #0"), &info));
  CHECK(info.staging_read.first == 4 && info.staging_read.count == 2 && info.staging_write.first == 3 && info.staging_write.count == 1);
  // Varying loads.
  CHECK(v::analyze(kValhall, 0x90, asm1(0x90, "LD_VAR_IMM.slot0.v4.f32.center.store @r0, r61, #0, #0"), &info));
  CHECK(info.varying_load && info.updates_varying && info.staging_write.count == 4);
  CHECK(v::analyze(kValhall, 0x90, asm1(0x90, "LD_VAR_IMM.slot0.v4.f32.center.retrieve @r0, r61, #0, #0"), &info));
  CHECK(info.varying_load && !info.updates_varying);
  // Roles and labels.
  CHECK(v::analyze(kValhall, 0x90, asm1(0x90, "BRANCH r0, #-16"), &info) && info.role == v::Role::Branch && info.has_label && info.label_bytes == -16);
  CHECK(v::analyze(kValhall, 0x90, asm1(0x90, "BARRIER"), &info) && info.role == v::Role::Barrier && info.message_slot == 7);
  // v15: 128 registers, slot 7 coded as 3.
  CHECK(v::analyze(kV15, 0xF0, asm1(0xF0, "BARRIER"), &info) && info.message_slot == 7);
  CHECK(v::analyze(kV15, 0xF0, asm1(0xF0, "IADD_IMM.i32 r120, r100, #5"), &info) && info.dest.first == 120 && info.sources[0].index == 100);
  CHECK(!v::analyze(kValhall, 0x90, 0, &info));
}

void test_nop_and_fields() {
  for (uint8_t arch : {uint8_t{0x90}, uint8_t{0xA0}, uint8_t{0xE0}, uint8_t{0xF0}}) {
    const Codec& c = codec_for(arch);
    for (uint8_t f = 0; f < 16; ++f) {
      const uint64_t nop = v::nop_word(arch, f);
      v::InstructionInfo info;
      if (!v::flow_exists(f, arch)) continue;
      CHECK(v::analyze(c, arch, nop, &info) && info.role == v::Role::Nop && info.flow == f);
      // The same word as the assembler makes.
      const Optional<uint64_t> again = v::with_flow(c, arch, v::nop_word(arch, 0), f);
      CHECK(again.has_value() && again.value() == nop);
    }
  }
  CHECK(v::nop_word(0x90, 0) == 0x0000C00000000000ULL);
  CHECK(v::nop_word(0xF0, 0) == 0x02A1000001E000C0ULL);
  CHECK(v::nop_word(0x90, 15) == (0x0000C00000000000ULL | (15ULL << 59)));
  // Field edits refuse what does not encode.
  const uint64_t mov = asm1(0x90, "MOV_IMM.i32 r1, #7");
  CHECK(!v::with_field(kValhall, 0x90, mov, "no_such_field", 1).has_value());
  CHECK(!v::with_field(kValhall, 0x90, mov, "dest_register_index", 64).has_value());
  CHECK(v::with_field(kValhall, 0x90, mov, "dest_register_index", 63).has_value());
  CHECK(!v::with_flow(kValhall, 0x90, mov, 11).has_value());   // reserved
  CHECK(!v::with_flow(kValhall, 0x90, mov, 12).has_value());   // wait-resource only from v10
  CHECK(v::with_flow(kValhall, 0xA0, asm1(0xA0, "MOV_IMM.i32 r1, #7"), 12).has_value());
  CHECK(!v::with_flow(kValhall, 0x90, 0, 1).has_value());
}

void test_validate() {
  auto err = [](uint8_t arch, const char* text, uint32_t registers = 0) {
    return v::validate_instruction(codec_for(arch), arch, asm1(arch, text), registers).error;
  };
  CHECK(err(0x90, "IADD.s32 r1, r2, r3") == v::InstructionError::None);
  CHECK(v::validate_instruction(kValhall, 0x90, 0).error == v::InstructionError::NotDecodable);
  // 32 registers per thread: r0 to r15 and r48 to r63.
  CHECK(err(0x90, "IADD.s32 r16, r2, r3", 32) == v::InstructionError::RegisterRange);
  CHECK(err(0x90, "IADD.s32 r1, r47, r3", 32) == v::InstructionError::RegisterRange);
  CHECK(err(0x90, "IADD.s32 r48, r15, r63", 32) == v::InstructionError::None);
  CHECK(err(0x90, "STORE.i128.slot0 @r14, r0, #0", 32) == v::InstructionError::RegisterRange);   // r14 to r17
  CHECK(err(0x90, "STORE.i128.slot0 @r60, r0, #0") == v::InstructionError::None);                // r60 to r63 fits, r61 does not
  CHECK(err(0x90, "STORE.i128.slot0 @r61, r0, #0") == v::InstructionError::RegisterRange);
  CHECK(err(0xF0, "IADD.s32 r100, r2, r3", 96) == v::InstructionError::RegisterRange);
  CHECK(err(0xF0, "IADD.s32 r95, r2, r3", 96) == v::InstructionError::None);
  // 64-bit operands in register pairs.
  CHECK(err(0x90, "IADD.u64 r6, r3, r4") == v::InstructionError::OddRegisterPair);
  CHECK(err(0x90, "LOAD.i32.slot0 @r1, r5, #0") == v::InstructionError::OddRegisterPair);
  // v15 values without a known coding.
  CHECK(err(0xF0, "IADD.s32 r1, raw0x140, r3") == v::InstructionError::UnknownSource);
  // Special values per architecture: prepass_state from v13.
  CHECK(err(0xC0, "MOV.i32 r1, prepass_state.w0") == v::InstructionError::BadSpecial);
  CHECK(err(0xD0, "MOV.i32 r1, prepass_state.w0") == v::InstructionError::None);
  CHECK(err(0x90, "MOV.i32 r1, s0_0.w0") == v::InstructionError::BadSpecial);
  // FAU limits.
  v::InstructionCheck c = v::validate_instruction(kValhall, 0x90, asm1(0x90, "IADD.s32 r1, u2.w0, u3.w0"));
  CHECK(c.error == v::InstructionError::Fau && c.fau == v::FauError::TwoUniformSlots);
  c = v::validate_instruction(kValhall, 0xE0, asm1(0xE0, "IADD.s32 r1, u2.w0, u3.w0"));
  CHECK(c.error == v::InstructionError::None);   // v14: different slots of one page
  c = v::validate_instruction(kValhall, 0x90, asm1(0x90, "IADD.s32 r1, u2.w0, fb_extent.w0"));
  CHECK(c.error == v::InstructionError::Fau && c.fau == v::FauError::UniformAndSpecial);
  c = v::validate_instruction(kValhall, 0x90, asm1(0x90, "LOAD.i32.slot0 @r1, lane_id.w0, #0"));
  CHECK(c.error == v::InstructionError::Fau && c.fau == v::FauError::MessageSpecial);
  // LD_PKA lanes b1 and b3 (hardware bug); b0 and b2 are fine.
  CHECK(err(0x90, "LD_PKA.i8.slot0.b1 @r1, r2, r3") == v::InstructionError::HardwareBug);
  CHECK(err(0x90, "LD_PKA.i8.slot0.b3 @r1, r2, r3") == v::InstructionError::HardwareBug);
  CHECK(err(0x90, "LD_PKA.i8.slot0.b2 @r1, r2, r3") == v::InstructionError::None);
  // A destination byte other than 0xC0 on an instruction without a result does not even decode.
  CHECK(v::validate_instruction(kValhall, 0x90, v::nop_word(0x90, 0) & ~(3ULL << 46)).error == v::InstructionError::NotDecodable);
  for (uint32_t e = 0; e <= 10; ++e) CHECK(v::instruction_error_name(static_cast<v::InstructionError>(e))[0] != 0);
}

void test_resources() {
  CHECK(v::resource_handle(61, 0).value() == 0x3D000000u);
  CHECK(v::resource_handle(0, 0xFFFFFF).value() == 0x00FFFFFFu);
  CHECK(!v::resource_handle(64, 0).has_value() && !v::resource_handle(1, 0x1000000).has_value());
  CHECK(v::handle_table(0x3D000005u) == 61 && v::handle_index(0x3D000005u) == 5);
  for (uint32_t table = 0; table < 70; ++table) {
    const Optional<uint8_t> f = v::fold_table(table);
    CHECK(f.has_value() == (table < 12 || (table >= 60 && table < 64)));
    if (f.has_value()) CHECK(f.value() < 16 && v::unfold_table(f.value()) == table);
  }
  CHECK(v::fold_table(61).value() == 13);
  CHECK(v::ld_var_buf_offset_fits(255, 0xA0) && !v::ld_var_buf_offset_fits(256, 0xA0));
  CHECK(v::ld_var_buf_offset_fits(2047, 0xB0) && !v::ld_var_buf_offset_fits(2048, 0xB0));
  // The limits are the instruction's field: 255 encodes on v10, 256 does not; 2047 on v11.
  CHECK(parse_instruction(kValhall, 0xA0, Optional<table::Unit>(), view("LD_VAR_BUF_IMM.f32.slot0.v4.src_f32.center.store @r0, r61, #255")).error ==
        ParseError::None);
  CHECK(parse_instruction(kValhall, 0xA0, Optional<table::Unit>(), view("LD_VAR_BUF_IMM.f32.slot0.v4.src_f32.center.store @r0, r61, #256")).error !=
        ParseError::None);
  CHECK(parse_instruction(kValhall, 0xB0, Optional<table::Unit>(), view("LD_VAR_BUF_IMM.f32.slot0.v4.src_f32.center.store @r0, r61, #2047")).error ==
        ParseError::None);
}

void test_layout(drivertest::DmaArena& arena) {
  List<uint8_t> out(arena);
  v::ProgramLayout layout;
  // Empty stays empty.
  CHECK(v::layout_program(ArrayView<const uint64_t>(), ArrayView<const uint8_t>(), out, &layout) == v::LayoutError::None);
  CHECK(out.count() == 0 && layout.total_bytes == 0);
  const uint8_t pool_bytes[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  CHECK(v::layout_program(ArrayView<const uint64_t>(), ArrayView<const uint8_t>(pool_bytes, 12), out, &layout) == v::LayoutError::PoolWithoutCode);
  const uint64_t zeros[3] = {0, 0, 0};
  CHECK(v::layout_program(ArrayView<const uint64_t>(zeros, 3), ArrayView<const uint8_t>(), out, &layout) == v::LayoutError::AllZero);
  // Sizes: at least 16 zero bytes after the end, a multiple of 128.
  for (uint32_t n = 1; n <= 40; ++n) {
    std::vector<uint64_t> words(n, v::nop_word(0x90, 0));
    words.back() = v::nop_word(0x90, 15);
    CHECK(v::layout_program(ArrayView<const uint64_t>(words.data(), n), ArrayView<const uint8_t>(), out, &layout) == v::LayoutError::None);
    CHECK(layout.code_bytes == n * 8 && layout.total_bytes % 128 == 0 && layout.total_bytes >= n * 8 + 16 && layout.total_bytes < n * 8 + 16 + 128);
    CHECK(out.count() == layout.total_bytes);
    uint64_t first = 0;
    for (uint32_t b = 0; b < 8; ++b) first |= uint64_t{out[b]} << (8 * b);
    CHECK(first == words[0]);   // little-endian
    for (uint64_t b = n * 8; b < out.count(); ++b) CHECK(out[b] == 0);
    // With a constant pool: at the first 128-byte boundary at or after the code plus 8 bytes.
    CHECK(v::layout_program(ArrayView<const uint64_t>(words.data(), n), ArrayView<const uint8_t>(pool_bytes, 12), out, &layout) == v::LayoutError::None);
    CHECK(layout.pool_offset == ((n * 8 + 8 + 127) / 128) * 128 && layout.pool_offset == v::constant_pool_offset(n));
    CHECK(layout.total_bytes % 128 == 0 && layout.total_bytes >= layout.pool_offset + 12 + 16);
    CHECK(out[layout.pool_offset] == 1 && out[layout.pool_offset + 11] == 12 && out[layout.pool_offset + 12] == 0);
  }
  // 15 instructions end at 120: 120 + 8 = 128 is the boundary itself. 16 end at 128: the pool goes to 256.
  CHECK(v::constant_pool_offset(15) == 128 && v::constant_pool_offset(16) == 256 && v::constant_pool_offset(0) == 128);
  CHECK(v::pool_pc_offset(0, 128) == 120 && v::pool_pc_offset(15, 128) == 0);
  // Out of memory: nothing allocated is left behind.
  const uint64_t live = arena.live_heap_allocations();
  {
    List<uint8_t> fresh(arena);
    arena.fail_after(0);
    const uint64_t one = v::nop_word(0x90, 15);
    CHECK(v::layout_program(ArrayView<const uint64_t>(&one, 1), ArrayView<const uint8_t>(), fresh, &layout) == v::LayoutError::OutOfMemory);
    arena.clear_failures();
  }
  CHECK(arena.live_heap_allocations() == live);
  // Placement.
  CHECK(v::placement_ok(0x1000, 256, false) && !v::placement_ok(0x1010, 256, false) && v::placement_ok(0x1010, 256, true));
  CHECK(!v::placement_ok(0x1008, 256, true));
  CHECK(!v::placement_ok(0xFFFFFF80ULL, 256, false));    // crosses 4 GiB
  CHECK(v::placement_ok(0xFFFFFF00ULL, 256, false));
  CHECK(v::placement_ok(0x1FFFFFF00ULL, 256, false) && !v::placement_ok(0xFFFFFFFFFFFFFF80ULL, 256, false));
  CHECK(v::same_4gib_region(0x100001000ULL, 0x1FFFFFFF0ULL) && !v::same_4gib_region(0xFFFFF000ULL, 0x100000000ULL));
  for (uint32_t e = 0; e < 5; ++e) CHECK(v::layout_error_name(static_cast<v::LayoutError>(e))[0] != 0);
}

// ---- the dependency pass

struct Program {
  uint8_t arch;
  List<v::ProgramItem> items;
  Program(uint8_t a, drivertest::DmaArena& arena) : arch(a), items(arena) {}
  uint32_t add(const char* text, uint32_t target = v::kNoTarget, uint8_t flags = 0) {
    CHECK(items.push_back(v::ProgramItem{asm1(arch, text), target, flags}));
    return static_cast<uint32_t>(items.count() - 1);
  }
};

std::vector<uint64_t> words_of(const List<v::ProgramItem>& items) {
  std::vector<uint64_t> w;
  for (const v::ProgramItem& i : items) w.push_back(i.word);
  return w;
}
std::vector<uint8_t> flags_of(const List<v::ProgramItem>& items) {
  std::vector<uint8_t> f;
  for (const v::ProgramItem& i : items) f.push_back(i.flags);
  return f;
}

uint8_t flow_at(const Program& p, uint32_t i) {
  v::InstructionInfo info;
  if (i >= p.items.count()) return 0xFE;
  return v::analyze(codec_for(p.arch), p.arch, p.items[i].word, &info) ? info.flow : 0xFF;
}

void expect_model_clean(const Program& p, const v::ScheduleOptions& options, uint32_t walks = 64) {
  maliisatest::ScoreboardModel model(codec_for(p.arch), p.arch);
  model.fragment = options.fragment;
  model.blend_shader = options.blend_shader;
  model.run(words_of(p.items), flags_of(p.items), walks, next_random());
  for (const std::string& line : model.violations) printf("  model: %s\n", line.c_str());
  CHECK(model.violations.empty());
  CHECK(model.walks_ended > 0);
}

void test_schedule_compute(drivertest::DmaArena& arena) {
  // Section 18 step 3 and 5: load, use, store, end.
  Program p(0x90, arena);
  p.add("LOAD.i32.slot0 @r0, u0.w0, #0");
  p.add("LOAD.i32.slot0 @r1, u0.w0, #4");
  p.add("IADD.s32 r2, r0, r1");
  p.add("STORE.i32.slot0 @r2, u1.w0, #0");
  v::ScheduleOptions options;
  v::ScheduleStats stats;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, p.items, options, &stats) == v::ProgramError::None);
  CHECK(p.items.count() == 4 && stats.nops == 0);
  // The loads take slots 0 and 1; the add waits for both; the store takes slot 2 and ends the program.
  CHECK(disasm(0x90, p.items[0].word) == "LOAD.i32.slot0 @r0, u0.w0, #0");
  CHECK(disasm(0x90, p.items[1].word) == "LOAD.i32.slot1 @r1, u0.w0, #4");
  CHECK(flow_at(p, 2) == v::flow::kWait01);
  CHECK(flow_at(p, 3) == v::flow::kEnd);
  CHECK(disasm(0x90, p.items[3].word) == "STORE.i32.slot2.end @r2, u1.w0, #0");
  expect_model_clean(p, options);

  // Without slot assignment the words keep their slots: both loads on slot 0, the add waits for slot 0 only.
  Program q(0x90, arena);
  q.add("LOAD.i32.slot0 @r0, u0.w0, #0");
  q.add("LOAD.i32.slot0 @r1, u0.w0, #4");
  q.add("IADD.s32 r2, r0, r1");
  q.add("IADD.s32 r3, r2, r2");
  options.assign_slots = false;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, q.items, options) == v::ProgramError::None);
  CHECK(flow_at(q, 2) == v::flow::kWait0 && flow_at(q, 3) == v::flow::kEnd);
  expect_model_clean(q, options);

  // Write after write: an ALU write to a register a pending load will write waits for it.
  Program w(0x90, arena);
  w.add("LOAD.i32.slot0 @r0, u0.w0, #0");
  w.add("MOV_IMM.i32 r0, #5");
  options.assign_slots = true;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, w.items, options) == v::ProgramError::None);
  CHECK(flow_at(w, 1) == v::flow::kEnd);   // end implies the wait (and combines with it)
  Program w2(0x90, arena);
  w2.add("LOAD.i32.slot0 @r0, u0.w0, #0");
  w2.add("MOV_IMM.i32 r0, #5");
  w2.add("MOV_IMM.i32 r1, #5");
  CHECK(v::schedule_flow(kValhall, 0x90, arena, w2.items, options) == v::ProgramError::None);
  CHECK(flow_at(w2, 1) == v::flow::kWait0 && flow_at(w2, 2) == v::flow::kEnd);
  expect_model_clean(w2, options);

  // An empty program stays empty: no NOP.end.
  List<v::ProgramItem> empty(arena);
  CHECK(v::schedule_flow(kValhall, 0x90, arena, empty, options) == v::ProgramError::None && empty.count() == 0);
}

void test_schedule_barrier(drivertest::DmaArena& arena) {
  Program p(0x90, arena);
  p.add("LOAD.i32.slot0 @r0, u0.w0, #0");
  p.add("LOAD.i32.slot0 @r1, u0.w0, #4");
  p.add("BARRIER");
  p.add("IADD.s32 r2, r0, r1");
  v::ScheduleOptions options;
  v::ScheduleStats stats;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, p.items, options, &stats) == v::ProgramError::None);
  // LOAD (slot 0), LOAD (slot 1), NOP.wait01 (the instruction before BARRIER waits for both), BARRIER, IADD.wait (flow 9), and the end on it? No:
  // flow 9 and end do not combine (end does not wait for slot 7), so a NOP.end follows.
  CHECK(p.items.count() == 6 && stats.nops == 2);
  CHECK(flow_at(p, 2) == v::flow::kWait01 && v::InstructionInfo().role == v::Role::Other);
  v::InstructionInfo info;
  CHECK(v::analyze(kValhall, 0x90, p.items[2].word, &info) && info.role == v::Role::Nop);
  CHECK(flow_at(p, 3) == v::flow::kNone && flow_at(p, 4) == v::flow::kWaitAll && flow_at(p, 5) == v::flow::kEnd);
  expect_model_clean(p, options);
}

void test_schedule_fragment(drivertest::DmaArena& arena) {
  for (uint8_t arch : {uint8_t{0x90}, uint8_t{0xB0}, uint8_t{0xD0}, uint8_t{0xE0}, uint8_t{0xF0}}) {
    Program p(arch, arena);
    p.add("LD_VAR_IMM.slot0.v4.f32.center.store @r0, r61, #0, #0");
    p.add("LD_VAR_IMM.slot0.v2.f32.center.store @r8, r61, #1, #0");
    p.add("TEX_SINGLE.slot0.tex2d.dst32.computed @r4, @r8, u2.w0");
    p.add("FMA.f32 r0, r0, r4, r1");
    p.add("ATEST @r60, r60, 0x3F800000, atest_datum.w0");
    v::ProgramError e = v::append_blend_call(codec_for(arch), arch, p.items, v::BlendCall{0, view("f32"), 0, v::register_source(60), true});
    CHECK(e == v::ProgramError::None);
    v::ScheduleOptions options;
    options.fragment = true;
    v::ScheduleStats stats;
    e = v::schedule_flow(codec_for(arch), arch, arena, p.items, options, &stats);
    if (e != v::ProgramError::None) printf("  arch %02X: %s\n", arch, v::program_error_name(e));
    CHECK(e == v::ProgramError::None);
    expect_model_clean(p, options);
    if (arch == 0x90) {
      const std::string text = program_text(arch, arena, p.items);
      printf("%s", text.c_str());
      // The second varying load updates the state: it waits for the first. The texture reads r8, r9 of the second: it waits on that slot.
      CHECK(flow_at(p, 1) == v::flow::kWait0);
    }
  }
}

void test_schedule_blend_call(drivertest::DmaArena& arena) {
  for (uint8_t arch : {uint8_t{0x90}, uint8_t{0xA0}, uint8_t{0xB0}, uint8_t{0xC0}, uint8_t{0xD0}, uint8_t{0xE0}, uint8_t{0xF0}}) {
    for (bool last : {false, true}) {
      Program p(arch, arena);
      p.add("MOV_IMM.i32 r0, #0x3F800000");
      p.add("MOV_IMM.i32 r1, #0");
      p.add("MOV_IMM.i32 r2, #0");
      p.add("MOV_IMM.i32 r3, #0x3F800000");
      const v::ProgramError e = v::append_blend_call(codec_for(arch), arch, p.items, v::BlendCall{0, view("f32"), 3, v::register_source(60), last});
      if (e != v::ProgramError::None) printf("  blend call on %02X: %s\n", arch, v::program_error_name(e));
      CHECK(e == v::ProgramError::None);
      if (!last) p.add("MOV_IMM.i32 r20, #1");
      CHECK(p.items[4].target == 7);
      CHECK(p.items[5].target == (last ? v::kNoTarget : 7) && (p.items[6].flags & v::kItemUniform) != 0);
      CHECK(((p.items[6].flags & v::kItemTailCall) != 0) == last);
      v::ScheduleOptions options;
      CHECK(v::schedule_flow(codec_for(arch), arch, arena, p.items, options) == v::ProgramError::None);
      // MOV, MOV, MOV, MOV.wait (flow 9 before BLEND), BLEND, IADD_IMM/MOV_IMM r48, JUMP, then the continuation.
      CHECK(flow_at(p, 3) == v::flow::kWaitAll);
      v::InstructionInfo blend, link, jump;
      CHECK(v::analyze(codec_for(arch), arch, p.items[4].word, &blend) && blend.role == v::Role::Blend);
      CHECK(blend.label_bytes == 16 && blend.staging_read.first == 0 && blend.staging_read.count == 4);
      CHECK(blend.sources[0].kind == v::SourceKind::Special && blend.sources[0].index == 8 + 3 && blend.sources[0].word == 0);
      CHECK(blend.sources[1].kind == v::SourceKind::Register && blend.sources[1].index == 60);
      CHECK(v::analyze(codec_for(arch), arch, p.items[5].word, &link) && link.dest.first == 48);
      if (last) {
        CHECK(disasm(arch, p.items[5].word).rfind("MOV_IMM.i32 r48, #0", 0) == 0);
      } else {
        // ADR: IADD_IMM of the program counter (page 3 index 15) plus 8.
        CHECK(link.has_label && link.label_bytes == 8 && link.fau_page == 3);
        if (disasm(arch, p.items[5].word) != "ADR r48, #8") printf("  %02X: %s\n", arch, disasm(arch, p.items[5].word).c_str());
        CHECK(disasm(arch, p.items[5].word) == "ADR r48, #8");
        CHECK(bits::field(p.items[5].word, 0, 8) == 0xFE);
      }
      CHECK(v::analyze(codec_for(arch), arch, p.items[6].word, &jump) && jump.role == v::Role::Jump);
      CHECK(jump.sources[1].kind == v::SourceKind::Special && jump.sources[1].index == 8 + 3 && jump.sources[1].word == 1);
      CHECK(jump.sources[0].kind == v::SourceKind::Constant && jump.sources[0].index == 0);
      CHECK(disasm(arch, p.items[6].word).find(".not") != std::string::npos);
      // The fixed-function path continues past the call; with `last` that is a NOP.end.
      CHECK(p.items.count() == 8);
      CHECK(flow_at(p, 7) == v::flow::kEnd);
      expect_model_clean(p, options);
    }
  }
  // A blend shader: no wait before BLEND (the caller waited).
  Program b(0x90, arena);
  b.add("MOV_IMM.i32 r0, #0");
  CHECK(v::append_blend_call(kValhall, 0x90, b.items, v::BlendCall{0, view("f16"), 0, v::register_source(60), false}) == v::ProgramError::None);
  b.add("NOP");
  v::ScheduleOptions options;
  options.blend_shader = true;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, b.items, options) == v::ProgramError::None);
  CHECK(flow_at(b, 0) == v::flow::kNone);
  // Bad calls.
  CHECK(v::append_blend_call(kValhall, 0x90, b.items, v::BlendCall{0, view("f32"), 8, v::register_source(60), false}) != v::ProgramError::None);
  CHECK(v::append_blend_call(kValhall, 0x90, b.items, v::BlendCall{0, view("q32"), 0, v::register_source(60), false}) != v::ProgramError::None);
  CHECK(v::append_blend_call(kValhall, 0x90, b.items, v::BlendCall{0, view("f32"), 0, v::uniform_source(40, 0), false}) != v::ProgramError::None);
}

void test_schedule_control_flow(drivertest::DmaArena& arena) {
  // if (r0) { r1 = load } else { r1 = 2 }; store r1. Targets: else at 4, join at 5.
  Program p(0x90, arena);
  p.add("BRANCH r0, #0", 4);                       // 0: to else when r0 != 0 (whatever the sense: both paths are walked)
  p.add("LOAD.i32.slot0 @r1, u0.w0, #0");          // 1
  p.add("BRANCH 0x0, #0", 5, v::kItemUniform);     // 2: to the join
  p.add("NOP");                                    // 3 (dead code, kept)
  p.add("MOV_IMM.i32 r1, #2");                     // 4: else
  p.add("STORE.i32.slot0 @r1, u1.w0, #0");         // 5: join
  v::ScheduleOptions options;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, p.items, options) == v::ProgramError::None);
  expect_model_clean(p, options, 256);
  printf("%s", program_text(0x90, arena, p.items).c_str());
  // The first branch is the first instruction: a NOP.reconverge goes before it.
  CHECK(flow_at(p, 0) == v::flow::kReconverge);

  // A loop with a texture that needs helper threads inside: the discard goes after the loop's back branch.
  Program l(0x90, arena);
  l.add("MOV_IMM.i32 r0, #4");                                          // 0
  l.add("TEX_SINGLE.slot0.tex2d.dst32.computed @r4, @r8, u2.w0");    // 1: loop head
  l.add("IADD_IMM.i32 r0, r0, #0xFFFFFFFF");                            // 2
  l.add("BRANCH r0, #0", 1);                                            // 3: back
  l.add("FADD.f32 r4, r4, r5");                                         // 4
  options.fragment = true;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, l.items, options) == v::ProgramError::None);
  printf("%s", program_text(0x90, arena, l.items).c_str());
  expect_model_clean(l, options, 256);
  bool discard_after_branch = false, seen_branch = false;
  for (uint32_t i = 0; i < l.items.count(); ++i) {
    v::InstructionInfo info;
    CHECK(v::analyze(kValhall, 0x90, l.items[i].word, &info));
    if (info.role == v::Role::Branch) seen_branch = true;
    if (info.flow == v::flow::kDiscard) discard_after_branch = seen_branch;
  }
  CHECK(discard_after_branch);

  // A texture inside an IF block (a branch over it): the discard goes to the branch target, where both paths meet, not after the texture.
  Program c(0x90, arena);
  c.add("MOV_IMM.i32 r0, #4");                                          // 0
  c.add("BRANCH r0, #0", 3);                                            // 1: over the texture
  c.add("TEX_SINGLE.slot0.tex2d.dst32.computed @r4, @r8, u2.w0");    // 2
  c.add("FADD.f32 r4, r4, r5");                                         // 3: target
  options.fragment = true;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, c.items, options) == v::ProgramError::None);
  expect_model_clean(c, options, 256);
  {
    int32_t discard_index = -1, branch_target = -1;
    for (uint32_t i = 0; i < c.items.count(); ++i) {
      v::InstructionInfo info;
      CHECK(v::analyze(kValhall, 0x90, c.items[i].word, &info));
      if (info.flow == v::flow::kDiscard) discard_index = static_cast<int32_t>(i);
      if (info.role == v::Role::Branch) branch_target = static_cast<int32_t>(c.items[i].target);
    }
    CHECK(discard_index >= 0 && branch_target == discard_index);
  }
  // A texture in an IF block with an ELSE: the discard goes after the ELSE block, at the merge point.
  Program ce(0x90, arena);
  ce.add("MOV_IMM.i32 r0, #4");                                         // 0
  ce.add("BRANCH r0, #0", 4);                                           // 1: to the else block
  ce.add("TEX_SINGLE.slot0.tex2d.dst32.computed @r4, @r8, u2.w0");   // 2
  ce.add("BRANCH r0, #0", 5);                                           // 3: over the else block (the condition holds here)
  ce.add("MOV_IMM.i32 r4, #1");                                         // 4: else
  ce.add("FADD.f32 r4, r4, r5");                                        // 5: merge
  CHECK(v::schedule_flow(kValhall, 0x90, arena, ce.items, options) == v::ProgramError::None);
  expect_model_clean(ce, options, 256);
  {
    int32_t discard_index = -1, last_target = -1;
    for (uint32_t i = 0; i < ce.items.count(); ++i) {
      v::InstructionInfo info;
      CHECK(v::analyze(kValhall, 0x90, ce.items[i].word, &info));
      if (info.flow == v::flow::kDiscard) discard_index = static_cast<int32_t>(i);
      if (info.role == v::Role::Branch) last_target = static_cast<int32_t>(ce.items[i].target);
    }
    CHECK(discard_index >= 0 && last_target == discard_index);
  }

  // A program that ends on a branch ends on a NOP.end after it; a branch to the end gets a NOP.end target.
  Program e(0x90, arena);
  e.add("MOV_IMM.i32 r0, #1");
  e.add("BRANCH r0, #0", 3);
  e.add("MOV_IMM.i32 r1, #1");
  options.fragment = false;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, e.items, options) == v::ProgramError::None);
  expect_model_clean(e, options, 64);
  CHECK(flow_at(e, static_cast<uint32_t>(e.items.count() - 1)) == v::flow::kEnd);
  v::InstructionInfo last;
  CHECK(v::analyze(kValhall, 0x90, e.items[e.items.count() - 1].word, &last) && last.role == v::Role::Nop);
}

// Random programs of loads, texture and varying loads, ALU code, stores, barriers and branches (forward and backward), scheduled and walked.
void test_schedule_random(drivertest::DmaArena& arena) {
  const char* alu[] = {"IADD.s32 r%u, r%u, r%u", "FADD.f32 r%u, r%u, r%u", "FMA.f32 r%u, r%u, r%u, r%u", "MOV.i32 r%u, r%u"};
  uint32_t programs = 0, total_nops = 0, total = 0;
  for (uint8_t arch : {uint8_t{0x90}, uint8_t{0xA0}, uint8_t{0xC0}, uint8_t{0xE0}, uint8_t{0xF0}}) {
    for (uint32_t round = 0; round < 300; ++round) {
      Program p(arch, arena);
      const uint32_t n = 3 + static_cast<uint32_t>(next_random() % 28);
      char line[160];
      auto reg = []() { return static_cast<unsigned>(next_random() % 24); };
      std::vector<uint32_t> branch_at;
      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t kind = static_cast<uint32_t>(next_random() % 12);
        if (kind < 4) {
          const char* f = alu[next_random() % 4];
          snprintf(line, sizeof(line), f, reg(), reg(), reg(), reg());
          p.add(line);
        } else if (kind == 4) {
          snprintf(line, sizeof(line), "LOAD.i32.slot0 @r%u, u0.w0, #%u", reg(), static_cast<unsigned>(next_random() % 64) * 4);
          p.add(line);
        } else if (kind == 5) {
          snprintf(line, sizeof(line), "LOAD.i64.slot0 @r%u, u0.w0, #0", reg() & ~1u);
          p.add(line);
        } else if (kind == 6) {
          snprintf(line, sizeof(line), "STORE.i32.slot0 @r%u, u1.w0, #0", reg());
          p.add(line);
        } else if (kind == 7) {
          snprintf(line, sizeof(line), "TEX_SINGLE.slot0.tex2d.dst32.explicit @r%u, @r%u, u2.w0", reg() & ~3u, reg());
          p.add(line);
        } else if (kind == 8) {
          snprintf(line, sizeof(line), "LD_VAR_IMM.slot0.v2.f32.center.%s @r%u, r61, #%u, #0", (next_random() & 1) ? "store" : "retrieve", reg(),
                   static_cast<unsigned>(next_random() % 8));
          p.add(line);
        } else if (kind == 9 && (next_random() % 4) == 0) {
          p.add("BARRIER");
        } else if (kind == 10) {
          branch_at.push_back(p.add("BRANCH r0, #0"));
        } else {
          snprintf(line, sizeof(line), "MOV_IMM.i32 r%u, #%u", reg(), static_cast<unsigned>(next_random() & 0xFFFF));
          p.add(line);
        }
      }
      for (uint32_t b : branch_at) p.items[b].target = static_cast<uint32_t>(next_random() % (p.items.count() + 1));
      v::ScheduleOptions options;
      options.fragment = (round & 1) != 0;
      v::ScheduleStats stats;
      const v::ProgramError e = v::schedule_flow(codec_for(arch), arch, arena, p.items, options, &stats);
      if (e != v::ProgramError::None) printf("  random program on %02X: %s\n", arch, v::program_error_name(e));
      CHECK(e == v::ProgramError::None);
      // Each word is still valid.
      for (const v::ProgramItem& item : p.items) {
        const v::InstructionCheck c = v::validate_instruction(codec_for(arch), arch, item.word);
        CHECK(c.error == v::InstructionError::None);
      }
      maliisatest::ScoreboardModel model(codec_for(arch), arch);
      model.fragment = options.fragment;
      model.run(words_of(p.items), flags_of(p.items), 24, next_random());
      if (!model.violations.empty()) {
        printf("  arch %02X round %u:\n%s", arch, round, program_text(arch, arena, p.items).c_str());
        for (const std::string& v : model.violations) printf("  model: %s\n", v.c_str());
      }
      CHECK(model.violations.empty());
      ++programs;
      total_nops += stats.nops;
      total += static_cast<uint32_t>(p.items.count());
    }
  }
  printf("random programs: %u scheduled, %u instructions, %u NOPs inserted\n", programs, total, total_nops);
}

void test_schedule_failures(drivertest::DmaArena& arena) {
  v::ScheduleOptions options;
  // An undecodable word.
  Program bad(0x90, arena);
  bad.add("NOP");
  CHECK(bad.items.push_back(v::ProgramItem{0, v::kNoTarget, 0}));
  CHECK(v::schedule_flow(kValhall, 0x90, arena, bad.items, options) == v::ProgramError::NotDecodable);
  CHECK(bad.items.count() == 2);   // left as it was
  // Targets: past the end, or on an instruction without a label.
  Program t(0x90, arena);
  t.add("BRANCH r0, #0", 5);
  CHECK(v::schedule_flow(kValhall, 0x90, arena, t.items, options) == v::ProgramError::BadTarget);
  Program t2(0x90, arena);
  t2.add("MOV_IMM.i32 r0, #0", 0);
  CHECK(v::schedule_flow(kValhall, 0x90, arena, t2.items, options) == v::ProgramError::BadTarget);
  // A BLEND continue offset backwards does not encode.
  Program o(0x90, arena);
  o.add("NOP");
  CHECK(v::append_blend_call(kValhall, 0x90, o.items, v::BlendCall{0, view("f32"), 0, v::register_source(60), false}) == v::ProgramError::None);
  o.items[1].target = 0;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, o.items, options) == v::ProgramError::OffsetRange);
  // A NOP needed right after an item bound to the next one.
  Program s(0x90, arena);
  s.add("MOV_IMM.i32 r0, #0", v::kNoTarget, v::kItemBoundToNext);
  s.add("ATEST @r60, r60, 0x3F800000, atest_datum.w0");
  s.items[0].word = asm1(0x90, "LOAD.i32.slot0 @r0, u0.w0, #0");   // a message: the wait before ATEST cannot merge into it
  CHECK(v::schedule_flow(kValhall, 0x90, arena, s.items, options) == v::ProgramError::BoundSplit);
  // resolve_targets directly: the failing item is named.
  Program r(0x90, arena);
  r.add("NOP");
  r.add("BRANCH r0, #0", 1);
  r.add("MOV_IMM.i32 r0, #0", 0);
  uint32_t failed = 0;
  CHECK(v::resolve_targets(kValhall, 0x90, r.items.view(), &failed) == v::ProgramError::BadTarget && failed == 2);
  for (uint32_t e = 0; e < 7; ++e) CHECK(v::program_error_name(static_cast<v::ProgramError>(e))[0] != 0);

  // Allocation failure at every index: the input is left as it was and nothing leaks.
  const uint64_t live = arena.live_heap_allocations();
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    Program p(0x90, arena);
    p.add("LOAD.i32.slot0 @r0, u0.w0, #0");
    p.add("BRANCH r0, #0", 3);
    p.add("BARRIER");
    p.add("IADD.s32 r2, r0, r0");
    const std::vector<uint64_t> before = words_of(p.items);
    arena.fail_after(n);
    const v::ProgramError e = v::schedule_flow(kValhall, 0x90, arena, p.items, options);
    arena.clear_failures();
    if (e == v::ProgramError::None) {
      succeeded = true;
      expect_model_clean(p, options);
    } else {
      CHECK(e == v::ProgramError::OutOfMemory);
      CHECK(words_of(p.items) == before);
    }
  }
  CHECK(succeeded);
  CHECK(arena.live_heap_allocations() == live);
}

// ---- program text

void test_assembler(drivertest::DmaArena& arena) {
  const char* source =
      "// a loop\n"
      "  MOV_IMM.i32 r0, #4\n"
      "loop:\n"
      "  IADD_IMM.i32 r0, r0, #0xFFFFFFFF   // count down\n"
      "  BRANCH.reconverge r0, @loop\n"
      "  BRANCH 0x0, @done\n"
      "skip: NOP\n"
      "done:\n";
  List<v::ProgramItem> items(arena);
  v::AssembleStatus st = v::assemble_program(kValhall, 0x90, arena, view(source), items);
  CHECK(st.error == v::AssembleError::None && items.count() == 5);
  CHECK(items[2].target == 1 && items[3].target == 5);
  v::InstructionInfo info;
  CHECK(v::analyze(kValhall, 0x90, items[2].word, &info) && info.label_bytes == -16);
  CHECK(v::analyze(kValhall, 0x90, items[3].word, &info) && info.label_bytes == 8);
  // The disassembler writes labels in address order; assembling its text gives the same words.
  const std::string text = program_text(0x90, arena, items);
  CHECK(text == "  MOV_IMM.i32 r0, #4\nL0:\n  IADD_IMM.i32 r0, r0, #4294967295\n  BRANCH.reconverge r0, @L0\n  BRANCH 0x0, @L1\n  NOP\nL1:\n");
  List<v::ProgramItem> again(arena);
  CHECK(v::assemble_program(kValhall, 0x90, arena, view(text), again).error == v::AssembleError::None);
  CHECK(words_of(again) == words_of(items));
  // ADR with a label, and BLEND's continue label, on v15 too.
  for (uint8_t arch : {uint8_t{0x90}, uint8_t{0xF0}}) {
    const char* adr = arch == 0xF0 ? "  ADR r2, @data\n  BLEND.slot0.v4.f32 @r0, blend_descriptor_0.w0, @next, r60\n  NOP\n  NOP\nnext: NOP.end\ndata: NOP\n"
                                   : "  ADR r2, @data\n  BLEND.slot0.f32 @r0, blend_descriptor_0.w0, @next, r60\n  NOP\n  NOP\nnext: NOP.end\ndata: NOP\n";
    List<v::ProgramItem> b(arena);
    st = v::assemble_program(codec_for(arch), arch, arena, view(adr), b);
    if (st.error != v::AssembleError::None) printf("  %02X line %u: %s\n", arch, st.line, v::assemble_error_name(st.error));
    CHECK(st.error == v::AssembleError::None && b.count() == 6);
    if (b.count() != 6) continue;
    CHECK(b[0].target == 5 && b[1].target == 4);
    CHECK(v::analyze(codec_for(arch), arch, b[1].word, &info) && info.label_bytes == 16);
    const std::string round = program_text(arch, arena, b);
    List<v::ProgramItem> c(arena);
    CHECK(v::assemble_program(codec_for(arch), arch, arena, view(round), c).error == v::AssembleError::None && words_of(c) == words_of(b));
  }

  // Refusals, with the line.
  struct Bad {
    const char* text;
    v::AssembleError error;
    uint32_t line;
  } bad[] = {
      {"NOP\nFOO r1\n", v::AssembleError::BadInstruction, 2},
      {"1x: NOP\n", v::AssembleError::BadLabel, 1},
      {"r5: NOP\n", v::AssembleError::BadLabel, 1},
      {"sr: NOP\n", v::AssembleError::BadLabel, 1},
      {"a: NOP\na: NOP\n", v::AssembleError::DuplicateLabel, 2},
      {"BRANCH r0, @nowhere\n", v::AssembleError::UnknownLabel, 1},
      {"a: MOV_IMM.i32 r0, @a\n", v::AssembleError::LabelOperand, 1},
      {"a: BRANCH @a, @a\n", v::AssembleError::LabelOperand, 1},
      {"a: NOP\nNOP\nNOP\nb: BLEND.slot0.f32 @r0, blend_descriptor_0.w0, @a, r60\n", v::AssembleError::OffsetRange, 4},
  };
  for (const Bad& b : bad) {
    List<v::ProgramItem> out(arena);
    st = v::assemble_program(kValhall, 0x90, arena, view(b.text), out);
    if (st.error != b.error || st.line != b.line) printf("  '%s': %s line %u\n", b.text, v::assemble_error_name(st.error), st.line);
    CHECK(st.error == b.error && st.line == b.line && out.count() == 0);
  }
  std::string long_line(300, ' ');
  long_line += "NOP\n";
  List<v::ProgramItem> out(arena);
  CHECK(v::assemble_program(kValhall, 0x90, arena, view(long_line), out).error == v::AssembleError::None);   // spaces are trimmed first
  std::string long_operand = "MOV_IMM.i32 r0, #" + std::string(300, '1') + "\n";
  CHECK(v::assemble_program(kValhall, 0x90, arena, view(long_operand), out).error == v::AssembleError::LineTooLong);
  for (uint32_t e = 0; e < 9; ++e) CHECK(v::assemble_error_name(static_cast<v::AssembleError>(e))[0] != 0);

  // Every truncation of a program text is assembled or refused without reading past the text.
  const std::string full(source);
  for (size_t cut = 0; cut <= full.size(); ++cut) {
    const std::string part = full.substr(0, cut);
    List<v::ProgramItem> p(arena);
    const v::AssembleStatus s = v::assemble_program(kValhall, 0x90, arena, view(part), p);
    if (s.error == v::AssembleError::None) {
      for (const v::ProgramItem& item : p) CHECK(v::validate_instruction(kValhall, 0x90, item.word).error == v::InstructionError::None);
    }
  }
  // Allocation failure at every index.
  const uint64_t live = arena.live_heap_allocations();
  for (uint32_t n = 0; n < 16; ++n) {
    List<v::ProgramItem> p(arena);
    arena.fail_after(n);
    const v::AssembleStatus s = v::assemble_program(kValhall, 0x90, arena, view(source), p);
    arena.clear_failures();
    CHECK(s.error == v::AssembleError::None || s.error == v::AssembleError::OutOfMemory);
    if (s.error == v::AssembleError::OutOfMemory) CHECK(p.count() == 0);
  }
  CHECK(arena.live_heap_allocations() == live);
}

void test_disassembler(drivertest::DmaArena& arena) {
  // Offsets outside the program or between instructions stay numbers; a bad word fails; a small buffer overflows.
  std::vector<uint64_t> words = {asm1(0x90, "BRANCH r0, #800"), asm1(0x90, "BRANCH r0, #-16"), v::nop_word(0x90, 15)};
  char buffer[512];
  TextWriter out(ArrayView<char>(buffer, sizeof(buffer)));
  CHECK(v::disassemble_program(kValhall, 0x90, arena, ArrayView<const uint64_t>(words.data(), words.size()), out));
  CHECK(str(out.text()) == "L0:\n  BRANCH r0, #800\n  BRANCH r0, @L0\n  NOP.end\n");
  words.push_back(0);
  out.clear();
  CHECK(!v::disassemble_program(kValhall, 0x90, arena, ArrayView<const uint64_t>(words.data(), words.size()), out));
  words.pop_back();
  char small[8];
  TextWriter tiny(ArrayView<char>(small, sizeof(small)));
  CHECK(!v::disassemble_program(kValhall, 0x90, arena, ArrayView<const uint64_t>(words.data(), words.size()), tiny));
  // Every single-bit flip of a scheduled program's words: disassembled (and assembled back to the same word) or refused.
  Program p(0x90, arena);
  p.add("LOAD.i32.slot0 @r0, u0.w0, #0");
  p.add("BRANCH r0, #0", 0);
  p.add("STORE.i32.slot0 @r0, u1.w0, #0");
  v::ScheduleOptions options;
  CHECK(v::schedule_flow(kValhall, 0x90, arena, p.items, options) == v::ProgramError::None);
  std::vector<uint64_t> base = words_of(p.items);
  uint32_t flips = 0, read_back = 0;
  for (size_t i = 0; i < base.size(); ++i) {
    for (uint32_t b = 0; b < 64; ++b) {
      std::vector<uint64_t> w = base;
      w[i] ^= uint64_t{1} << b;
      static char big[4096];
      TextWriter text(ArrayView<char>(big, sizeof(big)));
      ++flips;
      if (!v::disassemble_program(kValhall, 0x90, arena, ArrayView<const uint64_t>(w.data(), w.size()), text)) continue;
      List<v::ProgramItem> back(arena);
      const v::AssembleStatus s = v::assemble_program(kValhall, 0x90, arena, text.text(), back);
      CHECK(s.error == v::AssembleError::None);
      if (s.error != v::AssembleError::None) printf("%s", str(text.text()).c_str());
      // Ignored bits aside, the same words.
      for (size_t k = 0; k < back.count() && k < w.size(); ++k) {
        DecodedWord d;
        CHECK(kValhall.decode(w[k], 0x90, Optional<table::Unit>(), &d) == CodecStatus::Ok);
        CHECK(((back[k].word ^ w[k]) & ~kValhall.instruction(d.index).ignore) == 0);
      }
      ++read_back;
    }
  }
  printf("program bit flips: %u, %u disassembled and read back\n", flips, read_back);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  drivertest::DmaArena arena;
  test_analyze_sweep();
  test_analyze_known();
  test_nop_and_fields();
  test_validate();
  test_resources();
  test_layout(arena);
  test_schedule_compute(arena);
  test_schedule_barrier(arena);
  test_schedule_fragment(arena);
  test_schedule_blend_call(arena);
  test_schedule_control_flow(arena);
  test_schedule_random(arena);
  test_schedule_failures(arena);
  test_assembler(arena);
  test_disassembler(arena);
  CHECK(arena.live_heap_allocations() == 0);
  if (g_failed) {
    printf("MaliIsaProgramTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliIsaProgramTest: all passed\n");
  return 0;
}
