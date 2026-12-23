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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dState.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"

namespace hardware::vc4_v3d {

const char* state_error_name(StateError error) {
  switch (error) {
    case StateError::None: return "none";
    case StateError::TooManyAttributes: return "more than eight attributes";
    case StateError::BadAttribute: return "bad attribute";
    case StateError::AttributesTooLarge: return "attributes above 255 bytes per vertex";
    case StateError::BadAddress: return "misaligned address";
    case StateError::BufferTooSmall: return "buffer too small";
    case StateError::BadValue: return "value out of range";
    case StateError::BadType: return "texture type not accepted";
    case StateError::NeedsShadowCopy: return "raster texture needs a tiled copy";
    case StateError::BadSize: return "bad texture size";
    case StateError::Unaligned: return "texture address not on 4 KiB";
    case StateError::BadFormat: return "format not usable";
  }
  return "unknown";
}

namespace {

namespace sf = emulation::softfloat;
constexpr sf::Format kF32 = sf::Format::F32;

constexpr uint32_t kFloatOne = 0x3f800000, kFloatHalf = 0x3f000000, kFloatTwo = 0x40000000, kFloatSixteen = 0x41800000;
constexpr uint32_t kFloatZ24Max = 0x4b7fffff;   // 16777215.0

uint32_t fmul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(kF32, a, b, env));
}
uint32_t fadd(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(kF32, a, b, env));
}
uint32_t fsub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(kF32, a, b, env));
}
sf::Order fcompare(uint32_t a, uint32_t b) {
  sf::Env env;
  return sf::compare(kF32, a, b, false, env);
}
bool is_nan(uint32_t a) { return sf::is_nan(kF32, a); }

constexpr uint32_t align4(uint32_t value) { return (value + 3) & ~3u; }

bool set(ByteView bytes, packet::Field field, uint64_t value) { return packet_field_set(bytes, field, value); }

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.2

StateError layout_shader_record(const ShaderRecordDesc& desc, ShaderRecordLayout* out) {
  ShaderRecordLayout layout;
  if (desc.attributes.size() > kMaxAttributes) [[unlikely]] return StateError::TooManyAttributes;
  if (((desc.fs_code | desc.vs_code | desc.cs_code | desc.fs_uniforms | desc.vs_uniforms | desc.cs_uniforms) & 7) != 0) [[unlikely]]
    return StateError::BadAddress;
  uint32_t vs = 0, cs = 0;
  if (desc.attributes.empty()) {
    // The dummy attribute (11.2): fetched, and read, by both shaders.
    layout.dummy = true;
    layout.attributes = 1;
    layout.vs_select = layout.cs_select = 1;
    vs = cs = kDummyAttributeBytes;
  } else {
    layout.attributes = static_cast<uint32_t>(desc.attributes.size());
    for (uint32_t i = 0; i < layout.attributes; ++i) {
      const AttributeDesc& attribute = desc.attributes[i];
      if (attribute.bytes == 0 || attribute.bytes > kMaxAttributeBytes || !(attribute.vs || attribute.cs)) [[unlikely]]
        return StateError::BadAttribute;
      layout.extended |= attribute.stride > 0xff;
      if (attribute.vs) {
        layout.vs_select |= static_cast<uint8_t>(1u << i);
        layout.vs_offset[i] = static_cast<uint8_t>(vs);
        vs += align4(attribute.bytes);
      }
      if (attribute.cs) {
        layout.cs_select |= static_cast<uint8_t>(1u << i);
        layout.cs_offset[i] = static_cast<uint8_t>(cs);
        cs += align4(attribute.bytes);
      }
      if (vs > kMaxTotalAttributeBytes || cs > kMaxTotalAttributeBytes) [[unlikely]] return StateError::AttributesTooLarge;
    }
  }
  layout.vs_size = static_cast<uint8_t>(vs);
  layout.cs_size = static_cast<uint8_t>(cs);
  layout.bytes = layout.extended ? kExtendedRecordBytes + 4 * layout.attributes : kShaderRecordBytes + kAttributeRecordBytes * layout.attributes;
  *out = layout;
  return StateError::None;
}

StateError write_shader_record(const ShaderRecordDesc& desc, ByteView out, ShaderRecordLayout* layout_out) {
  ShaderRecordLayout layout;
  const StateError error = layout_shader_record(desc, &layout);
  if (error != StateError::None) [[unlikely]] return error;
  if (out.size() < layout.bytes) [[unlikely]] return StateError::BufferTooSmall;
  ByteView record = out.first(layout.bytes);
  record.fill(0);
  bool ok = set(record, packet::kShaderRecord_FragmentShaderIsSingleThreaded, desc.fs_single_threaded);
  ok &= set(record, packet::kShaderRecord_PointSizeIncludedInShadedVertexData, desc.point_size);
  ok &= set(record, packet::kShaderRecord_EnableClipping, desc.clipping);
  ok &= set(record, packet::kShaderRecord_FragmentShaderNumberOfVaryings, desc.fs_varyings);
  ok &= set(record, packet::kShaderRecord_FragmentShaderCodeAddress, desc.fs_code);
  ok &= set(record, packet::kShaderRecord_FragmentShaderUniformsAddress, desc.fs_uniforms);
  ok &= set(record, packet::kShaderRecord_VertexShaderAttributeArraySelectBits, layout.vs_select);
  ok &= set(record, packet::kShaderRecord_VertexShaderTotalAttributesSize, layout.vs_size);
  ok &= set(record, packet::kShaderRecord_VertexShaderCodeAddress, desc.vs_code);
  ok &= set(record, packet::kShaderRecord_VertexShaderUniformsAddress, desc.vs_uniforms);
  ok &= set(record, packet::kShaderRecord_CoordinateShaderAttributeArraySelectBits, layout.cs_select);
  ok &= set(record, packet::kShaderRecord_CoordinateShaderTotalAttributesSize, layout.cs_size);
  ok &= set(record, packet::kShaderRecord_CoordinateShaderCodeAddress, desc.cs_code);
  ok &= set(record, packet::kShaderRecord_CoordinateShaderUniformsAddress, desc.cs_uniforms);
  for (uint32_t i = 0; i < layout.attributes; ++i) {
    AttributeDesc attribute;
    if (layout.dummy) {
      attribute.address = desc.dummy_address;
      attribute.bytes = kDummyAttributeBytes;
      attribute.stride = 0;
    } else {
      attribute = desc.attributes[i];
    }
    ByteView slot = record.subview(kShaderRecordBytes + kAttributeRecordBytes * i, kAttributeRecordBytes);
    ok &= set(slot, packet::kAttributeRecord_Address, attribute.address);
    ok &= set(slot, packet::kAttributeRecord_NumberOfBytesMinus1, attribute.bytes - 1);
    ok &= set(slot, packet::kAttributeRecord_Stride, attribute.stride & 0xff);
    ok &= set(slot, packet::kAttributeRecord_VertexShaderVpmOffset, layout.vs_offset[i]);
    ok &= set(slot, packet::kAttributeRecord_CoordinateShaderVpmOffset, layout.cs_offset[i]);
    // Extended: the whole stride in the word at 100 + 4i (its low byte also in the record, 11.2).
    if (layout.extended) ok &= set(record.subview(kExtendedRecordBytes + 4 * i, 4), packet::Field{0, 32}, attribute.stride);
  }
  if (!ok) [[unlikely]] return StateError::BadValue;
  if (layout_out) *layout_out = layout;
  return StateError::None;
}

uint32_t gl_shader_state_word(uint32_t record_address, uint32_t attributes, bool extended) {
  return (record_address & ~0xfu) | (extended ? 1u << 3 : 0u) | (attributes & 7u);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.3

bool early_z_allowed(const RasterState& s) {
  const bool less = s.depth_func == CompareFunction::Less || s.depth_func == CompareFunction::LessEqual;
  const bool stencil_ok = !s.stencil || (s.front.depth_fail == StencilOp::Keep && (!s.two_sided_stencil || s.back.depth_fail == StencilOp::Keep));
  return s.depth_test && less && stencil_ok && !s.fs_writes_depth && !s.msaa;
}

uint32_t configuration_bits(const RasterState& s) {
  uint32_t bits = 0;
  bits |= uint32_t{s.draw_front} << 0;
  bits |= uint32_t{s.draw_back} << 1;
  bits |= uint32_t{s.clockwise_front} << 2;
  bits |= uint32_t{s.depth_offset} << 3;
  bits |= uint32_t{s.antialias} << 4;
  bits |= (s.msaa ? (s.oversample & 3u) : 0u) << 6;
  const uint32_t function = s.depth_test ? static_cast<uint32_t>(s.depth_func) : static_cast<uint32_t>(CompareFunction::Always);
  bits |= function << 12;
  bits |= uint32_t{s.depth_test && s.depth_write} << 15;
  bits |= uint32_t{early_z_allowed(s)} << 16;
  bits |= 1u << 17;
  return bits;
}

DepthOffset depth_offset(uint32_t factor_bits, uint32_t units_bits) {
  DepthOffset out;
  out.factor = static_cast<uint16_t>(factor_bits >> 16);
  out.units = static_cast<uint16_t>(fmul(units_bits, kFloatTwo) >> 16);
  return out;
}

uint32_t point_size_bits(uint32_t size_bits) {
  if (is_nan(size_bits) || fcompare(size_bits, kMinPointSizeBits) == sf::Order::Less) return kMinPointSizeBits;
  return size_bits;
}

Optional<uint32_t> flat_shade_flags(uint64_t flat, uint32_t varyings) {
  if (varyings > 32) [[unlikely]] return {};
  const uint64_t allowed = (uint64_t{1} << varyings) - 1;
  if ((flat & ~allowed) != 0) [[unlikely]] return {};
  return static_cast<uint32_t>(flat);
}

ClipWindow clip_window(int64_t x, int64_t y, int64_t width, int64_t height, uint32_t frame_width, uint32_t frame_height) {
  ClipWindow out;
  int64_t left = x < 0 ? 0 : x, top = y < 0 ? 0 : y;
  int64_t right = width > 0 ? x + width : x, bottom = height > 0 ? y + height : y;
  right = right > int64_t{frame_width} ? int64_t{frame_width} : right;
  bottom = bottom > int64_t{frame_height} ? int64_t{frame_height} : bottom;
  if (right <= left || bottom <= top) {
    out.empty = true;
    return out;   // 1x1 at the origin: never zero-sized (section 16)
  }
  out.left = static_cast<uint16_t>(left);
  out.bottom = static_cast<uint16_t>(top);
  out.width = static_cast<uint16_t>(right - left);
  out.height = static_cast<uint16_t>(bottom - top);
  return out;
}

StateError viewport_state(const ViewportDesc& d, ViewportState* out) {
  ViewportState s;
  const uint32_t values[] = {d.x, d.y, d.width, d.height, d.min_depth, d.max_depth};
  for (uint32_t value : values)
    if (is_nan(value) || (value & 0x7f800000u) == 0x7f800000u) [[unlikely]] return StateError::BadValue;
  const uint32_t half_width = fmul(d.width, kFloatHalf), half_height = fmul(d.height, kFloatHalf);
  const uint32_t centre_x = fadd(d.x, half_width), centre_y = fadd(d.y, half_height);
  // s12.4: -2048 .. 2047.9375 pixels.
  sf::Env env;
  const int64_t fixed_x = static_cast<int32_t>(sf::to_integer_saturating(kF32, centre_x, sf::Rounding::NearestEven, 32, false, 4, env));
  const int64_t fixed_y = static_cast<int32_t>(sf::to_integer_saturating(kF32, centre_y, sf::Rounding::NearestEven, 32, false, 4, env));
  if (fixed_x < -32768 || fixed_x > 32767 || fixed_y < -32768 || fixed_y > 32767) [[unlikely]] return StateError::BadValue;
  s.offset_x = static_cast<uint16_t>(fixed_x);
  s.offset_y = static_cast<uint16_t>(fixed_y);
  s.half_width = fmul(half_width, kFloatSixteen);
  s.half_height = fmul(half_height, kFloatSixteen);
  if (d.zero_to_one) {
    s.z_scale = fsub(d.max_depth, d.min_depth);
    s.z_offset = d.min_depth;
  } else {
    s.z_scale = fmul(fsub(d.max_depth, d.min_depth), kFloatHalf);
    s.z_offset = fmul(fadd(d.max_depth, d.min_depth), kFloatHalf);
  }
  const bool ordered = fcompare(d.min_depth, d.max_depth) != sf::Order::Greater;
  s.z_min = ordered ? d.min_depth : d.max_depth;
  s.z_max = ordered ? d.max_depth : d.min_depth;
  s.shader_x_scale = s.half_width;
  s.shader_y_scale = d.y_up ? (s.half_height ^ 0x80000000u) : s.half_height;
  *out = s;
  return StateError::None;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.4

namespace {

// The write-mask code of bits 29:28, or -1 when the mask needs the separate word.
constexpr int32_t write_mask_code(uint8_t mask) {
  return mask == 0x01 ? 0 : mask == 0x03 ? 1 : mask == 0x0f ? 2 : mask == 0xff ? 3 : -1;
}

uint32_t stencil_word(const StencilFace& face, uint32_t faces) {
  const int32_t code = write_mask_code(face.write_mask);
  uint32_t word = faces;
  word |= static_cast<uint32_t>(code < 0 ? 0 : code) << 28;
  word |= static_cast<uint32_t>(face.depth_fail) << 25;
  word |= static_cast<uint32_t>(face.pass) << 22;
  word |= static_cast<uint32_t>(face.fail) << 19;
  word |= static_cast<uint32_t>(face.func) << 16;
  word |= uint32_t{face.reference} << 8;
  word |= face.value_mask;
  return word;
}

}  // namespace

StencilWords stencil_setup_words(const RasterState& state) {
  StencilWords out;
  if (!state.stencil) return out;
  const StencilFace& back = state.two_sided_stencil ? state.back : state.front;
  if (state.two_sided_stencil) {
    out.words[out.count++] = stencil_word(state.front, kStencilFront);
    out.words[out.count++] = stencil_word(state.back, kStencilBack);
  } else {
    out.words[out.count++] = stencil_word(state.front, kStencilBoth);
  }
  if (write_mask_code(state.front.write_mask) < 0 || write_mask_code(back.write_mask) < 0)
    out.words[out.count++] = uint32_t{state.front.write_mask} | uint32_t{back.write_mask} << 8;
  return out;
}

uint32_t z24_from_depth(uint32_t depth_bits) {
  if (is_nan(depth_bits) || fcompare(depth_bits, 0) != sf::Order::Greater) return 0;
  if (fcompare(depth_bits, kFloatOne) != sf::Order::Less) return 0xffffff;
  sf::Env env;
  const uint64_t scaled = sf::mul(kF32, depth_bits, kFloatZ24Max, env);
  return static_cast<uint32_t>(sf::to_integer_saturating(kF32, scaled, sf::Rounding::TowardZero, 24, true, 0, env));
}

uint32_t tlb_color_word(ColorTarget target, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  if (target == ColorTarget::Rgba8888) return uint32_t{a} << 24 | uint32_t{b} << 16 | uint32_t{g} << 8 | r;
  return uint32_t{a} << 24 | uint32_t{r} << 16 | uint32_t{g} << 8 | b;
}

uint16_t render_color_format(ColorTarget target) { return target == ColorTarget::Bgr565 ? kRenderColorBgr565 : kRenderColorRgba8888; }

ClearValues clear_values(ColorTarget target, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint32_t depth_bits, uint8_t stencil) {
  ClearValues out;
  out.color[0] = out.color[1] = tlb_color_word(target, r, g, b, a);
  out.z = z24_from_depth(depth_bits);
  out.stencil = stencil;
  return out;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.7

namespace {

// Bits per pixel by type (11.7 table); ETC1 as 4 (8 bytes per 16 pixels).
constexpr uint8_t kTypeBits[kTextureTypeCount] = {32, 32, 16, 16, 16, 8, 8, 16, 4, 16, 8, 16, 1, 4, 1, 64, 32, 16};
constexpr bool kTypeRejected[kTextureTypeCount] = {false, false, false, false, false, false, false, false, false,
                                                   false, false, false, true,  true,  true,  true,  false, true};
constexpr uint32_t kTypeRgba32R = 16;

constexpr uint32_t log2_floor(uint32_t value) { return 31u - static_cast<uint32_t>(__builtin_clz(value)); }

}  // namespace

uint32_t texture_type_bits(uint32_t type) { return type < kTextureTypeCount ? kTypeBits[type] : 0; }

StateError texture_parameters(const TextureDesc& d, TextureWords* out) {
  TextureWords words;
  if (d.type >= kTextureTypeCount || kTypeRejected[d.type]) [[unlikely]] return StateError::BadType;
  if (d.type == kTypeRgba32R) [[unlikely]] return StateError::NeedsShadowCopy;
  if (d.width == 0 || d.height == 0 || d.width > kMaxTextureExtent || d.height > kMaxTextureExtent) [[unlikely]] return StateError::BadSize;
  const uint32_t largest = d.width > d.height ? d.width : d.height;
  if (d.levels == 0 || d.levels > kMaxTextureLevels || d.levels > log2_floor(largest) + 1) [[unlikely]] return StateError::BadSize;
  if ((d.base & 0xfffu) != 0) [[unlikely]] return StateError::Unaligned;
  if (static_cast<uint32_t>(d.mag) > 1 || static_cast<uint32_t>(d.min) > 5 || static_cast<uint32_t>(d.wrap_s) > 3 ||
      static_cast<uint32_t>(d.wrap_t) > 3) [[unlikely]]
    return StateError::BadValue;
  if (d.cube && d.child) [[unlikely]] return StateError::BadValue;   // four configuration words at most: P2 is the stride or the dimensions
  if (d.cube && (d.width != d.height)) [[unlikely]] return StateError::BadSize;
  words.p[0] = (d.base & 0xfffff000u) | uint32_t{d.cube} << 9 | uint32_t{d.flip_y} << 8 | (d.type & 0xfu) << 4 | (d.levels - 1);
  words.p[1] = (d.type >> 4) << 31 | (d.height & 0x7ffu) << 20 | uint32_t{d.etc_flip} << 19 | (d.width & 0x7ffu) << 8 |
               static_cast<uint32_t>(d.mag) << 7 | static_cast<uint32_t>(d.min) << 4 | static_cast<uint32_t>(d.wrap_t) << 2 |
               static_cast<uint32_t>(d.wrap_s);
  words.count = 2;
  if (d.cube || d.bslod) {
    if (d.cube && (d.cube_stride == 0 || (d.cube_stride & 0xfffu) != 0 || d.cube_stride >= kMaxCubeStride)) [[unlikely]] return StateError::Unaligned;
    const uint32_t stride = d.cube ? d.cube_stride : 0;
    words.p[words.count++] = 1u << 30 | (stride & 0x3ffff000u) | uint32_t{d.bslod};
  }
  if (d.child) {
    if (d.bslod || d.child_width > 0x7ff || d.child_height > 0x7ff || d.child_x > 0x7ff || d.child_y > 0x7ff) [[unlikely]] return StateError::BadValue;
    words.p[words.count++] = 2u << 30 | d.child_height << 12 | d.child_width;
    words.p[words.count++] = 3u << 30 | d.child_y << 12 | d.child_x;
  }
  *out = words;
  return StateError::None;
}

Optional<FormatInfo> format_info(PixelFormat format) {
  FormatInfo info;
  auto swizzle = [&info](uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    info.swizzle[0] = r;
    info.swizzle[1] = g;
    info.swizzle[2] = b;
    info.swizzle[3] = a;
  };
  switch (format) {
    case PixelFormat::R8G8B8A8Unorm:
    case PixelFormat::R8G8B8X8Unorm:
      info.texture_type = 0;
      swizzle(kSwizzleX, kSwizzleY, kSwizzleZ, format == PixelFormat::R8G8B8X8Unorm ? kSwizzleOne : kSwizzleW);
      info.render_target = true;
      info.target = ColorTarget::Rgba8888;
      return info;
    case PixelFormat::B8G8R8A8Unorm:
    case PixelFormat::B8G8R8X8Unorm:
      info.texture_type = 0;
      swizzle(kSwizzleZ, kSwizzleY, kSwizzleX, format == PixelFormat::B8G8R8X8Unorm ? kSwizzleOne : kSwizzleW);
      info.render_target = true;
      info.target = ColorTarget::Bgra8888;
      return info;
    case PixelFormat::B5G6R5Unorm:
      info.texture_type = 4;
      swizzle(kSwizzleX, kSwizzleY, kSwizzleZ, kSwizzleOne);
      info.render_target = true;
      info.target = ColorTarget::Bgr565;
      info.cpp = 2;
      return info;
    case PixelFormat::Etc1Rgb8:
      info.texture_type = 8;
      swizzle(kSwizzleX, kSwizzleY, kSwizzleZ, kSwizzleOne);
      info.cpp = 8;
      return info;
    case PixelFormat::S8UintZ24Unorm:
    case PixelFormat::X8Z24Unorm:
      info.texture_type = 0;
      swizzle(kSwizzleX, kSwizzleX, kSwizzleX, kSwizzleOne);
      info.depth = true;
      return info;
    case PixelFormat::B4G4R4A4Unorm:
      info.texture_type = 2;
      swizzle(kSwizzleY, kSwizzleZ, kSwizzleW, kSwizzleX);
      info.cpp = 2;
      return info;
    case PixelFormat::Count: break;
  }
  return {};
}

bool copy_raster_to_layout(ConstByteView source, uint64_t pitch, uint32_t cpp, uint32_t width, uint32_t height, Layout layout,
                           ByteView destination) {
  const Optional<LevelSize> size = layout_size(layout, cpp, width, height);
  if (!size.has_value() || destination.size() < size.value().bytes) [[unlikely]] return false;
  if (width == 0 || height == 0 || pitch < uint64_t{width} * cpp) [[unlikely]] return false;
  if (source.size() < pitch * (height - 1) + uint64_t{width} * cpp) [[unlikely]] return false;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const Optional<uint64_t> offset = element_offset(layout, cpp, width, height, x, y);
      if (!offset.has_value() || offset.value() + cpp > destination.size()) [[unlikely]] return false;
      if (!destination.subview(offset.value(), cpp).copy_from(source.subview(y * pitch + uint64_t{x} * cpp, cpp))) [[unlikely]] return false;
    }
  }
  return true;
}

}  // namespace hardware::vc4_v3d
