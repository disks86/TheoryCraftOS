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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Draw.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

namespace L = layout::gen7;
namespace H = layout::gen75;
namespace ib7 = L::gfx3dstate_index_buffer;
namespace ib75 = H::gfx3dstate_index_buffer;
namespace vf = H::gfx3dstate_vf;
namespace vb = L::gfx3dstate_vertex_buffers;
namespace vbs = L::vertex_buffer_state;
namespace ves = L::vertex_element_state;
namespace comp = L::gfx3d_vertex_component_control;
namespace gs7 = L::gfx3dstate_gs;
namespace gs75 = H::gfx3dstate_gs;
namespace smp = L::sampler_state;
namespace smp75 = H::sampler_state;
namespace bc7 = L::sampler_border_color_state;
namespace bc75 = H::sampler_border_color_state;
namespace rss75 = H::render_surface_state;
namespace wm7 = L::gfx3dstate_wm;
namespace wm75 = H::gfx3dstate_wm;
namespace sodl = L::gfx3dstate_so_decl_list;
namespace sod = L::so_decl;
namespace lrm = L::mi_load_register_mem;
namespace srm = L::mi_store_register_mem;
namespace lri = L::mi_load_register_imm;
namespace pred = L::mi_predicate;
namespace prim = L::gfx3dprimitive;
namespace ccp = L::gfx3dstate_cc_state_pointers;

// One encoder serves both generations where the fields sit alike.
static_assert(ib7::kDwords == 3 && ib75::kDwords == 3 && ib7::kHeader == ib75::kHeader && ib7::kIndexFormat.mask() == ib75::kIndexFormat.mask() &&
              ib7::kMocs.mask() == ib75::kMocs.mask());
static_assert(vf::kDwords == 2 && vbs::kDwords == 4 && ves::kDwords == 2 && lrm::kDwords == 3 && srm::kDwords == 3 && prim::kDwords == 7);
static_assert(gs7::kReorderMode.dword == 5 && gs75::kReorderMode.dword == 5 && gs7::kReorderMode.mask() == gs75::kReorderMode.mask());
static_assert(smp::kTcxAddressControlMode.mask() == smp75::kTcxAddressControlMode.mask() &&
              smp::kTcyAddressControlMode.mask() == smp75::kTcyAddressControlMode.mask() &&
              smp::kTczAddressControlMode.mask() == smp75::kTczAddressControlMode.mask() &&
              smp::kMinModeFilter.mask() == smp75::kMinModeFilter.mask() && smp::kMagModeFilter.mask() == smp75::kMagModeFilter.mask() &&
              smp::kMipModeFilter.mask() == smp75::kMipModeFilter.mask() && smp::kBorderColorPointer.mask() == smp75::kBorderColorPointer.mask() &&
              smp::kMaxLod.mask() == smp75::kMaxLod.mask() && smp::kMinLod.mask() == smp75::kMinLod.mask() &&
              smp::kTextureLodBias.mask() == smp75::kTextureLodBias.mask() && smp::kBaseMipLevel.mask() == smp75::kBaseMipLevel.mask() &&
              smp::kShadowFunction.mask() == smp75::kShadowFunction.mask() && smp::kMaximumAnisotropy.mask() == smp75::kMaximumAnisotropy.mask() &&
              smp::kNonNormalizedCoordinateEnable.mask() == smp75::kNonNormalizedCoordinateEnable.mask() && smp::kDwords == 4 && smp75::kDwords == 4);
static_assert(bc7::kDwords == 4 && bc75::kDwords == kBorderColorMaxDwords);
static_assert(wm7::kEarlyDepthStencilControl.mask() == wm75::kEarlyDepthStencilControl.mask());
static_assert(comp::kStoreSrc == 1 && comp::kStore0 == 2 && comp::kStore1Fp == 3 && comp::kStore1Int == 4);
static_assert(comp::kWrap == uint32_t(Wrap::Wrap) && comp::kClamp == uint32_t(Wrap::Clamp) && comp::kCube == uint32_t(Wrap::Cube) &&
              comp::kMirrorOnce == uint32_t(Wrap::MirrorOnce));
static_assert(comp::kRed == uint32_t(Swizzle::Red) && comp::kAlpha == uint32_t(Swizzle::Alpha) && comp::kOne == uint32_t(Swizzle::One));

uint32_t header(uint32_t base, uint32_t dwords, uint32_t bias) { return base | (dwords - bias); }

// All or nothing: the commands go to a local buffer first.
template <uint32_t N>
struct Local {
  uint32_t space[N] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space, N)};
  [[nodiscard]] MemStatus commit(IntelMemCommandWriter& out) {
    if (!w.ok()) [[unlikely]] return MemStatus::NoSpace;
    if (!out.room(w.count())) [[unlikely]] return MemStatus::NoSpace;
    return out.emit(ArrayView<const uint32_t>(space, w.count())) ? MemStatus::Ok : MemStatus::NoSpace;
  }
};

// Format lookups over the generated Formats companion (constexpr, so a misspelt name fails the build).
constexpr bool same(const char* a, const char* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}
constexpr uint16_t format_value(const char* name) {
  for (const formats::Format& f : formats::kFormats) {
    if (same(f.name, name)) return f.value;
  }
  return 0xffff;
}
const formats::Format* find_format(uint16_t value) {
  for (const formats::Format& f : formats::kFormats) {
    if (f.value == value) return &f;
  }
  return nullptr;
}
uint8_t chip_bit(const Gen7Variant& v) { return v.hsw() ? formats::kHsw : v.byt() ? formats::kByt : formats::kIvb; }

// Components named before the '_' (R, G, B, A); integer formats end in _UINT or _SINT.
uint32_t components_of(const char* name) {
  uint32_t n = 0;
  for (const char* p = name; *p && *p != '_'; ++p) n += (*p == 'R') | (*p == 'G') | (*p == 'B') | (*p == 'A');
  return n;
}
bool integer_name(const char* name) {
  const char* p = name;
  while (*p && *p != '_') ++p;
  return same(p, "_UINT") || same(p, "_SINT");
}

struct FixupEntry {
  uint16_t format;
  uint16_t fetch;
  VertexFixup fixup;
  bool swap;
  bool alpha_one;
};
constexpr uint16_t kRgb10A2Uint = format_value("R10G10B10A2_UINT");
constexpr FixupEntry kFixups[] = {
    {format_value("R10G10B10A2_SNORM"), kRgb10A2Uint, VertexFixup::Snorm, false, false},
    {format_value("R10G10B10A2_USCALED"), kRgb10A2Uint, VertexFixup::Uscaled, false, false},
    {format_value("R10G10B10A2_SSCALED"), kRgb10A2Uint, VertexFixup::Sscaled, false, false},
    {format_value("R10G10B10A2_SINT"), kRgb10A2Uint, VertexFixup::Sint, false, false},
    {format_value("B10G10R10A2_UNORM"), kRgb10A2Uint, VertexFixup::Unorm, true, false},
    {format_value("B10G10R10A2_SNORM"), kRgb10A2Uint, VertexFixup::Snorm, true, false},
    {format_value("B10G10R10A2_USCALED"), kRgb10A2Uint, VertexFixup::Uscaled, true, false},
    {format_value("B10G10R10A2_SSCALED"), kRgb10A2Uint, VertexFixup::Sscaled, true, false},
    {format_value("B10G10R10A2_UINT"), kRgb10A2Uint, VertexFixup::Uint, true, false},
    {format_value("B10G10R10A2_SINT"), kRgb10A2Uint, VertexFixup::Sint, true, false},
    {format_value("R8G8B8_UINT"), format_value("R8G8B8A8_UINT"), VertexFixup::None, false, true},
    {format_value("R8G8B8_SINT"), format_value("R8G8B8A8_SINT"), VertexFixup::None, false, true},
    {format_value("R16G16B16_UINT"), format_value("R16G16B16A16_UINT"), VertexFixup::None, false, true},
    {format_value("R16G16B16_SINT"), format_value("R16G16B16A16_SINT"), VertexFixup::None, false, true},
};
constexpr bool fixups_named() {
  for (const FixupEntry& e : kFixups) {
    if (e.format == 0xffff || e.fetch == 0xffff) return false;
  }
  return kRgb10A2Uint == 196;
}
static_assert(fixups_named(), "every fix-up format is in the Formats companion");

}  // namespace

// --- Primitive restart --------------------------------------------------------------------------------------------------------------

uint32_t index_bytes(IndexFormat format) {
  constexpr uint32_t kBytes[3] = {1, 2, 4};
  const uint32_t i = static_cast<uint32_t>(format);
  return i < 3 ? kBytes[i] : 0;
}

uint32_t all_ones_index(IndexFormat format) {
  constexpr uint32_t kOnes[3] = {0xffu, 0xffffu, 0xffffffffu};
  const uint32_t i = static_cast<uint32_t>(format);
  return i < 3 ? kOnes[i] : 0;
}

MemStatus emit_index_buffer(IntelMemCommandWriter& w, const Gen7Variant& variant, const IndexBuffer& ib, const PrimitiveRestart& restart,
                            bool* software_restart) {
  *software_restart = false;
  const uint32_t size = index_bytes(ib.format);
  if (size == 0 || ib.bytes == 0 || (ib.bytes % size) != 0 || (ib.address % size) != 0 || !ib7::kMocs.fits(ib.mocs)) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (ib.address > 0xffffffffu - (ib.bytes - 1)) [[unlikely]] return MemStatus::BadArgument;
  const bool native_cut = restart.enable && restart.cut_index == all_ones_index(ib.format);
  Local<kIndexBufferMaxDwords> l;
  uint32_t dw0 = header(ib7::kHeader, ib7::kDwords, ib7::kBias) | ib7::kIndexFormat.place(static_cast<uint32_t>(ib.format)) |
                 ib7::kMocs.place(ib.mocs);
  if (!variant.hsw() && native_cut) dw0 |= ib7::kCutIndexEnable.place(1);
  const uint32_t cmd[ib7::kDwords] = {dw0, ib.address, ib.address + ib.bytes - 1};   // the end address is inclusive
  (void)l.w.emit(ArrayView<const uint32_t>(cmd, ib7::kDwords));
  if (variant.hsw()) {
    const uint32_t v[vf::kDwords] = {header(vf::kHeader, vf::kDwords, vf::kBias) | vf::kIndexedDrawCutIndexEnable.place(restart.enable ? 1 : 0),
                                     restart.cut_index};
    (void)l.w.emit(ArrayView<const uint32_t>(v, vf::kDwords));
  } else {
    *software_restart = restart.enable && !native_cut;
  }
  const MemStatus st = l.commit(w);
  if (st != MemStatus::Ok) [[unlikely]] *software_restart = false;
  return st;
}

// --- Vertex buffers and formats -----------------------------------------------------------------------------------------------------

uint32_t vertex_buffer_allocation(const Gen7Variant& variant, uint32_t bytes) {
  const uint32_t extra = variant.ivb() ? 2u : 0u;
  return bytes > 0xffffffffu - extra ? 0xffffffffu : bytes + extra;
}

MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const VertexBuffer> buffers) {
  if (buffers.size() == 0 || buffers.size() > kMaxVertexBuffers) [[unlikely]] return MemStatus::BadArgument;
  uint64_t used = 0;
  for (const VertexBuffer& b : buffers) {
    if (b.index >= kMaxVertexBuffers || (used >> b.index) & 1u || b.pitch > kMaxVertexPitch || !vbs::kMocs.fits(b.mocs)) [[unlikely]] {
      return MemStatus::BadArgument;
    }
    used |= uint64_t{1} << b.index;
    if (!b.null_buffer && (b.bytes == 0 || b.address > 0xffffffffu - (b.bytes - 1))) [[unlikely]] return MemStatus::BadArgument;
  }
  const uint32_t dwords = 1 + vbs::kDwords * static_cast<uint32_t>(buffers.size());
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  bool ok = w.emit(header(vb::kHeader, dwords, vb::kBias));
  for (const VertexBuffer& b : buffers) {
    const uint32_t dw0 = vbs::kVertexBufferIndex.place(b.index) | vbs::kBufferPitch.place(b.pitch) | vbs::kAddressModifyEnable.place(1) |
                         vbs::kMocs.place(b.mocs) | vbs::kNullVertexBuffer.place(b.null_buffer ? 1 : 0) |
                         vbs::kBufferAccessType.place(b.per_instance ? vbs::kBufferAccessType_Instancedata : vbs::kBufferAccessType_Vertexdata);
    const uint32_t s[vbs::kDwords] = {dw0, b.null_buffer ? 0u : b.address, b.null_buffer ? 0u : b.address + b.bytes - 1,
                                      b.per_instance ? b.step_rate : 0u};
    ok &= w.emit(ArrayView<const uint32_t>(s, vbs::kDwords));
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus vertex_fetch(const Gen7Variant& variant, uint16_t format, VertexFetch* out) {
  const formats::Format* f = find_format(format);
  if (!f) [[unlikely]] return MemStatus::BadArgument;
  VertexFetch r;
  r.format = format;
  if (!variant.hsw()) {
    // Section 11: Ivy Bridge and Bay Trail fetch these in another form (even where the Formats table lists Bay Trail support).
    for (const FixupEntry& e : kFixups) {
      if (e.format != format) continue;
      r.format = e.fetch;
      r.fixup = e.fixup;
      r.swap_red_blue = e.swap;
      r.alpha_one = e.alpha_one;
      *out = r;
      return MemStatus::Ok;
    }
  }
  if ((f->chips[formats::kVertexInput] & chip_bit(variant)) == 0) [[unlikely]] return MemStatus::BadArgument;
  *out = r;
  return MemStatus::Ok;
}

MemStatus encode_vertex_element(const Gen7Variant& variant, const VertexElement& element, uint32_t (&out)[2], VertexFetch* fetch) {
  if (element.buffer >= kMaxVertexBuffers || element.offset >= kMaxVertexPitch) [[unlikely]] return MemStatus::BadArgument;
  VertexFetch f;
  const MemStatus st = vertex_fetch(variant, element.format, &f);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const formats::Format* api = find_format(element.format);
  const uint32_t have = components_of(api->name);
  const bool integer = integer_name(api->name);
  uint32_t control[4];
  for (uint32_t c = 0; c < 4; ++c) control[c] = c < have ? comp::kStoreSrc : comp::kStore0;
  if (have < 4) control[3] = integer ? comp::kStore1Int : comp::kStore1Fp;
  out[0] = ves::kVertexBufferIndex.place(element.buffer) | ves::kValid.place(1) | ves::kSourceElementFormat.place(f.format) |
           ves::kEdgeFlagEnable.place(element.edge_flag ? 1 : 0) | ves::kSourceElementOffset.place(element.offset);
  out[1] = ves::kComponent0Control.place(control[0]) | ves::kComponent1Control.place(control[1]) |
           ves::kComponent2Control.place(control[2]) | ves::kComponent3Control.place(control[3]);
  if (fetch) *fetch = f;
  return MemStatus::Ok;
}

uint32_t gs_reorder_bit(const Gen7Variant& variant) {
  return variant.hsw() ? gs75::kReorderMode.place(gs75::kReorderMode_Trailing) : gs7::kReorderMode.place(gs7::kReorderMode_Trailing);
}

// --- Samplers ------------------------------------------------------------------------------------------------------------------------

uint32_t border_color_alignment(const Gen7Variant& variant, bool integer_format) { return variant.hsw() && integer_format ? 512u : 32u; }

MemStatus encode_sampler(const Gen7Variant& variant, const SamplerDesc& d, uint32_t (&out)[4]) {
  const auto wrap_ok = [](Wrap m) { return static_cast<uint32_t>(m) <= static_cast<uint32_t>(Wrap::MirrorOnce); };
  if (!wrap_ok(d.s) || !wrap_ok(d.t) || !wrap_ok(d.r)) [[unlikely]] return MemStatus::BadArgument;
  if (d.lod_bias_256ths < -16 * 256 || d.lod_bias_256ths >= 16 * 256) [[unlikely]] return MemStatus::BadArgument;
  if (!smp::kMinLod.fits(d.min_lod_256ths) || !smp::kMaxLod.fits(d.max_lod_256ths) || d.base_level > 15) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (d.shadow && d.shadow_function > 7) [[unlikely]] return MemStatus::BadArgument;
  if (d.max_anisotropy < 2 || d.max_anisotropy > 16 || (d.max_anisotropy & 1u)) [[unlikely]] return MemStatus::BadArgument;
  if ((d.border_color % border_color_alignment(variant, d.integer_format)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (static_cast<uint32_t>(d.min) > 2 || static_cast<uint32_t>(d.mag) > 2) [[unlikely]] return MemStatus::BadArgument;
  if (d.mip != MipFilter::None && d.mip != MipFilter::Nearest && d.mip != MipFilter::Linear) [[unlikely]] return MemStatus::BadArgument;

  Wrap s = d.s, t = d.t, r = d.r;
  if (d.target == TextureTarget::Tex1D) t = Wrap::Wrap;   // the hardware looks at T for 1D textures
  if (d.target == TextureTarget::Cube && !variant.hsw()) {
    // Before Haswell: one mode on all three coordinates, CUBE or CLAMP; integer formats misbehave with CUBE.
    const Wrap m = d.cube_seamless && !d.integer_format ? Wrap::Cube : Wrap::Clamp;
    s = t = r = m;
  }
  out[0] = smp::kMinModeFilter.place(static_cast<uint32_t>(d.min)) | smp::kMagModeFilter.place(static_cast<uint32_t>(d.mag)) |
           smp::kMipModeFilter.place(static_cast<uint32_t>(d.mip)) | smp::kBaseMipLevel.place(d.base_level * 2) |
           smp::kTextureLodBias.place(static_cast<uint32_t>(d.lod_bias_256ths) & 0x1fffu) |
           smp::kLodPreclampEnable.place(smp::kLodPreclampEnable_Ogl) |
           smp::kTextureBorderColorMode.place(smp::kTextureBorderColorMode_Dx10Ogl);
  out[1] = smp::kMinLod.place(d.min_lod_256ths) | smp::kMaxLod.place(d.max_lod_256ths) |
           smp::kShadowFunction.place(d.shadow ? d.shadow_function : 0u);
  out[2] = d.border_color;   // bits 31:5, aligned above
  const bool filtering_min = d.min != Filter::Nearest, filtering_mag = d.mag != Filter::Nearest;
  out[3] = smp::kTcxAddressControlMode.place(static_cast<uint32_t>(s)) | smp::kTcyAddressControlMode.place(static_cast<uint32_t>(t)) |
           smp::kTczAddressControlMode.place(static_cast<uint32_t>(r)) |
           smp::kMaximumAnisotropy.place(d.max_anisotropy / 2 - 1) |
           smp::kNonNormalizedCoordinateEnable.place(d.non_normalized ? 1 : 0) |
           smp::kUAddressMinFilterRoundingEnable.place(filtering_min) | smp::kVAddressMinFilterRoundingEnable.place(filtering_min) |
           smp::kRAddressMinFilterRoundingEnable.place(filtering_min) | smp::kUAddressMagFilterRoundingEnable.place(filtering_mag) |
           smp::kVAddressMagFilterRoundingEnable.place(filtering_mag) | smp::kRAddressMagFilterRoundingEnable.place(filtering_mag);
  return MemStatus::Ok;
}

MemStatus encode_border_color(const Gen7Variant& variant, const BorderColor& c, uint32_t (&out)[kBorderColorMaxDwords], uint32_t* dwords) {
  if (c.channels < 1 || c.channels > 4) [[unlikely]] return MemStatus::BadArgument;
  if (c.channel_bits != 8 && c.channel_bits != 16 && c.channel_bits != 32) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t& d : out) d = 0;
  uint32_t v[4] = {c.rgba[0], c.rgba[1], c.rgba[2], c.rgba[3]};
  if (c.integer_format) {
    for (uint32_t i = c.channels; i < 4; ++i) v[i] = i == 3 ? 1u : 0u;   // missing channels 0, a missing alpha 1
  }
  // The float layout (both generations): dwords 0 to 3.
  out[0] = v[0];
  out[1] = v[1];
  out[2] = v[2];
  out[3] = v[3];
  if (!variant.hsw()) {
    *dwords = bc7::kDwords;
    return MemStatus::Ok;
  }
  *dwords = bc75::kDwords;
  if (!c.integer_format) return MemStatus::Ok;
  const auto put = [&](const layout::Field& f, uint32_t value) {
    const uint32_t keep = f.bits >= 32 ? 0xffffffffu : (1u << f.bits) - 1u;
    out[f.dword] |= f.place(value & keep);
  };
  switch (c.channel_bits) {
    case 8:
      put(bc75::kBorderColor8bitRed, v[0]);
      put(bc75::kBorderColor8bitGreen, v[1]);
      put(bc75::kBorderColor8bitBlue, v[2]);
      put(bc75::kBorderColor8bitAlpha, v[3]);
      break;
    case 16:
      put(bc75::kBorderColor16bitRed, v[0]);
      put(bc75::kBorderColor16bitGreen, v[1]);
      put(bc75::kBorderColor16bitBlue, v[2]);
      put(bc75::kBorderColor16bitAlpha, v[3]);
      break;
    default:
      put(bc75::kBorderColor32bitRed, v[0]);
      put(bc75::kBorderColor32bitGreen, v[1]);
      put(bc75::kBorderColor32bitBlue, v[2]);
      put(bc75::kBorderColor32bitAlpha, v[3]);
      break;
  }
  return MemStatus::Ok;
}

// --- Texture swizzle -------------------------------------------------------------------------------------------------------------------

MemStatus apply_texture_swizzle(const Gen7Variant& variant, const Swizzle (&swizzle)[4], uint32_t* dw7, bool* shader_swizzle) {
  *shader_swizzle = false;
  for (Swizzle s : swizzle) {
    const uint32_t v = static_cast<uint32_t>(s);
    if (v == 2 || v == 3 || v > 7) [[unlikely]] return MemStatus::BadArgument;
  }
  const bool identity = swizzle[0] == Swizzle::Red && swizzle[1] == Swizzle::Green && swizzle[2] == Swizzle::Blue && swizzle[3] == Swizzle::Alpha;
  if (!variant.hsw()) {
    *shader_swizzle = !identity;
    return MemStatus::Ok;
  }
  const uint32_t mask = rss75::kShaderChannelSelectRed.mask() | rss75::kShaderChannelSelectGreen.mask() |
                        rss75::kShaderChannelSelectBlue.mask() | rss75::kShaderChannelSelectAlpha.mask();
  static_assert(rss75::kShaderChannelSelectRed.dword == 7 && rss75::kShaderChannelSelectAlpha.dword == 7);
  *dw7 = (*dw7 & ~mask) | rss75::kShaderChannelSelectRed.place(static_cast<uint32_t>(swizzle[0])) |
         rss75::kShaderChannelSelectGreen.place(static_cast<uint32_t>(swizzle[1])) |
         rss75::kShaderChannelSelectBlue.place(static_cast<uint32_t>(swizzle[2])) |
         rss75::kShaderChannelSelectAlpha.place(static_cast<uint32_t>(swizzle[3]));
  return MemStatus::Ok;
}

// --- Pixel shader side effects -----------------------------------------------------------------------------------------------------------

void wm_side_effect_bits(const Gen7Variant& variant, const PixelShaderEffects& ps, uint32_t* dw1, uint32_t* dw2) {
  const uint32_t edsc = ps.force_early_tests ? wm7::kEarlyDepthStencilControl_EdscPreps
                        : ps.side_effects    ? wm7::kEarlyDepthStencilControl_EdscPsexec
                                             : wm7::kEarlyDepthStencilControl_EdscNormal;
  *dw1 = (*dw1 & ~wm7::kEarlyDepthStencilControl.mask()) | wm7::kEarlyDepthStencilControl.place(edsc);
  if (variant.hsw()) {
    const bool uav_only = ps.side_effects && !ps.writable_render_target && !ps.writes_depth;
    *dw2 = (*dw2 & ~wm75::kPsUavOnly.mask()) | wm75::kPsUavOnly.place(uav_only ? wm75::kPsUavOnly_On : wm75::kPsUavOnly_Off);
  }
}

// --- Stream output ---------------------------------------------------------------------------------------------------------------------------

namespace {

MemStatus emit_so_memory(IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&addresses)[kSoBuffers], bool ggtt, bool load) {
  if (mask == 0 || mask > 0xfu) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t n = 0; n < kSoBuffers; ++n) {
    if (((mask >> n) & 1u) && (addresses[n] & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  }
  const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
  if (!w.room(count * 3)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t dw0 = load ? header(lrm::kHeader, lrm::kDwords, lrm::kBias) | (ggtt ? lrm::kUseGlobalGtt.place(1) : 0u)
                            : header(srm::kHeader, srm::kDwords, srm::kBias) | (ggtt ? srm::kUseGlobalGtt.place(1) : 0u);
  bool ok = true;
  for (uint32_t n = 0; n < kSoBuffers; ++n) {
    if (((mask >> n) & 1u) == 0) continue;
    const uint32_t c[3] = {dw0, kSoWriteOffset0 + 4 * n, addresses[n]};
    ok &= w.emit(ArrayView<const uint32_t>(c, 3));
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace

MemStatus emit_so_offsets_load(IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&addresses)[kSoBuffers], bool ggtt) {
  return emit_so_memory(w, mask, addresses, ggtt, true);
}
MemStatus emit_so_offsets_save(IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&addresses)[kSoBuffers], bool ggtt) {
  return emit_so_memory(w, mask, addresses, ggtt, false);
}

MemStatus emit_so_offsets_set(IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&offsets)[kSoBuffers]) {
  if (mask == 0 || mask > 0xfu) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
  if (!w.room(1 + 2 * count)) [[unlikely]] return MemStatus::NoSpace;
  bool ok = w.emit(lri::kHeader | (2 * count - 1));
  for (uint32_t n = 0; n < kSoBuffers; ++n) {
    if (((mask >> n) & 1u) == 0) continue;
    ok &= w.emit(kSoWriteOffset0 + 4 * n);
    ok &= w.emit(offsets[n]);
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_so_decl_list(IntelMemCommandWriter& w, const ArrayView<const SoDecl> (&streams)[kSoStreams], const uint8_t (&buffer_selects)[kSoStreams]) {
  uint64_t rows = 0;
  for (uint32_t s = 0; s < kSoStreams; ++s) {
    if (streams[s].size() > kMaxSoDecls || buffer_selects[s] > 0xfu) [[unlikely]] return MemStatus::BadArgument;
    for (const SoDecl& d : streams[s]) {
      if (d.buffer > 3 || !sod::kRegisterIndex.fits(d.register_index) || !sod::kComponentMask.fits(d.component_mask)) [[unlikely]] {
        return MemStatus::BadArgument;
      }
      if (!d.hole && ((buffer_selects[s] >> d.buffer) & 1u) == 0) [[unlikely]] return MemStatus::BadArgument;
    }
    rows = streams[s].size() > rows ? streams[s].size() : rows;
  }
  const uint32_t dwords = 3 + 2 * static_cast<uint32_t>(rows);
  if (!sodl::kDwordLength.fits(dwords - sodl::kBias)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  const auto decl = [](const SoDecl& d) {
    return sod::kOutputBufferSlot.place(d.buffer) | sod::kHoleFlag.place(d.hole ? 1 : 0) | sod::kRegisterIndex.place(d.register_index) |
           sod::kComponentMask.place(d.component_mask);
  };
  // A padding entry: a hole that skips no component.
  const uint32_t pad = sod::kHoleFlag.place(1);
  bool ok = w.emit(header(sodl::kHeader, dwords, sodl::kBias));
  ok &= w.emit(sodl::kStreamToBufferSelects0.place(buffer_selects[0]) | sodl::kStreamToBufferSelects1.place(buffer_selects[1]) |
               sodl::kStreamToBufferSelects2.place(buffer_selects[2]) | sodl::kStreamToBufferSelects3.place(buffer_selects[3]));
  ok &= w.emit(sodl::kNumEntries0.place(static_cast<uint32_t>(streams[0].size())) | sodl::kNumEntries1.place(static_cast<uint32_t>(streams[1].size())) |
               sodl::kNumEntries2.place(static_cast<uint32_t>(streams[2].size())) | sodl::kNumEntries3.place(static_cast<uint32_t>(streams[3].size())));
  for (uint64_t row = 0; row < rows; ++row) {
    uint32_t e[kSoStreams];
    for (uint32_t s = 0; s < kSoStreams; ++s) e[s] = row < streams[s].size() ? decl(streams[s][row]) : pad;
    ok &= w.emit(L::so_decl_entry::kStream0Decl.place(e[0]) | L::so_decl_entry::kStream1Decl.place(e[1]));
    ok &= w.emit(L::so_decl_entry::kStream2Decl.place(e[2]) | L::so_decl_entry::kStream3Decl.place(e[3]));
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

// --- Indirect draws ----------------------------------------------------------------------------------------------------------------------------

IndirectDraw indexed_indirect_defaults() {
  IndirectDraw d;
  d.indexed = true;
  d.vertex_count = 0;
  d.instance_count = 4;
  d.start = 8;
  d.base_vertex = 12;
  d.start_instance = 16;
  return d;
}

MemStatus emit_indirect_draw(IntelMemCommandWriter& w, const IndirectDraw& d) {
  const uint32_t offsets[5] = {d.vertex_count, d.instance_count, d.start, d.start_instance, d.base_vertex};
  for (uint32_t o : offsets) {
    if ((o & 3u) != 0 || o > 0xffffffffu - d.address) [[unlikely]] return MemStatus::BadArgument;
  }
  if ((d.address & 3u) != 0 || !prim::kPrimitiveTopologyType.fits(d.topology)) [[unlikely]] return MemStatus::BadArgument;
  Local<kIndirectDrawMaxDwords> l;
  const uint32_t dw0 = header(lrm::kHeader, lrm::kDwords, lrm::kBias) | (d.ggtt ? lrm::kUseGlobalGtt.place(1) : 0u);
  const auto load = [&](uint32_t reg, uint32_t offset) {
    const uint32_t c[3] = {dw0, reg, d.address + offset};
    (void)l.w.emit(ArrayView<const uint32_t>(c, 3));
  };
  load(k3dPrimVertexCount, d.vertex_count);
  load(k3dPrimInstanceCount, d.instance_count);
  load(k3dPrimStartVertex, d.start);
  load(k3dPrimStartInstance, d.start_instance);
  if (d.indexed) {
    load(k3dPrimBaseVertex, d.base_vertex);
  } else {
    const uint32_t c[3] = {lri::kHeader | 1u, k3dPrimBaseVertex, 0};
    (void)l.w.emit(ArrayView<const uint32_t>(c, 3));
  }
  uint32_t p[prim::kDwords] = {};
  p[0] = header(prim::kHeader, prim::kDwords, prim::kBias) | prim::kIndirectParameterEnable.place(1) |
         prim::kPredicateEnable.place(d.predicated ? 1 : 0);
  p[1] = prim::kPrimitiveTopologyType.place(d.topology) |
         prim::kVertexAccessType.place(d.indexed ? prim::kVertexAccessType_Random : prim::kVertexAccessType_Sequential);
  (void)l.w.emit(ArrayView<const uint32_t>(p, prim::kDwords));
  return l.commit(w);
}

MemStatus emit_draw_count_predicate(IntelMemCommandWriter& w, uint32_t count_address, bool ggtt, uint32_t index) {
  if ((count_address & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  constexpr uint32_t kSrc0 = 0x2400, kSrc1 = 0x2408;
  Local<kDrawCountPredicateMaxDwords> l;
  const uint32_t set[7] = {lri::kHeader | 5u, kSrc0 + 4, 0, kSrc1, index, kSrc1 + 4, 0};
  (void)l.w.emit(ArrayView<const uint32_t>(set, 7));
  const uint32_t m[3] = {header(lrm::kHeader, lrm::kDwords, lrm::kBias) | (ggtt ? lrm::kUseGlobalGtt.place(1) : 0u), kSrc0, count_address};
  (void)l.w.emit(ArrayView<const uint32_t>(m, 3));
  (void)l.w.emit(pred::kHeader | pred::kLoadOperation.place(pred::kLoadOperation_Loadinv) |
                 pred::kCombineOperation.place(index == 0 ? pred::kCombineOperation_Set : pred::kCombineOperation_And) |
                 pred::kCompareOperation.place(pred::kCompareOperation_SrcsEqual));
  return l.commit(w);
}

// --- End of batch ------------------------------------------------------------------------------------------------------------------------------

MemStatus emit_end_of_batch(IntelMemCommandWriter& w, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant, uint32_t cc_state) {
  if ((cc_state & 63u) != 0 || (variant.hsw() && cc_state == 0)) [[unlikely]] return MemStatus::BadArgument;
  // The PIPE_CONTROL counter of Ivy Bridge's fourth-command rule must not move if nothing is written: work on a copy.
  IntelGen7PipeControl stream = pipe_control;
  Local<kEndOfBatchMaxDwords> l;
  MemStatus st = MemStatus::Ok;
  if (variant.hsw()) {
    PipeControlRequest flush;
    flush.flags = pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kCsStall;
    st = stream.emit(l.w, flush);
    if (st == MemStatus::Ok) {
      const uint32_t c[ccp::kDwords] = {header(ccp::kHeader, ccp::kDwords, ccp::kBias), cc_state | ccp::kMustBeOne.place(1)};
      if (!l.w.emit(ArrayView<const uint32_t>(c, ccp::kDwords))) [[unlikely]] st = MemStatus::NoSpace;
    }
    if (st == MemStatus::Ok) {
      PipeControlRequest rt;
      rt.flags = pc::kRenderTargetFlush | pc::kCsStall;
      st = stream.emit(l.w, rt);
    }
  }
  if (st == MemStatus::Ok) {
    PipeControlRequest stall;
    stall.flags = pc::kStallAtScoreboard | pc::kCsStall;
    st = stream.emit(l.w, stall);
  }
  if (st == MemStatus::Ok) {
    PipeControlRequest isp;
    isp.flags = pc::kIndirectStatePointersDisable | pc::kCsStall;
    st = stream.emit(l.w, isp);
  }
  if (st == MemStatus::Ok && !l.w.emit(mi::kBatchBufferEnd)) [[unlikely]] st = MemStatus::NoSpace;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The batch an even number of dwords long, counted in the caller's stream.
  if (((w.count() + l.w.count()) & 1u) != 0 && !l.w.emit(mi::kNoop)) [[unlikely]] return MemStatus::NoSpace;
  st = l.commit(w);
  if (st == MemStatus::Ok) pipe_control = stream;
  return st;
}

}  // namespace hardware::intel_gen7
