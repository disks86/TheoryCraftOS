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

// Host tests only: a whole Gen7 board for the device and the registration tests, written from docs/Hardware/Intel/Gen7IvyBridgeHaswell.md
// (sections 4, 5, 6, 10, 14, 15) and not from the driver. It is the configuration space (FakeIntelGen7Pci), BAR 0's register half
// (FakeIntelGen7Gt with forcewake and the pcode mailbox; on Bay Trail the IOSF mailbox of FakeIntelDisplayLegacyMailboxes), BAR 0's GGTT
// half (plain dwords), and a command streamer per engine that runs what the driver puts in its ring.
//
// Assumptions of this model (each a reading of the document, not a measurement):
//  1. GGTT entries hold the page address in bits 31:12 and bits 39:32 in 11:4 (Haswell 38:32 in 10:4); bit 0 is valid. Bus addresses
//     are host pointers (tests/DmaArena.hpp), so an address the GPU reaches is read and written in host memory directly.
//  2. A write of RING_TAIL makes the engine run its ring from HEAD to TAIL at once (when RING_CTL bit 0 is set and RING_MI_MODE's
//     STOP_RING is clear), then HEAD = TAIL. Command lengths: MI commands with opcode below 0x10 are one dword; other MI commands
//     carry their length minus 2 in bits 5:0 (MI_LOAD_REGISTER_IMM in bits 7:0); 3D commands (type 3) in bits 7:0.
//  3. Effects: PIPE_CONTROL with post-sync "write immediate" and the GGTT bit stores DW3 at the GGTT address in DW2; MI_STORE_DWORD_INDEX
//     stores DW2 at status page + DW1; MI_FLUSH_DW with "store dword" stores DW2 at status page + DW1 (store index) or at GGTT DW1;
//     MI_USER_INTERRUPT sets the engine's GTIIR bit (Haswell VEBOX: PMIIR bit 10) unless GTIMR (PMIMR) masks it; MI_SET_CONTEXT and
//     MI_BATCH_BUFFER_START are recorded. A batch start at `hang_batch` stops the engine there (a hang) until a GDRST reset. A batch
//     start is otherwise handed to `on_batch` (when set) before the ring goes on, which plays the engine's work on the batch (the
//     video tests' MFX model); returning false hangs the engine as `hang_batch` does.
//  4. RING_MI_MODE is masked; it shows MODE_IDLE (bit 9) while STOP_RING is set or the ring is empty and the engine not hung.
//     RING_INSTPM's sync-flush bit clears after one read. GEN6_GDRST bits clear at once: bit 0 returns every GT register to its reset
//     value; an engine bit clears that engine's ring registers and its hang.
//  5. GTIIR, GEN6_PMIIR, DEIIR, SDEIIR and VLV_IIR are write-one-to-clear.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "FakeIntelDisplayLegacyMailboxes.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "FakeIntelGen7Pci.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"

namespace drivertest {

// BAR 0's GGTT half: 2 MiB of entries, plain dwords.
class FakeGen7GttWindow final : public hardware::driver::IRegisterSpace {
 public:
  FakeGen7GttWindow() : entries_(0x200000 / 4, 0) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(m_);
    if (bytes != 4 || offset / 4 >= entries_.size()) return ~uint64_t{0};
    return entries_[offset / 4];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(m_);
    if (bytes == 4 && offset / 4 < entries_.size()) entries_[offset / 4] = static_cast<uint32_t>(value);
    ++writes;
  }
  uint64_t length() const override { return 0x200000; }
  uint32_t entry(uint64_t slot) {
    std::lock_guard<std::mutex> g(m_);
    return slot < entries_.size() ? entries_[slot] : 0;
  }
  uint64_t writes = 0;

 private:
  std::mutex m_;
  std::vector<uint32_t> entries_;
};

class FakeIntelGen7Board final : public hardware::driver::IRegisterSpaceSource {
 public:
  static constexpr uint64_t kBar0 = 0xf0000000ull;
  struct EngineModel {
    uint32_t base, hws, user_bit;
    bool pm;   // the user bit is in PMIIR (VEBOX)
  };
  struct ContextLoad {
    uint32_t engine_base, dw1;
  };
  struct BatchStart {
    uint32_t engine_base, dw0, address;
  };

  explicit FakeIntelGen7Board(uint16_t device, bool haswell, bool bay_trail) : haswell_(haswell), bay_trail_(bay_trail) {
    pci.set32(0x00, 0x8086u | (uint32_t{device} << 16));
    pci.set32(0x2c, 0x20428086u);
    pci.set16(0x50, (1u << 8) | (2u << 3));   // 1 MiB of GGTT entries (1 GiB), 64 MiB stolen
    pci.set32(0x5c, 0x7c000000u);
    gt.follow_forcewake();
    if (bay_trail) mailboxes.reset(new intel_display_legacy_test::FakeMailboxes(gt.regs));
    else gt.pcode_model();
    gt.plain(0x145998, haswell ? (20u | (10u << 8) | (4u << 16)) : (22u | (12u << 8) | (6u << 16)));   // RP_STATE_CAP
    gt.plain(0x145e04, 0x5);       // DCLK
    gt.plain(0x21a8, (0x40u << 9) | 0x10u);   // GEN7_CXT_SIZE: (64 + 16) x 64 bytes
    for (uint32_t iir : {0x44018u, 0x44028u, 0x44008u, 0xc4008u, 0x1820a4u}) gt.regs.define(iir).write_one_to_clear();
    engines_.push_back({0x2000, 0x4080, 1u << 0, false});
    engines_.push_back({0x12000, 0x4180, 1u << 12, false});
    engines_.push_back({0x22000, 0x4280, 1u << 22, false});
    if (haswell) engines_.push_back({0x1a000, 0x4380, 1u << 10, true});
    for (const EngineModel& e : engines_) define_engine(e);
    gt.regs.define(0x941c).on_write([this](uint64_t v) { gdrst(static_cast<uint32_t>(v)); });
    if (bay_trail) {
      // Section 18 item 20 (S0ix): GTLC_WAKE_CTRL is plain storage here (the forcewake model reads it as the legacy ack), with both
      // contexts present; GTLC_PW_STATUS acknowledges ALLOW_WAKE at once, the wells read down; GTLC_SURVIVABILITY's forced clock runs.
      gt.regs.define(0x130090).on_read([](uint64_t v) { return v; }).reset_value((1u << 0) | (1u << 24) | (1u << 25));
      gt.regs.poke(0x130090, (1u << 0) | (1u << 24) | (1u << 25));
      gt.regs.define(0x130094).on_read([this](uint64_t v) -> uint64_t {
        return (v & ~uint64_t{0xa1}) | (gt.regs.peek(0x130090) & 1u);
      }).write_one_to_clear(1u << 1);
      gt.regs.define(0x130098).on_write([this](uint64_t v) {
        const uint32_t x = static_cast<uint32_t>(v);
        gt.regs.poke(0x130098, (x & (1u << 2)) ? (x | (1u << 3)) : (x & ~(1u << 3)));
      });
      // CCK clocks, NC fuses and the Punit status (ports 0x14, 0x11, 0x04), as the power tests use them.
      mailboxes->set_iosf(0x14, 0x08, 0x1);
      mailboxes->set_iosf(0x14, 0x62, 0x0f0f);
      mailboxes->set_iosf(0x14, 0x67, 0x0303);
      mailboxes->set_iosf(0x11, 0x1c, (0xe0u << 3) | (0xd8u << 11));
      mailboxes->set_iosf(0x11, 0x30, 0x1au << 27);
      mailboxes->set_iosf(0x11, 0x34, 0x6u);
      mailboxes->set_iosf(0x04, 0xd3, 0xc8u);
    }
  }

  // --- IRegisterSpaceSource
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kBar0 && bytes == 0x200000) return &gt.regs;
    if (physical == kBar0 + 0x200000 && bytes == 0x200000) return &gtt;
    return nullptr;
  }

  // The host memory a GGTT address reaches (nullptr if the entry is not valid).
  uint32_t* ggtt_dword(uint32_t address) {
    const uint32_t e = gtt.entry(address / 4096);
    if ((e & 1u) == 0) return nullptr;
    const uint64_t high = haswell_ ? (e & 0x7f0u) : (e & 0xff0u);
    const uint64_t page = (e & 0xfffff000u) | (high << 28);
    return reinterpret_cast<uint32_t*>(page + (address & 0xffcu));   // host pointer (assumption 1)
  }
  uint32_t status_dword(uint32_t engine_base, uint32_t offset) {
    for (const EngineModel& e : engines_) {
      if (e.base != engine_base) continue;
      uint32_t* p = ggtt_dword(static_cast<uint32_t>(gt.regs.peek(e.hws)) + offset);
      return p ? __atomic_load_n(p, __ATOMIC_ACQUIRE) : 0;
    }
    return 0;
  }

  std::vector<ContextLoad> contexts() {
    std::lock_guard<std::mutex> g(m_);
    return contexts_;
  }
  std::vector<BatchStart> batches() {
    std::lock_guard<std::mutex> g(m_);
    return batches_;
  }
  uint32_t commands_run(uint32_t engine_base) {
    std::lock_guard<std::mutex> g(m_);
    return run_[engine_base];
  }
  bool hung(uint32_t engine_base) {
    std::lock_guard<std::mutex> g(m_);
    return hung_[engine_base];
  }
  uint32_t full_resets = 0, engine_resets = 0;
  uint32_t hang_batch = 0;   // a batch start at this address hangs its engine
  // Called for every batch start that does not hang (engine base, DW0, the batch address); false hangs the engine.
  std::function<bool(uint32_t engine_base, uint32_t dw0, uint32_t address)> on_batch;

  FakeIntelGen7Pci pci;
  FakeIntelGen7Gt gt;
  FakeGen7GttWindow gtt;
  std::unique_ptr<intel_display_legacy_test::FakeMailboxes> mailboxes;

 private:
  static constexpr uint32_t kStopRing = 1u << 8, kModeIdle = 1u << 9;

  void define_engine(const EngineModel& e) {
    const uint32_t base = e.base;
    gt.regs.define(base + 0x9c).on_write([this, base](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      const uint32_t mask = static_cast<uint32_t>(v >> 16);
      mode_[base] = (mode_[base] & ~mask) | (static_cast<uint32_t>(v) & mask & 0xffffu);
    }).on_read([this, base](uint64_t) -> uint64_t {
      const uint32_t head = static_cast<uint32_t>(gt.regs.peek(base + 0x34)) & 0x1ffffcu;
      const uint32_t tail = static_cast<uint32_t>(gt.regs.peek(base + 0x30)) & 0x1ffff8u;
      std::lock_guard<std::mutex> g(m_);
      const uint32_t mode = mode_[base];
      const bool idle = (mode & kStopRing) != 0 || (head == tail && !hung_[base]);
      return mode | (idle ? kModeIdle : 0u);
    });
    gt.regs.define(base + 0xc0).self_clearing(1u << 5, 1);
    gt.regs.define(base + 0x30).on_write([this, e](uint64_t) { execute(e); });
  }

  static uint32_t length_of(uint32_t dw0) {
    const uint32_t type = dw0 >> 29;
    if (type == 0) {
      const uint32_t opcode = (dw0 >> 23) & 0x3fu;
      if (opcode < 0x10) return 1;
      if (opcode == 0x22) return (dw0 & 0xffu) + 2;   // MI_LOAD_REGISTER_IMM
      return (dw0 & 0x3fu) + 2;
    }
    if (type == 3) return (dw0 & 0xffu) + 2;
    return (dw0 & 0xffu) + 2;
  }

  void store(uint32_t address, uint32_t value) {
    if (uint32_t* p = ggtt_dword(address)) __atomic_store_n(p, value, __ATOMIC_RELEASE);
  }

  void execute(const EngineModel& e) {
    const uint32_t base = e.base;
    const uint32_t ctl = static_cast<uint32_t>(gt.regs.peek(base + 0x3c));
    {
      std::lock_guard<std::mutex> g(m_);
      if ((ctl & 1u) == 0 || (mode_[base] & kStopRing) != 0 || hung_[base]) return;
    }
    const uint32_t size = (ctl & 0x1ff000u) + 4096;
    const uint32_t start = static_cast<uint32_t>(gt.regs.peek(base + 0x38));
    const uint32_t status = static_cast<uint32_t>(gt.regs.peek(e.hws));
    uint32_t head = static_cast<uint32_t>(gt.regs.peek(base + 0x34)) & 0x1ffffcu;
    const uint32_t tail = static_cast<uint32_t>(gt.regs.peek(base + 0x30)) & 0x1ffff8u;
    uint32_t guard = 0;
    while (head != tail && guard++ < size / 4) {
      uint32_t d[8] = {};
      uint32_t* first = ggtt_dword(start + head);
      if (!first) break;
      d[0] = *first;
      const uint32_t len = length_of(d[0]);
      for (uint32_t k = 1; k < len && k < 8; ++k) {
        uint32_t* p = ggtt_dword(start + (head + 4 * k) % size);
        d[k] = p ? *p : 0;
      }
      const uint32_t type = d[0] >> 29, opcode = (d[0] >> 23) & 0x3fu;
      if (type == 3 && (d[0] & 0xffff0000u) == 0x7a000000u) {   // PIPE_CONTROL
        if ((d[1] & (3u << 14)) == (1u << 14) && (d[1] & (1u << 24)) != 0) store(d[2] & ~3u, d[3]);
      } else if (type == 0 && opcode == 0x21) {                 // MI_STORE_DWORD_INDEX
        store(status + (d[1] & 0xffcu), d[2]);
      } else if (type == 0 && opcode == 0x26) {                 // MI_FLUSH_DW
        if ((d[0] & (1u << 14)) != 0) store((d[0] & (1u << 21)) != 0 ? status + (d[1] & 0xff8u) : (d[1] & ~7u), d[2]);
      } else if (type == 0 && opcode == 0x02) {                 // MI_USER_INTERRUPT
        const uint32_t imr = static_cast<uint32_t>(gt.regs.peek(e.pm ? 0x44024 : 0x44014));
        if ((imr & e.user_bit) == 0) gt.regs.poke_bits(e.pm ? 0x44028 : 0x44018, e.user_bit);
      } else if (type == 0 && opcode == 0x18) {                 // MI_SET_CONTEXT
        std::lock_guard<std::mutex> g(m_);
        contexts_.push_back({base, d[1]});
      } else if (type == 0 && opcode == 0x31) {                 // MI_BATCH_BUFFER_START
        bool hang = false;
        {
          std::lock_guard<std::mutex> g(m_);
          batches_.push_back({base, d[0], d[1]});
          hang = hang_batch != 0 && d[1] == hang_batch;
        }
        if (!hang && on_batch) hang = !on_batch(base, d[0], d[1]);
        if (hang) {
          std::lock_guard<std::mutex> g(m_);
          hung_[base] = true;
          break;
        }
      }
      {
        std::lock_guard<std::mutex> g(m_);
        ++run_[base];
      }
      head = (head + 4 * len) % size;
    }
    gt.regs.poke(base + 0x34, head);
  }

  void gdrst(uint32_t bits) {
    if (bits & 1u) {
      ++full_resets;
      gt.reset_gt();
      std::lock_guard<std::mutex> g(m_);
      hung_.clear();
      mode_.clear();
    } else {
      for (const EngineModel& e : engines_) {
        const uint32_t bit = e.base == 0x2000 ? 2u : e.base == 0x12000 ? 4u : e.base == 0x22000 ? 8u : 16u;
        if ((bits & bit) == 0) continue;
        ++engine_resets;
        for (uint32_t r : {0x30u, 0x34u, 0x38u, 0x3cu}) gt.regs.poke(e.base + r, 0);
        std::lock_guard<std::mutex> g(m_);
        hung_[e.base] = false;
        mode_[e.base] = 0;
      }
    }
    gt.regs.poke(0x941c, 0);
  }

  bool haswell_, bay_trail_;
  std::mutex m_;
  std::vector<EngineModel> engines_;
  std::map<uint32_t, uint32_t> mode_;
  std::map<uint32_t, bool> hung_;
  std::map<uint32_t, uint32_t> run_;
  std::vector<ContextLoad> contexts_;
  std::vector<BatchStart> batches_;
};

}  // namespace drivertest
