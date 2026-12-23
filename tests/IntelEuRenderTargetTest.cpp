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

// Host test of the render target messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.3; checklist item G6):
//   - subtypes per generation, the descriptor bits of Gen4/5, Gen6 and Gen7 and later (the Encoding companion's rt_* fields), the
//     extended descriptor of Gen9, Gen11 to Gen12.5 and Xe2;
//   - when the header is needed, refused or optional; what each generation lacks;
//   - the payload order and lengths; the header code of Gen4/5 and Gen6 to Gen10;
//   - the SEND: SENDC, EOT with "last", the Gen8 null target in instruction bit 80, the Gen9 SENDS with bit 20, predication, round trips;
//   - render target reads and the Xe3P 64-bit descriptor with bit flips.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuRenderTarget.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

uint32_t desc_value(Generation g, const RenderTargetWrite& w) {
  const Optional<Descriptor> d = render_target_write_descriptor(g, w);
  if (!d.has_value()) return 0xFFFFFFFFu;
  const Optional<uint32_t> v = make_descriptor(g, d.value());
  return v.has_value() ? v.value() : 0xFFFFFFFEu;
}

void test_subtypes() {
  for (Generation g : kAll) {
    const bool xe2 = g >= Generation::Xe2;
    CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd16).value() == 0);
    CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd16Replicated).has_value() == (g <= Generation::Gen11));
    CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd8DualLow).has_value() == !xe2);
    CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd8).has_value() == !xe2);
    CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd32).has_value() == xe2);
    CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd16Dual).has_value() == xe2);
    if (!xe2) {
      CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd8DualHigh).value() == 3 && rt_write_subtype_value(g, RtWriteSubtype::Simd8).value() == 4);
    } else {
      CHECK(rt_write_subtype_value(g, RtWriteSubtype::Simd32).value() == 1 && rt_write_subtype_value(g, RtWriteSubtype::Simd16Dual).value() == 2);
    }
  }
  CHECK(rt_write_channels(RtWriteSubtype::Simd8DualHigh) == 8 && rt_write_channels(RtWriteSubtype::Simd32) == 32 &&
        rt_write_channels(RtWriteSubtype::Simd16Dual) == 16);
}

void test_descriptors() {
  RenderTargetWrite w;
  w.binding_table_index = 0x21;
  w.last_render_target = true;
  w.mlen = 10;
  // Gen4: header always (no descriptor bit), last at 11, type 4 at 14:12.
  w.header = true;
  uint32_t v = desc_value(Generation::Gen4, w);
  CHECK((v & 0xFFFFu) == (0x21u | 1u << 11 | 4u << 12) && ((v >> 20) & 0xFu) == 10);
  v = desc_value(Generation::Gen5, w);
  CHECK((v & 0x7FFFFu) == (0x21u | 1u << 11 | 4u << 12) && ((v >> 19) & 1u) == 1);
  w.header = false;
  CHECK(!render_target_write_descriptor(Generation::Gen5, w).has_value());
  // Gen6: slot group 11, last 12, type 12 at 16:13.
  w.slot_group_high = true;
  w.subtype = RtWriteSubtype::Simd8;
  v = desc_value(Generation::Gen6, w);
  CHECK((v & 0x7FFFFu) == (0x21u | 4u << 8 | 1u << 11 | 1u << 12 | 12u << 13) && ((v >> 19) & 1u) == 0);
  CHECK(!render_target_write_descriptor(Generation::Gen5, w).has_value());   // no slot group before Gen6
  // Gen7 and later: per-sample 13, type 12 at 17:14; coarse 18 from Gen11.
  w.per_sample = true;
  v = desc_value(Generation::Gen7, w);
  CHECK((v & 0x7FFFFu) == (0x21u | 4u << 8 | 1u << 11 | 1u << 12 | 1u << 13 | 12u << 14));
  CHECK(!render_target_write_descriptor(Generation::Gen6, w).has_value());
  w.coarse = true;
  CHECK(!render_target_write_descriptor(Generation::Gen9, w).has_value());
  v = desc_value(Generation::Gen11, w);
  CHECK(((v >> 18) & 1u) == 1 && ((v >> 14) & 0xFu) == 12);
  // Xe2: SIMD32 subtype 1.
  RenderTargetWrite x;
  x.subtype = RtWriteSubtype::Simd32;
  x.mlen = 8;
  v = desc_value(Generation::Xe2, x);
  CHECK(((v >> 8) & 7u) == 1);
  CHECK(!render_target_write_descriptor(Generation::Gen12_5, x).has_value());

  // Headers: needed where 11.11.3 says, refused from Gen11 for writes.
  RenderTargetWrite h;
  h.mlen = 8;
  CHECK(render_target_write_needs_header(Generation::Gen4, h) && render_target_write_needs_header(Generation::Gen5, h));
  CHECK(!render_target_write_needs_header(Generation::Gen6, h) && !render_target_write_needs_header(Generation::Gen9, h));
  h.discards = true;
  CHECK(render_target_write_needs_header(Generation::Gen6, h) && render_target_write_needs_header(Generation::Gen7, h));
  CHECK(!render_target_write_needs_header(Generation::Gen7_5, h));
  h.discards = false;
  h.render_target_index = 2;
  CHECK(render_target_write_needs_header(Generation::Gen8, h) && !render_target_write_needs_header(Generation::Gen11, h));
  CHECK(!render_target_write_descriptor(Generation::Gen8, h).has_value());
  h.header = true;
  CHECK(render_target_write_descriptor(Generation::Gen8, h).has_value());
  CHECK(!render_target_write_descriptor(Generation::Gen11, h).has_value());
  CHECK(!render_target_write_descriptor(Generation::Gen5, h).has_value());   // no index on Gen4/5
  h = RenderTargetWrite{};
  h.subtype = RtWriteSubtype::Simd8DualLow;
  CHECK(render_target_write_needs_header(Generation::Gen9, h) && !render_target_write_descriptor(Generation::Gen9, h).has_value());
  h.src0_alpha = false;
  h.subtype = RtWriteSubtype::Simd16;
  h.stencil = true;
  CHECK(!render_target_write_descriptor(Generation::Gen8, h).has_value());   // stencil from Gen9
  CHECK(!render_target_write_descriptor(Generation::Gen9, h).has_value());   // Gen9: needs the header's DW0 bit
  CHECK(render_target_write_descriptor(Generation::Gen11, h).has_value());
  // What generations lack.
  h = RenderTargetWrite{};
  h.header = true;
  h.aa_alpha_stencil = true;
  CHECK(render_target_write_descriptor(Generation::Gen5, h).has_value() && !render_target_write_descriptor(Generation::Gen6, h).has_value());
  h.aa_alpha_stencil = false;
  h.destination_depth = true;
  CHECK(render_target_write_descriptor(Generation::Gen6, h).has_value() && !render_target_write_descriptor(Generation::Gen7, h).has_value());
  h.destination_depth = false;
  h.null_render_target = true;
  CHECK(!render_target_write_descriptor(Generation::Gen7_5, h).has_value() && render_target_write_descriptor(Generation::Gen8, h).has_value());
  h.null_render_target = false;
  h.src0_alpha = true;
  CHECK(!render_target_write_descriptor(Generation::Gen5, h).has_value());
  h.src0_alpha = false;
  h.subtype = RtWriteSubtype::Simd16Replicated;
  h.source_depth = true;
  CHECK(!render_target_write_descriptor(Generation::Gen9, h).has_value());   // the replicated form has nothing but the colour
}

void test_ex_bits() {
  RenderTargetWrite w;
  w.null_render_target = true;
  w.src0_alpha = true;
  w.render_target_index = 5;
  w.omask = true;
  w.source_depth = true;
  w.stencil = true;
  CHECK(!render_target_write_ex_bits(Generation::Gen8, w).has_value());
  CHECK(render_target_write_ex_bits(Generation::Gen9, w).value() == (1u << 20));
  CHECK(render_target_write_ex_bits(Generation::Gen11, w).value() == (5u << 12 | 1u << 15 | 1u << 20));
  CHECK(render_target_write_ex_bits(Generation::Gen12_5, w).value() == (5u << 12 | 1u << 15 | 1u << 20));
  CHECK(render_target_write_ex_bits(Generation::Xe2, w).value() == (1u << 12 | 1u << 13 | 1u << 14 | 1u << 15 | 1u << 20 | 5u << 21));
  w.render_target_index = 8;
  CHECK(!render_target_write_ex_bits(Generation::Gen12, w).has_value());
  CHECK(render_target_write_ex_bits(Generation::Xe3, w).has_value());
  for (Generation g : kAll) {
    if (g < Generation::Gen9) continue;
    const Optional<uint32_t> ex = render_target_write_ex_bits(g, RenderTargetWrite{});
    CHECK(ex.has_value() && ex.value() == 0);
  }
}

void test_payloads() {
  RenderTargetWrite w;
  w.subtype = RtWriteSubtype::Simd16;
  Optional<RtPayload> p = render_target_payload(Generation::Gen9, w);
  CHECK(p.has_value() && p.value().count == 4 && p.value().mlen == 8 && p.value().items[0] == RtPayloadItem::Red);
  w.header = true;
  w.src0_alpha = true;
  w.omask = true;
  w.source_depth = true;
  w.stencil = true;
  p = render_target_payload(Generation::Gen9, w);
  CHECK(p.has_value() && p.value().mlen == 2 + 2 + 1 + 8 + 2 + 1);
  if (p.has_value()) {
    const RtPayloadItem want[] = {RtPayloadItem::Header, RtPayloadItem::Src0Alpha, RtPayloadItem::OMask, RtPayloadItem::Red,
                                  RtPayloadItem::Green, RtPayloadItem::Blue, RtPayloadItem::Alpha, RtPayloadItem::SourceDepth,
                                  RtPayloadItem::Stencil};
    CHECK(p.value().count == 9);
    for (uint32_t i = 0; i < 9 && i < p.value().count; ++i) CHECK(p.value().items[i] == want[i]);
  }
  // Dual source SIMD8: 4 + 4 one-register vectors after the header.
  w = RenderTargetWrite{};
  w.subtype = RtWriteSubtype::Simd8DualHigh;
  w.header = true;
  p = render_target_payload(Generation::Gen7, w);
  CHECK(p.has_value() && p.value().mlen == 10 && p.value().items[5] == RtPayloadItem::Red2);
  // Xe2 SIMD32: two 64-byte registers per vector; SIMD16 dual source one.
  w = RenderTargetWrite{};
  w.subtype = RtWriteSubtype::Simd32;
  p = render_target_payload(Generation::Xe2, w);
  CHECK(p.has_value() && p.value().mlen == 8);
  w.subtype = RtWriteSubtype::Simd16Dual;
  p = render_target_payload(Generation::Xe2, w);
  CHECK(p.has_value() && p.value().mlen == 8);
  // Gen4/5: header, AA alpha, colour, source and destination depth.
  w = RenderTargetWrite{};
  w.header = true;
  w.aa_alpha_stencil = true;
  w.source_depth = true;
  w.destination_depth = true;
  p = render_target_payload(Generation::Gen5, w);
  CHECK(p.has_value() && p.value().mlen == 2 + 1 + 8 + 2 + 2 && p.value().items[1] == RtPayloadItem::AaAlphaStencil &&
        p.value().items[p.value().count - 1] == RtPayloadItem::DestinationDepth);
  // Replicated data: header and one register.
  w = RenderTargetWrite{};
  w.subtype = RtWriteSubtype::Simd16Replicated;
  w.header = true;
  p = render_target_payload(Generation::Gen8, w);
  CHECK(p.has_value() && p.value().mlen == 3 && p.value().items[1] == RtPayloadItem::ReplicatedColor);
  CHECK(!render_target_payload(Generation::Gen12, w).has_value());
}

void test_header_code() {
  const Operand flag_mask = arf_reg(arf::kFlag0, 2, Type::UW);
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    Operand header = grf(100, 0, Type::UD);
    if (g == Generation::Gen6) {
      header = grf(2, 0, Type::UD);
      header.file = RegFile::Mrf;
    }
    RenderTargetWrite w;
    w.header = true;
    w.discards = true;
    const Optional<InstructionSequence> s = render_target_header_code(d, header, w, flag_mask);
    CHECK(s.has_value() == (g < Generation::Gen11));
    if (!s.has_value()) continue;
    const InstructionSequence& q = s.value();
    if (g <= Generation::Gen5) {
      CHECK(q.count == 2 && q.items[0].src[0].nr == 1 && q.items[0].dst.nr == header.nr + 1);
      CHECK(q.items[1].dst.nr == 0 && q.items[1].dst.subnr == 0 && q.items[1].dst.type == Type::UW && q.items[1].src[0].nr == arf::kFlag0);
      w.render_target_index = 1;
      CHECK(!render_target_header_code(d, header, w, flag_mask).has_value());
      continue;
    }
    CHECK(q.count == 3 && q.items[0].src[0].nr == 0 && q.items[1].src[0].nr == 1 && q.items[1].dst.nr == header.nr + 1);
    CHECK(q.items[2].dst.nr == header.nr + 1 && q.items[2].dst.subnr == 28 && q.items[2].dst.type == Type::UW);
    // Every patch: flags, index, slot group.
    w.src0_alpha = true;
    w.stencil = g >= Generation::Gen9;
    w.render_target_index = 3;
    w.slot_group_high = true;
    const Optional<InstructionSequence> f = render_target_header_code(d, header, w, flag_mask);
    CHECK(f.has_value() && f.value().count == 5);
    if (f.has_value()) {
      const InstructionSequence& r = f.value();
      CHECK(r.items[1].src[0].nr == 2);
      CHECK(r.items[2].op == Mnemonic::Or && r.items[2].src[0].nr == 0 && r.items[2].dst.subnr == 0 &&
            r.items[2].src[1].imm == ((1u << 11) | (w.stencil ? 1u << 14 : 0u)));
      CHECK(r.items[3].dst.subnr == 8 && r.items[3].src[0].imm == 3);
    }
    // A bad pixel mask.
    CHECK(!render_target_header_code(d, header, w, grf(5, 1, Type::UW)).has_value());
    CHECK(!render_target_header_code(d, header, w, grf(5, 0, Type::UD)).has_value());
    // The second register must exist.
    Operand last = header;
    last.nr = header.file == RegFile::Mrf ? 15 : static_cast<uint16_t>(register_limit(g, 0) - 1);
    CHECK(!render_target_header_code(d, last, w, flag_mask).has_value());
  }
}

void test_sends() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    RenderTargetSend s;
    s.write.subtype = g >= Generation::Xe2 ? RtWriteSubtype::Simd16 : RtWriteSubtype::Simd8;
    s.write.binding_table_index = 0;
    s.write.last_render_target = true;
    s.write.header = g <= Generation::Gen5;
    s.write.null_render_target = g >= Generation::Gen8;
    s.exec_size = g >= Generation::Xe2 ? 16 : 8;
    s.eot = true;
    const Optional<RtPayload> p = render_target_payload(g, s.write);
    CHECK(p.has_value());
    if (!p.has_value()) continue;
    s.write.mlen = p.value().mlen;
    s.payload.src0 = grf(static_cast<uint16_t>(register_limit(g, 0) - 16), 0, Type::UD);
    if (g == Generation::Gen6) {
      s.payload.src0 = grf(2, 0, Type::UD);
      s.payload.src0.file = RegFile::Mrf;
    }
    if (g <= Generation::Gen5) s.base_mrf = 1;
    const Optional<Instruction> inst = build_render_target_write(d, s);
    CHECK(inst.has_value());
    if (!inst.has_value()) continue;
    const Instruction& i = inst.value();
    CHECK(i.op == (g >= Generation::Gen6 ? (has_split_send_opcodes(g) ? Mnemonic::Sendsc : Mnemonic::Sendc) : Mnemonic::Send));
    CHECK(i.send.sfid == 5 && i.send.eot);
    Word128 w;
    CHECK(encode(d, i, w) == EncodeStatus::Ok);
    Instruction back;
    CHECK(decode(d, w, back) == DecodeStatus::Ok && back == i);
    if (g == Generation::Gen8) {
      CHECK(w.bit(80));
      RenderTargetSend n = s;
      n.write.null_render_target = false;
      const Optional<Instruction> plain = build_render_target_write(d, n);
      Word128 pw;
      CHECK(plain.has_value() && encode(d, plain.value(), pw) == EncodeStatus::Ok && !pw.bit(80));
    }
    if (g >= Generation::Gen9) CHECK(((i.send.ex_desc >> 20) & 1u) == 1);
    // EOT without "last render target" is refused.
    RenderTargetSend bad = s;
    bad.write.last_render_target = false;
    CHECK(!build_render_target_write(d, bad).has_value());
    // Predicated on the "not discarded" flag.
    RenderTargetSend pred = s;
    pred.predicated = true;
    pred.flag_subnr = 1;
    const Optional<Instruction> pi = build_render_target_write(d, pred);
    CHECK(pi.has_value() && pi.value().pred_control == 1 && pi.value().flag_subnr == 1);
    pred.flag_nr = static_cast<uint8_t>(flag_register_count(g));
    CHECK(!build_render_target_write(d, pred).has_value());
  }
  // Gen12: render target index in the extended descriptor of the SEND.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen12);
    RenderTargetSend s;
    s.write.subtype = RtWriteSubtype::Simd16;
    s.write.render_target_index = 6;
    s.write.src0_alpha = true;
    s.write.mlen = 10;
    s.payload.src0 = grf(20, 0, Type::UD);
    const Optional<Instruction> i = build_render_target_write(d, s);
    CHECK(i.has_value() && i.value().op == Mnemonic::Sendc && i.value().send.ex_desc == (6u << 12 | 1u << 15) && !i.value().send.eot);
  }
}

void test_reads() {
  for (Generation g : kAll) {
    RenderTargetRead r;
    r.binding_table_index = 7;
    r.slot_group_high = true;
    r.per_sample = true;
    const Optional<Descriptor> d = render_target_read_descriptor(g, r);
    const bool has = g >= Generation::Gen9 && g <= Generation::Gen12_5;
    CHECK(d.has_value() == has);
    if (!has) {
      CHECK(!render_target_read_header_code(default_device_traits(g), grf(50, 0, Type::UD), r).has_value());
      continue;
    }
    const uint32_t v = make_descriptor(g, d.value()).value();
    CHECK((v & 0xFFu) == 7 && ((v >> 8) & 1u) == 0 && ((v >> 11) & 1u) == 1 && ((v >> 13) & 1u) == 1 && ((v >> 14) & 0xFu) == 13);
    CHECK(d.value().mlen == 2 && d.value().rlen == 8 && d.value().header_present);
    r.simd8 = true;
    CHECK(render_target_read_descriptor(g, r).value().rlen == 4);
    const Optional<InstructionSequence> s = render_target_read_header_code(default_device_traits(g), grf(50, 0, Type::UD), r);
    CHECK(s.has_value());
    if (!s.has_value()) continue;
    const InstructionSequence& q = s.value();
    CHECK(q.items[1].src[0].nr == 2 && q.items[2].op == Mnemonic::And && q.items[2].src[1].imm == ~(0xFu << 11));
    CHECK(q.count == (g >= Generation::Gen12 ? 4u : 3u));
    if (g >= Generation::Gen12) CHECK(q.items[3].dst.nr == 51 && q.items[3].dst.subnr == 4 && q.items[3].src[0].nr == 1 && q.items[3].src[0].subnr == 4);
  }
}

void test_descriptor64() {
  RenderTargetDescriptor64 d;
  d.opcode = 6;
  CHECK(!render_target_descriptor64(Generation::Xe3, d).has_value());
  d.opcode = 5;
  d.component_mask = 0xB;
  d.last_render_target = true;
  d.null_render_target = true;
  d.omask = true;
  d.source_depth = true;
  d.stencil = true;
  d.src0_alpha = true;
  const uint64_t v = render_target_descriptor64(Generation::Xe3P, d).value();
  CHECK(v == (5ull | 0xBull << 7 | 1ull << 14 | 1ull << 21 | 0xFull << 34));
  CHECK(parse_render_target_descriptor64(v).value() == d);
  d.opcode = 3;
  CHECK(!render_target_descriptor64(Generation::Xe3P, d).has_value());
  d.opcode = 6;
  d.component_mask = 0;
  CHECK(!render_target_descriptor64(Generation::Xe3P, d).has_value());
  // Every single-bit flip either is refused or re-encodes to itself.
  for (uint32_t bit = 0; bit < 64; ++bit) {
    const uint64_t f = v ^ (uint64_t(1) << bit);
    const Optional<RenderTargetDescriptor64> p = parse_render_target_descriptor64(f);
    if (p.has_value()) CHECK(render_target_descriptor64(Generation::Xe3P, p.value()).value() == f);
    const bool known = bit <= 5 || (bit >= 7 && bit <= 10) || bit == 14 || bit == 21 || (bit >= 34 && bit <= 37);
    if (!known) CHECK(!p.has_value());
  }
}

}  // namespace

int main() {
  test_subtypes();
  test_descriptors();
  test_ex_bits();
  test_payloads();
  test_header_code();
  test_sends();
  test_reads();
  test_descriptor64();
  if (g_failed) {
    printf("IntelEuRenderTargetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuRenderTargetTest: all passed\n");
  return 0;
}
