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

// Host test of the data port before LSC (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.6; checklist item G9):
//   - shared function and message type of every operation per generation, written out by hand from the 11.11.6 table and the Opcodes
//     companion (not from the generated constants), and the generations that lack each message;
//   - the descriptor field positions against the Encoding companion (dp_msg_type 113:110 + category 114 on Gen7, 114:110 on Gen8,
//     scratch_* fields), message control values of the table, lengths of every payload;
//   - every refusal (fields set on the wrong operation, header rules, A64 binding table indices, ranges, lengths);
//   - random messages through descriptor and parser, bit flips of valid descriptors;
//   - header set-up code and SENDs encoded and decoded, split sends on Gen9 and later.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuDataPort.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Op = DataPortOp;

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const Generation kPort[] = {Generation::Gen7, Generation::Gen7_5, Generation::Gen8, Generation::Gen9, Generation::Gen11, Generation::Gen12};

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

// A valid message of each operation on generation `g` with default-ish fields.
DataPortMessage sample(Generation g, Op op) {
  DataPortMessage m;
  m.op = op;
  m.binding_table_index = 7;
  switch (op) {
    case Op::UntypedRead: case Op::UntypedWrite:
      m.components = 2;
      m.header = g == Generation::Gen7;
      break;
    case Op::UntypedAtomic:
      m.atomic_op = e::kAopAdd;
      m.return_data = true;
      m.header = g == Generation::Gen7;
      break;
    case Op::UntypedFloatAtomic:
      m.atomic_op = e::kAopFmax;
      break;
    case Op::A64UntypedRead: case Op::A64UntypedWrite:
      m.binding_table_index = 253;
      m.components = 4;
      break;
    case Op::A64UntypedAtomic: case Op::A64UntypedFloatAtomic:
      m.binding_table_index = 255;
      m.atomic_op = op == Op::A64UntypedAtomic ? e::kAopCmpwr : e::kAopFcmpwr;
      m.element_bytes = 4;
      m.return_data = true;
      break;
    case Op::TypedRead: case Op::TypedWrite:
      m.components = 4;
      m.coordinates = 2;
      m.header = true;
      break;
    case Op::TypedAtomic:
      m.atomic_op = e::kAopInc;
      m.coordinates = 3;
      m.header = true;
      break;
    case Op::ByteScatteredRead: case Op::ByteScatteredWrite:
      m.element_bytes = 2;
      break;
    case Op::A64ScatteredRead: case Op::A64ScatteredWrite:
      m.binding_table_index = 253;
      m.element_bytes = 4;
      break;
    case Op::DwordScatteredRead: case Op::DwordScatteredWrite: case Op::ConstantDwordScatteredRead:
      break;
    case Op::OwordBlockRead: case Op::UnalignedOwordBlockRead: case Op::OwordBlockWrite: case Op::ConstantOwordBlockRead:
    case Op::ConstantUnalignedOwordBlockRead:
      m.owords = 4;
      m.header = true;
      break;
    case Op::A64OwordBlockRead: case Op::A64UnalignedOwordBlockRead: case Op::A64OwordBlockWrite:
      m.binding_table_index = 255;
      m.owords = 8;
      m.header = true;
      break;
    case Op::MemoryFence: case Op::RenderCacheFence:
      m.binding_table_index = 0;
      m.header = true;
      m.commit = true;
      break;
    case Op::ScratchRead: case Op::ScratchWrite:
      m.binding_table_index = 0;
      m.header = true;
      m.scratch_registers = 2;
      m.scratch_offset = 0x123;
      break;
  }
  return m;
}

struct Expected {
  Op op;
  uint8_t ivb_sfid, ivb_type;   // 0xFF: none
  uint8_t sfid, type;           // Haswell and later
  Generation first;
};
// From the 11.11.6 table (SFID and type columns, Gen9+), the Ivy Bridge notes and the companion's Ivy Bridge data cache and render cache
// tables.
const Expected kExpected[] = {
    {Op::UntypedRead, 10, 5, 12, 1, Generation::Gen7},
    {Op::UntypedWrite, 10, 13, 12, 9, Generation::Gen7},
    {Op::UntypedAtomic, 10, 6, 12, 2, Generation::Gen7},
    {Op::UntypedFloatAtomic, 0xFF, 0, 12, 27, Generation::Gen9},
    {Op::A64UntypedRead, 0xFF, 0, 12, 17, Generation::Gen8},
    {Op::A64UntypedWrite, 0xFF, 0, 12, 25, Generation::Gen8},
    {Op::A64UntypedAtomic, 0xFF, 0, 12, 18, Generation::Gen8},
    {Op::A64UntypedFloatAtomic, 0xFF, 0, 12, 29, Generation::Gen9},
    {Op::TypedRead, 5, 5, 12, 5, Generation::Gen7},
    {Op::TypedWrite, 5, 13, 12, 13, Generation::Gen7},
    {Op::TypedAtomic, 5, 6, 12, 6, Generation::Gen7},
    {Op::ByteScatteredRead, 10, 4, 10, 4, Generation::Gen7},
    {Op::ByteScatteredWrite, 10, 12, 10, 12, Generation::Gen7},
    {Op::DwordScatteredRead, 10, 3, 10, 3, Generation::Gen7},
    {Op::DwordScatteredWrite, 10, 11, 10, 11, Generation::Gen7},
    {Op::A64ScatteredRead, 0xFF, 0, 12, 16, Generation::Gen9},
    {Op::A64ScatteredWrite, 0xFF, 0, 12, 26, Generation::Gen8},
    {Op::OwordBlockRead, 10, 0, 10, 0, Generation::Gen7},
    {Op::UnalignedOwordBlockRead, 10, 1, 10, 1, Generation::Gen7},
    {Op::OwordBlockWrite, 10, 8, 10, 8, Generation::Gen7},
    {Op::A64OwordBlockRead, 0xFF, 0, 12, 20, Generation::Gen8},
    {Op::A64UnalignedOwordBlockRead, 0xFF, 0, 12, 20, Generation::Gen8},
    {Op::A64OwordBlockWrite, 0xFF, 0, 12, 21, Generation::Gen8},
    {Op::ConstantOwordBlockRead, 9, 0, 9, 0, Generation::Gen7},
    {Op::ConstantUnalignedOwordBlockRead, 9, 1, 9, 1, Generation::Gen7},
    {Op::ConstantDwordScatteredRead, 9, 3, 9, 3, Generation::Gen7},
    {Op::MemoryFence, 10, 7, 10, 7, Generation::Gen7},
    {Op::RenderCacheFence, 5, 7, 5, 7, Generation::Gen7},
};

uint32_t desc_value(Generation g, const Optional<Descriptor>& d) {
  if (!d.has_value()) return 0xFFFFFFFFu;
  const Optional<uint32_t> v = make_descriptor(g, d.value());
  return v.has_value() ? v.value() : 0xFFFFFFFEu;
}

void test_routes() {
  for (Generation g : kAll) {
    for (const Expected& x : kExpected) {
      const DataPortMessage m = sample(g, x.op);
      const Optional<DataPortLayout> l = data_port_layout(g, m);
      const bool port = g >= Generation::Gen7 && g <= Generation::Gen12;
      const bool has = port && g >= x.first;
      CHECK(l.has_value() == has);
      if (!l.has_value() || !has) continue;
      const bool ivb = g == Generation::Gen7;
      CHECK(l.value().sfid == (ivb ? x.ivb_sfid : x.sfid));
      CHECK(l.value().message_type == (ivb ? x.ivb_type : x.type));
      // The type lands in bits 17:14 (Gen7, 7.5) or 18:14 (Gen8 and later): instruction bits 113:110 / 114:110 minus 96.
      const uint32_t v = desc_value(g, data_port_descriptor(g, m));
      const uint32_t type_field = g <= Generation::Gen7_5 ? (v >> 14) & 0xF : (v >> 14) & 0x1F;
      CHECK(type_field == l.value().message_type);
      CHECK((v & 0xFF) == m.binding_table_index);
      CHECK(((v >> 19) & 1) == (m.header ? 1u : 0u));
      if (g <= Generation::Gen7_5) CHECK(((v >> 18) & 1) == 0);   // category: surface
    }
    // Scratch: Gen7 to Gen8 only, to the data cache.
    for (Op op : {Op::ScratchRead, Op::ScratchWrite}) {
      const Optional<DataPortLayout> l = data_port_layout(g, sample(g, op));
      CHECK(l.has_value() == (g >= Generation::Gen7 && g <= Generation::Gen8));
      if (l.has_value()) CHECK(l.value().sfid == 10);
    }
  }
  // The Gen12 16-bit A64 atomics have their own types.
  DataPortMessage h = sample(Generation::Gen12, Op::A64UntypedAtomic);
  h.element_bytes = 2;
  CHECK(data_port_layout(Generation::Gen12, h).value().message_type == 19);
  CHECK(!data_port_layout(Generation::Gen11, h).has_value());
  h.op = Op::A64UntypedFloatAtomic;
  h.atomic_op = e::kAopFmin;
  CHECK(data_port_layout(Generation::Gen12, h).value().message_type == 30);
  CHECK(!data_port_layout(Generation::Gen9, h).has_value());
}

void test_controls() {
  const Generation g = Generation::Gen9;
  // Untyped read of 3 components, SIMD16: channel disable 0x8, SIMD mode 1.
  DataPortMessage u;
  u.op = Op::UntypedRead;
  u.components = 3;
  u.channels = 16;
  u.binding_table_index = 0x21;
  CHECK(data_port_message_control(g, u).value() == (0x8u | 1u << 4));
  DataPortLayout l = data_port_layout(g, u).value();
  CHECK(l.address_registers == 2 && l.data_registers == 0 && l.response == 6 && l.header == 0);
  CHECK(desc_value(g, data_port_descriptor(g, u)) == (0x21u | 0x18u << 8 | 1u << 14 | 2u << 25 | 6u << 20));
  u.channels = 8;
  u.components = 1;
  CHECK(data_port_message_control(g, u).value() == (0xEu | 2u << 4));
  CHECK(data_port_channel_mask(4).value() == 0 && data_port_channel_mask(2).value() == 0xC && !data_port_channel_mask(5).has_value() &&
        !data_port_channel_mask(0).has_value());
  // Untyped write SIMD8 of 4 components: mlen 1 + 4, or 1 with ex_mlen 4 split.
  u.op = Op::UntypedWrite;
  u.components = 4;
  const Descriptor dw = data_port_descriptor(g, u).value();
  CHECK(dw.mlen == 5 && dw.rlen == 0);
  const Descriptor ds = data_port_descriptor(g, u, true).value();
  CHECK(ds.mlen == 1 && ds.rlen == 0 && data_port_ex_mlen(g, u).value() == 4);
  CHECK(!data_port_descriptor(Generation::Gen8, u, true).has_value());   // no split sends before Gen9
  // A64 write SIMD16 of 4 components: 4 address registers, 8 data.
  DataPortMessage a = sample(g, Op::A64UntypedWrite);
  a.channels = 16;
  l = data_port_layout(g, a).value();
  CHECK(l.address_registers == 4 && l.data_registers == 8 && data_port_descriptor(g, a).value().mlen == 12);
  // Untyped atomics: bits 3:0 op, bit 4 SIMD8, bit 5 return; compare-exchange two operands.
  DataPortMessage at;
  at.op = Op::UntypedAtomic;
  at.atomic_op = e::kAopCmpwr;
  at.return_data = true;
  CHECK(data_port_message_control(g, at).value() == (14u | 1u << 4 | 1u << 5));
  l = data_port_layout(g, at).value();
  CHECK(l.address_registers == 1 && l.data_registers == 2 && l.response == 1);
  at.channels = 16;
  at.atomic_op = e::kAopPredec;
  at.return_data = false;
  CHECK(data_port_message_control(g, at).value() == 15u);
  l = data_port_layout(g, at).value();
  CHECK(l.address_registers == 2 && l.data_registers == 0 && l.response == 0);
  CHECK(data_port_atomic_operands(e::kAopInc, false).value() == 0 && data_port_atomic_operands(e::kAopDec, false).value() == 0 &&
        data_port_atomic_operands(e::kAopAdd, false).value() == 1 && data_port_atomic_operands(e::kAopFcmpwr, true).value() == 2 &&
        data_port_atomic_operands(e::kAopFmin, true).value() == 1);
  CHECK(!data_port_atomic_operands(0, false).has_value() && !data_port_atomic_operands(16, false).has_value() &&
        !data_port_atomic_operands(e::kAopFadd, true).has_value() && !data_port_atomic_operands(0, true).has_value());
  // Float atomic: op in bits 1:0.
  at.op = Op::UntypedFloatAtomic;
  at.atomic_op = e::kAopFcmpwr;
  at.channels = 8;
  CHECK(data_port_message_control(g, at).value() == (3u | 1u << 4));
  at.atomic_op = e::kAopFadd;   // 4 does not fit bits 1:0
  CHECK(!data_port_layout(g, at).has_value());
  // A64 atomics: bit 4 = 64-bit data, SIMD8 only; 64-bit operands and results take two registers.
  DataPortMessage a64 = sample(g, Op::A64UntypedAtomic);
  a64.element_bytes = 8;
  CHECK(data_port_message_control(g, a64).value() == (14u | 1u << 4 | 1u << 5));
  l = data_port_layout(g, a64).value();
  CHECK(l.address_registers == 2 && l.data_registers == 4 && l.response == 2);
  a64.channels = 16;
  CHECK(!data_port_layout(g, a64).has_value());
  a64.channels = 8;
  a64.element_bytes = 1;
  CHECK(!data_port_layout(g, a64).has_value());
  // Typed: slot group 1 (low) or 2 (high) in bits 5:4.
  DataPortMessage t = sample(g, Op::TypedWrite);
  t.components = 1;
  t.high_slot_group = true;
  CHECK(data_port_message_control(g, t).value() == (0xEu | 2u << 4));
  l = data_port_layout(g, t).value();
  CHECK(l.header == 1 && l.address_registers == 2 && l.data_registers == 1 && l.response == 0);
  t.op = Op::TypedRead;
  t.high_slot_group = false;
  t.components = 4;
  t.coordinates = 4;
  CHECK(data_port_message_control(g, t).value() == (0u | 1u << 4));
  l = data_port_layout(g, t).value();
  CHECK(l.address_registers == 4 && l.response == 4);
  DataPortMessage ta = sample(g, Op::TypedAtomic);
  ta.high_slot_group = true;
  ta.return_data = true;
  ta.atomic_op = e::kAopUmin;
  CHECK(data_port_message_control(g, ta).value() == (13u | 1u << 4 | 1u << 5));
  l = data_port_layout(g, ta).value();
  CHECK(l.header == 1 && l.address_registers == 3 && l.data_registers == 1 && l.response == 1);
  // Byte scattered: bit 0 SIMD16, bits 3:2 element size.
  DataPortMessage b = sample(g, Op::ByteScatteredWrite);
  b.channels = 16;
  b.element_bytes = 4;
  CHECK(data_port_message_control(g, b).value() == (1u | 2u << 2));
  l = data_port_layout(g, b).value();
  CHECK(l.address_registers == 2 && l.data_registers == 2);
  b.element_bytes = 8;
  CHECK(!data_port_layout(g, b).has_value());
  // Dword scattered: bit 1 always.
  DataPortMessage dsr = sample(g, Op::DwordScatteredRead);
  CHECK(data_port_message_control(g, dsr).value() == 2u);
  dsr.channels = 16;
  CHECK(data_port_message_control(g, dsr).value() == 3u && data_port_layout(g, dsr).value().response == 2);
  // A64 scattered: subtype byte, bits 3:2 log2 size, bit 4 SIMD16.
  DataPortMessage as = sample(g, Op::A64ScatteredRead);
  as.channels = 16;
  as.element_bytes = 2;
  CHECK(data_port_message_control(g, as).value() == (1u << 2 | 1u << 4));
  l = data_port_layout(g, as).value();
  CHECK(l.address_registers == 4 && l.response == 2);
  // OWord blocks: block size codes, registers.
  DataPortMessage ob = sample(g, Op::OwordBlockRead);
  const uint8_t owords[] = {1, 1, 2, 4, 8};
  const uint8_t regs[] = {1, 1, 1, 2, 4};
  for (uint32_t i = 0; i < 5; ++i) {
    ob.owords = owords[i];
    ob.high_oword = i == 1;
    CHECK(data_port_message_control(g, ob).value() == i);
    CHECK(data_port_layout(g, ob).value().response == regs[i]);
  }
  ob.owords = 16;
  ob.high_oword = false;
  CHECK(!data_port_layout(g, ob).has_value());
  CHECK(data_port_message_control(Generation::Gen12, ob).value() == 5 && data_port_layout(Generation::Gen12, ob).value().response == 8);
  ob.owords = 2;
  ob.high_oword = true;   // only a single OWord has halves
  CHECK(!data_port_layout(g, ob).has_value());
  ob.high_oword = false;
  ob.owords = 3;
  CHECK(!data_port_layout(g, ob).has_value());
  DataPortMessage obw = sample(g, Op::OwordBlockWrite);
  obw.owords = 8;
  CHECK(data_port_descriptor(g, obw).value().mlen == 5 && data_port_descriptor(g, obw).value().rlen == 0);
  // A64 blocks: bits 4:3 = 1 for unaligned; no 16-OWord form.
  DataPortMessage ab = sample(g, Op::A64UnalignedOwordBlockRead);
  ab.owords = 2;
  CHECK(data_port_message_control(g, ab).value() == (2u | 1u << 3));
  ab.op = Op::A64OwordBlockRead;
  CHECK(data_port_message_control(g, ab).value() == 2u);
  ab.owords = 16;
  CHECK(!data_port_layout(Generation::Gen12, ab).has_value());
  // Fences: commit = descriptor bit 13 and one response register.
  DataPortMessage f = sample(g, Op::MemoryFence);
  CHECK(desc_value(g, data_port_descriptor(g, f)) == (1u << 13 | 7u << 14 | 1u << 19 | 1u << 25 | 1u << 20));
  f.commit = false;
  CHECK(desc_value(g, data_port_descriptor(g, f)) == (7u << 14 | 1u << 19 | 1u << 25));
}

void test_scratch() {
  // Encoding companion: scratch_read_write 113, scratch_type 112, scratch_invalidate_after_read 111, scratch_block_size 109:108,
  // scratch_addr_offset 107:96, dp_category 114 (all minus 96).
  for (Generation g : {Generation::Gen7, Generation::Gen7_5, Generation::Gen8}) {
    DataPortMessage s = sample(g, Op::ScratchRead);
    s.invalidate_after_read = true;
    s.scratch_dwords = true;
    s.scratch_offset = 0xFFF;
    s.scratch_registers = 4;
    const Descriptor d = data_port_descriptor(g, s).value();
    CHECK(d.function_control == (1u << 18 | 0u << 17 | 1u << 16 | 1u << 15 | 2u << 12 | 0xFFFu));
    CHECK(d.mlen == 1 && d.rlen == 4 && d.header_present);
    s.op = Op::ScratchWrite;
    s.invalidate_after_read = false;
    s.scratch_dwords = false;
    s.scratch_offset = 5;
    s.scratch_registers = 1;
    const Descriptor w = data_port_descriptor(g, s).value();
    CHECK(w.function_control == (1u << 18 | 1u << 17 | 5u) && w.mlen == 2 && w.rlen == 0);
    s.scratch_registers = 8;
    CHECK(data_port_layout(g, s).has_value() == (g >= Generation::Gen7_5));
    if (g >= Generation::Gen7_5) CHECK(((data_port_descriptor(g, s).value().function_control >> 12) & 3u) == 3u);
    s.scratch_registers = 3;
    CHECK(!data_port_layout(g, s).has_value());
    s.scratch_registers = 2;
    s.scratch_offset = 0x1000;
    CHECK(!data_port_layout(g, s).has_value());
    s.scratch_offset = 0;
    s.invalidate_after_read = true;   // a read-only flag
    CHECK(!data_port_layout(g, s).has_value());
    s.invalidate_after_read = false;
    s.header = false;
    CHECK(!data_port_layout(g, s).has_value());
  }
}

void test_refusals() {
  const Generation g = Generation::Gen9;
  // Fields an operation does not have.
  DataPortMessage m = sample(g, Op::UntypedRead);
  m.atomic_op = 1;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::UntypedRead);
  m.coordinates = 1;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::OwordBlockRead);
  m.channels = 16;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::MemoryFence);
  m.binding_table_index = 3;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::DwordScatteredRead);
  m.element_bytes = 4;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::TypedRead);
  m.channels = 16;   // typed messages are SIMD8 halves
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::UntypedAtomic);
  m.element_bytes = 8;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::ScratchWrite);
  CHECK(!data_port_layout(g, m).has_value());   // no scratch messages on Gen9
  m = sample(Generation::Gen8, Op::ScratchWrite);
  m.binding_table_index = 1;
  CHECK(!data_port_layout(Generation::Gen8, m).has_value());
  // Header rules.
  m = sample(Generation::Gen7, Op::UntypedRead);
  m.header = false;
  CHECK(!data_port_layout(Generation::Gen7, m).has_value());
  m = sample(Generation::Gen7_5, Op::UntypedRead);
  m.header = true;
  CHECK(data_port_layout(Generation::Gen7_5, m).value().header == 1);
  m = sample(g, Op::A64UntypedRead);
  m.header = true;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::A64ScatteredWrite);
  m.header = true;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::TypedWrite);
  m.header = false;
  CHECK(!data_port_layout(g, m).has_value());
  CHECK(data_port_layout(Generation::Gen11, m).has_value() && data_port_layout(Generation::Gen12, m).value().header == 0);
  m = sample(g, Op::OwordBlockRead);
  m.header = false;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::MemoryFence);
  m.header = false;
  CHECK(!data_port_layout(g, m).has_value());
  // A64 binding table indices.
  for (uint32_t bti = 0; bti < 256; ++bti) {
    m = sample(g, Op::A64UntypedWrite);
    m.binding_table_index = static_cast<uint8_t>(bti);
    CHECK(data_port_layout(g, m).has_value() == (bti == 253 || bti == 255));
  }
  // Channels, components, coordinates.
  m = sample(g, Op::UntypedRead);
  m.channels = 4;
  CHECK(!data_port_layout(g, m).has_value());
  m.channels = 32;
  CHECK(!data_port_layout(g, m).has_value());
  m.channels = 8;
  m.components = 0;
  CHECK(!data_port_layout(g, m).has_value());
  m.components = 5;
  CHECK(!data_port_layout(g, m).has_value());
  m = sample(g, Op::TypedWrite);
  m.coordinates = 0;
  CHECK(!data_port_layout(g, m).has_value());
  m.coordinates = 5;
  CHECK(!data_port_layout(g, m).has_value());
  // Message length: a SIMD16 A64 write of 4 components with 16 channels is 12, but a typed write cannot exceed 15 either way; an
  // invalid operation number is refused.
  m = sample(g, Op::UntypedWrite);
  m.channels = 16;
  m.components = 4;
  CHECK(data_port_descriptor(g, m).value().mlen == 10);
  m.op = static_cast<Op>(kDataPortOpCount);
  CHECK(!data_port_layout(g, m).has_value());
  // Split sends need data registers.
  m = sample(g, Op::UntypedRead);
  CHECK(!data_port_descriptor(g, m, true).has_value());
  // Outside Gen7 to Gen12.0.
  for (Generation x : {Generation::Gen6, Generation::Gen12_5, Generation::Xe2})
    CHECK(!data_port_layout(x, sample(x, Op::OwordBlockRead)).has_value() && !parse_data_port_descriptor(x, 10, 0).has_value());
}

// A random valid message on `g` (or one that the builder refuses; the caller checks).
DataPortMessage random_message(Rng& rng, Generation g) {
  DataPortMessage m = sample(g, static_cast<Op>(rng.below(kDataPortOpCount)));
  switch (m.op) {
    case Op::UntypedRead: case Op::UntypedWrite: case Op::A64UntypedRead: case Op::A64UntypedWrite:
      m.components = static_cast<uint8_t>(1 + rng.below(4));
      m.channels = rng.below(2) ? 16 : 8;
      break;
    case Op::UntypedAtomic: m.atomic_op = static_cast<uint8_t>(1 + rng.below(15)); m.channels = rng.below(2) ? 16 : 8; break;
    case Op::UntypedFloatAtomic: m.atomic_op = static_cast<uint8_t>(1 + rng.below(3)); m.channels = rng.below(2) ? 16 : 8; break;
    case Op::A64UntypedAtomic:
      m.atomic_op = static_cast<uint8_t>(1 + rng.below(15));
      m.element_bytes = static_cast<uint8_t>(2u << rng.below(3));
      break;
    case Op::A64UntypedFloatAtomic:
      m.atomic_op = static_cast<uint8_t>(1 + rng.below(3));
      m.element_bytes = static_cast<uint8_t>(2u << rng.below(3));
      break;
    case Op::TypedRead: case Op::TypedWrite:
      m.components = static_cast<uint8_t>(1 + rng.below(4));
      m.coordinates = static_cast<uint8_t>(1 + rng.below(4));
      m.high_slot_group = rng.below(2);
      m.header = g < Generation::Gen11 || rng.below(2);
      break;
    case Op::TypedAtomic:
      m.atomic_op = static_cast<uint8_t>(1 + rng.below(15));
      m.coordinates = static_cast<uint8_t>(1 + rng.below(4));
      m.high_slot_group = rng.below(2);
      m.header = g < Generation::Gen11 || rng.below(2);
      break;
    case Op::ByteScatteredRead: case Op::ByteScatteredWrite: case Op::A64ScatteredRead: case Op::A64ScatteredWrite:
      m.element_bytes = static_cast<uint8_t>(1u << rng.below(3));
      m.channels = rng.below(2) ? 16 : 8;
      if (m.op == Op::ByteScatteredRead || m.op == Op::ByteScatteredWrite) m.header = rng.below(2);
      break;
    case Op::DwordScatteredRead: case Op::DwordScatteredWrite: case Op::ConstantDwordScatteredRead:
      m.channels = rng.below(2) ? 16 : 8;
      m.header = rng.below(2);
      break;
    case Op::OwordBlockRead: case Op::UnalignedOwordBlockRead: case Op::OwordBlockWrite: case Op::ConstantOwordBlockRead:
    case Op::ConstantUnalignedOwordBlockRead: case Op::A64OwordBlockRead: case Op::A64UnalignedOwordBlockRead: case Op::A64OwordBlockWrite:
      m.owords = static_cast<uint8_t>(1u << rng.below(5));
      m.high_oword = m.owords == 1 && rng.below(2);
      break;
    case Op::MemoryFence: case Op::RenderCacheFence: m.commit = rng.below(2); break;
    case Op::ScratchRead: case Op::ScratchWrite:
      m.scratch_registers = static_cast<uint8_t>(1u << rng.below(4));
      m.scratch_offset = static_cast<uint16_t>(rng.below(4096));
      m.scratch_dwords = rng.below(2);
      m.invalidate_after_read = m.op == Op::ScratchRead && rng.below(2);
      break;
  }
  if (m.op != Op::MemoryFence && m.op != Op::RenderCacheFence && m.op != Op::ScratchRead && m.op != Op::ScratchWrite &&
      m.binding_table_index != 253 && m.binding_table_index != 255)
    m.binding_table_index = static_cast<uint8_t>(rng.below(256));
  return m;
}

void test_random() {
  Rng rng{0xD474};
  for (Generation g : kPort) {
    uint32_t built = 0;
    for (uint32_t i = 0; i < 20000; ++i) {
      const DataPortMessage m = random_message(rng, g);
      const Optional<Descriptor> d = data_port_descriptor(g, m);
      const Optional<DataPortLayout> l = data_port_layout(g, m);
      CHECK(d.has_value() == l.has_value());
      if (!d.has_value()) continue;
      ++built;
      const uint32_t v = make_descriptor(g, d.value()).value();
      const Optional<DataPortMessage> back = parse_data_port_descriptor(g, l.value().sfid, v);
      CHECK(back.has_value());
      if (back.has_value() && !(back.value() == m)) {
        printf("  mismatch gen %u op %u\n", unsigned(g), unsigned(m.op));
        CHECK(back.value() == m);
      }
      // Bit flips: whatever the parser accepts is a message this unit would build with the same function control.
      for (uint32_t f = 0; f < 4; ++f) {
        const uint32_t flipped = v ^ (1u << rng.below(20));
        const Optional<DataPortMessage> p = parse_data_port_descriptor(g, l.value().sfid, flipped);
        if (!p.has_value()) continue;
        const Optional<Descriptor> again = data_port_descriptor(g, p.value());
        CHECK(again.has_value());
        if (again.has_value()) CHECK(again.value().function_control == parse_descriptor(g, flipped).function_control);
      }
    }
    CHECK(built > 5000);
  }
  // Hostile descriptors on every SFID.
  for (Generation g : kPort) {
    for (uint32_t i = 0; i < 20000; ++i) {
      const uint8_t sfid = static_cast<uint8_t>(rng.below(16));
      const uint32_t v = rng.next() & 0x7FFFFFFFu;
      const Optional<DataPortMessage> p = parse_data_port_descriptor(g, sfid, v);
      if (!p.has_value()) continue;
      const Optional<DataPortLayout> l = data_port_layout(g, p.value());
      CHECK(l.has_value() && l.value().sfid == sfid);
    }
  }
}

void test_header_code() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const Operand header = grf(20, 0, Type::UD);
    const bool port = g >= Generation::Gen7 && g <= Generation::Gen12;
    const Optional<InstructionSequence> b = data_port_block_header_code(d, header, immediate(Type::UD, 0x40));
    CHECK(b.has_value() == port);
    if (b.has_value()) {
      CHECK(b.value().count == 2 && b.value().items[0].src[0].nr == 0 && b.value().items[0].exec_size == 8);
      const Instruction& mov = b.value().items[1];
      CHECK(mov.op == Mnemonic::Mov && mov.exec_size == 1 && mov.no_mask && mov.dst.nr == 20 && mov.dst.subnr == 8 && mov.src[0].imm == 0x40);
    }
    const Optional<InstructionSequence> br = data_port_block_header_code(d, header, grf(30, 4, Type::UD));
    CHECK(br.has_value() == port);
    if (br.has_value()) CHECK(br.value().items[1].src[0].nr == 30 && br.value().items[1].src[0].subnr == 4 &&
                              br.value().items[1].src[0].region == kScalarRegion);
    CHECK(!data_port_block_header_code(d, header, grf(30, 2, Type::UD)).has_value());   // not dword aligned
    CHECK(!data_port_block_header_code(d, header, immediate(Type::F, 0)).has_value());
    const Optional<InstructionSequence> a = data_port_a64_block_header_code(d, header, grf(31, 0, Type::UD), grf(31, 4, Type::UD));
    CHECK(a.has_value() == (port && g >= Generation::Gen8));
    if (a.has_value()) CHECK(a.value().count == 3 && a.value().items[1].dst.subnr == 0 && a.value().items[2].dst.subnr == 4);
    const Optional<InstructionSequence> t = data_port_typed_header_code(d, header, immediate(Type::UD, 0xFFFF));
    CHECK(t.has_value() == port);
    if (t.has_value()) {
      CHECK(t.value().count == 2 && t.value().items[0].src[0].file == RegFile::Immediate && t.value().items[0].src[0].imm == 0 &&
            t.value().items[0].exec_size == 8 && t.value().items[1].dst.subnr == 28 && t.value().items[1].src[0].imm == 0xFFFF);
    }
    CHECK(data_port_r0_header_code(d, header).has_value() == port);
    CHECK(!data_port_r0_header_code(d, grf(20, 4, Type::UD)).has_value());
  }
}

void test_sends() {
  for (Generation g : kPort) {
    const DeviceTraits dev = default_device_traits(g);
    for (uint32_t i = 0; i < kDataPortOpCount; ++i) {
      DataPortSend s;
      s.message = sample(g, static_cast<Op>(i));
      const Optional<DataPortLayout> l = data_port_layout(g, s.message);
      if (!l.has_value()) continue;
      s.payload.src0 = grf(10, 0, Type::UD);
      s.response = l.value().response ? grf_dst(40, 0, Type::UD) : null_operand(Type::UW);
      s.exec_size = 8;
      const Optional<Instruction> inst = build_data_port_send(dev, s);
      CHECK(inst.has_value());
      if (!inst.has_value()) continue;
      Word128 w;
      CHECK(encode(dev, inst.value(), w) == EncodeStatus::Ok);
      Instruction back;
      CHECK(decode(dev, w, back) == DecodeStatus::Ok && back == inst.value());
      CHECK(back.send.sfid == l.value().sfid);
      const Optional<MessageLengths> len = message_lengths(g, back);
      CHECK(len.has_value() && len.value().mlen == uint32_t(l.value().header + l.value().address_registers + l.value().data_registers) &&
            len.value().rlen == l.value().response);
      const Optional<DataPortMessage> parsed = parse_data_port_descriptor(g, back.send.sfid, back.send.desc);
      CHECK(parsed.has_value() && parsed.value() == s.message);
      // Response present against the length.
      DataPortSend bad = s;
      bad.response = l.value().response ? null_operand(Type::UW) : grf_dst(40, 0, Type::UD);
      CHECK(!build_data_port_send(dev, bad).has_value());
      // Split send of the data block (Gen9 and later, messages with data).
      DataPortSend sp = s;
      sp.payload.src1 = grf(60, 0, Type::UD);
      const Optional<Instruction> split = build_data_port_send(dev, sp);
      CHECK(split.has_value() == (g >= Generation::Gen9 && l.value().data_registers != 0));
      if (split.has_value()) {
        CHECK(encode(dev, split.value(), w) == EncodeStatus::Ok);
        CHECK(decode(dev, w, back) == DecodeStatus::Ok && back == split.value());
        const Optional<MessageLengths> sl = message_lengths(g, back);
        CHECK(sl.has_value() && sl.value().mlen == uint32_t(l.value().header + l.value().address_registers) &&
              sl.value().ex_mlen == l.value().data_registers);
      }
    }
    // Vector messages: the execution size is the message's channel count.
    DataPortSend v;
    v.message = sample(g, Op::DwordScatteredRead);
    v.message.channels = 16;
    v.payload.src0 = grf(10, 0, Type::UD);
    v.response = grf_dst(40, 0, Type::UD);
    v.exec_size = 8;
    CHECK(!build_data_port_send(dev, v).has_value());
    v.exec_size = 16;
    CHECK(build_data_port_send(dev, v).has_value());
  }
}

}  // namespace

int main() {
  test_routes();
  test_controls();
  test_scratch();
  test_refusals();
  test_random();
  test_header_code();
  test_sends();
  if (g_failed) {
    printf("IntelEuDataPortTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuDataPortTest: all passed\n");
  return 0;
}
