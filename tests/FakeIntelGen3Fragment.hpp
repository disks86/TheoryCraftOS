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

// A model of the Gen3 fragment pipeline's program execution, written from docs/Hardware/Intel/Gen3.md 11.10 alone (it includes nothing
// of the unit): it decodes the instruction words bit by bit, rejects every word the section forbids (unknown opcodes and register types,
// numbers outside their files, OC/OD other than 0, two distinct CONST registers in one instruction, undeclared T or S registers, T masks
// other than X, XY, XYZ, W, XYZW, declarations after code, non-zero must-be-zero dwords, more than 64/32/27 instructions, more than 4
// phases, a U register read in another phase than the one it was written in, a texture coordinate that is not R, T or U), and runs one
// pixel at a time in host floats.
//
// Assumptions where the section is open: a texture instruction samples through a callback the test supplies (the model has no texture
// memory); TEXKILL tests the first three coordinate channels or all four (Config::kill_tests_w, both run by the tests); U registers hold
// NaN after a phase boundary, so that a value read across one shows up in the results; the ALU computes in host single precision, not in
// the hardware's own precision.
#pragma once
#include <math.h>
#include <stdint.h>
#include <functional>
#include <string>
#include <vector>

namespace drivertest {

class FakeIntelGen3Fragment {
 public:
  struct Config {
    bool kill_tests_w = false;
  };
  // sampler, opcode (0x15 TEXLD, 0x16 TEXLDP, 0x17 TEXLDB), coordinate, result
  using Sampler = std::function<void(uint32_t, uint32_t, const float*, float*)>;
  struct Pixel {
    float t[11][4] = {};
    float constants[32][4] = {};
    Sampler sample;
  };
  struct Result {
    float oc[4] = {};
    float od[4] = {};
    bool killed = false;
    bool oc_written = false, od_written = false;
  };

  FakeIntelGen3Fragment() = default;
  explicit FakeIntelGen3Fragment(Config config) : config_(config) {}

  // Loads the instruction words (declarations first, no 0x7d05 header). False with violations() filled when a rule is broken.
  bool load(const uint32_t* words, uint32_t count) {
    violations_.clear();
    insts_.clear();
    declared_t_ = declared_s_ = 0;
    for (uint32_t& m : t_mask_) m = 0;
    if (count == 0 || count % 3 != 0) return violation("the program is not a whole number of 3-dword instructions"), false;
    const uint32_t k = count / 3;
    if (k > 64 + 32 + 27) violation("more instructions than 64 + 32 + 27");
    uint32_t alu = 0, tex = 0, decl = 0;
    bool code_seen = false;
    uint32_t phase = 1;
    uint32_t r_phase[16] = {}, u_phase[3] = {};
    for (uint32_t i = 0; i < k; ++i) {
      Inst in;
      in.w[0] = words[3 * i];
      in.w[1] = words[3 * i + 1];
      in.w[2] = words[3 * i + 2];
      in.op = (in.w[0] >> 24) & 0x1f;
      if (in.w[0] >> 29) violation("bits 31:29 of the first dword set");
      if (in.op == 0x19) {
        if (code_seen) violation("a declaration after code");
        ++decl;
        decode_declaration(in);
        continue;
      }
      code_seen = true;
      if (in.op > 0x19) {
        violation("unknown opcode");
        continue;
      }
      if (in.op == 0x11) violation("MOD is not used (its sign handling is undocumented)");
      if (in.op >= 0x15) {
        ++tex;
        decode_texture(in);
        const bool kill = in.op == 0x18;
        const bool to_output = !kill && (in.dst_type == 4 || in.dst_type == 5);
        const bool indirect = in.coord_type == 0 && r_phase[in.coord_nr & 15] == phase;
        phase += (to_output ? 1 : 0) + (indirect ? 1 : 0);
        if (in.coord_type == 6 && u_phase[in.coord_nr % 3] != phase) violation("U coordinate read in another phase than it was written");
        in.phase = phase;
        if (!kill) note_write(in.dst_type, in.dst_nr, phase, r_phase, u_phase);
      } else {
        ++alu;
        decode_alu(in);
        in.phase = phase;
        for (uint32_t s = 0; s < in.sources; ++s)
          if (in.src_type[s] == 6 && u_phase[in.src_nr[s] % 3] != phase) violation("U register read in another phase than it was written");
        if (in.op != 0) note_write(in.dst_type, in.dst_nr, phase, r_phase, u_phase);
      }
      insts_.push_back(in);
    }
    if (alu > 64) violation("more than 64 arithmetic instructions");
    if (tex > 32) violation("more than 32 texture instructions");
    if (decl > 27) violation("more than 27 declarations");
    if (phase > 4) violation("more than 4 phases");
    if (alu + tex == 0) violation("no instructions");
    phases_ = phase;
    return violations_.empty();
  }

  bool run(const Pixel& pixel, Result* out) const {
    float r[16][4], u[3][4], oc[4] = {}, od[4] = {};
    for (auto& v : r) for (float& c : v) c = 0;
    for (auto& v : u) for (float& c : v) c = NAN;
    Result res;
    uint32_t phase = 1;
    for (const Inst& in : insts_) {
      if (in.phase != phase) {
        for (auto& v : u) for (float& c : v) c = NAN;
        phase = in.phase;
      }
      auto reg = [&](uint32_t type, uint32_t nr) -> const float* {
        switch (type) {
          case 0: return r[nr & 15];
          case 1: return pixel.t[nr % 11];
          case 2: return pixel.constants[nr & 31];
          case 4: return oc;
          case 5: return od;
          case 6: return u[nr % 3];
          default: return r[0];
        }
      };
      auto dest = [&](uint32_t type, uint32_t nr) -> float* {
        switch (type) {
          case 0: return r[nr & 15];
          case 4: res.oc_written = true; return oc;
          case 5: res.od_written = true; return od;
          case 6: return u[nr % 3];
          default: return nullptr;
        }
      };
      if (in.op >= 0x15) {
        float coord[4];
        const float* c = reg(in.coord_type, in.coord_nr);
        for (uint32_t i = 0; i < 4; ++i) coord[i] = c[i];
        if (in.op == 0x18) {
          bool kill = coord[0] < 0 || coord[1] < 0 || coord[2] < 0;
          if (config_.kill_tests_w) kill = kill || coord[3] < 0;
          res.killed = res.killed || kill;
          continue;
        }
        float value[4] = {};
        if (pixel.sample) pixel.sample(in.sampler, in.op, coord, value);
        float* d = dest(in.dst_type, in.dst_nr);
        if (d) for (uint32_t i = 0; i < 4; ++i) d[i] = value[i];
        continue;
      }
      if (in.op == 0) continue;
      float s[3][4];
      for (uint32_t k = 0; k < in.sources; ++k) {
        const float* v = reg(in.src_type[k], in.src_nr[k]);
        for (uint32_t c = 0; c < 4; ++c) {
          const uint32_t sel = in.select[k][c];
          float x = sel < 4 ? v[sel] : sel == 4 ? 0.0f : 1.0f;
          s[k][c] = in.negate[k][c] ? -x : x;
        }
      }
      float result[4];
      for (uint32_t c = 0; c < 4; ++c) result[c] = compute(in.op, s, c);
      float* d = dest(in.dst_type, in.dst_nr);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!d || !(in.mask & (1u << c))) continue;
        float v = result[c];
        if (in.saturate) v = v < 0 ? 0.0f : v > 1 ? 1.0f : v;
        d[c] = v;
      }
    }
    for (uint32_t i = 0; i < 4; ++i) {
      res.oc[i] = oc[i];
      res.od[i] = od[i];
    }
    *out = res;
    return true;
  }

  const std::vector<std::string>& violations() const { return violations_; }
  uint32_t phases() const { return phases_; }
  uint32_t t_mask(uint32_t t) const { return t_mask_[t % 11]; }
  uint32_t declared_samplers() const { return declared_s_; }
  uint32_t sampler_type(uint32_t s) const { return sampler_type_[s & 15]; }

 private:
  struct Inst {
    uint32_t w[3] = {};
    uint32_t op = 0;
    uint32_t phase = 1;
    uint32_t dst_type = 0, dst_nr = 0, mask = 0;
    bool saturate = false;
    uint32_t sources = 0;
    uint32_t src_type[3] = {}, src_nr[3] = {};
    uint32_t select[3][4] = {};
    bool negate[3][4] = {};
    uint32_t sampler = 0, coord_type = 0, coord_nr = 0;
  };

  void violation(const std::string& what) { violations_.push_back(what); }

  static float compute(uint32_t op, const float s[3][4], uint32_t c) {
    switch (op) {
      case 0x01: return s[0][c] + s[1][c];
      case 0x02: return s[0][c];
      case 0x03: return s[0][c] * s[1][c];
      case 0x04: return s[0][c] * s[1][c] + s[2][c];
      case 0x05: return s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[2][0];
      case 0x06: return s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[0][2] * s[1][2];
      case 0x07: return s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[0][2] * s[1][2] + s[0][3] * s[1][3];
      case 0x08: return s[0][c] - floorf(s[0][c]);
      case 0x09: return 1.0f / s[0][0];
      case 0x0a: return 1.0f / sqrtf(fabsf(s[0][0]));
      case 0x0b: return exp2f(s[0][0]);
      case 0x0c: return log2f(fabsf(s[0][0]));
      case 0x0d: return s[0][c] >= 0 ? s[1][c] : s[2][c];
      case 0x0e: return fminf(s[0][c], s[1][c]);
      case 0x0f: return fmaxf(s[0][c], s[1][c]);
      case 0x10: return floorf(s[0][c]);
      case 0x12: return truncf(s[0][c]);
      case 0x13: return s[0][c] >= s[1][c] ? 1.0f : 0.0f;
      case 0x14: return s[0][c] < s[1][c] ? 1.0f : 0.0f;
      default: return NAN;
    }
  }

  static uint32_t source_count(uint32_t op) {
    static const uint32_t kCount[0x15] = {0, 2, 1, 2, 3, 3, 2, 2, 1, 1, 1, 1, 1, 3, 2, 2, 1, 1, 1, 2, 2};
    return op < 0x15 ? kCount[op] : 0;
  }

  static bool in_file(uint32_t type, uint32_t nr) {
    static const uint32_t kCount[7] = {16, 11, 32, 16, 1, 1, 3};
    return type < 7 && nr < kCount[type];
  }

  void check_read(uint32_t type, uint32_t nr) {
    if (!in_file(type, nr)) return violation("source register outside its file");
    if (type == 3) return violation("a sampler as an arithmetic source");
    if (type == 1 && !(declared_t_ & (1u << nr))) violation("T register read but not declared");
  }

  void decode_declaration(const Inst& in) {
    const uint32_t d0 = in.w[0];
    const uint32_t type = (d0 >> 19) & 7, nr = (d0 >> 14) & 15, mask = (d0 >> 10) & 15, sampler_type = (d0 >> 22) & 3;
    if (in.w[1] || in.w[2]) violation("D1 or D2 not zero");
    if (d0 & 0x3ff) violation("declaration bits 9:0 set");
    if (d0 & (1u << 18)) violation("declaration bit 18 set");
    if (type == 1) {
      if (nr > 10) return violation("T declaration above 10");
      if (mask != 1 && mask != 3 && mask != 7 && mask != 8 && mask != 15) violation("T declaration mask not X, XY, XYZ, W or XYZW");
      if ((nr == 8 || nr == 9) && (mask == 5 || mask == 9 || mask == 13)) violation("XZ, XW or XZW on diffuse/specular");
      if (sampler_type) violation("sampler type bits on a T declaration");
      if (declared_t_ & (1u << nr)) violation("T declared twice");
      declared_t_ |= 1u << nr;
      t_mask_[nr] = mask;
    } else if (type == 3) {
      if (mask) violation("channel mask on an S declaration");
      if (sampler_type > 2) violation("sampler type 3");
      if (declared_s_ & (1u << nr)) violation("S declared twice");
      declared_s_ |= 1u << nr;
      sampler_type_[nr] = sampler_type;
    } else {
      violation("declaration of a register that is neither T nor S");
    }
  }

  void decode_texture(Inst& in) {
    in.dst_type = (in.w[0] >> 19) & 7;
    in.dst_nr = (in.w[0] >> 14) & 15;
    in.sampler = in.w[0] & 15;
    in.coord_type = (in.w[1] >> 24) & 7;
    in.coord_nr = (in.w[1] >> 17) & 15;
    if (in.w[2]) violation("T2 not zero");
    if (in.w[1] & ~((7u << 24) | (15u << 17))) violation("T1 bits outside the coordinate fields");
    if (in.op == 0x18) {
      if (in.w[0] & ((7u << 19) | (15u << 14) | 15u)) violation("TEXKILL with a destination or sampler");
    } else {
      if (in.dst_type != 0 && in.dst_type != 4 && in.dst_type != 5 && in.dst_type != 6) violation("texture destination not R, OC, OD or U");
      if (!in_file(in.dst_type, in.dst_nr)) violation("texture destination outside its file");
      if (!(declared_s_ & (1u << in.sampler))) violation("sampler not declared");
    }
    if (in.coord_type != 0 && in.coord_type != 1 && in.coord_type != 6) violation("texture coordinate not R, T or U");
    if (!in_file(in.coord_type, in.coord_nr)) violation("coordinate outside its file");
    if (in.coord_type == 1 && !(declared_t_ & (1u << in.coord_nr))) violation("T coordinate not declared");
  }

  void decode_alu(Inst& in) {
    const uint32_t a0 = in.w[0], a1 = in.w[1], a2 = in.w[2];
    in.saturate = (a0 >> 22) & 1;
    in.dst_type = (a0 >> 19) & 7;
    in.dst_nr = (a0 >> 14) & 15;
    in.mask = (a0 >> 10) & 15;
    in.sources = source_count(in.op);
    if (a0 & (1u << 23)) violation("A0 bit 23 set");
    if (a0 & (1u << 18)) violation("A0 bit 18 set");
    if (a0 & 3) violation("A0 bits 1:0 set");
    in.src_type[0] = (a0 >> 7) & 7;
    in.src_nr[0] = (a0 >> 2) & 31;
    in.src_type[1] = (a1 >> 13) & 7;
    in.src_nr[1] = (a1 >> 8) & 31;
    in.src_type[2] = (a2 >> 21) & 7;
    in.src_nr[2] = (a2 >> 16) & 31;
    const uint32_t nibbles[3][4] = {{a1 >> 28, a1 >> 24, a1 >> 20, a1 >> 16}, {a1 >> 4, a1, a2 >> 28, a2 >> 24}, {a2 >> 12, a2 >> 8, a2 >> 4, a2}};
    for (uint32_t k = 0; k < 3; ++k)
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t n = nibbles[k][c] & 15;
        in.select[k][c] = n & 7;
        in.negate[k][c] = (n & 8) != 0;
        if (k < in.sources && (n & 7) > 5) violation("channel select above 5");
      }
    if (in.op == 0) {
      if (a0 || a1 || a2) violation("NOP with fields set");
      return;
    }
    if (in.dst_type != 0 && in.dst_type != 4 && in.dst_type != 5 && in.dst_type != 6) violation("destination not R, OC, OD or U");
    if (!in_file(in.dst_type, in.dst_nr)) violation("destination outside its file");
    if (in.mask == 0) violation("empty write mask");
    // Unused sources are zero bits.
    if (in.sources < 3 && (a2 & 0x00ffffff)) violation("source 2 bits set for an instruction with fewer sources");
    if (in.sources < 2 && ((a1 & 0xffff) || (a2 & 0xff000000))) violation("source 1 bits set for an instruction with fewer sources");
    if (in.sources < 1 && ((a0 & 0x3fc) || (a1 & 0xffff0000))) violation("source 0 bits set");
    int32_t constant = -1;
    for (uint32_t k = 0; k < in.sources; ++k) {
      check_read(in.src_type[k], in.src_nr[k]);
      if (in.src_type[k] != 2) continue;
      if (constant >= 0 && static_cast<uint32_t>(constant) != in.src_nr[k]) violation("two distinct CONST registers in one instruction");
      constant = static_cast<int32_t>(in.src_nr[k]);
    }
  }

  void note_write(uint32_t type, uint32_t nr, uint32_t phase, uint32_t* r_phase, uint32_t* u_phase) {
    if (type == 0) r_phase[nr & 15] = phase;
    if (type == 6) u_phase[nr % 3] = phase;
  }

  Config config_;
  std::vector<Inst> insts_;
  std::vector<std::string> violations_;
  uint32_t declared_t_ = 0, declared_s_ = 0, phases_ = 1;
  uint32_t t_mask_[11] = {};
  uint32_t sampler_type_[16] = {};
};

}  // namespace drivertest
