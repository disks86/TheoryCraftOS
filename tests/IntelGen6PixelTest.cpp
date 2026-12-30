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
//  - present through the 3D pipeline on a pre-production part (section 16), into linear and X-tiled surfaces;
//  - 4x multisampling: coverage at the sample positions and by the centre, lines, depth and stencil per sample, alpha to coverage, the
//    occlusion query's samples, and resolve_image (exact for a clear, the average of the samples, in two pieces for a wide image).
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
  bool swizzling() const override { return model.swizzle; }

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
  // `swizzle`: the GT swizzles bit 6 of tiled memory (9.6), which the model's GPU side and the device's CPU side must agree on.
  explicit Rig(bool swizzle = false) {
    engine.model.swizzle = swizzle;
    CHECK(device.initialize() == MemStatus::Ok);
  }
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
  g::IImage* depth_stencil() {
    g::ImageDesc d;
    d.extent = {kW, kH};
    d.format = g::Format::D32Float;
    d.usage = g::kImageDepthAttachment;
    d.stencil = true;
    g::IImage* i = device.create_image(d);
    if (i) images.push_back(i);
    return i;
  }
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

// A rectangle of two triangles from x0 to x1 (NDC) over the whole height, at depth z, in one colour.
std::vector<Vertex> band(float x0, float x1, float z, const float (&col)[4]) {
  std::vector<Vertex> v = {{{x0, -1, z, 1}, {}}, {{x1, -1, z, 1}, {}}, {{x0, 1, z, 1}, {}}, {{x1, -1, z, 1}, {}}, {{x1, 1, z, 1}, {}}, {{x0, 1, z, 1}, {}}};
  for (Vertex& x : v) memcpy(x.color, col, sizeof(col));
  return v;
}

// The stencil test with the separate W-tiled stencil buffer (11.7): the clear, every comparison's use as a mask, the three operations of
// a fragment's outcome (stencil fail, depth fail, pass) under the write mask, the compare mask, and the stencil values in memory.
void test_stencil() {
  printf("stencil\n");
  Rig r;
  g::IImage* c = r.color();
  g::IImage* z = r.depth_stencil();
  CHECK(c && z && r.device.stencil_address(z) != 0 && r.device.info().limits.stencil);
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, white[4] = {1, 1, 1, 1}, black[4] = {0, 0, 0, 1};
  g::GraphicsPipelineDesc d = r.desc();
  d.stencil.enable = true;
  // 1: the left half writes 0x5A (ALWAYS, REPLACE).
  d.stencil.compare = g::CompareOp::Always;
  d.stencil.pass_op = g::StencilOp::Replace;
  d.stencil.reference = 0x5A;
  g::IPipeline* mark = r.pipeline(d);
  // 2: the whole target where the stored value is 0x5A (EQUAL; nothing written).
  d.stencil.compare = g::CompareOp::Equal;
  d.stencil.pass_op = g::StencilOp::Keep;
  g::IPipeline* equal = r.pipeline(d);
  // 3: where (0x5A & 0xF0) != (stored & 0xF0), increment with wrap (the right half: 0x10 -> 0x11); the left fails and keeps it (fail op Keep).
  d.stencil.compare = g::CompareOp::NotEqual;
  d.stencil.compare_mask = 0xF0;
  d.stencil.pass_op = g::StencilOp::IncrementWrap;
  g::IPipeline* increment = r.pipeline(d);
  // 4: depth Less at z 0.9 against the cleared 0.5: every fragment passes the stencil test (ALWAYS) and fails depth: INVERT under write mask
  // 0x0F (left 0x5A -> 0x55, right 0x11 -> 0x1E); nothing drawn.
  d.stencil.compare = g::CompareOp::Always;
  d.stencil.compare_mask = 0xFF;
  d.stencil.pass_op = g::StencilOp::Zero;
  d.stencil.depth_fail_op = g::StencilOp::Invert;
  d.stencil.write_mask = 0x0F;
  d.depth_test = true;
  d.depth_compare = g::CompareOp::Less;
  g::IPipeline* invert = r.pipeline(d);
  // 5: LESS with reference 0x20: passes where 0x20 < stored (the left, 0x55): DecrementClamp there (0x54); the right (0x1E) fails: fail op
  // Zero (0x00). Drawn black where it passes.
  d.depth_test = false;
  d.stencil.compare = g::CompareOp::Less;
  d.stencil.reference = 0x20;
  d.stencil.write_mask = 0xFF;
  d.stencil.fail_op = g::StencilOp::Zero;
  d.stencil.pass_op = g::StencilOp::DecrementClamp;
  d.stencil.depth_fail_op = g::StencilOp::Keep;
  g::IPipeline* less = r.pipeline(d);
  std::vector<Vertex> all = band(-1, 0, 0.5f, red);
  for (const Vertex& v : band(-1, 1, 0.5f, green)) all.push_back(v);
  for (const Vertex& v : band(-1, 1, 0.5f, white)) all.push_back(v);
  for (const Vertex& v : band(-1, 1, 0.9f, red)) all.push_back(v);
  for (const Vertex& v : band(-1, 1, 0.5f, black)) all.push_back(v);
  g::IBuffer* vb = r.vertices(all);
  g::ICommandBuffer* cb = c && z && mark && equal && increment && invert && less && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = c;
  pass.depth = z;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  pass.clear_depth_value = 0.5f;
  pass.clear_stencil = true;
  pass.clear_stencil_value = 0x10;
  cb->begin_render_pass(pass);
  cb->bind_vertex_buffer(vb);
  g::IPipeline* order[5] = {mark, equal, increment, invert, less};
  // In the end: black on the left (draw 5), white on the right (draw 3).
  const uint32_t left_final = 0xFF000000u, right_final = 0xFFFFFFFFu;
  for (uint32_t k = 0; k < 5; ++k) {
    cb->bind_pipeline(order[k]);
    cb->draw(6, 6 * k);
  }
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) bad += px[size_t(y) * kW + x] != (x < kW / 2 ? left_final : right_final);
  CHECK(bad == 0);
  if (bad) printf("  %u pixels wrong (%08x %08x)\n", bad, px[0], px[kW - 1]);
  const uint32_t s = static_cast<uint32_t>(r.device.stencil_address(z));
  bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) bad += r.engine.model.stencil_at(s, x, y) != (x < kW / 2 ? 0x54 : 0x00);
  CHECK(bad == 0);
  if (bad) printf("  %u stencil values wrong (%d %d)\n", bad, r.engine.model.stencil_at(s, 0, 0), r.engine.model.stencil_at(s, kW - 1, 0));
  CHECK(r.engine.model.stats.stencil_failed > 0 && r.engine.model.stats.depth_failed > 0);
  // A second pass without the stencil clear keeps the values; one with it (0xFF) replaces them everywhere.
  for (bool clear : {false, true}) {
    g::ICommandBuffer* again = r.device.create_command_buffer();
    CHECK(again != nullptr);
    if (!again) return;
    r.commands.push_back(again);
    again->begin();
    pass.clear_color = false;
    pass.clear_depth = false;
    pass.clear_stencil = clear;
    pass.clear_stencil_value = 0xFF;
    again->begin_render_pass(pass);
    CHECK(r.submit(again));
    bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) bad += r.engine.model.stencil_at(s, x, y) != (clear ? 0xFF : (x < kW / 2 ? 0x54 : 0x00));
    CHECK(bad == 0);
  }
}

// Every stencil operation at the ends of its range, the clamps and the wraps; front and back faces share the state.
void test_stencil_operations() {
  printf("stencil operations\n");
  struct Case {
    g::StencilOp op;
    uint8_t start, reference, want;
  };
  const Case cases[] = {
      {g::StencilOp::Keep, 0x42, 0x07, 0x42},           {g::StencilOp::Zero, 0x42, 0x07, 0x00},
      {g::StencilOp::Replace, 0x42, 0x07, 0x07},        {g::StencilOp::IncrementClamp, 0xFF, 0x07, 0xFF},
      {g::StencilOp::IncrementClamp, 0x41, 0x07, 0x42}, {g::StencilOp::DecrementClamp, 0x00, 0x07, 0x00},
      {g::StencilOp::DecrementClamp, 0x43, 0x07, 0x42}, {g::StencilOp::Invert, 0x42, 0x07, 0xBD},
      {g::StencilOp::IncrementWrap, 0xFF, 0x07, 0x00},  {g::StencilOp::DecrementWrap, 0x00, 0x07, 0xFF},
  };
  for (const Case& k : cases) {
    Rig r;
    g::IImage* c = r.color();
    g::IImage* z = r.depth_stencil();
    g::GraphicsPipelineDesc d = r.desc();
    d.stencil.enable = true;
    d.stencil.compare = g::CompareOp::Always;
    d.stencil.pass_op = k.op;
    d.stencil.reference = k.reference;
    g::IPipeline* p = r.pipeline(d);
    // A front-facing band on the left, the same band wound the other way (a back face) on the right.
    const float col[4] = {1, 1, 0, 1};
    std::vector<Vertex> v = band(-1, 0, 0.5f, col);
    std::vector<Vertex> back = band(0, 1, 0.5f, col);
    std::swap(back[1], back[2]);
    std::swap(back[4], back[5]);
    for (const Vertex& x : back) v.push_back(x);
    g::IBuffer* vb = r.vertices(v);
    g::ICommandBuffer* cb = c && z && p && vb ? r.device.create_command_buffer() : nullptr;
    CHECK(cb != nullptr);
    if (!cb) return;
    r.commands.push_back(cb);
    cb->begin();
    g::RenderPassBegin pass;
    pass.color = c;
    pass.depth = z;
    pass.clear_stencil_value = k.start;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(12);
    CHECK(r.submit(cb));
    const uint32_t s = static_cast<uint32_t>(r.device.stencil_address(z));
    uint32_t bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) bad += r.engine.model.stencil_at(s, x, y) != k.want;
    if (bad) printf("  op %u from %02x: %u values wrong (%d)\n", unsigned(k.op), k.start, bad, r.engine.model.stencil_at(s, 0, 0));
    CHECK(bad == 0);
  }
}

// A fragment the shader discards changes neither colour nor stencil (the late test, 11.7 / StencilState); one it keeps takes its
// operation, also when it fails.
void test_stencil_discard() {
  printf("stencil and discard\n");
  Rig r;
  g::IImage* c = r.color();
  g::IImage* z = r.depth_stencil();
  const char* kill = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nKILL_IF IN[0].xxxx\nMOV OUT[0], IN[0]\nEND\n";
  g::GraphicsPipelineDesc d = r.desc(kVertex, kill);
  d.stencil.enable = true;
  d.stencil.compare = g::CompareOp::Equal;
  d.stencil.reference = 0x30;
  d.stencil.pass_op = g::StencilOp::IncrementClamp;
  d.stencil.fail_op = g::StencilOp::Invert;
  g::IPipeline* p = r.pipeline(d);
  // Red is +1 on the left half (kept), -1 on the right half (discarded); the bottom half of the stencil is 0x30 (passes), the top half
  // is cleared to 0x30 too and then set to 0x31 by a first draw, so it fails EQUAL.
  const float keep[4] = {1, 0, 0, 1}, drop[4] = {-1, 0, 0, 1};
  std::vector<Vertex> v = band(-1, 0, 0.5f, keep);
  for (const Vertex& x : band(0, 1, 0.5f, drop)) v.push_back(x);
  g::GraphicsPipelineDesc t = r.desc();
  t.stencil.enable = true;
  t.stencil.compare = g::CompareOp::Always;
  t.stencil.pass_op = g::StencilOp::Replace;
  t.stencil.reference = 0x31;
  g::IPipeline* top = r.pipeline(t);
  const float grey[4] = {0.5f, 0.5f, 0.5f, 1};
  const std::vector<Vertex> upper = {{{-1, -1, 0.5f, 1}, {}}, {{1, -1, 0.5f, 1}, {}}, {{-1, 0, 0.5f, 1}, {}},
                                     {{1, -1, 0.5f, 1}, {}},  {{1, 0, 0.5f, 1}, {}},  {{-1, 0, 0.5f, 1}, {}}};
  for (const Vertex& x : upper) {
    Vertex y = x;
    memcpy(y.color, grey, sizeof(grey));
    v.push_back(y);
  }
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && z && p && top && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = c;
  pass.depth = z;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  pass.clear_stencil_value = 0x30;
  cb->begin_render_pass(pass);
  cb->bind_vertex_buffer(vb);
  cb->bind_pipeline(top);
  cb->draw(6, 12);
  cb->bind_pipeline(p);
  cb->draw(12);
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  const uint32_t s = static_cast<uint32_t>(r.device.stencil_address(z));
  const uint32_t grey_px = argb(0.5f, 0.5f, 0.5f, 1);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      const bool left = x < kW / 2, upper_half = y < kH / 2;
      // Left (kept): the top fails (0x31 -> INVERT 0xCE, the grey stays), the bottom passes (0x30 -> 0x31, red). Right (discarded): as before.
      const uint32_t want_px = upper_half ? grey_px : (left ? 0xFFFF0000u : kBlue);
      const int want_s = left ? (upper_half ? 0xCE : 0x31) : (upper_half ? 0x31 : 0x30);
      bad += !close(px[size_t(y) * kW + x], want_px) || r.engine.model.stencil_at(s, x, y) != want_s;
    }
  if (bad) printf("  %u pixels wrong\n", bad);
  CHECK(bad == 0);
}

// Refusals: a stencil plane on a colour image, a stencil pipeline drawn into a pass whose depth image has none.
void test_stencil_refused() {
  printf("stencil refused\n");
  Rig r;
  g::ImageDesc bad;
  bad.extent = {kW, kH};
  bad.format = g::Format::B8G8R8A8Unorm;
  bad.usage = g::kImageColorAttachment;
  bad.stencil = true;
  CHECK(r.device.create_image(bad) == nullptr);
  g::IImage* c = r.color();
  g::IImage* z = r.depth();
  CHECK(z && r.device.stencil_address(z) == 0);
  g::GraphicsPipelineDesc d = r.desc();
  d.stencil.enable = true;
  g::IPipeline* p = r.pipeline(d);
  const float col[4] = {1, 0, 0, 1};
  g::IBuffer* vb = r.vertices(band(-1, 1, 0.5f, col));
  g::ICommandBuffer* cb = c && z && p && vb ? r.begin(c, z) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(!r.device.submit(cb) && r.device.failure() == GdFailure::BadDraw);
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
  for (int swizzle = 0; swizzle < 2; ++swizzle)
  for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    Rig r(swizzle != 0);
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

// --- the texture kinds (kFeatureTextureKinds) --------------------------------------------------------------------------------------------
//
// Each case draws bands across the target, a quad per band whose texture coordinate (u, v, w) is affine over it: at the centre of pixel
// (x, y) of a band of rows y0 .. y0 + rows it is base + dx * (x + 0.5) / kW + dy * (y - y0 + 0.5) / rows. The reference samples with the
// API's rules (IGraphicsDevice.hpp, ITextureSet::sample_volume): an array's layer w rounded to the nearest and clamped; a volume's depth w
// over its slices, the slices blended by a linear filter, clamped; a cube's direction picking the face of its longest axis and the point
// on it by the cube-map table, each face filtered alone. Pixels whose coordinate lies within 1/1000 of a texel edge or a rounding point
// are not compared (the EU's float arithmetic and the reference's may fall either side).

struct Band {
  float base[3], dx[3], dy[3];
};
const char* fragment_for(const char* target) {
  static char text[256];
  snprintf(text, sizeof(text), "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], %s, FLOAT\nTEX OUT[0], IN[0], SAMP[0], %s\nEND\n",
           target, target);
  return text;
}
// The quads of the bands, `rows` rows each from the top of the target.
std::vector<Vertex> band_quads(const std::vector<Band>& bands, uint32_t rows) {
  std::vector<Vertex> v;
  for (size_t k = 0; k < bands.size(); ++k) {
    const float top = -1.0f + 2.0f * float(k * rows) / float(kH), bottom = -1.0f + 2.0f * float((k + 1) * rows) / float(kH);
    const Band& b = bands[k];
    auto at = [&](float sx, float sy) {
      Vertex out{{-1.0f + 2.0f * sx, sy == 0 ? top : bottom, 0.5f, 1}, {0, 0, 0, 1}};
      for (int c = 0; c < 3; ++c) out.color[c] = b.base[c] + b.dx[c] * sx + b.dy[c] * sy;
      return out;
    };
    const Vertex tl = at(0, 0), tr = at(1, 0), bl = at(0, 1), br = at(1, 1);
    for (const Vertex& q : {tl, tr, bl, tr, br, bl}) v.push_back(q);
  }
  return v;
}
float band_coordinate(const Band& b, int c, uint32_t x, uint32_t y, uint32_t rows) {
  return b.base[c] + b.dx[c] * ((float(x) + 0.5f) / float(kW)) + b.dy[c] * ((float(y % rows) + 0.5f) / float(rows));
}
// Whether t lies within 1/1000 of a multiple of `step` shifted by `shift` (where nearest sampling or rounding changes its answer).
bool near_edge(float t, float step, float shift = 0) {
  const float q = (t - shift) / step;
  return fabsf(q - floorf(q + 0.5f)) < 1e-3f;
}
struct Plane2d {
  const std::vector<uint32_t>* texels;
  uint32_t w, h;
};
// Channel c of an 0xAARRGGBB texel (0 red, 1 green, 2 blue, 3 alpha).
float channel(uint32_t argb, int c) {
  static constexpr uint32_t kShift[4] = {16, 8, 0, 24};
  return float((argb >> kShift[c & 3]) & 0xFFu) / 255.0f;
}
// A clamped lookup of one plane: nearest, or bilinear between the four texels around the point. False when the point is too close to
// an edge to say (nearest only).
bool sample_plane(const Plane2d& p, float u, float v, bool linear, float (&out)[4]) {
  auto texel = [&](int32_t x, int32_t y) {
    x = x < 0 ? 0 : (x >= int32_t(p.w) ? int32_t(p.w) - 1 : x);
    y = y < 0 ? 0 : (y >= int32_t(p.h) ? int32_t(p.h) - 1 : y);
    return (*p.texels)[size_t(y) * p.w + uint32_t(x)];
  };
  const float fx = u * float(p.w), fy = v * float(p.h);
  if (!linear) {
    if (near_edge(fx, 1) || near_edge(fy, 1)) return false;
    const uint32_t t = texel(int32_t(floorf(fx)), int32_t(floorf(fy)));
    for (int c = 0; c < 4; ++c) out[c] = channel(t, c);
    return true;
  }
  const float gx = fx - 0.5f, gy = fy - 0.5f;
  const int32_t x0 = int32_t(floorf(gx)), y0 = int32_t(floorf(gy));
  const float ax = gx - floorf(gx), ay = gy - floorf(gy);
  const uint32_t t00 = texel(x0, y0), t10 = texel(x0 + 1, y0), t01 = texel(x0, y0 + 1), t11 = texel(x0 + 1, y0 + 1);
  for (int c = 0; c < 4; ++c)
    out[c] = (channel(t00, c) * (1 - ax) + channel(t10, c) * ax) * (1 - ay) + (channel(t01, c) * (1 - ax) + channel(t11, c) * ax) * ay;
  return true;
}
// The face of a cube a direction picks and the point on it (the API's table, as ITextureSet::sample_volume describes it).
bool reference_cube_face(float x, float y, float z, uint32_t* face, float* s, float* t, bool* tie) {
  const float ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
  float ma, sc, tc;
  if (ax >= ay && ax >= az) *face = x >= 0 ? 0 : 1, ma = ax, sc = x >= 0 ? -z : z, tc = -y;
  else if (ay >= az) *face = y >= 0 ? 2 : 3, ma = ay, sc = x, tc = y >= 0 ? z : -z;
  else *face = z >= 0 ? 4 : 5, ma = az, sc = z >= 0 ? x : -x, tc = -y;
  const float m2 = ax > ay ? (ax > az ? (ay > az ? ay : az) : ax) : (ay > az ? (ax > az ? ax : az) : ay);   // the second largest
  *tie = ma - m2 < 1e-3f;
  if (!(ma > 0)) return false;
  *s = (sc / ma + 1) * 0.5f;
  *t = (tc / ma + 1) * 0.5f;
  return true;
}
// A pattern of distinct texels for layer `l`.
std::vector<uint32_t> layer_texels(uint32_t l, uint32_t w, uint32_t h) {
  std::vector<uint32_t> t(size_t(w) * h);
  for (uint32_t i = 0; i < t.size(); ++i) t[i] = 0xFF000000u | ((l * 40u + 20u) << 16) | ((i * 37u) & 0xFFu) << 8 | ((i * 11u + l * 50u) & 0xFFu);
  return t;
}

void test_texture_kinds() {
  printf("texture kinds\n");
  for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm})
    for (int linear = 0; linear < 2; ++linear)
      for (g::TextureKind kind : {g::TextureKind::Texture2DArray, g::TextureKind::Texture3D, g::TextureKind::TextureCube}) {
        Rig r(linear != 0);   // (the swizzle of 9.6 on in half the cases)
        g::IImage* c = r.color();
        const uint32_t tw = 4, th = 4, layers = kind == g::TextureKind::TextureCube ? 6u : 4u;
        g::ImageDesc desc;
        desc.extent = {tw, th};
        desc.format = f;
        desc.usage = g::kImageSampled;
        desc.kind = kind;
        desc.layers = layers;
        g::IImage* tex = r.device.create_image(desc);
        if (tex) r.images.push_back(tex);
        CHECK(tex && tex->layer_count() == layers);
        if (!tex) return;
        std::vector<std::vector<uint32_t>> planes;
        for (uint32_t l = 0; l < layers; ++l) {
          planes.push_back(layer_texels(l, tw, th));
          CHECK(tex->write_layer_pixels(l, ArrayView<const uint32_t>(planes.back().data(), planes.back().size())));
        }
        const char* target = kind == g::TextureKind::Texture2DArray ? "2D_ARRAY" : kind == g::TextureKind::Texture3D ? "3D" : "CUBE";
        g::GraphicsPipelineDesc d = r.desc(kVertex, fragment_for(target));
        d.texture_count = 1;
        g::IPipeline* p = r.pipeline(d);
        // The bands: 8 of 4 rows.
        std::vector<Band> bands;
        constexpr uint32_t kRows = 4;
        if (kind == g::TextureKind::Texture2DArray) {
          // Layers by rounding (0.3 -> 0, 1.6 -> 2, 2.45 -> 2), clamping (-2 -> 0, 7.2 -> 3) and w running across a band (0 .. 3.9),
          // u and v over the layer and past it (clamped).
          const float ws[7] = {0.3f, 1.6f, 2.45f, -2.0f, 7.2f, 0.9f, 3.1f};
          for (float w : ws) bands.push_back(Band{{0.02f, 0.02f, w}, {0.96f, 0, 0}, {0, 0.96f, 0}});
          bands.push_back(Band{{-0.2f, 0.1f, 0.0f}, {1.4f, 0, 3.9f}, {0, 0.8f, 0}});
        } else if (kind == g::TextureKind::Texture3D) {
          // Slices at their centres and between them, clamped below and above, and w running across a band.
          const float ws[7] = {0.125f, 0.375f, 0.5f, 0.6f, -0.3f, 1.4f, 0.97f};
          for (float w : ws) bands.push_back(Band{{0.02f, 0.02f, w}, {0.96f, 0, 0}, {0, 0.96f, 0}});
          bands.push_back(Band{{0.1f, 0.9f, 0.0f}, {0.8f, 0, 1.0f}, {0, -0.8f, 0}});
        } else {
          // One band per face, the direction's major component +-1 and the other two over (-0.96, 0.96) (sc across, tc down), then two
          // bands whose direction changes face along the band.
          for (uint32_t face = 0; face < 6; ++face) {
            Band b{};
            const int axis = int(face / 2);
            const float sign = face & 1u ? -1.0f : 1.0f;
            // (x, y, z) from (sc, tc) by the inverse of the table.
            float sc_d[3] = {}, tc_d[3] = {};
            b.base[axis] = sign;
            switch (face) {
              case 0: sc_d[2] = -1, tc_d[1] = -1; break;
              case 1: sc_d[2] = 1, tc_d[1] = -1; break;
              case 2: sc_d[0] = 1, tc_d[2] = 1; break;
              case 3: sc_d[0] = 1, tc_d[2] = -1; break;
              case 4: sc_d[0] = 1, tc_d[1] = -1; break;
              default: sc_d[0] = -1, tc_d[1] = -1; break;
            }
            for (int k = 0; k < 3; ++k) {
              b.base[k] += -0.96f * sc_d[k] - 0.96f * tc_d[k];
              b.dx[k] = 1.92f * sc_d[k];
              b.dy[k] = 1.92f * tc_d[k];
            }
            bands.push_back(b);
          }
          bands.push_back(Band{{-1.0f, 0.3f, 0.5f}, {2.0f, 0, 0}, {0, 0.2f, 0}});     // -X, then +Z, then +X
          bands.push_back(Band{{0.4f, -1.0f, -0.6f}, {0, 2.0f, 0}, {0.2f, 0, 0}});    // -Y, then -Z, then +Y
        }
        const std::vector<Vertex> v = band_quads(bands, kRows);
        g::IBuffer* vb = r.vertices(v);
        g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
        CHECK(cb != nullptr);
        if (!cb) return;
        g::SamplerDesc s;
        s.filter = linear ? g::Filter::Linear : g::Filter::Nearest;
        s.address_u = s.address_v = g::AddressMode::ClampToEdge;
        cb->bind_pipeline(p);
        cb->bind_vertex_buffer(vb);
        cb->bind_texture(0, tex, s);
        cb->draw(uint32_t(v.size()));
        CHECK(r.submit(cb));
        const std::vector<uint32_t> px = r.pixels(c);
        uint32_t bad = 0, compared = 0;
        for (uint32_t y = 0; y < kH; ++y)
          for (uint32_t x = 0; x < kW; ++x) {
            const Band& b = bands[y / kRows];
            const float u = band_coordinate(b, 0, x, y, kRows), vv = band_coordinate(b, 1, x, y, kRows), w = band_coordinate(b, 2, x, y, kRows);
            float want[4] = {0, 0, 0, 1};
            bool known = true;
            if (kind == g::TextureKind::Texture2DArray) {
              known = !near_edge(w, 1, 0.5f);
              int32_t layer = int32_t(floorf(w + 0.5f));
              layer = layer < 0 ? 0 : (layer >= int32_t(layers) ? int32_t(layers) - 1 : layer);
              known = sample_plane(Plane2d{&planes[size_t(layer)], tw, th}, u, vv, linear, want) && known;
            } else if (kind == g::TextureKind::Texture3D) {
              const float dz = w * float(layers);
              auto clamp_slice = [&](int32_t z) { return size_t(z < 0 ? 0 : (z >= int32_t(layers) ? int32_t(layers) - 1 : z)); };
              if (!linear) {
                known = !near_edge(dz, 1) && sample_plane(Plane2d{&planes[clamp_slice(int32_t(floorf(dz)))], tw, th}, u, vv, false, want);
              } else {
                const float fz = dz - 0.5f;
                const int32_t z0 = int32_t(floorf(fz));
                const float az = fz - floorf(fz);
                float a[4], bb[4];
                known = sample_plane(Plane2d{&planes[clamp_slice(z0)], tw, th}, u, vv, true, a) &&
                        sample_plane(Plane2d{&planes[clamp_slice(z0 + 1)], tw, th}, u, vv, true, bb);
                for (int ch = 0; ch < 4; ++ch) want[ch] = a[ch] * (1 - az) + bb[ch] * az;
              }
            } else {
              uint32_t face = 0;
              float fs = 0, ft = 0;
              bool tie = false;
              known = reference_cube_face(u, vv, w, &face, &fs, &ft, &tie) && !tie;
              known = known && sample_plane(Plane2d{&planes[face], tw, th}, fs, ft, linear, want);
            }
            if (!known) continue;
            ++compared;
            const uint32_t expect = argb(want[0], want[1], want[2], want[3]);
            const uint32_t got = px[size_t(y) * kW + x];
            if (!close(got, expect, linear ? 2 : 0) && bad++ < 4)
              printf("  %s %s %s: (%u, %u) %08x want %08x (u %.3f v %.3f w %.3f)\n", target, linear ? "linear" : "nearest",
                     f == g::Format::R8G8B8A8Unorm ? "rgba" : "bgra", x, y, got, expect, u, vv, w);
          }
        CHECK(bad == 0);
        CHECK(compared > kW * kH * 3 / 4);
      }
}

// A depth image drawn into, then sampled (DeviceLimits::sampled_depth): the depth resolve of 11.7 runs before the first draw that samples
// it (the model writes the buffer's memory only at a resolve) and not again while nothing drew into it; red is the depth.
void test_sampled_depth() {
  printf("sampled depth\n");
  Rig r;
  CHECK(r.device.info().limits.sampled_depth);
  g::IImage* c = r.color();
  g::ImageDesc zd;
  zd.extent = {kW, kH};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment | g::kImageSampled;
  zd.stencil = true;
  g::IImage* z = r.device.create_image(zd);
  if (z) r.images.push_back(z);
  g::GraphicsPipelineDesc d = r.desc();
  d.depth_test = true;
  d.depth_write = true;
  d.depth_compare = g::CompareOp::Less;
  g::IPipeline* writer = r.pipeline(d);
  g::GraphicsPipelineDesc t = r.desc(kVertex, kFragmentTexture);
  t.texture_count = 1;
  g::IPipeline* reader = r.pipeline(t);
  const float col[4] = {1, 1, 1, 1};
  std::vector<Vertex> v = band(-1, 0, 0.25f, col);   // the left half at depth 0.25 over the cleared 0.5
  const std::vector<Vertex> quad = {{{-1, -1, 0.5f, 1}, {0, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{-1, 1, 0.5f, 1}, {0, 1, 0, 1}},
                                    {{1, -1, 0.5f, 1}, {1, 0, 0, 1}},  {{1, 1, 0.5f, 1}, {1, 1, 0, 1}},  {{-1, 1, 0.5f, 1}, {0, 1, 0, 1}}};
  for (const Vertex& x : quad) v.push_back(x);
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && z && writer && reader && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  g::SamplerDesc nearest;
  nearest.address_u = nearest.address_v = g::AddressMode::ClampToEdge;
  for (int round = 0; round < 2; ++round) {
    cb->begin();
    g::RenderPassBegin depth_pass;
    depth_pass.depth = z;
    depth_pass.clear_depth_value = round == 0 ? 0.5f : 0.75f;
    cb->begin_render_pass(depth_pass);
    cb->bind_pipeline(writer);
    cb->bind_vertex_buffer(vb);
    cb->draw(6);
    cb->end_render_pass();
    g::RenderPassBegin color_pass;
    color_pass.color = c;
    cb->begin_render_pass(color_pass);
    cb->bind_pipeline(reader);
    cb->bind_texture(0, z, nearest);
    cb->draw(6, 6);
    cb->draw(6, 6);   // (no second resolve)
    cb->end_render_pass();
    const uint32_t resolves = r.engine.model.stats.depth_resolves;
    CHECK(r.device.submit(cb));
    CHECK(r.engine.model.stats.depth_resolves == resolves + 1);
    const float right = round == 0 ? 0.5f : 0.75f;
    const std::vector<uint32_t> px = r.pixels(c);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) {
        const uint32_t want = argb(x < kW / 2 ? 0.25f : right, 0, 0, 1);
        if (!close(px[size_t(y) * kW + x], want) && bad++ < 3) printf("  sampled depth: (%u, %u) %08x want %08x\n", x, y, px[size_t(y) * kW + x], want);
      }
    CHECK(bad == 0);
  }
  // The stencil plane cannot be sampled (W-tiled, 11.11); a depth image without kImageSampled cannot be bound.
  g::SamplerDesc stencil = nearest;
  stencil.stencil = true;
  g::IImage* plain = r.depth();
  for (int k = 0; k < 2; ++k) {
    cb->begin();
    g::RenderPassBegin color_pass;
    color_pass.color = c;
    cb->begin_render_pass(color_pass);
    cb->bind_pipeline(reader);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, k == 0 ? z : plain, k == 0 ? stencil : nearest);
    cb->draw(6, 6);
    cb->end_render_pass();
    CHECK(!r.device.submit(cb) && r.device.failure() == (k == 0 ? GdFailure::Unsupported : GdFailure::TextureRefused));
  }
  // Mip levels and other uses are refused for a sampled depth image.
  zd.mip_levels = 2;
  CHECK(r.device.create_image(zd) == nullptr);
  zd.mip_levels = 1;
  zd.usage |= g::kImageColorAttachment;
  CHECK(r.device.create_image(zd) == nullptr);
}

// copy_image through the 3D pipeline (11.11): rectangles between levels of two images, texel for texel, everything else left alone;
// what a pass drew into the source before the copy is copied.
void test_copy_image() {
  printf("copy image\n");
  for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    Rig r(f == g::Format::R8G8B8A8Unorm);   // (one of the two with the swizzle of 9.6)
    g::ImageDesc sd;
    sd.extent = {kW, kH};
    sd.format = f;
    sd.usage = g::kImageSampled;
    sd.mip_levels = 3;
    g::IImage* src = r.device.create_image(sd);
    g::ImageDesc dd = sd;
    dd.extent = {40, 20};
    dd.mip_levels = 2;
    g::IImage* dst = r.device.create_image(dd);
    g::IImage* target = r.color(f);   // a pass target, copied from after the pass cleared it
    CHECK(src && dst && target);
    if (!src || !dst || !target) return;
    r.images.push_back(src);
    r.images.push_back(dst);
    CHECK(dst->copies_from(*src) && !dst->copies_from(*dst) && dst->copies_from(*target));
    // Every texel its own value: level in the top byte's low bits, x and y in the others.
    auto value = [](uint32_t level, uint32_t x, uint32_t y, uint32_t seed) { return 0x80000000u | (level + seed) << 24 | (x * 7u & 0xFFu) << 16 | (y * 13u & 0xFFu) << 8 | ((x ^ y) & 0xFFu); };
    std::vector<std::vector<uint32_t>> want_dst(2);
    for (uint32_t level = 0; level < 3; ++level) {
      const uint32_t w = g::mip_extent(kW, level), h = g::mip_extent(kH, level);
      std::vector<uint32_t> px(size_t(w) * h);
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) px[size_t(y) * w + x] = value(level, x, y, 0);
      CHECK(src->write_mip_pixels(level, ArrayView<const uint32_t>(px.data(), px.size())));
    }
    for (uint32_t level = 0; level < 2; ++level) {
      const uint32_t w = g::mip_extent(40, level), h = g::mip_extent(20, level);
      want_dst[level].resize(size_t(w) * h);
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) want_dst[level][size_t(y) * w + x] = value(level, x, y, 0x10);
      CHECK(dst->write_mip_pixels(level, ArrayView<const uint32_t>(want_dst[level].data(), want_dst[level].size())));
    }
    struct Copy {
      uint32_t level, x, y;
      g::IImage* source;
      uint32_t source_level;
      g::Rect2D region;
    };
    const Copy copies[] = {
        {0, 5, 4, src, 1, {3, 2, 20, 9}},     // source level 1 (32 x 16) into level 0
        {1, 8, 0, src, 0, {10, 7, 12, 10}},   // source level 0 into level 1 (20 x 10), to its right edge
        {0, 30, 15, src, 2, {0, 0, 9, 5}},    // all of source level 2 (16 x 8 cut to 9 x 5) at the corner
        {0, 0, 0, target, 0, {60, 28, 4, 4}}, // the pass target's cleared corner
    };
    g::ICommandBuffer* cb = r.device.create_command_buffer();
    r.commands.push_back(cb);
    cb->begin();
    g::RenderPassBegin pass;
    pass.color = target;
    pass.clear_color_value = {1.0f, 0.5f, 0.25f, 1.0f};
    cb->begin_render_pass(pass);
    cb->end_render_pass();
    const uint32_t cleared = argb(1.0f, 0.5f, 0.25f, 1.0f);
    for (const Copy& k : copies) cb->copy_image(dst, k.level, 0, k.x, k.y, k.source, k.source_level, 0, k.region);
    CHECK(r.device.submit(cb));
    for (const Copy& k : copies) {
      const uint32_t w = g::mip_extent(40, k.level);
      for (uint32_t y = 0; y < k.region.height; ++y)
        for (uint32_t x = 0; x < k.region.width; ++x) {
          const uint32_t from = k.source == src ? value(k.source_level, uint32_t(k.region.x) + x, uint32_t(k.region.y) + y, 0) : cleared;
          want_dst[k.level][size_t(k.y + y) * w + k.x + x] = from;
        }
    }
    for (uint32_t level = 0; level < 2; ++level) {
      const uint32_t w = g::mip_extent(40, level), h = g::mip_extent(20, level);
      std::vector<uint32_t> got(size_t(w) * h);
      CHECK(dst->read_mip_pixels(level, ArrayView<uint32_t>(got.data(), got.size())));
      uint32_t bad = 0;
      for (size_t i = 0; i < got.size(); ++i)
        if (got[i] != want_dst[level][i] && bad++ < 3) printf("  copy: level %u (%zu, %zu) %08x want %08x\n", level, i % w, i / w, got[i], want_dst[level][i]);
      CHECK(bad == 0);
    }
    // Refusals: inside a pass, the same image, another format, a region past the source or the destination level, a layer, a depth image.
    g::ImageDesc other = sd;
    other.format = f == g::Format::B8G8R8A8Unorm ? g::Format::R8G8B8A8Unorm : g::Format::B8G8R8A8Unorm;
    g::IImage* wrong = r.device.create_image(other);
    g::IImage* z = r.depth();
    CHECK(wrong && z && !dst->copies_from(*wrong) && !dst->copies_from(*z));
    if (wrong) r.images.push_back(wrong);
    struct Bad {
      g::IImage* destination;
      uint32_t level, layer, x, y;
      g::IImage* source;
      uint32_t source_level;
      g::Rect2D region;
      bool in_pass;
      GdFailure failure;
    };
    const Bad bad[] = {
        {dst, 0, 0, 0, 0, src, 0, {0, 0, 4, 4}, true, GdFailure::BadPass},   {dst, 0, 0, 0, 0, dst, 1, {0, 0, 4, 4}, false, GdFailure::BadDraw},
        {dst, 0, 0, 0, 0, wrong, 0, {0, 0, 4, 4}, false, GdFailure::BadDraw}, {dst, 0, 0, 0, 0, src, 1, {30, 0, 4, 4}, false, GdFailure::BadDraw},
        {dst, 1, 0, 18, 0, src, 0, {0, 0, 4, 4}, false, GdFailure::BadDraw}, {dst, 0, 1, 0, 0, src, 0, {0, 0, 4, 4}, false, GdFailure::BadDraw},
        {dst, 2, 0, 0, 0, src, 0, {0, 0, 4, 4}, false, GdFailure::BadDraw},  {dst, 0, 0, 0, 0, z, 0, {0, 0, 4, 4}, false, GdFailure::BadDraw},
        {dst, 0, 0, 0, 0, src, 0, {-1, 0, 4, 4}, false, GdFailure::BadDraw},
    };
    for (const Bad& k : bad) {
      g::ICommandBuffer* b = r.device.create_command_buffer();
      r.commands.push_back(b);
      b->begin();
      if (k.in_pass) b->begin_render_pass(pass);
      b->copy_image(k.destination, k.level, k.layer, k.x, k.y, k.source, k.source_level, 0, k.region);
      if (k.in_pass) b->end_render_pass();
      CHECK(!r.device.submit(b) && r.device.failure() == k.failure);
    }
  }
}

// An 8 x 8 pixel square at the top-left corner as two triangles (positions only).
std::vector<float> corner_square(float y0 = -1.0f) {
  const float x0 = -1.0f, x1 = -0.75f, y1 = y0 + 0.5f;
  return {x0, y0, 0.5f, 1, x1, y0, 0.5f, 1, x0, y1, 0.5f, 1, x1, y0, 0.5f, 1, x1, y1, 0.5f, 1, x0, y1, 0.5f, 1};
}

// Instancing (11.6): per-instance streams with step rates 1, 2 and 0 from a draw that does not start at instance 0, and the formats the
// fetcher converts with a forced w (B8G8R8X8 and a 3-component 16-bit integer at the very end of its buffer).
void test_instancing() {
  printf("instancing and fetched formats\n");
  Rig r;
  g::IImage* c = r.color();
  const char* vs =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
      "ADD OUT[0], IN[0], IN[1]\nU2F TEMP[0], IN[3]\nMUL TEMP[0], TEMP[0], CONST[0]\nMOV OUT[1], IN[2]\nMOV OUT[1].x, TEMP[0].xxxx\n"
      "MUL OUT[1].w, TEMP[0].wwww, IN[2].wwww\nEND\n";
  g::GraphicsPipelineDesc d = r.desc(vs, kFragment);
  d.vertex_stride = 16;
  d.attributes[0] = {0, g::VertexFormat::Float4, 0};
  d.attributes[1] = {1, g::VertexFormat::Float4, 0, true, 1, 1};      // the offset: one element per instance
  d.attributes[2] = {2, g::VertexFormat::Bgrx8Unorm, 16, true, 1, 2};  // the colour: one per two instances
  d.attributes[3] = {3, g::VertexFormat::Uint16x3, 0, true, 2, 0};     // the red value: the same for every instance
  d.attribute_count = 4;
  d.slot_strides[1] = 20;
  d.slot_strides[2] = 6;
  g::IPipeline* p = r.pipeline(d);
  const std::vector<float> square = corner_square();
  g::IBuffer* positions = r.buffer(square.data(), uint32_t(square.size() * 4), g::kBufferVertex);
  // Slot 1: element i moves the square right by 8 i pixels and has the colour bytes B = 16 i, G = 100 + 10 i, R = 200, X = 0.
  uint8_t per_instance[6 * 20] = {};
  for (uint32_t i = 0; i < 6; ++i) {
    const float dx = 0.25f * float(i);
    memcpy(per_instance + 20 * i, &dx, 4);
    per_instance[20 * i + 16] = uint8_t(16 * i);
    per_instance[20 * i + 17] = uint8_t(100 + 10 * i);
    per_instance[20 * i + 18] = 200;
    per_instance[20 * i + 19] = 0;   // (not read: w is 1)
  }
  g::IBuffer* instances = r.buffer(per_instance, sizeof(per_instance), g::kBufferVertex);
  // Slot 2: two R16G16B16_UINT elements, the buffer ending with the second (its w would be read past the end).
  const uint16_t reds[6] = {255, 255, 255, 51, 0, 0};
  g::IBuffer* red = r.buffer(reds, sizeof(reds), g::kBufferVertex);
  g::ICommandBuffer* cb = c && p && positions && instances && red ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  const float constants[8] = {1.0f / 255.0f, 0, 0, 1.0f, 0, 0, 0, 0};
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer_slot(0, positions);
  cb->bind_vertex_buffer_slot(1, instances);
  cb->bind_vertex_buffer_slot(2, red);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(6, 0, 4, 1);   // instances 1 to 4
  CHECK(r.submit(cb));
  const std::vector<uint32_t> px = r.pixels(c);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      uint32_t want = kBlue;
      const uint32_t square_index = x / 8;   // instance n (0..3) is at square 1 + n
      if (y < 8 && square_index >= 1 && square_index <= 4) {
        const uint32_t n = square_index - 1, e = 1 + n / 2;   // the colour element of instance n
        // (R, G, B) = (the u16 red / 255, G byte, B byte): R from slot 2's element 1 (51), G and B from slot 1's element e.
        want = argb(51.0f / 255.0f, float(100 + 10 * e) / 255.0f, float(16 * e) / 255.0f, 1.0f);
      }
      const uint32_t got = px[size_t(y) * kW + x];
      if (!close(got, want, 0) && bad++ < 4) printf("  instancing: (%u, %u) %08x want %08x\n", x, y, got, want);
    }
  CHECK(bad == 0);
}

// The instance ID: from STORE_IID for a draw from instance 0, from the device's ID buffer for one from a later instance; two such draws
// in one batch, and a count too large for the ID buffer refused.
void test_instance_id() {
  printf("instance ID\n");
  Rig r;
  g::IImage* c = r.color();
  const char* vs =
      "VERT\nDCL IN[0]\nDCL IN[1], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
      "U2F TEMP[0], IN[1].xxxx\nMUL TEMP[0], TEMP[0], CONST[0]\nADD OUT[0], IN[0], TEMP[0]\nMUL OUT[1], TEMP[0].xxxx, CONST[1]\nEND\n";
  g::GraphicsPipelineDesc d = r.desc(vs, kFragment);
  d.vertex_stride = 16;
  d.attributes[0] = {0, g::VertexFormat::Float4, 0};
  d.attribute_count = 1;
  g::IPipeline* p = r.pipeline(d);
  const std::vector<float> top = corner_square(), bottom = corner_square(0.0f);
  g::IBuffer* a = r.buffer(top.data(), uint32_t(top.size() * 4), g::kBufferVertex);
  g::IBuffer* b = r.buffer(bottom.data(), uint32_t(bottom.size() * 4), g::kBufferVertex);
  g::ICommandBuffer* cb = c && p && a && b ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  // The ID moves the square right by a quarter of the clip space (8 pixels) per instance; the colour is (f, f / 2, f / 4, f), f = ID / 8.
  const float constants[8] = {0.25f, 0, 0, 0, 0.5f, 0.25f, 0.125f, 0.5f};
  cb->bind_pipeline(p);
  cb->push_constants(constants, sizeof(constants));
  cb->bind_vertex_buffer(a);
  cb->draw(6, 0, 3, 2);   // IDs 2, 3, 4 at the top
  cb->bind_vertex_buffer(b);
  cb->draw(6, 0, 2, 0);   // IDs 0, 1 at the bottom
  cb->draw(6, 0, 2, 6);   // IDs 6, 7 at the bottom
  CHECK(r.submit(cb));
  CHECK(r.engine.batches == 1);
  const std::vector<uint32_t> px = r.pixels(c);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      const uint32_t id = x / 8;
      const bool drawn = (y < 8 && id >= 2 && id <= 4) || (y >= 16 && y < 24 && (id <= 1 || id >= 6));
      const float f = float(id) / 8.0f;
      const uint32_t want = drawn ? argb(f, f / 2, f / 4, f) : kBlue;
      const uint32_t got = px[size_t(y) * kW + x];
      if (!close(got, want, 1) && bad++ < 4) printf("  instance ID: (%u, %u) %08x want %08x\n", x, y, got, want);
    }
  CHECK(bad == 0);
  // 2^31 instances from instance 1: their IDs would take 16 GiB.
  g::ICommandBuffer* huge = r.begin(c, nullptr);
  CHECK(huge != nullptr);
  if (!huge) return;
  huge->bind_pipeline(p);
  huge->bind_vertex_buffer(a);
  huge->draw(6, 0, 0x80000000u, 1);
  huge->end_render_pass();
  CHECK(!r.device.submit(huge) && r.device.failure() == GdFailure::OutOfMemory);
}

// Queries (11.10) over the pipeline model's counters: occlusion with nested, overlapping and depth-failing draws; the predicate; the
// pipeline statistics; IA vertices and PS invocations; timestamps across the 36-bit wrap; the clears of a pass begun inside the
// queries not counted.
void test_queries() {
  printf("queries\n");
  Rig r;
  g::IImage* c = r.color();
  g::IImage* z = r.depth();
  g::GraphicsPipelineDesc d = r.desc();
  d.depth_test = true;
  d.depth_write = true;
  d.depth_compare = g::CompareOp::Less;
  g::IPipeline* p = r.pipeline(d);
  // Square A at the top-left (z 0.25), A again behind it (z 0.75: hidden), square B 16 pixels lower (z 0.25): 8 x 8 pixels each.
  auto square = [](float x0, float y0, float depth) {
    const float x1 = x0 + 0.25f, y1 = y0 + 0.5f;
    return std::vector<Vertex>{{{x0, y0, depth, 1}, {1, 0, 0, 1}}, {{x1, y0, depth, 1}, {1, 0, 0, 1}}, {{x0, y1, depth, 1}, {1, 0, 0, 1}},
                               {{x1, y0, depth, 1}, {1, 0, 0, 1}}, {{x1, y1, depth, 1}, {1, 0, 0, 1}}, {{x0, y1, depth, 1}, {1, 0, 0, 1}}};
  };
  g::IBuffer* a = r.vertices(square(-1, -1, 0.25f));
  g::IBuffer* hidden = r.vertices(square(-1, -1, 0.75f));
  g::IBuffer* b = r.vertices(square(-1, 0, 0.25f));
  g::ICommandBuffer* cb = c && z && p && a && hidden && b ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  r.engine.model.timestamp_ticks = (uint64_t(1) << 36) - 500;   // the second timestamp wraps
  cb->begin();
  cb->begin_query(6, g::QueryKind::Timestamp);
  cb->end_query(6);
  cb->begin_query(0, g::QueryKind::Occlusion);
  cb->begin_query(1, g::QueryKind::PipelineStatistics);
  cb->begin_query(9, g::QueryKind::IaVertices);
  cb->begin_query(10, g::QueryKind::PsInvocations);
  g::RenderPassBegin pass;
  pass.color = c;
  pass.depth = z;
  pass.clear_color = true;
  pass.clear_depth = true;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  pass.clear_depth_value = 0.5f;
  cb->begin_render_pass(pass);   // (its clears inside the open queries)
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(a);
  cb->draw(6);
  cb->begin_query(2, g::QueryKind::OcclusionPredicate);
  cb->begin_query(3, g::QueryKind::Occlusion);
  cb->bind_vertex_buffer(hidden);
  cb->draw(6);
  cb->end_query(3);
  cb->end_query(2);
  cb->begin_occlusion_query(4);
  cb->bind_vertex_buffer(b);
  cb->draw(6);
  cb->end_occlusion_query();   // (the most recent open query: 4)
  cb->end_render_pass();
  cb->end_query(10);
  cb->end_query(9);
  cb->end_query(1);
  cb->end_query(0);
  cb->begin_query(7, g::QueryKind::Timestamp);
  cb->end_query(7);
  cb->begin_query(8, g::QueryKind::TimestampFrequency);
  cb->end_query(8);
  cb->begin_query(11, g::QueryKind::TimestampDisjoint);
  cb->end_query(11);
  const bool ok = r.device.submit(cb);
  if (!ok) printf("  submit failed: %s (line %u)\n", gd_failure_name(r.device.failure()), r.device.last_submit_failure());
  CHECK(ok);
  if (!ok) return;
  uint64_t v = 0;
  CHECK(cb->occlusion_result(0, &v) && v == 128);
  if (v != 128) printf("  occlusion: %llu\n", (unsigned long long)v);
  CHECK(cb->query_value(2, 0, &v) && v == 0);
  CHECK(cb->occlusion_result(3, &v) && v == 0);
  CHECK(cb->occlusion_result(4, &v) && v == 64);
  const uint64_t want[g::kPipelineStatisticCount] = {18, 6, 18, 0, 0, 6, 6, 128, 0, 0, 0};
  for (uint32_t i = 0; i < g::kPipelineStatisticCount; ++i) {
    CHECK(cb->query_value(1, i, &v) && v == want[i]);
    if (v != want[i]) printf("  statistic %u: %llu, want %llu\n", i, (unsigned long long)v, (unsigned long long)want[i]);
  }
  CHECK(!cb->query_value(1, g::kPipelineStatisticCount, &v));
  CHECK(cb->query_value(9, 0, &v) && v == 18);
  CHECK(cb->query_value(10, 0, &v) && v == 128);
  uint64_t t6 = 0, t7 = 0;
  CHECK(cb->query_value(6, 0, &t6) && cb->query_value(7, 0, &t7) && t7 > t6 && t7 - t6 == 1000u * 80u);
  CHECK(cb->query_value(8, 0, &v) && v == 1000000000u);
  CHECK(cb->query_value(11, 0, &v) && v == 0);
  CHECK(!cb->occlusion_result(5, &v));   // (never begun)
  // The image is as without the queries.
  const std::vector<uint32_t> px = r.pixels(c);
  CHECK(px[0] == 0xFFFF0000u && px[size_t(16) * kW] == 0xFFFF0000u && px[size_t(8) * kW] == kBlue);
  // A later submit: the timestamps keep going up.
  g::ICommandBuffer* again = r.device.create_command_buffer();
  CHECK(again != nullptr);
  if (!again) return;
  r.commands.push_back(again);
  again->begin();
  again->begin_query(0, g::QueryKind::Timestamp);
  again->end_query(0);
  CHECK(r.device.submit(again) && again->query_value(0, 0, &v) && v == t7 + 1000u * 80u);
}

// More cleared passes inside one query than a batch has exclusion records: the records are read between batches.
void test_query_exclusions() {
  printf("query exclusions\n");
  Rig r;
  g::IImage* c = r.color();
  g::IPipeline* p = r.pipeline(r.desc());
  const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{-0.75f, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{-1, -0.5f, 0.5f, 1}, {0, 1, 0, 1}},
                                 {{-0.75f, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{-0.75f, -0.5f, 0.5f, 1}, {0, 1, 0, 1}}, {{-1, -0.5f, 0.5f, 1}, {0, 1, 0, 1}}};
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = c && p && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  cb->begin_query(0, g::QueryKind::Occlusion);
  cb->begin_query(1, g::QueryKind::PsInvocations);
  for (int n = 0; n < 70; ++n) {
    g::RenderPassBegin pass;
    pass.color = c;
    pass.clear_color = true;
    pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
    cb->begin_render_pass(pass);
    if (n == 69 || n == 10) {
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->draw(6);
    }
    cb->end_render_pass();
  }
  cb->end_query(1);
  cb->end_query(0);
  CHECK(r.device.submit(cb));
  CHECK(r.engine.batches >= 2);
  uint64_t value = 0;
  CHECK(cb->occlusion_result(0, &value) && value == 128);
  if (value != 128) printf("  occlusion: %llu\n", (unsigned long long)value);
  CHECK(cb->query_value(1, 0, &value) && value == 128);
}

// Several colour targets (11.4: render target t at binding table entry t, BLEND_STATE entry t): three targets of both byte orders, one
// colour each from the fragment shader, independent blend states (a write mask on target 1, additive blending on target 2), the clear
// of every target, and a pass with fewer images than the pipeline writes refused.
void test_multiple_targets() {
  printf("multiple colour targets\n");
  Rig r;
  g::IImage* t0 = r.color();
  g::IImage* t1 = r.image(g::Format::R8G8B8A8Unorm, g::kImageColorAttachment);
  g::IImage* t2 = r.color();
  const char* fs =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL CONST[0..1]\n"
      "MOV OUT[0], IN[0]\nMOV OUT[1], CONST[0]\nMOV OUT[2], CONST[1]\nEND\n";
  g::GraphicsPipelineDesc d = r.desc(kVertex, fs);
  d.color_target_count = 3;
  d.independent_blend = true;
  d.target_blend[0].custom = true;
  d.target_blend[0].write_mask = 0x9;   // red and alpha
  d.target_blend[1].custom = true;
  d.target_blend[1].enable = true;
  d.target_blend[1].src_color = d.target_blend[1].src_alpha = g::BlendFactor::One;
  d.target_blend[1].dst_color = d.target_blend[1].dst_alpha = g::BlendFactor::One;
  g::IPipeline* p = r.pipeline(d);
  const float col[4] = {0.2f, 0.4f, 0.6f, 1.0f};
  std::vector<Vertex> v;
  const float corners[6][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, -1}, {1, 1}, {-1, 1}};
  for (const auto& k : corners) v.push_back({{k[0], k[1], 0.5f, 1}, {col[0], col[1], col[2], col[3]}});
  g::IBuffer* vb = r.vertices(v);
  g::ICommandBuffer* cb = t0 && t1 && t2 && p && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = t0;
  pass.extra_colors[0] = t1;
  pass.extra_colors[1] = t2;
  pass.color_target_count = 3;
  pass.clear_color = true;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  cb->begin_render_pass(pass);
  const float constants[8] = {0.8f, 0.1f, 0.3f, 0.5f, 0.25f, 0.25f, 0.25f, 0.25f};
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(6);
  cb->end_render_pass();
  CHECK(r.device.submit(cb));
  const uint32_t want[3] = {argb(0.2f, 0.4f, 0.6f, 1.0f), argb(0.8f, 0.0f, 1.0f, 0.5f), argb(0.25f, 0.25f, 1.0f, 1.0f)};
  g::IImage* targets[3] = {t0, t1, t2};
  for (int t = 0; t < 3; ++t) {
    const std::vector<uint32_t> px = r.pixels(targets[t]);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < px.size(); ++i)
      if (!close(px[i], want[t], 1) && bad++ < 2) printf("  target %d: pixel %u is %08x, want %08x\n", t, i, px[i], want[t]);
    CHECK(bad == 0);
  }
  // Two images for a pipeline that writes three.
  g::ICommandBuffer* few = r.device.create_command_buffer();
  CHECK(few != nullptr);
  if (!few) return;
  r.commands.push_back(few);
  few->begin();
  pass.color_target_count = 2;
  pass.extra_colors[1] = nullptr;
  few->begin_render_pass(pass);
  few->bind_pipeline(p);
  few->bind_vertex_buffer(vb);
  few->draw(6);
  few->end_render_pass();
  CHECK(!r.device.submit(few) && r.device.failure() == GdFailure::BadPass);
  // An image past color_target_count is refused too.
  pass.extra_colors[1] = t2;
  few->begin();
  few->begin_render_pass(pass);
  few->end_render_pass();
  CHECK(!r.device.submit(few) && r.device.failure() == GdFailure::BadPass);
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

// --- 4x multisampling (kFeatureMultisample) -----------------------------------------------------------------------------------------

// The standard 4x positions (IGraphicsDevice's kStandardSamples4 in 1/16 from the pixel's upper-left corner).
constexpr float kSampleX[4] = {6 / 16.0f, 14 / 16.0f, 2 / 16.0f, 10 / 16.0f};
constexpr float kSampleY[4] = {2 / 16.0f, 6 / 16.0f, 10 / 16.0f, 14 / 16.0f};

g::IImage* ms_image(Rig& r, g::Format f, uint32_t usage, uint32_t w = kW, uint32_t h = kH, bool stencil = false, uint32_t samples = 4) {
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  d.samples = samples;
  d.stencil = stencil;
  g::IImage* i = r.device.create_image(d);
  if (i) r.images.push_back(i);
  return i;
}

// A triangle with its corners away from every pixel centre and sample position (window coordinates), in one colour at depth z.
std::vector<Vertex> ms_triangle(float z, const float (&col)[4]) {
  const auto nx = [](float x) { return x / (kW / 2.0f) - 1.0f; };
  const auto ny = [](float y) { return y / (kH / 2.0f) - 1.0f; };
  std::vector<Vertex> v = {{{nx(2.3f), ny(1.1f), z, 1}, {}}, {{nx(61.7f), ny(5.3f), z, 1}, {}}, {{nx(9.4f), ny(30.2f), z, 1}, {}}};
  for (Vertex& x : v) memcpy(x.color, col, sizeof(col));
  return v;
}
// How many of a pixel's samples (bit s: sample s) the triangle covers; -1 if a sample is too close to an edge to say.
int ms_reference(const std::vector<Vertex>& tri, uint32_t px, uint32_t py, uint32_t* mask, bool centre_only = false) {
  float x[3], y[3];
  for (int k = 0; k < 3; ++k) window(tri[k], kFull, &x[k], &y[k]);
  *mask = 0;
  float l[3];
  if (centre_only) {
    const int c = Reference::coverage(x, y, float(px) + 0.5f, float(py) + 0.5f, l);
    if (c == 2) return -1;
    *mask = c ? 0xFu : 0u;
    return c ? 4 : 0;
  }
  int n = 0;
  for (uint32_t s = 0; s < 4; ++s) {
    const int c = Reference::coverage(x, y, float(px) + kSampleX[s], float(py) + kSampleY[s], l);
    if (c == 2) return -1;
    if (c) {
      *mask |= 1u << s;
      ++n;
    }
  }
  return n;
}

// Draws `draws` (each with its pipeline) into a 4x colour target (cleared blue) with an optional 4x depth(-stencil) buffer, resolves it
// into a single-sampled image and returns the resolved pixels.
struct MsDraw {
  g::IPipeline* pipeline;
  g::IBuffer* vertices;
  uint32_t count;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};
std::vector<uint32_t> ms_render(Rig& r, g::IImage* target, g::IImage* depth, const std::vector<MsDraw>& draws, bool* ok, uint32_t w = kW, uint32_t h = kH) {
  *ok = false;
  g::IImage* resolved = r.image(g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, w, h);
  g::ICommandBuffer* cb = target && resolved ? r.begin(target, depth, true, 0.5f) : nullptr;
  if (!cb) return {};
  for (const MsDraw& d : draws) {
    if (!d.pipeline || !d.vertices) return {};
    cb->bind_pipeline(d.pipeline);
    cb->bind_vertex_buffer(d.vertices);
    cb->set_primitive_topology(d.topology);
    cb->draw(d.count);
  }
  cb->end_render_pass();
  cb->resolve_image(resolved, target);
  *ok = r.device.submit(cb);
  if (!*ok) printf("  submit failed: %s\n", r.device.last_message());
  return *ok ? r.pixels(resolved, w, h) : std::vector<uint32_t>{};
}

// The resolved colour of a pixel with n of 4 samples `top` over the others `under` (the average of the unorm values, rounded).
uint32_t ms_mix(uint32_t n, const float (&top)[4], const float (&under)[4]) {
  float c[4];
  for (int k = 0; k < 4; ++k) c[k] = (top[k] * float(n) + under[k] * float(4 - n)) / 4.0f;
  return argb(c[0], c[1], c[2], c[3]);
}
const float kClearBlue[4] = {0, 0, 1, 1};

void test_multisample_images() {
  printf("multisample images\n");
  Rig r;
  const g::DeviceInfo info = r.device.info();
  CHECK((info.features & g::kFeatureMultisample) != 0 && info.sample_counts == ((1u << 1) | (1u << 4)));
  CHECK((info.features & (g::kFeatureDepthResolve | g::kFeatureResolveModes)) == (g::kFeatureDepthResolve | g::kFeatureResolveModes));
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* rgba = ms_image(r, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment);
  g::IImage* z = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment, kW, kH, true);
  CHECK(c && rgba && z && r.device.stencil_address(z) != 0);
  // Refused: 2 and 8 samples, sampled, presented, several levels, a depth image that is also sampled, cubes.
  CHECK(!ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, kW, kH, false, 2));
  CHECK(!ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, kW, kH, false, 8));
  CHECK(!ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled));
  CHECK(!ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent));
  CHECK(!ms_image(r, g::Format::D32Float, g::kImageDepthAttachment | g::kImageSampled));
  g::ImageDesc d;
  d.extent = {kW, kH};
  d.format = g::Format::B8G8R8A8Unorm;
  d.usage = g::kImageColorAttachment;
  d.samples = 4;
  d.mip_levels = 2;
  CHECK(r.device.create_image(d) == nullptr);
  d.mip_levels = 1;
  d.centre_samples = true;
  CHECK(r.device.create_image(d) == nullptr);
  // Their pixels are resolved, never read or written.
  if (c) {
    std::vector<uint32_t> px(size_t(kW) * kH, 0);
    CHECK(!c->read_pixels(ArrayView<uint32_t>(px.data(), px.size())) && !c->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  }
  // A pass's attachments have one sample count: a 4x target with a single-sampled depth buffer is refused.
  g::IImage* single_depth = r.depth();
  g::ICommandBuffer* cb = c && single_depth ? r.begin(c, single_depth) : nullptr;
  CHECK(cb && !r.submit(cb));
  // A resolve inside a pass, between images of different sizes or formats, of a single-sampled source, or of another mode is refused.
  g::IImage* out = r.image(g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* small = r.image(g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, kW / 2, kH);
  g::IImage* out_rgba = r.image(g::Format::R8G8B8A8Unorm, g::kImageColorAttachment);
  const auto resolve_fails = [&](g::IImage* dst, g::IImage* src, g::ResolveMode mode, bool in_pass) {
    g::ICommandBuffer* b = r.device.create_command_buffer();
    r.commands.push_back(b);
    b->begin();
    if (in_pass) {
      g::RenderPassBegin p;
      p.color = c;
      b->begin_render_pass(p);
    }
    b->resolve_image(dst, src, mode);
    if (in_pass) b->end_render_pass();
    return !r.device.submit(b);
  };
  CHECK(out && small && out_rgba);
  if (c && out && small && out_rgba && z) {
    CHECK(resolve_fails(out, c, g::ResolveMode::Average, true));
    CHECK(resolve_fails(small, c, g::ResolveMode::Average, false));
    CHECK(resolve_fails(out_rgba, c, g::ResolveMode::Average, false));
    CHECK(resolve_fails(out, out_rgba, g::ResolveMode::Average, false));
    CHECK(!resolve_fails(out, c, g::ResolveMode::Max, false));       // (kFeatureResolveModes)
    CHECK(!resolve_fails(out, c, g::ResolveMode::Sample0, false));
    CHECK(resolve_fails(out, small, g::ResolveMode::Average, false));
    CHECK(!resolve_fails(single_depth, z, g::ResolveMode::Average, false));   // (kFeatureDepthResolve)
    CHECK(resolve_fails(c, c, g::ResolveMode::Average, false));
    CHECK(resolve_fails(out, z, g::ResolveMode::Sample0, false));    // a depth source into a colour image, and the reverse
    CHECK(resolve_fails(single_depth, c, g::ResolveMode::Sample0, false));
    CHECK(resolve_fails(out, c, static_cast<g::ResolveMode>(4), false));
  }
  // A pipeline with forced samples is still refused (target-independent rasterisation is not offered).
  g::GraphicsPipelineDesc fd = r.desc();
  fd.forced_samples = 4;
  CHECK(r.device.create_graphics_pipeline(fd) == nullptr);
}

// The clear and the resolve: every sample of a cleared pixel gets the colour, so the average is the colour exactly.
void test_multisample_clear_resolve() {
  printf("multisample clear and resolve\n");
  for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    Rig r(f == g::Format::R8G8B8A8Unorm);
    g::IImage* c = ms_image(r, f, g::kImageColorAttachment);
    g::IImage* resolved = r.image(f, g::kImageColorAttachment);
    g::ICommandBuffer* cb = c && resolved ? r.device.create_command_buffer() : nullptr;
    CHECK(cb != nullptr);
    if (!cb) return;
    r.commands.push_back(cb);
    cb->begin();
    g::RenderPassBegin p;
    p.color = c;
    p.clear_color = true;
    p.clear_color_value = {0.25f, 0.5f, 0.75f, 0.375f};
    cb->begin_render_pass(p);
    cb->end_render_pass();
    cb->resolve_image(resolved, c);
    CHECK(r.device.submit(cb));
    uint32_t bad = 0;
    for (uint32_t q : r.pixels(resolved)) bad += !close(q, argb(0.25f, 0.5f, 0.75f, 0.375f), 0);
    CHECK(bad == 0);
    CHECK(r.engine.model.stats.sample_writes >= kW * kH * 4u);
  }
}

// Coverage at the four sample positions (multisample on), all-or-nothing by the centre (multisample off), and lines on a 4x pass.
void test_multisample_coverage() {
  printf("multisample coverage\n");
  const float red[4] = {1, 0, 0, 1};
  for (bool multisample : {true, false}) {
    Rig r;
    g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
    g::GraphicsPipelineDesc d = r.desc();
    d.multisample = multisample;
    g::IPipeline* p = r.pipeline(d);
    const std::vector<Vertex> tri = ms_triangle(0.5f, red);
    bool ok = false;
    const std::vector<uint32_t> px = ms_render(r, c, nullptr, {{p, r.vertices(tri), 3}}, &ok);
    CHECK(ok);
    if (!ok) return;
    uint32_t bad = 0, partial = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) {
        uint32_t mask = 0;
        const int n = ms_reference(tri, x, y, &mask, !multisample);
        if (n < 0) continue;
        partial += n > 0 && n < 4;
        const uint32_t want = ms_mix(uint32_t(n), red, kClearBlue), got = px[size_t(y) * kW + x];
        if (!close(got, want)) {
          if (bad < 4) printf("  multisample %d: pixel (%u, %u) is %08x, expected %08x\n", multisample, x, y, got, want);
          ++bad;
        }
      }
    CHECK(bad == 0);
    CHECK(multisample ? partial > 20 : partial == 0);
    CHECK(r.engine.model.stats.multisampled_draws >= 1);
  }
  // Lines on a 4x pass cover every sample of their pixels (OFF_PIXEL even with multisample on).
  Rig r;
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = true;
  g::IPipeline* p = r.pipeline(d);
  const float y = (10.5f) / (kH / 2.0f) - 1.0f;
  const std::vector<Vertex> line = {{{-1, y, 0.5f, 1}, {1, 0, 0, 1}}, {{1, y, 0.5f, 1}, {1, 0, 0, 1}}};
  bool ok = false;
  const std::vector<uint32_t> px = ms_render(r, c, nullptr, {{p, r.vertices(line), 2, g::PrimitiveTopology::LineList}}, &ok);
  CHECK(ok);
  if (!ok) return;
  uint32_t red_pixels = 0, mixed = 0;
  for (uint32_t q : px) {
    red_pixels += q == 0xFFFF0000u;
    mixed += q != 0xFFFF0000u && q != kBlue;
  }
  CHECK(red_pixels >= kW - 2 && mixed == 0);
}

// Depth and stencil per sample: a nearer triangle, then a farther full-target band with LESS: the band reaches only the samples the
// triangle left; the stencil written by the triangle per sample.
void test_multisample_depth_stencil() {
  printf("multisample depth and stencil\n");
  Rig r;
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* z = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment, kW, kH, true);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = true;
  d.depth_test = true;
  d.depth_write = true;
  d.depth_compare = g::CompareOp::Less;
  d.stencil.enable = true;
  d.stencil.compare = g::CompareOp::Always;
  d.stencil.pass_op = g::StencilOp::Replace;
  d.stencil.reference = 0x3C;
  g::IPipeline* near = r.pipeline(d);
  d.stencil.pass_op = g::StencilOp::Keep;
  g::IPipeline* far = r.pipeline(d);
  const std::vector<Vertex> tri = ms_triangle(0.25f, red);
  bool ok = false;
  const std::vector<uint32_t> px = ms_render(r, c, z, {{near, r.vertices(tri), 3}, {far, r.vertices(band(-1, 1, 0.4f, green)), 6}}, &ok);
  CHECK(ok && z);
  if (!ok || !z) return;
  const uint32_t za = static_cast<uint32_t>(r.device.gpu_address(z)), sa = static_cast<uint32_t>(r.device.stencil_address(z));
  uint32_t bad = 0, bad_depth = 0, bad_stencil = 0, checked = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      uint32_t mask = 0;
      const int n = ms_reference(tri, x, y, &mask);
      if (n < 0) continue;
      ++checked;
      bad += !close(px[size_t(y) * kW + x], ms_mix(uint32_t(n), red, green));
      for (uint32_t s = 0; s < 4; ++s) {
        const bool in = (mask >> s) & 1u;
        const float got = r.engine.model.depth_at(za, x, y, s);
        if (!(fabsf(got - (in ? 0.25f : 0.4f)) < 1e-6f)) {
          if (bad_depth < 4) printf("  depth (%u, %u) sample %u: %f, expected %f\n", x, y, s, double(got), in ? 0.25 : 0.4);
          ++bad_depth;
        }
        bad_stencil += r.engine.model.stencil_at(sa, x, y, s) != (in ? 0x3C : 0x00);
      }
    }
  if (bad || bad_depth || bad_stencil) printf("  %u colours, %u depths, %u stencil values wrong of %u pixels\n", bad, bad_depth, bad_stencil, checked);
  CHECK(bad == 0 && bad_depth == 0 && bad_stencil == 0 && checked > kW * kH / 2);
}

// Alpha to coverage keeps round(alpha * 4) samples (with multisample on a 4x pass); without multisample it does nothing.
void test_alpha_to_coverage() {
  printf("alpha to coverage\n");
  struct Case {
    float alpha;
    bool multisample;
    uint32_t kept;
  };
  for (const Case& k : {Case{0.5f, true, 2}, Case{0.3f, true, 1}, Case{0.9f, true, 4}, Case{0.1f, true, 0}, Case{0.5f, false, 4}}) {
    Rig r;
    g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
    g::GraphicsPipelineDesc d = r.desc();
    d.multisample = k.multisample;
    d.alpha_to_coverage = true;
    g::IPipeline* p = r.pipeline(d);
    const float col[4] = {1, 0, 0, k.alpha};
    bool ok = false;
    const std::vector<uint32_t> px = ms_render(r, c, nullptr, {{p, r.vertices(band(-1, 1, 0.5f, col)), 6}}, &ok);
    CHECK(ok);
    if (!ok) return;
    uint32_t bad = 0;
    const uint32_t want = ms_mix(k.kept, col, kClearBlue);
    for (uint32_t q : px) bad += !close(q, want);
    if (bad) printf("  alpha %.2f multisample %d: %08x, expected %08x\n", double(k.alpha), k.multisample, px[0], want);
    CHECK(bad == 0);
  }
  // On a single-sampled pass it does nothing either.
  Rig r;
  g::IImage* c = r.color();
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = true;
  d.alpha_to_coverage = true;
  g::IPipeline* p = r.pipeline(d);
  const float col[4] = {1, 0, 0, 0.25f};
  g::IBuffer* vb = r.vertices(band(-1, 1, 0.5f, col));
  g::ICommandBuffer* cb = c && p && vb ? r.begin(c, nullptr) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  CHECK(r.submit(cb));
  uint32_t bad = 0;
  for (uint32_t q : r.pixels(c)) bad += !close(q, argb(1, 0, 0, 0.25f));
  CHECK(bad == 0 && r.engine.model.stats.multisampled_draws == 0);
}

// The occlusion query counts samples on a 4x pass.
void test_multisample_query() {
  printf("multisample query\n");
  Rig r;
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* z = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = true;
  d.depth_test = true;
  d.depth_compare = g::CompareOp::Less;
  g::IPipeline* p = r.pipeline(d);
  const float red[4] = {1, 0, 0, 1};
  // A band of 16 whole pixel columns (x from 16 to 32): 16 * 32 pixels, 4 samples each.
  g::IBuffer* vb = r.vertices(band(-0.5f, 0.0f, 0.25f, red));
  g::ICommandBuffer* cb = c && z && p && vb ? r.begin(c, z) : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->begin_occlusion_query(0);
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  cb->end_occlusion_query();
  CHECK(r.submit(cb));
  uint64_t value = 0;
  CHECK(cb->occlusion_result(0, &value) && value == 16u * kH * 4u);
  if (value != 16u * kH * 4u) printf("  %llu samples counted\n", static_cast<unsigned long long>(value));
}

// A resolve wider than the largest surface view: 4096 pixels are 8192 view columns, so 6000 pixels take two pieces.
void test_multisample_wide_resolve() {
  printf("multisample wide resolve\n");
  constexpr uint32_t w = 6000, h = 8;
  Rig r;
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, w, h);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = true;
  g::IPipeline* p = r.pipeline(d);
  const float green[4] = {0, 1, 0, 1};
  // A band from x 3000 to 4500 (NDC 0 to 0.5): across the pieces' boundary at pixel 4096.
  bool ok = false;
  std::vector<uint32_t> px;
  {
    g::IImage* resolved = r.image(g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, w, h);
    g::IBuffer* vb = r.vertices(band(0.0f, 0.5f, 0.5f, green));
    g::ICommandBuffer* cb = c && resolved && p && vb ? r.device.create_command_buffer() : nullptr;
    CHECK(cb != nullptr);
    if (!cb) return;
    r.commands.push_back(cb);
    cb->begin();
    g::RenderPassBegin rp;
    rp.color = c;
    rp.clear_color = true;
    rp.clear_color_value = {0, 0, 1, 1};
    cb->begin_render_pass(rp);
    cb->set_viewport({0, 0, float(w), float(h), 0, 1});
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(6);
    cb->end_render_pass();
    cb->resolve_image(resolved, c);
    ok = r.device.submit(cb);
    if (!ok) printf("  submit failed: %s\n", r.device.last_message());
    if (ok) px = r.pixels(resolved, w, h);
  }
  CHECK(ok);
  if (!ok) return;
  uint32_t bad = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) bad += px[size_t(y) * w + x] != (x >= 3000 && x < 4500 ? 0xFF00FF00u : kBlue);
  if (bad) printf("  %u pixels wrong (%08x at 4095, %08x at 4096, %08x at 5999)\n", bad, px[4095], px[4096], px[5999]);
  CHECK(bad == 0);
}

// ---------------------------------------------------------------- copy_samples (kFeature2SampleCopies)

// The memory word of sample `s` of pixel (x, y) of a colour image of `samples` samples (4: 11.11's interleave), read from GPU memory as
// the device lays the image out (X-tiled, the swizzle of 9.6 when the rig has it on).
uint32_t color_sample(Rig& r, g::IImage* image, g::Format f, uint32_t w, uint32_t h, uint32_t samples, uint32_t x, uint32_t y, uint32_t s) {
  SurfaceDesc d;
  d.dim = SurfaceDim::D2;
  d.usage = SurfaceUsage::Color;
  d.format = f == g::Format::R8G8B8A8Unorm ? format::kR8g8b8a8Unorm : format::kB8g8r8a8Unorm;
  d.tiling = TileMode::X;
  d.width = w;
  d.height = h;
  d.samples = samples;
  SurfaceLayout l;
  uint32_t px = x, py = y, v = 0xDEADBEEFu;
  if (compute_layout(d, &l) != LayoutError::Ok || (samples == 4 && !interleaved_sample(x, y, s, &px, &py))) return v;
  const Optional<uint64_t> at = cpu_offset(TileMode::X, l.row_pitch, px * 4u, py, r.engine.model.swizzle);
  if (!at.has_value() || !r.engine.read(r.device.gpu_address(image) + at.value(), &v, 4)) return 0xDEADBEEFu;
  return v;
}
// A colour's memory word in either byte order.
uint32_t color_word(g::Format f, float red, float green, float blue, float alpha) {
  return f == g::Format::R8G8B8A8Unorm ? uint32_t(unorm8(alpha)) << 24 | uint32_t(unorm8(blue)) << 16 | uint32_t(unorm8(green)) << 8 | unorm8(red)
                                       : argb(red, green, blue, alpha);
}

struct SampleRegion {
  g::Rect2D region;
  uint32_t x, y;
  bool inside(uint32_t px, uint32_t py) const {
    return px >= x && py >= y && px < x + region.width && py < y + region.height;
  }
};

// Colour: a triangle of three colours drawn into a 4x (or 1x) image over blue, a second image cleared to another colour, then
// copy_samples of a region to an offset of the other parity; every sample of the destination compared with the source's sample of the
// shifted pixel (inside the region) or the clear colour (outside).
void sample_copy_color(g::Format f, uint32_t samples, bool swizzle, uint32_t w, uint32_t h, const SampleRegion& k) {
  Rig r(swizzle);
  g::IImage* src = ms_image(r, f, g::kImageColorAttachment, w, h, false, samples);
  g::IImage* dst = ms_image(r, f, g::kImageColorAttachment, w, h, false, samples);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = samples == 4;
  g::IPipeline* p = r.pipeline(d);
  const float red[4] = {1, 0, 0, 1};
  std::vector<Vertex> tri = ms_triangle(0.5f, red);
  const float tints[3][4] = {{1, 0.2f, 0, 1}, {0, 1, 0.4f, 0.5f}, {0.3f, 0, 1, 0.75f}};
  for (int v = 0; v < 3; ++v) memcpy(tri[size_t(v)].color, tints[v], sizeof(tints[v]));
  g::IBuffer* vb = r.vertices(tri);
  g::ICommandBuffer* cb = src && dst && p && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  g::RenderPassBegin a;
  a.color = src;
  a.clear_color = true;
  a.clear_color_value = {0, 0, 1, 1};
  cb->begin_render_pass(a);
  cb->set_viewport({0, 0, float(w), float(h), 0, 1});
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  g::RenderPassBegin b;
  b.color = dst;
  b.clear_color = true;
  b.clear_color_value = {0.25f, 0.5f, 0.75f, 0.375f};
  cb->begin_render_pass(b);
  cb->end_render_pass();
  cb->copy_samples(dst, src, k.region, k.x, k.y);
  const bool ok = r.device.submit(cb);
  if (!ok)
    printf("  submit failed: %s (%s at line %u, status %d)\n", r.device.last_message(), gd_failure_name(r.device.failure()),
           r.device.last_submit_failure(), int(r.device.last_status()));
  CHECK(ok);
  if (!ok) return;
  const uint32_t cleared = color_word(f, 0.25f, 0.5f, 0.75f, 0.375f);
  uint32_t bad = 0, mixed = 0, copied = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const bool in = k.inside(x, y);
      const uint32_t fx = x - k.x + uint32_t(k.region.x), fy = y - k.y + uint32_t(k.region.y);
      uint32_t first = 0;
      for (uint32_t sample = 0; sample < samples; ++sample) {
        const uint32_t got = color_sample(r, dst, f, w, h, samples, x, y, sample);
        const uint32_t want = in ? color_sample(r, src, f, w, h, samples, fx, fy, sample) : cleared;
        if (got != want) {
          if (bad < 4) printf("  copy_samples %u x: (%u, %u) sample %u is %08x, expected %08x\n", samples, x, y, sample, got, want);
          ++bad;
        }
        if (in && sample == 0) first = want;
        mixed += in && sample > 0 && want != first;
        copied += in;
      }
    }
  CHECK(bad == 0 && copied == k.region.width * k.region.height * samples);
  CHECK(samples == 1 || mixed > 10);   // (the region holds pixels whose samples differ: the interleave is exercised)
}

// Depth and stencil: a nearer triangle into a 4x (or 1x) depth image with a stencil plane (depth 0.25, stencil 0x3C over 0.5 and 0x05),
// another cleared to 0.75 and 0x11, copy_samples between them; the destination's depth (as the depth test sees it, after the HiZ resolve)
// and stencil bytes of every sample compared with the source's.
void sample_copy_depth(uint32_t samples, bool swizzle, uint32_t w, uint32_t h, const SampleRegion& k, bool stencil = true) {
  Rig r(swizzle);
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, w, h, false, samples);
  g::IImage* z = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment, w, h, stencil, samples);
  g::IImage* z2 = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment, w, h, stencil, samples);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = samples == 4;
  d.depth_test = true;
  d.depth_write = true;
  d.depth_compare = g::CompareOp::Less;
  d.stencil.enable = stencil;
  d.stencil.compare = g::CompareOp::Always;
  d.stencil.pass_op = g::StencilOp::Replace;
  d.stencil.reference = 0x3C;
  g::IPipeline* p = r.pipeline(d);
  const float red[4] = {1, 0, 0, 1};
  g::IBuffer* vb = r.vertices(ms_triangle(0.25f, red));
  g::ICommandBuffer* cb = c && z && z2 && p && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  g::RenderPassBegin a;
  a.color = c;
  a.depth = z;
  a.clear_color = a.clear_depth = true;
  a.clear_depth_value = 0.5f;
  a.clear_stencil = stencil;
  a.clear_stencil_value = 0x05;
  cb->begin_render_pass(a);
  cb->set_viewport({0, 0, float(w), float(h), 0, 1});
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  g::RenderPassBegin b = a;
  b.depth = z2;
  b.clear_depth_value = 0.75f;
  b.clear_stencil_value = 0x11;
  cb->begin_render_pass(b);
  cb->end_render_pass();
  cb->copy_samples(z2, z, k.region, k.x, k.y);
  const bool ok = r.device.submit(cb);
  if (!ok)
    printf("  submit failed: %s (%s at line %u, status %d)\n", r.device.last_message(), gd_failure_name(r.device.failure()),
           r.device.last_submit_failure(), int(r.device.last_status()));
  CHECK(ok);
  if (!ok) return;
  const uint32_t za = uint32_t(r.device.gpu_address(z)), zb = uint32_t(r.device.gpu_address(z2));
  const uint32_t sa = uint32_t(r.device.stencil_address(z)), sb = uint32_t(r.device.stencil_address(z2));
  uint32_t bad_depth = 0, bad_stencil = 0, near = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const bool in = k.inside(x, y);
      const uint32_t fx = x - k.x + uint32_t(k.region.x), fy = y - k.y + uint32_t(k.region.y);
      for (uint32_t sample = 0; sample < samples; ++sample) {
        const float got = r.engine.model.depth_at(zb, x, y, sample), want = in ? r.engine.model.depth_at(za, fx, fy, sample) : 0.75f;
        if (!(got == want)) {
          if (bad_depth < 4) printf("  copy_samples depth (%u, %u) sample %u: %f, expected %f\n", x, y, sample, double(got), double(want));
          ++bad_depth;
        }
        near += in && want == 0.25f;
        if (!stencil) continue;
        const int sgot = r.engine.model.stencil_at(sb, x, y, sample), swant = in ? r.engine.model.stencil_at(sa, fx, fy, sample) : 0x11;
        if (sgot != swant) {
          if (bad_stencil < 4) printf("  copy_samples stencil (%u, %u) sample %u: %d, expected %d\n", x, y, sample, sgot, swant);
          ++bad_stencil;
        }
      }
    }
  CHECK(bad_depth == 0 && bad_stencil == 0 && near > 10);
  CHECK(r.engine.model.stats.hiz_resolves >= 1 && r.engine.model.stats.depth_resolves >= 2);
}

void test_copy_samples() {
  printf("copy samples\n");
  {
    Rig r;
    CHECK((r.device.info().features2 & g::kFeature2SampleCopies) != 0);
  }
  // Odd and even offsets both ways, the region's edge on the images' edges.
  const SampleRegion regions[] = {{{3, 5, 21, 13}, 10, 7}, {{10, 4, 30, 16}, 33, 15}, {{0, 0, kW, kH}, 0, 0}, {{30, 2, 34, 12}, 1, 19}};
  for (const SampleRegion& k : regions) {
    sample_copy_color(g::Format::B8G8R8A8Unorm, 4, false, kW, kH, k);
    sample_copy_color(g::Format::R8G8B8A8Unorm, 4, true, kW, kH, k);
    sample_copy_depth(4, false, kW, kH, k);
    sample_copy_depth(4, true, kW, kH, k);
  }
  // One sample: the images themselves; a depth image without a stencil plane.
  sample_copy_color(g::Format::B8G8R8A8Unorm, 1, true, kW, kH, regions[0]);
  sample_copy_depth(1, true, kW, kH, regions[0]);
  sample_copy_depth(4, false, kW, kH, regions[1], false);
}

// A copy wider than a piece: 3000 pixels of a 4x image are 6000 colour view columns and 12000 stencil view columns, so several pieces
// whose source views start at other tiles.
void test_copy_samples_wide() {
  printf("copy samples wide\n");
  const SampleRegion k{{100, 1, 2800, 6}, 37, 2};
  sample_copy_color(g::Format::B8G8R8A8Unorm, 4, true, 3000, 8, k);
  sample_copy_depth(4, true, 3000, 8, k);
}

// Refused: inside a pass, the same image, another format, another sample count, a region past either image, a negative origin, an
// image of another kind.
void test_copy_samples_refused() {
  printf("copy samples refused\n");
  Rig r;
  g::IImage* a = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* b = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* rgba = ms_image(r, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment);
  g::IImage* single = r.image(g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* small = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, 16, 16);
  g::IImage* z = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment);
  g::ImageDesc ad;
  ad.extent = {kW, kH};
  ad.format = g::Format::B8G8R8A8Unorm;
  ad.usage = g::kImageSampled;
  ad.kind = g::TextureKind::Texture2DArray;
  ad.layers = 2;
  g::IImage* array = r.device.create_image(ad);
  if (array) r.images.push_back(array);
  g::IImage* flat = r.image(g::Format::B8G8R8A8Unorm, g::kImageSampled);
  CHECK(a && b && rgba && single && small && z && array && flat);
  if (!a || !b || !rgba || !single || !small || !z || !array || !flat) return;
  struct Bad {
    g::IImage* destination;
    g::IImage* source;
    g::Rect2D region;
    uint32_t x, y;
    bool in_pass;
    GdFailure failure;
  };
  const Bad bad[] = {
      {b, a, {0, 0, 4, 4}, 0, 0, true, GdFailure::BadPass},        {a, a, {0, 0, 4, 4}, 8, 8, false, GdFailure::BadDraw},
      {b, rgba, {0, 0, 4, 4}, 0, 0, false, GdFailure::BadDraw},    {single, a, {0, 0, 4, 4}, 0, 0, false, GdFailure::BadDraw},
      {b, a, {60, 0, 8, 4}, 0, 0, false, GdFailure::BadDraw},      {small, a, {0, 0, 8, 8}, 10, 0, false, GdFailure::BadDraw},
      {small, a, {0, 0, 8, 8}, 0, 9, false, GdFailure::BadDraw},   {b, a, {-1, 0, 4, 4}, 0, 0, false, GdFailure::BadDraw},
      {b, z, {0, 0, 4, 4}, 0, 0, false, GdFailure::BadDraw},       {flat, array, {0, 0, 4, 4}, 0, 0, false, GdFailure::BadDraw},
      {b, a, {0, 30, 4, 4}, 0, 0, false, GdFailure::BadDraw},
  };
  for (const Bad& k : bad) {
    g::ICommandBuffer* cb = r.device.create_command_buffer();
    r.commands.push_back(cb);
    cb->begin();
    g::RenderPassBegin p;
    p.color = a;
    if (k.in_pass) cb->begin_render_pass(p);
    cb->copy_samples(k.destination, k.source, k.region, k.x, k.y);
    if (k.in_pass) cb->end_render_pass();
    CHECK(!r.device.submit(cb) && r.device.failure() == k.failure);
  }
  // An empty region is no work, and a region to the very edge is taken.
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  r.commands.push_back(cb);
  cb->begin();
  cb->copy_samples(b, a, {5, 5, 0, 3}, 0, 0);
  cb->copy_samples(b, a, {kW - 4, kH - 4, 4, 4}, kW - 4, kH - 4);
  CHECK(r.device.submit(cb));
}

// ---------------------------------------------------------------- resolve modes and depth resolves

// The combination of four samples a resolve mode gives (the kernel's order of operations for the average).
float resolve_combine(g::ResolveMode mode, const float (&v)[4]) {
  switch (mode) {
    case g::ResolveMode::Sample0: return v[0];
    case g::ResolveMode::Min: return fminf(fminf(fminf(v[0], v[1]), v[2]), v[3]);
    case g::ResolveMode::Max: return fmaxf(fmaxf(fmaxf(v[0], v[1]), v[2]), v[3]);
    default: return (((v[0] + v[1]) + v[2]) + v[3]) * 0.25f;
  }
}
const char* resolve_mode_name(g::ResolveMode mode) {
  switch (mode) {
    case g::ResolveMode::Sample0: return "sample 0";
    case g::ResolveMode::Min: return "min";
    case g::ResolveMode::Max: return "max";
    default: return "average";
  }
}

// Colour: a triangle of three colours over blue in a 4x image, resolved in each mode; each channel of each pixel against the mode's
// combination of the source's four samples read from memory (the average within one step of rounding, the others exact).
void test_resolve_modes() {
  printf("resolve modes\n");
  for (g::ResolveMode mode : {g::ResolveMode::Average, g::ResolveMode::Sample0, g::ResolveMode::Min, g::ResolveMode::Max})
    for (g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
      Rig r(f == g::Format::R8G8B8A8Unorm);
      g::IImage* src = ms_image(r, f, g::kImageColorAttachment);
      g::IImage* dst = r.image(f, g::kImageColorAttachment);
      g::GraphicsPipelineDesc d = r.desc();
      d.multisample = true;
      g::IPipeline* p = r.pipeline(d);
      const float red[4] = {1, 0, 0, 1};
      std::vector<Vertex> tri = ms_triangle(0.5f, red);
      const float tints[3][4] = {{1, 0.2f, 0, 1}, {0, 1, 0.4f, 0.5f}, {0.3f, 0, 1, 0.75f}};
      for (int v = 0; v < 3; ++v) memcpy(tri[size_t(v)].color, tints[v], sizeof(tints[v]));
      g::IBuffer* vb = r.vertices(tri);
      g::ICommandBuffer* cb = src && dst && p && vb ? r.device.create_command_buffer() : nullptr;
      CHECK(cb != nullptr);
      if (!cb) return;
      r.commands.push_back(cb);
      cb->begin();
      g::RenderPassBegin a;
      a.color = src;
      a.clear_color = true;
      a.clear_color_value = {0, 0, 1, 1};
      cb->begin_render_pass(a);
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->draw(3);
      cb->end_render_pass();
      cb->resolve_image(dst, src, mode);
      CHECK(r.device.submit(cb));
      uint32_t bad = 0, mixed = 0;
      for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
          uint32_t words[4];
          for (uint32_t k = 0; k < 4; ++k) words[k] = color_sample(r, src, f, kW, kH, 4, x, y, k);
          mixed += words[1] != words[0] || words[2] != words[0] || words[3] != words[0];
          const uint32_t got = color_sample(r, dst, f, kW, kH, 1, x, y, 0);
          for (uint32_t shift = 0; shift < 32; shift += 8) {
            float v[4];
            for (uint32_t k = 0; k < 4; ++k) v[k] = float((words[k] >> shift) & 0xFFu) / 255.0f;
            const int want = int(floorf(resolve_combine(mode, v) * 255.0f + 0.5f)), have = int((got >> shift) & 0xFFu);
            const int tolerance = mode == g::ResolveMode::Average ? 1 : 0;
            if (have - want > tolerance || want - have > tolerance) {
              if (bad < 4) printf("  resolve %s: (%u, %u) byte %u is %d, expected %d\n", resolve_mode_name(mode), x, y, shift / 8, have, want);
              ++bad;
            }
          }
        }
      CHECK(bad == 0 && mixed > 20);
    }
}

// Depth (kFeatureDepthResolve) in each mode, with a stencil plane: a nearer triangle (0.25, stencil 0x3C) over 0.5 and 0x05 in a 4x
// depth image resolved into a single-sampled one cleared to 0.75 and 0x11; its depth as the depth test sees it (after the HiZ resolve)
// against the mode's combination of the source's samples, its stencil against the source's sample 0. Also a wide image (several
// pieces of the stencil view) and a destination without a stencil plane (its depth only).
void depth_resolve(g::ResolveMode mode, bool swizzle, uint32_t w, uint32_t h, bool destination_stencil) {
  Rig r(swizzle);
  g::IImage* c = ms_image(r, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, w, h);
  g::IImage* z = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment, w, h, true);
  g::IImage* c1 = r.image(g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, w, h);
  g::IImage* z1 = ms_image(r, g::Format::D32Float, g::kImageDepthAttachment | (destination_stencil ? 0u : g::kImageSampled), w, h,
                           destination_stencil, 1);
  g::GraphicsPipelineDesc d = r.desc();
  d.multisample = true;
  d.depth_test = true;
  d.depth_write = true;
  d.depth_compare = g::CompareOp::Less;
  d.stencil.enable = true;
  d.stencil.compare = g::CompareOp::Always;
  d.stencil.pass_op = g::StencilOp::Replace;
  d.stencil.reference = 0x3C;
  g::IPipeline* p = r.pipeline(d);
  const float red[4] = {1, 0, 0, 1};
  g::IBuffer* vb = r.vertices(ms_triangle(0.25f, red));
  g::ICommandBuffer* cb = c && z && c1 && z1 && p && vb ? r.device.create_command_buffer() : nullptr;
  CHECK(cb != nullptr);
  if (!cb) return;
  r.commands.push_back(cb);
  cb->begin();
  g::RenderPassBegin a;
  a.color = c;
  a.depth = z;
  a.clear_color = a.clear_depth = a.clear_stencil = true;
  a.clear_depth_value = 0.5f;
  a.clear_stencil_value = 0x05;
  cb->begin_render_pass(a);
  cb->set_viewport({0, 0, float(w), float(h), 0, 1});
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  g::RenderPassBegin b;
  b.color = c1;
  b.depth = z1;
  b.clear_color = b.clear_depth = true;
  b.clear_stencil = destination_stencil;
  b.clear_depth_value = 0.75f;
  b.clear_stencil_value = 0x11;
  cb->begin_render_pass(b);
  cb->end_render_pass();
  cb->resolve_image(z1, z, mode);
  const bool ok = r.device.submit(cb);
  if (!ok)
    printf("  submit failed: %s (%s at line %u, status %d)\n", r.device.last_message(), gd_failure_name(r.device.failure()),
           r.device.last_submit_failure(), int(r.device.last_status()));
  CHECK(ok);
  if (!ok) return;
  const uint32_t za = uint32_t(r.device.gpu_address(z)), zb = uint32_t(r.device.gpu_address(z1));
  const uint32_t sa = uint32_t(r.device.stencil_address(z)), sb = uint32_t(r.device.stencil_address(z1));
  uint32_t bad_depth = 0, bad_stencil = 0, mixed = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      float v[4];
      for (uint32_t k = 0; k < 4; ++k) v[k] = r.engine.model.depth_at(za, x, y, k);
      mixed += v[0] != v[1] || v[0] != v[2] || v[0] != v[3];
      const float want = resolve_combine(mode, v), got = r.engine.model.depth_at(zb, x, y);
      if (!(fabsf(got - want) <= 1e-7f)) {
        if (bad_depth < 4) printf("  depth resolve %s: (%u, %u) %f, expected %f\n", resolve_mode_name(mode), x, y, double(got), double(want));
        ++bad_depth;
      }
      if (destination_stencil) {
        const int sw = r.engine.model.stencil_at(sa, x, y, 0), sg = r.engine.model.stencil_at(sb, x, y, 0);
        if (sg != sw) {
          if (bad_stencil < 4) printf("  stencil resolve: (%u, %u) %d, expected %d\n", x, y, sg, sw);
          ++bad_stencil;
        }
      }
    }
  CHECK(bad_depth == 0 && bad_stencil == 0 && mixed > 10);
  CHECK(r.engine.model.stats.hiz_resolves >= 1);
}

void test_depth_resolve() {
  printf("depth resolve\n");
  for (g::ResolveMode mode : {g::ResolveMode::Average, g::ResolveMode::Sample0, g::ResolveMode::Min, g::ResolveMode::Max})
    depth_resolve(mode, mode == g::ResolveMode::Min, kW, kH, true);
  depth_resolve(g::ResolveMode::Sample0, true, 3000, 8, true);
  depth_resolve(g::ResolveMode::Max, false, kW, kH, false);
}

int main() {
  test_clear();
  test_triangle();
  test_winding();
  test_scissor_viewport();
  test_depth();
  test_stencil();
  test_stencil_operations();
  test_stencil_discard();
  test_stencil_refused();
  test_blend();
  test_constants();
  test_texture();
  test_texture_kinds();
  test_sampled_depth();
  test_copy_image();
  test_instancing();
  test_instance_id();
  test_queries();
  test_query_exclusions();
  test_multiple_targets();
  test_indexed_flat();
  test_points_lines();
  test_many_batches();
  test_present_3d();
  test_multisample_images();
  test_multisample_clear_resolve();
  test_multisample_coverage();
  test_multisample_depth_stencil();
  test_alpha_to_coverage();
  test_multisample_query();
  test_multisample_wide_resolve();
  test_copy_samples();
  test_copy_samples_wide();
  test_copy_samples_refused();
  test_resolve_modes();
  test_depth_resolve();
  if (gen6_batch_test::g_failed) {
    printf("IntelGen6PixelTest: %d failures\n", gen6_batch_test::g_failed);
    return 1;
  }
  printf("IntelGen6PixelTest: passed\n");
  return 0;
}
