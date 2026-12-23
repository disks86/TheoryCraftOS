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

// Host tests only: a Raspberry Pi 3 (BCM2837) as the registration sees it - a platform bus with the root node, the V3D node, the mailbox node, the
// PM block node (the provider of the V3D reset) and the firmware's power and clock nodes; the V3D block model (FakeVc4V3dBlock), the PM block and
// ASB bridge models and a firmware behind real mailbox registers (FakeVc4V3dPower.hpp); and memory below 1 GiB, because the unit now runs with the
// SoC's real DMA window (bus 0xC0000000 over 0x3f000000 bytes, section 4).
//
// The block is powered while PM_GRAFX has ISFUNC and V3DRSTN set and the firmware's V3D clock (5) runs. The firmware's SET_DOMAIN_STATE(11) does the
// GRAFX sequence itself (section 15: "the firmware performs the sequence above"), so here it sets or clears POWUP, POWOK, ISPOW, MRDONE, ISFUNC and
// V3DRSTN at once. The reset through the PM block clears V3DRSTN and stops the clock, so the block loses its state as on a real reset.
#pragma once
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVc4V3dBlock.hpp"
#include "FakeVc4V3dPower.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// Device memory at a fixed low address (inside the BCM2837's 0x3f000000 bytes of visible RAM), heap memory from aligned_alloc. Failures can be planned
// at any allocation; the live counts show leaks.
class Vc4V3dLowArena final : public allocators::IAllocator {
 public:
  static constexpr uint64_t kBytes = 192ull << 20;

  Vc4V3dLowArena() {
    for (uint64_t hint = 0x10000000; hint + kBytes <= 0x3c000000 && !base_; hint += 0x01000000) {
      void* region = mmap(reinterpret_cast<void*>(hint), kBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
      if (region != MAP_FAILED) base_ = static_cast<uint8_t*>(region);
    }
    if (!base_) abort();
    free_[0] = kBytes;
  }
  ~Vc4V3dLowArena() {
    munmap(base_, kBytes);
    for (auto& [pointer, size] : heap_) free(pointer);
  }
  Vc4V3dLowArena(const Vc4V3dLowArena&) = delete;
  Vc4V3dLowArena& operator=(const Vc4V3dLowArena&) = delete;

  void* allocate(uint64_t size) override { return heap(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return heap(size, alignment); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return device(size, alignment); }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return device(size, alignment); }
  void deallocate(void* pointer) override {
    if (!pointer) return;
    std::lock_guard<std::mutex> guard(mutex_);
    if (auto found = device_.find(static_cast<uint8_t*>(pointer)); found != device_.end()) {
      memset(found->first, 0xa5, found->second);   // (poison: a model reading freed memory sees garbage)
      give_back(static_cast<uint64_t>(found->first - base_), found->second);
      device_.erase(found);
      return;
    }
    auto found = heap_.find(pointer);
    if (found == heap_.end()) abort();   // not from this arena, or freed twice
    free(pointer);
    heap_.erase(found);
  }

  void fail_after(uint32_t allocations) {
    std::lock_guard<std::mutex> guard(mutex_);
    fail_in_ = allocations;
    failing_ = true;
  }
  void clear_failures() {
    std::lock_guard<std::mutex> guard(mutex_);
    failing_ = false;
  }
  uint64_t live_device() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return device_.size();
  }
  uint64_t live_heap() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return heap_.size();
  }
  bool device_range_ok(uint64_t address, uint64_t size) const {
    std::lock_guard<std::mutex> guard(mutex_);
    auto after = device_.upper_bound(reinterpret_cast<uint8_t*>(address));
    if (after == device_.begin()) return false;
    --after;
    const uint64_t start = reinterpret_cast<uint64_t>(after->first);
    return address >= start && size <= after->second && address - start <= after->second - size;
  }

 private:
  bool should_fail() {
    if (!failing_) return false;
    if (fail_in_ == 0) return true;
    --fail_in_;
    return false;
  }
  void* heap(uint64_t size, uint64_t alignment) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (size == 0 || should_fail()) return nullptr;
    if (alignment < 16) alignment = 16;
    void* pointer = aligned_alloc(alignment, (size + alignment - 1) & ~(alignment - 1));
    if (!pointer) return nullptr;
    heap_[pointer] = size;
    return pointer;
  }
  // First fit over the free ranges (offset -> bytes), the aligned start split out of the range that holds it.
  void* device(uint64_t size, uint64_t alignment) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (size == 0 || should_fail()) return nullptr;
    if (alignment < 64) alignment = 64;
    size = (size + 63) & ~uint64_t{63};
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      const uint64_t offset = it->first, bytes = it->second;
      const uint64_t address = reinterpret_cast<uint64_t>(base_) + offset;
      const uint64_t aligned = (address + alignment - 1) & ~(alignment - 1);
      const uint64_t skip = aligned - address;
      if (skip > bytes || bytes - skip < size) continue;
      free_.erase(it);
      if (skip) free_[offset] = skip;
      if (bytes - skip > size) free_[offset + skip + size] = bytes - skip - size;
      uint8_t* pointer = base_ + offset + skip;
      memset(pointer, 0x5a, size);   // (not zeroed: the driver must clear what it hands out)
      device_[pointer] = size;
      return pointer;
    }
    return nullptr;
  }
  void give_back(uint64_t offset, uint64_t bytes) {   // (mutex_ held) inserted and joined with its neighbours
    auto next = free_.lower_bound(offset);
    if (next != free_.end() && offset + bytes == next->first) {
      bytes += next->second;
      next = free_.erase(next);
    }
    if (next != free_.begin()) {
      auto previous = std::prev(next);
      if (previous->first + previous->second == offset) {
        previous->second += bytes;
        return;
      }
    }
    free_[offset] = bytes;
  }

  uint8_t* base_ = nullptr;
  mutable std::mutex mutex_;
  std::map<uint64_t, uint64_t> free_;
  std::map<uint8_t*, uint64_t> device_;
  std::map<void*, uint64_t> heap_;
  uint32_t fail_in_ = 0;
  bool failing_ = false;
};

struct FakeVc4V3dRig : hardware::driver::IRegisterSpaceSource {
  static constexpr uint32_t kLine = 74;
  static constexpr uint64_t kV3d = 0x3fc00000, kPm = 0x3f100000, kAsb = 0x3f00a000, kMailbox = 0x3f00b880;
  static constexpr uint32_t kFirmwarePowerPhandle = 1, kFirmwareClocksPhandle = 2, kPmPhandle = 3;
  static constexpr uint32_t kDomainBits = 0x7f & ~0x08u;   // POWUP, POWOK, ISPOW, MRDONE, ISFUNC, V3DRSTN (MEMREP is a request, not a state)

  std::vector<std::string> log;
  EventLog events;
  Vc4V3dLowArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeVc4V3dBlock block{time, lines, kLine};
  vc4v3dtest::PmModel pm{&log};
  vc4v3dtest::FirmwareModel firmware{&log};
  RegisterModel mailbox{"mbox", 0x40};
  FakeResourceControl resources{events};
  FakePlatformBus bus;
  bool mailbox_answers = true;
  uint64_t bus_offset = 0xc0000000;   // BCM2837: bus 0xC0000000 is RAM 0 (set_soc() changes it)
  bool lend_v3d = true, lend_pm = true, lend_asb = true, lend_mailbox = true;
  uint32_t bad_messages = 0;
  int platform_domain = 0, platform_clock = 0;
  uint32_t v3d_node = 0, pm_node = 0, mailbox_node = 0;

  // `cygnus`: the V3D 2.6 node of a Cygnus (no root SoC, no mailbox, no PM block).
  explicit FakeVc4V3dRig(bool cygnus = false) {
    using Kind = hardware::driver::PlatformReferenceKind;
    using Port = hardware::vc4_display::RegisterMailboxPort;
    block.memory = [this](uint64_t address, uint64_t bytes) { return arena.device_range_ok(address, bytes); };
    bus_offset = cygnus ? 0 : bus_offset;
    block.bus_offset = bus_offset;
    block.set_powered(false);
    if (cygnus) {
      block.regs.define(FakeVc4V3dBlock::kIdent1).reset_value(0x00102436);   // REV 6
      PlatformDevice v3d = FakePlatformBus::make("v3d@180a2000", "brcm,cygnus-v3d");
      FakePlatformBus::add_range(v3d, "", 0x180a2000, 0x1000);
      FakePlatformBus::add_interrupt(v3d, "", kLine);   // (GIC SPI 182 on the machine; the block model raises kLine)
      v3d_node = bus.add(v3d);
    } else {
      bus.add(FakePlatformBus::make("", "brcm,bcm2837"));
      PlatformDevice power = FakePlatformBus::make("power", "raspberrypi,bcm2835-power");
      power.phandle = kFirmwarePowerPhandle;
      bus.add(power);
      PlatformDevice clocks = FakePlatformBus::make("clocks", "raspberrypi,firmware-clocks");
      clocks.phandle = kFirmwareClocksPhandle;
      bus.add(clocks);
      PlatformDevice pm_device = FakePlatformBus::make("watchdog@7e100000", "brcm,bcm2835-pm");
      pm_device.phandle = kPmPhandle;
      FakePlatformBus::add_range(pm_device, "pm", kPm, 0x114);
      FakePlatformBus::add_range(pm_device, "asb", kAsb, 0x24);
      pm_node = bus.add(pm_device);
      PlatformDevice mbox = FakePlatformBus::make("mailbox@7e00b880", "brcm,bcm2835-mbox");
      FakePlatformBus::add_range(mbox, "", kMailbox, 0x40);
      mailbox_node = bus.add(mbox);
      PlatformDevice v3d = FakePlatformBus::make("v3d@7ec00000", "brcm,bcm2835-v3d");
      FakePlatformBus::add_range(v3d, "", kV3d, 0x1000);
      FakePlatformBus::add_interrupt(v3d, "", kLine);
      FakePlatformBus::add_reference(v3d, Kind::PowerDomain, "", kFirmwarePowerPhandle, {10});
      FakePlatformBus::add_reference(v3d, Kind::Clock, "", kFirmwareClocksPhandle, {5});
      FakePlatformBus::add_reference(v3d, Kind::Reset, "", kPmPhandle, {0});
      v3d_node = bus.add(v3d);
    }
    pm.changed = [this] { update_power(); };
    mailbox.define(Port::kReadStatus).reset_value(Port::kEmpty);
    mailbox.define(Port::kWriteStatus).reset_value(0);
    mailbox.define(Port::kRead).on_read([this](uint64_t v) {
      mailbox.poke(Port::kReadStatus, Port::kEmpty);
      return v;
    });
    mailbox.define(Port::kWrite).on_write([this](uint64_t v) {
      if (!mailbox_answers) return;   // a dead firmware: the receive times out
      answer(static_cast<uint32_t>(v));
      mailbox.poke(Port::kRead, v);
      mailbox.poke(Port::kReadStatus, 0);
    });
    // The platform path (a Support unit lends its resource control): its observer powers the block.
    resources.observer = [this](const char* call, const PlatformDevice&, const std::string&) {
      const std::string c = call;
      if (c == "power_on") ++platform_domain;
      if (c == "power_off") --platform_domain;
      if (c == "clock_enable") ++platform_clock;
      if (c == "clock_disable") --platform_clock;
      if (c == "reset_assert") block.reset_pulse();
      block.set_powered(platform_domain > 0 && platform_clock > 0);
    };
  }
  using PlatformDevice = hardware::driver::PlatformDevice;

  // The root node's SoC ("brcm,bcm2835": bus 0x40000000 is RAM 0).
  void set_soc(const char* compatible, uint64_t offset) {
    bus.at(0).compatible[0].assign(compatible);
    bus_offset = offset;
    block.bus_offset = offset;
  }
  // The block in the Cygnus case: nothing switches it, it is on.
  void power_cygnus() { block.set_powered(true); }

  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kV3d || physical == 0x180a2000) return lend_v3d && bytes <= 0x1000 ? &block.regs : nullptr;
    if (physical == kPm) return lend_pm && bytes <= 0x114 ? &pm.pm : nullptr;
    if (physical == kAsb) return lend_asb && bytes <= 0x24 ? &pm.asb : nullptr;
    if (physical == kMailbox) return lend_mailbox && bytes <= 0x40 ? &mailbox : nullptr;
    return nullptr;
  }

  // The services of the machine; with `platform_resources` the platform's resource control is lent (the unit then builds no power of its own).
  hardware::driver::DriverServices services(bool platform_resources = false) {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = this;
    s.time = &time;
    s.interrupts = &lines;
    s.platform = &bus;
    s.resources = platform_resources ? &resources : nullptr;
    return s;
  }

  bool grafx_on() const { return (pm.grafx() & (1u << 5)) != 0; }
  bool v3d_out_of_reset() const { return (pm.grafx() & (1u << 6)) != 0; }

 private:
  void answer(uint32_t value) {
    const uint64_t bus_address = value & ~0xfu;
    if ((value & 0xf) != hardware::kVcMailboxPropertyChannel || bus_address < bus_offset) {
      ++bad_messages;
      return;
    }
    const uint64_t physical = bus_address - bus_offset;
    if (!arena.device_range_ok(physical, 64 * 4)) {   // the firmware reads memory only through the DMA window: the message must be device memory
      ++bad_messages;
      return;
    }
    uint32_t* words = reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(physical));
    ArrayView<uint32_t> model = firmware.words();
    for (uint32_t i = 0; i < 64; ++i) model[i] = words[i];
    const uint32_t before = firmware.domain_state[11];
    (void)firmware.send(hardware::kVcMailboxPropertyChannel, vc4v3dtest::FirmwareModel::kBus);
    uint32_t ignored = 0;
    (void)firmware.receive(hardware::kVcMailboxPropertyChannel, &ignored);
    for (uint32_t i = 0; i < 64; ++i) words[i] = model[i];
    if (firmware.domain_state[11] != before) {
      if (firmware.domain_state[11]) pm.pm.poke_bits(hardware::vc4_v3d::reg::kPmGrafx, kDomainBits);
      else pm.pm.poke_bits(hardware::vc4_v3d::reg::kPmGrafx, 0, kDomainBits);
    }
    update_power();
  }
  void update_power() { block.set_powered(grafx_on() && v3d_out_of_reset() && firmware.clock_on != 0); }
};

}  // namespace drivertest
