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

// Host tests only: a model of the Tegra display controllers (docs/Hardware/Nvidia/Tegra.md 5.4, 6.1, 6.2, 7.2, 7.3, 14.2), written from the document
// with literal word offsets (it includes none of the unit's headers). One FakeNvTegraDisplay is the display of a SoC: two legacy DC apertures
// (Tegra20-210) or three nvdisplay head apertures (Tegra186/194) whose window apertures all reach the same six windows. head(i) is head i's register
// space.
//
// What it does:
// - Double buffering (5.4): writes land in the assembly copy; DC_CMD_STATE_ACCESS.READ_MUX (bit 0) makes reads return the active copy. A write of
//   DC_CMD_STATE_CONTROL with UPDATE bits (8-17) marks those groups updated; with ACT_REQ bits (0-7, 16) the updated groups become active. With
//   `auto_latch` (the default) both happen at the write, as if the next frame started at once, and the bits read back 0; without it they stay set
//   until frame() runs. An ACT_REQ for a group that was not updated first is a violation. Groups: general (everything that is not a window or the
//   cursor), window n (its aperture), cursor (0x43e-0x441, 0x4ec, 0x4f1, and 0x402 so CURSOR_ENABLE latches with it), common (nvdisplay hub). 0x402 also latches with the general
//   group, as the outputs' enable bits in it (HDMI_ENABLE, DSI_ENABLE, SOR_ENABLE) are committed with GENERAL_ACT_REQ (12.8 step 17, 12.9).
// - Window apertures (5.4): legacy base 0xa00 + 0x200 n, nvdisplay 0xa00 + 0x300 n; logical 0x500-0x638 at base + (w - 0x500), 0x700-0x719 at
//   base + 0x180 + (w - 0x700), 0x800-0x839 at base + 0x1c0 + (w - 0x800). A write to 0x500-0x8ff (the logical offsets) is a violation: the driver
//   uses the apertures. win(n, logical) reads a window's assembly copy, win_active(n, logical) its active copy.
// - nvdisplay ownership (7.3): DC_WIN_CORE_WINDOWGROUP_SET_CONTROL (0x702) OWNER reads 0xf until written. A window register write from a head that
//   does not own the window (other than the ownership word itself), or while the window's group reset is held, is a violation. The scaler
//   coefficient word (0x70f) is decoded: COEFF_INDEX 22:15 and COEFF_DATA 9:0 go to coefficients[index].
// - PIPE_CAPC (0x502) and PIPE_CAPE (0x504) read `capc` and `cape`.
// - DC_CMD_INT_STATUS (0x037) is write-1-to-clear; raise(head, bits) sets status bits and returns whether ENABLE & MASK let them reach the line.
// - A register access while the head's clock is off or its reset held (`clock_on`, `out_of_reset`, set by the test board from resource calls) is a
//   violation, except while `allow_unpowered`.
// Every write goes to the EventLog as "w<head> <word> <value>" (hex).
//
// Assumptions (from the same agent as the driver):
// - UPDATE copies nothing by itself; ACT_REQ copies the whole assembly copy of an updated group. The real split between "armed" and "active" is not modelled.
// - DISP_CTRL_MODE (0x032 bits 6:5) of the active copy is what "stopped" means; nothing else changes when it reaches 0.
// - TYPE and POLARITY are stored only (their meaning is unknown, section 19).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraDisplay {
 public:
  class Head final : public hardware::driver::IRegisterSpace {
   public:
    uint64_t length() const override { return 0x40000; }
    uint64_t read(uint64_t offset, uint8_t bytes) override { return display_->read_word(index_, offset, bytes); }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override { display_->write_word(index_, offset, bytes, static_cast<uint32_t>(value)); }

   private:
    friend class FakeNvTegraDisplay;
    FakeNvTegraDisplay* display_ = nullptr;
    uint32_t index_ = 0;
  };

  FakeNvTegraDisplay(bool nvdisplay, EventLog* log) : nvdisplay_(nvdisplay), log_(log) {
    const uint32_t heads = nvdisplay ? 3 : 2;
    heads_.resize(heads);
    for (uint32_t i = 0; i < heads; ++i) {
      heads_[i].space.display_ = this;
      heads_[i].space.index_ = i;
    }
    for (uint32_t w = 0; w < 6; ++w) windows_[w].assembly[0x702] = windows_[w].active[0x702] = 0xF;
  }

  // Switches.
  bool auto_latch = true;
  bool stop_stuck = false;           // the active DISP_CTRL_MODE never reaches 0
  bool allow_unpowered = false;
  uint32_t capc = 4096, cape = 8192;

  // Power state of each head, kept by the board.
  struct Power {
    bool clock_on = false, out_of_reset = false;
  };
  Power power[3];
  bool group_in_reset[6] = {true, true, true, true, true, true};

  std::vector<std::string> violations;
  uint32_t coefficients[256] = {};
  uint32_t coefficient_writes = 0;

  Head& head(uint32_t i) { return heads_.at(i).space; }

  // (locked: the board's resource observer runs on the threads of the driver)
  void set_clock(uint32_t head, bool on) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    power[head].clock_on = on;
  }
  void set_out_of_reset(uint32_t head, bool released) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    power[head].out_of_reset = released;
  }
  void set_group_reset(uint32_t group, bool asserted) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    group_in_reset[group] = asserted;
  }
  bool group_reset(uint32_t group) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return group_in_reset[group];
  }
  size_t violation_count() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return violations.size();
  }

  // The assembly / active copy of a head register (word offset) and of a window register (logical word offset).
  uint32_t reg(uint32_t head, uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(heads_.at(head).assembly, word);
  }
  uint32_t active(uint32_t head, uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(heads_.at(head).active, word);
  }
  void poke(uint32_t head, uint32_t word, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    heads_.at(head).assembly[word] = value;
    heads_.at(head).active[word] = value;
  }
  uint32_t win(uint32_t w, uint32_t logical) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(windows_[w].assembly, logical);
  }
  uint32_t win_active(uint32_t w, uint32_t logical) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(windows_[w].active, logical);
  }
  bool win_written(uint32_t w, uint32_t logical) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return windows_[w].written.count(logical) != 0;
  }
  uint32_t owner(uint32_t w) { return win(w, 0x702) & 0xF; }
  // How many times a head register was written.
  uint32_t writes(uint32_t head, uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const auto found = heads_.at(head).write_count.find(word);
    return found == heads_.at(head).write_count.end() ? 0 : found->second;
  }
  // Sets interrupt status bits; true if ENABLE and MASK route any of them to the line.
  bool raise(uint32_t head, uint32_t bits) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    HeadState& h = heads_.at(head);
    h.assembly[0x037] |= bits;
    return (bits & get(h.assembly, 0x039) & get(h.assembly, 0x038)) != 0;
  }
  uint32_t int_status(uint32_t head) { return reg(head, 0x037); }
  // A frame start: whatever was requested becomes active.
  void frame() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (uint32_t i = 0; i < heads_.size(); ++i) latch(i);
  }
  uint32_t commits(uint32_t head) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return heads_.at(head).commits;
  }
  bool clean() const { return violations.empty(); }

 private:
  struct HeadState {
    Head space;
    std::map<uint32_t, uint32_t> assembly, active;
    std::map<uint32_t, uint32_t> write_count;
    uint32_t updated = 0;   // groups: bit 0 general, 1-6 windows, 7 cursor, 16 common
    uint32_t requested = 0;
    uint32_t commits = 0;
  };
  struct WindowState {
    std::map<uint32_t, uint32_t> assembly, active;
    std::set<uint32_t> written;
  };

  static uint32_t get(const std::map<uint32_t, uint32_t>& map, uint32_t word) {
    const auto found = map.find(word);
    return found == map.end() ? 0 : found->second;
  }
  static bool cursor_word(uint32_t word) { return (word >= 0x43e && word <= 0x441) || word == 0x4ec || word == 0x4f1 || word == 0x402; }

  // Which window and logical word an aperture word is (false: not a window word).
  bool window_of(uint32_t word, uint32_t* window, uint32_t* logical) const {
    const uint32_t stride = nvdisplay_ ? 0x300 : 0x200;
    const uint32_t windows = nvdisplay_ ? 6 : 3;
    if (word < 0xA00) return false;
    const uint32_t w = (word - 0xA00) / stride;
    if (w >= windows) return false;
    const uint32_t local = (word - 0xA00) % stride;
    *window = w;
    if (local < 0x139) *logical = 0x500 + local;
    else if (local >= 0x180 && local < 0x19A) *logical = 0x700 + (local - 0x180);
    else if (local >= 0x1C0 && local < 0x1FA) *logical = 0x800 + (local - 0x1C0);
    else if (nvdisplay_ && local >= 0x180 && local < 0x1C0) *logical = 0x700 + (local - 0x180);   // nvdisplay window words up to 0x730
    else return false;
    return true;
  }

  void check_power(uint32_t head, const char* what, uint64_t offset) {
    if (allow_unpowered) return;
    if (!power[head].clock_on || !power[head].out_of_reset) violations.push_back(std::string(what) + " of head " + std::to_string(head) + " at " + hex(offset) + " without power");
  }

  uint64_t read_word(uint32_t head, uint64_t offset, uint8_t bytes) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3)) violations.push_back("access of " + std::to_string(bytes) + " bytes at " + hex(offset));
    check_power(head, "read", offset);
    HeadState& h = heads_.at(head);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    uint32_t window = 0, logical = 0;
    const bool read_active = (get(h.assembly, 0x040) & 1) != 0;
    if (window_of(word, &window, &logical)) {
      if (logical == 0x502) return capc;
      if (logical == 0x504) return cape;
      return get(read_active ? windows_[window].active : windows_[window].assembly, logical);
    }
    if (word == 0x037) return get(h.assembly, word);
    if (word == 0x041) return get(h.assembly, word);
    if (word == 0x040) return get(h.assembly, word);
    return get(read_active ? h.active : h.assembly, word);
  }

  void write_word(uint32_t head, uint64_t offset, uint8_t bytes, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3)) violations.push_back("access of " + std::to_string(bytes) + " bytes at " + hex(offset));
    check_power(head, "write", offset);
    HeadState& h = heads_.at(head);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    if (log_) log_->add("w" + std::to_string(head) + " " + hex(word) + " " + hex(value));
    ++h.write_count[word];
    uint32_t window = 0, logical = 0;
    if (window_of(word, &window, &logical)) {
      write_window(head, window, logical, value);
      return;
    }
    if (word >= 0x500 && word < 0x900) {
      violations.push_back("window register " + hex(word) + " written at its logical offset");
      return;
    }
    switch (word) {
      case 0x037: h.assembly[word] &= ~value; return;   // write-1-to-clear
      case 0x040: h.assembly[word] = value; h.active[word] = value; return;
      case 0x041: state_control(head, value); return;
      default: h.assembly[word] = value; return;
    }
  }

  void write_window(uint32_t head, uint32_t w, uint32_t logical, uint32_t value) {
    WindowState& ws = windows_[w];
    if (nvdisplay_) {
      if (group_in_reset[w] && !allow_unpowered) violations.push_back("window " + std::to_string(w) + " written with its group in reset");
      if (logical == 0x702) {
        const uint32_t owner = get(ws.assembly, 0x702) & 0xF;
        const uint32_t wanted = value & 0xF;
        if (owner != 0xF && wanted != 0xF && owner != wanted) violations.push_back("window " + std::to_string(w) + " taken from its owner");
        ws.assembly[logical] = ws.active[logical] = value;   // (ownership takes effect at once)
        ws.written.insert(logical);
        return;
      }
      if ((get(ws.assembly, 0x702) & 0xF) != head) violations.push_back("window " + std::to_string(w) + " written by head " + std::to_string(head) + " that does not own it");
      if (logical == 0x70f) {
        const uint32_t index = (value >> 15) & 0xFF;
        coefficients[index] = value & 0x3FF;
        ++coefficient_writes;
      }
    }
    ws.assembly[logical] = value;
    ws.written.insert(logical);
  }

  void state_control(uint32_t head, uint32_t value) {
    HeadState& h = heads_.at(head);
    ++h.commits;
    // UPDATE bits 8-15 (general, windows, cursor) and 17 (common); ACT_REQ bits 0-7 and 16.
    const uint32_t updates = (value >> 8) & 0xFF;
    const uint32_t common_update = (value >> 17) & 1;
    const uint32_t requests = value & 0xFF;
    const uint32_t common_request = (value >> 16) & 1;
    h.updated |= updates | common_update << 16;
    const uint32_t wanted = requests | common_request << 16;
    if ((wanted & ~h.updated) != 0) violations.push_back("ACT_REQ " + hex(wanted & ~h.updated) + " on head " + std::to_string(head) + " without UPDATE");
    h.requested |= wanted;
    h.assembly[0x041] = value;
    if (auto_latch) latch(head);
  }

  void latch(uint32_t head) {
    HeadState& h = heads_.at(head);
    const uint32_t updated_now = h.updated & ~h.requested;   // update bits clear once taken (6.2 polls them)
    const uint32_t windows = nvdisplay_ ? 6 : 3;
    for (uint32_t bit = 0; bit < 17; ++bit) {
      if (!(h.requested & (1u << bit))) continue;
      if (bit == 0) {
        for (const auto& entry : h.assembly)
          if ((!cursor_word(entry.first) || entry.first == 0x402) && entry.first != 0x037) h.active[entry.first] = entry.second;
        if (stop_stuck && (get(h.active, 0x032) & 0x60) == 0) h.active[0x032] |= 0x20;
      } else if (bit >= 1 && bit <= windows) {
        WindowState& ws = windows_[bit - 1];
        for (const auto& entry : ws.assembly) ws.active[entry.first] = entry.second;
      } else if (bit == 7) {
        for (const auto& entry : h.assembly)
          if (cursor_word(entry.first)) h.active[entry.first] = entry.second;
      }
    }
    h.updated &= ~h.requested;
    h.requested = 0;
    (void)updated_now;
    h.assembly[0x041] = 0;
  }

  bool nvdisplay_;
  EventLog* log_;
  std::recursive_mutex mutex_;
  std::vector<HeadState> heads_;
  WindowState windows_[6];
};

}  // namespace drivertest
