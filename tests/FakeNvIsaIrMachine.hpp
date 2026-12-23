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

// A one-thread model of the unit's scalar IR (NvIsaIr.hpp) for host tests: runs a program on attribute inputs and constant buffers and
// collects the attribute stores and pixel outputs. It runs either on the values themselves or, with an IrAllocation, on the registers the
// allocator gave them, so that a wrong allocation (two live values in one register) shows up as a wrong result. MUFU is modelled as
// correctly rounded, or rounded up or down (faithful, rcp_ulp) to check that the integer division survives the hardware's error.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"

namespace fakenvisa {

using namespace hardware::nv_isa;

inline float f(uint32_t bits) { float v; memcpy(&v, &bits, 4); return v; }
inline uint32_t u(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }

struct IrMachine {
  static constexpr uint32_t kSlots = 1u << 16;
  const IrProgram& program;
  const IrAllocation* allocation = nullptr;   // null: values; else registers
  uint32_t attributes[256] = {};              // a[] inputs, by word
  uint32_t constants[4][256] = {};            // c[0..3][word]
  uint32_t stored[256] = {};                  // a[] outputs, by word
  bool stored_mask[256] = {};
  uint32_t pixel[34] = {};                    // 11.3 output addresses / 4
  bool pixel_mask[34] = {};
  bool killed = false;
  int rcp_ulp = 0;
  bool mufu_turns = false;                    // SM 7.0: MUFU.SIN / COS take the angle in turns
  bool ipa_pass = false;                      // SM 7.0: a perspective IPA gives the attribute divided by w (times a[0x7c], 1/w)
  std::vector<uint32_t> regs = std::vector<uint32_t>(kSlots, 0);
  std::vector<uint8_t> preds = std::vector<uint8_t>(kSlots, 0);
  const char* error = nullptr;

  explicit IrMachine(const IrProgram& p, const IrAllocation* a = nullptr) : program(p), allocation(a) {}

  uint32_t slot(uint32_t value, uint32_t comp) const {
    if (allocation) return allocation->location[value] + comp;
    return value * 4 + comp;
  }
  uint32_t pslot(uint32_t value) const { return allocation ? allocation->location[value] : value; }

  uint32_t read(const IrOperand& o, bool float_mods) const {
    uint32_t v = 0;
    switch (o.kind) {
      case IrOperand::Kind::Value: v = regs[slot(o.value, o.comp)]; break;
      case IrOperand::Kind::Imm: v = o.imm; break;
      case IrOperand::Kind::Const: v = constants[o.cb & 3][(o.offset / 4) & 255]; break;
      case IrOperand::Kind::Zero: v = 0; break;
      default: v = 0xdeadbeef; break;
    }
    if (float_mods) {
      if (o.abs) v &= 0x7fffffffu;
      if (o.neg) v ^= 0x80000000u;
    } else if (o.neg) {
      v = 0u - v;
    }
    return v;
  }
  void write(uint32_t value, uint32_t comp, uint32_t bits) { regs[slot(value, comp)] = bits; }

  // The reciprocal rounded to nearest (ulp 0), or faithfully: the float just above (+1) or just below (-1) the exact value.
  static float rcp(float x, int ulp) {
    const float r = 1.0f / x;
    if (ulp == 0 || !isfinite(r) || r == 0) return r;
    const double exact = 1.0 / static_cast<double>(x);
    if (ulp > 0) return static_cast<double>(r) >= exact ? r : nextafterf(r, INFINITY);
    return static_cast<double>(r) <= exact ? r : nextafterf(r, -INFINITY);
  }
  static uint32_t half(uint32_t v, uint32_t high) { return high != 0 ? v >> 16 : v & 0xffffu; }
  static bool cube(uint8_t target) {
    return static_cast<IrTexTarget>(target) == IrTexTarget::Cube || static_cast<IrTexTarget>(target) == IrTexTarget::ArrayCube;
  }
  // A cube lookup reads the direction scaled to a largest magnitude of 1: the hardware after NV50 does it itself, an NV50 program does it
  // with FMUL by RCP(max |c|) before TEX (the in-place form already holds the scaled direction). The texel stands for the direction so.
  static void normalise(float* c) {
    const float r = 1.0f / fmaxf(fabsf(c[0]), fmaxf(fabsf(c[1]), fabsf(c[2])));
    c[0] *= r;
    c[1] *= r;
  }
  static uint32_t sat(uint32_t bits) {
    const float v = f(bits);
    if (!(v > 0.0f)) return 0;
    if (v > 1.0f) return u(1.0f);
    return bits;
  }
  static bool cmp_f(IrCmp c, float a, float b) {
    switch (c) {
      case IrCmp::Lt: return a < b;
      case IrCmp::Eq: return a == b;
      case IrCmp::Le: return a <= b;
      case IrCmp::Gt: return a > b;
      case IrCmp::Ne: return !(a == b);   // unordered
      case IrCmp::Ge: return a >= b;
    }
    return false;
  }
  template <typename T>
  static bool cmp_i(IrCmp c, T a, T b) {
    switch (c) {
      case IrCmp::Lt: return a < b;
      case IrCmp::Eq: return a == b;
      case IrCmp::Le: return a <= b;
      case IrCmp::Gt: return a > b;
      case IrCmp::Ne: return a != b;
      case IrCmp::Ge: return a >= b;
    }
    return false;
  }
  static uint32_t f2i(float v, bool is_signed) {
    if (isnan(v)) return 0;
    const double t = trunc(static_cast<double>(v));
    if (is_signed) {
      if (t >= 2147483647.0) return 0x7fffffffu;
      if (t <= -2147483648.0) return 0x80000000u;
      return static_cast<uint32_t>(static_cast<int32_t>(t));
    }
    if (t <= 0) return 0;
    if (t >= 4294967295.0) return 0xffffffffu;
    return static_cast<uint32_t>(t);
  }

  // Skips forward from instruction `i` (an If or Else) to the matching Else (when `to_else`) or EndIf; returns the index after it.
  uint64_t skip(uint64_t i, bool to_else) const {
    uint32_t depth = 0;
    for (uint64_t k = i + 1; k < program.code.count(); ++k) {
      const IrOp op = program.code[k].op;
      if (op == IrOp::If) ++depth;
      else if (op == IrOp::EndIf) {
        if (depth == 0) return k + 1;
        --depth;
      } else if (op == IrOp::Else && depth == 0 && to_else) {
        return k + 1;
      }
    }
    return program.code.count();
  }

  bool run() {
    uint64_t i = 0;
    while (i < program.code.count() && !killed) {
      const IrInst& x = program.code[i];
      const uint32_t a = read(x.src[0], true), b = read(x.src[1], true), c = read(x.src[2], true);
      const uint32_t ia = read(x.src[0], false), ib = read(x.src[1], false), ic = read(x.src[2], false);
      uint32_t r = 0;
      bool has = true;
      switch (x.op) {
        case IrOp::Mov: r = a; break;
        case IrOp::FAdd: r = u(f(a) + f(b)); break;
        case IrOp::FMul: r = u(f(a) * f(b)); break;
        case IrOp::FFma: r = u(fmaf(f(a), f(b), f(c))); break;
        case IrOp::FMin: r = u(fminf(f(a), f(b))); break;
        case IrOp::FMax: r = u(fmaxf(f(a), f(b))); break;
        case IrOp::MuFu:
          switch (static_cast<IrMuFu>(x.sub)) {
            case IrMuFu::Rcp: r = u(rcp(f(a), rcp_ulp)); break;
            case IrMuFu::Rsq: r = u(1.0f / sqrtf(f(a))); break;
            case IrMuFu::Sqrt: r = u(sqrtf(f(a))); break;
            case IrMuFu::Ex2: r = u(exp2f(f(a))); break;
            case IrMuFu::Lg2: r = u(log2f(f(a))); break;
            case IrMuFu::Sin: r = u(sinf(mufu_turns ? f(a) * 6.28318530717958647692f : f(a))); break;
            case IrMuFu::Cos: r = u(cosf(mufu_turns ? f(a) * 6.28318530717958647692f : f(a))); break;
          }
          break;
        case IrOp::FRnd:
          switch (static_cast<IrRound>(x.sub)) {
            case IrRound::Nearest: r = u(nearbyintf(f(a))); break;
            case IrRound::Floor: r = u(floorf(f(a))); break;
            case IrRound::Ceil: r = u(ceilf(f(a))); break;
            case IrRound::Trunc: r = u(truncf(f(a))); break;
          }
          break;
        case IrOp::F2I: r = f2i(f(a), x.is_signed); break;
        case IrOp::I2F: r = x.is_signed ? u(static_cast<float>(static_cast<int32_t>(ia))) : u(static_cast<float>(ia)); break;
        case IrOp::FSetP:
          preds[pslot(x.dst)] = cmp_f(static_cast<IrCmp>(x.sub), f(a), f(b));
          has = false;
          break;
        case IrOp::ISetP:
          preds[pslot(x.dst)] = x.is_signed ? cmp_i<int32_t>(static_cast<IrCmp>(x.sub), static_cast<int32_t>(ia), static_cast<int32_t>(ib))
                                            : cmp_i<uint32_t>(static_cast<IrCmp>(x.sub), ia, ib);
          has = false;
          break;
        case IrOp::Sel: r = ((preds[pslot(x.pred)] != 0) != x.pred_invert) ? ia : ib; break;
        case IrOp::IAdd: r = ia + ib + (x.src[2].kind == IrOperand::Kind::None ? 0 : ic); break;
        case IrOp::IMul:
          // NV50 (sub 0x80): the 16 x 16 product of the halves (bit 0: source 0's high half, bit 1: source 1's).
          r = (x.sub & 0x80) != 0 ? half(ia, x.sub & 1) * half(ib, x.sub & 2) : ia * ib;
          break;
        case IrOp::IMulWide: {
          const uint64_t p = static_cast<uint64_t>(ia) * ib;
          write(x.dst, 0, static_cast<uint32_t>(p));
          write(x.dst, 1, static_cast<uint32_t>(p >> 32));
          has = false;
          break;
        }
        case IrOp::IMad: r = (x.sub & 0x80) != 0 ? half(ia, x.sub & 1) * half(ib, x.sub & 2) + ic : ia * ib + ic; break;
        case IrOp::IMin: r = x.is_signed ? (static_cast<int32_t>(ia) < static_cast<int32_t>(ib) ? ia : ib) : (ia < ib ? ia : ib); break;
        case IrOp::IMax: r = x.is_signed ? (static_cast<int32_t>(ia) > static_cast<int32_t>(ib) ? ia : ib) : (ia > ib ? ia : ib); break;
        case IrOp::IAbs: r = static_cast<int32_t>(ia) < 0 ? 0u - ia : ia; break;
        case IrOp::Lop3: {
          r = 0;
          for (uint32_t bit = 0; bit < 32; ++bit) {
            const uint32_t idx = ((ia >> bit) & 1) << 2 | ((ib >> bit) & 1) << 1 | ((ic >> bit) & 1);
            r |= ((x.sub >> idx) & 1u) << bit;
          }
          break;
        }
        case IrOp::Shl: r = ia << (ib & 31); break;
        case IrOp::Shr: r = x.is_signed ? static_cast<uint32_t>(static_cast<int32_t>(ia) >> (ib & 31)) : ia >> (ib & 31); break;
        case IrOp::LoadAttr: r = attributes[(x.addr / 4) & 255]; break;
        case IrOp::Interp:
          r = attributes[(x.addr / 4) & 255];
          if (ipa_pass && x.sub == static_cast<uint8_t>(IrInterp::Perspective)) {
            r = u(f(r) * f(attributes[0x7c / 4]));
            // Before SM 7.0: IPA's multiply-by-w mode with w in source 0.
            if (x.src[0].is_value()) r = u(f(r) * f(a));
          }
          break;
        case IrOp::StoreAttr:
          stored[(x.addr / 4) & 255] = ia;
          stored_mask[(x.addr / 4) & 255] = true;
          has = false;
          break;
        case IrOp::PixelOut:
          if (x.addr / 4 >= 34) {
            error = "pixel output address";
            return false;
          }
          pixel[x.addr / 4] = ia;
          pixel_mask[x.addr / 4] = true;
          has = false;
          break;
        case IrOp::Tex: {
          if (x.sub == 1) {   // kSm70TexPacked: source 0 (layer) + coordinates, source 1 handle + lod; the handle stands for the sampler
            const IrTexTarget t = static_cast<IrTexTarget>(x.tex_target);
            const bool array = t == IrTexTarget::Array1D || t == IrTexTarget::Array2D || t == IrTexTarget::ArrayCube;
            const uint32_t first = array ? 1 : 0, coords = x.tex_coords;
            const uint32_t v0 = x.src[0].value, v1 = x.src[1].value;
            float c[4] = {0, 0, 0, 0};
            for (uint32_t k = 0; k + first < coords; ++k) c[k] = f(regs[slot(v0, first + k)]);
            if (array) c[coords - 1] = static_cast<float>(regs[slot(v0, 0)]);
            const uint8_t lod_kind = x.tex_lod & 0x7f;
            const float lod = (x.tex_lod & 0x80) != 0 || lod_kind == 0 ? 0.0f : f(regs[slot(v1, 1)]);
            if (cube(x.tex_target)) normalise(c);
            write(x.dst, 0, u(c[0] + static_cast<float>(regs[slot(v1, 0)])));
            write(x.dst, 1, u(coords > 1 ? c[1] : 0.0f));
            write(x.dst, 2, u(lod));
            write(x.dst, 3, u(static_cast<float>(coords)));
            has = false;
            break;
          }
          if (x.sub == 2 || x.sub == 3) {   // SM 3.x (handle first) / SM 2.x stream: [handle], [layer], coordinates, [lod] over two vectors
            const IrTexTarget t = static_cast<IrTexTarget>(x.tex_target);
            const bool array = t == IrTexTarget::Array1D || t == IrTexTarget::Array2D || t == IrTexTarget::ArrayCube;
            const bool handle = x.sub == 2;
            const uint32_t coords = x.tex_coords;
            auto at = [&](uint32_t k) { return k < 4 ? regs[slot(x.src[0].value, k)] : regs[slot(x.src[1].value, k - 4)]; };
            uint32_t k = 0;
            const float sampler = handle ? static_cast<float>(at(k++)) : static_cast<float>(x.sampler);
            float c[4] = {0, 0, 0, 0};
            if (array) c[coords - 1] = static_cast<float>(at(k++));
            for (uint32_t j = 0; j + (array ? 1 : 0) < coords; ++j) c[j] = f(at(k++));
            const uint8_t lod_kind = x.tex_lod & 0x7f;
            const float lod = (x.tex_lod & 0x80) != 0 || lod_kind == 0 ? 0.0f : f(at(k++));
            if (cube(x.tex_target)) normalise(c);
            write(x.dst, 0, u(c[0] + sampler));
            write(x.dst, 1, u(coords > 1 ? c[1] : 0.0f));
            write(x.dst, 2, u(lod));
            write(x.dst, 3, u(static_cast<float>(coords)));
            has = false;
            break;
          }
          if (x.sub == 4) {   // kNv50TexInPlace: the destination holds the coordinates (cube already normalised), the layer, the lod
            const IrTexTarget t = static_cast<IrTexTarget>(x.tex_target);
            const bool array = t == IrTexTarget::Array1D || t == IrTexTarget::Array2D || t == IrTexTarget::ArrayCube;
            const uint32_t coords = x.tex_coords;
            float c[4] = {0, 0, 0, 0};
            for (uint32_t k = 0; k < coords; ++k) c[k] = f(regs[slot(x.dst, k)]);
            if (array) c[coords - 1] = static_cast<float>(regs[slot(x.dst, coords - 1)]);
            const float lod = (x.tex_lod & 0x7f) == 0 ? 0.0f : f(regs[slot(x.dst, coords)]);
            write(x.dst, 0, u(c[0] + static_cast<float>(x.sampler)));
            write(x.dst, 1, u(coords > 1 ? c[1] : 0.0f));
            write(x.dst, 2, u(lod));
            write(x.dst, 3, u(static_cast<float>(coords)));
            has = false;
            break;
          }
          // The texel: (first coordinate + sampler, second coordinate, the lod operand, coordinate count).
          float c[3] = {f(read(x.src[0], true)), x.tex_coords > 1 ? f(read(x.src[1], true)) : 0.0f, x.tex_coords > 2 ? f(read(x.src[2], true)) : 0.0f};
          if (cube(x.tex_target)) normalise(c);
          const float s0 = c[0], s1 = c[1];
          const float lod = x.tex_lod != 0 ? f(read(x.src[4], true)) : 0.0f;
          write(x.dst, 0, u(s0 + static_cast<float>(x.sampler)));
          write(x.dst, 1, u(s1));
          write(x.dst, 2, u(lod));
          write(x.dst, 3, u(static_cast<float>(x.tex_coords)));
          has = false;
          break;
        }
        case IrOp::Kill:
          if (x.pred == kIrNoValue || (preds[pslot(x.pred)] != 0) != x.pred_invert) killed = true;
          has = false;
          break;
        case IrOp::If:
          if ((preds[pslot(x.pred)] != 0) == x.pred_invert) {
            i = skip(i, true);
            continue;
          }
          has = false;
          break;
        case IrOp::Else:
          i = skip(i, false);
          continue;
        case IrOp::EndIf: has = false; break;
      }
      if (has) {
        if (x.saturate) r = sat(r);
        write(x.dst, x.dst_comp, r);
      }
      ++i;
    }
    return true;
  }
};

}  // namespace fakenvisa
