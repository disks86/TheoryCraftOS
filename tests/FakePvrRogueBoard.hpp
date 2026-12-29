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

// Host tests only: a board with one PowerVR Rogue core, as the unit finds it through the driver registry (docs/Hardware/DriverArchitecture.md section
// 7.2): the register bank (a strict RegisterModel: every register the start and stop sequences of section 7 touch is defined, at the width section 5
// gives, with the idle and ready bits a quiet core shows), the firmware model of FakePvrRogueFwProcessor.hpp tied to the start sequence, a firmware
// file for the core built by FakePvrRogueFirmware.hpp, the platform device of the SoC (clocks, reset, power domains, interrupt), a FakeResourceControl
// whose observer cuts the model's power when the `core` clock stops, FakeInterruptLines, a DmaArena and a FakeDriverTime.
//
// The three cores of the supported list (section 1) are available: AXE-1-16M (MIPS, TI AM62: one clock, domain `a`), BXS-4-64 (RISC-V, TI J721S2: one
// clock, domains `a` and `b`) and BXM-4-64 (MIPS, TH1520: three clocks, one unnamed domain, a reset), and a META core (experimental support only).
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakePvrRogueFirmware.hpp"
#include "FakePvrRogueFwProcessor.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"

namespace pvrtest {

enum class BoardCore { Axe, Bxs, Bxm, Meta };

inline uint64_t board_bvnc(BoardCore core) {
  switch (core) {
    case BoardCore::Axe: return (33ull << 48) | (15ull << 32) | (11ull << 16) | 3;
    case BoardCore::Bxs: return (36ull << 48) | (53ull << 32) | (104ull << 16) | 796;
    case BoardCore::Bxm: return (36ull << 48) | (52ull << 32) | (104ull << 16) | 182;
    case BoardCore::Meta: return (22ull << 48) | (68ull << 32) | (54ull << 16) | 30;
  }
  return 0;
}
inline FwProc board_processor(BoardCore core) {
  return core == BoardCore::Bxs ? FwProc::RiscV : core == BoardCore::Meta ? FwProc::Meta : FwProc::Mips;
}
inline std::string bvnc_text(uint64_t bvnc) {
  return std::to_string(bvnc >> 48) + "." + std::to_string((bvnc >> 32) & 0xFFFF) + "." + std::to_string((bvnc >> 16) & 0xFFFF) + "." +
         std::to_string(bvnc & 0xFFFF);
}

// A firmware file for the core: a small image of each kind with the layout section 8 describes (feature bits by the order of section 8).
// `multicore_width` != 0: the core has GPU_MULTICORE_SUPPORT (16) with XPU_MAX_REGBANKS_ADDR_WIDTH (66) = that width.
inline FirmwareFile board_firmware(BoardCore core, uint32_t multicore_width = 0) {
  FirmwareFile file;
  file.bvnc = board_bvnc(core);
  DeviceInfoBlock info;
  // NUM_CLUSTERS (28) 2, PHYS_BUS_WIDTH (36) 40, SLC_SIZE_IN_KILOBYTES (46) 16, SLC_CACHE_LINE_SIZE_BITS (45) 512.
  info.features = {{28, 2}, {36, 40}, {46, 16}, {45, 512}, {21, 1}, {29, 2}, {51, 32}, {52, 32}};   // (+ ISP samples, ISP pipes, tile size)
  switch (core) {
    case BoardCore::Bxs: {
      info.features.push_back({37, 0});   // RISCV_FW_PROCESSOR
      std::vector<uint8_t> boot(32, 0xB0), cached(64, 0xC0), data(16, 0xD0);
      file.processor_image = build_elf({{1, 0xC0000000u, 0x100, boot}, {1, 0x40001000u, 0x40, cached}, {1, 0x50000100u, 0x20, data}});
      file.layout = {{10, 1, 0xC0000000u, 0x2000, 0x2000, 0}, {11, 1, 0x40000000u, 0x8000, 0x3000, 0x2000}, {12, 2, 0x50000000u, 0x4000, 0x2000, 0},
                     {13, 3, 0x80000000u, 0x2000, 0x1000, 0}, {14, 4, 0x80100000u, 0x2000, 0x1000, 0}};
      break;
    }
    case BoardCore::Axe:
    case BoardCore::Bxm: {
      info.features.push_back({27, 0});   // MIPS
      std::vector<uint8_t> code(64, 0x11), boot(32, 0x22), exceptions(32, 0x33), data(16, 0x44);
      file.processor_image = build_elf({{1, 0xC0000000u, 0x200, code}, {1, 0xC0008000u, 0x40, boot}, {1, 0xC0009000u, 0x40, exceptions},
                                        {1, 0xC0010100u, 0x10, data}});
      file.layout = {{4, 1, 0xC0000000u, 0x8000, 0x8000, 0},      {6, 1, 0xC0008000u, 0x1000, 0x1000, 0x8000}, {5, 1, 0xC0009000u, 0x1000, 0x1000, 0x9000},
                     {7, 2, 0xC0010000u, 0x1000, 0x1000, 0},      {8, 2, 0xC0011000u, 0x1000, 0x1000, 0x1000}, {9, 2, 0xC0012000u, 0x1000, 0x1000, 0x2000}};
      break;
    }
    case BoardCore::Meta: {
      info.features.push_back({25, 3});    // META (LTP218)
      info.features.push_back({26, 32});   // META_COREMEM_SIZE
      LdrBuilder ldr;
      ldr.load_mem(0xC0001000u, {1, 2, 3, 4});
      ldr.load_mem(0x10000010u, {5, 6});
      ldr.config({{2, 0x04820000u, 0x11}});
      file.processor_image = ldr.build();
      file.layout = {{0, 1, 0x40000000u, 0x8000, 0x4000, 0}, {1, 2, 0x10000000u, 0x4000, 0x2000, 0}, {2, 3, 0x80000000u, 0x8000, 0x1000, 0},
                     {3, 4, 0x82000000u, 0x8000, 0x1000, 0}};
      break;
    }
  }
  if (multicore_width != 0) {
    info.features.push_back({16, 0});
    info.features.push_back({66, multicore_width});
  }
  file.device_info = info.build(valued_features());
  return file;
}

class PvrRogueBoard {
 public:
  static constexpr uint64_t kRegisterBase = 0x0FD00000;
  static constexpr uint32_t kInterrupt = 86 + 32;
  static constexpr uint64_t kCoreClockHz = 800'000'000;

  // `multicore_cores` != 0: a multicore system of that many cores (MULTICORE_SYSTEM), each core's bank 1 << `multicore_width` apart; core i reports
  // ID i and is primary only for i == 0.
  explicit PvrRogueBoard(BoardCore core = BoardCore::Bxs, uint32_t multicore_cores = 0, uint32_t multicore_width = 16)
      : core(core), regs("pvr", 0x80000, nullptr, true), resources(log), lines(&log), firmware(board_processor(core), regs, arena), sources(*this) {
    define_registers();
    if (multicore_cores != 0) define_multicore(multicore_cores, multicore_width);
    firmware.attach_to_start();
    file = board_firmware(core, multicore_cores != 0 ? multicore_width : 0).build_file();
    name = "powervr/rogue_" + bvnc_text(board_bvnc(core)) + "_v1.fw";
    image = {StringView(name.c_str()), ConstByteView(file.data(), file.size())};
    describe_node();
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice&, const std::string& resource) {
      if (resource == "core" && std::string(call) == "clock_disable") {
        firmware.power_lost();
        regs.reset();
        regs.set_dead(true);
        powered = false;
      }
      if (resource == "core" && std::string(call) == "clock_enable") {
        regs.set_dead(false);
        powered = true;
      }
    };
    regs.set_dead(true);   // (until the core clock runs)
  }

  // The bank's registers (section 5) as a quiet core shows them.
  void define_registers() {
    namespace r = hardware::pvr_rogue::reg;
    for (uint64_t offset : {0x0100, 0x3828, 0x0B50, 0x38C0, 0x1200, 0x30F0, 0x0810, 0x3060, 0x3028, 0x3870, 0x3908, 0x0820, 0x0830, 0x0840, 0x0850, 0x0860})
      regs.define(offset).width(8);
    for (uint64_t offset : {0x0108, 0xA100, 0x3090, 0x0BF8, 0x08C8, 0xF390, 0x1358, 0x1350, 0x1320, 0x1338, 0x0B40, 0x0B48, 0x0B30, 0x0B38, 0x0A10, 0x0A00,
                            0x0A08, 0x0818, 0x0828, 0x0838, 0x0848, 0x0858})
      regs.define(offset).width(4);
    regs.define(0x3800).width(4).reset_value(0);
    regs.define(0x0A18).width(4).reset_value((1u << 24) | (1u << 26));   // META slave port READY | GBLPORT_IDLE
    regs.define(0x03C8).width(4).reset_value(0x7F);                     // SIDEKICK_IDLE
    regs.define(0x3898).width(4).reset_value(0x3FF);                    // SLC_IDLE
    regs.define(0x08F8).width(4).reset_value(0x7);                      // MARS_IDLE
    regs.define(r::kCoreIdPbvnc).width(8).reset_value(board_bvnc(core)).read_only();
    // TIMER: 48 bits counting with the fake time (one tick per microsecond here), bit 31 copied into bit 63; `timer_tear` makes the next read torn.
    regs.define(r::kTimer).width(8).on_read([this](uint64_t) -> uint64_t {
      ++timer_reads;
      const uint64_t value = (timer_base + time.now_us()) & ((1ull << 48) - 1);
      const uint64_t copy = ((value >> 31) & 1) << 63;
      if (timer_tear) {
        timer_tear = false;
        return value | (copy ^ (1ull << 63));
      }
      return value | copy;
    });
  }
  void define_multicore(uint32_t cores, uint32_t width) {
    namespace r = hardware::pvr_rogue::reg;
    regs.define(r::kMulticoreSystem).width(4).reset_value(cores).read_only();
    for (uint32_t i = 0; i < cores; ++i) {
      const uint64_t at = (uint64_t{i} << width) + r::kMulticoreGpu;
      if (at + 4 > regs.length()) break;   // (outside the window: the driver must not read it)
      const uint32_t caps = (i == 0 ? 1u << 3 : 0) | (1u << 4) | ((i % 2 == 0) ? 1u << 5 : 0) | (1u << 6);
      regs.define(at).width(4).reset_value(i | caps).read_only();
    }
  }

  void describe_node() {
    using Kind = hardware::driver::PlatformReferenceKind;
    hardware::driver::PlatformDevice node = drivertest::FakePlatformBus::make("gpu@fd00000", core == BoardCore::Bxm ? "thead,th1520-gpu" : "ti,am62-gpu");
    if (core != BoardCore::Bxm) {
      node.compatible[1].assign(core == BoardCore::Bxs ? "img,img-bxs-4-64" : "img,img-axe-1-16m");
      node.compatible[2].assign("img,img-rogue");
      node.compatible_count = 3;
    }
    drivertest::FakePlatformBus::add_range(node, "", kRegisterBase, 0x80000);
    drivertest::FakePlatformBus::add_interrupt(node, "", kInterrupt);
    drivertest::FakePlatformBus::add_reference(node, Kind::Clock, "core", 7, {1});
    if (core == BoardCore::Bxm) {
      drivertest::FakePlatformBus::add_reference(node, Kind::Clock, "mem", 7, {2});
      drivertest::FakePlatformBus::add_reference(node, Kind::Clock, "sys", 7, {3});
      drivertest::FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 8, {1});
      drivertest::FakePlatformBus::add_reference(node, Kind::Reset, "", 9, {4});
    } else if (core == BoardCore::Bxs) {
      drivertest::FakePlatformBus::add_reference(node, Kind::PowerDomain, "a", 8, {130});
      drivertest::FakePlatformBus::add_reference(node, Kind::PowerDomain, "b", 8, {131});
    } else {
      drivertest::FakePlatformBus::add_reference(node, Kind::PowerDomain, "a", 8, {187});
    }
    bus.add(node);
    resources.set_rate(*bus.device(0), "core", kCoreClockHz);
  }

  const hardware::driver::PlatformDevice& node() const { return *bus.device(0); }

  // The services the host lends, with the register window lent from the model.
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &sources;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.firmware = &firmware_source;
    s.platform = &bus;
    return s;
  }

  // Raises the line as the core would while a firmware interrupt is pending.
  void raise() { (void)lines.raise(kInterrupt); }

  BoardCore core;
  drivertest::EventLog log;
  drivertest::DmaArena arena;
  drivertest::RegisterModel regs;
  drivertest::FakeDriverTime time;
  drivertest::FakeResourceControl resources;
  drivertest::FakeInterruptLines lines;
  drivertest::FakePlatformBus bus;
  FakePvrRogueFwProcessor firmware;
  std::vector<uint8_t> file;
  std::string name;
  hardware::driver::MemoryFirmwareSource::Image image;
  hardware::driver::MemoryFirmwareSource firmware_source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(&image, 1)};
  bool powered = false;
  uint64_t timer_base = 0x7FFF'FFF0;   // close to the bit-31 carry
  bool timer_tear = false;
  uint32_t timer_reads = 0;

 private:
  struct Sources final : public hardware::driver::IRegisterSpaceSource {
    explicit Sources(PvrRogueBoard& board) : board(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      return physical == kRegisterBase && bytes <= board.regs.length() ? &board.regs : nullptr;
    }
    PvrRogueBoard& board;
  } sources;
};

}  // namespace pvrtest
