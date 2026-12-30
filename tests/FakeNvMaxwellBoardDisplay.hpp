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

// The display engine of a Maxwell / Pascal board (FakeNvMaxwellBoard), so that the device's display stage (MaxwellPascal.md 7 step 7,
// 12) can be seen to come up inside the device. BAR0 0x610000..0x6fffff (PDISP, its channel control, the user areas and the
// armed / assembly state, DisplayEvo.md 5) is DisplayEvo's engine model (tests/FakeNvEvoDisplay.hpp, read only) for the board's
// chipset; every other offset is the board's BAR0. The device is given this space as its BAR0.
//
// The display's VRAM is seen by the CPU through BAR1 windows (MaxwellPascal.md 12, the unit's NvMaxwellBar1DisplayMemory): the
// aperture here lends a host buffer per mapped BAR1 range and remembers where each starts; `translate` (the device's BAR1 space, set
// by the test once the device exists) turns a BAR1 offset into the VRAM address the window maps, so that the engine model can find
// the core channel's push buffer and the notifier in those buffers by VRAM address, as the hardware finds them in VRAM.
//
// Assumptions of this model (each a reading of DisplayEvo.md, not of the driver):
//   - the resources: four heads and four SORs (0x612004), 0x022448 = 4 on the board, SOR and DAC power applies (0x61c004 / 0x61a004 +
//     0x800 * i, bit 31) done at once; no head lit by the VBIOS unless light() is called;
//   - the engine reads the core channel's push buffer from the VRAM address in the push word (address >> 8 above the target in bits 3:0: the
//     buffer is 4 KiB aligned, DisplayEvo 6.3;
//     at 0x610494 + 0x10 x ctrl, or 0x611494 + 0x10 x ctrl on GP102..GP108) and its instance memory at INST (0x610010, (address >> 8)
//     | 9, DisplayEvo 7.3);
//   - the notifier: the model takes the notifier context DMA as the sync buffer 64 KiB into the INST block (the layout of DisplayEvo 7.3
//     that the device uses) instead of walking RAMHT for the handle SET_CONTEXT_DMA_NOTIFIER names; GET_CAPABILITIES (0x8c) sets DONE
//     (bit 0 of word 4) of the notifier SET_NOTIFIER_CONTROL (0x84: bit 31 notify, bits 11:2 offset) named, 50 us later; UPDATE (0x80)
//     copies the assembly state to the armed state and, with notify, writes 1 to word 0 300 us later (DisplayEvo 7.5 steps 4-5, 9.4);
//   - `answer_caps` false: GET_CAPABILITIES is never answered.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvMaxwellBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"

namespace nvmtest {

// The CPU's view of BAR1 for the device (INvMaxwellAperture): one word-aligned host buffer per mapped range; refusals on demand.
struct BoardDisplayAperture final : hardware::nv_maxwell::INvMaxwellAperture {
  ByteView map(uint64_t offset, uint64_t bytes) override {
    ++asks;
    if (refuse) return ByteView();
    buffers.push_back(std::make_unique<std::vector<uint32_t>>((bytes + 3) / 4, 0));
    offsets.push_back(offset);
    sizes.push_back(bytes);
    return ByteView(reinterpret_cast<uint8_t*>(buffers.back()->data()), bytes);
  }
  std::vector<std::unique_ptr<std::vector<uint32_t>>> buffers;
  std::vector<uint64_t> offsets, sizes;
  uint32_t asks = 0;
  bool refuse = false;
};

class FakeNvMaxwellBoardDisplay final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint64_t kFirst = 0x610000, kEnd = 0x700000;

  explicit FakeNvMaxwellBoardDisplay(FakeNvMaxwellBoard& board)
      : board_(board), chip(*hardware::nv_evo::nv_evo_identify_chipset(board.chipset)), evo(chip) {
    namespace ev = hardware::nv_evo;
    evo.bar.poke(0x612004, 0xfu | 0xfu << 8);
    board.bar0.poke(0x022448, 4);
    for (uint32_t i = 0; i < 4; ++i) {
      evo.bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);
      evo.bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);
    }
    ev::NvEvoChannelId core;
    if (ev::nv_evo_channel(chip, ev::NvEvoChannelKind::Core, 0, core) != ev::NvEvoStatus::Ok) violations.push_back("no core channel");
    core_ctrl = core.ctrl;
    user = ev::nv_evo_user_area(chip, core).offset;
    push_reg = (chip.gp102_push_registers ? 0x611494u : 0x610494u) + core.ctrl * 0x10;
    evo.bar.define(0x610010).on_write([this](uint64_t v) { inst = (v & ~uint64_t{0xff}) << 8; });
    evo.bar.define(push_reg).on_write([this](uint64_t v) {
      push_word = static_cast<uint32_t>(v);
      const uint64_t push = uint64_t{push_word & ~0xfu} << 8;
      ArrayView<uint32_t> ring = words(push, hardware::nv_evo::kNvEvoPushBytes);
      if (ring.empty()) {
        violations.push_back("the core push buffer is not in a BAR1 window the CPU sees");
        return;
      }
      evo.attach_ring(user, ArrayView<const uint32_t>(ring.data(), ring.size()));
    });
    evo.on_method = [this](uint32_t area, uint32_t method, uint32_t data) {
      if (area != user) return;
      if (method == 0x84) {
        notify = (data >> 31) != 0;
        offset = data & 0xffcu;
      } else if (method == 0x8c) {
        ++caps_requests;
        const uint32_t at = offset;
        if (notify && answer_caps) board_.time.at(50, [this, at] { set_notifier(at / 4 + 4, 1u, true); });
      } else if (method == 0x80) {
        ++updates;
        for (const auto& kv : assembly) evo.bar.poke(0x640000 + kv.first, kv.second);
        const uint32_t at = offset;
        if (notify) board_.time.at(300, [this, at] { set_notifier(at / 4, 1u, false); });
      } else {
        assembly[method] = data;
        evo.bar.poke(0x660000 + method, data);
      }
    };
  }
  // The VBIOS left head 0 lit (DisplayEvo 7.4, the boot state): SOR 0 owned by head 0 driving TMDS A at 24 bpp, 1080p60 (2200 x 1125
  // total, 148.5 MHz), in both the armed (0x640000) and the assembly (0x660000) state.
  void light() {
    const uint32_t state[][2] = {{0x200, 0x0101u},          {0x404, 5u << 6},          {0x414, 1125u << 16 | 2200u},
                                 {0x418, 4u << 16 | 43u},   {0x41c, 40u << 16 | 191u}, {0x420, 1120u << 16 | 2111u},
                                 {0x450, 148500000u}};
    for (const auto& m : state) {
      evo.bar.poke(0x640000 + m[0], m[1]);
      evo.bar.poke(0x660000 + m[0], m[1]);
      assembly[m[0]] = m[1];
    }
  }

  FakeNvMaxwellBoardDisplay(const FakeNvMaxwellBoardDisplay&) = delete;
  FakeNvMaxwellBoardDisplay& operator=(const FakeNvMaxwellBoardDisplay&) = delete;

  static bool routed(uint64_t offset) { return offset >= kFirst && offset < kEnd; }
  uint64_t read(uint64_t offset, uint8_t bytes) override { return routed(offset) ? evo.bar.read(offset, bytes) : board_.bar0.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (routed(offset)) evo.bar.write(offset, bytes, value);
    else board_.bar0.write(offset, bytes, value);
  }
  uint64_t length() const override { return board_.bar0.length(); }

  // The words of VRAM [address, address + bytes) in the CPU view of the window that maps them; empty if no window does.
  ArrayView<uint32_t> words(uint64_t address, uint64_t bytes) {
    if (!translate) return ArrayView<uint32_t>();
    // The newest mapping first: a window given back and carved again is mapped again, with a new buffer.
    for (size_t i = aperture.buffers.size(); i-- > 0;) {
      const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = translate(aperture.offsets[i]);
      if (!t.has_value() || address < t->physical || (address & 3) != 0) continue;
      const uint64_t into = address - t->physical;
      if (into > aperture.sizes[i] || bytes > aperture.sizes[i] - into) continue;
      return ArrayView<uint32_t>(aperture.buffers[i]->data() + into / 4, bytes / 4);
    }
    return ArrayView<uint32_t>();
  }

  FakeNvMaxwellBoard& board_;
  hardware::nv_evo::NvEvoChip chip;
  drivertest::FakeNvEvoDisplay evo;
  BoardDisplayAperture aperture;
  std::function<Optional<hardware::nv_memfifo::NvMemFifoTranslation>(uint64_t)> translate;
  std::map<uint32_t, uint32_t> assembly;
  std::vector<std::string> violations;
  bool notify = false, answer_caps = true;
  uint64_t inst = 0;
  uint32_t offset = 0, caps_requests = 0, updates = 0, user = 0, core_ctrl = 0, push_word = 0, push_reg = 0;

 private:
  // A notifier word in the sync buffer 64 KiB into the INST block (see the assumptions).
  void set_notifier(uint32_t word, uint32_t value, bool or_in) {
    ArrayView<uint32_t> sync = words(inst + 0x10000, 0x1000);
    if (sync.empty() || word >= sync.size()) {
      violations.push_back("the notifier is not in a BAR1 window the CPU sees");
      return;
    }
    sync[word] = or_in ? (sync[word] | value) : value;
  }
};

}  // namespace nvmtest
