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

// Host tests of the kernel's OpenGL: the generated client entry points (what opengl32.dll exports) write the command stream, which runs in a GlApi drawing to a GlSurface, so the
// encoding, the decoder and the implementation are tested together. Pictures are checked by reading pixels back.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sanitizer/asan_interface.h>
#include "OpenGl/GlApi.hpp"
#include "TgsiAccel.hpp"
#include "OpenGl/GlService.hpp"
#include "OpenGl/GlSurface.hpp"
#include "OpenGl/GlClient.h"
#include "OpenGl/generated/GlEnums.inc"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Delay.hpp"

using opengl::ContextConfig; using opengl::ContextRequest; using opengl::GlApi; using opengl::GlService; using opengl::GlStatus; using opengl::GlSurface; using opengl::IClientMemory; using opengl::ShareGroup; using opengl::SurfaceConfig; using opengl::SurfaceRequest;

// A clock the query tests control (the weak one in KernelStubs returns 0).
static uint64_t g_test_uptime_us = 0;
namespace hardware { uint64_t uptime_us() { return g_test_uptime_us; } }

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return aligned_alloc(16, (size + 15) & ~uint64_t{15}); }
  void deallocate(void* p) override { free(p); }
};

// The program's memory is this process's: addresses are pointers. (The kernel reaches it only through these calls.)
struct HostMemory final : IClientMemory {
  bool closed = false;      // (random streams: every address is refused, as a bad one would be)
  bool read(uint64_t address, ByteView out) override {
    if (!address || closed) return false;
    // Memory outside any object is refused, as an unmapped page would be (the kernel's string reads rely on that).
    if (__asan_region_is_poisoned(reinterpret_cast<void*>(address), out.size())) return false;
    memcpy(out.data(), reinterpret_cast<const void*>(address), out.size());
    return true;
  }
  bool write(uint64_t address, ConstByteView data) override {
    if (!address || closed) return false;
    if (__asan_region_is_poisoned(reinterpret_cast<void*>(address), data.size())) return false;
    memcpy(reinterpret_cast<void*>(address), data.data(), data.size());
    return true;
  }
  void* blocks[256] = {};
  uint32_t block_count = 0;
  uint64_t allocate(uint64_t bytes) override {
    if (closed || block_count == 256) return 0;
    void* p = calloc(1, bytes);
    blocks[block_count++] = p;
    return reinterpret_cast<uint64_t>(p);
  }
  void release(uint64_t address, uint64_t) override {
    for (uint32_t i = 0; i < block_count; ++i) if (blocks[i] == reinterpret_cast<void*>(address)) { free(blocks[i]); blocks[i] = blocks[--block_count]; return; }
  }
  // (what the GL keeps for the program, like the strings of glGetString, lives as long as the program: the test's end)
  ~HostMemory() { for (uint32_t i = 0; i < block_count; ++i) free(blocks[i]); }
};

static TestAllocator g_alloc;
static HostMemory g_memory;
static GlApi* g_api = nullptr;
static GlStream g_stream;
static uint64_t g_submits = 0;

GlStream* gl_stream_current(void) { return &g_stream; }
uint64_t gl_stream_submit(const uint32_t* words, uint32_t count) {
  ++g_submits;
  if (!g_api) return 0;
  return g_api->execute(ConstByteView(reinterpret_cast<const uint8_t*>(words), uint64_t{count} * 4), g_memory);
}

// (a stream nothing waits for runs like any other here: there is no worker. What the context has bound is followed as opengl32.dll follows it, so a draw
// that reads nothing of the program's memory waits in the stream - and one the library wrongly lets wait reads arrays the test has changed or freed since.)
void gl_stream_submit_queued(const uint32_t* words, uint32_t count) { (void)gl_stream_submit(words, count); }
static GlTrack g_track;
GlTrack* gl_track_current(void) { return &g_track; }
static int g_client_blocks = 0;      // (the library's copies of buffers that are alive)
void* gl_client_alloc(uint64_t bytes) {
  void* p = bytes ? calloc(1, bytes) : nullptr;
  if (p) ++g_client_blocks;
  return p;
}
void gl_client_free(void* memory) {
  if (memory) --g_client_blocks;
  free(memory);
}

#include "OpenGl/generated/GlEntries.inc"

// (what the library defines around the generated encoders: CLIENT_WRAPPED in scripts/gen-opengl.py)
GLenum glGetError(void) { return tcos_glGetError(); }
void glFlush(void) { tcos_glFlush(); }
void glFinish(void) { tcos_glFinish(); }

constexpr uint32_t W = 64, H = 64;

struct Pixel { uint8_t r, g, b, a; };
static Pixel pixel(int x, int y) {
  Pixel p{0, 0, 0, 0};
  glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &p);
  return p;
}
static bool near(const Pixel& p, int r, int g, int b, int tolerance = 3) {
  const auto d = [](int a, int b) { return a > b ? a - b : b - a; };
  return d(p.r, r) <= tolerance && d(p.g, g) <= tolerance && d(p.b, b) <= tolerance;
}

// A context drawing to a fresh 64x64 window surface, with an orthographic 0..64 projection.
struct Fixture {
  ShareGroup group{g_alloc};
  GlSurface surface;
  GlApi api;
  explicit Fixture(bool core = false, bool accum = false, bool es = false) : surface(g_alloc, config(accum)), api(g_alloc, group, context(core, es)) {
    g_api = &api;
    g_track = GlTrack{};      // (a new context: nothing bound)
    g_track.strict_names = core ? 1 : 0;      // (as opengl32.dll sets it for a core profile context)
    api.bind_surface(&surface);
    if (!core && !es) {
      glMatrixMode(GL_PROJECTION);
      glLoadIdentity();
      glOrtho(0, W, 0, H, -1, 1);
      glMatrixMode(GL_MODELVIEW);
      glLoadIdentity();
    }
  }
  ~Fixture() { gl_stream_flush(); g_api = nullptr; }
  static SurfaceConfig config(bool accum) { SurfaceConfig c; c.width = W; c.height = H; c.accum_bits = accum ? 64 : 0; return c; }
  static ContextConfig context(bool core, bool es) {
    ContextConfig c;
    c.core_profile = core;
    c.es = es;
    if (es) { c.major = 3; c.minor = 0; }
    return c;
  }
};

static void test_strings_and_errors() {
  Fixture f;
  const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  CHECK(version && strncmp(version, "3.3", 3) == 0);
  const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  CHECK(ext && strstr(ext, "GL_ARB_vertex_buffer_object"));
  CHECK(glGetError() == GL_NO_ERROR);
  glEnable(0x1234);
  CHECK(glGetError() == GL_INVALID_ENUM);
  CHECK(glGetError() == GL_NO_ERROR);
  GLint vp[4] = {0, 0, 0, 0};
  glGetIntegerv(GL_VIEWPORT, vp);
  CHECK(vp[2] == int(W) && vp[3] == int(H));
  glBegin(GL_TRIANGLES);
  glEnable(GL_BLEND);      // not allowed between glBegin and glEnd
  glEnd();
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glPopMatrix();
  CHECK(glGetError() == GL_STACK_UNDERFLOW);
}

static void test_clear_and_immediate() {
  Fixture f;
  glClearColor(0, 0, 1, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  CHECK(near(pixel(5, 5), 0, 0, 255));
  glColor3f(1, 0, 0);
  glBegin(GL_TRIANGLES);
  glVertex2f(0, 0);
  glVertex2f(64, 0);
  glVertex2f(0, 64);
  glEnd();
  CHECK(near(pixel(10, 10), 255, 0, 0));
  CHECK(near(pixel(60, 60), 0, 0, 255));
  // a quad with a colour per vertex: smooth by default, the last vertex's colour with GL_FLAT (quads: the fourth)
  glClear(GL_COLOR_BUFFER_BIT);
  glShadeModel(GL_FLAT);
  glBegin(GL_QUADS);
  glColor3ub(255, 0, 0); glVertex2i(16, 16);
  glColor3ub(0, 255, 0); glVertex2i(48, 16);
  glColor3ub(0, 0, 255); glVertex2i(48, 48);
  glColor3ub(255, 255, 0); glVertex2i(16, 48);
  glEnd();
  CHECK(near(pixel(20, 20), 255, 255, 0));
  CHECK(near(pixel(44, 44), 255, 255, 0));
  glShadeModel(GL_SMOOTH);
  glRectf(0, 0, 8, 8);      // with the current colour (yellow)
  CHECK(near(pixel(4, 4), 255, 255, 0));
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_polygon_and_modes() {
  Fixture f;
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glColor3f(0, 1, 0);
  glBegin(GL_POLYGON);
  glVertex2f(10, 10); glVertex2f(54, 10); glVertex2f(54, 54); glVertex2f(32, 60); glVertex2f(10, 54);
  glEnd();
  CHECK(near(pixel(32, 32), 0, 255, 0));
  CHECK(near(pixel(32, 58), 0, 255, 0));
  // GL_LINE: only the outline, no inner (diagonal) edges
  glClear(GL_COLOR_BUFFER_BIT);
  glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
  glBegin(GL_QUADS);
  glVertex2f(10.5f, 10.5f); glVertex2f(50.5f, 10.5f); glVertex2f(50.5f, 50.5f); glVertex2f(10.5f, 50.5f);
  glEnd();
  glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
  CHECK(near(pixel(30, 10), 0, 255, 0));
  CHECK(near(pixel(30, 30), 0, 0, 0));      // the diagonal of the two triangles is not drawn
  CHECK(near(pixel(20, 20), 0, 0, 0));
  // culling and the front face
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_CULL_FACE);
  glBegin(GL_TRIANGLES);      // clockwise: a back face
  glVertex2f(0, 0); glVertex2f(0, 64); glVertex2f(64, 0);
  glEnd();
  CHECK(near(pixel(10, 10), 0, 0, 0));
  glFrontFace(GL_CW);
  glBegin(GL_TRIANGLES);
  glVertex2f(0, 0); glVertex2f(0, 64); glVertex2f(64, 0);
  glEnd();
  CHECK(near(pixel(10, 10), 0, 255, 0));
  glDisable(GL_CULL_FACE);
  glFrontFace(GL_CCW);
  // alpha test
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_ALPHA_TEST);
  glAlphaFunc(GL_GREATER, 0.5f);
  glColor4f(1, 1, 1, 0.25f);
  glRectf(0, 0, 32, 64);
  glColor4f(1, 1, 1, 0.75f);
  glRectf(32, 0, 64, 64);
  glDisable(GL_ALPHA_TEST);
  CHECK(near(pixel(10, 10), 0, 0, 0));
  CHECK(near(pixel(50, 10), 255, 255, 255));
  // logic op: XOR of white over white is black
  glEnable(GL_COLOR_LOGIC_OP);
  glLogicOp(GL_XOR);
  glColor3f(1, 1, 1);
  glRectf(32, 0, 64, 32);
  glDisable(GL_COLOR_LOGIC_OP);
  CHECK(near(pixel(50, 10), 0, 0, 0));
  CHECK(near(pixel(50, 50), 255, 255, 255));
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_depth_and_blend() {
  Fixture f;
  glClearColor(0, 0, 0, 0);
  glClearDepth(1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glEnable(GL_DEPTH_TEST);
  glColor3f(1, 0, 0);
  glBegin(GL_QUADS); glVertex3f(0, 0, 0.5f); glVertex3f(64, 0, 0.5f); glVertex3f(64, 64, 0.5f); glVertex3f(0, 64, 0.5f); glEnd();      // (glOrtho: z -0.5, nearer)
  glColor3f(0, 1, 0);
  glBegin(GL_QUADS); glVertex3f(0, 0, -0.5f); glVertex3f(64, 0, -0.5f); glVertex3f(64, 64, -0.5f); glVertex3f(0, 64, -0.5f); glEnd();
  CHECK(near(pixel(30, 30), 255, 0, 0));
  glDisable(GL_DEPTH_TEST);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glColor4f(0, 0, 1, 0.5f);
  glRectf(0, 0, 64, 64);
  glDisable(GL_BLEND);
  CHECK(near(pixel(30, 30), 128, 0, 128, 4));
  float depth = 0;
  glReadPixels(30, 30, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
  CHECK(depth > 0.2f && depth < 0.3f);
}

static void test_lighting() {
  Fixture f;
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_LIGHTING);
  glEnable(GL_LIGHT0);      // light 0: white diffuse from +z (directional)
  const float diffuse[4] = {0.5f, 0.5f, 0.5f, 1};
  glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, diffuse);
  const float ambient[4] = {0, 0, 0, 1};
  glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
  glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, ambient);
  glNormal3f(0, 0, 1);
  glRectf(0, 0, 32, 64);
  glNormal3f(0, 0, -1);      // facing away: dark
  glRectf(32, 0, 64, 64);
  CHECK(near(pixel(10, 10), 128, 128, 128, 3));
  CHECK(near(pixel(50, 10), 0, 0, 0));
  // colour material: the colour becomes the diffuse colour
  glEnable(GL_COLOR_MATERIAL);
  glColor3f(1, 0, 0);
  glNormal3f(0, 0, 1);
  glRectf(0, 0, 32, 64);
  CHECK(near(pixel(10, 10), 255, 0, 0));
  float got[4] = {};
  glGetMaterialfv(GL_FRONT, GL_DIFFUSE, got);
  CHECK(got[0] == 1 && got[1] == 0);
  glDisable(GL_COLOR_MATERIAL);
  glDisable(GL_LIGHTING);
  // fog: linear, all fog at the far end
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_FOG);
  glFogi(GL_FOG_MODE, GL_LINEAR);
  glFogf(GL_FOG_START, 0);
  glFogf(GL_FOG_END, 1);
  const float fog[4] = {0, 1, 0, 1};
  glFogfv(GL_FOG_COLOR, fog);
  glColor3f(1, 0, 0);
  glBegin(GL_QUADS); glVertex3f(0, 0, -1); glVertex3f(64, 0, -1); glVertex3f(64, 64, -1); glVertex3f(0, 64, -1); glEnd();
  glDisable(GL_FOG);
  CHECK(near(pixel(30, 30), 0, 255, 0, 4));
}

static void test_textures() {
  Fixture f;
  GLuint tex = 0;
  glGenTextures(1, &tex);
  CHECK(tex != 0);
  glBindTexture(GL_TEXTURE_2D, tex);
  const uint8_t texels[2 * 2 * 3] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  CHECK(glGetError() == GL_NO_ERROR);
  GLint width = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
  CHECK(width == 2);
  glEnable(GL_TEXTURE_2D);
  glColor3f(1, 1, 1);
  glBegin(GL_QUADS);
  glTexCoord2f(0, 0); glVertex2f(0, 0);
  glTexCoord2f(1, 0); glVertex2f(64, 0);
  glTexCoord2f(1, 1); glVertex2f(64, 64);
  glTexCoord2f(0, 1); glVertex2f(0, 64);
  glEnd();
  CHECK(near(pixel(10, 10), 255, 0, 0));
  CHECK(near(pixel(50, 10), 0, 255, 0));
  CHECK(near(pixel(10, 50), 0, 0, 255));
  CHECK(near(pixel(50, 50), 255, 255, 255));
  // modulate by the colour
  glColor3f(0.5f, 0.5f, 0.5f);
  glTexCoord2f(0.25f, 0.75f);
  glRectf(0, 0, 64, 64);      // (one texture coordinate for every corner: the blue texel)
  CHECK(near(pixel(30, 30), 0, 0, 128, 3));
  glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
  glRectf(0, 0, 64, 64);
  CHECK(near(pixel(30, 30), 0, 0, 255));
  // read back the image in another format
  uint8_t back[16] = {};
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_BYTE, back);
  CHECK(back[0] == 0 && back[1] == 0 && back[2] == 255 && back[3] == 255);
  glDisable(GL_TEXTURE_2D);
  glDeleteTextures(1, &tex);
  CHECK(!glIsTexture(tex));
  CHECK(glGetError() == GL_NO_ERROR);
}

static GLuint build(const char* vs, const char* fs);

// Block-compressed textures kept as their blocks (decoded only when the CPU samples them), glGetCompressedTexImage of the blocks, sub-images, compressed storage,
// anisotropy, and sampler2DMS read by texelFetch.
static void test_compressed_anisotropy_multisample() {
  Fixture f;
  // An 8 x 8 DXT1 texture with alpha: four blocks of red (colour 0 red, colour 1 blue, colour 0 > colour 1: four colours, every index 0).
  uint8_t blocks[4 * 8];
  for (int b = 0; b < 4; ++b) {
    uint8_t* p = blocks + b * 8;
    p[0] = 0x00; p[1] = 0xF8; p[2] = 0x1F; p[3] = 0x00;      // (565: red 0xF800, blue 0x001F)
    p[4] = p[5] = p[6] = p[7] = 0;
  }
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glCompressedTexImage2D(GL_TEXTURE_2D, 0, 0x83F1, 8, 8, 0, sizeof blocks, blocks);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  CHECK(glGetError() == GL_NO_ERROR);
  GLint size = 0, compressed = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, 0x86A0 /* GL_TEXTURE_COMPRESSED_IMAGE_SIZE */, &size);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED, &compressed);
  CHECK(size == 32 && compressed == 1);
  uint8_t back[32] = {};
  glGetCompressedTexImage(GL_TEXTURE_2D, 0, back);
  CHECK(glGetError() == GL_NO_ERROR && memcmp(back, blocks, sizeof blocks) == 0);
  // the pixel pack buffer path: the blocks go to the buffer at the offset
  GLuint pbo = 0;
  glGenBuffers(1, &pbo);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
  glBufferData(GL_PIXEL_PACK_BUFFER, 64, nullptr, 0x88E1 /* GL_STREAM_READ */);
  glGetCompressedTexImage(GL_TEXTURE_2D, 0, reinterpret_cast<void*>(static_cast<uintptr_t>(8)));
  CHECK(glGetError() == GL_NO_ERROR);
  uint8_t packed[40] = {};
  glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, 40, packed);
  CHECK(memcmp(packed + 8, blocks, sizeof blocks) == 0);
  // a pack buffer too small for the blocks, a bad level, and an uncompressed texture are errors
  glBufferData(GL_PIXEL_PACK_BUFFER, 16, nullptr, 0x88E1 /* GL_STREAM_READ */);
  glGetCompressedTexImage(GL_TEXTURE_2D, 0, nullptr);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glDeleteBuffers(1, &pbo);
  glGetCompressedTexImage(GL_TEXTURE_2D, -2, back);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glEnable(GL_TEXTURE_2D);
  glColor3f(1, 1, 1);
  const auto quad = [] {
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(0, 0);
    glTexCoord2f(1, 0); glVertex2f(64, 0);
    glTexCoord2f(1, 1); glVertex2f(64, 64);
    glTexCoord2f(0, 1); glVertex2f(0, 64);
    glEnd();
  };
  quad();
  CHECK(near(pixel(10, 10), 255, 0, 0) && near(pixel(50, 50), 255, 0, 0));
  // the top right block becomes blue (index 1 everywhere): the blocks change, the CPU decodes them again
  uint8_t blue[8] = {0x00, 0xF8, 0x1F, 0x00, 0x55, 0x55, 0x55, 0x55};
  glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 4, 4, 0x83F1, sizeof blue, blue);
  CHECK(glGetError() == GL_NO_ERROR);
  quad();
  CHECK(near(pixel(10, 10), 255, 0, 0) && near(pixel(50, 50), 0, 0, 255));
  glGetCompressedTexImage(GL_TEXTURE_2D, 0, back);
  CHECK(memcmp(back + 24, blue, 8) == 0 && memcmp(back, blocks, 24) == 0);
  // a compressed level is written by glCompressedTexSubImage only
  const uint8_t texel[4] = {1, 2, 3, 4};
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  // a misaligned sub-image, and blocks of the wrong size
  glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 2, 0, 4, 4, 0x83F1, sizeof blue, blue);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glCompressedTexImage2D(GL_TEXTURE_2D, 0, 0x83F1, 8, 8, 0, 31, blocks);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glDisable(GL_TEXTURE_2D);
  // compressed storage: zero blocks until written
  GLuint st = 0;
  glGenTextures(1, &st);
  glBindTexture(GL_TEXTURE_2D, st);
  glTexStorage2D(GL_TEXTURE_2D, 2, 0x83F3, 8, 8);
  CHECK(glGetError() == GL_NO_ERROR);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 1, 0x86A0, &size);
  CHECK(size == 16);
  uint8_t dxt5[16] = {255, 255, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0};
  glCompressedTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 4, 4, 0x83F3, sizeof dxt5, dxt5);
  CHECK(glGetError() == GL_NO_ERROR);
  uint8_t level1[16] = {};
  glGetCompressedTexImage(GL_TEXTURE_2D, 1, level1);
  CHECK(memcmp(level1, dxt5, 16) == 0);
  glDeleteTextures(1, &st);
  // anisotropy: kept, at least 1, at most the implementation's
  GLfloat most = 0, aniso = 0;
  glGetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY */, &most);
  CHECK(most >= 2.0f);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, 8.0f);
  glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, &aniso);
  CHECK(aniso == 8.0f && glGetError() == GL_NO_ERROR);
  glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, 0.5f);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glDeleteTextures(1, &tex);
  // compressed cube faces: each face keeps and returns its own blocks
  GLuint cube = 0;
  glGenTextures(1, &cube);
  glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
  glCompressedTexImage2D(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, 0x83F1, 8, 8, 0, sizeof blocks, blocks);
  CHECK(glGetError() == GL_NO_ERROR);
  uint8_t blue_blocks[32];
  for (int k = 0; k < 4; ++k) memcpy(blue_blocks + k * 8, blue, 8);
  glCompressedTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, 0x83F1, 8, 8, 0, sizeof blue_blocks, blue_blocks);
  uint8_t face_back[32] = {};
  glGetCompressedTexImage(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, face_back);
  CHECK(glGetError() == GL_NO_ERROR && memcmp(face_back, blocks, sizeof blocks) == 0);
  glGetCompressedTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, face_back);
  CHECK(memcmp(face_back, blue_blocks, sizeof blue_blocks) == 0);
  glDeleteTextures(1, &cube);
  // an uncompressed level has no blocks to give
  GLuint plain = 0;
  glGenTextures(1, &plain);
  glBindTexture(GL_TEXTURE_2D, plain);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGetCompressedTexImage(GL_TEXTURE_2D, 0, back);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glDeleteTextures(1, &plain);
  // a multisample texture drawn into (green), then read by texelFetch of sample 0 through a sampler2DMS; textureSize gives its size
  GLuint ms = 0, fb = 0;
  glGenTextures(1, &ms);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, W, H, GL_TRUE);
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_FRAMEBUFFER, fb);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, ms, 0);
  glClearColor(0, 1, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLuint p = build("#version 150\nin vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n",
                         "#version 150\nuniform sampler2DMS s;\nout vec4 color;\n"
                         "void main(){ ivec2 size = textureSize(s); vec4 c = texelFetch(s, ivec2(gl_FragCoord.xy), 0);\n"
                         "  color = (size == ivec2(64, 64)) ? c : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(p != 0);
  glUseProgram(p);
  glUniform1i(glGetUniformLocation(p, "s"), 0);
  const float tri[] = {-1, -1, 3, -1, -1, 3};
  const GLint pos = glGetAttribLocation(p, "pos");
  glEnableVertexAttribArray(static_cast<GLuint>(pos));
  glVertexAttribPointer(static_cast<GLuint>(pos), 2, GL_FLOAT, GL_FALSE, 0, tri);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisableVertexAttribArray(static_cast<GLuint>(pos));
  CHECK(near(pixel(10, 10), 0, 255, 0) && near(pixel(60, 60), 0, 255, 0));
  glUseProgram(0);
  glDeleteProgram(p);
  glDeleteFramebuffers(1, &fb);
  glDeleteTextures(1, &ms);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_arrays() {
  Fixture f;
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const float positions[] = {0, 0, 32, 0, 32, 32, 0, 32};
  const uint8_t colors[] = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
  glEnableClientState(GL_VERTEX_ARRAY);
  glEnableClientState(GL_COLOR_ARRAY);
  glVertexPointer(2, GL_FLOAT, 0, positions);
  glColorPointer(4, GL_UNSIGNED_BYTE, 0, colors);
  glDrawArrays(GL_QUADS, 0, 4);
  CHECK(near(pixel(10, 10), 255, 0, 0));
  CHECK(near(pixel(40, 40), 0, 0, 0));
  // indexed, from client memory, and through buffer objects
  const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
  glTranslatef(32, 32, 0);
  glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, indices);
  CHECK(near(pixel(40, 40), 255, 0, 0));
  glLoadIdentity();
  glClear(GL_COLOR_BUFFER_BIT);
  GLuint buffers[2] = {0, 0};
  glGenBuffers(2, buffers);
  glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
  glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions, GL_STATIC_DRAW);
  glVertexPointer(2, GL_FLOAT, 0, nullptr);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
  glDisableClientState(GL_COLOR_ARRAY);
  glColor3f(0, 1, 0);
  glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
  CHECK(near(pixel(10, 10), 0, 255, 0));
  // a mapped buffer
  float* mapped = static_cast<float*>(glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY));
  CHECK(mapped != nullptr);
  if (mapped) {
    for (int i = 0; i < 8; ++i) mapped[i] = positions[i] + 32;
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
  }
  glClear(GL_COLOR_BUFFER_BIT);
  glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
  CHECK(near(pixel(10, 10), 0, 0, 0));
  CHECK(near(pixel(40, 40), 0, 255, 0));
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(2, buffers);
  glDisableClientState(GL_VERTEX_ARRAY);
  // interleaved
  struct V { float c[3]; float p[3]; };
  const V quad[4] = {{{0, 0, 1}, {0, 0, 0}}, {{0, 0, 1}, {64, 0, 0}}, {{0, 0, 1}, {64, 64, 0}}, {{0, 0, 1}, {0, 64, 0}}};
  glInterleavedArrays(GL_C3F_V3F, 0, quad);
  glDrawArrays(GL_QUADS, 0, 4);
  CHECK(near(pixel(30, 30), 0, 0, 255));
  glDisableClientState(GL_VERTEX_ARRAY);
  glDisableClientState(GL_COLOR_ARRAY);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_display_lists() {
  Fixture f;
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLuint list = glGenLists(2);
  CHECK(list != 0 && glIsList(list));
  glNewList(list, GL_COMPILE);
  glColor3f(1, 0, 1);
  glBegin(GL_TRIANGLES); glVertex2f(0, 0); glVertex2f(32, 0); glVertex2f(0, 32); glEnd();
  const float white[4] = {1, 1, 1, 1};
  glMaterialfv(GL_FRONT, GL_EMISSION, white);      // client data is copied into the list
  glEndList();
  CHECK(near(pixel(5, 5), 0, 0, 0));      // GL_COMPILE does not draw
  glCallList(list);
  CHECK(near(pixel(5, 5), 255, 0, 255));
  float emission[4] = {};
  glGetMaterialfv(GL_FRONT, GL_EMISSION, emission);
  CHECK(emission[0] == 1);
  // a list that calls another, with the arrays as they were when compiled
  const float positions[] = {32, 32, 64, 32, 64, 64};
  glEnableClientState(GL_VERTEX_ARRAY);
  glVertexPointer(2, GL_FLOAT, 0, positions);
  glNewList(list + 1, GL_COMPILE);
  glColor3f(0, 1, 1);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glEndList();
  glDisableClientState(GL_VERTEX_ARRAY);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLubyte which[2] = {0, 1};
  glListBase(list);
  glCallLists(2, GL_UNSIGNED_BYTE, which);
  CHECK(near(pixel(5, 5), 255, 0, 255));
  CHECK(near(pixel(60, 40), 0, 255, 255));
  glDeleteLists(list, 2);
  CHECK(!glIsList(list));
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_pixels() {
  Fixture f(false, true);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  uint8_t block[4 * 4 * 4];
  for (int i = 0; i < 16; ++i) { block[i * 4] = 10; block[i * 4 + 1] = 200; block[i * 4 + 2] = 30; block[i * 4 + 3] = 255; }
  glRasterPos2i(8, 8);
  glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, block);
  CHECK(near(pixel(9, 9), 10, 200, 30, 1));
  CHECK(near(pixel(13, 13), 0, 0, 0));
  glPixelZoom(2, 2);
  glRasterPos2i(20, 20);
  glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, block);
  glPixelZoom(1, 1);
  CHECK(near(pixel(27, 27), 10, 200, 30, 1));
  // a bitmap in the raster colour, and the raster position moves
  const uint8_t bits[8] = {0xFF, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0xFF};
  glColor3f(1, 1, 0);
  glRasterPos2i(40, 40);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glBitmap(8, 8, 0, 0, 10, 0, bits);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  CHECK(near(pixel(40, 40), 255, 255, 0));
  CHECK(near(pixel(43, 43), 0, 0, 0));
  float raster[4] = {};
  glGetFloatv(GL_CURRENT_RASTER_POSITION, raster);
  CHECK(raster[0] == 50 && raster[1] == 40);
  // the same bitmap in a display list, rows padded to 4 bytes as the default alignment has them (what wglUseFontBitmaps makes)
  const uint8_t padded[8 * 4] = {0xFF, 0, 0, 0, 0x81, 0, 0, 0, 0x81, 0, 0, 0, 0x81, 0, 0, 0, 0x81, 0, 0, 0, 0x81, 0, 0, 0, 0x81, 0, 0, 0, 0xFF, 0, 0, 0};
  const GLuint glyph = glGenLists(1);
  glNewList(glyph, GL_COMPILE);
  glBitmap(8, 8, 0, 0, 9, 0, padded);
  glEndList();
  glRasterPos2i(50, 50);
  glCallList(glyph);
  glCallList(glyph);
  glGetFloatv(GL_CURRENT_RASTER_POSITION, raster);
  CHECK(raster[0] == 68);
  CHECK(near(pixel(59, 50), 255, 255, 0));
  CHECK(glGetError() == GL_NO_ERROR);
  // copy pixels
  glRasterPos2i(0, 40);
  glCopyPixels(8, 8, 4, 4, GL_COLOR);
  CHECK(near(pixel(1, 41), 10, 200, 30, 1));
  // read back as a packed type with row padding
  uint16_t packed[4] = {};
  glReadPixels(8, 8, 1, 1, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, packed);
  CHECK((packed[0] >> 11) == 1 && ((packed[0] >> 5) & 63) == 49);
  // accumulation: average of two pictures
  glClearAccum(0, 0, 0, 0);
  glClear(GL_ACCUM_BUFFER_BIT);
  glClearColor(1, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glAccum(GL_ACCUM, 0.5f);
  glClearColor(0, 0, 1, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glAccum(GL_ACCUM, 0.5f);
  glAccum(GL_RETURN, 1);
  CHECK(near(pixel(30, 30), 128, 0, 128, 2));
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_state_stacks_and_get() {
  Fixture f;
  glEnable(GL_LIGHTING);
  glColor3f(0.25f, 0.5f, 0.75f);
  glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT);
  glDisable(GL_LIGHTING);
  glColor3f(1, 1, 1);
  glPopAttrib();
  CHECK(glIsEnabled(GL_LIGHTING));
  float c[4] = {};
  glGetFloatv(GL_CURRENT_COLOR, c);
  CHECK(c[0] == 0.25f && c[2] == 0.75f);
  glTranslatef(1, 2, 3);
  float m[16] = {};
  glGetFloatv(GL_MODELVIEW_MATRIX, m);
  CHECK(m[12] == 1 && m[13] == 2 && m[14] == 3);
  glPushMatrix();
  glRotatef(90, 0, 0, 1);
  glPopMatrix();
  glGetFloatv(GL_MODELVIEW_MATRIX, m);
  CHECK(m[0] == 1 && m[12] == 1);
  GLint depth = 0;
  glGetIntegerv(GL_MODELVIEW_STACK_DEPTH, &depth);
  CHECK(depth == 1);
  GLint max_lights = 0;
  glGetIntegerv(GL_MAX_LIGHTS, &max_lights);
  CHECK(max_lights == 8);
  GLboolean mask[4] = {};
  glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  CHECK(mask[0] && !mask[1] && mask[2] && !mask[3]);
  glColorMask(1, 1, 1, 1);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 3);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
  glPopClientAttrib();
  GLint align = 0;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
  CHECK(align == 4);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_selection_and_feedback() {
  Fixture f;
  GLuint hits[64] = {};
  glSelectBuffer(64, hits);
  glRenderMode(GL_SELECT);
  glInitNames();
  glPushName(7);
  glRectf(0, 0, 10, 10);      // inside
  glLoadName(8);
  glRectf(100, 100, 110, 110);      // outside the view volume
  glLoadName(9);
  glBegin(GL_POINTS); glVertex2f(5, 5); glEnd();
  const GLint count = glRenderMode(GL_RENDER);
  CHECK(count == 2);
  CHECK(hits[0] == 1 && hits[3] == 7);
  CHECK(hits[4] == 1 && hits[7] == 9);
  float fb[64] = {};
  glFeedbackBuffer(64, GL_2D, fb);
  glRenderMode(GL_FEEDBACK);
  glBegin(GL_POINTS); glVertex2f(5, 6); glEnd();
  glPassThrough(42);
  glBegin(GL_LINES); glVertex2f(1, 1); glVertex2f(2, 2); glEnd();
  const GLint values = glRenderMode(GL_RENDER);
  CHECK(values == 3 + 2 + 5);
  CHECK(fb[0] == GL_POINT_TOKEN && fb[1] == 5 && fb[2] == 6);
  CHECK(fb[3] == GL_PASS_THROUGH_TOKEN && fb[4] == 42);
  CHECK(fb[5] == GL_LINE_RESET_TOKEN);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_glsl_program() {
  Fixture f;
  const char* vs = "#version 300 es\nin vec4 pos;\nuniform vec2 offset;\nvoid main(){ gl_Position = vec4(pos.xy + offset, 0.0, 1.0); }\n";
  const char* fs = "#version 300 es\nprecision mediump float;\nuniform vec4 color;\nout vec4 o;\nvoid main(){ o = color; }\n";
  const GLuint v = glCreateShader(GL_VERTEX_SHADER), s = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(v, 1, &vs, nullptr);
  glShaderSource(s, 1, &fs, nullptr);
  glCompileShader(v);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(v, GL_COMPILE_STATUS, &ok);
  CHECK(ok == GL_TRUE);
  const GLuint p = glCreateProgram();
  CHECK(p != v && p != s);
  glAttachShader(p, v);
  glAttachShader(p, s);
  glBindAttribLocation(p, 3, "pos");
  glLinkProgram(p);
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  CHECK(ok == GL_TRUE);
  glUseProgram(p);
  glUniform4f(glGetUniformLocation(p, "color"), 0, 1, 0, 1);
  glUniform2f(glGetUniformLocation(p, "offset"), 0.5f, 0.5f);
  GLint current = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &current);
  CHECK(current == int(p));
  const float tri[] = {-0.5f, -0.5f, 0.5f, -0.5f, -0.5f, 0.5f};
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnableVertexAttribArray(3);
  glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 0, tri);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisableVertexAttribArray(3);
  CHECK(near(pixel(36, 36), 0, 255, 0));
  CHECK(near(pixel(10, 10), 0, 0, 0));
  float got[4] = {};
  glGetUniformfv(p, glGetUniformLocation(p, "color"), got);
  CHECK(got[1] == 1);
  glUseProgram(0);
  glDeleteProgram(p);
  glDeleteShader(v);
  glDeleteShader(s);
  CHECK(!glIsProgram(p));
  CHECK(glGetError() == GL_NO_ERROR);
}

static GLuint build(const char* vs, const char* fs) {
  const GLuint v = glCreateShader(GL_VERTEX_SHADER), s = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(v, 1, &vs, nullptr);
  glShaderSource(s, 1, &fs, nullptr);
  glCompileShader(v);
  glCompileShader(s);
  GLint ok = 0;
  char log[512] = {};
  glGetShaderiv(v, GL_COMPILE_STATUS, &ok);
  if (!ok) { glGetShaderInfoLog(v, sizeof(log), nullptr, log); printf("vertex shader: %s\n", log); }
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) { glGetShaderInfoLog(s, sizeof(log), nullptr, log); printf("fragment shader: %s\n", log); }
  const GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, s);
  glLinkProgram(p);
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) { glGetProgramInfoLog(p, sizeof(log), nullptr, log); printf("link: %s\n", log); }
  glDeleteShader(v);
  glDeleteShader(s);
  return ok ? p : 0;
}

// All 16 texture units for a program (Unigine's engine refuses fewer): a fragment shader that samples every unit, and units 14 and 15, which
// glDrawPixels borrows for its own quad, as the program left them after it.
static void test_sixteen_texture_units() {
  Fixture f;
  GLint units = 0, combined = 0, vertex = 0;
  glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
  glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combined);
  glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &vertex);
  CHECK(units == 16 && combined == 16 && vertex == 16);
  // texture i is one texel: red = 16 * i, green = 255 only on unit 15
  GLuint tex[16];
  glGenTextures(16, tex);
  for (int i = 0; i < 16; ++i) {
    const uint8_t texel[4] = {uint8_t(16 * i), uint8_t(i == 15 ? 255 : 0), 0, 255};
    glActiveTexture(GL_TEXTURE0 + i);
    glBindTexture(GL_TEXTURE_2D, tex[i]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  }
  CHECK(glGetError() == GL_NO_ERROR);
  const char* vs = "#version 330\nlayout(location=0) in vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
  // the average of the reds is (0 + 16 + ... + 240) / 16 / 255 = 120 / 255; the green comes from unit 15 alone; blue says unit 14 is unit 14 (red 224)
  const char* fs =
      "#version 330\nuniform sampler2D s[16];\nout vec4 o;\n"
      "void main(){ vec4 sum = vec4(0.0); for (int i = 0; i < 16; ++i) sum += texture(s[i], vec2(0.5));\n"
      "  o = vec4(sum.r / 16.0, texture(s[15], vec2(0.5)).g, texture(s[14], vec2(0.5)).r, 1.0); }\n";
  const GLuint p = build(vs, fs);
  CHECK(p != 0);
  if (!p) return;
  glUseProgram(p);
  GLint samplers[16];
  for (int i = 0; i < 16; ++i) samplers[i] = i;
  glUniform1iv(glGetUniformLocation(p, "s"), 16, samplers);
  const float quad[] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
  auto draw = [&] {
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisableVertexAttribArray(0);
  };
  draw();
  CHECK(glGetError() == GL_NO_ERROR);
  const Pixel first = pixel(30, 30);
  if (!near(first, 120, 255, 224, 2)) printf("  16 units: got %d %d %d\n", first.r, first.g, first.b);
  CHECK(near(first, 120, 255, 224, 2));
  // glDrawPixels on its own quad, then the program again: units 14 and 15 still hold the program's textures, and the active unit is unchanged
  glActiveTexture(GL_TEXTURE0 + 3);
  glUseProgram(0);
  const uint8_t block[4] = {1, 2, 3, 255};
  glRasterPos2i(0, 0);
  glDrawPixels(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, block);
  GLint active = 0, bound15 = 0, bound14 = 0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
  glActiveTexture(GL_TEXTURE0 + 15);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound15);
  glActiveTexture(GL_TEXTURE0 + 14);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound14);
  CHECK(active == GL_TEXTURE0 + 3 && bound15 == GLint(tex[15]) && bound14 == GLint(tex[14]));
  glUseProgram(p);
  draw();
  CHECK(near(pixel(30, 30), 120, 255, 224, 2));
  glUseProgram(0);
  glDeleteProgram(p);
  glDeleteTextures(16, tex);
  CHECK(glGetError() == GL_NO_ERROR);
}

// The GL 3.0-3.2 commands a GL 3.3 renderer (Unigine's) looks up by name: fragment output locations, integer texture parameters and attribute queries,
// conditional rendering, sample mask and positions, multisample and buffer textures.
static void test_gl3_commands() {
  Fixture f;
  const char* vs = "#version 330\nlayout(location=0) in vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "#version 330\nout vec4 a;\nout vec4 b;\nvoid main(){ a = vec4(1.0, 0.0, 0.0, 1.0); b = vec4(0.0, 0.0, 1.0, 1.0); }\n";
  // two outputs without layout(location): distinct locations, the lowest free ones
  GLuint p = build(vs, fs);
  CHECK(p != 0);
  const GLint la = glGetFragDataLocation(p, "a"), lb = glGetFragDataLocation(p, "b");
  CHECK(la >= 0 && lb >= 0 && la != lb && la + lb == 1);
  // glBindFragDataLocation before linking: "b" is colour 0, "a" colour 1, and colour 0 is what the window shows
  glBindFragDataLocation(p, 0, "b");
  glBindFragDataLocation(p, 1, "a");
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  CHECK(ok == GL_TRUE && glGetFragDataLocation(p, "b") == 0 && glGetFragDataLocation(p, "a") == 1);
  glBindFragDataLocation(p, 99, "a");
  CHECK(glGetError() == GL_INVALID_VALUE);
  glBindFragDataLocation(p, 0, "gl_FragColor");
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glUseProgram(p);
  const float quad[] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
  // conditional rendering: a query with no samples discards the draw, one that passed draws it; nested, unmatched and bad arguments are errors
  GLuint query = 0;
  glGenQueries(1, &query);
  glBeginQuery(0x8914 /* GL_SAMPLES_PASSED */, query);
  glEndQuery(0x8914);
  glBeginConditionalRender(query, GL_QUERY_WAIT);
  glBeginConditionalRender(query, GL_QUERY_WAIT);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glEndConditionalRender();
  glEndConditionalRender();
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glBeginConditionalRender(12345, GL_QUERY_WAIT);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glBeginConditionalRender(query, 0x1234);
  CHECK(glGetError() == GL_INVALID_ENUM);
  CHECK(near(pixel(30, 30), 0, 0, 0));
  glBeginQuery(0x8914, query);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glEndQuery(0x8914);
  glBeginConditionalRender(query, GL_QUERY_WAIT);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glEndConditionalRender();
  glDisableVertexAttribArray(0);
  CHECK(near(pixel(30, 30), 0, 0, 255));
  glUseProgram(0);
  glDeleteProgram(p);
  glDeleteQueries(1, &query);
  // a layout(location) wins over a binding
  const char* fs2 = "#version 330\nlayout(location=0) out vec4 c;\nvoid main(){ c = vec4(1.0); }\n";
  p = build(vs, fs2);
  glBindFragDataLocation(p, 3, "c");
  glLinkProgram(p);
  CHECK(glGetFragDataLocation(p, "c") == 0);
  glDeleteProgram(p);

  // integer texture parameters: the border colour as the integers themselves
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  const GLint border[4] = {5, -7, 300, 1};
  glTexParameterIiv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
  GLint back[4] = {};
  glGetTexParameterIiv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, back);
  CHECK(back[0] == 5 && back[1] == -7 && back[2] == 300 && back[3] == 1);
  const GLuint wrap = GL_CLAMP_TO_EDGE;
  glTexParameterIuiv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap);
  GLuint wrap_back = 0;
  glGetTexParameterIuiv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap_back);
  CHECK(wrap_back == GL_CLAMP_TO_EDGE);
  glDeleteTextures(1, &tex);
  // integer attribute queries
  glVertexAttribI4i(2, -3, 4, 5, 6);
  GLint current[4] = {};
  glGetVertexAttribIiv(2, GL_CURRENT_VERTEX_ATTRIB, current);
  CHECK(current[0] == -3 && current[1] == 4 && current[3] == 6);
  glVertexAttribI4ui(2, 7, 8, 9, 4000000000u);
  GLuint ucurrent[4] = {};
  glGetVertexAttribIuiv(2, GL_CURRENT_VERTEX_ATTRIB, ucurrent);
  CHECK(ucurrent[0] == 7 && ucurrent[3] == 4000000000u);
  // the sample mask and the sample positions
  GLint words = 0, mask = 0;
  glSampleMaski(0, 0x5);
  glGetIntegerv(GL_MAX_SAMPLE_MASK_WORDS, &words);
  glGetIntegerv(GL_SAMPLE_MASK_VALUE, &mask);
  CHECK(words == 1 && mask == 5);
  glSampleMaski(1, 0);
  CHECK(glGetError() == GL_INVALID_VALUE);
  float position[2] = {};
  glGetMultisamplefv(GL_SAMPLE_POSITION, 0, position);
  CHECK(position[0] == 0.5f && position[1] == 0.5f);
  glGetMultisamplefv(GL_SAMPLE_POSITION, 1, position);
  CHECK(glGetError() == GL_INVALID_VALUE);
  // a multisample texture: its storage (one sample a texel), again with another size; a framebuffer takes it
  GLuint ms = 0;
  glGenTextures(1, &ms);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 8, 4, GL_TRUE);
  GLint w = 0, h = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_TEXTURE_WIDTH, &w);
  glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_TEXTURE_HEIGHT, &h);
  CHECK(w == 8 && h == 4);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 16, 16, GL_TRUE);
  glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_TEXTURE_WIDTH, &w);
  CHECK(w == 16 && glGetError() == GL_NO_ERROR);
  glTexImage2DMultisample(GL_TEXTURE_2D, 4, GL_RGBA8, 16, 16, GL_TRUE);
  CHECK(glGetError() == GL_INVALID_ENUM);
  GLuint fb = 0;
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_FRAMEBUFFER, fb);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, ms, 0);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (status != GL_FRAMEBUFFER_COMPLETE) printf("  multisample texture framebuffer: status 0x%x\n", status);
  CHECK(status == GL_FRAMEBUFFER_COMPLETE);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fb);
  glDeleteTextures(1, &ms);
  // a buffer texture: the buffer, its size and the format are what the texture reports
  GLuint buffer = 0, tb = 0;
  glGenBuffers(1, &buffer);
  glBindBuffer(GL_TEXTURE_BUFFER, buffer);
  glBufferData(GL_TEXTURE_BUFFER, 64, nullptr, GL_STATIC_DRAW);
  glGenTextures(1, &tb);
  glBindTexture(GL_TEXTURE_BUFFER, tb);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, buffer);
  GLint bound = 0, size = 0, format = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_BUFFER, 0, GL_TEXTURE_BUFFER_DATA_STORE_BINDING, &bound);
  glGetTexLevelParameteriv(GL_TEXTURE_BUFFER, 0, GL_TEXTURE_BUFFER_SIZE, &size);
  glGetTexLevelParameteriv(GL_TEXTURE_BUFFER, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
  if (!(bound == GLint(buffer) && size == 64 && format == GL_RGBA32F)) printf("  buffer texture: bound %d (want %u) size %d format 0x%x error 0x%x\n", bound, buffer, size, format, glGetError());
  CHECK(bound == GLint(buffer) && size == 64 && format == GL_RGBA32F);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, 9999);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glTexBuffer(GL_TEXTURE_2D, GL_RGBA32F, buffer);
  CHECK(glGetError() == GL_INVALID_ENUM);
  glDeleteTextures(1, &tb);
  glDeleteBuffers(1, &buffer);
  CHECK(glGetError() == GL_NO_ERROR);
}

// Desktop GLSL with the compatibility built-ins, fed by the fixed-function state.

static void test_gl33_packed_and_queries() {
  Fixture f;
  // Packed immediate vertices and colours: 2_10_10_10 unsigned, components in [0, 1]; scale the unit quad to the window.
  const auto upack = [](uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | (y << 10) | (z << 20) | (w << 30); };
  const auto spack = [](int32_t x, int32_t y, int32_t z, int32_t w) {
    return (static_cast<uint32_t>(x) & 1023u) | ((static_cast<uint32_t>(y) & 1023u) << 10) | ((static_cast<uint32_t>(z) & 1023u) << 20) | ((static_cast<uint32_t>(w) & 3u) << 30);
  };
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glScalef(W, H, 1.0f);
  glBegin(GL_TRIANGLES);
  glColorP3ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 0, 3));
  glVertexP2ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(0, 0, 0, 0));
  glVertexP2ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 0, 0));
  glVertexP2ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(0, 1023, 0, 0));
  glEnd();
  glScalef(1.0f / W, 1.0f / H, 1.0f);
  CHECK(near(pixel(10, 10), 255, 0, 0));
  // The current values of the remaining packed fixed-function commands.
  const GLuint color[1] = {upack(1023, 0, 1023, 3)};
  glColorP3uiv(GL_UNSIGNED_INT_2_10_10_10_REV, color);
  GLfloat cur[4] = {};
  glGetFloatv(GL_CURRENT_COLOR, cur);
  CHECK(cur[0] == 1.0f && cur[1] == 0.0f && cur[2] == 1.0f && cur[3] == 1.0f);
  glColorP4ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(0, 1023, 0, 0));
  glGetFloatv(GL_CURRENT_COLOR, cur);
  CHECK(cur[0] == 0.0f && cur[1] == 1.0f && cur[2] == 0.0f && cur[3] == 0.0f);
  glSecondaryColorP3ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 0, 3));
  glGetFloatv(GL_CURRENT_SECONDARY_COLOR, cur);
  CHECK(cur[0] == 1.0f && cur[1] == 0.0f && cur[2] == 0.0f);
  glNormalP3ui(GL_INT_2_10_10_10_REV, spack(511, -511, 0, 0));
  glGetFloatv(GL_CURRENT_NORMAL, cur);
  CHECK(cur[0] == 1.0f && cur[1] == -1.0f && cur[2] == 0.0f);
  glTexCoordP2ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 0, 0));
  glMultiTexCoordP1ui(GL_TEXTURE1, GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 0, 0));
  const GLuint multi[1] = {upack(0, 1023, 0, 0)};
  glMultiTexCoordP2uiv(GL_TEXTURE2, GL_UNSIGNED_INT_2_10_10_10_REV, multi);
  glTexCoordP3ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 1023, 0));
  glTexCoordP4ui(GL_UNSIGNED_INT_2_10_10_10_REV, upack(1023, 0, 0, 3));
  glSecondaryColorP3uiv(GL_UNSIGNED_INT_2_10_10_10_REV, color);
  const GLuint normal[1] = {spack(0, 511, 0, 0)};
  glNormalP3uiv(GL_INT_2_10_10_10_REV, normal);
  CHECK(glGetError() == GL_NO_ERROR);
  glColorP3ui(GL_FLOAT, 0);
  CHECK(glGetError() == GL_INVALID_ENUM);
  glVertexP3ui(0x1234, 0);
  CHECK(glGetError() == GL_INVALID_ENUM);
  // Packed generic vertex attributes: normalized and raw, signed and unsigned.
  glVertexAttribP4ui(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, upack(1023, 0, 1023, 3));
  GLfloat attr[4] = {};
  glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, attr);
  CHECK(attr[0] == 1.0f && attr[1] == 0.0f && attr[2] == 1.0f && attr[3] == 1.0f);
  const GLuint raw[1] = {spack(-512, 511, 0, -2)};
  glVertexAttribP4uiv(2, GL_INT_2_10_10_10_REV, GL_FALSE, raw);
  glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, attr);
  CHECK(attr[0] == -512.0f && attr[1] == 511.0f && attr[2] == 0.0f && attr[3] == -2.0f);
  glVertexAttribP3ui(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, upack(1023, 1023, 0, 0));
  glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, attr);
  CHECK(attr[0] == 1.0f && attr[1] == 1.0f && attr[2] == 0.0f && attr[3] == 1.0f);
  const GLuint p3[1] = {upack(0, 0, 1023, 0)};
  glVertexAttribP3uiv(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, p3);
  glVertexAttribP2ui(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, upack(1023, 1023, 0, 0));
  glVertexAttribP1ui(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, upack(1023, 0, 0, 0));
  glVertexAttribP1uiv(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, color);
  glVertexAttribP2uiv(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, multi);
  glVertexAttribP4uiv(2, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, color);
  glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, attr);
  CHECK(attr[0] == 1.0f && attr[1] == 0.0f && attr[2] == 1.0f && attr[3] == 1.0f);
  glVertexAttribP1ui(2, GL_FLOAT, GL_TRUE, 0);
  CHECK(glGetError() == GL_INVALID_ENUM);

  // Query counters and elapsed time (in the test clock: microseconds -> nanoseconds).
  GLuint query = 0;
  glGenQueries(1, &query);
  g_test_uptime_us = 1000;
  glBeginQuery(GL_TIME_ELAPSED, query);
  GLint current_query = 0;
  glGetQueryiv(GL_TIME_ELAPSED, GL_CURRENT_QUERY, &current_query);      // (flushes the begin at this clock)
  CHECK(current_query == static_cast<GLint>(query));
  g_test_uptime_us += 7;
  glEndQuery(GL_TIME_ELAPSED);
  GLint bits = 0;
  glGetQueryiv(GL_TIME_ELAPSED, GL_QUERY_COUNTER_BITS, &bits);
  CHECK(bits == 64);
  glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
  CHECK(bits == 64);
  GLuint64 elapsed = 0, available = 0;
  glGetQueryObjectui64v(query, GL_QUERY_RESULT, &elapsed);
  glGetQueryObjectui64v(query, GL_QUERY_RESULT_AVAILABLE, &available);
  CHECK(elapsed == 7000 && available == 1);
  g_test_uptime_us = 1234567;
  glQueryCounter(query, GL_TIMESTAMP);
  GLuint64 stamp = 0;
  glGetQueryObjectui64v(query, GL_QUERY_RESULT, &stamp);
  CHECK(stamp == 1234567000ull);
  GLint64 stamp_i64 = 0;
  glGetQueryObjecti64v(query, GL_QUERY_RESULT_AVAILABLE, &stamp_i64);
  CHECK(stamp_i64 == 1);
  GLint64 global_stamp = 0;
  glGetInteger64v(GL_TIMESTAMP, &global_stamp);
  CHECK(global_stamp == 1234567000ll);
  glQueryCounter(query, GL_SAMPLES_PASSED);
  CHECK(glGetError() == GL_INVALID_ENUM);
  glQueryCounter(0, GL_TIMESTAMP);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glDeleteQueries(1, &query);

  // Indexed 64-bit state: uniform and transform feedback buffer bindings, and the indexed blend state.
  GLuint buffer = 0;
  glGenBuffers(1, &buffer);
  glBindBuffer(GL_UNIFORM_BUFFER, buffer);
  glBufferData(GL_UNIFORM_BUFFER, 64, nullptr, GL_DYNAMIC_DRAW);
  glBindBufferRange(GL_UNIFORM_BUFFER, 1, buffer, 8, 16);
  GLint64 binding64 = 0, start64 = 0, size64 = 0;
  glGetInteger64i_v(GL_UNIFORM_BUFFER_BINDING, 1, &binding64);
  glGetInteger64i_v(GL_UNIFORM_BUFFER_START, 1, &start64);
  glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, 1, &size64);
  CHECK(binding64 == static_cast<GLint64>(buffer) && start64 == 8 && size64 == 16);
  GLint binding32 = 0, start32 = 0, size32 = 0;
  glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 1, &binding32);
  glGetIntegeri_v(GL_UNIFORM_BUFFER_START, 1, &start32);
  glGetIntegeri_v(GL_UNIFORM_BUFFER_SIZE, 1, &size32);
  CHECK(binding32 == static_cast<GLint>(buffer) && start32 == 8 && size32 == 16);
  glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 2, buffer, 0, 32);
  glGetInteger64i_v(GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 2, &binding64);
  glGetInteger64i_v(GL_TRANSFORM_FEEDBACK_BUFFER_START, 2, &start64);
  glGetInteger64i_v(GL_TRANSFORM_FEEDBACK_BUFFER_SIZE, 2, &size64);
  CHECK(binding64 == static_cast<GLint64>(buffer) && start64 == 0 && size64 == 32);
  glBlendFunci(1, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  GLint blend_src = 0, blend_dst = 0;
  glGetIntegeri_v(GL_BLEND_SRC_RGB, 1, &blend_src);
  glGetIntegeri_v(GL_BLEND_DST_ALPHA, 1, &blend_dst);
  CHECK(blend_src == GL_SRC_ALPHA && blend_dst == GL_ONE_MINUS_SRC_ALPHA);
  glGetIntegeri_v(0x1234, 0, &blend_src);
  CHECK(glGetError() == GL_INVALID_ENUM);
  glGetInteger64i_v(GL_UNIFORM_BUFFER_START, 99, &start64);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glDeleteBuffers(1, &buffer);

  // Fragment data indices and dual-source blending.
  const char* vs = "#version 330\nlayout(location=0) in vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "#version 330\nout vec4 a;\nout vec4 b;\nvoid main(){ a = vec4(1.0, 1.0, 1.0, 1.0); b = vec4(1.0, 0.0, 0.0, 1.0); }\n";
  GLuint p = build(vs, fs);
  CHECK(p != 0);
  glBindFragDataLocationIndexed(p, 0, 0, "a");
  glBindFragDataLocationIndexed(p, 0, 1, "b");
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  CHECK(ok == GL_TRUE);
  CHECK(glGetFragDataIndex(p, "a") == 0 && glGetFragDataIndex(p, "b") == 1);
  CHECK(glGetFragDataLocation(p, "a") == 0 && glGetFragDataLocation(p, "b") == 0);
  CHECK(glGetProgramResourceLocationIndex(p, GL_PROGRAM_OUTPUT, "a") == 0 && glGetProgramResourceLocationIndex(p, GL_PROGRAM_OUTPUT, "b") == 1);
  glBindFragDataLocationIndexed(p, 0, 2, "a");
  CHECK(glGetError() == GL_INVALID_VALUE);
  glBindFragDataLocationIndexed(p, 0, 0, "gl_FragColor");
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glBindFragDataLocationIndexed(9999, 0, 0, "a");
  CHECK(glGetError() == GL_INVALID_VALUE);
  glGetFragDataIndex(9999, "a");
  CHECK(glGetError() == GL_INVALID_VALUE);
  GLint max_dual = 0;
  glGetIntegerv(GL_MAX_DUAL_SOURCE_DRAW_BUFFERS, &max_dual);
  CHECK(max_dual >= 1);
  glUseProgram(p);
  const float quad[] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC1_COLOR, GL_ZERO);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glDisableVertexAttribArray(0);
  glDisable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ZERO);
  glUseProgram(0);
  CHECK(near(pixel(30, 30), 255, 0, 0));
  glDeleteProgram(p);
  // An unlinked program and a non-output name.
  p = glCreateProgram();
  CHECK(glGetFragDataIndex(p, "a") == -1 && glGetError() == GL_INVALID_OPERATION);
  glDeleteProgram(p);
  p = build(vs, fs);
  CHECK(glGetFragDataIndex(p, "missing") == -1);
  glDeleteProgram(p);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_desktop_glsl() {
  Fixture f;
  const GLuint p = build("#version 120\nvarying vec4 tint;\nvoid main(){ gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; gl_FrontColor = gl_Color; tint = vec4(gl_MultiTexCoord0.xy, 0.0, 1.0); }\n",
                         "#version 120\nvarying vec4 tint;\nvoid main(){ gl_FragColor = gl_Color + tint; }\n");
  CHECK(p != 0);
  glUseProgram(p);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glColor3f(1, 0, 0);
  glTexCoord2f(0, 1);
  glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(32, 0); glVertex2f(32, 32); glVertex2f(0, 32); glEnd();
  CHECK(near(pixel(10, 10), 255, 255, 0));      // the colour plus the texture coordinate's green
  CHECK(near(pixel(50, 50), 0, 0, 0));
  glUseProgram(0);
  glDeleteProgram(p);
  // ftransform() and no #version at all (1.10)
  const GLuint q = build("void main(){ gl_Position = ftransform(); }\n", "void main(){ gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); }\n");
  CHECK(q != 0);
  glUseProgram(q);
  glRectf(32, 32, 64, 64);
  CHECK(near(pixel(50, 50), 0, 0, 255));
  glUseProgram(0);
  glDeleteProgram(q);
  // 3.30 core style: explicit locations, own outputs
  const GLuint r = build("#version 330 core\nlayout(location = 2) in vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n",
                         "#version 330 core\nout vec4 color;\nuniform sampler2D unused;\nvoid main(){ color = vec4(0.0, 1.0, 1.0, 1.0); }\n");
  CHECK(r != 0);
  glUseProgram(r);
  const float tri[] = {-1, -1, 1, -1, -1, 1};
  glEnableVertexAttribArray(2);
  glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, tri);
  glClear(GL_COLOR_BUFFER_BIT);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisableVertexAttribArray(2);
  CHECK(near(pixel(5, 5), 0, 255, 255));
  glUseProgram(0);
  glDeleteProgram(r);
  // 1.30 with gl_FragColor and texture2D
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  const uint8_t texel[4] = {200, 100, 50, 255};
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  const GLuint t = build("#version 130\nvoid main(){ gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; gl_TexCoord[0] = gl_MultiTexCoord0; }\n",
                         "#version 130\nuniform sampler2D tex;\nvoid main(){ gl_FragColor = texture2D(tex, gl_TexCoord[0].st); }\n");
  CHECK(t != 0);
  glUseProgram(t);
  glUniform1i(glGetUniformLocation(t, "tex"), 0);
  glRectf(0, 0, 64, 64);
  CHECK(near(pixel(30, 30), 200, 100, 50));
  glUseProgram(0);
  glDeleteProgram(t);
  glDeleteTextures(1, &tex);
  // the uniform state of the compatibility profile: lights, materials, the depth range
  const float diffuse[4] = {0.5f, 0.25f, 0, 1};
  glLightfv(GL_LIGHT3, GL_DIFFUSE, diffuse);
  const float emission[4] = {0, 0, 0.75f, 1};
  glMaterialfv(GL_FRONT, GL_EMISSION, emission);
  glDepthRange(0.25, 0.75);
  const GLuint st = build("#version 110\nvoid main(){ gl_Position = ftransform(); }\n",
                          "#version 110\nvoid main(){ gl_FragColor = vec4(gl_LightSource[3].diffuse.rg, gl_FrontMaterial.emission.b, gl_DepthRange.diff); }\n");
  CHECK(st != 0);
  glUseProgram(st);
  glRectf(0, 0, 64, 64);
  CHECK(near(pixel(30, 30), 128, 64, 191, 2));
  glUseProgram(0);
  glDeleteProgram(st);
  glDepthRange(0, 1);
  CHECK(glGetError() == GL_NO_ERROR);
}

// Several shaders in one stage, linked together: each compiles on its own (no main needed), globals of one name are one variable, a prototype finds its body in
// another shader, and a function is visible only where it is declared.
static GLuint build_units(const char* const* vs, int nvs, const char* const* fs, int nfs, bool expect_link) {
  const GLuint p = glCreateProgram();
  for (int stage = 0; stage < 2; ++stage) {
    const char* const* list = stage == 0 ? vs : fs;
    for (int i = 0; i < (stage == 0 ? nvs : nfs); ++i) {
      const GLuint s = glCreateShader(stage == 0 ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
      glShaderSource(s, 1, &list[i], nullptr);
      glCompileShader(s);
      GLint ok = 0;
      glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
      CHECK(ok);
      glAttachShader(p, s);
      glDeleteShader(s);      // (stays while attached)
    }
  }
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  CHECK((ok != 0) == expect_link);
  if (expect_link && !ok) {
    char log[512] = {};
    glGetProgramInfoLog(p, sizeof(log), nullptr, log);
    printf("link: %s\n", log);
  }
  return p;
}

static void test_several_shaders_per_stage() {
  Fixture f;
  const char* vs[] = {"#version 120\nvec4 place(vec4 v);\nvoid main(){ gl_Position = place(gl_Vertex); }\n",
                      "#version 120\nuniform float scale;\nvec4 place(vec4 v) { return gl_ModelViewProjectionMatrix * vec4(v.xyz * scale, 1.0); }\n"};
  const char* fs[] = {"#version 120\nuniform float scale;\nvec4 shade();\nvoid main(){ gl_FragColor = shade(); }\n",
                      "#version 120\nuniform float scale;\nfloat abs(float x) { return 1.0; }\nvec4 shade() { return vec4(scale * 0.5, abs(-0.25), 0.0, 1.0); }\n"};
  const GLuint p = build_units(vs, 2, fs, 2, true);
  GLint n = 0;
  glGetProgramiv(p, GL_ATTACHED_SHADERS, &n);
  CHECK(n == 4);
  GLint uniforms = 0;
  glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &uniforms);
  int scales = 0;      // (scale, once: one variable in every shader)
  for (GLint i = 0; i < uniforms; ++i) {
    char name[64] = {};
    GLint size = 0;
    GLenum type = 0;
    glGetActiveUniform(p, static_cast<GLuint>(i), sizeof(name), nullptr, &size, &type, name);
    if (!strcmp(name, "scale")) ++scales;
  }
  CHECK(scales == 1);
  glUseProgram(p);
  glUniform1f(glGetUniformLocation(p, "scale"), 1.0f);
  glRectf(0, 0, 64, 64);
  CHECK(near(pixel(30, 30), 128, 255, 0, 2));      // the user abs() defined in that shader
  GLuint shaders[4] = {};
  glGetAttachedShaders(p, 4, nullptr, shaders);
  glUseProgram(0);
  glDeleteProgram(p);
  CHECK(!glIsShader(shaders[0]) && !glIsShader(shaders[3]));      // (deleted while attached: gone with the program)
  // the built-in abs() where the user one is not declared
  const char* fs2[] = {"#version 120\nfloat half_abs(float);\nfloat abs(float x) { return 1.0; }\nvoid main(){ gl_FragColor = vec4(half_abs(-1.0), 0.0, 0.0, 1.0); }\n",
                       "#version 120\nfloat half_abs(float x) { return abs(x) * 0.25; }\n"};
  const char* vs1[] = {"#version 120\nvoid main(){ gl_Position = ftransform(); }\n"};
  const GLuint q = build_units(vs1, 1, fs2, 2, true);
  glUseProgram(q);
  glRectf(0, 0, 64, 64);
  CHECK(near(pixel(30, 30), 64, 0, 0, 2));
  glUseProgram(0);
  glDeleteProgram(q);
  // link errors: two mains, one global with two types, a function called but defined nowhere
  const char* two_mains[] = {"void main(){ gl_Position = ftransform(); }\n", "void main(){ gl_Position = vec4(0.0); }\n"};
  glDeleteProgram(build_units(two_mains, 2, fs, 2, false));
  const char* types[] = {"#version 120\nuniform float scale;\nvec4 place(vec4 v) { return v * scale; }\n", "#version 120\nuniform vec2 scale;\nvec4 place(vec4 v);\nvoid main(){ gl_Position = place(gl_Vertex); }\n"};
  glDeleteProgram(build_units(types, 2, fs, 2, false));
  const char* undefined[] = {"#version 120\nvec4 place(vec4 v);\nvoid main(){ gl_Position = place(gl_Vertex); }\n"};
  glDeleteProgram(build_units(undefined, 1, fs, 2, false));
  CHECK(glGetError() == GL_NO_ERROR);
}

// Geometry and tessellation stages.
static GLuint build_stages(const char* vs, const char* tcs, const char* tes, const char* gs, const char* fs, const char* const* captured = nullptr, int ncaptured = 0,
                           GLenum capture_mode = GL_INTERLEAVED_ATTRIBS) {
  const GLuint p = glCreateProgram();
  const char* const sources[5] = {vs, tcs, tes, gs, fs};
  const GLenum types[5] = {GL_VERTEX_SHADER, GL_TESS_CONTROL_SHADER, GL_TESS_EVALUATION_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
  for (int i = 0; i < 5; ++i) {
    if (!sources[i]) continue;
    const GLuint s = glCreateShader(types[i]);
    glShaderSource(s, 1, &sources[i], nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512] = {}; glGetShaderInfoLog(s, sizeof(log), nullptr, log); printf("shader %d: %s\n", i, log); }
    glAttachShader(p, s);
    glDeleteShader(s);
  }
  if (captured) glTransformFeedbackVaryings(p, ncaptured, captured, capture_mode);
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) { char log[512] = {}; glGetProgramInfoLog(p, sizeof(log), nullptr, log); printf("link: %s\n", log); glDeleteProgram(p); return 0; }
  return p;
}

static void test_geometry_and_tessellation() {
  Fixture f;
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  const char* vs = "#version 150\nin vec4 pos;\nout vec4 tint;\nvoid main(){ gl_Position = pos; tint = vec4(pos.xy * 0.5 + 0.5, 0.0, 1.0); }\n";
  const char* fs = "#version 150\nin vec4 color;\nout vec4 frag;\nvoid main(){ frag = color; }\n";
  // A point becomes a quad (a strip of 4), coloured by the invocation's primitive.
  const char* gs = "#version 150\nlayout(points) in;\nlayout(triangle_strip, max_vertices = 4) out;\nin vec4 tint[];\nout vec4 color;\n"
                   "void main(){ for (int i = 0; i < 4; ++i) { gl_Position = gl_in[0].gl_Position + vec4(float(i & 1) * 0.5 - 0.25, float(i >> 1) * 0.5 - 0.25, 0.0, 0.0);\n"
                   " color = gl_PrimitiveIDIn == 0 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0); EmitVertex(); } EndPrimitive(); }\n";
  const GLuint g = build_stages(vs, nullptr, nullptr, gs, fs);
  CHECK(g != 0);
  GLint value = 0;
  glGetProgramiv(g, GL_GEOMETRY_VERTICES_OUT, &value);
  CHECK(value == 4);
  glGetProgramiv(g, GL_GEOMETRY_INPUT_TYPE, &value);
  CHECK(value == GL_POINTS);
  glGetProgramiv(g, GL_GEOMETRY_OUTPUT_TYPE, &value);
  CHECK(value == GL_TRIANGLE_STRIP);
  GLuint vao = 0, vbo = 0;
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  const float points[8] = {-0.5f, -0.5f, 0, 1, 0.5f, 0.5f, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(points), points, GL_STATIC_DRAW);
  const GLint at = glGetAttribLocation(g, "pos");
  glEnableVertexAttribArray(static_cast<GLuint>(at));
  glVertexAttribPointer(static_cast<GLuint>(at), 4, GL_FLOAT, GL_FALSE, 0, nullptr);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(g);
  glDrawArrays(GL_POINTS, 0, 2);
  CHECK(glGetError() == GL_NO_ERROR);
  CHECK(near(pixel(16, 16), 255, 0, 0));      // around (-0.5, -0.5): the first point's quad
  CHECK(near(pixel(48, 48), 0, 0, 255));      // the second's
  CHECK(near(pixel(32, 32), 0, 0, 0));        // between them
  glDrawArrays(GL_TRIANGLES, 0, 3);           // (not the geometry stage's input primitive)
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glUseProgram(0);
  glDeleteProgram(g);

  // Triangles through a geometry stage that passes them on with a varying of its own.
  const char* gs_tri = "#version 150\nlayout(triangles) in;\nlayout(triangle_strip, max_vertices = 3) out;\nin vec4 tint[3];\nout vec4 color;\n"
                       "void main(){ for (int i = 0; i < gl_in.length(); ++i) { gl_Position = gl_in[i].gl_Position; color = vec4(0.0, 1.0, 0.0, 1.0) + tint[i] * 0.0; EmitVertex(); } }\n";
  const GLuint t = build_stages(vs, nullptr, nullptr, gs_tri, fs);
  CHECK(t != 0);
  const float tri[12] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(t);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  CHECK(glGetError() == GL_NO_ERROR);
  CHECK(near(pixel(10, 10), 0, 255, 0));
  CHECK(near(pixel(60, 60), 0, 0, 0));
  glUseProgram(0);
  glDeleteProgram(t);

  // Tessellation: a quad patch of four corners, the control stage passing them on (with a barrier between writing and reading the outputs), cut in 4 x 4.
  const char* tcs = "#version 150\n#extension GL_ARB_tessellation_shader : require\nlayout(vertices = 4) out;\nin vec4 tint[];\nout vec4 c_tint[];\n"
                    "void main(){ gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; c_tint[gl_InvocationID] = tint[gl_InvocationID]; barrier();\n"
                    " if (gl_InvocationID == 0) { gl_TessLevelOuter[0] = 4.0; gl_TessLevelOuter[1] = 4.0; gl_TessLevelOuter[2] = 4.0; gl_TessLevelOuter[3] = 4.0;\n"
                    " gl_TessLevelInner[0] = 4.0; gl_TessLevelInner[1] = c_tint[3].w * 4.0; } }\n";
  const char* tes = "#version 150\n#extension GL_ARB_tessellation_shader : require\nlayout(quads, equal_spacing, ccw) in;\nin vec4 c_tint[];\nout vec4 color;\n"
                    "void main(){ vec4 a = mix(gl_in[0].gl_Position, gl_in[1].gl_Position, gl_TessCoord.x), b = mix(gl_in[3].gl_Position, gl_in[2].gl_Position, gl_TessCoord.x);\n"
                    " gl_Position = mix(a, b, gl_TessCoord.y); color = vec4(1.0, 1.0, 0.0, 1.0) * c_tint[0].w; }\n";
  const GLuint q = build_stages(vs, tcs, tes, nullptr, fs);
  CHECK(q != 0);
  glGetProgramiv(q, GL_TESS_CONTROL_OUTPUT_VERTICES, &value);
  CHECK(value == 4);
  glGetProgramiv(q, GL_TESS_GEN_MODE, &value);
  CHECK(value == GL_QUADS);
  const float quad[16] = {-1, -1, 0, 1, 0, -1, 0, 1, 0, 0, 0, 1, -1, 0, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(q);
  glPatchParameteri(GL_PATCH_VERTICES, 4);
  glDrawArrays(GL_PATCHES, 0, 4);
  CHECK(glGetError() == GL_NO_ERROR);
  CHECK(near(pixel(8, 8), 255, 255, 0) && near(pixel(24, 24), 255, 255, 0) && near(pixel(30, 2), 255, 255, 0));      // the lower left quarter, all of it
  CHECK(near(pixel(40, 40), 0, 0, 0) && near(pixel(40, 10), 0, 0, 0));
  glDrawArrays(GL_TRIANGLES, 0, 3);      // (a tessellation program draws patches only)
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glUseProgram(0);
  glDeleteProgram(q);

  // An evaluation stage alone: the levels from glPatchParameterfv; triangles.
  const char* tes_tri = "#version 150\n#extension GL_ARB_tessellation_shader : require\nlayout(triangles) in;\nout vec4 color;\n"
                        "void main(){ gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position;\n"
                        " color = vec4(gl_TessLevelOuter[0] / 8.0, 0.0, 1.0, 1.0); }\n";
  const GLuint e = build_stages(vs, nullptr, tes_tri, nullptr, fs);
  CHECK(e != 0);
  glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
  const float outer[4] = {4, 4, 4, 4}, inner[2] = {3, 3};
  glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, outer);
  glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, inner);
  glPatchParameteri(GL_PATCH_VERTICES, 3);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(e);
  glDrawArrays(GL_PATCHES, 0, 3);
  CHECK(glGetError() == GL_NO_ERROR);
  CHECK(near(pixel(10, 10), 128, 0, 255, 2));
  CHECK(near(pixel(60, 60), 0, 0, 0));
  glUseProgram(0);
  glDeleteProgram(e);
  // link errors: a control stage without an evaluation stage; a geometry stage without its layouts
  CHECK(build_stages(vs, tcs, nullptr, nullptr, fs) == 0);
  CHECK(build_stages(vs, nullptr, nullptr, "#version 150\nvoid main(){ EmitVertex(); }\n", fs) == 0);
  glDeleteBuffers(1, &vbo);
  glDeleteVertexArrays(1, &vao);
  CHECK(glGetError() == GL_NO_ERROR);
}

// The floats a transform feedback buffer holds (and how many of `n` were written: the rest stay at -1).
static void read_floats(GLuint buffer, float* out, int n) {
  glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
  glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, n * 4, out);
}
static void reset_floats(GLuint buffer, int n) {
  float fill[64];
  for (int i = 0; i < 64; ++i) fill[i] = -1;
  glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
  glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, n * 4, fill, GL_DYNAMIC_COPY);
}

// Transform feedback from each stage that may end vertex processing: strips as separate primitives, the geometry and evaluation stages' vertices, the primitive
// queries, overflow, interleaved specials (gl_SkipComponents, gl_NextBuffer), pause/resume, objects and glDrawTransformFeedback.
static void test_transform_feedback_stages() {
  Fixture f;
  GLuint vao = 0, vbo = 0, tfb[2] = {0, 0}, queries[2] = {0, 0};
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &vbo);
  glGenBuffers(2, tfb);
  glGenQueries(2, queries);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  const float verts[16] = {0, 0, 0, 1, 1, 0, 0, 1, 2, 0, 0, 1, 3, 0, 0, 1};      // x = the vertex's number
  glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
  const char* fs = "#version 150\nout vec4 frag;\nvoid main(){ frag = vec4(1.0); }\n";
  const auto attrib = [&](GLuint p) {
    const GLint at = glGetAttribLocation(p, "pos");
    glEnableVertexAttribArray(static_cast<GLuint>(at));
    glVertexAttribPointer(static_cast<GLuint>(at), 4, GL_FLOAT, GL_FALSE, 0, nullptr);
  };
  float got[64];

  // The vertex stage, a strip of 4: two triangles (0 1 2) (2 1 3); the queries count both.
  const char* vs = "#version 150\nin vec4 pos;\nout float id;\nvoid main(){ gl_Position = vec4(0.0); id = pos.x; }\n";
  const char* id_name[] = {"id"};
  const GLuint v = build_stages(vs, nullptr, nullptr, nullptr, fs, id_name, 1);
  CHECK(v != 0);
  attrib(v);
  glUseProgram(v);
  reset_floats(tfb[0], 8);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glEnable(GL_RASTERIZER_DISCARD);
  glBeginQuery(GL_PRIMITIVES_GENERATED, queries[0]);
  glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, queries[1]);
  glBeginTransformFeedback(GL_TRIANGLES);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glEndTransformFeedback();
  glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
  glEndQuery(GL_PRIMITIVES_GENERATED);
  CHECK(glGetError() == GL_NO_ERROR);
  read_floats(tfb[0], got, 7);
  CHECK(got[0] == 0 && got[1] == 1 && got[2] == 2 && got[3] == 2 && got[4] == 1 && got[5] == 3 && got[6] == -1);
  GLuint count = 0;
  glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &count);
  CHECK(count == 2);
  glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &count);
  CHECK(count == 2);
  // a mode other than glBeginTransformFeedback's
  glBeginTransformFeedback(GL_POINTS);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glEndTransformFeedback();
  // overflow: room for one triangle; the second is generated but neither written nor counted as written
  reset_floats(tfb[0], 4);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBeginQuery(GL_PRIMITIVES_GENERATED, queries[0]);
  glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, queries[1]);
  glBeginTransformFeedback(GL_TRIANGLES);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glEndTransformFeedback();
  glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
  glEndQuery(GL_PRIMITIVES_GENERATED);
  read_floats(tfb[0], got, 4);
  CHECK(got[0] == 0 && got[1] == 1 && got[2] == 2 && got[3] == -1);
  glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &count);
  CHECK(count == 2);
  glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &count);
  CHECK(count == 1);
  // paused: nothing captured until resumed
  reset_floats(tfb[0], 8);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBeginTransformFeedback(GL_POINTS);
  glDrawArrays(GL_POINTS, 0, 1);
  glPauseTransformFeedback();
  GLint flag = 0;
  glGetIntegerv(GL_TRANSFORM_FEEDBACK_PAUSED, &flag);
  CHECK(flag == 1);
  glDrawArrays(GL_POINTS, 1, 1);
  glResumeTransformFeedback();
  glDrawArrays(GL_POINTS, 2, 2);
  glEndTransformFeedback();
  read_floats(tfb[0], got, 4);
  CHECK(got[0] == 0 && got[1] == 2 && got[2] == 3 && got[3] == -1);
  glResumeTransformFeedback();      // (not active)
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glUseProgram(0);
  glDeleteProgram(v);

  // The geometry stage: each point becomes a strip of 4 (ids 10p + 0..3); the captured triangles are the strip's, wound as drawn.
  const char* gs = "#version 150\nlayout(points) in;\nlayout(triangle_strip, max_vertices = 4) out;\nin float vid[];\nout float id;\nout vec2 pair;\n"
                   "void main(){ for (int i = 0; i < 4; ++i) { gl_Position = vec4(0.0); id = vid[0] * 10.0 + float(i); pair = vec2(float(i), -float(i)); EmitVertex(); } }\n";
  const char* g_names[] = {"id"};
  const GLuint g = build_stages("#version 150\nin vec4 pos;\nout float vid;\nvoid main(){ gl_Position = vec4(0.0); vid = pos.x; }\n", nullptr, nullptr, gs, fs, g_names, 1);
  CHECK(g != 0);
  attrib(g);
  glUseProgram(g);
  reset_floats(tfb[0], 16);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBeginQuery(GL_PRIMITIVES_GENERATED, queries[0]);
  glBeginTransformFeedback(GL_TRIANGLES);
  glDrawArrays(GL_POINTS, 1, 2);
  glEndTransformFeedback();
  glEndQuery(GL_PRIMITIVES_GENERATED);
  CHECK(glGetError() == GL_NO_ERROR);
  read_floats(tfb[0], got, 13);
  CHECK(got[0] == 10 && got[1] == 11 && got[2] == 12 && got[3] == 12 && got[4] == 11 && got[5] == 13);
  CHECK(got[6] == 20 && got[11] == 23 && got[12] == -1);
  glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &count);
  CHECK(count == 4);
  glBeginTransformFeedback(GL_POINTS);      // (the geometry stage puts out triangles)
  glDrawArrays(GL_POINTS, 0, 1);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glEndTransformFeedback();
  glUseProgram(0);
  glDeleteProgram(g);

  // Interleaved specials from the geometry stage: buffer 0 takes id and a skipped component, gl_NextBuffer moves on, buffer 1 takes pair.
  const char* specials[] = {"id", "gl_SkipComponents1", "gl_NextBuffer", "pair"};
  const GLuint s = build_stages("#version 150\nin vec4 pos;\nout float vid;\nvoid main(){ gl_Position = vec4(0.0); vid = pos.x; }\n", nullptr, nullptr,
                                "#version 150\nlayout(points) in;\nlayout(points, max_vertices = 2) out;\nin float vid[];\nout float id;\nout vec2 pair;\n"
                                "void main(){ for (int i = 0; i < 2; ++i) { id = vid[0] + float(i); pair = vec2(id, -id); EmitVertex(); } }\n",
                                fs, specials, 4);
  CHECK(s != 0);
  GLsizei len = 0, size = 0;
  GLenum type = 0;
  char name[32] = {};
  glGetTransformFeedbackVarying(s, 3, sizeof(name), &len, &size, &type, name);
  CHECK(type == GL_FLOAT_VEC2 && size == 1 && len == 4 && name[0] == 'p');
  attrib(s);
  glUseProgram(s);
  reset_floats(tfb[0], 8);
  reset_floats(tfb[1], 8);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, tfb[1]);
  glBeginTransformFeedback(GL_POINTS);
  glDrawArrays(GL_POINTS, 2, 1);
  glEndTransformFeedback();
  CHECK(glGetError() == GL_NO_ERROR);
  read_floats(tfb[0], got, 5);
  CHECK(got[0] == 2 && got[1] == -1 && got[2] == 3 && got[3] == -1 && got[4] == -1);      // id, a skipped component, id, skipped
  read_floats(tfb[1], got, 5);
  CHECK(got[0] == 2 && got[1] == -2 && got[2] == 3 && got[3] == -3 && got[4] == -1);
  glUseProgram(0);
  glDeleteProgram(s);
  // a name that is not an output fails the link; an array element past the end too
  const char* bad[] = {"nothing"};
  CHECK(build_stages(vs, nullptr, nullptr, nullptr, fs, bad, 1) == 0);
  const char* past[] = {"gl_ClipDistance[9]"};
  CHECK(build_stages(vs, nullptr, nullptr, nullptr, fs, past, 1) == 0);

  // The evaluation stage: one triangle (levels 1), its points' gl_TessCoord.x; then glDrawTransformFeedback draws what an object captured.
  const char* tes = "#version 150\n#extension GL_ARB_tessellation_shader : require\nlayout(triangles) in;\nout float u;\nvoid main(){ gl_Position = vec4(0.0); u = gl_TessCoord.x; }\n";
  const char* u_name[] = {"u"};
  const GLuint e = build_stages("#version 150\nin vec4 pos;\nvoid main(){ gl_Position = pos; }\n", nullptr, tes, nullptr, fs, u_name, 1);
  CHECK(e != 0);
  attrib(e);
  glUseProgram(e);
  const float ones[4] = {1, 1, 1, 1};
  glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, ones);
  glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, ones);
  glPatchParameteri(GL_PATCH_VERTICES, 3);
  GLuint object = 0;
  glGenTransformFeedbacks(1, &object);
  glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, object);
  GLint bound = 0;
  glGetIntegerv(GL_TRANSFORM_FEEDBACK_BINDING, &bound);
  CHECK(bound == static_cast<GLint>(object) && glIsTransformFeedback(object));
  reset_floats(tfb[0], 8);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBeginTransformFeedback(GL_TRIANGLES);
  glDrawArrays(GL_PATCHES, 0, 3);
  glEndTransformFeedback();
  CHECK(glGetError() == GL_NO_ERROR);
  read_floats(tfb[0], got, 4);
  float sum = 0;
  for (int i = 0; i < 3; ++i) sum += got[i];
  CHECK(sum == 1 && got[3] == -1);      // (the corners: u = 1 at one, 0 at the others)
  glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
  glUseProgram(0);
  glDeleteProgram(e);
  // the vertex stage again, drawing the object's 3 captured vertices as points: three primitives generated
  const GLuint d = build_stages(vs, nullptr, nullptr, nullptr, fs);
  CHECK(d != 0);
  attrib(d);
  glUseProgram(d);
  glBeginQuery(GL_PRIMITIVES_GENERATED, queries[0]);
  glDrawTransformFeedback(GL_POINTS, object);
  glEndQuery(GL_PRIMITIVES_GENERATED);
  glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &count);
  CHECK(count == 3);
  CHECK(glGetError() == GL_NO_ERROR);
  glUseProgram(0);
  glDeleteProgram(d);
  glDeleteTransformFeedbacks(1, &object);
  CHECK(!glIsTransformFeedback(object));

  // The shader's own layout (GLSL 4.40): offsets with gaps, a buffer's stride, a block's members one after another; glTransformFeedbackVaryings not called.
  const GLuint x = build_stages("#version 440\nin vec4 pos;\nlayout(xfb_offset = 4) out float a;\nlayout(xfb_offset = 12) out float b;\n"
                                "layout(xfb_buffer = 1, xfb_stride = 12) out;\nlayout(xfb_buffer = 1, xfb_offset = 0) out Blk { float p; float q; } blk;\n"
                                "void main(){ gl_Position = vec4(0.0); a = pos.x; b = pos.x + 100.0; blk.p = -pos.x; blk.q = pos.x * 2.0; }\n",
                                nullptr, nullptr, nullptr, fs);
  CHECK(x != 0);
  attrib(x);
  glUseProgram(x);
  reset_floats(tfb[0], 16);
  reset_floats(tfb[1], 16);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, tfb[1]);
  glBeginTransformFeedback(GL_POINTS);
  glDrawArrays(GL_POINTS, 2, 2);
  glEndTransformFeedback();
  CHECK(glGetError() == GL_NO_ERROR);
  read_floats(tfb[0], got, 9);
  CHECK(got[0] == -1 && got[1] == 2 && got[2] == -1 && got[3] == 102 && got[5] == 3 && got[7] == 103 && got[8] == -1);
  read_floats(tfb[1], got, 7);
  CHECK(got[0] == -2 && got[1] == 4 && got[2] == -1 && got[3] == -3 && got[4] == 6 && got[5] == -1 && got[6] == -1);
  glUseProgram(0);
  glDeleteProgram(x);
  // overlapping offsets, and a stride too small, fail the link
  CHECK(build_stages("#version 440\nlayout(xfb_offset = 0) out vec2 a;\nlayout(xfb_offset = 4) out float b;\nvoid main(){ gl_Position = vec4(0.0); a = vec2(0.0); b = 0.0; }\n",
                     nullptr, nullptr, nullptr, fs) == 0);
  CHECK(build_stages("#version 440\nlayout(xfb_stride = 4) out;\nlayout(xfb_offset = 0) out vec2 a;\nvoid main(){ gl_Position = vec4(0.0); a = vec2(0.0); }\n",
                     nullptr, nullptr, nullptr, fs) == 0);

  // Vertex streams: stream 0 to buffer 0, stream 1 (twice per point) to buffer 1; the indexed queries count each stream, and glDrawTransformFeedbackStream draws one.
  const char* stream_names[] = {"s0", "gl_NextBuffer", "s1"};
  const GLuint m = build_stages("#version 400\nin vec4 pos;\nout float vid;\nvoid main(){ gl_Position = vec4(0.0); vid = pos.x; }\n", nullptr, nullptr,
                                "#version 400\nlayout(points) in;\nlayout(points, max_vertices = 2) out;\nin float vid[];\n"
                                "layout(stream = 0) out float s0;\nlayout(stream = 1) out float s1;\n"
                                "void main(){ s0 = 1.0 + vid[0]; EmitStreamVertex(0); s1 = 10.0 + vid[0]; EmitStreamVertex(1); s1 = 20.0 + vid[0]; EmitStreamVertex(1); }\n",
                                fs, stream_names, 3);
  CHECK(m != 0);
  attrib(m);
  glUseProgram(m);
  reset_floats(tfb[0], 8);
  reset_floats(tfb[1], 8);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb[0]);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, tfb[1]);
  glBeginQueryIndexed(GL_PRIMITIVES_GENERATED, 1, queries[0]);
  glBeginQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0, queries[1]);
  glBeginTransformFeedback(GL_POINTS);
  glDrawArrays(GL_POINTS, 1, 2);
  glEndTransformFeedback();
  glEndQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0);
  glEndQueryIndexed(GL_PRIMITIVES_GENERATED, 1);
  CHECK(glGetError() == GL_NO_ERROR);
  read_floats(tfb[0], got, 3);
  CHECK(got[0] == 2 && got[1] == 3 && got[2] == -1);
  read_floats(tfb[1], got, 5);
  CHECK(got[0] == 11 && got[1] == 21 && got[2] == 12 && got[3] == 22 && got[4] == -1);
  glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &count);
  CHECK(count == 4);
  glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &count);
  CHECK(count == 2);
  glUseProgram(0);
  glDeleteProgram(m);
  const GLuint d1 = build_stages(vs, nullptr, nullptr, nullptr, fs);
  attrib(d1);
  glUseProgram(d1);
  glBeginQuery(GL_PRIMITIVES_GENERATED, queries[0]);
  glDrawTransformFeedbackStream(GL_POINTS, 0, 1);
  glEndQuery(GL_PRIMITIVES_GENERATED);
  glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &count);
  CHECK(count == 4);
  glUseProgram(0);
  glDeleteProgram(d1);
  // several streams need points out; an output's stream outside a geometry shader is an error
  CHECK(build_stages("#version 400\nvoid main(){ gl_Position = vec4(0.0); }\n", nullptr, nullptr,
                     "#version 400\nlayout(points) in;\nlayout(line_strip, max_vertices = 2) out;\nlayout(stream = 1) out float s1;\nvoid main(){ s1 = 1.0; EmitStreamVertex(1); }\n",
                     fs) == 0);
  CHECK(glGetError() == GL_NO_ERROR);
  glDisable(GL_RASTERIZER_DISCARD);
  glDeleteQueries(2, queries);
  glDeleteBuffers(2, tfb);
  glDeleteBuffers(1, &vbo);
  glDeleteVertexArrays(1, &vao);
  CHECK(glGetError() == GL_NO_ERROR);
}

// The compatibility varyings through the geometry and tessellation stages (gl_in[].gl_FrontColor in, gl_FrontColor and gl_TexCoord[] out), the fixed-function
// fragment stage standing in after them, and vertex colour clamping (GL_CLAMP_VERTEX_COLOR).
static void test_compat_stage_varyings() {
  Fixture f;
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glClearColor(0, 0, 0, 1);
  // vertex colour in, the geometry stage passes it on and adds a texture coordinate the fragment shader reads
  const char* vs = "#version 150 compatibility\nvoid main(){ gl_Position = gl_Vertex; gl_FrontColor = vec4(0.0, 1.0, 0.0, 1.0); }\n";
  const char* gs = "#version 150 compatibility\nlayout(triangles) in;\nlayout(triangle_strip, max_vertices = 3) out;\n"
                   "void main(){ for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; gl_FrontColor = gl_in[i].gl_FrontColor; gl_TexCoord[2] = vec4(0.5); EmitVertex(); } }\n";
  const char* fs = "#version 110\nvoid main(){ gl_FragColor = vec4(gl_TexCoord[2].x, gl_Color.g, 0.0, 1.0); }\n";
  const GLuint p = build_stages(vs, nullptr, nullptr, gs, fs);
  CHECK(p != 0);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(p);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(32, 32), 128, 255, 0));
  glUseProgram(0);
  glDeleteProgram(p);
  // no fragment shader: the fixed-function one shows the evaluation stage's gl_FrontColor
  const char* tes = "#version 150 compatibility\n#extension GL_ARB_tessellation_shader : require\nlayout(triangles) in;\n"
                    "void main(){ gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position;\n"
                    " gl_FrontColor = gl_in[0].gl_FrontColor * 0.0 + vec4(0.0, 0.0, 1.0, 1.0); }\n";
  const GLuint t = build_stages(vs, nullptr, tes, nullptr, nullptr);
  CHECK(t != 0);
  const float ones[4] = {1, 1, 1, 1};
  glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, ones);
  glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, ones);
  glPatchParameteri(GL_PATCH_VERTICES, 3);
  GLuint vao = 0, vbo = 0;
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  const float tri[12] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
  glEnableClientState(GL_VERTEX_ARRAY);
  glVertexPointer(4, GL_FLOAT, 0, nullptr);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(t);
  glDrawArrays(GL_PATCHES, 0, 3);
  CHECK(glGetError() == GL_NO_ERROR);
  CHECK(near(pixel(10, 10), 0, 0, 255) && near(pixel(60, 60), 0, 0, 0));
  glUseProgram(0);
  glDeleteProgram(t);
  glDisableClientState(GL_VERTEX_ARRAY);
  glDeleteBuffers(1, &vbo);
  glDeleteVertexArrays(1, &vao);
  // clamping: a colour of 2 is 1 when it reaches the fragment stage, unless turned off
  const GLuint c = build("#version 110\nvoid main(){ gl_Position = gl_Vertex; gl_FrontColor = vec4(2.0, -1.0, 0.5, 1.0); }\n",
                         "#version 110\nvoid main(){ gl_FragColor = gl_Color * 0.5 + vec4(0.0, 0.5, 0.0, 0.5); }\n");
  CHECK(c != 0);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(c);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(32, 32), 128, 128, 64, 2));
  glClampColor(GL_CLAMP_VERTEX_COLOR, GL_FALSE);
  GLint clamping = 1;
  glGetIntegerv(GL_CLAMP_VERTEX_COLOR, &clamping);
  CHECK(clamping == GL_FALSE);
  glClear(GL_COLOR_BUFFER_BIT);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(32, 32), 255, 0, 64, 2));
  glClampColor(GL_CLAMP_VERTEX_COLOR, GL_TRUE);
  glUseProgram(0);
  glDeleteProgram(c);
  // two-sided colour: a back-facing rectangle shows gl_BackColor only with GL_VERTEX_PROGRAM_TWO_SIDE; through the vertex stage, then a geometry stage
  const char* two_fs = "#version 110\nvoid main(){ gl_FragColor = gl_Color + gl_SecondaryColor; }\n";
  const GLuint two_vs = build("#version 110\nvoid main(){ gl_Position = gl_Vertex; gl_FrontColor = vec4(1.0, 0.0, 0.0, 1.0); gl_BackColor = vec4(0.0, 0.0, 1.0, 1.0);\n"
                              " gl_FrontSecondaryColor = vec4(0.0); gl_BackSecondaryColor = vec4(0.0, 0.5, 0.0, 0.0); }\n", two_fs);
  const GLuint two_gs = build_stages("#version 150 compatibility\nvoid main(){ gl_Position = gl_Vertex; }\n", nullptr, nullptr,
                                     "#version 150 compatibility\nlayout(triangles) in;\nlayout(triangle_strip, max_vertices = 3) out;\n"
                                     "void main(){ for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; gl_FrontColor = vec4(1.0, 0.0, 0.0, 1.0);\n"
                                     " gl_BackColor = vec4(0.0, 0.0, 1.0, 1.0); gl_FrontSecondaryColor = vec4(0.0); gl_BackSecondaryColor = vec4(0.0, 0.5, 0.0, 0.0); EmitVertex(); } }\n",
                                     two_fs);
  CHECK(two_vs != 0 && two_gs != 0);
  const GLuint twos[2] = {two_vs, two_gs};
  for (const GLuint two : twos) {
    glUseProgram(two);
    glClear(GL_COLOR_BUFFER_BIT);
    glRectf(1, -1, -1, 1);      // (clockwise: the back faces the viewer)
    CHECK(near(pixel(32, 32), 255, 0, 0));
    glEnable(GL_VERTEX_PROGRAM_TWO_SIDE);
    glClear(GL_COLOR_BUFFER_BIT);
    glRectf(1, -1, -1, 1);
    CHECK(near(pixel(32, 32), 0, 128, 255, 2));
    glClear(GL_COLOR_BUFFER_BIT);
    glRectf(-1, -1, 1, 1);      // (counter-clockwise: the front)
    CHECK(near(pixel(32, 32), 255, 0, 0));
    glDisable(GL_VERTEX_PROGRAM_TWO_SIDE);
  }
  glUseProgram(0);
  glDeleteProgram(two_vs);
  glDeleteProgram(two_gs);
  CHECK(glGetError() == GL_NO_ERROR);
}

// Clip distances: gl_ClipDistance (enabled by GL_CLIP_DISTANCEi), a compatibility shader's gl_ClipVertex against the user planes, and gl_Position when it writes neither.
static void test_clip_distances() {
  Fixture f;
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  const char* fs = "#version 130\nvoid main(){ gl_FragColor = vec4(1.0); }\n";
  // the left half (x < 0) clipped by distance 0; distance 1 written but its plane not enabled
  const GLuint d = build("#version 130\nvoid main(){ gl_Position = gl_Vertex; gl_ClipDistance[0] = gl_Vertex.x; gl_ClipDistance[1] = -1.0; }\n", fs);
  CHECK(d != 0);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(d);
  glEnable(GL_CLIP_DISTANCE0);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(10, 32), 0, 0, 0) && near(pixel(54, 32), 255, 255, 255));
  glDisable(GL_CLIP_DISTANCE0);      // nothing clipped
  glClear(GL_COLOR_BUFFER_BIT);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(10, 32), 255, 255, 255));
  glUseProgram(0);
  glDeleteProgram(d);
  // gl_ClipVertex against the plane y >= 0 (eye space; the modelview is the identity)
  const double plane[4] = {0, 1, 0, 0};
  glClipPlane(GL_CLIP_PLANE0, plane);
  glEnable(GL_CLIP_PLANE0);
  const GLuint v = build("#version 120\nvoid main(){ gl_Position = gl_Vertex; gl_ClipVertex = gl_Vertex; }\n", "#version 120\nvoid main(){ gl_FragColor = vec4(1.0); }\n");
  CHECK(v != 0);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(v);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(32, 10), 0, 0, 0) && near(pixel(32, 54), 255, 255, 255));
  glUseProgram(0);
  glDeleteProgram(v);
  // neither written: gl_Position is compared with the plane
  const GLuint n = build("#version 120\nvoid main(){ gl_Position = gl_Vertex; }\n", "#version 120\nvoid main(){ gl_FragColor = vec4(1.0); }\n");
  CHECK(n != 0);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(n);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(32, 10), 0, 0, 0) && near(pixel(32, 54), 255, 255, 255));
  glUseProgram(0);
  glDeleteProgram(n);
  // a fragment shader alone: the fixed-function stand-in clips in eye space
  const GLuint s = glCreateProgram();
  const GLuint sf = glCreateShader(GL_FRAGMENT_SHADER);
  const char* src = "#version 120\nvoid main(){ gl_FragColor = vec4(1.0); }\n";
  glShaderSource(sf, 1, &src, nullptr);
  glCompileShader(sf);
  glAttachShader(s, sf);
  glLinkProgram(s);
  GLint ok = 0;
  glGetProgramiv(s, GL_LINK_STATUS, &ok);
  CHECK(ok);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(s);
  glRectf(-1, -1, 1, 1);
  CHECK(near(pixel(32, 10), 0, 0, 0) && near(pixel(32, 54), 255, 255, 255));
  glUseProgram(0);
  glDeleteProgram(s);
  glDeleteShader(sf);
  glDisable(GL_CLIP_PLANE0);
  CHECK(glGetError() == GL_NO_ERROR);
}

// gl_PrimitiveID without a geometry stage (quads count as one primitive, every instance starts again at 0), and .length() of a redeclared built-in array.
static void test_primitive_id_and_lengths() {
  Fixture f;
  GLuint vao = 0, vbo = 0;
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  // a quad strip of two quads, left (x < 0) and right
  const float strip[24] = {-1, -1, 0, 1, -1, 1, 0, 1, 0, -1, 0, 1, 0, 1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(strip), strip, GL_STATIC_DRAW);
  const GLuint p = build_stages("#version 150\nin vec4 pos;\nuniform float shift;\nvoid main(){ gl_Position = pos + vec4(shift * float(gl_InstanceID), 0.0, 0.0, 0.0); }\n", nullptr,
                                nullptr, nullptr,
                                "#version 150\nout vec4 c;\nvoid main(){ c = gl_PrimitiveID == 0 ? vec4(1.0, 0.0, 0.0, 1.0) : (gl_PrimitiveID == 1 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0)); }\n");
  CHECK(p != 0);
  const GLint at = glGetAttribLocation(p, "pos");
  glEnableVertexAttribArray(static_cast<GLuint>(at));
  glVertexAttribPointer(static_cast<GLuint>(at), 4, GL_FLOAT, GL_FALSE, 0, nullptr);
  glUseProgram(p);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glDrawArrays(GL_QUAD_STRIP, 0, 6);
  CHECK(near(pixel(10, 32), 255, 0, 0) && near(pixel(54, 32), 0, 255, 0));
  // the same as a triangle strip: four primitives, the left half's two are 0 and 1
  glClear(GL_COLOR_BUFFER_BIT);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 6);
  CHECK(near(pixel(3, 32), 255, 0, 0) && near(pixel(29, 32), 0, 255, 0) && near(pixel(54, 32), 0, 0, 255));
  // a polygon is one primitive
  const float poly[16] = {-1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(poly), poly, GL_STATIC_DRAW);
  glClear(GL_COLOR_BUFFER_BIT);
  glDrawArrays(GL_POLYGON, 0, 4);
  CHECK(near(pixel(10, 10), 255, 0, 0) && near(pixel(54, 54), 255, 0, 0));
  // instances: the left quad drawn twice, the second one shifted right, both primitive 0
  const float quad[16] = {-1, -1, 0, 1, 0, -1, 0, 1, 0, 1, 0, 1, -1, 1, 0, 1};
  glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
  glUniform1f(glGetUniformLocation(p, "shift"), 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glDrawArraysInstanced(GL_QUADS, 0, 4, 2);
  CHECK(near(pixel(10, 32), 255, 0, 0) && near(pixel(54, 32), 255, 0, 0));
  glUseProgram(0);
  glDeleteProgram(p);
  CHECK(glGetError() == GL_NO_ERROR);

  // gl_ClipDistance redeclared with 2 elements: .length() in the vertex stage and of gl_in[0]'s in the geometry stage, captured by transform feedback
  GLuint tfb = 0;
  glGenBuffers(1, &tfb);
  const char* names[] = {"n"};
  const GLuint g = build_stages("#version 150\nout gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; };\nout float vlen;\n"
                                "void main(){ gl_Position = vec4(0.0); gl_ClipDistance[0] = 0.0; gl_ClipDistance[1] = 0.0; vlen = float(gl_ClipDistance.length()); }\n",
                                nullptr, nullptr,
                                "#version 150\nlayout(points) in;\nlayout(points, max_vertices = 1) out;\nin gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; } gl_in[];\n"
                                "in float vlen[];\nout float n;\nvoid main(){ n = vlen[0] * 100.0 + float(gl_in[0].gl_ClipDistance.length() * 10 + gl_in.length()); EmitVertex(); }\n",
                                "#version 150\nout vec4 c;\nvoid main(){ c = vec4(1.0); }\n", names, 1);
  CHECK(g != 0);
  glUseProgram(g);
  reset_floats(tfb, 2);
  glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb);
  glEnable(GL_RASTERIZER_DISCARD);
  glBeginTransformFeedback(GL_POINTS);
  glDrawArrays(GL_POINTS, 0, 1);
  glEndTransformFeedback();
  glDisable(GL_RASTERIZER_DISCARD);
  float got[2] = {};
  read_floats(tfb, got, 2);
  CHECK(got[0] == 221 && got[1] == -1);
  // larger than the built-in fails
  CHECK(build_stages("#version 150\nout gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[9]; };\nvoid main(){ gl_Position = vec4(0.0); }\n", nullptr, nullptr, nullptr,
                     "#version 150\nout vec4 c;\nvoid main(){ c = vec4(1.0); }\n") == 0);
  glUseProgram(0);
  glDeleteProgram(g);
  CHECK(glGetError() == GL_NO_ERROR);
}

// gl_PrimitiveID without a geometry stage on a device: a quad drawn as two triangles counts once (the TGSI fragment shader divides PRIM_ID), a polygon
// once, and a program drawn with different divisors is translated again.
static void test_primitive_id_on_the_device() {
  for (int device = 1; device >= 0; --device) {
    webgl::TgsiAccel accel;
    webgl::set_accelerator(device ? &accel : nullptr);
    {
      Fixture f;
      GLuint vao = 0, vbo = 0;
      glGenVertexArrays(1, &vao);
      glBindVertexArray(vao);
      glGenBuffers(1, &vbo);
      glBindBuffer(GL_ARRAY_BUFFER, vbo);
      const float strip[24] = {-1, -1, 0, 1, -1, 1, 0, 1, 0, -1, 0, 1, 0, 1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1};
      glBufferData(GL_ARRAY_BUFFER, sizeof(strip), strip, GL_STATIC_DRAW);
      const GLuint p = build_stages("#version 150\nin vec4 pos;\nvoid main(){ gl_Position = pos; }\n", nullptr, nullptr, nullptr,
                                    "#version 150\nout vec4 c;\nvoid main(){ c = gl_PrimitiveID == 0 ? vec4(1.0, 0.0, 0.0, 1.0) : (gl_PrimitiveID == 1 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0)); }\n");
      CHECK(p != 0);
      const GLint at = glGetAttribLocation(p, "pos");
      glEnableVertexAttribArray(static_cast<GLuint>(at));
      glVertexAttribPointer(static_cast<GLuint>(at), 4, GL_FLOAT, GL_FALSE, 0, nullptr);
      glUseProgram(p);
      glClearColor(0, 0, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      glDrawArrays(GL_QUAD_STRIP, 0, 6);
      if (device) {
        glFinish();
        CHECK(f.api.hardware_stats().gpu_draws >= 1 && f.api.hardware_stats().last_refusal == nullptr);
      }
      CHECK(near(pixel(10, 32), 255, 0, 0) && near(pixel(54, 32), 0, 255, 0));      // (two quads: primitive ids 0 and 1)
      // a polygon is one primitive, the same program translated again for divisor 0
      const float poly[16] = {-1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1};
      glBufferData(GL_ARRAY_BUFFER, sizeof(poly), poly, GL_STATIC_DRAW);
      glClear(GL_COLOR_BUFFER_BIT);
      glDrawArrays(GL_POLYGON, 0, 4);
      CHECK(near(pixel(10, 10), 255, 0, 0) && near(pixel(54, 54), 255, 0, 0));
      // GL_QUADS: two quads, ids 0 and 1 again
      const float quads[32] = {-1, -1, 0, 1, -0.1f, -1, 0, 1, -0.1f, 1, 0, 1, -1, 1, 0, 1, 0.1f, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1, 0.1f, 1, 0, 1};
      glBufferData(GL_ARRAY_BUFFER, sizeof(quads), quads, GL_STATIC_DRAW);
      glClear(GL_COLOR_BUFFER_BIT);
      glDrawArrays(GL_QUADS, 0, 8);
      CHECK(near(pixel(10, 32), 255, 0, 0) && near(pixel(54, 32), 0, 255, 0));
      if (device) {
        glFinish();
        CHECK(f.api.hardware_stats().gpu_draws >= 3 && f.api.hardware_stats().last_refusal == nullptr);
      }
      glUseProgram(0);
      glDeleteProgram(p);
      glDeleteBuffers(1, &vbo);
      glDeleteVertexArrays(1, &vao);
      CHECK(glGetError() == GL_NO_ERROR);
    }
    webgl::set_accelerator(nullptr);
  }
}

// GL_ARB_program_interface_query: uniforms (with block members), blocks, inputs, outputs, transform feedback varyings and buffers.
static void test_program_resources() {
  Fixture f;
  const char* captured[] = {"id", "gl_SkipComponents1", "gl_NextBuffer", "pair"};
  const GLuint p = build_stages("#version 150\nin vec4 pos;\nuniform float scale;\nuniform Blk { vec4 u0; float u1[3]; };\nout float id;\nout vec2 pair;\n"
                                "void main(){ gl_Position = pos * scale; id = u0.x + u1[2]; pair = vec2(id); }\n",
                                nullptr, nullptr, nullptr,
                                "#version 330\nlayout(location = 1) out vec4 second;\nlayout(location = 0) out vec4 frag;\nvoid main(){ frag = vec4(1.0); second = vec4(0.5); }\n",
                                captured, 4);
  CHECK(p != 0);
  GLint n = 0;
  glGetProgramInterfaceiv(p, GL_TRANSFORM_FEEDBACK_VARYING, GL_ACTIVE_RESOURCES, &n);
  CHECK(n == 4);
  glGetProgramInterfaceiv(p, GL_TRANSFORM_FEEDBACK_VARYING, GL_MAX_NAME_LENGTH, &n);
  CHECK(n == 19);
  glGetProgramInterfaceiv(p, GL_TRANSFORM_FEEDBACK_BUFFER, GL_ACTIVE_RESOURCES, &n);
  CHECK(n == 2);
  glGetProgramInterfaceiv(p, GL_TRANSFORM_FEEDBACK_BUFFER, GL_MAX_NUM_ACTIVE_VARIABLES, &n);
  CHECK(n == 1);
  glGetProgramInterfaceiv(p, GL_TRANSFORM_FEEDBACK_BUFFER, GL_MAX_NAME_LENGTH, &n);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glGetProgramInterfaceiv(p, GL_SHADER_STORAGE_BLOCK, GL_ACTIVE_RESOURCES, &n);
  CHECK(n == 0 && glGetError() == GL_NO_ERROR);
  char name[32] = {};
  GLsizei len = 0;
  glGetProgramResourceName(p, GL_TRANSFORM_FEEDBACK_VARYING, 3, sizeof(name), &len, name);
  CHECK(len == 4 && strcmp(name, "pair") == 0);
  CHECK(glGetProgramResourceIndex(p, GL_TRANSFORM_FEEDBACK_VARYING, "pair") == 3);
  CHECK(glGetProgramResourceIndex(p, GL_TRANSFORM_FEEDBACK_VARYING, "nothing") == GL_INVALID_INDEX);
  glGetProgramResourceIndex(p, GL_TRANSFORM_FEEDBACK_BUFFER, "pair");
  CHECK(glGetError() == GL_INVALID_ENUM);
  const GLenum tf_props[4] = {GL_TYPE, GL_ARRAY_SIZE, GL_OFFSET, GL_TRANSFORM_FEEDBACK_BUFFER_INDEX};
  GLint v[8] = {};
  glGetProgramResourceiv(p, GL_TRANSFORM_FEEDBACK_VARYING, 3, 4, tf_props, 8, &len, v);
  CHECK(len == 4 && v[0] == GL_FLOAT_VEC2 && v[1] == 1 && v[2] == 0 && v[3] == 1);
  glGetProgramResourceiv(p, GL_TRANSFORM_FEEDBACK_VARYING, 1, 4, tf_props, 8, &len, v);      // gl_SkipComponents1
  CHECK(v[0] == GL_NONE && v[1] == 1 && v[2] == 4 && v[3] == 0);
  const GLenum buf_props[4] = {GL_BUFFER_BINDING, GL_TRANSFORM_FEEDBACK_BUFFER_STRIDE, GL_NUM_ACTIVE_VARIABLES, GL_ACTIVE_VARIABLES};
  glGetProgramResourceiv(p, GL_TRANSFORM_FEEDBACK_BUFFER, 1, 4, buf_props, 8, &len, v);
  CHECK(len == 4 && v[0] == 1 && v[1] == 8 && v[2] == 1 && v[3] == 3);
  glGetProgramResourceiv(p, GL_TRANSFORM_FEEDBACK_BUFFER, 0, 4, buf_props, 2, &len, v);      // (only bufSize values)
  CHECK(len == 2 && v[0] == 0 && v[1] == 8);
  // uniforms: one outside a block, a block member
  const GLuint us = glGetProgramResourceIndex(p, GL_UNIFORM, "scale");
  const GLuint um = glGetProgramResourceIndex(p, GL_UNIFORM, "u1");
  CHECK(us != GL_INVALID_INDEX && um != GL_INVALID_INDEX && glGetProgramResourceIndex(p, GL_UNIFORM, "u1[0]") == um);
  const GLenum u_props[6] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_OFFSET, GL_ARRAY_STRIDE, GL_LOCATION};
  glGetProgramResourceiv(p, GL_UNIFORM, us, 6, u_props, 8, &len, v);
  CHECK(v[0] == GL_FLOAT && v[1] == 1 && v[2] == -1 && v[5] == glGetUniformLocation(p, "scale"));
  CHECK(glGetProgramResourceLocation(p, GL_UNIFORM, "scale") == glGetUniformLocation(p, "scale"));
  glGetProgramResourceiv(p, GL_UNIFORM, um, 6, u_props, 8, &len, v);
  CHECK(v[0] == GL_FLOAT && v[1] == 3 && v[2] == 0 && v[3] == 16 && v[4] == 16 && v[5] == -1);
  glGetProgramResourceName(p, GL_UNIFORM, um, sizeof(name), &len, name);
  CHECK(strcmp(name, "u1[0]") == 0);
  const GLenum b_props[5] = {GL_NUM_ACTIVE_VARIABLES, GL_BUFFER_DATA_SIZE, GL_REFERENCED_BY_VERTEX_SHADER, GL_REFERENCED_BY_FRAGMENT_SHADER, GL_NAME_LENGTH};
  glGetProgramResourceiv(p, GL_UNIFORM_BLOCK, 0, 5, b_props, 8, &len, v);
  CHECK(v[0] == 2 && v[1] == 64 && v[2] == 1 && v[3] == 0 && v[4] == 4);
  const GLenum bad_prop = GL_BUFFER_BINDING;
  glGetProgramResourceiv(p, GL_UNIFORM, us, 1, &bad_prop, 8, &len, v);
  CHECK(glGetError() == GL_INVALID_OPERATION);
  // inputs and outputs
  const GLenum io_props[3] = {GL_TYPE, GL_LOCATION, GL_REFERENCED_BY_VERTEX_SHADER};
  const GLuint pi = glGetProgramResourceIndex(p, GL_PROGRAM_INPUT, "pos");
  glGetProgramResourceiv(p, GL_PROGRAM_INPUT, pi, 3, io_props, 8, &len, v);
  CHECK(v[0] == 0x8B52 && v[1] == glGetAttribLocation(p, "pos") && v[2] == 1);
  CHECK(glGetProgramResourceLocation(p, GL_PROGRAM_OUTPUT, "second") == 1 && glGetFragDataLocation(p, "second") == 1 && glGetFragDataLocation(p, "frag") == 0);
  CHECK(glGetProgramResourceLocationIndex(p, GL_PROGRAM_OUTPUT, "frag") == 0 && glGetProgramResourceLocation(p, GL_PROGRAM_OUTPUT, "none") == -1);
  glGetProgramResourceLocation(p, GL_TRANSFORM_FEEDBACK_VARYING, "id");
  CHECK(glGetError() == GL_INVALID_ENUM);
  glDeleteProgram(p);

  // the shader's own xfb layout: the outputs it captures, at their offsets
  const GLuint x = build_stages("#version 440\nlayout(xfb_offset = 4) out float a;\nlayout(xfb_buffer = 1, xfb_stride = 12) out;\n"
                                "layout(xfb_buffer = 1, xfb_offset = 0) out Blk { float p; float q; } blk;\nvoid main(){ gl_Position = vec4(0.0); a = 1.0; blk.p = 2.0; blk.q = 3.0; }\n",
                                nullptr, nullptr, nullptr, "#version 150\nout vec4 c;\nvoid main(){ c = vec4(1.0); }\n");
  CHECK(x != 0);
  glGetProgramiv(x, 0x8C83, &n);      // GL_TRANSFORM_FEEDBACK_VARYINGS
  CHECK(n == 3);
  const GLuint q = glGetProgramResourceIndex(x, GL_TRANSFORM_FEEDBACK_VARYING, "Blk.q");
  CHECK(q != GL_INVALID_INDEX);
  glGetProgramResourceiv(x, GL_TRANSFORM_FEEDBACK_VARYING, q, 4, tf_props, 8, &len, v);
  CHECK(v[0] == GL_FLOAT && v[2] == 4 && v[3] == 1);
  glGetProgramResourceiv(x, GL_TRANSFORM_FEEDBACK_BUFFER, 1, 4, buf_props, 8, &len, v);
  CHECK(len == 5 && v[0] == 1 && v[1] == 12 && v[2] == 2);
  glGetProgramResourceiv(x, GL_TRANSFORM_FEEDBACK_BUFFER, 0, 2, buf_props, 8, &len, v);
  CHECK(v[0] == 0 && v[1] == 8);
  glDeleteProgram(x);
  CHECK(glGetError() == GL_NO_ERROR);
}

// Layered rendering: a whole 2D array or cube texture attached (glFramebufferTexture), the geometry stage's gl_Layer picking each primitive's layer; clears reach every layer.
static void test_layered_rendering() {
  Fixture f;
  GLuint vao = 0, tex = 0, cube = 0, fbo = 0, read_fbo = 0, rb = 0;
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 16, 16, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &fbo);
  glGenFramebuffers(1, &read_fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  GLint layered = 0;
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0x8DA7 /* GL_FRAMEBUFFER_ATTACHMENT_LAYERED */, &layered);
  CHECK(layered == 1);
  glViewport(0, 0, 16, 16);
  glClearColor(0, 0, 1, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLuint p = build_stages("#version 150\nvoid main(){ gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n", nullptr, nullptr,
                                "#version 150\nlayout(triangles) in;\nlayout(triangle_strip, max_vertices = 6) out;\nuniform int second;\nflat out vec4 col;\n"
                                "void main(){ for (int k = 0; k < 2; ++k) { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; gl_Layer = k == 0 ? 0 : second;\n"
                                "  col = k == 0 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0); EmitVertex(); } EndPrimitive(); } }\n",
                                "#version 150\nflat in vec4 col;\nout vec4 c;\nvoid main(){ c = col; }\n");
  CHECK(p != 0);
  glUseProgram(p);
  glUniform1i(glGetUniformLocation(p, "second"), 2);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  CHECK(glGetError() == GL_NO_ERROR);
  const auto layer_pixel = [&](GLuint t, GLint layer) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, layer);
    const Pixel px = pixel(8, 8);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    return px;
  };
  CHECK(near(layer_pixel(tex, 0), 255, 0, 0) && near(layer_pixel(tex, 1), 0, 0, 255) && near(layer_pixel(tex, 2), 0, 255, 0));
  // a layer past the last one draws to the last
  glUniform1i(glGetUniformLocation(p, "second"), 7);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  CHECK(near(layer_pixel(tex, 0), 0, 0, 0) && near(layer_pixel(tex, 1), 0, 0, 0) && near(layer_pixel(tex, 2), 0, 0, 0));
  glDrawArrays(GL_TRIANGLES, 0, 3);
  CHECK(near(layer_pixel(tex, 1), 0, 0, 0) && near(layer_pixel(tex, 2), 0, 255, 0));
  // a layered and a non-layered attachment together: incomplete
  glGenRenderbuffers(1, &rb);
  glBindRenderbuffer(GL_RENDERBUFFER, rb);
  glRenderbufferStorage(GL_RENDERBUFFER, 0x81A6 /* GL_DEPTH_COMPONENT24 */, 16, 16);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, 0x8D00 /* GL_DEPTH_ATTACHMENT */, GL_RENDERBUFFER, rb);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == 0x8DA8 /* GL_FRAMEBUFFER_INCOMPLETE_LAYER_TARGETS */);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, 0x8D00 /* GL_DEPTH_ATTACHMENT */, GL_RENDERBUFFER, 0);
  // a cube map: its faces are layers 0..5 (+X, -X, +Y, -Y, +Z, -Z)
  glGenTextures(1, &cube);
  glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
  for (GLenum face = GL_TEXTURE_CUBE_MAP_POSITIVE_X; face <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z; ++face) glTexImage2D(face, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, cube, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  glClearColor(0, 0, 1, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glUniform1i(glGetUniformLocation(p, "second"), 5);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  const auto face_pixel = [&](GLenum face) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, face, cube, 0);
    const Pixel px = pixel(8, 8);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    return px;
  };
  CHECK(near(face_pixel(GL_TEXTURE_CUBE_MAP_POSITIVE_X), 255, 0, 0) && near(face_pixel(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z), 0, 255, 0) &&
        near(face_pixel(0x8517 /* +Y */), 0, 0, 255));
  glUseProgram(0);
  glDeleteProgram(p);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  glDeleteFramebuffers(1, &read_fbo);
  glDeleteRenderbuffers(1, &rb);
  glDeleteTextures(1, &tex);
  glDeleteTextures(1, &cube);
  glViewport(0, 0, W, H);
  CHECK(glGetError() == GL_NO_ERROR);
}

// Buffer textures sampled by texelFetch / textureSize (float, normalised, half, packed and integer formats, out of range, live buffer updates),
// GL_ARB_fragment_layer_viewport (a fragment shader reads gl_Layer and gl_ViewportIndex from the geometry stage, else zero), and
// sampler2DMSArray / isampler2DMS.
static void test_buffer_textures_and_fragment_layer() {
  Fixture f;
  const char* const vs = "#version 330\nlayout(location=0) in vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const auto draw_fullscreen = [&](GLuint p) {
    const GLint loc = glGetAttribLocation(p, "pos");
    const float quad[] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
    glEnableVertexAttribArray(static_cast<GLuint>(loc));
    glVertexAttribPointer(static_cast<GLuint>(loc), 2, GL_FLOAT, GL_FALSE, 0, quad);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisableVertexAttribArray(static_cast<GLuint>(loc));
  };
  GLuint buf = 0, tex = 0;
  glGenBuffers(1, &buf);
  glGenTextures(1, &tex);
  glBindBuffer(GL_TEXTURE_BUFFER, buf);
  glBindTexture(GL_TEXTURE_BUFFER, tex);
  const auto draw_buffer_fs = [&](const char* fs) {
    const GLuint p = build(vs, fs);
    CHECK(p != 0);
    if (!p) return;
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "b"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_BUFFER, tex);
    draw_fullscreen(p);
    glUseProgram(0);
    glDeleteProgram(p);
  };
  const auto clear = [&] { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); };
  // RGBA32F: size, texelFetch of each texel, out of range (positive and negative), and a buffer rewritten after glTexBuffer
  float rgba[16] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 0.5f, 0.25f, 0.0f, 1.0f};
  glBufferData(GL_TEXTURE_BUFFER, sizeof rgba, rgba, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, buf);
  CHECK(glGetError() == GL_NO_ERROR);
  const char* const fs_rgba32f =
      "#version 330\nuniform samplerBuffer b;\nout vec4 c;\n"
      "void main(){ int n = textureSize(b); int i = int(gl_FragCoord.x / 8.0); vec4 t = texelFetch(b, i);\n"
      "  if (n != 4) { c = vec4(1.0, 0.0, 1.0, 1.0); return; }\n"
      "  if (i == 4) t = texelFetch(b, 99);\n"
      "  if (i == 5) t = texelFetch(b, -1);\n"
      "  c = t; }\n";
  clear();
  draw_buffer_fs(fs_rgba32f);
  CHECK(near(pixel(4, 8), 255, 0, 0) && near(pixel(12, 8), 0, 255, 0) && near(pixel(20, 8), 0, 0, 255));
  CHECK(near(pixel(28, 8), 128, 64, 0) && near(pixel(36, 8), 0, 0, 0) && pixel(36, 8).a == 255);
  CHECK(near(pixel(44, 8), 0, 0, 0) && pixel(44, 8).a == 255);
  const float yellow[16] = {1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1};
  glBufferData(GL_TEXTURE_BUFFER, sizeof yellow, yellow, GL_STATIC_DRAW);
  clear();
  draw_buffer_fs(fs_rgba32f);
  CHECK(near(pixel(4, 8), 255, 255, 0) && near(pixel(12, 8), 255, 255, 0));
  // R32F: the missing components are (0, 0, 1)
  const float r32[2] = {0.25f, 0.75f};
  glBufferData(GL_TEXTURE_BUFFER, sizeof r32, r32, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_R32F, buf);
  clear();
  draw_buffer_fs("#version 330\nuniform samplerBuffer b;\nout vec4 c;\nvoid main(){ c = texelFetch(b, gl_FragCoord.x < 32.0 ? 0 : 1); }\n");
  CHECK(near(pixel(8, 8), 64, 0, 0) && pixel(8, 8).a == 255 && near(pixel(40, 8), 191, 0, 0) && pixel(40, 8).a == 255);
  // RGBA8: unsigned normalised bytes
  const uint8_t rgba8[8] = {255, 128, 0, 255, 0, 255, 0, 128};
  glBufferData(GL_TEXTURE_BUFFER, sizeof rgba8, rgba8, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA8, buf);
  clear();
  draw_buffer_fs("#version 330\nuniform samplerBuffer b;\nout vec4 c;\nvoid main(){ c = texelFetch(b, gl_FragCoord.x < 32.0 ? 0 : 1); }\n");
  CHECK(near(pixel(8, 8), 255, 128, 0) && pixel(8, 8).a == 255 && near(pixel(40, 8), 0, 255, 0) && pixel(40, 8).a == 128);
  // RGBA16F: half floats (0.5, 1.0, 0.25, 1.0)
  const uint8_t rgba16f[8] = {0x00, 0x38, 0x00, 0x3C, 0x00, 0x34, 0x00, 0x3C};
  glBufferData(GL_TEXTURE_BUFFER, sizeof rgba16f, rgba16f, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, 0x881A /* GL_RGBA16F */, buf);
  clear();
  draw_buffer_fs("#version 330\nuniform samplerBuffer b;\nout vec4 c;\nvoid main(){ c = texelFetch(b, 0); }\n");
  CHECK(near(pixel(8, 8), 128, 255, 64) && pixel(8, 8).a == 255);
  // R11F_G11F_B10F: packed floats (1.0, 0.5, 0.25)
  const uint32_t r11 = 0x3C0u | (0x380u << 11) | (0x1A0u << 22);
  glBufferData(GL_TEXTURE_BUFFER, sizeof r11, &r11, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, 0x8C3A /* GL_R11F_G11F_B10F */, buf);
  clear();
  draw_buffer_fs("#version 330\nuniform samplerBuffer b;\nout vec4 c;\nvoid main(){ c = texelFetch(b, 0); }\n");
  CHECK(near(pixel(8, 8), 255, 128, 64) && pixel(8, 8).a == 255);
  // isamplerBuffer: raw signed integers, expansion to (r, g, b, 1)
  const int32_t ivals[4] = {-5, 300, -70000, 42};
  glBufferData(GL_TEXTURE_BUFFER, sizeof ivals, ivals, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, 0x8D82 /* GL_RGBA32I */, buf);
  clear();
  draw_buffer_fs("#version 330\nuniform isamplerBuffer b;\nout vec4 c;\nvoid main(){ ivec4 t = texelFetch(b, 0);\n"
                 "  c = (textureSize(b) == 1 && t == ivec4(-5, 300, -70000, 42)) ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(near(pixel(8, 8), 255, 0, 0));
  // usamplerBuffer of GL_R8UI: unsigned bytes, raw
  const uint8_t u8[2] = {200, 7};
  glBufferData(GL_TEXTURE_BUFFER, sizeof u8, u8, GL_STATIC_DRAW);
  glTexBuffer(GL_TEXTURE_BUFFER, 0x8232 /* GL_R8UI */, buf);
  clear();
  draw_buffer_fs("#version 330\nuniform usamplerBuffer b;\nout vec4 c;\nvoid main(){ uvec4 t = texelFetch(b, 1);\n"
                 "  c = (textureSize(b) == 2 && t == uvec4(7, 0, 0, 1)) ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(near(pixel(8, 8), 255, 0, 0));
  // a format a buffer texture does not take is an invalid enum; no buffer: empty, texelFetch gives (0, 0, 0, 1)
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RG, buf);
  CHECK(glGetError() == GL_INVALID_ENUM);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, 0);
  CHECK(glGetError() == GL_NO_ERROR);
  GLint size = -1;
  glGetTexLevelParameteriv(GL_TEXTURE_BUFFER, 0, GL_TEXTURE_BUFFER_SIZE, &size);
  CHECK(size == 0);
  clear();
  draw_buffer_fs("#version 330\nuniform samplerBuffer b;\nout vec4 c;\nvoid main(){ c = texelFetch(b, 0); }\n");
  CHECK(near(pixel(8, 8), 0, 0, 0) && pixel(8, 8).a == 255);
  glBindBuffer(GL_TEXTURE_BUFFER, 0);
  glBindTexture(GL_TEXTURE_BUFFER, 0);
  glDeleteTextures(1, &tex);
  glDeleteBuffers(1, &buf);
  CHECK(glGetError() == GL_NO_ERROR);

  // GL_ARB_fragment_layer_viewport: the geometry stage's gl_Layer (which layer it draws to) and gl_ViewportIndex reach the fragment shader
  GLuint array_tex = 0, fb = 0, read_fb = 0;
  glGenTextures(1, &array_tex);
  glBindTexture(GL_TEXTURE_2D_ARRAY, array_tex);
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 16, 16, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &fb);
  glGenFramebuffers(1, &read_fb);
  glBindFramebuffer(GL_FRAMEBUFFER, fb);
  glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, array_tex, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  glViewport(0, 0, 16, 16);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLuint lp = build_stages(
      "#version 150\nvoid main(){ gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n", nullptr, nullptr,
      "#version 150\nlayout(triangles) in;\nlayout(triangle_strip, max_vertices = 3) out;\nuniform int layer_value;\n"
      "void main(){ gl_Layer = layer_value; gl_ViewportIndex = 3;\n"
      "  for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); }\n",
      "#version 150\nout vec4 c;\nvoid main(){ c = vec4(gl_Layer == 0 ? 1.0 : 0.0, gl_ViewportIndex == 3 ? 1.0 : 0.0, gl_Layer == 1 ? 1.0 : 0.0, 1.0); }\n");
  CHECK(lp != 0);
  if (lp) {
    glUseProgram(lp);
    glUniform1i(glGetUniformLocation(lp, "layer_value"), 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUniform1i(glGetUniformLocation(lp, "layer_value"), 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    const auto layer_pixel = [&](GLint layer) {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fb);
      glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, array_tex, 0, layer);
      const Pixel px = pixel(8, 8);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
      return px;
    };
    CHECK(near(layer_pixel(0), 255, 255, 0) && near(layer_pixel(1), 0, 255, 255));
    CHECK(glGetError() == GL_NO_ERROR);
    glUseProgram(0);
    glDeleteProgram(lp);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fb);
  glDeleteFramebuffers(1, &read_fb);
  glDeleteTextures(1, &array_tex);
  // without a geometry stage both read zero
  glViewport(0, 0, W, H);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLuint np = build("#version 150\nvoid main(){ gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
                          "#version 150\nout vec4 c;\nvoid main(){ c = (gl_Layer == 0 && gl_ViewportIndex == 0) ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(np != 0);
  if (np) {
    glUseProgram(np);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(near(pixel(32, 32), 255, 0, 0));
    glUseProgram(0);
    glDeleteProgram(np);
  }
  // sampler2DMSArray: a layered multisample texture, read with ivec3(x, y, layer) and a sample; sample 0 is the texel, another is zero
  GLuint msarr = 0, mfb = 0;
  glGenTextures(1, &msarr);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, msarr);
  glTexImage3DMultisample(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 4, GL_RGBA8, 16, 16, 2, GL_TRUE);
  CHECK(glGetError() == GL_NO_ERROR);
  glGenFramebuffers(1, &mfb);
  glBindFramebuffer(GL_FRAMEBUFFER, mfb);
  glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, msarr, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  GLint fb_samples = 0, fb_buffers = 0, max_samples = 0;
  glGetIntegerv(GL_SAMPLES, &fb_samples);
  glGetIntegerv(GL_SAMPLE_BUFFERS, &fb_buffers);
  glGetIntegerv(0x8D57 /* GL_MAX_SAMPLES */, &max_samples);
  CHECK(fb_samples == 4 && fb_buffers == 1 && max_samples == 4);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, msarr);
  GLint tex_samples = 0, tex_w = 0, tex_h = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 0, GL_TEXTURE_SAMPLES, &tex_samples);
  glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 0, GL_TEXTURE_WIDTH, &tex_w);
  glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 0, GL_TEXTURE_HEIGHT, &tex_h);
  CHECK(tex_samples == 4 && tex_w == 16 && tex_h == 16);
  float sample_pos[2] = {};
  glGetMultisamplefv(GL_SAMPLE_POSITION, 1, sample_pos);
  CHECK(sample_pos[0] == 0.75f && sample_pos[1] == 0.25f);
  glGetMultisamplefv(GL_SAMPLE_POSITION, 4, sample_pos);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glViewport(0, 0, 16, 16);
  glClearColor(0, 1, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, W, H);
  clear();
  const GLuint msp = build(vs, "#version 150\nuniform sampler2DMSArray b;\nout vec4 c;\n"
                              "void main(){ ivec3 sz = textureSize(b); ivec2 xy = ivec2(mod(gl_FragCoord.x, 16.0), mod(gl_FragCoord.y, 16.0));\n"
                              "  vec4 a = texelFetch(b, ivec3(xy, gl_FragCoord.x < 32.0 ? 0 : 1), 0); vec4 z = texelFetch(b, ivec3(xy, 0), 1);\n"
                              "  c = (sz == ivec3(16, 16, 2) && a == vec4(0.0, 1.0, 0.0, 1.0) && z == vec4(0.0, 1.0, 0.0, 1.0)) ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(msp != 0);
  if (msp) {
    glUseProgram(msp);
    glUniform1i(glGetUniformLocation(msp, "b"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, msarr);
    draw_fullscreen(msp);
    CHECK(near(pixel(5, 5), 255, 0, 0) && near(pixel(50, 50), 255, 0, 0));
    glUseProgram(0);
    glDeleteProgram(msp);
  }
  glDeleteFramebuffers(1, &mfb);
  glDeleteTextures(1, &msarr);
  // real per-sample coverage: a triangle that covers the left half of pixel (1, 1) of a 4 x 4 multisampled texture leaves samples 0 and 2 red and 1 and 3 black
  GLuint mst = 0, mft = 0;
  glGenTextures(1, &mst);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, mst);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 4, 4, GL_TRUE);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_RGBA8, 4, 4, GL_TRUE);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 8, GL_RGBA8, 4, 4, GL_TRUE);
  CHECK(glGetError() == GL_INVALID_VALUE);
  glGenFramebuffers(1, &mft);
  glBindFramebuffer(GL_FRAMEBUFFER, mft);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, mst, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  glViewport(0, 0, 4, 4);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const GLuint red = build(vs, "#version 150\nout vec4 c;\nvoid main(){ c = vec4(1.0, 0.0, 0.0, 1.0); }\n");
  CHECK(red != 0);
  if (red) {
    glUseProgram(red);
    const float half_left[] = {-1.0f, -1.0f, -0.25f, -1.0f, -0.25f, 1.0f, -1.0f, -1.0f, -0.25f, 1.0f, -1.0f, 1.0f};
    const GLint pos = glGetAttribLocation(red, "pos");
    glEnableVertexAttribArray(static_cast<GLuint>(pos));
    glVertexAttribPointer(static_cast<GLuint>(pos), 2, GL_FLOAT, GL_FALSE, 0, half_left);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisableVertexAttribArray(static_cast<GLuint>(pos));
    glUseProgram(0);
    glDeleteProgram(red);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, W, H);
  clear();
  const GLuint msp4 = build(vs, "#version 150\nuniform sampler2DMS s;\nout vec4 c;\n"
                                "void main(){ ivec4 p = ivec4(1, 1, 0, 1); vec4 a = texelFetch(s, ivec2(1, 1), 0); vec4 b = texelFetch(s, ivec2(1, 1), 1);\n"
                                "  vec4 d = texelFetch(s, ivec2(1, 1), 2); vec4 e = texelFetch(s, ivec2(1, 1), 3);\n"
                                "  c = (a == vec4(1.0, 0.0, 0.0, 1.0) && b == vec4(0.0, 0.0, 0.0, 1.0) && d == vec4(1.0, 0.0, 0.0, 1.0) && e == vec4(0.0, 0.0, 0.0, 1.0))\n"
                                "      ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(msp4 != 0);
  if (msp4) {
    glUseProgram(msp4);
    glUniform1i(glGetUniformLocation(msp4, "s"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, mst);
    draw_fullscreen(msp4);
    CHECK(near(pixel(10, 10), 255, 0, 0));
    glUseProgram(0);
    glDeleteProgram(msp4);
  }
  glDeleteFramebuffers(1, &mft);
  glDeleteTextures(1, &mst);
  // isampler2DMS: raw integer texels from a multisample colour buffer
  GLuint msi = 0, mfi = 0;
  glGenTextures(1, &msi);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, msi);
  glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, 0x8D82 /* GL_RGBA32I */, 8, 8, GL_TRUE);
  CHECK(glGetError() == GL_NO_ERROR);
  glGenFramebuffers(1, &mfi);
  glBindFramebuffer(GL_FRAMEBUFFER, mfi);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, msi, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  const GLint ivals4[4] = {7, -9, 100, 1};
  glClearBufferiv(GL_COLOR, 0, ivals4);
  CHECK(glGetError() == GL_NO_ERROR);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  clear();
  const GLuint mip = build(vs, "#version 150\nuniform isampler2DMS b;\nout vec4 c;\n"
                              "void main(){ ivec4 t = texelFetch(b, ivec2(mod(gl_FragCoord.x, 8.0), mod(gl_FragCoord.y, 8.0)), 0);\n"
                              "  c = (textureSize(b) == ivec2(8, 8) && t == ivec4(7, -9, 100, 1)) ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0); }\n");
  CHECK(mip != 0);
  if (mip) {
    glUseProgram(mip);
    glUniform1i(glGetUniformLocation(mip, "b"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, msi);
    draw_fullscreen(mip);
    CHECK(near(pixel(20, 20), 255, 0, 0));
    glUseProgram(0);
    glDeleteProgram(mip);
  }
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 0);
  glDeleteFramebuffers(1, &mfi);
  glDeleteTextures(1, &msi);
  CHECK(glGetError() == GL_NO_ERROR);
}

// The 3D hardware path for window surfaces, with an accelerator that takes everything and "draws" a recognisable colour: fixed-function and GLSL draws go to it, the
// picture comes back at a read of the pixels and at a swap (through GlService), and each context tells why a draw stayed on the CPU.
struct AcceptingAccel : webgl::IAccelerator {
  const char* name() const override { return "test gpu"; }
  webgl::AccelLimits limits() const override { return webgl::AccelLimits{256, 16, 14, 16, true, true}; }
  uint32_t create_program(const char* vs, const char* fs, uint32_t, uint32_t, uint32_t) override {
    last_vs = vs;
    last_fs = fs;
    return ++programs;
  }
  void destroy_program(uint32_t) override {}
  uint32_t create_texture(uint32_t, uint32_t) override { return ++textures; }
  bool write_texture(uint32_t, ConstByteView) override { return true; }
  uint32_t create_target(uint32_t, uint32_t) override { return ++targets; }
  void destroy_target(uint32_t) override {}
  bool clear(uint32_t, bool, const float*, bool, float) override { drawn = false; return true; }
  bool draw(uint32_t, uint32_t, const webgl::AccelState&, ConstByteView, uint32_t, ConstByteView) override { ++draws; drawn = true; return true; }
  bool read_color(uint32_t, ByteView rgba) override {
    ++reads;
    for (uint64_t i = 0; i + 3 < rgba.size(); i += 4) { rgba[i] = drawn ? 10 : 0; rgba[i + 1] = drawn ? 200 : 0; rgba[i + 2] = drawn ? 30 : 0; rgba[i + 3] = 255; }
    return true;
  }
  uint32_t programs = 0, textures = 0, targets = 0, draws = 0, reads = 0;
  bool drawn = false;
  std::string last_vs, last_fs;
};

struct PresentingAccel final : AcceptingAccel {
  uint32_t surfaces = 0, front = 0, back = 0, fence = 0;
  uint32_t surface_w = 0, surface_h = 0;
  bool double_buffered = false, accepts = true;
  int presents = 0, front_reads = 0;
  uint64_t last_window = 0;
  uint32_t create_surface(const webgl::AccelSurfaceDesc& d) override {
    ++surfaces;
    surface_w = d.width;
    surface_h = d.height;
    double_buffered = d.double_buffered;
    front = 100 + surfaces * 2;
    back = double_buffered ? front + 1 : front;
    fence = 70 + surfaces;
    return surfaces;
  }
  void destroy_surface(uint32_t) override {}
  void swap_surface(uint32_t) override {
    if (double_buffered) {
      const uint32_t old = front;
      front = back;
      back = old;
    }
  }
  bool surface_buffers(uint32_t, webgl::AccelSurfaceBuffers* out) override {
    if (!out) return false;
    out->front = front;
    out->back = back;
    out->fence = fence;
    out->width = surface_w;
    out->height = surface_h;
    out->format = 1;
    return true;
  }
  bool present_surface(uint32_t, uint64_t window) override {
    ++presents;
    last_window = window;
    const webgl::WindowPicturePresent cb = webgl::window_picture_present();
    return accepts && cb && cb(2, window, front, fence);
  }
  bool read_front(uint32_t, ByteView rgba) override {
    ++front_reads;
    for (uint64_t i = 0; i + 3 < rgba.size(); i += 4) {
      rgba[i] = drawn ? 10 : 0;
      rgba[i + 1] = drawn ? 200 : 0;
      rgba[i + 2] = drawn ? 30 : 0;
      rgba[i + 3] = 255;
    }
    return true;
  }
};

struct WindowPictureSeen {
  int calls = 0;
  uint64_t pid = 0, window = 0;
  uint32_t source = 0, fence = 0;
};
static WindowPictureSeen g_window_picture;
static bool window_picture_cb(uint64_t pid, uint64_t window, uint32_t source, uint32_t fence) {
  g_window_picture.calls++;
  g_window_picture.pid = pid;
  g_window_picture.window = window;
  g_window_picture.source = source;
  g_window_picture.fence = fence;
  return true;
}

static void test_hardware_path() {
  AcceptingAccel acc;
  webgl::set_accelerator(&acc);
  {
    Fixture f;
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    CHECK(renderer && strcmp(renderer, "TheoryCraftOS kernel GL (test gpu)") == 0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glColor3f(1, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(0, 0);
    glVertex2f(64, 0);
    glVertex2f(0, 64);
    glEnd();
    gl_stream_flush();
    const webgl::GlContext::HardwareStats& st = f.api.hardware_stats();
    if (st.cpu_draws) for (const auto& r : st.reasons) if (r.why) printf("  CPU: %s x%llu\n", r.why, static_cast<unsigned long long>(r.count));
    CHECK(acc.draws == 1 && st.gpu_draws == 1 && st.cpu_draws == 0);
    CHECK(near(pixel(5, 5), 10, 200, 30) && acc.reads == 1);      // (the device's picture)
    // a draw the device cannot take: the CPU draws over the device's picture, which it read back first
    glEnable(GL_COLOR_LOGIC_OP);
    glBegin(GL_TRIANGLES);
    glVertex2f(0, 0);
    glVertex2f(64, 0);
    glVertex2f(0, 64);
    glEnd();
    glDisable(GL_COLOR_LOGIC_OP);
    gl_stream_flush();
    CHECK(st.cpu_draws == 1 && strcmp(st.last_refusal, "a logic op") == 0);
    // a GLSL program
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint p = build("#version 130\nin vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n", "#version 130\nuniform vec4 c;\nvoid main(){ gl_FragColor = c; }\n");
    CHECK(p != 0);
    glUseProgram(p);
    const float tri[6] = {-1, -1, 1, -1, -1, 1};
    const GLint at = glGetAttribLocation(p, "pos");
    glEnableVertexAttribArray(static_cast<GLuint>(at));
    glVertexAttribPointer(static_cast<GLuint>(at), 2, GL_FLOAT, GL_FALSE, 0, tri);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gl_stream_flush();
    if (st.gpu_draws != 2) for (const auto& r : st.reasons) if (r.why) printf("  CPU: %s x%llu\n", r.why, static_cast<unsigned long long>(r.count));
    CHECK(st.gpu_draws == 2);
    glUseProgram(0);
    glDeleteProgram(p);
    glDisableVertexAttribArray(static_cast<GLuint>(at));
  }
  // through the service: the swap brings the device picture into the window before it shows it, and a context going away reports what it drew where
  {
    GlService service(g_alloc);
    static uint64_t reported_gpu = 0;
    reported_gpu = 0;
    service.set_report([](uint64_t, const webgl::GlContext::HardwareStats& st, const char*) { reported_gpu += st.gpu_draws; });
    ContextRequest r;
    uint32_t a = 0;
    CHECK(service.create_context(2, r, &a) == GlStatus::Ok);
    SurfaceRequest s;
    s.window = 0x200;
    s.width = 8;
    s.height = 8;
    CHECK(service.make_current(2, 10, a, s) == GlStatus::Ok);
    g_api = nullptr;
    g_stream.used = 0;
    glViewport(0, 0, 8, 8);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(-1, 1);
    glEnd();
    List<uint32_t> words(g_alloc);
    for (uint32_t i = 0; i < g_stream.used; ++i) words.push_back(g_stream.words[i]);
    g_stream.used = 0;
    uint64_t result = 0;
    CHECK(service.execute(2, 10, ConstByteView(reinterpret_cast<const uint8_t*>(words.view().data()), words.count() * 4), g_memory, &result) == GlStatus::Ok);
    struct Seen { uint8_t first[4] = {}; } seen;
    CHECK(service.swap(2, 0x200, 8, 8, true, [](void* c, uint64_t, ConstByteView rgba, uint32_t, uint32_t) {
      for (int i = 0; i < 4; ++i) static_cast<Seen*>(c)->first[i] = rgba[static_cast<uint64_t>(i)];
    }, &seen) == GlStatus::Ok);
    CHECK(seen.first[0] == 10 && seen.first[1] == 200 && seen.first[2] == 30);
    // the next frame draws on the device again after its clear (the device target is kept across the swap)
    const uint32_t targets = acc.targets;
    CHECK(service.execute(2, 10, ConstByteView(reinterpret_cast<const uint8_t*>(words.view().data()), words.count() * 4), g_memory, &result) == GlStatus::Ok);
    CHECK(acc.targets == targets);
    CHECK(service.delete_context(2, a) == GlStatus::Ok);
    if (reported_gpu != 2) printf("reported_gpu %llu\n", static_cast<unsigned long long>(reported_gpu));
    CHECK(reported_gpu == 2);      // (a draw a frame)
    service.process_exited(2);
  }
  // A device whose window surface is named device allocations: swap flips them and presents on the device; a window that refuses the picture is read back.
  {
    PresentingAccel pacc;
    webgl::set_accelerator(&pacc);
    GlService service(g_alloc);
    ContextRequest r;
    uint32_t a = 0;
    CHECK(service.create_context(2, r, &a) == GlStatus::Ok);
    SurfaceRequest sr;
    sr.window = 0x200;
    sr.width = 8;
    sr.height = 8;
    CHECK(service.make_current(2, 10, a, sr) == GlStatus::Ok);
    g_api = nullptr;
    g_stream.used = 0;
    glViewport(0, 0, 8, 8);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(-1, 1);
    glEnd();
    List<uint32_t> words(g_alloc);
    for (uint32_t i = 0; i < g_stream.used; ++i) words.push_back(g_stream.words[i]);
    g_stream.used = 0;
    const ConstByteView stream(reinterpret_cast<const uint8_t*>(words.view().data()), words.count() * 4);
    uint64_t result = 0;
    CHECK(service.execute(2, 10, stream, g_memory, &result) == GlStatus::Ok);
    g_window_picture = WindowPictureSeen();
    webgl::set_window_picture_present(&window_picture_cb);
    struct Pixels { int calls = 0; uint8_t first[4] = {}; } pixels;
    const auto on_pixels = [](void* c, uint64_t, ConstByteView rgba, uint32_t, uint32_t) {
      Pixels& p = *static_cast<Pixels*>(c);
      ++p.calls;
      for (int i = 0; i < 4; ++i) p.first[i] = rgba[static_cast<uint64_t>(i)];
    };
    bool shown = false;
    CHECK(service.swap(2, 0x200, 8, 8, true, on_pixels, &pixels, &shown) == GlStatus::Ok);
    CHECK(shown && pacc.presents == 1 && pacc.front_reads == 0 && pixels.calls == 0);
    CHECK(g_window_picture.calls == 1 && g_window_picture.pid == 2 && g_window_picture.window == 0x200);
    CHECK(g_window_picture.source == pacc.front && g_window_picture.fence == pacc.fence);
    uint32_t alloc = 0, sync = 0, bw = 0, bh = 0, fmt = 0;
    CHECK(service.surface_buffer(2, 0x200, false, &alloc, &sync, &bw, &bh, &fmt) == GlStatus::Ok);
    CHECK(alloc == pacc.front && sync == pacc.fence && bw == 8 && bh == 8 && fmt == 1);
    CHECK(service.surface_buffer(2, 0x200, true, &alloc, &sync, &bw, &bh, &fmt) == GlStatus::Ok && alloc == pacc.back);
    // a window that takes no picture: the front allocation is read back and given to the CPU present
    CHECK(service.execute(2, 10, stream, g_memory, &result) == GlStatus::Ok);
    pacc.accepts = false;
    shown = true;
    CHECK(service.swap(2, 0x200, 8, 8, true, on_pixels, &pixels, &shown) == GlStatus::Ok);
    CHECK(!shown && pacc.presents == 2 && pacc.front_reads == 1 && pixels.calls == 1);
    CHECK(pixels.first[0] == 10 && pixels.first[1] == 200 && pixels.first[2] == 30 && pixels.first[3] == 255);
    webgl::set_window_picture_present(nullptr);
    CHECK(service.delete_context(2, a) == GlStatus::Ok);
    service.process_exited(2);
  }
  webgl::set_accelerator(nullptr);
}

// Section 7 of docs/OpenGLOnDxgkrnl.md: GL's version, limits and extensions follow the installed adapter's AdapterCaps and DeviceFeature bits;
// without an accelerator the CPU renderer reports its full GL 3.3 capabilities.
struct ReportAccel final : AcceptingAccel {
  bool described = true;
  webgl::AccelCaps caps;
  bool adapter_caps(webgl::AccelCaps* out) const override {
    if (!described) return false;
    *out = caps;
    return true;
  }
};

static webgl::AccelCaps full_report_caps() {
  webgl::AccelCaps c;
  c.max_texture_dimension = 16384;
  c.max_vertex_attributes = 16;
  c.max_varyings = 16;
  c.max_texture_units = 16;
  c.max_color_targets = 8;
  c.max_vertex_buffers = 8;
  c.max_push_constant_bytes = 960 * 16;
  c.sample_counts = (1u << 2) | (1u << 4) | (1u << 8);
  c.mipmaps = true;
  c.stencil = true;
  c.accelerated = true;
  c.features = graphics::kFeatureBlendState | graphics::kFeatureVertexFormats | graphics::kFeatureAddressModes | graphics::kFeatureClipDistances |
               graphics::kFeatureTexelAccess | graphics::kFeatureSystemInputs | graphics::kFeatureInstancing | graphics::kFeatureLines |
               graphics::kFeatureMultipleTargets | graphics::kFeatureFloatFormats | graphics::kFeatureOcclusionQueries | graphics::kFeatureStatisticsQueries |
               graphics::kFeatureTimestampQueries | graphics::kFeatureDepthResolve | graphics::kFeatureResolveModes | graphics::kFeatureStreamOutput |
               graphics::kFeatureTextureKinds | graphics::kFeatureIndependentBlend | graphics::kFeatureCompute | graphics::kFeatureMultisample |
               graphics::kFeatureGeometryShaders | graphics::kFeatureSrgbFormats | graphics::kFeatureUnorm16Formats | graphics::kFeatureIntegerFormats |
               graphics::kFeatureSnormFormats | graphics::kFeatureTessellation | graphics::kFeatureStorageInDraws | graphics::kFeatureFragmentStores |
               graphics::kFeatureVertexStores | graphics::kFeatureGeometryStores | graphics::kFeatureTessellationStores;
  c.features2 = graphics::kFeature2StorageImages | graphics::kFeature2StorageImagesInDraws | graphics::kFeature2LayeredTargets |
                graphics::kFeature2SingleChannelFormats | graphics::kFeature2ConservativeRaster | graphics::kFeature2DepthTextures |
                graphics::kFeature2DepthAndStencilPlanes | graphics::kFeature2TexelBuffers | graphics::kFeature2StorageImagesAllStages |
                graphics::kFeature2MipmappedLayers | graphics::kFeature2RasterizerState | graphics::kFeature2DualSourceBlend | graphics::kFeature2LogicOps |
                graphics::kFeature2SamplerState | graphics::kFeature2Viewports | graphics::kFeature2LayerFromAnyStage | graphics::kFeature2DepthCopies |
                graphics::kFeature2TileResidency | graphics::kFeature2DepthBounds | graphics::kFeature2SamplePositions | graphics::kFeature2ViewInstancing |
                graphics::kFeature2ShadingRate | graphics::kFeature2Barycentrics | graphics::kFeature2SampleCopies | graphics::kFeature2SeparateFilters |
                graphics::kFeature2SamplerReductions | graphics::kFeature2UnnormalizedCoordinates | graphics::kFeature2LineModes;
  c.features3 = graphics::kFeature3MultisampleLoads | graphics::kFeature3MultisampleArrays | graphics::kFeature3MultisampleDepthLoads |
                graphics::kFeature3InterpolationModes | graphics::kFeature3SampleShading | graphics::kFeature3EvaluateAttributes |
                graphics::kFeature3Coverage | graphics::kFeature3InnerCoverage | graphics::kFeature3ForcedSampleCount | graphics::kFeature3RasterizerOrderedViews |
                graphics::kFeature3WaveOps | graphics::kFeature3WaveMatch | graphics::kFeature3NullVertexBuffers | graphics::kFeature3ZeroStride |
                graphics::kFeature3ProvokingVertexLast | graphics::kFeature3PointSize | graphics::kFeature3PolygonModes | graphics::kFeature3SeparateFillModes |
                graphics::kFeature3BoundConstantBuffers;
  c.features4 = graphics::kFeature4CullDistances;
  return c;
}

static void test_adapter_reporting() {
  // No accelerator: the CPU renderer's full GL 3.3 capabilities.
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.3.0", 5) == 0);
    CHECK(strcmp(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)), "3.30") == 0);
    GLint v = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &v); CHECK(v == 3);
    glGetIntegerv(GL_MINOR_VERSION, &v); CHECK(v == 3);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &v); CHECK(v == 16);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &v); CHECK(v == 16);
    glGetIntegerv(GL_MAX_VARYING_COMPONENTS, &v); CHECK(v == 64);
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_COMPONENTS, &v); CHECK(v == 960 * 4);
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &v); CHECK(v == 960 * 16);
    glGetIntegerv(0x8D57, &v); CHECK(v == 4);      // GL_MAX_SAMPLES
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &v); CHECK(v == 16384);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &v); CHECK(v == 8);
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &v); CHECK(v == 65536);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && strstr(ext, "GL_ARB_tessellation_shader") && strstr(ext, "GL_ARB_fragment_layer_viewport") && strstr(ext, "GL_ARB_texture_buffer_object") &&
          strstr(ext, "GL_ARB_uniform_buffer_object") && strstr(ext, "GL_EXT_texture_sRGB"));
  }
  // A described adapter: its limits, version and extensions.
  ReportAccel acc;
  webgl::set_accelerator(&acc);
  acc.caps = full_report_caps();
  acc.caps.max_texture_dimension = 8192;
  acc.caps.max_vertex_attributes = 12;
  acc.caps.max_varyings = 6;
  acc.caps.max_texture_units = 8;
  acc.caps.max_color_targets = 4;
  acc.caps.max_vertex_buffers = 4;
  acc.caps.max_push_constant_bytes = 4096;
  acc.caps.sample_counts = 1u << 2;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.3.0", 5) == 0);
    GLint v = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &v); CHECK(v == 8);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &v); CHECK(v == 8);
    glGetIntegerv(GL_MAX_GEOMETRY_TEXTURE_IMAGE_UNITS, &v); CHECK(v == 8);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &v); CHECK(v == 12);
    glGetIntegerv(GL_MAX_VARYING_COMPONENTS, &v); CHECK(v == 24);
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_COMPONENTS, &v); CHECK(v == 1024);
    glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, &v); CHECK(v == 1024);
    glGetIntegerv(GL_MAX_GEOMETRY_UNIFORM_COMPONENTS, &v); CHECK(v == 1024);
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &v); CHECK(v == 4096);
    glGetIntegerv(0x8D57, &v); CHECK(v == 2);      // GL_MAX_SAMPLES
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &v); CHECK(v == 2);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &v); CHECK(v == 8192);
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &v); CHECK(v == 8192);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &v); CHECK(v == 4);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &v); CHECK(v == 4);
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &v); CHECK(v == 65536);
    glGetIntegerv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &v); CHECK(v == 16);
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    CHECK(count > 0);
    bool found = false;
    for (GLint i = 0; i < count; ++i) {
      const char* e = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
      if (e && strcmp(e, "GL_ARB_fragment_layer_viewport") == 0) found = true;
    }
    CHECK(found);
  }
  // Instancing missing: GL 3.2 and no instancing extensions.
  acc.caps = full_report_caps();
  acc.caps.features &= ~graphics::kFeatureInstancing;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.2.0", 5) == 0);
    CHECK(strcmp(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)), "1.50") == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_ARB_instanced_arrays") && !strstr(ext, "GL_ARB_draw_instanced") && !strstr(ext, "GL_ARB_base_instance"));
    CHECK(ext && strstr(ext, "GL_ARB_fragment_layer_viewport"));
  }
  // Geometry shaders missing: GL 3.1.
  acc.caps = full_report_caps();
  acc.caps.features &= ~graphics::kFeatureGeometryShaders;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.1.0", 5) == 0);
    CHECK(strcmp(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)), "1.40") == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_ARB_fragment_layer_viewport"));
  }
  // Constant storage missing (bound constant buffers or enough push constants): GL 3.0 and no uniform buffer extension.
  acc.caps = full_report_caps();
  acc.caps.features3 &= ~graphics::kFeature3BoundConstantBuffers;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.0.0", 5) == 0);
    CHECK(strcmp(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)), "1.30") == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_ARB_uniform_buffer_object"));
  }
  acc.caps = full_report_caps();
  acc.caps.max_push_constant_bytes = 128;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.0.0", 5) == 0);
    GLint v = 0;
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_COMPONENTS, &v); CHECK(v == 32);
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &v); CHECK(v == 128);
  }
  // sRGB formats missing: GL 2.1 and no sRGB extension.
  acc.caps = full_report_caps();
  acc.caps.features &= ~graphics::kFeatureSrgbFormats;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "2.1.0", 5) == 0);
    CHECK(strcmp(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)), "1.20") == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_EXT_texture_sRGB"));
  }
  // Occlusion queries missing: GL 2.1.
  acc.caps = full_report_caps();
  acc.caps.features &= ~graphics::kFeatureOcclusionQueries;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "2.1.0", 5) == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_ARB_occlusion_query"));
  }
  // Tessellation is not needed by GL 3.3 but its extension is hidden without the adapter feature.
  acc.caps = full_report_caps();
  acc.caps.features &= ~graphics::kFeatureTessellation;
  {
    Fixture f;
    CHECK(strncmp(reinterpret_cast<const char*>(glGetString(GL_VERSION)), "3.3.0", 5) == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_ARB_tessellation_shader"));
  }
  // No texel buffers: the samplerBuffer limit is 0 and its extensions are hidden.
  acc.caps = full_report_caps();
  acc.caps.features2 &= ~graphics::kFeature2TexelBuffers;
  {
    Fixture f;
    GLint v = -1;
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &v); CHECK(v == 0);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    CHECK(ext && !strstr(ext, "GL_ARB_texture_buffer_object"));
  }
  webgl::set_accelerator(nullptr);
}

// Pixels of 8-bit channels go into an image of 8-bit channels byte for byte (GlApi::pixels_direct). The same pixels given as 16-bit channels (each
// byte twice: the same value) go the long way through floats: the two images must be the same, for every format into every kind of image, with the
// rows laid out by the unpack state, into a part of an image, from a buffer, and in three dimensions.
static void test_byte_pixels() {
  Fixture f;
  const GLenum formats[] = {GL_RED, GL_RG, GL_RGB, GL_BGR, GL_RGBA, GL_BGRA, GL_LUMINANCE, GL_LUMINANCE_ALPHA};
  const uint32_t channels[] = {1, 2, 3, 3, 4, 4, 1, 2};
  const GLenum internals[] = {GL_R8, GL_RG8, GL_RGB8, GL_RGBA8, GL_ALPHA8, GL_LUMINANCE8, GL_LUMINANCE8_ALPHA8, GL_INTENSITY8, GL_SRGB8_ALPHA8, GL_RGB5_A1};
  const auto read_back = [](uint8_t* out) { glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out); };
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  GLuint textures[2] = {};
  glGenTextures(2, textures);
  int same = 0, pairs = 0;
  for (uint32_t fi = 0; fi < 8; ++fi) {
    const uint32_t n = channels[fi];
    uint8_t bytes[5 * 3 * 4];
    uint16_t shorts[5 * 3 * 4];
    for (uint32_t i = 0; i < 5 * 3 * n; ++i) {
      bytes[i] = static_cast<uint8_t>(i * 37 + 11 * fi + (i % 5 == 0 ? 255 : 0) + (i % 7 == 0 ? 1 : 0));
      shorts[i] = static_cast<uint16_t>(bytes[i] * 257);
    }
    for (const GLenum internal : internals) {
      uint8_t a[5 * 3 * 4] = {}, b[5 * 3 * 4] = {};
      glBindTexture(GL_TEXTURE_2D, textures[0]);
      glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal), 5, 3, 0, formats[fi], GL_UNSIGNED_BYTE, bytes);
      read_back(a);
      glBindTexture(GL_TEXTURE_2D, textures[1]);
      glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal), 5, 3, 0, formats[fi], GL_UNSIGNED_SHORT, shorts);
      read_back(b);
      ++pairs;
      if (memcmp(a, b, sizeof a) == 0) ++same;
      else printf("  byte pixels differ: format 0x%x into 0x%x: %u %u %u %u / %u %u %u %u\n", formats[fi], internal, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
    }
  }
  CHECK(pairs == 80 && same == pairs && glGetError() == GL_NO_ERROR);
  // what the bytes are, for a few: RG into RG8 keeps red and green, blue 0, alpha 255; BGRA into RGBA8 turns red and blue round
  {
    const uint8_t rg[4] = {10, 20, 30, 40};
    uint8_t back[2 * 4] = {};
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, 2, 1, 0, GL_RG, GL_UNSIGNED_BYTE, rg);
    read_back(back);
    CHECK(back[0] == 10 && back[1] == 20 && back[2] == 0 && back[3] == 255 && back[4] == 30 && back[5] == 40 && back[6] == 0 && back[7] == 255);
    const uint8_t bgra[4] = {1, 2, 3, 4};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_BGRA, GL_UNSIGNED_BYTE, bgra);
    read_back(back);
    CHECK(back[0] == 3 && back[1] == 2 && back[2] == 1 && back[3] == 4);
  }
  // rows by the unpack state: a row length longer than the image, skipped rows and pixels, rows padded to four bytes
  {
    uint8_t source[4 * 12], shorts_row[4 * 12 * 2] = {};
    uint16_t source16[4 * 12];
    for (uint32_t i = 0; i < sizeof source; ++i) source[i] = static_cast<uint8_t>(200 - i * 3), source16[i] = static_cast<uint16_t>(source[i] * 257);
    (void)shorts_row;
    uint8_t a[2 * 2 * 4] = {}, b[2 * 2 * 4] = {};
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 3);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 1);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 1);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, source);      // (rows of 9 bytes padded to 12)
    read_back(a);
    CHECK(a[0] == source[12 + 3] && a[1] == source[12 + 4] && a[2] == source[12 + 5] && a[3] == 255 && a[8] == source[24 + 3] && a[12] == source[24 + 6]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    // a part of an image, both ways
    uint8_t whole[4 * 4 * 4];
    for (uint32_t i = 0; i < sizeof whole; ++i) whole[i] = static_cast<uint8_t>(i);
    uint8_t wa[4 * 4 * 4] = {}, wb[4 * 4 * 4] = {};
    for (int way = 0; way < 2; ++way) {
      glBindTexture(GL_TEXTURE_2D, textures[way]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, whole);
      if (way == 0) glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 2, 2, 2, GL_RG, GL_UNSIGNED_BYTE, source);
      else glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 2, 2, 2, GL_RG, GL_UNSIGNED_SHORT, source16);
      read_back(way == 0 ? wa : wb);
    }
    CHECK(memcmp(wa, wb, sizeof wa) == 0);
    CHECK(wa[0] == 0 && wa[(2 * 4 + 1) * 4] == source[0] && wa[(2 * 4 + 1) * 4 + 1] == source[1] && wa[(2 * 4 + 1) * 4 + 2] == 0 && wa[(2 * 4 + 1) * 4 + 3] == 255);
    CHECK(wa[(3 * 4 + 2) * 4] == source[6] && wa[(2 * 4 + 3) * 4] == whole[(2 * 4 + 3) * 4]);
    // a part past the image is refused, and nothing is written
    glTexSubImage2D(GL_TEXTURE_2D, 0, 3, 3, 2, 2, GL_RG, GL_UNSIGNED_BYTE, source);
    CHECK(glGetError() == GL_INVALID_VALUE);
    (void)a, (void)b;
  }
  // from a pixel unpack buffer: an offset in it; one that ends before the pixels do is refused and the image stays
  {
    uint8_t content[64];
    for (uint32_t i = 0; i < 64; ++i) content[i] = static_cast<uint8_t>(64 + i);
    GLuint pbo = 0;
    glGenBuffers(1, &pbo);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, sizeof content, content, GL_STATIC_DRAW);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, reinterpret_cast<const void*>(uintptr_t{8}));
    uint8_t back[2 * 2 * 4] = {};
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    read_back(back);
    CHECK(back[0] == 72 && back[15] == 87 && glGetError() == GL_NO_ERROR);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, reinterpret_cast<const void*>(uintptr_t{56}));
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    uint8_t after[2 * 2 * 4] = {};
    read_back(after);
    CHECK(memcmp(back, after, sizeof back) == 0);
    glDeleteBuffers(1, &pbo);
  }
  // three dimensions: slices one after the other
  {
    uint8_t volume[4 * 2 * 3 * 2];
    for (uint32_t i = 0; i < sizeof volume; ++i) volume[i] = static_cast<uint8_t>(3 * i + 1);
    GLuint tex3 = 0;
    glGenTextures(1, &tex3);
    glBindTexture(GL_TEXTURE_3D, tex3);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RG8, 4, 2, 3, 0, GL_RG, GL_UNSIGNED_BYTE, volume);
    uint8_t back[4 * 2 * 3 * 4] = {};
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    bool right = glGetError() == GL_NO_ERROR;
    for (uint32_t i = 0; i < 4 * 2 * 3; ++i) right = right && back[i * 4] == volume[i * 2] && back[i * 4 + 1] == volume[i * 2 + 1] && back[i * 4 + 2] == 0 && back[i * 4 + 3] == 255;
    CHECK(right);
    glDeleteTextures(1, &tex3);
  }
  glDeleteTextures(2, textures);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  CHECK(glGetError() == GL_NO_ERROR);
}

// On a device the texture of each sampler is worked out once and kept until a command that may change a texture runs (GlApi::run_stream, by the generated
// flag): every way a program changes what a texture shows between two draws must still reach the device. The same steps with and without a device.
static void test_texture_changes_reach_the_device() {
  for (int device = 1; device >= 0; --device) {
    webgl::TgsiAccel accel;
    accel.texture_levels = true;
    webgl::set_accelerator(device ? &accel : nullptr);
    {
      Fixture f;
      const auto quad = [] {
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(64, 0); glTexCoord2f(1, 1); glVertex2f(64, 64); glTexCoord2f(0, 1); glVertex2f(0, 64);
        glEnd();
      };
      const auto fill = [](uint8_t* px, int texels, uint8_t r, uint8_t g, uint8_t b) {
        for (int i = 0; i < texels; ++i) px[i * 4] = r, px[i * 4 + 1] = g, px[i * 4 + 2] = b, px[i * 4 + 3] = 255;
      };
      uint8_t px[8 * 8 * 4];
      GLuint a = 0, b = 0, pair = 0;
      glGenTextures(1, &a);
      glBindTexture(GL_TEXTURE_2D, a);
      fill(px, 64, 255, 0, 0);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glEnable(GL_TEXTURE_2D);
      glColor3f(1, 1, 1);
      glClearColor(0, 0, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      quad();
      quad();      // (the second draw takes the kept answer)
      CHECK(near(pixel(30, 30), 255, 0, 0));
      // texels written into it
      fill(px, 64, 0, 255, 0);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, px);
      quad();
      CHECK(near(pixel(30, 30), 0, 255, 0));
      // a new image of another size
      fill(px, 16, 0, 0, 255);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      quad();
      CHECK(near(pixel(30, 30), 0, 0, 255));
      // the same image given again - the format and the size it has - with other pixels, and with none (zeros, as in new storage)
      fill(px, 16, 200, 100, 50);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      quad();
      quad();
      CHECK(near(pixel(30, 30), 200, 100, 50));
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      quad();
      CHECK(near(pixel(30, 30), 0, 0, 0));
      {
        uint8_t held[4 * 4 * 4];
        memset(held, 7, sizeof held);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, held);
        bool zeros = true;
        for (const uint8_t v : held) zeros = zeros && v == 0;
        CHECK(zeros);
      }
      fill(px, 16, 0, 0, 255);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      quad();
      CHECK(near(pixel(30, 30), 0, 0, 255));
      // another texture bound, and the first again
      glGenTextures(1, &b);
      glBindTexture(GL_TEXTURE_2D, b);
      fill(px, 64, 255, 255, 0);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      quad();
      CHECK(near(pixel(30, 30), 255, 255, 0));
      glBindTexture(GL_TEXTURE_2D, a);
      quad();
      CHECK(near(pixel(30, 30), 0, 0, 255));
      glBindTexture(GL_TEXTURE_2D, b);
      quad();
      CHECK(near(pixel(30, 30), 255, 255, 0));
      // the window's picture copied into it
      glDisable(GL_TEXTURE_2D);
      glColor3f(1, 0, 1);
      quad();
      glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 8, 8);
      glColor3f(1, 1, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      glEnable(GL_TEXTURE_2D);
      quad();
      CHECK(near(pixel(30, 30), 255, 0, 255));
      // its filter: two texels, black and white, read a little left of the middle - the nearest is black, between them grey
      glGenTextures(1, &pair);
      glBindTexture(GL_TEXTURE_2D, pair);
      fill(px, 1, 0, 0, 0);
      fill(px + 4, 1, 255, 255, 255);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      quad();
      CHECK(near(pixel(28, 30), 0, 0, 0));
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      quad();
      const Pixel between = pixel(28, 30);
      CHECK(between.r > 60 && between.r < 128 && between.r == between.g && between.g == between.b);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      quad();
      CHECK(near(pixel(28, 30), 0, 0, 0));
      // a sampler object on the unit, its parameters, and the unit without it again
      GLuint sampler = 0;
      glGenSamplers(1, &sampler);
      glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glBindSampler(0, sampler);
      quad();
      const Pixel sampled = pixel(28, 30);
      CHECK(sampled.r == between.r && sampled.g == between.g);
      glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      quad();
      CHECK(near(pixel(28, 30), 0, 0, 0));
      glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      quad();
      CHECK(pixel(28, 30).r == between.r);
      glBindSampler(0, 0);
      quad();
      CHECK(near(pixel(28, 30), 0, 0, 0));
      glDeleteSamplers(1, &sampler);
      // a framebuffer object clears the texture, and draws into it
      GLuint fbo = 0;
      glBindTexture(GL_TEXTURE_2D, b);
      glGenFramebuffers(1, &fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b, 0);
      CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      glViewport(0, 0, 8, 8);
      glClearColor(1, 0.5f, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, W, H);
      quad();
      CHECK(near(pixel(30, 30), 255, 128, 0));
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glViewport(0, 0, 8, 8);
      glDisable(GL_TEXTURE_2D);
      glColor3f(0, 1, 1);
      quad();
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, W, H);
      glEnable(GL_TEXTURE_2D);
      glColor3f(1, 1, 1);
      quad();
      CHECK(near(pixel(30, 30), 0, 255, 255));
      // ... and once more, the texture being one the device has drawn into before
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glViewport(0, 0, 8, 8);
      glDisable(GL_TEXTURE_2D);
      glColor3f(0.5f, 0, 1);
      quad();
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, W, H);
      glEnable(GL_TEXTURE_2D);
      glColor3f(1, 1, 1);
      quad();
      CHECK(near(pixel(30, 30), 128, 0, 255));
      // the texture the device drew into, given the same image again with pixels: those are what is sampled, and what a draw into it then draws over
      fill(px, 64, 20, 220, 120);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      quad();
      CHECK(near(pixel(30, 30), 20, 220, 120));
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      glViewport(0, 0, 4, 8);      // (the left half only: the right keeps the pixels given)
      glDisable(GL_TEXTURE_2D);
      glColor3f(1, 1, 1);
      quad();
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, W, H);
      glEnable(GL_TEXTURE_2D);
      quad();
      CHECK(near(pixel(10, 30), 255, 255, 255) && near(pixel(50, 30), 20, 220, 120));
      glDeleteFramebuffers(1, &fbo);
      // the texture deleted: the name's next texture is the one sampled
      glDeleteTextures(1, &b);
      GLuint c = 0;
      glGenTextures(1, &c);
      glBindTexture(GL_TEXTURE_2D, c);
      fill(px, 64, 40, 80, 120);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      quad();
      CHECK(near(pixel(30, 30), 40, 80, 120));
      CHECK(glGetError() == GL_NO_ERROR);
      gl_stream_flush();
      const webgl::GlContext::HardwareStats& st = f.api.hardware_stats();
      if (device && st.cpu_draws) for (const auto& r : st.reasons) if (r.why) printf("  CPU: %s x%llu\n", r.why, static_cast<unsigned long long>(r.count));
      if (device) CHECK(st.gpu_draws >= 20 && st.cpu_draws == 0);
    }
    webgl::set_accelerator(nullptr);
  }
}

static void test_framebuffer_object() {
  Fixture f;
  GLuint fbo = 0, tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  glViewport(0, 0, 16, 16);
  glClearColor(1, 0.5f, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, W, H);
  glEnable(GL_TEXTURE_2D);
  glColor3f(1, 1, 1);
  glBegin(GL_QUADS);
  glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(64, 0); glTexCoord2f(1, 1); glVertex2f(64, 64); glTexCoord2f(0, 1); glVertex2f(0, 64);
  glEnd();
  CHECK(near(pixel(30, 30), 255, 128, 0, 2));
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_evaluator() {
  Fixture f;
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  // a flat patch over the whole window
  const float ctrl[2][2][3] = {{{0, 0, 0}, {0, 64, 0}}, {{64, 0, 0}, {64, 64, 0}}};
  glMap2f(GL_MAP2_VERTEX_3, 0, 1, 6, 2, 0, 1, 3, 2, &ctrl[0][0][0]);
  glEnable(GL_MAP2_VERTEX_3);
  glMapGrid2f(4, 0, 1, 4, 0, 1);
  glColor3f(0, 1, 0);
  glEvalMesh2(GL_FILL, 0, 4, 0, 4);
  CHECK(near(pixel(30, 30), 0, 255, 0));
  GLint order[2] = {};
  glGetMapiv(GL_MAP2_VERTEX_3, GL_ORDER, order);
  CHECK(order[0] == 2 && order[1] == 2);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_core_profile() {
  Fixture f(true);
  glBegin(GL_TRIANGLES);
  CHECK(glGetError() == GL_INVALID_OPERATION);      // removed from the core profile
  GLint profile = 0;
  glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
  CHECK(profile == GL_CONTEXT_CORE_PROFILE_BIT);
  const char* e = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, 0));
  CHECK(e && strncmp(e, "GL_", 3) == 0);
}

// An OpenGL ES context (EGL's): ES strings and extensions, and a shader without a #version is GLSL ES 1.00 (not desktop GLSL 1.10).
static void test_es_context() {
  Fixture f(false, false, true);
  const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  CHECK(version && strncmp(version, "OpenGL ES 3.0", 13) == 0);
  const char* glsl = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION));
  CHECK(glsl && strncmp(glsl, "OpenGL ES GLSL ES 3.00", 22) == 0);
  GLint major = 0, minor = -1;
  glGetIntegerv(GL_MAJOR_VERSION, &major);
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  CHECK(major == 3 && minor == 0);
  const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  CHECK(ext && strstr(ext, "GL_OES_element_index_uint") && !strstr(ext, "GL_ARB_"));
  GLint count = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &count);
  const char* first = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, 0));
  CHECK(count > 0 && first && strncmp(first, "GL_OES_", 7) == 0);
  // GLSL ES 1.00 without a #version line: attribute, varying, gl_FragColor and precision as an ES 2.0 program writes them
  const char* vs = "attribute vec2 pos;\nvarying vec2 v;\nvoid main(){ v = pos; gl_Position = vec4(pos, 0.0, 1.0); }\n";
  const char* fs = "precision mediump float;\nvarying vec2 v;\nuniform vec4 color;\nvoid main(){ gl_FragColor = color; }\n";
  const GLuint v = glCreateShader(GL_VERTEX_SHADER), s = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(v, 1, &vs, nullptr);
  glShaderSource(s, 1, &fs, nullptr);
  glCompileShader(v);
  glCompileShader(s);
  GLint ok = 0, ok2 = 0;
  glGetShaderiv(v, GL_COMPILE_STATUS, &ok);
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok2);
  CHECK(ok == GL_TRUE && ok2 == GL_TRUE);
  const GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, s);
  glBindAttribLocation(p, 0, "pos");
  glLinkProgram(p);
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  CHECK(ok == GL_TRUE);
  glUseProgram(p);
  glUniform4f(glGetUniformLocation(p, "color"), 1, 0, 1, 1);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  const float quad[] = {-1, -1, 0, -1, -1, 0, 0, 0};
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);      // (client arrays with the default vertex array, as ES allows)
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glDisableVertexAttribArray(0);
  CHECK(near(pixel(10, 10), 255, 0, 255));
  CHECK(near(pixel(50, 50), 0, 0, 0));
  CHECK(glGetError() == GL_NO_ERROR);
  glUseProgram(0);
  glDeleteProgram(p);
  glDeleteShader(v);
  glDeleteShader(s);
}

// wglShareLists on a context that already has state: it keeps it and sees the other context's objects.
static void test_join_group() {
  Fixture first;
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  const GLuint list = glGenLists(1);
  glNewList(list, GL_COMPILE);
  glClear(GL_COLOR_BUFFER_BIT);
  glEndList();
  {
    Fixture second;
    glClearColor(0.25f, 0.5f, 0.75f, 1);
    glEnable(GL_LIGHTING);
    CHECK(!glIsTexture(tex) && !glIsList(list));
    second.api.join_group(first.group);
    CHECK(glIsTexture(tex) && glIsList(list));
    float c[4] = {};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, c);
    CHECK(c[0] == 0.25f && c[2] == 0.75f);
    CHECK(glIsEnabled(GL_LIGHTING));
    glCallList(list);
    CHECK(near(pixel(1, 1), 64, 128, 191, 2));
    CHECK(glGetError() == GL_NO_ERROR);
  }
  g_api = &first.api;
  g_track.unknown = 1;      // (another context than the one last followed)
  CHECK(glIsTexture(tex));
}

static void test_service() {
  GlService service(g_alloc);
  ContextRequest r;
  uint32_t a = 0, b = 0;
  CHECK(service.create_context(1, r, &a) == GlStatus::Ok);
  r.share = a;
  CHECK(service.create_context(1, r, &b) == GlStatus::Ok && b != a);
  SurfaceRequest s;
  s.window = 0x100;
  s.width = 8;
  s.height = 8;
  CHECK(service.make_current(1, 10, a, s) == GlStatus::Ok);
  CHECK(service.make_current(1, 11, a, s) == GlStatus::Busy);
  // a stream through the service: clear the window red
  g_stream.used = 0;
  uint32_t words[64];
  uint32_t n = 0;
  // (the service's own encoder is the client's: build the stream from the entry points, then hand it over)
  g_api = nullptr;
  glClearColor(1, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  for (uint32_t i = 0; i < g_stream.used; ++i) words[n++] = g_stream.words[i];
  g_stream.used = 0;
  uint64_t result = 0;
  CHECK(service.execute(1, 10, ConstByteView(reinterpret_cast<const uint8_t*>(words), n * 4), g_memory, &result) == GlStatus::Ok);
  CHECK(service.execute(1, 12, ConstByteView(reinterpret_cast<const uint8_t*>(words), n * 4), g_memory, &result) == GlStatus::NoContext);
  struct Seen { uint32_t w = 0, h = 0; uint8_t first[4] = {}; } seen;
  CHECK(service.swap(1, 0x100, 8, 8, true, [](void* c, uint64_t, ConstByteView rgba, uint32_t w, uint32_t h) {
    Seen& s = *static_cast<Seen*>(c);
    s.w = w; s.h = h;
    for (int i = 0; i < 4; ++i) s.first[i] = rgba[static_cast<uint64_t>(i)];
  }, &seen) == GlStatus::Ok);
  CHECK(seen.w == 8 && seen.first[0] == 255 && seen.first[1] == 0);
  uint8_t front[8 * 8 * 4];
  uint32_t w = 0, h = 0;
  CHECK(service.read_front(1, 0x100, ByteView(front, sizeof(front)), 32, &w, &h) == GlStatus::Ok);
  CHECK(front[0] == 0 && front[2] == 255);      // B, G, R, A
  // a surface that goes (eglDestroySurface) leaves the context drawing to it with none; its window is unknown afterwards
  SurfaceRequest gone = s;
  gone.window = 0x200;
  CHECK(service.make_current(1, 10, a, gone) == GlStatus::Ok);
  CHECK(service.destroy_surface(1, 0x200) == GlStatus::Ok);
  CHECK(service.destroy_surface(1, 0x200) == GlStatus::InvalidHandle);
  CHECK(service.read_front(1, 0x200, ByteView(), 0, &w, &h) == GlStatus::InvalidHandle);
  CHECK(service.execute(1, 10, ConstByteView(reinterpret_cast<const uint8_t*>(words), n * 4), g_memory, &result) == GlStatus::Ok);      // (current, no drawable)
  CHECK(service.read_front(1, 0x100, ByteView(), 0, &w, &h) == GlStatus::Ok && w == 8);      // (the other window is still there)
  // an ES context through the service: 3.0 whatever was asked
  ContextRequest es;
  es.es = true;
  es.major = 2;
  uint32_t e = 0;
  CHECK(service.create_context(1, es, &e) == GlStatus::Ok);
  CHECK(service.delete_context(1, e) == GlStatus::Ok);
  // a current context with state of its own takes another's objects and keeps its state
  uint32_t c = 0;
  r.share = 0;
  CHECK(service.create_context(1, r, &c) == GlStatus::Ok);
  CHECK(service.make_current(1, 10, c, s) == GlStatus::Ok);
  CHECK(service.share_objects(1, a, c) == GlStatus::Ok);
  CHECK(service.context_count(1) == 3);
  CHECK(service.delete_context(1, c) == GlStatus::Ok);
  CHECK(service.context_count(1) == 2);
  CHECK(service.delete_context(1, b) == GlStatus::Ok);
  CHECK(service.delete_context(1, b) == GlStatus::InvalidHandle);
  service.process_exited(1);
  CHECK(service.context_count(1) == 0);
}

// wglCopyContext: the state groups of glPushAttrib (enables, depth function, clear colour, ...) from one context to another; sources stay as they were.
static void test_copy_context_state() {
  ShareGroup group(g_alloc);
  ContextConfig cfg;
  GlApi source(g_alloc, group, cfg), target(g_alloc, group, cfg);
  g_stream.used = 0;
  g_api = &source;
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
  glListBase(123);
  glMatrixMode(GL_TEXTURE);
  glLoadIdentity();
  glScalef(2.0f, 3.0f, 4.0f);
  glMatrixMode(GL_MODELVIEW);
  glEnable(GL_VERTEX_PROGRAM_POINT_SIZE);
  glEnable(GL_VERTEX_PROGRAM_TWO_SIDE);
  glEnable(GL_MULTISAMPLE);
  glEnable(GL_SAMPLE_ALPHA_TO_ONE);
  glSampleCoverage(0.25f, GL_TRUE);
  const GLfloat map_points[6] = {0, 0, 0, 1, 2, 3};
  glMap1f(GL_MAP1_VERTEX_3, 0.0f, 1.0f, 3, 2, map_points);
  glFinish();      // (submits the commands to the source context)
  // only the enables: the target's depth test is on, its depth function is still its own
  target.copy_state_from(source, GL_ENABLE_BIT);
  g_api = &target;
  CHECK(glIsEnabled(GL_DEPTH_TEST) == 1);
  GLint func = 0;
  glGetIntegerv(GL_DEPTH_FUNC, &func);
  CHECK(func == GL_LESS);
  // all the groups: the depth function and the clear colour come over
  target.copy_state_from(source, 0x000FFFFF /* GL_ALL_ATTRIB_BITS */);
  func = 0;
  glGetIntegerv(GL_DEPTH_FUNC, &func);
  CHECK(func == GL_GREATER);
  GLfloat clear[4] = {};
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  CHECK(clear[0] == 0.25f && clear[1] == 0.5f && clear[2] == 0.75f && clear[3] == 1.0f);
  // list base, texture matrix, evaluator map and the enable caps come over too
  glGetIntegerv(GL_LIST_BASE, &func);
  CHECK(func == 123);
  glMatrixMode(GL_TEXTURE);
  GLfloat texture_matrix[16] = {};
  glGetFloatv(GL_TEXTURE_MATRIX, texture_matrix);
  glMatrixMode(GL_MODELVIEW);
  CHECK(texture_matrix[0] == 2.0f && texture_matrix[5] == 3.0f && texture_matrix[10] == 4.0f);
  GLfloat map_coeff[6] = {};
  glGetMapfv(GL_MAP1_VERTEX_3, GL_COEFF, map_coeff);
  CHECK(map_coeff[0] == 0.0f && map_coeff[3] == 1.0f && map_coeff[4] == 2.0f && map_coeff[5] == 3.0f);
  CHECK(glIsEnabled(GL_VERTEX_PROGRAM_POINT_SIZE) == 1 && glIsEnabled(GL_VERTEX_PROGRAM_TWO_SIDE) == 1 && glIsEnabled(GL_MULTISAMPLE) == 1 && glIsEnabled(GL_SAMPLE_ALPHA_TO_ONE) == 1);
  // the source is unchanged, and a copy to itself or with no groups changes nothing
  g_api = &source;
  func = 0;
  glGetIntegerv(GL_DEPTH_FUNC, &func);
  CHECK(func == GL_GREATER && glIsEnabled(GL_DEPTH_TEST) == 1);
  g_api = &target;
  glDepthFunc(GL_LEQUAL);
  target.copy_state_from(target, 0x000FFFFF /* GL_ALL_ATTRIB_BITS */);
  target.copy_state_from(source, 0);
  func = 0;
  glGetIntegerv(GL_DEPTH_FUNC, &func);
  CHECK(func == GL_LEQUAL);
  target.copy_state_from(source, GL_DEPTH_BUFFER_BIT);
  func = 0;
  glGetIntegerv(GL_DEPTH_FUNC, &func);
  CHECK(func == GL_GREATER);
  g_api = nullptr;
  g_stream.used = 0;
}

// A stream that makes no sense is stopped, not run off the end.
static void test_bad_streams() {
  Fixture f;
  g_memory.closed = true;
  uint32_t junk[32];
  uint32_t seed = 12345;
  for (int round = 0; round < 2000; ++round) {
    for (uint32_t& w : junk) { seed = seed * 1103515245u + 12345u; w = seed; }
    // keep the opcodes of commands that read memory out: only scalar commands may be tried blind
    const uint32_t n = 1 + seed % 32;
    g_api->execute(ConstByteView(reinterpret_cast<const uint8_t*>(junk), uint64_t{n} * 4 - (seed % 4)), g_memory);
  }
  // truncated real commands
  glClearColor(0, 1, 0, 1);
  const uint32_t len = g_stream.used;
  for (uint32_t cut = 0; cut < len * 4; ++cut) g_api->execute(ConstByteView(reinterpret_cast<const uint8_t*>(g_stream.words), cut), g_memory);
  g_stream.used = 0;
  g_memory.closed = false;
  glGetError();
  CHECK(true);
}

// What the library follows of a context's bindings to know whether a draw reads the program's memory (GlTrack, GlClient.h): only then may the draw wait in the
// stream, and its stream be handed to the worker.
static void test_draw_tracking() {
  g_track = GlTrack{};
  CHECK(gl_track_draw_waits(0) && !gl_track_draw_waits(1));      // a new context: no arrays set; no element array buffer
  // the element array buffer is the vertex array object's
  gl_track_bind_buffer(0x8893, 5);
  CHECK(gl_track_draw_waits(1));
  gl_track_bind_vao(7);
  CHECK(!gl_track_draw_waits(1));
  gl_track_bind_buffer(0x8893, 6);
  CHECK(gl_track_draw_waits(1));
  gl_track_bind_vao(0);
  CHECK(gl_track_draw_waits(1));
  gl_track_element(9, 4);      // glVertexArrayElementBuffer of an object that is not bound
  gl_track_bind_vao(9);
  CHECK(gl_track_draw_waits(1));
  gl_track_element(9, 0);
  CHECK(!gl_track_draw_waits(1));
  // a deleted buffer leaves the bound object's element array, not another object's
  gl_track_bind_vao(0);
  const uint32_t five[2] = {0, 5}, six = 6, seven = 7;
  gl_track_delete_buffers(2, five);
  CHECK(!gl_track_draw_waits(1));
  gl_track_delete_buffers(1, &six);
  gl_track_bind_vao(7);
  CHECK(gl_track_draw_waits(1));
  // a deleted vertex array object: the default one is bound, and the name made again has nothing
  gl_track_delete_vaos(1, &seven);
  CHECK(g_track.vao == 0 && !gl_track_draw_waits(1));
  gl_track_bind_vao(7);
  CHECK(!gl_track_draw_waits(1));
  gl_track_delete_buffers(-1, &six);
  gl_track_delete_buffers(1, nullptr);
  gl_track_delete_vaos(1, nullptr);
  // arrays: from a buffer they are no memory of the program's; an offset of 0 with no buffer reads nothing either; a pointer with no buffer is
  int place = 0;
  gl_track_bind_buffer(0x8892, 3);
  gl_track_pointer(&place);
  CHECK(gl_track_draw_waits(0) && g_track.array_buffer == 3);
  const uint32_t three = 3;
  gl_track_delete_buffers(1, &three);
  CHECK(g_track.array_buffer == 0);
  gl_track_pointer(nullptr);
  CHECK(gl_track_draw_waits(0));
  gl_track_pointer(&place);
  CHECK(!gl_track_draw_waits(0) && !gl_track_draw_waits(1));
  gl_track_bind_buffer(0x8892, 3);
  CHECK(!gl_track_draw_waits(0));      // (for good: the array may still be enabled)
  // a persistent mapping, and what else is not followed
  g_track = GlTrack{};
  gl_track_map(0x0002);
  CHECK(gl_track_draw_waits(0));
  gl_track_map(0x0042);
  CHECK(!gl_track_draw_waits(0) && g_track.unknown);
  // more vertex array objects than are kept: not followed from then on
  g_track = GlTrack{};
  for (uint32_t v = 1; v <= GLTRACK_VAOS; ++v) {
    gl_track_bind_vao(v);
    gl_track_bind_buffer(0x8893, 100 + v);
  }
  CHECK(!g_track.unknown && gl_track_draw_waits(1));
  gl_track_bind_vao(GLTRACK_VAOS + 1);
  gl_track_bind_buffer(0x8893, 0);      // (unbinding where nothing is kept needs no room)
  CHECK(!g_track.unknown && !gl_track_draw_waits(1));
  gl_track_bind_buffer(0x8893, 9);
  CHECK(g_track.unknown && !gl_track_draw_waits(0));
  g_track = GlTrack{};
}

// What the library answers itself so that the program need not wait for the kernel: the framebuffer bindings, the status of a framebuffer object it has
// seen set up, and mappings of buffers for writing. `g_submits` counts the streams sent: an answer of the library's own sends none.
// A core profile context binds no texture name that glGenTextures did not give: the binding stays, and the image that follows is the bound texture's.
static void test_status_in_a_core_profile() {
  Fixture f(true);
  GLuint fbo = 0, tex = 0;
  glGenFramebuffers(1, &fbo);
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  uint64_t before = g_submits;
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
  glBindTexture(GL_TEXTURE_2D, 777);      // (nobody's name: refused)
  CHECK(glGetError() == GL_INVALID_OPERATION);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);      // (the attached texture's)
  before = g_submits;
  CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
  GLint width = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
  CHECK(width == 8);
  CHECK(glGetError() == GL_NO_ERROR);
}

static void test_answers_without_the_kernel() {
  // ---- the bindings, and the status remembered
  {
    Fixture f;
    GLuint fbo = 0, tex = 0, other = 0, rb = 0;
    glGenFramebuffers(1, &fbo);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    GLint bound = -1;
    uint64_t before = g_submits;
    glGetIntegerv(0x8CA6 /* GL_FRAMEBUFFER_BINDING */, &bound);
    CHECK(bound == static_cast<GLint>(fbo) && g_submits == before);
    glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
    glGetIntegerv(0x8CAA /* GL_READ_FRAMEBUFFER_BINDING */, &bound);
    CHECK(bound == 0 && g_submits == before);
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == static_cast<GLint>(fbo));
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    // nothing attached: asked once, remembered
    const GLenum empty = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK(empty != GL_FRAMEBUFFER_COMPLETE && empty != 0);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == empty && g_submits == before);
    // another set-up is asked for again; the same set-up given again is not
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glViewport(0, 0, 16, 16);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
    // back to a set-up seen before: remembered too
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == empty && g_submits == before);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
    // another texture's image changes: the status stays remembered (the library follows which texture is bound where)
    glGenTextures(1, &other);
    glBindTexture(GL_TEXTURE_2D, other);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenerateMipmap(GL_TEXTURE_2D);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
    // the attached texture's image changes, bound on another unit: asked again
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
    // a name bound as another kind of texture is refused and leaves the binding: the image that follows is the attached texture's
    GLuint volume = 0;
    glGenTextures(1, &volume);
    glBindTexture(GL_TEXTURE_3D, volume);
    CHECK(glGetError() == GL_NO_ERROR);
    glBindTexture(GL_TEXTURE_2D, volume);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
    // ... and the volume's own image is nobody's attachment
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
    // a unit past the ones the library follows: it does not know the texture, and asks
    glActiveTexture(GL_TEXTURE0 + 40);
    if (glGetError() == GL_NO_ERROR) {
      glBindTexture(GL_TEXTURE_2D, other);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      before = g_submits;
      CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
    }
    glActiveTexture(GL_TEXTURE0);
    // a deleted texture's name given again is another texture: bound, defined, and the attached one's status stays
    glDeleteTextures(1, &volume);
    (void)glCheckFramebufferStatus(GL_FRAMEBUFFER);
    GLuint again = 0;
    glGenTextures(1, &again);
    glBindTexture(GL_TEXTURE_2D, again);
    CHECK(glGetError() == GL_NO_ERROR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
    glDeleteTextures(1, &again);
    glBindTexture(GL_TEXTURE_2D, other);
    // a way of binding the library does not follow: from then on every new image asks again
    glBindTextureUnit(5, other);
    (void)glGetError();
    (void)glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before + 1);
    // a renderbuffer of another size next to the texture, then given a size that fits... the draw buffers count as well
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
    const GLenum no_storage = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK(no_storage != GL_FRAMEBUFFER_COMPLETE);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 16, 16);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLenum none = GL_NONE, first = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &none);
    before = g_submits;
    const GLenum undrawn = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK(g_submits > before);
    glDrawBuffers(1, &first);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits == before);
    (void)undrawn;
    // a deleted texture leaves the bound object: the set-up is another one (with the depth renderbuffer gone too, nothing is attached)
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    glDeleteTextures(1, &tex);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == empty);
    // the default framebuffer is always asked
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    before = g_submits;
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && g_submits > before);
    // a deleted framebuffer object that is bound leaves the default one bound
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glDeleteFramebuffers(1, &fbo);
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == 0);
    glGetIntegerv(0x8CA6, &bound);
    glDeleteTextures(1, &other);
    glDeleteRenderbuffers(1, &rb);
    CHECK(glGetError() == GL_NO_ERROR);
  }
  // ---- glBindFramebuffer takes only names that were made (in every profile, as Windows' drivers have it); glBindFramebufferEXT makes the object
  {
    Fixture f;
    GLint bound = -1;
    glBindFramebuffer(GL_FRAMEBUFFER, 5);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    uint64_t before = g_submits;
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == 0 && g_submits == before);
    glBindFramebufferEXT(GL_FRAMEBUFFER, 5);
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == 5 && glGetError() == GL_NO_ERROR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 5);      // (the object is there now)
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == 5 && glGetError() == GL_NO_ERROR);
    g_track.unknown = 1;      // (the kernel's own answer is the same)
    bound = -1;
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == 5);
    g_track.unknown = 0;
    const GLuint five = 5;
    glDeleteFramebuffers(1, &five);
    glBindFramebuffer(GL_FRAMEBUFFER, 5);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == 0);
  }
  // ---- a core profile context: the same, and the library's answer says so
  {
    Fixture f(true);
    g_track.strict_names = 1;
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo + 77);
    GLint bound = -1;
    const uint64_t before = g_submits;
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == static_cast<GLint>(fbo) && g_submits == before);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    // (the kernel's own answer is the same)
    g_track.unknown = 1;
    bound = -1;
    glGetIntegerv(0x8CA6, &bound);
    CHECK(bound == static_cast<GLint>(fbo));
    glDeleteFramebuffers(1, &fbo);
  }
  // ---- a buffer mapped for writing
  {
    Fixture f;
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    uint8_t first[64];
    for (int i = 0; i < 64; ++i) first[i] = static_cast<uint8_t>(i);
    glBufferData(GL_ARRAY_BUFFER, 64, first, GL_DYNAMIC_DRAW);
    // the first mapping asks for the size and the bytes; the bytes not written stay what the buffer held
    uint8_t* p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 16, 16, 0x0002 | 0x0020 /* WRITE | UNSYNCHRONIZED */));
    CHECK(p != nullptr && p[0] == 16 && p[15] == 31);
    GLint value = 0;
    glGetBufferParameteriv(GL_ARRAY_BUFFER, 0x88BC /* GL_BUFFER_MAPPED */, &value);
    CHECK(value == 1);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, 0x9121 /* GL_BUFFER_MAP_OFFSET */, &value);
    CHECK(value == 16);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, 0x9120 /* GL_BUFFER_MAP_LENGTH */, &value);
    CHECK(value == 16);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, 0x911F /* GL_BUFFER_ACCESS_FLAGS */, &value);
    CHECK(value == 0x0022);
    void* pointer = nullptr;
    glGetBufferPointerv(GL_ARRAY_BUFFER, 0x88BD /* GL_BUFFER_MAP_POINTER */, &pointer);
    CHECK(pointer == p);
    if (p) { p[0] = 200; p[1] = 201; }
    uint64_t before = g_submits;
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE && g_submits == before);      // (the written range waits in the stream)
    glGetBufferParameteriv(GL_ARRAY_BUFFER, 0x88BC, &value);
    CHECK(value == 0);
    uint8_t now[64] = {};
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, 64, now);
    CHECK(now[15] == 15 && now[16] == 200 && now[17] == 201 && now[18] == 18 && now[31] == 31 && now[32] == 32);
    // the next mapping asks the kernel nothing at all
    before = g_submits;
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 64, 0x0002));
    CHECK(p != nullptr && g_submits == before && p[16] == 200 && p[63] == 63);
    if (p) p[63] = 99;
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE && g_submits == before);
    // glBufferSubData in between is in the copy too
    const uint8_t patch[4] = {7, 7, 7, 7};
    glBufferSubData(GL_ARRAY_BUFFER, 40, 4, patch);
    p = static_cast<uint8_t*>(glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY));
    CHECK(p != nullptr && p[40] == 7 && p[43] == 7 && p[44] == 44 && p[63] == 99);
    if (p) p[44] = 45;
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, 64, now);
    CHECK(now[40] == 7 && now[44] == 45 && now[63] == 99 && now[0] == 0);
    // a mapping that gives the whole buffer up (INVALIDATE_BUFFER): what is written is the buffer's
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 8, 8, 0x0002 | 0x0008));
    CHECK(p != nullptr);
    if (p) for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(100 + i);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    glGetBufferSubData(GL_ARRAY_BUFFER, 8, 8, now);
    CHECK(now[0] == 100 && now[7] == 107);
    // a range past the buffer, a length of 0: OpenGL's errors, from the kernel
    CHECK(glMapBufferRange(GL_ARRAY_BUFFER, 60, 8, 0x0002) == nullptr && glGetError() == GL_INVALID_VALUE);
    CHECK(glMapBufferRange(GL_ARRAY_BUFFER, 0, 0, 0x0002) == nullptr && glGetError() == GL_INVALID_OPERATION);
    // a mapping for reading is the kernel's; what is written through it the copy learns of the next time
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 64, 0x0001 | 0x0002));
    CHECK(p != nullptr && p[44] == 45);
    if (p) p[1] = 111;
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 4, 0x0002));
    CHECK(p != nullptr && p[1] == 111);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    // glBufferData makes another buffer of it: another size, other bytes
    uint8_t second[16];
    for (int i = 0; i < 16; ++i) second[i] = static_cast<uint8_t>(0xA0 + i);
    glBufferData(GL_ARRAY_BUFFER, 16, second, GL_DYNAMIC_DRAW);
    CHECK(glMapBufferRange(GL_ARRAY_BUFFER, 0, 64, 0x0002) == nullptr && glGetError() == GL_INVALID_VALUE);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 16, 0x0002));
    CHECK(p != nullptr && p[0] == 0xA0 && p[15] == 0xAF);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    // new storage each frame, then a mapping to fill it (what a program does so the device need not wait for the draws of the old): the size and the bytes
    // are the ones glBufferData gave, and the kernel is asked nothing
    uint8_t third[32];
    for (int i = 0; i < 32; ++i) third[i] = static_cast<uint8_t>(0x40 + i);
    glBufferData(GL_ARRAY_BUFFER, 32, third, GL_STREAM_DRAW);
    before = g_submits;
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 8, 8, 0x0002));
    CHECK(p != nullptr && p[0] == 0x48 && g_submits == before);
    if (p) for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(200 + i);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE && g_submits == before);
    uint8_t held[32] = {};
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, 32, held);
    CHECK(held[0] == 0x40 && held[7] == 0x47 && held[8] == 200 && held[15] == 207 && held[16] == 0x50 && held[31] == 0x5F);
    glBufferData(GL_ARRAY_BUFFER, 48, nullptr, GL_STREAM_DRAW);      // (no bytes: the buffer's are undefined, the mapping is the size's)
    before = g_submits;
    CHECK(glMapBufferRange(GL_ARRAY_BUFFER, 40, 16, 0x0002) == nullptr && glGetError() == GL_INVALID_VALUE);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 48, 0x0002 | 0x0004 /* INVALIDATE_RANGE */));
    CHECK(p != nullptr);
    if (p) for (int i = 0; i < 48; ++i) p[i] = static_cast<uint8_t>(i);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    GLint size = 0;
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &size);
    glGetBufferSubData(GL_ARRAY_BUFFER, 16, 16, held);
    CHECK(size == 48 && held[0] == 16 && held[15] == 31);
    // a glBufferData OpenGL refuses leaves the buffer as it was: the library does not take the size from it
    glBufferData(GL_ARRAY_BUFFER, 8, third, 0x1234);
    CHECK(glGetError() == GL_INVALID_ENUM);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 40, 8, 0x0002));
    CHECK(p != nullptr && p[0] == 40);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    glBufferData(GL_ARRAY_BUFFER, -1, third, GL_STREAM_DRAW);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &size);
    CHECK(size == 48);
    glBufferData(GL_ARRAY_BUFFER, 16, second, GL_DYNAMIC_DRAW);
    // the element array buffer is the vertex array object's
    GLuint indices = 0;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 8, nullptr, GL_DYNAMIC_DRAW);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, 8, 0x0002 | 0x0008));
    CHECK(p != nullptr);
    if (p) for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(i * 3);
    CHECK(glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER) == GL_TRUE);
    glGetBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, 8, now);
    CHECK(now[7] == 21);
    // a buffer bound where OpenGL writes by itself is never copied: its mappings are the kernel's
    glBindBuffer(0x88EB /* GL_PIXEL_PACK_BUFFER */, buffer);
    glBindBuffer(0x88EB, 0);
    before = g_submits;
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 16, 0x0002));
    CHECK(p != nullptr && g_submits > before);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE && g_submits > before + 1);
    // a buffer whose storage glBufferStorage fixed refuses glBufferData and keeps its size: the library does not take the new one
    GLuint fixed = 0;
    glGenBuffers(1, &fixed);
    glBindBuffer(GL_ARRAY_BUFFER, fixed);
    glBufferStorage(GL_ARRAY_BUFFER, 24, nullptr, 0x0002 | 0x0100 /* MAP_WRITE | DYNAMIC_STORAGE */);
    CHECK(glGetError() == GL_NO_ERROR);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 24, 0x0002));
    CHECK(p != nullptr);
    if (p) for (int i = 0; i < 24; ++i) p[i] = static_cast<uint8_t>(100 + i);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    glBufferData(GL_ARRAY_BUFFER, 64, nullptr, GL_STREAM_DRAW);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(glMapBufferRange(GL_ARRAY_BUFFER, 32, 8, 0x0002) == nullptr && glGetError() == GL_INVALID_VALUE);
    p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, 16, 8, 0x0002));
    CHECK(p != nullptr && p[0] == 116 && p[7] == 123);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    glDeleteBuffers(1, &fixed);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    // a deleted buffer's copy goes with it
    glDeleteBuffers(1, &buffer);
    glDeleteBuffers(1, &indices);
    CHECK(g_client_blocks == 0 && glGetError() == GL_NO_ERROR);
  }
  g_track = GlTrack{};
}

int main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "--transform-feedback") == 0) {
    test_transform_feedback_stages();      // (also runs without TCOS_TEST_GL_CPU_REFERENCE: production transform feedback)
    printf("opengl transform feedback: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
  }
  test_answers_without_the_kernel();
  test_status_in_a_core_profile();
  test_draw_tracking();
  test_strings_and_errors();
  test_clear_and_immediate();
  test_polygon_and_modes();
  test_depth_and_blend();
  test_lighting();
  test_textures();
  test_compressed_anisotropy_multisample();
  test_arrays();
  test_display_lists();
  test_pixels();
  test_state_stacks_and_get();
  test_selection_and_feedback();
  test_glsl_program();
  test_sixteen_texture_units();
  test_gl3_commands();
  test_gl33_packed_and_queries();
  test_desktop_glsl();
  test_several_shaders_per_stage();
  test_geometry_and_tessellation();
  test_clip_distances();
  test_transform_feedback_stages();
  test_compat_stage_varyings();
  test_primitive_id_and_lengths();
  test_primitive_id_on_the_device();
  test_program_resources();
  test_layered_rendering();
  test_buffer_textures_and_fragment_layer();
  test_hardware_path();
  test_adapter_reporting();
  test_texture_changes_reach_the_device();
  test_byte_pixels();
  test_framebuffer_object();
  test_evaluator();
  test_core_profile();
  test_es_context();
  test_join_group();
  test_service();
  test_copy_context_state();
  test_bad_streams();
  printf("opengl: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
