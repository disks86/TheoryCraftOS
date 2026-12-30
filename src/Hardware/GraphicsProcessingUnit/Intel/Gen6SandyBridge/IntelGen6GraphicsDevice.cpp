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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6GraphicsDevice.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuKernelImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6SolKernel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

namespace hardware::intel_gen6 {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace st = intel_eu::shader_target;

namespace {

constexpr uint32_t kBpp = 4;   // B8G8R8A8, R8G8B8A8 and D32_FLOAT
// Colour images are X-tiled (9.7: X is a tiling of colour render targets, textures and the blitter): a tile holds 8 rows of 512 bytes, so
// the sampler and the render cache touch fewer pages than in a linear image, and the blitter reads it with its tiled bit alone. Y tiling
// would need BCS_SWCTRL for present()'s copy, a register load that the hardware turns into MI_NOOP in an unprivileged batch when the
// per-process GTT is off (10.3), so X is the tiling every configuration can copy. The CPU reads and writes the pixels through
// element_offset with the 9.6 swizzle of the GT.
constexpr TileMode kColorTiling = TileMode::X;
constexpr uint32_t kStagingDwords = 4096;   // one unit (a draw is below 700 dwords)

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
void write_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}

// 0xAARRGGBB as R8G8B8A8 bytes (the word 0xAABBGGRR) and back.
constexpr uint32_t swap_red_blue(uint32_t argb) { return (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16); }

// graphics::CompareOp (Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always) as 3D_Compare_Function (Always 0, Never 1,
// Less 2, ...): one more, modulo 8.
constexpr uint8_t compare_function(graphics::CompareOp op) { return static_cast<uint8_t>((static_cast<uint32_t>(op) + 1u) & 7u); }
// graphics::StencilOp (Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap) to 3D_Stencil_Operation.
constexpr uint8_t kStencilOps[8] = {state::x3d_stencil_operation::kKeep,    state::x3d_stencil_operation::kZero,
                                    state::x3d_stencil_operation::kReplace, state::x3d_stencil_operation::kIncrsat,
                                    state::x3d_stencil_operation::kDecrsat, state::x3d_stencil_operation::kInvert,
                                    state::x3d_stencil_operation::kIncr,    state::x3d_stencil_operation::kDecr};
constexpr uint8_t stencil_operation(graphics::StencilOp op) { return kStencilOps[static_cast<uint32_t>(op) & 7u]; }

namespace bf = state::x3d_color_buffer_blend_factor;
// graphics::BlendFactor (Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstColor, InvDstColor, DstAlpha, InvDstAlpha,
// SrcAlphaSaturate, ConstColor, InvConstColor, ConstAlpha, InvConstAlpha) as 3D_Color_Buffer_Blend_Factor.
constexpr uint8_t kBlendFactors[15] = {bf::kZero,     bf::kOne,         bf::kSrcColor,         bf::kInvSrcColor,  bf::kSrcAlpha,
                                       bf::kInvSrcAlpha, bf::kDstColor, bf::kInvDstColor,      bf::kDstAlpha,     bf::kInvDstAlpha,
                                       bf::kSrcAlphaSaturate, bf::kConstColor, bf::kInvConstColor, bf::kConstAlpha, bf::kInvConstAlpha};
uint8_t blend_factor(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return i < 15 ? kBlendFactors[i] : static_cast<uint8_t>(bf::kZero);
}
// graphics::BlendOp (Add, Subtract, ReverseSubtract, Min, Max) is numbered as 3D_Color_Buffer_Blend_Function.
uint8_t blend_function(graphics::BlendOp op) { return static_cast<uint32_t>(op) <= 4 ? static_cast<uint8_t>(op) : 0u; }

namespace tcm = state::texture_coordinate_mode;
uint8_t wrap_mode(graphics::AddressMode m) {
  switch (m) {
    case graphics::AddressMode::Repeat: return tcm::kWrap;
    case graphics::AddressMode::ClampToEdge: return tcm::kClamp;
    case graphics::AddressMode::MirrorRepeat: return tcm::kMirror;
    case graphics::AddressMode::ClampToBorder: return tcm::kClampBorder;
    case graphics::AddressMode::MirrorOnce: return tcm::kMirrorOnce;
  }
  return tcm::kWrap;
}

// A BLEND_STATE entry from the interface's blend state (custom, else `alpha_blend`'s source-over or none).
void blend_target(const graphics::BlendState& b, bool alpha_blend, BlendTarget* out) {
  *out = BlendTarget{};
  uint8_t mask = 0xF;
  if (b.custom) {
    mask = b.write_mask;
    if (b.enable) {
      out->blend = true;
      out->function = blend_function(b.color_op);
      out->source = blend_factor(b.src_color);
      out->destination = blend_factor(b.dst_color);
      out->alpha_function = blend_function(b.alpha_op);
      out->source_alpha = blend_factor(b.src_alpha);
      out->destination_alpha = blend_factor(b.dst_alpha);
      out->independent_alpha = b.alpha_op != b.color_op || b.src_alpha != b.src_color || b.dst_alpha != b.dst_color;
    }
  } else if (alpha_blend) {
    out->blend = true;
    out->source = out->source_alpha = bf::kSrcAlpha;
    out->destination = out->destination_alpha = bf::kInvSrcAlpha;
  }
  out->write_disable = static_cast<uint8_t>(~mask & 0xFu);
}

// How a graphics::VertexFormat is fetched (11.6). Every one is converted by the vertex fetcher itself: the 3-component 8- and 16-bit
// integer formats, which have no Surface Format with vertex input, are fetched as their 4-component counterparts with w forced to the
// integer 1 by the component control (EmulatedVertexFormat, VertexFixup::Integer3: the fourth component read belongs to the next
// element and is not stored), and B8G8R8X8 as B8G8R8A8 with w forced to 1.0. None needs a fix-up in the vertex kernel (the 10-10-10-2
// snorm, scaled and BGRA variants that would are not graphics::VertexFormat values). Reading the fourth component of the last element
// of a buffer goes past its end: the buffers keep kVertexSlack zero bytes there (IntelGen6GdBuffer).
struct AttributeFetch {
  uint16_t format;
  EmulatedVertexFormat emulated;
  bool w_one;
};
namespace f = format;
using Emu = EmulatedVertexFormat;
constexpr AttributeFetch kVertexFormats[graphics::kVertexFormatCount] = {
    {f::kR32Float, Emu::None, false},       {f::kR32g32Float, Emu::None, false},     {f::kR32g32b32Float, Emu::None, false},
    {f::kR32g32b32a32Float, Emu::None, false}, {f::kR8Unorm, Emu::None, false},       {f::kR8g8Unorm, Emu::None, false},
    {f::kR8g8b8Unorm, Emu::None, false},    {f::kR8g8b8a8Unorm, Emu::None, false},   {f::kR8Snorm, Emu::None, false},
    {f::kR8g8Snorm, Emu::None, false},      {f::kR8g8b8Snorm, Emu::None, false},     {f::kR8g8b8a8Snorm, Emu::None, false},
    {f::kR8Uint, Emu::None, false},         {f::kR8g8Uint, Emu::None, false},        {0, Emu::R8G8B8Uint, false},
    {f::kR8g8b8a8Uint, Emu::None, false},   {f::kR8Sint, Emu::None, false},          {f::kR8g8Sint, Emu::None, false},
    {0, Emu::R8G8B8Sint, false},            {f::kR8g8b8a8Sint, Emu::None, false},    {f::kR16Unorm, Emu::None, false},
    {f::kR16g16Unorm, Emu::None, false},    {f::kR16g16b16Unorm, Emu::None, false},  {f::kR16g16b16a16Unorm, Emu::None, false},
    {f::kR16Snorm, Emu::None, false},       {f::kR16g16Snorm, Emu::None, false},     {f::kR16g16b16Snorm, Emu::None, false},
    {f::kR16g16b16a16Snorm, Emu::None, false}, {f::kR16Uint, Emu::None, false},      {f::kR16g16Uint, Emu::None, false},
    {0, Emu::R16G16B16Uint, false},         {f::kR16g16b16a16Uint, Emu::None, false}, {f::kR16Sint, Emu::None, false},
    {f::kR16g16Sint, Emu::None, false},     {0, Emu::R16G16B16Sint, false},          {f::kR16g16b16a16Sint, Emu::None, false},
    {f::kR16Float, Emu::None, false},       {f::kR16g16Float, Emu::None, false},     {f::kR16g16b16Float, Emu::None, false},
    {f::kR16g16b16a16Float, Emu::None, false}, {f::kR32Uint, Emu::None, false},      {f::kR32g32Uint, Emu::None, false},
    {f::kR32g32b32Uint, Emu::None, false},  {f::kR32g32b32a32Uint, Emu::None, false}, {f::kR32Sint, Emu::None, false},
    {f::kR32g32Sint, Emu::None, false},     {f::kR32g32b32Sint, Emu::None, false},   {f::kR32g32b32a32Sint, Emu::None, false},
    {f::kB8g8r8a8Unorm, Emu::None, false},  {f::kR10g10b10a2Unorm, Emu::None, false}, {f::kR10g10b10a2Uint, Emu::None, false},
    {f::kR11g11b10Float, Emu::None, false}, {f::kB8g8r8a8Unorm, Emu::None, true},
};
// Zero bytes kept past the end of every buffer, which the vertex buffer state includes: the widest over-read is the fourth 16-bit
// component of an R16G16B16 integer element (2 bytes).
constexpr uint32_t kVertexSlack = 16;
// Hardware vertex buffer indices (11.6: 0 to 32): slot s of the interface is index s; each distinct (slot, step rate) of per-instance
// attributes gets one of kInstancedBase onwards; the instance-ID buffer is the last.
constexpr uint32_t kInstancedBase = kGdVertexBuffers;
constexpr uint32_t kIdBuffer = PipelineLimits::kVertexBuffers - 1;
static_assert(kInstancedBase + graphics::kMaxVertexAttributes <= kIdBuffer, "every per-instance attribute can have a buffer of its own");
// A per-instance step rate of 0 (every instance reads the first element): no instance number reaches it in a division.
constexpr uint32_t kConstantStepRate = 0xFFFFFFFFu;

// Queries (11.10). Each slot has a record of two runs of kQueryValues qwords (the value at the begin, then at the end): the eleven
// counters of `Counter` in its order, then the timestamp. An exclusion record has the same shape: every counter before and after a
// unit of work the queries must not count.
constexpr uint32_t kQueryValues = kCounterCount + 1;
constexpr uint32_t kTimestampValue = kCounterCount;
constexpr uint32_t kQueryRecordBytes = 2 * kQueryValues * 8;
constexpr uint32_t kExclusionRecords = 64;
constexpr uint64_t kQueryBufferBytes = uint64_t{graphics::kMaxOcclusionQueries + kExclusionRecords} * kQueryRecordBytes;
constexpr uint32_t value_of(Counter c) { return static_cast<uint32_t>(c); }
// The counters a PipelineStatistics query reads, in the order of graphics::PipelineStatistic (which is that of Counter).
constexpr Counter kStatistics[8] = {Counter::IaVertices, Counter::IaPrimitives,  Counter::VsInvocations, Counter::GsInvocations,
                                    Counter::GsPrimitives, Counter::ClInvocations, Counter::ClPrimitives, Counter::PsInvocations};
constexpr Counter kStreamOutput[2] = {Counter::SoPrimitivesWritten, Counter::SoPrimitiveStorageNeeded};
static_assert(value_of(Counter::PsInvocations) == 7 && value_of(Counter::PsDepth) == 8 && value_of(Counter::SoPrimitivesWritten) == 9,
              "the record layout follows Counter");

uint64_t read_le64(ConstByteView bytes, uint64_t at) { return uint64_t{read_le32(bytes, at)} | uint64_t{read_le32(bytes, at + 4)} << 32; }

// The element of `hive` that `object` is, or null: found by comparing interface addresses, so a foreign pointer is never cast.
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

const char* kClearFragment = "FRAG\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
// present() on the render ring: texture 0 sampled at the interpolated coordinate (the pixel centre's texel with a nearest sampler).
const char* kCopyFragment =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

// resolve_image (11.11): the four samples of the pixel at POSITION (its centre, x + 0.5) read from the single-sampled view of the
// interleaved surface and combined. Sample S of pixel X is at view column ((X & ~1) << 1) | ((S & 1) << 1) | (X & 1), which is
// 2 * floor(X / 2) + floor(X) + 2 (S & 1) since X & ~1 = 2 floor(X / 2) and X & 1 = floor(X) - 2 floor(X / 2); the same for rows with
// S & 2. CONST[0] = (1 / view width, 1 / view height, 2 / view width, 2 / view height), CONST[1].xy = minus the view's first column and
// row. The texel centre (column + 0.5) times 1 / size is the coordinate a nearest sampler reads that texel at. CONST[2] weighs the
// average, the per-channel minimum and maximum and sample 0 (ResolveMode: one of them 1, the others 0; a weight of 0 times a finite
// value adds nothing, so the chosen one comes out exactly).
const char* kResolveFragment =
    "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL CONST[0..2]\nDCL TEMP[0..6]\n"
    "IMM[0] FLT32 {0.5, 2.0, 0.25, 0.0}\n"
    "MUL TEMP[0].xy, IN[0].xyyy, IMM[0].xxxx\n"
    "FLR TEMP[0].xy, TEMP[0].xyyy\n"
    "FLR TEMP[1].xy, IN[0].xyyy\n"
    "MAD TEMP[0].xy, TEMP[0].xyyy, IMM[0].yyyy, TEMP[1].xyyy\n"
    "ADD TEMP[0].xy, TEMP[0].xyyy, IMM[0].xxxx\n"
    "ADD TEMP[0].xy, TEMP[0].xyyy, CONST[1].xyyy\n"
    "MUL TEMP[0].xy, TEMP[0].xyyy, CONST[0].xyyy\n"
    "ADD TEMP[1].xy, TEMP[0].xyyy, CONST[0].zwww\n"
    "TEX TEMP[2], TEMP[0], SAMP[0], 2D\n"
    "MOV TEMP[3].x, TEMP[1].xxxx\n"
    "MOV TEMP[3].y, TEMP[0].yyyy\n"
    "TEX TEMP[3], TEMP[3], SAMP[0], 2D\n"
    "ADD TEMP[4], TEMP[2], TEMP[3]\n"
    "MIN TEMP[5], TEMP[2], TEMP[3]\n"
    "MAX TEMP[6], TEMP[2], TEMP[3]\n"
    "MOV TEMP[3].x, TEMP[0].xxxx\n"
    "MOV TEMP[3].y, TEMP[1].yyyy\n"
    "TEX TEMP[3], TEMP[3], SAMP[0], 2D\n"
    "ADD TEMP[4], TEMP[4], TEMP[3]\n"
    "MIN TEMP[5], TEMP[5], TEMP[3]\n"
    "MAX TEMP[6], TEMP[6], TEMP[3]\n"
    "TEX TEMP[3], TEMP[1], SAMP[0], 2D\n"
    "ADD TEMP[4], TEMP[4], TEMP[3]\n"
    "MIN TEMP[5], TEMP[5], TEMP[3]\n"
    "MAX TEMP[6], TEMP[6], TEMP[3]\n"
    "MUL TEMP[4], TEMP[4], IMM[0].zzzz\n"
    "MUL TEMP[4], TEMP[4], CONST[2].xxxx\n"
    "MAD TEMP[4], TEMP[5], CONST[2].yyyy, TEMP[4]\n"
    "MAD TEMP[4], TEMP[6], CONST[2].zzzz, TEMP[4]\n"
    "MAD OUT[0], TEMP[2], CONST[2].wwww, TEMP[4]\n"
    "END\n";
// The resolve kernel's constants: three vec4 rows in two registers.
constexpr uint32_t kResolveConstantRegisters = 2;
// A resolve reads the source through a single-sampled view of at most the largest 2D surface (section 1) each way.
constexpr uint32_t kResolvePiece = PipelineLimits::kMax2dSize;

// copy_samples (11.11). Both kernels start from POSITION in the target view plus the view's origin (CONST[0].xy): P, a position of the
// destination plane's single-sampled memory. The common part decodes P into the pixel and the sample bits, X = ((P & A) >> B) | (P & 1)
// and S = (P >> 1) & C per axis, with (A, B, C) = (~3, 1, 1) for 4x (11.11: X = ((X' & ~3) >> 1) | (X' & 1), the sample's bit (X' & 2)
// >> 1) and (~0, 0, 0) for one sample (X = P, S = 0) in CONST[0].zw and CONST[2].z; kills the positions whose pixel is outside
// [CONST[1].xy, CONST[1].zw); adds the pixel shift CONST[2].xy (source - destination, modulo 2^32); and encodes the same sample of that
// pixel in the source's layout, ((X & ~1) << B') | (S << 1) | (X & 1) with B' = CONST[2].w (1 for a 4x source: a single-sampled
// destination, S = 0, reads sample 0). The result is moved to the texture view (plus CONST[3].xy, minus its origin) and sampled
// at its texel centre ((Q + 0.5) * CONST[4].xy, 1 / the view's size, nearest).
#define TCOS_GEN6_SAMPLE_COPY_HEADER                                                                                                   \
  "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL CONST[0..4]\nDCL TEMP[0..6]\n"          \
  "IMM[0] UINT32 {1, 4294967294, 2, 4}\nIMM[1] FLT32 {0.5, 1.0, -0.5, 0.0}\n"
#define TCOS_GEN6_SAMPLE_COPY_POSITION "F2U TEMP[0].xy, IN[0].xyyy\nUADD TEMP[0].xy, TEMP[0].xyyy, CONST[0].xyyy\n"
#define TCOS_GEN6_SAMPLE_COPY_BODY                                                                                                     \
  "AND TEMP[1].xy, TEMP[0].xyyy, CONST[0].zzzz\nUSHR TEMP[1].xy, TEMP[1].xyyy, CONST[0].wwww\n"                                       \
  "AND TEMP[2].xy, TEMP[0].xyyy, IMM[0].xxxx\nOR TEMP[1].xy, TEMP[1].xyyy, TEMP[2].xyyy\n"                                           \
  "USHR TEMP[3].xy, TEMP[0].xyyy, IMM[0].xxxx\nAND TEMP[3].xy, TEMP[3].xyyy, CONST[2].zzzz\n"                                        \
  "USGE TEMP[4].xy, TEMP[1].xyyy, CONST[1].xyyy\nUSLT TEMP[4].zw, TEMP[1].xxxy, CONST[1].xxzw\n"                                     \
  "AND TEMP[4].xy, TEMP[4].xyyy, TEMP[4].zwww\nAND TEMP[4].x, TEMP[4].xxxx, TEMP[4].yyyy\n"                                          \
  "AND TEMP[4].x, TEMP[4].xxxx, IMM[1].yyyy\nADD TEMP[4].x, TEMP[4].xxxx, IMM[1].zzzz\nKILL_IF TEMP[4].xxxx\n"                       \
  "UADD TEMP[1].xy, TEMP[1].xyyy, CONST[2].xyyy\n"                                                                                     \
  "AND TEMP[2].xy, TEMP[1].xyyy, IMM[0].yyyy\nSHL TEMP[2].xy, TEMP[2].xyyy, CONST[2].wwww\n"                                         \
  "SHL TEMP[3].xy, TEMP[3].xyyy, IMM[0].xxxx\nOR TEMP[2].xy, TEMP[2].xyyy, TEMP[3].xyyy\n"                                           \
  "AND TEMP[5].xy, TEMP[1].xyyy, IMM[0].xxxx\nOR TEMP[2].xy, TEMP[2].xyyy, TEMP[5].xyyy\n"
#define TCOS_GEN6_SAMPLE_COPY_FETCH                                                                                                    \
  "UADD TEMP[2].xy, TEMP[2].xyyy, CONST[3].xyyy\nU2F TEMP[2].xy, TEMP[2].xyyy\nADD TEMP[2].xy, TEMP[2].xyyy, IMM[1].xxxx\n"          \
  "MUL TEMP[2].xy, TEMP[2].xyyy, CONST[4].xyyy\nTEX OUT[0], TEMP[2], SAMP[0], 2D\nEND\n"
// Colour (the image's format) and depth (R32_FLOAT) planes: P and the source position are positions of the views themselves.
const char* kSampleCopyFragment = TCOS_GEN6_SAMPLE_COPY_HEADER TCOS_GEN6_SAMPLE_COPY_POSITION TCOS_GEN6_SAMPLE_COPY_BODY
    TCOS_GEN6_SAMPLE_COPY_FETCH;
// Stencil planes (R8_UNORM views, the byte as v / 255, written back exactly): the views are the Y-tiled views of the W-tiled planes, so
// P goes to the stencil position first, wx = ((x & ~0xB) >> 1) | ((y & 1) << 2) | (x & 1), wy = ((y & ~1) << 1) | ((x & 8) >> 2) |
// ((x & 2) >> 1), and the source position back to the view, x = ((wx & ~5) << 1) | ((wy & 2) << 2) | ((wy & 1) << 1) | (wx & 1),
// y = ((wy & ~3) >> 1) | ((wx & 4) >> 2) (11.11; stencil_view_to_w and w_to_stencil_view in IntelGen6Layout.hpp).
const char* kStencilCopyFragment = TCOS_GEN6_SAMPLE_COPY_HEADER "IMM[2] UINT32 {3, 8, 4294967290, 4294967292}\n"
    TCOS_GEN6_SAMPLE_COPY_POSITION
    "USHR TEMP[6].x, TEMP[0].xxxx, IMM[0].wwww\nSHL TEMP[6].x, TEMP[6].xxxx, IMM[2].xxxx\n"
    "USHR TEMP[5].x, TEMP[0].xxxx, IMM[0].zzzz\nAND TEMP[5].x, TEMP[5].xxxx, IMM[0].xxxx\nSHL TEMP[5].x, TEMP[5].xxxx, IMM[0].xxxx\n"
    "OR TEMP[6].x, TEMP[6].xxxx, TEMP[5].xxxx\n"
    "AND TEMP[5].x, TEMP[0].yyyy, IMM[0].xxxx\nSHL TEMP[5].x, TEMP[5].xxxx, IMM[0].zzzz\nOR TEMP[6].x, TEMP[6].xxxx, TEMP[5].xxxx\n"
    "AND TEMP[5].x, TEMP[0].xxxx, IMM[0].xxxx\nOR TEMP[6].x, TEMP[6].xxxx, TEMP[5].xxxx\n"
    "AND TEMP[6].y, TEMP[0].yyyy, IMM[0].yyyy\nSHL TEMP[6].y, TEMP[6].yyyy, IMM[0].xxxx\n"
    "AND TEMP[5].y, TEMP[0].xxxx, IMM[2].yyyy\nUSHR TEMP[5].y, TEMP[5].yyyy, IMM[0].zzzz\nOR TEMP[6].y, TEMP[6].yyyy, TEMP[5].yyyy\n"
    "AND TEMP[5].y, TEMP[0].xxxx, IMM[0].zzzz\nUSHR TEMP[5].y, TEMP[5].yyyy, IMM[0].xxxx\nOR TEMP[6].y, TEMP[6].yyyy, TEMP[5].yyyy\n"
    "MOV TEMP[0].xy, TEMP[6].xyyy\n"
    TCOS_GEN6_SAMPLE_COPY_BODY
    "AND TEMP[6].x, TEMP[2].xxxx, IMM[2].zzzz\nSHL TEMP[6].x, TEMP[6].xxxx, IMM[0].xxxx\n"
    "AND TEMP[5].x, TEMP[2].yyyy, IMM[0].zzzz\nSHL TEMP[5].x, TEMP[5].xxxx, IMM[0].zzzz\nOR TEMP[6].x, TEMP[6].xxxx, TEMP[5].xxxx\n"
    "AND TEMP[5].x, TEMP[2].yyyy, IMM[0].xxxx\nSHL TEMP[5].x, TEMP[5].xxxx, IMM[0].xxxx\nOR TEMP[6].x, TEMP[6].xxxx, TEMP[5].xxxx\n"
    "AND TEMP[5].x, TEMP[2].xxxx, IMM[0].xxxx\nOR TEMP[6].x, TEMP[6].xxxx, TEMP[5].xxxx\n"
    "AND TEMP[6].y, TEMP[2].yyyy, IMM[2].wwww\nUSHR TEMP[6].y, TEMP[6].yyyy, IMM[0].xxxx\n"
    "AND TEMP[5].y, TEMP[2].xxxx, IMM[0].wwww\nUSHR TEMP[5].y, TEMP[5].yyyy, IMM[0].zzzz\nOR TEMP[6].y, TEMP[6].yyyy, TEMP[5].yyyy\n"
    "MOV TEMP[2].xy, TEMP[6].xyyy\n"
    TCOS_GEN6_SAMPLE_COPY_FETCH;
#undef TCOS_GEN6_SAMPLE_COPY_HEADER
#undef TCOS_GEN6_SAMPLE_COPY_POSITION
#undef TCOS_GEN6_SAMPLE_COPY_BODY
#undef TCOS_GEN6_SAMPLE_COPY_FETCH
// The constant rows of both kernels: five vec4 rows in three registers.
constexpr uint32_t kSampleCopyConstantRegisters = 3;
// A sample copy draws pieces of at most this many view elements each way, a multiple of every tile's width and height in elements, so
// that the texture view a piece reads (its source rectangle, rounded to its tiles) stays within the largest 2D surface (section 1).
constexpr uint32_t kSampleCopyPiece = PipelineLimits::kMax2dSize / 2u;
static_assert(kSampleCopyPiece % 512u == 0, "pieces start at tile corners of every plane");

// [lo, hi) of view elements or pixels along one axis.
struct Span {
  uint32_t lo = 0, hi = 0;
};
// The single-sampled positions that hold every sample of pixels [lo, hi) (4x: the 4-wide groups of their pixel pairs, 11.11), and the
// pixels that positions [lo, hi) hold: each a cover of the other, never smaller.
Span positions_of_pixels(Span p, bool interleaved) {
  return interleaved ? Span{(p.lo & ~1u) << 1, (((p.hi - 1u) & ~1u) << 1) + 4u} : p;
}
Span pixels_of_positions(Span v, bool interleaved) { return interleaved ? Span{(v.lo >> 2) << 1, (((v.hi - 1u) >> 2) << 1) + 2u} : v; }
// The Y-tiled view of a W-tiled stencil plane against the plane: an 8 x 4 block of stencil pixels is a 16 x 2 block of the view (11.11).
Span view_of_stencil(Span w, bool columns) {
  const uint32_t a = columns ? 3u : 2u, b = columns ? 4u : 1u;
  return Span{(w.lo >> a) << b, (((w.hi - 1u) >> a) + 1u) << b};
}
Span stencil_of_view(Span v, bool columns) {
  const uint32_t a = columns ? 4u : 1u, b = columns ? 3u : 2u;
  return Span{(v.lo >> a) << b, (((v.hi - 1u) >> a) + 1u) << b};
}
// The view elements of a plane that hold every sample of pixels `p` along one axis, and the pixels view elements `v` hold.
Span plane_view(Span p, bool interleaved, bool stencil, bool columns) {
  const Span v = positions_of_pixels(p, interleaved);
  return stencil ? view_of_stencil(v, columns) : v;
}
Span plane_pixels(Span v, bool interleaved, bool stencil, bool columns) {
  return pixels_of_positions(stencil ? stencil_of_view(v, columns) : v, interleaved);
}
Span intersect(Span a, Span b) { return Span{a.lo > b.lo ? a.lo : b.lo, a.hi < b.hi ? a.hi : b.hi}; }
bool empty(Span a) { return a.lo >= a.hi; }
// A tile's width and height in elements of `bytes` each (9.7: X 512 bytes x 8 rows, Y 128 bytes x 32 rows).
uint32_t tile_columns(TileMode t, uint32_t bytes) { return (t == TileMode::X ? 512u : 128u) / bytes; }
uint32_t tile_rows(TileMode t) { return t == TileMode::X ? 8u : 32u; }
// A single-sampled 2D view of `width` x `height` elements of a plane's memory from element (x, y), a tile corner, at the plane's pitch:
// its layout (the size what the memory holds from there) and address. False when the rectangle is not inside the memory.
bool plane_view_layout(const GdPlaneMemory& m, uint32_t x, uint32_t y, uint32_t width, uint32_t height, SurfaceLayout* out, uint64_t* address) {
  if ((m.tiling != TileMode::X && m.tiling != TileMode::Y) || m.bytes_per_element == 0 || m.bytes_per_element > 16 || width == 0 || height == 0)
      [[unlikely]]
    return false;
  const uint32_t tc = tile_columns(m.tiling, m.bytes_per_element), tr = tile_rows(m.tiling);
  if (x % tc != 0 || y % tr != 0 || (uint64_t{x} + width) * m.bytes_per_element > m.pitch) [[unlikely]] return false;
  SurfaceDesc d;
  d.dim = SurfaceDim::D2;
  d.usage = SurfaceUsage::Color;
  d.format = m.format;
  d.tiling = m.tiling;
  d.width = width;
  d.height = height;
  SurfaceLayout v;
  if (compute_layout(d, &v) != LayoutError::Ok || v.bytes_per_block != m.bytes_per_element || v.row_pitch > m.pitch) [[unlikely]] return false;
  // The view's first tile, and the bytes from it to the end of its last: whole tile rows but the last, which ends at its last tile.
  const uint64_t offset = uint64_t{y / tr} * tr * m.pitch + uint64_t{x / tc} * 4096u;
  const uint64_t tile_rows_used = (uint64_t{height} + tr - 1u) / tr, tiles_across = (uint64_t{width} + tc - 1u) / tc;
  const uint64_t needed = (tile_rows_used - 1u) * tr * m.pitch + tiles_across * 4096u;
  if (offset >= m.size || needed > m.size - offset) [[unlikely]] return false;
  v.row_pitch = m.pitch;
  v.size = m.size - offset;
  *out = v;
  *address = m.address + offset;
  return true;
}

// A kernel's code copied into GPU memory with the instruction prefetch padding past its end (ExecutionUnitIsa.md section 16).
MemStatus place_kernel(IIntelGen6RenderEngine& engine, const gpu::ShaderBinary& binary, Gen6GpuBuffer* out) {
  const uint64_t bytes = binary.code.size() + binary.metadata.target[st::kPrefetchPadding];
  const MemStatus status = engine.allocate(bytes, out);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (!out->view().first(binary.code.size()).copy_from(binary.code.view())) [[unlikely]] {
    engine.release(out);
    return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

// A kernel built by the unit (8-byte units) copied into GPU memory with the same prefetch padding.
MemStatus place_code(IIntelGen6RenderEngine& engine, ArrayView<const uint64_t> code, Gen6GpuBuffer* out) {
  const uint64_t bytes = code.size_bytes();
  const MemStatus status = engine.allocate(bytes + intel_eu::kInstructionPrefetchBytes, out);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  ArrayView<uint64_t> words;
  if (!out->view().first(bytes).try_cast<uint64_t>(&words) || !words.copy_from(code)) [[unlikely]] {
    engine.release(out);
    return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not recorded", "bad pass",    "bad draw", "state refused", "texture refused",
                                           "out of memory", "batch failed", "unsupported command", "bad query"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources ---------------------------------------------------------------------------------------------------------------------------

class IntelGen6GdBuffer final : public graphics::IBuffer {
 public:
  IntelGen6GdBuffer(IIntelGen6RenderEngine& engine, uint64_t size, uint32_t usage) : engine_(engine), size_(size), usage_(usage) {}
  ~IntelGen6GdBuffer() { engine_.release(&memory_); }
  [[nodiscard]] bool init() {
    if (engine_.allocate(size_ + kVertexSlack, &memory_) != MemStatus::Ok) [[unlikely]] return false;
    memory_.view().subview(size_, kVertexSlack).fill(0);   // (what an over-reading vertex fetch sees past the end)
    return true;
  }
  uint64_t size() const override { return size_; }
  // The bytes the vertex fetcher may read from `offset` on: the buffer and its zero slack.
  uint64_t fetch_size(uint64_t offset) const { return size_ + kVertexSlack - offset; }
  // The memory the GPU reads (9.4: coherent through the LLC; submit() waits for every batch, so none is running).
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override {}
  uint64_t address() const { return memory_.gpu; }
  uint32_t usage() const { return usage_; }

 private:
  IIntelGen6RenderEngine& engine_;
  uint64_t size_;
  uint32_t usage_;
  Gen6GpuBuffer memory_;
};

class IntelGen6GdImage final : public graphics::IImage {
 public:
  IntelGen6GdImage(IIntelGen6RenderEngine& engine, const graphics::ImageDesc& desc) : engine_(engine), desc_(desc), swizzling_(engine.swizzling()) {}
  ~IntelGen6GdImage() {
    engine_.release(&memory_);
    engine_.release(&hiz_);
    engine_.release(&stencil_);
  }

  // Lays the image out (9.8) and allocates it. False for a format, size or use the device does not take, or without memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    // One sample, or 4x (9.8: the only multisampling of this generation; the centre pattern is kFeature2SamplePositions', not offered).
    if ((desc_.samples != 1 && desc_.samples != 4) || desc_.centre_samples) [[unlikely]] return false;
    if (desc_.kind != graphics::TextureKind::Texture2D) return desc_.samples == 1 && init_layered();
    if (desc_.layers != 1) [[unlikely]] return false;
    // A stencil plane goes with a depth image only (ImageDesc::stencil).
    if (desc_.stencil && desc_.format != Format::D32Float) [[unlikely]] return false;
    constexpr uint32_t kTaken = graphics::kImageColorAttachment | graphics::kImageDepthAttachment | graphics::kImagePresent | graphics::kImageSampled;
    const uint32_t usage = desc_.usage;
    if (usage == 0 || (usage & ~kTaken) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxLevels) [[unlikely]]
      return false;
    // A multisampled image is a colour or depth attachment alone, of one level (ImageDesc::samples; 9.8: 2D, tiled, single-level, never
    // scanout): it is drawn into and resolved, never sampled, presented or read by the CPU.
    if (desc_.samples == 4 && ((usage != graphics::kImageColorAttachment && usage != graphics::kImageDepthAttachment) || desc_.mip_levels != 1))
        [[unlikely]]
      return false;
    SurfaceDesc s;
    s.dim = SurfaceDim::D2;
    s.width = w;
    s.height = h;
    s.levels = desc_.mip_levels;
    s.samples = desc_.samples;   // (the HiZ and stencil layouts below are copies: interleaved with the depth buffer)
    if (desc_.format == Format::D32Float) {
      // A depth buffer, Y-tiled (9.7: depth is Y only), one level, with its HiZ buffer (11.7). With kImageSampled also a texture: the
      // sampler reads the same memory as R32_FLOAT after a depth resolve (DeviceLimits::sampled_depth).
      constexpr uint32_t kSampledDepth = graphics::kImageDepthAttachment | graphics::kImageSampled;
      if ((usage != graphics::kImageDepthAttachment && usage != kSampledDepth) || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      s.usage = SurfaceUsage::Depth;
      s.depth_format = DepthFormat::D32Float;
      s.tiling = TileMode::Y;
      SurfaceDesc z = s;
      z.usage = SurfaceUsage::HiZ;
      z.tiling = TileMode::HiZ;
      if (compute_layout(z, &hiz_layout_) != LayoutError::Ok || !tracker_.init(1, 1)) [[unlikely]] return false;
      if (engine_.allocate(hiz_layout_.size, &hiz_) != MemStatus::Ok) [[unlikely]] return false;
      if (desc_.stencil) {
        // The stencil plane: a separate R8 buffer, W-tiled in the gen6 stencil/HiZ layout (9.8, 11.7), bound with the depth buffer.
        SurfaceDesc st = s;
        st.usage = SurfaceUsage::Stencil;
        st.tiling = TileMode::W;
        if (compute_layout(st, &stencil_layout_) != LayoutError::Ok) [[unlikely]] return false;
        if (engine_.allocate(stencil_layout_.size, &stencil_) != MemStatus::Ok) [[unlikely]] return false;
        stencil_.view().fill(0);
      }
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & graphics::kImageDepthAttachment) != 0) [[unlikely]] return false;
      // The display scans out B8G8R8A8 and the blitter copies bytes: an R8G8B8A8 image cannot be presented.
      if ((usage & graphics::kImagePresent) != 0 && desc_.format != Format::B8G8R8A8Unorm) [[unlikely]] return false;
      rgba_ = desc_.format == Format::R8G8B8A8Unorm;
      s.usage = SurfaceUsage::Color;
      s.format = rgba_ ? format::kR8g8b8a8Unorm : format::kB8g8r8a8Unorm;
      s.tiling = kColorTiling;
    } else {
      return false;
    }
    if (compute_layout(s, &layout_) != LayoutError::Ok) [[unlikely]] return false;
    return engine_.allocate(layout_.size, &memory_) == MemStatus::Ok;
  }

  // The texture kinds (kFeatureTextureKinds; 9.8): a volume of `layers` slices in the gen4 3D layout (at most 2048 each way), an array
  // of `layers` layers (at most 256, the interface's limit, below the 512 of section 1) or a cube of six square faces (+X, -X, +Y, -Y,
  // +Z, -Z as layers 0 to 5), both in the gen4 2D layout with the layers QPitch apart. Each is sampled only, has one level and is
  // X-tiled like the 2D colour images. False for anything else.
  [[nodiscard]] bool init_layered() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (desc_.usage != graphics::kImageSampled || desc_.mip_levels != 1 || desc_.stencil) [[unlikely]] return false;
    if (desc_.format != Format::B8G8R8A8Unorm && desc_.format != Format::R8G8B8A8Unorm) [[unlikely]] return false;
    SurfaceDesc s;
    s.usage = SurfaceUsage::Color;
    s.tiling = kColorTiling;
    s.width = w;
    s.height = h;
    switch (desc_.kind) {
      case graphics::TextureKind::Texture3D:
        if (desc_.layers == 0 || desc_.layers > PipelineLimits::kMax3dSize || w > PipelineLimits::kMax3dSize || h > PipelineLimits::kMax3dSize)
            [[unlikely]]
          return false;
        s.dim = SurfaceDim::D3;
        s.depth = desc_.layers;
        break;
      case graphics::TextureKind::Texture2DArray:
        if (desc_.layers == 0 || desc_.layers > graphics::kMaxTextureLayers) [[unlikely]] return false;
        s.dim = SurfaceDim::D2;
        s.layers = desc_.layers;
        break;
      case graphics::TextureKind::TextureCube:
        if (w != h) [[unlikely]] return false;
        s.dim = SurfaceDim::Cube;
        break;
      default: [[unlikely]] return false;   // cube arrays (kFeature2MipmappedLayers) and the multisampled kinds are not images
    }
    layers_ = graphics::image_layer_count(desc_.kind, desc_.layers);
    rgba_ = desc_.format == Format::R8G8B8A8Unorm;
    s.format = rgba_ ? format::kR8g8b8a8Unorm : format::kB8g8r8a8Unorm;
    if (compute_layout(s, &layout_) != LayoutError::Ok) [[unlikely]] return false;
    return engine_.allocate(layout_.size, &memory_) == MemStatus::Ok;
  }

  graphics::Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return desc_.mip_levels; }
  uint32_t layer_count() const override { return layers_; }

  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  // A layer of an array, a face of a cube or a slice of a volume (layer 0 of a 2D image), each a 2D image of the extent.
  bool write_layer_pixels(uint32_t layer, ArrayView<const uint32_t> pixels) override {
    if (depth_ || layer >= layers_) [[unlikely]] return false;
    if (pixels.size() != uint64_t{desc_.extent.width} * desc_.extent.height) [[unlikely]] return false;
    return write_rows(0, layer, 0, 0, desc_.extent.width, desc_.extent.height, pixels, desc_.extent.width);
  }
  bool read_layer_pixels(uint32_t layer, ArrayView<uint32_t> out) override {
    if (depth_ || layer >= layers_) [[unlikely]] return false;
    return read_rows(0, layer, out);
  }
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override {
    if (depth_ || area.width == 0 || area.height == 0 || area.x < 0 || area.y < 0 || pitch < area.width) [[unlikely]] return false;
    const uint64_t x = static_cast<uint64_t>(area.x), y = static_cast<uint64_t>(area.y);
    if (x + area.width > desc_.extent.width || y + area.height > desc_.extent.height) [[unlikely]] return false;
    if (pixels.size() < uint64_t{pitch} * (area.height - 1) + area.width) [[unlikely]] return false;
    return write_rows(0, 0, static_cast<uint32_t>(x), static_cast<uint32_t>(y), area.width, area.height, pixels, pitch);
  }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (pixels.size() != uint64_t{w} * h) [[unlikely]] return false;
    return write_rows(level, 0, 0, 0, w, h, pixels, w);
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (out.size() < uint64_t{w} * h) [[unlikely]] return false;
    return read_rows(level, 0, out);
  }
  // Two colour images of the same format, kept the same way (linear, one sample): a 3D copy leaves the texels as a CPU copy would.
  bool copies_from(const graphics::IImage& source) const override {
    const IntelGen6GdImage* s = hive_ ? owned(*hive_, &source) : nullptr;   // (an image of another device: no)
    return s != nullptr && s != this && !depth_ && !s->depth_ && s->desc_.format == desc_.format && s->desc_.samples == 1 && desc_.samples == 1 &&
           desc_.kind == graphics::TextureKind::Texture2D && s->desc_.kind == graphics::TextureKind::Texture2D;
  }
  bool generate_mipmaps() override {
    if (depth_ || desc_.mip_levels < 2) return false;
    List<uint32_t> upper(engine_allocator()), lower(engine_allocator());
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

  void set_allocator(allocators::IAllocator* allocator) { allocator_ = allocator; }
  void set_hive(const Hive<IntelGen6GdImage>* hive) { hive_ = hive; }
  bool depth() const { return depth_; }
  bool rgba() const { return rgba_; }
  uint32_t samples() const { return desc_.samples; }
  graphics::TextureKind kind() const { return desc_.kind; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t address() const { return memory_.gpu; }
  uint64_t hiz_address() const { return hiz_.gpu; }
  bool has_stencil() const { return stencil_.gpu != 0; }
  uint64_t stencil_address() const { return stencil_.gpu; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& hiz_layout() const { return hiz_layout_; }
  const SurfaceLayout& stencil_layout() const { return stencil_layout_; }
  HizTracker& tracker() { return tracker_; }
  float clear_value = 1.0f;   // 3DSTATE_CLEAR_PARAMS of the last HiZ clear (11.7)

 private:
  allocators::IAllocator& engine_allocator() { return *allocator_; }
  // Level `level`, layer `layer` (a 3D slice), whole (read_rows: mip_extent() of the extent into `out`) or a rectangle (write_rows).
  [[nodiscard]] bool read_rows(uint32_t level, uint32_t layer, ArrayView<uint32_t> out) {
    if (desc_.samples != 1) [[unlikely]] return false;   // (a multisampled image is resolved, not read)
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (out.size() < uint64_t{w} * h) [[unlikely]] return false;
    const ConstByteView bytes(memory_.view());
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint64_t at = 0;
        if (!element_offset(layout_, level, layer, x, y, swizzling_, &at) || at + kBpp > bytes.size()) [[unlikely]] return false;
        const uint32_t v = read_le32(bytes, at);
        out[uint64_t{y} * w + x] = rgba_ ? swap_red_blue(v) : v;
      }
    return true;
  }
  [[nodiscard]] bool write_rows(uint32_t level, uint32_t layer, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels,
                                uint32_t pitch) {
    if (desc_.samples != 1) [[unlikely]] return false;   // (nor written)
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint64_t at = 0;
        if (!element_offset(layout_, level, layer, x0 + x, y0 + y, swizzling_, &at) || at + kBpp > bytes.size()) [[unlikely]] return false;
        const uint32_t v = pixels[uint64_t{y} * pitch + x];
        write_le32(bytes, at, rgba_ ? swap_red_blue(v) : v);
      }
    return true;
  }

  IIntelGen6RenderEngine& engine_;
  allocators::IAllocator* allocator_ = nullptr;
  const Hive<IntelGen6GdImage>* hive_ = nullptr;   // the device's images (copies_from)
  graphics::ImageDesc desc_;
  bool depth_ = false, rgba_ = false;
  bool swizzling_;        // 9.6: the CPU applies the bit-6 swizzle to the X-tiled pixels (the GT's setting when the image was made)
  uint32_t layers_ = 1;   // graphics::image_layer_count: 6 for a cube
  SurfaceLayout layout_;
  SurfaceLayout hiz_layout_;
  SurfaceLayout stencil_layout_;
  Gen6GpuBuffer memory_;
  Gen6GpuBuffer hiz_;
  Gen6GpuBuffer stencil_;   // the stencil plane (ImageDesc::stencil), else empty
  HizTracker tracker_;
};

class IntelGen6GdShaderModule final : public graphics::IShaderModule {
 public:
  IntelGen6GdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), binary(allocator), text(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }
  StringView source() const { return StringView(text.view().data(), text.view().size()); }

  graphics::ShaderStage stage_;
  bool tgsi_gl = false;      // flat varyings take the last vertex
  gpu::ShaderBinary binary;  // the kernel and its metadata (a fragment kernel for one render target)
  List<char> text;           // the TGSI text: a pipeline of several colour targets compiles the fragment kernel again for them
  graphics::TextureKind sampler_kind[kGdTextureUnits] = {};   // what each SAMP[u] samples (its DCL SVIEW target; kFeatureTextureKinds)
};

class IntelGen6GdPipeline final : public graphics::IPipeline {
 public:
  explicit IntelGen6GdPipeline(IIntelGen6RenderEngine& engine) : engine_(engine) {}
  ~IntelGen6GdPipeline() {
    for (Gen6GpuBuffer& k : so_kernels) engine_.release(&k);
    engine_.release(&vs_kernel);
    engine_.release(&ps_kernel);
    engine_.release(&vs_scratch);
    engine_.release(&ps_scratch);
  }
  uint32_t constant_bytes() const override {
    const uint32_t r = link.vs.constant_registers > link.ps.constant_registers ? link.vs.constant_registers : link.ps.constant_registers;
    return r * 32u;
  }

  IIntelGen6RenderEngine& engine_;
  graphics::GraphicsPipelineDesc desc;
  Gen6Link link;
  Gen6GpuBuffer vs_kernel, ps_kernel, vs_scratch, ps_scratch;
  VertexElement elements[PipelineLimits::kVertexElements];
  uint32_t element_count = 0;
  uint32_t slots = 0;                   // bit n: vertex buffer n is read per vertex
  // The per-instance buffers (hardware index kInstancedBase + i): the slot each reads and its step rate as the API gives it.
  struct Instanced {
    uint8_t slot = 0;
    uint32_t step_rate = 1;
  } instanced[graphics::kMaxVertexAttributes];
  uint32_t instanced_count = 0;
  uint32_t sgv_element = st::kNone;     // the element carrying the vertex and instance IDs
  bool reads_instance_id = false;
  BlendTarget blend[kGdColorTargets];   // per colour target (11.4 item 5: BLEND_STATE has one entry per render target)
  graphics::TextureKind sampler_kind[kGdTextureUnits] = {};   // the fragment module's (it may be destroyed before the pipeline)
  uint32_t targets = 1;                  // colour outputs of the fragment shader (GraphicsPipelineDesc::color_target_count)
  float blend_constant[4] = {0, 0, 0, 0};
  DepthStencilDesc depth;
  uint8_t stencil_reference = 0;   // COLOR_CALC_STATE (both faces: separate back-face stencil is not offered)
  CullMode cull = CullMode::None;
  bool front_ccw = true;
  ProvokingVertex provoking = ProvokingVertex::First;
  // Stream output (kFeatureStreamOutput, 11.8): the driver's geometry kernels for points, lines and triangles (IntelGen6SolKernel),
  // one SO varying per StreamOutputEntry (binding table entry e of the GS is entry e), the buffers the entries name and their strides.
  uint32_t so_count = 0;
  Gen6GpuBuffer so_kernels[3];
  SolKernelFacts so_facts[3];
  SoVarying so_varyings[graphics::kMaxStreamOutputEntries];
  uint32_t so_used = 0;                                   // bit b: buffer b receives entries
  uint32_t so_stride[graphics::kMaxStreamOutputBuffers] = {};
  bool rasterize = true;                                  // rasterized_stream 0 (else -1: nothing is drawn)
};

// The state of a replay.
struct IntelGen6GraphicsDevice::PassState {
  bool in_pass = false;
  IntelGen6GdImage* color = nullptr;   // target 0 (colors[0])
  IntelGen6GdImage* colors[kGdColorTargets] = {};
  uint32_t color_count = 0;
  IntelGen6GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t samples = 1;   // of every attachment of the pass (1 or 4)
  const IntelGen6GdPipeline* pipeline = nullptr;
  struct Binding {
    IntelGen6GdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  Binding index;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint32_t constants[kGdPushConstantBytes / 4] = {};
  struct Texture {
    IntelGen6GdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  // Stream output targets (bind_stream_output): the bound range [base, base + size) of the buffer and the bytes written into it from
  // base; `closed` once a primitive did not fit (nothing after it is written, IGraphicsDevice.hpp).
  struct StreamTarget {
    IntelGen6GdBuffer* buffer = nullptr;
    uint64_t base = 0, size = 0, written = 0;
    bool closed = false;
  } so[graphics::kMaxStreamOutputBuffers];
  // The draw's stream output (draw()): the buffers' unwritten parts as SO buffers, the maximum index of SVBI 0, vertices per primitive.
  SoBuffer so_buffers[graphics::kMaxStreamOutputBuffers];
  uint32_t so_max_index = 0, so_vertices = 0;
  // The draw being built.
  const RecordedCommand* command = nullptr;
  bool indexed = false;
  uint32_t topology_value = 0, count = 0;
  VertexBuffer buffers[PipelineLimits::kVertexBuffers];
  uint32_t buffer_count = 0;
  VertexElement elements[PipelineLimits::kVertexElements];   // the pipeline's, the instance ID taken from the ID buffer when needed
  SamplerDesc samplers[kGdTextureUnits];
  // Queries.
  struct Query {
    uint8_t kind = 0;    // graphics::QueryKind
    uint8_t state = 0;   // 0 not begun, 1 open, 2 ended
    uint32_t exclusions_begin = 0, exclusions_end = 0;   // the exclusion records made before the begin and before the end
  } queries[graphics::kMaxOcclusionQueries];
  uint16_t open[graphics::kMaxOcclusionQueries] = {};   // the open slots in the order they were begun
  uint32_t open_count = 0;
  uint16_t timestamps[graphics::kMaxOcclusionQueries] = {};   // the timestamp slots in the order they ended
  uint32_t timestamp_count = 0;
};

// --- Device ------------------------------------------------------------------------------------------------------------------------------

IntelGen6GraphicsDevice::IntelGen6GraphicsDevice(allocators::IAllocator& allocator, IIntelGen6RenderEngine& engine, const GdLimits& limits)
    : allocator_(allocator),
      engine_(engine),
      limits_(limits),
      excluded_(allocator),
      clear_binary_(allocator),
      copy_binary_(allocator),
      resolve_binary_(allocator),
      sample_copy_binary_(allocator),
      stencil_copy_binary_(allocator),
      staging_(allocator),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recorders_(allocator) {}

IntelGen6GraphicsDevice::~IntelGen6GraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  engine_.release(&queries_);
  engine_.release(&ids_);
  engine_.release(&stencil_copy_kernel_);
  engine_.release(&sample_copy_kernel_);
  engine_.release(&resolve_kernel_);
  engine_.release(&copy_kernel_);
  engine_.release(&clear_kernel_);
  engine_.release(&blit_);
  engine_.release(&scratch_);
  engine_.release(&state_);
  engine_.release(&commands_);
}

MemStatus IntelGen6GraphicsDevice::initialize() {
  if (ready_) return MemStatus::Ok;
  if (!engine_.usable()) [[unlikely]] return MemStatus::NotReady;
  const GdLimits& l = limits_;
  constexpr uint32_t kPage = 4096;
  if (l.command_bytes < 2 * kPage || l.command_bytes > kCommandBufferMaxBytes || l.command_bytes % kPage != 0 || l.state_bytes < 2 * kPage ||
      l.state_bytes > kStateBufferMaxBytes || l.state_bytes % kPage != 0) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus status = engine_.allocate(l.command_bytes, &commands_);
  if (status == MemStatus::Ok) status = engine_.allocate(l.state_bytes, &state_);
  if (status == MemStatus::Ok) status = engine_.allocate(kPage, &scratch_);
  if (status == MemStatus::Ok) status = engine_.allocate(kPage, &blit_);
  if (status == MemStatus::Ok && !staging_.resize(kStagingDwords)) [[unlikely]] status = MemStatus::OutOfMemory;
  if (status == MemStatus::Ok) {
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(kClearFragment);
    Gen6PixelKernel facts;
    if (compile_gen6_shader(allocator_, source, clear_binary_) != gpu::ShaderError::None ||
        read_gen6_pixel_kernel(clear_binary_.metadata, &facts) != Gen6LinkError::None) [[unlikely]]
      status = MemStatus::Invalid;
  }
  if (status == MemStatus::Ok) status = place_kernel(engine_, clear_binary_, &clear_kernel_);
  if (status == MemStatus::Ok) {
    // The copy kernel of present() on the render ring: one interpolated input, texture 0 with sampler 0.
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(kCopyFragment);
    Gen6PixelKernel facts;
    if (compile_gen6_shader(allocator_, source, copy_binary_) != gpu::ShaderError::None ||
        read_gen6_pixel_kernel(copy_binary_.metadata, &facts) != Gen6LinkError::None || facts.setup_inputs != 1 || facts.samplers != 1 ||
        facts.texture_base + 1u > kMaxBindingTableEntries) [[unlikely]]
      status = MemStatus::Invalid;
  }
  if (status == MemStatus::Ok) status = place_kernel(engine_, copy_binary_, &copy_kernel_);
  if (status == MemStatus::Ok) {
    // The resolve kernel: no setup input (the position comes from the payload), texture 0 with sampler 0, three constant rows.
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(kResolveFragment);
    Gen6PixelKernel facts;
    if (compile_gen6_shader(allocator_, source, resolve_binary_) != gpu::ShaderError::None ||
        read_gen6_pixel_kernel(resolve_binary_.metadata, &facts) != Gen6LinkError::None || facts.setup_inputs != 0 || facts.samplers != 1 ||
        facts.texture_base + 1u > kMaxBindingTableEntries || facts.constant_registers != kResolveConstantRegisters) [[unlikely]]
      status = MemStatus::Invalid;
  }
  if (status == MemStatus::Ok) status = place_kernel(engine_, resolve_binary_, &resolve_kernel_);
  // The two sample copy kernels: no setup input, texture 0 with sampler 0, three constant registers, positions killed.
  const auto compile_copy = [&](const char* text, gpu::ShaderBinary& binary, Gen6GpuBuffer* kernel) {
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(text);
    Gen6PixelKernel facts;
    if (compile_gen6_shader(allocator_, source, binary) != gpu::ShaderError::None ||
        read_gen6_pixel_kernel(binary.metadata, &facts) != Gen6LinkError::None || facts.setup_inputs != 0 || facts.samplers != 1 ||
        facts.texture_base + 1u > kMaxBindingTableEntries || facts.constant_registers != kSampleCopyConstantRegisters || !facts.kills) [[unlikely]]
      return MemStatus::Invalid;
    return place_kernel(engine_, binary, kernel);
  };
  if (status == MemStatus::Ok) status = compile_copy(kSampleCopyFragment, sample_copy_binary_, &sample_copy_kernel_);
  if (status == MemStatus::Ok) status = compile_copy(kStencilCopyFragment, stencil_copy_binary_, &stencil_copy_kernel_);
  if (status != MemStatus::Ok) [[unlikely]] {
    engine_.release(&stencil_copy_kernel_);
    engine_.release(&sample_copy_kernel_);
    engine_.release(&resolve_kernel_);
    engine_.release(&copy_kernel_);
    engine_.release(&clear_kernel_);
    engine_.release(&blit_);
    engine_.release(&scratch_);
    engine_.release(&state_);
    engine_.release(&commands_);
    return status;
  }
  ready_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6GraphicsDevice::set_present_surface(const GdPresentSurface& surface) {
  if (surface.width == 0 || surface.height == 0 || surface.width > bltreg::kChunk || surface.height > bltreg::kChunk) [[unlikely]]
    return MemStatus::BadArgument;
  if (surface.tiling == BltTiling::Y || uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp) [[unlikely]] return MemStatus::BadArgument;
  BltOperands o;
  o.destination.address = surface.address;
  o.destination.pitch = static_cast<int32_t>(surface.pitch);
  o.destination.tiling = surface.tiling;
  o.source.address = 0;
  o.source.pitch = static_cast<int32_t>(surface.width * kBpp);
  o.rect = BltRect{0, 0, static_cast<int32_t>(surface.width), static_cast<int32_t>(surface.height)};
  if (surface.pitch > static_cast<uint32_t>(surface.tiling == BltTiling::Linear ? bltreg::kLinearPitchMax : bltreg::kTiledPitchMax) ||
      blt_check(BltCommand::XySrcCopyBlt, o, 0) != BltRule::None) [[unlikely]]
    return MemStatus::BadArgument;
  // Without the blitter (section 16) present() renders into the surface: it must be a render target the 3D pipeline can write.
  SurfaceLayout layout;
  if (!engine_.blitter_usable() && !present_layout(surface, &layout)) [[unlikely]] return MemStatus::BadArgument;
  present_ = surface;
  present_valid_ = true;
  return MemStatus::Ok;
}

graphics::DeviceInfo IntelGen6GraphicsDevice::info() const {
  graphics::DeviceInfo i{"Intel Sandy Bridge graphics", graphics::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  i.features = graphics::kFeatureBlendState | graphics::kFeatureAddressModes | graphics::kFeatureLines | graphics::kFeatureInstancing |
               graphics::kFeatureMultipleTargets | graphics::kFeatureIndependentBlend | graphics::kFeatureVertexFormats | graphics::kFeatureOcclusionQueries | graphics::kFeatureStatisticsQueries |
               graphics::kFeatureTimestampQueries | graphics::kFeatureTextureKinds | graphics::kFeatureMultisample | graphics::kFeatureStreamOutput;
  i.sample_counts = (1u << 1) | (1u << 4);   // 1 and 4 (9.8: only 4x)
  i.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = kGdColorTargets;
  i.limits.vertex_buffers = kGdVertexBuffers;
  i.limits.stencil = true;
  i.limits.sampled_depth = true;
  i.blend_constant = true;
  i.features |= graphics::kFeatureDepthResolve | graphics::kFeatureResolveModes;
  i.features2 = graphics::kFeature2SampleCopies;
  return i;
}

uint64_t IntelGen6GraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const IntelGen6GdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t IntelGen6GraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const IntelGen6GdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t IntelGen6GraphicsDevice::hiz_address(const graphics::IImage* image) const {
  const IntelGen6GdImage* i = owned(images_, image);
  return i ? i->hiz_address() : 0;
}
uint64_t IntelGen6GraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const IntelGen6GdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}
uint64_t IntelGen6GraphicsDevice::vertex_kernel(const graphics::IPipeline* pipeline) const {
  const IntelGen6GdPipeline* p = owned(pipelines_, pipeline);
  return p ? p->vs_kernel.gpu : 0;
}
uint64_t IntelGen6GraphicsDevice::pixel_kernel(const graphics::IPipeline* pipeline) const {
  const IntelGen6GdPipeline* p = owned(pipelines_, pipeline);
  return p ? p->ps_kernel.gpu : 0;
}

graphics::IBuffer* IntelGen6GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex | graphics::kBufferStreamOutput;
  if (!ready_ || size == 0 || size > (uint64_t{1} << 31) || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  IntelGen6GdBuffer* b = buffers_.emplace(engine_, size, usage);
  if (!b) [[unlikely]] return nullptr;
  if (!b->init()) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}
void IntelGen6GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (IntelGen6GdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* IntelGen6GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelGen6GdImage* i = images_.emplace(engine_, desc);
  if (!i) [[unlikely]] return nullptr;
  i->set_allocator(&allocator_);
  i->set_hive(&images_);
  if (!i->init()) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}
void IntelGen6GraphicsDevice::destroy_image(graphics::IImage* image) {
  if (IntelGen6GdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* IntelGen6GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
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
  IntelGen6GdShaderModule* m = modules_.emplace(allocator_, desc.stage);
  if (!m) [[unlikely]] return nullptr;
  m->tgsi_gl = desc.tgsi_gl;
  const StringView given(desc.tgsi);
  if (!vertex && !m->text.append(ArrayView<const char>(given.data(), given.size()))) [[unlikely]] {
    (void)modules_.erase(m);
    return nullptr;
  }
  gpu::ShaderSource source;
  source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = given;
  const gpu::ShaderError error = compile_gen6_shader(allocator_, source, m->binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    message_ = m->binary.message && *m->binary.message ? m->binary.message : "the shader does not compile for this GPU";
    (void)modules_.erase(m);
    return nullptr;
  }
  if (vertex && m->binary.metadata.samplers_used != 0) [[unlikely]] {
    message_ = "vertex shader texturing is not offered";
    (void)modules_.erase(m);
    return nullptr;
  }
  if (!vertex) {
    // The texture targets of the units (the back end has taken the text, so it parses): 2D, 3D, 2D array and cube images
    // (kFeatureTextureKinds). 1D and 1D-array targets have no image kind in the interface; the back end refuses cube arrays (the Gen6
    // sampler payload has no slot for their array index).
    gcn::TgsiShader parsed(allocator_);
    const char* parse_error = nullptr;
    uint32_t parse_line = 0;
    if (!gcn::parse_tgsi(allocator_, given, &parsed, &parse_error, &parse_line)) [[unlikely]] {
      message_ = parse_error ? parse_error : "the shader does not parse";
      (void)modules_.erase(m);
      return nullptr;
    }
    for (uint32_t u = 0; u < parsed.samplers && u < kGdTextureUnits; ++u) {
      switch (parsed.sampler_target[u]) {
        case gcn::TgsiShader::kTarget2D: m->sampler_kind[u] = graphics::TextureKind::Texture2D; break;
        case gcn::TgsiShader::kTarget3D: m->sampler_kind[u] = graphics::TextureKind::Texture3D; break;
        case gcn::TgsiShader::kTarget2DArray: m->sampler_kind[u] = graphics::TextureKind::Texture2DArray; break;
        case gcn::TgsiShader::kTargetCube: m->sampler_kind[u] = graphics::TextureKind::TextureCube; break;
        default:
          [[unlikely]] message_ = "a texture target this device does not offer (1D, 1D array or cube array)";
          (void)modules_.erase(m);
          return nullptr;
      }
    }
  }
  return m;
}
void IntelGen6GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  // (pipelines keep their own copies of the kernels and the link)
  if (IntelGen6GdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* IntelGen6GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const IntelGen6GdShaderModule* v = owned(modules_, d.vertex_shader);
  const IntelGen6GdShaderModule* f = owned(modules_, d.fragment_shader);
  if (!v || !f || v->stage_ != graphics::ShaderStage::Vertex || f->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] {
    message_ = "a pipeline needs a vertex and a fragment module of this device";
    return nullptr;
  }
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.vertex_stores || d.fragment_stores || d.geometry_stores ||
      d.tessellation_stores) [[unlikely]] {
    message_ = "geometry, tessellation and storage stages are not offered";
    return nullptr;
  }
  // Stream output of the vertex stage (11.8): one stream, so entries of stream 0 and rasterized_stream 0 or -1; each entry's components
  // within an output, its buffer one of four; a used buffer's stride a multiple of 4 up to 2048 that holds its entries.
  if (d.stream_output_count != 0) {
    bool valid = d.stream_output_count <= graphics::kMaxStreamOutputEntries && (d.rasterized_stream == 0 || d.rasterized_stream == -1);
    uint32_t bytes[graphics::kMaxStreamOutputBuffers] = {}, used = 0;
    for (uint32_t e = 0; valid && e < d.stream_output_count; ++e) {
      const graphics::StreamOutputEntry& entry = d.stream_output[e];
      valid = entry.stream == 0 && entry.output <= graphics::kMaxVaryings && entry.component_count >= 1 && entry.component_count <= 4 &&
              entry.start_component <= 3 && entry.start_component + entry.component_count <= 4 && entry.buffer < graphics::kMaxStreamOutputBuffers;
      if (valid) {
        bytes[entry.buffer] += 4u * entry.component_count;
        used |= 1u << entry.buffer;
      }
    }
    for (uint32_t b = 0; valid && b < graphics::kMaxStreamOutputBuffers; ++b) {
      const uint32_t stride = d.stream_output_stride[b];
      if ((used >> b) & 1u) valid = stride >= bytes[b] && stride % 4u == 0 && stride <= 2048;
    }
    if (!valid) [[unlikely]] {
      message_ = "a stream output declaration the device cannot take (one stream, components within an output, strides of 4 to 2048 bytes)";
      return nullptr;
    }
  }
  if (d.attribute_count > graphics::kMaxVertexAttributes || d.varying_count > kGdVaryings || d.texture_count > kGdTextureUnits ||
      d.color_target_count == 0 || d.color_target_count > kGdColorTargets) [[unlikely]] {
    message_ = "beyond the device's limits";
    return nullptr;
  }
  if (d.clip_distances != 0 || d.cull_distances != 0 || d.conservative || d.forced_samples != 0) [[unlikely]] {
    message_ = "clip or cull distances, conservative rasterisation and forced sample counts are not offered";
    return nullptr;
  }
  bool dual_source = d.blend.uses_dual_source();
  for (uint32_t t = 0; d.independent_blend && t + 1 < kGdColorTargets; ++t) dual_source |= d.target_blend[t].uses_dual_source();
  if (dual_source) [[unlikely]] {
    message_ = "dual-source blending is not offered";
    return nullptr;
  }
  // The fragment kernel for the pipeline's colour targets (the module's is for one).
  gpu::ShaderBinary targets_binary(allocator_);
  const gpu::ShaderBinary* fragment = &f->binary;
  if (d.color_target_count > 1) {
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = f->source();
    if (compile_gen6_shader(allocator_, source, targets_binary, d.color_target_count) != gpu::ShaderError::None) [[unlikely]] {
      message_ = targets_binary.message && *targets_binary.message ? targets_binary.message : "the shader does not compile for several targets";
      return nullptr;
    }
    fragment = &targets_binary;
  }
  IntelGen6GdPipeline* p = pipelines_.emplace(engine_);
  if (!p) [[unlikely]] return nullptr;
  p->desc = d;
  const Gen6LinkError linked = link_gen6_kernels(v->binary.metadata, fragment->metadata, &p->link);
  if (linked != Gen6LinkError::None) [[unlikely]] {
    message_ = gen6_link_error_name(linked);
    (void)pipelines_.erase(p);
    return nullptr;
  }
  const Gen6Link& link = p->link;
  if (link.vs.constant_registers * 32u > kGdPushConstantBytes || link.ps.constant_registers * 32u > kGdPushConstantBytes) [[unlikely]] {
    message_ = "the shaders read constants past the push-constant block";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  if (link.ps.samplers > d.texture_count || link.ps.texture_base + link.ps.samplers > kMaxBindingTableEntries) [[unlikely]] {
    message_ = "the fragment shader samples a unit past texture_count";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  if (link.vs.elements > PipelineLimits::kVertexElements) [[unlikely]] {
    message_ = "more vertex elements than the fetcher has";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  // Vertex elements (11.6) in the kernel's input order: element e is the TGSI input whose location is e, fed by the attribute of that
  // input's number; the system-value element carries the vertex and instance IDs.
  const gpu::ShaderMetadata& vm = v->binary.metadata;
  p->element_count = link.vs.elements;
  for (uint32_t e = 0; e < link.vs.elements; ++e) {
    VertexElement& el = p->elements[e];
    el = VertexElement{};
    if (e == link.vs.sgv_element) {
      el.kind = VertexElement::Kind::SystemValues;
      el.vertex_id = link.vs.vertex_id_component != st::kNone;
      el.instance_id = link.vs.instance_id_component != st::kNone;
      if ((el.vertex_id && link.vs.vertex_id_component != 0) || (el.instance_id && link.vs.instance_id_component != 1)) [[unlikely]] {
        message_ = "the vertex kernel wants the IDs in components the fetcher does not store them in";
        (void)pipelines_.erase(p);
        return nullptr;
      }
      p->sgv_element = e;
      p->reads_instance_id = el.instance_id;
      continue;
    }
    uint32_t input = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i)
      if (vm.inputs[i].location == e) input = i;
    const graphics::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < d.attribute_count; ++a)
      if (d.attributes[a].location == input) attribute = &d.attributes[a];
    const bool known = attribute && static_cast<uint32_t>(attribute->format) < graphics::kVertexFormatCount;
    const AttributeFetch plan = known ? kVertexFormats[static_cast<uint32_t>(attribute->format)] : AttributeFetch{0, Emu::None, false};
    VertexFetch fetch;
    if (!known || attribute->slot >= kGdVertexBuffers || attribute->offset >= kMaxVertexPitch || !vertex_fetch(plan.format, plan.emulated, &fetch) ||
        (fetch.fixup != VertexFixup::None && fetch.fixup != VertexFixup::Integer3)) [[unlikely]] {
      message_ = "a vertex input no attribute feeds, or one with a slot or offset out of range";
      (void)pipelines_.erase(p);
      return nullptr;
    }
    el.kind = VertexElement::Kind::Attribute;
    el.offset = attribute->offset;
    el.format = plan.format;
    el.emulated = plan.emulated;
    el.w_one = plan.w_one;
    if (!attribute->per_instance) {
      el.buffer = attribute->slot;
      p->slots |= 1u << attribute->slot;
      continue;
    }
    // Per-instance data: one hardware buffer per (slot, step rate), shared by the attributes that agree.
    uint32_t k = 0;
    while (k < p->instanced_count && (p->instanced[k].slot != attribute->slot || p->instanced[k].step_rate != attribute->step_rate)) ++k;
    if (k == p->instanced_count) {
      if (p->instanced_count >= graphics::kMaxVertexAttributes) [[unlikely]] {
        message_ = "more per-instance streams than vertex attributes";
        (void)pipelines_.erase(p);
        return nullptr;
      }
      p->instanced[p->instanced_count++] = IntelGen6GdPipeline::Instanced{attribute->slot, attribute->step_rate};
    }
    el.buffer = kInstancedBase + k;
  }
  // Raster state: SF's front winding is the winding seen on the target with row 0 at the top (status file).
  p->cull = d.cull_mode == graphics::CullMode::Back ? CullMode::Back : d.cull_mode == graphics::CullMode::Front ? CullMode::Front : CullMode::None;
  p->front_ccw = d.front_face == graphics::FrontFace::CounterClockwise;
  p->provoking = d.provoking_last || v->tgsi_gl ? ProvokingVertex::Last : ProvokingVertex::First;
  // Blend (11.4 item 5): target 0 from `blend` (or alpha_blend), target n from target_blend[n - 1] with independent_blend (a state
  // that is not custom: no blending, every channel written), else every target as target 0. One blend constant (COLOR_CALC_STATE).
  if (link.ps.render_target_mask >> d.color_target_count) [[unlikely]] {
    message_ = "the fragment shader writes more colour targets than color_target_count";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  p->targets = d.color_target_count;
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) p->sampler_kind[u] = f->sampler_kind[u];
  blend_target(d.blend, d.alpha_blend, &p->blend[0]);
  for (uint32_t k = 0; k < 4; ++k) p->blend_constant[k] = d.blend.custom ? d.blend.constant[k] : 0.0f;
  for (uint32_t t = 1; t < kGdColorTargets; ++t) {
    if (d.independent_blend) blend_target(d.target_blend[t - 1], false, &p->blend[t]);
    else p->blend[t] = p->blend[0];
  }
  p->depth.depth_test = d.depth_test;
  p->depth.depth_write = d.depth_test && d.depth_write;   // (no depth write without the test, as in Direct3D and Vulkan)
  p->depth.depth_function = compare_function(d.depth_compare);
  // The stencil test (11.7: DEPTH_STENCIL_STATE, the reference in COLOR_CALC_STATE). One state for both faces: without double-sided
  // stencil the hardware applies the front set to back faces too (separate_back_stencil is kFeature2RasterizerState's, not offered).
  if (d.stencil.enable) {
    const graphics::StencilState& t = d.stencil;
    StencilFace& f = p->depth.front;
    f.function = compare_function(t.compare);
    f.fail = stencil_operation(t.fail_op);
    f.depth_fail = stencil_operation(t.depth_fail_op);
    f.pass = stencil_operation(t.pass_op);
    f.test_mask = t.compare_mask;
    f.write_mask = t.write_mask;
    p->depth.back = f;
    p->depth.stencil_test = true;
    // Written only when an operation can change the value and the mask lets something through (no needless stencil writes).
    p->depth.stencil_write = t.write_mask != 0 && (t.fail_op != graphics::StencilOp::Keep || t.depth_fail_op != graphics::StencilOp::Keep ||
                                                   t.pass_op != graphics::StencilOp::Keep);
    p->stencil_reference = t.reference;
  }
  // The kernels and their scratch (11.4: bytes per thread times the stage's maximum thread count).
  const TierLimits& limits = engine_.limits();
  MemStatus st = place_kernel(engine_, v->binary, &p->vs_kernel);
  if (st == MemStatus::Ok) st = place_kernel(engine_, *fragment, &p->ps_kernel);
  if (st == MemStatus::Ok && link.vs.scratch_bytes != 0) st = engine_.allocate(uint64_t{link.vs.scratch_bytes} * limits.max_vs_threads, &p->vs_scratch);
  if (st == MemStatus::Ok && link.ps.scratch_bytes != 0) st = engine_.allocate(uint64_t{link.ps.scratch_bytes} * limits.max_wm_threads, &p->ps_scratch);
  if (st != MemStatus::Ok) [[unlikely]] {
    message_ = "no GPU memory for the pipeline's kernels";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  if (d.stream_output_count != 0 && !link_stream_output(*p, v->binary.metadata)) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  return p;
}

bool IntelGen6GraphicsDevice::link_stream_output(IntelGen6GdPipeline& p, const gpu::ShaderMetadata& vertex) {
  const graphics::GraphicsPipelineDesc& d = p.desc;
  // Each entry: output 0 the position (VUE slot 1, written with y negated: the interface's +Y up), output n varying n - 1 (the vertex
  // output GENERIC[n - 1], at the slot the back end gave it; zeros when the shader does not write it).
  SolEntry entries[graphics::kMaxStreamOutputEntries];
  uint32_t offset[graphics::kMaxStreamOutputBuffers] = {};
  for (uint32_t e = 0; e < d.stream_output_count; ++e) {
    const graphics::StreamOutputEntry& entry = d.stream_output[e];
    SolEntry& k = entries[e];
    k = SolEntry{};
    k.first = entry.start_component;
    k.count = entry.component_count;
    if (entry.output == 0) {
      k.slot = 1;
      k.negate_y = true;
    } else {
      k.missing = true;
      for (uint32_t o = 0; o < vertex.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
        const gpu::ShaderLink& out = vertex.outputs[o];
        if (out.semantic == gcn::TgsiSemantic::Generic && out.semantic_index == entry.output - 1u && out.location != gpu::ShaderLink::kNoLocation &&
            out.location < p.link.vs.vue_slots) {
          k.slot = static_cast<uint8_t>(out.location);
          k.missing = false;
        }
      }
    }
    SoVarying& v = p.so_varyings[e];
    v.buffer = entry.buffer;
    v.offset = offset[entry.buffer];
    v.components = entry.component_count;
    offset[entry.buffer] += entry.component_count;
    p.so_used |= 1u << entry.buffer;
  }
  for (uint32_t b = 0; b < graphics::kMaxStreamOutputBuffers; ++b) p.so_stride[b] = d.stream_output_stride[b];
  p.so_count = d.stream_output_count;
  p.rasterize = d.rasterized_stream == 0;
  // One kernel per primitive size: the draw's topology picks it.
  List<uint64_t> code(allocator_);
  for (uint32_t n = 1; n <= 3; ++n) {
    SolKernelRequest r;
    r.vertices = n;
    r.vue_slots = p.link.vs.vue_slots;
    r.provoking = p.provoking == ProvokingVertex::First ? intel_eu::ProvokingVertex::First : intel_eu::ProvokingVertex::Last;
    r.entries = ArrayView<const SolEntry>(entries, d.stream_output_count);
    const SolKernelStatus built = build_sol_kernel(allocator_, r, code, &p.so_facts[n - 1]);
    if (built != SolKernelStatus::Ok) [[unlikely]] {
      message_ = built == SolKernelStatus::OutOfMemory ? "no memory for the stream output kernel" : "the stream output kernel does not assemble";
      return false;
    }
    if (place_code(engine_, ArrayView<const uint64_t>(code.view()), &p.so_kernels[n - 1]) != MemStatus::Ok) [[unlikely]] {
      message_ = "no GPU memory for the stream output kernel";
      return false;
    }
  }
  return true;
}
void IntelGen6GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (IntelGen6GdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelGen6GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void IntelGen6GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (IntelGen6GdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Batches -----------------------------------------------------------------------------------------------------------------------------

bool IntelGen6GraphicsDevice::open_batch() {
  batch_ = RenderBatch(commands_.view().cast<uint32_t>());
  state_buffer_ = StateBuffer(state_.view().cast<uint32_t>());
  urb_.reset();   // every batch allocates the URB again (11.2: all state is emitted anew)
  dirty_.start_batch();
  BaseAddresses bases;
  bases.surface = state_.gpu;
  bases.dynamic = state_.gpu;
  bases.instruction = 0;   // kernel pointers are the kernels' GPU addresses (below 4 GiB)
  const MemStatus st = emit_batch_setup(batch_.commands(), bases, scratch_.gpu);
  if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, st);
  batch_open_ = true;
  return true;
}

bool IntelGen6GraphicsDevice::flush_batch() {
  if (!batch_open_) return true;
  batch_open_ = false;
  const MemStatus ended = batch_.end();
  if (ended != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, ended);
  const uint32_t dwords = static_cast<uint32_t>(batch_.finished().size());
  const MemStatus ran = engine_.run(Engine::Render, commands_, dwords);
  if (ran != MemStatus::Ok) [[unlikely]] return fail(ran == MemStatus::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::BatchFailed, ran);
  ++batches_;
  return harvest_exclusions();
}

template <typename Build>
bool IntelGen6GraphicsDevice::emit_unit(Build&& build) {
  if (!batch_open_ && !open_batch()) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const uint32_t mark = state_buffer_.mark();
    IntelMemCommandWriter w(staging_.view());
    const MemStatus st = build(w);
    IntelMemCommandWriter& batch = batch_.commands();
    if (st == MemStatus::Ok && batch.room(w.count())) {
      if (!batch.emit(ArrayView<const uint32_t>(staging_.view().first(w.count())))) [[unlikely]] return fail(GdFailure::StateRefused);
      return true;
    }
    state_buffer_.rollback(mark);
    if (st != MemStatus::Ok && st != MemStatus::NoSpace) [[unlikely]] return fail(GdFailure::StateRefused, st);
    if (attempt == 1) [[unlikely]] return fail(GdFailure::StateRefused, MemStatus::NoSpace);   // does not fit an empty batch
    // The batch or its state buffer is full: run it and build the unit again in a fresh one.
    if (!flush_batch() || !open_batch()) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);
}

template <typename Build>
bool IntelGen6GraphicsDevice::emit_uncounted_unit(PassState& s, Build&& build) {
  if (s.open_count == 0) return emit_unit(build);
  // A full set of records: the batch runs and its records are read before this one is taken.
  if (exclusions_pending_ >= kExclusionRecords && !flush_batch()) [[unlikely]] return false;
  // (The record is the one free when the unit is built: emit_unit may run the batch and build the unit again in a fresh one.)
  const bool ok = emit_unit([&](IntelMemCommandWriter& w) {
    const uint64_t record = queries_.gpu + (uint64_t{graphics::kMaxOcclusionQueries} + exclusions_pending_) * kQueryRecordBytes;
    MemStatus st = emit_exclusion_snapshot(w, record);
    if (st == MemStatus::Ok) st = build(w);
    if (st == MemStatus::Ok) st = emit_exclusion_snapshot(w, record + kQueryValues * 8u);
    return st;
  });
  if (!ok) [[unlikely]] return false;
  ++exclusions_pending_;
  return true;
}

MemStatus IntelGen6GraphicsDevice::emit_exclusion_snapshot(IntelMemCommandWriter& w, uint64_t base) {
  // Every counter: the statistics and stream-output registers after a drain, and the depth count by PIPE_CONTROL as the occlusion
  // queries read it.
  MemStatus st = emit_counter_snapshots(w, ArrayView<const Counter>(kStatistics), base);
  if (st == MemStatus::Ok) st = emit_counter_snapshots(w, ArrayView<const Counter>(kStreamOutput), base + 8u * value_of(Counter::SoPrimitivesWritten));
  if (st == MemStatus::Ok) st = emit_depth_count(w, base + 8u * value_of(Counter::PsDepth), scratch_.gpu);
  return st;
}

MemStatus IntelGen6GraphicsDevice::emit_query_snapshot(IntelMemCommandWriter& w, uint8_t kind, uint64_t base, bool end) {
  using graphics::QueryKind;
  switch (static_cast<QueryKind>(kind)) {
    case QueryKind::Occlusion:
    case QueryKind::OcclusionPredicate: return emit_depth_count(w, base + 8u * value_of(Counter::PsDepth), scratch_.gpu);
    case QueryKind::IaVertices: return emit_counter_snapshot(w, Counter::IaVertices, base + 8u * value_of(Counter::IaVertices));
    case QueryKind::IaPrimitives: return emit_counter_snapshot(w, Counter::IaPrimitives, base + 8u * value_of(Counter::IaPrimitives));
    case QueryKind::VsInvocations: return emit_counter_snapshot(w, Counter::VsInvocations, base + 8u * value_of(Counter::VsInvocations));
    case QueryKind::PsInvocations: return emit_counter_snapshot(w, Counter::PsInvocations, base + 8u * value_of(Counter::PsInvocations));
    case QueryKind::SoPrimitivesWritten:
      return emit_counter_snapshot(w, Counter::SoPrimitivesWritten, base + 8u * value_of(Counter::SoPrimitivesWritten));
    case QueryKind::SoPrimitivesNeeded:
      return emit_counter_snapshot(w, Counter::SoPrimitiveStorageNeeded, base + 8u * value_of(Counter::SoPrimitiveStorageNeeded));
    case QueryKind::PipelineStatistics: return emit_counter_snapshots(w, ArrayView<const Counter>(kStatistics), base);
    case QueryKind::Timestamp: {
      if (!end) return MemStatus::Ok;   // (the time the query ends)
      // The work before it done first (11.9: a CS stall), then the write-timestamp post-sync operation.
      PipeControl drain;
      drain.flags = pc::kCsStall | pc::kStallAtPixelScoreboard;
      MemStatus st = emit_pipe_control(w, drain);
      if (st == MemStatus::Ok) st = emit_timestamp(w, base + 8u * kTimestampValue);
      return st;
    }
    case QueryKind::TimestampFrequency:
    case QueryKind::TimestampDisjoint: return MemStatus::Ok;   // (known without the GPU)
  }
  return MemStatus::BadArgument;
}

bool IntelGen6GraphicsDevice::begin_query(PassState& s, const RecordedCommand& c) {
  using graphics::QueryKind;
  const uint32_t slot = c.unit, kind = c.count & 0xFFu, stream = (c.count >> 8) & 3u;
  if (slot >= graphics::kMaxOcclusionQueries || kind > static_cast<uint32_t>(QueryKind::PipelineStatistics) || s.queries[slot].state != 0) [[unlikely]]
    return fail(GdFailure::BadQuery);
  // Sandy Bridge's stream output has one stream (11.8): the counters of the others do not exist.
  const bool streamed = kind == static_cast<uint32_t>(QueryKind::SoPrimitivesWritten) || kind == static_cast<uint32_t>(QueryKind::SoPrimitivesNeeded);
  if (streamed && stream != 0) [[unlikely]] return fail(GdFailure::BadQuery);
  if (queries_.size() == 0) {
    // (Nothing refers to the buffer before its first query.)
    const MemStatus st = engine_.allocate(kQueryBufferBytes, &queries_);
    if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::OutOfMemory, st);
  }
  PassState::Query& q = s.queries[slot];
  q.kind = static_cast<uint8_t>(kind);
  const uint64_t base = queries_.gpu + uint64_t{slot} * kQueryRecordBytes;
  if (!emit_unit([&](IntelMemCommandWriter& w) { return emit_query_snapshot(w, q.kind, base, false); })) [[unlikely]] return false;
  // (The records counted after the snapshot ran: a flush in emit_unit read the earlier ones, and none came between.)
  q.exclusions_begin = static_cast<uint32_t>(excluded_.count() / kQueryValues - 1u) + exclusions_pending_;
  q.state = 1;
  s.open[s.open_count++] = static_cast<uint16_t>(slot);
  return true;
}

bool IntelGen6GraphicsDevice::end_query(PassState& s, const RecordedCommand& c) {
  // `count` 1: the slot in `unit`; 0: the query most recently begun that is still open.
  if (s.open_count == 0) [[unlikely]] return fail(GdFailure::BadQuery);
  uint32_t at = s.open_count - 1;
  if (c.count == 1) {
    while (at > 0 && s.open[at] != c.unit) --at;
    if (s.open[at] != c.unit) [[unlikely]] return fail(GdFailure::BadQuery);
  }
  const uint32_t slot = s.open[at];
  PassState::Query& q = s.queries[slot];
  const uint64_t base = queries_.gpu + uint64_t{slot} * kQueryRecordBytes + kQueryValues * 8u;
  if (!emit_unit([&](IntelMemCommandWriter& w) { return emit_query_snapshot(w, q.kind, base, true); })) [[unlikely]] return false;
  q.exclusions_end = static_cast<uint32_t>(excluded_.count() / kQueryValues - 1u) + exclusions_pending_;
  q.state = 2;
  for (uint32_t k = at; k + 1 < s.open_count; ++k) s.open[k] = s.open[k + 1];
  --s.open_count;
  if (q.kind == static_cast<uint8_t>(graphics::QueryKind::Timestamp)) s.timestamps[s.timestamp_count++] = static_cast<uint16_t>(slot);
  return true;
}

bool IntelGen6GraphicsDevice::harvest_exclusions() {
  if (exclusions_pending_ == 0) return true;
  const uint64_t entries = excluded_.count() / kQueryValues;
  if (!excluded_.resize((entries + exclusions_pending_) * kQueryValues)) [[unlikely]] return fail(GdFailure::OutOfMemory, MemStatus::OutOfMemory);
  const ConstByteView bytes(queries_.view());
  for (uint32_t r = 0; r < exclusions_pending_; ++r) {
    const uint64_t record = (uint64_t{graphics::kMaxOcclusionQueries} + r) * kQueryRecordBytes;
    const uint64_t to = (entries + r) * kQueryValues, from = to - kQueryValues;
    for (uint32_t v = 0; v < kQueryValues; ++v) {
      const uint64_t before = read_le64(bytes, record + 8u * v), after = read_le64(bytes, record + kQueryValues * 8u + 8u * v);
      excluded_[to + v] = excluded_[from + v] + (v == kTimestampValue ? 0u : after - before);
    }
  }
  exclusions_pending_ = 0;
  return true;
}

uint64_t IntelGen6GraphicsDevice::timestamp_ns_extended(uint64_t raw) {
  // The post-sync timestamp has 36 significant bits of 80 ns ticks (11.10): a value below the last one read has wrapped.
  constexpr uint64_t kSpan = uint64_t{1} << kTimestampBits;
  const uint64_t ticks = raw & (kSpan - 1u);
  if (ticks < timestamp_last_) timestamp_epoch_ += kSpan;
  timestamp_last_ = ticks;
  return (timestamp_epoch_ + ticks) * kTimestampNs;
}

bool IntelGen6GraphicsDevice::finish_queries(PassState& s, IntelGen6GdCommands& recorder) {
  using graphics::QueryKind;
  if (s.open_count != 0) [[unlikely]] return fail(GdFailure::BadQuery);   // every query begun is ended before end()
  const ConstByteView bytes(queries_.view());
  // Timestamps in the order they were taken, so that the extension past the 36-bit wrap sees them in time order.
  uint64_t stamps[graphics::kMaxOcclusionQueries] = {};
  for (uint32_t k = 0; k < s.timestamp_count; ++k) {
    const uint32_t slot = s.timestamps[k];
    stamps[slot] = timestamp_ns_extended(read_le64(bytes, uint64_t{slot} * kQueryRecordBytes + kQueryValues * 8u + 8u * kTimestampValue));
  }
  for (uint32_t slot = 0; slot < graphics::kMaxOcclusionQueries; ++slot) {
    const PassState::Query& q = s.queries[slot];
    if (q.state != 2) continue;
    // What each counter did between the snapshots, less the work the exclusion records between them hold.
    uint64_t delta[kQueryValues] = {};
    const uint64_t record = uint64_t{slot} * kQueryRecordBytes;
    for (uint32_t v = 0; v < kCounterCount; ++v) {
      const uint64_t counted = read_le64(bytes, record + kQueryValues * 8u + 8u * v) - read_le64(bytes, record + 8u * v);
      const uint64_t excluded = excluded_[uint64_t{q.exclusions_end} * kQueryValues + v] - excluded_[uint64_t{q.exclusions_begin} * kQueryValues + v];
      delta[v] = counted >= excluded ? counted - excluded : 0u;
    }
    uint64_t values[graphics::kMaxQueryValues] = {};
    uint32_t count = 1;
    switch (static_cast<QueryKind>(q.kind)) {
      case QueryKind::Occlusion: values[0] = delta[value_of(Counter::PsDepth)]; break;
      case QueryKind::OcclusionPredicate: values[0] = delta[value_of(Counter::PsDepth)] != 0; break;
      case QueryKind::IaVertices: values[0] = delta[value_of(Counter::IaVertices)]; break;
      case QueryKind::IaPrimitives: values[0] = delta[value_of(Counter::IaPrimitives)]; break;
      case QueryKind::VsInvocations: values[0] = delta[value_of(Counter::VsInvocations)]; break;
      case QueryKind::PsInvocations: values[0] = delta[value_of(Counter::PsInvocations)]; break;
      case QueryKind::SoPrimitivesWritten: values[0] = delta[value_of(Counter::SoPrimitivesWritten)]; break;
      case QueryKind::SoPrimitivesNeeded: values[0] = delta[value_of(Counter::SoPrimitiveStorageNeeded)]; break;
      case QueryKind::Timestamp: values[0] = stamps[slot]; break;
      case QueryKind::TimestampFrequency: values[0] = 1000000000u; break;   // the timestamps are nanoseconds
      // The document says nothing of what interrupts the timestamp counter (RC6, a reset), so the device cannot tell: the interface's
      // answer for that case (status file).
      case QueryKind::TimestampDisjoint: values[0] = 0; break;
      case QueryKind::PipelineStatistics:
        // The eight counters of the stages Sandy Bridge has; hull, domain and compute shaders never ran (no such stages here).
        for (uint32_t k = 0; k < 8; ++k) values[k] = delta[value_of(kStatistics[k])];
        count = graphics::kPipelineStatisticCount;
        break;
    }
    recorder.set_query_values(slot, ArrayView<const uint64_t>(values, count));
  }
  return true;
}

MemStatus IntelGen6GraphicsDevice::write_constants(const uint32_t* dwords, uint32_t bytes, uint32_t* offset) {
  *offset = 0;
  if (bytes == 0) return MemStatus::Ok;
  const Optional<uint32_t> at = state_buffer_.allocate(bytes / 4u, align::kConstants);
  if (!at.has_value()) return MemStatus::NoSpace;
  ArrayView<uint32_t> out = state_buffer_.at(at.value(), bytes / 4u);
  for (uint32_t i = 0; i < bytes / 4u; ++i) out[i] = dwords[i];
  *offset = at.value();
  return MemStatus::Ok;
}

DepthBinding IntelGen6GraphicsDevice::depth_binding(const PassState& s) const { return image_depth_binding(s.depth); }

DepthBinding IntelGen6GraphicsDevice::image_depth_binding(const IntelGen6GdImage* image) {
  DepthBinding b;
  if (!image) return b;
  b.depth = &image->layout();
  b.depth_address = image->address();
  b.hiz = &image->hiz_layout();
  b.hiz_address = image->hiz_address();
  b.clear_value = image->clear_value;
  if (image->has_stencil()) {
    b.stencil = &image->stencil_layout();
    b.stencil_address = image->stencil_address();
  }
  return b;
}

bool IntelGen6GraphicsDevice::resolve_for_sampling(PassState& s, IntelGen6GdImage& image) {
  // 11.7: texturing from a depth buffer needs its true depth in memory. A fast clear or rendering with HiZ left it in the HiZ buffer, so
  // a depth resolve writes it back first; then the texture cache is invalidated so that no line read before the resolve is used.
  if (image.tracker().for_sampling(0, 0) != HizTracker::Need::DepthResolve) return true;
  const bool ok = emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    HizRequest request;
    request.operation = HizOperation::DepthResolve;
    request.binding = image_depth_binding(&image);
    request.state_address = state_.gpu;
    MemStatus st = emit_hiz_operation(w, state_buffer_, urb_, dirty_, engine_.limits(), request, scratch_.gpu, nullptr);
    if (st != MemStatus::Ok) return st;
    PipeControl invalidate;
    invalidate.flags = pc::kTextureCacheInvalidate;
    return emit_pipe_control(w, invalidate);
  });
  if (!ok) [[unlikely]] return false;
  image.tracker().depth_resolved(0, 0);
  return true;
}

// --- Replay ------------------------------------------------------------------------------------------------------------------------------

bool IntelGen6GraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  // The colour targets: `color`, then extra_colors, color_target_count of them (no gaps: kFeature4ColorTargetGaps is not offered).
  const uint32_t count = pass.color ? (pass.color_target_count == 0 ? 1u : pass.color_target_count) : 0u;
  if (count > kGdColorTargets) [[unlikely]] return fail(GdFailure::BadPass);
  IntelGen6GdImage* colors[kGdColorTargets] = {};
  for (uint32_t t = 0; t < kGdColorTargets; ++t) {
    graphics::IImage* given = t == 0 ? pass.color : pass.extra_colors[t - 1];
    if (t >= count) {
      if (given && t > 0) [[unlikely]] return fail(GdFailure::BadPass);   // (an image past color_target_count)
      continue;
    }
    colors[t] = owned(images_, given);
    if (!colors[t] || colors[t]->depth() || !(colors[t]->usage() & graphics::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
    if (pass.level[t] != 0 || pass.first_layer[t] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  }
  IntelGen6GdImage* depth = owned(images_, pass.depth);
  if ((pass.depth && !depth) || (count == 0 && !depth) || (depth && !depth->depth())) [[unlikely]] return fail(GdFailure::BadPass);
  if (pass.level[graphics::kMaxColorTargets] != 0 || pass.first_layer[graphics::kMaxColorTargets] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  // Every image of the extent of the first one present.
  const graphics::Extent2D e = count ? colors[0]->extent() : depth->extent();
  for (uint32_t t = 0; t < count; ++t)
    if (colors[t]->extent().width != e.width || colors[t]->extent().height != e.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (depth && (depth->extent().width != e.width || depth->extent().height != e.height)) [[unlikely]] return fail(GdFailure::BadPass);
  // Every attachment has the same sample count (ImageDesc::samples).
  const uint32_t samples = count ? colors[0]->samples() : depth->samples();
  for (uint32_t t = 0; t < count; ++t)
    if (colors[t]->samples() != samples) [[unlikely]] return fail(GdFailure::BadPass);
  if (depth && depth->samples() != samples) [[unlikely]] return fail(GdFailure::BadPass);
  for (const PassState::Texture& tex : s.textures) {
    if (!tex.image) continue;
    bool bound = tex.image == depth;
    for (uint32_t t = 0; t < count; ++t) bound |= tex.image == colors[t];
    if (bound) [[unlikely]] return fail(GdFailure::BadPass);
  }
  s.in_pass = true;
  for (uint32_t t = 0; t < kGdColorTargets; ++t) s.colors[t] = colors[t];
  s.color_count = count;
  s.color = colors[0];
  s.depth = depth;
  s.width = e.width;
  s.height = e.height;
  s.samples = samples;
  // clear_color_value clears every target.
  for (uint32_t t = 0; pass.clear_color && t < count; ++t)
    if (!clear_color(s, *colors[t], pass.clear_color_value)) [[unlikely]] return false;
  if (depth && pass.clear_depth && !clear_depth(s, pass.clear_depth_value)) [[unlikely]] return false;
  if (depth && depth->has_stencil() && pass.clear_stencil && !clear_stencil(s, pass.clear_stencil_value)) [[unlikely]] return false;
  return true;
}

bool IntelGen6GraphicsDevice::end_pass(PassState& s) {
  if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = false;
  s.color = s.depth = nullptr;
  for (IntelGen6GdImage*& t : s.colors) t = nullptr;
  s.color_count = 0;
  s.samples = 1;
  // What the pass drew is written back and the texture cache dropped, so that a later pass of this batch samples it (11.9 rule 6:
  // the flush and the invalidate in two PIPE_CONTROLs, the flush after the preamble).
  return emit_unit([&](IntelMemCommandWriter& w) {
    PipeControl flush;
    flush.flags = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kCsStall;
    MemStatus st = emit_pipe_control_with_preamble(w, flush, scratch_.gpu);
    if (st != MemStatus::Ok) return st;
    PipeControl invalidate;
    invalidate.flags = pc::kTextureCacheInvalidate;
    return emit_pipe_control(w, invalidate);
  });
}

bool IntelGen6GraphicsDevice::clear_color(PassState& s, IntelGen6GdImage& target, const graphics::Vec4& color) {
  return emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    Gen6PixelKernel k;
    if (read_gen6_pixel_kernel(clear_binary_.metadata, &k) != Gen6LinkError::None) return MemStatus::Invalid;
    RectDraw r;
    r.width = s.width;
    r.height = s.height;
    r.x0 = 0;
    r.y0 = 0;
    r.x1 = static_cast<float>(s.width);
    r.y1 = static_cast<float>(s.height);
    r.state_address = state_.gpu;
    r.samples = s.samples;   // (the rectangle covers every sample of its pixels)
    // The colour as the kernel's push constant (one register: CONST[0] and an unused second row).
    const uint32_t constants[8] = {float_bits(color.x), float_bits(color.y), float_bits(color.z), float_bits(color.w), 0, 0, 0, 0};
    uint32_t constant_offset = 0;
    MemStatus st = write_constants(constants, k.constant_registers * 32u, &constant_offset);
    if (st != MemStatus::Ok) return st;
    r.ps_constants = constant_offset;
    r.ps_constant_bytes = k.constant_registers * 32u;
    // The render target at entry 0.
    Packet surface = Packet::structure(kSurfaceStateDwords);
    RenderTargetView view;
    view.layout = &target.layout();
    view.address = target.address();
    uint32_t surface_offset = 0, table = 0;
    st = render_target_surface(view, &surface);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &surface_offset);
    if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(&surface_offset, 1), &table);
    if (st != MemStatus::Ok) return st;
    r.ps_binding_table = table;
    // Blend off, every channel written; no depth or stencil.
    BlendTarget target;
    BlendDesc blend;
    blend.targets = ArrayView<const BlendTarget>(&target, 1);
    ColorCalcDesc cc;
    DepthStencilDesc ds;
    st = write_blend(state_buffer_, blend, &r.cc.blend);
    if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, cc, &r.cc.color_calc);
    if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, ds, &r.cc.depth_stencil);
    if (st != MemStatus::Ok) return st;
    r.wm.simd8.present = true;
    r.wm.simd8.offset = static_cast<uint32_t>(clear_kernel_.gpu);
    r.wm.simd8.grf_start = k.grf_start;
    r.wm.binding_table_entries = 1;
    r.wm.writable_render_target = true;
    r.wm.barycentric_modes = k.barycentric_modes;
    return emit_rect_draw(w, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
  });
}

bool IntelGen6GraphicsDevice::clear_depth(PassState& s, float value) {
  // The clear value as a depth image keeps it (a NaN takes 0).
  const float v = value >= 0.0f ? (value <= 1.0f ? value : 1.0f) : 0.0f;
  IntelGen6GdImage* image = s.depth;
  const bool ok = emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    HizRequest request;
    request.operation = HizOperation::DepthClear;
    request.binding = depth_binding(s);
    request.binding.clear_value = v;
    request.state_address = state_.gpu;
    return emit_hiz_operation(w, state_buffer_, urb_, dirty_, engine_.limits(), request, scratch_.gpu, nullptr);
  });
  if (!ok) [[unlikely]] return false;
  image->clear_value = v;
  image->tracker().depth_cleared(0, 0);
  return true;
}

bool IntelGen6GraphicsDevice::clear_stencil(PassState& s, uint8_t value) {
  // The stencil buffer is W-tiled and cannot be a render target (11.11), so it is cleared by the stencil test itself: a rectangle over
  // the pass with the pixel shader disabled (as the HiZ operations draw), the test ALWAYS with REPLACE under a full write mask and the
  // value as the reference; depth neither tested nor written.
  return emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    RectDraw r;
    r.width = s.width;
    r.height = s.height;
    r.x1 = static_cast<float>(s.width);
    r.y1 = static_cast<float>(s.height);
    r.state_address = state_.gpu;
    r.samples = s.samples;
    DepthStencilDesc ds;
    ds.stencil_test = true;
    ds.stencil_write = true;
    ds.front.function = state::x3d_compare_function::kAlways;
    ds.front.fail = ds.front.depth_fail = ds.front.pass = state::x3d_stencil_operation::kReplace;
    ds.front.test_mask = ds.front.write_mask = 0xFF;
    ds.back = ds.front;
    ColorCalcDesc cc;
    cc.stencil_reference = cc.back_stencil_reference = value;
    MemStatus st = write_blend(state_buffer_, BlendDesc{}, &r.cc.blend);
    if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, cc, &r.cc.color_calc);
    if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, ds, &r.cc.depth_stencil);
    if (st != MemStatus::Ok) return st;
    const DepthBinding binding = depth_binding(s);
    r.depth = &binding;
    return emit_rect_draw(w, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
  });
}

MemStatus IntelGen6GraphicsDevice::write_pixel_bindings(PassState& s, uint32_t* binding_table, uint32_t* samplers) {
  const IntelGen6GdPipeline& p = *s.pipeline;
  const Gen6PixelKernel& k = p.link.ps;
  // Entry 0 the render target (a null surface of the framebuffer's size without one), entries up to the texture base null, then the
  // textures (11.4: render targets, then textures).
  uint32_t entries[kMaxBindingTableEntries] = {};
  Packet surface = Packet::structure(kSurfaceStateDwords);
  uint32_t null_offset = 0;
  MemStatus st = null_surface(s.width, s.height, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &null_offset);
  if (st != MemStatus::Ok) return st;
  const uint32_t count = k.texture_base + k.samplers;
  if (count > kMaxBindingTableEntries || s.color_count > k.texture_base) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < count; ++i) entries[i] = null_offset;
  // Render target t at entry t (the pipeline writes at most the pass's targets: draw()).
  for (uint32_t t = 0; t < s.color_count; ++t) {
    Packet rt = Packet::structure(kSurfaceStateDwords);
    RenderTargetView view;
    view.layout = &s.colors[t]->layout();
    view.address = s.colors[t]->address();
    st = render_target_surface(view, &rt);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, rt, &entries[t]);
    if (st != MemStatus::Ok) return st;
  }
  for (uint32_t u = 0; u < k.samplers; ++u) {
    IntelGen6GdImage* image = s.textures[u].image;
    if (!image) [[unlikely]] return MemStatus::BadArgument;
    Packet tex = Packet::structure(kSurfaceStateDwords);
    TextureView view;
    view.layout = &image->layout();
    view.address = image->address();
    if (image->depth()) view.format = format::kR32Float;   // (D32_FLOAT's bits: red is the depth, then 0, 0, 1)
    st = texture_surface(view, &tex);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, tex, &entries[k.texture_base + u]);
    if (st != MemStatus::Ok) return st;
  }
  st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(entries, count == 0 ? 1u : count), binding_table);
  if (st != MemStatus::Ok || k.samplers == 0) return st;
  return write_samplers(state_buffer_, ArrayView<const SamplerDesc>(s.samplers, k.samplers), samplers);
}

// Every state item of 11.4, in its order, then 3DPRIMITIVE.
MemStatus IntelGen6GraphicsDevice::build_draw(PassState& s, IntelMemCommandWriter& w) {
  const IntelGen6GdPipeline& p = *s.pipeline;
  const Gen6Link& link = p.link;
  const TierLimits& limits = engine_.limits();
  const uint64_t scratch = scratch_.gpu;
  // Multisampling (11.4): triangles of a multisample pipeline on a 4x pass are rasterised at the sample positions (ON_PATTERN in SF and
  // WM alike), anything else all or nothing by the pixel's centre (OFF_PIXEL), which is what lines and points do on a multisampled pass
  // (GraphicsPipelineDesc::multisample); the kernel runs once per pixel (PERPIXEL). Alpha to coverage only with multisample on a 4x pass.
  const bool triangles = s.topology == graphics::PrimitiveTopology::TriangleList;
  const bool pattern = p.desc.multisample && triangles;
  const bool alpha_to_coverage = p.desc.alpha_to_coverage && p.desc.multisample && s.samples > 1;
  // 1, 2: the preamble, statistics off.
  MemStatus st = emit_preamble(w, scratch);
  if (st == MemStatus::Ok) st = emit_vf_statistics(w, true);   // (the IA counters of the queries)
  // 3: viewports.
  Viewport vp;
  if (s.has_viewport) {
    vp.x = s.viewport.x;
    vp.y = s.viewport.y;
    vp.width = s.viewport.width;
    vp.height = s.viewport.height;
    vp.min_depth = s.viewport.min_depth;
    vp.max_depth = s.viewport.max_depth;
  } else {
    vp.width = static_cast<float>(s.width);
    vp.height = static_cast<float>(s.height);
  }
  ViewportSet set;
  set.viewports = ArrayView<const Viewport>(&vp, 1);
  set.mode = ApiMode::Direct3d;
  set.framebuffer_width = s.width;
  set.framebuffer_height = s.height;
  ViewportPointers vps;
  if (st == MemStatus::Ok) st = write_viewports(state_buffer_, set, &vps);
  if (st == MemStatus::Ok) st = emit_viewport_pointers(w, vps);
  // 4: the URB.
  UrbRequest ur;
  ur.vs_size = link.vs.entry_units;
  const bool so = p.so_count != 0;
  ur.gs_active = so;                    // (the stream-output kernel writes vertices of the VS's size)
  ur.gs_size = so ? link.vs.entry_units : 0u;
  UrbConfig urb;
  if (st == MemStatus::Ok) st = compute_urb(limits, ur, &urb);
  if (st == MemStatus::Ok && urb_.needs_emit(urb)) st = urb_.emit(w, urb, scratch);
  // 5: blend, colour calculator, depth/stencil.
  BlendDesc blend;
  // One entry per render target the kernel may write (entry t for target t).
  blend.targets = ArrayView<const BlendTarget>(p.blend, p.targets);
  blend.alpha_to_coverage = alpha_to_coverage;   // (undithered: the coverage follows alpha alone)
  ColorCalcDesc cc;
  for (uint32_t k = 0; k < 4; ++k) cc.blend_constant[k] = p.blend_constant[k];
  cc.stencil_reference = cc.back_stencil_reference = p.stencil_reference;
  DepthStencilDesc ds = p.depth;
  if (!s.depth) ds = DepthStencilDesc{};
  CcPointers ccp;
  ccp.blend_changed = ccp.depth_stencil_changed = ccp.color_calc_changed = true;
  if (st == MemStatus::Ok) st = write_blend(state_buffer_, blend, &ccp.blend);
  if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, cc, &ccp.color_calc);
  if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, ds, &ccp.depth_stencil);
  if (st == MemStatus::Ok) st = emit_cc_pointers(w, ccp);
  // 6, 7: binding tables and samplers (the VS has none; the stream-output kernel one surface per entry, entry e at e).
  StagePointers tables, samplers;
  if (st == MemStatus::Ok) st = write_pixel_bindings(s, &tables.ps, &samplers.ps);
  if (so && st == MemStatus::Ok) {
    uint32_t surfaces[graphics::kMaxStreamOutputEntries] = {};
    const ArrayView<uint32_t> list(surfaces, p.so_count);
    st = write_so_surfaces(state_buffer_, ArrayView<const SoBuffer>(s.so_buffers, graphics::kMaxStreamOutputBuffers),
                           ArrayView<const SoVarying>(p.so_varyings, p.so_count), list);
    if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(surfaces, p.so_count), &tables.gs);
  }
  if (st == MemStatus::Ok) st = emit_binding_table_pointers(w, tables);
  if (st == MemStatus::Ok) st = emit_sampler_pointers(w, samplers);
  // 8: the pass's sample count with the standard 4x positions, every sample enabled.
  if (st == MemStatus::Ok) st = emit_multisample(w, s.samples, (1u << s.samples) - 1u);
  // 9: the streamed vertex buffer indices: from 0 at the buffers' unwritten parts (draw()).
  if (so && st == MemStatus::Ok) st = emit_svb_indices(w, 0, s.so_max_index);
  // 10: the clipper (rasterized_stream -1: every primitive discarded after stream output).
  ClipDesc clip;
  clip.mode = ApiMode::Direct3d;
  clip.provoking = p.provoking;
  clip.reject_all = !p.rasterize;
  if (st == MemStatus::Ok) st = emit_clip(w, clip);
  // 11: the vertex stage.
  uint32_t vs_constants = 0, ps_constants = 0;
  const uint32_t vs_bytes = link.vs.constant_registers * 32u, ps_bytes = link.ps.constant_registers * 32u;
  if (st == MemStatus::Ok) st = write_constants(s.constants, vs_bytes, &vs_constants);
  if (st == MemStatus::Ok) st = emit_constants(w, Stage::Vertex, vs_constants, vs_bytes);
  VsDesc vs;
  vs.kernel = static_cast<uint32_t>(p.vs_kernel.gpu);
  vs.grf_start = link.vs.urb_grf_start;
  vs.urb_read_length = link.vs.urb_read_length;
  vs.scratch.bytes_per_thread = link.vs.scratch_bytes;
  vs.scratch.address = p.vs_scratch.gpu;
  vs.scratch.size = p.vs_scratch.size();
  if (st == MemStatus::Ok) st = emit_vs(w, limits, vs, scratch);
  // 12: no geometry stage, or the driver's stream-output kernel for the draw's primitive size (11.8), outside the GS statistics.
  if (st == MemStatus::Ok) st = emit_constants(w, Stage::Geometry, 0, 0);
  GsDesc gs;
  if (so) {
    const uint32_t k = s.so_vertices - 1u;
    gs.kind = GsKind::StreamOutput;
    gs.kernel = static_cast<uint32_t>(p.so_kernels[k].gpu);
    gs.binding_table_entries = p.so_facts[k].binding_table_entries;
    gs.grf_start = p.so_facts[k].grf_start;
    gs.urb_read_length = p.so_facts[k].urb_read_length;
    gs.vertices_per_primitive = s.so_vertices;
    gs.statistics = false;
  }
  if (st == MemStatus::Ok) st = emit_gs(w, limits, gs);
  // 13: setup. Lines and points are front faces and never culled; one pixel wide, without the last pixel.
  SfDesc sf;
  sf.samples = s.samples;
  sf.multisample = pattern;
  sf.inputs = ArrayView<const SfInput>(link.inputs, link.input_count);
  sf.front_ccw = p.front_ccw;
  sf.cull = triangles ? p.cull : CullMode::None;
  sf.provoking = p.provoking;
  if (st == MemStatus::Ok) st = emit_sf(w, sf);
  // 14: the pixel stage.
  if (st == MemStatus::Ok) st = write_constants(s.constants, ps_bytes, &ps_constants);
  if (st == MemStatus::Ok) st = emit_constants(w, Stage::Pixel, ps_constants, ps_bytes);
  WmDesc wm;
  wm.simd8.present = true;
  wm.simd8.offset = static_cast<uint32_t>(p.ps_kernel.gpu);
  wm.simd8.grf_start = link.ps.grf_start;
  wm.binding_table_entries = link.ps.texture_base + link.ps.samplers;
  bool writable = false;
  for (uint32_t t = 0; t < p.targets && t < s.color_count; ++t) writable |= p.blend[t].write_disable != 0xF;
  wm.writable_render_target = writable;
  wm.writes_depth = link.ps.computed_depth;
  wm.discards = link.ps.kills;
  wm.uses_source_depth = link.ps.source_depth;
  wm.uses_source_w = link.ps.source_w;
  wm.sf_outputs = link.ps.setup_inputs;
  wm.barycentric_modes = link.ps.barycentric_modes;
  wm.samples = s.samples;
  wm.multisample = pattern;
  wm.alpha_to_coverage = alpha_to_coverage;
  wm.scratch.bytes_per_thread = link.ps.scratch_bytes;
  wm.scratch.address = p.ps_scratch.gpu;
  wm.scratch.size = p.ps_scratch.size();
  if (st == MemStatus::Ok) st = emit_wm(w, limits, wm);
  // 15: the scissor (always on: the framebuffer without one).
  Scissor sc;
  if (s.has_scissor) {
    const int64_t x0 = s.scissor.x > 0 ? s.scissor.x : 0, y0 = s.scissor.y > 0 ? s.scissor.y : 0;
    const int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
    sc.enabled = true;
    sc.x = static_cast<uint32_t>(x0 < s.width ? x0 : s.width);
    sc.y = static_cast<uint32_t>(y0 < s.height ? y0 : s.height);
    sc.width = x1 > static_cast<int64_t>(sc.x) ? static_cast<uint32_t>(x1 - sc.x) : 0u;
    sc.height = y1 > static_cast<int64_t>(sc.y) ? static_cast<uint32_t>(y1 - sc.y) : 0u;
  }
  uint32_t scissor_offset = 0;
  if (st == MemStatus::Ok) st = write_scissors(state_buffer_, ArrayView<const Scissor>(&sc, 1), s.width, s.height, &scissor_offset);
  if (st == MemStatus::Ok) st = emit_scissor_pointers(w, scissor_offset);
  // 16: depth with its HiZ buffer.
  const DepthBinding depth = depth_binding(s);
  if (st == MemStatus::Ok) st = emit_depth_buffers(w, depth, scratch);
  // 18: the drawing rectangle (17: no stipple is enabled).
  if (st == MemStatus::Ok) st = emit_drawing_rectangle(w, s.width, s.height);
  // 19: vertex input.
  if (st == MemStatus::Ok && s.buffer_count != 0) st = emit_vertex_buffers(w, ArrayView<const VertexBuffer>(s.buffers, s.buffer_count));
  if (st == MemStatus::Ok) st = emit_vertex_elements(w, ArrayView<const VertexElement>(s.elements, p.element_count));
  const RecordedCommand& c = *s.command;
  Primitive prim;
  prim.topology = s.topology_value;
  prim.vertex_count = s.count;
  prim.start = c.first;
  prim.indexed = s.indexed;
  prim.instance_count = c.instance_count;
  prim.start_instance = 0;   // (the per-instance buffers start at first_instance: draw())
  if (s.indexed) {
    const uint32_t bytes = s.index_type == graphics::IndexType::Uint32 ? 4u : 2u;
    IndexBuffer ib;
    ib.format = bytes == 4 ? IndexFormat::Dword : IndexFormat::Word;
    ib.address = s.index.buffer->address() + s.index.offset;
    ib.size = (s.index.buffer->size() - s.index.offset) / bytes * bytes;
    prim.base_vertex = c.vertex_offset;
    if (st == MemStatus::Ok) st = emit_index_buffer(w, ib);
  }
  // 20. After a draw with stream output, its writes are flushed from the render cache before anything reads the buffers (a later draw's
  // vertex fetch, read_back after the batch), and the vertex cache forgets what it held of them.
  if (st == MemStatus::Ok) st = emit_primitive(w, prim, so);
  if (so && st == MemStatus::Ok) {
    // (a flush and an invalidate go in separate PIPE_CONTROLs, 11.9 rule 6)
    PipeControl flush, invalidate;
    flush.flags = pc::kRenderTargetCacheFlush | pc::kCsStall;
    invalidate.flags = pc::kVfCacheInvalidate;
    st = emit_pipe_control_with_preamble(w, flush, scratch);
    if (st == MemStatus::Ok) st = emit_pipe_control_with_preamble(w, invalidate, scratch);
  }
  return st;
}

bool IntelGen6GraphicsDevice::draw(PassState& s, const RecordedCommand& c, bool indexed) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  // The render pass must have at least as many colour images as the pipeline writes (a pass of depth alone takes any pipeline: its
  // colour goes to the null surface).
  if (s.color_count != 0 && s.pipeline->targets > s.color_count) [[unlikely]] return fail(GdFailure::BadPass);
  // The stencil test needs a stencil plane in the pass's depth image (StencilState).
  if (s.pipeline->depth.stencil_test && !(s.depth && s.depth->has_stencil())) [[unlikely]] return fail(GdFailure::BadDraw);
  namespace topo = state::x3d_prim_topo_type;
  uint32_t per_primitive = 3;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: s.topology_value = topo::kTrilist; break;
    case graphics::PrimitiveTopology::LineList:
      s.topology_value = topo::kLinelist;
      per_primitive = 2;
      break;
    case graphics::PrimitiveTopology::PointList:
      s.topology_value = topo::kPointlist;
      per_primitive = 1;
      break;
    default: [[unlikely]] return fail(GdFailure::Unsupported);   // patches and adjacency need stages the device does not offer
  }
  s.count = c.instance_count == 0 ? 0 : c.count - c.count % per_primitive;   // (an incomplete last primitive is not drawn)
  if (s.count == 0) return true;
  const IntelGen6GdPipeline& p = *s.pipeline;
  if (s.has_viewport && (!(s.viewport.width > 0) || !(s.viewport.height > 0))) [[unlikely]] return fail(GdFailure::BadDraw);
  // An empty scissor draws nothing, but the vertices of a stream-output pipeline are still written.
  if (s.has_scissor && (s.scissor.width == 0 || s.scissor.height == 0) && p.so_count == 0) return true;
  // Stream output (11.8): each draw starts SVBI 0 at 0 at the unwritten part of every used buffer, with the maximum index the records
  // that fit in all of them (0 when one is unbound or closed: no primitive fits). The kernel writes a primitive only when its vertices
  // are within it, so what the draw writes is known here: the primitives that fit, in order, until the first that does not.
  uint64_t so_fits = 0, so_primitives = 0;
  if (p.so_count != 0) {
    constexpr uint64_t kMostRecords = uint64_t{1} << 26;   // (a buffer surface has at most 2^27 entries, 11.8 / so_surface)
    uint64_t records = kMostRecords;
    for (uint32_t b = 0; b < graphics::kMaxStreamOutputBuffers; ++b) {
      PassState::StreamTarget& t = s.so[b];
      SoBuffer& out = s.so_buffers[b];
      out = SoBuffer{};
      out.address = scratch_.gpu;
      out.stride = p.so_stride[b] != 0 ? p.so_stride[b] : 4u;
      if (!((p.so_used >> b) & 1u)) continue;
      if (!t.buffer || t.closed) {
        records = 0;
        continue;
      }
      const uint64_t left = t.size - t.written, fit = left / out.stride;
      const uint64_t take = fit < kMostRecords ? fit : kMostRecords;
      out.address = t.buffer->address() + t.base + t.written;
      out.size = static_cast<uint32_t>(take * out.stride);
      records = take < records ? take : records;
    }
    so_primitives = uint64_t{s.count / per_primitive} * c.instance_count;
    const uint64_t room = records / per_primitive;
    so_fits = so_primitives < room ? so_primitives : room;
    // A draw that writes more than the surfaces can address while its buffers have room for more is refused rather than closed early.
    if (records == kMostRecords && so_fits < so_primitives) [[unlikely]] return fail(GdFailure::Unsupported);
    s.so_max_index = static_cast<uint32_t>(records);
    s.so_vertices = per_primitive;
  }
  // Vertex buffers: every slot an element reads, from its offset to the buffer's end.
  s.buffer_count = 0;
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if ((p.slots & (1u << slot)) == 0) continue;
    const PassState::Binding& b = s.vertex[slot];
    if (!b.buffer || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t pitch = slot == 0 ? p.desc.vertex_stride : p.desc.slot_strides[slot];
    if (pitch > kMaxVertexPitch) [[unlikely]] return fail(GdFailure::BadDraw);
    VertexBuffer& v = s.buffers[s.buffer_count++];
    v = VertexBuffer{};
    v.index = slot;
    v.pitch = pitch;
    v.address = b.buffer->address() + b.offset;
    v.size = b.buffer->fetch_size(b.offset);
  }
  // Per-instance buffers. 3DPRIMITIVE's start instance stays 0 and the buffer starts at element first_instance instead, so that
  // instance n reads element first_instance + n / step rate whether or not the fetcher adds the start instance to the instance number
  // (status file); past the buffer's end the fetcher reads zeros (a null buffer when first_instance is past it).
  for (uint32_t k = 0; k < p.instanced_count; ++k) {
    const IntelGen6GdPipeline::Instanced& in = p.instanced[k];
    const PassState::Binding& b = s.vertex[in.slot];
    if (!b.buffer || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t pitch = in.slot == 0 ? p.desc.vertex_stride : p.desc.slot_strides[in.slot];
    if (pitch > kMaxVertexPitch) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t skip = uint64_t{c.first_instance} * pitch, available = b.buffer->fetch_size(b.offset);
    VertexBuffer& v = s.buffers[s.buffer_count++];
    v = VertexBuffer{};
    v.index = kInstancedBase + k;
    v.per_instance = true;
    v.pitch = pitch;
    v.step_rate = in.step_rate == 0 ? kConstantStepRate : in.step_rate;
    if (skip < available) {
      v.address = b.buffer->address() + b.offset + skip;
      v.size = available - skip;
    }
  }
  // The instance ID: STORE_IID counts the instances of the 3DPRIMITIVE from 0, which is the ID when the draw starts at instance 0.
  // Otherwise the ID comes from a per-instance buffer of (0, first_instance + n) pairs written for this draw.
  for (uint32_t e = 0; e < p.element_count; ++e) s.elements[e] = p.elements[e];
  if (p.reads_instance_id && c.first_instance != 0) {
    uint64_t address = 0;
    if (!write_instance_ids(c.first_instance, c.instance_count, &address)) [[unlikely]] return false;
    VertexElement& el = s.elements[p.sgv_element];
    el.instance_id_from_buffer = true;
    el.buffer = kIdBuffer;
    el.offset = 0;
    VertexBuffer& v = s.buffers[s.buffer_count++];
    v = VertexBuffer{};
    v.index = kIdBuffer;
    v.per_instance = true;
    v.pitch = 8;
    v.step_rate = 1;
    v.address = address;
    v.size = uint64_t{c.instance_count} * 8u;
  }
  s.indexed = indexed;
  if (indexed) {
    const PassState::Binding& b = s.index;
    const uint32_t bytes = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    if (!b.buffer || b.offset % bytes != 0 || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t available = (b.buffer->size() - b.offset) / bytes;
    if (c.first > available || available - c.first < s.count) [[unlikely]] return fail(GdFailure::BadDraw);
  } else if (c.vertex_offset != 0) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  // Samplers (11.4): unit u is SAMP[u] and texture u of the pixel kernel.
  for (uint32_t u = 0; u < p.link.ps.samplers; ++u) {
    IntelGen6GdImage* image = s.textures[u].image;
    if (!image) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& g = s.textures[u].sampler;
    if (g.reduction != graphics::SamplerReduction::Weighted || g.unnormalized || g.compare != graphics::CompareOp::Never) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    // The image must be of the kind the kernel samples: its message carries the target's coordinates (kFeatureTextureKinds).
    const graphics::TextureKind kind = p.sampler_kind[u];
    if (image->kind() != kind) [[unlikely]] return fail(GdFailure::TextureRefused);
    // A depth texture's depth plane (DeviceLimits::sampled_depth). Its stencil plane is W-tiled, which the sampler cannot read (11.11).
    if (image->depth() && g.stencil) [[unlikely]] return fail(GdFailure::Unsupported);
    SamplerDesc& h = s.samplers[u];
    h = SamplerDesc{};
    h.min = g.filter == graphics::Filter::Linear ? TexelFilter::Linear : TexelFilter::Nearest;
    h.mag = graphics::magnification_filter(g) == graphics::Filter::Linear ? TexelFilter::Linear : TexelFilter::Nearest;
    h.mip = g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : g.mip_filter == graphics::MipFilter::Nearest ? MipFilter::Nearest : MipFilter::None;
    h.max_anisotropy = g.max_anisotropy > 1 ? (g.max_anisotropy < 16 ? g.max_anisotropy : 16u) : 1u;
    h.wrap_s = wrap_mode(g.address_u);
    h.wrap_t = wrap_mode(g.address_v);
    // The third coordinate. A volume's depth is clamped (the interface has no third address mode; CLAMP_BORDER would also give 0 instead
    // of the border colour there, 11.4); an array's layer is rounded to the nearest and clamped by the sampler, whatever the mode. A
    // cube is sampled without filtering across faces: CLAMP on all three axes, not CUBE (11.4; SamplerDesc::seamless_cube).
    h.wrap_r = tcm::kClamp;
    if (kind == graphics::TextureKind::Texture3D) h.target = SamplerTarget::D3;
    if (kind == graphics::TextureKind::TextureCube) {
      h.target = SamplerTarget::Cube;
      h.seamless_cube = false;
    }
    const float top = static_cast<float>(image->mip_levels() - 1);
    h.lod_bias = g.lod_bias;
    h.min_lod = g.min_lod > 0 ? (g.min_lod < top ? g.min_lod : top) : 0;
    h.max_lod = g.max_lod > 0 ? (g.max_lod < top ? g.max_lod : top) : 0;
    const graphics::Vec4 border = graphics::sampler_border_value(g);
    h.border.rgba[0] = border.x;
    h.border.rgba[1] = border.y;
    h.border.rgba[2] = border.z;
    h.border.rgba[3] = border.w;
  }
  // A depth image sampled by the draw holds its true depth (11.7).
  for (uint32_t u = 0; u < p.link.ps.samplers; ++u)
    if (s.textures[u].image->depth() && !resolve_for_sampling(s, *s.textures[u].image)) [[unlikely]] return false;
  // HiZ must be valid for a draw with it (11.7); nothing here writes the depth buffer without HiZ, so a resolve is never needed.
  if (s.depth && s.depth->tracker().for_hiz_rendering(0, 0) != HizTracker::Need::None) [[unlikely]] {
    IntelGen6GdImage* image = s.depth;
    const bool resolved = emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
      HizRequest request;
      request.operation = HizOperation::HizResolve;
      request.binding = depth_binding(s);
      request.state_address = state_.gpu;
      return emit_hiz_operation(w, state_buffer_, urb_, dirty_, engine_.limits(), request, scratch_.gpu, nullptr);
    });
    if (!resolved) [[unlikely]] return false;
    image->tracker().hiz_resolved(0, 0);
  }
  s.command = &c;
  if (!emit_unit([&](IntelMemCommandWriter& w) { return build_draw(s, w); })) [[unlikely]] return false;
  if (s.depth && p.depth.depth_write) s.depth->tracker().rendered_with_hiz(0, 0);
  if (p.so_count != 0) {
    for (uint32_t b = 0; b < graphics::kMaxStreamOutputBuffers; ++b) {
      PassState::StreamTarget& t = s.so[b];
      if (!((p.so_used >> b) & 1u) || !t.buffer) continue;
      t.written += so_fits * per_primitive * p.so_stride[b];
      if (so_fits < so_primitives) t.closed = true;
    }
  }
  return true;
}

bool IntelGen6GraphicsDevice::write_instance_ids(uint32_t first_instance, uint32_t instance_count, uint64_t* address) {
  const uint64_t bytes = uint64_t{instance_count} * 8u;
  if (bytes > ids_.size() - ids_used_ || ids_.size() == 0) {
    // The draws of the open batch read the part written so far: they run first, then the buffer starts again (larger if needed).
    if (ids_used_ != 0 && !flush_batch()) [[unlikely]] return false;
    ids_used_ = 0;
    if (bytes > ids_.size()) {
      constexpr uint64_t kMinimum = 64u << 10, kMaximum = uint64_t{1} << 31;
      const uint64_t size = bytes < kMinimum ? kMinimum : (bytes + 4095u) & ~uint64_t{4095};
      engine_.release(&ids_);
      if (size > kMaximum) [[unlikely]] return fail(GdFailure::OutOfMemory, MemStatus::NoSpace);
      const MemStatus st = engine_.allocate(size, &ids_);
      if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::OutOfMemory, st);
    }
  }
  // Instance n's pair: (0, first_instance + n), the ID wrapping at 32 bits as the instance numbers do.
  const ByteView out = ids_.view().subview(ids_used_, bytes);
  for (uint32_t n = 0; n < instance_count; ++n) {
    write_le32(out, uint64_t{n} * 8u, 0);
    write_le32(out, uint64_t{n} * 8u + 4u, first_instance + n);
  }
  *address = ids_.gpu + ids_used_;
  ids_used_ += bytes;
  return true;
}

bool IntelGen6GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  last_status_ = MemStatus::Ok;
  ids_used_ = 0;   // (no batch of an earlier submit is running)
  exclusions_pending_ = 0;
  excluded_.clear();
  if (!excluded_.resize(kQueryValues)) [[unlikely]] return fail(GdFailure::OutOfMemory);   // (entry 0: nothing excluded yet)
  for (uint32_t v = 0; v < kQueryValues; ++v) excluded_[v] = 0;
  IntelGen6GdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  UniquePointer<PassState> state = UniquePointer<PassState>::make(allocator_);
  if (!state) [[unlikely]] return fail(GdFailure::OutOfMemory);
  PassState& s = *state;
  drop_batch();
  const ConstByteView constants = recorder->constants();
  bool ok = true;
  for (const RecordedCommand& c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: ok = begin_pass(s, c.pass); break;
      case RecordedCommandType::EndRenderPass: ok = end_pass(s); break;
      case RecordedCommandType::BindPipeline: {
        const IntelGen6GdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelGen6GdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.vertex[c.unit] = PassState::Binding{b, c.offset};
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelGen6GdBuffer* b = owned(buffers_, c.buffer);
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
        for (uint32_t i = 0; i < kGdPushConstantBytes / 4; ++i)
          s.constants[i] = uint64_t{i} * 4 + 4 <= pushed.size() ? read_le32(pushed, uint64_t{i} * 4) : 0;
        break;
      }
      case RecordedCommandType::BindTexture: {
        IntelGen6GdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !(image->usage() & graphics::kImageSampled)) [[unlikely]] {
          ok = fail(GdFailure::TextureRefused);
          break;
        }
        if (c.has_view) {
          const graphics::TextureView& v = c.texture_view;
          // (a view of the image's own kind and the whole of it: every level, every layer of an array, a cube or a volume)
          const bool whole = v.kind == image->kind() && v.base_level == 0 && (v.level_count == 0 || v.level_count == image->mip_levels()) &&
                             v.first_layer == 0 && (v.layer_count == 0 || v.layer_count == image->layer_count());
          if (!whole) [[unlikely]] {
            ok = fail(GdFailure::Unsupported);
            break;
          }
        }
        bool target = image == s.depth;
        for (uint32_t t = 0; t < s.color_count; ++t) target |= image == s.colors[t];
        if (s.in_pass && target) [[unlikely]] {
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
      case RecordedCommandType::BeginQuery: ok = begin_query(s, c); break;
      case RecordedCommandType::EndQuery: ok = end_query(s, c); break;
      case RecordedCommandType::CopyImage: ok = copy_image(s, c); break;
      case RecordedCommandType::Resolve: ok = resolve_image(s, c); break;
      case RecordedCommandType::CopySamples: ok = copy_samples(s, c); break;
      case RecordedCommandType::BindStreamOutput: ok = bind_stream_output(s, c); break;
      default:
        // Queries, compute, resolves, copies, several viewports and the other optional commands: none of their feature bits is offered.
        ok = fail(GdFailure::Unsupported);
        break;
    }
    if (!ok) [[unlikely]] {
      drop_batch();   // the half-written batch is dropped: what ran before stays done
      return false;
    }
  }
  if (s.in_pass) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::BadPass);
  }
  if (s.open_count != 0) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::BadQuery);
  }
  if (!flush_batch()) [[unlikely]] return false;
  store_stream_output(s);
  return queries_.size() == 0 || finish_queries(s, *recorder);
}

bool IntelGen6GraphicsDevice::bind_stream_output(PassState& s, const RecordedCommand& c) {
  if (c.unit >= graphics::kMaxStreamOutputBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
  IntelGen6GdBuffer* b = owned(buffers_, c.buffer);
  if (c.buffer && (!b || !(b->usage() & graphics::kBufferStreamOutput))) [[unlikely]] return fail(GdFailure::BadDraw);
  PassState::StreamTarget& t = s.so[c.unit];
  if (t.buffer) t.buffer->set_stream_output_filled(t.base + t.written);
  t = PassState::StreamTarget{};
  if (!b) return true;
  // From the offset (or where the buffer's last stream output ended) to the end given (or the buffer's end); the records are dword
  // aligned (SoBuffer, 11.8), so a start that is not is refused.
  const uint64_t size = b->size();
  const uint64_t start = c.offset == graphics::kStreamOutputAppend ? b->stream_output_filled() : c.offset;
  const uint64_t end = c.end == graphics::kStreamOutputNoEnd || c.end > size ? size : c.end;
  if (start > size || (start & 3u) != 0) [[unlikely]] return fail(GdFailure::BadDraw);
  t.buffer = b;
  t.base = start;
  t.size = end > start ? end - start : 0;
  b->set_stream_output_filled(start);
  return true;
}

void IntelGen6GraphicsDevice::store_stream_output(PassState& s) {
  for (const PassState::StreamTarget& t : s.so)
    if (t.buffer) t.buffer->set_stream_output_filled(t.base + t.written);
}

bool IntelGen6GraphicsDevice::present(graphics::IImage* image) {
  IntelGen6GdImage* i = owned(images_, image);
  failure_ = GdFailure::None;
  failure_line_ = 0;
  last_status_ = MemStatus::Ok;
  if (!ready_ || !present_valid_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth() || i->rgba()) [[unlikely]]
    return fail(GdFailure::BadPass);
  // Section 16: the pre-production parts must not use the blitter; the copy goes through the 3D pipeline there.
  if (!engine_.blitter_usable()) return present_3d(*i);
  BltImage src;
  src.surface.address = i->address();
  src.surface.pitch = static_cast<int32_t>(i->layout().row_pitch);
  src.surface.tiling = BltTiling::X;   // (kColorTiling: the tiled bit means X while BCS_SWCTRL is left alone)
  src.width = i->extent().width;
  src.height = i->extent().height;
  BltImage dst;
  dst.surface.address = present_.address;
  dst.surface.pitch = static_cast<int32_t>(present_.pitch);
  dst.surface.tiling = present_.tiling;
  dst.width = present_.width;
  dst.height = present_.height;
  const uint32_t w = src.width < dst.width ? src.width : dst.width;
  const uint32_t h = src.height < dst.height ? src.height : dst.height;
  RenderBatch batch(blit_.view().cast<uint32_t>());
  IntelGen6BltBatch blt(batch.commands());
  BltRule rule = BltRule::None;
  MemStatus st = blt.copy(src, 0, 0, dst, BltRect{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)}, nullptr, &rule);
  if (st == MemStatus::Ok) st = blt.finish();
  if (st == MemStatus::Ok) st = batch.end();
  if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, st);
  st = engine_.run(Engine::Blitter, blit_, static_cast<uint32_t>(batch.finished().size()));
  if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::BatchFailed, st);
  ++batches_;
  return true;
}

bool IntelGen6GraphicsDevice::present_layout(const GdPresentSurface& surface, SurfaceLayout* out) const {
  // B8G8R8A8, linear or X-tiled (the scan-out tilings), at the surface's own pitch: the layout of the size, then the display's pitch.
  const bool x_tiled = surface.tiling == BltTiling::X;
  if ((!x_tiled && surface.tiling != BltTiling::Linear) || surface.width == 0 || surface.height == 0 || surface.width > kGdMaxDimension ||
      surface.height > kGdMaxDimension) [[unlikely]]
    return false;
  const uint32_t pitch_unit = x_tiled ? 512u : 64u, address_unit = x_tiled ? 4096u : 64u;
  if (surface.pitch % pitch_unit != 0 || surface.address % address_unit != 0 || uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp ||
      surface.pitch > (1u << 17)) [[unlikely]]
    return false;
  SurfaceDesc desc;
  desc.dim = SurfaceDim::D2;
  desc.usage = SurfaceUsage::Color;
  desc.format = format::kB8g8r8a8Unorm;
  desc.tiling = x_tiled ? TileMode::X : TileMode::Linear;
  desc.width = surface.width;
  desc.height = surface.height;
  desc.scanout = true;
  SurfaceLayout layout;
  if (compute_layout(desc, &layout) != LayoutError::Ok || layout.levels != 1 || layout.layers != 1) [[unlikely]] return false;
  // The rows the hardware may touch at the display's pitch, rounded to whole tile rows (8 for X) and pages (9.8).
  const uint64_t rows = x_tiled ? (uint64_t{surface.height} + 7u) & ~uint64_t{7} : surface.height;
  const uint64_t size = (uint64_t{surface.pitch} * rows + 4095u) & ~uint64_t{4095};
  if (size > (uint64_t{1} << 32) - surface.address) [[unlikely]] return false;
  layout.row_pitch = surface.pitch;
  layout.size = size;
  *out = layout;
  return true;
}

MemStatus IntelGen6GraphicsDevice::build_copy_3d(IntelMemCommandWriter& cw, const Copy3d& c) {
  Gen6PixelKernel k;
  if (read_gen6_pixel_kernel(copy_binary_.metadata, &k) != Gen6LinkError::None) [[unlikely]] return MemStatus::Invalid;
  const SurfaceLayout& src = *c.source;
  const uint32_t sw = graphics::mip_extent(src.desc.width, c.source_level), sh = graphics::mip_extent(src.desc.height, c.source_level);
  const uint32_t dw = graphics::mip_extent(c.destination->desc.width, c.destination_level);
  const uint32_t dh = graphics::mip_extent(c.destination->desc.height, c.destination_level);
  // The binding table: the destination at entry 0, null entries up to the texture base, the source there.
  uint32_t entries[kMaxBindingTableEntries] = {};
  Packet surface = Packet::structure(kSurfaceStateDwords);
  uint32_t null_offset = 0;
  MemStatus st = null_surface(dw, dh, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &null_offset);
  if (st != MemStatus::Ok) return st;
  const uint32_t count = k.texture_base + 1u;
  for (uint32_t e = 0; e < count; ++e) entries[e] = null_offset;
  RenderTargetView rt;
  rt.layout = c.destination;
  rt.address = c.destination_address;
  rt.level = c.destination_level;
  st = render_target_surface(rt, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[0]);
  TextureView tex;
  tex.layout = c.source;
  tex.address = c.source_address;
  tex.base_level = c.source_level;
  tex.levels = 1;
  if (st == MemStatus::Ok) st = texture_surface(tex, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[k.texture_base]);
  RectDraw r;
  if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(entries, count), &r.ps_binding_table);
  // Nearest, clamped, the view's only level: texel (sx + i, sy + j) at the centre of pixel (dx + i, dy + j).
  SamplerDesc sampler;
  sampler.min = sampler.mag = TexelFilter::Nearest;
  sampler.mip = MipFilter::None;
  sampler.wrap_s = sampler.wrap_t = sampler.wrap_r = state::texture_coordinate_mode::kClamp;
  sampler.max_lod = 0;
  if (st == MemStatus::Ok) st = write_samplers(state_buffer_, ArrayView<const SamplerDesc>(&sampler, 1), &r.ps_samplers);
  BlendTarget blend_target;
  BlendDesc blend;
  blend.targets = ArrayView<const BlendTarget>(&blend_target, 1);
  if (st == MemStatus::Ok) st = write_blend(state_buffer_, blend, &r.cc.blend);
  if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, ColorCalcDesc{}, &r.cc.color_calc);
  if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, DepthStencilDesc{}, &r.cc.depth_stencil);
  if (st != MemStatus::Ok) return st;
  // The rectangle (dx, dy) to (dx + w, dy + h); the coordinate is the source position over the source level's size, per vertex in the
  // order (x1, y1), (x0, y1), (x0, y0). The rectangle's attributes are interpolated linearly in screen space, so each pixel centre
  // gets the centre of its texel.
  const float fw = static_cast<float>(sw), fh = static_cast<float>(sh);
  const float u0 = static_cast<float>(c.sx) / fw, v0 = static_cast<float>(c.sy) / fh;
  const float u1 = static_cast<float>(c.sx + c.width) / fw, v1 = static_cast<float>(c.sy + c.height) / fh;
  const RectAttribute coordinate{{{u1, v1, 0.0f, 1.0f}, {u0, v1, 0.0f, 1.0f}, {u0, v0, 0.0f, 1.0f}}};
  r.attributes = ArrayView<const RectAttribute>(&coordinate, 1);
  r.width = dw;
  r.height = dh;
  r.x0 = static_cast<float>(c.dx);
  r.y0 = static_cast<float>(c.dy);
  r.x1 = static_cast<float>(c.dx + c.width);
  r.y1 = static_cast<float>(c.dy + c.height);
  r.state_address = state_.gpu;
  r.wm.simd8.present = true;
  r.wm.simd8.offset = static_cast<uint32_t>(copy_kernel_.gpu);
  r.wm.simd8.grf_start = k.grf_start;
  r.wm.binding_table_entries = count;
  r.wm.writable_render_target = true;
  r.wm.barycentric_modes = k.barycentric_modes;
  return emit_rect_draw(cw, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
}

bool IntelGen6GraphicsDevice::copy_image(PassState& s, const RecordedCommand& c) {
  // ICommandBuffer::copy_image through the 3D pipeline (11.11: Sandy Bridge copies surfaces with draws, not the blitter): a rectangle
  // over the destination area with the copy kernel sampling the source level texel for texel. Outside a pass, between two different
  // colour images copies_from() accepts, both regions inside their levels, layer 0 (the device has no layered images).
  IntelGen6GdImage* dst = owned(images_, c.image);
  IntelGen6GdImage* src = owned(images_, c.image2);
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  if (!dst || !src || dst == src || !dst->copies_from(*src)) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t level = c.unit & 0xFFFFu, source_level = c.unit >> 16;
  const uint64_t layer = c.offset & 0xFFFFFFFFu, source_layer = c.offset >> 32;
  if (level >= dst->mip_levels() || source_level >= src->mip_levels() || layer != 0 || source_layer != 0) [[unlikely]] return fail(GdFailure::BadDraw);
  const graphics::Rect2D& region = c.scissor;
  const uint32_t sw = graphics::mip_extent(src->extent().width, source_level), sh = graphics::mip_extent(src->extent().height, source_level);
  const uint32_t dw = graphics::mip_extent(dst->extent().width, level), dh = graphics::mip_extent(dst->extent().height, level);
  if (region.x < 0 || region.y < 0) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint64_t sx = static_cast<uint64_t>(region.x), sy = static_cast<uint64_t>(region.y);
  if (sx + region.width > sw || sy + region.height > sh || uint64_t{c.count} + region.width > dw || uint64_t{c.first} + region.height > dh) [[unlikely]]
    return fail(GdFailure::BadDraw);
  if (region.width == 0 || region.height == 0) return true;
  Copy3d copy;
  copy.source = &src->layout();
  copy.source_address = src->address();
  copy.source_level = source_level;
  copy.sx = static_cast<uint32_t>(sx);
  copy.sy = static_cast<uint32_t>(sy);
  copy.width = region.width;
  copy.height = region.height;
  copy.destination = &dst->layout();
  copy.destination_address = dst->address();
  copy.destination_level = level;
  copy.dx = c.count;
  copy.dy = c.first;
  // The copy, then its pixels written back and the texture cache dropped, so that a later copy or draw reads them (11.9 rule 6: the
  // flush after the preamble, the invalidate in its own PIPE_CONTROL).
  return emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    MemStatus st = build_copy_3d(w, copy);
    PipeControl flush;
    flush.flags = pc::kRenderTargetCacheFlush | pc::kCsStall;
    if (st == MemStatus::Ok) st = emit_pipe_control_with_preamble(w, flush, scratch_.gpu);
    PipeControl invalidate;
    invalidate.flags = pc::kTextureCacheInvalidate;
    if (st == MemStatus::Ok) st = emit_pipe_control(w, invalidate);
    return st;
  });
}

MemStatus IntelGen6GraphicsDevice::build_resolve_3d(IntelMemCommandWriter& cw, const Resolve3d& piece) {
  Gen6PixelKernel k;
  if (read_gen6_pixel_kernel(resolve_binary_.metadata, &k) != Gen6LinkError::None || k.constant_registers != kResolveConstantRegisters)
      [[unlikely]]
    return MemStatus::Invalid;
  // The view: a single-sampled surface of the piece's samples from a tile corner of the interleaved plane, at its pitch (9.7).
  SurfaceLayout view;
  uint64_t view_address = 0;
  if (piece.destination == nullptr ||
      !plane_view_layout(piece.source, piece.view_x, piece.view_y, piece.view_width, piece.view_height, &view, &view_address)) [[unlikely]]
    return MemStatus::Invalid;
  const SurfaceLayout& dst = *piece.destination;
  // The binding table: the destination at entry 0, null entries up to the texture base, the view there.
  const uint32_t dw = dst.desc.width, dh = dst.desc.height;
  uint32_t entries[kMaxBindingTableEntries] = {};
  Packet surface = Packet::structure(kSurfaceStateDwords);
  uint32_t null_offset = 0;
  MemStatus st = null_surface(dw, dh, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &null_offset);
  if (st != MemStatus::Ok) return st;
  const uint32_t count = k.texture_base + 1u;
  for (uint32_t e = 0; e < count; ++e) entries[e] = null_offset;
  RenderTargetView rt;
  rt.layout = &dst;
  rt.address = piece.destination_address;
  st = render_target_surface(rt, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[0]);
  TextureView tex;
  tex.layout = &view;
  tex.address = view_address;
  tex.levels = 1;
  if (st == MemStatus::Ok) st = texture_surface(tex, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[k.texture_base]);
  RectDraw r;
  if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(entries, count), &r.ps_binding_table);
  SamplerDesc sampler;
  sampler.min = sampler.mag = TexelFilter::Nearest;
  sampler.mip = MipFilter::None;
  sampler.wrap_s = sampler.wrap_t = sampler.wrap_r = state::texture_coordinate_mode::kClamp;
  sampler.max_lod = 0;
  if (st == MemStatus::Ok) st = write_samplers(state_buffer_, ArrayView<const SamplerDesc>(&sampler, 1), &r.ps_samplers);
  BlendTarget blend_target;
  BlendDesc blend;
  blend.targets = ArrayView<const BlendTarget>(&blend_target, 1);
  if (st == MemStatus::Ok) st = write_blend(state_buffer_, blend, &r.cc.blend);
  if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, ColorCalcDesc{}, &r.cc.color_calc);
  if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, DepthStencilDesc{}, &r.cc.depth_stencil);
  if (st != MemStatus::Ok) return st;
  const float fw = static_cast<float>(piece.view_width), fh = static_cast<float>(piece.view_height);
  const uint32_t constants[kResolveConstantRegisters * 8] = {
      float_bits(1.0f / fw), float_bits(1.0f / fh), float_bits(2.0f / fw), float_bits(2.0f / fh),
      float_bits(-static_cast<float>(piece.view_x)), float_bits(-static_cast<float>(piece.view_y)), 0, 0,
      float_bits(piece.weights[0]), float_bits(piece.weights[1]), float_bits(piece.weights[2]), float_bits(piece.weights[3]),
      0, 0, 0, 0};
  uint32_t constant_offset = 0;
  st = write_constants(constants, kResolveConstantRegisters * 32u, &constant_offset);
  if (st != MemStatus::Ok) return st;
  r.ps_constants = constant_offset;
  r.ps_constant_bytes = kResolveConstantRegisters * 32u;
  // The piece's pixels: its view columns and rows halved (every 2 x 2 block of pixels is a 4 x 4 block of the view).
  r.width = dw;
  r.height = dh;
  r.x0 = static_cast<float>(piece.view_x / 2u);
  r.y0 = static_cast<float>(piece.view_y / 2u);
  r.x1 = static_cast<float>((piece.view_x + piece.view_width) / 2u);
  r.y1 = static_cast<float>((piece.view_y + piece.view_height) / 2u);
  r.state_address = state_.gpu;
  r.wm.simd8.present = true;
  r.wm.simd8.offset = static_cast<uint32_t>(resolve_kernel_.gpu);
  r.wm.simd8.grf_start = k.grf_start;
  r.wm.binding_table_entries = count;
  r.wm.writable_render_target = true;
  r.wm.barycentric_modes = k.barycentric_modes;
  r.wm.uses_source_depth = false;
  return emit_rect_draw(cw, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
}

bool IntelGen6GraphicsDevice::resolve_image(PassState& s, const RecordedCommand& c) {
  // ICommandBuffer::resolve_image from a 4x image into a single-sampled one of the same format and size, outside a pass, source layer 0
  // (11.11: with the 3D pipeline). Colour: each channel the average, the minimum or the maximum of the four samples, or sample 0
  // (kFeatureResolveModes for all but the average). Depth (kFeatureDepthResolve): the same of the depth (sample 0 without
  // kFeatureResolveModes, which is offered), and a stencil plane's sample 0 when both images have one.
  IntelGen6GdImage* dst = owned(images_, c.image);
  IntelGen6GdImage* src = owned(images_, c.image2);
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  if (!dst || !src || dst == src || c.count > static_cast<uint32_t>(graphics::ResolveMode::Max) || c.first != 0) [[unlikely]]
    return fail(GdFailure::BadDraw);
  if (src->samples() != 4 || dst->samples() != 1 || src->depth() != dst->depth() || src->format() != dst->format() ||
      src->extent().width != dst->extent().width || src->extent().height != dst->extent().height || dst->mip_levels() != 1 ||
      dst->kind() != graphics::TextureKind::Texture2D || (!dst->depth() && (dst->usage() & graphics::kImageColorAttachment) == 0)) [[unlikely]]
    return fail(GdFailure::BadDraw);
  // The weights of the kernel's four combinations (average, min, max, sample 0), in the order of graphics::ResolveMode.
  static constexpr float kWeights[4][4] = {{1, 0, 0, 0}, {0, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  static_assert(static_cast<uint32_t>(graphics::ResolveMode::Average) == 0 && static_cast<uint32_t>(graphics::ResolveMode::Sample0) == 1 &&
                    static_cast<uint32_t>(graphics::ResolveMode::Min) == 2 && static_cast<uint32_t>(graphics::ResolveMode::Max) == 3,
                "kWeights follows ResolveMode");
  const float (&weights)[4] = kWeights[c.count];
  const uint32_t w = src->extent().width, h = src->extent().height;
  Resolve3d piece;
  for (uint32_t i = 0; i < 4; ++i) piece.weights[i] = weights[i];
  SurfaceLayout depth_target;
  if (!src->depth()) {
    piece.source = GdPlaneMemory{kColorTiling, src->layout().desc.format, kBpp, src->layout().row_pitch, src->address(), src->layout().size};
    piece.destination = &dst->layout();
    piece.destination_address = dst->address();
  } else {
    // The source's true depth in its memory (11.7), every earlier write of either image in memory and none of it stale in the texture
    // cache; the destination's memory as an R32_FLOAT target (its HiZ rebuilt afterwards).
    if (!resolve_for_sampling(s, *src) || !flush_for_planes(s, pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush)) [[unlikely]] return false;
    piece.source = GdPlaneMemory{TileMode::Y, format::kR32Float, 4, src->layout().row_pitch, src->address(), src->layout().size};
    const GdPlaneMemory target{TileMode::Y, format::kR32Float, 4, dst->layout().row_pitch, dst->address(), dst->layout().size};
    if (!plane_view_layout(target, 0, 0, w, h, &depth_target, &piece.destination_address)) [[unlikely]]
      return fail(GdFailure::StateRefused, MemStatus::Invalid);
    piece.destination = &depth_target;
  }
  // The pieces: at most kResolvePiece view samples each way (multiples of the 4 x 4 interleave block and of every tile), each a unit.
  const uint32_t vw = w * 2u, vh = h * 2u;
  for (uint32_t y = 0; y < vh; y += kResolvePiece)
    for (uint32_t x = 0; x < vw; x += kResolvePiece) {
      piece.view_x = x;
      piece.view_y = y;
      piece.view_width = vw - x < kResolvePiece ? vw - x : kResolvePiece;
      piece.view_height = vh - y < kResolvePiece ? vh - y : kResolvePiece;
      if (!emit_uncounted_unit(s, [&](IntelMemCommandWriter& cw) { return build_resolve_3d(cw, piece); })) [[unlikely]] return false;
    }
  if (!src->depth()) return flush_for_planes(s, pc::kRenderTargetCacheFlush);   // (the pixels written back, the texture cache dropped)
  dst->tracker().written_without_hiz(0, 0);
  if (dst->has_stencil() && src->has_stencil()) {
    // The stencil plane: sample 0 of each pixel through the Y-tiled views of the W-tiled planes (copy_plane).
    GdPlaneCopy plane;
    plane.stencil = true;
    plane.source_interleaved = true;
    plane.width = w;
    plane.height = h;
    plane.destination = GdPlaneMemory{TileMode::Y, format::kR8Unorm, 1, dst->stencil_layout().row_pitch, dst->stencil_address(),
                                      dst->stencil_layout().size};
    plane.source = GdPlaneMemory{TileMode::Y, format::kR8Unorm, 1, src->stencil_layout().row_pitch, src->stencil_address(),
                                 src->stencil_layout().size};
    if (!copy_plane(s, plane)) [[unlikely]] return false;
  }
  return flush_for_planes(s, pc::kRenderTargetCacheFlush) && rebuild_hiz(s, *dst);
}

bool IntelGen6GraphicsDevice::flush_for_planes(PassState& s, uint32_t flags) {
  return emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    PipeControl f;
    f.flags = flags | pc::kCsStall;
    MemStatus st = emit_pipe_control_with_preamble(w, f, scratch_.gpu);
    PipeControl invalidate;
    invalidate.flags = pc::kTextureCacheInvalidate;
    if (st == MemStatus::Ok) st = emit_pipe_control(w, invalidate);
    return st;
  });
}

bool IntelGen6GraphicsDevice::rebuild_hiz(PassState& s, IntelGen6GdImage& image) {
  const bool resolved = emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) {
    HizRequest request;
    request.operation = HizOperation::HizResolve;
    request.binding = image_depth_binding(&image);
    request.state_address = state_.gpu;
    return emit_hiz_operation(w, state_buffer_, urb_, dirty_, engine_.limits(), request, scratch_.gpu, nullptr);
  });
  if (!resolved) [[unlikely]] return false;
  image.tracker().hiz_resolved(0, 0);
  return true;
}

MemStatus IntelGen6GraphicsDevice::build_plane_piece(IntelMemCommandWriter& cw, const GdPlanePiece& p) {
  const GdPlaneCopy& c = *p.plane;
  const gpu::ShaderBinary& binary = c.stencil ? stencil_copy_binary_ : sample_copy_binary_;
  const Gen6GpuBuffer& kernel = c.stencil ? stencil_copy_kernel_ : sample_copy_kernel_;
  Gen6PixelKernel k;
  if (read_gen6_pixel_kernel(binary.metadata, &k) != Gen6LinkError::None || k.constant_registers != kSampleCopyConstantRegisters) [[unlikely]]
    return MemStatus::Invalid;
  const uint32_t tw = p.target.desc.width, th = p.target.desc.height;
  // The binding table: the target view at entry 0, null entries up to the texture base, the texture view there.
  uint32_t entries[kMaxBindingTableEntries] = {};
  Packet surface = Packet::structure(kSurfaceStateDwords);
  uint32_t null_offset = 0;
  MemStatus st = null_surface(tw, th, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &null_offset);
  if (st != MemStatus::Ok) return st;
  const uint32_t count = k.texture_base + 1u;
  for (uint32_t e = 0; e < count; ++e) entries[e] = null_offset;
  RenderTargetView rt;
  rt.layout = &p.target;
  rt.address = p.target_address;
  st = render_target_surface(rt, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[0]);
  TextureView tex;
  tex.layout = &p.texture;
  tex.address = p.texture_address;
  tex.levels = 1;
  if (st == MemStatus::Ok) st = texture_surface(tex, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[k.texture_base]);
  RectDraw r;
  if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(entries, count), &r.ps_binding_table);
  // Nearest, clamped, level 0: the texel whose centre the kernel computes.
  SamplerDesc sampler;
  sampler.min = sampler.mag = TexelFilter::Nearest;
  sampler.mip = MipFilter::None;
  sampler.wrap_s = sampler.wrap_t = sampler.wrap_r = state::texture_coordinate_mode::kClamp;
  sampler.max_lod = 0;
  if (st == MemStatus::Ok) st = write_samplers(state_buffer_, ArrayView<const SamplerDesc>(&sampler, 1), &r.ps_samplers);
  // Blending off, every channel written; no depth or stencil buffer.
  BlendTarget blend_target;
  BlendDesc blend;
  blend.targets = ArrayView<const BlendTarget>(&blend_target, 1);
  if (st == MemStatus::Ok) st = write_blend(state_buffer_, blend, &r.cc.blend);
  if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, ColorCalcDesc{}, &r.cc.color_calc);
  if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, DepthStencilDesc{}, &r.cc.depth_stencil);
  if (st != MemStatus::Ok) return st;
  // The kernels' constants (kSampleCopyFragment): the target view's origin and the decoding masks, the region, the pixel shift and the
  // sample mask, minus the texture view's origin, and one over its size. Unsigned arithmetic modulo 2^32 for the differences.
  const bool il = c.interleaved;
  const uint32_t constants[kSampleCopyConstantRegisters * 8] = {
      p.target_x,       p.target_y,       il ? ~3u : ~0u, il ? 1u : 0u,
      c.x,              c.y,              c.x + c.width,  c.y + c.height,
      c.sx - c.x,       c.sy - c.y,       il ? 1u : 0u,   c.source_interleaved ? 1u : 0u,
      0u - p.texture_x, 0u - p.texture_y, 0,              0,
      float_bits(1.0f / static_cast<float>(p.texture.desc.width)), float_bits(1.0f / static_cast<float>(p.texture.desc.height)), 0, 0,
      0,                0,                0,              0};
  uint32_t constant_offset = 0;
  st = write_constants(constants, kSampleCopyConstantRegisters * 32u, &constant_offset);
  if (st != MemStatus::Ok) return st;
  r.ps_constants = constant_offset;
  r.ps_constant_bytes = kSampleCopyConstantRegisters * 32u;
  r.width = tw;
  r.height = th;
  r.x0 = static_cast<float>(p.x0);
  r.y0 = static_cast<float>(p.y0);
  r.x1 = static_cast<float>(p.x1);
  r.y1 = static_cast<float>(p.y1);
  r.state_address = state_.gpu;
  r.wm.simd8.present = true;
  r.wm.simd8.offset = static_cast<uint32_t>(kernel.gpu);
  r.wm.simd8.grf_start = k.grf_start;
  r.wm.binding_table_entries = count;
  r.wm.writable_render_target = true;
  r.wm.barycentric_modes = k.barycentric_modes;
  r.wm.discards = k.kills;
  r.wm.uses_source_depth = false;
  return emit_rect_draw(cw, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
}

bool IntelGen6GraphicsDevice::copy_plane(PassState& s, const GdPlaneCopy& c) {
  const GdPlaneMemory& d = c.destination;
  const GdPlaneMemory& m = c.source;
  const auto shape_ok = [](const GdPlaneMemory& p) {
    return (p.tiling == TileMode::X || p.tiling == TileMode::Y) && p.bytes_per_element != 0 && p.bytes_per_element <= 16 && p.pitch != 0 &&
           p.size / p.pitch <= 0xFFFFFFFFu && p.pitch % (tile_columns(p.tiling, p.bytes_per_element) * p.bytes_per_element) == 0;
  };
  if (!shape_ok(d) || !shape_ok(m) || c.width == 0 || c.height == 0) [[unlikely]] return fail(GdFailure::StateRefused, MemStatus::Invalid);
  const bool il = c.interleaved, sten = c.stencil;
  const Span dcols{0, d.pitch / d.bytes_per_element}, drows{0, static_cast<uint32_t>(d.size / d.pitch)};
  const Span scols{0, m.pitch / m.bytes_per_element}, srows{0, static_cast<uint32_t>(m.size / m.pitch)};
  const Span px{c.x, c.x + c.width}, py{c.y, c.y + c.height};
  // The destination's view elements that hold the region's samples, in pieces from tile corners.
  const Span vx = intersect(plane_view(px, il, sten, true), dcols), vy = intersect(plane_view(py, il, sten, false), drows);
  const uint32_t tc = tile_columns(d.tiling, d.bytes_per_element), tr = tile_rows(d.tiling);
  const uint32_t stc = tile_columns(m.tiling, m.bytes_per_element), str = tile_rows(m.tiling);
  for (uint32_t oy = vy.lo / tr * tr; oy < vy.hi; oy += kSampleCopyPiece)
    for (uint32_t ox = vx.lo / tc * tc; ox < vx.hi; ox += kSampleCopyPiece) {
      const Span tx = intersect(vx, Span{ox, ox + kSampleCopyPiece}), ty = intersect(vy, Span{oy, oy + kSampleCopyPiece});
      // The region's pixels this piece holds (others are killed by the kernel), the source pixels they come from and the texture view
      // that holds every sample of those.
      const Span qx = intersect(plane_pixels(tx, il, sten, true), px), qy = intersect(plane_pixels(ty, il, sten, false), py);
      if (empty(qx) || empty(qy)) continue;
      const Span sx{qx.lo - c.x + c.sx, qx.hi - c.x + c.sx}, sy{qy.lo - c.y + c.sy, qy.hi - c.y + c.sy};
      const bool sil = c.source_interleaved;
      const Span ux = intersect(plane_view(sx, sil, sten, true), scols), uy = intersect(plane_view(sy, sil, sten, false), srows);
      GdPlanePiece piece;
      piece.plane = &c;
      piece.target_x = ox;
      piece.target_y = oy;
      piece.texture_x = ux.lo / stc * stc;
      piece.texture_y = uy.lo / str * str;
      piece.x0 = tx.lo - ox;
      piece.y0 = ty.lo - oy;
      piece.x1 = tx.hi - ox;
      piece.y1 = ty.hi - oy;
      const bool fits = !empty(ux) && !empty(uy) && ux.hi - piece.texture_x <= PipelineLimits::kMax2dSize &&
                        uy.hi - piece.texture_y <= PipelineLimits::kMax2dSize;
      if (!fits || !plane_view_layout(d, ox, oy, tx.hi - ox, ty.hi - oy, &piece.target, &piece.target_address) ||
          !plane_view_layout(m, piece.texture_x, piece.texture_y, ux.hi - piece.texture_x, uy.hi - piece.texture_y, &piece.texture,
                             &piece.texture_address)) [[unlikely]]
        return fail(GdFailure::StateRefused, MemStatus::Invalid);
      if (!emit_uncounted_unit(s, [&](IntelMemCommandWriter& w) { return build_plane_piece(w, piece); })) [[unlikely]] return false;
    }
  return true;
}

bool IntelGen6GraphicsDevice::copy_samples(PassState& s, const RecordedCommand& c) {
  // ICommandBuffer::copy_samples (kFeature2SampleCopies): every sample of `region` of the source to (x, y) of the destination, two
  // different 2D images of one format and sample count, outside a pass, both rectangles inside their images; a depth image's depth, and
  // its stencil when both images have a stencil plane. Each plane by rectangle draws over its memory (11.11, copy_plane).
  IntelGen6GdImage* dst = owned(images_, c.image);
  IntelGen6GdImage* src = owned(images_, c.image2);
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  if (!dst || !src || dst == src || dst->format() != src->format() || dst->samples() != src->samples() ||
      dst->kind() != graphics::TextureKind::Texture2D || src->kind() != graphics::TextureKind::Texture2D) [[unlikely]]
    return fail(GdFailure::BadDraw);
  const graphics::Rect2D& region = c.scissor;
  const uint32_t sw = src->extent().width, sh = src->extent().height, dw = dst->extent().width, dh = dst->extent().height;
  if (region.x < 0 || region.y < 0) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t rx = static_cast<uint32_t>(region.x), ry = static_cast<uint32_t>(region.y);
  if (rx > sw || region.width > sw - rx || ry > sh || region.height > sh - ry || c.count > dw || region.width > dw - c.count || c.first > dh ||
      region.height > dh - c.first) [[unlikely]]
    return fail(GdFailure::BadDraw);
  if (region.width == 0 || region.height == 0) return true;
  GdPlaneCopy plane;
  plane.interleaved = src->samples() == 4;
  plane.x = c.count;
  plane.y = c.first;
  plane.width = region.width;
  plane.height = region.height;
  plane.sx = rx;
  plane.sy = ry;
  plane.source_interleaved = plane.interleaved;
  // Before: what earlier work rendered into either image (render cache) and wrote into a depth or stencil buffer (depth cache) is in
  // memory, and the texture cache holds none of it stale (11.9: the flush after the preamble, the invalidate in its own PIPE_CONTROL).
  if (!src->depth()) {
    plane.destination = GdPlaneMemory{kColorTiling, dst->layout().desc.format, kBpp, dst->layout().row_pitch, dst->address(), dst->layout().size};
    plane.source = GdPlaneMemory{kColorTiling, src->layout().desc.format, kBpp, src->layout().row_pitch, src->address(), src->layout().size};
    return flush_for_planes(s, pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush) && copy_plane(s, plane) &&
           flush_for_planes(s, pc::kRenderTargetCacheFlush);
  }
  // Depth: both buffers' memory must hold their true depth (11.7: a fast clear or rendering with HiZ left it in HiZ), the source's to be
  // read and the destination's for the pixels the copy leaves; then the depth as R32_FLOAT, the stencil planes as R8 through their Y-tiled
  // views, the writes flushed, and the destination's HiZ rebuilt from its memory, which the copy wrote without HiZ.
  if (!resolve_for_sampling(s, *src) || !resolve_for_sampling(s, *dst)) [[unlikely]] return false;
  if (!flush_for_planes(s, pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush)) [[unlikely]] return false;
  plane.destination = GdPlaneMemory{TileMode::Y, format::kR32Float, 4, dst->layout().row_pitch, dst->address(), dst->layout().size};
  plane.source = GdPlaneMemory{TileMode::Y, format::kR32Float, 4, src->layout().row_pitch, src->address(), src->layout().size};
  if (!copy_plane(s, plane)) [[unlikely]] return false;
  dst->tracker().written_without_hiz(0, 0);
  if (dst->has_stencil() && src->has_stencil()) {
    plane.stencil = true;
    plane.destination = GdPlaneMemory{TileMode::Y, format::kR8Unorm, 1, dst->stencil_layout().row_pitch, dst->stencil_address(),
                                      dst->stencil_layout().size};
    plane.source = GdPlaneMemory{TileMode::Y, format::kR8Unorm, 1, src->stencil_layout().row_pitch, src->stencil_address(),
                                 src->stencil_layout().size};
    if (!copy_plane(s, plane)) [[unlikely]] return false;
  }
  return flush_for_planes(s, pc::kRenderTargetCacheFlush) && rebuild_hiz(s, *dst);
}

bool IntelGen6GraphicsDevice::present_3d(IntelGen6GdImage& image) {
  SurfaceLayout target;
  if (!present_layout(present_, &target)) [[unlikely]] return fail(GdFailure::StateRefused, MemStatus::BadArgument);
  const uint32_t sw = image.extent().width, sh = image.extent().height;
  Copy3d copy;
  copy.source = &image.layout();
  copy.source_address = image.address();
  copy.width = sw < present_.width ? sw : present_.width;
  copy.height = sh < present_.height ? sh : present_.height;
  copy.destination = &target;
  copy.destination_address = present_.address;
  drop_batch();
  bool ok = emit_unit([&](IntelMemCommandWriter& cw) { return build_copy_3d(cw, copy); });
  // The copy written back before the display reads it (11.9: the flush after the preamble, with a CS stall).
  ok = ok && emit_unit([&](IntelMemCommandWriter& cw) {
    PipeControl flush;
    flush.flags = pc::kRenderTargetCacheFlush | pc::kCsStall;
    return emit_pipe_control_with_preamble(cw, flush, scratch_.gpu);
  });
  if (!ok) [[unlikely]] {
    drop_batch();
    return false;
  }
  return flush_batch();
}

}  // namespace hardware::intel_gen6
