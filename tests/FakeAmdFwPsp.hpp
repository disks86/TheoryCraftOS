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

// A model of the PSP (MP0) as docs/Hardware/AMD/FirmwarePspSmu.md sections 6.2 to 6.4 describe it, on the registers of a FakeAmdFwGpu:
//   - the bootloader: C2PMSG_35 reads 0x80000000 when idle; a command write takes the image from the private buffer (C2PMSG_36 << 20),
//     records it, and is ready again; the sOS stage makes C2PMSG_81 non-zero and puts the sOS version in C2PMSG_58;
//   - the KM ring: C2PMSG_64 = type << 16 with the address in 69/70 and the size in 71 creates it; 0x30000 destroys it; GBR_IH_SET records
//     the (id, value) pair; under SR-IOV the 101/102/103 forms;
//   - command submission: a write pointer write (C2PMSG_67, or 102 + CONSUME_CMD) runs every new frame: it reads the command buffer, records
//     the command, writes the response (status and fields the test set) and then the fence;
//   - the services of 8.12: MODE1_RST on C2PMSG_64, the USB-C PD load and version commands on C2PMSG_35, the SPI ROM commands on
//     C2PMSG_115 with the C2PMSG_73 doorbell.
// Assumptions of this model: a refused bootloader command (`refuse_command`) leaves C2PMSG_35 at 0x00000001 (not ready, a non-zero status)
// until the test restores it; the USB-C PD and SPI commands finish at once.
#pragma once
#include <functional>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"

namespace amd_fw_test {

class FakeAmdFwPsp {
 public:
  struct Stage {
    uint32_t command;
    std::vector<uint8_t> image;   // the first `image_bytes` of the private buffer (the test says how many it expects)
    uint64_t address;
  };
  struct Command {
    uint32_t id;
    std::vector<uint8_t> body;    // bytes 28 .. 864 of the command buffer
    uint32_t frame_slot;
  };

  FakeAmdFwPsp(FakeAmdFwGpu& gpu, const PspRegisters& regs, bool sriov) : gpu_(gpu), regs_(regs), sriov_(sriov) {
    RegisterModel& m = gpu_.mmio;
    if (regs_.has(PspReg::C2p35)) {
      m.poke(regs_[PspReg::C2p35], 0x80000000u);
      m.define(regs_[PspReg::C2p35]).on_write([this](uint64_t value) { bootloader(static_cast<uint32_t>(value)); });
    }
    if (regs_.has(PspReg::C2p33)) m.poke(regs_[PspReg::C2p33], 0x80000000u);
    if (!sriov_ && regs_.has(PspReg::C2p64)) {
      m.poke(regs_[PspReg::C2p64], 0x80000000u);
      m.define(regs_[PspReg::C2p64]).on_write([this](uint64_t value) { control(static_cast<uint32_t>(value)); });
      m.define(regs_[PspReg::C2p67]).on_write([this](uint64_t value) { run_frames(static_cast<uint32_t>(value)); });
    }
    if (regs_.has(PspReg::C2p73) && regs_.has(PspReg::C2p115)) {
      m.poke(regs_[PspReg::C2p115], 0x80000000u);
      m.define(regs_[PspReg::C2p73]).on_write([this](uint64_t) { spi(); });
    }
    if (sriov_ && regs_.has(PspReg::C2p101)) {
      m.poke(regs_[PspReg::C2p101], 0x80000000u);
      m.define(regs_[PspReg::C2p101]).on_write([this](uint64_t value) { vf_control(static_cast<uint32_t>(value)); });
    }
  }

  // --- behaviour the test sets
  uint32_t sos_version = 0x00230017;
  uint32_t image_bytes = 0;           // bytes of the private buffer kept per stage
  uint32_t response_status = 0;
  uint32_t response_tmr_size = 0;
  uint64_t response_fw_address = 0;
  uint32_t ring_status = 0;           // bits 15:0 of C2PMSG_64 after a ring create
  bool bootloader_hangs = false;      // C2PMSG_35 never returns to ready after a command
  bool sos_never_starts = false;
  bool drop_fences = false;           // commands run but the fence is never written
  uint32_t response_specific0 = 0;    // the command-specific response dword at +64
  // Called after the default response is written: the test may change any response field of this command (status at +0, session +4,
  // firmware address +8/+12, TMR size +16, command-specific from +64). `response` points at the 96-byte response.
  std::function<void(const Command&, uint8_t* response)> respond;
  uint32_t refuse_command = 0;        // a bootloader command that is refused `refusals` times
  int refusals = 0;
  uint32_t pd_status = 0;             // bits 15:0 after a USB-C PD load
  uint32_t pd_version = 0;
  uint32_t spi_status = 0;            // bits 15:0 after an SPI command
  bool spi_hangs = false;

  // --- what happened
  std::vector<Stage> stages;
  std::vector<Command> commands;
  std::vector<std::pair<uint32_t, uint32_t>> ih_sets;
  uint64_t ring_address = 0;
  uint32_t ring_size = 0;
  uint32_t ring_type = 0;
  bool ring_alive = false;
  int ring_creates = 0, ring_destroys = 0;
  int mode1_resets = 0;
  std::vector<std::pair<uint32_t, uint32_t>> spi_commands;   // (command, C2PMSG_116 at the time)

 private:
  uint32_t reg(PspReg r) { return static_cast<uint32_t>(gpu_.mmio.peek(regs_[r])); }
  void set(PspReg r, uint32_t v) { gpu_.mmio.poke(regs_[r], v); }

  void bootloader(uint32_t command) {
    Stage s;
    s.command = command;
    s.address = uint64_t{reg(PspReg::C2p36)} << 20;
    ByteView image = gpu_.buffer_at(s.address, image_bytes);
    s.image.assign(image.data(), image.data() + image.size());
    stages.push_back(s);
    if (command == 0x4800000u) {   // USB-C PD load
      set(PspReg::C2p35, 0x80000000u | (pd_status & 0xFFFFu));
      return;
    }
    if (command == 0x2000000u) {   // USB-C PD version
      set(PspReg::C2p36, pd_version);
      set(PspReg::C2p35, 0x80000000u);
      return;
    }
    if (command == refuse_command && refusals > 0) {
      --refusals;
      set(PspReg::C2p35, 0x00000001u);
      return;
    }
    if (bootloader_hangs) {
      set(PspReg::C2p35, command);
      return;
    }
    set(PspReg::C2p35, 0x80000000u);
    if (command == static_cast<uint32_t>(PspBootloaderCommand::LoadSosdrv) && !sos_never_starts) {
      set(PspReg::C2p81, sos_version);
      if (regs_.has(PspReg::C2p58)) set(PspReg::C2p58, sos_version);
    }
  }

  void control(uint32_t value) {
    const uint32_t command = value & 0xFFFF0000u;
    if (command == static_cast<uint32_t>(PspControl::GbrIhSet)) {
      ih_sets.emplace_back(reg(PspReg::C2p69), reg(PspReg::C2p70));
      set(PspReg::C2p64, 0x80000000u);
      return;
    }
    if (command == static_cast<uint32_t>(PspControl::Mode1Rst)) {
      ++mode1_resets;
      ring_alive = false;
      set(PspReg::C2p64, 0x80000000u);
      return;
    }
    if (command == static_cast<uint32_t>(PspControl::DestroyRings)) {
      ring_alive = false;
      ++ring_destroys;
      set(PspReg::C2p64, 0x80000000u);
      return;
    }
    // A ring create: type << 16.
    ring_type = command >> 16;
    ring_address = uint64_t{reg(PspReg::C2p69)} | (uint64_t{reg(PspReg::C2p70)} << 32);
    ring_size = reg(PspReg::C2p71);
    ring_alive = ring_status == 0;
    ++ring_creates;
    last_wptr_ = 0;
    set(PspReg::C2p64, 0x80000000u | ring_status);
  }

  void vf_control(uint32_t value) {
    if (value == static_cast<uint32_t>(PspControl::ConsumeCmd)) {
      set(PspReg::C2p101, 0x80000000u);
      run_frames(reg(PspReg::C2p102));
      return;
    }
    if (value == static_cast<uint32_t>(PspControl::DestroyGpcomRing)) {
      ring_alive = false;
      ++ring_destroys;
    } else if (value == static_cast<uint32_t>(PspControl::GbrIhSet)) {
      // The id and value follow this write: they are read when the driver polls, so record on the next read is not possible here; the
      // test reads them from the register writes instead.
    } else {
      ring_type = value >> 16;
      ring_address = uint64_t{reg(PspReg::C2p102)} | (uint64_t{reg(PspReg::C2p103)} << 32);
      ring_alive = true;
      ++ring_creates;
      last_wptr_ = 0;
    }
    set(PspReg::C2p101, 0x80000000u);
  }

  static uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
  static void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
  }

  void run_frames(uint32_t wptr) {
    if (!ring_alive) return;
    const uint32_t ring_dwords = 0x1000 / 4;
    while (last_wptr_ != wptr) {
      const uint32_t slot = last_wptr_ / 16;
      last_wptr_ = (last_wptr_ + 16) % ring_dwords;
      ByteView frame = gpu_.buffer_at(ring_address + uint64_t{slot} * 64, 64);
      if (frame.empty()) return;
      const uint64_t cmd_address = uint64_t{le32(frame.data())} | (uint64_t{le32(frame.data() + 4)} << 32);
      const uint64_t fence_address = uint64_t{le32(frame.data() + 12)} | (uint64_t{le32(frame.data() + 16)} << 32);
      const uint32_t fence = le32(frame.data() + 20);
      ByteView cmd = gpu_.buffer_at(cmd_address, 1024);
      if (cmd.empty()) return;
      Command c;
      c.id = le32(cmd.data() + 8);
      c.body.assign(cmd.data() + 28, cmd.data() + 864);
      c.frame_slot = slot;
      commands.push_back(c);
      uint8_t* response = cmd.data() + 864;
      put32(response, response_status);
      put32(response + 4, 0x51);
      put32(response + 8, static_cast<uint32_t>(response_fw_address));
      put32(response + 12, static_cast<uint32_t>(response_fw_address >> 32));
      put32(response + 16, response_tmr_size);
      put32(response + 64, response_specific0);
      if (respond) respond(c, response);
      if (drop_fences) continue;
      ByteView fence_dword = gpu_.buffer_at(fence_address, 4);
      if (!fence_dword.empty()) put32(fence_dword.data(), fence);
    }
  }

  void spi() {
    const uint32_t command = reg(PspReg::C2p115) >> 16;
    spi_commands.emplace_back(command, reg(PspReg::C2p116));
    if (spi_hangs) return;
    set(PspReg::C2p115, 0x80000000u | (command << 16) | (spi_status & 0xFFFFu));
  }

  FakeAmdFwGpu& gpu_;
  PspRegisters regs_;
  bool sriov_;
  uint32_t last_wptr_ = 0;
};

}  // namespace amd_fw_test
