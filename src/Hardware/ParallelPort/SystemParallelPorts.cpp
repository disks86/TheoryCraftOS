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

#include "Hardware/ParallelPort/SystemParallelPorts.hpp"

namespace hardware {

void SystemParallelPorts::initialize() {
  static constexpr uint16_t kBases[] = {PcParallelPort::kLpt1, PcParallelPort::kLpt2, PcParallelPort::kLpt3};
  static constexpr const char* kNames[] = {"LPT1", "LPT2", "LPT3"};
  uint32_t found = 0;
  for (uint16_t base : kBases) {
    auto port = SharedPointer<PcParallelPort>::make(allocator_, allocator_, io_, timing_, base, kNames[found]);
    if (port && add(SharedPointer<IParallelPort>(port))) ++found;   // (the names go to the ports found, in order)
  }
}

bool SystemParallelPorts::add(SharedPointer<IParallelPort> port) {
  if (!port || !port->initialize()) return false;
  kernel::ScopedMutex guard(mutex_);
  if (ports_.push_back(port)) return true;
  port->shutdown();
  return false;
}

void SystemParallelPorts::shutdown() {
  stop_service();
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t i = ports_.count(); i > 0; --i) ports_[i - 1]->shutdown();   // newest first
  ports_.clear();
}

uint32_t SystemParallelPorts::count() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(ports_.count());
}

IParallelPort* SystemParallelPorts::at(uint32_t index) const {
  kernel::ScopedMutex guard(mutex_);
  return index < ports_.count() ? ports_[index].get() : nullptr;
}

SharedPointer<IParallelPort> SystemParallelPorts::share(uint32_t index) const {
  kernel::ScopedMutex guard(mutex_);
  return index < ports_.count() ? ports_[index] : SharedPointer<IParallelPort>();
}

void SystemParallelPorts::poll() {
  List<SharedPointer<IParallelPort>> snapshot(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<IParallelPort>& p : ports_.view()) {
      if (!snapshot.push_back(p)) [[unlikely]] break;   // (out of memory: the rest wait for the next round)
    }
  }
  for (const SharedPointer<IParallelPort>& p : snapshot.view()) p->poll();   // (outside the lock: polling touches hardware)
}

bool SystemParallelPorts::start_service() {
  if (service_) return true;
  stop_ = false;
  service_ = kernel::spawn(service_main, this, "parallel");
  return service_ != nullptr;
}

void SystemParallelPorts::stop_service() {
  if (!service_) return;
  __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
  kernel::join(service_);
  service_ = nullptr;
}

void SystemParallelPorts::service_main(void* self) {
  SystemParallelPorts* ports = static_cast<SystemParallelPorts*>(self);
  while (!__atomic_load_n(&ports->stop_, __ATOMIC_ACQUIRE)) {
    ports->poll();
    kernel::sleep_us(kPollIntervalUs);
  }
}

}  // namespace hardware
