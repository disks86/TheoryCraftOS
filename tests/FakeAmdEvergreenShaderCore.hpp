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

// A model of the Evergreen / Cayman shader core for host tests: it decodes a program from its words, with the field positions typed
// here from docs/Hardware/AMD/EvergreenNorthernIslands.Opcodes.md section 1 and the opcode numbers of sections 2-4 (not from the
// unit's generated header), and runs it on a few lanes at once:
//
//   - the CF list from word 0 to END_OF_PROGRAM (Evergreen) or CF_END (Cayman); ALU clauses (bit 29 of CF word 1 set), TEX and VTX
//     clauses, EXPORT/EXPORT_DONE, JUMP/ELSE/POP with a stack of active masks, ALU_PUSH_BEFORE;
//   - ALU groups ending at LAST: every source of the group read before any result is written; literals after the group (as many
//     words as the highest literal channel + 1, padded to even); kcache selects through the clause's two sets; parameters 0x1C0+;
//     OP2 and OP3 forms; NEG, ABS, CLAMP, WRITE_MASK; predicates that update the active mask; KILLGT;
//   - the instructions the TGSI compiler emits, in single-precision host arithmetic (SIN/COS take turns, as on R700 and later);
//   - vertex fetches from per-buffer arrays (by the index in the source GPR), texture samples from a made-up function of the
//     coordinates, the opcode and the resource, parameters as three corner values interpolated with GPR 0's i/j.
//
// It also checks the rules the assembler must obey and counts violations (`problems`): a slot used twice, a GPR read-port conflict
// under the encoded bank swizzle, more than two (constant, pair) reads, a fetch clause above 16 instructions or reading what it writes,
// a fetch clause not on a 4-word boundary, Cayman copies with different sources, a missing end.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace drivertest {

class EvergreenShaderCore {
 public:
  static constexpr uint32_t kLanes = 4;
  struct Vec {
    uint32_t v[4] = {0, 0, 0, 0};
  };
  static uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }
  static float bitsf(uint32_t u) { return __builtin_bit_cast(float, u); }
  static Vec fvec(float x, float y, float z, float w) { return Vec{{fbits(x), fbits(y), fbits(z), fbits(w)}}; }

  struct Export {
    uint32_t type = 0, base = 0;
    Vec lane[kLanes];
    bool done = false;
  };

  explicit EvergreenShaderCore(bool cayman) : cayman_(cayman) {}

  // Inputs.
  Vec gpr0[kLanes];                                   // GPR 0 at the start (vertex: index in x, instance in w; pixel: i, j)
  std::vector<std::vector<Vec>> constants;            // [buffer][constant]
  std::vector<std::vector<Vec>> vertex_buffers;       // [resource - 144][vertex]
  std::vector<Vec> params[3];                         // [corner][parameter]: the three corner values
  std::vector<Vec> position;                          // pixel position written by the SPI, per lane, at `position_gpr`
  int32_t position_gpr = -1;

  // Outputs.
  std::vector<Export> exports;
  bool killed[kLanes] = {};
  uint32_t problems = 0;
  std::vector<std::string> notes;
  uint32_t alu_clauses = 0, tex_clauses = 0, vtx_clauses = 0, groups = 0, max_gpr = 0;
  std::vector<uint32_t> fetch_ops;                    // every fetch instruction: (clause kind << 8) | instruction

  bool run(const std::vector<uint32_t>& code) {
    code_ = code;
    for (uint32_t l = 0; l < kLanes; ++l) {
      for (auto& r : gpr_[l]) r = Vec{};
      gpr_[l][0] = gpr0[l];
      if (position_gpr >= 0 && l < position.size()) gpr_[l][position_gpr] = position[l];
    }
    uint32_t active = (1u << kLanes) - 1;
    std::vector<uint32_t> stack;
    uint32_t pc = 0;
    for (uint32_t steps = 0; steps < 10000; ++steps) {
      if (2 * pc + 1 >= code_.size()) return note("ran past the code");
      const uint32_t w0 = code_[2 * pc], w1 = code_[2 * pc + 1];
      if (w1 >> 29 & 1u) {   // ALU clause
        const uint32_t inst = w1 >> 26 & 0xF;
        if (inst == 9) stack.push_back(active);
        else if (inst != 8) return note("an ALU clause kind the compiler does not emit");
        kc_[0] = {w0 >> 30 & 3, w0 >> 22 & 0xF, w1 >> 2 & 0xFF};
        kc_[1] = {w1 & 3, w0 >> 26 & 0xF, w1 >> 10 & 0xFF};
        if (!alu_clause(2 * (w0 & 0x3FFFFF), (w1 >> 18 & 0x7F) + 1, &active)) return false;
        ++alu_clauses;
        ++pc;
        continue;
      }
      const uint32_t inst = w1 >> 22 & 0xFF;
      const bool eop = (w1 >> 21 & 1u) != 0;
      if ((w1 >> 31 & 1u) == 0) note("a CF instruction without BARRIER");
      switch (inst) {
        case 0x00: break;   // NOP
        case 0x01:
        case 0x02:
          if (!fetch_clause(inst == 0x01, 2 * (w0 & 0xFFFFFF), (w1 >> 10 & 0x3F) + 1, active)) return false;
          ++(inst == 0x01 ? tex_clauses : vtx_clauses);
          if (inst == 0x02 && cayman_) note("a VTX clause on Cayman");
          break;
        case 0x0A:   // JUMP
          if (active == 0) {
            for (uint32_t k = 0; k < (w1 & 7); ++k) {
              if (stack.empty()) return note("pop of an empty stack");
              active = stack.back();
              stack.pop_back();
            }
            pc = w0 & 0xFFFFFF;
            continue;
          }
          break;
        case 0x0D: {   // ELSE
          if (stack.empty()) return note("ELSE with an empty stack");
          active = stack.back() & ~active & ~killed_mask();
          if (active == 0) {
            for (uint32_t k = 0; k < (w1 & 7); ++k) {
              active = stack.back();
              stack.pop_back();
            }
            pc = w0 & 0xFFFFFF;
            continue;
          }
          break;
        }
        case 0x0E:   // POP
          for (uint32_t k = 0; k < (w1 & 7); ++k) {
            if (stack.empty()) return note("pop of an empty stack");
            active = stack.back();
            stack.pop_back();
          }
          active &= ~killed_mask();
          break;
        case 0x53:
        case 0x54: {   // EXPORT, EXPORT_DONE
          Export e;
          e.type = w0 >> 13 & 3;
          e.base = w0 & 0x1FFF;
          e.done = inst == 0x54;
          const uint32_t gpr = w0 >> 15 & 0x7F;
          for (uint32_t l = 0; l < kLanes; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
              const uint32_t sel = w1 >> (3 * c) & 7;
              e.lane[l].v[c] = sel < 4 ? gpr_[l][gpr].v[sel] : sel == 4 ? 0 : sel == 5 ? fbits(1.0f) : 0xDEADBEEF;
            }
          exports.push_back(e);
          break;
        }
        case 0x20:   // CF_END
          if (!cayman_) return note("CF_END on Evergreen");
          return finish(stack);
        default:
          return note("a CF instruction the compiler does not emit");
      }
      if (eop) {
        if (cayman_) return note("END_OF_PROGRAM on Cayman");
        return finish(stack);
      }
      ++pc;
    }
    return note("no end");
  }

  Vec reg(uint32_t lane, uint32_t gpr) const { return gpr_[lane][gpr]; }
  const Export* find_export(uint32_t type, uint32_t base) const {
    for (const Export& e : exports)
      if (e.type == type && e.base == base) return &e;
    return nullptr;
  }

  // The made-up texture: what SAMPLE* of resource `r` returns for coordinates (s, t, r, q) (q is the bias/LOD, not used by SAMPLE).
  static Vec texel(uint32_t inst, uint32_t resource, const float* coord) {
    const float kind = inst == 0x10 ? 0.f : inst == 0x11 ? 1.f : inst == 0x12 ? 2.f : inst == 0x13 ? 3.f : 9.f;
    const float q = (inst == 0x11 || inst == 0x12) ? coord[3] : 0.f;
    return fvec(coord[0] + 10.f * static_cast<float>(resource), coord[1] * 2.f, coord[2] + q, kind);
  }

 private:
  struct Kc {
    uint32_t mode, bank, line;
  };
  struct Dec {
    uint32_t sel[3], chan[3];
    bool neg[3], abs[3], rel[3];
    uint32_t dst_gpr, dst_chan, op, swizzle, pred_sel;
    bool op3, write, clamp, last, uexec, upred;
    uint32_t omod;
  };

  bool note(const std::string& n) {
    notes.push_back(n);
    ++problems;
    return false;
  }
  uint32_t killed_mask() const {
    uint32_t m = 0;
    for (uint32_t l = 0; l < kLanes; ++l) m |= killed[l] ? 1u << l : 0u;
    return m;
  }
  bool finish(const std::vector<uint32_t>& stack) {
    if (!stack.empty()) note("the stack is not empty at the end");
    return true;
  }

  static Dec decode(uint32_t w0, uint32_t w1) {
    Dec d{};
    d.sel[0] = w0 & 0x1FF;
    d.rel[0] = w0 >> 9 & 1;
    d.chan[0] = w0 >> 10 & 3;
    d.neg[0] = w0 >> 12 & 1;
    d.sel[1] = w0 >> 13 & 0x1FF;
    d.rel[1] = w0 >> 22 & 1;
    d.chan[1] = w0 >> 23 & 3;
    d.neg[1] = w0 >> 25 & 1;
    d.pred_sel = w0 >> 29 & 3;
    d.last = w0 >> 31 & 1;
    d.swizzle = w1 >> 18 & 7;
    d.dst_gpr = w1 >> 21 & 0x7F;
    d.dst_chan = w1 >> 29 & 3;
    d.clamp = w1 >> 31 & 1;
    d.op3 = (w1 >> 15 & 7) != 0;
    if (d.op3) {
      d.sel[2] = w1 & 0x1FF;
      d.rel[2] = w1 >> 9 & 1;
      d.chan[2] = w1 >> 10 & 3;
      d.neg[2] = w1 >> 12 & 1;
      d.op = w1 >> 13 & 0x1F;
      d.write = true;
    } else {
      d.abs[0] = w1 & 1;
      d.abs[1] = w1 >> 1 & 1;
      d.uexec = w1 >> 2 & 1;
      d.upred = w1 >> 3 & 1;
      d.write = w1 >> 4 & 1;
      d.omod = w1 >> 5 & 3;
      d.op = w1 >> 7 & 0x7FF;
    }
    return d;
  }
  // Operand counts and slot classes of the opcodes the compiler emits (companion section 2): 'A' any, 'V' vector, 'T' trans,
  // '4' four vector slots.
  struct OpRule {
    uint32_t sources;
    char eg, cm;
  };
  static bool rule(bool op3, uint32_t op, OpRule* r) {
    if (op3) {
      switch (op) {
        case 0x14: case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: *r = {3, 'A', 'A'}; return true;
        default: return false;
      }
    }
    switch (op) {
      case 0x00: case 0x01: case 0x02: case 0x05: case 0x06: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
      case 0x0E: case 0x0F: case 0x15: case 0x16: case 0x17: case 0x23: case 0x2D: case 0x30: case 0x31: case 0x32: case 0x34:
      case 0x35: case 0x36: case 0x37: case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
      case 0x45:
        *r = {2, 'A', 'A'};
        return true;
      case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x19: case 0x33: *r = {1, 'A', 'A'}; return true;
      case 0x1A: *r = {0, 'A', 'A'}; return true;
      case 0x50: *r = {1, 'V', 'V'}; return true;
      case 0x81: case 0x83: case 0x86: case 0x89: case 0x8A: case 0x8D: case 0x8E: *r = {1, 'T', 'T'}; return true;
      case 0x91: case 0x92: *r = {2, 'T', '4'}; return true;
      case 0x9A: case 0x9B: case 0x9C: *r = {1, 'T', 'V'}; return true;
      case 0xBF: case 0xC0: *r = {2, '4', '4'}; return true;
      case 0xD6: case 0xD7: *r = {2, '4', '4'}; return true;
      case 0xE0: *r = {1, 'V', 'V'}; return true;
      default: return false;
    }
  }

  uint32_t read(uint32_t lane, uint32_t sel, uint32_t chan, const uint32_t* literals, uint32_t nlit, bool* ok) {
    if (sel < 124) {
      max_gpr = sel > max_gpr ? sel : max_gpr;
      return gpr_[lane][sel].v[chan];
    }
    if (sel >= 128 && sel < 192) {
      const uint32_t set = (sel - 128) / 32, off = (sel - 128) % 32;
      const Kc& k = kc_[set];
      if (k.mode == 0 || (k.mode == 1 && off >= 16)) {
        *ok = note("a kcache select outside the locked lines");
        return 0;
      }
      const uint32_t index = k.line * 16 + off;
      if (k.bank >= constants.size() || index >= constants[k.bank].size()) return 0;
      return constants[k.bank][index].v[chan];
    }
    switch (sel) {
      case 0xF8: return 0;
      case 0xF9: return fbits(1.f);
      case 0xFA: return 1;
      case 0xFB: return 0xFFFFFFFF;
      case 0xFC: return fbits(0.5f);
      case 0xFD:
        if (chan >= nlit) {
          *ok = note("a literal past the group's literals");
          return 0;
        }
        return literals[chan];
      default:
        break;
    }
    if (sel >= 0x1C0 && sel < 0x200) return 0;   // parameters are read by the interpolation instructions themselves
    *ok = note("an unknown source select");
    return 0;
  }

  bool check_ports(const std::vector<Dec>& g, const std::vector<int>& slot) {
    // R600R700.md 11.10: GPR reads per (cycle, channel); trans constants.
    static const uint8_t vec[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}};
    static const uint8_t scl[4][3] = {{2, 1, 0}, {1, 2, 2}, {2, 1, 2}, {2, 2, 1}};
    int port[3][4];
    for (auto& c : port)
      for (int& p : c) p = -1;
    struct P {
      uint32_t sel, pair;
    };
    std::vector<P> pairs;
    for (size_t i = 0; i < g.size(); ++i) {
      const Dec& d = g[i];
      OpRule r{};
      rule(d.op3, d.op, &r);
      const bool trans = slot[i] == 4;
      uint32_t consts = 0;
      for (uint32_t j = 0; j < r.sources; ++j) consts += d.sel[j] >= 124;
      if (trans && consts > 2) note("more than two constants in the trans slot");
      for (uint32_t j = 0; j < r.sources; ++j) {
        const uint32_t sel = d.sel[j];
        if (sel >= 128 && sel < 192) {
          bool seen = false;
          for (const P& p : pairs) seen |= p.sel == sel && p.pair == d.chan[j] / 2;
          if (!seen) pairs.push_back({sel, d.chan[j] / 2});
        }
        if (sel >= 124) continue;
        const uint32_t cycle = trans ? scl[d.swizzle & 3][j] : vec[d.swizzle < 6 ? d.swizzle : 0][j];
        if (trans && cycle < consts) note("a trans GPR read before the constants");
        int& p = port[cycle][d.chan[j]];
        if (p >= 0 && p != static_cast<int>(sel)) note("a GPR read-port conflict");
        p = static_cast<int>(sel);
      }
    }
    if (pairs.size() > 2) note("more than two constant pairs in a group");
    return true;
  }

  bool alu_clause(uint32_t word, uint32_t slots, uint32_t* active) {
    const uint32_t end = word + 2 * slots;
    while (word < end) {
      std::vector<Dec> g;
      while (true) {
        if (word + 1 >= code_.size()) return note("an ALU clause past the code");
        g.push_back(decode(code_[word], code_[word + 1]));
        word += 2;
        if (g.back().last) break;
        if (g.size() > 5) return note("a group without LAST");
      }
      ++groups;
      uint32_t nlit = 0;
      for (const Dec& d : g) {
        OpRule r{};
        if (!rule(d.op3, d.op, &r)) return note("an ALU opcode the model does not know: " + std::to_string(d.op) + (d.op3 ? " (op3)" : ""));
        for (uint32_t j = 0; j < r.sources; ++j)
          if (d.sel[j] == 0xFD && d.chan[j] + 1 > nlit) nlit = d.chan[j] + 1;
      }
      const uint32_t lit_words = (nlit + 1) & ~1u;
      uint32_t literals[4] = {};
      for (uint32_t k = 0; k < nlit; ++k) literals[k] = code_[word + k];
      word += lit_words;
      // Slots: vector by DST_CHAN, the trans slot for trans-only instructions or a second use of a channel.
      std::vector<int> slot(g.size(), -1);
      bool used[5] = {};
      for (size_t i = 0; i < g.size(); ++i) {
        OpRule r{};
        rule(g[i].op3, g[i].op, &r);
        const char cls = cayman_ ? r.cm : r.eg;
        int s = static_cast<int>(g[i].dst_chan);
        if (cls == 'T' && !cayman_) s = 4;
        else if (used[s] && cls == 'A' && !cayman_) s = 4;
        if (used[s]) note("a slot used twice");
        used[s] = true;
        slot[i] = s;
        if (i > 0 && slot[i] < slot[i - 1]) note("slots out of order");
      }
      if (cayman_) {
        for (size_t i = 0; i < g.size(); ++i) {
          OpRule r{};
          rule(g[i].op3, g[i].op, &r);
          if (r.cm != 'T' && !(r.cm == '4' && r.eg == 'T')) continue;
          for (size_t k = 0; k < g.size(); ++k) {
            if (g[k].op != g[i].op || g[k].op3 != g[i].op3) continue;
            for (uint32_t j = 0; j < r.sources; ++j)
              if (g[k].sel[j] != g[i].sel[j] || g[k].chan[j] != g[i].chan[j] || g[k].neg[j] != g[i].neg[j] || g[k].abs[j] != g[i].abs[j])
                note("Cayman copies with different sources");
          }
          const uint32_t need = r.cm == '4' ? 4 : 3;
          uint32_t copies = 0;
          for (const Dec& d : g) copies += d.op == g[i].op && d.op3 == g[i].op3;
          if (copies < need) note("Cayman scalar instruction without its copies");
        }
      }
      check_ports(g, slot);
      // Execute: read everything, then write.
      struct Result {
        uint32_t lane[kLanes];
        bool write;
      };
      std::vector<Result> results(g.size());
      uint32_t kill = 0, pred_fail = 0;
      bool pred_update = false;
      for (uint32_t l = 0; l < kLanes; ++l) {
        uint32_t src[5][3];
        bool ok = true;
        for (size_t i = 0; i < g.size(); ++i) {
          OpRule r{};
          rule(g[i].op3, g[i].op, &r);
          for (uint32_t j = 0; j < r.sources; ++j) {
            uint32_t x = read(l, g[i].sel[j], g[i].chan[j], literals, nlit, &ok);
            if (g[i].abs[j]) x &= 0x7FFFFFFF;
            if (g[i].neg[j]) x ^= 0x80000000;
            src[i][j] = x;
          }
        }
        if (!ok) return false;
        for (size_t i = 0; i < g.size(); ++i) {
          const Dec& d = g[i];
          uint32_t out = 0;
          bool kill_lane = false, pred = false;
          if (!execute(d, g, src, i, l, &out, &kill_lane, &pred)) return false;
          if (d.clamp) {
            float f = bitsf(out);
            f = f != f ? 0.f : f < 0.f ? 0.f : f > 1.f ? 1.f : f;
            out = fbits(f);
          }
          results[i].lane[l] = out;
          results[i].write = d.write;
          if (kill_lane) kill |= 1u << l;
          if (d.uexec) {
            pred_update = true;
            if (!pred) pred_fail |= 1u << l;
          }
        }
      }
      for (size_t i = 0; i < g.size(); ++i) {
        if (!results[i].write) continue;
        if (g[i].dst_gpr >= 124) note("a write to a clause temporary");
        max_gpr = g[i].dst_gpr > max_gpr ? g[i].dst_gpr : max_gpr;
        for (uint32_t l = 0; l < kLanes; ++l)
          if (*active >> l & 1u) gpr_[l][g[i].dst_gpr].v[g[i].dst_chan] = results[i].lane[l];
      }
      for (uint32_t l = 0; l < kLanes; ++l)
        if ((kill >> l & 1u) && (*active >> l & 1u)) killed[l] = true;
      *active &= ~killed_mask();
      if (pred_update) *active &= ~pred_fail;
    }
    if (word != end) return note("an ALU clause count that does not end on a group");
    return true;
  }

  float interp(uint32_t lane, uint32_t param, uint32_t comp, float i, float j) const {
    (void)lane;
    if (param >= params[0].size()) return 0.f;
    const float a = bitsf(params[0][param].v[comp]), b = bitsf(params[1][param].v[comp]), c = bitsf(params[2][param].v[comp]);
    return a + i * (b - a) + j * (c - a);
  }

  bool execute(const Dec& d, const std::vector<Dec>& g, uint32_t (*src)[3], size_t i, uint32_t lane, uint32_t* out, bool* kill,
               bool* pred) {
    const uint32_t a = src[i][0], b = src[i][1], c = src[i][2];
    const float fa = bitsf(a), fb = bitsf(b), fc = bitsf(c);
    auto f = [&](float x) { *out = fbits(x); return true; };
    auto u = [&](uint32_t x) { *out = x; return true; };
    const int32_t ia = static_cast<int32_t>(a), ib = static_cast<int32_t>(b);
    if (d.op3) {
      switch (d.op) {
        case 0x14: { const float p = (fa == 0.f || fb == 0.f) ? 0.f : fa * fb; return f(p + fc); }   // MULADD (legacy)
        case 0x18: return f(fa * fb + fc);
        case 0x19: return u(fa == 0.f ? b : c);    // CNDE
        case 0x1A: return u(fa > 0.f ? b : c);     // CNDGT
        case 0x1B: return u(fa >= 0.f ? b : c);    // CNDGE
        case 0x1C: return u(a == 0 ? b : c);       // CNDE_INT
      }
      return note("op3");
    }
    switch (d.op) {
      case 0x00: return f(fa + fb);
      case 0x01: return f((fa == 0.f || fb == 0.f) ? 0.f : fa * fb);
      case 0x02: return f(fa * fb);
      case 0x05: return f(fa != fa ? fb : fb != fb ? fa : (fa > fb ? fa : fb));
      case 0x06: return f(fa != fa ? fb : fb != fb ? fa : (fa < fb ? fa : fb));
      case 0x08: return f(fa == fb ? 1.f : 0.f);
      case 0x09: return f(fa > fb ? 1.f : 0.f);
      case 0x0A: return f(fa >= fb ? 1.f : 0.f);
      case 0x0B: return f(fa != fb ? 1.f : 0.f);
      case 0x0C: return u(fa == fb ? ~0u : 0u);
      case 0x0D: return u(fa > fb ? ~0u : 0u);
      case 0x0E: return u(fa >= fb ? ~0u : 0u);
      case 0x0F: return u(fa != fb ? ~0u : 0u);
      case 0x10: return f(fa - floorf(fa));
      case 0x11: return f(truncf(fa));
      case 0x12: return f(ceilf(fa));
      case 0x13: return f(nearbyintf(fa));
      case 0x14: return f(floorf(fa));
      case 0x15: return u(static_cast<uint32_t>(ia >> (b & 31)));
      case 0x16: return u(a >> (b & 31));
      case 0x17: return u(a << (b & 31));
      case 0x19: return u(a);
      case 0x1A: return u(0);
      case 0x23: *pred = fa != fb; return u(fbits(*pred ? 1.f : 0.f));   // PRED_SETNE
      case 0x45: *pred = a != b; return u(*pred ? 1u : 0u);              // PRED_SETNE_INT
      case 0x2D: *kill = fa > fb; return u(0);                           // KILLGT
      case 0x30: return u(a & b);
      case 0x31: return u(a | b);
      case 0x32: return u(a ^ b);
      case 0x33: return u(~a);
      case 0x34: return u(a + b);
      case 0x35: return u(a - b);
      case 0x36: return u(static_cast<uint32_t>(ia > ib ? ia : ib));
      case 0x37: return u(static_cast<uint32_t>(ia < ib ? ia : ib));
      case 0x38: return u(a > b ? a : b);
      case 0x39: return u(a < b ? a : b);
      case 0x3A: return u(a == b ? ~0u : 0u);
      case 0x3B: return u(ia > ib ? ~0u : 0u);
      case 0x3C: return u(ia >= ib ? ~0u : 0u);
      case 0x3D: return u(a != b ? ~0u : 0u);
      case 0x3E: return u(a > b ? ~0u : 0u);
      case 0x3F: return u(a >= b ? ~0u : 0u);
      case 0x50: return u(static_cast<uint32_t>(static_cast<int32_t>(nearbyintf(fa))));   // FLT_TO_INT (rounds)
      case 0x9A: return u(fa <= 0.f ? 0u : static_cast<uint32_t>(nearbyintf(fa)));
      case 0x9B: return f(static_cast<float>(ia));
      case 0x9C: return f(static_cast<float>(a));
      case 0x81: return f(exp2f(fa));
      case 0x83: return f(log2f(fa));
      case 0x86: return f(1.f / fa);
      case 0x89: return f(1.f / sqrtf(fa));
      case 0x8A: return f(sqrtf(fa));
      case 0x8D: return f(sinf(fa * 6.2831853071795864f));
      case 0x8E: return f(cosf(fa * 6.2831853071795864f));
      case 0x91: return u(a * b);
      case 0x92: return u(static_cast<uint32_t>((static_cast<uint64_t>(a) * b) >> 32));
      case 0xBF: {   // DOT4_IEEE: the sum over the four vector slots, in every slot
        float sum = 0.f;
        for (size_t k = 0; k < g.size(); ++k)
          if (g[k].op == 0xBF && !g[k].op3) sum += bitsf(src[k][0]) * bitsf(src[k][1]);
        return f(sum);
      }
      case 0xC0: {   // CUBE: slot sources (z, y), (z, x), (x, z), (y, z): t, s, 2 * major axis, face
        float x = 0, y = 0, z = 0;
        for (size_t k = 0; k < g.size(); ++k) {
          if (g[k].op != 0xC0 || g[k].op3) continue;
          if (g[k].dst_chan == 0) z = bitsf(src[k][0]);
          if (g[k].dst_chan == 2) x = bitsf(src[k][0]);
          if (g[k].dst_chan == 3) y = bitsf(src[k][0]);
        }
        float sc, tc, ma, face;
        if (fabsf(x) >= fabsf(y) && fabsf(x) >= fabsf(z)) {
          ma = x, face = x >= 0 ? 0.f : 1.f, sc = x >= 0 ? -z : z, tc = -y;
        } else if (fabsf(y) >= fabsf(z)) {
          ma = y, face = y >= 0 ? 2.f : 3.f, sc = x, tc = y >= 0 ? z : -z;
        } else {
          ma = z, face = z >= 0 ? 4.f : 5.f, sc = z >= 0 ? x : -x, tc = -y;
        }
        const float r[4] = {tc, sc, 2.f * ma, face};
        return f(r[d.dst_chan]);
      }
      case 0xD6:
      case 0xD7: {   // INTERP_XY / INTERP_ZW: the pair's i (odd slot) and j (even slot)
        float iv = 0, jv = 0;
        for (size_t k = 0; k < g.size(); ++k) {
          if (g[k].op != d.op) continue;
          if ((g[k].dst_chan & 1u) == 0) jv = bitsf(src[k][0]);
          else iv = bitsf(src[k][0]);
        }
        if (d.sel[1] < 0x1C0) return note("INTERP without a parameter");
        return f(interp(lane, d.sel[1] - 0x1C0, d.dst_chan, iv, jv));
      }
      case 0xE0:   // INTERP_LOAD_P0
        if (d.sel[0] < 0x1C0) return note("INTERP_LOAD_P0 without a parameter");
        if (d.sel[0] - 0x1C0 >= params[0].size()) return u(0);
        return u(params[0][d.sel[0] - 0x1C0].v[d.chan[0]]);
    }
    return note("an opcode without semantics in the model");
  }

  bool fetch_clause(bool tex, uint32_t word, uint32_t count, uint32_t active) {
    if (word % 4 != 0) note("a fetch clause off a 4-word boundary");
    if (count > 16) note("a fetch clause above 16 instructions");
    std::vector<uint32_t> written;
    struct Pending {
      uint32_t gpr;
      Vec lane[kLanes];
      uint32_t sel[4];
    };
    std::vector<Pending> pending;
    for (uint32_t k = 0; k < count; ++k, word += 4) {
      if (word + 3 >= code_.size()) return note("a fetch clause past the code");
      const uint32_t w0 = code_[word], w1 = code_[word + 1], w2 = code_[word + 2];
      if (code_[word + 3] != 0) note("fetch word 3 not 0");
      const uint32_t inst = w0 & 0x1F;
      const bool vfetch = inst == 0;
      if (!tex && !vfetch) return note("a texture instruction in a VTX clause");
      const uint32_t src_gpr = w0 >> 16 & 0x7F;
      for (uint32_t r : written)
        if (r == src_gpr) note("a fetch reading what its clause writes");
      Pending p;
      p.gpr = vfetch ? (w1 & 0x7F) : (w1 & 0x7F);
      for (uint32_t c = 0; c < 4; ++c) p.sel[c] = w1 >> (9 + 3 * c) & 7;
      fetch_ops.push_back((tex ? 1u : 2u) << 8 | inst);
      for (uint32_t l = 0; l < kLanes; ++l) {
        Vec value;
        if (vfetch) {
          if ((w1 >> 21 & 1u) == 0) note("a vertex fetch without USE_CONST_FIELDS");
          const bool mega = (w0 >> 26) != 0 || (w2 >> 19 & 1u) != 0;
          if (cayman_ && mega) note("mega-fetch fields on Cayman");
          if (!cayman_ && ((w0 >> 26) != 15 || (w2 >> 19 & 1u) == 0)) note("a vertex fetch without MEGA_FETCH 16 bytes");
          const uint32_t buffer = w0 >> 8 & 0xFF;
          const uint32_t index = gpr_[l][src_gpr].v[w0 >> 24 & 3];
          if (buffer < 144 || buffer - 144 >= vertex_buffers.size() || index >= vertex_buffers[buffer - 144].size()) {
            note("a vertex fetch outside the buffers");
          } else {
            value = vertex_buffers[buffer - 144][index];
          }
        } else {
          float coord[4];
          for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t sel = w2 >> (20 + 3 * c) & 7;
            coord[c] = sel < 4 ? bitsf(gpr_[l][src_gpr].v[sel]) : sel == 4 ? 0.f : 1.f;
          }
          const uint32_t types = w1 >> 28 & 0xF;
          // Unnormalised coordinates (the array layer) are taken as they are; the model marks them by adding 1000 to the result.
          value = texel(inst, w0 >> 8 & 0xFF, coord);
          for (uint32_t c = 0; c < 3; ++c)
            if (!(types >> c & 1u)) value.v[3] = fbits(bitsf(value.v[3]) + 1000.f * static_cast<float>(c + 1));
          if ((w2 >> 15 & 0x1F) != (w0 >> 8 & 0xFF)) note("sampler and resource differ");
        }
        p.lane[l] = value;
      }
      written.push_back(p.gpr);
      pending.push_back(p);
    }
    for (const Pending& p : pending)
      for (uint32_t l = 0; l < kLanes; ++l) {
        if (!(active >> l & 1u)) continue;
        for (uint32_t c = 0; c < 4; ++c) {
          const uint32_t sel = p.sel[c];
          if (sel == 7) continue;
          gpr_[l][p.gpr].v[c] = sel < 4 ? p.lane[l].v[sel] : sel == 4 ? 0 : fbits(1.f);
        }
        max_gpr = p.gpr > max_gpr ? p.gpr : max_gpr;
      }
    return true;
  }

  bool cayman_;
  std::vector<uint32_t> code_;
  Vec gpr_[kLanes][128];
  Kc kc_[2] = {};
};

}  // namespace drivertest
