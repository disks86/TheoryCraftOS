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

#pragma once
// The whole tile array for tests of the NPU compiler: it takes the bytes of a PDI and of a run's instructions, as the NPU's firmware does, applies them to
// registers, and lets the cores, DMA engines, locks and streams run cycle by cycle. Nothing is shared with the code that wrote those bytes; a register nobody
// should write, a stream that leads nowhere or a malformed file is an error.
#include <deque>
#include <map>
#include <memory>
#include "AieCoreSimulator.hpp"

namespace aie_sim {

// Host memory as the array sees it.
struct HostMemory {
  virtual ~HostMemory() = default;
  // `size` bytes at a device address, or null.
  virtual uint8_t* at(uint64_t address, uint64_t size) = 0;
};

class Array {
 public:
  static constexpr uint32_t kColumns = 8, kRowCount = 6;
  std::string error;
  uint64_t cycles = 0;

  Array() { reset(); }
  void reset() {
    tiles_.clear();
    for (uint32_t i = 0; i < kColumns * kRowCount; ++i) tiles_.push_back(std::make_unique<Tile>());
    channels_.clear();
    tokens_.clear();
    error.clear();
  }

  bool load_pdi(const uint8_t* data, size_t size) {
    const auto word = [&](size_t at) { uint32_t v = 0; if (at + 4 <= size) std::memcpy(&v, data + at, 4); else fail("PDI too short"); return v; };
    const auto sum = [&](size_t from, size_t at) { uint32_t s = 0; for (size_t i = from; i < at; i += 4) s += word(i); if (word(at) != ~s) fail("PDI checksum"); };
    if (size < 0x164 || word(4) != 0x11223344 || word(0x38) != 0x50504449 || word(0x28) != 0x14CA8093) return fail("not a PDI"), false;
    sum(0x10, 0x8C);
    const size_t image = word(0x18) * 4, partition = word(0x20) * 4;
    if (image > size || partition > size) return fail("PDI header"), false;
    sum(image, image + 0x3C);
    sum(partition, partition + 0x7C);
    const size_t start = word(partition + 0x20) * 4, words = word(partition + 8);
    if (!error.empty() || start + words * 4 != size || word(start) != 4 || word(start + 4) != 0x004F4443) return fail("PDI partition"), false;
    sum(start, start + 16);
    size_t at = start + 20;
    const size_t end = at + size_t{word(start + 12)} * 4;
    if (end > size || end != start + size_t{word(partition + 4)} * 4 || size - end >= 16) return fail("CDO length"), false;
    for (size_t i = end; i < size; i += 4)
      if (word(i) != 0) return fail("the padding is not empty"), false;
    while (at < end && error.empty()) {
      const uint32_t command = word(at);
      uint32_t count = command >> 16 & 0xFF;
      at += 4;
      if (count == 0xFF) count = word(at), at += 4;
      if (at + size_t{count} * 4 > end) return fail("CDO command runs over the end"), false;
      switch (command & 0xFFFF) {
        case 0x111: break;
        case 0x103: if (count == 2) write(word(at), word(at + 4)); else fail("CDO write"); break;
        case 0x102: if (count == 3) write(word(at), (read(word(at)) & ~word(at + 4)) | (word(at + 8) & word(at + 4))); else fail("CDO masked write"); break;
        case 0x105:
          if (count < 3 || word(at) != 0 || (at + 8 - start) % 16 != 0) return fail("CDO block"), false;
          for (uint32_t i = 2; i < count; ++i) write(word(at + 4) + (i - 2) * 4, word(at + i * 4));
          break;
        default: return fail("unknown CDO command"), false;
      }
      at += size_t{count} * 4;
    }
    return error.empty();
  }

  // Runs a transaction to its end. `arguments` are device addresses.
  bool run(const uint8_t* data, size_t size, const std::vector<uint64_t>& arguments, HostMemory& host, uint64_t most_cycles) {
    host_ = &host;
    const auto word = [&](size_t at) { uint32_t v = 0; if (at + 4 <= size) std::memcpy(&v, data + at, 4); else fail("transaction too short"); return v; };
    if (size < 16 || word(0) != 0x06040100 || word(4) != 0x108 || word(12) != size) return fail("transaction header"), false;
    size_t at = 16;
    for (uint32_t n = word(8); n > 0 && error.empty(); --n) {
      switch (word(at)) {
        case 0: write(word(at + 8), word(at + 16)); if (word(at + 20) != 0x18) fail("write operation"); at += 0x18; break;
        case 1: {
          const uint32_t bytes = word(at + 12);
          if (bytes < 16 || bytes % 4 != 0) return fail("block operation"), false;
          for (uint32_t i = 16; i < bytes; i += 4) write(word(at + 8) + i - 16, word(at + i));
          at += bytes;
          break;
        }
        case 3: write(word(at + 8), (read(word(at + 8)) & ~word(at + 20)) | (word(at + 16) & word(at + 20))); if (word(at + 24) != 0x1C) fail("masked write"); at += 0x1C; break;
        case 0x81: {
          if (word(at + 4) != 0x30 || word(at + 32) >= arguments.size()) return fail("address operation"), false;
          const uint64_t address = arguments[word(at + 32)] + word(at + 40) + (uint64_t{word(at + 44)} << 32);
          write(word(at + 24), static_cast<uint32_t>(address));
          write(word(at + 24) + 4, (read(word(at + 24) + 4) & 0xFFFF0000) | static_cast<uint32_t>(address >> 32));
          at += 0x30;
          break;
        }
        case 0x80: {
          const uint32_t where = word(at + 8), what = word(at + 12);
          if (word(at + 4) != 0x10 || (where & 0xFF00FFFF) != 0 || (what & 0xFFFFFF) != 0x010100) return fail("wait operation"), false;
          int& tokens = tokens_[{where >> 16 & 0xFF, what >> 24}];
          while (tokens == 0 && error.empty()) {
            if (cycles >= most_cycles) return fail("the array stands still or takes too long"), false;
            step();
          }
          --tokens;
          at += 0x10;
          break;
        }
        default: return fail("unknown operation"), false;
      }
    }
    if (at != size) fail("transaction length");
    for (const auto& [key, count] : tokens_)
      if (count != 0) fail("a token nobody waited for");
    return error.empty();
  }

  // Whether nothing is under way: all shim transfers are done and no data is left anywhere.
  bool idle() const {
    for (const auto& [key, c] : channels_)
      if (key.row == 0 && (c.busy || !c.queue.empty() || !c.fifo.empty())) return false;
    for (const auto& t : tiles_)
      if (t->enabled && (t->state.locks[1] != 0 || t->state.locks[3] != 0 || t->state.locks[2] != 4)) return false;
    return true;
  }
  // A hash of all registers that were written, without the programs.
  uint64_t register_hash(uint32_t& count) const {
    uint64_t h = 0xcbf29ce484222325ull;
    count = 0;
    for (size_t i = 0; i < tiles_.size(); ++i)
      for (const auto& [at, value] : tiles_[i]->registers) {
        if (i % kRowCount >= 2 && at >= 0x20000 && at < 0x24000) continue;
        h = (h ^ (i << 20 | at)) * 0x100000001b3ull, h = (h ^ value) * 0x100000001b3ull, ++count;
      }
    return h;
  }
  uint32_t read(uint32_t address) const {
    const auto i = registers_of(address).find(address & 0xFFFFF);
    return i == registers_of(address).end() ? 0 : i->second;
  }

 private:
  struct Tile {
    TileState state;
    Core core{state};
    bool enabled = false;
    std::map<uint32_t, uint32_t> registers;
  };
  struct Key {
    uint32_t column, row, send, channel;
    auto operator<=>(const Key&) const = default;
  };
  struct Task { uint32_t bd, repeats; bool token; };
  struct Channel {
    std::deque<Task> queue;
    bool busy = false, started = false, routed = false;
    uint32_t bd = 0, position = 0, length = 0;
    uint64_t address = 0;
    Key to{};
    std::deque<uint32_t> fifo;  // what has arrived, for a receiving channel
  };

  void fail(const std::string& what) { if (error.empty()) error = what; }
  Tile& tile(uint32_t column, uint32_t row) { return *tiles_[column * kRowCount + row]; }
  const std::map<uint32_t, uint32_t>& registers_of(uint32_t address) const { return tiles_[((address >> 25) % kColumns) * kRowCount + (address >> 20 & 31) % kRowCount]->registers; }

  void write(uint32_t address, uint32_t value) {
    const uint32_t column = address >> 25, row = address >> 20 & 31, at = address & 0xFFFFF;
    if (column >= kColumns || row >= kRowCount || at % 4 != 0) return fail("write outside the array: " + std::to_string(address));
    Tile& t = tile(column, row);
    t.registers[at] = value;
    const auto start = [&](uint32_t send, uint32_t channel) {
      Channel& c = channels_[{column, row, send, channel}];
      if (c.queue.size() >= 4) return fail("a DMA task queue overflows");
      c.queue.push_back({value & 15, value >> 16 & 0xFF, (value >> 31) != 0});
    };
    if (row >= 2) {
      if (at >= 0x20000 && at < 0x24000) {
        if (t.enabled) return fail("program written while the core runs");
        std::memcpy(&t.state.program[at - 0x20000], &value, 4);
      } else if (at >= 0x1F000 && at < 0x1F100 && at % 16 == 0) t.state.locks[(at - 0x1F000) / 16] = static_cast<int32_t>(value);
      else if (at == 0x32000) t.enabled = value == 1;
      else if (at == 0x1DE04 || at == 0x1DE0C) start(0, (at - 0x1DE04) / 8);
      else if (at == 0x1DE14 || at == 0x1DE1C) start(1, (at - 0x1DE14) / 8);
      else if (!((at >= 0x1D000 && at < 0x1D200) || (at >= 0x1DE00 && at < 0x1DE20) || (at >= 0x3F000 && at < 0x3F200))) fail("unexpected register of a compute tile: " + std::to_string(at));
    } else if (row == 1) {
      if (at < 0xB0000 || at >= 0xB0200) fail("unexpected register of a memory tile: " + std::to_string(at));
    } else {
      if (at == 0x1D204 || at == 0x1D20C) start(0, (at - 0x1D204) / 8);
      else if (at == 0x1D214 || at == 0x1D21C) start(1, (at - 0x1D214) / 8);
      else if (!((at >= 0x1D000 && at < 0x1D220) || at == 0x1F000 || at == 0x1F004 || (at >= 0x3F000 && at <= 0x3F200))) fail("unexpected register of a shim tile: " + std::to_string(at));
    }
  }

  // Follows the switches from a sending DMA channel to the receiving one.
  bool route(const Key& from, Key& to) {
    uint32_t column = from.column, row = from.row, port;  // port: the input of the tile's switch the data comes in at
    const auto reg = [&](uint32_t offset) { return read((column << 25) | (row << 20) | offset); };
    if (row == 0) {
      if ((reg(0x1F000) >> (10 + 4 * from.channel) & 3) != 1) return fail("the shim's mux does not take the DMA channel"), false;
      port = 2 + 3 + 4 * from.channel;
    } else port = 1 + from.channel;
    for (uint32_t hops = 0; hops < 16; ++hops) {
      const uint32_t base = row == 1 ? 0xB0000 : 0x3F000;
      if (reg(base + 0x100 + 4 * port) != 0x80000000) return fail("a stream arrives at an input that is off"), false;
      uint32_t out = ~0u;
      for (uint32_t m = 0; m < 24; ++m)
        if (reg(base + 4 * m) == (0x80000000 | port)) out = out == ~0u ? m : ~1u;
      if (out >= 24) return fail("a stream ends in a switch, or splits"), false;
      const uint32_t souths = row == 0 ? 6 : 4, first_south = row == 0 ? 2 : row == 1 ? 7 : 5, first_north = row == 0 ? 12 : row == 1 ? 11 : 13;
      if (row >= 2 && (out == 1 || out == 2)) return to = {column, row, 0, out - 1}, true;
      if (out >= first_south && out < first_south + souths) {
        const uint32_t wire = out - first_south;
        if (row == 0) {
          if (wire != 2 && wire != 3) return fail("the stream leaves the shim somewhere else"), false;
          if ((reg(0x1F004) >> (4 + 2 * (wire - 2)) & 3) != 1) return fail("the shim's demux does not lead to the DMA channel"), false;
          return to = {column, 0, 0, wire - 2}, true;
        }
        --row;
        port = (row == 0 ? 14 : row == 1 ? 13 : 15) + wire;
      } else if (out >= first_north && out < first_north + 6) {
        const uint32_t wire = out - first_north;
        if (++row >= kRowCount) return fail("the stream leaves the array"), false;
        port = (row == 1 ? 7 : 5) + wire;
      } else return fail("the stream goes sideways"), false;
    }
    return fail("the stream goes in circles"), false;
  }

  void step() {
    ++cycles;
    for (uint32_t column = 0; column < kColumns; ++column)
      for (uint32_t row = 2; row < kRowCount; ++row) {
        Tile& t = tile(column, row);
        if (!t.enabled) continue;
        t.core.step();
        if (!t.core.error.empty()) return fail("core " + std::to_string(column) + "," + std::to_string(row) + ": " + t.core.error);
      }
    for (auto& [key, c] : channels_) {
      advance(key, c);
      if (!error.empty()) return;
    }
  }

  void advance(const Key& key, Channel& c) {
    if (!c.busy) {
      if (c.queue.empty()) return;
      c.bd = c.queue.front().bd, c.busy = true, c.started = false;
    }
    if (key.send && !c.routed && !(c.routed = route(key, c.to))) return;
    const uint32_t base = key.column << 25 | key.row << 20 | (0x1D000 + c.bd * 0x20);
    const uint32_t last = read(base + (key.row == 0 ? 28 : 20));
    TileState& state = tile(key.column, key.row).state;
    if (!c.started) {
      if (!(last >> 25 & 1)) return fail("a DMA descriptor is not valid");
      if (key.row == 0) {
        if (last & 0x1000) return fail("a shim descriptor with a lock");
        c.length = read(base);
        const uint32_t iteration = read(base + 24), current = iteration >> 26, wraps = iteration >> 20 & 63, step = (iteration & 0xFFFFF) + 1;
        c.address = (read(base + 4) | uint64_t{read(base + 8) & 0xFFFF} << 32) + (iteration ? uint64_t{current} * step * 4 : 0);
        if (iteration) write(base + 24, (iteration & 0x3FFFFFF) | (current == wraps ? 0 : current + 1) << 26);
      } else {
        if (!(last & 0x1000)) return fail("a tile descriptor without a lock");
        const int32_t amount = static_cast<int32_t>((last >> 5 & 127) << 25) >> 25;
        if (amount >= 0) return fail("a tile descriptor does not wait");
        if (!state.lock_change(last & 15, amount)) return;
        c.length = read(base) & 0x3FFF, c.address = uint64_t{read(base) >> 14} * 4;
      }
      if (c.length == 0) return fail("an empty DMA descriptor");
      c.position = 0, c.started = true;
    }
    uint8_t* memory = key.row == 0 ? host_->at(c.address + c.position * 4, 4) : c.address + c.position * 4 + 4 <= 65536 ? &state.data[c.address + c.position * 4] : nullptr;
    if (!memory) return fail("a DMA transfer outside the memory");
    if (key.send) {
      Channel& to = channels_[c.to];
      if (to.fifo.size() >= 16) return;
      uint32_t v;
      std::memcpy(&v, memory, 4);
      to.fifo.push_back(v);
    } else {
      if (c.fifo.empty()) return;
      std::memcpy(memory, &c.fifo.front(), 4);
      c.fifo.pop_front();
    }
    if (++c.position < c.length) return;
    c.started = false;
    if (key.row != 0) state.lock_change(last >> 13 & 15, static_cast<int32_t>((last >> 18 & 127) << 25) >> 25);
    if (last >> 26 & 1) {
      c.bd = last >> 27 & 15;
      return;
    }
    Task& task = c.queue.front();
    if (task.repeats > 0) {
      --task.repeats, c.bd = task.bd;
      return;
    }
    if (task.token) {
      const uint32_t shim = key.column << 25, control = key.send ? 0x1D210 : 0x1D200;
      if ((read(shim | (control + key.channel * 8)) & 0x1F00) != 0xF00 || read(shim | 0x3F008) != 0xC0000045 || read(shim | 0x3F100) != 0xC0000000 || read(shim | 0x3F200) != 0x0F1F0135)
        return fail("the token does not reach the controller");
      ++tokens_[{key.column, key.channel}];
    }
    c.busy = false;
    c.queue.pop_front();
  }

  std::vector<std::unique_ptr<Tile>> tiles_;
  std::map<Key, Channel> channels_;
  std::map<std::pair<uint32_t, uint32_t>, int> tokens_;
  HostMemory* host_ = nullptr;
};

}  // namespace aie_sim
