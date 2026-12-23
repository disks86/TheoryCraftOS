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

// Host tests only: one Ethos-U board (docs/Hardware/Arm/EthosU.md 1.2, 4): the register model of tests/FakeEthosUNpu.hpp on interrupt line 178, a
// FakeResourceControl whose observer powers the model (registers answer only while the power domain and both clocks `core` and `apb` are on; the
// domain coming on is a hard reset), the DmaArena as memory, FakeDriverTime, the SoC SRAM's CPU window, a cache-maintenance recorder, and the
// devicetree node as a PlatformDevice. The streams are made with the unit's EthosUStreamWriter.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeEthosUNpu.hpp"
#include "FakeEthosUSram.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUStream.hpp"

namespace drivertest {

class EthosUCacheRecorder final : public hardware::ethos_u::IEthosUCacheMaintenance {
 public:
  explicit EthosUCacheRecorder(EventLog& log) : log_(log) {}
  void clean(ConstByteView bytes) override { note("clean", bytes); }
  void invalidate(ConstByteView bytes) override { note("invalidate", bytes); }
  // How often [bus, bus + bytes) was cleaned / invalidated as a whole.
  uint32_t cleaned(uint64_t bus, uint64_t bytes) const { return count("clean", bus, bytes); }
  uint32_t invalidated(uint64_t bus, uint64_t bytes) const { return count("invalidate", bus, bytes); }
  static std::string line(const char* what, uint64_t bus, uint64_t bytes) { return std::string(what) + " " + hex(bus) + " " + hex(bytes); }

 private:
  void note(const char* what, ConstByteView bytes) {
    const std::string text = line(what, hardware::driver::dma_bus_address(bytes.data()), bytes.size());
    {
      std::lock_guard<std::mutex> g(m_);
      lines_.push_back(text);
    }
    log_.add(text);
  }
  uint32_t count(const char* what, uint64_t bus, uint64_t bytes) const {
    const std::string text = line(what, bus, bytes);
    std::lock_guard<std::mutex> g(m_);
    uint32_t n = 0;
    for (const std::string& l : lines_) n += l == text;
    return n;
  }
  EventLog& log_;
  mutable std::mutex m_;
  std::vector<std::string> lines_;
};

class FakeEthosUBoard {
 public:
  using Kind = FakeEthosUNpu::Kind;
  static constexpr uint32_t kLine = 178;          // GIC SPI 178 on the i.MX93 (4)
  static constexpr uint64_t kSramBase = 0x20480000, kSramBytes = 0x18000;   // the i.MX93 mmio-sram (4)

  explicit FakeEthosUBoard(Kind kind = Kind::U65, bool with_domain = true)
      : npu(kind, &log), sram_window(kSramBytes, &log), cache(log), kind_(kind), with_domain_(with_domain) {
    device = FakePlatformBus::make(kind == Kind::U85 ? "npu@1a050000" : "npu@4a900000", kind == Kind::U85 ? "arm,ethos-u85" : "arm,ethos-u65");
    FakePlatformBus::add_range(device, "", kind == Kind::U85 ? 0x1a050000 : 0x4a900000, kind == Kind::U85 ? 0x1400 : 0x1000);
    FakePlatformBus::add_interrupt(device, "", kLine);
    FakePlatformBus::add_reference(device, hardware::driver::PlatformReferenceKind::Clock, "core", 1, {10});
    FakePlatformBus::add_reference(device, hardware::driver::PlatformReferenceKind::Clock, "apb", 1, {11});
    if (with_domain) FakePlatformBus::add_reference(device, hardware::driver::PlatformReferenceKind::PowerDomain, "", 2, {3});
    domain_on_ = !with_domain;
    npu.memory_ok = [this](uint64_t address, uint64_t bytes) { return arena.device_range_ok(address, bytes); };
    npu.raise = [this] { (void)lines.raise(kLine); };
    npu.run_on_start = true;
    npu.set_dead(true);   // nothing on yet
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice&, const std::string& resource) { observe(call, resource); };
  }

  // A device that answers all-ones even with power (it was never there, or lost its bus).
  void set_absent(bool absent) {
    std::lock_guard<std::mutex> g(m_);
    absent_ = absent;
    npu.set_dead(absent_ || !(domain_on_ && core_on_ && apb_on_));
  }
  bool npu_powered() const {
    std::lock_guard<std::mutex> g(m_);
    return domain_on_ && core_on_ && apb_on_;
  }
  uint32_t power_cycles() const {
    std::lock_guard<std::mutex> g(m_);
    return power_cycles_;
  }

  hardware::ethos_u::EthosUDevice::Config config(bool with_resources = true, bool with_sram = false) {
    hardware::ethos_u::EthosUDevice::Config c;
    c.allocator = &arena;
    c.time = &time;
    c.registers = &npu.registers();
    c.resources = with_resources ? &resources : nullptr;
    c.device = &device;
    c.interrupts = &lines;
    c.has_interrupt = true;
    c.interrupt = kLine;
    c.cache = &cache;
    if (with_sram) {
      if (!sram.present() && sram.bind(product(), kSramBase, kSramBytes, &sram_window) != hardware::ethos_u::MemoryError::None) abort();
      c.sram = &sram;
    }
    return c;
  }
  hardware::ethos_u::Product product() const {
    return npu_kind() == Kind::U55 ? hardware::ethos_u::Product::U55 : npu_kind() == Kind::U65 ? hardware::ethos_u::Product::U65 : hardware::ethos_u::Product::U85;
  }

  // A stream as the bytes submit() takes.
  static std::vector<uint8_t> bytes_of(const List<uint32_t>& words) {
    std::vector<uint8_t> out;
    for (uint64_t i = 0; i < words.count(); ++i)
      for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(words[i] >> (8 * b)));
    return out;
  }
  static std::vector<uint8_t> bytes_of(std::initializer_list<uint32_t> words) {
    std::vector<uint8_t> out;
    for (uint32_t w : words)
      for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(w >> (8 * b)));
    return out;
  }
  // NPU_OP_STOP alone (18 item 4).
  static std::vector<uint8_t> stop_stream() { return bytes_of({0xFFFF0000u}); }
  // 18 item 5: DMA0 copies `length` bytes from region `src_region` + src to region `dst_region` + dst, then waits, then stops.
  std::vector<uint8_t> dma_stream(uint32_t src_region, uint64_t src, uint32_t dst_region, uint64_t dst, uint64_t length) {
    using namespace hardware::ethos_u;
    List<uint32_t> words(arena);
    EthosUStreamWriter w(words, product());
    w.set(cmd::kNpuSetDma0SrcRegion, static_cast<uint16_t>(src_region));
    w.address(cmd::kNpuSetDma0Src, src);
    w.set(cmd::kNpuSetDma0DstRegion, static_cast<uint16_t>(dst_region));
    w.address(cmd::kNpuSetDma0Dst, dst);
    if (product() == Product::U85) w.address(cmd::kNpuSetDma0Len, length);
    else w.set1(cmd::kNpuSetDma0Len, 0, static_cast<uint32_t>(length));
    w.op(cmd::kNpuOpDmaStart);
    w.op(cmd::kNpuOpDmaWait, 0);
    w.stop();
    if (w.error() != WriterError::None) abort();
    return bytes_of(words);
  }

  EventLog log;
  FakeDriverTime time{&log};
  DmaArena arena;
  FakeEthosUNpu npu;
  FakeInterruptLines lines{&log};
  FakeResourceControl resources{log};
  FakeEthosUSram sram_window;
  hardware::ethos_u::EthosUSram sram;
  EthosUCacheRecorder cache;
  hardware::driver::PlatformDevice device;

 private:
  Kind npu_kind() const { return kind_; }
  void observe(const char* call, const std::string& resource) {
    const std::string what(call);
    std::lock_guard<std::mutex> g(m_);
    const bool was = domain_on_ && core_on_ && apb_on_;
    if (what == "power_on") {
      domain_on_ = true;
      npu.power_on();   // the domain coming on is a hard reset (7.3 step 1)
    } else if (what == "power_off") {
      domain_on_ = false;
    } else if (what == "clock_enable" || what == "clock_disable") {
      const bool on = what == "clock_enable";
      if (resource == "core") core_on_ = on;
      if (resource == "apb") apb_on_ = on;
    }
    const bool now = domain_on_ && core_on_ && apb_on_;
    if (was && !now) ++power_cycles_;
    if (!with_domain_ && !was && now) npu.power_on();   // without a domain the clocks gate everything (taken as a power-on here)
    npu.set_dead(absent_ || !now);
  }

  mutable std::mutex m_;
  Kind kind_;
  bool with_domain_;
  bool domain_on_ = false, core_on_ = false, apb_on_ = false;
  bool absent_ = false;
  uint32_t power_cycles_ = 0;
};

}  // namespace drivertest
