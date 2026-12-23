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

// Host test of the VIP NPU TP lookup tables (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLut, VipNpu.md 11.8): fp21 on the
// edge cases the document lists, the ReLU and absolute-value tables entry by entry, the soft-float logistic table against the same
// formula evaluated with the host's float and expf, the TP_BFLOAT16 layout, and the output scale fields.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLut.hpp"

using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

uint32_t bits_of(float value) {
  return __builtin_bit_cast(uint32_t, value);
}
float float_of(uint32_t bits) {
  return __builtin_bit_cast(float, bits);
}

void test_fp21() {
  CHECK_EQ(fp21_from_f32(bits_of(0.0f)), 0);
  CHECK_EQ(fp21_from_f32(bits_of(-0.0f)), 0x100000);
  CHECK_EQ(fp21_from_f32(0x00000001), 0);                      // denormal
  CHECK_EQ(fp21_from_f32(bits_of(1.0f)), 15u << 15);
  CHECK_EQ(fp21_from_f32(bits_of(0.5f)), 14u << 15);
  CHECK_EQ(fp21_from_f32(bits_of(-2.0f)), 0x100000 | (16u << 15));
  CHECK_EQ(fp21_from_f32(0x7F800000), 15u << 15);              // infinity: exponent 15, mantissa 0
  CHECK_EQ(fp21_from_f32(0x7FC00000), (15u << 15) | 0x200);    // NaN keeps bits 22:13
  CHECK_EQ(fp21_from_f32(0x7F800001), (15u << 15) | 1);        // ... at least 1
  CHECK_EQ(fp21_from_f32(bits_of(65536.0f)), (0x1Eu << 15) | 0x7FFF);
  CHECK_EQ(fp21_from_f32(bits_of(65535.0f)), (30u << 15) + ((bits_of(65535.0f) & 0x7FFFFF) + 128) / 256);
  // Below 2^-14: mantissa = round-to-even(|f| x 2^24).
  CHECK_EQ(fp21_from_f32(bits_of(0x1p-15f)), 512);
  CHECK_EQ(fp21_from_f32(bits_of(0x1p-24f)), 1);
  CHECK_EQ(fp21_from_f32(bits_of(0x1p-25f)), 0);               // a tie, to even
  CHECK_EQ(fp21_from_f32(bits_of(0x1.8p-25f)), 1);
  CHECK_EQ(fp21_from_f32(bits_of(0x1.8p-24f)), 2);             // 1.5 -> 2
  CHECK_EQ(fp21_from_f32(bits_of(0x1.4p-24f)), 1);             // 1.25 -> 1
  // Mantissa rounding: bits 7:0 0x80 is a tie.
  CHECK_EQ(fp21_from_f32(0x3F800080), 15u << 15);
  CHECK_EQ(fp21_from_f32(0x3F800180), (15u << 15) | 2);
  CHECK_EQ(fp21_from_f32(0x3F8000C0), (15u << 15) | 1);
  CHECK_EQ(fp21_from_f32(0x3FFFFFFF), 16u << 15);              // the mantissa carry goes into the exponent
  // fp32 of an fp21 encoding.
  CHECK_EQ(f32_from_fp21(15u << 15), bits_of(1.0f));
  CHECK_EQ(f32_from_fp21(0x100000 | (15u << 15)), bits_of(-1.0f));
  CHECK_EQ(f32_from_fp21(0x8000), bits_of(0x1p-14f));
  // Round trip of every normal fp21 value in range.
  for (uint32_t v = 0x8000; v < (0x1Fu << 15); ++v) {
    if (fp21_from_f32(f32_from_fp21(v)) != v) {
      printf("fp21 round trip 0x%x\n", v);
      ++g_failed;
      break;
    }
  }
}

void test_relu_abs() {
  uint32_t table[kLutEntries];
  CHECK(build_lut(LutKind::Relu, 0, false, ArrayView<uint32_t>(table)));
  CHECK_EQ(table[0], 0);
  CHECK_EQ(table[15], 0);
  CHECK_EQ(table[16], 0x8000);
  CHECK_EQ(table[495], 0x8000 + 479 * 0x800);
  CHECK_EQ(table[495], 0xF7800);
  CHECK_EQ(table[496], 0xF7FFF);
  CHECK_EQ(table[511], 0xF7FFF);
  CHECK_EQ(table[512], 0x100000);
  CHECK_EQ(table[1023], 0x100000);
  CHECK(build_lut(LutKind::Absolute, 0, false, ArrayView<uint32_t>(table)));
  CHECK_EQ(table[16], 0x8000);
  CHECK_EQ(table[527], 0x100000);
  CHECK_EQ(table[528], 0x8000);
  CHECK_EQ(table[1007], 0xF7800);
  CHECK_EQ(table[1008], 0xF7FFF);
  CHECK_EQ(table[1023], 0xF7FFF);
  // Failures.
  CHECK(!build_lut(LutKind::Relu, 0, true, ArrayView<uint32_t>(table)));     // TP_BFLOAT16 layout for ReLU: not what Mesa does
  CHECK(!build_lut(LutKind::Relu, 0, false, ArrayView<uint32_t>(table, kLutEntries - 1)));
  CHECK(!build_lut(LutKind::Logistic, 0, false, ArrayView<uint32_t>(table)));
  CHECK(!build_lut(LutKind::Logistic, bits_of(-1.0f), false, ArrayView<uint32_t>(table)));
  CHECK(!build_lut(LutKind::Logistic, bits_of(0.1f), true, ArrayView<uint32_t>(table)));   // 1024 words, 1040 needed
}

uint32_t host_fp21(float f) {
  // 11.8 evaluated with the host's float.
  uint32_t bits = bits_of(f);
  return fp21_from_f32(bits);
}

// e^x rounded once to binary32 from the host's binary64 exp (glibc's expf is within 0.502 ulp, not always correctly rounded; Mesa
// builds the table with whatever expf its host has, so a table entry may differ from Mesa's by one fp21 step on another libm).
float host_exp(float x) { return static_cast<float>(exp(static_cast<double>(x))); }

uint32_t host_logistic_entry(uint32_t fp21_input, float in_scale) {
  const float x = float_of(f32_from_fp21(fp21_input)) * in_scale;
  volatile float e = host_exp(-x);
  volatile float d = 1.0f + e;
  return host_fp21(1.0f / d);
}

void test_exp() {
  // exp_f32 against e^x rounded once from the host's binary64 exp.
  uint32_t seed = 99, differ = 0;
  for (uint32_t i = 0; i < 200000; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const float x = -100.0f + static_cast<float>(seed >> 8) * (190.0f / 16777216.0f);
    const uint32_t got = exp_f32(bits_of(x)), want = bits_of(host_exp(x));
    if (got != want) {
      const uint32_t distance = got > want ? got - want : want - got;
      if (distance > 1) {
        printf("exp(%a) = 0x%08x, host 0x%08x\n", x, got, want);
        ++g_failed;
        break;
      }
      ++differ;
    }
  }
  if (differ >= 20) printf("exp differs in %u of 200000\n", differ);
  CHECK(differ < 20);   // halfway cases of the binary64 result only
  CHECK_EQ(exp_f32(bits_of(0.0f)), bits_of(1.0f));
  CHECK_EQ(exp_f32(bits_of(100.0f)), 0x7F800000);
  CHECK_EQ(exp_f32(bits_of(-200.0f)), 0);
  CHECK_EQ(exp_f32(0x7FC00000), 0x7FC00000);
  CHECK_EQ(exp_f32(0x7F800000), 0x7F800000);
  CHECK_EQ(exp_f32(0xFF800000), 0);
  CHECK_EQ(logistic_f32(bits_of(0.0f)), bits_of(0.5f));
}

void test_logistic() {
  static const float kScales[] = {0.00390625f, 0.0235294f, 0.1f, 0.5f, 1.0f, 3.7f};
  uint32_t differ = 0;
  for (float scale : kScales) {
    uint32_t table[kLutEntries];
    CHECK(build_lut(LutKind::Logistic, bits_of(scale), false, ArrayView<uint32_t>(table)));
    for (uint32_t i = 0; i < kLutEntries; ++i) {
      uint32_t want = 0;
      if (i < 16) want = host_fp21(0.5f);
      else if (i < 496) want = host_logistic_entry(0x8000 + (i - 16) * 0x800, scale);
      else if (i < 512) want = host_fp21(1.0f);
      else if (i < 529) want = host_fp21(0.5f);
      else if (i < 1008) want = host_logistic_entry(0x108800 + (i - 529) * 0x800, scale);
      else want = host_fp21(0.0f);
      if (table[i] != want) {
        const uint32_t distance = table[i] > want ? table[i] - want : want - table[i];
        if (distance > 1) {
          printf("logistic scale %a entry %u = 0x%x, host 0x%x\n", scale, i, table[i], want);
          ++g_failed;
        }
        ++differ;
      }
    }
    // The TP_BFLOAT16 layout: swapped blocks and the trailer.
    uint32_t wide[kLutBf16Words];
    for (uint32_t& w : wide) w = 0xDEADBEEF;
    CHECK(build_lut(LutKind::Logistic, bits_of(scale), true, ArrayView<uint32_t>(wide)));
    for (uint32_t i = 0; i < kLutEntries; ++i) CHECK_EQ(wide[i ^ 0x100], table[i]);
    CHECK_EQ(wide[1024], 0x05000000);
    for (uint32_t i = 1025; i < kLutBf16Words; ++i) CHECK_EQ(wide[i], 0);
  }
  CHECK(differ <= 2);
}

void test_output_scale() {
  TpOutputScale s;
  // in 0.5 / out 0.25 = 2.0 = 0x40000000: multiplier 0, t = 0x7F - 0x80 = -1, stored as 0x7F.
  CHECK(tp_output_scale(LutKind::Relu, bits_of(0.5f), bits_of(0.25f), &s));
  CHECK_EQ(s.multiplier, 0);
  CHECK_EQ(s.shift, 0x7F);
  // Logistic with the usual output scale 1/256: 1 / out = 256, t = -8 = 0x78 (Mesa's t & 0x1F = 0x18, (t >> 5) & 3 = 3).
  CHECK(tp_output_scale(LutKind::Logistic, 0, bits_of(1.0f / 256.0f), &s));
  CHECK_EQ(s.shift, 0x78);
  CHECK_EQ(s.multiplier, 0);
  // The ends of the signed field: 2^64 (t = -64) is held, 2^65 not; 2^-63 (t = 63) is held, 2^-64 not.
  CHECK(tp_output_scale_from_bits(0x5F800000, &s));
  CHECK_EQ(s.shift, 0x40);
  CHECK(!tp_output_scale_from_bits(0x60000000, &s));
  CHECK(tp_output_scale_from_bits(0x20000000, &s));
  CHECK_EQ(s.shift, 63);
  CHECK(!tp_output_scale_from_bits(0x1F800000, &s));
  // 1.0: t = 0, multiplier 0.
  CHECK(tp_output_scale(LutKind::Relu, bits_of(0.25f), bits_of(0.25f), &s));
  CHECK_EQ(s.multiplier, 0);
  CHECK_EQ(s.shift, 0);
  // Logistic: 1 / out_scale; 1 / 256 = 0x3B800000, t = 0x7F - 0x77 = 8.
  CHECK(tp_output_scale(LutKind::Logistic, 0, bits_of(256.0f), &s));
  CHECK_EQ(s.shift, 8);
  CHECK_EQ(s.multiplier, 0);
  // Rounding: bit 7 set and bits & 0x17F non-zero adds 0x100.
  CHECK(tp_output_scale_from_bits(0x3F000180, &s));   // bit 7, bit 8: + 0x100 -> 0x3F000280
  CHECK_EQ(s.multiplier, 2);
  CHECK_EQ(s.shift, 1);
  CHECK(tp_output_scale_from_bits(0x3F000080, &s));   // bit 7 alone is a tie to even: (bits & 0x17F) = 0, no rounding
  CHECK_EQ(s.multiplier, 0);
  CHECK(tp_output_scale_from_bits(0x3F000081, &s));   // above the tie: + 0x100
  CHECK_EQ(s.multiplier, 1);
  CHECK(tp_output_scale_from_bits(0x3F00007F, &s));   // bit 7 clear: no rounding
  CHECK_EQ(s.multiplier, 0);
  CHECK(tp_output_scale_from_bits(0x3F7FFFFF, &s));   // the rounding carries into the exponent
  CHECK_EQ(s.multiplier, 0);
  CHECK_EQ(s.shift, 0);
  CHECK(!tp_output_scale_from_bits(0, &s));
  CHECK(!tp_output_scale_from_bits(0xBF800000, &s));
  CHECK(!tp_output_scale(LutKind::Absolute, 0, bits_of(1.0f), &s));
}

}  // namespace

int main() {
  test_fp21();
  test_relu_abs();
  test_exp();
  test_logistic();
  test_output_scale();
  if (g_failed) {
    printf("VivVipLutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipLutTest: all passed\n");
  return 0;
}
