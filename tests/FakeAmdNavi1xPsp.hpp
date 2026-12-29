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

// A PSP (MP0 11) on the Navi 1x register model (tests/FakeAmdNavi1xDevice.hpp), for the board tests that run the whole bring-up of
// AmdNavi1xDevice. Written from FirmwarePspSmu.md 6.2 to 6.4 and 8.12 and the MP0 registers of Navi1x.KernelRegisters.md (bases of 5.1).
// The firmware unit's own model (tests/FakeAmdFwPsp.hpp) sits on that unit's fake GPU; this one sits on the unit's BAR and finds the
// command ring, the command buffers and the fences through `resolve`, which the board maps from a GPU (MC) address to the host bytes behind
// it (VRAM through the frame-buffer BAR, GTT through the GART table).
//
// Behaviour:
//   - C2PMSG_33 reads boot-done (bit 31) unless `boot_done` is false;
//   - the bootloader: C2PMSG_35 reads 0x80000000 when idle; a command write is recorded with the private-buffer address of C2PMSG_36 and
//     the mailbox is ready again; LOAD_SOSDRV makes C2PMSG_81 the sOS version (the sOS runs) unless `sos_never_starts`;
//   - the KM ring (bare metal): C2PMSG_64 = type << 16 with the address in 69/70 and the size in 71 creates it; DESTROY_RINGS stops it;
//     GBR_IH_SET is recorded; MODE1_RST resets the chip: the sOS stops (C2PMSG_81 = 0), the ring is gone, RCC_CONFIG_MEMSIZE reads
//     0xFFFFFFFF for `reset_us` and then the VRAM size again (with `sos_survives_reset` C2PMSG_81 keeps its value); with `mailbox_dead`
//     C2PMSG_64 never reads ready, so the driver never sends a control command;
//   - a write pointer write (C2PMSG_67) runs every new 64-byte frame: the command (id at +8) is recorded, its response written (status
//     `status_for(id)`, session 0x51, TMR size `tmr_size` for LOAD_TOC) and then the fence value at the fence address;
//   - the RLC behind the PSP: an AUTOLOAD_RLC answered with status 0 sets RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE (Navi1x.md 7.6: the RLC
//     has fetched the graphics images) unless `autoload_never_completes`; a mode 1 or function-level reset clears it.
// Assumptions: every command finishes at once; a frame whose addresses do not resolve, or every frame with `drop_fences`, is dropped without a
// fence (the driver times out).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

namespace navi1xtest {

class FakeAmdNavi1xPsp {
 public:
  using Resolve = std::function<ByteView(uint64_t gpu_address, uint64_t bytes)>;
  struct Command {
    uint32_t id;
    std::vector<uint8_t> body;
  };

  FakeAmdNavi1xPsp(FakeAmdNavi1xDevice& dev, uint32_t vram_mib, Resolve resolve) : dev_(dev), vram_mib_(vram_mib), resolve_(std::move(resolve)) {
    namespace mp = hardware::amd_navi1x::reg::mp;
    auto& bar = dev_.bar;
    bar.define(mp::kMp0SmnC2pmsg33).on_read([this](uint64_t) -> uint64_t { return boot_done ? 0x80000000u : 0; });
    bar.poke(mp::kMp0SmnC2pmsg35, 0x80000000u);
    bar.define(mp::kMp0SmnC2pmsg35).on_write([this](uint64_t value) { bootloader(static_cast<uint32_t>(value)); });
    bar.poke(mp::kMp0SmnC2pmsg64, 0x80000000u);
    bar.define(mp::kMp0SmnC2pmsg64)
        .on_read([this](uint64_t value) -> uint64_t { return mailbox_dead ? value & 0x7FFFFFFFu : value; })
        .on_write([this](uint64_t value) { control(static_cast<uint32_t>(value)); });
    bar.define(mp::kMp0SmnC2pmsg67).on_write([this](uint64_t value) { run_frames(static_cast<uint32_t>(value)); });
  }

  // --- behaviour the test sets
  bool boot_done = true;
  uint32_t sos_version = 0x00210017;
  bool sos_never_starts = false;
  bool bootloader_hangs = false;
  uint32_t tmr_size = 0x400000;
  bool mailbox_dead = false;   // C2PMSG_64 never reads ready (bit 31): the sOS takes no control command, mode 1 included
  bool drop_fences = false;    // ring commands run but their fence is never written
  bool sos_survives_reset = false;
  bool autoload_never_completes = false;
  uint64_t reset_us = 520'000;
  std::map<uint32_t, uint32_t> statuses;   // command id -> response status (0 otherwise)
  std::function<void(uint32_t)> on_stage;  // called with each bootloader command before it is answered

  // --- what happened
  std::vector<uint32_t> stages;            // bootloader commands, in order
  std::vector<Command> commands;           // ring commands, in order
  int ring_creates = 0, ring_destroys = 0, mode1_resets = 0;
  bool ring_alive = false;
  uint64_t ring_address = 0;
  uint32_t ring_bytes = 0;

  // A chip a previous owner left running: the sOS answers (C2PMSG_81 non-zero).
  void leave_running() { dev_.bar.poke(hardware::amd_navi1x::reg::mp::kMp0SmnC2pmsg81, sos_version); }
  // What a function-level reset does to the PSP: the sOS is gone, the ring with it, and both mailboxes answer ready again.
  void restart() {
    namespace mp = hardware::amd_navi1x::reg::mp;
    mailbox_dead = false;
    ring_alive = false;
    dev_.bar.poke(hardware::amd_navi1x::reg::gc::kRlcRlcsBootloadStatus, 0);
    dev_.bar.poke(mp::kMp0SmnC2pmsg81, 0);
    dev_.bar.poke(mp::kMp0SmnC2pmsg35, 0x80000000u);
    dev_.bar.poke(mp::kMp0SmnC2pmsg64, 0x80000000u);
  }
  bool sos_running() const { return dev_.bar.peek(hardware::amd_navi1x::reg::mp::kMp0SmnC2pmsg81) != 0; }
  size_t count(uint32_t id) const {
    size_t n = 0;
    for (const Command& c : commands) n += c.id == id;
    return n;
  }

 private:
  static uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
  static void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
  }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(dev_.bar.peek(offset)); }

  void bootloader(uint32_t command) {
    namespace mp = hardware::amd_navi1x::reg::mp;
    stages.push_back(command);
    if (on_stage) on_stage(command);
    if (bootloader_hangs) {
      dev_.bar.poke(mp::kMp0SmnC2pmsg35, command);
      return;
    }
    dev_.bar.poke(mp::kMp0SmnC2pmsg35, 0x80000000u);
    if (command == static_cast<uint32_t>(hardware::amd_fw::PspBootloaderCommand::LoadSosdrv) && !sos_never_starts) {
      dev_.bar.poke(mp::kMp0SmnC2pmsg81, sos_version);
    }
  }

  void control(uint32_t value) {
    namespace mp = hardware::amd_navi1x::reg::mp;
    using hardware::amd_fw::PspControl;
    const uint32_t command = value & 0xFFFF0000u;
    if (command == static_cast<uint32_t>(PspControl::Mode1Rst)) {
      ++mode1_resets;
      ring_alive = false;
      dev_.bar.poke(hardware::amd_navi1x::reg::gc::kRlcRlcsBootloadStatus, 0);
      if (!sos_survives_reset) dev_.bar.poke(mp::kMp0SmnC2pmsg81, 0);
      dev_.bar.poke(mp::kMp0SmnC2pmsg35, 0x80000000u);
      dev_.bar.poke(mp::kMp0SmnC2pmsg64, 0x80000000u);
      dev_.bar.poke(hardware::amd_navi1x::reg::nbio::kRccDev0Epf0RccConfigMemsize, 0xFFFFFFFFu);
      dev_.time.at(reset_us, [this] { dev_.bar.poke(hardware::amd_navi1x::reg::nbio::kRccDev0Epf0RccConfigMemsize, vram_mib_); });
      return;
    }
    if (command == static_cast<uint32_t>(PspControl::DestroyRings)) {
      ring_alive = false;
      ++ring_destroys;
    } else if (command == static_cast<uint32_t>(PspControl::GbrIhSet)) {
      // recorded by the register writes themselves
    } else {
      ring_address = uint64_t{reg(mp::kMp0SmnC2pmsg69)} | (uint64_t{reg(mp::kMp0SmnC2pmsg70)} << 32);
      ring_bytes = reg(mp::kMp0SmnC2pmsg71);
      ring_alive = true;
      ++ring_creates;
      last_wptr_ = 0;
    }
    dev_.bar.poke(mp::kMp0SmnC2pmsg64, 0x80000000u);
  }

  void run_frames(uint32_t wptr) {
    if (!ring_alive || ring_bytes < 64) return;
    const uint32_t ring_dwords = ring_bytes / 4;
    while (last_wptr_ != wptr % ring_dwords) {
      const uint32_t slot = last_wptr_ / 16;
      last_wptr_ = (last_wptr_ + 16) % ring_dwords;
      ByteView frame = resolve_(ring_address + uint64_t{slot} * 64, 64);
      if (frame.size() != 64) return;
      const uint64_t cmd_address = uint64_t{le32(frame.data())} | (uint64_t{le32(frame.data() + 4)} << 32);
      const uint64_t fence_address = uint64_t{le32(frame.data() + 12)} | (uint64_t{le32(frame.data() + 16)} << 32);
      const uint32_t fence = le32(frame.data() + 20);
      ByteView cmd = resolve_(cmd_address, 1024);
      if (cmd.size() != 1024) continue;
      Command c;
      c.id = le32(cmd.data() + 8);
      c.body.assign(cmd.data() + 28, cmd.data() + 864);
      commands.push_back(c);
      uint8_t* response = cmd.data() + 864;
      const auto status = statuses.find(c.id);
      const uint32_t answer = status == statuses.end() ? 0 : status->second;
      put32(response, answer);
      if (c.id == static_cast<uint32_t>(hardware::amd_fw::PspCommand::AutoloadRlc) && answer == 0 && !autoload_never_completes) {
        dev_.bar.poke(hardware::amd_navi1x::reg::gc::kRlcRlcsBootloadStatus,
                      hardware::amd_navi1x::reg::gc::kRlcRlcsBootloadStatus_BootloadComplete.mask());
      }
      put32(response + 4, 0x51);
      put32(response + 8, 0);
      put32(response + 12, 0);
      put32(response + 16, c.id == static_cast<uint32_t>(hardware::amd_fw::PspCommand::LoadToc) ? tmr_size : 0);
      ByteView fence_dword = resolve_(fence_address, 4);
      if (fence_dword.size() == 4 && !drop_fences) put32(fence_dword.data(), fence);
    }
  }

  FakeAmdNavi1xDevice& dev_;
  uint32_t vram_mib_;
  Resolve resolve_;
  uint32_t last_wptr_ = 0;
};

}  // namespace navi1xtest
