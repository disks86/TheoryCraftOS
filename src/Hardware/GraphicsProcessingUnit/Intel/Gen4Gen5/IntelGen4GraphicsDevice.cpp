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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4GraphicsDevice.hpp"
#include "Graphics/BlockCompression.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"

namespace hardware::intel_gen4 {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t kBpp = 4;   // every colour image (B8G8R8A8, R8G8B8A8) and the D32 depth image
constexpr uint32_t kStencilBpp = 8;   // D32_FLOAT_S8X24_UINT (11.14): the depth dword, then the stencil byte and 24 unused bits
// Bytes allocated after every buffer for the vertex fetcher: a three-component 8- or 16-bit integer attribute is fetched as its
// four-component form (attribute_format), which reads up to 2 bytes past the attribute's last byte.
constexpr uint64_t kFetchSlack = 4;
constexpr uint32_t kConstantRows = kGdPushConstantBytes / 16;

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
uint64_t read_le64(ConstByteView bytes, uint64_t at) { return uint64_t{read_le32(bytes, at)} | uint64_t{read_le32(bytes, at + 4)} << 32; }
void write_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}

void write_le64(ByteView bytes, uint64_t at, uint64_t value) {
  write_le32(bytes, at, static_cast<uint32_t>(value));
  write_le32(bytes, at + 4, static_cast<uint32_t>(value >> 32));
}
// A value of a 16-bit UNORM channel: clamped to 0 .. 1 (a NaN is 0) and rounded to the nearest code (no maths library in the kernel).
uint16_t unorm16_code(float v) {
  const float c = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;
  return static_cast<uint16_t>(c * 65535.0f + 0.5f);
}

// 0xAARRGGBB as an R8G8B8A8 image keeps it (bytes R, G, B, A: the little-endian word 0xAABBGGRR), and back (the same swap).
constexpr uint32_t swap_red_blue(uint32_t argb) { return (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16); }

// graphics::CompareOp (Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always) as 3D_Compare_Function (Always 0, Never 1,
// Less 2, ...): one more, modulo 8.
constexpr uint32_t compare_function(graphics::CompareOp op) { return (static_cast<uint32_t>(op) + 1u) & 7u; }

// graphics::BlendFactor as 3D_Color_Buffer_Blend_Factor (the dual-source factors are refused by create_graphics_pipeline).
namespace bf = enums::ColorBufferBlendFactor3d;
constexpr uint32_t kBlendFactors[15] = {
    bf::kZero,     bf::kOne,         bf::kSrcColor,         bf::kInvSrcColor, bf::kSrcAlpha,       bf::kInvSrcAlpha,  bf::kDstColor,     bf::kInvDstColor,
    bf::kDstAlpha, bf::kInvDstAlpha, bf::kSrcAlphaSaturate, bf::kConstColor,  bf::kInvConstColor, bf::kConstAlpha,   bf::kInvConstAlpha,
};
uint32_t blend_factor(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return i < 15 ? kBlendFactors[i] : bf::kZero;
}
// graphics::BlendOp (Add, Subtract, ReverseSubtract, Min, Max) is numbered as 3D_Color_Buffer_Blend_Function.
uint32_t blend_function(graphics::BlendOp op) { return static_cast<uint32_t>(op) <= 4 ? static_cast<uint32_t>(op) : 0u; }

// graphics::LogicOp as 3D_Logic_Op_Function (11.11). The hardware's value is the operation's truth table: bit 2s+d is the result bit for
// source bit s and destination bit d (COPY 0b1100, NOOP 0b1010), so it is computed from the interface's own definition of each operation.
constexpr uint32_t logic_function(graphics::LogicOp op) {
  uint32_t f = 0;
  for (uint32_t s = 0; s < 2; ++s)
    for (uint32_t dst = 0; dst < 2; ++dst) f |= (graphics::apply_logic_op(op, 0u - s, 0u - dst) & 1u) << (2 * s + dst);
  return f;
}
namespace lo = enums::LogicOpFunction3d;
static_assert(logic_function(graphics::LogicOp::Clear) == lo::kClear && logic_function(graphics::LogicOp::Set) == lo::kSet &&
              logic_function(graphics::LogicOp::Copy) == lo::kCopy && logic_function(graphics::LogicOp::CopyInverted) == lo::kCopyInverted &&
              logic_function(graphics::LogicOp::Noop) == lo::kNoop && logic_function(graphics::LogicOp::Invert) == lo::kInvert &&
              logic_function(graphics::LogicOp::And) == lo::kAnd && logic_function(graphics::LogicOp::Nand) == lo::kNand &&
              logic_function(graphics::LogicOp::Or) == lo::kOr && logic_function(graphics::LogicOp::Nor) == lo::kNor &&
              logic_function(graphics::LogicOp::Xor) == lo::kXor && logic_function(graphics::LogicOp::Equiv) == lo::kEquiv &&
              logic_function(graphics::LogicOp::AndReverse) == lo::kAndReverse &&
              logic_function(graphics::LogicOp::AndInverted) == lo::kAndInverted &&
              logic_function(graphics::LogicOp::OrReverse) == lo::kOrReverse && logic_function(graphics::LogicOp::OrInverted) == lo::kOrInverted,
              "the interface's logic operations and LOGICOP_* disagree");

TexWrap tex_wrap(graphics::AddressMode m) {
  switch (m) {
    case graphics::AddressMode::Repeat: return TexWrap::Repeat;
    case graphics::AddressMode::ClampToEdge: return TexWrap::ClampToEdge;
    case graphics::AddressMode::MirrorRepeat: return TexWrap::MirroredRepeat;
    case graphics::AddressMode::ClampToBorder: return TexWrap::ClampToBorder;
    case graphics::AddressMode::MirrorOnce: return TexWrap::MirrorOnce;
  }
  return TexWrap::Repeat;
}

// The fetch format of a vertex attribute (11.5); false for a format the fetcher cannot read at all. The packed formats are fetched
// directly (the VB column of the Formats companion has R10G10B10A2_UNORM, R10G10B10A2_UINT, R11G11B10_FLOAT and B8G8R8A8_UNORM on every
// chip; the 10-10-10-2 variants 11.5 fixes up in the kernel are the signed, scaled and BGRA ones, which graphics::VertexFormat does not
// have). Bgrx8Unorm is B8G8R8A8_UNORM with three components stored (the fourth control stores 1.0, so the X byte is never read into the
// shader). Three-component 8- and 16-bit integer formats and Half3 are fetched as their four-component form with W filled by the control
// (VertexFixup::Widen3To4): the fetch reads up to 2 bytes past the attribute, which kFetchSlack covers at the end of every buffer.
bool attribute_format(GenIndex gen, graphics::VertexFormat f, VertexFormatChoice* out) {
  using graphics::VertexFormat;
  const uint32_t v = static_cast<uint32_t>(f);
  if (graphics::vertex_format_packed(f)) {
    *out = VertexFormatChoice{};
    out->components = 4;
    switch (f) {
      case VertexFormat::Bgra8Unorm: out->format = format::kB8g8r8a8Unorm; break;
      case VertexFormat::Bgrx8Unorm: out->format = format::kB8g8r8a8Unorm; out->components = 3; break;
      case VertexFormat::Rgb10A2Unorm: out->format = format::kR10g10b10a2Unorm; break;
      case VertexFormat::Rgb10A2Uint: out->format = format::kR10g10b10a2Uint; out->integer = true; break;
      case VertexFormat::Rg11B10Float: out->format = format::kR11g11b10Float; out->components = 3; break;
      default: return false;
    }
    return vertex_format_supported(gen, out->format);
  }
  if (v > static_cast<uint32_t>(VertexFormat::Sint32x4)) [[unlikely]] return false;
  VertexBase base = VertexBase::Float;
  uint32_t bits = 32;
  const uint32_t components = (v & 3u) + 1u;
  if (v < 4) {
    base = VertexBase::Float;
  } else if (v < 20) {
    bits = 8;
    static constexpr VertexBase kBases[4] = {VertexBase::Unorm, VertexBase::Snorm, VertexBase::Uint, VertexBase::Sint};
    base = kBases[(v - 4) / 4];
  } else if (v < 36) {
    bits = 16;
    static constexpr VertexBase kBases[4] = {VertexBase::Unorm, VertexBase::Snorm, VertexBase::Uint, VertexBase::Sint};
    base = kBases[(v - 20) / 4];
  } else if (v < 40) {
    bits = 16;
    base = VertexBase::Float;
  } else {
    base = v < 44 ? VertexBase::Uint : VertexBase::Sint;
  }
  if (vertex_fetch_format(gen, base, bits, components, false, false, out) != MemStatus::Ok) return false;
  return out->fixup == VertexFixup::None || out->fixup == VertexFixup::Widen3To4;
}

// The element of `hive` that `object` (an interface pointer the caller passed) is, or null: found by comparing each element's interface
// address, so that a pointer that is not one of this device's objects is never cast to the device's type.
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

constexpr bool same_state(const intel_eu::Gen4FragmentState& a, const intel_eu::Gen4FragmentState& b) {
  return a.alpha_test == b.alpha_test && a.depth_write == b.depth_write && a.depth_test == b.depth_test && a.stencil_write == b.stencil_write &&
         a.stencil_test == b.stencil_test && a.line_aa == b.line_aa && a.statistics == b.statistics;
}

// The program variants of a pipeline (IntelGen4GdPipeline::programs).
enum ProgramVariant : uint32_t { kNoDepth = 0, kDepth = 1, kDepthCounted = 2, kStencil = 3, kStencilCounted = 4 };
constexpr uint32_t kProgramVariants = 5;

// graphics::StencilOp (Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap) as 3D_Stencil_Operation.
namespace so = enums::StencilOperation3d;
constexpr uint32_t kStencilOps[8] = {so::kKeep, so::kZero, so::kReplace, so::kIncrsat, so::kDecrsat, so::kInvert, so::kIncr, so::kDecr};
uint32_t stencil_op(graphics::StencilOp op) { return kStencilOps[static_cast<uint32_t>(op) & 7u]; }

// The pixel kernel's compile state for a CC state (the IZ index of the EU document's 11.12.9): the tests and writes CC has on.
intel_eu::Gen4FragmentState fragment_state(const CcStateDesc& cc, bool statistics) {
  intel_eu::Gen4FragmentState f;
  f.depth_test = cc.depth_test;
  f.depth_write = cc.depth_write;
  f.stencil_test = cc.stencil;
  // (encode_color_calc's rule: the write enable only with a nonzero write mask of an enabled face)
  f.stencil_write = cc.stencil && (cc.front.write_mask != 0 || (cc.two_sided && cc.back.write_mask != 0));
  f.statistics = statistics;
  return f;
}
// A colour calculator state with the stencil clear of 11.14 added: test ALWAYS, REPLACE with `value` on every outcome, every bit written.
CcStateDesc clear_stencil_state(CcStateDesc cc, uint8_t value) {
  cc.stencil = true;
  cc.two_sided = false;
  cc.front.function = enums::CompareFunction3d::kAlways;
  cc.front.fail = cc.front.depth_fail = cc.front.pass = so::kReplace;
  cc.front.reference = value;
  cc.front.test_mask = 0xFF;
  cc.front.write_mask = 0xFF;
  return cc;
}
constexpr bool tests_anything(const CcStateDesc& cc) { return cc.depth_test || cc.depth_write || cc.stencil; }

const char* kClearVertex = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
const char* kClearFragment = "FRAG\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
// Two triangles over the whole target in clip space (z 0, w 1; the viewport's z translation gives the clear depth).
constexpr float kClearRectangle[6][4] = {{-1, -1, 0, 1}, {1, -1, 0, 1}, {1, 1, 0, 1}, {-1, -1, 0, 1}, {1, 1, 0, 1}, {-1, 1, 0, 1}};

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not recorded",   "bad pass",     "bad draw",     "state refused", "texture refused",
                                           "out of memory", "submit refused", "batch failed", "unsupported command", "bad query"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources ---------------------------------------------------------------------------------------------------------------------------

class IntelGen4GdBuffer final : public graphics::IBuffer {
 public:
  IntelGen4GdBuffer(IntelGen4GraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~IntelGen4GdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_ + kFetchSlack, memory_) == MemStatus::Ok; }
  uint64_t size() const override { return size_; }
  // The bytes the vertex fetcher may read: the buffer and the slack after it (the end address given to Ironlake's fetcher).
  uint64_t fetch_size() const { return size_ + kFetchSlack; }
  // The memory the GPU reads (submit() waits for every batch, so no batch is running): what is written is cleaned out of the CPU's
  // caches by the next submit().
  ByteView map() override {
    cpu_dirty = true;
    return memory_.dma.view().first(size_);
  }
  void unmap() override {}
  // What the CPU sees, for reading (the GPU never writes buffers on this device).
  ConstByteView contents() const { return ConstByteView(memory_.dma.view()).first(size_); }
  uint32_t address() const { return memory_.gpu; }
  void clean() const { driver::dma_clean(ConstByteView(memory_.dma.view())); }

  bool cpu_dirty = false;

 private:
  IntelGen4GraphicsDevice& device_;
  uint64_t size_;
  GdMemory memory_;
};

class IntelGen4GdImage final : public graphics::IImage {
 public:
  IntelGen4GdImage(IntelGen4GraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~IntelGen4GdImage() { device_.release(memory_); }

  // Lays the image out (9.3; depth Y-tiled, 9.2) and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.centre_samples) [[unlikely]] return false;
    // The texture kinds (kFeatureTextureKinds, 9.3, 11.12): volumes of `layers` slices (the 3D layout), arrays of `layers` layers (the 2D
    // layout, QPitch apart) and cubes of six square faces (the 2D layout on Ironlake, the 3D layout on 965 and G4X). As the interface
    // defines them without kFeature2MipmappedLayers and kFeature2LayeredTargets: one level, sampled only.
    SurfaceKind kind = SurfaceKind::Surface2D;
    uint32_t slices = 1;
    switch (desc_.kind) {
      case graphics::TextureKind::Texture2D:
        if (desc_.layers != 1) [[unlikely]] return false;
        break;
      case graphics::TextureKind::Texture3D:
        kind = SurfaceKind::Surface3D;
        slices = desc_.layers;
        if (w > kGdMax3dDimension || h > kGdMax3dDimension) [[unlikely]] return false;
        break;
      case graphics::TextureKind::Texture2DArray:
        slices = desc_.layers;
        break;
      case graphics::TextureKind::TextureCube:
        kind = SurfaceKind::Cube;
        if (w != h) [[unlikely]] return false;
        break;
      default:
        return false;   // multisampled kinds and cube arrays: kFeatureMultisample and kFeature2MipmappedLayers are not offered
    }
    if (slices == 0 || slices > graphics::kMaxTextureLayers) [[unlikely]] return false;
    layers_ = graphics::image_layer_count(desc_.kind, slices);
    if (desc_.kind != graphics::TextureKind::Texture2D && (desc_.usage != graphics::kImageSampled || desc_.mip_levels != 1)) [[unlikely]] return false;
    // A stencil plane goes with a depth image only.
    if (desc_.stencil && desc_.format != Format::D32Float) [[unlikely]] return false;
    constexpr uint32_t kTaken = graphics::kImageColorAttachment | graphics::kImageDepthAttachment | graphics::kImagePresent | graphics::kImageSampled;
    const uint32_t usage = desc_.usage;
    if (usage == 0 || (usage & ~kTaken) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > SurfaceLayout::kMaxLevels) [[unlikely]]
      return false;
    SurfaceDesc s;
    s.kind = kind;
    s.width = w;
    s.height = h;
    s.depth = slices;   // (a cube's six faces are implied)
    s.levels = desc_.mip_levels;
    s.bytes_per_block = kBpp;
    if (desc_.format == Format::D32Float) {
      // A depth buffer only (limits.sampled_depth is clear): Y-tiled, one level.
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      tiling_ = Tiling::Y;
      // With a stencil plane: D32_FLOAT_S8X24_UINT, which keeps the 32-bit float depth of D32Float (11.14: stencil is part of the depth
      // buffer, there is no separate stencil buffer in use).
      stencil_ = desc_.stencil;
      s.bytes_per_block = stencil_ ? kStencilBpp : kBpp;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm || desc_.format == Format::B8G8R8A8Srgb ||
               desc_.format == Format::R8G8B8A8Srgb) {
      if ((usage & graphics::kImageDepthAttachment) != 0) [[unlikely]] return false;
      rgba_ = desc_.format == Format::R8G8B8A8Unorm || desc_.format == Format::R8G8B8A8Srgb;
      // The display scans out B8G8R8A8; the blitter copies bytes, so an R8G8B8A8 image cannot be presented. An sRGB image is presented
      // as its stored codes, which are the encoded colours the display shows (kFeatureSrgbFormats).
      if ((usage & graphics::kImagePresent) != 0 && rgba_) [[unlikely]] return false;
      // sRGB (kFeatureSrgbFormats): B8G8R8A8_UNORM_SRGB and R8G8B8A8_UNORM_SRGB, which every generation samples, filters, renders to and
      // blends (Formats companion): the sampler decodes the colour channels to linear values, the render-target write encodes them, and
      // blending works on the decoded destination. The CPU sees the stored codes (read_pixels, write_pixels), and the mip chain is
      // made from the codes as the software device makes it.
      srgb_ = graphics::is_srgb_format(desc_.format);
      tiling_ = Tiling::Linear;
    } else if (desc_.format == Format::R16G16B16A16Float || desc_.format == Format::R32G32B32A32Float || desc_.format == Format::R16G16B16A16Unorm) {
      // The wide formats (kFeatureFloatFormats on Ironlake, kFeatureUnorm16Formats on G4X and Ironlake: info()): R16G16B16A16_FLOAT,
      // R32G32B32A32_FLOAT and R16G16B16A16_UNORM, colour targets and textures of one level, read and written by the CPU as Vec4s.
      // Linear (a 128-bit target cannot be Y-tiled, 9.2 and quirk 33).
      const bool unorm16 = desc_.format == Format::R16G16B16A16Unorm;
      if ((unorm16 ? !device_.unorm16_formats_offered() : !device_.float_formats_offered()) || (usage & (graphics::kImageDepthAttachment | graphics::kImagePresent)) != 0 ||
          desc_.mip_levels != 1) [[unlikely]]
        return false;
      wide_ = unorm16 ? Wide::Unorm16 : (desc_.format == Format::R16G16B16A16Float ? Wide::Half : Wide::Float);
      bpp_ = wide_ == Wide::Float ? 16u : 8u;
      s.bytes_per_block = bpp_;
      tiling_ = Tiling::Linear;
    } else if (desc_.format >= Format::Bc1Unorm && desc_.format <= Format::Bc3Srgb) {
      // Block-compressed (kFeatureCompressedFormats): BC1_UNORM, BC2_UNORM, BC3_UNORM and their sRGB forms, which every generation
      // samples and filters (Formats companion). Sampled only, laid out in 4 x 4 blocks of 8 (BC1) or 16 bytes (9.3: each level aligned
      // to one block), linear, any number of levels; filled with write_compressed.
      if (usage != graphics::kImageSampled) [[unlikely]] return false;
      compressed_ = true;
      s.block_width = 4;
      s.block_height = 4;
      s.bytes_per_block = graphics::compressed_block_bytes(desc_.format);
      tiling_ = Tiling::Linear;
    } else {
      return false;
    }
    if (layout_surface(device_.group_, s, &layout_) != MemStatus::Ok) [[unlikely]] return false;
    uint64_t bytes = 0;
    if (surface_size(layout_, tiling_, &pitch_, &bytes) != MemStatus::Ok) [[unlikely]] return false;
    const SurfaceUse use = depth_ ? SurfaceUse::Depth : ((usage & graphics::kImageColorAttachment) != 0 ? SurfaceUse::RenderTarget : SurfaceUse::Texture);
    if (check_tiling(use, tiling_, pitch_, s.bytes_per_block) != MemStatus::Ok) [[unlikely]] return false;
    bytes_ = bytes;
    return device_.allocate(bytes, memory_) == MemStatus::Ok;
  }

  graphics::Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return desc_.mip_levels; }

  uint32_t layer_count() const override { return layers_; }
  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  // A layer of an array, a face of a cube (+X, -X, +Y, -Y, +Z, -Z) or a slice of a volume, each a 2D image of the extent (9.3's position
  // of the slice in the one level these images have).
  bool write_layer_pixels(uint32_t layer, ArrayView<const uint32_t> pixels) override {
    if (depth_ || wide_ != Wide::None || compressed_ || layer >= layers_) [[unlikely]] return false;
    if (pixels.size() != uint64_t{desc_.extent.width} * desc_.extent.height) [[unlikely]] return false;
    return write_rows(0, layer, 0, 0, desc_.extent.width, desc_.extent.height, pixels, desc_.extent.width);
  }
  bool read_layer_pixels(uint32_t layer, ArrayView<uint32_t> out) override {
    if (depth_ || wide_ != Wide::None || compressed_ || layer >= layers_) [[unlikely]] return false;
    return read_slice(0, layer, out);
  }
  bool write_layer_pixels_float(uint32_t layer, ArrayView<const graphics::Vec4> pixels) override { return write_slice_float(layer, pixels); }
  bool read_layer_pixels_float(uint32_t layer, ArrayView<graphics::Vec4> out) override { return read_slice_float(layer, out); }
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override {
    if (depth_ || wide_ != Wide::None || compressed_ || area.width == 0 || area.height == 0 || area.x < 0 || area.y < 0 || pitch < area.width) [[unlikely]] return false;
    const uint64_t x = static_cast<uint64_t>(area.x), y = static_cast<uint64_t>(area.y);
    if (x + area.width > desc_.extent.width || y + area.height > desc_.extent.height) [[unlikely]] return false;
    if (pixels.size() < uint64_t{pitch} * (area.height - 1) + area.width) [[unlikely]] return false;
    return write_rows(0, 0, static_cast<uint32_t>(x), static_cast<uint32_t>(y), area.width, area.height, pixels, pitch);
  }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth_ || wide_ != Wide::None || compressed_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (pixels.size() != uint64_t{w} * h) [[unlikely]] return false;
    return write_rows(level, 0, 0, 0, w, h, pixels, w);
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || wide_ != Wide::None || compressed_ || level >= desc_.mip_levels) [[unlikely]] return false;
    return read_slice(level, 0, out);
  }
  // Slice `slice` of level `level` (8-bit colour formats).
  [[nodiscard]] bool read_slice(uint32_t level, uint32_t slice, ArrayView<uint32_t> out) {
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (out.size() < uint64_t{w} * h) [[unlikely]] return false;
    uint64_t base = 0;
    if (!slice_offset(level, slice, &base)) [[unlikely]] return false;
    // What the GPU wrote went around the CPU's caches (uncached GTT entries): drop the stale lines first.
    const ConstByteView bytes(memory_.dma.view());
    driver::dma_invalidate(bytes);
    for (uint32_t y = 0; y < h; ++y) {
      const uint64_t row = base + uint64_t{y} * pitch_;
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t v = read_le32(bytes, row + uint64_t{x} * kBpp);
        out[uint64_t{y} * w + x] = rgba_ ? swap_red_blue(v) : v;
      }
    }
    return true;
  }
  // The wide formats: R, G, B, A in memory order as halves, floats or 16-bit UNORM codes (write: halves rounded to nearest even, UNORM
  // values clamped and rounded; read: the stored values, a UNORM code as code / 65535).
  bool read_pixels_float(ArrayView<graphics::Vec4> out) override { return read_slice_float(0, out); }
  bool write_pixels_float(ArrayView<const graphics::Vec4> pixels) override { return write_slice_float(0, pixels); }
  [[nodiscard]] bool read_slice_float(uint32_t slice, ArrayView<graphics::Vec4> out) {
    if (wide_ == Wide::None || slice >= layers_ || out.size() < uint64_t{desc_.extent.width} * desc_.extent.height) [[unlikely]] return false;
    uint64_t base = 0;
    if (!slice_offset(0, slice, &base)) [[unlikely]] return false;
    const ConstByteView bytes(memory_.dma.view());
    driver::dma_invalidate(bytes);
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const uint64_t row = base + uint64_t{y} * pitch_;
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint64_t at = row + uint64_t{x} * bpp_;
        float c[4];
        for (uint32_t k = 0; k < 4; ++k) {
          if (wide_ == Wide::Float) {
            c[k] = __builtin_bit_cast(float, read_le32(bytes, at + 4u * k));
          } else {
            const uint16_t v = static_cast<uint16_t>(bytes[at + 2u * k] | bytes[at + 2u * k + 1] << 8);
            c[k] = wide_ == Wide::Half ? graphics::half_to_float(v) : static_cast<float>(v) * (1.0f / 65535.0f);
          }
        }
        out[uint64_t{y} * desc_.extent.width + x] = graphics::Vec4{c[0], c[1], c[2], c[3]};
      }
    }
    return true;
  }
  [[nodiscard]] bool write_slice_float(uint32_t slice, ArrayView<const graphics::Vec4> pixels) {
    if (wide_ == Wide::None || slice >= layers_ || pixels.size() != uint64_t{desc_.extent.width} * desc_.extent.height) [[unlikely]] return false;
    uint64_t base = 0;
    if (!slice_offset(0, slice, &base)) [[unlikely]] return false;
    const ByteView bytes = memory_.dma.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const uint64_t row = base + uint64_t{y} * pitch_;
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const graphics::Vec4& v = pixels[uint64_t{y} * desc_.extent.width + x];
        const float c[4] = {v.x, v.y, v.z, v.w};
        const uint64_t at = row + uint64_t{x} * bpp_;
        if (wide_ == Wide::Float) {
          for (uint32_t k = 0; k < 4; ++k) write_le32(bytes, at + 4u * k, __builtin_bit_cast(uint32_t, c[k]));
        } else {
          uint64_t packed = 0;
          for (uint32_t k = 0; k < 4; ++k) packed |= uint64_t{wide_ == Wide::Half ? graphics::float_to_half(c[k]) : unorm16_code(c[k])} << (16 * k);
          write_le64(bytes, at, packed);
        }
      }
    }
    cpu_dirty = true;
    return true;
  }
  // The blocks of level `level` of layer `layer` (an array's layer, a cube's face, a volume's slice), rows of blocks top to bottom, as
  // graphics::compressed_image_bytes of the level's extent; each row of blocks goes to its row of the slice (9.3).
  bool write_compressed(uint32_t level, uint32_t layer, ConstByteView blocks) override {
    if (!compressed_ || layer >= layers_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (blocks.size() != graphics::compressed_image_bytes(desc_.format, w, h)) [[unlikely]] return false;
    uint64_t base = 0;
    if (!slice_offset(level, layer, &base)) [[unlikely]] return false;
    const uint64_t row_bytes = graphics::compressed_row_bytes(desc_.format, w), rows = (uint64_t{h} + 3) / 4;
    const ByteView bytes = memory_.dma.view();
    for (uint64_t r = 0; r < rows; ++r) {
      ByteView to;
      ConstByteView from;
      if (!bytes.try_subview(base + r * pitch_, row_bytes, &to) || !blocks.try_subview(r * row_bytes, row_bytes, &from) || !to.copy_from(from)) [[unlikely]]
        return false;
    }
    cpu_dirty = true;
    return true;
  }
  bool generate_mipmaps() override {
    if (depth_ || wide_ != Wide::None || compressed_ || desc_.mip_levels < 2) return false;
    List<uint32_t> upper(device_.allocator_), lower(device_.allocator_);
    for (uint32_t level = 1; level < desc_.mip_levels; ++level) {
      const uint32_t sw = graphics::mip_extent(desc_.extent.width, level - 1), sh = graphics::mip_extent(desc_.extent.height, level - 1);
      const uint32_t dw = graphics::mip_extent(desc_.extent.width, level), dh = graphics::mip_extent(desc_.extent.height, level);
      if (!upper.resize(uint64_t{sw} * sh) || !lower.resize(uint64_t{dw} * dh)) [[unlikely]] return false;
      if (!read_mip_pixels(level - 1, upper.view())) [[unlikely]] return false;
      graphics::mip_box_downsample(ArrayView<const uint32_t>(upper.view()), sw, sh, lower.view(), dw, dh);
      if (!write_mip_pixels(level, ArrayView<const uint32_t>(lower.view()))) [[unlikely]] return false;
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  bool rgba() const { return rgba_; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t address() const { return memory_.gpu; }
  uint32_t pitch() const { return pitch_; }
  bool srgb() const { return srgb_; }
  bool wide() const { return wide_ != Wide::None; }
  // A colour target a logic operation does not apply to (the interface writes float and sRGB targets as if there were none).
  bool logic_exempt() const { return srgb_ || wide_ == Wide::Half || wide_ == Wide::Float; }
  uint16_t surface_format() const {
    if (compressed_) {
      switch (desc_.format) {
        case Format::Bc1Unorm: return format::kBc1Unorm;
        case Format::Bc2Unorm: return format::kBc2Unorm;
        case Format::Bc3Unorm: return format::kBc3Unorm;
        case Format::Bc1Srgb: return format::kBc1UnormSrgb;
        case Format::Bc2Srgb: return format::kBc2UnormSrgb;
        default: return format::kBc3UnormSrgb;
      }
    }
    switch (wide_) {
      case Wide::Half: return format::kR16g16b16a16Float;
      case Wide::Float: return format::kR32g32b32a32Float;
      case Wide::Unorm16: return format::kR16g16b16a16Unorm;
      case Wide::None: break;
    }
    if (srgb_) return rgba_ ? format::kR8g8b8a8UnormSrgb : format::kB8g8r8a8UnormSrgb;
    return rgba_ ? format::kR8g8b8a8Unorm : format::kB8g8r8a8Unorm;
  }
  void clean() const { driver::dma_clean(ConstByteView(memory_.dma.view())); }

  RenderSurfaceDesc render_target() const {
    RenderSurfaceDesc r;
    r.role = SurfaceRole::RenderTarget;
    r.type = SurfaceType::Type2D;
    r.format = surface_format();
    r.width = desc_.extent.width;
    r.height = desc_.extent.height;
    r.pitch = pitch_;
    r.tiling = tiling_;
    r.address = memory_.gpu;
    return r;
  }
  // The surface the sampler reads (11.12): 3D with the slice count as depth, 2D with the layer count as depth (an array), or a cube
  // (depth 6, all face enables).
  RenderSurfaceDesc texture() const {
    RenderSurfaceDesc r = render_target();
    r.role = SurfaceRole::Texture;
    r.levels = desc_.mip_levels;
    r.type = surface_type();
    r.depth = layers_;
    return r;
  }
  SurfaceType surface_type() const {
    switch (desc_.kind) {
      case graphics::TextureKind::Texture3D: return SurfaceType::Type3D;
      case graphics::TextureKind::TextureCube: return SurfaceType::Cube;
      default: return SurfaceType::Type2D;
    }
  }
  graphics::TextureKind kind() const { return desc_.kind; }
  DepthBufferDesc depth_buffer() const {
    DepthBufferDesc d;
    d.present = true;
    d.type = SurfaceType::Type2D;
    d.format = stencil_ ? DepthFormat::D32FloatS8X24Uint : DepthFormat::D32Float;
    d.pitch = pitch_;
    d.tiling = Tiling::Y;
    d.address = memory_.gpu;
    d.width = desc_.extent.width;
    d.height = desc_.extent.height;
    return d;
  }

  bool cpu_dirty = false;

 private:
  // The byte offset of slice `slice` of level `level` (linear: 9.3's position of the slice times the pitch).
  [[nodiscard]] bool slice_offset(uint32_t level, uint32_t slice, uint64_t* offset) const {
    uint32_t x = 0, y = 0;
    if (slice_position(layout_, level, slice, &x, &y) != MemStatus::Ok) [[unlikely]] return false;
    return texel_offset(layout_, tiling_, pitch_, x, y, offset) == MemStatus::Ok;
  }
  // `pixels` (rows `pitch` apart) into the rectangle at (x0, y0) of slice `slice` of `level`.
  [[nodiscard]] bool write_rows(uint32_t level, uint32_t slice, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels,
                                uint32_t pitch) {
    uint64_t base = 0;
    if (!slice_offset(level, slice, &base)) [[unlikely]] return false;
    const ByteView bytes = memory_.dma.view();
    for (uint32_t y = 0; y < h; ++y) {
      const uint64_t row = base + uint64_t{y0 + y} * pitch_ + uint64_t{x0} * kBpp;
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t v = pixels[uint64_t{y} * pitch + x];
        write_le32(bytes, row + uint64_t{x} * kBpp, rgba_ ? swap_red_blue(v) : v);
      }
    }
    cpu_dirty = true;
    return true;
  }

  IntelGen4GraphicsDevice& device_;
  graphics::ImageDesc desc_;
  enum class Wide : uint8_t { None, Half, Float, Unorm16 };
  bool depth_ = false, stencil_ = false, rgba_ = false, srgb_ = false, compressed_ = false;
  Wide wide_ = Wide::None;
  uint32_t bpp_ = kBpp;
  uint32_t layers_ = 1;   // graphics::image_layer_count: 6 for a cube
  Tiling tiling_ = Tiling::Linear;
  SurfaceLayout layout_;
  uint32_t pitch_ = 0;
  uint64_t bytes_ = 0;
  GdMemory memory_;
};

static_assert(kGdTextureUnits <= gcn::TgsiShader::kMaxSamplers, "a TGSI target for every unit");

class IntelGen4GdShaderModule final : public graphics::IShaderModule {
 public:
  IntelGen4GdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage, uint64_t id)
      : stage_(stage), id(id), text(allocator), vertex(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }

  graphics::ShaderStage stage_;
  uint64_t id;                 // the program cache's key (an address could be reused by a later module)
  bool tgsi_gl = false;        // flat varyings take the last vertex
  // The texture kind each SAMP[i] is declared with (DCL SVIEW; 2D when undeclared): what the kernel's sampler messages carry (u, v for
  // 2D; u, v, r for a volume, an array and a cube), which the image bound to the unit must be.
  graphics::TextureKind sampler_kind[kGdTextureUnits] = {};
  ByteBuffer text;             // the TGSI text (fragment modules are compiled again for each depth state)
  gpu::ShaderBinary vertex;    // a vertex module's kernel
};

// A program of the cache: the kernels of one pair of modules for one depth state and provoking-vertex convention, in GPU memory.
struct IntelGen4GdProgram {
  explicit IntelGen4GdProgram(allocators::IAllocator& allocator) : program(allocator) {}
  uint64_t vertex_id = 0, fragment_id = 0;
  intel_eu::Gen4FragmentState state;
  bool first_vertex_convention = false;
  DrawClass primitive = DrawClass::Triangles;
  uint32_t color_targets = 1;   // the render targets the pixel kernel was compiled for (its COLOR[n] goes to target n)
  ProgramRaster raster;         // the clip kernel's rasterizer state (wireframe, culling, depth bias, depth clipping)
  IntelGen4Program program;
  GdMemory memory;
  uint32_t references = 0;
};

class IntelGen4GdPipeline final : public graphics::IPipeline {
 public:
  // The rows the kernels of any of its programs read (they all come from the same modules).
  uint32_t constant_bytes() const override {
    uint32_t rows = 0;
    for (const auto& per_class : programs)
      for (const IntelGen4GdProgram* p : per_class) {
        if (!p) continue;
        rows = p->program.vs_constant_rows > rows ? p->program.vs_constant_rows : rows;
        rows = p->program.fs_constant_rows > rows ? p->program.fs_constant_rows : rows;
      }
    return rows * 16;
  }

  graphics::GraphicsPipelineDesc desc;
  graphics::TextureKind sampler_kind[kGdTextureUnits] = {};   // the fragment module's (it may be destroyed before the pipeline)
  // programs[class][variant]: one per primitive class (DrawClass: the setup and clip kernels are built for one) and per depth/stencil
  // variant (the pixel kernel is compiled for the CC state it runs with, 11.12.9 of the EU document): kNoDepth for passes without a depth
  // image, kDepth with a depth image without a stencil plane (the pipeline's depth state, stencil off), kStencil with one that has a
  // stencil plane (depth and stencil state), and the Counted forms of the last two built with pixel statistics on, for the draws inside
  // an occlusion query (the depth-count payload may differ, 11.10). Variants of the same state are one program of the cache; a variant
  // with neither test nor write is counted by its own program.
  IntelGen4GdProgram* programs[kDrawClasses][kProgramVariants] = {};
  // The vertex buffers of the hardware (11.5), one for each slot, stepping (per vertex or per instance) and step rate the attributes use;
  // index i of the hardware is hw_buffers[i]. The system-value buffer of a draw takes the next index.
  struct HwBuffer {
    uint8_t slot = 0;
    bool per_instance = false;
    uint32_t step_rate = 0;          // the interface's (0: every instance reads the first instance's element)
    uint32_t reach = 0;              // the bytes past an element's start the attributes read (offset + size)
  };
  HwBuffer hw_buffers[graphics::kMaxVertexAttributes];
  uint32_t hw_buffer_count = 0;
  VertexAttribute attributes[graphics::kMaxVertexAttributes];   // attribute element e (IN[element_input[e]] of the program)
  uint32_t attribute_count = 0;
  uint32_t hw_used = 0;                    // bit i: hardware buffer i feeds an element the kernel reads
  uint32_t slots = 0;                      // bit n: vertex buffer slot n is read
  CullMode cull = CullMode::None;
  bool front_ccw = true;
  DrawState::DepthBias depth_bias;         // kFeature2RasterizerState: the values the triangle programs' clip kernel adds
  CcStateDesc cc;                          // blending and the depth test (the viewport pointer is the builder's)
  uint8_t write_disables = 0;
  float constant_color[4] = {0, 0, 0, 0};
};

// The state of a replay.
struct IntelGen4GraphicsDevice::PassState {
  bool in_pass = false;
  IntelGen4GdImage* color = nullptr;
  // Colour targets 1 .. color_count - 1 (kFeatureMultipleTargets): binding table entries 1 and up.
  IntelGen4GdImage* extra[kMaxRenderTargets - 1] = {};
  uint32_t color_count = 1;
  IntelGen4GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  const IntelGen4GdPipeline* pipeline = nullptr;
  struct Binding {
    IntelGen4GdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  Binding index;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint32_t constants[kGdPushConstantBytes / 4] = {};   // the push constants as dwords (zero past what was pushed)
  struct Texture {
    IntelGen4GdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  // Queries (11.16), by slot: the kind (kNoQuery: not begun in this command buffer), whether it ended, and the open ones in the order
  // they began (EndQuery without a slot ends the last).
  static constexpr uint8_t kNoQuery = 0xFF;
  uint8_t query_kind[graphics::kMaxOcclusionQueries];
  bool query_ended[graphics::kMaxOcclusionQueries] = {};
  uint16_t open_queries[graphics::kMaxOcclusionQueries] = {};
  uint32_t open_count = 0;
  uint32_t occlusion_open = 0;   // open Occlusion / OcclusionPredicate queries: the draws count their pixels
  PassState() {
    for (uint8_t& k : query_kind) k = kNoQuery;
  }
  // Per draw (members, not stack: the draw state is large).
  RenderSurfaceDesc extra_targets[kMaxRenderTargets - 1];
  VertexBuffer buffers[kMaxVertexBuffers];
  // Whether `image` is one of the pass's images (which may not be sampled in it).
  bool attached(const IntelGen4GdImage* image) const {
    if (!image) return false;
    bool found = image == color || image == depth;
    for (uint32_t t = 1; t < color_count; ++t) found = found || image == extra[t - 1];
    return found;
  }
  DrawTexture draw_textures[kGdTextureUnits];
};

// --- Device ------------------------------------------------------------------------------------------------------------------------------

IntelGen4GraphicsDevice::IntelGen4GraphicsDevice(allocators::IAllocator& allocator, IntelGen4Core& core, const GdLimits& limits)
    : allocator_(allocator),
      core_(core),
      group_(core.group()),
      gen_(gen_index(core.group())),
      limits_(limits),
      builder_(core.group()),
      flushes_(gen_index(core.group())),
      words_(allocator),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      programs_(allocator),
      recorders_(allocator) {}

IntelGen4GraphicsDevice::~IntelGen4GraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  ObjectCursor cursor;
  for (bool more = programs_.first(&cursor); more; more = programs_.next(&cursor)) release(programs_.element(cursor)->memory);
  programs_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release(clear_vertices_);
  release(identity_);
  release(queries_);
  release(heap_memory_);
  release(batch_);
}

MemStatus IntelGen4GraphicsDevice::allocate(uint64_t bytes, GdMemory& out) {
  if (bytes == 0 || bytes > (uint64_t{1} << 31)) [[unlikely]] return MemStatus::BadArgument;
  GdMemory m;
  // 9.1: 36-bit physical addresses (the 965 32-bit for some state); below 4 GiB satisfies every generation.
  if (!m.dma.allocate(allocator_, bytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  const uint64_t pages = m.dma.size() / kPage;
  List<uint64_t> list(allocator_);
  if (!list.resize(pages)) [[unlikely]] return MemStatus::OutOfMemory;
  for (uint64_t i = 0; i < pages; ++i) list[i] = m.dma.bus() + i * kPage;
  // Uncached GTT entries (the CPU cleans what it wrote before a batch runs), not in the CPU's aperture window.
  uint64_t gpu = 0;
  const MemStatus status = core_.map(ArrayView<const uint64_t>(list.view()), false, false, &gpu);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (gpu == 0 || gpu + m.dma.size() > 0x100000000ull) [[unlikely]] {
    (void)core_.unmap_release(gpu, static_cast<driver::DmaBuffer&&>(m.dma));
    return MemStatus::NoSpace;
  }
  m.gpu = static_cast<uint32_t>(gpu);
  out = static_cast<GdMemory&&>(m);
  return MemStatus::Ok;
}

void IntelGen4GraphicsDevice::release(GdMemory& memory) {
  // submit() waits for every batch, so the GPU no longer reads it. Where quirk 23's idle wait cannot remove the entries, the core keeps
  // the pages with them until it can (unmap_release), so no GGTT entry is left pointing at freed memory.
  if (memory.gpu != 0) (void)core_.unmap_release(memory.gpu, static_cast<driver::DmaBuffer&&>(memory.dma));
  memory.gpu = 0;
  memory.dma.release();
}

MemStatus IntelGen4GraphicsDevice::initialize() {
  if (ready_) return MemStatus::Ok;
  if (!core_.running()) [[unlikely]] return MemStatus::NotReady;
  const GdLimits& l = limits_;
  if (l.batch_bytes < kPage || l.batch_bytes > (1u << 20) || l.batch_bytes % kPage != 0 || l.heap_bytes < 4 * kPage ||
      l.heap_bytes > (4u << 20) || l.heap_bytes % kPage != 0) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus status = allocate(l.batch_bytes, batch_);
  if (status == MemStatus::Ok) status = allocate(l.heap_bytes, heap_memory_);
  if (status == MemStatus::Ok) status = allocate(sizeof(kClearRectangle), clear_vertices_);
  if (status == MemStatus::Ok && !words_.resize(l.batch_bytes / 4)) [[unlikely]] status = MemStatus::OutOfMemory;
  if (status != MemStatus::Ok) [[unlikely]] return status;
  const ByteView rect = clear_vertices_.dma.view();
  uint64_t at = 0;
  for (const auto& vertex : kClearRectangle)
    for (float f : vertex) {
      write_le32(rect, at, __builtin_bit_cast(uint32_t, f));
      at += 4;
    }
  driver::dma_clean(ConstByteView(rect));
  heap_ = GpuHeap(heap_memory_.dma.view(), heap_memory_.gpu);
  // The clear program: the rectangle as it is, the colour of constant 0.
  graphics::ShaderModuleDesc vs;
  vs.stage = graphics::ShaderStage::Vertex;
  vs.tgsi = kClearVertex;
  graphics::ShaderModuleDesc fs;
  fs.stage = graphics::ShaderStage::Fragment;
  fs.tgsi = kClearFragment;
  ready_ = true;   // (create_shader_module needs it)
  clear_vs_ = static_cast<IntelGen4GdShaderModule*>(create_shader_module(vs));
  clear_fs_ = static_cast<IntelGen4GdShaderModule*>(create_shader_module(fs));
  if (clear_vs_ && clear_fs_) {
    clear_color_ = acquire_program(*clear_vs_, *clear_fs_, intel_eu::Gen4FragmentState{}, true, DrawClass::Triangles);
    CcStateDesc depth;
    depth.depth_test = true;
    depth.depth_function = enums::CompareFunction3d::kAlways;
    depth.depth_write = true;
    clear_depth_ = acquire_program(*clear_vs_, *clear_fs_, fragment_state(depth, false), true, DrawClass::Triangles);
    clear_stencil_ = acquire_program(*clear_vs_, *clear_fs_, fragment_state(clear_stencil_state(CcStateDesc{}, 0), false), true, DrawClass::Triangles);
    clear_depth_stencil_ = acquire_program(*clear_vs_, *clear_fs_, fragment_state(clear_stencil_state(depth, 0), false), true, DrawClass::Triangles);
  }
  if (!clear_color_ || !clear_depth_ || !clear_stencil_ || !clear_depth_stencil_) [[unlikely]] {
    ready_ = false;
    return MemStatus::OutOfMemory;
  }
  message_ = "";
  return MemStatus::Ok;
}

MemStatus IntelGen4GraphicsDevice::set_present_surface(const GdPresentSurface& surface) {
  if (surface.width == 0 || surface.height == 0 || surface.width > kBltChunk || surface.height > kBltChunk) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp || surface.tiling == Tiling::Y) [[unlikely]] return MemStatus::BadArgument;
  BltSurface dst;
  dst.address = surface.address;
  dst.pitch = surface.pitch;
  dst.tiling = surface.tiling;
  dst.bytes_per_pixel = kBpp;
  BltSurface src = dst;   // (a linear source of the same size: only the destination's rules are checked here)
  src.tiling = Tiling::Linear;
  src.pitch = surface.width * kBpp;
  src.address = 0;
  if (blt_copy_dwords(gen_, dst, src, surface.width, surface.height) == 0) [[unlikely]] return MemStatus::BadArgument;
  present_ = surface;
  present_valid_ = true;
  return MemStatus::Ok;
}

graphics::DeviceInfo IntelGen4GraphicsDevice::info() const {
  graphics::DeviceInfo i{"Intel Gen4 graphics", graphics::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  i.features = graphics::kFeatureBlendState | graphics::kFeatureAddressModes | graphics::kFeatureLines | graphics::kFeatureInstancing | graphics::kFeatureSrgbFormats |
               graphics::kFeatureOcclusionQueries | graphics::kFeatureMultipleTargets | (timestamps_offered() ? graphics::kFeatureTimestampQueries : 0u) |
               (float_formats_offered() ? graphics::kFeatureFloatFormats : 0u) | (unorm16_formats_offered() ? graphics::kFeatureUnorm16Formats : 0u) |
               graphics::kFeatureCompressedFormats | graphics::kFeatureVertexFormats |
               graphics::kFeatureTextureKinds;
  // Logic operations (CC_STATE, 11.11), anisotropy and any border colour (SAMPLER_STATE and SAMPLER_BORDER_COLOR_STATE, 11.13), the two
  // filters apart; flat varyings from the last vertex (the setup and clip kernels are built for either convention, 11.8 and 11.9).
  // The rasterizer state (wireframe, depth bias, no depth clipping, a back-face stencil state) through the clip kernel and CC_STATE's
  // double-sided stencil (11.8, 11.11).
  i.features2 = graphics::kFeature2LogicOps | graphics::kFeature2SamplerState | graphics::kFeature2SeparateFilters | graphics::kFeature2RasterizerState;
  i.features3 = graphics::kFeature3ProvokingVertexLast;
  i.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = kMaxRenderTargets;   // 11.12: up to 8 render targets
  i.limits.vertex_buffers = kGdVertexBuffers;
  i.limits.stencil = true;   // D32Float images with a stencil plane are D32_FLOAT_S8X24_UINT (11.14)
  i.blend_constant = true;
  return i;
}

uint32_t IntelGen4GraphicsDevice::programs_cached() const { return static_cast<uint32_t>(programs_.count()); }

uint32_t IntelGen4GraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const IntelGen4GdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint32_t IntelGen4GraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const IntelGen4GdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}

graphics::IBuffer* IntelGen4GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex;
  if (!ready_ || size == 0 || size > (uint64_t{1} << 31) || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  IntelGen4GdBuffer* b = buffers_.emplace(*this, size);
  if (!b) [[unlikely]] return nullptr;
  if (!b->init()) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}
void IntelGen4GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (IntelGen4GdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* IntelGen4GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelGen4GdImage* i = images_.emplace(*this, desc);
  if (!i) [[unlikely]] return nullptr;
  if (!i->init()) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}
void IntelGen4GraphicsDevice::destroy_image(graphics::IImage* image) {
  if (IntelGen4GdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* IntelGen4GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (desc.writes_point_size || desc.sample_shading || desc.writes_coverage || desc.rasterizer_ordered || desc.sampler_constants) [[unlikely]] {
    message_ = "the module needs a feature this device does not offer";
    return nullptr;
  }
  const bool vertex = desc.stage == graphics::ShaderStage::Vertex;
  if ((!vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    message_ = "only TGSI vertex and fragment shaders are taken";
    return nullptr;
  }
  IntelGen4GdShaderModule* m = modules_.emplace(allocator_, desc.stage, ++next_module_id_);
  if (!m) [[unlikely]] return nullptr;
  const StringView text(desc.tgsi);
  m->tgsi_gl = desc.tgsi_gl;
  gpu::ShaderSource source;
  source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = text;
  // A vertex module is compiled once; a fragment module now for the default state, so that a text the back end refuses fails here.
  gpu::ShaderBinary scratch(allocator_);
  gpu::ShaderBinary& out = vertex ? m->vertex : scratch;
  const gpu::ShaderError error = compile_gen4_shader(allocator_, group_, source, gen4_shader_config(8, intel_eu::Gen4FragmentState{}), out);
  if (error != gpu::ShaderError::None || !m->text.append(text.bytes())) [[unlikely]] {
    message_ = error != gpu::ShaderError::None && out.message && *out.message ? out.message : "the shader does not compile for this GPU";
    (void)modules_.erase(m);
    return nullptr;
  }
  // The texture targets (the back end has taken the text, so it parses).
  gcn::TgsiShader parsed(allocator_);
  const char* parse_error = nullptr;
  uint32_t parse_line = 0;
  if (!gcn::parse_tgsi(allocator_, text, &parsed, &parse_error, &parse_line)) [[unlikely]] {
    message_ = parse_error ? parse_error : "the shader does not parse";
    (void)modules_.erase(m);
    return nullptr;
  }
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) {
    switch (parsed.sampler_target[u]) {
      case gcn::TgsiShader::kTarget2D: m->sampler_kind[u] = graphics::TextureKind::Texture2D; break;
      case gcn::TgsiShader::kTarget3D: m->sampler_kind[u] = graphics::TextureKind::Texture3D; break;
      case gcn::TgsiShader::kTarget2DArray: m->sampler_kind[u] = graphics::TextureKind::Texture2DArray; break;
      case gcn::TgsiShader::kTargetCube: m->sampler_kind[u] = graphics::TextureKind::TextureCube; break;
      default:
        // 1D and 1D-array targets have no image kind in the interface; a cube array (kFeature2MipmappedLayers) has no slot for its
        // array index in the Gen4/5 sampler payloads.
        if (u < parsed.samplers) [[unlikely]] {
          message_ = "a texture target this device does not offer (1D, 1D array or cube array)";
          (void)modules_.erase(m);
          return nullptr;
        }
        break;
    }
  }
  return m;
}
void IntelGen4GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  IntelGen4GdShaderModule* m = owned(modules_, module);
  if (m && m != clear_vs_ && m != clear_fs_) (void)modules_.erase(m);   // (programs built from it keep their own kernels)
}

IntelGen4GdProgram* IntelGen4GraphicsDevice::acquire_program(const IntelGen4GdShaderModule& vertex, const IntelGen4GdShaderModule& fragment,
                                                             const intel_eu::Gen4FragmentState& state, bool first_vertex_convention,
                                                             DrawClass primitive, uint32_t color_targets, const ProgramRaster& raster) {
  ObjectCursor cursor;
  for (bool more = programs_.first(&cursor); more; more = programs_.next(&cursor)) {
    IntelGen4GdProgram* p = programs_.element(cursor);
    if (p->vertex_id == vertex.id && p->fragment_id == fragment.id && same_state(p->state, state) && p->first_vertex_convention == first_vertex_convention &&
        p->primitive == primitive && p->color_targets == color_targets && p->raster == raster) {
      ++p->references;
      return p;
    }
  }
  IntelGen4GdProgram* p = programs_.emplace(allocator_);
  if (!p) [[unlikely]] return nullptr;
  gpu::ShaderBinary fs(allocator_);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(fragment.text.view());
  const gpu::ShaderError error = compile_gen4_shader(allocator_, group_, source, gen4_shader_config(8, state), fs, color_targets);
  DrawStatus built = DrawStatus::Kernel;
  if (error == gpu::ShaderError::None) {
    ProgramDesc desc;
    desc.vertex = &vertex.vertex;
    desc.fragment = &fs;
    desc.primitive = primitive;
    desc.first_vertex_convention = first_vertex_convention;
    desc.d3d_depth = true;   // the interface's clip space: z from 0 to w
    desc.raster = raster;
    built = build_program(allocator_, group_, desc, p->program);
  }
  if (error != gpu::ShaderError::None || built != DrawStatus::Ok) [[unlikely]] {
    message_ = error != gpu::ShaderError::None ? (fs.message && *fs.message ? fs.message : "the fragment shader does not compile for this state")
                                               : "the vertex and fragment shaders do not link for this GPU";
    (void)programs_.erase(p);
    return nullptr;
  }
  if (allocate(p->program.image.size(), p->memory) != MemStatus::Ok) [[unlikely]] {
    message_ = "no GPU memory for the program";
    (void)programs_.erase(p);
    return nullptr;
  }
  if (!p->memory.dma.view().first(p->program.image.size()).copy_from(p->program.image.view())) [[unlikely]] {
    release(p->memory);
    (void)programs_.erase(p);
    return nullptr;
  }
  driver::dma_clean(ConstByteView(p->memory.dma.view()));
  p->vertex_id = vertex.id;
  p->fragment_id = fragment.id;
  p->state = state;
  p->first_vertex_convention = first_vertex_convention;
  p->primitive = primitive;
  p->color_targets = color_targets;
  p->raster = raster;
  p->references = 1;
  return p;
}

void IntelGen4GraphicsDevice::release_program(IntelGen4GdProgram* program) {
  if (!program || program->references == 0) return;
  if (--program->references != 0) return;
  release(program->memory);
  (void)programs_.erase(program);
}

graphics::IPipeline* IntelGen4GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const IntelGen4GdShaderModule* v = owned(modules_, d.vertex_shader);
  const IntelGen4GdShaderModule* f = owned(modules_, d.fragment_shader);
  if (!v || !f || v->stage_ != graphics::ShaderStage::Vertex || f->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] {
    message_ = "a pipeline needs a vertex and a fragment module of this device";
    return nullptr;
  }
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0) [[unlikely]] {
    message_ = "geometry and tessellation stages are not offered";
    return nullptr;
  }
  if (d.attribute_count > graphics::kMaxVertexAttributes || d.varying_count > kGdVaryings || d.texture_count > kGdTextureUnits || d.color_target_count == 0 ||
      d.color_target_count > kMaxRenderTargets) [[unlikely]] {
    message_ = "beyond the device's limits";
    return nullptr;
  }
  if (d.clip_distances != 0 || d.cull_distances != 0) [[unlikely]] {
    message_ = "clip and cull distances are not offered";
    return nullptr;
  }
  if (d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "dual-source blending is not offered";
    return nullptr;
  }
  if (d.logic_op_enable && static_cast<uint32_t>(d.logic_op) >= graphics::kLogicOpCount) [[unlikely]] {
    message_ = "not a logic operation";
    return nullptr;
  }
  // FillMode::Point is kFeature3PolygonModes, which is not offered (the clip kernel writes edges, not vertices).
  if (d.fill_mode != graphics::FillMode::Solid && d.fill_mode != graphics::FillMode::Wireframe) [[unlikely]] {
    message_ = "point fill is not offered";
    return nullptr;
  }
  IntelGen4GdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  p->desc = d;
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) p->sampler_kind[u] = f->sampler_kind[u];
  // Vertex attributes: location n feeds IN[n]; the kernel's elements are its inputs in order (11.5), mapped below once the program is
  // known. Each attribute goes to the hardware buffer of its slot and stepping.
  bool located[graphics::kMaxVertexAttributes] = {};
  VertexAttribute by_location[graphics::kMaxVertexAttributes];
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const graphics::VertexAttribute& a = d.attributes[i];
    VertexFormatChoice choice;
    if (a.location >= graphics::kMaxVertexAttributes || located[a.location] || a.slot >= kGdVertexBuffers || a.offset > 2047 ||
        !attribute_format(gen_, a.format, &choice)) [[unlikely]] {
      message_ = "a vertex attribute this device cannot fetch (format, slot, offset or a repeated location)";
      (void)pipelines_.erase(p);
      return nullptr;
    }
    const uint32_t step = a.per_instance ? a.step_rate : 0u;
    uint32_t hw = 0;
    while (hw < p->hw_buffer_count && !(p->hw_buffers[hw].slot == a.slot && p->hw_buffers[hw].per_instance == a.per_instance && p->hw_buffers[hw].step_rate == step)) ++hw;
    if (hw == p->hw_buffer_count) {
      p->hw_buffers[hw] = IntelGen4GdPipeline::HwBuffer{a.slot, a.per_instance, step, 0};
      ++p->hw_buffer_count;   // (at most one per attribute: 16, below the 17 the hardware has with the system-value buffer)
    }
    const uint32_t reach = a.offset + graphics::vertex_format_bytes(a.format);
    if (reach > p->hw_buffers[hw].reach) p->hw_buffers[hw].reach = reach;
    located[a.location] = true;
    VertexAttribute& h = by_location[a.location];
    h.buffer = hw;
    h.offset = a.offset;
    h.format = choice.format;
    h.components = choice.components;
    h.integer = choice.integer;
  }
  // Raster and colour state (11.9, 11.11).
  p->cull = d.cull_mode == graphics::CullMode::Back ? CullMode::Back : d.cull_mode == graphics::CullMode::Front ? CullMode::Front : CullMode::None;
  // SF_STATE's front winding is the winding seen on the target with row 0 at the top (resolved against the reference driver; status file).
  p->front_ccw = d.front_face == graphics::FrontFace::CounterClockwise;
  CcStateDesc& cc = p->cc;
  cc.depth_test = d.depth_test;
  cc.depth_function = compare_function(d.depth_compare);
  cc.depth_write = d.depth_test && d.depth_write;   // (no depth write without the test, as in Direct3D and Vulkan)
  const graphics::BlendState& b = d.blend;
  uint8_t mask = 0xF;
  if (b.custom) {
    mask = b.write_mask;
    if (b.enable) {
      cc.blend.enable = true;
      cc.blend.color_function = blend_function(b.color_op);
      cc.blend.color_src = blend_factor(b.src_color);
      cc.blend.color_dst = blend_factor(b.dst_color);
      cc.blend.alpha_function = blend_function(b.alpha_op);
      cc.blend.alpha_src = blend_factor(b.src_alpha);
      cc.blend.alpha_dst = blend_factor(b.dst_alpha);
      cc.blend.independent_alpha = b.alpha_op != b.color_op || b.src_alpha != b.src_color || b.dst_alpha != b.dst_color;
      for (uint32_t k = 0; k < 4; ++k) p->constant_color[k] = b.constant[k];
    }
  } else if (d.alpha_blend) {
    cc.blend.enable = true;
    cc.blend.color_src = cc.blend.alpha_src = bf::kSrcAlpha;
    cc.blend.color_dst = cc.blend.alpha_dst = bf::kInvSrcAlpha;
  }
  // A logic operation (kFeature2LogicOps) replaces blending for every target (11.11: one CC state for all of them); the write mask
  // still applies through the surfaces' channel write disables. Every colour format the device has is UNORM, the only kind logic ops
  // work on (11.11).
  if (d.logic_op_enable) {
    cc.blend = BlendSetting{};
    cc.logic_op = true;
    cc.logic_function = logic_function(d.logic_op);
    cc.target_is_unorm = true;
  }
  p->write_disables = static_cast<uint8_t>(((mask & 1) ? 0 : kWriteDisableRed) | ((mask & 2) ? 0 : kWriteDisableGreen) | ((mask & 4) ? 0 : kWriteDisableBlue) |
                                           ((mask & 8) ? 0 : kWriteDisableAlpha));
  // The stencil test (11.11): the front state, and with separate_back_stencil (kFeature2RasterizerState) the back state in the
  // backface fields with the double-sided enable; without it back faces take the front state. `enable` is always stencil's. The test
  // compares (reference & mask) with (stored & mask) as the interface says; the write enable only goes with a nonzero write mask of an
  // enabled face (encode_color_calc). Lines and points are front faces; a wireframe triangle's edges are the triangle's facing (the clip
  // kernel writes a back face's edges as LINESTRIP_BF).
  if (d.stencil.enable) {
    const auto face = [](const graphics::StencilState& st) {
      StencilFace f;
      f.function = compare_function(st.compare);
      f.fail = stencil_op(st.fail_op);
      f.depth_fail = stencil_op(st.depth_fail_op);
      f.pass = stencil_op(st.pass_op);
      f.reference = st.reference;
      f.test_mask = st.compare_mask;
      f.write_mask = st.write_mask;
      return f;
    };
    cc.stencil = true;
    cc.front = face(d.stencil);
    if (d.separate_back_stencil) {
      cc.two_sided = true;
      cc.back = face(d.back_stencil);
    }
  }
  // The rest of the rasterizer state (kFeature2RasterizerState) is the clip kernel's: depth clipping for every class, and for triangles
  // wireframe (with the culling the kernel then does itself) and the depth bias (graphics::DepthBias: added to every fragment of a
  // triangle, lines and points are not biased; the bias's values go into the clip constants of each draw).
  p->depth_bias.constant = d.depth_bias.constant;
  p->depth_bias.slope = d.depth_bias.slope;
  p->depth_bias.clamp = d.depth_bias.clamp;
  p->depth_bias.unorm_bits = d.depth_bias.unorm_bits;
  ProgramRaster class_raster[kDrawClasses];
  for (ProgramRaster& r : class_raster) r.depth_clip = d.depth_clip;
  ProgramRaster& tri = class_raster[static_cast<uint32_t>(DrawClass::Triangles)];
  tri.depth_bias = d.depth_bias.enabled();
  tri.wireframe = d.fill_mode == graphics::FillMode::Wireframe;
  if (tri.wireframe) {
    tri.cull_back = p->cull == CullMode::Back;
    tri.cull_front = p->cull == CullMode::Front;
    tri.front_ccw = p->front_ccw;
  }
  // The programs of each variant: without a depth image depth and stencil are off (CC and the kernel's payload agree on it), with a depth
  // image without a stencil plane the stencil test is off, with a stencil plane the pipeline's whole state.
  const bool first_vertex = !(d.provoking_last || f->tgsi_gl);
  CcStateDesc variant_cc[kProgramVariants];
  variant_cc[kDepth] = cc;
  variant_cc[kDepth].stencil = false;
  variant_cc[kStencil] = cc;
  // Every primitive class gets its programs now (set_primitive_topology may pick any of them in a later command buffer), so that a pair
  // of modules that does not link for lines or points fails here and not at submit(). Variants of one state are one program of the cache.
  for (uint32_t k = 0; k < kDrawClasses; ++k) {
    const DrawClass primitive = static_cast<DrawClass>(k);
    IntelGen4GdProgram** row = p->programs[k];
    const uint32_t targets = d.color_target_count;
    const ProgramRaster& raster = class_raster[k];
    row[kNoDepth] = acquire_program(*v, *f, intel_eu::Gen4FragmentState{}, first_vertex, primitive, targets, raster);
    bool ok = row[kNoDepth] != nullptr;
    static constexpr uint32_t kTested[2] = {kDepth, kStencil};
    for (const uint32_t variant : kTested) {
      if (!ok) break;
      const CcStateDesc& vc = variant_cc[variant];
      row[variant] = acquire_program(*v, *f, fragment_state(vc, false), first_vertex, primitive, targets, raster);
      // The counted form: its own program only where something is tested or written (the promoted kill case of the statistics payload).
      IntelGen4GdProgram* counted = nullptr;
      if (row[variant] && tests_anything(vc)) {
        counted = acquire_program(*v, *f, fragment_state(vc, true), first_vertex, primitive, targets, raster);
      } else if (row[variant]) {
        counted = row[variant];
        ++counted->references;
      }
      row[variant + 1] = counted;
      ok = row[variant] && counted;
    }
    if (!ok) [[unlikely]] {
      destroy_pipeline(p);
      return nullptr;
    }
  }
  const IntelGen4Program& prog = p->programs[0][0]->program;
  p->attribute_count = prog.attribute_elements;
  for (uint32_t e = 0; e < prog.attribute_elements; ++e) {
    const uint32_t input = prog.element_input[e];
    if (e >= graphics::kMaxVertexAttributes || input >= graphics::kMaxVertexAttributes || !located[input]) [[unlikely]] {
      message_ = "the vertex shader reads an input no vertex attribute feeds";
      destroy_pipeline(p);
      return nullptr;
    }
    p->attributes[e] = by_location[input];
    p->hw_used |= 1u << p->attributes[e].buffer;
    p->slots |= 1u << p->hw_buffers[p->attributes[e].buffer].slot;
  }
  if (prog.textures > d.texture_count) [[unlikely]] {
    message_ = "the fragment shader samples a unit past texture_count";
    destroy_pipeline(p);
    return nullptr;
  }
  for (const auto& per_class : p->programs)
    for (const IntelGen4GdProgram* q : per_class)
      if (q && (q->program.vs_constant_rows > kConstantRows || q->program.fs_constant_rows > kConstantRows)) [[unlikely]] {
        message_ = "the shaders read constants past the push-constant block";
        destroy_pipeline(p);
        return nullptr;
      }
  return p;
}
void IntelGen4GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  IntelGen4GdPipeline* p = owned(pipelines_, pipeline);
  if (!p) return;
  for (auto& per_class : p->programs)
    for (IntelGen4GdProgram*& q : per_class) {
      release_program(q);
      q = nullptr;
    }
  (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelGen4GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void IntelGen4GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (IntelGen4GdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Batches -----------------------------------------------------------------------------------------------------------------------------

bool IntelGen4GraphicsDevice::begin_batch() {
  open_writer();
  // 11.2: the prologue (PIPELINE_SELECT, STATE_BASE_ADDRESS with the heap as surface state base, the invariant state).
  const DrawStatus s = builder_.begin_batch(heap_, writer_);
  return s == DrawStatus::Ok || fail(GdFailure::StateRefused);
}

void IntelGen4GraphicsDevice::open_writer() {
  // Two dwords stay free for MI_BATCH_BUFFER_END and its padding.
  writer_ = IntelMemCommandWriter(words_.view().first(words_.count() - 2));
  heap_.reset();
  flushes_.reset();
  batch_open_ = true;
}

void IntelGen4GraphicsDevice::drop_batch() {
  batch_open_ = false;
  writer_ = IntelMemCommandWriter();
}

void IntelGen4GraphicsDevice::clean_cpu_writes() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) {
    IntelGen4GdBuffer* b = buffers_.element(cursor);
    if (!b->cpu_dirty) continue;
    b->clean();
    b->cpu_dirty = false;
  }
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) {
    IntelGen4GdImage* i = images_.element(cursor);
    if (!i->cpu_dirty) continue;
    i->clean();
    i->cpu_dirty = false;
  }
  driver::dma_clean(ConstByteView(heap_memory_.dma.view().first(heap_.used())));
}

bool IntelGen4GraphicsDevice::flush_batch() {
  if (!batch_open_) return true;
  if (!writer_.ok()) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::StateRefused);
  }
  // The end in the dwords kept free, padded to a qword (10.3), and the batch copied into its GPU memory.
  uint64_t n = writer_.count();
  drop_batch();
  words_[n++] = intel_mem::cmd::kMiBatchBufferEnd;
  if (n & 1) words_[n++] = intel_mem::cmd::kMiNoop;
  const ByteView bytes = batch_.dma.view().first(n * 4);
  if (!bytes.copy_from(words_as_bytes(ArrayView<const uint32_t>(words_.view().first(n))))) [[unlikely]] return fail(GdFailure::StateRefused);
  driver::dma_clean(ConstByteView(bytes));
  clean_cpu_writes();
  core_.chipset_flush();
  uint32_t sequence = 0;
  const MemStatus submitted = core_.submit_batch(Engine::Render, batch_.gpu, intel_mem::BatchMode::Privileged, &sequence);
  if (submitted != MemStatus::Ok) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++batches_;
  bool failed = false;
  const MemStatus waited = core_.wait(Engine::Render, sequence, kGdWaitUs, &failed);
  if (waited == MemStatus::Timeout) [[unlikely]] {
    // The device's batch is the only work on the render ring (every submit waits for its batch), and it made no progress for the
    // whole wait: the ring is hung. 10.6: recovered (reset, the request abandoned), so that the next submit runs.
    (void)core_.recover();
    return fail(GdFailure::BatchFailed);
  }
  if (waited != MemStatus::Ok || failed) [[unlikely]] return fail(GdFailure::BatchFailed);
  return true;
}

bool IntelGen4GraphicsDevice::emit_draw(const DrawState& d) {
  if (!batch_open_ && !begin_batch()) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    // 11.15: the render cache written back before a texture drawn into earlier in this batch is sampled.
    bool flushed = true;
    for (const DrawTexture& t : d.textures) flushed = flushed && flushes_.sample_from(t.surface.address, writer_) == MemStatus::Ok;
    if (d.has_color) flushed = flushed && flushes_.render_to(d.color.address, writer_) == MemStatus::Ok;
    for (const RenderSurfaceDesc& t : d.extra_colors) flushed = flushed && flushes_.render_to(t.address, writer_) == MemStatus::Ok;
    if (d.depth.present) flushed = flushed && flushes_.render_to(d.depth.address, writer_) == MemStatus::Ok;
    const DrawStatus s = flushed ? builder_.draw(d, heap_, writer_) : DrawStatus::NoSpace;
    if (s == DrawStatus::Ok) return true;
    if (s == DrawStatus::OutOfMemory) [[unlikely]] return fail(GdFailure::OutOfMemory);
    if ((s != DrawStatus::NoSpace && s != DrawStatus::NoHeap) || attempt == 1) [[unlikely]] return fail(GdFailure::StateRefused);
    // The batch or the heap is full: run what is there and draw again in a fresh batch (whose prologue resets the state).
    if (!flush_batch() || !begin_batch()) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);
}

// --- Replay ------------------------------------------------------------------------------------------------------------------------------

bool IntelGen4GraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  IntelGen4GdImage* color = owned(images_, pass.color);
  IntelGen4GdImage* depth = owned(images_, pass.depth);
  if ((pass.color && !color) || (pass.depth && !depth) || (!color && !depth)) [[unlikely]] return fail(GdFailure::BadPass);
  // Colour targets 1 .. n - 1 (kFeatureMultipleTargets): images of this device, every one present (kFeature4ColorTargetGaps is not
  // offered, so there is no gap and target 0 is there too), colour attachments of the pass's size, each once.
  const uint32_t count = pass.color_target_count;
  if (count == 0 || count > kMaxRenderTargets || (count > 1 && !color)) [[unlikely]] return fail(GdFailure::BadPass);
  IntelGen4GdImage* extra[kMaxRenderTargets - 1] = {};
  for (uint32_t t = 1; t < count; ++t) {
    IntelGen4GdImage* image = owned(images_, pass.extra_colors[t - 1]);
    if (!image || image->depth() || !(image->usage() & graphics::kImageColorAttachment) || image == color ||
        image->extent().width != color->extent().width || image->extent().height != color->extent().height) [[unlikely]]
      return fail(GdFailure::BadPass);
    for (uint32_t k = 1; k < t; ++k)
      if (extra[k - 1] == image) [[unlikely]] return fail(GdFailure::BadPass);
    if (pass.level[t] != 0 || pass.first_layer[t] != 0) [[unlikely]] return fail(GdFailure::BadPass);
    extra[t - 1] = image;
  }
  // One level and one layer per image (kFeature2MipmappedLayers and kFeature2LayeredTargets are not offered).
  if (pass.level[0] != 0 || pass.first_layer[0] != 0 || pass.level[graphics::kMaxColorTargets] != 0 || pass.first_layer[graphics::kMaxColorTargets] != 0) [[unlikely]]
    return fail(GdFailure::BadPass);
  if ((color && (color->depth() || !(color->usage() & graphics::kImageColorAttachment))) || (depth && !depth->depth())) [[unlikely]]
    return fail(GdFailure::BadPass);
  const graphics::Extent2D e = color ? color->extent() : depth->extent();
  if (color && depth && (depth->extent().width != e.width || depth->extent().height != e.height)) [[unlikely]] return fail(GdFailure::BadPass);
  s.color = color;
  s.depth = depth;
  s.color_count = count;
  for (uint32_t t = 1; t < kMaxRenderTargets; ++t) s.extra[t - 1] = extra[t - 1];
  for (const PassState::Texture& t : s.textures)
    if (s.attached(t.image)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.width = e.width;
  s.height = e.height;
  return clear_pass(s, pass);
}

// The fields every draw of the pass has: targets, framebuffer, the vertex buffers that are bound.
bool IntelGen4GraphicsDevice::base_state(PassState& s, DrawState& d) {
  d.has_color = s.color != nullptr;
  if (s.color) d.color = s.color->render_target();
  for (uint32_t t = 1; t < s.color_count; ++t) s.extra_targets[t - 1] = s.extra[t - 1]->render_target();
  d.extra_colors = ArrayView<const RenderSurfaceDesc>(s.extra_targets, s.color_count - 1);
  d.depth.present = false;
  if (s.depth) d.depth = s.depth->depth_buffer();
  d.fb_width = s.width;
  d.fb_height = s.height;
  return true;
}

bool IntelGen4GraphicsDevice::clear_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  const bool color = s.color && pass.clear_color;
  const bool depth = s.depth && pass.clear_depth;
  const bool stencil = s.depth && s.depth->stencil() && pass.clear_stencil;
  if (!color && !depth && !stencil) return true;
  DrawState d;
  if (!base_state(s, d)) [[unlikely]] return false;
  d.has_color = color;
  d.depth.present = depth || stencil;
  const IntelGen4GdProgram* program = depth ? (stencil ? clear_depth_stencil_ : clear_depth_) : (stencil ? clear_stencil_ : clear_color_);
  d.program = &program->program;
  d.program_address = program->memory.gpu;
  const float w = static_cast<float>(s.width), h = static_cast<float>(s.height);
  d.viewport.m00 = w / 2;
  d.viewport.m30 = w / 2;
  d.viewport.m11 = h / 2;
  d.viewport.m31 = h / 2;
  // Every pixel gets the clear depth: no z scale, the depth as translation (clamped as a depth image keeps it; a NaN takes 0).
  const float z = pass.clear_depth_value;
  d.viewport.m22 = 0;
  d.viewport.m32 = z >= 0.0f ? (z <= 1.0f ? z : 1.0f) : 0.0f;
  d.viewport.scissor = ScissorBox{0, 0, static_cast<uint16_t>(s.width - 1), static_cast<uint16_t>(s.height - 1)};
  d.raster.cull = CullMode::None;
  d.raster.first_vertex_convention = true;
  if (depth) {
    d.cc.depth_test = true;
    d.cc.depth_function = enums::CompareFunction3d::kAlways;
    d.cc.depth_write = true;
  }
  // The stencil clear (11.14: a rectangle, the test ALWAYS, REPLACE with the clear value, every bit written); a depth clear alone keeps
  // the stencil (the test off), a stencil clear alone the depth (depth test and write off).
  if (stencil) d.cc = clear_stencil_state(d.cc, pass.clear_stencil_value);
  uint32_t fs_constants[4] = {__builtin_bit_cast(uint32_t, pass.clear_color_value.x), __builtin_bit_cast(uint32_t, pass.clear_color_value.y),
                              __builtin_bit_cast(uint32_t, pass.clear_color_value.z), __builtin_bit_cast(uint32_t, pass.clear_color_value.w)};
  const uint32_t vs_constants[4] = {};
  d.vs_constants = ArrayView<const uint32_t>(vs_constants, 4);
  d.fs_constants = ArrayView<const uint32_t>(fs_constants, 4);
  VertexBuffer vb;
  vb.index = 0;
  vb.pitch = 16;
  vb.address = clear_vertices_.gpu;
  vb.size = sizeof(kClearRectangle);
  d.vertex_buffers = ArrayView<const VertexBuffer>(&vb, 1);
  VertexAttribute position;
  position.format = format::kR32g32b32a32Float;
  position.components = 4;
  d.attributes = ArrayView<const VertexAttribute>(&position, 1);
  d.primitive.topology = enums::PrimTopoType3d::kTrilist;
  d.primitive.vertex_count = 6;
  // clear_color_value clears every target: target 0 with the depth and stencil clear, each further one by itself as target 0 of a draw
  // with the colour program (no depth buffer).
  d.extra_colors = ArrayView<const RenderSurfaceDesc>();
  if ((color || d.depth.present) && !emit_draw(d)) [[unlikely]] return false;
  if (!color) return true;
  d.depth.present = false;
  d.cc = CcStateDesc{};
  d.program = &clear_color_->program;
  d.program_address = clear_color_->memory.gpu;
  for (uint32_t t = 1; t < s.color_count; ++t) {
    d.color = s.extra[t - 1]->render_target();
    if (!emit_draw(d)) [[unlikely]] return false;
  }
  return true;
}

bool IntelGen4GraphicsDevice::ensure_identity(uint32_t entries) {
  if (entries <= identity_entries_) return true;
  // Draws already in the open batch read the current buffer: run them before it goes.
  if (batch_open_ && !flush_batch()) [[unlikely]] return false;
  uint32_t size = identity_entries_ ? identity_entries_ : 4096u;
  while (size < entries) size = size <= kGdMaxVertexIds / 2 ? size * 2 : kGdMaxVertexIds;
  release(identity_);
  identity_entries_ = 0;
  if (allocate(uint64_t{size} * 4u, identity_) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const ByteView bytes = identity_.dma.view();
  for (uint32_t i = 0; i < size; ++i) write_le32(bytes, uint64_t{i} * 4u, i);
  driver::dma_clean(ConstByteView(bytes.first(uint64_t{size} * 4u)));
  identity_entries_ = size;
  return true;
}

// The highest fetch index (index + base vertex) of `count` indices from `first`, read from the CPU's view of the index buffer (the GPU
// never writes buffers on this device). False when an index plus the base vertex is negative or does not fit 32 bits.
bool IntelGen4GraphicsDevice::index_range(const IntelGen4GdBuffer& buffer, uint64_t offset, uint32_t bytes, uint32_t first, uint32_t count, int32_t base,
                                          uint64_t* last) {
  const ConstByteView view = buffer.contents();
  uint64_t highest = 0;
  int64_t lowest = INT64_MAX;
  for (uint32_t n = 0; n < count; ++n) {
    const uint64_t at = offset + (uint64_t{first} + n) * bytes;
    const uint32_t index = bytes == 2 ? uint32_t(view[at]) | uint32_t(view[at + 1]) << 8 : read_le32(view, at);
    highest = index > highest ? index : highest;
    lowest = int64_t{index} < lowest ? int64_t{index} : lowest;
  }
  const int64_t top = int64_t(highest) + base, bottom = lowest + base;
  if (bottom < 0 || top > int64_t{UINT32_MAX}) [[unlikely]] return false;
  *last = static_cast<uint64_t>(top);
  return true;
}

bool IntelGen4GraphicsDevice::draw(PassState& s, const RecordedCommand& c, bool indexed) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  // The topology picks the program class and the 3DPRIMITIVE topology (11.5). The adjacency lists need a geometry stage and patches
  // tessellation, neither of which is offered.
  DrawClass primitive = DrawClass::Triangles;
  uint32_t topology = enums::PrimTopoType3d::kTrilist, per_primitive = 3;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: break;
    case graphics::PrimitiveTopology::LineList:
      primitive = DrawClass::Lines;
      topology = enums::PrimTopoType3d::kLinelist;
      per_primitive = 2;
      break;
    case graphics::PrimitiveTopology::PointList:
      primitive = DrawClass::Points;
      topology = enums::PrimTopoType3d::kPointlist;
      per_primitive = 1;
      break;
    default: [[unlikely]] return fail(GdFailure::Unsupported);
  }
  const uint32_t count = c.instance_count == 0 ? 0 : c.count - c.count % per_primitive;   // (an incomplete last primitive is not drawn)
  if (count == 0) return true;
  const IntelGen4GdPipeline& p = *s.pipeline;
  const graphics::GraphicsPipelineDesc& pd = p.desc;
  // Inside an occlusion query the pixel statistics count the samples (11.10, 11.16), with the program built for them.
  const bool counting = s.occlusion_open != 0;
  // The variant of the pass's depth image: none, depth alone, or depth with a stencil plane (the stencil test needs one: without it the
  // test is off, as the interface's draws without a stencil plane have no stencil to test).
  const uint32_t variant = !s.depth ? kNoDepth : (s.depth->stencil() ? (counting ? kStencilCounted : kStencil) : (counting ? kDepthCounted : kDepth));
  const IntelGen4GdProgram* program = p.programs[static_cast<uint32_t>(primitive)][variant];
  DrawState d;
  if (!base_state(s, d)) [[unlikely]] return false;
  d.program = &program->program;
  d.program_address = program->memory.gpu;
  // The pipeline writes colour targets 0 .. color_target_count - 1, which the pass must have (the others it has are not written).
  if (pd.color_target_count > s.color_count || (!s.color && pd.color_target_count > 1)) [[unlikely]] return fail(GdFailure::BadDraw);
  // One blend state for every target (kFeatureIndependentBlend is not offered): each target's surface state has the same blend enable
  // and channel write disables (11.11, 11.12).
  d.color.write_disables = p.write_disables;
  d.color.blend = p.cc.blend.enable;
  for (uint32_t t = 1; t < s.color_count; ++t) {
    s.extra_targets[t - 1].write_disables = p.write_disables;
    s.extra_targets[t - 1].blend = p.cc.blend.enable;
  }

  // The scissor (always on: the target without one). An empty one draws nothing.
  int64_t x0 = 0, y0 = 0, x1 = s.width, y1 = s.height;
  if (s.has_scissor) {
    x0 = s.scissor.x > 0 ? s.scissor.x : 0;
    y0 = s.scissor.y > 0 ? s.scissor.y : 0;
    const int64_t ex = int64_t{s.scissor.x} + s.scissor.width, ey = int64_t{s.scissor.y} + s.scissor.height;
    x1 = ex < x1 ? ex : x1;
    y1 = ey < y1 ? ey : y1;
  }
  if (x1 <= x0 || y1 <= y0) return true;
  d.viewport.scissor = ScissorBox{static_cast<uint16_t>(x0), static_cast<uint16_t>(y0), static_cast<uint16_t>(x1 - 1), static_cast<uint16_t>(y1 - 1)};
  // The viewport transform of 11.9 for the interface's clip space (+Y down, z 0 to w): window = origin + (ndc + 1) * size / 2.
  const graphics::Viewport vp = s.has_viewport ? s.viewport : graphics::Viewport{0, 0, static_cast<float>(s.width), static_cast<float>(s.height), 0, 1};
  if (!(vp.width > 0) || !(vp.height > 0)) [[unlikely]] return fail(GdFailure::BadDraw);
  d.viewport.m00 = vp.width / 2;
  d.viewport.m30 = vp.x + vp.width / 2;
  d.viewport.m11 = vp.height / 2;
  d.viewport.m31 = vp.y + vp.height / 2;
  d.viewport.m22 = vp.max_depth - vp.min_depth;
  d.viewport.m32 = vp.min_depth;
  d.min_depth = vp.min_depth < vp.max_depth ? vp.min_depth : vp.max_depth;
  d.max_depth = vp.min_depth < vp.max_depth ? vp.max_depth : vp.min_depth;

  // Lines and points are front faces and never culled (11.9 culls triangles only; the interface draws them whatever the cull mode).
  // They are drawn one pixel wide (the interface's aliased lines and unsized points): line width 1 (u3.1, last pixel off) and point
  // width 1 from the state (kFeature2LineModes and kFeature3PointSize are not offered, so line_mode and points are not read).
  d.raster.cull = primitive == DrawClass::Triangles ? p.cull : CullMode::None;
  d.raster.front_ccw = p.front_ccw;
  d.raster.line_width = 1.0f;
  d.raster.line_smooth = false;
  d.raster.last_pixel = false;
  d.raster.point_width = 1.0f;
  d.raster.point_size_from_vertex = false;
  d.raster.sprite_points = false;
  d.raster.first_vertex_convention = program->first_vertex_convention;
  d.statistics = counting;
  d.depth_bias = p.depth_bias;
  d.cc = p.cc;
  if (!s.depth) {
    d.cc.depth_test = false;
    d.cc.depth_write = false;
  }
  if (!s.depth || !s.depth->stencil()) d.cc.stencil = false;
  // A logic operation works on UNORM targets only (11.11), and the interface writes an sRGB or float target as if there were none (the
  // colour itself: the pipeline's blending is off with it). COLOR_CALC_STATE is one for every target, so a pass whose written targets are
  // all sRGB or float draws with the logic operation off; a pass that mixes them with UNORM targets would need it on for some targets
  // and off for the others, which the hardware cannot do: Unsupported (open gap).
  if (d.cc.logic_op && s.color) {
    const uint32_t written = pd.color_target_count;
    uint32_t exempt = s.color->logic_exempt() ? 1u : 0u;
    for (uint32_t t = 1; t < written; ++t) exempt += s.extra[t - 1]->logic_exempt();
    if (exempt != 0 && exempt != written) [[unlikely]] return fail(GdFailure::Unsupported);
    if (exempt != 0) d.cc.logic_op = false;
  }
  for (uint32_t k = 0; k < 4; ++k) d.constant_color[k] = p.constant_color[k];
  d.vs_constants = ArrayView<const uint32_t>(s.constants, kGdPushConstantBytes / 4);
  d.fs_constants = d.vs_constants;

  // Instancing (11.5): 3DPRIMITIVE's instance count; the first instance is applied to the per-instance buffers' start addresses (instance
  // n reads element first_instance + n / step_rate), so the start instance field stays 0 (the 965 has none) and the instance ID counts
  // from 0, as TGSI's INSTANCEID does.
  d.primitive.instance_count = c.instance_count;
  d.primitive.start_instance = 0;
  // Vertex buffers: one hardware buffer for each slot and stepping the kernel's attributes read, from the slot's offset to the end of
  // the buffer.
  uint32_t buffers = 0;
  for (uint32_t hw = 0; hw < p.hw_buffer_count; ++hw) {
    if ((p.hw_used & (1u << hw)) == 0) continue;
    const IntelGen4GdPipeline::HwBuffer& h = p.hw_buffers[hw];
    const PassState::Binding& b = s.vertex[h.slot];
    if (!b.buffer || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t pitch = h.slot == 0 ? pd.vertex_stride : pd.slot_strides[h.slot];
    uint64_t start = b.offset;
    if (h.per_instance) {
      // The elements the instances read must lie in the buffer (965/G4X do not check; Ironlake would read 0).
      const uint64_t last = uint64_t{c.first_instance} + (h.step_rate ? (c.instance_count - 1u) / h.step_rate : 0u);
      const uint64_t room = b.buffer->size() - b.offset;
      if (h.reach > room || (pitch != 0 && last > (room - h.reach) / pitch)) [[unlikely]] return fail(GdFailure::BadDraw);
      start += uint64_t{c.first_instance} * pitch;
    }
    VertexBuffer& v = s.buffers[buffers++];
    v = VertexBuffer{};
    v.index = hw;
    v.pitch = pitch;
    v.per_instance = h.per_instance;
    // Step rate 0 (every instance the same element) as the largest rate: instance n < 2^32 - 1 reads element n / (2^32 - 1) = 0.
    v.step_rate = h.per_instance ? (h.step_rate ? h.step_rate : 0xFFFFFFFFu) : 0u;
    v.address = b.buffer->address() + static_cast<uint32_t>(start);
    v.size = static_cast<uint32_t>(b.buffer->fetch_size() - start);
  }
  d.attributes = ArrayView<const VertexAttribute>(p.attributes, p.attribute_count);
  d.primitive.topology = topology;
  d.primitive.vertex_count = count;
  d.primitive.start = c.first;
  uint64_t last_fetch = uint64_t{c.first} + count - 1u;   // the highest fetch index (sequential: the last vertex)
  if (indexed) {
    const PassState::Binding& b = s.index;
    const uint32_t bytes = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    if (!b.buffer || b.offset % bytes != 0 || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t available = (b.buffer->size() - b.offset) / bytes;
    if (c.first > available || available - c.first < count) [[unlikely]] return fail(GdFailure::BadDraw);
    d.indexed = true;
    d.index.index_bytes = bytes;
    d.index.address = b.buffer->address() + static_cast<uint32_t>(b.offset);
    d.index.size = static_cast<uint32_t>(available * bytes);
    d.primitive.indexed = true;
    d.primitive.base_vertex = c.vertex_offset;
    if (program->program.vertex_id_component != kNoComponent && !index_range(*b.buffer, b.offset, bytes, c.first, count, c.vertex_offset, &last_fetch))
      [[unlikely]]
      return fail(GdFailure::BadDraw);
  } else if (c.vertex_offset != 0) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  // VertexID / InstanceID: the program's system-value element reads the vertex ID from the identity buffer at the fetch index (TGSI's
  // VERTEXID: the index with the base vertex added, or the vertex number from `first`), the instance ID from control 6.
  if (program->program.system_values) {
    const bool reads_vertex_id = program->program.vertex_id_component != kNoComponent;
    if (reads_vertex_id && last_fetch >= kGdMaxVertexIds) [[unlikely]] return fail(GdFailure::Unsupported);
    if (!ensure_identity(reads_vertex_id ? static_cast<uint32_t>(last_fetch + 1u) : 1u)) [[unlikely]] return false;
    VertexBuffer& v = s.buffers[buffers++];
    v = VertexBuffer{};
    v.index = p.hw_buffer_count;   // (after the attributes' buffers: at most 16 + 1)
    v.pitch = reads_vertex_id ? 4u : 0u;
    v.address = identity_.gpu;
    v.size = identity_entries_ * 4u;
    d.system_buffer = v.index;
  } else if (buffers == 0) {
    // A kernel without inputs still gets one element (0, 0, 0, 1 with nothing fetched, 11.5); it names buffer 0, which must be valid.
    if (!ensure_identity(1)) [[unlikely]] return false;
    VertexBuffer& v = s.buffers[buffers++];
    v = VertexBuffer{};
    v.address = identity_.gpu;
    v.size = 4;
  }
  d.vertex_buffers = ArrayView<const VertexBuffer>(s.buffers, buffers);

  // Textures (11.12, 11.13): unit u is texture u of the pixel kernel.
  const uint32_t textures = program->program.textures;
  for (uint32_t u = 0; u < textures; ++u) {
    IntelGen4GdImage* image = s.textures[u].image;
    // The image must be of the kind the kernel samples (its message has the target's coordinates; kFeatureTextureKinds).
    if (!image || image->kind() != p.sampler_kind[u]) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& g = s.textures[u].sampler;
    // (min/max reduction and texel coordinates are not offered: kFeature2SamplerReductions and kFeature2UnnormalizedCoordinates are clear)
    if (g.reduction != graphics::SamplerReduction::Weighted || g.unnormalized || g.max_anisotropy > graphics::kMaxAnisotropy) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    DrawTexture& t = s.draw_textures[u];
    t = DrawTexture{};
    t.surface = image->texture();
    SamplerDesc& h = t.sampler;
    // Minification and magnification filters apart (kFeature2SeparateFilters: SAMPLER_STATE has a field for each, 11.13). Anisotropic
    // filtering (kFeature2SamplerState) replaces a linear filter only, as the interface defines it (max_anisotropy above 1 with a Linear
    // filter); a nearest one stays nearest. The ratio is rounded down to the hardware's even steps (11.13: min((ratio - 2) / 2, 7)).
    const bool anisotropic = g.max_anisotropy > 1;
    auto filter = [anisotropic](graphics::Filter f) {
      return f != graphics::Filter::Linear ? TexFilter::Nearest : anisotropic ? TexFilter::Anisotropic : TexFilter::Linear;
    };
    h.min = filter(g.filter);
    h.mag = filter(graphics::magnification_filter(g));
    h.max_anisotropy = anisotropic ? static_cast<float>(g.max_anisotropy) : 2.0f;
    h.mip = g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : g.mip_filter == graphics::MipFilter::Nearest ? MipFilter::Nearest : MipFilter::None;
    const float top = static_cast<float>(image->mip_levels() - 1);
    h.lod_bias = g.lod_bias;
    h.min_lod = g.min_lod > 0 ? (g.min_lod < top ? g.min_lod : top) : 0;
    h.max_lod = g.max_lod > 0 ? (g.max_lod < top ? g.max_lod : top) : 0;
    h.wrap_s = tex_wrap(g.address_u);
    h.wrap_t = tex_wrap(g.address_v);
    // The third coordinate (kFeatureTextureKinds): a volume's depth is clamped (the interface has no third address mode), an array's
    // layer index is not wrapped. A cube is sampled without filtering across faces: SAMPLER_STATE's three modes "clamp" rather than
    // "cube" (11.13, build_sampler_state with seamless_cube off), whatever the address modes say.
    h.wrap_r = TexWrap::ClampToEdge;
    h.target = image->surface_type();
    h.seamless_cube = false;
    if (fit_sampler_to_format(gen_, image->surface_format(), &h, nullptr) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::Vec4 border = graphics::sampler_border_value(g);
    t.border[0] = border.x;
    t.border[1] = border.y;
    t.border[2] = border.z;
    t.border[3] = border.w;
  }
  d.textures = ArrayView<const DrawTexture>(s.draw_textures, textures);
  return emit_draw(d);
}

bool IntelGen4GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  IntelGen4GdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  UniquePointer<PassState> state = UniquePointer<PassState>::make(allocator_);
  if (!state) [[unlikely]] return fail(GdFailure::OutOfMemory);
  PassState& s = *state;
  drop_batch();
  const ConstByteView constants = recorder->constants();
  bool ok = true;
  for (const RecordedCommand c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: ok = begin_pass(s, c.pass); break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        s.in_pass = false;
        s.color = s.depth = nullptr;
        for (IntelGen4GdImage*& e : s.extra) e = nullptr;
        s.color_count = 1;
        break;
      case RecordedCommandType::BindPipeline: {
        const IntelGen4GdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelGen4GdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.vertex[c.unit] = PassState::Binding{b, c.offset};
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelGen4GdBuffer* b = owned(buffers_, c.buffer);
        if (c.buffer && !b) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.index = PassState::Binding{b, c.offset};
        s.index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed) || pushed.size() > kGdPushConstantBytes) [[unlikely]] {
          ok = fail(GdFailure::NotRecorded);
          break;
        }
        for (uint32_t i = 0; i < kGdPushConstantBytes / 4; ++i) s.constants[i] = uint64_t{i} * 4 + 4 <= pushed.size() ? read_le32(pushed, uint64_t{i} * 4) : 0;
        break;
      }
      case RecordedCommandType::BindTexture: {
        IntelGen4GdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !(image->usage() & graphics::kImageSampled)) [[unlikely]] {
          ok = fail(GdFailure::TextureRefused);
          break;
        }
        if (c.has_view) {
          // (kFeature2MipmappedLayers is not offered: a view must be the whole 2D image)
          const graphics::TextureView& v = c.texture_view;
          // (a view of the image's own kind: every layer of an array, a cube or a volume)
          const bool whole = v.kind == image->kind() && v.base_level == 0 && (v.level_count == 0 || v.level_count == image->mip_levels()) &&
                             v.first_layer == 0 && (v.layer_count == 0 || v.layer_count == image->layer_count());
          if (!whole) [[unlikely]] {
            ok = fail(GdFailure::Unsupported);
            break;
          }
        }
        if (s.in_pass && s.attached(image)) [[unlikely]] {
          ok = fail(GdFailure::BadPass);
          break;
        }
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        break;
      }
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case RecordedCommandType::SetTopology: s.topology = c.topology; break;
      case RecordedCommandType::Draw: ok = draw(s, c, false); break;
      case RecordedCommandType::DrawIndexed: ok = draw(s, c, true); break;
      case RecordedCommandType::BeginQuery: ok = begin_query(s, c.unit, c.count & 0xFFu); break;
      case RecordedCommandType::EndQuery: ok = end_query(s, c.count == 1, c.unit); break;
      default:
        // Compute, resolves, copies, several viewports and the other optional commands: none of their feature bits is offered.
        ok = fail(GdFailure::Unsupported);
        break;
    }
    if (!ok) [[unlikely]] {
      drop_batch();   // the half-written batch is dropped: what was run before stays done
      return false;
    }
  }
  if (s.in_pass) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::BadPass);   // a pass that never ended is not run
  }
  if (s.open_count != 0) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::BadQuery);   // every query begun is ended before end()
  }
  if (!flush_batch()) [[unlikely]] return false;
  return read_queries(s, *recorder);
}

// --- Queries (11.16) ---------------------------------------------------------------------------------------------------------------------

bool IntelGen4GraphicsDevice::snapshot(bool timestamp, uint32_t address) {
  if (!batch_open_ && !begin_batch()) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const MemStatus st = timestamp ? emit_timestamp_snapshot(gen_, address, writer_) : emit_occlusion_snapshot(gen_, address, writer_);
    if (st == MemStatus::Ok) return true;
    if (st != MemStatus::NoSpace || attempt == 1) [[unlikely]] return fail(GdFailure::StateRefused);
    if (!flush_batch() || !begin_batch()) [[unlikely]] return false;   // the batch is full: run it (the counter is not reset)
  }
  return fail(GdFailure::StateRefused);
}

bool IntelGen4GraphicsDevice::begin_query(PassState& s, uint32_t slot, uint32_t kind) {
  using graphics::QueryKind;
  const QueryKind k = static_cast<QueryKind>(kind);
  const bool occlusion = k == QueryKind::Occlusion || k == QueryKind::OcclusionPredicate;
  const bool timing = (k == QueryKind::Timestamp || k == QueryKind::TimestampFrequency || k == QueryKind::TimestampDisjoint) && timestamps_offered();
  if (!occlusion && !timing) [[unlikely]] return fail(GdFailure::Unsupported);   // the statistics queries are not offered
  // A slot is used once in a command buffer.
  if (slot >= graphics::kMaxOcclusionQueries || s.query_kind[slot] != PassState::kNoQuery) [[unlikely]] return fail(GdFailure::BadQuery);
  if (queries_.gpu == 0 && allocate(kGdQueryBytes, queries_) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::OutOfMemory);
  s.query_kind[slot] = static_cast<uint8_t>(kind);
  s.open_queries[s.open_count++] = static_cast<uint16_t>(slot);
  if (!occlusion) return true;   // a timestamp is taken at the end
  ++s.occlusion_open;
  return snapshot(false, queries_.gpu + slot * 16u);
}

bool IntelGen4GraphicsDevice::end_query(PassState& s, bool by_slot, uint32_t slot) {
  if (s.open_count == 0) [[unlikely]] return fail(GdFailure::BadQuery);
  uint32_t at = s.open_count - 1;   // without a slot: the last query begun that is still open
  if (by_slot) {
    at = 0;
    while (at < s.open_count && s.open_queries[at] != slot) ++at;
    if (at == s.open_count) [[unlikely]] return fail(GdFailure::BadQuery);
  }
  slot = s.open_queries[at];
  for (uint32_t i = at; i + 1 < s.open_count; ++i) s.open_queries[i] = s.open_queries[i + 1];
  --s.open_count;
  s.query_ended[slot] = true;
  using graphics::QueryKind;
  const QueryKind k = static_cast<QueryKind>(s.query_kind[slot]);
  if (k == QueryKind::Occlusion || k == QueryKind::OcclusionPredicate) {
    --s.occlusion_open;
    return snapshot(false, queries_.gpu + slot * 16u + 8u);
  }
  if (k == QueryKind::Timestamp) return snapshot(true, queries_.gpu + slot * 16u + 8u);
  return true;
}

bool IntelGen4GraphicsDevice::timestamps_offered() const { return !is_gen4(group_); }
// R16G16B16A16_FLOAT and R32G32B32A32_FLOAT render, blend and sample everywhere, but the 965 and G4X do not filter 32-bit float textures
// (11.12, quirk 34): only Ironlake gives the interface's linear filtering of both formats.
bool IntelGen4GraphicsDevice::float_formats_offered() const { return gen_ == GenIndex::Ironlake; }
// R16G16B16A16_UNORM blends from G4X on (Formats companion, column Blend).
bool IntelGen4GraphicsDevice::unorm16_formats_offered() const { return gen_ != GenIndex::Gen4; }

uint64_t IntelGen4GraphicsDevice::timestamp_ns(uint64_t raw) {
  // G4X and Ironlake count microseconds (1024 ns or 1000 ns ticks) in the upper dword (11.16, mainline's rate); it wraps after 2^32 ticks
  // (73 minutes), which is carried into an epoch so that the clock does not go back (timestamps read further apart than that miss
  // epochs: the hardware gives no way to tell).
  const uint32_t ticks = static_cast<uint32_t>(raw >> 32);
  if (timestamp_seen_ && ticks < timestamp_last_) ++timestamp_epochs_;
  timestamp_seen_ = true;
  timestamp_last_ = ticks;
  const uint64_t tick_ns = is_g4x(group_) ? 1024u : 1000u;
  return ((timestamp_epochs_ << 32) + ticks) * tick_ns;
}

bool IntelGen4GraphicsDevice::read_queries(const PassState& s, IntelGen4GdCommands& recorder) {
  if (queries_.gpu == 0) return true;
  const ConstByteView memory(queries_.dma.view().first(kGdQueryBytes));
  driver::dma_invalidate(memory);
  using graphics::QueryKind;
  for (uint32_t slot = 0; slot < graphics::kMaxOcclusionQueries; ++slot) {
    if (!s.query_ended[slot]) continue;
    const uint64_t start = read_le64(memory, uint64_t{slot} * 16u), end = read_le64(memory, uint64_t{slot} * 16u + 8u);
    uint64_t value = 0;
    switch (static_cast<QueryKind>(s.query_kind[slot])) {
      case QueryKind::Occlusion: value = occlusion_result(start, end); break;
      case QueryKind::OcclusionPredicate: value = occlusion_result(start, end) != 0; break;
      case QueryKind::Timestamp: value = timestamp_ns(end); break;
      case QueryKind::TimestampFrequency: value = 1'000'000'000u; break;   // the timestamps are nanoseconds
      case QueryKind::TimestampDisjoint: value = 0; break;                 // (the device cannot tell)
      default: [[unlikely]] return fail(GdFailure::BadQuery);
    }
    recorder.set_occlusion_result(slot, value);
  }
  return true;
}

bool IntelGen4GraphicsDevice::present(graphics::IImage* image) {
  IntelGen4GdImage* i = owned(images_, image);
  if (!ready_ || !present_valid_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth() || i->rgba()) [[unlikely]] return false;
  failure_ = GdFailure::None;
  failure_line_ = 0;
  BltSurface src;
  src.address = i->address();
  src.pitch = i->pitch();
  src.tiling = Tiling::Linear;
  src.bytes_per_pixel = kBpp;
  BltSurface dst;
  dst.address = present_.address;
  dst.pitch = present_.pitch;
  dst.tiling = present_.tiling;
  dst.bytes_per_pixel = kBpp;
  const graphics::Extent2D e = i->extent();
  const uint32_t w = e.width < present_.width ? e.width : present_.width;
  const uint32_t h = e.height < present_.height ? e.height : present_.height;
  // A batch of the BLT commands alone (11.17 shares the render ring; no 3D state is needed).
  open_writer();
  if (flushes_.blt_access(src.address, false, writer_) != MemStatus::Ok || flushes_.blt_access(dst.address, true, writer_) != MemStatus::Ok ||
      blt_copy(gen_, dst, 0, 0, src, 0, 0, w, h, writer_) != MemStatus::Ok) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::StateRefused);
  }
  return flush_batch();
}

}  // namespace hardware::intel_gen4
