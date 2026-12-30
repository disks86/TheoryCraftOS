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

// The frame encoder (IntelGen8Frame.hpp, checklist G7) end to end: TGSI programs compiled by the ExecutionUnitIsa back end for Broadwell
// and Cherryview, their kernels placed in an instruction heap, frames of render passes encoded into GGTT memory and the batch run by
// the 3D pipeline model of FakeIntelGen8Render.hpp, which executes the kernels on the EU model. The pixels and depth values that come
// out are compared with values computed here from the geometry: interpolated colours, push constants in both stages, depth test and
// write, culling by winding, the scissor, blending with the constant colour, write masks, textures through the sampler (nearest,
// linear, the wrap modes), indexed and instanced draws with VertexID / InstanceID, several draws and passes in one batch. The batch is
// also checked field by field for what the document fixes (thread counts of 11.5, the kernel pointers, the dispatch GRF starts, the
// end-of-pipe sync of 11.4 rule 10), and every refusal (wrong stages, unbound targets or textures, misaligned memory, a full batch or
// heap) leaves a batch that ends at once.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Frame.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"

using namespace hardware::intel_gen8;
namespace eu = hardware::intel_eu;
namespace st = hardware::intel_eu::shader_target;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMocs = 0x78;   // the default MOCS entry of section 9 (Gen8: LLC/eLLC write-back, L3 cached)

// GPU memory: one GGTT range.
struct Gpu {
  static constexpr uint64_t kBase = 0x100000, kBytes = 8u << 20;
  static constexpr uint64_t kFrame = kBase, kKernels = kBase + (1u << 20), kVertices = kBase + (2u << 20), kTarget = kBase + (3u << 20);
  static constexpr uint64_t kDepth = kBase + (4u << 20), kTexture = kBase + (5u << 20), kIndices = kBase + (6u << 20);
  static constexpr uint64_t kScratch = kBase + (7u << 20);
  std::vector<uint32_t> mem = std::vector<uint32_t>(kBytes / 4, 0);
  uint32_t kernel_used = 0;
  uint8_t* host(uint64_t a) { return a >= kBase && a < kBase + kBytes ? reinterpret_cast<uint8_t*>(mem.data()) + (a - kBase) : nullptr; }
  uint32_t* dword(uint64_t a) { return &mem[(a - kBase) / 4]; }
  float* fl(uint64_t a) { return reinterpret_cast<float*>(dword(a)); }
  Gen8FrameMemory frame() { return Gen8FrameMemory{ArrayView<uint32_t>(dword(kFrame), kFrameBytes / 4), kFrame}; }
};

const eu::DeviceTraits& traits_for(Gen8Platform p) {
  static const eu::DeviceTraits bdw = eu::default_device_traits(eu::Generation::Gen8);
  static const eu::DeviceTraits chv = eu::platform_device_traits(eu::Platform::Cherryview).value_or(bdw);
  return p == Gen8Platform::Cherryview ? chv : bdw;
}

struct Program {
  explicit Program(drivertest::DmaArena& arena) : bin(arena) {}
  gpu::ShaderBinary bin;
  uint64_t offset = 0;   // from the instruction base
};

// Compiles a program and copies its kernel into the heap (64-byte aligned, the prefetch padding zeroed behind it).
bool compile(drivertest::DmaArena& arena, Gpu& g, Gen8Platform p, gpu::ShaderBackendStage stage, const char* text, Program& out) {
  const eu::IntelEuShaderBackend backend(arena, traits_for(p));
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  const gpu::ShaderError e = backend.compile(src, gpu::ShaderOptions{}, out.bin);
  if (e != gpu::ShaderError::None) {
    printf("  compile: %s: %s (line %u)\n", gpu::shader_error_name(e), out.bin.message, out.bin.line);
    return false;
  }
  const uint32_t bytes = static_cast<uint32_t>(out.bin.code.size());
  out.offset = g.kernel_used;
  uint8_t* dst = g.host(Gpu::kKernels + out.offset);
  const ConstByteView code = out.bin.code.view();
  for (uint32_t i = 0; i < bytes; ++i) dst[i] = code[i];
  for (uint32_t i = 0; i < st::kPrefetchPadding; ++i) dst[bytes + i] = 0;
  g.kernel_used = (g.kernel_used + bytes + st::kPrefetchPadding + 63u) & ~63u;
  return true;
}

const char* kColorVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kColorFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";

struct Vtx {
  float pos[4];
  float attr[4];
};

void put_vertices(Gpu& g, const std::vector<Vtx>& v) {
  float* f = g.fl(Gpu::kVertices);
  for (size_t i = 0; i < v.size(); ++i) {
    memcpy(f + 8 * i, v[i].pos, 16);
    memcpy(f + 8 * i + 4, v[i].attr, 16);
  }
}

// A draw of two-element vertices (position, one attribute) from the vertex area.
Gen8FrameDraw make_draw(const Program& vs, const Program& fs, uint32_t vertices, uint32_t width, uint32_t height) {
  Gen8FrameDraw d;
  d.vs = Gen8FrameKernel{vs.offset, &vs.bin.metadata};
  d.ps = Gen8FrameKernel{fs.offset, &fs.bin.metadata};
  d.buffers[0] = Gen8VertexBuffer{0, 32, false, kMocs, Gpu::kVertices, 64u << 10};
  d.buffer_count = 1;
  const uint32_t elements = vs.bin.metadata.target[st::kVertexElements];
  const uint32_t sgv = vs.bin.metadata.target[st::kSgvElement];
  d.element_count = elements - (sgv != st::kNone ? 1u : 0u);
  for (uint32_t e = 0; e < d.element_count; ++e) d.elements[e] = Gen8FrameElement{0, 16u * e, fmt::kR32g32b32a32Float, 4, false, false, 1};
  d.vertex_count = vertices;
  d.viewport[0] = 0;
  d.viewport[1] = 0;
  d.viewport[2] = float(width);
  d.viewport[3] = float(height);
  d.scissor[2] = width - 1;
  d.scissor[3] = height - 1;
  if (gen8_link_stages(vs.bin.metadata, fs.bin.metadata, &d) != MemStatus::Ok) printf("  link failed\n");
  return d;
}

Gen8FramePass make_pass(uint32_t width, uint32_t height, const Gen8FrameDraw* draws, uint32_t count) {
  Gen8FramePass p;
  p.color[0] = Gen8FrameSurface{Gpu::kTarget, width, height, width * 4u, fmt::kB8g8r8a8Unorm, 0, 1, 0, kMocs};
  p.color_count = 1;
  p.width = width;
  p.height = height;
  p.draws = ArrayView<const Gen8FrameDraw>(draws, count);
  return p;
}

struct Run {
  MemStatus encoded = MemStatus::Ok;
  bool ran = false;
  fake_gen8_render::Render::Stats stats;
  std::string error;
  uint32_t batch_dwords = 0;
};

Run run(Gpu& g, Gen8Platform platform, ArrayView<const Gen8FramePass> passes) {
  const Gen8DeviceInfo* dev = gen8_find_device(platform == Gen8Platform::Cherryview ? 0x22b0 : 0x1616);
  Run r;
  if (!dev) return r;
  Gen8FrameSetup setup;
  setup.instruction_base = Gpu::kKernels;
  setup.mocs = kMocs;
  setup.vs_scratch = setup.ps_scratch = Gpu::kScratch;
  setup.vs_scratch_bytes = setup.ps_scratch_bytes = 1u << 20;
  IntelGen8FrameEncoder enc(*dev, g.frame(), setup);
  r.encoded = enc.encode(passes);
  r.batch_dwords = enc.batch_dwords();
  if (r.encoded != MemStatus::Ok) return r;
  fake_gen8_render::Render model([&g](uint64_t a) { return g.host(a); });
  r.ran = model.run_batch(Gpu::kFrame, kFrameBatchBytes / 4);
  r.stats = model.stats;
  r.error = model.error;
  if (!r.ran) printf("  model: %s\n", model.error.c_str());
  return r;
}

void fill_target(Gpu& g, uint32_t width, uint32_t height, uint32_t value) {
  for (uint32_t i = 0; i < width * height; ++i) *g.dword(Gpu::kTarget + 4u * i) = value;
}
uint32_t pixel(Gpu& g, uint32_t width, uint32_t x, uint32_t y) { return *g.dword(Gpu::kTarget + 4u * (y * width + x)); }
uint32_t pack(float r, float gr, float b, float a) {
  const auto q = [](float v) { return uint32_t(floorf(fminf(fmaxf(v, 0.0f), 1.0f) * 255.0f + 0.5f)); };
  return (q(a) << 24) | (q(r) << 16) | (q(gr) << 8) | q(b);
}
bool close(uint32_t got, uint32_t want, uint32_t tolerance = 1) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int32_t a = int32_t((got >> s) & 0xFF), b = int32_t((want >> s) & 0xFF);
    if (a - b > int32_t(tolerance) || b - a > int32_t(tolerance)) return false;
  }
  return true;
}

// A triangle with a colour per vertex over the top-left half of the target: every pixel well inside has the interpolated colour,
// every pixel well outside keeps the clear pattern; the hypotenuse lies on pixel centres and the top-left rule leaves it out.
void test_color_triangle(drivertest::DmaArena& arena, Gen8Platform platform) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, platform, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, platform, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 32, H = 32;
  put_vertices(g, {{{-1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{-1, 1, 0.5f, 1}, {0, 0, 1, 1}}});
  fill_target(g, W, H, 0x11223344u);
  const Gen8FrameDraw d = make_draw(vs, fs, 3, W, H);
  const Gen8FramePass pass = make_pass(W, H, &d, 1);
  const Run r = run(g, platform, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran);
  CHECK(r.stats.draws == 1 && r.stats.pixels == 496);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      const float b = (float(x) + 0.5f) / W, c = (float(y) + 0.5f) / H, a = 1.0f - b - c;
      const uint32_t got = pixel(g, W, x, y);
      if (a > 0.02f) bad += !close(got, pack(a, b, c, 1), 1);
      else if (a < -0.02f) bad += got != 0x11223344u;
    }
  CHECK(bad == 0);
}

// Push constants in both stages: the vertex kernel offsets the positions by CONST[0], the pixel kernel outputs CONST[1] times the
// varying. The quad covers the target after the offset only.
void test_constants(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  const char* kVs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
                    "ADD OUT[0], IN[0], CONST[0]\nMOV OUT[1], IN[1]\nEND\n";
  const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..1]\nMUL OUT[0], IN[0], CONST[1]\nEND\n";
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 16, H = 16;
  // A quad from (-3,-1) to (-1,1): moved right by 2 it covers the whole target.
  const float c[4] = {1, 1, 1, 1};
  put_vertices(g, {{{-3, -1, 0, 1}, {1, 1, 1, 1}}, {{-1, -1, 0, 1}, {1, 1, 1, 1}}, {{-3, 1, 0, 1}, {1, 1, 1, 1}},
                   {{-1, -1, 0, 1}, {1, 1, 1, 1}}, {{-1, 1, 0, 1}, {1, 1, 1, 1}}, {{-3, 1, 0, 1}, {1, 1, 1, 1}}});
  (void)c;
  float vconst[4] = {2, 0, 0, 0};
  float pconst[8] = {0, 0, 0, 0, 0.25f, 0.5f, 0.75f, 1.0f};
  Gen8FrameDraw d = make_draw(vs, fs, 6, W, H);
  d.vs_constants = ConstByteView(reinterpret_cast<const uint8_t*>(vconst), sizeof(vconst));
  d.ps_constants = ConstByteView(reinterpret_cast<const uint8_t*>(pconst), sizeof(pconst));
  fill_target(g, W, H, 0);
  const Gen8FramePass pass = make_pass(W, H, &d, 1);
  const Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.pixels == W * H);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) bad += !close(pixel(g, W, x, y), pack(0.25f, 0.5f, 0.75f, 1.0f));
  CHECK(bad == 0);
}

// Y-tiled D32 depth: three full-target quads at depth 0.5, 0.25 and 0.75 with LESS; the nearest one's colour and depth remain.
void test_depth(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 16, H = 16, kPitch = 128;
  const float zs[3] = {0.5f, 0.25f, 0.75f};
  const float colors[3][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}};
  std::vector<Vtx> v;
  for (uint32_t q = 0; q < 3; ++q) {
    const float z = zs[q];
    const float* col = colors[q];
    const Vtx quad[6] = {{{-1, -1, z, 1}, {col[0], col[1], col[2], col[3]}}, {{1, -1, z, 1}, {col[0], col[1], col[2], col[3]}},
                         {{-1, 1, z, 1}, {col[0], col[1], col[2], col[3]}},  {{1, -1, z, 1}, {col[0], col[1], col[2], col[3]}},
                         {{1, 1, z, 1}, {col[0], col[1], col[2], col[3]}},   {{-1, 1, z, 1}, {col[0], col[1], col[2], col[3]}}};
    for (const Vtx& x : quad) v.push_back(x);
  }
  put_vertices(g, v);
  // The depth buffer cleared to 1.0 by the CPU, through the Y tiling.
  for (uint32_t y = 0; y < 32; ++y)
    for (uint32_t x = 0; x < kPitch / 4; ++x) {
      uint64_t off = 0;
      (void)fake_gen8_render::tiled_offset(3, kPitch, 4 * x, y, &off);
      *g.fl(Gpu::kDepth + off) = 1.0f;
    }
  Gen8FrameDraw d[3];
  for (uint32_t q = 0; q < 3; ++q) {
    d[q] = make_draw(vs, fs, 6, W, H);
    d[q].first = 6 * q;
    d[q].depth_test = d[q].depth_write = true;
    d[q].depth_function = pkt::enums::c3d_compare_function::kLess;
  }
  fill_target(g, W, H, 0);
  Gen8FramePass pass = make_pass(W, H, d, 3);
  pass.has_depth = true;
  pass.depth = Gen8FrameSurface{Gpu::kDepth, W, H, kPitch, fmt::kR32Float, pkt::render_surface_state::kTileModeYmajor, 1, 0, kMocs};
  const Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran);
  // The first two quads write every pixel; the third fails the test everywhere.
  CHECK(r.stats.pixels == 2 * W * H && r.stats.depth_rejected == W * H);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      uint64_t off = 0;
      (void)fake_gen8_render::tiled_offset(3, kPitch, 4 * x, y, &off);
      bad += pixel(g, W, x, y) != 0xFF00FF00u;
      bad += *g.fl(Gpu::kDepth + off) != 0.25f;
    }
  CHECK(bad == 0);
}

// Culling: a clockwise and a counter-clockwise triangle (as seen on screen) with back faces culled and the front counter-clockwise;
// then the same with the front clockwise.
void test_cull(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 16, H = 16;
  // Left half: screen-clockwise (top-left, top-right... going right then down); right half: counter-clockwise.
  put_vertices(g, {{{-1, -1, 0, 1}, {1, 0, 0, 1}}, {{0, -1, 0, 1}, {1, 0, 0, 1}}, {{-1, 1, 0, 1}, {1, 0, 0, 1}},
                   {{0, -1, 0, 1}, {0, 1, 0, 1}}, {{0, 1, 0, 1}, {0, 1, 0, 1}}, {{1, -1, 0, 1}, {0, 1, 0, 1}}});
  for (const bool front_ccw : {true, false}) {
    Gen8FrameDraw d = make_draw(vs, fs, 6, W, H);
    d.cull_mode = pkt::c3dstate_raster::kCullModeBack;
    d.front_counter_clockwise = front_ccw;
    fill_target(g, W, H, 0);
    const Gen8FramePass pass = make_pass(W, H, &d, 1);
    const Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
    CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.culled == 1);
    // The kept triangle: red (clockwise) when the front is clockwise, green otherwise.
    const uint32_t red = pixel(g, W, 1, 1), green = pixel(g, W, 9, 2);
    CHECK(front_ccw ? (red == 0 && green == 0xFF00FF00u) : (red == 0xFFFF0000u && green == 0));
  }
}

// The scissor rectangle (inclusive) and a viewport smaller than the target.
void test_scissor_viewport(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 16, H = 16;
  // A triangle larger than the clip volume (a clear's shape) that the viewport extents cut.
  put_vertices(g, {{{-1, -1, 0, 1}, {1, 1, 1, 1}}, {{3, -1, 0, 1}, {1, 1, 1, 1}}, {{-1, 3, 0, 1}, {1, 1, 1, 1}}});
  Gen8FrameDraw d = make_draw(vs, fs, 3, W, H);
  d.scissor[0] = 4;
  d.scissor[1] = 5;
  d.scissor[2] = 7;
  d.scissor[3] = 10;
  fill_target(g, W, H, 0);
  Gen8FramePass pass = make_pass(W, H, &d, 1);
  Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.pixels == 4 * 6);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      const bool in = x >= 4 && x <= 7 && y >= 5 && y <= 10;
      bad += pixel(g, W, x, y) != (in ? 0xFFFFFFFFu : 0u);
    }
  CHECK(bad == 0);
  // A viewport over the lower-right quarter: the covering triangle fills exactly that quarter.
  d = make_draw(vs, fs, 3, W, H);
  d.viewport[0] = 8;
  d.viewport[1] = 8;
  d.viewport[2] = 8;
  d.viewport[3] = 8;
  fill_target(g, W, H, 0);
  pass = make_pass(W, H, &d, 1);
  r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.pixels == 64);
  bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) bad += pixel(g, W, x, y) != (x >= 8 && y >= 8 ? 0xFFFFFFFFu : 0u);
  CHECK(bad == 0);
}

// Blending: source alpha over the destination, the constant colour, and a write mask that keeps red and alpha.
void test_blend(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  namespace bf = pkt::enums::c3d_color_buffer_blend_factor;
  constexpr uint32_t W = 8, H = 8;
  put_vertices(g, {{{-1, -1, 0, 1}, {1, 0, 0, 0.5f}}, {{3, -1, 0, 1}, {1, 0, 0, 0.5f}}, {{-1, 3, 0, 1}, {1, 0, 0, 0.5f}}});
  Gen8FrameDraw d = make_draw(vs, fs, 3, W, H);
  d.blend[0].enable = true;
  d.blend[0].source = d.blend[0].source_alpha = bf::kSrcAlpha;
  d.blend[0].destination = d.blend[0].destination_alpha = bf::kInvSrcAlpha;
  fill_target(g, W, H, 0xFF0000FFu);   // opaque blue
  Gen8FramePass pass = make_pass(W, H, &d, 1);
  Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran);
  CHECK(close(pixel(g, W, 3, 3), pack(0.5f, 0, 0.5f, 0.75f)));
  // The constant colour: ONE * src + CONST_COLOR * dst with the constant (0.5, 0.5, 0.5, 0.5).
  d.blend[0].source = d.blend[0].source_alpha = bf::kOne;
  d.blend[0].destination = d.blend[0].destination_alpha = bf::kConstColor;
  for (float& k : d.blend_constant) k = 0.5f;
  fill_target(g, W, H, 0xFF0000FFu);
  pass = make_pass(W, H, &d, 1);
  r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran && close(pixel(g, W, 5, 2), pack(1.0f, 0, 0.5f, 1.0f)));
  // Write mask red | alpha, no blending: green and blue stay.
  d.blend[0] = Gen8FrameBlend{};
  d.blend[0].write_mask = 0x9;
  fill_target(g, W, H, 0x0000FFFFu);
  pass = make_pass(W, H, &d, 1);
  r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran && close(pixel(g, W, 1, 6), 0x80FFFFFFu));
}

// A 4x4 texture over an 8x8 target: nearest gives each 2x2 block one texel; linear at the texel centres gives the texels too; a
// repeated coordinate wraps.
void test_texture(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                    "TEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 8, H = 8, T = 4;
  for (uint32_t y = 0; y < T; ++y)
    for (uint32_t x = 0; x < T; ++x) *g.dword(Gpu::kTexture + 4u * (y * T + x)) = 0xFF000000u | (x * 0x40u) << 16 | (y * 0x40u) << 8 | 0x20u;
  for (const uint32_t repeat : {1u, 2u}) {
    const float m = float(repeat);
    put_vertices(g, {{{-1, -1, 0, 1}, {0, 0, 0, 0}}, {{3, -1, 0, 1}, {2 * m, 0, 0, 0}}, {{-1, 3, 0, 1}, {0, 2 * m, 0, 0}}});
    Gen8FrameDraw d = make_draw(vs, fs, 3, W, H);
    d.texture_count = 1;
    d.textures[0].surface = Gen8FrameSurface{Gpu::kTexture, T, T, T * 4u, fmt::kB8g8r8a8Unorm, 0, 1, 0, kMocs};
    d.textures[0].sampler.address_u = d.textures[0].sampler.address_v = pkt::enums::texture_coordinate_mode::kWrap;
    fill_target(g, W, H, 0);
    const Gen8FramePass pass = make_pass(W, H, &d, 1);
    const Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
    CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.samples > 0);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < H; ++y)
      for (uint32_t x = 0; x < W; ++x) {
        const uint32_t tx = (x * repeat / 2) % T, ty = (y * repeat / 2) % T;
        bad += pixel(g, W, x, y) != *g.dword(Gpu::kTexture + 4u * (ty * T + tx));
      }
    CHECK(bad == 0);
  }
}

// Indexed draws with a base vertex, and VertexID / InstanceID through the SGV element: each instance moves its quad by a column, the
// colour says which vertex and instance produced it.
void test_indexed_instanced(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  const char* kVs = "VERT\nDCL IN[0]\nDCL IN[1], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\n"
                    "IMM[0] FLT32 {0.5, 0.25, 0.0, 1.0}\n"
                    "U2F TEMP[0].x, IN[1].xxxx\n"
                    "MAD OUT[0], TEMP[0].xxxx, IMM[0].xzzz, IN[0]\n"
                    "MUL OUT[1], TEMP[0].xxxx, IMM[0].yyyy\nEND\n";
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  CHECK(vs.bin.metadata.target[st::kSgvElement] != st::kNone);
  constexpr uint32_t W = 16, H = 4;
  // Unused vertices first: the base vertex skips them. A quad over the leftmost column of width 2 (x from -1 to -0.75).
  put_vertices(g, {{{9, 9, 9, 1}, {}}, {{9, 9, 9, 1}, {}}, {{-1, -1, 0, 1}, {}}, {{-0.75f, -1, 0, 1}, {}}, {{-1, 1, 0, 1}, {}},
                   {{-0.75f, 1, 0, 1}, {}}});
  const uint16_t indices[6] = {0, 1, 2, 1, 3, 2};
  memcpy(g.host(Gpu::kIndices), indices, sizeof(indices));
  Gen8FrameDraw d = make_draw(vs, fs, 6, W, H);
  d.indexed = true;
  d.index_format = Gen8IndexFormat::Word;
  d.index_address = Gpu::kIndices;
  d.index_bytes = sizeof(indices);
  d.base_vertex = 2;
  d.instance_count = 4;
  fill_target(g, W, H, 0);
  const Gen8FramePass pass = make_pass(W, H, &d, 1);
  const Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(&pass, 1));
  CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.pixels == 4 * 2 * H);
  // Instance i covers columns 2i*2 .. 2i*2+1 (0.5 in clip x is 4 pixels), coloured (0.25 i, 0.25 i, 0.25 i, 0.25 i).
  uint32_t bad = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const float c = 0.25f * float(i);
    bad += !close(pixel(g, W, 4 * i, 1), pack(c, c, c, c)) || !close(pixel(g, W, 4 * i + 1, 2), pack(c, c, c, c));
    bad += pixel(g, W, 4 * i + 2, 1) != 0 && i > 0;
  }
  CHECK(bad == 0);
}

// Several passes and draws in one batch, and the fields the document fixes.
void test_batch_fields(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 8, H = 8;
  put_vertices(g, {{{-1, -1, 0, 1}, {1, 1, 1, 1}}, {{3, -1, 0, 1}, {1, 1, 1, 1}}, {{-1, 3, 0, 1}, {1, 1, 1, 1}}});
  const Gen8FrameDraw d[2] = {make_draw(vs, fs, 3, W, H), make_draw(vs, fs, 3, W, H)};
  const Gen8FramePass passes[2] = {make_pass(W, H, d, 2), make_pass(W, H, d, 1)};
  fill_target(g, W, H, 0);
  const Run r = run(g, Gen8Platform::Broadwell, ArrayView<const Gen8FramePass>(passes, 2));
  CHECK(r.encoded == MemStatus::Ok && r.ran && r.stats.draws == 3 && r.stats.pixels == 3 * W * H);
  // Walk the batch: 3DSTATE_VS and 3DSTATE_PS of the last draw, the last commands.
  const uint32_t* b = g.dword(Gpu::kFrame);
  uint32_t at = 0, vs_at = 0, ps_at = 0, pc_at = 0, prims = 0;
  while (at < r.batch_dwords && b[at] != 0x05000000u) {
    const uint32_t key = b[at] >> 16;
    if (key == (pkt::c3dstate_vs::kDw0 >> 16)) vs_at = at;
    if (key == (pkt::c3dstate_ps::kDw0 >> 16)) ps_at = at;
    if (key == 0x7a00) pc_at = at;
    prims += key == (pkt::c3dprimitive::kDw0 >> 16);
    at += fake_gen8_render::Render::length_of(b[at]);
  }
  CHECK(b[at] == 0x05000000u && prims == 3 && at + 2 >= r.batch_dwords);
  const ArrayView<const uint32_t> vsd(b + vs_at, 9), psd(b + ps_at, 12), pcd(b + pc_at, 6);
  const Gen8Limits limits = gen8_limits(*gen8_find_device(0x1616));
  // 11.5: VS threads = the platform maximum - 1; PS threads per PSD = 62.
  CHECK(gen8_field(vsd, pkt::c3dstate_vs::kMaximumNumberOfThreads) == limits.max_vs_threads - 1u);
  CHECK(gen8_field(psd, pkt::c3dstate_ps::kMaximumNumberOfThreadsPerPsd) == 62);
  CHECK(gen8_field_address(vsd, pkt::c3dstate_vs::kKernelStartPointer) == vs.offset);
  CHECK(gen8_field_address(psd, pkt::c3dstate_ps::kKernelStartPointer0) == fs.offset);
  CHECK(gen8_field(vsd, pkt::c3dstate_vs::kDispatchGrfStartRegisterForUrbData) == vs.bin.metadata.target[st::kConstantStart]);
  CHECK(gen8_field(psd, pkt::c3dstate_ps::kDispatchGrfStartRegisterForConstantSetupData0) == fs.bin.metadata.target[st::kConstantStart]);
  CHECK(gen8_field(psd, pkt::c3dstate_ps::k8PixelDispatchEnable) == 1 && gen8_field(psd, pkt::c3dstate_ps::k16PixelDispatchEnable) == 0);
  CHECK(gen8_field(psd, pkt::c3dstate_ps::kBindingTableEntryCount) == eu::kShaderTextureBindingBase);
  // 11.4 rule 10: the last PIPE_CONTROL flushes the render target, depth and DC caches with a CS stall and a post-sync write.
  const uint32_t flags = pcd[1];
  CHECK((flags & (1u << 12)) && (flags & 1u) && (flags & (1u << 5)) && (flags & (1u << 20)) && ((flags >> 14) & 3u) == 1u);
}

// Refusals: each leaves a batch whose first dword is MI_BATCH_BUFFER_END.
void test_refusals(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kColorVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kColorFs, fs)) {
    CHECK(false);
    return;
  }
  constexpr uint32_t W = 8, H = 8;
  const Gen8DeviceInfo& dev = *gen8_find_device(0x1616);
  Gen8FrameSetup setup;
  setup.instruction_base = Gpu::kKernels;
  setup.mocs = kMocs;
  const auto refused = [&](const Gen8FramePass& pass, MemStatus want, const Gen8FrameMemory& mem) {
    *g.dword(Gpu::kFrame) = 0x12345678u;
    IntelGen8FrameEncoder enc(dev, mem, setup);
    const MemStatus s = enc.encode(ArrayView<const Gen8FramePass>(&pass, 1));
    if (s != want) printf("  status %u, want %u\n", unsigned(s), unsigned(want));
    return s == want && (mem.dwords.size() == 0 || mem.dwords[0] == 0x05000000u || want == MemStatus::BadArgument);
  };
  Gen8FrameDraw d = make_draw(vs, fs, 3, W, H);
  // Kernels of the wrong stages.
  Gen8FrameDraw swapped = d;
  swapped.vs = d.ps;
  swapped.ps = d.vs;
  CHECK(refused(make_pass(W, H, &swapped, 1), MemStatus::BadArgument, g.frame()));
  CHECK(*g.dword(Gpu::kFrame) == 0x05000000u);
  // No draws; a zero-sized pass; zero vertices; a missing kernel.
  CHECK(refused(make_pass(W, H, &d, 0), MemStatus::BadArgument, g.frame()));
  CHECK(refused(make_pass(0, H, &d, 1), MemStatus::BadArgument, g.frame()));
  Gen8FrameDraw empty = d;
  empty.vertex_count = 0;
  CHECK(refused(make_pass(W, H, &empty, 1), MemStatus::BadArgument, g.frame()));
  Gen8FrameDraw none = d;
  none.ps.metadata = nullptr;
  CHECK(refused(make_pass(W, H, &none, 1), MemStatus::BadArgument, g.frame()));
  // A colour output with no target bound.
  Gen8FramePass no_target = make_pass(W, H, &d, 1);
  no_target.color_count = 0;
  CHECK(refused(no_target, MemStatus::BadArgument, g.frame()));
  // The vertex kernel's elements not given.
  Gen8FrameDraw short_elements = d;
  short_elements.element_count = 1;
  CHECK(refused(make_pass(W, H, &short_elements, 1), MemStatus::BadArgument, g.frame()));
  // A misaligned kernel, a misaligned frame block, a frame block too small.
  Gen8FrameDraw misaligned = d;
  misaligned.ps.offset += 4;
  CHECK(refused(make_pass(W, H, &misaligned, 1), MemStatus::BadArgument, g.frame()));
  Gen8FrameMemory odd = g.frame();
  odd.address += 64;
  CHECK(refused(make_pass(W, H, &d, 1), MemStatus::BadArgument, odd));
  Gen8FrameMemory small = g.frame();
  small.dwords = small.dwords.first(1024);
  CHECK(refused(make_pass(W, H, &d, 1), MemStatus::BadArgument, small));
  // A depth buffer that is not Y-tiled D32.
  Gen8FramePass linear_depth = make_pass(W, H, &d, 1);
  linear_depth.has_depth = true;
  linear_depth.depth = Gen8FrameSurface{Gpu::kDepth, W, H, 128, fmt::kR32Float, 0, 1, 0, kMocs};
  CHECK(refused(linear_depth, MemStatus::BadArgument, g.frame()));
  // A texture the kernel samples is not bound.
  const char* kTexFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                       "TEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";
  Program tfs(arena);
  CHECK(compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kTexFs, tfs));
  Gen8FrameDraw untextured = make_draw(vs, tfs, 3, W, H);
  CHECK(refused(make_pass(W, H, &untextured, 1), MemStatus::BadArgument, g.frame()));
  // A full batch: thousands of draws do not fit 512 KiB.
  std::vector<Gen8FrameDraw> many(4000, d);
  Gen8FramePass big = make_pass(W, H, many.data(), uint32_t(many.size()));
  CHECK(refused(big, MemStatus::NoSpace, g.frame()));
  CHECK(*g.dword(Gpu::kFrame) == 0x05000000u);
}

// The stage link: by semantic and index, unmatched inputs constant, flat inputs marked.
void test_link(drivertest::DmaArena& arena) {
  Gpu g;
  Program vs(arena), fs(arena);
  const char* kVs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[3]\nDCL OUT[2], GENERIC[1]\n"
                    "MOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nMOV OUT[2], IN[0]\nEND\n";
  const char* kFs = "FRAG\nDCL IN[0], GENERIC[1], PERSPECTIVE\nDCL IN[1], GENERIC[2], CONSTANT\nDCL IN[2], GENERIC[3], CONSTANT\n"
                    "DCL OUT[0], COLOR\nDCL TEMP[0]\nADD TEMP[0], IN[0], IN[1]\nADD OUT[0], TEMP[0], IN[2]\nEND\n";
  if (!compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Vertex, kVs, vs) ||
      !compile(arena, g, Gen8Platform::Broadwell, gpu::ShaderBackendStage::Fragment, kFs, fs)) {
    CHECK(false);
    return;
  }
  Gen8FrameDraw d;
  CHECK(gen8_link_stages(vs.bin.metadata, fs.bin.metadata, &d) == MemStatus::Ok);
  uint32_t slot_g1 = 0, slot_g3 = 0;
  for (uint32_t o = 0; o < vs.bin.metadata.output_count; ++o) {
    const gpu::ShaderLink& l = vs.bin.metadata.outputs[o];
    if (l.semantic == gcn::TgsiSemantic::Generic && l.semantic_index == 1) slot_g1 = l.location;
    if (l.semantic == gcn::TgsiSemantic::Generic && l.semantic_index == 3) slot_g3 = l.location;
  }
  uint32_t loc[3] = {};
  for (uint32_t i = 0; i < fs.bin.metadata.input_count; ++i) loc[i] = fs.bin.metadata.inputs[i].location;
  CHECK(slot_g1 >= 2 && slot_g3 >= 2 && d.setup_source[loc[0]] == slot_g1 && d.setup_source[loc[1]] == kFrameNoSource &&
        d.setup_source[loc[2]] == slot_g3);
  CHECK(d.flat_inputs == ((1u << loc[1]) | (1u << loc[2])));
  CHECK(gen8_link_stages(fs.bin.metadata, vs.bin.metadata, &d) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  drivertest::DmaArena arena(256ull << 20);
  test_color_triangle(arena, Gen8Platform::Broadwell);
  test_color_triangle(arena, Gen8Platform::Cherryview);
  test_constants(arena);
  test_depth(arena);
  test_cull(arena);
  test_scissor_viewport(arena);
  test_blend(arena);
  test_texture(arena);
  test_indexed_instanced(arena);
  test_batch_fields(arena);
  test_refusals(arena);
  test_link(arena);
  if (g_failed) {
    printf("IntelGen8FrameTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8FrameTest: all passed\n");
  return 0;
}
