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

// The command streamers of the three Sandy Bridge engines as a model for the request tests (Gen6SandyBridge.md sections 5.1, 10.1 to
// 10.6, 11.9, 14.2, 15.5, 15.6, the Commands, GoldenState and ContextImage companions), and the GGTT the commands' addresses go through.
//
// Assumptions of this model (written from the document, not from the driver):
//  - The GGTT entry table is 4-byte entries (bits 31:12 the page's bus address, bit 0 valid); the aliasing PPGTT maps the same
//    addresses (9.2), so batch and post-sync addresses of either space are translated through the GGTT. Bus addresses are host
//    pointers (tests/DmaArena.hpp).
//  - A TAIL write (through tests/FakeIntelGen6Engines.hpp's executor) runs the ring from HEAD to TAIL at once; the ring is at
//    RING_START, (RING_CTL bits 20:12 + 1) pages long. A command that passes the ring's end is a violation.
//  - Commands: MI_NOOP (bit 22: RING_NOPID), MI_USER_INTERRUPT (GT bank bit 0 / 12 / 22 when RING_IMR bit 0 is clear), MI_FLUSH_DW
//    (bit 21 with post-sync 1: the immediate to the status page at RING_HWS_PGA + index), MI_LOAD_REGISTER_IMM (written through the
//    register space; it must follow an MI_NOOP in a ring, 10.4; the forbidden ranges are violations), MI_STORE_REGISTER_MEM,
//    MI_SEMAPHORE_MBOX (compare-register form only: the mailbox of the select table of 10.6 strictly greater than the data, otherwise
//    the engine parks with RING_CTL bit 10 set until a mailbox write or software ends the wait, which skips the command),
//    MI_SET_CONTEXT (render only, bit 8 must be set, restore inhibit never with force restore, the next dword must be MI_NOOP),
//    MI_BATCH_BUFFER_START (the batch runs to MI_BATCH_BUFFER_END), PIPE_CONTROL (post-sync immediate written to the GGTT address,
//    which must have bit 2 set; a render-target flush or depth stall needs the two-command preamble of 11.9 rule 1 right before it).
//  - Batches may hold MI_NOOP, MI_STORE_DATA_IMM (4 dwords, the value to the address), PIPE_CONTROL, any 3D state command (recorded;
//    PIPELINE_SELECT is one dword, the others (bits 7:0) + 2), and MI_BATCH_BUFFER_START: a batch that starts itself, or an address in
//    `hang_batches`, never ends (the engine hangs: RING_ACTHD holds the batch address, nothing more runs until GDRST).
//  - The render context: the model's "state" is PIPELINE_SELECT, STATE_BASE_ADDRESS and a count of batches run in the context. A switch
//    saves it into the image named by CCID (dwords 0x60, 0x61 to 0x6A, the statistics dword 0x30, the mailboxes RVSYNC/RBSYNC at 0x58,
//    0x59 from the registers) and writes the model's own mark into the reserved dword 0x0F; a switch without restore inhibit loads the
//    same dwords and the mailbox registers back, and restoring an image without the mark is a violation. CCID = address | flags 3:2 |
//    valid. An image that is no longer mapped where it was when it was entered is a violation at its save (10.5).
//  - GDRST (reset()): hung, parked and paused engines are released, CCID = 0, the mailboxes 0.
//  - `paused[n]`: the engine does nothing (a slow engine); `lose_signals`: MI_LOAD_REGISTER_IMM of a mailbox is dropped.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "FakeIntelGen6Engines.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Irq.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeIntelGen6Ggtt final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeIntelGen6Ggtt(uint64_t entries) : entries_(entries, 0) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(m_);
    if (bytes != 4 || offset % 4 != 0 || offset / 4 >= entries_.size()) return ~uint64_t{0};
    return entries_[offset / 4];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(m_);
    if (bytes != 4 || offset % 4 != 0 || offset / 4 >= entries_.size()) return;
    entries_[offset / 4] = static_cast<uint32_t>(value);
  }
  uint64_t length() const override { return entries_.size() * 4; }
  uint32_t entry(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    return address / 4096 < entries_.size() ? entries_[address / 4096] : 0;
  }
  // The host address of a GGTT address, or null when its entry is not valid.
  uint32_t* dword(uint64_t address) {
    const uint32_t e = entry(address);
    if ((e & 1u) == 0 || (address & 3) != 0) return nullptr;
    return reinterpret_cast<uint32_t*>(static_cast<uintptr_t>((e & 0xFFFFF000u) | (address & 0xFFFu)));
  }

 private:
  std::mutex m_;
  std::vector<uint32_t> entries_;
};

class FakeIntelGen6Streamer {
 public:
  static constexpr uint32_t kBases[3] = {0x02000, 0x12000, 0x22000};
  static constexpr uint32_t kUserBit[3] = {1u << 0, 1u << 12, 1u << 22};
  static constexpr uint32_t kCcid = 0x2180;
  static constexpr uint32_t kMark = 0x6E6D0DE1u;   // the model's own "saved" mark in reserved dword 0x0F

  struct BatchRun { uint32_t engine; uint32_t address; bool privileged; };
  struct Switch { uint32_t image; uint32_t flags; uint32_t saved_into; };

  FakeIntelGen6Streamer(FakeIntelGen6Gt& gt, FakeIntelGen6Engines& engines, FakeIntelGen6Irq& irq, FakeIntelGen6Ggtt& ggtt)
      : gt_(gt), engines_(engines), irq_(irq), ggtt_(ggtt) {
    engines_.executor = [this](uint32_t engine) { kick(engine); };
  }
  ~FakeIntelGen6Streamer() { engines_.executor = nullptr; }

  // --- what the tests read (under the model's lock)
  std::vector<BatchRun> batches() { std::lock_guard<std::recursive_mutex> g(m_); return batches_; }
  std::vector<Switch> switches() { std::lock_guard<std::recursive_mutex> g(m_); return switches_; }
  std::vector<std::string> violations() { std::lock_guard<std::recursive_mutex> g(m_); return violations_; }
  std::vector<uint32_t> state_commands() { std::lock_guard<std::recursive_mutex> g(m_); return state_commands_; }
  std::vector<uint32_t> blit_commands() { std::lock_guard<std::recursive_mutex> g(m_); return blit_commands_; }
  uint32_t blits() { std::lock_guard<std::recursive_mutex> g(m_); return blits_; }
  uint32_t interrupts(uint32_t engine) { std::lock_guard<std::recursive_mutex> g(m_); return interrupts_[engine]; }
  uint32_t semaphore_waits(uint32_t engine) { std::lock_guard<std::recursive_mutex> g(m_); return semaphore_waits_[engine]; }
  bool hung(uint32_t engine) { std::lock_guard<std::recursive_mutex> g(m_); return hung_[engine]; }
  bool parked(uint32_t engine) { std::lock_guard<std::recursive_mutex> g(m_); return parked_[engine]; }
  uint32_t resets() { std::lock_guard<std::recursive_mutex> g(m_); return resets_; }
  uint32_t pipeline_select() { std::lock_guard<std::recursive_mutex> g(m_); return state_.pipeline_select; }
  std::vector<uint32_t> ring_commands(uint32_t engine) { std::lock_guard<std::recursive_mutex> g(m_); return ring_headers_[engine]; }

  // --- switches
  void set_paused(uint32_t engine, bool paused) {
    {
      std::lock_guard<std::recursive_mutex> g(m_);
      paused_[engine] = paused;
    }
    if (!paused) kick(engine);
  }
  void hang_at(uint32_t address) { std::lock_guard<std::recursive_mutex> g(m_); hang_batches_.insert(address); }
  // Called for every batch the video engine starts, before its commands are walked (a model of the MFX engine reads it there through
  // ggtt()); runs under the model's lock.
  std::function<void(uint32_t address)> on_video_batch;
  FakeIntelGen6Ggtt& ggtt() { return ggtt_; }
  void set_lose_signals(bool lose) { std::lock_guard<std::recursive_mutex> g(m_); lose_signals_ = lose; }

  // GDRST bit 0 (15.5).
  void reset() {
    std::lock_guard<std::recursive_mutex> g(m_);
    ++resets_;
    for (uint32_t e = 0; e < 3; ++e) {
      hung_[e] = false;
      parked_[e] = false;
      gt_.regs.poke(kBases[e] + 0x40, 0);
      gt_.regs.poke(kBases[e] + 0x44, 0);
      engines_.with(e, [](FakeIntelGen6Engines::Engine& x) { x.semaphore_wait = false; });
    }
    gt_.regs.poke(kCcid, 0);
    ccid_ = 0;
    state_ = State{};
  }

  // Runs whatever the engines can run (also the engines a mailbox write may have woken).
  void kick(uint32_t engine) {
    std::lock_guard<std::recursive_mutex> g(m_);
    wake_ |= 1u << engine;
    if (running_) return;   // the outer run picks it up
    running_ = true;
    while (wake_ != 0) {
      const uint32_t e = static_cast<uint32_t>(__builtin_ctz(wake_));
      wake_ &= wake_ - 1;
      run(e);
    }
    running_ = false;
  }

 private:
  struct State {
    uint32_t pipeline_select = 0;
    uint32_t sba[10] = {};
    uint32_t batches = 0;
  };

  void violation(const std::string& what) { violations_.push_back(what); }
  uint32_t* at(uint64_t address, const char* what) {
    uint32_t* p = ggtt_.dword(address);
    if (!p) violation(std::string("unmapped GGTT address for ") + what + ": " + std::to_string(address));
    return p;
  }
  void store(uint64_t address, uint32_t value, const char* what) {
    if (uint32_t* p = at(address, what)) __atomic_store_n(p, value, __ATOMIC_RELEASE);
  }
  bool load(uint64_t address, uint32_t* value, const char* what) {
    uint32_t* p = at(address, what);
    if (!p) return false;
    *value = __atomic_load_n(p, __ATOMIC_ACQUIRE);
    return true;
  }
  uint32_t reg(uint32_t offset) { return static_cast<uint32_t>(gt_.regs.peek(offset)); }

  // The mailbox an engine's MI_SEMAPHORE_MBOX select names (10.6): select 0 = base + 0x40, 2 = base + 0x44.
  static bool mailbox_of(uint32_t engine, uint32_t select, uint32_t* offset) {
    if (select != 0 && select != 2) return false;
    *offset = kBases[engine] + (select == 0 ? 0x40u : 0x44u);
    return true;
  }
  static bool is_mailbox(uint32_t offset) {
    for (uint32_t b : kBases)
      if (offset == b + 0x40 || offset == b + 0x44) return true;
    return false;
  }

  void save_context(uint32_t image) {
    const uint32_t base = image & 0xFFFFF000u;
    if (entered_page_ != 0 && (ggtt_.entry(base) & 0xFFFFF000u) != entered_page_) {
      violation("10.5: the image being left is no longer mapped where it was");
      return;
    }
    store(base + 0x60 * 4, state_.pipeline_select, "context save");
    for (uint32_t i = 0; i < 10; ++i) store(base + (0x61 + i) * 4, state_.sba[i], "context save");
    store(base + 0x30 * 4, state_.batches, "context save");
    store(base + 0x58 * 4, reg(0x2040), "context save");
    store(base + 0x59 * 4, reg(0x2044), "context save");
    store(base + 0x0F * 4, kMark, "context save");
  }
  void load_context(uint32_t image) {
    const uint32_t base = image & 0xFFFFF000u;
    uint32_t mark = 0;
    if (!load(base + 0x0F * 4, &mark, "context restore")) return;
    if (mark != kMark) violation("restore of an image that was never saved");
    uint32_t v = 0;
    if (load(base + 0x60 * 4, &v, "context restore")) state_.pipeline_select = v;
    for (uint32_t i = 0; i < 10; ++i)
      if (load(base + (0x61 + i) * 4, &v, "context restore")) state_.sba[i] = v;
    if (load(base + 0x30 * 4, &v, "context restore")) state_.batches = v;
    if (load(base + 0x58 * 4, &v, "context restore")) gt_.regs.poke(0x2040, v);
    if (load(base + 0x59 * 4, &v, "context restore")) gt_.regs.poke(0x2044, v);
  }

  void set_head(uint32_t engine, uint32_t head) {
    engines_.with(engine, [&](FakeIntelGen6Engines::Engine& x) { x.head = head; });
  }

  // One batch: false when the engine hangs in it.
  bool run_batch(uint32_t engine, uint32_t address, bool privileged) {
    batches_.push_back({engine, address, privileged});
    if (hang_batches_.count(address)) return false;
    if (engine == 1 && on_video_batch) on_video_batch(address);
    if (engine == 0) ++state_.batches;
    uint32_t pc_history[3] = {0, 0, 0};
    for (uint32_t offset = 0; offset < 64 * 1024;) {
      uint32_t d = 0;
      if (!load(address + offset, &d, "batch")) return true;
      const uint32_t client = d >> 29;
      if (client == 0) {
        const uint32_t op = (d >> 23) & 0x3F;
        if (op == 0x00) { offset += 4; continue; }
        if (op == 0x0A) return true;   // MI_BATCH_BUFFER_END
        if (op == 0x26 && engine != 0) {   // MI_FLUSH_DW (the start of every video picture, Video 2.2)
          offset += 4 * ((d & 0x3F) + 2);
          continue;
        }
        if (op == 0x31) {
          uint32_t target = 0;
          if (load(address + offset + 4, &target, "batch") && target == address) return false;   // jumps to itself: never ends
          violation("chained batch");
          return true;
        }
        if (op == 0x20) {   // MI_STORE_DATA_IMM
          uint32_t a = 0, v = 0;
          if (engine == 1) violation("10.3: MI_STORE_DATA_IMM on the video engine");
          if (load(address + offset + 8, &a, "batch") && load(address + offset + 12, &v, "batch")) store(a, v, "MI_STORE_DATA_IMM");
          offset += 4 * ((d & 0x3F) + 2);
          continue;
        }
        violation("unexpected MI command in a batch: " + std::to_string(d));
        return true;
      }
      if (client == 3) {
        if ((d >> 16) == 0x7A00) {
          const uint32_t n = (d & 0xFF) + 2;
          pipe_control(address + offset, n, pc_history, false);
          offset += 4 * n;
          continue;
        }
        state_commands_.push_back(d);
        if (((d >> 16) & 0xFF00u) == 0x7B00u) pc_history[2] = 0;   // 3DPRIMITIVE: the next draw's state needs its own pair
        if ((d >> 16) == 0x6904 || (d >> 16) == 0x680B) {   // PIPELINE_SELECT, 3DSTATE_VF_STATISTICS: one dword
          if ((d >> 16) == 0x6904) state_.pipeline_select = d;
          offset += 4;
          continue;
        }
        // The MFX commands (pipeline 2) have a 12-bit length (Video 2.1); the 3D and media ones 8 bits.
        const uint32_t n = ((d >> 27) & 3u) == 2u ? (d & 0xFFFu) + 2 : (d & 0xFF) + 2;
        if (((d >> 27) & 3u) == 2u && engine != 1) violation("an MFX command off the video engine");
        if ((d >> 16) == 0x6101 && n == 10) {   // STATE_BASE_ADDRESS
          for (uint32_t i = 0; i < 10; ++i) (void)load(address + offset + 4 * i, &state_.sba[i], "batch");
        }
        offset += 4 * n;
        continue;
      }
      if (client == 2) {   // a 2D command (Blitter companion 2): only on the blitter engine
        if (engine != 2) violation("a blitter command off the blitter engine");
        const uint32_t n = (d & 0xFF) + 2;
        blit_commands_.push_back(d);
        if (engine == 2 && ((d >> 22) & 0x7F) == 0x53 && n == 8) xy_src_copy(address + offset);
        offset += 4 * n;
        continue;
      }
      violation("unknown command in a batch: " + std::to_string(d));
      return true;
    }
    violation("batch without MI_BATCH_BUFFER_END");
    return true;
  }

  // XY_SRC_COPY_BLT (Blitter companion 3): BR13 (destination pitch 15:0, ROP 23:16, colour depth 25:24), BR22 / BR23 destination
  // top-left and bottom-right (exclusive), BR09 destination base, BR26 source top-left, BR11 source pitch, BR12 source base; BR00 bit 15
  // a tiled source, bit 11 a tiled destination, X-tiled (BCS_SWCTRL is never loaded: a batch's MI_LOAD_REGISTER_IMM is reported), the
  // pitch then in dwords, the base page aligned, and with the bit-6 swizzle of 9.6 (X: bit 6 ^ bit 9 ^ bit 10 of the offset) when
  // ARB_MODE bit 4 says the GT swizzles. The model copies 32-bit pixels with ROP 0xCC (source copy) and both write-enable bits;
  // anything else is reported, not drawn.
  static uint64_t blit_address(uint64_t base, bool tiled, uint32_t pitch, uint32_t x_bytes, uint32_t y, bool swizzle) {
    if (!tiled) return base + uint64_t(y) * pitch + x_bytes;
    uint64_t offset = (uint64_t(y / 8u) * (pitch / 512u) + x_bytes / 512u) * 4096u + (y % 8u) * 512u + x_bytes % 512u;
    if (swizzle) offset ^= (((offset >> 9) ^ (offset >> 10)) & 1u) << 6;
    return base + offset;
  }
  void xy_src_copy(uint64_t at_address) {
    uint32_t w[8] = {};
    for (uint32_t i = 0; i < 8; ++i)
      if (!load(at_address + 4 * i, &w[i], "XY_SRC_COPY_BLT")) return;
    if ((w[0] & (3u << 20)) != (3u << 20) || ((w[1] >> 24) & 3u) != 3u || ((w[1] >> 16) & 0xFFu) != 0xCCu) {
      violation("model: XY_SRC_COPY_BLT other than a 32-bit source copy");
      return;
    }
    const bool src_tiled = (w[0] & (1u << 15)) != 0, dst_tiled = (w[0] & (1u << 11)) != 0;
    const bool swizzle = (reg(0x4030) & (1u << 4)) != 0;   // ARB_MODE: bit-6 swizzling of tiled surfaces (9.6)
    int32_t dst_pitch = static_cast<int16_t>(w[1] & 0xFFFFu), src_pitch = static_cast<int16_t>(w[6] & 0xFFFFu);
    if (dst_tiled) dst_pitch *= 4;
    if (src_tiled) src_pitch *= 4;
    const uint32_t x1 = w[2] & 0xFFFFu, y1 = w[2] >> 16, x2 = w[3] & 0xFFFFu, y2 = w[3] >> 16;
    const uint32_t sx = w[5] & 0xFFFFu, sy = w[5] >> 16;
    if (x2 <= x1 || y2 <= y1 || dst_pitch <= 0 || src_pitch <= 0) { violation("13.3: empty or negative XY_SRC_COPY_BLT"); return; }
    if ((src_tiled && ((w[7] & 0xFFFu) != 0 || src_pitch % 512 != 0)) || (dst_tiled && ((w[4] & 0xFFFu) != 0 || dst_pitch % 512 != 0))) {
      violation("13.3: an X-tiled blit operand off a page or with a pitch that is not whole tiles");
      return;
    }
    for (uint32_t y = 0; y < y2 - y1; ++y) {
      for (uint32_t x = 0; x < x2 - x1; ++x) {
        uint32_t v = 0;
        if (!load(blit_address(w[7], src_tiled, uint32_t(src_pitch), 4u * (sx + x), sy + y, swizzle), &v, "blit source")) return;
        store(blit_address(w[4], dst_tiled, uint32_t(dst_pitch), 4u * (x1 + x), y1 + y, swizzle), v, "blit destination");
      }
    }
    ++blits_;
  }

  void pipe_control(uint64_t address, uint32_t dwords, uint32_t* history, bool in_ring) {
    (void)in_ring;
    uint32_t flags = 0, dest = 0, data = 0;
    if (!load(address + 4, &flags, "PIPE_CONTROL") || !load(address + 8, &dest, "PIPE_CONTROL") || !load(address + 12, &data, "PIPE_CONTROL")) return;
    if (dwords != 4 && dwords != 5) violation("PIPE_CONTROL length");
    // 11.9 rule 1: a render-target flush right after CS stall + scoreboard stall, then a post-sync write. A depth stall needs the same
    // pair, either right before it or once since the last 3DPRIMITIVE (11.9 item 1: the per-draw pair covers the depth stalls of the
    // depth-buffer sequence of 11.7, whose three PIPE_CONTROLs follow one preamble); history[2] is that "armed" flag.
    const bool first = (history[0] & ((1u << 20) | (1u << 1))) == ((1u << 20) | (1u << 1));
    const bool second = ((history[1] >> 14) & 3u) == 1u;
    const bool pair = first && second;
    if ((flags & (1u << 12)) != 0 && !pair) violation("11.9 rule 1: no preamble before a render-target flush");
    if ((flags & (1u << 13)) != 0 && !pair && history[2] == 0) violation("11.9 rule 1: no preamble before a depth stall");
    if (((flags >> 14) & 3u) == 1u) {
      if ((dest & 4u) == 0) violation("11.9 rule 2: post-sync write without the GGTT bit");
      store(dest & ~7u, data, "PIPE_CONTROL post-sync");
    }
    if (pair) history[2] = 1;
    history[0] = history[1];
    history[1] = flags;
  }

  void run(uint32_t engine) {
    if (paused_[engine] || hung_[engine]) return;
    const uint32_t b = kBases[engine];
    FakeIntelGen6Engines::Engine e = engines_.snapshot(engine);
    if (!engines_.running_now(engine)) return;
    const uint32_t size = (e.ctl & 0x1FF000u) + 4096u;
    const uint32_t start = e.start;
    uint32_t head = e.head;
    uint32_t pc_history[3] = {0, 0, 0};
    uint32_t previous = 0xFFFFFFFFu;
    for (uint32_t guard = 0; guard < 1u << 20; ++guard) {
      e = engines_.snapshot(engine);
      if (head == e.tail || !engines_.running_now(engine)) break;
      uint32_t d = 0;
      if (!load(start + head, &d, "ring")) break;
      gt_.regs.poke(b + 0x74, start + head);   // ACTHD
      const uint32_t client = d >> 29;
      uint32_t n = 1;
      bool stop = false;
      if (client == 0) {
        const uint32_t op = (d >> 23) & 0x3F;
        n = op < 0x10 ? 1u : (op == 0x22 || op == 0x24 || op == 0x18 ? (d & 0xFF) + 2u : (d & 0x3F) + 2u);
        ring_headers_[engine].push_back(d);
        if (head + 4 * n > size) violation("a command straddles the end of the ring");
        auto word = [&](uint32_t i, uint32_t* v) { return load(start + ((head + 4 * i) % size), v, "ring"); };
        if (op == 0x00) {
          if (d & (1u << 22)) gt_.regs.poke(b + 0x94, d & 0x3FFFFF);
        } else if (op == 0x02) {
          ++interrupts_[engine];
          if ((reg(b + 0xA8) & 1u) == 0) irq_.raise(FakeIntelGen6Irq::kGt, kUserBit[engine]);
        } else if (op == 0x0A) {
          violation("MI_BATCH_BUFFER_END in a ring");
        } else if (op == 0x18) {
          if (engine != 0) violation("MI_SET_CONTEXT off the render engine");
          uint32_t w1 = 0, next = 1;
          (void)word(1, &w1);
          (void)word(2, &next);
          if ((w1 & (1u << 8)) == 0) violation("MI_SET_CONTEXT without bit 8");
          if ((w1 & 3u) == 3u) violation("MI_SET_CONTEXT: force restore with restore inhibit");
          if (next != 0) violation("10.5: MI_SET_CONTEXT not followed by MI_NOOP");
          const uint32_t old = ccid_;
          if (old & 1u) save_context(old);
          if ((w1 & 1u) == 0) load_context(w1);
          ccid_ = (w1 & 0xFFFFF000u) | (w1 & 0xCu) | 1u;
          entered_page_ = ggtt_.entry(w1 & 0xFFFFF000u) & 0xFFFFF000u;
          gt_.regs.poke(kCcid, ccid_);
          switches_.push_back({w1 & 0xFFFFF000u, w1 & 0x30Fu, (old & 1u) ? (old & 0xFFFFF000u) : 0u});
        } else if (op == 0x22) {
          if (previous != 0) violation("10.4: MI_LOAD_REGISTER_IMM without an MI_NOOP before it");
          for (uint32_t p = 0; p + 1 < n - 1; p += 2) {
            uint32_t offset = 0, value = 0;
            if (!word(1 + p, &offset) || !word(2 + p, &value)) break;
            if ((offset >= 0x8800 && offset <= 0x88FF) || offset >= 0xC0000) violation("10.3: forbidden MI_LOAD_REGISTER_IMM target");
            if (is_mailbox(offset)) {
              if (lose_signals_) continue;
              gt_.regs.poke(offset, value);
              wake_ |= 7u;   // a parked engine may go on
              continue;
            }
            gt_.regs.write(offset, 4, value);
          }
        } else if (op == 0x24) {
          uint32_t offset = 0, address = 0;
          if (word(1, &offset) && word(2, &address)) {
            if ((d & (1u << 22)) == 0) violation("MI_STORE_REGISTER_MEM from the ring without the GGTT bit");
            store(address & ~3u, static_cast<uint32_t>(gt_.regs.read(offset, 4)), "MI_STORE_REGISTER_MEM");
          }
        } else if (op == 0x26) {
          uint32_t index = 0, value = 0;
          if (word(1, &index) && word(2, &value) && (d & (1u << 21)) && ((d >> 14) & 3u) == 1u) {
            store(reg(b + 0x2080) + (index & 0xFF8u), value, "MI_FLUSH_DW post-sync");
          }
        } else if (op == 0x16) {
          uint32_t data = 0, mailbox = 0;
          (void)word(1, &data);
          const uint32_t select = (d >> 16) & 3u;
          if ((d & ((1u << 20) | (1u << 18))) != ((1u << 20) | (1u << 18)) || !mailbox_of(engine, select, &mailbox)) {
            violation("MI_SEMAPHORE_MBOX form or select");
          } else {
            bool waiting = false;
            engines_.with(engine, [&](FakeIntelGen6Engines::Engine& x) { waiting = x.semaphore_wait; });
            if (parked_[engine] && !waiting) {
              parked_[engine] = false;   // software ended the wait (RING_CTL bit 10): go on with the next command
            } else if (reg(mailbox) > data) {
              parked_[engine] = false;
              engines_.with(engine, [](FakeIntelGen6Engines::Engine& x) { x.semaphore_wait = false; });
            } else {
              if (!parked_[engine]) ++semaphore_waits_[engine];
              parked_[engine] = true;
              engines_.with(engine, [](FakeIntelGen6Engines::Engine& x) { x.semaphore_wait = true; });
              ring_headers_[engine].pop_back();   // seen again when it resumes
              stop = true;
            }
          }
        } else if (op == 0x31) {
          uint32_t address = 0;
          (void)word(1, &address);
          if (!run_batch(engine, address, (d & (1u << 8)) == 0)) {
            hung_[engine] = true;
            gt_.regs.poke(b + 0x74, address);   // ACTHD: inside the batch
            head = (head + 4 * n) % size;
            set_head(engine, head);
            return;
          }
        } else if (op == 0x20 || op == 0x21) {
          violation("MI_STORE_DATA_IMM/INDEX in a ring");
        } else {
          violation("unknown MI command in a ring: " + std::to_string(d));
        }
      } else if (client == 3 && (d >> 16) == 0x7A00) {
        n = (d & 0xFF) + 2;
        ring_headers_[engine].push_back(d);
        if (engine != 0) violation("PIPE_CONTROL off the render engine");
        pipe_control(start + head, n, pc_history, true);
      } else {
        violation("unknown command in a ring: " + std::to_string(d));
        break;
      }
      if (stop) break;
      if (!(client == 3 && (d >> 16) == 0x7A00)) pc_history[0] = pc_history[1] = pc_history[2] = 0;   // the preamble must come right before
      previous = d;
      head = (head + 4 * n) % size;
      set_head(engine, head);
    }
    set_head(engine, head);
  }

  FakeIntelGen6Gt& gt_;
  FakeIntelGen6Engines& engines_;
  FakeIntelGen6Irq& irq_;
  FakeIntelGen6Ggtt& ggtt_;
  std::recursive_mutex m_;
  bool running_ = false;
  uint32_t wake_ = 0;
  bool paused_[3] = {}, hung_[3] = {}, parked_[3] = {};
  bool lose_signals_ = false;
  std::set<uint32_t> hang_batches_;
  uint32_t ccid_ = 0, entered_page_ = 0, resets_ = 0;
  State state_;
  uint32_t interrupts_[3] = {}, semaphore_waits_[3] = {};
  std::vector<BatchRun> batches_;
  std::vector<Switch> switches_;
  std::vector<std::string> violations_;
  std::vector<uint32_t> state_commands_;
  std::vector<uint32_t> blit_commands_;
  uint32_t blits_ = 0;
  std::vector<uint32_t> ring_headers_[3];
};

}  // namespace drivertest
