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

// The Rockchip IOMMU of the RKNN NPU (Rknn/RknnIommu) against tests/FakeRknnIommu.hpp: entry packing, the address space, the enable / disable sequences
// as exact register write orders, every failure of the sequence, page faults and bus errors through the shared interrupt line, and threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeRknnIommu.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnIommu.hpp"

using namespace hardware;
using namespace hardware::rknn;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using W = FakeRknnIommu::Write;
constexpr uint32_t kLine = 142;   // GIC SPI 110

// What step 3 writes to DTE_ADDR for a directory.
uint32_t dte_for(uint64_t directory) { return pack_address(directory) | 1u; }

void test_packing() {
  CHECK(pack_address(0) == 0 && unpack_address(0) == 0);
  CHECK(pack_address(0xFFFFF000) == 0xFFFFF000 && unpack_address(0xFFFFF000) == 0xFFFFF000);
  CHECK(pack_address(0x1'0000'0000) == 0x100 && pack_address(0xF'0000'0000) == 0xF00 && pack_address(0x10'0000'0000) == 0x10 && pack_address(0xF0'0000'0000) == 0xF0);
  CHECK(pack_address(0xFF'FFFF'F000) == 0xFFFFFFF0);
  CHECK(pack_address(0x100'0000'0000) == 0);   // bit 40 is not representable
  CHECK(pack_address(0x1234'5FFF) == 0x12345000);
  for (uint64_t a : {uint64_t{0x1000}, uint64_t{0x8765'4000}, uint64_t{0x3'4567'8000}, uint64_t{0xAB'CDEF'0000}, uint64_t{0xFF'FFFF'F000}}) CHECK(unpack_address(pack_address(a)) == a);
  const RknnPageFormat format;
  CHECK(format.table_entry(0x2'3456'7000, 0) == 0x34567201u);
  CHECK(format.leaf_entry(0x2'3456'7000, kEntryReadable | kEntryWritable, 1) == 0x34567207u);
  CHECK(format.leaf_entry(0x1000, kEntryReadable, 1) == 0x1003u);
  CHECK(format.leaf_entry(0x1000, 0xFFFFFFFFFFFFFFF8ull, 1) == 0x1001u);   // only the two permission bits are taken from the flags
  CHECK(format.present(1, 0) && !format.present(0xFFFFFFFE, 1) && !format.is_block(1, 0));
  CHECK(format.table_address(0x34567201u, 0) == 0x2'3456'7000 && format.leaf_address(0xFFFFFFF7u, 1) == 0xFF'FFFF'F000);
  const driver::PageTableShape shape = RknnPageFormat::shape();
  CHECK(shape.valid() && shape.address_bits() == 32 && shape.table_bytes(0) == 4096 && shape.table_bytes(1) == 4096);
  CHECK(std::string(iommu_status_name(IommuStatus::Ok)) == "ok" && iommu_status_name(IommuStatus::TooManyAttached) != nullptr && iommu_status_name(static_cast<IommuStatus>(200)) != nullptr);
}

void test_address_space() {
  DmaArena arena;
  {
    RknnAddressSpace space(arena);
    uint32_t iova = 5;
    CHECK(!space.ready() && space.directory() == 0);
    CHECK(!space.map(0x10000, 4096, &iova) && iova == 0);   // not initialized
    CHECK(space.initialize() && space.ready() && space.initialize());
    CHECK(space.directory() != 0 && (space.directory() & 0xFFF) == 0 && arena.device_range_ok(space.directory(), 4096));
    CHECK(space.table_count() == 1 && space.mapping_count() == 0);
    const uint64_t all = space.free_bytes();
    CHECK(all == 0x100000000ull - 2 * 4096);

    driver::DmaBuffer a, b;
    CHECK(a.allocate(arena, 3 * 4096) && b.allocate(arena, 100));
    uint32_t ia = 0, ib = 0;
    CHECK(space.map(a, &ia) && ia == 0x1000);   // page 0 is never handed out
    CHECK(space.map(b, &ib) && ib == 0x4000 && space.mapping_count() == 2 && space.table_count() == 2);
    CHECK(*space.translate(ia) == a.bus() && *space.translate(ia + 0x2FFF) == a.bus() + 0x2FFF && *space.translate(ib + 5) == b.bus() + 5);
    CHECK(!space.translate(0) && !space.translate(ib + 0x1000) && !space.translate(0xFFFFF000));
    // The entries, read as the hardware reads them.
    uint32_t dte = 0, pte = 0;
    memcpy(&dte, reinterpret_cast<const uint8_t*>(space.directory()), 4);
    CHECK((dte & 0xF) == 1 && arena.device_range_ok(unpack_address(dte), 4096));
    memcpy(&pte, reinterpret_cast<const uint8_t*>(unpack_address(dte)) + 4 * 1, 4);
    CHECK(pte == (pack_address(a.bus()) | 7u));
    memcpy(&pte, reinterpret_cast<const uint8_t*>(unpack_address(dte)) + 4 * 0, 4);
    CHECK(pte == 0);

    // Bad arguments change nothing.
    uint32_t bad = 9;
    CHECK(!space.map(a.bus() + 1, 4096, &bad) && bad == 0);
    CHECK(!space.map(a.bus(), 0, &bad) && !space.map(uint64_t{1} << 40, 4096, &bad) && !space.map((uint64_t{1} << 40) - 4096, 8192, &bad));
    CHECK(!space.map(0x1000, 0x100000000ull, &bad) && !space.map(0x1000, ~uint64_t{0}, &bad));
    driver::DmaBuffer none;
    CHECK(!space.map(none, &bad));
    CHECK(!space.unmap(ia, 4096) && !space.unmap(ia + 0x1000, 2 * 4096) && !space.unmap(0x9000, 4096) && !space.unmap(ia, 0) && !space.unmap(ia, ~uint64_t{0}));
    CHECK(space.mapping_count() == 2 && *space.translate(ia) == a.bus());

    // A high physical address goes through the packing.
    uint32_t high = 0;
    CHECK(space.map(0xAB'CDEF'0000, 2 * 4096, &high) && *space.translate(high + 0x1234) == 0xAB'CDEF'1234);
    CHECK(space.unmap(high, 2 * 4096) && !space.translate(high));

    CHECK(space.unmap(ia, 3 * 4096 - 5) && !space.translate(ia) && !space.unmap(ia, 3 * 4096));   // the size is rounded as map() rounded it
    CHECK(space.unmap(ib, 100) && space.mapping_count() == 0 && space.free_bytes() == all);
    // The range is handed out again.
    CHECK(space.map(a, &ia) && ia == 0x1000 && space.unmap(ia, a.size()));

    // Out of memory for a page table: nothing stays mapped, the IOVA is given back.
    const uint64_t tables = space.table_count();
    arena.fail_after(0, true);
    uint32_t far = 0;
    CHECK(!space.map(0x40000000, 0x800000, &far) && far == 0);   // 8 MiB at 0x1000 crosses into directory slots 1 and 2: needs new tables
    arena.clear_failures();
    CHECK(space.mapping_count() == 0 && space.free_bytes() == all && space.table_count() == tables);
    arena.fail_after(1, true);   // the first new table comes, the second does not
    CHECK(!space.map(0x40000000, 0x800000, &far));
    arena.clear_failures();
    CHECK(space.mapping_count() == 0 && space.free_bytes() == all && !space.translate(0x1000) && !space.translate(0x400000));
    CHECK(space.map(0x40000000, 0x800000, &far) && far == 0x1000 && *space.translate(0x800FFF) == 0x40000000 + 0x7FFFFF && !space.translate(0x801000));
    CHECK(space.unmap(far, 0x800000));

    // IOVA exhaustion: the space is 4 GiB less two pages.
    uint32_t big1 = 0, big2 = 0, big3 = 0;
    CHECK(space.map(0x10'0000'0000, 0x80000000, &big1) && space.map(0x20'0000'0000, 0x7FFFE000, &big2) && space.free_bytes() == 0);
    CHECK(!space.map(0x1000, 4096, &big3));
    CHECK(*space.translate(big1 + 0x7FFFFFFF) == 0x10'7FFF'FFFF && *space.translate(0xFFFFEFFF) == 0x20'0000'0000 + (0xFFFFEFFFull - big2));
    CHECK(space.unmap(big2, 0x7FFFE000) && space.unmap(big1, 0x80000000) && space.free_bytes() == all);

    // The mapping table has room for kMaxMappings ranges.
    std::vector<uint32_t> many;
    for (uint32_t i = 0; i < RknnAddressSpace::kMaxMappings; ++i) {
      uint32_t at = 0;
      if (!space.map(0x50000000 + uint64_t{i} * 4096, 4096, &at)) break;
      many.push_back(at);
    }
    CHECK(many.size() == RknnAddressSpace::kMaxMappings);
    uint32_t over = 0;
    CHECK(!space.map(0x60000000, 4096, &over));
    for (uint32_t at : many) CHECK(space.unmap(at, 4096));
    CHECK(space.mapping_count() == 0 && space.free_bytes() == all);
  }
  CHECK(arena.live_device_allocations() == 0);
  // The directory cannot be allocated.
  arena.fail_after(0);
  RknnAddressSpace none(arena);
  CHECK(!none.initialize() && !none.ready());
  arena.clear_failures();
  FakeDriverTime time;
  FakeRknnIommu model("iommu", 1, arena);
  driver::IRegisterSpace* spaces[] = {&model.instance(0)};
  RknnIommu iommu(spaces, time);
  CHECK(iommu.enable(none) == IommuStatus::NoAddressSpace && model.writes().empty());
  RknnIommu no_instances(ArrayView<driver::IRegisterSpace* const>(), time);
  CHECK(none.initialize() && no_instances.enable(none) == IommuStatus::NoAddressSpace && no_instances.instance_count() == 0);
}

// The exact enable and disable sequences, for one instance and for two.
void test_sequences(uint32_t instances) {
  DmaArena arena;
  EventLog log;
  FakeDriverTime time(&log);
  FakeRknnIommu model("iommu", instances, arena, &log);
  RknnAddressSpace space(arena);
  CHECK(space.initialize());
  driver::IRegisterSpace* spaces[2] = {&model.instance(0), instances > 1 ? &model.instance(1) : nullptr};
  RknnIommu iommu(spaces, time);
  CHECK(iommu.instance_count() == instances && !iommu.enabled());
  const uint32_t dte = dte_for(space.directory());

  // A cold IOMMU: paging off, so nothing to stall; reset; program; enable; nothing stalled, so no stall-off command.
  const uint64_t before = time.now_us();
  CHECK(iommu.enable(space) == IommuStatus::Ok && iommu.enabled());
  std::vector<W> want;
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x00, 0xCAFEB000});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 6});
  for (uint32_t i = 0; i < instances; ++i) {
    want.push_back({i, 0x00, dte});
    want.push_back({i, 0x08, 4});
    want.push_back({i, 0x1C, 3});
    want.push_back({i, 0x24, 0x80000000});
  }
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 0});
  CHECK(model.wrote_exactly(want));
  if (!model.wrote_exactly(want)) model.dump_writes();
  CHECK(time.now_us() == before);   // nothing had to be waited for
  CHECK(model.paging() && !model.stalled() && model.dte() == dte && model.directory() == space.directory() && model.interrupt_mask() == 3 && model.auto_gating() == 0x80000000);
  CHECK(model.programmed_identically() && model.violations().empty());

  // Mapping while enabled flushes the first and the last page on every instance; unmapping flushes every page.
  driver::DmaBuffer buffer, one;
  CHECK(buffer.allocate(arena, 5 * 4096) && one.allocate(arena, 4096));
  model.clear_log();
  uint32_t iova = 0, iova_one = 0;
  CHECK(space.map(buffer, &iova));
  want.clear();
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x10, iova});   // the first page on every instance, then the last
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x10, iova + 4 * 4096});
  CHECK(model.wrote_exactly(want));
  model.clear_log();
  CHECK(space.map(one, &iova_one));
  want.clear();
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x10, iova_one});   // one page: flushed once
  CHECK(model.wrote_exactly(want));
  CHECK(log.contains("iommu[0] zap " + hex(iova)));
  // The model reaches the memory through the tables.
  buffer.view()[4096 + 7] = 0x5A;
  uint8_t* seen = model.translate(iova + 4096 + 7, 16, false);
  CHECK(seen == buffer.view().data() + 4096 + 7 && seen && *seen == 0x5A);
  CHECK(model.translate(iova, 5 * 4096, true) == buffer.view().data() && model.faults() == 0);
  model.clear_log();
  CHECK(space.unmap(iova, buffer.size()));
  CHECK(model.zapped_lines(0) == (std::vector<uint32_t>{iova, iova + 4096, iova + 2 * 4096, iova + 3 * 4096, iova + 4 * 4096}));
  if (instances > 1) CHECK(model.zapped_lines(1) == model.zapped_lines(0));
  model.clear_log();
  iommu.zap_all();
  want.clear();
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 4});
  CHECK(model.wrote_exactly(want) && log.contains("iommu[0] zap-all"));

  // Disable: stall, paging off, mask and directory cleared, stall off.
  model.clear_log();
  CHECK(iommu.disable() == IommuStatus::Ok && !iommu.enabled());
  want.clear();
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 2});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 1});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x1C, 0}), want.push_back({i, 0x00, 0});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 3});
  CHECK(model.wrote_exactly(want));
  if (!model.wrote_exactly(want)) model.dump_writes();
  CHECK(!model.paging() && !model.stalled() && model.dte() == 0 && model.interrupt_mask() == 0 && model.programmed_identically());
  // Detached: changes no longer reach it, and neither do zaps.
  model.clear_log();
  CHECK(space.map(buffer, &iova) && space.unmap(iova, buffer.size()));
  iommu.zap_all();
  iommu.zap(0x1000);
  CHECK(model.writes().empty());
  CHECK(iommu.disable() == IommuStatus::Ok && model.writes().empty());   // twice: nothing
  CHECK(model.translate(iova_one, 4, false) == nullptr && model.accesses_without_paging == 1 && model.faults() == 0);

  // A firmware that left paging on with a fault pending on the last instance: acknowledge, stall, then as before, and stall off at the end.
  model.leave_stale_fault(instances - 1, 0x1234000);
  if (instances > 1) model.leave_stale_fault(0, 0x1234000), model.instance(0).write32(0x08, 5);   // instance 0: paging on, no fault
  model.clear_log();
  CHECK(iommu.enable(space) == IommuStatus::Ok);
  want.clear();
  want.push_back({instances - 1, 0x08, 5});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 2});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x00, 0xCAFEB000});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 6});
  for (uint32_t i = 0; i < instances; ++i) {
    want.push_back({i, 0x00, dte});
    want.push_back({i, 0x08, 4});
    want.push_back({i, 0x1C, 3});
    want.push_back({i, 0x24, 0x80000000});
  }
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 0});
  CHECK(model.wrote_exactly(want));   // (the reset ended the stall, so no stall-off command is needed)
  if (!model.wrote_exactly(want)) model.dump_writes();
  CHECK(model.paging() && !model.stalled() && !model.fault_active(instances - 1));

  // Without the reset ("rockchip,disable-mmu-reset"), from an enabled state: stall, program, enable, stall off. Enabling again moves the IOMMU: it
  // is disabled first.
  RknnAddressSpace other(arena);
  CHECK(other.initialize());
  iommu.set_skip_reset(true);
  model.clear_log();
  CHECK(iommu.enable(other) == IommuStatus::Ok && model.directory() == other.directory());
  want.clear();
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 2});          // disable()
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 1});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x1C, 0}), want.push_back({i, 0x00, 0});
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 3});
  for (uint32_t i = 0; i < instances; ++i) {                                       // enable(): paging is off, so no stall; no reset
    want.push_back({i, 0x00, dte_for(other.directory())});
    want.push_back({i, 0x08, 4});
    want.push_back({i, 0x1C, 3});
    want.push_back({i, 0x24, 0x80000000});
  }
  for (uint32_t i = 0; i < instances; ++i) want.push_back({i, 0x08, 0});
  CHECK(model.wrote_exactly(want));
  if (!model.wrote_exactly(want)) model.dump_writes();
  // The first space no longer flushes this IOMMU; the second does.
  model.clear_log();
  CHECK(space.map(buffer, &iova) && model.writes().empty() && space.unmap(iova, buffer.size()));
  CHECK(other.map(buffer, &iova) && model.writes().size() == 2 * instances && other.unmap(iova, buffer.size()));
  CHECK(iommu.disable() == IommuStatus::Ok);
  CHECK(space.unmap(iova_one, 4096) && model.violations().empty());
}

// Each way the sequence can fail.
void test_failures() {
  DmaArena arena;
  EventLog log;
  auto fresh = [&](auto&& body) {
    FakeDriverTime time;
    FakeRknnIommu model("iommu", 2, arena, &log);
    RknnAddressSpace space(arena);
    CHECK(space.initialize());
    driver::IRegisterSpace* spaces[2] = {&model.instance(0), &model.instance(1)};
    RknnIommu iommu(spaces, time);
    body(model, space, iommu, time);
    // After any failure: not enabled, not attached (a map flushes nothing), interrupts not served.
    CHECK(!iommu.enabled());
    model.clear_log();
    uint32_t iova = 0;
    CHECK(space.map(0x40000000, 4096, &iova) && model.writes().empty() && space.unmap(iova, 4096));
    model.inject_bus_error();
    CHECK(!iommu.handle_interrupt());
  };
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    model.dead = true;
    CHECK(iommu.enable(space) == IommuStatus::NotResponding && time.total_delay_us() <= 1000);
    model.dead = false;
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime&) {
    model.dte_readback_wrong = true;
    CHECK(iommu.enable(space) == IommuStatus::NotResponding);
    CHECK(model.wrote_exactly({{0, 0x00, 0xCAFEB000}, {1, 0x00, 0xCAFEB000}, {0, 0x1C, 0}, {1, 0x1C, 0}}));   // the two test patterns, then only the masks: no reset, no directory
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    model.reset_never_completes = true;
    CHECK(iommu.enable(space) == IommuStatus::ResetFailed && time.total_delay_us() == 25'000 && time.delay_count() == 1);
    CHECK(!model.paging());
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    model.reset_is_slow = true;   // the second look, 25 ms later, finds it done
    CHECK(iommu.enable(space) == IommuStatus::Ok && time.total_delay_us() == 25'000 && model.paging());
    model.reset_is_slow = false;
    CHECK(iommu.disable() == IommuStatus::Ok);
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    model.leave_stale_fault(0, 0);
    model.instance(0).write32(0x08, 5);   // paging on, no fault
    model.never_stalls = true;
    CHECK(iommu.enable(space) == IommuStatus::StallTimeout);
    CHECK(time.total_delay_us() == 1000 && time.delay_count() == 10);   // every 100 us for 1 ms
    CHECK(model.interrupt_mask() == 0);
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    model.paging_never_enables = true;
    CHECK(iommu.enable(space) == IommuStatus::EnableTimeout && time.total_delay_us() == 1000);
    CHECK(model.interrupt_mask() == 0 && model.interrupt_mask(1) == 0);   // masked again
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    // Paging on at the start so that the sequence stalls, no reset to end the stall, and then the stall does not end.
    model.leave_stale_fault(0, 0);
    model.leave_stale_fault(1, 0);
    iommu.set_skip_reset(true);
    model.stall_never_ends = true;
    CHECK(iommu.enable(space) == IommuStatus::UnstallTimeout && time.total_delay_us() == 1000);
    CHECK(!model.fault_active(0) && !model.fault_active(1));   // both stale faults were acknowledged
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    CHECK(iommu.enable(space) == IommuStatus::Ok);
    model.paging_never_disables = true;
    CHECK(iommu.disable() == IommuStatus::DisableTimeout && time.total_delay_us() == 1000);
    CHECK(model.dte() == 0 && model.interrupt_mask() == 0);   // the rest of the sequence still ran
  });
  fresh([](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime&) {
    CHECK(iommu.enable(space) == IommuStatus::Ok);
    model.never_stalls = true;
    CHECK(iommu.disable() == IommuStatus::StallTimeout && !model.paging());
  });
  fresh([&](FakeRknnIommu& model, RknnAddressSpace& space, RknnIommu& iommu, FakeDriverTime& time) {
    // An address space serves kMaxAttached IOMMUs.
    std::vector<std::unique_ptr<FakeRknnIommu>> models;
    std::vector<std::unique_ptr<RknnIommu>> iommus;
    std::vector<driver::IRegisterSpace*> pointers(RknnAddressSpace::kMaxAttached);
    for (uint32_t i = 0; i < RknnAddressSpace::kMaxAttached; ++i) {
      models.push_back(std::make_unique<FakeRknnIommu>("m", 1, arena));
      pointers[i] = &models.back()->instance(0);
      iommus.push_back(std::make_unique<RknnIommu>(ArrayView<driver::IRegisterSpace* const>(&pointers[i], 1), time));
      CHECK(iommus.back()->enable(space) == IommuStatus::Ok);
    }
    CHECK(iommu.enable(space) == IommuStatus::TooManyAttached && model.writes().empty());
    uint32_t iova = 0;
    CHECK(space.map(0x40000000, 4096, &iova));
    for (auto& m : models) CHECK(m->zapped_lines() == std::vector<uint32_t>{iova});
    CHECK(space.unmap(iova, 4096));
    for (auto& one : iommus) CHECK(one->disable() == IommuStatus::Ok);
    CHECK(iommu.enable(space) == IommuStatus::Ok && iommu.disable() == IommuStatus::Ok);
  });
  CHECK(arena.live_device_allocations() == 0);
}

// Faults and bus errors, through the shared line, beside a second routine that stands for the NPU core's.
void test_interrupts() {
  DmaArena arena;
  EventLog log;
  FakeDriverTime time;
  FakeInterruptLines lines(&log);
  FakeRknnIommu model("iommu", 2, arena, &log, &lines, kLine);
  RknnAddressSpace space(arena);
  CHECK(space.initialize());
  driver::IRegisterSpace* spaces[2] = {&model.instance(0), &model.instance(1)};
  RknnIommu iommu(spaces, time);
  static uint32_t core_calls;
  core_calls = 0;
  const driver::InterruptRoutine core_routine = [](void*) { ++core_calls; return false; };
  CHECK(lines.attach(kLine, true, true, core_routine, nullptr, "rknn-core"));
  CHECK(lines.attach(kLine, true, true, &RknnIommu::interrupt_routine, &iommu, "rknn-iommu"));
  CHECK(lines.attached(kLine) == 2);

  // Not enabled: the routine touches nothing and says "not mine".
  model.clear_log();
  CHECK(!lines.raise(kLine) && model.writes().empty() && core_calls == 1 && lines.unhandled(kLine) == 1);
  CHECK(!iommu.last_fault().valid && iommu.fault_count() == 0);

  CHECK(iommu.enable(space) == IommuStatus::Ok);
  // The NPU's own interrupt: the IOMMU has no status and passes.
  model.clear_log();
  CHECK(!lines.raise(kLine) && model.writes().empty());

  driver::DmaBuffer buffer;
  CHECK(buffer.allocate(arena, 2 * 4096));
  uint32_t iova = 0;
  CHECK(space.map(buffer, &iova));
  // A read beyond the mapping: the fault is recorded, the cache flushed, the fault acknowledged, the status cleared, on both instances.
  model.clear_log();
  const uint32_t unhandled = lines.unhandled(kLine);
  CHECK(model.translate(iova + 2 * 4096 - 8, 16, false) == nullptr);
  CHECK(model.faults() == 1 && iommu.fault_count() == 2);   // one per instance
  IommuFault fault = iommu.last_fault();
  CHECK(fault.valid && fault.address == iova + 2 * 4096 && !fault.write);
  CHECK(model.wrote_exactly({{0, 0x08, 4}, {0, 0x08, 5}, {0, 0x18, 1}, {1, 0x08, 4}, {1, 0x08, 5}, {1, 0x18, 1}}));
  CHECK(!model.fault_active(0) && !model.fault_active(1) && model.raw_interrupts(0) == 0 && model.raw_interrupts(1) == 0);
  CHECK(lines.unhandled(kLine) == unhandled);   // the line was claimed
  // A write to an unmapped address.
  CHECK(model.translate(0x7000000, 4, true) == nullptr);
  fault = iommu.last_fault();
  CHECK(fault.valid && fault.address == 0x7000000 && fault.write && iommu.fault_count() == 4);
  // An entry that points at memory that is no longer device memory (the driver freed a buffer it left mapped).
  {
    driver::DmaBuffer gone;
    uint32_t stale = 0;
    CHECK(gone.allocate(arena, 4096) && space.map(gone, &stale));
    CHECK(model.translate(stale, 4, false) != nullptr);
    gone.release();
    CHECK(model.translate(stale, 4, false) == nullptr && model.wild_entries() == 1 && iommu.last_fault().address == stale);
    CHECK(space.unmap(stale, 4096));
  }
  // A bus error is counted and cleared.
  model.clear_log();
  model.inject_bus_error();
  CHECK(iommu.bus_error_count() == 2 && model.wrote_exactly({{0, 0x18, 2}, {1, 0x18, 2}}) && model.raw_interrupts() == 0);
  // Both at once on one instance.
  model.clear_log();
  CHECK(model.translate(0x9000000, 1, false) == nullptr);
  CHECK(iommu.fault_count() == 8);
  // A device that lost its clock reads all-ones: nothing is acknowledged.
  model.dead = true;
  model.clear_log();
  CHECK(!iommu.handle_interrupt() && model.writes().empty());
  model.dead = false;

  // Pages that are mapped but not adjacent in host memory: no fault, the model says so.
  driver::DmaBuffer p1, gap, p2;
  CHECK(p1.allocate(arena, 4096) && gap.allocate(arena, 4096) && p2.allocate(arena, 4096));
  uint32_t i1 = 0, i2 = 0;
  CHECK(space.map(p1, &i1) && space.map(p2, &i2) && i2 == i1 + 4096);
  const uint32_t faults = model.faults();
  CHECK(model.translate(i1 + 4000, 200, false) == nullptr && model.crossed_noncontiguous && model.faults() == faults);
  CHECK(model.translate(i1 + 4000, 96, false) == p1.view().data() + 4000);

  CHECK(space.unmap(i1, 4096) && space.unmap(i2, 4096) && space.unmap(iova, buffer.size()));
  CHECK(iommu.disable() == IommuStatus::Ok);
  lines.detach(kLine, &RknnIommu::interrupt_routine, &iommu);
  lines.detach(kLine, core_routine, nullptr);
  CHECK(lines.total_attached() == 0 && model.violations().empty() && model.programmed_identically());
}

// Threads map and unmap while the IOMMU is enabled and interrupts arrive.
void test_threads() {
  DmaArena arena(256ull << 20);
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeRknnIommu model("iommu", 2, arena, nullptr, &lines, kLine);
  RknnAddressSpace space(arena);
  CHECK(space.initialize());
  driver::IRegisterSpace* spaces[2] = {&model.instance(0), &model.instance(1)};
  RknnIommu iommu(spaces, time);
  CHECK(lines.attach(kLine, true, true, &RknnIommu::interrupt_routine, &iommu, "rknn-iommu"));
  CHECK(iommu.enable(space) == IommuStatus::Ok);
  constexpr uint32_t kThreads = 6, kRounds = 300;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      driver::DmaBuffer buffer;
      CHECK(buffer.allocate(arena, (1 + t % 3) * 4096));
      for (uint32_t round = 0; round < kRounds; ++round) {
        uint32_t iova = 0;
        if (!space.map(buffer, &iova)) {
          CHECK(false);
          return;
        }
        buffer.view()[round % buffer.size()] = static_cast<uint8_t>(t);
        const Optional<uint64_t> physical = space.translate(iova + 5);
        CHECK(physical && *physical == buffer.bus() + 5);
        uint8_t* seen = model.translate(iova, static_cast<uint32_t>(buffer.size()), true);
        CHECK(seen == buffer.view().data());
        if (round % 50 == 0) CHECK(model.translate(0xE0000000u + t * 0x10000, 4, false) == nullptr);   // a fault from this thread
        CHECK(space.unmap(iova, buffer.size()));
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(space.mapping_count() == 0 && iommu.fault_count() >= 2 && iommu.last_fault().valid);
  CHECK(iommu.disable() == IommuStatus::Ok && model.violations().empty());
  lines.detach(kLine, &RknnIommu::interrupt_routine, &iommu);
}

}  // namespace

int main() {
  test_packing();
  test_address_space();
  test_sequences(1);
  test_sequences(2);
  test_failures();
  test_interrupts();
  test_threads();
  if (g_failed) {
    printf("RknnIommuTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RknnIommuTest: all passed\n");
  return 0;
}
