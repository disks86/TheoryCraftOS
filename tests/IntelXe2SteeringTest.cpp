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

// MCR steering (Xe2Xe3.md 6.3) and the saved register lists and whitelists (6.4) against the steering model of
// tests/FakeIntelXe2Device.hpp. The range tables are checked against every row of 6.3 as the document prints it.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSteeringTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RegisterList.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kMedia = 0x380000;

struct DocRange {
  uint32_t first, last;
  SteerUnit unit;
};

// 6.3, as printed. Primary-GT offsets; media rows with the displacement.
const DocRange kDoc20[] = {
    {0x5200, 0x52FF, SteerUnit::Dss}, {0x5500, 0x7FFF, SteerUnit::Dss}, {0x8140, 0x815F, SteerUnit::Dss},
    {0x94D0, 0x955F, SteerUnit::Dss}, {0x9680, 0x96FF, SteerUnit::Dss}, {0xD800, 0xD87F, SteerUnit::Dss},
    {0xDC00, 0xDCFF, SteerUnit::Dss}, {0xDE00, 0xE8FF, SteerUnit::Dss}, {0xE980, 0xE9FF, SteerUnit::Dss},
    {0x13000, 0x133FF, SteerUnit::Dss},
    {0x0B00, 0x0BFF, SteerUnit::SqidiPsmi}, {0x1000, 0x1FFF, SteerUnit::SqidiPsmi},
    {0x4000, 0x4AFF, SteerUnit::Instance0}, {0x8700, 0x887F, SteerUnit::Instance0}, {0xC800, 0xCFFF, SteerUnit::Instance0},
    {0xDD00, 0xDDFF, SteerUnit::Instance0}, {0xE900, 0xE97F, SteerUnit::Instance0}, {0xF000, 0xFFFF, SteerUnit::Instance0},
    {0x13400, 0x135FF, SteerUnit::Instance0},
    {0xB100, 0xB3FF, SteerUnit::L3Bank},
    {0xB000, 0xB0FF, SteerUnit::Node}, {0xD880, 0xD8FF, SteerUnit::Node},
};
const DocRange kDoc3510[] = {
    {0x5200, 0x52FF, SteerUnit::Dss}, {0x5500, 0x7FFF, SteerUnit::Dss}, {0x8140, 0x815F, SteerUnit::Dss},
    {0x94D0, 0x955F, SteerUnit::Dss}, {0x9680, 0x96FF, SteerUnit::Dss}, {0xD800, 0xD87F, SteerUnit::Dss},
    {0xDC00, 0xDCFF, SteerUnit::Dss}, {0xDE00, 0xE8FF, SteerUnit::Dss}, {0xE980, 0xE9FF, SteerUnit::Dss},
    {0x13000, 0x133FF, SteerUnit::Dss},
    {0x4000, 0x4AFF, SteerUnit::Instance0}, {0x8700, 0x887F, SteerUnit::Instance0}, {0xB000, 0xB3FF, SteerUnit::Instance0},
    {0xB500, 0xB6FF, SteerUnit::Instance0}, {0xC800, 0xCFFF, SteerUnit::Instance0}, {0xD880, 0xD8FF, SteerUnit::Instance0},
    {0xDD00, 0xDD7F, SteerUnit::Instance0}, {0xF000, 0xFFFF, SteerUnit::Instance0}, {0x13400, 0x135FF, SteerUnit::Instance0},
};
const DocRange kDoc3511[] = {
    {0x8140, 0x817F, SteerUnit::Dss}, {0x9480, 0x955F, SteerUnit::Dss}, {0xD800, 0xD87F, SteerUnit::Dss},
    {0xDC00, 0xE9FF, SteerUnit::Dss}, {0x13000, 0x135FF, SteerUnit::Dss},
    {0x4000, 0x4AFF, SteerUnit::Gam1}, {0xF100, 0xFFFF, SteerUnit::Gam1},
    {0xB500, 0xB6FF, SteerUnit::Instance0}, {0xC800, 0xCFFF, SteerUnit::Instance0}, {0xF000, 0xF0FF, SteerUnit::Instance0},
    {0xB100, 0xB3FF, SteerUnit::L3Bank},
    {0xB000, 0xB0FF, SteerUnit::Node}, {0xD880, 0xD8FF, SteerUnit::Node},
};
const DocRange kDocMedia20[] = {
    {0x388160, 0x38817F, SteerUnit::Gpmxmt}, {0x389480, 0x3894CF, SteerUnit::Gpmxmt},
    {0x384000, 0x3847DF, SteerUnit::Instance0}, {0x384900, 0x384AFF, SteerUnit::Instance0}, {0x389560, 0x3895FF, SteerUnit::Instance0},
    {0x38B600, 0x38B8FF, SteerUnit::Instance0}, {0x38C800, 0x38D07F, SteerUnit::Instance0}, {0x38F000, 0x38F0FF, SteerUnit::Instance0},
    {0x393C00, 0x393C7F, SteerUnit::Instance0},
};
const DocRange kDocMedia30[] = {
    {0x388160, 0x38817F, SteerUnit::Gpmxmt}, {0x389480, 0x3894CF, SteerUnit::Gpmxmt},
    {0x384000, 0x3841FF, SteerUnit::Instance0}, {0x384400, 0x3847DF, SteerUnit::Instance0}, {0x384900, 0x384AFF, SteerUnit::Instance0},
    {0x389560, 0x3895FF, SteerUnit::Instance0}, {0x38B600, 0x38B8FF, SteerUnit::Instance0}, {0x38C800, 0x38D07F, SteerUnit::Instance0},
    {0x38D0D0, 0x38F0FF, SteerUnit::Instance0}, {0x393C00, 0x393C7F, SteerUnit::Instance0},
};

// Which document unit an offset belongs to (`replicated` false when no row holds it).
template <size_t N>
SteerLookup doc_lookup(const DocRange (&rows)[N], uint32_t bar) {
  for (const DocRange& r : rows) {
    if (bar >= r.first && bar <= r.last) return {true, r.unit};
  }
  return {};
}

template <size_t N>
void check_table(const DocRange (&rows)[N], SteerTable table, Gt gt) {
  // Every boundary of every row and its neighbours, plus a sweep at 0x10 steps over the whole GT window.
  auto check_offset = [&](uint32_t bar) {
    const uint32_t local = gt == Gt::Media ? bar - kMedia : bar;
    const SteerLookup want = doc_lookup(rows, bar);
    const SteerLookup got = steer_lookup(table, gt, local);
    if (want.replicated != got.replicated || (want.replicated && want.unit != got.unit)) {
      printf("  table %u offset 0x%x: doc %d/%u, unit %d/%u\n", static_cast<unsigned>(table), bar, want.replicated,
             static_cast<unsigned>(want.unit), got.replicated, static_cast<unsigned>(got.unit));
      CHECK(false);
    }
  };
  for (const DocRange& r : rows) {
    check_offset(r.first);
    check_offset(r.last);
    check_offset(r.first - 4);
    check_offset(r.last + 4);
    check_offset((r.first + r.last) / 2 & ~3u);
  }
  const uint32_t base = gt == Gt::Media ? kMedia : 0;
  for (uint32_t off = 0; off < 0x40000; off += 0x10) check_offset(base + off);
}

void test_tables_match_document() {
  CHECK(steer_table(Gt::Primary, 2001, 1301) == SteerTable::Xe2Primary);
  CHECK(steer_table(Gt::Primary, 2004, 2000) == SteerTable::Xe2Primary);
  CHECK(steer_table(Gt::Primary, 3000, 3000) == SteerTable::Xe2Primary);
  CHECK(steer_table(Gt::Primary, 3005, 3002) == SteerTable::Xe2Primary);
  CHECK(steer_table(Gt::Primary, 3510, 3500) == SteerTable::Xe3pLpg);
  CHECK(steer_table(Gt::Primary, 3511, 3503) == SteerTable::Xe3pXpc);
  CHECK(steer_table(Gt::Media, 2001, 1301) == SteerTable::MediaXe2);
  CHECK(steer_table(Gt::Media, 2004, 2000) == SteerTable::MediaXe2);
  CHECK(steer_table(Gt::Media, 3000, 3000) == SteerTable::MediaXe3);
  CHECK(steer_table(Gt::Media, 3510, 3500) == SteerTable::MediaXe3);
  CHECK(steer_table(Gt::Primary, 1270, 1300) == SteerTable::None);
  CHECK(steer_table(Gt::Media, 2001, 0) == SteerTable::None);
  check_table(kDoc20, SteerTable::Xe2Primary, Gt::Primary);
  check_table(kDoc3510, SteerTable::Xe3pLpg, Gt::Primary);
  check_table(kDoc3511, SteerTable::Xe3pXpc, Gt::Primary);
  check_table(kDocMedia20, SteerTable::MediaXe2, Gt::Media);
  check_table(kDocMedia30, SteerTable::MediaXe3, Gt::Media);
  // The wave 1 tables use no kind outside those this unit maps (an unmapped kind would silently become instance 0).
  namespace steer = hardware::intel_mem::steer;
  auto only_known = [](const steer::Range* first, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      const steer::Kind k = first[i].kind;
      if (k == steer::Kind::Mslice || k == steer::Kind::Lncf || k == steer::Kind::Implicit) return false;
    }
    return true;
  };
  CHECK(only_known(steer::kXe2Primary, sizeof(steer::kXe2Primary) / sizeof(steer::kXe2Primary[0])));
  CHECK(only_known(steer::kXe3pLpg, sizeof(steer::kXe3pLpg) / sizeof(steer::kXe3pLpg[0])));
  CHECK(only_known(steer::kXe3pXpc, sizeof(steer::kXe3pXpc) / sizeof(steer::kXe3pXpc[0])));
  CHECK(only_known(steer::kMediaXe2, sizeof(steer::kMediaXe2) / sizeof(steer::kMediaXe2[0])));
  CHECK(only_known(steer::kMediaXe3, sizeof(steer::kMediaXe3) / sizeof(steer::kMediaXe3[0])));
  // No table on an unsupported GT.
  CHECK(!steer_lookup(SteerTable::None, Gt::Primary, 0x5200).replicated);
}

Xe2SteerTargets targets_with(SteerUnit unit, uint8_t group, uint8_t instance) {
  Xe2SteerTargets t;
  t.unit[static_cast<uint32_t>(unit)] = {group, instance};
  return t;
}

struct Rig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Steering steering;
  explicit Rig(uint16_t graphics = 2001, uint16_t media = 1301) : steering(mmio, time, graphics, media) {
    dev.add_steering(0);
    dev.add_steering(kMedia);
  }
};

void test_steered_read_sequence() {
  Rig rig;
  // A DSS register present at (1, 1) only: the lowest Xe-core is 5 with 4 per group.
  rig.dev.add_replicated(0, 0x7000, {{1, 1}}, 0xABCD);
  Xe2Topology topo;
  topo.gt = Gt::Primary;
  topo.geometry_dss[0] = 1u << 5;
  rig.steering.set_targets(Gt::Primary, compute_steer_targets(topo, 1301, 4));
  CHECK(rig.steering.read_target(Gt::Primary, 0x7000).group == 1 && rig.steering.read_target(Gt::Primary, 0x7000).instance == 1);
  rig.dev.regs.clear_log();
  CHECK(rig.steering.read(Gt::Primary, 0x7000) == 0xABCD);
  const auto log = rig.dev.regs.accesses();
  CHECK(log.size() == 4);
  if (log.size() == 4) {
    CHECK(!log[0].write && log[0].offset == 0xFD0 && log[0].value == 1);              // semaphore taken
    CHECK(log[1].write && log[1].offset == 0xFD4 && log[1].value == 0x80000101u);     // group 1, instance 1, bit 31 set
    CHECK(!log[2].write && log[2].offset == 0x7000);
    CHECK(log[3].write && log[3].offset == 0xFD0 && log[3].value == 1);               // released
  }
  CHECK(rig.dev.protocol_errors() == 0 && !rig.dev.semaphore_held(0));
  CHECK(rig.steering.semaphore_timeouts() == 0);
  // Steered to (0, 0) the same read returns 0: the instance is fused off. That is why the targets matter.
  CHECK(rig.steering.read_instance(Gt::Primary, 0x7000, {0, 0}) == 0);
  CHECK(rig.dev.regs.violations().empty());
}

void test_plain_and_default_reads() {
  Rig rig;
  rig.dev.regs.poke(0x2000, 0x55);
  rig.dev.regs.clear_log();
  // Not replicated: a plain read, no semaphore.
  CHECK(rig.steering.read(Gt::Primary, 0x2000) == 0x55);
  CHECK(rig.dev.regs.accesses().size() == 1 && rig.dev.semaphore_takes(0) == 0);
  // A replicated register outside every range goes to group 0, instance 0.
  rig.dev.add_replicated(0, 0x2100, {{0, 0}}, 0x77);
  rig.steering.set_targets(Gt::Primary, targets_with(SteerUnit::Dss, 3, 2));
  rig.dev.regs.clear_log();
  CHECK(rig.steering.read_steered(Gt::Primary, 0x2100) == 0x77);
  CHECK(rig.dev.regs.writes_to(0xFD4).size() == 1 && rig.dev.regs.writes_to(0xFD4)[0] == 0x80000000u);
  // An instance-0 range on 20.xx is steered to (0, 0) whatever the other targets are.
  rig.dev.add_replicated(0, 0x4800, {{0, 0}, {1, 0}}, 0x99);
  rig.dev.set_instance_value(0x4800, 1, 0, 0x11);
  CHECK(rig.steering.read(Gt::Primary, 0x4800) == 0x99);
  CHECK(rig.dev.protocol_errors() == 0);
}

void test_multicast_and_instance_writes() {
  Rig rig;
  rig.dev.add_replicated(0, 0xB100, {{0, 0}, {0, 1}, {1, 0}, {1, 1}}, 0);
  rig.dev.regs.clear_log();
  rig.steering.write_multicast(Gt::Primary, 0xB100, 0x1234);
  CHECK(rig.dev.regs.wrote_exactly({{0xB100, 0x1234}, {0xFD0, 1}}));   // the selector is not touched
  CHECK(rig.dev.regs.read_count(0xFD0) == 1);
  uint32_t v = 0;
  CHECK(rig.dev.instance_value(0xB100, 1, 1, &v) && v == 0x1234);
  CHECK(rig.dev.instance_value(0xB100, 0, 0, &v) && v == 0x1234);

  rig.dev.regs.clear_log();
  rig.steering.write_instance(Gt::Primary, 0xB100, {1, 0}, 0x5678);
  CHECK(rig.dev.regs.wrote_exactly({{0xFD4, 0x100}, {0xB100, 0x5678}, {0xFD4, 0x80000000u}, {0xFD0, 1}}));
  CHECK(rig.dev.instance_value(0xB100, 1, 0, &v) && v == 0x5678);
  CHECK(rig.dev.instance_value(0xB100, 0, 1, &v) && v == 0x1234);
  CHECK(rig.dev.regs.peek(0xFD4) == 0x80000000u);   // multicast is the resting state again

  // Read-modify-write: a steered read of the L3-bank target, then one multicast write.
  rig.steering.set_targets(Gt::Primary, targets_with(SteerUnit::L3Bank, 1, 0));
  rig.dev.regs.clear_log();
  CHECK(rig.steering.update_multicast(Gt::Primary, 0xB100, 0xFF00, 0x0011) == 0x5678);
  CHECK(rig.dev.regs.wrote_exactly({{0xFD4, 0x80000100u}, {0xB100, 0x0011 | (0x5678 & ~0xFF00u)}, {0xFD0, 1}}));
  CHECK(rig.dev.instance_value(0xB100, 0, 0, &v) && v == 0x79);
  CHECK(rig.dev.protocol_errors() == 0);

  // init(): bit 31 of the selector, once.
  rig.dev.regs.poke(0xFD4, 0x123);
  rig.dev.regs.clear_log();
  rig.steering.init(Gt::Primary);
  CHECK(rig.dev.regs.wrote_exactly({{0xFD4, 0x80000000u}, {0xFD0, 1}}));
  CHECK(rig.dev.protocol_errors() == 0);
}

void test_semaphore_timeout() {
  Rig rig;
  rig.dev.add_replicated(0, 0x5200, {{0, 0}}, 0x42);
  rig.dev.set_semaphore_stuck(0, true);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.steering.read(Gt::Primary, 0x5200) == 0x42);   // went ahead
  CHECK(rig.time.total_delay_us() - before == kSteerSemaphoreTimeoutUs);   // waited exactly 10 us
  CHECK(rig.steering.semaphore_timeouts() == 1);
  // The release write still happens.
  CHECK(rig.dev.regs.writes_to(0xFD0).size() == 1);
  // A semaphore the firmware frees after 5 us: taken at the second read, no timeout.
  rig.time.at(5, [&rig] { rig.dev.set_semaphore_stuck(0, false); });
  rig.dev.regs.clear_log();
  CHECK(rig.steering.read(Gt::Primary, 0x5200) == 0x42);
  CHECK(rig.dev.regs.read_count(0xFD0) == 2 && rig.steering.semaphore_timeouts() == 1);
}

void test_media_gt() {
  Rig rig(2004, 2000);
  rig.dev.add_replicated(kMedia, 0x388160, {{0, 0}, {1, 0}}, 0);
  rig.dev.set_instance_value(0x388160, 1, 0, 0xBEEF);
  // No vcs0/vecs0: GPMXMT reads go to group 1.
  Xe2Topology media;
  media.gt = Gt::Media;
  media.engines = engine_bit(EngineId::Vcs2) | engine_bit(EngineId::Vecs1);
  rig.steering.set_targets(Gt::Media, compute_steer_targets(media, 2000, 4));
  rig.dev.regs.clear_log();
  CHECK(rig.steering.read(Gt::Media, 0x8160) == 0xBEEF);
  CHECK(rig.dev.regs.wrote_exactly({{kMedia + 0xFD4, 0x80000100u}, {kMedia + 0xFD0, 1}}));
  CHECK(rig.dev.semaphore_takes(kMedia) == 1 && rig.dev.semaphore_takes(0) == 0);
  // The media GT's instance-0 range 0x384000 on media 20 includes 0x384200, which media 30 leaves out.
  CHECK(steer_lookup(SteerTable::MediaXe2, Gt::Media, 0x4200).replicated);
  CHECK(!steer_lookup(SteerTable::MediaXe3, Gt::Media, 0x4200).replicated);
  CHECK(rig.dev.protocol_errors() == 0);
}

void test_threads() {
  Rig rig;
  for (uint32_t g = 0; g < 4; ++g) {
    std::vector<std::pair<uint32_t, uint32_t>> present = {{g, 0}, {g, 1}, {g, 2}, {g, 3}};
    rig.dev.add_replicated(0, 0x5500, present, 0);
  }
  for (uint32_t g = 0; g < 4; ++g)
    for (uint32_t i = 0; i < 4; ++i) rig.dev.set_instance_value(0x5500, g, i, 0x1000 + g * 16 + i);
  int bad = 0;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 8; ++t) {
    threads.emplace_back([&rig, &bad, t] {
      for (uint32_t n = 0; n < 300; ++n) {
        const uint8_t g = static_cast<uint8_t>((t + n) % 4), i = static_cast<uint8_t>((t * 3 + n) % 4);
        if (rig.steering.read_instance(Gt::Primary, 0x5500, {g, i}) != 0x1000u + g * 16u + i) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
        if (n % 50 == 0) rig.steering.write_instance(Gt::Primary, 0x7FF0, {g, i}, n);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(bad == 0);
  CHECK(rig.dev.protocol_errors() == 0);
  CHECK(!rig.dev.semaphore_held(0));
}

// --- 6.4 saved register lists

void test_list_building() {
  Xe2RegisterList list;
  CHECK(list.add({0x2010, 1u << 3, 1u << 3, 1u << 3, kSaveMasked}) == ListStatus::Ok);
  CHECK(list.add({0x2010, 1u << 5, 1u << 5, 0, kSaveMasked}) == ListStatus::Ok);   // merged
  CHECK(list.size() == 1);
  const Xe2SavedRegister* e = list.find(0x2010);
  CHECK(e && e->clear == 0x28 && e->set == 0x28 && e->read_mask == 0x8);
  CHECK(Xe2RegisterList::masked_value(*e) == 0x00280028u);
  // Clearing a bit another entry sets: a conflict, nothing changes.
  CHECK(list.add({0x2010, 1u << 3, 0, 0, kSaveMasked}) == ListStatus::Conflict);
  CHECK(list.find(0x2010)->set == 0x28);
  // The same offset with other flags.
  CHECK(list.add({0x2010, 1u, 1u, 0, 0}) == ListStatus::Conflict);
  // A masked entry above bit 15, a misaligned offset.
  CHECK(list.add({0x7020, 1u << 16, 1u << 16, 0, kSaveMasked}) == ListStatus::BadEntry);
  CHECK(list.add({0x7022, 1, 1, 0, 0}) == ListStatus::BadEntry);
  // A field written by two entries that agree.
  CHECK(list.add({0x9000, 0xF0, 0x30, 0xF0, 0}) == ListStatus::Ok);
  CHECK(list.add({0x9000, 0x30, 0x30, 0, 0}) == ListStatus::Ok);
  CHECK(list.find(0x9000)->clear == 0xF0 && list.find(0x9000)->set == 0x30);
  // Capacity.
  Xe2RegisterList full;
  for (uint32_t i = 0; i < Xe2RegisterList::kCapacity; ++i) CHECK(full.add({0x10000 + 4 * i, 1, 1, 0, 0}) == ListStatus::Ok);
  CHECK(full.add({0x20000, 1, 1, 0, 0}) == ListStatus::Full);
  CHECK(full.add({0x10000, 2, 2, 0, 0}) == ListStatus::Ok);   // merging needs no room
  full.clear();
  CHECK(full.size() == 0);
  CHECK(list_status_name(ListStatus::Conflict)[0] != '?');
}

void test_list_apply_and_verify() {
  Rig rig;
  rig.dev.add_replicated(0, 0xB110, {{0, 0}, {0, 1}}, 0xF0F0);
  rig.dev.regs.poke(0x9000, 0xFFFF0000u);
  rig.dev.regs.poke(0x9100, 0x12345678u);
  Xe2RegisterList list;
  CHECK(list.add({0x2010, 0x8, 0x8, 0x8, kSaveMasked}) == ListStatus::Ok);                    // masked: one write
  CHECK(list.add({0x9000, 0x00F0, 0x0030, 0x00F0, 0}) == ListStatus::Ok);                      // read-modify-write
  CHECK(list.add({0x9100, ~uint32_t{0}, 0xCAFE, ~uint32_t{0}, 0}) == ListStatus::Ok);          // the whole register
  CHECK(list.add({0xB110, 0x000F, 0x0003, 0x000F, kSaveMcr}) == ListStatus::Ok);               // replicated read-modify-write
  CHECK(list.add({0xB114, 0x2, 0x2, 0, kSaveMasked | kSaveMcr}) == ListStatus::Ok);            // replicated masked: multicast
  rig.dev.add_replicated(0, 0xB114, {{0, 0}, {0, 1}}, 0);
  rig.dev.regs.clear_log();
  list.apply(rig.mmio, rig.steering, Gt::Primary);
  CHECK(rig.dev.regs.wrote_exactly({
      {0x2010, 0x00080008u},
      {0x9000, 0xFFFF0030u},
      {0x9100, 0xCAFE},
      {0xFD4, 0x80000000u}, {0xB110, 0xF0F3}, {0xFD0, 1},
      {0xB114, 0x00020002u}, {0xFD0, 1},
  }));
  CHECK(rig.dev.regs.read_count(0x9100) == 0);   // no read for a register replaced whole
  uint32_t v = 0;
  CHECK(rig.dev.instance_value(0xB110, 0, 1, &v) && v == 0xF0F3);
  // Masked registers keep only the value half in this check; the model stores the write, so compare the low half.
  rig.dev.regs.poke(0x2010, 0x8);
  uint32_t first_bad = 0;
  CHECK(list.verify(rig.mmio, rig.steering, Gt::Primary, &first_bad) == 0);
  // A register that lost its value (a reset): reported, then fixed by applying again.
  rig.dev.regs.poke(0x9000, 0);
  rig.dev.set_instance_value(0xB110, 0, 0, 0);
  CHECK(list.verify(rig.mmio, rig.steering, Gt::Primary, &first_bad) == 2 && first_bad == 0x9000);
  list.apply(rig.mmio, rig.steering, Gt::Primary);
  rig.dev.regs.poke(0x2010, 0x8);
  CHECK(list.verify(rig.mmio, rig.steering, Gt::Primary) == 0);
  CHECK(rig.dev.protocol_errors() == 0);

  // On the media GT: the displacement applies to the GT-relative offsets, engine registers above 0x40000 are left as they are.
  Xe2RegisterList media;
  CHECK(media.add({0x1C0000 + 0x29C, 0x1, 0x1, 0, kSaveMasked}) == ListStatus::Ok);
  CHECK(media.add({0xA000, 0xFFFF, 0x1, 0, 0}) == ListStatus::Ok);
  rig.dev.regs.clear_log();
  media.apply(rig.mmio, rig.steering, Gt::Media);
  CHECK(rig.dev.regs.wrote_exactly({{0x1C029C, 0x00010001u}, {kMedia + 0xA000, 0x1}}));
}

void test_whitelist() {
  Xe2Whitelist wl;
  CHECK(wl.add({0x2358, WhitelistAccess::ReadOnly, WhitelistRange::One}) == ListStatus::Ok);
  CHECK(wl.add({0x4400, WhitelistAccess::ReadWrite, WhitelistRange::Four}) == ListStatus::Ok);
  CHECK(wl.add({0x2358, WhitelistAccess::WriteOnly, WhitelistRange::Sixteen}) == ListStatus::Ok);   // merged: read-write, 16
  CHECK(wl.size() == 2);
  CHECK(wl.entries()[0].access == WhitelistAccess::ReadWrite && wl.entries()[0].range == WhitelistRange::Sixteen);
  CHECK(wl.add({0x2358, WhitelistAccess::ReadWrite, WhitelistRange::One, true}) == ListStatus::Conflict);
  CHECK(wl.add({0x2359, WhitelistAccess::ReadWrite, WhitelistRange::One}) == ListStatus::BadEntry);
  CHECK(wl.add({0x4000000, WhitelistAccess::ReadWrite, WhitelistRange::One}) == ListStatus::BadEntry);   // above bits 25:2
  CHECK(whitelist_value({0x2358, WhitelistAccess::ReadOnly, WhitelistRange::Four}) == (0x2358u | (1u << 28) | 1u));
  CHECK(whitelist_value({0x1000, WhitelistAccess::ReadWrite, WhitelistRange::SixtyFour, true}) == (0x1000u | (1u << 30) | 3u));

  Rig rig;
  rig.dev.regs.clear_log();
  const uint32_t base = 0x1C0000;   // vcs0
  wl.program(rig.mmio, base);
  const auto writes = rig.dev.regs.writes();
  CHECK(writes.size() == 12);
  for (uint32_t slot = 0; slot < 12 && slot < writes.size(); ++slot) {
    CHECK(writes[slot].offset == base + 0x4D0 + 4 * slot);
    if (slot >= 2) CHECK(writes[slot].value == base + 0x94);   // RING_NOPID of this engine
  }
  if (writes.size() >= 2) {
    CHECK(writes[0].value == (0x2358u | 2u));
    CHECK(writes[1].value == (0x4400u | 1u));
  }
  Xe2Whitelist full;
  for (uint32_t i = 0; i < 12; ++i) CHECK(full.add({0x8000 + 4 * i}) == ListStatus::Ok);
  CHECK(full.add({0x9000}) == ListStatus::Full);
  CHECK(full.slot_value(11, base) == 0x802C);
}

}  // namespace

int main() {
  test_tables_match_document();
  test_steered_read_sequence();
  test_plain_and_default_reads();
  test_multicast_and_instance_writes();
  test_semaphore_timeout();
  test_media_gt();
  test_threads();
  test_list_building();
  test_list_apply_and_verify();
  test_whitelist();
  if (g_failed) {
    printf("IntelXe2SteeringTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2SteeringTest: all passed\n");
  return 0;
}
