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

// A model of the Valhall dependency scoreboard (docs/Hardware/Arm/MaliShaderIsa.md section 9.3), written from the document's rules and not from the
// scheduling pass: it walks a finished program the way a warp would, taking each conditional branch or not at random, and records every rule the
// code breaks.
//
// Assumptions of this model:
//   - A flow value waits before the instruction that carries it executes. Waits 1 to 7 are a mask of slots 0, 1, 2; 8 waits 0, 1, 2 and 6; 9 waits
//     for everything; 15 (end) waits for everything but slot 7 and ends the thread.
//   - A message keeps the registers it writes (destination and staging writes) busy until its slot is waited for. Reading or writing such a register
//     before then is a violation (read after write, write after write). Staging registers a message reads need no tracking (the hardware stalls).
//   - The decoding of each word (which registers it reads and writes, its unit, its slot) comes from MaliIsaValhallProgram's analyze(), whose
//     tables are checked by the codec sweep; the flow field and the branch offsets are read here from the bits (v9 to v14: flow 62:59; v15: 61:58).
//   - A JUMP is a blend shader call that returns to the next instruction (or, with the tail-call flag, ends the thread); a BLEND takes the
//     fixed-function path (its continue offset) or the shader path (the next instruction) at random.
//   - ATEST and ZS_EMIT need flow 8 (or 9) on the instruction before them, which must not be a message, and nothing pending on slots 0 to 2; BLEND,
//     ST_TILE and LD_TILE need flow 9 there. Not checked in blend shaders except ATEST.
//   - After ATEST the next instruction waits on slot 0; after BARRIER it has flow 9. Before BARRIER no general slot is pending.
//   - Reconverge (10): on the instruction before each BRANCH not marked uniform, and on the last instruction of a block that falls through into a
//     branch target (or the end of the program when a branch targets it).
//   - Fragment shaders: a discard (13) executes before the thread ends, and no instruction that needs helper threads runs after it.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <set>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"

namespace maliisatest {

namespace v = hardware::mali_isa::valhall;
using hardware::mali_isa::Codec;

class ScoreboardModel {
 public:
  ScoreboardModel(const Codec& codec, uint8_t arch) : codec_(codec), arch_(arch) {}

  bool fragment = false;
  bool blend_shader = false;
  std::vector<std::string> violations;
  uint32_t walks_ended = 0;   // walks that reached an end

  // Words and the flags the program items carry (kItemUniform, kItemTailCall).
  void run(const std::vector<uint64_t>& words, const std::vector<uint8_t>& flags, uint32_t walks, uint64_t seed) {
    seed_ = seed | 1;
    const size_t n = words.size();
    infos_.assign(n, v::InstructionInfo());
    targets_.assign(n + 1, false);
    for (size_t i = 0; i < n; ++i) {
      if (!v::analyze(codec_, arch_, words[i], &infos_[i])) {
        add(i, "does not decode");
        return;
      }
      if (infos_[i].has_label && (infos_[i].role == v::Role::Branch || infos_[i].role == v::Role::Blend)) {
        const int64_t t = static_cast<int64_t>(i) + 1 + infos_[i].label_bytes / 8;
        if (t < 0 || t > static_cast<int64_t>(n)) add(i, "label outside the program");
        else targets_[static_cast<size_t>(t)] = true;
      }
    }
    // Static rules: reconverge placement.
    for (size_t i = 0; i < n; ++i) {
      const bool branch = infos_[i].role == v::Role::Branch || infos_[i].role == v::Role::Jump;
      const bool uniform = i < flags.size() && (flags[i] & v::kItemUniform) != 0;
      if (branch && !uniform && (i == 0 || flow(words[i - 1]) != v::flow::kReconverge)) add(i, "branch without reconverge before it");
      if (!branch && i + 1 < n && targets_[i + 1] && flow(words[i]) != v::flow::kReconverge) add(i, "falls into a target without reconverge");
    }
    for (uint32_t w = 0; w < walks; ++w) walk(words, flags);
  }

 private:
  struct Slot {
    std::set<uint32_t> writes;
    bool busy = false;
    bool varying = false;
  };

  uint8_t flow(uint64_t word) const { return static_cast<uint8_t>(v::is_v15(arch_) ? (word >> 58) & 15 : (word >> 59) & 15); }

  uint64_t random() {
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 7;
    seed_ ^= seed_ << 17;
    return seed_;
  }

  void add(size_t at, const char* what) {
    char line[160];
    snprintf(line, sizeof(line), "instruction %zu: %s", at, what);
    if (violations.size() < 64) violations.push_back(line);
  }

  static uint8_t waits_of(uint8_t f) {
    if (f >= 1 && f <= 7) return f;
    if (f == 8) return 0x47;
    if (f == 9) return 0xC7;
    if (f == 15) return 0x47;
    return 0;
  }

  void drain(Slot (&slots)[8], uint8_t mask) {
    for (uint32_t s = 0; s < 8; ++s)
      if ((mask >> s) & 1) slots[s] = Slot();
  }

  void walk(const std::vector<uint64_t>& words, const std::vector<uint8_t>& flags) {
    Slot slots[8];
    size_t pc = 0;
    int prev = -1;
    bool need_wait0 = false, need_wait_all = false, discarded = false;
    for (uint32_t step = 0; step < 400; ++step) {
      if (pc >= words.size()) {
        add(pc, "the walk ran past the end of the program");
        return;
      }
      const v::InstructionInfo& x = infos_[pc];
      const uint8_t f = flow(words[pc]);
      if (need_wait0 && (waits_of(f) & 1) == 0) add(pc, "no wait on slot 0 right after ATEST");
      if (need_wait_all && f != v::flow::kWaitAll) add(pc, "no flow 9 right after BARRIER");
      need_wait0 = need_wait_all = false;
      drain(slots, waits_of(f));

      // Rules on the instruction before.
      const uint8_t prev_flow = prev >= 0 ? flow(words[static_cast<size_t>(prev)]) : 0;
      const bool prev_message = prev >= 0 && infos_[static_cast<size_t>(prev)].message;
      const bool general_busy = slots[0].busy || slots[1].busy || slots[2].busy;
      if (x.role == v::Role::Atest || (x.role == v::Role::ZsEmit && !blend_shader)) {
        if ((waits_of(prev_flow) & 0x47) != 0x47 || prev_message || general_busy) add(pc, "ATEST/ZS_EMIT without wait 0126 on the instruction before");
      }
      if ((x.role == v::Role::Blend || x.role == v::Role::StTile || x.role == v::Role::LdTile) && !blend_shader) {
        if (prev_flow != v::flow::kWaitAll || prev_message || general_busy) add(pc, "BLEND/ST_TILE/LD_TILE without flow 9 on the instruction before");
      }
      if (x.role == v::Role::Barrier && general_busy) add(pc, "BARRIER with a general message pending");

      // Registers.
      auto check = [&](uint32_t first, uint32_t count, const char* what) {
        for (uint32_t r = first; r < first + count; ++r)
          for (const Slot& s : slots)
            if (s.busy && s.writes.count(r)) add(pc, what);
      };
      for (uint32_t k = 0; k < x.source_count; ++k)
        if (x.sources[k].kind == v::SourceKind::Register) check(x.sources[k].index, x.sources[k].wide ? 2 : 1, "reads a register a message has not written yet");
      check(x.staging_read.first, x.staging_read.count, "a message reads a register another has not written yet");
      check(x.dest.first, x.dest.count, "overwrites a register a message will write");
      check(x.staging_write.first, x.staging_write.count, "a message overwrites a register another will write");
      if (x.updates_varying)
        for (const Slot& s : slots)
          if (s.busy && s.varying) add(pc, "a varying update while another varying load is pending");
      if (fragment && discarded && x.needs_helpers) add(pc, "needs helper threads after the discard");
      if (f == v::flow::kDiscard) discarded = true;

      // Issue.
      if (x.message && x.message_slot < 8) {
        Slot& s = slots[x.message_slot];
        s.busy = true;
        for (uint32_t r = x.dest.first; r < x.dest.first + x.dest.count; ++r) s.writes.insert(r);
        for (uint32_t r = x.staging_write.first; r < x.staging_write.first + x.staging_write.count; ++r) s.writes.insert(r);
        s.varying = s.varying || x.varying_load;
      }
      if (x.role == v::Role::Atest) need_wait0 = true;
      if (x.role == v::Role::Barrier) need_wait_all = true;

      if (f == v::flow::kEnd) {
        if (fragment && !discarded) add(pc, "a fragment shader ends without a discard");
        ++walks_ended;
        return;
      }
      prev = static_cast<int>(pc);
      size_t next = pc + 1;
      if (x.role == v::Role::Branch && (random() & 1)) next = static_cast<size_t>(static_cast<int64_t>(pc) + 1 + x.label_bytes / 8);
      if (x.role == v::Role::Blend && (random() & 1)) next = static_cast<size_t>(static_cast<int64_t>(pc) + 1 + x.label_bytes / 8);
      if (x.role == v::Role::Jump && pc < flags.size() && (flags[pc] & v::kItemTailCall) != 0) {
        ++walks_ended;
        return;
      }
      // Leaving a block: no varying load may stay pending (section 9.3).
      const bool leaves = next != pc + 1 || (next < targets_.size() && targets_[next]);
      if (leaves)
        for (const Slot& s : slots)
          if (s.busy && s.varying) add(pc, "a varying load pending at the end of a block");
      pc = next;
    }
  }

  const Codec& codec_;
  uint8_t arch_;
  uint64_t seed_ = 1;
  std::vector<v::InstructionInfo> infos_;
  std::vector<bool> targets_;
};

}  // namespace maliisatest
