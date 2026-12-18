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

// The TGSI to RDNA 3 compiler, by what its code computes: TGSI text is parsed, compiled with rdna3::compile_tgsi and run on the wave32 emulator
// (Rdna3Emu), and the results are compared with a small TGSI interpreter written for the test (one lane at a time, nothing in common with the
// compiled code). A vertex shader runs as the hardware starts an NGG wave (one lane in EXEC, the counts in s3, the attribute ring's offset in s5,
// the vertex index in v5, the primitive in v0): the test checks the primitive export, the position export of the vertex lanes and the parameters
// in the attribute ring at the place its swizzled layout gives. A pixel shader then gets its parameters from that ring as the hardware's
// lds_param_load would (P0, P10, P20 of a triangle of those vertices), with whole and partly covered quads. Then textures of every kind, several
// colours, discard, control flow, the descriptor-sharing paths, the compiler's refusals, the emulator's own checks (waits, encodings) and code
// that is cut short or damaged.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Emu.hpp"

using namespace rdna3;
using gcn::parse_tgsi;
using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiSrc;

static int g_failed = 0;
static int g_notes = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { if (p) free(p); }
};

static float bits_f(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static uint32_t f_bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

struct Rng {
  uint32_t state = 12345;
  uint32_t next() { state = state * 1664525u + 1013904223u; return state >> 8; }
  float unit() { return static_cast<float>(next() & 0xFFFF) / 65536.0f; }           // [0, 1)
  float range(float lo, float hi) { return lo + (hi - lo) * unit(); }
};

constexpr uint32_t kPoison = 0x7FBADBADu;     // what the registers the ABI does not define start with (a NaN)

// ---- the layout of the test's memory -------------------------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kConstAddr = 0x10000, kTableAddr = 0x20000, kVertexAddr = 0x30000;
constexpr uint64_t kRingAddr = 0x100400000ull;      // (a high half of 1: the compiler must carry it into the descriptor)
constexpr uint64_t kRingBytes = 1u << 26;          // (s5 can say 32767 * 512 bytes)
constexpr uint32_t kVertices = 40, kVertexStride = 256;           // 16 attributes of 4 floats a vertex
constexpr uint32_t kPrimMask = 0x00050003;                         // the pixel shader's s4 (what M0 must hold for lds_param_load)

// The texture function of the test: the environment and the interpreter both use it. Every coordinate, the bias and the lod show in the result,
// so a value in the wrong address register shows too.
static void sample_fn(uint32_t image0, uint32_t sampler0, const float* c, uint32_t n, float bias, float lod, float out[4]) {
  const float c1 = n > 1 ? c[1] : 0.0f, c2 = n > 2 ? c[2] : 0.0f;
  out[0] = c[0] * 2.0f + static_cast<float>(image0);
  out[1] = c1 * 3.0f;
  out[2] = (c[0] + c1) + c2 * 10.0f;
  out[3] = (static_cast<float>(sampler0) + 0.5f) + (bias * 2.0f + lod * 3.0f);
}

// The address the attribute ring keeps channel `chan` of parameter `param` of the vertex with subgroup index `index` at (RDNA 3 ISA, swizzled
// buffer addressing: 16-byte elements, 32 records interleaved, a record of 16 * params bytes; the wave's offset in s5 counts 512 bytes, as Mesa's
// load_ring_attr_offset_amd has it).
static uint64_t ring_address(uint32_t attr_offset_sgpr, uint32_t params, uint32_t index, uint32_t param, uint32_t chan) {
  const uint64_t stride = 16ull * params;
  const uint64_t offset = 16ull * param + 4ull * chan;
  const uint64_t swizzled = ((index / 32) * stride + (offset / 16) * 16) * 32 + (index % 32) * 16 + offset % 16;
  return kRingAddr + (uint64_t{attr_offset_sgpr & 0x7FFF} << 9) + swizzled;
}

// ---- the interpreter -----------------------------------------------------------------------------------------------------------------------------------------------------

// (a register the shader reads before it writes it holds kPoison, in the compiled code's registers and here alike)
struct Lane {
  Lane() {
    for (auto& reg : temp)
      for (float& f : reg) f = bits_f(kPoison);
    for (auto& reg : out)
      for (float& f : reg) f = bits_f(kPoison);
    for (auto& reg : in)
      for (float& f : reg) f = bits_f(kPoison);
  }
  float temp[gcn::TgsiShader::kMaxTemps][4];
  float in[gcn::TgsiShader::kMaxInputs][4];
  float out[gcn::TgsiShader::kMaxOutputs][4];
  bool killed = false;
  float tex_coords[3] = {0, 0, 0};          // the coordinates of the last texture instruction
};

// The coordinates a texture instruction sends for a target: x, y for 2D, x, y, z for 3D and 2D arrays, x for 1D, x and the layer for a 1D
// array; for a cube the face coordinates in [1, 2] and the face, sc / (2 |ma|) + 1.5 (the major axis by the cube map rules: z, then y, then x
// on ties), for a cube array the face plus 8 times the layer.
static uint32_t tex_coordinates(uint8_t target, const float a[4], float c[3]) {
  switch (target) {
    case gcn::TgsiShader::kTarget1D: c[0] = a[0]; return 1;
    case gcn::TgsiShader::kTarget1DArray: c[0] = a[0]; c[1] = a[1]; return 2;
    case gcn::TgsiShader::kTarget3D: case gcn::TgsiShader::kTarget2DArray: c[0] = a[0]; c[1] = a[1]; c[2] = a[2]; return 3;
    case gcn::TgsiShader::kTargetCube: case gcn::TgsiShader::kTargetCubeArray: {
      const float x = a[0], y = a[1], z = a[2];
      float sc, tc, ma, face;
      if (fabsf(z) >= fabsf(x) && fabsf(z) >= fabsf(y)) { face = z < 0 ? 5.0f : 4.0f; sc = z < 0 ? -x : x; tc = -y; ma = z; }
      else if (fabsf(y) >= fabsf(x)) { face = y < 0 ? 3.0f : 2.0f; sc = x; tc = y < 0 ? -z : z; ma = y; }
      else { face = x < 0 ? 1.0f : 0.0f; sc = x < 0 ? z : -z; tc = -y; ma = x; }
      const float inv = 1.0f / fabsf(2.0f * ma);
      c[0] = fmaf(sc, inv, 1.5f);
      c[1] = fmaf(tc, inv, 1.5f);
      c[2] = target == gcn::TgsiShader::kTargetCubeArray ? fmaf(a[3], 8.0f, face) : face;
      return 3;
    }
    default: c[0] = a[0]; c[1] = a[1]; return 2;
  }
}

struct Interp {
  const gcn::TgsiShader& sh;
  const float (*constants)[4] = nullptr;
  explicit Interp(const gcn::TgsiShader& s) : sh(s) {}

  float read(const Lane& l, const TgsiSrc& s, uint32_t comp) const {
    const uint32_t sw = s.swizzle[comp];
    float v = 0;
    switch (s.file) {
      case TgsiFile::Temp: v = l.temp[s.index][sw]; break;
      case TgsiFile::In: v = l.in[s.index][sw]; break;
      case TgsiFile::Const: v = constants[s.index][sw]; break;
      case TgsiFile::Imm: v = sh.immediates[s.index].value[sw]; break;
      default: break;
    }
    if (s.absolute) v = fabsf(v);
    if (s.negate) v = -v;
    return v;
  }

  static float fsign(float a) { return a > 0 ? 1.0f : (a < 0 ? -1.0f : 0.0f); }

  void run(Lane& l) const {
    std::vector<size_t> else_of(sh.instructions.count(), 0), end_of(sh.instructions.count(), 0), stack;
    for (size_t n = 0; n < sh.instructions.count(); ++n) {
      const TgsiOp op = sh.instructions[n].op;
      if (op == TgsiOp::If || op == TgsiOp::Uif) stack.push_back(n);
      else if (op == TgsiOp::Else) else_of[stack.back()] = n;
      else if (op == TgsiOp::EndIf) { end_of[stack.back()] = n; if (else_of[stack.back()]) end_of[else_of[stack.back()]] = n; stack.pop_back(); }
    }
    for (size_t n = 0; n < sh.instructions.count() && !l.killed; ++n) {
      const TgsiInst& i = sh.instructions[n];
      float a[4], b[4], c[4], r[4] = {0, 0, 0, 0};
      for (uint32_t k = 0; k < 4; ++k) {
        a[k] = i.src_count > 0 ? read(l, i.src[0], k) : 0;
        b[k] = i.src_count > 1 ? read(l, i.src[1], k) : 0;
        c[k] = i.src_count > 2 ? read(l, i.src[2], k) : 0;
      }
      bool write = true;
      switch (i.op) {
        // (MAD, LRP, the dot products and XPD are fused multiply-adds, as the compiler makes them: graphics 11 has no v_mad_f32)
        case TgsiOp::Mov: for (int k = 0; k < 4; ++k) r[k] = a[k]; break;
        case TgsiOp::Neg: for (int k = 0; k < 4; ++k) r[k] = -a[k]; break;
        case TgsiOp::Abs: for (int k = 0; k < 4; ++k) r[k] = fabsf(a[k]); break;
        case TgsiOp::Add: for (int k = 0; k < 4; ++k) r[k] = a[k] + b[k]; break;
        case TgsiOp::Sub: for (int k = 0; k < 4; ++k) r[k] = a[k] - b[k]; break;
        case TgsiOp::Mul: for (int k = 0; k < 4; ++k) r[k] = a[k] * b[k]; break;
        case TgsiOp::Mad: for (int k = 0; k < 4; ++k) r[k] = fmaf(a[k], b[k], c[k]); break;
        case TgsiOp::Div: for (int k = 0; k < 4; ++k) r[k] = a[k] * (1.0f / b[k]); break;
        case TgsiOp::Lrp: for (int k = 0; k < 4; ++k) r[k] = fmaf(a[k], b[k] - c[k], c[k]); break;
        case TgsiOp::Max: for (int k = 0; k < 4; ++k) r[k] = fmaxf(a[k], b[k]); break;
        case TgsiOp::Min: for (int k = 0; k < 4; ++k) r[k] = fminf(a[k], b[k]); break;
        case TgsiOp::Frc: for (int k = 0; k < 4; ++k) r[k] = a[k] - floorf(a[k]); break;
        case TgsiOp::Flr: for (int k = 0; k < 4; ++k) r[k] = floorf(a[k]); break;
        case TgsiOp::Ceil: for (int k = 0; k < 4; ++k) r[k] = ceilf(a[k]); break;
        case TgsiOp::Trunc: for (int k = 0; k < 4; ++k) r[k] = truncf(a[k]); break;
        case TgsiOp::Round: for (int k = 0; k < 4; ++k) r[k] = nearbyintf(a[k]); break;
        case TgsiOp::Ssg: for (int k = 0; k < 4; ++k) r[k] = fsign(a[k]); break;
        case TgsiOp::Cmp: for (int k = 0; k < 4; ++k) r[k] = a[k] < 0 ? b[k] : c[k]; break;
        case TgsiOp::Seq: for (int k = 0; k < 4; ++k) r[k] = a[k] == b[k] ? 1.0f : 0.0f; break;
        case TgsiOp::Sne: for (int k = 0; k < 4; ++k) r[k] = !(a[k] == b[k]) ? 1.0f : 0.0f; break;
        case TgsiOp::Sge: for (int k = 0; k < 4; ++k) r[k] = a[k] >= b[k] ? 1.0f : 0.0f; break;
        case TgsiOp::Slt: for (int k = 0; k < 4; ++k) r[k] = a[k] < b[k] ? 1.0f : 0.0f; break;
        case TgsiOp::Sgt: for (int k = 0; k < 4; ++k) r[k] = a[k] > b[k] ? 1.0f : 0.0f; break;
        case TgsiOp::Sle: for (int k = 0; k < 4; ++k) r[k] = a[k] <= b[k] ? 1.0f : 0.0f; break;
        case TgsiOp::Rcp: for (int k = 0; k < 4; ++k) r[k] = 1.0f / a[0]; break;
        case TgsiOp::Rsq: for (int k = 0; k < 4; ++k) r[k] = 1.0f / sqrtf(fabsf(a[0])); break;
        case TgsiOp::Sqrt: for (int k = 0; k < 4; ++k) r[k] = sqrtf(a[0]); break;
        case TgsiOp::Ex2: for (int k = 0; k < 4; ++k) r[k] = exp2f(a[0]); break;
        case TgsiOp::Lg2: for (int k = 0; k < 4; ++k) r[k] = log2f(a[0]); break;
        case TgsiOp::Pow: for (int k = 0; k < 4; ++k) r[k] = powf(a[0], b[0]); break;
        case TgsiOp::Sin: for (int k = 0; k < 4; ++k) r[k] = sinf(a[0]); break;
        case TgsiOp::Cos: for (int k = 0; k < 4; ++k) r[k] = cosf(a[0]); break;
        case TgsiOp::Dp2: for (int k = 0; k < 4; ++k) r[k] = fmaf(a[1], b[1], a[0] * b[0]); break;
        case TgsiOp::Dp3: for (int k = 0; k < 4; ++k) r[k] = fmaf(a[2], b[2], fmaf(a[1], b[1], a[0] * b[0])); break;
        case TgsiOp::Dp4: for (int k = 0; k < 4; ++k) r[k] = fmaf(a[3], b[3], fmaf(a[2], b[2], fmaf(a[1], b[1], a[0] * b[0]))); break;
        case TgsiOp::Xpd:
          r[0] = fmaf(-a[2], b[1], a[1] * b[2]);
          r[1] = fmaf(-a[0], b[2], a[2] * b[0]);
          r[2] = fmaf(-a[1], b[0], a[0] * b[1]);
          r[3] = 1.0f;
          break;
        case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: {
          float coords[3] = {0, 0, 0};
          const uint32_t n_coords = tex_coordinates(sh.sampler_target[i.sampler], a, coords);
          for (uint32_t k = 0; k < 3; ++k) l.tex_coords[k] = coords[k];
          sample_fn(7 + i.sampler * 100, 3 + i.sampler * 10, coords, n_coords, i.op == TgsiOp::Txb ? a[3] : 0.0f, i.op == TgsiOp::Txl ? a[3] : 0.0f, r);
          break;
        }
        // integers and masks: the registers' bits
#define BITS(expr) for (int k = 0; k < 4; ++k) { const uint32_t ua = f_bits(a[k]), ub = f_bits(b[k]), uc = f_bits(c[k]); const int32_t ia = (int32_t)ua, ib = (int32_t)ub; (void)ub; (void)uc; (void)ia; (void)ib; r[k] = bits_f((uint32_t)(expr)); }
        case TgsiOp::Fseq: BITS(a[k] == b[k] ? ~0u : 0u) break;
        case TgsiOp::Fsne: BITS(!(a[k] == b[k]) ? ~0u : 0u) break;
        case TgsiOp::Fslt: BITS(a[k] < b[k] ? ~0u : 0u) break;
        case TgsiOp::Fsge: BITS(a[k] >= b[k] ? ~0u : 0u) break;
        case TgsiOp::Useq: BITS(ua == ub ? ~0u : 0u) break;
        case TgsiOp::Usne: BITS(ua != ub ? ~0u : 0u) break;
        case TgsiOp::Uslt: BITS(ua < ub ? ~0u : 0u) break;
        case TgsiOp::Usge: BITS(ua >= ub ? ~0u : 0u) break;
        case TgsiOp::Islt: BITS(ia < ib ? ~0u : 0u) break;
        case TgsiOp::Isge: BITS(ia >= ib ? ~0u : 0u) break;
        case TgsiOp::Uadd: BITS(ua + ub) break;
        case TgsiOp::Umul: BITS(ua * ub) break;
        case TgsiOp::UmulHi: BITS(((uint64_t)ua * ub) >> 32) break;
        case TgsiOp::Umad: BITS(ua * ub + uc) break;
        case TgsiOp::Ineg: BITS(0u - ua) break;
        case TgsiOp::Imax: BITS(ia > ib ? ia : ib) break;
        case TgsiOp::Imin: BITS(ia < ib ? ia : ib) break;
        case TgsiOp::Umax: BITS(ua > ub ? ua : ub) break;
        case TgsiOp::Umin: BITS(ua < ub ? ua : ub) break;
        case TgsiOp::And: BITS(ua & ub) break;
        case TgsiOp::Or: BITS(ua | ub) break;
        case TgsiOp::Xor: BITS(ua ^ ub) break;
        case TgsiOp::Not: BITS(~ua) break;
        case TgsiOp::Shl: BITS(ua << (ub & 31)) break;
        case TgsiOp::Ushr: BITS(ua >> (ub & 31)) break;
        case TgsiOp::Ishr: BITS(ia >> (ub & 31)) break;
        case TgsiOp::F2i: BITS(a[k] != a[k] ? 0 : a[k] >= 2147483648.0f ? 0x7FFFFFFF : a[k] <= -2147483648.0f ? (int32_t)0x80000000 : (int32_t)a[k]) break;
        case TgsiOp::F2u: BITS(!(a[k] > 0) ? 0u : a[k] >= 4294967296.0f ? ~0u : (uint32_t)a[k]) break;
        case TgsiOp::I2f: for (int k = 0; k < 4; ++k) r[k] = (float)(int32_t)f_bits(a[k]); break;
        case TgsiOp::U2f: for (int k = 0; k < 4; ++k) r[k] = (float)f_bits(a[k]); break;
        case TgsiOp::Ucmp: BITS(ua != 0 ? ub : uc) break;
#undef BITS
        case TgsiOp::Uif: write = false; if (f_bits(a[0]) == 0) n = (else_of[n] ? else_of[n] : end_of[n]); break;
        case TgsiOp::Kill: l.killed = true; write = false; break;
        case TgsiOp::KillIf: for (int k = 0; k < 4; ++k) if (a[k] < 0) l.killed = true; write = false; break;
        case TgsiOp::If: write = false; if (a[0] == 0) n = (else_of[n] ? else_of[n] : end_of[n]); break;
        case TgsiOp::Else: write = false; n = end_of[n]; break;       // (reached after the then part)
        case TgsiOp::EndIf: case TgsiOp::End: write = false; break;
      }
      if (write) {
        float* dst = i.dst.file == TgsiFile::Out ? l.out[i.dst.index] : l.temp[i.dst.index];
        for (int k = 0; k < 4; ++k)
          if (i.dst.mask >> k & 1) dst[k] = i.dst.saturate ? (r[k] != r[k] ? 0.0f : (r[k] < 0 ? 0.0f : (r[k] > 1 ? 1.0f : r[k]))) : r[k];
      }
    }
  }
};

// ---- the environment -----------------------------------------------------------------------------------------------------------------------------------------------------

struct Env final : IEnvironment {
  std::map<uint64_t, uint32_t> memory;
  std::map<uint64_t, uint32_t> ring;          // what the vertex shader stored to the attribute ring
  struct Export { uint32_t target, enable; bool done; uint32_t values[kWaveSize][4]; uint32_t lanes; };
  std::vector<Export> exports;
  // the pixel shader's parameters: [quad][slot][chan] = P0, P10, P20
  float params[kWaveSize / 4][abi::kMaxParams][4][3] = {};
  uint32_t param_slots = 0;
  uint32_t bad_m0 = 0, bad_param = 0, loads = 0;
  float ddx[kWaveSize][3] = {}, ddy[kWaveSize][3] = {};
  bool derivatives[kWaveSize] = {};

  bool load32(uint64_t a, uint32_t* v) override {
    auto it = memory.find(a);
    if (it == memory.end()) return false;
    *v = it->second;
    return true;
  }
  bool store32(uint64_t a, uint32_t v) override {
    if (a < kRingAddr || a >= kRingAddr + kRingBytes) return false;
    ring[a] = v;
    return true;
  }
  void param_load(uint32_t m0, uint32_t attr, uint32_t chan, uint32_t quad, float out[3]) override {
    ++loads;
    if (m0 != kPrimMask) ++bad_m0;
    if (attr >= param_slots || quad >= kWaveSize / 4) {
      ++bad_param;
      out[0] = out[1] = out[2] = bits_f(kPoison);
      return;
    }
    for (int k = 0; k < 3; ++k) out[k] = params[quad][attr][chan][k];
  }
  void sample(const SampleRequest& r, float result[4]) override {
    sample_fn(r.image[0], r.sampler[0], r.coords, r.coord_count, r.bias, r.lod, result);
    derivatives[r.lane] = r.derivatives;
    for (uint32_t k = 0; k < 3; ++k) { ddx[r.lane][k] = r.ddx[k]; ddy[r.lane][k] = r.ddy[k]; }
  }
  void export_data(uint32_t target, uint32_t enable, const uint32_t (&values)[kWaveSize][4], uint32_t lanes, bool done) override {
    Export e{target, enable, done, {}, lanes};
    memcpy(e.values, values, sizeof e.values);
    exports.push_back(e);
  }
};

static void put_float(Env& env, uint64_t addr, float f) { env.memory[addr] = f_bits(f); }

// A colour export's channel: FP16_ABGR, two halves a register (r, g in the first; b, a in the second), each rounded toward zero from the
// shader's float (the hardware's v_cvt_pk_rtz_f16_f32: IEEE half, saturating to the largest finite value, infinity and NaN kept).
static float half_to_float(uint16_t h) {
  const uint32_t sign = (h & 0x8000u) << 16, exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FFu;
  float v;
  if (exponent == 0) v = ldexpf(static_cast<float>(mantissa), -24);
  else if (exponent == 31) v = mantissa ? NAN : INFINITY;
  else v = ldexpf(static_cast<float>(mantissa | 0x400u), static_cast<int>(exponent) - 25);
  return sign ? -v : v;
}
static float color_channel(const uint32_t (&values)[4], uint32_t ch) {
  const uint32_t word = values[ch / 2];
  return half_to_float(static_cast<uint16_t>(ch & 1 ? word >> 16 : word & 0xFFFF));
}
// The shader's float as the half it becomes (toward zero): within one half ulp of it, or the largest half when beyond.
static bool close_half(float got, float want) {
  if (got != got || want != want) return got != got && want != want;
  if (isinf(want)) return got == want;
  if (fabsf(want) > 65504.0f) return got == (want > 0 ? 65504.0f : -65504.0f);
  const float a = fabsf(want);
  const float ulp = a < 6.103515625e-5f ? 5.9604645e-8f : ldexpf(1.0f, static_cast<int>(floorf(log2f(a))) - 10);
  return fabsf(got) <= a && a - fabsf(got) < ulp && (got == 0 || (got > 0) == (want > 0));
}

static bool close(float got, float want, float tolerance) {
  if (got == want || (got != got && want != want)) return true;
  if (got != got || want != want) return false;
  const float scale = fabsf(want) > 1.0f ? fabsf(want) : 1.0f;
  return fabsf(got - want) <= tolerance * scale;
}

static const char* status_name(Status s) {
  switch (s) {
    case Status::Running: return "running";
    case Status::Done: return "done";
    case Status::BadInstruction: return "bad instruction";
    case Status::MemoryFault: return "memory fault";
    case Status::StepLimit: return "step limit";
    case Status::BadBranch: return "bad branch";
    case Status::Hazard: return "hazard";
  }
  return "?";
}

// Fills the memory every shader reads: the constants, the vertices and their descriptors, the textures' and samplers' descriptors.
struct Data {
  float constants[gcn::TgsiShader::kMaxConsts][4];
  float vertices[kVertices][kVertexStride / 4];
};
static void fill_memory(Env& env, Data& data, uint32_t seed) {
  Rng rng;
  rng.state = seed * 2654435761u + 99;
  for (uint32_t r = 0; r < gcn::TgsiShader::kMaxConsts; ++r)
    for (uint32_t k = 0; k < 4; ++k) { data.constants[r][k] = rng.range(-2.0f, 2.0f); put_float(env, kConstAddr + r * 16 + k * 4, data.constants[r][k]); }
  for (uint32_t v = 0; v < kVertices; ++v)
    for (uint32_t k = 0; k < kVertexStride / 4; ++k) { data.vertices[v][k] = rng.range(-2.0f, 2.0f); put_float(env, kVertexAddr + v * kVertexStride + k * 4, data.vertices[v][k]); }
  // attribute k: a graphics 11 V# at table + 16 k (32_32_32_32_FLOAT, X Y Z W, the index checked against the vertex count)
  for (uint32_t k = 0; k < abi::kMaxAttributes; ++k) {
    const uint64_t base = kVertexAddr + k * 16;
    env.memory[kTableAddr + k * 16 + 0] = static_cast<uint32_t>(base);
    env.memory[kTableAddr + k * 16 + 4] = static_cast<uint32_t>(base >> 32) | (kVertexStride << 16);
    env.memory[kTableAddr + k * 16 + 8] = kVertices;
    env.memory[kTableAddr + k * 16 + 12] = 4u | 5u << 3 | 6u << 6 | 7u << 9 | 63u << 12 | 1u << 28;
  }
  for (uint32_t k = 0; k < abi::kMaxSamplers; ++k) {
    for (uint32_t w = 0; w < 8; ++w) env.memory[kTableAddr + abi::kImageOffset + k * abi::kImageBytes + w * 4] = 7 + k * 100 + w;
    for (uint32_t w = 0; w < 4; ++w) env.memory[kTableAddr + abi::kSamplerOffset + k * abi::kSamplerBytes + w * 4] = 3 + k * 10 + w;
  }
}

static bool compile(TestAllocator& alloc, const char* name, const char* text, gcn::TgsiShader& sh, Code& code, ShaderInfo& info, std::string* error, uint32_t color_targets = 1) {
  const char* err = nullptr;
  uint32_t line = 0;
  if (!parse_tgsi(alloc, StringView(text), &sh, &err, &line)) {
    printf("FAILED %s: parse error '%s' at line %u\n", name, err, line);
    ++g_failed;
    *error = "parse";
    return false;
  }
  if (!compile_tgsi(sh, code, &info, &err, color_targets)) {
    *error = err ? err : "?";
    return false;
  }
  return true;
}

// ---- the vertex shader ---------------------------------------------------------------------------------------------------------------------------------------------------

// An NGG wave: `es` vertex lanes, `gs` primitive lanes, the wave's place in the subgroup and the attribute ring offset (512-byte units).
struct Ngg {
  uint32_t es = 29, gs = 11, wave = 1, attr_offset = 3;
};

struct VsRun {
  bool ok = false;
  ShaderInfo info;
  uint32_t dwords = 0;
  Ngg ngg;
  Env env;
  Data data;
  std::vector<Lane> lanes;
  uint32_t vertex_of_lane[kWaveSize] = {};
  // a parameter of the vertex in `lane` as the ring holds it
  float ring(uint32_t lane, uint32_t param, uint32_t chan) const {
    auto it = env.ring.find(ring_address(ngg.attr_offset, info.param_exports, ngg.wave * 32 + lane, param, chan));
    return it == env.ring.end() ? bits_f(kPoison) : bits_f(it->second);
  }
};

// Compiles `text` (a vertex shader), runs it as an NGG wave and compares the primitive export, the position and the parameters with the interpreter.
static bool run_vertex(const char* name, const char* text, VsRun& run, float tolerance = 0.0f, uint32_t seed = 1, Ngg ngg = Ngg()) {
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  Code code(alloc);
  std::string error;
  if (!compile(alloc, name, text, sh, code, run.info, &error)) {
    printf("FAILED %s: did not compile: %s\n", name, error.c_str());
    ++g_failed;
    return false;
  }
  run.dwords = code.size();
  run.ngg = ngg;
  fill_memory(run.env, run.data, seed);
  Wave w;
  w.reset(1);       // (the hardware starts an NGG wave with EXEC not set up: one lane was seen on Strix Halo)
  for (uint32_t s = 0; s < 106; ++s) w.sgpr[s] = kPoison;
  for (auto& row : w.vgpr) for (uint32_t& v : row) v = kPoison;
  w.sgpr[0] = 0; w.sgpr[1] = 0;
  w.sgpr[2] = ngg.es << 12 | ngg.gs << 22;                       // (the subgroup's counts: not read by the compiled code)
  w.sgpr[3] = ngg.es | ngg.gs << 8 | ngg.wave << 24;
  w.sgpr[4] = 0;
  w.sgpr[5] = ngg.attr_offset;
  w.sgpr[abi::kVsConstSgpr] = static_cast<uint32_t>(kConstAddr); w.sgpr[abi::kVsConstSgpr + 1] = 0;
  w.sgpr[abi::kVsTableSgpr] = static_cast<uint32_t>(kTableAddr); w.sgpr[abi::kVsTableSgpr + 1] = 0;
  w.sgpr[abi::kVsAttrRingSgpr] = static_cast<uint32_t>(kRingAddr); w.sgpr[abi::kVsAttrRingSgpr + 1] = static_cast<uint32_t>(kRingAddr >> 32);
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    run.vertex_of_lane[lane] = (lane * 7 + 3) % kVertices;
    w.vgpr[0][lane] = 0x00100401u * lane + 0x20000000u;          // the packed primitive (three vertex indices and flags: opaque to the shader)
    w.vgpr[5][lane] = run.vertex_of_lane[lane];
    for (uint32_t v = 1; v < 5; ++v) w.vgpr[v][lane] = 0;
  }
  const Status st = w.run(code.words(), run.env, 200000);
  if (st != Status::Done) {
    printf("FAILED %s: the emulator stopped with '%s' (%s) at pc %u\n", name, status_name(st), w.problem ? w.problem : "", w.pc);
    ++g_failed;
    return false;
  }
  // the interpreter, for the vertex lanes
  Interp interp(sh);
  interp.constants = run.data.constants;
  run.lanes.assign(kWaveSize, Lane());
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    Lane& l = run.lanes[lane];
    for (uint32_t k = 0; k < sh.inputs; ++k)
      for (uint32_t ch = 0; ch < 4; ++ch) l.in[k][ch] = run.data.vertices[run.vertex_of_lane[lane]][4 * k + ch];
    interp.run(l);
  }
  const uint32_t es_mask = ngg.es >= 32 ? ~0u : (1u << ngg.es) - 1, gs_mask = ngg.gs >= 32 ? ~0u : (1u << ngg.gs) - 1;
  // the exports: the primitive (when the wave has primitives), the position (when it has vertices), nothing else
  const size_t want = (gs_mask != 0) + (es_mask != 0);
  if (run.env.exports.size() != want) {
    printf("FAILED %s: %zu exports, expected %zu\n", name, run.env.exports.size(), want);
    ++g_failed;
    return false;
  }
  int position = -1;
  for (uint32_t k = 0; k < sh.outputs; ++k) if (sh.output_semantic[k] == TgsiSemantic::Position) position = static_cast<int>(k);
  for (const Env::Export& ex : run.env.exports) {
    if (ex.target == kExpPrim) {
      if (ex.lanes != gs_mask || ex.enable != 1 || !ex.done) {
        printf("FAILED %s: the primitive export: lanes %08x (want %08x), enable %x, done %d\n", name, ex.lanes, gs_mask, ex.enable, ex.done);
        ++g_failed;
        return false;
      }
      for (uint32_t lane = 0; lane < ngg.gs; ++lane)
        if (ex.values[lane][0] != 0x00100401u * lane + 0x20000000u) {
          printf("FAILED %s: lane %u exports primitive %08x\n", name, lane, ex.values[lane][0]);
          ++g_failed;
          return false;
        }
    } else if (ex.target == kExpPos0) {
      if (ex.lanes != es_mask || ex.enable != 15 || !ex.done || position < 0) {
        printf("FAILED %s: the position export: lanes %08x (want %08x), enable %x, done %d\n", name, ex.lanes, es_mask, ex.enable, ex.done);
        ++g_failed;
        return false;
      }
      for (uint32_t lane = 0; lane < ngg.es; ++lane)
        for (uint32_t ch = 0; ch < 4; ++ch) {
          const float got = bits_f(ex.values[lane][ch]), want_v = run.lanes[lane].out[position][ch];
          if (!close(got, want_v, tolerance)) {
            printf("FAILED %s: position lane %u comp %u: got %.9g want %.9g\n", name, lane, ch, got, want_v);
            ++g_failed;
            return false;
          }
        }
    } else {
      printf("FAILED %s: an export to target %u\n", name, ex.target);
      ++g_failed;
      return false;
    }
  }
  // the parameters: every store inside this wave's part of the ring, and each vertex lane's outputs where the swizzled layout puts them
  const uint32_t params = run.info.param_exports;
  for (const auto& [address, value] : run.env.ring) {
    bool inside = false;
    for (uint32_t lane = 0; lane < kWaveSize && !inside; ++lane)
      for (uint32_t p = 0; p < params && !inside; ++p)
        for (uint32_t ch = 0; ch < 4 && !inside; ++ch) inside = ring_address(ngg.attr_offset, params, ngg.wave * 32 + lane, p, ch) == address;
    if (!inside) {
      printf("FAILED %s: a store to the ring at +%llx, outside the wave's records\n", name, static_cast<unsigned long long>(address - kRingAddr));
      ++g_failed;
      return false;
    }
  }
  for (uint32_t k = 0; k < sh.outputs; ++k) {
    const uint32_t p = run.info.output_param[k];
    if (p == 0xFF) continue;
    for (uint32_t lane = 0; lane < ngg.es; ++lane)
      for (uint32_t ch = 0; ch < 4; ++ch) {
        const float got = run.ring(lane, p, ch), want_v = run.lanes[lane].out[k][ch];
        if (!close(got, want_v, tolerance)) {
          printf("FAILED %s: parameter %u (OUT[%u]) lane %u comp %u in the ring: got %.9g want %.9g\n", name, p, k, lane, ch, got, want_v);
          ++g_failed;
          return false;
        }
      }
  }
  run.ok = true;
  return true;
}

// ---- the pixel shader ----------------------------------------------------------------------------------------------------------------------------------------------------

// The vertex shader that feeds the pixel shaders' GENERIC[0] and GENERIC[1].
static const char* kProducerVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\n"
    "  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[1]\n  2: MOV OUT[2], IN[2]\n  3: END\n";

constexpr uint32_t kFullQuads = 0xFFFFFFFFu, kPartialQuads = 0x7BEDF7DEu;    // every quad covered; most quads with one lane missing

struct PsRun {
  bool compiled = false, ran = false;
  std::string error;
  ShaderInfo info;
  Env env;
  std::vector<Lane> lanes;
  uint32_t live = 0;
};

static float bary_i(uint32_t lane) { return static_cast<float>(lane) / 32.0f + 0.03125f * static_cast<float>(lane & 1); }
static float bary_j(uint32_t lane) { return static_cast<float>(31 - lane) / 64.0f + 0.0625f * static_cast<float>((lane >> 1) & 1); }

// Compiles a pixel shader, feeds its inputs from the producer vertex shader's attribute ring (quad q covers a triangle of the wave's vertices),
// runs it on the lanes of `exec` and compares the colour exports with the interpreter.
static PsRun check_fragment(const char* name, const char* text, float tolerance = 0.0f, uint32_t exec = kFullQuads, uint32_t seed = 1, bool expect_kill = false,
                            uint32_t color_targets = 1) {
  PsRun res;
  VsRun vs;
  if (!run_vertex("producer vertex shader", kProducerVs, vs, 0.0f, seed + 1000)) return res;
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  Code code(alloc);
  if (!compile(alloc, name, text, sh, code, res.info, &res.error, color_targets)) return res;
  res.compiled = true;
  Data data;
  fill_memory(res.env, data, seed);
  // the parameter slots: input k reads slot input_attribute[k]; the producer's output with the same GENERIC index has the parameter
  uint32_t slot_param[abi::kMaxParams];
  for (uint32_t& s : slot_param) s = 0xFF;
  for (uint32_t k = 0; k < sh.inputs; ++k) {
    const uint32_t slot = res.info.input_attribute[k];
    if (slot == 0xFF) continue;
    for (uint32_t o = 0; o < 3; ++o)
      if (o != 0 && o - 1 == sh.input_semantic_index[k]) slot_param[slot] = vs.info.output_param[o];
  }
  res.env.param_slots = res.info.ps_inputs;
  uint32_t triangle[kWaveSize / 4][3];
  for (uint32_t q = 0; q < kWaveSize / 4; ++q) {
    triangle[q][0] = q % vs.ngg.es;
    triangle[q][1] = (q + 3) % vs.ngg.es;
    triangle[q][2] = (q * 5 + 11) % vs.ngg.es;
    for (uint32_t slot = 0; slot < res.info.ps_inputs; ++slot) {
      if (slot_param[slot] == 0xFF) { printf("FAILED %s: parameter slot %u has no producer\n", name, slot); ++g_failed; return res; }
      for (uint32_t ch = 0; ch < 4; ++ch) {
        const float v0 = vs.ring(triangle[q][0], slot_param[slot], ch), v1 = vs.ring(triangle[q][1], slot_param[slot], ch), v2 = vs.ring(triangle[q][2], slot_param[slot], ch);
        res.env.params[q][slot][ch][0] = v0;
        res.env.params[q][slot][ch][1] = v1 - v0;
        res.env.params[q][slot][ch][2] = v2 - v0;
      }
    }
  }
  Wave w;
  w.reset(32);
  for (uint32_t s = 0; s < 106; ++s) w.sgpr[s] = kPoison;
  for (auto& row : w.vgpr) for (uint32_t& v : row) v = kPoison;
  w.sgpr[kCodeExecLo] = exec;
  w.sgpr[abi::kPsConstSgpr] = static_cast<uint32_t>(kConstAddr); w.sgpr[abi::kPsConstSgpr + 1] = 0;
  w.sgpr[abi::kPsTableSgpr] = static_cast<uint32_t>(kTableAddr); w.sgpr[abi::kPsTableSgpr + 1] = 0;
  w.sgpr[abi::kPsPrimMaskSgpr] = kPrimMask;
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {       // (the hardware gives the helper lanes their barycentrics too)
    w.set_vgpr_f(0, lane, bary_i(lane));
    w.set_vgpr_f(1, lane, bary_j(lane));
  }
  const Status st = w.run(code.words(), res.env, 200000);
  if (st != Status::Done) {
    printf("FAILED %s: the emulator stopped with '%s' (%s) at pc %u\n", name, status_name(st), w.problem ? w.problem : "", w.pc);
    ++g_failed;
    return res;
  }
  if (res.env.bad_m0 || res.env.bad_param) {
    printf("FAILED %s: lds_param_load with M0 not the primitive mask (%u) or a parameter slot past the inputs (%u)\n", name, res.env.bad_m0, res.env.bad_param);
    ++g_failed;
    return res;
  }
  res.ran = true;
  // the interpreter, every lane (helper lanes too: the derivative checks use them)
  Interp interp(sh);
  interp.constants = data.constants;
  res.lanes.assign(kWaveSize, Lane());
  uint32_t killed = 0;
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    Lane& l = res.lanes[lane];
    const uint32_t q = lane / 4;
    for (uint32_t k = 0; k < sh.inputs; ++k) {
      const uint32_t slot = res.info.input_attribute[k];
      if (slot == 0xFF) continue;
      for (uint32_t ch = 0; ch < 4; ++ch) {
        const float* p = res.env.params[q][slot][ch];
        l.in[k][ch] = sh.input_flat[k] ? p[0] : fmaf(p[2], bary_j(lane), fmaf(p[1], bary_i(lane), p[0]));
      }
    }
    interp.run(l);
    if (l.killed) killed |= 1u << lane;
  }
  res.live = exec & ~killed;
  // the colours: mrt0 .. mrt(n-1), done on the last, the live lanes exporting
  uint32_t colors = 0;
  int color_out[abi::kMaxColorExports];
  for (int& c : color_out) c = -1;
  for (uint32_t k = 0; k < sh.outputs; ++k)
    if (sh.output_semantic[k] == TgsiSemantic::Color) {
      color_out[sh.output_semantic_index[k]] = static_cast<int>(k);
      if (sh.output_semantic_index[k] + 1u > colors) colors = sh.output_semantic_index[k] + 1u;
    }
  if (sh.color0_writes_all_cbufs) {   // (COLOR[0] to each target)
    for (uint32_t n = 1; n < color_targets; ++n) color_out[n] = color_out[0];
    colors = color_targets;
  }
  if (res.env.exports.size() != colors) {
    printf("FAILED %s: %zu exports, expected %u\n", name, res.env.exports.size(), colors);
    ++g_failed;
    return res;
  }
  for (uint32_t n = 0; n < colors; ++n) {
    const Env::Export& ex = res.env.exports[n];
    if (ex.target != kExpMrt0 + n || ex.enable != 3 || ex.done != (n + 1 == colors) || ex.lanes != res.live) {
      printf("FAILED %s: export %u: target %u enable %x done %d lanes %08x (want lanes %08x)\n", name, n, ex.target, ex.enable, ex.done, ex.lanes, res.live);
      ++g_failed;
      return res;
    }
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
      if (!(res.live >> lane & 1)) continue;
      for (uint32_t ch = 0; ch < 4; ++ch) {
        const float got = color_channel(ex.values[lane], ch), exact = res.lanes[lane].out[color_out[n]][ch];
        // (the interpreter's value as a half; where the case allows the shader its own rounding, that tolerance plus the half's)
        const float want = exact;
        if (!close_half(got, want) && !(tolerance > 0 && close(got, want, tolerance + 1.0f / 1024))) {
          printf("FAILED %s: mrt%u lane %u comp %u: got %.9g want %.9g (exec %08x)\n", name, n, lane, ch, got, want, exec);
          ++g_failed;
          return res;
        }
      }
    }
  }
  if (expect_kill && (killed == 0 || res.live == 0)) {
    printf("FAILED %s: expected some lanes killed and some alive (exec %08x killed %08x)\n", name, exec, killed);
    ++g_failed;
  }
  return res;
}

// ---- the cases -----------------------------------------------------------------------------------------------------------------------------------------------------------

#define VS(body) "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\n" body "  99: END\n"
#define VSI(body) "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\nIMM[2] UINT32 {3, 2, 16777215, 0}\n" body "  99: END\n"
#define FS_HEAD "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\n"
#define FS(body) FS_HEAD "DCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\n" body "  99: END\n"
#define FS_TARGET(target, body) FS_HEAD "DCL SAMP[0]\nDCL SVIEW[0], " target ", FLOAT\n" body "  99: END\n"

static void test_arithmetic() {
  struct Case { const char* name; const char* text; float tolerance; };
  const Case cases[] = {
      {"mov/add/sub/mul", VS("0: MOV TEMP[0], IN[0]\n1: ADD TEMP[1], IN[0], IN[1]\n2: SUB TEMP[2], IN[1], IN[2]\n3: MUL TEMP[3], TEMP[1], TEMP[2]\n4: ADD OUT[0], TEMP[3], TEMP[0]\n5: MUL OUT[1], TEMP[2], TEMP[1]\n"), 0},
      {"mad lrp div", VS("0: MAD TEMP[0], IN[0], IN[1], IN[2]\n1: LRP TEMP[1], IN[3], IN[0], IN[1]\n2: DIV TEMP[2], TEMP[0], TEMP[1]\n3: ADD OUT[0], TEMP[2], TEMP[1]\n4: MOV OUT[1], TEMP[0]\n"), 1e-6f},
      {"max min abs", VS("0: MAX TEMP[0], IN[0], IN[1]\n1: MIN TEMP[1], IN[0], IN[1]\n2: ABS TEMP[2], IN[2]\n3: ADD TEMP[3], TEMP[0], TEMP[1]\n4: ADD OUT[0], TEMP[3], TEMP[2]\n5: SUB OUT[1], TEMP[0], TEMP[1]\n"), 0},
      {"floor frac ceil trunc round", VS("0: FLR TEMP[0], IN[0]\n1: FRC TEMP[1], IN[1]\n2: CEIL TEMP[2], IN[2]\n3: TRUNC TEMP[3], IN[3]\n4: ROUND TEMP[4], IN[0]\n5: ADD TEMP[5], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[5], TEMP[2]\n7: ADD OUT[0], TEMP[5], TEMP[3]\n8: MOV OUT[1], TEMP[4]\n"), 0},
      {"comparisons", VS("0: SEQ TEMP[0], IN[0], IN[1]\n1: SNE TEMP[1], IN[0], IN[1]\n2: SGE TEMP[2], IN[0], IN[1]\n3: SLT TEMP[3], IN[0], IN[1]\n4: SGT TEMP[4], IN[0], IN[1]\n5: SLE TEMP[5], IN[0], IN[1]\n6: MAD TEMP[6], TEMP[0], IMM[0].xxxx, TEMP[1]\n7: MAD TEMP[6], TEMP[2], IMM[0].yyyy, TEMP[6]\n8: MAD TEMP[6], TEMP[3], IMM[1].xxxx, TEMP[6]\n9: ADD OUT[0], TEMP[6], TEMP[4]\n10: MOV OUT[1], TEMP[5]\n"), 0},
      {"cmp ssg", VS("0: CMP TEMP[0], IN[0], IN[1], IN[2]\n1: SSG TEMP[1], IN[3]\n2: ADD OUT[0], TEMP[0], TEMP[1]\n3: CMP OUT[1], -IN[0], IN[2], IN[3]\n"), 0},
      {"scalar functions", VS("0: RCP TEMP[0], IN[0].yyyy\n1: RSQ TEMP[1], IN[1].zzzz\n2: SQRT TEMP[2].xy, IN[2].wwww\n3: EX2 TEMP[3], IN[3].xxxx\n4: LG2 TEMP[4], IN[0].wwww\n5: ADD TEMP[5], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[5], TEMP[2]\n7: ADD OUT[0], TEMP[5], TEMP[3]\n8: MOV OUT[1], TEMP[4]\n"), 2e-6f},
      {"pow sin cos", VS("0: ABS TEMP[0], IN[0]\n1: POW TEMP[1], TEMP[0].xxxx, IN[1].yyyy\n2: SIN TEMP[2], IN[2].zzzz\n3: COS TEMP[3], IN[3].wwww\n4: ADD OUT[0], TEMP[1], TEMP[2]\n5: MOV OUT[1], TEMP[3]\n"), 2e-5f},
      {"dot cross", VS("0: DP2 TEMP[0], IN[0], IN[1]\n1: DP3 TEMP[1], IN[1], IN[2]\n2: DP4 TEMP[2], IN[2], IN[3]\n3: XPD TEMP[3], IN[0], IN[3]\n4: ADD TEMP[4], TEMP[0], TEMP[1]\n5: ADD OUT[0], TEMP[4], TEMP[2]\n6: MOV OUT[1], TEMP[3]\n"), 0},
      {"swizzles and write masks", VS("0: MOV TEMP[0].xz, IN[0].wzyx\n1: MOV TEMP[0].yw, IN[1].zzxy\n2: ADD TEMP[1].xyw, TEMP[0].yxwz, IN[2].xxyy\n3: MUL OUT[0].zx, TEMP[1], IN[3].wwww\n4: MOV OUT[0].yw, TEMP[0]\n5: MOV OUT[1], TEMP[1].wwxy\n"), 0},
      {"source modifiers", VS("0: ADD TEMP[0], -IN[0], |IN[1]|\n1: MUL TEMP[1], -|IN[2]|, IN[3]\n2: MAD TEMP[2], |IN[0]|, -IN[1], -IN[2]\n3: ADD OUT[0], TEMP[0], TEMP[1]\n4: ADD OUT[1], TEMP[2], -TEMP[0]\n"), 0},
      {"destination is a source", VS("0: MOV TEMP[0], IN[0]\n1: MOV TEMP[0], TEMP[0].wzyx\n2: ADD TEMP[0], TEMP[0], TEMP[0].yxwz\n3: MUL TEMP[0].xy, TEMP[0].yxzw, TEMP[0].xyzw\n4: MOV OUT[0], TEMP[0]\n5: MOV TEMP[1], TEMP[0].wzyx\n6: MOV TEMP[1].xy, TEMP[1].yxzw\n7: MOV OUT[1], TEMP[1]\n"), 0},
      {"saturate", VS("0: ADD_SAT TEMP[0], IN[0], IN[1]\n1: MUL_SAT TEMP[1], IN[2], IMM[0].yyyy\n2: MAD_SAT OUT[0], IN[0], IN[1], IN[2]\n3: ADD OUT[1], TEMP[0], TEMP[1]\n"), 0},
      {"constants and literals", VS("0: ADD TEMP[0], CONST[0], CONST[1]\n1: MAD TEMP[1], CONST[2], CONST[3], CONST[4]\n2: MUL TEMP[2], CONST[2], IN[0]\n3: ADD TEMP[3], IN[1], IMM[1].yyyy\n4: MAD TEMP[4], CONST[5], IMM[1].xxxx, IMM[1].wwww\n5: ADD OUT[0], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[2], TEMP[3]\n7: ADD OUT[1], TEMP[5], TEMP[4]\n"), 0},
      {"one scalar per instruction", VS("0: MAD TEMP[0], CONST[0].xxxx, CONST[1].yyyy, CONST[2].zzzz\n1: MAD TEMP[1], CONST[0].xxxx, IMM[1].xxxx, IMM[1].zzzz\n2: CMP TEMP[2], CONST[3], CONST[4], IN[0]\n3: LRP TEMP[3], CONST[0], CONST[1], CONST[2]\n4: ADD OUT[0], TEMP[0], TEMP[1]\n5: ADD OUT[1], TEMP[2], TEMP[3]\n"), 0},
  };
  for (const Case& c : cases) {
    VsRun run;
    run_vertex(c.name, c.text, run, c.tolerance);
  }
}

// Integers and masks: the results are brought back to floats (a mask selects between floats, an integer is converted) so that they compare.
static void test_integers() {
  struct Case { const char* name; const char* text; };
  const Case cases[] = {
      {"float comparisons to masks, selected", VSI("0: FSLT TEMP[0], IN[0], IN[1]\n1: FSGE TEMP[1], IN[0], IN[1]\n2: FSEQ TEMP[2], IN[2], IN[2]\n3: FSNE TEMP[3], IN[2], IN[3]\n4: UCMP TEMP[4], TEMP[0], IN[2], IN[3]\n5: UCMP TEMP[5], TEMP[1], IN[2], IN[3]\n6: AND TEMP[6], TEMP[2], IN[0]\n7: AND TEMP[7], TEMP[3], IN[1]\n8: ADD TEMP[4], TEMP[4], TEMP[5]\n9: ADD OUT[0], TEMP[4], TEMP[6]\n10: MOV OUT[1], TEMP[7]\n")},
      {"conversions and integer arithmetic", VSI("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[1], TEMP[0]\n2: MUL TEMP[2], IN[1], IMM[1].zzzz\n3: F2I TEMP[2], TEMP[2]\n4: UADD TEMP[3], TEMP[1], TEMP[2]\n5: UMUL TEMP[4], TEMP[1], TEMP[2]\n6: UMAD TEMP[5], TEMP[1], TEMP[2], TEMP[3]\n7: UMUL_HI TEMP[6], TEMP[1], TEMP[5]\n8: I2F TEMP[3], TEMP[3]\n9: I2F TEMP[4], TEMP[4]\n10: I2F TEMP[5], TEMP[5]\n11: I2F TEMP[6], TEMP[6]\n12: ADD TEMP[3], TEMP[3], TEMP[4]\n13: ADD OUT[0], TEMP[3], TEMP[5]\n14: MOV OUT[1], TEMP[6]\n")},
      {"unsigned conversions, minimum and maximum", VSI("0: ABS TEMP[0], IN[0]\n1: MUL TEMP[0], TEMP[0], IMM[1].zzzz\n2: F2U TEMP[1], TEMP[0]\n3: MUL TEMP[2], IN[1], IMM[1].zzzz\n4: F2I TEMP[2], TEMP[2]\n5: UMAX TEMP[3], TEMP[1], TEMP[2]\n6: UMIN TEMP[4], TEMP[1], TEMP[2]\n7: IMAX TEMP[5], TEMP[1], TEMP[2]\n8: IMIN TEMP[6], TEMP[1], TEMP[2]\n9: U2F TEMP[3], TEMP[3]\n10: U2F TEMP[4], TEMP[4]\n11: I2F TEMP[5], TEMP[5]\n12: I2F TEMP[6], TEMP[6]\n13: ADD TEMP[3], TEMP[3], TEMP[4]\n14: ADD OUT[0], TEMP[3], TEMP[5]\n15: MOV OUT[1], TEMP[6]\n")},
      {"bitwise operations and shifts", VSI("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: MUL TEMP[1], IN[1], IMM[1].zzzz\n3: F2I TEMP[1], TEMP[1]\n4: OR TEMP[2], TEMP[0], TEMP[1]\n5: XOR TEMP[3], TEMP[0], TEMP[1]\n6: NOT TEMP[4], TEMP[0]\n7: SHL TEMP[5], TEMP[0], IMM[2].xxxx\n8: USHR TEMP[6], TEMP[1], IMM[2].yyyy\n9: ISHR TEMP[7], TEMP[1], IMM[2].yyyy\n10: AND TEMP[5], TEMP[5], IMM[2].zzzz\n11: I2F TEMP[2], TEMP[2]\n12: I2F TEMP[3], TEMP[3]\n13: I2F TEMP[4], TEMP[4]\n14: I2F TEMP[5], TEMP[5]\n15: U2F TEMP[6], TEMP[6]\n16: I2F TEMP[7], TEMP[7]\n17: ADD TEMP[2], TEMP[2], TEMP[3]\n18: ADD TEMP[2], TEMP[2], TEMP[4]\n19: ADD OUT[0], TEMP[2], TEMP[5]\n20: ADD OUT[1], TEMP[6], TEMP[7]\n")},
      {"integer comparisons", VSI("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: MUL TEMP[1], IN[1], IMM[1].zzzz\n3: F2I TEMP[1], TEMP[1]\n4: USEQ TEMP[2], TEMP[0], TEMP[0]\n5: USNE TEMP[3], TEMP[0], TEMP[1]\n6: USLT TEMP[4], TEMP[0], TEMP[1]\n7: USGE TEMP[5], TEMP[0], TEMP[1]\n8: ISLT TEMP[6], TEMP[0], TEMP[1]\n9: ISGE TEMP[7], TEMP[0], TEMP[1]\n10: AND TEMP[2], TEMP[2], IMM[1].xxxx\n11: AND TEMP[3], TEMP[3], IMM[1].yyyy\n12: AND TEMP[4], TEMP[4], IMM[1].wwww\n13: AND TEMP[5], TEMP[5], IMM[0].yyyy\n14: AND TEMP[6], TEMP[6], IN[2]\n15: AND TEMP[7], TEMP[7], IN[3]\n16: ADD TEMP[2], TEMP[2], TEMP[3]\n17: ADD TEMP[2], TEMP[2], TEMP[4]\n18: ADD OUT[0], TEMP[2], TEMP[5]\n19: ADD OUT[1], TEMP[6], TEMP[7]\n")},
      {"integer negation", VSI("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: INEG TEMP[1], TEMP[0]\n3: I2F TEMP[2], TEMP[1]\n4: MOV OUT[0], TEMP[2]\n5: MOV OUT[1], IN[1]\n")},
      {"if on a mask", VSI("0: FSLT TEMP[0], IN[0], IN[1]\n1: MOV TEMP[1], IN[2]\n2: UIF TEMP[0].xxxx\n3: ADD TEMP[1], IN[2], IN[3]\n4: ELSE\n5: FSGE TEMP[2], IN[2], IN[3]\n6: UIF TEMP[2].yyyy\n7: MUL TEMP[1], IN[2], IN[3]\n8: ENDIF\n9: ENDIF\n10: MOV OUT[0], TEMP[1]\n11: MOV OUT[1], IN[0]\n")},
      {"if else in a vertex shader", VS("0: SLT TEMP[0], IN[0].xxxx, IN[1].xxxx\n1: MOV TEMP[1], IN[2]\n2: IF TEMP[0].xxxx\n3: ADD TEMP[1], IN[2], IN[3]\n4: ELSE\n5: MUL TEMP[1], IN[2], IN[3]\n6: ENDIF\n7: MOV OUT[0], TEMP[1]\n8: MOV OUT[1], IN[0]\n")},
  };
  for (const Case& c : cases) {
    VsRun run;
    run_vertex(c.name, c.text, run, 0);
  }
}

// The NGG wrapper with other counts: one triangle (three vertices, one primitive: the vertex lanes past the primitive lanes must still run), a
// full wave, a wave with primitives and no vertices, with vertices and no primitives, the first wave of a subgroup, an attribute ring offset of 0.
static void test_ngg() {
  const char* text =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[3]\nDCL CONST[0..3]\nDCL TEMP[0]\n"
      "  0: MUL TEMP[0], CONST[0], IN[0].xxxx\n  1: MAD TEMP[0], CONST[1], IN[0].yyyy, TEMP[0]\n  2: MAD TEMP[0], CONST[2], IN[0].zzzz, TEMP[0]\n"
      "  3: ADD OUT[0], TEMP[0], CONST[3]\n  4: MOV OUT[1], IN[1]\n  5: ADD OUT[2], IN[1], IN[0]\n  6: END\n";
  const Ngg configs[] = {{3, 1, 0, 0}, {3, 1, 2, 5}, {32, 32, 0, 1}, {0, 7, 3, 2}, {6, 0, 1, 4}, {29, 11, 7, 0x7FFF}, {8, 30, 0, 9}};
  for (const Ngg& n : configs) {
    char name[96];
    snprintf(name, sizeof name, "NGG %u vertices %u primitives wave %u ring offset %u", n.es, n.gs, n.wave, n.attr_offset);
    VsRun run;
    run_vertex(name, text, run, 0, 2, n);
  }
  // nine attributes: more vertex buffers than the shader keeps descriptors for (one shared set, loaded before each fetch)
  const char* nine =
      "VERT\nDCL IN[0..8]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL TEMP[0..1]\n"
      "  0: ADD TEMP[0], IN[0], IN[1]\n  1: ADD TEMP[0], TEMP[0], IN[2]\n  2: ADD TEMP[0], TEMP[0], IN[3]\n  3: ADD TEMP[1], IN[4], IN[5]\n"
      "  4: ADD TEMP[1], TEMP[1], IN[6]\n  5: ADD TEMP[1], TEMP[1], IN[7]\n  6: MOV OUT[0], IN[8]\n  7: MOV OUT[1], TEMP[0]\n  8: MOV OUT[2], TEMP[1]\n  9: END\n";
  VsRun run;
  run_vertex("nine vertex attributes", nine, run, 0);
  CHECK(run.ok && run.info.attributes_used == 0x1FF && run.info.param_exports == 2);
}

static void test_fragment() {
  struct Case { const char* name; const char* text; float tolerance; bool kill; };
  const Case cases[] = {
      {"colour from inputs", FS("0: MUL TEMP[0], IN[0], IN[1]\n1: ADD OUT[0], TEMP[0], CONST[0]\n"), 0, false},
      {"texture", FS("0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], IN[1]\n"), 0, false},
      {"two textures", FS("0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: TEX TEMP[1], IN[1].yxzw, SAMP[1], 2D\n2: ADD OUT[0], TEMP[0], TEMP[1]\n"), 0, false},
      {"texture bias", FS("0: TXB TEMP[0], IN[0], SAMP[0], 2D\n1: MOV OUT[0], TEMP[0]\n"), 0, false},
      {"texture lod", FS("0: TXL TEMP[0], IN[1].wzyx, SAMP[1], 2D\n1: MOV OUT[0], TEMP[0]\n"), 0, false},
      {"texture into its own coordinates", FS("0: MOV TEMP[0], IN[0]\n1: TEX TEMP[0], TEMP[0], SAMP[0], 2D\n2: MOV OUT[0], TEMP[0]\n"), 0, false},
      {"texture with a write mask and saturation", FS("0: MOV TEMP[0], IN[1]\n1: TEX_SAT TEMP[0].yw, IN[0], SAMP[1], 2D\n2: MOV OUT[0], TEMP[0]\n"), 0, false},
      {"if else endif", FS("0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: MUL TEMP[1], IN[0], IMM[0].yyyy\n3: ELSE\n4: ADD TEMP[1], IN[1], CONST[1]\n5: ENDIF\n6: MOV OUT[0], TEMP[1]\n"), 0, false},
      {"if without else", FS("0: MOV TEMP[1], IN[0]\n1: SGT TEMP[0], IN[0].yyyy, CONST[0].yyyy\n2: IF TEMP[0].xxxx\n3: ADD TEMP[1], TEMP[1], IMM[0].zzzz\n4: ENDIF\n5: MOV OUT[0], TEMP[1]\n"), 0, false},
      {"nested ifs", FS("0: MOV TEMP[2], IN[0]\n1: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n2: IF TEMP[0].xxxx\n3: SLT TEMP[1], IN[1].yyyy, CONST[1].yyyy\n4: IF TEMP[1].xxxx\n5: ADD TEMP[2], TEMP[2], IMM[0].xxxx\n6: ELSE\n7: SUB TEMP[2], TEMP[2], IMM[0].yyyy\n8: ENDIF\n9: MUL TEMP[2], TEMP[2], IMM[0].yyyy\n10: ELSE\n11: SGT TEMP[1], IN[0].zzzz, CONST[2].zzzz\n12: IF TEMP[1].xxxx\n13: MOV TEMP[2], IN[1]\n14: ENDIF\n15: ENDIF\n16: MOV OUT[0], TEMP[2]\n"), 0, false},
      {"discard", FS("0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: KILL\n3: ENDIF\n4: MOV OUT[0], IN[1]\n"), 0, true},
      {"discard if", FS("0: MUL TEMP[0], IN[0], IN[1].wzyx\n1: KILL_IF TEMP[0]\n2: MUL OUT[0], IN[1], TEMP[0]\n"), 0, true},
      {"discard in else, then more work", FS("0: SLT TEMP[0], IN[1].yyyy, CONST[0].yyyy\n1: MOV TEMP[1], IN[0]\n2: IF TEMP[0].xxxx\n3: ADD TEMP[1], TEMP[1], IMM[0].xxxx\n4: ELSE\n5: SLT TEMP[2], IN[0].zzzz, CONST[1].zzzz\n6: IF TEMP[2].xxxx\n7: KILL\n8: ENDIF\n9: MUL TEMP[1], TEMP[1], IMM[0].yyyy\n10: ENDIF\n11: ADD OUT[0], TEMP[1], IN[1]\n"), 0, true},
      {"discard, then a texture", FS("0: ADD TEMP[0], IN[0], CONST[0]\n1: KILL_IF TEMP[0].xyxy\n2: TEX TEMP[1], IN[1], SAMP[0], 2D\n3: ADD OUT[0], TEMP[1], TEMP[0]\n"), 0, true},
      {"varying with flat input", "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: ADD OUT[0], IN[0], IN[1]\n  1: END\n", 0, false},
      {"only the second input", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MUL OUT[0], IN[1], IN[1].wzyx\n  1: END\n", 0, false},
      {"arithmetic in a pixel shader", FS("0: DP3 TEMP[0], IN[0], IN[1]\n1: RSQ TEMP[1], TEMP[0].xxxx\n2: MAD TEMP[2], IN[0], TEMP[1], CONST[2]\n3: XPD TEMP[3], IN[0], IN[1]\n4: LRP_SAT OUT[0], CONST[3], TEMP[2], TEMP[3]\n"), 2e-6f, false},
  };
  for (const Case& c : cases) {
    for (uint32_t exec : {kFullQuads, kPartialQuads}) {
      const PsRun r = check_fragment(c.name, c.text, c.tolerance, exec, 1, c.kill);
      if (!r.compiled) { printf("FAILED %s: did not compile: %s\n", c.name, r.error.c_str()); ++g_failed; break; }
    }
  }
}

// Textures of every target, with the bias and lod forms, through the registers the compiler keeps and through the shared set.
static void test_textures() {
  struct Case { const char* name; const char* text; float tolerance; };
  const Case cases[] = {
      {"1D", FS_TARGET("1D", "0: TEX OUT[0], IN[0], SAMP[0], 1D\n"), 0},
      {"1D array", FS_TARGET("1D_ARRAY", "0: TEX OUT[0], IN[0].yzwx, SAMP[0], 1D_ARRAY\n"), 0},
      {"2D array", FS_TARGET("2D_ARRAY", "0: TEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n"), 0},
      {"3D", FS_TARGET("3D", "0: TEX OUT[0], IN[1], SAMP[0], 3D\n"), 0},
      {"3D lod", FS_TARGET("3D", "0: TXL OUT[0], IN[1], SAMP[0], 3D\n"), 0},
      {"2D array bias", FS_TARGET("2D_ARRAY", "0: TXB OUT[0], IN[1].zyxw, SAMP[0], 2D_ARRAY\n"), 0},
      {"cube", FS_TARGET("CUBE", "0: TEX OUT[0], IN[0], SAMP[0], CUBE\n"), 1e-6f},
      {"cube bias", FS_TARGET("CUBE", "0: TXB OUT[0], IN[1], SAMP[0], CUBE\n"), 1e-6f},
      {"cube lod", FS_TARGET("CUBE", "0: TXL OUT[0], IN[0].zxyw, SAMP[0], CUBE\n"), 1e-6f},
      {"cube from constants", FS_TARGET("CUBE", "0: MUL TEMP[0], IN[0], CONST[1]\n1: TEX OUT[0], TEMP[0], SAMP[0], CUBE\n"), 1e-6f},
      {"cube array", FS_TARGET("CUBE_ARRAY", "0: ABS TEMP[0], IN[1]\n1: FLR TEMP[0].w, TEMP[0]\n2: MOV TEMP[0].xyz, IN[0]\n3: TEX OUT[0], TEMP[0], SAMP[0], CUBE_ARRAY\n"), 1e-6f},
      {"five samplers (one shared descriptor set)",
       "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0..4]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\n"
       "DCL SVIEW[2], 3D, FLOAT\nDCL SVIEW[3], 2D, FLOAT\nDCL SVIEW[4], CUBE, FLOAT\nDCL TEMP[0..2]\n"
       "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: TXB TEMP[1], IN[1], SAMP[1], 2D\n  2: ADD TEMP[0], TEMP[0], TEMP[1]\n  3: TEX TEMP[1], IN[1].yzxw, SAMP[2], 3D\n"
       "  4: ADD TEMP[0], TEMP[0], TEMP[1]\n  5: TXL TEMP[1], IN[0].wzyx, SAMP[3], 2D\n  6: ADD TEMP[0], TEMP[0], TEMP[1]\n  7: TEX TEMP[2], IN[1], SAMP[4], CUBE\n"
       "  8: ADD OUT[0], TEMP[0], TEMP[2]\n  9: END\n", 1e-6f},
  };
  for (const Case& c : cases) {
    for (uint32_t exec : {kFullQuads, kPartialQuads}) {
      const PsRun r = check_fragment(c.name, c.text, c.tolerance, exec, 3);
      if (!r.compiled) { printf("FAILED %s: did not compile: %s\n", c.name, r.error.c_str()); ++g_failed; break; }
    }
  }
}

// The implicit derivatives of a sample in partly covered quads: the helper lanes must hold the coordinates too (whole quad mode), or the
// level of detail goes wrong at every triangle edge.
static void test_derivatives() {
  struct Case { const char* name; const char* text; bool known_gap; };
  const Case cases[] = {
      {"derivatives of an input", FS("0: TEX OUT[0], IN[0], SAMP[0], 2D\n"), false},
      {"derivatives of a swizzled input with a bias", FS("0: TXB OUT[0], IN[1].wzyx, SAMP[0], 2D\n"), false},
      {"derivatives of a computed coordinate", FS("0: MUL TEMP[0], IN[0], CONST[0]\n1: TEX OUT[0], TEMP[0], SAMP[0], 2D\n"), false},
      {"derivatives of a coordinate computed after a kill and in an if",
       FS("0: KILL_IF IN[1].xxxx\n1: IF CONST[0].xxxx\n2: MUL TEMP[0], IN[0], CONST[0]\n3: TEX OUT[0], TEMP[0], SAMP[0], 2D\n4: ELSE\n5: MOV OUT[0], IN[1]\n6: ENDIF\n"), false},
  };
  for (const Case& c : cases) {
    const PsRun r = check_fragment(c.name, c.text, 0, kPartialQuads, 5);
    if (!r.ran) continue;
    bool wrong = false;
    for (uint32_t lane = 0; lane < kWaveSize && !wrong; ++lane) {
      if (!(r.live >> lane & 1)) continue;
      const uint32_t q = lane & ~3u;
      wrong |= !r.env.derivatives[lane];
      for (uint32_t k = 0; k < 2 && !wrong; ++k) {
        const float dx = r.lanes[q + 1].tex_coords[k] - r.lanes[q].tex_coords[k], dy = r.lanes[q + 2].tex_coords[k] - r.lanes[q].tex_coords[k];
        if (!close(r.env.ddx[lane][k], dx, 1e-5f) || !close(r.env.ddy[lane][k], dy, 1e-5f)) {
          if (!c.known_gap) printf("FAILED %s: lane %u coordinate %u: ddx %.9g ddy %.9g, want %.9g %.9g\n", c.name, lane, k, r.env.ddx[lane][k], r.env.ddy[lane][k], dx, dy);
          wrong = true;
        }
      }
    }
    if (wrong && c.known_gap) {
      printf("NOTE %s: the helper lanes do not compute the coordinate (the shader body runs in exact mode), so the implicit derivatives are wrong in partly covered quads\n", c.name);
      ++g_notes;
    } else if (wrong) {
      ++g_failed;
    } else if (c.known_gap) {
      printf("NOTE %s: now correct; drop the known_gap mark\n", c.name);
    }
  }
}

// Several colour outputs: COLOR[n] goes to mrt n, the last with done, in either declaration order.
static void test_colours() {
  check_fragment("two colours", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\n"
                                "  0: MOV OUT[0], IN[0]\n  1: ADD OUT[1], IN[0], IN[1]\n  2: END\n", 0, kPartialQuads);
  check_fragment("two colours, declared the other way", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR[1]\nDCL OUT[1], COLOR\n"
                                                        "  0: MUL OUT[0], IN[1], IN[0]\n  1: MOV OUT[1], IN[1]\n  2: END\n");
  const PsRun eight = check_fragment(
      "eight colours, with discard",
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\n"
      "DCL OUT[4], COLOR[4]\nDCL OUT[5], COLOR[5]\nDCL OUT[6], COLOR[6]\nDCL OUT[7], COLOR[7]\nDCL TEMP[0]\n"
      "  0: KILL_IF IN[0].xxxx\n  1: MOV OUT[0], IN[0]\n  2: MOV OUT[1], IN[1]\n  3: ADD OUT[2], IN[0], IN[1]\n  4: SUB OUT[3], IN[0], IN[1]\n  5: MUL OUT[4], IN[0], IN[1]\n"
      "  6: MAX OUT[5], IN[0], IN[1]\n  7: MIN OUT[6], IN[0], IN[1]\n  8: ABS OUT[7], IN[1]\n  9: END\n", 0, kPartialQuads, 1, true);
  CHECK(eight.ran && eight.info.color_outputs == 8);
  // FS_COLOR0_WRITES_ALL_CBUFS: COLOR[0] exported to each of the pipeline's targets (1, 3 and 8), the kill and the texture's whole quad mode too
  const char* kBroadcast = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\n"
                           "DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                           "  0: KILL_IF IN[1].yyyy\n  1: TEX TEMP[0], IN[0], SAMP[0], 2D\n  2: MAD OUT[0], TEMP[0], IN[1], IN[0]\n  3: END\n";
  for (const uint32_t targets : {1u, 3u, 8u}) {
    const PsRun r = check_fragment("COLOR[0] to every target", kBroadcast, 1e-6f, kPartialQuads, 7, false, targets);
    CHECK(r.ran && r.info.color0_broadcast && r.info.color_outputs == targets);
  }
  // the property's refusals: another colour beside COLOR[0], a target count past eight, an unknown property, a property of another stage
  const struct { const char* name; const char* text; uint32_t targets; } bad[] = {
      {"FS_COLOR0_WRITES_ALL_CBUFS with COLOR[1]", "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\n"
                                                    "  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n", 2},
      {"nine targets", "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n", 9},
  };
  for (const auto& b : bad) {
    TestAllocator alloc;
    gcn::TgsiShader sh(alloc);
    Code code(alloc);
    ShaderInfo info;
    std::string error;
    if (compile(alloc, b.name, b.text, sh, code, info, &error, b.targets)) printf("FAILED %s: compiled\n", b.name), ++g_failed;
  }
  for (const char* text : {"FRAG\nPROPERTY FS_COORD_ORIGIN 1\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IMM[0]\n  1: END\n",
                           "VERT\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], POSITION\n  0: END\n", "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS\n  0: END\n"}) {
    TestAllocator alloc;
    gcn::TgsiShader sh(alloc);
    const char* err = nullptr;
    uint32_t line = 0;
    if (parse_tgsi(alloc, StringView(text), &sh, &err, &line)) printf("FAILED a property the parser must refuse was taken: %s\n", text), ++g_failed;
  }
}

static void test_refusals() {
  struct Case { const char* name; const char* text; const char* error_part; };
  const Case cases[] = {
      {"no position", "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL TEMP[0]\n  0: MOV OUT[0], IN[0]\n  1: END\n", "position"},
      {"two positions", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n", "two position"},
      {"no colour", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], GENERIC[0]\n  0: MOV OUT[0], IN[0]\n  1: END\n", "colour"},
      {"depth out", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n", "depth"},
      {"fragment position", "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n", "position"},
      {"texture in vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL TEMP[0]\n  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MOV OUT[0], TEMP[0]\n  2: END\n", "vertex"},
      {"kill in vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: KILL\n  1: MOV OUT[0], IN[0]\n  2: END\n", "discard"},
      {"unbalanced if", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: IF IN[0].xxxx\n  1: MOV OUT[0], IN[0]\n  2: END\n", "ENDIF"},
      {"too deep", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: IF IN[0].xxxx\n  1: IF IN[0].xxxx\n  2: IF IN[0].xxxx\n  3: IF IN[0].xxxx\n  4: IF IN[0].xxxx\n  5: IF IN[0].xxxx\n  6: IF IN[0].xxxx\n  7: IF IN[0].xxxx\n  8: IF IN[0].xxxx\n  9: MOV OUT[0], IN[0]\n  10: ENDIF\n  11: ENDIF\n  12: ENDIF\n  13: ENDIF\n  14: ENDIF\n  15: ENDIF\n  16: ENDIF\n  17: ENDIF\n  18: ENDIF\n  19: END\n", "deeply"},
      {"a colour left out", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[2]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n", "missing"},
      {"a ninth colour", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[8]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n", "COLOR[7]"},
      {"the same colour twice", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n", "declared twice"},
      {"only the second colour", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[1]\n  0: MOV OUT[0], IN[0]\n  1: END\n", "COLOR[1]"},
      {"a cube array with a bias", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\n  0: TXB OUT[0], IN[0], SAMP[0], CUBE_ARRAY\n  1: END\n", "cube array"},
  };
  TestAllocator alloc;
  for (const Case& c : cases) {
    gcn::TgsiShader sh(alloc);
    const char* error = nullptr;
    uint32_t line = 0;
    if (!parse_tgsi(alloc, StringView(c.text), &sh, &error, &line)) { printf("FAILED %s: parse: %s line %u\n", c.name, error, line); ++g_failed; continue; }
    Code code(alloc);
    ShaderInfo info;
    const bool ok = compile_tgsi(sh, code, &info, &error);
    if (ok || !error || !strstr(error, c.error_part)) { printf("FAILED %s: %s\n", c.name, ok ? "compiled" : error); ++g_failed; }
  }
  // the parser's refusals
  const char* bad[] = {"", "VERT\n", "FRAG\nDCL OUT[0], COLOR\n  0: FOO OUT[0], IN[0]\n  1: END\n", "FRAG\n  0: MOV OUT[0], IN[0]\n  1: END\n  2: MOV OUT[0], IN[0]\n", "FRAG\nDCL IN[0]\n  0: MOV OUT[0] IN[0]\n  1: END\n",
                       "FRAG\nDCL OUT[0], COLOR\n  0: MOV OUT[0], CONST[\n  1: END\n", "FRAG\nIMM[1] FLT32 {1, 2, 3, 4}\n  0: END\n", "GEOM\n", "FRAG\nDCL TEMP[0..999]\n  0: END\n",
                       "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], RECT, FLOAT\n  0: TEX OUT[0], IN[0], SAMP[0], RECT\n  1: END\n",
                       "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE, FLOAT\n  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n"};
  for (const char* t : bad) {
    gcn::TgsiShader sh(alloc);
    const char* error = nullptr;
    uint32_t line = 0;
    if (parse_tgsi(alloc, StringView(t), &sh, &error, &line)) { printf("FAILED: parsed %s\n", t); ++g_failed; }
  }
}

// the built-in shaders of the OS, compiled and run, and what a driver reads from ShaderInfo
static void test_builtin_shaders() {
  const char* colored_vertex =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0]\n"
      "  0: MUL TEMP[0], CONST[0], IN[0].xxxx\n  1: MAD TEMP[0], CONST[1], IN[0].yyyy, TEMP[0]\n  2: MAD TEMP[0], CONST[2], IN[0].zzzz, TEMP[0]\n  3: ADD OUT[0], TEMP[0], CONST[3]\n  4: MOV OUT[1], IN[1]\n  5: END\n";
  const char* colored_fragment = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
  const char* textured_fragment =
      "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n";
  VsRun vs;
  CHECK(run_vertex("colored vertex", colored_vertex, vs));
  CHECK(vs.ok && !vs.info.fragment && vs.info.param_exports == 1 && vs.info.output_param[0] == 0xFF && vs.info.output_param[1] == 0 && vs.info.attributes_used == 3 &&
        vs.info.const_rows == 4 && vs.info.user_sgprs == abi::kVsUserSgprs && vs.info.code_dwords == vs.dwords);
  CHECK(check_fragment("colored fragment", colored_fragment).ran);
  const PsRun t = check_fragment("textured fragment", textured_fragment, 0, kPartialQuads);
  CHECK(t.ran && t.info.samplers_used == 1 && t.info.ps_inputs == 1 && t.info.fragment && t.info.user_sgprs == abi::kPsUserSgprs &&
        t.info.ps_input_enable == abi::kPsInputEnablePerspCenter && t.info.input_attribute[0] == 0);
  // the code ends in s_endpgm
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  Code code(alloc);
  ShaderInfo info;
  std::string error;
  CHECK(compile(alloc, "colored vertex", colored_vertex, sh, code, info, &error) && code.word(code.size() - 1) == 0xBFB00000u);
}

// ---- the emulator's own checks -------------------------------------------------------------------------------------------------------------------------------------------

struct NullEnv final : IEnvironment {
  std::map<uint64_t, uint32_t> memory;
  uint32_t stores = 0, exports = 0;
  float p[3] = {1.0f, 2.0f, 4.0f};
  bool load32(uint64_t a, uint32_t* v) override {
    auto it = memory.find(a);
    *v = it == memory.end() ? 0 : it->second;
    return it != memory.end() || a < 0x100000;
  }
  bool store32(uint64_t a, uint32_t v) override { ++stores; memory[a] = v; return true; }
  void param_load(uint32_t, uint32_t, uint32_t, uint32_t quad, float out[3]) override { for (int k = 0; k < 3; ++k) out[k] = p[k] + static_cast<float>(quad); }
  void sample(const SampleRequest&, float result[4]) override { for (int k = 0; k < 4; ++k) result[k] = 0.25f * static_cast<float>(k); }
  void export_data(uint32_t, uint32_t, const uint32_t (&)[kWaveSize][4], uint32_t, bool) override { ++exports; }
};

static Status run_code(const Code& c, Wave& w, IEnvironment& env) { return w.run(c.words(), env, 10000); }

static void test_emulator() {
  TestAllocator alloc;
  // lds_param_load then the two interpolation steps: P0 + i P10 + j P20 per quad, lane 3 of a quad holds no parameter
  {
    Code c(alloc);
    c.sop1(Sop1::s_mov_b32, kCodeM0, sgpr(0));
    c.lds_param_load(4, 0, 0);
    c.vinterp(Vinterp::v_interp_p10_f32, 5, vgpr(4), vgpr(0), vgpr(4));
    c.vinterp(Vinterp::v_interp_p2_f32, 6, vgpr(4), vgpr(1), vgpr(5), Mods(), Code::kNoExp);
    c.sopp(Sopp::s_endpgm);
    NullEnv env;
    Wave w;
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) { w.set_vgpr_f(0, lane, 0.25f * static_cast<float>(lane % 5)); w.set_vgpr_f(1, lane, 0.5f + static_cast<float>(lane % 3)); }
    CHECK(run_code(c, w, env) == Status::Done);
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
      const float q = static_cast<float>(lane / 4);
      const float want = fmaf(4.0f + q, w.vgpr_f(1, lane), fmaf(2.0f + q, w.vgpr_f(0, lane), 1.0f + q));
      CHECK(w.vgpr_f(6, lane) == want);
      const uint32_t k = lane & 3;
      if (k == 3) CHECK(w.vgpr_f(4, lane) != w.vgpr_f(4, lane));
      else CHECK(w.vgpr_f(4, lane) == env.p[k] + q);
    }
  }
  // the interpolation read before the load has landed (wait_exp 7: no wait) stops the wave
  {
    Code c(alloc);
    c.lds_param_load(4, 0, 0);
    c.vinterp(Vinterp::v_interp_p10_f32, 5, vgpr(4), vgpr(0), vgpr(4), Mods(), Code::kNoExp);
    c.sopp(Sopp::s_endpgm);
    NullEnv env;
    Wave w;
    CHECK(run_code(c, w, env) == Status::Hazard);
  }
  // a scalar load read before s_waitcnt lgkmcnt(0), and after it
  for (int waited = 0; waited < 2; ++waited) {
    Code c(alloc);
    c.smem(Smem::s_load_b128, 4, 0, 16);
    if (waited) c.waitcnt(Code::kNoVm, Code::kNoExp, 0);
    c.sop2(Sop2::s_add_u32, 8, sgpr(5), sgpr(6));
    c.sopp(Sopp::s_endpgm);
    NullEnv env;
    env.memory[0x1014] = 40; env.memory[0x1018] = 2;
    Wave w;
    w.sgpr[0] = 0x1000;
    const Status st = run_code(c, w, env);
    CHECK(waited ? (st == Status::Done && w.sgpr[8] == 42) : st == Status::Hazard);
  }
  // a buffer load's result read before vmcnt; an export source overwritten before expcnt
  {
    Code c(alloc);
    c.mubuf(Mubuf::buffer_load_b32, 3, 0, 4, imm_int(0), Code::BufferMode{true, false, false, false, 0});
    c.vop1(Vop1::v_mov_b32, 7, vgpr(3));
    c.sopp(Sopp::s_endpgm);
    NullEnv env;
    Wave w;
    w.sgpr[4] = 0x2000; w.sgpr[5] = 0; w.sgpr[6] = 0x100; w.sgpr[7] = 3u << 28;      // a raw buffer (OOB_SELECT 3)
    CHECK(run_code(c, w, env) == Status::Hazard);
    Code e(alloc);
    e.exp(kExpMrt0, 1, 2, 0, 0, 0, true);
    e.vop1(Vop1::v_mov_b32, 2, imm_int(1));
    e.sopp(Sopp::s_endpgm);
    Wave w2;
    CHECK(run_code(e, w2, env) == Status::Hazard);
  }
  // the swizzled store of the attribute ring: 16-byte elements, 32 records interleaved, the scalar offset added after
  {
    Code c(alloc);
    c.mubuf(Mubuf::buffer_store_b128, 8, 0, 4, sgpr(1), Code::BufferMode{false, true, false, false, 32});
    c.sopp(Sopp::s_endpgm);
    NullEnv env;
    Wave w;
    w.sgpr[1] = 0x600;
    w.sgpr[4] = 0x40000; w.sgpr[5] = abi::attr_ring_word1(3); w.sgpr[6] = 0xFFFFFFFFu; w.sgpr[7] = abi::kAttrRingWord3;
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
      w.vgpr[0][lane] = 32 + lane;
      for (uint32_t k = 0; k < 4; ++k) w.vgpr[8 + k][lane] = lane * 4 + k;
    }
    CHECK(run_code(c, w, env) == Status::Done && env.stores == 128);
    for (uint32_t lane = 0; lane < kWaveSize; ++lane)
      for (uint32_t k = 0; k < 4; ++k) {
        // index 32 + lane: block 1 of 32 records (48 bytes a record), element 2 (offset 32), lane's 16-byte slot
        const uint64_t a = 0x40000 + 0x600 + (1 * 48 + 2 * 16) * 32 + lane * 16 + k * 4;
        CHECK(env.memory.count(a) && env.memory[a] == lane * 4 + k);
      }
  }
  // v_mbcnt_lo, s_bfe_u32, s_wqm_b32, the fused multiply-add's single rounding, v_cndmask with an SGPR select, the cube instructions
  {
    Code c(alloc);
    c.vop3(Vop3::v_mbcnt_lo_u32_b32, 2, imm_int(-1), imm_int(5));
    c.sop2(Sop2::s_bfe_u32, 3, sgpr(0), imm_int(8 << 16 | 8));
    c.sop1(Sop1::s_wqm_b32, 4, sgpr(1));
    c.vop3(Vop3::v_fma_f32, 3, vgpr(10), vgpr(11), vgpr(12));
    c.vop3_of(Vop2::v_cndmask_b32, 4, imm_int(7), imm_int(9), sgpr(1));
    c.vop3(Vop3::v_cubeid_f32, 5, vgpr(13), vgpr(14), vgpr(15));
    c.vop3(Vop3::v_cubema_f32, 6, vgpr(13), vgpr(14), vgpr(15));
    c.sopp(Sopp::s_endpgm);
    NullEnv env;
    Wave w;
    w.sgpr[0] = 0x00A5B6C7; w.sgpr[1] = 0x80000102;
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
      w.set_vgpr_f(10, lane, 1.0f + 0x1p-23f); w.set_vgpr_f(11, lane, 1.0f - 0x1p-23f); w.set_vgpr_f(12, lane, -1.0f);
      w.set_vgpr_f(13, lane, 0.5f); w.set_vgpr_f(14, lane, -3.0f); w.set_vgpr_f(15, lane, 1.0f);
    }
    CHECK(run_code(c, w, env) == Status::Done);
    CHECK(w.sgpr[3] == 0xB6 && w.sgpr[4] == 0xF0000F0F);
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
      CHECK(w.vgpr[2][lane] == lane + 5);
      CHECK(w.vgpr_f(3, lane) == -0x1p-46f);
      CHECK(w.vgpr[4][lane] == ((0x80000102u >> lane & 1) ? 9u : 7u));
      CHECK(w.vgpr_f(5, lane) == 3.0f && w.vgpr_f(6, lane) == -6.0f);
    }
  }
  // encodings and forms it does not emulate stop the wave: MTBUF, s_sendmsg, image_load, an SGPR source in VINTERP, three scalars in a VOP3,
  // a parameter export (graphics 11 has none)
  {
    const uint32_t mtbuf[] = {0xE8000000u, 0x00000000u, 0xBFB00000u};
    const uint32_t sendmsg[] = {0xBFB60003u, 0xBFB00000u};
    NullEnv env;
    Wave w;
    CHECK(w.run(ArrayView<const uint32_t>(mtbuf), env, 100) == Status::BadInstruction);
    w.reset(32);
    CHECK(w.run(ArrayView<const uint32_t>(sendmsg), env, 100) == Status::BadInstruction);
    Code img(alloc);
    img.mimg(Mimg::image_load, 0, 4, 8, 16, 15, Dim::D2);
    img.sopp(Sopp::s_endpgm);
    w.reset(32);
    CHECK(run_code(img, w, env) == Status::BadInstruction);
    const uint32_t vinterp_sgpr[] = {0xCD000005u, 0x00000004u | (256u + 1) << 9 | (256u + 4) << 18, 0xBFB00000u};
    w.reset(32);
    CHECK(w.run(ArrayView<const uint32_t>(vinterp_sgpr), env, 100) == Status::BadInstruction);
    Code three(alloc);
    three.vop3(Vop3::v_fma_f32, 1, sgpr(2), sgpr(3), sgpr(4));
    three.sopp(Sopp::s_endpgm);
    w.reset(32);
    CHECK(run_code(three, w, env) == Status::BadInstruction);
    Code param(alloc);
    param.exp(32, 15, 0, 1, 2, 3, true);
    param.sopp(Sopp::s_endpgm);
    w.reset(32);
    CHECK(run_code(param, w, env) == Status::BadInstruction);
  }
}

// Code cut short at every length stops with BadInstruction (or a branch out of what is left), reading nothing past its end; damaged code stops
// one way or another within the step limit.
static void test_damaged_code() {
  TestAllocator alloc;
  const char* texts[] = {
      VS("0: MAD TEMP[0], IN[0], CONST[1], IMM[1].xxxx\n1: SLT TEMP[1], IN[0].xxxx, IN[1].xxxx\n2: IF TEMP[1].xxxx\n3: MUL TEMP[0], TEMP[0], IN[2]\n4: ENDIF\n5: MOV OUT[0], TEMP[0]\n6: MOV OUT[1], IN[3]\n"),
      FS("0: ADD TEMP[0], IN[0], CONST[0]\n1: KILL_IF TEMP[0]\n2: TEX TEMP[1], IN[1], SAMP[0], 2D\n3: SLT TEMP[2], IN[0].xxxx, CONST[1].xxxx\n4: IF TEMP[2].xxxx\n5: TXB TEMP[1], IN[0], SAMP[1], 2D\n6: ENDIF\n7: MUL OUT[0], TEMP[1], TEMP[0]\n"),
  };
  for (const char* text : texts) {
    gcn::TgsiShader sh(alloc);
    Code code(alloc);
    ShaderInfo info;
    std::string error;
    if (!compile(alloc, "damaged code", text, sh, code, info, &error)) { printf("FAILED damaged code: %s\n", error.c_str()); ++g_failed; continue; }
    for (uint32_t length = 0; length < code.size(); ++length) {
      std::vector<uint32_t> cut(code.words().data(), code.words().data() + length);     // (exactly the length: the sanitizer sees any read past it)
      Env env;
      Data data;
      fill_memory(env, data, 1);
      Wave w;
      if (sh.fragment) {
        w.sgpr[abi::kPsConstSgpr] = static_cast<uint32_t>(kConstAddr);
        w.sgpr[abi::kPsTableSgpr] = static_cast<uint32_t>(kTableAddr);
        w.sgpr[abi::kPsPrimMaskSgpr] = kPrimMask;
        env.param_slots = info.ps_inputs;
      } else {
        w.sgpr[abi::kVsConstSgpr] = static_cast<uint32_t>(kConstAddr);
        w.sgpr[abi::kVsTableSgpr] = static_cast<uint32_t>(kTableAddr);
        w.sgpr[3] = 20 | 10 << 8;
        w.sgpr[abi::kVsAttrRingSgpr] = static_cast<uint32_t>(kRingAddr); w.sgpr[abi::kVsAttrRingSgpr + 1] = static_cast<uint32_t>(kRingAddr >> 32);
      }
      const Status st = w.run(ArrayView<const uint32_t>(cut.data(), cut.size()), env, 100000);
      if (st != Status::BadInstruction && st != Status::BadBranch) {
        printf("FAILED damaged code: cut to %u of %u dwords: '%s'\n", length, code.size(), status_name(st));
        ++g_failed;
        break;
      }
    }
    Rng rng;
    for (uint32_t round = 0; round < 3000; ++round) {
      std::vector<uint32_t> damaged(code.words().data(), code.words().data() + code.size());
      const uint32_t flips = 1 + round % 4;
      for (uint32_t f = 0; f < flips; ++f) damaged[rng.next() % damaged.size()] ^= 1u << (rng.next() % 32);
      Env env;
      Data data;
      fill_memory(env, data, 1);
      Wave w;
      const Status st = w.run(ArrayView<const uint32_t>(damaged.data(), damaged.size()), env, 20000);
      CHECK(st != Status::Running);
    }
  }
}

int main() {
  test_emulator();
  test_arithmetic();
  test_integers();
  test_ngg();
  test_fragment();
  test_textures();
  test_derivatives();
  test_colours();
  test_refusals();
  test_builtin_shaders();
  test_damaged_code();
  if (g_notes) printf("Rdna3CompilerTest: %d known gap(s) noted\n", g_notes);
  printf(g_failed ? "Rdna3CompilerTest: %d FAILED\n" : "Rdna3CompilerTest: all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
