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

// The IOMMU (Hardware/Iommu): page tables of both makers, then DmaProtection against simulated units. A simulated unit answers its registers and queues on
// a thread of its own, walks the tables with a walker written from the specifications, and remembers translations until it is told to forget them, as real
// ones do: a flush that is missing shows as a device that still reaches freed memory. The allocator is the kernel's, on memory mapped for it.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "Allocators/Allocator.hpp"
#include "Hardware/Iommu/DmaProtection.hpp"

using namespace hardware;
using Kind = DmaRemappingUnit::Kind;
using Result = DmaProtection::Result;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1u << 20, kPage = 4096;
constexpr uint64_t kAddress = 0x000FFFFFFFFFF000ull;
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
  struct Function { PciDeviceInfo info; uint32_t command; uint8_t secondary; uint8_t express; };
  std::vector<Function> functions;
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
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress a, uint8_t id) const override {
    const Function* f = find(a);
    return f && id == 0x10 && f->express != 0xFF ? 0x40 : 0;
  }
  void add(PciAddress a, uint8_t class_code, uint8_t subclass, bool master, uint8_t secondary = 0, uint8_t express = 0) {
    functions.push_back({PciDeviceInfo{a, 0x1234, 1, class_code, subclass, 0}, master ? 6u : 2u, secondary, express});
  }
};

uint16_t id_of(PciAddress a) { return static_cast<uint16_t>(a.bus << 8 | a.device << 3 | a.function); }

// One unit. Register accesses of the driver are plain memory; serve() gives them their meaning.
class Unit {
 public:
  static constexpr uint64_t kBytes = 0x4000;
  struct Options { bool queue = true, pass_through = true, coherent = true, caching = false; uint32_t widths = 6; bool large = true; };

  Unit(Kind kind, Options o) : kind_(kind), options_(o) {
    registers_ = static_cast<uint8_t*>(aligned_alloc(4096, kBytes));
    memset(registers_, 0, kBytes);
    if (kind == Kind::VtD) {
      put64(0x08, uint64_t{o.widths} << 8 | (uint64_t{0x20} << 24) | (o.large ? uint64_t{1} << 34 : 0) | (uint64_t{1} << 39) | (uint64_t{3} << 40) | (uint64_t{9} << 48) |
                      (uint64_t{3} << 54) | (o.caching ? 1u << 7 : 0));
      put64(0x10, (o.coherent ? 1 : 0) | (o.queue ? 2 : 0) | (o.pass_through ? 1u << 6 : 0) | (uint64_t{0x10} << 8));
    } else {
      put64(0x30, o.queue ? 1u << 6 : 0);   // (here: "invalidate all" exists)
    }
    thread_ = std::thread([this] { while (!end_) { serve(); std::this_thread::yield(); } });
  }
  ~Unit() {
    end_ = true;
    thread_.join();
    free(registers_);
  }
  uint64_t base() const { return reinterpret_cast<uint64_t>(registers_); }
  MmioRegion region(uint64_t bytes) const { return MmioRegion(base(), bytes); }
  uint32_t get32(uint32_t o) const { return __atomic_load_n(reinterpret_cast<uint32_t*>(registers_ + o), __ATOMIC_SEQ_CST); }
  uint64_t get64(uint32_t o) const { return __atomic_load_n(reinterpret_cast<uint64_t*>(registers_ + o), __ATOMIC_SEQ_CST); }
  void put32(uint32_t o, uint32_t v) { __atomic_store_n(reinterpret_cast<uint32_t*>(registers_ + o), v, __ATOMIC_SEQ_CST); }
  void put64(uint32_t o, uint64_t v) { __atomic_store_n(reinterpret_cast<uint64_t*>(registers_ + o), v, __ATOMIC_SEQ_CST); }
  bool translating() const { return kind_ == Kind::VtD ? get32(0x1C) >> 31 : get32(0x18) & 1; }
  // Registers whose bits the driver clears by writing ones: the unit's own values carry a mark in a bit that means nothing, a value without it is a write.
  static constexpr uint32_t kMark = 1u << 20;
  void change32(uint32_t o, uint32_t clear, uint32_t set) {
    uint32_t* at = reinterpret_cast<uint32_t*>(registers_ + o);
    uint32_t old = __atomic_load_n(at, __ATOMIC_SEQ_CST);
    while (!__atomic_compare_exchange_n(at, &old, (old & ~clear) | set, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
  }
  void take_ones(uint32_t o, uint32_t bits) {
    uint32_t value = get32(o);
    if ((value & bits) && !(value & kMark)) change32(o, bits, 0);
  }
  std::atomic<bool> frozen{false};   // answers nothing any more

  // A request of a device. True: it reaches memory (at the same address, or the test fails).
  bool reach(uint16_t id, uint64_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!translating()) return true;
    const uint64_t page = address & ~uint64_t{4095};
    auto device = devices_.find(id);
    if (device == devices_.end()) {
      const Context c = look_up(id);
      if (!c.valid) return refuse(id, address);
      device = devices_.emplace(id, c).first;
    }
    const Context c = device->second;
    if (c.pass) return true;
    const auto key = std::make_pair(c.domain, page);
    auto cached = pages_.find(key);
    if (cached == pages_.end()) {
      uint64_t out = 0;
      const bool ok = walk(c, page, &out);
      if (ok) CHECK(out == page);
      if (!ok && !options_.caching && kind_ == Kind::VtD) return refuse(id, address);
      cached = pages_.emplace(key, ok).first;          // (caching mode, and AMD-Vi: what is missing is remembered too)
    }
    return cached->second || refuse(id, address);
  }
  std::atomic<uint32_t> commands{0};

 private:
  struct Context { bool valid = false, pass = false; uint16_t domain = 0; uint64_t root = 0; uint32_t levels = 0; };
  static uint64_t word(uint64_t address) { return __atomic_load_n(reinterpret_cast<const uint64_t*>(address), __ATOMIC_ACQUIRE); }

  Context look_up(uint16_t id) const {
    Context c;
    if (kind_ == Kind::VtD) {
      const uint64_t root = word(root_ + (id >> 8) * 16);
      if (!(root & 1)) return c;
      const uint64_t entry = (root & kAddress) + (id & 0xFF) * 16, low = word(entry), high = word(entry + 8);
      if (!(low & 1)) return c;
      const uint32_t type = (low >> 2) & 3;
      CHECK(type == 0 || (type == 2 && options_.pass_through));
      c = {true, type == 2, static_cast<uint16_t>(high >> 8), low & kAddress, static_cast<uint32_t>(high & 7) + 2};
      CHECK((options_.widths >> (high & 7)) & 1);
    } else {
      const uint64_t entry = (get64(0) & kAddress) + uint64_t{id} * 32, w0 = word(entry), w1 = word(entry + 8);
      if ((w0 & 3) != 3) return c;
      const uint32_t mode = (w0 >> 9) & 7;
      CHECK((w0 >> 61 & 3) == 3);
      c = {true, mode == 0, static_cast<uint16_t>(w1), w0 & kAddress, mode};
    }
    CHECK(c.domain != 0);
    return c;
  }
  bool walk(const Context& c, uint64_t page, uint64_t* out) const {
    if (page >> (12 + 9 * c.levels)) return false;
    uint64_t table = c.root;
    for (uint32_t level = c.levels; level > 0; --level) {
      const uint64_t entry = word(table + ((page >> (12 + 9 * (level - 1))) & 511) * 8), size = uint64_t{1} << (12 + 9 * (level - 1));
      bool leaf;
      if (kind_ == Kind::VtD) {
        if ((entry & 3) != 3) return false;
        leaf = level == 1 || (entry & 0x80);
        if (leaf && level > 1) CHECK(options_.large && level == 2);
      } else {
        if (!(entry & 1) || (entry >> 61 & 3) != 3) return false;
        const uint32_t next = (entry >> 9) & 7;
        leaf = next == 0;
        CHECK(leaf || next == level - 1);
      }
      if (leaf) {
        CHECK((entry & kAddress & (size - 1)) == 0);
        *out = (entry & kAddress) | (page & (size - 1));
        return true;
      }
      table = entry & kAddress;
    }
    return false;
  }

  bool refuse(uint16_t id, uint64_t address) {
    if (kind_ == Kind::VtD) {
      for (uint32_t r = 0x200; r < 0x240; r += 16) {
        take_ones(r + 12, 1u << 31);
        if (get32(r + 12) >> 31) continue;
        put64(r, address & ~uint64_t{4095});
        put32(r + 8, id);
        put32(r + 12, 1u << 31 | kMark | 5);   // a write, reason 5
        return false;
      }
      change32(0x34, 0, 1 | kMark);
      return false;
    }
    if (!(get32(0x2020) & 8) || (get32(0x2020) & 1)) return false;   // (the log does not run)
    const uint32_t tail = get32(0x2018), next = (tail + 16) % 4096;
    if (next == get32(0x2010)) { change32(0x2020, 0, 1 | kMark); return false; }
    uint32_t* entry = reinterpret_cast<uint32_t*>((get64(0x10) & kAddress) + tail);
    entry[0] = id;
    entry[2] = static_cast<uint32_t>(address);
    entry[3] = static_cast<uint32_t>(address >> 32);
    __atomic_store_n(&entry[1], 2u << 28 | 1u << 21, __ATOMIC_RELEASE);
    put32(0x2018, next);
    return false;
  }

  void forget_pages(uint32_t domain, uint64_t base, uint64_t bytes) {
    for (auto it = pages_.begin(); it != pages_.end();)
      it = it->first.first == domain && it->first.second - base < bytes ? pages_.erase(it) : ++it;
  }

  void serve() {
    if (frozen) return;
    std::lock_guard<std::mutex> guard(mutex_);
    if (kind_ == Kind::VtD) serve_intel();
    else serve_amd();
  }
  void serve_intel() {
    const uint32_t command = get32(0x18);
    take_ones(0x34, 0x7F);
    for (uint32_t r = 0x200; r < 0x240; r += 16) take_ones(r + 12, 1u << 31);
    if (command & (1u << 30)) {
      root_ = get64(0x20) & kAddress;
      root_set_ = true;
      put32(0x18, command & ~(1u << 30));
    }
    put32(0x1C, (command & 0x86800000) | (root_set_ ? 1u << 30 : 0));
    if (!(get32(0x64) >> 31)) put32(0x64, 0);
    if (get64(0x28) >> 63) { devices_.clear(); put64(0x28, 0); ++commands; }
    if (get64(0x108) >> 63) {
      const uint64_t c = get64(0x108), at = get64(0x100);
      invalidate((c >> 60) & 3, static_cast<uint16_t>(c >> 32), at);
      put64(0x108, 0);
    }
    if (!(command & (1u << 26))) { put64(0x80, 0); return; }
    while (get64(0x80) != get64(0x88)) {
      const uint64_t head = get64(0x80), at = (get64(0x90) & kAddress) + head, low = word(at), high = word(at + 8);
      switch (low & 15) {
        case 1: CHECK(((low >> 4) & 3) == 1); devices_.clear(); break;
        case 2: CHECK((low >> 6 & 3) == 3); invalidate((low >> 4) & 3, static_cast<uint16_t>(low >> 16), high); break;
        case 5: __atomic_store_n(reinterpret_cast<uint32_t*>(high), static_cast<uint32_t>(low >> 32), __ATOMIC_RELEASE); break;
        default: CHECK(false);
      }
      ++commands;
      put64(0x80, (head + 16) % 4096);
    }
  }
  void invalidate(uint32_t how, uint16_t domain, uint64_t at) {
    if (how == 1) pages_.clear();
    else if (how == 2) forget_pages(domain, 0, ~uint64_t{0});
    else if (how == 3) {
      const uint64_t bytes = uint64_t{4096} << (at & 63);
      CHECK((at & 63) <= 9 && (at & (bytes - 1) & kAddress) == 0);
      forget_pages(domain, at & kAddress, bytes);
    } else CHECK(false);
  }
  void serve_amd() {
    const uint32_t control = get32(0x18);
    take_ones(0x2020, 1);
    change32(0x2020, 0x18, ((control & 5) == 5 ? 8 : 0) | ((control & 0x1001) == 0x1001 ? 16 : 0));
    if ((control & 0x1001) != 0x1001) return;
    CHECK((get64(0) & 0x1FF) == 511 && (get64(8) >> 56) == 8 && (get64(0x10) >> 56) == 8);
    while (get64(0x2000) != get64(0x2008)) {
      const uint64_t head = get64(0x2000), at = (get64(8) & kAddress) + head, first = word(at), second = word(at + 8);
      const uint32_t w0 = static_cast<uint32_t>(first), w1 = static_cast<uint32_t>(first >> 32);
      switch (w1 >> 28) {
        case 1:
          CHECK(w0 & 1);
          __atomic_store_n(reinterpret_cast<uint64_t*>((w0 & ~7u) | uint64_t{w1 & 0xFFFFF} << 32), second, __ATOMIC_RELEASE);
          break;
        case 2: devices_.erase(static_cast<uint16_t>(w0)); break;
        case 3: {
          uint64_t base = second & ~uint64_t{4095}, bytes = 4096;
          if (second & 1) {   // the lowest zero bit from bit 12 up says the size
            const int zero = __builtin_ctzll(~(second >> 12)) + 12;
            bytes = zero >= 51 ? ~uint64_t{0} : uint64_t{2} << zero;
            base = zero >= 51 ? 0 : base & ~(bytes - 1);
          }
          forget_pages(w1 & 0xFFFF, base, bytes);
          break;
        }
        case 8: CHECK(options_.queue); devices_.clear(); pages_.clear(); break;
        default: CHECK(false);
      }
      ++commands;
      put64(0x2000, (head + 16) % 4096);
    }
  }

  Kind kind_;
  Options options_;
  uint8_t* registers_ = nullptr;
  uint64_t root_ = 0;
  bool root_set_ = false;
  std::map<uint16_t, Context> devices_;
  std::map<std::pair<uint32_t, uint64_t>, bool> pages_;
  std::mutex mutex_;
  std::atomic<bool> end_{false};
  std::thread thread_;
};

struct Mapper final : IRegisterMapper {
  std::vector<Unit*> units;
  bool refuse = false;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    for (Unit* u : units)
      if (!refuse && u->base() == physical && length <= Unit::kBytes) { *region = u->region(length); return true; }
    return false;
  }
};

using Bytes = std::vector<uint8_t>;
void put(Bytes& b, uint64_t value, int size) { for (int i = 0; i < size; ++i) b.push_back(static_cast<uint8_t>(i < 8 ? value >> (8 * i) : 0)); }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

constexpr PciAddress kDisk{0, 2, 0}, kNic{0, 3, 0}, kGpu{0, 1, 0}, kOldSound{3, 4, 0}, kOldNic{3, 5, 0}, kPlugged{7, 0, 0};
constexpr uint64_t kReserved = 0x7F000000;

struct Machine {
  Cpu cpu;
  Bus bus;
  Mapper mapper;
  Ram ram;
  allocators::Allocator allocator{ram};
  Bytes ivrs, dmar;
  std::vector<uint8_t> driven;

  Machine(void* low, void* high, std::vector<Unit*> units, Kind kind) {
    ram.region = low;
    ram.bytes = 32 * kMiB;
    memset(low, 0, 64);
    CHECK(allocator.initialize() && allocator.add_region(high, 32 * kMiB));
    mapper.units = units;
    bus.add(kGpu, 3, 0, true);                              // the firmware shows its picture with it
    bus.add(kDisk, 1, 8, true);                             // and read the kernel from this
    bus.add(kNic, 2, 0, false);                             // has a firmware driver, not started yet
    bus.add({0, 4, 0}, 6, 4, true, 2, 4);                   // a root port, and behind it a bridge to conventional PCI
    bus.add({2, 0, 0}, 6, 4, true, 3, 7);
    bus.add(kOldSound, 4, 1, false);
    bus.add(kOldNic, 2, 0, true);
    driven = {0, 0, 1, 1, 1, 0, 0};
    if (kind == Kind::VtD) {
      dmar.resize(48);
      for (Unit* u : units) { put(dmar, 0, 2); put(dmar, 16, 2); put(dmar, 1, 2); put(dmar, 0, 2); put(dmar, u->base(), 8); }
      put(dmar, 1, 2); put(dmar, 24, 2); put(dmar, 0, 4); put(dmar, kReserved, 8); put(dmar, kReserved + 0x1FFF, 8);
    } else {
      ivrs.resize(48);
      for (Unit* u : units) {
        put(ivrs, 0x11, 1); put(ivrs, 0x0F, 1); put(ivrs, 40 + 4 + 12, 2); put(ivrs, 2, 2); put(ivrs, 0x40, 2); put(ivrs, u->base(), 8);
        put(ivrs, 0, 2); put(ivrs, 0, 6); put(ivrs, 0, 16);
        put(ivrs, 2, 1); put(ivrs, 0xA0, 2); put(ivrs, 0xD7, 1);                        // select 00:14.0
        put(ivrs, 0x43, 1); put(ivrs, 0x500, 2); put(ivrs, 0, 1); put(ivrs, 0, 1); put(ivrs, 0x4A0, 2); put(ivrs, 0, 1);   // 05:00.0 to
        put(ivrs, 4, 1); put(ivrs, 0x5FF, 2); put(ivrs, 0, 1);                          // 05:1f.7 ask as 04:14.0
      }
      put(ivrs, 0x21, 1); put(ivrs, 1, 1); put(ivrs, 32, 2); put(ivrs, 0xA0, 2); put(ivrs, 0, 2); put(ivrs, 0, 8); put(ivrs, kReserved, 8); put(ivrs, 0x2000, 8);
    }
  }
  DmaProtection::Machine description() {
    DmaProtection::Machine m;
    m.ivrs = view(ivrs);
    m.dmar = view(dmar);
    m.mapper = &mapper;
    m.pci = &bus;
    m.memory_end = 0x400000000ull;
    m.firmware_driven = ConstByteView(driven.data(), driven.size());
    return m;
  }
};

uint64_t at(const void* p) { return reinterpret_cast<uint64_t>(p); }

void test_protection(void* low, void* high, Kind kind, Unit::Options options, const char* what) {
  const int before = g_failed;
  Unit first(kind, options), second(kind, options);
  Unit* const units[] = {&first, &second};
  if (kind == Kind::AmdVi) first.put32(0x18, 1);            // left on by the firmware
  else first.put32(0x18, 1u << 31 | 1u << 25);              // ... with its interrupt remapping
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  Machine m(low, high, {&first, &second}, kind);
  auto all = [&](PciAddress a, uint64_t address) {          // what both units say
    const bool one = first.reach(id_of(a), address), two = second.reach(id_of(a), address);
    CHECK(one == two);
    return one;
  };
  const uint64_t kernel_memory = at(m.allocator.allocate(4096));
  {
    DmaProtection protection(m.allocator, m.cpu);
    const Result started = protection.start(m.description());
    CHECK(started == Result::On);
    if (started != Result::On) {
      printf("  %s: did not start (%d)\n", what, static_cast<int>(started));
      return;
    }
    CHECK(m.allocator.set_device_memory_observer(&protection));
    CHECK(protection.on() && protection.unit_count() == 2 && protection.units_left_on() == 1 && first.translating() && second.translating());
    if (kind == Kind::VtD) CHECK(first.get32(0x1C) & (1u << 23));   // ordinary interrupt messages pass
    CHECK(protection.firmware_functions() == 4);

    // The firmware's devices reach all, everyone else nothing but what is reserved.
    CHECK(all(kGpu, kernel_memory) && all(kDisk, kernel_memory) && all(kNic, kernel_memory) && all(kOldNic, kernel_memory));
    CHECK(!all(kPlugged, kernel_memory) && !all({0, 31, 3}, kernel_memory) && !all(kPlugged, 0) && !all(kPlugged, ~uint64_t{0} >> 8));
    CHECK(all(kPlugged, kReserved) && all(kPlugged, kReserved + 0x1FFF) && !all(kPlugged, kReserved + 0x2000) && !all(kPlugged, kReserved - 1));
    // Requests from behind the bridge carry ids of the bridge, which follow the function that the firmware has there.
    CHECK(all({3, 0, 0}, kernel_memory) && all({2, 0, 0}, kernel_memory) && !all(kOldSound, kernel_memory));
    claim_device_dma(kOldSound);
    CHECK(all({3, 0, 0}, kernel_memory));
    claim_device_dma(kOldNic);
    CHECK(!all({3, 0, 0}, kernel_memory) && !all({2, 0, 0}, kernel_memory) && !all(kOldNic, kernel_memory));

    claim_device_dma(kDisk);
    CHECK(!all(kDisk, kernel_memory) && all(kGpu, kernel_memory) && protection.firmware_functions() == 2 && protection.access(kDisk) == DmaAccess::DeviceMemory);
    release_device_dma(kDisk);
    release_device_dma(kDisk);
    CHECK(all(kDisk, kernel_memory) && protection.firmware_functions() == 3);
    claim_device_dma(kDisk);
    claim_device_dma(kDisk);
    CHECK(!all(kDisk, kernel_memory));

    // A device that came later goes to the firmware, with no memory left: the allocator then gives up its spare device memory, which comes back to the IOMMU.
    for (const bool full : {true, false}) {
      void* held = nullptr;
      void* device = m.allocator.allocate_dma(100, 64);
      if (full) {
        for (const uint64_t size : {kMiB, uint64_t{32768}, uint64_t{4096}})
          while (void* p = m.allocator.allocate(size)) *static_cast<void**>(p) = held, held = p;
      }
      m.allocator.deallocate(device);   // (its span stays with the allocator)
      release_device_dma(kPlugged);
      CHECK(full || all(kPlugged, kernel_memory));
      CHECK(!all({8, 0, 0}, kernel_memory));
      claim_device_dma(kPlugged);
      CHECK(!all(kPlugged, kernel_memory));
      while (held) {
        void* next = *static_cast<void**>(held);
        m.allocator.deallocate(held);
        held = next;
      }
    }
    m.allocator.trim();

    // Memory of devices: there from the allocation to the freeing, to the byte of its pages.
    for (const uint64_t bytes : {uint64_t{100}, uint64_t{4096}, uint64_t{20000}, uint64_t{100000}, 3 * kMiB, 5 * kMiB + 4096}) {
      for (const bool anywhere : {false, true}) {
        uint8_t* p = static_cast<uint8_t*>(anywhere ? m.allocator.allocate_device(bytes, 4096) : m.allocator.allocate_dma(bytes, 64));
        CHECK(p);
        if (!p) continue;
        CHECK(anywhere || !(at(p) >> 32));
        for (uint64_t o = 0; o < bytes; o += 4096) CHECK(all(kDisk, at(p) + o));
        CHECK(all(kDisk, at(p) + bytes - 1) && protection.reachable(at(p)));
        m.allocator.deallocate(p);
        m.allocator.trim();
        for (uint64_t o = 0; o < bytes; o += 4096) CHECK(!all(kDisk, at(p) + o));
        CHECK(!protection.reachable(at(p)));
      }
    }
    CHECK(m.allocator.device_bytes() == 0);
    void* ordinary = m.allocator.allocate(3 * kMiB);
    CHECK(ordinary && !all(kDisk, at(ordinary)));
    m.allocator.deallocate(ordinary);

    // What was refused is noted, and more than fits is said to be lost.
    IommuFault fault;
    bool lost = false;
    // (a unit takes a written register in its own time)
    auto settle = [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); };
    auto drain = [&] {   // true: some were lost
      bool any = false;
      for (int i = 0; i < 4000; ++i) {
        lost = false;
        const bool found = protection.next_fault(&fault, &lost);
        any |= lost;
        if (found) continue;
        if (!lost) break;
        settle();
      }
      settle();
      return any;
    };
    (void)drain();
    CHECK(!protection.next_fault(&fault, &lost) && !lost);
    CHECK(!first.reach(id_of(kDisk), kernel_memory + 0x10));
    CHECK(protection.next_fault(&fault, &lost) && fault.requester == id_of(kDisk) && (fault.address & ~uint64_t{4095}) == (kernel_memory & ~uint64_t{4095}) && fault.write && fault.request);
    settle();
    CHECK(!protection.next_fault(&fault, &lost) && !lost);
    for (int i = 0; i < 600; ++i) (void)first.reach(id_of(kDisk), kernel_memory);
    CHECK(drain());
    CHECK(!first.reach(id_of(kDisk), kernel_memory) && protection.next_fault(&fault, &lost) && fault.requester == id_of(kDisk));   // (it goes on afterwards)

    // Several cores allocate, use and free device memory at the same time; nothing is reachable after it was freed.
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        t_core = t + 1;
        uint32_t seed = t + 7;
        for (int i = 0; i < 150; ++i) {
          seed = seed * 1103515245 + 12345;
          const uint64_t bytes = 20000 + (seed >> 8) % (i % 16 ? 200000 : 3 * kMiB);
          void* p = i & 1 ? m.allocator.allocate_device(bytes, 4096) : m.allocator.allocate_dma(bytes, 4096);
          if (!p) continue;
          const uint64_t last = at(p) + bytes - 1;
          CHECK(all(kDisk, at(p)) && all(kDisk, last));
          m.allocator.deallocate(p);
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(m.allocator.device_bytes() == 0 && !protection.broken());

    // Back to the firmware.
    CHECK(m.allocator.set_device_memory_observer(nullptr));
    protection.stop();
    CHECK(!protection.on() && !first.translating() && !second.translating() && all(kDisk, kernel_memory));
    claim_device_dma(kGpu);   // (nobody listens)
  }
  m.allocator.deallocate(reinterpret_cast<void*>(kernel_memory));
  m.allocator.trim();
  (void)units;
  printf("  %s: %s\n", what, g_failed == before ? "ok" : "FAILED");
}

// A unit that stops answering must not let freed memory be used again, and one that never answers must not keep the machine from starting.
void test_stuck(void* low, void* high, Kind kind) {
  Unit unit(kind, {});
  Machine m(low, high, {&unit}, kind);
  DmaProtection* protection = new DmaProtection(m.allocator, m.cpu);   // (what a hung unit may still look at is not freed)
  CHECK(protection->start(m.description()) == Result::On && m.allocator.set_device_memory_observer(protection));
  void* p = m.allocator.allocate_dma(64 * 1024, 4096);
  CHECK(p);
  const uint64_t held = m.allocator.device_bytes();
  unit.frozen = true;
  m.allocator.deallocate(p);
  CHECK(protection->broken() && m.allocator.device_bytes() == held);
  unit.frozen = false;
  m.allocator.deallocate(m.allocator.allocate_dma(64 * 1024, 4096));
  CHECK(m.allocator.device_bytes() > held);
  CHECK(m.allocator.set_device_memory_observer(nullptr));
  protection->stop();
  CHECK(!unit.translating());

  Unit dead(kind, {});
  dead.frozen = true;
  if (kind == Kind::AmdVi) dead.put32(0x2020, 8);   // (its event log never ends)
  Machine m2(low, high, {&dead}, kind);
  DmaProtection* never = new DmaProtection(m2.allocator, m2.cpu);
  CHECK(never->start(m2.description()) == Result::Stuck);
  CHECK(!never->on());
}

void test_refusals(void* low, void* high) {
  Unit narrow(Kind::VtD, {.widths = 8});   // five levels only
  Machine m(low, high, {&narrow}, Kind::VtD);
  {
    DmaProtection p(m.allocator, m.cpu);
    const uint64_t free = m.allocator.free_bytes();
    CHECK(p.start(m.description()) == Result::Unsupported && !p.on() && !narrow.translating());
    m.allocator.trim();
    CHECK(m.allocator.free_bytes() + 64 * 1024 >= free);
    m.mapper.refuse = true;
    CHECK(p.start(m.description()) == Result::NoRegisters);
    DmaProtection::Machine none = m.description();
    none.dmar = ConstByteView();
    CHECK(p.start(none) == Result::NoUnits);
  }
  // Device memory that nobody was told about: the observer is refused.
  void* early = m.allocator.allocate_dma(20000, 64);
  DmaProtection p(m.allocator, m.cpu);
  CHECK(!m.allocator.set_device_memory_observer(&p));
  m.allocator.deallocate(early);
  CHECK(m.allocator.set_device_memory_observer(&p) && m.allocator.set_device_memory_observer(nullptr));
}

void test_page_table(void* low, void* high, IommuPageFormat::Entries entries, uint8_t levels, bool large) {
  Machine m(low, high, {}, Kind::VtD);
  IommuPageTable t;
  t.initialize({entries, levels, large, true}, IommuPageTable::allocate_table(m.allocator));
  using R = IommuPageTable::Result;
  auto map = [&](uint64_t base, uint64_t bytes) {
    uint32_t added = 0;
    R r;
    while ((r = t.map(base, bytes)) == R::NeedsTables) t.add_table(IommuPageTable::allocate_table(m.allocator)), ++added;
    CHECK(r != R::Done || added <= t.tables_for(base, bytes));
    return r;
  };
  CHECK(t.map(0x1000, 0x1000) == R::NeedsTables);
  CHECK(map(0x1000, 0x1000) == R::Done && t.is_mapped(0x1FFF) && !t.is_mapped(0x2000) && !t.is_mapped(0xFFF));
  CHECK(map(1, 0x1000) == R::BadRange && map(0, 0) == R::BadRange && map(t.limit(), 0x1000) == R::BadRange && map(t.limit() - 0x1000, 0x2000) == R::BadRange);
  CHECK(map(t.limit() - 0x1000, 0x1000) == R::Done && t.is_mapped(t.limit() - 1) && !t.is_mapped(t.limit()) && t.unmap(t.limit() - 0x1000, 0x1000));
  // around large pages: 3 pages before one, two of them, 5 pages after
  const uint64_t a = 8 * kMiB - 0x3000, bytes = 0x3000 + 4 * kMiB + 0x5000;
  CHECK(map(a, bytes) == R::Done);
  CHECK(!t.is_mapped(a - 1) && !t.is_mapped(a + bytes));
  for (uint64_t o = 0; o < bytes; o += kPage) CHECK(t.is_mapped(a + o));
  CHECK(map(a, bytes) == R::Done);                                             // (again: nothing changes)
  CHECK(t.unmap(8 * kMiB, 0x1000) == !large && t.is_mapped(8 * kMiB) == large);   // a large page is not cut
  CHECK(t.unmap(a, bytes));
  for (uint64_t o = 0; o < bytes; o += kPage) CHECK(!t.is_mapped(a + o));
  CHECK(t.is_mapped(0x1000) && t.unmap(0, 64 * kMiB) && !t.is_mapped(0x1000) && t.unmap(0x40000000, 0x1000));
  t.shutdown(m.allocator);
}

struct Collected final : IDmaRemappingVisitor {
  std::vector<std::array<uint64_t, 4>> reserved, settings, aliases;
  void reserved_memory(uint16_t s, uint64_t b, uint64_t n) override { reserved.push_back({s, b, n, 0}); }
  void device_settings(uint16_t s, uint16_t f, uint16_t l, uint8_t v) override { settings.push_back({s, f, l, v}); }
  void device_alias(uint16_t s, uint16_t f, uint16_t l, uint16_t a) override { aliases.push_back({s, f, l, a}); }
};

void test_tables() {
  Bytes t(48);
  Bytes e;
  put(e, 1, 4);                                                                        // all, setting 0
  put(e, 0x48, 1); put(e, 0, 2); put(e, 0xD7, 1); put(e, 33, 1); put(e, 0xA0, 2); put(e, 1, 1);   // the I/O APIC asks as 00:14.0
  put(e, 0xF0, 1); put(e, 0xA5, 2); put(e, 0x40, 1); put(e, 0, 16); put(e, 2, 1); put(e, 4, 1); put(e, 0, 4);   // an ACPI device with a 4-byte name
  put(e, 0x43, 1); put(e, 0x200, 2); put(e, 3, 1); put(e, 0, 1); put(e, 0x1F0, 2); put(e, 0, 1);
  put(e, 4, 1); put(e, 0x2FF, 2); put(e, 0, 1);
  put(t, 0x40, 1); put(t, 0x30, 1); put(t, 40 + e.size(), 2); put(t, 2, 2); put(t, 0x40, 2); put(t, 0xFD200000, 8); put(t, 5, 2); put(t, 0, 22);
  t.insert(t.end(), e.begin(), e.end());
  put(t, 0x22, 1); put(t, 8, 1); put(t, 32, 2); put(t, 0, 4); put(t, 5, 2); put(t, 0, 6); put(t, 0x1000, 8); put(t, 0x3000, 8);
  Collected c;
  visit_dma_remapping_tables(view(t), ConstByteView(), c);
  using Row = std::array<uint64_t, 4>;
  CHECK(c.settings.size() == 4 && c.settings[0] == Row{5, 0, 0xFFFF, 0} && c.settings[1] == Row{5, 0xA0, 0xA0, 0xD7} && c.settings[2] == Row{5, 0xA5, 0xA5, 0x40} &&
        c.settings[3] == Row{5, 0x200, 0x2FF, 3});
  CHECK(c.aliases.size() == 1 && c.aliases[0] == Row{5, 0x200, 0x2FF, 0x1F0});
  CHECK(c.reserved.size() == 1 && c.reserved[0] == Row{5, 0x1000, 0x3000, 0});
  DmaRemappingUnit units[2];
  CHECK(find_dma_remapping_units(view(t), ConstByteView(), units) == 1 && units[0].segment == 5 && units[0].flags == 0x30);
  for (size_t n = 0; n <= t.size(); ++n) {
    const Bytes cut(t.begin(), t.begin() + static_cast<long>(n));
    Collected ignored;
    visit_dma_remapping_tables(view(cut), view(cut), ignored);
  }
  for (size_t bit = 0; bit < t.size() * 8; ++bit) {
    Bytes flipped = t;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Collected ignored;
    visit_dma_remapping_tables(view(flipped), view(flipped), ignored);
    for (const Row& r : ignored.reserved) CHECK(r[2] != 0 && r[1] + r[2] > r[1]);
  }
}

// The kernel's SpinLock masks interrupts, which a process may not: step over the one-byte cli and sti, so that the real lock runs here.
void skip_interrupt_masking(int, siginfo_t*, void* context) {
  greg_t& rip = static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP];
  const uint8_t instruction = *reinterpret_cast<const uint8_t*>(rip);
  if (instruction == 0xFA || instruction == 0xFB) ++rip;
  else signal(SIGSEGV, SIG_DFL);   // (a real fault: happens again, and ends the test)
}

}  // namespace

int main() {
  struct sigaction action = {};
  action.sa_sigaction = skip_interrupt_masking;
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &action, nullptr);
  void* low = map_at(0x30000000ull, 32 * kMiB);
  void* high = map_at(0x300000000ull, 32 * kMiB);
  if (!low || !high) {
    printf("cannot map memory at the needed addresses here; skipped\n");
    return 0;
  }
  test_tables();
  for (const auto entries : {IommuPageFormat::Entries::AmdVi, IommuPageFormat::Entries::VtD})
    for (const uint8_t levels : {3, 4})
      for (const bool large : {false, true}) test_page_table(low, high, entries, levels, large);
  test_protection(low, high, Kind::AmdVi, {}, "AMD-Vi");
  test_protection(low, high, Kind::AmdVi, {.queue = false}, "AMD-Vi without \"invalidate all\"");
  test_protection(low, high, Kind::VtD, {}, "VT-d");
  test_protection(low, high, Kind::VtD, {.queue = false, .pass_through = false, .coherent = false, .widths = 2, .large = false}, "VT-d of the first kind");
  test_protection(low, high, Kind::VtD, {.caching = true}, "VT-d in caching mode");
  test_stuck(low, high, Kind::AmdVi);
  test_stuck(low, high, Kind::VtD);
  test_refusals(low, high);
  printf(g_failed ? "DmaProtectionTest: %d FAILED\n" : "DmaProtectionTest: passed\n", g_failed.load());
  return g_failed != 0;
}
