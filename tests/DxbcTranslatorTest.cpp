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

// Host-side tests of the GLSL -> DXBC translator (src/WebGl/DxbcTranslator.cpp):
//   - GLSL programs translated to DXBC and run through D3d9Program on the Dxgkrnl interpreter (TgsiAccel with dxbc = true) give the same pixels as the CPU
//     path (shader::Machine);
//   - translated programs compile with D3d9Program::compile_dxbc and carry the expected stage, attributes and features; unsupported programs are refused with
//     a reason;
//   - every prefix and every single-bit change of the produced containers compiles or is refused without a read outside them (ASan, UBSan), and every one
//     that compiles runs safely.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "Kernel/Dxgkrnl/D3d9Shader.hpp"
#include "WebGl/Accelerator.hpp"
#include "WebGl/DxbcTranslator.hpp"
#include "WebGl/GlContext.hpp"
#include "WebGl/GpuDevice.hpp"
#include "TgsiAccel.hpp"

using namespace webgl;
using namespace dxgk;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size)) return nullptr;
    return p;
  }
  void deallocate(void* p) override { free(p); }
};

GlContext::Attributes noaa() {
  GlContext::Attributes a;
  a.antialias = false;
  return a;
}

uint32_t make_program(GlContext& gl, const char* vs, const char* fs) {
  const uint32_t v = gl.create_shader(0x8B31), f = gl.create_shader(0x8B30), p = gl.create_program();
  gl.shader_source(v, vs);
  gl.compile_shader(v);
  gl.shader_source(f, fs);
  gl.compile_shader(f);
  gl.attach_shader(p, v);
  gl.attach_shader(p, f);
  gl.link_program(p);
  double ok = 0;
  gl.program_status(p, 0x8B82, &ok);
  if (!ok) printf("link: %.*s\n", static_cast<int>(gl.program_log(p).size()), gl.program_log(p).data());
  return p;
}

std::vector<uint8_t> pixels(GlContext& gl, int w, int h) {
  std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
  gl.read_pixels(0, 0, w, h, 0x1908, 0x1401, ByteView(out.data(), out.size()));
  return out;
}

struct Outcome {
  std::vector<uint8_t> rgba;
  uint64_t gpu = 0, cpu = 0;
};

Outcome run_scene(bool dxbc, int size, const std::function<void(GlContext&)>& setup, bool webgl2 = false) {
  HostAllocator a;
  std::unique_ptr<TgsiAccel> acc;
  Outcome o;
  {
    GlContext gl(a, webgl2, size, size, noaa());
    if (dxbc) {
      acc = std::make_unique<TgsiAccel>();
      acc->dxbc = true;
      acc->texture_levels = true;
      set_accelerator(acc.get());
    }
    setup(gl);
    o.rgba = pixels(gl, size, size);
    const GlContext::HardwareStats& st = gl.hardware_stats();
    o.gpu = st.gpu_draws;
    o.cpu = st.cpu_draws;
  }
  if (dxbc) set_accelerator(nullptr);
  return o;
}

// Draws a full-window quad with the program and compares the CPU picture with the DXBC picture on the Dxgkrnl interpreter.
void check_same(const char* name, int size, const std::function<void(GlContext&)>& setup, bool webgl2 = false) {
  const Outcome cpu = run_scene(false, size, setup, webgl2);
  const Outcome gpu = run_scene(true, size, setup, webgl2);
  bool same = cpu.rgba.size() == gpu.rgba.size();
  int bad = 0;
  for (size_t i = 0; same && i < cpu.rgba.size(); ++i)
    if (cpu.rgba[i] != gpu.rgba[i]) ++bad;
  CHECK(bad == 0);
  if (bad) printf("  %s: %d bytes differ\n", name, bad);
  CHECK(gpu.gpu > 0 && gpu.cpu == 0);
  if (!(gpu.gpu > 0 && gpu.cpu == 0)) printf("  %s: device draws %llu, CPU draws %llu\n", name, static_cast<unsigned long long>(gpu.gpu), static_cast<unsigned long long>(gpu.cpu));
  printf("  %s: %llu device draws, %d differing bytes\n", name, static_cast<unsigned long long>(gpu.gpu), bad);
}

void setup_fullscreen(GlContext& gl, const char* vs, const char* fs, bool colors, bool tex, const std::function<void(GlContext&, uint32_t)>& uniforms = {}) {
  const uint32_t prog = make_program(gl, vs, fs);
  gl.use_program(prog);
  const float v[] = {-1, -1, 0, 1, 0.2f, 0.1f, 1, -1, 0, 0.1f, 1, 0.3f, 1, 1, 0, 0.2f, 0.3f, 1,
                     -1, -1, 0, 1, 0.2f, 0.1f, 1, 1, 0, 0.2f, 0.3f, 1, -1, 1, 0, 0.8f, 0.9f, 0.4f};
  const uint32_t buf = gl.create_buffer();
  gl.bind_buffer(0x8892, buf);
  gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
  const int32_t pl = gl.get_attrib_location(prog, "pos");
  gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
  gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 3, 0x1406, false, 24, 0, false);
  const int32_t cl = gl.get_attrib_location(prog, "col");
  if (colors && cl >= 0) {
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 24, 12, false);
  }
  if (uniforms) uniforms(gl, prog);
  if (tex) {
    const uint32_t t = gl.create_texture();
    gl.bind_texture(0x0DE1, t);
    const uint8_t px[4 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    gl.tex_image(0x0DE1, 0, 0x1908, 2, 2, 1, 0, 0x1908, 0x1401, ConstByteView(px, sizeof px), false, false);
    gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
    gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
    const uint32_t unit0 = 0;
    gl.uniform(gl.get_uniform_location(prog, "tex"), 'i', 1, 1, 1, &unit0);
  }
  gl.clear_color(0.25f, 0.5f, 0.75f, 1.0f);
  gl.clear(0x4000 | 0x100);
  gl.draw_arrays(4, 0, 6, 1);
}

// --- scenes ------------------------------------------------------------------------------------------------------------------------------------------------
void test_basic_varying() {
  const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; varying vec2 vpos; void main() { vcol = col; vpos = pos; gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "precision mediump float; varying vec3 vcol; varying vec2 vpos; void main() { gl_FragColor = vec4(vcol, 0.5 + 0.5 * vpos.x); }";
  check_same("basic varying", 16, [&](GlContext& gl) {
    const uint32_t prog = make_program(gl, vs, fs);
    gl.use_program(prog);
    const float v[] = {-1, -1, 1, 0, 0, 1, -1, 1, 0, 0, -1, 1, 1, 0, 0};
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
    const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(4, 0, 3, 1);
  });
}

void test_arithmetic_control() {
  const char* vs =
      "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; varying float vx; uniform mat4 mvp;"
      "void main() { vcol = col; vx = pos.x; gl_Position = mvp * vec4(pos, 0.0, 1.0); }";
  const char* fs =
      "precision mediump float; varying vec3 vcol; varying float vx; uniform vec4 tint; uniform float k;"
      "void main() { vec3 c = vcol * tint.rgb; float a = sin(vx * 3.0) * 0.5 + 0.5; float b = pow(max(k, 0.01), 2.0);"
      "  if (vx > -0.2) { c = mix(c, vec3(a, b, 1.0 - a), 0.35); } else { c.g = max(c.g, 0.2); }"
      "  c = clamp(c + vec3(0.0, 0.05, 0.0), 0.0, 1.0); gl_FragColor = vec4(c, 1.0); }";
  check_same("arithmetic and control flow", 24, [&](GlContext& gl) {
    setup_fullscreen(gl, vs, fs, true, false, [](GlContext& g, uint32_t prog) {
      const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      uint32_t bits[16];
      memcpy(bits, ident, sizeof bits);
      g.uniform(g.get_uniform_location(prog, "mvp"), 'f', 4, 4, 1, bits);
      const float tint[4] = {0.9f, 0.8f, 0.7f, 1.0f};
      memcpy(bits, tint, 16);
      g.uniform(g.get_uniform_location(prog, "tint"), 'f', 1, 4, 1, bits);
      const float k = 0.7f;
      uint32_t kb;
      memcpy(&kb, &k, 4);
      g.uniform(g.get_uniform_location(prog, "k"), 'f', 1, 1, 1, &kb);
    });
  });
}

void test_array_indexing() {
  const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; varying float vi; void main() {"
                   "  vec3 a[4]; a[0] = vec3(1.0, 0.0, 0.0); a[1] = vec3(0.0, 1.0, 0.0); a[2] = vec3(0.0, 0.0, 1.0); a[3] = vec3(0.7, 0.7, 0.1);"
                   "  float t = clamp(pos.x * 0.5 + 0.5, 0.0, 0.999); int i = int(floor(t * 4.0));"
                   "  a[i] = col; vec3 c = a[i]; vcol = c; vi = float(i); gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "precision mediump float; varying vec3 vcol; varying float vi; void main() {"
                   "  float f[3]; f[0] = 0.2; f[1] = 0.5; f[2] = 0.9; int j = int(mod(vi, 3.0)); gl_FragColor = vec4(vcol * f[j], 1.0); }";
  check_same("dynamic array indexing", 20, [&](GlContext& gl) { setup_fullscreen(gl, vs, fs, true, false); });
}

void test_integer_bitwise() {
  const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; void main() {"
                   "  int x = int(floor((pos.x * 0.5 + 0.5) * 16.0)); int y = ((x << 2) | (x >> 1)) ^ 5; int z = ~x + 3 * (y & 7);"
                   "  vcol = vec3(float(x & 15), float(z & 15), float(y & 15)) / 15.0; gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "precision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(vcol, 1.0); }";
  check_same("integer and bit operations", 16, [&](GlContext& gl) { setup_fullscreen(gl, vs, fs, true, false); });
}

void test_derivatives_face_discard() {
  const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; void main() { vcol = col; gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "precision mediump float; varying vec3 vcol; void main() {"
                   "  if (!gl_FrontFacing) discard;"
                   "  if (gl_FragCoord.x < 8.0 && gl_FragCoord.y < 8.0) discard;"
                   "  float dx = dFdx(vcol.r); float dy = dFdy(vcol.g);"
                   "  gl_FragColor = vec4(vcol.b, dx * 4.0 + 0.5, dy * 4.0 + 0.5, 1.0); }";
  check_same("derivatives, face and discard", 16, [&](GlContext& gl) { setup_fullscreen(gl, vs, fs, true, false); });
}

void test_fragment_depth() {
  const char* vs = "#version 300 es\nin vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "#version 300 es\nprecision highp float; out vec4 o;\n"
                   "void main() { o = vec4(gl_FragCoord.x / 16.0, gl_FragCoord.y / 16.0, 0.25, 1.0);"
                   "  gl_FragDepth = gl_FragCoord.x < 5.0 ? -0.25 : gl_FragCoord.x < 11.0 ? 0.4 : 1.25; }";
  check_same("fragment depth output", 16, [&](GlContext& gl) {
    const uint32_t prog = make_program(gl, vs, fs);
    gl.use_program(prog);
    const float v[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
    const int32_t pl = gl.get_attrib_location(prog, "pos");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
    gl.enable(0x0B71, true);   // GL_DEPTH_TEST
    gl.depth_func(0x0201);     // GL_LESS
    gl.depth_mask(true);
    gl.clear_color(0.25f, 0.5f, 0.75f, 1.0f);
    gl.clear_depth(0.5f);
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(5, 0, 4, 1);   // GL_TRIANGLE_STRIP
  }, true);
}

void test_texture_sampling() {
  const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec2 vuv; void main() { vuv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "precision mediump float; varying vec2 vuv; uniform sampler2D tex; uniform vec4 bias;"
                   "void main() { vec4 c = texture2D(tex, vuv.xy + bias.xy * 0.0); gl_FragColor = vec4(c.rgb, 1.0); }";
  check_same("texture sampling", 16, [&](GlContext& gl) { setup_fullscreen(gl, vs, fs, true, true); });
}

void test_texel_fetch() {
  const char* vs = "#version 300 es\nin vec2 pos; out vec2 vuv; void main() { vuv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }";
  const char* fs = "#version 300 es\nprecision highp float; in vec2 vuv; uniform highp sampler2D tex; out vec4 o;"
                   "void main() { ivec2 p = ivec2(floor(vuv * 2.0)); o = vec4(texelFetch(tex, p, 0).rgb, 1.0); }";
  check_same("texel fetch", 16, [&](GlContext& gl) { setup_fullscreen(gl, vs, fs, false, true); }, true);
}

// --- translation metadata and unsafe input ------------------------------------------------------------------------------------------------------------------
void test_translate_metadata() {
  HostAllocator a;
  HostAllocator ka;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const char* vs = "attribute vec2 pos; attribute vec3 col; uniform mat4 m; varying vec3 v; void main() { v = col; gl_Position = m * vec4(pos, 0.0, 1.0); }";
    const char* fs = "precision mediump float; varying vec3 v; uniform vec4 t; void main() { gl_FragColor = t * vec4(v, 1.0); }";
    const uint32_t prog = make_program(gl, vs, fs);
    const ProgramObj* p = gl.program(prog);
    List<TgsiLink> links(a);
    for (const VaryingLink& l : p->links) links.push_back(TgsiLink{l.vs_slot, l.fs_slot, l.count});
    DxbcProgram dp(a);
    const char* why = nullptr;
    CHECK(translate_to_dxbc(a, *p->vsm, *p->fsm, DxbcStages(), links.view(), &dp, &why));
    if (why) printf("why: %s\n", why);
    CHECK(dp.attributes.count() == 2);
    CHECK(dp.varyings == 1);
    CHECK(dp.const_rows == 5);
    CHECK(dp.vs.size() > 32 && dp.fs.size() > 32);
    UniquePointer<dxgk::D3d9Program> vsp, fsp;
    CHECK(dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.vs.view()), &vsp) == status::kSuccess);
    CHECK(dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.fs.view()), &fsp) == status::kSuccess);
    if (vsp) {
      CHECK(vsp->stage() == graphics::ShaderStage::Vertex);
      CHECK(vsp->attributes_used() == 2);
      CHECK(vsp->constant_bytes() >= 5 * 16);
    }
    if (fsp) {
      CHECK(fsp->stage() == graphics::ShaderStage::Fragment);
      CHECK(fsp->color_output_count() == 1);
    }
    // Unsupported: geometry and tessellation stages are refused with a reason.
    DxbcStages staged;
    staged.gs = p->vsm.get();
    DxbcProgram dp2(a);
    const char* why_gs = nullptr;
    CHECK(!translate_to_dxbc(a, *p->vsm, *p->fsm, staged, links.view(), &dp2, &why_gs));
    CHECK(why_gs != nullptr && why_gs[0] != 0);
  }
  // Fragment depth output: translated to SV_Depth; compiles and writes context.depth_out.
  {
    GlContext gl(a, true, 16, 16, noaa());
    const char* vs = "#version 300 es\nin vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }";
    const char* fs = "#version 300 es\nprecision highp float; out vec4 o; void main() { o = vec4(1.0, 0.5, 0.25, 1.0); gl_FragDepth = 0.25; }";
    const uint32_t prog = make_program(gl, vs, fs);
    const ProgramObj* p = gl.program(prog);
    List<TgsiLink> links(a);
    DxbcProgram dp(a);
    const char* why = nullptr;
    CHECK(translate_to_dxbc(a, *p->vsm, *p->fsm, DxbcStages(), links.view(), &dp, &why));
    if (why) printf("depth translate: %s\n", why);
    CHECK(dp.fs.size() > 32);
    UniquePointer<dxgk::D3d9Program> fsp;
    CHECK(dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.fs.view()), &fsp) == status::kSuccess);
    if (fsp) {
      CHECK(fsp->stage() == graphics::ShaderStage::Fragment);
      CHECK(fsp->color_output_count() == 1);
      CHECK(fsp->writes_depth());
      graphics::Vec4 varyings[graphics::kMaxVaryings] = {}, color[graphics::kMaxColorTargets] = {};
      std::vector<uint8_t> constants(fsp->constant_bytes() + 64, 0);
      graphics::FragmentContext fc;
      float depth = -1.0f;
      fc.depth_out = &depth;
      CHECK(fsp->run_fragment_ex(varyings, fc, constants.data(), nullptr, color));
      CHECK(fabsf(depth - 0.25f) < 1e-6f);
      CHECK(fabsf(color[0].x - 1.0f) < 1e-6f && fabsf(color[0].y - 0.5f) < 1e-6f && fabsf(color[0].z - 0.25f) < 1e-6f);
    }
  }
}

void damaged(HostAllocator& ka, const std::vector<uint8_t>& bytes, bool vertex) {
  int prefixes_ok = 0, flips_ok = 0;
  bool built = false;
  auto attempt = [&](const std::vector<uint8_t>& b) {
    UniquePointer<dxgk::D3d9Program> p;
    if (dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(b.data(), b.size()), &p) != status::kSuccess) return false;
    built = true;
    if (vertex) {
      graphics::Vec4 attrs[graphics::kMaxVertexAttributes] = {};
      std::vector<uint8_t> constants(p->constant_bytes() + 64, 0);
      graphics::VertexContext vc;
      graphics::ShaderIo io = {};
      p->run_vertex_ex(attrs, constants.data(), vc, &io);
    } else {
      graphics::Vec4 varyings[graphics::kMaxVaryings] = {};
      graphics::Vec4 color[graphics::kMaxColorTargets] = {};
      std::vector<uint8_t> constants(p->constant_bytes() + 64, 0);
      graphics::FragmentContext fc;
      p->run_fragment_ex(varyings, fc, constants.data(), nullptr, color);
    }
    String text(ka);
    (void)p->emit_tgsi(&text, graphics::kMaxVaryings);
    return true;
  };
  for (size_t n = 0; n < bytes.size(); ++n)
    if (attempt(std::vector<uint8_t>(bytes.begin(), bytes.begin() + static_cast<long>(n)))) ++prefixes_ok;
  for (size_t bit = 0; bit < bytes.size() * 8; ++bit) {
    std::vector<uint8_t> turned = bytes;
    turned[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (attempt(turned)) ++flips_ok;
  }
  printf("  damaged %s: %d of %zu prefixes compiled, %d of %zu turned bits compiled\n", vertex ? "vertex" : "pixel", prefixes_ok, bytes.size(), flips_ok, bytes.size() * 8);
  CHECK(prefixes_ok == 0);
  CHECK(built && flips_ok > 0 && flips_ok < static_cast<int>(bytes.size() * 8));
}

void test_damaged_containers() {
  HostAllocator a, ka;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const char* vs = "attribute vec2 pos; attribute vec3 col; varying vec3 v; void main() { v = col * 0.5 + vec3(0.25); gl_Position = vec4(pos, 0.0, 1.0); }";
    const char* fs = "precision mediump float; varying vec3 v; uniform vec2 u; void main() { float a = v.x > 0.5 ? v.y : v.z; gl_FragColor = vec4(v * a, u.x + 1.0); }";
    const uint32_t prog = make_program(gl, vs, fs);
    const ProgramObj* p = gl.program(prog);
    List<TgsiLink> links(a);
    for (const VaryingLink& l : p->links) links.push_back(TgsiLink{l.vs_slot, l.fs_slot, l.count});
    DxbcProgram dp(a);
    const char* why = nullptr;
    CHECK(translate_to_dxbc(a, *p->vsm, *p->fsm, DxbcStages(), links.view(), &dp, &why));
    if (why) printf("why: %s\n", why);
    const std::vector<uint8_t> vsb(dp.vs.view().data(), dp.vs.view().data() + dp.vs.size());
    const std::vector<uint8_t> fsb(dp.fs.view().data(), dp.fs.view().data() + dp.fs.size());
        damaged(ka, vsb, true);
    damaged(ka, fsb, false);
  }
  // A pixel shader with fragment depth: damaged containers compile or are refused without reading outside them.
  {
    GlContext gl(a, true, 16, 16, noaa());
    const char* vs = "#version 300 es\nin vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }";
    const char* fs = "#version 300 es\nprecision highp float; out vec4 o; void main() { o = vec4(0.5, 0.25, 0.75, 1.0); gl_FragDepth = 0.375; }";
    const uint32_t prog = make_program(gl, vs, fs);
    const ProgramObj* p = gl.program(prog);
    List<TgsiLink> links(a);
    DxbcProgram dp(a);
    const char* why = nullptr;
    CHECK(translate_to_dxbc(a, *p->vsm, *p->fsm, DxbcStages(), links.view(), &dp, &why));
    if (why) printf("depth damaged translate: %s\n", why);
    const std::vector<uint8_t> fsb(dp.fs.view().data(), dp.fs.view().data() + dp.fs.size());
    damaged(ka, fsb, false);
  }
}



uint32_t make_stage_program(GlContext& gl, const char* vs, const char* tcs, const char* tes, const char* gs, const char* fs) {
  const uint32_t p = gl.create_program();
  const struct { uint32_t type; const char* source; } stages[5] = {{0x8B31, vs}, {0x8B30, fs}, {0x8DD9, gs}, {0x8E88, tcs}, {0x8E87, tes}};
  for (const auto& st : stages) {
    if (!st.source) continue;
    const uint32_t s = gl.create_shader(st.type);
    gl.shader_source(s, st.source);
    gl.compile_shader(s);
    gl.attach_shader(p, s);
  }
  gl.link_program(p);
  double ok = 0;
  gl.program_status(p, 0x8B82, &ok);
  if (!ok) printf("link: %.*s\n", static_cast<int>(gl.program_log(p).size()), gl.program_log(p).data());
  return p;
}

void test_stage_translation() {
  HostAllocator a, ka;
  {
    GlContext gl(a, true, 32, 32, noaa());
    gl.desktop.active = true;
    const char* vs = "#version 400 core\nin vec2 pos; out vec4 v;\nvoid main(){ v = vec4(pos * 0.5 + 0.5, 0.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); }\n";
    const char* fs = "#version 400 core\nin vec4 g; out vec4 o;\nvoid main(){ o = g; }\n";
    const char* gs = "#version 400 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\nin vec4 v[]; out vec4 g;\nvoid main(){ for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; g = v[i]; EmitVertex(); } EndPrimitive(); }\n";
    const char* tcs = "#version 400 core\nlayout(vertices = 3) out;\nin vec4 v[]; out vec4 tv[];\nvoid main(){ tv[gl_InvocationID] = v[gl_InvocationID]; gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 1.0; gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; }\n";
    const char* tes = "#version 400 core\nlayout(triangles) in;\nin vec4 tv[]; out vec4 g;\nvoid main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = tv[0]; }\n";
    const uint32_t gsProg = make_stage_program(gl, vs, nullptr, nullptr, gs, fs);
    CHECK(gl.program(gsProg) && gl.program(gsProg)->linked);
    if (gl.program(gsProg) && gl.program(gsProg)->linked) {
      const ProgramObj* p = gl.program(gsProg);
      List<TgsiLink> links(a);
      for (const VaryingLink& l : p->links) links.push_back(TgsiLink{l.vs_slot, l.fs_slot, l.count});
      DxbcStages st;
      st.gs = p->extra[kStageGeometry]->module.get();
      DxbcProgram dp(a);
      const char* why = nullptr;
      CHECK(translate_to_dxbc(a, *p->vsm, *p->fsm, st, links.view(), &dp, &why));
      if (why) printf("gs translate: %s\n", why);
      CHECK(dp.gs.size() > 32);
      UniquePointer<dxgk::D3d9Program> gsp, vsp, fsp;
      CHECK(dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.gs.view()), &gsp) == status::kSuccess);
      if (gsp) CHECK(gsp->stage() == graphics::ShaderStage::Geometry);
      CHECK(dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.vs.view()), &vsp) == status::kSuccess);
      CHECK(dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.fs.view()), &fsp) == status::kSuccess);
    }
    const uint32_t tessProg = make_stage_program(gl, vs, tcs, tes, nullptr, fs);
    CHECK(gl.program(tessProg) && gl.program(tessProg)->linked);
    if (gl.program(tessProg) && gl.program(tessProg)->linked) {
      const ProgramObj* p = gl.program(tessProg);
      List<TgsiLink> links(a);
      for (const VaryingLink& l : p->links) links.push_back(TgsiLink{l.vs_slot, l.fs_slot, l.count});
      DxbcStages st;
      st.tcs = p->extra[kStageTessControl]->module.get();
      st.tes = p->extra[kStageTessEval]->module.get();
      st.patch_vertices = 3;
      DxbcProgram dp(a);
      const char* why = nullptr;
      CHECK(translate_to_dxbc(a, *p->vsm, *p->fsm, st, links.view(), &dp, &why));
      if (why) printf("tess translate: %s\n", why);
      CHECK(dp.tcs.size() > 32 && dp.tes.size() > 32);
      UniquePointer<dxgk::D3d9Program> hsp, dsp;
      const auto st1 = dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.tcs.view()), &hsp);
      if (st1 != status::kSuccess) printf("hs compile: %08x line %u\n", st1, dxgk::dxbc_refused_line());
      CHECK(st1 == status::kSuccess);
      if (hsp) CHECK(hsp->stage() == graphics::ShaderStage::Hull);
      const auto st2 = dxgk::D3d9Program::compile_dxbc(ka, ConstByteView(dp.tes.view()), &dsp);
      if (st2 != status::kSuccess) printf("ds compile: %08x line %u\n", st2, dxgk::dxbc_refused_line());
      CHECK(st2 == status::kSuccess);
      if (dsp) CHECK(dsp->stage() == graphics::ShaderStage::Domain);
    }
  }
}

void test_hull_refusals() {
  HostAllocator a;
  GlContext gl(a, true, 16, 16, noaa());
  gl.desktop.active = true;
  const char* vs = "#version 400 core\nin vec2 pos; in vec4 col; out vec4 v;\nvoid main(){ v = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "#version 400 core\nin vec4 g; out vec4 o;\nvoid main(){ o = g; }\n";
  const char* tesNoPatch = "#version 400 core\nlayout(triangles, equal_spacing, cw) in;\nin vec4 tv[]; out vec4 g;\n"
                           "void main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = tv[0]; }\n";
  const char* tes = "#version 400 core\nlayout(triangles, equal_spacing, cw) in;\nin vec4 tv[]; patch in vec4 pc; out vec4 g;\n"
                    "void main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = tv[0] + pc; }\n";
  const char* tcsReadsOut = "#version 400 core\nlayout(vertices = 3) out;\nin vec4 v[]; out vec4 tv[];\n"
                             "void main(){ gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; tv[gl_InvocationID] = v[gl_InvocationID];\n"
                             "  gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 2.0;\n"
                             "  barrier();\n"
                             "  tv[gl_InvocationID] = tv[(gl_InvocationID + 1) % 3]; }\n";
  const char* tcsPatchEach = "#version 400 core\nlayout(vertices = 3) out;\nin vec4 v[]; out vec4 tv[]; patch out vec4 pc;\n"
                              "void main(){ gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; tv[gl_InvocationID] = v[gl_InvocationID];\n"
                              "  pc = v[gl_InvocationID];\n"
                              "  gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 2.0; }\n";
  const auto refused = [&](const char* tcs, const char* tesSource, const char* expected) {
    const uint32_t prog = make_stage_program(gl, vs, tcs, tesSource, nullptr, fs);
    CHECK(gl.program(prog) && gl.program(prog)->linked);
    if (!gl.program(prog) || !gl.program(prog)->linked) return;
    const ProgramObj* p = gl.program(prog);
    List<TgsiLink> links(a);
    for (const VaryingLink& l : p->links) links.push_back(TgsiLink{l.vs_slot, l.fs_slot, l.count});
    DxbcStages st;
    st.tcs = p->extra[kStageTessControl]->module.get();
    st.tes = p->extra[kStageTessEval]->module.get();
    st.patch_vertices = 3;
    DxbcProgram dp(a);
    const char* why = nullptr;
    CHECK(!translate_to_dxbc(a, *p->vsm, *p->fsm, st, links.view(), &dp, &why));
    if (why && strcmp(why, expected) != 0) printf("hull refusal: %s\n", why);
    CHECK(why != nullptr && strcmp(why, expected) == 0);
  };
  refused(tcsReadsOut, tesNoPatch, "a control shader reading output registers across invocations after barrier() is not supported");
  refused(tcsPatchEach, tes, "patch outputs written by control shader invocations are not supported");
  // Focused TGSI cases: an own output read before barrier() uses the shadow temporary; after barrier() the refusal stays.
  {
    HostAllocator ta;
    const char* beforeBarrier = "TESS_CTRL\nPROPERTY TCS_VERTICES_OUT 3\nDCL SV[0], INVOCATIONID\n"
                                "DCL IN[][0], POSITION\nDCL IN[][1], GENERIC[0]\n"
                                "DCL OUT[][0], POSITION\nDCL OUT[][1], GENERIC[0]\n"
                                "DCL OUT[2], TESSOUTER\nDCL OUT[3], TESSINNER\n"
                                "DCL TEMP[0..1]\nIMM[0] UINT32 {0, 1, 2, 0}\nIMM[1] FLT32 {2.0, 1.0, 0.0, 0.0}\n"
                                "  0: USEQ TEMP[0].x, SV[0].xxxx, IMM[0].xxxx\n"
                                "  1: UIF TEMP[0].xxxx\n"
                                "  2: MOV OUT[0][0], IN[0][0]\n"
                                "  3: MOV OUT[0][1], IN[0][1]\n"
                                "  4: ENDIF\n"
                                "  5: MOV TEMP[1], OUT[0][1]\n"
                                "  6: MOV OUT[2].xyz, IMM[1].xxxx\n"
                                "  7: MOV OUT[3].x, IMM[1].yyyy\n"
                                "  8: END\n";
    ByteBuffer hs(ta);
    const char* why = nullptr;
    DxbcLimits lim;
    CHECK(translate_tgsi_to_dxbc(ta, StringView(beforeBarrier), &hs, &why, lim, true));
    if (why) printf("hull before-barrier translate: %s\n", why);
    CHECK(hs.size() > 32);
    UniquePointer<dxgk::D3d9Program> program;
    const auto st = dxgk::D3d9Program::compile_dxbc(ta, ConstByteView(hs.view()), &program);
    if (st != status::kSuccess) printf("hull before-barrier compile: %08x line %u\n", st, dxgk::dxbc_refused_line());
    CHECK(st == status::kSuccess);
    if (program) CHECK(program->stage() == graphics::ShaderStage::Hull);
    const char* afterBarrier = "TESS_CTRL\nPROPERTY TCS_VERTICES_OUT 3\nDCL SV[0], INVOCATIONID\n"
                               "DCL IN[][0], POSITION\nDCL IN[][1], GENERIC[0]\n"
                               "DCL OUT[][0], POSITION\nDCL OUT[][1], GENERIC[0]\n"
                               "DCL OUT[2], TESSOUTER\nDCL OUT[3], TESSINNER\n"
                               "DCL TEMP[0..1]\nIMM[0] UINT32 {0, 1, 2, 0}\nIMM[1] FLT32 {2.0, 1.0, 0.0, 0.0}\n"
                               "  0: USEQ TEMP[0].x, SV[0].xxxx, IMM[0].xxxx\n"
                               "  1: UIF TEMP[0].xxxx\n"
                               "  2: MOV OUT[0][0], IN[0][0]\n"
                               "  3: MOV OUT[0][1], IN[0][1]\n"
                               "  4: ENDIF\n"
                               "  5: BARRIER\n"
                               "  6: MOV TEMP[1], OUT[1][1]\n"
                               "  7: MOV OUT[2].xyz, IMM[1].xxxx\n"
                               "  8: MOV OUT[3].x, IMM[1].yyyy\n"
                               "  9: END\n";
    ByteBuffer after(ta);
    why = nullptr;
    CHECK(!translate_tgsi_to_dxbc(ta, StringView(afterBarrier), &after, &why, lim, true));
    CHECK(why != nullptr && strcmp(why, "a control shader reading output registers across invocations after barrier() is not supported") == 0);
  }
}

void test_stage_pixels() {
  const char* vs = "#version 400 core\nin vec2 pos; in vec3 col; out vec3 v;\nvoid main(){ v = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "#version 400 core\nin vec3 g; out vec4 o;\nvoid main(){ o = vec4(g, 1.0); }\n";
  const float verts[] = {-1, -1, 1, 0, 0, 1, -1, 0, 1, 0, 1, 1, 0, 0, 1,
                         -1, -1, 1, 0, 0, 1, 1, 0, 0, 1, -1, 1, 0, 1, 0};
  const auto setup = [&](GlContext& gl, const char* tcs, const char* tes, const char* gs, uint32_t mode, uint32_t count) {
    gl.desktop.active = true;
    const uint32_t prog = make_stage_program(gl, vs, tcs, tes, gs, fs);
    gl.use_program(prog);
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
    const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
    gl.desktop.patch_vertices = 3;
    gl.clear_color(0.1f, 0.2f, 0.3f, 1.0f);
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(mode, 0, count, 1);
    gl.desktop.active = false;
  };
  const char* gs = "#version 400 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\nin vec3 v[]; out vec3 g;\n"
                   "void main(){ for (int i = 0; i < 3; ++i) { gl_Position = vec4(gl_in[i].gl_Position.xy * 0.6 + vec2(0.0, 0.2), 0.0, 1.0); g = v[i] * 0.8 + 0.1; EmitVertex(); } EndPrimitive(); }\n";
  check_same("geometry stage", 16, [&](GlContext& gl) { setup(gl, nullptr, nullptr, gs, 4, 6); }, true);
  const char* tcs = "#version 400 core\nlayout(vertices = 3) out;\nin vec3 v[]; out vec3 tv[];\n"
                    "void main(){ tv[gl_InvocationID] = v[gl_InvocationID]; gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
                    " gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 1.0; }\n";
  const char* tes = "#version 400 core\nlayout(triangles) in;\nin vec3 tv[]; out vec3 g;\n"
                    "void main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = tv[0] * 0.5 + c * 0.5; }\n";
  check_same("tessellation stages", 16, [&](GlContext& gl) { setup(gl, tcs, tes, nullptr, 0xE, 6); }, true);
  const char* tcsOwn = "#version 400 core\nlayout(vertices = 3) out;\nin vec3 v[]; out vec3 tv[];\n"
                       "void main(){ tv[gl_InvocationID] = v[gl_InvocationID]; int me = int(gl_InvocationID); vec3 own = tv[me];"
                       "  tv[gl_InvocationID] = own * 0.4 + v[gl_InvocationID].gbr * 0.6;"
                       "  gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
                       "  gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 1.0; }\n";
  check_same("tessellation own output before barrier", 16, [&](GlContext& gl) { setup(gl, tcsOwn, tes, nullptr, 0xE, 6); }, true);
}
}  // namespace

int main() {
  test_basic_varying();
  test_fragment_depth();
  test_arithmetic_control();
  test_array_indexing();
  test_integer_bitwise();
  test_derivatives_face_discard();
  test_texture_sampling();
  test_texel_fetch();
  test_translate_metadata();
  test_stage_translation();
  test_hull_refusals();
  test_stage_pixels();
  test_damaged_containers();
  printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
