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

// Host tests of the GuC/HuC unit only: a driver::ITimeSource on the host's monotonic clock, for tests where several threads wait at once.
//
// FakeDriverTime moves one shared clock by every thread's waits and spends no real time on them. With a thread that drains the G2H ring and
// others that poll, a drainer descheduled by a busy host for a few milliseconds lets the pollers run the shared clock past a 1 s timeout,
// which no real machine would do. On this clock a timeout needs the real time to pass.
#pragma once
#include <stdint.h>
#include <chrono>
#include <thread>
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeIntelUcRealTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

// The host's clock for the driver, with a FakeDriverTime moved along by every wait, for tests whose device models schedule their behaviour
// on the fake clock (a GuC that boots "50 ms" after its DMA): the driver's timeouts need real time to pass, the models still run.
class FakeIntelUcHybridTime final : public hardware::driver::ITimeSource {
 public:
  explicit FakeIntelUcHybridTime(FakeDriverTime& models) : models_(models) {}
  uint64_t now_us() const override { return real_.now_us(); }
  void delay_us(uint64_t us) override {
    real_.delay_us(us);
    models_.advance(us);
  }

 private:
  FakeIntelUcRealTime real_;
  FakeDriverTime& models_;
};

}  // namespace drivertest
