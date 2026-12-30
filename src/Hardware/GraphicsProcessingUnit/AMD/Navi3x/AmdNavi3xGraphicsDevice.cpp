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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGraphicsDevice.hpp"

#if defined(AMD_NAVI3X_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGdState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSurface.hpp"

namespace hardware::amd_navi3x {

namespace {

namespace g = graphics;
namespace sf = emulation::softfloat;
namespace abi = amd_isa::tgsi_abi;
namespace r = reg::render;
namespace en = reg::render::enums;
namespace d = reg::render::desc;
using state::RegList;
using state::RegWrite;

static_assert(kGdTableBytes == abi::kTableBytes, "the descriptor table of the shader ABIs");
static_assert(kGdTextureUnits == abi::kMaxSamplers && kGdVertexAttributes == abi::kMaxAttributes, "the ABIs' descriptor slots");
static_assert(abi::kNggVsConstSgpr == 8 && abi::kNggVsTableSgpr == 10 && abi::kNggVsAttrRingSgpr == 12 &&
                  abi::kNggVsUserSgprs == gd::kTgsiVsUserSgprs && abi::kNggPsUserSgprs == gd::kPsUserSgprs,
              "the NGG ABI's user SGPRs: GS user data 0 is s8");

constexpr uint32_t kOne = 0x3F800000u, kMinusOne = 0xBF800000u, kZero = 0;
constexpr uint32_t kImageType2d = 9;   // SQ_RSRC_IMG_2D (descriptor TYPE, status file G-FACTS)
// SQ_SEL_* of the descriptors' DST_SEL fields.
constexpr uint8_t kSel0 = 0, kSel1 = 1, kSelX = 4, kSelY = 5, kSelZ = 6, kSelW = 7;
// The sampler codes (status file G-FACTS): SQ_TEX_CLAMP, SQ_TEX_XY_FILTER, SQ_TEX_BORDER_COLOR.
constexpr uint32_t kTexWrap = 0, kTexMirror = 1, kTexClampLastTexel = 2, kTexMirrorOnceLastTexel = 3, kTexClampBorder = 6;
constexpr uint32_t kTexFilterPoint = 0, kTexFilterBilinear = 1;
constexpr uint32_t kBorderTransparentBlack = 0, kBorderOpaqueBlack = 1, kBorderOpaqueWhite = 2;

uint32_t bits(float value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t align_up32(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint64_t align_up64(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// The words of a block of GPU memory. The blocks are 256-byte aligned (the queue's alignment), so the view casts.
ArrayView<uint32_t> words_of(ByteView bytes) {
  ArrayView<uint32_t> out;
  if (!bytes.try_cast<uint32_t>(&out)) [[unlikely]] return ArrayView<uint32_t>();
  return out;
}

// A non-negative float in 4.8 fixed point (sampler LODs), clamped to [0, 0xFFF]; NaN gives 0.
uint32_t lod_4_8(float value) {
  sf::Env env;
  const uint32_t v = bits(value);
  if (sf::is_nan(sf::Format::F32, v) || (v >> 31) != 0) return 0;
  if ((v & 0x7FFFFFFFu) >= 0x41800000u /* 16.0 */) return 0xFFF;
  const uint64_t scaled = sf::mul(sf::Format::F32, v, 0x43800000u /* 256.0 */, env);
  const int64_t n = sf::to_int(sf::Format::F32, scaled, 32, true, env);
  return n < 0 ? 0 : n > 0xFFF ? 0xFFF : static_cast<uint32_t>(n);
}

bool colour_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }

// The dword of a pixel in memory for 0xAARRGGBB and back: B8G8R8A8 is that word as it is; R8G8B8A8 has red and blue exchanged.
uint32_t to_memory(g::Format f, uint32_t argb) {
  return f == g::Format::B8G8R8A8Unorm ? argb : (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16);
}
uint32_t from_memory(g::Format f, uint32_t word) { return to_memory(f, word); }

struct VertexFormatCode {
  uint32_t format;
  uint8_t sel[4];
};
bool vertex_format(g::VertexFormat f, VertexFormatCode* out) {
  namespace gf = en::Gfx11Format;
  switch (f) {
    case g::VertexFormat::Float1: *out = {gf::kGfx11Format32Float, {kSelX, kSel0, kSel0, kSel1}}; return true;
    case g::VertexFormat::Float2: *out = {gf::kGfx11Format3232Float, {kSelX, kSelY, kSel0, kSel1}}; return true;
    case g::VertexFormat::Float3: *out = {gf::kGfx11Format323232Float, {kSelX, kSelY, kSelZ, kSel1}}; return true;
    case g::VertexFormat::Float4: *out = {gf::kGfx11Format32323232Float, {kSelX, kSelY, kSelZ, kSelW}}; return true;
    default: return false;
  }
}

// The interface's StencilOp (Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap) as StencilOp
// codes (Navi1x.md 11.14).
bool stencil_op_code(g::StencilOp op, uint32_t* out) {
  using namespace en::StencilOp;
  static constexpr uint32_t kCodes[] = {kStencilKeep, kStencilZero, kStencilReplaceTest, kStencilAddClamp, kStencilSubClamp, kStencilInvert,
                                        kStencilAddWrap, kStencilSubWrap};
  const uint32_t i = static_cast<uint32_t>(op);
  if (i >= sizeof(kCodes) / sizeof(kCodes[0])) [[unlikely]] return false;
  *out = kCodes[i];
  return true;
}

bool stencil_face(const g::StencilState& state, gd::StencilFace* out) {
  gd::StencilFace f;
  f.func = static_cast<uint32_t>(state.compare);   // the interface's order is CompareFrag's
  if (f.func > 7 || !stencil_op_code(state.fail_op, &f.fail) || !stencil_op_code(state.depth_fail_op, &f.depth_fail) ||
      !stencil_op_code(state.pass_op, &f.pass)) [[unlikely]] {
    return false;
  }
  f.reference = state.reference;
  f.test_mask = state.compare_mask;
  f.write_mask = state.write_mask;
  *out = f;
  return true;
}

bool blend_factor(g::BlendFactor f, uint32_t* out) {
  using namespace en::BlendOp;
  static constexpr uint32_t kFactors[] = {kBlendZero, kBlendOne, kBlendSrcColor, kBlendOneMinusSrcColor, kBlendSrcAlpha, kBlendOneMinusSrcAlpha,
                                          kBlendDstColor, kBlendOneMinusDstColor, kBlendDstAlpha, kBlendOneMinusDstAlpha, kBlendSrcAlphaSaturate,
                                          kBlendConstantColor, kBlendOneMinusConstantColor, kBlendConstantAlpha, kBlendOneMinusConstantAlpha};
  const uint32_t i = static_cast<uint32_t>(f);
  if (i >= sizeof(kFactors) / sizeof(kFactors[0])) [[unlikely]] return false;   // the dual-source factors
  *out = kFactors[i];
  return true;
}

uint32_t blend_function(g::BlendOp op) {
  using namespace en::CombFunc;
  static constexpr uint32_t kFunctions[] = {kCombDstPlusSrc, kCombSrcMinusDst, kCombDstMinusSrc, kCombMinDstSrc, kCombMaxDstSrc};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 5 ? kFunctions[i] : kCombDstPlusSrc;
}

uint32_t wrap_code(g::AddressMode mode) {
  switch (mode) {
    case g::AddressMode::Repeat: return kTexWrap;
    case g::AddressMode::ClampToEdge: return kTexClampLastTexel;
    case g::AddressMode::MirrorRepeat: return kTexMirror;
    case g::AddressMode::ClampToBorder: return kTexClampBorder;
    case g::AddressMode::MirrorOnce: return kTexMirrorOnceLastTexel;
  }
  return kTexWrap;
}

uint32_t border_code(g::BorderColor colour) {
  switch (colour) {
    case g::BorderColor::TransparentBlack: return kBorderTransparentBlack;
    case g::BorderColor::OpaqueBlack: return kBorderOpaqueBlack;
    case g::BorderColor::OpaqueWhite: return kBorderOpaqueWhite;
  }
  return kBorderTransparentBlack;
}

// The primitive type and its vertices per primitive (11.4).
bool prim_type(g::PrimitiveTopology topology, uint32_t* prim, uint32_t* vpp) {
  switch (topology) {
    case g::PrimitiveTopology::TriangleList: *prim = en::VgtDiPrimType::kDiPtTrilist; *vpp = 3; return true;
    case g::PrimitiveTopology::LineList: *prim = en::VgtDiPrimType::kDiPtLinelist; *vpp = 2; return true;
    case g::PrimitiveTopology::PointList: *prim = en::VgtDiPrimType::kDiPtPointlist; *vpp = 1; return true;
    default: return false;
  }
}

// The device's clear shaders: the position from the vertex buffer, the colour from CONST[0].
constexpr const char* kClearVs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: MOV OUT[0], IN[0]\n  1: END\n";
constexpr const char* kClearFs = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\n  0: MOV OUT[0], CONST[0]\n  1: END\n";

// A register list with its storage.
template <uint32_t N>
struct Regs {
  RegWrite storage[N];
  RegList list{ArrayView<RegWrite>(storage, N)};
};

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "not recorded";
    case GdFailure::BadPass: return "bad pass";
    case GdFailure::BadDraw: return "bad draw";
    case GdFailure::StateRefused: return "state refused";
    case GdFailure::TextureRefused: return "texture refused";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::JobFailed: return "job failed";
    case GdFailure::Unsupported: return "unsupported";
  }
  return "?";
}

// ============================================================================================================================ resources

class AmdNavi3xGdBuffer final : public g::IBuffer {
 public:
  AmdNavi3xGdBuffer(uint64_t size, uint32_t usage, const GdMemory& memory) : size_(size), usage_(usage), memory_(memory) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.cpu.first(size_); }
  void unmap() override {}   // the GPU reads the memory in place (GTT, snooped)
  uint64_t gpu() const { return memory_.gpu; }
  uint32_t usage() const { return usage_; }
  GdMemory& memory() { return memory_; }

 private:
  uint64_t size_;
  uint32_t usage_;
  GdMemory memory_;
};

class AmdNavi3xGdImage final : public g::IImage {
 public:
  AmdNavi3xGdImage(const g::ImageDesc& desc, uint32_t pitch, uint64_t stencil_offset, const GdMemory& memory)
      : desc_(desc), pitch_(pitch), stencil_offset_(stencil_offset), memory_(memory) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    if (!colour_format(desc_.format) || out.size() != pixel_count()) [[unlikely]] return false;
    const ArrayView<uint32_t> words = words_of(memory_.cpu);
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ArrayView<uint32_t> row = words.subview(uint64_t{y} * pitch_, desc_.extent.width);
      ArrayView<uint32_t> to = out.subview(uint64_t{y} * desc_.extent.width, desc_.extent.width);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) to[x] = from_memory(desc_.format, row[x]);
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    if (pixels.size() != pixel_count()) [[unlikely]] return false;
    return write_rect(g::Rect2D{0, 0, desc_.extent.width, desc_.extent.height}, pixels, desc_.extent.width);
  }
  bool write_rect(const g::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override {
    if (!colour_format(desc_.format) || area.width == 0 || area.height == 0 || area.x < 0 || area.y < 0 || pitch < area.width) [[unlikely]] {
      return false;
    }
    const uint64_t x0 = static_cast<uint64_t>(area.x), y0 = static_cast<uint64_t>(area.y);
    if (x0 > desc_.extent.width || area.width > desc_.extent.width - x0 || y0 > desc_.extent.height ||
        area.height > desc_.extent.height - y0) [[unlikely]] {
      return false;
    }
    if (uint64_t{area.height - 1} * pitch + area.width > pixels.size()) [[unlikely]] return false;
    ArrayView<uint32_t> words = words_of(memory_.cpu);
    for (uint32_t y = 0; y < area.height; ++y) {
      ArrayView<uint32_t> row = words.subview((y0 + y) * pitch_ + x0, area.width);
      const ArrayView<const uint32_t> from = pixels.subview(uint64_t{y} * pitch, area.width);
      for (uint32_t x = 0; x < area.width; ++x) row[x] = to_memory(desc_.format, from[x]);
    }
    return true;
  }

  const g::ImageDesc& desc() const { return desc_; }
  bool depth() const { return desc_.format == g::Format::D32Float; }
  bool has_stencil() const { return stencil_offset_ != 0; }
  uint64_t stencil_gpu() const { return memory_.gpu + stencil_offset_; }
  uint32_t pitch() const { return pitch_; }
  uint64_t gpu() const { return memory_.gpu; }
  GdMemory& memory() { return memory_; }

 private:
  uint64_t pixel_count() const { return uint64_t{desc_.extent.width} * desc_.extent.height; }
  g::ImageDesc desc_;
  uint32_t pitch_;           // texels
  uint64_t stencil_offset_;  // the stencil plane's byte offset (after the depth plane), 0 without one
  GdMemory memory_;
};

class AmdNavi3xGdShaderModule final : public g::IShaderModule {
 public:
  AmdNavi3xGdShaderModule(g::ShaderStage stage, const gpu::ShaderMetadata& metadata, const GdMemory& code)
      : stage_(stage), metadata_(metadata), code_(code) {}
  g::ShaderStage stage() const override { return stage_; }
  const gpu::ShaderMetadata& metadata() const { return metadata_; }
  uint64_t gpu() const { return code_.gpu; }
  GdMemory& code() { return code_; }

 private:
  g::ShaderStage stage_;
  gpu::ShaderMetadata metadata_;
  GdMemory code_;
};

struct GdAttribute {
  uint32_t location = 0, slot = 0, offset = 0, stride = 0, bytes = 0;
  VertexFormatCode format{};
};

class AmdNavi3xGdPipeline final : public g::IPipeline {
 public:
  AmdNavi3xGdPipeline() = default;
  AmdNavi3xGdPipeline(const AmdNavi3xGdPipeline& other) { *this = other; }
  AmdNavi3xGdPipeline& operator=(const AmdNavi3xGdPipeline& other) {
    for (uint32_t i = 0; i < kGdMaxPipelineWrites; ++i) writes[i] = other.writes[i];
    count = other.count;
    for (uint32_t i = 0; i < g::kMaxVertexAttributes; ++i) attributes[i] = other.attributes[i];
    attribute_count = other.attribute_count;
    texture_count = other.texture_count;
    constant_bytes_ = other.constant_bytes_;
    stencil_used = other.stencil_used;
    vertices_per_prim = other.vertices_per_prim;
    param_exports = other.param_exports;
    rdna3 = other.rdna3;
    return *this;
  }
  uint32_t constant_bytes() const override { return constant_bytes_; }
  ArrayView<const RegWrite> view() const { return ArrayView<const RegWrite>(writes, count); }

  RegWrite writes[kGdMaxPipelineWrites] = {};
  uint32_t count = 0;
  GdAttribute attributes[g::kMaxVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t texture_count = 0;
  uint32_t constant_bytes_ = 0;
  bool stencil_used = false;
  uint32_t vertices_per_prim = 3;   // of the topology the subgroup registers were sized for
  uint32_t param_exports = 0;       // the vertex shader's (the attribute ring descriptor's stride)
  bool rdna3 = true;                // the shaders' ABI: kAbiRdna3Ngg (else kAbiTgsiNgg)
};

// ============================================================================================================================ device

AmdNavi3xGraphicsDevice::AmdNavi3xGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAmdNavi3xGdQueue& queue)
    : allocator_(allocator), chip_(chip), queue_(queue), ib_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {}

AmdNavi3xGraphicsDevice::~AmdNavi3xGraphicsDevice() { release_all(); }

void AmdNavi3xGraphicsDevice::release_all() {
  ObjectCursor cursor;
  while (recorders_.first(&cursor)) (void)recorders_.erase(&cursor);
  while (pipelines_.first(&cursor)) (void)pipelines_.erase(&cursor);
  while (modules_.first(&cursor)) {
    queue_.release(modules_.element(cursor)->code());
    (void)modules_.erase(&cursor);
  }
  while (images_.first(&cursor)) {
    queue_.release(images_.element(cursor)->memory());
    (void)images_.erase(&cursor);
  }
  while (buffers_.first(&cursor)) {
    queue_.release(buffers_.element(cursor)->memory());
    (void)buffers_.erase(&cursor);
  }
  queue_.release(scratch_);
  queue_.release(ring_);
  clear_vs_ = clear_fs_ = nullptr;
  for (g::IPipeline*& pipeline : clear_pipelines_) pipeline = nullptr;
  backend_.reset();
  fixed_count_ = 0;
  ready_ = false;
}

bool AmdNavi3xGraphicsDevice::initialize() {
  if (ready_) return true;
  if (chip_.info == nullptr || chip_.render_backends == 0 || chip_.render_backends > 64 || chip_.shader_engines == 0 ||
      chip_.shader_engines > 8) [[unlikely]] {
    return false;
  }
  const uint32_t gc = chip_.info->gc;
  const Optional<amd_isa::IsaTarget> target = amd_isa::target_for_gc_ip(gc >> 24, (gc >> 16) & 0xFF, (gc >> 8) & 0xFF);
  if (!target || !amd_isa::tgsi_compiler_serves(target.value()) || amd_isa::tgsi_abi_for(target.value()) != amd_isa::TgsiAbi::Ngg) [[unlikely]] {
    return false;
  }
  isa_ = target.value();
  backend_ = UniquePointer<amd_isa::AmdIsaShaderBackend>::make(allocator_, allocator_, isa_);
  if (!backend_) [[unlikely]] return false;
  if (!queue_.allocate(kGdBorderTableBytes + kGdDataAlignment, kGdDataAlignment, &scratch_)) [[unlikely]] {
    release_all();
    return false;
  }
  // 11.5: the attribute ring, bytes per SE x SEs, 64 KiB aligned.
  const uint32_t per_se = state::attribute_ring_bytes_per_se(*chip_.info, chip_.l2_bytes);
  if (per_se == 0 || !queue_.allocate(uint64_t{per_se} * chip_.shader_engines, 64 * 1024, &ring_)) [[unlikely]] {
    release_all();
    return false;
  }
  if (!make_fixed_state()) [[unlikely]] {
    release_all();
    return false;
  }
  ready_ = true;
  if (!make_clear_pipelines()) [[unlikely]] {
    release_all();
    return false;
  }
  return true;
}

bool AmdNavi3xGraphicsDevice::make_fixed_state() {
  RegList fixed(ArrayView<RegWrite>(fixed_storage_, sizeof(fixed_storage_) / sizeof(fixed_storage_[0])));
  // 11.7: the graphics preamble. The programs write their own PGM_HI (the shader address space's high bits are 0 here).
  state::PreambleConfig pc;
  pc.shader_engines = chip_.shader_engines;
  pc.address32_high = static_cast<uint32_t>(ring_.gpu >> 32);   // the ring must share the high bits (11.5)
  pc.border_color_address = scratch_.gpu;
  pc.tile_steering_override = chip_.tile_steering_override;
  pc.render_backends = chip_.render_backends;
  if (!state::graphics_preamble(*chip_.info, pc, fixed)) [[unlikely]] return false;
  // 11.5: the attribute ring.
  state::AttributeRing ring;
  ring.address = ring_.gpu;
  ring.bytes_per_se = state::attribute_ring_bytes_per_se(*chip_.info, chip_.l2_bytes);
  ring.shader_engines = chip_.shader_engines;
  ring.descriptor_high = static_cast<uint32_t>(ring_.gpu >> 32);
  if (!state::attribute_ring_registers(*chip_.info, ring, fixed)) [[unlikely]] return false;
  // Navi1x.md 11.14: the window scissor and offset (the screen and generic scissors are the preamble's), one sample with every
  // coverage bit, no alpha-to-mask, the depth block's defaults.
  fixed.add<r::PaScWindowOffset>(0);
  fixed.add<r::PaScWindowScissorTl>(r::PaScWindowScissorTl::kWindowOffsetDisable.place(1));
  fixed.add<r::PaScWindowScissorBr>(r::PaScWindowScissorBr::kBrX.place(kGdMaxDimension) | r::PaScWindowScissorBr::kBrY.place(kGdMaxDimension));
  fixed.add<r::PaScCliprectRule>(r::PaScCliprectRule::kClipRule.place(0xFFFF));
  fixed.add<r::PaScAaConfig>(0);
  fixed.add<r::PaScAaMaskX0y0X1y0>(0xFFFFFFFFu);
  fixed.add<r::PaScAaMaskX0y1X1y1>(0xFFFFFFFFu);
  fixed.add<r::DbEqaa>(0);
  fixed.add<r::DbAlphaToMask>(0);
  fixed.add<r::DbRenderControl>(0);
  fixed.add<r::DbRenderOverride>(0);
  if (!fixed.ok()) [[unlikely]] return false;
  fixed_count_ = fixed.count();
  return true;
}

bool AmdNavi3xGraphicsDevice::make_clear_pipelines() {
  g::ShaderModuleDesc vs;
  vs.stage = g::ShaderStage::Vertex;
  vs.tgsi = kClearVs;
  g::ShaderModuleDesc fs;
  fs.stage = g::ShaderStage::Fragment;
  fs.tgsi = kClearFs;
  clear_vs_ = create_shader_module(vs);
  clear_fs_ = create_shader_module(fs);
  if (clear_vs_ == nullptr || clear_fs_ == nullptr) [[unlikely]] return false;
  g::GraphicsPipelineDesc base;
  base.vertex_shader = clear_vs_;
  base.fragment_shader = clear_fs_;
  base.vertex_stride = 16;
  base.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  base.attribute_count = 1;
  base.cull_mode = g::CullMode::None;
  base.depth_compare = g::CompareOp::Always;
  for (uint32_t mask = 1; mask < kClearKinds; ++mask) {
    g::GraphicsPipelineDesc k = base;
    k.depth_test = k.depth_write = (mask & kClearDepth) != 0;
    if ((mask & kClearColour) == 0) {
      k.blend.custom = true;   // no blending, colour mask 0
      k.blend.write_mask = 0;
    }
    if ((mask & kClearStencil) != 0) {
      k.stencil.enable = true;
      k.stencil.compare = g::CompareOp::Always;
      k.stencil.fail_op = k.stencil.depth_fail_op = k.stencil.pass_op = g::StencilOp::Replace;
    }
    clear_pipelines_[mask] = create_graphics_pipeline(k);
    if (clear_pipelines_[mask] == nullptr) [[unlikely]] return false;
  }
  return true;
}

uint32_t AmdNavi3xGraphicsDevice::clear_mask(const g::RenderPassBegin& pass) const {
  auto* depth = static_cast<const AmdNavi3xGdImage*>(pass.depth);
  const bool depth_ok = depth != nullptr && images_.contains(depth) && depth->depth();
  return (pass.clear_color ? kClearColour : 0u) | (depth_ok && pass.clear_depth ? kClearDepth : 0u) |
         (depth_ok && depth->has_stencil() && pass.clear_stencil ? kClearStencil : 0u);
}

g::DeviceInfo AmdNavi3xGraphicsDevice::info() const {
  g::DeviceInfo info{chip_.info != nullptr ? chip_.info->name : "AMD Navi 3x", g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  info.max_push_constant_bytes = kGdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureAddressModes;
  info.limits.vertex_attributes = kGdVertexAttributes;
  info.limits.varyings = kGdVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = 1;
  info.limits.vertex_buffers = g::kMaxVertexBuffers;
  info.limits.stencil = true;
  info.blend_constant = true;
  return info;
}

g::IBuffer* AmdNavi3xGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kOffered = g::kBufferVertex | g::kBufferIndex;
  if (!ready_ || size == 0 || (usage & ~kOffered) != 0 || size > (uint64_t{1} << 32)) [[unlikely]] return nullptr;
  GdMemory memory;
  if (!queue_.allocate(align_up64(size, 4), kGdDataAlignment, &memory)) [[unlikely]] return nullptr;
  AmdNavi3xGdBuffer* buffer = buffers_.emplace(size, usage, memory);
  if (buffer == nullptr) [[unlikely]] {
    queue_.release(memory);
    return nullptr;
  }
  return buffer;
}

void AmdNavi3xGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  auto* b = static_cast<AmdNavi3xGdBuffer*>(buffer);
  if (b == nullptr || !buffers_.contains(b)) [[unlikely]] return;
  queue_.release(b->memory());
  (void)buffers_.erase(b);
}

g::IImage* AmdNavi3xGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const uint32_t w = desc.extent.width, h = desc.extent.height;
  if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension || desc.samples != 1 || desc.mip_levels != 1 ||
      desc.kind != g::TextureKind::Texture2D || desc.layers != 1 || desc.centre_samples || (desc.stencil && desc.format != g::Format::D32Float))
      [[unlikely]] {
    return nullptr;
  }
  uint32_t pitch = 0;
  uint64_t bytes = 0, alignment = kGdDataAlignment, stencil_offset = 0;
  if (colour_format(desc.format)) {
    constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
    if ((desc.usage & ~kColourUsage) != 0 || desc.usage == 0) [[unlikely]] return nullptr;
    pitch = align_up32(w, kGdLinearPitchTexels);
    bytes = uint64_t{pitch} * h * 4;
  } else if (desc.format == g::Format::D32Float) {
    if (desc.usage != g::kImageDepthAttachment) [[unlikely]] return nullptr;   // the CPU never reads the swizzled layout
    // 11.3: whole 64KB_Z_X blocks of 4-byte (and for the stencil plane 1-byte) elements.
    const Optional<surface::BlockExtent> zb = surface::block_extent(surface::SwizzleMode::k64KB_Z_X, surface::ResourceType::k2D, 2, 0);
    const Optional<surface::BlockExtent> sb = surface::block_extent(surface::SwizzleMode::k64KB_Z_X, surface::ResourceType::k2D, 0, 0);
    if (!zb || !sb || zb->width_log2 > 14 || zb->height_log2 > 14 || sb->width_log2 > 14 || sb->height_log2 > 14) [[unlikely]] return nullptr;
    pitch = align_up32(w, 1u << zb->width_log2);
    bytes = uint64_t{pitch} * align_up32(h, 1u << zb->height_log2) * 4;
    alignment = kGdDepthAlignment;
    if (desc.stencil) {
      // The depth plane is whole 64 KiB blocks, so the stencil plane after it keeps the alignment of its mode.
      stencil_offset = bytes;
      bytes += uint64_t{align_up32(w, 1u << sb->width_log2)} * align_up32(h, 1u << sb->height_log2);
    }
  } else [[unlikely]] {
    return nullptr;
  }
  GdMemory memory;
  if (!queue_.allocate(bytes, alignment, &memory)) [[unlikely]] return nullptr;
  AmdNavi3xGdImage* image = images_.emplace(desc, pitch, stencil_offset, memory);
  if (image == nullptr) [[unlikely]] {
    queue_.release(memory);
    return nullptr;
  }
  return image;
}

void AmdNavi3xGraphicsDevice::destroy_image(g::IImage* image) {
  auto* i = static_cast<AmdNavi3xGdImage*>(image);
  if (i == nullptr || !images_.contains(i)) [[unlikely]] return;
  queue_.release(i->memory());
  (void)images_.erase(i);
}

g::IShaderModule* AmdNavi3xGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_ || desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "no TGSI text";
    return nullptr;
  }
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] {
    shader_message_ = "only vertex and fragment shaders";
    return nullptr;
  }
  if (desc.sampler_constants || desc.rasterizer_ordered) [[unlikely]] {
    shader_message_ = "sampler comparison constants and rasterizer-ordered access are not offered";
    return nullptr;
  }
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  gpu::ShaderOptions options;
  options.color_targets = 1;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_->compile(source, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return nullptr;
  }
  const gpu::ShaderMetadata& m = binary.metadata;
  const uint32_t abi_code = m.target[amd_isa::kTargetAbi];
  if ((abi_code != amd_isa::kAbiRdna3Ngg && abi_code != amd_isa::kAbiTgsiNgg) || m.target[amd_isa::kTargetWaveSize] != 32 ||
      binary.code.size() == 0) [[unlikely]] {
    shader_message_ = "the backend gave code of another ABI";
    return nullptr;
  }
  if (desc.stage == g::ShaderStage::Fragment && (m.color_outputs & ~1u) != 0) [[unlikely]] {
    shader_message_ = "one colour target only";
    return nullptr;
  }
  GdMemory code;
  if (!queue_.allocate(align_up64(binary.code.size(), 4), kGdCodeAlignment, &code)) [[unlikely]] {
    shader_message_ = "out of memory";
    return nullptr;
  }
  (void)code.cpu.first(binary.code.size()).copy_from(binary.code.view());
  AmdNavi3xGdShaderModule* module = modules_.emplace(desc.stage, m, code);
  if (module == nullptr) [[unlikely]] {
    queue_.release(code);
    shader_message_ = "out of memory";
    return nullptr;
  }
  return module;
}

void AmdNavi3xGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  auto* m = static_cast<AmdNavi3xGdShaderModule*>(module);
  if (m == nullptr || !modules_.contains(m)) [[unlikely]] return;
  queue_.release(m->code());
  (void)modules_.erase(m);
}

g::IPipeline* AmdNavi3xGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  auto* vs = static_cast<const AmdNavi3xGdShaderModule*>(desc.vertex_shader);
  auto* fs = static_cast<const AmdNavi3xGdShaderModule*>(desc.fragment_shader);
  if (vs == nullptr || fs == nullptr || !modules_.contains(vs) || !modules_.contains(fs) || vs->stage() != g::ShaderStage::Vertex ||
      fs->stage() != g::ShaderStage::Fragment) [[unlikely]] {
    return nullptr;
  }
  // Everything this device does not offer is refused rather than drawn some other way.
  const bool depth_bias = (bits(desc.depth_bias.constant) & 0x7FFFFFFFu) != 0 || (bits(desc.depth_bias.slope) & 0x7FFFFFFFu) != 0 ||
                          desc.depth_bias_modes != 0;
  if (desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr || desc.stream_output_count != 0 ||
      desc.multisample || desc.alpha_to_coverage || desc.independent_blend || desc.color_target_count != 1 || desc.clip_distances != 0 ||
      desc.cull_distances != 0 || desc.conservative || desc.logic_op_enable || desc.forced_samples != 0 || desc.fill_mode != g::FillMode::Solid ||
      desc.separate_back_fill || depth_bias || !desc.depth_clip || desc.separate_back_stencil || desc.fragment_stores || desc.vertex_stores ||
      desc.geometry_stores || desc.tessellation_stores || desc.points.enable || desc.line_mode != g::LineMode::Aliased ||
      desc.attribute_count > g::kMaxVertexAttributes || desc.texture_count > kGdTextureUnits || desc.varying_count > kGdVaryings) [[unlikely]] {
    return nullptr;
  }
  const gpu::ShaderMetadata& vm = vs->metadata();
  const gpu::ShaderMetadata& fm = fs->metadata();
  const bool rdna3 = vm.target[amd_isa::kTargetAbi] == amd_isa::kAbiRdna3Ngg;
  if (rdna3 != (fm.target[amd_isa::kTargetAbi] == amd_isa::kAbiRdna3Ngg)) [[unlikely]] return nullptr;
  AmdNavi3xGdPipeline p;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    GdAttribute& out = p.attributes[p.attribute_count];
    if (a.location >= kGdVertexAttributes || a.slot >= g::kMaxVertexBuffers || a.per_instance || !vertex_format(a.format, &out.format)) [[unlikely]] {
      return nullptr;
    }
    out.location = a.location;
    out.slot = a.slot;
    out.offset = a.offset;
    out.stride = a.slot == 0 ? desc.vertex_stride : desc.slot_strides[a.slot];
    out.bytes = g::vertex_format_bytes(a.format);
    if (!(out.stride < (1u << d::SqBufRsrcWord1::kStride.bits))) [[unlikely]] return nullptr;
    ++p.attribute_count;
  }
  for (uint32_t bit = 0; bit < 32; ++bit) {
    if (((vm.attributes_used >> bit) & 1u) == 0) continue;
    bool found = false;
    for (uint32_t i = 0; i < p.attribute_count; ++i) found |= p.attributes[i].location == bit;
    if (!found) [[unlikely]] return nullptr;
  }
  if ((fm.samplers_used >> desc.texture_count) != 0) [[unlikely]] return nullptr;
  p.texture_count = desc.texture_count;
  const uint32_t rows = vm.constant_rows > fm.constant_rows ? vm.constant_rows : fm.constant_rows;
  if (rows > kGdPushConstantBytes / 16) [[unlikely]] return nullptr;
  p.constant_bytes_ = rows * 16;
  // The topology is a draw's (set_primitive_topology), not the pipeline's: with 256-lane subgroups and no LDS the sizing of 11.4 gives
  // the same subgroup for one, two and three vertices a primitive, so the registers are sized for triangles and serve every draw.
  p.vertices_per_prim = 3;

  RegList list(ArrayView<RegWrite>(p.writes, kGdMaxPipelineWrites));
  // The vertex stage.
  gd::VertexStage v;
  v.abi = rdna3 ? gd::VsAbi::kRdna3 : gd::VsAbi::kTgsi;
  v.code_address = vs->gpu();
  v.vgprs = vm.target[amd_isa::kTargetVgprs] != 0 ? vm.target[amd_isa::kTargetVgprs] : 1;
  v.sgprs = vm.target[amd_isa::kTargetSgprs] != 0 ? vm.target[amd_isa::kTargetSgprs] : 1;
  v.user_sgprs = vm.target[amd_isa::kTargetUserSgprs];
  v.vgpr_comp_cnt = rdna3 ? 0 : vm.target[amd_isa::kTargetVgprCompCnt];
  v.param_exports = vm.target[amd_isa::kTargetParamExports];
  v.vertices_per_prim = p.vertices_per_prim;
  v.late = gd::late_alloc(chip_.good_cus_per_array, false, gd::kPcLines);
  if (!rdna3 && (vm.target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagGsAllocReq) == 0) [[unlikely]] return nullptr;
  if (!gd::vertex_stage_registers(v, list)) [[unlikely]] return nullptr;
  p.param_exports = v.param_exports;
  p.rdna3 = rdna3;

  // The pixel stage: each interpolated input reads the vertex output of its semantic.
  const uint32_t ps_inputs = fm.target[amd_isa::kTargetPsInputs];
  if (ps_inputs > gd::kMaxPixelInputs) [[unlikely]] return nullptr;
  gd::PixelInput inputs[gd::kMaxPixelInputs];
  for (gd::PixelInput& in : inputs) in.param = gd::kUnlinked;
  for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fm.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= ps_inputs) [[unlikely]] return nullptr;
    for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vm.outputs[o];
      if (out.location != gpu::ShaderLink::kNoLocation && out.semantic == in.semantic && out.semantic_index == in.semantic_index) {
        inputs[in.location].param = out.location;
      }
    }
    inputs[in.location].flat = in.flat;
  }
  const bool exported = (fm.color_outputs & 1u) != 0;
  gd::PixelStage ps;
  ps.code_address = fs->gpu();
  ps.vgprs = fm.target[amd_isa::kTargetVgprs] != 0 ? fm.target[amd_isa::kTargetVgprs] : 1;
  ps.sgprs = fm.target[amd_isa::kTargetSgprs] != 0 ? fm.target[amd_isa::kTargetSgprs] : 1;
  ps.user_sgprs = fm.target[amd_isa::kTargetUserSgprs];
  ps.input_ena = fm.target[amd_isa::kTargetPsInputEna];
  ps.inputs = ArrayView<const gd::PixelInput>(inputs, ps_inputs);
  // The RDNA 3 compiler packs every colour to FP16_ABGR and exports no depth; the unit's compiler says what it exports.
  ps.col_format = rdna3 ? (exported ? r::SpiShaderColFormat::kCol0ExportFormat.place(en::SpiShaderExFormat::kSpiShaderFp16Abgr) : 0u)
                        : fm.target[amd_isa::kTargetColorFormat];
  ps.z_format = rdna3 ? 0u : fm.target[amd_isa::kTargetZFormat];
  ps.color_mask = exported ? 0xFu : 0u;
  ps.kills = (fm.target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagKills) != 0;
  ps.writes_depth = (fm.target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagWritesDepth) != 0;
  if (!gd::pixel_stage_registers(ps, list)) [[unlikely]] return nullptr;

  // The rasteriser.
  gd::Raster raster;
  raster.cull = desc.cull_mode == g::CullMode::Back ? gd::Cull::kBack : desc.cull_mode == g::CullMode::Front ? gd::Cull::kFront : gd::Cull::kNone;
  raster.front_clockwise = desc.front_face == g::FrontFace::Clockwise;
  raster.provoking_last = desc.provoking_last;
  raster.depth_clip = true;
  if (!gd::raster_registers(raster, list)) [[unlikely]] return nullptr;

  // Depth and stencil: one stencil state for both faces.
  gd::DepthStencil ds;
  ds.depth_test = desc.depth_test || desc.depth_write;
  ds.depth_write = desc.depth_write;
  ds.depth_func = desc.depth_test ? static_cast<uint32_t>(desc.depth_compare) & 7u : en::CompareFrag::kFragAlways;
  ds.stencil = desc.stencil.enable;
  if (ds.stencil && !stencil_face(desc.stencil, &ds.front)) [[unlikely]] return nullptr;
  p.stencil_used = ds.stencil;
  if (!gd::depth_stencil_registers(ds, list)) [[unlikely]] return nullptr;

  // Colour and blend of target 0.
  gd::Blend blend;
  if (desc.blend.custom) {
    if (desc.blend.uses_dual_source()) [[unlikely]] return nullptr;
    blend.enable = desc.blend.enable;
    if (!blend_factor(desc.blend.src_color, &blend.color_src) || !blend_factor(desc.blend.dst_color, &blend.color_dst) ||
        !blend_factor(desc.blend.src_alpha, &blend.alpha_src) || !blend_factor(desc.blend.dst_alpha, &blend.alpha_dst)) [[unlikely]] {
      return nullptr;
    }
    blend.color_func = blend_function(desc.blend.color_op);
    blend.alpha_func = blend_function(desc.blend.alpha_op);
    blend.write_mask = desc.blend.write_mask & 0xFu;
    for (uint32_t c = 0; c < 4; ++c) blend.constant[c] = bits(desc.blend.constant[c]);
  } else {
    blend.enable = desc.alpha_blend;
    blend.color_src = blend.alpha_src = desc.alpha_blend ? en::BlendOp::kBlendSrcAlpha : en::BlendOp::kBlendOne;
    blend.color_dst = blend.alpha_dst = desc.alpha_blend ? en::BlendOp::kBlendOneMinusSrcAlpha : en::BlendOp::kBlendZero;
  }
  blend.target_written = exported;
  if (!gd::blend_registers(blend, list)) [[unlikely]] return nullptr;
  // 16.3: the export-conflict rule on DB_SHADER_CONTROL (one coverage sample; blending on a written target).
  const uint32_t z_order = ps.kills || ps.writes_depth ? en::ZOrder::kLateZ : en::ZOrder::kEarlyZThenLateZ;
  const uint32_t dsc = r::DbShaderControl::kZExportEnable.place(ps.writes_depth) | r::DbShaderControl::kKillEnable.place(ps.kills) |
                       r::DbShaderControl::kZOrder.place(z_order);
  list.add<r::DbShaderControl>(state::apply_export_conflict_rule(*chip_.info, dsc, 1, blend.enable && exported && blend.write_mask != 0, false));
  if (!list.ok()) [[unlikely]] return nullptr;
  p.count = list.count();
  return pipelines_.emplace(p);
}

void AmdNavi3xGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  auto* p = static_cast<AmdNavi3xGdPipeline*>(pipeline);
  if (p == nullptr || !pipelines_.contains(p)) [[unlikely]] return;
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* AmdNavi3xGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_);
}

void AmdNavi3xGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  auto* c = static_cast<AmdNavi3xGdCommands*>(commands);
  if (c == nullptr || !recorders_.contains(c)) [[unlikely]] return;
  (void)recorders_.erase(c);
}

uint64_t AmdNavi3xGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  auto* b = static_cast<const AmdNavi3xGdBuffer*>(buffer);
  return b != nullptr && buffers_.contains(b) ? b->gpu() : 0;
}

uint64_t AmdNavi3xGraphicsDevice::gpu_address(const g::IImage* image) const {
  auto* i = static_cast<const AmdNavi3xGdImage*>(image);
  return i != nullptr && images_.contains(i) ? i->gpu() : 0;
}

uint64_t AmdNavi3xGraphicsDevice::gpu_address(const g::IShaderModule* module) const {
  auto* m = static_cast<const AmdNavi3xGdShaderModule*>(module);
  return m != nullptr && modules_.contains(m) ? m->gpu() : 0;
}

uint32_t AmdNavi3xGraphicsDevice::image_pitch(const g::IImage* image) const {
  auto* i = static_cast<const AmdNavi3xGdImage*>(image);
  return i != nullptr && images_.contains(i) ? i->pitch() : 0;
}

ArrayView<const RegWrite> AmdNavi3xGraphicsDevice::pipeline_registers(const g::IPipeline* pipeline) const {
  auto* p = static_cast<const AmdNavi3xGdPipeline*>(pipeline);
  return p != nullptr && pipelines_.contains(p) ? p->view() : ArrayView<const RegWrite>();
}

// ============================================================================================================================ submit

struct AmdNavi3xGraphicsDevice::Builder {
  explicit Builder(amd_core::AmdCorePm4Writer& writer) : w(writer) {}
  amd_core::AmdCorePm4Writer& w;
  GdMemory data;            // tables, constants and clear vertices of this submit
  uint64_t used = 0;
};

struct AmdNavi3xGraphicsDevice::Bindings {
  bool in_pass = false;
  const AmdNavi3xGdImage* color = nullptr;
  const AmdNavi3xGdImage* depth = nullptr;
  const AmdNavi3xGdPipeline* pipeline = nullptr;
  const AmdNavi3xGdPipeline* emitted = nullptr;   // the pipeline whose registers the IB holds now
  struct Vertex {
    const AmdNavi3xGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[g::kMaxVertexBuffers];
  const AmdNavi3xGdBuffer* index = nullptr;
  g::IndexType index_type = g::IndexType::Uint16;
  uint64_t index_offset = 0;
  struct Texture {
    const AmdNavi3xGdImage* image = nullptr;
    g::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  uint32_t emitted_prim = ~0u;
  uint32_t emitted_index_type = ~0u;
  g::Viewport viewport;
  g::Rect2D scissor;
  bool region_dirty = true;
  uint32_t constants_offset = 0, constants_size = 0;
  int32_t stencil_reference = -1;   // a clear's stencil value, written over the pipeline's reference masks (-1: none)
};

bool AmdNavi3xGraphicsDevice::data(Builder& b, uint64_t bytes, ByteView* cpu, uint64_t* gpu) {
  const uint64_t at = align_up64(b.used, kGdDataAlignment);
  if (at > b.data.cpu.size() || bytes > b.data.cpu.size() - at) [[unlikely]] return fail(GdFailure::OutOfMemory);
  *cpu = b.data.cpu.subview(at, bytes);
  *gpu = b.data.gpu + at;
  b.used = at + bytes;
  return true;
}

bool AmdNavi3xGraphicsDevice::emit_list(Builder& b, ArrayView<const RegWrite> writes) {
  if (!state::emit_register_writes(b.w, writes)) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

// The data a submit needs, an upper bound: per draw (and per clear) a table and the constants, per clear its vertices.
uint64_t AmdNavi3xGraphicsDevice::count_data(const AmdNavi3xGdCommands& commands) const {
  uint64_t total = 0, pushed = 0;
  const AmdNavi3xGdPipeline* bound = nullptr;
  for (const g::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case g::RecordedCommandType::BindPipeline: bound = static_cast<const AmdNavi3xGdPipeline*>(c.pipeline); break;
      case g::RecordedCommandType::PushConstants: pushed = c.constants_size; break;
      case g::RecordedCommandType::BeginRenderPass: total += 3 * kGdDataAlignment + kGdTableBytes; break;
      case g::RecordedCommandType::Draw:
      case g::RecordedCommandType::DrawIndexed: {
        const uint64_t reads = bound != nullptr && pipelines_.contains(bound) ? bound->constant_bytes() : 0;
        const uint64_t constants = reads > pushed ? reads : pushed;
        total += kGdTableBytes + align_up64(constants > 0 ? constants : 16, kGdDataAlignment) + kGdDataAlignment;
        break;
      }
      default: break;
    }
  }
  return total == 0 ? kGdDataAlignment : total;
}

bool AmdNavi3xGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  auto* recorder = static_cast<AmdNavi3xGdCommands*>(commands);
  if (!ready_ || recorder == nullptr || !recorders_.contains(recorder) || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  // An upper bound of the IB: the start (cache flush, fixed state, occlusion set-up), then per command at most a pipeline's registers
  // (each its own packet), the region, the user data and a draw's packets, or a pass's targets and barrier.
  const uint64_t ib_words = 64 + 3ull * fixed_count_ + recorder->command_count() * (3ull * kGdMaxPipelineWrites + 3 * 48 + 96);
  if (ib_words > (1u << 20) - 1) [[unlikely]] return fail(GdFailure::Unsupported);
  const uint64_t data_bytes = count_data(*recorder);
  GdMemory ib_memory, data_memory;
  if (!queue_.allocate(ib_words * 4, kGdDataAlignment, &ib_memory)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!queue_.allocate(data_bytes, kGdDataAlignment, &data_memory)) [[unlikely]] {
    queue_.release(ib_memory);
    return fail(GdFailure::OutOfMemory);
  }
  amd_core::AmdCorePm4Writer w(words_of(ib_memory.cpu), amd_core::CpGeneration::kGfx11);
  Builder b(w);
  b.data = data_memory;
  GdJobInfo job;
  bool ok = build(*recorder, b);
  if (ok && !w.ok()) [[unlikely]] ok = fail(GdFailure::StateRefused);
  if (ok) {
    job.ib_dwords = w.written();
    job.ib_address = ib_memory.gpu;
    job.data_address = data_memory.gpu;
    job.data_bytes = b.used;
    ib_.clear();
    for (const uint32_t word : words_of(ib_memory.cpu).first(w.written())) {
      if (!ib_.push_back(word)) [[unlikely]] break;   // only the copy for the tests is cut short
    }
    if (!queue_.run(ib_memory.gpu, w.written())) [[unlikely]] ok = fail(GdFailure::JobFailed);
    else ++jobs_;
  }
  for (const g::RecordedCommand c : recorder->commands()) {
    job.passes += c.type == g::RecordedCommandType::BeginRenderPass;
    job.draws += c.type == g::RecordedCommandType::Draw || c.type == g::RecordedCommandType::DrawIndexed;
    job.clears += c.type == g::RecordedCommandType::BeginRenderPass && clear_mask(c.pass) != 0;
  }
  if (ok) last_job_ = job;
  queue_.release(data_memory);
  queue_.release(ib_memory);
  return ok;
}

bool AmdNavi3xGraphicsDevice::build(const AmdNavi3xGdCommands& commands, Builder& b) {
  // The caches written back and invalidated (the CPU wrote vertices, constants, textures and code), the preamble, the attribute ring,
  // the occlusion counters and the fixed state.
  if (!state::emit_acquire_mem(b.w, state::AcquireEngine::kMe, state::acquire_gcr::kAll)) [[unlikely]] return fail(GdFailure::StateRefused);
  if (!emit_list(b, ArrayView<const RegWrite>(fixed_storage_, fixed_count_))) [[unlikely]] return false;
  if (!state::emit_occlusion_counter_setup(b.w, chip_.render_backends)) [[unlikely]] return fail(GdFailure::StateRefused);
  Bindings s;
  for (const g::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case g::RecordedCommandType::BeginRenderPass:
        if (!begin_pass(b, s, c.pass)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::EndRenderPass:
        if (!end_pass(b, s)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::BindPipeline: {
        auto* p = static_cast<const AmdNavi3xGdPipeline*>(c.pipeline);
        if (p == nullptr || !pipelines_.contains(p)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        auto* buffer = static_cast<const AmdNavi3xGdBuffer*>(c.buffer);
        if (c.unit >= g::kMaxVertexBuffers || buffer == nullptr || !buffers_.contains(buffer)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = {buffer, c.offset};
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        auto* buffer = static_cast<const AmdNavi3xGdBuffer*>(c.buffer);
        if (buffer == nullptr || !buffers_.contains(buffer)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.index = buffer;
        s.index_type = c.index_type;
        s.index_offset = c.offset;
        break;
      }
      case g::RecordedCommandType::PushConstants:
        s.constants_offset = c.constants_offset;
        s.constants_size = c.constants_size;
        break;
      case g::RecordedCommandType::BindTexture: {
        auto* image = static_cast<const AmdNavi3xGdImage*>(c.image);
        if (c.unit >= kGdTextureUnits || c.has_view) [[unlikely]] return fail(GdFailure::Unsupported);
        if (image == nullptr || !images_.contains(image) || (image->desc().usage & g::kImageSampled) == 0) [[unlikely]] {
          return fail(GdFailure::TextureRefused);
        }
        s.textures[c.unit] = {image, c.sampler};
        break;
      }
      case g::RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.region_dirty = true;
        break;
      case g::RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.region_dirty = true;
        break;
      case g::RecordedCommandType::SetViewportAt:
      case g::RecordedCommandType::SetScissorAt:
        if (c.unit != 0 || c.count > 1) [[unlikely]] return fail(GdFailure::Unsupported);   // one viewport
        if (c.type == g::RecordedCommandType::SetViewportAt) s.viewport = c.viewport;
        else s.scissor = c.scissor;
        s.region_dirty = true;
        break;
      case g::RecordedCommandType::SetTopology: s.topology = c.topology; break;
      case g::RecordedCommandType::Draw:
      case g::RecordedCommandType::DrawIndexed: {
        ConstByteView constants;
        if (s.constants_size != 0 && !commands.constants().try_subview(s.constants_offset, s.constants_size, &constants)) [[unlikely]] {
          return fail(GdFailure::NotRecorded);
        }
        const bool indexed = c.type == g::RecordedCommandType::DrawIndexed;
        if (!draw(b, s, indexed, c.count, c.first, indexed ? c.vertex_offset : 0, constants)) [[unlikely]] return false;
        break;
      }
      default: [[unlikely]] return fail(GdFailure::Unsupported);
    }
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  return true;
}

bool AmdNavi3xGraphicsDevice::begin_pass(Builder& b, Bindings& s, const g::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  auto* color = static_cast<const AmdNavi3xGdImage*>(pass.color);
  auto* depth = static_cast<const AmdNavi3xGdImage*>(pass.depth);
  if (color == nullptr || !images_.contains(color) || !colour_format(color->desc().format) ||
      (color->desc().usage & g::kImageColorAttachment) == 0 || pass.color_target_count > 1) [[unlikely]] {
    return fail(GdFailure::BadPass);
  }
  for (const g::IImage* extra : pass.extra_colors) {
    if (extra != nullptr) [[unlikely]] return fail(GdFailure::BadPass);
  }
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n) {
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  }
  const g::Extent2D extent = color->extent();
  if (depth != nullptr && (!images_.contains(depth) || !depth->depth() || depth->extent().width != extent.width ||
                           depth->extent().height != extent.height)) [[unlikely]] {
    return fail(GdFailure::BadPass);
  }
  s.in_pass = true;
  s.color = color;
  s.depth = depth;
  s.emitted = nullptr;
  Regs<48> regs;
  // 11.4: colour target 0, LINEAR with its pitch; the other targets off (FORMAT INVALID).
  state::ColorTarget ct;
  ct.slot = 0;
  ct.address = color->gpu();
  ct.format = en::ColorFormat::kColor8888;
  ct.number_type = en::SurfaceNumber::kNumberUnorm;
  ct.comp_swap = color->desc().format == g::Format::B8G8R8A8Unorm ? en::SurfaceSwap::kSwapAlt : en::SurfaceSwap::kSwapStd;
  ct.width = extent.width;
  ct.height = extent.height;
  ct.custom_pitch = true;
  ct.pitch = color->pitch();
  ct.mode = surface::SwizzleMode::kLinear;
  ct.resource_type = surface::ResourceType::k2D;
  if (!state::color_target_registers(*chip_.info, ct, regs.list)) [[unlikely]] return fail(GdFailure::StateRefused);
  for (uint32_t n = 1; n < 8; ++n) regs.list.add(r::CbColor0Info::kSpace, r::CbColor0Info::kIndex + 15 * n, 0);   // 0x3C bytes a target
  // 11.4 depth: D32Float in 64KB_Z_X without HTILE, with its STENCIL_8 plane or none; or no depth target (both formats INVALID).
  if (depth != nullptr) {
    state::DepthTarget dt;
    dt.z_address = depth->gpu();
    dt.has_stencil = depth->has_stencil();
    dt.stencil_address = depth->has_stencil() ? depth->stencil_gpu() : 0;
    dt.z_format = en::ZFormat::kZ32Float;
    dt.width = extent.width;
    dt.height = extent.height;
    dt.mode = surface::SwizzleMode::k64KB_Z_X;
    if (!state::depth_target_registers(dt, regs.list)) [[unlikely]] return fail(GdFailure::StateRefused);
  } else {
    regs.list.add<r::DbZInfo>(0);
    regs.list.add<r::DbStencilInfo>(0);
  }
  regs.list.add<r::PaScWindowScissorBr>(r::PaScWindowScissorBr::kBrX.place(extent.width) | r::PaScWindowScissorBr::kBrY.place(extent.height));
  if (!regs.list.ok() || !emit_list(b, regs.list.writes())) [[unlikely]] return fail(GdFailure::StateRefused);
  s.viewport = g::Viewport{0, 0, static_cast<float>(extent.width), static_cast<float>(extent.height), 0, 1};
  s.scissor = g::Rect2D{0, 0, extent.width, extent.height};
  s.region_dirty = true;
  if (clear_mask(pass) != 0 && !clear_pass(b, s, pass)) [[unlikely]] return false;
  return true;
}

bool AmdNavi3xGraphicsDevice::clear_pass(Builder& b, Bindings& s, const g::RenderPassBegin& pass) {
  const uint32_t mask = clear_mask(pass);
  if (mask == 0 || mask >= kClearKinds) [[unlikely]] return fail(GdFailure::BadPass);
  const auto* pipeline = static_cast<const AmdNavi3xGdPipeline*>(clear_pipelines_[mask]);
  // Two triangles in clip space at the clear depth (the viewport maps z 0..1 to itself).
  const uint32_t z = (mask & kClearDepth) != 0 ? bits(pass.clear_depth_value) : kZero;
  const uint32_t corners[6][2] = {{kMinusOne, kMinusOne}, {kOne, kMinusOne}, {kMinusOne, kOne}, {kOne, kMinusOne}, {kOne, kOne}, {kMinusOne, kOne}};
  ByteView vertices;
  uint64_t vertices_gpu = 0;
  if (!data(b, 6 * 16, &vertices, &vertices_gpu)) [[unlikely]] return false;
  ArrayView<uint32_t> v = words_of(vertices);
  for (uint32_t i = 0; i < 6; ++i) {
    v[4 * i + 0] = corners[i][0];
    v[4 * i + 1] = corners[i][1];
    v[4 * i + 2] = z;
    v[4 * i + 3] = kOne;
  }
  alignas(4) uint8_t colour_bytes[16] = {};
  ArrayView<uint32_t> colour = words_of(ByteView(colour_bytes, sizeof(colour_bytes)));
  colour[0] = bits(pass.clear_color_value.x);
  colour[1] = bits(pass.clear_color_value.y);
  colour[2] = bits(pass.clear_color_value.z);
  colour[3] = bits(pass.clear_color_value.w);
  const AmdNavi3xGdPipeline* saved_pipeline = s.pipeline;
  const Bindings::Vertex saved_vertex = s.vertex[0];
  const g::PrimitiveTopology saved_topology = s.topology;
  s.pipeline = pipeline;
  s.topology = g::PrimitiveTopology::TriangleList;
  AmdNavi3xGdBuffer stand_in(96, g::kBufferVertex, GdMemory{vertices, vertices_gpu});
  s.vertex[0] = {&stand_in, 0};
  s.stencil_reference = (mask & kClearStencil) != 0 ? int32_t{pass.clear_stencil_value} : -1;
  const bool ok = draw(b, s, false, 6, 0, 0, ConstByteView(colour_bytes, sizeof(colour_bytes)));
  if (s.stencil_reference >= 0) s.emitted = nullptr;   // the reference masks are the clear's now
  s.stencil_reference = -1;
  s.pipeline = saved_pipeline;
  s.vertex[0] = saved_vertex;
  s.topology = saved_topology;
  return ok;
}

bool AmdNavi3xGraphicsDevice::end_pass(Builder& b, Bindings& s) {
  if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  // Navi1x.md 11.10 on GFX11 (11.6): colour and depth caches flushed at the end of the pipe with CACHE_FLUSH_AND_INV_TS, GL2 written back
  // (the CPU reads the pixels), GL1 and the vector caches invalidated (a later pass may sample what this one drew), in forward
  // sequence; the counter it writes to the scratch block is waited for.
  ++barrier_value_;
  const uint64_t slot = scratch_.gpu + kGdBorderTableBytes;
  state::ReleaseMem rm;
  rm.event = state::ReleaseEvent::kCacheFlushAndInvTs;
  rm.gcr = state::release_gcr::kGl2Wb | state::release_gcr::kGlvInv | state::release_gcr::kGl1Inv | state::release_gcr::kGlmWb |
           state::release_gcr::kGlmInv | state::release_gcr::seq(1);
  rm.data = state::ReleaseData::kLow32;
  rm.address = slot;
  rm.value = barrier_value_;
  if (!state::emit_release_mem(b.w, rm)) [[unlikely]] return fail(GdFailure::StateRefused);
  b.w.wait_memory(slot, barrier_value_, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, 0x0A);
  s.in_pass = false;
  s.color = s.depth = nullptr;
  return true;
}

bool AmdNavi3xGraphicsDevice::emit_region(Builder& b, Bindings& s) {
  gd::Viewport v;
  v.x = bits(s.viewport.x);
  v.y = bits(s.viewport.y);
  v.width = bits(s.viewport.width);
  v.height = bits(s.viewport.height);
  v.min_depth = bits(s.viewport.min_depth);
  v.max_depth = bits(s.viewport.max_depth);
  v.scissor_x = s.scissor.x;
  v.scissor_y = s.scissor.y;
  v.scissor_width = s.scissor.width;
  v.scissor_height = s.scissor.height;
  Regs<24> regs;
  if (!gd::viewport_registers(v, regs.list) || !emit_list(b, regs.list.writes())) [[unlikely]] return fail(GdFailure::StateRefused);
  s.region_dirty = false;
  return true;
}

bool AmdNavi3xGraphicsDevice::vertex_descriptors(Bindings& s, const AmdNavi3xGdPipeline& pipeline, ByteView table, int64_t base_vertex) {
  ArrayView<uint32_t> words = words_of(table);
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
    const GdAttribute& a = pipeline.attributes[i];
    const Bindings::Vertex& bound = s.vertex[a.slot];
    if (bound.buffer == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    // The draw's first vertex (or the indexed draw's vertex offset) moves the descriptor's base: the shader fetches with the index alone.
    const int64_t start = static_cast<int64_t>(bound.offset) + a.offset + base_vertex * static_cast<int64_t>(a.stride);
    const uint64_t size = bound.buffer->size();
    if (start < 0 || static_cast<uint64_t>(start) > size || a.bytes > size - static_cast<uint64_t>(start)) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t left = size - static_cast<uint64_t>(start);
    state::BufferView bv;
    bv.address = bound.buffer->gpu() + static_cast<uint64_t>(start);
    bv.stride = a.stride;
    bv.format = a.format.format;
    for (uint32_t k = 0; k < 4; ++k) bv.dst_sel[k] = a.format.sel[k];
    if (a.stride == 0) {
      bv.num_records = 1;
      bv.oob_select = en::SqBufRsrcWord3OobSelect::kOobSelectDisabled;   // every vertex reads the one element
    } else {
      // Whole elements: an element is in bounds when its attribute is (the last may end before a full stride).
      const uint64_t elements = (left - a.bytes) / a.stride + 1;
      bv.num_records = elements > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(elements);
      bv.oob_select = en::SqBufRsrcWord3OobSelect::kOobSelectStructured;
    }
    const Optional<state::BufferDescriptor> desc = state::buffer_descriptor(bv);
    if (!desc) [[unlikely]] return fail(GdFailure::StateRefused);
    ArrayView<uint32_t> slot = words.subview(uint64_t{a.location} * (abi::kVertexBufferBytes / 4), 4);
    for (uint32_t k = 0; k < 4; ++k) slot[k] = desc->words[k];
  }
  return true;
}

bool AmdNavi3xGraphicsDevice::texture_descriptors(Bindings& s, const AmdNavi3xGdPipeline& pipeline, ByteView table) {
  ArrayView<uint32_t> words = words_of(table);
  for (uint32_t unit = 0; unit < pipeline.texture_count; ++unit) {
    const Bindings::Texture& t = s.textures[unit];
    if (t.image == nullptr || !images_.contains(t.image) || t.image == s.color) [[unlikely]] return fail(GdFailure::TextureRefused);
    const g::SamplerDesc& sd = t.sampler;
    if (sd.compare != g::CompareOp::Never || sd.stencil || sd.custom_border || sd.unnormalized || sd.reduction != g::SamplerReduction::Weighted ||
        sd.max_anisotropy > 1) [[unlikely]] {
      return fail(GdFailure::Unsupported);
    }
    const g::ImageDesc& desc = t.image->desc();
    state::ImageView iv;
    iv.address = t.image->gpu();
    iv.format = en::Gfx11Format::kGfx11Format8888Unorm;
    iv.width = desc.extent.width;
    iv.height = desc.extent.height;
    iv.type = kImageType2d;
    iv.mode = surface::SwizzleMode::kLinear;
    iv.custom_pitch = true;
    iv.pitch = t.image->pitch();
    iv.bytes_per_element = 4;
    // B8G8R8A8: memory component 0 is blue, so red is read from Z and blue from X.
    if (desc.format == g::Format::B8G8R8A8Unorm) {
      iv.dst_sel[0] = kSelZ;
      iv.dst_sel[2] = kSelX;
    }
    const Optional<state::ImageDescriptor> image = state::image_descriptor(*chip_.info, iv);
    if (!image) [[unlikely]] return fail(GdFailure::StateRefused);
    // The sampler (four words of the companion's SQ_IMG_SAMP_WORD0..3).
    const uint32_t mag = g::magnification_filter(sd) == g::Filter::Linear ? kTexFilterBilinear : kTexFilterPoint;
    const uint32_t min = sd.filter == g::Filter::Linear ? kTexFilterBilinear : kTexFilterPoint;
    const uint32_t sampler[4] = {
        d::SqImgSampWord0::kClampX.place(wrap_code(sd.address_u)) | d::SqImgSampWord0::kClampY.place(wrap_code(sd.address_v)) |
            d::SqImgSampWord0::kClampZ.place(kTexClampLastTexel),
        d::SqImgSampWord1::kMinLod.place(lod_4_8(sd.min_lod)) | d::SqImgSampWord1::kMaxLod.place(lod_4_8(sd.max_lod)),
        d::SqImgSampWord2::kXyMagFilter.place(mag) | d::SqImgSampWord2::kXyMinFilter.place(min),   // MIP_FILTER none: one level
        d::SqImgSampWord3::kBorderColorType.place(border_code(sd.border)),
    };
    ArrayView<uint32_t> t_slot = words.subview((abi::kImageOffset + uint64_t{unit} * abi::kImageBytes) / 4, 8);
    for (uint32_t k = 0; k < 8; ++k) t_slot[k] = image->words[k];
    ArrayView<uint32_t> s_slot = words.subview((abi::kSamplerOffset + uint64_t{unit} * abi::kSamplerBytes) / 4, 4);
    for (uint32_t k = 0; k < 4; ++k) s_slot[k] = sampler[k];
  }
  return true;
}

bool AmdNavi3xGraphicsDevice::draw(Builder& b, Bindings& s, bool indexed, uint32_t count, uint32_t first, int32_t vertex_offset, ConstByteView constants) {
  if (!s.in_pass || s.pipeline == nullptr || !pipelines_.contains(s.pipeline)) [[unlikely]] return fail(GdFailure::BadDraw);
  const AmdNavi3xGdPipeline& p = *s.pipeline;
  if (p.stencil_used && (s.depth == nullptr || !s.depth->has_stencil())) [[unlikely]] return fail(GdFailure::BadDraw);
  if (count == 0) return true;
  uint32_t prim = 0, vpp = 0;
  if (!prim_type(s.topology, &prim, &vpp)) [[unlikely]] return fail(GdFailure::Unsupported);
  ByteView table, block;
  uint64_t table_gpu = 0, block_gpu = 0;
  const uint64_t constant_bytes = align_up64(p.constant_bytes() > constants.size() ? p.constant_bytes() : constants.size(), 16);
  if (!data(b, kGdTableBytes, &table, &table_gpu) || !data(b, constant_bytes > 0 ? constant_bytes : 16, &block, &block_gpu)) [[unlikely]] {
    return false;
  }
  (void)block.first(constants.size()).copy_from(constants);
  const int64_t base = indexed ? int64_t{vertex_offset} : int64_t{first};
  if (!vertex_descriptors(s, p, table, base) || !texture_descriptors(s, p, table)) [[unlikely]] return false;
  if (s.emitted != &p) {
    if (!emit_list(b, p.view())) [[unlikely]] return false;
    s.emitted = &p;
  }
  Regs<16> regs;
  if (s.stencil_reference >= 0) {
    gd::StencilFace face;
    face.reference = static_cast<uint8_t>(s.stencil_reference);
    const uint32_t refmask = gd::stencil_refmask(face).value_or(0);
    regs.list.add<r::DbStencilrefmask>(refmask);
    regs.list.add<r::DbStencilrefmaskBf>(refmask);
  }
  // The user SGPRs: the constants and the table for both stages; the attribute ring for the vertex stage (its address with the RDNA 3
  // ABI, its whole descriptor with the unit's).
  const uint32_t lo_c = static_cast<uint32_t>(block_gpu), hi_c = static_cast<uint32_t>(block_gpu >> 32);
  const uint32_t lo_t = static_cast<uint32_t>(table_gpu), hi_t = static_cast<uint32_t>(table_gpu >> 32);
  uint32_t vs_user[gd::kTgsiVsUserSgprs] = {lo_c, hi_c, lo_t, hi_t, static_cast<uint32_t>(ring_.gpu), static_cast<uint32_t>(ring_.gpu >> 32), 0, 0};
  uint32_t vs_count = gd::kRdna3VsUserSgprs;
  if (!p.rdna3) {
    const Optional<state::BufferDescriptor> ring = state::attribute_ring_descriptor_radeonsi(ring_.gpu, p.param_exports, 0);
    if (!ring) [[unlikely]] return fail(GdFailure::StateRefused);
    for (uint32_t k = 0; k < 4; ++k) vs_user[4 + k] = ring->words[k];
    vs_count = gd::kTgsiVsUserSgprs;
  }
  for (uint32_t i = 0; i < vs_count; ++i) regs.list.add(r::SpiShaderUserDataGs0::kSpace, r::SpiShaderUserDataGs0::kIndex + i, vs_user[i]);
  const uint32_t ps_user[gd::kPsUserSgprs] = {lo_c, hi_c, lo_t, hi_t};
  for (uint32_t i = 0; i < gd::kPsUserSgprs; ++i) regs.list.add(r::SpiShaderUserDataPs0::kSpace, r::SpiShaderUserDataPs0::kIndex + i, ps_user[i]);
  if (!regs.list.ok() || !emit_list(b, regs.list.writes())) [[unlikely]] return fail(GdFailure::StateRefused);
  if (s.region_dirty && !emit_region(b, s)) [[unlikely]] return false;
  // 11.9: the per-draw state and the draw.
  if (s.emitted_prim != prim) {
    if (!gd::emit_primitive_type(b.w, prim)) [[unlikely]] return fail(GdFailure::StateRefused);
    s.emitted_prim = prim;
  }
  if (!gd::emit_num_instances(b.w, 1)) [[unlikely]] return fail(GdFailure::StateRefused);   // no kFeatureInstancing: one instance
  if (!indexed) {
    if (!gd::emit_draw_index_auto(b.w, count)) [[unlikely]] return fail(GdFailure::StateRefused);
    return true;
  }
  const AmdNavi3xGdBuffer* index = s.index;
  if (index == nullptr || !buffers_.contains(index)) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t size = s.index_type == g::IndexType::Uint32 ? 4 : 2;
  const uint64_t start = s.index_offset + uint64_t{first} * size;
  if (s.index_offset % size != 0 || start > index->size() || uint64_t{count} * size > index->size() - start) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  const uint32_t type = s.index_type == g::IndexType::Uint32 ? en::VgtIndexTypeMode::kVgtIndex32 : en::VgtIndexTypeMode::kVgtIndex16;
  if (s.emitted_index_type != type) {
    if (!gd::emit_index_type(b.w, type)) [[unlikely]] return fail(GdFailure::StateRefused);
    s.emitted_index_type = type;
  }
  const uint64_t max_indices = (index->size() - start) / size;
  if (!gd::emit_draw_index_2(b.w, max_indices > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(max_indices), index->gpu() + start, count))
      [[unlikely]] {
    return fail(GdFailure::StateRefused);
  }
  return true;
}

// ============================================================================================================================ present

bool AmdNavi3xGraphicsDevice::present(g::IImage* image) {
  auto* i = static_cast<AmdNavi3xGdImage*>(image);
  if (screen_ == nullptr || i == nullptr || !images_.contains(i) || (i->desc().usage & g::kImagePresent) == 0 || !colour_format(i->desc().format))
      [[unlikely]] {
    return false;
  }
  const uint32_t w = i->extent().width < screen_->width() ? i->extent().width : screen_->width();
  const uint32_t h = i->extent().height < screen_->height() ? i->extent().height : screen_->height();
  if (w == 0 || h == 0) [[unlikely]] return false;
  const ArrayView<uint32_t> words = words_of(i->memory().cpu);
  if (i->desc().format == g::Format::B8G8R8A8Unorm) {
    screen_->blit(0, 0, w, h, words.data(), i->pitch());   // 0xAARRGGBB words already
  } else {
    List<uint32_t> row(allocator_);
    if (!row.resize(w)) [[unlikely]] return false;
    for (uint32_t y = 0; y < h; ++y) {
      const ArrayView<uint32_t> from = words.subview(uint64_t{y} * i->pitch(), w);
      ArrayView<uint32_t> to = row.view();
      for (uint32_t x = 0; x < w; ++x) to[x] = from_memory(i->desc().format, from[x]);
      screen_->blit(0, y, w, 1, to.data(), w);
    }
  }
  screen_->present();
  return true;
}

}  // namespace hardware::amd_navi3x

#endif  // AMD_NAVI3X_GRAPHICS_DEVICE
