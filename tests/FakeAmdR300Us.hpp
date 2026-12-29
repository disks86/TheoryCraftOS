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

// A model of the R300/R400 fragment shader written from docs/Hardware/AMD/R300.md 11.10 (not from the driver): the US registers as a
// stream writes them (with the R400 code banks and extension words), and an interpreter that runs the nodes on one pixel: texture
// instructions through a sampler callback (sample, projective, LOD bias, kill), then the paired RGB/alpha ALU instructions with
// the argument selectors, modifiers, pre-subtract, operations, output modifiers and clamps, writing temporaries, colour outputs and
// depth. Constants are decoded from the 24-bit format. Anything outside the document's tables fails the run.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <vector>
#include "FakeAmdR300Stream.hpp"

namespace drivertest {

struct R300UsVec { float v[4] = {0, 0, 0, 0}; };

inline float r300_float24_to_float(uint32_t w) {
  if ((w & 0x7FFFFF) == 0) return 0.0f;
  const float sign = (w >> 23) & 1 ? -1.0f : 1.0f;
  const int e = static_cast<int>((w >> 16) & 0x7F) - 63;
  const float m = 1.0f + static_cast<float>(w & 0xFFFF) / 65536.0f;
  return sign * ldexpf(m, e);
}

struct R300UsModel {
  uint32_t config = 0, pixsize = 0, code_offset = 0, code_ext = 0, code_bank = 0, w_fmt = 0, fg_depth_src = 0;
  uint32_t code_addr[4] = {};
  uint32_t rgb_addr[512] = {}, alpha_addr[512] = {}, rgb_inst[512] = {}, alpha_inst[512] = {}, ext_addr[512] = {}, tex[512] = {};
  uint32_t constants[32][4] = {};
  bool code_ext_written = false, code_bank_written = false;
  bool ok = true;

  uint32_t bank() const { return (code_bank >> 4) & 1 ? code_bank & 0xF : 0; }

  void write(uint32_t reg, uint32_t value) {
    if (reg >= 0x4C00 && reg < 0x4E00) { constants[(reg - 0x4C00) / 16][(reg >> 2) & 3] = value; return; }
    if (reg >= 0x4610 && reg < 0x4620) { code_addr[(reg - 0x4610) / 4] = value; return; }
    if (reg >= 0x4620 && reg < 0x46A0) { tex[bank() * 32 + (reg - 0x4620) / 4] = value; return; }
    if (reg >= 0x46C0 && reg < 0x47C0) { rgb_addr[bank() * 64 + (reg - 0x46C0) / 4] = value; return; }
    if (reg >= 0x47C0 && reg < 0x48C0) { alpha_addr[bank() * 64 + (reg - 0x47C0) / 4] = value; return; }
    if (reg >= 0x48C0 && reg < 0x49C0) { rgb_inst[bank() * 64 + (reg - 0x48C0) / 4] = value; return; }
    if (reg >= 0x49C0 && reg < 0x4AC0) { alpha_inst[bank() * 64 + (reg - 0x49C0) / 4] = value; return; }
    if (reg >= 0x4AC0 && reg < 0x4BC0) { ext_addr[bank() * 64 + (reg - 0x4AC0) / 4] = value; return; }
    switch (reg) {
      case 0x4600: config = value; break;
      case 0x4604: pixsize = value; break;
      case 0x4608: code_offset = value; break;
      case 0x46B4: w_fmt = value; break;
      case 0x46B8: code_bank = value, code_bank_written = true; break;
      case 0x46BC: code_ext = value, code_ext_written = true; break;
      case 0x4BD8: fg_depth_src = value; break;
      default: break;
    }
  }
  void apply(const R300Stream& stream) {
    if (!stream.ok) ok = false;
    for (const R300StreamItem& item : stream.items)
      if (item.is_register) write(item.reg, item.value);
  }

  // The sampler: (unit, coordinates, operation 1 sample / 3 projective / 4 LOD bias) -> colour.
  using Sampler = std::function<R300UsVec(uint32_t, const R300UsVec&, uint32_t)>;

  struct Result {
    R300UsVec color[4];
    float depth = 0;
    bool killed = false;
    uint32_t alu_executed = 0, tex_executed = 0;
  };

  // `temps` holds the interpolated inputs as the RS block routed them (64 entries).
  Result run(std::vector<R300UsVec> temps, const Sampler& sample) {
    Result result;
    temps.resize(64);
    const uint32_t nodes = (config & 3) + 1;
    for (uint32_t n = 0; n < nodes; ++n) {
      const uint32_t reg = 4 - nodes + n;
      const uint32_t addr = code_addr[reg];
      const uint32_t alu_start = (addr & 63) | ((code_ext >> (6 + 6 * reg)) & 7) << 6;
      const uint32_t alu_size = (((addr >> 6) & 63) | ((code_ext >> (9 + 6 * reg)) & 7) << 6) + 1;
      const bool has_tex = n > 0 || ((config >> 3) & 1);
      if (has_tex) {
        const uint32_t tex_start = ((addr >> 12) & 31) | ((addr >> 24) & 15) << 5;
        const uint32_t tex_size = (((addr >> 17) & 31) | ((addr >> 28) & 15) << 5) + 1;
        std::vector<std::pair<uint32_t, R300UsVec>> writes;
        for (uint32_t t = tex_start; t < tex_start + tex_size; ++t) {
          if (t >= 512) { ok = false; return result; }
          const uint32_t w = tex[t];
          const uint32_t src = (w & 31) | ((w >> 19) & 1) << 5, dst = ((w >> 6) & 31) | ((w >> 20) & 1) << 5;
          const uint32_t unit = (w >> 11) & 15, op = (w >> 15) & 7;
          const R300UsVec coord = temps[src];
          ++result.tex_executed;
          if (op == 0) continue;
          if (op == 2) {
            for (float c : coord.v) result.killed |= c < 0;
            continue;
          }
          if (op > 4) { ok = false; return result; }
          temps[dst] = sample(unit, coord, op);
        }
      }
      for (uint32_t i = alu_start; i < alu_start + alu_size; ++i) {
        if (i >= 512) { ok = false; return result; }
        execute(i, temps, result);
        ++result.alu_executed;
        if (!ok) return result;
      }
    }
    return result;
  }

 private:
  R300UsVec fetch(uint32_t field, uint32_t high, const std::vector<R300UsVec>& temps) {
    R300UsVec r;
    if (field & 32) {
      const uint32_t c = field & 31;
      for (int k = 0; k < 4; ++k) r.v[k] = r300_float24_to_float(constants[c][k]);
      return r;
    }
    return temps[(field & 31) | high << 5];
  }
  static float presub(uint32_t mode, float s0, float s1) {
    switch (mode) {
      case 0: return 1.0f - 2.0f * s0;
      case 1: return s1 - s0;
      case 2: return s1 + s0;
      default: return 1.0f - s0;
    }
  }
  static float modify(float v, uint32_t mod) {
    switch (mod) {
      case 1: return -v;
      case 2: return fabsf(v);
      case 3: return -fabsf(v);
      default: return v;
    }
  }
  static float omod(float v, uint32_t m, bool& bad) {
    static const float kScale[7] = {1, 2, 4, 8, 0.5f, 0.25f, 0.125f};
    if (m > 6) { bad = true; return v; }
    return v * kScale[m];
  }

  void execute(uint32_t i, std::vector<R300UsVec>& temps, Result& result) {
    const uint32_t ra = rgb_addr[i], aa = alpha_addr[i], ri = rgb_inst[i], ai = alpha_inst[i], ext = ext_addr[i];
    R300UsVec rs[3], as[3];
    for (uint32_t k = 0; k < 3; ++k) {
      rs[k] = fetch((ra >> (6 * k)) & 63, (ext >> k) & 1, temps);
      as[k] = fetch((aa >> (6 * k)) & 63, (ext >> (4 + k)) & 1, temps);
    }
    const uint32_t rp = (ri >> 21) & 3, ap = (ai >> 21) & 3;
    float srcp[4];
    for (int k = 0; k < 3; ++k) srcp[k] = presub(rp, rs[0].v[k], rs[1].v[k]);
    srcp[3] = presub(ap, as[0].v[3], as[1].v[3]);

    auto rgb_arg = [&](uint32_t sel, uint32_t mod) {
      float o[3] = {0, 0, 0};
      if (sel <= 11) {
        const R300UsVec& s = rs[sel / 4];
        const uint32_t m = sel % 4;
        for (int k = 0; k < 3; ++k) o[k] = m == 0 ? s.v[k] : s.v[m - 1];
      } else if (sel <= 14) {
        for (float& x : o) x = as[sel - 12].v[3];
      } else if (sel == 15) {
        for (int k = 0; k < 3; ++k) o[k] = srcp[k];
      } else if (sel <= 19) {
        for (float& x : o) x = srcp[sel - 16];
      } else if (sel <= 22) {
        for (float& x : o) x = sel == 20 ? 0.0f : sel == 21 ? 1.0f : 0.5f;
      } else if (sel <= 25) {
        const R300UsVec& s = rs[sel - 23];
        o[0] = s.v[1], o[1] = s.v[2], o[2] = s.v[0];
      } else if (sel <= 28) {
        const R300UsVec& s = rs[sel - 26];
        o[0] = s.v[2], o[1] = s.v[0], o[2] = s.v[1];
      } else {
        const uint32_t k = sel - 29;
        o[0] = as[k].v[3], o[1] = rs[k].v[2], o[2] = rs[k].v[1];
      }
      for (float& x : o) x = modify(x, mod);
      return std::vector<float>{o[0], o[1], o[2]};
    };
    auto alpha_arg = [&](uint32_t sel, uint32_t mod) {
      float v = 0;
      if (sel <= 8) v = rs[sel / 3].v[sel % 3];
      else if (sel <= 11) v = as[sel - 9].v[3];
      else if (sel <= 15) v = srcp[sel - 12];
      else if (sel <= 18) v = sel == 16 ? 0.0f : sel == 17 ? 1.0f : 0.5f;
      else ok = false;
      return modify(v, mod);
    };
    std::vector<float> A = rgb_arg(ri & 31, (ri >> 5) & 3), B = rgb_arg((ri >> 7) & 31, (ri >> 12) & 3),
                       C = rgb_arg((ri >> 14) & 31, (ri >> 19) & 3);
    const float a = alpha_arg(ai & 31, (ai >> 5) & 3), b = alpha_arg((ai >> 7) & 31, (ai >> 12) & 3),
                c = alpha_arg((ai >> 14) & 31, (ai >> 19) & 3);
    const uint32_t rop = (ri >> 23) & 15, aop = (ai >> 23) & 15;
    const float dp3 = A[0] * B[0] + A[1] * B[1] + A[2] * B[2];
    const float dp4 = dp3 + a * b;
    float alpha = 0;
    switch (aop) {
      case 0: alpha = a * b + c; break;
      case 1: alpha = rop == 1 ? dp3 : dp4; break;
      case 2: alpha = a < b ? a : b; break;
      case 3: alpha = a > b ? a : b; break;
      case 5: alpha = c > 0.5f ? a : b; break;
      case 6: alpha = c < 0 ? b : a; break;
      case 7: alpha = a - floorf(a); break;
      case 8: alpha = exp2f(a); break;
      case 9: alpha = log2f(a); break;
      case 10: alpha = 1.0f / a; break;
      case 11: alpha = 1.0f / sqrtf(a); break;
      default: ok = false; return;
    }
    bool bad = false;
    alpha = omod(alpha, (ai >> 27) & 7, bad);
    if ((ai >> 30) & 1) alpha = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
    float rgb[3];
    for (int k = 0; k < 3; ++k) {
      switch (rop) {
        case 0: rgb[k] = A[k] * B[k] + C[k]; break;
        case 1: rgb[k] = dp3; break;
        case 2: rgb[k] = dp4; break;
        case 3: rgb[k] = A[0] * B[0] + A[1] * B[1] + C[k]; break;
        case 4: rgb[k] = A[k] < B[k] ? A[k] : B[k]; break;
        case 5: rgb[k] = A[k] > B[k] ? A[k] : B[k]; break;
        case 7: rgb[k] = C[k] > 0.5f ? A[k] : B[k]; break;
        case 8: rgb[k] = C[k] < 0 ? B[k] : A[k]; break;
        case 9: rgb[k] = A[k] - floorf(A[k]); break;
        case 10: rgb[k] = alpha; break;
        default: ok = false; return;
      }
      rgb[k] = omod(rgb[k], (ri >> 27) & 7, bad);
      if ((ri >> 30) & 1) rgb[k] = rgb[k] < 0 ? 0 : rgb[k] > 1 ? 1 : rgb[k];
    }
    if (bad) { ok = false; return; }
    const uint32_t rdst = ((ra >> 18) & 31) | ((ext >> 3) & 1) << 5, adst = ((aa >> 18) & 31) | ((ext >> 7) & 1) << 5;
    const uint32_t wmask = (ra >> 23) & 7, omask = (ra >> 26) & 7, rtarget = (ra >> 29) & 3, atarget = (aa >> 25) & 3;
    for (int k = 0; k < 3; ++k) {
      if (wmask & (1u << k)) temps[rdst].v[k] = rgb[k];
      if (omask & (1u << k)) result.color[rtarget].v[k] = rgb[k];
    }
    if ((aa >> 23) & 1) temps[adst].v[3] = alpha;
    if ((aa >> 24) & 1) result.color[atarget].v[3] = alpha;
    if ((aa >> 27) & 1) result.depth = alpha;
  }
};

}  // namespace drivertest

namespace drivertest {

// A model of the R500 fragment shader written from docs/Hardware/AMD/R300.md 11.11: the instruction and constant memories filled
// through GA_US_VECTOR_INDEX / GA_US_VECTOR_DATA, the control registers, and an interpreter for one pixel: ALU and output
// instructions (sources, inline constants, pre-subtract, swizzles, modifiers, operations, output modifiers, clamps, ALU result),
// texture instructions through a sampler (swizzles, write masks, kill), and flow control with the jump function over the ALU result
// and the loop counter of integer constant 0. It also checks the rules the hardware relies on: a texture result read before a
// semaphore wait, a derivative without the no-op before it, a last instruction that is not an output or does not wait.
struct R500UsModel {
  std::vector<uint32_t> code = std::vector<uint32_t>(512 * 6, 0);
  std::vector<uint32_t> constants = std::vector<uint32_t>(256 * 4, 0);
  uint32_t index = 0, word = 0;
  bool constant_port = false;
  uint32_t config = 0, pixsize = 0, fc_ctrl = 0, code_addr = 0, code_range = 0, code_offset = 0, int_const0 = 0;
  uint32_t w_fmt = 0, fg_depth_src = 0;
  bool ok = true;
  const char* why = "";

  void fail(const char* reason) { ok = false, why = reason; }

  void write(uint32_t reg, uint32_t value) {
    switch (reg) {
      case 0x4250: index = value & 0xFFFF, constant_port = (value >> 16) & 1, word = 0; break;
      case 0x4254:
        if (constant_port) {
          if (index >= 256) { fail("constant index"); break; }
          constants[index * 4 + word] = value;
          if (++word == 4) word = 0, ++index;
        } else {
          if (index >= 512) { fail("instruction index"); break; }
          code[index * 6 + word] = value;
          if (++word == 6) word = 0, ++index;
        }
        break;
      case 0x4600: config = value; break;
      case 0x4604: pixsize = value; break;
      case 0x4624: fc_ctrl = value; break;
      case 0x4630: code_addr = value; break;
      case 0x4634: code_range = value; break;
      case 0x4638: code_offset = value; break;
      case 0x4C00: int_const0 = value; break;
      case 0x46B4: w_fmt = value; break;
      case 0x4BD8: fg_depth_src = value; break;
      default: break;
    }
  }
  void apply(const R300Stream& stream) {
    if (!stream.ok) fail("stream");
    for (const R300StreamItem& item : stream.items)
      if (item.is_register) write(item.reg, item.value);
  }

  using Sampler = std::function<R300UsVec(uint32_t, const R300UsVec&, uint32_t)>;
  struct Result {
    R300UsVec color[4];
    float depth = 0;
    bool killed = false;
    uint32_t executed = 0;
  };

  static float bits_to_float(uint32_t b) { float v; memcpy(&v, &b, 4); return v; }

  Result run(std::vector<R300UsVec> temps, const Sampler& sample) {
    Result result;
    temps.resize(128);
    const uint32_t start = code_addr & 0x1FF, end = (code_addr >> 16) & 0x1FF;
    std::vector<bool> pending(128, false);
    bool alu_result = false;
    struct Loop { uint32_t begin; uint32_t count; };
    std::vector<Loop> loops;
    uint32_t pc = start;
    uint32_t steps = 0;
    if ((code[end * 6] & 3) != 1) fail("last instruction is not an output");
    if (!((code[end * 6] >> 2) & 1)) fail("last instruction does not wait");
    while (ok && pc <= end) {
      if (++steps > 100000) { fail("runaway"); break; }
      const uint32_t* w = &code[pc * 6];
      const uint32_t type = w[0] & 3;
      if ((w[0] >> 2) & 1) std::fill(pending.begin(), pending.end(), false);
      ++result.executed;
      auto read_temp = [&](uint32_t t) {
        if (pending[t & 127]) fail("texture result read before the semaphore wait");
        return temps[t & 127];
      };
      if (type == 3) {
        const uint32_t unit = (w[1] >> 16) & 15, op = (w[1] >> 22) & 7, src = w[2] & 127, dst = (w[2] >> 16) & 127;
        const R300UsVec s = read_temp(src);
        R300UsVec coord;
        for (int k = 0; k < 4; ++k) coord.v[k] = s.v[(w[2] >> (8 + 2 * k)) & 3];
        if (op == 2) {
          for (float c : coord.v) result.killed |= c < 0;
        } else if (op != 0) {
          if (op > 6) { fail("texture op"); break; }
          const R300UsVec t = sample(unit, coord, op);
          for (int k = 0; k < 4; ++k)
            if ((w[0] >> (11 + k)) & 1) temps[dst].v[k] = t.v[(w[2] >> (24 + 2 * k)) & 3];
          if ((w[1] >> 25) & 1) pending[dst] = true;
        }
        ++pc;
        continue;
      }
      if (type == 2) {
        const uint32_t op = w[2] & 7, func = (w[2] >> 8) & 0xFF, target = (w[3] >> 16) & 0x1FF;
        const bool else_jump = (w[2] >> 4) & 1, jump_any = (w[2] >> 5) & 1;
        const bool cond = (func >> ((alu_result ? 4u : 0u))) & 1;
        switch (op) {
          case 0:
            if (else_jump) pc = target;
            else if (jump_any) pc = target;
            else pc = cond ? target : pc + 1;
            break;
          case 1:
            loops.push_back({pc, int_const0 & 0xFF});
            pc = cond ? target : pc + 1;
            break;
          case 2:
            if (loops.empty()) { fail("end loop without loop"); break; }
            if (--loops.back().count > 0) pc = target;
            else loops.pop_back(), ++pc;
            break;
          case 5:
            if (loops.empty()) { fail("break without loop"); break; }
            if (cond) loops.pop_back(), pc = target;
            else ++pc;
            break;
          case 7: pc = cond ? target : pc + 1; break;
          default: fail("flow op"); break;
        }
        continue;
      }
      // ALU / output.
      if (pc > start && ((w[5] & 15) == 11 || (w[5] & 15) == 12 || (w[4] & 15) == 14 || (w[4] & 15) == 15)) {
        const uint32_t* p = &code[(pc - 1) * 6];
        if ((p[0] & 3) != 3 && !((p[0] >> 9) & 1)) fail("derivative without a no-op before it");
      }
      R300UsVec rs[3], as[3];
      auto fetch = [&](uint32_t bits) {
        R300UsVec r;
        const uint32_t v = bits & 0xFF, is_const = (bits >> 8) & 1;
        if (is_const) {
          for (int k = 0; k < 4; ++k) r.v[k] = bits_to_float(constants[v * 4 + k]);
        } else if (v & 0x80) {
          const uint32_t e = (v >> 3) & 15, m = v & 7;
          const float value = ldexpf(1.0f + m / 8.0f, static_cast<int>(e) - 7);
          for (float& x : r.v) x = value;
        } else {
          r = read_temp(v);
        }
        return r;
      };
      for (uint32_t k = 0; k < 3; ++k) rs[k] = fetch(w[1] >> (10 * k)), as[k] = fetch(w[2] >> (10 * k));
      auto presub = [](uint32_t mode, float s0, float s1) {
        return mode == 0 ? 1.0f - 2.0f * s0 : mode == 1 ? s1 - s0 : mode == 2 ? s1 + s0 : 1.0f - s0;
      };
      R300UsVec rp, ap;
      for (int k = 0; k < 4; ++k) rp.v[k] = presub(w[1] >> 30, rs[0].v[k], rs[1].v[k]), ap.v[k] = presub(w[2] >> 30, as[0].v[k], as[1].v[k]);
      auto pick = [&](const R300UsVec* srcs, const R300UsVec& srcp, uint32_t source, uint32_t swz) {
        const R300UsVec& s = source == 3 ? srcp : srcs[source];
        if (swz <= 3) return s.v[swz];
        if (swz == 4) return 0.0f;
        if (swz == 5) return 0.5f;
        if (swz == 6) return 1.0f;
        fail("swizzle 7");
        return 0.0f;
      };
      auto modify = [](float v, uint32_t mod) { return mod == 1 ? -v : mod == 2 ? fabsf(v) : mod == 3 ? -fabsf(v) : v; };
      auto rgb_arg = [&](uint32_t bits, float o[3]) {
        for (int k = 0; k < 3; ++k) o[k] = modify(pick(rs, rp, bits & 3, (bits >> (2 + 3 * k)) & 7), (bits >> 11) & 3);
      };
      auto alpha_arg = [&](uint32_t bits) { return modify(pick(as, ap, bits & 3, (bits >> 2) & 7), (bits >> 5) & 3); };
      float A[3], B[3], C[3];
      rgb_arg(w[3] & 0x1FFF, A), rgb_arg((w[3] >> 13) & 0x1FFF, B), rgb_arg((w[5] >> 12) & 0x1FFF, C);
      const float a = alpha_arg((w[4] >> 12) & 0x7F), b = alpha_arg((w[4] >> 19) & 0x7F), c = alpha_arg((w[5] >> 25) & 0x7F);
      const uint32_t rop = w[5] & 15, aop = w[4] & 15;
      const float dp3 = A[0] * B[0] + A[1] * B[1] + A[2] * B[2], dp4 = dp3 + a * b;
      float alpha = 0;
      switch (aop) {
        case 0: alpha = a * b + c; break;
        case 1: alpha = rop == 1 ? dp3 : dp4; break;
        case 2: alpha = a < b ? a : b; break;
        case 3: alpha = a > b ? a : b; break;
        case 5: alpha = c > 0.5f ? a : b; break;
        case 6: alpha = c < 0 ? b : a; break;
        case 7: alpha = a - floorf(a); break;
        case 8: alpha = exp2f(a); break;
        case 9: alpha = log2f(a); break;
        case 10: alpha = 1.0f / a; break;
        case 11: alpha = 1.0f / sqrtf(a); break;
        case 12: alpha = sinf(a * 6.28318530718f); break;
        case 13: alpha = cosf(a * 6.28318530718f); break;
        case 14: case 15: alpha = 0; break;   // derivatives of a single pixel
        default: fail("alpha op"); break;
      }
      static const float kScale[8] = {1, 2, 4, 8, 0.5f, 0.25f, 0.125f, 1};
      alpha *= kScale[(w[4] >> 26) & 7];
      if ((w[0] >> 20) & 1) alpha = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
      float rgb[3];
      for (int k = 0; k < 3; ++k) {
        switch (rop) {
          case 0: rgb[k] = A[k] * B[k] + C[k]; break;
          case 1: rgb[k] = dp3; break;
          case 2: rgb[k] = dp4; break;
          case 3: rgb[k] = A[0] * B[0] + A[1] * B[1] + C[k]; break;
          case 4: rgb[k] = A[k] < B[k] ? A[k] : B[k]; break;
          case 5: rgb[k] = A[k] > B[k] ? A[k] : B[k]; break;
          case 7: rgb[k] = C[k] > 0.5f ? A[k] : B[k]; break;
          case 8: rgb[k] = C[k] < 0 ? B[k] : A[k]; break;
          case 9: rgb[k] = A[k] - floorf(A[k]); break;
          case 10: rgb[k] = alpha; break;
          case 11: case 12: rgb[k] = 0; break;
          default: fail("rgb op"); break;
        }
        rgb[k] *= kScale[(w[3] >> 26) & 7];
        if ((w[0] >> 19) & 1) rgb[k] = rgb[k] < 0 ? 0 : rgb[k] > 1 ? 1 : rgb[k];
      }
      const uint32_t rdst = (w[5] >> 4) & 127, adst = (w[4] >> 4) & 127;
      for (int k = 0; k < 3; ++k) {
        if ((w[0] >> (11 + k)) & 1) temps[rdst].v[k] = rgb[k];
        if ((w[0] >> (15 + k)) & 1) result.color[(w[3] >> 29) & 3].v[k] = rgb[k];
      }
      if ((w[0] >> 14) & 1) temps[adst].v[3] = alpha;
      if ((w[0] >> 18) & 1) result.color[(w[4] >> 29) & 3].v[3] = alpha;
      if ((w[4] >> 31) & 1) result.depth = alpha;
      if ((w[3] >> 31) & 1) {
        const float v = (w[0] >> 21) & 1 ? alpha : rgb[0];
        switch ((w[0] >> 23) & 3) {
          case 0: alu_result = v == 0; break;
          case 1: alu_result = v < 0; break;
          case 2: alu_result = v >= 0; break;
          default: alu_result = v != 0; break;
        }
      }
      ++pc;
    }
    return result;
  }
};

}  // namespace drivertest
