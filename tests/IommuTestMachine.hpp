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

// What the IOMMU tests (DmaProtectionTest, IommuStreamTest) share: a processor, memory at chosen addresses, a PCI bus of made-up functions, and running the
// kernel's spin lock in a process.
#pragma once
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Allocators/Allocator.hpp"
#include "Hardware/Iommu/DmaProtection.hpp"

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {
using namespace hardware;

constexpr uint64_t kMiB = 1u << 20, kPage = 4096;
thread_local uint32_t t_core = 0;

struct Cpu final : ICentralProcessingUnit {
  const char* name() const override { return "host"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  const char* model() const override { return "host"; }
  uint32_t core_count() const override { return 16; }
  uint32_t current_core() const override { return t_core; }
  CoreKind core_kind(uint32_t) const override { return CoreKind::Performance; }
  bool start_on_core(uint32_t, CoreFunction, void*) override { return false; }
  bool core_busy(uint32_t) override { return false; }
  void halt() const override {}
  void pause() const override { std::this_thread::yield(); }
  void breakpoint() const override {}
  void disable_interrupts() const override {}
  void enable_interrupts() const override {}
  uint64_t timestamp_counter() const override { return 0; }
};

struct Ram final : IRandomAccessMemory {
  void* region = nullptr;
  uint64_t bytes = 0;
  const char* name() const override { return "ram"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint64_t total_bytes() const override { return bytes; }
  uint64_t usable_bytes() const override { return bytes; }
  void* base() const override { return region; }
};

void* map_at(uint64_t address, uint64_t bytes) {
  void* p = mmap(reinterpret_cast<void*>(address), bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  return p == MAP_FAILED ? nullptr : p;
}

// A PCI bus of made-up functions.
struct Bus final : IPciBus {
  struct Function { PciDeviceInfo info; uint32_t command; uint8_t secondary; uint8_t express; uint64_t bar = 0; };
  mutable std::vector<Function> functions;
  const char* name() const override { return "bus"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }
  bool pci_device(uint32_t i, PciDeviceInfo* out) const override {
    if (i >= functions.size()) return false;
    *out = functions[i].info;
    return true;
  }
  const Function* find(PciAddress a) const {
    for (const Function& f : functions)
      if (f.info.address.bus == a.bus && f.info.address.device == a.device && f.info.address.function == a.function) return &f;
    return nullptr;
  }
  uint32_t read32(PciAddress a, uint16_t offset) const override {
    const Function* f = find(a);
    if (!f) return ~0u;
    if (offset == 4) return f->command;
    if (offset == 0x18) return uint32_t{f->secondary} << 8 | a.bus;
    if (offset == 0x40) return 0x10 | (uint32_t{f->express} << 20);
    return 0;
  }
  void write32(PciAddress a, uint16_t offset, uint32_t value) const override {
    if (const Function* f = find(a); f && offset == 4) const_cast<Function*>(f)->command = value;
  }
  uint64_t memory_bar(PciAddress a, uint8_t index) const override {
    const Function* f = find(a);
    return f && index == 0 ? f->bar : 0;
  }
  uint16_t find_capability(PciAddress a, uint8_t id) const override {
    const Function* f = find(a);
    return f && id == 0x10 && f->express != 0xFF ? 0x40 : 0;
  }
  void add(PciAddress a, uint8_t class_code, uint8_t subclass, bool master, uint8_t secondary = 0, uint8_t express = 0) {
    functions.push_back({PciDeviceInfo{a, 0x1234, 1, class_code, subclass, 0}, master ? 6u : 2u, secondary, express, 0});
  }
};

uint16_t id_of(PciAddress a) { return static_cast<uint16_t>(a.bus << 8 | a.device << 3 | a.function); }

// The kernel's SpinLock masks interrupts, which a process may not: step over the one-byte cli and sti, so that the real lock runs here.
void skip_interrupt_masking(int, siginfo_t*, void* context) {
  greg_t& rip = static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP];
  const uint8_t instruction = *reinterpret_cast<const uint8_t*>(rip);
  if (instruction == 0xFA || instruction == 0xFB) ++rip;
  else signal(SIGSEGV, SIG_DFL);   // (a real fault: happens again, and ends the test)
}

void run_interrupt_masking_as_a_process() {
  struct sigaction action = {};
  action.sa_sigaction = skip_interrupt_masking;
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &action, nullptr);
}

}  // namespace
