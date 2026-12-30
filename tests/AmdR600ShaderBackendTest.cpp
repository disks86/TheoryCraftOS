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

// The TGSI compiler of the R600/R700 unit (AmdR600ShaderBackend). Every program is compiled for R600, RV610, RV670, RV770 and RV730
// and then run by a small model of the shader core written here from docs/Hardware/AMD/R600R700.md 11.10 and the Opcodes
// companion (its field positions): the CF list with ALU, TEX and export clauses, the execute-mask stack of PUSH/JUMP/ELSE/POP, KILL,
// ALU groups that read before they write, kcache sets, literals and inline constants, and the ALU instructions the compiler uses,
// with the R6xx / R7xx SIN/COS input conventions. Four lanes run each program with different inputs; the exports are compared with
// what TGSI says. Then the metadata, every refusal, truncated and bit-flipped program texts and several threads compiling at once.
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FakeAmdR600Alloc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600ShaderBackend.hpp"

using namespace hardware::amd_r600;
using amd_r600_test::FakeAmdR600Alloc;
using hardware::amd_radeon::Family;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kChips[] = {
    AmdR600Chip::for_tests(Family::R600, 0x9400), AmdR600Chip::for_tests(Family::RV610, 0x94C1),
    AmdR600Chip::for_tests(Family::RV670, 0x9501), AmdR600Chip::for_tests(Family::RV770, 0x9440),
    AmdR600Chip::for_tests(Family::RV730, 0x9490),
};

uint32_t bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
float fl(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}
bool near(float a, float b, float tolerance = 1e-4f) { return fabsf(a - b) <= tolerance * (1.0f + fabsf(b)); }

// --- The model of the shader core --------------------------------------------------------------------------------------------
constexpr uint32_t kLanes = 4;

struct Exported {
  bool written = false;
  uint32_t v[kLanes][4] = {};
  bool lane[kLanes] = {};
};

struct TexCall {
  uint32_t inst = 0, resource = 0, sampler = 0;
  bool normalized[4] = {};
};

struct Core {
  const AmdR600Chip* chip = nullptr;
  uint32_t gpr[kLanes][128][4] = {};
  uint32_t constant[64][4] = {};
  Exported pixel[64], position[64], parameter[64];
  bool killed[kLanes] = {};
  TexCall tex[16];
  uint32_t tex_count = 0;
  const char* error = nullptr;
  uint32_t cf_executed = 0;
};

bool r7(const Core& c) { return c.chip->r7xx(); }

AmdR600AluOp decode_alu(const Core& core, uint32_t w1, bool* op3) {
  const bool three = isa_r6::kSqAluWord1_Encoding.take(w1) != 0;
  *op3 = three;
  const uint32_t code = three ? (r7(core) ? isa_r7::kSqAluWord1Op3_AluInst.take(w1) : isa_r6::kSqAluWord1Op3_AluInst.take(w1))
                              : (r7(core) ? isa_r7::kSqAluWord1Op2_AluInst.take(w1) : isa_r6::kSqAluWord1Op2_AluInst.take(w1));
  for (uint32_t i = 0; i < kAluOpCount; ++i) {
    const AmdR600AluOpInfo& info = kAluOps[i];
    if ((info.sources == 3) == three && info.opcode == code) return static_cast<AmdR600AluOp>(i);
  }
  return AmdR600AluOp::AluNop;
}

struct Decoded {
  AmdR600AluOp op;
  uint32_t sources;
  uint32_t sel[3], chan[3];
  bool neg[3], abs[3];
  uint32_t dst, dst_chan;
  bool clamp, write, update_exec, update_pred;
};

float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : (v != v ? 0 : v); }

// Runs one ALU group for every active lane. Returns the words used (instructions and literals).
uint32_t run_group(Core& core, const uint32_t* w, uint32_t available, const uint32_t kc_bank[2], const uint32_t kc_addr[2],
                   const uint32_t kc_mode[2], bool active[kLanes], bool* group_pred) {
  Decoded d[5];
  uint32_t n = 0, literal_max = 0;
  bool any_literal = false;
  for (;;) {
    if (2 * n + 1 >= available || n == 5) {
      core.error = "group runs past the clause";
      return available;
    }
    const uint32_t w0 = w[2 * n], w1 = w[2 * n + 1];
    Decoded& x = d[n];
    bool op3 = false;
    x.op = decode_alu(core, w1, &op3);
    x.sources = alu_op_info(x.op).sources;
    x.sel[0] = isa_r6::kSqAluWord0_Src0Sel.take(w0);
    x.chan[0] = isa_r6::kSqAluWord0_Src0Chan.take(w0);
    x.neg[0] = isa_r6::kSqAluWord0_Src0Neg.take(w0);
    x.sel[1] = isa_r6::kSqAluWord0_Src1Sel.take(w0);
    x.chan[1] = isa_r6::kSqAluWord0_Src1Chan.take(w0);
    x.neg[1] = isa_r6::kSqAluWord0_Src1Neg.take(w0);
    x.sel[2] = op3 ? isa_r6::kSqAluWord1Op3_Src2Sel.take(w1) : 0;
    x.chan[2] = op3 ? isa_r6::kSqAluWord1Op3_Src2Chan.take(w1) : 0;
    x.neg[2] = op3 ? isa_r6::kSqAluWord1Op3_Src2Neg.take(w1) : false;
    x.abs[0] = !op3 && isa_r6::kSqAluWord1Op2_Src0Abs.take(w1);
    x.abs[1] = !op3 && isa_r6::kSqAluWord1Op2_Src1Abs.take(w1);
    x.abs[2] = false;
    x.dst = isa_r6::kSqAluWord1_DstGpr.take(w1);
    x.dst_chan = isa_r6::kSqAluWord1_DstChan.take(w1);
    x.clamp = isa_r6::kSqAluWord1_Clamp.take(w1);
    x.write = op3 || isa_r6::kSqAluWord1Op2_WriteMask.take(w1);
    x.update_exec = !op3 && isa_r6::kSqAluWord1Op2_UpdateExecuteMask.take(w1);
    x.update_pred = !op3 && isa_r6::kSqAluWord1Op2_UpdatePred.take(w1);
    for (uint32_t k = 0; k < x.sources; ++k) {
      if (x.sel[k] == kSelLiteral) {
        any_literal = true;
        literal_max = x.chan[k] > literal_max ? x.chan[k] : literal_max;
      }
      if (x.sel[k] == kSelPv || x.sel[k] == kSelPs) core.error = "PV/PS (the compiler does not use them)";
    }
    ++n;
    if (isa_r6::kSqAluWord0_Last.take(w0)) break;
  }
  const uint32_t literal_words = any_literal ? ((literal_max + 2) & ~1u) : 0;
  if (2 * n + literal_words > available) {
    core.error = "literals run past the clause";
    return available;
  }
  const uint32_t* literals = w + 2 * n;
  // Reduction: the four vector-slot copies of DOT4 / CUBE.
  uint32_t result[5][kLanes] = {};
  bool cond[kLanes] = {};
  auto value = [&](const Decoded& x, uint32_t k, uint32_t lane) -> uint32_t {
    const uint32_t sel = x.sel[k], chan = x.chan[k];
    uint32_t v = 0;
    if (sel < 128) v = core.gpr[lane][sel][chan];
    else if (sel < 192) {
      const uint32_t set = sel >= 160, index = sel - (set ? 160 : 128);
      if (kc_mode[set] == 0 || index >= 16 * kc_mode[set] || kc_bank[set] != 0) core.error = "constant outside the locked kcache lines";
      const uint32_t c = kc_addr[set] * 16 + index;
      v = c < 64 ? core.constant[c][chan] : 0;
    } else if (sel == kSelZero) v = 0;
    else if (sel == kSelOne) v = bits(1.0f);
    else if (sel == kSelOneInt) v = 1;
    else if (sel == kSelMinusOneInt) v = 0xFFFFFFFFu;
    else if (sel == kSelHalf) v = bits(0.5f);
    else if (sel == kSelLiteral) v = literals[chan];
    else core.error = "unknown source select";
    if (x.abs[k]) v &= 0x7FFFFFFFu;
    if (x.neg[k]) v ^= 0x80000000u;
    return v;
  };
  for (uint32_t lane = 0; lane < kLanes; ++lane) {
    if (!active[lane]) continue;
    for (uint32_t i = 0; i < n; ++i) {
      const Decoded& x = d[i];
      const uint32_t a = x.sources > 0 ? value(x, 0, lane) : 0, b = x.sources > 1 ? value(x, 1, lane) : 0, c = x.sources > 2 ? value(x, 2, lane) : 0;
      const float fa = fl(a), fb = fl(b), fc = fl(c);
      const int32_t ia = static_cast<int32_t>(a), ib = static_cast<int32_t>(b);
      uint32_t r = 0;
      using O = AmdR600AluOp;
      switch (x.op) {
        case O::Add: r = bits(fa + fb); break;
        case O::Mul: r = bits((fa == 0 || fb == 0) ? 0.0f : fa * fb); break;
        case O::MulIeee: r = bits(fa * fb); break;
        case O::MaxDx10: r = bits(fa > fb ? fa : fb); break;
        case O::MinDx10: r = bits(fa < fb ? fa : fb); break;
        case O::Sete: r = bits(fa == fb ? 1.0f : 0.0f); break;
        case O::Setne: r = bits(fa != fb ? 1.0f : 0.0f); break;
        case O::Setge: r = bits(fa >= fb ? 1.0f : 0.0f); break;
        case O::Setgt: r = bits(fa > fb ? 1.0f : 0.0f); break;
        case O::SeteDx10: r = fa == fb ? ~0u : 0; break;
        case O::SetneDx10: r = fa != fb ? ~0u : 0; break;
        case O::SetgeDx10: r = fa >= fb ? ~0u : 0; break;
        case O::SetgtDx10: r = fa > fb ? ~0u : 0; break;
        case O::Fract: r = bits(fa - floorf(fa)); break;
        case O::Trunc: r = bits(truncf(fa)); break;
        case O::Ceil: r = bits(ceilf(fa)); break;
        case O::Rndne: r = bits(rintf(fa)); break;
        case O::Floor: r = bits(floorf(fa)); break;
        case O::Mov: r = a; break;
        case O::AluNop: break;
        case O::Killgt: if (fa > fb) core.killed[lane] = true; break;
        case O::AndInt: r = a & b; break;
        case O::OrInt: r = a | b; break;
        case O::XorInt: r = a ^ b; break;
        case O::NotInt: r = ~a; break;
        case O::AddInt: r = a + b; break;
        case O::SubInt: r = a - b; break;
        case O::MaxInt: r = static_cast<uint32_t>(ia > ib ? ia : ib); break;
        case O::MinInt: r = static_cast<uint32_t>(ia < ib ? ia : ib); break;
        case O::MaxUint: r = a > b ? a : b; break;
        case O::MinUint: r = a < b ? a : b; break;
        case O::SeteInt: r = a == b ? ~0u : 0; break;
        case O::SetneInt: r = a != b ? ~0u : 0; break;
        case O::SetgtInt: r = ia > ib ? ~0u : 0; break;
        case O::SetgeInt: r = ia >= ib ? ~0u : 0; break;
        case O::SetgtUint: r = a > b ? ~0u : 0; break;
        case O::SetgeUint: r = a >= b ? ~0u : 0; break;
        case O::LshlInt: if (b > 31) core.error = "shift count above 31"; r = a << (b & 31); break;
        case O::LshrInt: if (b > 31) core.error = "shift count above 31"; r = a >> (b & 31); break;
        case O::AshrInt: if (b > 31) core.error = "shift count above 31"; r = static_cast<uint32_t>(ia >> (b & 31)); break;
        case O::FltToInt: r = static_cast<uint32_t>(static_cast<int32_t>(fa)); break;
        case O::FltToUint: r = fa <= 0 ? 0 : static_cast<uint32_t>(fa); break;
        case O::IntToFlt: r = bits(static_cast<float>(ia)); break;
        case O::UintToFlt: r = bits(static_cast<float>(a)); break;
        case O::ExpIeee: r = bits(exp2f(fa)); break;
        case O::LogIeee: r = bits(log2f(fa)); break;
        case O::RecipIeee: r = bits(1.0f / fa); break;
        case O::RecipsqrtIeee: r = bits(1.0f / sqrtf(fa)); break;
        case O::SqrtIeee: r = bits(sqrtf(fa)); break;
        case O::Sin:
        case O::Cos: {
          // R6xx: radians in [-pi, pi]; R7xx: the angle in turns in [-0.5, 0.5].
          const float lim = r7(core) ? 0.5f : 3.1415927f;
          if (fa < -lim * 1.0001f || fa > lim * 1.0001f) core.error = "SIN/COS input outside its range";
          const float rad = r7(core) ? fa * 6.2831853f : fa;
          r = bits(x.op == O::Sin ? sinf(rad) : cosf(rad));
          break;
        }
        case O::MulloUint: r = a * b; break;
        case O::MulhiUint: r = static_cast<uint32_t>((static_cast<uint64_t>(a) * b) >> 32); break;
        case O::Dot4Ieee: {
          float s = 0;
          for (uint32_t j = 0; j < n; ++j) {
            if (d[j].op == O::Dot4Ieee) s += fl(value(d[j], 0, lane)) * fl(value(d[j], 1, lane));
          }
          r = bits(s);
          break;
        }
        case O::Cube: {
          // The vector: x from the z slot's src0, y from the w slot's, z from the x slot's.
          float v3[3] = {0, 0, 0};
          for (uint32_t j = 0; j < n; ++j) {
            if (d[j].op != O::Cube) continue;
            if (d[j].dst_chan == 2) v3[0] = fl(value(d[j], 0, lane));
            if (d[j].dst_chan == 3) v3[1] = fl(value(d[j], 0, lane));
            if (d[j].dst_chan == 0) v3[2] = fl(value(d[j], 0, lane));
          }
          float ma, sc, tc, face;
          const float ax = fabsf(v3[0]), ay = fabsf(v3[1]), az = fabsf(v3[2]);
          if (az >= ax && az >= ay) { ma = v3[2]; face = v3[2] >= 0 ? 4 : 5; sc = v3[2] >= 0 ? v3[0] : -v3[0]; tc = -v3[1]; }
          else if (ay >= ax) { ma = v3[1]; face = v3[1] >= 0 ? 2 : 3; sc = v3[0]; tc = v3[1] >= 0 ? v3[2] : -v3[2]; }
          else { ma = v3[0]; face = v3[0] >= 0 ? 0 : 1; sc = v3[0] >= 0 ? -v3[2] : v3[2]; tc = -v3[1]; }
          const float out4[4] = {tc, sc, 2 * ma, face};
          r = bits(out4[x.dst_chan]);
          break;
        }
        case O::MuladdIeee: r = bits(fa * fb + fc); break;
        case O::Cndgt: r = fa > 0 ? b : c; break;
        case O::Cndge: r = fa >= 0 ? b : c; break;
        case O::CndeInt: r = a == 0 ? b : c; break;
        case O::PredSetne: cond[lane] = fa != fb; r = bits(cond[lane] ? 1.0f : 0.0f); break;
        case O::PredSetneInt: cond[lane] = a != b; r = cond[lane] ? 1 : 0; break;
        default: core.error = "an ALU instruction the model does not know"; break;
      }
      if (x.clamp) r = bits(clamp01(fl(r)));
      result[i][lane] = r;
    }
  }
  for (uint32_t lane = 0; lane < kLanes; ++lane) {
    if (!active[lane]) continue;
    for (uint32_t i = 0; i < n; ++i) {
      if (d[i].write) core.gpr[lane][d[i].dst][d[i].dst_chan] = result[i][lane];
      if (d[i].update_exec) {
        *group_pred = true;
        active[lane] = active[lane] && cond[lane];
      }
    }
  }
  return 2 * n + literal_words;
}

void run_tex(Core& core, const uint32_t* w, bool active[kLanes]) {
  // The fake texture: texel = (coordinate x, y, z, w as the instruction selects them) + (resource * 100) in .x.
  const uint32_t inst = isa_r6::kSqTexWord0_TexInst.take(w[0]);
  const uint32_t src = isa_r6::kSqTexWord0_SrcGpr.take(w[0]);
  const uint32_t dst = isa_r6::kSqTexWord1_DstGpr.take(w[1]);
  const uint32_t res = isa_r6::kSqTexWord0_ResourceId.take(w[0]);
  const uint32_t dsel[4] = {isa_r6::kSqTexWord1_DstSelX.take(w[1]), isa_r6::kSqTexWord1_DstSelY.take(w[1]),
                            isa_r6::kSqTexWord1_DstSelZ.take(w[1]), isa_r6::kSqTexWord1_DstSelW.take(w[1])};
  const uint32_t ssel[4] = {isa_r6::kSqTexWord2_SrcSelX.take(w[2]), isa_r6::kSqTexWord2_SrcSelY.take(w[2]),
                            isa_r6::kSqTexWord2_SrcSelZ.take(w[2]), isa_r6::kSqTexWord2_SrcSelW.take(w[2])};
  if (core.tex_count < 16) {
    TexCall& t = core.tex[core.tex_count++];
    t.inst = inst;
    t.resource = res;
    t.sampler = isa_r6::kSqTexWord2_SamplerId.take(w[2]);
    t.normalized[0] = isa_r6::kSqTexWord1_CoordTypeX.take(w[1]);
    t.normalized[1] = isa_r6::kSqTexWord1_CoordTypeY.take(w[1]);
    t.normalized[2] = isa_r6::kSqTexWord1_CoordTypeZ.take(w[1]);
    t.normalized[3] = isa_r6::kSqTexWord1_CoordTypeW.take(w[1]);
  }
  for (uint32_t lane = 0; lane < kLanes; ++lane) {
    if (!active[lane]) continue;
    float texel[4];
    for (uint32_t c = 0; c < 4; ++c) {
      texel[c] = ssel[c] < 4 ? fl(core.gpr[lane][src][ssel[c]]) : ssel[c] == 4 ? 0.0f : 1.0f;
    }
    texel[0] += 100.0f * static_cast<float>(res);
    for (uint32_t c = 0; c < 4; ++c) {
      if (dsel[c] < 4) core.gpr[lane][dst][c] = bits(texel[dsel[c]]);
      else if (dsel[c] == 4) core.gpr[lane][dst][c] = 0;
      else if (dsel[c] == 5) core.gpr[lane][dst][c] = bits(1.0f);
    }
  }
}

void run(Core& core, const List<uint32_t>& code) {
  const uint32_t* w = code.view().data();
  const uint32_t size = static_cast<uint32_t>(code.count());
  bool active[kLanes];
  for (bool& a : active) a = true;
  bool stack[32][kLanes];
  uint32_t depth = 0;
  auto alive = [&](uint32_t lane) { return !core.killed[lane]; };
  uint32_t pc = 0;
  for (uint32_t guard = 0; guard < 4096 && !core.error; ++guard) {
    if (2 * pc + 1 >= size) {
      core.error = "CF past the end";
      return;
    }
    ++core.cf_executed;
    const uint32_t w0 = w[2 * pc], w1 = w[2 * pc + 1];
    const uint32_t cf7 = isa_r6::kSqCfWord1_CfInst.take(w1);
    const bool eop = cf7 < 0x40 && isa_r6::kSqCfWord1_EndOfProgram.take(w1);   // (ALU clauses have no END_OF_PROGRAM bit)
    if (cf7 >= 0x40) {
      // ALU clause.
      const uint32_t kind = isa_r6::kSqCfAluWord1_CfInst.take(w1);
      const uint32_t addr = isa_r6::kSqCfAluWord0_Addr.take(w0), count = isa_r6::kSqCfAluWord1_Count.take(w1) + 1;
      const uint32_t bank[2] = {isa_r6::kSqCfAluWord0_KcacheBank0.take(w0), isa_r6::kSqCfAluWord0_KcacheBank1.take(w0)};
      const uint32_t mode[2] = {isa_r6::kSqCfAluWord0_KcacheMode0.take(w0), isa_r6::kSqCfAluWord1_KcacheMode1.take(w1)};
      const uint32_t kaddr[2] = {isa_r6::kSqCfAluWord1_KcacheAddr0.take(w1), isa_r6::kSqCfAluWord1_KcacheAddr1.take(w1)};
      if (kind == 0x09) {   // ALU_PUSH_BEFORE
        for (uint32_t l = 0; l < kLanes; ++l) stack[depth][l] = active[l];
        ++depth;
      } else if (kind != 0x08) {
        core.error = "an ALU clause kind the compiler does not emit";
        return;
      }
      uint32_t at = addr * 2;
      const uint32_t end = at + count * 2;
      if (end > size) {
        core.error = "ALU clause past the end";
        return;
      }
      bool pred = false;
      while (at < end && !core.error) at += run_group(core, w + at, end - at, bank, kaddr, mode, active, &pred);
      for (uint32_t l = 0; l < kLanes; ++l) active[l] = active[l] && alive(l);
      ++pc;
    } else {
      const uint32_t addr = isa_r6::kSqCfWord0_Addr.take(w0), pop = isa_r6::kSqCfWord1_PopCount.take(w1);
      bool any = false;
      for (uint32_t l = 0; l < kLanes; ++l) any |= active[l];
      auto pop_n = [&](uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
          if (depth == 0) {
            core.error = "stack underflow";
            return;
          }
          --depth;
          for (uint32_t l = 0; l < kLanes; ++l) active[l] = stack[depth][l] && alive(l);
        }
      };
      switch (cf7) {
        case 0x00: ++pc; break;                     // NOP
        case 0x13: ++pc; break;                     // CALL_FS: the test fills the fetch shader's registers
        case 0x01: {                                // TEX
          const uint32_t count = isa_r6::kSqCfWord1_Count.take(w1) + 1 + (r7(core) ? 8 * isa_r7::kSqCfWord1_Count_3.take(w1) : 0);
          for (uint32_t i = 0; i < count; ++i) {
            if (addr * 2 + 4 * i + 3 >= size) {
              core.error = "TEX clause past the end";
              return;
            }
            run_tex(core, w + addr * 2 + 4 * i, active);
          }
          ++pc;
          break;
        }
        case 0x0A:                                  // JUMP
          if (!any) {
            pop_n(pop);
            pc = addr;
          } else {
            ++pc;
          }
          break;
        case 0x0D: {                                // ELSE
          if (depth == 0) {
            core.error = "ELSE outside a push";
            return;
          }
          bool now = false;
          for (uint32_t l = 0; l < kLanes; ++l) {
            active[l] = stack[depth - 1][l] && !active[l] && alive(l);
            now |= active[l];
          }
          if (!now) {
            pop_n(pop);
            pc = addr;
          } else {
            ++pc;
          }
          break;
        }
        case 0x0E: pop_n(pop ? pop : 1); ++pc; break;   // POP
        case 0x27:
        case 0x28: {                                // EXPORT, EXPORT_DONE
          const uint32_t type = isa_r6::kSqCfAllocExportWord0_Type.take(w0), base = isa_r6::kSqCfAllocExportWord0_ArrayBase.take(w0);
          const uint32_t g = isa_r6::kSqCfAllocExportWord0_RwGpr.take(w0);
          const uint32_t sel[4] = {isa_r6::kSqCfAllocExportWord1Swiz_SelX.take(w1), isa_r6::kSqCfAllocExportWord1Swiz_SelY.take(w1),
                                   isa_r6::kSqCfAllocExportWord1Swiz_SelZ.take(w1), isa_r6::kSqCfAllocExportWord1Swiz_SelW.take(w1)};
          if (base >= 64) {
            core.error = "export base";
            return;
          }
          Exported& e = type == 0 ? core.pixel[base] : type == 1 ? core.position[base] : core.parameter[base];
          e.written = true;
          for (uint32_t l = 0; l < kLanes; ++l) {
            e.lane[l] = active[l];
            for (uint32_t c = 0; c < 4; ++c) {
              e.v[l][c] = sel[c] < 4 ? core.gpr[l][g][sel[c]] : sel[c] == 5 ? bits(1.0f) : sel[c] == 4 ? 0 : 0xDEADBEEFu;
            }
          }
          ++pc;
          break;
        }
        default:
          core.error = "a CF instruction the compiler does not emit";
          return;
      }
    }
    if (eop) {
      if (depth != 0) core.error = "stack not empty at the end";
      return;
    }
  }
  if (!core.error) core.error = "no END_OF_PROGRAM";
}

// --- Compiling ---------------------------------------------------------------------------------------------------------------
struct Compiled {
  explicit Compiled(FakeAmdR600Alloc& a) : binary(a), words(a) {}
  gpu::ShaderError error = gpu::ShaderError::None;
  gpu::ShaderBinary binary;
  List<uint32_t> words;
};

void compile(const AmdR600Chip& chip, FakeAmdR600Alloc& alloc, const char* text, bool fragment, Compiled& out,
             gpu::ShaderOptions options = {}) {
  AmdR600ShaderBackend backend(chip, alloc);
  gpu::ShaderSource source;
  source.stage = fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text, strlen(text));
  out.error = backend.compile(source, options, out.binary);
  out.words.clear();
  if (out.error != gpu::ShaderError::None) return;
  ConstByteView code = out.binary.code.view();
  CHECK(code.size() % 4 == 0);
  CHECK(code.size() == out.binary.metadata.code_bytes);
  for (uint64_t i = 0; i + 3 < code.size(); i += 4) {
    (void)out.words.push_back(static_cast<uint32_t>(code[i]) | static_cast<uint32_t>(code[i + 1]) << 8 |
                              static_cast<uint32_t>(code[i + 2]) << 16 | static_cast<uint32_t>(code[i + 3]) << 24);
  }
}

// Sets IN[i] of a vertex program (R(i + 1)) for every lane from `values(lane, i, c)`.
template <typename F>
void set_vertex_inputs(Core& core, uint32_t inputs, F values) {
  for (uint32_t l = 0; l < kLanes; ++l) {
    core.gpr[l][0][0] = l;          // vertex index
    core.gpr[l][0][3] = 10 + l;     // instance index
    for (uint32_t i = 0; i < inputs; ++i)
      for (uint32_t c = 0; c < 4; ++c) core.gpr[l][1 + i][c] = values(l, i, c);
  }
}

float in_value(uint32_t lane, uint32_t i, uint32_t c) {
  static const float kBase[4] = {0.5f, -1.25f, 2.0f, 3.75f};
  return kBase[c] * static_cast<float>(i + 1) + 0.375f * static_cast<float>(lane) - (c == 1 ? 0.5f * static_cast<float>(lane) : 0.0f);
}

// --- Tests -------------------------------------------------------------------------------------------------------------------

void test_arithmetic() {
  // Every float instruction with modifiers, swizzles, saturate, constants from several kcache lines and many distinct literals.
  const char* text =
      "VERT\n"
      "DCL IN[0]\n"
      "DCL IN[1]\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[0]\n"
      "DCL OUT[2], GENERIC[1]\n"
      "DCL OUT[3], GENERIC[2]\n"
      "DCL OUT[4], GENERIC[3]\n"
      "DCL OUT[5], GENERIC[4]\n"
      "DCL OUT[6], GENERIC[5]\n"
      "DCL CONST[0..40]\n"
      "DCL TEMP[0..3]\n"
      "IMM[0] FLT32 {0.25, 3.5, -7.0, 11.0}\n"
      "IMM[1] FLT32 {1.5, 2.5, 4.5, 8.5}\n"
      "IMM[2] FLT32 {-0.75, 0.125, 6.0, 1.0}\n"
      "0: MOV OUT[0], IN[0]\n"
      "1: ADD TEMP[0], IN[0], -IN[1].yxwz\n"
      "2: MUL TEMP[1], TEMP[0], CONST[0]\n"
      "3: MAD TEMP[2], CONST[17], CONST[33].wzyx, CONST[5]\n"
      "4: MAD TEMP[3], IMM[0], IMM[1], IMM[2]\n"
      "5: ADD OUT[1], TEMP[2], TEMP[3]\n"
      "6: DP4 OUT[2].x, IN[0], CONST[1]\n"
      "7: DP3 OUT[2].y, IN[1], TEMP[0]\n"
      "8: DP2 OUT[2].z, |IN[0]|, CONST[40]\n"
      "9: SUB OUT[2].w, IN[1].x, |IN[0].y|\n"
      "10: LRP OUT[3], |IN[0]|, IN[1], CONST[2]\n"
      "11: DIV OUT[4], IN[0], IN[1]\n"
      "12: XPD OUT[5], IN[0], IN[1]\n"
      "13: CMP OUT[6].x, IN[1].y, IMM[0].x, IMM[0].y\n"
      "14: SSG OUT[6].y, IN[1].y\n"
      "15: MAX OUT[6].z, IN[0].x, -IN[1].w\n"
      "16: MIN OUT[6].w, IN[0].x, IN[1].w\n"
      "17: MUL_SAT OUT[1].w, IN[0].w, IMM[1].x\n"
      "END\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Compiled c(alloc);
      compile(chip, alloc, text, false, c);
      CHECK(c.error == gpu::ShaderError::None);
      if (c.error != gpu::ShaderError::None) {
        printf("  %s: %s (line %u)\n", chip.family_name(), c.binary.message, c.binary.line);
        continue;
      }
      Core core;
      core.chip = &chip;
      for (uint32_t i = 0; i < 41; ++i)
        for (uint32_t k = 0; k < 4; ++k) core.constant[i][k] = bits(0.5f * static_cast<float>(i) - 1.0f + 0.25f * static_cast<float>(k));
      set_vertex_inputs(core, 2, [](uint32_t l, uint32_t i, uint32_t k) { return bits(in_value(l, i, k)); });
      run(core, c.words);
      CHECK(core.error == nullptr);
      if (core.error) printf("  %s: %s\n", chip.family_name(), core.error);
      if (getenv("R600_DUMP")) {
        printf("cf executed %u, %u words\n", core.cf_executed, static_cast<unsigned>(c.words.count()));
        for (uint64_t i = 0; i < c.words.count() && i < 80; i += 2) printf("  %3u: %08x %08x\n", static_cast<unsigned>(i), c.words[i], c.words[i + 1]);
      }
      auto C = [&](uint32_t i, uint32_t k) { return fl(core.constant[i][k]); };
      const float imm[3][4] = {{0.25f, 3.5f, -7.0f, 11.0f}, {1.5f, 2.5f, 4.5f, 8.5f}, {-0.75f, 0.125f, 6.0f, 1.0f}};
      for (uint32_t l = 0; l < kLanes; ++l) {
        auto I0 = [&](uint32_t k) { return in_value(l, 0, k); };
        auto I1 = [&](uint32_t k) { return in_value(l, 1, k); };
        const Exported& pos = core.position[60];
        CHECK(pos.written);
        for (uint32_t k = 0; k < 4; ++k) CHECK(near(fl(pos.v[l][k]), I0(k)));
        const uint32_t swz[4] = {1, 0, 3, 2};
        float t0[4];
        for (uint32_t k = 0; k < 4; ++k) t0[k] = I0(k) - I1(swz[k]);
        const Exported& g0 = core.parameter[0];
        for (uint32_t k = 0; k < 3; ++k) {
          const float t2 = C(17, k) * C(33, 3 - k) + C(5, k);
          const float t3 = imm[0][k] * imm[1][k] + imm[2][k];
          CHECK(near(fl(g0.v[l][k]), t2 + t3));
        }
        {
          float sat = I0(3) * 1.5f;
          sat = sat < 0 ? 0 : sat > 1 ? 1 : sat;
          CHECK(near(fl(g0.v[l][3]), sat));
        }
        const Exported& g1 = core.parameter[1];
        float dp4 = 0, dp3 = 0, dp2 = 0;
        for (uint32_t k = 0; k < 4; ++k) dp4 += I0(k) * C(1, k);
        for (uint32_t k = 0; k < 3; ++k) dp3 += I1(k) * t0[k];
        for (uint32_t k = 0; k < 2; ++k) dp2 += fabsf(I0(k)) * C(40, k);
        CHECK(near(fl(g1.v[l][0]), dp4));
        CHECK(near(fl(g1.v[l][1]), dp3));
        CHECK(near(fl(g1.v[l][2]), dp2));
        CHECK(near(fl(g1.v[l][3]), I1(0) - fabsf(I0(1))));
        const Exported& g2 = core.parameter[2];
        for (uint32_t k = 0; k < 4; ++k) {
          const float a = fabsf(I0(k));
          CHECK(near(fl(g2.v[l][k]), a * I1(k) + (1 - a) * C(2, k), 1e-3f));
        }
        const Exported& g3 = core.parameter[3];
        for (uint32_t k = 0; k < 4; ++k) CHECK(near(fl(g3.v[l][k]), I0(k) / I1(k)));
        const Exported& g4 = core.parameter[4];
        CHECK(near(fl(g4.v[l][0]), I0(1) * I1(2) - I0(2) * I1(1)));
        CHECK(near(fl(g4.v[l][1]), I0(2) * I1(0) - I0(0) * I1(2)));
        CHECK(near(fl(g4.v[l][2]), I0(0) * I1(1) - I0(1) * I1(0)));
        CHECK(fl(g4.v[l][3]) == 1.0f);
        const Exported& g5 = core.parameter[5];
        CHECK(fl(g5.v[l][0]) == (I1(1) < 0 ? 0.25f : 3.5f));
        CHECK(fl(g5.v[l][1]) == (I1(1) > 0 ? 1.0f : I1(1) < 0 ? -1.0f : 0.0f));
        CHECK(fl(g5.v[l][2]) == (I0(0) > -I1(3) ? I0(0) : -I1(3)));
        CHECK(fl(g5.v[l][3]) == (I0(0) < I1(3) ? I0(0) : I1(3)));
      }
      const gpu::ShaderMetadata& m = c.binary.metadata;
      CHECK(m.stage == gpu::ShaderBackendStage::Vertex);
      CHECK(m.constant_rows == 41);
      CHECK(m.attributes_used == 0x3);
      CHECK(m.target[kR600TargetParameters] == 6);
      CHECK(m.target[kR600TargetVertexGprs] == 3);
      CHECK(m.target[kR600TargetGeneration] == (chip.r7xx() ? 1u : 0u));
      CHECK(amd_r600_parameter_semantic(m, 0) == 1 && amd_r600_parameter_semantic(m, 5) == 6);
      CHECK(amd_r600_parameter_semantic(m, 6) == kAmdR600NoSemantic);
      CHECK(m.outputs[0].location == gpu::ShaderLink::kNoLocation && m.outputs[1].location == 0 && m.outputs[6].location == 5);
      CHECK(m.code_alignment == 256);
      const AmdR600ProgramInfo info = amd_r600_program_info(m);
      CHECK(info.num_gprs >= 3 && info.num_gprs <= 124);
      CHECK((info.resources & 0xFF) == info.num_gprs);
      CHECK(info.stack_size >= 1);   // vertex programs: 1 without flow control (11.10)
    }
    CHECK(alloc.live() == 0);
  }
}

void test_scalar() {
  const char* text =
      "VERT\n"
      "DCL IN[0]\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[0]\n"
      "DCL OUT[2], GENERIC[1]\n"
      "DCL TEMP[0]\n"
      "0: MOV OUT[0], IN[0]\n"
      "1: RCP OUT[1].x, IN[0].y\n"
      "2: RSQ OUT[1].y, IN[0].y\n"
      "3: SQRT OUT[1].z, IN[0].z\n"
      "4: EX2 OUT[1].w, IN[0].x\n"
      "5: LG2 OUT[2].x, IN[0].w\n"
      "6: POW OUT[2].y, IN[0].z, IN[0].x\n"
      "7: SIN OUT[2].z, IN[0].y\n"
      "8: COS OUT[2].w, IN[0].w\n"
      "9: RCP TEMP[0].xyzw, IN[0].zzzz\n"
      "10: ADD OUT[0].w, TEMP[0].x, TEMP[0].w\n"
      "END\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    compile(chip, alloc, text, false, c);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    Core core;
    core.chip = &chip;
    const float in[kLanes][4] = {{0.5f, -2.0f, 4.0f, 8.0f}, {1.5f, 3.0f, 0.25f, 0.5f}, {-1.0f, 10.0f, 9.0f, 100.0f}, {0.0f, -7.5f, 2.0f, 1.0f}};
    set_vertex_inputs(core, 1, [&](uint32_t l, uint32_t, uint32_t k) { return bits(in[l][k]); });
    run(core, c.words);
    CHECK(core.error == nullptr);
    if (core.error) printf("  %s: %s\n", chip.family_name(), core.error);
    for (uint32_t l = 0; l < kLanes; ++l) {
      const float* x = in[l];
      const Exported& a = core.parameter[0];
      const Exported& b = core.parameter[1];
      CHECK(near(fl(a.v[l][0]), 1.0f / x[1]));
      CHECK(near(fl(a.v[l][1]), 1.0f / sqrtf(fabsf(x[1]))));
      CHECK(near(fl(a.v[l][2]), sqrtf(x[2])));
      CHECK(near(fl(a.v[l][3]), exp2f(x[0])));
      CHECK(near(fl(b.v[l][0]), log2f(x[3])));
      CHECK(near(fl(b.v[l][1]), powf(x[2], x[0]), 1e-3f));
      CHECK(near(fl(b.v[l][2]) + 2.0f, sinf(x[1]) + 2.0f, 1e-3f));
      CHECK(near(fl(b.v[l][3]) + 2.0f, cosf(x[3]) + 2.0f, 1e-3f));
      CHECK(near(fl(core.position[60].v[l][3]), 2.0f / x[2]));
    }
  }
}

void test_integers() {
  const char* text =
      "VERT\n"
      "DCL IN[0]\n"
      "DCL IN[1], INSTANCEID\n"
      "DCL IN[2], VERTEXID\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[0]\n"
      "DCL OUT[2], GENERIC[1]\n"
      "DCL OUT[3], GENERIC[2]\n"
      "DCL OUT[4], GENERIC[3]\n"
      "DCL TEMP[0..1]\n"
      "IMM[0] UINT32 {3, 37, 4294967295, 2147483648}\n"
      "IMM[1] INT32 {-5, 7, 100000, 65537}\n"
      "0: MOV OUT[0], IN[0]\n"
      "1: F2I TEMP[0], IN[0]\n"
      "2: UADD OUT[1].x, TEMP[0].x, IMM[0].y\n"
      "3: UMUL OUT[1].y, TEMP[0].y, IMM[1].z\n"
      "4: UMAD OUT[1].z, TEMP[0].z, IMM[1].w, IMM[0].x\n"
      "5: UMUL_HI OUT[1].w, IMM[0].z, IMM[1].z\n"
      "6: SHL OUT[2].x, TEMP[0].x, IMM[0].y\n"
      "7: USHR OUT[2].y, IMM[0].w, IMM[0].y\n"
      "8: ISHR OUT[2].z, IMM[0].w, IMM[0].x\n"
      "9: INEG OUT[2].w, TEMP[0].y\n"
      "10: IMAX OUT[3].x, TEMP[0].x, IMM[1].x\n"
      "11: IMIN OUT[3].y, TEMP[0].x, IMM[1].x\n"
      "12: UMAX OUT[3].z, TEMP[0].x, IMM[1].x\n"
      "13: UMIN OUT[3].w, TEMP[0].x, IMM[1].x\n"
      "14: ISLT TEMP[1].x, TEMP[0].x, IMM[1].x\n"
      "15: USGE TEMP[1].y, TEMP[0].x, IMM[1].x\n"
      "16: UCMP OUT[4].x, TEMP[1].x, IMM[1].y, IMM[1].x\n"
      "17: XOR OUT[4].y, TEMP[1].y, IMM[0].x\n"
      "18: AND OUT[4].z, -TEMP[0].x, IMM[0].z\n"
      "19: OR OUT[4].w, IN[1].x, IN[2].x\n"
      "20: I2F OUT[0].w, |TEMP[0].x|\n"
      "21: NOT OUT[0].z, IMM[0].x\n"
      "END\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    compile(chip, alloc, text, false, c);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) {
      printf("  %s: %s (line %u)\n", chip.family_name(), c.binary.message, c.binary.line);
      continue;
    }
    Core core;
    core.chip = &chip;
    const float in[kLanes][4] = {{5.7f, -3.2f, 12.0f, 1.0f}, {-9.9f, 2.0f, 0.0f, 1.0f}, {100.0f, 70000.0f, 3.0f, 1.0f}, {-1.0f, 1.0f, -4.0f, 1.0f}};
    set_vertex_inputs(core, 1, [&](uint32_t l, uint32_t, uint32_t k) { return bits(in[l][k]); });
    run(core, c.words);
    CHECK(core.error == nullptr);
    if (core.error) printf("  %s: %s\n", chip.family_name(), core.error);
    CHECK(c.binary.metadata.attributes_used == 0x1);   // the system values are not fetched
    for (uint32_t l = 0; l < kLanes; ++l) {
      int32_t t[4];
      for (uint32_t k = 0; k < 4; ++k) t[k] = static_cast<int32_t>(in[l][k]);
      const uint32_t u0 = static_cast<uint32_t>(t[0]);
      const Exported& a = core.parameter[0];
      CHECK(a.v[l][0] == u0 + 37u);
      CHECK(a.v[l][1] == static_cast<uint32_t>(t[1]) * 100000u);
      CHECK(a.v[l][2] == static_cast<uint32_t>(t[2]) * 65537u + 3u);
      CHECK(a.v[l][3] == static_cast<uint32_t>((0xFFFFFFFFull * 100000ull) >> 32));
      const Exported& b = core.parameter[1];
      CHECK(b.v[l][0] == u0 << 5);
      CHECK(b.v[l][1] == 0x80000000u >> 5);
      CHECK(b.v[l][2] == static_cast<uint32_t>(static_cast<int32_t>(0x80000000u) >> 3));
      CHECK(b.v[l][3] == static_cast<uint32_t>(-t[1]));
      const Exported& d = core.parameter[2];
      CHECK(d.v[l][0] == static_cast<uint32_t>(t[0] > -5 ? t[0] : -5));
      CHECK(d.v[l][1] == static_cast<uint32_t>(t[0] < -5 ? t[0] : -5));
      CHECK(d.v[l][2] == (u0 > 0xFFFFFFFBu ? u0 : 0xFFFFFFFBu));
      CHECK(d.v[l][3] == (u0 < 0xFFFFFFFBu ? u0 : 0xFFFFFFFBu));
      const Exported& e = core.parameter[3];
      CHECK(e.v[l][0] == (t[0] < -5 ? 7u : static_cast<uint32_t>(-5)));
      CHECK(e.v[l][1] == ((u0 >= 0xFFFFFFFBu ? ~0u : 0u) ^ 3u));
      CHECK(e.v[l][2] == static_cast<uint32_t>(-t[0]));
      CHECK(e.v[l][3] == ((10u + l) | l));
      CHECK(fl(core.position[60].v[l][3]) == static_cast<float>(t[0] < 0 ? -t[0] : t[0]));
      CHECK(core.position[60].v[l][2] == ~3u);
    }
  }
}

void test_flow_and_kill() {
  // Nested IF / ELSE / ENDIF and UIF with lanes taking different paths, KILL_IF and KILL.
  const char* text =
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL IN[1], GENERIC[3], CONSTANT\n"
      "DCL OUT[0], COLOR\n"
      "DCL TEMP[0..1]\n"
      "IMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n"
      "IMM[1] UINT32 {0, 1, 2, 3}\n"
      "0: MOV TEMP[0], IMM[0].wwww\n"
      "1: IF IN[0].xxxx\n"
      "2:   MOV TEMP[0].x, IMM[0].x\n"
      "3:   IF IN[0].yyyy\n"
      "4:     MOV TEMP[0].y, IMM[0].y\n"
      "5:   ELSE\n"
      "6:     MOV TEMP[0].y, IMM[0].z\n"
      "7:   ENDIF\n"
      "8: ELSE\n"
      "9:   MOV TEMP[0].x, -IMM[0].x\n"
      "10: ENDIF\n"
      "11: F2U TEMP[1].x, IN[1].x\n"
      "12: UIF TEMP[1].xxxx\n"
      "13:   MOV TEMP[0].z, IN[1].y\n"
      "14: ENDIF\n"
      "15: KILL_IF IN[0].zwzw\n"
      "16: MOV OUT[0], TEMP[0]\n"
      "END\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    compile(chip, alloc, text, true, c);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) {
      printf("  %s: %s (line %u)\n", chip.family_name(), c.binary.message, c.binary.line);
      continue;
    }
    Core core;
    core.chip = &chip;
    const float in0[kLanes][4] = {{1, 1, 0, 0}, {1, 0, 1, 1}, {0, 5, -1, 0}, {0, 0, 0, -0.5f}};
    const float in1[kLanes][4] = {{0, 9, 0, 0}, {2, 8, 0, 0}, {1, 7, 0, 0}, {0, 6, 0, 0}};
    for (uint32_t l = 0; l < kLanes; ++l)
      for (uint32_t k = 0; k < 4; ++k) {
        core.gpr[l][0][k] = bits(in0[l][k]);
        core.gpr[l][1][k] = bits(in1[l][k]);
      }
    run(core, c.words);
    CHECK(core.error == nullptr);
    if (core.error) printf("  %s: %s\n", chip.family_name(), core.error);
    const Exported& col = core.pixel[0];
    CHECK(col.written);
    // Lane 0: x 1, y 2, z 4 (UIF false); lane 1: x 1, y 3, z 8; lane 2 killed (z < 0); lane 3 killed (w < 0).
    CHECK(col.lane[0] && col.lane[1] && !col.lane[2] && !col.lane[3]);
    CHECK(fl(col.v[0][0]) == 1 && fl(col.v[0][1]) == 2 && fl(col.v[0][2]) == 4 && fl(col.v[0][3]) == 4);
    CHECK(fl(col.v[1][0]) == 1 && fl(col.v[1][1]) == 3 && fl(col.v[1][2]) == 8);
    CHECK(fl(core.gpr[2][2][0]) == -1.0f || core.killed[2]);
    CHECK(core.killed[2] && core.killed[3] && !core.killed[0] && !core.killed[1]);
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.discards);
    CHECK(m.target[kR600TargetParameters] == 2);
    CHECK(m.target[kR600TargetFlat] == 0x2);
    CHECK(amd_r600_parameter_semantic(m, 0) == 1 && amd_r600_parameter_semantic(m, 1) == 4);
    CHECK(m.inputs[1].flat && m.inputs[1].location == 1);
    CHECK(m.color_outputs == 0x1 && m.outputs[0].location == 0);
    const AmdR600ProgramInfo info = amd_r600_program_info(m);
    CHECK(info.kills && info.pixel_exports == 1);
    CHECK(info.stack_size >= 1);   // two levels of IF
  }
  // An unconditional KILL in one branch.
  const char* kill_text =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n"
      "0: IF IN[0].xxxx\n1: KILL\n2: ENDIF\n3: MOV OUT[0], IN[0]\nEND\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    compile(chip, alloc, kill_text, true, c);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    Core core;
    core.chip = &chip;
    for (uint32_t l = 0; l < kLanes; ++l) core.gpr[l][0][0] = bits(l & 1 ? 1.0f : 0.0f);
    run(core, c.words);
    CHECK(core.error == nullptr);
    CHECK(!core.killed[0] && core.killed[1] && !core.killed[2] && core.killed[3]);
  }
}

void test_fragment_io_and_textures() {
  const char* text =
      "FRAG\n"
      "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n"
      "DCL IN[0], POSITION\n"
      "DCL IN[1], GENERIC[0]\n"
      "DCL IN[2], FACE\n"
      "DCL IN[3], COLOR[1]\n"
      "DCL OUT[0], COLOR\n"
      "DCL OUT[1], POSITION\n"
      "DCL SAMP[0..4]\n"
      "DCL SVIEW[0], 2D, FLOAT\n"
      "DCL SVIEW[1], CUBE, FLOAT\n"
      "DCL SVIEW[2], 2D_ARRAY, FLOAT\n"
      "DCL SVIEW[3], 1D, FLOAT\n"
      "DCL SVIEW[4], 3D, FLOAT\n"
      "DCL TEMP[0..5]\n"
      "0: TEX TEMP[0], IN[1], SAMP[0], 2D\n"
      "1: TXB TEMP[1], IN[1].yxzw, SAMP[1], CUBE\n"
      "2: TXL TEMP[2], IN[1], SAMP[2], 2D_ARRAY\n"
      "3: TEX_SAT TEMP[3].xy, -IN[1], SAMP[3], 1D\n"
      "4: TEX TEMP[4], IN[3], SAMP[4], 3D\n"
      "5: ADD TEMP[5], TEMP[0], TEMP[1]\n"
      "6: ADD TEMP[5], TEMP[5], TEMP[2]\n"
      "7: ADD TEMP[5].xy, TEMP[5], TEMP[3]\n"
      "8: ADD TEMP[5], TEMP[5], TEMP[4]\n"
      "9: MOV OUT[0], TEMP[5]\n"
      "10: MOV OUT[0].w, IN[2].x\n"
      "11: MOV OUT[1].z, IN[0].w\n"
      "END\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    gpu::ShaderOptions options;
    options.color_targets = 3;
    compile(chip, alloc, text, true, c, options);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) {
      printf("  %s: %s (line %u)\n", chip.family_name(), c.binary.message, c.binary.line);
      continue;
    }
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.target[kR600TargetParameters] == 2);
    CHECK(m.target[kR600TargetPositionGpr] == 2 && m.target[kR600TargetFaceGpr] == 3);
    CHECK(amd_r600_parameter_semantic(m, 0) == 1 && amd_r600_parameter_semantic(m, 1) == 0x41);
    CHECK(m.inputs[0].location == gpu::ShaderLink::kNoLocation && m.inputs[2].location == gpu::ShaderLink::kNoLocation);
    CHECK(m.inputs[1].location == 0 && m.inputs[3].location == 1);
    CHECK(m.samplers_used == 0x1F);
    CHECK(m.color_outputs == 0x7);
    CHECK(m.writes_depth);
    const AmdR600ProgramInfo info = amd_r600_program_info(m);
    CHECK(info.pixel_exports == 3 && info.exports_depth);
    Core core;
    core.chip = &chip;
    const float coords[kLanes][4] = {{0.25f, 0.5f, 2.0f, 1.5f}, {-0.75f, 0.125f, -3.0f, 0.0f}, {0.9f, -0.95f, 0.5f, -1.0f}, {0.1f, 0.2f, 0.3f, 0.4f}};
    for (uint32_t l = 0; l < kLanes; ++l) {
      for (uint32_t k = 0; k < 4; ++k) {
        core.gpr[l][0][k] = bits(coords[l][k]);                    // GENERIC[0]
        core.gpr[l][1][k] = bits(coords[l][(k + 1) & 3] * 2.0f);   // COLOR[1]
        core.gpr[l][2][k] = bits(static_cast<float>(k + 1) * 10.0f + static_cast<float>(l));   // position (w = clip w)
      }
      core.gpr[l][3][0] = l & 1 ? 0u : ~0u;   // face: front on lanes 0 and 2
    }
    run(core, c.words);
    CHECK(core.error == nullptr);
    if (core.error) printf("  %s: %s\n", chip.family_name(), core.error);
    // The texture calls: the opcodes, resource and sampler ids, the coordinate types of the targets.
    CHECK(core.tex_count == 5);
    uint32_t sample = 0, sample_lb = 0, sample_l = 0;
    CHECK(fetch_op_value(AmdR600FetchOp::Sample, chip.generation(), &sample));
    CHECK(fetch_op_value(AmdR600FetchOp::SampleLb, chip.generation(), &sample_lb));
    CHECK(fetch_op_value(AmdR600FetchOp::SampleL, chip.generation(), &sample_l));
    for (uint32_t i = 0; i < core.tex_count; ++i) {
      const TexCall& t = core.tex[i];
      CHECK(t.resource == t.sampler);
      CHECK(t.inst == (t.resource == 1 ? sample_lb : t.resource == 2 ? sample_l : sample));
      CHECK(t.normalized[0] && t.normalized[1]);
      CHECK(t.normalized[2] == (t.resource != 2));
    }
    for (uint32_t l = 0; l < kLanes; ++l) {
      const float* g = coords[l];
      float expect[4] = {0, 0, 0, 0};
      // 2D at (x, y): x + 0, y, 0, 0.
      const float t0[4] = {g[0], g[1], 0, 0};
      // Cube at (y, x, z) with the bias in w: s, t = sc, tc / |2 ma| + 1.5, face, bias.
      float t1[4];
      {
        const float v[3] = {g[1], g[0], g[2]};
        float ma, sc, tc, face;
        const float ax = fabsf(v[0]), ay = fabsf(v[1]), az = fabsf(v[2]);
        if (az >= ax && az >= ay) { ma = v[2]; face = v[2] >= 0 ? 4 : 5; sc = v[2] >= 0 ? v[0] : -v[0]; tc = -v[1]; }
        else if (ay >= ax) { ma = v[1]; face = v[1] >= 0 ? 2 : 3; sc = v[0]; tc = v[1] >= 0 ? v[2] : -v[2]; }
        else { ma = v[0]; face = v[0] >= 0 ? 0 : 1; sc = v[0] >= 0 ? -v[2] : v[2]; tc = -v[1]; }
        const float inv = 1.0f / fabsf(2 * ma);
        t1[0] = sc * inv + 1.5f + 100.0f;
        t1[1] = tc * inv + 1.5f;
        t1[2] = face;
        t1[3] = g[3];
      }
      const float t2[4] = {g[0] + 200.0f, g[1], g[2], g[3]};
      float t3[4] = {-g[0] + 300.0f, 0, 0, 0};
      for (float& v : t3) v = v < 0 ? 0 : v > 1 ? 1 : v;
      const float c1[4] = {coords[l][1] * 2, coords[l][2] * 2, coords[l][3] * 2, coords[l][0] * 2};
      const float t4[4] = {c1[0] + 400.0f, c1[1], c1[2], 0};
      for (uint32_t k = 0; k < 4; ++k) expect[k] = t0[k] + t1[k] + t2[k] + (k < 2 ? t3[k] : 0) + t4[k];
      for (uint32_t target = 0; target < 3; ++target) {
        const Exported& col = core.pixel[target];
        CHECK(col.written);
        for (uint32_t k = 0; k < 3; ++k) CHECK(near(fl(col.v[l][k]), expect[k], 1e-3f));
        CHECK(fl(col.v[l][3]) == (l & 1 ? -1.0f : 1.0f));
      }
      CHECK(!core.pixel[3].written);
      const Exported& depth = core.pixel[61];
      CHECK(depth.written);
      CHECK(near(fl(depth.v[l][0]), 1.0f / (40.0f + static_cast<float>(l))));
      CHECK(depth.v[l][1] == 0xDEADBEEFu);   // masked
    }
  }
}

void test_kcache_and_literal_pressure() {
  // A MAD of three constants of three lines (R7xx reads at most two constant pairs per group), and a group of four MADs with
  // twelve distinct literals (four per group at most): the compiler splits and moves operands into GPRs.
  const char* text =
      "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..63]\n"
      "IMM[0] FLT32 {1.5, 2.5, 3.5, 4.5}\nIMM[1] FLT32 {5.5, 6.5, 7.5, 8.5}\nIMM[2] FLT32 {9.5, 10.5, 11.5, 12.5}\n"
      "0: MOV OUT[0], IN[0]\n"
      "1: MAD OUT[1], CONST[3].xyzw, CONST[20].yzwx, CONST[63].zwxy\n"
      "2: MAD OUT[0], IMM[0], IMM[1], IMM[2]\n"
      "END\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    compile(chip, alloc, text, false, c);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) {
      printf("  %s: %s\n", chip.family_name(), c.binary.message);
      continue;
    }
    Core core;
    core.chip = &chip;
    for (uint32_t i = 0; i < 64; ++i)
      for (uint32_t k = 0; k < 4; ++k) core.constant[i][k] = bits(static_cast<float>(i) * 0.5f + static_cast<float>(k));
    set_vertex_inputs(core, 1, [](uint32_t, uint32_t, uint32_t) { return 0u; });
    run(core, c.words);
    CHECK(core.error == nullptr);
    if (core.error) printf("  %s: %s\n", chip.family_name(), core.error);
    for (uint32_t l = 0; l < kLanes; ++l) {
      for (uint32_t k = 0; k < 4; ++k) {
        const float a = fl(core.constant[3][k]), b = fl(core.constant[20][(k + 1) & 3]), d = fl(core.constant[63][(k + 2) & 3]);
        CHECK(near(fl(core.parameter[0].v[l][k]), a * b + d));
        const float e = (1.5f + static_cast<float>(k)) * (5.5f + static_cast<float>(k)) + (9.5f + static_cast<float>(k));
        CHECK(near(fl(core.position[60].v[l][k]), e));
      }
    }
  }
}

void test_point_size_and_dummy_parameter() {
  const char* text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\n0: MOV OUT[0], IN[0]\n1: MOV OUT[1].x, IN[0].y\nEND\n";
  for (const AmdR600Chip& chip : kChips) {
    FakeAmdR600Alloc alloc;
    Compiled c(alloc);
    compile(chip, alloc, text, false, c);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.target[kR600TargetMisc] == kR600MiscPointSize);
    CHECK(m.target[kR600TargetParameters] == 1);
    CHECK(amd_r600_parameter_semantic(m, 0) == kAmdR600NoSemantic);
    Core core;
    core.chip = &chip;
    set_vertex_inputs(core, 1, [](uint32_t l, uint32_t, uint32_t k) { return bits(static_cast<float>(l * 4 + k)); });
    run(core, c.words);
    CHECK(core.error == nullptr);
    CHECK(core.position[61].written && core.parameter[0].written);
    for (uint32_t l = 0; l < kLanes; ++l) CHECK(fl(core.position[61].v[l][0]) == static_cast<float>(l * 4 + 1));
  }
  // A fragment program with no output exports one masked colour.
  FakeAmdR600Alloc alloc;
  Compiled c(alloc);
  compile(kChips[0], alloc, "FRAG\nDCL IN[0], GENERIC[0]\nEND\n", true, c);
  CHECK(c.error == gpu::ShaderError::None);
  CHECK(c.binary.metadata.color_outputs == 0 && amd_r600_program_info(c.binary.metadata).pixel_exports == 1);
}

void test_refusals() {
  FakeAmdR600Alloc alloc;
  AmdR600ShaderBackend backend(kChips[3], alloc);
  CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
  CHECK(!backend.supports(gpu::ShaderBackendStage::Geometry) && !backend.supports(gpu::ShaderBackendStage::Compute));
  CHECK(strcmp(backend.name(), "R700 (R7xx) shader bytecode") == 0);
  CHECK(strcmp(AmdR600ShaderBackend(kChips[0], alloc).name(), "R600 (R6xx) shader bytecode") == 0);
  struct Case {
    const char* text;
    bool fragment;
    gpu::ShaderError error;
  };
  const Case cases[] = {
      {"FRAG\nDCL OUT[0], COLOR\nEND\n", false, gpu::ShaderError::BadArgument},   // the other stage
      {"", false, gpu::ShaderError::BadArgument},                                  // no program
      {"VERT\nDCL OUT[0], POSITION\n0: FOO OUT[0], IN[0]\nEND\n", false, gpu::ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], TEMP[3]\nEND\n", false, gpu::ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], CONST[2]\nEND\n", false, gpu::ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\nEND\n", false, gpu::ShaderError::Unsupported},   // no position
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: KILL\n1: MOV OUT[0], IN[0]\nEND\n", false, gpu::ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n",
       true, gpu::ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: TEX OUT[0], IN[0], SAMP[0], 2D\nEND\n", true, gpu::ShaderError::Parse},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: UADD_SAT OUT[0], IN[0], IN[0]\nEND\n", true, gpu::ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\nEND\n", true, gpu::ShaderError::Parse},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: ELSE\n1: MOV OUT[0], IN[0]\nEND\n", true, gpu::ShaderError::Parse},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: ENDIF\nEND\n", true, gpu::ShaderError::Parse},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[9]\n0: MOV OUT[0], IN[0]\nEND\n", true, gpu::ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..127]\n0: MOV OUT[0], IN[0]\nEND\n", false, gpu::ShaderError::TooLarge},
  };
  for (const Case& k : cases) {
    Compiled c(alloc);
    for (const AmdR600Chip& chip : kChips) {
      gpu::ShaderSource source;
      source.stage = k.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
      source.text = StringView(k.text, strlen(k.text));
      AmdR600ShaderBackend b(chip, alloc);
      const gpu::ShaderError e = b.compile(source, {}, c.binary);
      CHECK(e == k.error);
      if (e != k.error) printf("  case \"%.40s\": %s (%s)\n", k.text, gpu::shader_error_name(e), c.binary.message);
      CHECK(c.binary.message != nullptr && c.binary.message[0] != 0);
    }
  }
  {
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Geometry;
    source.text = StringView("VERT\nEND\n");
    Compiled c(alloc);
    CHECK(backend.compile(source, {}, c.binary) == gpu::ShaderError::BadArgument);
  }
  {
    // max_code_bytes.
    const char* text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\nEND\n";
    gpu::ShaderOptions options;
    options.max_code_bytes = 16;
    Compiled c(alloc);
    compile(kChips[0], alloc, text, false, c, options);
    CHECK(c.error == gpu::ShaderError::TooLarge);
  }
  {
    // An already parsed program of the other stage.
    gcn::TgsiShader parsed(alloc);
    const char* text = "FRAG\nDCL OUT[0], COLOR\nEND\n";
    const char* error = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(alloc, StringView(text, strlen(text)), &parsed, &error, &line));
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Vertex;
    source.parsed = &parsed;
    Compiled c(alloc);
    CHECK(backend.compile(source, {}, c.binary) == gpu::ShaderError::BadArgument);
    source.stage = gpu::ShaderBackendStage::Fragment;
    CHECK(backend.compile(source, {}, c.binary) == gpu::ShaderError::None);
  }
  CHECK(alloc.live() == 0);
}

void test_out_of_memory() {
  const char* text =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0]\nDCL SAMP[0]\n"
      "0: IF IN[0].xxxx\n1: TEX TEMP[0], IN[0], SAMP[0], 2D\n2: ELSE\n3: MOV TEMP[0], IN[0]\n4: ENDIF\n5: MOV OUT[0], TEMP[0]\nEND\n";
  uint32_t ok = 0;
  for (int64_t n = 0; n < 400 && ok == 0; ++n) {
    FakeAmdR600Alloc alloc;
    {
      Compiled c(alloc);
      alloc.fail_after(n);
      compile(kChips[3], alloc, text, true, c);
      alloc.fail_after(-1);
      CHECK(c.error == gpu::ShaderError::None || c.error == gpu::ShaderError::OutOfMemory || c.error == gpu::ShaderError::Parse);
      if (c.error == gpu::ShaderError::None) ++ok;
    }
    CHECK(alloc.live() == 0);
  }
  CHECK(ok == 1);
}

void test_truncated_and_flipped_text() {
  const char* text =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], FACE\nDCL OUT[0], COLOR\nDCL TEMP[0..1]\nDCL SAMP[0]\nDCL SVIEW[0], CUBE, FLOAT\n"
      "IMM[0] FLT32 {1.0, -2.0, 0.5, 3.0}\n"
      "0: TEX TEMP[0], IN[0], SAMP[0], CUBE\n1: IF IN[1].xxxx\n2: MAD TEMP[1], TEMP[0], IMM[0], -IN[0]\n3: ELSE\n4: KILL_IF IN[0]\n"
      "5: ENDIF\n6: DP3_SAT OUT[0], TEMP[1], IMM[0]\n7: MOV OUT[0].w, IN[1].x\nEND\n";
  const uint32_t len = static_cast<uint32_t>(strlen(text));
  FakeAmdR600Alloc alloc;
  char buffer[1024];
  for (uint32_t cut = 0; cut <= len; ++cut) {
    memcpy(buffer, text, cut);
    Compiled c(alloc);
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(buffer, cut);
    const gpu::ShaderError e = AmdR600ShaderBackend(kChips[cut % 5], alloc).compile(source, {}, c.binary);
    CHECK(e != gpu::ShaderError::OutOfMemory);
    if (e == gpu::ShaderError::None) CHECK(c.binary.code.size() == c.binary.metadata.code_bytes && c.binary.code.size() > 0);
  }
  uint32_t state = 12345;
  for (uint32_t round = 0; round < 3000; ++round) {
    memcpy(buffer, text, len);
    state = state * 1103515245u + 12345u;
    const uint32_t at = (state >> 8) % len;
    buffer[at] = static_cast<char>(buffer[at] ^ (1u << ((state >> 4) & 7)));
    Compiled c(alloc);
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(buffer, len);
    const gpu::ShaderError e = AmdR600ShaderBackend(kChips[round % 5], alloc).compile(source, {}, c.binary);
    CHECK(e != gpu::ShaderError::OutOfMemory && e != gpu::ShaderError::BadArgument);
    if (e == gpu::ShaderError::None) {
      // Whatever it compiled must run in the model without leaving the program.
      List<uint32_t> words(alloc);
      ConstByteView code = c.binary.code.view();
      for (uint64_t i = 0; i + 3 < code.size(); i += 4) {
        (void)words.push_back(static_cast<uint32_t>(code[i]) | static_cast<uint32_t>(code[i + 1]) << 8 |
                              static_cast<uint32_t>(code[i + 2]) << 16 | static_cast<uint32_t>(code[i + 3]) << 24);
      }
      Core core;
      core.chip = &kChips[round % 5];
      run(core, words);
      CHECK(core.error == nullptr || strcmp(core.error, "SIN/COS input outside its range") == 0);
      if (core.error && strcmp(core.error, "SIN/COS input outside its range") != 0) printf("  flipped %u: %s\n", at, core.error);
    }
  }
  CHECK(alloc.live() == 0);
}

struct ThreadArgs {
  const AmdR600Chip* chip;
  uint32_t ok;
  uint32_t mismatches;
  const uint8_t* reference;
  uint64_t reference_size;
};

const char* kThreadText =
    "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0]\nDCL SAMP[0]\nDCL CONST[0..20]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MAD TEMP[0], TEMP[0], CONST[4], CONST[19]\n2: IF TEMP[0].wwww\n3: SIN TEMP[0].x, TEMP[0].y\n"
    "4: ENDIF\n5: MOV OUT[0], TEMP[0]\nEND\n";

void* thread_main(void* p) {
  ThreadArgs& a = *static_cast<ThreadArgs*>(p);
  FakeAmdR600Alloc alloc;
  AmdR600ShaderBackend backend(*a.chip, alloc);
  for (uint32_t i = 0; i < 200; ++i) {
    gpu::ShaderBinary out(alloc);
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(kThreadText, strlen(kThreadText));
    if (backend.compile(source, {}, out) != gpu::ShaderError::None) continue;
    ++a.ok;
    if (out.code.size() != a.reference_size || memcmp(out.code.view().data(), a.reference, a.reference_size) != 0) ++a.mismatches;
  }
  return nullptr;
}

void test_threads() {
  // One backend object per chip shared by several threads (compile() is reentrant), each with its own output.
  FakeAmdR600Alloc alloc;
  Compiled ref(alloc);
  compile(kChips[4], alloc, kThreadText, true, ref);
  CHECK(ref.error == gpu::ShaderError::None);
  ThreadArgs args[6];
  pthread_t threads[6];
  for (uint32_t i = 0; i < 6; ++i) {
    args[i] = {&kChips[4], 0, 0, ref.binary.code.view().data(), ref.binary.code.size()};
    CHECK(pthread_create(&threads[i], nullptr, thread_main, &args[i]) == 0);
  }
  for (uint32_t i = 0; i < 6; ++i) {
    pthread_join(threads[i], nullptr);
    CHECK(args[i].ok == 200 && args[i].mismatches == 0);
  }
}

void test_semantic_ids() {
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Generic, 0) == 1);
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Generic, 31) == 32);
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Generic, 32) == kAmdR600NoSemantic);
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Color, 1) == 0x41);
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Color, 2) == kAmdR600NoSemantic);
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Fog, 0) == 0x50);
  CHECK(amd_r600_semantic_id(gcn::TgsiSemantic::Position, 0) == kAmdR600NoSemantic);
  gpu::ShaderMetadata m;
  CHECK(amd_r600_parameter_semantic(m, 40) == kAmdR600NoSemantic);
}

}  // namespace

int main() {
  test_semantic_ids();
  test_arithmetic();
  test_scalar();
  test_integers();
  test_flow_and_kill();
  test_fragment_io_and_textures();
  test_kcache_and_literal_pressure();
  test_point_size_and_dummy_parameter();
  test_refusals();
  test_out_of_memory();
  test_truncated_and_flipped_text();
  test_threads();
  if (g_failed) {
    printf("AmdR600ShaderBackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600ShaderBackendTest: all passed\n");
  return 0;
}
