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

// The TGSI compiler of Evergreen and Cayman (AMD/EvergreenNorthernIslands/AmdEvergreenShaderBackend) against
// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.10: every instruction of the parsed form compiled for a VLIW5 chip with a vertex
// cache (Cypress), one without (Cedar) and the VLIW4 path (Cayman), run on the shader-core model (tests/FakeAmdEvergreenShaderCore.hpp)
// and compared with the TGSI meaning computed on the host; vertex fetches, interpolated, flat and position inputs, textures (2D,
// array, cube, bias and LOD), KILL / KILL_IF, IF / ELSE / ENDIF, constants, the exports of both stages and their metadata words,
// and every refusal.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenShaderCore.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using drivertest::DmaArena;
using drivertest::EvergreenShaderCore;
using gpu::ShaderError;
using hardware::amd_radeon::Family;
using Vec = EvergreenShaderCore::Vec;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

uint32_t fb(float f) { return EvergreenShaderCore::fbits(f); }
float bf(uint32_t u) { return EvergreenShaderCore::bitsf(u); }

struct Compiled {
  DmaArena arena;
  gpu::ShaderBinary binary{arena};
  ShaderError error = ShaderError::None;
  std::vector<uint32_t> words;
};

void compile(Compiled& c, const std::string& text, Family family, gpu::ShaderOptions options = {}) {
  const AmdEvergreenChip chip = chip_of(family);
  const AmdEvergreenShaderBackend backend(c.arena, chip);
  gpu::ShaderSource source;
  source.stage = text.rfind("FRAG", 0) == 0 ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text.c_str());
  c.error = backend.compile(source, options, c.binary);
  const ConstByteView v = c.binary.code.view();
  c.words.resize(v.size() / 4);
  for (size_t i = 0; i < c.words.size(); ++i)
    c.words[i] = uint32_t{v[4 * i]} | uint32_t{v[4 * i + 1]} << 8 | uint32_t{v[4 * i + 2]} << 16 | uint32_t{v[4 * i + 3]} << 24;
  if (c.error != ShaderError::None) printf("  compile: %s (line %u)\n", c.binary.message, c.binary.line);
}

ShaderError error_of(const std::string& text, Family family = Family::Cypress, gpu::ShaderOptions options = {}) {
  Compiled c;
  const AmdEvergreenChip chip = chip_of(family);
  const AmdEvergreenShaderBackend backend(c.arena, chip);
  gpu::ShaderSource source;
  source.stage = text.rfind("FRAG", 0) == 0 ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text.c_str());
  return backend.compile(source, options, c.binary);
}

bool report(const EvergreenShaderCore& core) {
  for (const std::string& n : core.notes) printf("  model: %s\n", n.c_str());
  return core.problems == 0;
}

// Runs a vertex program: IN[i] from vertex buffer i (vertex index = lane), constants; returns the core after the run.
bool run_vertex(const Compiled& c, bool cayman, const std::vector<std::vector<Vec>>& inputs, const std::vector<Vec>& consts,
                EvergreenShaderCore* core) {
  core->vertex_buffers = inputs;
  core->constants = {consts};
  for (uint32_t l = 0; l < EvergreenShaderCore::kLanes; ++l) {
    core->gpr0[l].v[0] = l;
    core->gpr0[l].v[3] = 7 + l;   // instance
  }
  (void)cayman;
  const bool ran = core->run(c.words);
  return report(*core) && ran;
}

const Family kFamilies[3] = {Family::Cypress, Family::Cedar, Family::Cayman};

// --- vertex arithmetic: OUT[1] = op(IN[0], IN[1], IN[2]) per lane, against the host.
struct Case {
  const char* op;
  uint32_t sources;
  std::function<void(const float* a, const float* b, const float* c, float* r)> f;
  float tolerance = 0.f;
};

void lanes_input(std::vector<std::vector<Vec>>& in) {
  static const float values[3][4][4] = {
      {{0.5f, -1.25f, 2.f, 3.5f}, {-0.75f, 0.f, 1.5f, -2.f}, {4.f, -3.f, 0.25f, 1.f}, {-6.f, 8.f, -0.5f, 0.125f}},
      {{1.5f, 2.f, -0.5f, 0.25f}, {3.f, -1.f, 2.5f, 4.f}, {-2.f, 0.5f, 0.75f, -1.5f}, {0.f, 1.f, -4.f, 2.f}},
      {{-1.f, 0.5f, 3.f, 2.f}, {0.25f, -2.5f, 1.f, 6.f}, {1.f, 1.f, -1.f, 0.5f}, {2.f, -3.f, 0.5f, -0.25f}}};
  in.assign(3, std::vector<Vec>(4));
  for (uint32_t i = 0; i < 3; ++i)
    for (uint32_t l = 0; l < 4; ++l) in[i][l] = EvergreenShaderCore::fvec(values[i][l][0], values[i][l][1], values[i][l][2], values[i][l][3]);
}

void float_arithmetic() {
  auto each = [](float (*g)(float, float, float)) {
    return [g](const float* a, const float* b, const float* c, float* r) {
      for (int k = 0; k < 4; ++k) r[k] = g(a[k], b[k], c[k]);
    };
  };
  auto dot = [](int n) {
    return [n](const float* a, const float* b, const float*, float* r) {
      float s = 0;
      for (int k = 0; k < n; ++k) s += a[k] * b[k];
      for (int k = 0; k < 4; ++k) r[k] = s;
    };
  };
  auto scalar = [](float (*g)(float, float)) {
    return [g](const float* a, const float* b, const float*, float* r) {
      for (int k = 0; k < 4; ++k) r[k] = g(a[0], b[0]);
    };
  };
  const std::vector<Case> cases = {
      {"MOV", 1, each([](float a, float, float) { return a; })},
      {"ABS", 1, each([](float a, float, float) { return fabsf(a); })},
      {"NEG", 1, each([](float a, float, float) { return -a; })},
      {"ADD", 2, each([](float a, float b, float) { return a + b; })},
      {"SUB", 2, each([](float a, float b, float) { return a - b; })},
      {"MUL", 2, each([](float a, float b, float) { return a * b; })},
      {"MAD", 3, each([](float a, float b, float c) { return a * b + c; })},
      {"MAX", 2, each([](float a, float b, float) { return a > b ? a : b; })},
      {"MIN", 2, each([](float a, float b, float) { return a < b ? a : b; })},
      {"FRC", 1, each([](float a, float, float) { return a - floorf(a); })},
      {"FLR", 1, each([](float a, float, float) { return floorf(a); })},
      {"CEIL", 1, each([](float a, float, float) { return ceilf(a); })},
      {"TRUNC", 1, each([](float a, float, float) { return truncf(a); })},
      {"ROUND", 1, each([](float a, float, float) { return nearbyintf(a); })},
      {"SEQ", 2, each([](float a, float b, float) { return a == b ? 1.f : 0.f; })},
      {"SNE", 2, each([](float a, float b, float) { return a != b ? 1.f : 0.f; })},
      {"SGE", 2, each([](float a, float b, float) { return a >= b ? 1.f : 0.f; })},
      {"SGT", 2, each([](float a, float b, float) { return a > b ? 1.f : 0.f; })},
      {"SLT", 2, each([](float a, float b, float) { return a < b ? 1.f : 0.f; })},
      {"SLE", 2, each([](float a, float b, float) { return a <= b ? 1.f : 0.f; })},
      {"CMP", 3, each([](float a, float b, float c) { return a < 0.f ? b : c; })},
      {"LRP", 3, each([](float a, float b, float c) { return a * (b - c) + c; }), 1e-5f},
      {"SSG", 1, each([](float a, float, float) { return a > 0.f ? 1.f : a < 0.f ? -1.f : 0.f; })},
      {"DP2", 2, dot(2)},
      {"DP3", 2, dot(3), 1e-5f},
      {"DP4", 2, dot(4), 1e-5f},
      {"XPD", 2, [](const float* a, const float* b, const float*, float* r) {
         r[0] = a[1] * b[2] - a[2] * b[1];
         r[1] = a[2] * b[0] - a[0] * b[2];
         r[2] = a[0] * b[1] - a[1] * b[0];
         r[3] = 1.f;
       }, 1e-5f},
      {"DIV", 2, each([](float a, float b, float) { return a / b; }), 1e-5f},
      {"RCP", 1, scalar([](float a, float) { return 1.f / a; })},
      {"RSQ", 1, scalar([](float a, float) { return 1.f / sqrtf(fabsf(a)); })},
      {"SQRT", 1, scalar([](float a, float) { return sqrtf(a); })},
      {"EX2", 1, scalar([](float a, float) { return exp2f(a); })},
      {"LG2", 1, scalar([](float a, float) { return log2f(a); })},
      {"POW", 2, scalar([](float a, float b) { return powf(a, b); }), 1e-4f},
      {"SIN", 1, scalar([](float a, float) { return sinf(a); }), 1e-4f},
      {"COS", 1, scalar([](float a, float) { return cosf(a); }), 1e-4f},
  };
  std::vector<std::vector<Vec>> in;
  lanes_input(in);
  for (const Family family : kFamilies) {
    const bool cayman = family == Family::Cayman;
    for (const Case& k : cases) {
      std::string text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\n";
      // Inputs for the scalar logarithms must be positive: take |IN| through a TEMP.
      const bool positive = !strcmp(k.op, "LG2") || !strcmp(k.op, "POW") || !strcmp(k.op, "SQRT");
      std::string a = positive ? "TEMP[0]" : "IN[0]";
      std::string body = positive ? "0: MOV TEMP[0], |IN[0]|\n" : "";
      body += std::string("1: ") + k.op + " OUT[1], " + a;
      if (k.sources > 1) body += ", IN[1]";
      if (k.sources > 2) body += ", IN[2]";
      body += "\n2: MOV OUT[0], IN[0]\n3: END\n";
      Compiled c;
      compile(c, text + body, family);
      if (c.error != ShaderError::None) {
        printf("FAILED: %s did not compile on family %u\n", k.op, static_cast<unsigned>(family));
        ++g_failed;
        continue;
      }
      EvergreenShaderCore core(cayman);
      const bool ok = run_vertex(c, cayman, in, {}, &core);
      if (!ok) {
        printf("FAILED: %s on family %u did not run cleanly\n", k.op, static_cast<unsigned>(family));
        ++g_failed;
        continue;
      }
      const EvergreenShaderCore::Export* e = core.find_export(2, 0);
      const EvergreenShaderCore::Export* pos = core.find_export(1, 60);
      CHECK(e != nullptr && pos != nullptr);
      if (!e || !pos) continue;
      for (uint32_t l = 0; l < 4; ++l) {
        float va[4], vb[4], vc[4], want[4];
        for (int q = 0; q < 4; ++q) {
          va[q] = bf(in[0][l].v[q]);
          if (positive) va[q] = fabsf(va[q]);
          vb[q] = bf(in[1][l].v[q]);
          vc[q] = bf(in[2][l].v[q]);
        }
        k.f(va, vb, vc, want);
        for (int q = 0; q < 4; ++q) {
          const float got = bf(e->lane[l].v[q]);
          const bool equal = got == want[q] || (got != got && want[q] != want[q]) ||
                             fabsf(got - want[q]) <= k.tolerance * (1.f + fabsf(want[q]));
          if (!equal) {
            printf("FAILED: %s family %u lane %u .%c: %.9g, expected %.9g\n", k.op, static_cast<unsigned>(family), l, "xyzw"[q], got,
                   want[q]);
            ++g_failed;
          }
        }
        CHECK(pos->lane[l].v[0] == in[0][l].v[0] && pos->lane[l].v[3] == in[0][l].v[3]);
      }
    }
  }
}

// --- integer operations on bit patterns.
void integer_arithmetic() {
  struct ICase {
    const char* op;
    uint32_t sources;
    uint32_t (*f)(uint32_t a, uint32_t b, uint32_t c);
  };
  const ICase cases[] = {
      {"UADD", 2, [](uint32_t a, uint32_t b, uint32_t) { return a + b; }},
      {"UMUL", 2, [](uint32_t a, uint32_t b, uint32_t) { return a * b; }},
      {"UMUL_HI", 2, [](uint32_t a, uint32_t b, uint32_t) { return uint32_t((uint64_t(a) * b) >> 32); }},
      {"UMAD", 3, [](uint32_t a, uint32_t b, uint32_t c) { return a * b + c; }},
      {"INEG", 1, [](uint32_t a, uint32_t, uint32_t) { return 0u - a; }},
      {"IMAX", 2, [](uint32_t a, uint32_t b, uint32_t) { return int32_t(a) > int32_t(b) ? a : b; }},
      {"IMIN", 2, [](uint32_t a, uint32_t b, uint32_t) { return int32_t(a) < int32_t(b) ? a : b; }},
      {"UMAX", 2, [](uint32_t a, uint32_t b, uint32_t) { return a > b ? a : b; }},
      {"UMIN", 2, [](uint32_t a, uint32_t b, uint32_t) { return a < b ? a : b; }},
      {"AND", 2, [](uint32_t a, uint32_t b, uint32_t) { return a & b; }},
      {"OR", 2, [](uint32_t a, uint32_t b, uint32_t) { return a | b; }},
      {"XOR", 2, [](uint32_t a, uint32_t b, uint32_t) { return a ^ b; }},
      {"NOT", 1, [](uint32_t a, uint32_t, uint32_t) { return ~a; }},
      {"SHL", 2, [](uint32_t a, uint32_t b, uint32_t) { return a << (b & 31); }},
      {"USHR", 2, [](uint32_t a, uint32_t b, uint32_t) { return a >> (b & 31); }},
      {"ISHR", 2, [](uint32_t a, uint32_t b, uint32_t) { return uint32_t(int32_t(a) >> (b & 31)); }},
      {"USEQ", 2, [](uint32_t a, uint32_t b, uint32_t) { return a == b ? ~0u : 0u; }},
      {"USNE", 2, [](uint32_t a, uint32_t b, uint32_t) { return a != b ? ~0u : 0u; }},
      {"USLT", 2, [](uint32_t a, uint32_t b, uint32_t) { return a < b ? ~0u : 0u; }},
      {"USGE", 2, [](uint32_t a, uint32_t b, uint32_t) { return a >= b ? ~0u : 0u; }},
      {"ISLT", 2, [](uint32_t a, uint32_t b, uint32_t) { return int32_t(a) < int32_t(b) ? ~0u : 0u; }},
      {"ISGE", 2, [](uint32_t a, uint32_t b, uint32_t) { return int32_t(a) >= int32_t(b) ? ~0u : 0u; }},
      {"UCMP", 3, [](uint32_t a, uint32_t b, uint32_t c) { return a != 0 ? b : c; }},
      {"I2F", 1, [](uint32_t a, uint32_t, uint32_t) { return fb(float(int32_t(a))); }},
      {"U2F", 1, [](uint32_t a, uint32_t, uint32_t) { return fb(float(a)); }},
  };
  std::vector<std::vector<Vec>> in(3, std::vector<Vec>(4));
  const uint32_t vals[3][4][4] = {{{5, 0xFFFFFFF0u, 0x80000000u, 7}, {0, 3, 100, 0x12345678u}, {9, 9, 1, 2}, {0xFFFFFFFFu, 31, 4, 65536}},
                                  {{3, 2, 1, 7}, {5, 3, 4, 0x9ABCDEF0u}, {9, 0, 33, 1}, {1, 1, 0xFFFFFFFFu, 3}},
                                  {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}, {13, 14, 15, 16}}};
  for (uint32_t i = 0; i < 3; ++i)
    for (uint32_t l = 0; l < 4; ++l)
      for (uint32_t q = 0; q < 4; ++q) in[i][l].v[q] = vals[i][l][q];
  for (const Family family : kFamilies) {
    const bool cayman = family == Family::Cayman;
    for (const ICase& k : cases) {
      std::string text = std::string("VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n0: ") + k.op +
                         " OUT[1], IN[0]";
      if (k.sources > 1) text += ", IN[1]";
      if (k.sources > 2) text += ", IN[2]";
      text += "\n1: MOV OUT[0], IN[0]\n2: END\n";
      Compiled c;
      compile(c, text, family);
      CHECK(c.error == ShaderError::None);
      if (c.error != ShaderError::None) continue;
      EvergreenShaderCore core(cayman);
      if (!run_vertex(c, cayman, in, {}, &core)) {
        printf("FAILED: %s on family %u did not run cleanly\n", k.op, static_cast<unsigned>(family));
        ++g_failed;
        continue;
      }
      const EvergreenShaderCore::Export* e = core.find_export(2, 0);
      CHECK(e != nullptr);
      if (!e) continue;
      for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t q = 0; q < 4; ++q) {
          const uint32_t want = k.f(in[0][l].v[q], in[1][l].v[q], in[2][l].v[q]);
          if (e->lane[l].v[q] != want) {
            printf("FAILED: %s family %u lane %u .%c: 0x%08X, expected 0x%08X\n", k.op, static_cast<unsigned>(family), l, "xyzw"[q],
                   e->lane[l].v[q], want);
            ++g_failed;
          }
        }
    }
    // Conversions and float masks from float inputs; integer source modifiers (-x is 0 - x, |x| the integer absolute value).
    std::vector<std::vector<Vec>> fin(2, std::vector<Vec>(4));
    for (uint32_t l = 0; l < 4; ++l) {
      fin[0][l] = EvergreenShaderCore::fvec(2.75f, -2.75f, 0.5f + float(l), -7.5f);
      fin[1][l] = EvergreenShaderCore::fvec(2.75f, 1.f, 0.5f, -8.f);
    }
    Compiled c;
    compile(c,
            "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\n"
            "DCL OUT[4], GENERIC[3]\nDCL OUT[5], GENERIC[4]\nDCL OUT[6], GENERIC[5]\nDCL TEMP[0]\n"
            "0: F2I OUT[1], IN[0]\n1: F2U TEMP[0], |IN[0]|\n2: MOV OUT[2], TEMP[0]\n3: FSEQ OUT[3], IN[0], IN[1]\n"
            "4: FSLT OUT[4].xy, IN[0], IN[1]\n5: FSGE OUT[4].zw, IN[0], IN[1]\n6: F2I TEMP[0], IN[0]\n7: UADD OUT[5], -TEMP[0], |TEMP[0]|\n"
            "8: FSNE OUT[6], IN[0], IN[1]\n9: MOV OUT[0], IN[0]\n10: END\n",
            family);
    CHECK(c.error == ShaderError::None);
    EvergreenShaderCore core(cayman);
    CHECK(run_vertex(c, cayman, fin, {}, &core));
    const EvergreenShaderCore::Export* f2i = core.find_export(2, 0);
    const EvergreenShaderCore::Export* f2u = core.find_export(2, 1);
    const EvergreenShaderCore::Export* fseq = core.find_export(2, 2);
    const EvergreenShaderCore::Export* fslt = core.find_export(2, 3);
    const EvergreenShaderCore::Export* mods = core.find_export(2, 4);
    const EvergreenShaderCore::Export* fsne = core.find_export(2, 5);
    CHECK(f2i && f2u && fseq && fslt && mods && fsne);
    if (f2i && f2u && fseq && fslt && mods && fsne) {
      for (uint32_t l = 0; l < 4; ++l) {
        CHECK(f2i->lane[l].v[0] == 2 && f2i->lane[l].v[1] == uint32_t(-2) && f2i->lane[l].v[2] == l && f2i->lane[l].v[3] == uint32_t(-7));
        CHECK(f2u->lane[l].v[0] == 2 && f2u->lane[l].v[1] == 2 && f2u->lane[l].v[3] == 7);
        CHECK(fseq->lane[l].v[0] == ~0u && fseq->lane[l].v[1] == 0);
        CHECK(fslt->lane[l].v[0] == 0 && fslt->lane[l].v[1] == ~0u && fslt->lane[l].v[2] == ~0u && fslt->lane[l].v[3] == ~0u);
        CHECK(fsne->lane[l].v[0] == 0 && fsne->lane[l].v[1] == ~0u);
        // -t + |t|: 0 for t >= 0, -2t for t < 0.
        CHECK(mods->lane[l].v[0] == 0 && mods->lane[l].v[1] == 4 && mods->lane[l].v[3] == 14);
      }
    }
  }
}

// --- constants, immediates, swizzles, write masks, saturate, system values, flow in the vertex shader.
void vertex_program() {
  for (const Family family : kFamilies) {
    const bool cayman = family == Family::Cayman;
    Compiled c;
    compile(c,
            "VERT\nDCL IN[0]\nDCL IN[1], VERTEXID\nDCL IN[2], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
            "DCL OUT[2], COLOR[1]\nDCL OUT[3], PSIZE\nDCL CONST[0..40]\nDCL TEMP[0..1]\n"
            "IMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.0, 5.0, 7.0, 9.0}\n"
            "0: MAD TEMP[0], CONST[0], IN[0].wzyx, CONST[33]\n"
            "1: ADD_SAT TEMP[1].xz, IMM[0].xxzz, IMM[1].yyyy\n"
            "2: MOV TEMP[1].yw, CONST[17].wwxx\n"
            "3: MOV OUT[1], TEMP[0]\n4: MOV OUT[2], TEMP[1]\n"
            "5: MUL OUT[0], IN[0], CONST[40]\n"
            "6: IF IN[0].xxxx\n7: MOV OUT[3], IMM[1].xxxx\n8: ELSE\n9: MOV OUT[3], IMM[1].wwww\n10: ENDIF\n"
            "11: MOV TEMP[0], IN[1]\n12: U2F OUT[1].w, TEMP[0].xxxx\n13: U2F OUT[2].w, IN[2].xxxx\n14: END\n",
            family);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    std::vector<std::vector<Vec>> in(1, std::vector<Vec>(4));
    for (uint32_t l = 0; l < 4; ++l) in[0][l] = EvergreenShaderCore::fvec(l == 1 ? 0.f : float(l) + 1.f, 2.f, 3.f, 4.f);
    std::vector<Vec> consts(41);
    for (uint32_t i = 0; i < 41; ++i) consts[i] = EvergreenShaderCore::fvec(float(i), float(i) + 0.5f, float(i) * 2.f, -float(i));
    EvergreenShaderCore core(cayman);
    CHECK(run_vertex(c, cayman, in, consts, &core));
    const EvergreenShaderCore::Export* g0 = core.find_export(2, 0);
    const EvergreenShaderCore::Export* c1 = core.find_export(2, 1);
    const EvergreenShaderCore::Export* pos = core.find_export(1, 60);
    const EvergreenShaderCore::Export* psize = core.find_export(1, 61);
    CHECK(g0 && c1 && pos && psize);
    if (!(g0 && c1 && pos && psize)) continue;
    for (uint32_t l = 0; l < 4; ++l) {
      const float x = bf(in[0][l].v[0]);
      const float iw[4] = {4.f, 3.f, 2.f, x};
      for (int q = 0; q < 3; ++q) CHECK(bf(g0->lane[l].v[q]) == bf(consts[0].v[q]) * iw[q] + bf(consts[33].v[q]));
      CHECK(bf(g0->lane[l].v[3]) == float(l));           // vertex index
      CHECK(bf(c1->lane[l].v[0]) == 1.f);               // 0.5 + 5 saturated
      CHECK(bf(c1->lane[l].v[2]) == 1.f);               // -1 + 5 saturated
      CHECK(c1->lane[l].v[1] == consts[17].v[3]);
      CHECK(bf(c1->lane[l].v[3]) == float(7 + l));      // instance
      for (int q = 0; q < 4; ++q) CHECK(bf(pos->lane[l].v[q]) == bf(in[0][l].v[q]) * bf(consts[40].v[q]));
      CHECK(bf(psize->lane[l].v[0]) == (x != 0.f ? 3.f : 9.f));
    }
    // Metadata (11.10): GPRs, stack, the output words.
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.stage == gpu::ShaderBackendStage::Vertex);
    CHECK(m.attributes_used == 1u);
    CHECK(m.target[shader_target::kVertexFetches] == 1);
    CHECK(m.constant_rows == 41);
    CHECK(m.target[shader_target::kParamCount] == 2);
    CHECK(m.target[shader_target::kSpiVsOutConfig] == (1u << 1));                  // VS_EXPORT_COUNT = params - 1
    CHECK(m.target[shader_target::kSpiVsOutId0] == (4u | 2u << 8));                // GENERIC[0] = 4, COLOR[1] = 2
    CHECK(m.target[shader_target::kPaClVsOutCntl] == (1u << 16 | 1u << 21));      // USE_VTX_POINT_SIZE, VS_OUT_MISC_VEC_ENA
    CHECK(m.target[shader_target::kNumGprs] == m.vector_registers);
    CHECK(m.vector_registers >= 1 + 3 + 2 + 4 && m.vector_registers <= 124);
    CHECK(m.target[shader_target::kStackSize] == (cayman ? 1u : 1u));
    CHECK(m.code_alignment == 256);
    CHECK(m.code_bytes == c.binary.code.size());
    CHECK(m.outputs[1].location == 0 && m.outputs[2].location == 1);
    CHECK(core.max_gpr + 1 <= m.vector_registers);
  }
}

// --- fragment programs.
struct Frag {
  EvergreenShaderCore core;
  explicit Frag(bool cayman) : core(cayman) {}
};

bool run_fragment(const Compiled& c, EvergreenShaderCore& core, const std::vector<Vec> corners[3], const Vec* position) {
  const gpu::ShaderMetadata& m = c.binary.metadata;
  // Parameters in the order the metadata gives them.
  uint32_t params = m.target[shader_target::kParamCount];
  for (uint32_t k = 0; k < 3; ++k) core.params[k].assign(params, Vec{});
  for (uint32_t i = 0; i < m.input_count; ++i) {
    const uint32_t p = m.inputs[i].location;
    if (m.inputs[i].semantic == gcn::TgsiSemantic::Position || p >= params) continue;
    for (uint32_t k = 0; k < 3; ++k) core.params[k][p] = corners[k][i];
  }
  const uint32_t control0 = m.target[shader_target::kSpiPsInControl0];
  if (control0 >> 8 & 1u) {
    core.position_gpr = static_cast<int32_t>(control0 >> 10 & 0x1F);
    core.position.assign(position, position + 4);
  }
  static const float ij[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {0.f, 1.f}, {0.25f, 0.5f}};
  for (uint32_t l = 0; l < 4; ++l) {
    core.gpr0[l].v[0] = fb(ij[l][0]);
    core.gpr0[l].v[1] = fb(ij[l][1]);
  }
  const bool ran = core.run(c.words);
  return report(core) && ran;
}

float lerp3(float a, float b, float c, uint32_t lane) {
  static const float ij[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {0.f, 1.f}, {0.25f, 0.5f}};
  return a + ij[lane][0] * (b - a) + ij[lane][1] * (c - a);
}

void fragment_inputs() {
  for (const Family family : kFamilies) {
    const bool cayman = family == Family::Cayman;
    Compiled c;
    compile(c,
            "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], COLOR, CONSTANT\nDCL IN[2], POSITION\nDCL IN[3], GENERIC[5]\n"
            "DCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], POSITION\nDCL TEMP[0]\n"
            "0: ADD OUT[0], IN[0], IN[3]\n1: MOV OUT[1], IN[1]\n2: MOV TEMP[0], IN[2]\n3: MOV OUT[2].z, TEMP[0].wwww\n4: END\n",
            family);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    std::vector<Vec> corners[3];
    for (uint32_t k = 0; k < 3; ++k) {
      corners[k].resize(4);
      corners[k][0] = EvergreenShaderCore::fvec(1.f + k, 2.f * k, -1.f * k, 0.5f);
      corners[k][1] = EvergreenShaderCore::fvec(0.25f + k, 0.5f, 0.75f, 1.f + k);
      corners[k][3] = EvergreenShaderCore::fvec(10.f, 20.f + k, 30.f, 40.f * k);
    }
    Vec position[4];
    for (uint32_t l = 0; l < 4; ++l) position[l] = EvergreenShaderCore::fvec(float(l), 2.f, 0.5f, 4.f + float(l));
    EvergreenShaderCore core(cayman);
    CHECK(run_fragment(c, core, corners, position));
    const EvergreenShaderCore::Export* c0 = core.find_export(0, 0);
    const EvergreenShaderCore::Export* c1 = core.find_export(0, 1);
    const EvergreenShaderCore::Export* z = core.find_export(0, 61);
    CHECK(c0 && c1 && z);
    if (!(c0 && c1 && z)) continue;
    for (uint32_t l = 0; l < 4; ++l) {
      for (uint32_t q = 0; q < 4; ++q) {
        const float want = lerp3(bf(corners[0][0].v[q]), bf(corners[1][0].v[q]), bf(corners[2][0].v[q]), l) +
                           lerp3(bf(corners[0][3].v[q]), bf(corners[1][3].v[q]), bf(corners[2][3].v[q]), l);
        CHECK(fabsf(bf(c0->lane[l].v[q]) - want) < 1e-5f);
        CHECK(c1->lane[l].v[q] == corners[0][1].v[q]);   // flat: the first (provoking) corner
      }
      CHECK(bf(z->lane[l].v[0]) == 1.f / (4.f + float(l)));   // gl_FragCoord.w = 1 / w
    }
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.target[shader_target::kParamCount] == 3);
    CHECK((m.target[shader_target::kSpiPsInControl0] & 0x3F) == 3);
    CHECK((m.target[shader_target::kSpiPsInControl0] >> 8 & 1u) == 1);
    CHECK((m.target[shader_target::kSpiPsInControl0] >> 28 & 1u) == 1);
    CHECK(m.target[shader_target::kSpiBarycCntl] == 1);
    CHECK(m.target[shader_target::kSpiPsInputCntl0 + 0] == 4u);                               // GENERIC[0]
    CHECK(m.target[shader_target::kSpiPsInputCntl0 + 1] == (1u | 3u << 8 | 1u << 10));        // COLOR: default 1, flat
    CHECK(m.target[shader_target::kSpiPsInputCntl0 + 2] == 9u);                               // GENERIC[5]
    CHECK(m.target[shader_target::kDbShaderControl] == 1u);                                   // Z_EXPORT_ENABLE
    CHECK(m.target[shader_target::kCbShaderMask] == 0xFFu);
    CHECK(m.color_outputs == 3u);
    CHECK(m.writes_depth);
    CHECK(!m.discards);
    // The last export of each type is EXPORT_DONE.
    CHECK(!c0->done && !c1->done && z->done);
  }
}

void fragment_textures_and_kill() {
  for (const Family family : kFamilies) {
    const bool cayman = family == Family::Cayman;
    Compiled c;
    compile(c,
            "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\n"
            "DCL OUT[4], COLOR[4]\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SAMP[2]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D_ARRAY, FLOAT\n"
            "DCL SVIEW[2], CUBE, FLOAT\nDCL TEMP[0]\n"
            "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: TEX OUT[1], IN[0].yxzw, SAMP[1], 2D_ARRAY\n2: TEX OUT[2], IN[0], SAMP[2], CUBE\n"
            "3: TXB OUT[3], IN[0], SAMP[0], 2D\n4: TXL TEMP[0].xy, IN[0], SAMP[0], 2D\n5: MOV OUT[4], TEMP[0]\n"
            "6: KILL_IF IN[0].wwww\n7: END\n",
            family);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    std::vector<Vec> corners[3];
    for (uint32_t k = 0; k < 3; ++k) corners[k] = {EvergreenShaderCore::fvec(0.5f, -0.25f + float(k), 1.6f, k == 2 ? -4.f : 1.f)};
    Vec position[4] = {};
    EvergreenShaderCore core(cayman);
    CHECK(run_fragment(c, core, corners, position));
    const EvergreenShaderCore::Export* e[5];
    for (uint32_t t = 0; t < 5; ++t) {
      e[t] = core.find_export(0, t);
      CHECK(e[t] != nullptr);
    }
    if (!(e[0] && e[1] && e[2] && e[3] && e[4])) continue;
    for (uint32_t l = 0; l < 4; ++l) {
      float in[4];
      for (uint32_t q = 0; q < 4; ++q) in[q] = lerp3(bf(corners[0][0].v[q]), bf(corners[1][0].v[q]), bf(corners[2][0].v[q]), l);
      auto expect = [&](uint32_t inst, uint32_t resource, const float* coord, const bool* normalized, const EvergreenShaderCore::Export* x,
                        uint32_t mask) {
        Vec want = EvergreenShaderCore::texel(inst, resource, coord);
        for (uint32_t q = 0; q < 3; ++q)
          if (!normalized[q]) want.v[3] = fb(bf(want.v[3]) + 1000.f * float(q + 1));
        for (uint32_t q = 0; q < 4; ++q) {
          if (!(mask >> q & 1u)) continue;
          if (fabsf(bf(x->lane[l].v[q]) - bf(want.v[q])) > 1e-5f * (1.f + fabsf(bf(want.v[q])))) {
            printf("FAILED: texture %u lane %u .%c: %.9g, expected %.9g\n", resource, l, "xyzw"[q], bf(x->lane[l].v[q]), bf(want.v[q]));
            ++g_failed;
          }
        }
      };
      const bool norm[3] = {true, true, true};
      const bool layer[3] = {true, true, false};
      expect(0x10, 0, in, norm, e[0], 15);
      const float swz[4] = {in[1], in[0], nearbyintf(in[2]), in[3]};
      expect(0x10, 1, swz, layer, e[1], 15);
      // The cube coordinates: the model's CUBE, then |ma| division and +1.5 as the compiler lowers it.
      {
        const float x = in[0], y = in[1], z = in[2];
        float sc, tc, ma, face;
        if (fabsf(x) >= fabsf(y) && fabsf(x) >= fabsf(z)) ma = x, face = x >= 0 ? 0.f : 1.f, sc = x >= 0 ? -z : z, tc = -y;
        else if (fabsf(y) >= fabsf(z)) ma = y, face = y >= 0 ? 2.f : 3.f, sc = x, tc = y >= 0 ? z : -z;
        else ma = z, face = z >= 0 ? 4.f : 5.f, sc = z >= 0 ? x : -x, tc = -y;
        const float r = 1.f / fabsf(2.f * ma);
        const float cube[4] = {sc * r + 1.5f, tc * r + 1.5f, face, r};
        expect(0x10, 2, cube, norm, e[2], 15);
      }
      expect(0x12, 0, in, norm, e[3], 15);
      expect(0x11, 0, in, norm, e[4], 3);
      // KILL_IF w < 0: the lanes with j = 1 interpolate w to -4 (lane 2) or 1 + 0.5 * (-5) = -1.5 (lane 3).
      CHECK(core.killed[l] == (l >= 2));
    }
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.discards);
    CHECK(m.samplers_used == 7u);
    CHECK((m.target[shader_target::kDbShaderControl] >> 6 & 1u) == 1);   // KILL_ENABLE
    CHECK(core.tex_clauses >= 1);
  }
  // A vertex shader samples with SAMPLE_LZ (no derivatives) and refuses TXB.
  Compiled v;
  compile(v, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n", Family::Cypress);
  CHECK(v.error == ShaderError::None);
  EvergreenShaderCore core(false);
  std::vector<std::vector<Vec>> in(1, std::vector<Vec>(4, EvergreenShaderCore::fvec(1, 2, 3, 4)));
  CHECK(run_vertex(v, false, in, {}, &core));
  bool lz = false;
  for (const uint32_t f : core.fetch_ops) lz |= f == (1u << 8 | 0x13);
  CHECK(lz);
  CHECK(error_of("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\n0: TXB OUT[0], IN[0], SAMP[0], 2D\n1: END\n") == ShaderError::Unsupported);
}

void fragment_flow_and_targets() {
  for (const Family family : kFamilies) {
    const bool cayman = family == Family::Cayman;
    Compiled c;
    gpu::ShaderOptions options;
    options.color_targets = 3;
    compile(c,
            "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0]\nDCL CONST[0..1]\n"
            "IMM[0] FLT32 {0.5, 1.0, 2.0, 0.0}\n"
            "0: MOV TEMP[0], CONST[0]\n1: SGT TEMP[0].w, IN[0].xxxx, IMM[0].xxxx\n2: IF TEMP[0].wwww\n3: MOV TEMP[0].x, IMM[0].zzzz\n"
            "4: IF IN[0].yyyy\n5: MOV TEMP[0].y, CONST[1].xxxx\n6: ENDIF\n7: ELSE\n8: KILL\n9: ENDIF\n10: MOV OUT[0], TEMP[0]\n11: END\n",
            family, options);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    std::vector<Vec> corners[3];
    corners[0] = {EvergreenShaderCore::fvec(0.f, 0.f, 0.f, 0.f)};
    corners[1] = {EvergreenShaderCore::fvec(1.f, 0.f, 0.f, 0.f)};
    corners[2] = {EvergreenShaderCore::fvec(0.f, 1.f, 0.f, 0.f)};
    Vec position[4] = {};
    EvergreenShaderCore core(cayman);
    core.constants = {{EvergreenShaderCore::fvec(7, 8, 9, 10), EvergreenShaderCore::fvec(11, 12, 13, 14)}};
    CHECK(run_fragment(c, core, corners, position));
    // Lanes (i, j): (0,0) kill; (1,0) x = 2, y from CONST[0]; (0,1) kill; (0.25,0.5) kill (0.25 > 0.5 false).
    CHECK(!core.killed[1] && core.killed[0] && core.killed[2] && core.killed[3]);
    for (uint32_t t = 0; t < 3; ++t) {
      const EvergreenShaderCore::Export* e = core.find_export(0, t);
      CHECK(e != nullptr);
      if (!e) continue;
      CHECK(bf(e->lane[1].v[0]) == 2.f && bf(e->lane[1].v[1]) == 8.f && bf(e->lane[1].v[2]) == 9.f && bf(e->lane[1].v[3]) == 1.f);
      CHECK(e->done == (t == 2));
    }
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.color_outputs == 7u);
    CHECK(m.target[shader_target::kCbShaderMask] == 0xFFFu);
    CHECK(m.target[shader_target::kStackSize] == (cayman ? 2u : 1u));
    // The inner IF true in a lane: the same program with j = 1 in lane 1's input.
    EvergreenShaderCore inner(cayman);
    inner.constants = core.constants;
    std::vector<Vec> c2[3];
    c2[0] = {EvergreenShaderCore::fvec(1.f, 1.f, 0.f, 0.f)};
    c2[1] = c2[0];
    c2[2] = c2[0];
    CHECK(run_fragment(c, inner, c2, position));
    const EvergreenShaderCore::Export* e = inner.find_export(0, 0);
    CHECK(e && bf(e->lane[0].v[1]) == 11.f && !inner.killed[0]);
  }
  // No colour output: one pixel export all the same.
  Compiled none;
  compile(none, "FRAG\nDCL IN[0], GENERIC[0]\n0: KILL_IF IN[0]\n1: END\n", Family::Cypress);
  CHECK(none.error == ShaderError::None);
  EvergreenShaderCore core(false);
  std::vector<Vec> corners[3];
  for (auto& k : corners) k = {EvergreenShaderCore::fvec(1, 1, 1, 1)};
  Vec position[4] = {};
  CHECK(run_fragment(none, core, corners, position));
  CHECK(core.exports.size() == 1 && core.exports[0].done);
  CHECK(none.binary.metadata.color_outputs == 0);
}

// --- many temporaries and long programs: clause splits and register pressure.
void long_program() {
  for (const Family family : kFamilies) {
    std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..99]\nDCL CONST[0..63]\n0: MOV TEMP[0], IN[0]\n";
    for (int i = 1; i < 100; ++i)
      text += std::to_string(i) + ": MAD TEMP[" + std::to_string(i) + "], TEMP[" + std::to_string(i - 1) + "], CONST[" +
              std::to_string(i % 64) + "], CONST[" + std::to_string((i * 7) % 64) + "]\n";
    text += "100: MOV OUT[1], TEMP[99]\n101: MOV OUT[0], IN[0]\n102: END\n";
    Compiled c;
    compile(c, text, family);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    std::vector<Vec> consts(64);
    for (uint32_t i = 0; i < 64; ++i) consts[i] = EvergreenShaderCore::fvec(1.f, 0.5f, -1.f, 0.f);
    for (uint32_t i = 0; i < 64; ++i) consts[i].v[3] = fb(float(i % 3));
    std::vector<std::vector<Vec>> in(1, std::vector<Vec>(4, EvergreenShaderCore::fvec(1, 2, 3, 4)));
    EvergreenShaderCore core(family == Family::Cayman);
    CHECK(run_vertex(c, family == Family::Cayman, in, consts, &core));
    const EvergreenShaderCore::Export* e = core.find_export(2, 0);
    CHECK(e != nullptr);
    if (!e) continue;
    float want[4] = {1, 2, 3, 4};
    for (int i = 1; i < 100; ++i)
      for (int q = 0; q < 4; ++q) want[q] = want[q] * bf(consts[i % 64].v[q]) + bf(consts[(i * 7) % 64].v[q]);
    for (int q = 0; q < 4; ++q) CHECK(bf(e->lane[0].v[q]) == want[q]);
    CHECK(core.alu_clauses >= 2);   // four constant lines per clause at most: the clause is split
  }
  // 124 GPRs: inputs + temps + outputs + the compiler's scratch registers must fit.
  CHECK(error_of("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..119]\n0: MOV OUT[0], IN[0]\n1: END\n") == ShaderError::TooLarge);
}

void refusals() {
  const std::string head = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\n";
  gpu::ShaderOptions piece;
  piece.standalone = false;
  CHECK(error_of(head + "0: MOV OUT[0], IN[0]\n1: END\n", Family::Cypress, piece) == ShaderError::Unsupported);
  CHECK(error_of(head + "0: UADD_SAT OUT[0], IN[0], IN[0]\n1: END\n") != ShaderError::None);
  CHECK(error_of(head + "0: KILL\n1: END\n") == ShaderError::Unsupported);
  CHECK(error_of(head + "0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: END\n") != ShaderError::None);
  CHECK(error_of(head + "0: ELSE\n1: END\n") != ShaderError::None);
  CHECK(error_of(head + "0: ENDIF\n1: END\n") != ShaderError::None);
  CHECK(error_of("FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n") == ShaderError::Unsupported);
  CHECK(error_of("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n") == ShaderError::Unsupported);
  CHECK(error_of("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[8]\n0: MOV OUT[0], IN[0]\n1: END\n") == ShaderError::TooLarge);
  CHECK(error_of("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\n"
                 "0: TEX OUT[0], IN[0], SAMP[0], CUBE_ARRAY\n1: END\n") != ShaderError::None);
  CHECK(error_of("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], FACE\n0: MOV OUT[0], IN[0]\n1: END\n") == ShaderError::Unsupported);
  CHECK(error_of(head + "0: BOGUS OUT[0], IN[0]\n1: END\n") == ShaderError::Parse);
  gpu::ShaderOptions small;
  small.max_code_bytes = 16;
  CHECK(error_of(head + "0: MOV OUT[0], IN[0]\n1: END\n", Family::Cypress, small) == ShaderError::TooLarge);
  std::string deep = head;
  for (int i = 0; i < 33; ++i) deep += "IF IN[0].xxxx\n";
  for (int i = 0; i < 33; ++i) deep += "ENDIF\n";
  deep += "MOV OUT[0], IN[0]\nEND\n";
  CHECK(error_of(deep) == ShaderError::TooLarge);
  // Other stages.
  Compiled c;
  const AmdEvergreenChip chip = chip_of(Family::Cypress);
  const AmdEvergreenShaderBackend backend(c.arena, chip);
  CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
  CHECK(!backend.supports(gpu::ShaderBackendStage::Compute));
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Compute;
  source.text = StringView("VERT\nEND\n");
  CHECK(backend.compile(source, gpu::ShaderOptions{}, c.binary) == ShaderError::BadArgument);
  CHECK(strstr(backend.name(), "VLIW5") != nullptr);
  const AmdEvergreenShaderBackend cayman(c.arena, chip_of(Family::Cayman));
  CHECK(strstr(cayman.name(), "VLIW4") != nullptr);
  // Out of memory.
  DmaArena arena;
  gpu::ShaderBinary binary(arena);
  arena.fail_after(2);
  source.stage = gpu::ShaderBackendStage::Vertex;
  std::string text = head + "0: MOV OUT[0], IN[0]\n1: END\n";
  source.text = StringView(text.c_str());
  const AmdEvergreenShaderBackend oom(arena, chip);
  CHECK(oom.compile(source, gpu::ShaderOptions{}, binary) == ShaderError::OutOfMemory);
}

void semantic_ids() {
  CHECK(semantic_id(gcn::TgsiSemantic::Color, 0) == 1);
  CHECK(semantic_id(gcn::TgsiSemantic::Color, 1) == 2);
  CHECK(semantic_id(gcn::TgsiSemantic::Fog, 0) == 3);
  CHECK(semantic_id(gcn::TgsiSemantic::Generic, 0) == 4);
  CHECK(semantic_id(gcn::TgsiSemantic::Generic, 31) == 35);
  CHECK(semantic_id(gcn::TgsiSemantic::Position, 0) == 0);
}

}  // namespace

int main() {
  semantic_ids();
  float_arithmetic();
  integer_arithmetic();
  vertex_program();
  fragment_inputs();
  fragment_textures_and_kill();
  fragment_flow_and_targets();
  long_program();
  refusals();
  if (g_failed != 0) {
    printf("AmdEvergreenShaderBackendTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenShaderBackendTest: passed\n");
  return 0;
}
