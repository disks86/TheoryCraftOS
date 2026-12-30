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

// Host test of the Gen4 draw assembly (IntelGen4Draw, checklist G12e): TGSI programs compiled by the EU unit's back end, the program
// image with the setup and clip kernels, the state heap and the batch of one or more draws, run on the 3D pipeline model
// tests/FakeIntelGen4Render.hpp (every kernel executed on the EU models) on 965G, G45 and Ironlake. The pictures are compared with a
// reference rasteriser written here (perspective-correct interpolation of the vertex colours); the refusals leave the batch alone.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen4Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Draw.hpp"

using namespace hardware::intel_gen4;
namespace e = hardware::intel_eu;
namespace gpu = hardware::gpu;
namespace fr = fake_intel_gen4_render;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Group kGroups[] = {Group::I965G, Group::G45, Group::Ironlake};
const char* gname(Group g) { return g == Group::I965G ? "965G" : (g == Group::G45 ? "G45" : "Ironlake"); }

constexpr uint32_t kMemBase = 0x00100000, kMemBytes = 4u << 20;
constexpr uint32_t kProgram = 0x00110000, kHeap = 0x00200000, kHeapBytes = 256 * 1024;
constexpr uint32_t kTarget = 0x00300000, kDepth = 0x00310000, kVertices = 0x00320000, kIndices = 0x00321000;
constexpr uint32_t kW = 64, kH = 64, kPitch = kW * 4;

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\n"
    "MAD OUT[0], IN[0], CONST[0], CONST[1]\nMOV OUT[1], IN[1]\nEND\n";
const char* kFragment =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\nMUL OUT[0], IN[0], CONST[0]\nEND\n";
const char* kFlat = "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";

struct Vertex {
  float pos[4];
  float color[4];
};

bool compile(drivertest::DmaArena& arena, Group g, gpu::ShaderBackendStage stage, const char* text, const e::Gen4FragmentState& fs,
             gpu::ShaderBinary& out) {
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  const gpu::ShaderError err = compile_gen4_shader(arena, g, src, gen4_shader_config(8, fs), out);
  if (err != gpu::ShaderError::None) printf("  [%s] compile: %s (%s)\n", gname(g), gpu::shader_error_name(err), out.message);
  return err == gpu::ShaderError::None;
}

// One test machine: GPU memory, the program in it, a target, a depth buffer and the vertex data.
struct Rig {
  explicit Rig(Group group) : g(group), model(group, mem), builder(group) {
    mem.base = kMemBase;
    mem.bytes.assign(kMemBytes, 0);
  }
  Group g;
  fr::Memory mem;
  fr::RenderModel model;
  IntelGen4DrawBuilder builder;
  std::vector<uint32_t> batch = std::vector<uint32_t>(4096, 0);

  GpuHeap heap() { return GpuHeap(ByteView(mem.at(kHeap), kHeapBytes), kHeap); }
  void put_program(const IntelGen4Program& p) { memcpy(mem.at(kProgram), p.image.view().data(), p.image.size()); }
  void put_vertices(const std::vector<Vertex>& v) { memcpy(mem.at(kVertices), v.data(), v.size() * sizeof(Vertex)); }
  void clear_target(uint32_t value) {
    for (uint32_t i = 0; i < kW * kH; ++i) mem.w32(kTarget + 4 * i, value);
  }
  void clear_depth(float z) {
    for (uint32_t i = 0; i < kPitch * kH / 4; ++i) mem.w32(kDepth + 4 * i, fr::fb(z));
  }
  uint32_t pixel(uint32_t x, uint32_t y) const { return mem.r32(kTarget + y * kPitch + x * 4); }
  bool run(uint64_t dwords) {
    std::vector<uint32_t> b(batch.begin(), batch.begin() + long(dwords));
    b.push_back(0x05000000u);   // MI_BATCH_BUFFER_END
    const bool ok = model.run(b);
    if (!ok) printf("  [%s] model: %s\n", gname(g), model.error() ? model.error() : "?");
    return ok;
  }
};

const VertexBuffer kBuffer{0, false, 0, sizeof(Vertex), kVertices, 0};
const VertexAttribute kAttributes[2] = {{0, 0, format::kR32g32b32a32Float, 4, false}, {0, 16, format::kR32g32b32a32Float, 4, false}};

// A draw of `count` vertices from the rig's vertex buffer with the usual state.
DrawState basic_state(const IntelGen4Program& p, uint32_t count, const uint32_t* vsc, const uint32_t* fsc, VertexBuffer* vb) {
  DrawState d;
  d.program = &p;
  d.program_address = kProgram;
  d.has_color = true;
  d.color.role = SurfaceRole::RenderTarget;
  d.color.type = SurfaceType::Type2D;
  d.color.format = 0x0C0;   // B8G8R8A8_UNORM
  d.color.width = kW;
  d.color.height = kH;
  d.color.pitch = kPitch;
  d.color.tiling = Tiling::Linear;
  d.color.address = kTarget;
  d.depth.present = false;
  d.fb_width = kW;
  d.fb_height = kH;
  d.viewport.m00 = kW / 2.0f;
  d.viewport.m11 = -(kH / 2.0f);
  d.viewport.m22 = 0.5f;
  d.viewport.m30 = kW / 2.0f;
  d.viewport.m31 = kH / 2.0f;
  d.viewport.m32 = 0.5f;
  d.viewport.scissor = ScissorBox{0, 0, kW - 1, kH - 1};
  d.raster.cull = CullMode::None;
  d.vs_constants = ArrayView<const uint32_t>(vsc, 8);
  d.fs_constants = ArrayView<const uint32_t>(fsc, 4);
  vb->size = count * sizeof(Vertex);
  d.vertex_buffers = ArrayView<const VertexBuffer>(vb, 1);
  d.attributes = ArrayView<const VertexAttribute>(kAttributes, 2);
  d.primitive.topology = enums::PrimTopoType3d::kTrilist;
  d.primitive.vertex_count = count;
  return d;
}

// Reference: the pixel centre (x + 0.5, y + 0.5) against the triangle in window coordinates; the colour interpolated
// perspective-correct, times the tint. `margin`: how far inside (in pixels of edge distance) a pixel must be to count as covered or
// outside for sure; returns 1 inside, 0 outside, -1 too close to an edge.
struct Ref {
  float sx[3], sy[3], rhw[3], c[3][4], zn[3];
};
Ref reference(const std::vector<Vertex>& v, const float scale[4], const float offset[4], uint32_t first) {
  Ref r;
  for (uint32_t k = 0; k < 3; ++k) {
    float clip[4];
    for (uint32_t i = 0; i < 4; ++i) clip[i] = v[first + k].pos[i] * scale[i] + offset[i];
    r.rhw[k] = 1.0f / clip[3];
    r.sx[k] = (clip[0] * r.rhw[k]) * (kW / 2.0f) + kW / 2.0f;
    r.sy[k] = (clip[1] * r.rhw[k]) * -(kH / 2.0f) + kH / 2.0f;
    r.zn[k] = clip[2] * r.rhw[k];
    for (uint32_t i = 0; i < 4; ++i) r.c[k][i] = v[first + k].color[i];
  }
  return r;
}
int ref_pixel(const Ref& r, uint32_t x, uint32_t y, float margin, float out[4], float* zndc) {
  const float px = float(x) + 0.5f, py = float(y) + 0.5f;
  const float det = (r.sx[1] - r.sx[0]) * (r.sy[2] - r.sy[0]) - (r.sx[2] - r.sx[0]) * (r.sy[1] - r.sy[0]);
  float l[3];
  bool in = true, clear = true;
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t a = (k + 1) % 3, b = (k + 2) % 3;
    const float e = ((r.sx[b] - r.sx[a]) * (py - r.sy[a]) - (r.sy[b] - r.sy[a]) * (px - r.sx[a])) / det;
    l[k] = e;
    const float len = sqrtf((r.sx[b] - r.sx[a]) * (r.sx[b] - r.sx[a]) + (r.sy[b] - r.sy[a]) * (r.sy[b] - r.sy[a]));
    const float dist = e * fabsf(det) / (len > 0 ? len : 1);
    in = in && dist > 0;
    clear = clear && fabsf(dist) > margin;
  }
  if (!clear) return -1;
  float wsum = 0;
  for (uint32_t k = 0; k < 3; ++k) wsum += l[k] * r.rhw[k];
  for (uint32_t i = 0; i < 4; ++i) {
    float s = 0;
    for (uint32_t k = 0; k < 3; ++k) s += l[k] * r.c[k][i] * r.rhw[k];
    out[i] = s / wsum;
  }
  if (zndc) *zndc = l[0] * r.zn[0] + l[1] * r.zn[1] + l[2] * r.zn[2];
  return in ? 1 : 0;
}
uint32_t bgra(const float c[4]) {
  auto q = [](float v) { return uint32_t(lrintf((v < 0 ? 0 : (v > 1 ? 1 : v)) * 255.0f)); };
  return q(c[2]) | q(c[1]) << 8 | q(c[0]) << 16 | q(c[3]) << 24;
}
bool close_pixel(uint32_t got, uint32_t want, uint32_t tolerance) {
  for (uint32_t k = 0; k < 4; ++k) {
    const int a = int((got >> (8 * k)) & 0xFF), b = int((want >> (8 * k)) & 0xFF);
    if (a - b > int(tolerance) || b - a > int(tolerance)) return false;
  }
  return true;
}

struct Programs {
  explicit Programs(drivertest::DmaArena& a) : vs(a), fs(a), program(a) {}
  gpu::ShaderBinary vs, fs;
  IntelGen4Program program;
};

bool make_program(drivertest::DmaArena& arena, Group g, const char* fragment, const e::Gen4FragmentState& state, Programs& p) {
  if (!compile(arena, g, gpu::ShaderBackendStage::Vertex, kVertex, state, p.vs)) return false;
  if (!compile(arena, g, gpu::ShaderBackendStage::Fragment, fragment, state, p.fs)) return false;
  ProgramDesc desc;
  desc.vertex = &p.vs;
  desc.fragment = &p.fs;
  const DrawStatus s = build_program(arena, g, desc, p.program);
  if (s != DrawStatus::Ok) printf("  [%s] build_program: %s\n", gname(g), draw_status_name(s));
  return s == DrawStatus::Ok;
}

const float kScale[4] = {1, 1, 1, 1}, kOffset[4] = {0, 0, 0, 0};

void constants(const float scale[4], const float offset[4], const float tint[4], uint32_t vsc[8], uint32_t fsc[4]) {
  for (uint32_t i = 0; i < 4; ++i) {
    vsc[i] = fr::fb(scale[i]);
    vsc[4 + i] = fr::fb(offset[i]);
    fsc[i] = fr::fb(tint[i]);
  }
}

// Compares the target with the reference for one triangle drawn over a cleared target; the pixels outside stay `background`.
void compare_triangle(Rig& rig, const Ref& ref, const float tint[4], uint32_t background, const char* what, bool flat, const float* flat_color) {
  uint32_t checked = 0, bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      float c[4];
      const int in = ref_pixel(ref, x, y, 0.05f, c, nullptr);
      if (in < 0) continue;
      ++checked;
      uint32_t want = background;
      if (in) {
        float t[4];
        for (uint32_t i = 0; i < 4; ++i) t[i] = (flat ? flat_color[i] : c[i]) * tint[i];
        want = bgra(t);
      }
      if (!close_pixel(rig.pixel(x, y), want, 2)) {
        if (bad < 4) printf("  [%s %s] pixel %u,%u: %08x, expected %08x\n", gname(rig.g), what, x, y, rig.pixel(x, y), want);
        ++bad;
      }
    }
  CHECK(bad == 0);
  CHECK(checked > kW * kH / 2);
}

void test_smooth_triangle() {
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    Programs p(arena);
    CHECK(make_program(arena, g, kFragment, e::Gen4FragmentState{}, p));
    Rig rig(g);
    rig.put_program(p.program);
    // Perspective: the three vertices have different w.
    const std::vector<Vertex> v = {{{-0.9f, -0.9f, 0.1f, 1.0f}, {1, 0, 0, 1}},
                                   {{1.6f, -1.2f, 0.2f, 2.0f}, {0, 1, 0, 1}},
                                   {{-0.3f, 1.05f, 0.3f, 1.5f}, {0, 0, 1, 1}}};
    rig.put_vertices(v);
    rig.clear_target(0);
    const float tint[4] = {1, 0.5f, 1, 1};
    uint32_t vsc[8], fsc[4];
    constants(kScale, kOffset, tint, vsc, fsc);
    VertexBuffer vb = kBuffer;
    DrawState d = basic_state(p.program, 3, vsc, fsc, &vb);
    GpuHeap heap = rig.heap();
    IntelMemCommandWriter w{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
    CHECK(rig.builder.begin_batch(heap, w) == DrawStatus::Ok);
    const DrawStatus s = rig.builder.draw(d, heap, w);
    if (s != DrawStatus::Ok) printf("  [%s] draw: %s at %s\n", gname(g), draw_status_name(s), rig.builder.failed_step());
    CHECK(s == DrawStatus::Ok);
    CHECK(rig.run(w.count()));
    compare_triangle(rig, reference(v, kScale, kOffset, 0), tint, 0, "smooth", false, nullptr);
    CHECK(rig.model.stats().vs_threads == 2 && rig.model.stats().sf_threads == 1 && rig.model.stats().trivially_accepted == 1);
    CHECK(rig.model.stats().ps_threads > 0);
    // The URB_FENCE of the draw does not cross 64 bytes (11.3), whatever the offset the draw starts at.
    for (uint32_t pad = 0; pad < 16; ++pad) {
      IntelMemCommandWriter w2{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
      GpuHeap h2 = rig.heap();
      CHECK(rig.builder.begin_batch(h2, w2) == DrawStatus::Ok);
      for (uint32_t i = 0; i < pad; ++i) CHECK(w2.emit(0));
      CHECK(rig.builder.draw(d, h2, w2) == DrawStatus::Ok);
      for (uint64_t i = 0; i < w2.count(); ++i)
        if ((rig.batch[i] & 0xFFFF0000u) == (cmd::UrbFence::kHeader[gen_slot(gen_index(g))] & 0xFFFF0000u)) CHECK((i % 16) <= 12);
    }
  }
}

void test_flat_and_indexed() {
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    Programs p(arena);
    CHECK(make_program(arena, g, kFlat, e::Gen4FragmentState{}, p));
    Rig rig(g);
    rig.put_program(p.program);
    const std::vector<Vertex> v = {{{-0.8f, -0.8f, 0, 1}, {1, 0, 0, 1}}, {{0.8f, -0.8f, 0, 1}, {0, 1, 0, 1}}, {{0, 0.8f, 0, 1}, {0.2f, 0.4f, 0.6f, 1}}};
    rig.put_vertices(v);
    // Indices 2, 0, 1: the provoking vertex (last, 11.9) is vertex 1.
    const uint16_t idx[4] = {2, 0, 1, 0};
    memcpy(rig.mem.at(kIndices), idx, sizeof(idx));
    rig.clear_target(0xFF000000u);
    const float one[4] = {1, 1, 1, 1};
    uint32_t vsc[8], fsc[4];
    constants(kScale, kOffset, one, vsc, fsc);
    VertexBuffer vb = kBuffer;
    DrawState d = basic_state(p.program, 3, vsc, fsc, &vb);
    d.indexed = true;
    d.index.index_bytes = 2;
    d.index.address = kIndices;
    d.index.size = 6;
    GpuHeap heap = rig.heap();
    IntelMemCommandWriter w{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
    CHECK(rig.builder.begin_batch(heap, w) == DrawStatus::Ok);
    CHECK(rig.builder.draw(d, heap, w) == DrawStatus::Ok);
    CHECK(rig.run(w.count()));
    const std::vector<Vertex> ordered = {v[2], v[0], v[1]};
    compare_triangle(rig, reference(ordered, kScale, kOffset, 0), one, 0xFF000000u, "flat", true, v[1].color);
  }
}

void test_depth_and_blend() {
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    e::Gen4FragmentState depth_state;
    depth_state.depth_test = true;
    depth_state.depth_write = true;
    Programs p(arena);
    CHECK(make_program(arena, g, kFragment, depth_state, p));
    Rig rig(g);
    rig.put_program(p.program);
    // A small near triangle, then a full-screen far quad (two triangles): the quad shows around the triangle only.
    const std::vector<Vertex> v = {
        {{-0.5f, -0.5f, -0.4f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, -0.4f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, -0.4f, 1}, {1, 0, 0, 1}},
        {{-1, -1, 0.6f, 1}, {0, 1, 0, 1}},        {{1, -1, 0.6f, 1}, {0, 1, 0, 1}},        {{1, 1, 0.6f, 1}, {0, 1, 0, 1}},
        {{-1, -1, 0.6f, 1}, {0, 1, 0, 1}},        {{1, 1, 0.6f, 1}, {0, 1, 0, 1}},         {{-1, 1, 0.6f, 1}, {0, 1, 0, 1}}};
    rig.put_vertices(v);
    rig.clear_target(0);
    rig.clear_depth(1.0f);
    const float one[4] = {1, 1, 1, 1};
    uint32_t vsc[8], fsc[4];
    constants(kScale, kOffset, one, vsc, fsc);
    VertexBuffer vb = kBuffer;
    vb.size = uint32_t(v.size() * sizeof(Vertex));
    DrawState d = basic_state(p.program, 3, vsc, fsc, &vb);
    vb.size = uint32_t(v.size() * sizeof(Vertex));
    d.depth.present = true;
    d.depth.type = SurfaceType::Type2D;
    d.depth.format = DepthFormat::D32Float;
    d.depth.pitch = kPitch;
    d.depth.tiling = Tiling::Y;
    d.depth.address = kDepth;
    d.depth.width = kW;
    d.depth.height = kH;
    d.cc.depth_test = true;
    d.cc.depth_function = enums::CompareFunction3d::kLess;
    d.cc.depth_write = true;
    GpuHeap heap = rig.heap();
    IntelMemCommandWriter w{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
    CHECK(rig.builder.begin_batch(heap, w) == DrawStatus::Ok);
    CHECK(rig.builder.draw(d, heap, w) == DrawStatus::Ok);
    DrawState quad = d;
    quad.primitive.start = 3;
    quad.primitive.vertex_count = 6;
    const DrawStatus s = rig.builder.draw(quad, heap, w);
    if (s != DrawStatus::Ok) printf("  [%s] quad: %s at %s\n", gname(g), draw_status_name(s), rig.builder.failed_step());
    CHECK(s == DrawStatus::Ok);
    CHECK(rig.run(w.count()));
    CHECK(rig.model.stats().depth_failed > 0);
    const Ref tri = reference(v, kScale, kOffset, 0);
    uint32_t red = 0, green = 0, bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) {
        float c[4];
        const int in = ref_pixel(tri, x, y, 0.05f, c, nullptr);
        if (in < 0) continue;
        const uint32_t want = in ? 0xFFFF0000u : 0xFF00FF00u;
        if (rig.pixel(x, y) == want) (in ? red : green)++;
        else ++bad;
      }
    CHECK(bad == 0 && red > 100 && green > 1000);
    // The depth buffer holds the triangle's depth (z * 0.5 + 0.5 = 0.3) inside it, 0.8 elsewhere (Y-tiled, 9.2).
    auto depth = [&](uint32_t x, uint32_t y) {
      const uint32_t xb = x * 4;
      return fr::bf(rig.mem.r32(kDepth + ((y / 32) * (kPitch / 128) + xb / 128) * 4096 + ((xb % 128) / 16) * 512 + (y % 32) * 16 + xb % 16));
    };
    CHECK(fabsf(depth(32, 32) - 0.3f) < 1e-4f && fabsf(depth(2, 2) - 0.8f) < 1e-4f && fabsf(depth(61, 60) - 0.8f) < 1e-4f);

    // Blending: a half-transparent white full-screen quad over the picture (SRC_ALPHA, INV_SRC_ALPHA, ADD), depth test off.
    const std::vector<Vertex> q = {{{-1, -1, 0, 1}, {1, 1, 1, 0.5f}}, {{1, -1, 0, 1}, {1, 1, 1, 0.5f}}, {{1, 1, 0, 1}, {1, 1, 1, 0.5f}},
                                   {{-1, -1, 0, 1}, {1, 1, 1, 0.5f}}, {{1, 1, 0, 1}, {1, 1, 1, 0.5f}}, {{-1, 1, 0, 1}, {1, 1, 1, 0.5f}}};
    rig.put_vertices(q);
    drivertest::DmaArena arena2;
    Programs p2(arena2);
    CHECK(make_program(arena2, g, kFragment, e::Gen4FragmentState{}, p2));
    rig.put_program(p2.program);
    VertexBuffer vb2 = kBuffer;
    DrawState b = basic_state(p2.program, 6, vsc, fsc, &vb2);
    b.color.blend = true;
    b.cc.blend.enable = true;
    b.cc.blend.color_src = enums::ColorBufferBlendFactor3d::kSrcAlpha;
    b.cc.blend.color_dst = enums::ColorBufferBlendFactor3d::kInvSrcAlpha;
    b.cc.blend.alpha_src = enums::ColorBufferBlendFactor3d::kSrcAlpha;
    b.cc.blend.alpha_dst = enums::ColorBufferBlendFactor3d::kInvSrcAlpha;
    GpuHeap h2 = rig.heap();
    IntelMemCommandWriter w2{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
    CHECK(rig.builder.begin_batch(h2, w2) == DrawStatus::Ok);
    CHECK(rig.builder.draw(b, h2, w2) == DrawStatus::Ok);
    CHECK(rig.run(w2.count()));
    // Red 255 -> 0.5 * 1 + 0.5 * 1 = 255 in red, 128 in green and blue; green pixels -> 128, 255, 128; alpha 0.5 * 0.5 + 0.5 = 0.75.
    CHECK(close_pixel(rig.pixel(32, 32), 0xBFFF8080u, 1));
    CHECK(close_pixel(rig.pixel(2, 2), 0xBF80FF80u, 1));
  }
}

void test_clipped() {
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    Programs p(arena);
    CHECK(make_program(arena, g, kFragment, e::Gen4FragmentState{}, p));
    Rig rig(g);
    rig.put_program(p.program);
    // Vertex 2 lies in front of the near plane (z < -w): the clipper hands the triangle to the clip kernel (11.8).
    const std::vector<Vertex> v = {{{-0.8f, -0.8f, 0.2f, 1}, {1, 0, 0, 1}}, {{0.8f, -0.7f, 0.4f, 1}, {0, 1, 0, 1}}, {{0.1f, 0.8f, -2.5f, 1.2f}, {0, 0, 1, 1}}};
    rig.put_vertices(v);
    rig.clear_target(0);
    const float one[4] = {1, 1, 1, 1};
    uint32_t vsc[8], fsc[4];
    constants(kScale, kOffset, one, vsc, fsc);
    VertexBuffer vb = kBuffer;
    DrawState d = basic_state(p.program, 3, vsc, fsc, &vb);
    GpuHeap heap = rig.heap();
    IntelMemCommandWriter w{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
    CHECK(rig.builder.begin_batch(heap, w) == DrawStatus::Ok);
    CHECK(rig.builder.draw(d, heap, w) == DrawStatus::Ok);
    CHECK(rig.run(w.count()));
    CHECK(rig.model.stats().clipped == 1 && rig.model.stats().clip_threads == 1);
    const Ref ref = reference(v, kScale, kOffset, 0);
    uint32_t drawn = 0, bad = 0, culled = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) {
        float c[4], z = 0;
        const int in = ref_pixel(ref, x, y, 0.05f, c, &z);
        if (in < 0) continue;
        const uint32_t got = rig.pixel(x, y);
        const bool visible = in == 1 && z > -1.0f + 0.05f;
        const bool hidden = in == 0 || z < -1.0f - 0.05f;
        if (visible) {
          ++drawn;
          if (!close_pixel(got, bgra(c), 2)) ++bad;
        } else if (hidden) {
          if (in == 1) ++culled;
          if (got != 0) ++bad;
        }
      }
    if (bad) printf("  [%s clipped] %u pixels wrong\n", gname(g), bad);
    CHECK(bad == 0 && drawn > 200 && culled > 20);
  }
}

// A full-screen quad as a strip of four and as a fan of four: every pixel covered once (the shared edge belongs to one triangle by the
// top-left rule, so a 50% blend shows a double hit), on every generation.
void test_strip_and_fan() {
  for (Group g : kGroups) {
    for (uint32_t topology : {uint32_t(enums::PrimTopoType3d::kTristrip), uint32_t(enums::PrimTopoType3d::kTrifan)}) {
      drivertest::DmaArena arena;
      Programs p(arena);
      CHECK(make_program(arena, g, kFragment, e::Gen4FragmentState{}, p));
      Rig rig(g);
      rig.put_program(p.program);
      const float c[4] = {1, 1, 1, 0.5f};
      std::vector<Vertex> v;
      if (topology == enums::PrimTopoType3d::kTristrip)
        v = {{{-1, -1, 0, 1}, {c[0], c[1], c[2], c[3]}}, {{1, -1, 0, 1}, {c[0], c[1], c[2], c[3]}}, {{-1, 1, 0, 1}, {c[0], c[1], c[2], c[3]}}, {{1, 1, 0, 1}, {c[0], c[1], c[2], c[3]}}};
      else
        v = {{{-1, -1, 0, 1}, {c[0], c[1], c[2], c[3]}}, {{1, -1, 0, 1}, {c[0], c[1], c[2], c[3]}}, {{1, 1, 0, 1}, {c[0], c[1], c[2], c[3]}}, {{-1, 1, 0, 1}, {c[0], c[1], c[2], c[3]}}};
      rig.put_vertices(v);
      rig.clear_target(0);
      const float one[4] = {1, 1, 1, 1};
      uint32_t vsc[8], fsc[4];
      constants(kScale, kOffset, one, vsc, fsc);
      VertexBuffer vb = kBuffer;
      DrawState d = basic_state(p.program, 4, vsc, fsc, &vb);
      d.primitive.topology = topology;
      d.color.blend = true;
      d.cc.blend.enable = true;
      d.cc.blend.color_src = enums::ColorBufferBlendFactor3d::kSrcAlpha;
      d.cc.blend.color_dst = enums::ColorBufferBlendFactor3d::kInvSrcAlpha;
      d.cc.blend.independent_alpha = true;
      d.cc.blend.alpha_src = enums::ColorBufferBlendFactor3d::kOne;
      d.cc.blend.alpha_dst = enums::ColorBufferBlendFactor3d::kZero;
      GpuHeap heap = rig.heap();
      IntelMemCommandWriter w{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
      CHECK(rig.builder.begin_batch(heap, w) == DrawStatus::Ok);
      CHECK(rig.builder.draw(d, heap, w) == DrawStatus::Ok);
      CHECK(rig.run(w.count()));
      uint32_t bad = 0;
      for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) bad += !close_pixel(rig.pixel(x, y), 0x80808080u, 1);
      if (bad) printf("  [%s topology %u] %u pixels not hit exactly once (0,0: %08x)\n", gname(g), topology, bad, rig.pixel(0, 0));
      CHECK(bad == 0);
      CHECK(rig.model.stats().sf_threads == 2);
    }
  }
}

void test_refusals() {
  drivertest::DmaArena arena;
  Programs p(arena);
  CHECK(make_program(arena, Group::G45, kFragment, e::Gen4FragmentState{}, p));
  Rig rig(Group::G45);
  const float one[4] = {1, 1, 1, 1};
  uint32_t vsc[8], fsc[4];
  constants(kScale, kOffset, one, vsc, fsc);
  VertexBuffer vb = kBuffer;
  DrawState d = basic_state(p.program, 3, vsc, fsc, &vb);
  GpuHeap heap = rig.heap();
  IntelMemCommandWriter w{ArrayView<uint32_t>(rig.batch.data(), rig.batch.size())};
  // Before begin_batch.
  CHECK(rig.builder.draw(d, heap, w) == DrawStatus::BadArgument && w.count() == 0);
  CHECK(rig.builder.begin_batch(GpuHeap(ByteView(rig.mem.at(kHeap + 64), 4096), kHeap + 64), w) == DrawStatus::BadArgument);
  CHECK(rig.builder.begin_batch(heap, w) == DrawStatus::Ok);
  const uint64_t start = w.count();
  // A program of another group.
  {
    IntelGen4DrawBuilder other(Group::Ironlake);
    IntelMemCommandWriter w2{ArrayView<uint32_t>(rig.batch.data() + 1024, 1024)};
    CHECK(other.begin_batch(heap, w2) == DrawStatus::Ok);
    const uint64_t n = w2.count();
    CHECK(other.draw(d, heap, w2) == DrawStatus::BadArgument && w2.count() == n);
  }
  // A topology of another class, too few constants, an unaligned program, no vertices.
  DrawState bad = d;
  bad.primitive.topology = enums::PrimTopoType3d::kLinelist;
  CHECK(rig.builder.draw(bad, heap, w) == DrawStatus::BadArgument && w.count() == start);
  bad = d;
  bad.fs_constants = ArrayView<const uint32_t>(fsc, 2);
  CHECK(rig.builder.draw(bad, heap, w) == DrawStatus::BadArgument && w.count() == start);
  bad = d;
  bad.program_address = kProgram + 32;
  CHECK(rig.builder.draw(bad, heap, w) == DrawStatus::BadArgument && w.count() == start);
  bad = d;
  bad.primitive.vertex_count = 0;
  CHECK(rig.builder.draw(bad, heap, w) == DrawStatus::Ok && w.count() == start);
  // A vertex attribute the program reads that the draw does not give.
  bad = d;
  bad.attributes = ArrayView<const VertexAttribute>(kAttributes, 1);
  CHECK(rig.builder.draw(bad, heap, w) == DrawStatus::BadArgument && w.count() == start);
  // A render target format the target use cannot have (R32G32B32_FLOAT is not a render target format).
  bad = d;
  bad.color.format = format::kR32g32b32Float;
  CHECK(rig.builder.draw(bad, heap, w) != DrawStatus::Ok && w.count() == start);
  // The heap full at every size up to what the draw needs; the batch untouched each time.
  {
    uint32_t needed = 0;
    GpuHeap probe = rig.heap();
    IntelMemCommandWriter w3{ArrayView<uint32_t>(rig.batch.data() + 2048, 2048)};
    CHECK(rig.builder.begin_batch(probe, w3) == DrawStatus::Ok);
    CHECK(rig.builder.draw(d, probe, w3) == DrawStatus::Ok);
    needed = probe.used();
    for (uint32_t size = 0; size < needed; size += 32) {
      GpuHeap small(ByteView(rig.mem.at(kHeap), size), kHeap);
      IntelMemCommandWriter w4{ArrayView<uint32_t>(rig.batch.data() + 2048, 2048)};
      CHECK(rig.builder.begin_batch(small, w4) == DrawStatus::Ok);
      const uint64_t n = w4.count();
      CHECK(rig.builder.draw(d, small, w4) == DrawStatus::NoHeap && w4.count() == n && small.used() == 0);
    }
  }
  // The batch full: every room short of the draw's commands.
  {
    GpuHeap h = rig.heap();
    std::vector<uint32_t> big(4096, 0);
    IntelMemCommandWriter full{ArrayView<uint32_t>(big.data(), big.size())};
    CHECK(rig.builder.begin_batch(h, full) == DrawStatus::Ok);
    const uint64_t pro = full.count();
    CHECK(rig.builder.draw(d, h, full) == DrawStatus::Ok);
    const uint64_t draw_dwords = full.count() - pro;
    for (uint64_t room = 0; room < draw_dwords; room += 3) {
      GpuHeap h2 = rig.heap();
      std::vector<uint32_t> part(pro + room, 0);
      IntelMemCommandWriter wp{ArrayView<uint32_t>(part.data(), part.size())};
      CHECK(rig.builder.begin_batch(h2, wp) == DrawStatus::Ok);
      CHECK(rig.builder.draw(d, h2, wp) == DrawStatus::NoSpace && wp.count() == pro && wp.ok() && h2.used() == 0);
    }
  }
  // build_program: binaries of another group, swapped stages.
  {
    IntelGen4Program other(arena);
    ProgramDesc desc;
    desc.vertex = &p.vs;
    desc.fragment = &p.fs;
    CHECK(build_program(arena, Group::Ironlake, desc, other) == DrawStatus::BadArgument);
    desc.vertex = &p.fs;
    desc.fragment = &p.vs;
    CHECK(build_program(arena, Group::G45, desc, other) == DrawStatus::BadArgument);
    desc.vertex = nullptr;
    CHECK(build_program(arena, Group::G45, desc, other) == DrawStatus::BadArgument);
    // Triangle-only rasterizer options on lines and points; depth clipping off is taken by every class.
    desc.vertex = &p.vs;
    desc.fragment = &p.fs;
    for (const DrawClass cls : {DrawClass::Lines, DrawClass::Points}) {
      desc.primitive = cls;
      for (uint32_t option = 0; option < 4; ++option) {
        desc.raster = ProgramRaster{};
        desc.raster.wireframe = option == 0;
        desc.raster.depth_bias = option == 1;
        desc.raster.cull_back = option == 2;
        desc.raster.cull_front = option == 3;
        CHECK(build_program(arena, Group::G45, desc, other) == DrawStatus::BadArgument);
      }
      desc.raster = ProgramRaster{};
      desc.raster.depth_clip = false;
      IntelGen4Program ok(arena);
      CHECK(build_program(arena, Group::G45, desc, ok) == DrawStatus::Ok && !ok.clip_raster && !ok.raster.depth_clip);
    }
    desc.primitive = DrawClass::Triangles;
    desc.raster = ProgramRaster{};
    desc.raster.wireframe = true;
    IntelGen4Program wire(arena);
    CHECK(build_program(arena, Group::G45, desc, wire) == DrawStatus::Ok && wire.clip_raster && wire.clip_constant_registers == 6);
  }
}

void test_out_of_memory() {
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    Programs p(arena);
    CHECK(make_program(arena, g, kFragment, e::Gen4FragmentState{}, p));
    ProgramDesc desc;
    desc.vertex = &p.vs;
    desc.fragment = &p.fs;
    bool reached = false;
    for (uint32_t n = 0; n < 400 && !reached; ++n) {
      IntelGen4Program out(arena);
      arena.fail_after(n);
      const DrawStatus s = build_program(arena, g, desc, out);
      arena.clear_failures();
      if (s == DrawStatus::Ok) reached = true;
      else CHECK(s == DrawStatus::OutOfMemory);
    }
    CHECK(reached);
  }
}

}  // namespace

int main() {
  test_smooth_triangle();
  test_flat_and_indexed();
  test_depth_and_blend();
  test_clipped();
  test_strip_and_fan();
  test_refusals();
  test_out_of_memory();
  if (g_failed) {
    printf("IntelGen4DrawTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4DrawTest: all passed\n");
  return 0;
}
