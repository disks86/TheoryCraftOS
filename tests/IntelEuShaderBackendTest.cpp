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

// Host test of the shader back end (checklist items K2 and K3, docs/Hardware/Intel/ExecutionUnitIsa.md 18.12): TGSI programs compiled for
// Broadwell, Cherryview, Skylake, Broxton, Ice Lake, Tiger Lake, DG2 and Meteor Lake, with compaction on and off, the binary decoded again
// (compacted words expanded) and run on the independent EU model of tests/FakeIntelEuShaderMachine.hpp with a payload laid out by the
// document's rules (11.12.1, 11.12.5), not by the unit. In the order of 18.12:
//   - a vertex kernel that copies attributes to the URB and ends (the VUE header, position, generic slots, point size, the SGV element);
//   - a fragment kernel that writes a constant colour with EOT;
//   - interpolation (perspective and flat), POSITION and FACE;
//   - sampler messages (TEX, TXB, TXL on 1D to cube-array targets, and TEX in a vertex shader), checked by the parameter order the fake
//     sampler returns;
//   - discard: KILL_IF with negative and NaN components, KILL inside an IF;
//   - nested IF/ELSE with divergent channels;
//   - the ALU operations of the parsed TGSI form one by one against a host reference (float, integer, conversions, comparisons, the
//     16 x 16 high multiply), including the aliasing of a destination with its source and saturation;
//   - several render targets, COLOR0_WRITES_ALL_CBUFS, computed depth, the null render target;
//   - the metadata and the target words;
//   - every failure path: unsupported generations and stages, partial programs, parse errors, undeclared registers, unbalanced IF, KILL and
//     TXB in a vertex shader, saturate on integers, POSITION.xy on Gen12.5, too many live values, max_code_bytes, out of memory.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelEuShaderMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"

using namespace hardware::intel_eu;
using fake_intel_eu_shader::Machine;
using fake_intel_eu_shader::Placed;
namespace gpu = hardware::gpu;
namespace st = shader_target;

static int g_failed = 0;
static const char* g_context = "";
#define CHECK(...)                                                                                     \
  do {                                                                                                 \
    if (!(__VA_ARGS__)) {                                                                              \
      printf("FAILED line %d [%s]: %s\n", __LINE__, g_context, #__VA_ARGS__);                          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                                              \
    }                                                                                                  \
  } while (0)

namespace {

struct Target {
  Generation g;
  Platform p;
  const char* name;
};
constexpr Target kTargets[] = {
    {Generation::Gen8, Platform::Unknown, "Broadwell"},      {Generation::Gen8, Platform::Cherryview, "Cherryview"},
    {Generation::Gen9, Platform::Unknown, "Skylake"},        {Generation::Gen9, Platform::Broxton, "Broxton"},
    {Generation::Gen11, Platform::IceLake, "Ice Lake"},      {Generation::Gen12, Platform::TigerLake, "Tiger Lake"},
    {Generation::Gen12_5, Platform::Dg2, "DG2"},             {Generation::Gen12_5, Platform::MeteorLake, "Meteor Lake"},
};

DeviceTraits device_for(const Target& t) {
  if (t.p != Platform::Unknown) return platform_device_traits(t.p).value_or(DeviceTraits{});
  return default_device_traits(t.g);
}

uint32_t fbits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float bitsf(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
bool near(float a, float b, float tolerance = 1e-5f) {
  if (a != a || b != b) return (a != a) && (b != b);
  const float d = fabsf(a - b), m = fabsf(b) > 1.0f ? fabsf(b) : 1.0f;
  return d <= tolerance * m;
}

struct Kernel {
  explicit Kernel(drivertest::DmaArena& arena) : bin(arena) {}
  gpu::ShaderBinary bin;
  std::vector<Placed> code;
  gpu::ShaderError error = gpu::ShaderError::None;
};

// The binary decoded again, compacted words expanded first.
bool decode_kernel(const DeviceTraits& d, Kernel& k) {
  const ByteBuffer& b = k.bin.code;
  if (b.size() % 16) return false;
  const ConstByteView bytes = b.view();
  const auto qword = [&](uint32_t at) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < 8; ++i) v |= uint64_t(bytes[at + i]) << (8 * i);
    return v;
  };
  uint32_t at = 0;
  while (at < bytes.size()) {
    Placed p;
    p.offset = at;
    const uint64_t first = qword(at);
    Word128 w;
    if ((first >> 29) & 1u) {
      if (expand(d, first, w) != ExpandStatus::Ok) return false;
      p.size = 8;
    } else {
      if (at + 16 > bytes.size()) return false;
      w.qw[0] = first;
      w.qw[1] = qword(at + 8);
      p.size = 16;
    }
    if (decode(d, w, p.inst) != DecodeStatus::Ok) return false;
    k.code.push_back(p);
    at += p.size;
  }
  return true;
}

bool compile(drivertest::DmaArena& arena, const DeviceTraits& d, bool compact, gpu::ShaderBackendStage stage, const char* text, Kernel& k,
             const gpu::ShaderOptions& options = {}) {
  ShaderBackendConfig config;
  config.compaction = compact;
  const IntelEuShaderBackend backend(arena, d, config);
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  k.error = backend.compile(src, options, k.bin);
  if (k.error != gpu::ShaderError::None) {
    printf("  [%s] compile: %s: %s (line %u)\n", g_context, gpu::shader_error_name(k.error), k.bin.message, k.bin.line);
    return false;
  }
  if (!decode_kernel(d, k)) {
    printf("  [%s] the kernel does not decode\n", g_context);
    return false;
  }
  return true;
}

// --- vertex payload (11.12.1): r0, r1 handles, constants (two rows per register), four registers per element ------------------------

struct VertexRun {
  float constants[64][4] = {};
  uint32_t attributes[17][4][8] = {};   // element, component, vertex: bits
  uint32_t vertices = 0xFF;
};

bool run_vertex(const DeviceTraits& d, Kernel& k, const VertexRun& in, Machine& m) {
  const uint32_t* t = k.bin.metadata.target;
  // Independent layout: the document's order.
  const uint32_t rows = k.bin.metadata.constant_rows, cregs = (rows + 1) / 2;
  CHECK(t[st::kConstantStart] == 2 && t[st::kConstantRegisters] == cregs);
  CHECK(t[st::kInputStart] == 2 + cregs && t[st::kInputRegisters] == 4 * t[st::kVertexElements]);
  CHECK(t[st::kPayloadRegisters] == 2 + cregs + 4 * t[st::kVertexElements]);
  CHECK(t[st::kGeneration] == static_cast<uint32_t>(d.generation) && t[st::kDispatchSimd] == 8 && t[st::kRegistersUsed] <= 128);
  m.dispatch = in.vertices;
  for (uint32_t c = 0; c < 8; ++c) m.set_dword(1, c, 0x100 + c);
  for (uint32_t r = 0; r < rows; ++r)
    for (uint32_t c = 0; c < 4; ++c) m.set_fl(2 + r / 2, (r % 2) * 4 + c, in.constants[r][c]);
  for (uint32_t e = 0; e < t[st::kVertexElements]; ++e)
    for (uint32_t c = 0; c < 4; ++c)
      for (uint32_t v = 0; v < 8; ++v) m.set_dword(2 + cregs + 4 * e + c, v, in.attributes[e][c][v]);
  const bool ok = m.run(k.code.data(), static_cast<uint32_t>(k.code.size()));
  if (!ok) printf("  [%s] model: %s\n", g_context, m.error ? m.error : "?");
  return ok;
}

const fake_intel_eu_shader::UrbWrite* urb_slot(const Machine& m, uint32_t vertex, uint32_t slot) {
  for (uint32_t i = 0; i < m.urb_count; ++i)
    if (m.urb[i].handle == 0x100 + vertex && m.urb[i].slot == slot) return &m.urb[i];
  return nullptr;
}

// --- fragment payload (11.12.5), SIMD8 --------------------------------------------------------------------------------------------

struct FragmentRun {
  uint32_t dispatch = 0xFF;
  bool back_facing = false;
  float constants[64][4] = {};
  float b1[8] = {}, b2[8] = {};
  float depth[8] = {}, w[8] = {};
  float setup[16][4][3] = {};   // input, component: delta 1, delta 2, constant
  uint16_t x0 = 10, y0 = 20, x1 = 12, y1 = 20;
};

void default_fragment(FragmentRun& r) {
  for (uint32_t c = 0; c < 8; ++c) {
    r.b1[c] = 0.1f * float(c);
    r.b2[c] = 0.05f * float(c) + 0.2f;
    r.depth[c] = 0.5f + 0.01f * float(c);
    r.w[c] = 2.0f + float(c);
  }
  for (uint32_t i = 0; i < 16; ++i)
    for (uint32_t k = 0; k < 4; ++k) {
      r.setup[i][k][0] = 1.0f + float(i) + float(k);
      r.setup[i][k][1] = 2.0f - 0.5f * float(k);
      r.setup[i][k][2] = 0.25f * float(k) + float(i);
    }
}
float interpolated(const FragmentRun& r, uint32_t input, uint32_t comp, uint32_t c) {
  return r.setup[input][comp][2] + r.b1[c] * r.setup[input][comp][0] + r.b2[c] * r.setup[input][comp][1];
}

bool run_fragment(const DeviceTraits& d, Kernel& k, const FragmentRun& in, Machine& m) {
  const gpu::ShaderMetadata& md = k.bin.metadata;
  const uint32_t* t = md.target;
  uint32_t next = 2;
  const bool bary = t[st::kBarycentricModes] != 0;
  CHECK(t[st::kBarycentricModes] == 0 || t[st::kBarycentricModes] == 1u);
  const uint32_t bary_reg = next;
  if (bary) next += 2;
  const uint32_t depth_reg = next;
  if (t[st::kSourceDepth]) ++next;
  const uint32_t w_reg = next;
  if (t[st::kSourceW]) ++next;
  const uint32_t cregs = (md.constant_rows + 1) / 2;
  CHECK(t[st::kConstantStart] == next && t[st::kConstantRegisters] == cregs);
  const uint32_t const_reg = next;
  next += cregs;
  CHECK(t[st::kInputStart] == next && t[st::kInputRegisters] == 2 * t[st::kSetupInputs]);
  const uint32_t setup_reg = next;
  CHECK(t[st::kPayloadRegisters] == next + 2 * t[st::kSetupInputs]);
  m.dispatch = in.dispatch;
  m.rt_has_depth = t[st::kComputedDepth] != 0;
  // r0: back-facing in DW0 bit 15 before Gen12; r1: the subspan register (Gen12: back-facing in DW1 bit 15).
  if (in.back_facing) {
    if (d.generation >= Generation::Gen12) m.set_dword(1, 1, 1u << 15);
    else m.set_dword(0, 0, 1u << 15);
  }
  m.set_word(1, 4, in.x0);
  m.set_word(1, 5, in.y0);
  m.set_word(1, 6, in.x1);
  m.set_word(1, 7, in.y1);
  m.set_dword(1, 7, (m.dword(1, 7) & 0xFFFF0000u) | in.dispatch);
  for (uint32_t c = 0; c < 8; ++c) {
    if (bary) {
      m.set_fl(bary_reg, c, in.b1[c]);
      m.set_fl(bary_reg + 1, c, in.b2[c]);
    }
    if (t[st::kSourceDepth]) m.set_fl(depth_reg, c, in.depth[c]);
    if (t[st::kSourceW]) m.set_fl(w_reg, c, in.w[c]);
  }
  for (uint32_t r = 0; r < md.constant_rows; ++r)
    for (uint32_t c = 0; c < 4; ++c) m.set_fl(const_reg + r / 2, (r % 2) * 4 + c, in.constants[r][c]);
  // Setup data: component c of input i at register 2i + c/2, dword 4 (c % 2): delta 1, delta 2, unused, constant.
  for (uint32_t i = 0; i < md.input_count; ++i) {
    const uint16_t loc = md.inputs[i].location;
    if (loc == gpu::ShaderLink::kNoLocation) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t reg = setup_reg + 2 * loc + c / 2, dw = 4 * (c % 2);
      m.set_fl(reg, dw, in.setup[i][c][0]);
      m.set_fl(reg, dw + 1, in.setup[i][c][1]);
      m.set_fl(reg, dw + 3, in.setup[i][c][2]);
    }
  }
  const bool ok = m.run(k.code.data(), static_cast<uint32_t>(k.code.size()));
  if (!ok) printf("  [%s] model: %s\n", g_context, m.error ? m.error : "?");
  return ok;
}

const fake_intel_eu_shader::RtWrite* rt_pixel(const Machine& m, uint32_t bti, uint32_t channel) {
  for (uint32_t i = 0; i < m.rt_count; ++i)
    if (m.rt[i].bti == bti && m.rt[i].channel == channel) return &m.rt[i];
  return nullptr;
}
uint32_t rt_pixels(const Machine& m, uint32_t bti) {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < m.rt_count; ++i)
    if (m.rt[i].bti == bti) mask |= 1u << m.rt[i].channel;
  return mask;
}

// ------------------------------------------------------------------------------------------------------------------------------------

void test_vertex_copy(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  static const char* kText =
      "VERT\n"
      "DCL IN[0]\n"
      "DCL IN[1]\n"
      "DCL IN[2], VERTEXID\n"
      "DCL IN[3], INSTANCEID\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[0]\n"
      "DCL OUT[2], PSIZE\n"
      "DCL OUT[3], GENERIC[1]\n"
      "DCL OUT[4], COLOR[0]\n"
      "DCL OUT[5], GENERIC[2]\n"
      "DCL CONST[0..2]\n"
      "DCL TEMP[0]\n"
      "IMM[0] FLT32 {1.0, 2.0, 0.5, -1.0}\n"
      "0: MOV OUT[0], IN[0]\n"
      "1: MAD OUT[1], IN[1], CONST[0], CONST[1]\n"
      "2: MOV OUT[2].x, CONST[2].wwww\n"
      "3: U2F TEMP[0].x, IN[2].xxxx\n"
      "4: U2F TEMP[0].y, IN[3].xxxx\n"
      "5: MOV OUT[3].xy, TEMP[0]\n"
      "6: MOV OUT[3].zw, IMM[0].wzzw\n"
      "7: MOV OUT[4], IN[1].wzyx\n"
      "8: MOV OUT[5].x, IMM[0].yyyy\n"
      "9: END\n";
  Kernel k(arena);
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, kText, k)) {
    CHECK(false);
    return;
  }
  const gpu::ShaderMetadata& md = k.bin.metadata;
  const uint32_t* t = md.target;
  CHECK(md.stage == gpu::ShaderBackendStage::Vertex && md.code_bytes == k.bin.code.size() && md.code_alignment == 64);
  CHECK(md.code_bytes % 16 == 0 && md.constant_rows == 3 && md.attributes_used == 0x3 && md.uniform_count == 0);
  CHECK(t[st::kVertexElements] == 3 && t[st::kSgvElement] == 2 && t[st::kVertexIdComponent] == 0 && t[st::kInstanceIdComponent] == 1);
  CHECK(t[st::kVueSlots] == 6 && t[st::kTextureBindingBase] == kShaderTextureBindingBase && t[st::kPrefetchPadding] == 3584);
  CHECK(md.input_count == 4 && md.inputs[0].location == 0 && md.inputs[1].location == 1);
  CHECK(md.inputs[2].location == gpu::ShaderLink::kNoLocation && md.inputs[3].location == gpu::ShaderLink::kNoLocation);
  CHECK(md.output_count == 6 && md.outputs[0].location == gpu::ShaderLink::kNoLocation && md.outputs[1].location == 2);
  CHECK(md.outputs[2].location == gpu::ShaderLink::kNoLocation && md.outputs[3].location == 3 && md.outputs[4].location == 4);
  CHECK(md.outputs[5].location == 5 && md.outputs[4].semantic == gcn::TgsiSemantic::Color);
  VertexRun in;
  for (uint32_t c = 0; c < 4; ++c) {
    in.constants[0][c] = 1.5f + float(c);
    in.constants[1][c] = -0.25f * float(c);
    in.constants[2][c] = 3.0f + float(c);
  }
  for (uint32_t v = 0; v < 8; ++v)
    for (uint32_t c = 0; c < 4; ++c) {
      in.attributes[0][c][v] = fbits(float(v) * 0.5f + float(c));
      in.attributes[1][c][v] = fbits(float(v) - 2.0f * float(c));
    }
  for (uint32_t v = 0; v < 8; ++v) {
    in.attributes[2][0][v] = 1000 + v;   // vertex ID
    in.attributes[2][1][v] = 7;          // instance ID
  }
  in.vertices = 0x7F;   // seven vertices
  Machine m(d.generation, d.dword_multiply);
  if (!run_vertex(d, k, in, m)) {
    CHECK(false);
    return;
  }
  CHECK(m.ended && m.rt_count == 0 && m.urb_count == 7 * 6);
  for (uint32_t v = 0; v < 7; ++v) {
    const auto* h = urb_slot(m, v, 0);
    const auto* pos = urb_slot(m, v, 1);
    const auto* g0 = urb_slot(m, v, 2);
    const auto* g1 = urb_slot(m, v, 3);
    const auto* col = urb_slot(m, v, 4);
    const auto* g2 = urb_slot(m, v, 5);
    CHECK(h && pos && g0 && g1 && col && g2);
    if (!h || !pos || !g0 || !g1 || !col || !g2) return;
    CHECK(h->v[0] == 0 && h->v[1] == 0 && h->v[2] == 0 && h->v[3] == 6.0f);
    for (uint32_t c = 0; c < 4; ++c) {
      CHECK(pos->v[c] == float(v) * 0.5f + float(c));
      const float a = float(v) - 2.0f * float(c);
      CHECK(near(g0->v[c], a * in.constants[0][c] + in.constants[1][c]));
      CHECK(col->v[c] == float(v) - 2.0f * float(3 - c));
    }
    CHECK(g1->v[0] == float(1000 + v) && g1->v[1] == 7.0f && g1->v[2] == 0.5f && g1->v[3] == -1.0f);
    CHECK(g2->v[0] == 2.0f && g2->v[1] == 0 && g2->v[2] == 0 && g2->v[3] == 0);
  }
  CHECK(!urb_slot(m, 7, 1));   // the vertex that was not dispatched
}

// One ALU operation per vertex program: OUT[1] = op(IN[0], IN[1], IN[2]), checked per vertex and component against `ref`.
struct AluCase {
  const char* text;            // the instruction(s), writing OUT[1] (TEMP[0..3] available)
  bool integer;                // inputs and the result as integer bits
  void (*ref)(const uint32_t a[4], const uint32_t b[4], const uint32_t c[4], uint32_t out[4]);
  float tolerance;
};

#define FREF(expr)                                                                                          \
  [](const uint32_t a_[4], const uint32_t b_[4], const uint32_t c_[4], uint32_t o_[4]) {                    \
    for (int k = 0; k < 4; ++k) {                                                                           \
      const float a = bitsf(a_[k]), b = bitsf(b_[k]), c = bitsf(c_[k]);                                     \
      (void)a; (void)b; (void)c;                                                                            \
      o_[k] = fbits(expr);                                                                                  \
    }                                                                                                       \
  }
#define IREF(expr)                                                                                          \
  [](const uint32_t a_[4], const uint32_t b_[4], const uint32_t c_[4], uint32_t o_[4]) {                    \
    for (int k = 0; k < 4; ++k) {                                                                           \
      const uint32_t a = a_[k], b = b_[k], c = c_[k];                                                       \
      (void)a; (void)b; (void)c;                                                                            \
      o_[k] = (expr);                                                                                       \
    }                                                                                                       \
  }
#define VREF(...) [](const uint32_t a_[4], const uint32_t b_[4], const uint32_t c_[4], uint32_t o_[4]) __VA_ARGS__

float sat(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; }
float dot(const uint32_t a[4], const uint32_t b[4], int n) {
  float s = bitsf(a[0]) * bitsf(b[0]);
  for (int k = 1; k < n; ++k) s = s + bitsf(a[k]) * bitsf(b[k]);
  return s;
}
void splat(uint32_t o[4], float v) {
  for (int k = 0; k < 4; ++k) o[k] = fbits(v);
}

const AluCase kAluCases[] = {
    {"MOV OUT[1], -IN[0].wzyx", false, VREF({ for (int k = 0; k < 4; ++k) o_[k] = fbits(-bitsf(a_[3 - k])); (void)b_; (void)c_; }), 0},
    {"ADD OUT[1], IN[0], -|IN[1]|", false, FREF(a - fabsf(b)), 0},
    {"SUB OUT[1], IN[0], IN[1]", false, FREF(a - b), 0},
    {"MUL OUT[1], IN[0], IN[1]", false, FREF(a * b), 0},
    {"MAD OUT[1], IN[0], IN[1], IN[2]", false, FREF(a * b + c), 1e-5f},
    {"MAD_SAT OUT[1], IN[0], IN[1], IN[2]", false, FREF(sat(a * b + c)), 1e-5f},
    {"LRP OUT[1], IN[2], IN[0], IN[1]", false, FREF(c * a + (1.0f - c) * b), 1e-4f},
    {"DIV OUT[1], IN[0], IN[2]", false, FREF(a / c), 1e-5f},
    {"MAX OUT[1], IN[0], IN[1]", false, FREF(a > b ? a : b), 0},
    {"MIN OUT[1], IN[0], IN[1]", false, FREF(a < b ? a : b), 0},
    {"ABS OUT[1], -IN[0]", false, FREF(fabsf(a)), 0},
    {"NEG OUT[1], IN[0]", false, FREF(-a), 0},
    {"FRC OUT[1], IN[0]", false, FREF(a - floorf(a)), 1e-6f},
    {"FLR OUT[1], IN[0]", false, FREF(floorf(a)), 0},
    {"CEIL OUT[1], IN[0]", false, FREF(ceilf(a)), 0},
    {"TRUNC OUT[1], IN[0]", false, FREF(truncf(a)), 0},
    {"ROUND OUT[1], IN[0]", false, FREF(rintf(a)), 0},
    {"SSG OUT[1], IN[1]", false, FREF(b > 0 ? 1.0f : (b < 0 ? -1.0f : 0.0f)), 0},
    {"RCP OUT[1], IN[2].yyyy", false, VREF({ splat(o_, 1.0f / bitsf(c_[1])); (void)a_; (void)b_; }), 1e-5f},
    {"RSQ OUT[1], -IN[2].zzzz", false, VREF({ splat(o_, 1.0f / sqrtf(bitsf(c_[2]))); (void)a_; (void)b_; }), 1e-5f},
    {"SQRT OUT[1], IN[2].xxxx", false, VREF({ splat(o_, sqrtf(bitsf(c_[0]))); (void)a_; (void)b_; }), 1e-5f},
    {"EX2 OUT[1], IN[0].yyyy", false, VREF({ splat(o_, exp2f(bitsf(a_[1]))); (void)b_; (void)c_; }), 1e-5f},
    {"LG2 OUT[1], IN[2].wwww", false, VREF({ splat(o_, log2f(bitsf(c_[3]))); (void)a_; (void)b_; }), 1e-5f},
    {"POW OUT[1], IN[2].xxxx, IN[0].zzzz", false, VREF({ splat(o_, powf(bitsf(c_[0]), bitsf(a_[2]))); (void)b_; }), 1e-4f},
    {"SIN OUT[1], IN[0].xxxx", false, VREF({ splat(o_, sinf(bitsf(a_[0]))); (void)b_; (void)c_; }), 1e-5f},
    {"COS OUT[1], IN[0].xxxx", false, VREF({ splat(o_, cosf(bitsf(a_[0]))); (void)b_; (void)c_; }), 1e-5f},
    {"DP2 OUT[1], IN[0], IN[1]", false, VREF({ splat(o_, dot(a_, b_, 2)); (void)c_; }), 1e-5f},
    {"DP3 OUT[1], IN[0], IN[1]", false, VREF({ splat(o_, dot(a_, b_, 3)); (void)c_; }), 1e-5f},
    {"DP4_SAT OUT[1], IN[0], IN[2]", false, VREF({ splat(o_, sat(dot(a_, c_, 4))); (void)b_; }), 1e-5f},
    {"XPD OUT[1], IN[0], IN[1]", false, VREF({
       const float ax = bitsf(a_[0]), ay = bitsf(a_[1]), az = bitsf(a_[2]), bx = bitsf(b_[0]), by = bitsf(b_[1]), bz = bitsf(b_[2]);
       o_[0] = fbits(ay * bz - az * by); o_[1] = fbits(az * bx - ax * bz); o_[2] = fbits(ax * by - ay * bx); o_[3] = fbits(1.0f); (void)c_; }), 1e-5f},
    {"CMP OUT[1], IN[1], IN[0], IN[2]", false, FREF(b < 0 ? a : c), 0},
    {"SEQ OUT[1], IN[0], IN[1].xxxx", false, VREF({ for (int k = 0; k < 4; ++k) o_[k] = fbits(bitsf(a_[k]) == bitsf(b_[0]) ? 1.0f : 0.0f); (void)c_; }), 0},
    {"SNE OUT[1], IN[0], IN[0].xxxx", false, VREF({ for (int k = 0; k < 4; ++k) o_[k] = fbits(bitsf(a_[k]) != bitsf(a_[0]) ? 1.0f : 0.0f); (void)b_; (void)c_; }), 0},
    {"SGE OUT[1], IN[0], IN[1]", false, FREF(a >= b ? 1.0f : 0.0f), 0},
    {"SLT OUT[1], IN[0], IN[1]", false, FREF(a < b ? 1.0f : 0.0f), 0},
    {"SGT OUT[1], IN[0], IN[1]", false, FREF(a > b ? 1.0f : 0.0f), 0},
    {"SLE OUT[1], IN[0], IN[1]", false, FREF(a <= b ? 1.0f : 0.0f), 0},
    // A destination that is one of its own sources, read in another component.
    {"MOV TEMP[0], IN[0]\nADD TEMP[0], TEMP[0].yzwx, TEMP[0]\nMOV OUT[1], TEMP[0]", false,
     VREF({ for (int k = 0; k < 4; ++k) o_[k] = fbits(bitsf(a_[(k + 1) & 3]) + bitsf(a_[k])); (void)b_; (void)c_; }), 0},
    {"MOV TEMP[1], IN[1]\nXPD TEMP[1], TEMP[1], IN[0]\nMOV OUT[1], TEMP[1]", false, VREF({
       const float bx = bitsf(a_[0]), by = bitsf(a_[1]), bz = bitsf(a_[2]), ax = bitsf(b_[0]), ay = bitsf(b_[1]), az = bitsf(b_[2]);
       o_[0] = fbits(ay * bz - az * by); o_[1] = fbits(az * bx - ax * bz); o_[2] = fbits(ax * by - ay * bx); o_[3] = fbits(1.0f); (void)c_; }), 1e-5f},
    {"MOV_SAT OUT[1], IN[1]", false, FREF(sat(b)), 0},
    {"RCP_SAT OUT[1], IN[2].wwww", false, VREF({ splat(o_, sat(1.0f / bitsf(c_[3]))); (void)a_; (void)b_; }), 1e-5f},
    {"MOV OUT[1], CONST[1].zyxw", false, VREF({ o_[0] = fbits(30.0f); o_[1] = fbits(20.0f); o_[2] = fbits(10.0f); o_[3] = fbits(40.0f); (void)a_; (void)b_; (void)c_; }), 0},
    {"ADD OUT[1], IMM[0], IN[0]", false, VREF({ const float i[4] = {1.0f, -2.0f, 0.5f, 8.0f}; for (int k = 0; k < 4; ++k) o_[k] = fbits(i[k] + bitsf(a_[k])); (void)b_; (void)c_; }), 0},
    {"MAD OUT[1], IMM[0], IMM[0].yyyy, IN[0]", false, VREF({ const float i[4] = {1.0f, -2.0f, 0.5f, 8.0f}; for (int k = 0; k < 4; ++k) o_[k] = fbits(i[k] * -2.0f + bitsf(a_[k])); (void)b_; (void)c_; }), 0},
    // Integers (IN[0..2] hold integer bits in these cases).
    {"FSEQ OUT[1], IN[0], IN[1]", true, IREF(bitsf(a) == bitsf(b) ? 0xFFFFFFFFu : 0u), 0},
    {"FSNE OUT[1], IN[0], IN[1]", true, IREF(bitsf(a) != bitsf(b) ? 0xFFFFFFFFu : 0u), 0},
    {"FSLT OUT[1], IN[0], IN[1]", true, IREF(bitsf(a) < bitsf(b) ? 0xFFFFFFFFu : 0u), 0},
    {"FSGE OUT[1], IN[0], IN[1]", true, IREF(bitsf(a) >= bitsf(b) ? 0xFFFFFFFFu : 0u), 0},
    {"USEQ OUT[1], IN[0], IN[1]", true, IREF(a == b ? 0xFFFFFFFFu : 0u), 0},
    {"USNE OUT[1], IN[0], IN[1]", true, IREF(a != b ? 0xFFFFFFFFu : 0u), 0},
    {"USLT OUT[1], IN[0], IN[1]", true, IREF(a < b ? 0xFFFFFFFFu : 0u), 0},
    {"USGE OUT[1], IN[0], IN[1]", true, IREF(a >= b ? 0xFFFFFFFFu : 0u), 0},
    {"ISLT OUT[1], IN[0], IN[1]", true, IREF(int32_t(a) < int32_t(b) ? 0xFFFFFFFFu : 0u), 0},
    {"ISGE OUT[1], IN[0], IN[1]", true, IREF(int32_t(a) >= int32_t(b) ? 0xFFFFFFFFu : 0u), 0},
    {"UADD OUT[1], IN[0], IN[1]", true, IREF(a + b), 0},
    {"UADD OUT[1], IN[0], -IN[1]", true, IREF(a - b), 0},
    {"UMUL OUT[1], IN[0], IN[1]", true, IREF(a * b), 0},
    {"UMUL_HI OUT[1], IN[0], IN[1]", true, IREF(uint32_t((uint64_t(a) * uint64_t(b)) >> 32)), 0},
    {"UMAD OUT[1], IN[0], IN[1], IN[2]", true, IREF(a * b + c), 0},
    {"INEG OUT[1], IN[0]", true, IREF(0u - a), 0},
    {"IMAX OUT[1], IN[0], IN[1]", true, IREF(int32_t(a) > int32_t(b) ? a : b), 0},
    {"IMIN OUT[1], IN[0], IN[1]", true, IREF(int32_t(a) < int32_t(b) ? a : b), 0},
    {"UMAX OUT[1], IN[0], IN[1]", true, IREF(a > b ? a : b), 0},
    {"UMIN OUT[1], IN[0], IN[1]", true, IREF(a < b ? a : b), 0},
    {"AND OUT[1], IN[0], IN[1]", true, IREF(a & b), 0},
    {"OR OUT[1], IN[0], -IN[1]", true, IREF(a | (0u - b)), 0},
    {"XOR OUT[1], IN[0], IN[1]", true, IREF(a ^ b), 0},
    {"NOT OUT[1], IN[0]", true, IREF(~a), 0},
    {"SHL OUT[1], IN[0], IN[2]", true, IREF(a << (c & 31u)), 0},
    {"USHR OUT[1], IN[0], IN[2]", true, IREF(a >> (c & 31u)), 0},
    {"ISHR OUT[1], IN[0], IN[2]", true, IREF(uint32_t(int32_t(a) >> (c & 31u))), 0},
    {"AND OUT[1], IN[0], IMM[1]", true, IREF(a & 0xF0F0F0F0u), 0},
    {"I2F OUT[1], IN[0]", true, IREF(fbits(float(int32_t(a)))), 0},
    {"U2F OUT[1], IN[1]", true, IREF(fbits(float(b))), 0},
    {"F2I OUT[1], IN[2]", true, IREF(uint32_t(int32_t(truncf(bitsf(c))))), 0},
    {"F2U OUT[1], |IN[2]|", true, IREF(uint32_t(truncf(fabsf(bitsf(c))))), 0},
    {"UCMP OUT[1], IN[2], IN[0], IN[1]", true, IREF(c ? a : b), 0},
};

void test_alu(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  char context[256];
  for (const AluCase& ac : kAluCases) {
    snprintf(context, sizeof(context), "%s %s: %s", tg.name, compact ? "compact" : "native", ac.text);
    g_context = context;
    char text[1024];
    snprintf(text, sizeof(text),
             "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0..3]\n"
             "IMM[0] FLT32 {1.0, -2.0, 0.5, 8.0}\nIMM[1] UINT32 {4042322160, 4042322160, 4042322160, 4042322160}\n"
             "MOV OUT[0], IN[0]\n%s\nEND\n",
             ac.text);
    Kernel k(arena);
    if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, text, k)) {
      CHECK(false);
      continue;
    }
    VertexRun in;
    in.constants[1][0] = 10.0f;
    in.constants[1][1] = 20.0f;
    in.constants[1][2] = 30.0f;
    in.constants[1][3] = 40.0f;
    for (uint32_t v = 0; v < 8; ++v)
      for (uint32_t c = 0; c < 4; ++c) {
        if (ac.integer) {
          static const uint32_t kInts[] = {0u, 1u, 0xFFFFFFFFu, 0x80000000u, 12345u, 0x7FFFFFFFu, 0xDEADBEEFu, 65536u, 0x0000FFFFu, 3u};
          in.attributes[0][c][v] = kInts[(v + c) % 10] ^ (c * 0x01010101u);
          in.attributes[1][c][v] = kInts[(v * 3 + c + 1) % 10];
          // Shift counts above 31 and floats for the conversions in the third input.
          in.attributes[2][c][v] = (c & 1) ? fbits(float(int32_t(v) - 4) * 3.75f) : (v * 9u + c);
          if (ac.text[0] == 'F' && (ac.text[1] == 'S')) {
            // Float comparisons: equal, ordered and NaN pairs.
            const float fa[] = {1.0f, -2.0f, 0.0f, -0.0f, 5.5f, NAN, 3.0f, -7.25f};
            const float fb[] = {1.0f, 2.0f, -0.0f, 0.0f, -5.5f, 1.0f, NAN, -7.25f};
            in.attributes[0][c][v] = fbits(fa[(v + c) % 8]);
            in.attributes[1][c][v] = fbits(fb[(v + c) % 8]);
          }
          if (ac.text[0] == 'F' && ac.text[1] == '2') in.attributes[2][c][v] = fbits(float(int32_t(v) - 4) * 3.75f + 0.5f * float(c));
          if (ac.text[0] == 'U' && ac.text[1] == 'C') in.attributes[2][c][v] = (v + c) % 3 == 0 ? 0u : (v + 1) << c;
        } else {
          in.attributes[0][c][v] = fbits(float(int32_t(v) - 3) * 0.75f + 0.3f * float(c) - 0.1f);
          in.attributes[1][c][v] = fbits(float(int32_t(c) - 1) * 1.25f - 0.5f * float(v) + 1.0f);
          if (v == 2 && c == 1) in.attributes[1][c][v] = fbits(0.0f);
          if (v == 5 && c == 2) in.attributes[1][c][v] = fbits(-0.0f);
          // Positive for the square roots and logarithms.
          in.attributes[2][c][v] = fbits(0.5f + 0.375f * float(v) + 0.25f * float(c));
        }
      }
    Machine m(d.generation, d.dword_multiply);
    if (!run_vertex(d, k, in, m)) {
      CHECK(false);
      continue;
    }
    for (uint32_t v = 0; v < 8; ++v) {
      const auto* out = urb_slot(m, v, 2);
      CHECK(out != nullptr);
      if (!out) continue;
      uint32_t a[4], b[4], c[4], want[4];
      for (uint32_t i = 0; i < 4; ++i) {
        a[i] = in.attributes[0][i][v];
        b[i] = in.attributes[1][i][v];
        c[i] = in.attributes[2][i][v];
      }
      ac.ref(a, b, c, want);
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t got = fbits(out->v[i]);
        const bool ok = ac.integer ? got == want[i] : (ac.tolerance == 0 ? (got == want[i] || (bitsf(got) == 0 && bitsf(want[i]) == 0)) : near(bitsf(got), bitsf(want[i]), ac.tolerance));
        if (!ok) printf("  [%s] vertex %u component %u: got %08x (%g), want %08x (%g)\n", g_context, v, i, got, bitsf(got), want[i], bitsf(want[i]));
        CHECK(ok);
      }
    }
  }
}

void test_fragment_basic(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  // A constant colour.
  {
    Kernel k(arena);
    const char* text = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 {1.0, 0.5, 0.25, 0.75}\nMOV OUT[0], IMM[0]\nEND\n";
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, text, k)) {
      const uint32_t* t = k.bin.metadata.target;
      CHECK(t[st::kRenderTargetMask] == 1 && t[st::kKills] == 0 && t[st::kSetupInputs] == 0 && t[st::kBarycentricModes] == 0);
      CHECK(k.bin.metadata.color_outputs == 1 && !k.bin.metadata.discards && !k.bin.metadata.writes_depth);
      CHECK(k.bin.metadata.outputs[0].location == 0);
      FragmentRun in;
      default_fragment(in);
      in.dispatch = 0xF3;
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, k, in, m));
      CHECK(m.ended && rt_pixels(m, 0) == 0xF3);
      for (uint32_t c = 0; c < 8; ++c) {
        const auto* p = rt_pixel(m, 0, c);
        if (!((0xF3 >> c) & 1u)) continue;
        CHECK(p && p->last && !p->null_target && p->index == 0 && p->rgba[0] == 1.0f && p->rgba[1] == 0.5f && p->rgba[2] == 0.25f && p->rgba[3] == 0.75f);
      }
    } else {
      CHECK(false);
    }
  }
  // Interpolation: a perspective and a flat input, POSITION and FACE.
  {
    const bool position_xy = d.generation < Generation::Gen12_5;
    char text[1024];
    snprintf(text, sizeof(text),
             "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], POSITION\nDCL IN[2], GENERIC[1], CONSTANT\nDCL IN[3], FACE\n"
             "DCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL TEMP[0]\nDCL CONST[0..2]\n"
             "ADD OUT[0], IN[0], IN[2].wzyx\n"
             "MOV OUT[1].xy, %s\nMOV OUT[1].zw, IN[1]\n"
             "MUL OUT[2], IN[3], CONST[2]\nEND\n",
             position_xy ? "IN[1]" : "CONST[0]");
    Kernel k(arena);
    gpu::ShaderOptions o;
    o.color_targets = 3;
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, text, k, o)) {
      const gpu::ShaderMetadata& md = k.bin.metadata;
      const uint32_t* t = md.target;
      CHECK(t[st::kSetupInputs] == 2 && t[st::kBarycentricModes] == 1 && t[st::kSourceDepth] == 1 && t[st::kSourceW] == 1);
      CHECK(md.inputs[0].location == 0 && md.inputs[2].location == 1 && md.inputs[2].flat);
      CHECK(md.inputs[1].location == gpu::ShaderLink::kNoLocation && md.inputs[3].location == gpu::ShaderLink::kNoLocation);
      CHECK(t[st::kRenderTargetMask] == 7 && md.color_outputs == 7 && md.constant_rows == 3);
      for (bool back : {false, true}) {
        FragmentRun in;
        default_fragment(in);
        in.back_facing = back;
        for (uint32_t c = 0; c < 4; ++c) in.constants[2][c] = 1.0f + float(c);
        Machine m(d.generation, d.dword_multiply);
        CHECK(run_fragment(d, k, in, m));
        CHECK(rt_pixels(m, 0) == 0xFF && rt_pixels(m, 1) == 0xFF && rt_pixels(m, 2) == 0xFF);
        for (uint32_t c = 0; c < 8; ++c) {
          const auto* p0 = rt_pixel(m, 0, c);
          const auto* p1 = rt_pixel(m, 1, c);
          const auto* p2 = rt_pixel(m, 2, c);
          CHECK(p0 && p1 && p2);
          if (!p0 || !p1 || !p2) continue;
          CHECK(!p0->last && !p1->last && p2->last && p0->index == 0 && p1->index == 1 && p2->index == 2);
          for (uint32_t comp = 0; comp < 4; ++comp)
            CHECK(near(p0->rgba[comp], interpolated(in, 0, comp, c) + in.setup[2][3 - comp][2], 1e-5f));
          if (position_xy) {
            const uint32_t s = c / 4, i = c % 4;
            const float x = float((s ? in.x1 : in.x0) + (i & 1)) + 0.5f, y = float((s ? in.y1 : in.y0) + (i >> 1)) + 0.5f;
            CHECK(p1->rgba[0] == x && p1->rgba[1] == y);
          }
          CHECK(p1->rgba[2] == in.depth[c] && near(p1->rgba[3], 1.0f / in.w[c]));
          const float face = back ? -1.0f : 1.0f;
          CHECK(p2->rgba[0] == face * 1.0f && p2->rgba[1] == 0 && p2->rgba[2] == 0 && p2->rgba[3] == 4.0f);
        }
      }
    } else {
      CHECK(false);
    }
  }
}

void test_textures(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  static const char* kText =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\n"
      "DCL OUT[4], COLOR[4]\nDCL SAMP[0..4]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], CUBE_ARRAY, FLOAT\nDCL SVIEW[2], 3D, FLOAT\n"
      "DCL SVIEW[3], 1D_ARRAY, FLOAT\nDCL SVIEW[4], 2D_ARRAY, FLOAT\nDCL TEMP[0..1]\n"
      "TEX OUT[0], IN[0], SAMP[0], 2D\n"
      "TEX OUT[1], IN[0].yxzw, SAMP[1], CUBE_ARRAY\n"
      "TXL OUT[2], IN[0], SAMP[2], 3D\n"
      "TXB TEMP[0], IN[0], SAMP[3], 1D_ARRAY\n"
      "MOV_SAT OUT[3], TEMP[0]\n"
      "TEX OUT[4].xz, IN[0], SAMP[4], 2D_ARRAY\n"
      "END\n";
  Kernel k(arena);
  gpu::ShaderOptions o;
  o.color_targets = 5;
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kText, k, o)) {
    CHECK(false);
    return;
  }
  CHECK(k.bin.metadata.samplers_used == 0x1F);
  FragmentRun in;
  default_fragment(in);
  Machine m(d.generation, d.dword_multiply);
  if (!run_fragment(d, k, in, m)) {
    CHECK(false);
    return;
  }
  CHECK(m.sampler_count == 5);
  if (m.sampler_count != 5) return;
  // Gen5 numbering: sample 0, sample_b 1, sample_l 2; SIMD8; binding table base + sampler; no header.
  const uint32_t types[5] = {0, 0, 2, 1, 0};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK(m.sampler[i].type == types[i] && m.sampler[i].bti == kShaderTextureBindingBase + i && m.sampler[i].sampler == i);
    CHECK(m.sampler[i].simd == 1 && !m.sampler[i].header);
  }
  // Payload lengths: 2D u, v; cube array u, v, r, ai; 3D sample_l lod, u, v, r; 1D array sample_b bias, u, v; 2D array u, v, r.
  if (m.sampler[0].mlen != 2 || m.sampler[1].mlen != 4 || m.sampler[2].mlen != 4 || m.sampler[3].mlen != 3 || m.sampler[4].mlen != 3)
    printf("  [%s] sampler lengths %u %u %u %u %u\n", g_context, m.sampler[0].mlen, m.sampler[1].mlen, m.sampler[2].mlen, m.sampler[3].mlen,
           m.sampler[4].mlen);
  CHECK(m.sampler[0].mlen == 2 && m.sampler[1].mlen == 4 && m.sampler[2].mlen == 4 && m.sampler[3].mlen == 3 && m.sampler[4].mlen == 3);
  for (uint32_t c = 0; c < 8; ++c) {
    float v[4];
    for (uint32_t comp = 0; comp < 4; ++comp) v[comp] = interpolated(in, 0, comp, c);
    const auto* p0 = rt_pixel(m, 0, c);
    const auto* p1 = rt_pixel(m, 1, c);
    const auto* p2 = rt_pixel(m, 2, c);
    const auto* p3 = rt_pixel(m, 3, c);
    const auto* p4 = rt_pixel(m, 4, c);
    CHECK(p0 && p1 && p2 && p3 && p4);
    if (!p0 || !p1 || !p2 || !p3 || !p4) continue;
    CHECK(near(p0->rgba[0], v[0]) && near(p0->rgba[1], v[1]) && p0->rgba[2] == 0 && p0->rgba[3] == 0);
    CHECK(near(p1->rgba[0], v[1]) && near(p1->rgba[1], v[0]) && near(p1->rgba[2], v[2]) && near(p1->rgba[3], v[3]));
    CHECK(near(p2->rgba[0], v[3]) && near(p2->rgba[1], v[0]) && near(p2->rgba[2], v[1]) && near(p2->rgba[3], v[2]));
    CHECK(near(p3->rgba[0], sat(v[3])) && near(p3->rgba[1], sat(v[0])) && near(p3->rgba[2], sat(v[1])) && p3->rgba[3] == 0);
    CHECK(near(p4->rgba[0], v[0]) && near(p4->rgba[2], v[2]));
  }
  // A vertex shader samples with sample_l at LOD 0.
  static const char* kVertex =
      "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
      "MOV OUT[0], IN[0]\nTEX OUT[1], IN[0], SAMP[0], 2D\nEND\n";
  Kernel kv(arena);
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, kVertex, kv)) {
    CHECK(false);
    return;
  }
  VertexRun vin;
  for (uint32_t v = 0; v < 8; ++v)
    for (uint32_t c = 0; c < 4; ++c) vin.attributes[0][c][v] = fbits(float(v) + 0.25f * float(c));
  Machine mv(d.generation, d.dword_multiply);
  CHECK(run_vertex(d, kv, vin, mv));
  CHECK(mv.sampler_count == 1 && mv.sampler[0].type == 2 && mv.sampler[0].mlen == 3);
  for (uint32_t v = 0; v < 8; ++v) {
    const auto* s = urb_slot(mv, v, 2);
    CHECK(s && s->v[0] == 0.0f && s->v[1] == float(v) && s->v[2] == float(v) + 0.25f);
  }
}

void test_discard_and_flow(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  // KILL_IF on any negative component (NaN is not negative), then KILL inside an IF; the render targets see the live pixels only.
  static const char* kKill =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL TEMP[0]\nDCL CONST[0]\n"
      "SUB TEMP[0], IN[0], CONST[0]\n"
      "KILL_IF TEMP[0]\n"
      "IF IN[1].xxxx\n"
      "  KILL\n"
      "ENDIF\n"
      "MOV OUT[0], IN[0]\nMOV OUT[1], TEMP[0]\nEND\n";
  Kernel k(arena);
  gpu::ShaderOptions o;
  o.color_targets = 2;
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kKill, k, o)) {
    CHECK(false);
    return;
  }
  CHECK(k.bin.metadata.discards && k.bin.metadata.target[st::kKills] == 1);
  for (uint32_t variant = 0; variant < 2; ++variant) {
    FragmentRun in;
    default_fragment(in);
    in.dispatch = 0xEF;   // channel 4 not dispatched
    // IN[0].x rises with the channel: the threshold on x kills the low channels; y, z and w stay above theirs.
    in.constants[0][0] = 1.6f;
    in.constants[0][1] = -100.0f;
    in.constants[0][2] = -100.0f;
    in.constants[0][3] = -100.0f;
    // The flat input: zero, or nonzero to kill everything left.
    in.setup[1][0][2] = variant ? 1.0f : 0.0f;
    uint32_t expect = 0;
    for (uint32_t c = 0; c < 8; ++c) {
      const float x = interpolated(in, 0, 0, c) - 1.6f;
      if (((in.dispatch >> c) & 1u) && !(x < 0)) expect |= 1u << c;
    }
    if (variant) expect = 0;
    Machine m(d.generation, d.dword_multiply);
    CHECK(run_fragment(d, k, in, m));
    CHECK(m.ended);
    CHECK(rt_pixels(m, 0) == expect && rt_pixels(m, 1) == expect);
    CHECK(expect == 0 || expect != (in.dispatch & 0xFFu));   // the threshold killed some
    for (uint32_t c = 0; c < 8; ++c) {
      const auto* p = rt_pixel(m, 0, c);
      if (p) CHECK(near(p->rgba[1], interpolated(in, 0, 1, c)));
    }
  }
  // NaN: KILL_IF of a NaN keeps the pixel.
  {
    static const char* kNan =
        "FRAG\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\nKILL_IF CONST[0]\nMOV OUT[0], CONST[0].yyyy\nEND\n";
    Kernel kn(arena);
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kNan, kn)) {
      FragmentRun in;
      default_fragment(in);
      in.constants[0][0] = NAN;
      in.constants[0][1] = 2.0f;
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, kn, in, m));
      CHECK(rt_pixels(m, 0) == 0xFF);
      in.constants[0][3] = -1.0f;
      Machine m2(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, kn, in, m2));
      CHECK(rt_pixels(m2, 0) == 0 && m2.ended);
    } else {
      CHECK(false);
    }
  }
  // Nested IF / ELSE with divergent channels, and an IF whose every channel fails.
  static const char* kFlow =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[0]\nDCL TEMP[0..2]\nDCL CONST[0]\n"
      "IMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n"
      "MOV TEMP[0], IMM[0].xxxx\n"
      "SGT TEMP[1], IN[0], CONST[0]\n"
      "IF TEMP[1].xxxx\n"
      "  IF TEMP[1].yyyy\n"
      "    MOV TEMP[0].x, IMM[0].yyyy\n"
      "  ELSE\n"
      "    MOV TEMP[0].x, IMM[0].zzzz\n"
      "    IF IMM[0].xxxx\n"
      "      ADD TEMP[0].y, TEMP[0].yyyy, IMM[0].wwww\n"
      "    ENDIF\n"
      "  ENDIF\n"
      "ELSE\n"
      "  MOV TEMP[0].x, IMM[0].wwww\n"
      "  SLT TEMP[2], IN[0], -CONST[0]\n"
      "  UIF TEMP[2].wwww\n"
      "    MOV TEMP[0].z, IMM[0].zzzz\n"
      "  ENDIF\n"
      "ENDIF\n"
      "MOV OUT[0], TEMP[0]\nEND\n";
  Kernel kf(arena);
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kFlow, kf)) {
    CHECK(false);
    return;
  }
  for (uint32_t variant = 0; variant < 3; ++variant) {
    FragmentRun in;
    default_fragment(in);
    // Thresholds that split the channels: x against 1.3 (variant 0), all pass (1), none pass (2).
    const float tx = variant == 0 ? 1.3f : (variant == 1 ? -100.0f : 100.0f);
    in.constants[0][0] = tx;
    in.constants[0][1] = 2.4f;
    in.constants[0][2] = 0.0f;
    in.constants[0][3] = -4.0f;
    Machine m(d.generation, d.dword_multiply);
    CHECK(run_fragment(d, kf, in, m));
    CHECK(rt_pixels(m, 0) == 0xFF);
    for (uint32_t c = 0; c < 8; ++c) {
      float v[4];
      for (uint32_t comp = 0; comp < 4; ++comp) v[comp] = interpolated(in, 0, comp, c);
      float want[4] = {1, 1, 1, 1};
      if (v[0] > tx) {
        if (v[1] > 2.4f) want[0] = 2;
        else {
          want[0] = 3;
          want[1] = 5;
        }
      } else {
        want[0] = 4;
        if (v[3] < 4.0f) want[2] = 3;
      }
      const auto* p = rt_pixel(m, 0, c);
      CHECK(p && p->rgba[0] == want[0] && p->rgba[1] == want[1] && p->rgba[2] == want[2] && p->rgba[3] == want[3]);
    }
  }
}

void test_targets(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  // COLOR0 to every target, with the computed depth.
  {
    static const char* kText =
        "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\n"
        "MOV OUT[0], IN[0]\nMUL OUT[1].z, IN[0].xxxx, IN[0].yyyy\nEND\n";
    Kernel k(arena);
    gpu::ShaderOptions o;
    o.color_targets = 3;
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kText, k, o)) {
      CHECK(k.bin.metadata.writes_depth && k.bin.metadata.target[st::kComputedDepth] == 1 && k.bin.metadata.color_outputs == 7);
      FragmentRun in;
      default_fragment(in);
      in.dispatch = 0x5A;
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, k, in, m));
      for (uint32_t t = 0; t < 3; ++t) {
        CHECK(rt_pixels(m, t) == 0x5A);
        for (uint32_t c = 0; c < 8; ++c) {
          const auto* p = rt_pixel(m, t, c);
          if (!p) continue;
          CHECK(p->last == (t == 2) && p->index == t && near(p->rgba[2], interpolated(in, 0, 2, c)));
          CHECK(near(p->depth, interpolated(in, 0, 0, c) * interpolated(in, 0, 1, c)));
        }
      }
    } else {
      CHECK(false);
    }
  }
  // A gap: COLOR[2] only (render target 2 alone, no write to 0 or 1).
  {
    static const char* kText = "FRAG\nDCL OUT[0], COLOR[2]\nIMM[0] FLT32 {0.0, 1.0, 0.0, 1.0}\nMOV OUT[0], IMM[0]\nEND\n";
    Kernel k(arena);
    gpu::ShaderOptions o;
    o.color_targets = 4;
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kText, k, o)) {
      CHECK(k.bin.metadata.color_outputs == 4 && k.bin.metadata.outputs[0].location == 2);
      FragmentRun in;
      default_fragment(in);
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, k, in, m));
      CHECK(rt_pixels(m, 2) == 0xFF && rt_pixels(m, 0) == 0 && rt_pixels(m, 1) == 0 && m.rt_count == 8);
      const auto* p = rt_pixel(m, 2, 3);
      CHECK(p && p->last && p->index == 2 && p->rgba[1] == 1.0f);
    } else {
      CHECK(false);
    }
  }
  // No colour at all: one null render target write with the depth.
  {
    static const char* kText = "FRAG\nDCL OUT[0], POSITION\nDCL CONST[0]\nMOV OUT[0].z, CONST[0].xxxx\nEND\n";
    Kernel k(arena);
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kText, k)) {
      CHECK(k.bin.metadata.color_outputs == 0 && k.bin.metadata.target[st::kRenderTargetMask] == 0);
      FragmentRun in;
      default_fragment(in);
      in.constants[0][0] = 0.125f;
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, k, in, m));
      CHECK(m.rt_count == 8 && m.ended);
      for (uint32_t i = 0; i < m.rt_count; ++i) CHECK(m.rt[i].null_target && m.rt[i].last && m.rt[i].depth == 0.125f);
    } else {
      CHECK(false);
    }
  }
}

void test_failures(drivertest::DmaArena& arena) {
  g_context = "failures";
  const DeviceTraits gen9 = default_device_traits(Generation::Gen9);
  gpu::ShaderOptions options;
  const auto run = [&](const DeviceTraits& d, gpu::ShaderBackendStage stage, const char* text, const gpu::ShaderOptions& o, const char** message = nullptr,
                       uint32_t* line = nullptr) {
    const IntelEuShaderBackend backend(arena, d);
    gpu::ShaderBinary out(arena);
    gpu::ShaderSource src;
    src.stage = stage;
    src.text = StringView(text);
    const gpu::ShaderError e = backend.compile(src, o, out);
    if (message) *message = out.message;
    if (line) *line = out.line;
    return e;
  };
  const auto V = gpu::ShaderBackendStage::Vertex;
  const auto F = gpu::ShaderBackendStage::Fragment;
  // Generations and stages.
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    const IntelEuShaderBackend b(arena, default_device_traits(g));
    const bool have = g >= Generation::Gen8 && g <= Generation::Gen12_5;
    CHECK(shader_backend_supports(g) == have && b.supports(V) == have && b.supports(F) == have);
    CHECK(!b.supports(gpu::ShaderBackendStage::Compute) && !b.supports(gpu::ShaderBackendStage::Geometry));
    CHECK(b.name() != nullptr && (strstr(b.name(), "no code generator") != nullptr) == !have);
    if (!have) CHECK(run(default_device_traits(g), V, "VERT\nEND\n", options) == gpu::ShaderError::BadArgument);
  }
  CHECK(run(gen9, gpu::ShaderBackendStage::Compute, "VERT\nEND\n", options) == gpu::ShaderError::BadArgument);
  // Partial programs.
  gpu::ShaderOptions piece;
  piece.standalone = false;
  CHECK(run(gen9, V, "VERT\nEND\n", piece) == gpu::ShaderError::Unsupported);
  // No text, a parse error with its line, the other stage.
  CHECK(run(gen9, V, "", options) == gpu::ShaderError::BadArgument);
  const char* message = nullptr;
  uint32_t line = 0;
  CHECK(run(gen9, V, "VERT\nDCL OUT[0], POSITION\nFOO OUT[0]\nEND\n", options, &message, &line) == gpu::ShaderError::Parse && line == 3);
  CHECK(run(gen9, F, "VERT\nEND\n", options) == gpu::ShaderError::BadArgument);
  // Registers that are not declared.
  CHECK(run(gen9, V, "VERT\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", options) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nDCL OUT[0], POSITION\nMOV OUT[1], IMM[0]\nEND\n", options) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nDCL OUT[0], POSITION\nMOV OUT[0], IMM[3]\nEND\n", options) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nDCL OUT[0], POSITION\nMOV OUT[0], CONST[64]\nEND\n", options) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nDCL OUT[0], POSITION\nMOV TEMP[128], CONST[0]\nEND\n", options) == gpu::ShaderError::Parse);
  // Unbalanced IF.
  CHECK(run(gen9, V, "VERT\nDCL CONST[0]\nIF CONST[0].xxxx\nEND\n", options, &message, &line) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nENDIF\nEND\n", options) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nDCL CONST[0]\nIF CONST[0].xxxx\nELSE\nELSE\nENDIF\nEND\n", options) == gpu::ShaderError::Parse);
  CHECK(run(gen9, V, "VERT\nELSE\nEND\n", options) == gpu::ShaderError::Parse);
  // Stage rules.
  CHECK(run(gen9, V, "VERT\nKILL\nEND\n", options, &message) == gpu::ShaderError::Unsupported);
  CHECK(run(gen9, V, "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL SAMP[0]\nTXB OUT[0], IN[0], SAMP[0]\nEND\n", options) ==
        gpu::ShaderError::Unsupported);
  CHECK(run(gen9, F, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\n"
                     "TXL OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(gen9, V, "VERT\nDCL IN[0], FACE\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(gen9, F, "FRAG\nDCL IN[0], VERTEXID\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(gen9, F, "FRAG\nDCL OUT[0], GENERIC[0]\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(gen9, F, "FRAG\nDCL OUT[0], COLOR[8]\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(gen9, V, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nUADD_SAT OUT[0], IN[0], IN[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  // Gen12.5: POSITION.xy is refused, .zw is fine.
  const DeviceTraits dg2 = platform_device_traits(Platform::Dg2).value_or(DeviceTraits{});
  CHECK(run(dg2, F, "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(dg2, F, "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0].zwzw\nEND\n", options) == gpu::ShaderError::None);
  // Too many live values: 100 temporaries of four components all live at once.
  {
    std::vector<char> text;
    const auto put = [&](const char* s) { text.insert(text.end(), s, s + strlen(s)); };
    char l[96];
    put("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..100]\nMOV TEMP[100], IN[0]\n");
    for (int i = 0; i < 100; ++i) {
      snprintf(l, sizeof(l), "MOV TEMP[%d], IN[0]\n", i);
      put(l);
    }
    for (int i = 0; i < 100; ++i) {
      snprintf(l, sizeof(l), "ADD TEMP[100], TEMP[100], TEMP[%d]\n", i);
      put(l);
    }
    put("MOV OUT[0], TEMP[100]\nEND\n");
    text.push_back('\0');
    CHECK(run(gen9, V, text.data(), options, &message) == gpu::ShaderError::TooLarge);
    // A short program fits.
    CHECK(run(gen9, V, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", options) == gpu::ShaderError::None);
  }
  // max_code_bytes.
  gpu::ShaderOptions small;
  small.max_code_bytes = 32;
  CHECK(run(gen9, V, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", small) == gpu::ShaderError::TooLarge);
  // Out of memory at every allocation of a compile.
  {
    const char* text = "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0]\nDCL SAMP[0]\nTEX TEMP[0], IN[0], SAMP[0]\n"
                       "KILL_IF TEMP[0]\nMOV OUT[0], TEMP[0]\nEND\n";
    // The program is parsed first: the shared parser reports its own out-of-memory as a parse error (integration request in the
    // status file), so the walk covers the back end's allocations.
    gcn::TgsiShader parsed(arena);
    const char* parse_error = nullptr;
    uint32_t parse_line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text), &parsed, &parse_error, &parse_line));
    uint32_t oom = 0, ok = 0;
    for (uint32_t n = 0; n < 400 && ok == 0; ++n) {
      const IntelEuShaderBackend backend(arena, gen9);
      gpu::ShaderBinary out(arena);
      gpu::ShaderSource src;
      src.stage = F;
      src.parsed = &parsed;
      arena.fail_after(n);
      const gpu::ShaderError e = backend.compile(src, options, out);
      arena.clear_failures();
      if (e == gpu::ShaderError::OutOfMemory) ++oom;
      else if (e == gpu::ShaderError::None) ++ok;
      else {
        printf("  out of memory after %u: %s (%s)\n", n, gpu::shader_error_name(e), out.message);
        CHECK(false);
        break;
      }
    }
    CHECK(oom > 0 && ok == 1);
  }
  // The parsed form is taken as it is, and must be of the right stage.
  {
    gcn::TgsiShader parsed(arena);
    const char* error = nullptr;
    uint32_t l = 0;
    CHECK(gcn::parse_tgsi(arena, StringView("FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n"), &parsed, &error, &l));
    const IntelEuShaderBackend backend(arena, gen9);
    gpu::ShaderBinary out(arena);
    gpu::ShaderSource src;
    src.stage = F;
    src.parsed = &parsed;
    CHECK(backend.compile(src, options, out) == gpu::ShaderError::None && out.code.size() > 0);
    src.stage = V;
    CHECK(backend.compile(src, options, out) == gpu::ShaderError::BadArgument);
  }
}

// compile() is const and reentrant (contract 4.4): one back end shared by several threads must give every thread the binary a lone
// compile gives. Run under TSan as well as ASan/UBSan.
void test_concurrent_compiles(drivertest::DmaArena& arena) {
  static const char* kProgram =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\n"
      "DCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0..1]\nDCL CONST[0]\n"
      "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
      "SUB TEMP[1], TEMP[0], CONST[0]\n"
      "KILL_IF TEMP[1]\n"
      "IF IN[1].xxxx\n  MUL TEMP[0], TEMP[0], IN[0]\nELSE\n  MAD TEMP[0], TEMP[0], IN[0], CONST[0]\nENDIF\n"
      "MOV OUT[0], TEMP[0]\nEND\n";
  for (const Target& tg : kTargets) {
    const DeviceTraits d = device_for(tg);
    const IntelEuShaderBackend backend(arena, d);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView(kProgram);
    gpu::ShaderBinary reference(arena);
    if (backend.compile(src, {}, reference) != gpu::ShaderError::None) {
      CHECK(false);
      continue;
    }
    const ConstByteView want = reference.code.view();
    constexpr uint32_t kThreads = 4, kRounds = 12;
    uint32_t mismatches[kThreads] = {};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t] {
        for (uint32_t r = 0; r < kRounds; ++r) {
          gpu::ShaderBinary bin(arena);
          const gpu::ShaderError e = backend.compile(src, {}, bin);
          const ConstByteView got = bin.code.view();
          bool same = e == gpu::ShaderError::None && got.size() == want.size();
          for (uint32_t i = 0; same && i < got.size(); ++i) same = got[i] == want[i];
          for (uint32_t w = 0; same && w < gpu::ShaderMetadata::kTargetWords; ++w) same = bin.metadata.target[w] == reference.metadata.target[w];
          mismatches[t] += !same;
        }
      });
    }
    for (std::thread& th : threads) th.join();
    for (const uint32_t m : mismatches) CHECK(m == 0);
  }
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  char context[128];
  for (const Target& t : kTargets) {
    for (const bool compact : {true, false}) {
      snprintf(context, sizeof(context), "%s %s", t.name, compact ? "compact" : "native");
      g_context = context;
      test_vertex_copy(arena, t, compact);
      test_fragment_basic(arena, t, compact);
      test_textures(arena, t, compact);
      test_discard_and_flow(arena, t, compact);
      test_targets(arena, t, compact);
      test_alu(arena, t, compact);
      g_context = context;
    }
  }
  test_failures(arena);
  g_context = "concurrent compiles";
  test_concurrent_compiles(arena);
  if (g_failed) {
    printf("IntelEuShaderBackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuShaderBackendTest: all passed\n");
  return 0;
}
