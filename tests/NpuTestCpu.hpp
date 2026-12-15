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

#pragma once
// The CPU and the scheduler an NPU class needs for what it leaves to the CPU: one core, and tasks done one after another.
#include <deque>
#include <utility>
#include "CPUScheduler/ICPUScheduler.hpp"
#include "Hardware/CentralProcessingUnit/ICentralProcessingUnit.hpp"

struct TestCpu final : hardware::ICentralProcessingUnit {
  const char* name() const override { return "test CPU"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  const char* model() const override { return "test"; }
  uint32_t core_count() const override { return 1; }
  uint32_t current_core() const override { return 0; }
  hardware::CoreKind core_kind(uint32_t) const override { return hardware::CoreKind::Performance; }
  bool start_on_core(uint32_t, hardware::CoreFunction, void*) override { return false; }
  bool core_busy(uint32_t) override { return false; }
  void halt() const override {}
  void pause() const override {}
  void breakpoint() const override {}
  void disable_interrupts() const override {}
  void enable_interrupts() const override {}
  uint64_t timestamp_counter() const override { return 0; }
};
struct TestScheduler final : scheduling::ICPUScheduler {
  std::deque<std::pair<scheduling::TaskFunction, void*>> tasks;
  bool submit(scheduling::TaskFunction fn, void* context, scheduling::TaskQueue, int32_t) override { return tasks.push_back({fn, context}), true; }
  bool run_next() override {
    if (tasks.empty()) return false;
    const auto t = tasks.front();
    tasks.pop_front();
    return t.first(t.second), true;
  }
  void run() override { while (run_next()) {} }
  uint64_t pending() const override { return tasks.size(); }
};
