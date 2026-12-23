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

// Host tests only: a DMCU (docs/Hardware/AMD/DisplayCore.md 8.3) on a RegisterModel, built from the document alone. It takes a command
// when MASTER_COMM_INTERRUPT is raised, records the command and parameter bytes with the three data registers, and drops the interrupt
// bit `ack_delay_us` later; MCP_INIT_DMCU moves DC_DMCU_SCRATCH from 1 to 2, PSR enable/exit set or clear the PSR state at IRAM 0xF0
// `psr_delay_us` later. The IRAM (1024 bytes) is reachable only with IRAM_HOST_ACCESS_EN set, with the read and write address
// auto-increment bits honoured; an access without host access is counted in `violations`.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdDisplayDmcu {
 public:
  struct Command {
    uint8_t byte0, byte1, byte2;
    uint32_t data1, data2, data3;
  };

  FakeAmdDisplayDmcu(RegisterModel& mmio, hardware::amd_display::AmdDisplayRegisterMap& map, FakeDriverTime& time, uint32_t initial_state)
      : mmio_(mmio), map_(map), time_(time) {
    using R = hardware::amd_display::AmdDisplayReg;
    using Fd = hardware::amd_display::AmdDisplayField;
    mmio_.define(at(R::DcDmcuScratch)).reset_value(initial_state);
    const driver_field interrupt = map_.field(Fd::MasterCommCntlReg_MasterCommInterrupt);
    mmio_.define(at(R::MasterCommCntlReg)).on_write([this, interrupt](uint64_t v) {
      if (interrupt.take(uint32_t(v)) != 0) take_command();
    });
    mmio_.define(at(R::DmcuIramRdCtrl)).on_write([this](uint64_t v) { read_address_ = uint32_t(v) & 0x3FF; });
    mmio_.define(at(R::DmcuIramWrCtrl)).on_write([this](uint64_t v) { write_address_ = uint32_t(v) & 0x3FF; });
    mmio_.define(at(R::DmcuIramWrData)).on_write([this](uint64_t v) {
      if (!access(Fd::DmcuRamAccessCtrl_IramHostAccessEn)) {
        ++violations;
        return;
      }
      iram[write_address_] = uint8_t(v);
      if (access(Fd::DmcuRamAccessCtrl_IramWrAddrAutoInc)) write_address_ = (write_address_ + 1) & 0x3FF;
    });
    mmio_.define(at(R::DmcuIramRdData)).on_read([this](uint64_t) -> uint64_t {
      if (!access(Fd::DmcuRamAccessCtrl_IramHostAccessEn)) {
        ++violations;
        return 0;
      }
      const uint8_t value = iram[read_address_];
      if (access(Fd::DmcuRamAccessCtrl_IramRdAddrAutoInc)) read_address_ = (read_address_ + 1) & 0x3FF;
      return value;
    });
  }

  uint8_t iram[1024] = {};
  std::vector<Command> commands;
  uint32_t violations = 0;
  uint64_t ack_delay_us = 50;
  uint64_t psr_delay_us = 2000;
  uint8_t psr_active_state = 4;
  bool hang = false;          // never acknowledge
  bool init_fails = false;    // MCP_INIT_DMCU leaves the state at 1
  uint32_t busy_commands = 0; // commands taken while the previous one was still pending (a driver that did not wait)

 private:
  using driver_field = hardware::driver::RegisterField;

  uint64_t at(hardware::amd_display::AmdDisplayReg reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map_.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t reg(hardware::amd_display::AmdDisplayReg r, uint32_t instance = 0) const { return uint32_t(mmio_.peek(at(r, instance))); }
  bool access(hardware::amd_display::AmdDisplayField f) const {
    using R = hardware::amd_display::AmdDisplayReg;
    return map_.field(f).take(reg(R::DmcuRamAccessCtrl)) != 0;
  }

  void take_command() {
    using R = hardware::amd_display::AmdDisplayReg;
    if (pending_) ++busy_commands;
    pending_ = true;
    const uint32_t cmd = reg(R::MasterCommCmdReg);
    const Command c{uint8_t(cmd), uint8_t(cmd >> 8), uint8_t(cmd >> 16), reg(R::MasterCommDataReg, 1), reg(R::MasterCommDataReg, 2),
                    reg(R::MasterCommDataReg, 3)};
    commands.push_back(c);
    if (hang) return;
    time_.at(ack_delay_us, [this, c] {
      using R2 = hardware::amd_display::AmdDisplayReg;
      pending_ = false;
      if (c.byte0 == 0x88 && !init_fails) mmio_.poke(at(R2::DcDmcuScratch), 2);
      if (c.byte0 == 0x20) time_.at(psr_delay_us, [this] { iram[0xF0] = psr_active_state; });
      if (c.byte0 == 0x21) time_.at(psr_delay_us, [this] { iram[0xF0] = 0; });
      mmio_.poke_bits(at(R2::MasterCommCntlReg), 0, 1);
    });
  }

  RegisterModel& mmio_;
  hardware::amd_display::AmdDisplayRegisterMap& map_;
  FakeDriverTime& time_;
  uint32_t read_address_ = 0, write_address_ = 0;
  bool pending_ = false;
};

}  // namespace drivertest
