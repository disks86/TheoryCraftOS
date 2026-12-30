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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGraphicsDevice.hpp"

#if defined(AMD_NAVI1X_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPreamble.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xQueries.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRasterState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xViewport.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace g = graphics;
namespace sf = emulation::softfloat;
namespace abi = amd_isa::tgsi_abi;

static_assert(kGdTableBytes == abi::kTableBytes, "the descriptor table of the shader ABI");
static_assert(kGdTextureUnits == abi::kMaxSamplers && kGdVertexAttributes == abi::kMaxAttributes, "the ABI's descriptor slots");
static_assert(kGdUserSgprs == abi::kLegacyUserSgprs && abi::kLegacyConstSgpr == 0 && abi::kLegacyTableSgpr == 2, "the legacy ABI's user SGPRs");

constexpr uint32_t kOne = 0x3F800000u, kMinusOne = 0xBF800000u, kZero = 0;
constexpr uint32_t kMaxPipelineRegisters = 128;
using PipelineList = RegisterList<kMaxPipelineRegisters>;
constexpr uint32_t kUnsetParam = 0x20;   // SPI_PS_INPUT_CNTL_n.OFFSET of an input no vertex output feeds (status file: default value 0)

// A float of the interface as the bit pattern every register takes (no arithmetic on it here).
uint32_t bits(float value) { return __builtin_bit_cast(uint32_t, value); }

// A non-negative float in 1/256 fixed point (sampler LODs, 11.8), clamped to [lo, hi]; NaN gives lo.
int32_t fixed_8(float value, int32_t lo, int32_t hi) {
  sf::Env env;
  const uint32_t v = bits(value);
  if (sf::is_nan(sf::Format::F32, v)) return lo;
  const uint64_t scaled = sf::mul(sf::Format::F32, v, 0x43800000u /* 256.0 */, env);
  const uint64_t limit = 0x4F000000u;   // 2^31: anything beyond clamps
  if (!sf::is_nan(sf::Format::F32, scaled) && (scaled & 0x7FFFFFFFu) >= limit) return (scaled >> 31) & 1 ? lo : hi;
  const int64_t n = sf::to_int(sf::Format::F32, scaled, 32, true, env);
  return n < lo ? lo : n > hi ? hi : static_cast<int32_t>(n);
}

uint32_t align_up32(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint64_t align_up64(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// --- formats ------------------------------------------------------------------------------------------------------------------------------

// The colour formats: the two 8-bit orders, each normalised or sRGB encoded (kFeatureSrgbFormats: the same bytes, CB_COLORn_INFO
// NUMBER_TYPE and the image descriptor's format say NUMBER_SRGB, so the CB encodes - and blends in linear values - and the texture unit
// decodes).
bool colour_format(g::Format f) {
  return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm || f == g::Format::B8G8R8A8Srgb || f == g::Format::R8G8B8A8Srgb;
}
// Memory component 0 is blue (B8G8R8A8 and its sRGB form).
bool blue_first(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::B8G8R8A8Srgb; }

// The dword of a pixel in memory for 0xAARRGGBB, and back: B8G8R8A8 is that word as it is (little-endian B, G, R, A); R8G8B8A8 has red
// and blue exchanged. sRGB images keep their encoded bytes (the pixel paths of the interface carry them as stored).
uint32_t to_memory(g::Format f, uint32_t argb) {
  return blue_first(f) ? argb : (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16);
}
uint32_t from_memory(g::Format f, uint32_t word) { return to_memory(f, word); }

// The vertex formats of the buffer descriptor (11.8 FORMAT, the GFX10_FORMAT codes of Navi1x.Registers.md) and the selects that fill
// missing components with 0 and 1 (the integer 1 for an integer format: a select of one is read in the format's number type).
//   Float1..4 and every VertexType (kFeatureVertexFormats) with one, two or four components take the format of that many components;
//   three components of a 32-bit type take the 32_32_32 format; the 8- and 16-bit types have no three-component format, so they fetch
//   the four-component one with W selected as 1 (a dword past the attribute read and dropped: buffers carry a dword of slack).
//   The packed formats: the GFX10_FORMAT names list the components from the most significant bits down, so Rgb10A2 (R in bits 0-9)
//   is 2_10_10_10 and Rg11B10Float (R in bits 0-10, B in 22-31) is 10_11_11_FLOAT; Bgra8/Bgrx8 are 8_8_8_8 read with red and blue
//   exchanged (the second with W 1).
struct VertexFetch {
  uint32_t format;
  ComponentSwizzle swizzle;
  uint32_t alignment;   // the byte alignment of the attribute's offset, stride and base: its component size (a packed word: 4)
};
bool vertex_format(g::VertexFormat f, VertexFetch* out) {
  using namespace st::en::Gfx10Format;
  // Per VertexType (the interface's order): the one-, two-, three- and four-component codes (0: none, fetched as four).
  static constexpr uint32_t kCodes[][4] = {
      {kGfx10Format32Float, kGfx10Format3232Float, kGfx10Format323232Float, kGfx10Format32323232Float},   // Float
      {kGfx10Format8Unorm, kGfx10Format88Unorm, 0, kGfx10Format8888Unorm},                                 // Unorm8
      {kGfx10Format8Snorm, kGfx10Format88Snorm, 0, kGfx10Format8888Snorm},                                 // Snorm8
      {kGfx10Format8Uint, kGfx10Format88Uint, 0, kGfx10Format8888Uint},                                    // Uint8
      {kGfx10Format8Sint, kGfx10Format88Sint, 0, kGfx10Format8888Sint},                                    // Sint8
      {kGfx10Format16Unorm, kGfx10Format1616Unorm, 0, kGfx10Format16161616Unorm},                          // Unorm16
      {kGfx10Format16Snorm, kGfx10Format1616Snorm, 0, kGfx10Format16161616Snorm},                          // Snorm16
      {kGfx10Format16Uint, kGfx10Format1616Uint, 0, kGfx10Format16161616Uint},                             // Uint16
      {kGfx10Format16Sint, kGfx10Format1616Sint, 0, kGfx10Format16161616Sint},                             // Sint16
      {kGfx10Format16Float, kGfx10Format1616Float, 0, kGfx10Format16161616Float},                          // Half
      {kGfx10Format32Uint, kGfx10Format3232Uint, kGfx10Format323232Uint, kGfx10Format32323232Uint},        // Uint32
      {kGfx10Format32Sint, kGfx10Format3232Sint, kGfx10Format323232Sint, kGfx10Format32323232Sint},        // Sint32
  };
  static_assert(sizeof(kCodes) / sizeof(kCodes[0]) == static_cast<uint32_t>(g::VertexType::Sint32) + 1, "one row per VertexType");
  static constexpr ComponentSwizzle kBySize[4] = {{sel::kX, sel::kZero, sel::kZero, sel::kOne}, {sel::kX, sel::kY, sel::kZero, sel::kOne},
                                                  {sel::kX, sel::kY, sel::kZ, sel::kOne}, {sel::kX, sel::kY, sel::kZ, sel::kW}};
  switch (f) {
    case g::VertexFormat::Bgra8Unorm: *out = {kGfx10Format8888Unorm, {sel::kZ, sel::kY, sel::kX, sel::kW}, 4}; return true;
    case g::VertexFormat::Bgrx8Unorm: *out = {kGfx10Format8888Unorm, {sel::kZ, sel::kY, sel::kX, sel::kOne}, 4}; return true;
    case g::VertexFormat::Rgb10A2Unorm: *out = {kGfx10Format2101010Unorm, kBySize[3], 4}; return true;
    case g::VertexFormat::Rgb10A2Uint: *out = {kGfx10Format2101010Uint, kBySize[3], 4}; return true;
    case g::VertexFormat::Rg11B10Float: *out = {kGfx10Format101111Float, kBySize[2], 4}; return true;
    default: break;
  }
  if (static_cast<uint32_t>(f) >= static_cast<uint32_t>(g::VertexFormat::Bgra8Unorm)) [[unlikely]] return false;
  const uint32_t type = static_cast<uint32_t>(g::vertex_format_type(f));
  const uint32_t components = g::vertex_format_components(f);
  const uint32_t code = kCodes[type][components - 1];
  *out = {code != 0 ? code : kCodes[type][3], kBySize[components - 1], g::vertex_type_bytes(g::vertex_format_type(f))};
  return true;
}

uint32_t compare_code(g::CompareOp op) {
  // The interface's order is CompareFrag's (11.14): never, less, equal, less-equal, greater, not-equal, greater-equal, always.
  return static_cast<uint32_t>(op) & 7u;
}

// The interface's StencilOp (Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap) as the
// DB_STENCIL_CONTROL codes of 11.14: 0 keep, 1 zero, 3 replace with the test value, 5 increment clamp, 6 decrement clamp, 7 invert,
// 8 increment wrap, 9 decrement wrap.
bool stencil_op_code(g::StencilOp op, uint32_t* out) {
  using namespace st::en::StencilOp;
  static constexpr uint32_t kCodes[] = {kStencilKeep, kStencilZero, kStencilReplaceTest, kStencilAddClamp, kStencilSubClamp, kStencilInvert,
                                        kStencilAddWrap, kStencilSubWrap};
  const uint32_t i = static_cast<uint32_t>(op);
  if (i >= sizeof(kCodes) / sizeof(kCodes[0])) [[unlikely]] return false;
  *out = kCodes[i];
  return true;
}

bool stencil_face(const g::StencilState& state, StencilFace* out) {
  StencilFace f;
  f.func = static_cast<uint32_t>(state.compare);
  if (f.func > 7 || !stencil_op_code(state.fail_op, &f.fail) || !stencil_op_code(state.depth_fail_op, &f.depth_fail) ||
      !stencil_op_code(state.pass_op, &f.depth_pass)) [[unlikely]] {
    return false;
  }
  f.reference = state.reference;
  f.test_mask = state.compare_mask;
  f.write_mask = state.write_mask;
  *out = f;
  return true;
}

// The interface's fill mode as the POLYMODE_*_PTYPE code of 11.14 (0 points, 1 lines, 2 triangles).
bool polygon_mode(g::FillMode mode, PolygonMode* out) {
  static constexpr PolygonMode kModes[] = {PolygonMode::kFill, PolygonMode::kLine, PolygonMode::kPoint};
  static_assert(sizeof(kModes) / sizeof(kModes[0]) == g::kFillModeCount, "one code per FillMode");
  const uint32_t i = static_cast<uint32_t>(mode);
  if (i >= g::kFillModeCount) [[unlikely]] return false;
  *out = kModes[i];
  return true;
}

// The depth_bias_modes bit of a fill mode (glPolygonOffset: GL_POLYGON_OFFSET_FILL, _LINE, _POINT). Called with a mode polygon_mode took.
uint32_t fill_mode_bit(g::FillMode mode) { return 1u << (static_cast<uint32_t>(mode) % g::kFillModeCount); }

// The 4-bit truth table of a logic operation (bit (s << 1) | d is op(s, d) on one bit), from the interface's own definition; ROP3 is it in
// both nibbles (11.14).
constexpr uint32_t logic_truth_table(g::LogicOp op) {
  uint32_t table = 0;
  for (uint32_t s = 0; s < 2; ++s) {
    for (uint32_t d = 0; d < 2; ++d) table |= (g::apply_logic_op(op, 0u - s, 0u - d) & 1u) << ((s << 1) | d);
  }
  return table;
}
static_assert(logic_truth_table(g::LogicOp::Copy) == 0xC && logic_truth_table(g::LogicOp::Noop) == 0xA && logic_truth_table(g::LogicOp::Xor) == 0x6,
              "ROP3's source and destination bits (0xCC copy)");

// A register's value in a list (the last write of it); *found false when the list does not write it.
uint32_t registers_value(ArrayView<const RegisterValue> list, uint32_t offset, bool* found) {
  uint32_t value = 0;
  *found = false;
  for (const RegisterValue& v : list) {
    if (v.offset == offset) {
      value = v.value;
      *found = true;
    }
  }
  return value;
}

// A float of the interface that is +0 or -0 (no bias).
bool is_zero(float value) { return (bits(value) & 0x7FFFFFFFu) == 0; }

// The polygon offset of 11.14 from the two depth biases of the interface, which a pipeline does not combine:
//   DepthBias (kFeature2RasterizerState, Direct3D's): triangles of both faces, the constant in the unit of the format `unorm_bits` names
//     (0 the device's D32Float: DB_IS_FLOAT_FMT, -23 bits; 16 and 24 the normalised units of 11.14), the slope and the clamp as given;
//   depth_bias_* (DeviceLimits::depth_bias, glPolygonOffset's): in the unit of the device's only depth format (D32Float), no clamp; the
//     faces of a triangle by the mode each is drawn in (bit 0 filled, 1 as lines, 2 as points: GL_POLYGON_OFFSET_FILL, _LINE, _POINT -
//     POLY_OFFSET_FRONT/BACK_ENABLE), and line and point primitives by bits 1 and 2 (POLY_OFFSET_PARA_ENABLE, one enable for both:
//     `lines` and `points` say which topology takes it; triangles get it when either is named, which they do not use).
bool depth_bias(const g::GraphicsPipelineDesc& desc, g::FillMode front_fill, g::FillMode back_fill, RasterSetup* raster, bool* lines_out,
                bool* points_out) {
  const g::DepthBias& b = desc.depth_bias;
  const bool d3d = !is_zero(b.constant) || !is_zero(b.slope);
  const uint32_t modes = desc.depth_bias_modes;
  *lines_out = *points_out = false;
  if (d3d && modes != 0) [[unlikely]] return false;
  if (d3d) {
    switch (b.unorm_bits) {
      case 0: raster->depth_format = DepthFormat::kFloat32; break;
      case 16: raster->depth_format = DepthFormat::kUnorm16; break;
      case 24: raster->depth_format = DepthFormat::kUnorm24; break;
      default: [[unlikely]] return false;
    }
    raster->offset_front = raster->offset_back = true;
    raster->offset_units = bits(b.constant);
    raster->offset_slope = bits(b.slope);
    raster->offset_clamp = bits(b.clamp);
    return true;
  }
  if (modes == 0) return true;
  const bool lines = (modes & 2u) != 0, points = (modes & 4u) != 0;
  raster->depth_format = DepthFormat::kFloat32;
  raster->offset_front = (modes & fill_mode_bit(front_fill)) != 0;
  raster->offset_back = (modes & fill_mode_bit(back_fill)) != 0;
  raster->offset_points_lines = lines || points;
  *lines_out = lines;
  *points_out = points;
  raster->offset_units = bits(desc.depth_bias_units);
  raster->offset_slope = bits(desc.depth_bias_slope);
  raster->offset_clamp = 0;
  return true;
}

// DB_STENCILREFMASK (and _BF, the same layout) with a reference value, every bit tested and written: the clear's.
uint32_t clear_refmask(uint8_t reference) {
  return st::kDbStencilrefmask_Stenciltestval.place(reference) | st::kDbStencilrefmask_Stencilmask.place(0xFF) |
         st::kDbStencilrefmask_Stencilwritemask.place(0xFF) | st::kDbStencilrefmask_Stencilopval.place(1);
}

bool blend_factor(g::BlendFactor f, uint32_t* out) {
  using namespace st::en::BlendOp;
  static constexpr uint32_t kFactors[] = {kBlendZero, kBlendOne, kBlendSrcColor, kBlendOneMinusSrcColor, kBlendSrcAlpha, kBlendOneMinusSrcAlpha,
                                          kBlendDstColor, kBlendOneMinusDstColor, kBlendDstAlpha, kBlendOneMinusDstAlpha, kBlendSrcAlphaSaturate,
                                          kBlendConstantColor, kBlendOneMinusConstantColor, kBlendConstantAlpha, kBlendOneMinusConstantAlpha,
                                          kBlendSrc1Color, kBlendInvSrc1Color, kBlendSrc1Alpha, kBlendInvSrc1Alpha};
  static_assert(sizeof(kFactors) / sizeof(kFactors[0]) == g::kBlendFactorCount, "one code per BlendFactor");
  const uint32_t i = static_cast<uint32_t>(f);
  if (i >= g::kBlendFactorCount) [[unlikely]] return false;
  *out = kFactors[i];
  return true;
}

uint32_t blend_function(g::BlendOp op) {
  using namespace st::en::CombFunc;
  static constexpr uint32_t kFunctions[] = {kCombDstPlusSrc, kCombSrcMinusDst, kCombDstMinusSrc, kCombMinDstSrc, kCombMaxDstSrc};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 5 ? kFunctions[i] : kCombDstPlusSrc;
}

uint8_t wrap_code(g::AddressMode mode) {
  switch (mode) {
    case g::AddressMode::Repeat: return wrap::kRepeat;
    case g::AddressMode::ClampToEdge: return wrap::kClampLastTexel;
    case g::AddressMode::MirrorRepeat: return wrap::kMirror;
    case g::AddressMode::ClampToBorder: return wrap::kClampBorder;
    case g::AddressMode::MirrorOnce: return wrap::kMirrorOnceLastTexel;
  }
  return wrap::kRepeat;
}

BorderColor border_code(g::BorderColor colour) {
  switch (colour) {
    case g::BorderColor::TransparentBlack: return BorderColor::kTransparentBlack;
    case g::BorderColor::OpaqueBlack: return BorderColor::kOpaqueBlack;
    case g::BorderColor::OpaqueWhite: return BorderColor::kOpaqueWhite;
  }
  return BorderColor::kTransparentBlack;
}

bool prim_type(g::PrimitiveTopology topology, uint32_t* out) {
  switch (topology) {
    case g::PrimitiveTopology::TriangleList: *out = st::en::VgtDiPrimType::kDiPtTrilist; return true;
    case g::PrimitiveTopology::LineList: *out = st::en::VgtDiPrimType::kDiPtLinelist; return true;
    case g::PrimitiveTopology::PointList: *out = st::en::VgtDiPrimType::kDiPtPointlist; return true;
    default: return false;
  }
}

// The primitive classes of AmdNavi1xGdPipeline::su_mode.
constexpr uint32_t kSuTriangles = 0, kSuLines = 1, kSuPoints = 2;
uint32_t primitive_class(g::PrimitiveTopology topology) {
  return topology == g::PrimitiveTopology::LineList ? kSuLines : topology == g::PrimitiveTopology::PointList ? kSuPoints : kSuTriangles;
}

// The fewest good compute units of any active shader array (11.2 late allocation).
uint32_t fewest_cus(const GcConfig& config) {
  uint32_t fewest = 0;
  bool any = false;
  for (const auto& se : config.cu_bitmap) {
    for (const uint32_t array : se) {
      if (array == 0) continue;
      const uint32_t n = static_cast<uint32_t>(__builtin_popcount(array));
      fewest = !any || n < fewest ? n : fewest;
      any = true;
    }
  }
  return fewest;
}

// The device's clear shaders (TGSI of the dialect AmdIsaShaderBackend takes): the position from the vertex buffer, the colour from
// CONST[0].
constexpr const char* kClearVs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: MOV OUT[0], IN[0]\n  1: END\n";
// The clear's pixel shader writes the colour to all eight targets (a clear sets the pass's targets in CB_TARGET_MASK).
constexpr const char* kClearFs =
    "FRAG\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\nDCL OUT[4], COLOR[4]\nDCL OUT[5], COLOR[5]\n"
    "DCL OUT[6], COLOR[6]\nDCL OUT[7], COLOR[7]\nDCL CONST[0]\n"
    "  0: MOV OUT[0], CONST[0]\n  1: MOV OUT[1], CONST[0]\n  2: MOV OUT[2], CONST[0]\n  3: MOV OUT[3], CONST[0]\n"
    "  4: MOV OUT[4], CONST[0]\n  5: MOV OUT[5], CONST[0]\n  6: MOV OUT[6], CONST[0]\n  7: MOV OUT[7], CONST[0]\n  8: END\n";

// The CB_TARGET_MASK of the first `targets` colour targets, every channel.
uint32_t target_mask(uint32_t targets) { return targets >= g::kMaxColorTargets ? 0xFFFFFFFFu : (1u << (4 * targets)) - 1u; }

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

class AmdNavi1xGdBuffer final : public g::IBuffer {
 public:
  AmdNavi1xGdBuffer(uint64_t size, uint32_t usage, const GdMemory& memory) : size_(size), usage_(usage), memory_(memory) {}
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

class AmdNavi1xGdImage final : public g::IImage {
 public:
  AmdNavi1xGdImage(const g::ImageDesc& desc, uint32_t pitch, uint32_t padded_height, uint64_t stencil_offset, const GdMemory& memory)
      : desc_(desc), pitch_(pitch), padded_height_(padded_height), stencil_offset_(stencil_offset), memory_(memory) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    if (!colour_format(desc_.format) || out.size() != pixel_count()) [[unlikely]] return false;
    const ArrayView<const uint32_t> words = words_of(memory_.cpu);
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ArrayView<const uint32_t> row = words.subview(uint64_t{y} * pitch_, desc_.extent.width);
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
    if (x0 + area.width > desc_.extent.width || y0 + area.height > desc_.extent.height) [[unlikely]] return false;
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
  uint32_t padded_height() const { return padded_height_; }
  uint64_t gpu() const { return memory_.gpu; }
  GdMemory& memory() { return memory_; }
  ConstByteView bytes() const { return memory_.cpu; }

 private:
  uint64_t pixel_count() const { return uint64_t{desc_.extent.width} * desc_.extent.height; }
  g::ImageDesc desc_;
  uint32_t pitch_;           // texels
  uint32_t padded_height_;   // rows the memory holds
  uint64_t stencil_offset_;  // the stencil plane's byte offset in the memory (after the depth plane), 0 without one
  GdMemory memory_;
};

class AmdNavi1xGdShaderModule final : public g::IShaderModule {
 public:
  AmdNavi1xGdShaderModule(g::ShaderStage stage, const gpu::ShaderMetadata& metadata, const GdMemory& code)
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

// One vertex attribute's buffer descriptor inputs (the rest comes from the bound buffer at the draw).
struct GdAttribute {
  uint32_t location = 0;
  uint32_t slot = 0;
  uint32_t offset = 0;
  uint32_t stride = 0;
  uint32_t bytes = 0;
  uint32_t format = 0;
  ComponentSwizzle swizzle;
  uint32_t alignment = 4;   // of the offset, stride and base address (VertexFetch::alignment)
};

class AmdNavi1xGdPipeline final : public g::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

  PipelineList registers;
  GdAttribute attributes[g::kMaxVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t texture_count = 0;
  uint32_t constant_bytes_ = 0;
  bool depth_used = false;   // the depth test or depth writes
  bool stencil_used = false; // the stencil test (the pass's depth image needs a stencil plane)
  uint32_t color_targets = 1; // the pass needs at least this many colour images
  bool clear = false;         // one of the device's clear pipelines (written for any number of targets)
  // PA_SU_SC_MODE_CNTL for triangle, line and point draws (they differ in POLY_OFFSET_PARA_ENABLE alone; `registers` holds the first).
  uint32_t su_mode[3] = {};
  uint32_t written_targets = 0;      // bit n: target n has a write mask
  bool logic_op = false;             // kFeature2LogicOps
  uint32_t color_control_copy = 0;   // CB_COLOR_CONTROL with ROP3 copy (logic_op: for passes whose written targets are all sRGB)
};

// ============================================================================================================================ device

AmdNavi1xGraphicsDevice::AmdNavi1xGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAmdNavi1xGdQueue& queue)
    : allocator_(allocator), chip_(chip), queue_(queue), ib_(allocator), query_slots_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {}

AmdNavi1xGraphicsDevice::~AmdNavi1xGraphicsDevice() { release_all(); }

void AmdNavi1xGraphicsDevice::release_all() {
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
  clear_vs_ = clear_fs_ = nullptr;
  for (g::IPipeline*& pipeline : clear_pipelines_) pipeline = nullptr;
  backend_.reset();
  ready_ = false;
}

bool AmdNavi1xGraphicsDevice::initialize() {
  if (ready_) return true;
  if (chip_.info == nullptr || chip_.config.active_rbs == 0) [[unlikely]] return false;
  const Optional<amd_isa::IsaTarget> target = amd_isa::target_for_gc_ip(10, 1, 0);
  if (!target || !amd_isa::tgsi_compiler_serves(target.value()) || amd_isa::tgsi_abi_for(target.value()) != amd_isa::TgsiAbi::Legacy)
      [[unlikely]] {
    return false;
  }
  isa_ = target.value();
  backend_ = UniquePointer<amd_isa::AmdIsaShaderBackend>::make(allocator_, allocator_, isa_);
  if (!backend_) [[unlikely]] return false;
  if (!queue_.allocate(kGdBorderTableBytes + kGdDataAlignment, kGdDataAlignment, &scratch_)) [[unlikely]] {
    release_all();
    return false;
  }
  // 11.6: the graphics preamble (no shader region: every program writes its own PGM_HI), then the device's fixed state.
  PreambleSetup setup;
  setup.border_color_table = scratch_.gpu;
  setup.compute_border_color_table = scratch_.gpu;
  setup.pc_lines = chip_.info->pc_lines;
  setup.render_backends = chip_.config.active_rbs;
  PreambleList preamble;
  if (!graphics_preamble(setup, &preamble) || !preamble.ok) [[unlikely]] {
    release_all();
    return false;
  }
  fixed_state_ = {};
  for (const RegisterValue& v : preamble.view()) fixed_state_.add(v.offset, v.value);
  // 11.14 "Scissors": the screen, window and generic scissors at their maximum once; the window offset 0.
  const uint32_t tl = st::kPaScWindowScissorTl_WindowOffsetDisable.place(1);
  const uint32_t br_max = st::kPaScWindowScissorBr_BrX.place(kGdMaxDimension) | st::kPaScWindowScissorBr_BrY.place(kGdMaxDimension);
  fixed_state_.add(st::kPaScScreenScissorTl, 0);
  fixed_state_.add(st::kPaScScreenScissorBr, st::kPaScScreenScissorBr_BrX.place(kGdMaxDimension) | st::kPaScScreenScissorBr_BrY.place(kGdMaxDimension));
  fixed_state_.add(st::kPaScWindowOffset, 0);
  fixed_state_.add(st::kPaScWindowScissorTl, tl);
  fixed_state_.add(st::kPaScWindowScissorBr, br_max);
  fixed_state_.add(st::kPaScCliprectRule, 0xFFFF);
  fixed_state_.add(st::kPaScGenericScissorTl, tl);
  fixed_state_.add(st::kPaScGenericScissorBr, br_max);
  // One sample: every coverage bit on, no MSAA (PA_SC_AA_CONFIG 0, DB_EQAA 0).
  fixed_state_.add(st::kPaScAaConfig, 0);
  fixed_state_.add(st::kPaScAaMaskX0y0X1y0, 0xFFFFFFFFu);
  fixed_state_.add(st::kPaScAaMaskX0y0X1y0 + 4, 0xFFFFFFFFu);
  fixed_state_.add(st::kDbEqaa, 0);
  // The legacy geometry pipeline of 11.1 / 11.3 without a geometry shader, tessellation or streamout.
  fixed_state_.add(st::kVgtGsMode, 0);
  fixed_state_.add(st::kVgtReuseOff, 0);
  fixed_state_.add(st::kVgtPrimitiveidEn, 0);
  fixed_state_.add(st::kVgtMultiPrimIbResetEn, 0);   // no primitive restart
  fixed_state_.add(st::kVgtStrmoutConfig, 0);
  fixed_state_.add(st::kPaClNggCntl, 0);
  fixed_state_.add(st::kDbCountControl, 0);   // 11.13: no occlusion query is active at the start of a job
  fixed_state_.add(st::kGeCntl, st::kGeCntl_PrimGrpSize.place(128) | st::kGeCntl_VertGrpSize.place(256));
  fixed_state_.add(st::kDbRenderControl, 0);
  fixed_state_.add(st::kDbRenderOverride, 0);
  if (!fixed_state_.ok || !state_words(fixed_state_.view())) [[unlikely]] {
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

bool AmdNavi1xGraphicsDevice::make_clear_pipelines() {
  g::ShaderModuleDesc vs;
  vs.stage = g::ShaderStage::Vertex;
  vs.tgsi = kClearVs;
  g::ShaderModuleDesc fs;
  fs.stage = g::ShaderStage::Fragment;
  fs.tgsi = kClearFs;
  clear_vs_ = create_shader_module(vs);
  clear_fs_ = create_shader_module(fs);
  if (clear_vs_ == nullptr || clear_fs_ == nullptr) [[unlikely]] return false;
  g::GraphicsPipelineDesc d;
  d.vertex_shader = clear_vs_;
  d.fragment_shader = clear_fs_;
  d.vertex_stride = 16;
  d.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  d.attribute_count = 1;
  d.cull_mode = g::CullMode::None;
  d.depth_compare = g::CompareOp::Always;
  d.color_target_count = g::kMaxColorTargets;
  for (uint32_t mask = 1; mask < kClearKinds; ++mask) {
    g::GraphicsPipelineDesc k = d;
    k.depth_test = k.depth_write = (mask & kClearDepth) != 0;
    if ((mask & kClearColour) == 0) {
      k.blend.custom = true;   // no blending, colour mask 0
      k.blend.write_mask = 0;
    }
    if ((mask & kClearStencil) != 0) {
      // Every sample passes and takes the reference, which the clear sets to its value (clear_refmask).
      k.stencil.enable = true;
      k.stencil.compare = g::CompareOp::Always;
      k.stencil.fail_op = k.stencil.depth_fail_op = k.stencil.pass_op = g::StencilOp::Replace;
    }
    clear_pipelines_[mask] = create_graphics_pipeline(k);
    if (clear_pipelines_[mask] == nullptr) [[unlikely]] return false;
    static_cast<AmdNavi1xGdPipeline*>(clear_pipelines_[mask])->clear = true;
  }
  return true;
}

uint32_t AmdNavi1xGraphicsDevice::clear_mask(const g::RenderPassBegin& pass) const {
  auto* depth = static_cast<const AmdNavi1xGdImage*>(pass.depth);
  const bool depth_ok = depth != nullptr && images_.contains(depth) && depth->depth();
  return (pass.clear_color ? kClearColour : 0u) | (depth_ok && pass.clear_depth ? kClearDepth : 0u) |
         (depth_ok && depth->has_stencil() && pass.clear_stencil ? kClearStencil : 0u);
}

g::DeviceInfo AmdNavi1xGraphicsDevice::info() const {
  g::DeviceInfo info{chip_.info != nullptr ? chip_.info->name : "AMD Navi 1x", g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  info.max_push_constant_bytes = kGdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureAddressModes | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend |
                  g::kFeatureVertexFormats | g::kFeatureSrgbFormats |
                  g::kFeatureOcclusionQueries;
  info.limits.vertex_attributes = kGdVertexAttributes;
  info.limits.varyings = kGdVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = g::kMaxColorTargets;
  info.limits.vertex_buffers = g::kMaxVertexBuffers;
  info.limits.stencil = true;
  info.limits.depth_bias = true;
  info.features2 = g::kFeature2RasterizerState | g::kFeature2LogicOps | g::kFeature2DualSourceBlend;
  info.features3 = g::kFeature3PolygonModes | g::kFeature3SeparateFillModes | g::kFeature3ProvokingVertexLast;
  info.blend_constant = true;
  return info;
}

g::IBuffer* AmdNavi1xGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kOffered = g::kBufferVertex | g::kBufferIndex;
  if (!ready_ || size == 0 || (usage & ~kOffered) != 0 || size > (uint64_t{1} << 32)) [[unlikely]] return nullptr;
  GdMemory memory;
  // A dword of slack after the data: a three-component 8- or 16-bit attribute is fetched as four (vertex_format).
  if (!queue_.allocate(align_up64(size, 4) + 4, kGdDataAlignment, &memory)) [[unlikely]] return nullptr;
  AmdNavi1xGdBuffer* buffer = buffers_.emplace(size, usage, memory);
  if (buffer == nullptr) [[unlikely]] {
    queue_.release(memory);
    return nullptr;
  }
  return buffer;
}

void AmdNavi1xGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  auto* b = static_cast<AmdNavi1xGdBuffer*>(buffer);
  if (b == nullptr || !buffers_.contains(b)) [[unlikely]] return;
  queue_.release(b->memory());
  (void)buffers_.erase(b);
}

g::IImage* AmdNavi1xGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const uint32_t w = desc.extent.width, h = desc.extent.height;
  if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension || desc.samples != 1 || desc.mip_levels != 1 ||
      desc.kind != g::TextureKind::Texture2D || desc.layers != 1 || desc.centre_samples ||
      (desc.stencil && desc.format != g::Format::D32Float)) [[unlikely]] {
    return nullptr;
  }
  uint32_t pitch = 0, rows = 0;
  uint64_t alignment = kGdDataAlignment;
  uint64_t stencil_offset = 0, stencil_bytes = 0;
  if (colour_format(desc.format)) {
    constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
    if ((desc.usage & ~kColourUsage) != 0 || desc.usage == 0) [[unlikely]] return nullptr;
    pitch = align_up32(w, kGdLinearPitchTexels);
    rows = h;
  } else if (desc.format == g::Format::D32Float) {
    if (desc.usage != g::kImageDepthAttachment) [[unlikely]] return nullptr;   // not sampled: the CPU never reads the tiled layout
    pitch = align_up32(w, kGdDepthBlock);
    rows = align_up32(h, kGdDepthBlock);
    alignment = kGdDepthAlignment;
    if (desc.stencil) {
      // The stencil plane after the depth plane: whole 64KB_Z_X blocks of 1-byte elements (256 x 256). The depth plane is whole 64 KiB
      // blocks, so the stencil base keeps the 64 KiB alignment of the swizzle mode.
      stencil_offset = uint64_t{pitch} * rows * 4;
      stencil_bytes = uint64_t{align_up32(w, kGdStencilBlock)} * align_up32(h, kGdStencilBlock);
      static_assert(kGdDepthBlock * kGdDepthBlock * 4 == kGdDepthAlignment, "a depth block is one 64 KiB block");
    }
  } else [[unlikely]] {
    return nullptr;
  }
  GdMemory memory;
  if (!queue_.allocate(uint64_t{pitch} * rows * 4 + stencil_bytes, alignment, &memory)) [[unlikely]] return nullptr;
  AmdNavi1xGdImage* image = images_.emplace(desc, pitch, rows, stencil_offset, memory);
  if (image == nullptr) [[unlikely]] {
    queue_.release(memory);
    return nullptr;
  }
  return image;
}

void AmdNavi1xGraphicsDevice::destroy_image(g::IImage* image) {
  auto* i = static_cast<AmdNavi1xGdImage*>(image);
  if (i == nullptr || !images_.contains(i)) [[unlikely]] return;
  queue_.release(i->memory());
  (void)images_.erase(i);
}

g::IShaderModule* AmdNavi1xGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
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
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_->compile(source, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return nullptr;
  }
  const gpu::ShaderMetadata& m = binary.metadata;
  if (m.target[amd_isa::kTargetAbi] != amd_isa::kAbiTgsiLegacy || m.target[amd_isa::kTargetWaveSize] != 64 || binary.code.size() == 0) [[unlikely]] {
    shader_message_ = "the backend gave code of another ABI";
    return nullptr;
  }
  if (desc.stage == g::ShaderStage::Fragment && (m.color_outputs >> g::kMaxColorTargets) != 0) [[unlikely]] {
    shader_message_ = "eight colour targets at most";
    return nullptr;
  }
  GdMemory code;
  if (!queue_.allocate(align_up64(binary.code.size(), 4), kGdCodeAlignment, &code)) [[unlikely]] {
    shader_message_ = "out of memory";
    return nullptr;
  }
  (void)code.cpu.first(binary.code.size()).copy_from(binary.code.view());
  AmdNavi1xGdShaderModule* module = modules_.emplace(desc.stage, m, code);
  if (module == nullptr) [[unlikely]] {
    queue_.release(code);
    shader_message_ = "out of memory";
    return nullptr;
  }
  return module;
}

void AmdNavi1xGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  auto* m = static_cast<AmdNavi1xGdShaderModule*>(module);
  if (m == nullptr || !modules_.contains(m)) [[unlikely]] return;
  queue_.release(m->code());
  (void)modules_.erase(m);
}

g::IPipeline* AmdNavi1xGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  auto* vs = static_cast<const AmdNavi1xGdShaderModule*>(desc.vertex_shader);
  auto* fs = static_cast<const AmdNavi1xGdShaderModule*>(desc.fragment_shader);
  if (vs == nullptr || fs == nullptr || !modules_.contains(vs) || !modules_.contains(fs) || vs->stage() != g::ShaderStage::Vertex ||
      fs->stage() != g::ShaderStage::Fragment) [[unlikely]] {
    return nullptr;
  }
  // Everything this device does not offer is refused rather than drawn some other way.
  if (desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr || desc.stream_output_count != 0 ||
      desc.multisample || desc.alpha_to_coverage || desc.color_target_count == 0 || desc.color_target_count > g::kMaxColorTargets ||
      desc.clip_distances != 0 || desc.cull_distances != 0 || desc.conservative || desc.forced_samples != 0 ||
      (desc.logic_op_enable && static_cast<uint32_t>(desc.logic_op) >= g::kLogicOpCount) || (desc.depth_bias_modes & ~7u) != 0 ||
      desc.fragment_stores || desc.vertex_stores || desc.geometry_stores || desc.tessellation_stores || desc.points.enable ||
      desc.line_mode != g::LineMode::Aliased || desc.attribute_count > g::kMaxVertexAttributes || desc.texture_count > kGdTextureUnits ||
      desc.varying_count > kGdVaryings) [[unlikely]] {
    return nullptr;
  }
  const gpu::ShaderMetadata& vm = vs->metadata();
  const gpu::ShaderMetadata& fm = fs->metadata();
  AmdNavi1xGdPipeline p;
  // Vertex attributes: every input the program fetches needs an attribute of a format the descriptor takes.
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    GdAttribute& out = p.attributes[p.attribute_count];
    VertexFetch fetch;
    if (a.location >= kGdVertexAttributes || a.slot >= g::kMaxVertexBuffers || a.per_instance || !vertex_format(a.format, &fetch)) [[unlikely]] {
      return nullptr;
    }
    out.format = fetch.format;
    out.swizzle = fetch.swizzle;
    out.alignment = fetch.alignment;
    out.location = a.location;
    out.slot = a.slot;
    out.offset = a.offset;
    out.stride = a.slot == 0 ? desc.vertex_stride : desc.slot_strides[a.slot];
    out.bytes = g::vertex_format_bytes(a.format);
    if (out.stride > 0x3FFF) [[unlikely]] return nullptr;   // the 14-bit STRIDE (11.8)
    // A typed fetch reads whole components: the offset and stride are multiples of the component size (status file).
    if (out.offset % out.alignment != 0 || out.stride % out.alignment != 0) [[unlikely]] return nullptr;
    ++p.attribute_count;
  }
  for (uint32_t bit = 0; bit < 32; ++bit) {
    if (((vm.attributes_used >> bit) & 1u) == 0) continue;
    bool found = false;
    for (uint32_t i = 0; i < p.attribute_count; ++i) found |= p.attributes[i].location == bit;
    if (!found) [[unlikely]] return nullptr;
  }
  if ((fm.samplers_used >> desc.texture_count) != 0) [[unlikely]] return nullptr;   // the shader samples a unit the pipeline does not name
  p.texture_count = desc.texture_count;
  const uint32_t rows = vm.constant_rows > fm.constant_rows ? vm.constant_rows : fm.constant_rows;
  if (rows > kGdPushConstantBytes / 16) [[unlikely]] return nullptr;
  p.constant_bytes_ = rows * 16;

  PipelineList& r = p.registers;
  // 11.1: the legacy VS-only pipeline.
  StageSetup stages;
  stages.ngg = false;
  const Optional<uint32_t> stages_en = shader_stages_en(stages);
  if (!stages_en) [[unlikely]] return nullptr;
  r.add(st::kVgtShaderStagesEn, stages_en.value());

  // 11.2: the program registers of VS and PS.
  const auto program = [&](HwStage stage, const AmdNavi1xGdShaderModule& module, uint32_t input_vgprs) -> bool {
    const gpu::ShaderMetadata& m = module.metadata();
    ShaderResources res;
    res.vgprs = m.target[amd_isa::kTargetVgprs] != 0 ? m.target[amd_isa::kTargetVgprs] : 1;
    res.sgprs = m.target[amd_isa::kTargetSgprs] != 0 ? m.target[amd_isa::kTargetSgprs] : 1;
    res.wave32 = false;
    res.dx10_clamp = true;
    res.input_vgprs = input_vgprs;
    res.user_sgprs = m.target[amd_isa::kTargetUserSgprs];
    ResourceWords words;
    if (res.user_sgprs != kGdUserSgprs || !encode_resources(stage, res, &words)) [[unlikely]] return false;
    const StageRegisters& regs = stage_registers(stage);
    const uint64_t address = module.gpu();
    if ((address & (kGdCodeAlignment - 1)) != 0 || (address >> 48) != 0) [[unlikely]] return false;
    r.add(regs.pgm_lo, static_cast<uint32_t>(address >> 8));
    r.add(regs.pgm_hi, static_cast<uint32_t>(address >> 40));
    r.add(regs.rsrc1, words.rsrc1);
    r.add(regs.rsrc2, words.rsrc2);
    return true;
  };
  if (vm.target[amd_isa::kTargetVgprCompCnt] > 3 || !program(HwStage::kVs, *vs, vm.target[amd_isa::kTargetVgprCompCnt]) ||
      !program(HwStage::kPs, *fs, 0)) [[unlikely]] {
    return nullptr;
  }
  // 11.2 late allocation of the legacy VS (and GE_PC_ALLOC).
  LateAllocInput late;
  late.chip = chip_.info->chip;
  late.good_cus_per_array = fewest_cus(chip_.config);
  late.pc_lines = chip_.info->pc_lines;
  late.ngg = false;
  LateAlloc alloc;
  if (!late_alloc(late, &alloc)) [[unlikely]] return nullptr;
  r.add(st::kSpiShaderPgmRsrc3Vs, alloc.rsrc3);
  r.add(st::kSpiShaderPgmRsrc4Vs, alloc.rsrc4);
  r.add(st::kSpiShaderLateAllocVs, alloc.late_alloc_vs);
  r.add(st::kGePcAlloc, alloc.ge_pc_alloc);

  // 11.3 legacy rows: parameter exports, the position format, no clip distances or vertex-written sizes.
  const uint32_t params = vm.target[amd_isa::kTargetParamExports];
  if (params > abi::kMaxParams) [[unlikely]] return nullptr;
  r.add(st::kSpiVsOutConfig, st::kSpiVsOutConfig_VsExportCount.place(params > 0 ? params - 1 : 0) | st::kSpiVsOutConfig_NoPcExport.place(params == 0));
  r.add(st::kSpiShaderPosFormat, st::kSpiShaderPosFormat_Pos0ExportFormat.place(st::en::SpiShaderFormat::kSpiShader4comp));
  r.add(st::kPaClVsOutCntl, 0);

  // The pixel shader's inputs: each interpolated input reads the vertex output of its semantic.
  const uint32_t ps_inputs = fm.target[amd_isa::kTargetPsInputs];
  if (ps_inputs > abi::kMaxParams) [[unlikely]] return nullptr;
  for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fm.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= ps_inputs) [[unlikely]] return nullptr;
    uint32_t offset = kUnsetParam;
    for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vm.outputs[o];
      if (out.location != gpu::ShaderLink::kNoLocation && out.semantic == in.semantic && out.semantic_index == in.semantic_index) {
        offset = out.location;
      }
    }
    r.add(st::kSpiPsInputCntl0 + 4 * in.location, st::kSpiPsInputCntl0_Offset.place(offset) | st::kSpiPsInputCntl0_FlatShade.place(in.flat));
  }
  const uint32_t input_ena = fm.target[amd_isa::kTargetPsInputEna];
  if (input_ena == 0) [[unlikely]] return nullptr;   // 11.2: at least one interpolation input must be enabled
  r.add(st::kSpiPsInputEna, input_ena);
  r.add(st::kSpiPsInputAddr, input_ena);
  r.add(st::kSpiPsInControl, st::kSpiPsInControl_NumInterp.place(ps_inputs));
  r.add(st::kSpiBarycCntl, st::kSpiBarycCntl_FrontFaceAllBits.place(1));
  r.add(st::kSpiInterpControl0, 0);
  r.add(st::kSpiShaderColFormat, fm.target[amd_isa::kTargetColorFormat]);
  r.add(st::kSpiShaderZFormat, fm.target[amd_isa::kTargetZFormat]);
  const bool kills = (fm.target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagKills) != 0;
  const bool writes_z = (fm.target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagWritesDepth) != 0;
  r.add(st::kDbShaderControl, st::kDbShaderControl_ZExportEnable.place(writes_z) | st::kDbShaderControl_KillEnable.place(kills) |
                                  st::kDbShaderControl_ZOrder.place(kills || writes_z ? st::en::ZOrder::kLateZ : st::en::ZOrder::kEarlyZThenLateZ));

  // 11.14 rasteriser.
  RasterSetup raster;
  raster.cull = desc.cull_mode == g::CullMode::Back ? CullMode::kBack : desc.cull_mode == g::CullMode::Front ? CullMode::kFront : CullMode::kNone;
  raster.front_clockwise = desc.front_face == g::FrontFace::Clockwise;
  raster.flat_first_vertex = !desc.provoking_last;
  raster.zero_to_one_depth = true;
  // kFeature2RasterizerState: wireframe (faces drawn as their edges, POLY_MODE dual), kFeature3PolygonModes (as their vertices),
  // kFeature3SeparateFillModes (back faces in a mode of their own); culling comes first, as POLY_MODE applies to the faces that are
  // drawn. No near/far clipping (the depth is then held to the viewport's range by the viewport clamp DB_RENDER_OVERRIDE leaves on),
  // and the depth bias. kFeature3ProvokingVertexLast: PROVOKING_VTX_LAST (the device draws lists only, so a list's last vertex).
  const g::FillMode back_fill = desc.separate_back_fill ? desc.back_fill_mode : desc.fill_mode;
  if (!polygon_mode(desc.fill_mode, &raster.front_mode) || !polygon_mode(back_fill, &raster.back_mode)) [[unlikely]] return nullptr;
  raster.depth_clip = desc.depth_clip;
  bool offset_lines = false, offset_points = false;
  if (!depth_bias(desc, desc.fill_mode, back_fill, &raster, &offset_lines, &offset_points)) [[unlikely]] return nullptr;
  RasterRegisters raster_regs;
  if (!raster_registers(raster, &raster_regs)) [[unlikely]] return nullptr;
  for (const RegisterValue& v : raster_regs.view()) r.add(v.offset, v.value);
  // PA_SU_SC_MODE_CNTL by the primitives of the draw: POLY_OFFSET_PARA_ENABLE moves both lines and points, so a pipeline that offsets
  // only one of them takes it for that topology alone (the draw writes the variant when the topology's differs from the pipeline's).
  bool found_su = false;
  const uint32_t su = registers_value(raster_regs.view(), st::kPaSuScModeCntl, &found_su);
  if (!found_su) [[unlikely]] return nullptr;
  const uint32_t para_off = su & ~st::kPaSuScModeCntl_PolyOffsetParaEnable.place(1);
  p.su_mode[kSuTriangles] = su;
  p.su_mode[kSuLines] = para_off | st::kPaSuScModeCntl_PolyOffsetParaEnable.place(offset_lines);
  p.su_mode[kSuPoints] = para_off | st::kPaSuScModeCntl_PolyOffsetParaEnable.place(offset_points);

  // 11.14 depth and stencil: one stencil state for both faces (BACKFACE_ENABLE 0; separate back faces are kFeature2RasterizerState's).
  DepthStencilSetup depth;
  depth.depth_test = desc.depth_test || desc.depth_write;
  depth.depth_write = desc.depth_write;
  depth.depth_func = desc.depth_test ? compare_code(desc.depth_compare) : st::en::CompareFrag::kFragAlways;
  depth.stencil = desc.stencil.enable;
  depth.two_sided = desc.stencil.enable && desc.separate_back_stencil;   // kFeature2RasterizerState: BACKFACE_ENABLE with the back state
  if (depth.stencil && !stencil_face(desc.stencil, &depth.front)) [[unlikely]] return nullptr;
  if (depth.two_sided && !stencil_face(desc.back_stencil, &depth.back)) [[unlikely]] return nullptr;
  p.stencil_used = depth.stencil;
  DepthStencilRegisters depth_regs;
  if (!depth_stencil_registers(depth, &depth_regs)) [[unlikely]] return nullptr;
  for (const RegisterValue& v : depth_regs.view()) r.add(v.offset, v.value);
  p.depth_used = depth.depth_test;

  // 11.14 colour and blend, per target (kFeatureMultipleTargets, kFeatureIndependentBlend): target n < color_target_count takes `blend`
  // (or alpha_blend) - with independent_blend target n > 0 takes target_blend[n - 1] as it is (a state that is not custom: no blending,
  // every channel). CB_SHADER_MASK is what the shader exports, CB_TARGET_MASK what is written: nothing for a target the pipeline does
  // not draw or the shader does not export. The blend constant is one for all targets (CB_BLEND_RED..ALPHA): `blend`'s.
  BlendSetup blend;
  // kFeature2DualSourceBlend: the Src1 factors of `blend` read the shader's second output (MRT1, exported in MRT0's format) for target 0.
  // The interface's rules: one colour target and a shader that writes both outputs (a CB without the second export hangs, status file);
  // the CB blends dual sources with the add and subtract functions only. CB_BLEND1_CONTROL carries ENABLE alone and target 1 is not
  // written (CB_TARGET_MASK 0); its CB_SHADER_MASK nibble says the export is there.
  const bool dual = desc.blend.custom && desc.blend.uses_dual_source();
  if (dual) {
    const uint32_t col = fm.target[amd_isa::kTargetColorFormat];
    const auto additive = [](g::BlendOp op) { return op == g::BlendOp::Add || op == g::BlendOp::Subtract || op == g::BlendOp::ReverseSubtract; };
    if (desc.color_target_count != 1 || (fm.color_outputs & 3u) != 3u || !additive(desc.blend.color_op) || !additive(desc.blend.alpha_op) ||
        (col & 0xFu) == 0 || ((col >> 4) & 0xFu) != (col & 0xFu)) [[unlikely]] {
      return nullptr;
    }
  }
  const auto blend_target = [&](const g::BlendState& state, bool use_alpha_blend, bool allow_dual, BlendTarget* t) -> bool {
    if (state.custom) {
      t->enable = state.enable;
      if (state.uses_dual_source() && !allow_dual) [[unlikely]] return false;   // target 0's `blend` alone (checked above)
      if (!blend_factor(state.src_color, &t->color_src) || !blend_factor(state.dst_color, &t->color_dst) ||
          !blend_factor(state.src_alpha, &t->alpha_src) || !blend_factor(state.dst_alpha, &t->alpha_dst)) [[unlikely]] {
        return false;
      }
      t->color_func = blend_function(state.color_op);
      t->alpha_func = blend_function(state.alpha_op);
      t->write_mask = state.write_mask & 0xFu;
      return true;
    }
    const bool alpha = use_alpha_blend && desc.alpha_blend;
    t->enable = alpha;
    t->color_src = alpha ? st::en::BlendOp::kBlendSrcAlpha : st::en::BlendOp::kBlendOne;
    t->color_dst = alpha ? st::en::BlendOp::kBlendOneMinusSrcAlpha : st::en::BlendOp::kBlendZero;
    t->alpha_src = t->color_src;
    t->alpha_dst = t->color_dst;
    t->write_mask = 0xF;
    return true;
  };
  for (uint32_t n = 0; n < kBlendTargets; ++n) {
    BlendTarget& t = blend.targets[n];
    const bool exported = ((fm.color_outputs >> n) & 1u) != 0;
    t.shader_components = exported ? 0xFu : 0u;
    if (n >= desc.color_target_count || !exported) continue;   // write mask 0
    const bool own = desc.independent_blend && n > 0;
    if (!blend_target(own ? desc.target_blend[n - 1] : desc.blend, !own, n == 0 && dual, &t)) [[unlikely]] return nullptr;
    // kFeature2LogicOps: the operation in place of blending on every target (the blend factors are not used; the write masks are).
    if (desc.logic_op_enable) t.enable = false;
    if (t.write_mask != 0) p.written_targets |= 1u << n;
  }
  if (dual && !desc.logic_op_enable) {
    BlendTarget& second = blend.targets[1];
    second.enable = true;
    second.color_src = second.color_dst = second.alpha_src = second.alpha_dst = st::en::BlendOp::kBlendZero;
    second.color_func = second.alpha_func = st::en::CombFunc::kCombDstPlusSrc;
    second.write_mask = 0;
  }
  if (desc.blend.custom) {
    for (uint32_t c = 0; c < 4; ++c) blend.constant[c] = bits(desc.blend.constant[c]);
  }
  blend.logic_op_enable = desc.logic_op_enable;
  blend.logic_op = desc.logic_op_enable ? logic_truth_table(desc.logic_op) : 0xCu;
  p.logic_op = desc.logic_op_enable;
  p.color_targets = desc.color_target_count;
  BlendRegisters blend_regs;
  if (!blend_registers(blend, &blend_regs)) [[unlikely]] return nullptr;
  for (const RegisterValue& v : blend_regs.view()) r.add(v.offset, v.value);
  // The CB_COLOR_CONTROL of the same targets without the operation: what a draw writes when every target the pipeline writes is sRGB
  // (the interface: an sRGB target is written as if there were no logic operation).
  if (desc.logic_op_enable) {
    BlendSetup copy = blend;
    copy.logic_op_enable = false;
    copy.logic_op = 0xC;
    BlendRegisters copy_regs;
    bool found_cc = false;
    if (!blend_registers(copy, &copy_regs)) [[unlikely]] return nullptr;
    p.color_control_copy = registers_value(copy_regs.view(), st::kCbColorControl, &found_cc);
    if (!found_cc) [[unlikely]] return nullptr;
  }
  if (!r.ok || !state_words(r.view())) [[unlikely]] return nullptr;

  AmdNavi1xGdPipeline* kept = pipelines_.emplace(p);
  return kept;
}

void AmdNavi1xGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  auto* p = static_cast<AmdNavi1xGdPipeline*>(pipeline);
  if (p == nullptr || !pipelines_.contains(p)) [[unlikely]] return;
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* AmdNavi1xGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_);
}

void AmdNavi1xGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  auto* c = static_cast<AmdNavi1xGdCommands*>(commands);
  if (c == nullptr || !recorders_.contains(c)) [[unlikely]] return;
  (void)recorders_.erase(c);
}

uint64_t AmdNavi1xGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  auto* b = static_cast<const AmdNavi1xGdBuffer*>(buffer);
  return b != nullptr && buffers_.contains(b) ? b->gpu() : 0;
}

uint64_t AmdNavi1xGraphicsDevice::gpu_address(const g::IImage* image) const {
  auto* i = static_cast<const AmdNavi1xGdImage*>(image);
  return i != nullptr && images_.contains(i) ? i->gpu() : 0;
}

uint64_t AmdNavi1xGraphicsDevice::gpu_address(const g::IShaderModule* module) const {
  auto* m = static_cast<const AmdNavi1xGdShaderModule*>(module);
  return m != nullptr && modules_.contains(m) ? m->gpu() : 0;
}

uint32_t AmdNavi1xGraphicsDevice::image_pitch(const g::IImage* image) const {
  auto* i = static_cast<const AmdNavi1xGdImage*>(image);
  return i != nullptr && images_.contains(i) ? i->pitch() : 0;
}

ArrayView<const RegisterValue> AmdNavi1xGraphicsDevice::pipeline_registers(const g::IPipeline* pipeline) const {
  auto* p = static_cast<const AmdNavi1xGdPipeline*>(pipeline);
  return p != nullptr && pipelines_.contains(p) ? p->registers.view() : ArrayView<const RegisterValue>();
}

// ============================================================================================================================ submit

struct AmdNavi1xGraphicsDevice::Builder {
  explicit Builder(amd_core::AmdCorePm4Writer& writer) : w(writer) {}
  amd_core::AmdCorePm4Writer& w;
  GdMemory data;            // tables, constants and clear vertices of this submit
  uint64_t used = 0;
  const AmdNavi1xGdCommands* commands = nullptr;
};

struct AmdNavi1xGraphicsDevice::Bindings {
  bool in_pass = false;
  const AmdNavi1xGdImage* colors[g::kMaxColorTargets] = {};   // the pass's colour targets 0 .. targets - 1
  uint32_t targets = 0;
  const AmdNavi1xGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  const AmdNavi1xGdPipeline* pipeline = nullptr;
  const AmdNavi1xGdPipeline* emitted = nullptr;   // the pipeline whose registers the IB holds now
  struct Vertex {
    const AmdNavi1xGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[g::kMaxVertexBuffers];
  const AmdNavi1xGdBuffer* index = nullptr;
  g::IndexType index_type = g::IndexType::Uint16;
  uint64_t index_offset = 0;
  struct Texture {
    const AmdNavi1xGdImage* image = nullptr;
    g::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  uint32_t emitted_prim = ~0u;
  uint32_t emitted_su = 0;     // the PA_SU_SC_MODE_CNTL last written (with the pipeline's registers or for a topology)
  uint32_t srgb_targets = 0;   // bit n: the pass's target n is sRGB
  g::Viewport viewport;
  g::Rect2D scissor;
  bool region_dirty = true;
  uint32_t constants_offset = 0, constants_size = 0;
  int32_t stencil_reference = -1;   // a clear's stencil value, written over the pipeline's reference masks (-1: none)
  bool clear_colour = false;        // a clear writes colour: its CB_TARGET_MASK is the pass's targets
  // Queries (kFeatureOcclusionQueries): the slots open, in the order they were begun (an EndQuery without a slot ends the last), how many
  // of them count occlusion (DB_COUNT_CONTROL counts while one does), and whether any slot was begun in this submit.
  uint8_t open[g::kMaxOcclusionQueries] = {};
  uint32_t open_count = 0;
  uint32_t open_occlusion = 0;
  uint32_t db_count_control = 0;    // the active DB_COUNT_CONTROL
  bool queries = false;
};
static_assert(g::kMaxOcclusionQueries <= 256, "a slot fits Bindings::open");

bool AmdNavi1xGraphicsDevice::data(Builder& b, uint64_t bytes, ByteView* cpu, uint64_t* gpu) {
  const uint64_t at = align_up64(b.used, kGdDataAlignment);
  if (at > b.data.cpu.size() || bytes > b.data.cpu.size() - at) [[unlikely]] return fail(GdFailure::OutOfMemory);
  *cpu = b.data.cpu.subview(at, bytes);
  *gpu = b.data.gpu + at;
  b.used = at + bytes;
  return true;
}

// The data a submit needs, an upper bound: per draw (and per clear) a table and the constants, per clear its vertices; and the IB words.
bool AmdNavi1xGraphicsDevice::count_data(const AmdNavi1xGdCommands& commands, uint64_t* bytes) {
  uint64_t total = 0;
  const AmdNavi1xGdPipeline* bound = nullptr;
  uint64_t pushed = 0;
  for (const g::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case g::RecordedCommandType::BindPipeline: bound = static_cast<const AmdNavi1xGdPipeline*>(c.pipeline); break;
      case g::RecordedCommandType::PushConstants: pushed = c.constants_size; break;
      case g::RecordedCommandType::BeginRenderPass:
        total += 3 * kGdDataAlignment + kGdTableBytes;   // the clear: table, one row of constants, six vertices
        break;
      case g::RecordedCommandType::BeginQuery:   // the occlusion buffer of 11.13 (16 bytes a backend)
        total += align_up64(occlusion_buffer_bytes(render_backends()), kGdDataAlignment) + kGdDataAlignment;
        break;
      case g::RecordedCommandType::Draw:
      case g::RecordedCommandType::DrawIndexed: {
        // draw() takes the larger of what the pipeline reads and what was pushed (an unknown pipeline fails the draw anyway).
        const uint64_t reads = bound != nullptr && pipelines_.contains(bound) ? bound->constant_bytes() : 0;
        const uint64_t constants = reads > pushed ? reads : pushed;
        total += kGdTableBytes + align_up64(constants > 0 ? constants : 16, kGdDataAlignment) + kGdDataAlignment;
        break;
      }
      default: break;
    }
  }
  *bytes = total == 0 ? kGdDataAlignment : total;
  return true;
}

bool AmdNavi1xGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  auto* recorder = static_cast<AmdNavi1xGdCommands*>(commands);
  if (!ready_ || recorder == nullptr || !recorders_.contains(recorder) || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  // An upper bound of the IB: the fixed state, then per command at most a pipeline's registers, the region and a draw's packets.
  // A pass adds its targets (at most three words per register of each target's rows, and of the depth target's) and the clear's overrides.
  const uint64_t commands_count = recorder->command_count();
  uint64_t passes = 0;
  for (const g::RecordedCommand c : recorder->commands()) passes += c.type == g::RecordedCommandType::BeginRenderPass;
  const uint64_t ib_words = 1024 + commands_count * (3 * kMaxPipelineRegisters + 3 * (7 + 10) + 3 * 32 + 128) +
                            passes * 3 * (g::kMaxColorTargets * 14 + 16 + 3);
  if (ib_words > (1u << 20) - 1) [[unlikely]] return fail(GdFailure::Unsupported);
  uint64_t data_bytes = 0;
  if (!count_data(*recorder, &data_bytes)) [[unlikely]] return false;
  GdMemory ib_memory, data_memory;
  if (!queue_.allocate(ib_words * 4, kGdDataAlignment, &ib_memory)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!queue_.allocate(data_bytes, kGdDataAlignment, &data_memory)) [[unlikely]] {
    queue_.release(ib_memory);
    return fail(GdFailure::OutOfMemory);
  }
  // Query slots: sized at the first submit with a query, cleared for each.
  bool any_query = false;
  for (const g::RecordedCommand c : recorder->commands()) any_query |= c.type == g::RecordedCommandType::BeginQuery;
  if (any_query) {
    if (query_slots_.count() < g::kMaxOcclusionQueries && !query_slots_.resize(g::kMaxOcclusionQueries)) [[unlikely]] {
      queue_.release(data_memory);
      queue_.release(ib_memory);
      return fail(GdFailure::OutOfMemory);
    }
    for (GdQuerySlot& slot : query_slots_.view()) slot = GdQuerySlot{};
  }
  amd_core::AmdCorePm4Writer w(words_of(ib_memory.cpu), amd_core::CpGeneration::kGfx10);
  Builder b(w);
  b.data = data_memory;
  b.commands = recorder;
  GdJobInfo job;
  bool ok = build(*recorder, b);
  if (ok && !w.ok()) [[unlikely]] ok = fail(GdFailure::StateRefused);
  if (ok) {
    job.ib_dwords = w.written();
    job.ib_address = ib_memory.gpu;
    job.data_address = data_memory.gpu;
    job.data_bytes = b.used;
    ib_.clear();
    const ArrayView<const uint32_t> words = words_of(ib_memory.cpu).first(w.written());
    for (const uint32_t word : words) {
      if (!ib_.push_back(word)) [[unlikely]] break;   // only the copy for the tests is cut short
    }
    if (!queue_.run(ib_memory.gpu, w.written())) [[unlikely]] ok = fail(GdFailure::JobFailed);
    else ++jobs_;
  }
  // The counts are read from the data block before it is given back (submit() waited for the job).
  if (ok && any_query && !collect_queries(*recorder)) [[unlikely]] ok = false;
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

bool AmdNavi1xGraphicsDevice::build(const AmdNavi1xGdCommands& commands, Builder& b) {
  // 10.4: the caches flushed and invalidated (the CPU wrote vertices, constants, textures and code), then the 11.6 preamble and the
  // device's fixed state.
  emit_cache_flush(b.w, RingKind::kGfx);
  emit_state(b.w, fixed_state_.view());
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
        auto* p = static_cast<const AmdNavi1xGdPipeline*>(c.pipeline);
        if (p == nullptr || !pipelines_.contains(p)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        auto* buffer = static_cast<const AmdNavi1xGdBuffer*>(c.buffer);
        if (c.unit >= g::kMaxVertexBuffers || buffer == nullptr || !buffers_.contains(buffer)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = {buffer, c.offset};
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        auto* buffer = static_cast<const AmdNavi1xGdBuffer*>(c.buffer);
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
        auto* image = static_cast<const AmdNavi1xGdImage*>(c.image);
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
      case g::RecordedCommandType::BeginQuery:
        if (!begin_query(b, s, c.unit, c.count & 0xFFu)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::EndQuery:
        if (!end_query(b, s, c.count != 0, c.unit)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::Draw: {
        ConstByteView constants;
        if (s.constants_size != 0 && !commands.constants().try_subview(s.constants_offset, s.constants_size, &constants)) [[unlikely]] {
          return fail(GdFailure::NotRecorded);
        }
        if (!draw(b, s, false, c.count, c.first, 0, constants)) [[unlikely]] return false;
        break;
      }
      case g::RecordedCommandType::DrawIndexed: {
        ConstByteView constants;
        if (s.constants_size != 0 && !commands.constants().try_subview(s.constants_offset, s.constants_size, &constants)) [[unlikely]] {
          return fail(GdFailure::NotRecorded);
        }
        if (!draw(b, s, true, c.count, c.first, c.vertex_offset, constants)) [[unlikely]] return false;
        break;
      }
      default: [[unlikely]] return fail(GdFailure::Unsupported);
    }
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  return finish_queries(b, s);
}

bool AmdNavi1xGraphicsDevice::begin_pass(Builder& b, Bindings& s, const g::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  auto* color = static_cast<const AmdNavi1xGdImage*>(pass.color);
  auto* depth = static_cast<const AmdNavi1xGdImage*>(pass.depth);
  const auto colour_target = [&](const AmdNavi1xGdImage* image) {
    return image != nullptr && images_.contains(image) && colour_format(image->desc().format) && (image->desc().usage & g::kImageColorAttachment) != 0;
  };
  if (!colour_target(color)) [[unlikely]] return fail(GdFailure::BadPass);
  // kFeatureMultipleTargets: target n is extra_colors[n - 1], without gaps (no kFeature4ColorTargetGaps): the targets are `color` and
  // the extra images up to the first empty slot, none after it; color_target_count is 1 or that number. All have the first's extent.
  const g::Extent2D extent = color->extent();
  const AmdNavi1xGdImage* colors[g::kMaxColorTargets] = {color};
  uint32_t targets = 1;
  while (targets < g::kMaxColorTargets && pass.extra_colors[targets - 1] != nullptr) {
    colors[targets] = static_cast<const AmdNavi1xGdImage*>(pass.extra_colors[targets - 1]);
    ++targets;
  }
  for (uint32_t n = targets; n < g::kMaxColorTargets; ++n) {
    if (pass.extra_colors[n - 1] != nullptr) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (pass.color_target_count != 1 && pass.color_target_count != targets) [[unlikely]] return fail(GdFailure::BadPass);
  for (uint32_t n = 1; n < targets; ++n) {
    if (!colour_target(colors[n]) || colors[n]->extent().width != extent.width || colors[n]->extent().height != extent.height) [[unlikely]] {
      return fail(GdFailure::BadPass);
    }
  }
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n) {
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (depth != nullptr && (!images_.contains(depth) || !depth->depth() || depth->extent().width != extent.width ||
                           depth->extent().height != extent.height)) [[unlikely]] {
    return fail(GdFailure::BadPass);
  }
  s.in_pass = true;
  s.srgb_targets = 0;
  for (uint32_t n = 0; n < g::kMaxColorTargets; ++n) {
    s.colors[n] = colors[n];
    s.srgb_targets |= uint32_t{n < targets && g::is_srgb_format(colors[n]->desc().format)} << n;
  }
  s.targets = targets;
  s.depth = depth;
  s.width = extent.width;
  s.height = extent.height;
  s.emitted = nullptr;
  s.emitted_prim = ~0u;

  // 11.7: the colour targets in the linear mode, the others off (FORMAT INVALID).
  for (uint32_t n = 0; n < targets; ++n) {
    ColorTargetSetup ct;
    ct.index = n;
    ct.address = colors[n]->gpu();
    ct.format = st::en::ColorFormat::kColor8888;
    ct.number_type = g::is_srgb_format(colors[n]->desc().format) ? st::en::SurfaceNumber::kNumberSrgb : st::en::SurfaceNumber::kNumberUnorm;
    ct.comp_swap = blue_first(colors[n]->desc().format) ? st::en::SurfaceSwap::kSwapAlt : st::en::SurfaceSwap::kSwapStd;
    ct.width = extent.width;
    ct.height = extent.height;
    ct.color_sw_mode = swizzle::kLinear;
    ct.resource_type = 1;
    ColorTargetRegisters ct_regs;
    if (!color_target_registers(ct, &ct_regs)) [[unlikely]] return fail(GdFailure::StateRefused);
    emit_state(b.w, ct_regs.view());
  }
  for (uint32_t n = targets; n < g::kMaxColorTargets; ++n) {
    const Optional<uint32_t> info = color_register(st::kCbColor0Info, n);
    if (!info) [[unlikely]] return fail(GdFailure::StateRefused);
    emit_state(b.w, info.value(), 0);
  }
  // 11.7 depth: D32Float in 64KB_Z_X without HTILE, with its STENCIL_8 plane (also 64KB_Z_X) or the stencil format INVALID; or no
  // depth target (both formats INVALID).
  if (depth != nullptr) {
    DepthTargetSetup dt;
    dt.address = depth->gpu();
    dt.stencil = depth->has_stencil();
    dt.stencil_address = depth->has_stencil() ? depth->stencil_gpu() : 0;
    dt.z_format = st::en::ZFormat::kZ32Float;
    dt.sw_mode = swizzle::k64kbZX;
    dt.stencil_sw_mode = swizzle::k64kbZX;
    dt.width = extent.width;
    dt.height = extent.height;
    DepthTargetRegisters dt_regs;
    if (!depth_target_registers(dt, &dt_regs)) [[unlikely]] return fail(GdFailure::StateRefused);
    emit_state(b.w, dt_regs.view());
  } else {
    emit_state(b.w, st::kDbZInfo, 0);
    emit_state(b.w, st::kDbStencilInfo, 0);
  }
  // The window scissor at the target (the bottom-right corner exclusive).
  emit_state(b.w, st::kPaScWindowScissorBr, st::kPaScWindowScissorBr_BrX.place(extent.width) | st::kPaScWindowScissorBr_BrY.place(extent.height));
  // The viewport and scissor of the whole target until the commands set theirs.
  s.viewport = g::Viewport{0, 0, static_cast<float>(extent.width), static_cast<float>(extent.height), 0, 1};
  s.scissor = g::Rect2D{0, 0, extent.width, extent.height};
  s.region_dirty = true;
  if (clear_mask(pass) != 0 && !clear_pass(b, s, pass)) [[unlikely]] return false;
  return true;
}

// The clear of a pass: a rectangle over the whole target drawn by the clear pipeline that writes what is cleared (a stencil clear with
// the clear value as the reference of its Replace).
bool AmdNavi1xGraphicsDevice::clear_pass(Builder& b, Bindings& s, const g::RenderPassBegin& pass) {
  const uint32_t mask = clear_mask(pass);
  const bool depth = (mask & kClearDepth) != 0;
  if (mask == 0 || mask >= kClearKinds) [[unlikely]] return fail(GdFailure::BadPass);
  const AmdNavi1xGdPipeline* pipeline = static_cast<const AmdNavi1xGdPipeline*>(clear_pipelines_[mask]);
  // Two triangles in clip space at the clear depth (the viewport maps z 0..1 to itself).
  const uint32_t z = depth ? bits(pass.clear_depth_value) : kZero;
  const uint32_t corners[6][2] = {{kMinusOne, kMinusOne}, {kOne, kMinusOne}, {kMinusOne, kOne}, {kOne, kMinusOne}, {kOne, kOne}, {kMinusOne, kOne}};
  ByteView vertices;
  uint64_t vertices_gpu = 0;
  if (!data(b, sizeof(corners) / sizeof(corners[0]) * 16, &vertices, &vertices_gpu)) [[unlikely]] return false;
  ArrayView<uint32_t> v = words_of(vertices);
  for (uint32_t i = 0; i < 6; ++i) {
    v[4 * i + 0] = corners[i][0];
    v[4 * i + 1] = corners[i][1];
    v[4 * i + 2] = z;
    v[4 * i + 3] = kOne;
  }
  alignas(4) uint8_t colour_bytes[16] = {};
  ArrayView<uint32_t> colour_bits = words_of(ByteView(colour_bytes, sizeof(colour_bytes)));
  colour_bits[0] = bits(pass.clear_color_value.x);
  colour_bits[1] = bits(pass.clear_color_value.y);
  colour_bits[2] = bits(pass.clear_color_value.z);
  colour_bits[3] = bits(pass.clear_color_value.w);
  // The clear binds its own pipeline, vertex buffer and region; the pass's bindings come back afterwards.
  const AmdNavi1xGdPipeline* saved_pipeline = s.pipeline;
  const Bindings::Vertex saved_vertex = s.vertex[0];
  const g::PrimitiveTopology saved_topology = s.topology;
  s.pipeline = pipeline;
  s.topology = g::PrimitiveTopology::TriangleList;
  // The vertices are not a buffer of the device: a stand-in buffer object over the data block.
  AmdNavi1xGdBuffer stand_in(96, g::kBufferVertex, GdMemory{vertices, vertices_gpu});
  s.vertex[0] = {&stand_in, 0};
  s.stencil_reference = (mask & kClearStencil) != 0 ? int32_t{pass.clear_stencil_value} : -1;
  s.clear_colour = (mask & kClearColour) != 0;
  // No query counts a clear: the occlusion counters stop around it (kFeatureOcclusionQueries).
  if (s.open_occlusion != 0) emit_state(b.w, st::kDbCountControl, 0);
  const bool ok = draw(b, s, false, 6, 0, 0, ConstByteView(colour_bytes, sizeof(colour_bytes)));
  if (s.open_occlusion != 0) emit_state(b.w, st::kDbCountControl, s.db_count_control);
  // The IB's target and reference masks are the clear's now, not its pipeline's: the next draw writes its pipeline's registers again.
  s.emitted = nullptr;
  s.stencil_reference = -1;
  s.clear_colour = false;
  s.pipeline = saved_pipeline;
  s.vertex[0] = saved_vertex;
  s.topology = saved_topology;
  return ok;
}

bool AmdNavi1xGraphicsDevice::end_pass(Builder& b, Bindings& s) {
  if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  // 11.10: the colour (and depth) caches flushed at the end of the pipe, GL2 written back (the CPU reads the pixels) and the vector
  // caches invalidated (a later pass may sample what this one drew); the counter in the scratch block waited for.
  BarrierRequest request;
  request.flush_cb = true;
  request.flush_db = s.depth != nullptr;
  request.bottom_of_pipe = true;
  request.l2_writeback = true;
  request.vector_reads = true;
  const BarrierPlan plan = plan_barrier(request);
  ++barrier_value_;
  emit_barrier(b.w, RingKind::kGfx, plan, scratch_.gpu + kGdBorderTableBytes, barrier_value_);
  s.in_pass = false;
  for (const AmdNavi1xGdImage*& image : s.colors) image = nullptr;
  s.targets = 0;
  s.depth = nullptr;
  return true;
}

// ============================================================================================================================ queries

// The render backends the occlusion buffer has a pair for: every backend of the chip's layout (7.5), harvested ones included.
uint32_t AmdNavi1xGraphicsDevice::render_backends() const {
  if (chip_.info == nullptr) [[unlikely]] return 0;
  const GcInfo& gc = chip_.info->gc_info;
  return gc.known ? gc.shader_engines * gc.rb_per_se : 0;
}

// 11.13 occlusion queries (kFeatureOcclusionQueries). Each slot has its 16-bytes-a-backend buffer in the data block, the harvested
// backends' values pre-set as written; ZPASS_DONE at the begin (+0) and the end (+8) of each pair, so open queries may nest and overlap
// (each reads the backends' running counts). DB_COUNT_CONTROL counts (exact counts, one sample: the device draws single-sampled) while
// one occlusion query is open, and is 0 otherwise and around the device's own clears, which no query counts. The other query kinds
// are ignored (no kFeatureStatisticsQueries or kFeatureTimestampQueries): they are tracked for EndQuery's order and give no result.
bool AmdNavi1xGraphicsDevice::begin_query(Builder& b, Bindings& s, uint32_t slot, uint32_t kind) {
  if (slot >= g::kMaxOcclusionQueries || query_slots_.count() < g::kMaxOcclusionQueries) [[unlikely]] return fail(GdFailure::NotRecorded);
  GdQuerySlot& q = query_slots_[slot];
  if (q.state != 0 || s.open_count >= g::kMaxOcclusionQueries) [[unlikely]] return fail(GdFailure::NotRecorded);   // each slot used once
  q.state = 1;
  q.counted = kind == static_cast<uint32_t>(g::QueryKind::Occlusion);
  s.open[s.open_count++] = static_cast<uint8_t>(slot);
  s.queries = true;
  if (!q.counted) return true;
  const uint32_t rbs = render_backends();
  const uint32_t bytes = occlusion_buffer_bytes(rbs);
  if (bytes == 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (!data(b, bytes, &q.cpu, &q.gpu)) [[unlikely]] return false;
  if (!preset_occlusion_buffer(q.cpu, rbs, chip_.config.rb_bitmap)) [[unlikely]] return fail(GdFailure::StateRefused);
  if (s.open_occlusion++ == 0) {
    OcclusionState state;
    state.active = true;
    const Optional<uint32_t> control = db_count_control(state);
    if (!control) [[unlikely]] return fail(GdFailure::StateRefused);
    s.db_count_control = control.value();
    emit_state(b.w, st::kDbCountControl, s.db_count_control);
  }
  emit_occlusion_begin(b.w, q.gpu);
  return true;
}

bool AmdNavi1xGraphicsDevice::end_query(Builder& b, Bindings& s, bool by_slot, uint32_t slot) {
  // The slot named, or the one begun last that is still open.
  if (s.open_count == 0 || query_slots_.count() < g::kMaxOcclusionQueries) [[unlikely]] return fail(GdFailure::NotRecorded);
  uint32_t at = s.open_count - 1;
  if (by_slot) {
    while (at > 0 && s.open[at] != slot) --at;
    if (s.open[at] != slot) [[unlikely]] return fail(GdFailure::NotRecorded);
  }
  slot = s.open[at];
  for (uint32_t i = at; i + 1 < s.open_count; ++i) s.open[i] = s.open[i + 1];
  --s.open_count;
  GdQuerySlot& q = query_slots_[slot];
  q.state = 2;
  if (!q.counted) return true;
  emit_occlusion_end(b.w, q.gpu);
  if (--s.open_occlusion == 0) {
    s.db_count_control = 0;
    emit_state(b.w, st::kDbCountControl, 0);
  }
  return true;
}

// The end of the IB: every query begun was ended (the interface's rule), and the counts the backends wrote are made visible to the CPU
// (11.10: bottom of pipe, the depth caches flushed, GL2 written back) - a query ended outside a pass has no pass barrier after it.
bool AmdNavi1xGraphicsDevice::finish_queries(Builder& b, Bindings& s) {
  if (!s.queries) return true;
  if (s.open_count != 0) [[unlikely]] return fail(GdFailure::NotRecorded);
  BarrierRequest request;
  request.flush_db = true;
  request.bottom_of_pipe = true;
  request.l2_writeback = true;
  const BarrierPlan plan = plan_barrier(request);
  ++barrier_value_;
  emit_barrier(b.w, RingKind::kGfx, plan, scratch_.gpu + kGdBorderTableBytes, barrier_value_);
  return true;
}

// After the job: each occlusion query's sum over the backends of end - begin. A backend that did not write both values means the job
// did not run as built.
bool AmdNavi1xGraphicsDevice::collect_queries(AmdNavi1xGdCommands& commands) {
  const uint32_t rbs = render_backends();
  for (uint32_t slot = 0; slot < query_slots_.count(); ++slot) {
    const GdQuerySlot& q = query_slots_[slot];
    if (q.state != 2 || !q.counted) continue;
    const Optional<uint64_t> samples = occlusion_result(q.cpu, rbs);
    if (!samples) [[unlikely]] return fail(GdFailure::JobFailed);
    commands.set_occlusion_result(slot, samples.value());
  }
  return true;
}

bool AmdNavi1xGraphicsDevice::emit_region(Builder& b, Bindings& s) {
  // 11.14: viewport 0 with the API scissor inside it (the scissor clamped to the target first: a scissor beyond it draws nothing there).
  const g::Viewport& vp = s.viewport;
  Viewport v;
  v.x = bits(vp.x);
  v.y = bits(vp.y);
  v.width = bits(vp.width);
  v.height = bits(vp.height);
  v.min_depth = bits(vp.min_depth);
  v.max_depth = bits(vp.max_depth);
  Scissor sc;
  sc.enabled = true;
  sc.x = s.scissor.x;
  sc.y = s.scissor.y;
  sc.width = s.scissor.width > 0x7FFFFFFFu ? 0x7FFFFFFF : static_cast<int32_t>(s.scissor.width);
  sc.height = s.scissor.height > 0x7FFFFFFFu ? 0x7FFFFFFF : static_cast<int32_t>(s.scissor.height);
  ViewportSetup setup;
  setup.viewports = ArrayView<const Viewport>(&v, 1);
  setup.scissors = ArrayView<const Scissor>(&sc, 1);
  setup.zero_to_one_depth = true;
  ViewportRegisters regs;
  if (!viewport_registers(setup, &regs)) [[unlikely]] return fail(GdFailure::StateRefused);
  emit_state(b.w, regs.view());
  s.region_dirty = false;
  return true;
}

bool AmdNavi1xGraphicsDevice::vertex_descriptors(Bindings& s, const AmdNavi1xGdPipeline& pipeline, ByteView table, int64_t base_vertex) {
  ArrayView<uint32_t> words = words_of(table);
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
    const GdAttribute& a = pipeline.attributes[i];
    const Bindings::Vertex& bound = s.vertex[a.slot];
    if (bound.buffer == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    // The draw's first vertex (or the indexed draw's vertex offset) moves the descriptor's base: the shader fetches with the index alone.
    const int64_t shift = base_vertex * static_cast<int64_t>(a.stride);
    const int64_t start = static_cast<int64_t>(bound.offset) + a.offset + shift;
    const uint64_t size = bound.buffer->size();
    if (start < 0 || static_cast<uint64_t>(start) + a.bytes > size || static_cast<uint64_t>(start) % a.alignment != 0) [[unlikely]] {
      return fail(GdFailure::BadDraw);
    }
    const uint64_t left = size - static_cast<uint64_t>(start);
    BufferDescriptorSetup d;
    d.address = bound.buffer->gpu() + static_cast<uint64_t>(start);
    d.stride = a.stride;
    d.format = a.format;
    d.swizzle = a.swizzle;
    if (a.stride == 0) {
      d.num_records = 1;
      d.oob = BufferOob::kDisabled;   // every vertex reads the one element
    } else {
      // Whole elements: an element is in bounds when its attribute is (the last one may end before a full stride).
      const uint64_t elements = (left - a.bytes) / a.stride + 1;
      d.num_records = elements > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(elements);
      d.oob = BufferOob::kStructuredWithOffset;
    }
    BufferDescriptor out;
    if (!buffer_descriptor(d, &out)) [[unlikely]] return fail(GdFailure::StateRefused);
    ArrayView<uint32_t> slot = words.subview(uint64_t{a.location} * (abi::kVertexBufferBytes / 4), kBufferDescriptorWords);
    for (uint32_t k = 0; k < kBufferDescriptorWords; ++k) slot[k] = out.words[k];
  }
  return true;
}

bool AmdNavi1xGraphicsDevice::texture_descriptors(Bindings& s, const AmdNavi1xGdPipeline& pipeline, ByteView table) {
  ArrayView<uint32_t> words = words_of(table);
  for (uint32_t unit = 0; unit < pipeline.texture_count; ++unit) {
    const Bindings::Texture& t = s.textures[unit];
    bool drawn_into = false;   // a texture is not one of the pass's colour targets
    for (const AmdNavi1xGdImage* target : s.colors) drawn_into |= target == t.image;
    if (t.image == nullptr || !images_.contains(t.image) || drawn_into) [[unlikely]] return fail(GdFailure::TextureRefused);
    const g::ImageDesc& desc = t.image->desc();
    ImageDescriptorSetup id;
    id.address = t.image->gpu();
    // sRGB images: 8_8_8_8_SRGB, which the texture unit decodes to linear values (the alpha channel is linear).
    id.format = g::is_srgb_format(desc.format) ? st::en::Gfx10Format::kGfx10Format8888Srgb : st::en::Gfx10Format::kGfx10Format8888Unorm;
    id.type = ImageType::k2D;
    id.width = desc.extent.width;
    id.height = desc.extent.height;
    id.sw_mode = swizzle::kLinear;
    // B8G8R8A8: memory component 0 is blue, so red is read from Z and blue from X.
    id.swizzle = blue_first(desc.format) ? ComponentSwizzle{sel::kZ, sel::kY, sel::kX, sel::kW} : ComponentSwizzle{};
    ImageDescriptor image;
    if (!image_descriptor(id, &image)) [[unlikely]] return fail(GdFailure::StateRefused);
    const g::SamplerDesc& sd = t.sampler;
    if (sd.compare != g::CompareOp::Never || sd.stencil || sd.custom_border || sd.unnormalized || sd.reduction != g::SamplerReduction::Weighted ||
        sd.max_anisotropy > 1) [[unlikely]] {
      return fail(GdFailure::Unsupported);
    }
    SamplerSetup ss;
    ss.wrap_x = wrap_code(sd.address_u);
    ss.wrap_y = wrap_code(sd.address_v);
    ss.wrap_z = wrap::kClampLastTexel;
    ss.min_filter = sd.filter == g::Filter::Linear ? TexFilter::kLinear : TexFilter::kPoint;
    ss.mag_filter = g::magnification_filter(sd) == g::Filter::Linear ? TexFilter::kLinear : TexFilter::kPoint;
    ss.mip_filter = MipFilter::kNone;   // one level
    ss.min_lod = fixed_8(sd.min_lod, 0, 0xFFF);
    ss.max_lod = fixed_8(sd.max_lod, 0, 0xFFF);
    ss.lod_bias = 0;
    ss.border_color = border_code(sd.border);
    SamplerDescriptor sampler;
    if (!sampler_descriptor(ss, &sampler)) [[unlikely]] return fail(GdFailure::StateRefused);
    ArrayView<uint32_t> t_slot = words.subview((abi::kImageOffset + uint64_t{unit} * abi::kImageBytes) / 4, kImageDescriptorWords);
    for (uint32_t k = 0; k < kImageDescriptorWords; ++k) t_slot[k] = image.words[k];
    ArrayView<uint32_t> s_slot = words.subview((abi::kSamplerOffset + uint64_t{unit} * abi::kSamplerBytes) / 4, kSamplerDescriptorWords);
    for (uint32_t k = 0; k < kSamplerDescriptorWords; ++k) s_slot[k] = sampler.words[k];
  }
  return true;
}

bool AmdNavi1xGraphicsDevice::draw(Builder& b, Bindings& s, bool indexed, uint32_t count, uint32_t first, int32_t vertex_offset, ConstByteView constants) {
  if (!s.in_pass || s.pipeline == nullptr || !pipelines_.contains(s.pipeline)) [[unlikely]] return fail(GdFailure::BadDraw);
  const AmdNavi1xGdPipeline& p = *s.pipeline;
  // (Without a depth image the depth state has nothing to test against: DB_Z_INFO.FORMAT is INVALID and every pixel passes.) The
  // stencil test needs the plane it tests (IGraphicsDevice: "It needs a stencil plane in the render pass's depth image").
  if (p.stencil_used && (s.depth == nullptr || !s.depth->has_stencil())) [[unlikely]] return fail(GdFailure::BadDraw);
  // The pass has at least as many colour images as the pipeline draws (the clear pipelines are written for any number).
  if (!p.clear && p.color_targets > s.targets) [[unlikely]] return fail(GdFailure::BadDraw);
  if (count == 0) return true;
  uint32_t prim = 0;
  if (!prim_type(s.topology, &prim)) [[unlikely]] return fail(GdFailure::Unsupported);
  // The descriptor table and the constants of this draw.
  ByteView table, block;
  uint64_t table_gpu = 0, block_gpu = 0;
  const uint64_t constant_bytes = align_up64(p.constant_bytes() > constants.size() ? p.constant_bytes() : constants.size(), 16);
  if (!data(b, kGdTableBytes, &table, &table_gpu) || !data(b, constant_bytes > 0 ? constant_bytes : 16, &block, &block_gpu)) [[unlikely]] {
    return false;
  }
  (void)block.first(constants.size()).copy_from(constants);
  const int64_t base = indexed ? int64_t{vertex_offset} : int64_t{first};
  if (!vertex_descriptors(s, p, table, base) || !texture_descriptors(s, p, table)) [[unlikely]] return false;

  // kFeature2LogicOps with sRGB targets: written as if there were no operation. CB_COLOR_CONTROL holds one ROP3 for all targets, so a
  // pipeline that writes sRGB and normalised targets with an operation cannot be drawn.
  const uint32_t srgb_written = p.logic_op ? p.written_targets & s.srgb_targets : 0;
  if (srgb_written != 0 && srgb_written != p.written_targets) [[unlikely]] return fail(GdFailure::Unsupported);
  if (s.emitted != &p) {
    emit_state(b.w, p.registers.view());
    if (srgb_written != 0) emit_state(b.w, st::kCbColorControl, p.color_control_copy);
    s.emitted = &p;
    s.emitted_su = p.su_mode[kSuTriangles];
  }
  const uint32_t su = p.su_mode[primitive_class(s.topology)];
  if (su != s.emitted_su) {
    emit_state(b.w, st::kPaSuScModeCntl, su);
    s.emitted_su = su;
  }
  if (p.clear) {
    // A clear writes the pass's colour targets alone (its pipeline exports all eight; CB_TARGET_MASK is set to the pass), and with a
    // stencil clear its value is the reference of the Replace.
    if (s.clear_colour) emit_state(b.w, st::kCbTargetMask, target_mask(s.targets));
    if (s.stencil_reference >= 0) {
      const uint32_t refmask = clear_refmask(static_cast<uint8_t>(s.stencil_reference));
      const RegisterValue refs[2] = {{st::kDbStencilrefmask, refmask}, {st::kDbStencilrefmaskBf, refmask}};
      emit_state(b.w, ArrayView<const RegisterValue>(refs, 2));
    }
  }
  if (s.region_dirty && !emit_region(b, s)) [[unlikely]] return false;
  // The user SGPRs of the legacy ABI: s[0:1] the constants, s[2:3] the table, for both stages.
  const uint32_t user[kGdUserSgprs] = {static_cast<uint32_t>(block_gpu), static_cast<uint32_t>(block_gpu >> 32), static_cast<uint32_t>(table_gpu),
                                       static_cast<uint32_t>(table_gpu >> 32)};
  RegisterList<2 * kGdUserSgprs> user_regs;
  for (uint32_t i = 0; i < kGdUserSgprs; ++i) user_regs.add(st::kSpiShaderUserDataVs0 + 4 * i, user[i]);
  for (uint32_t i = 0; i < kGdUserSgprs; ++i) user_regs.add(st::kSpiShaderUserDataPs0 + 4 * i, user[i]);
  emit_state(b.w, user_regs.view());
  // 11.9: the per-draw state and the draw.
  if (s.emitted_prim != prim) {
    emit_primitive_type(b.w, prim, chip_.me_feature_version);
    s.emitted_prim = prim;
  }
  emit_num_instances(b.w, 1);   // no kFeatureInstancing: one instance
  if (!indexed) {
    emit_draw_index_auto(b.w, count, false);
    return true;
  }
  const AmdNavi1xGdBuffer* index = s.index;
  if (index == nullptr || !buffers_.contains(index)) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t size = s.index_type == g::IndexType::Uint32 ? 4 : 2;
  const uint64_t start = s.index_offset + uint64_t{first} * size;
  if (s.index_offset % size != 0 || start > index->size() || uint64_t{count} * size > index->size() - start) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  emit_index_type(b.w, s.index_type == g::IndexType::Uint32 ? st::en::VgtIndexTypeMode::kVgtIndex32 : st::en::VgtIndexTypeMode::kVgtIndex16, chip_.me_feature_version);
  const uint64_t max_indices = (index->size() - start) / size;
  emit_draw_index_2(b.w, max_indices > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(max_indices), index->gpu() + start, count, false);
  return true;
}

// ============================================================================================================================ present

bool AmdNavi1xGraphicsDevice::present(g::IImage* image) {
  auto* i = static_cast<AmdNavi1xGdImage*>(image);
  if (screen_ == nullptr || i == nullptr || !images_.contains(i) || (i->desc().usage & g::kImagePresent) == 0 || !colour_format(i->desc().format))
      [[unlikely]] {
    return false;
  }
  const uint32_t w = i->extent().width < screen_->width() ? i->extent().width : screen_->width();
  const uint32_t h = i->extent().height < screen_->height() ? i->extent().height : screen_->height();
  if (w == 0 || h == 0) [[unlikely]] return false;
  const ArrayView<const uint32_t> words = words_of(i->memory().cpu);
  if (blue_first(i->desc().format)) {
    // The memory is 0xAARRGGBB words already: the screen copies the rows straight from it.
    screen_->blit(0, 0, w, h, words.data(), i->pitch());
  } else {
    List<uint32_t> row(allocator_);
    if (!row.resize(w)) [[unlikely]] return false;
    for (uint32_t y = 0; y < h; ++y) {
      const ArrayView<const uint32_t> from = words.subview(uint64_t{y} * i->pitch(), w);
      ArrayView<uint32_t> to = row.view();
      for (uint32_t x = 0; x < w; ++x) to[x] = from_memory(i->desc().format, from[x]);
      screen_->blit(0, y, w, 1, to.data(), w);
    }
  }
  screen_->present();
  return true;
}

}  // namespace hardware::amd_navi1x

#endif  // AMD_NAVI1X_GRAPHICS_DEVICE
