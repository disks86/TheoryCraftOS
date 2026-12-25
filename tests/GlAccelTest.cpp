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

// Host-side tests for the 3D hardware path of WebGL: the GLSL -> TGSI translator, and a GL context that hands its draws to an accelerator (a fake one here) and
// falls back to the CPU rasterizer whenever it cannot.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "WebGl/Accelerator.hpp"
#include "WebGl/GlContext.hpp"
#include "WebGl/GpuDevice.hpp"
#include "WebGl/TgsiTranslator.hpp"
#include "WebGl/Raster.hpp"
#include "WebGl/AccelConformance.hpp"
#include "Graphics/Graphics3D/Software/Tessellator.hpp"
#include <vector>
#include "TgsiMachine.hpp"
#include <math.h>
#include <string>

using namespace webgl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static GlContext::Attributes noaa() {
  GlContext::Attributes a;
  a.antialias = false;
  return a;
}

static uint32_t make_program(GlContext& gl, const char* vs, const char* fs) {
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

static uint32_t pixel(GlContext& gl, int x, int y) {
  uint8_t px[4] = {0, 0, 0, 0};
  gl.read_pixels(x, y, 1, 1, 0x1908, 0x1401, ByteView(px, 4));
  return (uint32_t{px[3]} << 24) | (uint32_t{px[0]} << 16) | (uint32_t{px[1]} << 8) | px[2];
}

static const char* kVs = "attribute vec2 pos; attribute vec3 col; varying vec3 vcol; void main() { vcol = col; gl_Position = vec4(pos, 0.0, 1.0); }";
static const char* kFs = "precision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(vcol, 1.0); }";

static bool contains(const String& s, const char* needle) { return strstr(s.c_str(), needle) != nullptr; }

// Translates the program `prog` of `gl`.
static bool translate(GlContext& gl, allocators::IAllocator& a, uint32_t prog, TgsiProgram* out, const char** why) {
  const ProgramObj* p = gl.program(prog);
  List<TgsiLink> links(a);
  for (const VaryingLink& l : p->links) links.push_back(TgsiLink{l.vs_slot, l.fs_slot, l.count});
  return translate_to_tgsi(a, *p->vsm, *p->fsm, links.view(), out, why);
}

static void test_translate_basic() {
  TestAllocator a;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const uint32_t prog = make_program(gl, kVs, kFs);
    TgsiProgram t(a);
    const char* why = nullptr;
    CHECK(translate(gl, a, prog, &t, &why));
    if (why) printf("why: %s\n", why);
    CHECK(t.attributes.count() == 2);
    CHECK(t.varyings == 1);
    CHECK(t.const_rows == 0);
    CHECK(contains(t.vs, "VERT\n"));
    CHECK(contains(t.vs, "DCL OUT[0], POSITION"));
    CHECK(contains(t.vs, "DCL OUT[1], GENERIC[0]"));
    CHECK(contains(t.vs, "END"));
    CHECK(contains(t.fs, "FRAG\n"));
    CHECK(contains(t.fs, "DCL IN[0], GENERIC[0], PERSPECTIVE"));
    CHECK(contains(t.fs, "DCL OUT[0], COLOR"));
    // z is remapped from -w..w to 0..w
    CHECK(contains(t.vs, "OUT[0].z"));
  }
  CHECK(a.live == 0);
}

static void test_translate_matrix_and_functions() {
  TestAllocator a;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const char* vs =
        "attribute vec3 pos; attribute vec3 normal; uniform mat4 mvp; uniform vec3 light; varying float lit;"
        "void main() { vec3 n = normalize(normal); float d = max(dot(n, light), 0.0); lit = mix(0.2, 1.0, d);"
        "  if (d > 0.5) { lit = lit * 2.0; } gl_Position = mvp * vec4(pos, 1.0); }";
    const char* fs = "precision mediump float; varying float lit; uniform vec4 tint; void main() { gl_FragColor = tint * clamp(lit, 0.0, 1.0); }";
    const uint32_t prog = make_program(gl, vs, fs);
    TgsiProgram t(a);
    const char* why = nullptr;
    CHECK(translate(gl, a, prog, &t, &why));
    if (why) printf("why: %s\n", why);
    CHECK(t.const_rows == 6);                       // mat4 (4 rows) + vec3 + vec4
    CHECK(t.constants.count() == 6);
    CHECK(contains(t.vs, "MAD"));                   // the matrix product
    CHECK(contains(t.vs, "RSQ"));                   // normalize
    CHECK(contains(t.vs, "DP3"));
    CHECK(contains(t.vs, "LRP"));                   // mix
    CHECK(contains(t.vs, "IF "));
    CHECK(contains(t.vs, "ENDIF"));
    CHECK(contains(t.vs, "DCL CONST[0..5]"));
    CHECK(contains(t.fs, "MAX") && contains(t.fs, "MIN"));
  }
  CHECK(a.live == 0);
}

static const char* kTexFs = "precision mediump float; varying vec3 vcol; uniform sampler2D tex; void main() { gl_FragColor = texture2D(tex, vcol.xy); }";

static void test_translate_texture() {
  TestAllocator a;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const uint32_t prog = make_program(gl, kVs, kTexFs);
    TgsiProgram t(a);
    const char* why = nullptr;
    CHECK(translate(gl, a, prog, &t, &why));
    if (why) printf("why: %s\n", why);
    CHECK(t.samplers.count() == 1 && t.const_rows == 0);
    CHECK(contains(t.fs, "DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"));
    CHECK(contains(t.fs, "TEX TEMP["));
    CHECK(contains(t.fs, "SAMP[0], 2D"));
    CHECK(!contains(t.vs, "SAMP"));
    // two samplers, and one of them used twice
    const uint32_t two = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; uniform sampler2D a; uniform sampler2D b; void main() { gl_FragColor = texture2D(a, vcol.xy) * texture2D(b, vcol.yz) + texture2D(a, vcol.zx); }");
    CHECK(translate(gl, a, two, &t, &why));
    CHECK(t.samplers.count() == 2);
    CHECK(contains(t.fs, "SAMP[1], 2D") && contains(t.fs, "DCL SAMP[1]"));
  }
  CHECK(a.live == 0);
}

static void test_translate_refusals() {
  TestAllocator a;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const char* why = nullptr;
    TgsiProgram t(a);
    // a loop
    uint32_t prog = make_program(gl, "attribute vec2 p; void main() { float s = 0.0; for (int i = 0; i < 4; i++) { s += 1.0; } gl_Position = vec4(p, s, 1.0); }", kFs);
    // (kFs reads a varying that this vertex shader does not write: zero, as the CPU's vertices start)
    CHECK(translate(gl, a, prog, &t, &why));
    // a texture lookup with an explicit level is TXL; one of a cube map is a CUBE lookup (one with an offset is refused)
    prog = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; uniform sampler2D tex; void main() { gl_FragColor = texture2DLod(tex, vcol.xy, 1.0); }");
    CHECK(translate(gl, a, prog, &t, &why));
    prog = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; uniform samplerCube tex; void main() { gl_FragColor = textureCube(tex, vcol); }");
    CHECK(translate(gl, a, prog, &t, &why) && contains(t.fs, ", CUBE\n") && contains(t.fs, "DCL SVIEW[0], CUBE, FLOAT"));
    // a third sampler
    prog = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; uniform sampler2D a; uniform sampler2D b; uniform sampler2D c; void main() { gl_FragColor = texture2D(a, vcol.xy) + texture2D(b, vcol.xy) + texture2D(c, vcol.xy); }");
    CHECK(!translate(gl, a, prog, &t, &why));
    // a lookup in the vertex shader: TXL of level 0 (no derivatives there), the sampler declared in that stage
    prog = make_program(gl, "attribute vec2 pos; attribute vec3 col; uniform sampler2D tex; varying vec3 vcol; void main() { vcol = col; gl_Position = texture2D(tex, pos); }", kFs);
    CHECK(translate(gl, a, prog, &t, &why));
    CHECK(contains(t.vs, "TXL TEMP[") && contains(t.vs, "DCL SAMP[0]") && t.samplers.count() == 1);
    // derivatives are DDX and DDY (fwidth: the sum of their absolute values)
    prog = make_program(gl, kVs, "#extension GL_OES_standard_derivatives : enable\nprecision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(fwidth(vcol.x)); }");
    CHECK(translate(gl, a, prog, &t, &why));
    CHECK(strstr(t.fs.c_str(), "DDX") && strstr(t.fs.c_str(), "DDY"));
    // too many uniforms for the 128 bytes of constants
    prog = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; uniform mat4 a; uniform mat4 b; uniform mat4 c; void main() { gl_FragColor = a * b * c * vec4(vcol, 1.0); }");
    CHECK(!translate(gl, a, prog, &t, &why));
  }
  CHECK(a.live == 0);
}

// An accelerator that records what it was asked and "renders" a recognisable picture: every pixel is 0x80 0x40 0x20 0xFF after a draw.
struct FakeAccel final : IAccelerator {
  const char* name() const override { return "fake"; }
  AccelLimits limits() const override {
    AccelLimits l = wide ? wide_limits : AccelLimits();
    l.kept_vertices = keeps;
    return l;
  }
  bool keeps = false;      // a device that keeps vertex data (keep_vertices)
  int kept_made = 0, kept_released = 0;
  uint64_t kept_bytes = 0;
  uint32_t keep_vertices(ConstByteView v) override {
    kept_bytes = v.size();
    return static_cast<uint32_t>(100 + ++kept_made);
  }
  void release_vertices(uint32_t) override { ++kept_released; }
  bool wide = false;      // limits of a device like virgl's: blend state, lines, more constants
  AccelLimits wide_limits{256, 16, 14, 16, true, true};
  uint32_t vertex_floats(uint32_t v, uint32_t attr) const { return v * last_attributes * 4 + attr * 4; }
  float all_vertices[64 * 4 * 4] = {};
  uint32_t create_program(const char* vs, const char* fs, uint32_t attributes, uint32_t varyings, uint32_t textures) override {
    ++programs;
    last_program_textures = textures;
    strncpy(vs_text, vs, sizeof vs_text - 1);
    strncpy(fs_text, fs, sizeof fs_text - 1);
    last_attributes = attributes;
    last_varyings = varyings;
    return refuse ? 0 : programs;
  }
  void destroy_program(uint32_t) override { ++programs_destroyed; }
  uint32_t create_target(uint32_t w, uint32_t h) override {
    ++targets;
    width = w;
    height = h;
    return 1;
  }
  void destroy_target(uint32_t) override { ++targets_destroyed; }
  bool clear(uint32_t, bool color, const float rgba[4], bool depth, float) override {
    ++clears;
    drawn = false;
    for (int i = 0; i < 4; ++i) clear_color[i] = rgba[i];
    return true;
  }
  bool draw(uint32_t, uint32_t, const AccelState& s, ConstByteView v, uint32_t count, ConstByteView c) override {
    ++draws;
    if (!fail_draw) drawn = true;      // (a failed draw changed nothing)
    last_state = s;
    last_count = count;
    vertex_bytes = v.size();
    if (v.size() >= 16) memcpy(first_vertex, v.data(), 16);
    if (v.size() >= 32) memcpy(second_attr, v.data() + 16, 16);
    memcpy(all_vertices, v.data(), v.size() < sizeof all_vertices ? v.size() : sizeof all_vertices);
    constant_bytes = c.size();
    if (c.size() >= 16) memcpy(first_const, c.data(), 16);
    return !fail_draw;
  }
  bool read_color(uint32_t, ByteView rgba) override {
    ++reads;
    for (uint64_t i = 0; i + 3 < rgba.size(); i += 4) {
      rgba[i] = drawn ? 0x80 : 0;
      rgba[i + 1] = drawn ? 0x40 : 0;
      rgba[i + 2] = drawn ? 0x20 : 0;
      rgba[i + 3] = 0xFF;
    }
    return true;
  }
  uint32_t create_texture(uint32_t w, uint32_t h) override {
    if (no_textures) return 0;
    ++textures_made;
    tex_w = w;
    tex_h = h;
    return 10 + textures_made;
  }
  void destroy_texture(uint32_t) override { ++textures_destroyed; }
  bool write_texture(uint32_t, ConstByteView rgba) override {
    ++texture_writes;
    texel_bytes = rgba.size();
    if (rgba.size() >= 4) memcpy(first_texel, rgba.data(), 4);
    return true;
  }
  bool no_textures = false;
  int textures_made = 0, textures_destroyed = 0, texture_writes = 0;
  uint32_t last_program_textures = 0, tex_w = 0, tex_h = 0;
  uint64_t texel_bytes = 0;
  uint8_t first_texel[4] = {};
  bool refuse = false, fail_draw = false, drawn = false;
  int programs = 0, programs_destroyed = 0, targets = 0, targets_destroyed = 0, clears = 0, draws = 0, reads = 0;
  uint32_t last_attributes = 0, last_varyings = 0, last_count = 0, width = 0, height = 0;
  uint64_t vertex_bytes = 0, constant_bytes = 0;
  char vs_text[4096] = {}, fs_text[4096] = {};
  float clear_color[4] = {};
  float first_vertex[4] = {};
  float second_attr[4] = {};
  float first_const[4] = {};
  AccelState last_state;
};

struct Scene {
  Scene(GlContext& gl) : gl(gl) {}
  GlContext& gl;
  uint32_t prog = 0;
  void setup(const char* vs, const char* fs) {
    prog = make_program(gl, vs, fs);
    gl.use_program(prog);
    const float verts[] = {-1, -1, 1, 0, 0, 1, -1, 1, 0, 0, -1, 1, 1, 0, 0};   // the lower left half, red
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof(verts)), 0, 0x88E4);
    const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
  }
};

static void test_hardware_draw_and_readback() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0.25f, 0.5f, 0.75f, 1.0f);
    gl.clear(0x4000 | 0x100);
    CHECK(fake.targets == 1 && fake.width == 64 && fake.height == 64);
    CHECK(fake.clears == 1);
    CHECK(fake.clear_color[0] == 0.25f && fake.clear_color[3] == 1.0f);
    CHECK(gl.hardware_drawing());
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.get_error() == 0);
    CHECK(fake.draws == 1);
    CHECK(fake.last_count == 3);
    CHECK(fake.last_attributes == 2 && fake.last_varyings == 1);
    CHECK(fake.vertex_bytes == 3 * 2 * 16);
    // the first attribute is the one the shader reads first: col, then pos (floats x y z w, a missing w is 1)
    CHECK(fake.first_vertex[0] == 1 && fake.first_vertex[1] == 0 && fake.first_vertex[2] == 0 && fake.first_vertex[3] == 1);
    CHECK(fake.last_state.vp_w == 64 && fake.last_state.vp_h == 64 && !fake.last_state.depth_test);
    CHECK(fake.last_state.cull == 0 && fake.last_state.front_ccw);
    CHECK(fake.reads == 0);   // nothing is read back per draw
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 2 && fake.reads == 0);
    // the picture comes back when the CPU needs it
    CHECK(pixel(gl, 10, 10) == 0xFF804020u);
    CHECK(fake.reads == 1);
    CHECK(pixel(gl, 11, 11) == 0xFF804020u);
    CHECK(fake.reads == 1);   // not again until the device draws again
    List<uint32_t> out(a);
    for (int i = 0; i < 64 * 64; ++i) out.push_back(0);
    gl.draw_arrays(4, 0, 3, 1);
    gpu::TouchBox box;
    CHECK(gl.present(out.view().data(), 64, &box, false));
    CHECK(fake.reads == 2);
    CHECK(out[5 * 64 + 5] == 0xFF804020u);
  }
  CHECK(fake.targets_destroyed == 1 && fake.programs_destroyed == 1);
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// The vertex data of a draw is kept: a draw of the same vertices takes it as it was laid out; a byte of a buffer it reads, another range of vertices, other
// indices or another array changed, and it is laid out again - and what the device is given is right each time.
static void test_vertex_data_kept() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1 && gl.hardware_stats().vertex_layouts == 1 && gl.hardware_stats().vertex_reuses == 0);
    CHECK(fake.first_vertex[0] == 1 && fake.first_vertex[1] == 0 && fake.vertex_bytes == 3 * 2 * 16);
    gl.draw_arrays(4, 0, 3, 1);      // (the same again: kept)
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 3 && gl.hardware_stats().vertex_layouts == 1 && gl.hardware_stats().vertex_reuses == 2);
    CHECK(gl.hardware_stats().vertex_hashes == 1);      // (no buffer written since: known by the buffers' stamps, the bytes not read)
    CHECK(fake.first_vertex[0] == 1 && fake.first_vertex[1] == 0 && fake.last_count == 3 && fake.vertex_bytes == 3 * 2 * 16);
    // one float of the buffer changed (the first vertex's green): laid out again, with the new value
    const float green = 0.5f;
    gl.buffer_sub_data(0x8892, 12, ConstByteView(reinterpret_cast<const uint8_t*>(&green), 4));
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 2 && fake.first_vertex[0] == 1 && fake.first_vertex[1] == 0.5f);
    // ... and back: the first layout is still kept
    const float zero = 0.0f;
    gl.buffer_sub_data(0x8892, 12, ConstByteView(reinterpret_cast<const uint8_t*>(&zero), 4));
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 2 && gl.hardware_stats().vertex_reuses == 3 && fake.first_vertex[1] == 0);
    CHECK(gl.hardware_stats().vertex_hashes == 3);      // (written twice: the bytes read twice, and found the second time)
    gl.draw_arrays(4, 0, 3, 1);                         // (... which is the entry of these stamps now)
    CHECK(gl.hardware_stats().vertex_hashes == 3 && gl.hardware_stats().vertex_reuses == 4 && fake.first_vertex[1] == 0);
    // the same arrays walked another way (a strip) are another draw
    gl.draw_arrays(5, 0, 3, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 3 && fake.last_count == 3);
    // indices: the same ones are kept, others are not, and the device gets the vertices they name
    const uint32_t ib = gl.create_buffer();
    gl.bind_buffer(0x8893, ib);
    const uint16_t order[3] = {2, 1, 0};
    gl.buffer_data(0x8893, ConstByteView(reinterpret_cast<const uint8_t*>(order), sizeof order), 0, 0x88E4);
    gl.draw_elements(4, 3, 0x1403, 0, 1);
    CHECK(gl.get_error() == 0 && gl.hardware_stats().vertex_layouts == 4 && fake.last_count == 3);
    gl.draw_elements(4, 3, 0x1403, 0, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 4 && gl.hardware_stats().vertex_reuses == 5);
    const uint16_t other[3] = {0, 2, 1};
    gl.buffer_sub_data(0x8893, 0, ConstByteView(reinterpret_cast<const uint8_t*>(other), sizeof other));
    gl.draw_elements(4, 3, 0x1403, 0, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 5 && gl.hardware_stats().vertex_reuses == 5);
    // an array read another way (the colour from the positions' place) is another layout
    const int32_t cl = gl.get_attrib_location(sc.prog, "col");
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 2, 0x1406, false, 20, 0, false);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 6 && fake.first_vertex[0] == -1 && fake.first_vertex[1] == -1 && fake.first_vertex[2] == 0 && fake.first_vertex[3] == 1);
    // a disabled array's current value is part of it
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), false);
    const float tint[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    gl.vertex_attrib_value(static_cast<uint32_t>(cl), tint, nullptr);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 7 && fake.first_vertex[0] == 0.25f && fake.first_vertex[2] == 0.75f);
    const float other_tint[4] = {0.5f, 0.5f, 0.5f, 1.0f};
    gl.vertex_attrib_value(static_cast<uint32_t>(cl), other_tint, nullptr);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().vertex_layouts == 8 && fake.first_vertex[0] == 0.5f);
    CHECK(gl.hardware_stats().cpu_draws == 0);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static uint32_t quad_buffer(GlContext& gl, uint32_t prog, float z);
static void set_vec4(GlContext& gl, uint32_t prog, const char* name, float r, float g, float b, float al);

// The vertex data the device is given for each kind of array: floats and half floats of one to four components, normalized bytes of three and four,
// read by the draw's indices - every value, against the rule (the components, then 0, 0, 1).
static void test_attribute_kinds() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, true, 64, 64, noaa());      // (half float arrays: WebGL 2)
    const uint32_t prog = make_program(gl, kVs, kFs);
    gl.use_program(prog);
    // three vertices of 24 bytes: the position (two floats), then 16 bytes the colour array reads in each kind
    struct Vertex {
      float pos[2];
      uint8_t data[16];
    };
    static_assert(sizeof(Vertex) == 24);
    Vertex verts[3] = {{{-1, -1}, {}}, {{1, -1}, {}}, {{-1, 1}, {}}};
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    const uint32_t ib = gl.create_buffer();
    gl.bind_buffer(0x8893, ib);
    const uint16_t order[3] = {2, 0, 1};
    gl.buffer_data(0x8893, ConstByteView(reinterpret_cast<const uint8_t*>(order), sizeof order), 0, 0x88E4);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    // (what the device got for the colour of the draw's vertex `v`: its lanes come first in a vertex, the position's after)
    const auto lanes = [&](uint32_t v) { return &fake.all_vertices[v * 8]; };
    const auto draw = [&](int32_t size, uint32_t type, bool normalized) {
      gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 24, 0, false);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), size, type, normalized, 24, 8, false);
      const int draws = fake.draws;
      gl.draw_elements(4, 3, 0x1403, 0, 1);
      return gl.get_error() == 0 && fake.draws == draws + 1 && fake.last_count == 3 && fake.vertex_bytes == 3 * 2 * 16;
    };
    // floats
    for (int32_t size = 1; size <= 4; ++size) {
      for (uint32_t v = 0; v < 3; ++v) {
        const float values[4] = {0.25f + static_cast<float>(v), -1.5f, 1e-30f, 7.0f};
        memcpy(verts[v].data, values, 16);
      }
      CHECK(draw(size, 0x1406, false));
      bool right = true;
      for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t v = order[k];
        const float want[4] = {0.25f + static_cast<float>(v), size > 1 ? -1.5f : 0.0f, size > 2 ? 1e-30f : 0.0f, size > 3 ? 7.0f : 1.0f};
        right = right && memcmp(lanes(k), want, 16) == 0;
      }
      CHECK(right);
    }
    // half floats: ordinary numbers, zero and minus zero, the least number there is, the largest, infinity
    const uint16_t halves[3][4] = {{0x3C00, 0xC100, 0x0000, 0x7BFF}, {0x8000, 0x0001, 0x03FF, 0x0400}, {0x7C00, 0xFC00, 0x3555, 0x4248}};
    const float half_values[3][4] = {{1.0f, -2.5f, 0.0f, 65504.0f}, {-0.0f, 5.960464477539063e-8f, 6.097555160522461e-5f, 6.103515625e-5f}, {__builtin_inff(), -__builtin_inff(), 0.333251953125f, 3.140625f}};
    for (int32_t size = 1; size <= 4; ++size) {
      for (uint32_t v = 0; v < 3; ++v) memcpy(verts[v].data, halves[v], 8);
      CHECK(draw(size, 0x140B, false));
      bool right = true;
      for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t v = order[k];
        float want[4] = {0, 0, 0, 1};
        for (int32_t i = 0; i < size; ++i) want[i] = half_values[v][i];
        right = right && memcmp(lanes(k), want, 16) == 0;
      }
      CHECK(right);
    }
    {      // (a NaN stays one)
      for (uint32_t v = 0; v < 3; ++v) {
        const uint16_t nan[4] = {0x7E00, 0x3C00, 0, 0};
        memcpy(verts[v].data, nan, 8);
      }
      CHECK(draw(2, 0x140B, false));
      CHECK(lanes(0)[0] != lanes(0)[0] && lanes(0)[1] == 1.0f && lanes(0)[2] == 0.0f && lanes(0)[3] == 1.0f);
    }
    // normalized bytes: three, four
    for (int32_t size = 3; size <= 4; ++size) {
      for (uint32_t v = 0; v < 3; ++v) {
        const uint8_t bytes[4] = {static_cast<uint8_t>(v * 100), 255, 1, 128};
        memcpy(verts[v].data, bytes, 4);
      }
      CHECK(draw(size, 0x1401, true));
      bool right = true;
      for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t v = order[k];
        const float want[4] = {static_cast<float>(v * 100) / 255.0f, 1.0f, 1.0f / 255.0f, size > 3 ? 128.0f / 255.0f : 1.0f};
        right = right && memcmp(lanes(k), want, 16) == 0;
      }
      CHECK(right);
    }
    CHECK(gl.hardware_stats().cpu_draws == 0);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A draw whose indices name each vertex several times: what the device gets is every mention's vertex, whole and in the order of the indices - with
// the least vertex named not the first of the buffer, and with an array that is not enabled (its one value for every vertex).
static void test_each_vertex_once() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, true, 64, 64, noaa());
    const uint32_t prog = make_program(gl, kVs, kFs);
    gl.use_program(prog);
    struct Vertex {
      float pos[2];
      uint8_t color[4];
    };
    static_assert(sizeof(Vertex) == 12);
    Vertex verts[6];
    for (uint32_t v = 0; v < 6; ++v) {
      verts[v].pos[0] = static_cast<float>(v) * 0.25f - 1.0f;
      verts[v].pos[1] = 1.0f - static_cast<float>(v) * 0.125f;
      for (uint32_t c = 0; c < 4; ++c) verts[v].color[c] = static_cast<uint8_t>(v * 40 + c * 3);
    }
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
    const int32_t pl = gl.get_attrib_location(prog, "pos"), cl = gl.get_attrib_location(prog, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 12, 0, false);
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 4, 0x1401, true, 12, 8, false);
    const uint32_t ib = gl.create_buffer();
    gl.bind_buffer(0x8893, ib);
    const uint16_t order[15] = {1, 2, 3, 3, 2, 4, 4, 2, 1, 1, 3, 4, 2, 3, 1};      // (vertices 1 .. 4, each several times)
    gl.buffer_data(0x8893, ConstByteView(reinterpret_cast<const uint8_t*>(order), sizeof order), 0, 0x88E4);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    const auto right = [&](bool colors) {
      bool ok = fake.last_count == 15 && fake.vertex_bytes == 15 * 2 * 16;
      for (uint32_t k = 0; k < 15 && ok; ++k) {
        const Vertex& v = verts[order[k]];
        const float* got = &fake.all_vertices[k * 8];      // (the colour's lanes, then the position's)
        const float color[4] = {colors ? static_cast<float>(v.color[0]) / 255.0f : 0.5f, colors ? static_cast<float>(v.color[1]) / 255.0f : 0.25f,
                                colors ? static_cast<float>(v.color[2]) / 255.0f : 0.125f, colors ? static_cast<float>(v.color[3]) / 255.0f : 1.0f};
        const float pos[4] = {v.pos[0], v.pos[1], 0.0f, 1.0f};
        ok = memcmp(got, color, 16) == 0 && memcmp(got + 4, pos, 16) == 0;
      }
      return ok;
    };
    gl.draw_elements(4, 15, 0x1403, 0, 1);
    CHECK(gl.get_error() == 0 && fake.draws == 1 && right(true));
    // the colour not from an array: its one value for every vertex
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), false);
    const float tint[4] = {0.5f, 0.25f, 0.125f, 1.0f};
    gl.vertex_attrib_value(static_cast<uint32_t>(cl), tint, nullptr);
    gl.draw_elements(4, 15, 0x1403, 0, 1);
    CHECK(fake.draws == 2 && right(false));
    // a part of the indices
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.draw_elements(4, 3, 0x1403, 0, 1);
    CHECK(fake.draws == 3 && fake.last_count == 3);
    bool three = true;
    for (uint32_t k = 0; k < 3; ++k) three = three && fake.all_vertices[k * 8 + 4] == verts[order[k]].pos[0] && fake.all_vertices[k * 8] == static_cast<float>(verts[order[k]].color[0]) / 255.0f;
    CHECK(three && gl.hardware_stats().cpu_draws == 0);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// Vertices that are new each frame (a buffer the program fills again and again): after a few frames their bytes are no longer read to look for an entry,
// the frame's other draws of them still take what the first laid out, and the device is given the new values every time. When the buffer stops changing
// they are found and kept like any others again.
static void test_vertex_data_new_each_frame() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    for (int frame = 0; frame < 6; ++frame) {
      const float green = 0.125f * static_cast<float>(frame + 1);
      gl.buffer_sub_data(0x8892, 12, ConstByteView(reinterpret_cast<const uint8_t*>(&green), 4));
      gl.draw_arrays(4, 0, 3, 1);      // (two passes of the frame)
      CHECK(fake.first_vertex[0] == 1 && fake.first_vertex[1] == green && fake.vertex_bytes == 3 * 2 * 16);
      gl.draw_arrays(4, 0, 3, 1);
      CHECK(fake.first_vertex[1] == green && fake.last_count == 3);
    }
    const GlContext::HardwareStats& st = gl.hardware_stats();
    CHECK(fake.draws == 12 && st.cpu_draws == 0);
    CHECK(st.vertex_layouts == 6 && st.vertex_reuses == 6);      // (laid out once a frame, taken by the second pass)
    CHECK(st.vertex_hashes == 4 && st.vertex_dynamic == 2);      // (the bytes read for the first four frames only)
    // a draw of other vertices from the same buffer is laid out and right all the same
    gl.draw_arrays(4, 1, 2, 1);
    CHECK(fake.last_count == 0 || fake.last_count == 2 || fake.draws == 12);      // (two vertices are no triangle: nothing may be drawn)
    // the buffer written with the same bytes from now on: looked for again every so often, then found, and laid out no more
    const float still = 0.75f;
    for (int frame = 0; frame < 200; ++frame) {
      gl.buffer_sub_data(0x8892, 12, ConstByteView(reinterpret_cast<const uint8_t*>(&still), 4));
      gl.draw_arrays(4, 0, 3, 1);
      CHECK(fake.first_vertex[1] == still);
    }
    const uint64_t layouts = st.vertex_layouts, reuses = st.vertex_reuses;
    for (int frame = 0; frame < 3; ++frame) {
      gl.buffer_sub_data(0x8892, 12, ConstByteView(reinterpret_cast<const uint8_t*>(&still), 4));
      gl.draw_arrays(4, 0, 3, 1);
    }
    CHECK(st.vertex_layouts == layouts && st.vertex_reuses == reuses + 3 && fake.first_vertex[1] == still);
    CHECK(st.cpu_draws == 0);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// More draws than the kept vertex data has entries for: the least lately taken go, many at once, the late ones stay, and one that went is laid out again
// with the right values.
static void test_vertex_data_makes_room() {
  TestAllocator a;
  FakeAccel fake;
  fake.keeps = true;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    const int32_t cl = gl.get_attrib_location(sc.prog, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), false);
    const auto draw_tint = [&](int k) {      // (a disabled array's value is part of the layout: each k is another draw)
      const float tint[4] = {static_cast<float>(k), 0.5f, 0.25f, 1.0f};
      gl.vertex_attrib_value(static_cast<uint32_t>(cl), tint, nullptr);
      gl.draw_arrays(4, 0, 3, 1);
    };
    constexpr int kDraws = 5000;      // (past GlContext's 4096 entries)
    bool right = true;
    for (int k = 0; k < kDraws; ++k) {
      draw_tint(k);
      draw_tint(k);      // (taken again: the device keeps it)
      right = right && fake.first_vertex[0] == static_cast<float>(k) && fake.first_vertex[1] == 0.5f;
    }
    const GlContext::HardwareStats& st = gl.hardware_stats();
    CHECK(right && st.cpu_draws == 0);
    CHECK(st.vertex_layouts == kDraws && st.vertex_reuses == kDraws);
    CHECK(fake.kept_made == kDraws && fake.kept_released > 0 && fake.kept_released < kDraws);      // (what went was given back to the device, and not everything went)
    draw_tint(kDraws - 1);      // (a late one: still kept)
    CHECK(st.vertex_layouts == kDraws && fake.first_vertex[0] == static_cast<float>(kDraws - 1));
    draw_tint(0);               // (the first: gone, laid out again)
    CHECK(st.vertex_layouts == kDraws + 1 && fake.first_vertex[0] == 0.0f && fake.first_vertex[1] == 0.5f);
  }
  CHECK(fake.kept_made == fake.kept_released);
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}


// A uniform no stage names is not active: no location, not listed (what an engine that sets every uniform it finds counts on); one a single stage names is.
static void test_unused_uniforms_are_not_active() {
  TestAllocator a;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const uint32_t p = make_program(gl, "attribute vec2 pos; uniform vec4 u_both; uniform vec4 u_vertex; uniform vec4 u_none; void main() { gl_Position = vec4(pos, 0.0, 1.0) + u_both * u_vertex; }",
                                    "precision mediump float; uniform vec4 u_both; uniform vec4 u_fragment; uniform vec4 u_none; uniform sampler2D u_tex_none;\n"
                                    "vec4 unused() { return u_fragment; }\nvoid main() { gl_FragColor = u_both; }");
    CHECK(gl.get_uniform_location(p, "u_both") >= 0 && gl.get_uniform_location(p, "u_vertex") >= 0);
    CHECK(gl.get_uniform_location(p, "u_fragment") >= 0);      // (named in a function, though the function is not called: statically used)
    CHECK(gl.get_uniform_location(p, "u_none") == -1 && gl.get_uniform_location(p, "u_tex_none") == -1);
    uint32_t listed = 0;
    bool none_listed = false;
    for (uint32_t i = 0; i < 16; ++i) {
      const UniformLeaf* u = gl.active_uniform(p, i);
      if (!u) break;
      ++listed;
      none_listed = none_listed || u->name.view().equals(StringView("u_none")) || u->name.view().equals(StringView("u_tex_none"));
    }
    CHECK(listed == 3 && !none_listed);
    // (setting one that is not active is nothing, as GL says of location -1)
    const float v[4] = {1, 2, 3, 4};
    gl.use_program(p);
    (void)gl.get_error();
    gl.uniform(gl.get_uniform_location(p, "u_none"), 'f', 1, 4, 1, reinterpret_cast<const uint32_t*>(v));
    CHECK(gl.get_error() == 0);
    gl.uniform(gl.get_uniform_location(p, "u_both"), 'f', 1, 4, 1, reinterpret_cast<const uint32_t*>(v));
    CHECK(gl.get_error() == 0);
  }
  CHECK(a.live == 0);
}

static void test_fallbacks() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    // a draw before the first clear that covers the buffer is the CPU's, and so is one with state the device lacks
    gl.enable(0x0B90, true);   // STENCIL_TEST
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 0);
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);   // the software rasterizer drew it: red
    gl.enable(0x0B90, false);
    // the device picture is out of date now: later draws stay on the CPU until a clear
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 0);
    gl.clear(0x4000);
    CHECK(fake.clears == 2);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1);
    // a scissored clear is a CPU write
    gl.enable(0x0C11, true);
    gl.scissor(0, 0, 8, 8);
    gl.clear(0x4000);
    gl.enable(0x0C11, false);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1);
    // points and lines are not for the device
    gl.clear(0x4000);
    gl.draw_arrays(1, 0, 2, 1);
    CHECK(fake.draws == 1);
    // an unsupported blend function
    gl.clear(0x4000);
    gl.enable(0x0BE2, true);
    gl.blend_func_separate(1, 1, 1, 1);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1);
    gl.blend_func_separate(0x302, 0x303, 0x302, 0x303);
    gl.clear(0x4000);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 2 && fake.last_state.blend);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static void test_refused_program_and_failed_draw() {
  TestAllocator a;
  FakeAccel fake;
  fake.refuse = true;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    gl.draw_arrays(4, 0, 3, 1);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.programs == 1);   // asked once, then remembered
    CHECK(fake.draws == 0);
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);
  }
  set_accelerator(nullptr);
  // a device that fails a draw: the context goes on on the CPU
  FakeAccel bad;
  bad.fail_draw = true;
  set_accelerator(&bad);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(bad.draws == 1);
    CHECK(!gl.hardware_drawing());
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);
    CHECK(pixel(gl, 55, 55) == 0xFF000000u);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static void test_uniforms_and_depth() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 32, 32, noaa());
    Scene sc(gl);
    sc.setup("attribute vec2 pos; attribute vec3 col; uniform vec4 tint; varying vec3 vcol; void main() { vcol = col * tint.xyz; gl_Position = vec4(pos, 0.0, 1.0); }", kFs);
    const float tint[4] = {0.5f, 0.25f, 2.0f, 1.0f};
    uint32_t bits[4];
    memcpy(bits, tint, 16);
    gl.uniform(gl.get_uniform_location(sc.prog, "tint"), 'f', 1, 4, 1, bits);
    gl.clear(0x4000 | 0x100);
    gl.enable(0x0B71, true);   // DEPTH_TEST
    gl.depth_func(0x0203);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1);
    CHECK(fake.constant_bytes == 16);
    CHECK(fake.first_const[0] == 0.5f && fake.first_const[1] == 0.25f && fake.first_const[2] == 2.0f);
    CHECK(fake.last_state.depth_test && fake.last_state.depth_write);
    gl.depth_mask(false);
    gl.depth_func(0x0201);
    gl.cull_face(0x404);
    gl.enable(0x0B44, true);
    gl.front_face(0x0900);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 2 && !fake.last_state.depth_write && fake.last_state.cull == 1 && !fake.last_state.front_ccw);
    // GREATER is not the device's comparison
    gl.depth_func(0x0204);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 2);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static void test_no_accelerator() {
  TestAllocator a;
  set_accelerator(nullptr);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    CHECK(!gl.hardware_drawing());
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);
  }
  CHECK(a.live == 0);
}

// An antialiased context renders at twice the size on the device and the viewport follows.
static void test_antialiased_target() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 16, 16, GlContext::Attributes());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear(0x4000);
    CHECK(fake.width == 32 && fake.height == 32);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1 && fake.last_state.vp_w == 32);
    CHECK(pixel(gl, 3, 3) == 0xFF804020u);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static void test_index_range_kept() {
  TestAllocator a;
  {
    GlContext gl(a, false, 16, 16, noaa());
    const uint32_t ib = gl.create_buffer();
    gl.bind_buffer(0x8893, ib);
    const uint16_t order[6] = {7, 2, 0xFFFF, 9, 3, 5};
    gl.buffer_data(0x8893, ConstByteView(reinterpret_cast<const uint8_t*>(order), sizeof order), 0, 0x88E4);
    {
      GlContext::IndexRange r = gl.index_range_of(ib, 0, 6, 0x1403, true, 0xFFFF);
      CHECK(r.any && r.lowest == 2 && r.highest == 9 && gl.index_scans() == 1);
      r = gl.index_range_of(ib, 0, 6, 0x1403, true, 0xFFFF);
      CHECK(r.any && r.lowest == 2 && r.highest == 9 && gl.index_scans() == 1);
      // another question of the same buffer is another answer: no restart, a part of it, other sizes of index
      r = gl.index_range_of(ib, 0, 6, 0x1403, false, 0);
      CHECK(r.highest == 0xFFFF && gl.index_scans() == 2);
      r = gl.index_range_of(ib, 6, 3, 0x1403, true, 0xFFFF);
      CHECK(r.lowest == 3 && r.highest == 9 && gl.index_scans() == 3);
      r = gl.index_range_of(ib, 0, 12, 0x1401, false, 0);
      CHECK(r.lowest == 0 && r.highest == 0xFF && gl.index_scans() == 4);
      r = gl.index_range_of(ib, 0, 3, 0x1405, false, 0);
      CHECK(r.lowest == 0x00020007u && r.highest == 0x0009FFFFu && gl.index_scans() == 5);
      // nothing but restarts, and indices past the buffer: none
      r = gl.index_range_of(ib, 4, 1, 0x1403, true, 0xFFFF);
      CHECK(!r.any);
      r = gl.index_range_of(ib, 8, 6, 0x1403, false, 0);
      CHECK(!r.any);
      // written: read again
      const uint64_t scans = gl.index_scans();
      const uint16_t one = 40;
      gl.buffer_sub_data(0x8893, 0, ConstByteView(reinterpret_cast<const uint8_t*>(&one), 2));
      r = gl.index_range_of(ib, 0, 6, 0x1403, true, 0xFFFF);
      CHECK(r.lowest == 2 && r.highest == 40 && gl.index_scans() == scans + 1);
    }
    // A scene's worth of ranges - a thousand draws, each its own part of the buffer - stays known: asked again, nearly none is read again (a few
    // lose their place to others of the same two places), and every answer is right.
    {
      const uint32_t big = gl.create_buffer();
      gl.bind_buffer(0x8893, big);
      uint16_t indices[3000];
      for (uint32_t i = 0; i < 3000; ++i) indices[i] = static_cast<uint16_t>((i * 7919u) % 5000u);
      gl.buffer_data(0x8893, ConstByteView(reinterpret_cast<const uint8_t*>(indices), sizeof indices), 0, 0x88E4);
      const auto ask = [&] {
        bool right = true;
        for (uint32_t i = 0; i < 1000; ++i) {
          const GlContext::IndexRange r = gl.index_range_of(big, uint64_t{i} * 6, 3, 0x1403, false, 0);
          uint16_t least = 0xFFFF, most = 0;
          for (uint32_t k = 0; k < 3; ++k) {
            const uint16_t v = indices[i * 3 + k];
            least = v < least ? v : least;
            most = v > most ? v : most;
          }
          right = right && r.any && r.lowest == least && r.highest == most;
        }
        return right;
      };
      uint64_t scans = gl.index_scans();
      CHECK(ask() && gl.index_scans() == scans + 1000);
      scans = gl.index_scans();
      CHECK(ask() && gl.index_scans() <= scans + 40);
      scans = gl.index_scans();
      CHECK(ask() && gl.index_scans() <= scans + 40);
    }
  }
  CHECK(a.live == 0);
}

static void upload_2x2(GlContext& gl, uint32_t tex, const uint8_t (&texels)[16]) {
  gl.active_texture(0x84C0);
  gl.bind_texture(0x0DE1, tex);
  gl.tex_image(0x0DE1, 0, 0x1908, 2, 2, 1, 0, 0x1908, 0x1401, ConstByteView(texels, sizeof texels), true, false);
}

// A program that samples a texture runs on the device with the texture there, when the texture is one the device can read.
static void test_hardware_texture() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kTexFs);
    const uint32_t unit0 = 0;
    gl.uniform(gl.get_uniform_location(sc.prog, "tex"), 'i', 1, 1, 1, &unit0);
    const uint8_t texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 9, 8, 7, 6};
    const uint32_t tex = gl.create_texture();
    upload_2x2(gl, tex, texels);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    // a texture with the default (mipmapped) minification filter is the CPU's
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 0 && fake.textures_made == 0);
    gl.clear(0x4000);
    gl.tex_parameter(0x0DE1, 0x2801, 0x2600);   // NEAREST
    gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1 && fake.last_program_textures == 1);
    CHECK(fake.textures_made == 1 && fake.texture_writes == 1 && fake.tex_w == 2 && fake.tex_h == 2 && fake.texel_bytes == 16);
    CHECK(fake.first_texel[0] == 255 && fake.first_texel[1] == 0 && fake.first_texel[3] == 255);
    CHECK(fake.last_state.texture_count == 1 && fake.last_state.textures[0] == 11);
    CHECK(!fake.last_state.samplers[0].linear && fake.last_state.samplers[0].repeat_s && fake.last_state.samplers[0].repeat_t);
    // the same texels are not sent again
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 2 && fake.texture_writes == 1);
    // changed texels are
    const uint8_t patch[4] = {1, 2, 3, 4};
    gl.tex_sub_image(0x0DE1, 0, 0, 0, 0, 1, 1, 1, 0x1908, 0x1401, ConstByteView(patch, 4), false);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 3 && fake.texture_writes == 2 && fake.first_texel[0] == 1);
    // the sampler state follows the texture
    gl.tex_parameter(0x0DE1, 0x2801, 0x2601);   // LINEAR
    gl.tex_parameter(0x0DE1, 0x2800, 0x2601);
    gl.tex_parameter(0x0DE1, 0x2802, 0x812F);   // CLAMP_TO_EDGE in s
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 4 && fake.last_state.samplers[0].linear && !fake.last_state.samplers[0].repeat_s && fake.last_state.samplers[0].repeat_t);
    // mirrored repeat is not the device's, and neither is a pair of different filters
    gl.tex_parameter(0x0DE1, 0x2802, 0x8370);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 4);
    gl.clear(0x4000);
    gl.tex_parameter(0x0DE1, 0x2802, 0x2901);
    gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 4);
    // a device without textures leaves the program on the CPU
    const uint32_t other = gl.create_texture();
    uint8_t big[4 * 4 * 4] = {};
    gl.bind_texture(0x0DE1, other);
    gl.tex_image(0x0DE1, 0, 0x1908, 4, 4, 1, 0, 0x1908, 0x1401, ConstByteView(big, sizeof big), true, false);
    gl.tex_parameter(0x0DE1, 0x2801, 0x2601);
    gl.tex_parameter(0x0DE1, 0x2800, 0x2601);
    fake.no_textures = true;
    gl.clear(0x4000);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 4);
    // deleting a texture frees its device copy
    const int destroyed = fake.textures_destroyed;
    gl.delete_object('t', tex);
    CHECK(fake.textures_destroyed == destroyed + 1);
  }
  CHECK(fake.textures_made == fake.textures_destroyed);
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// --- WebGPU ------------------------------------------------------------------------------------------------------------------------------------------------

struct GpuScene {
  explicit GpuScene(allocators::IAllocator& a, const char* wgsl, bool uniform = false) : dev(a), a(a), layouts(a), targets(a), none(a) {
    const wgpu::FormatDesc* rgba = wgpu::find_format("rgba8unorm");
    tex = dev.create_texture(16, 16, 1, 1, 1, 1, rgba, 0x10 | 0x01);
    wgpu::TextureView tv;
    tv.texture = tex;
    tv.format = rgba;
    tv.dim = 1;
    view = dev.create_view(tv);
    String log(a);
    mod = dev.create_shader_module(wgsl, &log);
    if (!log.empty()) printf("wgsl: %s\n", log.c_str());
    const float verts[] = {-1, -1, 1, 0, 0, 3, -1, 1, 0, 0, -1, 3, 1, 0, 0};
    vb = dev.create_buffer(sizeof(verts), 0x20 | 0x08);
    dev.write_buffer(vb, 0, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof(verts)));
    UniquePointer<wgpu::VertexBufferLayout> layout = UniquePointer<wgpu::VertexBufferLayout>::make(a, a);
    layout->stride = 20;
    wgpu::VertexAttribute a0, a1;
    a0.shader_location = 0; a0.offset = 0; a0.format = wgpu::vertex_format("float32x2");
    a1.shader_location = 1; a1.offset = 8; a1.format = wgpu::vertex_format("float32x3");
    layout->attributes.push_back(a0);
    layout->attributes.push_back(a1);
    layouts.push_back(static_cast<UniquePointer<wgpu::VertexBufferLayout>&&>(layout));
    wgpu::ColorTarget ct;
    ct.format = rgba;
    targets.push_back(ct);
    rp = dev.create_render_pipeline(0, mod, "vs", mod, "fs", layouts, targets, nullptr, 3, 0, true, 0, false, 1, none, none);
    if (!rp) printf("pipeline: %s\n", dev.error.c_str());
    if (uniform) {
      ubuf = dev.create_buffer(80, 0x40 | 0x08);
      const uint32_t bgl = dev.pipeline_layout_bgl(rp, false, 0);
      List<wgpu::BgEntry> entries(a);
      wgpu::BgEntry e;
      e.binding = 0; e.kind = 0; e.id = ubuf;
      entries.push_back(e);
      bg = dev.create_bind_group(bgl, entries);
    }
  }
  bool pass(bool load) {
    wgpu::RenderPassDesc pd(a);
    wgpu::ColorAttachment ca;
    ca.view = view;
    ca.load = load;
    ca.clear[2] = 1;
    ca.clear[3] = 1;
    pd.colors.push_back(ca);
    return dev.begin_render_pass(pd) && dev.set_pipeline(rp) && dev.set_vertex_buffer(0, vb, 0, 0) && (!bg || dev.set_bind_group(0, bg, ArrayView<const uint32_t>()));
  }
  uint32_t texel(int x, int y) {
    const uint32_t out = dev.create_buffer(16 * 16 * 4, 0x08 | 0x02);
    wgpu::ImageCopy src;
    src.texture = tex;
    wgpu::BufferLayout bl;
    bl.bytes_per_row = 64;
    uint8_t px[16 * 16 * 4];
    dev.copy_texture_to_buffer(src, out, bl, 16, 16, 1);
    dev.read_buffer(out, 0, ByteView(px, sizeof(px)));
    const uint8_t* p = px + (y * 16 + x) * 4;
    return (uint32_t{p[3]} << 24) | (uint32_t{p[0]} << 16) | (uint32_t{p[1]} << 8) | p[2];
  }
  wgpu::Device dev;
  allocators::IAllocator& a;
  List<UniquePointer<wgpu::VertexBufferLayout>> layouts;
  List<wgpu::ColorTarget> targets;
  List<UniquePointer<wgpu::Device::ConstantValue>> none;
  uint32_t tex = 0, view = 0, mod = 0, vb = 0, rp = 0, ubuf = 0, bg = 0;
};

static const char* kWgsl =
    "struct VsOut { @builtin(position) pos: vec4<f32>, @location(0) color: vec3<f32>, }\n"
    "@vertex fn vs(@builtin(vertex_index) i: u32, @location(0) p: vec2<f32>, @location(1) c: vec3<f32>) -> VsOut { var o: VsOut; o.pos = vec4<f32>(p, 0.0, 1.0); o.color = c; return o; }\n"
    "@fragment fn fs(in: VsOut) -> @location(0) vec4<f32> { return vec4<f32>(in.color, 1.0); }\n";

static void test_webgpu_hardware() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GpuScene sc(a, kWgsl);
    CHECK(sc.rp != 0);
    CHECK(sc.pass(false));
    CHECK(fake.clears == 1 && fake.targets == 1 && fake.width == 16);
    CHECK(fake.clear_color[2] == 1.0f);
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(fake.draws == 1 && fake.last_count == 3);
    CHECK(fake.last_attributes == 2 && fake.last_varyings == 1);
    CHECK(fake.vertex_bytes == 3 * 2 * 16);
    CHECK(fake.first_vertex[0] == -1 && fake.first_vertex[1] == -1 && fake.first_vertex[3] == 1);   // location 0: p, with w = 1
    CHECK(fake.second_attr[0] == 1 && fake.second_attr[1] == 0);                                      // location 1: c
    CHECK(strstr(fake.vs_text, "OUT[0].xzw") != nullptr && strstr(fake.vs_text, "OUT[0].y, -TEMP") != nullptr);   // y negated for the device
    CHECK(fake.reads == 0);
    CHECK(sc.dev.end_render_pass());
    CHECK(fake.reads == 1);   // once, at the end of the pass
    CHECK(sc.dev.error.empty());
    CHECK(sc.texel(8, 8) == 0xFF804020u);
    // a pass that loads what is there is the CPU's, and so is a pass after a failed draw
    CHECK(sc.pass(true));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(sc.dev.end_render_pass());
    CHECK(fake.draws == 1 && fake.clears == 1);
    CHECK(sc.texel(8, 8) == 0xFFFF0000u);   // the software rasterizer drew the red vertex colors
    fake.fail_draw = true;
    CHECK(sc.pass(false));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(fake.draws == 2);
    CHECK(sc.dev.end_render_pass());
    CHECK(sc.texel(8, 8) == 0xFFFF0000u);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A texture and a sampler in a bind group: the draw goes to the device with the texture there, when the pair is one the device can read.
static void test_webgpu_texture() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    const char* wgsl =
        "@group(0) @binding(0) var t: texture_2d<f32>;\n"
        "@group(0) @binding(1) var s: sampler;\n"
        "struct VsOut { @builtin(position) pos: vec4<f32>, @location(0) uv: vec3<f32>, }\n"
        "@vertex fn vs(@location(0) p: vec2<f32>, @location(1) c: vec3<f32>) -> VsOut { var o: VsOut; o.pos = vec4<f32>(p, 0.0, 1.0); o.uv = c; return o; }\n"
        "@fragment fn fs(in: VsOut) -> @location(0) vec4<f32> { return textureSample(t, s, in.uv.xy); }\n";
    GpuScene sc(a, wgsl);
    CHECK(sc.rp != 0);
    const wgpu::FormatDesc* rgba = wgpu::find_format("rgba8unorm");
    const uint32_t tex = sc.dev.create_texture(2, 2, 1, 1, 1, 1, rgba, 4 | 2);
    const uint8_t texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 9, 8, 7, 6};
    wgpu::ImageCopy dst;
    dst.texture = tex;
    wgpu::BufferLayout bl;
    bl.bytes_per_row = 8;
    bl.rows_per_image = 2;
    CHECK(sc.dev.write_texture(dst, ConstByteView(texels, sizeof texels), bl, 2, 2, 1));
    wgpu::TextureView tv;
    tv.texture = tex;
    tv.format = rgba;
    tv.dim = 1;
    const uint32_t view = sc.dev.create_view(tv);
    wgpu::Sampler sampler;
    sampler.params.min_filter = sampler.params.mag_filter = 0x2600;
    sampler.params.wrap_s = sampler.params.wrap_t = 0x812F;
    uint32_t smp = sc.dev.create_sampler(sampler);
    auto group = [&](uint32_t sampler_id) {
      List<wgpu::BgEntry> entries(a);
      wgpu::BgEntry e;
      e.binding = 0; e.kind = 2; e.id = view;
      entries.push_back(e);
      wgpu::BgEntry f;
      f.binding = 1; f.kind = 1; f.id = sampler_id;
      entries.push_back(f);
      return sc.dev.create_bind_group(sc.dev.pipeline_layout_bgl(sc.rp, false, 0), entries);
    };
    sc.bg = group(smp);
    CHECK(sc.bg != 0);
    CHECK(sc.pass(false));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(fake.draws == 1 && fake.last_program_textures == 1);
    CHECK(fake.textures_made == 1 && fake.texture_writes == 1 && fake.tex_w == 2 && fake.texel_bytes == 16 && fake.first_texel[0] == 255);
    CHECK(fake.last_state.texture_count == 1 && !fake.last_state.samplers[0].linear && !fake.last_state.samplers[0].repeat_s);
    CHECK(strstr(fake.fs_text, "TEX ") != nullptr && strstr(fake.fs_text, "DCL SAMP[0]") != nullptr);
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(fake.draws == 2 && fake.texture_writes == 1);   // the same texels are not sent again
    CHECK(sc.dev.end_render_pass());
    // changed texels go again
    const uint8_t patch[4] = {1, 2, 3, 4};
    wgpu::BufferLayout one;
    one.bytes_per_row = 4;
    one.rows_per_image = 1;
    CHECK(sc.dev.write_texture(dst, ConstByteView(patch, 4), one, 1, 1, 1));
    CHECK(sc.pass(false));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(fake.draws == 3 && fake.texture_writes == 2 && fake.first_texel[0] == 1);
    CHECK(sc.dev.end_render_pass());
    // a comparison-free sampler the device lacks (mirrored repeat) is the CPU's
    wgpu::Sampler mirror = sampler;
    mirror.params.wrap_s = 0x8370;
    sc.bg = group(sc.dev.create_sampler(mirror));
    CHECK(sc.pass(false));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(fake.draws == 3);
    CHECK(sc.dev.end_render_pass());
    // destroying the texture frees the device copy
    const int destroyed = fake.textures_destroyed;
    sc.dev.destroy_texture(tex);
    CHECK(fake.textures_destroyed == destroyed + 1);
    CHECK(sc.dev.error.empty());
  }
  CHECK(fake.textures_made == fake.textures_destroyed);
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static void test_webgpu_uniforms() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    const char* wgsl =
        "struct U { tint: vec4<f32>, m: mat2x2<f32>, k: f32, }\n"
        "@group(0) @binding(0) var<uniform> u: U;\n"
        "struct VsOut { @builtin(position) pos: vec4<f32>, @location(0) color: vec3<f32>, }\n"
        "@vertex fn vs(@location(0) p: vec2<f32>, @location(1) c: vec3<f32>) -> VsOut { var o: VsOut; let q = u.m * p; o.pos = vec4<f32>(q, 0.0, 1.0) * u.k; o.color = c * 2; return o; }\n"
        "@fragment fn fs(in: VsOut) -> @location(0) vec4<f32> { return u.tint * vec4<f32>(in.color, 1.0); }\n";
    GpuScene sc(a, wgsl, true);
    CHECK(sc.rp != 0 && sc.bg != 0);
    const float ub[20] = {0.5f, 0.25f, 0.125f, 1.0f, 1, 2, 3, 4, 7.0f, 0};   // tint, m (columns padded to 8 bytes), k
    sc.dev.write_buffer(sc.ubuf, 0, ConstByteView(reinterpret_cast<const uint8_t*>(ub), sizeof ub));
    CHECK(sc.pass(false));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(sc.dev.end_render_pass());
    CHECK(fake.draws == 1);
    CHECK(fake.constant_bytes == 16 * 4);   // the vertex shader's m (two columns) and k, the fragment shader's tint: only what is read
    CHECK(fake.first_const[0] == 1.0f && fake.first_const[1] == 2.0f);   // the first column of m
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

static void test_webgpu_refusals() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    // a shift to bit 30 in the vertex shader: integer bits are kept in full on the device (no 2^24 exact-float limit)
    const char* looped =
        "struct VsOut { @builtin(position) pos: vec4<f32>, @location(0) color: vec3<f32>, }\n"
        "@vertex fn vs(@location(0) p: vec2<f32>, @location(1) c: vec3<f32>) -> VsOut { var o: VsOut; var s = 1u; s = s << 30u; o.pos = vec4<f32>(p, 0.0, 1.0); o.color = c; return o; }\n"
        "@fragment fn fs(in: VsOut) -> @location(0) vec4<f32> { return vec4<f32>(in.color, 1.0); }\n";
    GpuScene sc(a, looped);
    CHECK(sc.pass(false));
    CHECK(sc.dev.draw(3, 1, 0, 0));
    CHECK(sc.dev.end_render_pass());
    CHECK(fake.programs == 1 && fake.draws == 1);   // (the device took the shader)
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A device with blend state and lines (virgl): GL's factors, equations, colour mask and depth function go to it as its own, lines and points are drawn as lists, and the
// desktop's primitive restart and base vertex shape the vertices sent.
static void test_wide_device_state() {
  TestAllocator a;
  FakeAccel fake;
  fake.wide = true;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear(0x4000 | 0x100);
    gl.enable(0x0BE2, true);   // BLEND
    gl.blend_func_separate(0x0306, 0x0300, 1, 0);   // DST_COLOR, SRC_COLOR / ONE, ZERO
    gl.blend_equation_separate(0x800B, 0x8008);      // REVERSE_SUBTRACT, MAX
    gl.color_mask(true, false, true, false);
    gl.enable(0x0B71, true);   // DEPTH_TEST
    gl.depth_func(0x0204);     // GREATER
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1 && gl.get_error() == 0);
    const AccelState& st = fake.last_state;
    CHECK(st.custom_blend && st.blend && st.src_rgb == 6 && st.dst_rgb == 2 && st.src_alpha == 1 && st.dst_alpha == 0);
    CHECK(st.op_rgb == 2 && st.op_alpha == 4 && st.color_mask == 5 && st.depth_compare == 4 && st.depth_test && st.topology == 0);
    // a constant colour factor stays on the CPU
    gl.blend_func_separate(0x8001, 0, 1, 0);   // CONSTANT_COLOR
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 1 && strcmp(gl.hardware_stats().last_refusal, "a blend factor") == 0);
    CHECK(gl.hardware_stats().gpu_draws == 1 && gl.hardware_stats().cpu_draws == 1);
    gl.enable(0x0BE2, false);
    gl.color_mask(true, true, true, true);
    gl.enable(0x0B71, false);
    gl.clear(0x4000 | 0x100);
    // a line loop of three vertices: three segments; points: one vertex each; the CPU's culling does not apply to them
    gl.enable(0x0B44, true);   // CULL_FACE
    gl.draw_arrays(2, 0, 3, 1);
    CHECK(fake.draws == 2 && fake.last_state.topology == 1 && fake.last_count == 6 && fake.last_state.cull == 0);
    CHECK(fake.all_vertices[fake.vertex_floats(5, 1)] == -1 && fake.all_vertices[fake.vertex_floats(4, 1)] == -1);   // (the last segment: vertex 2 back to vertex 0)
    gl.draw_arrays(0, 0, 3, 1);
    CHECK(fake.draws == 3 && fake.last_state.topology == 2 && fake.last_count == 3);
    gl.enable(0x0B44, false);
    // wide lines are the CPU's
    gl.line_width(2);
    gl.draw_arrays(1, 0, 2, 1);
    CHECK(fake.draws == 3 && strcmp(gl.hardware_stats().last_refusal, "wide or stippled lines") == 0);
    gl.line_width(1);
    gl.clear(0x4000 | 0x100);      // (the CPU drew the wide line: the device starts over at a clear)
    // desktop: an index the program restarts at only with restart on, and the base vertex added to the others
    gl.desktop.active = true;
    gl.desktop.base_vertex = 1;
    const uint16_t indices[4] = {0, 0xFFFF, 1, 0};
    const uint32_t eb = gl.create_buffer();
    gl.bind_buffer(0x8893, eb);
    gl.buffer_data(0x8893, ConstByteView(reinterpret_cast<const uint8_t*>(indices), sizeof indices), 0, 0x88E4);
    const float verts[] = {-1, -1, 1, 0, 0, 1, -1, 0, 1, 0, -1, 1, 0, 0, 1, 1, 1, 1, 1, 1};
    gl.bind_buffer(0x8892, 0);
    (void)verts;
    gl.draw_elements(0, 4, 0x1403, 0, 1);      // points; restart off: 0xFFFF is an index past the vertices, so the draw is refused for its attribute
    CHECK(fake.draws == 3);
    gl.desktop.primitive_restart = true;
    gl.desktop.restart_index = 0xFFFF;
    gl.draw_elements(0, 4, 0x1403, 0, 1);      // points 1, 2, 1 (each index plus one)
    if (fake.draws != 4) printf("refused: %s\n", gl.hardware_stats().last_refusal);
    CHECK(fake.draws == 4 && fake.last_count == 3);
    CHECK(fake.all_vertices[fake.vertex_floats(0, 1)] == 1 && fake.all_vertices[fake.vertex_floats(1, 1)] == -1 && fake.all_vertices[fake.vertex_floats(2, 1)] == 1);
    gl.desktop.active = false;
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A whole-buffer clear runs on the device alone; the depth clear the CPU owes is done before the CPU next draws (here a draw the device cannot take).
static void test_device_only_clear() {
  TestAllocator a;
  FakeAccel fake;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.enable(0x0B71, true);   // DEPTH_TEST (LESS)
    gl.enable(0x0B90, true);   // STENCIL_TEST: the CPU draws
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(4, 0, 3, 1);   // CPU depth 0.5 where the triangle is
    CHECK(fake.draws == 0 && pixel(gl, 10, 10) == 0xFFFF0000u);
    gl.enable(0x0B90, false);
    const int reads = fake.reads;
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);     // on the device only
    CHECK(fake.clears >= 1 && fake.reads == reads && gl.hardware_drawing());
    gl.enable(0x0B90, true);
    gl.draw_arrays(4, 0, 3, 1);   // the CPU again: its depth was cleared to 1 first, so the triangle passes LESS
    CHECK(fake.reads == reads + 1);   // (the device's cleared picture came back first)
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u && pixel(gl, 55, 55) == 0xFF000000u);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

#include "TgsiAccel.hpp"

// A clear of the default framebuffer's depth alone is the device's when it has the picture: the colour stays there, and the draws after it go on there (on a
// device that takes no picture from the CPU they could not otherwise).
static void test_depth_only_clear_on_the_device() {
  TestAllocator a;
  TgsiAccel ref;
  ref.upload = false;
  set_accelerator(&ref);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear(0x4000 | 0x100);
    gl.enable(0x0B71, true);      // DEPTH_TEST (LESS)
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 1);
    const uint32_t green = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0) + vec4(vcol, 0.0) * 0.0; }");
    gl.use_program(green);
    const int32_t pl = gl.get_attrib_location(green, "pos"), cl = gl.get_attrib_location(green, "col");
    gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
    gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
    // the same triangle again at the same depth: hidden
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 2);
    // ... and after a clear of the depth: drawn, on the device, over the red that stayed
    gl.clear(0x100);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 3 && gl.hardware_stats().cpu_draws == 0);
    gl.enable(0x0C11, true);      // SCISSOR_TEST: the right half is left to show what the picture held
    gl.scissor(0, 0, 64, 64);
    CHECK(pixel(gl, 10, 10) == 0xFF00FF00u && pixel(gl, 60, 60) == 0);
    // a clear of the stencil alone leaves the device's picture as it is
    gl.clear(0x400);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 4 && gl.hardware_stats().cpu_draws == 0);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// After a swap the default framebuffer is the window's other buffer, whose contents are undefined: the device's picture stays (the frame just shown), so a frame
// that starts without a clear draws on there. Any other change of the images leaves the device's picture behind.
static void test_device_picture_kept_over_a_swap() {
  TestAllocator a;
  TgsiAccel ref;
  ref.upload = false;      // (a device that takes no picture from the CPU: a draw after the picture went out of date is the CPU's)
  set_accelerator(&ref);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 1);
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);      // (read, as a swap reads it: the CPU's image has the picture)
    gl.set_default_images(nullptr, nullptr, nullptr, 64, 64, true);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 2 && gl.hardware_stats().cpu_draws == 0);
    CHECK(pixel(gl, 10, 10) == 0xFFFF0000u && pixel(gl, 60, 60) == 0);
    gl.set_default_images(nullptr, nullptr, nullptr, 64, 64, false);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(gl.hardware_stats().gpu_draws == 2 && gl.hardware_stats().cpu_draws == 1);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// After the CPU drew, the next draw the device can take goes to it again: the CPU's picture is written up first (write_color). Its depth is not, so a draw with
// the depth test stays on the CPU until a clear of the depth on the device; a device without write_color stays on the CPU until the next clear.
static void test_color_upload() {
  TestAllocator a;
  for (int upload = 1; upload >= 0; --upload) {
    TgsiAccel ref;
    ref.upload = upload != 0;
    set_accelerator(&ref);
    {
      GlContext gl(a, false, 64, 64, noaa());
      Scene sc(gl);
      sc.setup(kVs, kFs);
      gl.clear(0x4000 | 0x100);
      gl.enable(0x0B90, true);   // STENCIL_TEST: the CPU draws the red triangle
      gl.draw_arrays(4, 0, 3, 1);
      gl.enable(0x0B90, false);
      CHECK(gl.hardware_stats().gpu_draws == 0);
      // green over the left half of the same triangle (a scissor box), with another program
      const uint32_t green = make_program(gl, kVs, "precision mediump float; varying vec3 vcol; void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0) + vec4(vcol, 0.0) * 0.0; }");
      gl.use_program(green);
      const int32_t pl = gl.get_attrib_location(green, "pos"), cl = gl.get_attrib_location(green, "col");
      gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 20, 0, false);
      gl.enable_vertex_attrib(static_cast<uint32_t>(cl), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(cl), 3, 0x1406, false, 20, 8, false);
      gl.enable(0x0C11, true);   // SCISSOR_TEST
      gl.scissor(0, 0, 32, 64);
      gl.draw_arrays(4, 0, 3, 1);
      CHECK(gl.hardware_stats().gpu_draws == (upload ? 1u : 0u));
      if (!upload) CHECK(strcmp(gl.hardware_stats().last_refusal, "the device picture is out of date") == 0);
      CHECK(pixel(gl, 10, 10) == 0xFF00FF00u);   // green, inside the box
      CHECK(pixel(gl, 40, 10) == 0xFFFF0000u);   // the CPU's red, outside it
      CHECK(pixel(gl, 60, 60) == 0);             // the clear
      if (!upload) continue;
      // the depth test: the device's depth is not the CPU's
      gl.enable(0x0B71, true);
      gl.draw_arrays(4, 0, 3, 1);
      CHECK(gl.hardware_stats().gpu_draws == 1 && strcmp(gl.hardware_stats().last_refusal, "the device depth is out of date") == 0);
      gl.enable(0x0C11, false);
      gl.clear(0x4000 | 0x100);   // a whole clear on the device: its depth again
      gl.enable(0x0C11, true);
      gl.draw_arrays(4, 0, 3, 1);
      CHECK(gl.hardware_stats().gpu_draws == 2 && pixel(gl, 10, 10) == 0xFF00FF00u && pixel(gl, 40, 10) == 0);
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// The conformance scenes of src/WebGl/AccelConformance.cpp on the reference device: each must draw on it, and as the CPU does.
static void test_translated_shaders_match_the_cpu() {
  TestAllocator a;
  TgsiAccel ref;
  ref.depth_transfer = true;      // (depth arrays - the shadow maps of a cascade - go up to and come back from the device: AccelLimits::layered_depth)
  struct Seen { int scenes = 0; } seen;
  const uint32_t wrong = run_accel_conformance(a, ref, [](void* c, const AccelSceneResult& r) {
    ++static_cast<Seen*>(c)->scenes;
    if (r.verdict == AccelVerdict::Same && r.drawn_pixels >= 100) return;
    printf("FAILED scene \"%s\": verdict %d (%s), %u channels differ, first at (%u, %u) channel %u: cpu %d, device %d; %u pixels drawn\n", r.name, static_cast<int>(r.verdict),
           r.why ? r.why : "-", r.bad_channels, r.first_x, r.first_y, r.first_channel, r.cpu_value, r.device_value, r.drawn_pixels);
    ++g_failed;
  }, &seen);
  CHECK(wrong == 0 && seen.scenes == static_cast<int>(accel_scene_count()) && seen.scenes >= 23);
  CHECK(ref.refused == 0);
  CHECK(accelerator() == nullptr);      // (put back as it was)
  CHECK(a.live == 0);
}

// --- Framebuffer objects on the device ------------------------------------------------------------------------------------------------------------------------

// A full-window quad (two triangles of `pos`) in the program now in use, at depth z.
static uint32_t quad_buffer(GlContext& gl, uint32_t prog, float z) {
  const float v[] = {-1, -1, z, 1, -1, z, 1, 1, z, -1, -1, z, 1, 1, z, -1, 1, z};
  const uint32_t buf = gl.create_buffer();
  gl.bind_buffer(0x8892, buf);
  gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
  const int32_t pl = gl.get_attrib_location(prog, "pos");
  gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
  gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 3, 0x1406, false, 12, 0, false);
  return buf;
}

static void set_vec4(GlContext& gl, uint32_t prog, const char* name, float r, float g, float b, float al) {
  const float f[4] = {r, g, b, al};
  uint32_t bits[4];
  memcpy(bits, f, sizeof bits);
  gl.uniform(gl.get_uniform_location(prog, name), 'f', 1, 4, 1, bits);
}

static uint32_t rgba_texture(GlContext& gl, uint32_t w, uint32_t h, uint32_t internal = 0x8058, uint32_t format = 0x1908, uint32_t type = 0x1401) {
  const uint32_t t = gl.create_texture();
  gl.bind_texture(0x0DE1, t);
  gl.tex_image(0x0DE1, 0, internal, w, h, 1, 0, format, type, ConstByteView(), false, false);
  gl.tex_parameter(0x0DE1, 0x2801, 0x2600);   // MIN_FILTER NEAREST
  gl.tex_parameter(0x0DE1, 0x2800, 0x2600);   // MAG_FILTER NEAREST
  return t;
}

// Overloaded functions of one name with different parameter and return types (Unigine's mul4 / mul3): each call inlines its own overload, on the device.
static void test_translate_overloads() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    static const char* const kVariants[] = {
        "#version 150\nin vec4 pos; uniform mat4 s_projection; out vec4 c;\n"
        "vec4 mul4(mat4 m, vec4 v) { return m * v; }\nvec4 mul4(mat4 m, vec3 v) { return m * vec4(v, 1.0); }\nvec3 mul3(mat4 m, vec3 v) { return (m * vec4(v, 1.0)).xyz; }\n"
        "vec4 getPosition(vec4 vertex) { return mul4(s_projection, vertex); }\nvec3 getNormal(vec3 n) { return mul3(s_projection, n); }\n"
        "void main() { c = vec4(getNormal(pos.xyz), 1.0); gl_Position = getPosition(pos); }\n",
        "#version 150\nin vec4 pos; uniform mat4 s_projection; out vec4 c;\n"
        "vec3 mul4(mat4 m, vec3 v) { return (m * vec4(v, 1.0)).xyz; }\nvec4 mul4(mat4 m, vec4 v) { return m * v; }\n"
        "vec4 getPosition(vec4 vertex) { return mul4(s_projection, vertex); }\nvec3 getPosition(vec3 vertex) { return mul4(s_projection, vertex); }\n"
        "void main() { c = vec4(getPosition(pos.xyz), 1.0); gl_Position = getPosition(pos); }\n",
    };
    static const char* kOutFs = "#version 150\nin vec4 c; out vec4 o; void main() { o = c; }\n";
    for (const char* vs : kVariants) {
      GlContext gl(a, true, 16, 16, noaa());
      gl.desktop.active = true;
      const uint32_t prog = make_program(gl, vs, kOutFs);
      gl.use_program(prog);
      const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      uint32_t bits[16];
      memcpy(bits, ident, sizeof bits);
      gl.uniform(gl.get_uniform_location(prog, "s_projection"), 'f', 4, 4, 1, bits);
      quad_buffer(gl, prog, 0.0f);
      gl.draw_arrays(4, 0, 6, 1);
      if (gl.hardware_stats().gpu_draws != 1) printf("overloads: %s\n", gl.hardware_stats().last_refusal ? gl.hardware_stats().last_refusal : "-");
      CHECK(gl.hardware_stats().gpu_draws == 1);
    }
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// Unigine's deferred pass: GLSL 1.50 outputs placed by glBindFragDataLocation, one of them never written, a helper function returning the value - on the device.
static void test_bound_fragment_outputs() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    GlContext gl(a, true, 16, 16, noaa());
    gl.desktop.active = true;
    static const char* kVs = "#version 150\nin vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }\n";
    static const char* kFs = "#version 150\nout vec4 s_frag_data_0; out vec4 s_frag_data_1; out vec4 s_frag_data_2; out vec4 s_frag_data_3;\n"
                             "vec4 setDeferredNormal(vec3 n, float p) { return vec4(n * 0.5 + 0.5, p); }\n"
                             "void main() { s_frag_data_0 = vec4(0.25); s_frag_data_2 = setDeferredNormal(normalize(vec3(0.0, 0.0, 1.0)), 0.5); }\n";
    const uint32_t v = gl.create_shader(0x8B31), f = gl.create_shader(0x8B30), prog = gl.create_program();
    gl.shader_source(v, kVs);
    gl.compile_shader(v);
    gl.shader_source(f, kFs);
    gl.compile_shader(f);
    gl.attach_shader(prog, v);
    gl.attach_shader(prog, f);
    for (uint32_t i = 0; i < 4; ++i) {
      char name[] = "s_frag_data_0";
      name[12] = static_cast<char>('0' + i);
      gl.bind_frag_data_location(prog, i, StringView(name));
    }
    gl.link_program(prog);
    gl.use_program(prog);
    const uint32_t t0 = rgba_texture(gl, 16, 16), t1 = rgba_texture(gl, 16, 16), t2 = rgba_texture(gl, 16, 16);
    const uint32_t fb = gl.create_framebuffer();
    gl.bind_framebuffer(0x8D40, fb);
    gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, t0, 0, 0);
    gl.framebuffer_texture(0x8D40, 0x8CE1, 0x0DE1, t1, 0, 0);
    gl.framebuffer_texture(0x8D40, 0x8CE2, 0x0DE1, t2, 0, 0);
    const uint32_t bufs[3] = {0x8CE0, 0x8CE1, 0x8CE2};
    gl.draw_buffers(ArrayView<const uint32_t>(bufs, 3));
    gl.clear(0x4000);
    quad_buffer(gl, prog, 0.0f);
    gl.draw_arrays(4, 0, 6, 1);
    if (gl.hardware_stats().gpu_draws != 1) printf("bound outputs: %s\n", gl.hardware_stats().last_refusal ? gl.hardware_stats().last_refusal : "-");
    CHECK(gl.hardware_stats().gpu_draws == 1);
    gl.read_buffer(0x8CE2);
    CHECK(pixel(gl, 4, 4) == 0x808080FFu);      // (0.5, 0.5, 1, 0.5)
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// Vertices drawn again are the device's to keep: asked for once, named by the draws after, given back when the buffer's contents go or the context does.
static void test_vertex_data_on_the_device() {
  TestAllocator a;
  FakeAccel fake;
  fake.keeps = true;
  set_accelerator(&fake);
  {
    GlContext gl(a, false, 64, 64, noaa());
    Scene sc(gl);
    sc.setup(kVs, kFs);
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000 | 0x100);
    gl.draw_arrays(4, 0, 3, 1);      // (the first draw of them sends them)
    CHECK(fake.draws == 1 && fake.kept_made == 0 && fake.last_state.kept_vertices == 0 && gl.hardware_stats().vertex_sends == 1);
    gl.draw_arrays(4, 0, 3, 1);      // (drawn again: kept, and named)
    CHECK(fake.draws == 2 && fake.kept_made == 1 && fake.kept_bytes == 3 * 2 * 16 && fake.last_state.kept_vertices == 101);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 3 && fake.kept_made == 1 && fake.last_state.kept_vertices == 101 && gl.hardware_stats().vertex_sends == 1);
    // other contents are another draw's
    const float green = 0.5f;
    gl.buffer_sub_data(0x8892, 12, ConstByteView(reinterpret_cast<const uint8_t*>(&green), 4));
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 4 && fake.last_state.kept_vertices == 0 && fake.kept_made == 1 && fake.kept_released == 0);
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(fake.draws == 5 && fake.last_state.kept_vertices == 102 && fake.kept_made == 2);
  }
  CHECK(fake.kept_released == 2);      // (the context's end gives them back)
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A mask for each draw buffer (glColorMaski) sends a clear to the CPU only when a buffer being cleared has a channel masked off.
static void test_clear_with_buffer_masks() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    GlContext gl(a, true, 16, 16, noaa());
    gl.desktop.active = true;
    const uint32_t t0 = rgba_texture(gl, 16, 16), t1 = rgba_texture(gl, 16, 16);
    const uint32_t fb = gl.create_framebuffer();
    gl.bind_framebuffer(0x8D40, fb);
    gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, t0, 0, 0);
    gl.framebuffer_texture(0x8D40, 0x8CE1, 0x0DE1, t1, 0, 0);
    const uint32_t bufs[2] = {0x8CE0, 0x8CE1};
    gl.draw_buffers(ArrayView<const uint32_t>(bufs, 2));
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    const uint64_t before = gl.hardware_stats().gpu_clears;
    // masks per buffer that hold nothing back: the device's clear
    gl.desktop.per_buffer_masks = true;
    gl.clear_color(1, 0, 0, 1);
    gl.clear(0x4000);
    CHECK(gl.hardware_stats().gpu_clears == before + 1);
    gl.read_buffer(0x8CE1);
    CHECK(pixel(gl, 4, 4) == 0xFFFF0000u);
    // the second buffer keeps its alpha: the CPU's clear, each buffer by its own mask
    gl.desktop.color_mask[1] = 7;
    gl.clear_color(0, 1, 0, 0);
    gl.clear(0x4000);
    CHECK(gl.hardware_stats().gpu_clears == before + 1);
    CHECK(pixel(gl, 4, 4) == 0xFF00FF00u);
    gl.read_buffer(0x8CE0);
    CHECK(pixel(gl, 4, 4) == 0x0000FF00u);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A framebuffer object's pictures stay on the device: draws and clears into its images there, a later draw samples them there (nothing read back), and the CPU
// gets them back only when it reads or writes them - glReadPixels, glTexSubImage, a draw the device refuses.
static void test_framebuffer_objects() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    GlContext gl(a, true, 64, 64, noaa());
    static const char* kSolidVs = "attribute vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }";
    static const char* kSolidFs = "precision mediump float; uniform vec4 color; void main() { gl_FragColor = color; }";
    static const char* kCopyVs = "attribute vec3 pos; varying vec2 uv; void main() { uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }";
    static const char* kCopyFs = "precision mediump float; varying vec2 uv; uniform sampler2D tex; void main() { gl_FragColor = texture2D(tex, uv); }";
    const uint32_t solid = make_program(gl, kSolidVs, kSolidFs);
    const uint32_t copy = make_program(gl, kCopyVs, kCopyFs);
    const uint32_t tex = rgba_texture(gl, 32, 32);
    const uint32_t rb = gl.create_renderbuffer();
    gl.bind_renderbuffer(rb);
    gl.renderbuffer_storage(0x81A5, 32, 32, 0);   // DEPTH_COMPONENT16
    const uint32_t fb = gl.create_framebuffer();
    gl.bind_framebuffer(0x8D40, fb);
    gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, tex, 0, 0);
    gl.framebuffer_renderbuffer(0x8D40, 0x8D00, rb);
    CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
    gl.viewport(0, 0, 32, 32);
    gl.clear_color(0, 0, 1, 1);
    gl.clear(0x4000 | 0x100);
    CHECK(ref.image_clears == 1);
    gl.use_program(solid);
    quad_buffer(gl, solid, 0.0f);
    set_vec4(gl, solid, "color", 0, 1, 0, 1);
    gl.enable(0x0B71, true);   // DEPTH_TEST
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(ref.image_draws == 1 && ref.image_reads == 0);
    // (a quad behind the first: the depth test on the device keeps the green)
    quad_buffer(gl, solid, 0.5f);
    set_vec4(gl, solid, "color", 1, 0, 0, 1);
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(ref.image_draws == 2);
    gl.enable(0x0B71, false);

    // the default framebuffer samples the texture on the device: nothing comes back to the CPU for it
    gl.bind_framebuffer(0x8D40, 0);
    gl.viewport(0, 0, 64, 64);
    gl.use_program(copy);
    quad_buffer(gl, copy, 0.0f);
    const uint32_t unit0 = 0;
    gl.uniform(gl.get_uniform_location(copy, "tex"), 'i', 1, 1, 1, &unit0);
    gl.bind_texture(0x0DE1, tex);
    const uint64_t gpu_before = gl.hardware_stats().gpu_draws;
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(gl.hardware_stats().gpu_draws == gpu_before + 1 && ref.image_reads == 0);
    CHECK(pixel(gl, 10, 10) == 0xFF00FF00u && pixel(gl, 60, 60) == 0xFF00FF00u);

    // glReadPixels of the framebuffer object: its image comes back
    gl.bind_framebuffer(0x8D40, fb);
    CHECK(pixel(gl, 5, 5) == 0xFF00FF00u && ref.image_reads == 1);
    CHECK(pixel(gl, 6, 6) == 0xFF00FF00u && ref.image_reads == 1);   // (once: then the CPU's pixels are current)

    // a sub-image after another device draw: the device's picture first, then the CPU's change, then up again for the next draw
    gl.use_program(solid);
    quad_buffer(gl, solid, 0.0f);
    set_vec4(gl, solid, "color", 1, 1, 0, 1);
    gl.viewport(0, 0, 16, 32);      // (the left half yellow)
    gl.draw_arrays(4, 0, 6, 1);
    const uint8_t white[4 * 4] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    gl.bind_texture(0x0DE1, tex);
    gl.tex_sub_image(0x0DE1, 0, 30, 30, 0, 2, 2, 1, 0x1908, 0x1401, ConstByteView(white, sizeof white), false);
    CHECK(ref.image_reads == 2);
    CHECK(pixel(gl, 2, 2) == 0xFFFFFF00u && pixel(gl, 20, 2) == 0xFF00FF00u && pixel(gl, 31, 31) == 0xFFFFFFFFu);
    const int writes = ref.image_writes;
    gl.draw_arrays(4, 0, 6, 1);      // (the CPU's pixels go up before the device draws on them)
    CHECK(ref.image_writes == writes + 1);
    CHECK(pixel(gl, 31, 31) == 0xFFFFFFFFu && pixel(gl, 2, 2) == 0xFFFFFF00u);

    // a draw the device cannot do (the stencil test) gets the device's pictures first
    gl.viewport(0, 0, 32, 32);
    set_vec4(gl, solid, "color", 1, 0, 1, 1);
    const int reads = ref.image_reads;
    gl.enable(0x0B90, true);
    const uint64_t cpu_before = gl.hardware_stats().cpu_draws;
    gl.draw_arrays(4, 0, 6, 1);      // (stencil test with nothing attached passes: magenta everywhere)
    gl.enable(0x0B90, false);
    CHECK(gl.hardware_stats().cpu_draws == cpu_before + 1);
    CHECK(pixel(gl, 31, 31) == 0xFFFF00FFu && ref.image_reads >= reads);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// Several draw buffers (layout locations), a float image and a depth texture that a later draw samples - all on the device - against the same scene on the CPU.
static void test_framebuffer_objects_mrt() {
  TestAllocator a;
  uint32_t got[2][4] = {};
  for (int device = 1; device >= 0; --device) {
    TgsiAccel ref;
    set_accelerator(device ? &ref : nullptr);
    {
      GlContext gl(a, true, 32, 32, noaa());
      static const char* kVs = "#version 300 es\nin vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }";
      static const char* kFs = "#version 300 es\nprecision highp float; layout(location = 1) out vec4 second; layout(location = 0) out vec4 first;\n"
                               "void main() { first = vec4(0.25, 0.5, 0.75, 1.0); second = vec4(2.5, -1.0, 0.125, gl_FragCoord.z); }";
      static const char* kReadVs = "#version 300 es\nin vec3 pos; out vec2 uv; void main() { uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }";
      static const char* kReadFs = "#version 300 es\nprecision highp float; in vec2 uv; uniform sampler2D a; uniform sampler2D b; uniform sampler2D d; out vec4 o;\n"
                                   "void main() { o = vec4(texture(a, uv).g, texture(b, uv).r * 0.1, texture(d, uv).r, 1.0); }";
      const uint32_t prog = make_program(gl, kVs, kFs);
      const uint32_t read = make_program(gl, kReadVs, kReadFs);
      const uint32_t t0 = rgba_texture(gl, 32, 32);
      const uint32_t t1 = rgba_texture(gl, 32, 32, 0x8814, 0x1908, 0x1406);   // RGBA32F
      const uint32_t td = rgba_texture(gl, 32, 32, 0x81A6, 0x1902, 0x1405);   // DEPTH_COMPONENT24
      const uint32_t fb = gl.create_framebuffer();
      gl.bind_framebuffer(0x8D40, fb);
      gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, t0, 0, 0);
      gl.framebuffer_texture(0x8D40, 0x8CE1, 0x0DE1, t1, 0, 0);
      gl.framebuffer_texture(0x8D40, 0x8D00, 0x0DE1, td, 0, 0);
      const uint32_t bufs[2] = {0x8CE0, 0x8CE1};
      gl.draw_buffers(ArrayView<const uint32_t>(bufs, 2));
      CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
      gl.clear_color(0, 0, 0, 0);
      gl.clear(0x4000 | 0x100);
      gl.use_program(prog);
      quad_buffer(gl, prog, 0.5f);      // (window depth 0.75)
      gl.enable(0x0B71, true);
      gl.draw_arrays(4, 0, 6, 1);
      gl.enable(0x0B71, false);
      if (device) CHECK(ref.image_draws == 1 && ref.image_clears == 1 && ref.image_reads == 0);
      // a later draw samples all three, on the device too
      gl.bind_framebuffer(0x8D40, 0);
      gl.use_program(read);
      quad_buffer(gl, read, 0.0f);
      const uint32_t units[3] = {0, 1, 2};
      gl.uniform(gl.get_uniform_location(read, "a"), 'i', 1, 1, 1, &units[0]);
      gl.uniform(gl.get_uniform_location(read, "b"), 'i', 1, 1, 1, &units[1]);
      gl.uniform(gl.get_uniform_location(read, "d"), 'i', 1, 1, 1, &units[2]);
      gl.active_texture(0x84C0);
      gl.bind_texture(0x0DE1, t0);
      gl.active_texture(0x84C1);
      gl.bind_texture(0x0DE1, t1);
      gl.active_texture(0x84C2);
      gl.bind_texture(0x0DE1, td);
      gl.draw_arrays(4, 0, 6, 1);
      if (device) CHECK(ref.image_draws == 1 && ref.image_reads == 0 && gl.hardware_stats().gpu_draws == 2);
      const uint32_t p = pixel(gl, 16, 16);
      got[device][0] = (p >> 16) & 255;
      got[device][1] = (p >> 8) & 255;
      got[device][2] = p & 255;
      // and the second draw buffer read back as floats
      gl.bind_framebuffer(0x8D40, fb);
      gl.read_buffer(0x8CE1);
      float f[4] = {};
      gl.read_pixels(3, 3, 1, 1, 0x1908, 0x1406, ByteView(reinterpret_cast<uint8_t*>(f), sizeof f));
      CHECK(f[0] == 2.5f && f[1] == -1.0f && f[2] == 0.125f && fabsf(f[3] - 0.75f) < 1e-5f);
      got[device][3] = static_cast<uint32_t>(f[3] * 1000.0f + 0.5f);
    }
    set_accelerator(nullptr);
  }
  CHECK(got[1][0] == 128 && got[1][1] == 64 && got[1][2] >= 190 && got[1][2] <= 192);   // (0.5; 2.5 * 0.1; the depth 0.75)
  for (int k = 0; k < 4; ++k) CHECK(got[0][k] == got[1][k]);
  CHECK(a.live == 0);
}

// A mipmapped texture is sampled on the device from its levels (each written up once, and again when it changes); on a device without images it is the CPU's.
static void test_mipmapped_texture() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    GlContext gl(a, false, 32, 32, noaa());
    static const char* kVs = "attribute vec3 pos; varying vec2 uv; void main() { uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }";
    static const char* kFs = "precision mediump float; varying vec2 uv; uniform sampler2D tex; void main() { gl_FragColor = texture2D(tex, uv); }";
    const uint32_t prog = make_program(gl, kVs, kFs);
    gl.use_program(prog);
    quad_buffer(gl, prog, 0.0f);
    const uint32_t t = gl.create_texture();
    gl.bind_texture(0x0DE1, t);
    uint8_t px[16 * 16 * 4];
    for (uint8_t& b : px) b = 200;
    gl.tex_image(0x0DE1, 0, 0x1908, 16, 16, 1, 0, 0x1908, 0x1401, ConstByteView(px, sizeof px), true, false);
    gl.generate_mipmap(0x0DE1);
    gl.tex_parameter(0x0DE1, 0x2801, 0x2703);   // LINEAR_MIPMAP_LINEAR
    const int writes = ref.image_writes;
    gl.clear(0x4000);
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(gl.hardware_stats().gpu_draws == 1 && ref.image_writes == writes + 5);   // (16, 8, 4, 2, 1)
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(gl.hardware_stats().gpu_draws == 2 && ref.image_writes == writes + 5);
    gl.tex_sub_image(0x0DE1, 2, 0, 0, 0, 1, 1, 1, 0x1908, 0x1401, ConstByteView(px, 4), false);
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(gl.hardware_stats().gpu_draws == 3 && ref.image_writes == writes + 6);   // (level 2 alone)
    CHECK(pixel(gl, 16, 16) == 0xC8C8C8C8u);
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// The device's texture of a sampler is kept while nothing that could change it has happened (GlContext::set_texture_changes_followed): another texture bound,
// a draw into the texture and a change the caller announces are all seen; the uniforms' rows are the same whether they are written one by one or in stretches.
static void test_texture_answers_kept() {
  TestAllocator a;
  for (int followed = 1; followed >= 0; --followed) {
    TgsiAccel ref;
    ref.texture_levels = true;
    set_accelerator(&ref);
    {
      GlContext gl(a, true, 32, 32, noaa());
      gl.set_texture_changes_followed(followed != 0);
      static const char* kCopyVs = "attribute vec3 pos; varying vec2 uv; void main() { uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }";
      static const char* kCopyFs = "precision mediump float; varying vec2 uv; uniform sampler2D tex; uniform vec4 tint; void main() { gl_FragColor = texture2D(tex, uv) * tint; }";
      static const char* kSolidVs = "attribute vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }";
      static const char* kSolidFs = "precision mediump float; uniform vec4 color; void main() { gl_FragColor = color; }";
      const uint32_t copy = make_program(gl, kCopyVs, kCopyFs);
      const uint32_t solid = make_program(gl, kSolidVs, kSolidFs);
      const auto solid_texture = [&](uint8_t r, uint8_t g, uint8_t b) {
        const uint32_t t = gl.create_texture();
        gl.bind_texture(0x0DE1, t);
        uint8_t px[8 * 8 * 4];
        for (int i = 0; i < 64; ++i) px[i * 4] = r, px[i * 4 + 1] = g, px[i * 4 + 2] = b, px[i * 4 + 3] = 255;
        gl.tex_image(0x0DE1, 0, 0x1908, 8, 8, 1, 0, 0x1908, 0x1401, ConstByteView(px, sizeof px), true, false);
        gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
        gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
        return t;
      };
      const uint32_t red = solid_texture(255, 0, 0), blue = solid_texture(0, 0, 255);
      hw_textures_changed();      // (the textures were made: said, as the caller promised)
      gl.use_program(copy);
      quad_buffer(gl, copy, 0.0f);
      set_vec4(gl, copy, "tint", 1, 1, 1, 1);
      gl.bind_texture(0x0DE1, red);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFFFF0000u);
      gl.draw_arrays(4, 0, 6, 1);      // (the answer kept)
      CHECK(pixel(gl, 16, 16) == 0xFFFF0000u);
      // another texture in the unit: its own answer, and back
      gl.bind_texture(0x0DE1, blue);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFF0000FFu);
      gl.bind_texture(0x0DE1, red);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFFFF0000u);
      // the uniforms change between draws that take a kept answer
      set_vec4(gl, copy, "tint", 0.0f, 1, 1, 1);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFF000000u);
      set_vec4(gl, copy, "tint", 1, 1, 1, 1);
      // texels written, and said: the device has them
      const uint8_t green[4] = {0, 255, 0, 255};
      uint8_t all_green[8 * 8 * 4];
      for (int i = 0; i < 64; ++i) memcpy(all_green + i * 4, green, 4);
      gl.tex_sub_image(0x0DE1, 0, 0, 0, 0, 8, 8, 1, 0x1908, 0x1401, ConstByteView(all_green, sizeof all_green), false);
      hw_textures_changed();
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFF00FF00u);
      // a draw into the texture (no command the caller would announce): seen by the next draw that samples it
      const uint32_t fb = gl.create_framebuffer();
      gl.bind_framebuffer(0x8D40, fb);
      gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, red, 0, 0);
      CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
      gl.viewport(0, 0, 8, 8);
      gl.use_program(solid);
      quad_buffer(gl, solid, 0.0f);
      set_vec4(gl, solid, "color", 1, 1, 0, 1);
      gl.draw_arrays(4, 0, 6, 1);
      gl.bind_framebuffer(0x8D40, 0);
      gl.viewport(0, 0, 32, 32);
      gl.use_program(copy);
      quad_buffer(gl, copy, 0.0f);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFFFFFF00u);
      // ... and again, the texture now one the device drew into
      gl.bind_framebuffer(0x8D40, fb);
      gl.viewport(0, 0, 8, 8);
      gl.use_program(solid);
      quad_buffer(gl, solid, 0.0f);
      set_vec4(gl, solid, "color", 0, 1, 1, 1);
      gl.draw_arrays(4, 0, 6, 1);
      gl.bind_framebuffer(0x8D40, 0);
      gl.viewport(0, 0, 32, 32);
      gl.use_program(copy);
      quad_buffer(gl, copy, 0.0f);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFF00FFFFu);
      // a texture deleted and another made: the name's new texture is the one sampled
      gl.delete_object('t', blue);
      const uint32_t white = solid_texture(255, 255, 255);
      hw_textures_changed();
      gl.bind_texture(0x0DE1, white);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(pixel(gl, 16, 16) == 0xFFFFFFFFu);
      CHECK(gl.hardware_stats().cpu_draws == 0 && gl.get_error() == 0);
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// The uniforms' rows as the device gets them: floats in stretches, integers and booleans as float values, a row partly filled - checked on the device and on
// the CPU.
static void test_uniform_rows_in_stretches() {
  TestAllocator a;
  for (int device = 1; device >= 0; --device) {
    TgsiAccel ref;
    set_accelerator(device ? &ref : nullptr);
    {
      GlContext gl(a, true, 32, 32, noaa());
      static const char* kVs = "attribute vec3 pos; uniform mat4 m; uniform vec2 shift; uniform float scale; void main() { gl_Position = m * vec4(pos.xy * scale + shift, pos.z, 1.0); }";
      static const char* kFs = "precision mediump float; uniform vec3 parts[3]; uniform int which; uniform bool dim; uniform vec4 extra; uniform float gain;\n"
                               "void main() { vec3 c = parts[0] * 0.0; for (int i = 0; i < 3; ++i) if (i == which) c = parts[i]; gl_FragColor = vec4(c * gain * (dim ? 0.5 : 1.0), 1.0) + extra; }";
      const uint32_t prog = make_program(gl, kVs, kFs);
      gl.use_program(prog);
      quad_buffer(gl, prog, 0.0f);
      const auto setf = [&](const char* name, uint32_t cols, uint32_t rows, uint32_t count, const float* values) {
        uint32_t bits[16];
        memcpy(bits, values, uint64_t{cols} * rows * count * 4);
        gl.uniform(gl.get_uniform_location(prog, name), 'f', cols, rows, count, bits);
      };
      const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      setf("m", 4, 4, 1, m);
      const float shift[2] = {0, 0}, scale = 1, gain = 1, extra[4] = {0, 0, 0, 0};
      setf("shift", 1, 2, 1, shift);
      setf("scale", 1, 1, 1, &scale);
      setf("gain", 1, 1, 1, &gain);
      setf("extra", 1, 4, 1, extra);
      const float parts[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
      setf("parts", 1, 3, 3, parts);
      for (int which = 0; which < 3; ++which)
        for (int dim = 0; dim < 2; ++dim) {
          const uint32_t w = static_cast<uint32_t>(which), d = static_cast<uint32_t>(dim);
          gl.uniform(gl.get_uniform_location(prog, "which"), 'i', 1, 1, 1, &w);
          gl.uniform(gl.get_uniform_location(prog, "dim"), 'i', 1, 1, 1, &d);
          gl.clear(0x4000);
          gl.draw_arrays(4, 0, 6, 1);
          const uint32_t px = pixel(gl, 16, 16);
          const uint32_t at = 16 - 8 * static_cast<uint32_t>(which), level = (px >> at) & 0xFF;      // (parts[which]: red, green or blue alone)
          CHECK((dim ? level == 0x7F || level == 0x80 : level == 0xFF) && (px & ~(0xFFu << at)) == 0xFF000000u);
        }
      if (device) CHECK(gl.hardware_stats().gpu_draws == 6 && gl.hardware_stats().cpu_draws == 0);
      CHECK(gl.get_error() == 0);
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// Instanced draws (gl_InstanceID and an attribute with a divisor), per-buffer colour masks and polygon offset on the device, against the same scene on the CPU.
static void test_instancing_and_buffer_state() {
  TestAllocator a;
  std::vector<uint32_t> got[2];
  for (int device = 1; device >= 0; --device) {
    TgsiAccel ref;
    set_accelerator(device ? &ref : nullptr);
    {
      GlContext gl(a, true, 32, 32, noaa());
      static const char* kVs = "#version 300 es\nin vec3 pos; in vec4 tint; out vec4 c;\n"
                               "void main() { c = tint; gl_Position = vec4(pos.x * 0.25 - 0.75 + float(gl_InstanceID) * 0.5, pos.y, pos.z, 1.0); }";
      static const char* kFs = "#version 300 es\nprecision highp float; in vec4 c; layout(location = 0) out vec4 a; layout(location = 1) out vec4 b;\n"
                               "void main() { a = c; b = c.bgra; }";
      const uint32_t prog = make_program(gl, kVs, kFs);
      const uint32_t t0 = rgba_texture(gl, 32, 32), t1 = rgba_texture(gl, 32, 32);
      const uint32_t fb = gl.create_framebuffer();
      gl.bind_framebuffer(0x8D40, fb);
      gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, t0, 0, 0);
      gl.framebuffer_texture(0x8D40, 0x8CE1, 0x0DE1, t1, 0, 0);
      const uint32_t bufs[2] = {0x8CE0, 0x8CE1};
      gl.draw_buffers(ArrayView<const uint32_t>(bufs, 2));
      gl.clear_color(0.5f, 0.5f, 0.5f, 0.5f);
      gl.clear(0x4000);
      gl.use_program(prog);
      quad_buffer(gl, prog, 0.0f);
      // per instance: a colour for every second instance (divisor 2)
      const float tints[] = {1, 0, 0, 1, 0, 0, 1, 1};
      const uint32_t tb = gl.create_buffer();
      gl.bind_buffer(0x8892, tb);
      gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(tints), sizeof tints), 0, 0x88E4);
      const int32_t tl = gl.get_attrib_location(prog, "tint");
      gl.enable_vertex_attrib(static_cast<uint32_t>(tl), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(tl), 4, 0x1406, false, 16, 0, false);
      gl.vertex_attrib_divisor(static_cast<uint32_t>(tl), 2);
      // draw buffer 1 keeps its green and alpha (glColorMaski)
      gl.desktop.active = true;
      gl.desktop.per_buffer_masks = true;
      gl.desktop.color_mask[1] = 1 | 4;
      gl.draw_arrays(4, 0, 6, 4);
      if (device) CHECK(ref.image_draws == 1 && gl.hardware_stats().cpu_draws == 0);
      gl.desktop.per_buffer_masks = false;
      gl.desktop.active = false;
      for (uint32_t buffer = 0; buffer < 2; ++buffer) {
        gl.read_buffer(0x8CE0 + buffer);
        for (int x = 2; x < 32; x += 4) got[device].push_back(pixel(gl, x, 16));
      }
    }
    set_accelerator(nullptr);
  }
  CHECK(got[0].size() == 16 && got[0] == got[1]);
  CHECK(got[1].size() == 16 && got[1][0] == 0xFFFF0000u && got[1][6] == 0xFF0000FFu);      // (instances 0, 1 red; 2, 3 blue)
  CHECK(got[1].size() == 16 && got[1][8] == 0x800080FFu);      // (buffer 1, instance 0: c.bgra is blue; red and blue written, green and alpha kept at 0.5)
  CHECK(a.live == 0);
}

// A framebuffer object with only a depth image, drawn with per-buffer colour masks on (glColorMaski): the draw is the device's, with no colour channel written.
static void test_depth_only_framebuffer() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    GlContext gl(a, true, 32, 32, noaa());
    static const char* kSolidVs = "attribute vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }";
    static const char* kSolidFs = "precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }";
    const uint32_t solid = make_program(gl, kSolidVs, kSolidFs);
    const uint32_t rb = gl.create_renderbuffer();
    gl.bind_renderbuffer(rb);
    gl.renderbuffer_storage(0x81A5, 32, 32, 0);   // DEPTH_COMPONENT16
    const uint32_t fb = gl.create_framebuffer();
    gl.bind_framebuffer(0x8D40, fb);
    gl.framebuffer_renderbuffer(0x8D40, 0x8D00, rb);
    const uint32_t none = 0;
    gl.draw_buffers(ArrayView<const uint32_t>(&none, 1));
    gl.read_buffer(0);
    CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
    gl.clear(0x100);
    gl.enable(0x0B71, true);   // DEPTH_TEST
    gl.use_program(solid);
    quad_buffer(gl, solid, 0.0f);
    gl.desktop.active = true;
    gl.desktop.per_buffer_masks = true;
    const uint64_t cpu0 = gl.hardware_stats().cpu_draws, draws0 = ref.image_draws;
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(gl.hardware_stats().cpu_draws == cpu0 && ref.image_draws == draws0 + 1);
    CHECK(ref.last_image_mask == 0);
    gl.desktop.per_buffer_masks = false;
    gl.desktop.active = false;
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// A desktop GL program of the stages given (nullptr: not there).
static uint32_t make_stage_program(GlContext& gl, const char* vs, const char* tcs, const char* tes, const char* gs, const char* fs) {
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

// Programs with geometry and tessellation stages: translated again for another patch size, a primitive the program does not take is the CPU's error, and what
// the translation refuses (or a device without the stages) leaves the draw to the CPU, saying why.
static void test_stage_programs() {
  TestAllocator a;
  TgsiAccel ref;
  set_accelerator(&ref);
  {
    GlContext gl(a, true, 32, 32, noaa());
    gl.desktop.active = true;
    const char* vs = "#version 400 core\nin vec2 pos; out vec4 v;\nvoid main(){ v = vec4(pos * 0.5 + 0.5, 0.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); }\n";
    const char* fs = "#version 400 core\nin vec4 g; out vec4 o;\nvoid main(){ o = g; }\n";
    const char* tes = "#version 400 core\nlayout(triangles) in;\nin vec4 v[]; out vec4 g;\nvoid main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = v[0]; }\n";
    const char* tes_coord = "#version 400 core\nlayout(triangles) in;\nout vec4 g;\nvoid main(){ vec3 c = gl_TessCoord; gl_Position = gl_in[0].gl_Position * c.x + gl_in[1].gl_Position * c.y + gl_in[2].gl_Position * c.z; g = vec4(c, 1.0); }\n";
    const char* gs_tri = "#version 400 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\nin vec4 v[]; out vec4 g;\nvoid main(){ for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; g = v[i]; EmitVertex(); } }\n";
    const float verts[12] = {-1, -1, 1, -1, -1, 1, 1, 1, 1, -1, -1, 1};
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
    const auto use = [&](uint32_t p) {
      gl.use_program(p);
      const int32_t l = gl.get_attrib_location(p, "pos");
      gl.enable_vertex_attrib(static_cast<uint32_t>(l), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(l), 2, 0x1406, false, 8, 0, false);
    };
    gl.clear_color(0, 0, 0, 1);
    gl.clear(0x4000);
    // an evaluation stage alone: the program is made for the draw's patch size, and made again for another
    use(make_stage_program(gl, vs, nullptr, tes, nullptr, fs));
    gl.desktop.patch_vertices = 3;
    gl.draw_arrays(0xE, 0, 6, 1);
    const size_t made = ref.progs.size();
    CHECK(gl.hardware_stats().gpu_draws == 1 && made >= 1);
    gl.draw_arrays(0xE, 0, 6, 1);
    CHECK(gl.hardware_stats().gpu_draws == 2 && ref.progs.size() == made);
    gl.desktop.patch_vertices = 6;
    gl.draw_arrays(0xE, 0, 6, 1);
    CHECK(gl.hardware_stats().gpu_draws == 3 && ref.progs.size() == made + 1);
    gl.desktop.patch_vertices = 3;
    // a geometry stage that takes triangles, drawn with lines: GL's error, from the CPU path
    use(make_stage_program(gl, vs, nullptr, nullptr, gs_tri, fs));
    CHECK(gl.get_error() == 0);
    gl.draw_arrays(1, 0, 6, 1);
    CHECK(gl.get_error() == 0x502 && gl.hardware_stats().gpu_draws == 3);
    gl.clear(0x4000);      // (the refused draw left the device picture behind the CPU's)
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(gl.get_error() == 0 && gl.hardware_stats().gpu_draws == 4);
    // Vertex streams: the device takes a geometry shader with outputs on several streams.
    use(make_stage_program(gl, vs, nullptr, nullptr,
                           "#version 400 core\nlayout(points) in; layout(points, max_vertices = 2) out;\nin vec4 v[]; out vec4 g; layout(stream = 1) out vec4 s;\nvoid main(){ gl_Position = gl_in[0].gl_Position; g = v[0]; EmitVertex(); s = v[0]; EmitStreamVertex(1); }\n",
                           fs));
    const uint64_t before_streams = gl.hardware_stats().gpu_draws;
    gl.draw_arrays(0, 0, 6, 1);
    CHECK(gl.get_error() == 0 && gl.hardware_stats().gpu_draws == before_streams + 1);
  }
  {
    // a device without the stages: the CPU draws
    ref.stages = false;
    GlContext gl(a, true, 32, 32, noaa());
    gl.desktop.active = true;
    const uint32_t p = make_stage_program(gl, "#version 400 core\nin vec2 pos; out vec4 v;\nvoid main(){ v = vec4(1.0); gl_Position = vec4(pos, 0.0, 1.0); }\n", nullptr, nullptr,
                                          "#version 400 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\nin vec4 v[]; out vec4 g;\nvoid main(){ for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; g = v[i]; EmitVertex(); } }\n",
                                          "#version 400 core\nin vec4 g; out vec4 o;\nvoid main(){ o = g; }\n");
    const float verts[6] = {-1, -1, 1, -1, -1, 1};
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), sizeof verts), 0, 0x88E4);
    gl.use_program(p);
    const int32_t l = gl.get_attrib_location(p, "pos");
    gl.enable_vertex_attrib(static_cast<uint32_t>(l), true);
    gl.vertex_attrib_pointer(static_cast<uint32_t>(l), 2, 0x1406, false, 8, 0, false);
    gl.clear(0x4000);
    gl.draw_arrays(4, 0, 3, 1);
    const char* why = gl.hardware_stats().last_refusal;
    CHECK(gl.hardware_stats().gpu_draws == 0 && why && strstr(why, "device without them"));
    CHECK(pixel(gl, 4, 4) == 0xFFFFFFFFu);      // (drawn on the CPU)
  }
  set_accelerator(nullptr);
  CHECK(a.live == 0);
}

// AccelLimits::depth_transfer: draws move between the CPU and the device with the depth test, in the default framebuffer and in a framebuffer object, and neither
// misses the depth the other drew (the CPU's is written up before the device draws, the device's comes back before the CPU draws).
static void test_depth_transfer() {
  TestAllocator a;
  for (int fbo = 0; fbo <= 1; ++fbo) {
    TgsiAccel ref;
    ref.depth_transfer = true;
    set_accelerator(&ref);
    {
      GlContext gl(a, true, 64, 64, noaa());
      static const char* kSolidVs = "attribute vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }";
      static const char* kSolidFs = "precision mediump float; uniform vec4 color; void main() { gl_FragColor = color; }";
      const uint32_t solid = make_program(gl, kSolidVs, kSolidFs);
      if (fbo) {
        const uint32_t tex = rgba_texture(gl, 64, 64);
        const uint32_t rb = gl.create_renderbuffer();
        gl.bind_renderbuffer(rb);
        gl.renderbuffer_storage(0x81A5, 64, 64, 0);   // DEPTH_COMPONENT16
        const uint32_t fb = gl.create_framebuffer();
        gl.bind_framebuffer(0x8D40, fb);
        gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, tex, 0, 0);
        gl.framebuffer_renderbuffer(0x8D40, 0x8D00, rb);
        CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
      }
      gl.use_program(solid);
      gl.clear_color(0, 0, 0, 1);
      gl.clear(0x4000 | 0x100);
      gl.enable(0x0B71, true);   // DEPTH_TEST
      // the CPU (the stencil test, which the default framebuffer's device target has not and a framebuffer object without a stencil image passes on the CPU): red, depth 0.5, the left half
      quad_buffer(gl, solid, 0.0f);
      set_vec4(gl, solid, "color", 1, 0, 0, 1);
      gl.enable(0x0B90, true);
      gl.viewport(0, 0, 32, 64);
      const uint64_t cpu0 = gl.hardware_stats().cpu_draws, gpu0 = gl.hardware_stats().gpu_draws;
      gl.draw_arrays(4, 0, 6, 1);
      gl.enable(0x0B90, false);
      CHECK(gl.hardware_stats().cpu_draws == cpu0 + 1);
      // the device: green at depth 0.75 over everything - behind the CPU's red
      gl.viewport(0, 0, 64, 64);
      quad_buffer(gl, solid, 0.5f);
      set_vec4(gl, solid, "color", 0, 1, 0, 1);
      gl.draw_arrays(4, 0, 6, 1);
      CHECK(gl.hardware_stats().gpu_draws == gpu0 + 1);
      CHECK(ref.depth_writes >= 1);
      // the CPU again: blue at depth 0.875, behind both
      quad_buffer(gl, solid, 0.75f);
      set_vec4(gl, solid, "color", 0, 0, 1, 1);
      gl.enable(0x0B90, true);
      gl.draw_arrays(4, 0, 6, 1);
      gl.enable(0x0B90, false);
      CHECK(gl.hardware_stats().cpu_draws == cpu0 + 2);
      CHECK(ref.depth_reads >= 1);
      CHECK(pixel(gl, 10, 10) == 0xFFFF0000u);   // red: in front of the green and the blue
      CHECK(pixel(gl, 50, 10) == 0xFF00FF00u);   // green: the device's depth kept the blue out
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// AccelLimits::texture_levels: a compressed texture goes to the device as its blocks (and is never decoded on the CPU for it), a DXT1 image without alpha that has
// transparent texels goes decoded (GL reads them as opaque black, the device's BC1 as transparent), a sub-image sends the blocks again, and texelFetch draws on the
// device - each against the CPU.
static void test_device_compressed_textures() {
  TestAllocator a;
  for (int device = 1; device >= 0; --device) {
    TgsiAccel ref;
    ref.texture_levels = true;
    set_accelerator(device ? &ref : nullptr);
    {
      GlContext gl(a, true, 32, 32, noaa());
      static const char* kVs = "attribute vec3 pos; varying vec2 uv; void main() { uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }";
      static const char* kFs = "precision mediump float; varying vec2 uv; uniform sampler2D tex; void main() { gl_FragColor = texture2D(tex, uv); }";
      const uint32_t prog = make_program(gl, kVs, kFs);
      gl.use_program(prog);
      quad_buffer(gl, prog, 0.0f);
      // 8 x 8 DXT1 with alpha: red blocks (colour 0 red > colour 1 blue, index 0)
      uint8_t blocks[4 * 8];
      for (int b = 0; b < 4; ++b) {
        uint8_t* p = blocks + b * 8;
        p[0] = 0x00, p[1] = 0xF8, p[2] = 0x1F, p[3] = 0x00, p[4] = p[5] = p[6] = p[7] = 0;
      }
      const uint32_t t = gl.create_texture();
      gl.bind_texture(0x0DE1, t);
      gl.compressed_tex_image(0x0DE1, 0, 0x83F1, 8, 8, 1, 0, ConstByteView(blocks, sizeof blocks), false);
      gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
      gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
      CHECK(gl.get_error() == 0);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      if (device) CHECK(gl.hardware_stats().gpu_draws == 1 && ref.block_writes == 1);
      CHECK(pixel(gl, 4, 4) == 0xFFFF0000u && pixel(gl, 28, 28) == 0xFFFF0000u);
      // a block of blue (index 1): the blocks go up again
      const uint8_t blue[8] = {0x00, 0xF8, 0x1F, 0x00, 0x55, 0x55, 0x55, 0x55};
      gl.compressed_tex_sub_image(0x0DE1, 0, 4, 4, 0, 4, 4, 1, 0x83F1, ConstByteView(blue, sizeof blue), false);
      gl.draw_arrays(4, 0, 6, 1);
      if (device) CHECK(gl.hardware_stats().gpu_draws == 2 && ref.block_writes == 2);
      CHECK(pixel(gl, 4, 4) == 0xFFFF0000u && pixel(gl, 28, 28) == 0xFF0000FFu);
      // RGB DXT1 with a transparent texel (colour 0 <= colour 1, index 3): decoded for the device, black and opaque
      uint8_t rgb[4 * 8];
      for (int b = 0; b < 4; ++b) {
        uint8_t* p = rgb + b * 8;
        p[0] = 0x1F, p[1] = 0x00, p[2] = 0x00, p[3] = 0xF8, p[4] = p[5] = p[6] = p[7] = 0xFF;      // (colour 0 blue < colour 1 red: three colours, index 3 everywhere)
      }
      const uint32_t t2 = gl.create_texture();
      gl.bind_texture(0x0DE1, t2);
      gl.compressed_tex_image(0x0DE1, 0, 0x83F0, 8, 8, 1, 0, ConstByteView(rgb, sizeof rgb), false);
      gl.tex_parameter(0x0DE1, 0x2801, 0x2600);
      gl.tex_parameter(0x0DE1, 0x2800, 0x2600);
      const int blocks_before = ref.block_writes;
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      if (device) CHECK(gl.hardware_stats().gpu_draws == 3 && ref.block_writes == blocks_before);
      CHECK(pixel(gl, 10, 10) == 0xFF000000u);
      // texelFetch (GLSL ES 3.00) of the first texture: the device's TXF
      gl.bind_texture(0x0DE1, t);
      static const char* kVs3 = "#version 300 es\nin vec3 pos; void main() { gl_Position = vec4(pos, 1.0); }";
      static const char* kFs3 = "#version 300 es\nprecision mediump float; uniform sampler2D tex; out vec4 o;\nvoid main() { o = texelFetch(tex, ivec2(gl_FragCoord.xy) / 4, 0); }";
      const uint32_t fetch = make_program(gl, kVs3, kFs3);
      gl.use_program(fetch);
      quad_buffer(gl, fetch, 0.0f);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      if (device && gl.hardware_stats().gpu_draws != 4) printf("texelFetch: %s\n", gl.hardware_stats().last_refusal ? gl.hardware_stats().last_refusal : "-");
      if (device) CHECK(gl.hardware_stats().gpu_draws == 4);
      if (pixel(gl, 2, 2) != 0xFFFF0000u || pixel(gl, 30, 30) != 0xFF0000FFu) printf("texelFetch (%s): %08x %08x\n", device ? "device" : "cpu", pixel(gl, 2, 2), pixel(gl, 30, 30));
      CHECK(pixel(gl, 2, 2) == 0xFFFF0000u && pixel(gl, 30, 30) == 0xFF0000FFu);
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// Occlusion queries run on the device: draws stay on the GPU while a query is active, and the result is the device's sample count (or predicate).
static void test_occlusion_queries() {
  TestAllocator a;
  const uint64_t kPixels = 32 * 32;
  const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "#version 150\nout vec4 o; void main(){ o = vec4(1.0, 0.0, 0.0, 1.0); }\n";
  for (int device = 1; device >= 0; --device) {
    TgsiAccel ref;
    set_accelerator(device ? &ref : nullptr);
    {
      GlContext gl(a, true, 32, 32, noaa());
      gl.desktop.active = true;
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
      gl.end_query(0x8914);
      uint64_t result = 0, available = 0;
      CHECK(gl.query_result(q, 0x8866, &result));
      CHECK(gl.query_result(q, 0x8867, &available) && available == 1);
      CHECK(result == kPixels);
      if (device) {
        CHECK(ref.queries.size() == 1 && ref.queries[0].samples == kPixels);
        CHECK(gl.hardware_stats().gpu_draws == 1 && gl.hardware_stats().cpu_draws == 0);
        CHECK(gl.hardware_stats().last_refusal == nullptr);
      }
      // The predicate targets are 1 when any sample passed, 0 when none did.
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
      if (device) CHECK(gl.hardware_stats().gpu_draws == 3 && gl.hardware_stats().cpu_draws == 0);
      gl.delete_object('q', q);
      CHECK(gl.get_error() == 0);
    }
    set_accelerator(nullptr);
  }
  // A device without occlusion queries keeps the draw on the CPU and counts its samples there.
  {
    TgsiAccel ref;
    ref.query_support = false;
    set_accelerator(&ref);
    {
      GlContext gl(a, true, 32, 32, noaa());
      gl.desktop.active = true;
      const uint32_t p = make_program(gl, vs, fs);
      gl.use_program(p);
      const float v[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
      const uint32_t buf = gl.create_buffer();
      gl.bind_buffer(0x8892, buf);
      gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
      const int32_t pl = gl.get_attrib_location(p, "pos");
      gl.enable_vertex_attrib(static_cast<uint32_t>(pl), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(pl), 2, 0x1406, false, 8, 0, false);
      const uint32_t q = gl.create_query();
      gl.begin_query(0x8914, q);
      gl.draw_arrays(4, 0, 6, 1);
      gl.end_query(0x8914);
      uint64_t result = 0;
      CHECK(gl.query_result(q, 0x8866, &result) && result == kPixels);
      CHECK(gl.hardware_stats().cpu_draws == 1 && gl.hardware_stats().gpu_draws == 0);
      gl.delete_object('q', q);
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// Conditional rendering: draws and clears between Begin and End are discarded when the occlusion query's result is 0 or false; device draws are predicated
// through the accelerator and skipped without executing, CPU paths skip them too.
static void test_conditional_render() {
  TestAllocator a;
  const uint64_t kPixels = 32 * 32;
  const char* vs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "#version 150\nout vec4 o; void main(){ o = vec4(1.0, 0.0, 0.0, 1.0); }\n";
  for (int device = 1; device >= 0; --device) {
    TgsiAccel ref;
    set_accelerator(device ? &ref : nullptr);
    {
      GlContext gl(a, true, 32, 32, noaa());
      gl.desktop.active = true;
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
      const uint32_t q = gl.create_query(), q2 = gl.create_query();
      CHECK(q != 0 && q2 != 0);
      // A query that passed no samples: the conditional clear and draws are discarded (the draw even across a readback/flush).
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
      gl.begin_query(0x8914, q2);
      gl.draw_arrays(4, 0, 6, 1);
      gl.end_query(0x8914);
      gl.end_conditional_render();
      CHECK(pixel(gl, 16, 16) == 0xFF0000FFu);
      uint64_t counted = 1;
      CHECK(gl.query_result(q2, 0x8866, &counted) && counted == 0);
      // A query that passed samples: the clear and draw run.
      gl.begin_query(0x8914, q);
      gl.draw_arrays(4, 0, 6, 1);
      gl.end_query(0x8914);
      uint64_t result = 0;
      CHECK(gl.query_result(q, 0x8866, &result) && result == kPixels);
      gl.clear_color(0, 0, 1, 1);
      gl.clear(0x4000);
      gl.begin_conditional_render(q, 0x8E13);
      gl.clear_color(0, 1, 0, 1);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      gl.end_conditional_render();
      CHECK(pixel(gl, 16, 16) == 0xFFFF0000u);
      CHECK(gl.get_error() == 0);
      // Errors: a bad mode, an id that is no query object, nesting, an unmatched end, and a query that is not an occlusion query.
      gl.begin_conditional_render(q, 0x1234);
      CHECK(gl.get_error() == 0x500);      // GL_INVALID_ENUM
      gl.begin_conditional_render(9999, 0x8E13);
      CHECK(gl.get_error() == 0x501);      // GL_INVALID_VALUE
      gl.begin_conditional_render(q, 0x8E13);
      gl.begin_conditional_render(q, 0x8E13);
      CHECK(gl.get_error() == 0x502);      // GL_INVALID_OPERATION
      gl.end_conditional_render();
      gl.end_conditional_render();
      CHECK(gl.get_error() == 0x502);
      gl.begin_query(0x88BF, q);      // GL_TIME_ELAPSED
      gl.end_query(0x88BF);
      gl.begin_conditional_render(q, 0x8E13);
      CHECK(gl.get_error() == 0x502);
      gl.delete_object('q', q);
      gl.delete_object('q', q2);
    }
    set_accelerator(nullptr);
  }
  CHECK(a.live == 0);
}

// The newly supported GPU draw states: alpha test, logic ops, point sizes and sprites, flat first vertex, fragment gl_PrimitiveID, wide lines and multisampled framebuffer objects.
// Each runs on the TGSI reference device and on the CPU rasterizer and must give the same picture.
static void test_device_draw_states() {
  TestAllocator a;
  auto compare = [&](const char* name, auto&& setup) {
    uint8_t cpu[32 * 32 * 4] = {}, gpu[32 * 32 * 4] = {};
    for (int device = 1; device >= 0; --device) {
      TgsiAccel ref;
      set_accelerator(device ? &ref : nullptr);
      {
        GlContext gl(a, true, 32, 32, noaa());
        gl.desktop.active = true;
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000 | 0x100);
        setup(gl, device);
        uint8_t* dst = device ? gpu : cpu;
        gl.read_pixels(0, 0, 32, 32, 0x1908, 0x1401, ByteView(dst, sizeof cpu));
        if (device) {
          if (gl.hardware_stats().gpu_draws == 0 || gl.hardware_stats().last_refusal)
            printf("%s: device refused (%s)\n", name, gl.hardware_stats().last_refusal ? gl.hardware_stats().last_refusal : "-");
          CHECK(gl.hardware_stats().gpu_draws >= 1);
          CHECK(ref.refused == 0);
        }
        CHECK(gl.get_error() == 0);
      }
      set_accelerator(nullptr);
    }
    if (memcmp(cpu, gpu, sizeof cpu) != 0) {
      printf("%s: CPU and device differ\n", name);
      ++g_failed;
    }
  };
  const auto bind = [&](GlContext& gl, uint32_t p, const char* names[], const int sizes[], const uint32_t offsets[], uint32_t stride, const float* verts, size_t bytes) {
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), bytes), 0, 0x88E4);
    for (int i = 0; names[i]; ++i) {
      const int32_t l = gl.get_attrib_location(p, StringView(names[i]));
      if (l < 0) continue;
      gl.enable_vertex_attrib(static_cast<uint32_t>(l), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(l), sizes[i], 0x1406, false, stride, offsets[i], false);
    }
  };
  static const char* kVsCol = "#version 150\nin vec2 pos; in vec4 col; out vec4 c; void main(){ c = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  static const char* kFsCol = "#version 150\nin vec4 c; out vec4 o; void main(){ o = c; }\n";
  static const char* kQuad[] = {"pos", "col", nullptr};
  static const int kQuadSizes[] = {2, 4};
  static const uint32_t kQuadOff[] = {0, 8};
  compare("alpha test", [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVsCol, kFsCol);
    gl.use_program(p);
    const float v[] = {-1, -1, 1, 0, 0, 0.2f,  1, -1, 1, 0, 0, 0.8f,  1, 1, 1, 0, 0, 0.8f,
                       -1, -1, 1, 0, 0, 0.2f,  1, 1, 1, 0, 0, 0.8f, -1, 1, 1, 0, 0, 0.2f};
    bind(gl, p, kQuad, kQuadSizes, kQuadOff, 24, v, sizeof v);
    gl.desktop.alpha_test = true;
    gl.desktop.alpha_func = 0x0204;   // GL_GREATER
    gl.desktop.alpha_ref = 0.5f;
    gl.draw_arrays(4, 0, 6, 1);
  });
  compare("logic op", [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVsCol, kFsCol);
    gl.use_program(p);
    const float v[] = {-1, -1, 0.5f, 0.25f, 0.75f, 1,  1, -1, 0.5f, 0.25f, 0.75f, 1,  1, 1, 0.5f, 0.25f, 0.75f, 1,
                       -1, -1, 0.5f, 0.25f, 0.75f, 1,  1, 1, 0.5f, 0.25f, 0.75f, 1, -1, 1, 0.5f, 0.25f, 0.75f, 1};
    bind(gl, p, kQuad, kQuadSizes, kQuadOff, 24, v, sizeof v);
    gl.clear_color(0.1f, 0.2f, 0.3f, 1.0f);
    gl.clear(0x4000);
    gl.desktop.logic_op = true;
    gl.desktop.logic_mode = 0x1506;   // GL_XOR
    gl.draw_arrays(4, 0, 6, 1);
  });
  compare("point size and point sprite", [&](GlContext& gl, int) {
    static const char* kVs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); gl_PointSize = 4.0; }\n";
    static const char* kFs = "#version 150\nout vec4 o; void main(){ o = vec4(gl_PointCoord, 0.5, 1.0); }\n";
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const float v[] = {0, 0};
    static const char* names[] = {"pos", nullptr};
    static const int sizes[] = {2};
    static const uint32_t offs[] = {0};
    bind(gl, p, names, sizes, offs, 8, v, sizeof v);
    gl.desktop.point_size_from_program = true;
    gl.desktop.point_sprite = true;
    gl.desktop.point_max = 64.0f;
    gl.draw_arrays(0, 0, 1, 1);
  });
  compare("flat first vertex", [&](GlContext& gl, int) {
    static const char* kVs = "#version 150\nin vec2 pos; in vec4 col; flat out vec4 c; void main(){ c = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
    static const char* kFs = "#version 150\nflat in vec4 c; out vec4 o; void main(){ o = c; }\n";
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const float v[] = {-1, -1, 1, 0, 0, 1,  1, -1, 0, 1, 0, 1,  0, 1, 0, 0, 1, 1};
    bind(gl, p, kQuad, kQuadSizes, kQuadOff, 24, v, sizeof v);
    gl.desktop.first_vertex_convention = true;
    gl.draw_arrays(4, 0, 3, 1);
  });
  compare("fragment primitive id", [&](GlContext& gl, int) {
    static const char* kVs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
    static const char* kFs = "#version 150\nout vec4 o; void main(){ o = vec4(float(gl_PrimitiveID) * 0.25, 0.5, 0.25, 1.0); }\n";
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const float v[] = {-1, -1, 1, -1, 1, 1,  -1, -1, 1, 1, -1, 1};
    static const char* names[] = {"pos", nullptr};
    static const int sizes[] = {2};
    static const uint32_t offs[] = {0};
    bind(gl, p, names, sizes, offs, 8, v, sizeof v);
    gl.draw_arrays(4, 0, 6, 1);
  });
  compare("fragment primitive id divisors", [&](GlContext& gl, int) {
    static const char* kVs = "#version 150\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
    static const char* kFs = "#version 150\nout vec4 o; void main(){ o = vec4(float(gl_PrimitiveID) * 0.25, 0.5, 0.25, 1.0); }\n";
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    // four triangles: two quads, left and right (each two triangles is one primitive with divisor 2)
    const float v[] = {-1, -1, 0, -1, 0, 1,  -1, -1, 0, 1, -1, 1,   0, -1, 1, -1, 1, 1,  0, -1, 1, 1, 0, 1};
    static const char* names[] = {"pos", nullptr};
    static const int sizes[] = {2};
    static const uint32_t offs[] = {0};
    bind(gl, p, names, sizes, offs, 8, v, sizeof v);
    // three regions in one frame, each draw with another divisor: the program is translated again for each
    gl.viewport(0, 0, 10, 32);
    gl.desktop.primitive_id_divisor = 1;
    gl.draw_arrays(4, 0, 3, 1);      // left third: id 0
    gl.viewport(11, 0, 10, 32);
    gl.desktop.primitive_id_divisor = 2;
    gl.draw_arrays(4, 0, 12, 1);     // middle third: ids 0 and 1 (four triangles, two each)
    gl.viewport(22, 0, 10, 32);
    gl.desktop.primitive_id_divisor = 0;
    gl.draw_arrays(4, 0, 3, 1);      // right third: polygon, id 0
    gl.desktop.primitive_id_divisor = 1;
    gl.viewport(0, 0, 32, 32);
  });
  compare("wide lines", [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVsCol, kFsCol);
    gl.use_program(p);
    const float v[] = {-0.5f, -0.5f, 1, 1, 0, 1,  0.5f, 0.5f, 1, 1, 0, 1};
    bind(gl, p, kQuad, kQuadSizes, kQuadOff, 24, v, sizeof v);
    gl.line_width(1.4f);
    gl.draw_arrays(1, 0, 2, 1);
  });
  compare("multisampled framebuffer object", [&](GlContext& gl, int) {
    static const char* kVs = "#version 150\nin vec2 pos; in vec4 col; out vec4 c; void main(){ c = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
    static const char* kFs = "#version 150\nin vec4 c; out vec4 o; void main(){ o = c; }\n";
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const uint32_t rb = gl.create_renderbuffer();
    gl.bind_renderbuffer(rb);
    gl.renderbuffer_storage(0x8058, 32, 32, 4);
    const uint32_t drb = gl.create_renderbuffer();
    gl.bind_renderbuffer(drb);
    gl.renderbuffer_storage(0x88F0, 32, 32, 4);
    const uint32_t fb = gl.create_framebuffer();
    gl.bind_framebuffer(0x8D40, fb);
    gl.framebuffer_renderbuffer(0x8D40, 0x8CE0, rb);
    gl.framebuffer_renderbuffer(0x8D40, 0x8D00, drb);
    gl.framebuffer_renderbuffer(0x8D40, 0x8D20, drb);
    CHECK(gl.check_framebuffer_status(0x8D40) == 0x8CD5);
    gl.clear_color(0, 0, 1, 1);
    gl.clear(0x4000 | 0x100);
    const float v[] = {-1, -1, 1, 0, 0, 1,  1, -1, 0, 1, 0, 1,  1, 1, 0, 0, 1, 1,
                       -1, -1, 1, 0, 0, 1,  1, 1, 0, 0, 1, 1, -1, 1, 1, 1, 0, 1};
    bind(gl, p, kQuad, kQuadSizes, kQuadOff, 24, v, sizeof v);
    gl.viewport(0, 0, 32, 32);
    gl.draw_arrays(4, 0, 6, 1);
    gl.bind_framebuffer(0x8D40, 0);
    gl.blit_framebuffer(0, 0, 32, 32, 0, 0, 32, 32, 0x4000, 0x2600);
  });
  CHECK(a.live == 0);
}

// Flat varyings on a device that can only take the first vertex (AccelLimits::provoking_last false): GL_FIRST_VERTEX_CONVENTION needs no rotation,
// GL_LAST_VERTEX_CONVENTION rotates the draw's primitives, and a geometry stage's last-vertex flat varying is refused (it cannot be rotated).
static void test_flat_first_without_provoking_select() {
  TestAllocator a;
  const auto compare = [&](const char* name, bool expect_refused, auto&& setup) {
    uint8_t cpu[32 * 32 * 4] = {}, gpu[32 * 32 * 4] = {};
    for (int device = 1; device >= 0; --device) {
      TgsiAccel ref;
      ref.provoke_last = false;
      set_accelerator(device ? &ref : nullptr);
      {
        GlContext gl(a, true, 32, 32, noaa());
        gl.desktop.active = true;
        gl.clear_color(0, 0, 0, 1);
        gl.clear(0x4000 | 0x100);
        setup(gl, device);
        uint8_t* dst = device ? gpu : cpu;
        gl.read_pixels(0, 0, 32, 32, 0x1908, 0x1401, ByteView(dst, sizeof cpu));
        if (device) {
          const bool refused = gl.hardware_stats().gpu_draws == 0 || gl.hardware_stats().last_refusal;
          if (refused != expect_refused)
            printf("%s: device refused (%s)\n", name, gl.hardware_stats().last_refusal ? gl.hardware_stats().last_refusal : "-");
          CHECK(refused == expect_refused);
          if (expect_refused) CHECK(gl.hardware_stats().last_refusal && strstr(gl.hardware_stats().last_refusal, "last vertex convention"));
          else CHECK(ref.refused == 0);
        }
        CHECK(gl.get_error() == 0);
      }
      set_accelerator(nullptr);
    }
    if (memcmp(cpu, gpu, sizeof cpu) != 0) {
      printf("%s: CPU and device differ\n", name);
      ++g_failed;
    }
  };
  const auto bind = [&](GlContext& gl, uint32_t p) {
    static const float v[] = {-1, -1, 1, 0, 0, 1,  1, -1, 0, 1, 0, 1,  0, 1, 0, 0, 1, 1};
    static const char* names[] = {"pos", "col", nullptr};
    static const int sizes[] = {2, 4};
    static const uint32_t offs[] = {0, 8};
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
    for (int i = 0; names[i]; ++i) {
      const int32_t l = gl.get_attrib_location(p, StringView(names[i]));
      if (l < 0) continue;
      gl.enable_vertex_attrib(static_cast<uint32_t>(l), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(l), sizes[i], 0x1406, false, 24, offs[i], false);
    }
  };
  static const char* kVsFlat = "#version 150\nin vec2 pos; in vec4 col; flat out vec4 c; void main(){ c = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  static const char* kFsFlat = "#version 150\nflat in vec4 c; out vec4 o; void main(){ o = c; }\n";
  compare("flat first on a first-only device", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVsFlat, kFsFlat);
    gl.use_program(p);
    bind(gl, p);
    gl.desktop.first_vertex_convention = true;
    gl.draw_arrays(4, 0, 3, 1);
  });
  compare("flat last on a first-only device", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVsFlat, kFsFlat);
    gl.use_program(p);
    bind(gl, p);
    gl.draw_arrays(4, 0, 3, 1);
  });
  static const char* kGsVs = "#version 400 core\nin vec2 pos; in vec4 col; out vec4 v; void main(){ v = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  static const char* kGs = "#version 400 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out; in vec4 v[]; flat out vec4 g; void main(){ for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; g = v[i]; EmitVertex(); } }\n";
  static const char* kGsFs = "#version 400 core\nflat in vec4 g; out vec4 o; void main(){ o = g; }\n";
  compare("flat first geometry stage on a first-only device", false, [&](GlContext& gl, int) {
    const uint32_t p = make_stage_program(gl, kGsVs, nullptr, nullptr, kGs, kGsFs);
    gl.use_program(p);
    bind(gl, p);
    gl.desktop.first_vertex_convention = true;
    gl.draw_arrays(4, 0, 3, 1);
  });
  compare("flat last geometry stage on a first-only device", true, [&](GlContext& gl, int) {
    const uint32_t p = make_stage_program(gl, kGsVs, nullptr, nullptr, kGs, kGsFs);
    gl.use_program(p);
    bind(gl, p);
    gl.draw_arrays(4, 0, 3, 1);
  });
  CHECK(a.live == 0);
}

// Polygon fill modes (front and back apart), constant blend factors and the default framebuffer's stencil on the device.
static void test_device_new_states() {
  TestAllocator a;
  const auto compare = [&](const char* name, bool stencil_attr, auto&& setup) {
    uint8_t cpu[32 * 32 * 4] = {}, gpu[32 * 32 * 4] = {};
    for (int device = 1; device >= 0; --device) {
      TgsiAccel ref;
      set_accelerator(device ? &ref : nullptr);
      {
        GlContext::Attributes attrs = noaa();
        attrs.stencil = stencil_attr;
        GlContext gl(a, true, 32, 32, attrs);
        gl.desktop.active = true;
        gl.clear_color(0, 0, 0, 1);
        gl.clear_stencil(0);
        gl.clear(0x4000 | 0x100 | 0x400);
        setup(gl, device);
        uint8_t* dst = device ? gpu : cpu;
        gl.read_pixels(0, 0, 32, 32, 0x1908, 0x1401, ByteView(dst, sizeof cpu));
        if (device) {
          if (gl.hardware_stats().gpu_draws == 0 || gl.hardware_stats().last_refusal)
            printf("%s: device refused (%s)\n", name, gl.hardware_stats().last_refusal ? gl.hardware_stats().last_refusal : "-");
          CHECK(gl.hardware_stats().gpu_draws >= 1);
          CHECK(ref.refused == 0);
        }
        CHECK(gl.get_error() == 0);
      }
      set_accelerator(nullptr);
    }
    if (memcmp(cpu, gpu, sizeof cpu) != 0) {
      printf("%s: CPU and device differ\n", name);
      ++g_failed;
    }
  };
  const auto bind = [&](GlContext& gl, uint32_t p, const char* names[], const int sizes[], const uint32_t offsets[], uint32_t stride, const float* verts, size_t bytes) {
    const uint32_t buf = gl.create_buffer();
    gl.bind_buffer(0x8892, buf);
    gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(verts), bytes), 0, 0x88E4);
    for (int i = 0; names[i]; ++i) {
      const int32_t l = gl.get_attrib_location(p, StringView(names[i]));
      if (l < 0) continue;
      gl.enable_vertex_attrib(static_cast<uint32_t>(l), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(l), sizes[i], 0x1406, false, stride, offsets[i], false);
    }
  };
  static const char* kVs = "#version 150\nin vec2 pos; in vec4 col; out vec4 c; void main(){ c = col; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  static const char* kFs = "#version 150\nin vec4 c; out vec4 o; void main(){ o = c; }\n";
  static const char* kNames[] = {"pos", "col", nullptr};
  static const int kSizes[] = {2, 4};
  static const uint32_t kOff[] = {0, 8};
  compare("polygon modes", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const float v[] = {-1, -1, 1, 0, 0, 1,  -0.1f, -1, 1, 0, 0, 1,  -0.1f, 1, 1, 0, 0, 1,
                       0.1f, -1, 0, 1, 0, 1,  1, 1, 0, 1, 0, 1,  0.1f, 1, 0, 1, 0, 1};
    bind(gl, p, kNames, kSizes, kOff, 24, v, sizeof v);
    gl.desktop.polygon_mode_front = 0x1B01;   // GL_LINE
    gl.desktop.polygon_mode_back = 0x1B02;    // GL_FILL
    gl.draw_arrays(4, 0, 6, 1);
  });
  compare("constant blend colour", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const float v[] = {-1, -1, 1, 1, 1, 1,  1, -1, 1, 1, 1, 1,  1, 1, 1, 1, 1, 1,
                       -1, -1, 1, 1, 1, 1,  1, 1, 1, 1, 1, 1, -1, 1, 1, 1, 1, 1};
    bind(gl, p, kNames, kSizes, kOff, 24, v, sizeof v);
    gl.enable(0x0BE2, true);   // BLEND
    gl.blend_color(0.25f, 0.5f, 0.75f, 1.0f);
    gl.blend_func_separate(0x8001, 0, 0x8001, 0);   // CONSTANT_COLOR, ZERO
    gl.draw_arrays(4, 0, 6, 1);
  });
  compare("default framebuffer stencil", true, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    const float red[] = {-1, -1, 1, 0, 0, 1,  1, -1, 1, 0, 0, 1,  1, 1, 1, 0, 0, 1,
                         -1, -1, 1, 0, 0, 1,  1, 1, 1, 0, 0, 1, -1, 1, 1, 0, 0, 1};
    bind(gl, p, kNames, kSizes, kOff, 24, red, sizeof red);
    gl.enable(0x0B90, true);   // STENCIL_TEST
    for (uint32_t face : {0x0404u, 0x0405u}) {
      gl.stencil_func_separate(face, 0x0207, 1, 0xFF);   // ALWAYS, ref 1
      gl.stencil_op_separate(face, 0x1E00, 0x1E00, 0x1E02);   // KEEP, KEEP, REPLACE
      gl.stencil_mask_separate(face, 0xFF);
    }
    gl.draw_arrays(4, 0, 6, 1);
    const float green[] = {-1, -1, 0, 1, 0, 1,  1, -1, 0, 1, 0, 1,  1, 1, 0, 1, 0, 1,
                           -1, -1, 0, 1, 0, 1,  1, 1, 0, 1, 0, 1, -1, 1, 0, 1, 0, 1};
    bind(gl, p, kNames, kSizes, kOff, 24, green, sizeof green);
    for (uint32_t face : {0x0404u, 0x0405u}) gl.stencil_func_separate(face, 0x0202, 2, 0xFF);   // EQUAL, ref 2: nothing passes
    gl.draw_arrays(4, 0, 6, 1);
    if (pixel(gl, 16, 16) != 0xFFFF0000u) { printf("default stencil: pixel %08x\n", pixel(gl, 16, 16)); ++g_failed; }
  });
  static const float kQuad[] = {-1, -1, 1, 0, 0, 1,  1, -1, 1, 0, 0, 1,  1, 1, 1, 0, 0, 1,
                                -1, -1, 1, 0, 0, 1,  1, 1, 1, 0, 0, 1, -1, 1, 1, 0, 0, 1};
  compare("polygon stipple", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    bind(gl, p, kNames, kSizes, kOff, 24, kQuad, sizeof kQuad);
    gl.desktop.polygon_stipple = true;
    for (uint32_t& row : gl.desktop.polygon_pattern) row = 0xAAAAAAAAu;   // (odd x drawn, even x dropped)
    gl.draw_arrays(4, 0, 6, 1);
    if (pixel(gl, 1, 16) != 0xFFFF0000u || pixel(gl, 2, 16) != 0xFF000000u)
      printf("stipple: pixels %08x %08x\n", pixel(gl, 1, 16), pixel(gl, 2, 16));
    CHECK(pixel(gl, 1, 16) == 0xFFFF0000u);
    CHECK(pixel(gl, 2, 16) == 0xFF000000u);
  });
  compare("polygon stipple switched off", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kVs, kFs);
    gl.use_program(p);
    bind(gl, p, kNames, kSizes, kOff, 24, kQuad, sizeof kQuad);
    gl.desktop.polygon_stipple = true;
    for (uint32_t& row : gl.desktop.polygon_pattern) row = 0;   // (drawn fully discarded first)
    gl.draw_arrays(4, 0, 6, 1);
    gl.clear(0x4000);
    gl.desktop.polygon_stipple = false;
    gl.draw_arrays(4, 0, 6, 1);
    CHECK(pixel(gl, 2, 16) == 0xFFFF0000u);
  });
  static const char* kTwoVs = "#version 150\nin vec2 pos; out vec4 tcos_FrontColor; out vec4 tcos_BackColor;\n"
                             "void main(){ tcos_FrontColor = vec4(1.0, 0.0, 0.0, 1.0); tcos_BackColor = vec4(0.0, 0.0, 1.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); }\n";
  static const char* kTwoFs = "#version 150\nin vec4 tcos_FrontColor; out vec4 o; void main(){ o = tcos_FrontColor; }\n";
  static const char* kNamesPos[] = {"pos", nullptr};
  static const int kSizesPos[] = {2};
  static const uint32_t kOffPos[] = {0};
  compare("two-sided colour", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kTwoVs, kTwoFs);
    gl.use_program(p);
    // (left quad counter-clockwise: front; right quad clockwise: back)
    const float v[] = {-1, -1,  0, -1,  0, 1,  -1, -1,  0, 1,  -1, 1,   0, -1,  1, 1,  1, -1,  0, -1,  0, 1,  1, 1};
    bind(gl, p, kNamesPos, kSizesPos, kOffPos, 8, v, sizeof v);
    gl.desktop.two_side_color = false;   // (first with one colour: the translation must be made again when two-sided turns on)
    gl.draw_arrays(4, 0, 12, 1);
    gl.clear(0x4000);
    gl.desktop.two_side_color = true;
    gl.draw_arrays(4, 0, 12, 1);
    const uint32_t left = pixel(gl, 4, 16), right = pixel(gl, 28, 16);
    if (left != 0xFFFF0000u || right != 0xFF0000FFu) printf("two-sided: pixels %08x %08x\n", left, right);
    CHECK(left == 0xFFFF0000u);
    CHECK(right == 0xFF0000FFu);
  });
  static const char* kDepthVs = "#version 150\nin vec2 pos; out vec4 c; void main(){ c = vec4(1.0, 0.0, 0.0, 1.0); gl_Position = vec4(pos, 2.0, 1.0); }\n";
  static const char* kDepthFs = "#version 150\nin vec4 c; out vec4 o; void main(){ o = c; }\n";
  compare("depth clamp", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kDepthVs, kDepthFs);
    gl.use_program(p);
    const float tri[] = {-1, -1,  3, -1,  -1, 3};
    bind(gl, p, kNamesPos, kSizesPos, kOffPos, 8, tri, sizeof tri);
    gl.desktop.depth_clamp = false;   // (outside the far plane: clipped away)
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(pixel(gl, 16, 16) == 0xFF000000u);
    gl.desktop.depth_clamp = true;    // (kept: the same pixels draw)
    gl.draw_arrays(4, 0, 3, 1);
    CHECK(pixel(gl, 16, 16) == 0xFFFF0000u);
  });
  static const char* kColorVs = "#version 150\nin vec2 pos; out vec4 tcos_FrontColor;\n"
                                "void main(){ tcos_FrontColor = vec4(-1.0, -1.0, -1.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); }\n";
  static const char* kColorFs = "#version 150\nin vec4 tcos_FrontColor; out vec4 o; void main(){ o = tcos_FrontColor; }\n";
  compare("unclamped compatibility colour", false, [&](GlContext& gl, int) {
    const uint32_t p = make_program(gl, kColorVs, kColorFs);
    gl.use_program(p);
    const float tri[] = {-1, -1,  3, -1,  -1, 3};
    bind(gl, p, kNamesPos, kSizesPos, kOffPos, 8, tri, sizeof tri);
    // (a float target keeps the colour unclamped: an 8-bit one clamps it to 0 .. 1 before blending)
    const uint32_t tex = rgba_texture(gl, 32, 32, 0x8814, 0x1908, 0x1406);   // RGBA32F
    const uint32_t fb = gl.create_framebuffer();
    gl.bind_framebuffer(0x8D40, fb);
    gl.framebuffer_texture(0x8D40, 0x8CE0, 0x0DE1, tex, 0, 0);
    gl.viewport(0, 0, 32, 32);
    gl.desktop.clamp_vertex_color = true;   // (clamped: the negative colour reads as zero)
    gl.draw_arrays(4, 0, 3, 1);
    float f[4] = {};
    gl.read_pixels(16, 16, 1, 1, 0x1908, 0x1406, ByteView(reinterpret_cast<uint8_t*>(f), sizeof f));
    if (f[0] != 0.0f || f[1] != 0.0f || f[2] != 0.0f || f[3] != 1.0f) printf("clamped colour: %g %g %g %g\n", f[0], f[1], f[2], f[3]);
    CHECK(f[0] == 0.0f && f[1] == 0.0f && f[2] == 0.0f && f[3] == 1.0f);
    gl.desktop.clamp_vertex_color = false;   // (unclamped: the translation is made again and keeps -1)
    gl.draw_arrays(4, 0, 3, 1);
    gl.read_pixels(16, 16, 1, 1, 0x1908, 0x1406, ByteView(reinterpret_cast<uint8_t*>(f), sizeof f));
    if (f[0] != -1.0f || f[1] != -1.0f || f[2] != -1.0f || f[3] != 1.0f) printf("unclamped colour: %g %g %g %g\n", f[0], f[1], f[2], f[3]);
    CHECK(f[0] == -1.0f && f[1] == -1.0f && f[2] == -1.0f && f[3] == 1.0f);
    gl.bind_framebuffer(0x8D40, 0);
  });
  CHECK(a.live == 0);
}

// samplerBuffer draws and fragment gl_Layer / gl_ViewportIndex reads on the device (both the reference TGSI and the DXBC path).
static void test_buffer_textures_and_fragment_layer() {
  TestAllocator a;
  uint32_t cpu[8] = {}, gpu[2][8] = {};
  const auto run = [&](TgsiAccel* ref, uint32_t out[8]) {
    set_accelerator(ref);
    {
      GlContext gl(a, true, 32, 32, noaa());
      gl.desktop.active = true;
      gl.clear_color(0, 0, 0, 1);
      gl.clear(0x4000);
      static const char* kBufVs = "#version 150 core\nin vec3 pos; out vec2 uv; void main(){ uv = pos.xy * 0.5 + 0.5; gl_Position = vec4(pos, 1.0); }\n";
      // RGBA32F buffer texture: texelFetch and textureSize
      static const char* kFloatFs = "#version 150 core\nuniform samplerBuffer b; in vec2 uv; out vec4 c;\n"
                                    "void main(){ int i = int(gl_FragCoord.x / 8.0); if (textureSize(b) != 4) { c = vec4(1.0, 0.0, 1.0, 1.0); return; } c = texelFetch(b, i); }\n";
      const uint32_t pf = make_program(gl, kBufVs, kFloatFs);
      gl.use_program(pf);
      quad_buffer(gl, pf, 0.0f);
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
      gl.draw_arrays(4, 0, 6, 1);
      out[0] = pixel(gl, 4, 8);
      out[1] = pixel(gl, 12, 8);
      out[2] = pixel(gl, 20, 8);
      out[3] = pixel(gl, 28, 8);
      if (ref) CHECK(gl.hardware_stats().gpu_draws == 1 && ref->refused == 0);
      // the buffer changes: the device reads the new contents
      const float yellow[16] = {1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1};
      gl.buffer_data(0x8C2A, ConstByteView(reinterpret_cast<const uint8_t*>(yellow), sizeof yellow), 0, 0x88E4);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      out[4] = pixel(gl, 4, 8);
      if (ref) CHECK(gl.hardware_stats().gpu_draws == 2 && ref->refused == 0);
      // RGBA32I buffer texture with an isamplerBuffer
      const int32_t ivals[4] = {-5, 300, -70000, 42};
      gl.buffer_data(0x8C2A, ConstByteView(reinterpret_cast<const uint8_t*>(ivals), sizeof ivals), 0, 0x88E4);
      gl.tex_buffer(0x8D82, buf);   // GL_RGBA32I
      static const char* kIntFs = "#version 150 core\nuniform isamplerBuffer b; in vec2 uv; out vec4 c;\n"
                                 "void main(){ ivec4 v = texelFetch(b, 0); c = (textureSize(b) == 1 && v == ivec4(-5, 300, -70000, 42)) ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n";
      const uint32_t pi = make_program(gl, kBufVs, kIntFs);
      gl.use_program(pi);
      quad_buffer(gl, pi, 0.0f);
      gl.uniform(gl.get_uniform_location(pi, "b"), 'i', 1, 1, 1, &unit);
      gl.bind_texture(0x8C2A, tex);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      out[5] = pixel(gl, 8, 8);
      if (ref) CHECK(gl.hardware_stats().gpu_draws == 3 && ref->refused == 0);
      // R32F: the missing components are (0, 0, 1)
      const float r32[1] = {0.25f};
      gl.buffer_data(0x8C2A, ConstByteView(reinterpret_cast<const uint8_t*>(r32), sizeof r32), 0, 0x88E4);
      gl.tex_buffer(0x822E, buf);   // GL_R32F
      static const char* kR32Fs = "#version 150 core\nuniform samplerBuffer b; out vec4 c; void main(){ c = texelFetch(b, 0); }\n";
      const uint32_t pr = make_program(gl, kBufVs, kR32Fs);
      gl.use_program(pr);
      quad_buffer(gl, pr, 0.0f);
      gl.uniform(gl.get_uniform_location(pr, "b"), 'i', 1, 1, 1, &unit);
      gl.bind_texture(0x8C2A, tex);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      out[6] = pixel(gl, 8, 8);
      if (ref) CHECK(gl.hardware_stats().gpu_draws == 4 && ref->refused == 0);
      // geometry shader gl_Layer / gl_ViewportIndex read by the fragment shader
      static const char* kLayerVs = "#version 150 core\nin vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
      static const char* kLayerGs = "#version 150 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\nuniform int layer_value; uniform int viewport_value;\n"
                                    "void main(){ gl_Layer = layer_value; gl_ViewportIndex = viewport_value; for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); }\n";
      static const char* kLayerFs = "#version 150 core\nout vec4 c; void main(){ c = vec4(float(gl_Layer) / 4.0, float(gl_ViewportIndex) / 4.0, 1.0, 1.0); }\n";
      const uint32_t pl = make_stage_program(gl, kLayerVs, nullptr, nullptr, kLayerGs, kLayerFs);
      gl.use_program(pl);
      const float v[] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
      const uint32_t qb = gl.create_buffer();
      gl.bind_buffer(0x8892, qb);
      gl.buffer_data(0x8892, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof v), 0, 0x88E4);
      const int32_t l = gl.get_attrib_location(pl, "pos");
      gl.enable_vertex_attrib(static_cast<uint32_t>(l), true);
      gl.vertex_attrib_pointer(static_cast<uint32_t>(l), 2, 0x1406, false, 8, 0, false);
      const uint32_t layer = 2, viewport = 1;
      gl.uniform(gl.get_uniform_location(pl, "layer_value"), 'i', 1, 1, 1, &layer);
      gl.uniform(gl.get_uniform_location(pl, "viewport_value"), 'i', 1, 1, 1, &viewport);
      gl.clear(0x4000);
      gl.draw_arrays(4, 0, 6, 1);
      out[7] = pixel(gl, 16, 16);
      if (ref) CHECK(gl.hardware_stats().gpu_draws == 5 && ref->refused == 0);
    }
    set_accelerator(nullptr);
  };
  run(nullptr, cpu);
  for (int dxbc = 0; dxbc <= 1; ++dxbc) {
    TgsiAccel ref;
    ref.dxbc = dxbc != 0;
    run(&ref, gpu[dxbc]);
  }
  CHECK(cpu[0] == 0xFFFF0000u && cpu[1] == 0xFF00FF00u && cpu[2] == 0xFF0000FFu && cpu[3] == 0xFF804000u);
  CHECK(cpu[4] == 0xFFFFFF00u && cpu[5] == 0xFF00FF00u && cpu[6] == 0xFF400000u && cpu[7] == 0xFF8040FFu);
  for (int dxbc = 0; dxbc <= 1; ++dxbc)
    for (int i = 0; i < 8; ++i) {
      if (cpu[i] != gpu[dxbc][i]) printf("buffer/layer dxbc %d pixel %d: cpu %08x device %08x\n", dxbc, i, cpu[i], gpu[dxbc][i]);
      CHECK(cpu[i] == gpu[dxbc][i]);
    }
  CHECK(a.live == 0);
}

int main() {
  test_translate_overloads();
  test_bound_fragment_outputs();
  test_translate_basic();
  test_translate_matrix_and_functions();
  test_translate_texture();
  test_translate_refusals();
  test_hardware_texture();
  test_hardware_draw_and_readback();
  test_vertex_data_kept();
  test_attribute_kinds();
  test_each_vertex_once();
  test_vertex_data_new_each_frame();
  test_vertex_data_makes_room();
  test_texture_answers_kept();
  test_uniform_rows_in_stretches();
  test_unused_uniforms_are_not_active();
  test_clear_with_buffer_masks();
  test_vertex_data_on_the_device();
  test_depth_only_clear_on_the_device();
  test_device_picture_kept_over_a_swap();
  test_index_range_kept();
  test_fallbacks();
  test_wide_device_state();
  test_device_only_clear();
  test_translated_shaders_match_the_cpu();
  test_color_upload();
  test_depth_transfer();
  test_framebuffer_objects();
  test_framebuffer_objects_mrt();
  test_mipmapped_texture();
  test_device_compressed_textures();
  test_instancing_and_buffer_state();
  test_stage_programs();
  test_refused_program_and_failed_draw();
  test_uniforms_and_depth();
  test_no_accelerator();
  test_antialiased_target();
  test_webgpu_hardware();
  test_webgpu_uniforms();
  test_webgpu_texture();
  test_webgpu_refusals();
  test_occlusion_queries();
  test_conditional_render();
  test_device_draw_states();
  test_flat_first_without_provoking_select();
  test_device_new_states();
  test_buffer_textures_and_fragment_layer();
  if (g_failed) { printf("%d checks failed\n", g_failed); return 1; }
  printf("gl accel tests passed\n");
  return 0;
}
