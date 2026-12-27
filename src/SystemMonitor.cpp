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

#include "SystemMonitor.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
#include "Hardware/CentralProcessingUnit/CpuTemperature.hpp"
#include "Hardware/HardwareMonitor/SystemHardwareMonitor.hpp"
#include "Kernel/Thread.hpp"
#include "Kernel/UserMode.hpp"
#include "Utility/AllocatedView.hpp"

uint32_t SystemMonitor::ticks_per_second() const { return kernel::tick_rate(); }
uint32_t SystemMonitor::core_count() const { return kernel::core_count(); }

bool SystemMonitor::core(uint32_t index, desktop::TaskCore* out) {
  kernel::CoreInfo info;
  if (!kernel::core_info(index, &info)) return false;
  out->online = info.online;
  out->efficiency = info.kind == hardware::CoreKind::Efficiency;
  out->busy_ticks = info.busy_ticks;
  out->idle_ticks = info.idle_ticks;
  return true;
}

uint32_t SystemMonitor::threads(desktop::TaskThread* out, uint32_t capacity) {
  ArrayView<kernel::ThreadInfo> info = allocate_view<kernel::ThreadInfo>(heap_, capacity);  // too big for a thread stack
  if (info.empty()) return 0;
  const uint32_t n = kernel::thread_snapshot(info.data(), static_cast<uint32_t>(info.size()));
  for (uint32_t i = 0; i < n; ++i) {
    desktop::TaskThread& t = out[i];
    t.id = info[i].id;
    __builtin_memcpy(t.name, info[i].name, sizeof t.name);
    t.state = info[i].state == kernel::ThreadState::Running ? desktop::TaskState::Running
              : info[i].state == kernel::ThreadState::Blocked ? desktop::TaskState::Blocked
                                                              : desktop::TaskState::Ready;
    t.idle = info[i].idle;
    t.core = info[i].core;
    t.cpu_ticks = info[i].cpu_ticks;
  }
  release_view(heap_, info);
  return n;
}

uint32_t SystemMonitor::processes(desktop::TaskProcess* out, uint32_t capacity) {
  ArrayView<kernel::usermode::ProcessInfo> info = allocate_view<kernel::usermode::ProcessInfo>(heap_, capacity);
  if (info.empty()) return 0;
  const uint32_t n = kernel::usermode::process_snapshot(info.data(), static_cast<uint32_t>(info.size()));
  for (uint32_t i = 0; i < n; ++i) {
    desktop::TaskProcess& p = out[i];
    p = desktop::TaskProcess();
    p.id = info[i].id;
    __builtin_memcpy(p.name, info[i].name, sizeof p.name);
    p.windows = info[i].windows;
    p.threads = info[i].threads;
    p.state = info[i].state == kernel::ThreadState::Running ? desktop::TaskState::Running
              : info[i].state == kernel::ThreadState::Blocked ? desktop::TaskState::Blocked
                                                              : desktop::TaskState::Ready;
    p.cpu_ticks = info[i].cpu_ticks;
    p.memory_bytes = info[i].memory_bytes;
  }
  release_view(heap_, info);
  // The time each program's GPU work took, from the GPU schedulers (docs/GpuScheduling.md).
  if (dxgk::Kernel* dxg = dxgk::system_kernel()) {
    constexpr uint32_t kClients = 128;
    ArrayView<gpusched::ClientStatistics> clients = allocate_view<gpusched::ClientStatistics>(heap_, kClients);
    if (!clients.empty()) {
      uint32_t count = 0;
      dxg->query_gpu_clients(clients, &count);
      if (count > kClients) count = kClients;
      for (const gpusched::ClientStatistics& c : clients.first(count))
        for (uint32_t i = 0; i < n; ++i)
          if (out[i].id == c.client) out[i].gpu_time_ns = c.gpu_time_ns;
      release_view(heap_, clients);
    }
  }
  return n;
}

bool SystemMonitor::terminate_process(uint64_t pid) { return kernel::usermode::terminate_process(pid); }

desktop::TaskMemory SystemMonitor::memory() {
  desktop::TaskMemory m;
  m.total_bytes = heap_.total_bytes();   // (the allocator's counters are read without a lock)
  m.free_bytes = heap_.free_bytes();
  return m;
}

int32_t SystemMonitor::cpu_temperature_millicelsius() {
  const int32_t own = hardware::cpu_temperature_millicelsius(pci_);
  if (own >= 0) return own;
  hardware::SystemHardwareMonitor* board = hardware::system_hardware_monitor();
  if (!board) return -1;
  const Optional<int32_t> reading = board->cpu_temperature_millicelsius();
  return reading && *reading >= 0 ? *reading : -1;
}

int32_t SystemMonitor::fan_rpm() {
  hardware::SystemHardwareMonitor* board = hardware::system_hardware_monitor();
  if (!board) return -1;
  const Optional<uint32_t> rpm = board->fan_rpm();
  if (!rpm || *rpm > 0x7FFFFFFFu) return -1;
  return static_cast<int32_t>(*rpm);
}

desktop::TaskGpu SystemMonitor::gpu() {
  desktop::TaskGpu g;
  if (!gpu_) return g;
  g.usage_percent = gpu_->utilization_percent();
  g.memory_known = gpu_->video_memory(&g.memory_total_bytes, &g.memory_used_bytes);
  g.temperature_millicelsius = gpu_->temperature_millicelsius();
  return g;
}

desktop::TaskNpu SystemMonitor::npu() {
  desktop::TaskNpu n;
  if (!npu_) return n;
  n.present = true;
  n.busy_us = npu_->busy_us();
  return n;
}

desktop::TaskBattery SystemMonitor::battery() {
  desktop::TaskBattery b;
  if (!battery_) return b;
  const hardware::BatteryStatus status = battery_->read();
  b.present = status.present;
  b.percent = status.percent;
  switch (status.state) {
    case hardware::BatteryState::Charging: b.state = desktop::ChargeState::Charging; break;
    case hardware::BatteryState::Discharging: b.state = desktop::ChargeState::Discharging; break;
    case hardware::BatteryState::Full: b.state = desktop::ChargeState::Full; break;
    case hardware::BatteryState::NotCharging: b.state = desktop::ChargeState::NotCharging; break;
    default: b.state = desktop::ChargeState::Unknown; break;
  }
  return b;
}
