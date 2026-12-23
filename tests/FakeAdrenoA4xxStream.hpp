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

// A model of what the A4xx CP does with a user command buffer, for the user-side tests: it decodes the packet encodings of
// docs/Hardware/Qualcomm/AdrenoA4xx.md section 10 on its own (type 0 register writes, type 2 fillers, type 3 commands), keeps the register file
// (with CP_REG_RMW applied), an ordered log of every register write and every command, and the CP_LOAD_STATE4 loads decoded per section 11.
// Anything it cannot decode makes ok() false.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>

class FakeAdrenoA4xxStream {
 public:
  struct Write {
    uint32_t reg;
    uint32_t value;
  };
  struct Command {
    uint8_t opcode;
    std::vector<uint32_t> payload;
    uint32_t position;   // dword index of the header
    uint32_t write_index;   // writes logged before this command
  };
  struct LoadState {
    uint32_t dst_offset, source, block, units, type, ext_address;
    std::vector<uint32_t> data;
  };

  explicit FakeAdrenoA4xxStream(const std::vector<uint32_t>& words) { run(words); }
  template <typename List>
  static FakeAdrenoA4xxStream from(const List& list) {
    std::vector<uint32_t> words;
    for (uint64_t i = 0; i < list.count(); ++i) words.push_back(list[i]);
    return FakeAdrenoA4xxStream(words);
  }

  bool ok() const { return ok_; }
  bool has(uint32_t reg) const { return regs_.count(reg) != 0; }
  uint32_t reg(uint32_t reg) const {
    auto it = regs_.find(reg);
    return it == regs_.end() ? 0xdeadbeefu : it->second;
  }
  // How many times the register was written.
  uint32_t writes_of(uint32_t reg) const {
    uint32_t n = 0;
    for (const Write& w : writes_) n += w.reg == reg;
    return n;
  }
  // The index of the first write of `reg` in the log, or -1.
  int first_write(uint32_t reg) const {
    for (size_t i = 0; i < writes_.size(); ++i)
      if (writes_[i].reg == reg) return static_cast<int>(i);
    return -1;
  }
  const std::vector<Write>& writes() const { return writes_; }
  const std::vector<Command>& commands() const { return commands_; }
  std::vector<Command> commands_of(uint8_t opcode) const {
    std::vector<Command> out;
    for (const Command& c : commands_)
      if (c.opcode == opcode) out.push_back(c);
    return out;
  }
  const std::vector<LoadState>& loads() const { return loads_; }
  uint32_t type0_packets() const { return type0_packets_; }

 private:
  void run(const std::vector<uint32_t>& words) {
    size_t i = 0;
    while (i < words.size()) {
      const uint32_t h = words[i];
      const uint32_t type = h >> 30;
      if (type == 0) {
        const uint32_t count = ((h >> 16) & 0x3fff) + 1;
        const uint32_t base = h & 0x7fff;
        const bool same = (h >> 15) & 1;
        if (i + 1 + count > words.size()) return fail();
        for (uint32_t k = 0; k < count; ++k) apply(same ? base : base + k, words[i + 1 + k]);
        ++type0_packets_;
        i += 1 + count;
      } else if (type == 2) {
        if (h != 0x80000000u) return fail();
        ++i;
      } else if (type == 3) {
        const uint32_t count = ((h >> 16) & 0x3fff) + 1;
        const uint8_t opcode = (h >> 8) & 0x7f;
        if ((h & 0xff) != 0 || i + 1 + count > words.size()) return fail();
        Command c{opcode, std::vector<uint32_t>(words.begin() + i + 1, words.begin() + i + 1 + count), static_cast<uint32_t>(i),
                  static_cast<uint32_t>(writes_.size())};
        command(c);
        commands_.push_back(c);
        i += 1 + count;
      } else {
        return fail();
      }
    }
  }
  void apply(uint32_t reg, uint32_t value) {
    regs_[reg] = value;
    writes_.push_back({reg, value});
  }
  void command(const Command& c) {
    switch (c.opcode) {
      case 0x21:   // CP_REG_RMW
        if (c.payload.size() != 3) return fail();
        regs_[c.payload[0] & 0x3ffff] = (reg_or_zero(c.payload[0] & 0x3ffff) & c.payload[1]) | c.payload[2];
        return;
      case 0x30: {   // CP_LOAD_STATE4
        if (c.payload.size() < 2) return fail();
        LoadState s;
        s.dst_offset = c.payload[0] & 0x3fff;
        s.source = (c.payload[0] >> 16) & 3;
        s.block = (c.payload[0] >> 18) & 0xf;
        s.units = c.payload[0] >> 22;
        s.type = c.payload[1] & 3;
        s.ext_address = c.payload[1] & ~3u;
        s.data.assign(c.payload.begin() + 2, c.payload.end());
        if (s.source == 2 && !s.data.empty()) return fail();
        if (s.source == 0 && s.data.empty()) return fail();
        loads_.push_back(s);
        return;
      }
      case 0x74:   // CP_WIDE_REG_WRITE
        if (c.payload.size() != 2) return fail();
        apply(c.payload[0], c.payload[1]);
        return;
      default: return;
    }
  }
  uint32_t reg_or_zero(uint32_t r) const {
    auto it = regs_.find(r);
    return it == regs_.end() ? 0 : it->second;
  }
  void fail() { ok_ = false; }

  bool ok_ = true;
  std::map<uint32_t, uint32_t> regs_;
  std::vector<Write> writes_;
  std::vector<Command> commands_;
  std::vector<LoadState> loads_;
  uint32_t type0_packets_ = 0;
};
