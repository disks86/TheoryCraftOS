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

// Virtualisation of docs/Hardware/Intel/Gen12XeLP.md 13.6 (K7): the SR-IOV list, VF_CAP_REG, the function id in GGTT entries.
#include <stdio.h>
#include <initializer_list>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpVirtualization.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

static void test_list() {
  struct Case {
    uint16_t device;
    bool capable;
  };
  const Case cases[] = {{0x9a40, true},  {0x4680, true},  {0x46b2, true},  {0x46d0, true},  {0xa780, true},
                        {0xa720, true},  {0xa721, true},  {0x4c80, false}, {0x4905, false}};
  for (const Case& c : cases) {
    const XeLpFeatures f = features_of(id_of(c.device));
    CHECK(sriov_capable(f) == c.capable);
    CHECK(sriov_usable(f, true) == c.capable);
    CHECK(!sriov_usable(f, false));   // GuC submission is required
  }
}

static void test_vf_cap() {
  for (uint32_t value : {0u, 1u, 0xFFFFFFFEu}) {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.plain(kVfCapReg, value);
    bool vf = true;
    CHECK(read_vf_capability(gt.rig.uncore, &vf) == MemStatus::Ok && vf == ((value & 1u) != 0));
  }
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  gt.plain(kVfCapReg, 0xFFFFFFFFu);
  bool vf = false;
  CHECK(read_vf_capability(gt.rig.uncore, &vf) == MemStatus::Dead);
  CHECK(read_vf_capability(gt.rig.uncore, nullptr) == MemStatus::BadArgument);
}

static void test_ggtt_function() {
  const XeLpIdentity tgl = id_of(0x9a40);
  const XeLpFeatures f = features_of(tgl);
  uint64_t entry = 0;
  CHECK(ggtt_entry(tgl, 0x123456000ull, false, &entry) == MemStatus::Ok);
  uint64_t tagged = 0;
  CHECK(ggtt_entry_for_function(f, entry, 5, &tagged) == MemStatus::Ok);
  CHECK(ggtt_entry_function(tagged) == 5 && (tagged & ~(uint64_t{0x3FF} << 2)) == entry);
  CHECK(ggtt_entry_for_function(f, tagged, 1023, &tagged) == MemStatus::Ok && ggtt_entry_function(tagged) == 1023);
  CHECK(ggtt_entry_for_function(f, tagged, 0, &tagged) == MemStatus::Ok && tagged == entry);
  CHECK(ggtt_entry_for_function(f, entry, 1024, &tagged) == MemStatus::BadArgument);
  CHECK(ggtt_entry_for_function(features_of(id_of(0x4905)), entry, 1, &tagged) == MemStatus::BadArgument);
  CHECK(ggtt_entry_for_function(f, entry, 1, nullptr) == MemStatus::BadArgument);
}

int main() {
  test_list();
  test_vf_cap();
  test_ggtt_function();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpVirtualizationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpVirtualizationTest: all passed\n");
  return 0;
}
