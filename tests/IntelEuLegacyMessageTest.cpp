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

// Host test of the Gen4 to Gen6 messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.5 and 11.11.10; checklist item G13):
//   - the math shared function: descriptor bits 3:0 to 7 of 11.5, the lengths of every function, refusals, every descriptor value through
//     the parser, the SIMD8 SEND and the SIMD16 pair;
//   - the data port: message types and control per generation against the Encoding companion's dp_* positions (instruction bit - 96),
//     read target caches, write commit, payload lengths, refusals, every function-control value through the parser per SFID;
//   - scratch messages and offsets, dual-block offsets, the streamed vertex buffer header, SENDs encoded and decoded;
//   - the thread spawner fields and the documented descriptors (0x07100001, 0x02000001, 0x02000011, 0x12), the root's spawn payload.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using LOp = LegacyDataPortOp;

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const Generation kOld[] = {Generation::Gen4, Generation::G45, Generation::Gen5, Generation::Gen6};

uint32_t desc_value(Generation g, const Optional<Descriptor>& d) {
  if (!d.has_value()) return 0xFFFFFFFFu;
  const Optional<uint32_t> v = make_descriptor(g, d.value());
  return v.has_value() ? v.value() : 0xFFFFFFFEu;
}

bool word_round_trip(const DeviceTraits& d, const Instruction& inst, bool exact) {
  Word128 w, again;
  if (encode(d, inst, w) != EncodeStatus::Ok) return false;
  Instruction back;
  if (decode(d, w, back) != DecodeStatus::Ok || encode(d, back, again) != EncodeStatus::Ok) return false;
  if (exact && !(back == inst)) return false;
  return again.qw[0] == w.qw[0] && again.qw[1] == w.qw[1];
}

// --- Math ----------------------------------------------------------------------------------------------------------------------------

void test_math() {
  for (Generation g : kAll) {
    Gen4MathMessage m;
    CHECK(gen4_math_descriptor(g, m).has_value() == (g <= Generation::Gen5));
  }
  const Generation g = Generation::Gen5;
  for (uint32_t f = 0; f < 16; ++f) {
    Gen4MathMessage m;
    m.function = static_cast<uint8_t>(f);
    const bool ok = (f >= 1 && f <= 8) || (f >= 10 && f <= 13);
    const Optional<Descriptor> d = gen4_math_descriptor(g, m);
    CHECK(d.has_value() == ok);
    if (!d.has_value()) continue;
    CHECK(d.value().mlen == ((f == 10 || f >= 11) ? 2 : 1));
    CHECK(d.value().rlen == ((f == 8 || f == 11) ? 2 : 1));
    CHECK(d.value().function_control == f && !d.value().header_present);
    m.signed_int = true;
    CHECK(gen4_math_descriptor(g, m).has_value() == (f >= 11 && f <= 13));
  }
  Gen4MathMessage all;
  all.function = e::kElkMathFunctionIntDivQuotient;
  all.signed_int = all.partial_precision = all.saturate = all.scalar = true;
  CHECK(gen4_math_descriptor(g, all).value().function_control == (12u | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7));
  // Every function-control and length value through the parser.
  for (Generation x : {Generation::Gen4, Generation::G45, Generation::Gen5}) {
    uint32_t accepted = 0;
    for (uint32_t fc = 0; fc < 0x400; ++fc)
      for (uint8_t mlen = 1; mlen <= 2; ++mlen)
        for (uint8_t rlen = 1; rlen <= 2; ++rlen) {
          Descriptor d;
          d.mlen = mlen;
          d.rlen = rlen;
          d.function_control = fc;
          const Optional<Gen4MathMessage> p = parse_gen4_math_descriptor(x, make_descriptor(x, d).value());
          if (!p.has_value()) continue;
          ++accepted;
          CHECK(gen4_math_descriptor(x, p.value()).value() == d);
        }
    // 12 functions x 8 precision/saturate/scalar combinations, the 3 integer divisions also signed.
    CHECK(accepted == 12 * 8 + 3 * 8);
  }
  // SENDs.
  for (Generation x : {Generation::Gen4, Generation::G45, Generation::Gen5}) {
    const DeviceTraits d = default_device_traits(x);
    Gen4MathSend s;
    s.message.function = e::kElkMathFunctionSqrt;
    s.dst = grf_dst(20, 0, Type::F);
    s.src = grf(10, 0, Type::F);
    s.base_mrf = 2;
    const Optional<InstructionSequence> one = gen4_math_sends(d, s);
    CHECK(one.has_value() && one.value().count == 1);
    if (one.has_value()) {
      const Instruction& i = one.value().items[0];
      CHECK(i.send.sfid == 1 && i.send.base_mrf == 2 && i.exec_size == 8 && word_round_trip(d, i, false));
      CHECK(parse_gen4_math_descriptor(x, i.send.desc).value().function == e::kElkMathFunctionSqrt);
      CHECK(!parse_gen4_math_descriptor(x, i.send.desc).value().scalar);
    }
    s.exec_size = 16;
    const Optional<InstructionSequence> two = gen4_math_sends(d, s);
    CHECK(two.has_value() && two.value().count == 2);
    if (two.has_value()) {
      const Instruction& b = two.value().items[1];
      CHECK(b.compression == 1 && b.src[0].nr == 11 && b.dst.nr == 21 && b.send.base_mrf == 3 && word_round_trip(d, b, false));
    }
    s.src = grf(10, 0, Type::F, kScalarRegion);
    const Optional<InstructionSequence> sc = gen4_math_sends(d, s);
    CHECK(sc.has_value() && sc.value().items[1].src[0].nr == 10 &&
          parse_gen4_math_descriptor(x, sc.value().items[0].send.desc).value().scalar);
    s.message.function = e::kElkMathFunctionPow;   // two operands: SIMD8 only
    CHECK(!gen4_math_sends(d, s).has_value());
    s.exec_size = 8;
    CHECK(gen4_math_sends(d, s).has_value());
    s.base_mrf = 15;   // the second operand would be m16
    CHECK(!gen4_math_sends(d, s).has_value());
    s.base_mrf = 1;
    s.message.function = e::kElkMathFunctionSincos;
    s.exec_size = 16;
    CHECK(!gen4_math_sends(d, s).has_value());
    s.exec_size = 4;
    CHECK(!gen4_math_sends(d, s).has_value());
  }
}

// --- Data port -----------------------------------------------------------------------------------------------------------------------

LegacyDataPortMessage sample(Generation g, LOp op) {
  LegacyDataPortMessage m;
  m.op = op;
  m.binding_table_index = 9;
  if (op == LOp::DwordScatteredRead || op == LOp::DwordScatteredWrite) m.dwords = 16;
  if (op == LOp::OwordBlockRead || op == LOp::UnalignedOwordBlockRead || op == LOp::OwordBlockWrite) m.owords = 4;
  const bool read = op <= LOp::DwordScatteredRead;
  if (read) m.cache = g == Generation::Gen6 ? LegacyReadCache::Render : LegacyReadCache::Sampler;
  else m.commit = true;
  return m;
}

void test_data_port_fields() {
  // Field positions: dp_read_msg_type 109:108 (Gen4), 109:107 (G45, Gen5), 112:109 (Gen6); dp_write_msg_type 110:108, 112:109 (Gen6);
  // dp_read_target_cache 111:110; dp_write_commit 111, 113 (Gen6); controls from bit 104.
  struct Row { Generation g; LOp op; uint32_t fc; uint8_t sfid; uint8_t mlen, rlen; };
  const Row rows[] = {
      {Generation::Gen4, LOp::OwordDualBlockRead, 9u | 1u << 12 | 2u << 14, 4, 2, 1},
      {Generation::G45, LOp::OwordDualBlockRead, 9u | 2u << 11 | 2u << 14, 4, 2, 1},
      {Generation::Gen5, LOp::DwordScatteredRead, 9u | 3u << 8 | 6u << 11 | 2u << 14, 4, 3, 2},
      {Generation::Gen4, LOp::DwordScatteredRead, 9u | 3u << 8 | 3u << 12 | 2u << 14, 4, 3, 2},
      {Generation::Gen6, LOp::DwordScatteredRead, 9u | 3u << 8 | 6u << 13, 5, 3, 2},
      {Generation::Gen6, LOp::UnalignedOwordBlockRead, 9u | 3u << 8 | 5u << 13, 5, 1, 2},
      {Generation::Gen6, LOp::OwordDualBlockRead, 9u | 2u << 13, 5, 2, 1},
      {Generation::Gen4, LOp::OwordBlockWrite, 9u | 3u << 8 | 0u << 12 | 1u << 15, 5, 3, 1},
      {Generation::Gen5, LOp::OwordDualBlockWrite, 9u | 1u << 12 | 1u << 15, 5, 3, 1},
      {Generation::Gen5, LOp::DwordScatteredWrite, 9u | 3u << 8 | 3u << 12 | 1u << 15, 5, 5, 1},
      {Generation::Gen6, LOp::OwordBlockWrite, 9u | 3u << 8 | 8u << 13 | 1u << 17, 5, 3, 1},
      {Generation::Gen6, LOp::OwordDualBlockWrite, 9u | 9u << 13 | 1u << 17, 5, 3, 1},
      {Generation::Gen6, LOp::DwordScatteredWrite, 9u | 3u << 8 | 11u << 13 | 1u << 17, 5, 5, 1},
      {Generation::Gen6, LOp::StreamedVertexBufferWrite, 9u | 13u << 13 | 1u << 17, 5, 1, 1},
  };
  for (const Row& r : rows) {
    const LegacyDataPortMessage m = sample(r.g, r.op);
    const Optional<Descriptor> d = legacy_data_port_descriptor(r.g, m);
    CHECK(d.has_value());
    if (!d.has_value()) continue;
    CHECK(d.value().function_control == r.fc && d.value().mlen == r.mlen && d.value().rlen == r.rlen);
    CHECK(d.value().header_present == (r.g >= Generation::Gen5));
    CHECK(legacy_data_port_layout(r.g, m).value().sfid == r.sfid);
  }
  // Availability.
  for (Generation g : kAll) {
    for (uint32_t i = 0; i < kLegacyDataPortOpCount; ++i) {
      const LOp op = static_cast<LOp>(i);
      const bool gen6_only = op == LOp::UnalignedOwordBlockRead || op == LOp::StreamedVertexBufferWrite;
      CHECK(legacy_data_port_layout(g, sample(g, op)).has_value() == (g <= Generation::Gen6 && (!gen6_only || g == Generation::Gen6)));
    }
  }
  // Read caches: Gen4/5 field values 0 to 2 to SFID 4; Gen6 render 5, sampler 4, constant 9, no data cache.
  for (Generation g : kOld) {
    LegacyDataPortMessage m = sample(g, LOp::OwordBlockRead);
    for (uint32_t c = 0; c < 4; ++c) {
      m.cache = static_cast<LegacyReadCache>(c);
      const Optional<DataPortLayout> l = legacy_data_port_layout(g, m);
      if (g <= Generation::Gen5) {
        CHECK(l.has_value() == (c <= 2));
        if (l.has_value()) CHECK(l.value().sfid == 4 && ((legacy_data_port_descriptor(g, m).value().function_control >> 14) & 3u) == c);
      } else {
        const uint8_t expect[4] = {0, 5, 4, 9};
        CHECK(l.has_value() == (c != 0));
        if (l.has_value()) CHECK(l.value().sfid == expect[c]);
      }
    }
  }
  // Block sizes and registers.
  const Generation g = Generation::Gen5;
  LegacyDataPortMessage b = sample(g, LOp::OwordBlockRead);
  const uint8_t owords[] = {1, 1, 2, 4, 8};
  const uint8_t regs[] = {1, 1, 1, 2, 4};
  for (uint32_t i = 0; i < 5; ++i) {
    b.owords = owords[i];
    b.high_oword = i == 1;
    CHECK(((legacy_data_port_descriptor(g, b).value().function_control >> 8) & 7u) == i);
    CHECK(legacy_data_port_layout(g, b).value().response == regs[i]);
  }
  // Refusals.
  b.owords = 16;
  b.high_oword = false;
  CHECK(!legacy_data_port_layout(g, b).has_value());
  b.owords = 2;
  b.high_oword = true;
  CHECK(!legacy_data_port_layout(g, b).has_value());
  LegacyDataPortMessage x = sample(g, LOp::OwordBlockRead);
  x.commit = true;   // a write flag
  CHECK(!legacy_data_port_layout(g, x).has_value());
  x = sample(g, LOp::OwordBlockWrite);
  x.cache = LegacyReadCache::Render;   // a read field
  CHECK(!legacy_data_port_layout(g, x).has_value());
  x = sample(g, LOp::DwordScatteredRead);
  x.dwords = 4;
  CHECK(!legacy_data_port_layout(g, x).has_value());
  x.dwords = 8;
  x.owords = 2;
  CHECK(!legacy_data_port_layout(g, x).has_value());
  x = sample(g, LOp::OwordDualBlockRead);
  x.owords = 4;   // only the one-OWord form is documented
  CHECK(!legacy_data_port_layout(g, x).has_value());
  x = sample(g, LOp::OwordBlockRead);
  x.op = static_cast<LOp>(kLegacyDataPortOpCount);
  CHECK(!legacy_data_port_layout(g, x).has_value());
}

void test_data_port_parser() {
  for (Generation g : kOld) {
    uint32_t accepted = 0;
    const uint32_t fc_bits = g <= Generation::G45 ? 16 : 19;
    for (uint8_t sfid : {uint8_t(4), uint8_t(5), uint8_t(9), uint8_t(1)}) {
      // Every value of bits 18:8 (bits 7:0 are the binding table index), with the lengths of each candidate message.
      for (uint32_t hi = 0; hi < (1u << (fc_bits - 8)); ++hi) {
        const uint32_t fc = (hi << 8) | 0x5Au;
        for (uint8_t mlen = 1; mlen <= 5; ++mlen) {
          for (uint8_t rlen = 0; rlen <= 4; ++rlen) {
            Descriptor d;
            d.mlen = mlen;
            d.rlen = rlen;
            d.header_present = g >= Generation::Gen5;
            d.function_control = fc;
            const Optional<uint32_t> v = make_descriptor(g, d);
            if (!v.has_value()) continue;
            const Optional<LegacyDataPortMessage> p = parse_legacy_data_port_descriptor(g, sfid, v.value());
            if (!p.has_value()) continue;
            ++accepted;
            CHECK(p.value().binding_table_index == 0x5A);
            CHECK(desc_value(g, legacy_data_port_descriptor(g, p.value())) == v.value());
            CHECK(legacy_data_port_layout(g, p.value()).value().sfid == sfid);
          }
        }
      }
    }
    CHECK(accepted > 20);
    // The header bit must be set from Gen5.
    if (g >= Generation::Gen5) {
      Descriptor d = legacy_data_port_descriptor(g, sample(g, LOp::OwordBlockWrite)).value();
      d.header_present = false;
      CHECK(!parse_legacy_data_port_descriptor(g, 5, make_descriptor(g, d).value()).has_value());
    }
  }
  CHECK(!parse_legacy_data_port_descriptor(Generation::Gen7, 5, 0).has_value());
}

void test_helpers_and_sends() {
  for (Generation g : kAll) {
    const bool old = g <= Generation::Gen6;
    const Optional<LegacyDataPortMessage> sr = legacy_scratch_message(g, false, 2, false);
    CHECK(sr.has_value() == old);
    if (sr.has_value()) {
      CHECK(sr.value().binding_table_index == 255 && sr.value().owords == 4 &&
            sr.value().cache == (g == Generation::Gen6 ? LegacyReadCache::Render : LegacyReadCache::Data));
      CHECK(legacy_data_port_layout(g, sr.value()).value().response == 2);
      const LegacyDataPortMessage sw = legacy_scratch_message(g, true, 1, true).value();
      CHECK(sw.op == LOp::OwordBlockWrite && sw.owords == 2 && sw.commit && legacy_data_port_descriptor(g, sw).value().mlen == 2 &&
            legacy_data_port_descriptor(g, sw).value().rlen == 1);
      CHECK(!legacy_scratch_message(g, true, 4, false).has_value() && !legacy_scratch_message(g, false, 1, true).has_value());
      CHECK(legacy_scratch_offset(g, 0x120).value() == (g == Generation::Gen6 ? 0x12u : 0x120u));
      CHECK(legacy_scratch_offset(g, 0x121).has_value() == (g != Generation::Gen6));
    }
    CHECK(dual_block_next_offset(g, 32).has_value() == (g <= Generation::Gen7_5));
    if (g <= Generation::Gen7_5) {
      CHECK(dual_block_next_offset(g, 32).value() == (g <= Generation::Gen5 ? 48u : 33u));
      CHECK(!dual_block_next_offset(g, 0xFFFFFFFFu).has_value());
      const DeviceTraits d = default_device_traits(g);
      const Optional<InstructionSequence> s = dual_block_offsets_code(d, grf(12, 0, Type::UD), immediate(Type::UD, 4), grf(13, 4, Type::UD));
      CHECK(s.has_value() && s.value().count == 2 && s.value().items[0].dst.subnr == 0 && s.value().items[1].dst.subnr == 16 &&
            s.value().items[1].src[0].subnr == 4);
    }
  }
  // Streamed vertex buffer header (Gen6, into an MRF).
  {
    const DeviceTraits d = default_device_traits(Generation::Gen6);
    Operand mrf = grf(3, 0, Type::UD);
    mrf.file = RegFile::Mrf;
    const Optional<InstructionSequence> s = svb_write_header_code(d, mrf, grf(20, 16, Type::UD), grf(21, 0, Type::UD));
    CHECK(s.has_value() && s.value().count == 2 && s.value().items[0].exec_size == 4 && s.value().items[0].src[0].subnr == 16 &&
          s.value().items[1].dst.subnr == 20 && s.value().items[1].dst.file == RegFile::Mrf);
    if (s.has_value()) for (const Instruction& i : s.value().view()) CHECK(word_round_trip(d, i, false));
    CHECK(!svb_write_header_code(d, mrf, grf(20, 8, Type::UD), grf(21, 0, Type::UD)).has_value());
    CHECK(!svb_write_header_code(default_device_traits(Generation::Gen5), grf(3, 0, Type::UD), grf(20, 0, Type::UD), grf(21, 0, Type::UD)).has_value());
    const Optional<InstructionSequence> h = legacy_block_header_code(d, mrf, immediate(Type::UD, 0x40));
    CHECK(h.has_value() && h.value().count == 2 && h.value().items[1].dst.subnr == 8);
  }
  // SENDs: Gen4/5 from a GRF through the implied move, Gen6 from an MRF.
  for (Generation g : kOld) {
    const DeviceTraits d = default_device_traits(g);
    for (uint32_t i = 0; i < kLegacyDataPortOpCount; ++i) {
      const LegacyDataPortMessage m = sample(g, static_cast<LOp>(i));
      const Optional<DataPortLayout> l = legacy_data_port_layout(g, m);
      if (!l.has_value()) continue;
      LegacyDataPortSend s;
      s.message = m;
      s.payload = grf(0, 0, Type::UD);
      if (g == Generation::Gen6) {
        s.payload = grf(1, 0, Type::UD);
        s.payload.file = RegFile::Mrf;
      } else {
        s.base_mrf = 1;
      }
      s.response = l.value().response ? grf_dst(30, 0, Type::UD) : null_operand(Type::UW);
      const Optional<Instruction> inst = build_legacy_data_port_send(d, s);
      CHECK(inst.has_value());
      if (!inst.has_value()) continue;
      CHECK(word_round_trip(d, inst.value(), true));
      CHECK(inst.value().send.sfid == l.value().sfid);
      const Optional<LegacyDataPortMessage> back = parse_legacy_data_port_descriptor(g, inst.value().send.sfid, inst.value().send.desc);
      CHECK(back.has_value() && back.value() == m);
      s.response = l.value().response ? null_operand(Type::UW) : grf_dst(30, 0, Type::UD);
      CHECK(!build_legacy_data_port_send(d, s).has_value());
    }
  }
}

// --- Thread spawner ------------------------------------------------------------------------------------------------------------------

void test_thread_spawner() {
  ThreadSpawnerMessage spawn;
  spawn.spawn = true;
  CHECK((desc_value(Generation::Gen4, thread_spawner_descriptor(Generation::Gen4, spawn)) | 7u << 24) == 0x07100001u);
  CHECK(desc_value(Generation::Gen5, thread_spawner_descriptor(Generation::Gen5, spawn)) == 0x02000001u);
  spawn.no_dereference = true;
  CHECK(desc_value(Generation::Gen5, thread_spawner_descriptor(Generation::Gen5, spawn)) == 0x02000011u);
  ThreadSpawnerMessage child_end;
  child_end.child = true;
  child_end.no_dereference = true;
  CHECK(thread_spawner_descriptor(Generation::Gen5, child_end).value().function_control == 0x12u);
  ThreadSpawnerMessage root_end;
  CHECK(thread_spawner_descriptor(Generation::Gen4, root_end).value().function_control == 0 &&
        thread_spawner_descriptor(Generation::Gen4, root_end).value().mlen == 1);
  for (Generation g : kAll) {
    CHECK(thread_spawner_descriptor(g, root_end).has_value() == (g <= Generation::Gen8));
    CHECK(thread_spawner_descriptor(g, spawn).has_value() == (g <= Generation::Gen5));
    ThreadSpawnerMessage eot;
    eot.no_dereference = true;
    CHECK(thread_spawner_descriptor(g, eot).has_value() == (g <= Generation::Gen8));
    // Parser: exactly the 16 (Gen4/5) or 2 (Gen6 to Gen8) messages.
    if (g > Generation::Gen8) continue;
    uint32_t accepted = 0;
    for (uint32_t fc = 0; fc < 256; ++fc) {
      Descriptor d;
      d.mlen = 1;
      d.function_control = fc;
      const Optional<ThreadSpawnerMessage> p = parse_thread_spawner_descriptor(g, make_descriptor(g, d).value());
      if (!p.has_value()) continue;
      ++accepted;
      CHECK(thread_spawner_descriptor(g, p.value()).value().function_control == fc);
    }
    CHECK(accepted == (g <= Generation::Gen5 ? 16u : 2u));
  }
  // The root's spawn payload.
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5}) {
    const DeviceTraits d = default_device_traits(g);
    const Optional<InstructionSequence> s = spawn_child_code(d, grf(40, 0, Type::UD), 0x20, 3, 0x45, immediate(Type::UD, 7));
    CHECK(s.has_value() && s.value().count == 6);
    if (!s.has_value()) continue;
    const InstructionSequence& q = s.value();
    CHECK(q.items[1].op == Mnemonic::Add && q.items[1].dst.subnr == 8 && q.items[1].src[0].subnr == 8 && q.items[1].src[1].imm == 0x20);
    CHECK(q.items[2].op == Mnemonic::And && q.items[2].src[0].file == RegFile::Arf && q.items[2].src[0].nr == arf::kState &&
          q.items[2].src[1].imm == 0xFFFF && q.items[2].dst.subnr == 12);
    CHECK(q.items[3].src[0].imm == ((3u << 10) | 0x45u) && q.items[3].dst.subnr == 16);
    CHECK(q.items[4].src[0].imm == 7 && q.items[4].dst.subnr == 24);
    CHECK(q.items[5].src[0].subnr == 24 && q.items[5].src[1].imm == 0x00FFFFFFu && q.items[5].dst.subnr == 28);
    for (const Instruction& i : q.view()) CHECK(word_round_trip(d, i, false));
    CHECK(!spawn_child_code(d, grf(40, 0, Type::UD), 0, 64, 0, immediate(Type::UD, 0)).has_value());
    CHECK(!spawn_child_code(d, grf(40, 0, Type::UD), 0, 0, 1024, immediate(Type::UD, 0)).has_value());
  }
  CHECK(!spawn_child_code(default_device_traits(Generation::Gen6), grf(40, 0, Type::UD), 0, 0, 0, immediate(Type::UD, 0)).has_value());
}

}  // namespace

int main() {
  test_math();
  test_data_port_fields();
  test_data_port_parser();
  test_helpers_and_sends();
  test_thread_spawner();
  if (g_failed) {
    printf("IntelEuLegacyMessageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuLegacyMessageTest: all passed\n");
  return 0;
}
