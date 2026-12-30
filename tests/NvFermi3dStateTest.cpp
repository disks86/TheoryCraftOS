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

// The draw state of the Fermi 3D class (NvFermi3dState): every stream checked method by method, address and value worked out by hand
// from NVC0Fermi.Methods3D.md (the method addresses, field positions and named values written out here as numbers, not taken from
// the generated header), then every refusal (field limits, alignment, the 40-bit space, ranges, named values) and every short output.
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermi3dState.hpp"

using namespace hardware::nv_fermi;

namespace {

constexpr uint32_t kMax = 512;
NvFermiPushMethod g_out[kMax];
ArrayView<NvFermiPushMethod> all() { return ArrayView<NvFermiPushMethod>(g_out, kMax); }
ArrayView<NvFermiPushMethod> first(uint32_t n) { return ArrayView<NvFermiPushMethod>(g_out, n); }

bool is(uint32_t i, uint32_t method, uint32_t value) {
  const bool ok = g_out[i].method == method && g_out[i].value == value && g_out[i].subchannel == 0;
  if (!ok) printf("  method %u: 0x%04x = 0x%08x (expected 0x%04x = 0x%08x)\n", i, g_out[i].method, g_out[i].value, method, value);
  return ok;
}

NvFermi3dFramebuffer one_target() {
  NvFermi3dFramebuffer fb;
  fb.color_count = 1;
  fb.color[0].address = 0x12'3456'7a00ull;   // a GOB multiple
  fb.color[0].width = 640;
  fb.color[0].height = 480;
  fb.color[0].format = 0xcf;                  // A8R8G8B8
  fb.color[0].block_height_log2 = 4;
  fb.clip_width = 640;
  fb.clip_height = 480;
  return fb;
}

void test_framebuffer() {
  uint32_t n = 0;
  NvFermi3dFramebuffer fb = one_target();
  CHECK(nvf_3d_framebuffer_methods(fb, all(), &n) == NvFermiStatus::Ok);
  CHECK(n == 13 && nvf_3d_framebuffer_count(fb) == 13);
  CHECK(is(0, 0x0800, 0x12));          // SET_COLOR_TARGET_A: OFFSET_UPPER
  CHECK(is(1, 0x0804, 0x34567a00));
  CHECK(is(2, 0x0808, 640));
  CHECK(is(3, 0x080c, 480));
  CHECK(is(4, 0x0810, 0xcf));
  CHECK(is(5, 0x0814, 0x40));          // BLOCK_HEIGHT SIXTEEN_GOBS (4) << 4, BLOCKLINEAR, ARRAY_SIZE
  CHECK(is(6, 0x0818, 1));
  CHECK(is(7, 0x081c, 0));
  CHECK(is(8, 0x0820, 0));
  CHECK(is(9, 0x121c, 1));             // SET_CT_SELECT: one target, target 0 = 0
  CHECK(is(10, 0x1538, 0));            // SET_ZT_SELECT: none
  CHECK(is(11, 0x0ff4, 640u << 16));   // SET_SURFACE_CLIP_HORIZONTAL: X 0, WIDTH
  CHECK(is(12, 0x0ff8, 480u << 16));

  // Three targets (the second pitch), with depth.
  fb.color_count = 3;
  fb.color[1] = fb.color[0];
  fb.color[1].address = 0x4000'0001ull;      // pitch targets need no GOB alignment
  fb.color[1].pitch = true;
  fb.color[1].width = 2560;                  // the pitch in bytes
  fb.color[1].format = 0xd5;                 // A8B8G8R8
  fb.color[2] = fb.color[0];
  fb.color[2].address = 0x5000'0200ull;
  fb.color[2].block_height_log2 = 0;
  fb.depth_enable = true;
  fb.depth.address = 0xab'0000'0000ull;
  fb.depth.width = 640;
  fb.depth.height = 480;
  fb.depth.format = 0x0a;                    // ZF32
  fb.depth.block_height_log2 = 3;
  CHECK(nvf_3d_framebuffer_methods(fb, all(), &n) == NvFermiStatus::Ok);
  CHECK(n == 3 * 9 + 1 + 8 + 1 + 2 && nvf_3d_framebuffer_count(fb) == n);
  CHECK(is(9, 0x0840, 0x00));          // target 1 at 0x0800 + 0x40
  CHECK(is(10, 0x0844, 0x40000001));
  CHECK(is(11, 0x0848, 2560));
  CHECK(is(13, 0x0850, 0xd5));
  CHECK(is(14, 0x0854, 0x1000));       // LAYOUT PITCH (bit 12), block height 0
  CHECK(is(18, 0x0880, 0x00));         // target 2
  CHECK(is(23, 0x0894, 0x0000));       // ONE_GOB, BLOCKLINEAR
  // SET_CT_SELECT: count 3, target 1 = 1 (bits 9:7), target 2 = 2 (bits 12:10).
  CHECK(is(27, 0x121c, 3u | (1u << 7) | (2u << 10)));
  CHECK(is(28, 0x0fe0, 0xab));         // SET_ZT_A
  CHECK(is(29, 0x0fe4, 0));
  CHECK(is(30, 0x0fe8, 0x0a));
  CHECK(is(31, 0x0fec, 0x30));         // BLOCK_SIZE: height EIGHT_GOBS
  CHECK(is(32, 0x0ff0, 0));
  CHECK(is(33, 0x1228, 640));
  CHECK(is(34, 0x122c, 480));
  CHECK(is(35, 0x1230, 1u | (1u << 16)));   // THIRD_DIMENSION 1, ARRAY_SIZE_IS_ONE
  CHECK(is(36, 0x1538, 1));
  // Eight targets: SET_CT_SELECT holds the identity.
  NvFermi3dFramebuffer eight = one_target();
  eight.color_count = 8;
  for (uint32_t i = 1; i < 8; ++i) eight.color[i] = eight.color[0];
  CHECK(nvf_3d_framebuffer_methods(eight, all(), &n) == NvFermiStatus::Ok);
  uint32_t identity = 8;
  for (uint32_t i = 0; i < 8; ++i) identity |= i << (4 + 3 * i);
  CHECK(is(72, 0x121c, identity));
  // No colour target, depth only.
  NvFermi3dFramebuffer depth_only = fb;
  depth_only.color_count = 0;
  CHECK(nvf_3d_framebuffer_methods(depth_only, all(), &n) == NvFermiStatus::Ok);
  CHECK(n == 1 + 8 + 1 + 2 && is(0, 0x121c, 0));

  // Refusals.
  const auto refused = [&](const NvFermi3dFramebuffer& f) {
    return nvf_3d_framebuffer_methods(f, all(), &n) == NvFermiStatus::BadArgument && nvf_3d_framebuffer_count(f) == 0;
  };
  NvFermi3dFramebuffer bad = one_target();
  bad.color_count = 9;
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].address += 0x100;   // not a GOB multiple
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].address = 1ull << 40;
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].format = 0;         // DISABLED
  CHECK(refused(bad));
  bad.color[0].format = 0xd3;      // not a named value
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].width = 0;
  CHECK(refused(bad));
  bad.color[0].width = kNvf3dMaxDimension + 1;
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].height = kNvf3dMaxDimension + 1;
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].block_height_log2 = 6;
  CHECK(refused(bad));
  bad = one_target();
  bad.color[0].pitch = true;
  bad.color[0].address = (1ull << 40) - 1000;   // 640 * 480 bytes do not fit below 2^40
  CHECK(refused(bad));
  bad = one_target();
  bad.clip_width = 0;
  CHECK(refused(bad));
  bad.clip_width = kNvf3dMaxDimension + 1;
  CHECK(refused(bad));
  bad = fb;
  bad.depth.format = 0x11;
  CHECK(refused(bad));
  bad = fb;
  bad.depth.address = 0x100;
  CHECK(refused(bad));
  bad = fb;
  bad.depth.width = 0;
  CHECK(refused(bad));
  bad = fb;
  bad.depth.block_height_log2 = 7;
  CHECK(refused(bad));
  CHECK(nvf_3d_framebuffer_methods(one_target(), all(), nullptr) == NvFermiStatus::BadArgument);
  // Short output: NoSpace, count unchanged.
  n = 77;
  CHECK(nvf_3d_framebuffer_methods(one_target(), first(12), &n) == NvFermiStatus::NoSpace && n == 77);
  CHECK(nvf_3d_framebuffer_methods(one_target(), first(13), &n) == NvFermiStatus::Ok && n == 13);
}

void test_viewport_scissor_clear() {
  uint32_t n = 0;
  NvFermi3dViewport v;
  v.scale[0] = 0x43a00000;   // 320.0
  v.scale[1] = 0x43700000;   // 240.0
  v.scale[2] = 0x3f800000;
  v.offset[0] = 0x43a00000;
  v.offset[1] = 0x43700000;
  v.offset[2] = 0;
  v.x = 8;
  v.y = 4;
  v.width = 640;
  v.height = 480;
  CHECK(nvf_3d_viewport_methods(3, v, all(), &n) == NvFermiStatus::Ok && n == 10);
  CHECK(is(0, 0x0a60, 0x43a00000));    // 0x0a00 + 3 * 0x20
  CHECK(is(1, 0x0a64, 0x43700000));
  CHECK(is(2, 0x0a68, 0x3f800000));
  CHECK(is(3, 0x0a6c, 0x43a00000));
  CHECK(is(4, 0x0a70, 0x43700000));
  CHECK(is(5, 0x0a74, 0));
  CHECK(is(6, 0x0c30, 8u | (640u << 16)));   // 0x0c00 + 3 * 0x10
  CHECK(is(7, 0x0c34, 4u | (480u << 16)));
  CHECK(is(8, 0x0c38, 0));
  CHECK(is(9, 0x0c3c, 0x3f800000));
  CHECK(nvf_3d_viewport_methods(16, v, all(), &n) == NvFermiStatus::BadArgument);
  NvFermi3dViewport wide = v;
  wide.x = 16000;
  wide.width = 385;   // 16385
  CHECK(nvf_3d_viewport_methods(0, wide, all(), &n) == NvFermiStatus::BadArgument);
  wide.width = 384;
  CHECK(nvf_3d_viewport_methods(0, wide, all(), &n) == NvFermiStatus::Ok);
  wide.y = kNvf3dMaxDimension;
  CHECK(nvf_3d_viewport_methods(0, wide, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_viewport_methods(0, v, first(9), &n) == NvFermiStatus::NoSpace);
  CHECK(nvf_3d_viewport_methods(0, v, all(), nullptr) == NvFermiStatus::BadArgument);

  CHECK(nvf_3d_scissor_methods(15, true, 10, 20, 30, 40, all(), &n) == NvFermiStatus::Ok && n == 3);
  CHECK(is(0, 0x0ef0, 1));             // 0x0e00 + 15 * 0x10
  CHECK(is(1, 0x0ef4, 10u | (20u << 16)));
  CHECK(is(2, 0x0ef8, 30u | (40u << 16)));
  CHECK(nvf_3d_scissor_methods(0, false, 0, 16384, 0, 16384, all(), &n) == NvFermiStatus::Ok && is(0, 0x0e00, 0));
  CHECK(nvf_3d_scissor_methods(0, true, 21, 20, 0, 1, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_scissor_methods(0, true, 0, 1, 2, 1, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_scissor_methods(0, true, 0, 16385, 0, 1, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_scissor_methods(16, true, 0, 1, 0, 1, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_scissor_methods(0, true, 0, 1, 0, 1, first(2), &n) == NvFermiStatus::NoSpace);

  NvFermi3dClear c;
  c.color_mask = 0xf;
  c.color[0] = 0x3f800000;
  c.color[3] = 0x3f000000;
  c.depth = true;
  c.depth_value = 0x3f800000;
  c.target = 2;
  CHECK(nvf_3d_clear_methods(c, all(), &n) == NvFermiStatus::Ok && n == 6);
  CHECK(is(0, 0x0d80, 0x3f800000) && is(1, 0x0d84, 0) && is(2, 0x0d88, 0) && is(3, 0x0d8c, 0x3f000000));
  CHECK(is(4, 0x0d90, 0x3f800000));
  CHECK(is(5, 0x19d0, 1u | 0x3cu | (2u << 6)));   // CLEAR_SURFACE: Z, R G B A, MRT_SELECT 2
  NvFermi3dClear only_g;
  only_g.color_mask = 0x2;
  CHECK(nvf_3d_clear_methods(only_g, all(), &n) == NvFermiStatus::Ok && n == 5 && is(4, 0x19d0, 0x8));
  NvFermi3dClear only_depth;
  only_depth.depth = true;
  CHECK(nvf_3d_clear_methods(only_depth, all(), &n) == NvFermiStatus::Ok && n == 2 && is(0, 0x0d90, 0) && is(1, 0x19d0, 1));
  CHECK(nvf_3d_clear_methods(NvFermi3dClear{}, all(), &n) == NvFermiStatus::BadArgument);
  NvFermi3dClear bad = c;
  bad.color_mask = 0x10;
  CHECK(nvf_3d_clear_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = c;
  bad.target = 8;
  CHECK(nvf_3d_clear_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_clear_methods(c, first(5), &n) == NvFermiStatus::NoSpace);
}

void test_constants() {
  uint32_t n = 0;
  CHECK(nvf_3d_constant_buffer_methods(4, 1, 0x01'0000'0100ull, 0x1000, all(), &n) == NvFermiStatus::Ok && n == 4);
  CHECK(is(0, 0x2380, 0x1000));
  CHECK(is(1, 0x2384, 0x01));
  CHECK(is(2, 0x2388, 0x100));
  CHECK(is(3, 0x2490, 1u | (1u << 4)));   // BIND_GROUP_CONSTANT_BUFFER(4) at 0x2410 + 4 * 0x20: VALID, SHADER_SLOT 1
  CHECK(nvf_3d_constant_buffer_methods(0, 31, 0x100, 0x10000, all(), &n) == NvFermiStatus::Ok && is(0, 0x2380, 0x10000) &&
        is(3, 0x2410, 1u | (31u << 4)));
  // Unbinding: one method, VALID clear.
  CHECK(nvf_3d_constant_buffer_methods(2, 3, 0, 0, all(), &n) == NvFermiStatus::Ok && n == 1 && is(0, 0x2450, 3u << 4));
  CHECK(nvf_3d_constant_buffer_methods(5, 0, 0x100, 0x100, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_buffer_methods(0, 32, 0x100, 0x100, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_buffer_methods(0, 0, 0x180, 0x100, all(), &n) == NvFermiStatus::BadArgument);    // address not 256-aligned
  CHECK(nvf_3d_constant_buffer_methods(0, 0, 0x100, 0x180, all(), &n) == NvFermiStatus::BadArgument);    // size not a 256 multiple
  CHECK(nvf_3d_constant_buffer_methods(0, 0, 0x100, 0x10100, all(), &n) == NvFermiStatus::BadArgument);  // above 64 KiB
  CHECK(nvf_3d_constant_buffer_methods(0, 0, 0x100, 0, all(), &n) == NvFermiStatus::BadArgument);        // empty, not an unbind
  CHECK(nvf_3d_constant_buffer_methods(0, 0, (1ull << 40) - 0x100, 0x200, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_buffer_methods(0, 0, 0x100, 0x100, first(3), &n) == NvFermiStatus::NoSpace);

  const uint32_t words[] = {0x11, 0x22, 0x33, 0x44, 0x55};
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0x40, ArrayView<const uint32_t>(words, 5), all(), &n) == NvFermiStatus::Ok);
  CHECK(n == 3 + 1 + 5);
  CHECK(is(0, 0x2380, 0x100) && is(1, 0x2384, 0) && is(2, 0x2388, 0x2000));
  CHECK(is(3, 0x238c, 0x40));
  for (uint32_t i = 0; i < 5; ++i) CHECK(is(4 + i, 0x2390, words[i]));
  // The last word of the buffer fits; one past does not.
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0xfc, ArrayView<const uint32_t>(words, 1), all(), &n) == NvFermiStatus::Ok);
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0xfc, ArrayView<const uint32_t>(words, 2), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0x100, ArrayView<const uint32_t>(words, 1), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0x42, ArrayView<const uint32_t>(words, 1), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0, ArrayView<const uint32_t>(), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_load_methods(0x2010, 0x100, 0, ArrayView<const uint32_t>(words, 1), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_constant_load_methods(0x2000, 0x100, 0, ArrayView<const uint32_t>(words, 5), first(8), &n) == NvFermiStatus::NoSpace);
}

void test_vertex_input() {
  uint32_t n = 0;
  NvFermi3dVertexStream s;
  s.index = 2;
  s.enable = true;
  s.address = 0x03'0000'1000ull;
  s.limit = 0x03'0000'1fffull;
  s.stride = 32;
  CHECK(nvf_3d_vertex_stream_methods(s, all(), &n) == NvFermiStatus::Ok && n == 7);
  CHECK(is(0, 0x1c20, 32u | (1u << 12)));   // SET_VERTEX_STREAM_A_FORMAT(2): 0x1c00 + 2 * 0x10, STRIDE, ENABLE
  CHECK(is(1, 0x1c24, 0x03));
  CHECK(is(2, 0x1c28, 0x1000));
  CHECK(is(3, 0x1c2c, 0));                  // FREQUENCY
  CHECK(is(4, 0x1f10, 0x03));               // SET_VERTEX_STREAM_LIMIT_A_A(2): 0x1f00 + 2 * 8
  CHECK(is(5, 0x1f14, 0x1fff));
  CHECK(is(6, 0x1888, 0));                  // SET_VERTEX_STREAM_INSTANCE_A(2): 0x1880 + 2 * 4
  NvFermi3dVertexStream inst = s;
  inst.instanced = true;
  inst.divisor = 3;
  CHECK(nvf_3d_vertex_stream_methods(inst, all(), &n) == NvFermiStatus::Ok && is(3, 0x1c2c, 3) && is(6, 0x1888, 1));
  NvFermi3dVertexStream off;
  off.index = 31;
  CHECK(nvf_3d_vertex_stream_methods(off, all(), &n) == NvFermiStatus::Ok && n == 2 && is(0, 0x1df0, 0) && is(1, 0x18fc, 0));
  NvFermi3dVertexStream bad = s;
  bad.index = 32;
  CHECK(nvf_3d_vertex_stream_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = s;
  bad.stride = 0x1000;
  CHECK(nvf_3d_vertex_stream_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = s;
  bad.limit = s.address - 1;
  CHECK(nvf_3d_vertex_stream_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = s;
  bad.limit = 1ull << 40;
  CHECK(nvf_3d_vertex_stream_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = s;
  bad.divisor = 2;   // a divisor without instancing
  CHECK(nvf_3d_vertex_stream_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_vertex_stream_methods(s, first(6), &n) == NvFermiStatus::NoSpace);

  NvFermi3dVertexAttribute a[3];
  a[0].active = true;
  a[0].stream = 2;
  a[0].offset = 12;
  a[0].widths = 0x2;   // R32_G32_B32
  a[0].type = 0x7;     // NUM_FLOAT
  a[2].active = true;
  a[2].stream = 31;
  a[2].offset = 0x3fff;
  a[2].widths = 0x2f;  // A8B8G8R8
  a[2].type = 0x2;     // NUM_UNORM
  a[2].swap_r_b = true;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(a, 3), all(), &n) == NvFermiStatus::Ok && n == 3);
  CHECK(is(0, 0x1160, 2u | (12u << 7) | (0x2u << 21) | (0x7u << 27)));
  CHECK(is(1, 0x1164, (1u << 6) | (0x1u << 21) | (0x7u << 27)));   // INACTIVE, R32_G32_B32_A32 float
  CHECK(is(2, 0x1168, 31u | (0x3fffu << 7) | (0x2fu << 21) | (0x2u << 27) | (1u << 31)));
  NvFermi3dVertexAttribute b = a[0];
  b.offset = 0x4000;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(&b, 1), all(), &n) == NvFermiStatus::BadArgument);
  b = a[0];
  b.stream = 32;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(&b, 1), all(), &n) == NvFermiStatus::BadArgument);
  b = a[0];
  b.widths = 0x3f;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(&b, 1), all(), &n) == NvFermiStatus::BadArgument);
  b = a[0];
  b.type = 0;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(&b, 1), all(), &n) == NvFermiStatus::BadArgument);
  b.type = 8;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(&b, 1), all(), &n) == NvFermiStatus::BadArgument);
  // An inactive attribute is not checked.
  b.active = false;
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(&b, 1), all(), &n) == NvFermiStatus::Ok);
  NvFermi3dVertexAttribute many[33];
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(many, 33), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(many, 32), all(), &n) == NvFermiStatus::Ok && n == 32 &&
        is(31, 0x11dc, (1u << 6) | (0x1u << 21) | (0x7u << 27)));
  CHECK(nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(a, 3), first(2), &n) == NvFermiStatus::NoSpace);
}

void test_blend_depth_cull() {
  uint32_t n = 0;
  NvFermi3dBlend b;
  b.enable_mask = 0x05;
  b.color_op = NvFermiBlendOp::Add;
  b.color_src = NvFermiBlendFactor::SrcAlpha;
  b.color_dst = NvFermiBlendFactor::OneMinusSrcAlpha;
  b.alpha_op = NvFermiBlendOp::Max;
  b.alpha_src = NvFermiBlendFactor::One;
  b.alpha_dst = NvFermiBlendFactor::OneMinusSrc1Alpha;
  b.constant[0] = 0x3f800000;
  b.constant[3] = 0x3e800000;
  CHECK(nvf_3d_blend_methods(b, all(), &n) == NvFermiStatus::Ok && n == 20);
  CHECK(is(0, 0x12e4, 0));       // one state for all targets
  CHECK(is(1, 0x133c, 1));       // SEPARATE_FOR_ALPHA
  CHECK(is(2, 0x1340, 0x8006));  // OGL_FUNC_ADD
  CHECK(is(3, 0x1344, 0x4302));  // OGL_SRC_ALPHA
  CHECK(is(4, 0x1348, 0x4303));
  CHECK(is(5, 0x134c, 0x8008));  // OGL_MAX
  CHECK(is(6, 0x1350, 0x4001));
  CHECK(is(7, 0x1358, 0xc903));  // OGL_INVSRC1ALPHA
  CHECK(is(8, 0x131c, 0x3f800000) && is(9, 0x1320, 0) && is(10, 0x1324, 0) && is(11, 0x1328, 0x3e800000));
  CHECK(is(12, 0x1360, 1) && is(13, 0x1364, 0) && is(14, 0x1368, 1) && is(19, 0x137c, 0));
  // Every factor and operation has its OGL value.
  constexpr uint32_t kFactors[] = {0x4000, 0x4001, 0x4300, 0x4301, 0x4302, 0x4303, 0x4304, 0x4305, 0x4306, 0x4307,
                                   0x4308, 0xc001, 0xc002, 0xc003, 0xc004, 0xc900, 0xc901, 0xc902, 0xc903};
  for (uint32_t i = 0; i < kNvfBlendFactors; ++i) CHECK(nvf_blend_factor_value(static_cast<NvFermiBlendFactor>(i)) == kFactors[i]);
  constexpr uint32_t kOps[] = {0x8006, 0x800a, 0x800b, 0x8007, 0x8008};
  for (uint32_t i = 0; i < kNvfBlendOps; ++i) CHECK(nvf_blend_op_value(static_cast<NvFermiBlendOp>(i)) == kOps[i]);
  CHECK(nvf_blend_factor_value(static_cast<NvFermiBlendFactor>(19)) == 0 && nvf_blend_op_value(static_cast<NvFermiBlendOp>(5)) == 0);
  NvFermi3dBlend bad = b;
  bad.enable_mask = 0x100;
  CHECK(nvf_3d_blend_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = b;
  bad.alpha_op = static_cast<NvFermiBlendOp>(5);
  CHECK(nvf_3d_blend_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = b;
  bad.color_dst = static_cast<NvFermiBlendFactor>(19);
  CHECK(nvf_3d_blend_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_blend_methods(b, first(19), &n) == NvFermiStatus::NoSpace);

  CHECK(nvf_3d_depth_methods(true, false, NvFermiCompare::LessEqual, all(), &n) == NvFermiStatus::Ok && n == 3);
  CHECK(is(0, 0x12cc, 1) && is(1, 0x12e8, 0) && is(2, 0x130c, 0x203));
  constexpr uint32_t kCompare[] = {0x200, 0x201, 0x202, 0x203, 0x204, 0x205, 0x206, 0x207};
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK(nvf_3d_depth_methods(false, true, static_cast<NvFermiCompare>(i), all(), &n) == NvFermiStatus::Ok && is(2, 0x130c, kCompare[i]));
  }
  CHECK(nvf_3d_depth_methods(true, true, static_cast<NvFermiCompare>(8), all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_depth_methods(true, true, NvFermiCompare::Less, first(2), &n) == NvFermiStatus::NoSpace);

  CHECK(nvf_3d_cull_methods(true, true, NvFermiCullFace::Back, all(), &n) == NvFermiStatus::Ok && n == 3);
  CHECK(is(0, 0x1918, 1) && is(1, 0x191c, 0x901) && is(2, 0x1920, 0x405));
  CHECK(nvf_3d_cull_methods(false, false, NvFermiCullFace::FrontAndBack, all(), &n) == NvFermiStatus::Ok);
  CHECK(is(0, 0x1918, 0) && is(1, 0x191c, 0x900) && is(2, 0x1920, 0x408));
  CHECK(nvf_3d_cull_methods(true, true, NvFermiCullFace::Front, all(), &n) == NvFermiStatus::Ok && is(2, 0x1920, 0x404));
  CHECK(nvf_3d_cull_methods(true, true, static_cast<NvFermiCullFace>(3), all(), &n) == NvFermiStatus::BadArgument);

  CHECK(nvf_3d_color_write_methods(7, 0xb, all(), &n) == NvFermiStatus::Ok && n == 1 && is(0, 0x1a1c, 0x1u | 0x10u | 0x1000u));
  CHECK(nvf_3d_color_write_methods(8, 0xf, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_color_write_methods(0, 0x10, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_color_write_methods(0, 0xf, ArrayView<NvFermiPushMethod>(), &n) == NvFermiStatus::NoSpace);

  CHECK(nvf_3d_invalidate_shader_methods(all(), &n) == NvFermiStatus::Ok && n == 1 && is(0, 0x021c, 0x1011));
  CHECK(nvf_3d_invalidate_shader_methods(ArrayView<NvFermiPushMethod>(), &n) == NvFermiStatus::NoSpace);
}

void test_draws() {
  uint32_t n = 0;
  NvFermi3dDraw d;
  d.topology = NvFermiTopology::TriangleStrip;
  d.first = 6;
  d.count = 4;
  CHECK(nvf_3d_draw_methods(d, all(), &n) == NvFermiStatus::Ok && n == 5 && nvf_3d_draw_count(d) == 5);
  CHECK(is(0, 0x1438, 0));       // SET_GLOBAL_BASE_INSTANCE_INDEX
  CHECK(is(1, 0x1618, 5));       // BEGIN TRIANGLE_STRIP, INSTANCE_ID FIRST
  CHECK(is(2, 0x0d74, 6));
  CHECK(is(3, 0x0d78, 4));
  CHECK(is(4, 0x1614, 0));
  d.instances = 3;
  d.first_instance = 10;
  CHECK(nvf_3d_draw_methods(d, all(), &n) == NvFermiStatus::Ok && n == 13 && nvf_3d_draw_count(d) == 13);
  CHECK(is(0, 0x1438, 10));
  CHECK(is(1, 0x1618, 5));
  CHECK(is(5, 0x1618, 5u | (1u << 26)));   // SUBSEQUENT
  CHECK(is(9, 0x1618, 5u | (1u << 26)));
  CHECK(is(12, 0x1614, 0));
  NvFermi3dDraw bad = d;
  bad.count = 0;
  CHECK(nvf_3d_draw_methods(bad, all(), &n) == NvFermiStatus::BadArgument && nvf_3d_draw_count(bad) == 0);
  bad = d;
  bad.instances = 0;
  CHECK(nvf_3d_draw_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad.instances = kNvf3dMaxInstances + 1;
  CHECK(nvf_3d_draw_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = d;
  bad.first = UINT32_MAX;
  CHECK(nvf_3d_draw_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = d;
  bad.first_instance = UINT32_MAX - 1;
  CHECK(nvf_3d_draw_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  bad = d;
  bad.topology = static_cast<NvFermiTopology>(7);   // QUADS is not offered
  CHECK(nvf_3d_draw_methods(bad, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_draw_methods(d, first(12), &n) == NvFermiStatus::NoSpace);

  NvFermi3dIndexedDraw x;
  x.topology = NvFermiTopology::Triangles;
  x.address = 0x04'0000'0002ull;
  x.limit = 0x04'0000'00ffull;
  x.size = NvFermiIndexSize::U16;
  x.first = 3;
  x.count = 6;
  x.vertex_offset = -2;
  CHECK(nvf_3d_indexed_draw_methods(x, all(), &n) == NvFermiStatus::Ok && n == 11 && nvf_3d_indexed_draw_count(x) == 11);
  CHECK(is(0, 0x17c8, 0x04));    // SET_INDEX_BUFFER_A
  CHECK(is(1, 0x17cc, 0x2));
  CHECK(is(2, 0x17d0, 0x04));    // C: limit upper
  CHECK(is(3, 0x17d4, 0xff));
  CHECK(is(4, 0x17d8, 1));       // E: TWO_BYTES
  CHECK(is(5, 0x1434, 0xfffffffeu));
  CHECK(is(6, 0x1438, 0));
  CHECK(is(7, 0x1618, 4));
  CHECK(is(8, 0x17dc, 3));       // F: first
  CHECK(is(9, 0x17e0, 6));       // DRAW_INDEX_BUFFER
  CHECK(is(10, 0x1614, 0));
  // The last index ends exactly at the limit: (first + count) * 2 = 254 = limit - address + 1.
  NvFermi3dIndexedDraw edge = x;
  edge.first = 121;
  edge.count = 6;
  CHECK(nvf_3d_indexed_draw_methods(edge, all(), &n) == NvFermiStatus::Ok);
  edge.count = 7;
  CHECK(nvf_3d_indexed_draw_methods(edge, all(), &n) == NvFermiStatus::BadArgument && nvf_3d_indexed_draw_count(edge) == 0);
  NvFermi3dIndexedDraw bad_x = x;
  bad_x.address = 0x04'0000'0001ull;   // a 16-bit index buffer at an odd address
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  bad_x = x;
  bad_x.size = NvFermiIndexSize::U32;  // 0x...02 is not 4-aligned
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  bad_x = x;
  bad_x.size = static_cast<NvFermiIndexSize>(3);
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  bad_x = x;
  bad_x.limit = x.address - 1;
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  bad_x = x;
  bad_x.limit = 1ull << 40;
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  bad_x = x;
  bad_x.first = UINT32_MAX;   // (first + count) computed in 64 bits: past the buffer, refused rather than wrapped
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  bad_x = x;
  bad_x.count = 0;
  CHECK(nvf_3d_indexed_draw_methods(bad_x, all(), &n) == NvFermiStatus::BadArgument);
  NvFermi3dIndexedDraw inst = x;
  inst.size = NvFermiIndexSize::U8;
  inst.instances = 2;
  inst.first_instance = 1;
  CHECK(nvf_3d_indexed_draw_methods(inst, all(), &n) == NvFermiStatus::Ok && n == 15);
  CHECK(is(4, 0x17d8, 0) && is(6, 0x1438, 1) && is(11, 0x1618, 4u | (1u << 26)));
  CHECK(nvf_3d_indexed_draw_methods(x, first(10), &n) == NvFermiStatus::NoSpace);

  CHECK(nvf_3d_fence_methods(0x05'0000'0010ull, 0xcafe, all(), &n) == NvFermiStatus::Ok && n == 4);
  CHECK(is(0, 0x1b00, 0x05) && is(1, 0x1b04, 0x10) && is(2, 0x1b08, 0xcafe) && is(3, 0x1b0c, 0x1000f010));
  CHECK(nvf_3d_fence_methods(0x12, 1, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_fence_methods(1ull << 40, 1, all(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_fence_methods((1ull << 40) - 4, 1, all(), &n) == NvFermiStatus::Ok);
  CHECK(nvf_3d_fence_methods(0x10, 1, first(3), &n) == NvFermiStatus::NoSpace);
}

}  // namespace

int main() {
  test_framebuffer();
  test_viewport_scissor_clear();
  test_constants();
  test_vertex_input();
  test_blend_depth_cull();
  test_draws();
  return nvfermitest::report("NvFermi3dStateTest");
}
