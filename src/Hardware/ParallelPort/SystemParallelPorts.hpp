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
#include "Allocators/IAllocator.hpp"
#include "Hardware/ParallelPort/IParallelPort.hpp"
#include "Hardware/ParallelPort/PcParallelPort.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware {

// Finds every parallel port the machine has: the legacy LPT ports (0x378, 0x278 and 0x3BC) that answer, named LPT1, LPT2 and LPT3 in
// the order found (the BIOS's order: 0x378 is LPT1 on most machines and in QEMU). Ports are only found, not opened. poll() moves the
// queued bytes of all of them to their peripherals; it is meant to be called regularly from one thread.
//
// A program that uses a port holds share() (not the pointer at() hands out, which is only good while the list stays as it is).
class SystemParallelPorts {
 public:
  static constexpr uint64_t kPollIntervalUs = 1000;

  SystemParallelPorts(ISerialPortIo& io, IParallelPortTiming& timing, allocators::IAllocator& allocator)
      : io_(io), timing_(timing), allocator_(allocator), ports_(allocator) {}
  ~SystemParallelPorts() { shutdown(); }
  SystemParallelPorts(const SystemParallelPorts&) = delete;
  SystemParallelPorts& operator=(const SystemParallelPorts&) = delete;

  // Probes the legacy addresses.
  void initialize();
  // Adds a port found some other way (a PCI card); it is initialized here. False if it is not there.
  bool add(SharedPointer<IParallelPort> port);
  void shutdown();

  uint32_t count() const;
  IParallelPort* at(uint32_t index) const;
  SharedPointer<IParallelPort> share(uint32_t index) const;

  // One round of the polling, for callers that service the ports themselves.
  void poll();
  // Runs poll() every millisecond from a thread ("parallel").
  bool start_service();
  void stop_service();

 private:
  static void service_main(void* self);

  ISerialPortIo& io_;
  IParallelPortTiming& timing_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  List<SharedPointer<IParallelPort>> ports_;
  kernel::Thread* service_ = nullptr;
  bool stop_ = false;
};

}  // namespace hardware
