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

// The PowerVR Rogue USC instruction groups (PowerVrRogue/PvrRogueUsc, the generated PvrRogueUscIsa.hpp): parts packed against bytes worked out by
// hand from PowerVrRogue.UscIsa.md (a field over three pieces, the field-type encodings 1..4 / 16 as 0 / >> 1 / >> 2), the refusals (a field
// not free in the variant, a value outside its encoding, the variant the document lists inconsistently); every free field of every variant
// round-tripped with random values; then groups: the main-brief, main, bitwise and control headers byte for byte, the reverse phase order,
// `da`, word padding, the alignment of the last and penultimate groups, and the groups the header cannot describe.
#include <stdint.h>
#include <stdio.h>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueUsc.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using namespace hardware::pvr_rogue::usc_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool bytes_are(const UscPart& part, std::vector<uint8_t> expected) {
  if (part.length != expected.size()) return false;
  for (size_t i = 0; i < expected.size(); ++i) {
    if (part.bytes[i] != expected[i]) return false;
  }
  return true;
}

void test_parts() {
  UscPart part;
  // main fadd: main_op 0.7:5 = fadd, sat 0.4, s0neg 0.3.
  UscValue fadd[] = {usc_value(MainField::kSatFam, 1u), usc_value(MainField::kS0negFam, 1u)};
  CHECK(usc_pack(BitSet::kMain, MainVariant::kFadd, ArrayView<const UscValue>(fadd), &part) == UscStatus::Ok);
  CHECK(bytes_are(part, {0x18}));
  // fmul with nothing set: main_op = fmul (2) in 0.7:5.
  CHECK(usc_pack(BitSet::kMain, MainVariant::kFmul, ArrayView<const UscValue>(), &part) == UscStatus::Ok && bytes_are(part, {0x40}));
  // src 1lo_1b6i: ext0 0, sb0 (1 bit, 0.6) temp, s0 (0.5:0) = 5.
  UscValue src1[] = {usc_value(SrcField::kSbA1bitB0, Regbank::kTemp), usc_value(SrcField::kSA6bitB0, 5u)};
  CHECK(usc_pack(BitSet::kSrc, SrcVariant::k1lo1b6i, ArrayView<const UscValue>(src1), &part) == UscStatus::Ok && bytes_are(part, {0x45}));
  // A register bank that does not fit the 1-bit form (shared = 4).
  UscValue src_bad[] = {usc_value(SrcField::kSbA1bitB0, Regbank::kShared), usc_value(SrcField::kSA6bitB0, 5u)};
  CHECK(usc_pack(BitSet::kSrc, SrcVariant::k1lo1b6i, ArrayView<const UscValue>(src_bad), &part) == UscStatus::Invalid);
  // src 1lo_3b11i_2m: sbA_3bit_b1 = shared (0b100: 1.3:2 = 0b10, 0.6 = 0), sA_11bit_b2 = 0x5A5 (2.2:0, 1.1:0, 0.5:0), mux s4 (0b10 at 1.5:4);
  // fixed ext0 = 1, sel = 0, ext1 = 0, rsvd2 = 0.
  UscValue src3[] = {usc_value(SrcField::kSbA3bitB1, Regbank::kShared), usc_value(SrcField::kSA11bitB2, 0x5A5u),
                     usc_value(SrcField::kMux2bitB1, Is0Sel::kS4)};
  CHECK(usc_pack(BitSet::kSrc, SrcVariant::k1lo3b11i2m, ArrayView<const UscValue>(src3), &part) == UscStatus::Ok);
  CHECK(bytes_are(part, {0xA5, 0x2A, 0x05}));
  uint32_t v = 0;
  CHECK(usc_unpack(BitSet::kSrc, static_cast<uint32_t>(SrcField::kSA11bitB2), part.view(), &v) && v == 0x5A5);
  CHECK(usc_unpack(BitSet::kSrc, static_cast<uint32_t>(SrcField::kSbA3bitB1), part.view(), &v) && v == 4);
  // A field beyond the part.
  CHECK(!usc_unpack(BitSet::kSrc, static_cast<uint32_t>(SrcField::kSA11bitB5), part.view(), &v));
  // A field that is not free in the variant.
  UscValue not_free[] = {usc_value(SrcField::kSA11bitB5, 1u)};
  CHECK(usc_pack(BitSet::kSrc, SrcVariant::k1lo1b6i, ArrayView<const UscValue>(not_free), &part) == UscStatus::Invalid);
  CHECK(usc_pack(BitSet::kSrc, 200u, ArrayView<const UscValue>(), &part) == UscStatus::Invalid);
  UscValue bad_field[] = {UscValue{250, 0}};
  CHECK(usc_pack(BitSet::kSrc, SrcVariant::k1lo1b6i, ArrayView<const UscValue>(bad_field), &part) == UscStatus::Invalid);

  // Encodings: fitr count is uint4_pos_wrap (1..16, 16 as 0) at 1.3:0; branch offset is offset31; ditr coff is uint6mul4.
  UscValue fitr[] = {usc_value(BackendField::kCountFitr, 16u)};
  CHECK(usc_pack(BitSet::kBackend, BackendVariant::kFitr, ArrayView<const UscValue>(fitr), &part) == UscStatus::Ok);
  CHECK(part.length == 2 && (part.bytes[1] & 0xF) == 0 && part.bytes[0] == (5u << 5));
  CHECK(usc_unpack(BitSet::kBackend, static_cast<uint32_t>(BackendField::kCountFitr), part.view(), &v) && v == 16);
  fitr[0].value = 0;
  CHECK(usc_pack(BitSet::kBackend, BackendVariant::kFitr, ArrayView<const UscValue>(fitr), &part) == UscStatus::Invalid);
  fitr[0].value = 17;
  CHECK(usc_pack(BitSet::kBackend, BackendVariant::kFitr, ArrayView<const UscValue>(fitr), &part) == UscStatus::Invalid);
  UscValue branch[] = {usc_value(CtrlField::kBranchOffset, 0xFFFFFFFEu)};
  CHECK(usc_pack(BitSet::kCtrl, CtrlVariant::kBranch, ArrayView<const UscValue>(branch), &part) == UscStatus::Ok);
  CHECK(bytes_are(part, {0x00, 0xFE, 0xFF, 0xFF, 0xFF}));
  branch[0].value = 3;
  CHECK(usc_pack(BitSet::kCtrl, CtrlVariant::kBranch, ArrayView<const UscValue>(branch), &part) == UscStatus::Invalid);
  UscValue ditr[] = {usc_value(CtrlField::kCoff, 0xFCu), usc_value(CtrlField::kItrCountB3, 4u)};
  CHECK(usc_pack(BitSet::kCtrl, CtrlVariant::kDitr, ArrayView<const UscValue>(ditr), &part) == UscStatus::Ok);
  CHECK(part.length == 5 && part.bytes[1] == 0xFC && part.bytes[3] == 0x40);
  ditr[0].value = 0xFE;
  CHECK(usc_pack(BitSet::kCtrl, CtrlVariant::kDitr, ArrayView<const UscValue>(ditr), &part) == UscStatus::Invalid);
  // rpt (uint2_pos_inc) through the main header: 1..4.
  UscValue rpt[] = {usc_value(IgrpHdrField::kRpt, 5u), usc_value(IgrpHdrField::kLength, 2u)};
  CHECK(usc_pack(BitSet::kIgrpHdr, IgrpHdrVariant::kMain, ArrayView<const UscValue>(rpt), &part) == UscStatus::Invalid);
  // The variant listed with fields past its length.
  CHECK(kUnusableVariants == 1);
  CHECK(usc_pack(BitSet::kBackend, BackendVariant::kSmpExtb, ArrayView<const UscValue>(), &part) == UscStatus::Unusable);
  // Empty control instructions (0 bytes).
  CHECK(usc_pack(BitSet::kCtrl, CtrlVariant::kWdf, ArrayView<const UscValue>(), &part) == UscStatus::Ok && part.length == 0);
}

uint32_t decoded_from_stored(const FieldDef& f, uint32_t stored) {
  switch (f.encoding) {
    case Encoding::PosInc: return stored + 1;
    case Encoding::PosWrap: return stored == 0 ? 16 : stored;
    case Encoding::Offset31: return stored << 1;
    case Encoding::Mul4: return stored << 2;
    default: return stored;
  }
}

void test_every_variant_round_trip() {
  std::mt19937 rng(77);
  const BitSet sets[] = {BitSet::kIgrpHdr, BitSet::kSrc, BitSet::kIss, BitSet::kDst, BitSet::kMain, BitSet::kBackend, BitSet::kBitwise, BitSet::kCtrl};
  uint32_t checked = 0;
  for (BitSet set : sets) {
    const auto fields = usc_fields(set);
    const auto variants = usc_variants(set);
    for (uint32_t vi = 0; vi < variants.size(); ++vi) {
      const VariantDef& variant = variants[vi];
      if (!variant.usable) continue;
      for (int round = 0; round < 50; ++round) {
        std::vector<UscValue> values;
        for (uint32_t fi = 0; fi < fields.size(); ++fi) {
          if (((variant.free_mask[fi / 64] >> (fi % 64)) & 1) == 0) continue;
          const uint32_t stored = fields[fi].bits >= 32 ? rng() : rng() & ((1u << fields[fi].bits) - 1);
          values.push_back(UscValue{uint8_t(fi), decoded_from_stored(fields[fi], stored)});
        }
        UscPart part;
        const UscStatus status = usc_pack(set, vi, ArrayView<const UscValue>(values.data(), values.size()), &part);
        CHECK(status == UscStatus::Ok);
        if (status != UscStatus::Ok) continue;
        CHECK(part.length == variant.bytes);
        for (const UscValue& value : values) {
          uint32_t back = 0;
          CHECK(usc_unpack(set, value.field, part.view(), &back) && back == value.value);
        }
        for (uint32_t k = 0; k < variant.fixed_count; ++k) {
          uint32_t back = 0, stored = 0;
          CHECK(usc_unpack(set, variant.fixed[k].field, part.view(), &back));
          CHECK(usc_store_value(fields[variant.fixed[k].field], back, &stored) && stored == variant.fixed[k].value);
        }
        ++checked;
      }
    }
  }
  CHECK(checked == (102 - 1) * 50);
}

UscPart raw(std::vector<uint8_t> bytes) {
  UscPart p;
  for (size_t i = 0; i < bytes.size(); ++i) p.bytes[i] = bytes[i];
  p.length = uint8_t(bytes.size());
  return p;
}

bool program_is(const std::vector<uint8_t>& out, const UscAssembly& a, std::vector<uint8_t> expected) {
  if (a.bytes != expected.size()) return false;
  for (size_t i = 0; i < expected.size(); ++i) {
    if (out[i] != expected[i]) return false;
  }
  return true;
}

void test_groups() {
  std::vector<uint8_t> out(256, 0);
  UscAssembly a;
  // Main-brief: phase 0, one lower source, one destination. Body 5 bytes, 0xFF to make it even, then 2 bytes of alignment: length 4 units.
  UscGroup g;
  g.phase_present[0] = true;
  g.phases[0] = raw({0x18});
  g.lower_sources = raw({0x45});
  g.destinations = raw({0x43});
  g.w0p = true;
  CHECK(usc_assemble(ArrayView<const UscGroup>(&g, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(program_is(out, a, {0x24, 0x02, 0x18, 0x45, 0x43, 0xFF, 0xF1, 0xFF}));

  // Main with every phase organisation p0_p1_p2_be, end, repeat 2 and cc e1_z0: the full header, phases in reverse order, da = header + p2 + be.
  UscGroup m;
  m.phase_present[0] = m.phase_present[1] = m.phase_present[2] = m.phase_present[5] = true;
  m.phases[0] = raw({0xA0});
  m.phases[1] = raw({0xA1});
  m.phases[2] = raw({0xA2});
  m.phases[5] = raw({0xB0, 0xB1});
  m.end = true;
  m.repeat = 2;
  m.cc = Cc::kE1Z0;
  CHECK(usc_assemble(ArrayView<const UscGroup>(&m, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(program_is(out, a, {0x64, 0xF1, 0x83, 0xB0, 0xB1, 0xA2, 0xA1, 0xA0}));
  // The phase-2 test and move slots count towards p2 and da, in their order (move before test before phase 2).
  UscGroup t;
  t.phase_present[0] = t.phase_present[3] = t.phase_present[4] = true;
  t.phases[0] = raw({0xA0});
  t.phases[3] = raw({0xC3});
  t.phases[4] = raw({0xC4});
  CHECK(usc_assemble(ArrayView<const UscGroup>(&t, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(program_is(out, a, {0x44, 0x40, 0xC4, 0xC3, 0xA0, 0xFF, 0xF1, 0xFF}));

  // Bitwise: opcnt p0 | p1, alutype bitwise; da counts every phase.
  UscGroup b;
  b.kind = UscGroupKind::Bitwise;
  b.phase_present[0] = b.phase_present[1] = true;
  b.phases[0] = raw({0x11});
  b.phases[1] = raw({0x22});
  b.upper_sources = raw({0x33});
  CHECK(usc_assemble(ArrayView<const UscGroup>(&b, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(program_is(out, a, {0x54, 0xB0, 0x40, 0x22, 0x11, 0x33, 0xF1, 0xFF}));
  b.phase_present[5] = true;   // no backend in a bitwise group
  CHECK(usc_assemble(ArrayView<const UscGroup>(&b, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);

  // Control WDF: an empty instruction, no sources or destinations (da 0); 3 + 1 + 4 bytes.
  UscGroup c;
  c.kind = UscGroupKind::Control;
  c.ctrlop = Ctrlop::kWdf;
  c.phase_present[0] = true;
  CHECK(usc_assemble(ArrayView<const UscGroup>(&c, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(program_is(out, a, {0x04, 0x80, 0x6A, 0xFF, 0xF2, 0xFF, 0xFF, 0xFF}));
  // Control with a destination: da = header + control bytes.
  UscGroup cd = c;
  cd.ctrlop = Ctrlop::kNop;
  cd.phases[0] = raw({0x00});
  cd.destinations = raw({0x01});
  CHECK(usc_assemble(ArrayView<const UscGroup>(&cd, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(out[0] == ((4u << 4) | 4u) && out[2] == (0x60 | (7u << 1)));

  // Two groups of 6 bytes: the first is padded to 8 so that the last starts aligned, the last to 8 so that the program ends aligned.
  UscGroup two[2] = {g, g};
  CHECK(usc_assemble(ArrayView<const UscGroup>(two, 2), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  CHECK(a.bytes == 16 && a.groups == 2);
  CHECK(out[0] == 0x24 && out[6] == 0xF1 && out[7] == 0xFF && out[8] == 0x24 && out[14] == 0xF1);
  // Walking the program by the header lengths lands on its end.
  UscGroup three[3] = {m, g, t};
  CHECK(usc_assemble(ArrayView<const UscGroup>(three, 3), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok);
  uint32_t at = 0, walked = 0;
  while (at < a.bytes) {
    const uint32_t units = out[at] & 0xF;
    at += 2 * (units == 0 ? 16 : units);
    ++walked;
  }
  CHECK(at == a.bytes && walked == 3 && a.bytes % kUscIcacheAlign == 0);

  // Refusals: no phase, phase 1 alone (no oporg for it), repeat 5, too long, da past 15, too small a buffer, no groups.
  UscGroup none;
  CHECK(usc_assemble(ArrayView<const UscGroup>(&none, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
  UscGroup p1;
  p1.phase_present[1] = true;
  p1.phases[1] = raw({1});
  CHECK(usc_assemble(ArrayView<const UscGroup>(&p1, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
  UscGroup r = g;
  r.repeat = 5;
  CHECK(usc_assemble(ArrayView<const UscGroup>(&r, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
  UscGroup big = m;
  big.lower_sources = raw({1, 2, 3, 4, 5, 6});
  big.upper_sources = raw({1, 2, 3, 4, 5, 6});
  big.destinations = raw({1, 2, 3, 4, 5});   // 33 bytes
  big.iss = raw({0});
  big.phases[2] = raw({1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(usc_assemble(ArrayView<const UscGroup>(&big, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
  UscGroup wide = m;
  wide.phases[2] = raw({1, 2, 3, 4, 5, 6, 7, 8});
  wide.phases[5] = raw({1, 2, 3, 4, 5});
  CHECK(usc_assemble(ArrayView<const UscGroup>(&wide, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);   // da 16
  UscGroup stray = g;
  stray.phases[3] = raw({1});   // bytes for an absent phase
  CHECK(usc_assemble(ArrayView<const UscGroup>(&stray, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
  CHECK(usc_assemble(ArrayView<const UscGroup>(&g, 1), ArrayView<uint8_t>(out.data(), 7), &a) == UscStatus::NoSpace);
  CHECK(usc_assemble(ArrayView<const UscGroup>(), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
  // A last group of 30 bytes cannot take its 2 bytes of alignment.
  UscGroup full = m;
  full.end = false;
  full.repeat = 1;
  full.cc = Cc::kE1Zx;
  full.lower_sources = raw({1, 2, 3, 4, 5, 6});
  full.upper_sources = raw({1, 2, 3, 4, 5, 6});
  full.destinations = raw({1, 2, 3, 4});
  full.iss = raw({0});
  full.phases[0] = raw({1, 2, 3, 4, 5, 6});
  full.phases[1] = raw({1});
  // brief header 2 + phases 6 + 1 + 1 + 2 + sources 12 + iss 1 + dst 4 = 29 -> 30 -> 32 with alignment: fits exactly.
  CHECK(usc_assemble(ArrayView<const UscGroup>(&full, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok && a.bytes == 32);
  CHECK((out[0] & 0xF) == 0);   // 16 units stored as 0
  full.phases[1] = raw({1, 2, 3});   // 31 -> 32, no alignment needed
  CHECK(usc_assemble(ArrayView<const UscGroup>(&full, 1), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok && a.bytes == 32);
  UscGroup over[2] = {full, g};   // the penultimate group already 32 bytes, the last group at offset 32: no padding needed
  CHECK(usc_assemble(ArrayView<const UscGroup>(over, 2), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Ok && a.bytes == 40);
  // A 32-byte penultimate group at offset 6: the last group would start at 38 and needs 2 more bytes in a group that is full.
  UscGroup tight[3] = {g, full, g};
  CHECK(usc_assemble(ArrayView<const UscGroup>(tight, 3), ArrayView<uint8_t>(out.data(), out.size()), &a) == UscStatus::Invalid);
}

}  // namespace

int main() {
  test_parts();
  test_every_variant_round_trip();
  test_groups();
  if (g_failed) {
    printf("PvrRogueUscTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueUscTest: all passed\n");
  return 0;
}
