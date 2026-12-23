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

// The memory side of docs/Hardware/Intel/Gen9Skylake.md on the Gen9 GT model, through the memory-and-submission unit: the BAR 0 split
// and the configuration-space decodes of section 4, the GGTT of 9.1 (scratch everywhere but the firmware framebuffer, GFX_FLSH_CNTL on
// big core only, the GuC's range), the private PAT of 9.3 and the page-walker writes of 9.2, each read back. Expected values are the
// document's, typed here.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::GgttConfig;
using hardware::intel_mem::GgttPlacement;
using hardware::intel_mem::IntelMemGgtt;
using hardware::intel_mem::IntelMemTlb;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::StolenLayout;
using drivertest::DmaArena;
using drivertest::FakeIntelSklGt;
using drivertest::RegisterModel;
using drivertest::skl_identity;

namespace {

constexpr uint64_t MiB = 1ull << 20, GiB = 1ull << 30;
constexpr uint32_t kStolenReserved = 0x1082C0;
constexpr uint32_t kFlush = 0x101008;

uint16_t gmch(uint32_t ggtt_code, uint32_t stolen_code) { return static_cast<uint16_t>((stolen_code << 8) | (ggtt_code << 6)); }

void test_bar0_split() {
  RegisterModel bar("bar0", kBar0Bytes);
  CHECK(IntelSklBar0::splittable(bar));
  IntelSklBar0 split(bar);
  CHECK(split.registers().length() == 8 * MiB && split.gtt().length() == 8 * MiB);
  split.registers().write32(0x2030, 0x40);
  split.gtt().write64(8, 0x123456001ull);
  CHECK(bar.peek(0x2030) == 0x40 && bar.peek(0x800008) == 0x123456001ull);
  RegisterModel small("small", 8 * MiB);
  CHECK(!IntelSklBar0::splittable(small));
  CHECK(bar.violations().empty());
}

void test_gmch_decode() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  IntelSklGmch g;
  // GGTT: (1 << n) MiB of entries, 1 << (n + 17) entries of 4 KiB.
  const uint64_t tables[] = {0, 2 * MiB, 4 * MiB, 8 * MiB};
  for (uint32_t n = 1; n <= 3; ++n) {
    CHECK(decode_gmch(id, gmch(n, 1), &g) == MemStatus::Ok);
    CHECK(g.ggtt_code == n && g.ggtt_table_bytes == tables[n] && g.ggtt_entries == (1ull << (n + 17)));
    CHECK(g.ggtt_address_bytes == (1ull << (n + 17)) * 4096);
  }
  CHECK(g.ggtt_address_bytes == 4 * GiB);
  CHECK(decode_gmch(id, gmch(0, 1), &g) == MemStatus::Invalid);   // no GGTT
  // Stolen: v * 32 MiB below 0xF0, (v - 0xF0) * 4 MiB + 4 MiB from 0xF0.
  struct Case {
    uint32_t code;
    uint64_t bytes;
  };
  for (const Case& c : {Case{0x00, 0}, Case{0x01, 32 * MiB}, Case{0x02, 64 * MiB}, Case{0x10, 512 * MiB}, Case{0x40, 2 * GiB},
                        Case{0xEF, 0xEFull * 32 * MiB}, Case{0xF0, 4 * MiB}, Case{0xF1, 8 * MiB}, Case{0xFE, 60 * MiB}, Case{0xFF, 64 * MiB}}) {
    CHECK(decode_gmch(id, gmch(3, c.code), &g) == MemStatus::Ok);
    CHECK(g.stolen_code == c.code && g.stolen_bytes == c.bytes);
  }
  CHECK(stolen_base_from(0x7B812345u) == 0x7B800000u);
  // Every Gen9 platform decodes the same way.
  for (uint16_t device : {uint16_t{0x5A84}, uint16_t{0x5916}, uint16_t{0x3185}, uint16_t{0x3E92}, uint16_t{0x9B41}}) {
    const IntelSklIdentity other = skl_identity(device, 0);
    if (!other.mem_device().valid()) continue;
    CHECK(decode_gmch(other, gmch(2, 0xF3), &g) == MemStatus::Ok && g.stolen_bytes == 16 * MiB && g.ggtt_entries == (1u << 19));
  }
}

struct Config {
  RegisterModel space{"cfg", 256};
  Config(uint16_t control, uint32_t bsm) {
    space.define(kConfigGmchControl).width(2).reset_value(control);
    space.define(kConfigStolenBase).reset_value(bsm);
  }
};

void test_memory_layout() {
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);
    FakeIntelSklGt gt(id);
    Config cfg(gmch(1, 0x02), 0x7B800001u);   // 2 MiB GTT, 64 MiB stolen at 0x7B800000
    gt.bar0().poke(kStolenReserved, (0x7B800000u + 60 * MiB) | 1u);   // big core: the reserved area runs to the top
    StolenLayout layout;
    CHECK(read_memory_layout(id, gt.uncore(), cfg.space, &layout) == MemStatus::Ok);
    CHECK(layout.gtt_bytes == 2 * MiB && layout.ggtt_entries == (1u << 18) && layout.ggtt_bytes == 1 * GiB);
    CHECK(layout.stolen_base == 0x7B800000u && layout.stolen_bytes == 64 * MiB);
    CHECK(layout.reserved_base == 0x7B800000u + 60 * MiB && layout.reserved_bytes == 4 * MiB && layout.stolen_usable);
    uint64_t start = 0, bytes = 0;
    CHECK(stolen_allocatable(layout, &start, &bytes));
    CHECK(start == 0x7B800000u + 4096 && bytes == 60 * MiB - 4096);   // the first 4 KiB are left alone
    // No GGTT, a dead configuration space.
    Config none(gmch(0, 0x02), 0x7B800001u);
    CHECK(read_memory_layout(id, gt.uncore(), none.space, &layout) != MemStatus::Ok);
    Config dead(0xFFFF, 0xFFFFFFFFu);
    CHECK(read_memory_layout(id, gt.uncore(), dead.space, &layout) == MemStatus::Dead);
  }
  {
    const IntelSklIdentity id = skl_identity(0x5A84, 0x9);   // Broxton: reserved size from bits 8:7
    FakeIntelSklGt gt(id);
    Config cfg(gmch(3, 0xF3), 0x7F000000u);    // 8 MiB GTT, 16 MiB stolen
    gt.bar0().poke(kStolenReserved, (0x7F000000u + 15 * MiB) | 1u);   // size code 0: 1 MiB
    StolenLayout layout;
    CHECK(read_memory_layout(id, gt.uncore(), cfg.space, &layout) == MemStatus::Ok);
    CHECK(layout.stolen_bytes == 16 * MiB && layout.ggtt_bytes == 4 * GiB);
    CHECK(layout.reserved_base == 0x7F000000u + 15 * MiB && layout.reserved_bytes == 1 * MiB);
  }
  {
    StolenLayout empty;
    uint64_t start = 1, bytes = 1;
    CHECK(!stolen_allocatable(empty, &start, &bytes) && start == 0 && bytes == 0);
  }
}

// A GT with its GGTT on the model's upper half of BAR 0.
struct GgttRig {
  explicit GgttRig(const IntelSklIdentity& identity)
      : id(identity), gt(identity), cfg(gmch(1, 0x02), 0x7B800001u), split(gt.bar0()), tlb(gt.uncore()), ggtt(split.gtt(), gt.uncore(), tlb, arena) {
    gt.gtt_entries(1u << 18);
  }
  IntelSklIdentity id;
  FakeIntelSklGt gt;
  Config cfg;
  IntelSklBar0 split;
  DmaArena arena;
  IntelMemTlb tlb;
  IntelMemGgtt ggtt;
  StolenLayout layout;
};

void test_ggtt(uint16_t device, uint8_t revision) {
  GgttRig rig(skl_identity(device, revision));
  CHECK(read_memory_layout(rig.id, rig.gt.uncore(), rig.cfg.space, &rig.layout) == MemStatus::Ok);
  // The firmware framebuffer at GGTT 1 MiB, 3 MiB long: entries 256 to 1023 stay as firmware wrote them.
  for (uint64_t i = 256; i < 1024; ++i) rig.gt.bar0().poke(kGttOffset + i * 8, ((0x40000000ull + i * 4096)) | 1u);
  IntelSklGgttOptions options;
  options.scratch_bus = 0x1234000;
  options.aperture_bytes = 256 * MiB;
  options.framebuffer_start = 1 * MiB;
  options.framebuffer_bytes = 3 * MiB;
  GgttConfig config;
  CHECK(ggtt_config(rig.id, rig.layout, options, &config) == MemStatus::Ok);
  CHECK(config.entries == (1u << 18) && config.mappable_bytes == 256 * MiB && config.scratch_bus == 0x1234000 && config.use_scratch);
  CHECK(config.wc_mapping == rig.id.big_core() && !config.guc && !config.guc_running);
  CHECK(config.preserve_start == 1 * MiB && config.preserve_bytes == 3 * MiB);
  rig.gt.bar0().clear_log();
  CHECK(rig.ggtt.initialize(config) == MemStatus::Ok);
  const uint64_t scratch = 0x1234000ull | 1u;   // bits 38:12 the page, bit 0 present, no cache bits
  CHECK(rig.ggtt.scratch_entry() == scratch);
  bool all_right = true;
  for (uint64_t i = 0; i < config.entries; ++i) {
    const uint64_t want = (i >= 256 && i < 1024) ? ((0x40000000ull + i * 4096) | 1u) : scratch;
    all_right &= rig.gt.bar0().peek(kGttOffset + i * 8) == want;
  }
  CHECK(all_right);
  // Entry writes are single 64-bit stores; the framebuffer's entries were not written.
  bool widths = true;
  uint64_t entry_writes = 0;
  for (const auto& a : rig.gt.bar0().accesses()) {
    if (!a.write || a.offset < kGttOffset) continue;
    widths &= a.bytes == 8;
    ++entry_writes;
  }
  CHECK(widths && entry_writes == config.entries - 768);
  // Big core flushes with GFX_FLSH_CNTL (and a posting read of it); LP writes no flush.
  const std::vector<uint64_t> flushes = rig.gt.bar0().writes_to(kFlush);
  if (rig.id.big_core()) CHECK(flushes == std::vector<uint64_t>{1});
  else CHECK(flushes.empty());
  // A binding flushes again (big core) and lands in an allocated range.
  GgttPlacement placement;
  uint64_t address = 0;
  CHECK(rig.ggtt.allocate(8192, placement, &address) == MemStatus::Ok);
  CHECK(address >= 2 * 4096 && (address + 8192 <= 1 * MiB || address >= 4 * MiB));
  const uint64_t pages[] = {0x2000000, 0x2001000};
  CHECK(rig.ggtt.bind(address, ArrayView<const uint64_t>(pages, 2), hardware::intel_mem::CacheLevel::Cached) == MemStatus::Ok);
  CHECK(rig.gt.bar0().peek(kGttOffset + (address / 4096) * 8) == (0x2000000ull | 1u));
  CHECK(rig.gt.bar0().writes_to(kFlush).size() == (rig.id.big_core() ? 2u : 0u));
  for (const auto& v : rig.gt.bar0().violations()) printf("  %s\n", v.c_str());
  CHECK(rig.gt.bar0().violations().empty());
}

void test_ggtt_options() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  StolenLayout layout;
  layout.ggtt_entries = 1u << 20;
  layout.ggtt_bytes = 4 * GiB;
  layout.gtt_bytes = 8 * MiB;
  GgttConfig config;
  IntelSklGgttOptions options;
  options.scratch_bus = 0x5000;
  options.guc = true;
  options.guc_wopcm_bytes = 1 * MiB;
  options.guc_submission = true;
  CHECK(ggtt_config(id, layout, options, &config) == MemStatus::Ok);
  CHECK(config.guc && config.wopcm_bytes == 1 * MiB && config.guc_running && config.mappable_bytes == 0);
  options.guc_wopcm_bytes = 0;
  CHECK(ggtt_config(id, layout, options, &config) == MemStatus::BadArgument);
  options.guc = false;
  CHECK(ggtt_config(id, layout, options, &config) == MemStatus::BadArgument);   // GuC submission without a GuC
  options.guc_submission = false;
  options.scratch_bus = 0x5001;
  CHECK(ggtt_config(id, layout, options, &config) == MemStatus::BadArgument);
  options.scratch_bus = 0x5000;
  options.framebuffer_start = 4 * GiB - 4096;
  options.framebuffer_bytes = 8192;
  CHECK(ggtt_config(id, layout, options, &config) == MemStatus::BadArgument);
  options.framebuffer_bytes = 4096;
  options.aperture_bytes = 8 * GiB;   // never more than the GGTT
  CHECK(ggtt_config(id, layout, options, &config) == MemStatus::Ok && config.mappable_bytes == 4 * GiB);
  StolenLayout none;
  CHECK(ggtt_config(id, none, options, &config) == MemStatus::Invalid);
  CHECK(ggtt_write_combined(id) && !ggtt_write_combined(skl_identity(0x3185, 0)));
}

void test_ggtt_guc_range() {
  // With a GuC on a 1 GiB GGTT: its objects lie at or above the WOPCM size.
  GgttRig rig(skl_identity(0x1912, 0x6));
  CHECK(read_memory_layout(rig.id, rig.gt.uncore(), rig.cfg.space, &rig.layout) == MemStatus::Ok);
  IntelSklGgttOptions options;
  options.scratch_bus = 0x1234000;
  options.guc = true;
  options.guc_wopcm_bytes = 512 * 1024;
  GgttConfig config;
  CHECK(ggtt_config(rig.id, rig.layout, options, &config) == MemStatus::Ok);
  CHECK(rig.ggtt.initialize(config) == MemStatus::Ok);
  GgttPlacement placement;
  placement.guc = true;
  uint64_t address = 0;
  CHECK(rig.ggtt.allocate(4096, placement, &address) == MemStatus::Ok && address >= 512 * 1024 && address < IntelMemGgtt::kGucTop);
}

void test_ggtt_out_of_memory() {
  GgttRig rig(skl_identity(0x1912, 0x6));
  CHECK(read_memory_layout(rig.id, rig.gt.uncore(), rig.cfg.space, &rig.layout) == MemStatus::Ok);
  IntelSklGgttOptions options;
  options.scratch_bus = 0x1234000;
  GgttConfig config;
  CHECK(ggtt_config(rig.id, rig.layout, options, &config) == MemStatus::Ok);
  const uint64_t heap = rig.arena.live_heap_allocations();
  rig.arena.fail_after(0);
  CHECK(rig.ggtt.initialize(config) == MemStatus::OutOfMemory && !rig.ggtt.ready());
  CHECK(rig.arena.live_heap_allocations() == heap);
}

void test_pat() {
  struct Case {
    uint16_t device;
    uint32_t low, high;
  };
  for (const Case& c : {Case{0x1912, 0x00030907u, 0x3B2B1B0Bu}, Case{0x5916, 0x00030907u, 0x3B2B1B0Bu}, Case{0x3E92, 0x00030907u, 0x3B2B1B0Bu},
                        Case{0x9B41, 0x00030907u, 0x3B2B1B0Bu}, Case{0x5A84, 0x00000040u, 0x40404040u}, Case{0x3185, 0x00000040u, 0x40404040u}}) {
    const IntelSklIdentity id = skl_identity(c.device, 0);
    if (!id.mem_device().valid()) {
      printf("  no identity for %#x\n", c.device);
      CHECK(false);
      continue;
    }
    CHECK(pat_values(id).low == c.low && pat_values(id).high == c.high);
    FakeIntelSklGt gt(id);
    CHECK(program_pat(gt.uncore(), id) == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(0x40E0) == std::vector<uint64_t>{c.low});
    CHECK(gt.bar0().writes_to(0x40E4) == std::vector<uint64_t>{c.high});
    // The memory-and-submission unit's index choice matches the table: PAT-only PTE (4) is cached, PWT|PCD (3) uncached.
    CHECK(hardware::intel_mem::IntelMemPat::index_for(id.mem_device(), hardware::intel_mem::CacheLevel::Cached) == 4);
    CHECK(hardware::intel_mem::IntelMemPat::index_for(id.mem_device(), hardware::intel_mem::CacheLevel::Uncached) == 3);
    CHECK(hardware::intel_mem::IntelMemPat::index_for(id.mem_device(), hardware::intel_mem::CacheLevel::DisplayWriteThrough) == 2);
  }
  // A value that does not stick, a dead device.
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  FakeIntelSklGt gt(id);
  gt.stuck(0x40E4, 0x00000F00u);
  CHECK(program_pat(gt.uncore(), id) == MemStatus::Invalid);
  FakeIntelSklGt dead(id);
  dead.bar0().set_dead(true);
  CHECK(program_pat(dead.uncore(), id) != MemStatus::Ok);
}

void test_walker() {
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);
    FakeIntelSklGt gt(id);
    gt.bar0().poke(kGamwEcoDevRwIa, 0x100);
    CHECK(apply_walker_workarounds(gt.uncore(), id, true, false) == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(kL3LraGpgpu) == std::vector<uint64_t>{0x67F1427Fu});
    CHECK(gt.bar0().writes_to(kGttCacheEnable) == std::vector<uint64_t>{0xF0007FFFu});
    CHECK(gt.bar0().writes_to(kGamwEcoDevRwIa) == std::vector<uint64_t>{0x10Fu});
    // Without 64 KiB pages the GAMW register is left alone; with 2 MiB pages the GTT cache is off.
    FakeIntelSklGt other(id);
    CHECK(apply_walker_workarounds(other.uncore(), id, false, true) == MemStatus::Ok);
    CHECK(other.bar0().writes_to(kGamwEcoDevRwIa).empty());
    CHECK(other.bar0().writes_to(kGttCacheEnable) == std::vector<uint64_t>{0});
    // A bit that does not stick.
    FakeIntelSklGt stuck(id);
    stuck.stuck(kGamwEcoDevRwIa, 0x4);
    CHECK(apply_walker_workarounds(stuck.uncore(), id, true, false) == MemStatus::Invalid);
    FakeIntelSklGt dead(id);
    dead.bar0().set_dead(true);
    CHECK(apply_walker_workarounds(dead.uncore(), id, true, false) != MemStatus::Ok);
  }
  for (uint16_t device : {uint16_t{0x5A84}, uint16_t{0x3185}}) {
    const IntelSklIdentity id = skl_identity(device, 0);
    FakeIntelSklGt gt(id);
    CHECK(apply_walker_workarounds(gt.uncore(), id, true, false) == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(kL3LraGpgpu) == std::vector<uint64_t>{0x5FF101FFu});
    CHECK(walker_values(id, true, false).l3_lra == 0x5FF101FFu);
  }
  for (uint16_t device : {uint16_t{0x5916}, uint16_t{0x3E92}}) CHECK(walker_values(skl_identity(device, 0), true, false).l3_lra == 0x67F1427Fu);
}

}  // namespace

int main() {
  test_bar0_split();
  test_gmch_decode();
  test_memory_layout();
  test_ggtt(0x1912, 0x6);   // Skylake GT2
  test_ggtt(0x5A84, 0x9);   // Broxton
  test_ggtt(0x3185, 0x0);   // Gemini Lake
  test_ggtt_options();
  test_ggtt_guc_range();
  test_ggtt_out_of_memory();
  test_pat();
  test_walker();
  if (g_failed == 0) printf("IntelSklMemoryTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
