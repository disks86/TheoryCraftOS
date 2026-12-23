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

// DVFS (docs/Hardware/Arm/MaliValhallCsf.md 15.1): the on-demand rule (45 % up, 5 % down differential) at its edges and with large windows, the
// table checks, the 50 ms window, the operating point set through FakeResourceControl, a failure keeping the old point, no table or no resource
// service, suspend and resume, and set_busy from another thread while poll runs.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDvfs.hpp"

using namespace hardware::mali_csf;
using hardware::driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr OperatingPoint kTable[] = {{200'000'000, 700'000}, {400'000'000, 800'000}, {600'000'000, 900'000}, {800'000'000, 1'000'000}};

void test_rule() {
  // Above 45 %: the top; above 40 %: kept; else scaled to 42.5 %.
  CHECK(ondemand_target(46, 100, 400'000'000, 800'000'000) == 800'000'000);
  CHECK(ondemand_target(45, 100, 400'000'000, 800'000'000) == 400'000'000);
  CHECK(ondemand_target(41, 100, 400'000'000, 800'000'000) == 400'000'000);
  const uint64_t t = ondemand_target(40, 100, 400'000'000, 800'000'000);   // 400 * 0.40 / 0.425 = 376.47 MHz
  CHECK(t > 376'000'000 && t < 377'000'000);
  const uint64_t u = ondemand_target(20, 100, 800'000'000, 800'000'000);   // 376.47 MHz again
  CHECK(u > 376'000'000 && u < 377'000'000);
  // Unknown frequency or an empty window: the top.
  CHECK(ondemand_target(10, 100, 0, 800'000'000) == 800'000'000 && ondemand_target(0, 0, 400'000'000, 800'000'000) == 800'000'000);
  // Windows of hours: scaled down without overflow, same answer.
  const uint64_t big = ondemand_target(uint64_t{20} << 30, uint64_t{100} << 30, 800'000'000, 800'000'000);
  CHECK(big > 376'000'000 && big < 377'000'000);
}

struct Fixture {
  drivertest::EventLog log;
  drivertest::FakeResourceControl control{log};
  drivertest::FakeDriverTime time;
  hardware::driver::PlatformDevice device = drivertest::FakePlatformBus::make("gpu@fb000000", "rockchip,rk3588-mali");
  MaliCsfDvfs dvfs{&control, device, time};
  void window(uint64_t busy_us, uint64_t idle_us) {
    dvfs.set_busy(true);
    time.advance(busy_us);
    dvfs.set_busy(false);
    time.advance(idle_us);
  }
};

void test_table_and_unsupported() {
  Fixture f;
  CHECK(f.dvfs.poll() == Status::Unsupported && f.dvfs.next_poll_us() == 0);
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(), 0) == Status::InvalidArgument);
  const OperatingPoint descending[] = {{400, 1}, {200, 1}}, same[] = {{400, 1}, {400, 2}}, zero[] = {{0, 1}};
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(descending, 2), 0) == Status::InvalidArgument);
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(same, 2), 0) == Status::InvalidArgument);
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(zero, 1), 0) == Status::InvalidArgument);
  OperatingPoint many[kMaxOperatingPoints + 1];
  for (uint32_t i = 0; i <= kMaxOperatingPoints; ++i) many[i] = {uint64_t{i + 1} * 1000, 1};
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(many, kMaxOperatingPoints + 1), 0) == Status::InvalidArgument);
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(many, kMaxOperatingPoints), 0) == Status::Ok);
  // No resource service: Unsupported even with a table.
  drivertest::FakeDriverTime time;
  MaliCsfDvfs none(nullptr, f.device, time);
  CHECK(none.set_table(ArrayView<const OperatingPoint>(kTable, 4), 400'000'000) == Status::Ok && none.poll() == Status::Unsupported);
}

void test_windows() {
  Fixture f;
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(kTable, 4), 400'000'000) == Status::Ok);
  CHECK(f.dvfs.next_poll_us() == f.time.now_us() + kDvfsPeriodUs);
  // Not due yet.
  f.window(30'000, 0);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.changes() == 0);
  // 100 % busy: the top point, with its voltage.
  f.window(20'000, 0);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.current_hz() == 800'000'000 && f.dvfs.last_load_percent() == 100);
  CHECK(f.log.contains("set_operating_point gpu@fb000000 800000000 1000000"));
  // 42 %: kept.
  f.window(21'000, 29'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.current_hz() == 800'000'000 && f.dvfs.last_load_percent() == 42 && f.dvfs.changes() == 1);
  // 20 %: 376 MHz wanted, the next point up is 400 MHz.
  f.window(10'000, 40'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.current_hz() == 400'000'000 && f.dvfs.changes() == 2);
  CHECK(f.log.contains("set_operating_point gpu@fb000000 400000000 800000"));
  // Idle: the lowest point.
  f.window(0, 50'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.current_hz() == 200'000'000 && f.dvfs.last_load_percent() == 0);
  // Busy across the window's end: counted up to the poll, the rest goes to the next window.
  f.dvfs.set_busy(true);
  f.time.advance(50'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.current_hz() == 800'000'000);
  f.time.advance(10'000);
  f.dvfs.set_busy(false);
  f.time.advance(40'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.last_load_percent() == 20);
  // A failure keeps the old point and is reported; the next window tries again.
  f.control.fail("set_operating_point", "", ResourceStatus::Failed);
  f.window(0, 50'000);
  CHECK(f.dvfs.poll() == Status::NoPower && f.dvfs.current_hz() == 400'000'000);
  f.window(0, 50'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.current_hz() == 200'000'000);
  f.control.fail("set_operating_point", "", ResourceStatus::Unsupported);
  f.window(50'000, 0);
  CHECK(f.dvfs.poll() == Status::Unsupported && f.dvfs.current_hz() == 200'000'000);
}

void test_suspend() {
  Fixture f;
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(kTable, 4), 800'000'000) == Status::Ok);
  f.dvfs.set_busy(true);
  f.time.advance(10'000);
  f.dvfs.suspend();
  CHECK(f.dvfs.next_poll_us() == 0);
  f.time.advance(1'000'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.changes() == 0);   // nothing while suspended
  f.dvfs.resume();
  // The second off does not count as idle: a busy window after resume is 100 %.
  f.time.advance(50'000);
  CHECK(f.dvfs.poll() == Status::Ok && f.dvfs.last_load_percent() == 100 && f.dvfs.current_hz() == 800'000'000);
}

void test_threads() {
  Fixture f;
  CHECK(f.dvfs.set_table(ArrayView<const OperatingPoint>(kTable, 4), 400'000'000) == Status::Ok);
  std::atomic<bool> stop{false};
  std::thread scheduler([&] {
    bool busy = false;
    while (!stop.load()) {
      busy = !busy;
      f.dvfs.set_busy(busy);
    }
  });
  for (int i = 0; i < 2000; ++i) {
    f.time.advance(1'000);
    const Status s = f.dvfs.poll();
    CHECK(s == Status::Ok);
    CHECK(f.dvfs.last_load_percent() <= 100);
  }
  stop = true;
  scheduler.join();
}

}  // namespace

int main() {
  test_rule();
  test_table_and_unsupported();
  test_windows();
  test_suspend();
  test_threads();
  if (g_failed) {
    printf("MaliCsfDvfsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfDvfsTest: all passed\n");
  return 0;
}
