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

// Host tests only: the PSP of a Navi 4x (MP0 14.0.x) as docs/Hardware/AMD/Navi4x.md 8.2 and FirmwarePspSmu.md 6.2-6.4 describe it, on the
// register model of FakeNavi4xGpu, reading and writing GPU memory through the unit's own GART table (FakeNavi4xGartView):
//   - the bootloader: C2PMSG_35 reads 0x80000000 when ready; a command takes the private buffer at C2PMSG_36 << 20 (the first
//     `stage_bytes` are kept) and is ready again; LOAD_SOSDRV makes C2PMSG_81 and C2PMSG_58 the sOS version;
//   - memory training (FirmwarePspSmu 8.11): DRAM long train 0x100000 / short train 0x200000 take the training data offset at
//     C2PMSG_36 << 20 (video memory, not the GART), are recorded in `trainings`, run `on_training` (the test plays the BIST and writes
//     the training data) and answer 0x80000000 | `training_status`;
//   - the KM ring: C2PMSG_64 = 2 << 16 creates it from 69/70/71 (bits 15:0 of 64 become `ring_status`); 0x30000 destroys it;
//   - commands: a C2PMSG_67 write runs every new 64-byte frame: the 1024-byte command buffer is read, recorded, answered (status
//     `status_for(id)`, the TMR size for LOAD_TOC, firmware address = a made-up TMR address per command) and then the fence is written.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeAmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"

namespace drivertest {

class FakeNavi4xPsp {
 public:
  struct Stage {
    uint32_t command;
    uint64_t address;
    std::vector<uint8_t> image;
  };
  struct Training {
    bool long_train;
    uint64_t offset;
  };
  struct Command {
    uint32_t id;
    std::vector<uint32_t> body;   // the dwords from byte 28 to 864
  };

  FakeNavi4xPsp(FakeNavi4xGpu& gpu, FakeNavi4xGartView& gart, const hardware::amd_fw::PspRegisters& regs)
      : gpu_(gpu), gart_(gart), regs_(regs) {
    using hardware::amd_fw::PspReg;
    RegisterModel& m = gpu_.regs;
    m.poke(regs_[PspReg::C2p35], 0x80000000u);
    m.define(regs_[PspReg::C2p35]).on_write([this](uint64_t v) { bootloader(static_cast<uint32_t>(v)); });
    m.poke(regs_[PspReg::C2p64], 0x80000000u);
    m.define(regs_[PspReg::C2p64]).on_write([this](uint64_t v) { control(static_cast<uint32_t>(v)); });
    m.define(regs_[PspReg::C2p67]).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
  }

  // --- behaviour
  uint32_t sos_version = 0x003A0E20;
  uint32_t stage_bytes = 64;
  uint32_t ring_status = 0;
  uint32_t tmr_size = 0x400000;       // LOAD_TOC's answer
  bool bootloader_hangs = false;
  uint32_t training_status = 0;                      // bits 15:0 of the training answer
  std::function<void(const Training&)> on_training;
  std::function<uint32_t(uint32_t id)> status_for = [](uint32_t) { return 0u; };
  // Called for every command after the generic answer is written: `response` is the 64-dword response area (the command-specific
  // answer from dword 16 on), so a test can play a TA (write its shared buffer through the GART) or answer BOOT_CFG.
  std::function<void(const Command&, uint32_t* response)> on_command;

  // --- what happened
  std::vector<Stage> stages;
  std::vector<Training> trainings;
  std::vector<Command> commands;
  std::vector<std::string> errors;
  uint64_t ring_address = 0;
  uint32_t ring_size = 0;
  int ring_creates = 0, ring_destroys = 0;
  bool ring_alive = false;

  std::vector<uint32_t> ids() const {
    std::vector<uint32_t> out;
    for (const Command& c : commands) out.push_back(c.id);
    return out;
  }
  // The firmware types of the LOAD_IP_FW (6) commands, in order.
  std::vector<uint32_t> loaded_types() const {
    std::vector<uint32_t> out;
    for (const Command& c : commands)
      if (c.id == 6 && c.body.size() > 3) out.push_back(c.body[3]);
    return out;
  }

 private:
  uint32_t reg(hardware::amd_fw::PspReg r) { return static_cast<uint32_t>(gpu_.regs.peek(regs_[r])); }
  void set(hardware::amd_fw::PspReg r, uint32_t v) { gpu_.regs.poke(regs_[r], v); }

  void bootloader(uint32_t command) {
    using hardware::amd_fw::PspReg;
    using hardware::amd_fw::PspBootloaderCommand;
    if (command == static_cast<uint32_t>(PspBootloaderCommand::DramLongTrain) ||
        command == static_cast<uint32_t>(PspBootloaderCommand::DramShortTrain)) {
      const Training t{command == static_cast<uint32_t>(PspBootloaderCommand::DramLongTrain), uint64_t{reg(PspReg::C2p36)} << 20};
      trainings.push_back(t);
      if (on_training) on_training(t);
      set(PspReg::C2p35, 0x80000000u | (training_status & 0xFFFFu));
      return;
    }
    Stage s;
    s.command = command;
    s.address = uint64_t{reg(PspReg::C2p36)} << 20;
    if (uint32_t* p = gart_.map(s.address, stage_bytes, errors)) {
      const uint8_t* bytes = reinterpret_cast<const uint8_t*>(p);
      s.image.assign(bytes, bytes + stage_bytes);
    }
    stages.push_back(s);
    if (bootloader_hangs) {
      set(PspReg::C2p35, command);
      return;
    }
    set(PspReg::C2p35, 0x80000000u);
    if (command == static_cast<uint32_t>(hardware::amd_fw::PspBootloaderCommand::LoadSosdrv)) {
      set(PspReg::C2p81, sos_version);
      if (regs_.has(PspReg::C2p58)) set(PspReg::C2p58, sos_version);
    }
  }

  void control(uint32_t value) {
    using hardware::amd_fw::PspReg;
    if ((value >> 16) == 2) {
      ring_address = uint64_t{reg(PspReg::C2p69)} | (uint64_t{reg(PspReg::C2p70)} << 32);
      ring_size = reg(PspReg::C2p71);
      ++ring_creates;
      ring_alive = ring_status == 0;
      wptr_ = 0;
      set(PspReg::C2p64, 0x80000000u | (ring_status & 0xFFFFu));
      return;
    }
    if (value == 0x30000u) {
      ++ring_destroys;
      ring_alive = false;
    }
    set(PspReg::C2p64, 0x80000000u);
  }

  void run(uint32_t wptr) {
    if (!ring_alive || ring_size == 0) {
      errors.push_back("write pointer without a ring");
      return;
    }
    const uint32_t ring_dwords = ring_size / 4;
    while (wptr_ != wptr % ring_dwords) {
      uint32_t* frame = gart_.map(ring_address + uint64_t{wptr_} * 4, 64, errors);
      wptr_ = (wptr_ + 16) % ring_dwords;
      if (!frame) return;
      const uint64_t cmd = uint64_t{frame[0]} | (uint64_t{frame[1]} << 32);
      const uint64_t fence = uint64_t{frame[3]} | (uint64_t{frame[4]} << 32);
      const uint32_t fence_value = frame[5];
      uint32_t* buffer = gart_.map(cmd, 1024, errors);
      uint32_t* fence_word = gart_.map(fence, 4, errors);
      if (!buffer || !fence_word) return;
      Command c;
      c.id = buffer[2];
      c.body.assign(buffer + 7, buffer + 216);
      commands.push_back(c);
      uint32_t* response = buffer + 864 / 4;
      response[0] = status_for(c.id);
      response[1] = 0x100 + static_cast<uint32_t>(commands.size());     // session
      response[2] = 0x00100000u * static_cast<uint32_t>(commands.size()); // firmware address in the TMR
      response[3] = 0;
      response[4] = c.id == 0x20 ? tmr_size : 0;                         // LOAD_TOC sizes the TMR
      if (on_command) on_command(c, response);
      *fence_word = fence_value;
    }
  }

  FakeNavi4xGpu& gpu_;
  FakeNavi4xGartView& gart_;
  hardware::amd_fw::PspRegisters regs_;
  uint32_t wptr_ = 0;
};

}  // namespace drivertest
