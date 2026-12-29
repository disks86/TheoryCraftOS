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

// The whole board for the bring-up tests of docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1, 7.2 and 15.8: the register model of
// FakeAmdEvergreenGpu, the engine models of FakeAmdEvergreenEngines.hpp, a "VRAM" window the CPU and the engines both see, made-up
// firmware files of the right sizes, the platform (ATOM BIOS, bus mastering), the PCI function, an interrupt controller, and the GART
// as the memory controller walks it.
//
// Assumptions of this board:
// - VRAM is CONFIG_MEMSIZE (1 GiB; 512 MiB in bytes on Palm/Sumo/Sumo2), 256 MiB of it CPU-visible; only the driver's window at the end
//   of the visible part has memory behind it. An IGP's firmware put VRAM at 0x0F000000 (MC_VM_FB_LOCATION).
// - The memory controller translates a GTT address through VM context 0 as 9.3 describes, from the registers the driver wrote
//   (VM_CONTEXT0_CNTL enable bit, PAGE_TABLE_START/END/BASE_ADDR) and the 64-bit entries in VRAM: an entry needs its valid and system
//   bits; its bits 39:12 are the bus address, which in a host test is the host address of DmaArena memory. An access through an
//   invalid entry, outside the range, or across a page, is not mapped (the engine models count it as a bad address).
// - The Evergreen TLB flush handshake answers "done" (RESPONSE_TYPE 1) unless `flush_response` is changed.
// - ATOM ASIC_Init "posts" the card: it sets CONFIG_MEMSIZE.
#pragma once
#include <stdint.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenEngines.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenUvd.hpp"
#include "FakeAmdEvergreenVce.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDevice.hpp"

namespace drivertest {

// ComputeMemoryEnginePLL as a test answers it: divider = clock / 1000 + 1 (clocks in 10 kHz), or a failure.
class FakeAmdEvergreenEnginePll final : public hardware::amd_evergreen::IAmdEvergreenEnginePll {
 public:
  bool fail = false;
  std::vector<uint32_t> clocks;   // every request
  bool engine_post_divider(uint32_t clock_10khz, uint32_t* divider) override {
    clocks.push_back(clock_10khz);
    if (fail) return false;
    *divider = clock_10khz / 1000 + 1;
    return true;
  }
};

class FakeAmdEvergreenPlatform final : public hardware::amd_evergreen::IAmdEvergreenPlatform {
 public:
  explicit FakeAmdEvergreenPlatform(RegisterModel& mmio, uint32_t memsize) : mmio_(mmio), memsize_(memsize) {}
  bool has_bios = true;
  bool asic_init_ok = true;
  bool bus_master_ok = true;
  bool bus_master = false;
  uint32_t asic_inits = 0;
  uint32_t bus_master_changes = 0;
  bool has_atom_bios() override { return has_bios; }
  bool asic_init() override {
    ++asic_inits;
    if (!asic_init_ok) return false;
    mmio_.poke(0x5428, memsize_);
    return true;
  }
  hardware::amd_evergreen::ClockInfo clock_info() override { return {2700, 72500, 100000}; }
  bool has_engine_pll = true;
  FakeAmdEvergreenEnginePll pll;
  hardware::amd_evergreen::IAmdEvergreenEnginePll* engine_pll() override { return has_engine_pll ? &pll : nullptr; }
  // 7.1 step 8: no BIOS image or runner unless a test sets them (the clocks then stay as posted).
  std::vector<uint8_t> bios;
  hardware::amd_radeon::IAmdRadeonAtomRunner* runner = nullptr;
  ConstByteView bios_image() override { return ConstByteView(bios.data(), bios.size()); }
  hardware::amd_radeon::IAmdRadeonAtomRunner* atom_runner() override { return runner; }
  bool set_bus_master(bool on) override {
    if (on && !bus_master_ok) return false;
    bus_master = on;
    ++bus_master_changes;
    return true;
  }

 private:
  RegisterModel& mmio_;
  uint32_t memsize_;
};

class FakeAmdEvergreenPciFunction final : public hardware::amd_evergreen::IAmdEvergreenPciFunction {
 public:
  uint32_t bus_master_clears = 0, config_resets = 0;
  bool clear_bus_master() override {
    ++bus_master_clears;
    return true;
  }
  bool config_reset() override {
    ++config_resets;
    return true;
  }
};

struct FakeAmdEvergreenBoard {
  static constexpr uint64_t kVisibleBytes = 256ull << 20;
  static constexpr uint64_t kWindowBytes = 4ull << 20;
  static constexpr uint64_t kWindowOffset = kVisibleBytes - kWindowBytes;
  static constexpr uint64_t kIgpVramBase = 0x0F000000;
  static constexpr uint32_t kLine = 42;

  // `window_bytes`: how much VRAM at the end of the visible part has memory behind it.
  explicit FakeAmdEvergreenBoard(const hardware::amd_evergreen::AmdEvergreenChip& chip, uint64_t window_bytes = kWindowBytes)
      : window_size(window_bytes),
        window_offset(kVisibleBytes - window_bytes),
        gpu(chip),
        files(chip),
        arena(96ull << 20),
        window(window_bytes / 4, 0x5A5A5A5Au),
        platform(gpu.mmio, memsize_of(chip)),
        cp(gpu.mmio, memory),
        dma0(gpu.mmio, memory, 0),
        dma1(gpu.mmio, memory, 1),
        uvd(gpu.mmio, memory),
        vce(gpu.mmio, memory) {
    gpu.mmio.poke(0x5428, memsize_of(chip));
    if (chip.igp()) gpu.mmio.poke(0x2024, ((kIgpVramBase >> 24) & 0xFFFF) | ((((kIgpVramBase + vram_bytes(chip) - 1) >> 24) & 0xFFFF) << 16));
    vram_start = chip.igp() ? kIgpVramBase : 0;
    memory.map(vram_start + window_offset, window.data(), window_size);
    memory.fallback = [this](uint64_t address, uint64_t bytes) { return translate(address, bytes); };
    gpu.mmio.define(0x1470).on_write([this](uint64_t v) { gpu.mmio.poke(0x1470, (v & 0xF) | (uint64_t{flush_response} << 4)); });
    cp.on_interrupt = [this] { pump(); };
    dma0.on_trap = [this] { pump(); };
    dma1.on_trap = [this] { pump(); };
    uvd.on_trap = [this] { pump(); };
    vce.on_trap = [this] { pump(); };
    source_storage = files.source();
  }

  static uint64_t vram_bytes(const hardware::amd_evergreen::AmdEvergreenChip& chip) {
    return chip.fusion() ? (512ull << 20) : (1024ull << 20);
  }
  static uint32_t memsize_of(const hardware::amd_evergreen::AmdEvergreenChip& chip) {
    return chip.fusion() ? static_cast<uint32_t>(512u << 20) : 1024u;   // bytes on Palm/Sumo/Sumo2, MiB elsewhere (9.1)
  }

  hardware::amd_evergreen::AmdEvergreenDeviceSetup setup() {
    hardware::amd_evergreen::AmdEvergreenDeviceSetup s;
    s.mmio = &gpu.mmio;
    s.time = &gpu.time;
    s.allocator = &arena;
    s.firmware = &source_storage;
    s.platform = &platform;
    s.pci = &pci;
    s.pcie = nullptr;
    s.interrupts = &lines;
    s.interrupt_line = kLine;
    s.interrupt_line_valid = true;
    s.vram_window = ByteView(reinterpret_cast<uint8_t*>(window.data()), window_size);
    s.vram_window_offset = window_offset;
    s.visible_vram_bytes = kVisibleBytes;
    s.link.gen2_disabled = true;
    s.link.aspm_disabled = true;
    s.gtt_mib = 64;
    s.vm_gib = 1;
    return s;
  }

  // After the firmware files were changed.
  void reload_firmware() { source_storage = files.source(); }

  // The thread half, as the device's interrupt would run it (the engines "interrupt" when a fence lands).
  void pump() {
    if (hardware::amd_evergreen::AmdEvergreenDevice* d = device.load()) d->poll();
  }

  // 9.3 as the MC does it.
  uint8_t* translate(uint64_t address, uint64_t bytes) {
    if ((gpu.mmio.peek(0x1410) & 1) == 0) return nullptr;
    const uint64_t start = gpu.mmio.peek(0x155C) << 12, end = (gpu.mmio.peek(0x157C) << 12) | 0xFFF, base = gpu.mmio.peek(0x153C) << 12;
    if (address < start || address > end || (address & 0xFFF) + bytes > 4096) return nullptr;
    const uint64_t entry_address = base + ((address - start) >> 12) * 8;
    if (entry_address < vram_start + window_offset || entry_address + 8 > vram_start + window_offset + window_size) return nullptr;
    const uint64_t i = (entry_address - vram_start - window_offset) / 4;
    const uint64_t entry = uint64_t{window[i]} | (uint64_t{window[i + 1]} << 32);
    if ((entry & 3) != 3) return nullptr;
    ++translations;
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(entry & 0x000000FFFFFFF000ull)) + (address & 0xFFF);
  }

  uint64_t window_size;
  uint64_t window_offset;
  FakeAmdEvergreenGpu gpu;
  FakeAmdEvergreenFirmwareFiles files;
  hardware::driver::MemoryFirmwareSource source_storage{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
  DmaArena arena;
  std::vector<uint32_t> window;
  uint64_t vram_start = 0;
  FakeAmdEvergreenPlatform platform;
  FakeAmdEvergreenPciFunction pci;
  FakeInterruptLines lines;
  FakeAmdEvergreenMemory memory;
  FakeAmdEvergreenCp cp;
  FakeAmdEvergreenDma dma0;
  FakeAmdEvergreenDma dma1;
  FakeAmdEvergreenUvd uvd;
  FakeAmdEvergreenVce vce;
  uint32_t flush_response = 1;
  std::atomic<uint64_t> translations{0};
  std::atomic<hardware::amd_evergreen::AmdEvergreenDevice*> device{nullptr};
};

}  // namespace drivertest
