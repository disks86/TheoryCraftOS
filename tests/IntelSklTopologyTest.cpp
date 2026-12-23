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

// Gen9 topology (docs/Hardware/Intel/Gen9Skylake.md 3.2, 3.3, 1.3, 15.4): fuse decodes worked out by hand from the document.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::MemStatus;
using drivertest::skl_identity;

namespace {

constexpr uint32_t slices(uint32_t mask) { return mask << 25; }
constexpr uint32_t disabled_subslices(uint32_t mask) { return mask << 20; }
constexpr uint32_t media(uint32_t value) { return value << 18; }

void test_gt2() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x7);   // SKL GT2: 1 x 3 x 8
  const uint32_t eu[3] = {0, 0, 0};
  IntelSklTopology t;
  CHECK(decode_topology(id, slices(1) | disabled_subslices(0x8), eu, &t) == MemStatus::Ok);
  CHECK(t.slice_mask == 1 && t.subslice_mask == 0x7 && t.slice_count == 1 && t.subslices_per_slice == 3);
  CHECK(t.subslice_total == 3 && t.eu_total == 24 && t.eu_per_subslice == 8);
  CHECK(t.eus[0][0] == 8 && t.eus[0][2] == 8 && t.eus[0][3] == 0 && t.eus[1][0] == 0);
  CHECK(!t.slice_power_gating && !t.subslice_power_gating && t.eu_power_gating && !t.pooled_eu && t.min_eu_in_pool == 0);
  CHECK(t.power_clock_state() == (kRpcsEnable | (8u << 4) | 8u));   // only EU gating: 0x80000088
  CHECK(t.first_slice() == 0 && t.first_subslice() == 0);
  CHECK(t.subslice_7eu[0] == 0);
  const IntelSklLimits l = limits_of(id);
  CHECK(l.l3_banks == 4 && l.max_vs_threads == 336 && l.max_cs_threads == 56 && l.max_ps_threads_per_psd == 64);
  CHECK(vfe_max_threads(l, t) == 56 * 3 - 1);
}

void test_gt3_and_seven_eu() {
  const IntelSklIdentity id = skl_identity(0x1926, 0);   // SKL GT3: 2 x 3 x 8
  // Slice 0 subslice 1 has one EU fused off (7 EUs); slice 1 subslice 0 and 2 have one off each (two 7-EU subslices).
  const uint32_t eu[3] = {0x0100u, 0x010001u, 0xFFFFFFFFu};   // the third slice is fused off: its register is not looked at
  IntelSklTopology t;
  CHECK(decode_topology(id, slices(0x3) | disabled_subslices(0x8), eu, &t) == MemStatus::Ok);
  CHECK(t.slice_count == 2 && t.subslice_total == 6 && t.eu_total == 45 && t.eu_per_subslice == 8);   // ceil(45 / 6)
  CHECK(t.subslice_7eu[0] == 0x2 && t.subslice_7eu[1] == 0x5);
  CHECK(t.slice_power_gating && !t.subslice_power_gating && t.eu_power_gating);
  CHECK(t.power_clock_state() == (kRpcsEnable | kRpcsSliceCountRequest | (2u << 15) | (8u << 4) | 8u));
  CHECK((t.engines & engine_bit(Engine::Vcs1)) != 0 && (t.engines & engine_bit(Engine::Vcs0)) != 0);
  // The media pair field on a two-pair part (1.3).
  CHECK(decode_topology(id, slices(0x3) | disabled_subslices(0x8) | media(1), eu, &t) == MemStatus::Ok);
  CHECK((t.engines & engine_bit(Engine::Vcs0)) == 0 && (t.engines & engine_bit(Engine::Vcs1)) != 0 && t.media_pair_fuse == 1);
  CHECK(decode_topology(id, slices(0x3) | disabled_subslices(0x8) | media(2), eu, &t) == MemStatus::Ok);
  CHECK((t.engines & engine_bit(Engine::Vcs0)) != 0 && (t.engines & engine_bit(Engine::Vcs1)) == 0);
  CHECK(decode_topology(id, slices(0x3) | disabled_subslices(0x8) | media(3), eu, &t) == MemStatus::Invalid);
  // A single-pair part ignores the field.
  const IntelSklIdentity gt2 = skl_identity(0x1912, 0);
  CHECK(decode_topology(gt2, slices(1) | media(3), eu, &t) == MemStatus::Ok);
  CHECK((t.engines & engine_bit(Engine::Vcs0)) != 0);
  // The first enabled slice and subslice (MCR default).
  CHECK(decode_topology(id, slices(0x2) | disabled_subslices(0x9), eu, &t) == MemStatus::Ok);
  CHECK(t.first_slice() == 1 && t.first_subslice() == 1 && t.subslice_mask == 0x6);
}

void test_lp() {
  // Broxton 3 x 6: two EUs of every subslice fused off (bits 7:6 of each byte).
  const IntelSklIdentity bxt = skl_identity(0x5A84, 0xC);
  const uint32_t eu[3] = {0x00C0C0C0u, 0, 0};
  IntelSklTopology t;
  // Bits 27:26 and 23 are not looked at on LP (one slice, subslice positions 0 to 2).
  CHECK(decode_topology(bxt, slices(0x7) | disabled_subslices(0x8), eu, &t) == MemStatus::Ok);
  CHECK(t.slice_mask == 1 && t.subslice_mask == 0x7 && t.eu_total == 18 && t.eu_per_subslice == 6);
  CHECK(!t.slice_power_gating && t.subslice_power_gating && t.eu_power_gating && t.pooled_eu && t.min_eu_in_pool == 9);
  CHECK(t.power_clock_state() == (kRpcsEnable | kRpcsSubsliceCountRequest | (3u << 8) | (6u << 4) | 6u));
  CHECK((t.engines & engine_bit(Engine::Vcs1)) == 0);
  // Gemini Lake 2 x 6: subslice 2 off; no pool.
  const IntelSklIdentity glk = skl_identity(0x3185, 0x3);
  CHECK(decode_topology(glk, slices(1) | disabled_subslices(0x4), eu, &t) == MemStatus::Ok);
  CHECK(t.subslices_per_slice == 2 && t.eu_total == 12 && !t.pooled_eu && t.min_eu_in_pool == 0 && t.subslice_power_gating);
  // A part with one subslice and two EUs: no capability, R_PWR_CLK_STATE 0.
  const uint32_t two[3] = {0xFCu, 0, 0};
  CHECK(decode_topology(glk, slices(1) | disabled_subslices(0x6), two, &t) == MemStatus::Ok);
  CHECK(t.eu_total == 2 && !t.eu_power_gating && !t.subslice_power_gating && t.power_clock_state() == 0);
}

void test_invalid() {
  const IntelSklIdentity id = skl_identity(0x1912, 0);
  const uint32_t eu[3] = {0, 0, 0};
  IntelSklTopology t;
  t.eu_total = 77;
  CHECK(decode_topology(id, 0, eu, &t) == MemStatus::Invalid);   // no slice
  CHECK(decode_topology(id, slices(1) | disabled_subslices(0xF), eu, &t) == MemStatus::Invalid);   // no subslice
  CHECK(decode_topology(id, 0xFFFFFFFFu, eu, &t) == MemStatus::Dead);
  const uint32_t dead[3] = {0xFFFFFFFFu, 0, 0};
  CHECK(decode_topology(id, slices(1), dead, &t) == MemStatus::Dead);
  CHECK(t.eu_total == 77);   // untouched on failure
  CHECK(decode_topology(id, slices(1), eu, nullptr) == MemStatus::BadArgument);
}

void test_limits() {
  CHECK(limits_of(skl_identity(0x1902, 0)).max_cs_threads == 56);    // SKL GT1
  CHECK(limits_of(skl_identity(0x5902, 0)).max_cs_threads == 42);    // KBL GT1
  CHECK(limits_of(skl_identity(0x1902, 0)).urb_max[3] == 640);
  CHECK(limits_of(skl_identity(0x5902, 0)).urb_max[3] == 256);
  CHECK(limits_of(skl_identity(0x3E90, 0)).urb_max[3] == 256);       // CFL GT1
  CHECK(limits_of(skl_identity(0x9BA4, 0)).urb_max[3] == 256);       // CML GT1 (as Coffee Lake)
  CHECK(limits_of(skl_identity(0x1902, 0)).urb_max[0] == 928 && limits_of(skl_identity(0x1912, 0)).urb_max[0] == 1856);
  CHECK(limits_of(skl_identity(0x5913, 0)).max_cs_threads == 42 && limits_of(skl_identity(0x5913, 0)).l3_banks == 4);
  CHECK(limits_of(skl_identity(0x1913, 0)).design_eus_per_subslice == 6);   // SKL GT1.5 (1.1 resolution)
  CHECK(limits_of(skl_identity(0x1926, 0)).l3_banks == 8 && limits_of(skl_identity(0x1932, 0)).l3_banks == 12);
  CHECK(limits_of(skl_identity(0x1932, 0)).urb_limit_kib == 1008 && limits_of(skl_identity(0x1926, 0)).urb_limit_kib == 0);
  const IntelSklLimits bxt2 = limits_of(skl_identity(0x5A85, 0));
  CHECK(bxt2.l3_banks == 1 && bxt2.max_vs_threads == 56 && bxt2.max_cs_threads == 36 && bxt2.urb_max[0] == 352 && bxt2.urb_min[3] == 2);
  CHECK(limits_of(skl_identity(0x3185, 0)).l3_banks == 2);
  const IntelSklLimits glk3 = limits_of(skl_identity(0x3184, 0));
  CHECK(glk3.max_vs_threads == 112 && glk3.urb_max[1] == 256 && glk3.urb_max[2] == 416 && glk3.l3_banks == 2);
  const IntelSklLimits big = limits_of(skl_identity(0x1912, 0));
  CHECK(big.urb_min[0] == 64 && big.urb_min[1] == 0 && big.urb_min[2] == 34 && big.urb_min[3] == 16 && big.push_constant_kib == 32);
  CHECK(big.urb_max[1] == 672 && big.urb_max[2] == 1120);
}

void test_read() {
  drivertest::FakeIntelSklGt gt(skl_identity(0x1926, 0));
  gt.set_fuses(slices(0x3) | disabled_subslices(0x8), {0x0100u, 0, 0x12345678u});
  CHECK(gt.forcewake().reset() == hardware::intel_mem::ForcewakeStatus::Ok);
  IntelSklTopology t;
  CHECK(read_topology(gt.uncore(), gt.identity(), &t) == MemStatus::Ok);
  CHECK(t.eu_total == 47 && t.subslice_7eu[0] == 0x2);
  CHECK(gt.bar0().read_count(0x9134) == 1 && gt.bar0().read_count(0x9138) == 1 && gt.bar0().read_count(0x913C) == 0);
  // Several threads read at once (the uncore serialises the wells).
  std::vector<std::thread> threads;
  int bad = 0;
  for (int n = 0; n < 4; ++n)
    threads.emplace_back([&] {
      for (int i = 0; i < 50; ++i) {
        IntelSklTopology mine;
        if (read_topology(gt.uncore(), gt.identity(), &mine) != MemStatus::Ok || mine.eu_total != 47) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
      }
    });
  for (std::thread& t2 : threads) t2.join();
  CHECK(bad == 0);
  gt.bar0().set_dead(true);
  CHECK(read_topology(gt.uncore(), gt.identity(), &t) != MemStatus::Ok);
}

void test_no_wake() {
  drivertest::FakeIntelSklGt gt(skl_identity(0x1912, 0));
  CHECK(gt.forcewake().reset() == hardware::intel_mem::ForcewakeStatus::Ok);
  gt.refuse_wake(true);
  IntelSklTopology t;
  CHECK(read_topology(gt.uncore(), gt.identity(), &t) == MemStatus::NoWake);
}

}  // namespace

int main() {
  test_gt2();
  test_gt3_and_seven_eu();
  test_lp();
  test_invalid();
  test_limits();
  test_read();
  test_no_wake();
  if (g_failed) {
    printf("IntelSklTopologyTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklTopologyTest: all passed\n");
  return 0;
}
