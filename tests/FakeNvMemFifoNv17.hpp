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

// Host test model of the NV17-NV3x PFIFO DMA pusher (an NV25: chipset 0x25, the first with CALL/RETURN), written from
// docs/Hardware/Nvidia/MemoryAndFifo.md (sections 5.4, 7.2, 9.7, 10.2, 10.3, 10.5, 10.7, 10.10 and 14.2), not from the unit's code. It is a
// second reading of the document, so a test that runs the unit against it checks the unit against the document twice. It is NOT the
// hardware.
//
// What it models: 4 MiB of VRAM; 512 KiB of instance memory seen through the BAR0 window at 0x700000 (and as a ByteView for the driver's
// structures); the PFIFO registers of 5.4 the DMA pusher uses (built on drivertest::RegisterModel, so driver accesses are logged); each
// channel's DMA control area at BAR0 0x800000 + chid x 0x10000 (+0x40 DMA_PUT, +0x44 DMA_GET, +0x48 REFERENCE); the channel switch through
// the 64-byte NV17 RAMFC (10.5); the pushbuffer fetch through the channel's NV04 DMA object (9.7); the NV04 header forms with JUMP, the
// NV17 JUMP_LONG and the NV25 CALL/RETURN (10.3); SET_OBJECT and SET_REFERENCE; the DMA_PUSHER error interrupt with the DMA_STATE codes of
// 14.2.
//
// Assumptions of this model (where the document is silent or ambiguous):
//  1. CACHE1 and the puller are not modelled: a method the pusher decodes is delivered at once. SET_OBJECT (0x0000) records the handle of
//     the subchannel, SET_REFERENCE (0x0050) sets REF_CNT (USERD +0x48), every other method is recorded in methods().
//  2. The pusher runs (with auto_run, the default) after each write that can let it proceed: a DMA_PUT write through USERD, and writes of
//     CACHES, PUSH0, DMA_PUSH, PULL0 or DMA_STATE. It runs while CACHES bit 0, PUSH0 bit 0, DMA_PUSH bit 0 and PULL0 bit 0 are set, the
//     loaded channel's MODE bit (0x002504) is set and DMA_STATE holds no error, until DMA_GET reaches DMA_PUT.
//  3. Channel switch: a DMA_PUT written for a channel with its MODE bit set that is not the loaded one loads it from its RAMFC entry
//     (0x002214 [15:0] << 8, 64 bytes per channel) once the loaded channel is idle (GET == PUT) or none is loaded (PUSH1 = 0x1f); the
//     loaded one is saved into its entry first. PUSH1 then holds the channel with the DMA flag (bit 8), and CACHE1_DMA_PUSH bit 0 is set:
//     7.2's init never sets it and 10.7's stop clears it only for the loaded channel, so the switch is read as what turns it on. The
//     decoder state (DCOUNT) is not saved, which is why the switch waits for GET == PUT.
//  4. The pushbuffer DMA object (RAMFC 0x0c [15:0] << 4 in instance memory) must be a VRAM object (target 0x00003000); the fetch address
//     is (word 2 & 0xfffff000) + (word 0 >> 20) + offset, and an offset past the limit (word 1) is MEM_FAULT (6).
//  5. The CALL return address is kept in CACHE1_DMA_SUBROUTINE (0x00324c) with bit 0 marking a call as active.
//  6. A header with opcode 3-7, a non-zero [17:16] that is not RETURN, or [1:0] = 3 is INVALID_CMD (4); CALL during a call is
//     CALL_SUBR_ACTIVE (1); RETURN without a call is RET_SUBR_INACTIVE (3). The pusher stops with DMA_GET at the offending word.
#pragma once
#include <stdint.h>
#include <string.h>
#include <mutex>
#include <string>
#include <vector>
#include "RegisterModel.hpp"
#include "Utility/ArrayView.hpp"

namespace nvmftest {

class FakeNvMemFifoNv17 final : public drivertest::RegisterModel {
 public:
  static constexpr uint64_t kVramBytes = 4ull << 20;
  static constexpr uint64_t kPraminBytes = 512ull << 10;
  static constexpr uint32_t kChannels = 32;
  static constexpr uint32_t kNoChannel = 0x1f;
  static constexpr uint32_t kRamfcBytes = 64;

  struct Method {
    uint32_t channel, subchannel, method, data;
  };

  FakeNvMemFifoNv17() : RegisterModel("nv25", 0x1000000), vram_(kVramBytes, 0), pramin_(kPraminBytes, 0) {
    define(0x002100).write_one_to_clear();
    poke(0x003204, kNoChannel);
  }

  ByteView vram(uint64_t address, uint64_t bytes) { return ByteView(vram_.data() + address, bytes); }
  ByteView pramin(uint64_t offset, uint64_t bytes) { return ByteView(pramin_.data() + offset, bytes); }
  // The DMA control area of a channel, as the ring sees it.
  static uint64_t userd(uint32_t channel) { return 0x800000 + 0x10000ull * channel; }

  bool auto_run = true;
  void run() {
    std::lock_guard<std::mutex> g(m_);
    push();
  }

  std::vector<Method> methods() const {
    std::lock_guard<std::mutex> g(m_);
    return methods_;
  }
  std::vector<std::string> model_violations() const {
    std::lock_guard<std::mutex> g(m_);
    return violations_;
  }
  uint32_t object(uint32_t subchannel) const {
    std::lock_guard<std::mutex> g(m_);
    return objects_[subchannel & 7];
  }
  uint32_t switches() const {
    std::lock_guard<std::mutex> g(m_);
    return switches_;
  }
  uint64_t words_fetched() const {
    std::lock_guard<std::mutex> g(m_);
    return fetched_;
  }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset >= 0x700000 && offset < 0x700000 + kPraminBytes) {
      std::lock_guard<std::mutex> g(m_);
      uint32_t v = 0;
      if (bytes == 4 && offset + 4 <= 0x700000 + kPraminBytes) memcpy(&v, pramin_.data() + offset - 0x700000, 4);
      return v;
    }
    {
      std::lock_guard<std::mutex> g(m_);
      refresh(offset);
    }
    return RegisterModel::read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset >= 0x700000 && offset < 0x700000 + kPraminBytes) {
      std::lock_guard<std::mutex> g(m_);
      if (bytes == 4 && offset + 4 <= 0x700000 + kPraminBytes) {
        const uint32_t v = static_cast<uint32_t>(value);
        memcpy(pramin_.data() + offset - 0x700000, &v, 4);
      }
      return;
    }
    RegisterModel::write(offset, bytes, value);
    std::lock_guard<std::mutex> g(m_);
    if (written(offset, static_cast<uint32_t>(value)) && auto_run) push();
  }

 private:
  uint32_t loaded() const { return static_cast<uint32_t>(peek(0x003204)) & 0x1f; }
  uint64_t ramfc(uint32_t c) const { return ((peek(0x002214) & 0xffff) << 8) + uint64_t(kRamfcBytes) * c; }
  uint32_t pr32(uint64_t a) const {
    uint32_t v = 0xffffffffu;
    if (a + 4 <= kPraminBytes) memcpy(&v, pramin_.data() + a, 4);
    return v;
  }
  void pw32(uint64_t a, uint32_t v) {
    if (a + 4 <= kPraminBytes) memcpy(pramin_.data() + a, &v, 4);
    else violations_.push_back("RAMFC outside instance memory");
  }

  void refresh(uint64_t offset) {
    if (offset < 0x800000 || offset >= 0x800000 + 0x10000ull * kChannels) return;
    const uint32_t c = static_cast<uint32_t>((offset - 0x800000) >> 16), at = static_cast<uint32_t>(offset & 0xffff);
    if (at != 0x40 && at != 0x44 && at != 0x48) return;
    if (c == loaded()) poke(offset, peek(0x003240 + (at - 0x40)));
    else poke(offset, pr32(ramfc(c) + (at - 0x40)));   // NV10+ RAMFC: 0x00 PUT, 0x04 GET, 0x08 REF_CNT
  }

  bool written(uint64_t offset, uint32_t v) {
    if (offset >= 0x800000 && offset < 0x800000 + 0x10000ull * kChannels) {
      const uint32_t c = static_cast<uint32_t>((offset - 0x800000) >> 16), at = static_cast<uint32_t>(offset & 0xffff);
      if (at != 0x40) {
        if (at == 0x44 || at == 0x48) violations_.push_back("host wrote GET or REFERENCE of channel " + std::to_string(c));
        return false;
      }
      if (c == loaded()) {
        poke(0x003240, v);
        return true;
      }
      pw32(ramfc(c), v);
      if (!((peek(0x002504) >> c) & 1)) return false;
      const uint32_t now = loaded();
      if (now != kNoChannel && peek(0x003240) != peek(0x003244)) return true;   // busy: the switch waits (assumption 3)
      switch_to(c);
      return true;
    }
    switch (offset) {
      case 0x002500: case 0x003200: case 0x003220: case 0x003250: case 0x003228: case 0x003240:
        return true;
      default:
        return false;
    }
  }
  void switch_to(uint32_t c) {
    const uint32_t now = loaded();
    if (now != kNoChannel) {
      const uint64_t f = ramfc(now);
      pw32(f + 0x00, static_cast<uint32_t>(peek(0x003240)));
      pw32(f + 0x04, static_cast<uint32_t>(peek(0x003244)));
      pw32(f + 0x08, static_cast<uint32_t>(peek(0x003248)));
      pw32(f + 0x0c, static_cast<uint32_t>(peek(0x00322c) & 0xffff));
      pw32(f + 0x10, static_cast<uint32_t>(peek(0x003228)));
      pw32(f + 0x14, static_cast<uint32_t>(peek(0x003224)));
      pw32(f + 0x30, static_cast<uint32_t>(peek(0x00324c)));
    }
    const uint64_t f = ramfc(c);
    poke(0x003240, pr32(f + 0x00));
    poke(0x003244, pr32(f + 0x04));
    poke(0x003248, pr32(f + 0x08));
    poke(0x00322c, pr32(f + 0x0c) & 0xffff);
    poke(0x003228, pr32(f + 0x10));
    poke(0x003224, pr32(f + 0x14));
    poke(0x00324c, pr32(f + 0x30));
    poke(0x003204, c | 0x100u);
    poke_bits(0x003220, 1);   // assumption 3: the loaded DMA channel's pusher is on
    ++switches_;
  }

  // Fetches the word at pushbuffer offset `get`; false (DMA_STATE set) on a fault.
  bool fetch(uint32_t get, uint32_t* word) {
    const uint64_t obj = (peek(0x00322c) & 0xffff) << 4;
    const uint32_t w0 = pr32(obj), limit = pr32(obj + 4), w2 = pr32(obj + 8);
    if ((w0 & 0x00033000u) != 0x00003000u) {
      violations_.push_back("pushbuffer DMA object is not a VRAM object");
      return fail(6);
    }
    if (get > limit || limit - get < 3) return fail(6);
    const uint64_t a = uint64_t(w2 & 0xfffff000u) + (w0 >> 20) + get;
    if (a + 4 > kVramBytes) return fail(6);
    memcpy(word, vram_.data() + a, 4);
    ++fetched_;
    return true;
  }
  bool fail(uint32_t code) {
    poke(0x003228, uint64_t(code) << 29);
    poke_bits(0x002100, 1u << 12);
    return false;
  }

  void push() {
    for (uint32_t guard = 0; guard < 1000000; ++guard) {
      const uint32_t c = loaded();
      if (c == kNoChannel || !(peek(0x002500) & 1) || !(peek(0x003200) & 1) || !(peek(0x003220) & 1) || !(peek(0x003250) & 1) ||
          !((peek(0x002504) >> c) & 1) || (peek(0x003228) >> 29) != 0)
        return;
      const uint32_t get = static_cast<uint32_t>(peek(0x003244)), put = static_cast<uint32_t>(peek(0x003240));
      if (get == put) return;
      uint32_t word = 0;
      if (!fetch(get, &word)) return;
      if (remaining_ > 0) {
        deliver(c, subc_, method_, word);
        if (increasing_) method_ += 4;
        --remaining_;
        poke(0x003244, get + 4);
        continue;
      }
      if ((word & 0xe0000003u) == 0x20000000u) {          // JUMP
        poke(0x003244, word & 0x1ffffffcu);
        continue;
      }
      if ((word & 3) == 1) {                               // JUMP_LONG (NV17+)
        poke(0x003244, word & ~3u);
        continue;
      }
      if ((word & 3) == 2) {                               // CALL (NV25+)
        if (peek(0x00324c) & 1) return void(fail(1));
        poke(0x00324c, (get + 4) | 1u);
        poke(0x003244, word & ~3u);
        continue;
      }
      if (word == 0x00020000u) {                           // RETURN
        const uint32_t sub = static_cast<uint32_t>(peek(0x00324c));
        if (!(sub & 1)) return void(fail(3));
        poke(0x00324c, 0);
        poke(0x003244, sub & ~3u);
        continue;
      }
      const uint32_t opcode = word >> 29;
      if ((word & 3) != 0 || (word & 0x00030000u) != 0 || (opcode != 0 && opcode != 2)) return void(fail(4));
      increasing_ = opcode == 0;
      remaining_ = (word >> 18) & 0x7ff;
      subc_ = (word >> 13) & 7;
      method_ = word & 0x1ffc;
      poke(0x003244, get + 4);
    }
    violations_.push_back("pusher did not stop (a JUMP loop)");
  }
  void deliver(uint32_t c, uint32_t subc, uint32_t method, uint32_t data) {
    if (method == 0x0000) objects_[subc] = data;
    else if (method == 0x0050) poke(0x003248, data);
    else methods_.push_back({c, subc, method, data});
  }

  mutable std::mutex m_;
  std::vector<uint8_t> vram_;
  std::vector<uint8_t> pramin_;
  std::vector<Method> methods_;
  std::vector<std::string> violations_;
  uint32_t objects_[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  uint32_t remaining_ = 0, subc_ = 0, method_ = 0;
  bool increasing_ = true;
  uint32_t switches_ = 0;
  uint64_t fetched_ = 0;
};

}  // namespace nvmftest
