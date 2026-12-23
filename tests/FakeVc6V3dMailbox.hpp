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

// Host tests only: the VideoCore mailbox registers and the firmware's clock tags behind them, as docs/Hardware/Broadcom/VideoCoreIV.md section 8 and
// VideoCoreVIandVII.md section 8 describe them: MAIL1_WRT (0x20) takes the message's bus address with channel 8 in its low four bits, MAIL1_STA
// (0x38) never reads FULL, the answer is the same word in MAIL0_RD (0x00) with MAIL0_STA (0x18) no longer EMPTY until it is read.
//
// The message: word 0 its size in bytes, word 1 the code (0 request, 0x80000000 done, 0x80000001 refused), then tags (id, value buffer bytes,
// request/response word with bit 31 set and the answer's length in the answer, values), ended by a 0 tag. Tags answered:
//   SET_CLOCK_STATE 0x00038001 (id, state; bit 0 on) -> id, state (bit 1 set for an unknown clock); GET_CLOCK_STATE 0x00030001;
//   GET_CLOCK_RATE 0x00030002 (id) -> id, rate; SET_CLOCK_RATE 0x00038002 (id, rate, skip turbo) -> id, rate.
// Any other tag refuses the whole message.
//
// Assumptions of this model: the firmware answers at once; only clock 5 (V3D) exists unless `clocks` says otherwise; `refuse` refuses every message,
// `silent` never answers (the receive times out); bus addresses are physical addresses plus `bus_offset`.
#pragma once
#include <stdint.h>
#include <set>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeVc6V3dMailbox {
 public:
  static constexpr uint64_t kRead = 0x00, kReadStatus = 0x18, kWrite = 0x20, kWriteStatus = 0x38;
  static constexpr uint32_t kEmpty = 1u << 30;

  explicit FakeVc6V3dMailbox(EventLog* log, uint64_t bus_offset = 0) : regs("mbox", 0x40, log), log_(log), bus_offset_(bus_offset) {
    regs.define(kReadStatus).reset_value(kEmpty);
    regs.define(kWriteStatus).reset_value(0);
    regs.define(kRead).on_read([this](uint64_t v) {
      regs.poke(kReadStatus, kEmpty);
      return v;
    });
    regs.define(kWrite).on_write([this](uint64_t v) {
      ++messages;
      if (silent) return;
      answer(static_cast<uint32_t>(v));
      regs.poke(kRead, v);
      regs.poke(kReadStatus, 0);
    });
  }

  RegisterModel regs;
  std::set<uint32_t> clocks{5};
  std::set<uint32_t> on;            // clocks switched on
  uint32_t rate = 500'000'000;
  bool refuse = false, silent = false;
  bool refuse_off = false;          // SET_CLOCK_STATE to off is refused
  uint32_t messages = 0, bad_messages = 0, switches = 0;

 private:
  void answer(uint32_t value) {
    const uint64_t bus = value & ~0xfull;
    if ((value & 0xf) != 8 || bus < bus_offset_) {
      ++bad_messages;
      return;
    }
    uint32_t* words = reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(bus - bus_offset_));
    const uint32_t size = words[0];
    if (size < 12 || size % 4 != 0 || size > 1024 || words[1] != 0) {
      ++bad_messages;
      return;
    }
    const uint32_t count = size / 4;
    bool ok = !refuse;
    uint32_t i = 2;
    while (ok && i < count && words[i] != 0) {
      if (i + 3 > count) {
        ok = false;
        break;
      }
      const uint32_t tag = words[i], bytes = words[i + 1];
      uint32_t* v = words + i + 3;
      if (bytes % 4 != 0 || i + 3 + bytes / 4 > count) {
        ok = false;
        break;
      }
      uint32_t answer_bytes = 0;
      if (tag == 0x00038001 && bytes >= 8) {
        const bool known = clocks.count(v[0]) != 0;
        const bool want = (v[1] & 1) != 0;
        if (!known) {
          v[1] = 2;
        } else if (!want && refuse_off) {
          v[1] = 1;   // stays on: the answer says so
        } else {
          if (want) on.insert(v[0]);
          else on.erase(v[0]);
          ++switches;
          if (log_) log_->add(std::string("firmware clock ") + std::to_string(v[0]) + (want ? " on" : " off"));
        }
        answer_bytes = 8;
      } else if (tag == 0x00030001 && bytes >= 8) {
        v[1] = clocks.count(v[0]) ? (on.count(v[0]) ? 1u : 0u) : 2u;
        answer_bytes = 8;
      } else if (tag == 0x00030002 && bytes >= 8) {
        v[1] = clocks.count(v[0]) ? rate : 0;
        answer_bytes = 8;
      } else if (tag == 0x00038002 && bytes >= 8) {
        if (clocks.count(v[0])) rate = v[1];
        v[1] = clocks.count(v[0]) ? rate : 0;
        answer_bytes = 8;
      } else {
        ok = false;
        break;
      }
      words[i + 2] = 0x80000000u | answer_bytes;
      i += 3 + bytes / 4;
    }
    words[1] = ok ? 0x80000000u : 0x80000001u;
  }

  EventLog* log_;
  uint64_t bus_offset_;
};

}  // namespace drivertest
