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

// The unit's TGSI compiler (AmdIsaTgsiCompiler.hpp):
//   - differential runs: the GFX8 output on the GFX8 wave emulator against gcn::compile_tgsi's output for the same program in the same
//     environment, and the GFX11 output on the RDNA3 emulator (which also stops on a missing wait: the wait pass is checked by it) against
//     rdna3::compile_tgsi's: exports, lanes and attribute-ring stores must agree;
//   - every level GFX6..GFX12 compiles the corpus, and the code passes the unit's decoder; level-specific forms (VINTRP up to GFX10.3,
//     LDSDIR and VINTERP from GFX11, s_wait_* and no s_waitcnt on GFX12, the export-priority sequence on GFX11.5, no branch offset 0x3F
//     on GFX10/10.3);
//   - refusals (GFX12.5, GFX13, CDNA, constructs the parsed form or the ABI cannot express, register limits) and allocation failure at
//     every index.
#include <map>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnEmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOpcodes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaPixelState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Emu.hpp"

using namespace hardware::amd_isa;
using amdisatest::g_failed;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

float bits_f(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
uint32_t f_bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

struct Rng {
  uint32_t state = 12345;
  uint32_t next() { state = state * 1664525u + 1013904223u; return state >> 8; }
  float range(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(next() & 0xFFFF) / 65536.0f; }
};

bool close(float got, float want, float tolerance) {
  if (f_bits(got) == f_bits(want) || (got != got && want != want)) return true;
  if (got != got || want != want) return false;
  const float scale = fabsf(want) > 1.0f ? fabsf(want) : 1.0f;
  return fabsf(got - want) <= tolerance * scale;
}
bool close_bits(uint32_t got, uint32_t want, float tolerance) { return got == want || close(bits_f(got), bits_f(want), tolerance); }
float half_to_float(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1u, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
  float v = e == 0 ? static_cast<float>(m) / 16777216.0f : e == 31 ? (m ? NAN : INFINITY) : ldexpf(1.0f + static_cast<float>(m) / 1024.0f, static_cast<int>(e) - 15);
  return sign ? -v : v;
}
bool close_halves(uint32_t got, uint32_t want, float tolerance) {
  if (got == want) return true;
  return close(half_to_float(static_cast<uint16_t>(got)), half_to_float(static_cast<uint16_t>(want)), tolerance + 1.0f / 512) &&
         close(half_to_float(static_cast<uint16_t>(got >> 16)), half_to_float(static_cast<uint16_t>(want >> 16)), tolerance + 1.0f / 512);
}

bool parse(TestAllocator& alloc, const char* name, const char* text, gcn::TgsiShader& sh) {
  const char* err = nullptr;
  uint32_t line = 0;
  if (!gcn::parse_tgsi(alloc, StringView(text), &sh, &err, &line)) {
    printf("FAILED %s: parse error '%s' at line %u\n", name, err ? err : "?", line);
    ++g_failed;
    return false;
  }
  return true;
}

// The sampled value: every coordinate, the bias and the lod show in the result (so a value in the wrong address register shows too).
void sample_fn(uint32_t image0, uint32_t sampler0, const float* c, uint32_t n, float bias, float lod, float out[4]) {
  const float c1 = n > 1 ? c[1] : 0.0f, c2 = n > 2 ? c[2] : 0.0f, c3 = n > 3 ? c[3] : 0.0f;
  out[0] = c[0] * 2.0f + static_cast<float>(image0);
  out[1] = c1 * 3.0f - c3;
  out[2] = (c[0] + c1) + c2 * 10.0f;
  out[3] = (static_cast<float>(sampler0) + 0.5f) + (bias * 2.0f + lod * 3.0f);
}

constexpr uint64_t kConstAddr = 0x10000, kTableAddr = 0x20000, kVertexAddr = 0x30000, kRingAddr = 0x1000000, kRingBytes = 0x400000;
constexpr uint32_t kPoison = 0x7FBADBADu;
constexpr uint32_t kPrimMask = 0x00050003;

struct Export {
  uint32_t target = 0, enable = 0;
  bool done = false;
  uint64_t lanes = 0;
  std::vector<uint32_t> values;   // [lane * 4 + chan]
};

const Export* find_export(const std::vector<Export>& list, uint32_t target) {
  for (const Export& e : list)
    if (e.target == target) return &e;
  return nullptr;
}

// Compares the exports of two runs by target (the order of a vertex shader's exports may differ; a pixel shader's must not).
bool same_exports(const char* name, const std::vector<Export>& own, const std::vector<Export>& ref, uint32_t lanes, float tolerance, bool halves,
                  bool ordered) {
  if (own.size() != ref.size()) {
    printf("FAILED %s: %zu exports, the reference compiler's code made %zu\n", name, own.size(), ref.size());
    ++g_failed;
    return false;
  }
  for (size_t n = 0; n < ref.size(); ++n) {
    const Export& r = ref[n];
    const Export* o = ordered ? &own[n] : find_export(own, r.target);
    if (o == nullptr || o->target != r.target || o->enable != r.enable || o->lanes != r.lanes || (ordered && o->done != r.done)) {
      printf("FAILED %s: export to target %u: own %s enable %x lanes %llx done %d, reference enable %x lanes %llx done %d\n", name, r.target,
             o ? "has" : "lacks", o ? o->enable : 0, o ? static_cast<unsigned long long>(o->lanes) : 0ull, o ? o->done : 0, r.enable,
             static_cast<unsigned long long>(r.lanes), r.done);
      ++g_failed;
      return false;
    }
    for (uint32_t lane = 0; lane < lanes; ++lane) {
      if (((r.lanes >> lane) & 1u) == 0) continue;
      for (uint32_t ch = 0; ch < 4; ++ch) {
        if (((r.enable >> ch) & 1u) == 0) continue;
        const uint32_t g = o->values[lane * 4 + ch], w = r.values[lane * 4 + ch];
        const bool ok = halves ? close_halves(g, w, tolerance) : close_bits(g, w, tolerance);
        if (!ok) {
          printf("FAILED %s: target %u lane %u chan %u: own %08x (%.9g) reference %08x (%.9g)\n", name, r.target, lane, ch, g, bits_f(g), w, bits_f(w));
          ++g_failed;
          return false;
        }
      }
    }
  }
  return true;
}

bool compile_own(TestAllocator& alloc, const IsaTarget& t, const gcn::TgsiShader& sh, List<uint32_t>& code, TgsiProgramInfo* info,
                 uint32_t color_targets = 1) {
  TgsiCompileOptions o;
  o.color_targets = color_targets;
  const TgsiCompileResult r = compile_tgsi_program(alloc, t, sh, o, code, info);
  if (r.status != TgsiCompileStatus::Ok) {
    printf("  own compiler: %s (line %u)\n", r.message, r.line);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- GFX8 on the GCN3 emulator

struct GcnEnv final : gcn::IEnvironment {
  std::map<uint64_t, uint32_t> memory;
  std::vector<Export> exports;
  bool load32(uint64_t a, uint32_t* v) override {
    auto it = memory.find(a);
    if (it == memory.end()) return false;
    *v = it->second;
    return true;
  }
  bool store32(uint64_t, uint32_t) override { return false; }
  void interpolation(uint32_t attr, uint32_t chan, uint32_t lane, float* p0, float* p10, float* p20) override {
    *p0 = 0.5f + static_cast<float>(attr) * 0.25f + static_cast<float>(chan) * 0.125f;
    *p10 = 1.0f + static_cast<float>(attr) * 0.5f;
    *p20 = -0.5f + static_cast<float>(chan) * 0.25f + static_cast<float>(lane) * 0.0625f;
  }
  void sample(gcn::Mimg op, const uint32_t image[8], const uint32_t sampler[4], const float* coords, uint32_t count, float result[4]) override {
    // image_sample_b: the bias first; image_sample_l: the lod last
    const bool b = op == gcn::Mimg::image_sample_b, l = op == gcn::Mimg::image_sample_l;
    const uint32_t n = count - (b ? 1u : 0u) - (l ? 1u : 0u);
    sample_fn(image[0], sampler[0], coords + (b ? 1 : 0), n, b ? coords[0] : 0.0f, l ? coords[count - 1] : 0.0f, result);
  }
  void export_data(uint32_t target, uint32_t enable, bool, const uint32_t values[gcn::kWaveSize][4], uint64_t lanes, bool done) override {
    Export e;
    e.target = target;
    e.enable = enable;
    e.done = done;
    e.lanes = lanes;
    for (uint32_t lane = 0; lane < gcn::kWaveSize; ++lane)
      for (uint32_t ch = 0; ch < 4; ++ch) e.values.push_back(values[lane][ch]);
    exports.push_back(e);
  }
};

void fill_gcn(GcnEnv& env, uint32_t seed) {
  Rng rng;
  rng.state = seed * 2654435761u + 99;
  for (uint32_t r = 0; r < gcn::TgsiShader::kMaxConsts; ++r)
    for (uint32_t k = 0; k < 4; ++k) env.memory[kConstAddr + r * 16 + k * 4] = f_bits(rng.range(-2.0f, 2.0f));
  constexpr uint32_t kStride = 256;
  for (uint32_t v = 0; v < gcn::kWaveSize; ++v)
    for (uint32_t k = 0; k < kStride / 4; ++k) env.memory[kVertexAddr + v * kStride + k * 4] = f_bits(rng.range(-2.0f, 2.0f));
  for (uint32_t k = 0; k < tgsi_abi::kMaxAttributes; ++k) {
    const uint64_t base = kVertexAddr + k * 16;
    env.memory[kTableAddr + k * 16 + 0] = static_cast<uint32_t>(base);
    env.memory[kTableAddr + k * 16 + 4] = static_cast<uint32_t>(base >> 32) | (kStride << 16);
    env.memory[kTableAddr + k * 16 + 8] = gcn::kWaveSize;
    env.memory[kTableAddr + k * 16 + 12] = (7u << 12) | (14u << 15);   // float, 32_32_32_32
  }
  for (uint32_t k = 0; k < tgsi_abi::kMaxSamplers; ++k) {
    for (uint32_t w = 0; w < 8; ++w) env.memory[kTableAddr + tgsi_abi::kImageOffset + k * tgsi_abi::kImageBytes + w * 4] = 7 + k * 100 + w;
    for (uint32_t w = 0; w < 4; ++w) env.memory[kTableAddr + tgsi_abi::kSamplerOffset + k * tgsi_abi::kSamplerBytes + w * 4] = 3 + k * 10 + w;
  }
}

bool run_gcn(const char* name, ArrayView<const uint32_t> code, bool fragment, uint64_t exec, uint32_t seed, GcnEnv& env) {
  fill_gcn(env, seed);
  gcn::Wave w;
  w.reset(64);
  w.exec = exec;
  w.sgpr[0] = static_cast<uint32_t>(kConstAddr);
  w.sgpr[1] = 0;
  w.sgpr[2] = static_cast<uint32_t>(kTableAddr);
  w.sgpr[3] = 0;
  w.sgpr[4] = kPrimMask;
  for (uint32_t lane = 0; lane < gcn::kWaveSize; ++lane) {
    if (fragment) {
      w.set_vgpr_f(0, lane, static_cast<float>(lane) / 64.0f);
      w.set_vgpr_f(1, lane, static_cast<float>(63 - lane) / 128.0f);
    } else {
      w.vgpr[0][lane] = (lane * 7 + 3) % gcn::kWaveSize;
    }
  }
  const gcn::Status st = w.run(code, env, 400000);
  if (st != gcn::Status::Done) {
    DecodedInstruction d;
    const bool known = w.pc < code.size() && decode_instruction(level(GfxLevel::Gfx8), code.subview(w.pc), &d) == DecodeStatus::Ok;
    printf("FAILED %s: the GFX8 emulator stopped with status %d at pc %u (%s %08x)\n", name, static_cast<int>(st), w.pc, known ? d.name : "?",
           w.pc < code.size() ? code[w.pc] : 0u);
    ++g_failed;
    return false;
  }
  return true;
}

// Compiles `text` with both compilers for GFX8, runs both and compares. False when the reference compiler refuses the program.
bool diff_gfx8(const char* name, const char* text, float tolerance, uint64_t exec = ~0ull) {
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  if (!parse(alloc, name, text, sh)) return false;
  gcn::Code ref(alloc);
  gcn::ShaderInfo ref_info;
  const char* err = nullptr;
  if (!gcn::compile_tgsi(sh, ref, &ref_info, &err)) {
    printf("  note: %s: the GFX8 reference refuses it (%s)\n", name, err ? err : "?");
    return false;
  }
  List<uint32_t> own(alloc);
  TgsiProgramInfo info;
  if (!compile_own(alloc, level(GfxLevel::Gfx8), sh, own, &info)) {
    printf("FAILED %s (GFX8): the reference compiled it, the unit's compiler did not\n", name);
    ++g_failed;
    return true;
  }
  CHECK(validate_code(level(GfxLevel::Gfx8), own.view()).status == DecodeStatus::Ok);
  if (sh.fragment)
    for (uint32_t k = 0; k < sh.inputs; ++k)
      if (ref_info.input_attribute[k] != 0xFF) CHECK(info.input_param[k] == ref_info.input_attribute[k]);
  GcnEnv a, b;
  char label[160];
  snprintf(label, sizeof label, "%s (GFX8)", name);
  if (!run_gcn(label, own.view(), sh.fragment, exec, 1, a) || !run_gcn(label, ref.words(), sh.fragment, exec, 1, b)) return true;
  same_exports(label, a.exports, b.exports, 64, tolerance, false, sh.fragment);
  return true;
}

// ---------------------------------------------------------------- GFX11 on the RDNA3 emulator

struct RdnaEnv final : rdna3::IEnvironment {
  std::map<uint64_t, uint32_t> memory, ring;
  std::vector<Export> exports;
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
  void param_load(uint32_t, uint32_t attr, uint32_t chan, uint32_t quad, float out[3]) override {
    out[0] = 0.5f + static_cast<float>(attr) * 0.25f + static_cast<float>(chan) * 0.125f + static_cast<float>(quad) * 0.01f;
    out[1] = 1.0f + static_cast<float>(attr) * 0.5f;
    out[2] = -0.5f + static_cast<float>(chan) * 0.25f + static_cast<float>(quad) * 0.0625f;
  }
  void sample(const rdna3::SampleRequest& r, float result[4]) override {
    sample_fn(r.image[0], r.sampler[0], r.coords, r.coord_count, r.bias, r.lod, result);
  }
  void export_data(uint32_t target, uint32_t enable, const uint32_t (&values)[rdna3::kWaveSize][4], uint32_t lanes, bool done) override {
    Export e;
    e.target = target;
    e.enable = enable;
    e.done = done;
    e.lanes = lanes;
    for (uint32_t lane = 0; lane < rdna3::kWaveSize; ++lane)
      for (uint32_t ch = 0; ch < 4; ++ch) e.values.push_back(values[lane][ch]);
    exports.push_back(e);
  }
};

void fill_rdna(RdnaEnv& env, uint32_t seed) {
  Rng rng;
  rng.state = seed * 2654435761u + 99;
  for (uint32_t r = 0; r < gcn::TgsiShader::kMaxConsts; ++r)
    for (uint32_t k = 0; k < 4; ++k) env.memory[kConstAddr + r * 16 + k * 4] = f_bits(rng.range(-2.0f, 2.0f));
  constexpr uint32_t kVertices = 40, kStride = 256;
  for (uint32_t v = 0; v < kVertices; ++v)
    for (uint32_t k = 0; k < kStride / 4; ++k) env.memory[kVertexAddr + v * kStride + k * 4] = f_bits(rng.range(-2.0f, 2.0f));
  for (uint32_t k = 0; k < tgsi_abi::kMaxAttributes; ++k) {
    const uint64_t base = kVertexAddr + k * 16;
    env.memory[kTableAddr + k * 16 + 0] = static_cast<uint32_t>(base);
    env.memory[kTableAddr + k * 16 + 4] = static_cast<uint32_t>(base >> 32) | (kStride << 16);
    env.memory[kTableAddr + k * 16 + 8] = kVertices;
    env.memory[kTableAddr + k * 16 + 12] = 4u | 5u << 3 | 6u << 6 | 7u << 9 | 63u << 12 | 1u << 28;
  }
  for (uint32_t k = 0; k < tgsi_abi::kMaxSamplers; ++k) {
    for (uint32_t w = 0; w < 8; ++w) env.memory[kTableAddr + tgsi_abi::kImageOffset + k * tgsi_abi::kImageBytes + w * 4] = 7 + k * 100 + w;
    for (uint32_t w = 0; w < 4; ++w) env.memory[kTableAddr + tgsi_abi::kSamplerOffset + k * tgsi_abi::kSamplerBytes + w * 4] = 3 + k * 10 + w;
  }
}

// The subgroup of the test wave: `es` vertex lanes, `gs` primitive lanes, its place, the ring offset (512-byte units).
struct Ngg {
  uint32_t es = 29, gs = 11, wave = 1, attr_offset = 3;
};

// The RDNA3 emulator has no s_sendmsg: the GS_ALLOC_REQ the unit's code sends (the reference compiler does not) becomes s_nop. Returns the
// number of messages replaced.
uint32_t drop_sendmsg(const IsaTarget& t, std::vector<uint32_t>& code) {
  uint32_t replaced = 0;
  size_t at = 0;
  while (at < code.size()) {
    DecodedInstruction d;
    if (decode_instruction(t, ArrayView<const uint32_t>(code.data() + at, code.size() - at), &d) != DecodeStatus::Ok || d.dwords == 0) break;
    if (d.format == Format::Sopp && d.index == static_cast<uint16_t>(Sopp::s_sendmsg)) {
      code[at] = 0xBF800000u;   // s_nop 0
      ++replaced;
    }
    at += d.dwords;
  }
  return replaced;
}

bool run_rdna(const char* name, ArrayView<const uint32_t> code, bool fragment, bool own, uint32_t params, uint32_t exec, const Ngg& ngg, RdnaEnv& env) {
  fill_rdna(env, 1);
  rdna3::Wave w;
  w.reset(fragment ? 32 : 1);
  for (uint32_t s = 0; s < 106; ++s) w.sgpr[s] = kPoison;
  for (auto& row : w.vgpr)
    for (uint32_t& v : row) v = kPoison;
  if (fragment) {
    w.sgpr[rdna3::kCodeExecLo] = exec;
    w.sgpr[0] = static_cast<uint32_t>(kConstAddr);
    w.sgpr[1] = 0;
    w.sgpr[2] = static_cast<uint32_t>(kTableAddr);
    w.sgpr[3] = 0;
    w.sgpr[4] = kPrimMask;
    for (uint32_t lane = 0; lane < rdna3::kWaveSize; ++lane) {
      w.set_vgpr_f(0, lane, static_cast<float>(lane) / 32.0f + 0.03125f * static_cast<float>(lane & 1));
      w.set_vgpr_f(1, lane, static_cast<float>(31 - lane) / 64.0f + 0.0625f * static_cast<float>((lane >> 1) & 1));
    }
  } else {
    w.sgpr[0] = 0;
    w.sgpr[1] = 0;
    w.sgpr[2] = ngg.es << 12 | ngg.gs << 22;
    w.sgpr[3] = ngg.es | ngg.gs << 8 | ngg.wave << 24;
    w.sgpr[4] = 0;
    w.sgpr[5] = ngg.attr_offset;
    w.sgpr[8] = static_cast<uint32_t>(kConstAddr);
    w.sgpr[9] = 0;
    w.sgpr[10] = static_cast<uint32_t>(kTableAddr);
    w.sgpr[11] = 0;
    if (own) {   // the ring's V#, as the family unit builds it (the ABI's s[12:15])
      w.sgpr[12] = static_cast<uint32_t>(kRingAddr);
      w.sgpr[13] = static_cast<uint32_t>(kRingAddr >> 32) | rdna3::abi::attr_ring_word1(params);
      w.sgpr[14] = 0xFFFFFFFFu;
      w.sgpr[15] = rdna3::abi::kAttrRingWord3;
    } else {
      w.sgpr[12] = static_cast<uint32_t>(kRingAddr);
      w.sgpr[13] = static_cast<uint32_t>(kRingAddr >> 32);
    }
    for (uint32_t lane = 0; lane < rdna3::kWaveSize; ++lane) {
      w.vgpr[0][lane] = 0x00100401u * lane + 0x20000000u;
      for (uint32_t v = 1; v < 5; ++v) w.vgpr[v][lane] = 0;
      w.vgpr[5][lane] = (lane * 7 + 3) % 40;
    }
  }
  const rdna3::Status st = w.run(code, env, 400000);
  if (st != rdna3::Status::Done) {
    DecodedInstruction d;
    const bool known = w.pc < code.size() && decode_instruction(level(GfxLevel::Gfx11), code.subview(w.pc), &d) == DecodeStatus::Ok;
    printf("FAILED %s: the RDNA3 emulator stopped with status %d (%s) at pc %u (%s %08x)\n", name, static_cast<int>(st), w.problem ? w.problem : "", w.pc,
           known ? d.name : "?", w.pc < code.size() ? code[w.pc] : 0u);
    ++g_failed;
    return false;
  }
  return true;
}

bool diff_gfx11(const char* name, const char* text, float tolerance, uint32_t exec = ~0u, Ngg ngg = Ngg(), uint32_t color_targets = 1) {
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  if (!parse(alloc, name, text, sh)) return false;
  rdna3::Code ref(alloc);
  rdna3::ShaderInfo ref_info;
  const char* err = nullptr;
  if (!rdna3::compile_tgsi(sh, ref, &ref_info, &err, color_targets)) {
    printf("  note: %s: the GFX11 reference refuses it (%s)\n", name, err ? err : "?");
    return false;
  }
  List<uint32_t> own(alloc);
  TgsiProgramInfo info;
  if (!compile_own(alloc, level(GfxLevel::Gfx11), sh, own, &info, color_targets)) {
    printf("FAILED %s (GFX11): the reference compiled it, the unit's compiler did not\n", name);
    ++g_failed;
    return true;
  }
  CHECK(validate_code(level(GfxLevel::Gfx11), own.view()).status == DecodeStatus::Ok);
  CHECK(info.param_exports == ref_info.param_exports);
  std::vector<uint32_t> words(own.view().begin(), own.view().end());
  const uint32_t messages = drop_sendmsg(level(GfxLevel::Gfx11), words);
  CHECK(messages == (sh.fragment ? 0u : 1u));
  RdnaEnv a, b;
  char label[160];
  snprintf(label, sizeof label, "%s (GFX11)", name);
  if (!run_rdna(label, ArrayView<const uint32_t>(words.data(), words.size()), sh.fragment, true, info.param_exports, exec, ngg, a) ||
      !run_rdna(label, ref.words(), sh.fragment, false, ref_info.param_exports, exec, ngg, b))
    return true;
  if (!same_exports(label, a.exports, b.exports, 32, tolerance, sh.fragment, sh.fragment)) return true;
  // the attribute ring: the same stores (the reference stores every lane below the ES count rounded to 8, as the unit's code does)
  if (a.ring.size() != b.ring.size()) {
    printf("FAILED %s: %zu ring stores, the reference made %zu\n", label, a.ring.size(), b.ring.size());
    ++g_failed;
    return true;
  }
  for (const auto& [address, value] : b.ring) {
    auto it = a.ring.find(address);
    if (it == a.ring.end() || !close_bits(it->second, value, tolerance)) {
      printf("FAILED %s: ring +%llx: own %s %08x, reference %08x\n", label, static_cast<unsigned long long>(address - kRingAddr),
             it == a.ring.end() ? "missing" : "", it == a.ring.end() ? 0u : it->second, value);
      ++g_failed;
      return true;
    }
  }
  return true;
}

// ---------------------------------------------------------------- the corpus

#define VS(body) "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\nIMM[2] UINT32 {3, 2, 16777215, 0}\n" body "  99: END\n"
#define FS_HEAD "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..5]\nDCL TEMP[0..7]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.14159, 0.1234567, 100.0, -7.5}\n"
#define FS(body) FS_HEAD "DCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\n" body "  99: END\n"
#define FS_TARGET(target, body) FS_HEAD "DCL SAMP[0]\nDCL SVIEW[0], " target ", FLOAT\n" body "  99: END\n"

struct Case {
  const char* name;
  const char* text;
  float tolerance;
  // The GFX8 emulator lacks the 1 / (2 pi) inline constant (0xF8, which GFX8 has: 5.2.3) that SIN and COS use: such a case runs on the
  // GFX11 emulator only.
  bool no_gfx8_run = false;
};

const Case kVertexCases[] = {
    {"mov add sub mul", VS("0: MOV TEMP[0], IN[0]\n1: ADD TEMP[1], IN[0], IN[1]\n2: SUB TEMP[2], IN[1], IN[2]\n3: MUL TEMP[3], TEMP[1], TEMP[2]\n4: ADD OUT[0], TEMP[3], TEMP[0]\n5: MUL OUT[1], TEMP[2], TEMP[1]\n"), 0},
    {"mad lrp div", VS("0: MAD TEMP[0], IN[0], IN[1], IN[2]\n1: LRP TEMP[1], IN[3], IN[0], IN[1]\n2: DIV TEMP[2], TEMP[0], TEMP[1]\n3: ADD OUT[0], TEMP[2], TEMP[1]\n4: MOV OUT[1], TEMP[0]\n"), 1e-5f},
    {"max min abs", VS("0: MAX TEMP[0], IN[0], IN[1]\n1: MIN TEMP[1], IN[0], IN[1]\n2: ABS TEMP[2], IN[2]\n3: MOV TEMP[4], -IN[3]\n4: ADD TEMP[3], TEMP[0], TEMP[1]\n5: ADD OUT[0], TEMP[3], TEMP[2]\n6: SUB OUT[1], TEMP[4], TEMP[1]\n"), 0},
    {"rounding", VS("0: FLR TEMP[0], IN[0]\n1: FRC TEMP[1], IN[1]\n2: CEIL TEMP[2], IN[2]\n3: TRUNC TEMP[3], IN[3]\n4: ROUND TEMP[4], IN[0]\n5: ADD TEMP[5], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[5], TEMP[2]\n7: ADD OUT[0], TEMP[5], TEMP[3]\n8: MOV OUT[1], TEMP[4]\n"), 0},
    {"comparisons", VS("0: SEQ TEMP[0], IN[0], IN[1]\n1: SNE TEMP[1], IN[0], IN[1]\n2: SGE TEMP[2], IN[0], IN[1]\n3: SLT TEMP[3], IN[0], IN[1]\n4: SGT TEMP[4], IN[0], IN[1]\n5: SLE TEMP[5], IN[0], IN[1]\n6: MAD TEMP[6], TEMP[0], IMM[0].xxxx, TEMP[1]\n7: MAD TEMP[6], TEMP[2], IMM[0].yyyy, TEMP[6]\n8: MAD TEMP[6], TEMP[3], IMM[1].xxxx, TEMP[6]\n9: ADD OUT[0], TEMP[6], TEMP[4]\n10: MOV OUT[1], TEMP[5]\n"), 1e-6f},
    {"cmp ssg", VS("0: CMP TEMP[0], IN[0], IN[1], IN[2]\n1: SSG TEMP[1], IN[3]\n2: ADD OUT[0], TEMP[0], TEMP[1]\n3: CMP OUT[1], -IN[0], IN[2], IN[3]\n"), 0},
    {"scalar functions", VS("0: RCP TEMP[0], IN[0].yyyy\n1: RSQ TEMP[1], IN[1].zzzz\n2: SQRT TEMP[2].xy, IN[2].wwww\n3: EX2 TEMP[3], IN[3].xxxx\n4: LG2 TEMP[4], IN[0].wwww\n5: ADD TEMP[5], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[5], TEMP[2]\n7: ADD OUT[0], TEMP[5], TEMP[3]\n8: MOV OUT[1], TEMP[4]\n"), 2e-6f},
    {"pow sin cos", VS("0: ABS TEMP[0], IN[0]\n1: POW TEMP[1], TEMP[0].xxxx, IN[1].yyyy\n2: SIN TEMP[2], IN[2].zzzz\n3: COS TEMP[3], IN[3].wwww\n4: ADD OUT[0], TEMP[1], TEMP[2]\n5: MOV OUT[1], TEMP[3]\n"), 2e-5f, true},
    {"dot cross", VS("0: DP2 TEMP[0], IN[0], IN[1]\n1: DP3 TEMP[1], IN[1], IN[2]\n2: DP4 TEMP[2], IN[2], IN[3]\n3: XPD TEMP[3], IN[0], IN[3]\n4: ADD TEMP[4], TEMP[0], TEMP[1]\n5: ADD OUT[0], TEMP[4], TEMP[2]\n6: MOV OUT[1], TEMP[3]\n"), 1e-5f},
    {"swizzles and write masks", VS("0: MOV TEMP[0].xz, IN[0].wzyx\n1: MOV TEMP[0].yw, IN[1].zzxy\n2: ADD TEMP[1].xyw, TEMP[0].yxwz, IN[2].xxyy\n3: MUL OUT[0].zx, TEMP[1], IN[3].wwww\n4: MOV OUT[0].yw, TEMP[0]\n5: MOV OUT[1], TEMP[1].wwxy\n"), 0},
    {"source modifiers", VS("0: ADD TEMP[0], -IN[0], |IN[1]|\n1: MUL TEMP[1], -|IN[2]|, IN[3]\n2: MAD TEMP[2], |IN[0]|, -IN[1], -IN[2]\n3: ADD OUT[0], TEMP[0], TEMP[1]\n4: ADD OUT[1], TEMP[2], -TEMP[0]\n"), 0},
    {"destination is a source", VS("0: MOV TEMP[0], IN[0]\n1: MOV TEMP[0], TEMP[0].wzyx\n2: ADD TEMP[0], TEMP[0], TEMP[0].yxwz\n3: MUL TEMP[0].xy, TEMP[0].yxzw, TEMP[0].xyzw\n4: MOV OUT[0], TEMP[0]\n5: MOV TEMP[1], TEMP[0].wzyx\n6: MOV TEMP[1].xy, TEMP[1].yxzw\n7: MOV OUT[1], TEMP[1]\n"), 0},
    {"saturate", VS("0: ADD_SAT TEMP[0], IN[0], IN[1]\n1: MUL_SAT TEMP[1], IN[2], IMM[0].yyyy\n2: MAD_SAT OUT[0], IN[0], IN[1], IN[2]\n3: ADD OUT[1], TEMP[0], TEMP[1]\n"), 0},
    {"constants and literals", VS("0: ADD TEMP[0], CONST[0], CONST[1]\n1: MAD TEMP[1], CONST[2], CONST[3], CONST[4]\n2: MUL TEMP[2], CONST[2], IN[0]\n3: ADD TEMP[3], IN[1], IMM[1].yyyy\n4: MAD TEMP[4], CONST[5], IMM[1].xxxx, IMM[1].wwww\n5: ADD OUT[0], TEMP[0], TEMP[1]\n6: ADD TEMP[5], TEMP[2], TEMP[3]\n7: ADD OUT[1], TEMP[5], TEMP[4]\n"), 1e-6f},
    {"one scalar per instruction", VS("0: MAD TEMP[0], CONST[0].xxxx, CONST[1].yyyy, CONST[2].zzzz\n1: MAD TEMP[1], CONST[0].xxxx, IMM[1].xxxx, IMM[1].zzzz\n2: CMP TEMP[2], CONST[3], CONST[4], IN[0]\n3: LRP TEMP[3], CONST[0], CONST[1], CONST[2]\n4: ADD OUT[0], TEMP[0], TEMP[1]\n5: ADD OUT[1], TEMP[2], TEMP[3]\n"), 1e-5f},
    {"float masks selected", VS("0: FSLT TEMP[0], IN[0], IN[1]\n1: FSGE TEMP[1], IN[0], IN[1]\n2: FSEQ TEMP[2], IN[2], IN[2]\n3: FSNE TEMP[3], IN[2], IN[3]\n4: UCMP TEMP[4], TEMP[0], IN[2], IN[3]\n5: UCMP TEMP[5], TEMP[1], IN[2], IN[3]\n6: AND TEMP[6], TEMP[2], IN[0]\n7: AND TEMP[7], TEMP[3], IN[1]\n8: ADD TEMP[4], TEMP[4], TEMP[5]\n9: ADD OUT[0], TEMP[4], TEMP[6]\n10: MOV OUT[1], TEMP[7]\n"), 0},
    {"integer arithmetic", VS("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[1], TEMP[0]\n2: MUL TEMP[2], IN[1], IMM[1].zzzz\n3: F2I TEMP[2], TEMP[2]\n4: UADD TEMP[3], TEMP[1], TEMP[2]\n5: UMUL TEMP[4], TEMP[1], TEMP[2]\n6: UMAD TEMP[5], TEMP[1], TEMP[2], TEMP[3]\n7: UMUL_HI TEMP[6], TEMP[1], TEMP[5]\n8: I2F TEMP[3], TEMP[3]\n9: I2F TEMP[4], TEMP[4]\n10: I2F TEMP[5], TEMP[5]\n11: I2F TEMP[6], TEMP[6]\n12: ADD TEMP[3], TEMP[3], TEMP[4]\n13: ADD OUT[0], TEMP[3], TEMP[5]\n14: MOV OUT[1], TEMP[6]\n"), 0},
    {"unsigned and min max", VS("0: ABS TEMP[0], IN[0]\n1: MUL TEMP[0], TEMP[0], IMM[1].zzzz\n2: F2U TEMP[1], TEMP[0]\n3: MUL TEMP[2], IN[1], IMM[1].zzzz\n4: F2I TEMP[2], TEMP[2]\n5: UMAX TEMP[3], TEMP[1], TEMP[2]\n6: UMIN TEMP[4], TEMP[1], TEMP[2]\n7: IMAX TEMP[5], TEMP[1], TEMP[2]\n8: IMIN TEMP[6], TEMP[1], TEMP[2]\n9: U2F TEMP[3], TEMP[3]\n10: U2F TEMP[4], TEMP[4]\n11: I2F TEMP[5], TEMP[5]\n12: I2F TEMP[6], TEMP[6]\n13: ADD TEMP[3], TEMP[3], TEMP[4]\n14: ADD OUT[0], TEMP[3], TEMP[5]\n15: MOV OUT[1], TEMP[6]\n"), 0},
    {"bitwise and shifts", VS("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: MUL TEMP[1], IN[1], IMM[1].zzzz\n3: F2I TEMP[1], TEMP[1]\n4: OR TEMP[2], TEMP[0], TEMP[1]\n5: XOR TEMP[3], TEMP[0], TEMP[1]\n6: NOT TEMP[4], TEMP[0]\n7: SHL TEMP[5], TEMP[0], IMM[2].xxxx\n8: USHR TEMP[6], TEMP[1], IMM[2].yyyy\n9: ISHR TEMP[7], TEMP[1], IMM[2].yyyy\n10: AND TEMP[5], TEMP[5], IMM[2].zzzz\n11: I2F TEMP[2], TEMP[2]\n12: I2F TEMP[3], TEMP[3]\n13: I2F TEMP[4], TEMP[4]\n14: I2F TEMP[5], TEMP[5]\n15: U2F TEMP[6], TEMP[6]\n16: I2F TEMP[7], TEMP[7]\n17: ADD TEMP[2], TEMP[2], TEMP[3]\n18: ADD TEMP[2], TEMP[2], TEMP[4]\n19: ADD OUT[0], TEMP[2], TEMP[5]\n20: ADD OUT[1], TEMP[6], TEMP[7]\n"), 0},
    {"integer comparisons and negation", VS("0: MUL TEMP[0], IN[0], IMM[1].zzzz\n1: F2I TEMP[0], TEMP[0]\n2: MUL TEMP[1], IN[1], IMM[1].zzzz\n3: F2I TEMP[1], TEMP[1]\n4: USEQ TEMP[2], TEMP[0], TEMP[0]\n5: USNE TEMP[3], TEMP[0], TEMP[1]\n6: USLT TEMP[4], TEMP[0], TEMP[1]\n7: USGE TEMP[5], TEMP[0], TEMP[1]\n8: ISLT TEMP[6], TEMP[0], TEMP[1]\n9: ISGE TEMP[7], TEMP[0], TEMP[1]\n10: AND TEMP[2], TEMP[2], IMM[1].xxxx\n11: AND TEMP[3], TEMP[3], IMM[1].yyyy\n12: AND TEMP[4], TEMP[4], IMM[1].wwww\n13: AND TEMP[5], TEMP[5], IMM[0].yyyy\n14: AND TEMP[6], TEMP[6], IN[2]\n15: AND TEMP[7], TEMP[7], IN[3]\n16: ADD TEMP[2], TEMP[2], TEMP[3]\n17: ADD TEMP[2], TEMP[2], TEMP[4]\n18: ADD OUT[0], TEMP[2], TEMP[5]\n19: INEG TEMP[0], TEMP[0]\n20: I2F TEMP[0], TEMP[0]\n21: ADD TEMP[6], TEMP[6], TEMP[0]\n22: ADD OUT[1], TEMP[6], TEMP[7]\n"), 0},
    {"if else", VS("0: MOV TEMP[1], IN[2]\n1: SLT TEMP[0], IN[0], IN[1]\n2: IF TEMP[0].xxxx\n3: ADD TEMP[1], IN[2], IN[3]\n4: ELSE\n5: SGE TEMP[2], IN[2], IN[3]\n6: IF TEMP[2].yyyy\n7: MUL TEMP[1], IN[2], IN[3]\n8: ENDIF\n9: ENDIF\n10: MOV OUT[0], TEMP[1]\n11: MOV OUT[1], IN[0]\n"), 0},
    {"if on a mask", VS("0: FSLT TEMP[0], IN[0], IN[1]\n1: MOV TEMP[1], IN[2]\n2: UIF TEMP[0].xxxx\n3: ADD TEMP[1], IN[2], IN[3]\n4: ELSE\n5: FSGE TEMP[2], IN[2], IN[3]\n6: UIF TEMP[2].yyyy\n7: MUL TEMP[1], IN[2], IN[3]\n8: ENDIF\n9: ENDIF\n10: MOV OUT[0], TEMP[1]\n11: MOV OUT[1], IN[0]\n"), 0},
    {"many parameters",
     "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\nDCL OUT[4], GENERIC[3]\nDCL OUT[5], COLOR\n"
     "0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: ADD OUT[2], IN[0], IN[1]\n3: MUL OUT[3], IN[0], IN[1]\n4: SUB OUT[4], IN[0], IN[1]\n5: MOV OUT[5], IN[1].wzyx\n6: END\n", 0},
};

const Case kFragmentCases[] = {
    {"colour from inputs", FS("0: MUL TEMP[0], IN[0], IN[1]\n1: ADD OUT[0], TEMP[0], CONST[0]\n"), 1e-6f},
    {"texture", FS("0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], IN[1]\n"), 1e-6f},
    {"two textures bias lod", FS("0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MOV TEMP[2], IN[1]\n2: MOV TEMP[2].w, IMM[0].xxxx\n3: TXB TEMP[1], TEMP[2], SAMP[1], 2D\n4: TXL TEMP[3], TEMP[2], SAMP[0], 2D\n5: ADD TEMP[0], TEMP[0], TEMP[1]\n6: ADD OUT[0], TEMP[0], TEMP[3]\n"), 1e-6f},
    {"kill", FS("0: SUB TEMP[0], IN[0], IMM[0].xxxx\n1: KILL_IF TEMP[0].xyxy\n2: MOV OUT[0], IN[1]\n"), 1e-6f},
    {"kill under if", FS("0: SLT TEMP[0], IN[0].xxxx, IN[1].yyyy\n1: IF TEMP[0].xxxx\n2: KILL\n3: ENDIF\n4: MOV OUT[0], IN[0]\n"), 1e-6f},
    {"texture after kill", FS("0: SUB TEMP[0], IN[1], IMM[0].xxxx\n1: KILL_IF TEMP[0].xxxx\n2: TEX TEMP[1], IN[0], SAMP[0], 2D\n3: MOV OUT[0], TEMP[1]\n"), 1e-6f},
    {"3D texture", FS_TARGET("3D", "0: TEX OUT[0], IN[0], SAMP[0], 3D\n"), 1e-6f},
    {"2D array texture", FS_TARGET("2D_ARRAY", "0: TEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n"), 1e-6f},
    {"cube texture", FS_TARGET("CUBE", "0: TEX OUT[0], IN[0], SAMP[0], CUBE\n"), 1e-5f},
    {"flat input",
     "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\n0: ADD OUT[0], IN[0], IN[1]\n1: END\n", 1e-6f},
    {"two colours",
     "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\n0: MOV OUT[0], IN[0]\n1: MUL OUT[1], IN[0], IN[0]\n2: END\n", 1e-6f},
};

// Programs the reference compilers do not take (NEG, more than eight attributes or four samplers: the shared descriptor registers, the
// system values): compiled for every level and checked by the decoder only, and the GFX11 ones run.
const Case kLevelOnlyCases[] = {
    {"neg", VS("0: NEG TEMP[0], IN[0]\n1: MOV OUT[0], TEMP[0]\n2: NEG OUT[1], -IN[1]\n"), 0},
    {"ten attributes",
     "VERT\nDCL IN[0..9]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\n0: ADD TEMP[0], IN[0], IN[1]\n1: ADD TEMP[0], TEMP[0], IN[2]\n"
     "2: ADD TEMP[0], TEMP[0], IN[3]\n3: ADD TEMP[0], TEMP[0], IN[4]\n4: ADD TEMP[0], TEMP[0], IN[5]\n5: ADD TEMP[0], TEMP[0], IN[6]\n6: ADD TEMP[0], TEMP[0], IN[7]\n"
     "7: ADD TEMP[0], TEMP[0], IN[8]\n8: ADD OUT[1], TEMP[0], IN[9]\n9: MOV OUT[0], IN[0]\n10: END\n", 0},
    {"six samplers",
     "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0..5]\nDCL SVIEW[0..5], 2D, FLOAT\nDCL TEMP[0..1]\n0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
     "1: TEX TEMP[1], IN[0], SAMP[1], 2D\n2: ADD TEMP[0], TEMP[0], TEMP[1]\n3: TEX TEMP[1], IN[0], SAMP[2], 2D\n4: ADD TEMP[0], TEMP[0], TEMP[1]\n"
     "5: TEX TEMP[1], IN[0], SAMP[3], 2D\n6: ADD TEMP[0], TEMP[0], TEMP[1]\n7: TEX TEMP[1], IN[0], SAMP[4], 2D\n8: ADD TEMP[0], TEMP[0], TEMP[1]\n"
     "9: TEX TEMP[1], IN[0], SAMP[5], 2D\n10: ADD OUT[0], TEMP[0], TEMP[1]\n11: END\n", 0},
    {"1D and cube array",
     "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0..2]\nDCL SVIEW[0], 1D, FLOAT\nDCL SVIEW[1], 1D_ARRAY, FLOAT\nDCL SVIEW[2], CUBE_ARRAY, FLOAT\nDCL TEMP[0..1]\n"
     "0: TEX TEMP[0], IN[0], SAMP[0], 1D\n1: TEX TEMP[1], IN[0], SAMP[1], 1D_ARRAY\n2: ADD TEMP[0], TEMP[0], TEMP[1]\n3: TEX TEMP[1], IN[0], SAMP[2], CUBE_ARRAY\n"
     "4: ADD OUT[0], TEMP[0], TEMP[1]\n5: END\n", 0},
    {"no colour", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL TEMP[0]\n0: KILL_IF IN[0].xxxx\n1: END\n", 0},
};

void test_differential() {
  uint32_t compared8 = 0, compared11 = 0;
  uint32_t skipped8 = 0;
  for (const Case& c : kVertexCases) {
    if (c.no_gfx8_run) ++skipped8;
    else compared8 += diff_gfx8(c.name, c.text, c.tolerance) ? 1u : 0u;
    compared11 += diff_gfx11(c.name, c.text, c.tolerance) ? 1u : 0u;
  }
  for (const Case& c : kFragmentCases) {
    compared8 += diff_gfx8(c.name, c.text, c.tolerance) ? 1u : 0u;
    compared8 += diff_gfx8(c.name, c.text, c.tolerance, 0x7BEDF7DE7BEDF7DEull) ? 1u : 0u;
    compared11 += diff_gfx11(c.name, c.text, c.tolerance) ? 1u : 0u;
    compared11 += diff_gfx11(c.name, c.text, c.tolerance, 0x7BEDF7DEu) ? 1u : 0u;
  }
  // NGG waves of other shapes: no primitives, no vertices, a full wave, the first wave of the subgroup
  const Ngg shapes[] = {{29, 0, 1, 3}, {0, 11, 2, 5}, {32, 32, 0, 0}, {8, 3, 0, 9}};
  for (const Ngg& n : shapes) compared11 += diff_gfx11("ngg shape", kVertexCases[0].text, 0, ~0u, n) ? 1u : 0u;
  // FS_COLOR0_WRITES_ALL_CBUFS
  compared11 += diff_gfx11("colour broadcast",
                           "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", 0,
                           ~0u, Ngg(), 3)
                    ? 1u
                    : 0u;
  // (every case of the corpus is one both reference compilers take: none may have been skipped)
  CHECK(compared8 + skipped8 == sizeof kVertexCases / sizeof kVertexCases[0] + 2 * (sizeof kFragmentCases / sizeof kFragmentCases[0]));
  CHECK(compared11 == sizeof kVertexCases / sizeof kVertexCases[0] + 2 * (sizeof kFragmentCases / sizeof kFragmentCases[0]) + 5);
}

// Runs the unit's GFX11 (and GFX11.5: the same encodings, with the export-priority sequence) code of a program on the RDNA3 emulator
// alone: it must end (no missing wait, no hazard, no bad instruction) and export what the program says.
void run_alone(const Case& c, GfxLevel l) {
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  if (!parse(alloc, c.name, c.text, sh)) return;
  List<uint32_t> own(alloc);
  TgsiProgramInfo info;
  if (!compile_own(alloc, level(l), sh, own, &info)) {
    printf("FAILED %s: did not compile for the emulator run\n", c.name);
    ++g_failed;
    return;
  }
  std::vector<uint32_t> words(own.view().begin(), own.view().end());
  drop_sendmsg(level(l), words);
  RdnaEnv env;
  char label[160];
  snprintf(label, sizeof label, "%s (level %u, alone)", c.name, static_cast<unsigned>(l));
  if (!run_rdna(label, ArrayView<const uint32_t>(words.data(), words.size()), sh.fragment, true, info.param_exports, ~0u, Ngg(), env)) return;
  if (sh.fragment) {
    CHECK(env.exports.size() == (info.color_outputs == 0 ? 1u : info.color_outputs + (info.writes_depth ? 1u : 0u)));
  } else {
    CHECK(env.exports.size() == 2);                                   // the primitive and the position
    CHECK(env.ring.size() == 32u * 4u * info.param_exports);          // 29 vertex lanes rounded up to 32, four channels a parameter
  }
}

void test_alone() {
  for (const GfxLevel l : {GfxLevel::Gfx11, GfxLevel::Gfx11_5}) {
    for (const Case& c : kVertexCases) run_alone(c, l);
    for (const Case& c : kFragmentCases) run_alone(c, l);
    for (const Case& c : kLevelOnlyCases) run_alone(c, l);
  }
}

// ---------------------------------------------------------------- every level

// The formats the code of a level uses, from the unit's decoder.
struct Census {
  uint32_t vintrp = 0, ldsdir = 0, vinterp = 0, waitcnt = 0, wait_new = 0, setprio = 0, sendmsg = 0, mimg = 0, exports = 0, depctr = 0;
  bool decoded = true, branch_3f = false;
};

Census census(const IsaTarget& t, ArrayView<const uint32_t> code) {
  Census c;
  size_t at = 0;
  while (at < code.size()) {
    DecodedInstruction d;
    if (decode_instruction(t, code.subview(at), &d) != DecodeStatus::Ok || d.dwords == 0) {
      c.decoded = false;
      break;
    }
    const char* n = d.name;
    if (d.format == Format::Vintrp) ++c.vintrp;
    if (d.format == Format::Ldsdir) ++c.ldsdir;
    if (d.format == Format::Vinterp) ++c.vinterp;
    if (d.format == Format::Mimg) ++c.mimg;
    if (strncmp(n, "exp", 3) == 0) ++c.exports;
    if (strcmp(n, "s_waitcnt") == 0) ++c.waitcnt;
    if (strncmp(n, "s_wait_", 7) == 0) ++c.wait_new;
    if (strcmp(n, "s_setprio") == 0) ++c.setprio;
    if (strcmp(n, "s_sendmsg") == 0) ++c.sendmsg;
    if (strcmp(n, "s_waitcnt_depctr") == 0) ++c.depctr;
    if (d.format == Format::Sopp && strncmp(n, "s_cbranch", 9) == 0 && (code[at] & 0xFFFFu) == 0x3F) c.branch_3f = true;
    if (d.format == Format::Sopp && strcmp(n, "s_branch") == 0 && (code[at] & 0xFFFFu) == 0x3F) c.branch_3f = true;
    at += d.dwords;
  }
  return c;
}

void test_levels() {
  const GfxLevel served[] = {GfxLevel::Gfx6,  GfxLevel::Gfx7,    GfxLevel::Gfx8,    GfxLevel::Gfx9, GfxLevel::Gfx10,
                             GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx11_7, GfxLevel::Gfx12};
  for (const GfxLevel l : served) {
    const IsaTarget t = level(l);
    CHECK(tgsi_compiler_serves(t));
    const bool legacy = tgsi_abi_for(t) == TgsiAbi::Legacy;
    CHECK(legacy == below(t, GfxLevel::Gfx11));
    uint32_t compiled = 0;
    auto one = [&](const Case& c) {
      TestAllocator alloc;
      gcn::TgsiShader sh(alloc);
      if (!parse(alloc, c.name, c.text, sh)) return;
      List<uint32_t> code(alloc);
      TgsiProgramInfo info;
      if (!compile_own(alloc, t, sh, code, &info)) {
        printf("FAILED %s on GFX level %u: did not compile\n", c.name, static_cast<unsigned>(l));
        ++g_failed;
        return;
      }
      ++compiled;
      const CodeCheck check = validate_code(t, code.view());
      if (check.status != DecodeStatus::Ok) {
        printf("FAILED %s on GFX level %u: the decoder refuses dword %u (%s)\n", c.name, static_cast<unsigned>(l), check.error_at,
               decode_status_name(check.status));
        ++g_failed;
        return;
      }
      const Census k = census(t, code.view());
      CHECK(k.decoded);
      CHECK(info.wave_size == (legacy ? 64u : 32u));
      CHECK(info.abi == (legacy ? TgsiAbi::Legacy : TgsiAbi::Ngg));
      CHECK(info.vgprs <= 256 && info.sgprs <= 106);
      CHECK(k.exports >= 1);
      if (sh.fragment) {
        // interpolation: VINTRP up to GFX10.3, LDSDIR + VINTERP from GFX11 (6.4)
        if (sh.inputs != 0) CHECK(legacy ? (k.vintrp != 0 && k.ldsdir == 0) : (k.vintrp == 0 && k.ldsdir != 0 && k.vinterp != 0));
        CHECK(k.sendmsg == 0);
      } else {
        CHECK(k.sendmsg == (legacy ? 0u : 1u));   // GS_ALLOC_REQ on the NGG levels
      }
      // GFX12: the split counters only (5.5)
      if (at_least(t, GfxLevel::Gfx12)) CHECK(k.waitcnt == 0);
      else CHECK(k.wait_new == 0);
      // GFX11.5: the export priority sequence around the exports (16)
      if (l == GfxLevel::Gfx11_5) CHECK(k.setprio >= 3);
      else CHECK(k.setprio == 0);
      if (l == GfxLevel::Gfx10 || l == GfxLevel::Gfx10_3) CHECK(!k.branch_3f);
      CHECK(info.instructions != 0);
    };
    for (const Case& c : kVertexCases) one(c);
    for (const Case& c : kFragmentCases) one(c);
    for (const Case& c : kLevelOnlyCases) one(c);
    CHECK(compiled == sizeof kVertexCases / sizeof kVertexCases[0] + sizeof kFragmentCases / sizeof kFragmentCases[0] +
                          sizeof kLevelOnlyCases / sizeof kLevelOnlyCases[0]);
  }
}

// The facts the program info reports.
void test_info() {
  TestAllocator alloc;
  {
    gcn::TgsiShader sh(alloc);
    CHECK(parse(alloc, "info vs", kVertexCases[22].text, sh));
    for (const GfxLevel l : {GfxLevel::Gfx9, GfxLevel::Gfx12}) {
      List<uint32_t> code(alloc);
      TgsiProgramInfo info;
      CHECK(compile_own(alloc, level(l), sh, code, &info));
      CHECK(info.param_exports == 5);   // GENERIC[0..3] and COLOR: every output but the position
      CHECK(info.output_param[0] == 0xFF && info.output_param[1] == 0 && info.output_param[5] == 4);
      CHECK(info.attributes_used == 3);
      CHECK(info.gs_alloc_req == (l == GfxLevel::Gfx12));
      CHECK(info.user_sgprs == (l == GfxLevel::Gfx12 ? tgsi_abi::kNggVsUserSgprs : tgsi_abi::kLegacyUserSgprs));
    }
  }
  {
    gcn::TgsiShader sh(alloc);
    CHECK(parse(alloc, "info fs", kFragmentCases[3].text, sh));
    List<uint32_t> code(alloc);
    TgsiProgramInfo info;
    CHECK(compile_own(alloc, level(GfxLevel::Gfx10_3), sh, code, &info));
    CHECK(info.kills && info.fragment && info.ps_inputs == 2);
    CHECK(info.ps_input_ena == tgsi_abi::kPsInputPerspCenter);
    CHECK(info.col_format == static_cast<uint32_t>(SpiExportFormat::Abgr32));
    CHECK(info.color_outputs == 1 && !info.writes_depth);
    CHECK(info.waits_inserted == 0 || info.waits_inserted < info.instructions);
  }
  {
    // position, face, depth output, the system-value vertex inputs
    gcn::TgsiShader sh(alloc);
    CHECK(parse(alloc, "fs sysvals",
                "FRAG\nDCL IN[0], POSITION, LINEAR\nDCL IN[1], FACE, CONSTANT\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\n"
                "0: MUL OUT[0], IN[0], IN[1].xxxx\n1: MOV OUT[1], IN[0]\n2: END\n",
                sh));
    for (const GfxLevel l : {GfxLevel::Gfx7, GfxLevel::Gfx11_7}) {
      List<uint32_t> code(alloc);
      TgsiProgramInfo info;
      CHECK(compile_own(alloc, level(l), sh, code, &info));
      CHECK(info.writes_depth && info.z_format == static_cast<uint32_t>(SpiExportFormat::R32));
      CHECK((info.ps_input_ena & tgsi_abi::kPsInputFrontFace) != 0 && (info.ps_input_ena & tgsi_abi::kPsInputPosW) != 0);
      CHECK(info.ps_inputs == 0);
      CHECK(validate_code(level(l), code.view()).status == DecodeStatus::Ok);
    }
    gcn::TgsiShader vs(alloc);
    CHECK(parse(alloc, "vs sysvals", "VERT\nDCL IN[0]\nDCL IN[1], VERTEXID\nDCL IN[2], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: U2F OUT[1], IN[1]\n2: U2F OUT[1].y, IN[2]\n3: END\n", vs));
    for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx10, GfxLevel::Gfx11, GfxLevel::Gfx12}) {
      List<uint32_t> code(alloc);
      TgsiProgramInfo info;
      CHECK(compile_own(alloc, level(l), vs, code, &info));
      CHECK(info.attributes_used == 1);
      CHECK(info.vgpr_comp_cnt != 0);
      CHECK(validate_code(level(l), code.view()).status == DecodeStatus::Ok);
    }
  }
}

// Running the GFX8 sysval pixel shader: front face +1, back face -1, w = 1 / w.
void test_sysvals_run() {
  TestAllocator alloc;
  gcn::TgsiShader sh(alloc);
  if (!parse(alloc, "face run",
             "FRAG\nDCL IN[0], POSITION, LINEAR\nDCL IN[1], FACE, CONSTANT\nDCL OUT[0], COLOR\n0: MOV OUT[0].xyz, IN[0]\n1: MOV OUT[0].w, IN[1].xxxx\n2: END\n",
             sh))
    return;
  List<uint32_t> code(alloc);
  TgsiProgramInfo info;
  CHECK(compile_own(alloc, level(GfxLevel::Gfx8), sh, code, &info));
  GcnEnv env;
  fill_gcn(env, 1);
  gcn::Wave w;
  w.reset(64);
  // v0, v1 the barycentrics (not used), v2..v5 the position, v6 the face
  for (uint32_t lane = 0; lane < 64; ++lane) {
    w.set_vgpr_f(2, lane, static_cast<float>(lane));
    w.set_vgpr_f(3, lane, 2.0f);
    w.set_vgpr_f(4, lane, 0.25f);
    w.set_vgpr_f(5, lane, 4.0f);
    w.set_vgpr_f(6, lane, (lane & 1) ? -1.0f : 1.0f);
  }
  CHECK(w.run(code.view(), env, 10000) == gcn::Status::Done);
  CHECK(env.exports.size() == 1);
  if (env.exports.size() == 1) {
    const Export& e = env.exports[0];
    CHECK(e.target == 0 && e.done && e.lanes == ~0ull);
    for (uint32_t lane = 0; lane < 64; ++lane) {
      CHECK(bits_f(e.values[lane * 4 + 0]) == static_cast<float>(lane));
      CHECK(bits_f(e.values[lane * 4 + 2]) == 0.25f);
      CHECK(bits_f(e.values[lane * 4 + 3]) == ((lane & 1) ? -1.0f : 1.0f));
    }
  }
}

// ---------------------------------------------------------------- refusals and failures

void test_refusals() {
  TestAllocator alloc;
  gcn::TgsiShader vs(alloc);
  CHECK(parse(alloc, "refusal", kVertexCases[0].text, vs));
  List<uint32_t> code(alloc);
  TgsiProgramInfo info;
  TgsiCompileOptions o;
  // levels the compiler does not serve
  IsaTarget cdna = level(GfxLevel::Gfx9);
  cdna.cdna = Cdna::Gfx942;
  for (const IsaTarget& t : {level(GfxLevel::Gfx12_5), level(GfxLevel::Gfx13), cdna}) {
    CHECK(!tgsi_compiler_serves(t));
    const TgsiCompileResult r = compile_tgsi_program(alloc, t, vs, o, code, &info);
    CHECK(r.status == TgsiCompileStatus::BadArgument && code.count() == 0 && strlen(r.message) > 0);
  }
  // colour target counts
  for (const uint32_t n : {0u, 9u}) {
    o.color_targets = n;
    CHECK(compile_tgsi_program(alloc, level(GfxLevel::Gfx11), vs, o, code, &info).status == TgsiCompileStatus::BadArgument);
  }
  o.color_targets = 1;
  const struct {
    const char* name;
    const char* text;
    TgsiCompileStatus status;
  } bad[] = {
      {"no position", "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n", TgsiCompileStatus::Unsupported},
      {"texture in a vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n",
       TgsiCompileStatus::Unsupported},
      {"kill in a vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: KILL\n1: MOV OUT[0], IN[0]\n2: END\n", TgsiCompileStatus::Unsupported},
      {"too deep", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: IF IN[0].xxxx\n1: IF IN[0].xxxx\n2: IF IN[0].xxxx\n3: IF IN[0].xxxx\n4: IF IN[0].xxxx\n5: IF IN[0].xxxx\n6: IF IN[0].xxxx\n7: IF IN[0].xxxx\n8: IF IN[0].xxxx\n9: ENDIF\n10: ENDIF\n11: ENDIF\n12: ENDIF\n13: ENDIF\n14: ENDIF\n15: ENDIF\n16: ENDIF\n17: ENDIF\n18: MOV OUT[0], IN[0]\n19: END\n",
       TgsiCompileStatus::Unsupported},
      {"colour gap", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[1]\n0: MOV OUT[0], IN[0]\n1: END\n", TgsiCompileStatus::Unsupported},
      {"cube array bias", FS_TARGET("CUBE_ARRAY", "0: TXB OUT[0], IN[0], SAMP[0], CUBE_ARRAY\n"), TgsiCompileStatus::Unsupported},
  };
  for (const auto& b : bad) {
    gcn::TgsiShader sh(alloc);
    const char* err = nullptr;
    uint32_t line = 0;
    if (!gcn::parse_tgsi(alloc, StringView(b.text), &sh, &err, &line)) continue;   // (the parser may refuse it first: also fine)
    for (const GfxLevel l : {GfxLevel::Gfx7, GfxLevel::Gfx12}) {
      const TgsiCompileResult r = compile_tgsi_program(alloc, level(l), sh, o, code, &info);
      if (r.status != b.status) {
        printf("FAILED refusal '%s' on level %u: status %u (%s)\n", b.name, static_cast<unsigned>(l), static_cast<unsigned>(r.status), r.message);
        ++g_failed;
      }
      CHECK(code.count() == 0);
    }
  }
  // too many registers: 32 temporaries all live and a vertex shader with 16 attributes and 16 constants on GFX6 (104 SGPRs)
  {
    gcn::TgsiShader sh(alloc);
    char text[8192];
    int n = snprintf(text, sizeof text, "VERT\n");
    for (int k = 0; k < 16; ++k) n += snprintf(text + n, sizeof text - n, "DCL IN[%d]\n", k);
    n += snprintf(text + n, sizeof text - n, "DCL OUT[0], POSITION\nDCL CONST[0..31]\nDCL TEMP[0]\n0: MOV TEMP[0], IN[0]\n");
    int line = 1;
    for (int k = 1; k < 16; ++k) n += snprintf(text + n, sizeof text - n, "%d: ADD TEMP[0], TEMP[0], IN[%d]\n", line++, k);
    for (int k = 0; k < 32; ++k) n += snprintf(text + n, sizeof text - n, "%d: ADD TEMP[0], TEMP[0], CONST[%d]\n", line++, k);
    snprintf(text + n, sizeof text - n, "%d: MOV OUT[0], TEMP[0]\n%d: END\n", line, line + 1);
    if (parse(alloc, "many sgprs", text, sh)) {
      // 32 constant rows (128 SGPRs) do not fit any level
      CHECK(compile_tgsi_program(alloc, level(GfxLevel::Gfx6), sh, o, code, &info).status == TgsiCompileStatus::TooLarge);
      CHECK(compile_tgsi_program(alloc, level(GfxLevel::Gfx12), sh, o, code, &info).status == TgsiCompileStatus::TooLarge);
    }
  }
}

// Allocation failure at every index: the compile fails cleanly (no leak, nothing in `code`), and succeeds once enough memory is there.
void test_out_of_memory() {
  for (const GfxLevel l : {GfxLevel::Gfx8, GfxLevel::Gfx10_3, GfxLevel::Gfx11_5, GfxLevel::Gfx12}) {
    for (const Case* c : {&kVertexCases[21], &kFragmentCases[5]}) {
      TestAllocator parse_alloc;
      gcn::TgsiShader sh(parse_alloc);
      if (!parse(parse_alloc, c->name, c->text, sh)) continue;
      bool succeeded = false;
      for (int64_t fail = 0; fail < 400 && !succeeded; ++fail) {
        TestAllocator alloc;
        {
          List<uint32_t> code(alloc);
          TgsiProgramInfo info;
          alloc.fail_after = fail;
          const TgsiCompileResult r = compile_tgsi_program(alloc, level(l), sh, TgsiCompileOptions(), code, &info);
          if (r.status == TgsiCompileStatus::Ok) {
            succeeded = true;
            CHECK(code.count() != 0);
          } else {
            CHECK(r.status == TgsiCompileStatus::OutOfMemory);
            CHECK(code.count() == 0);
          }
        }
        CHECK(alloc.live == 0);
      }
      CHECK(succeeded);
    }
  }
}

}  // namespace

int main() {
  test_differential();
  test_alone();
  test_levels();
  test_info();
  test_sysvals_run();
  test_refusals();
  test_out_of_memory();
  if (g_failed) {
    printf("AmdIsaCompilerTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdIsaCompilerTest: all passed\n");
  return 0;
}
