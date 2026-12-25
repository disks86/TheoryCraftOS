// Host-side tests for graphics::DxgAccelerator: the GL accelerator over a Dxgkrnl adapter, with the software 3D device behind it. Runs the GL accelerator
// conformance scenes on it, and checks the target/image/texture transfers and resource cleanup. Everything runs under ASan/UBSan.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>
#include "Graphics/Graphics3D/DxgAccelerator.hpp"
#include "Graphics/Graphics3D/Software/SoftwareDevice.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
#include "OpenGl/GlReport.hpp"
#include "WebGl/AccelConformance.hpp"
#include "WebGl/GlContext.hpp"

using namespace dxgk;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct HostAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size)) return nullptr;
    ++live;
    return p;
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

class FakeScreen final : public hardware::IGraphicsProcessingUnit {
 public:
  FakeScreen(uint32_t w, uint32_t h) : w_(w), h_(h), pixels_(uint64_t{w} * h, 0) {}
  const char* name() const override { return "fake screen"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t i, hardware::DisplayMode* out) const override { if (i > 0) return false; *out = {w_, h_}; return true; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t i) override { return i == 0; }
  uint32_t width() const override { return w_; }
  uint32_t height() const override { return h_; }
  void put_pixel(uint32_t x, uint32_t y, uint32_t c) override { if (x < w_ && y < h_) pixels_[uint64_t{y} * w_ + x] = c; }
  void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) override { for (uint32_t j = 0; j < h; ++j) for (uint32_t i = 0; i < w; ++i) put_pixel(x + i, y + j, c); }
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t c) override { for (uint32_t& p : pixels_) p = c; }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  void present() override {}

 private:
  uint32_t w_, h_;
  std::vector<uint32_t> pixels_;
};

// A GPU-like front for the software device: reports itself accelerated, but with the features the front removes, so a GL pipeline that needs one is
// refused by the hardware adapter and the context moves to the CPU-renderer adapter (phase 7).
class FrontDevice final : public graphics::IGraphicsDevice {
 public:
  explicit FrontDevice(graphics::IGraphicsDevice& inner) : inner_(inner) {}
  uint32_t feature_mask = 0xFFFFFFFFu;
  uint32_t feature2_mask = 0xFFFFFFFFu, feature3_mask = 0xFFFFFFFFu;
  graphics::DeviceInfo info() const override {
    graphics::DeviceInfo i = inner_.info();
    i.accelerated = true;
    i.features &= feature_mask;
    i.features2 &= feature2_mask;
    i.features3 &= feature3_mask;
    return i;
  }
  uint32_t format_caps(graphics::Format f) const override { return inner_.format_caps(f); }
  uint32_t max_image_dimension() const override { return inner_.max_image_dimension(); }
  graphics::IBuffer* create_buffer(uint64_t size, uint32_t usage) override { return inner_.create_buffer(size, usage); }
  void destroy_buffer(graphics::IBuffer* buffer) override { inner_.destroy_buffer(buffer); }
  graphics::IImage* create_image(const graphics::ImageDesc& desc) override { return inner_.create_image(desc); }
  void destroy_image(graphics::IImage* image) override { inner_.destroy_image(image); }
  graphics::IShaderModule* create_shader_module(const graphics::ShaderModuleDesc& desc) override { return inner_.create_shader_module(desc); }
  void destroy_shader_module(graphics::IShaderModule* module) override { inner_.destroy_shader_module(module); }
  graphics::IPipeline* create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) override { return inner_.create_graphics_pipeline(desc); }
  graphics::IPipeline* create_compute_pipeline(const graphics::IShaderModule* shader) override { return inner_.create_compute_pipeline(shader); }
  void destroy_pipeline(graphics::IPipeline* pipeline) override { inner_.destroy_pipeline(pipeline); }
  graphics::ICommandBuffer* create_command_buffer() override { return inner_.create_command_buffer(); }
  void destroy_command_buffer(graphics::ICommandBuffer* commands) override { inner_.destroy_command_buffer(commands); }
  bool submit(graphics::ICommandBuffer* commands) override { return inner_.submit(commands); }
  bool present(graphics::IImage* image) override { return inner_.present(image); }

 private:
  graphics::IGraphicsDevice& inner_;
};

uint64_t g_fallback_pid = 0;
const char* g_fallback_why = nullptr;
void note_fallback(uint64_t pid, const char* reason) {
  g_fallback_pid = pid;
  g_fallback_why = reason;
}
const char* g_accel_why = nullptr;
uint32_t g_accel_stage = 0, g_accel_line = 0;
void note_accel_log(const char* why, uint32_t stage, uint32_t line, StringView) {
  g_accel_why = why;
  g_accel_stage = stage;
  g_accel_line = line;
}

uint32_t make_program(webgl::GlContext& gl, const char* vs, const char* fs);
uint32_t pixel(webgl::GlContext& gl, int x, int y);

// Occlusion queries run as Dxgkrnl stream queries and survive a stream flush in the middle of the query (the count carries over with kQueryAccumulate).
void test_occlusion_queries() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().occlusion_queries);
      if (!acc.ok()) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 32, 32, attrs);
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 150\nout vec4 o; void main(){ o = vec4(1.0, 0.0, 0.0, 1.0); }\n";
        const uint32_t p = make_program(gl, vs, fs);
        gl.use_program(p);
        const float v[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
        const uint32_t buf = gl.create_buffer();
        gl.bind_buffer(0x8892, buf);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(p, "pos");
        CHECK(pl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
        const uint32_t q = gl.create_query();
        CHECK(q != 0);
        gl.begin_query(0x8914, q);
        gl.draw_arrays(4, 0, 6, 1);
        uint8_t probe[4] = {};
        gl.read_pixels(0, 0, 1, 1, 0x1908, 0x1401, ByteView(probe, 4));   // (forces a stream flush while the query is open)
        CHECK(pixel(gl, 0, 0) == 0xFFFF0000u);
        gl.draw_arrays(4, 0, 6, 1);
        gl.end_query(0x8914);
        uint64_t result = 0;
        CHECK(gl.query_result(q, 0x8866, &result));
        CHECK(result == 2u * 32u * 32u);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        for (uint32_t target : {0x8C2F, 0x8D6A}) {
          gl.begin_query(target, q);
          gl.draw_arrays(4, 0, 6, 1);
          gl.end_query(target);
          result = 7;
          CHECK(gl.query_result(q, 0x8866, &result) && result == 1);
          gl.begin_query(target, q);
          gl.end_query(target);
          result = 7;
          CHECK(gl.query_result(q, 0x8866, &result) && result == 0);
        }
        gl.delete_object('q', q);
        CHECK(gl.get_error() == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
}

// Conditional rendering through DxgAccelerator and Dxgkrnl: a predicate references the query-result buffer, so the kernel leaves the draws and clears out when the
// device query's result is 0. A stream flush inside conditional rendering re-emits the predicate in the next stream.
void test_conditional_render() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().occlusion_queries && acc.limits().conditional_render);
      if (!acc.ok()) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 32, 32, attrs);
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 150\nout vec4 o; void main(){ o = vec4(1.0, 0.0, 0.0, 1.0); }\n";
        const uint32_t p = make_program(gl, vs, fs);
        gl.use_program(p);
        const float v[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
        const uint32_t buf = gl.create_buffer();
        gl.bind_buffer(0x8892, buf);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(p, "pos");
        CHECK(pl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
        const uint32_t q = gl.create_query();
        CHECK(q != 0);
        // A query with zero samples: the conditional clear and both draws are skipped, though a readback flushes the stream between the draws.
        gl.begin_query(0x8914, q);
        gl.end_query(0x8914);
        gl.clear_color(0, 0, 1, 1);
        gl.clear(0x4000);
        gl.begin_conditional_render(q, 0x8E13);      // GL_QUERY_WAIT
        gl.clear_color(1, 0, 0, 1);
        gl.clear(0x4000);
        gl.draw_arrays(4, 0, 6, 1);
        uint8_t probe[4] = {};
        gl.read_pixels(0, 0, 1, 1, 0x1908, 0x1401, ByteView(probe, 4));
        gl.draw_arrays(4, 0, 6, 1);
        gl.end_conditional_render();
        CHECK(pixel(gl, 16, 16) == 0xFF0000FFu);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        // A query that passed samples: the predicated clear and draw execute, across a readback flush between them.
        gl.begin_query(0x8914, q);
        gl.draw_arrays(4, 0, 6, 1);
        gl.end_query(0x8914);
        gl.clear_color(0, 0, 1, 1);
        gl.clear(0x4000);
        gl.begin_conditional_render(q, 0x8E13);
        gl.clear_color(0, 1, 0, 1);
        gl.clear(0x4000);
        gl.read_pixels(0, 0, 1, 1, 0x1908, 0x1401, ByteView(probe, 4));
        gl.draw_arrays(4, 0, 6, 1);
        gl.end_conditional_render();
        CHECK(pixel(gl, 16, 16) == 0xFFFF0000u);
        gl.delete_object('q', q);
        CHECK(gl.get_error() == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
}

// Time queries on the device: GL_TIME_ELAPSED across a stream flush, and GL_TIMESTAMP counters from the device's clock.
void test_time_queries() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().time_queries);
      if (!acc.ok()) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 32, 32, attrs);
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 150\nout vec4 o; void main(){ o = vec4(1.0, 0.0, 0.0, 1.0); }\n";
        const uint32_t p = make_program(gl, vs, fs);
        gl.use_program(p);
        const float v[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
        const uint32_t buf = gl.create_buffer();
        gl.bind_buffer(0x8892, buf);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(p, "pos");
        CHECK(pl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
        const uint32_t q = gl.create_query();
        CHECK(q != 0);
        gl.begin_query(0x88BF, q);      // GL_TIME_ELAPSED
        gl.draw_arrays(4, 0, 6, 1);
        uint8_t probe[4] = {};
        gl.read_pixels(0, 0, 1, 1, 0x1908, 0x1401, ByteView(probe, 4));      // (flushes the start marker's stream while the query is open)
        gl.draw_arrays(4, 0, 6, 1);
        gl.end_query(0x88BF);
        uint64_t elapsed = 0;
        CHECK(gl.query_result(q, 0x8866, &elapsed));
        CHECK(elapsed == 1000);      // (the software device advances its clock 1000 ns for each timestamp)
        CHECK(gl.hardware_stats().cpu_draws == 0);
        uint64_t t0 = 0, t1 = 0;
        gl.query_counter(q, 0x8E28);      // GL_TIMESTAMP
        CHECK(gl.query_result(q, 0x8866, &t0));
        gl.draw_arrays(4, 0, 6, 1);
        gl.query_counter(q, 0x8E28);
        CHECK(gl.query_result(q, 0x8866, &t1));
        CHECK(t0 > 0 && t1 > t0);
        gl.query_counter(q, 0x8E28);
        uint64_t available = 0;
        CHECK(gl.query_result(q, 0x8867, &available) && available == 1);
        gl.delete_object('q', q);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().cpu_draws == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
}

// Transform feedback on the device: stream output records, append with pause/resume, the primitive queries, rasterizer discard and conditional rendering.
void test_transform_feedback() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().stream_output && acc.limits().statistics_queries);
      if (!acc.ok()) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 32, 32, attrs);
        CHECK(gl.valid());
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; in vec4 col; out vec4 v; out float id;\n"
                         "void main(){ v = col; id = float(gl_VertexID) + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 150\nin vec4 v; in float id; out vec4 o;\nvoid main(){ o = v + vec4(id * 0.0); }\n";
        const uint32_t v = gl.create_shader(0x8B31), f = gl.create_shader(0x8B30), p = gl.create_program();
        gl.shader_source(v, vs);
        gl.compile_shader(v);
        gl.shader_source(f, fs);
        gl.compile_shader(f);
        gl.attach_shader(p, v);
        gl.attach_shader(p, f);
        const StringView names[] = {"gl_Position", "v", "id"};
        gl.transform_feedback_varyings(p, ArrayView<const StringView>(names, 3), 0x8C8C);
        gl.link_program(p);
        double linked = 0;
        gl.program_status(p, 0x8B82, &linked);
        CHECK(linked != 0);
        gl.use_program(p);
        const float verts[] = {-1, -1, 1, 0, 0, 1, 1, -1, 0, 1, 0, 1, 1, 1, 0, 0, 1, 1};
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(p, "pos"), cl = gl.get_attrib_location(p, "col");
        CHECK(pl >= 0 && cl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 24, 0, false);
        gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 4, 0x1406, false, 24, 8, false);
        const uint32_t tf = gl.create_buffer();
        gl.bind_buffer(0x8C8E, tf);
        gl.buffer_data(0x8C8E, ConstByteView(), 512, 0x88E8);
        gl.bind_buffer_range(0x8C8E, 0, tf, 0, 512);
        const uint32_t qg = gl.create_query(), qw = gl.create_query(), qz = gl.create_query();
        CHECK(qg && qw && qz);
        float out[128] = {};
        auto get_capture = [&](uint32_t bytes) {
          gl.bind_buffer(0x8C8E, tf);
          return gl.get_buffer_sub_data(0x8C8E, 0, ByteView(reinterpret_cast<uint8_t*>(out), bytes));
        };
        const auto close = [](float got, float want) { return std::fabs(got - want) < 1e-5f; };
        gl.clear_color(0, 0, 1, 1);
        gl.clear(0x4000);
        // Rasterizer discard: the draw captures, but nothing reaches the colour image.
        gl.enable(0x8C89, true);
        gl.begin_transform_feedback(4);
        gl.begin_query(0x8C87, qg);
        gl.begin_query(0x8C88, qw);
        gl.draw_arrays(4, 0, 3, 1);
        gl.end_query(0x8C88);
        gl.end_query(0x8C87);
        CHECK(gl.get_error() == 0);
        CHECK(pixel(gl, 16, 16) == 0xFF0000FFu);
        CHECK(get_capture(108));
        // The raw shader-written clip position, not the device's converted position (z would be 0.5 there).
        CHECK(close(out[0], -1) && close(out[1], -1) && close(out[2], 0) && close(out[3], 1));
        CHECK(close(out[4], 1) && close(out[5], 0) && close(out[6], 0) && close(out[7], 1) && close(out[8], 0.5f));
        CHECK(close(out[9], 1) && close(out[10], -1) && close(out[11], 0) && close(out[12], 1));
        CHECK(close(out[13], 0) && close(out[14], 1) && close(out[15], 0) && close(out[16], 1) && close(out[17], 1.5f));
        CHECK(close(out[18], 1) && close(out[19], 1) && close(out[20], 0) && close(out[21], 1));
        CHECK(close(out[22], 0) && close(out[23], 0) && close(out[24], 1) && close(out[25], 1) && close(out[26], 2.5f));
        uint64_t result = 0;
        CHECK(gl.query_result(qw, 0x8866, &result) && result == 1);
        CHECK(gl.query_result(qg, 0x8866, &result) && result == 1);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        // Pause and resume: the next draw is rasterized and appends after the first primitive.
        gl.enable(0x8C89, false);
        gl.pause_transform_feedback();
        gl.resume_transform_feedback();
        gl.begin_query(0x8C87, qg);
        gl.begin_query(0x8C88, qw);
        gl.draw_arrays(4, 0, 3, 1);
        gl.end_query(0x8C88);
        gl.end_query(0x8C87);
        CHECK(get_capture(216));
        CHECK(close(out[27], -1) && close(out[28], -1) && close(out[35], 0.5f));
        result = 0;
        CHECK(gl.query_result(qw, 0x8866, &result) && result == 1);
        CHECK(gl.query_result(qg, 0x8866, &result) && result == 1);
        // Overflow: a primitive that does not fit before the binding's end is not written, nor counted as written.
        gl.pause_transform_feedback();
        gl.bind_buffer_range(0x8C8E, 0, tf, 0, 216);
        gl.resume_transform_feedback();
        gl.begin_query(0x8C87, qg);
        gl.begin_query(0x8C88, qw);
        gl.draw_arrays(4, 0, 3, 1);
        gl.end_query(0x8C88);
        gl.end_query(0x8C87);
        gl.end_transform_feedback();
        CHECK(get_capture(512));
        bool untouched = true;
        for (int i = 54; i < 128; ++i) untouched = untouched && out[i] == 0;
        CHECK(untouched);
        result = 7;
        CHECK(gl.query_result(qw, 0x8866, &result) && result == 0);
        CHECK(gl.query_result(qg, 0x8866, &result) && result == 1);
        // Conditional rendering: a device predicate that fails leaves the stream output buffers as they were.
        const uint32_t tf2 = gl.create_buffer();
        gl.bind_buffer(0x8C8E, tf2);
        gl.buffer_data(0x8C8E, ConstByteView(), 256, 0x88E8);
        gl.bind_buffer_range(0x8C8E, 0, tf2, 0, 256);
        gl.begin_query(0x8914, qz);
        gl.end_query(0x8914);
        gl.clear_color(0, 1, 0, 1);
        gl.clear(0x4000);
        gl.begin_conditional_render(qz, 0x8E13);
        gl.begin_query(0x8C88, qw);
        gl.begin_transform_feedback(4);
        gl.draw_arrays(4, 0, 3, 1);
        gl.end_transform_feedback();
        gl.end_query(0x8C88);
        gl.end_conditional_render();
        CHECK(pixel(gl, 16, 16) == 0xFF00FF00u);
        result = 7;
        CHECK(gl.query_result(qw, 0x8866, &result) && result == 0);
        uint8_t capture2[256] = {};
        gl.bind_buffer(0x8C8E, tf2);
        CHECK(gl.get_buffer_sub_data(0x8C8E, 0, ByteView(capture2, sizeof capture2)));
        bool zero = true;
        for (uint8_t b : capture2) zero = zero && b == 0;
        CHECK(zero);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        CHECK(gl.get_error() == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Geometry shader vertex streams through the translator, Dxgkrnl and the software device: stream 0 and stream 1 capture to separate buffers, the
// per-stream queries count them, and only stream 0 feeds the rasterizer.
void test_geometry_streams() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().stream_output && acc.limits().statistics_queries);
      if (!acc.ok()) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 16, 16, attrs);
        CHECK(gl.valid());
        gl.desktop.active = true;
        const char* vs = "#version 400\nin vec2 pos; out vec4 v;\n"
                         "void main(){ v = vec4(pos * 0.5 + 0.5, 0.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 400\nin vec4 g; out vec4 o;\nvoid main(){ o = g; }\n";
        const char* gs = "#version 400\nlayout(points) in; layout(points, max_vertices = 2) out;\nin vec4 v[]; out vec4 g;\n"
                         "layout(stream = 1) out vec4 s;\n"
                         "void main(){ gl_Position = gl_in[0].gl_Position; g = v[0]; EmitStreamVertex(0); gl_Position = gl_in[0].gl_Position;\n"
                         "  s = vec4(v[0].x + 2.0, v[0].y + 3.0, v[0].z + 4.0, v[0].w + 5.0); EmitStreamVertex(1); }\n";
        const uint32_t v = gl.create_shader(0x8B31), f = gl.create_shader(0x8B30), g = gl.create_shader(0x8DD9), p = gl.create_program();
        gl.shader_source(v, vs);
        gl.compile_shader(v);
        gl.shader_source(f, fs);
        gl.compile_shader(f);
        gl.shader_source(g, gs);
        gl.compile_shader(g);
        gl.attach_shader(p, v);
        gl.attach_shader(p, f);
        gl.attach_shader(p, g);
        const StringView names[] = {"g", "s"};
        gl.transform_feedback_varyings(p, ArrayView<const StringView>(names, 2), 0x8C8D);
        gl.link_program(p);
        double linked = 0;
        gl.program_status(p, 0x8B82, &linked);
        if (!linked) printf("link: %.*s\n", static_cast<int>(gl.program_log(p).size()), gl.program_log(p).data());
        CHECK(linked != 0);
        if (!linked) { webgl::set_accelerator(nullptr); return; }
        gl.use_program(p);
        const float verts[] = {0.0f, 0.0f};
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(p, "pos");
        CHECK(pl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
        const uint32_t b0 = gl.create_buffer(), b1 = gl.create_buffer();
        gl.bind_buffer(0x8C8E, b0);
        gl.buffer_data(0x8C8E, ConstByteView(), 64, 0x88E8);
        gl.bind_buffer(0x8C8E, b1);
        gl.buffer_data(0x8C8E, ConstByteView(), 64, 0x88E8);
        gl.bind_buffer_range(0x8C8E, 0, b0, 0, 64);
        gl.bind_buffer_range(0x8C8E, 1, b1, 0, 64);
        const uint32_t qg = gl.create_query(), qw0 = gl.create_query(), qw1 = gl.create_query();
        gl.enable(0x8C89, true);
        gl.begin_transform_feedback(0);
        gl.begin_query(0x8C87, qg, 1);
        gl.begin_query(0x8C88, qw0, 0);
        gl.begin_query(0x8C88, qw1, 1);
        gl.draw_arrays(0, 0, 1, 1);
        gl.end_query(0x8C88, 1);
        gl.end_query(0x8C88, 0);
        gl.end_query(0x8C87, 1);
        gl.end_transform_feedback();
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws == 1 && gl.hardware_stats().cpu_draws == 0);
        float out0[16] = {}, out1[16] = {};
        gl.bind_buffer(0x8C8E, b0);
        CHECK(gl.get_buffer_sub_data(0x8C8E, 0, ByteView(reinterpret_cast<uint8_t*>(out0), sizeof out0)));
        gl.bind_buffer(0x8C8E, b1);
        CHECK(gl.get_buffer_sub_data(0x8C8E, 0, ByteView(reinterpret_cast<uint8_t*>(out1), sizeof out1)));
        const auto close = [](float got, float want) { return std::fabs(got - want) < 1e-5f; };
        CHECK(close(out0[0], 0.5f) && close(out0[1], 0.5f) && close(out0[2], 0.0f) && close(out0[3], 1.0f));
        CHECK(close(out1[0], 2.5f) && close(out1[1], 3.5f) && close(out1[2], 4.0f) && close(out1[3], 6.0f));
        bool rest_zero = true;
        for (int i = 4; i < 16; ++i) rest_zero = rest_zero && out0[i] == 0.0f && out1[i] == 0.0f;
        CHECK(rest_zero);
        uint64_t result = 0;
        CHECK(gl.query_result(qw0, 0x8866, &result) && result == 1);
        CHECK(gl.query_result(qw1, 0x8866, &result) && result == 1);
        CHECK(gl.query_result(qg, 0x8866, &result) && result == 1);
        uint64_t vertices = 0;
        CHECK(gl.transform_feedback_vertices(0, 0, &vertices) && vertices == 1);
        vertices = 0;
        CHECK(gl.transform_feedback_vertices(0, 1, &vertices) && vertices == 1);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Phase 7: a pipeline refused by the hardware adapter moves the context to the CPU-renderer adapter; its objects are copied once and the reason is logged.
void test_cpu_adapter_fallback() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6), screen2(8, 6);
    graphics::SoftwareDevice software(a, &screen);
    graphics::SoftwareDevice cpu_device(a, &screen2);
    FrontDevice front(software);
    front.feature_mask = 0xFFFFFFFFu & ~graphics::kFeatureLines;   // the hardware adapter has no line draws
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t hw_index = kernel.add_adapter(front, cfg);
    AdapterConfig cpu_cfg;
    cpu_cfg.local_memory_budget = 64ull << 20;
    cpu_cfg.display = &screen2;
    const uint32_t cpu_index = kernel.add_adapter(cpu_device, cpu_cfg);
    CHECK(hw_index != dxgk::kInvalidIndex && cpu_index != dxgk::kInvalidIndex);
    if (hw_index == dxgk::kInvalidIndex || cpu_index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, hw_index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      CHECK(!acc.limits().lines);
      webgl::set_fallback_log(&note_fallback);
      g_fallback_pid = 0;
      g_fallback_why = nullptr;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, false, 64, 64, attrs);
        CHECK(gl.valid());
        const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; void main() { vcol = col; gl_Position = vec4(pos, 0.0, 1.0); }";
        const char* fs = "precision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(vcol, 1.0); }";
        const uint32_t prog = make_program(gl, vs, fs);
        double linked = 0;
        gl.program_status(prog, 0x8B82, &linked);
        CHECK(linked != 0);
        gl.use_program(prog);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        const float verts[] = {-1, -0.5f, 1, 0, 0, 1, 0.5f, 1, 0, 0, 0, 0.5f, 0, 1, 0};   // (two points of one line, and a third for a triangle)
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
        gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
        gl.draw_arrays(1, 0, 2, 1);      // a line: refused on the hardware adapter, taken by the CPU-renderer adapter
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws == 1);
        CHECK(acc.limits().lines);
        CHECK(g_fallback_pid != 0 && g_fallback_why != nullptr);
        CHECK(acc.fallback_reason() != nullptr);
        bool red_line = false;
        for (int y = 0; y < 64 && !red_line; ++y) red_line = pixel(gl, 32, y) == 0xFFFF0000u;
        CHECK(red_line);
        // A second draw uses the CPU-renderer adapter without another switch.
        g_fallback_why = nullptr;
        gl.draw_arrays(4, 0, 3, 1);
        CHECK(gl.get_error() == 0);
        CHECK(g_fallback_why == nullptr);
      }
      webgl::set_fallback_log(nullptr);
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Phase 7: a browser WebGL context binds to a Dxgkrnl kernel-client device and OpenGL context on the installed accelerator.
void test_kernel_client_binding() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      uint64_t pid = 0;
      CHECK(kernel.open_webgl_client(&pid) == dxgk::status::kSuccess && pid != 0);
      if (pid) {
        webgl::IAccelerator* bound = acc.bind_kernel_client(pid);
        CHECK(bound != nullptr);
        if (bound) {
          const uint32_t target = bound->create_target(4, 4);
          CHECK(target != 0);
          const float red[4] = {1, 0, 0, 1};
          CHECK(bound->clear(target, true, red, false, 1));
          uint8_t px[4 * 4 * 4] = {};
          CHECK(bound->read_color(target, ByteView(px, sizeof px)));
          CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
          bound->destroy_target(target);
        }
        acc.release_process(pid);
      }
    }
  }
  CHECK(a.live == 0);
}

void test_transfers() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;      // (no adapter: nothing else to check)
      const webgl::AccelLimits l = acc.limits();
      CHECK(l.const_rows >= 8 && l.attributes >= 4 && l.varyings >= 4 && l.textures >= 2);
      CHECK(l.color_upload && l.image_colors >= 1);

      // Render target: clear, read, write, read.
      const uint32_t target = acc.create_target(4, 4);
      CHECK(target != 0);
      if (target) {
        const float clear[4] = {1.0f, 0.5f, 0.25f, 1.0f};
        CHECK(acc.clear(target, true, clear, false, 1.0f));
        uint8_t pixels[4 * 4 * 4] = {};
        CHECK(acc.read_color(target, ByteView(pixels, sizeof pixels)));
        CHECK(pixels[0] == 255 && pixels[1] == 128 && pixels[2] == 64 && pixels[3] == 255);
        for (uint32_t i = 0; i < 16; ++i) {
          pixels[i * 4] = static_cast<uint8_t>(i * 13);
          pixels[i * 4 + 1] = static_cast<uint8_t>(i * 7 + 1);
          pixels[i * 4 + 2] = static_cast<uint8_t>(i * 3 + 2);
          pixels[i * 4 + 3] = static_cast<uint8_t>(255 - i);
        }
        CHECK(acc.write_color(target, ConstByteView(pixels, sizeof pixels)));
        uint8_t back[4 * 4 * 4] = {};
        CHECK(acc.read_color(target, ByteView(back, sizeof back)));
        CHECK(memcmp(pixels, back, sizeof pixels) == 0);
        // Depth clear (no colour) must not fail.
        CHECK(acc.clear(target, false, nullptr, true, 0.75f));
        acc.destroy_target(target);
      }

      // RGBA8 image: write/read level 0, and a mip level.
      const uint32_t image = acc.create_image(4, 4, webgl::AccelFormat::Rgba8, 1);
      CHECK(image != 0);
      if (image) {
        uint8_t pixels[4 * 4 * 4];
        for (uint32_t i = 0; i < 16; ++i) {
          pixels[i * 4] = static_cast<uint8_t>(i * 11);
          pixels[i * 4 + 1] = static_cast<uint8_t>(255 - i * 9);
          pixels[i * 4 + 2] = static_cast<uint8_t>(i * 5 + 3);
          pixels[i * 4 + 3] = 255;
        }
        CHECK(acc.write_image(image, 0, ConstByteView(pixels, sizeof pixels)));
        uint8_t back[4 * 4 * 4] = {};
        CHECK(acc.read_image(image, ByteView(back, sizeof back)));
        CHECK(memcmp(pixels, back, sizeof pixels) == 0);
        acc.destroy_texture(image);
      }
      if (l.mip_images) {
        const uint32_t mip = acc.create_image(4, 4, webgl::AccelFormat::Rgba8, 2);
        CHECK(mip != 0);
        if (mip) {
          uint8_t level0[4 * 4 * 4], level1[2 * 2 * 4];
          for (uint32_t i = 0; i < sizeof level0; ++i) level0[i] = static_cast<uint8_t>(i);
          for (uint32_t i = 0; i < sizeof level1; ++i) level1[i] = static_cast<uint8_t>(255 - i);
          CHECK(acc.write_image(mip, 1, ConstByteView(level1, sizeof level1)));
          CHECK(acc.write_image(mip, 0, ConstByteView(level0, sizeof level0)));
          uint8_t back[4 * 4 * 4] = {};
          CHECK(acc.read_image(mip, ByteView(back, sizeof back)));
          CHECK(memcmp(level0, back, sizeof level0) == 0);
          acc.destroy_texture(mip);
        }
      }

      // Float images (32-bit and, if offered, 16-bit through the same interface).
      if (l.float_images) {
        const uint32_t f32 = acc.create_image(2, 2, webgl::AccelFormat::Rgba32F, 1);
        CHECK(f32 != 0);
        if (f32) {
          float values[2 * 2 * 4];
          for (uint32_t i = 0; i < 16; ++i) values[i] = static_cast<float>(i) * 0.25f - 1.0f;
          CHECK(acc.write_image(f32, 0, ConstByteView(reinterpret_cast<const uint8_t*>(values), sizeof values)));
          float back[2 * 2 * 4] = {};
          CHECK(acc.read_image(f32, ByteView(reinterpret_cast<uint8_t*>(back), sizeof back)));
          CHECK(memcmp(values, back, sizeof values) == 0);
          acc.destroy_texture(f32);
        }
        const uint32_t f16 = acc.create_image(2, 2, webgl::AccelFormat::Rgba16F, 1);
        CHECK(f16 != 0);
        if (f16) {
          float values[2 * 2 * 4];
          for (uint32_t i = 0; i < 16; ++i) values[i] = static_cast<float>(i % 9) * 0.25f;
          CHECK(acc.write_image(f16, 0, ConstByteView(reinterpret_cast<const uint8_t*>(values), sizeof values)));
          float back[2 * 2 * 4] = {};
          CHECK(acc.read_image(f16, ByteView(reinterpret_cast<uint8_t*>(back), sizeof back)));
          CHECK(memcmp(values, back, sizeof values) == 0);
          acc.destroy_texture(f16);
        }
      }

      // Signed-normalised and integer wide images: write, read and clear.
      if (l.integer_images && l.snorm_images && l.single_channel_formats) {
        const auto fbits = [](float v) { return __builtin_bit_cast(uint32_t, v); };
        const auto put32 = [](uint8_t* p, uint32_t v) {
          p[0] = static_cast<uint8_t>(v);
          p[1] = static_cast<uint8_t>(v >> 8);
          p[2] = static_cast<uint8_t>(v >> 16);
          p[3] = static_cast<uint8_t>(v >> 24);
        };
        struct WideCase {
          webgl::AccelFormat format;
          uint32_t lanes[4];
        };
        const float snorm8 = 64.0f / 127.0f, snorm16 = 16384.0f / 32767.0f;
        const WideCase cases[] = {
            {webgl::AccelFormat::Rgba8Uint, {17, 200, 3, 255}},
            {webgl::AccelFormat::R8Uint, {42, 0, 0, 1}},
            {webgl::AccelFormat::R8Sint, {static_cast<uint32_t>(-5), 0, 0, 1}},
            {webgl::AccelFormat::R8G8Uint, {5, 250, 0, 1}},
            {webgl::AccelFormat::R8G8Sint, {static_cast<uint32_t>(-100), 120, 0, 1}},
            {webgl::AccelFormat::Rgba8Sint, {static_cast<uint32_t>(-128), 127, static_cast<uint32_t>(-1), 0}},
            {webgl::AccelFormat::R16Uint, {60000, 0, 0, 1}},
            {webgl::AccelFormat::R16Sint, {static_cast<uint32_t>(-30000), 0, 0, 1}},
            {webgl::AccelFormat::R16G16Uint, {50000, 65535, 0, 1}},
            {webgl::AccelFormat::R16G16Sint, {static_cast<uint32_t>(-30000), 30000, 0, 1}},
            {webgl::AccelFormat::Rgba16Uint, {1, 65535, 40000, 65000}},
            {webgl::AccelFormat::Rgba16Sint, {static_cast<uint32_t>(-32768), 32767, static_cast<uint32_t>(-1), 0}},
            {webgl::AccelFormat::R32Uint, {0x12345678u, 0, 0, 1}},
            {webgl::AccelFormat::R32Sint, {static_cast<uint32_t>(-1234567), 0, 0, 1}},
            {webgl::AccelFormat::R32G32Uint, {0x12345678u, 0x00ABCDEFu, 0, 1}},
            {webgl::AccelFormat::R32G32Sint, {static_cast<uint32_t>(-100000), 200000, 0, 1}},
            {webgl::AccelFormat::Rgba32Uint, {0x12345678u, 0x00ABCDEFu, 1, 0x7F7FFFFFu}},
            {webgl::AccelFormat::Rgba32Sint, {static_cast<uint32_t>(-100000), 200000, static_cast<uint32_t>(-1), 0}},
            {webgl::AccelFormat::R10G10B10A2Uint, {1023, 512, 7, 3}},
            {webgl::AccelFormat::R8Snorm, {fbits(1.0f), 0, 0, fbits(1.0f)}},
            {webgl::AccelFormat::R8G8Snorm, {fbits(snorm8), fbits(-snorm8), 0, fbits(1.0f)}},
            {webgl::AccelFormat::Rgba8Snorm, {fbits(snorm8), fbits(-snorm8), fbits(1.0f), fbits(-1.0f)}},
            {webgl::AccelFormat::R16Snorm, {fbits(snorm16), 0, 0, fbits(1.0f)}},
            {webgl::AccelFormat::R16G16Snorm, {fbits(snorm16), fbits(-snorm16), 0, fbits(1.0f)}},
            {webgl::AccelFormat::Rgba16Snorm, {fbits(snorm16), fbits(-snorm16), fbits(1.0f), fbits(-1.0f)}},
        };
        for (const WideCase& w : cases) {
          const uint32_t image = acc.create_image(2, 2, w.format, 1);
          CHECK(image != 0);
          if (!image) continue;
          uint8_t texels[2 * 2 * 16] = {};
          for (uint32_t t = 0; t < 4; ++t)
            for (uint32_t k = 0; k < 4; ++k) put32(texels + t * 16 + k * 4, w.lanes[k]);
          CHECK(acc.write_image(image, 0, ConstByteView(texels, sizeof texels)));
          uint8_t back[2 * 2 * 16] = {};
          CHECK(acc.read_image(image, ByteView(back, sizeof back)));
          CHECK(memcmp(texels, back, sizeof texels) == 0);
          acc.destroy_texture(image);
        }
        struct ClearCase {
          webgl::AccelFormat format;
          float rgba[4];
          uint32_t lanes[4];
        };
        const ClearCase clears[] = {
            {webgl::AccelFormat::Rgba8Uint, {1, 2, 3, 4}, {1, 2, 3, 4}},
            {webgl::AccelFormat::R8Uint, {42, 0, 0, 0}, {42, 0, 0, 1}},
            {webgl::AccelFormat::R16G16Sint, {-30000, 30000, 0, 0}, {static_cast<uint32_t>(-30000), 30000, 0, 1}},
            {webgl::AccelFormat::R32Uint, {123456, 0, 0, 0}, {123456, 0, 0, 1}},
            {webgl::AccelFormat::R10G10B10A2Uint, {1023, 512, 7, 3}, {1023, 512, 7, 3}},
            {webgl::AccelFormat::Rgba8Snorm, {-1.0f, 0.0f, 1.0f, snorm8}, {0xBF800000u, 0, 0x3F800000u, fbits(snorm8)}},
        };
        for (const ClearCase& c : clears) {
          const uint32_t image = acc.create_image(2, 2, c.format, 1);
          CHECK(image != 0);
          if (!image) continue;
          webgl::AccelAttachments att;
          att.colors[0] = image;
          att.color_count = 1;
          CHECK(acc.clear_images(att, true, c.rgba, false, 1.0f));
          uint8_t back[2 * 2 * 16] = {};
          CHECK(acc.read_image(image, ByteView(back, sizeof back)));
          uint8_t want[16] = {};
          for (uint32_t k = 0; k < 4; ++k) put32(want + k * 4, c.lanes[k]);
          CHECK(memcmp(back, want, sizeof want) == 0);
          for (uint32_t t = 1; t < 4; ++t) CHECK(memcmp(back + t * 16, want, sizeof want) == 0);
          acc.destroy_texture(image);
        }
      }

      // Float texture handle and writing through write_texture_float.
      if (l.float_textures) {
        const uint32_t ft = acc.create_texture_float(2, 2);
        CHECK(ft != 0);
        if (ft) {
          float values[2 * 2 * 4];
          for (uint32_t i = 0; i < 16; ++i) values[i] = static_cast<float>(i) * 0.5f;
          CHECK(acc.write_texture_float(ft, ConstByteView(reinterpret_cast<const uint8_t*>(values), sizeof values)));
          acc.destroy_texture(ft);
        }
      }

      // Layered textures and mipmapped/layered sampled textures.
      if (l.layered_textures) {
        for (webgl::AccelKind kind : {webgl::AccelKind::Cube, webgl::AccelKind::Array, webgl::AccelKind::Volume}) {
          const uint32_t layers = kind == webgl::AccelKind::Cube ? 6 : 3;
          const uint32_t t = acc.create_layered(4, 4, layers, kind);
          CHECK(t != 0);
          if (t) {
            uint8_t rgba[4 * 4 * 4];
            for (uint32_t i = 0; i < sizeof rgba; ++i) rgba[i] = static_cast<uint8_t>(i + static_cast<uint32_t>(kind) * 17);
            CHECK(acc.write_layer(t, layers - 1, ConstByteView(rgba, sizeof rgba)));
            acc.destroy_texture(t);
          }
        }
      }
      if (l.texture_levels) {
        webgl::AccelTextureDesc desc;
        desc.w = 4;
        desc.h = 4;
        desc.layers = 2;
        desc.levels = 2;
        desc.kind = webgl::AccelKind::Array;
        desc.format = webgl::AccelFormat::Rgba8;
        const uint32_t t = acc.create_texture_levels(desc);
        CHECK(t != 0);
        if (t) {
          uint8_t level0[4 * 4 * 4], level1[2 * 2 * 4];
          for (uint32_t i = 0; i < sizeof level0; ++i) level0[i] = static_cast<uint8_t>(i * 3);
          for (uint32_t i = 0; i < sizeof level1; ++i) level1[i] = static_cast<uint8_t>(i * 5);
          CHECK(acc.write_level(t, 0, 1, ConstByteView(level0, sizeof level0)));
          CHECK(acc.write_level(t, 1, 0, ConstByteView(level1, sizeof level1)));
          CHECK(acc.write_level(t, 1, 1, ConstByteView(level1, sizeof level1)));
          acc.destroy_texture(t);
        }
      }

      // GL conformance: each scene draws once on this accelerator and once on the CPU rasterizer and must agree.
      struct Seen {
        int scenes = 0, not_taken = 0;
        const char* quads_why = nullptr;
        const char* eval_alone_why = nullptr;
        const char* barrier_why = nullptr;
        const char* arrays_why = nullptr;
        const char* patch_each_why = nullptr;
        const char* tess_geometry_why = nullptr;
        const char* polygon_offset_why = nullptr;
        const char* fragment_depth_why = nullptr;
        const char* mixed_why = nullptr;
        const char* gap_why = nullptr;
        const char* fragcolor_why = nullptr;
        const char* eight_why = nullptr;
      } seen;
      const uint32_t wrong = webgl::run_accel_conformance(a, acc, [](void* c, const webgl::AccelSceneResult& r) {
        Seen* s = static_cast<Seen*>(c);
        ++s->scenes;
        if (r.verdict == webgl::AccelVerdict::Differs) {
          printf("FAILED scene \"%s\": differs in %u channels, first at (%u, %u) channel %u: cpu %u, device %u; %u pixels drawn\n", r.name, r.bad_channels, r.first_x,
                 r.first_y, r.first_channel, r.cpu_value, r.device_value, r.drawn_pixels);
          ++g_failed;
        } else if (r.verdict == webgl::AccelVerdict::Broken) {
          printf("FAILED scene \"%s\": failed (%s)\n", r.name, r.why ? r.why : "-");
          ++g_failed;
        } else if (r.verdict == webgl::AccelVerdict::NotTaken) {
          ++s->not_taken;
          printf("note: scene \"%s\" stayed on the CPU (%s)\n", r.name, r.why ? r.why : "-");
          if (strstr(r.name, "tessellation: quads, odd spacing")) s->quads_why = r.why;
          if (strstr(r.name, "tessellation: an evaluation stage alone")) s->eval_alone_why = r.why;
          if (strstr(r.name, "tessellation: outputs read across barrier")) s->barrier_why = r.why;
          if (strstr(r.name, "tessellation: arrays per control point")) s->arrays_why = r.why;
          if (strstr(r.name, "tessellation: levels and a patch vector written by each invocation")) s->patch_each_why = r.why;
          if (strstr(r.name, "tessellation and geometry together")) s->tess_geometry_why = r.why;
          if (strcmp(r.name, "polygon offset") == 0) s->polygon_offset_why = r.why;
          if (strcmp(r.name, "gl_FragDepth with a depth test") == 0) s->fragment_depth_why = r.why;
          if (strcmp(r.name, "two draw buffers, one of floats, sampled by the next draw") == 0) s->mixed_why = r.why;
          if (strcmp(r.name, "two draw buffers with leading and interior gaps, sampled by the next draw") == 0) s->gap_why = r.why;
          if (strcmp(r.name, "gl_FragColor into two draw buffers") == 0) s->fragcolor_why = r.why;
          if (strcmp(r.name, "eight draw buffers, each sampled by the next draw") == 0) s->eight_why = r.why;
        }
      }, &seen);
      CHECK(wrong == 0);
      CHECK(seen.scenes == static_cast<int>(webgl::accel_scene_count()));
      CHECK(seen.quads_why && strcmp(seen.quads_why, "patch outputs written by control shader invocations are not supported") == 0);
      CHECK(seen.eval_alone_why && strcmp(seen.eval_alone_why, "patch outputs written by control shader invocations are not supported") == 0);
      CHECK(seen.barrier_why && strcmp(seen.barrier_why, "patch outputs written by control shader invocations are not supported") == 0);
      CHECK(seen.arrays_why && strcmp(seen.arrays_why, "a control shader reading output registers across invocations after barrier() is not supported") == 0);
      CHECK(seen.patch_each_why && strcmp(seen.patch_each_why, "patch outputs written by control shader invocations are not supported") == 0);
      CHECK(seen.tess_geometry_why && strcmp(seen.tess_geometry_why, "geometry after tessellation is not supported by the device") == 0);
      CHECK(seen.polygon_offset_why == nullptr);
      CHECK(seen.fragment_depth_why == nullptr);
      CHECK(seen.mixed_why == nullptr);
      CHECK(seen.gap_why == nullptr);
      CHECK(seen.fragcolor_why == nullptr);
      CHECK(seen.eight_why == nullptr);
      printf("DxgAccelerator: %d conformance scene(s), %d on the CPU, %u wrong\n", seen.scenes, seen.not_taken, wrong);
      CHECK(webgl::accelerator() == nullptr);
    }
  }
  CHECK(a.live == 0);
}

uint32_t make_program(webgl::GlContext& gl, const char* vs, const char* fs) {
  const uint32_t v = gl.create_shader(0x8B31), f = gl.create_shader(0x8B30), p = gl.create_program();
  gl.shader_source(v, vs);
  gl.compile_shader(v);
  gl.shader_source(f, fs);
  gl.compile_shader(f);
  gl.attach_shader(p, v);
  gl.attach_shader(p, f);
  gl.link_program(p);
  return p;
}

uint32_t pixel(webgl::GlContext& gl, int x, int y) {
  uint8_t px[4] = {};
  gl.read_pixels(x, y, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
  return (uint32_t{px[3]} << 24) | (uint32_t{px[0]} << 16) | (uint32_t{px[1]} << 8) | px[2];
}

// Hull shader gaps: the exact translator reason reaches the fallback log and the device log, and a refusal on the CPU-renderer adapter does not switch again.
void test_hull_refusal_logging() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6), screen2(8, 6);
    graphics::SoftwareDevice software(a, &screen);
    graphics::SoftwareDevice cpu_device(a, &screen2);
    FrontDevice front(software);
    front.feature_mask = 0xFFFFFFFFu;
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t hw_index = kernel.add_adapter(front, cfg);
    AdapterConfig cpu_cfg;
    cpu_cfg.local_memory_budget = 64ull << 20;
    cpu_cfg.display = &screen2;
    const uint32_t cpu_index = kernel.add_adapter(cpu_device, cpu_cfg);
    CHECK(hw_index != dxgk::kInvalidIndex && cpu_index != dxgk::kInvalidIndex);
    if (hw_index == dxgk::kInvalidIndex || cpu_index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, hw_index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      webgl::set_fallback_log(&note_fallback);
      webgl::set_accelerator_log(&note_accel_log);
      g_fallback_pid = 0;
      g_fallback_why = nullptr;
      g_accel_why = nullptr;
      g_accel_stage = 0;
      g_accel_line = 0;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 64, 64, attrs);
        CHECK(gl.valid());
        gl.desktop.active = true;
        const char* vs = "#version 400 core\nin vec2 pos; in vec4 col; out vec4 v;\nvoid main(){ v = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 400 core\nin vec4 g; out vec4 o;\nvoid main(){ o = g; }\n";
        const char* tcs = "#version 400 core\nlayout(vertices = 3) out;\nin vec4 v[]; out vec4 tv[]; patch out vec4 pc;\n"
                          "void main(){ gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; tv[gl_InvocationID] = v[gl_InvocationID];\n"
                          "  pc = v[gl_InvocationID];\n"
                          "  gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 2.0; }\n";
        const char* tes = "#version 400 core\nlayout(triangles, equal_spacing, cw) in;\nin vec4 tv[]; patch in vec4 pc; out vec4 g;\n"
                          "void main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = tv[0] + pc; }\n";
        const uint32_t prog = gl.create_program();
        const struct { uint32_t type; const char* source; } stages[5] = {{0x8B31, vs}, {0x8B30, fs}, {0x8DD9, nullptr}, {0x8E88, tcs}, {0x8E87, tes}};
        for (const auto& st : stages) {
          if (!st.source) continue;
          const uint32_t s = gl.create_shader(st.type);
          gl.shader_source(s, st.source);
          gl.compile_shader(s);
          gl.attach_shader(prog, s);
        }
        gl.link_program(prog);
        double linked = 0;
        gl.program_status(prog, 0x8B82, &linked);
        CHECK(linked != 0);
        gl.use_program(prog);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        const float verts[] = {-1, -1, 1, 0, 0, 1, -1, 0, 1, 0, 1, 1, 0, 0, 1,
                               -1, -1, 1, 0, 0, 1, 1, 0, 0, 1, -1, 1, 0, 1, 0};
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
        gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
        gl.desktop.patch_vertices = 3;
        gl.draw_arrays(0xE, 0, 6, 1);
        CHECK(gl.get_error() == 0);
        const char* expected = "patch outputs written by control shader invocations are not supported";
        CHECK(g_fallback_pid != 0 && g_fallback_why != nullptr && strcmp(g_fallback_why, expected) == 0);
        CHECK(g_accel_why != nullptr && strcmp(g_accel_why, expected) == 0 && g_accel_stage == 3 && g_accel_line == 0);
        CHECK(acc.fallback_reason() != nullptr && strcmp(acc.fallback_reason(), expected) == 0);
        gl.desktop.active = false;
      }
      webgl::set_fallback_log(nullptr);
      webgl::set_accelerator_log(nullptr);
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Phase 5: GL buffer objects are device allocations; a draw binds them in place and records into the context's stream (no CPU vertex assembly).
void test_resident_streams() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      CHECK(acc.limits().resident_buffers);
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, false, 64, 64, attrs);
        CHECK(gl.valid());
        const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; void main() { vcol = col; gl_Position = vec4(pos, 0.0, 1.0); }";
        const char* fs = "precision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(vcol, 1.0); }";
        const uint32_t prog = make_program(gl, vs, fs);
        double linked = 0;
        gl.program_status(prog, 0x8B82, &linked);
        CHECK(linked != 0);
        gl.use_program(prog);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        const float verts[] = {-1, -1, 1, 0, 0, 1, -1, 1, 0, 0, -1, 1, 1, 0, 0};
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
        CHECK(pl >= 0 && cl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
        gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
        gl.draw_arrays(4, 0, 3, 1);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws > 0);
        CHECK(gl.hardware_stats().vertex_layouts == 0);      // (no CPU assembly: drawn from the resident GL buffer)
        CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);
        CHECK(pixel(gl, 55, 55) == 0xFF000000u);
        // Buffer update: new bytes are written to the allocation before the next draw.
        const float red[] = {-1, -1, 0, 1, 0, 1, -1, 0, 1, 0, -1, 1, 0, 1, 0};
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(red), sizeof red), 0, 0x88E4);
        gl.draw_arrays(4, 0, 3, 1);
        CHECK(gl.get_error() == 0);
        CHECK(pixel(gl, 10, 10) == 0xFF00FF00u);      // (the update reached the device allocation)
        CHECK(pixel(gl, 2, 60) == 0xFF00FF00u);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Phase 5: default framebuffer images are named allocations (front/back colour, depth-stencil, accumulation) on their surface target; sync objects are dxgk fences;
// a GL context bound to the transport's dxgk process/device/context records into that device and context, and deleted objects are released through dxgk so queued work finishes.
void test_surface_fence_and_binding() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      webgl::AccelSurfaceDesc desc;
      desc.width = 8;
      desc.height = 6;
      desc.double_buffered = true;
      desc.depth = desc.stencil = desc.accum = true;
      const uint32_t surface = acc.create_surface(desc);
      CHECK(surface != 0);
      const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
      uint8_t px[8 * 6 * 4] = {};
      CHECK(acc.clear(surface, true, red, true, 1));
      const bool read1 = acc.read_color(surface, ByteView(px, sizeof px));
      CHECK(read1);
      if (!read1) printf("surface read_color failed: %s\n", acc.last_failure() ? acc.last_failure() : "no failure recorded");
      CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);
      acc.swap_surface(surface);
      CHECK(acc.clear(surface, true, green, true, 1));
      CHECK(acc.read_color(surface, ByteView(px, sizeof px)));
      CHECK(px[0] == 0 && px[1] == 255);
      // dxgk sync object: signalled after the recorded stream, queried and waited through dxgk.
      const uint32_t fence = acc.create_fence();
      CHECK(fence != 0);
      uint64_t value = 1;
      CHECK(acc.query_fence(fence, &value) && value == 0);
      CHECK(acc.signal_fence(fence));
      CHECK(acc.wait_fence(fence, 1000000000ull));
      value = 0;
      CHECK(acc.query_fence(fence, &value) && value >= 1);
      const uint32_t fence2 = acc.create_fence();
      CHECK(fence2 != 0);
      CHECK(acc.signal_fence(fence2));
      CHECK(acc.wait_fence_gpu(fence2));
      acc.destroy_fence(fence2);
      acc.destroy_fence(fence);
      // Transport context: the bound view records into that process's dxgk device and context; targets stay on their owner.
      const dxgk::ProcessId pid = 100;
      CHECK(kernel.open_process(pid) == dxgk::status::kSuccess);
      dxgk::Handle adapter = 0, transport_device = 0, transport_context = 0;
      CHECK(kernel.open_adapter_from_index(pid, index, &adapter) == dxgk::status::kSuccess);
      CHECK(kernel.create_device(pid, adapter, &transport_device) == dxgk::status::kSuccess);
      CHECK(kernel.create_context(pid, transport_device, dxgk::ContextPriority::Normal, &transport_context) == dxgk::status::kSuccess);
      webgl::IAccelerator* bound = acc.bind_transport_context(pid, transport_device, transport_context);
      CHECK(bound != nullptr);
      if (bound) {
        CHECK(bound->same_device(bound));
        CHECK(!bound->same_device(&acc));
        CHECK(!acc.same_device(bound));
        const uint32_t bound_surface = bound->create_surface(desc);
        CHECK(bound_surface != 0);
        CHECK(!acc.clear(bound_surface, true, red, false, 0));
        CHECK(bound->clear(bound_surface, true, green, false, 0));
        CHECK(bound->read_color(bound_surface, ByteView(px, sizeof px)));
        CHECK(px[0] == 0 && px[1] == 255);
        bound->destroy_surface(bound_surface);
      }
      acc.destroy_surface(surface);
      acc.release_process(pid);
      kernel.close_process(pid);      // (a second close is harmless)
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, false, 64, 64, attrs);
        CHECK(gl.valid());
        const char* vs = "attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }";
        const char* fs = "precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }";
        const uint32_t prog = make_program(gl, vs, fs);
        double linked = 0;
        gl.program_status(prog, 0x8B82, &linked);
        CHECK(linked != 0);
        gl.use_program(prog);
        const float verts[] = {-1, -1, 1, -1, -1, 1};
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(prog, "pos");
        CHECK(pl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
        // A query's end signals its dxgk fence: its result is available once the fence is signalled and waited on.
        const uint32_t q = gl.create_query();
        CHECK(q != 0);
        gl.begin_query(0x8914, q);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        gl.end_query(0x8914);
        uint64_t available = 0, result = 0;
        CHECK(gl.query_result(q, 0x8867, &available));
        CHECK(gl.query_result(q, 0x8866, &result));
        CHECK(gl.query_result(q, 0x8867, &available) && available == 1);
        gl.delete_object('q', q);
        gl.draw_arrays(4, 0, 3, 1);
        // A deleted object's device handles are released through dxgk; the queued draw still finishes.
        gl.delete_object('b', vb);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws > 0);
        CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

struct PresentCall {
  int calls = 0;
  uint64_t pid = 0, window = 0;
  uint32_t source = 0, fence = 0;
};
static PresentCall g_present_call;
static bool record_present(uint64_t pid, uint64_t window, uint32_t source, uint32_t fence) {
  ++g_present_call.calls;
  g_present_call.pid = pid;
  g_present_call.window = window;
  g_present_call.source = source;
  g_present_call.fence = fence;
  return true;
}
static bool accept_present(uint64_t, uint64_t, uint32_t, uint32_t) { return true; }

// Phase 6: surface buffers are the named front/back allocations with a swap fence; present copies the front on the device into a shared picture, raises the
// picture fence and hands the window system (pid, window, picture allocation, fence); the picture is exportable and holds the front image; a window that refuses
// the picture leaves the front readable.
void test_presentation() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      webgl::AccelSurfaceDesc desc;
      desc.width = 8;
      desc.height = 6;
      desc.double_buffered = true;
      desc.depth = true;
      const uint32_t surface = acc.create_surface(desc);
      CHECK(surface != 0);
      webgl::AccelSurfaceBuffers b0, b1;
      CHECK(acc.surface_buffers(surface, &b0) && b0.front && b0.back && b0.front != b0.back && b0.fence);
      CHECK(b0.width == 8 && b0.height == 6 && b0.format == static_cast<uint32_t>(dxgk::Format::A8R8G8B8));
      const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
      CHECK(acc.clear(surface, true, red, true, 1));
      acc.swap_surface(surface);
      CHECK(acc.surface_buffers(surface, &b1) && b1.front == b0.back && b1.back == b0.front && b1.fence == b0.fence);
      // present: on the device into a shared picture, fence raised, window callback given the picture and fence
      g_present_call = PresentCall();
      webgl::set_window_picture_present(&record_present);
      CHECK(acc.present_surface(surface, 0x1234));
      CHECK(g_present_call.calls == 1 && g_present_call.window == 0x1234 && g_present_call.source && g_present_call.fence);
      const dxgk::ProcessId pid = static_cast<dxgk::ProcessId>(g_present_call.pid);
      CHECK(pid != 0);
      SharedPointer<dxgk::ExportedAllocation> exported;
      CHECK(kernel.export_allocation(pid, g_present_call.source, &exported) == dxgk::status::kSuccess && exported);
      SharedPointer<dxgk::ExportedSync> exported_sync;
      CHECK(kernel.export_sync(pid, g_present_call.fence, &exported_sync) == dxgk::status::kSuccess && exported_sync);
      uint64_t fence_value = 0;
      CHECK(kernel.query_sync(pid, g_present_call.fence, &fence_value) == dxgk::status::kSuccess && fence_value >= 1);
      // picture holds the red front image (B, G, R, A bytes in the allocation)
      dxgk::LockResult lr;
      if (kernel.lock(pid, g_present_call.source, dxgk::kLockReadOnly, 0, &lr) == dxgk::status::kSuccess) {
        CHECK(lr.data.size() >= 8 * 6 * 4 && lr.data[0] == 0 && lr.data[1] == 0 && lr.data[2] == 255 && lr.data[3] == 255);
        CHECK(kernel.unlock(pid, g_present_call.source) == dxgk::status::kSuccess);
      } else {
        CHECK(false);
      }
      // the next frame (green) uses the same picture allocation and fence
      const uint32_t picture = g_present_call.source, picture_fence = g_present_call.fence;
      CHECK(acc.clear(surface, true, green, true, 1));
      acc.swap_surface(surface);
      CHECK(acc.present_surface(surface, 0x1234));
      CHECK(g_present_call.calls == 2 && g_present_call.source == picture && g_present_call.fence == picture_fence);
      uint64_t fence_value2 = 0;
      CHECK(kernel.query_sync(pid, picture_fence, &fence_value2) == dxgk::status::kSuccess && fence_value2 >= fence_value + 1);
      if (kernel.lock(pid, picture, dxgk::kLockReadOnly, 0, &lr) == dxgk::status::kSuccess) {
        CHECK(lr.data.size() >= 8 * 6 * 4 && lr.data[0] == 0 && lr.data[1] == 255 && lr.data[2] == 0 && lr.data[3] == 255);
        CHECK(kernel.unlock(pid, picture) == dxgk::status::kSuccess);
      } else {
        CHECK(false);
      }
      // read_front returns the displayed front image (rows as read_color; RGBA bytes)
      uint8_t front[8 * 6 * 4] = {};
      CHECK(acc.read_front(surface, ByteView(front, sizeof front)));
      CHECK(front[0] == 0 && front[1] == 255 && front[2] == 0 && front[3] == 255);
      // a window that takes no picture: present_surface is false; the front stays available
      g_present_call.calls = 0;
      webgl::set_window_picture_present([](uint64_t, uint64_t, uint32_t, uint32_t) { return false; });
      CHECK(!acc.present_surface(surface, 0x1234) && g_present_call.calls == 0);
      CHECK(acc.read_front(surface, ByteView(front, sizeof front)) && front[1] == 255);
      // single-buffered surface: present_surface copies the drawn front without a swap
      webgl::AccelSurfaceDesc single;
      single.width = 4;
      single.height = 4;
      single.double_buffered = false;
      const uint32_t one = acc.create_surface(single);
      CHECK(one != 0);
      CHECK(acc.clear(one, true, blue, false, 0));
      g_present_call = PresentCall();
      webgl::set_window_picture_present(&record_present);
      CHECK(acc.present_surface(one, 0x55));
      CHECK(g_present_call.calls == 1 && g_present_call.window == 0x55 && g_present_call.source);
      webgl::AccelSurfaceBuffers sb;
      CHECK(acc.surface_buffers(one, &sb) && sb.front == sb.back && sb.width == 4 && sb.height == 4);
      acc.destroy_surface(one);
      acc.destroy_surface(surface);
      webgl::set_window_picture_present(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Integer and signed-normalised texture formats on the device: sampling (texelFetch and texture()), integer render targets with integer
// fragment outputs, and signed-normalised render targets. Every draw and clear must stay on the device.
void test_integer_and_snorm_formats() {
  HostAllocator a;
  {
    FakeScreen screen(16, 16);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;       // (no adapter: nothing else to check)
      const webgl::AccelLimits l = acc.limits();
      CHECK(l.integer_images && l.integer_textures && l.snorm_images && l.snorm_textures && l.single_channel_formats);
      if (!l.integer_images || !l.integer_textures || !l.snorm_images || !l.snorm_textures || !l.single_channel_formats) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 16, 16, attrs);
        CHECK(gl.valid());
        if (!gl.valid()) return;
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
        const auto bind_program = [&](const char* fs) {
          const uint32_t p = make_program(gl, vs, fs);
          double linked = 0;
          gl.program_status(p, 0x8B82, &linked);
          CHECK(linked != 0);
          gl.use_program(p);
          const uint32_t vb = gl.create_buffer();
          gl.bind_buffer(0x8892, vb);
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(quad), sizeof quad), 0, 0x88E4);
          const int32_t loc = gl.get_attrib_location(p, "pos");
          CHECK(loc >= 0);
          if (loc >= 0) {
            gl.enable_vertex_attrib(static_cast<uint32_t>(loc), true);
            gl.vertex_attrib_pointer(static_cast<uint32_t>(loc), 2, 0x1406, false, 8, 0, false);
          }
          return p;
        };
        const auto draw = [&]() { gl.draw_arrays(5, 0, 4, 1); };
        const auto make_fbo = [&](uint32_t tex) -> uint32_t {
          const uint32_t fbo = gl.create_framebuffer();
          gl.bind_framebuffer(0x8D40, fbo);
          gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, tex, 0, 0);
          const uint32_t b = 0x8CE0;
          gl.draw_buffers(ArrayView<const uint32_t>(&b, 1));
          CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
          gl.viewport(0, 0, 4, 4);
          return fbo;
        };
        const auto read_float = [&](float out[4]) { gl.read_pixels(0, 0, 1, 1, 0x1908, 0x1406, ByteView(reinterpret_cast<uint8_t*>(out), 16)); };
        const auto read_uint8 = [&](uint8_t out[4]) { gl.read_pixels(0, 0, 1, 1, 0x8D99, 0x1401, ByteView(out, 4)); };
        const auto read_sint8 = [&](int8_t out[4]) { gl.read_pixels(0, 0, 1, 1, 0x8D99, 0x1400, ByteView(reinterpret_cast<uint8_t*>(out), 4)); };

        // Integer textures sampled to the default framebuffer (texelFetch) and to a float render target (texture()).
        gl.viewport(0, 0, 16, 16);
        const uint32_t uint_tex = gl.create_texture();
        gl.bind_texture(0x0DE1, uint_tex);
        const uint8_t uint_data[16] = {1, 2, 3, 255, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120};
        gl.tex_image(0x0DE1, 0, 0x8D7C, 2, 2, 1, 0, 0x8D99, 0x1401, ConstByteView(uint_data, sizeof uint_data), true, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        bind_program("#version 150\nuniform usampler2D t; out vec4 o; void main(){ uvec4 v = texelFetch(t, ivec2(0, 0), 0);"
                     " o = vec4(float(v.x) / 255.0, float(v.y) / 255.0, float(v.z) / 255.0, 1.0); }\n");
        draw();
        uint8_t px[4] = {};
        gl.read_pixels(0, 8, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
        CHECK(px[0] == 1 && px[1] == 2 && px[2] == 3 && px[3] == 255);

        const uint32_t float_tex = gl.create_texture();
        gl.bind_texture(0x0DE1, float_tex);
        gl.tex_image(0x0DE1, 0, 0x8814, 4, 4, 1, 0, 0x1908, 0x1406, ConstByteView(), false, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        const uint32_t float_fbo = make_fbo(float_tex);
        gl.active_texture(0x84C0);
        gl.bind_texture(0x0DE1, uint_tex);
        bind_program("#version 150\nuniform usampler2D t; out vec4 o; void main(){ uvec4 v = texture(t, vec2(0.25, 0.25)); o = vec4(v); }\n");
        draw();
        float got[4] = {};
        read_float(got);
        CHECK(got[0] == 1.0f && got[1] == 2.0f && got[2] == 3.0f && got[3] == 255.0f);

        // Signed integer texture sampling.
        const uint32_t sint_tex = gl.create_texture();
        gl.bind_texture(0x0DE1, sint_tex);
        const int8_t sint_data[16] = {-5, 7, -100, 127, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        gl.tex_image(0x0DE1, 0, 0x8D8E, 2, 2, 1, 0, 0x8D99, 0x1400, ConstByteView(reinterpret_cast<const uint8_t*>(sint_data), sizeof sint_data), true, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        gl.bind_framebuffer(0x8D40, float_fbo);
        gl.viewport(0, 0, 4, 4);
        gl.active_texture(0x84C0);
        gl.bind_texture(0x0DE1, sint_tex);
        bind_program("#version 150\nuniform isampler2D t; out vec4 o; void main(){ ivec4 v = texelFetch(t, ivec2(0, 0), 0); o = vec4(v); }\n");
        draw();
        read_float(got);
        CHECK(got[0] == -5.0f && got[1] == 7.0f && got[2] == -100.0f && got[3] == 127.0f);

        // Signed-normalised texture sampling.
        const uint32_t snorm_tex = gl.create_texture();
        gl.bind_texture(0x0DE1, snorm_tex);
        const int8_t snorm_data[16] = {-127, 0, 127, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        gl.tex_image(0x0DE1, 0, 0x8F97, 2, 2, 1, 0, 0x1908, 0x1400, ConstByteView(reinterpret_cast<const uint8_t*>(snorm_data), sizeof snorm_data), true, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        gl.active_texture(0x84C0);
        gl.bind_texture(0x0DE1, snorm_tex);
        bind_program("#version 150\nuniform sampler2D t; out vec4 o; void main(){ o = texelFetch(t, ivec2(0, 0), 0); }\n");
        draw();
        read_float(got);
        CHECK(got[0] == -1.0f && got[1] == 0.0f && got[2] == 1.0f && got[3] == 64.0f / 127.0f);

        // Signed-normalised render target: clear and draw.
        const uint32_t snorm_target = gl.create_texture();
        gl.bind_texture(0x0DE1, snorm_target);
        gl.tex_image(0x0DE1, 0, 0x8F97, 4, 4, 1, 0, 0x1908, 0x1400, ConstByteView(), false, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        const uint32_t snorm_fbo = make_fbo(snorm_target);
        gl.clear_color(64.0f / 127.0f, -64.0f / 127.0f, 1.0f, -1.0f);
        gl.clear(0x4000);
        read_float(got);
        CHECK(fabsf(got[0] - 64.0f / 127.0f) < 1e-6f && fabsf(got[1] + 64.0f / 127.0f) < 1e-6f && got[2] == 1.0f && got[3] == -1.0f);
        bind_program("#version 150\nout vec4 o; void main(){ o = vec4(-64.0 / 127.0, 64.0 / 127.0, 0.0, 1.0); }\n");
        draw();
        read_float(got);
        CHECK(fabsf(got[0] + 64.0f / 127.0f) < 1e-6f && fabsf(got[1] - 64.0f / 127.0f) < 1e-6f && got[2] == 0.0f && got[3] == 1.0f);

        // Unsigned integer render target: clear and a uint fragment output.
        const uint32_t uint_target = gl.create_texture();
        gl.bind_texture(0x0DE1, uint_target);
        gl.tex_image(0x0DE1, 0, 0x8D7C, 4, 4, 1, 0, 0x8D99, 0x1401, ConstByteView(), false, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        make_fbo(uint_target);
        gl.clear_color(17, 34, 51, 255);
        gl.clear(0x4000);
        read_uint8(px);
        CHECK(px[0] == 17 && px[1] == 34 && px[2] == 51 && px[3] == 255);
        bind_program("#version 150\nout uvec4 o; void main(){ o = uvec4(9u, 200u, 3u, 255u); }\n");
        draw();
        read_uint8(px);
        CHECK(px[0] == 9 && px[1] == 200 && px[2] == 3 && px[3] == 255);

        // Signed integer render target: clear and an int fragment output.
        const uint32_t sint_target = gl.create_texture();
        gl.bind_texture(0x0DE1, sint_target);
        gl.tex_image(0x0DE1, 0, 0x8D8E, 4, 4, 1, 0, 0x8D99, 0x1400, ConstByteView(), false, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        make_fbo(sint_target);
        gl.clear_color(-5, 7, -100, 127);
        gl.clear(0x4000);
        int8_t spx[4] = {};
        read_sint8(spx);
        CHECK(spx[0] == -5 && spx[1] == 7 && spx[2] == -100 && spx[3] == 127);
        bind_program("#version 150\nout ivec4 o; void main(){ o = ivec4(-1, 2, -3, 127); }\n");
        draw();
        read_sint8(spx);
        CHECK(spx[0] == -1 && spx[1] == 2 && spx[2] == -3 && spx[3] == 127);

        // R32Uint and R32Sint sampling and integer fragment outputs for the full 32-bit range: values above 2^24 and the top bit stay on the device.
        const auto read_uint32 = [&](uint32_t* out) { gl.read_pixels(0, 0, 1, 1, 0x8D94, 0x1405, ByteView(reinterpret_cast<uint8_t*>(out), 4)); };
        const auto read_int32 = [&](uint32_t* out) { gl.read_pixels(0, 0, 1, 1, 0x8D94, 0x1404, ByteView(reinterpret_cast<uint8_t*>(out), 4)); };
        const uint32_t wide_uint[16] = {0xFFFFFFFFu, 0x80000000u, 0x12345678u, 0xDEADBEEFu, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        const uint32_t wide_sint[16] = {0x80000000u, 0x7FFFFFFFu, 0xFFED2979u, 0xCAFEBABEu, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        {
          // Unsigned R32UI source sampled with texelFetch and texture(), written to an R32UI render target.
          const uint32_t src = gl.create_texture();
          gl.active_texture(0x84C0);
          gl.bind_texture(0x0DE1, src);
          gl.tex_image(0x0DE1, 0, 0x8236, 4, 4, 1, 0, 0x8D94, 0x1405, ConstByteView(reinterpret_cast<const uint8_t*>(wide_uint), sizeof wide_uint), true, false);
          gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
          gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
          const uint32_t dst = gl.create_texture();
          gl.bind_texture(0x0DE1, dst);
          gl.tex_image(0x0DE1, 0, 0x8236, 4, 4, 1, 0, 0x8D94, 0x1405, ConstByteView(), false, false);
          gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
          gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
          make_fbo(dst);
          gl.active_texture(0x84C0);
          gl.bind_texture(0x0DE1, src);
          bind_program("#version 150\nuniform usampler2D t; out uvec4 o; void main(){ uvec4 v = texelFetch(t, ivec2(0, 0), 0); o = v; }\n");
          draw();
          uint32_t got32 = 0;
          read_uint32(&got32);
          CHECK(got32 == 0xFFFFFFFFu);
          bind_program("#version 150\nuniform usampler2D t; out uvec4 o; void main(){ uvec4 v = texture(t, vec2(0.375, 0.125)); o = v; }\n");
          draw();
          read_uint32(&got32);
          CHECK(got32 == 0x80000000u);
          bind_program("#version 150\nuniform usampler2D t; out uvec4 o; void main(){ uvec4 v = texelFetch(t, ivec2(2, 0), 0); o = uvec4(v.x + 1u, v.x >> 24, 0u, 1u); }\n");
          draw();
          read_uint32(&got32);
          CHECK(got32 == 0x12345679u);
        }
        {
          // Signed R32SI source sampled with texelFetch and texture(), written to an R32SI render target.
          const uint32_t src = gl.create_texture();
          gl.active_texture(0x84C0);
          gl.bind_texture(0x0DE1, src);
          gl.tex_image(0x0DE1, 0, 0x8235, 4, 4, 1, 0, 0x8D94, 0x1404, ConstByteView(reinterpret_cast<const uint8_t*>(wide_sint), sizeof wide_sint), true, false);
          gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
          gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
          const uint32_t dst = gl.create_texture();
          gl.bind_texture(0x0DE1, dst);
          gl.tex_image(0x0DE1, 0, 0x8235, 4, 4, 1, 0, 0x8D94, 0x1404, ConstByteView(), false, false);
          gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
          gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
          make_fbo(dst);
          gl.active_texture(0x84C0);
          gl.bind_texture(0x0DE1, src);
          bind_program("#version 150\nuniform isampler2D t; out ivec4 o; void main(){ ivec4 v = texelFetch(t, ivec2(0, 0), 0); o = v; }\n");
          draw();
          uint32_t got32 = 0;
          read_int32(&got32);
          CHECK(got32 == 0x80000000u);
          bind_program("#version 150\nuniform isampler2D t; out ivec4 o; void main(){ ivec4 v = texture(t, vec2(0.375, 0.125)); o = v; }\n");
          draw();
          read_int32(&got32);
          CHECK(got32 == 0x7FFFFFFFu);
          bind_program("#version 150\nuniform isampler2D t; out ivec4 o; void main(){ ivec4 v = texelFetch(t, ivec2(2, 0), 0); o = ivec4(v.x / 2, -v.x, v.x % 1000, 1); }\n");
          draw();
          read_int32(&got32);
          CHECK(got32 == static_cast<uint32_t>(-1234567 / 2));
        }

        CHECK(gl.hardware_stats().gpu_draws > 0);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        CHECK(gl.get_error() == 0);
        gl.bind_framebuffer(0x8D40, 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// A multisampled framebuffer object through the GL context and the Dxg accelerator: per-sample coverage on the device, resolved back for the CPU.
void test_multisample_framebuffer() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      CHECK(acc.limits().multisample >= 4);
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 4, 4, attrs);
        gl.desktop.active = true;
        CHECK(gl.valid());
        const uint32_t ms = gl.create_texture(), fbo = gl.create_framebuffer();
        gl.bind_texture(0x9100, ms);
        gl.tex_storage_multisample(0x9100, 4, 0x8058, 4, 4, 1);
        CHECK(gl.get_error() == 0);
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x9100, ms, 0, 0);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        const uint32_t prog = make_program(gl, "#version 150\nin vec2 pos;\nvoid main() { gl_Position = vec4(pos, 0.0, 1.0); }\n",
                                           "#version 150\nout vec4 o;\nvoid main() { o = vec4(1.0, 0.0, 0.0, 1.0); }\n");
        CHECK(prog != 0);
        gl.use_program(prog);
        gl.viewport(0, 0, 4, 4);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        const float verts[] = {-1.0f, -1.0f, -0.25f, -1.0f, -0.25f, 1.0f, -1.0f, -1.0f, -0.25f, 1.0f, -1.0f, 1.0f};
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
        const int32_t pl = gl.get_attrib_location(prog, "pos");
        CHECK(pl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
        gl.draw_arrays(4, 0, 6, 1);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws > 0);
        gl.bind_framebuffer(0x8CA8, fbo);
        gl.bind_framebuffer(0x8CA9, 0);
        gl.bind_framebuffer(0x8D40, 0);
        gl.viewport(0, 0, 4, 4);
        gl.clear_color(0, 1, 0, 1);
        gl.clear(0x4000);
        gl.bind_framebuffer(0x8CA8, fbo);
        gl.bind_framebuffer(0x8CA9, 0);
        gl.blit_framebuffer(0, 0, 4, 4, 0, 0, 4, 4, 0x4000, 0x2600);
        CHECK(gl.get_error() == 0);
        gl.bind_framebuffer(0x8D40, 0);
        const auto read_pixel = [&](int x, int y, uint8_t* px) {
          gl.read_pixels(x, y, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
        };
        uint8_t inside[4] = {}, edge[4] = {}, outside[4] = {};
        read_pixel(0, 1, inside);
        read_pixel(1, 1, edge);
        read_pixel(2, 1, outside);
        CHECK(inside[0] == 255 && inside[1] == 0);
        CHECK(edge[0] > 60 && edge[0] < 200 && edge[1] == 0);
        CHECK(outside[0] == 0 && outside[1] == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// A multisampled framebuffer object with DEPTH24_STENCIL8 renderbuffers, with and without a colour attachment: clears and depth and stencil tests
// run on the device, and nothing falls back to the CPU.
void test_multisample_depth_stencil() {
  HostAllocator a;
  {
    FakeScreen screen(8, 8);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      CHECK(acc.limits().multisample >= 4);
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 8, 8, attrs);
        gl.desktop.active = true;
        CHECK(gl.valid());
        if (!gl.valid()) return;
        const uint32_t color_rb = gl.create_renderbuffer(), depth_rb = gl.create_renderbuffer(), fbo = gl.create_framebuffer();
        gl.bind_renderbuffer(color_rb);
        gl.renderbuffer_storage(0x8058, 8, 8, 4);      // RGBA8, 4x
        gl.bind_renderbuffer(depth_rb);
        gl.renderbuffer_storage(0x88F0, 8, 8, 4);      // DEPTH24_STENCIL8, 4x
        CHECK(gl.get_error() == 0);
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_renderbuffer(0x8D40, 0x8CE0, color_rb);
        gl.framebuffer_renderbuffer(0x8D40, 0x8D00, depth_rb);
        gl.framebuffer_renderbuffer(0x8D40, 0x8D20, depth_rb);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        CHECK(gl.framebuffer_samples(fbo) == 4);
        const char* vs = "#version 150\nin vec3 pos; in vec4 col; out vec4 vcol;\nvoid main(){ vcol = col; gl_Position = vec4(pos, 1.0); }\n";
        const char* fs = "#version 150\nin vec4 vcol; out vec4 o;\nvoid main(){ o = vcol; }\n";
        const uint32_t prog = make_program(gl, vs, fs);
        CHECK(prog != 0);
        gl.use_program(prog);
        const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
        CHECK(pl >= 0 && cl >= 0);
        if (pl < 0 || cl < 0) return;
        struct Vertex {
          float pos[3];
          float col[4];
        };
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 3, 0x1406, false, sizeof(Vertex), 0, false);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 4, 0x1406, false, sizeof(Vertex), 12, false);
        const auto draw = [&](const Vertex* v, uint32_t count) {
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), count * sizeof(Vertex)), 0, 0x88E4);
          gl.draw_arrays(4, 0, static_cast<int32_t>(count), 1);
        };
        const auto state = [&](uint32_t func, int32_t ref, uint32_t write_mask) {
          for (uint32_t face : {0x0404u, 0x0405u}) {
            gl.stencil_func_separate(face, func, ref, 0xFF);
            gl.stencil_op_separate(face, 0x1E00, 0x1E00, 0x1E01);      // KEEP, KEEP, REPLACE
            gl.stencil_mask_separate(face, write_mask);
          }
        };
        gl.viewport(0, 0, 8, 8);
        gl.clear_color(0, 0, 0, 1);
        gl.clear_depth(1.0f);
        gl.clear_stencil(0);
        gl.clear(0x4000 | 0x100 | 0x400);
        gl.enable(0x0B71, true);      // DEPTH_TEST
        gl.depth_func(0x0203);        // LEQUAL
        gl.depth_mask(true);
        gl.enable(0x0B90, true);      // STENCIL_TEST
        // Left half: red at depth 0.5, writes stencil 3.
        state(0x0207, 3, 0xFF);
        const Vertex left[] = {{-1, -1, 0.5f, 1, 0, 0, 1}, {0, -1, 0.5f, 1, 0, 0, 1}, {0, 1, 0.5f, 1, 0, 0, 1},
                               {-1, -1, 0.5f, 1, 0, 0, 1}, {0, 1, 0.5f, 1, 0, 0, 1}, {-1, 1, 0.5f, 1, 0, 0, 1}};
        draw(left, 6);
        // Whole target: blue at depth 0.25 where the stencil is 0 (the right half).
        state(0x0202, 0, 0);      // EQUAL, ref 0, no stencil writes
        const Vertex all[] = {{-1, -1, 0.25f, 0, 0, 1, 1}, {1, -1, 0.25f, 0, 0, 1, 1}, {1, 1, 0.25f, 0, 0, 1, 1},
                              {-1, -1, 0.25f, 0, 0, 1, 1}, {1, 1, 0.25f, 0, 0, 1, 1}, {-1, 1, 0.25f, 0, 0, 1, 1}};
        draw(all, 6);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws > 0);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        gl.bind_framebuffer(0x8CA8, fbo);
        gl.bind_framebuffer(0x8CA9, 0);
        gl.bind_framebuffer(0x8D40, 0);
        gl.viewport(0, 0, 8, 8);
        gl.clear_color(0, 1, 0, 1);
        gl.clear(0x4000);
        gl.bind_framebuffer(0x8CA8, fbo);
        gl.bind_framebuffer(0x8CA9, 0);
        gl.blit_framebuffer(0, 0, 8, 8, 0, 0, 8, 8, 0x4000, 0x2600);
        CHECK(gl.get_error() == 0);
        gl.bind_framebuffer(0x8D40, 0);
        uint8_t left_px[4] = {}, right_px[4] = {};
        gl.read_pixels(1, 4, 1, 1, 0x1908, 0x1401, ByteView(left_px, 4));
        gl.read_pixels(6, 4, 1, 1, 0x1908, 0x1401, ByteView(right_px, 4));
        CHECK(left_px[0] == 255 && left_px[1] == 0 && left_px[2] == 0);
        CHECK(right_px[0] == 0 && right_px[1] == 0 && right_px[2] == 255);

        // A depth-stencil-only multisampled framebuffer: its clears and draws have no colour attachment and still stay on the device.
        const uint32_t depth_only = gl.create_framebuffer();
        gl.bind_framebuffer(0x8D40, depth_only);
        gl.framebuffer_renderbuffer(0x8D40, 0x8D00, depth_rb);
        gl.framebuffer_renderbuffer(0x8D40, 0x8D20, depth_rb);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        CHECK(gl.framebuffer_samples(depth_only) == 4);
        gl.viewport(0, 0, 8, 8);
        state(0x0207, 3, 0xFF);
        gl.clear(0x100 | 0x400);
        gl.desktop.per_buffer_masks = true;      // (a depth-only draw writes no colour)
        draw(left, 6);
        gl.desktop.per_buffer_masks = false;
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws > 0);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        // The depth and stencil the depth-only pass wrote on the device still decide this colour pass: left is kept out by the stencil, right passes.
        gl.framebuffer_renderbuffer(0x8D40, 0x8CE0, color_rb);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        gl.clear_color(1, 0, 0, 1);
        gl.clear(0x4000);
        state(0x0202, 0, 0);
        draw(all, 6);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        gl.bind_framebuffer(0x8CA8, depth_only);
        gl.bind_framebuffer(0x8CA9, 0);
        gl.bind_framebuffer(0x8D40, 0);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        gl.bind_framebuffer(0x8CA8, depth_only);
        gl.bind_framebuffer(0x8CA9, 0);
        gl.blit_framebuffer(0, 0, 8, 8, 0, 0, 8, 8, 0x4000, 0x2600);
        CHECK(gl.get_error() == 0);
        gl.bind_framebuffer(0x8D40, 0);
        uint8_t only_left[4] = {}, only_right[4] = {};
        gl.read_pixels(1, 4, 1, 1, 0x1908, 0x1401, ByteView(only_left, 4));
        gl.read_pixels(6, 4, 1, 1, 0x1908, 0x1401, ByteView(only_right, 4));
        CHECK(only_left[0] == 255 && only_left[1] == 0 && only_left[2] == 0);
        CHECK(only_right[0] == 0 && only_right[1] == 0 && only_right[2] == 255);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Depth and stencil transfers (AccelLimits::depth_transfer, stencil): CopyBufferImage's depth layouts carry the device's target and depth images both ways, and
// a device clear and draw leave the depth the CPU needs when a draw falls back to it.
void test_depth_stencil_transfer() {
  HostAllocator a;
  {
    FakeScreen screen(32, 32);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().depth_transfer && acc.limits().stencil);
      if (!acc.ok()) return;    // Direct transfers: a target's depth and stencil, and Depth / DepthStencil images.
      const uint32_t target = acc.create_target(4, 3);
      CHECK(target != 0);
      if (target) {
        float depth[12];
        for (uint32_t i = 0; i < 12; ++i) depth[i] = static_cast<float>(i + 1) / 13.0f;
        float got[12] = {};
        CHECK(acc.write_depth(target, ConstByteView(reinterpret_cast<const uint8_t*>(depth), sizeof depth)));
        CHECK(acc.read_depth(target, ByteView(reinterpret_cast<uint8_t*>(got), sizeof got)));
        for (uint32_t i = 0; i < 12; ++i) CHECK(got[i] == depth[i]);
        uint8_t stencil[12] = {}, got_stencil[12] = {};
        for (uint32_t i = 0; i < 12; ++i) stencil[i] = static_cast<uint8_t>(i * 19 + 3);
        CHECK(acc.write_stencil(target, ConstByteView(stencil, sizeof stencil)));
        CHECK(acc.read_stencil(target, ByteView(got_stencil, sizeof got_stencil)));
        for (uint32_t i = 0; i < 12; ++i) CHECK(got_stencil[i] == stencil[i]);
        // Device clears are read back too.
        const float none[4] = {0, 0, 0, 0};
        CHECK(acc.clear(target, false, none, true, 0.375f));
        CHECK(acc.clear_stencil(target, 91, 255));
        CHECK(acc.read_depth(target, ByteView(reinterpret_cast<uint8_t*>(got), sizeof got)));
        CHECK(acc.read_stencil(target, ByteView(got_stencil, sizeof got_stencil)));
        for (uint32_t i = 0; i < 12; ++i) CHECK(got[i] == 0.375f && got_stencil[i] == 91);
        CHECK(!acc.write_depth(target, ConstByteView(reinterpret_cast<const uint8_t*>(depth), 8)));
        CHECK(!acc.read_depth(target, ByteView(reinterpret_cast<uint8_t*>(got), 8)));
        acc.destroy_target(target);
      }
      const uint32_t dimg = acc.create_image(4, 3, webgl::AccelFormat::Depth, 1);
      CHECK(dimg != 0);
      if (dimg) {
        float depth[12];
        for (uint32_t i = 0; i < 12; ++i) depth[i] = static_cast<float>(i + 1) / 13.0f;
        float got[12] = {};
        CHECK(acc.write_image(dimg, 0, ConstByteView(reinterpret_cast<const uint8_t*>(depth), sizeof depth)));
        CHECK(acc.read_image(dimg, ByteView(reinterpret_cast<uint8_t*>(got), sizeof got)));
        for (uint32_t i = 0; i < 12; ++i) CHECK(got[i] == depth[i]);
        CHECK(!acc.write_image(dimg, 1, ConstByteView(reinterpret_cast<const uint8_t*>(depth), sizeof depth)));
        acc.destroy_texture(dimg);
      }
      const uint32_t dsimg = acc.create_image(4, 3, webgl::AccelFormat::DepthStencil, 1);
      CHECK(dsimg != 0);
      if (dsimg) {
        uint8_t pixels[12 * 8] = {}, got[12 * 8] = {};
        float expect_depth[12] = {};
        for (uint32_t i = 0; i < 12; ++i) {
          expect_depth[i] = static_cast<float>(i + 1) / 13.0f;
          memcpy(pixels + i * 8, &expect_depth[i], 4);
          const uint32_t s = (i * 19 + 3) & 255;
          memcpy(pixels + i * 8 + 4, &s, 4);
        }
        CHECK(acc.write_image(dsimg, 0, ConstByteView(pixels, sizeof pixels)));
        CHECK(acc.read_image(dsimg, ByteView(got, sizeof got)));
        for (uint32_t i = 0; i < 12; ++i) {
          float d = 0;
          uint32_t s = 0;
          memcpy(&d, got + i * 8, 4);
          memcpy(&s, got + i * 8 + 4, 4);
          CHECK(d == expect_depth[i] && s == ((i * 19 + 3) & 255));
          CHECK(got[i * 8 + 5] == 0 && got[i * 8 + 6] == 0 && got[i * 8 + 7] == 0);
        }
        acc.destroy_texture(dsimg);
      }

      // GL integration: a device clear and draw into a depth framebuffer, with CPU fallback draws before and after.
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 32, 32, attrs);
        CHECK(gl.valid());
        if (!gl.valid()) return;
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec3 pos; void main(){ gl_Position = vec4(pos, 1.0); }\n";
        const char* fs = "#version 150\nuniform vec4 color; out vec4 o;\nvoid main(){ o = color; }\n";
        const uint32_t prog = make_program(gl, vs, fs);
        CHECK(prog != 0);
        gl.use_program(prog);
        const int32_t pl = gl.get_attrib_location(prog, "pos");
        CHECK(pl >= 0);
        if (pl < 0) return;
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 3, 0x1406, false, 12, 0, false);
        const uint32_t tex = gl.create_texture();
        gl.bind_texture(0x0DE1, tex);
        gl.tex_storage(0x0DE1, 1, 0x8058, 32, 32, 1);   // RGBA8
        const uint32_t rb = gl.create_renderbuffer();
        gl.bind_renderbuffer(rb);
        gl.renderbuffer_storage(0x81A5, 32, 32, 0);      // DEPTH_COMPONENT16 (no stencil image: the CPU draws it)
        const uint32_t fbo = gl.create_framebuffer();
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, tex, 0, 0);
        gl.framebuffer_renderbuffer(0x8D40, 0x8D00, rb);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        const auto set_color = [&](float r, float g, float b) {
          const float color[4] = {r, g, b, 1.0f};
          gl.uniform(gl.get_uniform_location(prog, "color"), 'f', 1, 4, 1, reinterpret_cast<const uint32_t*>(color));
        };
        const auto draw_z = [&](float z) {
          struct V { float x, y, z; };
          const V quad[6] = {{
              -1, -1, z}, {1, -1, z}, {1, 1, z}, {-1, -1, z}, {1, 1, z}, {-1, 1, z}};
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(quad), sizeof quad), 0, 0x88E4);
          gl.draw_arrays(4, 0, 6, 1);
        };
        gl.viewport(0, 0, 32, 32);
        gl.clear_color(0, 0, 0, 1);
        gl.clear_depth(1.0f);
        gl.clear(0x4000 | 0x100);
        gl.enable(0x0B71, true);   // DEPTH_TEST
        gl.depth_func(0x0203);     // LEQUAL
        gl.depth_mask(true);
        gl.enable(0x0B90, true);   // STENCIL_TEST (no stencil image: the left CPU draw runs on the CPU)
        const uint64_t cpu0 = gl.hardware_stats().cpu_draws, gpu0 = gl.hardware_stats().gpu_draws;
        // CPU: red on the left half at depth 0.5.
        set_color(1, 0, 0);
        gl.viewport(0, 0, 16, 32);
        draw_z(0.0f);
        gl.enable(0x0B90, false);
        CHECK(gl.hardware_stats().cpu_draws == cpu0 + 1);
        // Device: green everywhere at depth 0.75, behind the CPU's red on the left.
        gl.viewport(0, 0, 32, 32);
        set_color(0, 1, 0);
        draw_z(0.5f);
        CHECK(gl.hardware_stats().gpu_draws == gpu0 + 1);
        // CPU again: blue at depth 0.875, behind both; the device's depth comes back first.
        set_color(0, 0, 1);
        gl.enable(0x0B90, true);
        draw_z(0.75f);
        gl.enable(0x0B90, false);
        CHECK(gl.hardware_stats().cpu_draws == cpu0 + 2);
        CHECK(gl.get_error() == 0);
        CHECK(pixel(gl, 8, 16) == 0xFFFF0000u);
        CHECK(pixel(gl, 24, 16) == 0xFF00FF00u);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Layered depth arrays (AccelLimits::layered_depth): a layer of a depth array is written/read, cleared and drawn on the device, and sampled as a 2D array
// shadow map. A device draw into one layer leaves the other layer as the CPU has it.
void test_layered_depth_arrays() {
  HostAllocator a;
  {
    FakeScreen screen(16, 16);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().layered_depth);
      if (!acc.ok()) return;
      // Direct layer transfers and a per-layer clear.
      const uint32_t dimg = acc.create_image_layers(4, 3, 3, webgl::AccelFormat::Depth);
      CHECK(dimg != 0);
      CHECK(acc.create_image_layers(4, 3, 3, webgl::AccelFormat::DepthStencil) == 0);
      CHECK(acc.create_image_layers(0, 3, 1, webgl::AccelFormat::Depth) == 0);
      if (dimg) {
        float layer[12] = {}, got[12] = {};
        for (uint32_t l = 0; l < 3; ++l) {
          for (uint32_t i = 0; i < 12; ++i) layer[i] = static_cast<float>(l * 3 + i + 1) / 20.0f;
          CHECK(acc.write_image_layer(dimg, l, ConstByteView(reinterpret_cast<const uint8_t*>(layer), sizeof layer)));
        }
        CHECK(!acc.write_image_layer(dimg, 3, ConstByteView(reinterpret_cast<const uint8_t*>(layer), sizeof layer)));
        CHECK(!acc.write_image_layer(dimg, 0, ConstByteView(reinterpret_cast<const uint8_t*>(layer), 8)));
        for (uint32_t l = 0; l < 3; ++l) {
          CHECK(acc.read_image_layer(dimg, l, ByteView(reinterpret_cast<uint8_t*>(got), sizeof got)));
          for (uint32_t i = 0; i < 12; ++i) CHECK(got[i] == static_cast<float>(l * 3 + i + 1) / 20.0f);
        }
        CHECK(!acc.read_image_layer(dimg, 3, ByteView(reinterpret_cast<uint8_t*>(got), sizeof got)));
        webgl::AccelAttachments att;
        att.depth = dimg;
        att.depth_layer = 1;
        CHECK(acc.clear_images(att, false, nullptr, true, 0.25f));
        att.depth_layer = 0;
        CHECK(acc.clear_images(att, false, nullptr, true, 0.75f));
        att.depth_layer = 3;
        CHECK(!acc.clear_images(att, false, nullptr, true, 0.25f));
        att.depth = 0;
        att.depth_layer = 1;
        CHECK(!acc.clear_images(att, false, nullptr, true, 0.25f));
        for (uint32_t l = 0; l < 3; ++l) {
          CHECK(acc.read_image_layer(dimg, l, ByteView(reinterpret_cast<uint8_t*>(got), sizeof got)));
          for (uint32_t i = 0; i < 12; ++i) {
            const float want = l == 0 ? 0.75f : l == 1 ? 0.25f : static_cast<float>(l * 3 + i + 1) / 20.0f;
            CHECK(got[i] == want);
          }
        }
        acc.destroy_texture(dimg);
      }

      // GL: draw into layer 1 of a depth array, compare both layers by a shadow sampler on the device, and keep the layer drawn on the device
      // when a later draw falls back to the CPU.
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 16, 16, attrs);
        CHECK(gl.valid());
        if (!gl.valid()) return;
        const char* depth_vs = "#version 300 es\nin vec3 pos; void main(){ gl_Position = vec4(pos, 1.0); }\n";
        const char* depth_fs = "#version 300 es\nprecision highp float; uniform vec4 color; out vec4 o;\nvoid main(){ o = color; }\n";
        const uint32_t depth_prog = make_program(gl, depth_vs, depth_fs);
        CHECK(depth_prog != 0);
        gl.use_program(depth_prog);
        const int32_t pl = gl.get_attrib_location(depth_prog, "pos");
        CHECK(pl >= 0);
        if (pl < 0) return;
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 3, 0x1406, false, 12, 0, false);
        const auto upload_quad = [&](float z) {
          struct V { float x, y, z; };
          const V quad[6] = {{
              -1, -1, z}, {1, -1, z}, {1, 1, z}, {-1, -1, z}, {1, 1, z}, {-1, 1, z}};
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(quad), sizeof quad), 0, 0x88E4);
        };
        const auto draw_z = [&](float z, float r, float g, float b) {
          gl.use_program(depth_prog);
          upload_quad(z);
          const float color[4] = {r, g, b, 1.0f};
          gl.uniform(gl.get_uniform_location(depth_prog, "color"), 'f', 1, 4, 1, reinterpret_cast<const uint32_t*>(color));
          gl.draw_arrays(4, 0, 6, 1);
        };
        const uint32_t color_tex = gl.create_texture();
        gl.bind_texture(0x0DE1, color_tex);
        gl.tex_storage(0x0DE1, 1, 0x8058, 16, 16, 1);
        const uint32_t maps = gl.create_texture();
        gl.active_texture(0x84C2);
        gl.bind_texture(0x8C1A, maps);
        ByteBuffer depths(gl.allocator());
        for (uint32_t layer = 0; layer < 2; ++layer)
          for (uint32_t i = 0; i < 16 * 16; ++i) {
            const float d = layer == 0 ? 0.25f : 1.0f;
            depths.put32(__builtin_bit_cast(uint32_t, d));
          }
        gl.tex_image(0x8C1A, 0, 0x8CAC, 16, 16, 2, 0, 0x1902, 0x1406, depths.view(), true, true);
        gl.tex_parameter(0x8C1A, 0x2801, 0x2601);
        gl.tex_parameter(0x8C1A, 0x2800, 0x2601);
        gl.tex_parameter(0x8C1A, 0x2802, 0x812F);
        gl.tex_parameter(0x8C1A, 0x2803, 0x812F);
        gl.tex_parameter(0x8C1A, 0x884C, 0x884E);      // COMPARE_REF_TO_TEXTURE
        gl.tex_parameter(0x8C1A, 0x884D, 0x0203);      // LEQUAL
        gl.active_texture(0x84C0);
        const uint32_t fbo = gl.create_framebuffer();
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, color_tex, 0, 0);
        gl.framebuffer_texture(0x8D40, 0x8D00, 0, maps, 0, 1);      // (layer 1)
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        gl.viewport(0, 0, 16, 16);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        gl.enable(0x0B71, true);   // DEPTH_TEST
        gl.depth_func(0x0203);     // LEQUAL
        gl.depth_mask(true);
        const uint64_t gpu0 = gl.hardware_stats().gpu_draws, cpu0 = gl.hardware_stats().cpu_draws;
        draw_z(0.0f, 0, 1, 0);      // (depth 0.5 in layer 1 on the device)
        CHECK(gl.hardware_stats().gpu_draws == gpu0 + 1);
        // A stencil test without a stencil image falls back to the CPU: it reads layer 1's device depth back first, so this blue at depth 0.875 is behind it.
        gl.enable(0x0B90, true);
        draw_z(0.75f, 0, 0, 1);
        gl.enable(0x0B90, false);
        CHECK(gl.hardware_stats().cpu_draws == cpu0 + 1);
        uint8_t px[4] = {};
        gl.read_pixels(8, 8, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
        CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0);

        // Sample both layers by a shadow sampler on the default framebuffer: layer 1's depth (0.5) passes reference 0.4, layer 0's (0.25) fails 0.9.
        gl.bind_framebuffer(0x8D40, 0);
        gl.enable(0x0B71, false);
        const char* sample_vs = "#version 300 es\nin vec3 pos; out vec2 uv; void main(){ uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }\n";
        const char* sample_fs = "#version 300 es\nprecision highp float; in vec2 uv; uniform highp sampler2DArrayShadow d; out vec4 o;\n"
                                "void main(){ o = vec4(texture(d, vec4(uv, 1.0, 0.4)), texture(d, vec4(uv, 0.0, 0.9)), 0.5, 1.0); }\n";
        const uint32_t sample_prog = make_program(gl, sample_vs, sample_fs);
        CHECK(sample_prog != 0);
        gl.use_program(sample_prog);
        const int32_t spl = gl.get_attrib_location(sample_prog, "pos");
        CHECK(spl >= 0);
        if (spl >= 0) {
          gl.enable_vertex_attrib(static_cast<uint32_t>(spl), true);
          gl.vertex_attrib_pointer(static_cast<uint32_t>(spl), 3, 0x1406, false, 12, 0, false);
          const int32_t su = gl.get_uniform_location(sample_prog, "d");
          const uint32_t unit = 2;
          gl.uniform(su, 'i', 1, 1, 1, &unit);
          upload_quad(0.0f);
          gl.draw_arrays(4, 0, 6, 1);
          gl.read_pixels(8, 8, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
          CHECK(gl.get_error() == 0);
          CHECK(gl.hardware_stats().gpu_draws >= gpu0 + 2);
          CHECK(px[0] > 240 && px[1] < 16 && px[2] > 120 && px[2] < 136);
        }

        // Layer 0 of the array: clear it, then draw into it on the device. The clear (0.75) lets the draw (0.5) pass depth test;
        // a shadow sampler then compares layer 0 against 0.4 (passes) and 0.6 (fails), and layer 1 against 0.6 (fails).
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_texture(0x8D40, 0x8D00, 0, maps, 0, 0);      // (layer 0)
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        gl.viewport(0, 0, 16, 16);
        gl.enable(0x0B71, true);
        gl.depth_func(0x0203);
        gl.depth_mask(true);
        const uint64_t clears0 = gl.hardware_stats().gpu_clears, gpu1 = gl.hardware_stats().gpu_draws, cpu1 = gl.hardware_stats().cpu_draws;
        gl.clear_depth(0.75f);
        gl.clear(0x100);
        CHECK(gl.hardware_stats().gpu_clears == clears0 + 1);
        draw_z(0.0f, 0, 1, 0);      // (depth 0.5 in layer 0 on the device)
        CHECK(gl.hardware_stats().gpu_draws == gpu1 + 1);
        CHECK(gl.hardware_stats().cpu_draws == cpu1);
        gl.bind_framebuffer(0x8D40, 0);
        gl.enable(0x0B71, false);
        const char* layer0_fs = "#version 300 es\nprecision highp float; in vec2 uv; uniform highp sampler2DArrayShadow d; out vec4 o;\n"
                                "void main(){ o = vec4(texture(d, vec4(uv, 0.0, 0.4)), texture(d, vec4(uv, 1.0, 0.6)), texture(d, vec4(uv, 0.0, 0.6)), 1.0); }\n";
        const uint32_t layer0_prog = make_program(gl, sample_vs, layer0_fs);
        CHECK(layer0_prog != 0);
        gl.use_program(layer0_prog);
        const int32_t l0p = gl.get_attrib_location(layer0_prog, "pos");
        CHECK(l0p >= 0);
        if (l0p >= 0) {
          gl.enable_vertex_attrib(static_cast<uint32_t>(l0p), true);
          gl.vertex_attrib_pointer(static_cast<uint32_t>(l0p), 3, 0x1406, false, 12, 0, false);
          const uint32_t unit = 2;
          gl.uniform(gl.get_uniform_location(layer0_prog, "d"), 'i', 1, 1, 1, &unit);
          upload_quad(0.0f);
          gl.draw_arrays(4, 0, 6, 1);
          gl.read_pixels(8, 8, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
          CHECK(gl.get_error() == 0);
          CHECK(gl.hardware_stats().gpu_draws == gpu1 + 2);
          CHECK(px[0] > 240 && px[1] < 16 && px[2] < 16);
        }
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Layered colour arrays (AccelLimits::layered_colors): a layer of a colour array is written/read, cleared and drawn on the device (single layer and a
// layered framebuffer object through gl_Layer), and sampled as a 2D array. Untouched layers stay as the CPU has them.
void test_layered_color_arrays() {
  HostAllocator a;
  {
    FakeScreen screen(16, 16);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok() && acc.limits().layered_colors);
      if (!acc.ok()) return;
      // Direct layer transfers, per-layer clears and a layered clear.
      const uint32_t cimg = acc.create_image_layers(4, 3, 3, webgl::AccelFormat::Rgba8);
      CHECK(cimg != 0);
      CHECK(acc.create_image_layers(4, 3, 3, webgl::AccelFormat::DepthStencil) == 0);
      CHECK(acc.create_image_layers(0, 3, 1, webgl::AccelFormat::Rgba8) == 0);
      if (cimg) {
        uint8_t layer[48] = {}, got[48] = {};
        for (uint32_t l = 0; l < 3; ++l) {
          for (uint32_t i = 0; i < 48; ++i) layer[i] = static_cast<uint8_t>(l * 50 + i);
          CHECK(acc.write_image_layer(cimg, l, ConstByteView(layer, sizeof layer)));
        }
        CHECK(!acc.write_image_layer(cimg, 3, ConstByteView(layer, sizeof layer)));
        CHECK(!acc.write_image_layer(cimg, 0, ConstByteView(layer, 8)));
        for (uint32_t l = 0; l < 3; ++l) {
          CHECK(acc.read_image_layer(cimg, l, ByteView(got, sizeof got)));
          for (uint32_t i = 0; i < 48; ++i) CHECK(got[i] == static_cast<uint8_t>(l * 50 + i));
        }
        CHECK(!acc.read_image_layer(cimg, 3, ByteView(got, sizeof got)));
        webgl::AccelAttachments att;
        att.colors[0] = cimg;
        att.color_count = 1;
        att.color_layers[0] = 1;
        const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
        CHECK(acc.clear_images(att, true, red, false, 0));
        att.color_layers[0] = 0;
        CHECK(acc.clear_images(att, true, green, false, 0));
        for (uint32_t l = 0; l < 2; ++l) {
          CHECK(acc.read_image_layer(cimg, l, ByteView(got, sizeof got)));
          for (uint32_t i = 0; i < 12; ++i) {
            const uint8_t* p = got + i * 4;
            CHECK(p[0] == (l == 0 ? 0 : 255) && p[1] == (l == 0 ? 255 : 0) && p[2] == 0 && p[3] == 255);
          }
        }
        CHECK(acc.read_image_layer(cimg, 2, ByteView(got, sizeof got)));
        for (uint32_t i = 0; i < 48; ++i) CHECK(got[i] == static_cast<uint8_t>(2 * 50 + i));
        att.color_layers[0] = 3;
        CHECK(!acc.clear_images(att, true, red, false, 0));
        att.colors[0] = 0;
        att.color_layers[0] = 1;
        CHECK(!acc.clear_images(att, true, red, false, 0));
        att.colors[0] = cimg;
        att.color_layers[0] = 0;
        att.color_layer_counts[0] = 2;
        CHECK(acc.clear_images(att, true, red, false, 0));
        for (uint32_t l = 0; l < 2; ++l) {
          CHECK(acc.read_image_layer(cimg, l, ByteView(got, sizeof got)));
          for (uint32_t i = 0; i < 12; ++i) CHECK(got[i * 4] == 255 && got[i * 4 + 1] == 0 && got[i * 4 + 2] == 0 && got[i * 4 + 3] == 255);
        }
        CHECK(acc.read_image_layer(cimg, 2, ByteView(got, sizeof got)));
        for (uint32_t i = 0; i < 48; ++i) CHECK(got[i] == static_cast<uint8_t>(2 * 50 + i));
        att.color_layer_counts[0] = 4;
        CHECK(!acc.clear_images(att, true, red, false, 0));
        acc.destroy_texture(cimg);
      }

      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 16, 16, attrs);
        CHECK(gl.valid());
        if (!gl.valid()) return;
        const char* vs = "#version 300 es\nin vec3 pos; void main(){ gl_Position = vec4(pos, 1.0); }\n";
        const char* fs = "#version 300 es\nprecision highp float; uniform vec4 color; out vec4 o;\nvoid main(){ o = color; }\n";
        const uint32_t prog = make_program(gl, vs, fs);
        CHECK(prog != 0);
        gl.use_program(prog);
        const int32_t pl = gl.get_attrib_location(prog, "pos");
        CHECK(pl >= 0);
        if (pl < 0) return;
        const uint32_t vbo = gl.create_buffer();
        gl.bind_buffer(0x8892, vbo);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 3, 0x1406, false, 12, 0, false);
        const auto upload_quad = [&](const float* v) { gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), 6 * 3 * 4), 0, 0x88E4); };
        const float quad_z0[18] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, -1, 0, 1, 1, 0, -1, 1, 0};
        const uint32_t carr = gl.create_texture();
        gl.active_texture(0x84C0);
        gl.bind_texture(0x8C1A, carr);
        ByteBuffer pixels(gl.allocator());
        for (uint32_t l = 0; l < 2; ++l)
          for (uint32_t i = 0; i < 16 * 16; ++i) pixels.put32(l == 0 ? 0xFFFF0000u : 0xFF00FF00u);      // (blue, green)
        gl.tex_image(0x8C1A, 0, 0x8058, 16, 16, 2, 0, 0x1908, 0x1401, pixels.view(), true, true);
        gl.tex_parameter(0x8C1A, 0x2801, 0x2600);
        gl.tex_parameter(0x8C1A, 0x2800, 0x2600);
        gl.tex_parameter(0x8C1A, 0x2802, 0x812F);
        gl.tex_parameter(0x8C1A, 0x2803, 0x812F);
        const uint32_t fbo = gl.create_framebuffer();
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 0);      // (later: its layers)
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 1);      // (glFramebufferTextureLayer: layer 1)
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        gl.viewport(0, 0, 16, 16);
        const auto bytes_pixel = [&](int x, int y, uint8_t* out) { gl.read_pixels(x, y, 1, 1, 0x1908, 0x1401, ByteView(out, 4)); };
        gl.clear_color(1, 0, 0, 1);
        const uint64_t clears0 = gl.hardware_stats().gpu_clears;
        gl.clear(0x4000);
        CHECK(gl.hardware_stats().gpu_clears == clears0 + 1);      // (layer 0 stays blue: the device has it written up before the clear)
        uint8_t px[4] = {};
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 0);
        bytes_pixel(8, 8, px);
        CHECK(px[0] == 0 && px[1] == 0 && px[2] == 255 && px[3] == 255);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 1);
        gl.use_program(prog);
        upload_quad(quad_z0);
        const float green[4] = {0, 1, 0, 1};
        gl.uniform(gl.get_uniform_location(prog, "color"), 'f', 1, 4, 1, reinterpret_cast<const uint32_t*>(green));
        const uint64_t gpu0 = gl.hardware_stats().gpu_draws, cpu0 = gl.hardware_stats().cpu_draws;
        gl.draw_arrays(4, 0, 6, 1);
        CHECK(gl.hardware_stats().gpu_draws == gpu0 + 1);
        CHECK(gl.hardware_stats().cpu_draws == cpu0);
        bytes_pixel(8, 8, px);
        CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 0);
        bytes_pixel(8, 8, px);
        CHECK(px[0] == 0 && px[1] == 0 && px[2] == 255 && px[3] == 255);

        // Sample both layers as a 2D array on the default framebuffer.
        gl.bind_framebuffer(0x8D40, 0);
        gl.active_texture(0x84C0);
        gl.bind_texture(0x8C1A, carr);
        const char* svs = "#version 300 es\nin vec2 pos; out vec2 uv; void main(){ uv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* sfs = "#version 300 es\nprecision highp float; in vec2 uv; uniform highp sampler2DArray a; out vec4 o;\n"
                          "void main(){ o = vec4(texture(a, vec3(uv, 0.0)).b, texture(a, vec3(uv, 1.0)).g, 0.5, 1.0); }\n";
        const uint32_t sprog = make_program(gl, svs, sfs);
        CHECK(sprog != 0);
        gl.use_program(sprog);
        const int32_t spl = gl.get_attrib_location(sprog, "pos");
        CHECK(spl >= 0);
        if (spl >= 0) {
          const float quad2[12] = {-1, -1, 1, -1, -1, 1, 1, 1};
          gl.bind_buffer(0x8892, vbo);
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(quad2), sizeof quad2), 0, 0x88E4);
          gl.enable_vertex_attrib(static_cast<uint32_t>(spl), true);
          gl.vertex_attrib_pointer(static_cast<uint32_t>(spl), 2, 0x1406, false, 8, 0, false);
          const uint32_t unit = 0;
          gl.uniform(gl.get_uniform_location(sprog, "a"), 'i', 1, 1, 1, &unit);
          gl.draw_arrays(5, 0, 4, 1);
          bytes_pixel(8, 8, px);
          CHECK(gl.get_error() == 0);
          CHECK(px[0] > 240 && px[1] > 240 && px[2] > 120 && px[2] < 136);
        }

        // A layered framebuffer object: clear every layer on the device, then draw into layer 1 by the geometry stage's gl_Layer.
        gl.bind_framebuffer(0x8D40, fbo);
        gl.framebuffer_texture_layered(0x8D40, 0x8CE0, carr, 0);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
        gl.viewport(0, 0, 16, 16);
        gl.clear_color(0, 0, 0, 1);
        const uint64_t clears1 = gl.hardware_stats().gpu_clears;
        gl.clear(0x4000);
        CHECK(gl.hardware_stats().gpu_clears == clears1 + 1);
        gl.desktop.active = true;
        const char* dvs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* dgs = "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\n"
                         "uniform int layer_value;\nvoid main(){ gl_Layer = layer_value; for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); }\n";
        const char* dfs = "#version 150\nuniform vec4 color; out vec4 o; void main(){ o = color; }\n";
        const uint32_t v = gl.create_shader(0x8B31), g = gl.create_shader(0x8DD9), f = gl.create_shader(0x8B30), dprog = gl.create_program();
        gl.shader_source(v, dvs);
        gl.compile_shader(v);
        gl.shader_source(g, dgs);
        gl.compile_shader(g);
        gl.shader_source(f, dfs);
        gl.compile_shader(f);
        gl.attach_shader(dprog, v);
        gl.attach_shader(dprog, g);
        gl.attach_shader(dprog, f);
        gl.link_program(dprog);
        double linked = 0;
        gl.program_status(dprog, 0x8B82, &linked);
        CHECK(linked != 0);
        if (linked != 0) {
          gl.use_program(dprog);
          const int32_t dpl = gl.get_attrib_location(dprog, "pos");
          CHECK(dpl >= 0);
          if (dpl >= 0) {
            const float quad2[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
            gl.bind_buffer(0x8892, vbo);
            gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(quad2), sizeof quad2), 0, 0x88E4);
            gl.enable_vertex_attrib(static_cast<uint32_t>(dpl), true);
            gl.vertex_attrib_pointer(static_cast<uint32_t>(dpl), 2, 0x1406, false, 8, 0, false);
            const uint32_t layer_value = 1;
            gl.uniform(gl.get_uniform_location(dprog, "layer_value"), 'i', 1, 1, 1, &layer_value);
            const float magenta[4] = {1, 0, 1, 1};
            gl.uniform(gl.get_uniform_location(dprog, "color"), 'f', 1, 4, 1, reinterpret_cast<const uint32_t*>(magenta));
            const uint64_t gpu1 = gl.hardware_stats().gpu_draws, cpu1 = gl.hardware_stats().cpu_draws;
            gl.draw_arrays(4, 0, 6, 1);
            CHECK(gl.get_error() == 0);
            CHECK(gl.hardware_stats().gpu_draws == gpu1 + 1);
            CHECK(gl.hardware_stats().cpu_draws == cpu1);
            gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 0);
            bytes_pixel(8, 8, px);
            CHECK(px[0] == 0 && px[1] == 0 && px[2] == 0 && px[3] == 255);
            gl.framebuffer_texture(0x8D40, 0x8CE0, 0x8C1A, carr, 0, 1);
            bytes_pixel(8, 8, px);
            CHECK(px[0] == 255 && px[1] == 0 && px[2] == 255 && px[3] == 255);
          }
        }
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// samplerBuffer draws and fragment gl_Layer / gl_ViewportIndex reads through DxgAccelerator and its adapter: the buffer becomes a typed buffer view on
// the device (the software device checks the shader only wants texel buffers, not sampled textures), and the geometry stage's layer/viewport reach the
// fragment shader. No draw may fall back to the CPU.
void test_buffer_textures_and_fragment_layer() {
  HostAllocator a;
  {
    FakeScreen screen(16, 16);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;       // (no adapter: nothing else to check)
      CHECK(acc.limits().texel_buffers);
      if (!acc.limits().texel_buffers) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 16, 16, attrs);
        CHECK(gl.valid());
        if (!gl.valid()) return;
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
        const auto bind_quad = [&](uint32_t p) {
          gl.use_program(p);
          const uint32_t vb = gl.create_buffer();
          gl.bind_buffer(0x8892, vb);
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(quad), sizeof quad), 0, 0x88E4);
          const int32_t loc = gl.get_attrib_location(p, "pos");
          CHECK(loc >= 0);
          if (loc >= 0) {
            gl.enable_vertex_attrib(static_cast<uint32_t>(loc), true);
            gl.vertex_attrib_pointer(static_cast<uint32_t>(loc), 2, 0x1406, false, 8, 0, false);
          }
        };
        const auto draw = [&]() { gl.draw_arrays(5, 0, 4, 1); };
        const auto pixel = [&](int x, int y) {
          uint8_t px[4] = {};
          gl.read_pixels(x, y, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
          return (uint32_t(px[3]) << 24) | (uint32_t(px[0]) << 16) | (uint32_t(px[1]) << 8) | px[2];
        };

        const uint32_t pf = make_program(gl, vs, "#version 150\nuniform samplerBuffer b; out vec4 o;\n"
                                                 "void main(){ if (textureSize(b) != 4) { o = vec4(1.0, 0.0, 1.0, 1.0); return; } o = texelFetch(b, int(gl_FragCoord.x / 4.0)); }\n");
        CHECK(pf != 0);
        bind_quad(pf);
        const uint32_t buf = gl.create_buffer();
        gl.bind_buffer(0x8C2A, buf);
        float data[16] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 0.5f, 0.25f, 0, 1};
        gl.buffer_data(0x8C2A, ConstByteView(reinterpret_cast<const uint8_t*>(data), sizeof data), 0, 0x88E4);
        const uint32_t tex = gl.create_texture();
        gl.bind_texture(0x8C2A, tex);
        gl.tex_buffer(0x8814, buf);   // GL_RGBA32F
        const uint32_t unit = 0;
        gl.uniform(gl.get_uniform_location(pf, "b"), 'i', 1, 1, 1, &unit);
        gl.active_texture(0x84C0);
        gl.bind_texture(0x8C2A, tex);
        gl.viewport(0, 0, 16, 16);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        draw();
        CHECK(pixel(2, 8) == 0xFFFF0000u && pixel(6, 8) == 0xFF00FF00u && pixel(10, 8) == 0xFF0000FFu && pixel(14, 8) == 0xFF804000u);
        const float yellow[16] = {1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1};
        gl.buffer_data(0x8C2A, ConstByteView(reinterpret_cast<const uint8_t*>(yellow), sizeof yellow), 0, 0x88E4);
        gl.clear(0x4000);
        draw();
        CHECK(pixel(2, 8) == 0xFFFFFF00u);

        const char* gs = "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\n"
                         "uniform int layer_value; uniform int viewport_value;\n"
                         "void main(){ gl_Layer = layer_value; gl_ViewportIndex = viewport_value; for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); }\n";
        const char* fs = "#version 150\nout vec4 o;\nvoid main(){ o = vec4(float(gl_Layer) / 4.0, float(gl_ViewportIndex) / 4.0, 1.0, 1.0); }\n";
        const uint32_t v = gl.create_shader(0x8B31), g = gl.create_shader(0x8DD9), f = gl.create_shader(0x8B30), pl = gl.create_program();
        gl.shader_source(v, vs);
        gl.compile_shader(v);
        gl.shader_source(g, gs);
        gl.compile_shader(g);
        gl.shader_source(f, fs);
        gl.compile_shader(f);
        gl.attach_shader(pl, v);
        gl.attach_shader(pl, g);
        gl.attach_shader(pl, f);
        gl.link_program(pl);
        double linked = 0;
        gl.program_status(pl, 0x8B82, &linked);
        if (!linked) printf("link: %.*s\n", static_cast<int>(gl.program_log(pl).size()), gl.program_log(pl).data());
        CHECK(linked != 0);
        if (!linked) { webgl::set_accelerator(nullptr); return; }
        bind_quad(pl);
        const uint32_t layer = 2, viewport = 1;
        gl.uniform(gl.get_uniform_location(pl, "layer_value"), 'i', 1, 1, 1, &layer);
        gl.uniform(gl.get_uniform_location(pl, "viewport_value"), 'i', 1, 1, 1, &viewport);
        gl.clear(0x4000);
        draw();
        CHECK(pixel(8, 8) == 0xFF8040FFu);
        CHECK(gl.get_error() == 0);
        CHECK(gl.hardware_stats().gpu_draws == 3 && gl.hardware_stats().cpu_draws == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Client-memory/CPU-laid-out draws (non-stream vertex data) use one reusable vertex ring per binding: many draws share the allocation and byte
// offsets, a wrap flushes the stream that still reads it, and a draw larger than the ring replaces it with a larger allocation.
void test_vertex_ring() {
  HostAllocator a;
  {
    FakeScreen screen(64, 64);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      webgl::set_accelerator(&acc);
      {
        webgl::GlContext::Attributes attrs;
        attrs.antialias = false;
        webgl::GlContext gl(a, true, 64, 64, attrs);
        gl.desktop.active = true;
        const char* vs = "#version 150\nin vec2 pos; in vec4 col; out vec4 vcol;\nvoid main(){ vcol = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
        const char* fs = "#version 150\nin vec4 vcol; out vec4 o;\nvoid main(){ o = vcol; }\n";
        const uint32_t prog = make_program(gl, vs, fs);
        gl.use_program(prog);
        const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
        CHECK(pl >= 0 && cl >= 0);
        gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
        gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
        struct Vertex {
          float pos[2];
          float col[4];
        };
        const uint32_t vb = gl.create_buffer();
        gl.bind_buffer(0x8892, vb);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, sizeof(Vertex), 0, false);
        gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 4, 0x1406, false, sizeof(Vertex), 8, false);
        // A non-zero base instance keeps this draw out of the resident-stream path, as client arrays, quads and polygons are: the vertices are
        // laid out on the CPU and sent to DxgAccelerator, which puts them in its vertex ring.
        gl.desktop.base_instance = 1;
        const uint32_t per_draw = 2048;
        std::vector<Vertex> data(per_draw);
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000);
        const uint32_t bands = 20;
        const auto offscreen = [&](Vertex& v) { v = Vertex{{2.0f, 2.0f}, {0, 0, 0, 1}}; };
        for (uint32_t i = 0; i < bands; ++i) {
          for (Vertex& v : data) offscreen(v);
          const float y0 = -1.0f + 2.0f * i / bands, y1 = -1.0f + 2.0f * (i + 1) / bands;
          const float r = (i * 12) / 255.0f, g = (255 - i * 12) / 255.0f, b = 100.0f / 255.0f;
          const float corners[6][2] = {{-1, y0}, {1, y0}, {1, y1}, {-1, y0}, {1, y1}, {-1, y1}};
          for (uint32_t k = 0; k < 6; ++k) data[k] = Vertex{{corners[k][0], corners[k][1]}, {r, g, b, 1.0f}};
          gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(Vertex)), 0, 0x88E4);
          gl.draw_arrays(4, 0, static_cast<int32_t>(per_draw), 1);
        }
        // The bands total more than the initial 1 MiB ring, so the ring wrapped and flushed the stream in between.
        CHECK(gl.hardware_stats().cpu_draws == 0);
        for (uint32_t i = 0; i < bands; ++i) {
          const uint32_t r = i * 12, g = 255 - i * 12, b = 100;
          const uint32_t expect = 0xFF000000u | (r << 16) | (g << 8) | b;
          const int y = static_cast<int>((static_cast<double>(i) + 0.5) * 64.0 / bands);
          CHECK(pixel(gl, 32, y) == expect);
        }
        // A single draw larger than 512 KiB is accepted and replaces the ring with a larger allocation.
        const uint32_t huge = 33000;
        data.assign(huge, Vertex{{2.0f, 2.0f}, {0, 0, 0, 1}});
        const float corners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
        for (uint32_t k = 0; k < 6; ++k) data[k] = Vertex{{corners[k][0], corners[k][1]}, {1.0f, 1.0f, 1.0f, 1.0f}};
        gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(Vertex)), 0, 0x88E4);
        gl.draw_arrays(4, 0, static_cast<int32_t>(huge), 1);
        CHECK(pixel(gl, 32, 32) == 0xFFFFFFFFu);
        CHECK(gl.hardware_stats().cpu_draws == 0);
        CHECK(gl.get_error() == 0);
      }
      webgl::set_accelerator(nullptr);
    }
  }
  CHECK(a.live == 0);
}

// Section 7 of docs/OpenGLOnDxgkrnl.md: DxgAccelerator's AdapterCaps and DeviceFeature bits reach GL's report, so the version and limits follow the
// adapter (the software device here, with a front that drops features like a weaker GPU).
void test_adapter_reporting() {
  struct Case {
    uint32_t features = 0xFFFFFFFFu, features2 = 0xFFFFFFFFu, features3 = 0xFFFFFFFFu;
    uint32_t major = 3, minor = 3;
  };
  const Case cases[] = {
      {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 3, 3},
      {0xFFFFFFFFu & ~graphics::kFeatureInstancing, 0xFFFFFFFFu, 0xFFFFFFFFu, 3, 2},
      {0xFFFFFFFFu & ~graphics::kFeatureGeometryShaders, 0xFFFFFFFFu, 0xFFFFFFFFu, 3, 1},
      {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu & ~graphics::kFeature3BoundConstantBuffers, 3, 0},
      {0xFFFFFFFFu & ~graphics::kFeatureSrgbFormats, 0xFFFFFFFFu, 0xFFFFFFFFu, 2, 1},
      {0xFFFFFFFFu & ~graphics::kFeatureOcclusionQueries, 0xFFFFFFFFu, 0xFFFFFFFFu, 2, 1},
  };
  for (const Case& c : cases) {
    HostAllocator a;
    {
      FakeScreen screen(8, 6);
      graphics::SoftwareDevice software(a, &screen);
      FrontDevice front(software);
      front.feature_mask = c.features;
      front.feature2_mask = c.features2;
      front.feature3_mask = c.features3;
      dxgk::Kernel kernel(a);
      AdapterConfig cfg;
      cfg.local_memory_budget = 64ull << 20;
      cfg.display = &screen;
      const uint32_t index = kernel.add_adapter(front, cfg);
      CHECK(index != dxgk::kInvalidIndex);
      if (index == dxgk::kInvalidIndex) return;
      {
        graphics::DxgAccelerator acc(kernel, index, a);
        CHECK(acc.ok());
        if (!acc.ok()) return;
        webgl::AccelCaps caps;
        CHECK(acc.adapter_caps(&caps));
        CHECK(caps.max_texture_units == graphics::kMaxTextureUnits && caps.max_vertex_attributes == graphics::kMaxVertexAttributes);
        CHECK(caps.max_varyings == 16 && caps.max_color_targets == graphics::kMaxColorTargets);
        CHECK(caps.max_push_constant_bytes == graphics::kMaxPushConstantBytes);
        CHECK(caps.sample_counts == ((1u << 2) | (1u << 4) | (1u << 8)));
        const graphics::DeviceInfo base = software.info();
        const uint32_t ef = base.features & c.features, ef2 = base.features2 & c.features2, ef3 = base.features3 & c.features3;
        CHECK(caps.features == ef && caps.features2 == ef2 && caps.features3 == ef3);
        CHECK(caps.accelerated && caps.mipmaps && caps.stencil);
        const opengl::GlReport r = opengl::gl_report(&acc);
        CHECK(r.major == c.major && r.minor == c.minor);
        CHECK(r.texture_units == 16 && r.vertex_attribs == 16 && r.varying_components == 64);
        CHECK(r.uniform_components == 960 * 4 && r.uniform_block_size == 960 * 16);
        CHECK(r.texture_size == 16384 && r.max_draw_buffers == 8 && r.max_samples == 4 && r.max_anisotropy == 16);
        CHECK(r.geometry == ((ef & graphics::kFeatureGeometryShaders) != 0));
        CHECK(r.tessellation == ((ef & graphics::kFeatureTessellation) != 0));
        CHECK(r.instancing == (((ef & graphics::kFeatureInstancing) != 0) && caps.max_vertex_buffers >= 2));
        CHECK(r.integer_formats == ((ef & graphics::kFeatureIntegerFormats) != 0));
        CHECK(r.srgb_formats == ((ef & graphics::kFeatureSrgbFormats) != 0));
        CHECK(r.multiple_targets == (((ef & graphics::kFeatureMultipleTargets) != 0) && caps.max_color_targets >= 2));
        CHECK(r.stream_output == ((ef & graphics::kFeatureStreamOutput) != 0));
        CHECK(r.occlusion_queries == ((ef & graphics::kFeatureOcclusionQueries) != 0));
        CHECK(r.constant_storage == (((ef3 & graphics::kFeature3BoundConstantBuffers) != 0) && caps.max_push_constant_bytes / 16 >= 256));
        CHECK(r.texel_buffers == (((ef & graphics::kFeatureCompute) != 0) && (ef2 & graphics::kFeature2TexelBuffers) != 0 && (ef2 & graphics::kFeature2StorageImagesInDraws) != 0));
        CHECK(r.texture_buffer_size == (r.texel_buffers ? 65536u : 0u));
        CHECK(r.texture_levels == (r.layered_textures && (ef2 & graphics::kFeature2MipmappedLayers) != 0 && caps.mipmaps));
      }
    }
    CHECK(a.live == 0);
  }
}

// Phase 5 concurrency: two GL contexts bound to two transport dxgk devices use one DxgAccelerator from two threads; their resources and submissions stay apart.
void test_bound_contexts_multithreaded() {
  HostAllocator a;
  {
    FakeScreen screen(8, 6);
    graphics::SoftwareDevice device(a, &screen);
    dxgk::Kernel kernel(a);
    AdapterConfig cfg;
    cfg.local_memory_budget = 64ull << 20;
    cfg.display = &screen;
    const uint32_t index = kernel.add_adapter(device, cfg);
    CHECK(index != dxgk::kInvalidIndex);
    if (index == dxgk::kInvalidIndex) return;
    {
      graphics::DxgAccelerator acc(kernel, index, a);
      CHECK(acc.ok());
      if (!acc.ok()) return;
      webgl::IAccelerator* bound[2] = {};
      for (uint32_t t = 0; t < 2; ++t) {
        const dxgk::ProcessId pid = 200 + t;
        CHECK(kernel.open_process(pid) == dxgk::status::kSuccess);
        dxgk::Handle adapter = 0, transport_device = 0, transport_context = 0;
        CHECK(kernel.open_adapter_from_index(pid, index, &adapter) == dxgk::status::kSuccess);
        CHECK(kernel.create_device(pid, adapter, &transport_device) == dxgk::status::kSuccess);
        CHECK(kernel.create_context(pid, transport_device, dxgk::ContextPriority::Normal, &transport_context) == dxgk::status::kSuccess);
        bound[t] = acc.bind_transport_context(pid, transport_device, transport_context);
        CHECK(bound[t] != nullptr);
      }
      if (bound[0] && bound[1]) {
        webgl::set_window_picture_present(&accept_present);
        std::atomic<int> failures{0};
        auto work = [&](uint32_t t) {
          webgl::IAccelerator* b = bound[t];
          const float color[4] = {t == 0 ? 1.0f : 0.0f, t == 0 ? 0.0f : 1.0f, 0.0f, 1.0f};
          for (int i = 0; i < 20; ++i) {
            webgl::AccelSurfaceDesc desc;
            desc.width = 8;
            desc.height = 6;
            desc.double_buffered = true;
            desc.depth = true;
            const uint32_t surface = b->create_surface(desc);
            if (!surface) { printf("thread %u iteration %d step create_surface failed: %s\n", t, i, b->last_failure() ? b->last_failure() : "-"); ++failures; break; }
            if (!b->clear(surface, true, color, true, 1.0f)) { printf("thread %u iteration %d surface %u step clear failed: %s\n", t, i, surface, b->last_failure() ? b->last_failure() : "-"); ++failures; break; }
            uint8_t px[8 * 6 * 4] = {};
            if (!b->read_color(surface, ByteView(px, sizeof px))) { printf("thread %u step read_color failed: %s\n", t, b->last_failure() ? b->last_failure() : "-"); ++failures; break; }
            if (px[0] != (t == 0 ? 255 : 0) || px[1] != (t == 0 ? 0 : 255)) { printf("thread %u step pixels failed: %u %u %u %u\n", t, px[0], px[1], px[2], px[3]); ++failures; break; }
            webgl::AccelSurfaceBuffers sb;
            if (!b->surface_buffers(surface, &sb) || !sb.front || !sb.fence) { printf("thread %u step surface_buffers failed\n", t); ++failures; break; }
            if (!b->present_surface(surface, 1000 + t)) { printf("thread %u step present_surface failed: %s\n", t, b->last_failure() ? b->last_failure() : "-"); ++failures; break; }
            const uint32_t fence = b->create_fence();
            if (!fence) { printf("thread %u step create_fence failed\n", t); ++failures; break; }
            if (!b->signal_fence(fence)) { printf("thread %u step signal_fence failed: %s\n", t, b->last_failure() ? b->last_failure() : "-"); ++failures; break; }
            if (!b->wait_fence(fence, 1000000000ull)) { printf("thread %u step wait_fence failed\n", t); ++failures; break; }
            uint64_t value = 0;
            if (!b->query_fence(fence, &value) || value < 1) { printf("thread %u step query_fence failed: %llu\n", t, static_cast<unsigned long long>(value)); ++failures; break; }
            b->destroy_fence(fence);
            b->destroy_surface(surface);
          }
        };
        std::thread first(work, 0), second(work, 1);
        first.join();
        second.join();
        CHECK(failures.load() == 0);
        webgl::set_window_picture_present(nullptr);
      }
      acc.release_process(200);
      acc.release_process(201);
    }
  }
  CHECK(a.live == 0);
}

}  // namespace

int main() {
  test_occlusion_queries();
  test_conditional_render();
  test_time_queries();
  test_transform_feedback();
  test_geometry_streams();
  test_cpu_adapter_fallback();
  test_hull_refusal_logging();
  test_kernel_client_binding();
  test_transfers();
  test_integer_and_snorm_formats();
  test_resident_streams();
  test_surface_fence_and_binding();
  test_presentation();
  test_multisample_framebuffer();
  test_multisample_depth_stencil();
  test_depth_stencil_transfer();
  test_layered_depth_arrays();
  test_layered_color_arrays();
  test_buffer_textures_and_fragment_layer();
  test_vertex_ring();
  test_adapter_reporting();
  test_bound_contexts_multithreaded();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("DxgAcceleratorTest: all passed\n");
  return 0;
}
