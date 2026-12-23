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

// Host test of the IntelEu unit's identification and table layer (docs/Hardware/Intel/ExecutionUnitIsa.md sections 1.1, 1.2, 5.4, 5.5,
// 11.3, 11.4 and the companions): the generated field, opcode, enumeration and compaction tables, the 128-bit word with split fields,
// generations and their features, opcode availability, type codes, immediates and control-field codes. Checklist items A1 to A4, B1 to
// B5, C1 to C4.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompactionTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuTypes.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t field_width(const Field& f) { return f.width(); }

// --- C1: the instruction word ----------------------------------------------------------------------------------------------------------

void test_word() {
  Word128 w;
  w.set_bits(6, 0, 0x7F);
  CHECK(w.bits(6, 0) == 0x7F && w.qw[0] == 0x7F);
  // A range across bit 64.
  w.set_bits(70, 60, 0x7FF);
  CHECK(w.bits(70, 60) == 0x7FF);
  CHECK(w.qw[0] == (0x7Full | (0xFull << 60)) && w.qw[1] == 0x7F);
  w.set_bits(70, 60, 0x401);
  CHECK(w.bits(70, 60) == 0x401 && w.bits(63, 60) == 1 && w.bits(70, 64) == 0x40);
  // The 64-bit immediate (127:64) and the whole low half.
  w.set_bits(127, 64, 0x0123456789ABCDEFull);
  CHECK(w.qw[1] == 0x0123456789ABCDEFull && w.bits(127, 64) == 0x0123456789ABCDEFull);
  w.set_bits(63, 0, ~0ull);
  CHECK(w.qw[0] == ~0ull);
  CHECK(w.compacted());

  // Split fields: concatenation, most significant part first (gen9 UNCOMP_CONTROL: 33:31, 23:12, 10:9, 34, 8 = 19 bits).
  const Field& control = fields::gen9::kUncompControl;
  CHECK(field_width(control) == 19);
  Word128 z;
  CHECK(set_field(z, control, 1));          // the last part, bit 8, holds the least significant bit
  CHECK(z.bit(8) && z.qw[1] == 0 && z.qw[0] == (1ull << 8));
  CHECK(set_field(z, control, 0x40000));    // the most significant bit lands in bit 33
  CHECK(z.bit(33) && !z.bit(8));
  CHECK(get_field(z, control) == 0x40000);
  CHECK(set_field(z, control, 0x2));        // the next-to-last part (bit 34) holds bit 1
  CHECK(z.bit(34) && !z.bit(33) && z.qw[0] == (1ull << 34));
  CHECK(!set_field(z, control, 0x80000));   // one bit too wide: refused, word unchanged
  CHECK(get_field(z, control) == 0x2);
  // An absent field reads as 0 and only takes 0.
  const Field absent{};
  CHECK(get_field(z, absent) == 0 && set_field(z, absent, 0) && !set_field(z, absent, 1));

  // Reading from a kernel: native, compacted, truncated.
  uint8_t bytes[24] = {};
  bytes[0] = 0x01;
  bytes[16] = 0x7E;
  bytes[16 + 3] = 0x20;   // bit 29: compacted
  Word128 r;
  uint32_t size = 0;
  CHECK(read_instruction(ArrayView<const uint8_t>(bytes, 24), 0, r, size) && size == 16 && r.qw[0] == 1);
  CHECK(read_instruction(ArrayView<const uint8_t>(bytes, 24), 16, r, size) && size == 8 && r.compacted() && r.qw[1] == 0);
  CHECK(!read_instruction(ArrayView<const uint8_t>(bytes, 24), 8 + 1, r, size));   // ends inside
  CHECK(!read_instruction(ArrayView<const uint8_t>(bytes, 20), 8, r, size));       // a native word cut short
  CHECK(!read_instruction(ArrayView<const uint8_t>(bytes, 24), 100, r, size));     // past the end
  CHECK(!read_instruction(ArrayView<const uint8_t>(bytes, 24), 0xFFFFFFF8u, r, size));
  CHECK(Word128::from_dwords(1, 2, 3, 4).dword(2) == 3 && Word128::from_dwords(1, 2, 3, 4).dword(1) == 2);
}

// --- B1: field tables ------------------------------------------------------------------------------------------------------------------

void test_field_tables() {
  CHECK(fields::gen9::kFieldCount == 197 && fields::gen12::kFieldCount == 118 && fields::xe2::kFieldCount == 121);
  CHECK(fields::xe3p::kFieldCount == 130 && fields::xe3p_sendg::kFieldCount == 136 && fields::legacy::kFieldCount == 200);
  // Facts of the main document checked against the generated positions.
  CHECK(fields::gen9::kHwOpcode.parts[0].hi == 6 && fields::gen9::kHwOpcode.parts[0].lo == 0);
  CHECK(fields::gen12::kSwsb.parts[0].hi == 15 && fields::gen12::kSwsb.parts[0].lo == 8);       // 8-bit SWSB in 15:8 (11.1)
  CHECK(fields::xe2::kSwsb.parts[0].hi == 17 && fields::xe2::kSwsb.parts[0].lo == 8);           // 10-bit SWSB in 17:8
  CHECK(fields::gen9::kDstAddrImmSign.parts[0].lo == 47 && fields::gen9::kSrc0AddrImmSign.parts[0].lo == 95 &&
        fields::gen9::kSrc1AddrImmSign.parts[0].lo == 121);                                    // 11.2.1
  CHECK(fields::xe2::kDstOperandExtra.parts[0].lo == 33 && fields::xe2::kSrc0OperandExtra.parts[0].lo == 87);   // 11.2.2
  CHECK(fields::xe3p::kTwoSrc1Scalar.parts[0].lo == 116 && fields::xe3p::kThreeSrc1Scalar.parts[0].lo == 49);
  CHECK(fields::xe3p_sendg::kSendEot.parts[0].lo == 32 && fields::xe3p_sendg::kSendgDstRegFile.parts[0].lo == 33);   // 11.10.4
  CHECK(!fields::xe2::kAccWrControl.present() && fields::gen12::kAccWrControl.present());
  CHECK(!fields::xe3p::kSrc1Vstride.present() && fields::xe2::kSrc1Vstride.width() == 3 && fields::gen12::kSrc1Vstride.width() == 4);
  CHECK(fields::gen12::kBfnFuncControl.width() == 8 && fields::gen12::kBfnFuncControl.count == 2);
  // The unified Xe structure agrees with the namespaces.
  CHECK(fields::kXe2Fields.Swsb.parts[0].hi == 17 && !fields::kGen12Fields.DstOperandExtra.present() && fields::kXe3pFields.TwoSrc1Scalar.present());
  // Legacy columns: Gen8 moved the file and type fields.
  CHECK(fields::legacy::kDstRegFile.at(fields::LegacyColumn::Gen7).parts[0].hi == 33 &&
        fields::legacy::kDstRegFile.at(fields::LegacyColumn::Gen8).parts[0].hi == 36);
  CHECK(!fields::legacy::kFlagRegNr.at(fields::LegacyColumn::Gen6).present() && fields::legacy::kFlagRegNr.at(fields::LegacyColumn::Gen7).present());
  CHECK(fields::legacy::kGfx4JumpCount.at(fields::LegacyColumn::Gen4).width() == 16);
}

// --- B2, B3, B4, A4: opcodes and enumerations ----------------------------------------------------------------------------------------

void test_opcodes() {
  CHECK(kOpcodeRowCount == 78 && kLegacyOpcodeRowCount == 77);
  // Every generation: opcode -> mnemonic -> opcode is the identity, and no two mnemonics share an opcode.
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    uint32_t seen[128] = {};
    for (uint32_t m = 0; m < kMnemonicCount; ++m) {
      const Optional<uint8_t> op = opcode_of(g, static_cast<Mnemonic>(m));
      if (!op.has_value()) continue;
      CHECK(op.value() < 128);
      CHECK(++seen[op.value()] == 1);
      const Optional<Mnemonic> back = mnemonic_of(g, op.value());
      CHECK(back.has_value() && back.value() == static_cast<Mnemonic>(m));
    }
    CHECK(!mnemonic_of(g, 0x80).has_value());
  }
  // Values from the companion.
  CHECK(opcode_of(Generation::Gen9, Mnemonic::Mov).value() == 1);
  CHECK(opcode_of(Generation::Gen12, Mnemonic::Mov).value() == 97);
  CHECK(opcode_of(Generation::Gen12, Mnemonic::Sync).value() == 1);
  CHECK(opcode_of(Generation::Gen9, Mnemonic::Send).value() == 49 && opcode_of(Generation::Gen9, Mnemonic::Sends).value() == 51);
  CHECK(!opcode_of(Generation::Gen12, Mnemonic::Sends).has_value());
  CHECK(opcode_of(Generation::Xe3P, Mnemonic::Sendg).value() == 51 && opcode_of(Generation::Xe3P, Mnemonic::Sendgc).value() == 52);
  CHECK(mnemonic_of(Generation::Xe3P, 51).value() == Mnemonic::Sendg);
  CHECK(!opcode_of(Generation::Xe3, Mnemonic::Sendg).has_value());
  CHECK(opcode_of(Generation::Gen4, Mnemonic::Mov).value() == 1 && opcode_of(Generation::Gen8, Mnemonic::Math).value() == 56);
  CHECK(!opcode_of(Generation::Gen5, Mnemonic::Math).has_value());
  // Availability per platform (11.4).
  CHECK(!opcode_of(Generation::Gen9, Mnemonic::Rol).has_value() && opcode_of(Generation::Gen11, Mnemonic::Rol).has_value());
  CHECK(opcode_of(Generation::Gen9, Mnemonic::Pln).has_value() && !opcode_of(Generation::Gen11, Mnemonic::Pln).has_value());
  CHECK(!opcode_of(Generation::Gen12, Mnemonic::Add3).has_value() && opcode_of(Generation::Gen12_5, Mnemonic::Add3).has_value());
  CHECK(!opcode_of(Generation::Gen12, Mnemonic::Dpas).has_value() && opcode_of(Generation::Gen12_5, Mnemonic::Dpas).has_value());
  CHECK(!opcode_of(Generation::Gen12, Mnemonic::Madm).has_value() && opcode_of(Generation::Gen12_5, Mnemonic::Madm).has_value());
  CHECK(opcode_of(Generation::Gen11, Mnemonic::Smov).has_value() && !opcode_of(Generation::Gen12, Mnemonic::Smov).has_value());
  CHECK(opcode_of(Generation::Xe2, Mnemonic::Brd).has_value() && !opcode_of(Generation::Xe3, Mnemonic::Brd).has_value());
  CHECK(opcode_of(Generation::Gen9, Mnemonic::Sad2).value() == 0x50 && !opcode_of(Generation::Gen11, Mnemonic::Sad2).has_value());
  CHECK(opcode_of(Generation::Gen11, Mnemonic::Wait).has_value() && !opcode_of(Generation::Gen12, Mnemonic::Wait).has_value());
  CHECK(opcode_of(Generation::Xe2, Mnemonic::Macl).has_value() && !opcode_of(Generation::Xe3P, Mnemonic::Macl).has_value());
  CHECK(opcode_of(Generation::G45, Mnemonic::Nenop).has_value() && !opcode_of(Generation::Gen5, Mnemonic::Nenop).has_value());
  CHECK(opcode_of(Generation::Gen4, Mnemonic::Do).has_value());
  // Properties and formats.
  CHECK(format_of(Mnemonic::Mad) == Format::ThreeSources && format_of(Mnemonic::If) == Format::BranchTwoSources);
  CHECK((properties_of(Mnemonic::If) & (kHasJip | kHasUip)) == (kHasJip | kHasUip) && !(properties_of(Mnemonic::Endif) & kHasUip));
  CHECK(is_send(Mnemonic::Sendc) && !is_send(Mnemonic::Mov) && is_branch(Mnemonic::While) && !is_branch(Mnemonic::Add));
  CHECK(format_of(Mnemonic::Dim) == Format::OneSource && format_of(Mnemonic::Iff) == Format::BranchTwoSources);
  // Enumerations.
  CHECK(enums::kConditionNz == 2 && enums::kConditionOv == 8);
  CHECK(enums::kEnumerationCount > 500);
  // Sampler payloads: every row has its parameters; optional ones are among them.
  CHECK(kSamplerPayloadRowCount == 53);
  for (const SamplerPayloadRow& row : kSamplerPayloadRows) {
    CHECK(row.count <= kSamplerMaxParams);
    CHECK((row.optional_mask >> row.count) == 0);
  }
}

// --- B5: compaction tables -------------------------------------------------------------------------------------------------------------

void test_compaction_tables() {
  using namespace compaction;
  CHECK(kTableCount == 58);
  for (const Table* t : kAllTables) {
    CHECK(t->key.width() == t->width);
    // At most 32 entries (a 5-bit index; the Xe3P one-source datatype table uses 18 of them).
    CHECK(t->entries >= 4 && t->entries <= 32);
    for (uint32_t i = 0; i < t->entries; ++i) CHECK(t->width >= 64 || (t->values[i] >> t->width) == 0 || t->key_cherryview.present());
    // No two entries alike, except one pair the document's Gen6 datatype table really has (entries with the same pattern: a compactor
    // takes the first).
    for (uint32_t i = 0; i < t->entries; ++i)
      for (uint32_t j = i + 1; j < t->entries; ++j) CHECK(t->values[i] != t->values[j] || t == &kGfx6Datatype);
    if (t->key_source1.present()) CHECK(t->key_source1.width() == t->width);
  }
  CHECK(kG45SrcIndex.key_source1.parts[0].hi == 120 && kG45SrcIndex.key.parts[0].hi == 88);
  CHECK(kXe3pControlIndex.width == 18 && kXe3pControlIndex.values[5] == 0x10004);
}

// --- A1 to A3: generations ---------------------------------------------------------------------------------------------------------------

void test_generations() {
  CHECK(generation_from_version(9, 0).value() == Generation::Gen9);
  CHECK(generation_from_version(4, 50).value() == Generation::G45 && generation_from_version(4, 0).value() == Generation::Gen4);
  CHECK(generation_from_version(7, 50).value() == Generation::Gen7_5 && generation_from_version(7, 0).value() == Generation::Gen7);
  CHECK(generation_from_version(12, 55).value() == Generation::Gen12_5 && generation_from_version(12, 0).value() == Generation::Gen12);
  CHECK(generation_from_version(20, 0).value() == Generation::Xe2 && generation_from_version(30, 0).value() == Generation::Xe3);
  CHECK(generation_from_version(35, 0).value() == Generation::Xe3P);
  CHECK(!generation_from_version(10, 0).has_value() && !generation_from_version(3, 0).has_value() && !generation_from_version(9, 100).has_value());
  CHECK(!generation_from_version(40, 0).has_value());
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    const GenerationInfo& info = generation_info(g);
    CHECK(info.generation == g);
    CHECK(generation_from_version(info.major, info.minor_first).value() == g);
    CHECK(info.compaction == (g != Generation::Gen4));
    CHECK(info.grf_bytes == (g >= Generation::Xe2 ? 64 : 32));
  }
  CHECK(encoding_family(Generation::Gen8) == EncodingFamily::Legacy && encoding_family(Generation::Gen11) == EncodingFamily::PreXe);
  CHECK(encoding_family(Generation::Gen12_5) == EncodingFamily::Xe && encoding_family(Generation::Xe3) == EncodingFamily::Xe2);
  CHECK(encoding_family(Generation::Xe3P) == EncodingFamily::Xe3P);
  // Xe3 register counts (1.1).
  const uint32_t valid[] = {32, 64, 96, 128, 160, 192, 256};
  for (uint32_t r : valid) {
    CHECK(register_count_valid(Generation::Xe3, r));
    CHECK(registers_per_thread_field(Generation::Xe3, r).value() == r / 32 - 1);
  }
  CHECK(!register_count_valid(Generation::Xe3, 224) && !register_count_valid(Generation::Xe3, 0) && !register_count_valid(Generation::Xe3, 33));
  CHECK(!register_count_valid(Generation::Xe3, 288));
  CHECK(register_count_valid(Generation::Gen9, 128) && !register_count_valid(Generation::Gen9, 64));
  CHECK(!registers_per_thread_field(Generation::Xe2, 128).has_value());
  CHECK(register_limit(Generation::Xe3, 64) == 64 && register_limit(Generation::Gen12, 0) == 128);
  // Features (1.2).
  CHECK(flag_register_count(Generation::Gen6) == 1 && flag_register_count(Generation::Gen9) == 2 && flag_register_count(Generation::Xe2) == 4);
  CHECK(has_message_registers(Generation::Gen6) && !has_message_registers(Generation::Gen7));
  CHECK(has_align16(Generation::Gen9) && !has_align16(Generation::Gen11));
  CHECK(sbid_count(Generation::Xe2) == 16 && sbid_count(Generation::Xe3) == 32);
  const DeviceTraits gen11 = default_device_traits(Generation::Gen11);
  CHECK(!gen11.float64 && gen11.int64 && gen11.half_float);
  const DeviceTraits gen12 = default_device_traits(Generation::Gen12);
  CHECK(!gen12.float64 && !gen12.int64 && !gen12.bfloat16);
}

// --- C2 to C4: types, immediates, control codes ------------------------------------------------------------------------------------

void test_types() {
  // Codes of 5.4, a sample per era.
  CHECK(register_type_code(Generation::Gen7, Type::F).value() == 7 && register_type_code(Generation::Gen7, Type::DF).value() == 6);
  CHECK(!register_type_code(Generation::Gen6, Type::DF).has_value() && !register_type_code(Generation::Gen7_5, Type::Q).has_value());
  CHECK(register_type_code(Generation::Gen9, Type::HF).value() == 10 && register_type_code(Generation::Gen11, Type::HF).value() == 8);
  CHECK(!register_type_code(Generation::Gen11, Type::DF).has_value());
  CHECK(register_type_code(Generation::Gen12, Type::UB).value() == 0 && register_type_code(Generation::Gen12, Type::F).value() == 10);
  CHECK(register_type_code(Generation::Gen12, Type::BF).value() == 13 && !register_type_code(Generation::Xe3, Type::BF8).has_value());
  CHECK(register_type_code(Generation::Xe3P, Type::BF8).value() == 8 && register_type_code(Generation::Xe3P, Type::HF8).value() == 12);
  CHECK(immediate_type_code(Generation::Gen9, Type::VF).value() == 5 && immediate_type_code(Generation::Gen11, Type::VF).value() == 11);
  CHECK(immediate_type_code(Generation::Gen12, Type::UV).value() == 0 && immediate_type_code(Generation::Gen12, Type::V).value() == 4);
  CHECK(!immediate_type_code(Generation::Gen5, Type::UV).has_value() && immediate_type_code(Generation::Gen6, Type::UV).value() == 4);
  CHECK(!immediate_type_code(Generation::Gen9, Type::B).has_value());
  CHECK(immediate_type_code(Generation::Gen9, Type::HF).value() == 11 && immediate_type_code(Generation::Gen9, Type::DF).value() == 10);
  // Every code round-trips in every generation, and no code means two types.
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    for (uint32_t ti = 0; ti < kTypeCount; ++ti) {
      const Type t = static_cast<Type>(ti);
      if (const Optional<uint8_t> c = register_type_code(g, t); c.has_value()) CHECK(register_type_from_code(g, c.value()).value() == t);
      if (const Optional<uint8_t> c = immediate_type_code(g, t); c.has_value()) CHECK(immediate_type_from_code(g, c.value()).value() == t);
      if (const Optional<uint8_t> c = three_source_type_code(g, t); c.has_value())
        CHECK(three_source_type_from_code(g, c.value(), type_is_float(t)).value() == t);
    }
    CHECK(!register_type_from_code(g, 15).has_value());
  }
  CHECK(!three_source_type_code(Generation::Gen6, Type::F).has_value());
  CHECK(three_source_type_code(Generation::Gen7, Type::DF).value() == 3 && !three_source_type_code(Generation::Gen7, Type::HF).has_value());
  CHECK(three_source_type_code(Generation::Gen11, Type::F).value() == 1 && three_source_type_code(Generation::Gen11, Type::B).value() == 5);
  CHECK(three_source_type_code(Generation::Gen12, Type::Q).value() == 7 && three_source_type_code(Generation::Gen12, Type::BF).value() == 5);
  CHECK(!three_source_type_from_code(Generation::Gen12, 0, true).has_value() && three_source_type_from_code(Generation::Xe3P, 0, true).value() == Type::BF8);
  CHECK(!three_source_type_from_code(Generation::Gen11, 6, false).has_value() && !three_source_type_from_code(Generation::Gen11, 2, true).has_value());
  // The Gen12 short code is the long code's low three bits (5.4: bit 3 marks a float).
  for (uint32_t ti = 0; ti < kTypeCount; ++ti) {
    const Type t = static_cast<Type>(ti);
    const Optional<uint8_t> l = register_type_code(Generation::Xe3P, t), s = three_source_type_code(Generation::Xe3P, t);
    if (l.has_value() && s.has_value()) CHECK((l.value() & 7) == s.value() && ((l.value() >> 3) != 0) == type_is_float(t));
  }
  // Device support.
  DeviceTraits d = default_device_traits(Generation::Gen12);
  CHECK(!register_type_supported(d, Type::DF) && register_type_supported(d, Type::F));
  d.float64 = true;
  CHECK(register_type_supported(d, Type::DF));
  CHECK(type_size(Type::DF) == 8 && type_size(Type::V) == 2 && type_size(Type::VF) == 4 && type_size(Type::HF8) == 1);
}

void test_immediates() {
  CHECK(replicate16(0x3C00) == 0x3C003C00u);
  const int8_t v[8] = {0, 1, 2, 3, -1, -2, -8, 7};
  const Optional<uint32_t> pv = pack_v(v);
  CHECK(pv.has_value() && pv.value() == 0x78EF3210u);
  for (uint32_t i = 0; i < 8; ++i) CHECK(v_element(pv.value(), i) == v[i]);
  const int8_t bad_v[8] = {8, 0, 0, 0, 0, 0, 0, 0};
  CHECK(!pack_v(bad_v).has_value());
  const uint8_t uv[8] = {0, 1, 2, 3, 4, 5, 6, 15};
  CHECK(pack_uv(uv).value() == 0xF6543210u && uv_element(0xF6543210u, 7) == 15);
  const uint8_t bad_uv[8] = {16, 0, 0, 0, 0, 0, 0, 0};
  CHECK(!pack_uv(bad_uv).has_value());
  // VF: 1.0 = exponent 3, mantissa 0 = 0x30; 0.5 = 0x20; -2.5 = sign, exponent 4, mantissa 0.25*16=4 -> 0xC4; 15.5 = 0x6F; 31.0 = 0x7F
  // (the largest).
  CHECK(vf_from_f32_bits(0x3F800000u).value() == 0x30 && vf_to_f32_bits(0x30) == 0x3F800000u);
  CHECK(vf_from_f32_bits(0x3F000000u).value() == 0x20);
  CHECK(vf_from_f32_bits(0xC0200000u).value() == 0xC4 && vf_to_f32_bits(0xC4) == 0xC0200000u);
  CHECK(vf_from_f32_bits(0x41780000u).value() == 0x6F && vf_from_f32_bits(0x41F80000u).value() == 0x7F);
  CHECK(vf_from_f32_bits(0).value() == 0x00 && vf_from_f32_bits(0x80000000u).value() == 0x80);
  CHECK(vf_to_f32_bits(0x80) == 0x80000000u && vf_to_f32_bits(0) == 0);
  CHECK(vf_from_f32_bits(0x41800000u).value() == 0x70 && !vf_from_f32_bits(0x42000000u).has_value());   // 16.0 fits, 32.0 is too large
  CHECK(!vf_from_f32_bits(0x3E000000u).has_value());   // 0.125: the zero code
  CHECK(vf_from_f32_bits(0x3E080000u).value() == 0x01);  // 0.1328125 = 2^-3 * (1 + 1/16)
  CHECK(!vf_from_f32_bits(0x3F800001u).has_value());   // too many mantissa bits
  CHECK(!vf_from_f32_bits(0x7F800000u).has_value() && !vf_from_f32_bits(0x7FC00000u).has_value());
  CHECK(!vf_from_f32_bits(0x00000001u).has_value());
  // Every VF byte converts to a float that converts back.
  for (uint32_t b = 1; b < 256; ++b) {
    if (b == 0x80) continue;
    CHECK(vf_from_f32_bits(vf_to_f32_bits(static_cast<uint8_t>(b))).value() == b);
  }
  const uint32_t four[4] = {0x3F800000u, 0x40000000u, 0, 0xBF800000u};
  CHECK(pack_vf(four).value() == 0xB0004030u);
  const uint32_t bad_four[4] = {0x3F800000u, 0x3F800001u, 0, 0};
  CHECK(!pack_vf(bad_four).has_value());
}

void test_control_codes() {
  CHECK(exec_size_code(1).value() == 0 && exec_size_code(32).value() == 5 && !exec_size_code(64).has_value() && !exec_size_code(3).has_value());
  CHECK(!exec_size_code(0).has_value() && exec_size_from_code(4) == 16 && exec_size_from_code(6) == 0);
  CHECK(hstride_code(0).value() == 0 && hstride_code(4).value() == 3 && !hstride_code(8).has_value() && !hstride_code(3).has_value());
  CHECK(width_code(16).value() == 4 && !width_code(32).has_value());
  CHECK(vstride_code(Generation::Gen9, 32).value() == 6 && vstride_code(Generation::Gen9, kVxH).value() == 15);
  CHECK(!vstride_code(Generation::Xe2, 32).has_value() && vstride_code(Generation::Xe2, kVxH).value() == 7 && vstride_code(Generation::Xe2, 16).value() == 5);
  CHECK(vstride_from_code(Generation::Gen12, 15).value() == kVxH && !vstride_from_code(Generation::Gen12, 7).has_value());
  CHECK(vstride_from_code(Generation::Xe2, 7).value() == kVxH && !vstride_from_code(Generation::Xe2, 6).has_value());
  for (uint32_t c = 0; c <= 6; ++c)
    CHECK(vstride_code(Generation::Gen9, vstride_from_code(Generation::Gen9, static_cast<uint8_t>(c)).value()).value() == c);
  CHECK(three_source_vstride_code(Generation::Gen11, 2, 4).value() == 1 && !three_source_vstride_code(Generation::Gen11, 1, 4).has_value());
  CHECK(three_source_vstride_code(Generation::Gen12, 1, 4).value() == 1 && three_source_vstride_code(Generation::Gen12, 8, 4).value() == 3);
  CHECK(three_source_vstride_code(Generation::Gen12, 16, 2).value() == 3 && !three_source_vstride_code(Generation::Gen12, 16, 4).has_value());
  CHECK(three_source_vstride_from_code(Generation::Gen11, 1, 4) == 2 && three_source_vstride_from_code(Generation::Gen12, 3, 2) == 8);
}

}  // namespace

int main() {
  test_word();
  test_field_tables();
  test_opcodes();
  test_compaction_tables();
  test_generations();
  test_types();
  test_immediates();
  test_control_codes();
  if (g_failed) {
    printf("IntelEuTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuTablesTest: all passed\n");
  return 0;
}
