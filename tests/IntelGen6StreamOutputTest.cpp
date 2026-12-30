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

// Stream output of the Sandy Bridge 3D device (IntelGen6GraphicsDevice, kFeatureStreamOutput; Gen6SandyBridge.md 11.8). Every render
// batch runs through the 3D pipeline model of FakeIntelGen6Pipeline.hpp, whose geometry stage runs the device's stream-output kernels
// on the GS thread model of FakeIntelGen6Gs.hpp; the buffers are then compared with a reference computed here from the interface's
// rules alone (IGraphicsDevice.hpp, StreamOutputEntry and bind_stream_output):
//  - the records of triangles, lines and points: the position as the shader wrote it (+Y up), varyings by number, components from a
//    start, entries packed per buffer at the buffer's stride, two buffers, a varying the shader does not write (zeros), instances;
//  - the bind offset, kStreamOutputAppend across submits (IBuffer::stream_output_filled), the end of a binding, overflow: the
//    primitive that does not fit and every one after it are not written, in that draw and the draws after it;
//  - an unbound used buffer (nothing written), an empty scissor (written, not drawn), rebinding mid-submit, the SO queries (written, needed), rasterized_stream -1 (nothing
//    drawn) and 0 (drawn as without stream output), the pixels of a draw that reads the captured vertices back;
//  - every declaration the device refuses, a misaligned bind offset, a buffer without kBufferStreamOutput.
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

// The render engine: memory at made-up GPU addresses below 4 GiB; every render batch runs through the pipeline model.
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
    if (engine != Engine::Render || dwords == 0 || (dwords & 1u) || uint64_t{dwords} * 4 > batch.size()) return MemStatus::BadArgument;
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
  bool blitter_usable() const override { return true; }
  const TierLimits& limits() const override { return tier_limits(Tier::Gt2); }
  uint32_t generation() const override { return 1; }
  bool swizzling() const override { return false; }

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

  uint32_t batches = 0;

 private:
  allocators::IAllocator& allocator_;
  uint64_t next_ = 0x100000;
  std::map<uint64_t, ByteView> regions_;

 public:
  fake_gen6_pipeline::Pipeline model;
};

constexpr uint32_t kW = 64, kH = 32;
constexpr uint32_t kBlue = 0xFF0000FFu;   // the clear colour of every pass

// Position, GENERIC[0] and GENERIC[1] (the second attribute's .wzyx).
const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\n"
    "MOV OUT[2], IN[1].wzyx\nEND\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";

struct Vertex {
  float position[4];
  float color[4];
};

// What the shader makes of a vertex: output 0 the position (y negated: the interface's +Y up), 1 GENERIC[0], 2 GENERIC[1], 3 and up
// varyings the shader does not write.
void outputs(const Vertex& v, float out[8][4]) {
  memset(out, 0, sizeof(float) * 32);
  for (uint32_t c = 0; c < 4; ++c) {
    out[0][c] = c == 1 ? -v.position[c] : v.position[c];
    out[1][c] = v.color[c];
    out[2][c] = v.color[3 - c];
  }
}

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
  g::IImage* color() {
    g::ImageDesc d;
    d.extent = {kW, kH};
    d.format = g::Format::B8G8R8A8Unorm;
    d.usage = g::kImageColorAttachment;
    g::IImage* i = device.create_image(d);
    if (i) images.push_back(i);
    return i;
  }
  g::GraphicsPipelineDesc desc() {
    g::GraphicsPipelineDesc p;
    p.vertex_shader = module(g::ShaderStage::Vertex, kVertex);
    p.fragment_shader = module(g::ShaderStage::Fragment, kFragment);
    p.vertex_stride = sizeof(Vertex);
    p.attributes[0] = {0, g::VertexFormat::Float4, 0};
    p.attributes[1] = {1, g::VertexFormat::Float4, 16};
    p.attribute_count = 2;
    p.varying_count = 2;
    p.cull_mode = g::CullMode::None;
    return p;
  }
  g::IPipeline* pipeline(const g::GraphicsPipelineDesc& d, bool quiet = false) {
    g::IPipeline* p = d.vertex_shader && d.fragment_shader ? device.create_graphics_pipeline(d) : nullptr;
    if (!p && !quiet) printf("  pipeline: %s\n", device.last_message());
    if (p) pipelines.push_back(p);
    return p;
  }
  g::IBuffer* buffer(uint32_t bytes, uint32_t usage, const void* data = nullptr) {
    g::IBuffer* b = device.create_buffer(bytes, usage);
    if (!b) return nullptr;
    ByteView m = b->map();
    if (data) memcpy(m.data(), data, bytes);
    else memset(m.data(), 0xCD, bytes);   // (a pattern the records must replace, and that stays where nothing is written)
    b->unmap();
    buffers.push_back(b);
    return b;
  }
  g::IBuffer* vertices(const std::vector<Vertex>& v) {
    return buffer(uint32_t(v.size() * sizeof(Vertex)), g::kBufferVertex, v.data());
  }
  g::ICommandBuffer* begin(g::IImage* color) {
    g::ICommandBuffer* c = device.create_command_buffer();
    if (!c) return nullptr;
    commands.push_back(c);
    c->begin();
    g::RenderPassBegin p;
    p.color = color;
    p.clear_color = true;
    p.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
    c->begin_render_pass(p);
    return c;
  }
  bool submit(g::ICommandBuffer* c, bool quiet = false) {
    c->end_render_pass();
    const bool ok = device.submit(c);
    if (!ok && !quiet) printf("  submit failed: %s (line %u)\n", gd_failure_name(device.failure()), device.last_submit_failure());
    return ok;
  }
  std::vector<uint32_t> pixels(g::IImage* i) {
    std::vector<uint32_t> out(size_t(kW) * kH, 0);
    CHECK(i->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
};

uint32_t dword(g::IBuffer* b, uint64_t at) {
  uint32_t v = 0;
  ByteView m = b->map();
  memcpy(&v, m.data() + at, 4);
  return v;
}
float value(g::IBuffer* b, uint64_t at) { return __builtin_bit_cast(float, dword(b, at)); }
constexpr uint32_t kUntouched = 0xCDCDCDCDu;

// The records the interface says `prims` (each `per` vertices of `v`, in order) write into buffer `buffer` from `base`, at `stride`.
bool records_match(g::IBuffer* b, uint64_t base, uint32_t stride, const std::vector<const Vertex*>& v, const g::GraphicsPipelineDesc& d,
                   uint32_t buffer) {
  bool same = true;
  for (size_t k = 0; k < v.size(); ++k) {
    float o[8][4];
    outputs(*v[k], o);
    uint64_t at = base + k * stride;
    for (uint32_t e = 0; e < d.stream_output_count; ++e) {
      const g::StreamOutputEntry& entry = d.stream_output[e];
      if (entry.buffer != buffer) continue;
      for (uint32_t c = 0; c < entry.component_count; ++c, at += 4) {
        const float want = o[entry.output][entry.start_component + c];
        if (value(b, at) != want) {
          if (same) printf("  record %zu entry %u component %u: %g, wanted %g\n", k, e, c, double(value(b, at)), double(want));
          same = false;
        }
      }
    }
  }
  return same;
}

std::vector<Vertex> triangles() {
  return {
      {{-0.5f, -0.5f, 0.25f, 1}, {1, 0, 0, 1}},   {{0.5f, -0.5f, 0.5f, 1}, {0, 1, 0, 1}},   {{0, 0.5f, 0.75f, 1}, {0, 0, 1, 1}},
      {{-1, -1, 0.1f, 1}, {0.25f, 0.5f, 0.75f, 1}}, {{-0.5f, -1, 0.2f, 1}, {0.5f, 0.25f, 0, 1}}, {{-1, -0.5f, 0.3f, 1}, {1, 1, 1, 0.5f}},
  };
}

g::GraphicsPipelineDesc two_buffers(Rig& r) {
  g::GraphicsPipelineDesc d = r.desc();
  d.stream_output_count = 3;
  d.stream_output[0] = {0, 0, 0, 4, 0};   // the position into buffer 0
  d.stream_output[1] = {0, 1, 1, 3, 0};   // GENERIC[0].yzw after it
  d.stream_output[2] = {0, 2, 2, 2, 1};   // GENERIC[1].zw into buffer 1
  d.stream_output_stride[0] = 32;          // (28 bytes of entries, 4 of padding)
  d.stream_output_stride[1] = 8;
  return d;
}

void test_triangles() {
  Rig r;
  CHECK(r.device.info().features & g::kFeatureStreamOutput);
  const g::GraphicsPipelineDesc d = two_buffers(r);
  g::IPipeline* p = r.pipeline(d);
  g::IImage* color = r.color();
  const std::vector<Vertex> v = triangles();
  g::IBuffer* vb = r.vertices(v);
  g::IBuffer* so0 = r.buffer(1024, g::kBufferStreamOutput);
  g::IBuffer* so1 = r.buffer(256, g::kBufferStreamOutput);
  CHECK(p && color && vb && so0 && so1);
  if (!p || !color || !vb || !so0 || !so1) return;
  g::ICommandBuffer* cb = r.begin(color);
  cb->bind_stream_output(0, so0, 64);
  cb->bind_stream_output(1, so1, 0);
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb, 0);
  cb->begin_query(0, g::QueryKind::SoPrimitivesWritten);
  cb->begin_query(1, g::QueryKind::SoPrimitivesNeeded);
  cb->draw(6, 0);
  cb->end_query(1);
  cb->end_query(0);
  CHECK(r.submit(cb));
  std::vector<const Vertex*> all;
  for (const Vertex& x : v) all.push_back(&x);
  CHECK(records_match(so0, 64, 32, all, d, 0));
  CHECK(records_match(so1, 0, 8, all, d, 1));
  // The padding of each record and everything outside the records stays as it was.
  for (uint32_t k = 0; k < 6; ++k) CHECK(dword(so0, 64 + k * 32 + 28) == kUntouched);
  CHECK(dword(so0, 60) == kUntouched && dword(so0, 64 + 6 * 32) == kUntouched && dword(so1, 48) == kUntouched);
  CHECK(so0->stream_output_filled() == 64 + 6 * 32 && so1->stream_output_filled() == 48);
  uint64_t q = 0;
  CHECK(cb->query_value(0, 0, &q) && q == 2);
  CHECK(cb->query_value(1, 0, &q) && q == 2);
  // Drawn as well (rasterized_stream 0): the first triangle covers the centre.
  const std::vector<uint32_t> px = r.pixels(color);
  CHECK(px[(kH / 2) * kW + kW / 2] != kBlue);
  CHECK(r.engine.model.stats.gs_threads == 2);
  // The GS statistics stay off for the driver's kernel.
  CHECK(r.engine.model.counters[fake_gen6_pipeline::kRegGsInvocations] == 0);
}

void test_append_and_overflow() {
  Rig r;
  g::GraphicsPipelineDesc d = r.desc();
  d.stream_output_count = 1;
  d.stream_output[0] = {0, 1, 0, 4, 0};
  d.stream_output_stride[0] = 16;
  g::IPipeline* p = r.pipeline(d);
  g::IImage* color = r.color();
  const std::vector<Vertex> v = triangles();
  g::IBuffer* vb = r.vertices(v);
  // Room for 10 records: three triangles, then nothing more.
  g::IBuffer* so = r.buffer(160 + 8, g::kBufferStreamOutput);
  CHECK(p && color && vb && so);
  if (!p || !color || !vb || !so) return;
  {
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, 0);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(3, 0);
    CHECK(r.submit(cb));
    CHECK(so->stream_output_filled() == 48);
  }
  {
    // Appending: the second triangle then the first after it; the third draw's second triangle no longer fits (48 + 96 + 48 > 168),
    // and it closes the buffer: the fourth draw writes nothing although one triangle would fit at 144.
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, g::kStreamOutputAppend);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->begin_query(0, g::QueryKind::SoPrimitivesWritten);
    cb->begin_query(1, g::QueryKind::SoPrimitivesNeeded);
    cb->draw(6, 0);
    cb->draw(3, 3);
    cb->draw(3, 0);
    cb->end_query(1);
    cb->end_query(0);
    CHECK(r.submit(cb));
    uint64_t q = 0;
    CHECK(cb->query_value(0, 0, &q) && q == 2);
    if (q != 2) printf("  written: %llu\n", (unsigned long long)q);
    CHECK(cb->query_value(1, 0, &q) && q == 4);
    if (q != 4) printf("  needed: %llu\n", (unsigned long long)q);
    CHECK(so->stream_output_filled() == 144);
  }
  std::vector<const Vertex*> order = {&v[0], &v[1], &v[2], &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]};
  CHECK(records_match(so, 0, 16, order, d, 0));
  CHECK(dword(so, 144) == kUntouched && dword(so, 160) == kUntouched);
  {
    // A new bind reopens the buffer: from 0 with an end of 48 exactly one triangle fits, and the second is dropped.
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, 0, 48);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(6, 0);
    CHECK(r.submit(cb));
    CHECK(so->stream_output_filled() == 48);
    std::vector<const Vertex*> first = {&v[0], &v[1], &v[2], &v[0]};
    CHECK(records_match(so, 0, 16, first, d, 0));   // (record 3 is the earlier submit's)
  }
}

void test_points_lines_instances() {
  Rig r;
  g::GraphicsPipelineDesc d = r.desc();
  d.stream_output_count = 2;
  d.stream_output[0] = {0, 0, 1, 2, 0};   // position.yz
  d.stream_output[1] = {0, 5, 0, 4, 0};   // a varying the shader does not write: zeros
  d.stream_output_stride[0] = 24;
  g::IImage* color = r.color();
  const std::vector<Vertex> v = triangles();
  g::IBuffer* vb = r.vertices(v);
  g::IBuffer* so = r.buffer(2048, g::kBufferStreamOutput);
  g::IPipeline* lines = r.pipeline(d);
  g::IPipeline* points = lines;
  CHECK(lines && points && color && vb && so);
  if (!lines || !points || !color || !vb || !so) return;
  g::ICommandBuffer* cb = r.begin(color);
  cb->bind_stream_output(0, so, 0);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_pipeline(lines);
  cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  cb->draw(5, 0);               // two lines (the fifth vertex is no line)
  cb->bind_pipeline(points);
  cb->set_primitive_topology(g::PrimitiveTopology::PointList);
  cb->draw(2, 4, 3);            // vertices 4 and 5, three instances
  CHECK(r.submit(cb));
  std::vector<const Vertex*> order = {&v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[4], &v[5], &v[4], &v[5]};
  CHECK(records_match(so, 0, 24, order, d, 0));
  CHECK(so->stream_output_filled() == 10 * 24);
  CHECK(dword(so, 10 * 24) == kUntouched);
}

void test_unbound_and_rasterizer_off() {
  Rig r;
  g::GraphicsPipelineDesc d = two_buffers(r);
  d.rasterized_stream = -1;
  g::IPipeline* p = r.pipeline(d);
  g::IImage* color = r.color();
  const std::vector<Vertex> v = triangles();
  g::IBuffer* vb = r.vertices(v);
  g::IBuffer* so0 = r.buffer(1024, g::kBufferStreamOutput);
  g::IBuffer* so1 = r.buffer(1024, g::kBufferStreamOutput);
  CHECK(p && color && vb && so0 && so1);
  if (!p || !color || !vb || !so0 || !so1) return;
  {
    // Buffer 1 is used but not bound: nothing is written to either, and the primitives are still counted as needed.
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so0, 0);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->begin_query(0, g::QueryKind::SoPrimitivesWritten);
    cb->begin_query(1, g::QueryKind::SoPrimitivesNeeded);
    cb->draw(6, 0);
    cb->end_query(1);
    cb->end_query(0);
    CHECK(r.submit(cb));
    uint64_t q = 0;
    CHECK(cb->query_value(0, 0, &q) && q == 0);
    CHECK(cb->query_value(1, 0, &q) && q == 2);
    CHECK(dword(so0, 0) == kUntouched && so0->stream_output_filled() == 0);
    // rasterized_stream -1: nothing is drawn.
    for (uint32_t px : r.pixels(color)) CHECK(px == kBlue);
  }
  {
    // Both bound, then buffer 1 rebound mid-submit: the second draw starts at the new binding, buffer 1's first binding keeps what the
    // first draw wrote.
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so0, 0);
    cb->bind_stream_output(1, so1, 0);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(3, 0);
    cb->bind_stream_output(1, so1, 512);
    cb->draw(3, 3);
    CHECK(r.submit(cb));
    std::vector<const Vertex*> all = {&v[0], &v[1], &v[2], &v[3], &v[4], &v[5]};
    std::vector<const Vertex*> first = {&v[0], &v[1], &v[2]}, second = {&v[3], &v[4], &v[5]};
    CHECK(records_match(so0, 0, 32, all, d, 0));
    CHECK(records_match(so1, 0, 8, first, d, 1));
    CHECK(records_match(so1, 512, 8, second, d, 1));
    CHECK(so0->stream_output_filled() == 192 && so1->stream_output_filled() == 512 + 24);
    for (uint32_t px : r.pixels(color)) CHECK(px == kBlue);
  }
}

// The captured positions and colours drawn again as a vertex buffer: the same pixels as drawing the triangle directly.
void test_feedback() {
  Rig r;
  g::GraphicsPipelineDesc d = r.desc();
  d.stream_output_count = 2;
  d.stream_output[0] = {0, 0, 0, 4, 0};
  d.stream_output[1] = {0, 1, 0, 4, 0};
  d.stream_output_stride[0] = 32;
  g::IPipeline* capture = r.pipeline(d);
  g::IPipeline* plain = r.pipeline(r.desc());
  g::IImage* a = r.color();
  g::IImage* b = r.color();
  std::vector<Vertex> v = triangles();
  v.resize(3);
  g::IBuffer* vb = r.vertices(v);
  g::IBuffer* so = r.buffer(96, g::kBufferStreamOutput | g::kBufferVertex);
  CHECK(capture && plain && a && b && vb && so);
  if (!capture || !plain || !a || !b || !vb || !so) return;
  g::ICommandBuffer* cb = r.begin(a);
  cb->bind_stream_output(0, so, 0);
  cb->bind_pipeline(capture);
  cb->bind_vertex_buffer(vb, 0);
  cb->draw(3, 0);
  cb->end_render_pass();
  g::RenderPassBegin pass;
  pass.color = b;
  pass.clear_color = true;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  cb->begin_render_pass(pass);
  cb->bind_pipeline(plain);
  cb->bind_vertex_buffer(so, 0);
  cb->draw(3, 0);
  CHECK(r.submit(cb));
  // The captured y is the shader's turned over (+Y up), so the triangle comes back mirrored: compare with the mirrored rows.
  const std::vector<uint32_t> pa = r.pixels(a), pb = r.pixels(b);
  uint32_t drawn = 0, differ = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      drawn += pa[y * kW + x] != kBlue;
      differ += (pa[y * kW + x] != kBlue) != (pb[(kH - 1 - y) * kW + x] != kBlue);
    }
  CHECK(drawn > 100 && differ == 0);
  if (differ) printf("  feedback: %u of %u pixels differ\n", differ, drawn);
}

void test_refusals() {
  Rig r;
  auto refused = [&](void (*change)(g::GraphicsPipelineDesc&)) {
    g::GraphicsPipelineDesc d = two_buffers(r);
    change(d);
    return r.pipeline(d, true) == nullptr;
  };
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output_stride[0] = 30; }));              // not a multiple of 4
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output_stride[0] = 24; }));              // smaller than the entries
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output_stride[1] = 2052; }));            // more than 2048
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.rasterized_stream = 1; }));                      // no second stream
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output[0].stream = 1; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output[1].component_count = 0; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output[1].start_component = 2; }));      // 2 + 3 > 4
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output[2].buffer = 4; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output[2].output = g::kMaxVaryings + 1; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output_count = g::kMaxStreamOutputEntries + 1; }));
  // Strides of unused buffers do not matter.
  g::GraphicsPipelineDesc ok = two_buffers(r);
  ok.stream_output_stride[3] = 7;
  CHECK(r.pipeline(ok) != nullptr);
  g::IPipeline* p = r.pipeline(two_buffers(r));
  g::IImage* color = r.color();
  g::IBuffer* vb = r.vertices(triangles());
  g::IBuffer* so = r.buffer(1024, g::kBufferStreamOutput);
  g::IBuffer* plain = r.buffer(1024, g::kBufferVertex);
  CHECK(p && color && vb && so && plain);
  if (!p || !color || !vb || !so || !plain) return;
  {
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, 2);   // not dword aligned
    CHECK(!r.submit(cb, true) && r.device.failure() == GdFailure::BadDraw);
  }
  {
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, plain, 0);   // not a stream output buffer
    CHECK(!r.submit(cb, true) && r.device.failure() == GdFailure::BadDraw);
  }
  {
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, 2048);   // past the buffer's end
    CHECK(!r.submit(cb, true) && r.device.failure() == GdFailure::BadDraw);
  }
  {
    // An empty scissor draws nothing, but the vertices are still written.
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, 0);
    cb->bind_stream_output(1, so, 512);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->set_scissor({0, 0, 0, 0});
    cb->draw(3, 0);
    CHECK(r.submit(cb));
    CHECK(so->stream_output_filled() == 512 + 24);
    const std::vector<Vertex> v = triangles();
    std::vector<const Vertex*> first = {&v[0], &v[1], &v[2]};
    CHECK(records_match(so, 0, 32, first, two_buffers(r), 0));
    CHECK(records_match(so, 512, 8, first, two_buffers(r), 1));
    for (uint32_t px : r.pixels(color)) CHECK(px == kBlue);
    ByteView m = so->map();
    memset(m.data(), 0xCD, 1024);
  }
  {
    // At the very end: an empty binding, nothing written, the draw still drawn.
    g::ICommandBuffer* cb = r.begin(color);
    cb->bind_stream_output(0, so, 1024);
    cb->bind_stream_output(1, so, 0, 0);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(3, 0);
    CHECK(r.submit(cb));
    CHECK(dword(so, 0) == kUntouched && so->stream_output_filled() == 0);
  }
}

}  // namespace

int main() {
  test_triangles();
  test_append_and_overflow();
  test_points_lines_instances();
  test_unbound_and_rasterizer_off();
  test_feedback();
  test_refusals();
  if (gen6_batch_test::g_failed) {
    printf("IntelGen6StreamOutputTest: %d FAILED\n", gen6_batch_test::g_failed);
    return 1;
  }
  printf("IntelGen6StreamOutputTest: all passed\n");
  return 0;
}
