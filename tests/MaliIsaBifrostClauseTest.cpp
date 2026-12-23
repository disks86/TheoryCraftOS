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

// Host test of the Bifrost clause layer (MaliIsaBifrostClause.*, MaliIsaBifrostTexture.*) against docs/Hardware/Arm/MaliShaderIsa.md sections 8.2
// to 8.6 and 8.8:
//
//   - the header bit positions, reserved bits and widths;
//   - the register block: every mode of the table built from reads and writes and read back, the 63 - x trick, the first-tuple bit moves and the
//     reg2 = reg3 rule, every refusal, and four million random 35-bit blocks decoded and encoded again;
//   - the FAU index, all 256 values;
//   - clauses of 1 to 8 tuples with every constant count: the quadword count of the table, the tags and positions written, a round trip, every single
//     bit flip of every word (refused, or read as a clause that packs back to the flipped words), every truncation;
//   - the constant procedure: random constants with PC-relative ones, the modes and values read back through the renumbered references;
//   - the texture operation descriptor, the dual descriptor, the texel offset and pixel index words.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostClause.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

using namespace hardware::mali_isa;
using namespace hardware::mali_isa::bifrost;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x9E3779B97F4A7C15ULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

// ---- header

void test_header() {
  ClauseHeader h;
  h.flush_to_zero = 2;
  h.suppress_inf = true;
  h.float_exceptions = 3;
  h.flow_control = flow::kReconverge;
  h.terminate_discarded_threads = true;
  h.staging_barrier = true;
  h.staging_register = 0x2A;
  h.dependency_wait = 0xC1;
  h.dependency_slot = 5;
  h.message_type = message::kBlend;
  h.next_message_type = message::kTile;
  const Optional<uint64_t> bits = pack_header(h);
  CHECK(bits.has_value());
  const uint64_t v = bits.value_or(0);
  // Section 8.2 positions.
  CHECK(((v >> 5) & 3) == 2 && ((v >> 7) & 1) == 1 && ((v >> 8) & 1) == 0 && ((v >> 9) & 3) == 3 && ((v >> 11) & 7) == 2);
  CHECK(((v >> 15) & 1) == 1 && ((v >> 16) & 1) == 0 && ((v >> 17) & 1) == 1 && ((v >> 18) & 63) == 0x2A && ((v >> 24) & 0xFF) == 0xC1);
  CHECK(((v >> 32) & 7) == 5 && ((v >> 35) & 31) == 9 && ((v >> 40) & 31) == 10 && (v >> 45) == 0 && (v & 0x1F) == 0 && ((v >> 14) & 1) == 0);
  CHECK(unpack_header(v).has_value() && unpack_header(v).value() == h);
  // Zero bits 4:0, 14 and above 44.
  for (uint32_t b : {0u, 3u, 4u, 14u, 45u, 63u}) CHECK(!unpack_header(v | uint64_t{1} << b).has_value());
  // Widths.
  ClauseHeader wide = h;
  wide.staging_register = 64;
  CHECK(!pack_header(wide).has_value());
  wide = h;
  wide.message_type = 32;
  CHECK(!pack_header(wide).has_value());
  wide = h;
  wide.flow_control = 8;
  CHECK(!pack_header(wide).has_value());
  // Random headers.
  for (uint32_t i = 0; i < 20000; ++i) {
    const uint64_t r = next_random() & ((uint64_t{1} << 45) - 1) & ~uint64_t{0x1F} & ~(uint64_t{1} << 14);
    const Optional<ClauseHeader> back = unpack_header(r);
    CHECK(back.has_value() && pack_header(back.value()).value_or(~0ull) == r);
  }
}

// ---- register block

RegisterWrite w(uint8_t reg, Part part = Part::Full) { return RegisterWrite{reg, part}; }

void test_block_modes() {
  // Every combination of reads and writes the encoder accepts reads back the same, and the mode used is the table's.
  const uint8_t regs[] = {0, 1, 5, 31, 32, 33, 47, 62, 63};
  const Part parts[] = {Part::Full, Part::Low, Part::High};
  uint32_t encoded = 0, refused = 0;
  for (int first = 0; first < 2; ++first) {
    for (uint32_t reads = 0; reads < 8; ++reads) {
      for (uint32_t writes = 0; writes < 4; ++writes) {
        for (uint32_t trial = 0; trial < 300; ++trial) {
          RegisterBlock b;
          b.fau_idx = static_cast<uint8_t>(next_random());
          if (reads & 1) b.read[0] = regs[next_random() % 9];
          if (reads & 2) b.read[1] = regs[next_random() % 9];
          if (reads & 4) b.read[2] = regs[next_random() % 9];
          if (writes & 1) b.fma = w(regs[next_random() % 9], parts[next_random() % 3]);
          if (writes & 2) b.add = w(regs[next_random() % 9], parts[next_random() % 3]);
          uint64_t bits = 0;
          const BlockError e = encode_block(b, first != 0, &bits);
          if (e != BlockError::None) {
            ++refused;
            // Each refusal has its cause.
            const bool port_bad = b.read[1] != kNoRegister &&
                                  (b.read[0] == kNoRegister || b.read[0] > b.read[1] || (b.read[0] == b.read[1] && b.read[0] >= 32));
            const bool both = b.fma.used() && b.add.used();
            switch (e) {
              case BlockError::PortOrder: CHECK(port_bad); break;
              case BlockError::ReadAndTwoWrites: CHECK(both && b.read[2] != kNoRegister); break;
              case BlockError::FirstTupleWrites: CHECK(first && both); break;
              case BlockError::SameRegister: CHECK(!first); break;
              default: CHECK(false); break;
            }
            continue;
          }
          ++encoded;
          CHECK((bits >> kBlockBits) == 0);
          RegisterBlock back;
          CHECK(decode_block(bits, first != 0, &back) == BlockError::None);
          CHECK(back == b);
          // The first tuple keeps reg2 = reg3 unless it uses both slots.
          const RawBlock raw = unpack_raw_block(bits);
          const bool uses2 = b.read[2] != kNoRegister || (b.fma.used() && b.add.used());
          const bool uses3 = b.fma.used() || b.add.used();
          if (first && uses2 != uses3) CHECK(raw.reg2 == raw.reg3);
          if (first && !uses2 && !uses3) CHECK(raw.reg2 == raw.reg3);
        }
      }
    }
  }
  CHECK(encoded > 8000 && refused > 1000);
  printf("register blocks: %u encoded, %u refused\n", encoded, refused);
}

void test_block_details() {
  // Two reads >= 32 use the 63 - x trick: r40, r50 store reg0 = 23, reg1 = 13.
  RegisterBlock b;
  b.read[0] = 40;
  b.read[1] = 50;
  uint64_t bits = 0;
  CHECK(encode_block(b, false, &bits) == BlockError::None);
  RawBlock raw = unpack_raw_block(bits);
  CHECK(raw.reg0 == 23 && raw.reg1 == 13 && raw.ctrl == 11);   // idle: mode 27 = 11 + 16 with reg2 == reg3
  CHECK(raw.reg2 == raw.reg3);
  // One read r37: ctrl 0, the control value in reg1 bits 5:2, bit 0 the top bit of the register.
  b = RegisterBlock{};
  b.read[0] = 37;
  CHECK(encode_block(b, false, &bits) == BlockError::None);
  raw = unpack_raw_block(bits);
  CHECK(raw.ctrl == 0 && raw.reg0 == 5 && (raw.reg1 & 1) == 1 && (raw.reg1 & 2) == 0 && (raw.reg1 >> 2) == 11);
  // No read: reg1 bit 1 set.
  b = RegisterBlock{};
  CHECK(encode_block(b, false, &bits) == BlockError::None);
  raw = unpack_raw_block(bits);
  CHECK(raw.ctrl == 0 && (raw.reg1 & 2) == 2);
  // First tuple, one FMA write: mode 17 stored as 9 (bit 4 moved to bit 3), reg2 = reg3.
  b = RegisterBlock{};
  b.fma = w(12);
  CHECK(encode_block(b, true, &bits) == BlockError::None);
  raw = unpack_raw_block(bits);
  CHECK((raw.reg1 >> 2) == 9 && raw.reg2 == 12 && raw.reg3 == 12);
  // The same block in another tuple: mode 17 = 1 + 16 with reg2 == reg3.
  CHECK(encode_block(b, false, &bits) == BlockError::None);
  raw = unpack_raw_block(bits);
  CHECK((raw.reg1 >> 2) == 1 && raw.reg2 == 12 && raw.reg3 == 12);
  // Mode 24/26: low and high halves of one register.
  b = RegisterBlock{};
  b.fma = w(7, Part::Low);
  b.add = w(7, Part::High);
  CHECK(encode_block(b, false, &bits) == BlockError::None);
  raw = unpack_raw_block(bits);
  CHECK((raw.reg1 >> 2) == 8 && raw.reg2 == 7 && raw.reg3 == 7);
  b.fma = w(7, Part::High);
  b.add = w(7, Part::Low);
  CHECK(encode_block(b, false, &bits) == BlockError::None);
  CHECK((unpack_raw_block(bits).reg1 >> 2) == 10);
  b.add = w(7, Part::Full);
  CHECK(encode_block(b, false, &bits) == BlockError::SameRegister);
  // A port 2 read of the register slot 3 writes reads as another mode outside the first tuple.
  b = RegisterBlock{};
  b.read[2] = 9;
  b.add = w(9);
  CHECK(encode_block(b, false, &bits) == BlockError::SameRegister);
  CHECK(encode_block(b, true, &bits) == BlockError::None);
  // Refusals.
  b = RegisterBlock{};
  b.read[1] = 3;
  CHECK(encode_block(b, false, &bits) == BlockError::PortOrder);
  b.read[0] = 4;
  CHECK(encode_block(b, false, &bits) == BlockError::PortOrder);
  b.read[0] = 3;
  CHECK(encode_block(b, false, &bits) == BlockError::None);   // the same register below r32 in both ports
  b.read[0] = b.read[1] = 40;
  CHECK(encode_block(b, false, &bits) == BlockError::PortOrder);
  b = RegisterBlock{};
  b.read[0] = 64;
  CHECK(encode_block(b, false, &bits) == BlockError::BadRegister);
  b = RegisterBlock{};
  b.fma = w(1);
  b.add = w(2);
  CHECK(encode_block(b, true, &bits) == BlockError::FirstTupleWrites);
  b.read[2] = 3;
  CHECK(encode_block(b, false, &bits) == BlockError::ReadAndTwoWrites);
  // Decoder refusals: reserved modes, the first tuple's reg2 != reg3 with one slot, two writes in the first tuple.
  RawBlock r{};
  r.ctrl = 0;
  r.reg1 = 2;   // control 0, no read: mode 0 outside the first tuple with reg2 != reg3
  r.reg2 = 1;
  r.reg3 = 2;
  RegisterBlock out;
  CHECK(decode_block(pack_raw_block(r), false, &out) == BlockError::ReservedMode);
  r.reg1 = static_cast<uint8_t>(9 << 2 | 2);   // control 9 + 16 = 25: reserved
  r.reg2 = r.reg3 = 4;
  CHECK(decode_block(pack_raw_block(r), false, &out) == BlockError::ReservedMode);
  r.reg1 = static_cast<uint8_t>(9 << 2 | 2);   // first tuple: 9 -> mode 17 (one FMA write) with reg2 != reg3
  r.reg2 = 4;
  r.reg3 = 5;
  CHECK(decode_block(pack_raw_block(r), true, &out) == BlockError::FirstTupleSlots);
  r.reg1 = static_cast<uint8_t>(7 << 2 | 2);   // first tuple: mode 7, two writes
  CHECK(decode_block(pack_raw_block(r), true, &out) == BlockError::FirstTupleWrites);
  // Every mode of the table: the valid ones are those listed in section 8.4.
  uint32_t valid = 0;
  for (uint8_t m = 0; m < 32; ++m) valid += block_mode(m).valid;
  CHECK(valid == 26 && !block_mode(0).valid && !block_mode(25).valid && !block_mode(28).valid && block_mode(27).valid);
  CHECK(block_mode(24).slot2 == SlotOp::WriteLow && block_mode(24).slot3 == SlotOp::WriteHigh && !block_mode(24).slot3_fma);
  CHECK(block_mode(3).slot2 == SlotOp::Read && block_mode(3).slot3 == SlotOp::Write && block_mode(3).slot3_fma);
}

void test_block_random() {
  // Random 35-bit blocks: whatever decodes encodes to a block that decodes to the same meaning.
  uint32_t decoded = 0;
  for (uint32_t i = 0; i < 4000000; ++i) {
    const uint64_t bits = next_random() & ((uint64_t{1} << kBlockBits) - 1);
    const bool first = (i & 1) != 0;
    RegisterBlock b;
    if (decode_block(bits, first, &b) != BlockError::None) continue;
    ++decoded;
    uint64_t again = 0;
    const BlockError e = encode_block(b, first, &again);
    CHECK(e == BlockError::None);
    RegisterBlock b2;
    CHECK(decode_block(again, first, &b2) == BlockError::None && b2 == b);
    if (g_failed > 20) return;
  }
  printf("random register blocks: %u of 4000000 decode\n", decoded);
  CHECK(decoded > 2000000);
}

// ---- FAU

void test_fau() {
  uint32_t specials = 0, constants = 0, uniforms = 0;
  for (uint32_t v = 0; v < 256; ++v) {
    const Optional<FauRef> ref = decode_fau(static_cast<uint8_t>(v));
    if (!ref.has_value()) {
      CHECK(v == 7 || (v >= 16 && v < 32));
      continue;
    }
    CHECK(encode_fau(ref.value()).value_or(0xFFFF) == v);
    switch (ref.value().kind) {
      case FauKind::Special: ++specials; CHECK(v < 16); break;
      case FauKind::Constant: ++constants; CHECK(v >= 0x20 && v < 0x80 && ref.value().low_nibble == (v & 15)); break;
      case FauKind::Uniform: ++uniforms; CHECK(v >= 0x80 && ref.value().index == (v & 0x7F)); break;
    }
  }
  CHECK(specials == 15 && constants == 96 && uniforms == 128);
  // The constant numbers of the high nibbles 2 to 7: 4, 5, 0, 1, 2, 3.
  const uint8_t expect[6] = {4, 5, 0, 1, 2, 3};
  for (uint8_t nib = 2; nib < 8; ++nib) CHECK(decode_fau(static_cast<uint8_t>(nib << 4)).value().index == expect[nib - 2]);
  for (uint8_t k = 0; k < 6; ++k) CHECK(decode_fau(static_cast<uint8_t>(constant_nibble(k) << 4)).value().index == k);
  CHECK(!encode_fau(FauRef{FauKind::Constant, 6, 0}).has_value() && !encode_fau(FauRef{FauKind::Special, 7, 0}).has_value());
  CHECK(!encode_fau(FauRef{FauKind::Uniform, 128, 0}).has_value() && !encode_fau(FauRef{FauKind::Constant, 0, 16}).has_value());
  CHECK(encode_fau(FauRef{FauKind::Special, special::kBlendDescriptor0 + 7, 0}).value() == 15);
}

// ---- tuples and clauses

Tuple random_tuple() {
  return Tuple{next_random() & ((uint64_t{1} << 35) - 1), static_cast<uint32_t>(next_random() & ((1u << 23) - 1)),
               static_cast<uint32_t>(next_random() & ((1u << 20) - 1))};
}

ClauseHeader random_header() {
  const uint64_t r = next_random() & ((uint64_t{1} << 45) - 1) & ~uint64_t{0x1F} & ~(uint64_t{1} << 14);
  return unpack_header(r).value();
}

void test_tuple_bits() {
  for (uint32_t i = 0; i < 10000; ++i) {
    const Tuple t = random_tuple();
    const Bits128 b = tuple_bits(t);
    CHECK((b.hi >> 14) == 0);
    CHECK(tuple_from_bits(b) == t);
    CHECK(b.get(0, 35) == t.regs && b.get(35, 23) == t.fma && b.get(58, 20) == t.add && b.get(75, 3) == (t.add >> 17));
  }
  Bits128 b;
  b.set(60, 10, 0x3FF);
  CHECK(b.lo == 0xF000000000000000ULL && b.hi == 0x3F && b.get(60, 10) == 0x3FF && b.get(62, 4) == 0xF);
}

// The instruction quadwords and the constant word positions of section 8.6.
void test_clause_table() {
  const uint32_t words[9] = {0, 1, 2, 3, 3, 4, 5, 5, 6};
  for (uint32_t t = 1; t <= 8; ++t) CHECK(instruction_quadwords(t) == words[t]);
  CHECK(carries_ec0(3) && carries_ec0(5) && carries_ec0(6) && carries_ec0(8) && !carries_ec0(1) && !carries_ec0(4) && !carries_ec0(7));
  CHECK(ec0_has_marker(3) && ec0_has_marker(6) && !ec0_has_marker(5) && !ec0_has_marker(8));
  // Each position names its tuple count and first constant consistently with the numbering rule.
  for (uint32_t t = 1; t <= 8; ++t) {
    for (uint32_t j = 0; j < constant_word_limit(t); ++j) {
      const uint8_t p = constant_position(t, j).value();
      const PositionInfo info = position_info(p).value();
      CHECK(info.tuples == t);
      CHECK(info.first_constant == (carries_ec0(t) ? 2 * j + 1 : 2 * j));
    }
    CHECK(!constant_position(t, constant_word_limit(t)).has_value());
  }
  CHECK(!position_info(15).has_value());
  // Every position 0 to 14 is used exactly once.
  uint32_t seen = 0;
  for (uint32_t t = 1; t <= 8; ++t)
    for (uint32_t j = 0; j < constant_word_limit(t); ++j) seen |= 1u << constant_position(t, j).value();
  CHECK(seen == 0x7FFF);
}

Clause random_clause(uint32_t t, uint32_t constant_words) {
  Clause c;
  c.header = random_header();
  c.tuple_count = static_cast<uint8_t>(t);
  for (uint32_t i = 0; i < t; ++i) c.tuples[i] = random_tuple();
  const uint32_t ec0 = carries_ec0(t) ? 1 : 0;
  c.constant_count = static_cast<uint8_t>(ec0 + 2 * constant_words);
  for (uint32_t k = 0; k < c.constant_count; ++k) c.constants[k] = next_random() & ~uint64_t{15};
  if (ec0_has_marker(t)) c.ec0_marker = static_cast<uint16_t>(next_random() & 0x7FFF);
  return c;
}

void test_clause_round_trip() {
  uint32_t flips = 0, flips_read = 0;
  for (uint32_t t = 1; t <= 8; ++t) {
    for (uint32_t cw = 0; cw <= constant_word_limit(t); ++cw) {
      for (uint32_t trial = 0; trial < 40; ++trial) {
        const Clause c = random_clause(t, cw);
        Quadword q[kMaxQuadwords];
        uint32_t count = 0;
        CHECK(pack_clause(c, q, &count) == ClauseError::None);
        CHECK(count == instruction_quadwords(t) + cw);
        // The tags: the last instruction word's bit 6 says whether constants follow; constant words carry their position and 3/7.
        const uint8_t last_tag = static_cast<uint8_t>(q[instruction_quadwords(t) - 1].lo);
        CHECK(((last_tag >> 6) & 1) == (cw == 0 ? 1u : 0u));
        for (uint32_t j = 0; j < cw; ++j) {
          const uint8_t tag = static_cast<uint8_t>(q[instruction_quadwords(t) + j].lo);
          CHECK((tag & 15) == constant_position(t, j).value() && (tag >> 4) == (j + 1 == cw ? 7 : 3));
        }
        Clause back;
        uint32_t used = 0;
        CHECK(unpack_clause(ArrayView<const Quadword>(q, count), &back, &used) == ClauseError::None);
        CHECK(used == count && back == c);
        // Truncations.
        for (uint32_t k = 0; k < count; ++k) {
          Clause partial;
          CHECK(unpack_clause(ArrayView<const Quadword>(q, k), &partial, &used) != ClauseError::None);
        }
        // Single-bit flips: refused, or read as a clause that packs back to exactly the flipped words.
        if (trial < 3) {
          for (uint32_t k = 0; k < count; ++k) {
            for (uint32_t b = 0; b < 128; ++b) {
              Quadword f[kMaxQuadwords];
              for (uint32_t i = 0; i < count; ++i) f[i] = q[i];
              if (b < 64) f[k].lo ^= uint64_t{1} << b;
              else f[k].hi ^= uint64_t{1} << (b - 64);
              ++flips;
              Clause flipped;
              uint32_t n = 0;
              if (unpack_clause(ArrayView<const Quadword>(f, count), &flipped, &n) != ClauseError::None) continue;
              ++flips_read;
              Quadword again[kMaxQuadwords];
              uint32_t m = 0;
              CHECK(pack_clause(flipped, again, &m) == ClauseError::None && m == n);
              for (uint32_t i = 0; i < m && i < count; ++i) CHECK(again[i] == f[i]);
            }
          }
        }
      }
    }
  }
  printf("clause bit flips: %u, %u still read as a clause\n", flips, flips_read);
  // Refusals of the packer.
  Clause c = random_clause(4, 1);
  Quadword q[kMaxQuadwords];
  uint32_t count = 0;
  c.tuple_count = 0;
  CHECK(pack_clause(c, q, &count) == ClauseError::TupleCount);
  c.tuple_count = 9;
  CHECK(pack_clause(c, q, &count) == ClauseError::TupleCount);
  c = random_clause(4, 2);
  c.constant_count = 5;
  CHECK(pack_clause(c, q, &count) == ClauseError::ConstantCount);
  c.constant_count = 6;   // 4 tuples hold two constant words
  CHECK(pack_clause(c, q, &count) == ClauseError::ConstantCount);
  c.constant_count = 4;
  c.constants[2] |= 1;
  CHECK(pack_clause(c, q, &count) == ClauseError::ConstantBits);
  c = random_clause(4, 0);
  c.ec0_marker = 4;   // 4 tuples have no EC0
  CHECK(pack_clause(c, q, &count) == ClauseError::Marker);
  c = random_clause(1, 0);
  c.header.staging_register = 70;
  CHECK(pack_clause(c, q, &count) == ClauseError::Header);
  // Decoder refusals: an all-zero word, a constant word with a wrong position, a wrong final tag, too many constant words.
  Quadword zero[2] = {};
  Clause out;
  uint32_t used = 0;
  CHECK(unpack_clause(ArrayView<const Quadword>(zero, 2), &out, &used) == ClauseError::BadTag);
  c = random_clause(2, 1);
  CHECK(pack_clause(c, q, &count) == ClauseError::None);
  Quadword bad[kMaxQuadwords];
  for (uint32_t i = 0; i < count; ++i) bad[i] = q[i];
  bad[2].lo = (bad[2].lo & ~uint64_t{15}) | 2;   // position 2 belongs to 4 tuples
  CHECK(unpack_clause(ArrayView<const Quadword>(bad, count), &out, &used) == ClauseError::BadPosition);
  bad[2] = q[2];
  bad[2].lo = (bad[2].lo & ~uint64_t{0xF0}) | 0x30;   // "more words follow", but none of the table's for 2 tuples
  Quadword longer[4] = {bad[0], bad[1], bad[2], bad[2]};
  CHECK(unpack_clause(ArrayView<const Quadword>(longer, 4), &out, &used) == ClauseError::BadPosition);
  CHECK(unpack_clause(ArrayView<const Quadword>(bad, 3), &out, &used) == ClauseError::Truncated);
  // The empty-constant form of a clause carrying EC0 reads back with EC0 present (zero).
  c = random_clause(3, 0);
  c.constant_count = 0;
  c.ec0_marker = 0;
  CHECK(pack_clause(c, q, &count) == ClauseError::None && count == 3);
  CHECK(unpack_clause(ArrayView<const Quadword>(q, count), &out, &used) == ClauseError::None);
  CHECK(out.constant_count == 1 && out.constants[0] == 0);
}

// One known clause, written out by hand from the table: one tuple, no constants (row 1: tag1 = Z = 1, tag2 = 1, tag3 = U0).
void test_clause_known() {
  Clause c;
  c.tuple_count = 1;
  c.header.flow_control = flow::kEnd;
  c.tuples[0] = Tuple{0x123456789ULL, 0x701963, 0x3D964};   // FMA NOP, ADD NOP
  Quadword q[kMaxQuadwords];
  uint32_t count = 0;
  CHECK(pack_clause(c, q, &count) == ClauseError::None && count == 1);
  const Bits128 tb = tuple_bits(c.tuples[0]);
  const uint64_t u0 = tb.get(75, 3);
  CHECK((q[0].lo & 0xFF) == (0x40 | 1u << 3 | u0));
  CHECK(((q[0].lo >> 8) | (q[0].hi & 15) << 56) == tb.get(0, 60));   // s0_s3: tuple bits 59:0
  CHECK(((q[0].hi >> 4) & 0x7FFF) == tb.get(60, 15));              // s4: tuple bits 74:60
  CHECK(((q[0].hi >> 19) & ((1u << 30) - 1)) == 0);                // s5_s6: header bits 29:0 (all zero but flow 0)
  CHECK(((q[0].hi >> 49) & 0x7FFF) == 0);
}

// ---- constants

void test_constants() {
  uint32_t pc_seen = 0, swaps = 0;
  for (uint32_t t = 1; t <= 8; ++t) {
    const uint32_t ec0 = carries_ec0(t) ? 1 : 0;
    uint32_t capacity = ec0 + 2 * constant_word_limit(t);
    capacity = capacity > 6 ? 6 : capacity;
    for (uint32_t n = 0; n <= capacity; ++n) {
      for (uint32_t trial = 0; trial < 400; ++trial) {
        Clause c;
        c.header = random_header();
        c.tuple_count = static_cast<uint8_t>(t);
        LogicalConstant k[6];
        for (uint32_t i = 0; i < n; ++i) {
          k[i].pc_relative = (next_random() % 4) == 0;
          uint64_t v = next_random() & ~uint64_t{15};
          if (k[i].pc_relative) {
            const int64_t high = bits::sign_extend(next_random(), 28);
            v = (static_cast<uint64_t>(high) << 32) | (v & 0xFFFFFFF0u);
          }
          k[i].value = v;
        }
        // Each tuple names one constant (or none) with a random low nibble.
        uint8_t named[kMaxTuples], nibble[kMaxTuples];
        for (uint32_t i = 0; i < t; ++i) {
          c.tuples[i] = random_tuple();
          named[i] = n > 0 && (next_random() & 1) ? static_cast<uint8_t>(next_random() % n) : 0xFF;
          nibble[i] = static_cast<uint8_t>(next_random() & 15);
          const uint8_t fau = named[i] == 0xFF ? static_cast<uint8_t>(0x80 | (next_random() & 0x7F))
                                               : encode_fau(FauRef{FauKind::Constant, named[i], nibble[i]}).value();
          c.tuples[i].regs = (c.tuples[i].regs & ~uint64_t{0xFF}) | fau;
        }
        const ClauseError e = arrange_constants(c, ArrayView<const LogicalConstant>(k, n));
        // A PC-relative constant 0 of 5 or 8 tuples moves out of EC0; it cannot when every slot is PC-relative and full.
        if (e != ClauseError::None) {
          CHECK(e == ClauseError::Marker && ec0 && !ec0_has_marker(t));
          continue;
        }
        Quadword q[kMaxQuadwords];
        uint32_t count = 0;
        CHECK(pack_clause(c, q, &count) == ClauseError::None);
        Clause back;
        uint32_t used = 0;
        CHECK(unpack_clause(ArrayView<const Quadword>(q, count), &back, &used) == ClauseError::None);
        ConstantMode modes[kMaxConstantSlots];
        CHECK(constant_modes(back, modes));
        for (uint32_t i = 0; i < t; ++i) {
          const Optional<FauRef> ref = decode_fau(static_cast<uint8_t>(back.tuples[i].regs & 0xFF));
          CHECK(ref.has_value());
          if (named[i] == 0xFF) {
            CHECK(ref.value().kind == FauKind::Uniform);
            continue;
          }
          CHECK(ref.value().kind == FauKind::Constant && ref.value().low_nibble == nibble[i]);
          const uint8_t slot = ref.value().index;
          CHECK(slot < back.constant_count || (slot == 0 && ec0));
          CHECK(logical_constant(back.constants[slot], modes[slot]) == k[named[i]].value);
          CHECK((modes[slot] == ConstantMode::PcHi) == k[named[i]].pc_relative);
          pc_seen += k[named[i]].pc_relative;
          swaps += slot != named[i];
        }
        // No other constant reads as PC-relative.
        for (uint32_t s = 0; s < back.constant_count; ++s) CHECK(modes[s] == ConstantMode::Absolute || modes[s] == ConstantMode::PcHi);
        if (g_failed > 20) return;
      }
    }
  }
  printf("constants: %u PC-relative references, %u renumbered\n", pc_seen, swaps);
  CHECK(pc_seen > 1000 && swaps > 1000);
  // Markers read by hand: M1 = (top(first) - top(second)) mod 16.
  Clause c;
  c.tuple_count = 4;
  c.constant_count = 2;
  c.constants[0] = 0x5000000000000000ULL;
  c.constants[1] = 0x1000000000000000ULL;   // M1 = 4: first pc_hi
  ConstantMode m[kMaxConstantSlots];
  CHECK(constant_modes(c, m) && m[0] == ConstantMode::PcHi && m[1] == ConstantMode::Absolute);
  c.constants[0] = 0x4000000000000000ULL;   // M1 = 3: invalid
  CHECK(!constant_modes(c, m));
  c.constants[0] = 0x8000000000000000ULL;   // M1 = 7: M2 decides
  c.constants[0] |= 0x20000000;             // M2 = 2: lohi/lohi
  CHECK(constant_modes(c, m) && m[0] == ConstantMode::LoHi && m[1] == ConstantMode::LoHi);
  c.constants[0] = 0x8000000040000000ULL;   // M2 = 4: invalid
  CHECK(!constant_modes(c, m));
  c.constants[0] = 0x3000000000000000ULL;   // M1 = 2: both pc_lo
  CHECK(constant_modes(c, m) && m[0] == ConstantMode::PcLo && m[1] == ConstantMode::PcLo);
  // EC0 of 3 tuples: the M field directly.
  Clause e;
  e.tuple_count = 3;
  e.constant_count = 1;
  e.ec0_marker = 4;
  CHECK(constant_modes(e, m) && m[0] == ConstantMode::PcHi);
  e.ec0_marker = 3;
  CHECK(!constant_modes(e, m));
  // pc_hi values: the high half sign-extended from 28 bits.
  CHECK(logical_constant(0x48000000ABCDEF00ULL, ConstantMode::PcHi) == 0xF8000000ABCDEF00ULL);
  CHECK(logical_constant(0x47FFFFFF00000010ULL, ConstantMode::PcHi) == 0x07FFFFFF00000010ULL);
  // arrange refusals.
  Clause a;
  a.tuple_count = 2;
  LogicalConstant three[3] = {};
  CHECK(arrange_constants(a, ArrayView<const LogicalConstant>(three, 3)) == ClauseError::ConstantCount);
  LogicalConstant low[1] = {{0x11, false}};
  CHECK(arrange_constants(a, ArrayView<const LogicalConstant>(low, 1)) == ClauseError::ConstantBits);
  LogicalConstant wide[1] = {{0x1000000000000000ULL, true}};   // high half does not fit 28 bits
  CHECK(arrange_constants(a, ArrayView<const LogicalConstant>(wide, 1)) == ClauseError::Marker);
  a.tuples[0].regs = encode_fau(FauRef{FauKind::Constant, 1, 0}).value();
  LogicalConstant one[1] = {{0x10, false}};
  CHECK(arrange_constants(a, ArrayView<const LogicalConstant>(one, 1)) == ClauseError::BadReference);
  // 5 tuples, PC-relative constant 0: moved to constant 1 (a constant is added when there is none).
  Clause f;
  f.tuple_count = 5;
  f.tuples[0].regs = encode_fau(FauRef{FauKind::Constant, 0, 0}).value();
  LogicalConstant pc0[1] = {{0x0000001200000040ULL, true}};
  CHECK(arrange_constants(f, ArrayView<const LogicalConstant>(pc0, 1)) == ClauseError::None);
  CHECK(decode_fau(static_cast<uint8_t>(f.tuples[0].regs)).value().index == 1 && f.constant_count == 3 && f.constants[0] == 0);
  CHECK(constant_modes(f, m) && m[1] == ConstantMode::PcHi && logical_constant(f.constants[1], m[1]) == pc0[0].value);
}

// ---- texture words (section 8.8)

void test_texture_words() {
  TextureOperation t;
  t.sampler_index = 9;
  t.texture_index = 100;
  t.op = texop::kSample;
  t.offset_or_bias_disable = true;
  t.array = true;
  t.dimension = texop::k3D;
  t.lod_or_fetch = texop::kLodExplicit;
  t.result_format = 14;
  t.write_mask = 0xA;
  const uint32_t w = pack_texture_operation(t).value_or(0);
  CHECK((w & 15) == 9 && ((w >> 4) & 0x7F) == 100 && ((w >> 11) & 1) == 1 && ((w >> 12) & 7) == 7 && ((w >> 15) & 1) == 1);
  CHECK(((w >> 16) & 1) == 0 && ((w >> 17) & 1) == 1 && ((w >> 18) & 3) == 3 && ((w >> 20) & 7) == 4 && ((w >> 23) & 1) == 0);
  CHECK(((w >> 24) & 15) == 14 && (w >> 28) == 0xA);
  CHECK(unpack_texture_operation(w).has_value() && unpack_texture_operation(w).value() == t);
  // Index modes: bits 1:0 index mode, 3:2 operation mode.
  TextureOperation s;
  s.immediate_indices = false;
  s.index_mode = texop::kBothFromStaging;
  s.operation_mode = texop::kOperationSingle;
  s.op = texop::kFetch;
  s.lod_or_fetch = texop::kGather4B;
  const uint32_t sw = pack_texture_operation(s).value_or(0);
  CHECK((sw & 15) == (3 | 3 << 2) && ((sw >> 11) & 1) == 0);
  CHECK(unpack_texture_operation(sw).value() == s);
  // Refusals: fetch with a LOD-only mode, sample with a fetch mode, reserved result formats and ops, bit 23, bad operation modes.
  TextureOperation r = t;
  r.op = texop::kFetch;
  r.lod_or_fetch = 2;
  CHECK(!pack_texture_operation(r).has_value());
  r = t;
  r.lod_or_fetch = texop::kFetchTexel;
  CHECK(!pack_texture_operation(r).has_value());
  r = t;
  r.result_format = 9;
  CHECK(!pack_texture_operation(r).has_value());
  r = t;
  r.op = 2;
  CHECK(!pack_texture_operation(r).has_value());
  r = s;
  r.operation_mode = 2;
  CHECK(!pack_texture_operation(r).has_value());
  CHECK(!unpack_texture_operation(w | 1u << 23).has_value());
  // Every word either is refused or packs back to itself.
  uint32_t ok = 0;
  for (uint32_t i = 0; i < 2000000; ++i) {
    const uint32_t word = static_cast<uint32_t>(next_random());
    const Optional<TextureOperation> d = unpack_texture_operation(word);
    if (!d.has_value()) continue;
    ++ok;
    CHECK(pack_texture_operation(d.value()).value_or(~word) == word);
  }
  CHECK(ok > 100000);
  // Dual descriptor (low bit first): sampler 2, mode 2 = 1, texture 2, secondary sampler 2, texture 2, reserved 1, index_mode_zero 1, register 6,
  // secondary format 3, mask 4, primary format 3, mask 4.
  DualTextureDescriptor d;
  d.primary_sampler = 3;
  d.primary_texture = 2;
  d.secondary_sampler = 1;
  d.secondary_texture = 3;
  d.index_mode_zero = true;
  d.secondary_register = 45;
  d.secondary_format = 5;
  d.secondary_mask = 9;
  d.primary_format = 6;
  d.primary_mask = 0xF;
  const uint32_t dw = pack_dual_descriptor(d).value_or(0);
  CHECK((dw & 3) == 3 && ((dw >> 2) & 3) == 1 && ((dw >> 4) & 3) == 2 && ((dw >> 6) & 3) == 1 && ((dw >> 8) & 3) == 3 && ((dw >> 10) & 1) == 0);
  CHECK(((dw >> 11) & 1) == 1 && ((dw >> 12) & 63) == 45 && ((dw >> 18) & 7) == 5 && ((dw >> 21) & 15) == 9 && ((dw >> 25) & 7) == 6 && (dw >> 28) == 0xF);
  CHECK(unpack_dual_descriptor(dw).value() == d);
  CHECK(!unpack_dual_descriptor(dw | 1u << 10).has_value() && !unpack_dual_descriptor(dw ^ (3u << 2)).has_value());
  d.secondary_register = 64;
  CHECK(!pack_dual_descriptor(d).has_value());
  // Texel offsets: four signed bytes, -31 to +31.
  const uint32_t ow = pack_texel_offset(TexelOffset{-31, 5, 31, 3}).value_or(0);
  CHECK(ow == (0xE1u | 5u << 8 | 31u << 16 | 3u << 24));
  const TexelOffset ob = unpack_texel_offset(ow).value();
  CHECK(ob.x == -31 && ob.y == 5 && ob.z == 31 && ob.sample == 3);
  CHECK(!pack_texel_offset(TexelOffset{32, 0, 0, 0}).has_value() && !pack_texel_offset(TexelOffset{0, -32, 0, 0}).has_value());
  CHECK(!unpack_texel_offset(0x20).has_value() && !unpack_texel_offset(0xE0u << 16).has_value());
  // Pixel index: sample 7:0, render target 15:8, x 23:16, y 31:24; y = 255 the current pixel with x = 0; sample 128 refused.
  const uint32_t pw = pack_pixel_index(PixelIndex{kAllSamples, 3, 0, kCurrentPixel}).value_or(0);
  CHECK(pw == (0xFFu | 3u << 8 | 0xFFu << 24));
  CHECK(pack_pixel_index(PixelIndex{2, 1, 10, 20}).value_or(0) == (2u | 1u << 8 | 10u << 16 | 20u << 24));
  CHECK(!pack_pixel_index(PixelIndex{kMegaSample, 0, 0, 0}).has_value() && !pack_pixel_index(PixelIndex{0, 0, 4, kCurrentPixel}).has_value());
  CHECK(unpack_pixel_index(pw).value().render_target == 3 && !unpack_pixel_index(0x80).has_value());
}

}  // namespace

int main() {
  test_header();
  test_block_modes();
  test_block_details();
  test_block_random();
  test_fau();
  test_tuple_bits();
  test_clause_table();
  test_clause_known();
  test_clause_round_trip();
  test_constants();
  test_texture_words();
  if (g_failed != 0) {
    printf("MaliIsaBifrostClauseTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaBifrostClauseTest: all passed\n");
  return 0;
}
