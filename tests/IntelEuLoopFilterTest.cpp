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

// Host test of the AVC loop-filter control-data read (docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 2 and 1.4; checklist G14):
//   - the descriptors of the 2.1 table (G45 0x04105800 and Gen5 0x02085800 plus response length 8), every refusal, every descriptor bit
//     flipped through the parser (bits 10:8 ignored, as the G45 PRM says);
//   - the header code, the SEND encoded and decoded, the Gen4 expanded-data media block read of 1.4 (0x0410A000 + rlen 8);
//   - the generated layouts: field counts, facts of 2.3 and 2.4 written out by hand, the claim of 2.4 that the response's first 48 bytes
//     are the record's DW0 to DW11 checked field by field, record and response read and write with refusals, random values and bit flips.
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLoopFilter.hpp"

using namespace hardware::intel_eu;
namespace mt = hardware::intel_eu::media_tables;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

uint64_t g_seed = 0x9E3779B97F4A7C15ull;
uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}

// The full descriptor as the kernels write it (G45 with the SFID in bits 27:24).
uint32_t full(Generation g, uint8_t bti) {
  const Optional<Descriptor> d = loop_filter_descriptor(g, bti);
  if (!d.has_value()) return 0xFFFFFFFFu;
  const uint32_t v = make_descriptor(g, d.value()).value();
  return g == Generation::G45 ? v | 4u << 24 : v;
}

void test_descriptors() {
  CHECK(full(Generation::G45, 0) == 0x04105800u + (8u << 16));
  CHECK(full(Generation::Gen5, 0) == 0x02085800u + (8u << 20));
  CHECK(full(Generation::Gen5, 0x2A) == 0x02885800u + 0x2Au);
  CHECK(full(Generation::G45, 0xFF) == 0x041858FFu);
  for (Generation g : kAll) {
    const bool has = g == Generation::G45 || g == Generation::Gen5;
    CHECK(loop_filter_descriptor(g, 1).has_value() == has);
    if (!has) {
      CHECK(!parse_loop_filter_descriptor(g, 4, 0x02885800u).has_value());
      CHECK(!loop_filter_header_code(default_device_traits(g), grf(10, 0, Type::UD), immediate(Type::UD, 64)).has_value());
      continue;
    }
    const Optional<Descriptor> d = loop_filter_descriptor(g, 7);
    CHECK(d.has_value() && d.value().mlen == 1 && d.value().rlen == 8 && d.value().header_present == (g == Generation::Gen5));
  }
}

void test_parser() {
  for (Generation g : {Generation::G45, Generation::Gen5}) {
    for (uint32_t bti = 0; bti < 256; ++bti) {
      const uint32_t v = full(g, static_cast<uint8_t>(bti));
      const Optional<uint8_t> p = parse_loop_filter_descriptor(g, 4, v);
      CHECK(p.has_value() && p.value() == bti);
      CHECK(!parse_loop_filter_descriptor(g, 5, v).has_value());
      CHECK(!parse_loop_filter_descriptor(g, 12, v).has_value());
    }
    const uint32_t base = full(g, 0x15);
    for (uint32_t bit = 0; bit < 32; ++bit) {
      const Optional<uint8_t> p = parse_loop_filter_descriptor(g, 4, base ^ (1u << bit));
      if (bit < 8) {
        CHECK(p.has_value() && p.value() == (0x15u ^ (1u << bit)));
      } else if (bit <= 10) {
        CHECK(p.has_value() && p.value() == 0x15);   // field-access bits: ignored
      } else if (g == Generation::G45 ? bit >= 24 : bit == 31) {
        CHECK(p.has_value() && p.value() == 0x15);   // the SFID (G45) or EOT bit, not the function's
      } else {
        CHECK(!p.has_value());
      }
    }
  }
}

void test_code_and_sends() {
  for (Generation g : {Generation::G45, Generation::Gen5}) {
    const DeviceTraits d = default_device_traits(g);
    const Operand header = grf(12, 0, Type::UD);
    const Optional<InstructionSequence> s = loop_filter_header_code(d, header, immediate(Type::UD, 64 * 37));
    CHECK(s.has_value() && s.value().count == 2);
    if (s.has_value()) {
      const InstructionSequence& q = s.value();
      CHECK(q.items[0].op == Mnemonic::Mov && q.items[0].src[0].nr == 0 && q.items[0].dst.nr == 12);
      CHECK(q.items[1].dst.subnr == 8 && q.items[1].src[0].imm == 64u * 37u && q.items[1].exec_size == 1);
    }
    CHECK(loop_filter_header_code(d, header, immediate(Type::UD, 16)).has_value());
    CHECK(!loop_filter_header_code(d, header, immediate(Type::UD, 8)).has_value());    // 16-byte alignment
    CHECK(!loop_filter_header_code(d, header, immediate(Type::UD, 65)).has_value());
    const Optional<InstructionSequence> r = loop_filter_header_code(d, header, grf(30, 4, Type::UD));
    CHECK(r.has_value() && r.value().count == 2 && r.value().items[1].src[0].nr == 30 && r.value().items[1].src[0].subnr == 4);
    CHECK(!loop_filter_header_code(d, header, grf(30, 2, Type::UW)).has_value());

    LoopFilterSend send;
    send.binding_table_index = 9;
    send.payload = grf(12, 0, Type::UD);
    send.response = grf_dst(40, 0, Type::UD);
    send.base_mrf = 1;
    const Optional<Instruction> inst = build_loop_filter_send(d, send);
    CHECK(inst.has_value());
    if (inst.has_value()) {
      Word128 word;
      CHECK(encode(d, inst.value(), word) == EncodeStatus::Ok);
      Instruction back;
      CHECK(decode(d, word, back) == DecodeStatus::Ok && back == inst.value());
      const Optional<MessageLengths> l = message_lengths(g, back);
      CHECK(l.has_value() && l.value().mlen == 1 && l.value().rlen == 8);
    }
    send.response = null_operand(Type::UW);
    CHECK(!build_loop_filter_send(d, send).has_value());
  }
  LoopFilterSend send;
  send.payload = grf(12, 0, Type::UD);
  send.response = grf_dst(40, 0, Type::UD);
  CHECK(!build_loop_filter_send(default_device_traits(Generation::Gen4), send).has_value());
  CHECK(!build_loop_filter_send(default_device_traits(Generation::Gen6), send).has_value());

  // Gen4 (1.4): a 16x16 media block read through the sampler cache, eight registers.
  const MediaBlockMessage m = loop_filter_expanded_block(3);
  const Optional<Descriptor> d4 = media_block_descriptor(Generation::Gen4, m);
  CHECK(d4.has_value() && d4.value().rlen == kLoopFilterResponseRegisters);
  if (d4.has_value()) CHECK((make_descriptor(Generation::Gen4, d4.value()).value() | 4u << 24) == 0x0410A000u + (8u << 16) + 3u);
  const Optional<uint32_t> dw2 = media_block_header_dw2(m);
  CHECK(dw2.has_value() && dw2.value() == 0x000F000Fu);
}

Optional<uint32_t> response_index(const char* name) {
  for (uint32_t i = 0; i < mt::kLoopFilterResponseFieldCount; ++i)
    if (strcmp(mt::kLoopFilterResponseFields[i].name, name) == 0) return i;
  return {};
}
Optional<uint32_t> record_index(const char* name) {
  for (uint32_t i = 0; i < mt::kLoopFilterRecordFieldCount; ++i)
    if (strcmp(mt::kLoopFilterRecordFields[i].name, name) == 0) return i;
  return {};
}

void test_tables() {
  CHECK(mt::kLoopFilterResponseFieldCount == 176 && mt::kLoopFilterRecordFieldCount == 81);
  // Facts of 2.3 and 2.4 written out by hand.
  struct R { LoopFilterResponse f; uint8_t byte, size; };
  for (const R& r : {R{LoopFilterResponse::HorizOrigin, 0, 1}, R{LoopFilterResponse::BitFlags, 2, 1}, R{LoopFilterResponse::wbSLeft0, 10, 2},
                     R{LoopFilterResponse::ExtBitFlags, 48, 1}, R{LoopFilterResponse::wEdgeCntlMap_IntLeftVert, 64, 2},
                     R{LoopFilterResponse::wEdgeCntlMapB_ExtTopHorz1, 94, 2}, R{LoopFilterResponse::bTc0_v00_0_Y, 96, 1},
                     R{LoopFilterResponse::bAlphaLeft0_Y, 128, 1}, R{LoopFilterResponse::bAlphaLeft1_Y, 144, 1},
                     R{LoopFilterResponse::bTc0_v00_0_Cb, 160, 1}, R{LoopFilterResponse::bBetaInternal_Cr, 205, 1},
                     R{LoopFilterResponse::bTc0_h03_1_Cr, 255, 1}}) {
    const Optional<LoopFilterResponseBytes> b = loop_filter_response_field(r.f);
    CHECK(b.has_value() && b.value().byte == r.byte && b.value().size == r.size);
  }
  struct P { LoopFilterRecord f; uint8_t dw, hi, lo; };
  for (const P& p : {P{LoopFilterRecord::HorzOrigin, 0, 7, 0}, P{LoopFilterRecord::MbaffFrameFlag, 0, 16, 16},
                     P{LoopFilterRecord::FilterTopMbEdgeFlag, 0, 23, 23}, P{LoopFilterRecord::bS_v20_0, 2, 27, 24},
                     P{LoopFilterRecord::bS_v30_1, 3, 15, 12}, P{LoopFilterRecord::bIndexAinternal_Y, 4, 23, 16},
                     P{LoopFilterRecord::bIndexBtop1_Cr, 11, 31, 24}, P{LoopFilterRecord::DisableDeblockingFilterIdc, 12, 1, 0}}) {
    const Optional<LoopFilterRecordBits> b = loop_filter_record_field(p.f);
    CHECK(b.has_value() && b.value().dword == p.dw && b.value().high == p.hi && b.value().low == p.lo);
  }
  CHECK(!loop_filter_response_field(static_cast<LoopFilterResponse>(200)).has_value());
  CHECK(!loop_filter_record_field(static_cast<LoopFilterRecord>(81)).has_value());

  // 2.4: the response's first 48 bytes are the record's DW0 to DW11. Every index byte has the same name in both tables.
  uint32_t same_name = 0;
  for (const mt::LoopFilterRecordField& f : mt::kLoopFilterRecordFields) {
    const Optional<uint32_t> r = response_index(f.name);
    if (!r.has_value()) continue;
    ++same_name;
    const mt::LoopFilterResponseField& rf = mt::kLoopFilterResponseFields[r.value()];
    CHECK(f.high - f.low + 1u == 8u * rf.size && f.low % 8 == 0 && rf.byte == f.dword * 4u + f.low / 8u);
  }
  CHECK(same_name == 31);   // VertOrigin and the 30 index bytes (the record spells HorzOrigin, the response HorizOrigin)
  // The flags byte: DW0 bits 23:16 in the order of BitFlags.
  const char* flags[8] = {"MbaffFrameFlag", "FieldModeCurrentMbFlag", "FieldModeLeftMbFlag", "FieldModeAboveMbFlag",
                          "FilterInternal8x8EdgesFlag", "FilterInternal4x4EdgesFlag", "FilterLeftMbEdgeFlag", "FilterTopMbEdgeFlag"};
  for (uint32_t i = 0; i < 8; ++i) {
    const Optional<uint32_t> k = record_index(flags[i]);
    CHECK(k.has_value() && mt::kLoopFilterRecordFields[k.value()].dword == 0 && mt::kLoopFilterRecordFields[k.value()].low == 16 + i);
  }
  // Internal strengths: bS_v<s><e> and bS_h<e><s> (edges 1 to 3) in the byte of the response's internal edge, 2 bits per segment.
  char name[24];
  for (uint32_t e = 1; e <= 3; ++e) {
    for (uint32_t s = 0; s < 4; ++s) {
      for (uint32_t vertical = 0; vertical < 2; ++vertical) {
        snprintf(name, sizeof(name), vertical ? "bS_v%u%u" : "bS_h%u%u", vertical ? s : e, vertical ? e : s);
        const Optional<uint32_t> k = record_index(name);
        CHECK(k.has_value());
        if (!k.has_value()) continue;
        const mt::LoopFilterRecordField& f = mt::kLoopFilterRecordFields[k.value()];
        const uint32_t byte = (vertical ? 4u : 7u) + (e - 1);
        CHECK(f.high - f.low == 1 && f.dword * 4u + f.low / 8u == byte && f.low % 8u == 2 * s);
      }
    }
  }
  // External strengths: four 4-bit values per word, set 0 and set 1 of the left and top edges.
  const struct { const char* fmt; const char* word; } ext[4] = {
      {"bS_v%u0_0", "wbSLeft0"}, {"bS_v%u0_1", "wbSLeft1"}, {"bS_h0%u_0", "wbSTop0"}, {"bS_h0%u_1", "wbSTop1"}};
  for (const auto& x : ext) {
    const Optional<uint32_t> w = response_index(x.word);
    CHECK(w.has_value());
    if (!w.has_value()) continue;
    const uint32_t start = mt::kLoopFilterResponseFields[w.value()].byte * 8u;
    for (uint32_t s = 0; s < 4; ++s) {
      snprintf(name, sizeof(name), x.fmt, s);
      const Optional<uint32_t> k = record_index(name);
      CHECK(k.has_value());
      if (!k.has_value()) continue;
      const mt::LoopFilterRecordField& f = mt::kLoopFilterRecordFields[k.value()];
      CHECK(f.high - f.low == 3 && f.dword * 32u + f.low == start + 4 * s);
    }
  }
}

void test_record_access() {
  uint8_t rec[64] = {};
  CHECK(loop_filter_record_reserved_clear(ConstByteView(rec)));
  CHECK(loop_filter_record_set(ByteView(rec), LoopFilterRecord::HorzOrigin, 0x12));
  CHECK(loop_filter_record_set(ByteView(rec), LoopFilterRecord::VertOrigin, 0x34));
  CHECK(loop_filter_record_set(ByteView(rec), LoopFilterRecord::FilterTopMbEdgeFlag, 1));
  CHECK(rec[0] == 0x12 && rec[1] == 0x34 && rec[2] == 0x80 && rec[3] == 0);
  CHECK(loop_filter_record_set(ByteView(rec), LoopFilterRecord::bS_v20_0, 4));
  CHECK(rec[11] == 0x04);
  CHECK(!loop_filter_record_set(ByteView(rec), LoopFilterRecord::FilterTopMbEdgeFlag, 2));   // wider than the field
  CHECK(!loop_filter_record_set(ByteView(rec), LoopFilterRecord::bS_v01, 4));
  CHECK(!loop_filter_record_set(ByteView(rec), LoopFilterRecord::DisableDeblockingFilterIdc, 4));
  CHECK(!loop_filter_record_set(ByteView(rec).first(63), LoopFilterRecord::HorzOrigin, 1));
  CHECK(!loop_filter_record_get(ConstByteView(rec).first(63), LoopFilterRecord::HorzOrigin).has_value());
  CHECK(!loop_filter_record_reserved_clear(ConstByteView(rec).first(48)));
  CHECK(loop_filter_record_reserved_clear(ConstByteView(rec)));
  rec[3] = 1;   // DW0 bit 24, reserved
  CHECK(!loop_filter_record_reserved_clear(ConstByteView(rec)));
  rec[3] = 0;
  rec[60] = 0x80;
  CHECK(!loop_filter_record_reserved_clear(ConstByteView(rec)));

  // Random records: every field set, read back; a write leaves every other field alone.
  for (uint32_t round = 0; round < 200; ++round) {
    uint8_t r[64] = {};
    uint32_t want[81];
    for (uint32_t i = 0; i < mt::kLoopFilterRecordFieldCount; ++i) {
      const mt::LoopFilterRecordField& f = mt::kLoopFilterRecordFields[i];
      const uint32_t width = f.high - f.low + 1u;
      want[i] = rnd() & (width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u);
      CHECK(loop_filter_record_set(ByteView(r), static_cast<LoopFilterRecord>(i), want[i]));
    }
    CHECK(loop_filter_record_reserved_clear(ConstByteView(r)));
    for (uint32_t i = 0; i < mt::kLoopFilterRecordFieldCount; ++i) {
      const Optional<uint32_t> v = loop_filter_record_get(ConstByteView(r), static_cast<LoopFilterRecord>(i));
      CHECK(v.has_value() && v.value() == want[i]);
    }
    // One bit flipped: exactly one field changes by that bit, or the reserved bits are no longer clear.
    const uint32_t bit = rnd() % 512;
    r[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    uint32_t changed = 0;
    for (uint32_t i = 0; i < mt::kLoopFilterRecordFieldCount; ++i)
      changed += loop_filter_record_get(ConstByteView(r), static_cast<LoopFilterRecord>(i)).value() != want[i];
    CHECK(changed + (loop_filter_record_reserved_clear(ConstByteView(r)) ? 0u : 1u) == 1);
  }
}

void test_response_access() {
  uint8_t resp[256] = {};
  CHECK(loop_filter_response_set(ByteView(resp), LoopFilterResponse::wbSTop1, 0xBEEF));
  CHECK(resp[16] == 0xEF && resp[17] == 0xBE);
  CHECK(!loop_filter_response_set(ByteView(resp), LoopFilterResponse::BitFlags, 0x100));
  CHECK(!loop_filter_response_set(ByteView(resp), LoopFilterResponse::wbSTop1, 0x10000));
  CHECK(!loop_filter_response_set(ByteView(resp).first(255), LoopFilterResponse::BitFlags, 1));
  CHECK(!loop_filter_response_get(ConstByteView(resp).first(255), LoopFilterResponse::BitFlags).has_value());
  for (uint32_t i = 0; i < mt::kLoopFilterResponseFieldCount; ++i) {
    const uint32_t size = mt::kLoopFilterResponseFields[i].size;
    const uint32_t v = rnd() & (size == 2 ? 0xFFFFu : 0xFFu);
    CHECK(loop_filter_response_set(ByteView(resp), static_cast<LoopFilterResponse>(i), v));
    const Optional<uint32_t> back = loop_filter_response_get(ConstByteView(resp), static_cast<LoopFilterResponse>(i));
    CHECK(back.has_value() && back.value() == v);
  }
  // A record copied into the first 48 bytes reads back as the same values through the response layout.
  uint8_t rec[64] = {};
  for (uint32_t i = 0; i < 64; ++i) rec[i] = static_cast<uint8_t>(rnd());
  rec[3] = 0;
  memcpy(resp, rec, 48);
  CHECK(loop_filter_response_get(ConstByteView(resp), LoopFilterResponse::bIndexBtop1_Cr).value() ==
        loop_filter_record_get(ConstByteView(rec), LoopFilterRecord::bIndexBtop1_Cr).value());
  CHECK(loop_filter_response_get(ConstByteView(resp), LoopFilterResponse::HorizOrigin).value() ==
        loop_filter_record_get(ConstByteView(rec), LoopFilterRecord::HorzOrigin).value());
}

}  // namespace

int main() {
  test_descriptors();
  test_parser();
  test_code_and_sends();
  test_tables();
  test_record_access();
  test_response_access();
  if (g_failed) {
    printf("IntelEuLoopFilterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuLoopFilterTest: all passed\n");
  return 0;
}
