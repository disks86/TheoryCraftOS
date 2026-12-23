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

// The L3 configuration of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11: the choice over the weight vectors (worked out by
// hand with the document's normalized sums), the register values of each chip against the field table, the partition sizes, the
// programming sequence word for word, and the failure paths (no room, a configuration that is not the chip's).
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7L3.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kTlbScratch = 0x00100080;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

uint32_t choose(uint16_t device, const L3Needs& needs) {
  const Gen7Variant v = variant(device);
  uint32_t index = 99;
  if (choose_l3_config(v, default_l3_weights(v, needs), &index) != MemStatus::Ok) return 98;
  return index;
}

// A floating-point reference of the document's rule (host only): normalized vectors, smallest sum of absolute differences.
uint32_t choose_reference(const Gen7Variant& v, const L3Weights& w) {
  double ws = 0;
  for (uint16_t x : w.w) ws += x;
  const auto configs = l3_configs(v);
  double best = 1e30;
  uint32_t index = 99;
  for (uint32_t k = 0; k < configs.size(); ++k) {
    const doc::L3Config& c = configs[k];
    if (w.w[doc::kSlm] && !c.ways[doc::kSlm]) continue;
    if (w.w[doc::kUrb] && !c.ways[doc::kUrb]) continue;
    if (w.w[doc::kDc] && !c.ways[doc::kDc] && !c.ways[doc::kAll]) continue;
    double cs = 0;
    for (uint8_t x : c.ways) cs += x;
    double d = 0;
    for (uint32_t i = 0; i < doc::kL3PartitionCount; ++i) {
      const double a = w.w[i] / ws, b = c.ways[i] / cs;
      d += a > b ? a - b : b - a;
    }
    if (d < best - 1e-12) {
      best = d;
      index = k;
    }
  }
  return index;
}

void test_choice() {
  // Defaults without DC or SLM select configuration 0 on every chip (section 11).
  for (uint16_t d : {0x0156, 0x0162, 0x0155, 0x0402, 0x0412, 0x0422}) CHECK(choose(d, {}) == 0);
  // DC 0.1 on Ivy Bridge: configuration 8 (URB 28, DC 4, RO 32) is closest (0.078 against 0.452 for configuration 1).
  CHECK(choose(0x0162, {true, true, false}) == 8);
  CHECK(choose(0x0412, {true, true, false}) == 8);
  // Compute with SLM and DC, no URB: configuration 9; with SLM only: 13 (the DC rule excludes 13 above).
  CHECK(choose(0x0162, {false, true, true}) == 9);
  CHECK(choose(0x0162, {false, false, true}) == 13);
  // Bay Trail with SLM (URB 1, RO 0.5, SLM 1): configuration 6 (0.2 against 0.333 and 0.367).
  CHECK(choose(0x0155, {true, false, true}) == 6);
  // Bay Trail with DC: configurations 2, 3, 4 are the candidates without SLM.
  CHECK(choose(0x0155, {true, true, false}) == choose_reference(variant(0x0155), default_l3_weights(variant(0x0155), {true, true, false})));

  // Every weight vector with components 0..10 in four partitions: the exact choice equals the floating-point reference.
  uint32_t compared = 0;
  for (uint16_t d : {0x0162, 0x0155}) {
    const Gen7Variant v = variant(d);
    for (uint16_t slm = 0; slm <= 10; slm += 2)
      for (uint16_t urb = 0; urb <= 10; urb += 2)
        for (uint16_t dc = 0; dc <= 10; ++dc)
          for (uint16_t ro = 0; ro <= 10; ++ro) {
            L3Weights w;
            w.w[doc::kSlm] = slm, w.w[doc::kUrb] = urb, w.w[doc::kDc] = dc, w.w[doc::kRo] = ro;
            uint32_t index = 99;
            const MemStatus s = choose_l3_config(v, w, &index);
            if (slm + urb + dc + ro == 0) {
              CHECK(s == MemStatus::BadArgument && index == 99);
              continue;
            }
            const uint32_t expected = choose_reference(v, w);
            if (expected == 99) CHECK(s == MemStatus::Unsupported);
            else CHECK(s == MemStatus::Ok && index == expected);
            ++compared;
          }
  }
  CHECK(compared > 8000);

  // A weight on a partition no configuration of the chip has is still answered (the closest), and an all-zero vector is refused.
  L3Weights all;
  all.w[doc::kAll] = 10;
  uint32_t index = 99;
  CHECK(choose_l3_config(variant(0x0162), all, &index) == MemStatus::Ok && index < 14);
  CHECK(choose_l3_config(variant(0x0162), L3Weights{}, &index) == MemStatus::BadArgument);
}

void test_registers() {
  L3Registers r;
  const Gen7Variant ivb = variant(0x0162), byt = variant(0x0155), hsw = variant(0x0412);
  // Credits only (section 11's stated values).
  CHECK(l3_sqcreg1_credits(ivb) == 0x00730000 && l3_sqcreg1_credits(variant(0x0156)) == 0x00730000);
  CHECK(l3_sqcreg1_credits(byt) == 0x00d30000);
  CHECK(l3_sqcreg1_credits(hsw) == 0x00610000 && l3_sqcreg1_credits(variant(0x0422)) == 0x00610000);

  // Ivy Bridge configuration 0 (URB 32, RO 32): DC is converted to uncached; IS, C and T are in RO.
  CHECK(l3_registers(ivb, l3_configs(ivb)[0], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x01730000 && r.cntlreg2 == 0x00080040 && r.cntlreg3 == 0 && !r.haswell);
  // Configuration 2 (URB 32, DC 4, IS 8, C 4, T 16): nothing uncached.
  CHECK(l3_registers(ivb, l3_configs(ivb)[2], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x00730000 && r.cntlreg2 == 0x00800040 && r.cntlreg3 == 0x00080410);
  // Configuration 7 (URB 32, IS 16, T 16): DC and C uncached.
  CHECK(l3_registers(ivb, l3_configs(ivb)[7], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x05730000 && r.cntlreg2 == 0x00000040 && r.cntlreg3 == 0x00080020);
  // Configuration 9 (SLM 16, URB 16, DC 16, RO 16): SLM enable and URB low bandwidth.
  CHECK(l3_registers(ivb, l3_configs(ivb)[9], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x00730000 && r.cntlreg2 == 0x020400a1 && r.cntlreg3 == 0);

  // Bay Trail: URB allocation = URB ways - 32, no URB low bandwidth with SLM.
  CHECK(l3_registers(byt, l3_configs(byt)[0], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x01d30000 && r.cntlreg2 == 0x00080040 && r.cntlreg3 == 0);
  CHECK(l3_registers(byt, l3_configs(byt)[5], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x00d30000 && r.cntlreg2 == 0x02040001);
  CHECK(l3_registers(byt, l3_configs(byt)[1], &r) == MemStatus::Ok && r.cntlreg2 == ((48u << 1) | (16u << 14)));

  // Haswell: the atomics registers follow the DC partition.
  CHECK(l3_registers(hsw, l3_configs(hsw)[0], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x01610000 && r.cntlreg2 == 0x00080040 && r.haswell && r.scratch1 == 0x08000000 && r.row_chicken3 == 0x00400040);
  CHECK(l3_registers(hsw, l3_configs(hsw)[1], &r) == MemStatus::Ok);
  CHECK(r.sqcreg1 == 0x00610000 && r.cntlreg2 == 0x02040040 && r.scratch1 == 0 && r.row_chicken3 == 0x00400000);

  // Configurations that are not the chip's.
  doc::L3Config bad = l3_configs(byt)[0];
  bad.ways[doc::kUrb] = 16;   // Bay Trail keeps 32 URB ways
  r.sqcreg1 = 0x1234;
  CHECK(l3_registers(byt, bad, &r) == MemStatus::Invalid && r.sqcreg1 == 0x1234);
  doc::L3Config all = l3_configs(hsw)[0];
  all.ways[doc::kAll] = 8;    // Haswell has no ALL field
  CHECK(l3_registers(hsw, all, &r) == MemStatus::Invalid);
  CHECK(l3_registers(ivb, all, &r) == MemStatus::Ok && (r.cntlreg2 & 0x3f00) == (8u << 8) && (r.sqcreg1 & 0x0f000000) == 0);
  doc::L3Config wide = l3_configs(ivb)[0];
  wide.ways[doc::kT] = 64;    // 6-bit fields
  CHECK(l3_registers(ivb, wide, &r) == MemStatus::Invalid);
  wide = l3_configs(ivb)[0];
  wide.ways[doc::kRo] = 64;
  CHECK(l3_registers(ivb, wide, &r) == MemStatus::Invalid);

  // Every configuration of every chip encodes, and its fields read back.
  for (uint16_t d : {0x0156, 0x0162, 0x0155, 0x0402, 0x0412, 0x0422}) {
    const Gen7Variant v = variant(d);
    for (const doc::L3Config& c : l3_configs(v)) {
      CHECK(l3_registers(v, c, &r) == MemStatus::Ok);
      CHECK(((r.cntlreg2 >> 1) & 0x3f) == c.ways[doc::kUrb] - (v.byt() ? 32u : 0u));
      CHECK(((r.cntlreg2 >> 14) & 0x3f) == c.ways[doc::kRo] && ((r.cntlreg2 >> 21) & 0x3f) == c.ways[doc::kDc]);
      CHECK((r.cntlreg2 & 1) == (c.ways[doc::kSlm] != 0 ? 1u : 0u));
      CHECK(((r.cntlreg3 >> 1) & 0x3f) == c.ways[doc::kIs] && ((r.cntlreg3 >> 8) & 0x3f) == c.ways[doc::kC] &&
            ((r.cntlreg3 >> 15) & 0x3f) == c.ways[doc::kT]);
      CHECK(((r.sqcreg1 >> 24) & 1) == (l3_has_dc(c) ? 0u : 1u));
      CHECK((r.cntlreg2 & ((1u << 20) | (1u << 27))) == 0 && (r.cntlreg3 & ((1u << 7) | (1u << 14) | (1u << 21))) == 0);
    }
  }
}

void test_sizes() {
  // Way size = 2 KiB x banks: Ivy Bridge GT2 configuration 0 has a 256 KiB URB (the document's example).
  CHECK(l3_urb_kib(variant(0x0162), l3_configs(variant(0x0162))[0]) == 256);
  CHECK(l3_urb_kib(variant(0x0156), l3_configs(variant(0x0156))[0]) == 128);
  CHECK(l3_urb_kib(variant(0x0155), l3_configs(variant(0x0155))[0]) == 128);
  CHECK(l3_urb_kib(variant(0x0412), l3_configs(variant(0x0412))[0]) == 256);
  CHECK(l3_urb_kib(variant(0x0422), l3_configs(variant(0x0422))[0]) == 512);
  CHECK(l3_partition_kib(variant(0x0402), 16) == 64);
}

void test_emit() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0412);
  uint32_t space[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl pcs(ivb, kTlbScratch);
  CHECK(emit_l3_config(w, pcs, ivb, l3_configs(ivb)[0]) == MemStatus::Ok);
  const uint32_t expected_ivb[] = {0x7a000002, 0x00100020, 0, 0,                         // DC flush | CS stall
                                   0x7a000002, 0x00100c0e, 0, 0,                         // invalidates, CS stall, stall at scoreboard
                                   0x7a000002, 0x00100020, 0, 0,                         // DC flush | CS stall
                                   0x11000001, 0xb010, 0x01730000,                       // L3SQCREG1
                                   0x11000001, 0xb020, 0x00080040,                       // L3CNTLREG2
                                   0x11000001, 0xb024, 0x00000000};                      // L3CNTLREG3
  CHECK(w.count() == sizeof(expected_ivb) / 4);
  for (uint32_t i = 0; i < sizeof(expected_ivb) / 4 && i < w.count(); ++i) CHECK(space[i] == expected_ivb[i]);
  CHECK(pcs.since_cs_stall() == 0);

  IntelMemCommandWriter h{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl pch(hsw, kTlbScratch);
  CHECK(emit_l3_config(h, pch, hsw, l3_configs(hsw)[1]) == MemStatus::Ok);
  CHECK(h.count() == 27);
  CHECK(space[14] == 0x00610000 && space[17] == 0x02040040 && space[20] == 0);
  CHECK(space[21] == 0x11000001 && space[22] == 0xb038 && space[23] == 0);
  CHECK(space[24] == 0x11000001 && space[25] == 0xe49c && space[26] == 0x00400000);

  // No room: nothing written, the PIPE_CONTROL count kept.
  for (uint32_t room = 0; room < 21; ++room) {
    uint32_t small[21] = {};
    IntelMemCommandWriter s{ArrayView<uint32_t>(small, room)};
    IntelGen7PipeControl p(ivb, kTlbScratch);
    p.observe(0);
    p.observe(0);
    CHECK(emit_l3_config(s, p, ivb, l3_configs(ivb)[0]) == MemStatus::NoSpace);
    CHECK(s.count() == 0 && p.since_cs_stall() == 2);
  }
  // A configuration that does not encode writes nothing.
  doc::L3Config bad = l3_configs(hsw)[0];
  bad.ways[doc::kAll] = 4;
  IntelMemCommandWriter b{ArrayView<uint32_t>(space)};
  CHECK(emit_l3_config(b, pch, hsw, bad) == MemStatus::Invalid && b.count() == 0);
}

}  // namespace

int main() {
  test_choice();
  test_registers();
  test_sizes();
  test_emit();
  if (g_failed) {
    printf("IntelGen7L3Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7L3Test: all passed\n");
  return 0;
}
