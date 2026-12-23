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

// Host test of the URB messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.4; checklist item G7):
//   - the Gen8 to Gen12.5 SIMD8 descriptor fields and lengths, the Gen12.5 fence, splitting long writes;
//   - the Gen4 to Gen8 block descriptors against the Encoding companion's urb_* positions (instruction bit - 96), round trips of every
//     field value per generation, the rules of block writes, splitting with padding and offsets;
//   - FF_SYNC header, descriptor and response; the fixed-function and vec4 header fields;
//   - the Xe2 LSC form, 32-bit and SENDG, and the run-time channel mask code;
//   - URB SENDs encoded and decoded on every generation that has each form.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

uint32_t value(Generation g, const Optional<Descriptor>& d) { return d.has_value() ? make_descriptor(g, d.value()).value() : 0xFFFFFFFFu; }

void test_simd8() {
  for (Generation g : kAll) {
    UrbSimd8Message m;
    m.slots = 2;
    const bool has = g >= Generation::Gen8 && g <= Generation::Gen12_5;
    CHECK(urb_simd8_descriptor(g, m).has_value() == has);
    m.op = UrbSimd8Op::Fence;
    m.slots = 0;
    CHECK(urb_simd8_descriptor(g, m).has_value() == (g == Generation::Gen12_5));
  }
  const Generation g = Generation::Gen9;
  UrbSimd8Message w;
  w.global_offset = 0x7FF;
  w.per_slot_offset = true;
  w.channel_mask = true;
  w.slots = 3;
  const Optional<Descriptor> d = urb_simd8_descriptor(g, w);
  CHECK(d.has_value() && d.value().mlen == 15 && d.value().rlen == 0 && d.value().header_present);
  CHECK(value(g, d) == (7u | 0x7FFu << 4 | 1u << 15 | 1u << 17 | 1u << 19 | 15u << 25));
  w.slots = 4;   // 17 registers
  CHECK(!urb_simd8_descriptor(g, w).has_value());
  w.slots = 3;
  w.global_offset = 0x800;
  CHECK(!urb_simd8_descriptor(g, w).has_value());
  CHECK(urb_simd8_write_slot_limit(false, false) == 3 && urb_simd8_write_slot_limit(true, true) == 3 && urb_simd8_write_slot_limit(true, false) == 3);
  UrbSimd8Message r;
  r.op = UrbSimd8Op::Read;
  r.slots = 4;
  r.per_slot_offset = true;
  CHECK(value(g, urb_simd8_descriptor(g, r)) == (8u | 1u << 17 | 1u << 19 | 16u << 20 | 2u << 25));
  r.slots = 5;
  CHECK(!urb_simd8_descriptor(g, r).has_value());
  r.slots = 1;
  r.channel_mask = true;
  CHECK(!urb_simd8_descriptor(g, r).has_value());
  UrbSimd8Message f;
  f.op = UrbSimd8Op::Fence;
  CHECK(value(Generation::Gen12_5, urb_simd8_descriptor(Generation::Gen12_5, f)) == (9u | 1u << 19 | 1u << 20 | 1u << 25));
  f.per_slot_offset = true;
  CHECK(!urb_simd8_descriptor(Generation::Gen12_5, f).has_value());
  CHECK(urb_channel_mask_dword(0xA).value() == 0xA0000u && !urb_channel_mask_dword(16).has_value());

  // Splitting 7 slots: 3 + 3 + 1, increasing offsets, the last part marked.
  CHECK(urb_simd8_write_part_count(7, false, false) == 3 && urb_simd8_write_part_count(0, false, false) == 0);
  const Optional<UrbWritePart> p0 = urb_simd8_write_part(7, 10, false, true, 0);
  const Optional<UrbWritePart> p2 = urb_simd8_write_part(7, 10, false, true, 2);
  CHECK(p0.has_value() && p0.value().global_offset == 10 && p0.value().count == 3 && p0.value().mlen == 14 && !p0.value().last);
  CHECK(p2.has_value() && p2.value().global_offset == 16 && p2.value().count == 1 && p2.value().mlen == 6 && p2.value().last && p2.value().first == 6);
  CHECK(!urb_simd8_write_part(7, 10, false, true, 3).has_value());
  CHECK(!urb_simd8_write_part(7, 2045, false, false, 1).has_value());   // 2045 + 3 is past 11 bits
  // Every part of every split is a valid descriptor.
  for (uint32_t slots = 1; slots < 40; ++slots) {
    for (uint32_t flags = 0; flags < 4; ++flags) {
      const bool ps = flags & 1, cm = flags & 2;
      uint32_t covered = 0;
      for (uint32_t i = 0; i < urb_simd8_write_part_count(slots, ps, cm); ++i) {
        const UrbWritePart p = urb_simd8_write_part(slots, 100, ps, cm, i).value();
        UrbSimd8Message m;
        m.global_offset = p.global_offset;
        m.per_slot_offset = ps;
        m.channel_mask = cm;
        m.slots = p.count;
        CHECK(urb_simd8_descriptor(g, m).has_value() && urb_simd8_descriptor(g, m).value().mlen == p.mlen && p.first == covered);
        covered += p.count;
      }
      CHECK(covered == slots);
    }
  }
}

void test_block_positions() {
  // Gen4 to Gen6: opcode 3:0, offset 9:4, swizzle 11:10, allocate 13, used 14, complete 15 (instruction bits 99:96 ... 111).
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5, Generation::Gen6}) {
    UrbBlockMessage m;
    m.global_offset = 0x2A;
    m.swizzle = UrbSwizzle::Transpose;
    m.used = true;
    m.complete = true;
    m.mlen = 5;
    if (g >= Generation::Gen6) m.mlen = 5;   // 4 data registers: even
    const uint32_t v = value(g, urb_block_descriptor(g, m));
    CHECK((v & 0xFFFFu) == (0x2Au << 4 | 2u << 10 | 1u << 14 | 1u << 15));
    CHECK(((v >> 19) & 1u) == (g >= Generation::Gen5 ? 1u : 0u) || g <= Generation::G45);
    const UrbBlockMessage back = parse_urb_block_descriptor(g, v);
    CHECK(back.global_offset == 0x2A && back.swizzle == UrbSwizzle::Transpose && back.used && back.complete && !back.allocate &&
          back.mlen == 5 && back.opcode == 0);
    m.global_offset = 64;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.global_offset = 0;
    m.per_slot_offset = true;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.per_slot_offset = false;
    m.mlen = 4;   // 3 data registers
    CHECK(urb_block_descriptor(g, m).has_value() == (g < Generation::Gen6));
    m.mlen = 5;
    m.opcode = e::kElkUrbOpcodeReadHword;   // reads from Gen7
    m.rlen = 2;
    CHECK(!urb_block_descriptor(g, m).has_value());
  }
  // Gen7: opcode 2:0, offset 13:3, swizzle 14, complete 15, per-slot 16.
  for (Generation g : {Generation::Gen7, Generation::Gen7_5}) {
    UrbBlockMessage m;
    m.opcode = e::kElkUrbOpcodeWriteOword;
    m.global_offset = 0x555;
    m.swizzle = UrbSwizzle::Interleave;
    m.complete = true;
    m.per_slot_offset = true;
    m.mlen = 2;
    const uint32_t v = value(g, urb_block_descriptor(g, m));
    CHECK((v & 0x7FFFFu) == (1u | 0x555u << 3 | 1u << 14 | 1u << 15 | 1u << 16) && ((v >> 19) & 1u));
    const UrbBlockMessage back = parse_urb_block_descriptor(g, v);
    CHECK(back.opcode == 1 && back.global_offset == 0x555 && back.swizzle == UrbSwizzle::Interleave && back.complete && back.per_slot_offset);
    m.swizzle = UrbSwizzle::Transpose;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.swizzle = UrbSwizzle::None;
    m.allocate = true;
    m.rlen = 1;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.allocate = false;
    m.rlen = 0;
    m.opcode = e::kGfx8UrbOpcodeAtomicAdd;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.opcode = e::kGfx7UrbOpcodeAtomicInc;
    CHECK(urb_block_descriptor(g, m).has_value());
  }
  // Gen8: opcode 3:0, offset 14:4, swizzle 15, per-slot 17, no complete; SIMD8 opcodes have their own builder.
  {
    const Generation g = Generation::Gen8;
    UrbBlockMessage m;
    m.opcode = e::kElkUrbOpcodeReadOword;
    m.global_offset = 0x7FF;
    m.swizzle = UrbSwizzle::Interleave;
    m.per_slot_offset = true;
    m.mlen = 1;
    m.rlen = 2;
    const uint32_t v = value(g, urb_block_descriptor(g, m));
    CHECK((v & 0x7FFFFu) == (3u | 0x7FFu << 4 | 1u << 15 | 1u << 17));
    const UrbBlockMessage back = parse_urb_block_descriptor(g, v);
    CHECK(back.opcode == 3 && back.global_offset == 0x7FF && back.swizzle == UrbSwizzle::Interleave && back.per_slot_offset && back.rlen == 2);
    m.complete = true;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.complete = false;
    m.opcode = e::kGfx8UrbOpcodeSimd8Write;
    CHECK(!urb_block_descriptor(g, m).has_value());
    m.opcode = e::kElkUrbOpcodeReadOword;
    m.rlen = 0;   // a read with no response
    CHECK(!urb_block_descriptor(g, m).has_value());
  }
  CHECK(!urb_block_descriptor(Generation::Gen9, UrbBlockMessage{}).has_value());
  // Every field value of every block generation round-trips through the parser.
  for (Generation g : {Generation::Gen4, Generation::Gen5, Generation::Gen6, Generation::Gen7, Generation::Gen8}) {
    uint32_t accepted = 0;
    for (uint32_t op = 0; op < 16; ++op) {
      for (uint32_t off : {0u, 1u, 63u, 64u, 2047u}) {
        for (uint32_t bits = 0; bits < 64; ++bits) {
          UrbBlockMessage m;
          m.opcode = static_cast<uint8_t>(op);
          m.global_offset = static_cast<uint16_t>(off);
          m.swizzle = static_cast<UrbSwizzle>(bits & 3u) == UrbSwizzle::Transpose ? UrbSwizzle::Transpose : static_cast<UrbSwizzle>(bits & 1u);
          m.allocate = bits & 4;
          m.used = bits & 8;
          m.complete = bits & 16;
          m.per_slot_offset = bits & 32;
          m.mlen = op == 1 && g <= Generation::Gen6 ? 1 : 3;
          m.rlen = m.allocate || op == 1 || op == 2 || op == 3 ? 1 : 0;
          const Optional<Descriptor> d = urb_block_descriptor(g, m);
          if (!d.has_value()) continue;
          ++accepted;
          const UrbBlockMessage back = parse_urb_block_descriptor(g, make_descriptor(g, d.value()).value());
          CHECK(back.opcode == m.opcode && back.global_offset == m.global_offset && back.swizzle == m.swizzle && back.allocate == m.allocate &&
                back.used == m.used && back.complete == m.complete && back.per_slot_offset == m.per_slot_offset && back.mlen == m.mlen &&
                back.rlen == m.rlen);
        }
      }
    }
    CHECK(accepted > 0);
  }
}

void test_block_splits() {
  CHECK(urb_block_write_part_count(30) == 3 && urb_block_write_part_count(14) == 1);
  // Gen6, interleaved: 30 registers as 14 + 14 + 2; 15 registers as 14 + 2 (padded).
  Optional<UrbWritePart> p = urb_block_write_part(Generation::Gen6, 30, 4, true, 1);
  CHECK(p.has_value() && p.value().global_offset == 11 && p.value().count == 14 && p.value().mlen == 15 && !p.value().last);
  p = urb_block_write_part(Generation::Gen6, 15, 4, true, 1);
  CHECK(p.has_value() && p.value().count == 2 && p.value().padded && p.value().mlen == 3 && p.value().last && p.value().first == 14);
  // Gen5 needs no padding; non-interleaved offsets advance one per register.
  p = urb_block_write_part(Generation::Gen5, 15, 4, false, 1);
  CHECK(p.has_value() && p.value().count == 1 && !p.value().padded && p.value().global_offset == 18);
  CHECK(!urb_block_write_part(Generation::Gen5, 15, 60, false, 1).has_value());   // offset 74 does not fit 6 bits
  CHECK(!urb_block_write_part(Generation::Gen9, 4, 0, false, 0).has_value());
  // Every part is a valid HWORD write.
  for (Generation g : {Generation::Gen4, Generation::Gen6, Generation::Gen7, Generation::Gen8}) {
    for (uint32_t regs = 1; regs < 50; ++regs) {
      for (uint32_t i = 0; i < urb_block_write_part_count(regs); ++i) {
        const Optional<UrbWritePart> q = urb_block_write_part(g, regs, 0, true, i);
        CHECK(q.has_value());
        if (!q.has_value()) continue;
        UrbBlockMessage m;
        m.global_offset = q.value().global_offset;
        m.swizzle = UrbSwizzle::Interleave;
        m.mlen = q.value().mlen;
        m.complete = q.value().last && g <= Generation::Gen7_5;
        CHECK(urb_block_descriptor(g, m).has_value());
      }
    }
  }
  // DW5 = 0xff00 from Gen7.
  for (Generation g : kAll) {
    const Optional<Instruction> i = urb_all_channels_code(default_device_traits(g), grf(40, 0, Type::UD));
    CHECK(i.has_value() == (g == Generation::Gen7 || g == Generation::Gen7_5 || g == Generation::Gen8));
    if (i.has_value()) CHECK(i.value().op == Mnemonic::Or && i.value().dst.subnr == 20 && i.value().src[0].subnr == 20 && i.value().src[1].imm == 0xFF00u);
  }
}

void test_ff_sync() {
  FfSyncHeader h;
  h.so_vertices = 3066;
  h.so_primitives = 1024;
  h.primitives = 1024;
  CHECK(ff_sync_header_dw0(h).value() == (3066u << 16 | 1024u) && ff_sync_header_dw1(h).value() == 1024u);
  h.so_vertices = 3067;
  CHECK(!ff_sync_header_dw0(h).has_value());
  h.so_vertices = 0;
  h.so_primitives = 1025;
  CHECK(!ff_sync_header_dw0(h).has_value());
  h.primitives = 1025;
  CHECK(!ff_sync_header_dw1(h).has_value());
  for (Generation g : kAll) {
    const Optional<Descriptor> d = ff_sync_descriptor(g);
    CHECK(d.has_value() == (g <= Generation::Gen6));
    if (!d.has_value()) continue;
    const uint32_t v = make_descriptor(g, d.value()).value();
    CHECK((v & 0xFu) == 1 && ((v >> 13) & 1u) == 1);
    const UrbBlockMessage m = parse_urb_block_descriptor(g, v);
    CHECK(m.allocate && m.mlen == 1 && m.rlen == 1);
  }
  const FfSyncResponse r = parse_ff_sync_response(0x80AB0123u | 0x7000u);
  CHECK(r.handle_valid && r.handle_id == 0xAB && r.handle == 0x123);
  CHECK(!parse_ff_sync_response(0x00000FFFu).handle_valid);
  // Header DW2 of the fixed-function kernels.
  CHECK(urb_ff_header_dw2(Generation::Gen5, 4, true, false, 0, false).value() == (4u << 2 | 2u));
  CHECK(urb_ff_header_dw2(Generation::Gen6, 31, true, true, 100, true).value() == (31u << 2 | 3u | 100u << 16));
  CHECK(!urb_ff_header_dw2(Generation::Gen5, 4, false, false, 1, true).has_value());
  CHECK(!urb_ff_header_dw2(Generation::Gen6, 4, false, false, 1, false).has_value());
  CHECK(!urb_ff_header_dw2(Generation::Gen6, 32, false, false, 0, false).has_value());
  CHECK(!urb_ff_header_dw2(Generation::Gen7, 1, false, false, 0, false).has_value());
  CHECK(urb_vec4_channel_masks_dw5(0x3, 0xC).value() == 0xC300u && !urb_vec4_channel_masks_dw5(16, 0).has_value());
  CHECK(urb_vec4_vertex_counts_dw2(3, 5) == 0x50003u);
}

void test_lsc_form() {
  for (Generation g : kAll) {
    UrbLscMessage u;
    CHECK(urb_lsc_descriptor(g, u).has_value() == (g >= Generation::Xe2));
  }
  const Generation g = Generation::Xe2;
  UrbLscMessage u;
  u.op = UrbLscOp::Store;
  u.components = 4;
  u.channels = 16;
  u.global_offset_slots = 3;
  const uint32_t v = make_descriptor(g, urb_lsc_descriptor(g, u).value()).value();
  const LscDescriptorFields f = parse_lsc_descriptor(g, v);
  CHECK(f.opcode == e::kLscOpStore && f.addr_size == e::kLscAddrSizeA32 && f.data_size == e::kLscDataSizeD32 && f.vector_code == 3 &&
        f.cache == e::kXe2LscCacheStoreL1ucL3uc && f.surface_type == 0 && f.mlen == 1 && f.rlen == 0);
  CHECK(urb_lsc_ex_bits(g, u).value() == (48u << 12));
  u.op = UrbLscOp::StoreCmask;
  u.components = 0x5;
  CHECK(parse_lsc_descriptor(g, make_descriptor(g, urb_lsc_descriptor(g, u).value()).value()).cmask == 5);
  u.op = UrbLscOp::Load;
  u.components = 8;
  const LscDescriptorFields l = parse_lsc_descriptor(g, make_descriptor(g, urb_lsc_descriptor(g, u).value()).value());
  CHECK(l.opcode == e::kLscOpLoad && l.rlen == 8 && l.cache == e::kXe2LscCacheLoadL1ucL3uc);
  u.global_offset_slots = 40000;
  CHECK(!urb_lsc_ex_bits(g, u).has_value());
  // SENDG: the offset in 4-byte elements.
  u.global_offset_slots = 5;
  u.op = UrbLscOp::Store;
  u.components = 2;
  CHECK(!urb_lsc_descriptor64(Generation::Xe3, u).has_value());
  const uint64_t d64 = urb_lsc_descriptor64(Generation::Xe3P, u).value();
  const LscDescriptor64 p = parse_lsc_descriptor64(e::kSfidUrb, d64).value();
  CHECK(p.global_offset == 20 && p.opcode == e::kLscOpStore && p.elements == 2 && p.addr_type_size == 0);
  // Run-time channel mask.
  const DeviceTraits d = default_device_traits(g);
  const Optional<InstructionSequence> s = urb_lsc_dynamic_cmask_code(d, v & ~0xF000u, grf(30, 0, Type::UD), grf(31, 0, Type::UD));
  CHECK(s.has_value() && s.value().count == 2 && s.value().items[0].op == Mnemonic::Shl && s.value().items[0].src[1].imm == 12 &&
        s.value().items[1].dst.nr == arf::kAddress && s.value().items[1].src[1].imm == (v & ~0xF000u));
  CHECK(!urb_lsc_dynamic_cmask_code(d, v | 0x1000u, grf(30, 0, Type::UD), grf(31, 0, Type::UD)).has_value());
  CHECK(!urb_lsc_dynamic_cmask_code(default_device_traits(Generation::Gen12_5), 0, grf(30, 0, Type::UD), grf(31, 0, Type::UD)).has_value());
}

void test_sends() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    SendRequest r;
    r.sfid = static_cast<uint8_t>(e::kSfidUrb);
    r.payload.src0 = grf(static_cast<uint16_t>(register_limit(g, 0) - 16), 0, Type::UD);
    r.eot = true;
    if (g <= Generation::Gen8) {
      // A complete-and-EOT block write of the vertex (Gen4 to Gen7.5), or a SIMD8 write on Gen8.
      if (g == Generation::Gen8) {
        UrbSimd8Message m;
        m.slots = 2;
        r.desc = urb_simd8_descriptor(g, m).value();
      } else {
        UrbBlockMessage m;
        m.mlen = 5;
        m.swizzle = UrbSwizzle::Interleave;
        m.complete = true;
        r.desc = urb_block_descriptor(g, m).value();
      }
      if (g == Generation::Gen6) {
        r.payload.src0.file = RegFile::Mrf;
        r.payload.src0.nr = 1;
      }
      if (g <= Generation::Gen5) r.base_mrf = 1;
    } else if (g <= Generation::Gen12_5) {
      UrbSimd8Message m;
      m.slots = 1;
      m.channel_mask = true;
      r.desc = urb_simd8_descriptor(g, m).value();
    } else {
      UrbLscMessage u;
      u.components = 4;
      r.desc = urb_lsc_descriptor(g, u).value();
      r.ex_function_bits = urb_lsc_ex_bits(g, u).value();
      r.payload.src1 = grf(static_cast<uint16_t>(register_limit(g, 0) - 8), 0, Type::UD);
      r.payload.ex_mlen = lsc_lengths(g, urb_lsc_message(g, u).value()).value().ex_mlen;
    }
    r.exec_size = g >= Generation::Xe2 ? 16 : 8;
    r.no_mask = false;
    const Optional<Instruction> s = build_send(d, r);
    CHECK(s.has_value());
    if (!s.has_value()) continue;
    Word128 w;
    CHECK(encode(d, s.value(), w) == EncodeStatus::Ok);
    Instruction back;
    CHECK(decode(d, w, back) == DecodeStatus::Ok && back == s.value() && back.send.sfid == 6 && back.send.eot);
    CHECK(eot_payload_ok(d, back));
  }
}

}  // namespace

int main() {
  test_simd8();
  test_block_positions();
  test_block_splits();
  test_ff_sync();
  test_lsc_form();
  test_sends();
  if (g_failed) {
    printf("IntelEuUrbTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuUrbTest: all passed\n");
  return 0;
}
