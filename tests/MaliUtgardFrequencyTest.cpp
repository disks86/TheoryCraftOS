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

// Frequency scaling of the Mali Utgard unit (docs/Hardware/Arm/MaliUtgard.md 15.2, 15.4): the `operating-points` parser (every truncation and every
// bit flip), the on-demand rule worked out by hand, the steps through IResourceControl in both orders and every failure, and the device's governor on
// the board model's virtual clock. Single-threaded (tests/KernelStubs.cpp).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeMaliUtgardBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardFrequency.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardBoard;
using Board = FakeMaliUtgardBoard;
using Status = driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSecond = 1'000'000;
constexpr uint64_t kMHz = 1'000'000;

void put_be32(std::vector<uint8_t>& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}
// `operating-points` as the devicetree stores it: (kHz, microvolts) pairs.
std::vector<uint8_t> property(std::initializer_list<std::pair<uint32_t, uint32_t>> points) {
  std::vector<uint8_t> out;
  for (const auto& p : points) {
    put_be32(out, p.first);
    put_be32(out, p.second);
  }
  return out;
}
ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// 200, 300, 400, 500 MHz at 0.95, 1.0, 1.05, 1.1 V.
OppTable four_points() {
  OppTable table;
  const std::vector<uint8_t> bytes = property({{400000, 1050000}, {200000, 950000}, {500000, 1100000}, {300000, 1000000}});
  CHECK(parse_operating_points(view(bytes), &table) == OppParse::Ok);
  return table;
}

void test_parse() {
  const OppTable table = four_points();
  // Sorted ascending, kHz to Hz.
  CHECK(table.count == 4);
  CHECK(table.points[0].hertz == 200 * kMHz && table.points[0].microvolts == 950000);
  CHECK(table.points[1].hertz == 300 * kMHz && table.points[2].hertz == 400 * kMHz && table.points[3].hertz == 500 * kMHz);
  CHECK(table.points[3].microvolts == 1100000);
  CHECK(table.ceiling(0) == 0 && table.ceiling(250 * kMHz) == 1 && table.ceiling(300 * kMHz) == 1 && table.ceiling(900 * kMHz) == 3);
  CHECK(table.find(400 * kMHz) == 2 && table.find(401 * kMHz) == 4);
  CHECK(OppTable{}.ceiling(5) == 0);

  OppTable out;
  CHECK(parse_operating_points(ConstByteView(), &out) == OppParse::Empty && out.count == 0);
  std::vector<uint8_t> odd = property({{200000, 950000}});
  odd.pop_back();
  CHECK(parse_operating_points(view(odd), &out) == OppParse::BadLength && out.count == 0);
  CHECK(parse_operating_points(view(property({{200000, 950000}, {0, 1000000}})), &out) == OppParse::ZeroFrequency && out.count == 0);
  CHECK(parse_operating_points(view(property({{200000, 950000}, {300000, 1}, {200000, 1000000}})), &out) == OppParse::Duplicate && out.count == 0);
  std::vector<uint8_t> many;
  for (uint32_t i = 0; i < kMaxOperatingPoints + 1; ++i) {
    put_be32(many, 100000 + 1000 * i);
    put_be32(many, 900000);
  }
  CHECK(parse_operating_points(view(many), &out) == OppParse::TooMany && out.count == 0);
  many.resize(8 * kMaxOperatingPoints);
  CHECK(parse_operating_points(view(many), &out) == OppParse::Ok && out.count == kMaxOperatingPoints);
  // A point without a voltage is kept (0: the supply is left alone).
  CHECK(parse_operating_points(view(property({{200000, 0}})), &out) == OppParse::Ok && out.points[0].microvolts == 0);
  for (uint32_t r = 0; r <= static_cast<uint32_t>(OppParse::TooMany); ++r) CHECK(opp_parse_name(static_cast<OppParse>(r))[0] != '?');

  // Every truncated prefix and every single-bit flip: never out of bounds; whatever is accepted is sorted, distinct and non-zero.
  const std::vector<uint8_t> valid = property({{200000, 950000}, {300000, 1000000}, {400000, 1050000}, {500000, 1100000}});
  auto well_formed = [](const OppTable& t) {
    for (uint32_t i = 0; i < t.count; ++i) {
      if (t.points[i].hertz == 0) return false;
      if (i > 0 && t.points[i - 1].hertz >= t.points[i].hertz) return false;
    }
    return true;
  };
  for (size_t length = 0; length < valid.size(); ++length) {
    const std::vector<uint8_t> prefix(valid.begin(), valid.begin() + static_cast<long>(length));
    const OppParse result = parse_operating_points(view(prefix), &out);
    if (length == 0) CHECK(result == OppParse::Empty);
    else if (length % 8 != 0) CHECK(result == OppParse::BadLength && out.count == 0);
    else CHECK(result == OppParse::Ok && out.count == length / 8 && well_formed(out));
  }
  uint32_t refused = 0;
  for (size_t bit = 0; bit < valid.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = valid;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const OppParse result = parse_operating_points(view(flipped), &out);
    if (result == OppParse::Ok) CHECK(out.count == 4 && well_formed(out));
    else CHECK(out.count == 0 && (result == OppParse::Duplicate || result == OppParse::ZeroFrequency));
    refused += result != OppParse::Ok;
  }
  // (a flip of a frequency cell onto another point's value is the only thing to refuse here: 200000 ^ bit never is 0 and rarely another point)
  CHECK(refused <= 4);
}

// --- 15.2: the on-demand rule, by hand. Thresholds: above 30 % the highest point; above 25 % stay; below, f * load / 27.5 %.

void test_governor() {
  const OppTable t = four_points();
  CHECK(ondemand_target(t, 0, 3, 31, 100) == 3);           // 31 % at 200 MHz: straight to the top
  CHECK(ondemand_target(t, 1, 3, 30, 100) == 1);           // exactly 30 %: not above the threshold, inside the band: stay
  CHECK(ondemand_target(t, 2, 3, 26, 100) == 2);           // 26 %: stay
  CHECK(ondemand_target(t, 2, 3, 25, 100) == 2);           // 25 %, below the band: 400 * 250 / 275 = 363.6 MHz, whose ceiling is 400 MHz
  CHECK(ondemand_target(t, 3, 3, 20, 100) == 2);           // 20 % at 500 MHz: 363.6 MHz -> 400 MHz
  CHECK(ondemand_target(t, 3, 3, 10, 100) == 0);           // 10 % at 500 MHz: 181.8 MHz -> 200 MHz
  CHECK(ondemand_target(t, 3, 3, 0, 100) == 0);            // idle: the lowest
  CHECK(ondemand_target(t, 3, 3, 15, 100) == 1);           // 15 % at 500 MHz: 272.7 MHz -> 300 MHz
  CHECK(ondemand_target(t, 0, 1, 90, 100) == 1);           // the cap
  CHECK(ondemand_target(t, 3, 1, 26, 100) == 1);           // above the cap: brought down to it
  CHECK(ondemand_target(t, 2, 3, 50, 0) == 2);             // no time passed
  CHECK(ondemand_target(t, 0, 3, 500, 100) == 3);          // busy longer than the window: taken as fully busy
  CHECK(ondemand_target(t, 1, 9, 10, 100) == 0);           // a cap past the table
  CHECK(ondemand_target(OppTable{}, 5, 5, 50, 100) == 0);
  // A sample of years: no overflow, the same answer as the short one.
  CHECK(ondemand_target(t, 3, 3, 10ull << 42, 100ull << 42) == 0);
  CHECK(ondemand_target(t, 0, 3, 40ull << 50, 100ull << 50) == 3);
}

// --- The steps through IResourceControl.

void test_steps() {
  const OppTable t = four_points();
  // The platform sets the operating point itself.
  {
    Board board(Model::Mali400, 0x1, true);
    MaliUtgardFrequency f;
    f.configure(&board.resources, board.device, t, 300 * kMHz);
    CHECK(f.start() && f.enabled() && f.current() == 1);
    CHECK(!board.log.contains("set_operating_point gpu@1c40000 300000000 1000000"));   // already there: nothing done
    CHECK(f.sample(40, 100) && f.current() == 3 && f.current_hertz() == 500 * kMHz);
    CHECK(board.log.contains("set_operating_point gpu@1c40000 500000000 1100000"));
    CHECK(!f.sample(28, 100) && f.current() == 3);
    CHECK(f.sample(5, 100) && f.current() == 0);
    CHECK(f.statistics().changes == 2 && f.statistics().samples == 3);
    // A refused step: stays, counted.
    board.resources.fail("set_operating_point", "", Status::Failed);
    CHECK(!f.sample(90, 100) && f.current() == 0 && f.statistics().failures == 1 && f.last_status() == Status::Failed);
    CHECK(f.sample(90, 100) && f.current() == 3);
    // 15.4: a cap lowers at once.
    f.set_cap(1);
    CHECK(f.cap() == 1 && f.current() == 1 && board.log.contains("set_operating_point gpu@1c40000 300000000 1000000"));
    CHECK(!f.sample(90, 100) && f.current() == 1);
    f.set_cap(99);
    CHECK(f.cap() == 3);
  }
  // Unknown clock: to the highest point. Between points: up to the next.
  {
    Board board(Model::Mali400, 0x1, true);
    MaliUtgardFrequency f;
    f.configure(&board.resources, board.device, t, 0);
    CHECK(f.start() && f.current() == 3 && board.log.contains("set_operating_point gpu@1c40000 500000000 1100000"));
    f.configure(&board.resources, board.device, t, 250 * kMHz);
    CHECK(f.start() && f.current() == 1 && board.log.contains("set_operating_point gpu@1c40000 300000000 1000000"));
    // Refused at the start: scaling off, nothing else touched.
    board.resources.fail("set_operating_point", "", Status::Timeout);
    f.configure(&board.resources, board.device, t, 250 * kMHz);
    CHECK(!f.start() && !f.enabled() && f.current_hertz() == 0 && !f.sample(90, 100));
  }
  // The platform leaves it to the unit: voltage first going up, clock first going down.
  {
    Board board(Model::Mali400, 0x1, true);
    board.resources.fail("set_operating_point", "", Status::Unsupported, false);
    MaliUtgardFrequency f;
    f.configure(&board.resources, board.device, t, 250 * kMHz);
    CHECK(f.start() && f.current() == 1);
    CHECK(board.log.in_order({"supply_set_voltage gpu@1c40000 mali 1000000 1000000", "clock_set_rate gpu@1c40000 core 300000000"}));
    board.log.clear();
    CHECK(f.sample(50, 100) && f.current() == 3);
    CHECK(board.log.in_order({"supply_set_voltage gpu@1c40000 mali 1100000 1100000", "clock_set_rate gpu@1c40000 core 500000000"}));
    CHECK(board.resources.rate(board.device, "core") == 500 * kMHz && board.resources.microvolts(board.device, "mali") == 1100000);
    board.log.clear();
    CHECK(f.sample(5, 100) && f.current() == 0);
    CHECK(board.log.in_order({"clock_set_rate gpu@1c40000 core 200000000", "supply_set_voltage gpu@1c40000 mali 950000 950000"}));
    CHECK(board.resources.microvolts(board.device, "mali") == 950000);
    // Going up, the clock refuses: the voltage goes back.
    board.resources.fail("clock_set_rate", "core", Status::Failed);
    CHECK(!f.sample(50, 100) && f.current() == 0 && f.last_status() == Status::Failed && std::string(f.last_step()) == "core clock rate");
    CHECK(board.resources.microvolts(board.device, "mali") == 950000 && board.resources.rate(board.device, "core") == 200 * kMHz);
    // Going up, the supply refuses: the clock is not touched, and the GPU never goes faster than now (the cap).
    board.resources.fail("supply_set_voltage", "mali", Status::Failed);
    board.log.clear();
    CHECK(!f.sample(50, 100) && f.current() == 0 && f.cap() == 0 && !board.log.contains("clock_set_rate gpu@1c40000 core 500000000"));
    CHECK(!f.sample(50, 100) && f.current() == 0);
    // Going down, the supply refuses: the step is made (a higher voltage is safe).
    f.configure(&board.resources, board.device, t, 500 * kMHz);
    CHECK(f.start() && f.current() == 3);
    board.resources.fail("supply_set_voltage", "mali", Status::Failed);
    CHECK(f.sample(1, 100) && f.current() == 0 && board.resources.rate(board.device, "core") == 200 * kMHz && f.last_status() == Status::Failed);
    // Going down, the clock refuses: nothing changes.
    f.configure(&board.resources, board.device, t, 500 * kMHz);
    CHECK(f.start());
    board.resources.fail("clock_set_rate", "core", Status::Timeout);
    CHECK(!f.sample(1, 100) && f.current() == 3);
  }
  // A node without a `mali` supply: the clock alone.
  {
    Board board(Model::Mali400, 0x1, true);
    board.resources.fail("set_operating_point", "", Status::Unsupported, false);
    driver::PlatformDevice bare = board.device;
    bare.reference_count = 0;
    MaliUtgardFrequency f;
    f.configure(&board.resources, bare, t, 200 * kMHz);
    board.resources.strict = false;
    CHECK(f.start() && f.sample(90, 100) && f.current() == 3);
    CHECK(!board.log.contains("supply_set_voltage") && board.log.contains("clock_set_rate gpu@1c40000 core 500000000"));
  }
  // No table or no resources: off.
  {
    Board board(Model::Mali400, 0x1, true);
    MaliUtgardFrequency f;
    f.configure(nullptr, board.device, t, 0);
    CHECK(!f.start() && !f.enabled());
    f.configure(&board.resources, board.device, OppTable{}, 0);
    CHECK(!f.start() && f.current_hertz() == 0);
    f.set_cap(3);
  }
}

// --- The device: busy time from job start to job end, sampled every 50 ms (15.2).

void test_device() {
  Board board(Model::Mali400, 0x1, true);
  const OppTable t = four_points();
  board.resources.set_rate(board.device, "core", 300 * kMHz);
  MaliUtgardDevice::Config config = board.config();
  config.operating_points = &t;
  MaliUtgardDevice device;
  CHECK(device.start(config) == MaliUtgardDevice::StartError::None);
  CHECK(device.frequency_scaling() && device.frequency_hertz() == 300 * kMHz);
  UniquePointer<MaliUtgardAddressSpace> space;
  MaliUtgardBuffer lists;
  CHECK(device.create_address_space(&space) && device.create_buffer(*space, 64 * 1024, &lists));
  GpSubmit gp;
  gp.space = space.get();
  gp.job.vs_start = lists.va, gp.job.vs_end = lists.va + 0x100;
  gp.job.plbu_start = lists.va + 0x1000, gp.job.plbu_end = lists.va + 0x1100;
  gp.job.heap_start = lists.va + 0x8000, gp.job.heap_end = lists.va + 0x10000;

  // A job running for 40 ms of the 50 ms window: 80 % busy, up to 500 MHz.
  board.time.advance(10'000);
  device.poll();
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(gp, &job) == SubmitError::None);
  board.time.advance(40'000);
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  device.poll();
  CHECK(device.frequency_hertz() == 500 * kMHz && board.log.contains("set_operating_point gpu@1c40000 500000000 1100000"));
  CHECK(device.statistics().gpu_busy_us >= 40'000 && device.statistics().gpu_busy_us < 41'000);
  // An idle window: down to the lowest point.
  board.time.advance(50'000);
  device.poll();
  CHECK(device.frequency_hertz() == 200 * kMHz && device.frequency_statistics().changes == 2);
  // A window with 14 ms of work at 200 MHz: 28 %, inside the band: stays.
  MaliUtgardJobHandle second;
  CHECK(device.submit_gp(gp, &second) == SubmitError::None);
  board.time.advance(14'000);
  board.gp_done();
  CHECK(device.wait(second, kSecond) == driver::FenceStatus::Done);
  board.time.advance(50'000 - 14'000);
  device.poll();
  CHECK(device.frequency_hertz() == 200 * kMHz);
  // A cooling device's cap.
  device.set_frequency_cap(0);
  MaliUtgardJobHandle third;
  CHECK(device.submit_gp(gp, &third) == SubmitError::None);
  board.time.advance(50'000);
  board.gp_done();
  CHECK(device.wait(third, kSecond) == driver::FenceStatus::Done);
  device.poll();
  CHECK(device.frequency_hertz() == 200 * kMHz);
  device.set_frequency_cap(3);
  // No samples while the GPU is powered down (200 ms idle): the next window starts at the power-up.
  board.time.advance(300'000);
  device.poll();
  CHECK(!device.powered());
  const uint64_t samples = device.frequency_statistics().samples;
  board.time.advance(200'000);
  device.poll();
  CHECK(device.frequency_statistics().samples == samples);
  device.destroy_buffer(lists);
  CHECK(device.destroy_address_space(space));
  device.stop();
  CHECK(board.resources.all_off());

  // Without operating points the clock is left alone.
  Board plain(Model::Mali400, 0x1, true);
  MaliUtgardDevice other;
  CHECK(other.start(plain.config()) == MaliUtgardDevice::StartError::None);
  CHECK(!other.frequency_scaling() && other.frequency_hertz() == 0 && !plain.log.contains("set_operating_point"));
  other.stop();
  // A platform that refuses the first step: the device runs, without scaling.
  Board refusing(Model::Mali400, 0x1, true);
  refusing.resources.fail("set_operating_point", "", Status::Failed);
  MaliUtgardDevice third_device;
  MaliUtgardDevice::Config refused = refusing.config();
  refused.operating_points = &t;
  CHECK(third_device.start(refused) == MaliUtgardDevice::StartError::None && !third_device.frequency_scaling());
  third_device.stop();
  CHECK(refusing.resources.all_off());
}

}  // namespace

int main() {
  test_parse();
  test_governor();
  test_steps();
  test_device();
  if (g_failed) {
    printf("MaliUtgardFrequencyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardFrequencyTest: all passed\n");
  return 0;
}
