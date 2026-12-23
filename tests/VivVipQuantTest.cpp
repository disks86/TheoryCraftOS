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

// Host test of the VIP NPU requantisation parameters (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipQuant, VipNpu.md 11.3), on
// single-precision bit patterns, compared with the host's own float arithmetic for many scales.
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipQuant.hpp"

using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

uint32_t bits_of(float value) {
  return __builtin_bit_cast(uint32_t, value);
}

void test_vendor_values() {
  // The stored v8 job (VendorReference 2): multiplier 0x8081, shift 0xA comes from the scale 0x3A808081.
  VivVipRequant r;
  CHECK(requantisation(0x3A808081, 8, false, &r) == RequantError::None);
  CHECK_EQ(r.multiplier, 0x8081);
  CHECK_EQ(r.shift, 0xA);
  // NN v7: 15 bits of mantissa, shift + 16.
  CHECK(requantisation(0x3F000000, 7, false, &r) == RequantError::None);   // 0.5
  CHECK_EQ(r.shift, 16);
  CHECK_EQ(r.multiplier, 0);
  CHECK(requantisation(0x3A808081, 7, false, &r) == RequantError::None);
  CHECK_EQ(r.shift, 9 + 16);
  CHECK_EQ(r.multiplier, 0x80);
  // NN v8 with NN_FLOAT_POST_MULT: the exponent itself, masked to 7 bits.
  CHECK(requantisation(0x3A808081, 8, true, &r) == RequantError::None);
  CHECK_EQ(r.shift, 117 & 0x7F);
  CHECK_EQ(r.multiplier, 0x8081);
}

void test_failures() {
  VivVipRequant r;
  CHECK(requantisation(0, 8, false, &r) == RequantError::BadScale);
  CHECK(requantisation(0x80000000, 8, false, &r) == RequantError::BadScale);
  CHECK(requantisation(0xBF800000, 8, false, &r) == RequantError::BadScale);   // -1
  CHECK(requantisation(0x00400000, 8, false, &r) == RequantError::BadScale);   // denormal
  CHECK(requantisation(0x7F800000, 8, false, &r) == RequantError::BadScale);   // infinity
  CHECK(requantisation(0x7FC00000, 8, false, &r) == RequantError::BadScale);   // NaN
  CHECK(requantisation(0x3F000000, 6, false, &r) == RequantError::BadVersion);
  // Scales >= 2 on v8 (e >= 128) give a negative shift; tiny ones on v7 a shift above 127.
  CHECK(requantisation(0x40000000, 8, false, &r) == RequantError::ShiftRange);
  CHECK(requantisation(0x3F800000, 8, false, &r) == RequantError::None);       // 1.0: shift 0
  CHECK_EQ(r.shift, 0);
  CHECK(requantisation(0x00800000, 7, false, &r) == RequantError::ShiftRange);
  CHECK(strcmp(requant_error_name(RequantError::ShiftRange), "requantisation shift does not fit 7 bits") == 0);
}

void test_combined_scale_against_host() {
  // in x weight / out on the soft-float path must equal the host's single-precision result bit for bit.
  uint32_t seed = 12345, checked = 0;
  for (uint32_t i = 0; i < 20000; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const float in = 0.0001f + static_cast<float>(seed % 100000) / 9973.0f;
    seed = seed * 1664525u + 1013904223u;
    const float weight = 0.00001f + static_cast<float>(seed % 100000) / 99991.0f;
    seed = seed * 1664525u + 1013904223u;
    const float out = 0.001f + static_cast<float>(seed % 100000) / 7919.0f;
    volatile float product = in * weight;
    volatile float ratio = product / out;
    const uint32_t expected = bits_of(ratio);
    const uint32_t got = combined_scale_bits(bits_of(in), bits_of(weight), bits_of(out));
    if (got != expected) {
      printf("scale %u: 0x%08x, host 0x%08x\n", i, got, expected);
      ++g_failed;
      break;
    }
    ++checked;
  }
  CHECK_EQ(checked, 20000);
  CHECK_EQ(combined_scale_bits(bits_of(0.5f), bits_of(0.25f), bits_of(0.125f)), 0x3F800000);
  CHECK_EQ(combined_scale_bits(0, bits_of(0.25f), bits_of(0.125f)), 0);
  CHECK_EQ(combined_scale_bits(bits_of(1.0f), bits_of(-1.0f), bits_of(0.125f)), 0);
  // An underflowing result is refused (0) rather than handed on as a denormal.
  CHECK_EQ(combined_scale_bits(bits_of(1e-30f), bits_of(1e-30f), bits_of(1.0f)), 0);
}

}  // namespace

int main() {
  test_vendor_values();
  test_failures();
  test_combined_scale_against_host();
  if (g_failed) {
    printf("VivVipQuantTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipQuantTest: all passed\n");
  return 0;
}
