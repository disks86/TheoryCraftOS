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

// The PRI ring of the Maxwell/Pascal unit against sections 5.4, 6, 7.3 and 14.1 of docs/Hardware/Nvidia/MaxwellPascal.md: the start-up of
// each scheme in its exact order, the interrupt service (station words, PRI timeout record, acknowledge), the GM20B ring reset, the
// acknowledge timeout, PRI error and dead-device values.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPrivring.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvmaxtest::chip;

namespace {

void test_gk104_start() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(0x122318, 0xfffc0000 | 0x1);   // the bits above 17 survive
  bar0.poke(0x122348, 0x00040000);
  CHECK(nvmaxwell_privring_init(chip(0x117), bar0, time) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x122318, 0xfffc1000}, {0x12231c, 0x200}, {0x122310, 0x800}, {0x122348, 0x00040100}, {0x1223b0, 0xfff},
                            {0x122348, 0x00040200}, {0x122358, 0x2880}}));
  CHECK_EQ(bar0.read_count(0x122348), 4u);   // two masked writes, each with its read-back
  CHECK_EQ(time.total_delay_us(), 0u);

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_privring_init(chip(0x118), dead, time) == NvMaxwellStatus::DeviceLost);
  CHECK_EQ(dead.write_count(), 1u);   // stops at the first register
}

void test_vbios_set_up() {
  for (uint16_t chipset : {0x120, 0x124, 0x126, 0x130, 0x132, 0x134, 0x136, 0x137, 0x138}) {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    CHECK(nvmaxwell_privring_init(chip(chipset), bar0, time) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.accesses().size(), 0u);
  }
}

std::vector<RegisterModel::Write> gm20b_start_writes() {
  return {{0x137250, 0x80000000}, {0x000200, 0xffffffdf}, {0x000200, 0xffffffff}, {0x1200a8, 0},     {0x12004c, 4},
          {0x122204, 2},          {0x122354, 0x800},      {0x128328, 0x800},      {0x124320, 0x800}};
}

void test_gm20b_start() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(0x137250, 0x8000003f);
  bar0.poke(reg::kPmcEnable, 0xffffffff);
  CHECK(nvmaxwell_privring_init(chip(0x12b), bar0, time) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly(gm20b_start_writes()));
  CHECK_EQ(bar0.read_count(0x122204), 1u);
  CHECK_EQ(bar0.read_count(0x000200), 4u);
  CHECK_EQ(time.total_delay_us(), 40u);   // 20 us after the disable, 20 us after the enable
  CHECK_EQ(time.delay_count(), 2u);

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_privring_init(chip(0x12b), dead, time) == NvMaxwellStatus::DeviceLost);

  // The SYS station answers with a PRI error after the start command: the ring did not come up.
  nvmaxtest::Bar0 pri;
  pri.define(0x122204).script({0xbadf5040});
  CHECK(nvmaxwell_privring_init(chip(0x12b), pri, time) == NvMaxwellStatus::PrivError);
  CHECK(pri.writes_to(0x122354).empty());
}

void test_gp10b_start() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  CHECK(nvmaxwell_privring_init(chip(0x13b), bar0, time) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x1200a8, 0}, {0x12004c, 4}, {0x122204, 2}, {0x009080, 0x800186a0}}));
  CHECK_EQ(bar0.read_count(0x122204), 1u);
}

void set_up_ring(nvmaxtest::Bar0& bar0, uint32_t hubs, uint32_t fbps, uint32_t gpcs) {
  bar0.poke(reg::kRingEnumHub, hubs);
  bar0.poke(reg::kRingEnumFbp, fbps);
  bar0.poke(reg::kRingEnumGpc, gpcs);
  bar0.define(reg::kRingCommand).self_clearing(0x3f, 2);   // the acknowledge completes after two more reads
}

void test_interrupt() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  set_up_ring(bar0, 2, 1, 3);
  bar0.poke(reg::kRingIntrStatus0, 0x100);
  bar0.poke(reg::kRingIntrStatus1, 0x4);   // GPC station 2
  bar0.poke(0x122120, 0x00419000);
  bar0.poke(0x122124, 0x12345678);
  bar0.poke(0x122128, 0x00000011);         // HUB 0 reports; HUB 1 does not
  bar0.poke(0x124128, 0);                  // FBP 0 quiet
  bar0.poke(0x128120 + 0x1000, 0x00504000);
  bar0.poke(0x128124 + 0x1000, 0xdeadbeef);
  bar0.poke(0x128128 + 0x1000, 0);         // a GPC station named by status 1 is reported even with a zero status word
  bar0.poke(reg::kPtimerPriTimeoutSave0, 0x80419002u);
  bar0.poke(reg::kPtimerPriTimeoutSave1, 0xcafe);
  bar0.poke(reg::kPtimerPriTimeoutFecsErrcode, 0xbadf1201);
  NvMaxwellPrivringReport r;
  CHECK(nvmaxwell_privring_intr(chip(0x124), bar0, time, &r) == NvMaxwellStatus::Ok);
  CHECK_EQ(r.status0, 0x100u);
  CHECK(r.sys_write_error() && !r.disconnect_fault() && !r.overflow_fault() && !r.start_connectivity_fault());
  CHECK_EQ(r.station_count, 2u);
  CHECK(r.stations[0].kind == NvMaxwellStationKind::Hub && r.stations[0].index == 0);
  CHECK_EQ(r.stations[0].address, 0x00419000u);
  CHECK_EQ(r.stations[0].data, 0x12345678u);
  CHECK_EQ(r.stations[0].status, 0x11u);
  CHECK(r.stations[1].kind == NvMaxwellStationKind::Gpc && r.stations[1].index == 2);
  CHECK_EQ(r.stations[1].data, 0xdeadbeefu);
  CHECK(!r.stations_truncated);
  CHECK_EQ(r.timeout_address(), 0x00419000u);
  CHECK(r.timeout_write() && r.timeout_fecs());
  CHECK_EQ(r.timeout_save1, 0xcafeu);
  CHECK_EQ(r.timeout_fecs_code, 0xbadf1201u);
  CHECK(!r.ring_reset);
  CHECK(bar0.wrote_exactly({{reg::kRingCommand, 2}}));
  CHECK_EQ(time.total_delay_us(), 40u);   // two 20 us waits until bits 5:0 read 0
}

void test_interrupt_report_optional_and_pri_error_station() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  set_up_ring(bar0, 1, 2, 0);
  bar0.poke(0x124128, 0xbadf3000);           // a station answering with a PRI error is not a report
  bar0.poke(0x124128 + 0x800, 0x1);
  NvMaxwellPrivringReport r;
  CHECK(nvmaxwell_privring_intr(chip(0x130), bar0, time, &r) == NvMaxwellStatus::Ok);
  CHECK_EQ(r.station_count, 1u);
  CHECK(r.stations[0].kind == NvMaxwellStationKind::Fbp && r.stations[0].index == 1);
  CHECK(nvmaxwell_privring_intr(chip(0x130), bar0, time, nullptr) == NvMaxwellStatus::Ok);
}

void test_interrupt_truncated() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  set_up_ring(bar0, 31, 0, 0);
  for (uint32_t i = 0; i < 31; ++i) bar0.poke(0x122128 + 0x800 * i, 1);
  NvMaxwellPrivringReport r;
  CHECK(nvmaxwell_privring_intr(chip(0x117), bar0, time, &r) == NvMaxwellStatus::Ok);
  CHECK_EQ(r.station_count, NvMaxwellPrivringReport::kMaxStations);
  CHECK(r.stations_truncated);
  CHECK(bar0.wrote_exactly({{reg::kRingCommand, 2}}));   // acknowledged all the same
}

void test_interrupt_timeout() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.define(reg::kRingCommand).on_read([](uint64_t) { return uint64_t{2}; });   // never completes
  CHECK(nvmaxwell_privring_intr(chip(0x12b), bar0, time, nullptr) == NvMaxwellStatus::Timeout);
  CHECK(time.total_delay_us() >= kRingAckTimeoutUs);
  CHECK(bar0.writes_to(0x137250).empty());   // no ring reset after a failed acknowledge
}

void test_gm20b_ring_reset() {
  for (uint32_t down : {0x1u, 0x2u, 0x4u}) {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    set_up_ring(bar0, 0, 0, 0);
    bar0.poke(reg::kRingIntrStatus0, down);
    bar0.poke(0x137250, 0x8000003f);
    bar0.poke(reg::kPmcEnable, 0xffffffff);
    NvMaxwellPrivringReport r;
    CHECK(nvmaxwell_privring_intr(chip(0x12b), bar0, time, &r) == NvMaxwellStatus::Ok);
    CHECK(r.ring_reset);
    std::vector<RegisterModel::Write> wanted = {{reg::kRingCommand, 2}};
    for (const auto& w : gm20b_start_writes()) wanted.push_back(w);
    CHECK(bar0.wrote_exactly(wanted));
  }
  // The same status on a dGPU (GK104 / GM200 schemes) is only reported.
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  set_up_ring(bar0, 0, 0, 0);
  bar0.poke(reg::kRingIntrStatus0, 0x7);
  NvMaxwellPrivringReport r;
  CHECK(nvmaxwell_privring_intr(chip(0x120), bar0, time, &r) == NvMaxwellStatus::Ok);
  CHECK(!r.ring_reset && r.disconnect_fault() && r.overflow_fault() && r.start_connectivity_fault());
  CHECK(bar0.wrote_exactly({{reg::kRingCommand, 2}}));
}

void test_interrupt_dead() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.set_dead(true);
  CHECK(nvmaxwell_privring_intr(chip(0x117), bar0, time, nullptr) == NvMaxwellStatus::DeviceLost);
  CHECK_EQ(bar0.write_count(), 0u);

  // The GPU falls off the bus while the acknowledge is pending: the wait ends at once.
  nvmaxtest::Bar0 falls;
  FakeDriverTime t2;
  falls.define(reg::kRingCommand).on_read([](uint64_t) { return uint64_t{0xffffffff}; });
  CHECK(nvmaxwell_privring_intr(chip(0x117), falls, t2, nullptr) == NvMaxwellStatus::DeviceLost);
  CHECK_EQ(t2.total_delay_us(), 0u);
}

void test_status_values() {
  CHECK(nvmaxwell_check_read(0) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_check_read(0xbadf1100) == NvMaxwellStatus::PrivError);
  CHECK(nvmaxwell_check_read(0xbadf5040) == NvMaxwellStatus::PrivError);
  CHECK(nvmaxwell_check_read(0xbad00000) == NvMaxwellStatus::Ok);   // only the 0xbadf.... pattern of section 6
  CHECK(nvmaxwell_check_read(0xffffffff) == NvMaxwellStatus::DeviceLost);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(NvMaxwellStatus::OutOfMemory); ++s)
    CHECK(nvmaxwell_status_name(static_cast<NvMaxwellStatus>(s))[0] != 'u' || s == static_cast<uint32_t>(NvMaxwellStatus::Unsupported));
}

}  // namespace

int main() {
  test_gk104_start();
  test_vbios_set_up();
  test_gm20b_start();
  test_gp10b_start();
  test_interrupt();
  test_interrupt_report_optional_and_pri_error_station();
  test_interrupt_truncated();
  test_interrupt_timeout();
  test_gm20b_ring_reset();
  test_interrupt_dead();
  test_status_values();
  return nvmaxtest::report("NvMaxwellPrivringTest");
}
