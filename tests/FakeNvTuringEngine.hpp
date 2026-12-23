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

// A model of the graphics engine's method front end for one channel, written from docs/Hardware/Nvidia/TuringAndLater.md 11.2, 11.9,
// 11.10 and 10.11: it executes a push buffer (decoded with MemoryAndFifo's reader, as the PBDMA would deliver it), keeps the shadow
// value of every method per subchannel, loads macros into its instruction RAM and start table, runs them on CALL_MME_MACRO with the
// unit's MME interpreter (NvTuringMme, tested on its own in NvTuringMmeTest), feeds MME_DMA_READ_FIFOED data from a word-addressed
// memory, answers SET_FALCON04 as FECS does (when enabled) and performs one-word report semaphore releases into that memory. Every
// method that reaches a subchannel, from the push buffer or from a macro, is logged in order.
//
// Assumptions of this model (each is also a decision of the unit, listed in the status file):
// - A CALL_MME_MACRO header carries all of the call's parameters (the first word to CALL_MME_MACRO(j), the rest to CALL_MME_DATA(j));
//   the macro runs when that header has been delivered. The FIFOed words of the MME_DMA_READ_FIFOED requests issued since the last call
//   follow the inline parameters, in the order of the requests; `fifo_delivers` false keeps them from arriving (EXTENDED then fails).
// - LOAD_MME_INSTRUCTION_RAM advances the instruction pointer by one word per write (11.9); LOAD_MME_START_ADDRESS_RAM does not advance
//   its pointer (the driver sets it before every write).
// - FECS (enabled by `fecs`) does reg = (reg & ~scratch2) | (scratch1 & scratch2) on SET_FALCON04 and then writes 1 to scratch 0.
// - Memory that was never written reads as 0 and is reported in `bad_reads`.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMme.hpp"

namespace nvturingtest {

struct MethodWrite {
  uint32_t subc, method, value;
  bool from_macro;
  bool operator==(const MethodWrite& o) const { return subc == o.subc && method == o.method && value == o.value; }
};

class FakeNvTuringEngine final : public hardware::nv_turing::INvTuringMmeHost {
 public:
  explicit FakeNvTuringEngine(bool blackwell = false) : mme_(blackwell), ram_(4096, 0), starts_(256, 0) {}

  bool fecs = true;
  bool fifo_delivers = true;
  uint32_t max_steps = 100000;
  std::map<uint64_t, uint32_t> memory;            // 4-byte aligned address -> word
  std::map<uint32_t, uint32_t> priv;              // BAR0 register -> value (through FECS)
  std::vector<MethodWrite> log;
  std::vector<uint64_t> bad_reads;
  std::vector<hardware::nv_turing::NvTuringMmeError> macro_results;

  uint32_t shadow(uint32_t subc, uint32_t method) const {
    const auto it = shadow_.find(key(subc, method));
    return it == shadow_.end() ? 0 : it->second;
  }
  const std::vector<uint32_t>& ram() const { return ram_; }
  uint32_t start(uint32_t macro) const { return starts_[macro]; }

  // Executes a whole push buffer; false when the stream does not decode or a macro failed.
  bool execute(const hardware::nv_memfifo::NvMemFifoChip& chip, ArrayView<const uint32_t> words) {
    using hardware::nv_memfifo::NvMemFifoPushKind;
    hardware::nv_memfifo::NvMemFifoPushReader reader(chip, words);
    hardware::nv_memfifo::NvMemFifoPushCommand cmd;
    bool ok = true;
    while (reader.next(&cmd)) {
      if (cmd.kind == NvMemFifoPushKind::Immediate) {
        ok = deliver(cmd.subchannel, cmd.method, cmd.value) && ok;
        continue;
      }
      if (cmd.subchannel == 0 && cmd.method >= 0x3800 && cmd.method < 0x3800 + 8 * 256 && (cmd.method & 7) == 0 &&
          cmd.kind == NvMemFifoPushKind::IncreaseOnce) {
        ok = call(cmd.method, cmd.data) && ok;
        continue;
      }
      for (uint64_t i = 0; i < cmd.data.size(); ++i) {
        const uint32_t m = cmd.kind == NvMemFifoPushKind::Increasing      ? cmd.method + 4 * static_cast<uint32_t>(i)
                           : cmd.kind == NvMemFifoPushKind::NonIncreasing ? cmd.method
                                                                          : (i == 0 ? cmd.method : cmd.method + 4);
        ok = deliver(cmd.subchannel, m, cmd.data[i]) && ok;
      }
    }
    return ok && reader.error() == hardware::nv_memfifo::NvMemFifoPushError::None;
  }

  // The methods of one subchannel in order, without the macro plumbing (instruction upload, FIFOed reads, calls).
  std::vector<MethodWrite> methods(uint32_t subc, bool macros_only = false) const {
    std::vector<MethodWrite> out;
    for (const MethodWrite& w : log) {
      if (w.subc != subc || (macros_only && !w.from_macro)) continue;
      out.push_back(w);
    }
    return out;
  }

  // INvTuringMmeHost
  bool read_state(uint32_t method, uint32_t* value) override {
    *value = shadow(0, method);
    return true;
  }
  bool emit(uint32_t method, uint32_t value) override {
    in_macro_ = true;
    const bool ok = apply(0, method, value);
    in_macro_ = false;
    return ok;
  }
  bool fifo_ready() override { return fifo_delivers; }

 private:
  static uint64_t key(uint32_t subc, uint32_t method) { return (uint64_t{subc} << 32) | method; }

  uint32_t read_memory(uint64_t address) {
    const auto it = memory.find(address);
    if (it == memory.end()) {
      bad_reads.push_back(address);
      return 0;
    }
    return it->second;
  }

  bool call(uint32_t method, ArrayView<const uint32_t> params) {
    const uint32_t macro = (method - 0x3800) / 8;
    mme_.clear_parameters();
    bool ok = true;
    for (const uint32_t p : params) ok = mme_.push_parameter(p) && ok;
    if (fifo_delivers) {
      for (const uint32_t w : fifo_) ok = mme_.push_parameter(w) && ok;
    }
    fifo_.clear();
    // The call methods themselves reach the class (their shadow holds the last parameter).
    log.push_back({0, method, params.empty() ? 0 : params[0], false});
    const hardware::nv_turing::NvTuringMmeError e =
        mme_.run(ArrayView<const uint32_t>(ram_.data(), ram_.size() - ram_.size() % 3), starts_[macro] / 3, *this, max_steps);
    macro_results.push_back(e);
    return ok && e == hardware::nv_turing::NvTuringMmeError::None;
  }

  bool deliver(uint32_t subc, uint32_t method, uint32_t value) { return apply(subc, method, value); }

  bool apply(uint32_t subc, uint32_t method, uint32_t value) {
    log.push_back({subc, method, value, in_macro_});
    shadow_[key(subc, method)] = value;
    if (subc != 0) return true;
    switch (method) {
      case 0x0114: ram_pointer_ = value; return true;
      case 0x0118:
        if (ram_pointer_ >= ram_.size()) return false;
        ram_[ram_pointer_++] = value;
        return true;
      case 0x011c: start_pointer_ = value; return true;
      case 0x0120:
        if (start_pointer_ >= starts_.size()) return false;
        starts_[start_pointer_] = value;
        return true;
      case 0x0550: mem_address_ = (mem_address_ & 0xffffffffull) | (uint64_t{value & 0xff} << 32); return true;
      case 0x0554: mem_address_ = (mem_address_ & ~0xffffffffull) | value; return true;
      case 0x0560:
        for (uint32_t i = 0; i < value; ++i) fifo_.push_back(read_memory(mem_address_ + 4ull * i));
        return true;
      case 0x2310:
        if (fecs) {
          const uint32_t mask = shadow(0, 0x3408), v = shadow(0, 0x3404);
          priv[value] = (priv[value] & ~mask) | (v & mask);
          shadow_[key(0, 0x3400)] = 1;
        }
        return true;
      case 0x1b0c: {
        // SET_REPORT_SEMAPHORE_D: a one-word RELEASE writes the payload.
        const uint32_t operation = value & 3, one_word = (value >> 28) & 1;
        if (operation == 0 && one_word) {
          const uint64_t address = (uint64_t{shadow(0, 0x1b00) & 0xff} << 32) | shadow(0, 0x1b04);
          memory[address] = shadow(0, 0x1b08);
          releases.push_back(address);
        }
        return true;
      }
      default: return true;
    }
  }

 public:
  std::vector<uint64_t> releases;

 private:
  hardware::nv_turing::NvTuringMmeMachine mme_;
  std::vector<uint32_t> ram_;
  std::vector<uint32_t> starts_;
  std::map<uint64_t, uint32_t> shadow_;
  std::vector<uint32_t> fifo_;
  uint32_t ram_pointer_ = 0, start_pointer_ = 0;
  uint64_t mem_address_ = 0;
  bool in_macro_ = false;
};

}  // namespace nvturingtest
