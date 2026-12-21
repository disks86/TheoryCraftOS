// Host-side tests for graphics::DxgAccelerator: the GL accelerator over a Dxgkrnl adapter, with the software 3D device behind it. Runs the GL accelerator
// conformance scenes on it, and checks the target/image/texture transfers and resource cleanup. Everything runs under ASan/UBSan.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Graphics/Graphics3D/DxgAccelerator.hpp"
#include "Graphics/Graphics3D/Software/SoftwareDevice.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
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
        }
      }, &seen);
      CHECK(wrong == 0);
      CHECK(seen.scenes == static_cast<int>(webgl::accel_scene_count()));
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

}  // namespace

int main() {
  test_transfers();
  test_resident_streams();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("DxgAcceleratorTest: all passed\n");
  return 0;
}
