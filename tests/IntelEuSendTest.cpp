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

// Host test of the SEND forms of the IntelEu encoder and decoder and of the generic message helpers (docs/Hardware/Intel/ExecutionUnitIsa.md
// 11.10.1 to 11.10.4, 11.11.1; checklist items C11, C12 for SEND, G1 to G4):
//   - every descriptor piece lands in the bits the document's tables give, per generation and form;
//   - the refusals of 11.10 (register descriptors before Gen7, the Skylake bits 31:29 rule, non-split register extended descriptors, ExBSO,
//     the Xe2 base-offset overlaps, gather sends, the SENDG index overlap) have their statuses;
//   - random SENDs of every generation survive encode -> decode -> encode, and bit flips and random words never upset the decoder;
//   - descriptor, extended descriptor, SEND, end-of-thread and r0 header builders give what 11.10 and 11.11.1 describe.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

struct Rng {
  uint64_t s;
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return static_cast<uint32_t>(s >> 11);
  }
  uint32_t below(uint32_t n) { return n ? next() % n : 0; }
  bool coin() { return next() & 1; }
};

// The canonical operand of a Gen12-and-later SEND, as the decoder reports it.
Operand plain(RegFile file, uint16_t nr) {
  Operand o;
  o.file = file;
  o.nr = nr;
  return o;
}

Instruction base_send(Mnemonic op, uint8_t exec_size = 16) {
  Instruction i;
  i.op = op;
  i.exec_size = exec_size;
  return i;
}

bool round_trip(const DeviceTraits& d, const Instruction& i, Word128& w) {
  if (encode(d, i, w) != EncodeStatus::Ok) return false;
  Instruction back;
  if (decode(d, w, back) != DecodeStatus::Ok) return false;
  Word128 again;
  return back == i && encode(d, back, again) == EncodeStatus::Ok && again == w;
}

// --- Field positions --------------------------------------------------------------------------------------------------------------------

void test_legacy_positions() {
  Word128 w;
  // Gen4: SFID in descriptor bits 27:24 (123:120), mlen 23:20 (119:116), rlen 19:16 (115:112), base MRF 27:24, EOT 127.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen4);
    Instruction s = base_send(Mnemonic::Send, 8);
    s.dst = grf_dst(10, 0, Type::UW);
    s.src[0] = grf(0, 0, Type::UD);
    s.send.sfid = 6;
    s.send.base_mrf = 2;
    s.send.eot = true;
    s.send.desc = make_descriptor(Generation::Gen4, Descriptor{3, 1, false, 0x1234}).value();
    CHECK(s.send.desc == 0x00311234u);
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(123, 120) == 6 && w.bits(119, 116) == 3 && w.bits(115, 112) == 1 && w.bits(111, 96) == 0x1234 && w.bit(127));
    CHECK(w.bits(27, 24) == 2 && w.bits(6, 0) == 49);
    Instruction bad = s;
    bad.send.desc |= 0x01000000u;   // SFID bits belong to `sfid`
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = s;
    bad.send.desc_is_reg = true;
    bad.send.desc = 0;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);   // a0.0 descriptors from Gen7
    bad = s;
    bad.src[0] = null_operand();   // no implied move: allowed on Gen4 and Gen5
    CHECK(encode(d, bad, w) == EncodeStatus::Ok);
    CHECK(!make_descriptor(Generation::Gen4, Descriptor{1, 0, true, 0}).has_value());   // no header bit
  }
  // Gen5: SFID 95:92, header present 115, mlen 124:121, rlen 120:116.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen5);
    Instruction s = base_send(Mnemonic::Send, 8);
    s.dst = grf_dst(10, 0, Type::UW);
    s.src[0] = grf(0, 0, Type::UD);
    s.send.sfid = 2;
    s.send.base_mrf = 1;
    s.send.desc = make_descriptor(Generation::Gen5, Descriptor{2, 16, true, 0x101}).value();
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(95, 92) == 2 && w.bit(115) && w.bits(124, 121) == 2 && w.bits(120, 116) == 16 && w.bits(27, 24) == 1 && !w.bit(127));
  }
  // Gen6: the payload is an MRF (file code 2 in 38:37), SFID 27:24, no base MRF.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen6);
    Instruction s = base_send(Mnemonic::Send, 8);
    s.dst = null_operand(Type::UW);
    s.src[0] = grf(1, 0, Type::UD);
    s.src[0].file = RegFile::Mrf;
    s.send.sfid = 7;
    s.send.desc = 0x02000010u;
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(38, 37) == 2 && w.bits(27, 24) == 7 && w.bits(76, 69) == 1);
    Instruction bad = s;
    bad.send.base_mrf = 1;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = s;
    bad.src[0] = grf(1, 0, Type::UD);
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);   // a GRF payload on Gen6
  }
  // Gen7 and Gen8: a0.0 as source 1 (Gen8 source 1 file in 90:89, register number 108:101).
  for (Generation g : {Generation::Gen7, Generation::Gen8}) {
    const DeviceTraits d = default_device_traits(g);
    Instruction s = base_send(Mnemonic::Sendc, 16);
    s.dst = grf_dst(20, 0, Type::UD);
    s.src[0] = grf(30, 0, Type::UD);
    s.send.sfid = 5;
    s.send.desc_is_reg = true;
    s.send.eot = true;
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(108, 101) == arf::kAddress && w.bit(127) && w.bits(27, 24) == 5);
    if (g == Generation::Gen8) CHECK(w.bits(90, 89) == 0);
    else CHECK(w.bits(43, 42) == 0);
    Instruction bad = s;
    bad.send.desc = 0x100;   // a register descriptor is the whole value (11.10.2)
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = s;
    bad.send.desc_is_reg = false;
    bad.send.desc = 0x80000000u;   // EOT is not part of the descriptor value
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = s;
    bad.cond_modifier = 1;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = s;
    bad.saturate = true;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = s;
    bad.align16 = true;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = s;
    bad.src[0].subnr = 4;
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
    bad = s;
    bad.src[1] = grf(3, 0, Type::UD);   // no second block before Gen9
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
    bad = s;
    bad.send.ex_desc = 0x40;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
  }
}

void test_gen9_positions() {
  Word128 w;
  for (Generation g : {Generation::Gen9, Generation::Gen11}) {
    const DeviceTraits d = default_device_traits(g);
    // SENDS: dst 60:53, dst subregister / 16 in 52, src0 76:69, src1 51:44 (file 36), ex_desc[31:16] 95:80, ex_mlen 67:64.
    Instruction s = base_send(Mnemonic::Sends, 16);
    s.dst = grf_dst(40, 16, Type::UW);
    s.src[0] = grf(50, 0, Type::UD, Region{});
    s.src[1] = grf(60, 0, Type::UD, Region{});
    s.send.sfid = 12;
    s.send.desc = 0x0A0C1234u;
    s.send.ex_desc = 0xABCD0000u | (3u << 6);
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(60, 53) == 40 && w.bit(52) && w.bits(76, 69) == 50 && w.bits(51, 44) == 60 && w.bit(36) && w.bit(35));
    CHECK(w.bits(95, 80) == 0xABCD && w.bits(67, 64) == 3 && w.bits(126, 96) == 0x0A0C1234u && w.bits(27, 24) == 12 && w.bits(6, 0) == 51);
    Instruction bad = s;
    bad.send.ex_desc = 0x1000;   // bits 15:10 have no place in SENDS
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad.send.ex_desc = 0x20;     // the legacy EOT bit
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad.send.ex_desc = 0x5;      // the SFID is not part of the value
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    // Register extended descriptor: bit 61, a0 subregister / 4 in 82:80.
    Instruction r = s;
    r.send.ex_desc = 0;
    r.send.ex_desc_is_reg = true;
    r.send.ex_desc_subnr = 12;
    CHECK(round_trip(d, r, w));
    CHECK(w.bit(61) && w.bits(82, 80) == 3);
    bad = r;
    bad.send.ex_desc_subnr = 6;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    // Register descriptor: bit 77; on Gen9 bits 30:29 still come from the instruction (Skylake), on Gen11 not.
    r.send.desc_is_reg = true;
    r.send.desc = 0x40000000u;
    if (g == Generation::Gen9) {
      CHECK(round_trip(d, r, w));
      CHECK(w.bit(77) && w.bits(126, 96) == 0x40000000u);
    } else {
      CHECK(encode(d, r, w) == EncodeStatus::BadImmediate);
    }
    // One-block SEND: only ex_desc[31:28] (94:91) and [19:16] (67:64) can be stored; no register extended descriptor.
    Instruction one = base_send(Mnemonic::Send, 8);
    one.dst = grf_dst(5, 0, Type::UD, 2);
    one.src[0] = grf(6, 0, Type::F, Region{8, 8, 1});
    one.send.sfid = 2;
    one.send.desc = 0x04420001u;
    one.send.ex_desc = 0x300A0000u;
    CHECK(round_trip(d, one, w));
    CHECK(w.bits(94, 91) == 3 && w.bits(67, 64) == 0xA && w.bits(90, 89) == 3 && w.bits(88, 85) == 4 && w.bits(62, 61) == 2);
    bad = one;
    bad.send.ex_desc = 0x00100000u;
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = one;
    bad.send.ex_desc = 0;
    bad.send.ex_desc_is_reg = true;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = one;
    bad.src[1] = grf(7, 0, Type::UD);
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
    bad = one;
    bad.src[0].negate = true;
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
  }
  // SENDS does not exist on Gen8 or Gen12.
  Instruction s = base_send(Mnemonic::Sends, 8);
  s.src[0] = grf(1, 0, Type::UD);
  CHECK(encode(default_device_traits(Generation::Gen8), s, w) == EncodeStatus::NotInGeneration);
  CHECK(encode(default_device_traits(Generation::Gen12), s, w) == EncodeStatus::NotInGeneration);
}

void test_xe_positions() {
  Word128 w;
  // Gen12: the descriptor and extended descriptor scattered over the operand fields (11.10.3).
  {
    const DeviceTraits d = default_device_traits(Generation::Gen12);
    Instruction s = base_send(Mnemonic::Send, 16);
    s.dst = plain(RegFile::Grf, 33);
    s.src[0] = plain(RegFile::Grf, 44);
    s.src[1] = plain(RegFile::Grf, 55);
    s.send.sfid = 10;
    s.send.eot = true;
    s.send.fusion_control = true;
    s.send.desc = 0xDEADBEEFu;
    s.send.ex_desc = 0x9ABCD000u | (7u << 6);
    s.swsb = 0x41;
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(123, 122) == (0xDEADBEEFu >> 30) && w.bits(71, 67) == ((0xDEADBEEFu >> 25) & 0x1F) && w.bits(55, 51) == ((0xDEADBEEFu >> 20) & 0x1F));
    CHECK(w.bits(121, 113) == ((0xDEADBEEFu >> 11) & 0x1FF) && w.bits(91, 81) == (0xDEADBEEFu & 0x7FF));
    CHECK(w.bits(127, 124) == 9 && w.bits(97, 96) == ((0x9ABCD000u >> 26) & 3) && w.bits(65, 64) == ((0x9ABCD000u >> 24) & 3));
    CHECK(w.bits(47, 35) == ((0x9ABCD000u >> 11) & 0x1FFF) && w.bits(103, 99) == 7);
    CHECK(w.bits(63, 56) == 33 && w.bit(50) && w.bits(79, 72) == 44 && w.bit(66) && w.bits(111, 104) == 55 && w.bit(98));
    CHECK(w.bits(95, 92) == 10 && w.bit(34) && w.bit(33) && w.bits(15, 8) == 0x41);
    Instruction bad = s;
    bad.send.ex_desc = 0x400;   // ex_mlen has 4 bits before Xe2
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    // Register forms: bit 48, bit 49 and a0 subregister / 4 in 42:40; no ExBSO on Gen12.0.
    Instruction r = s;
    r.send.desc = 0;
    r.send.desc_is_reg = true;
    r.send.ex_desc = 0;
    r.send.ex_desc_is_reg = true;
    r.send.ex_desc_subnr = 8;
    CHECK(round_trip(d, r, w));
    CHECK(w.bit(48) && w.bit(49) && w.bits(42, 40) == 2 && w.bits(123, 122) == 0 && w.bits(103, 99) == 0);
    bad = r;
    bad.send.ex_bso = true;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = r;
    bad.send.src1_len = 2;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = r;
    bad.src[0] = plain(RegFile::Arf, arf::kScalar);   // no gather send before Xe3
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
  }
  // Gen12.5: ExBSO bit 39 with the source 1 length in 103:99.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen12_5);
    Instruction s = base_send(Mnemonic::Send, 16);
    s.dst = plain(RegFile::Grf, 3);
    s.src[0] = plain(RegFile::Grf, 4);
    s.src[1] = plain(RegFile::Grf, 5);
    s.send.sfid = 2;
    s.send.ex_desc_is_reg = true;
    s.send.ex_desc_subnr = 4;
    s.send.ex_bso = true;
    s.send.src1_len = 3;
    CHECK(round_trip(d, s, w));
    CHECK(w.bit(39) && w.bits(103, 99) == 3 && w.bit(49) && w.bits(42, 40) == 1);
    Instruction bad = s;
    bad.send.ex_desc_extra = 0x1000;   // Xe2 and later
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = s;
    bad.send.ex_desc_is_reg = false;
    bad.send.ex_desc_subnr = 0;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);   // ExBSO needs a register extended descriptor
  }
  // Xe2: UGM implies ExBSO (no bit), the LSC base offset goes into the freed immediate bits; 5-bit ex_mlen.
  {
    const DeviceTraits d = default_device_traits(Generation::Xe2);
    Instruction s = base_send(Mnemonic::Send, 32);
    s.dst = plain(RegFile::Grf, 3);
    s.src[0] = plain(RegFile::Grf, 4);
    s.src[1] = plain(RegFile::Grf, 5);
    s.send.sfid = static_cast<uint8_t>(enums::kSfidUgm);
    s.send.ex_desc_is_reg = true;
    s.send.ex_bso = true;
    s.send.src1_len = 17;
    s.send.ex_desc_extra = 0xA5F8B000u;
    s.swsb = 0x3FF & 0x2C5;
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(127, 124) == 0xA && w.bits(97, 96) == 1 && w.bits(65, 64) == 1 && w.bits(47, 43) == 0x1F && w.bits(39, 36) == 0xB);
    CHECK(w.bits(103, 99) == 17 && w.bits(17, 8) == 0x2C5);
    Instruction bad = s;
    bad.send.ex_bso = false;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);   // UGM always behaves with ExBSO
    bad = s;
    bad.send.ex_desc_extra = 0x00010000u;   // bits 18:16 overlap the a0 subregister field
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = s;
    bad.send.sfid = static_cast<uint8_t>(enums::kSfidTgm);
    bad.send.ex_desc_extra = 0x8000u;   // bit 15 overlaps ExBSO for every SFID but UGM
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad.send.ex_desc_extra = 0x7000u;
    CHECK(round_trip(d, bad, w));
    CHECK(w.bit(39) && w.bits(38, 36) == 7);
    Instruction imm = s;
    imm.send.ex_desc_is_reg = false;
    imm.send.ex_bso = false;
    imm.send.src1_len = 0;
    imm.send.ex_desc_extra = 0;
    imm.send.ex_desc = 0xFFFFF800u | (31u << 6);
    CHECK(round_trip(d, imm, w));
    CHECK(w.bits(103, 99) == 31);
    Instruction gather = s;
    gather.src[0] = plain(RegFile::Arf, arf::kScalar);
    CHECK(encode(d, gather, w) == EncodeStatus::BadOperand);   // gather sends from Xe3
  }
  // Xe3: gather send, s0 offset / 2 in 103:99, source 1 null.
  {
    const DeviceTraits d = default_device_traits(Generation::Xe3);
    Instruction s = base_send(Mnemonic::Send, 16);
    s.dst = plain(RegFile::Grf, 200);
    s.src[0] = plain(RegFile::Arf, arf::kScalar);
    s.src[0].subnr = 6;
    s.src[1] = plain(RegFile::Arf, arf::kNull);
    s.send.sfid = static_cast<uint8_t>(enums::kSfidUgm);
    s.send.desc = 0x04000000u;
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(103, 99) == 3 && w.bits(79, 72) == arf::kScalar && !w.bit(66) && w.bits(63, 56) == 200);
    Instruction bad = s;
    bad.src[0].subnr = 5;
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
    bad = s;
    bad.src[1] = plain(RegFile::Grf, 9);
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
    bad = s;
    bad.send.ex_desc = 1u << 6;
    CHECK(encode(d, bad, w) == EncodeStatus::BadOperand);
    // The register limit follows the kernel's register count.
    DeviceTraits small = d;
    small.registers_per_thread = 128;
    CHECK(encode(small, s, w) == EncodeStatus::BadOperand);
  }
  // Xe3P SENDG: 64-bit descriptor scattered (11.10.4), lengths in the instruction, indirect descriptors from s0.
  {
    const DeviceTraits d = default_device_traits(Generation::Xe3P);
    Instruction s = base_send(Mnemonic::Sendg, 16);
    s.dst = plain(RegFile::Grf, 7);
    s.src[0] = plain(RegFile::Grf, 8);
    s.src[1] = plain(RegFile::Grf, 9);
    s.send.sfid = static_cast<uint8_t>(enums::kSfidUgm);
    s.send.eot = true;
    const uint64_t desc = 0x00004ABCDEF12345ull & ((uint64_t(1) << 47) - 1);
    s.send.desc64 = desc;
    s.send.src0_len = 2;
    s.send.src1_len = 30;
    s.send.ind_desc_present[0] = true;
    s.send.ind_desc_index[0] = 5;
    CHECK(round_trip(d, s, w));
    CHECK(w.bits(6, 0) == 51 && w.bit(32) && w.bit(33) && w.bits(71, 67) == 2 && w.bits(103, 99) == 30 && w.bit(34) && w.bits(45, 43) == 5);
    CHECK(w.bits(127, 112) == (desc & 0xFFFF) && w.bits(91, 80) == ((desc >> 16) & 0xFFF) && w.bits(97, 96) == ((desc >> 28) & 3));
    CHECK(w.bits(65, 64) == ((desc >> 30) & 3) && w.bits(55, 48) == ((desc >> 32) & 0xFF) && w.bits(37, 36) == ((desc >> 40) & 3));
    CHECK(w.bits(42, 38) == ((desc >> 42) & 0x1F));
    Instruction bad = s;
    bad.send.ind_desc_present[1] = true;   // its index field holds descriptor bits 44:42
    CHECK(((desc >> 42) & 7) != 0 && encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad.send.desc64 = desc & ~(uint64_t(7) << 42);
    bad.send.ind_desc_index[1] = 6;
    CHECK(round_trip(d, bad, w));
    CHECK(w.bit(35) && w.bits(40, 38) == 6);
    bad = s;
    bad.send.desc64 = uint64_t(1) << 47;
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = s;
    bad.atomic = true;   // bit 32 is EOT
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);
    bad = s;
    bad.send.desc = 1;   // SENDG has no 32-bit descriptor
    CHECK(encode(d, bad, w) == EncodeStatus::BadImmediate);
    bad = s;
    bad.send.ind_desc_present[0] = false;
    CHECK(encode(d, bad, w) == EncodeStatus::BadControl);   // an index without its descriptor
    // A null destination is told from r0 by bit 33.
    Instruction n = s;
    n.dst = plain(RegFile::Arf, arf::kNull);
    CHECK(round_trip(d, n, w));
    CHECK(!w.bit(33));
    // SENDG fields on a plain SEND, and SENDG before Xe3P.
    Instruction plain_send = base_send(Mnemonic::Send, 16);
    plain_send.dst = plain(RegFile::Grf, 1);
    plain_send.src[0] = plain(RegFile::Grf, 2);
    plain_send.src[1] = plain(RegFile::Arf, arf::kNull);
    plain_send.send.src0_len = 1;
    CHECK(encode(d, plain_send, w) == EncodeStatus::BadControl);
    CHECK(encode(default_device_traits(Generation::Xe3), s, w) == EncodeStatus::NotInGeneration);
  }
}

// --- Random round trips and hostile words ---------------------------------------------------------------------------------------------

const Type kTypes[] = {Type::UD, Type::D, Type::UW, Type::W, Type::F};

Instruction random_send(Rng& r, const DeviceTraits& d) {
  const Generation g = d.generation;
  Instruction i;
  const bool xe = g >= Generation::Gen12;
  const Mnemonic ops_old[] = {Mnemonic::Send, Mnemonic::Sendc};
  const Mnemonic ops_pre[] = {Mnemonic::Send, Mnemonic::Sendc, Mnemonic::Sends, Mnemonic::Sendsc};
  const Mnemonic ops_p[] = {Mnemonic::Send, Mnemonic::Sendc, Mnemonic::Sendg, Mnemonic::Sendgc};
  i.op = g == Generation::Xe3P ? ops_p[r.below(4)] : has_split_send_opcodes(g) ? ops_pre[r.below(4)] : ops_old[r.below(2)];
  const uint8_t sizes[] = {1, 2, 4, 8, 16, 32};
  i.exec_size = sizes[r.below(6)];
  i.no_mask = r.coin();
  i.pred_control = static_cast<uint8_t>(r.below(g >= Generation::Xe2 ? 4 : 14));
  i.pred_inv = r.coin();
  i.flag_nr = static_cast<uint8_t>(r.below(flag_register_count(g)));
  i.flag_subnr = static_cast<uint8_t>(r.below(2));
  i.debug = r.below(8) == 0;
  if (g <= Generation::Gen6) {
    i.compression = static_cast<uint8_t>(r.below(3));
    if (i.compression == 2) i.exec_size = 16;
  } else {
    i.channel_offset = static_cast<uint8_t>(g >= Generation::Xe2 ? 8 * r.below(4) : 4 * r.below(8));
  }
  if (xe) {
    i.swsb = static_cast<uint16_t>(r.below(g >= Generation::Xe2 ? 1024 : 256));
    i.atomic = r.coin();
  } else {
    i.thread_control = static_cast<uint8_t>(r.below(g == Generation::Gen11 ? 4 : 3));
    i.no_dd_check = r.coin();
    i.no_dd_clear = r.coin();
  }
  SendFields& m = i.send;
  m.sfid = static_cast<uint8_t>(r.below(16));
  m.eot = r.coin();
  const bool null_dst = r.below(4) == 0;
  const uint16_t limit = static_cast<uint16_t>(register_limit(g, d.registers_per_thread));
  if (xe) {
    i.dst = plain(null_dst ? RegFile::Arf : RegFile::Grf, null_dst ? 0 : static_cast<uint16_t>(r.below(limit)));
    i.src[0] = plain(RegFile::Grf, static_cast<uint16_t>(r.below(limit)));
    const bool s1null = r.coin();
    i.src[1] = plain(s1null ? RegFile::Arf : RegFile::Grf, s1null ? 0 : static_cast<uint16_t>(r.below(limit)));
    const bool sendg = i.op == Mnemonic::Sendg || i.op == Mnemonic::Sendgc;
    const bool gather = g >= Generation::Xe3 && r.below(5) == 0;
    if (gather) {
      i.src[0] = plain(RegFile::Arf, arf::kScalar);
      i.src[0].subnr = static_cast<uint8_t>(2 * r.below(32));
      i.src[1] = plain(RegFile::Arf, 0);
    }
    if (sendg) {
      i.atomic = false;
      m.desc64 = ((uint64_t(r.next()) << 32) | r.next()) & ((uint64_t(1) << 47) - 1);
      m.src0_len = static_cast<uint8_t>(r.below(32));
      if (!gather) m.src1_len = static_cast<uint8_t>(r.below(32));
      for (uint32_t k = 0; k < 2; ++k) {
        m.ind_desc_present[k] = r.coin();
        if (m.ind_desc_present[k]) m.ind_desc_index[k] = static_cast<uint8_t>(r.below(8));
      }
      if (m.ind_desc_present[1]) m.desc64 &= ~(uint64_t(7) << 42);
      return i;
    }
    m.desc_is_reg = r.coin();
    if (!m.desc_is_reg) m.desc = r.next() ^ (r.next() << 16);
    if (g <= Generation::Gen12_5) m.fusion_control = r.coin();
    if (r.coin()) {
      m.ex_desc_is_reg = true;
      m.ex_desc_subnr = static_cast<uint8_t>(4 * r.below(8));
      const bool ugm = g >= Generation::Xe2 && m.sfid == enums::kSfidUgm;
      m.ex_bso = ugm || (g >= Generation::Gen12_5 && r.coin());
      if (m.ex_bso && !gather) m.src1_len = static_cast<uint8_t>(r.below(32));
      if (g >= Generation::Xe2) {
        m.ex_desc_extra = r.next() & 0xFFF8F000u;
        if (!ugm) m.ex_desc_extra &= ~0x8000u;
      }
    } else {
      m.ex_desc = (r.next() << 11) | ((g >= Generation::Xe2 ? r.below(32) : r.below(16)) << 6);
      if (gather) m.ex_desc &= ~0x7FFu;
    }
    return i;
  }
  // Gen4 to Gen11.
  i.dst = null_dst ? null_operand(kTypes[r.below(5)]) : grf_dst(static_cast<uint16_t>(r.below(limit)), 0, kTypes[r.below(5)]);
  i.dst.hstride = static_cast<uint8_t>(1u << r.below(3));
  const Region regions[] = {Region{8, 8, 1}, kScalarRegion, Region{4, 4, 1}, Region{16, 8, 2}};
  i.src[0] = grf(static_cast<uint16_t>(r.below(limit)), 0, kTypes[r.below(5)], regions[r.below(4)]);
  if (g <= Generation::Gen5 && r.below(4) == 0) i.src[0] = null_operand();
  if (g == Generation::Gen6) {
    i.src[0].file = RegFile::Mrf;
    i.src[0].nr = static_cast<uint16_t>(r.below(16));
  }
  if (g <= Generation::Gen5) m.base_mrf = static_cast<uint8_t>(r.below(16));
  m.desc = r.next() & 0x7FFFFFFFu;
  if (g <= Generation::G45) m.desc &= ~0x0F000000u;
  if (g >= Generation::Gen7 && r.below(3) == 0) {
    m.desc_is_reg = true;
    m.desc = g == Generation::Gen9 ? (r.next() & 0x60000000u) : 0;
  }
  if (i.op == Mnemonic::Sends || i.op == Mnemonic::Sendsc) {
    i.dst.hstride = 1;
    i.dst.subnr = null_dst ? 0 : static_cast<uint8_t>(16 * r.below(2));
    i.src[0] = plain(RegFile::Grf, static_cast<uint16_t>(r.below(limit)));
    i.src[0].subnr = static_cast<uint8_t>(16 * r.below(2));
    const bool s1null = r.coin();
    i.src[1] = plain(s1null ? RegFile::Arf : RegFile::Grf, s1null ? 0 : static_cast<uint16_t>(r.below(limit)));
    if (r.coin()) {
      m.ex_desc_is_reg = true;
      m.ex_desc_subnr = static_cast<uint8_t>(4 * r.below(8));
    } else {
      m.ex_desc = r.next() & 0xFFFF03C0u;
    }
  } else if (g >= Generation::Gen9) {
    m.ex_desc = r.next() & 0xF00F0000u;
  }
  return i;
}

void check_stable(const DeviceTraits& d, const Word128& w) {
  Instruction a;
  if (decode(d, w, a) != DecodeStatus::Ok) return;
  Word128 again;
  if (encode(d, a, again) != EncodeStatus::Ok) return;
  Instruction b;
  CHECK(decode(d, again, b) == DecodeStatus::Ok);
  CHECK(a == b);
}

void test_round_trips_and_flips() {
  for (Generation g : kAll) {
    DeviceTraits d = default_device_traits(g);
    Rng r{0x2545F4914F6CDD1Dull + static_cast<uint64_t>(g) * 977};
    uint32_t ok = 0;
    for (uint32_t n = 0; n < 6000; ++n) {
      const Instruction i = random_send(r, d);
      Word128 w;
      const EncodeStatus es = encode(d, i, w);
      CHECK(es == EncodeStatus::Ok);
      if (es != EncodeStatus::Ok) {
        printf("  %s %s: %s\n", generation_info(g).name, mnemonic_name(i.op), encode_status_name(es));
        continue;
      }
      Instruction back;
      const DecodeStatus ds = decode(d, w, back);
      CHECK(ds == DecodeStatus::Ok);
      CHECK(back == i);
      if (ds != DecodeStatus::Ok || !(back == i)) {
        printf("  %s %s: decode %s dst %d src0 %d src1 %d send %d desc %d ex %d/%x/%x ctl %d %d %d\n", generation_info(g).name, mnemonic_name(i.op),
               decode_status_name(ds), back.dst == i.dst, back.src[0] == i.src[0], back.src[1] == i.src[1], back.send == i.send,
               back.send.desc == i.send.desc, back.send.ex_desc == i.send.ex_desc, back.send.ex_desc, i.send.ex_desc, back.swsb == i.swsb,
               back.atomic == i.atomic, back.pred_control == i.pred_control);
        continue;
      }
      Word128 again;
      CHECK(encode(d, back, again) == EncodeStatus::Ok && again == w);
      ++ok;
      if (n % 20 == 0) {
        for (uint32_t bit = 0; bit < 128; ++bit) {
          Word128 f = w;
          f.qw[bit >> 6] ^= uint64_t(1) << (bit & 63);
          check_stable(d, f);
        }
      }
    }
    CHECK(ok > 5000);
    // Random words with a SEND opcode.
    const Mnemonic sends[] = {Mnemonic::Send, Mnemonic::Sendc, Mnemonic::Sends, Mnemonic::Sendsc, Mnemonic::Sendg, Mnemonic::Sendgc};
    for (uint32_t n = 0; n < 20000; ++n) {
      const Optional<uint8_t> op = opcode_of(g, sends[r.below(6)]);
      if (!op.has_value()) continue;
      Word128 w;
      w.qw[0] = ((uint64_t(r.next()) << 32) | r.next());
      w.qw[1] = ((uint64_t(r.next()) << 32) | r.next());
      w.set_bits(6, 0, op.value());
      w.set_bits(29, 29, 0);
      check_stable(d, w);
    }
  }
}

// --- Builders -------------------------------------------------------------------------------------------------------------------------

void test_descriptors() {
  for (Generation g : kAll) {
    // Every length the fields hold, and nothing beyond.
    const uint32_t rmax = g <= Generation::G45 ? 15 : 16;
    for (uint32_t mlen = 0; mlen <= 16; ++mlen) {
      for (uint32_t rlen = 0; rlen <= 17; ++rlen) {
        const Descriptor want{static_cast<uint8_t>(mlen), static_cast<uint8_t>(rlen), g > Generation::G45 && (mlen & 1), 0x5A5Au};
        const Optional<uint32_t> v = make_descriptor(g, want);
        CHECK(v.has_value() == (mlen <= 15 && rlen <= rmax));
        if (v.has_value()) CHECK(parse_descriptor(g, v.value()) == want);
      }
    }
    CHECK(make_descriptor(g, Descriptor{1, 1, false, g <= Generation::G45 ? 0x10000u : 0x80000u}).has_value() == false);
    // Extended descriptors from Gen9.
    const Optional<uint32_t> ex = make_ex_descriptor(g, 3, 0x12345000u);
    CHECK(ex.has_value() == (g >= Generation::Gen9));
    if (ex.has_value()) CHECK(ex.value() == (0x12345000u | (3u << 6)) && ex_descriptor_length(g, ex.value()) == 3);
    if (g >= Generation::Gen9) {
      CHECK(make_ex_descriptor(g, 16, 0).has_value() == (g >= Generation::Xe2));
      CHECK(!make_ex_descriptor(g, 32, 0).has_value());
      CHECK(make_ex_descriptor(g, 0, 0x800).has_value() == (g >= Generation::Xe2));
    }
  }
  CHECK(make_descriptor(Generation::Gen9, Descriptor{4, 8, false, 0x40001}).value() == 0x08840001u);   // the golden sampler message
}

void test_build_send() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    SendRequest req;
    req.sfid = static_cast<uint8_t>(enums::kSfidSampler);
    req.desc = Descriptor{2, 4, g > Generation::G45, 0x123};
    req.payload.src0 = g == Generation::Gen6 ? Operand{} : grf(10, 0, Type::UD);
    if (g == Generation::Gen6) {
      req.payload.src0 = grf(2, 0, Type::UD);
      req.payload.src0.file = RegFile::Mrf;
    }
    req.response = grf_dst(20, 0, Type::UW);
    req.exec_size = 8;
    const Optional<Instruction> s = build_send(d, req);
    CHECK(s.has_value());
    if (!s.has_value()) continue;
    const Instruction& i = s.value();
    CHECK(i.op == Mnemonic::Send && i.send.sfid == enums::kSfidSampler && i.dst.nr == 20);
    const Optional<MessageLengths> l = message_lengths(g, i);
    CHECK(l.has_value() && l.value() == (MessageLengths{2, 0, 4}));
    // A second block: SENDS on Gen9 and Gen11, SEND from Gen12, nothing before Gen9.
    SendRequest two = req;
    two.payload.src1 = grf(30, 0, Type::UD);
    two.payload.ex_mlen = 3;
    const Optional<Instruction> t = build_send(d, two);
    CHECK(t.has_value() == (g >= Generation::Gen9));
    if (t.has_value()) {
      CHECK(t.value().op == (has_split_send_opcodes(g) ? Mnemonic::Sends : Mnemonic::Send));
      const Optional<MessageLengths> tl = message_lengths(g, t.value());
      CHECK(tl.has_value() && tl.value() == (MessageLengths{2, 3, 4}));
      Word128 w;
      Instruction back;
      CHECK(encode(d, t.value(), w) == EncodeStatus::Ok && decode(d, w, back) == DecodeStatus::Ok && back == t.value());
    }
    // No response: the destination becomes null; a response into a non-GRF is refused.
    SendRequest none = req;
    none.desc.rlen = 0;
    const Optional<Instruction> n = build_send(d, none);
    CHECK(n.has_value() && n.value().dst.file == RegFile::Arf && n.value().dst.nr == arf::kNull);
    SendRequest bad = req;
    bad.response = null_operand();
    CHECK(!build_send(d, bad).has_value());
    bad = req;
    bad.payload.ex_mlen = 1;   // an extended length without a second block
    CHECK(!build_send(d, bad).has_value());
    // SENDC.
    SendRequest c = req;
    c.conditional = true;
    CHECK(build_send(d, c).has_value() && build_send(d, c).value().op == Mnemonic::Sendc);
  }
  // A register descriptor has no lengths known before run time.
  Instruction reg = base_send(Mnemonic::Send, 8);
  reg.send.desc_is_reg = true;
  CHECK(!message_lengths(Generation::Gen9, reg).has_value());
  CHECK(!message_lengths(Generation::Gen9, Instruction{}).has_value());
}

void test_end_of_thread() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const uint16_t last = static_cast<uint16_t>(register_limit(g, d.registers_per_thread) - 1);
    Operand payload = grf(last, 0, Type::UD);
    if (g == Generation::Gen6) {
      payload = grf(1, 0, Type::UD);
      payload.file = RegFile::Mrf;
    }
    const Optional<Instruction> e = end_of_thread(d, payload);
    CHECK(e.has_value() == (g >= Generation::Gen6));
    if (!e.has_value()) continue;
    const Instruction& i = e.value();
    CHECK(i.send.eot && i.no_mask && i.dst.file == RegFile::Arf && i.dst.nr == arf::kNull);
    const Descriptor desc = parse_descriptor(g, i.send.desc);
    CHECK(desc.mlen == 1 && desc.rlen == 0 && !desc.header_present);
    // Thread spawner with "do not dereference URB" before Gen11, descriptor 0 on Gen11 and Gen12.0, the gateway from Gen12.5.
    if (g < Generation::Gen11) CHECK(i.send.sfid == enums::kSfidThreadSpawner && desc.function_control == 0x10);
    else if (g < Generation::Gen12_5) CHECK(i.send.sfid == enums::kSfidThreadSpawner && desc.function_control == 0);
    else CHECK(i.send.sfid == enums::kSfidMessageGateway && desc.function_control == 0);
    CHECK(i.exec_size == (g >= Generation::Xe2 ? 16 : 8));
    if (g == Generation::Gen9) CHECK(i.send.desc == 0x02000010u);
    // A payload outside the last 16 registers is refused (Gen7 and later).
    if (g >= Generation::Gen7) {
      CHECK(!end_of_thread(d, grf(10, 0, Type::UD)).has_value());
      Instruction moved = i;
      moved.src[0].nr = static_cast<uint16_t>(last - 15);
      CHECK(eot_payload_ok(d, moved));
      moved.src[0].nr = static_cast<uint16_t>(last - 16);
      CHECK(!eot_payload_ok(d, moved));
    }
  }
  // SENDG: the gateway's "signal EOT" (descriptor 0), source 0 length 1.
  const DeviceTraits p = default_device_traits(Generation::Xe3P);
  const Optional<Instruction> eg = end_of_thread(p, grf(255, 0, Type::UD), true);
  CHECK(eg.has_value() && eg.value().op == Mnemonic::Sendg && eg.value().send.desc64 == 0 && eg.value().send.src0_len == 1);
  CHECK(!end_of_thread(default_device_traits(Generation::Xe3), grf(127, 0, Type::UD), true).has_value());
  // Xe3 with fewer registers: the last 16 of the kernel's count.
  DeviceTraits x3 = default_device_traits(Generation::Xe3);
  x3.registers_per_thread = 96;
  CHECK(end_of_thread(x3, grf(95, 0, Type::UD)).has_value());
  CHECK(!end_of_thread(x3, grf(127, 0, Type::UD)).has_value());
  // An EOT payload whose second block lies too low.
  Instruction s = base_send(Mnemonic::Send, 16);
  s.dst = plain(RegFile::Arf, 0);
  s.src[0] = plain(RegFile::Grf, 120);
  s.src[1] = plain(RegFile::Grf, 50);
  s.send.eot = true;
  s.send.desc = make_descriptor(Generation::Gen12, Descriptor{2, 0, false, 0}).value();
  s.send.ex_desc = make_ex_descriptor(Generation::Gen12, 2, 0).value();
  CHECK(!eot_payload_ok(default_device_traits(Generation::Gen12), s));
  s.src[1].nr = 125;
  CHECK(eot_payload_ok(default_device_traits(Generation::Gen12), s));
  s.src[1].nr = 127;   // two registers from r127 run past the end
  CHECK(!eot_payload_ok(default_device_traits(Generation::Gen12), s));
}

void test_r0_header() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const Operand h = grf(5, 0, Type::UD);
    const Optional<Instruction> c = copy_r0_header(d, h);
    CHECK(c.has_value() && c.value().op == Mnemonic::Mov && c.value().no_mask && c.value().src[0].nr == 0 && c.value().dst.nr == 5);
    CHECK(c.has_value() && c.value().exec_size == grf_bytes(g) / 4);
    CHECK(zero_header(d, h).has_value() == (g >= Generation::Gen11));
    const Optional<Instruction> s = set_header_dword(d, h, 2, 0xABCD);
    CHECK(s.has_value() && s.value().dst.subnr == 8 && s.value().exec_size == 1 && s.value().src[0].imm == 0xABCD);
    CHECK(!set_header_dword(d, h, grf_bytes(g) / 4, 0).has_value());
    const Optional<Instruction> m = mask_header_dword(d, h, r0::kScratchDword, r0::kScratchPointerMask);
    CHECK(m.has_value() && m.value().op == Mnemonic::And && m.value().src[1].imm == 0xFFFFFC00u && m.value().src[0].subnr == 20);
    Operand mrf = grf(3, 0, Type::UD);
    mrf.file = RegFile::Mrf;
    CHECK(copy_r0_header(d, mrf).has_value() == has_message_registers(g));
    CHECK(!mask_header_dword(d, mrf, 0, 1).has_value());   // an MRF cannot be read
    Operand sub = h;
    sub.subnr = 4;
    CHECK(!copy_r0_header(d, sub).has_value());
  }
  CHECK(r0::kSamplerStatePointerMask == 0xFFFFFFE0u && r0::kFftidMask == 0x3FFu && r0::kFftidMaskGen4Gs == 0xFFu);
}

}  // namespace

int main() {
  test_legacy_positions();
  test_gen9_positions();
  test_xe_positions();
  test_round_trips_and_flips();
  test_descriptors();
  test_build_send();
  test_end_of_thread();
  test_r0_header();
  if (g_failed) {
    printf("IntelEuSendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuSendTest: all passed\n");
  return 0;
}
