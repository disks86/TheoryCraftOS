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
// A compute tile's core, cycle by cycle, for tests of the NPU compiler. It decodes the program's bytes by itself (nothing is shared with the encoder) and
// behaves like the exposed pipeline: an instruction reads its registers when its stage comes and a late result is simply not there yet. Beyond that it is
// stricter than the chip: undefined registers, accesses too close to a lock, loop registers set too late and addresses outside the memory are errors.
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace aie_sim {

struct TileState {
  std::vector<uint8_t> data = std::vector<uint8_t>(65536, 0xA5);
  std::vector<uint8_t> program = std::vector<uint8_t>(16384, 0);
  std::array<int32_t, 16> locks{};
  // A semaphore lock: a negative amount is "at least that many, then take them".
  bool lock_change(uint32_t id, int32_t amount) {
    if (amount < 0 && locks[id] < -amount) return false;
    locks[id] += amount;
    return true;
  }
};

class Core {
 public:
  explicit Core(TileState& tile) : tile_(tile) {}
  std::string error;
  uint64_t cycles = 0, stalled = 0, multiplications = 0;
  uint32_t pc = 0;

  void step() {
    if (!error.empty()) return;
    ++cycles;
    Word w{};
    if (pc % 16 != 0 || pc + 16 > tile_.program.size()) return fail("program counter outside the program");
    std::memcpy(&w.low, &tile_.program[pc], 8);
    std::memcpy(&w.high, &tile_.program[pc + 8], 8);
    std::vector<Action> starting;
    if (!decode(w, starting)) return;
    for (const Action& a : starting) {
      if (a.kind != Kind::Lock) continue;
      const int64_t amount = scalar(a.a);
      if (!error.empty()) return;
      if (now_ - last_memory_ < 8 || now_ - last_lock_ < 8) return fail("lock instruction too close to a memory access or another lock");
      if (a.wait == (amount >= 0)) return fail("lock amount has the wrong sign");
      if (a.lock < 48) return fail("not a lock of this tile");
      if (!tile_.lock_change(a.lock - 48, static_cast<int32_t>(amount))) {
        ++stalled;
        return;  // the core stands still
      }
      last_lock_ = now_;
    }
    for (Action& a : starting) {
      if (a.kind == Kind::Load || a.kind == Kind::LoadWord || a.kind == Kind::Store || a.kind == Kind::StoreSums) {
        if (now_ - last_lock_ < 8) return fail("memory access too close after a lock instruction");
        last_memory_ = now_;
      }
      a.start = now_;
      if (a.kind != Kind::Lock) flight_.push_back(a);
    }
    ++now_;
    // Where the next bundle comes from.
    uint32_t next = pc + 16;
    const bool loop_end = loop_active() && pc == scalar_raw(kLe);
    if (jump_in_ > 0 && --jump_in_ == 0) next = jump_to_;
    if (loop_end) {
      if (now_ - 1 - last_loop_setup_ < 7) return fail("loop registers set too close to the loop's end");
      if (regs_[kLc].scalar > 1) next = static_cast<uint32_t>(regs_[kLs].scalar);
      --regs_[kLc].scalar;
    }
    pc = next;
    finish_cycle();
  }

 private:
  enum class Kind { Load, LoadWord, Store, StoreSums, Multiply, Set, Copy, AddImmediate, Add, And, Or, Lock, Jump };
  struct Word { uint64_t low, high; };
  // Register numbers of the simulator: r 0-31, p 32-39, x 40-51, dm 52-56, lc, ls, le.
  static constexpr int kLc = 57, kLs = 58, kLe = 59;
  struct Value {
    bool defined = false;
    int64_t scalar = 0;
    std::array<uint8_t, 64> vector{};
    std::array<int32_t, 64> sums{};
  };
  struct Action {
    Kind kind = Kind::Set;
    int dst = -1, a = -1, b = -1, c = -1;
    int64_t imm = 0;
    uint32_t lock = 0, part = 0;
    bool wait = false, accumulate = false, conditional = false;
    int64_t start = 0;
    uint32_t address = 0;
    Value value;
  };

  void fail(const std::string& what) {
    if (error.empty()) error = what + " at " + std::to_string(pc) + " (cycle " + std::to_string(cycles) + ")";
  }
  static uint64_t bits(const Word& w, uint32_t at, uint32_t count) {
    const uint64_t v = at >= 64 ? w.high >> (at - 64) : at == 0 ? w.low : (w.low >> at) | (w.high << (64 - at));
    return v & ((uint64_t{1} << count) - 1);
  }
  static uint64_t field(uint64_t v, uint32_t at, uint32_t count) { return (v >> at) & ((uint64_t{1} << count) - 1); }
  static int64_t sign(uint64_t v, uint32_t width) { return static_cast<int64_t>(v << (64 - width)) >> (64 - width); }
  int64_t scalar_raw(int reg) const { return regs_[static_cast<size_t>(reg)].scalar; }
  int64_t scalar(int reg) {
    const Value& v = regs_[static_cast<size_t>(reg)];
    if (!v.defined) fail("register " + std::to_string(reg) + " is read before it has a value");
    return v.scalar;
  }
  bool loop_active() const { return regs_[kLc].defined && regs_[kLs].defined && regs_[kLe].defined && regs_[kLc].scalar > 0; }
  int move_register(uint64_t code, bool destination) {
    if ((code & 3) == 1) return static_cast<int>(code >> 2);
    if ((code & 15) == 6) return 32 + static_cast<int>(code >> 4);
    if (destination && code == 0b1010111) return kLc;
    if (destination && code == 0b0001111) return kLs;
    if (destination && code == 0b0110111) return kLe;
    fail("unknown register code");
    return 0;
  }

  bool decode(const Word& w, std::vector<Action>& out) {
    if (!(w.low & 1)) return fail("not a 128-bit bundle"), false;
    if (bits(w, 70, 1) != 0) return fail("a reserved bit of the bundle is set"), false;
    const uint64_t vec = bits(w, 1, 26), st = bits(w, 71, 20), ldb = bits(w, 91, 17), lda = bits(w, 108, 20);
    const bool split = bits(w, 27, 1);
    Action a;
    if (lda != 0b1011001111) {
      a = Action();
      a.a = 32 + static_cast<int>(field(lda, 17, 3));
      const int64_t step = sign(field(lda, 13, 4), 4);
      const uint64_t how = field(lda, 11, 2);
      if (field(lda, 0, 7) == 0b0110111 && how == 3) {
        a.kind = Kind::Load, a.dst = 40 + static_cast<int>(field(lda, 7, 4)), a.imm = step * 64;
      } else if (field(lda, 0, 4) == 0b1101 && how == 1 && field(lda, 4, 2) == 2) {
        a.kind = Kind::LoadWord, a.dst = static_cast<int>(field(lda, 6, 5)), a.imm = step * 4;
      } else return fail("unknown instruction in load slot A"), false;
      out.push_back(a);
    }
    if (ldb != 0b100) {
      a = Action();
      a.kind = Kind::Load, a.a = 32 + static_cast<int>(field(ldb, 14, 3)), a.imm = sign(field(ldb, 10, 4), 4) * 64, a.dst = 40 + static_cast<int>(field(ldb, 4, 4));
      if (field(ldb, 0, 4) != 0b1101 || field(ldb, 8, 2) != 3) return fail("unknown instruction in load slot B"), false;
      out.push_back(a);
    }
    if (st != 0b1010110110) {
      a = Action();
      a.b = 32 + static_cast<int>(field(st, 17, 3)), a.imm = sign(field(st, 13, 4), 4) * 64;
      if (field(st, 11, 2) != 3) return fail("unknown instruction in the store slot"), false;
      if (field(st, 0, 7) == 0b0100110) a.kind = Kind::Store, a.a = 40 + static_cast<int>(field(st, 7, 4));
      else if (field(st, 0, 6) == 0b001101) a.kind = Kind::StoreSums, a.a = 52 + static_cast<int>(field(st, 8, 3)), a.part = static_cast<uint32_t>(field(st, 6, 2));
      else return fail("unknown instruction in the store slot"), false;
      out.push_back(a);
    }
    if (split) {
      const uint64_t alu = bits(w, 50, 20), mv = bits(w, 28, 22);
      if (alu != 0) {
        a = Action();
        if (field(alu, 0, 5) == 0b10000 && field(alu, 11, 3) == 0) {
          a.kind = Kind::Lock, a.lock = static_cast<uint32_t>(field(alu, 14, 6)), a.wait = field(alu, 10, 1), a.a = static_cast<int>(field(alu, 5, 5));
        } else if (field(alu, 0, 5) == 1 || field(alu, 0, 5) == 9 || field(alu, 0, 5) == 11) {
          a.kind = field(alu, 0, 5) == 1 ? Kind::Add : field(alu, 0, 5) == 9 ? Kind::And : Kind::Or;
          a.a = static_cast<int>(field(alu, 15, 5)), a.dst = static_cast<int>(field(alu, 10, 5)), a.b = static_cast<int>(field(alu, 5, 5));
        } else return fail("unknown instruction in the scalar slot"), false;
        out.push_back(a);
      }
      if (mv != 0b1101001010111) {
        a = Action();
        a.dst = move_register(field(mv, 15, 7), true);
        if (field(mv, 0, 8) == 0b111) a.kind = Kind::Copy, a.a = move_register(field(mv, 8, 7), false);
        else if (field(mv, 0, 2) == 0) a.kind = Kind::AddImmediate, a.a = static_cast<int>(field(mv, 10, 5)), a.imm = sign(field(mv, 2, 8), 8);
        else return fail("unknown instruction in the move slot"), false;
        out.push_back(a);
      }
    } else if (const uint64_t lng = bits(w, 28, 42); lng != 0) {
      a = Action();
      if (field(lng, 0, 3) == 1) {
        a.kind = Kind::Set, a.dst = move_register(field(lng, 15, 7), true), a.imm = sign((field(lng, 22, 20) << 12) | field(lng, 3, 12), 32);
      } else if (field(lng, 0, 17) == 0b010 && field(lng, 37, 5) == 0) {
        a.kind = Kind::Jump, a.imm = static_cast<int64_t>(field(lng, 17, 20));
      } else if (field(lng, 0, 17) == ((1u << 16) | 0b110)) {
        a.kind = Kind::Jump, a.conditional = true, a.a = static_cast<int>(field(lng, 37, 5)), a.imm = static_cast<int64_t>(field(lng, 17, 20));
      } else return fail("unknown long instruction"), false;
      out.push_back(a);
    }
    if (vec != 0b1110000) {
      a = Action();
      a.kind = Kind::Multiply, a.c = static_cast<int>(field(vec, 21, 5)), a.dst = 52 + static_cast<int>(field(vec, 18, 3));
      a.accumulate = field(vec, 15, 3) != 7;
      if (a.accumulate && field(vec, 15, 3) != field(vec, 18, 3)) return fail("sums go to another accumulator"), false;
      a.a = 40 + static_cast<int>(field(vec, 11, 4)), a.b = 40 + static_cast<int>(field(vec, 7, 4));
      if (field(vec, 0, 7) != 0b100) return fail("unknown vector instruction"), false;
      out.push_back(a);
    }
    if (jump_in_ > 0)
      for (const Action& x : out)
        if (x.kind == Kind::Jump) return fail("a jump in the delay slots of another"), false;
    return error.empty();
  }

  uint8_t* memory(uint32_t address, uint32_t size) {
    if (address % size != 0) return fail("address not aligned"), nullptr;
    if (address < 0x70000 || address + size > 0x80000) return fail("address " + std::to_string(address) + " outside the tile"), nullptr;
    return &tile_.data[address - 0x70000];
  }
  void write(int reg, const Value& v) {
    regs_[static_cast<size_t>(reg)] = v;
    regs_[static_cast<size_t>(reg)].defined = true;
    if (reg >= 57) last_loop_setup_ = now_ - 1;
  }

  // now_ is the time after the bundle that just started; a stage k of an instruction that started at s happens at s + k. Reads come before writes.
  void finish_cycle() {
    for (Action& a : flight_) {
      const int64_t stage = now_ - a.start;
      if (stage == 1) {
        switch (a.kind) {
          case Kind::Load:
          case Kind::LoadWord: a.address = static_cast<uint32_t>(scalar(a.a)) + (a.kind == Kind::LoadWord ? static_cast<uint32_t>(a.imm) : 0); break;
          case Kind::Store: a.address = static_cast<uint32_t>(scalar(a.b)), scalar(a.a), a.value.vector = regs_[static_cast<size_t>(a.a)].vector; break;
          case Kind::StoreSums:
            a.address = static_cast<uint32_t>(scalar(a.b)), scalar(a.a);
            std::memcpy(a.value.vector.data(), &regs_[static_cast<size_t>(a.a)].sums[a.part * 16], 64);
            break;
          case Kind::Multiply: {
            if (scalar(a.c) != 0x308) fail("unexpected multiplication mode");
            scalar(a.a), scalar(a.b), ++multiplications;
            const auto &l = regs_[static_cast<size_t>(a.a)].vector, &m = regs_[static_cast<size_t>(a.b)].vector;
            for (size_t i = 0; i < 8; ++i)
              for (size_t j = 0; j < 8; ++j) {
                int32_t sum = 0;
                for (size_t k = 0; k < 8; ++k) sum += int32_t{static_cast<int8_t>(l[i * 8 + k])} * static_cast<int8_t>(m[k * 8 + j]);
                a.value.sums[i * 8 + j] = sum;
              }
            break;
          }
          case Kind::Set: a.value.scalar = a.imm; break;
          case Kind::Copy: a.value.scalar = scalar(a.a); break;
          case Kind::AddImmediate: a.value.scalar = static_cast<int32_t>(scalar(a.a) + a.imm); break;
          case Kind::Add: a.value.scalar = static_cast<int32_t>(scalar(a.a) + scalar(a.b)); break;
          case Kind::And: a.value.scalar = scalar(a.a) & scalar(a.b); break;
          case Kind::Or: a.value.scalar = scalar(a.a) | scalar(a.b); break;
          case Kind::Jump:
            if (!a.conditional || scalar(a.a) != 0) jump_in_ = 5, jump_to_ = static_cast<uint32_t>(a.imm);
            break;
          case Kind::Lock: break;
        }
      }
      if (stage == 4 && a.kind == Kind::Multiply && a.accumulate) {
        scalar(a.dst);
        for (size_t i = 0; i < 64; ++i)
          a.value.sums[i] = static_cast<int32_t>(static_cast<uint32_t>(a.value.sums[i]) + static_cast<uint32_t>(regs_[static_cast<size_t>(a.dst)].sums[i]));
      }
      if (stage == 5 && a.kind == Kind::Load)
        if (const uint8_t* m = memory(a.address, 64)) std::memcpy(a.value.vector.data(), m, 64);
      if (stage == 5 && a.kind == Kind::LoadWord)
        if (const uint8_t* m = memory(a.address, 4)) {
          int32_t v;
          std::memcpy(&v, m, 4);
          a.value.scalar = v;
        }
      if (stage == 7 && (a.kind == Kind::Store || a.kind == Kind::StoreSums))
        if (uint8_t* m = memory(a.address, 64)) std::memcpy(m, a.value.vector.data(), 64);
    }
    for (size_t i = 0; i < flight_.size();) {
      Action& a = flight_[i];
      const int64_t stage = now_ - a.start;
      if (stage == 1 && (a.kind == Kind::Load || a.kind == Kind::Store || a.kind == Kind::StoreSums)) {
        Value v;
        v.scalar = static_cast<int64_t>(a.address) + a.imm;
        write(a.kind == Kind::Load ? a.a : a.b, v);
      }
      const bool loads = a.kind == Kind::Load || a.kind == Kind::LoadWord, stores = a.kind == Kind::Store || a.kind == Kind::StoreSums;
      const int64_t last = loads || stores ? 7 : a.kind == Kind::Multiply ? 6 : 1;
      if (stage < last) {
        ++i;
        continue;
      }
      if (!stores && a.kind != Kind::Jump) write(a.dst, a.value);
      flight_.erase(flight_.begin() + static_cast<std::ptrdiff_t>(i));
    }
  }

  TileState& tile_;
  std::array<Value, 60> regs_{};
  std::vector<Action> flight_;
  int64_t now_ = 0, last_memory_ = -100, last_lock_ = -100, last_loop_setup_ = -100;
  uint32_t jump_to_ = 0;
  int jump_in_ = 0;
};

}  // namespace aie_sim
