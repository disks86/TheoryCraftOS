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

// Host test of the load/store controller messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.5 and the Opcodes companion; checklist
// item G8):
//   - opcode classes, atomic operand counts, vector, data and address sizes, the cache-control tables of Gen12.5 and Xe2;
//   - message, response and extended lengths of loads, stores, channel-mask messages, atomics, transposed blocks and typed messages;
//   - the descriptor bits (a hand-computed value per generation), every refusal, random descriptors through the parser;
//   - fences with Wa_14012437816, 2D blocks, the extended descriptors with their offset limits, the scratch surface code;
//   - LSC SENDs encoded and decoded on Gen12.5, Xe2 and Xe3;
//   - the Xe3P 64-bit descriptors: stateless and stateful placement, index scale, typed, 2D block, fence, random values and bit flips.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const Generation kLsc[] = {Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

struct Rng {
  uint64_t s;
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return static_cast<uint32_t>(s >> 11);
  }
  uint32_t below(uint32_t n) { return n ? next() % n : 0; }
  uint64_t next64() { return (uint64_t(next()) << 32) ^ next(); }
};

void test_properties() {
  for (Generation g : kAll) {
    CHECK(lsc_op_class(g, e::kLscOpLoad).has_value() == has_lsc(g));
    CHECK(lsc_op_class(g, 0x28).has_value() == (g >= Generation::Xe2));
  }
  const Generation g = Generation::Gen12_5;
  CHECK(lsc_op_class(g, 0).value() == LscOpClass::Load && lsc_op_class(g, 4).value() == LscOpClass::Store);
  CHECK(lsc_op_class(g, 2).value() == LscOpClass::LoadCmask && lsc_op_class(g, 0x32).value() == LscOpClass::StoreCmask);
  CHECK(lsc_op_class(g, 3).value() == LscOpClass::Block2dLoad && lsc_op_class(g, 7).value() == LscOpClass::Block2dStore);
  CHECK(lsc_op_class(g, 8).value() == LscOpClass::Atomic && lsc_op_class(g, 26).value() == LscOpClass::Atomic);
  CHECK(lsc_op_class(g, 31).value() == LscOpClass::Fence && lsc_op_class(g, 0x1B).value() == LscOpClass::LoadStatus);
  CHECK(lsc_op_class(g, 0x1E).value() == LscOpClass::StateInfo && lsc_op_class(g, 0x01).value() == LscOpClass::Other);
  CHECK(!lsc_op_class(g, 0x21).has_value() && !lsc_op_class(g, 0x3F).has_value() && !lsc_op_class(g, 0x28).has_value());
  CHECK(lsc_atomic_operands(8).value() == 0 && lsc_atomic_operands(10).value() == 0 && lsc_atomic_operands(18).value() == 2 &&
        lsc_atomic_operands(23).value() == 2 && lsc_atomic_operands(12).value() == 1 && !lsc_atomic_operands(4).has_value());
  const uint32_t sizes[] = {1, 2, 3, 4, 8, 16, 32, 64};
  for (uint32_t i = 0; i < 8; ++i) CHECK(lsc_vector_code(sizes[i]).value() == i && lsc_vector_elements(static_cast<uint8_t>(i)) == sizes[i]);
  CHECK(!lsc_vector_code(5).has_value() && !lsc_vector_code(0).has_value() && lsc_vector_elements(8) == 0);
  CHECK(lsc_data_lane_bytes(e::kLscDataSizeD8) == 1 && lsc_data_lane_bytes(e::kLscDataSizeD16) == 2 && lsc_data_lane_bytes(e::kLscDataSizeD8u32) == 4 &&
        lsc_data_lane_bytes(e::kLscDataSizeD64) == 8 && lsc_data_lane_bytes(7) == 0);
  CHECK(lsc_address_bytes(1) == 2 && lsc_address_bytes(2) == 4 && lsc_address_bytes(3) == 8 && lsc_address_bytes(0) == 0);
  // Cache tables.
  for (uint8_t c = 0; c < 16; ++c) {
    CHECK(lsc_cache_valid(Generation::Gen12_5, false, c) == (c <= 7));
    CHECK(lsc_cache_valid(Generation::Xe2, true, c) == ((c & 1) == 0 && c <= 14));
    CHECK(lsc_cache_valid(Generation::Xe2, false, c) == (((c & 1) == 0 && c <= 14) || c == 5 || c == 9));
    CHECK(!lsc_cache_valid(Generation::Gen12, false, c));
  }
}

LscMessage load(uint8_t channels) {
  LscMessage m;
  m.channels = channels;
  return m;
}

void test_lengths() {
  // Gen12.5, 32-byte registers: SIMD16 A32 D32 load: 2 address registers, 2 data registers.
  LscMessage m = load(16);
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 2, 0}));
  m.addr_size = e::kLscAddrSizeA64;
  m.elements = 4;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{4, 8, 0}));
  // Xe2, 64-byte registers.
  CHECK(lsc_lengths(Generation::Xe2, m).value() == (LscLengths{2, 4, 0}));
  m.channels = 32;
  CHECK(lsc_lengths(Generation::Xe2, m).value() == (LscLengths{4, 8, 0}));
  // Stores: no response, the data in the second block.
  m = load(16);
  m.opcode = e::kLscOpStore;
  m.elements = 3;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 0, 6}));
  // Channel masks count their bits; D16U32 uses 32-bit lanes, D16 16-bit ones.
  m.opcode = e::kLscOpLoadCmask;
  m.elements = 1;
  m.cmask = 0xB;
  m.data_size = e::kLscDataSizeD16u32;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 6, 0}));
  m.data_size = e::kLscDataSizeD16;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 3, 0}));
  // Atomics: the old value back, operand vectors in the second block.
  m = load(16);
  m.opcode = e::kLscOpAtomicCmpxchg;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 2, 4}));
  m.opcode = e::kLscOpAtomicInc;
  m.atomic_returns = false;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 0, 0}));
  m.data_size = e::kLscDataSizeD64;
  m.opcode = e::kLscOpAtomicAdd;
  m.atomic_returns = true;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{2, 4, 4}));
  // Transposed block: one address, V64 of dwords is 8 registers (4 on Xe2).
  m = load(1);
  m.transpose = true;
  m.elements = 64;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{1, 8, 0}));
  CHECK(lsc_lengths(Generation::Xe2, m).value() == (LscLengths{1, 4, 0}));
  m.data_size = e::kLscDataSizeD64;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{1, 16, 0}));
  // Typed: U, V, R, LOD.
  m = load(16);
  m.sfid = e::kSfidTgm;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value().mlen == 8);
  CHECK(lsc_lengths(Generation::Xe2, m).value().mlen == 4);
  // Load status and state information.
  m = load(16);
  m.opcode = 0x1B;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value().rlen == 1);
  m.opcode = 0x1E;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value().rlen == 2 && lsc_lengths(Generation::Xe2, m).value().rlen == 1);
  // Beyond the fields.
  m = load(32);
  m.addr_size = e::kLscAddrSizeA64;
  m.elements = 4;
  CHECK(lsc_lengths(Generation::Gen12_5, m).value() == (LscLengths{8, 16, 0}));   // the largest that fits
  m.elements = 8;
  CHECK(!lsc_lengths(Generation::Gen12_5, m).has_value());                         // 32 response registers
}

void test_descriptor_bits() {
  LscMessage m = load(16);
  m.cache = e::kLscCacheLoadL1ucL3c;
  CHECK(lsc_descriptor_value(Generation::Gen12_5, m).value() == 0x04240500u);
  // Xe2: cache in 19:16, one register each.
  m.cache = e::kXe2LscCacheLoadL1ucL3c;
  CHECK(lsc_descriptor_value(Generation::Xe2, m).value() == (0x500u | 4u << 16 | 1u << 20 | 1u << 25));
  // Channel mask in 15:12, BTI surface type in 30:29, transpose bit 15.
  m = load(16);
  m.opcode = e::kLscOpStoreCmask;
  m.cmask = 0x7;
  m.surface_type = e::kLscAddrSurftypeBti;
  const uint32_t v = lsc_descriptor_value(Generation::Gen12_5, m).value();
  CHECK((v & 0x3F) == 6 && ((v >> 12) & 0xF) == 7 && ((v >> 29) & 3) == 3 && ((v >> 20) & 0x1F) == 0 && ((v >> 25) & 0xF) == 2);
  m = load(1);
  m.transpose = true;
  m.elements = 8;
  const uint32_t t = lsc_descriptor_value(Generation::Xe2, m).value();
  CHECK(((t >> 15) & 1) == 1 && ((t >> 12) & 7) == 4);
  // The Descriptor form re-makes the same value.
  CHECK(make_descriptor(Generation::Xe2, lsc_descriptor(Generation::Xe2, m).value()).value() == t);

  // Refusals.
  for (Generation g : kAll) {
    if (!has_lsc(g)) CHECK(!lsc_descriptor(g, load(16)).has_value());
  }
  const Generation g = Generation::Gen12_5;
  LscMessage bad = load(16);
  bad.sfid = e::kSfidUrb;
  CHECK(!lsc_descriptor(g, bad).has_value() && lsc_descriptor(Generation::Xe2, bad).has_value());
  bad.sfid = e::kSfidSampler;
  CHECK(!lsc_descriptor(Generation::Xe2, bad).has_value());
  bad = load(16);
  bad.transpose = true;   // more than one channel
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(1);
  bad.opcode = e::kLscOpLoadCmask;
  bad.cmask = 1;
  bad.transpose = true;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.cmask = 3;   // mask on a non-CMASK opcode
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.opcode = e::kLscOpLoadCmask;   // CMASK without a mask
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad.cmask = 0x10;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.opcode = e::kLscOpAtomicAdd;
  bad.elements = 2;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.elements = 5;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.cache = 8;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad.cache = 3;   // odd: not on Xe2
  CHECK(lsc_descriptor(g, bad).has_value() && !lsc_descriptor(Generation::Xe2, bad).has_value());
  bad = load(16);
  bad.sfid = e::kSfidSlm;
  bad.surface_type = e::kLscAddrSurftypeBti;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad.surface_type = e::kLscAddrSurftypeFlat;
  bad.addr_size = e::kLscAddrSizeA64;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.sfid = e::kSfidTgm;
  CHECK(!lsc_descriptor(g, bad).has_value());   // typed needs a surface
  bad.surface_type = e::kLscAddrSurftypeBss;
  CHECK(lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.opcode = e::kLscOpFence;   // its own builder
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad.opcode = 0x01;             // no payload rule
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(12);
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad = load(16);
  bad.data_size = 7;
  CHECK(!lsc_descriptor(g, bad).has_value());
  bad.data_size = 2;
  bad.addr_size = 0;
  CHECK(!lsc_descriptor(g, bad).has_value());
}

void test_random_descriptors() {
  Rng rng{0x15C};
  uint32_t accepted = 0;
  for (uint32_t i = 0; i < 200000; ++i) {
    const Generation g = kLsc[rng.below(4)];
    LscMessage m;
    const uint8_t sfids[] = {e::kSfidUgm, e::kSfidTgm, e::kSfidSlm, e::kSfidUrb, e::kSfidSampler};
    m.sfid = sfids[rng.below(5)];
    m.opcode = static_cast<uint8_t>(rng.below(64));
    m.addr_size = static_cast<uint8_t>(rng.below(4));
    m.data_size = static_cast<uint8_t>(rng.below(8));
    const uint32_t sizes[] = {1, 2, 3, 4, 8, 16, 32, 64};
    m.elements = rng.below(8) == 0 ? rng.below(70) : sizes[rng.below(rng.below(2) ? 2 : 8)];
    m.cmask = static_cast<uint8_t>(rng.below(2) ? 0 : rng.below(18));
    m.transpose = rng.below(4) == 0;
    m.cache = static_cast<uint8_t>(rng.below(16));
    m.surface_type = static_cast<uint8_t>(rng.below(4));
    m.channels = static_cast<uint8_t>(1u << rng.below(6));
    m.atomic_returns = rng.below(2);
    const Optional<uint32_t> v = lsc_descriptor_value(g, m);
    if (!v.has_value()) continue;
    ++accepted;
    const LscDescriptorFields f = parse_lsc_descriptor(g, v.value());
    const LscLengths l = lsc_lengths(g, m).value();
    CHECK(f.opcode == m.opcode && f.addr_size == m.addr_size && f.data_size == m.data_size && f.cache == m.cache &&
          f.surface_type == m.surface_type && f.mlen == l.mlen && f.rlen == l.rlen && f.transpose == m.transpose);
    const LscOpClass c = lsc_op_class(g, m.opcode).value();
    if (c == LscOpClass::LoadCmask || c == LscOpClass::StoreCmask) CHECK(f.cmask == m.cmask);
    else CHECK(lsc_vector_elements(f.vector_code) == m.elements);
    CHECK(make_descriptor(g, lsc_descriptor(g, m).value()).value() == v.value());
  }
  CHECK(accepted > 500);
}

void test_fences_and_blocks() {
  LscFence f;
  f.scope = e::kLscFenceGpu;
  f.flush = e::kLscFlushTypeNone;
  CHECK(lsc_fence_flush(f) == 0);
  f.wa_14012437816 = true;
  CHECK(lsc_fence_flush(f) == 6);
  f.scope = e::kLscFenceLocal;
  CHECK(lsc_fence_flush(f) == 0);
  f.scope = e::kLscFenceTile;
  f.flush = e::kLscFlushTypeEvict;
  CHECK(lsc_fence_flush(f) == 1);
  f.flush = e::kLscFlushTypeNone;
  f.route_to_lsc = true;
  const uint32_t v = make_descriptor(Generation::Gen12_5, lsc_fence_descriptor(Generation::Gen12_5, f).value()).value();
  CHECK(v == (31u | 2u << 9 | 6u << 12 | 1u << 18 | 1u << 20 | 1u << 25));
  for (Generation g : kAll) CHECK(lsc_fence_descriptor(g, LscFence{}).has_value() == has_lsc(g));
  LscFence u;
  u.sfid = e::kSfidUrb;
  CHECK(!lsc_fence_descriptor(Generation::Gen12_5, u).has_value() && lsc_fence_descriptor(Generation::Xe2, u).has_value());
  u.sfid = e::kSfidSlm;
  u.scope = 7;
  CHECK(!lsc_fence_descriptor(Generation::Xe2, u).has_value());
  u.scope = 0;
  u.flush = 7;
  CHECK(!lsc_fence_descriptor(Generation::Xe2, u).has_value());

  LscBlock2d b;
  b.vnni = true;
  b.transpose = true;
  b.data_size = e::kLscDataSizeD16;
  b.cache = 4;
  b.mlen = 1;
  b.rlen = 8;
  const uint32_t bv = make_descriptor(Generation::Xe2, lsc_block2d_descriptor(Generation::Xe2, b).value()).value();
  CHECK(bv == (3u | 1u << 7 | 1u << 9 | 1u << 15 | 4u << 16 | 8u << 20 | 1u << 25));
  b.store = true;
  CHECK(!lsc_block2d_descriptor(Generation::Xe2, b).has_value());   // VNNI on a store; and a store with a response
  b.vnni = false;
  CHECK(!lsc_block2d_descriptor(Generation::Xe2, b).has_value());
  b.rlen = 0;
  b.mlen = 5;
  CHECK(lsc_block2d_descriptor(Generation::Xe2, b).has_value() && !lsc_block2d_descriptor(Generation::Gen12, b).has_value());
  b.cache = 5;   // odd store code on Xe2
  CHECK(!lsc_block2d_descriptor(Generation::Xe2, b).has_value());
}

void test_ex_descriptors() {
  CHECK(lsc_ex_flat(Generation::Gen12_5, 0).value() == 0 && !lsc_ex_flat(Generation::Gen12_5, 4).has_value());
  CHECK(lsc_ex_flat(Generation::Xe2, -4).value() == 0xFFFFC000u);
  CHECK(lsc_ex_flat(Generation::Xe2, 0x7FFFC).value() == (0x7FFFCu << 12));
  CHECK(!lsc_ex_flat(Generation::Xe2, 0x80000).has_value() && lsc_ex_flat(Generation::Xe2, -0x80000).has_value() &&
        !lsc_ex_flat(Generation::Xe2, -0x80004).has_value() && !lsc_ex_flat(Generation::Xe2, 2).has_value());
  CHECK(!lsc_ex_flat(Generation::Gen12, 0).has_value());
  CHECK(lsc_ex_bti(Generation::Gen12_5, 0x45, 0).value() == 0x45000000u && !lsc_ex_bti(Generation::Gen12_5, 1, 8).has_value());
  CHECK(lsc_ex_bti(Generation::Xe2, 0x45, -2048).value() == (0x45000000u | 0x800u << 12));
  CHECK(!lsc_ex_bti(Generation::Xe2, 0, 2048).has_value());
  const uint32_t ss = lsc_ss_base_offset_bits(Generation::Xe2, 0x1234).value();
  CHECK(ss == ((0x123u << 19) | (0x4u << 12)));
  CHECK(lsc_ss_base_offset_bits(Generation::Xe2, -4).value() == ((0x1FFFu << 19) | (0xCu << 12)));
  CHECK(!lsc_ss_base_offset_bits(Generation::Xe2, 0x10000).has_value() && !lsc_ss_base_offset_bits(Generation::Gen12_5, 4).has_value());
  CHECK(lsc_ex_block2d(Generation::Gen12_5, -1, 5).value() == ((0x3FFu << 12) | (5u << 22)));
  CHECK(!lsc_ex_block2d(Generation::Gen12_5, 512, 0).has_value() && lsc_ex_block2d(Generation::Gen12_5, -512, 511).has_value());
}

void test_sends_and_code() {
  // A UGM store on Gen12.5 and Xe2: addresses in source 0, data in source 1, BTI extended descriptor.
  for (Generation g : kLsc) {
    const DeviceTraits d = default_device_traits(g);
    LscMessage m = load(16);
    m.opcode = e::kLscOpStore;
    m.surface_type = e::kLscAddrSurftypeBti;
    m.elements = 2;
    const Optional<Descriptor> desc = lsc_descriptor(g, m);
    const LscLengths l = lsc_lengths(g, m).value();
    CHECK(desc.has_value());
    if (!desc.has_value()) continue;
    SendRequest r;
    r.sfid = static_cast<uint8_t>(e::kSfidUgm);
    r.desc = desc.value();
    r.ex_function_bits = lsc_ex_bti(g, 9, 0).value();
    r.payload.src0 = grf(10, 0, Type::UD);
    r.payload.src1 = grf(20, 0, Type::UD);
    r.payload.ex_mlen = l.ex_mlen;
    r.exec_size = 16;
    const Optional<Instruction> s = build_send(d, r);
    CHECK(s.has_value());
    if (!s.has_value()) continue;
    Word128 w;
    CHECK(encode(d, s.value(), w) == EncodeStatus::Ok);
    Instruction back;
    CHECK(decode(d, w, back) == DecodeStatus::Ok && back == s.value());
    const LscDescriptorFields f = parse_lsc_descriptor(g, back.send.desc);
    CHECK(f.opcode == e::kLscOpStore && f.surface_type == 3 && f.mlen == l.mlen && (back.send.ex_desc >> 24) == 9);
  }
  // Scratch surface: AND a0.2 with the r0.5 mask, a shift by 4 on Xe2 and later or with the extended offset.
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const Optional<InstructionSequence> s = lsc_scratch_surface_code(d, false);
    CHECK(s.has_value() == has_lsc(g));
    if (!s.has_value()) continue;
    const InstructionSequence& q = s.value();
    CHECK(q.items[0].op == Mnemonic::And && q.items[0].dst.file == RegFile::Arf && q.items[0].dst.subnr == 8 &&
          q.items[0].src[0].subnr == 20 && q.items[0].src[1].imm == 0xFFFFFC00u);
    CHECK(q.count == (g >= Generation::Xe2 ? 2u : 1u));
    const Optional<InstructionSequence> x = lsc_scratch_surface_code(d, true);
    CHECK(x.has_value() && x.value().count == 2 && x.value().items[1].op == Mnemonic::Shr && x.value().items[1].src[1].imm == 4);
  }
}

void test_descriptor64() {
  for (Generation g : kAll) CHECK(lsc_descriptor64(g, e::kSfidUgm, LscDescriptor64{}).has_value() == (g == Generation::Xe3P));
  const Generation g = Generation::Xe3P;
  // Stateless (UGM A64): 22-bit offset at 43:22.
  LscDescriptor64 d;
  d.opcode = e::kLscOpLoad;
  d.elements = 4;
  d.data_size = e::kLscDataSizeD32;
  d.addr_type_size = e::kLscAddrTypeSizeFlatA64A64Index;
  d.cache = 2;
  d.global_offset = -8;
  d.index_scale = 1;
  uint64_t v = lsc_descriptor64(g, e::kSfidUgm, d).value();
  CHECK((v & 0x3F) == 0 && ((v >> 7) & 7) == 3 && ((v >> 11) & 7) == 2 && ((v >> 14) & 3) == 2 && ((v >> 16) & 0xF) == 2 &&
        ((v >> 22) & 0x3FFFFF) == 0x3FFFF8 && ((v >> 44) & 3) == 1);
  CHECK(parse_lsc_descriptor64(e::kSfidUgm, v).value() == d);
  // Stateful (UGM A32 index): surface index at 26:22, 17-bit offset at 43:27.
  d.addr_type_size = e::kLscAddrTypeSizeStatefulA32Index;
  d.surface_index = 21;
  d.global_offset = 0xFFFF;
  v = lsc_descriptor64(g, e::kSfidUgm, d).value();
  CHECK(((v >> 22) & 0x1F) == 21 && ((v >> 27) & 0x1FFFF) == 0xFFFF);
  CHECK(parse_lsc_descriptor64(e::kSfidUgm, v).value() == d);
  d.global_offset = 0x10000;
  CHECK(!lsc_descriptor64(g, e::kSfidUgm, d).has_value());
  // A surface index on a stateless message, SLM with another address type, TGM through this builder.
  d.global_offset = 0;
  d.addr_type_size = e::kLscAddrTypeSizeFlatA64A64Index;
  CHECK(!lsc_descriptor64(g, e::kSfidUgm, d).has_value());
  d.surface_index = 0;
  CHECK(!lsc_descriptor64(g, e::kSfidSlm, d).has_value());
  d.addr_type_size = 0;
  CHECK(lsc_descriptor64(g, e::kSfidSlm, d).has_value() && !lsc_descriptor64(g, e::kSfidTgm, d).has_value());
  CHECK(lsc_descriptor64(g, e::kSfidUrb, d).has_value());
  d.addr_type_size = 2;
  CHECK(!lsc_descriptor64(g, e::kSfidUrb, d).has_value());
  // Index scale refused when data size x vector size exceeds 32 bytes.
  d.addr_type_size = 0;
  d.elements = 8;
  d.data_size = e::kLscDataSizeD64;
  CHECK(!lsc_descriptor64(g, e::kSfidSlm, d).has_value());
  d.index_scale = 0;
  CHECK(lsc_descriptor64(g, e::kSfidSlm, d).has_value());
  // CMASK form: mask in 10:7.
  LscDescriptor64 c;
  c.opcode = e::kLscOpStoreCmask;
  c.cmask = 0x9;
  c.addr_type_size = e::kLscAddrTypeSizeFlatA64A64Index;
  v = lsc_descriptor64(g, e::kSfidUgm, c).value();
  CHECK(((v >> 7) & 0xF) == 9 && parse_lsc_descriptor64(e::kSfidUgm, v).value() == c);
  c.transpose = true;
  CHECK(!lsc_descriptor64(g, e::kSfidUgm, c).has_value());

  // Typed.
  LscTyped64 t;
  t.opcode = e::kLscOpLoadCmask;
  t.cmask = 0x3;
  t.data_size_or_hint = 3;
  t.half_address = true;
  t.half_return = true;
  t.cache = 6;
  t.surface_index = 30;
  t.offset_r = -8;
  t.offset_v = 7;
  t.offset_u = -1;
  v = lsc_typed_descriptor64(g, t).value();
  CHECK(((v >> 11) & 7) == 3 && ((v >> 14) & 3) == 3 && ((v >> 22) & 0x1F) == 30 && ((v >> 30) & 0xF) == 8 && ((v >> 34) & 0xF) == 7 &&
        ((v >> 38) & 0xF) == 0xF);
  CHECK(parse_lsc_typed_descriptor64(v).value() == t);
  t.data_size_or_hint = 7;
  CHECK(!lsc_typed_descriptor64(g, t).has_value());
  t.data_size_or_hint = 0;
  t.opcode = e::kLscOpLoad;
  CHECK(!lsc_typed_descriptor64(g, t).has_value());
  t.opcode = e::kLscOpAtomicAdd;
  t.cmask = 0;
  t.data_size_or_hint = e::kLscDataSizeD32;
  CHECK(lsc_typed_descriptor64(g, t).has_value());

  // 2D block.
  LscBlock2d64 b;
  b.vnni = true;
  b.data_size = e::kLscDataSizeD8;
  b.cache = 8;
  b.x_offset = -2048;
  b.y_offset = 2047;
  v = lsc_block2d_descriptor64(g, e::kSfidUgm, b).value();
  CHECK((v & 0x3F) == 3 && ((v >> 9) & 1) && ((v >> 14) & 3) == 2 && ((v >> 22) & 0xFFF) == 0x800 && ((v >> 34) & 0xFFF) == 0x7FF);
  CHECK(parse_lsc_block2d_descriptor64(e::kSfidUgm, v).value() == b);
  CHECK(((lsc_block2d_descriptor64(g, e::kSfidTgm, b).value() >> 14) & 3) == 3);
  CHECK(!lsc_block2d_descriptor64(g, e::kSfidSlm, b).has_value());
  b.x_offset = 2048;
  CHECK(!lsc_block2d_descriptor64(g, e::kSfidUgm, b).has_value());

  // Fence.
  LscFence f;
  f.scope = e::kLscFenceSystemRelease;
  f.flush = e::kLscFlushTypeClean;
  CHECK(lsc_fence_descriptor64(g, f).value() == (31u | 4u << 8 | 5u << 11));
  f.flush = 0;
  f.wa_14012437816 = true;
  CHECK(lsc_fence_descriptor64(g, f).value() == (31u | 6u << 8 | 5u << 11));
  CHECK(!lsc_fence_descriptor64(Generation::Xe3, f).has_value());

  // Random values and single-bit flips: whatever parses re-encodes to the same bits.
  Rng rng{0x64};
  uint32_t parsed = 0;
  const uint8_t sfids[] = {e::kSfidUgm, e::kSfidSlm, e::kSfidUrb, e::kSfidTgm};
  for (uint32_t i = 0; i < 30000; ++i) {
    const uint8_t sfid = sfids[rng.below(4)];
    uint64_t raw = rng.next64() & ((uint64_t(1) << 46) - 1);
    raw &= ~(uint64_t(3) << 20);
    if (rng.below(2)) {
      raw &= ~uint64_t(0x3F);
      raw |= rng.below(27);
    }
    const uint64_t candidates[3] = {raw, raw ^ (uint64_t(1) << rng.below(64)), raw & 0x00000000000FFFFFull};
    for (uint64_t x : candidates) {
      const Optional<LscDescriptor64> p = parse_lsc_descriptor64(sfid, x);
      if (p.has_value()) {
        ++parsed;
        CHECK(lsc_descriptor64(g, sfid, p.value()).value() == x);
      }
      const Optional<LscTyped64> tp = parse_lsc_typed_descriptor64(x);
      if (tp.has_value()) CHECK(lsc_typed_descriptor64(g, tp.value()).value() == x);
      const Optional<LscBlock2d64> bp = parse_lsc_block2d_descriptor64(sfid, x);
      if (bp.has_value()) CHECK(lsc_block2d_descriptor64(g, sfid, bp.value()).value() == x);
    }
  }
  CHECK(parsed > 100);
}

}  // namespace

int main() {
  test_properties();
  test_lengths();
  test_descriptor_bits();
  test_random_descriptors();
  test_fences_and_blocks();
  test_ex_descriptors();
  test_sends_and_code();
  test_descriptor64();
  if (g_failed) {
    printf("IntelEuLscTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuLscTest: all passed\n");
  return 0;
}
