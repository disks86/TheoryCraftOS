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

// Host tests only: a model of a bare-metal PSP (MP0) on the GFX9 register BAR model (FakeAmdGfx9Gpu), written from
// docs/Hardware/AMD/FirmwarePspSmu.md 6.2-6.4, 8.9 and 15.9. Unlike FirmwarePspSmu's own model (tests/FakeAmdFwPsp.hpp, which runs on its
// FakeAmdFwGpu buffers), every memory access goes through the test's GPU-address translator, so the PSP sees exactly what the device
// placed behind its GART:
//   - the bootloader: C2PMSG_35 reads 0x80000000 when idle; a stage command reads the image from the private buffer (C2PMSG_36 << 20) and
//     records its first `stage_bytes`; the sOS stage makes C2PMSG_81 non-zero (the sOS version, also in C2PMSG_58);
//   - the KM ring: C2PMSG_64 = type << 16 with the address in 69 / 70 and the size in 71 creates it (bits 15:0 of the answer:
//     `ring_status`); DESTROY_RINGS stops it; MODE1_RST stops everything, calls `on_mode1`, drops the sOS (C2PMSG_81 = 0) and leaves
//     C2PMSG_33 ready;
//   - a write pointer write to C2PMSG_67 runs every new 64-byte frame: the command buffer is read, recorded, answered at +864 (status 0,
//     a session ID counting from 1, then `respond`), and the fence written last.
// Assumptions of this model: the frames and the command buffer each lie in one GPU-contiguous mapping (the translator checks every page);
// a frame whose memory the translator does not give is counted as a fault and not answered.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "RegisterModel.hpp"

namespace amdgfx9test {

class FakeAmdGfx9Psp {
 public:
  // GPU address and length to host bytes (null: not mapped, or not contiguous).
  using Translator = std::function<uint8_t*(uint64_t gpu_address, uint64_t bytes)>;
  struct Stage {
    uint32_t command;
    uint64_t address;
    std::vector<uint8_t> image;   // the first `stage_bytes` of the private buffer
  };
  struct Command {
    uint32_t id;
    std::vector<uint8_t> body;    // bytes 28 .. 864 of the command buffer
    uint32_t session;             // the session ID the answer carried
  };

  FakeAmdGfx9Psp(drivertest::RegisterModel& bar, const hardware::amd_fw::PspRegisters& regs, Translator translate)
      : bar_(bar), regs_(regs), translate_(std::move(translate)) {
    set(PspReg::C2p35, 0x80000000u);
    set(PspReg::C2p33, 0x80000000u);
    set(PspReg::C2p64, 0x80000000u);
    bar_.define(regs_[PspReg::C2p35]).on_write([this](uint64_t v) { bootloader(static_cast<uint32_t>(v)); });
    bar_.define(regs_[PspReg::C2p64]).on_write([this](uint64_t v) { control(static_cast<uint32_t>(v)); });
    bar_.define(regs_[PspReg::C2p67]).on_write([this](uint64_t v) { run_frames(static_cast<uint32_t>(v)); });
  }

  // --- behaviour the test sets
  uint32_t sos_version = 0x00230017;
  uint32_t stage_bytes = 64;
  uint32_t ring_status = 0;            // bits 15:0 of C2PMSG_64 after a ring create
  bool bootloader_hangs = false;       // C2PMSG_35 never returns to ready
  bool drop_fences = false;            // commands run, the fence is never written
  uint32_t fail_command = 0;           // a command ID answered with `fail_status` (0: none)
  uint32_t fail_status = 0;
  // After the default answer: the test may change any response field (status +0, session +4, address +8/+12, TMR size +16, specific +64)
  // and the command's memory (the shared buffer of a TA through `translate`).
  std::function<void(const Command&, uint8_t* response)> respond;
  std::function<void()> on_mode1;      // the rest of the GPU's reaction to a mode-1 reset (the configuration space, the memory controller)

  // --- what happened (copies, under the model's lock)
  std::vector<Stage> stages() {
    std::lock_guard<std::mutex> guard(mutex_);
    return stages_;
  }
  std::vector<Command> commands() {
    std::lock_guard<std::mutex> guard(mutex_);
    return commands_;
  }
  std::vector<uint32_t> ids() {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const Command& c : commands_) out.push_back(c.id);
    return out;
  }
  uint32_t count(uint32_t id) {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t n = 0;
    for (const Command& c : commands_) n += c.id == id;
    return n;
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    stages_.clear();
    commands_.clear();
  }
  bool ring_alive() {
    std::lock_guard<std::mutex> guard(mutex_);
    return ring_alive_;
  }
  uint32_t ring_creates() {
    std::lock_guard<std::mutex> guard(mutex_);
    return ring_creates_;
  }
  uint32_t ring_destroys() {
    std::lock_guard<std::mutex> guard(mutex_);
    return ring_destroys_;
  }
  uint32_t mode1_resets() {
    std::lock_guard<std::mutex> guard(mutex_);
    return mode1_resets_;
  }
  uint32_t faults() {
    std::lock_guard<std::mutex> guard(mutex_);
    return faults_;
  }
  uint8_t* translate(uint64_t gpu, uint64_t bytes) { return translate_(gpu, bytes); }

 private:
  using PspReg = hardware::amd_fw::PspReg;
  // A register the variant does not have reads 0 and is never written (its offset would be another register's).
  uint32_t reg(PspReg r) { return regs_.has(r) ? static_cast<uint32_t>(bar_.peek(regs_[r])) : 0; }
  void set(PspReg r, uint32_t v) {
    if (regs_.has(r)) bar_.poke(regs_[r], v);
  }
  static uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
  static void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
  }

  void bootloader(uint32_t command) {
    Stage s;
    s.command = command;
    s.address = uint64_t{reg(PspReg::C2p36)} << 20;
    const uint8_t* image = translate_(s.address, stage_bytes);
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (image == nullptr) {
        ++faults_;
      } else {
        s.image.assign(image, image + stage_bytes);
      }
      stages_.push_back(s);
    }
    if (bootloader_hangs) {
      set(PspReg::C2p35, command);
      return;
    }
    set(PspReg::C2p35, 0x80000000u);
    if (command == static_cast<uint32_t>(hardware::amd_fw::PspBootloaderCommand::LoadSosdrv) && image != nullptr) {
      set(PspReg::C2p81, sos_version);
      set(PspReg::C2p58, sos_version);
    }
  }

  void control(uint32_t value) {
    using hardware::amd_fw::PspControl;
    const uint32_t command = value & 0xFFFF0000u;
    if (command == static_cast<uint32_t>(PspControl::Mode1Rst)) {
      {
        std::lock_guard<std::mutex> guard(mutex_);
        ++mode1_resets_;
        ring_alive_ = false;
      }
      set(PspReg::C2p81, 0);   // the sOS is gone with the reset: the next load runs the bootloader again
      set(PspReg::C2p58, 0);
      set(PspReg::C2p64, 0x80000000u);
      set(PspReg::C2p33, 0x80000000u);
      if (on_mode1) on_mode1();
      return;
    }
    if (command == static_cast<uint32_t>(PspControl::DestroyRings)) {
      {
        std::lock_guard<std::mutex> guard(mutex_);
        ring_alive_ = false;
        ++ring_destroys_;
      }
      set(PspReg::C2p64, 0x80000000u);
      return;
    }
    if (command == static_cast<uint32_t>(PspControl::GbrIhSet)) {
      set(PspReg::C2p64, 0x80000000u);
      return;
    }
    {
      std::lock_guard<std::mutex> guard(mutex_);
      ring_address_ = uint64_t{reg(PspReg::C2p69)} | (uint64_t{reg(PspReg::C2p70)} << 32);
      ring_bytes_ = reg(PspReg::C2p71);
      ring_alive_ = ring_status == 0 && reg(PspReg::C2p81) != 0 && (command >> 16) == 2;   // a KM ring, on a running sOS
      ++ring_creates_;
      last_wptr_ = 0;
    }
    set(PspReg::C2p64, 0x80000000u | (ring_status & 0xFFFFu));
  }

  void run_frames(uint32_t wptr) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!ring_alive_ || ring_bytes_ == 0) return;
    const uint32_t ring_dwords = ring_bytes_ / 4;
    while (last_wptr_ != wptr % ring_dwords) {
      const uint32_t slot = last_wptr_ / 16;
      last_wptr_ = (last_wptr_ + 16) % ring_dwords;
      const uint8_t* frame = translate_(ring_address_ + uint64_t{slot} * 64, 64);
      if (frame == nullptr) {
        ++faults_;
        return;
      }
      const uint64_t cmd_address = uint64_t{le32(frame)} | (uint64_t{le32(frame + 4)} << 32);
      const uint64_t fence_address = uint64_t{le32(frame + 12)} | (uint64_t{le32(frame + 16)} << 32);
      const uint32_t fence = le32(frame + 20);
      uint8_t* cmd = translate_(cmd_address, 1024);
      if (cmd == nullptr) {
        ++faults_;
        return;
      }
      Command c;
      c.id = le32(cmd + 8);
      c.body.assign(cmd + 28, cmd + 864);
      c.session = ++next_session_;
      uint8_t* response = cmd + 864;
      for (uint32_t i = 0; i < 96; ++i) response[i] = 0;
      put32(response, c.id == fail_command ? fail_status : 0);
      put32(response + 4, c.session);
      commands_.push_back(c);
      if (respond) respond(c, response);
      if (drop_fences) continue;
      uint8_t* fence_dword = translate_(fence_address, 4);
      if (fence_dword == nullptr) {
        ++faults_;
        continue;
      }
      __atomic_store_n(reinterpret_cast<uint32_t*>(fence_dword), fence, __ATOMIC_RELEASE);
    }
  }

  drivertest::RegisterModel& bar_;
  hardware::amd_fw::PspRegisters regs_;
  Translator translate_;
  std::mutex mutex_;
  std::vector<Stage> stages_;
  std::vector<Command> commands_;
  uint64_t ring_address_ = 0;
  uint32_t ring_bytes_ = 0;
  uint32_t last_wptr_ = 0;
  uint32_t next_session_ = 0;
  bool ring_alive_ = false;
  uint32_t ring_creates_ = 0, ring_destroys_ = 0, mode1_resets_ = 0, faults_ = 0;
};

}  // namespace amdgfx9test
