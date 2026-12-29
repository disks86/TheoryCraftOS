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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGraphicsDevice.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIcl3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRenderState.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_icl {

namespace g = graphics;
namespace st = intel_eu::shader_target;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kCodeAlign = 64;   // kernel start pointers are 64-byte aligned (3DSTATE_VS/PS DW1 bits 63:6)
constexpr uint32_t kSurfaceStateDwords = structure::render_surface_state::kLength;
constexpr uint32_t kSamplerDwords = 4;
constexpr uint32_t kBorderColourDwords = 4;
constexpr uint32_t kBindingTableEntries = intel_eu::kShaderTextureBindingBase + kGdTextureUnits;   // 8 targets, 16 textures

// The element of `hive` that `object` is (null for one of another device, a destroyed one, or null).
template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (!object) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

constexpr uint64_t align_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}

Optional<uint32_t> colour_format(g::Format format) {
  if (format == g::Format::B8G8R8A8Unorm) return format::kB8G8R8A8_UNORM;
  if (format == g::Format::R8G8B8A8Unorm) return format::kR8G8B8A8_UNORM;
  return Optional<uint32_t>();
}

uint32_t compare_of(g::CompareOp op) {
  namespace c = enums::gfx3d_compare_function;
  static constexpr uint32_t kTable[] = {c::kNever, c::kLess, c::kEqual, c::kLequal, c::kGreater, c::kNotequal, c::kGequal, c::kAlways};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < sizeof(kTable) / sizeof(kTable[0]) ? kTable[i] : c::kAlways;
}

// BlendFactor (the interface's order) to 3D_Color_Buffer_Blend_Factor.
uint32_t blend_factor_of(g::BlendFactor f) {
  namespace b = enums::gfx3d_color_buffer_blend_factor;
  static constexpr uint32_t kTable[] = {b::kZero,        b::kOne,           b::kSrcColor,      b::kInvSrcColor, b::kSrcAlpha,
                                        b::kInvSrcAlpha, b::kDstColor,      b::kInvDstColor,   b::kDstAlpha,    b::kInvDstAlpha,
                                        b::kSrcAlphaSaturate, b::kConstColor, b::kInvConstColor, b::kConstAlpha, b::kInvConstAlpha,
                                        b::kSrc1Color,   b::kInvSrc1Color,  b::kSrc1Alpha,     b::kInvSrc1Alpha};
  static_assert(sizeof(kTable) / sizeof(kTable[0]) == g::kBlendFactorCount);
  const uint32_t i = static_cast<uint32_t>(f);
  return i < g::kBlendFactorCount ? kTable[i] : b::kZero;
}

uint32_t blend_op_of(g::BlendOp op) {
  namespace b = enums::gfx3d_color_buffer_blend_function;
  static constexpr uint32_t kTable[] = {b::kAdd, b::kSubtract, b::kReverseSubtract, b::kMin, b::kMax};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < sizeof(kTable) / sizeof(kTable[0]) ? kTable[i] : b::kAdd;
}

uint32_t address_of(g::AddressMode mode) {
  namespace t = enums::texture_coordinate_mode;
  switch (mode) {
    case g::AddressMode::Repeat: return t::kWrap;
    case g::AddressMode::ClampToEdge: return t::kClamp;
    case g::AddressMode::MirrorRepeat: return t::kMirror;
    case g::AddressMode::ClampToBorder: return t::kClampBorder;
    case g::AddressMode::MirrorOnce: return t::kMirrorOnce;
  }
  return t::kWrap;
}

float clamp_float(float v, float lo, float hi) {
  v = v < lo ? lo : v;
  return v > hi ? hi : v;
}

// A target without blending: source times one plus destination times zero (the factors must be valid values even when blending is off).
IclBlendTarget opaque_target(uint8_t write_mask) {
  namespace f = enums::gfx3d_color_buffer_blend_factor;
  IclBlendTarget t;
  t.src_color = t.src_alpha = f::kOne;
  t.dst_color = t.dst_alpha = f::kZero;
  t.color_op = t.alpha_op = enums::gfx3d_color_buffer_blend_function::kAdd;
  t.write_mask = write_mask;
  return t;
}

// The blend target of one BlendState (`legacy`: the pipeline's alpha_blend, source over destination, when the state is not custom).
IclBlendTarget blend_target_of(const g::BlendState& b, bool legacy) {
  namespace f = enums::gfx3d_color_buffer_blend_factor;
  IclBlendTarget t = opaque_target(0xF);
  if (!b.custom) {
    t.enable = legacy;
    t.src_color = f::kSrcAlpha;
    t.dst_color = f::kInvSrcAlpha;
    t.src_alpha = f::kOne;
    t.dst_alpha = f::kInvSrcAlpha;
    t.write_mask = 0xF;
    return t;
  }
  t.enable = b.enable;
  t.src_color = blend_factor_of(b.src_color);
  t.dst_color = blend_factor_of(b.dst_color);
  t.src_alpha = blend_factor_of(b.src_alpha);
  t.dst_alpha = blend_factor_of(b.dst_alpha);
  t.color_op = blend_op_of(b.color_op);
  t.alpha_op = blend_op_of(b.alpha_op);
  t.write_mask = static_cast<uint8_t>(b.write_mask & 0xFu);
  return t;
}

bool append_text(ByteBuffer& out, const char* text) { return out.append(StringView(text).bytes()); }

constexpr const char kClearVertexProgram[] = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
constexpr const char kClearFragmentProgram[] =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

// The standard sample positions in 1/16 pixel (Direct3D's patterns), for 11.4 step 11.
SamplePositions standard_sample_positions() {
  static constexpr uint8_t k4x[4] = {6, 14, 2, 10}, k4y[4] = {2, 6, 10, 14};
  static constexpr uint8_t k8x[8] = {9, 7, 13, 5, 3, 1, 11, 15}, k8y[8] = {5, 11, 9, 3, 13, 7, 15, 1};
  static constexpr uint8_t k16x[16] = {9, 7, 5, 12, 3, 10, 13, 11, 6, 8, 4, 2, 0, 15, 14, 1};
  static constexpr uint8_t k16y[16] = {9, 5, 10, 7, 6, 13, 11, 3, 14, 1, 2, 12, 8, 4, 15, 0};
  SamplePositions s{};
  s.x1[0] = s.y1[0] = 8;
  s.x2[0] = s.y2[0] = 12;
  s.x2[1] = s.y2[1] = 4;
  for (uint32_t i = 0; i < 4; ++i) s.x4[i] = k4x[i], s.y4[i] = k4y[i];
  for (uint32_t i = 0; i < 8; ++i) s.x8[i] = k8x[i], s.y8[i] = k8y[i];
  for (uint32_t i = 0; i < 16; ++i) s.x16[i] = k16x[i], s.y16[i] = k16y[i];
  return s;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not ready",      "not recorded", "bad pass",      "bad draw",
                                           "state refused", "texture refused", "shader refused", "too large",   "out of memory",
                                           "address space", "submit refused", "job failed",    "unsupported",   "no display"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- the address range ---------------------------------------------------------------------------------------------------------------------

void IclGdAddressRange::reset(uint64_t first, uint64_t end) {
  free_.clear();
  first = align_up(first, kPage);
  end &= ~(kPage - 1);
  if (end > first) (void)free_.push_back(Run{first, end - first});
}

bool IclGdAddressRange::take(uint64_t bytes, uint64_t align, uint64_t* address) {
  if (bytes == 0 || bytes > UINT64_MAX - kPage || align < kPage || (align & (align - 1)) != 0) [[unlikely]] return false;
  bytes = align_up(bytes, kPage);
  for (uint64_t i = 0; i < free_.count(); ++i) {
    Run& run = free_[i];
    const uint64_t start = align_up(run.start, align);
    const uint64_t skip = start - run.start;
    if (skip > run.length || bytes > run.length - skip) continue;
    const uint64_t after = run.length - skip - bytes;
    *address = start;
    if (skip == 0 && after == 0) return free_.remove_at(i);
    if (skip == 0) {
      run.start += bytes;
      run.length = after;
      return true;
    }
    run.length = skip;
    if (after != 0 && !free_.insert(i + 1, Run{start + bytes, after})) [[unlikely]] {
      run.length = skip + bytes + after;   // (as it was)
      return false;
    }
    return true;
  }
  return false;
}

bool IclGdAddressRange::give(uint64_t address, uint64_t bytes) {
  bytes = align_up(bytes, kPage);
  if (bytes == 0 || (address & (kPage - 1)) != 0 || address > UINT64_MAX - bytes) [[unlikely]] return false;
  uint64_t i = 0;
  while (i < free_.count() && free_[i].start < address) ++i;
  // Refuse a range that overlaps a free run (given twice, or never taken).
  if (i > 0 && free_[i - 1].start + free_[i - 1].length > address) [[unlikely]] return false;
  if (i < free_.count() && address + bytes > free_[i].start) [[unlikely]] return false;
  const bool join_before = i > 0 && free_[i - 1].start + free_[i - 1].length == address;
  const bool join_after = i < free_.count() && address + bytes == free_[i].start;
  if (join_before && join_after) {
    free_[i - 1].length += bytes + free_[i].length;
    return free_.remove_at(i);
  }
  if (join_before) {
    free_[i - 1].length += bytes;
    return true;
  }
  if (join_after) {
    free_[i].start = address;
    free_[i].length += bytes;
    return true;
  }
  return free_.insert(i, Run{address, bytes});
}

uint64_t IclGdAddressRange::free_bytes() const {
  uint64_t total = 0;
  for (const Run& run : free_) total += run.length;
  return total;
}

// --- layouts -------------------------------------------------------------------------------------------------------------------------------

bool icl_mip_layout(uint32_t width, uint32_t height, uint32_t levels, uint32_t bytes_per_element, IclMipLayout* out) {
  *out = IclMipLayout{};
  if (width == 0 || height == 0 || width > kGdMaxDimension || height > kGdMaxDimension || levels == 0 || levels > kGdMipLevels ||
      bytes_per_element == 0 || bytes_per_element > 16) [[unlikely]] {
    return false;
  }
  const uint32_t larger = width > height ? width : height;
  const uint32_t possible = 32u - static_cast<uint32_t>(__builtin_clz(larger));   // floor(log2) + 1
  if (levels > possible) [[unlikely]] return false;
  constexpr uint32_t kAlign = 4;   // HALIGN_4 / VALIGN_4 (Gen9 11.2, a colour surface without an auxiliary surface)
  auto aligned = [](uint32_t v) { return static_cast<uint32_t>(align_up(v, kAlign)); };
  uint32_t x = 0, y = 0, right_y = 0;
  uint32_t slice_w = 0, slice_h = 0;
  for (uint32_t k = 0; k < levels; ++k) {
    const uint32_t w = width >> k ? width >> k : 1, h = height >> k ? height >> k : 1;
    IclMipLevel& l = out->level[k];
    l.width = w;
    l.height = h;
    if (k == 0) {
      x = y = 0;
    } else if (k == 1) {
      x = 0;
      y = aligned(height);
      right_y = y;
    } else {
      x = aligned(width >> 1 ? width >> 1 : 1);   // to the right of level 1
      y = right_y;
    }
    l.x = x;
    l.y = y;
    if (k >= 2) right_y += aligned(h);
    const uint32_t r = x + aligned(w), b = y + aligned(h);
    slice_w = r > slice_w ? r : slice_w;
    slice_h = b > slice_h ? b : slice_h;
  }
  out->levels = levels;
  out->width = slice_w;
  out->height = slice_h;
  const uint64_t pitch = align_up(uint64_t{slice_w} * bytes_per_element, 64);
  if (pitch > (1u << 18)) [[unlikely]] return false;   // the pitch field (18 bits, minus one)
  out->pitch = static_cast<uint32_t>(pitch);
  out->bytes = pitch * slice_h + kPage;   // (11.2: the page the sampler may read past the last texel)
  return true;
}

bool icl_depth_layout(uint32_t width, uint32_t height, IclDepthLayout* out) {
  *out = IclDepthLayout{};
  if (width == 0 || height == 0 || width > kGdMaxDimension || height > kGdMaxDimension) [[unlikely]] return false;
  out->pitch = static_cast<uint32_t>(align_up(uint64_t{width} * 4, 128));
  out->bytes = uint64_t{out->pitch} * align_up(height, 32);
  return true;
}

bool icl_vertex_format(g::VertexFormat format, IclVertexFormat* out) {
  using namespace format;
  // By VertexFormat number: the 1, 2, 3 and 4 component forms of each type, then the packed ones.
  static constexpr uint16_t kTyped[12][4] = {
      {kR32_FLOAT, kR32G32_FLOAT, kR32G32B32_FLOAT, kR32G32B32A32_FLOAT},
      {kR8_UNORM, kR8G8_UNORM, kR8G8B8_UNORM, kR8G8B8A8_UNORM},
      {kR8_SNORM, kR8G8_SNORM, kR8G8B8_SNORM, kR8G8B8A8_SNORM},
      {kR8_UINT, kR8G8_UINT, kR8G8B8_UINT, kR8G8B8A8_UINT},
      {kR8_SINT, kR8G8_SINT, kR8G8B8_SINT, kR8G8B8A8_SINT},
      {kR16_UNORM, kR16G16_UNORM, kR16G16B16_UNORM, kR16G16B16A16_UNORM},
      {kR16_SNORM, kR16G16_SNORM, kR16G16B16_SNORM, kR16G16B16A16_SNORM},
      {kR16_UINT, kR16G16_UINT, kR16G16B16_UINT, kR16G16B16A16_UINT},
      {kR16_SINT, kR16G16_SINT, kR16G16B16_SINT, kR16G16B16A16_SINT},
      {kR16_FLOAT, kR16G16_FLOAT, kR16G16B16_FLOAT, kR16G16B16A16_FLOAT},
      {kR32_UINT, kR32G32_UINT, kR32G32B32_UINT, kR32G32B32A32_UINT},
      {kR32_SINT, kR32G32_SINT, kR32G32B32_SINT, kR32G32B32A32_SINT},
  };
  *out = IclVertexFormat{};
  const uint32_t n = static_cast<uint32_t>(format);
  if (n >= g::kVertexFormatCount) [[unlikely]] return false;
  out->integer = g::vertex_format_is_integer(format);
  out->components = g::vertex_format_components(format);
  if (!g::vertex_format_packed(format)) {
    out->format = kTyped[n / 4][n % 4];
  } else {
    switch (format) {
      case g::VertexFormat::Bgra8Unorm: out->format = kB8G8R8A8_UNORM; break;
      case g::VertexFormat::Rgb10A2Unorm: out->format = kR10G10B10A2_UNORM; break;
      case g::VertexFormat::Rgb10A2Uint: out->format = kR10G10B10A2_UINT; break;
      case g::VertexFormat::Rg11B10Float:
        out->format = kR11G11B10_FLOAT;
        out->components = 3;   // (A is 1)
        break;
      case g::VertexFormat::Bgrx8Unorm:
        out->format = kB8G8R8A8_UNORM;   // (the fourth byte is not read: the element supplies 1)
        out->components = 3;
        break;
      default: return false;
    }
  }
  return (caps_of(out->format) & kCapVertex) != 0;
}

// --- resources -----------------------------------------------------------------------------------------------------------------------------

class IntelIclGdBuffer final : public g::IBuffer {
 public:
  IntelIclGdBuffer() = default;
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory.view().first(size_); }
  void unmap() override { memory.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)others_unused;
    ByteView range;
    if (memory.view().try_subview(offset, size, &range)) driver::dma_clean(range);
    else memory.clean();
  }
  uint64_t va() const { return va_; }

  driver::DmaBuffer memory;
  uint64_t va_ = 0, size_ = 0;
};

class IntelIclGdImage final : public g::IImage {
 public:
  explicit IntelIclGdImage(const g::ImageDesc& desc) : desc_(desc) {}

  // The layout of a colour image (its levels) or of a D32Float depth target. False for what the device does not take.
  [[nodiscard]] bool describe() {
    const g::ImageDesc& d = desc_;
    if (d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension || d.extent.height > kGdMaxDimension || d.samples != 1 ||
        d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.stencil || d.centre_samples || d.mip_levels == 0) [[unlikely]] {
      return false;
    }
    if (d.format == g::Format::D32Float) {
      if (d.usage != g::kImageDepthAttachment || d.mip_levels != 1) [[unlikely]] return false;   // (no depth textures: not offered)
      IclDepthLayout layout;
      if (!icl_depth_layout(d.extent.width, d.extent.height, &layout)) [[unlikely]] return false;
      pitch_ = layout.pitch;
      bytes_ = layout.bytes;
      return true;
    }
    const Optional<uint32_t> f = colour_format(d.format);
    constexpr uint32_t kTaken = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
    if (!f || d.usage == 0 || (d.usage & ~kTaken) != 0) [[unlikely]] return false;
    if (d.mip_levels > 1 && (d.usage & g::kImageSampled) == 0) [[unlikely]] return false;
    surface_format_ = *f;
    if (!icl_mip_layout(d.extent.width, d.extent.height, d.mip_levels, 4, &mips_)) [[unlikely]] return false;
    pitch_ = mips_.pitch;
    bytes_ = mips_.bytes;
    return true;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return depth() ? 1 : mips_.levels; }
  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth() || level >= mips_.levels) [[unlikely]] return false;
    const IclMipLevel& l = mips_.level[level];
    const uint64_t count = uint64_t{l.width} * l.height;
    if (out.size() < count) [[unlikely]] return false;
    memory.invalidate();
    const ConstByteView bytes = memory.view();
    for (uint32_t y = 0; y < l.height; ++y) {
      const ConstByteView row = bytes.subview(uint64_t{l.y + y} * pitch_ + uint64_t{l.x} * 4, uint64_t{l.width} * 4);
      for (uint32_t x = 0; x < l.width; ++x) out[uint64_t{y} * l.width + x] = to_argb(load32(row, uint64_t{x} * 4));
    }
    return true;
  }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth() || level >= mips_.levels) [[unlikely]] return false;
    const IclMipLevel& l = mips_.level[level];
    if (pixels.size() != uint64_t{l.width} * l.height) [[unlikely]] return false;
    const ByteView bytes = memory.view();
    for (uint32_t y = 0; y < l.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{l.y + y} * pitch_ + uint64_t{l.x} * 4, uint64_t{l.width} * 4);
      for (uint32_t x = 0; x < l.width; ++x) store32(row, uint64_t{x} * 4, to_argb(pixels[uint64_t{y} * l.width + x]));
    }
    memory.clean();
    return true;
  }

  bool depth() const { return desc_.format == g::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t surface_format() const { return surface_format_; }
  uint32_t pitch() const { return pitch_; }
  uint64_t bytes() const { return bytes_; }
  uint64_t va() const { return va_; }
  const IclMipLayout& mips() const { return mips_; }

  driver::DmaBuffer memory;
  uint64_t va_ = 0;

 private:
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16;
  }

  g::ImageDesc desc_;
  uint32_t surface_format_ = 0;
  IclMipLayout mips_;
  uint32_t pitch_ = 0;
  uint64_t bytes_ = 0;
};

// A compiled program: where its kernel is (from instruction base) and what the back end says about it.
struct GdProgram {
  gpu::ShaderMetadata metadata;
  uint64_t code_offset = 0;
  uint32_t code_bytes = 0;
  uint32_t colour_targets = 1;   // the ShaderOptions::color_targets it was compiled for
};

class IntelIclGdShaderModule final : public g::IShaderModule {
 public:
  IntelIclGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;   // the TGSI program (a fragment program is compiled again for a pipeline with another target count)
  GdProgram program;

 private:
  g::ShaderStage stage_;
};

// What a pipeline programs, worked out once when it is made.
class IntelIclGdPipeline final : public g::IPipeline {
 public:
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  GdProgram vs, fs;
  IclVertexElement elements[kMaxVertexElements];
  uint32_t element_count = 0;
  uint32_t slot_stride[kGdVertexBuffers] = {};
  uint32_t slots_used = 0;                 // bit n: vertex buffer n is read
  uint32_t sgv_element = kSgvNone, vertex_id_component = kSgvNone, instance_id_component = kSgvNone;
  IclSbeInput sbe[kSbeMaxInputs];
  uint32_t sbe_count = 0;
  uint32_t vue_slots = 2;
  IclRasterState raster;
  bool depth_test = false, depth_write = false;
  uint32_t depth_compare = enums::gfx3d_compare_function::kLequal;
  IclBlendTarget blend[kGdColourTargets];
  float blend_constant[4] = {0, 0, 0, 0};
  uint32_t texture_count = 0;
  uint32_t samplers_used = 0;
  uint32_t scratch_bytes = 0;              // per thread, the larger of the two stages (a power of two from 1 KiB; 0: none)
};

// --- the device ----------------------------------------------------------------------------------------------------------------------------

// The bindings of a draw as the recording left them.
struct IntelIclGraphicsDevice::DrawState {
  const IntelIclGdPipeline* pipeline = nullptr;
  const IntelIclGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const IntelIclGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  const IntelIclGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  // The clear's own vertex buffer (absolute), used instead of `vertex` when set.
  uint64_t fixed_vertex_address = 0;
  uint32_t fixed_vertex_bytes = 0;
};

// One render pass being written.
struct IntelIclGraphicsDevice::Job {
  intel_mem::IntelMemCommandWriter w;
  uint64_t dynamic_used = 0, surface_used = 0;
  IntelIclGdImage* colour[kGdColourTargets] = {};
  uint32_t colour_count = 0;
  IntelIclGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t target_surface[kGdColourTargets] = {};   // surface state offsets of the targets (the null surface where none)
  uint32_t null_surface = 0;
  bool depth_emitted = false;
  IclDepthState last_depth;
  uint32_t draws = 0;
};

IntelIclGraphicsDevice::IntelIclGraphicsDevice(allocators::IAllocator& allocator, IntelIclGt& gt, const gpu::IShaderBackend& backend)
    : allocator_(allocator), gt_(gt), backend_(backend), addresses_(allocator, 0, 0), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {}

IntelIclGraphicsDevice::~IntelIclGraphicsDevice() { release_device_memory(); }

bool IntelIclGraphicsDevice::map_memory(driver::DmaBuffer& memory, uint64_t* address) {
  IntelIclPpgtt* ppgtt = gt_.ppgtt();
  if (!ppgtt) [[unlikely]] return fail(GdFailure::NotReady);
  uint64_t va = 0;
  if (!addresses_.take(memory.size(), kPage, &va)) [[unlikely]] return fail(GdFailure::AddressSpace);
  if (ppgtt->map(va, memory.bus(), align_up(memory.size(), kPage), intel_mem::CacheLevel::Cached) != MemStatus::Ok) [[unlikely]] {
    (void)addresses_.give(va, memory.size());
    return fail(GdFailure::AddressSpace);
  }
  *address = va;
  return true;
}

void IntelIclGraphicsDevice::unmap_memory(const driver::DmaBuffer& memory, uint64_t address) {
  if (address == 0) return;
  IntelIclPpgtt* ppgtt = gt_.ppgtt();
  if (ppgtt) (void)ppgtt->unmap(address, align_up(memory.size(), kPage));
  (void)addresses_.give(address, memory.size());
}

void IntelIclGraphicsDevice::release_device_memory() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) {
    IntelIclGdBuffer* b = buffers_.element(cursor);
    unmap_memory(b->memory, b->va_);
  }
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) {
    IntelIclGdImage* i = images_.element(cursor);
    unmap_memory(i->memory, i->va_);
  }
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  modules_.clear();
  recorders_.clear();
  clear_vs_ = nullptr;
  for (IntelIclGdShaderModule*& m : clear_fs_) m = nullptr;
  IntelIclPpgtt* ppgtt = gt_.ppgtt();
  if (ppgtt && job_mapped_) (void)ppgtt->unmap(kGdJobAddress, job_.size());
  if (ppgtt && code_mapped_) (void)ppgtt->unmap(kGdCodeAddress, code_.size());
  job_mapped_ = code_mapped_ = false;
  unmap_memory(scratch_, scratch_va_);
  scratch_va_ = 0;
  scratch_per_thread_ = 0;
  scratch_.release();
  job_.release();
  code_.release();
  code_used_ = 0;
  ready_ = false;
}

bool IntelIclGraphicsDevice::initialize() {
  begin_call();
  if (ready_) return true;
  IntelIclPpgtt* ppgtt = gt_.ppgtt();
  if (!gt_.running() || !ppgtt) [[unlikely]] return fail(GdFailure::NotReady);
  addresses_.reset(kGdResourceFirst, ppgtt->limit());
  bool ok = job_.allocate(allocator_, kGdJobBytes, kPage) && code_.allocate(allocator_, kGdCodeBytes, kPage);
  if (!ok) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  ok = ok && ppgtt->map(kGdJobAddress, job_.bus(), job_.size(), intel_mem::CacheLevel::Cached) == MemStatus::Ok;
  job_mapped_ = ok;
  ok = ok && ppgtt->map(kGdCodeAddress, code_.bus(), code_.size(), intel_mem::CacheLevel::Cached) == MemStatus::Ok;
  code_mapped_ = ok;
  if (!ok && failure_ == GdFailure::None) [[unlikely]] (void)fail(GdFailure::AddressSpace);
  if (ok) {
    clear_vs_ = modules_.emplace(allocator_, g::ShaderStage::Vertex);
    ok = clear_vs_ && append_text(clear_vs_->text, kClearVertexProgram) &&
         compile_into(*clear_vs_, g::ShaderStage::Vertex, clear_vs_->text.view(), 1);
    if (!ok && failure_ == GdFailure::None) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  }
  if (!ok) [[unlikely]] {
    const GdFailure why = failure_;
    const uint32_t line = failure_line_;
    release_device_memory();
    failure_ = why;
    failure_line_ = line;
    return false;
  }
  ready_ = true;
  return true;
}

g::DeviceInfo IntelIclGraphicsDevice::info() const {
  g::DeviceInfo d;
  const IclPlatform platform = gt_.device().platform();
  d.name = platform == IclPlatform::IceLake ? "Intel Gen11 (Ice Lake)" : platform == IclPlatform::ElkhartLake ? "Intel Gen11 (Elkhart Lake)"
                                                                                                                 : "Intel Gen11 (Jasper Lake)";
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend |
               g::kFeatureAddressModes | g::kFeatureVertexFormats;
  d.blend_constant = true;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColourTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  return d;
}

uint64_t IntelIclGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const IntelIclGdBuffer* b = owned(buffers_, buffer);
  return b ? b->va() : 0;
}
uint64_t IntelIclGraphicsDevice::gpu_address(const g::IImage* image) const {
  const IntelIclGdImage* i = owned(images_, image);
  return i ? i->va() : 0;
}
uint64_t IntelIclGraphicsDevice::code_offset(const g::IShaderModule* module) const {
  const IntelIclGdShaderModule* m = owned(modules_, module);
  return m ? m->program.code_offset : ~uint64_t{0};
}
ConstByteView IntelIclGraphicsDevice::last_batch() const {
  ConstByteView all = job_.view(), batch;
  return all.try_subview(kGdBatchOffset, last_batch_dwords_ * 4, &batch) ? batch : ConstByteView();
}

g::IBuffer* IntelIclGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  if (size == 0 || size > (uint64_t{1} << 32) || (usage & ~kTaken) != 0) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);   // (the VF's buffer size field is 32 bits)
    return nullptr;
  }
  IntelIclGdBuffer* buffer = buffers_.emplace();
  if (!buffer) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  buffer->size_ = size;
  if (!buffer->memory.allocate(allocator_, size, kPage)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!map_memory(buffer->memory, &buffer->va_)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  buffer->memory.clean();
  return buffer;
}

void IntelIclGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  IntelIclGdBuffer* b = owned(buffers_, buffer);
  if (!b) return;
  unmap_memory(b->memory, b->va_);
  (void)buffers_.erase(b);
}

g::IImage* IntelIclGraphicsDevice::create_image(const g::ImageDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  IntelIclGdImage* image = images_.emplace(desc);
  if (!image) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!image->describe()) [[unlikely]] {
    (void)images_.erase(image);
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  if (!image->memory.allocate(allocator_, image->bytes(), kPage)) [[unlikely]] {
    (void)images_.erase(image);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!map_memory(image->memory, &image->va_)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  image->memory.clean();
  return image;
}

void IntelIclGraphicsDevice::destroy_image(g::IImage* image) {
  IntelIclGdImage* i = owned(images_, image);
  if (!i) return;
  unmap_memory(i->memory, i->va_);
  (void)images_.erase(i);
}

// Code goes into the instruction heap one kernel after another, 64-byte aligned, with the back end's prefetch padding inside the heap after
// the last one. The space is taken back when no module and no pipeline of the caller's is left.
bool IntelIclGraphicsDevice::compile_into(IntelIclGdShaderModule& module, g::ShaderStage stage, ConstByteView text, uint32_t colour_targets) {
  shader_message_ = "";
  gpu::ShaderSource source;
  source.stage = stage == g::ShaderStage::Fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text);   // (TGSI text: bytes of characters)
  gpu::ShaderOptions options;
  options.color_targets = colour_targets;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_.compile(source, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return fail(error == gpu::ShaderError::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::ShaderRefused);
  }
  const uint32_t* t = binary.metadata.target;
  // The 3DSTATE_VS / 3DSTATE_PS this device writes: SIMD8 kernels, the pushed constants at the dispatch start register and the URB or setup
  // data right after them.
  if (t[st::kDispatchSimd] != 8 || t[st::kInputStart] != t[st::kConstantStart] + t[st::kConstantRegisters]) [[unlikely]] {
    shader_message_ = "the kernel's payload is not the SIMD8 layout this device programs";
    return fail(GdFailure::ShaderRefused);
  }
  const uint64_t bytes = binary.code.size();
  const uint64_t padding = t[st::kPrefetchPadding];
  const uint64_t start = align_up(code_used_, kCodeAlign);
  if (bytes == 0 || start > kGdCodeBytes || bytes > kGdCodeBytes - start || padding > kGdCodeBytes - start - bytes) [[unlikely]] {
    shader_message_ = "the instruction heap is full";
    return fail(GdFailure::TooLarge);
  }
  ByteView place = code_.view().subview(start, bytes + padding);
  if (!place.first(bytes).copy_from(binary.code.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
  place.subview(bytes, padding).fill(0);
  driver::dma_clean(place);
  module.program.metadata = binary.metadata;
  module.program.code_offset = start;
  module.program.code_bytes = static_cast<uint32_t>(bytes);
  module.program.colour_targets = colour_targets;
  code_used_ = start + bytes;
  return true;
}

g::IShaderModule* IntelIclGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  if ((desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment programs";
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  IntelIclGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!append_text(module->text, desc.tgsi)) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    (void)modules_.erase(module);
    return nullptr;
  }
  if (!compile_into(*module, desc.stage, module->text.view(), 1)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void IntelIclGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  IntelIclGdShaderModule* m = owned(modules_, module);
  if (!m || m == clear_vs_) return;   // (the device's own programs stay)
  for (IntelIclGdShaderModule* p : clear_fs_)
    if (p == m) return;
  (void)modules_.erase(m);
  // Only the device's programs left: the heap after them is free again.
  uint32_t own = clear_vs_ ? 1 : 0;
  for (IntelIclGdShaderModule* p : clear_fs_) own += p != nullptr;
  if (pipelines_.count() == 0 && modules_.count() == own) {
    uint64_t end = 0;
    ObjectCursor cursor;
    for (bool more = modules_.first(&cursor); more; more = modules_.next(&cursor)) {
      const GdProgram& p = modules_.element(cursor)->program;
      end = p.code_offset + p.code_bytes > end ? p.code_offset + p.code_bytes : end;
    }
    code_used_ = end;
  }
}

bool IntelIclGraphicsDevice::ensure_scratch(uint32_t per_thread_bytes) {
  if (per_thread_bytes <= scratch_per_thread_) return true;
  // 11.1 sizes scratch space for 64 thread IDs per subslice; the 3D stages are given the same (status file, readings), and never
  // fewer than the VS's 364 threads.
  const IclTopology& topology = gt_.topology();
  uint64_t bytes = scratch_buffer_bytes(topology, per_thread_bytes);
  const uint64_t vs = uint64_t{512} * per_thread_bytes;
  bytes = bytes > vs ? bytes : vs;
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, bytes, kPage)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  uint64_t va = 0;
  if (!map_memory(memory, &va)) [[unlikely]] return false;
  unmap_memory(scratch_, scratch_va_);
  scratch_ = static_cast<driver::DmaBuffer&&>(memory);
  scratch_va_ = va;
  scratch_per_thread_ = per_thread_bytes;
  return true;
}

g::IPipeline* IntelIclGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  const IntelIclGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const IntelIclGdShaderModule* fs = owned(modules_, d.fragment_shader);
  if (!vs || vs->stage() != g::ShaderStage::Vertex || (d.fragment_shader && (!fs || fs->stage() != g::ShaderStage::Fragment))) [[unlikely]] {
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  // What the device does not offer (DeviceInfo): refused rather than ignored.
  auto any_dual_source = [&] {
    bool dual = d.blend.custom && d.blend.uses_dual_source();
    if (d.independent_blend)
      for (const g::BlendState& b : d.target_blend) dual = dual || (b.custom && b.uses_dual_source());
    return dual;
  };
  const bool unsupported = d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0 || d.multisample ||
                           d.alpha_to_coverage || d.stencil.enable || d.separate_back_stencil || d.clip_distances != 0 || d.cull_distances != 0 ||
                           d.conservative || d.fill_mode != g::FillMode::Solid || d.separate_back_fill || d.depth_bias.enabled() ||
                           d.depth_bias_modes != 0 || d.depth_bias_slope != 0.0f || d.depth_bias_units != 0.0f || d.logic_op_enable ||
                           d.line_mode != g::LineMode::Aliased || d.forced_samples != 0 || d.vertex_stores || d.fragment_stores ||
                           d.geometry_stores || d.tessellation_stores || d.points.enable || any_dual_source();
  if (unsupported || d.color_target_count == 0 || d.color_target_count > kGdColourTargets || d.texture_count > kGdTextureUnits ||
      d.attribute_count > g::kMaxVertexAttributes || d.varying_count > kGdVaryings) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  // The fragment program: the module's, compiled again for this pipeline's target count when it differs; no module: a program that writes
  // nothing (the clear program of the target count with every write masked).
  GdProgram fs_program;
  if (fs) {
    if (fs->program.colour_targets == d.color_target_count) {
      fs_program = fs->program;
    } else {
      IntelIclGdShaderModule again(allocator_, g::ShaderStage::Fragment);
      if (!compile_into(again, g::ShaderStage::Fragment, fs->text.view(), d.color_target_count)) [[unlikely]] return nullptr;
      fs_program = again.program;
    }
  } else {
    IntelIclGdShaderModule*& none = clear_fs_[d.color_target_count - 1];
    if (!none) {
      none = modules_.emplace(allocator_, g::ShaderStage::Fragment);
      if (!none || !append_text(none->text, kClearFragmentProgram) ||
          !compile_into(*none, g::ShaderStage::Fragment, none->text.view(), d.color_target_count)) [[unlikely]] {
        if (none) (void)modules_.erase(none);
        none = nullptr;
        if (failure_ == GdFailure::None) (void)fail(GdFailure::OutOfMemory);
        return nullptr;
      }
    }
    fs_program = none->program;
  }
  IntelIclGdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  auto refuse = [&](GdFailure why, const char* message = nullptr) -> g::IPipeline* {
    (void)pipelines_.erase(p);
    if (message) shader_message_ = message;
    (void)fail(why);
    return nullptr;
  };
  p->vs = vs->program;
  p->fs = fs_program;
  const gpu::ShaderMetadata& vm = p->vs.metadata;
  const gpu::ShaderMetadata& fm = p->fs.metadata;
  // --- Vertex elements: element k is the k-th vertex input that is not a system value (IntelEuShaderBackend.hpp), fed by the attribute at
  // that input's location; the VertexID / InstanceID element last.
  uint32_t k = 0;
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gcn::TgsiSemantic sem = vm.inputs[i].semantic;
    if (sem == gcn::TgsiSemantic::VertexId || sem == gcn::TgsiSemantic::Instance) continue;
    if (k >= kMaxVertexElements) [[unlikely]] return refuse(GdFailure::Unsupported, "more vertex elements than 3DSTATE_VERTEX_ELEMENTS holds");
    IclVertexElement& e = p->elements[k++];
    const g::VertexAttribute* a = nullptr;
    for (uint32_t j = 0; j < d.attribute_count; ++j)
      if (d.attributes[j].location == i) a = &d.attributes[j];
    namespace vc = enums::gfx3d_vertex_component_control;
    if (!a) {
      if ((vm.attributes_used >> i) & 1u) [[unlikely]] return refuse(GdFailure::StateRefused, "the vertex program reads an input no attribute feeds");
      e.valid = false;
      e.components[0] = e.components[1] = e.components[2] = vc::kStore0;
      e.components[3] = vc::kStore1Fp;
      continue;
    }
    IclVertexFormat f;
    if (a->slot >= kGdVertexBuffers || !icl_vertex_format(a->format, &f) || a->offset > 2047) [[unlikely]] {
      return refuse(GdFailure::Unsupported, "a vertex attribute the VF cannot read");
    }
    const uint32_t stride = a->slot == 0 ? d.vertex_stride : d.slot_strides[a->slot];
    if (stride > 2048) [[unlikely]] return refuse(GdFailure::Unsupported, "a vertex stride above 2048 bytes");
    if (a->per_instance && a->step_rate == 0) [[unlikely]] return refuse(GdFailure::Unsupported, "a per-instance step rate of 0");
    e.valid = true;
    e.buffer = a->slot;
    e.format = f.format;
    e.offset = a->offset;
    for (uint32_t c = 0; c < 4; ++c) e.components[c] = c < f.components ? vc::kStoreSrc : c < 3 ? vc::kStore0 : f.integer ? vc::kStore1Int : vc::kStore1Fp;
    e.per_instance = a->per_instance;
    e.step_rate = a->per_instance ? a->step_rate : 1;
    p->slot_stride[a->slot] = stride;
    p->slots_used |= 1u << a->slot;
  }
  if (vm.target[st::kSgvElement] != st::kNone) {
    if (k >= kMaxVertexElements) [[unlikely]] return refuse(GdFailure::Unsupported, "more vertex elements than 3DSTATE_VERTEX_ELEMENTS holds");
    IclVertexElement& e = p->elements[k];
    e.valid = false;
    for (uint32_t& c : e.components) c = enums::gfx3d_vertex_component_control::kStore0;
    p->sgv_element = k++;
    p->vertex_id_component = vm.target[st::kVertexIdComponent] == st::kNone ? kSgvNone : vm.target[st::kVertexIdComponent];
    p->instance_id_component = vm.target[st::kInstanceIdComponent] == st::kNone ? kSgvNone : vm.target[st::kInstanceIdComponent];
  }
  if (k != vm.target[st::kVertexElements]) [[unlikely]] return refuse(GdFailure::ShaderRefused, "the vertex elements do not match the kernel's payload");
  if (k == 0) [[unlikely]] return refuse(GdFailure::Unsupported, "a vertex program without inputs (the VF delivers at least one element)");
  p->element_count = k;
  // --- The fragment inputs: setup input n is the n-th interpolated input, read from the VUE slot of the vertex output of its semantic.
  p->vue_slots = vm.target[st::kVueSlots];
  p->sbe_count = fm.target[st::kSetupInputs];
  if (p->sbe_count > kSbeMaxInputs) [[unlikely]] return refuse(GdFailure::Unsupported, "more than 16 interpolated fragment inputs");
  for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fm.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= p->sbe_count) [[unlikely]] return refuse(GdFailure::ShaderRefused, "a fragment input outside the setup data");
    IclSbeInput& s = p->sbe[in.location];
    s.flat = in.flat;
    s.vue_slot = -1;
    for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vm.outputs[o];
      if (out.location != gpu::ShaderLink::kNoLocation && out.semantic == in.semantic && out.semantic_index == in.semantic_index) {
        s.vue_slot = out.location;
      }
    }
  }
  // --- Rasteriser, depth, blending.
  p->raster.cull = d.cull_mode == g::CullMode::Back ? IclCull::Back : d.cull_mode == g::CullMode::Front ? IclCull::Front : IclCull::None;
  p->raster.front_ccw = d.front_face == g::FrontFace::CounterClockwise;
  p->raster.depth_clip = d.depth_clip;
  p->raster.provoking_last = d.provoking_last;
  p->depth_test = d.depth_test;
  p->depth_write = d.depth_test && d.depth_write;
  p->depth_compare = compare_of(d.depth_compare);
  const bool masked = !fs;   // (no fragment program: nothing written to the targets)
  for (uint32_t t = 0; t < kGdColourTargets; ++t) {
    const g::BlendState& b = t > 0 && d.independent_blend ? d.target_blend[t - 1] : d.blend;
    p->blend[t] = blend_target_of(b, d.alpha_blend);
    if (masked) p->blend[t].write_mask = 0;
  }
  for (uint32_t c = 0; c < 4; ++c) p->blend_constant[c] = d.blend.constant[c];
  // --- Textures and scratch.
  p->texture_count = d.texture_count;
  p->samplers_used = fm.samplers_used;
  const uint32_t units = d.texture_count >= 32 ? ~0u : (1u << d.texture_count) - 1;
  if (fs && (p->samplers_used & ~units) != 0) [[unlikely]] return refuse(GdFailure::StateRefused, "the fragment program samples a unit the pipeline does not bind");
  if (vm.samplers_used != 0) [[unlikely]] return refuse(GdFailure::Unsupported, "texture lookups in the vertex program");
  const uint32_t scratch = vm.target[st::kScratchBytes] > fm.target[st::kScratchBytes] ? vm.target[st::kScratchBytes] : fm.target[st::kScratchBytes];
  if (scratch != 0) {
    uint32_t per_thread = 1024;
    while (per_thread < scratch && per_thread < (2u << 20)) per_thread <<= 1;
    if (per_thread < scratch) [[unlikely]] return refuse(GdFailure::TooLarge, "more scratch space than a thread can have");
    if (!ensure_scratch(per_thread)) [[unlikely]] return refuse(failure_ == GdFailure::None ? GdFailure::OutOfMemory : failure_);
    p->scratch_bytes = per_thread;
  }
  return p;
}

void IntelIclGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  IntelIclGdPipeline* p = owned(pipelines_, pipeline);
  if (p) (void)pipelines_.erase(p);
}

g::ICommandBuffer* IntelIclGraphicsDevice::create_command_buffer() {
  begin_call();
  IntelIclGdCommands* commands = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (!commands) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  return commands;
}

void IntelIclGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  IntelIclGdCommands* c = owned(recorders_, commands);
  if (c) (void)recorders_.erase(c);
}

bool IntelIclGraphicsDevice::present(g::IImage* image) {
  begin_call();
  IntelIclGdImage* i = owned(images_, image);
  IGraphicsProcessingUnit* display = display_source_ ? display_source_(display_context_) : nullptr;
  if (!ready_ || !i || !display || (i->usage() & g::kImagePresent) == 0 || i->depth()) [[unlikely]] return fail(GdFailure::NoDisplay);
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!i->read_pixels(pixels.view())) [[unlikely]] return fail(GdFailure::NoDisplay);
  display->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display->present();
  return true;
}

// --- recording to jobs ---------------------------------------------------------------------------------------------------------------------

bool IntelIclGraphicsDevice::dynamic_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset) {
  const uint64_t start = align_up(job.dynamic_used, align);
  if (start > kGdDynamicBytes || bytes > kGdDynamicBytes - start) [[unlikely]] return fail(GdFailure::TooLarge);
  ByteView bytes_view = job_.view().subview(kGdDynamicOffset + start, bytes);
  bytes_view.fill(0);
  *view = bytes_view.cast<uint32_t>();
  *offset = static_cast<uint32_t>(start);
  job.dynamic_used = start + bytes;
  return true;
}

bool IntelIclGraphicsDevice::surface_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset) {
  const uint64_t start = align_up(job.surface_used, align);
  if (start > kGdSurfaceBytes || bytes > kGdSurfaceBytes - start) [[unlikely]] return fail(GdFailure::TooLarge);
  ByteView bytes_view = job_.view().subview(start, bytes);
  bytes_view.fill(0);
  *view = bytes_view.cast<uint32_t>();
  *offset = static_cast<uint32_t>(start);
  job.surface_used = start + bytes;
  return true;
}

bool IntelIclGraphicsDevice::begin_job(Job& job, const g::RenderPassBegin& pass) {
  // The targets: colour targets 0 .. n-1 without gaps (the first present image sets the size), then the depth image.
  bool gap = false;
  for (uint32_t i = 0; i < kGdColourTargets; ++i) {
    g::IImage* given = i == 0 ? pass.color : pass.extra_colors[i - 1];
    if (!given) {
      gap = true;
      continue;
    }
    IntelIclGdImage* image = owned(images_, given);
    if (gap || !image || image->depth() || (image->usage() & g::kImageColorAttachment) == 0) [[unlikely]] return fail(GdFailure::BadPass);
    job.colour[job.colour_count++] = image;
  }
  if (pass.depth) {
    job.depth = owned(images_, pass.depth);
    if (!job.depth || !job.depth->depth()) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (job.colour_count == 0 && !job.depth) [[unlikely]] return fail(GdFailure::BadPass);
  const g::Extent2D size = job.colour_count ? job.colour[0]->extent() : job.depth->extent();
  job.width = size.width;
  job.height = size.height;
  for (uint32_t i = 0; i < job.colour_count; ++i)
    if (job.colour[i]->extent().width != size.width || job.colour[i]->extent().height != size.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (job.depth && (job.depth->extent().width != size.width || job.depth->extent().height != size.height)) [[unlikely]] return fail(GdFailure::BadPass);
  for (uint32_t i = 0; i <= kGdColourTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  // The batch: the 11.4 initialisation, then the "set once" packets.
  job.w = intel_mem::IntelMemCommandWriter(job_.view().subview(kGdBatchOffset, kGdBatchBytes).cast<uint32_t>());
  ArrayView<uint32_t> hash, scratch;
  uint32_t hash_offset = 0, scratch_offset = 0;
  if (!dynamic_alloc(job, 32 * 4, 64, &hash, &hash_offset) || !dynamic_alloc(job, 8, 8, &scratch, &scratch_offset)) [[unlikely]] return false;
  const SamplePositions samples = standard_sample_positions();
  RenderInitConfig c;
  c.platform_repacking = gt_.device().facts().disable_repacking;
  c.bases.surface_state = kGdJobAddress;
  c.bases.dynamic_state = kGdJobAddress + kGdDynamicOffset;
  c.bases.dynamic_state_pages = static_cast<uint32_t>(kGdDynamicBytes / kPage);
  c.bases.instruction = kGdCodeAddress;
  c.bases.instruction_pages = static_cast<uint32_t>(kGdCodeBytes / kPage);
  c.scratch_address = kGdJobAddress + kGdDynamicOffset + scratch_offset;
  c.topology = &gt_.topology();
  c.hash_table = hash;
  c.hash_table_offset = hash_offset;
  c.samples = &samples;
  c.drawing_width = job.width;
  c.drawing_height = job.height;
  if (emit_context_init(job.w, c) != MemStatus::Ok || emit_static_3d(job.w) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  // The surface states of the targets (they stay for every draw of the pass: no render target rebinding, 11.5) and the null surface.
  ArrayView<uint32_t> view;
  if (!surface_alloc(job, kSurfaceStateDwords * 4, 64, &view, &job.null_surface)) [[unlikely]] return false;
  build_null_surface_state(view);
  for (uint32_t i = 0; i < kGdColourTargets; ++i) {
    job.target_surface[i] = job.null_surface;
    if (i >= job.colour_count) continue;
    IclSurface s;
    s.address = job.colour[i]->va();
    s.format = job.colour[i]->surface_format();
    s.width = job.width;
    s.height = job.height;
    s.pitch = job.colour[i]->pitch();
    s.render_target = true;
    s.mocs = kMocsDriverOwned;
    if (!surface_alloc(job, kSurfaceStateDwords * 4, 64, &view, &job.target_surface[i])) [[unlikely]] return false;
    if (!build_surface_state(s, view)) [[unlikely]] return fail(GdFailure::StateRefused);
  }
  return true;
}

// The clear as a draw: one triangle that covers the targets (NDC (-1,-1), (3,-1), (-1,3) at the clear depth), the fragment program that writes
// CONST[0] to every target, colour writes masked off when the colour is not cleared, the depth written with the test Always when it is.
bool IntelIclGraphicsDevice::clear_targets(Job& job, const g::RenderPassBegin& pass) {
  const bool colour = pass.clear_color && job.colour_count > 0;
  const bool depth = pass.clear_depth && job.depth;
  if (!colour && !depth) return true;
  const uint32_t targets = job.colour_count ? job.colour_count : 1;
  IntelIclGdShaderModule*& fs = clear_fs_[targets - 1];
  if (!fs) {
    fs = modules_.emplace(allocator_, g::ShaderStage::Fragment);
    if (!fs || !append_text(fs->text, kClearFragmentProgram) || !compile_into(*fs, g::ShaderStage::Fragment, fs->text.view(), targets)) [[unlikely]] {
      if (fs) (void)modules_.erase(fs);
      fs = nullptr;
      return failure_ == GdFailure::None ? fail(GdFailure::OutOfMemory) : false;
    }
  }
  IntelIclGdPipeline p;
  p.vs = clear_vs_->program;
  p.fs = fs->program;
  namespace vc = enums::gfx3d_vertex_component_control;
  p.elements[0].format = format::kR32G32B32A32_FLOAT;
  for (uint32_t& c : p.elements[0].components) c = vc::kStoreSrc;
  p.element_count = 1;
  p.slot_stride[0] = 16;
  p.slots_used = 1;
  p.vue_slots = p.vs.metadata.target[st::kVueSlots];
  p.raster.cull = IclCull::None;
  p.raster.depth_clip = false;
  p.depth_test = depth;
  p.depth_write = depth;
  p.depth_compare = enums::gfx3d_compare_function::kAlways;
  for (IclBlendTarget& b : p.blend) b = opaque_target(colour ? 0xF : 0);
  // The vertices and the colour.
  ArrayView<uint32_t> vertices;
  uint32_t vertex_offset = 0;
  if (!dynamic_alloc(job, 3 * 16, 64, &vertices, &vertex_offset)) [[unlikely]] return false;
  const float z = clamp_float(pass.clear_depth_value, 0.0f, 1.0f);
  const float corners[3][2] = {{-1.0f, -1.0f}, {3.0f, -1.0f}, {-1.0f, 3.0f}};
  for (uint32_t v = 0; v < 3; ++v) {
    vertices[v * 4 + 0] = __builtin_bit_cast(uint32_t, corners[v][0]);
    vertices[v * 4 + 1] = __builtin_bit_cast(uint32_t, corners[v][1]);
    vertices[v * 4 + 2] = __builtin_bit_cast(uint32_t, z);
    vertices[v * 4 + 3] = __builtin_bit_cast(uint32_t, 1.0f);
  }
  const float rgba[4] = {pass.clear_color_value.x, pass.clear_color_value.y, pass.clear_color_value.z, pass.clear_color_value.w};
  DrawState s;
  s.constants = floats_as_bytes(ArrayView<const float>(rgba, 4));
  s.fixed_vertex_address = kGdJobAddress + kGdDynamicOffset + vertex_offset;
  s.fixed_vertex_bytes = 3 * 16;
  s.viewport = g::Viewport{0, 0, static_cast<float>(job.width), static_cast<float>(job.height), 0, 1};
  return write_draw(job, s, p, nullptr);
}

// Every packet of a draw, from the URB to 3DPRIMITIVE (`draw` null: the clear's three vertices).
bool IntelIclGraphicsDevice::write_draw(Job& job, const DrawState& s, const IntelIclGdPipeline& p, const g::RecordedCommand* draw) {
  intel_mem::IntelMemCommandWriter& w = job.w;
  const uint32_t* vt = p.vs.metadata.target;
  const uint32_t* ft = p.fs.metadata.target;
  auto ok = [&](MemStatus status) { return status == MemStatus::Ok ? true : fail(status == MemStatus::NoSpace ? GdFailure::TooLarge : GdFailure::StateRefused); };
  // The draw itself first: its checks decide whether anything is written.
  IclDraw d;
  d.instances = 1;
  bool indexed = false;
  uint64_t index_address = 0;
  uint32_t index_size = 0;
  if (draw) {
    indexed = draw->type == g::RecordedCommand::Type::DrawIndexed;
    if (draw->count == 0 || draw->instance_count == 0) return true;   // (nothing to draw)
    switch (s.topology) {
      case g::PrimitiveTopology::TriangleList: d.topology = enums::gfx3d_prim_topo_type::kTrilist; break;
      case g::PrimitiveTopology::LineList: d.topology = enums::gfx3d_prim_topo_type::kLinelist; break;
      case g::PrimitiveTopology::PointList: d.topology = enums::gfx3d_prim_topo_type::kPointlist; break;
      default: return fail(GdFailure::Unsupported);
    }
    d.indexed = indexed;
    d.count = draw->count;
    d.first = draw->first;
    d.base_vertex = draw->vertex_offset;
    d.instances = draw->instance_count;
    d.first_instance = draw->first_instance;
    if (indexed) {
      if (!s.index || s.index_offset >= s.index->size()) [[unlikely]] return fail(GdFailure::BadDraw);
      const uint64_t unit = s.index_type == g::IndexType::Uint32 ? 4 : 2;
      const uint64_t available = (s.index->size() - s.index_offset) / unit;
      if (s.index_offset % unit != 0 || draw->first > available || draw->count > available - draw->first) [[unlikely]] return fail(GdFailure::BadDraw);
      index_address = s.index->va() + s.index_offset;
      index_size = static_cast<uint32_t>(s.index->size() - s.index_offset);
    }
  } else {
    d.topology = enums::gfx3d_prim_topo_type::kTrilist;
    d.count = 3;
  }
  IclVertexBuffer buffers[kGdVertexBuffers];
  uint32_t buffer_count = 0;
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if (((p.slots_used >> slot) & 1u) == 0) continue;
    IclVertexBuffer& b = buffers[buffer_count++];
    b.index = slot;
    b.pitch = p.slot_stride[slot];
    b.mocs = kMocsDriverOwned;
    if (s.fixed_vertex_address) {
      b.address = s.fixed_vertex_address;
      b.size = s.fixed_vertex_bytes;
      continue;
    }
    const IntelIclGdBuffer* vb = s.vertex[slot];
    if (!vb || s.vertex_offset[slot] >= vb->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    b.address = vb->va() + s.vertex_offset[slot];
    b.size = static_cast<uint32_t>(vb->size() - s.vertex_offset[slot]);
  }
  // URB and the shader stages.
  IclUrbPlan plan;
  if (!ok(plan_urb(gt_.topology(), p.vue_slots * 16, &plan)) || !ok(emit_urb(w, plan))) [[unlikely]] return false;
  IclVsState vs;
  vs.kernel_offset = p.vs.code_offset;
  vs.urb_read_length = (p.element_count + 1) / 2;
  vs.grf_start = vt[st::kConstantStart];
  vs.vue_slots = p.vue_slots;
  IclPsState ps;
  ps.kernel_offset = p.fs.code_offset;
  ps.binding_entries = intel_eu::kShaderTextureBindingBase + p.texture_count;
  ps.grf_start = ft[st::kConstantStart];
  ps.push_constants = ft[st::kConstantRegisters] != 0;
  ps.barycentric_modes = ft[st::kBarycentricModes];
  ps.source_depth = ft[st::kSourceDepth] != 0;
  ps.source_w = ft[st::kSourceW] != 0;
  ps.kills = ft[st::kKills] != 0;
  ps.computed_depth = ft[st::kComputedDepth] != 0;
  ps.writes_render_target = ft[st::kRenderTargetMask] != 0;
  ps.attributes = ft[st::kSetupInputs] != 0;
  if (p.scratch_bytes != 0) {
    uint32_t encoding = 0;
    if (!ok(scratch_space_encoding(p.scratch_bytes, &encoding))) [[unlikely]] return false;
    if (vt[st::kScratchBytes]) vs.scratch_encoding = encoding, vs.scratch_offset = scratch_va_;
    if (ft[st::kScratchBytes]) ps.scratch_encoding = encoding, ps.scratch_offset = scratch_va_;
  }
  if (!ok(emit_vs(w, vs)) || !ok(emit_disabled_stages(w)) || !ok(emit_sbe(w, ArrayView<const IclSbeInput>(p.sbe, p.sbe_count), p.vue_slots)) ||
      !ok(emit_ps(w, ps)) || !ok(emit_raster(w, p.raster))) [[unlikely]] {
    return false;
  }
  // Viewport and scissor (the whole target when none was set).
  const g::Viewport& v = s.has_viewport ? s.viewport : g::Viewport{0, 0, static_cast<float>(job.width), static_cast<float>(job.height), 0, 1};
  IclViewport iv{v.x, v.y, v.width, v.height, v.min_depth, v.max_depth};
  ArrayView<uint32_t> sf_clip, cc, scissor;
  uint32_t sf_clip_offset = 0, cc_offset = 0, scissor_offset = 0;
  if (!dynamic_alloc(job, structure::sf_clip_viewport::kLength * 4, 64, &sf_clip, &sf_clip_offset) ||
      !dynamic_alloc(job, structure::cc_viewport::kLength * 4, 32, &cc, &cc_offset) || !dynamic_alloc(job, 8, 64, &scissor, &scissor_offset)) [[unlikely]] {
    return false;
  }
  int32_t sx = 0, sy = 0;
  uint32_t sw = job.width, sh = job.height;
  if (s.has_scissor) {
    sx = s.scissor.x;
    sy = s.scissor.y;
    sw = s.scissor.width;
    sh = s.scissor.height;
  }
  if (!build_sf_clip_viewport(iv, sf_clip) || !build_cc_viewport(iv, cc) || !build_scissor(sx, sy, sw, sh, scissor)) [[unlikely]] {
    return fail(GdFailure::StateRefused);
  }
  if (!ok(emit_viewport_pointers(w, sf_clip_offset, cc_offset, scissor_offset))) [[unlikely]] return false;
  // Blending.
  const uint32_t targets = job.colour_count ? job.colour_count : 1;
  ArrayView<uint32_t> blend, calc;
  uint32_t blend_offset = 0, calc_offset = 0;
  if (!dynamic_alloc(job, (1 + 2 * uint64_t{targets}) * 4, 64, &blend, &blend_offset) ||
      !dynamic_alloc(job, structure::color_calc_state::kLength * 4, 64, &calc, &calc_offset)) [[unlikely]] {
    return false;
  }
  if (!build_blend_state(ArrayView<const IclBlendTarget>(p.blend, targets), blend) || !build_color_calc_state(p.blend_constant, calc)) [[unlikely]] {
    return fail(GdFailure::StateRefused);
  }
  if (!ok(emit_blend(w, blend_offset, calc_offset, p.blend[0], job.colour_count > 0))) [[unlikely]] return false;
  // Depth: the buffer stays for the pass; a change of the test is preceded by a depth stall and flush (status file, readings).
  IclDepthState depth;
  if (job.depth) {
    depth.address = job.depth->va();
    depth.pitch = job.depth->pitch();
    depth.width = job.width;
    depth.height = job.height;
    depth.mocs = kMocsDriverOwned;
    depth.test = p.depth_test;
    depth.write = p.depth_write;
    depth.compare = p.depth_compare;
  }
  const bool same = job.depth_emitted && depth.test == job.last_depth.test && depth.write == job.last_depth.write &&
                    depth.compare == job.last_depth.compare;
  if (!same) {
    if (job.depth_emitted &&
        !ok(emit_pipe_control(w, intel_mem::cmd::kPipeControlDepthStall | intel_mem::cmd::kPipeControlDepthCacheFlush))) [[unlikely]] {
      return false;
    }
    if (!ok(emit_depth(w, depth))) [[unlikely]] return false;
    job.depth_emitted = true;
    job.last_depth = depth;
  }
  // Push constants: one block both stages read from its start (absolute addresses, 11.4 step 7), zero past what was pushed.
  IclConstants constants;
  constants.mocs = kMocsDriverOwned;
  const uint32_t vs_registers = vt[st::kConstantRegisters], ps_registers = ft[st::kConstantRegisters];
  const uint32_t registers = vs_registers > ps_registers ? vs_registers : ps_registers;
  if (registers != 0) {
    ArrayView<uint32_t> block;
    uint32_t block_offset = 0;
    if (!dynamic_alloc(job, uint64_t{registers} * 32, 64, &block, &block_offset)) [[unlikely]] return false;
    ByteView bytes = words_as_writable_bytes(block);
    const uint64_t n = s.constants.size() < bytes.size() ? s.constants.size() : bytes.size();
    if (!bytes.first(n).copy_from(s.constants.first(n))) [[unlikely]] return fail(GdFailure::StateRefused);
    const uint64_t address = kGdJobAddress + kGdDynamicOffset + block_offset;
    constants.vs_address = vs_registers ? address : 0;
    constants.vs_length = vs_registers;
    constants.ps_address = ps_registers ? address : 0;
    constants.ps_length = ps_registers;
  }
  // The binding table: targets 0 .. 7 (null surfaces past the pass's), then the textures.
  ArrayView<uint32_t> table;
  uint32_t table_offset = 0;
  if (!surface_alloc(job, uint64_t{kBindingTableEntries} * 4, 32, &table, &table_offset)) [[unlikely]] return false;
  for (uint32_t i = 0; i < kGdColourTargets; ++i)
    if (!build_binding_entry(job.target_surface[i], &table[i])) [[unlikely]] return fail(GdFailure::StateRefused);
  uint32_t null_entry = 0;
  if (!build_binding_entry(job.null_surface, &null_entry)) [[unlikely]] return fail(GdFailure::StateRefused);
  for (uint32_t i = 0; i < kGdTextureUnits; ++i) table[intel_eu::kShaderTextureBindingBase + i] = null_entry;
  ArrayView<uint32_t> samplers;
  uint32_t sampler_offset = 0;
  if (p.texture_count != 0 && !dynamic_alloc(job, uint64_t{p.texture_count} * kSamplerDwords * 4, 32, &samplers, &sampler_offset)) [[unlikely]] {
    return false;
  }
  for (uint32_t u = 0; u < p.texture_count; ++u) {
    const IntelIclGdImage* image = s.texture[u];
    if (!image || image->depth() || (image->usage() & g::kImageSampled) == 0) [[unlikely]] return fail(GdFailure::TextureRefused);
    const g::SamplerDesc& sd = s.sampler[u];
    if (sd.unnormalized || sd.reduction != g::SamplerReduction::Weighted) [[unlikely]] return fail(GdFailure::TextureRefused);
    IclSurface surface;
    surface.address = image->va();
    surface.format = image->surface_format();
    surface.width = image->extent().width;
    surface.height = image->extent().height;
    surface.pitch = image->pitch();
    surface.levels = image->mips().levels;
    surface.mocs = kMocsDriverOwned;
    ArrayView<uint32_t> state;
    uint32_t state_offset = 0;
    if (!surface_alloc(job, kSurfaceStateDwords * 4, 64, &state, &state_offset)) [[unlikely]] return false;
    if (!build_surface_state(surface, state) || !build_binding_entry(state_offset, &table[intel_eu::kShaderTextureBindingBase + u])) [[unlikely]] {
      return fail(GdFailure::TextureRefused);
    }
    ArrayView<uint32_t> border;
    uint32_t border_offset = 0;
    if (!dynamic_alloc(job, kBorderColourDwords * 4, 64, &border, &border_offset)) [[unlikely]] return false;
    const g::Vec4 bc = g::sampler_border_value(sd);
    const float rgba[4] = {bc.x, bc.y, bc.z, bc.w};
    IclSampler sampler;
    sampler.linear_min = sd.filter == g::Filter::Linear || sd.max_anisotropy > 1;
    sampler.linear_mag = g::magnification_filter(sd) == g::Filter::Linear || sd.max_anisotropy > 1;
    namespace ss = structure::sampler_state;
    sampler.mip = sd.mip_filter == g::MipFilter::Linear ? ss::kMipModeFilter_Linear
                  : sd.mip_filter == g::MipFilter::Nearest ? ss::kMipModeFilter_Nearest
                                                           : ss::kMipModeFilter_None;
    sampler.address_u = address_of(sd.address_u);
    sampler.address_v = address_of(sd.address_v);
    sampler.address_w = address_of(g::AddressMode::Repeat);
    sampler.min_lod = clamp_float(sd.min_lod, 0.0f, 14.0f);
    sampler.max_lod = clamp_float(sd.max_lod, sampler.min_lod, 14.0f);
    sampler.lod_bias = clamp_float(sd.lod_bias, -16.0f, 15.99f);
    sampler.border_offset = border_offset;
    if (!build_border_color(rgba, border) || !build_sampler(sampler, samplers.subview(uint64_t{u} * kSamplerDwords, kSamplerDwords))) [[unlikely]] {
      return fail(GdFailure::TextureRefused);
    }
  }
  if (!ok(emit_constants_and_binding_tables(w, constants, table_offset, table_offset))) [[unlikely]] return false;
  if (p.texture_count != 0 && !ok(emit_ps_samplers(w, sampler_offset))) [[unlikely]] return false;
  // Vertex fetch and the draw.
  if (!ok(emit_vertex_buffers(w, ArrayView<const IclVertexBuffer>(buffers, buffer_count))) ||
      !ok(emit_vertex_elements(w, ArrayView<const IclVertexElement>(p.elements, p.element_count))) ||
      !ok(emit_sgvs(w, p.sgv_element == kSgvNone ? 0 : p.sgv_element, p.vertex_id_component, p.instance_id_component))) [[unlikely]] {
    return false;
  }
  if (indexed && !ok(emit_index_buffer(w, index_address, index_size, s.index_type == g::IndexType::Uint32, kMocsDriverOwned))) [[unlikely]] {
    return false;
  }
  if (!ok(emit_draw(w, d))) [[unlikely]] return false;
  ++job.draws;
  return true;
}

bool IntelIclGraphicsDevice::end_job(Job& job) {
  namespace pc = intel_mem::cmd;
  if (emit_pipe_control(job.w, pc::kPipeControlRenderTargetCacheFlush | pc::kPipeControlDepthCacheFlush | pc::kPipeControlDcFlushEnable |
                                   pc::kPipeControlCsStall) != MemStatus::Ok ||
      !job.w.emit(pc::kMiBatchBufferEnd) || !job.w.pad_to(2)) [[unlikely]] {
    return fail(GdFailure::TooLarge);
  }
  // What the CPU wrote, out to memory: the surface and dynamic state used, the commands.
  const ByteView memory = job_.view();
  driver::dma_clean(memory.first(job.surface_used));
  driver::dma_clean(memory.subview(kGdDynamicOffset, job.dynamic_used));
  driver::dma_clean(memory.subview(kGdBatchOffset, job.w.count() * 4));
  last_batch_dwords_ = job.w.count();
  last_draws_ = job.draws;
  IclRequest request;
  request.batch = kGdJobAddress + kGdBatchOffset;
  request.mode = intel_mem::BatchMode::User;
  // The caches and the TLB invalidated before the batch (mappings change between jobs), flushed after it.
  request.invalidate = true;
  request.flush = true;
  uint64_t fence = 0;
  if (gt_.submit_kernel(IclEngine::Rcs0, request, &fence) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++jobs_;
  if (gt_.wait(IclEngine::Rcs0, fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool IntelIclGraphicsDevice::submit(g::ICommandBuffer* commands) {
  begin_call();
  IntelIclGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !gt_.running()) [[unlikely]] return fail(GdFailure::NotReady);
  if (!recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  UniquePointer<Job> job;
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case g::RecordedCommand::Type::BeginRenderPass:
        if (job) [[unlikely]] return fail(GdFailure::BadPass);
        job = UniquePointer<Job>::make(allocator_);
        if (!job) [[unlikely]] return fail(GdFailure::OutOfMemory);
        if (!begin_job(*job, c.pass) || !clear_targets(*job, c.pass)) [[unlikely]] return false;
        break;
      case g::RecordedCommand::Type::EndRenderPass:
        if (!job) [[unlikely]] return fail(GdFailure::BadPass);
        if (!end_job(*job)) [[unlikely]] return false;
        job = UniquePointer<Job>();
        s.has_viewport = s.has_scissor = false;
        break;
      case g::RecordedCommand::Type::BindPipeline: s.pipeline = owned(pipelines_, c.pipeline); break;
      case g::RecordedCommand::Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        break;
      case g::RecordedCommand::Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      case g::RecordedCommand::Type::PushConstants: s.constants = recording->constants().subview(c.constants_offset, c.constants_size); break;
      case g::RecordedCommand::Type::BindTexture:
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        s.texture[c.unit] = owned(images_, c.image);
        s.sampler[c.unit] = c.sampler;
        if (c.has_view) {
          const IntelIclGdImage* image = s.texture[c.unit];
          const uint32_t levels = image ? image->mip_levels() : 0;
          if (!image || c.texture_view.kind != g::TextureKind::Texture2D || c.texture_view.base_level != 0 ||
              (c.texture_view.level_count != 0 && c.texture_view.level_count != levels) || c.texture_view.first_layer != 0) [[unlikely]] {
            return fail(GdFailure::Unsupported);   // (the surface state has no minimum LOD field here: views of all levels only)
          }
        }
        break;
      case g::RecordedCommand::Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetViewportAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] return fail(GdFailure::Unsupported);
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissorAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] return fail(GdFailure::Unsupported);
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetTopology: s.topology = c.topology; break;
      case g::RecordedCommand::Type::Draw:
      case g::RecordedCommand::Type::DrawIndexed:
        if (!job || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
        if (!write_draw(*job, s, *s.pipeline, &c)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);
    }
  }
  if (job) [[unlikely]] return fail(GdFailure::BadPass);   // (a pass that was never ended)
  return true;
}

}  // namespace hardware::intel_icl
