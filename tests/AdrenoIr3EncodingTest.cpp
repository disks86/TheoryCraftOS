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

// Host test of the ir3 encoding table and the table-level decoder and encoder (AdrenoIr3EncodingTable.hpp, AdrenoIr3Isa): the table is
// unambiguous on every generation, every encoding decodes as itself, fields land where the document says (golden words worked out by
// hand from docs/Hardware/Qualcomm/Ir3ShaderIsa.md section 11 and the companion table), every failure of encode() is reported, and the
// decoder survives every single-bit flip of every valid word.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x2545F4914F6CDD1Dull;
uint64_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

uint64_t word_of(Encoding e, uint8_t gen, std::initializer_list<FieldValue> values) {
  uint64_t w = 0;
  const EncodeStatus s = encode(e, gen, ArrayView<const FieldValue>(values.begin(), values.size()), &w);
  if (s != EncodeStatus::Ok) {
    printf("FAILED: encode %s on gen %u: %s\n", mnemonic(e), gen, encode_status_name(s));
    ++g_failed;
  }
  return w;
}

EncodeStatus try_encode(Encoding e, uint8_t gen, std::initializer_list<FieldValue> values, uint64_t* w) {
  return encode(e, gen, ArrayView<const FieldValue>(values.begin(), values.size()), w);
}

int64_t field(Encoding e, uint64_t w, Field f) {
  int64_t v = -999999;
  if (!read_field(e, w, f, &v)) {
    printf("FAILED: %s has no field %s\n", mnemonic(e), kFieldNames[static_cast<uint8_t>(f)]);
    ++g_failed;
  }
  return v;
}

void test_table_shape() {
  CHECK_EQ(kEncodingCount, 271);
  CHECK_EQ(kCategoryFirst[0], 0);
  CHECK_EQ(kCategoryFirst[8], kEncodingCount);
  for (uint32_t c = 0; c < 8; ++c) {
    CHECK(kCategoryFirst[c] <= kCategoryFirst[c + 1]);
    for (uint32_t i = kCategoryFirst[c]; i < kCategoryFirst[c + 1]; ++i) {
      CHECK_EQ(kEncodingValue[i] >> 61, c);
      CHECK((kEncodingValue[i] & ~kEncodingMask[i]) == 0);
      CHECK(kEncodingGenMin[i] >= 3 && kEncodingGenMax[i] <= 8 && kEncodingGenMin[i] <= kEncodingGenMax[i]);
      // Fields lie inside the word, do not overlap each other or the fixed bits.
      uint64_t used = 0;
      for (uint32_t k = 0; k < kEncodingFieldCount[i]; ++k) {
        const FieldInfo& f = kFields[kEncodingFirstField[i] + k];
        CHECK(f.width >= 1 && f.width <= 32 && f.low + f.width <= 64);
        const uint64_t m = ((uint64_t{1} << f.width) - 1) << f.low;
        CHECK((m & used) == 0);
        CHECK((m & kEncodingMask[i]) == 0);
        used |= m;
      }
      CHECK((kEncodingUnused[i] & (used | kEncodingMask[i])) == 0);
    }
  }
  CHECK(kEncodingFirstField[kEncodingCount - 1] + kEncodingFieldCount[kEncodingCount - 1] <= kFieldRowCount);
}

// Overlapping encodings (both match one word on one generation) never tie on the decoder's preference (narrower generation range, then
// more fixed bits; clean unused bits come first but depend on the word), and the word made of both fixed patterns decodes.
void test_unambiguous() {
  uint32_t overlapping = 0;
  for (uint8_t gen = 3; gen <= 8; ++gen) {
    for (uint32_t a = 0; a < kEncodingCount; ++a) {
      if (gen < kEncodingGenMin[a] || gen > kEncodingGenMax[a]) continue;
      for (uint32_t b = a + 1; b < kEncodingCount; ++b) {
        if (gen < kEncodingGenMin[b] || gen > kEncodingGenMax[b]) continue;
        const uint64_t common = kEncodingMask[a] & kEncodingMask[b];
        if (((kEncodingValue[a] ^ kEncodingValue[b]) & common) != 0) continue;   // disjoint
        ++overlapping;
        const bool same_range = kEncodingGenMax[a] - kEncodingGenMin[a] == kEncodingGenMax[b] - kEncodingGenMin[b];
        if (same_range && __builtin_popcountll(kEncodingMask[a]) == __builtin_popcountll(kEncodingMask[b])) {
          printf("FAILED: %s and %s overlap on gen %u with the same preference\n", mnemonic(static_cast<Encoding>(a)),
                 mnemonic(static_cast<Encoding>(b)), gen);
          ++g_failed;
        }
        CHECK(decode(kEncodingValue[a] | kEncodingValue[b], gen).status == DecodeStatus::Ok);
      }
    }
  }
  CHECK(overlapping > 0);   // the overlaps of the table (mova.r inside mov, ldib.b inside the cat6 local forms) exercise the rule
}

void test_overlap_resolution() {
  // mova.r (A8xx) is mov with DST a0.x, DST_REL and bit 49: on A8xx the word is mova.r, before it the plain mov.
  const uint64_t mova = kEncodingValue[static_cast<uint16_t>(Encoding::MovaRGpr)];
  CHECK(decode(mova, 8).encoding == Encoding::MovaRGpr);
  CHECK(decode(mova, 7).encoding == Encoding::MovGpr);
  CHECK(decode(kEncodingValue[static_cast<uint16_t>(Encoding::MovaRImmed)], 8).encoding == Encoding::MovaRImmed);
  // An ldl word (bits 53:52 clear, its write-zero bits) stays ldl on A6xx; with bits 53:52 = 10 and the ldib.b pattern it is ldib.b.
  const uint64_t ldl = word_of(Encoding::Ldl, 6, {});
  CHECK(decode(ldl, 6).encoding == Encoding::Ldl);
  const uint64_t ldib = kEncodingValue[static_cast<uint16_t>(Encoding::LdibB)];
  CHECK(decode(ldib, 6).encoding == Encoding::LdibB);
  CHECK(decode(ldib | kEncodingValue[static_cast<uint16_t>(Encoding::Ldl)], 6).encoding == Encoding::LdibB);
  // A word that sets write-zero bits of both (bit 0 for ldib.b, 53:52 for ray_intersection) goes to the A7xx-only form.
  CHECK(decode(ldib | kEncodingValue[static_cast<uint16_t>(Encoding::RayIntersection)], 7).encoding == Encoding::RayIntersection);
  const uint64_t ray = word_of(Encoding::RayIntersection, 7, {});
  CHECK(decode(ray, 7).encoding == Encoding::RayIntersection);
}

void test_every_encoding_decodes_as_itself() {
  for (uint32_t i = 0; i < kEncodingCount; ++i) {
    const Encoding e = static_cast<Encoding>(i);
    for (uint8_t gen = kEncodingGenMin[i]; gen <= kEncodingGenMax[i]; ++gen) {
      const DecodeResult r = decode(kEncodingValue[i], gen);
      if (r.status != DecodeStatus::Ok || r.encoding != e) {
        printf("FAILED: %s (gen %u) decodes as %s, status %u\n", mnemonic(e), gen, mnemonic(r.encoding), static_cast<unsigned>(r.status));
        ++g_failed;
      }
      uint64_t w = 1;
      CHECK(encode(e, gen, ArrayView<const FieldValue>(), &w) == EncodeStatus::Ok);
      CHECK_EQ(w, kEncodingValue[i]);
    }
    if (kEncodingGenMin[i] > 3) CHECK(!exists_on(e, kEncodingGenMin[i] - 1));
    if (kEncodingGenMax[i] < 8) CHECK(!exists_on(e, kEncodingGenMax[i] + 1));
  }
  CHECK(decode(0, 2).status == DecodeStatus::BadGeneration);
  CHECK(decode(0, 9).status == DecodeStatus::BadGeneration);
}

// Fills every field with random values; the word decodes as the encoding, or (when a value happens to satisfy a more specific
// encoding's fixed bits) as an encoding with strictly more fixed bits, which encode() reports as NotDecodable. Every field reads back.
void test_random_fields() {
  uint32_t refined = 0, violations = 0;
  for (uint32_t i = 0; i < kEncodingCount; ++i) {
    const Encoding e = static_cast<Encoding>(i);
    for (uint8_t gen = kEncodingGenMin[i]; gen <= kEncodingGenMax[i]; ++gen) {
      for (int layout = 0; layout < (has_bindless_layout(e) ? 2 : 1); ++layout) {
        for (int round = 0; round < 16; ++round) {
          const FieldInfo* fields[64];
          const uint32_t n = layout_fields(e, layout == 1, ArrayView<const FieldInfo*>(fields, 64));
          FieldValue values[64];
          for (uint32_t k = 0; k < n; ++k) {
            const FieldInfo& f = *fields[k];
            const uint64_t raw = rnd() & ((uint64_t{1} << f.width) - 1);
            int64_t v = static_cast<int64_t>(raw);
            if (kFieldTypeSigned[static_cast<uint8_t>(f.type)]) v = static_cast<int64_t>(raw << (64 - f.width)) >> (64 - f.width);
            if (f.name == Field::S2enBindless) v = layout;
            values[k] = {f.name, v};
          }
          uint64_t w = 0;
          const EncodeStatus s = encode(e, gen, ArrayView<const FieldValue>(values, n), &w);
          if (s == EncodeStatus::VariantViolation) {
            // A random value broke a rule of the Variants column ((nopN) before A6xx, alias source bits, an ib offset without its
            // flag): the word itself must show the violation.
            uint64_t raw_word = kEncodingValue[i];
            for (uint32_t k = 0; k < n; ++k)
              raw_word |= (static_cast<uint64_t>(values[k].value) << fields[k]->low) & (((uint64_t{1} << fields[k]->width) - 1) << fields[k]->low);
            CHECK(check_variants(e, gen, raw_word) != VariantStatus::Ok);
            ++violations;
            continue;
          }
          if (s == EncodeStatus::NotDecodable) {
            uint64_t raw_word = kEncodingValue[i];
            for (uint32_t k = 0; k < n; ++k)
              raw_word |= (static_cast<uint64_t>(values[k].value) << fields[k]->low) & (((uint64_t{1} << fields[k]->width) - 1) << fields[k]->low);
            const DecodeResult r = decode(raw_word, gen);
            CHECK(r.status == DecodeStatus::Ok);
            CHECK(__builtin_popcountll(kEncodingMask[static_cast<uint16_t>(r.encoding)]) > __builtin_popcountll(kEncodingMask[i]));
            ++refined;
            continue;
          }
          CHECK(s == EncodeStatus::Ok);
          if (s != EncodeStatus::Ok) {
            printf("  %s gen %u: %s\n", mnemonic(e), gen, encode_status_name(s));
            continue;
          }
          CHECK(uses_bindless_layout(e, w) == (layout == 1));
          for (uint32_t k = 0; k < n; ++k) {
            int64_t back = 0;
            CHECK(read_field(e, w, values[k].field, &back));
            CHECK(back == values[k].value);
          }
        }
      }
    }
  }
  printf("  random fields: %u words refined into a more specific encoding, %u refused by a variant rule\n", refined, violations);
}

// Golden words, worked out by hand from the bit positions of sections 11.1-11.2.
void test_golden_words() {
  CHECK_EQ(word_of(Encoding::Nop, 6, {}), 0);
  CHECK_EQ(word_of(Encoding::End, 6, {}), 0x0300000000000000ull);
  // (rpt5)nop: REPEAT[42:40] = 5.
  CHECK_EQ(word_of(Encoding::Nop, 5, {{Field::Repeat, 5}}), 0x0000050000000000ull);
  // (sy)(jp)(ss)nop: SY bit 60, JP bit 59, SS bit 44.
  CHECK_EQ(word_of(Encoding::Nop, 6, {{Field::Sy, 1}, {Field::Jp, 1}, {Field::Ss, 1}}), 0x1800100000000000ull);
  // (eq)nop: bit 48.
  CHECK_EQ(word_of(Encoding::Nop, 6, {{Field::Eq, 1}}), 0x0001000000000000ull);
  // br !p0.y, #-3: OPC 0001, BRTYPE 000, INV1 bit 52, COMP1 [54:53] = 1, IMMED -3.
  const uint64_t br = word_of(Encoding::Br, 6, {{Field::Inv1, 1}, {Field::Comp1, 1}, {Field::Immed, -3}});
  CHECK_EQ(br, 0x00B00000FFFFFFFDull);
  CHECK(field(Encoding::Br, br, Field::Immed) == -3);
  CHECK(decode(br, 6).encoding == Encoding::Br);
  // brac.5 #4: BRTYPE 011 at [39:37], INDEX [36:32].
  CHECK_EQ(word_of(Encoding::Brac, 6, {{Field::Index, 5}, {Field::Immed, 4}}), 0x0080006500000004ull);
  // add.f r0.x, r0.y, r0.z (full): SRC1 = regid 1, SRC2 = regid 2 at bit 16, FULL bit 52, opcode 0 of cat2.
  const uint64_t add = word_of(Encoding::AddF, 6, {{Field::Src1, 1}, {Field::Src2, 2}, {Field::Dst, 0}, {Field::Full, 1}});
  CHECK_EQ(add, 0x4010000000020001ull);
  CHECK(field(Encoding::AddF, add, Field::Src2) == 2);
  // cmps.s.ge p0.x, r1.x, r2.x: opcode 21, COND 3 at [50:48], DST 0xf8.
  const uint64_t cmp = word_of(Encoding::CmpsS, 6, {{Field::Src1, 4}, {Field::Src2, 8}, {Field::Dst, 0xf8}, {Field::Cond, 3}, {Field::Full, 1}});
  CHECK_EQ(cmp, (uint64_t{2} << 61) | (uint64_t{21} << 53) | (uint64_t{1} << 52) | (uint64_t{3} << 48) | (uint64_t{0xf8} << 32) | (8u << 16) | 4u);
  // mad.f32 r0.x, r1.x, r2.x, r3.x: cat3 opcode 7, SRC1 [12:0], SRC2 [54:47], SRC3 [28:16].
  const uint64_t mad = word_of(Encoding::MadF32, 6, {{Field::Src1, 4}, {Field::Src2, 8}, {Field::Src3, 12}, {Field::Dst, 0}});
  CHECK_EQ(mad, (uint64_t{3} << 61) | (uint64_t{7} << 55) | (uint64_t{8} << 47) | (uint64_t{12} << 16) | 4u);
  // rcp r1.x, r0.x: cat4 opcode 0, FULL.
  CHECK_EQ(word_of(Encoding::Rcp, 6, {{Field::Src, 0}, {Field::Dst, 4}, {Field::Full, 1}}), 0x8010000400000000ull);
  // mov.f32f32 r1.x, c2.y: cat1 constant source ([54:53] = 01), SRC_TYPE = DST_TYPE = 1.
  const uint64_t mov = word_of(Encoding::MovConst, 6, {{Field::Src, 9}, {Field::Dst, 4}, {Field::SrcType, 1}, {Field::DstType, 1}});
  CHECK_EQ(mov, (uint64_t{1} << 61) | (uint64_t{1} << 53) | (uint64_t{1} << 50) | (uint64_t{1} << 46) | (uint64_t{4} << 32) | 9u);
  // bar.l.g: cat7 opcode 0, fixed bit 49, L bit 53, G bit 54.
  CHECK_EQ(word_of(Encoding::Bar, 6, {{Field::L, 1}, {Field::G, 1}}), 0xE062000000000000ull);
  // ldg r0.x, r2.x + 8, 4 (u32): category 6, bit 0 and bit 23 fixed, OFF [13:1], SRC1 [21:14], SIZE [26:24], TYPE [51:49].
  const uint64_t ldg = word_of(Encoding::Ldg, 6, {{Field::Off, 8}, {Field::Src1, 8}, {Field::Size, 4}, {Field::Dst, 0}, {Field::Type, 3}});
  CHECK_EQ(ldg, (uint64_t{6} << 61) | (uint64_t{3} << 49) | (uint64_t{4} << 24) | (uint64_t{1} << 23) | (uint64_t{8} << 14) | (8u << 1) | 1u);
  CHECK(field(Encoding::Ldg, ldg | (uint64_t{0x1FFF} << 1), Field::Off) == -1);   // OFF is signed
}

void test_bindless_layout() {
  // sam.s2en.uniform: S2EN_BINDLESS set, SRC3, DESC_MODE replace SAMP and TEX.
  CHECK(has_bindless_layout(Encoding::Sam));
  CHECK(!has_bindless_layout(Encoding::Bar));
  CHECK(find_field(Encoding::Sam, Field::Samp, false) != nullptr);
  CHECK(find_field(Encoding::Sam, Field::Samp, true) == nullptr);
  CHECK(find_field(Encoding::Sam, Field::Src3, false) == nullptr);
  CHECK(find_field(Encoding::Sam, Field::Src3, true) != nullptr);
  const uint64_t w = word_of(Encoding::Sam, 6, {{Field::S2enBindless, 1}, {Field::Src3, 0x15}, {Field::DescMode, 6}, {Field::BaseHi, 2},
                                                {Field::Base, 1}, {Field::Dst, 4}, {Field::Wrmask, 15}});
  CHECK(uses_bindless_layout(Encoding::Sam, w));
  CHECK_EQ((w >> 21) & 0xFF, 0x15);
  CHECK_EQ((w >> 29) & 7, 6);
  CHECK_EQ((w >> 19) & 3, 2);
  CHECK_EQ((w >> 47) & 1, 1);
  CHECK(field(Encoding::Sam, w, Field::Src3) == 0x15);
  int64_t v = 0;
  CHECK(!read_field(Encoding::Sam, w, Field::Tex, &v));   // not in the bindless layout
  // Without the bit, SRC3 is not a field.
  uint64_t out = 0;
  CHECK(try_encode(Encoding::Sam, 6, {{Field::Src3, 1}}, &out) == EncodeStatus::UnknownField);
  CHECK(try_encode(Encoding::Sam, 6, {{Field::Samp, 3}, {Field::Tex, 9}}, &out) == EncodeStatus::Ok);
  CHECK_EQ((out >> 21) & 0xF, 3);
  CHECK_EQ((out >> 25) & 0x7F, 9);
}

void test_encode_failures() {
  uint64_t w = 0x1234;
  CHECK(try_encode(Encoding::FlatB, 5, {}, &w) == EncodeStatus::WrongGeneration);   // A6xx+
  CHECK(try_encode(Encoding::Alias, 6, {}, &w) == EncodeStatus::WrongGeneration);   // A7xx+
  CHECK(try_encode(Encoding::G2l, 6, {}, &w) == EncodeStatus::WrongGeneration);     // up to A5xx
  CHECK(try_encode(static_cast<Encoding>(kEncodingCount), 6, {}, &w) == EncodeStatus::WrongGeneration);
  CHECK(try_encode(Encoding::AddF, 6, {{Field::Index, 1}}, &w) == EncodeStatus::UnknownField);
  CHECK(try_encode(Encoding::AddF, 6, {{Field::Dst, 256}}, &w) == EncodeStatus::OutOfRange);
  CHECK(try_encode(Encoding::AddF, 6, {{Field::Dst, -1}}, &w) == EncodeStatus::OutOfRange);
  CHECK(try_encode(Encoding::AddF, 6, {{Field::Dst, 1}, {Field::Dst, 2}}, &w) == EncodeStatus::DuplicateField);
  CHECK(try_encode(Encoding::Ldg, 6, {{Field::Off, 4096}}, &w) == EncodeStatus::OutOfRange);    // signed 13 bits
  CHECK(try_encode(Encoding::Ldg, 6, {{Field::Off, -4096}}, &w) == EncodeStatus::Ok);
  CHECK(try_encode(Encoding::Ldg, 6, {{Field::Off, -4097}}, &w) == EncodeStatus::OutOfRange);
  // On A8xx a mov with an immediate into a0.x relative is the mova.r encoding: the generic mov refuses to produce it.
  CHECK(try_encode(Encoding::MovImmed, 8, {{Field::Dst, 0xf4}, {Field::DstRel, 1}}, &w) == EncodeStatus::NotDecodable);
  CHECK(try_encode(Encoding::MovImmed, 7, {{Field::Dst, 0xf4}, {Field::DstRel, 1}}, &w) == EncodeStatus::Ok);
  w = 0x5555;
  CHECK(try_encode(Encoding::AddF, 6, {{Field::Dst, 300}}, &w) != EncodeStatus::Ok);
  CHECK_EQ(w, 0x5555);   // untouched on failure
  CHECK(strcmp(encode_status_name(EncodeStatus::OutOfRange), "value out of range") == 0);
}

void test_generation_specific_decoding() {
  // ldg.a has a different field layout from A7xx on; the same bits decode as the generation's form.
  const uint64_t w = kEncodingValue[static_cast<uint16_t>(Encoding::LdgAA5A6)];
  CHECK(decode(w, 6).encoding == Encoding::LdgAA5A6);
  CHECK(decode(w, 7).encoding == Encoding::LdgAA7p);
  CHECK(decode(w, 4).status == DecodeStatus::NoMatch);
  // cat6 opcode 27: ldgb before A6xx and shfl from A6xx; opcode 29: stib before, stsc from A7xx.
  CHECK(decode(kEncodingValue[static_cast<uint16_t>(Encoding::Shfl)], 6).encoding == Encoding::Shfl);
  CHECK(decode(kEncodingValue[static_cast<uint16_t>(Encoding::Stsc)], 7).encoding == Encoding::Stsc);
  // getlast is A6xx+; the same word on A5xx is nothing.
  CHECK(decode(kEncodingValue[static_cast<uint16_t>(Encoding::Getlast)], 5).status == DecodeStatus::NoMatch);
}

// Every single-bit flip of every valid word (one random fill per encoding and generation) decodes without a crash and never as an
// ambiguous word.
void test_bit_flips() {
  uint32_t words = 0;
  for (uint32_t i = 0; i < kEncodingCount; ++i) {
    const Encoding e = static_cast<Encoding>(i);
    for (uint8_t gen = kEncodingGenMin[i]; gen <= kEncodingGenMax[i]; ++gen) {
      const uint64_t base = kEncodingValue[i] | (rnd() & ~kEncodingMask[i]);
      for (uint32_t bit = 0; bit < 64; ++bit) {
        const uint64_t w = base ^ (uint64_t{1} << bit);
        const DecodeResult r = decode(w, gen);
        CHECK(r.status == DecodeStatus::Ok || r.status == DecodeStatus::NoMatch);
        if (r.status == DecodeStatus::Ok) {
          CHECK((w & kEncodingMask[static_cast<uint16_t>(r.encoding)]) == kEncodingValue[static_cast<uint16_t>(r.encoding)]);
          CHECK(exists_on(r.encoding, gen));
          int64_t v = 0;
          (void)read_field(r.encoding, w, Field::Dst, &v);
        }
        ++words;
      }
      (void)e;
    }
  }
  printf("  bit flips: %u words decoded\n", words);
}

}  // namespace

int main() {
  test_table_shape();
  test_unambiguous();
  test_overlap_resolution();
  test_every_encoding_decodes_as_itself();
  test_random_fields();
  test_golden_words();
  test_bindless_layout();
  test_encode_failures();
  test_generation_specific_decoding();
  test_bit_flips();
  if (g_failed) {
    printf("AdrenoIr3EncodingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3EncodingTest: all passed\n");
  return 0;
}
