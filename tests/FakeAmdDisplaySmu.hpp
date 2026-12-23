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

// A model of the SMU end of the display clock mailboxes (DisplayCore.md 15.1, Dcn60.md 5.1) on a RegisterModel: on each write of the
// message register it records the message and the argument registers as they are at that moment, asks `answer` for the response code
// and the returned value, and writes the value into the first argument register and then the response. The response starts at 1 (the
// previous message finished) unless `idle_response` says otherwise.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "RegisterModel.hpp"

struct FakeAmdDisplaySmu {
  struct Message {
    uint32_t id;
    uint32_t args[4];
  };
  struct Reply {
    uint32_t response = 1;
    uint32_t value = 0;
  };

  FakeAmdDisplaySmu(drivertest::RegisterModel& mmio, hardware::amd_display::SmuMailboxKind kind, uint32_t idle_response = 1)
      : mmio_(mmio), probe_(mmio, time_, kind) {
    mmio_.poke(probe_.response_offset(), idle_response);
    mmio_.define(probe_.message_offset()).on_write([this](uint64_t value) {
      Message message{uint32_t(value), {}};
      const uint32_t count = probe_.kind() == hardware::amd_display::SmuMailboxKind::Dalsmc ? 4 : 1;
      for (uint32_t i = 0; i < count; ++i) message.args[i] = uint32_t(mmio_.peek(probe_.argument_offset(i)));
      seen.push_back(message);
      const Reply reply = answer ? answer(message) : Reply{};
      mmio_.poke(probe_.argument_offset(0), reply.value);
      mmio_.poke(probe_.response_offset(), reply.response);
    });
  }

  std::vector<Message> seen;
  std::function<Reply(const Message&)> answer;

 private:
  struct NoTime : hardware::driver::ITimeSource {
    uint64_t now_us() const override { return 0; }
    void delay_us(uint64_t) override {}
  };
  drivertest::RegisterModel& mmio_;
  NoTime time_;
  hardware::amd_display::AmdDisplaySmuMailbox probe_;   // only for the register offsets of the kind
};
