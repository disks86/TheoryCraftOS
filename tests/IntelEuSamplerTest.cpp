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

// Host test of the sampler messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.2 and the Opcodes companion; checklist item G5):
//   - the descriptor fields of every generation land where 11.11.2 and the Encoding companion's SEND table put them (Gen4 return format
//     and two-bit type, G45 four-bit type, Gen5/6 SIMD mode at 17:16, Gen7 and later at 18:17, bits 29, 30 and the Xe2 bit 31);
//   - every message type and SIMD mode of every generation round-trips through the parser, and what a generation lacks is refused;
//   - the header doubleword 2, the sampler state pointer for indices of 16 and more, the run-time index code;
//   - the payload parameter order of the Gen9 table, the Xe2 packed forms, Gen7/8 ld, the Gen5/6 and Gen4 fixed layouts, lengths;
//   - the Xe3P 64-bit descriptor, round trips and bit flips;
//   - a sampler SEND built from the descriptor encodes and decodes on every generation.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSampler.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const SamplerSimd kSimds[] = {SamplerSimd::Simd4x2, SamplerSimd::Simd8, SamplerSimd::Simd16, SamplerSimd::Simd32};

struct Rng {
  uint64_t s;
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return static_cast<uint32_t>(s >> 11);
  }
  uint32_t below(uint32_t n) { return n ? next() % n : 0; }
};

void test_simd_modes() {
  for (Generation g : kAll) {
    for (SamplerSimd s : kSimds) {
      for (bool half : {false, true}) {
        const Optional<uint8_t> m = sampler_simd_mode(g, s, half);
        if (g <= Generation::G45) {
          CHECK(!m.has_value());
          continue;
        }
        bool want = false;
        uint8_t value = 0;
        if (g >= Generation::Xe2) {
          want = s == SamplerSimd::Simd16 || s == SamplerSimd::Simd32;
          value = static_cast<uint8_t>((s == SamplerSimd::Simd16 ? 1 : 2) + (half ? 4 : 0));
        } else if (s == SamplerSimd::Simd4x2) {
          want = !half && g <= Generation::Gen9;
          value = 0;
        } else if (s != SamplerSimd::Simd32) {
          want = !half || g >= Generation::Gen11;
          value = static_cast<uint8_t>((s == SamplerSimd::Simd8 ? 1 : 2) + (half ? 4 : 0));
        }
        CHECK(m.has_value() == want);
        if (want && m.has_value()) CHECK(m.value() == value);
      }
    }
  }
}

void test_message_availability() {
  CHECK(sampler_message_exists(Generation::Gen5, 0) && sampler_message_exists(Generation::Gen5, 7) && sampler_message_exists(Generation::Gen5, 10));
  CHECK(!sampler_message_exists(Generation::Gen5, 8) && !sampler_message_exists(Generation::Gen5, 11));   // gather4 Gen7, sampleinfo Gen6
  CHECK(sampler_message_exists(Generation::Gen6, 11) && !sampler_message_exists(Generation::Gen6, 29));
  CHECK(sampler_message_exists(Generation::Gen7, 29) && !sampler_message_exists(Generation::Gen7, 20) && sampler_message_exists(Generation::Gen7_5, 20));
  CHECK(!sampler_message_exists(Generation::Gen8, 24) && sampler_message_exists(Generation::Gen9, 24) && sampler_message_exists(Generation::Gen9, 28));
  CHECK(!sampler_message_exists(Generation::Gen12_5, 13) && sampler_message_exists(Generation::Xe2, 13) && sampler_message_exists(Generation::Xe2, 0x39));
  CHECK(!sampler_message_exists(Generation::Xe2, 37) && sampler_message_exists(Generation::Xe3, 37));
  CHECK(!sampler_message_exists(Generation::Xe3P, 12) && !sampler_message_exists(Generation::Xe3P, 27) && !sampler_message_exists(Generation::Xe3P, 64));
  // Gen4 table: the value depends on the width.
  CHECK(gen4_sampler_message_type(e::kGfx5SamplerMessageSampleLod, SamplerSimd::Simd16).value() == 1);
  CHECK(gen4_sampler_message_type(e::kGfx5SamplerMessageSampleCompare, SamplerSimd::Simd16).value() == 2);
  CHECK(gen4_sampler_message_type(e::kGfx5SamplerMessageSampleCompare, SamplerSimd::Simd8).value() == 0);
  CHECK(gen4_sampler_message_type(e::kGfx5SamplerMessageSampleDerivs, SamplerSimd::Simd8).value() == 2);
  CHECK(!gen4_sampler_message_type(e::kGfx5SamplerMessageSampleDerivs, SamplerSimd::Simd16).has_value());
  CHECK(!gen4_sampler_message_type(e::kGfx5SamplerMessageSampleLod, SamplerSimd::Simd8).has_value());
  CHECK(gen4_sampler_message_type(e::kGfx5SamplerMessageSampleResinfo, SamplerSimd::Simd4x2).value() == 2);
  CHECK(!gen4_sampler_message_type(e::kGfx5SamplerMessageSample, SamplerSimd::Simd32).has_value());
}

void test_descriptor_positions() {
  // The golden Gen9 render-copy sample: SIMD16, BTI 1, mlen 4, rlen 8 (0x08840001, IntelEuSendTest).
  {
    SamplerMessage m;
    m.type = 0;
    m.simd = SamplerSimd::Simd16;
    m.binding_table_index = 1;
    m.mlen = 4;
    m.rlen = 8;
    const Optional<Descriptor> d = sampler_descriptor(Generation::Gen9, m);
    CHECK(d.has_value() && make_descriptor(Generation::Gen9, d.value()).value() == 0x08840001u);
  }
  // Gen4: return format 13:12, two-bit type 15:14, header always (not a descriptor bit).
  {
    SamplerMessage m;
    m.type = e::kGfx5SamplerMessageSampleLd;
    m.simd = SamplerSimd::Simd16;
    m.gen4_return_format = 2;
    m.binding_table_index = 0x12;
    m.sampler_index = 5;
    m.header = true;
    m.mlen = 7;
    m.rlen = 8;
    const uint32_t v = make_descriptor(Generation::Gen4, sampler_descriptor(Generation::Gen4, m).value()).value();
    CHECK((v & 0xFFFFu) == (0x12u | 5u << 8 | 2u << 12 | 3u << 14));
    const SamplerDescriptorFields f = parse_sampler_descriptor(Generation::Gen4, v);
    CHECK(f.type_field == 3 && f.return_format == 2 && f.binding_table_index == 0x12 && f.sampler_index == 5 && f.header && f.mlen == 7);
    m.header = false;
    CHECK(!sampler_descriptor(Generation::Gen4, m).has_value());
    m.header = true;
    m.gen4_return_format = 1;   // not a return format
    CHECK(!sampler_descriptor(Generation::Gen4, m).has_value());
    m.gen4_return_format = 2;
    CHECK(!sampler_descriptor(Generation::G45, m).has_value());   // G45 has no return format field
    m.gen4_return_format = 0;
    const uint32_t g45 = make_descriptor(Generation::G45, sampler_descriptor(Generation::G45, m).value()).value();
    CHECK(((g45 >> 12) & 0xFu) == 3);
  }
  // Gen5 and Gen6: SIMD mode 17:16; Gen7 and later: 18:17, type 16:12.
  {
    SamplerMessage m;
    m.type = e::kGfx5SamplerMessageSampleResinfo;
    m.simd = SamplerSimd::Simd16;
    m.header = true;
    m.mlen = 3;
    m.rlen = 8;
    const uint32_t g5 = make_descriptor(Generation::Gen5, sampler_descriptor(Generation::Gen5, m).value()).value();
    CHECK(((g5 >> 16) & 3u) == 2 && ((g5 >> 12) & 0xFu) == 10 && ((g5 >> 19) & 1u) == 1);
    m.type = e::kGfx7SamplerMessageSampleLd2dss;
    const uint32_t g7 = make_descriptor(Generation::Gen7, sampler_descriptor(Generation::Gen7, m).value()).value();
    CHECK(((g7 >> 17) & 3u) == 2 && ((g7 >> 12) & 0x1Fu) == 31);
    CHECK(!sampler_descriptor(Generation::Gen6, m).has_value());   // ld2dss starts at Gen7
  }
  // Gen11: 16-bit payload sets bit 29, 16-bit return bit 30.
  {
    SamplerMessage m;
    m.type = 0;
    m.simd = SamplerSimd::Simd16;
    m.half_payload = true;
    m.half_return = true;
    m.mlen = 2;
    m.rlen = 4;
    const uint32_t v = make_descriptor(Generation::Gen11, sampler_descriptor(Generation::Gen11, m).value()).value();
    CHECK(((v >> 17) & 3u) == 2 && ((v >> 29) & 1u) == 1 && ((v >> 30) & 1u) == 1 && (v >> 31) == 0);
    CHECK(!sampler_descriptor(Generation::Gen9, m).has_value());   // H modes from Gen11
    m.half_payload = false;
    CHECK(sampler_descriptor(Generation::Gen8, m).has_value());
    CHECK(!sampler_descriptor(Generation::Gen7_5, m).has_value());   // 16-bit return from Gen8
  }
  // Xe2: type bit 5 in descriptor bit 31.
  {
    SamplerMessage m;
    m.type = e::kXe2SamplerMessageSamplePoCLz;   // 0x39
    m.simd = SamplerSimd::Simd32;
    m.mlen = 4;
    m.rlen = 8;
    const uint32_t v = make_descriptor(Generation::Xe2, sampler_descriptor(Generation::Xe2, m).value()).value();
    CHECK((v >> 31) == 1 && ((v >> 12) & 0x1Fu) == (0x39u & 0x1Fu) && ((v >> 17) & 3u) == 2);
    CHECK(parse_sampler_descriptor(Generation::Xe2, v).type_field == 0x39);
    m.simd = SamplerSimd::Simd8;
    CHECK(!sampler_descriptor(Generation::Xe2, m).has_value());
  }
  // Sampler index above 15 is the header's business.
  SamplerMessage m;
  m.sampler_index = 16;
  m.mlen = 1;
  CHECK(!sampler_descriptor(Generation::Gen9, m).has_value());
}

// Every type and width the generation has round-trips through the descriptor parser.
void test_descriptor_round_trips() {
  for (Generation g : kAll) {
    uint32_t accepted = 0;
    for (uint32_t type = 0; type < 64; ++type) {
      for (SamplerSimd s : kSimds) {
        for (uint32_t flags = 0; flags < 4; ++flags) {
          SamplerMessage m;
          m.type = static_cast<uint8_t>(type);
          m.simd = s;
          m.half_payload = flags & 1;
          m.half_return = flags & 2;
          m.binding_table_index = static_cast<uint8_t>(type * 7);
          m.sampler_index = static_cast<uint8_t>(type & 15);
          m.header = g <= Generation::G45 || (type & 1);
          m.mlen = 5;
          m.rlen = 4;
          const Optional<Descriptor> d = sampler_descriptor(g, m);
          bool want;
          if (g <= Generation::G45) {
            want = !m.half_payload && !m.half_return && gen4_sampler_message_type(m.type, s).has_value();
          } else {
            want = sampler_message_exists(g, m.type) && sampler_simd_mode(g, s, m.half_payload).has_value() &&
                   (!m.half_return || g >= Generation::Gen8) && (g >= Generation::Gen7 || type < 16);
          }
          CHECK(d.has_value() == want);
          if (!d.has_value()) continue;
          ++accepted;
          const Optional<uint32_t> v = make_descriptor(g, d.value());
          CHECK(v.has_value());
          if (!v.has_value()) continue;
          const SamplerDescriptorFields f = parse_sampler_descriptor(g, v.value());
          CHECK(f.binding_table_index == m.binding_table_index && f.sampler_index == m.sampler_index && f.header == m.header &&
                f.mlen == 5 && f.rlen == 4);
          if (g <= Generation::G45) {
            CHECK(f.type_field == gen4_sampler_message_type(m.type, s).value());
          } else {
            CHECK(f.type_field == m.type && f.simd_field == sampler_simd_mode(g, s, m.half_payload).value());
            CHECK(f.return_format == (m.half_return ? 1 : 0));
          }
          if (g < Generation::Gen12) CHECK((v.value() >> 31) == 0);   // bit 31 is EOT before Gen12
        }
      }
    }
    CHECK(accepted > 0);
  }
}

void test_header() {
  SamplerHeaderControl c;
  c.offset_u = -8;
  c.offset_v = 7;
  c.offset_r = -1;
  c.write_disable = 0xA;
  c.gather_component = 3;
  c.pixel_null_mask = true;
  CHECK(sampler_header_dw2(c).value() == (0xFu | 7u << 4 | 8u << 8 | 0xAu << 12 | 3u << 16 | 1u << 23));
  SamplerHeaderControl bad = c;
  bad.offset_u = 8;
  CHECK(!sampler_header_dw2(bad).has_value());
  bad = c;
  bad.offset_r = -9;
  CHECK(!sampler_header_dw2(bad).has_value());
  bad = c;
  bad.write_disable = 0xF;
  CHECK(!sampler_header_dw2(bad).has_value());
  bad = c;
  bad.gather_component = 4;
  CHECK(!sampler_header_dw2(bad).has_value());
  CHECK(sampler_header_dw2(SamplerHeaderControl{}).value() == 0);

  CHECK(sampler_state_offset(5).descriptor_index == 5 && sampler_state_offset(5).pointer_add == 0);
  CHECK(sampler_state_offset(17).descriptor_index == 1 && sampler_state_offset(17).pointer_add == 256);
  CHECK(sampler_state_offset(47).descriptor_index == 15 && sampler_state_offset(47).pointer_add == 512);

  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    SamplerHeaderRequest r;
    r.header = grf(30, 0, Type::UD);
    r.control.offset_u = 1;
    // Index below 16: copy r0, DW2.
    Optional<InstructionSequence> s = sampler_header_code(d, r);
    CHECK(s.has_value() && s.value().count == 2);
    if (s.has_value()) {
      const InstructionSequence& q = s.value();
      CHECK(q.items[0].op == Mnemonic::Mov && q.items[0].src[0].nr == 0 && q.items[0].exec_size == (g >= Generation::Xe2 ? 16 : 8));
      CHECK(q.items[1].op == Mnemonic::Mov && q.items[1].dst.subnr == 8 && q.items[1].src[0].imm == 0x100u && q.items[1].exec_size == 1);
    }
    // Index 20: Gen11 and later mask r0.3 first.
    r.sampler_index = 20;
    s = sampler_header_code(d, r);
    CHECK(s.has_value());
    if (s.has_value()) {
      const InstructionSequence& q = s.value();
      if (g >= Generation::Gen11) {
        CHECK(q.count == 4 && q.items[2].op == Mnemonic::And && q.items[2].src[0].nr == 0 && q.items[2].src[0].subnr == 12 &&
              q.items[2].src[1].imm == 0xFFFFFFE0u && q.items[2].dst.subnr == 12);
        CHECK(q.items[3].op == Mnemonic::Add && q.items[3].src[0].nr == 30 && q.items[3].src[0].subnr == 12 && q.items[3].src[1].imm == 256);
      } else {
        CHECK(q.count == 3 && q.items[2].op == Mnemonic::Add && q.items[2].src[0].nr == 0 && q.items[2].src[0].subnr == 12 &&
              q.items[2].src[1].imm == 256 && q.items[2].dst.subnr == 12);
      }
    }
    // From zeros (Gen11 and later): zeros, DW2, DW3 = r0.3.
    r.sampler_index = 3;
    r.from_zeros = true;
    s = sampler_header_code(d, r);
    CHECK(s.has_value() == (g >= Generation::Gen11));
    if (s.has_value()) {
      const InstructionSequence& q = s.value();
      CHECK(q.count == 3 && q.items[0].src[0].file == RegFile::Immediate && q.items[2].op == Mnemonic::Mov && q.items[2].src[0].subnr == 12);
    }
    // Bindless sampler: DW3 = the offset; 32-byte alignment; no index with it.
    r.from_zeros = false;
    r.sampler_index = 0;
    r.bindless_sampler_offset = 0x1240;
    s = sampler_header_code(d, r);
    CHECK(s.has_value() && s.value().count == 3 && s.value().items[2].src[0].imm == 0x1240u && s.value().items[2].dst.subnr == 12);
    r.bindless_sampler_offset = 0x1250;
    CHECK(!sampler_header_code(d, r).has_value());
    r.bindless_sampler_offset = 0x1240;
    r.sampler_index = 1;
    CHECK(!sampler_header_code(d, r).has_value());
    // A header at a subregister, or an MRF where none exist.
    r = SamplerHeaderRequest{};
    r.header = grf(30, 4, Type::UD);
    CHECK(!sampler_header_code(d, r).has_value());
    r.header = grf(3, 0, Type::UD);
    r.header.file = RegFile::Mrf;
    CHECK(sampler_header_code(d, r).has_value() == has_message_registers(g));
    r.control.offset_v = 9;
    CHECK(!sampler_header_code(d, r).has_value());

    // Run-time sampler index.
    const Operand h = grf(30, 0, Type::UD);
    const Optional<InstructionSequence> dyn = sampler_dynamic_state_pointer_code(d, h, grf(40, 4, Type::UD), grf(41, 0, Type::UD));
    CHECK(dyn.has_value() && dyn.value().count == 3);
    if (dyn.has_value()) {
      const InstructionSequence& q = dyn.value();
      CHECK(q.items[0].op == Mnemonic::And && q.items[0].src[0].subnr == 4 && q.items[0].src[1].imm == 0xF0u && q.items[0].dst.nr == 41);
      CHECK(q.items[1].op == Mnemonic::Shl && q.items[1].src[1].imm == 4u);
      CHECK(q.items[2].op == Mnemonic::Add && q.items[2].dst.nr == 30 && q.items[2].dst.subnr == 12 && q.items[2].src[0].subnr == 12 &&
            q.items[2].src[1].nr == 41);
    }
    CHECK(!sampler_dynamic_state_pointer_code(d, h, grf(40, 2, Type::UD), grf(41, 0, Type::UD)).has_value());
    CHECK(!sampler_dynamic_state_pointer_code(d, h, grf(40, 0, Type::F), grf(41, 0, Type::UD)).has_value());

    // Run-time surface and sampler: Gen7 and later.
    const Optional<InstructionSequence> desc = sampler_dynamic_descriptor_code(d, 0x04420000u, grf(40, 0, Type::UD), grf(40, 4, Type::UD),
                                                                               grf(41, 0, Type::UD));
    CHECK(desc.has_value() == (g >= Generation::Gen7));
    if (desc.has_value()) {
      const InstructionSequence& q = desc.value();
      CHECK(q.count == 4 && q.items[0].op == Mnemonic::Shl && q.items[0].src[1].imm == 8 && q.items[1].op == Mnemonic::Or &&
            q.items[2].op == Mnemonic::And && q.items[2].src[1].imm == 0xFFFu && q.items[3].op == Mnemonic::Or &&
            q.items[3].dst.file == RegFile::Arf && q.items[3].dst.nr == arf::kAddress && q.items[3].src[1].imm == 0x04420000u);
    }
    CHECK(!sampler_dynamic_descriptor_code(d, 0x04420001u, grf(40, 0, Type::UD), grf(40, 4, Type::UD), grf(41, 0, Type::UD)).has_value());
  }

  // Bindless surfaces.
  CHECK(!sampler_bindless_ex_desc(Generation::Gen8, 64).has_value());
  CHECK(sampler_bindless_ex_desc(Generation::Gen9, 0x40).value() == (1u << 12));
  CHECK(sampler_bindless_ex_desc(Generation::Gen12, 0x3FFFFC0).value() == 0xFFFFF000u);
  CHECK(!sampler_bindless_ex_desc(Generation::Gen12, 0x4000000).has_value());
  CHECK(!sampler_bindless_ex_desc(Generation::Gen12, 0x20).has_value());
  CHECK(sampler_bindless_exbso_value(Generation::Gen12_5, 0x12345640).value() == 0x12345640u);
  CHECK(!sampler_bindless_exbso_value(Generation::Gen12, 0x40).has_value());
  CHECK(!sampler_bindless_exbso_value(Generation::Xe2, 0x41).has_value());
}

bool slots_are(const SamplerPayload& p, std::initializer_list<int> want) {
  // -1 is padding, otherwise a SamplerParam value.
  if (p.count != want.size()) return false;
  uint32_t i = 0;
  for (int w : want) {
    const SamplerSlot& s = p.slots[i++];
    if (w < 0 ? !s.padding : (s.padding || static_cast<int>(s.param) != w)) return false;
  }
  return true;
}
constexpr int P(SamplerParam p) { return static_cast<int>(p); }
constexpr int kPad = -1;

void test_payloads() {
  using SP = SamplerParam;
  SamplerPayloadRequest r;
  // Gen9 sample: u, v, [r], [ai], [mlod]; SIMD16 takes two registers per parameter.
  r.type = 0;
  r.simd = SamplerSimd::Simd16;
  r.parameters = 2;
  Optional<SamplerPayload> p = sampler_payload(Generation::Gen9, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V)}) && p.value().registers_per_slot == 2 && p.value().mlen == 4);
  r.parameters = 1;   // v is required
  CHECK(!sampler_payload(Generation::Gen9, r).has_value());
  r.parameters = 6;
  CHECK(!sampler_payload(Generation::Gen9, r).has_value());
  r.parameters = 0;   // all
  r.header = true;
  p = sampler_payload(Generation::Gen9, r);
  CHECK(p.has_value() && p.value().count == 5 && p.value().mlen == 11);
  // 16-bit parameters on Gen11: one register per SIMD16 parameter.
  r.half_payload = true;
  r.parameters = 2;
  r.header = false;
  p = sampler_payload(Generation::Gen11, r);
  CHECK(p.has_value() && p.value().registers_per_slot == 1 && p.value().mlen == 2);
  CHECK(!sampler_payload(Generation::Gen9, r).has_value());
  r.half_payload = false;
  // Xe2: SIMD16 in one 64-byte register, SIMD32 in two; SIMD8 does not exist.
  p = sampler_payload(Generation::Xe2, r);
  CHECK(p.has_value() && p.value().registers_per_slot == 1);
  r.simd = SamplerSimd::Simd32;
  p = sampler_payload(Generation::Xe2, r);
  CHECK(p.has_value() && p.value().registers_per_slot == 2);
  CHECK(!sampler_payload(Generation::Gen12, r).has_value());
  r.simd = SamplerSimd::Simd8;
  CHECK(!sampler_payload(Generation::Xe2, r).has_value());
  // sample_b on Xe2: the packed bias_ai for cube arrays, the reduced form otherwise; before Xe2 the plain one with ai.
  r = SamplerPayloadRequest{};
  r.type = e::kSamplerMessageSampleBias;
  r.simd = SamplerSimd::Simd16;
  r.cube_array = true;
  p = sampler_payload(Generation::Xe2, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::BiasAi), P(SP::U), P(SP::V), P(SP::R), P(SP::Mlod)}));
  r.cube_array = false;
  p = sampler_payload(Generation::Xe2, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::Bias), P(SP::U), P(SP::V), P(SP::R), P(SP::Mlod)}));
  r.cube_array = true;
  p = sampler_payload(Generation::Gen12_5, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::Bias), P(SP::U), P(SP::V), P(SP::R), P(SP::Ai), P(SP::Mlod)}));
  // sample_d: the full gradients before Gen12.5, reduced after.
  r = SamplerPayloadRequest{};
  r.type = e::kSamplerMessageSampleDerivs;
  r.simd = SamplerSimd::Simd8;
  p = sampler_payload(Generation::Gen12, r);
  CHECK(p.has_value() && p.value().count == 11);
  p = sampler_payload(Generation::Gen12_5, r);
  CHECK(p.has_value() && p.value().count == 8 && p.value().slots[7].param == SP::Mlod);
  // sample_d_c on Xe2 2D arrays: mlod_r packed.
  r.type = e::kSamplerMessageSampleDerivCompare;
  r.simd = SamplerSimd::Simd16;
  r.array_2d = true;
  p = sampler_payload(Generation::Xe2, r);
  CHECK(p.has_value() && p.value().count == 8 && p.value().slots[7].param == SP::MlodR);
  // ld: Gen9 u, v, lod, r; Gen7 and Gen8 u, lod, v, r.
  r = SamplerPayloadRequest{};
  r.type = e::kGfx5SamplerMessageSampleLd;
  r.simd = SamplerSimd::Simd8;
  r.parameters = 3;
  p = sampler_payload(Generation::Gen9, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), P(SP::Lod)}));
  p = sampler_payload(Generation::Gen8, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::Lod), P(SP::V)}));
  r.parameters = 1;
  CHECK(!sampler_payload(Generation::Gen7, r).has_value());
  // sample_lz does not exist before Gen9; the Xe2 mlod message has no payload row.
  r = SamplerPayloadRequest{};
  r.type = e::kSamplerMessageSampleLz;
  r.parameters = 2;
  CHECK(!sampler_payload(Generation::Gen8, r).has_value() && sampler_payload(Generation::Gen9, r).has_value());
  r.type = e::kXe2SamplerMessageSampleCompareMlod;
  r.simd = SamplerSimd::Simd16;
  CHECK(!sampler_payload(Generation::Xe2, r).has_value());
  // sampleinfo takes no parameters: only with a header.
  r = SamplerPayloadRequest{};
  r.type = e::kGfx6SamplerMessageSampleSampleinfo;
  r.parameters = 0;
  CHECK(!sampler_payload(Generation::Gen9, r).has_value());
  r.header = true;
  p = sampler_payload(Generation::Gen9, r);
  CHECK(p.has_value() && p.value().count == 0 && p.value().mlen == 1);
  // 4x2 has no documented layout.
  r.simd = SamplerSimd::Simd4x2;
  CHECK(!sampler_payload(Generation::Gen8, r).has_value());

  // Gen5 and Gen6: four coordinate slots, the reference in slot 4, then LOD or bias.
  r = SamplerPayloadRequest{};
  r.simd = SamplerSimd::Simd8;
  r.type = e::kGfx5SamplerMessageSampleLodCompare;
  r.parameters = 2;
  p = sampler_payload(Generation::Gen5, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), kPad, kPad, P(SP::Ref), P(SP::Lod)}));
  r.type = e::kGfx5SamplerMessageSample;
  p = sampler_payload(Generation::Gen6, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V)}));
  r.type = e::kGfx5SamplerMessageSampleDerivs;
  p = sampler_payload(Generation::Gen6, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), kPad, kPad, P(SP::Dudx), P(SP::Dudy), P(SP::Dvdx), P(SP::Dvdy)}));
  r.type = e::kGfx5SamplerMessageSampleLd;
  r.multisample = true;
  p = sampler_payload(Generation::Gen6, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), kPad, P(SP::Lod), P(SP::Si)}));
  r.multisample = false;
  r.type = e::kGfx5SamplerMessageSampleResinfo;
  p = sampler_payload(Generation::Gen5, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::Lod)}));
  r.type = e::kGfx5SamplerMessageLod;   // no layout before Gen7
  CHECK(!sampler_payload(Generation::Gen6, r).has_value());
  r.type = e::kGfx5SamplerMessageSample;
  r.parameters = 4;
  CHECK(!sampler_payload(Generation::Gen6, r).has_value());

  // Gen4: header always; SIMD8 plain sample padded to three; SIMD8 compare with an empty bias slot; gradients at least two wide.
  r = SamplerPayloadRequest{};
  r.header = true;
  r.simd = SamplerSimd::Simd8;
  r.type = e::kGfx5SamplerMessageSample;
  r.parameters = 2;
  p = sampler_payload(Generation::Gen4, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), kPad}) && p.value().mlen == 4);
  r.simd = SamplerSimd::Simd16;
  p = sampler_payload(Generation::Gen4, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V)}) && p.value().mlen == 5);
  r.simd = SamplerSimd::Simd8;
  r.type = e::kGfx5SamplerMessageSampleCompare;
  p = sampler_payload(Generation::Gen4, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), kPad, kPad, P(SP::Ref)}));
  r.simd = SamplerSimd::Simd16;
  p = sampler_payload(Generation::G45, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::V), kPad, P(SP::Ref)}));
  r.simd = SamplerSimd::Simd8;
  r.type = e::kGfx5SamplerMessageSampleDerivs;
  r.parameters = 1;
  p = sampler_payload(Generation::Gen4, r);
  CHECK(p.has_value() && slots_are(p.value(), {P(SP::U), P(SP::Dudx), kPad, P(SP::Dudy), kPad}));
  r.simd = SamplerSimd::Simd16;   // no SIMD16 sample_d on Gen4
  CHECK(!sampler_payload(Generation::Gen4, r).has_value());
  r.simd = SamplerSimd::Simd8;
  r.header = false;
  CHECK(!sampler_payload(Generation::Gen4, r).has_value());

  // Response lengths.
  CHECK(sampler_response_length(Generation::Gen9, SamplerSimd::Simd16, false, 0, false).value() == 8);
  CHECK(sampler_response_length(Generation::Gen9, SamplerSimd::Simd16, false, 0x9, true).value() == 5);
  CHECK(sampler_response_length(Generation::Gen9, SamplerSimd::Simd16, true, 0, false).value() == 4);
  CHECK(sampler_response_length(Generation::Gen9, SamplerSimd::Simd8, true, 0, false).value() == 4);   // whole registers
  CHECK(sampler_response_length(Generation::Xe2, SamplerSimd::Simd32, false, 0, true).value() == 9);
  CHECK(sampler_response_length(Generation::Gen8, SamplerSimd::Simd4x2, false, 0, false).value() == 1);
  CHECK(!sampler_response_length(Generation::Gen9, SamplerSimd::Simd8, false, 0xF, false).has_value());
  CHECK(!sampler_response_length(Generation::Gen9, SamplerSimd::Simd8, false, 0x10, false).has_value());
  CHECK(sampler_response_length(Generation::Xe2, SamplerSimd::Simd32, false, 0, false).value() == 8);
}

void test_every_row() {
  // Every payload row of the table gives a layout on some generation, and its length is header + parameters x vector.
  for (const SamplerPayloadRow& row : kSamplerPayloadRows) {
    bool some = false;
    for (Generation g : {Generation::Gen9, Generation::Gen12_5, Generation::Xe2, Generation::Xe3}) {
      for (bool cube : {false, true}) {
        for (bool arr : {false, true}) {
          SamplerPayloadRequest r;
          r.type = row.type;
          r.simd = g >= Generation::Xe2 ? SamplerSimd::Simd32 : SamplerSimd::Simd16;
          r.cube_array = cube;
          r.array_2d = arr;
          r.header = true;
          const Optional<SamplerPayload> p = sampler_payload(g, r);
          if (!p.has_value()) continue;
          some = true;
          CHECK(p.value().mlen == 1 + p.value().count * 2);
        }
      }
    }
    CHECK(some);
  }
}

void test_descriptor64() {
  for (Generation g : kAll) {
    SamplerDescriptor64 d;
    d.type = 0x25;
    CHECK(sampler_descriptor64(g, d).has_value() == (g == Generation::Xe3P));
  }
  const Generation g = Generation::Xe3P;
  SamplerDescriptor64 d;
  d.type = 0x2D;
  d.lsc_surface = true;
  d.write_mask = 0x5;
  d.half_payload = true;
  d.cache_control = 9;
  d.residency_feedback = true;
  d.surface_index = 17;
  d.sampler_index = 6;
  d.offset_r = -3;
  d.offset_v = 7;
  d.offset_u = -8;
  const uint64_t v = sampler_descriptor64(g, d).value();
  CHECK((v & 0x3F) == 0x2D && ((v >> 6) & 1) && ((v >> 7) & 0xF) == 5 && ((v >> 14) & 1) && !((v >> 15) & 1) && ((v >> 16) & 0xF) == 9);
  CHECK(!((v >> 20) & 1) && ((v >> 21) & 1) && ((v >> 22) & 0x1F) == 17 && ((v >> 27) & 7) == 6 && ((v >> 30) & 0xF) == 0xD &&
        ((v >> 34) & 0xF) == 7 && ((v >> 38) & 0xF) == 8);
  CHECK(parse_sampler_descriptor64(v, false).value() == d);
  SamplerDescriptor64 gather = d;
  gather.gather4 = true;
  gather.gather_component = 2;
  gather.write_mask = 0xF;
  const uint64_t gv = sampler_descriptor64(g, gather).value();
  CHECK(((gv >> 9) & 3) == 2 && ((gv >> 7) & 3) == 0);
  CHECK(parse_sampler_descriptor64(gv, true).value() == gather);
  // Refusals.
  SamplerDescriptor64 bad = d;
  bad.write_mask = 0;
  CHECK(!sampler_descriptor64(g, bad).has_value());
  bad = d;
  bad.sampler_index = 8;
  CHECK(!sampler_descriptor64(g, bad).has_value());
  bad = d;
  bad.offset_u = 8;
  CHECK(!sampler_descriptor64(g, bad).has_value());
  bad = d;
  bad.type = 64;
  CHECK(!sampler_descriptor64(g, bad).has_value());
  // Random values and bit flips: whatever parses re-encodes to the same bits.
  Rng rng{0x5A17};
  for (uint32_t i = 0; i < 20000; ++i) {
    const uint64_t raw = (uint64_t(rng.next()) << 32 | rng.next()) & ((uint64_t(1) << (rng.below(48) + 1)) - 1);
    for (bool gather4 : {false, true}) {
      const Optional<SamplerDescriptor64> p = parse_sampler_descriptor64(raw, gather4);
      if (!p.has_value()) continue;
      const Optional<uint64_t> back = sampler_descriptor64(g, p.value());
      CHECK(back.has_value() && back.value() == raw);
      for (uint32_t bit = 0; bit < 64; ++bit) {
        const Optional<SamplerDescriptor64> f = parse_sampler_descriptor64(raw ^ (uint64_t(1) << bit), gather4);
        if (f.has_value()) CHECK(sampler_descriptor64(g, f.value()).value() == (raw ^ (uint64_t(1) << bit)));
      }
    }
  }
}

// A sampler SEND of every generation, from the descriptor, through the encoder and decoder.
void test_sends() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    SamplerPayloadRequest pr;
    pr.type = e::kGfx5SamplerMessageSampleLod;
    pr.simd = g >= Generation::Xe2 ? SamplerSimd::Simd16 : SamplerSimd::Simd8;
    pr.header = g <= Generation::G45;
    pr.parameters = static_cast<uint8_t>(g <= Generation::Gen6 ? 2 : 3);
    if (g <= Generation::G45) pr.simd = SamplerSimd::Simd16;
    const Optional<SamplerPayload> p = sampler_payload(g, pr);
    CHECK(p.has_value());
    if (!p.has_value()) continue;
    SamplerMessage m;
    m.type = pr.type;
    m.simd = pr.simd;
    m.header = pr.header;
    m.binding_table_index = 3;
    m.sampler_index = 1;
    m.mlen = p.value().mlen;
    m.rlen = sampler_response_length(g, m.simd, false, 0, false).value();
    const Optional<Descriptor> desc = sampler_descriptor(g, m);
    CHECK(desc.has_value());
    if (!desc.has_value()) continue;
    SendRequest req;
    req.sfid = static_cast<uint8_t>(e::kSfidSampler);
    req.desc = desc.value();
    req.payload.src0 = grf(10, 0, Type::UD);
    if (g == Generation::Gen6) req.payload.src0.file = RegFile::Mrf;
    if (g <= Generation::Gen5) req.base_mrf = 2;
    req.response = grf_dst(20, 0, Type::UW);
    req.exec_size = static_cast<uint8_t>(sampler_simd_channels(m.simd));
    const Optional<Instruction> send = build_send(d, req);
    CHECK(send.has_value());
    if (!send.has_value()) continue;
    Word128 w;
    CHECK(encode(d, send.value(), w) == EncodeStatus::Ok);
    Instruction back;
    CHECK(decode(d, w, back) == DecodeStatus::Ok && back == send.value());
    const SamplerDescriptorFields f = parse_sampler_descriptor(g, back.send.desc);
    CHECK(f.binding_table_index == 3 && f.sampler_index == 1 && f.mlen == m.mlen && f.rlen == m.rlen);
  }
}

}  // namespace

int main() {
  test_simd_modes();
  test_message_availability();
  test_descriptor_positions();
  test_descriptor_round_trips();
  test_header();
  test_payloads();
  test_every_row();
  test_descriptor64();
  test_sends();
  if (g_failed) {
    printf("IntelEuSamplerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuSamplerTest: all passed\n");
  return 0;
}
