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

// Host tests only: the display of the Fermi board (FakeNvFermiGpu.hpp), written from docs/Hardware/Nvidia/NVC0Fermi.md section 12 and
// DisplayEvo.md 6.3, 6.5, 7.2, 7.3, 7.5 and 9.4, not from the driver:
//  - BAR0 as one register space: the display's range 0x610000 - 0x6fffff is DisplayEvo's engine model (FakeNvEvoDisplay: the VBIOS
//    hand-over, channel control, PUT/GET with the push buffer decode, of EVO1 on the GT215-style chips and EVO2 on GF117/GF119), everything
//    else the board's BAR0 (registers, PRAMIN and PROM windows);
//  - the core channel: SET_NOTIFIER_CONTROL names the notifier, GET_CAPABILITIES fills DONE into it 50 us later, UPDATE with NOTIFY writes
//    the notifier 300 us later (and on EVO2 copies the assembly state to the armed state);
//  - PMC 0x000100 (14.1): bit 26 while the display has an interrupt pending (EVO2 0x610088 non-zero, EVO1 0x610020 / 0x610024 non-zero),
//    bit 21 while a GPIO edge is pending and enabled (0x00e054 & 0x00e050; 0x00e054 write-one-to-clear);
//  - the head the VBIOS lit, when asked: head 0 on SOR 1 with TMDS A at 24 bpp and the 1080p60 raster (148.5 MHz), in the armed state;
//  - the masks of section 12: EVO2 0x612004 (heads 0-1, DAC 0, SORs 0-2) and the head count 0x022448; EVO1 the capability source 0x614004
//    (DAC 0, SORs 0-2) that the engine init copies to 0x610184.
//
// Assumptions of this model:
//  - the engine consumes a push buffer at once (FakeNvEvoDisplay A4) and its notifier writes land in the sync buffer, found through the
//    CPU view the driver holds (the instance memory is the board's VRAM, which the CPU sees through the instance BAR);
//  - the display's interrupt status words are write-one-to-clear and nothing else raises PMC bit 26;
//  - the core channel's push buffer address (EVO1 0x610204, EVO2 0x610494 + control index * 0x10) is written before its first PUT.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvFermiVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"

namespace nvfermitest {

class FakeFermiDisplay final : public hardware::driver::IRegisterSpace {
  FakeFermiBar0& board_;
  drivertest::FakeDriverTime& time_;

 public:
  static constexpr uint64_t kStart = 0x610000, kEnd = 0x700000;
  static constexpr uint32_t kGpioEnable = 0x00e050, kGpioStatus = 0x00e054;

  // `push_words` gives the CPU view of the core push buffer once the driver has one (the display engine's push_words()); `sync_words`
  // the sync buffer's.
  FakeFermiDisplay(FakeFermiBar0& board, drivertest::FakeDriverTime& time, uint16_t chipset)
      : board_(board), time_(time), evo(*hardware::nv_evo::nv_evo_identify_chipset(chipset)), engine(evo) {
    evo2 = evo.family == hardware::nv_evo::NvEvoFamily::Evo2;
    drivertest::RegisterModel& r = board_.regs;
    if (evo2) {
      engine.bar.poke(0x612004, 0x3u | 0x1u << 4 | 0x7u << 8);
      r.poke(0x022448, 2);
    } else {
      engine.bar.poke(0x614004, 0x1u << 20 | 0x7u << 24);
    }
    for (uint32_t i = 0; i < 4; ++i) {
      engine.bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);   // SOR power apply
      engine.bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);   // DAC power apply
    }
    r.define(kGpioStatus).write_one_to_clear();
    r.define(0x000100).on_read([this, &r](uint64_t v) {
      uint64_t out = v & ~uint64_t{(1u << 26) | (1u << 21)};
      if (display_pending()) out |= 1u << 26;
      if ((r.peek(kGpioStatus) & r.peek(kGpioEnable)) != 0) out |= 1u << 21;
      return out;
    });
    hardware::nv_evo::NvEvoChannelId core;
    (void)hardware::nv_evo::nv_evo_channel(evo, hardware::nv_evo::NvEvoChannelKind::Core, 0, core);
    ctrl_reg = (evo2 ? 0x610490u : 0x610200u) + core.ctrl * 0x10u;
    core_ctrl = core.ctrl;
    user = hardware::nv_evo::nv_evo_user_area(evo, core).offset;
    engine.bar.define(ctrl_reg + 4).on_write([this](uint64_t v) {
      push_word = static_cast<uint32_t>(v);
      if (push_words) {
        const ArrayView<uint32_t> ring = push_words();
        engine.attach_ring(user, ArrayView<const uint32_t>(ring.data(), ring.size()));
      }
    });
    engine.on_method = [this](uint32_t area, uint32_t method, uint32_t data) { core_method(area, method, data); };
  }

  // The head the VBIOS lit (see the file comment).
  void light() {
    constexpr uint32_t kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u, kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u;
    if (evo2) {
      both(0x220, 0x0101u);
      both(0x404, 5u << 6);
      both(0x414, kTotal);
      both(0x418, kSyncEnd);
      both(0x41c, kBlankEnd);
      both(0x420, kBlankStart);
      both(0x450, 148500000);
    } else {
      engine.bar.poke(0x610794 + 1 * 8 + 4, 0x1u | 0x1u << 8 | 0x5u << 16);
      engine.bar.poke(0x610aec + 0x00, kBlankEnd);
      engine.bar.poke(0x610aec + 0x08, kBlankStart);
      engine.bar.poke(0x610aec + 0x10, kTotal);
      engine.bar.poke(0x610aec + 0x18, kSyncEnd);
      engine.bar.poke(0x610ad4, 148500);
    }
  }
  bool display_pending() {
    if (evo2) return engine.bar.peek(0x610088) != 0;
    return (engine.bar.peek(0x610020) | engine.bar.peek(0x610024)) != 0;
  }
  bool channel_running() { return (engine.bar.peek(ctrl_reg) & 3u) == 3u; }

  // IRegisterSpace: the display's range to the engine model, the rest to the board.
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    return offset >= kStart && offset < kEnd ? engine.bar.read(offset, bytes) : board_.read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset >= kStart && offset < kEnd) {
      engine.bar.write(offset, bytes, value);
    } else {
      board_.write(offset, bytes, value);
    }
  }
  uint64_t length() const override { return board_.length(); }

  hardware::nv_evo::NvEvoChip evo;
  drivertest::FakeNvEvoDisplay engine;
  bool evo2 = false;
  bool answer_caps = true;
  std::function<ArrayView<uint32_t>()> push_words;
  std::function<ArrayView<uint32_t>()> sync_words;
  uint32_t ctrl_reg = 0, core_ctrl = 0, user = 0, push_word = 0, caps_requests = 0, updates = 0;

 private:
  void both(uint32_t m, uint32_t v) {
    engine.bar.poke(0x640000 + m, v);
    engine.bar.poke(0x660000 + m, v);
    assembly_[m] = v;
  }
  void core_method(uint32_t area, uint32_t method, uint32_t data) {
    if (area != user || !sync_words) return;
    if (method == 0x84) {
      notify_ = (data >> 31) != 0;
      offset_ = data & 0xffcu;
    } else if (method == 0x8c) {
      ++caps_requests;
      if (notify_ && answer_caps) {
        const uint32_t at = offset_ / 4 + hardware::nv_evo::nv_evo_caps_done_word(evo);
        time_.at(50, [this, at] { set_sync(at, sync_word(at) | 1u); });
      }
    } else if (method == 0x80) {
      ++updates;
      if (evo2) {
        for (const auto& kv : assembly_) engine.bar.poke(0x640000 + kv.first, kv.second);
      }
      if (notify_) {
        const uint32_t at = offset_ / 4;
        time_.at(300, [this, at] { set_sync(at, 1u); });
      }
    } else if (evo2) {
      assembly_[method] = data;
      engine.bar.poke(0x660000 + method, data);
    }
  }

  // A notifier write that lands after the driver gave the sync buffer back goes nowhere.
  uint32_t sync_word(uint32_t at) {
    const ArrayView<uint32_t> w = sync_words();
    return at < w.size() ? w[at] : 0;
  }
  void set_sync(uint32_t at, uint32_t value) {
    const ArrayView<uint32_t> w = sync_words();
    if (at < w.size()) w[at] = value;
  }

  std::map<uint32_t, uint32_t> assembly_;
  bool notify_ = false;
  uint32_t offset_ = 0;
};

}  // namespace nvfermitest
