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

// Host tests only: a board with one Mali Valhall JM GPU for the unit's device and registration tests. The GPU model (FakeMaliValhallJmGpu.hpp)
// behind the register window the node describes, its three interrupt lines (`job`, `mmu`, `gpu`, raised by the model), a FakeResourceControl whose
// observer cuts the model's power while its power domains are off, its core clock is stopped or its reset is held (the registers then read all-ones,
// and the model comes back in its reset state), DmaArena memory, FakeDriverTime, a FakePlatformBus with the node, and the firmware source for the
// TTRX_3485 blob.
//
// Assumptions of this board (readings of docs/Hardware/Arm/MaliValhallJm.md section 4, not measurements): the GPU answers only while every power
// domain of its node is on, its first clock runs and none of its resets is held; the bus clocks and the supply are not modelled beyond being counted.
#pragma once
#include <stdint.h>
#include <atomic>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliValhallJmGpu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"

namespace drivertest {

struct FakeMaliValhallJmBoardOptions {
  FakeMaliValhallJmGpu::Config gpu = FakeMaliValhallJmGpu::Config();
  std::vector<std::string> compatible = {"arm,mali-valhall-jm"};
  std::vector<std::string> domains = {""};           // power-domain names ("" one unnamed domain; empty list: none)
  std::vector<std::string> clocks = {"core", "bus"};  // the first is the core clock
  std::vector<std::string> resets = {""};
  bool supply = true;                                 // a "mali" supply
  bool named_lines = true;                            // interrupt-names; false: three unnamed lines in binding order
  bool lines = true;                                  // false: no interrupts in the node at all
  uint64_t window_bytes = 0x4000;
  std::vector<std::pair<std::string, std::vector<uint8_t>>> properties;
};


class FakeMaliValhallJmBoard {
 public:
  static constexpr uint64_t kBase = 0x13000000;
  static constexpr uint32_t kJobLine = 101, kMmuLine = 102, kGpuLine = 103;

  using Options = FakeMaliValhallJmBoardOptions;

  FakeMaliValhallJmBoard() : FakeMaliValhallJmBoard(Options()) {}
  explicit FakeMaliValhallJmBoard(const Options& options) : resources(log), gpu(options.gpu, nullptr, &arena), options_(options), spaces_(*this) {
    FakePlatformBus::Device node = FakePlatformBus::make("gpu@13000000", options.compatible.empty() ? "" : options.compatible[0].c_str());
    for (size_t i = 1; i < options.compatible.size() && i < hardware::driver::PlatformDevice::kMaxCompatibles; ++i) {
      node.compatible[node.compatible_count++].assign(options.compatible[i].c_str());
    }
    FakePlatformBus::add_range(node, "", kBase, options.window_bytes);
    if (options.lines) {
      FakePlatformBus::add_interrupt(node, options.named_lines ? "job" : "", kJobLine);
      FakePlatformBus::add_interrupt(node, options.named_lines ? "mmu" : "", kMmuLine);
      FakePlatformBus::add_interrupt(node, options.named_lines ? "gpu" : "", kGpuLine);
    }
    using Kind = hardware::driver::PlatformReferenceKind;
    uint32_t phandle = 0x10;
    for (const std::string& d : options.domains) FakePlatformBus::add_reference(node, Kind::PowerDomain, d.c_str(), phandle++, {0});
    for (const std::string& c : options.clocks) FakePlatformBus::add_reference(node, Kind::Clock, c.c_str(), 0x40, {phandle++});
    for (const std::string& r : options.resets) FakePlatformBus::add_reference(node, Kind::Reset, r.c_str(), 0x41, {phandle++});
    if (options.supply) FakePlatformBus::add_reference(node, Kind::Supply, "mali", 0x42);
    index_ = bus.add(node);
    for (const auto& p : options.properties) bus.set_property(index_, p.first, p.second);
    resources.observer = [this](const char* call, const FakeResourceControl::Device& device, const std::string& resource) { changed(call, device, resource); };
    gpu.on_job_interrupt = [this] { lines.raise(kJobLine); };
    gpu.on_mmu_interrupt = [this] { lines.raise(kMmuLine); };
    gpu.on_gpu_interrupt = [this] { lines.raise(kGpuLine); };
    // Clocks held in reset and domains off: dead until the driver switches them on (a node without resources is always on).
    resets_held_ = static_cast<int>(options.resets.size());
    update_power();
  }

  EventLog log;
  DmaArena arena{96ull << 20};
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeResourceControl resources;
  FakePlatformBus bus;
  FakeMaliValhallJmGpu gpu;
  std::atomic<uint32_t> power_cycles{0};   // times the GPU came back from having no power

  const hardware::driver::PlatformDevice& node() const { return *bus.device(index_); }
  bool alive() const { return alive_.load(); }

  // The services a DriverHost is given. `with_resources` false: no platform resource control is lent (every resource left to the firmware).
  hardware::driver::DriverServices services(bool with_resources = true) {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces_;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = with_resources ? &resources : nullptr;
    s.firmware = &firmware_;
    s.platform = &bus;
    return s;
  }
  // A firmware image the source answers for `name`.
  void add_firmware(const std::string& name, std::vector<uint8_t> bytes) { firmware_.images[name] = std::move(bytes); }
  uint32_t firmware_reads() const { return firmware_.reads; }

  // Makes the board's power as if the platform had switched everything on (tests that build the device directly).
  void power_on_by_hand() {
    std::lock_guard<std::mutex> guard(mutex_);
    domains_on_ = static_cast<int>(options_.domains.size());
    core_clock_on_ = 1;
    resets_held_ = 0;
    update_power_locked();
  }

 private:
  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeMaliValhallJmBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      if (physical != kBase || bytes > board_.gpu.registers().length()) return nullptr;
      return &board_.gpu.registers();
    }

   private:
    FakeMaliValhallJmBoard& board_;
  };

  void changed(const char* call_name, const FakeResourceControl::Device& device, const std::string& resource) {
    if (!device.name.equals(StringView("gpu@13000000"))) return;
    const std::string call = call_name;
    std::lock_guard<std::mutex> guard(mutex_);
    const bool core = !options_.clocks.empty() && resource == options_.clocks[0];
    if (call == "power_on") ++domains_on_;
    else if (call == "power_off") --domains_on_;
    else if (call == "clock_enable" && core) ++core_clock_on_;
    else if (call == "clock_disable" && core) --core_clock_on_;
    else if (call == "reset_release") --resets_held_;
    else if (call == "reset_assert") ++resets_held_;
    update_power_locked();
  }
  void update_power() {
    std::lock_guard<std::mutex> guard(mutex_);
    update_power_locked();
  }
  void update_power_locked() {
    const bool domains = options_.domains.empty() || domains_on_ >= static_cast<int>(options_.domains.size());
    const bool clock = options_.clocks.empty() || core_clock_on_ > 0;
    const bool now = domains && clock && resets_held_ <= 0;
    const bool before = alive_.exchange(now);
    if (now && !before) {
      gpu.power_lost();   // back in its reset state
      ++power_cycles;
    }
    gpu.registers().set_dead(!now);
  }

  Options options_;
  uint32_t index_ = 0;
  Spaces spaces_;
  struct Firmware final : hardware::driver::IFirmwareSource {
    std::map<std::string, std::vector<uint8_t>> images;
    uint32_t reads = 0;
    bool read(StringView name, ByteBuffer& out) override {
      ++reads;
      const auto found = images.find(std::string(name.data(), name.size()));
      if (found == images.end() || found->second.empty()) return false;
      out.clear();
      return out.append(ConstByteView(found->second.data(), found->second.size()));
    }
  };
  Firmware firmware_;
  std::mutex mutex_;
  int domains_on_ = 0, core_clock_on_ = 0, resets_held_ = 0;
  std::atomic<bool> alive_{true};
};

}  // namespace drivertest
