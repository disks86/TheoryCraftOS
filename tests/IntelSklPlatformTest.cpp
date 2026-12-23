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

// Gen9 identification (docs/Hardware/Intel/Gen9Skylake.md 1.1 to 1.3) and the generated tables.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::Platform;

namespace {

// The hand-written offsets agree with the generated register table.
static_assert(kFuse2 == reg::kGen8Fuse2);
static_assert(wa::kL3sqcreg4 == reg::kGen8L3sqcreg4);
static_assert(wa::kGtMode == reg::kGen7GtMode);
static_assert(wa::kMcrSelector == reg::kGen8McrSelector);
static_assert(wa::kCsChicken1 == genxml::CsChicken1::kOffset);
static_assert(genxml::L3cntlreg::kOffset == 0x7034);
static_assert(genxml::L3cntlreg::kUrbAllocation.shift == 1 && genxml::L3cntlreg::kUrbAllocation.bits == 7);
static_assert(genxml::L3cntlreg::kAllAllocation.shift == 25 && genxml::L3cntlreg::kAllAllocation.bits == 7);

struct Expect {
  uint16_t id;
  Platform platform;
  GtSize gt;
};

void test_table() {
  CHECK(kDeviceCount == 97);
  for (uint32_t i = 1; i < kDeviceCount; ++i) CHECK(kDeviceTable[i - 1].device_id < kDeviceTable[i].device_id);
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    const DeviceEntry* e = find_device(kDeviceTable[i].device_id);
    CHECK(e == &kDeviceTable[i]);
    CHECK(strlen(e->name) > 0 && strlen(e->label) > 0);
  }
  // The resolutions of 1.1.
  const Expect expect[] = {
      {0x1902, Platform::Skylake, GtSize::Gt1},     {0x1912, Platform::Skylake, GtSize::Gt2},
      {0x1913, Platform::Skylake, GtSize::Gt1_5},   {0x1915, Platform::Skylake, GtSize::Gt1_5},
      {0x1917, Platform::Skylake, GtSize::Gt1_5},   {0x1926, Platform::Skylake, GtSize::Gt3},
      {0x192A, Platform::Skylake, GtSize::Gt4},     {0x193D, Platform::Skylake, GtSize::Gt4},
      {0x0A84, Platform::Broxton, GtSize::Lp3x6},   {0x1A85, Platform::Broxton, GtSize::Lp2x6},
      {0x5A84, Platform::Broxton, GtSize::Lp3x6},   {0x5A85, Platform::Broxton, GtSize::Lp2x6},
      {0x3184, Platform::Geminilake, GtSize::Lp3x6}, {0x3185, Platform::Geminilake, GtSize::Lp2x6},
      {0x5913, Platform::KabyLake, GtSize::Gt1_5},  {0x5917, Platform::KabyLake, GtSize::Gt2},
      {0x593B, Platform::KabyLake, GtSize::Gt4},    {0x591C, Platform::KabyLake, GtSize::Gt2},
      {0x87C0, Platform::KabyLake, GtSize::Gt2},    {0x87CA, Platform::CoffeeLake, GtSize::Gt2},
      {0x3E92, Platform::CoffeeLake, GtSize::Gt2},  {0x3EA5, Platform::CoffeeLake, GtSize::Gt3},
      {0x3EA0, Platform::CoffeeLake, GtSize::Gt2},  {0x3EA2, Platform::CoffeeLake, GtSize::Gt3},
      {0x9BA0, Platform::CometLake, GtSize::Gt1},   {0x9BAB, Platform::CometLake, GtSize::Gt1},
      {0x9BC0, Platform::CometLake, GtSize::Gt2},   {0x9BCB, Platform::CometLake, GtSize::Gt2},
      {0x9BF6, Platform::CometLake, GtSize::Gt2},
  };
  for (const Expect& x : expect) {
    IntelSklIdentity id;
    CHECK(identify(x.id, 0, &id));
    CHECK(id.platform == x.platform);
    CHECK(id.gt == x.gt);
    CHECK(id.device_id == x.id);
  }
  IntelSklIdentity id;
  CHECK(!identify(0x1234, 0, &id));     // not a Gen9 ID
  CHECK(!identify(0x3E9F, 0, &id));     // not in the table
  CHECK(!identify(0x0000, 0, &id));
  CHECK(!identify(0xFFFF, 0, &id));
  CHECK(!identify(0x1912, 0, nullptr));
  CHECK(find_device(0x1911) == nullptr);
  // LP classification and the memory-and-submission device.
  CHECK(identify(0x5A84, 0xB, &id) && id.lp() && !id.big_core() && id.broxton());
  CHECK(id.mem_device().platform == Platform::Broxton && id.mem_device().gen() == 9);
  CHECK(identify(0x9BC5, 0, &id) && id.comet_lake() && id.coffee_or_comet() && !id.coffee_lake() && id.big_core());
}

void test_steppings() {
  struct Row {
    Platform platform;
    uint8_t revision;
    Stepping stepping;
  };
  const Row rows[] = {
      {Platform::Skylake, 0x0, Stepping::G0},   {Platform::Skylake, 0x5, Stepping::G0},   {Platform::Skylake, 0x6, Stepping::G0},
      {Platform::Skylake, 0x7, Stepping::H0},   {Platform::Skylake, 0x8, Stepping::J0},   {Platform::Skylake, 0x9, Stepping::J0},
      {Platform::Skylake, 0xA, Stepping::I1},   {Platform::Skylake, 0xB, Stepping::Future}, {Platform::Skylake, 0xFF, Stepping::Future},
      {Platform::KabyLake, 0x0, Stepping::B0},  {Platform::KabyLake, 0x1, Stepping::B0},  {Platform::KabyLake, 0x2, Stepping::C0},
      {Platform::KabyLake, 0x3, Stepping::D0},  {Platform::KabyLake, 0x4, Stepping::F0},  {Platform::KabyLake, 0x5, Stepping::C0},
      {Platform::KabyLake, 0x6, Stepping::D1},  {Platform::KabyLake, 0x7, Stepping::G0},  {Platform::KabyLake, 0x8, Stepping::Future},
      {Platform::Broxton, 0x0, Stepping::C0},   {Platform::Broxton, 0xA, Stepping::C0},   {Platform::Broxton, 0xB, Stepping::C0},
      {Platform::Broxton, 0xC, Stepping::D0},   {Platform::Broxton, 0xD, Stepping::E0},   {Platform::Broxton, 0xE, Stepping::Future},
      {Platform::Geminilake, 0x0, Stepping::B0}, {Platform::Geminilake, 0x3, Stepping::B0}, {Platform::Geminilake, 0x4, Stepping::Future},
      {Platform::CoffeeLake, 0x0, Stepping::None}, {Platform::CoffeeLake, 0x9, Stepping::None}, {Platform::CometLake, 0x5, Stepping::None},
  };
  for (const Row& r : rows) CHECK(stepping_for(r.platform, r.revision) == r.stepping);
  // Comparisons order by name: I1 is before J0 although its revision (0xA) is after J0's (0x9).
  CHECK(Stepping::I1 < Stepping::J0 && Stepping::G0 < Stepping::H0 && Stepping::J0 < Stepping::Future);
  IntelSklIdentity id;
  CHECK(identify(0x1912, 0x6, &id));
  CHECK(id.stepping_before(Platform::Skylake, Stepping::H0));
  CHECK(!id.stepping_before(Platform::KabyLake, Stepping::C0));   // another platform's condition never holds
  CHECK(identify(0x1912, 0x7, &id) && !id.stepping_before(Platform::Skylake, Stepping::H0));
  CHECK(identify(0x5916, 0x2, &id) && id.stepping_from(Platform::KabyLake, Stepping::C0) && id.stepping_before(Platform::KabyLake, Stepping::F0));
  CHECK(strcmp(stepping_name(Stepping::D1), "D1") == 0 && strcmp(stepping_name(Stepping::Future), "future") == 0);
}

void test_features_and_engines() {
  IntelSklIdentity id;
  CHECK(identify(0x1912, 0, &id));
  IntelSklFeatures f = features_of(id);
  CHECK(f.engines == (engine_bit(Engine::Rcs0) | engine_bit(Engine::Bcs0) | engine_bit(Engine::Vcs0) | engine_bit(Engine::Vecs0)));
  CHECK(f.has_llc && f.coherent_ggtt && f.crystal_khz == 24000 && f.expected_timestamp_khz == 12000 && !f.astc_hdr);
  CHECK(f.threads_per_eu == 7 && f.dma_address_bits == 39 && !f.second_vebox);
  CHECK(f.render_context_pages == 22 && f.other_context_pages == 2);
  CHECK(identify(0x3EA5, 0, &id));   // CFL GT3
  f = features_of(id);
  CHECK((f.engines & engine_bit(Engine::Vcs1)) != 0 && f.second_vebox);
  CHECK(identify(0x3184, 0, &id));   // GLK
  f = features_of(id);
  CHECK(!f.has_llc && !f.coherent_ggtt && f.crystal_khz == 19200 && f.expected_timestamp_khz == 19200 && f.astc_hdr && f.threads_per_eu == 6);
  CHECK((f.engines & engine_bit(Engine::Vcs1)) == 0);
  // Engine bases, reset bits, interrupt banks, MOCS tables (3.1, 14, 9.4).
  CHECK(engine_info(Engine::Rcs0).base == 0x02000 && engine_info(Engine::Rcs0).reset_bit == 2u && engine_info(Engine::Rcs0).mocs_base == 0xC800);
  CHECK(engine_info(Engine::Vcs0).base == 0x12000 && engine_info(Engine::Vcs0).reset_bit == 4u && engine_info(Engine::Vcs0).interrupt_bank == 1);
  CHECK(engine_info(Engine::Vcs1).base == 0x1C000 && engine_info(Engine::Vcs1).reset_bit == 0x80u && engine_info(Engine::Vcs1).interrupt_shift == 16);
  CHECK(engine_info(Engine::Vecs0).base == 0x1A000 && engine_info(Engine::Vecs0).reset_bit == 0x10u && engine_info(Engine::Vecs0).interrupt_bank == 3);
  CHECK(engine_info(Engine::Bcs0).base == 0x22000 && engine_info(Engine::Bcs0).reset_bit == 8u && engine_info(Engine::Bcs0).interrupt_shift == 16);
  CHECK(engine_info(Engine::Bcs0).mocs_base == 0xCC00 && engine_info(Engine::Vecs0).mocs_base == 0xCB00 && engine_info(Engine::Vcs1).mocs_base == 0xCA00);
}

}  // namespace

int main() {
  test_table();
  test_steppings();
  test_features_and_engines();
  if (g_failed) {
    printf("IntelSklPlatformTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklPlatformTest: all passed\n");
  return 0;
}
