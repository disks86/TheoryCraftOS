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

// Test doubles of the AtomBios unit: a builder of synthetic ATOM images (AtomBios.md 3.1, 7.2, 7.7, 8.1-8.4, 8.6) and a model of what the
// interpreter reaches on the GPU (6.1: MMIO registers by dword index, PLL, MC, PCI configuration space).
//
// Assumptions of these models (all taken from the hardware document, not from the unit's code):
//   - the image layout is 3.1's: 55 AA, length byte, " 761295520" at 0x30, ROM header pointer at 0x48, date at 0x50, string pointer at 0x6E;
//   - master tables hold u16 offsets at master + 4 + 2 x index; table headers are size, frev, crev; command tables add WS byte and PS byte;
//   - registers that were never written read 0 unless scripted (`reg_values`); a read of a scripted sequence returns its values in order;
//   - the PLL and MC spaces exist only when `pll_present` / `mc_present` are set, PCI configuration space when `config_present` is set.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace amdatomtest {

inline void put16(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  if (b.size() < at + 2) b.resize(at + 2);
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
inline void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  put16(b, at, v & 0xFFFF);
  put16(b, at + 2, v >> 16);
}
inline void put_text(std::vector<uint8_t>& b, uint32_t at, const std::string& text, bool nul = true) {
  if (b.size() < at + text.size() + (nul ? 1 : 0)) b.resize(at + text.size() + (nul ? 1 : 0));
  for (size_t i = 0; i < text.size(); ++i) b[at + i] = static_cast<uint8_t>(text[i]);
  if (nul) b[at + text.size()] = 0;
}

// Builds an image: fixed places for the ROM header (0x100), the master command table (0x200, 81 entries), the master data table (0x300,
// 35 entries); tables are appended from 0x400 in the order they are added.
class ImageBuilder {
 public:
  static constexpr uint32_t kRomHeader = 0x100, kMasterCommand = 0x200, kMasterData = 0x300, kFirstTable = 0x400;
  static constexpr uint32_t kCommandEntries = 81, kDataEntries = 35;

  ImageBuilder() : bytes_(kFirstTable, 0) {
    bytes_[0] = 0x55;
    bytes_[1] = 0xAA;
    put_text(bytes_, 0x30, " 761295520", false);
    put16(bytes_, 0x48, kRomHeader);
    put16(bytes_, kRomHeader, 0x24);
    bytes_[kRomHeader + 2] = 1;
    bytes_[kRomHeader + 3] = 1;
    put_text(bytes_, kRomHeader + 4, "ATOM", false);
    put16(bytes_, kRomHeader + 0x1E, kMasterCommand);
    put16(bytes_, kRomHeader + 0x20, kMasterData);
    put16(bytes_, kMasterCommand, 4 + 2 * kCommandEntries);
    bytes_[kMasterCommand + 2] = 1;
    bytes_[kMasterCommand + 3] = 1;
    put16(bytes_, kMasterData, 4 + 2 * kDataEntries);
    bytes_[kMasterData + 2] = 1;
    bytes_[kMasterData + 3] = 1;
    next_ = kFirstTable;
  }

  // A command table: header (size, frev, crev, WS byte, PS byte) and its code. Returns the table's offset.
  uint32_t command(uint8_t index, const std::vector<uint8_t>& code, uint8_t ws = 0, uint8_t ps_bytes = 0, uint8_t frev = 1, uint8_t crev = 1) {
    const uint32_t at = next_;
    bytes_.resize(at + 6);
    put16(bytes_, at, static_cast<uint32_t>(6 + code.size()));
    bytes_[at + 2] = frev;
    bytes_[at + 3] = crev;
    bytes_[at + 4] = ws;
    bytes_[at + 5] = ps_bytes;
    bytes_.insert(bytes_.end(), code.begin(), code.end());
    put16(bytes_, kMasterCommand + 4 + 2 * index, at);
    next_ = static_cast<uint32_t>(bytes_.size());
    return at;
  }
  // A data table: header (size, frev, crev) and its body. Returns the table's offset.
  uint32_t data(uint8_t index, const std::vector<uint8_t>& body, uint8_t frev = 1, uint8_t crev = 1) {
    const uint32_t at = next_;
    bytes_.resize(at + 4);
    put16(bytes_, at, static_cast<uint32_t>(4 + body.size()));
    bytes_[at + 2] = frev;
    bytes_[at + 3] = crev;
    bytes_.insert(bytes_.end(), body.begin(), body.end());
    put16(bytes_, kMasterData + 4 + 2 * index, at);
    next_ = static_cast<uint32_t>(bytes_.size());
    return at;
  }
  // Raw bytes appended (strings, data the tables point to). Returns their offset.
  uint32_t raw(const std::vector<uint8_t>& body) {
    const uint32_t at = next_;
    bytes_.insert(bytes_.end(), body.begin(), body.end());
    next_ = static_cast<uint32_t>(bytes_.size());
    return at;
  }
  std::vector<uint8_t>& bytes() { return bytes_; }
  std::vector<uint8_t> build() {
    std::vector<uint8_t> out = bytes_;
    out[2] = static_cast<uint8_t>((out.size() + 511) / 512);
    return out;
  }

 private:
  std::vector<uint8_t> bytes_;
  uint32_t next_ = kFirstTable;
};

// Bytecode helpers (8.5.2, 8.5.4).
inline constexpr uint8_t kDReg = 0;
inline constexpr uint8_t kDPs = 1;
inline constexpr uint8_t kDWs = 2;
inline constexpr uint8_t kDFb = 3;
inline constexpr uint8_t kDPll = 4;
inline constexpr uint8_t kDMc = 5;
inline constexpr uint8_t kSReg = 0;
inline constexpr uint8_t kSPs = 1;
inline constexpr uint8_t kSWs = 2;
inline constexpr uint8_t kSFb = 3;
inline constexpr uint8_t kSId = 4;
inline constexpr uint8_t kSImm = 5;
inline constexpr uint8_t kSPll = 6;
inline constexpr uint8_t kSMc = 7;
constexpr uint8_t attr(uint8_t src, uint8_t align = 0, uint8_t sel = 0) { return static_cast<uint8_t>(src | (align << 3) | (sel << 6)); }
inline constexpr uint8_t kMove = 1;
inline constexpr uint8_t kAnd = 7;
inline constexpr uint8_t kOr = 13;
inline constexpr uint8_t kShiftLeft = 19;
inline constexpr uint8_t kShiftRight = 25;
inline constexpr uint8_t kMul = 31;
inline constexpr uint8_t kDiv = 37;
inline constexpr uint8_t kAdd = 43;
inline constexpr uint8_t kSub = 49;
inline constexpr uint8_t kCompare = 60;
inline constexpr uint8_t kTest = 74;
inline constexpr uint8_t kClear = 84;
inline constexpr uint8_t kMask = 92;
inline constexpr uint8_t kXor = 103;
inline constexpr uint8_t kShl = 109;
inline constexpr uint8_t kShr = 115;
inline constexpr uint8_t kSetAtiPort = 55;
inline constexpr uint8_t kSetPciPort = 56;
inline constexpr uint8_t kSetSysioPort = 57;
inline constexpr uint8_t kSetRegBlock = 58;
inline constexpr uint8_t kSetFbBase = 59;
inline constexpr uint8_t kSwitch = 66;
inline constexpr uint8_t kJump = 67;
inline constexpr uint8_t kJumpEqual = 68;
inline constexpr uint8_t kJumpBelow = 69;
inline constexpr uint8_t kJumpAbove = 70;
inline constexpr uint8_t kJumpBelowOrEqual = 71;
inline constexpr uint8_t kJumpAboveOrEqual = 72;
inline constexpr uint8_t kJumpNotEqual = 73;
inline constexpr uint8_t kDelayMs = 80;
inline constexpr uint8_t kDelayUs = 81;
inline constexpr uint8_t kCallTable = 82;
inline constexpr uint8_t kRepeat = 83;
inline constexpr uint8_t kNop = 90;
inline constexpr uint8_t kEot = 91;
inline constexpr uint8_t kPostCard = 98;
inline constexpr uint8_t kBeep = 99;
inline constexpr uint8_t kSaveReg = 100;
inline constexpr uint8_t kRestoreReg = 101;
inline constexpr uint8_t kSetDataBlock = 102;
inline constexpr uint8_t kDebug = 121;
inline constexpr uint8_t kCtbDs = 122;
inline constexpr uint8_t kMul32Ps = 123;
inline constexpr uint8_t kMul32Ws = 124;
inline constexpr uint8_t kDiv32Ps = 125;
inline constexpr uint8_t kDiv32Ws = 126;
inline uint8_t lo(uint32_t v) { return static_cast<uint8_t>(v); }
inline uint8_t hi(uint32_t v) { return static_cast<uint8_t>(v >> 8); }

// A model of the GPU side of the interpreter's callbacks.
class FakeAtomHost final : public hardware::amd_atom::IAmdAtomHost {
 public:
  struct Access {
    char kind;   // 'r' register read, 'w' register write, 'p' PLL read, 'P' PLL write, 'm' MC read, 'M' MC write, 'c' config read, 'C' config write
    uint32_t index;
    uint32_t value;
    uint8_t bytes;
    bool operator==(const Access& o) const { return kind == o.kind && index == o.index && value == o.value && bytes == o.bytes; }
  };
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, std::vector<uint32_t>> reg_values;   // scripted reads, in order; the last value repeats
  std::map<uint8_t, uint32_t> pll, mc;
  uint8_t config[256] = {};
  bool pll_present = false, mc_present = false, config_present = false;
  std::vector<Access> log;

  uint32_t read_register(uint32_t index) override {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t value = regs.count(index) ? regs[index] : 0;
    if (auto it = reg_values.find(index); it != reg_values.end() && !it->second.empty()) {
      value = it->second.front();
      if (it->second.size() > 1) it->second.erase(it->second.begin());
    }
    log.push_back({'r', index, value, 4});
    return value;
  }
  void write_register(uint32_t index, uint32_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    regs[index] = value;
    log.push_back({'w', index, value, 4});
  }
  bool read_pll(uint8_t index, uint32_t* value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!pll_present) return false;
    *value = pll[index];
    log.push_back({'p', index, *value, 4});
    return true;
  }
  bool write_pll(uint8_t index, uint32_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!pll_present) return false;
    pll[index] = value;
    log.push_back({'P', index, value, 4});
    return true;
  }
  bool read_mc(uint8_t index, uint32_t* value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!mc_present) return false;
    *value = mc[index];
    log.push_back({'m', index, *value, 4});
    return true;
  }
  bool write_mc(uint8_t index, uint32_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!mc_present) return false;
    mc[index] = value;
    log.push_back({'M', index, value, 4});
    return true;
  }
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!config_present || offset + bytes > sizeof config) return false;
    uint32_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint32_t{config[offset + i]} << (8 * i);
    *value = v;
    log.push_back({'c', offset, v, bytes});
    return true;
  }
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!config_present || offset + bytes > sizeof config) return false;
    for (uint32_t i = 0; i < bytes; ++i) config[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    log.push_back({'C', offset, value, bytes});
    return true;
  }
  std::vector<Access> writes() const {
    std::vector<Access> out;
    for (const Access& a : log)
      if (a.kind == 'w') out.push_back(a);
    return out;
  }

 private:
  std::mutex mutex_;
};

}  // namespace amdatomtest
