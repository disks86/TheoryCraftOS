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

// The hardware configuration table (GuCHuC/IntelUcHwconfig, docs/Hardware/Intel/GuCHuC.md 8.9): which GTs have one, the two GET_HWCONFIG
// exchanges over MMIO against the GuC model (the GuC writes the table into the GGTT memory it is given), bad sizes, each failure with the
// GGTT memory given back, allocation failure at every index, lookups, and the walk on every truncated prefix and every single-bit flip.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHwconfig.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;
constexpr uint32_t kSuccess = 0xF0000000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  return p;
}

// {key 1 (max slices) = 2}, {key 3 (EUs per DSS) = 16}, {key 0x20 (an empty entry)}, {key 7, three values}.
std::vector<uint32_t> golden_table() { return {1, 1, 2, 3, 1, 16, 0x20, 0, 7, 3, 10, 11, 12}; }

std::vector<uint8_t> bytes_of(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t w : words)
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  return out;
}

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  DmaArena arena;
  UcPlatform p;
  UcMmioTransport mmio;
  UcHwconfig hwconfig;
  std::vector<uint32_t> table = golden_table();
  std::vector<std::vector<uint32_t>> requests;
  uint32_t reported_bytes = 0;   // 0: the table's size
  bool fail_query = false, fail_fetch = false;

  explicit Rig(UcPlatform platform_) : guc(time), p(platform_), mmio(guc.gt, time, p), hwconfig(arena) {
    guc.mmio = [this](const std::vector<uint32_t>& r) -> std::vector<uint32_t> {
      requests.push_back(r);
      if ((r[0] & 0xFFFF) != 0x4100) return {0xE0000030};
      const uint32_t size = reported_bytes ? reported_bytes : static_cast<uint32_t>(table.size() * 4);
      if (r[1] == 0 && r[2] == 0 && r[3] == 0) {
        if (fail_query) return {0xE0000001};
        return {kSuccess | size};
      }
      if (fail_fetch) return {0xE0000001};
      const uint64_t address = r[1] | uint64_t{r[2]} << 32;
      uint8_t* memory = ggtt.at(address, r[3]);
      if (!memory) return {0xE0000001};
      const std::vector<uint8_t> bytes = bytes_of(table);
      for (uint32_t i = 0; i < r[3] && i < bytes.size(); ++i) memory[i] = bytes[i];
      return {kSuccess | r[3]};
    };
  }
};

void test_availability() {
  CHECK(uc_hwconfig_available(platform(UcPlatformId::AlderLakeP, 1200)));
  CHECK(!uc_hwconfig_available(platform(UcPlatformId::AlderLakeS, 1200)));
  CHECK(!uc_hwconfig_available(platform(UcPlatformId::TigerLake, 1200)));
  CHECK(uc_hwconfig_available(platform(UcPlatformId::Dg2, 1255)));
  CHECK(uc_hwconfig_available(platform(UcPlatformId::MeteorLake, 1270)));
  CHECK(!uc_hwconfig_available(platform(UcPlatformId::MeteorLake, 1270, true)));
  UcPlatform vf = platform(UcPlatformId::LunarLake, 2004);
  vf.virtual_function = true;
  CHECK(!uc_hwconfig_available(vf));
  Rig rig(platform(UcPlatformId::TigerLake, 1200));
  CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::NotAvailable);
  CHECK(rig.requests.empty() && rig.ggtt.allocations() == 0 && !rig.hwconfig.present());
}

void test_fetch() {
  Rig rig(platform(UcPlatformId::MeteorLake, 1270));
  CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::Ok);
  CHECK(rig.requests.size() == 2);
  if (rig.requests.size() == 2) {
    CHECK(rig.requests[0] == std::vector<uint32_t>({0x00004100, 0, 0, 0}));
    const std::vector<FakeIntelUcGgtt::Block> blocks = rig.ggtt.blocks();
    CHECK(blocks.size() == 1);
    if (!blocks.empty())
      CHECK(rig.requests[1] == std::vector<uint32_t>({0x00004100, static_cast<uint32_t>(blocks[0].ggtt), 0, 52}));
  }
  CHECK(rig.ggtt.live() == 0);   // the GGTT copy is given back
  const std::vector<uint8_t> expected = bytes_of(golden_table());
  CHECK(rig.hwconfig.table().size() == expected.size());
  CHECK(rig.hwconfig.table().equals(ConstByteView(expected.data(), expected.size())));
  uint32_t v = 0;
  CHECK(rig.hwconfig.value(1, &v) && v == 2);
  CHECK(rig.hwconfig.value(3, &v) && v == 16);
  CHECK(!rig.hwconfig.value(0x20, &v));   // present but empty
  CHECK(!rig.hwconfig.value(0x99, &v));
  ConstByteView values;
  CHECK(uc_hwconfig_find(rig.hwconfig.table(), 7, &values) && values.size() == 12 && values[4] == 11);
  CHECK(uc_hwconfig_find(rig.hwconfig.table(), 0x20, &values) && values.empty());
  // Fetching again replaces the table.
  rig.table = {5, 1, 9};
  CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::Ok);
  CHECK(rig.hwconfig.value(5, &v) && v == 9 && !rig.hwconfig.value(1, &v));
  CHECK(rig.ggtt.violations().empty());
}

void test_failures() {
  {
    Rig rig(platform(UcPlatformId::Dg2, 1255));
    rig.fail_query = true;
    CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::QueryFailed);
    CHECK(rig.ggtt.allocations() == 0);
  }
  for (const uint32_t bad : {0u, 4100u, 6u}) {
    Rig rig(platform(UcPlatformId::Dg2, 1255));
    rig.reported_bytes = bad;
    if (bad == 0) rig.table.clear();
    CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::BadSize);
    CHECK(rig.ggtt.allocations() == 0 && rig.requests.size() == 1);
  }
  {
    Rig rig(platform(UcPlatformId::Dg2, 1255));
    rig.fail_fetch = true;
    CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::FetchFailed);
    CHECK(rig.ggtt.live() == 0 && !rig.hwconfig.present());
  }
  {
    // A table that does not walk: the length of the last entry runs past the end.
    Rig rig(platform(UcPlatformId::Dg2, 1255));
    rig.table = {1, 1, 2, 3, 5, 16};
    CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::Malformed);
    CHECK(rig.ggtt.live() == 0 && !rig.hwconfig.present());
  }
  {
    Rig rig(platform(UcPlatformId::Dg2, 1255));
    rig.ggtt.fail_after(0);
    CHECK(rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop) == UcHwconfigStatus::OutOfMemory);
    CHECK(rig.ggtt.live() == 0 && rig.requests.size() == 1);
  }
  {
    // No heap for the copy: every heap allocation index.
    for (uint32_t n = 0; n < 4; ++n) {
      Rig rig(platform(UcPlatformId::Dg2, 1255));
      const uint64_t heap = rig.arena.live_heap_allocations();
      rig.arena.fail_after(n);
      const UcHwconfigStatus status = rig.hwconfig.fetch(rig.mmio, rig.ggtt, rig.p, kFloor, kTop);
      CHECK(status == UcHwconfigStatus::Ok || status == UcHwconfigStatus::OutOfMemory);
      if (status != UcHwconfigStatus::Ok) CHECK(!rig.hwconfig.present() && rig.arena.live_heap_allocations() <= heap + 1);
      if (n == 0) CHECK(status == UcHwconfigStatus::OutOfMemory);   // the copy is the only heap allocation
      CHECK(rig.ggtt.live() == 0);
      rig.arena.clear_failures();
    }
  }
}

void test_walk_robustness() {
  const std::vector<uint8_t> good = bytes_of(golden_table());
  CHECK(uc_hwconfig_valid(ConstByteView(good.data(), good.size())));
  CHECK(uc_hwconfig_valid(ConstByteView()));
  // Every prefix: valid only at entry boundaries.
  uint32_t valid_prefixes = 0;
  for (size_t n = 0; n < good.size(); ++n) {
    std::vector<uint8_t> prefix(good.begin(), good.begin() + n);
    const ConstByteView view(prefix.data(), prefix.size());
    const bool valid = uc_hwconfig_valid(view);
    valid_prefixes += valid;
    uint32_t v = 0;
    (void)uc_hwconfig_value(view, 7, &v);
    ConstByteView values;
    if (uc_hwconfig_find(view, 3, &values)) CHECK(values.data() >= view.data() && values.data() + values.size() <= view.data() + view.size());
  }
  CHECK(valid_prefixes == 4);   // 0, after entry 1, after entry 2, after entry 3
  // Every single-bit flip: never reads outside, and a value found always lies inside the table.
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const ConstByteView view(flipped.data(), flipped.size());
    const bool valid = uc_hwconfig_valid(view);
    for (uint32_t key : {1u, 3u, 7u, 0x20u}) {
      ConstByteView values;
      if (uc_hwconfig_find(view, key, &values)) CHECK(values.data() >= view.data() && values.data() + values.size() <= view.data() + view.size());
    }
    // A flip in a length field breaks the walk unless it shortens an entry to land on a later boundary.
    (void)valid;
  }
  // A length that would overflow when multiplied by 4.
  const std::vector<uint8_t> huge = bytes_of({1, 0x40000001, 2});
  CHECK(!uc_hwconfig_valid(ConstByteView(huge.data(), huge.size())));
}

}  // namespace

int main() {
  test_availability();
  test_fetch();
  test_failures();
  test_walk_robustness();
  if (g_failed) {
    printf("IntelUcHwconfigTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcHwconfigTest: all passed\n");
  return 0;
}
