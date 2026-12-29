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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600StateRegisters.hpp"

namespace hardware::amd_r600 {

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Formats.inc"

namespace {

// Data-format codes (the colour list of the StateRegisters companion; the texture and fetch units use the same numbers) and the
// codes only they accept (11.14).
namespace df {
inline constexpr uint8_t k8 = st::kCbColor0Info_Color_8, k4_4 = st::kCbColor0Info_Color_4_4, k16 = st::kCbColor0Info_Color_16,
                         k16f = st::kCbColor0Info_Color_16Float, k8_8 = st::kCbColor0Info_Color_8_8,
                         k5_6_5 = st::kCbColor0Info_Color_5_6_5, k1_5_5_5 = st::kCbColor0Info_Color_1_5_5_5,
                         k4_4_4_4 = st::kCbColor0Info_Color_4_4_4_4, k5_5_5_1 = st::kCbColor0Info_Color_5_5_5_1,
                         k32 = st::kCbColor0Info_Color_32, k32f = st::kCbColor0Info_Color_32Float,
                         k16_16 = st::kCbColor0Info_Color_16_16, k16_16f = st::kCbColor0Info_Color_16_16Float,
                         k8_24 = st::kCbColor0Info_Color_8_24, k24_8 = st::kCbColor0Info_Color_24_8,
                         k10_11_11f = st::kCbColor0Info_Color_10_11_11Float, k2_10_10_10 = st::kCbColor0Info_Color_2_10_10_10,
                         k8_8_8_8 = st::kCbColor0Info_Color_8_8_8_8, kX24_8_32f = st::kCbColor0Info_ColorX24_8_32Float,
                         k32_32 = st::kCbColor0Info_Color_32_32, k32_32f = st::kCbColor0Info_Color_32_32Float,
                         k16x4 = st::kCbColor0Info_Color_16_16_16_16, k16x4f = st::kCbColor0Info_Color_16_16_16_16Float,
                         k32x4 = st::kCbColor0Info_Color_32_32_32_32, k32x4f = st::kCbColor0Info_Color_32_32_32_32Float,
                         kSharedExp = 0x2B, k32_32_32 = 0x2F, k32_32_32f = 0x30, kBc1 = 0x31;
}  // namespace df

static_assert(df::k8_8_8_8 == 0x1A && df::kX24_8_32f == 0x1C && df::k32x4f == 0x23, "data-format codes of the companion");

// Bytes per element (per 4 x 4 block for BC) of each data-format code, 0 where the element is not whole bytes or the code is unused.
constexpr uint8_t kDataFormatBytes[64] = {
    0, 1, 1, 1, 0, 2, 2, 2, 2, 2, 2, 2, 2, 4, 4, 4,      // 0x00-0x0F
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 8, 8, 8, 8,      // 0x10-0x1F
    8, 0, 16, 16, 0, 0, 0, 4, 4, 4, 4, 4, 3, 6, 6, 12,   // 0x20-0x2F (0x27/0x28: 4 bytes per 2 pixels)
    12, 8, 16, 16, 8, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // 0x30-0x3F
};
// Big-endian swap per code (11.14): 1 8-in-16, 2 8-in-32.
constexpr uint8_t kBigEndianSwap[64] = {
    0, 0, 0, 0, 0, 1, 1, 0, 1, 0, 1, 1, 0, 2, 2, 1,      // 16, 16F, 5_6_5, 1_5_5_5, 4_4_4_4, 32, 32F, 16_16
    1, 2, 0, 2, 0, 0, 2, 0, 0, 2, 0, 0, 2, 2, 2, 1,      // 16_16F, 8_24, 24_8, 10_11_11F, 2_10_10_10, X24_8_32F, 32_32, 32_32F, 16x4
    1, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,      // 16x4F, 32x4, 32x4F
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

const AmdR600Channel* first_channel(const AmdR600FormatRow& row) {
  for (uint32_t i = 0; i < row.channel_count && i < 4; ++i) {
    if (row.channels[i].kind != AmdR600ChannelKind::Unused) return &row.channels[i];
  }
  return nullptr;
}
bool kind_signed(AmdR600ChannelKind k) {
  return k == AmdR600ChannelKind::Snorm || k == AmdR600ChannelKind::Sint || k == AmdR600ChannelKind::Sscaled;
}
bool kind_integer(AmdR600ChannelKind k) { return k == AmdR600ChannelKind::Uint || k == AmdR600ChannelKind::Sint; }
bool depth_like_code(uint8_t code) { return code == df::k8_24 || code == df::k24_8 || code == df::kX24_8_32f; }

bool row_in_range(AmdR600FormatId id) { return id < kFormatCount; }

}  // namespace

// --- Tables ---------------------------------------------------------------------------------------------------------------------
bool find_format(StringView name, AmdR600FormatId* out) {
  for (uint32_t i = 0; i < kFormatCount; ++i) {
    if (name == StringView(kFormatRows[i].name)) {
      *out = static_cast<AmdR600FormatId>(i);
      return true;
    }
  }
  return false;
}
const AmdR600FormatRow& format_row(AmdR600FormatId id) { return kFormatRows[row_in_range(id) ? id : 0]; }

template <typename Row>
static bool find_row(const Row* rows, uint32_t count, AmdR600FormatId id, Row* out) {
  for (uint32_t i = 0; i < count; ++i) {
    if (rows[i].format == id) {
      *out = rows[i];
      return true;
    }
  }
  return false;
}
bool texture_row(AmdR600FormatId id, AmdR600TextureRow* out) { return find_row(kTextureRows, kTextureRowCount, id, out); }
bool colour_row(AmdR600FormatId id, AmdR600ColourRow* out) { return find_row(kColourRows, kColourRowCount, id, out); }
bool depth_row(AmdR600FormatId id, AmdR600DepthRow* out) { return find_row(kDepthRows, kDepthRowCount, id, out); }
bool vertex_row(AmdR600FormatId id, AmdR600VertexRow* out) { return find_row(kVertexRows, kVertexRowCount, id, out); }
uint32_t texture_row_count() { return kTextureRowCount; }
uint32_t colour_row_count() { return kColourRowCount; }
uint32_t depth_row_count() { return kDepthRowCount; }
uint32_t vertex_row_count() { return kVertexRowCount; }
bool texture_row_at(uint32_t index, AmdR600TextureRow* out) {
  if (index >= kTextureRowCount) [[unlikely]] return false;
  *out = kTextureRows[index];
  return true;
}
bool colour_row_at(uint32_t index, AmdR600ColourRow* out) {
  if (index >= kColourRowCount) [[unlikely]] return false;
  *out = kColourRows[index];
  return true;
}
bool depth_row_at(uint32_t index, AmdR600DepthRow* out) {
  if (index >= kDepthRowCount) [[unlikely]] return false;
  *out = kDepthRows[index];
  return true;
}
bool vertex_row_at(uint32_t index, AmdR600VertexRow* out) {
  if (index >= kVertexRowCount) [[unlikely]] return false;
  *out = kVertexRows[index];
  return true;
}

// --- Rules ----------------------------------------------------------------------------------------------------------------------
uint8_t derive_data_format(const AmdR600FormatRow& row, AmdR600FormatUse use) {
  switch (row.layout) {
    case AmdR600FormatLayout::Bc1:
    case AmdR600FormatLayout::Bc2:
    case AmdR600FormatLayout::Bc3:
    case AmdR600FormatLayout::Bc4:
    case AmdR600FormatLayout::Bc5:
      // Compressed formats are sampled only (11.14 texture rule 1; colour rule 1 refuses them).
      return use == AmdR600FormatUse::Texture
                 ? static_cast<uint8_t>(df::kBc1 + (static_cast<uint32_t>(row.layout) - static_cast<uint32_t>(AmdR600FormatLayout::Bc1)))
                 : 0;
    case AmdR600FormatLayout::Plain: break;
  }
  const uint32_t n = row.channel_count;
  if (n == 0 || n > 4) [[unlikely]] return 0;
  const AmdR600Channel* first = first_channel(row);
  if (!first) [[unlikely]] return 0;
  const bool fl = first->kind == AmdR600ChannelKind::Float;
  bool equal = true;
  for (uint32_t i = 1; i < n; ++i) equal &= row.channels[i].bits == row.channels[0].bits;
  const uint32_t w = row.channels[0].bits;
  if (equal) {
    const bool three_ok = use == AmdR600FormatUse::Vertex;   // three-channel elements: vertex fetch only (with the 4-channel code)
    switch (w) {
      case 4: return n == 2 ? df::k4_4 : n == 4 ? df::k4_4_4_4 : 0;
      case 8: return n == 1 ? df::k8 : n == 2 ? df::k8_8 : n == 4 || (n == 3 && three_ok) ? df::k8_8_8_8 : 0;
      case 16:
        if (n == 1) return fl ? df::k16f : df::k16;
        if (n == 2) return fl ? df::k16_16f : df::k16_16;
        return n == 4 || three_ok ? (fl ? df::k16x4f : df::k16x4) : 0;
      case 32:
        if (n == 1) return fl ? df::k32f : df::k32;
        if (n == 2) return fl ? df::k32_32f : df::k32_32;
        if (n == 3) return three_ok ? (fl ? df::k32_32_32f : df::k32_32_32) : 0;
        return fl ? df::k32x4f : df::k32x4;
      default: return 0;
    }
  }
  // Unequal channels, named from the most significant field down (11.14 "Component order").
  auto is = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    const uint32_t want[4] = {a, b, c, d};
    for (uint32_t i = 0; i < 4; ++i) {
      if ((i < n ? row.channels[i].bits : 0u) != want[i]) return false;
    }
    return true;
  };
  if (is(5, 6, 5, 0)) return df::k5_6_5;
  if (is(5, 5, 5, 1)) return df::k1_5_5_5;
  if (is(1, 5, 5, 5)) return df::k5_5_5_1;
  if (is(10, 10, 10, 2)) return df::k2_10_10_10;
  if (is(11, 11, 10, 0) && fl) return df::k10_11_11f;
  if (is(9, 9, 9, 5)) return use == AmdR600FormatUse::Texture ? df::kSharedExp : 0;
  if (is(24, 8, 0, 0)) return df::k8_24;
  if (is(8, 24, 0, 0)) return df::k24_8;
  if (is(32, 8, 24, 0)) return df::kX24_8_32f;
  return 0;
}

uint8_t derive_comp_swap(const AmdR600FormatRow& row) {
  // What component (0 R, 1 G, 2 B, 3 A; 4 none) each memory channel holds: the first API component that selects it.
  uint8_t holds[4] = {4, 4, 4, 4};
  for (uint32_t c = 0; c < 4; ++c) {
    const uint8_t s = row.swizzle[c];
    if (s < 4 && holds[s] == 4) holds[s] = static_cast<uint8_t>(c);
  }
  const uint32_t n = row.channel_count;
  auto match = [&](const uint8_t* pattern, uint32_t from, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
      if (holds[from + i] != 4 && holds[from + i] != pattern[i]) return false;
    }
    return true;
  };
  constexpr uint8_t R = 0, G = 1, B = 2, A = 3;
  if (n == 1) {
    const uint8_t std[1] = {R}, alt_rev[1] = {A};
    return match(std, 0, 1) ? 0 : match(alt_rev, 0, 1) ? 3 : 0xFF;
  }
  if (n == 2) {
    const uint8_t p[4][2] = {{R, G}, {R, A}, {G, R}, {A, R}};
    for (uint8_t v = 0; v < 4; ++v) {
      if (match(p[v], 0, 2)) return v;
    }
    return 0xFF;
  }
  if (n == 3) {
    const uint8_t std[3] = {R, G, B}, rev[3] = {B, G, R};
    return match(std, 0, 3) ? 0 : match(rev, 0, 3) ? 2 : 0xFF;
  }
  if (n == 4) {
    // Only the middle two decide (a padding first or last channel takes the place of A).
    const uint8_t p[4][2] = {{G, B}, {G, R}, {B, G}, {R, G}};
    for (uint8_t v = 0; v < 4; ++v) {
      if (match(p[v], 1, 2)) return v;
    }
  }
  return 0xFF;
}

uint8_t derive_number_type(const AmdR600FormatRow& row) {
  if (row.srgb) return st::kCbColor0Info_NumberSrgb;
  const AmdR600Channel* c = first_channel(row);
  if (!c) [[unlikely]] return st::kCbColor0Info_NumberUnorm;
  // Lookup by channel kind: Unused, Unorm, Snorm, Uint, Sint, Uscaled, Sscaled, Float, Fixed.
  constexpr uint8_t kTypes[9] = {0, 0, 1, 4, 5, 0, 0, 7, 0};
  return kTypes[static_cast<uint32_t>(c->kind) % 9];
}

bool derive_blend_bypass(const AmdR600FormatRow& row) {
  const uint8_t type = derive_number_type(row);
  return type == st::kCbColor0Info_NumberUint || type == st::kCbColor0Info_NumberSint ||
         depth_like_code(derive_data_format(row, AmdR600FormatUse::Colour));
}
bool derive_blend_clamp(const AmdR600FormatRow& row) {
  const uint8_t type = derive_number_type(row);
  return !derive_blend_bypass(row) && (type == st::kCbColor0Info_NumberUnorm || type == st::kCbColor0Info_NumberSnorm ||
                                       type == st::kCbColor0Info_NumberSrgb);
}
bool derive_export_norm(const AmdR600FormatRow& row, AmdR600Generation generation) {
  if (row.depth_stencil) return false;
  const AmdR600Channel* c = first_channel(row);
  if (!c) [[unlikely]] return false;
  const bool narrow = c->bits < 12;
  const bool fl = c->kind == AmdR600ChannelKind::Float;
  const bool integer = kind_integer(c->kind);
  if (generation == AmdR600Generation::R6xx) return narrow && !fl && !integer && derive_blend_clamp(row);
  return (narrow && !fl && !integer) || (fl && c->bits <= 16);
}

uint8_t derive_texture_comp_signed(const AmdR600FormatRow& row) {
  if (row.layout == AmdR600FormatLayout::Bc4 || row.layout == AmdR600FormatLayout::Bc5) {
    // BC4/BC5 SNORM: the first one or two components.
    const StringView name(row.name);
    bool snorm = false;
    for (uint64_t i = 0; i + 5 <= name.size(); ++i) snorm |= StringView(name.data() + i, 5) == StringView("SNORM");
    return snorm ? (row.layout == AmdR600FormatLayout::Bc4 ? 0x1 : 0x3) : 0;
  }
  uint8_t mask = 0;
  for (uint32_t i = 0; i < row.channel_count && i < 4; ++i) mask |= static_cast<uint8_t>(kind_signed(row.channels[i].kind) << i);
  return mask;
}
uint8_t derive_texture_num_format(const AmdR600FormatRow& row) {
  const AmdR600Channel* c = first_channel(row);
  return c && kind_integer(c->kind) ? 1 : 0;
}
void derive_texture_dst_sel(const AmdR600FormatRow& row, uint8_t out[4]) {
  if (row.depth_stencil) {
    // 11.14 depth-texture table: the first channel present, replicated (depth X, the stencil of an X24S8 view Y).
    uint8_t first = 0;
    for (uint32_t i = 0; i < row.channel_count && i < 4; ++i) {
      if (row.channels[i].kind != AmdR600ChannelKind::Unused) {
        first = static_cast<uint8_t>(i);
        break;
      }
    }
    for (uint32_t i = 0; i < 4; ++i) out[i] = first;
    return;
  }
  for (uint32_t i = 0; i < 4; ++i) out[i] = row.swizzle[i];
}
uint8_t derive_vertex_num_format(const AmdR600FormatRow& row) {
  const AmdR600Channel* c = first_channel(row);
  if (!c) [[unlikely]] return 0;
  if (kind_integer(c->kind)) return 1;
  return c->kind == AmdR600ChannelKind::Uscaled || c->kind == AmdR600ChannelKind::Sscaled ? 2 : 0;
}
bool derive_vertex_comp_signed(const AmdR600FormatRow& row) {
  const AmdR600Channel* c = first_channel(row);
  return c && kind_signed(c->kind);
}
void derive_vertex_dst_sel(const AmdR600FormatRow& row, uint8_t out[4]) {
  for (uint32_t i = 0; i < 4; ++i) out[i] = row.swizzle[i];
}

void compose_swizzle(const uint8_t format_sel[4], const uint8_t view[4], uint8_t out[4]) {
  for (uint32_t i = 0; i < 4; ++i) {
    const uint8_t v = view[i];
    out[i] = v < 4 ? format_sel[v] : v;
  }
}
uint8_t constant_only_data_format(uint8_t data_format) {
  if (data_format == df::k32x4f || data_format == df::k32_32f) return df::k32f;
  if (data_format == df::k16x4 || data_format == df::k16_16) return df::k32;
  return data_format;
}
uint8_t big_endian_swap(uint8_t data_format) { return kBigEndianSwap[data_format & 63]; }
uint8_t big_endian_vertex_swap(uint32_t channel_bits) { return channel_bits == 16 ? 1 : channel_bits == 32 ? 2 : channel_bits == 64 ? 3 : 0; }
uint32_t data_format_bytes(uint8_t data_format) { return kDataFormatBytes[data_format & 63]; }

// --- Register words -------------------------------------------------------------------------------------------------------------
namespace {
uint32_t word4_of(uint8_t comp_signed, uint8_t num_format, bool degamma, const uint8_t sel[4]) {
  return st::kSqTexResourceWord4_0_FormatCompX.place(comp_signed & 1) | st::kSqTexResourceWord4_0_FormatCompY.place((comp_signed >> 1) & 1) |
         st::kSqTexResourceWord4_0_FormatCompZ.place((comp_signed >> 2) & 1) |
         st::kSqTexResourceWord4_0_FormatCompW.place((comp_signed >> 3) & 1) | st::kSqTexResourceWord4_0_NumFormatAll.place(num_format) |
         st::kSqTexResourceWord4_0_ForceDegamma.place(degamma) | st::kSqTexResourceWord4_0_DstSelX.place(sel[0]) |
         st::kSqTexResourceWord4_0_DstSelY.place(sel[1]) | st::kSqTexResourceWord4_0_DstSelZ.place(sel[2]) |
         st::kSqTexResourceWord4_0_DstSelW.place(sel[3]);
}
}  // namespace

bool texture_format(AmdR600FormatId id, const uint8_t view_swizzle[4], AmdR600TextureFormat* out) {
  AmdR600TextureRow row{};
  if (!row_in_range(id) || !texture_row(id, &row)) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) {
    if (view_swizzle[i] > kSel1) [[unlikely]] return false;
  }
  uint8_t sel[4];
  compose_swizzle(row.dst_sel, view_swizzle, sel);
  const bool constants_only = sel[0] >= kSel0 && sel[1] >= kSel0 && sel[2] >= kSel0 && sel[3] >= kSel0;
  const uint8_t data = constants_only ? constant_only_data_format(row.data_format) : row.data_format;
  out->data_format = data;
  out->word1 = st::kSqTexResourceWord1_0_DataFormat.place(data);
  out->word4 = word4_of(row.comp_signed, row.num_format, row.degamma, sel);
  return true;
}

bool depth_texture_format(AmdR600FormatId id, AmdR600DepthAspect aspect, AmdR600TextureFormat* out) {
  if (!row_in_range(id)) [[unlikely]] return false;
  const AmdR600FormatRow& row = kFormatRows[id];
  if (!row.depth_stencil) [[unlikely]] return false;
  uint8_t data = 0, num = 0, sel = kSelX;
  uint32_t depth_bits = 0;
  bool depth_float = false, stencil = false;
  uint32_t stencil_at = 0;
  for (uint32_t i = 0; i < row.channel_count && i < 4; ++i) {
    const AmdR600Channel& c = row.channels[i];
    if (c.kind == AmdR600ChannelKind::Uint && c.bits == 8) {
      stencil = true;
      stencil_at = i;
    } else if (c.kind == AmdR600ChannelKind::Unorm || c.kind == AmdR600ChannelKind::Float) {
      depth_bits = c.bits;
      depth_float = c.kind == AmdR600ChannelKind::Float;
    }
  }
  // The depth-texture table of 11.14 (24_8, stencil in the low byte, cannot be sampled before Evergreen).
  if (aspect == AmdR600DepthAspect::Depth) {
    if (depth_bits == 16 && !stencil && row.channel_count == 1) data = df::k16;
    else if (depth_bits == 24 && row.channels[0].bits == 24) data = df::k8_24;
    else if (depth_bits == 32 && depth_float && !stencil && row.channel_count == 1) data = df::k32f;
    else if (depth_bits == 32 && depth_float && stencil) data = df::kX24_8_32f;
    else return false;
  } else {
    if (!stencil) [[unlikely]] return false;
    num = 1;
    if (row.channel_count == 1) data = df::k8;
    else if (row.channels[0].bits == 24 && stencil_at == 1) data = df::k8_24, sel = kSelY;
    else if (row.channels[0].bits == 32 && stencil_at == 1) data = df::kX24_8_32f, sel = kSelY;
    else return false;
  }
  const uint8_t sels[4] = {sel, sel, sel, sel};
  out->data_format = data;
  out->word1 = st::kSqTexResourceWord1_0_DataFormat.place(data);
  out->word4 = word4_of(0, num, false, sels);
  return true;
}

bool colour_format(AmdR600FormatId id, AmdR600Generation generation, AmdR600ColourFormat* out) {
  AmdR600ColourRow row{};
  if (!row_in_range(id) || !colour_row(id, &row)) [[unlikely]] return false;
  const bool norm = generation == AmdR600Generation::R7xx ? row.export_norm_r7xx : row.export_norm_r6xx;
  out->info = st::kCbColor0Info_Format.place(row.format_code) | st::kCbColor0Info_NumberType.place(row.number_type) |
              st::kCbColor0Info_CompSwap.place(row.comp_swap) | st::kCbColor0Info_BlendClamp.place(row.blend_clamp) |
              st::kCbColor0Info_BlendBypass.place(row.blend_bypass) | st::kCbColor0Info_SimpleFloat.place(1) |
              st::kCbColor0Info_SourceFormat.place(norm);
  out->export_norm = norm;
  out->blendable = row.blendable;
  out->msaa = row.msaa == AmdR600Msaa::Yes || (row.msaa == AmdR600Msaa::R7xxOnly && generation == AmdR600Generation::R7xx);
  out->integer = row.number_type == st::kCbColor0Info_NumberUint || row.number_type == st::kCbColor0Info_NumberSint;
  out->alpha_test_bypass = out->integer;
  return true;
}

bool depth_format(AmdR600FormatId id, AmdR600DepthFormat* out) {
  AmdR600DepthRow row{};
  if (!row_in_range(id) || !depth_row(id, &row)) [[unlikely]] return false;
  const AmdR600FormatRow& f = kFormatRows[id];
  out->code = row.code;
  out->has_stencil = false;
  for (uint32_t i = 0; i < f.channel_count && i < 4; ++i) out->has_stencil |= f.channels[i].kind == AmdR600ChannelKind::Uint;
  out->is_float = f.channels[0].kind == AmdR600ChannelKind::Float;
  out->depth_bits = f.channels[0].bits;
  return true;
}

namespace {
bool fill_vertex(const AmdR600VertexRow& row, AmdR600VertexFormat* out) {
  const AmdR600FormatRow& f = kFormatRows[row.format];
  uint32_t bits = 0;
  for (uint32_t i = 0; i < f.channel_count && i < 4; ++i) bits += f.channels[i].bits;
  out->data_format = row.data_format;
  out->num_format = row.num_format;
  out->comp_signed = row.comp_signed;
  for (uint32_t i = 0; i < 4; ++i) out->dst_sel[i] = row.dst_sel[i];
  out->fetch_bytes = static_cast<uint8_t>(data_format_bytes(row.data_format));
  out->element_bytes = static_cast<uint8_t>(bits / 8);
  out->vtx_word1 = isa_r6::kSqVtxWord1_DstSelX.place(row.dst_sel[0]) | isa_r6::kSqVtxWord1_DstSelY.place(row.dst_sel[1]) |
                   isa_r6::kSqVtxWord1_DstSelZ.place(row.dst_sel[2]) | isa_r6::kSqVtxWord1_DstSelW.place(row.dst_sel[3]) |
                   isa_r6::kSqVtxWord1_DataFormat.place(row.data_format) | isa_r6::kSqVtxWord1_NumFormatAll.place(row.num_format) |
                   isa_r6::kSqVtxWord1_FormatCompAll.place(row.comp_signed);
  out->resource_word2 = st::kSqVtxConstantWord2_0_DataFormat.place(row.data_format) |
                        st::kSqVtxConstantWord2_0_NumFormatAll.place(row.num_format) |
                        st::kSqVtxConstantWord2_0_FormatCompAll.place(row.comp_signed);
  return out->fetch_bytes != 0;
}
}  // namespace

bool vertex_format(AmdR600FormatId id, AmdR600VertexFormat* out) {
  AmdR600VertexRow row{};
  if (!row_in_range(id) || !vertex_row(id, &row) || !row.vertex) [[unlikely]] return false;
  return fill_vertex(row, out);
}
bool buffer_texture_format(AmdR600FormatId id, AmdR600VertexFormat* out) {
  AmdR600VertexRow row{};
  if (!row_in_range(id) || !vertex_row(id, &row) || !row.buffer_texture) [[unlikely]] return false;
  return fill_vertex(row, out);
}

}  // namespace hardware::amd_r600
