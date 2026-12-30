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

// Host test of the memory-training inputs of a Navi 4x (FirmwarePspSmu.md 8.11, 8.12; AmdgpuCore.md 6.4): CPU access to video memory
// through the aperture and MM_INDEX / MM_INDEX_HI / MM_DATA (every split, every refusal, nothing written on a refusal), the runtime
// database read at video memory size - 1 MiB and its decision (SCPM, boot configuration, missing / bad / truncated databases, every
// single-bit flip of a valid one), the training area from the discovery reserved-memory table, the combined plan, and allocation failure.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xMmVram.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xTraining.hpp"

using namespace hardware::amd_navi4x;
namespace amd_fw = hardware::amd_fw;
namespace amd_core = hardware::amd_core;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xMmVram;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kApertureBytes = 1ull << 20;
constexpr uint64_t kVramBytes = 16384ull << 20;
constexpr IpVersion kMp0{14, 0, 3};

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram aperture{kApertureBytes};
  FakeNavi4xMmVram mm{gpu.regs, aperture};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  AmdNavi4xVramAccess access{core, &aperture, kVramBytes};
  DmaArena arena{8ull << 20};
};

std::vector<uint8_t> pattern(uint64_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint64_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(seed + i * 7);
  return out;
}

// A runtime database (8.12): cookie, version, count, two alignment bytes, the directory, then the bodies.
struct DbEntry {
  uint32_t type;
  std::vector<uint8_t> body;
};
std::vector<uint8_t> make_db(const std::vector<DbEntry>& entries, uint16_t cookie = 0x0ED5, uint16_t version = 0x0100) {
  std::vector<uint8_t> db(amd_fw::kRuntimeDbBytes, 0);
  auto put16 = [&](size_t at, uint16_t v) { db[at] = static_cast<uint8_t>(v), db[at + 1] = static_cast<uint8_t>(v >> 8); };
  auto put32 = [&](size_t at, uint32_t v) { put16(at, static_cast<uint16_t>(v)), put16(at + 2, static_cast<uint16_t>(v >> 16)); };
  put16(0, cookie);
  put16(2, version);
  put16(4, static_cast<uint16_t>(entries.size()));
  size_t body = 0x200;
  for (size_t i = 0; i < entries.size(); ++i) {
    const size_t at = 8 + i * 8;
    put32(at, entries[i].type);
    put16(at + 4, static_cast<uint16_t>(body));
    put16(at + 6, static_cast<uint16_t>(entries[i].body.size()));
    for (size_t k = 0; k < entries[i].body.size(); ++k) db[body + k] = entries[i].body[k];
    body += (entries[i].body.size() + 7) & ~size_t{7};
  }
  return db;
}
std::vector<uint8_t> u32s(uint32_t a, uint32_t b) {
  return {static_cast<uint8_t>(a), static_cast<uint8_t>(a >> 8), static_cast<uint8_t>(a >> 16), static_cast<uint8_t>(a >> 24),
          static_cast<uint8_t>(b), static_cast<uint8_t>(b >> 8), static_cast<uint8_t>(b >> 16), static_cast<uint8_t>(b >> 24)};
}
std::vector<uint8_t> u32(uint32_t a) {
  std::vector<uint8_t> v = u32s(a, 0);
  v.resize(4);
  return v;
}
constexpr uint32_t kTypeBootConfig = 5, kTypeScpm = 6;

// --- CPU access to video memory

void test_vram_access() {
  Rig rig;
  // Inside the aperture: no MM_DATA access at all.
  const std::vector<uint8_t> low = pattern(0x100, 1);
  CHECK(rig.access.write_vram(0x1000, ConstByteView(low.data(), low.size())));
  CHECK(rig.mm.writes == 0 && rig.mm.get(0x1000, 0x100) == low);
  std::vector<uint8_t> back(0x100);
  CHECK(rig.access.read_vram(0x1000, ByteView(back.data(), back.size())) && back == low && rig.mm.reads == 0);

  // Beyond it, above 2 GiB: MM_INDEX carries bit 31 and the low 31 bits, MM_INDEX_HI the bits above.
  const uint64_t far = 0x2'8000'0010ull;
  const std::vector<uint8_t> high = pattern(0x40, 9);
  CHECK(rig.access.write_vram(far, ConstByteView(high.data(), high.size())));
  CHECK(rig.mm.writes == 0x10 && rig.mm.get(far, 0x40) == high);
  CHECK(rig.gpu.regs.peek(0) == (0x80000000u | ((far + 0x3C) & 0x7FFFFFFFu)) && rig.gpu.regs.peek(6 * 4) == ((far + 0x3C) >> 31));
  std::vector<uint8_t> high_back(0x40);
  CHECK(rig.access.read_vram(far, ByteView(high_back.data(), high_back.size())) && high_back == high && rig.mm.reads == 0x10);

  // A range across the end of the aperture: the aperture's part directly, the rest through the pair.
  const std::vector<uint8_t> split = pattern(0x20, 3);
  const uint64_t edge = kApertureBytes - 0x10;
  const uint64_t writes = rig.mm.writes;
  CHECK(rig.access.write_vram(edge, ConstByteView(split.data(), split.size())));
  CHECK(rig.mm.writes - writes == 4 && rig.mm.get(edge, 0x20) == split);
  std::vector<uint8_t> split_back(0x20);
  CHECK(rig.access.read_vram(edge, ByteView(split_back.data(), split_back.size())) && split_back == split);

  // The last word of video memory is reachable; nothing past it.
  const std::vector<uint8_t> top = u32(0xCAFEF00D);
  CHECK(rig.access.write_vram(kVramBytes - 4, ConstByteView(top.data(), 4)) && rig.mm.peek(kVramBytes - 4) == 0xCAFEF00D);
  // Refusals write and read nothing: misaligned offset, misaligned size, past the end, a size that wraps.
  const uint64_t before_w = rig.mm.writes, before_r = rig.mm.reads, aperture_writes = rig.aperture.writes();
  uint8_t buffer[8] = {};
  CHECK(!rig.access.write_vram(0x1002, ConstByteView(buffer, 4)));
  CHECK(!rig.access.write_vram(0x1000, ConstByteView(buffer, 6)));
  CHECK(!rig.access.write_vram(kVramBytes - 4, ConstByteView(buffer, 8)));
  CHECK(!rig.access.write_vram(kVramBytes, ConstByteView(buffer, 4)));
  CHECK(!rig.access.write_vram(~uint64_t{3}, ConstByteView(buffer, 8)));
  CHECK(!rig.access.read_vram(0x1001, ByteView(buffer, 4)));
  CHECK(!rig.access.read_vram(0x1000, ByteView(buffer, 3)));
  CHECK(!rig.access.read_vram(kVramBytes - 4, ByteView(buffer, 8)));
  CHECK(rig.mm.writes == before_w && rig.mm.reads == before_r && rig.aperture.writes() == aperture_writes);
  // An empty access at the end is in range and does nothing.
  CHECK(rig.access.read_vram(kVramBytes, ByteView()) && rig.access.write_vram(kVramBytes, ConstByteView()));

  // No aperture: everything through the pair.
  AmdNavi4xVramAccess mm_only(rig.core, nullptr, kVramBytes);
  const uint64_t w0 = rig.mm.writes;
  CHECK(mm_only.write_vram(0x2000, ConstByteView(low.data(), 0x10)) && rig.mm.writes - w0 == 4 && rig.mm.get(0x2000, 0x10) == pattern(0x10, 1));
  // The size can change (a reset may report another).
  mm_only.set_vram_bytes(0x1000);
  CHECK(mm_only.vram_bytes() == 0x1000 && !mm_only.write_vram(0x2000, ConstByteView(low.data(), 4)));
  CHECK(rig.mm.errors.empty() && rig.aperture.violations().empty());
}

// --- the runtime database

void test_runtime_db() {
  const uint64_t at = kVramBytes - 0x100000;
  {
    // No database written (all zeros): no SCPM, training wanted.
    Rig rig;
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r));
    CHECK(r.source == RuntimeDbSource::kRead && r.offset == at && !r.decision.scpm_enabled && r.decision.memory_training &&
          !r.decision.boot_config_valid);
    CHECK(rig.mm.reads == amd_fw::kRuntimeDbBytes / 4);   // the whole 64 KiB, beyond the aperture
    CHECK(rig.arena.live_heap_allocations() == 0);
  }
  {
    // SCPM enabled with an error, boot configuration without the two-stage bit: SCPM on, no training.
    Rig rig;
    rig.mm.put(at, make_db({{kTypeScpm, u32(2)}, {kTypeBootConfig, u32s(amd_fw::kBootCfgGecc, 0)}}));
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r));
    CHECK(r.source == RuntimeDbSource::kRead && r.decision.scpm_enabled && r.decision.scpm_status == 2 && r.decision.boot_config_valid &&
          r.decision.boot_config == amd_fw::kBootCfgGecc && !r.decision.memory_training);
    CHECK(strcmp(runtime_db_source_name(r.source), "read") == 0);
  }
  {
    // The two-stage DRAM training bit asks for training; SCPM 0 is off.
    Rig rig;
    rig.mm.put(at, make_db({{kTypeBootConfig, u32s(amd_fw::kBootCfgTwoStageDramTraining, 0)}, {kTypeScpm, u32(0)}}));
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r) && r.decision.memory_training && !r.decision.scpm_enabled);
  }
  {
    // No boot-configuration entry, a bad version, a bad cookie, a directory of 0x40 entries, a too small entry: training wanted.
    const std::vector<std::vector<uint8_t>> cases = {
        make_db({{kTypeScpm, u32(1)}}),
        make_db({{kTypeBootConfig, u32s(0, 0)}}, 0x0ED5, 0x0200),
        make_db({{kTypeBootConfig, u32s(0, 0)}}, 0x0ED4),
        make_db({{kTypeBootConfig, u32(0)}}),   // 4 bytes: smaller than the 8-byte structure
    };
    for (const std::vector<uint8_t>& db : cases) {
      Rig rig;
      rig.mm.put(at, db);
      RuntimeDbReport r;
      CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r) && r.source == RuntimeDbSource::kRead && r.decision.memory_training &&
            !r.decision.boot_config_valid);
    }
    Rig rig;
    std::vector<uint8_t> db = make_db({{kTypeBootConfig, u32s(0, 0)}});
    db[4] = 0x40;
    rig.mm.put(at, db);
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r) && r.decision.memory_training && !r.decision.boot_config_valid);
  }
  {
    // Every single-bit flip of the header and directory of a "no training" database: never a crash, and a flip that breaks the header,
    // the count or the boot-configuration entry asks for training.
    const std::vector<uint8_t> good = make_db({{kTypeScpm, u32(1)}, {kTypeBootConfig, u32s(0, 0)}});
    std::vector<uint8_t> dirty(amd_fw::kRuntimeDbBytes);
    for (uint32_t bit = 0; bit < 24 * 8; ++bit) {
      std::vector<uint8_t> db = good;
      db[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const amd_fw::RuntimeDbDecision d = amd_fw::runtime_db_decide(ConstByteView(db.data(), db.size()));
      if (bit < 32) CHECK(d.memory_training && !d.scpm_enabled);   // cookie or version
    }
    // Through the read path too, for a flip in the count.
    Rig rig;
    std::vector<uint8_t> db = good;
    db[4] ^= 0x80;
    rig.mm.put(at, db);
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r) && r.decision.memory_training);
  }
  {
    // No location: MP0 13.0.6 has no database; video memory smaller than the 1 MiB distance. The read is not tried.
    Rig rig;
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, IpVersion{13, 0, 6}, kVramBytes, 0, &r) && r.source == RuntimeDbSource::kNoLocation &&
          r.decision.memory_training && !r.decision.scpm_enabled && rig.mm.reads == 0);
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, 0x80000, 0, &r) && r.source == RuntimeDbSource::kNoLocation && rig.mm.reads == 0);
    CHECK(strcmp(runtime_db_source_name(RuntimeDbSource::kNoLocation), "no database on this chip") == 0);
  }
  {
    // The access refuses the range (its size says less video memory than the caller): the decision of no database.
    Rig rig;
    rig.access.set_vram_bytes(kVramBytes - 0x200000);
    RuntimeDbReport r;
    CHECK(read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r) && r.source == RuntimeDbSource::kReadFailed &&
          r.decision.memory_training && !r.decision.scpm_enabled);
    CHECK(strcmp(runtime_db_source_name(r.source), "read failed") == 0);
  }
  {
    // Out of memory for the 64 KiB buffer.
    Rig rig;
    rig.arena.fail_after(0);
    RuntimeDbReport r;
    r.offset = 0x1234;
    CHECK(!read_runtime_db(rig.access, rig.arena, kMp0, kVramBytes, 0, &r) && r.offset == 0x1234 && rig.mm.reads == 0);
    rig.arena.clear_failures();
  }
}

// --- the training area

amd_core::DiscoveryTable table_with(std::initializer_list<amd_core::ReservedMemory::Region> regions,
                                    amd_core::OptionalTableState state = amd_core::OptionalTableState::kValid) {
  amd_core::DiscoveryTable t;
  t.reserved.state = state;
  for (const amd_core::ReservedMemory::Region& r : regions) t.reserved.region[t.reserved.count++] = r;
  return t;
}

void test_training_area() {
  const uint64_t area = kVramBytes - (16ull << 20);
  TrainingArea a;
  CHECK(find_training_area(table_with({{1, 0x100000, 0}, {8, 0x100000, area}}), kVramBytes, &a) == TrainingAreaStatus::kFound &&
        a.offset == area && a.bytes == 0x100000);
  // The smallest area that holds the GDDR6 data, at the very top.
  CHECK(find_training_area(table_with({{8, 0x9000, kVramBytes - 0x100000}}), kVramBytes, &a) == TrainingAreaStatus::kFound);
  TrainingArea untouched;
  untouched.offset = 7;
  CHECK(find_training_area(table_with({}, amd_core::OptionalTableState::kAbsent), kVramBytes, &untouched) == TrainingAreaStatus::kNoTable);
  for (amd_core::OptionalTableState bad : {amd_core::OptionalTableState::kBadId, amd_core::OptionalTableState::kBadChecksum,
                                           amd_core::OptionalTableState::kTruncated, amd_core::OptionalTableState::kBadLayout}) {
    CHECK(find_training_area(table_with({{8, 0x100000, area}}, bad), kVramBytes, &untouched) == TrainingAreaStatus::kBadTable);
  }
  CHECK(find_training_area(table_with({{1, 0x100000, 0}, {9, 0x100000, area}}), kVramBytes, &untouched) == TrainingAreaStatus::kNotListed);
  // Misplaced: not 1 MiB aligned, too small, past the end, a size that wraps. The first region 8 decides.
  CHECK(find_training_area(table_with({{8, 0x100000, area + 0x1000}}), kVramBytes, &untouched) == TrainingAreaStatus::kMisplaced);
  CHECK(find_training_area(table_with({{8, 0x8FFC, area}}), kVramBytes, &untouched) == TrainingAreaStatus::kMisplaced);
  CHECK(find_training_area(table_with({{8, 0x200000, kVramBytes - 0x100000}}), kVramBytes, &untouched) == TrainingAreaStatus::kMisplaced);
  CHECK(find_training_area(table_with({{8, ~uint64_t{0}, area}}), kVramBytes, &untouched) == TrainingAreaStatus::kMisplaced);
  CHECK(find_training_area(table_with({{8, 0x100000, kVramBytes}}), kVramBytes, &untouched) == TrainingAreaStatus::kMisplaced);
  CHECK(find_training_area(table_with({{8, 0x100, area}, {8, 0x100000, area}}), kVramBytes, &untouched) == TrainingAreaStatus::kMisplaced);
  CHECK(untouched.offset == 7);
  // A count beyond the 16 entries the table holds is cut.
  amd_core::DiscoveryTable many = table_with({});
  many.reserved.count = 1000;
  CHECK(find_training_area(many, kVramBytes, &untouched) == TrainingAreaStatus::kNotListed);
  CHECK(strcmp(training_area_status_name(TrainingAreaStatus::kFound), "found") == 0);
  CHECK(strcmp(training_area_status_name(TrainingAreaStatus::kMisplaced), "training-data region misplaced") == 0);
}

// --- the plan

void test_plan() {
  const uint64_t area = kVramBytes - (16ull << 20);
  const amd_core::DiscoveryTable with_area = table_with({{8, 0x100000, area}});
  const amd_core::DiscoveryTable without = table_with({{1, 0x100000, 0}});
  MemoryTrainingFacts facts;
  facts.mp0 = kMp0;
  facts.vram_bytes = kVramBytes;
  facts.gddr6 = true;
  facts.table = &with_area;
  {
    // No database: GDDR6 with an area runs.
    Rig rig;
    MemoryTrainingPlan plan;
    CHECK(plan_memory_training(rig.access, rig.arena, facts, &plan) && plan.run() && plan.status == TrainingPlanStatus::kRun &&
          plan.area.offset == area && plan.area_status == TrainingAreaStatus::kFound && plan.database.source == RuntimeDbSource::kRead);
    CHECK(strcmp(training_plan_status_name(plan.status), "run") == 0);
  }
  {
    // Wanted but no area: reported, not run.
    Rig rig;
    MemoryTrainingFacts f = facts;
    f.table = &without;
    MemoryTrainingPlan plan;
    CHECK(plan_memory_training(rig.access, rig.arena, f, &plan) && !plan.run() && plan.status == TrainingPlanStatus::kNoArea &&
          plan.area_status == TrainingAreaStatus::kNotListed);
    f.table = nullptr;
    CHECK(plan_memory_training(rig.access, rig.arena, f, &plan) && plan.status == TrainingPlanStatus::kNoArea &&
          plan.area_status == TrainingAreaStatus::kNoTable);
    CHECK(strcmp(training_plan_status_name(TrainingPlanStatus::kNoArea), "wanted, no training area") == 0);
  }
  {
    // Not GDDR6: off whatever the database says (the database is still read, for SCPM).
    Rig rig;
    rig.mm.put(kVramBytes - 0x100000, make_db({{kTypeScpm, u32(1)}}));
    MemoryTrainingFacts f = facts;
    f.gddr6 = false;
    MemoryTrainingPlan plan;
    CHECK(plan_memory_training(rig.access, rig.arena, f, &plan) && plan.status == TrainingPlanStatus::kOff && plan.database.decision.scpm_enabled);
  }
  {
    // The database says no training.
    Rig rig;
    rig.mm.put(kVramBytes - 0x100000, make_db({{kTypeBootConfig, u32s(0, 0)}}));
    MemoryTrainingPlan plan;
    CHECK(plan_memory_training(rig.access, rig.arena, facts, &plan) && plan.status == TrainingPlanStatus::kOff &&
          plan.area_status == TrainingAreaStatus::kFound);
    CHECK(strcmp(training_plan_status_name(TrainingPlanStatus::kOff), "off") == 0);
  }
  {
    // Out of memory: false, the plan untouched.
    Rig rig;
    rig.arena.fail_after(0);
    MemoryTrainingPlan plan;
    plan.status = TrainingPlanStatus::kNoArea;
    CHECK(!plan_memory_training(rig.access, rig.arena, facts, &plan) && plan.status == TrainingPlanStatus::kNoArea);
    rig.arena.clear_failures();
    CHECK(rig.arena.live_heap_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_vram_access();
  test_runtime_db();
  test_training_area();
  test_plan();
  if (g_failed) {
    printf("AmdNavi4xTrainingTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xTrainingTest: all passed\n");
  return 0;
}
