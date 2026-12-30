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

// Host tests only: a board with one PowerVR Volcanic core, as the unit finds it through the driver registry (docs/Hardware/DriverArchitecture.md section
// 7.2): the register bank (a strict RegisterModel with every register RGXStart, RGXStop, the interrupt handler and the multicore read touch, at the widths
// of PowerVrRogue.VolcanicRegisters.md, in the copies the core's features select, typed here from the copy table of PowerVrRogue.Volcanic.md section 5),
// the firmware model of FakePvrRogueVolcanicFw.hpp, which boots when RGXStart releases the processor (RISC-V: FWCORE_BOOT written 1; META: SOFT_RESET
// written 0 with META_BOOT MODE_EN) and loses what it held when SOFT_RESET holds it again or the `core` clock stops, a firmware file in the DDK layout of
// section 8 built by FakePvrRogueFirmware.hpp, the platform device (one `core` clock, power domain `a`, one interrupt), a FakeResourceControl, FakeInterruptLines,
// a DmaArena and a FakeDriverTime.
//
// Three cores of the DDK tables: 35.2.1632.34 (RISC-V, HSV 1, ECC RAMs, the watchdog event, multicore), 35.3.408.101 (BXM-8-256: META, HSV 1, two firmware
// threads) and 72.2.408.4039 (RISC-V, HSV 4 with the host-secure bank at 0xF0000, lockstep, page-table parity, ECC RAMs).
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
#include "FakePvrRogueVolcanicFw.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"

namespace pvrtest {

enum class VolcanicCore { RiscvEcc, Meta, Lockstep };

struct VolcanicCoreFacts {
  uint64_t bvnc;
  bool riscv;
  uint32_t threads;
  bool parity;
  uint32_t window;   // register window the core needs (section 4)
  uint32_t ctx, cbase, remap, dm, range, datax, datat, ctrl0, ctrl1;   // register copies (section 5)
  uint32_t all_spu;
};

inline VolcanicCoreFacts volcanic_core_facts(VolcanicCore core) {
  switch (core) {
    case VolcanicCore::RiscvEcc:
      return {(35ull << 48) | (2ull << 32) | (1632ull << 16) | 34, true, 1, false, 0x10000,
              0xE140, 0xE148, 0x7020, 0x93C0, 0xE350, 0x3000, 0x3040, 0x3080, 0x30C0, 0x3};
    case VolcanicCore::Meta:
      return {(35ull << 48) | (3ull << 32) | (408ull << 16) | 101, false, 2, false, 0x10000,
              0xE140, 0xE148, 0x7020, 0x93C0, 0xE350, 0x3000, 0x3040, 0x3080, 0x30C0, 0x1};
    case VolcanicCore::Lockstep:
      return {(72ull << 48) | (2ull << 32) | (408ull << 16) | 4039, true, 1, true, 0x100000,
              0xF0000, 0xF0008, 0xF4000, 0xF93C0, 0xE350, 0xF3000, 0xF3040, 0xF3080, 0xF30C0, 0x1};
  }
  return {};
}

inline std::string volcanic_bvnc_text(uint64_t bvnc) {
  return std::to_string(bvnc >> 48) + "." + std::to_string((bvnc >> 32) & 0xFFFF) + "." + std::to_string((bvnc >> 16) & 0xFFFF) + "." +
         std::to_string(bvnc & 0xFFFF);
}

// A firmware file in the DDK layout (Volcanic section 8): RISC-V with an ELF image over the uncached code, the private data and the read-only data and the
// two core-memory objects; META with an LDR stream (code, private data, a CONFIG write) and a core-memory code object.
inline FirmwareFile volcanic_firmware(VolcanicCore core) {
  const VolcanicCoreFacts facts = volcanic_core_facts(core);
  FirmwareFile f;
  f.bvnc = facts.bvnc;
  f.flags = 1u << 4;   // RGX (the DDK default build)
  f.major = 26;
  f.minor = 1;
  f.build = 0;
  f.device_info = std::vector<uint8_t>(40, 0);
  if (facts.riscv) {
    std::vector<uint8_t> code(0x80, 0x5A), ro(0x20, 0xC3);
    f.processor_image = build_elf({{1, 0x30000100, 0x80, code}, {1, 0xC0000020, 0x40, ro}, {1, 0xA0000040, 0x20, {}}});
    f.layout = {
        {12, 1, 0x30000000, 0x10000, 0x8000, 0},        // RISCV_UNCACHED_CODE
        {13, 1, 0xB0000000, 0x70000, 0x10000, 0x8000},  // RISCV_CACHED_CODE
        {14, 2, 0xA0000000, 0x20000, 0x4000, 0},        // RISCV_PRIVATE_DATA
        {15, 3, 0xC0000000, 0x10000, 0x2000, 0},        // RISCV_PRIVATE_RODATA
        {16, 4, 0x80000000, 0x10000, 0x1000, 0},        // RISCV_COREMEM_CODE
        {17, 5, 0x80100000, 0x10000, 0x800, 0},         // RISCV_COREMEM_DATA
    };
  } else {
    LdrBuilder ldr;
    ldr.load_mem(0x00000400, std::vector<uint8_t>(32, 0x77));
    ldr.load_mem(0x02000010, {1, 2, 3, 4});
    ldr.config({{2, 0x04830100, 0x11}});
    f.processor_image = ldr.build();
    f.layout = {
        {0, 1, 0x00000000, 0x80000, 0x10000, 0},   // META_CODE
        {1, 2, 0x02000000, 0x30000, 0x8000, 0},    // META_PRIVATE_DATA
        {2, 3, 0x03000000, 0x20000, 0x1000, 0},    // META_PRIVATE_RODATA
        {3, 4, 0x80000000, 0x10000, 0x2000, 0},    // META_COREMEM_CODE
    };
  }
  return f;
}

class PvrRogueVolcanicBoard {
 public:
  static constexpr uint64_t kRegisterBase = 0x4E000000;
  static constexpr uint32_t kInterrupt = 101 + 32;
  static constexpr uint64_t kCoreClockHz = 800'000'000;
  // Offsets typed from PowerVrRogue.VolcanicRegisters.md and PowerVrRogue.Volcanic.md.
  static constexpr uint64_t kCoreId = 0x0020, kSoftReset = 0x0100, kMmuPtParityClear = 0x0110, kMmuPtParityEnable = 0x0118, kMmuPtParityStatus = 0x0120;
  static constexpr uint64_t kEventEnable = 0x0128, kFaultFwStatus = 0x0170, kFaultFwClear = 0x0178, kFpLs = 0x01A0;
  static constexpr uint64_t kMercer = 0x0630, kTexas = 0x0640, kSwift = 0x0650, kBg0 = 0x0B30, kBg1 = 0x0B38, kInt0 = 0x0B40, kInt1 = 0x0B48;
  static constexpr uint64_t kGarten = 0x0B50, kMetaBoot = 0x0BF8, kRamStatus = 0x1148, kRamKick = 0x1158, kEventReduce = 0x2428;
  static constexpr uint64_t kMulticore = 0x24E8, kMulticoreDomain = 0x24F8;
  static constexpr uint64_t kResetVector = 0x70B0, kNmiVector = 0x70B8, kFwcoreBoot = 0x70C0, kJonesIdle = 0x8328, kSysBusSecure = 0xA100;
  static constexpr uint64_t kSlcStatus1 = 0xE210, kSlcStatus2 = 0xE218, kSlcIdle = 0xE230, kAceCtrl = 0xE320, kClk0 = 0x0000, kClk1 = 0x0080, kClk2 = 0x0090;

  explicit PvrRogueVolcanicBoard(VolcanicCore core = VolcanicCore::RiscvEcc)
      : core(core), facts(volcanic_core_facts(core)), regs("volcanic", facts.window, nullptr, true), resources(log), lines(&log),
        firmware(facts.riscv, facts.threads, facts.parity, regs, arena), sources(*this) {
    firmware.all_spu = facts.all_spu;
    firmware.bindless = false;
    firmware.fw_bvnc = facts.bvnc;
    define_registers();
    file = volcanic_firmware(core).build_file();
    name = "rgx.fw." + volcanic_bvnc_text(facts.bvnc);
    image = {StringView(name.c_str()), ConstByteView(file.data(), file.size())};
    describe_node();
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice&, const std::string& resource) {
      if (resource == "core" && std::string(call) == "clock_disable") {
        firmware.power_lost();
        regs.reset();
        regs.set_dead(true);
        powered = false;
        ++power_cuts;
      }
      if (resource == "core" && std::string(call) == "clock_enable") {
        regs.set_dead(false);
        powered = true;
      }
    };
    regs.set_dead(true);   // (until the core clock runs)
  }

  void define_registers() {
    for (uint64_t r : {kSoftReset, kMmuPtParityClear, kMmuPtParityEnable, kMmuPtParityStatus, kMercer, kSlcStatus1, kClk0, kClk1}) regs.define(r).width(8);
    for (uint64_t r : {kEventEnable, kFpLs, kTexas, kBg0, kBg1, kInt0, kInt1, kGarten, kMetaBoot, kRamKick, kEventReduce, kResetVector, kNmiVector,
                       kSysBusSecure, kAceCtrl, kClk2})
      regs.define(r).width(4);
    regs.define(kCoreId).width(8).reset_value(facts.bvnc).read_only();
    regs.define(kSwift).width(8);   // (every core here is an Albiorix core: the 64-bit SWIFT_SOFT_RESET)
    regs.define(kSlcStatus2).width(8).reset_value(uint64_t{slc_size_kib} << 48);
    regs.define(kRamStatus).width(4).reset_value(0x3FF);
    regs.define(kJonesIdle).width(4).reset_value(0xFFEFF);
    regs.define(kSlcIdle).width(4).reset_value(0x1FFFFF);
    regs.define(kMulticoreDomain).width(4).on_read([this](uint64_t) { return uint64_t{domain_count}; });
    regs.define(kMulticore).width(4).on_read([this](uint64_t) { return uint64_t{multicore_word}; });
    regs.define(kFaultFwStatus).width(4).on_read([this](uint64_t) { return uint64_t{fault_fw}; });
    regs.define(kFaultFwClear).width(4).on_write([this](uint64_t v) { fault_fw &= ~static_cast<uint32_t>(v); });
    for (uint64_t i = 0; i < 16; ++i) regs.define(facts.remap + 8 * i).width(8);
    for (uint64_t i = 0; i < 4; ++i) regs.define(facts.range + 8 * i).width(8);
    for (uint64_t r : {facts.ctx, facts.cbase, facts.dm, facts.datax, facts.datat, facts.ctrl0}) regs.define(r).width(4);
    regs.define(facts.ctrl1).width(4).reset_value((1u << 24) | (1u << 26));   // META slave port READY | GBLPORT_IDLE
    // The processor is released by RGXStart and held again by any non-zero SOFT_RESET.
    regs.define(kSoftReset).on_write([this](uint64_t v) {
      if (v != 0) {
        firmware.power_lost();
        return;
      }
      if (!facts.riscv && (regs.peek(kMetaBoot) & 1) != 0) release();
    });
    regs.define(kFwcoreBoot).width(4).on_write([this](uint64_t v) {
      if (facts.riscv && v == 1) release();
      if (facts.riscv && v == 0) firmware.power_lost();
    });
  }

  void describe_node() {
    using Kind = hardware::driver::PlatformReferenceKind;
    hardware::driver::PlatformDevice node = drivertest::FakePlatformBus::make("gpu@4e000000", "img,img-rogue");
    drivertest::FakePlatformBus::add_range(node, "", kRegisterBase, facts.window);
    drivertest::FakePlatformBus::add_interrupt(node, "", kInterrupt);
    drivertest::FakePlatformBus::add_reference(node, Kind::Clock, "core", 7, {1});
    drivertest::FakePlatformBus::add_reference(node, Kind::PowerDomain, "a", 8, {187});
    bus.add(node);
    resources.set_rate(*bus.device(0), "core", kCoreClockHz);
  }

  const hardware::driver::PlatformDevice& node() const { return *bus.device(0); }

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

  // Raises the line as the core would while a firmware interrupt or a safety event is pending.
  void raise() { (void)lines.raise(kInterrupt); }

  VolcanicCore core;
  VolcanicCoreFacts facts;
  drivertest::EventLog log;
  drivertest::DmaArena arena;
  drivertest::RegisterModel regs;
  drivertest::FakeDriverTime time;
  drivertest::FakeResourceControl resources;
  drivertest::FakeInterruptLines lines;
  drivertest::FakePlatformBus bus;
  FakePvrRogueVolcanicFw firmware;
  std::vector<uint8_t> file;
  std::string name;
  hardware::driver::MemoryFirmwareSource::Image image;
  hardware::driver::MemoryFirmwareSource firmware_source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(&image, 1)};
  bool powered = false;
  uint32_t power_cuts = 0;
  bool never_boot = false;          // the released processor never sets bFirmwareStarted
  uint32_t boot_after_us = 3000;    // how long the firmware takes to boot
  uint32_t releases = 0;            // times RGXStart released the processor
  uint32_t domain_count = 2;        // MULTICORE_DOMAIN GPU_COUNT
  uint32_t multicore_word = 0;      // MULTICORE: ID 0, every core's primary field 0
  uint32_t slc_size_kib = 512;      // SLC_STATUS2 SLC_SIZE_IN_KB
  uint32_t fault_fw = 0;            // FAULT_FW_STATUS

 private:
  void release() {
    ++releases;
    if (never_boot) return;
    // The catalogue the firmware walks is the one RGXStart wrote (MMU_CBASE_MAPPING holds it >> 12).
    firmware.set_catalogue((regs.peek(facts.cbase) & 0x0FFFFFFFull) << 12);
    time.at(boot_after_us, [this] { (void)firmware.boot(); });
  }

  struct Sources final : public hardware::driver::IRegisterSpaceSource {
    explicit Sources(PvrRogueVolcanicBoard& board) : board(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      return physical == kRegisterBase && bytes <= board.regs.length() ? &board.regs : nullptr;
    }
    PvrRogueVolcanicBoard& board;
  } sources;
};

}  // namespace pvrtest
