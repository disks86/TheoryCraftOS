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
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuWorkarounds.hpp"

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
  uint8_t simd;   // the fragment dispatch width
};
constexpr Target kTargets[] = {
    {Generation::Gen8, Platform::Unknown, "Broadwell", 8},          {Generation::Gen8, Platform::Cherryview, "Cherryview", 8},
    {Generation::Gen9, Platform::Unknown, "Skylake", 8},            {Generation::Gen9, Platform::Broxton, "Broxton", 8},
    {Generation::Gen11, Platform::IceLake, "Ice Lake", 8},          {Generation::Gen12, Platform::TigerLake, "Tiger Lake", 8},
    {Generation::Gen12_5, Platform::Dg2, "DG2", 8},                 {Generation::Gen12_5, Platform::MeteorLake, "Meteor Lake", 8},
    {Generation::Gen8, Platform::Unknown, "Broadwell SIMD16", 16},  {Generation::Gen8, Platform::Unknown, "Broadwell SIMD32", 32},
    {Generation::Gen9, Platform::Unknown, "Skylake SIMD16", 16},    {Generation::Gen11, Platform::IceLake, "Ice Lake SIMD32", 32},
    {Generation::Gen12, Platform::TigerLake, "Tiger Lake SIMD16", 16}, {Generation::Gen12, Platform::TigerLake, "Tiger Lake SIMD32", 32},
    {Generation::Gen12_5, Platform::Dg2, "DG2 SIMD16", 16},         {Generation::Gen12_5, Platform::MeteorLake, "Meteor Lake SIMD32", 32},
    {Generation::Xe2, Platform::LunarLake, "Lunar Lake", 16},       {Generation::Xe2, Platform::Battlemage, "Battlemage SIMD32", 32},
    {Generation::Xe3, Platform::PantherLake, "Panther Lake", 16},   {Generation::Xe3, Platform::PantherLake, "Panther Lake SIMD32", 32},
    {Generation::Xe3P, Platform::Unknown, "Xe3P", 16},              {Generation::Xe3P, Platform::Unknown, "Xe3P SIMD32", 32},
    {Generation::Gen6, Platform::Unknown, "Sandy Bridge", 8},       {Generation::Gen6, Platform::Unknown, "Sandy Bridge SIMD16", 16},
    {Generation::Gen7, Platform::Unknown, "Ivy Bridge", 8},         {Generation::Gen7, Platform::Unknown, "Ivy Bridge SIMD16", 16},
    {Generation::Gen7, Platform::Unknown, "Ivy Bridge SIMD32", 32}, {Generation::Gen7_5, Platform::Unknown, "Haswell", 8},
    {Generation::Gen7_5, Platform::Unknown, "Haswell SIMD16", 16},  {Generation::Gen7_5, Platform::Unknown, "Haswell SIMD32", 32},
};

DeviceTraits device_for(const Target& t) {
  if (t.p != Platform::Unknown) return platform_device_traits(t.p).value_or(DeviceTraits{});
  return default_device_traits(t.g);
}

// The widths of the target being tested: vertex kernels are SIMD8 from Gen8 to Gen12.5 and SIMD16 from Xe2 (the narrowest dispatch
// there), fragment kernels the target's width. Before Gen8 a vertex thread is 4x2 (11.12.8): two vertices, g_vl = 2.
static uint32_t g_vl = 8, g_fl = 8;
static bool g_vec4 = false;
// The VUE slot of OUT[1] in the vertex tests that write POSITION and one GENERIC: after the header and the position, and on Gen4 and
// Gen5 the NDC position too (11.12.8).
static uint32_t g_out = 2;
static bool g_gen45 = false;
static uint8_t g_simd = 0;   // the back end's fragment_simd setting (0: its default)
static Gen4FragmentState g_gen4_state;   // the Gen4/5 fragment pipeline state the kernels are compiled for
static Generation g_generation = Generation::Gen9;
uint32_t lanes() { return g_fl >= 32 ? 0xFFFFFFFFu : (1u << g_fl) - 1u; }
uint32_t vertex_lanes() { return g_vl >= 32 ? 0xFFFFFFFFu : (1u << g_vl) - 1u; }
// A byte pattern repeated over the fragment lanes.
uint32_t rep(uint8_t b) { return (uint32_t(b) * 0x01010101u) & lanes(); }
uint32_t register_bytes(const DeviceTraits& d) { return d.generation >= Generation::Xe2 ? 64u : 32u; }
void set_target(const Target& t) {
  g_vec4 = t.g < Generation::Gen8;
  g_gen45 = t.g <= Generation::Gen5;
  g_out = g_gen45 ? 3u : 2u;
  g_vl = t.g >= Generation::Xe2 ? 16u : (g_vec4 ? 2u : 8u);
  g_fl = t.simd;
  g_simd = t.simd;
  g_generation = t.g;
  g_gen4_state = Gen4FragmentState{};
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

void test_vertex_texture(drivertest::DmaArena& arena, const Target& tg, bool compact);

bool compile(drivertest::DmaArena& arena, const DeviceTraits& d, bool compact, gpu::ShaderBackendStage stage, const char* text, Kernel& k,
             const gpu::ShaderOptions& options = {}) {
  ShaderBackendConfig config;
  config.compaction = compact;
  config.fragment_simd = g_simd;
  config.gen4_fragment = g_gen4_state;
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

// --- vertex payload (11.12.1): r0, r1 handles, constants (two rows per 32 bytes), one register per component of each element ----------
// Before Gen8 (11.12.8, 4x2): r0, constants from r1, then one register per element: vertex 0's vec4 in DW0 to DW3, vertex 1's in DW4 to
// DW7; channels 0 to 3 are vertex 0, 4 to 7 vertex 1.

struct VertexRun {
  float constants[64][4] = {};
  uint32_t attributes[17][4][16] = {};   // element, component, vertex: bits
  uint32_t vertices = 0xFFFF;
};

// The scratch pointer the payload's r0.5 carries (bits 31:10; the low bits hold FFTID and must be masked off).
constexpr uint32_t kScratchPointer = 0x00ABC400u | 0x17u;

bool run_vertex(const DeviceTraits& d, Kernel& k, const VertexRun& in, Machine& m) {
  const uint32_t* t = k.bin.metadata.target;
  // Independent layout: the document's order.
  const uint32_t rows_per_reg = register_bytes(d) / 16u;
  const uint32_t rows = k.bin.metadata.constant_rows;
  uint32_t cregs = (rows + rows_per_reg - 1) / rows_per_reg;
  if (g_vec4) {
    // Gen4 and Gen5 push at least one register of constants (11.12.8 rule 2).
    if (g_gen45 && cregs == 0) cregs = 1;
    CHECK(t[st::kConstantStart] == 1 && t[st::kConstantRegisters] == cregs);
    CHECK(t[st::kInputStart] == 1 + cregs && t[st::kInputRegisters] == t[st::kVertexElements]);
    CHECK(t[st::kPayloadRegisters] == 1 + cregs + t[st::kVertexElements]);
    CHECK(t[st::kGeneration] == static_cast<uint32_t>(d.generation) && t[st::kDispatchSimd] == 4 && t[st::kRegistersUsed] <= 128);
    m.dispatch = (in.vertices & 1u ? 0x0Fu : 0u) | (in.vertices & 2u ? 0xF0u : 0u);
    m.set_dword(0, 5, kScratchPointer);
    for (uint32_t r = 0; r < rows; ++r)
      for (uint32_t c = 0; c < 4; ++c) m.set_fl(1 + r / 2, (r % 2) * 4 + c, in.constants[r][c]);
    for (uint32_t e = 0; e < t[st::kVertexElements]; ++e)
      for (uint32_t c = 0; c < 4; ++c)
        for (uint32_t v = 0; v < 2; ++v) m.set_dword(1 + cregs + e, 4 * v + c, in.attributes[e][c][v]);
    const bool ok = m.run(k.code.data(), static_cast<uint32_t>(k.code.size()));
    if (!ok) printf("  [%s] model: %s (op %u exec %u a16 %u dst file %u nr %u sub %u type %u)\n", g_context, m.error ? m.error : "?", m.fault ? unsigned(m.fault->op) : 0u, m.fault ? m.fault->exec_size : 0u, m.fault ? unsigned(m.fault->align16) : 0u, m.fault ? unsigned(m.fault->dst.file) : 0u, m.fault ? m.fault->dst.nr : 0u, m.fault ? m.fault->dst.subnr : 0u, m.fault ? unsigned(m.fault->dst.type) : 0u);
    return ok;
  }
  CHECK(t[st::kConstantStart] == 2 && t[st::kConstantRegisters] == cregs);
  CHECK(t[st::kInputStart] == 2 + cregs && t[st::kInputRegisters] == 4 * t[st::kVertexElements]);
  CHECK(t[st::kPayloadRegisters] == 2 + cregs + 4 * t[st::kVertexElements]);
  CHECK(t[st::kGeneration] == static_cast<uint32_t>(d.generation) && t[st::kDispatchSimd] == g_vl && t[st::kRegistersUsed] <= register_limit(d.generation, d.registers_per_thread));
  m.dispatch = in.vertices & vertex_lanes();
  m.set_dword(0, 5, kScratchPointer);
  for (uint32_t c = 0; c < g_vl; ++c) m.set_dword(1, c, 0x100 + c);
  for (uint32_t r = 0; r < rows; ++r)
    for (uint32_t c = 0; c < 4; ++c) m.set_fl(2 + r / rows_per_reg, (r % rows_per_reg) * 4 + c, in.constants[r][c]);
  for (uint32_t e = 0; e < t[st::kVertexElements]; ++e)
    for (uint32_t c = 0; c < 4; ++c)
      for (uint32_t v = 0; v < g_vl; ++v) m.set_dword(2 + cregs + 4 * e + c, v, in.attributes[e][c][v]);
  const bool ok = m.run(k.code.data(), static_cast<uint32_t>(k.code.size()));
  if (!ok) printf("  [%s] model: %s (op %u exec %u offset %u dst file %u nr %u sub %u type %u)\n", g_context, m.error ? m.error : "?", m.fault ? unsigned(m.fault->op) : 0u, m.fault ? m.fault->exec_size : 0u, m.fault ? m.fault->channel_offset : 0u, m.fault ? unsigned(m.fault->dst.file) : 0u, m.fault ? m.fault->dst.nr : 0u, m.fault ? m.fault->dst.subnr : 0u, m.fault ? unsigned(m.fault->dst.type) : 0u);
  return ok;
}

const fake_intel_eu_shader::UrbWrite* urb_slot(const Machine& m, uint32_t vertex, uint32_t slot) {
  for (uint32_t i = 0; i < m.urb_count; ++i)
    if (m.urb[i].handle == 0x100 + vertex && m.urb[i].slot == slot) return &m.urb[i];
  return nullptr;
}

// --- fragment payload (11.12.5 before Xe2, 11.12.6 from Xe2), SIMD8, SIMD16 or SIMD32 ------------------------------------------------

struct FragmentRun {
  uint32_t dispatch = 0xFFFFFFFFu;
  bool back_facing = false;
  float constants[64][4] = {};
  float b1[32] = {}, b2[32] = {};
  float depth[32] = {}, w[32] = {};
  float setup[16][4][3] = {};   // input, component: delta 1, delta 2, constant
  uint16_t xs[8] = {}, ys[8] = {};   // the top-left pixel of each subspan
  // Gen4 and Gen5 (11.12.9): the plane origin in r1.0 and r1.1, the 1/W plane of the position (setup input 0, .w: dx, dy, constant),
  // whether line antialiasing is on for the primitive (r1.6 bit 26), the destination depth of the payload. The setup planes of the
  // inputs are then in pixel deltas: setup[i][c] = (dx coefficient, dy coefficient, constant), the value divided by W at the vertices.
  float x0 = 10.0f, y0 = 20.0f;
  float pos_w[3] = {0.01f, 0.02f, 0.5f};
  bool aa_on = false;
  float dest_depth[32] = {};
};

void default_fragment(FragmentRun& r) {
  for (uint32_t c = 0; c < 32; ++c) {
    r.b1[c] = 0.1f * float(c);
    r.b2[c] = 0.05f * float(c) + 0.2f;
    r.depth[c] = 0.5f + 0.01f * float(c);
    r.w[c] = 2.0f + float(c);
    r.dest_depth[c] = 0.9f - 0.01f * float(c);
  }
  for (uint32_t i = 0; i < 16; ++i)
    for (uint32_t k = 0; k < 4; ++k) {
      r.setup[i][k][0] = 1.0f + float(i) + float(k);
      r.setup[i][k][1] = 2.0f - 0.5f * float(k);
      r.setup[i][k][2] = 0.25f * float(k) + float(i);
    }
  for (uint32_t s = 0; s < 8; ++s) {
    r.xs[s] = static_cast<uint16_t>(10 + 2 * s);
    r.ys[s] = static_cast<uint16_t>(20 + 2 * (s / 4));
  }
}
// Gen4 and Gen5: the pixel's deltas from the plane origin (the pixel positions of the subspans, 11.12.5) and a plane evaluated there
// the way the kernel does: PLN (G45, Gen5) or LINE then MAC (Gen4).
void gen4_deltas(const FragmentRun& r, uint32_t c, float& dx, float& dy) {
  const uint32_t s = c / 4, i = c % 4;
  dx = float(r.xs[s] + (i & 1)) - r.x0;
  dy = float(r.ys[s] + (i >> 1)) - r.y0;
}
float gen4_plane(const float plane[3], float dx, float dy) {
  if (g_generation == Generation::Gen4) return (plane[0] * dx + plane[2]) + plane[1] * dy;
  return plane[0] * dx + plane[1] * dy + plane[2];
}
// POSITION.w: 1 / the clip-space W; on Gen4 and Gen5 the interpolated 1/W plane of the position.
float position_w(const FragmentRun& r, uint32_t c) {
  if (!g_gen45) return 1.0f / r.w[c];
  float dx, dy;
  gen4_deltas(r, c, dx, dy);
  return gen4_plane(r.pos_w, dx, dy);
}
float interpolated(const FragmentRun& r, uint32_t input, uint32_t comp, uint32_t c) {
  if (g_gen45) {
    // Perspective: the plane of the attribute over W, times 1 / (the interpolated 1/W).
    float dx, dy;
    gen4_deltas(r, c, dx, dy);
    return gen4_plane(r.setup[input][comp], dx, dy) * (1.0f / gen4_plane(r.pos_w, dx, dy));
  }
  return r.setup[input][comp][2] + r.b1[c] * r.setup[input][comp][0] + r.b2[c] * r.setup[input][comp][1];
}

// The Gen4/5 payload (11.12.9), laid out independently from the document: r0, r1 (the subspans, the plane origin, r1.6 the back-facing
// and line antialiasing bits, r1.7's low word the pixel mask), [source depth: 2], [AA alpha / destination stencil: 1], [destination
// depth: 2], constants (two rows per register), setup data (2 registers per input; input 0 the position, its .w the 1/W plane). Which
// depth registers come follows from the IZ table entry of the state the kernel was compiled for.
bool run_fragment_gen4(const DeviceTraits& d, Kernel& k, const FragmentRun& in, Machine& m) {
  const gpu::ShaderMetadata& md = k.bin.metadata;
  const uint32_t* t = md.target;
  CHECK(t[st::kDispatchSimd] == g_fl && t[st::kRegistersUsed] <= 128 && t[st::kBarycentricModes] == 0 && t[st::kSourceW] == 0);
  const uint32_t iz = (md.discards || g_gen4_state.alpha_test ? 0x01u : 0u) | (md.writes_depth ? 0x02u : 0u) |
                      (g_gen4_state.depth_write ? 0x04u : 0u) | (g_gen4_state.depth_test ? 0x08u : 0u) |
                      (g_gen4_state.stencil_write ? 0x10u : 0u) | (g_gen4_state.stencil_test ? 0x20u : 0u);
  CHECK(t[st::kIzIndex] == iz);
  const IzEntry& e = iz_entry(static_cast<uint8_t>(iz));
  const bool promoted = g_gen4_state.statistics && (iz & 1u) && e.mode == IzMode::Promoted;
  const bool sd = t[st::kSourceDepth] != 0, aa = t[st::kAaStencilRegister] != 0, dd = t[st::kDestinationDepth] != 0;
  CHECK(sd >= (e.source_depth_in_payload || promoted));
  CHECK(aa == (e.dest_stencil_in_payload || g_gen4_state.line_aa != LineAntialiasing::Off) && dd == e.dest_depth_in_payload);
  CHECK(t[st::kSourceDepthToTarget] == uint32_t(e.source_depth_to_rt || promoted || md.writes_depth));
  uint32_t next = 2;
  const uint32_t depth_reg = next;
  if (sd) next += 2;
  const uint32_t aa_reg = next;
  if (aa) next += 1;
  const uint32_t dd_reg = next;
  if (dd) next += 2;
  const uint32_t cregs = (md.constant_rows + 1) / 2;
  CHECK(t[st::kConstantStart] == next && t[st::kConstantRegisters] == cregs);
  const uint32_t const_reg = next;
  next += cregs;
  CHECK(t[st::kInputStart] == next && t[st::kInputRegisters] == 2 * t[st::kSetupInputs] && t[st::kPayloadRegisters] == next + 2 * t[st::kSetupInputs]);
  const uint32_t setup_reg = next;
  m.dispatch = in.dispatch & lanes();
  m.rt_has_depth = t[st::kSourceDepthToTarget] != 0;
  m.gen4_dest_depth = dd;
  m.gen4_aa = aa && (g_gen4_state.line_aa != LineAntialiasing::Sometimes || e.dest_stencil_in_payload || in.aa_on);
  m.set_dword(0, 5, kScratchPointer);
  m.set_dword(0, 0, 0x0000FFFFu);   // the header's pixel mask word as the kernel finds it (a discarding kernel replaces it)
  m.set_fl(1, 0, in.x0);
  m.set_fl(1, 1, in.y0);
  for (uint32_t s = 0; s < 4; ++s) {
    m.set_word(1, 4 + 2 * s, in.xs[s]);
    m.set_word(1, 5 + 2 * s, in.ys[s]);
  }
  m.set_dword(1, 6, (in.back_facing ? 1u << 31 : 0u) | (in.aa_on ? 1u << 26 : 0u));
  m.set_dword(1, 7, m.dispatch & 0xFFFFu);
  for (uint32_t c = 0; c < g_fl; ++c) {
    if (sd) m.set_vfl(depth_reg, c, in.depth[c]);
    if (dd) m.set_vfl(dd_reg, c, in.dest_depth[c]);
  }
  if (aa)
    for (uint32_t q = 0; q < 8; ++q) m.set_dword(aa_reg, q, 0xA0u + q);
  for (uint32_t r = 0; r < md.constant_rows; ++r)
    for (uint32_t c = 0; c < 4; ++c) m.set_fl(const_reg + r / 2, (r % 2) * 4 + c, in.constants[r][c]);
  const auto put_plane = [&](uint32_t loc, uint32_t c, const float plane[3]) {
    const uint32_t reg = setup_reg + 2 * loc + c / 2, dw = 4 * (c % 2);
    m.set_fl(reg, dw, plane[0]);
    m.set_fl(reg, dw + 1, plane[1]);
    m.set_fl(reg, dw + 3, plane[2]);
  };
  if (t[st::kSetupInputs]) put_plane(0, 3, in.pos_w);
  for (uint32_t i = 0; i < md.input_count; ++i) {
    const uint16_t loc = md.inputs[i].location;
    if (loc == gpu::ShaderLink::kNoLocation) continue;
    CHECK(loc >= 1 && loc < t[st::kSetupInputs]);
    for (uint32_t c = 0; c < 4; ++c) put_plane(loc, c, in.setup[i][c]);
  }
  const bool ok = m.run(k.code.data(), static_cast<uint32_t>(k.code.size()));
  if (!ok) printf("  [%s] model: %s (op %u exec %u compression %u dst file %u nr %u sub %u type %u)\n", g_context, m.error ? m.error : "?", m.fault ? unsigned(m.fault->op) : 0u, m.fault ? m.fault->exec_size : 0u, m.fault ? unsigned(m.fault->compression) : 0u, m.fault ? unsigned(m.fault->dst.file) : 0u, m.fault ? m.fault->dst.nr : 0u, m.fault ? m.fault->dst.subnr : 0u, m.fault ? unsigned(m.fault->dst.type) : 0u);
  return ok;
}

bool run_fragment(const DeviceTraits& d, Kernel& k, const FragmentRun& in, Machine& m) {
  if (g_gen45) return run_fragment_gen4(d, k, in, m);
  const gpu::ShaderMetadata& md = k.bin.metadata;
  const uint32_t* t = md.target;
  const bool xe2 = d.generation >= Generation::Xe2;
  const uint32_t rb = register_bytes(d), halves = g_fl > 16 ? 2u : 1u, half_lanes = g_fl > 16 ? 16u : g_fl;
  CHECK(t[st::kDispatchSimd] == g_fl && t[st::kRegistersUsed] <= register_limit(d.generation, d.registers_per_thread));
  // r0, then the subspan register of each half (from Xe2 the subspan data sit in the upper half of r0 and r1).
  uint32_t subspan_reg[2] = {xe2 ? 0u : 1u, xe2 ? 1u : 2u};
  uint32_t next = xe2 ? halves : 1 + halves;
  const bool bary = t[st::kBarycentricModes] != 0;
  CHECK(t[st::kBarycentricModes] == 0 || t[st::kBarycentricModes] == 1u);
  uint32_t bary_reg[2] = {}, depth_reg[2] = {}, w_reg[2] = {};
  const uint32_t per8 = xe2 ? 1u : half_lanes / 8u;   // registers of one value per half
  for (uint32_t h = 0; h < halves; ++h) {
    bary_reg[h] = next;
    if (bary) next += 2 * per8;
    depth_reg[h] = next;
    if (t[st::kSourceDepth]) next += per8;
    w_reg[h] = next;
    if (t[st::kSourceW]) next += per8;
  }
  const uint32_t rows_per_reg = rb / 16u;
  const uint32_t cregs = (md.constant_rows + rows_per_reg - 1) / rows_per_reg;
  CHECK(t[st::kConstantStart] == next && t[st::kConstantRegisters] == cregs);
  const uint32_t const_reg = next;
  next += cregs;
  // Setup data: before Xe2 two registers per input; from Xe2 12 bytes per component, five components per register.
  const uint32_t setup_regs = xe2 ? (4 * t[st::kSetupInputs] + 4) / 5 : 2 * t[st::kSetupInputs];
  CHECK(t[st::kInputStart] == next && t[st::kInputRegisters] == setup_regs);
  const uint32_t setup_reg = next;
  CHECK(t[st::kPayloadRegisters] == next + setup_regs);
  m.dispatch = in.dispatch & lanes();
  m.rt_has_depth = t[st::kComputedDepth] != 0;
  m.set_dword(0, 5, kScratchPointer);
  for (uint32_t h = 0; h < halves; ++h) {
    const uint32_t r = subspan_reg[h], dw = xe2 ? 8u : 0u;   // the subspan fields' first doubleword
    // Back-facing: r0 DW0 bit 15 before Gen12, the subspan register's DW1 bit 15 on Gen12 and Gen12.5, DW9 bit 11 from Xe2.
    if (in.back_facing) {
      if (xe2) m.set_dword(r, 9, m.dword(r, 9) | (1u << 11));
      else if (d.generation >= Generation::Gen12) m.set_dword(r, 1, 1u << 15);
      else m.set_dword(0, 0, 1u << 15);
    }
    for (uint32_t s = 0; s < 4; ++s) {
      m.set_word(r, 2 * dw + 4 + 2 * s, in.xs[4 * h + s]);
      m.set_word(r, 2 * dw + 5 + 2 * s, in.ys[4 * h + s]);
    }
    m.set_dword(r, dw + 7, (m.dword(r, dw + 7) & 0xFFFF0000u) | ((m.dispatch >> (16 * h)) & 0xFFFFu));
  }
  for (uint32_t c = 0; c < g_fl; ++c) {
    const uint32_t h = c / 16, i = c % 16;
    if (bary) {
      if (xe2) {
        m.set_fl(bary_reg[h], i, in.b1[c]);
        m.set_fl(bary_reg[h] + 1, i, in.b2[c]);
      } else {
        m.set_fl(bary_reg[h] + 2 * (i / 8), i % 8, in.b1[c]);
        m.set_fl(bary_reg[h] + 2 * (i / 8) + 1, i % 8, in.b2[c]);
      }
    }
    if (t[st::kSourceDepth]) m.set_vfl(depth_reg[h], i, in.depth[c]);
    if (t[st::kSourceW]) m.set_vfl(w_reg[h], i, in.w[c]);
  }
  for (uint32_t r = 0; r < md.constant_rows; ++r)
    for (uint32_t c = 0; c < 4; ++c) m.set_fl(const_reg + r / rows_per_reg, (r % rows_per_reg) * 4 + c, in.constants[r][c]);
  for (uint32_t i = 0; i < md.input_count; ++i) {
    const uint16_t loc = md.inputs[i].location;
    if (loc == gpu::ShaderLink::kNoLocation) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      if (xe2) {
        // Component k at register k / 5, byte 12 (k mod 5): constant, delta 1, delta 2.
        const uint32_t kk = 4u * loc + c, reg = setup_reg + kk / 5, dw = 3 * (kk % 5);
        m.set_fl(reg, dw, in.setup[i][c][2]);
        m.set_fl(reg, dw + 1, in.setup[i][c][0]);
        m.set_fl(reg, dw + 2, in.setup[i][c][1]);
      } else {
        // Component c of input i at register 2i + c/2, dword 4 (c % 2): delta 1, delta 2, unused, constant.
        const uint32_t reg = setup_reg + 2 * loc + c / 2, dw = 4 * (c % 2);
        m.set_fl(reg, dw, in.setup[i][c][0]);
        m.set_fl(reg, dw + 1, in.setup[i][c][1]);
        m.set_fl(reg, dw + 3, in.setup[i][c][2]);
      }
    }
  }
  const bool ok = m.run(k.code.data(), static_cast<uint32_t>(k.code.size()));
  if (!ok) printf("  [%s] model: %s (op %u exec %u offset %u dst file %u nr %u sub %u type %u)\n", g_context, m.error ? m.error : "?", m.fault ? unsigned(m.fault->op) : 0u, m.fault ? m.fault->exec_size : 0u, m.fault ? m.fault->channel_offset : 0u, m.fault ? unsigned(m.fault->dst.file) : 0u, m.fault ? m.fault->dst.nr : 0u, m.fault ? m.fault->dst.subnr : 0u, m.fault ? unsigned(m.fault->dst.type) : 0u);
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
  // Gen4 and Gen5 have one more slot: the NDC position in slot 1 (11.12.8).
  const uint32_t o = g_out, slots = g_out + 4;
  CHECK(t[st::kVueSlots] == slots && t[st::kTextureBindingBase] == kShaderTextureBindingBase && t[st::kPrefetchPadding] == 3584);
  CHECK(md.input_count == 4 && md.inputs[0].location == 0 && md.inputs[1].location == 1);
  CHECK(md.inputs[2].location == gpu::ShaderLink::kNoLocation && md.inputs[3].location == gpu::ShaderLink::kNoLocation);
  CHECK(md.output_count == 6 && md.outputs[0].location == gpu::ShaderLink::kNoLocation && md.outputs[1].location == o);
  CHECK(md.outputs[2].location == gpu::ShaderLink::kNoLocation && md.outputs[3].location == o + 1 && md.outputs[4].location == o + 2);
  CHECK(md.outputs[5].location == o + 3 && md.outputs[4].semantic == gcn::TgsiSemantic::Color);
  // Three rows: two registers of 32 bytes, one of 64 (Xe2 and later).
  CHECK(t[st::kConstantRegisters] == (register_bytes(d) == 64 ? 1u : 2u));
  VertexRun in;
  for (uint32_t c = 0; c < 4; ++c) {
    in.constants[0][c] = 1.5f + float(c);
    in.constants[1][c] = -0.25f * float(c);
    in.constants[2][c] = 3.0f + float(c);
  }
  for (uint32_t v = 0; v < g_vl; ++v)
    for (uint32_t c = 0; c < 4; ++c) {
      in.attributes[0][c][v] = fbits(float(v) * 0.5f + float(c));
      in.attributes[1][c][v] = fbits(float(v) - 2.0f * float(c));
    }
  for (uint32_t v = 0; v < g_vl; ++v) {
    in.attributes[2][0][v] = 1000 + v;   // vertex ID
    in.attributes[2][1][v] = 7;          // instance ID
  }
  // Seven vertices of eight (one of the two of a 4x2 thread).
  const uint32_t nv = g_vec4 ? 1u : 7u;
  in.vertices = (1u << nv) - 1u;
  Machine m(d.generation, d.dword_multiply);
  if (!run_vertex(d, k, in, m)) {
    CHECK(false);
    return;
  }
  CHECK(m.ended && m.rt_count == 0 && m.urb_count == nv * slots);
  for (uint32_t v = 0; v < nv; ++v) {
    const auto* h = urb_slot(m, v, 0);
    const auto* pos = urb_slot(m, v, o - 1);
    const auto* g0 = urb_slot(m, v, o);
    const auto* g1 = urb_slot(m, v, o + 1);
    const auto* col = urb_slot(m, v, o + 2);
    const auto* g2 = urb_slot(m, v, o + 3);
    CHECK(h && pos && g0 && g1 && col && g2);
    if (!h || !pos || !g0 || !g1 || !col || !g2) return;
    if (g_gen45) {
      // W: the point size 6.0 as fixed point, 6 x 2^11 in bits 18:8; slot 1 the NDC position.
      CHECK(h->v[0] == 0 && h->v[1] == 0 && h->v[2] == 0 && fbits(h->v[3]) == 6u * 2048u);
      const auto* ndc = urb_slot(m, v, 1);
      CHECK(ndc != nullptr);
      const float w = float(v) * 0.5f + 3.0f;
      if (ndc)
        for (uint32_t c = 0; c < 4; ++c) CHECK(near(ndc->v[c], c == 3 ? 1.0f / w : (float(v) * 0.5f + float(c)) / w));
    } else {
      CHECK(h->v[0] == 0 && h->v[1] == 0 && h->v[2] == 0 && h->v[3] == 6.0f);
    }
    for (uint32_t c = 0; c < 4; ++c) {
      CHECK(pos->v[c] == float(v) * 0.5f + float(c));
      const float a = float(v) - 2.0f * float(c);
      CHECK(near(g0->v[c], a * in.constants[0][c] + in.constants[1][c]));
      CHECK(col->v[c] == float(v) - 2.0f * float(3 - c));
    }
    CHECK(g1->v[0] == float(1000 + v) && g1->v[1] == 7.0f && g1->v[2] == 0.5f && g1->v[3] == -1.0f);
    CHECK(g2->v[0] == 2.0f && g2->v[1] == 0 && g2->v[2] == 0 && g2->v[3] == 0);
  }
  CHECK(!urb_slot(m, nv, o - 1));   // the vertex that was not dispatched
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
    for (uint32_t v = 0; v < g_vl; ++v)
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
    for (uint32_t v = 0; v < g_vl; ++v) {
      const auto* out = urb_slot(m, v, g_out);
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
      in.dispatch = rep(0xF3);
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, k, in, m));
      CHECK(m.ended && rt_pixels(m, 0) == rep(0xF3));
      for (uint32_t c = 0; c < g_fl; ++c) {
        const auto* p = rt_pixel(m, 0, c);
        if (!((rep(0xF3) >> c) & 1u)) continue;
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
      // Gen4 and Gen5: the position is setup input 0 (its 1/W), the program's inputs follow; no barycentric or W registers.
      const uint32_t first = g_gen45 ? 1u : 0u;
      CHECK(t[st::kSetupInputs] == 2 + first && t[st::kSourceDepth] == 1);
      CHECK(g_gen45 || (t[st::kBarycentricModes] == 1 && t[st::kSourceW] == 1));
      CHECK(md.inputs[0].location == first && md.inputs[2].location == first + 1 && md.inputs[2].flat);
      CHECK(md.inputs[1].location == gpu::ShaderLink::kNoLocation && md.inputs[3].location == gpu::ShaderLink::kNoLocation);
      CHECK(t[st::kRenderTargetMask] == 7 && md.color_outputs == 7 && md.constant_rows == 3);
      for (bool back : {false, true}) {
        FragmentRun in;
        default_fragment(in);
        in.back_facing = back;
        for (uint32_t c = 0; c < 4; ++c) in.constants[2][c] = 1.0f + float(c);
        Machine m(d.generation, d.dword_multiply);
        CHECK(run_fragment(d, k, in, m));
        CHECK(rt_pixels(m, 0) == lanes() && rt_pixels(m, 1) == lanes() && rt_pixels(m, 2) == lanes());
        for (uint32_t c = 0; c < g_fl; ++c) {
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
            const float x = float(in.xs[s] + (i & 1)) + 0.5f, y = float(in.ys[s] + (i >> 1)) + 0.5f;
            CHECK(p1->rgba[0] == x && p1->rgba[1] == y);
          }
          CHECK(p1->rgba[2] == in.depth[c] && near(p1->rgba[3], position_w(in, c)));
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
  // Gen4 to Sandy Bridge have no cube arrays (the payloads have no array index slot after r): a cube map there.
  const bool gen6 = d.generation <= Generation::Gen6;
  const bool gen4 = d.generation <= Generation::G45;
  char kText[1024];
  snprintf(kText, sizeof(kText),
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\n"
      "DCL OUT[4], COLOR[4]\nDCL SAMP[0..4]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], %s, FLOAT\nDCL SVIEW[2], 3D, FLOAT\n"
      "DCL SVIEW[3], 1D_ARRAY, FLOAT\nDCL SVIEW[4], 2D_ARRAY, FLOAT\nDCL TEMP[0..1]\n"
      "TEX OUT[0], IN[0], SAMP[0], 2D\n"
      "TEX OUT[1], IN[0].yxzw, SAMP[1], %s\n"
      "TXL OUT[2], IN[0], SAMP[2], 3D\n"
      "TXB TEMP[0], IN[0], SAMP[3], 1D_ARRAY\n"
      "MOV_SAT OUT[3], TEMP[0]\n"
      "TEX OUT[4].xz, IN[0], SAMP[4], 2D_ARRAY\n"
      "END\n", gen6 ? "CUBE" : "CUBE_ARRAY", gen6 ? "CUBE" : "CUBE_ARRAY");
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
  // SIMD32 before Xe2: two SIMD16 messages per instruction (no SIMD32 sampler message there, 11.11.2).
  const uint32_t halves = d.generation < Generation::Xe2 && g_fl == 32 ? 2u : 1u;
  const uint32_t width = g_fl / halves, per_param = width * 4u / register_bytes(d);
  CHECK(m.sampler_count == 5 * halves);
  if (m.sampler_count != 5 * halves) return;
  if (gen4) {
    // Gen4 and G45 (the Gen4 sampler table): the header always; SIMD8 has sample but no sample_l or sample_b, which a SIMD8 kernel sends
    // as SIMD16 messages. Parameters u, v, r (a SIMD8 sample pads to three), then the LOD or bias; two registers each in SIMD16.
    const uint32_t types[5] = {0, 0, 2, 1, 0}, coords[5] = {2, 3, 3, 3, 3};
    for (uint32_t i = 0; i < 5; ++i) {
      const bool simd16 = g_fl == 16 || types[i] != 0;
      const uint32_t params = types[i] != 0 ? 4u : (simd16 ? coords[i] : 3u);
      CHECK(m.sampler[i].type == types[i] && m.sampler[i].bti == kShaderTextureBindingBase + i && m.sampler[i].sampler == i);
      CHECK(m.sampler[i].header && m.sampler[i].simd == (simd16 ? 16u : 8u) && m.sampler[i].mlen == 1 + params * (simd16 ? 2u : 1u));
    }
    // The fake sampler answers the first four parameters: the LOD or bias in the fourth.
    for (uint32_t c = 0; c < g_fl; ++c) {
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
      CHECK(near(p1->rgba[0], v[1]) && near(p1->rgba[1], v[0]) && near(p1->rgba[2], v[2]) && p1->rgba[3] == 0);
      CHECK(near(p2->rgba[0], v[0]) && near(p2->rgba[1], v[1]) && near(p2->rgba[2], v[2]) && near(p2->rgba[3], v[3]));
      CHECK(near(p3->rgba[0], sat(v[0])) && near(p3->rgba[1], sat(v[1])) && p3->rgba[2] == 0 && near(p3->rgba[3], sat(v[3])));
      CHECK(near(p4->rgba[0], v[0]) && near(p4->rgba[2], v[2]));
    }
    return;
  }
  // Gen5 numbering: sample 0, sample_b 1, sample_l 2; the message width; binding table base + sampler; no header.
  const uint32_t types[5] = {0, 0, 2, 1, 0};
  // Payload lengths: 2D u, v; cube array u, v, r, ai; 3D sample_l lod, u, v, r; 1D array sample_b bias, u, v; 2D array u, v, r. Gen6
  // (11.11.2, Gen5/6 layout): cube u, v, r; sample_l and sample_b u, v, r, the fourth slot, then the LOD or bias.
  const uint32_t params_gen7[5] = {2, 4, 4, 3, 3}, params_gen6[5] = {2, 3, 5, 5, 3};
  const uint32_t* params = gen6 ? params_gen6 : params_gen7;
  for (uint32_t n = 0; n < 5 * halves; ++n) {
    const uint32_t i = n / halves;
    CHECK(m.sampler[n].type == types[i] && m.sampler[n].bti == kShaderTextureBindingBase + i && m.sampler[n].sampler == i);
    CHECK(m.sampler[n].simd == width && !m.sampler[n].header);
    if (m.sampler[n].mlen != params[i] * per_param) printf("  [%s] sampler %u length %u\n", g_context, n, m.sampler[n].mlen);
    CHECK(m.sampler[n].mlen == params[i] * per_param);
  }
  for (uint32_t c = 0; c < g_fl; ++c) {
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
    if (gen6) {
      // The fake sampler answers the first four parameters: u, v, r and the empty fourth slot.
      CHECK(near(p1->rgba[0], v[1]) && near(p1->rgba[1], v[0]) && near(p1->rgba[2], v[2]) && p1->rgba[3] == 0);
      CHECK(near(p2->rgba[0], v[0]) && near(p2->rgba[1], v[1]) && near(p2->rgba[2], v[2]) && p2->rgba[3] == 0);
      CHECK(near(p3->rgba[0], sat(v[0])) && near(p3->rgba[1], sat(v[1])) && p3->rgba[2] == 0 && p3->rgba[3] == 0);
    } else {
      CHECK(near(p1->rgba[0], v[1]) && near(p1->rgba[1], v[0]) && near(p1->rgba[2], v[2]) && near(p1->rgba[3], v[3]));
      CHECK(near(p2->rgba[0], v[3]) && near(p2->rgba[1], v[0]) && near(p2->rgba[2], v[1]) && near(p2->rgba[3], v[2]));
      CHECK(near(p3->rgba[0], sat(v[3])) && near(p3->rgba[1], sat(v[0])) && near(p3->rgba[2], sat(v[1])) && p3->rgba[3] == 0);
    }
    CHECK(near(p4->rgba[0], v[0]) && near(p4->rgba[2], v[2]));
  }
  test_vertex_texture(arena, tg, compact);
}

// A vertex shader samples with sample_l at LOD 0.
void test_vertex_texture(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  const bool gen6 = d.generation == Generation::Gen6, gen5 = d.generation == Generation::Gen5, gen4 = d.generation <= Generation::G45;
  static const char* kVertex =
      "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
      "MOV OUT[0], IN[0]\nTEX OUT[1], IN[0], SAMP[0], 2D\nEND\n";
  Kernel kv(arena);
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, kVertex, kv)) {
    CHECK(false);
    return;
  }
  VertexRun vin;
  for (uint32_t v = 0; v < g_vl; ++v)
    for (uint32_t c = 0; c < 4; ++c) vin.attributes[0][c][v] = fbits(float(v) + 0.25f * float(c));
  Machine mv(d.generation, d.dword_multiply);
  CHECK(run_vertex(d, kv, vin, mv));
  // Before Gen8 a SIMD8 message of the 4x2 thread's eight channels (each vertex's coordinate in its four channels): sample_l with lod, u, v
  // (Gen7) or u, v, r, the fourth slot and lod (Gen5, Gen6). Gen4 and G45 have no SIMD8 sample_l: a SIMD16 message with its header, u,
  // v, r and the LOD two registers each (the Gen4 layout).
  const uint32_t vmlen = gen4 ? 9u : (gen6 || gen5) ? 5u : 3u * (g_vec4 ? 1u : g_vl * 4u / register_bytes(d));
  const uint32_t vsimd = gen4 ? 16u : (g_vec4 ? 8u : g_vl);
  CHECK(mv.sampler_count == 1 && mv.sampler[0].type == 2 && mv.sampler[0].mlen == vmlen && mv.sampler[0].simd == vsimd);
  CHECK(mv.sampler_count == 1 && mv.sampler[0].header == gen4 && mv.sampler[0].bti == kShaderTextureBindingBase);
  for (uint32_t v = 0; v < g_vl; ++v) {
    const auto* s = urb_slot(mv, v, g_out);
    if (gen6 || gen5 || gen4) CHECK(s && s->v[0] == float(v) && s->v[1] == float(v) + 0.25f && s->v[2] == 0.0f && s->v[3] == 0.0f);
    else CHECK(s && s->v[0] == 0.0f && s->v[1] == float(v) && s->v[2] == float(v) + 0.25f);
  }
}

// Nested IF / ELSE in a vertex program, with the vertices of a thread diverging (on Gen4 and Gen5 through the mask stacks, an IF without
// ELSE becoming IFF; 11.6.2), and TRUNC / ROUND at halves and MAX / MIN (on Gen4 and Gen5: RNDZ / RNDE with the round-increment
// condition, a CMP and a predicated SEL).
void test_vertex_flow(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  static const char* kFlow =
      "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..1]\nDCL CONST[0]\n"
      "IMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n"
      "MOV OUT[0], IN[0]\n"
      "MOV TEMP[0], IMM[0].xxxx\n"
      "SGT TEMP[1], IN[0], CONST[0]\n"
      "IF TEMP[1].xxxx\n"
      "  IF TEMP[1].yyyy\n"
      "    MOV TEMP[0].x, IMM[0].yyyy\n"
      "  ENDIF\n"
      "ELSE\n"
      "  MOV TEMP[0].x, IMM[0].wwww\n"
      "  IF TEMP[1].zzzz\n"
      "    MOV TEMP[0].y, IMM[0].zzzz\n"
      "  ELSE\n"
      "    ADD TEMP[0].z, TEMP[0].zzzz, IMM[0].yyyy\n"
      "  ENDIF\n"
      "ENDIF\n"
      "MOV OUT[1], TEMP[0]\nEND\n";
  Kernel k(arena);
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, kFlow, k)) {
    CHECK(false);
    return;
  }
  // Variant 0: the vertices diverge at every level; 1: all take the IF; 2: none does.
  for (uint32_t variant = 0; variant < 3; ++variant) {
    VertexRun in;
    in.constants[0][0] = variant == 1 ? -100.0f : (variant == 2 ? 100.0f : 0.5f);
    in.constants[0][1] = 1.0f;
    in.constants[0][2] = 0.75f;
    for (uint32_t v = 0; v < g_vl; ++v)
      for (uint32_t c = 0; c < 4; ++c) in.attributes[0][c][v] = fbits(float(v % 3) * 0.6f + 0.1f * float(c));
    Machine m(d.generation, d.dword_multiply);
    if (!run_vertex(d, k, in, m)) {
      CHECK(false);
      continue;
    }
    for (uint32_t v = 0; v < g_vl; ++v) {
      float x[4];
      for (uint32_t c = 0; c < 4; ++c) x[c] = bitsf(in.attributes[0][c][v]);
      float want[4] = {1, 1, 1, 1};
      if (x[0] > in.constants[0][0]) {
        if (x[1] > in.constants[0][1]) want[0] = 2;
      } else {
        want[0] = 4;
        if (x[2] > in.constants[0][2]) want[1] = 3;
        else want[2] = 3;
      }
      const auto* out = urb_slot(m, v, g_out);
      CHECK(out && out->v[0] == want[0] && out->v[1] == want[1] && out->v[2] == want[2] && out->v[3] == want[3]);
    }
  }
  // Rounding at halves and the selections.
  static const char* kRound =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\n"
      "DCL OUT[4], GENERIC[3]\n"
      "MOV OUT[0], IN[0]\nROUND OUT[1], IN[0]\nTRUNC OUT[2], IN[0]\nMAX OUT[3], IN[0], IN[1]\nMIN OUT[4], IN[0], IN[1]\nEND\n";
  Kernel kr(arena);
  if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, kRound, kr)) {
    CHECK(false);
    return;
  }
  static const float kValues[8] = {2.5f, -2.5f, 1.5f, -1.25f, 0.5f, -0.5f, 3.75f, -3.0f};
  VertexRun in;
  for (uint32_t v = 0; v < g_vl; ++v)
    for (uint32_t c = 0; c < 4; ++c) {
      in.attributes[0][c][v] = fbits(kValues[(4 * v + c) % 8]);
      in.attributes[1][c][v] = fbits(kValues[(4 * v + c + 3) % 8]);
    }
  Machine m(d.generation, d.dword_multiply);
  if (!run_vertex(d, kr, in, m)) {
    CHECK(false);
    return;
  }
  for (uint32_t v = 0; v < g_vl; ++v) {
    const auto* r = urb_slot(m, v, g_out);
    const auto* t = urb_slot(m, v, g_out + 1);
    const auto* hi = urb_slot(m, v, g_out + 2);
    const auto* lo = urb_slot(m, v, g_out + 3);
    CHECK(r && t && hi && lo);
    if (!r || !t || !hi || !lo) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      const float a = bitsf(in.attributes[0][c][v]), b = bitsf(in.attributes[1][c][v]);
      CHECK(r->v[c] == rintf(a) && t->v[c] == truncf(a) && hi->v[c] == (a > b ? a : b) && lo->v[c] == (a < b ? a : b));
    }
  }
}

// The Gen4/5 VUE header and NDC position (11.12.8): W of the header is the point width as fixed point (size x 2^11 masked to bits 18:8,
// so 300 wraps), zero without PSIZE; on Gen4 a negative clip-space W sets bit 6 and zeroes the NDC position, which G45 and Gen5 leave
// alone. A spilled position (more live values than registers) reaches the header code too.
void test_gen45_vue(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  const bool gen4 = d.generation == Generation::Gen4;
  for (const bool point : {false, true}) {
    const char* text = point ? "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nMOV OUT[0], IN[0]\nMOV OUT[1].x, IN[1].xxxx\nEND\n"
                             : "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0].xyw, IN[0]\nEND\n";
    Kernel k(arena);
    if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, text, k)) {
      CHECK(false);
      continue;
    }
    const uint32_t* t = k.bin.metadata.target;
    // No constants are read, yet one register is pushed (11.12.8 rule 2).
    CHECK(t[st::kVueSlots] == 3 && t[st::kConstantRegisters] == 1 && k.bin.metadata.constant_rows == 0);
    VertexRun in;
    const float size[2] = {300.0f, 1.25f};
    for (uint32_t v = 0; v < 2; ++v) {
      for (uint32_t c = 0; c < 4; ++c) in.attributes[0][c][v] = fbits(1.0f + float(c) + float(v));
      in.attributes[1][0][v] = fbits(size[v]);
    }
    in.attributes[0][3][1] = fbits(-2.0f);   // vertex 1 behind the eye
    Machine m(d.generation, d.dword_multiply);
    if (!run_vertex(d, k, in, m)) {
      CHECK(false);
      continue;
    }
    CHECK(m.urb_count == 6);
    for (uint32_t v = 0; v < 2; ++v) {
      const auto* h = urb_slot(m, v, 0);
      const auto* ndc = urb_slot(m, v, 1);
      const auto* pos = urb_slot(m, v, 2);
      CHECK(h && ndc && pos);
      if (!h || !ndc || !pos) continue;
      float p[4];
      for (uint32_t c = 0; c < 4; ++c) p[c] = bitsf(in.attributes[0][c][v]);
      if (!point) p[2] = 0.0f;   // .z not written
      const bool negative = p[3] < 0.0f;
      uint32_t w = point ? uint32_t(size[v] * 2048.0f) & (0x7FFu << 8) : 0u;
      if (gen4 && negative) w |= 1u << 6;
      CHECK(fbits(h->v[0]) == 0 && fbits(h->v[1]) == 0 && fbits(h->v[2]) == 0 && fbits(h->v[3]) == w);
      for (uint32_t c = 0; c < 4; ++c) {
        CHECK(pos->v[c] == p[c]);
        const float want = gen4 && negative ? 0.0f : (c == 3 ? 1.0f / p[3] : p[c] / p[3]);
        CHECK(near(ndc->v[c], want));
      }
    }
  }
  // Extended math is the math shared function (SFID 1), never MATH; POW's second operand in the second message register; DIV a
  // reciprocal and a multiplication. IF, ELSE and ENDIF with mask control disabled and thread control "switch".
  {
    static const char* kMath =
        "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\nMOV OUT[0], IN[0]\n"
        "POW TEMP[0].x, IN[0].xxxx, IN[0].yyyy\nDIV TEMP[0].yzw, IN[0], IN[0].wwww\nIF IN[0].xxxx\nRCP TEMP[0].z, TEMP[0].zzzz\nENDIF\n"
        "MOV OUT[1], TEMP[0]\nEND\n";
    Kernel k(arena);
    if (compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, kMath, k)) {
      uint32_t math_sends = 0, two_operand = 0, flow = 0;
      for (const Placed& p : k.code) {
        CHECK(p.inst.op != Mnemonic::Math);
        if (p.inst.op == Mnemonic::Send && p.inst.send.sfid == 1) {
          ++math_sends;
          const uint32_t mlen = d.generation <= Generation::G45 ? (p.inst.send.desc >> 20) & 0xFu : (p.inst.send.desc >> 25) & 0xFu;
          two_operand += mlen == 2;
        }
        if (p.inst.op == Mnemonic::If || p.inst.op == Mnemonic::Iff || p.inst.op == Mnemonic::Endif) {
          ++flow;
          CHECK(p.inst.no_mask && p.inst.thread_control == 2);
        }
      }
      // POW, the DIV's reciprocal, the RCP and the NDC position's 1/W.
      CHECK(math_sends == 4 && two_operand == 1 && flow == 2);
      VertexRun in;
      for (uint32_t v = 0; v < 2; ++v)
        for (uint32_t c = 0; c < 4; ++c) in.attributes[0][c][v] = fbits(1.5f + float(c) + float(v));
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_vertex(d, k, in, m));
      for (uint32_t v = 0; v < 2; ++v) {
        const auto* out = urb_slot(m, v, 3);
        float a[4];
        for (uint32_t c = 0; c < 4; ++c) a[c] = bitsf(in.attributes[0][c][v]);
        CHECK(out && near(out->v[0], powf(a[0], a[1]), 1e-5f) && near(out->v[1], a[1] / a[3]) && near(out->v[2], a[3] / a[2]) &&
              near(out->v[3], 1.0f));
      }
    } else {
      CHECK(false);
    }
  }
  // A kernel with more than eight data registers: two URB messages, the second at global offset 4 with an odd count.
  {
    std::vector<char> text;
    const auto put = [&](const char* x) { text.insert(text.end(), x, x + strlen(x)); };
    char l[96];
    put("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n");
    for (int i = 1; i <= 8; ++i) {
      snprintf(l, sizeof(l), "DCL OUT[%d], GENERIC[%d]\n", i, i - 1);
      put(l);
    }
    put("MOV OUT[0], IN[0]\n");
    for (int i = 1; i <= 8; ++i) {
      snprintf(l, sizeof(l), "ADD OUT[%d], IN[0], IN[0].xxxx\n", i);
      put(l);
    }
    put("END\n");
    text.push_back('\0');
    Kernel k(arena);
    if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, text.data(), k)) {
      CHECK(false);
      return;
    }
    CHECK(k.bin.metadata.target[st::kVueSlots] == 11);
    VertexRun in;
    for (uint32_t v = 0; v < 2; ++v)
      for (uint32_t c = 0; c < 4; ++c) in.attributes[0][c][v] = fbits(2.0f + float(c) + 3.0f * float(v));
    Machine m(d.generation, d.dword_multiply);
    CHECK(run_vertex(d, k, in, m));
    CHECK(m.urb_count == 22);
    for (uint32_t v = 0; v < 2; ++v)
      for (uint32_t slot = 3; slot < 11; ++slot) {
        const auto* s = urb_slot(m, v, slot);
        CHECK(s != nullptr);
        if (s)
          for (uint32_t c = 0; c < 4; ++c) CHECK(s->v[c] == bitsf(in.attributes[0][c][v]) + bitsf(in.attributes[0][0][v]));
      }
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
    in.dispatch = rep(0xEF);   // channel 4 of every 8 not dispatched
    // IN[0].x rises with the channel: the threshold on x kills the low channels; y, z and w stay above theirs.
    in.constants[0][0] = 1.6f;
    in.constants[0][1] = -100.0f;
    in.constants[0][2] = -100.0f;
    in.constants[0][3] = -100.0f;
    // The flat input: zero, or nonzero to kill everything left.
    in.setup[1][0][2] = variant ? 1.0f : 0.0f;
    uint32_t expect = 0;
    for (uint32_t c = 0; c < g_fl; ++c) {
      const float x = interpolated(in, 0, 0, c) - 1.6f;
      if (((in.dispatch >> c) & 1u) && !(x < 0)) expect |= 1u << c;
    }
    if (variant) expect = 0;
    Machine m(d.generation, d.dword_multiply);
    CHECK(run_fragment(d, k, in, m));
    CHECK(m.ended);
    CHECK(rt_pixels(m, 0) == expect && rt_pixels(m, 1) == expect);
    CHECK(expect == 0 || expect != (in.dispatch & 0xFFu));   // the threshold killed some
    for (uint32_t c = 0; c < g_fl; ++c) {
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
      CHECK(rt_pixels(m, 0) == lanes());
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
    CHECK(rt_pixels(m, 0) == lanes());
    for (uint32_t c = 0; c < g_fl; ++c) {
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
      in.dispatch = rep(0x5A);
      Machine m(d.generation, d.dword_multiply);
      CHECK(run_fragment(d, k, in, m));
      for (uint32_t t = 0; t < 3; ++t) {
        CHECK(rt_pixels(m, t) == rep(0x5A));
        for (uint32_t c = 0; c < g_fl; ++c) {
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
      CHECK(rt_pixels(m, 2) == lanes() && rt_pixels(m, 0) == 0 && rt_pixels(m, 1) == 0 && m.rt_count == g_fl);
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
      CHECK(m.rt_count == g_fl && m.ended);
      // Before Gen8 the message has no null render target bit: binding table entry 0, which the family unit points at a null surface.
      const bool null_bit = d.generation >= Generation::Gen8;
      for (uint32_t i = 0; i < m.rt_count; ++i)
        CHECK(m.rt[i].null_target == null_bit && m.rt[i].bti == 0 && m.rt[i].last && m.rt[i].depth == 0.125f);
    } else {
      CHECK(false);
    }
  }
}

// Scratch space (K3b, 18.12): programs with more live values than the register file holds. The values that find no register go to
// scratch space and come back before each use, through the scratch block messages on Gen8, the OWord block messages on Gen9 to
// Gen12.0 and transposed LSC messages from Gen12.5; the model keeps the scratch space as memory and checks the message forms, so a
// value that comes back wrong, or a fill that runs before the spill, shows in the results.
void test_spills(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  std::vector<char> text;
  char l[128];
  const auto put = [&](const char* s) { text.insert(text.end(), s, s + strlen(s)); };
  float consts[16][4];
  for (uint32_t r = 0; r < 16; ++r)
    for (uint32_t c = 0; c < 4; ++c) consts[r][c] = 0.5f * float(r) - 0.25f * float(c);
  // Vertex: 60 temporaries live at once (110 for a 4x2 kernel, which keeps a vec4 in one register), summed with every other one read
  // through a swizzle.
  {
    const int kTemps = g_vec4 ? 110 : 60;
    snprintf(l, sizeof(l), "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..15]\nDCL TEMP[0..%d]\n", kTemps);
    put(l);
    snprintf(l, sizeof(l), "MOV OUT[0], IN[0]\nMOV TEMP[%d], IN[2]\n", kTemps);
    put(l);
    for (int i = 0; i < kTemps; ++i) {
      snprintf(l, sizeof(l), "ADD TEMP[%d], IN[%d], CONST[%d]\n", i, i % 2, i % 16);
      put(l);
    }
    for (int i = 0; i < kTemps; ++i) {
      snprintf(l, sizeof(l), "ADD TEMP[%d], TEMP[%d], TEMP[%d]%s\n", kTemps, kTemps, i, i % 2 ? ".yzwx" : "");
      put(l);
    }
    snprintf(l, sizeof(l), "MOV OUT[1], TEMP[%d]\nEND\n", kTemps);
    put(l);
    text.push_back('\0');
    Kernel k(arena);
    if (!compile(arena, d, compact, gpu::ShaderBackendStage::Vertex, text.data(), k)) {
      CHECK(false);
      return;
    }
    const uint32_t* t = k.bin.metadata.target;
    CHECK(t[st::kSpilledValues] > 0 && t[st::kScratchBytes] >= t[st::kSpilledValues] * (g_vec4 ? 32u : g_vl * 4));
    VertexRun in;
    for (uint32_t r = 0; r < 16; ++r)
      for (uint32_t c = 0; c < 4; ++c) in.constants[r][c] = consts[r][c];
    for (uint32_t v = 0; v < g_vl; ++v)
      for (uint32_t c = 0; c < 4; ++c)
        for (uint32_t e = 0; e < 3; ++e) in.attributes[e][c][v] = fbits(float(v) * 0.125f + float(c) - float(e) * 0.75f);
    Machine m(d.generation, d.dword_multiply);
    if (!run_vertex(d, k, in, m)) {
      CHECK(false);
      return;
    }
    CHECK(m.scratch_writes > 0 && m.scratch_reads > 0 && m.scratch_high <= t[st::kScratchBytes]);
    for (uint32_t v = 0; v < g_vl; ++v) {
      const auto* out = urb_slot(m, v, g_out);
      CHECK(out != nullptr);
      if (!out) continue;
      for (uint32_t c = 0; c < 4; ++c) {
        float acc = bitsf(in.attributes[2][c][v]);
        for (int i = 0; i < kTemps; ++i) {
          const uint32_t cc = i % 2 ? (c + 1) % 4 : c;
          acc = acc + (bitsf(in.attributes[i % 2][cc][v]) + consts[i % 16][cc]);
        }
        if (!near(out->v[c], acc, 1e-5f)) printf("  [%s] spill vertex %u component %u: got %g, want %g\n", g_context, v, c, out->v[c], acc);
        CHECK(near(out->v[c], acc, 1e-5f));
      }
    }
  }
  // Fragment: 40 temporaries, half of them summed in each branch of a divergent IF, and a KILL_IF; at every width.
  {
    constexpr int kTemps = 40;
    text.clear();
    put("FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], GENERIC[1]\nDCL OUT[0], COLOR\nDCL CONST[0..15]\nDCL TEMP[0..42]\n");
    for (int i = 0; i < kTemps; ++i) {
      snprintf(l, sizeof(l), "ADD TEMP[%d], IN[%d], CONST[%d]\n", i, i % 2, i % 16);
      put(l);
    }
    put("MOV TEMP[40], CONST[0]\nSGT TEMP[41].x, IN[0].xxxx, CONST[1].wwww\nSUB TEMP[42], IN[0].xxxx, CONST[2].wwww\nKILL_IF TEMP[42]\n"
        "IF TEMP[41].xxxx\n");
    for (int i = 0; i < kTemps; i += 2) {
      snprintf(l, sizeof(l), "ADD TEMP[40], TEMP[40], TEMP[%d]\n", i);
      put(l);
    }
    put("ELSE\n");
    for (int i = 1; i < kTemps; i += 2) {
      snprintf(l, sizeof(l), "ADD TEMP[40], TEMP[40], TEMP[%d]\n", i);
      put(l);
    }
    put("ENDIF\nMOV OUT[0], TEMP[40]\nEND\n");
    text.push_back('\0');
    Kernel k(arena);
    consts[1][3] = 2.0f;   // the IF: IN[0].x = 0.2 c + 0.4 above 2 from channel 9 on
    consts[2][3] = 1.0f;   // the kill: below 1 for channels 0 to 2
    if (!compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, text.data(), k)) {
      CHECK(false);
      return;
    }
    const uint32_t* t = k.bin.metadata.target;
    // Xe3 kernels have 256 registers: SIMD16 fits there without spilling.
    const bool spills = t[st::kSpilledValues] > 0;
    CHECK(t[st::kKills] == 1 && (spills || register_limit(d.generation, d.registers_per_thread) > 128));
    FragmentRun in;
    default_fragment(in);
    for (uint32_t r = 0; r < 16; ++r)
      for (uint32_t c = 0; c < 4; ++c) in.constants[r][c] = consts[r][c];
    in.dispatch = rep(0xBF);
    Machine m(d.generation, d.dword_multiply);
    if (!run_fragment(d, k, in, m)) {
      CHECK(false);
      return;
    }
    CHECK(!spills || (m.scratch_writes > 0 && m.scratch_reads > 0 && m.scratch_high <= t[st::kScratchBytes]));
    uint32_t expect = 0;
    for (uint32_t c = 0; c < g_fl; ++c)
      if (((in.dispatch >> c) & 1u) && !(interpolated(in, 0, 0, c) - 1.0f < 0)) expect |= 1u << c;
    CHECK(rt_pixels(m, 0) == expect);
    for (uint32_t c = 0; c < g_fl; ++c) {
      const auto* p = rt_pixel(m, 0, c);
      if (!p) continue;
      const bool taken = interpolated(in, 0, 0, c) > 2.0f;
      for (uint32_t comp = 0; comp < 4; ++comp) {
        float acc = consts[0][comp];
        for (int i = taken ? 0 : 1; i < kTemps; i += 2) acc = acc + (interpolated(in, i % 2, comp, c) + consts[i % 16][comp]);
        if (!near(p->rgba[comp], acc, 1e-5f)) printf("  [%s] spill pixel %u component %u: got %g, want %g\n", g_context, c, comp, p->rgba[comp], acc);
        CHECK(near(p->rgba[comp], acc, 1e-5f));
      }
    }
  }
}

// Gen4, G45 and Gen5 fragment kernels for the depth, stencil, alpha test and line antialiasing states the windower lays the payload out by
// (11.12.9): the depth registers each IZ table entry brings, the source depth passed through to the render target, the destination depth
// and the AA alpha / destination stencil register sent back, and with line antialiasing "sometimes" the run-time choice of the write on
// r1.6 bit 26 (both ways).
void test_gen45_fragment_state(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  static const char* kPrograms[3] = {
      // Reads the source depth.
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0].xyz, IN[0]\nMOV OUT[0].w, IN[1].zzzz\nEND\n",
      // Kills.
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL CONST[0..1]\nDCL TEMP[0]\nSUB TEMP[0], IN[0], CONST[0]\nKILL_IF TEMP[0]\n"
      "MOV OUT[0], IN[0]\nEND\n",
      // Kills and computes the depth.
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\nDCL CONST[0..1]\nDCL TEMP[0]\nSUB TEMP[0], IN[0], CONST[0]\n"
      "KILL_IF TEMP[0]\nMOV OUT[0], IN[0]\nMUL OUT[1].z, IN[0].xxxx, CONST[1].xxxx\nEND\n",
  };
  Gen4FragmentState states[9];
  states[1].depth_test = states[1].depth_write = true;
  states[2].depth_write = true;
  states[3].stencil_test = states[3].stencil_write = states[3].depth_test = true;
  states[4].statistics = true;
  states[5].line_aa = LineAntialiasing::Always;
  states[6].line_aa = LineAntialiasing::Sometimes;
  states[7].line_aa = LineAntialiasing::Sometimes;
  states[7].depth_write = states[7].stencil_test = true;
  states[8].alpha_test = states[8].depth_write = true;
  uint32_t with_aa = 0, with_dest_depth = 0, passed_through = 0, jumped = 0, runtime_without = 0;
  for (uint32_t si = 0; si < 9; ++si) {
    for (uint32_t pi = 0; pi < 3; ++pi) {
      g_gen4_state = states[si];
      Kernel k(arena);
      const bool ok = compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, kPrograms[pi], k);
      g_gen4_state = Gen4FragmentState{};
      CHECK(ok);
      if (!ok) continue;
      const uint32_t* t = k.bin.metadata.target;
      const bool kills = pi != 0, computes = pi == 2;
      // Gen4 interpolates with LINE and MAC (no PLN), G45 and Gen5 with PLN; the math shared function replaces MATH; the run-time
      // antialias choice is one JMPI.
      uint32_t lines = 0, plns = 0, maths = 0, jmpis = 0;
      for (const Placed& pl : k.code) {
        lines += pl.inst.op == Mnemonic::Line;
        plns += pl.inst.op == Mnemonic::Pln;
        maths += pl.inst.op == Mnemonic::Math;
        jmpis += pl.inst.op == Mnemonic::Jmpi;
      }
      CHECK(maths == 0 && (d.generation == Generation::Gen4 ? lines > 0 && plns == 0 : plns > 0 && lines == 0));
      CHECK(jmpis == (states[si].line_aa == LineAntialiasing::Sometimes && !iz_entry(static_cast<uint8_t>(t[st::kIzIndex])).dest_stencil_in_payload ? 1u : 0u));
      for (const bool aa_on : {false, true}) {
        FragmentRun in;
        default_fragment(in);
        in.dispatch = rep(0xDF);
        in.aa_on = aa_on;
        in.constants[0][0] = 1.6f;
        in.constants[0][1] = in.constants[0][2] = in.constants[0][3] = -100.0f;
        in.constants[1][0] = 0.25f;
        Machine m(d.generation, d.dword_multiply);
        g_gen4_state = states[si];
        const bool ran = run_fragment(d, k, in, m);
        g_gen4_state = Gen4FragmentState{};
        CHECK(ran && m.ended);
        if (!ran) continue;
        const IzEntry& e = iz_entry(static_cast<uint8_t>(t[st::kIzIndex]));
        const bool runtime = states[si].line_aa == LineAntialiasing::Sometimes && !e.dest_stencil_in_payload;
        CHECK(m.jumps == (runtime && aa_on ? 1u : 0u));
        jumped += m.jumps;
        runtime_without += runtime && !aa_on;
        with_aa += m.gen4_aa;
        with_dest_depth += m.gen4_dest_depth;
        passed_through += m.rt_has_depth && !computes;
        CHECK(computes == (t[st::kComputedDepth] != 0) && (!computes || m.rt_has_depth));
        uint32_t expect = 0;
        for (uint32_t c = 0; c < g_fl; ++c)
          if (((in.dispatch >> c) & 1u) && (!kills || !(interpolated(in, 0, 0, c) - 1.6f < 0))) expect |= 1u << c;
        CHECK(rt_pixels(m, 0) == expect && expect != 0);
        for (uint32_t c = 0; c < g_fl; ++c) {
          const auto* p = rt_pixel(m, 0, c);
          if (!p) continue;
          CHECK(p->last && p->simd == g_fl);
          for (uint32_t comp = 0; comp < (pi == 0 ? 3u : 4u); ++comp) CHECK(near(p->rgba[comp], interpolated(in, 0, comp, c)));
          if (pi == 0) CHECK(p->rgba[3] == in.depth[c]);
          if (m.rt_has_depth) CHECK(computes ? near(p->depth, interpolated(in, 0, 0, c) * 0.25f) : p->depth == in.depth[c]);
          if (m.gen4_aa) CHECK(p->aa == 0xA0u + c / 8u);
          if (m.gen4_dest_depth) CHECK(p->dest_depth == in.dest_depth[c]);
        }
      }
    }
  }
  CHECK(with_aa > 0 && with_dest_depth > 0 && passed_through > 0 && jumped > 0 && runtime_without > 0);
}

// The ALU cases of test_alu in a Gen4/5 fragment kernel (the scalar generator's Gen4/5 rules: the math shared function in SIMD8 halves, CMP
// and a predicated SEL, comparisons through the flag, RNDZ/RNDE with R): the three inputs flat, so every pixel computes the same values;
// three sets of values per case.
void test_gen45_fragment_alu(drivertest::DmaArena& arena, const Target& tg, bool compact) {
  const DeviceTraits d = device_for(tg);
  char context[256];
  for (const AluCase& ac : kAluCases) {
    snprintf(context, sizeof(context), "%s %s fragment: %s", tg.name, compact ? "compact" : "native", ac.text);
    g_context = context;
    char text[1024];
    snprintf(text, sizeof(text),
             "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL IN[1], GENERIC[1], CONSTANT\nDCL IN[2], GENERIC[2], CONSTANT\n"
             "DCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL CONST[0..1]\nDCL TEMP[0..3]\n"
             "IMM[0] FLT32 {1.0, -2.0, 0.5, 8.0}\nIMM[1] UINT32 {4042322160, 4042322160, 4042322160, 4042322160}\n"
             "MOV OUT[0], IN[0]\n%s\nEND\n",
             ac.text);
    Kernel k(arena);
    gpu::ShaderOptions o;
    o.color_targets = 2;
    if (!compile(arena, d, compact, gpu::ShaderBackendStage::Fragment, text, k, o)) {
      CHECK(false);
      continue;
    }
    for (const uint32_t v : {0u, 3u, 6u}) {
      uint32_t a[4], b[4], c[4], want[4];
      for (uint32_t i = 0; i < 4; ++i) {
        if (ac.integer) {
          static const uint32_t kInts[] = {0u, 1u, 0xFFFFFFFFu, 0x80000000u, 12345u, 0x7FFFFFFFu, 0xDEADBEEFu, 65536u, 0x0000FFFFu, 3u};
          a[i] = kInts[(v + i) % 10] ^ (i * 0x01010101u);
          b[i] = kInts[(v * 3 + i + 1) % 10];
          c[i] = (i & 1) ? fbits(float(int32_t(v) - 4) * 3.75f) : (v * 9u + i);
          if (ac.text[0] == 'F' && ac.text[1] == 'S') {
            const float fa[] = {1.0f, -2.0f, 0.0f, -0.0f, 5.5f, NAN, 3.0f, -7.25f};
            const float fb[] = {1.0f, 2.0f, -0.0f, 0.0f, -5.5f, 1.0f, NAN, -7.25f};
            a[i] = fbits(fa[(v + i) % 8]);
            b[i] = fbits(fb[(v + i) % 8]);
          }
          if (ac.text[0] == 'F' && ac.text[1] == '2') c[i] = fbits(float(int32_t(v) - 4) * 3.75f + 0.5f * float(i));
          if (ac.text[0] == 'U' && ac.text[1] == 'C') c[i] = (v + i) % 3 == 0 ? 0u : (v + 1) << i;
        } else {
          a[i] = fbits(float(int32_t(v) - 3) * 0.75f + 0.3f * float(i) - 0.1f);
          b[i] = fbits(float(int32_t(i) - 1) * 1.25f - 0.5f * float(v) + 1.0f);
          c[i] = fbits(0.5f + 0.375f * float(v) + 0.25f * float(i));
        }
      }
      FragmentRun in;
      default_fragment(in);
      in.constants[1][0] = 10.0f;
      in.constants[1][1] = 20.0f;
      in.constants[1][2] = 30.0f;
      in.constants[1][3] = 40.0f;
      for (uint32_t i = 0; i < 4; ++i) {
        in.setup[0][i][2] = bitsf(a[i]);
        in.setup[1][i][2] = bitsf(b[i]);
        in.setup[2][i][2] = bitsf(c[i]);
      }
      Machine m(d.generation, d.dword_multiply);
      if (!run_fragment(d, k, in, m)) {
        CHECK(false);
        continue;
      }
      ac.ref(a, b, c, want);
      CHECK(rt_pixels(m, 1) == lanes());
      for (const uint32_t ch : {0u, g_fl - 1u}) {
        const auto* p = rt_pixel(m, 1, ch);
        CHECK(p != nullptr);
        if (!p) continue;
        for (uint32_t i = 0; i < 4; ++i) {
          const uint32_t got = fbits(p->rgba[i]);
          const bool ok = ac.integer ? got == want[i] : (ac.tolerance == 0 ? (got == want[i] || (bitsf(got) == 0 && bitsf(want[i]) == 0)) : near(bitsf(got), bitsf(want[i]), ac.tolerance));
          if (!ok) printf("  [%s] set %u pixel %u component %u: got %08x (%g), want %08x (%g)\n", g_context, v, ch, i, got, bitsf(got), want[i], bitsf(want[i]));
          CHECK(ok);
        }
      }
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
    // Vertex and fragment from Gen4.
    CHECK(shader_backend_supports(g) && b.supports(V) && b.supports(F));
    CHECK(shader_backend_supports(g, V) && shader_backend_supports(g, F));
    CHECK(!b.supports(gpu::ShaderBackendStage::Compute) && !b.supports(gpu::ShaderBackendStage::Geometry));
    CHECK(b.name() != nullptr && strstr(b.name(), "no code generator") == nullptr);
    CHECK(run(default_device_traits(g), F, "FRAG\nDCL OUT[0], COLOR\nEND\n", options) == gpu::ShaderError::None);
  }
  // Gen4, G45 and Gen5 fragment kernels: no SIMD32, no cube map arrays (no array index slot in their sampler payloads).
  for (const Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5}) {
    ShaderBackendConfig config;
    config.fragment_simd = 32;
    const IntelEuShaderBackend b32(arena, default_device_traits(g), config);
    gpu::ShaderBinary out(arena);
    gpu::ShaderSource src;
    src.stage = F;
    src.text = StringView("FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n");
    CHECK(b32.compile(src, options, out) == gpu::ShaderError::Unsupported && strstr(out.message, "SIMD32") != nullptr);
    const char* why = nullptr;
    CHECK(run(default_device_traits(g), F, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\n"
                                           "TEX OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n", options, &why) == gpu::ShaderError::Unsupported);
    CHECK(why && strstr(why, "cube map arrays") != nullptr);
    // A line antialiasing mode outside the enumeration.
    ShaderBackendConfig bad;
    bad.gen4_fragment.line_aa = static_cast<LineAntialiasing>(3);
    const IntelEuShaderBackend bb(arena, default_device_traits(g), bad);
    CHECK(bb.compile(src, options, out) == gpu::ShaderError::BadArgument && strstr(out.message, "line antialiasing") != nullptr);
  }
  CHECK(run(gen9, gpu::ShaderBackendStage::Compute, "VERT\nEND\n", options) == gpu::ShaderError::BadArgument);
  // Before Gen7 the sampler payloads have no array index slot after r: a vertex fetch from a cube map array is refused.
  for (const Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5, Generation::Gen6}) {
    const char* why = nullptr;
    CHECK(run(default_device_traits(g), V,
              "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\nTEX OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n",
              options, &why) == gpu::ShaderError::Unsupported);
    CHECK(why && strstr(why, "cube map arrays") != nullptr);
  }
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
  // Fragment widths: 8, 16 and 32 only; SIMD8 does not exist from Xe2 (11.12.6).
  {
    static const char* kFrag = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
    const auto with_simd = [&](const DeviceTraits& d, uint8_t simd) {
      ShaderBackendConfig config;
      config.fragment_simd = simd;
      const IntelEuShaderBackend backend(arena, d, config);
      gpu::ShaderBinary out(arena);
      gpu::ShaderSource src;
      src.stage = F;
      src.text = StringView(kFrag);
      const gpu::ShaderError e = backend.compile(src, options, out);
      return e == gpu::ShaderError::None ? out.metadata.target[st::kDispatchSimd] + 1000u : uint32_t(e);
    };
    const DeviceTraits lnl = platform_device_traits(Platform::LunarLake).value_or(DeviceTraits{});
    CHECK(with_simd(gen9, 0) == 1008 && with_simd(gen9, 16) == 1016 && with_simd(gen9, 32) == 1032);
    CHECK(with_simd(gen9, 24) == uint32_t(gpu::ShaderError::Unsupported) && with_simd(gen9, 4) == uint32_t(gpu::ShaderError::Unsupported));
    CHECK(with_simd(lnl, 0) == 1016 && with_simd(lnl, 32) == 1032 && with_simd(lnl, 8) == uint32_t(gpu::ShaderError::Unsupported));
    // Sandy Bridge selects channels with compression control only (two halves of 16, 5.5): no SIMD32. Ivy Bridge has SIMD32.
    const DeviceTraits snb = default_device_traits(Generation::Gen6), ivb = default_device_traits(Generation::Gen7);
    CHECK(with_simd(snb, 0) == 1008 && with_simd(snb, 16) == 1016 && with_simd(snb, 32) == uint32_t(gpu::ShaderError::Unsupported));
    CHECK(with_simd(ivb, 32) == 1032);
    // Xe3 chooses the register count per kernel: fewer than the 128 registers the code generator uses is refused.
    DeviceTraits small_xe3 = default_device_traits(Generation::Xe3);
    small_xe3.registers_per_thread = 96;
    if (register_limit(Generation::Xe3, 96) < 128) CHECK(with_simd(small_xe3, 0) == uint32_t(gpu::ShaderError::Unsupported));
    // Vertex kernels are SIMD16 from Xe2.
    const IntelEuShaderBackend backend(arena, lnl);
    gpu::ShaderBinary out(arena);
    gpu::ShaderSource src;
    src.stage = V;
    src.text = StringView("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n");
    CHECK(backend.compile(src, options, out) == gpu::ShaderError::None && out.metadata.target[st::kDispatchSimd] == 16);
  }
  // Gen12.5: POSITION.xy is refused, .zw is fine.
  const DeviceTraits dg2 = platform_device_traits(Platform::Dg2).value_or(DeviceTraits{});
  CHECK(run(dg2, F, "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", options) == gpu::ShaderError::Unsupported);
  CHECK(run(dg2, F, "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0].zwzw\nEND\n", options) == gpu::ShaderError::None);
  // Too many live values: 120 temporaries of four components all live at once (more than the
  // 4x2 generator's registers too, which keeps a vec4 in one).
  {
    std::vector<char> text;
    const auto put = [&](const char* s) { text.insert(text.end(), s, s + strlen(s)); };
    char l[96];
    put("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..120]\nMOV TEMP[120], IN[0]\n");
    for (int i = 0; i < 120; ++i) {
      snprintf(l, sizeof(l), "MOV TEMP[%d], IN[0]\n", i);
      put(l);
    }
    for (int i = 0; i < 120; ++i) {
      snprintf(l, sizeof(l), "ADD TEMP[120], TEMP[120], TEMP[%d]\n", i);
      put(l);
    }
    put("MOV OUT[0], TEMP[120]\nEND\n");
    text.push_back('\0');
    // They go to scratch space now (K3b): the compile succeeds and reports the spills.
    for (const Generation g : {Generation::Gen6, Generation::Gen7, Generation::Gen7_5, Generation::Gen8, Generation::Gen9, Generation::Gen12_5,
                               Generation::Xe2}) {
      const IntelEuShaderBackend backend(arena, default_device_traits(g));
      gpu::ShaderBinary out(arena);
      gpu::ShaderSource src;
      src.stage = V;
      src.text = StringView(text.data());
      CHECK(backend.compile(src, options, out) == gpu::ShaderError::None);
      CHECK(out.metadata.target[st::kSpilledValues] > 0 && out.metadata.target[st::kScratchBytes] > 0);
    }
    // A short program fits without spilling.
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

// Gen4, G45 and Gen5: the vertex code generator of 4x2 threads (K2d1) and the scalar fragment generator at SIMD8 and SIMD16 (K2d2).
constexpr Target kGen45Targets[] = {
    {Generation::Gen4, Platform::Unknown, "965", 8},       {Generation::G45, Platform::Unknown, "G45", 8},
    {Generation::Gen5, Platform::Unknown, "Ironlake", 8},  {Generation::Gen4, Platform::Unknown, "965 SIMD16", 16},
    {Generation::G45, Platform::Unknown, "G45 SIMD16", 16}, {Generation::Gen5, Platform::Unknown, "Ironlake SIMD16", 16},
};

int main() {
  drivertest::DmaArena arena;
  char context[128];
  for (const Target& t : kGen45Targets) {
    for (const bool compact : {true, false}) {
      snprintf(context, sizeof(context), "%s %s", t.name, compact ? "compact" : "native");
      g_context = context;
      set_target(t);
      if (t.simd == 8) {
        // The vertex kernels do not depend on the fragment width.
        test_vertex_copy(arena, t, compact);
        test_vertex_texture(arena, t, compact);
        test_vertex_flow(arena, t, compact);
        test_gen45_vue(arena, t, compact);
        test_alu(arena, t, compact);
        g_context = context;
      }
      test_fragment_basic(arena, t, compact);
      test_textures(arena, t, compact);
      test_discard_and_flow(arena, t, compact);
      test_targets(arena, t, compact);
      test_gen45_fragment_state(arena, t, compact);
      test_gen45_fragment_alu(arena, t, compact);
      g_context = context;
      test_spills(arena, t, compact);
      g_context = context;
    }
  }
  for (const Target& t : kTargets) {
    for (const bool compact : {true, false}) {
      snprintf(context, sizeof(context), "%s %s", t.name, compact ? "compact" : "native");
      g_context = context;
      set_target(t);
      test_vertex_copy(arena, t, compact);
      test_fragment_basic(arena, t, compact);
      test_textures(arena, t, compact);
      test_discard_and_flow(arena, t, compact);
      test_targets(arena, t, compact);
      test_vertex_flow(arena, t, compact);
      test_alu(arena, t, compact);
      g_context = context;
      test_spills(arena, t, compact);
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
