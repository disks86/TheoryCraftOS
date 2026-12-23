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

// Host test of the ir3 TGSI compiler (AdrenoIr3Compiler). Each program is parsed, compiled for chips of every generation, and the code
// is run on a small single-fiber ir3 interpreter written for this test from docs/Hardware/Qualcomm/Ir3ShaderIsa.md 11.2 (decoding the
// words through the unit's decoder; separate half registers on A3xx-A5xx, merged from A6xx; 32-bit booleans on A3xx/A4xx, 16-bit
// later). The outputs, read from the registers the metadata names, are compared with the shared TGSI interpreter (tests/TgsiMachine.hpp)
// over several random inputs. Then the metadata and object layout, the refusals, out of memory at every allocation, and a golden
// disassembly of a small program worked out by hand.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Disasm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "TgsiMachine.hpp"

using namespace hardware::adreno_ir3;
using hardware::gpu::ShaderBackendStage;
using hardware::gpu::ShaderBinary;
using hardware::gpu::ShaderError;
using hardware::gpu::ShaderLink;
using hardware::gpu::ShaderOptions;
using hardware::gpu::ShaderSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const int64_t va = static_cast<int64_t>(a), vb = static_cast<int64_t>(b); if (va != vb) { printf("FAILED line %d: %s = %lld, expected %lld\n", __LINE__, #a, (long long)va, (long long)vb); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t fail_after = -1;
  void* allocate(uint64_t size) override {
    if (size == 0 || fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(64, (size + 63) / 64 * 64);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

TestAllocator g_alloc;

float as_float(uint32_t b) { return __builtin_bit_cast(float, b); }
uint32_t as_bits(float f) { return __builtin_bit_cast(uint32_t, f); }

// The test textures: unit u at (s, t, r) gives (2s, t + u, r, 1); a 2D lookup has r = 0.25.
struct FakeTextures final : graphics::ITextureSet {
  graphics::Vec4 sample(uint32_t unit, float u, float v) const override { return {u * 2, v + static_cast<float>(unit), 0.25f, 1.0f}; }
  graphics::Vec4 sample_volume(uint32_t unit, float u, float v, float w) const override { return {u * 2, v + static_cast<float>(unit), w, 1.0f}; }
};

// --- the ir3 interpreter ------------------------------------------------------------------------------------------------------------------

struct Machine {
  explicit Machine(const ChipInfo& c) : chip(c), merged(c.has(kFeatureMergedRegisters)) {}
  const ChipInfo& chip;
  bool merged;
  uint32_t full[256] = {};
  uint16_t half[256] = {};
  bool p0[4] = {};
  uint32_t consts[2048] = {};
  uint32_t varyings[256] = {};
  bool killed = false;
  const char* error = nullptr;
  uint32_t steps = 0;

  uint32_t get(uint8_t id, bool h) const {
    if (id >= kRegP0 && id <= 0xfb) return p0[id - kRegP0];
    if (!h) return full[id];
    if (!merged) return half[id];
    const uint8_t f = merged_full_regid(id);
    return merged_is_high_half(id) ? full[f] >> 16 : full[f] & 0xffff;
  }
  void set(uint8_t id, bool h, uint32_t v) {
    if (id >= kRegP0 && id <= 0xfb) {
      p0[id - kRegP0] = v != 0;
      return;
    }
    if (!h) {
      full[id] = v;
    } else if (!merged) {
      half[id] = static_cast<uint16_t>(v);
    } else {
      const uint8_t f = merged_full_regid(id);
      full[f] = merged_is_high_half(id) ? (full[f] & 0xffff) | (v & 0xffff) << 16 : (full[f] & 0xffff0000u) | (v & 0xffff);
    }
  }
  int64_t field(Encoding e, uint64_t w, Field f) const {
    int64_t v = 0;
    return read_field(e, w, f, &v) ? v : 0;
  }
  // A source value: registers, constants, immediates and float-table entries (no relative forms in compiled code).
  uint32_t value(const Source& s, bool h) {
    switch (s.kind) {
      case SrcKind::Gpr: return get(static_cast<uint8_t>(s.reg), h);
      case SrcKind::Const: return consts[s.reg];
      case SrcKind::Immediate: return static_cast<uint32_t>(s.value);
      case SrcKind::FloatLookup: return flut_f32_bits(static_cast<uint32_t>(s.value));
      default: error = "relative source"; return 0;
    }
  }
  static float fmod_float(uint32_t bits, uint8_t absneg) {
    float f = as_float(bits);
    if (absneg & kAbsnegAbs) f = fabsf(f);
    if (absneg & kAbsnegNeg) f = -f;
    return f;
  }
  static uint32_t imod(uint32_t bits, uint8_t absneg) {
    int32_t v = static_cast<int32_t>(bits);
    if ((absneg & kAbsnegAbs) && v < 0) v = static_cast<int32_t>(0u - bits);
    if (absneg & kAbsnegNeg) v = static_cast<int32_t>(0u - static_cast<uint32_t>(v));
    return static_cast<uint32_t>(v);
  }
  static float sat(float f) { return f < 0 ? 0.0f : f > 1 ? 1.0f : f; }
  static bool cmp(uint8_t cond, int c) {   // c: -1, 0, 1, or 2 for unordered
    if (c == 2) return cond == kCondNe;
    switch (cond) {
      case kCondLt: return c < 0;
      case kCondLe: return c <= 0;
      case kCondGt: return c > 0;
      case kCondGe: return c >= 0;
      case kCondEq: return c == 0;
      default: return c != 0;
    }
  }

  bool step(const uint64_t* code, uint32_t n, uint32_t* pc, bool* ended) {
    const uint64_t w = code[*pc];
    const DecodeResult d = decode(w, chip.gen());
    if (d.status != DecodeStatus::Ok) {
      error = "an undecodable word";
      return false;
    }
    const Encoding e = d.encoding;
    const uint8_t cat = category_of(w);
    uint32_t next = *pc + 1;
    if (cat == 0) {
      const bool cond = p0[field(e, w, Field::Comp1) & 3] != (field(e, w, Field::Inv1) != 0);
      switch (e) {
        case Encoding::Nop: break;
        case Encoding::End: *ended = true; return true;
        case Encoding::Br: if (cond) next = static_cast<uint32_t>(*pc + field(e, w, Field::Immed)); break;
        case Encoding::Jump: next = static_cast<uint32_t>(*pc + field(e, w, Field::Immed)); break;
        case Encoding::Kill: if (cond) killed = true; break;
        default: error = "an unexpected cat0 instruction"; return false;
      }
    } else if (cat == 1) {
      Source s;
      if (!cat1_source(e, w, &s)) {
        error = "a cat1 source";
        return false;
      }
      const uint8_t st = static_cast<uint8_t>(field(e, w, Field::SrcType)), dt = static_cast<uint8_t>(field(e, w, Field::DstType));
      uint32_t v = value(s, type_is_half(st) && s.kind == SrcKind::Gpr);
      if (s.kind == SrcKind::Immediate && !type_is_half(st)) v = static_cast<uint32_t>(s.value);
      uint32_t r = v;
      const bool src_float = st == kTypeF32, dst_float = dt == kTypeF32;
      if (src_float && !dst_float) {
        const float f = as_float(v);
        r = dt == kTypeS32 ? static_cast<uint32_t>(static_cast<int32_t>(f)) : (f <= 0 ? 0u : static_cast<uint32_t>(f));
      } else if (!src_float && dst_float) {
        if (st == kTypeS32) r = as_bits(static_cast<float>(static_cast<int32_t>(v)));
        else if (st == kTypeU16) r = as_bits(static_cast<float>(v & 0xffff));
        else r = as_bits(static_cast<float>(v));
      } else if (st == kTypeU16 && dt == kTypeU32) {
        r = v & 0xffff;
      } else if (st != dt && !(st == kTypeU32 && dt == kTypeU32)) {
        error = "an unexpected conversion";
        return false;
      }
      set(static_cast<uint8_t>(field(e, w, Field::Dst)), type_is_half(dt), r);
    } else if (cat == 2) {
      const bool full_src = field(e, w, Field::Full) != 0;
      const uint8_t dst = static_cast<uint8_t>(field(e, w, Field::Dst));
      const bool dst_half = !(dst >= kRegP0 && dst <= 0xfb) && (field(e, w, Field::Full) == field(e, w, Field::DstConv));
      Source a, b;
      if (!decode_multisrc(static_cast<uint16_t>(field(e, w, Field::Src1)), &a)) {
        error = "a cat2 source";
        return false;
      }
      const bool two = cat2_has_src2(e);
      if (two && !decode_multisrc(static_cast<uint16_t>(field(e, w, Field::Src2)), &b)) {
        error = "a cat2 source";
        return false;
      }
      if (!full_src && e != Encoding::BaryF && e != Encoding::FlatB) {
        error = "half cat2 sources";
        return false;
      }
      const uint32_t va = value(a, false), vb = two ? value(b, false) : 0;
      const bool s = field(e, w, Field::Sat) != 0;
      const uint8_t cond = static_cast<uint8_t>(field(e, w, Field::Cond));
      const float fa = fmod_float(va, a.absneg), fb = fmod_float(vb, b.absneg);
      auto fres = [&](float f) { return as_bits(s ? sat(f) : f); };
      uint32_t r = 0;
      switch (e) {
        case Encoding::BaryF:
        case Encoding::FlatB:
          if (b.kind != SrcKind::Gpr || b.reg != 0) {
            error = "a varying fetch without r0.x";
            return false;
          }
          r = varyings[va & 0xff];
          break;
        case Encoding::AddF: r = fres(fa + fb); break;
        case Encoding::MulF: r = fres(fa * fb); break;
        case Encoding::MinF: r = fres(fminf(fa, fb)); break;
        case Encoding::MaxF: r = fres(fmaxf(fa, fb)); break;
        case Encoding::SignF: r = fres(fa > 0 ? 1.0f : fa < 0 ? -1.0f : 0.0f); break;
        case Encoding::AbsnegF: r = fres(fa); break;
        case Encoding::FloorF: r = fres(floorf(fa)); break;
        case Encoding::CeilF: r = fres(ceilf(fa)); break;
        case Encoding::RndneF: r = fres(nearbyintf(fa)); break;
        case Encoding::TruncF: r = fres(truncf(fa)); break;
        case Encoding::CmpsF: r = cmp(cond, fa != fa || fb != fb ? 2 : fa < fb ? -1 : fa > fb ? 1 : 0); break;
        case Encoding::CmpsU: {
          const uint32_t x = imod(va, a.absneg), y = imod(vb, b.absneg);
          r = cmp(cond, x < y ? -1 : x > y ? 1 : 0);
          break;
        }
        case Encoding::CmpsS: {
          const int32_t x = static_cast<int32_t>(imod(va, a.absneg)), y = static_cast<int32_t>(imod(vb, b.absneg));
          r = cmp(cond, x < y ? -1 : x > y ? 1 : 0);
          break;
        }
        case Encoding::AddU: r = imod(va, a.absneg) + imod(vb, b.absneg); break;
        case Encoding::AbsnegS: r = imod(va, a.absneg); break;
        case Encoding::MinU: { const uint32_t x = imod(va, a.absneg), y = imod(vb, b.absneg); r = x < y ? x : y; break; }
        case Encoding::MaxU: { const uint32_t x = imod(va, a.absneg), y = imod(vb, b.absneg); r = x > y ? x : y; break; }
        case Encoding::MinS: { const int32_t x = static_cast<int32_t>(imod(va, a.absneg)), y = static_cast<int32_t>(imod(vb, b.absneg)); r = static_cast<uint32_t>(x < y ? x : y); break; }
        case Encoding::MaxS: { const int32_t x = static_cast<int32_t>(imod(va, a.absneg)), y = static_cast<int32_t>(imod(vb, b.absneg)); r = static_cast<uint32_t>(x > y ? x : y); break; }
        case Encoding::AndB: r = (a.absneg & 1 ? ~va : va) & (b.absneg & 1 ? ~vb : vb); break;
        case Encoding::OrB: r = (a.absneg & 1 ? ~va : va) | (b.absneg & 1 ? ~vb : vb); break;
        case Encoding::XorB: r = (a.absneg & 1 ? ~va : va) ^ (b.absneg & 1 ? ~vb : vb); break;
        case Encoding::NotB: r = ~(a.absneg & 1 ? ~va : va); break;
        case Encoding::ShlB: r = va << (vb & 31); break;
        case Encoding::ShrB: r = va >> (vb & 31); break;
        case Encoding::AshrB: r = static_cast<uint32_t>(static_cast<int32_t>(va) >> (vb & 31)); break;
        case Encoding::MullU: r = (va & 0xffff) * (vb & 0xffff); break;
        default: error = "an unexpected cat2 instruction"; return false;
      }
      set(dst, dst_half, r);
    } else if (cat == 3) {
      Source a, c;
      if (!decode_cat3_src(chip.gen(), static_cast<uint16_t>(field(e, w, Field::Src1)), &a) ||
          !decode_cat3_src(chip.gen(), static_cast<uint16_t>(field(e, w, Field::Src3)), &c)) {
        error = "a cat3 source";
        return false;
      }
      const uint32_t va = value(a, false), vb = full[static_cast<uint8_t>(field(e, w, Field::Src2))], vc = value(c, false);
      const bool n1 = field(e, w, Field::Src1Mod) != 0, n2 = field(e, w, Field::Src2Mod) != 0, n3 = field(e, w, Field::Src3Mod) != 0;
      uint32_t r = 0;
      switch (e) {
        case Encoding::MadF32: {
          const float x = n1 ? -as_float(va) : as_float(va), y = n2 ? -as_float(vb) : as_float(vb), z = n3 ? -as_float(vc) : as_float(vc);
          const float f = x * y + z;
          r = as_bits(field(e, w, Field::Sat) ? sat(f) : f);
          break;
        }
        case Encoding::SelB32: r = vb != 0 ? va : vc; break;
        case Encoding::MadshM16: r = (((va & 0xffff) * (vb >> 16)) << 16) + vc; break;
        default: error = "an unexpected cat3 instruction"; return false;
      }
      if (n1 || n2 || n3) {
        if (e != Encoding::MadF32) {
          error = "negate bits on an integer cat3";
          return false;
        }
      }
      full[static_cast<uint8_t>(field(e, w, Field::Dst))] = r;
    } else if (cat == 4) {
      Source a;
      if (!decode_multisrc(static_cast<uint16_t>(field(e, w, Field::Src)), &a) && !decode_multisrc(static_cast<uint16_t>(field(e, w, Field::Src1)), &a)) {
        error = "a cat4 source";
        return false;
      }
      const float x = fmod_float(value(a, false), a.absneg);
      float f = 0;
      switch (e) {
        case Encoding::Rcp: f = 1.0f / x; break;
        case Encoding::Rsq: f = 1.0f / sqrtf(x); break;
        case Encoding::Sqrt: f = sqrtf(x); break;
        case Encoding::Exp2: f = exp2f(x); break;
        case Encoding::Log2: f = log2f(x); break;
        case Encoding::Sin: f = sinf(x); break;
        case Encoding::Cos: f = cosf(x); break;
        default: error = "an unexpected cat4 instruction"; return false;
      }
      if (field(e, w, Field::Sat)) f = sat(f);
      full[static_cast<uint8_t>(field(e, w, Field::Dst))] = as_bits(f);
    } else if (cat == 5) {
      const uint8_t c = static_cast<uint8_t>(field(e, w, Field::Src1));
      const uint32_t unit = static_cast<uint32_t>(field(e, w, Field::Samp));
      if (field(e, w, Field::Tex) != unit) {
        error = "sampler and texture differ";
        return false;
      }
      const bool is_3d = field(e, w, Field::Dim3D) != 0;
      const float u = as_float(full[c]), v = as_float(full[c + 1]);
      const float texel[4] = {u * 2, v + static_cast<float>(unit), is_3d ? as_float(full[c + 2]) : 0.25f, 1.0f};
      last_t = v;
      const uint8_t dst = static_cast<uint8_t>(field(e, w, Field::Dst));
      const uint32_t mask = static_cast<uint32_t>(field(e, w, Field::Wrmask));
      for (uint32_t k = 0; k < 4; ++k)
        if (mask >> k & 1) full[dst + k] = as_bits(texel[k]);
    } else {
      error = "an unexpected category";
      return false;
    }
    if (next >= n) {
      error = "ran off the end";
      return false;
    }
    *pc = next;
    return true;
  }

  bool run(const uint64_t* code, uint32_t n) {
    uint32_t pc = 0;
    bool ended = false;
    while (!ended) {
      if (++steps > 100000) {
        error = "did not end";
        return false;
      }
      if (!step(code, n, &pc, &ended)) return false;
    }
    return true;
  }
  float last_t = 0;
};

// --- running a program both ways ---------------------------------------------------------------------------------------------------------

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : bin(a) {}
  ShaderBinary bin;
  ShaderError error = ShaderError::None;
  std::vector<uint64_t> words;
};

ChipInfo gpu(uint32_t id) { return identify_gpu_id(id).value(); }
ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

bool compile(const ChipInfo& c, const char* text, Compiled& out, const ShaderOptions& options = ShaderOptions()) {
  AdrenoIr3ShaderBackend backend(g_alloc, c);
  ShaderSource src;
  src.stage = strncmp(text, "FRAG", 4) == 0 ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  src.text = StringView(text);
  out.error = backend.compile(src, options, out.bin);
  if (out.error != ShaderError::None) return false;
  const ConstByteView code = out.bin.code.view();
  out.words.clear();
  for (uint64_t i = 0; i + 8 <= code.size(); i += 8) {
    uint64_t w = 0;
    for (uint32_t k = 0; k < 8; ++k) w |= static_cast<uint64_t>(code[i + k]) << (8 * k);
    out.words.push_back(w);
  }
  return true;
}

void dump(const ChipInfo& c, const Compiled& p) {
  char text[200];
  uint32_t length = 0;
  for (uint32_t i = 0; i < p.bin.metadata.target[kTargetInstructions]; ++i) {
    (void)disassemble(c.gen(), p.words[i], ArrayView<char>(text, sizeof(text)), &length);
    printf("    %3u: %s\n", i, text);
  }
}

bool close(float got, float want) {
  if (as_bits(got) == as_bits(want)) return true;
  if (got != got || want != want) return false;
  const float scale = fmaxf(1.0f, fmaxf(fabsf(got), fabsf(want)));
  return fabsf(got - want) <= 2e-5f * scale;
}

uint32_t g_seed = 99;
float random_float() {
  g_seed = g_seed * 1103515245u + 12345u;
  return static_cast<float>(static_cast<int32_t>((g_seed >> 8) % 4001) - 2000) / 500.0f;   // -4 .. 4 in steps of 1/500
}

// Compiles `text` for `c` and runs it on `rounds` random inputs against the TGSI interpreter. Returns false (and reports) on a mismatch.
// `reference`, when given, is the program the interpreter runs instead (for opcodes it lacks: an equivalent formulation).
bool check_program(const ChipInfo& c, const char* name, const char* text, uint32_t rounds = 4, const char* reference = nullptr) {
  Compiled p(g_alloc);
  if (!compile(c, text, p)) {
    printf("FAILED %s on %s: %s (%s, line %u)\n", name, c.name, shader_error_name(p.error), p.bin.message, p.bin.line);
    ++g_failed;
    return false;
  }
  const hardware::gpu::ShaderMetadata& md = p.bin.metadata;
  const bool fragment = md.stage == ShaderBackendStage::Fragment;
  // Every word decodes; the code is instrlen units of the generation.
  // The object holds the instructions and nop padding; instrlen covers the instructions.
  CHECK(p.words.size() * 8 == md.code_bytes);
  CHECK(md.target[kTargetInstructions] <= md.target[kTargetInstrlen] * c.instruction_align);
  CHECK(md.target[kTargetInstructions] + c.instruction_align > md.target[kTargetInstrlen] * c.instruction_align);
  for (uint64_t w : p.words) CHECK(decode(w, c.gen()).status == DecodeStatus::Ok);
  for (size_t i = md.target[kTargetInstructions]; i < p.words.size(); ++i) CHECK(p.words[i] == 0);
  static FakeTextures textures;
  bool ok = true;
  for (uint32_t round = 0; round < rounds && ok; ++round) {
    auto machine = std::make_unique<tgsi_test::TgsiMachine>();
    tgsi_test::TgsiMachine& m = *machine;
    m.textures = &textures;
    Machine x(c);
    for (uint32_t i = 0; i < 64; ++i)
      for (uint32_t k = 0; k < 4; ++k) {
        m.cst[i][k] = random_float();
        x.consts[i * 4 + k] = as_bits(m.cst[i][k]);
      }
    for (uint32_t i = 0; i < md.input_count; ++i) {
      const uint8_t mask = target_input_mask(md.target, i);
      for (uint32_t k = 0; k < 4; ++k) {
        m.in[i][k] = random_float();
        if (!(mask >> k & 1)) continue;
        const ShaderLink& l = md.inputs[i];
        if (fragment) x.varyings[l.location + k] = as_bits(m.in[i][k]);
        else x.full[l.location + k] = as_bits(m.in[i][k]);
      }
    }
    const bool ran = m.run(reference ? reference : text);
    if (!ran) {
      printf("FAILED %s: the TGSI interpreter did not run it\n", name);
      ++g_failed;
      return false;
    }
    if (!x.run(p.words.data(), static_cast<uint32_t>(p.words.size()))) {
      printf("FAILED %s on %s: the ir3 interpreter stopped: %s\n", name, c.name, x.error);
      dump(c, p);
      ++g_failed;
      return false;
    }
    if (x.killed != m.killed) {
      printf("FAILED %s on %s round %u: killed %d, the interpreter %d\n", name, c.name, round, x.killed, m.killed);
      ok = false;
    }
    if (m.killed) continue;
    for (uint32_t o = 0; o < md.output_count; ++o) {
      const uint8_t mask = target_output_mask(md.target, o);
      const ShaderLink& l = md.outputs[o];
      const uint32_t first = fragment && l.semantic == gcn::TgsiSemantic::Position ? 2 : 0;
      for (uint32_t k = first; k < 4; ++k) {
        if (!(mask >> k & 1)) continue;
        const float got = as_float(x.full[l.location + k - first]);
        if (!close(got, m.out[o][k])) {
          printf("FAILED %s on %s round %u: OUT[%u].%c = %.9g (0x%08x), the interpreter %.9g (0x%08x)\n", name, c.name, round, o, "xyzw"[k], got,
                 as_bits(got), m.out[o][k], as_bits(m.out[o][k]));
          ok = false;
        }
      }
    }
  }
  if (!ok) {
    dump(c, p);
    ++g_failed;
  }
  return ok;
}

#define VS(body) "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\nIMM[2] UINT32 {3, 2, 16777215, 0}\n" body "  99: END\n"
#define FS(body) "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 3D, FLOAT\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\n" body "  99: END\n"

struct Program {
  const char* name;
  const char* text;
};

const Program kPrograms[] = {
    {"move and swizzle", VS("0: MOV OUT[0], IN[0].wzyx\n1: MOV OUT[1], IN[1].xxyy\n")},
    {"arithmetic", VS("0: ADD TEMP[0], IN[0], IN[1]\n1: SUB TEMP[1], IN[0], IN[2]\n2: MUL TEMP[2], TEMP[0], TEMP[1]\n3: MAD OUT[0], TEMP[2], IN[3], -IN[0]\n4: DIV OUT[1], IN[1], IN[2]\n")},
    {"modifiers", VS("0: ADD TEMP[0], -IN[0], |IN[1]|\n1: MUL TEMP[1], -|IN[2]|, IN[3].wzyx\n2: MAD OUT[0], |TEMP[0]|, -TEMP[1], |IN[3]|\n3: ABS TEMP[2], IN[0]\n4: MOV TEMP[3], -|IN[1]|\n5: ADD OUT[1], TEMP[2], TEMP[3]\n")},
    {"rounding", VS("0: FRC TEMP[0], IN[0]\n1: FLR TEMP[1], IN[1]\n2: CEIL TEMP[2], IN[2]\n3: TRUNC TEMP[3], IN[3]\n4: ADD TEMP[0], TEMP[0], TEMP[1]\n5: ADD OUT[0], TEMP[0], TEMP[2]\n6: ROUND TEMP[4], IN[0]\n7: SSG TEMP[5], IN[1]\n8: ADD TEMP[4], TEMP[4], TEMP[5]\n9: ADD OUT[1], TEMP[4], TEMP[3]\n")},
    {"min max lrp", VS("0: MAX TEMP[0], IN[0], IN[1]\n1: MIN TEMP[1], IN[2], IN[3]\n2: LRP OUT[0], IN[0], TEMP[0], TEMP[1]\n3: MOV OUT[1], TEMP[1]\n")},
    {"scalar functions", VS("0: RCP TEMP[0].x, IN[0].xxxx\n1: RSQ TEMP[0].y, IN[0].yyyy\n2: EX2 TEMP[0].z, IN[0].zzzz\n3: LG2 TEMP[0].w, |IN[0].wwww|\n4: MOV OUT[0], TEMP[0]\n5: SIN TEMP[1].x, IN[1].xxxx\n6: COS TEMP[1].y, IN[1].yyyy\n7: SQRT TEMP[1].z, |IN[1].zzzz|\n8: POW TEMP[1].w, |IN[1].wwww|, IN[2].xxxx\n9: MOV OUT[1], TEMP[1]\n")},
    {"dot products and cross", VS("0: DP2 TEMP[0].x, IN[0], IN[1]\n1: DP3 TEMP[0].y, IN[0], IN[1]\n2: DP4 TEMP[0].zw, IN[0], IN[1]\n3: MOV OUT[0], TEMP[0]\n4: XPD OUT[1], IN[2], IN[3]\n")},
    {"comparisons", VS("0: SEQ TEMP[0], IN[0], IN[0].xxxx\n1: SNE TEMP[1], IN[0], IN[1]\n2: SGE TEMP[2], IN[0], IN[1]\n3: SLT TEMP[3], IN[0], IN[1]\n4: SLT TEMP[4], IN[1], IN[0]\n5: SGE TEMP[5], IN[1], IN[0]\n6: MAD TEMP[6], TEMP[0], IMM[0].xxxx, TEMP[1]\n7: MAD TEMP[6], TEMP[2], IMM[0].yyyy, TEMP[6]\n8: MAD TEMP[6], TEMP[3], IMM[1].xxxx, TEMP[6]\n9: ADD OUT[0], TEMP[6], TEMP[4]\n10: MOV OUT[1], TEMP[5]\n")},
    {"select", VS("0: CMP OUT[0], IN[0], IN[1], -IN[2]\n1: SUB TEMP[0], IN[1], IN[2]\n2: CMP OUT[1], TEMP[0], CONST[0], IMM[1].wwww\n")},
    {"saturate", VS("0: ADD_SAT TEMP[0], IN[0], IN[1]\n1: MUL_SAT TEMP[1], IN[2], IMM[0].yyyy\n2: MAD_SAT OUT[0], IN[0], IN[1], IN[2]\n3: RCP_SAT TEMP[2].x, IN[3].xxxx\n4: MOV_SAT TEMP[2].yzw, IN[3]\n5: ADD TEMP[3], TEMP[0], TEMP[1]\n6: ADD OUT[1], TEMP[3], TEMP[2]\n")},
    {"constants and literals", VS("0: ADD TEMP[0], CONST[0], CONST[1]\n1: MAD TEMP[1], CONST[2], CONST[3], CONST[4]\n2: MUL TEMP[2], CONST[2], IN[0]\n3: ADD TEMP[3], IN[1], IMM[1].yyyy\n4: MAD TEMP[4], CONST[5], IMM[1].xxxx, IMM[1].wwww\n5: ADD OUT[0], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[2], TEMP[3]\n7: ADD TEMP[5], TEMP[5], -IMM[0].zzzz\n8: ADD OUT[1], TEMP[5], TEMP[4]\n")},
    {"destination also a source", VS("0: MOV TEMP[0], IN[0]\n1: ADD TEMP[0], TEMP[0].yzwx, TEMP[0]\n2: MUL TEMP[0].xy, TEMP[0].yxzw, IN[1]\n3: MOV OUT[0], TEMP[0]\n4: MOV OUT[1], IN[1]\n")},
    {"conversions and integer arithmetic", VS("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[1], TEMP[0]\n2: MUL TEMP[2], IN[1], IMM[1].zzzz\n3: F2I TEMP[2], TEMP[2]\n4: UADD TEMP[3], TEMP[1], TEMP[2]\n5: UMUL TEMP[4], TEMP[1], TEMP[2]\n6: UMAD TEMP[5], TEMP[1], TEMP[2], TEMP[3]\n7: UMUL TEMP[6], TEMP[5], TEMP[5]\n8: I2F TEMP[3], TEMP[3]\n9: I2F TEMP[4], TEMP[4]\n10: I2F TEMP[5], TEMP[5]\n11: U2F TEMP[6], TEMP[6]\n12: ADD TEMP[3], TEMP[3], TEMP[4]\n13: ADD OUT[0], TEMP[3], TEMP[5]\n14: MOV OUT[1], TEMP[6]\n")},
    {"unsigned conversions, minimum and maximum", VS("0: ABS TEMP[0], IN[0]\n1: MUL TEMP[0], TEMP[0], IMM[1].zzzz\n2: F2U TEMP[1], TEMP[0]\n3: MUL TEMP[2], IN[1], IMM[1].zzzz\n4: F2I TEMP[2], TEMP[2]\n5: UMAX TEMP[3], TEMP[1], TEMP[2]\n6: UMIN TEMP[4], TEMP[1], TEMP[2]\n7: IMAX TEMP[5], TEMP[1], TEMP[2]\n8: IMIN TEMP[6], TEMP[1], TEMP[2]\n9: U2F TEMP[3], TEMP[3]\n10: U2F TEMP[4], TEMP[4]\n11: I2F TEMP[5], TEMP[5]\n12: I2F TEMP[6], TEMP[6]\n13: ADD TEMP[3], TEMP[3], TEMP[4]\n14: ADD OUT[0], TEMP[3], TEMP[5]\n15: INEG TEMP[7], TEMP[2]\n16: I2F TEMP[7], TEMP[7]\n17: ADD OUT[1], TEMP[6], TEMP[7]\n")},
    {"bitwise operations and shifts", VS("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: MUL TEMP[1], IN[1], IMM[1].zzzz\n3: F2I TEMP[1], TEMP[1]\n4: OR TEMP[2], TEMP[0], TEMP[1]\n5: XOR TEMP[3], TEMP[0], TEMP[1]\n6: NOT TEMP[4], TEMP[0]\n7: SHL TEMP[5], TEMP[0], IMM[2].xxxx\n8: USHR TEMP[6], TEMP[1], IMM[2].yyyy\n9: ISHR TEMP[7], TEMP[1], TEMP[0]\n10: AND TEMP[5], TEMP[5], IMM[2].zzzz\n11: I2F TEMP[2], TEMP[2]\n12: I2F TEMP[3], TEMP[3]\n13: I2F TEMP[4], TEMP[4]\n14: I2F TEMP[5], TEMP[5]\n15: U2F TEMP[6], TEMP[6]\n16: I2F TEMP[7], TEMP[7]\n17: ADD TEMP[2], TEMP[2], TEMP[3]\n18: ADD TEMP[2], TEMP[2], TEMP[4]\n19: ADD OUT[0], TEMP[2], TEMP[5]\n20: ADD OUT[1], TEMP[6], TEMP[7]\n")},
    {"masks and integer comparisons", VS("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: MUL TEMP[1], IN[1], IMM[1].zzzz\n3: F2I TEMP[1], TEMP[1]\n4: USEQ TEMP[2], TEMP[0], TEMP[0]\n5: USNE TEMP[3], TEMP[0], TEMP[1]\n6: USLT TEMP[4], TEMP[0], TEMP[1]\n7: USGE TEMP[5], TEMP[0], TEMP[1]\n8: ISLT TEMP[6], TEMP[0], TEMP[1]\n9: ISGE TEMP[7], TEMP[0], TEMP[1]\n10: AND TEMP[2], TEMP[2], IMM[1].xxxx\n11: AND TEMP[3], TEMP[3], IMM[1].yyyy\n12: AND TEMP[4], TEMP[4], IMM[1].wwww\n13: AND TEMP[5], TEMP[5], IMM[0].yyyy\n14: FSLT TEMP[6], IN[2], IN[3]\n15: FSGE TEMP[7], IN[2], IN[3]\n16: AND TEMP[6], TEMP[6], IN[2]\n17: AND TEMP[7], TEMP[7], IN[3]\n18: ADD TEMP[2], TEMP[2], TEMP[3]\n19: ADD TEMP[2], TEMP[2], TEMP[4]\n20: ADD OUT[0], TEMP[2], TEMP[5]\n21: ADD OUT[1], TEMP[6], TEMP[7]\n")},
    {"select on a mask", VS("0: FSEQ TEMP[0], IN[0], IN[0].yxzw\n1: FSNE TEMP[1], IN[0], IN[1]\n2: UCMP OUT[0], TEMP[1], IN[2], IN[3]\n3: UCMP OUT[1], TEMP[0], IN[0], IN[1]\n")},
    {"if on a mask", VS("0: FSLT TEMP[0], IN[0], IN[1]\n1: MOV TEMP[1], IN[2]\n2: UIF TEMP[0].xxxx\n3: ADD TEMP[1], IN[2], IN[3]\n4: ELSE\n5: FSGE TEMP[2], IN[2], IN[3]\n6: UIF TEMP[2].yyyy\n7: MUL TEMP[1], IN[2], IN[3]\n8: ENDIF\n9: ENDIF\n10: MOV OUT[0], TEMP[1]\n11: MOV OUT[1], IN[0]\n")},
    {"if else endif", FS("0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: MUL TEMP[1], IN[0], IMM[0].yyyy\n3: ELSE\n4: ADD TEMP[1], IN[1], CONST[1]\n5: ENDIF\n6: MOV OUT[0], TEMP[1]\n")},
    {"if without else", FS("0: MOV TEMP[1], IN[0]\n1: SLT TEMP[0], CONST[0].yyyy, IN[0].yyyy\n2: IF TEMP[0].xxxx\n3: ADD TEMP[1], TEMP[1], IMM[0].zzzz\n4: ENDIF\n5: MOV OUT[0], TEMP[1]\n")},
    {"nested ifs", FS("0: MOV TEMP[2], IN[0]\n1: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n2: IF TEMP[0].xxxx\n3: SLT TEMP[1], IN[1].yyyy, CONST[1].yyyy\n4: IF TEMP[1].xxxx\n5: ADD TEMP[2], TEMP[2], IMM[0].xxxx\n6: ELSE\n7: SUB TEMP[2], TEMP[2], IMM[0].yyyy\n8: ENDIF\n9: MUL TEMP[2], TEMP[2], IMM[0].yyyy\n10: ELSE\n11: SLT TEMP[1], CONST[2].zzzz, IN[0].zzzz\n12: IF TEMP[1].xxxx\n13: MOV TEMP[2], IN[1]\n14: ENDIF\n15: ENDIF\n16: MOV OUT[0], TEMP[2]\n")},
    {"a variable first written inside the branch", FS("0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: MOV TEMP[1], IN[1]\n2: IF TEMP[0].xxxx\n3: MOV TEMP[1].xy, IN[0].yxzw\n4: MOV TEMP[3], TEMP[1]\n5: ELSE\n6: MOV TEMP[3], CONST[3]\n7: ENDIF\n8: ADD OUT[0], TEMP[1], TEMP[3]\n")},
    {"discard", FS("0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: KILL\n3: ENDIF\n4: MOV OUT[0], IN[1]\n")},
    {"discard if", FS("0: ADD TEMP[0], IN[0], CONST[0]\n1: KILL_IF TEMP[0]\n2: MUL OUT[0], IN[1], TEMP[0]\n")},
    {"texture sampling", FS("0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL TEMP[1], IN[1], IMM[0].yyyy\n2: MOV TEMP[2], IMM[0].wwww\n3: TEX TEMP[2].xyw, TEMP[1], SAMP[1], 3D\n4: ADD OUT[0], TEMP[0], TEMP[2]\n")},
    {"texture with bias and level", FS("0: TXB TEMP[0], IN[0], SAMP[0], 2D\n1: TXL TEMP[1].zw, IN[1], SAMP[0], 2D\n2: MOV TEMP[0].zw, TEMP[1]\n3: MOV OUT[0], TEMP[0]\n")},
    {"fragment constants", FS("0: MAD TEMP[0], IN[0], CONST[0], CONST[1]\n1: DP3 TEMP[1].x, TEMP[0], CONST[2]\n2: MUL_SAT OUT[0], TEMP[0], TEMP[1].xxxx\n")},
};

void test_programs() {
  // One chip per generation and the sub-generations whose code differs: A3xx and A4xx (32-bit booleans, varyings at 8), A5xx (separate
  // half file), A6xx gen1 and gen4, A7xx gen1 (lock/unlock, shorter delays) and gen3, A8xx.
  const ChipInfo chips[] = {gpu(320), gpu(420), gpu(530), gpu(630), gpu(660), chip(0x07030001), chip(0x43051401), chip(0x44050001), chip(0x44050a31)};
  uint32_t ran = 0;
  for (const ChipInfo& c : chips) {
    for (const Program& p : kPrograms) {
      if (check_program(c, p.name, p.text)) ++ran;
    }
  }
  // SGT, SLE and NEG, which the interpreter has not got, against SLT and SGE with the operands swapped and a negated MOV.
  const char* const ours = VS("0: SGT TEMP[0], IN[0], IN[1]\n1: SLE TEMP[1], IN[0], IN[1].xxzz\n2: NEG TEMP[2], IN[2]\n3: MAD OUT[0], TEMP[0], IMM[0].yyyy, TEMP[1]\n4: ADD OUT[1], TEMP[2], TEMP[1]\n");
  const char* const theirs = VS("0: SLT TEMP[0], IN[1], IN[0]\n1: SGE TEMP[1], IN[1].xxzz, IN[0]\n2: MOV TEMP[2], -IN[2]\n3: MAD OUT[0], TEMP[0], IMM[0].yyyy, TEMP[1]\n4: ADD OUT[1], TEMP[2], TEMP[1]\n");
  for (const ChipInfo& c : chips) {
    if (check_program(c, "SGT, SLE, NEG", ours, 8, theirs)) ++ran;
  }
  printf("  %u program runs matched the TGSI interpreter\n", ran);
}

// --- metadata, layout and conventions ----------------------------------------------------------------------------------------------------

void test_metadata() {
  const ChipInfo a630 = gpu(630), a320 = gpu(320), a530 = gpu(530);
  {
    Compiled p(g_alloc);
    CHECK(compile(a630, VS("0: MOV OUT[0], IN[0]\n1: MOV OUT[1].xy, IN[2]\n"), p));
    const hardware::gpu::ShaderMetadata& md = p.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Vertex);
    CHECK_EQ(md.code_alignment, 128);
    CHECK_EQ(md.code_bytes, p.bin.code.size());
    CHECK_EQ(md.code_bytes % (16 * 8), 0);
    CHECK_EQ(md.input_count, 4);
    CHECK_EQ(md.output_count, 2);
    CHECK_EQ(md.attributes_used, 0x5);   // IN[0] and IN[2]
    CHECK(md.inputs[1].location == ShaderLink::kNoLocation);
    CHECK(md.inputs[0].location != ShaderLink::kNoLocation);
    CHECK_EQ(target_input_mask(md.target, 0), 0xF);
    CHECK_EQ(target_input_mask(md.target, 2), 0x3);
    CHECK_EQ(target_output_mask(md.target, 0), 0xF);
    CHECK_EQ(target_output_mask(md.target, 1), 0x3);
    CHECK_EQ(md.target[kTargetPosition], md.outputs[0].location);
    CHECK_EQ(md.target[kTargetPointSize], kTargetNoRegister);
    CHECK_EQ(md.target[kTargetVertexId], kTargetNoRegister);
    CHECK(md.target[kTargetFlags] & kTargetFlagMergedRegs);
    CHECK_EQ(md.target[kTargetGeneration], 6);
    CHECK_EQ(md.target[kTargetConstlen], 8);   // a vertex shader's minimum on A6xx+ (5.3)
    CHECK(md.target[kTargetFullFootprint] >= 2 && md.target[kTargetFullFootprint] <= 4);
    CHECK_EQ(md.target[kTargetHalfFootprint], 0);
    CHECK_EQ(md.target[kTargetInstrlen], 1);
    CHECK(md.vector_registers == md.target[kTargetFullFootprint]);
  }
  {
    // A fragment shader: varyings at 4 * input + component (+8 on A3xx/A4xx), the i/j pair at r0.x, the colour output.
    const char* fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[3], CONSTANT\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\n"
                     "0: ADD OUT[0], IN[0], IN[1].zzzz\n1: MOV OUT[1].z, IN[0].xxxx\n2: END\n";
    Compiled p(g_alloc);
    CHECK(compile(a630, fs, p));
    const hardware::gpu::ShaderMetadata& md = p.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Fragment);
    CHECK_EQ(md.inputs[0].location, 0);
    CHECK_EQ(md.inputs[1].location, 4);
    CHECK(md.inputs[1].flat);
    CHECK_EQ(md.target[kTargetIjPerspPixel], 0);
    CHECK(md.target[kTargetFlags] & kTargetFlagUsesIj);
    CHECK_EQ(md.target[kTargetVaryingComponents], 7);   // IN[1].z at 6
    CHECK_EQ(md.color_outputs, 1);
    CHECK(md.writes_depth);
    CHECK_EQ(md.target[kTargetDepth], md.outputs[1].location);
    CHECK_EQ(target_output_mask(md.target, 1), 0x4);
    CHECK_EQ(md.target[kTargetConstlen], 0);
    // The flat input uses flat.b on A6xx, the other bary.f; the last fetch carries (ei).
    uint32_t flat = 0, bary = 0, ei = 0;
    for (uint32_t i = 0; i < md.target[kTargetInstructions]; ++i) {
      const DecodeResult d = decode(p.words[i], 6);
      int64_t v = 0;
      flat += d.encoding == Encoding::FlatB;
      bary += d.encoding == Encoding::BaryF;
      if ((d.encoding == Encoding::FlatB || d.encoding == Encoding::BaryF) && read_field(d.encoding, p.words[i], Field::Ei, &v)) ei += v != 0;
    }
    CHECK_EQ(flat, 1);
    CHECK_EQ(bary, 4);
    CHECK_EQ(ei, 1);
    // A3xx: locations from 8, 32-byte code alignment, instrlen in 4-instruction units; flat inputs use bary.f there.
    Compiled q(g_alloc);
    CHECK(compile(a320, fs, q));
    CHECK_EQ(q.bin.metadata.inputs[0].location, 8);
    CHECK_EQ(q.bin.metadata.target[kTargetVaryingBase], 8);
    CHECK_EQ(q.bin.metadata.code_alignment, 32);
    CHECK(q.bin.metadata.target[kTargetInstructions] <= q.bin.metadata.target[kTargetInstrlen] * 4u);
    for (uint64_t w : q.words) CHECK(decode(w, 3).encoding != Encoding::FlatB);
    // The colour output written to every target.
    const char* all = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
    ShaderOptions o;
    o.color_targets = 3;
    Compiled r(g_alloc);
    CHECK(compile(a630, all, r, o));
    CHECK_EQ(r.bin.metadata.color_outputs, 0x7);
  }
  {
    // System values: VERTEXID and INSTANCEID in registers of their own.
    const char* vs = "VERT\nDCL IN[0]\nDCL IN[1], VERTEXID\nDCL IN[2], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\n"
                     "0: U2F TEMP[0], IN[1].xxxx\n1: U2F TEMP[1], IN[2].xxxx\n2: MAD OUT[0], IN[0], TEMP[0], TEMP[1]\n3: MOV OUT[1].x, IN[0].wwww\n4: END\n";
    Compiled p(g_alloc);
    CHECK(compile(a530, vs, p));
    const hardware::gpu::ShaderMetadata& md = p.bin.metadata;
    CHECK_EQ(md.attributes_used, 1);
    CHECK_EQ(md.target[kTargetVertexId], md.inputs[1].location);
    CHECK_EQ(md.target[kTargetInstanceId], md.inputs[2].location);
    CHECK(md.target[kTargetVertexId] != md.target[kTargetInstanceId]);
    CHECK_EQ(md.target[kTargetPointSize], md.outputs[1].location);
    CHECK_EQ(target_output_mask(md.target, 1), 1);
    // Run it: vertex 7 of instance 3.
    Machine x(a530);
    for (uint32_t k = 0; k < 4; ++k) x.full[md.inputs[0].location + k] = as_bits(1.0f + k);
    x.full[md.inputs[1].location] = 7;
    x.full[md.inputs[2].location] = 3;
    CHECK(x.run(p.words.data(), static_cast<uint32_t>(p.words.size())));
    for (uint32_t k = 0; k < 4; ++k) CHECK(as_float(x.full[md.outputs[0].location + k]) == (1.0f + k) * 7 + 3);
    CHECK(as_float(x.full[md.outputs[1].location]) == 4.0f);
  }
  {
    // A 1D texture is sampled as 2D with t = 0.5; a vertex shader samples level 0 explicitly (saml).
    const char* fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[2]\nDCL SVIEW[2], 1D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[2], 1D\n1: END\n";
    Compiled p(g_alloc);
    CHECK(compile(a630, fs, p));
    CHECK_EQ(p.bin.metadata.samplers_used, 0x4);
    Machine x(a630);
    x.varyings[0] = as_bits(0.75f);
    x.varyings[1] = as_bits(-9.0f);
    CHECK(x.run(p.words.data(), static_cast<uint32_t>(p.words.size())));
    CHECK(x.last_t == 0.5f);
    CHECK(as_float(x.full[p.bin.metadata.outputs[0].location]) == 1.5f);
    const char* vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
    Compiled q(g_alloc);
    CHECK(compile(a630, vs, q));
    bool saml = false;
    for (uint64_t w : q.words) saml |= decode(w, 6).encoding == Encoding::Saml;
    CHECK(saml);
  }
}

// UMUL_HI and UMUL on bit patterns the interpreter has no instruction for (UMUL_HI), checked against 64-bit arithmetic.
void test_multiply() {
  const char* vs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n0: UMUL_HI OUT[0], IN[0], IN[1]\n1: UMUL OUT[1], IN[0], IN[1]\n2: END\n";
  const uint32_t a[4] = {0xdeadbeefu, 0xffffffffu, 0x00010000u, 7u}, b[4] = {0x12345678u, 0xffffffffu, 0x00010000u, 0x80000001u};
  for (const ChipInfo& c : {gpu(320), gpu(530), gpu(630), chip(0x43051401)}) {
    Compiled p(g_alloc);
    CHECK(compile(c, vs, p));
    if (p.error != ShaderError::None) continue;
    const hardware::gpu::ShaderMetadata& md = p.bin.metadata;
    Machine x(c);
    for (uint32_t k = 0; k < 4; ++k) {
      x.full[md.inputs[0].location + k] = a[k];
      x.full[md.inputs[1].location + k] = b[k];
    }
    CHECK(x.run(p.words.data(), static_cast<uint32_t>(p.words.size())));
    for (uint32_t k = 0; k < 4; ++k) {
      const uint64_t product = static_cast<uint64_t>(a[k]) * b[k];
      CHECK_EQ(x.full[md.outputs[0].location + k], static_cast<uint32_t>(product >> 32));
      CHECK_EQ(x.full[md.outputs[1].location + k], static_cast<uint32_t>(product));
    }
  }
}

// --- refusals ------------------------------------------------------------------------------------------------------------------------

void test_refusals() {
  const ChipInfo a630 = gpu(630);
  AdrenoIr3ShaderBackend backend(g_alloc, a630);
  CHECK(strcmp(backend.name(), "ir3 a6xx") == 0);
  CHECK(strcmp(AdrenoIr3ShaderBackend(g_alloc, gpu(320)).name(), "ir3 a3xx") == 0);
  CHECK(backend.supports(ShaderBackendStage::Vertex) && backend.supports(ShaderBackendStage::Fragment));
  CHECK(!backend.supports(ShaderBackendStage::Compute) && !backend.supports(ShaderBackendStage::Geometry));
  struct Case {
    const char* text;
    ShaderError error;
  };
  const Case cases[] = {
      {"FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n1: END\n",
       ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: KILL\n1: MOV OUT[0], IN[0]\n2: END\n", ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\n0: TXB OUT[0], IN[0], SAMP[0], 2D\n1: END\n", ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: FROB OUT[0], IN[0]\n1: END\n", ShaderError::Parse},
  };
  for (const Case& k : cases) {
    Compiled p(g_alloc);
    const bool ok = compile(a630, k.text, p);
    CHECK(!ok);
    if (p.error != k.error) printf("FAILED: \"%.40s...\" gave %s (%s), expected %s\n", k.text, shader_error_name(p.error), p.bin.message, shader_error_name(k.error));
    CHECK(p.error == k.error);
    CHECK(p.bin.message[0] != '\0');
  }
  // A stage the backend does not have, and a program of the other stage.
  ShaderBinary out(g_alloc);
  ShaderSource src;
  src.stage = ShaderBackendStage::Compute;
  src.text = StringView("VERT\nDCL OUT[0], POSITION\n0: END\n");
  CHECK(backend.compile(src, ShaderOptions(), out) == ShaderError::BadArgument);
  src.stage = ShaderBackendStage::Fragment;
  CHECK(backend.compile(src, ShaderOptions(), out) == ShaderError::BadArgument);
  // Not standalone: ir3 code always ends with end.
  ShaderOptions piece;
  piece.standalone = false;
  src.stage = ShaderBackendStage::Vertex;
  CHECK(backend.compile(src, piece, out) == ShaderError::Unsupported);
  // A code size limit.
  ShaderOptions small;
  small.max_code_bytes = 64;
  Compiled big(g_alloc);
  CHECK(!compile(a630, VS("0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n"), big, small));
  CHECK(big.error == ShaderError::TooLarge);
  // More live values than registers: 70 vec4 temporaries live at once (more than the 64 vec4 of any chip).
  std::string many = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..79]\n";
  int n = 0;
  for (int i = 0; i < 70; ++i) many += std::to_string(n++) + ": ADD TEMP[" + std::to_string(i) + "], IN[0], IN[0].yzwx\n";
  for (int i = 0; i < 70; ++i) many += std::to_string(n++) + ": ADD TEMP[" + std::to_string(i) + "], TEMP[" + std::to_string(i) + "], TEMP[" + std::to_string(i) + "].yzwx\n";
  many += std::to_string(n++) + ": MOV TEMP[79], TEMP[0]\n";
  for (int i = 1; i < 70; ++i) many += std::to_string(n++) + ": ADD TEMP[79], TEMP[79], TEMP[" + std::to_string(i) + "]\n";
  many += std::to_string(n) + ": MOV OUT[0], TEMP[79]\n";
  many += std::to_string(n + 1) + ": END\n";
  Compiled spill(g_alloc);
  CHECK(!compile(a630, many.c_str(), spill));
  if (spill.error != ShaderError::TooLarge) printf("  spill: %s (%s)\n", shader_error_name(spill.error), spill.bin.message);
  CHECK(spill.error == ShaderError::TooLarge);
  // Constants past what the stage may have (A5xx: 448 usable; TGSI allows 64, so this one fits; the check is in constlen()).
  Compiled consts(g_alloc);
  CHECK(compile(gpu(530), VS("0: ADD OUT[0], CONST[5], IN[0]\n1: MOV OUT[1], CONST[63]\n"), consts));
  CHECK_EQ(consts.bin.metadata.constant_rows, 64);
  CHECK_EQ(consts.bin.metadata.target[kTargetConstlen], 64);
}

// Damaged programs: characters replaced and the text cut short. Whatever the parser accepts must compile or be refused cleanly (the
// sanitizers watch for the rest), and code that compiles must still decode.
void test_damaged() {
  const ChipInfo a630 = gpu(630), a320 = gpu(320);
  static const char kAlphabet[] = "0123456789[].,-|xyzwTEMPINOUTCONSTIMMADDMULSAMPIFELSEENDIF\n ";
  uint32_t compiled = 0, refused = 0;
  for (const Program& p : kPrograms) {
    const std::string original = p.text;
    for (uint32_t round = 0; round < 60; ++round) {
      std::string text = original;
      g_seed = g_seed * 1103515245u + 12345u;
      if (round % 3 == 0) {
        text.resize((g_seed >> 4) % text.size());
      } else {
        for (uint32_t k = 0; k < 1 + round % 4; ++k) {
          g_seed = g_seed * 1103515245u + 12345u;
          text[(g_seed >> 4) % text.size()] = kAlphabet[(g_seed >> 20) % (sizeof(kAlphabet) - 1)];
        }
      }
      Compiled c(g_alloc);
      const bool ok = compile(round & 1 ? a320 : a630, text.c_str(), c);
      if (ok) {
        ++compiled;
        for (uint64_t w : c.words) CHECK(decode(w, round & 1 ? 3 : 6).status == DecodeStatus::Ok);
      } else {
        ++refused;
        CHECK(c.error != ShaderError::None);
      }
    }
  }
  printf("  damaged programs: %u compiled, %u refused\n", compiled, refused);
}

// --- golden code ---------------------------------------------------------------------------------------------------------------------

// MOV OUT[0], IN[0] + ADD OUT[1].x, IN[0].x, CONST[1].y on A630, worked out by hand: IN[0] is placed at r0 (position 0, lowest
// registers first), the sum at r1.x, the output vectors after it; the outputs are copied into their own registers before end.
void test_golden() {
  const ChipInfo a630 = gpu(630);
  const char* vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\n0: ADD OUT[1].x, IN[0].xxxx, CONST[1].yyyy\n1: MOV OUT[0], IN[0]\n2: END\n";
  Compiled p(g_alloc);
  CHECK(compile(a630, vs, p));
  const hardware::gpu::ShaderMetadata& md = p.bin.metadata;
  static const char* const kExpected[] = {
      "add.f r1.x, r0.x, c1.y",
      "mov.u32u32 r1.y, r0.x",
      "mov.u32u32 r1.z, r0.y",
      "mov.u32u32 r1.w, r0.z",
      "mov.u32u32 r2.x, r0.w",
      "mov.u32u32 r0.x, r1.x",
      "end",
  };
  CHECK_EQ(md.target[kTargetInstructions], 7);
  char text[160];
  uint32_t length = 0;
  for (uint32_t i = 0; i < 7 && i < md.target[kTargetInstructions]; ++i) {
    (void)disassemble(6, p.words[i], ArrayView<char>(text, sizeof(text)), &length);
    if (strcmp(text, kExpected[i]) != 0) {
      printf("FAILED golden %u: \"%s\", expected \"%s\"\n", i, text, kExpected[i]);
      ++g_failed;
    }
  }
  CHECK_EQ(md.inputs[0].location, regid(0, 0));
  CHECK_EQ(md.outputs[0].location, regid(1, 1));
  CHECK_EQ(md.outputs[1].location, regid(0, 0));
  CHECK_EQ(md.target[kTargetFullFootprint], 3);
}

// --- out of memory ----------------------------------------------------------------------------------------------------------------------

void test_out_of_memory() {
  const ChipInfo a630 = gpu(630);
  const char* text = FS("0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: TEX TEMP[1], IN[0], SAMP[0], 2D\n3: ELSE\n4: ADD TEMP[1], IN[1], CONST[1]\n5: ENDIF\n6: MOV OUT[0], TEMP[1]\n");
  // The program is parsed with memory to spare (the parser has its own errors); the compiler then fails at each allocation in turn.
  gcn::TgsiShader program(g_alloc);
  const char* error = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(g_alloc, StringView(text), &program, &error, &line));
  bool reached = false;
  for (int64_t limit = 0; limit < 400 && !reached; ++limit) {
    ShaderBinary out(g_alloc);
    g_alloc.fail_after = limit;
    const ShaderError e = compile_tgsi(g_alloc, a630, program, ShaderOptions(), out);
    g_alloc.fail_after = -1;
    if (e != ShaderError::None && e != ShaderError::OutOfMemory) printf("  out of memory after %lld: %s (%s)\n", (long long)limit, shader_error_name(e), out.message);
    CHECK(e == ShaderError::None || e == ShaderError::OutOfMemory);
    reached = e == ShaderError::None;
  }
  CHECK(reached);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_golden();
  test_metadata();
  test_multiply();
  test_refusals();
  test_programs();
  test_damaged();
  test_out_of_memory();
  if (g_alloc.live != 0) {
    printf("FAILED: %lld allocations leaked\n", (long long)g_alloc.live);
    ++g_failed;
  }
  if (g_failed) {
    printf("AdrenoIr3CompilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3CompilerTest: all passed\n");
  return 0;
}
