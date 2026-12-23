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

// Host test of the VME and CRE messages (docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 3, ExecutionUnitIsa.Vme.md; B6, G15):
//   - every descriptor of the Media 3.1 table rebuilt with its SFID, the Gen7 QP index formula for every QP, the stream-mode lengths of
//     the Vme companion's message structure table, every refusal, every valid message and random and bit-flipped descriptors through the
//     parser;
//   - the generated field layout: field counts, positions written out by hand from the companion and Media 3.3/3.4, every field inside
//     its block's registers on every generation, every field written and read back in an image, split and array fields, refusals;
//   - the EU code of a field write run on a small interpreter against the CPU-side write, the message start code, SENDs encoded and
//     decoded, the Gen6/Gen7 result fields and the Gen6 vector conversion.
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuVme.hpp"

using namespace hardware::intel_eu;
namespace mt = hardware::intel_eu::media_tables;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Op = VmeOperation;
using Stream = VmeStreamMode;

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const Generation kCompanion[] = {Generation::Gen7_5, Generation::Gen8, Generation::Gen9};
const VmeBlock kBlocks[] = {VmeBlock::UniInput, VmeBlock::ImeInput, VmeBlock::SicInput, VmeBlock::FbrInput,
                            VmeBlock::IdmInput, VmeBlock::UniOutput, VmeBlock::ImeOutput, VmeBlock::IdmOutput};

uint64_t g_seed = 0x243F6A8885A308D3ull;
uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}

VmeMessage msg(Op op, uint8_t bti = 0, Stream stream = Stream::None, bool dual = false, uint8_t qp = 0) {
  VmeMessage m;
  m.op = op;
  m.binding_table_index = bti;
  m.stream = stream;
  m.dual_record = dual;
  m.qp = qp;
  return m;
}

uint32_t full(Generation g, const VmeMessage& m) {
  const Optional<Descriptor> d = vme_descriptor(g, m);
  if (!d.has_value()) return 0xFFFFFFFFu;
  return make_descriptor(g, d.value()).value();
}

uint8_t sfid(Generation g, const VmeMessage& m) {
  const Optional<VmeRoute> r = vme_route(g, m);
  return r.has_value() ? r.value().sfid : 0xFF;
}

void test_descriptors() {
  struct Row { Generation g; VmeMessage m; uint32_t desc; uint8_t sfid; };
  const Row rows[] = {
      {Generation::Gen6, msg(Op::Intra), 0x08184000u, 8},
      {Generation::Gen6, msg(Op::Mixed), 0x08486000u, 8},
      {Generation::Gen7, msg(Op::Intra), 0x0A184000u, 8},
      {Generation::Gen7, msg(Op::Mixed), 0x0A686000u, 8},
      {Generation::Gen7_5, msg(Op::Ime), 0x0A784000u, 8},
      {Generation::Gen7_5, msg(Op::Sic), 0x0E782000u, 13},
      {Generation::Gen7_5, msg(Op::Fbr), 0x0E786000u, 13},
      {Generation::Gen8, msg(Op::Ime), 0x0C784000u, 8},
      {Generation::Gen8, msg(Op::Sic), 0x10782000u, 13},
      {Generation::Gen8, msg(Op::Fbr), 0x10786000u, 13},
      {Generation::Gen9, msg(Op::Ime), 0x0C784000u, 8},
      {Generation::Gen9, msg(Op::Sic), 0x10782000u, 13},
      {Generation::Gen9, msg(Op::Fbr), 0x10786000u, 13},
      {Generation::Gen8, msg(Op::Idm, 3), 0x0B080003u, 8},
      {Generation::Gen9, msg(Op::Idm, 0x40), 0x0B080040u, 8},
  };
  for (const Row& r : rows) {
    CHECK(full(r.g, r.m) == r.desc);
    CHECK(sfid(r.g, r.m) == r.sfid);
    VmeMessage b = r.m;
    b.binding_table_index = 0x5A;
    CHECK(full(r.g, b) == ((r.desc & ~0xFFu) | 0x5Au));
  }
  // Gen7: ((QP & 0x38) << 5) + ((QP & 6) << 10) added to the descriptor, for every QP.
  for (uint8_t qp = 0; qp <= 51; ++qp) {
    const uint32_t lut = ((qp & 0x38u) << 5) + ((qp & 6u) << 10);
    CHECK(full(Generation::Gen7, msg(Op::Intra, 0, Stream::None, false, qp)) == 0x0A184000u + lut);
    CHECK(full(Generation::Gen7, msg(Op::Mixed, 0, Stream::None, false, qp)) == 0x0A686000u + lut);
  }
  // IME stream modes (bits 16:15) and their lengths: input 2, 4 with stream-in, 6 with stream-in and dual record; response 7, 9, 11.
  for (Generation g : kCompanion) {
    const uint32_t uni = vme_universal_registers(g).value();
    for (uint32_t s = 0; s < 4; ++s) {
      for (bool dual : {false, true}) {
        const VmeMessage m = msg(Op::Ime, 0, static_cast<Stream>(s), dual);
        const Optional<Descriptor> d = vme_descriptor(g, m);
        CHECK(d.has_value());
        if (!d.has_value()) continue;
        const bool in = s >= 2, out = s == 1 || s == 3;
        CHECK(d.value().mlen == uni + (in ? (dual ? 6 : 4) : 2));
        CHECK(d.value().rlen == (out ? (dual ? 11 : 9) : 7));
        CHECK(((d.value().function_control >> 15) & 3u) == s && d.value().header_present);
      }
    }
  }
  CHECK(vme_universal_registers(Generation::Gen7_5).value() == 3 && vme_universal_registers(Generation::Gen9).value() == 4);
  CHECK(!vme_universal_registers(Generation::Gen7).has_value() && !vme_universal_registers(Generation::Gen11).has_value());
}

void test_refusals() {
  for (Generation g : kAll) {
    const bool vme = g >= Generation::Gen6 && g <= Generation::Gen9;
    const bool legacy = g == Generation::Gen6 || g == Generation::Gen7;
    CHECK(vme_route(g, msg(Op::Intra)).has_value() == legacy);
    CHECK(vme_route(g, msg(Op::Mixed)).has_value() == legacy);
    CHECK(!vme_route(g, msg(Op::Inter)).has_value());   // no lengths in the document
    CHECK(vme_route(g, msg(Op::Ime)).has_value() == (vme && !legacy));
    CHECK(vme_route(g, msg(Op::Sic)).has_value() == (vme && !legacy));
    CHECK(vme_route(g, msg(Op::Fbr)).has_value() == (vme && !legacy));
    CHECK(vme_route(g, msg(Op::Idm)).has_value() == (g == Generation::Gen8 || g == Generation::Gen9));
    CHECK(vme_route(g, msg(Op::Intra, 0, Stream::None, false, 10)).has_value() == (g == Generation::Gen7));
  }
  CHECK(!vme_route(Generation::Gen7, msg(Op::Intra, 0, Stream::None, false, 52)).has_value());
  CHECK(!vme_route(Generation::Gen8, msg(Op::Sic, 0, Stream::StreamIn)).has_value());
  CHECK(!vme_route(Generation::Gen8, msg(Op::Fbr, 0, Stream::None, true)).has_value());
  CHECK(!vme_route(Generation::Gen7, msg(Op::Mixed, 0, Stream::StreamOut)).has_value());
  CHECK(!vme_route(Generation::Gen8, msg(Op::Ime, 0, static_cast<Stream>(4))).has_value());
  CHECK(!vme_route(Generation::Gen8, msg(static_cast<Op>(9))).has_value());
}

void test_parser() {
  // Every valid message of every generation through the parser.
  uint32_t valid = 0;
  for (Generation g : kAll) {
    for (uint32_t op = 0; op < 7; ++op) {
      for (uint32_t s = 0; s < 4; ++s) {
        for (bool dual : {false, true}) {
          for (uint8_t qp : {uint8_t(0), uint8_t(18), uint8_t(50)}) {
            for (uint8_t bti : {uint8_t(0), uint8_t(0x81)}) {
              const VmeMessage m = msg(static_cast<Op>(op), bti, static_cast<Stream>(s), dual, qp);
              const Optional<Descriptor> d = vme_descriptor(g, m);
              if (!d.has_value()) continue;
              ++valid;
              const Optional<VmeMessage> p = parse_vme_descriptor(g, sfid(g, m), make_descriptor(g, d.value()).value());
              CHECK(p.has_value());
              if (!p.has_value()) continue;
              VmeMessage want = m;
              // Dual record shows only where it lengthens the message.
              if (!(s >= 1 && dual)) want.dual_record = false;
              CHECK(p.value() == want);
              CHECK(!parse_vme_descriptor(g, sfid(g, m) == 8 ? 13 : 8, make_descriptor(g, d.value()).value()).has_value());
            }
          }
        }
      }
    }
  }
  // Gen6: 2 ops x 2 indices; Gen7: 2 x 3 QPs x 2; Gen7.5: IME 4 streams x 2 x 2, SIC 2, FBR 2; Gen8 and Gen9: the same and IDM 2.
  CHECK(valid == 4 + 12 + 20 + 22 + 22);
  // Odd QPs come back as the even QP of their cost set.
  const Optional<VmeMessage> odd = parse_vme_descriptor(Generation::Gen7, 8, full(Generation::Gen7, msg(Op::Intra, 0, Stream::None, false, 51)));
  CHECK(odd.has_value() && odd.value().qp == 50);
  // QP index entries 6 (sets 2, 3) and 7 select QP 52 and above: refused.
  CHECK(!parse_vme_descriptor(Generation::Gen7, 8, 0x0A184000u | (6u << 8) | (2u << 11)).has_value());
  CHECK(!parse_vme_descriptor(Generation::Gen7, 8, 0x0A184000u | (7u << 8)).has_value());
  // Random and bit-flipped descriptors: whatever parses rebuilds to the same descriptor.
  for (Generation g : kAll) {
    for (uint32_t i = 0; i < 20000; ++i) {
      uint32_t v = rnd() | (rnd() << 16);
      if (i % 2) v = full(g, msg(i % 4 ? Op::Ime : Op::Sic, static_cast<uint8_t>(i))) ^ (1u << (rnd() % 32));
      for (uint8_t sf : {uint8_t(8), uint8_t(13), uint8_t(4)}) {
        const Optional<VmeMessage> p = parse_vme_descriptor(g, sf, v);
        if (!p.has_value()) continue;
        CHECK(sfid(g, p.value()) == sf);
        const Optional<Descriptor> again = vme_descriptor(g, p.value());
        CHECK(again.has_value() && again.value() == parse_descriptor(g, v));
      }
    }
  }
}

// Positions written out by hand from the Vme companion and Media 3.3/3.4.
struct Where { uint8_t reg, byte, bytes, low, width; };
bool at(Generation g, VmeBlock b, uint16_t f, Where w) {
  const Optional<VmeLocation> l = vme_field_location(g, b, f);
  if (!l.has_value() || l.value().parts != 1 || l.value().array_registers != 0) return false;
  const mt::VmePart& p = l.value().part[0];
  return p.reg == w.reg && p.byte == w.byte && p.bytes == w.bytes && p.low == w.low && p.width == w.width;
}
template <class F> uint16_t idx(F f) { return static_cast<uint16_t>(f); }

void test_tables() {
  CHECK(mt::kVmeUniInputCount == 147 && mt::kVmeImeInputCount == 136 && mt::kVmeSicInputCount == 125 && mt::kVmeFbrInputCount == 64 &&
        mt::kVmeIdmInputCount == 16 && mt::kVmeUniOutputCount == 41 && mt::kVmeImeOutputCount == 109 && mt::kVmeIdmOutputCount == 256);
  CHECK(vme_field_count(VmeBlock::UniInput) == 147 && vme_field_count(VmeBlock::IdmOutput) == 256);
  CHECK(strcmp(vme_field_name(VmeBlock::UniInput, idx(VmeUniInput::RefW)), "RefW") == 0);
  CHECK(strcmp(vme_field_name(VmeBlock::UniInput, idx(VmeUniInput::Blk0RefID_FwdBlk0RefID)), "Blk0RefID_FwdBlk0RefID") == 0);
  CHECK(strcmp(vme_field_name(VmeBlock::UniInput, 147), "") == 0);
  const VmeBlock U = VmeBlock::UniInput;
  for (Generation g : kCompanion) {
    CHECK(at(g, U, idx(VmeUniInput::Ref0X), {0, 0, 2, 0, 16}));
    CHECK(at(g, U, idx(VmeUniInput::Ref1Y), {0, 6, 2, 0, 16}));
    CHECK(at(g, U, idx(VmeUniInput::SrcX), {0, 8, 2, 0, 16}));
    CHECK(at(g, U, idx(VmeUniInput::SrcY), {0, 10, 2, 0, 16}));
    CHECK(at(g, U, idx(VmeUniInput::SubPelMode), {0, 13, 1, 4, 2}));
    CHECK(at(g, U, idx(VmeUniInput::BMEDisableFBR), {0, 14, 1, 2, 1}));   // Media 3.3: bit 18 of DW3
    CHECK(at(g, U, idx(VmeUniInput::RefW), {0, 22, 1, 0, 8}));
    CHECK(at(g, U, idx(VmeUniInput::RefH), {0, 23, 1, 0, 8}));
    CHECK(at(g, U, idx(VmeUniInput::AdaptiveEn), {1, 0, 1, 1, 1}));        // Media 3.4: M1 bit 1
    CHECK(at(g, U, idx(VmeUniInput::MaxNumMVs), {1, 4, 1, 0, 8}));
    CHECK(at(g, U, idx(VmeUniInput::LenSP), {1, 8, 1, 0, 8}));
    CHECK(at(g, U, idx(VmeUniInput::MaxNumSU), {1, 9, 1, 0, 8}));
    CHECK(at(g, U, idx(VmeUniInput::StartCenter1Y), {1, 11, 1, 4, 4}));
    CHECK(at(g, VmeBlock::ImeInput, idx(VmeImeInput::IMESearchPathDelta0), {0, 0, 1, 0, 8}));
    CHECK(at(g, VmeBlock::UniOutput, idx(VmeUniOutput::InterMbMode), {0, 0, 1, 0, 2}));
    CHECK(at(g, VmeBlock::UniOutput, idx(VmeUniOutput::BestInterDistortion), {0, 8, 2, 0, 16}));
    CHECK(at(g, VmeBlock::UniOutput, idx(VmeUniOutput::BestIntraDistortion), {0, 12, 2, 0, 16}));
    CHECK(at(g, VmeBlock::UniOutput, idx(VmeUniOutput::BwdBlk3RefID), {6, 3, 1, 4, 4}));
    const Optional<VmeLocation> mvs = vme_field_location(g, VmeBlock::UniOutput, idx(VmeUniOutput::Mvs));
    CHECK(mvs.has_value() && mvs.value().array_registers == 4 && mvs.value().part[0].reg == 1);
    const Optional<VmeLocation> dist = vme_field_location(g, VmeBlock::UniOutput, idx(VmeUniOutput::InterDistortion));
    CHECK(dist.has_value() && dist.value().array_registers == 1 && dist.value().part[0].reg == 5);
  }
  // Differences between the generations.
  CHECK(at(Generation::Gen9, U, idx(VmeUniInput::BiWeight), {1, 6, 1, 0, 6}));
  CHECK(at(Generation::Gen8, U, idx(VmeUniInput::BiWeight), {1, 6, 1, 0, 8}));
  CHECK(at(Generation::Gen7_5, U, idx(VmeUniInput::BiWeight), {1, 6, 1, 0, 8}));
  CHECK(at(Generation::Gen9, U, idx(VmeUniInput::RefPixelOffset), {1, 1, 1, 0, 8}));
  CHECK(!vme_field_location(Generation::Gen8, U, idx(VmeUniInput::RefPixelOffset)).has_value());
  CHECK(at(Generation::Gen7_5, U, idx(VmeUniInput::CostCenter0X), {1, 16, 4, 0, 16}));
  CHECK(at(Generation::Gen7_5, U, idx(VmeUniInput::CostCenter0Y), {1, 16, 4, 16, 16}));
  CHECK(!vme_field_location(Generation::Gen9, U, idx(VmeUniInput::CostCenter0X)).has_value());
  CHECK(at(Generation::Gen7_5, U, idx(VmeUniInput::BiDirMask), {1, 7, 1, 4, 1}));
  CHECK(!vme_field_location(Generation::Gen7_5, U, idx(VmeUniInput::DisableFieldCacheAllocation)).has_value());
  CHECK(at(Generation::Gen9, VmeBlock::IdmOutput, idx(VmeIdmOutput::DistortionMeshBlock15_SearchPoint15), {15, 30, 2, 0, 16}));
  CHECK(!vme_field_location(Generation::Gen7_5, VmeBlock::IdmOutput, idx(VmeIdmOutput::DistortionMeshBlock0_SearchPoint0)).has_value());
  const Optional<VmeLocation> split = vme_field_location(Generation::Gen9, VmeBlock::UniOutput, idx(VmeUniOutput::SumInterDistL1));
  CHECK(split.has_value() && split.value().parts == 2);
  if (split.has_value()) {
    const mt::VmePart& a = split.value().part[0];
    const mt::VmePart& b = split.value().part[1];
    CHECK(a.reg == 6 && a.byte == 18 && a.bytes == 2 && a.width == 16 && a.value_low == 0);
    CHECK(b.reg == 0 && b.byte == 6 && b.bytes == 2 && b.low == 0 && b.width == 10 && b.value_low == 16);
  }
  CHECK(!vme_field_location(Generation::Gen7_5, VmeBlock::UniOutput, idx(VmeUniOutput::SumInterDistL1)).has_value());
  for (Generation g : {Generation::Gen6, Generation::Gen7, Generation::Gen11}) CHECK(!vme_field_location(g, U, 0).has_value());
  CHECK(!vme_field_location(Generation::Gen9, U, 147).has_value());

  // Every field lies inside its block on every generation: the generated layout agrees with the message structure table.
  for (Generation g : kCompanion) {
    const uint32_t uni = vme_universal_registers(g).value();
    const uint32_t limits[8] = {uni, 6, 4, 4, 1, 7, 11, 16};
    for (uint32_t b = 0; b < 8; ++b) {
      uint32_t present = 0;
      for (uint32_t f = 0; f < vme_field_count(kBlocks[b]); ++f) {
        const Optional<VmeLocation> l = vme_field_location(g, kBlocks[b], static_cast<uint16_t>(f));
        if (!l.has_value()) continue;
        ++present;
        const VmeLocation& v = l.value();
        for (uint32_t p = 0; p < v.parts; ++p) {
          const mt::VmePart& q = v.part[p];
          // One exception in the companion: the universal input's `Rec1_16x16_RefID` names r4 byte 18, past the universal input
          // (an accessor of the header that reaches into the IME input; see the status file's open gaps).
          const bool reaches_out = kBlocks[b] == VmeBlock::UniInput && f == idx(VmeUniInput::Rec1_16x16_RefID);
          CHECK(reaches_out ? q.reg == 4 : q.reg + (v.array_registers ? v.array_registers : 1u) <= limits[b]);
          CHECK(q.byte % q.bytes == 0 && q.byte + q.bytes <= 32 && q.low + q.width <= 8u * q.bytes);
        }
      }
      CHECK((present == 0) == ((b == 4 || b == 7) && g == Generation::Gen7_5));   // IDM: Gen8 and Gen9 only
    }
  }
}

void test_image_access() {
  const Generation g = Generation::Gen9;
  uint8_t img[32 * 11] = {};
  CHECK(vme_write(g, VmeUniInput::SubPelMode, ByteView(img), 3));
  CHECK(img[13] == 0x30);
  CHECK(vme_write(g, VmeUniInput::SrcY, ByteView(img), 0x1234));
  CHECK(img[10] == 0x34 && img[11] == 0x12);
  CHECK(!vme_write(g, VmeUniInput::SubPelMode, ByteView(img), 4));
  CHECK(!vme_write(g, VmeUniInput::SubPelMode, ByteView(img).first(13), 1));
  CHECK(!vme_read(g, VmeUniInput::RefH, ConstByteView(img).first(23)).has_value());
  CHECK(vme_read(g, VmeUniInput::VmeModes, ConstByteView(img)).value() == 0x30);   // the whole byte holds SubPelMode
  CHECK(!vme_write(g, VmeUniInput::SubPelMode, ByteView(img), 1, 1));   // an element of a scalar field
  CHECK(!vme_write(Generation::Gen8, VmeUniInput::RefPixelOffset, ByteView(img), 1));
  // Arrays: Mvs, 64 words in r1 to r4.
  uint8_t out[32 * 7] = {};
  CHECK(vme_write(g, VmeUniOutput::Mvs, ByteView(out), 0xFFFE, 63));
  CHECK(out[4 * 32 + 30] == 0xFE && out[4 * 32 + 31] == 0xFF);
  CHECK(vme_write(g, VmeUniOutput::Mvs, ByteView(out), 7, 16));
  CHECK(out[2 * 32] == 7);
  CHECK(!vme_write(g, VmeUniOutput::Mvs, ByteView(out), 1, 64));
  CHECK(!vme_write(g, VmeUniOutput::Mvs, ByteView(out), 0x10000, 0));
  CHECK(vme_read(g, VmeUniOutput::Mvs, ConstByteView(out), 63).value() == 0xFFFE);
  CHECK(!vme_read(g, VmeUniOutput::Mvs, ConstByteView(out).first(4 * 32 + 31), 63).has_value());
  // The split field: bits 15:0 in r6 bytes 18-19, bits 25:16 in r0 bytes 6-7 bits 9:0.
  out[7] = 0xFC;
  CHECK(vme_write(g, VmeUniOutput::SumInterDistL1, ByteView(out), 0x2ABCDEF));
  CHECK(out[6 * 32 + 18] == 0xEF && out[6 * 32 + 19] == 0xCD && out[6] == 0xAB && out[7] == (0xFC | 0x02));
  CHECK(vme_read(g, VmeUniOutput::SumInterDistL1, ConstByteView(out)).value() == 0x2ABCDEFu);
  CHECK(!vme_write(g, VmeUniOutput::SumInterDistL1, ByteView(out), 0x4000000));

  // Every field of every block and generation: a value written reads back, and clearing it in an image of ones leaves zero.
  for (Generation gen : kCompanion) {
    for (VmeBlock b : kBlocks) {
      for (uint32_t f = 0; f < vme_field_count(b); ++f) {
        const Optional<VmeLocation> l = vme_field_location(gen, b, static_cast<uint16_t>(f));
        if (!l.has_value()) {
          uint8_t z[32 * 16] = {};
          CHECK(!vme_write_field(gen, b, static_cast<uint16_t>(f), ByteView(z), 0));
          CHECK(!vme_read_field(gen, b, static_cast<uint16_t>(f), ConstByteView(z)).has_value());
          continue;
        }
        uint32_t width = 0;
        for (uint32_t p = 0; p < l.value().parts; ++p) width += l.value().part[p].width;
        const uint32_t mask = width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u;
        const uint32_t elements = l.value().array_registers ? l.value().array_registers * 16u : 1u;
        const uint32_t e = rnd() % elements;
        uint8_t z[32 * 16] = {};
        const uint32_t v = rnd() & mask;
        CHECK(vme_write_field(gen, b, static_cast<uint16_t>(f), ByteView(z), v, e));
        const Optional<uint32_t> back = vme_read_field(gen, b, static_cast<uint16_t>(f), ConstByteView(z), e);
        CHECK(back.has_value() && back.value() == v);
        uint8_t ones[32 * 16];
        memset(ones, 0xFF, sizeof(ones));
        CHECK(vme_write_field(gen, b, static_cast<uint16_t>(f), ByteView(ones), 0, e));
        CHECK(vme_read_field(gen, b, static_cast<uint16_t>(f), ConstByteView(ones), e).value() == 0);
        uint32_t cleared = 0;
        for (uint8_t byte : ones) cleared += static_cast<uint32_t>(__builtin_popcount(uint8_t(~byte)));
        CHECK(cleared == width);
        if (mask != 0xFFFFFFFFu) CHECK(!vme_write_field(gen, b, static_cast<uint16_t>(f), ByteView(z), mask + 1u, e));
      }
    }
  }
}

// A small interpreter of the one-channel MOV, AND and OR on UD doublewords that the field code emits.
struct Machine {
  uint32_t grf[128][8] = {};
  bool run(const InstructionSequence& s) {
    for (const Instruction& i : s.view()) {
      if (i.exec_size == 1) {
        if (i.dst.file != RegFile::Grf || i.dst.type != Type::UD || (i.dst.subnr & 3u)) return false;
        auto src = [&](const Operand& o) -> uint32_t {
          return o.file == RegFile::Immediate ? static_cast<uint32_t>(o.imm) : grf[o.nr][o.subnr / 4];
        };
        uint32_t& d = grf[i.dst.nr][i.dst.subnr / 4];
        if (i.op == Mnemonic::Mov) d = src(i.src[0]);
        else if (i.op == Mnemonic::And) d = src(i.src[0]) & src(i.src[1]);
        else if (i.op == Mnemonic::Or) d = src(i.src[0]) | src(i.src[1]);
        else return false;
      } else if (i.op == Mnemonic::Mov && i.exec_size == 8 && i.src[0].file == RegFile::Immediate) {
        for (uint32_t c = 0; c < 8; ++c) grf[i.dst.nr][c] = static_cast<uint32_t>(i.src[0].imm);
      } else {
        return false;
      }
    }
    return true;
  }
  ConstByteView bytes(uint32_t first) const {
    return ConstByteView(reinterpret_cast<const uint8_t*>(&grf[first][0]), (128 - first) * 32u);   // host test: little-endian dwords
  }
};

void test_field_code() {
  for (Generation g : kCompanion) {
    const DeviceTraits d = default_device_traits(g);
    for (VmeBlock b : kBlocks) {
      for (uint32_t f = 0; f < vme_field_count(b); ++f) {
        const Optional<VmeLocation> l = vme_field_location(g, b, static_cast<uint16_t>(f));
        const Operand base = grf(20, 0, Type::UD);
        if (!l.has_value()) {
          CHECK(!vme_field_code(d, b, static_cast<uint16_t>(f), base, immediate(Type::UD, 0)).has_value());
          continue;
        }
        if (l.value().array_registers) {
          CHECK(!vme_field_code(d, b, static_cast<uint16_t>(f), base, immediate(Type::UD, 0)).has_value());
          continue;
        }
        uint32_t width = 0;
        for (uint32_t p = 0; p < l.value().parts; ++p) width += l.value().part[p].width;
        const uint32_t mask = width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u;
        Machine m;
        for (uint32_t r = 0; r < 16; ++r)
          for (uint32_t c = 0; c < 8; ++c) m.grf[20 + r][c] = rnd() | (rnd() << 16);
        uint8_t want[32 * 16];
        memcpy(want, &m.grf[20][0], sizeof(want));
        const uint32_t v = rnd() & mask;
        CHECK(vme_write_field(g, b, static_cast<uint16_t>(f), ByteView(want), v));
        const Optional<InstructionSequence> s = vme_field_code(d, b, static_cast<uint16_t>(f), base, immediate(Type::UD, v));
        CHECK(s.has_value());
        if (!s.has_value()) continue;
        CHECK(m.run(s.value()));
        CHECK(ConstByteView(want).equals(m.bytes(20).first(sizeof(want))));
        if (mask != 0xFFFFFFFFu) CHECK(!vme_field_code(d, b, static_cast<uint16_t>(f), base, immediate(Type::UD, mask + 1u)).has_value());
      }
    }
    // Immediates only: a GRF value is refused (no field of the companion fills a whole doubleword, which a MOV could take).
    CHECK(!vme_code(d, VmeImeInput::IMESearchPathDelta0, grf(20, 0, Type::UD), grf(5, 4, Type::UD)).has_value());
    CHECK(!vme_code(d, VmeUniInput::RefW, grf(20, 0, Type::UD), immediate(Type::UW, 1)).has_value());
    Operand mrf = grf(2, 0, Type::UD);
    mrf.file = RegFile::Mrf;
    CHECK(!vme_code(d, VmeUniInput::RefW, mrf, immediate(Type::UD, 0x30)).has_value());
    CHECK(!vme_code(d, VmeUniInput::RefW, grf(20, 4, Type::UD), immediate(Type::UD, 0x30)).has_value());
    // A zero value of a field needs only the AND; RefW (byte 22) is bits 23:16 of r0 DW5.
    const Optional<InstructionSequence> z = vme_code(d, VmeUniInput::RefW, grf(20, 0, Type::UD), immediate(Type::UD, 0));
    CHECK(z.has_value() && z.value().count == 1 && z.value().items[0].op == Mnemonic::And && z.value().items[0].dst.subnr == 20 &&
          z.value().items[0].src[1].imm == 0xFF00FFFFu);
    const Optional<InstructionSequence> w = vme_code(d, VmeUniInput::RefW, grf(20, 0, Type::UD), immediate(Type::UD, 0x30));
    CHECK(w.has_value() && w.value().count == 2 && w.value().items[1].op == Mnemonic::Or && w.value().items[1].src[1].imm == 0x00300000u);
  }
  // No field of the generated tables fills a whole doubleword.
  for (Generation g : kCompanion)
    for (VmeBlock b : kBlocks)
      for (uint32_t f = 0; f < vme_field_count(b); ++f) {
        const Optional<VmeLocation> l = vme_field_location(g, b, static_cast<uint16_t>(f));
        if (l.has_value() && !l.value().array_registers) CHECK(l.value().parts == 2 || l.value().part[0].width < 32);
      }
}

void test_start_code_and_sends() {
  for (Generation g : {Generation::Gen6, Generation::Gen7, Generation::Gen7_5, Generation::Gen8, Generation::Gen9}) {
    const DeviceTraits d = default_device_traits(g);
    Operand base = grf(30, 0, Type::UD);
    if (g == Generation::Gen6) base = grf(2, 0, Type::UD), base.file = RegFile::Mrf;
    const Optional<InstructionSequence> s = vme_message_start_code(d, base, 5);
    CHECK(s.has_value() && s.value().count == 6);
    if (s.has_value()) {
      const Instruction& a = s.value().items[5];
      CHECK(a.op == Mnemonic::And && a.dst.nr == base.nr && a.dst.subnr == 20 && a.src[0].nr == 0 && a.src[0].subnr == 20 && a.src[1].imm == 0xFF);
      if (g != Generation::Gen6) {
        Machine m;
        for (uint32_t r = 30; r < 35; ++r)
          for (uint32_t c = 0; c < 8; ++c) m.grf[r][c] = 0xA5A5A5A5u;
        m.grf[0][5] = 0x12345678u;
        CHECK(m.run(s.value()));
        CHECK(m.grf[30][5] == 0x78 && m.grf[34][7] == 0 && m.grf[30][0] == 0);
      }
    }
    CHECK(!vme_message_start_code(d, base, 6).has_value());
    CHECK(!vme_message_start_code(d, base, 0).has_value());
    CHECK(!vme_message_start_code(d, grf(30, 4, Type::UD), 1).has_value());

    VmeSend send;
    send.message = g <= Generation::Gen7 ? msg(Op::Mixed) : msg(Op::Ime, 2, Stream::StreamOut);
    send.payload = base;
    send.response = grf_dst(60, 0, Type::UD);
    const Optional<Instruction> inst = build_vme_send(d, send);
    CHECK(inst.has_value());
    if (inst.has_value()) {
      Word128 word;
      CHECK(encode(d, inst.value(), word) == EncodeStatus::Ok);
      Instruction back;
      CHECK(decode(d, word, back) == DecodeStatus::Ok && back == inst.value());
      const Optional<MessageLengths> l = message_lengths(g, back);
      const Optional<Descriptor> desc = vme_descriptor(g, send.message);
      CHECK(l.has_value() && desc.has_value() && l.value().mlen == desc.value().mlen && l.value().rlen == desc.value().rlen);
    }
    send.response = null_operand(Type::UW);
    CHECK(!build_vme_send(d, send).has_value());
  }
  VmeSend send;
  send.message = msg(Op::Ime);
  send.payload = grf(30, 0, Type::UD);
  send.response = grf_dst(60, 0, Type::UD);
  CHECK(!build_vme_send(default_device_traits(Generation::Gen11), send).has_value());
  CHECK(!vme_message_start_code(default_device_traits(Generation::Gen5), grf(30, 0, Type::UD), 1).has_value());
}

void test_blocks() {
  const Generation g = Generation::Gen8;
  const VmeMessage ime = msg(Op::Ime, 0, Stream::Both, true);
  CHECK(vme_block_first_register(g, ime, VmeBlock::UniInput).value() == 0 && vme_block_registers(g, ime, VmeBlock::UniInput).value() == 4);
  CHECK(vme_block_first_register(g, ime, VmeBlock::ImeInput).value() == 4 && vme_block_registers(g, ime, VmeBlock::ImeInput).value() == 6);
  CHECK(vme_block_registers(g, ime, VmeBlock::ImeOutput).value() == 11 && vme_block_registers(g, ime, VmeBlock::UniOutput).value() == 7);
  CHECK(!vme_block_registers(g, ime, VmeBlock::SicInput).has_value() && !vme_block_registers(g, ime, VmeBlock::IdmOutput).has_value());
  const VmeMessage sic = msg(Op::Sic);
  CHECK(vme_block_first_register(Generation::Gen7_5, sic, VmeBlock::SicInput).value() == 3);
  CHECK(vme_block_registers(Generation::Gen7_5, sic, VmeBlock::SicInput).value() == 4);
  CHECK(!vme_block_registers(Generation::Gen7_5, sic, VmeBlock::FbrInput).has_value());
  const VmeMessage idm = msg(Op::Idm);
  CHECK(vme_block_registers(g, idm, VmeBlock::IdmInput).value() == 1 && vme_block_registers(g, idm, VmeBlock::IdmOutput).value() == 16);
  CHECK(!vme_block_registers(g, idm, VmeBlock::UniOutput).has_value());
  CHECK(!vme_block_registers(Generation::Gen7, msg(Op::Intra), VmeBlock::UniInput).has_value());
  CHECK(!vme_block_first_register(Generation::Gen7_5, idm, VmeBlock::IdmInput).has_value());
}

void test_legacy_results() {
  uint8_t wb0[32] = {};
  wb0[0] = 0x03;
  wb0[1] = 0x20;              // DW0 bit 13: intra
  wb0[2] = 0x20;              // word 1 bit 5
  wb0[8] = 0x44;
  wb0[9] = 0x33;
  wb0[12] = 0x10;
  wb0[13] = 0x01;
  wb0[16] = 0x11;
  wb0[27] = 0x99;
  const Optional<VmeLegacyResult> r7 = parse_vme_legacy_result(Generation::Gen7, ConstByteView(wb0));
  CHECK(r7.has_value());
  if (r7.has_value()) {
    CHECK(r7.value().inter_shape == 3 && r7.value().intra && r7.value().many_vectors && r7.value().inter_distortion == 0x3344 &&
          r7.value().intra_distortion == 0x0110 && r7.value().intra_modes[0] == 0x11 && r7.value().intra_modes[2] == 0x99000000u);
  }
  const Optional<VmeLegacyResult> r6 = parse_vme_legacy_result(Generation::Gen6, ConstByteView(wb0));
  CHECK(r6.has_value() && !r6.value().many_vectors);   // bit 4 on Gen6
  wb0[2] = 0x10;
  CHECK(parse_vme_legacy_result(Generation::Gen6, ConstByteView(wb0)).value().many_vectors);
  CHECK(!parse_vme_legacy_result(Generation::Gen7, ConstByteView(wb0)).value().many_vectors);
  CHECK(!parse_vme_legacy_result(Generation::Gen8, ConstByteView(wb0)).has_value());
  CHECK(!parse_vme_legacy_result(Generation::Gen7, ConstByteView(wb0).first(31)).has_value());
  CHECK(vme_gen6_vector(64, 48) == VmeVector{0, 0});
  CHECK(vme_gen6_vector(0, 0) == VmeVector{-64, -48});
  CHECK(vme_gen6_vector(255, 200) == VmeVector{191, 152});
  CHECK(vme_gen6_vector(32, 40, 8, 8) == VmeVector{0, 8});
}

}  // namespace

int main() {
  test_descriptors();
  test_refusals();
  test_parser();
  test_tables();
  test_image_access();
  test_field_code();
  test_start_code_and_sends();
  test_blocks();
  test_legacy_results();
  if (g_failed) {
    printf("IntelEuVmeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuVmeTest: all passed\n");
  return 0;
}
