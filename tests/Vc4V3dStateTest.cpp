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

// The rendering state of section 11 (Vc4V3dState) and the draw workarounds of section 16 (Vc4V3dDraw): shader records byte by byte (normal,
// extended, with the dummy attribute) and every refusal, the VPM layout, CONFIGURATION_BITS for each early-Z condition and the oversample mask,
// DEPTH_OFFSET halves, the point-size clamp, clip windows, the viewport packets against the host's own float arithmetic, the stencil words of
// every write-mask case, Z24 conversion, clear values (565 packed as 8888), the texture words P0..P3 against the bit tables of 11.7 with every
// refusal, the format table, the raster-to-tiled shadow copy against the layout functions; then the array-draw splitter: every piece within the
// 16-bit limit, and the primitives the pieces draw equal, vertex for vertex, to those of the original draw (lists and strips, winding kept), the
// two-vertex line loop, fans and loops refused past the limit, and the job budget.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dState.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float value) {
  uint32_t out;
  memcpy(&out, &value, 4);
  return out;
}
float real(uint32_t value) {
  float out;
  memcpy(&out, &value, 4);
  return out;
}
uint32_t le32(const std::vector<uint8_t>& bytes, size_t offset) {
  return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24;
}
ByteView view(std::vector<uint8_t>& bytes) { return ByteView(bytes.data(), bytes.size()); }

void test_shader_record() {
  AttributeDesc attributes[3];
  attributes[0] = {0x10000, 16, 24, true, true};    // position: both shaders
  attributes[1] = {0x10010, 6, 24, true, false};    // 6 bytes: VPM size align(6, 4) = 8
  attributes[2] = {0x20000, 4, 4, true, false};
  ShaderRecordDesc desc;
  desc.fs_single_threaded = true;
  desc.clipping = true;
  desc.fs_varyings = 3;
  desc.fs_code = 0x1000;
  desc.fs_uniforms = 0x2000;
  desc.vs_code = 0x1100;
  desc.vs_uniforms = 0x2100;
  desc.cs_code = 0x1200;
  desc.cs_uniforms = 0x2200;
  desc.attributes = ArrayView<const AttributeDesc>(attributes, 3);
  std::vector<uint8_t> record(128, 0xcc);
  ShaderRecordLayout layout;
  CHECK(write_shader_record(desc, view(record), &layout) == StateError::None);
  CHECK(layout.bytes == 36 + 3 * 8 && layout.attributes == 3 && !layout.dummy && !layout.extended);
  CHECK(layout.vs_select == 7 && layout.cs_select == 1);
  CHECK(layout.vs_size == 16 + 8 + 4 && layout.cs_size == 16);
  CHECK(layout.vs_offset[0] == 0 && layout.vs_offset[1] == 16 && layout.vs_offset[2] == 24 && layout.cs_offset[0] == 0);
  // Bytes 0-1 flags (single-threaded bit 0, clipping bit 2), 2 FS uniforms 0, 3 varyings, then the addresses at 4, 8, 16, 20, 28, 32.
  CHECK(record[0] == 0x05 && record[1] == 0 && record[2] == 0 && record[3] == 3);
  CHECK(le32(record, 4) == 0x1000 && le32(record, 8) == 0x2000);
  CHECK(record[12] == 0 && record[13] == 0 && record[14] == 7 && record[15] == 28);
  CHECK(le32(record, 16) == 0x1100 && le32(record, 20) == 0x2100);
  CHECK(record[24] == 0 && record[25] == 0 && record[26] == 1 && record[27] == 16);
  CHECK(le32(record, 28) == 0x1200 && le32(record, 32) == 0x2200);
  // Attribute records: address, bytes - 1, stride, VS offset, CS offset.
  CHECK(le32(record, 36) == 0x10000 && record[40] == 15 && record[41] == 24 && record[42] == 0 && record[43] == 0);
  CHECK(le32(record, 44) == 0x10010 && record[48] == 5 && record[49] == 24 && record[50] == 16 && record[51] == 0);
  CHECK(le32(record, 52) == 0x20000 && record[56] == 3 && record[57] == 4 && record[58] == 24);
  CHECK(record[60] == 0xcc);   // nothing past the record
  CHECK(gl_shader_state_word(0x30000, 3, false) == 0x30003);
  CHECK(gl_shader_state_word(0x30010, 8, true) == 0x30018);   // 8 arrays encode as 0

  // A draw without attributes fetches the 16-byte dummy for both shaders.
  ShaderRecordDesc empty = desc;
  empty.attributes = {};
  empty.dummy_address = 0x40000;
  CHECK(write_shader_record(empty, view(record), &layout) == StateError::None);
  CHECK(layout.dummy && layout.attributes == 1 && layout.bytes == 44 && layout.vs_select == 1 && layout.cs_select == 1);
  CHECK(record[15] == 16 && record[27] == 16);
  CHECK(le32(record, 36) == 0x40000 && record[40] == 15 && record[41] == 0);

  // A stride above 255: the extended record, 100 + 4n bytes, the whole stride at 100 + 4i and its low byte in the record.
  AttributeDesc wide[2] = {{0x10000, 16, 0x1234, true, true}, {0x20000, 8, 8, true, false}};
  ShaderRecordDesc extended = desc;
  extended.attributes = ArrayView<const AttributeDesc>(wide, 2);
  std::vector<uint8_t> big(128, 0xcc);
  CHECK(write_shader_record(extended, view(big), &layout) == StateError::None);
  CHECK(layout.extended && layout.bytes == 108);
  CHECK(big[41] == 0x34 && le32(big, 100) == 0x1234 && le32(big, 104) == 8);
  CHECK(big[60] == 0);   // unused slots zeroed
  CHECK(gl_shader_state_word(0x30000, layout.attributes, layout.extended) == 0x3000a);

  // Refusals.
  AttributeDesc nine[9];
  for (AttributeDesc& a : nine) a = {0x10000, 4, 4, true, false};
  ShaderRecordDesc bad = desc;
  bad.attributes = ArrayView<const AttributeDesc>(nine, 9);
  CHECK(layout_shader_record(bad, &layout) == StateError::TooManyAttributes);
  AttributeDesc zero[1] = {{0x10000, 0, 4, true, false}};
  bad.attributes = ArrayView<const AttributeDesc>(zero, 1);
  CHECK(layout_shader_record(bad, &layout) == StateError::BadAttribute);
  AttributeDesc unused[1] = {{0x10000, 4, 4, false, false}};
  bad.attributes = ArrayView<const AttributeDesc>(unused, 1);
  CHECK(layout_shader_record(bad, &layout) == StateError::BadAttribute);
  AttributeDesc huge[1] = {{0x10000, 257, 4, true, false}};
  bad.attributes = ArrayView<const AttributeDesc>(huge, 1);
  CHECK(layout_shader_record(bad, &layout) == StateError::BadAttribute);
  AttributeDesc large[2] = {{0x10000, 200, 4, true, false}, {0x10000, 60, 4, true, false}};
  bad.attributes = ArrayView<const AttributeDesc>(large, 2);
  CHECK(layout_shader_record(bad, &layout) == StateError::AttributesTooLarge);
  bad = desc;
  bad.vs_code = 0x1104;
  CHECK(layout_shader_record(bad, &layout) == StateError::BadAddress);
  std::vector<uint8_t> small(59, 0);
  CHECK(write_shader_record(desc, view(small), &layout) == StateError::BufferTooSmall);
}

void test_configuration_bits() {
  RasterState s;
  // Depth test off: ALWAYS, no updates, no early Z; early-Z updates always set; both faces drawn.
  CHECK(configuration_bits(s) == (0x3u | 7u << 12 | 1u << 17));
  s.depth_test = true;
  s.depth_write = true;
  s.depth_func = CompareFunction::Less;
  CHECK(configuration_bits(s) == (0x3u | 1u << 12 | 1u << 15 | 1u << 16 | 1u << 17));
  s.depth_func = CompareFunction::LessEqual;
  CHECK(early_z_allowed(s));
  s.depth_func = CompareFunction::Greater;
  CHECK(!early_z_allowed(s));
  CHECK((configuration_bits(s) >> 12 & 7) == 4);
  s.depth_func = CompareFunction::Less;
  // Stencil: Z-fail KEEP keeps early Z, anything else drops it (front, and back when two-sided).
  s.stencil = true;
  CHECK(early_z_allowed(s));
  s.front.depth_fail = StencilOp::Replace;
  CHECK(!early_z_allowed(s));
  s.front.depth_fail = StencilOp::Keep;
  s.back.depth_fail = StencilOp::Zero;
  CHECK(early_z_allowed(s));   // one-sided: the back face settings are not used
  s.two_sided_stencil = true;
  CHECK(!early_z_allowed(s));
  s.stencil = false;
  s.fs_writes_depth = true;
  CHECK(!early_z_allowed(s));
  s.fs_writes_depth = false;
  // HW-2905: no early Z with MSAA; the oversample bits only with MSAA.
  s.oversample = 1;
  CHECK((configuration_bits(s) >> 6 & 3) == 0);
  s.msaa = true;
  CHECK(!early_z_allowed(s));
  CHECK((configuration_bits(s) >> 6 & 3) == 1);
  // Culling, winding, offset, antialias.
  RasterState c;
  c.draw_front = false;
  c.clockwise_front = true;
  c.depth_offset = true;
  c.antialias = true;
  CHECK((configuration_bits(c) & 0x1f) == (0x2u | 0x4u | 0x8u | 0x10u));
  CHECK(configuration_bits(c) <= 0xffffff);
}

void test_fixed_function() {
  // DEPTH_OFFSET: top halves; units doubled.
  DepthOffset offset = depth_offset(bits(1.5f), bits(3.0f));
  CHECK(offset.factor == (bits(1.5f) >> 16) && offset.units == (bits(6.0f) >> 16));
  offset = depth_offset(bits(-0.25f), bits(0.0f));
  CHECK(offset.factor == (bits(-0.25f) >> 16) && offset.units == 0);
  // Point size at least 0.125.
  CHECK(point_size_bits(bits(4.0f)) == bits(4.0f));
  CHECK(point_size_bits(bits(0.125f)) == bits(0.125f));
  CHECK(point_size_bits(bits(0.0f)) == kMinPointSizeBits);
  CHECK(point_size_bits(bits(0.1f)) == kMinPointSizeBits);
  CHECK(point_size_bits(bits(-2.0f)) == kMinPointSizeBits);
  CHECK(point_size_bits(0x7fc00000) == kMinPointSizeBits);
  // FLAT_SHADE_FLAGS: one bit per varying component the shader reads.
  CHECK(flat_shade_flags(0, 0).value_or(1) == 0);
  CHECK(flat_shade_flags(0x5, 3).value_or(0) == 0x5);
  CHECK(!flat_shade_flags(0x8, 3).has_value());
  CHECK(flat_shade_flags(0xffffffffu, 32).value_or(0) == 0xffffffffu);
  CHECK(!flat_shade_flags(uint64_t{1} << 32, 32).has_value());
  CHECK(!flat_shade_flags(1, 33).has_value());
  // Clip windows: inside the frame, never zero-sized.
  ClipWindow clip = clip_window(10, 20, 30, 40, 640, 480);
  CHECK(!clip.empty && clip.left == 10 && clip.bottom == 20 && clip.width == 30 && clip.height == 40);
  clip = clip_window(-5, -5, 20, 20, 640, 480);
  CHECK(!clip.empty && clip.left == 0 && clip.bottom == 0 && clip.width == 15 && clip.height == 15);
  clip = clip_window(600, 470, 100, 100, 640, 480);
  CHECK(!clip.empty && clip.width == 40 && clip.height == 10);
  clip = clip_window(10, 10, 0, 5, 640, 480);
  CHECK(clip.empty && clip.width == 1 && clip.height == 1);
  clip = clip_window(700, 10, 5, 5, 640, 480);
  CHECK(clip.empty && clip.width >= 1 && clip.height >= 1);

  // Viewport: the packets against host float arithmetic.
  const float vx = 16.0f, vy = 8.5f, vw = 640.0f, vh = 479.0f, zmin = 0.25f, zmax = 0.75f;
  ViewportDesc d;
  d.x = bits(vx);
  d.y = bits(vy);
  d.width = bits(vw);
  d.height = bits(vh);
  d.min_depth = bits(zmin);
  d.max_depth = bits(zmax);
  ViewportState v;
  CHECK(viewport_state(d, &v) == StateError::None);
  CHECK(static_cast<int16_t>(v.offset_x) == static_cast<int16_t>(lrintf((vx + vw / 2) * 16)));
  CHECK(static_cast<int16_t>(v.offset_y) == static_cast<int16_t>(lrintf((vy + vh / 2) * 16)));
  CHECK(real(v.half_width) == vw / 2 * 16 && real(v.half_height) == vh / 2 * 16);
  CHECK(real(v.z_scale) == zmax - zmin && real(v.z_offset) == zmin);
  CHECK(real(v.z_min) == zmin && real(v.z_max) == zmax);
  CHECK(v.shader_x_scale == v.half_width && v.shader_y_scale == v.half_height);
  d.zero_to_one = false;
  d.y_up = true;
  d.min_depth = bits(zmax);   // reversed range: the clipping planes are ordered
  d.max_depth = bits(zmin);
  CHECK(viewport_state(d, &v) == StateError::None);
  CHECK(real(v.z_scale) == (zmin - zmax) / 2 && real(v.z_offset) == (zmin + zmax) / 2);
  CHECK(real(v.z_min) == zmin && real(v.z_max) == zmax);
  CHECK(real(v.shader_y_scale) == -(vh / 2 * 16));
  // Negative centre, and out of range.
  d.x = bits(-100.0f);
  d.width = bits(10.0f);
  CHECK(viewport_state(d, &v) == StateError::None && static_cast<int16_t>(v.offset_x) == -95 * 16);
  d.x = bits(3000.0f);
  CHECK(viewport_state(d, &v) == StateError::BadValue);
  d.x = 0x7f800000;
  CHECK(viewport_state(d, &v) == StateError::BadValue);
  d.x = 0x7fc00000;
  CHECK(viewport_state(d, &v) == StateError::BadValue);
}

void test_stencil_and_tlb() {
  RasterState s;
  CHECK(stencil_setup_words(s).count == 0);
  s.stencil = true;
  s.front = {CompareFunction::Equal, 0x5a, 0x0f, 0xff, StencilOp::Zero, StencilOp::Invert, StencilOp::Replace};
  StencilWords words = stencil_setup_words(s);
  CHECK(words.count == 1);
  CHECK(words.words[0] == (3u << 30 | 3u << 28 | 5u << 25 | 2u << 22 | 0u << 19 | 2u << 16 | 0x5au << 8 | 0x0fu));
  // Each write-mask code.
  const uint8_t masks[4] = {0x01, 0x03, 0x0f, 0xff};
  for (uint32_t code = 0; code < 4; ++code) {
    s.front.write_mask = masks[code];
    words = stencil_setup_words(s);
    CHECK(words.count == 1 && (words.words[0] >> 28 & 3) == code);
  }
  // A mask without a code: bits 29:28 zero and the mask word (front in 7:0, back in 15:8, the same face when one-sided).
  s.front.write_mask = 0x7e;
  words = stencil_setup_words(s);
  CHECK(words.count == 2 && (words.words[0] >> 28 & 3) == 0 && words.words[1] == 0x7e7e);
  // Two-sided: front word, back word (even if equal), then the mask word when either needs it.
  s.two_sided_stencil = true;
  s.front.write_mask = 0xff;
  s.back = s.front;
  s.back.func = CompareFunction::Never;
  words = stencil_setup_words(s);
  CHECK(words.count == 2 && (words.words[0] >> 30) == 1 && (words.words[1] >> 30) == 2 && (words.words[1] >> 16 & 7) == 0);
  s.back.write_mask = 0x80;
  words = stencil_setup_words(s);
  CHECK(words.count == 3 && words.words[2] == 0x80ff);
  CHECK(stencil_word_with_reference(words.words[0], 0x11) == ((words.words[0] & ~0xff00u) | 0x1100u));

  // Z24.
  CHECK(z24_from_depth(bits(0.0f)) == 0 && z24_from_depth(bits(-1.0f)) == 0 && z24_from_depth(0x7fc00000) == 0);
  CHECK(z24_from_depth(bits(1.0f)) == 0xffffff && z24_from_depth(bits(2.0f)) == 0xffffff);
  CHECK(z24_from_depth(bits(0.5f)) == static_cast<uint32_t>(0.5 * 16777215.0));
  for (float z : {0.1f, 0.25f, 0.333f, 0.9999f, 1e-6f}) CHECK(z24_from_depth(bits(z)) == static_cast<uint32_t>(z * 16777215.0f));

  // Colours and clears: the target's memory order; 565 packed as 8888, both words equal.
  CHECK(tlb_color_word(ColorTarget::Bgra8888, 0x11, 0x22, 0x33, 0x44) == 0x44112233);
  CHECK(tlb_color_word(ColorTarget::Rgba8888, 0x11, 0x22, 0x33, 0x44) == 0x44332211);
  CHECK(tlb_color_word(ColorTarget::Bgr565, 0x11, 0x22, 0x33, 0x44) == 0x44112233);
  const ClearValues clear = clear_values(ColorTarget::Bgr565, 0xff, 0, 0x80, 0xff, bits(1.0f), 0x42);
  CHECK(clear.color[0] == 0xffff0080 && clear.color[1] == clear.color[0] && clear.z == 0xffffff && clear.stencil == 0x42);
  CHECK(render_color_format(ColorTarget::Bgr565) == kRenderColorBgr565 && render_color_format(ColorTarget::Bgra8888) == kRenderColorRgba8888);
}

void test_textures() {
  TextureDesc d;
  d.base = 0x12345000;
  d.type = 4;   // RGB565
  d.width = 300;
  d.height = 2048;
  d.levels = 9;
  d.flip_y = true;
  d.mag = MagFilter::Nearest;
  d.min = MinFilter::LinearMipLinear;
  d.wrap_s = Wrap::Mirror;
  d.wrap_t = Wrap::Border;
  TextureWords words;
  CHECK(texture_parameters(d, &words) == StateError::None);
  CHECK(words.count == 2);
  CHECK(words.p[0] == (0x12345000u | 1u << 8 | 4u << 4 | 8u));
  CHECK(words.p[1] == (0u << 20 | 300u << 8 | 1u << 7 | 5u << 4 | 3u << 2 | 2u));   // height 2048 encodes as 0
  // Type bit 4 in P1 bit 31 (RGBA32R is refused, so use the same field through S8, type 10: bit 4 clear; check a high type through refusal).
  d.type = 10;
  CHECK(texture_parameters(d, &words) == StateError::None && (words.p[0] >> 4 & 15) == 10 && (words.p[1] >> 31) == 0);
  // Cube map: P2 type 1 with the stride; BSLOD alone also takes P2.
  d.type = 0;
  d.width = d.height = 256;
  d.cube = true;
  d.cube_stride = 0x45000;
  d.bslod = true;
  CHECK(texture_parameters(d, &words) == StateError::None);
  CHECK(words.count == 3 && (words.p[0] >> 9 & 1) == 1 && words.p[2] == (1u << 30 | 0x45000u | 1u));
  d.cube = false;
  CHECK(texture_parameters(d, &words) == StateError::None && words.count == 3 && words.p[2] == (1u << 30 | 1u));
  // Child image: P2 dimensions, P3 offsets.
  d.bslod = false;
  d.child = true;
  d.child_width = 100;
  d.child_height = 50;
  d.child_x = 7;
  d.child_y = 9;
  CHECK(texture_parameters(d, &words) == StateError::None);
  CHECK(words.count == 4 && words.p[2] == (2u << 30 | 50u << 12 | 100u) && words.p[3] == (3u << 30 | 9u << 12 | 7u));
  d.child = false;
  // Refusals.
  TextureDesc r = d;
  for (uint32_t type : {12u, 13u, 14u, 15u, 17u, 18u, 31u}) {
    r.type = type;
    CHECK(texture_parameters(r, &words) == StateError::BadType);
  }
  r.type = 16;
  CHECK(texture_parameters(r, &words) == StateError::NeedsShadowCopy);
  r = d;
  r.width = 0;
  CHECK(texture_parameters(r, &words) == StateError::BadSize);
  r.width = 2049;
  CHECK(texture_parameters(r, &words) == StateError::BadSize);
  r = d;
  r.levels = 10;   // 256 has 9 levels
  CHECK(texture_parameters(r, &words) == StateError::BadSize);
  r.levels = 0;
  CHECK(texture_parameters(r, &words) == StateError::BadSize);
  r = d;
  r.base += 0x800;
  CHECK(texture_parameters(r, &words) == StateError::Unaligned);
  r = d;
  r.cube = true;
  r.cube_stride = 0x45800;
  CHECK(texture_parameters(r, &words) == StateError::Unaligned);
  r.cube_stride = 1u << 30;
  CHECK(texture_parameters(r, &words) == StateError::Unaligned);
  r.cube_stride = 0x1000;
  r.child = true;
  CHECK(texture_parameters(r, &words) == StateError::BadValue);
  r = d;
  r.cube = true;
  r.cube_stride = 0x1000;
  r.height = 128;
  CHECK(texture_parameters(r, &words) == StateError::BadSize);
  r = d;
  r.min = static_cast<MinFilter>(6);
  CHECK(texture_parameters(r, &words) == StateError::BadValue);
  r = d;
  r.child = true;
  r.child_width = 0x800;
  CHECK(texture_parameters(r, &words) == StateError::BadValue);
  // Bits per pixel of the table.
  CHECK(texture_type_bits(0) == 32 && texture_type_bits(4) == 16 && texture_type_bits(5) == 8 && texture_type_bits(8) == 4 &&
        texture_type_bits(15) == 64 && texture_type_bits(17) == 16 && texture_type_bits(18) == 0);

  // The format table.
  Optional<FormatInfo> info = format_info(PixelFormat::B8G8R8A8Unorm);
  CHECK(info.has_value() && info.value().texture_type == 0 && info.value().render_target && info.value().target == ColorTarget::Bgra8888);
  CHECK(info.value().swizzle[0] == kSwizzleZ && info.value().swizzle[2] == kSwizzleX && info.value().swizzle[3] == kSwizzleW);
  info = format_info(PixelFormat::R8G8B8X8Unorm);
  CHECK(info.value().swizzle[3] == kSwizzleOne && info.value().target == ColorTarget::Rgba8888);
  info = format_info(PixelFormat::B5G6R5Unorm);
  CHECK(info.value().texture_type == 4 && info.value().target == ColorTarget::Bgr565 && info.value().cpp == 2);
  info = format_info(PixelFormat::Etc1Rgb8);
  CHECK(info.value().texture_type == 8 && !info.value().render_target);
  info = format_info(PixelFormat::S8UintZ24Unorm);
  CHECK(info.value().depth && info.value().texture_type == 0 && !info.value().render_target);
  info = format_info(PixelFormat::B4G4R4A4Unorm);
  CHECK(info.value().texture_type == 2 && info.value().swizzle[0] == kSwizzleY && info.value().swizzle[3] == kSwizzleX);
  CHECK(!format_info(PixelFormat::Count).has_value());
}

void test_shadow_copy() {
  for (Layout layout : {Layout::T, Layout::Lt, Layout::Raster}) {
    for (uint32_t cpp : {1u, 2u, 4u}) {
      const uint32_t width = 70, height = 45;
      const uint64_t pitch = width * cpp + 12;
      std::vector<uint8_t> source(pitch * height);
      for (size_t i = 0; i < source.size(); ++i) source[i] = static_cast<uint8_t>(i * 7 + 3);
      const Optional<LevelSize> size = layout_size(layout, cpp, width, height);
      CHECK(size.has_value());
      if (!size.has_value()) continue;
      std::vector<uint8_t> destination(size.value().bytes, 0);
      CHECK(copy_raster_to_layout(ConstByteView(source.data(), source.size()), pitch, cpp, width, height, layout,
                                  ByteView(destination.data(), destination.size())));
      bool same = true;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const uint64_t at = element_offset(layout, cpp, width, height, x, y).value_or(0);
          same &= memcmp(&destination[at], &source[y * pitch + x * cpp], cpp) == 0;
        }
      CHECK(same);
      // Too small either side, pitch too short.
      std::vector<uint8_t> short_destination(size.value().bytes - 1, 0);
      CHECK(!copy_raster_to_layout(ConstByteView(source.data(), source.size()), pitch, cpp, width, height, layout,
                                   ByteView(short_destination.data(), short_destination.size())));
      CHECK(!copy_raster_to_layout(ConstByteView(source.data(), pitch * (height - 1) + width * cpp - 1), pitch, cpp, width, height, layout,
                                   ByteView(destination.data(), destination.size())));
      CHECK(!copy_raster_to_layout(ConstByteView(source.data(), source.size()), width * cpp - 1, cpp, width, height, layout,
                                   ByteView(destination.data(), destination.size())));
    }
  }
  std::vector<uint8_t> one(64, 0);
  CHECK(!copy_raster_to_layout(ConstByteView(one.data(), one.size()), 4, 3, 1, 1, Layout::T, ByteView(one.data(), one.size())));
}

// The primitives (as tuples of absolute vertex indices, in order) of an array draw.
std::vector<std::vector<uint64_t>> primitives_of(Primitive mode, uint64_t first, uint64_t count) {
  std::vector<std::vector<uint64_t>> out;
  switch (mode) {
    case Primitive::Points:
      for (uint64_t i = 0; i < count; ++i) out.push_back({first + i});
      break;
    case Primitive::Lines:
      for (uint64_t i = 0; i + 1 < count; i += 2) out.push_back({first + i, first + i + 1});
      break;
    case Primitive::LineStrip:
      for (uint64_t i = 0; i + 1 < count; ++i) out.push_back({first + i, first + i + 1});
      break;
    case Primitive::Triangles:
      for (uint64_t i = 0; i + 2 < count; i += 3) out.push_back({first + i, first + i + 1, first + i + 2});
      break;
    case Primitive::TriangleStrip:
      // The winding alternates: odd triangles swap their first two vertices.
      for (uint64_t i = 0; i + 2 < count; ++i)
        out.push_back((i & 1) ? std::vector<uint64_t>{first + i + 1, first + i, first + i + 2} : std::vector<uint64_t>{first + i, first + i + 1, first + i + 2});
      break;
    default: break;
  }
  return out;
}

void check_split(Primitive mode, uint32_t first, uint32_t count) {
  Vc4V3dArraySplitter splitter(mode, first, count);
  std::vector<std::vector<uint64_t>> drawn;
  DrawPiece piece;
  uint32_t pieces = 0;
  bool within = true;
  while (splitter.next(&piece)) {
    ++pieces;
    within &= uint64_t{piece.first} + piece.count <= kMaxArrayVertex;
    within &= piece.mode == mode && !piece.line_loop_pair;
    for (const std::vector<uint64_t>& p : primitives_of(mode, uint64_t{piece.rebase} + piece.first, piece.count)) drawn.push_back(p);
  }
  CHECK(splitter.error() == DrawSplitError::None);
  CHECK(within);
  CHECK(pieces == splitter.pieces());
  const std::vector<std::vector<uint64_t>> expected = primitives_of(mode, first, count);
  if (drawn != expected) printf("  split of mode %u first %u count %u differs (%zu vs %zu primitives)\n", static_cast<uint32_t>(mode), first, count,
                                drawn.size(), expected.size());
  CHECK(drawn == expected);
}

void test_draw_split() {
  for (Primitive mode : {Primitive::Points, Primitive::Lines, Primitive::LineStrip, Primitive::Triangles, Primitive::TriangleStrip}) {
    for (uint32_t count : {0u, 1u, 2u, 3u, 4u, 100u, 65535u, 65536u, 65537u, 131070u, 131071u, 200000u}) {
      for (uint32_t first : {0u, 1u, 1000u, 65534u, 70000u}) check_split(mode, first, count);
    }
  }
  // A draw within the limit is one piece, unchanged.
  Vc4V3dArraySplitter small(Primitive::Triangles, 10, 30);
  DrawPiece piece;
  CHECK(small.next(&piece) && piece.first == 10 && piece.count == 30 && piece.rebase == 0 && !small.next(&piece));
  // Strip pieces of a triangle strip all start on an even offset from the first vertex.
  Vc4V3dArraySplitter strip(Primitive::TriangleStrip, 5, 300000);
  bool even = true;
  while (strip.next(&piece)) even &= ((piece.rebase - 5) & 1) == 0;
  CHECK(even);
  // The two-vertex line loop: indexed LINES 0, 1, 1, 0 at the loop's first vertex.
  Vc4V3dArraySplitter pair(Primitive::LineLoop, 77, 2);
  CHECK(pair.next(&piece) && piece.line_loop_pair && piece.mode == Primitive::Lines && piece.rebase == 77 && piece.count == 4);
  CHECK(!pair.next(&piece) && pair.pieces() == 1);
  CHECK(kLineLoopPairIndices[0] == 0 && kLineLoopPairIndices[1] == 1 && kLineLoopPairIndices[2] == 1 && kLineLoopPairIndices[3] == 0);
  // Loops and fans within the limit pass, beyond it are refused.
  Vc4V3dArraySplitter loop(Primitive::LineLoop, 0, 500);
  CHECK(loop.next(&piece) && piece.mode == Primitive::LineLoop && piece.count == 500);
  Vc4V3dArraySplitter fan(Primitive::TriangleFan, 60000, 6000);
  CHECK(!fan.next(&piece) && fan.error() == DrawSplitError::NotSplittable && fan.pieces() == 0);
  Vc4V3dArraySplitter big_loop(Primitive::LineLoop, 0, 70000);
  CHECK(!big_loop.next(&piece) && big_loop.error() == DrawSplitError::NotSplittable);
  // A loop of one vertex draws nothing; bad mode; overflow.
  Vc4V3dArraySplitter one(Primitive::LineLoop, 0, 1);
  CHECK(!one.next(&piece) && one.error() == DrawSplitError::None);
  Vc4V3dArraySplitter bad(static_cast<Primitive>(7), 0, 10);
  CHECK(!bad.next(&piece) && bad.error() == DrawSplitError::BadMode);
  Vc4V3dArraySplitter overflow(Primitive::Points, 0xffffffffu, 2);
  CHECK(!overflow.next(&piece) && overflow.error() == DrawSplitError::Overflow);
  Vc4V3dArraySplitter edge(Primitive::Points, 0xffffffffu, 1);
  CHECK(edge.next(&piece) && edge.error() == DrawSplitError::None && uint64_t{piece.rebase} + piece.first == 0xffffffffu);

  // HW-2116 and the 128 MiB job budget.
  Vc4V3dJobBudget budget;
  CHECK(budget.fits(1, 512ull << 20));   // a first draw always fits
  CHECK(!budget.fits(kMaxDrawsPerJob + 1, 0));
  budget.add(kMaxDrawsPerJob - 1, 100ull << 20);
  CHECK(budget.fits(1, 28ull << 20));
  CHECK(!budget.fits(2, 0));
  CHECK(!budget.fits(1, (28ull << 20) + 1));
  budget.add(1, 64ull << 20);
  CHECK(!budget.fits(0, 1) && budget.draws() == kMaxDrawsPerJob);
  budget.reset();
  CHECK(budget.draws() == 0 && budget.bytes() == 0 && budget.fits(kMaxDrawsPerJob, kJobFlushBytes));
  budget.add(1, ~uint64_t{0});
  budget.add(1, ~uint64_t{0});
  CHECK(budget.bytes() == ~uint64_t{0} && !budget.fits(1, 0));
  CHECK(kMaxDrawsPerJob == 7920);
}

}  // namespace

int main() {
  test_shader_record();
  test_configuration_bits();
  test_fixed_function();
  test_stencil_and_tlb();
  test_textures();
  test_shadow_copy();
  test_draw_split();
  if (g_failed) {
    printf("Vc4V3dStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dStateTest: all passed\n");
  return 0;
}
