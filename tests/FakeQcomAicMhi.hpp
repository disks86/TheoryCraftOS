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

// A model of the device side of the Cloud AI 100's MHI interface, written from docs/Hardware/Qualcomm/CloudAi100.md (5.1-5.4, 6.2, 6.3, 7.3-7.6, 8.2,
// 10.1): the 4 KiB MHI register block with its BHI and BHIe blocks, the reset and READY behaviour, the M0 transition, the event ring the device writes,
// the command ring it executes, the transfer rings it consumes and fills, BHI and BHIe image loads and the SoC reset. It reads and writes host memory
// through the bus addresses the driver programs (tests/DmaArena.hpp memory is mapped 1:1).
//
// Assumptions of this model (the document leaves them open; each is a switch or a constant here):
// - Register layout: CHDBOFF 0x400, ERDBOFF 0x800, BHIOFF 0x300, BHIEOFF 0x900 (the document gives only the rules the offsets obey).
// - MHICTRL.RESET clears after `reset_reads` reads of MHICTRL; the reset sets INTVEC to `intvec_after_reset` (the document says only that the device
//   clears it), the state to RESET and READY to 1.
// - A STATE_CHANGE(M0) event follows the M0 request at once when READY is 1 and the three context addresses are programmed; then an EE event for a
//   pending environment change (after a BHI load, `ee_after_load`).
// - The TX_EVENT for a host-to-device message carries the last element's length; for a receive buffer the bytes written, EOT, or OVERFLOW (and the
//   buffer's length) when the message is larger.
// - When MHICTRL.RESET completes, the device forgets its event, command and channel ring positions and its pending events (they are read
//   from the contexts again at the next M0 request).
// - After SOC_RESET_REQ, BHI_EXECENV reads all-ones `reset_dead_reads` times, then `ee_after_reset` (PBL), with READY set again.
// - Thread-safe: one recursive mutex around every register hook and public device action (tests/QcomAicMhiThreadTest.cpp drives it from several threads).
#pragma once
#include <stdint.h>
#include <string.h>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "RegisterModel.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace drivertest {

class FakeQcomAicMhi {
 public:
  static constexpr uint32_t kChdbOff = 0x400, kErdbOff = 0x800, kBhiOff = 0x300, kBhieOff = 0x900;
  // 5.1, 5.2, 5.3 offsets (written out here from the document, not taken from the driver's generated header).
  static constexpr uint32_t kMhiCfg = 0x10, kChdbOffReg = 0x18, kErdbOffReg = 0x20, kBhiOffReg = 0x28, kBhieOffReg = 0x2c, kMhiCtrl = 0x38,
                            kMhiStatus = 0x48, kCcabap = 0x58, kEcabap = 0x60, kCrcbap = 0x68, kCrdb = 0x70, kCtrlBase = 0x80, kCtrlLimit = 0x88,
                            kDataBase = 0x98, kDataLimit = 0xa0, kSocReset = 0xb0, kSocHwVersion = 0x224, kQtimerLow = 0xa28, kQtimerHigh = 0xa2c;
  static constexpr uint32_t kBhiImgAddrLow = 0x08, kBhiImgAddrHigh = 0x0c, kBhiImgSize = 0x10, kBhiImgTxDb = 0x18, kBhiIntVec = 0x20,
                            kBhiExecEnv = 0x28, kBhiStatus = 0x2c, kBhiErrCode = 0x30, kBhiErrDbg1 = 0x34, kBhiErrDbg2 = 0x38, kBhiErrDbg3 = 0x3c,
                            kBhiSerial = 0x40;
  static constexpr uint32_t kBhieTxVecAddrLow = 0x2c, kBhieTxVecAddrHigh = 0x30, kBhieTxVecSize = 0x34, kBhieTxVecDb = 0x3c, kBhieTxVecStatus = 0x44;
  static constexpr uint32_t kBhieRxVecAddrLow = 0x60, kBhieRxVecAddrHigh = 0x64, kBhieRxVecSize = 0x68, kBhieRxVecDb = 0x70, kBhieRxVecStatus = 0x78;

  struct Posted {   // a receive buffer the host posted on a device-to-host channel
    uint64_t element;
    uint64_t buffer;
    uint32_t bytes;
  };
  struct Channel {
    uint64_t rp = 0;            // the device's read pointer into the transfer ring
    std::deque<Posted> posted;
    std::vector<uint8_t> partial;   // a host-to-device message whose CHAIN has not ended yet
    uint32_t partial_elements = 0;
    std::vector<uint32_t> message_elements;   // the element count of every complete host-to-device message, in order
  };

  // --- switches
  uint32_t reset_reads = 2;
  uint32_t intvec_after_reset = 0x1f;
  bool send_m0 = true;                 // answer the M0 request with STATE_CHANGE(M0)
  uint8_t ee_after_load = 1;           // SBL
  uint32_t bhi_result = 2;             // BHI_STATUS 31:30 after a load (0: never finishes)
  uint32_t bhie_result = 2;
  // 8.6: a host write of MHISTATE = SYS_ERR sends the device to RDDM (with rddm_on_force), where it writes `rddm_image` through the receive
  // vector (when one was programmed) and reports `rddm_result` in RXVECSTATUS (0: never).
  bool rddm_on_force = true;
  uint32_t rddm_result = 2;
  std::vector<uint8_t> rddm_image;
  uint8_t command_code = 1;            // SUCCESS
  bool bad_command_pointer = false;    // report the completion of an element outside the command ring
  uint32_t reset_dead_reads = 3;
  uint8_t ee_after_reset = 0;          // PBL
  uint32_t qtimer_high_moves = 0;      // the high word changes between the first two reads this many times
  uint64_t qtimer = 0x0000'0002'ffff'fff0ull;
  bool deliver_before_completion = false;   // on_message runs before the TX_EVENT of the message is written (an answer overtakes the completion)
  bool stalled[128] = {};                    // the device ignores this channel's doorbell until resume()

  // --- what happened
  std::vector<std::string> violations;
  std::vector<std::vector<uint8_t>> images;    // every BHI/BHIe image the device took
  std::vector<uint32_t> sessions;              // BHI_IMGTXDB / BHIE_TXVECDB values
  std::vector<uint64_t> wake_writes;           // values of the wake doorbell
  std::vector<uint32_t> commands;              // dword1 of every command executed
  uint32_t soc_resets = 0;
  uint32_t mhi_resets = 0;                     // MHICTRL.RESET completions
  uint32_t rx_vectors = 0;                     // BHIE_RXVECDB writes
  uint32_t rddm_writes = 0;                    // RAM dumps written through the receive vector
  uint32_t forced_sys_errs = 0;                // MHISTATE = SYS_ERR written by the host
  std::function<void(uint32_t channel, const std::vector<uint8_t>& message)> on_message;   // a complete host-to-device message
  std::function<void(uint32_t channel)> on_posted;   // the host posted a receive buffer on a device-to-host channel
  Channel channels[128];

  explicit FakeQcomAicMhi(EventLog* log = nullptr) : regs("mhi", 4096, log) {
    regs.define(0x000).reset_value(0x1000).read_only();   // MHIREGLEN
    regs.define(0x008).reset_value(0x01000000).read_only();
    regs.define(kMhiCfg).reset_value(0x00008080u);         // NCH 128, NHWCH 128
    regs.define(kChdbOffReg).reset_value(kChdbOff).read_only();
    regs.define(kErdbOffReg).reset_value(kErdbOff).read_only();
    regs.define(kBhiOffReg).reset_value(kBhiOff).read_only();
    regs.define(kBhieOffReg).reset_value(kBhieOff).read_only();
    regs.define(0x030).reset_value(0xa00).read_only();
    regs.define(kMhiCtrl).on_write([this](uint64_t v) { mhictrl_written(static_cast<uint32_t>(v)); }).on_read([this](uint64_t v) {
      return mhictrl_read(v);
    });
    regs.define(kMhiStatus).reset_value(1).read_only();     // READY, state RESET
    for (uint32_t off : {kCcabap, kEcabap, kCrcbap, kCtrlBase, kCtrlLimit, kDataBase, kDataLimit}) {
      regs.define(off);
      regs.define(off + 4);
    }
    regs.define(kCrdb + 4);
    regs.define(kCrdb).on_write([this](uint64_t v) { command_doorbell(combine(kCrdb, v)); });
    regs.define(kSocReset).on_write([this](uint64_t v) {
      if (v & 1) soc_reset();
    });
    regs.define(kSocHwVersion).on_read([this](uint64_t v) {
      violations.push_back("SOC_HW_VERSION read (16.1)");
      return v;
    });
    regs.define(kQtimerLow).on_read([this](uint64_t) { return qtimer & 0xffffffffu; });
    regs.define(kQtimerHigh).on_read([this](uint64_t) {
      const uint64_t value = qtimer >> 32;
      if (qtimer_high_moves > 0) {
        --qtimer_high_moves;
        qtimer += uint64_t{1} << 32;
      }
      return value;
    });
    // BHI.
    for (uint32_t off = 0; off < 0xc8; off += 4) regs.define(kBhiOff + off);
    regs.define(kBhiOff + kBhiImgTxDb).on_write([this](uint64_t v) { bhi_doorbell(static_cast<uint32_t>(v)); });
    regs.define(kBhiOff + kBhiExecEnv).reset_value(0).on_read([this](uint64_t v) { return execenv_read(v); });
    regs.define(kBhiOff + kBhiSerial).reset_value(0x5e71a1u);
    regs.define(kBhiOff + kBhiErrCode).reset_value(0xe1);
    regs.define(kBhiOff + kBhiErrDbg1).reset_value(0xd1);
    regs.define(kBhiOff + kBhiErrDbg2).reset_value(0xd2);
    regs.define(kBhiOff + kBhiErrDbg3).reset_value(0xd3);
    // BHIe.
    for (uint32_t off = 0; off < 0x7c; off += 4) regs.define(kBhieOff + off);
    regs.define(kBhieOff + kBhieTxVecDb).on_write([this](uint64_t v) { bhie_doorbell(static_cast<uint32_t>(v)); });
    regs.define(kBhieOff + kBhieRxVecDb).on_write([this](uint64_t v) { rx_doorbell(static_cast<uint32_t>(v)); });
    // 8.6 step 1: the receive registers come up with undefined values.
    for (uint32_t off = kBhieRxVecAddrLow; off <= kBhieRxVecStatus; off += 4) regs.poke(kBhieOff + off, 0xdead0000u | off);
    // Doorbells.
    for (uint32_t n = 0; n < 128; ++n) {
      regs.define(kChdbOff + 8 * n + 4);
      regs.define(kChdbOff + 8 * n).on_write([this, n](uint64_t v) { channel_doorbell(n, combine(kChdbOff + 8 * n, v)); });
    }
    regs.define(kErdbOff + 4);
    regs.define(kErdbOff).on_write([this](uint64_t v) { event_doorbell(combine(kErdbOff, v)); });
  }

  RegisterModel regs;

  // --- the device's state, for tests
  void set_exec_env(uint8_t ee) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    ee_ = ee;
    regs.poke(kBhiOff + kBhiExecEnv, ee);
  }
  uint8_t exec_env() const { return ee_; }
  void set_state(uint8_t state, bool ready = true, bool syserr = false) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs.poke(kMhiStatus, (uint64_t{state} << 8) | (syserr ? 4u : 0u) | (ready ? 1u : 0u));
  }
  uint8_t state() const { return static_cast<uint8_t>(regs.peek(kMhiStatus) >> 8); }
  // An environment change the device reports at the next opportunity (now if in M0).
  void change_exec_env(uint8_t ee) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    set_exec_env(ee);
    if (state() == 2) {
      emit(0, ee, 0x40, 0, 0);
    } else {
      pending_ee_ = ee;
      has_pending_ee_ = true;
    }
  }
  void emit_state_change(uint8_t state) { emit(0, state, 0x20, 0, 0); }
  // Writes one event element into the event ring (or holds it back while the ring is full).
  void emit(uint64_t ptr, uint8_t code, uint8_t type, uint8_t channel, uint16_t length) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    backlog_.push_back(Element{ptr, (uint32_t{code} << 24) | length, (uint32_t{channel} << 24) | (uint32_t{type} << 16)});
    flush_events();
  }
  // The device sends `message` on device-to-host channel `channel` into the next posted buffer. False if none is posted.
  bool send(uint32_t channel, const std::vector<uint8_t>& message) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    Channel& c = channels[channel];
    if (c.posted.empty()) return false;
    const Posted p = c.posted.front();
    c.posted.pop_front();
    const uint32_t n = static_cast<uint32_t>(message.size() < p.bytes ? message.size() : p.bytes);
    if (n != 0) memcpy(hardware::driver::dma_pointer(p.buffer), message.data(), n);   // an empty message has no data pointer
    emit(p.element, message.size() > p.bytes ? 0x3 : 0x2, 0x22, static_cast<uint8_t>(channel), static_cast<uint16_t>(n));
    return true;
  }
  // A stalled channel goes back to work: everything queued since the stall is consumed.
  void resume(uint32_t channel) {
    stalled[channel] = false;
    const uint64_t cctx = reg64(kCcabap);
    if (cctx) channel_doorbell(channel, context_qword(cctx, channel, 36));
  }
  uint64_t event_ring_device_rp() const { return event_rp_; }
  uint32_t context_word(uint64_t base, uint32_t index, uint32_t offset) const {
    return load_word(base + uint64_t{index} * 44 + offset);
  }
  uint64_t context_qword(uint64_t base, uint32_t index, uint32_t offset) const {
    return context_word(base, index, offset) | (uint64_t{context_word(base, index, offset + 4)} << 32);
  }
  uint64_t reg64(uint32_t low) const { return regs.peek(low) | (regs.peek(low + 4) << 32); }
  uint32_t channel_state(uint32_t channel) const { return context_word(reg64(kCcabap), channel, 0) & 0xff; }

 private:
  struct Element {
    uint64_t ptr;
    uint32_t dword0, dword1;
  };

  uint64_t combine(uint32_t low_offset, uint64_t low) {
    // 6.2: the high half must have been written just before the low half.
    const std::vector<RegisterModel::Write> all = regs.writes();
    if (all.size() < 2 || all[all.size() - 2].offset != low_offset + 4) violations.push_back("doorbell " + std::to_string(low_offset) + ": low half without the high half first");
    return (regs.peek(low_offset + 4) << 32) | (low & 0xffffffffu);
  }
  // Shared memory as the bus sees it: aligned 32-bit words, each one atomic (the host reads them with SharedWords, which is atomic too), so a
  // device write the host polls for is ordered and is not a data race under ThreadSanitizer. Every address here is 4-byte aligned (rings and
  // contexts are, and the context fields lie on 4-byte offsets).
  static uint32_t* word_at(uint64_t address) { return reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(address)); }
  static uint32_t load_word(uint64_t address) { return __atomic_load_n(word_at(address), __ATOMIC_ACQUIRE); }
  static void write_memory32(uint64_t address, uint32_t value) { __atomic_store_n(word_at(address), value, __ATOMIC_RELEASE); }
  static void write_memory64(uint64_t address, uint64_t value) {
    write_memory32(address, static_cast<uint32_t>(value));
    write_memory32(address + 4, static_cast<uint32_t>(value >> 32));
  }
  static uint64_t read_memory64(uint64_t address) { return load_word(address) | (uint64_t{load_word(address + 4)} << 32); }
  static uint32_t read_memory32(uint64_t address) { return load_word(address); }

  uint64_t mhictrl_read(uint64_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if ((value & 2u) && resetting_) {
      if (reset_left_ == 0) {
        value &= ~uint64_t{2};
        regs.poke(kMhiCtrl, value);
        resetting_ = false;
        set_state(0, true, false);
        regs.poke(kBhiOff + kBhiIntVec, intvec_after_reset);
        // The device forgets its ring positions and channels: the next M0 reads them from the contexts again.
        command_rp_ = 0;
        event_rp_ = 0;
        backlog_.clear();
        for (Channel& c : channels) c = Channel{};
        ++mhi_resets;
      } else {
        --reset_left_;
      }
    }
    return value;
  }
  void mhictrl_written(uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (value & 2u) {
      resetting_ = true;
      reset_left_ = reset_reads;
      return;
    }
    const uint8_t requested = static_cast<uint8_t>(value >> 8);
    if (requested == 0xff) {
      ++forced_sys_errs;
      if (rddm_on_force) enter_rddm();
      return;
    }
    if (requested == 2 && state() != 2) {
      if (!(regs.peek(kMhiStatus) & 1u)) {
        violations.push_back("M0 requested before READY");
        return;
      }
      if (reg64(kCcabap) == 0 || reg64(kEcabap) == 0 || reg64(kCrcbap) == 0) {
        violations.push_back("M0 requested before the context addresses");
        return;
      }
      if (reg64(kCtrlLimit) != 0xffff'ffff'ffff'fffeull || reg64(kDataLimit) != 0xffff'ffff'ffff'fffeull) violations.push_back("address window not 0 to ~0 - 1");
      // The device's own pointers start at the bases the contexts give.
      event_rp_ = context_qword(reg64(kEcabap), 0, 12);
      if (command_rp_ == 0) command_rp_ = context_qword(reg64(kCrcbap), 0, 12);
      if (!send_m0) return;
      set_state(2);
      emit(0, 2, 0x20, 0, 0);
      if (has_pending_ee_) {
        has_pending_ee_ = false;
        emit(0, pending_ee_, 0x40, 0, 0);
      }
    }
  }
  uint64_t execenv_read(uint64_t) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (dead_reads_ > 0) {
      --dead_reads_;
      if (dead_reads_ == 0) set_state(0, true);   // back from the reset: READY
      return 0xffffffffu;   // (the model stores what a read hook returns: ee_ keeps the environment)
    }
    return ee_;
  }
  void soc_reset() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    ++soc_resets;
    dead_reads_ = reset_dead_reads;
    set_state(0, false);
    event_rp_ = command_rp_ = 0;
    for (Channel& c : channels) c = Channel{};
    backlog_.clear();
    has_pending_ee_ = false;
    ee_ = ee_after_reset;
    if (dead_reads_ == 0) set_state(0, true);
  }

  // --- the event ring: the device writes at event_rp_ while it is not the host's write pointer (ctx.wp).
  void flush_events() {
    const uint64_t ctx = reg64(kEcabap);
    if (ctx == 0 || event_rp_ == 0) return;
    const uint64_t base = context_qword(ctx, 0, 12), len = context_qword(ctx, 0, 20);
    while (!backlog_.empty()) {
      const uint64_t wp = context_qword(ctx, 0, 36);
      if (event_rp_ == wp) return;   // full: wait for the host to give elements back
      const Element e = backlog_.front();
      backlog_.pop_front();
      write_memory64(event_rp_, e.ptr);
      write_memory32(event_rp_ + 8, e.dword0);
      write_memory32(event_rp_ + 12, e.dword1);
      event_rp_ = event_rp_ + 16 == base + len ? base : event_rp_ + 16;
      write_memory64(ctx + 28, event_rp_);
    }
  }
  void event_doorbell(uint64_t wp) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint64_t ctx = reg64(kEcabap);
    if (ctx && wp != context_qword(ctx, 0, 36)) violations.push_back("event doorbell value differs from the context's wp");
    flush_events();
  }

  // --- the command ring
  void command_doorbell(uint64_t wp) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint64_t ctx = reg64(kCrcbap);
    if (!ctx || state() != 2) {
      violations.push_back("command doorbell outside M0");
      return;
    }
    if (wp != context_qword(ctx, 0, 36)) violations.push_back("command doorbell value differs from the context's wp");
    const uint64_t base = context_qword(ctx, 0, 12), len = context_qword(ctx, 0, 20);
    if (command_rp_ == 0) command_rp_ = base;
    while (command_rp_ != wp) {
      const uint64_t element = command_rp_;
      const uint32_t dword1 = read_memory32(element + 12);
      commands.push_back(dword1);
      const uint32_t type = (dword1 >> 16) & 0xff, channel = dword1 >> 24;
      uint8_t code = command_code;
      if (type == 18 || type == 17 || type == 16) {
        const uint64_t cctx = reg64(kCcabap);
        const uint32_t chcfg = context_word(cctx, channel, 0);
        if (type == 18) {
          const uint64_t rbase = context_qword(cctx, channel, 12), rlen = context_qword(cctx, channel, 20);
          if ((chcfg & 0xff) != 1) violations.push_back("START of channel " + std::to_string(channel) + " not ENABLED");
          if (((chcfg >> 8) & 3) != 2) violations.push_back("START of channel " + std::to_string(channel) + " with burst mode not disabled");
          if (rlen == 0 || (rbase & (rlen - 1)) != 0) violations.push_back("channel " + std::to_string(channel) + " ring not aligned to its length");
          if (context_qword(cctx, channel, 28) != rbase || context_qword(cctx, channel, 36) != rbase) violations.push_back("channel ring pointers not at the base");
          if (context_word(cctx, channel, 4) != ((channel & 1) ? 2u : 1u)) violations.push_back("channel " + std::to_string(channel) + " wrong chtype");
          channels[channel] = Channel{};
          channels[channel].rp = rbase;
          if (code == 1) write_memory32(cctx + uint64_t{channel} * 44, (chcfg & ~0xffu) | 2u);   // RUNNING
        } else if (type == 17) {
          if (code == 1) write_memory32(cctx + uint64_t{channel} * 44, (chcfg & ~0xffu) | 4u);   // STOP
        } else if (code == 1) {
          channels[channel] = Channel{};
          write_memory32(cctx + uint64_t{channel} * 44, chcfg & ~0xffu);   // DISABLED
        }
      }
      command_rp_ = command_rp_ + 16 == base + len ? base : command_rp_ + 16;
      write_memory64(ctx + 28, command_rp_);
      emit(bad_command_pointer ? base + len + 16 : element, code, 0x21, 0, 0);
    }
  }

  // --- the transfer rings
  void channel_doorbell(uint32_t n, uint64_t wp) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (n == 127) {
      wake_writes.push_back(wp);
      return;
    }
    const uint64_t cctx = reg64(kCcabap);
    if (!cctx) return;
    if (stalled[n]) return;   // the device does not look at the ring now (resume() picks it up)
    if ((context_word(cctx, n, 0) & 0xff) != 2) {
      violations.push_back("doorbell of channel " + std::to_string(n) + " that is not running");
      return;
    }
    if (wp != context_qword(cctx, n, 36)) violations.push_back("channel " + std::to_string(n) + " doorbell value differs from the context's wp");
    const uint64_t base = context_qword(cctx, n, 12), len = context_qword(cctx, n, 20);
    Channel& c = channels[n];
    while (c.rp != wp) {
      const uint64_t element = c.rp;
      const uint64_t buffer = read_memory64(element);
      const uint32_t dword0 = read_memory32(element + 8), dword1 = read_memory32(element + 12);
      if (((dword1 >> 16) & 0xff) != 2) violations.push_back("channel " + std::to_string(n) + ": element is not a TRE");
      const uint32_t bytes = dword0 & 0xffff;
      c.rp = c.rp + 16 == base + len ? base : c.rp + 16;
      write_memory64(cctx + uint64_t{n} * 44 + 28, c.rp);
      if (n & 1) {   // device to host: a receive buffer
        if (!(dword1 & (1u << 9)) || (dword1 & (1u << 10)) || (dword1 & 1u)) violations.push_back("receive buffer without IEOT, or with BEI/CHAIN");
        c.posted.push_back(Posted{element, buffer, bytes});
        if (on_posted) on_posted(n);
        continue;
      }
      const uint8_t* data = hardware::driver::dma_pointer(buffer);
      c.partial.insert(c.partial.end(), data, data + bytes);
      ++c.partial_elements;
      if (dword1 & 1u) {
        if (dword1 & (1u << 9)) violations.push_back("chained element with IEOT");
        continue;
      }
      if (!(dword1 & (1u << 9))) violations.push_back("last element of a message without IEOT");
      std::vector<uint8_t> message;
      message.swap(c.partial);
      c.message_elements.push_back(c.partial_elements);
      c.partial_elements = 0;
      if (deliver_before_completion) {
        // The device's answer reaches the event ring ahead of the completion of the message it answers.
        if (on_message) on_message(n, message);
        emit(element, 0x2, 0x22, static_cast<uint8_t>(n), static_cast<uint16_t>(bytes));
        continue;
      }
      emit(element, 0x2, 0x22, static_cast<uint8_t>(n), static_cast<uint16_t>(bytes));
      if (on_message) on_message(n, message);
    }
  }

  // --- BHI and BHIe
  void bhi_doorbell(uint32_t session) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    sessions.push_back(session);
    if (session == 0 || (session & ~0x3fffffffu)) violations.push_back("BHI session ID zero or wider than 30 bits");
    if (regs.peek(kBhiOff + kBhiStatus) != 0) violations.push_back("BHI_STATUS not cleared before the load");
    const uint64_t address = regs.peek(kBhiOff + kBhiImgAddrLow) | (regs.peek(kBhiOff + kBhiImgAddrHigh) << 32);
    const uint32_t size = static_cast<uint32_t>(regs.peek(kBhiOff + kBhiImgSize));
    const uint8_t* data = hardware::driver::dma_pointer(address);
    images.emplace_back(data, data + size);
    if (bhi_result == 0) return;
    regs.poke(kBhiOff + kBhiStatus, uint64_t{bhi_result} << 30);
    if (bhi_result == 2) {
      set_exec_env(ee_after_load);
      pending_ee_ = ee_after_load;
      has_pending_ee_ = true;
    }
  }
  void rx_doorbell(uint32_t sequence) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (sequence == 0) return;   // 8.6 step 1 clears the doorbell with the rest of the receive registers: not a request
    ++rx_vectors;
    if (sequence & ~0x3fffffffu) violations.push_back("BHIe RX sequence number wider than 30 bits");
    const uint32_t size = static_cast<uint32_t>(regs.peek(kBhieOff + kBhieRxVecSize));
    if (size == 0 || size % 16) violations.push_back("BHIe RX vector table size not a multiple of 16");
  }

 public:
  // The device fails into RDDM (14.2): EE 3, SYS_ERR, and the RAM dump through the receive vector the host programmed.
  void enter_rddm() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    set_exec_env(3);
    set_state(0xff, true, true);
    if (rx_vectors == 0 || rddm_result == 0) return;
    const uint64_t table = regs.peek(kBhieOff + kBhieRxVecAddrLow) | (regs.peek(kBhieOff + kBhieRxVecAddrHigh) << 32);
    const uint32_t size = static_cast<uint32_t>(regs.peek(kBhieOff + kBhieRxVecSize));
    size_t at_image = 0;
    for (uint32_t at = 0; at + 16 <= size; at += 16) {
      const uint64_t address = read_memory64(table + at), bytes = read_memory64(table + at + 8);
      uint8_t* data = hardware::driver::dma_pointer(address);
      for (uint64_t i = 0; i < bytes; ++i, ++at_image) data[i] = at_image < rddm_image.size() ? rddm_image[at_image] : 0;
    }
    ++rddm_writes;
    regs.poke(kBhieOff + kBhieRxVecStatus, (uint64_t{rddm_result} << 30) | (regs.peek(kBhieOff + kBhieRxVecDb) & 0x3fffffffu));
  }

 private:
  void bhie_doorbell(uint32_t sequence) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    sessions.push_back(sequence);
    if (sequence == 0 || (sequence & ~0x3fffffffu)) violations.push_back("BHIe sequence number zero or wider than 30 bits");
    const uint64_t table = regs.peek(kBhieOff + kBhieTxVecAddrLow) | (regs.peek(kBhieOff + kBhieTxVecAddrHigh) << 32);
    const uint32_t size = static_cast<uint32_t>(regs.peek(kBhieOff + kBhieTxVecSize));
    if (size == 0 || size % 16) violations.push_back("BHIe vector table size not a multiple of 16");
    std::vector<uint8_t> image;
    for (uint32_t at = 0; at + 16 <= size; at += 16) {
      const uint64_t address = read_memory64(table + at), bytes = read_memory64(table + at + 8);
      const uint8_t* data = hardware::driver::dma_pointer(address);
      image.insert(image.end(), data, data + bytes);
    }
    images.push_back(image);
    if (bhie_result == 0) return;
    regs.poke(kBhieOff + kBhieTxVecStatus, (uint64_t{bhie_result} << 30) | (sequence & 0x3fffffffu));
    if (bhie_result == 2) {
      set_exec_env(ee_after_load);
      pending_ee_ = ee_after_load;
      has_pending_ee_ = true;
    }
  }

  // Thread-safe: every register hook and every public device action takes this (the handlers and on_message/on_posted run with it held, so they
  // may call send() and the rest again).
  mutable std::recursive_mutex mutex_;
  uint8_t ee_ = 0;
  bool resetting_ = false;
  uint32_t reset_left_ = 0;
  uint32_t dead_reads_ = 0;
  uint64_t event_rp_ = 0;
  uint64_t command_rp_ = 0;
  uint8_t pending_ee_ = 0;
  bool has_pending_ee_ = false;
  std::deque<Element> backlog_;
};

}  // namespace drivertest
