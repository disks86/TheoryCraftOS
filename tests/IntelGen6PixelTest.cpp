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

// Pixel check of the Sandy Bridge 3D device (IntelGen6GraphicsDevice; checklist G10c). Every render batch the device submits runs
// through the 3D pipeline model of FakeIntelGen6Pipeline.hpp (vertex fetch, the device's SIMD4x2 vertex kernels and SIMD8 pixel
// kernels on the EU model, setup, the rasteriser, the sampler, the output merger, depth), while the memory is live; the pixels are
// then read back from the images and compared with a reference computed here from the API's rules alone (Vulkan clip space, the
// viewport, pixel centres, interpolation, blending, nearest sampling):
//  - colour clears of B8G8R8A8 and R8G8B8A8 images, an interpolated-colour triangle with W = 1 and a perspective one;
//  - culling by front face both ways (the meaning of SF's front winding bit: status file), the scissor and the viewport;
//  - depth with the HiZ depth clear: Less and Greater, the write and its absence, two draws in order;
//  - blending (source over, a constant colour, write masks), push constants to both stages, textures of both byte orders;
//  - indexed draws with a base vertex, points and lines, many draws over several batches;
//  - present through the 3D pipeline on a pre-production part (section 16), into linear and X-tiled surfaces.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen6Batch.hpp"
#include "FakeIntelGen6Pipeline.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6GraphicsDevice.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::MemStatus;
using drivertest::DmaArena;
namespace g = graphics;

namespace {

// The render and blitter engines: memory at made-up GPU addresses below 4 GiB; every render batch runs through the pipeline model.
class FakeEngine final : public IIntelGen6RenderEngine, public fake_gen6_pipeline::Memory {
 public:
  explicit FakeEngine(allocators::IAllocator& allocator) : allocator_(allocator), model(*this) {}
  MemStatus allocate(uint64_t bytes, Gen6GpuBuffer* out) override {
    release(out);
    if (bytes == 0) return MemStatus::BadArgument;
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    if (!out->memory.allocate(allocator_, rounded, 4096, hardware::driver::DmaZone::Below4G)) return MemStatus::OutOfMemory;
    out->gpu = next_;
    out->generation = 1;
    next_ += rounded + 0x10000;
    regions_[out->gpu] = out->memory.view();
    return MemStatus::Ok;
  }
  void release(Gen6GpuBuffer* buffer) override {
    if (buffer->gpu != 0) {
      regions_.erase(buffer->gpu);
      buffer->gpu = 0;
    }
    buffer->memory.release();
  }
  MemStatus run(Engine engine, const Gen6GpuBuffer& batch, uint32_t dwords) override {
    if (engine == Engine::Video || dwords == 0 || (dwords & 1u) || uint64_t{dwords} * 4 > batch.size()) return MemStatus::BadArgument;
    if (engine == Engine::Blitter) {
      ++blits;
      return blitter ? MemStatus::Ok : MemStatus::Unsupported;
    }
    ++batches;
    const ArrayView<const uint32_t> words = ConstByteView(batch.view()).cast<const uint32_t>();
    std::vector<uint32_t> copy(words.data(), words.data() + dwords);
    if (!model.execute(copy.data(), dwords)) {
      printf("  model: %s\n", model.error().c_str());
      ++gen6_batch_test::g_failed;
    }
    return MemStatus::Ok;
  }
  bool usable() const override { return true; }
  bool blitter_usable() const override { return blitter; }
  const TierLimits& limits() const override { return tier_limits(Tier::Gt2); }
  uint32_t generation() const override { return 1; }

  // fake_gen6_pipeline::Memory
  bool read(uint64_t address, void* out, uint32_t bytes) override {
    ByteView v = find(address, bytes);
    if (v.size() != bytes) return false;
    memcpy(out, v.data(), bytes);
    return true;
  }
  bool write(uint64_t address, const void* in, uint32_t bytes) override {
    ByteView v = find(address, bytes);
    if (v.size() != bytes) return false;
    memcpy(v.data(), in, bytes);
    return true;
  }
  ByteView find(uint64_t address, uint64_t bytes) const {
    auto it = regions_.upper_bound(address);
    if (it == regions_.begin()) return {};
    --it;
    const uint64_t offset = address - it->first;
    if (offset > it->second.size() || bytes > it->second.size() - offset) return {};
    return it->second.subview(offset, bytes);
  }

  bool blitter = true;
  uint32_t batches = 0, blits = 0;

 private:
  allocators::IAllocator& allocator_;
  uint64_t next_ = 0x100000;
  std::map<uint64_t, ByteView> regions_;

 public:
  fake_gen6_pipeline::Pipeline model;
};

constexpr uint32_t kW = 64, kH = 32;

const char* kVertex = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kVertexConst =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nADD OUT[0], IN[0], CONST[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
const char* kFragmentFlat = "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
const char* kFragmentConst = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL CONST[0..1]\nMOV OUT[0], CONST[1]\nEND\n";
const char* kFragmentTexture =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

struct Vertex {
  float position[4];
  float color[4];
};

struct Rig {
  DmaArena arena{256ull << 20};
  FakeEngine engine{arena};
  IntelGen6GraphicsDevice device{arena, engine};
  std::vector<g::IShaderModule*> modules;
  std::vector<g::IPipeline*> pipelines;
  std::vector<g::IBuffer*> buffers;
  std::vector<g::IImage*> images;
  std::vector<g::ICommandBuffer*> commands;
  Rig() { CHECK(device.initialize() == MemStatus::Ok); }
  ~Rig() {
    for (g::ICommandBuffer* c : commands) device.destroy_command_buffer(c);
    for (g::IPipeline* p : pipelines) device.destroy_pipeline(p);
    for (g::IShaderModule* m : modules) device.destroy_shader_module(m);
    for (g::IBuffer* b : buffers) device.destroy_buffer(b);
    for (g::IImage* i : images) device.destroy_image(i);
  }
  g::IShaderModule* module(g::ShaderStage stage, const char* text) {
    g::ShaderModuleDesc d;
    d.stage = stage;
    d.tgsi = text;
    g::IShaderModule* m = device.create_shader_module(d);
    if (!m) printf("  module: %s\n", device.last_message());
    if (m) modules.push_back(m);
    return m;
  }
  g::IImage* image(g::Format f, uint32_t usage, uint32_t w = kW, uint32_t h = kH) {
    g::ImageDesc d;
    d.extent = {w, h};
    d.format = f;
    d.usage = usage;
    g::IImage* i = device.create_image(d);
    if (i) images.push_back(i);
    return i;
  }
  // (An R8G8B8A8 image cannot be presented: the display scans out B8G8R8A8.)
  g::IImage* color(g::Format f = g::Format::B8G8R8A8Unorm) {
    return image(f, g::kImageColorAttachment | (f == g::Format::B8G8R8A8Unorm ? g::kImagePresent : 0u));
  }
  g::IImage* depth() { return image(g::Format::D32Float, g::kImageDepthAttachment); }
  g::GraphicsPipelineDesc desc(const char* vs = kVertex, const char* fs = kFragment) {
    g::GraphicsPipelineDesc p;
    p.vertex_shader = module(g::ShaderStage::Vertex, vs);
    p.fragment_shader = module(g::ShaderStage::Fragment, fs);
    p.vertex_stride = sizeof(Vertex);
    p.attributes[0] = {0, g::VertexFormat::Float4, 0};
    p.attributes[1] = {1, g::VertexFormat::Float4, 16};
    p.attribute_count = 2;
    p.varying_count = 1;
    p.cull_mode = g::CullMode::None;
    return p;
  }
  g::IPipeline* pipeline(const g::GraphicsPipelineDesc& d) {
    g::IPipeline* p = d.vertex_shader && d.fragment_shader ? device.create_graphics_pipeline(d) : nullptr;
    if (!p) printf("  pipeline: %s\n", device.last_message());
    if (p) pipelines.push_back(p);
    return p;
  }
  g::IBuffer* buffer(const void* data, uint32_t bytes, uint32_t usage) {
    g::IBuffer* b = device.create_buffer(bytes, usage);
    if (!b) return nullptr;
    ByteView m = b->map();
    memcpy(m.data(), data, bytes);
    b->unmap();
    buffers.push_back(b);
    return b;
  }
  g::IBuffer* vertices(const std::vector<Vertex>& v) { return buffer(v.data(), uint32_t(v.size() * sizeof(Vertex)), g::kBufferVertex); }
  g::ICommandBuffer* begin(g::IImage* color, g::IImage* depth, bool clear_color = true, float clear_depth = 0.5f) {
    g::ICommandBuffer* c = device.create_command_buffer();
    if (!c) return nullptr;
    commands.push_back(c);
    c->begin();
    g::RenderPassBegin p;
    p.color = color;
    p.depth = depth;
    p.clear_color = clear_color && color;
    p.clear_depth = depth != nullptr;
    p.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
    p.clear_depth_value = clear_depth;
    c->begin_render_pass(p);
    return c;
  }
  bool submit(g::ICommandBuffer* c) {
    c->end_render_pass();
    const bool ok = device.submit(c);
    if (!ok) printf("  submit failed: %s\n", device.last_message());
    return ok;
  }
  std::vector<uint32_t> pixels(g::IImage* i, uint32_t w = kW, uint32_t h = kH) {
    std::vector<uint32_t> out(size_t(w) * h, 0);
    CHECK(i->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
};

// --- the reference: Vulkan clip space and viewport, pixel centres, perspective interpolation ------------------------------------------

uint8_t unorm8(float v) { return static_cast<uint8_t>(floorf((v < 0 ? 0 : (v > 1 ? 1 : v)) * 255.0f + 0.5f)); }
uint32_t argb(float r, float g, float b, float a) {
  return uint32_t(unorm8(a)) << 24 | uint32_t(unorm8(r)) << 16 | uint32_t(unorm8(g)) << 8 | unorm8(b);
}
constexpr uint32_t kBlue = 0xFF0000FFu;   // the clear colour of every pass
bool close(uint32_t a, uint32_t b, int tolerance = 1) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int d = int((a >> s) & 0xFFu) - int((b >> s) & 0xFFu);
    if (d > tolerance || d < -tolerance) return false;
  }
  return true;
}

struct Reference {
  // 0: outside, 1: inside, 2: too close to an edge to say (not compared).
  static int coverage(const float (&x)[3], const float (&y)[3], float px, float py, float* l) {
    const float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    float e[3];
    for (int k = 0; k < 3; ++k) {
      const int a = (k + 1) % 3, b = (k + 2) % 3;
      e[k] = ((x[b] - x[a]) * (py - y[a]) - (y[b] - y[a]) * (px - x[a])) / area;
    }
    int state = 1;
    for (int k = 0; k < 3; ++k) {
      if (fabsf(e[k]) < 1e-3f) state = 2;
      else if (e[k] < 0) return 0;
    }
    for (int k = 0; k < 3; ++k) l[k] = e[k];
    return state;
  }
};

// The window position of a clip-space vertex in a viewport (Vulkan: +Y down, depth 0 to 1).
void window(const Vertex& v, const g::Viewport& vp, float* x, float* y) {
  const float w = v.position[3];
  *x = vp.x + (v.position[0] / w + 1.0f) * vp.width / 2.0f;
  *y = vp.y + (v.position[1] / w + 1.0f) * vp.height / 2.0f;
}

// The expected image of triangles drawn over the clear colour (interpolated colour, perspective-correct; later triangles over earlier).
std::vector<int> expected(const std::vector<Vertex>& v, const g::Viewport& vp, std::vector<uint32_t>* out, bool flat_last = false,
                          const g::Rect2D* scissor = nullptr) {
  out->assign(size_t(kW) * kH, kBlue);
  std::vector<int> known(size_t(kW) * kH, 1);
  for (size_t t = 0; t + 2 < v.size(); t += 3) {
    float x[3], y[3];
    for (int k = 0; k < 3; ++k) window(v[t + k], vp, &x[k], &y[k]);
    for (uint32_t py = 0; py < kH; ++py)
      for (uint32_t px = 0; px < kW; ++px) {
        if (scissor && (int32_t(px) < scissor->x || int32_t(py) < scissor->y || px >= scissor->x + scissor->width || py >= scissor->y + scissor->height))
          continue;
        float l[3];
        const int c = Reference::coverage(x, y, float(px) + 0.5f, float(py) + 0.5f, l);
        if (c == 0) continue;
        const size_t i = size_t(py) * kW + px;
        if (c == 2) {
          known[i] = 0;
          continue;
        }
        float q[3], sum = 0;
        for (int k = 0; k < 3; ++k) sum += q[k] = l[k] / v[t + k].position[3];
        float col[4];
        for (int ch = 0; ch < 4; ++ch) {
          col[ch] = 0;
          for (int k = 0; k < 3; ++k) col[ch] += q[k] / sum * v[t + k].color[ch];
          if (flat_last) col[ch] = v[t + 2].color[ch];
        }
        (*out)[i] = argb(col[0], col[1], col[2], col[3]);
      }
  }
  return known;
}

uint32_t compare_image(const std::vector<uint32_t>& got, const std::vector<uint32_t>& want, const std::vector<int>& known, const char* what,
                       int tolerance = 1) {
  uint32_t bad = 0;
  for (size_t i = 0; i < want.size(); ++i) {
    if (!known[i] || close(got[i], want[i], tolerance)) continue;
    if (bad < 4) printf("  %s: pixel (%zu, %zu) is %08x, expected %08x\n", what, i % kW, i / kW, got[i], want[i]);
    ++bad;
  }
  CHECK(bad == 0);
  return bad;
}

const g::Viewport kFull{0, 0, float(kW), float(kH), 0, 1};

// ---------------------------------------------------------------- tests

void test_clear() {
  printf("clear\n");
  for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    Rig r;
    g::IImage* c = r.color(f);
    g::ICommandBuffer* cb = c ? r.begin(c, nullptr) : nullptr;
    CHECK(cb && r.submit(cb));
    if (!cb) return;
    const std::vector<uint32_t> px = r.pixels(c);
    uint32_t bad = 0;
    for (uint32_t p : px) bad += p != kBlue;
    CHECK(bad == 0);
    CHECK(r.engine.model.stats.ps_threads == kW * kH / 8);
    // A second clear of another colour in the same submit.
    g::ICommandBuffer* again = r.device.create_command_buffer();
    r.commands.push_back(again);
    again->begin();
    g::RenderPassBegin p;
    p.color = c;
    p.clear_color = true;
    p.clear_color_value = {0.25f, 0.5f, 0.75f, 0.5f};
    again->begin_render_pass(p);
    CHECK(r.submit(again));
    const std::vector<uint32_t> second = r.pixels(c);
    bad = 0;
    for (uint32_t q : second) bad += !close(q, argb(0.25f, 0.5f, 0.75f, 0.5f), 0);
    CHECK(bad == 0);
  }
}

void test_triangle() {
  printf("triangle\n");
  Rig r;
  g::IImage* c = r.color();
  g::IPipeline* p = r.pipeline(r.desc());
  // Window corners away from pixel centres: (3.3, 2.7), (60.1, 9.2), (21.6, 29.9).
  const auto ndc_x = [](float x) { return x / (kW / 2.0f) - 1.0f; };
  const auto ndc_y = [](float y) { return y / (kH / 2.0f) - 1.0f; };
  std::vector<Vertex> v = {{{ndc_x(3.3f), ndc_y(2.7f), 0.5f, 1}, {1, 0, 0, 1}},
                           {{ndc_x(60.1f), ndc_y(9.2f), 0.5f, 1}, {0, 1, 0, 1}},
                           {{ndc_x(21.6f), ndc_y(29.9f), 0.5f, 1}, {0, 0, 1, 0.5f}}};
  // A second triangle with W from 1 to 4 (perspective-correct interpolation).
  std::vector<Vertex> persp = {{{ndc_x(40.2f), ndc_y(1.4f), 0.2f, 1}, {1, 1, 0, 1}},
                               {{ndc_x(62.7f) * 4, ndc_y(30.6f) * 4, 0.4f * 4, 4}, {0, 1, 1, 1}},
                               {{ndc_x(33.1f) * 2, ndc_y(25.3f) * 2, 0.6f * 2, 2}, {1, 0, 1, 1}}};
  for (const Vertex& x : persp) v.push_back(x);
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  CHECK(r.submit(cb));
  std::vector<uint32_t> want;
  const std::vector<int> known = expected(v, kFull, &want);
  compare_image(r.pixels(c), want, known, "triangle");
  CHECK(r.engine.model.stats.vs_threads >= 3 && r.engine.model.stats.culled == 0);
}

// SF's front winding: the front face is the winding seen on the target with row 0 at the top.
void test_winding() {
  printf("winding\n");
  // Top-left, bottom-left, bottom-right of the target: counter-clockwise as seen with row 0 at the top.
  const std::vector<Vertex> ccw = {{{-0.81f, -0.83f, 0.5f, 1}, {1, 0, 0, 1}}, {{-0.82f, 0.79f, 0.5f, 1}, {1, 0, 0, 1}},
                                   {{0.83f, 0.81f, 0.5f, 1}, {1, 0, 0, 1}}};
  const std::vector<Vertex> cw = {ccw[0], ccw[2], ccw[1]};
  struct Case {
    g::CullMode cull;
    g::FrontFace front;
    bool counter_clockwise;
    bool drawn;
  };
  const Case cases[] = {
      {g::CullMode::Back, g::FrontFace::CounterClockwise, true, true},   {g::CullMode::Back, g::FrontFace::CounterClockwise, false, false},
      {g::CullMode::Back, g::FrontFace::Clockwise, true, false},         {g::CullMode::Back, g::FrontFace::Clockwise, false, true},
      {g::CullMode::Front, g::FrontFace::CounterClockwise, true, false}, {g::CullMode::Front, g::FrontFace::CounterClockwise, false, true},
      {g::CullMode::None, g::FrontFace::Clockwise, true, true},
  };
  for (const Case& k : cases) {
    Rig r;
    g::IImage* c = r.color();
    g::GraphicsPipelineDesc d = r.desc();
    d.cull_mode = k.cull;
    d.front_face = k.front;
    g::IPipeline* p = r.pipeline(d);
    g::IBuffer* vb = r.vertices(k.counter_clockwise ? ccw : cw);
    g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
    CHECK(cb != nullptr);
    if (!cb) return;
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    CHECK(r.submit(cb));
    const std::vector<uint32_t> px = r.pixels(c);
    uint32_t red = 0;
    for (uint32_t q : px) red += q == 0xFFFF0000u;
    if ((red > 0) != k.drawn) printf("  cull %u front %u ccw %d: %u red pixels\n", unsigned(k.cull), unsigned(k.front), k.counter_clockwise, red);
    CHECK((red > 0) == k.drawn);
    CHECK(r.engine.model.stats.culled == (k.drawn ? 0u : 1u));
  }
}

void test_scissor_viewport() {
  printf("scissor and viewport\n");
  Rig r;
  g::IImage* c = r.color();
  g::IPipeline* p = r.pipeline(r.desc());
  // Two triangles over the whole clip square.
  const std::vector<Vertex> quad = {{{-1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{-1, 1, 0.5f, 1}, {1, 1, 0, 1}},
                                    {{1, -1, 0.5f, 1}, {0, 1, 0, 1}},  {{1, 1, 0.5f, 1}, {1, 0, 1, 1}},  {{-1, 1, 0.5f, 1}, {1, 1, 0, 1}}};
  g::IBuffer* vb = r.vertices(quad);
  g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  const g::Viewport vp{8, 4, 40, 20, 0, 1};
  const g::Rect2D sc{12, 6, 30, 12};
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_viewport(vp);
  cb->set_scissor(sc);
  cb->draw(6);
  CHECK(r.submit(cb));
  std::vector<uint32_t> want;
  const std::vector<int> known = expected(quad, vp, &want, false, &sc);
  compare_image(r.pixels(c), want, known, "scissor");
  const std::vector<uint32_t> px = r.pixels(c);
  CHECK(px[0] == kBlue && px[size_t(6) * kW + 12] != kBlue && px[size_t(6) * kW + 11] == kBlue && px[size_t(17) * kW + 41] != kBlue &&
        px[size_t(18) * kW + 41] == kBlue && px[size_t(17) * kW + 42] == kBlue);
}

void test_depth() {
  printf("depth\n");
  Rig r;
  g::IImage* c = r.color();
  g::IImage* z = r.depth();
  g::GraphicsPipelineDesc d = r.desc();
  d.depth_test = true;
  d.depth_write = true;
  d.depth_compare = g::CompareOp::Less;
  g::IPipeline* less = r.pipeline(d);
  d.depth_compare = g::CompareOp::Greater;
  d.depth_write = false;
  g::IPipeline* greater = r.pipeline(d);
  // Left half at z 0.25 (red), then the whole target at z 0.4 (green, Less): green only on the right; then z 0.3 with Greater and no
  // write (white): white where the depth is 0.25 (the left), nothing changes the depth.
  const auto rect = [](float x0, float x1, float z, const float (&col)[4]) {
    std::vector<Vertex> v = {{{x0, -1, z, 1}, {}}, {{x1, -1, z, 1}, {}}, {{x0, 1, z, 1}, {}}, {{x1, -1, z, 1}, {}}, {{x1, 1, z, 1}, {}}, {{x0, 1, z, 1}, {}}};
    for (Vertex& x : v) memcpy(x.color, col, sizeof(col));
    return v;
  };
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, white[4] = {1, 1, 1, 1};
  std::vector<Vertex> all = rect(-1, 0, 0.25f, red);
  for (const Vertex& v : rect(-1, 1, 0.4f, green)) all.push_back(v);
  for (const Vertex& v : rect(-1, 1, 0.3f, white)) all.push_back(v);
  g::IBuffer* vb = r.vertices(all);
  g::ICommandBuffer* cb = c && z && less && greater && vb ? r.begin(c, z, true, 0.5f) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_vertex_buffer(vb);
  cb->bind_pipeline(less);
  cb->draw(12);
  cb->bind_pipeline(greater);
  cb->draw(6, 12);
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) bad += px[size_t(y) * kW + x] != (x < kW / 2 ? 0xFFFFFFFFu : 0xFF00FF00u);
  CHECK(bad == 0);
  // The logical depth: 0.25 on the left, 0.4 on the right (the Greater draw wrote nothing); the HiZ clear ran.
  const uint32_t address = static_cast<uint32_t>(r.device.gpu_address(z));
  CHECK(r.engine.model.depth_at(address, 3, 5) == 0.25f && r.engine.model.depth_at(address, 60, 20) == 0.4f);
  CHECK(r.engine.model.stats.hiz_clears >= 1 && r.engine.model.stats.depth_failed > 0);
}

void test_blend() {
  printf("blend\n");
  Rig r;
  g::IImage* c = r.color();
  g::GraphicsPipelineDesc d = r.desc();
  d.alpha_blend = true;
  g::IPipeline* over = r.pipeline(d);
  g::GraphicsPipelineDesc k = r.desc();
  k.blend.custom = true;
  k.blend.enable = true;
  k.blend.src_color = g::BlendFactor::ConstantColor;
  k.blend.dst_color = g::BlendFactor::One;
  k.blend.src_alpha = g::BlendFactor::Zero;
  k.blend.dst_alpha = g::BlendFactor::One;
  k.blend.write_mask = 0x7;   // red, green, blue: alpha stays
  k.blend.constant[0] = 0.5f;
  k.blend.constant[1] = 0.25f;
  k.blend.constant[2] = 0.0f;
  k.blend.constant[3] = 1.0f;
  g::IPipeline* constant = r.pipeline(k);
  const auto quad = [](float x0, float x1, float a) {
    std::vector<Vertex> v = {{{x0, -1, 0.5f, 1}, {}}, {{x1, -1, 0.5f, 1}, {}}, {{x0, 1, 0.5f, 1}, {}},
                             {{x1, -1, 0.5f, 1}, {}}, {{x1, 1, 0.5f, 1}, {}},  {{x0, 1, 0.5f, 1}, {}}};
    for (Vertex& x : v) {
      x.color[0] = 1;
      x.color[1] = 0.5f;
      x.color[2] = 0;
      x.color[3] = a;
    }
    return v;
  };
  std::vector<Vertex> all = quad(-1, 0, 0.25f);
  for (const Vertex& v : quad(0, 1, 0.0f)) all.push_back(v);
  g::IBuffer* vb = r.vertices(all);
  g::ICommandBuffer* cb = c && over && constant && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_vertex_buffer(vb);
  cb->bind_pipeline(over);
  cb->draw(6);
  cb->bind_pipeline(constant);
  cb->draw(6, 6);
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  // Left: (1, 0.5, 0, 0.25) over (0, 0, 1, 1): rgb = src * 0.25 + dst * 0.75, alpha 0.25 * 0.25 + 1 * 0.75.
  const uint32_t left = argb(0.25f, 0.125f, 0.75f, 0.8125f);
  // Right: src * constant + dst: (0.5, 0.125, 1), alpha kept at 1.
  const uint32_t right = argb(0.5f, 0.125f, 1.0f, 1.0f);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) bad += !close(px[size_t(y) * kW + x], x < kW / 2 ? left : right);
  if (bad) printf("  blend: %08x %08x (want %08x %08x)\n", px[0], px[kW - 1], left, right);
  CHECK(bad == 0);
}

void test_constants() {
  printf("push constants\n");
  Rig r;
  g::IImage* c = r.color();
  g::IPipeline* p = r.pipeline(r.desc(kVertexConst, kFragmentConst));
  // CONST[0] moves the triangle right by half the target; CONST[1] is its colour.
  const std::vector<Vertex> v = {{{-1.1f, -1.1f, 0.5f, 1}, {}}, {{-0.1f, -1.1f, 0.5f, 1}, {}}, {{-1.1f, 1.1f, 0.5f, 1}, {}},
                                 {{-0.1f, -1.1f, 0.5f, 1}, {}}, {{-0.1f, 1.1f, 0.5f, 1}, {}}, {{-1.1f, 1.1f, 0.5f, 1}, {}}};
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  const float constants[8] = {1.1f, 0.0f, 0.0f, 0.0f, 0.2f, 0.6f, 0.4f, 1.0f};
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(6);
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  const uint32_t want = argb(0.2f, 0.6f, 0.4f, 1.0f);
  uint32_t bad = 0;
  // x from 0 to 1 in NDC: the right half, columns 32 to 63 (centres 32.5 .. 63.5 strictly inside 32 .. 64).
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) bad += !close(px[size_t(y) * kW + x], x >= kW / 2 ? want : kBlue, 0);
  CHECK(bad == 0);
}

void test_texture() {
  printf("texture\n");
  for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    Rig r;
    g::IImage* c = r.color();
    g::IImage* tex = r.image(f, g::kImageSampled, 4, 4);
    g::GraphicsPipelineDesc d = r.desc(kVertex, kFragmentTexture);
    d.texture_count = 1;
    g::IPipeline* p = r.pipeline(d);
    std::vector<uint32_t> texels(16);
    for (uint32_t i = 0; i < 16; ++i) texels[i] = 0xFF000000u | ((i * 0x0F0F0Fu) ^ (i & 1u ? 0x00FF0000u : 0x000000FFu));
    CHECK(tex && tex->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size())));
    // A quad over the target whose coordinate runs from 0 to 1 (texel (u * 4, v * 4) at each pixel centre).
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {0, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{-1, 1, 0.5f, 1}, {0, 1, 0, 1}},
                                   {{1, -1, 0.5f, 1}, {1, 0, 0, 1}},  {{1, 1, 0.5f, 1}, {1, 1, 0, 1}},  {{-1, 1, 0.5f, 1}, {0, 1, 0, 1}}};
    g::IBuffer* vb = r.vertices(v);
    g::ICommandBuffer* cb = c && p && vb && tex ? r.begin(c, nullptr) : nullptr;
    CHECK(cb != nullptr);
    if (!cb) return;
    g::SamplerDesc s;
    s.filter = g::Filter::Nearest;
    s.address_u = s.address_v = g::AddressMode::ClampToEdge;
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, tex, s);
    cb->draw(6);
    CHECK(r.submit(cb));
    const std::vector<uint32_t> px = r.pixels(c);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) {
        const uint32_t tx = (x * 4) / kW, ty = (y * 4) / kH;
        const uint32_t want = texels[ty * 4 + tx];
        if (px[size_t(y) * kW + x] != want && bad++ < 3) printf("  texture: (%u, %u) %08x want %08x\n", x, y, px[size_t(y) * kW + x], want);
      }
    CHECK(bad == 0);
    CHECK(r.engine.model.stats.samples >= kW * kH);
  }
}

void test_indexed_flat() {
  printf("indexed draws and flat inputs\n");
  Rig r;
  g::IImage* c = r.color();
  g::GraphicsPipelineDesc d = r.desc(kVertex, kFragmentFlat);
  g::IPipeline* p = r.pipeline(d);
  // Four filler vertices, then the triangle's three; the indices 2, 0, 1 with a base vertex of 4.
  std::vector<Vertex> v(4, Vertex{{9, 9, 9, 1}, {0, 0, 0, 1}});
  v.push_back({{-0.9f, 0.85f, 0.5f, 1}, {1, 0, 0, 1}});
  v.push_back({{0.93f, 0.87f, 0.5f, 1}, {0, 1, 0, 1}});
  v.push_back({{-0.91f, -0.88f, 0.5f, 1}, {0.2f, 0.4f, 0.6f, 1}});
  const uint16_t indices[4] = {2, 0, 1, 0};
  g::IBuffer* vb = r.vertices(v);
  g::IBuffer* ib = r.buffer(indices, sizeof(indices), g::kBufferIndex);
  g::ICommandBuffer* cb = c && p && vb && ib ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->bind_index_buffer(ib, g::IndexType::Uint16);
  cb->draw_indexed(3, 0, 4);
  CHECK(r.submit(cb));
  // The flat colour is the provoking vertex's: the first of the triangle (index 2: vertex 6) for a TGSI module (Direct3D convention).
  const std::vector<Vertex> tri = {v[6], v[4], v[5]};
  std::vector<uint32_t> want;
  std::vector<int> known = expected(tri, kFull, &want);
  for (size_t i = 0; i < want.size(); ++i)
    if (want[i] != kBlue) want[i] = argb(0.2f, 0.4f, 0.6f, 1.0f);
  compare_image(r.pixels(c), want, known, "indexed");
}

void test_points_lines() {
  printf("points and lines\n");
  Rig r;
  g::IImage* c = r.color();
  g::IPipeline* p = r.pipeline(r.desc());
  // Points at the centres of pixels (5, 3) and (40, 20); a horizontal line on row 10 from x 8 to 30; a vertical one on column 50 from
  // y 2 to 12 (window coordinates, ends on pixel edges).
  const auto at = [](float x, float y, const float (&col)[4]) {
    Vertex v{{x / (kW / 2.0f) - 1.0f, y / (kH / 2.0f) - 1.0f, 0.5f, 1}, {}};
    memcpy(v.color, col, sizeof(col));
    return v;
  };
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
  const std::vector<Vertex> v = {at(5.5f, 3.5f, red), at(40.5f, 20.5f, red), at(8, 10.5f, green), at(30, 10.5f, green), at(50.5f, 2, green), at(50.5f, 12, green)};
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_primitive_topology(g::PrimitiveTopology::PointList);
  cb->draw(2);
  cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  cb->draw(4, 2);
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      uint32_t want = kBlue;
      if ((x == 5 && y == 3) || (x == 40 && y == 20)) want = 0xFFFF0000u;
      if ((y == 10 && x >= 8 && x < 30) || (x == 50 && y >= 2 && y < 12)) want = 0xFF00FF00u;
      if (px[size_t(y) * kW + x] != want && bad++ < 3) printf("  points/lines: (%u, %u) %08x want %08x\n", x, y, px[size_t(y) * kW + x], want);
    }
  CHECK(bad == 0);
}

// Enough draws for several batches: each a small triangle in its own cell; all of them land.
void test_many_batches() {
  printf("many batches\n");
  Rig r;
  g::IImage* c = r.color();
  g::IPipeline* p = r.pipeline(r.desc());
  std::vector<Vertex> v;
  constexpr uint32_t kCells = 256;   // 16 x 8 cells of 4 x 4 pixels, each covered twice
  for (uint32_t i = 0; i < kCells; ++i) {
    const uint32_t cell = i % 128, cx = (cell % 16) * 4, cy = (cell / 16) * 4;
    const float shade = float(i) / float(kCells);
    const auto at = [&](float x, float y) { return Vertex{{x / (kW / 2.0f) - 1.0f, y / (kH / 2.0f) - 1.0f, 0.5f, 1}, {shade, 1 - shade, 0, 1}}; };
    v.push_back(at(float(cx) + 0.2f, float(cy) + 0.1f));
    v.push_back(at(float(cx) + 3.9f, float(cy) + 0.3f));
    v.push_back(at(float(cx) + 0.1f, float(cy) + 3.8f));
  }
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  for (uint32_t i = 0; i < kCells; ++i) cb->draw(3, 3 * i);
  CHECK(r.submit(cb));
  CHECK(r.engine.batches >= 2);
  std::vector<uint32_t> want;
  const std::vector<int> known = expected(v, kFull, &want);
  compare_image(r.pixels(c), want, known, "many");
}

// Section 16: no blitter; present() copies through the 3D pipeline into linear and X-tiled surfaces.
void test_present_3d() {
  printf("present through the 3D pipeline\n");
  Rig r;
  r.engine.blitter = false;
  g::IImage* c = r.color();
  std::vector<uint32_t> pixels(size_t(kW) * kH);
  for (uint32_t k = 0; k < pixels.size(); ++k) pixels[k] = 0xFF000000u | (k * 2654435761u >> 8);
  CHECK(c && c->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  for (BltTiling tiling : {BltTiling::Linear, BltTiling::X}) {
    const uint32_t sw = 96, sh = 40;   // larger than the image: the rest stays as it was
    const uint32_t pitch = tiling == BltTiling::X ? 512u : 448u;
    Gen6GpuBuffer screen;
    CHECK(r.engine.allocate(uint64_t{pitch} * 48, &screen) == MemStatus::Ok);
    ByteView bytes = screen.view();
    memset(bytes.data(), 0x5A, bytes.size());
    GdPresentSurface s;
    s.address = static_cast<uint32_t>(screen.gpu);
    s.pitch = pitch;
    s.width = sw;
    s.height = sh;
    s.tiling = tiling;
    CHECK(r.device.set_present_surface(s) == MemStatus::Ok);
    const uint32_t blits = r.engine.blits, batches = r.engine.batches;
    CHECK(r.device.present(c));
    CHECK(r.engine.blits == blits && r.engine.batches == batches + 1);
    uint32_t bad = 0, outside = 0;
    for (uint32_t y = 0; y < sh; ++y)
      for (uint32_t x = 0; x < sw; ++x) {
        const uint64_t at = fake_gen6_pipeline::tiled_address(0, pitch, tiling == BltTiling::X, false, x * 4, y);
        uint32_t got = 0;
        memcpy(&got, bytes.data() + at, 4);
        if (x < kW && y < kH) bad += got != pixels[size_t(y) * kW + x];
        else outside += got != 0x5A5A5A5Au;
      }
    if (bad) printf("  present %s: %u wrong pixels\n", tiling == BltTiling::X ? "X" : "linear", bad);
    CHECK(bad == 0 && outside == 0);
    r.engine.release(&screen);
  }
  // Surfaces the 3D pipeline cannot render to are refused up front: a linear pitch not a multiple of 64, an X-tiled address that is
  // not page aligned.
  GdPresentSurface odd;
  odd.address = 0x200000u;
  odd.pitch = 4 * 100;
  odd.width = 100;
  odd.height = 10;
  CHECK(r.device.set_present_surface(odd) == MemStatus::BadArgument);
  odd.tiling = BltTiling::X;
  odd.pitch = 512;
  odd.address = 0x200040u;
  CHECK(r.device.set_present_surface(odd) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_clear();
  test_triangle();
  test_winding();
  test_scissor_viewport();
  test_depth();
  test_blend();
  test_constants();
  test_texture();
  test_indexed_flat();
  test_points_lines();
  test_many_batches();
  test_present_3d();
  if (gen6_batch_test::g_failed) {
    printf("IntelGen6PixelTest: %d failures\n", gen6_batch_test::g_failed);
    return 1;
  }
  printf("IntelGen6PixelTest: passed\n");
  return 0;
}
