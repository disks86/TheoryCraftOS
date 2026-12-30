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

// A running asahi render node for host tests (the same bring-up AgxDeviceTest uses): an AgxGpu started against the RTKit coprocessor
// model and the GPU firmware model, with an AgxDevice attached as its listener. complete_all() is the firmware finishing everything queued
// (each owned slot's stamp to its work queue's last value, then one Flag event); FirmwareThread does that every 200 us on a thread of its
// own, calling a hook first (a test's model of the GPU running the commands) when one is set.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include "DmaArena.hpp"
#include "FakeAgxAsc.hpp"
#include "FakeAgxFirmware.hpp"
#include "FakeAgxPowerTree.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

namespace agxrig {

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

struct Counter final : IAgxCounter {
  uint64_t value = 0;
  uint64_t ticks() const override { return value; }
};

// The process: a few regions at made-up user addresses; anything else faults.
struct LogSink final : IAgxGpuListener {
  int crashes = 0;
  int lines = 0;
  void event(const AgxEventMessage&) override {}
  void log(AgxLogSource, AgxLogLevel, StringView, StringView) override { ++lines; }
  void crashed(ConstByteView) override { ++crashes; }
};

struct Combo {
  Soc soc;
  FirmwareLayout layout;
};
constexpr Combo kCombos[] = {
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V12_3}},
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V13_5}},
    {Soc::T8112, {GpuLayout::G14, FirmwareVersion::V13_5}},
    {Soc::T6022, {GpuLayout::G14X, FirmwareVersion::V13_5}},
};

uint64_t sign_extend44(uint64_t address) { return (address & (uint64_t{1} << 43)) ? address | ~((uint64_t{1} << 44) - 1) : address; }

struct Rig {
  Combo combo;
  DmaArena arena{512ull << 20};
  FakeDriverTime time;
  NullTlb tlb;
  FakeAgxAsc asc;
  RegisterModel sgx{"sgx", reg::kSgxBytes, nullptr, true};
  driver::DmaBuffer handoff, ttbs, pagetables;
  AgxPowerConfig power;
  FakeAgxFirmware firmware;
  Counter counter;
  LogSink logs;
  AgxGpu gpu{arena, time, tlb};
  AgxDevice device{arena, gpu, counter, &logs};
  uint64_t base_device = 0, base_heap = 0;

  explicit Rig(Combo c) : combo(c), firmware(asc, c.layout.version >= FirmwareVersion::V13_0B4, device_control_message_bytes(c.layout)) {
    const ChipConfig& chip = chip_config(c.soc);
    for (uint64_t offset : {reg::kIdVersion, reg::kIdUnk08, reg::kIdCounts1, reg::kIdCounts2, reg::kIdUnk18, reg::kIdClusters}) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG13) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG14X) sgx.define(offset).read_only();
    for (uint64_t offset : {reg::kFaultInfo, reg::kFaultInfoG14X, reg::kFaultAddrG14X}) sgx.define(offset);
    const uint32_t cores = chip.max_num_cores, gps = chip.max_num_gps;
    if (c.layout.gpu == GpuLayout::G14X) {
      sgx.poke(reg::kIdVersion, (6u << 24) | (4u << 16) | (0x11u << 8));
      sgx.poke(reg::kIdCounts1, (uint32_t{chip.num_dies} << 16) | (uint32_t{chip.max_num_clusters} / chip.num_dies << 8) | cores);
      sgx.poke(reg::kIdCounts2, gps << 16);
      uint32_t words[3] = {};
      for (uint32_t bit = 0; bit < uint32_t{chip.max_num_clusters} * cores; ++bit) words[bit / 32] |= 1u << (bit % 32);
      for (uint32_t i = 0; i < 3; ++i) sgx.poke(reg::kCoreMaskG14X[i], words[i]);
    } else {
      const uint32_t generation = c.layout.gpu == GpuLayout::G13 ? 4 : 5;
      sgx.poke(reg::kIdVersion, (generation << 24) | (2u << 16) | (0x11u << 8));
      sgx.poke(reg::kIdClusters, uint32_t{chip.max_num_clusters} << 12);
      sgx.poke(reg::kIdCounts1, cores);
      sgx.poke(reg::kIdCounts2, gps << 16);
      sgx.poke(reg::kCoreMaskG13[0], (1u << cores) - 1);
    }
    if (!handoff.allocate(arena, 0x4000, 0x4000) || !ttbs.allocate(arena, AgxTtbs::kBytes, 0x4000) || !pagetables.allocate(arena, 0x8000, 0x4000)) abort();
    memcpy(handoff.view().data() + 0x8, &AgxHandoff::kMagic, 8);
    Tree tree(options_for(c.soc));
    const char* failure = nullptr;
    if (agx_read_power_config(tree.reader, tree.gpu, chip, &power, &failure) != Status::Ok) abort();
    firmware.translate = [this](uint64_t va, uint64_t bytes) { return translate(va, bytes); };
    firmware.handoff = handoff.view().data();
    asc.resolve = [this](uint64_t iova, uint64_t bytes) { return translate(sign_extend44(iova), bytes); };
    base_device = arena.live_device_allocations();
    base_heap = arena.live_heap_allocations();
  }
  uint8_t* translate(uint64_t va, uint64_t bytes) {
    if (bytes == 0 || !gpu.has_space()) return nullptr;
    const Optional<uint64_t> first = gpu.space().translate(va), last = gpu.space().translate(va + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return driver::dma_pointer(first.value());
  }
  bool start() {
    AgxGpuResources r;
    r.soc = combo.soc;
    r.layout = combo.layout;
    r.asc = &asc;
    r.sgx = &sgx;
    r.handoff = handoff.view();
    r.ttbs = ttbs.view();
    r.ttbs_bus = ttbs.bus();
    r.pagetables = pagetables.view();
    r.pagetables_bus = pagetables.bus();
    r.power = &power;
    r.listener = &device;
    const char* failure = nullptr;
    if (gpu.start(r, &failure) != Status::Ok) {
      printf("start failed at %s\n", failure ? failure : "?");
      return false;
    }
    return device.attach(power) == Status::Ok;
  }
  // The firmware finishes everything queued: each owned slot's stamp reaches its work queue's last value, then one Flag names them.
  void complete_all() {
    AgxEventMessage flag;
    flag.kind = AgxEventKind::Flag;
    for (uint32_t slot = 0; slot < event::kSlots; ++slot) {
      AgxWorkQueue* queue = device.router().queue_of(slot);
      if (!queue || queue->pending() == 0) continue;
      uint8_t* stamp = translate(gpu.event_slots().stamp_address(slot), 4);
      const uint32_t value = queue->last_value();
      if (stamp) __atomic_store_n(reinterpret_cast<uint32_t*>(stamp), value, __ATOMIC_RELEASE);
      flag.masks[slot / 32] |= 1u << (slot % 32);
    }
    device.event(flag);
  }
  uint32_t pending_submissions() {
    AgxFwView g = gpu.init_data().globals();
    return g.load32(fw::initdata::Globals::pending_submissions);
  }
  bool back_to_baseline() const {
    const bool same = arena.live_device_allocations() == base_device && arena.live_heap_allocations() == base_heap;
    if (!same) printf("live: device %llu (base %llu), heap %llu (base %llu)\n", (unsigned long long)arena.live_device_allocations(), (unsigned long long)base_device,
                      (unsigned long long)arena.live_heap_allocations(), (unsigned long long)base_heap);
    return same;
  }
};


// Completes the GPU's work every 200 us while it lives. `before` (when set) runs first, on the firmware thread.
struct FirmwareThread {
  Rig& rig;
  std::function<void()> before;
  std::atomic<bool> stop{false};
  std::thread thread;
  explicit FirmwareThread(Rig& r, std::function<void()> hook = {}) : rig(r), before(std::move(hook)) {
    thread = std::thread([this] {
      while (!stop.load(std::memory_order_acquire)) {
        if (before) before();
        rig.complete_all();
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
    });
  }
  ~FirmwareThread() {
    stop.store(true, std::memory_order_release);
    thread.join();
  }
};

}  // namespace agxrig
