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

// Host tests only: an interpreter of A3xx shader code (generation 3 of the ir3 ISA) for the render model (FakeAdrenoA3xxRender.hpp). It decodes each
// 64-bit word with the ir3 unit's decoder and runs the instructions the ir3 compiler emits for the tests' shaders: nop, end, mov / cov between
// 32-bit types, add.f, mul.f, min.f, max.f, absneg.f, mad.f32, sel.f32, rcp, rsq, sqrt, bary.f (the varying of the location, which the caller
// interpolates), sam (2D, f32 result, through the caller's sampler), with (rptN) and the (r) source flags. Registers are full precision only.
// Anything else (half registers, relative addressing, flow control, other instructions) stops the run with a message: the tests then fail
// instead of passing on a guess. Floats here are the host's: this is the reference the device is compared with, not device code.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

namespace drivertest {

namespace ir3 = hardware::adreno_ir3;

inline float a3_float(uint32_t bits) {
  float f;
  memcpy(&f, &bits, 4);
  return f;
}
inline uint32_t a3_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

struct A3xxShaderIo {
  uint32_t r[256] = {};                      // regid-indexed: r0.x = 0, r0.y = 1, ...; 0xfc and up are not registers
  const uint32_t* constants = nullptr;       // vec4-major, `constant_count` dwords
  uint32_t constant_count = 0;
  std::function<uint32_t(uint32_t location)> varying;   // bary.f: the interpolated value of a varying location
  // sam: the texel of texture `tex` with sampler `samp` at (s, t), four floats.
  std::function<bool(uint32_t samp, uint32_t tex, float s, float t, float out[4])> sample;
  bool discarded = false;
};

class A3xxShaderInterpreter {
 public:
  std::string error;
  uint32_t executed = 0;

  // Runs `words` (instructions, 64 bits each) from the first until `end`. False (with `error`) when it cannot.
  bool run(const std::vector<uint64_t>& words, A3xxShaderIo& io) {
    for (size_t pc = 0; pc < words.size(); ++pc) {
      const uint64_t w = words[pc];
      const ir3::DecodeResult d = ir3::decode(w, 3);
      if (d.status != ir3::DecodeStatus::Ok) return fail("undecodable word", pc);
      ++executed;
      const ir3::Encoding e = d.encoding;
      using E = ir3::Encoding;
      if (e == E::End) return true;
      if (e == E::Nop) continue;
      const uint32_t repeat = static_cast<uint32_t>(get(e, w, ir3::Field::Repeat)) + 1;
      bool ok = true;
      for (uint32_t i = 0; i < repeat && ok; ++i) {
        switch (e) {
          case E::MovImmed:
          case E::MovConst:
          case E::MovGpr: ok = mov(e, w, i, io); break;
          case E::AddF:
          case E::MulF:
          case E::MinF:
          case E::MaxF:
          case E::AbsnegF: ok = cat2(e, w, i, io); break;
          case E::MadF32:
          case E::SelF32: ok = cat3(e, w, i, io); break;
          case E::Rcp:
          case E::Rsq:
          case E::Sqrt: ok = cat4(e, w, i, io); break;
          case E::BaryF: ok = bary(e, w, i, io); break;
          case E::Sam: ok = i == 0 ? sam(e, w, io) : (error = "sam with (rpt)", false); break;
          default: ok = false; error = std::string("unsupported instruction ") + ir3::mnemonic(e); break;
        }
      }
      if (!ok) return fail(error.empty() ? "bad operand" : error.c_str(), pc);
    }
    return fail("no end", words.size());
  }

 private:
  bool fail(const char* what, size_t pc) {
    error = std::string(what) + " at instruction " + std::to_string(pc);
    return false;
  }
  static int64_t get(ir3::Encoding e, uint64_t w, ir3::Field f) {
    int64_t v = 0;
    return ir3::read_field(e, w, f, &v) ? v : 0;
  }
  bool reg_ok(uint32_t id) {
    if (id >= 0xc0) {   // r48 and up: shared registers, a0, p0, the "none" register: not used by these shaders
      error = "register outside r0-r47";
      return false;
    }
    return true;
  }
  bool read(const ir3::Source& s, uint32_t step, bool repeat_source, A3xxShaderIo& io, uint32_t* out) {
    const uint32_t add = repeat_source ? step : 0;
    switch (s.kind) {
      case ir3::SrcKind::Gpr:
        if (!reg_ok(s.reg + add)) return false;
        *out = io.r[s.reg + add];
        return true;
      case ir3::SrcKind::Const:
        if (s.reg + add >= io.constant_count) {
          *out = 0;
          return true;   // past the constants loaded: 0 (the device's loads cover the program's constlen)
        }
        *out = io.constants[s.reg + add];
        return true;
      case ir3::SrcKind::Immediate: *out = static_cast<uint32_t>(s.value) + add; return true;
      case ir3::SrcKind::FloatLookup: *out = ir3::flut_f32_bits(static_cast<uint32_t>(s.value)); return true;
      default: error = "relative operand"; return false;
    }
  }
  static uint32_t absneg(uint32_t bits, uint8_t mods) {
    if (mods & ir3::kAbsnegAbs) bits &= 0x7fffffffu;
    if (mods & ir3::kAbsnegNeg) bits ^= 0x80000000u;
    return bits;
  }
  bool write(ir3::Encoding e, uint64_t w, uint32_t step, uint32_t value, A3xxShaderIo& io) {
    const uint32_t dst = static_cast<uint32_t>(get(e, w, ir3::Field::Dst)) + step;
    if (ir3::operand_sizes(e, w).dst_half) {
      error = "half destination";
      return false;
    }
    if (!reg_ok(dst)) return false;
    io.r[dst] = value;
    return true;
  }

  bool mov(ir3::Encoding e, uint64_t w, uint32_t step, A3xxShaderIo& io) {
    if (get(e, w, ir3::Field::DstRel)) return (error = "relative destination", false);
    const uint32_t st = static_cast<uint32_t>(get(e, w, ir3::Field::SrcType)) & 7, dt = static_cast<uint32_t>(get(e, w, ir3::Field::DstType)) & 7;
    ir3::Source s;
    if (!ir3::cat1_source(e, w, &s)) return (error = "cat1 source", false);
    uint32_t v = 0;
    if (!read(s, step, get(e, w, ir3::Field::SrcR) != 0, io, &v)) return false;
    // 1 f32, 3 u32, 5 s32.
    constexpr uint32_t kF32 = 1, kU32 = 3, kS32 = 5;
    uint32_t out;
    if (st == dt && (st == kF32 || st == kU32 || st == kS32)) {
      out = v;
    } else if (st == kF32 && dt == kS32) {
      out = static_cast<uint32_t>(static_cast<int32_t>(a3_float(v)));
    } else if (st == kF32 && dt == kU32) {
      const float f = a3_float(v);
      out = f <= 0 ? 0u : static_cast<uint32_t>(f);
    } else if (st == kS32 && dt == kF32) {
      out = a3_bits(static_cast<float>(static_cast<int32_t>(v)));
    } else if (st == kU32 && dt == kF32) {
      out = a3_bits(static_cast<float>(v));
    } else if ((st == kU32 && dt == kS32) || (st == kS32 && dt == kU32)) {
      out = v;
    } else {
      return (error = "half-precision move", false);
    }
    return write(e, w, step, out, io);
  }

  bool multisrc(ir3::Encoding e, uint64_t w, ir3::Field field, ir3::Field repeat_flag, uint32_t step, A3xxShaderIo& io, uint32_t* out) {
    ir3::Source s;
    if (!ir3::decode_multisrc(static_cast<uint16_t>(get(e, w, field)), &s)) return (error = "multisrc", false);
    if (!read(s, step, get(e, w, repeat_flag) != 0, io, out)) return false;
    *out = absneg(*out, s.absneg);
    return true;
  }

  bool cat2(ir3::Encoding e, uint64_t w, uint32_t step, A3xxShaderIo& io) {
    if (ir3::operand_sizes(e, w).src_half) return (error = "half source", false);
    uint32_t a = 0, b = 0;
    if (!multisrc(e, w, ir3::Field::Src1, ir3::Field::Src1R, step, io, &a)) return false;
    using E = ir3::Encoding;
    if (e != E::AbsnegF && !multisrc(e, w, ir3::Field::Src2, ir3::Field::Src2R, step, io, &b)) return false;
    const float x = a3_float(a), y = a3_float(b);
    float r = 0;
    switch (e) {
      case E::AddF: r = x + y; break;
      case E::MulF: r = x * y; break;
      case E::MinF: r = fminf(x, y); break;
      case E::MaxF: r = fmaxf(x, y); break;
      default: r = x; break;   // absneg.f: the modifiers did it
    }
    if (get(e, w, ir3::Field::Sat)) r = fminf(fmaxf(r, 0.0f), 1.0f);
    return write(e, w, step, a3_bits(r), io);
  }

  bool cat3_src(ir3::Encoding e, uint64_t w, ir3::Field field, ir3::Field mod, ir3::Field repeat_flag, uint32_t step, A3xxShaderIo& io, uint32_t* out) {
    ir3::Source s;
    if (!ir3::decode_cat3_src(3, static_cast<uint16_t>(get(e, w, field)), &s)) return (error = "cat3 source", false);
    if (!read(s, step, get(e, w, repeat_flag) != 0, io, out)) return false;
    if (get(e, w, mod)) *out ^= 0x80000000u;
    return true;
  }

  bool cat3(ir3::Encoding e, uint64_t w, uint32_t step, A3xxShaderIo& io) {
    uint32_t a = 0, b = 0, c = 0;
    if (!cat3_src(e, w, ir3::Field::Src1, ir3::Field::Src1Mod, ir3::Field::Src1R, step, io, &a)) return false;
    const uint32_t src2 = static_cast<uint32_t>(get(e, w, ir3::Field::Src2)) + (get(e, w, ir3::Field::Src2R) ? step : 0);
    if (!reg_ok(src2)) return false;
    b = io.r[src2];
    if (get(e, w, ir3::Field::Src2Mod)) b ^= 0x80000000u;
    if (!cat3_src(e, w, ir3::Field::Src3, ir3::Field::Src3Mod, ir3::Field::Src3R, step, io, &c)) return false;
    float r;
    if (e == ir3::Encoding::MadF32) {
      r = a3_float(a) * a3_float(b) + a3_float(c);
    } else {
      r = a3_float(b) != 0.0f ? a3_float(a) : a3_float(c);   // sel.f32 dst, a, cond, c: cond ? a : c
    }
    if (get(e, w, ir3::Field::Sat)) r = fminf(fmaxf(r, 0.0f), 1.0f);
    return write(e, w, step, a3_bits(r), io);
  }

  bool cat4(ir3::Encoding e, uint64_t w, uint32_t step, A3xxShaderIo& io) {
    uint32_t a = 0;
    if (!multisrc(e, w, ir3::Field::Src, ir3::Field::SrcR, step, io, &a)) return false;
    const float x = a3_float(a);
    using E = ir3::Encoding;
    const float r = e == E::Rcp ? 1.0f / x : e == E::Rsq ? 1.0f / sqrtf(x) : sqrtf(x);
    return write(e, w, step, a3_bits(r), io);
  }

  bool bary(ir3::Encoding e, uint64_t w, uint32_t step, A3xxShaderIo& io) {
    ir3::Source s;
    if (!ir3::decode_multisrc(static_cast<uint16_t>(get(e, w, ir3::Field::Src1)), &s) || s.kind != ir3::SrcKind::Immediate)
      return (error = "bary.f without an immediate location", false);
    if (!io.varying) return (error = "bary.f outside a fragment shader", false);
    const uint32_t location = static_cast<uint32_t>(s.value) + (get(e, w, ir3::Field::Src1R) ? step : 0);
    return write(e, w, step, io.varying(location), io);
  }

  bool sam(ir3::Encoding e, uint64_t w, A3xxShaderIo& io) {
    ir3::TextureSelect sel;
    if (!ir3::cat5_texture_select(e, 3, w, &sel) || sel.s2en) return (error = "sam: only immediate texture and sampler", false);
    if ((get(e, w, ir3::Field::Type) & 7) != 1) return (error = "sam: only the f32 result type", false);
    if (get(e, w, ir3::Field::Dim3D) || get(e, w, ir3::Field::A) || get(e, w, ir3::Field::O) || get(e, w, ir3::Field::P))
      return (error = "sam: only 2D without offsets, arrays or projection", false);
    if (ir3::operand_sizes(e, w).src_half || ir3::operand_sizes(e, w).dst_half) return (error = "sam: half registers", false);
    const uint32_t src = static_cast<uint32_t>(get(e, w, ir3::Field::Src1));
    if (!reg_ok(src + 1) || !io.sample) return false;
    float texel[4] = {};
    if (!io.sample(sel.samp, sel.tex, a3_float(io.r[src]), a3_float(io.r[src + 1]), texel)) return (error = "sam: the texture cannot be read", false);
    const uint32_t mask = static_cast<uint32_t>(get(e, w, ir3::Field::Wrmask)) & 0xf;
    const uint32_t dst = static_cast<uint32_t>(get(e, w, ir3::Field::Dst));
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(mask >> c & 1)) continue;
      if (!reg_ok(dst + c)) return false;
      io.r[dst + c] = a3_bits(texel[c]);
    }
    return true;
  }
};

}  // namespace drivertest
