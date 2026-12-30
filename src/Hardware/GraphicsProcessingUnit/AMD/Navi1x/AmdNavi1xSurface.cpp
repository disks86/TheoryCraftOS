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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

using st::Field;

constexpr bool fits(Field f, uint64_t value) { return value <= (f.mask() >> f.shift); }

uint32_t put(Field f, uint64_t value, bool& ok) {
  ok &= fits(f, value);
  return f.place(static_cast<uint32_t>(value));
}

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;

bool address_ok(uint64_t address) { return address < kAddressLimit && address % 256 == 0; }
uint32_t lo8(uint64_t address) { return static_cast<uint32_t>(address >> 8); }
uint32_t hi40(uint64_t address) { return static_cast<uint32_t>(address >> 40) & 0xFFu; }

uint32_t ceil_half(uint32_t bits) { return (bits + 1) / 2; }

// Field names of the CB_COLORn registers, checked against the 11.7 layout.
static_assert(st::kCbColor1Base == st::kCbColor0Base + kColorTargetStride && st::kCbColor7Base == st::kCbColor0Base + 7 * kColorTargetStride,
              "CB_COLORn_BASE every 0x3C bytes");
static_assert(st::kCbColor7DccBase == st::kCbColor0DccBase + 7 * kColorTargetStride, "CB_COLORn_DCC_BASE every 0x3C bytes");
static_assert(st::kCbColor7BaseExt == st::kCbColor0BaseExt + 28 && st::kCbColor7Attrib3 == st::kCbColor0Attrib3 + 28 &&
                  st::kCbColor7DccBaseExt == st::kCbColor0DccBaseExt + 28,
              "the GFX10 extension arrays: one register per target");
static_assert(st::kCbColor0Base == 0x028C60, "11.7");

}  // namespace

// --- swizzle modes --------------------------------------------------------------------------------------------------------------------

Optional<SwizzleInfo> swizzle_info(uint32_t mode) {
  // Per code: kind, block log2, XOR. Codes 12-15 are reserved.
  struct Row {
    bool valid;
    SwizzleInfo info;
  };
  using K = SwizzleKind;
  static constexpr Row kRows[28] = {
      {true, {K::kLinear, 0, false}},   {true, {K::kStandard, 8, false}}, {true, {K::kDisplay, 8, false}},  {true, {K::kRender, 8, false}},
      {true, {K::kDepth, 12, false}},   {true, {K::kStandard, 12, false}}, {true, {K::kDisplay, 12, false}}, {true, {K::kRender, 12, false}},
      {true, {K::kDepth, 16, false}},   {true, {K::kStandard, 16, false}}, {true, {K::kDisplay, 16, false}}, {true, {K::kRender, 16, false}},
      {false, {}},                      {false, {}},                       {false, {}},                      {false, {}},
      {true, {K::kDepth, 16, true}},    {true, {K::kStandard, 16, true}},  {true, {K::kDisplay, 16, true}},  {true, {K::kRender, 16, true}},
      {true, {K::kDepth, 12, true}},    {true, {K::kStandard, 12, true}},  {true, {K::kDisplay, 12, true}},  {true, {K::kRender, 12, true}},
      {true, {K::kDepth, 16, true}},    {true, {K::kStandard, 16, true}},  {true, {K::kDisplay, 16, true}},  {true, {K::kRender, 16, true}},
  };
  if (mode >= 28 || !kRows[mode].valid) [[unlikely]] return {};
  return kRows[mode].info;
}

// --- colour targets -------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> color_register(uint32_t color0_register, uint32_t index) {
  if (index >= kColorTargets) [[unlikely]] return {};
  if (color0_register >= st::kCbColor0Base && color0_register < st::kCbColor0Base + kColorTargetStride && color0_register % 4 == 0) {
    return color0_register + index * kColorTargetStride;
  }
  const uint32_t ext[] = {st::kCbColor0BaseExt, st::kCbColor0CmaskBaseExt, st::kCbColor0FmaskBaseExt, st::kCbColor0DccBaseExt,
                          st::kCbColor0Attrib2, st::kCbColor0Attrib3};
  for (uint32_t r : ext) {
    if (r == color0_register) return r + 4 * index;
  }
  return {};
}

bool color_target_registers(const ColorTargetSetup& c, ColorTargetRegisters* out) {
  if (c.index >= kColorTargets || !address_ok(c.address) || c.tile_swizzle > 0xFF || c.width == 0 || c.height == 0 || c.levels == 0 ||
      c.depth == 0 || c.last_layer < c.first_layer || c.dcc_alignment < 256 || (c.dcc_alignment & (c.dcc_alignment - 1)) != 0 ||
      !swizzle_info(c.color_sw_mode) || (c.fmask && !swizzle_info(c.fmask_sw_mode)) || c.fragments_log2 > c.samples_log2 ||
      (c.dcc && (c.dcc_address >= kAddressLimit || c.dcc_address % 256 != 0)) || (c.fmask && !address_ok(c.fmask_address)) ||
      (c.cmask_address != 0 && !address_ok(c.cmask_address)) || c.fmask_tile_swizzle > 0xFF || c.dcc_max_compressed_block > 2) [[unlikely]] {
    return false;
  }
  using namespace st;
  bool ok = true;
  ColorTargetRegisters l;
  auto reg = [&](uint32_t r0) { return *color_register(r0, c.index); };
  l.add(reg(kCbColor0Base), lo8(c.address) | c.tile_swizzle);
  l.add(reg(kCbColor0BaseExt), kCbColor0BaseExt_Base256b.place(hi40(c.address)));
  l.add(reg(kCbColor0View), put(kCbColor0View_SliceStart, c.first_layer, ok) | put(kCbColor0View_SliceMax, c.last_layer, ok) |
                                put(kCbColor0View_MipLevel, c.mip_level, ok));
  l.add(reg(kCbColor0Info), put(kCbColor0Info_Format, c.format, ok) | put(kCbColor0Info_NumberType, c.number_type, ok) |
                                put(kCbColor0Info_CompSwap, c.comp_swap, ok) | put(kCbColor0Info_Endian, c.endian, ok) |
                                kCbColor0Info_BlendClamp.place(c.blend_clamp) | kCbColor0Info_BlendBypass.place(c.blend_bypass) |
                                kCbColor0Info_Compression.place(c.fmask) | kCbColor0Info_FastClear.place(c.fast_clear) |
                                kCbColor0Info_DccEnable.place(c.dcc));
  l.add(reg(kCbColor0Attrib), put(kCbColor0Attrib_NumSamples, c.samples_log2, ok) | put(kCbColor0Attrib_NumFragments, c.fragments_log2, ok) |
                                  kCbColor0Attrib_ForceDstAlpha1.place(c.force_dst_alpha_1));
  l.add(reg(kCbColor0Attrib2), put(kCbColor0Attrib2_Mip0Width, c.width - 1, ok) | put(kCbColor0Attrib2_Mip0Height, c.height - 1, ok) |
                                   put(kCbColor0Attrib2_MaxMip, c.levels - 1, ok));
  l.add(reg(kCbColor0Attrib3), put(kCbColor0Attrib3_Mip0Depth, c.depth - 1, ok) | put(kCbColor0Attrib3_ResourceType, c.resource_type, ok) |
                                   kCbColor0Attrib3_ResourceLevel.place(1) | kCbColor0Attrib3_ColorSwMode.place(c.color_sw_mode) |
                                   kCbColor0Attrib3_FmaskSwMode.place(c.fmask ? c.fmask_sw_mode : 0) |
                                   kCbColor0Attrib3_CmaskPipeAligned.place(1) | kCbColor0Attrib3_DccPipeAligned.place(c.dcc_pipe_aligned));
  l.add(reg(kCbColor0DccControl),
        kCbColor0DccControl_MaxUncompressedBlockSize.place(en::CbColorDccControlMaxUncompressedBlockSize::kMaxBlockSize256b) |
            put(kCbColor0DccControl_MaxCompressedBlockSize, c.dcc_max_compressed_block, ok) |
            put(kCbColor0DccControl_MinCompressedBlockSize, c.dcc_min_compressed_block, ok) |
            kCbColor0DccControl_Independent64bBlocks.place(c.dcc_independent_64b) |
            kCbColor0DccControl_Independent128bBlocks.place(c.dcc_independent_128b));
  // DCC base: the tile swizzle limited to the DCC alignment.
  const uint64_t dcc_swizzle_mask = (c.dcc_alignment >> 8) - 1;
  l.add(reg(kCbColor0DccBase), c.dcc ? lo8(c.dcc_address) | static_cast<uint32_t>(c.tile_swizzle & dcc_swizzle_mask) : 0);
  l.add(reg(kCbColor0DccBaseExt), c.dcc ? kCbColor0BaseExt_Base256b.place(hi40(c.dcc_address)) : 0);
  l.add(reg(kCbColor0Cmask), lo8(c.cmask_address));
  l.add(reg(kCbColor0CmaskBaseExt), kCbColor0BaseExt_Base256b.place(hi40(c.cmask_address)));
  l.add(reg(kCbColor0Fmask), c.fmask ? lo8(c.fmask_address) | c.fmask_tile_swizzle : 0);
  l.add(reg(kCbColor0FmaskBaseExt), c.fmask ? kCbColor0BaseExt_Base256b.place(hi40(c.fmask_address)) : 0);
  if (!ok || !l.ok) [[unlikely]] return false;
  *out = l;
  return true;
}

// --- depth-stencil --------------------------------------------------------------------------------------------------------------------

bool depth_target_registers(const DepthTargetSetup& d, DepthTargetRegisters* out) {
  if (!address_ok(d.address) || (d.stencil && !address_ok(d.stencil_address)) || d.width == 0 || d.height == 0 || d.levels == 0 ||
      d.last_layer < d.first_layer || d.last_layer > 0x1FFF || !swizzle_info(d.sw_mode) ||
      (d.stencil && !swizzle_info(d.stencil_sw_mode)) || (d.htile && d.stencil && d.levels > 1)) [[unlikely]] {
    return false;
  }
  if (d.htile) {
    MetaBlockInput m;
    m.kind = MetaKind::kDepthStencil;
    m.sw_mode = d.sw_mode;
    m.element_log2 = d.z_format == st::en::ZFormat::kZ16 ? 1 : 2;
    m.samples_log2 = d.samples_log2;
    m.pipes_log2 = d.pipes_log2;
    Optional<uint64_t> align = htile_alignment(m);
    if (!align || d.htile_address >= kAddressLimit || d.htile_address % *align != 0) [[unlikely]] return false;
  }
  using namespace st;
  bool ok = true;
  DepthTargetRegisters l;
  l.add(kDbDepthView, kDbDepthView_SliceStart.place(d.first_layer & 0x7FF) | kDbDepthView_SliceStartHi.place(d.first_layer >> 11) |
                          kDbDepthView_SliceMax.place(d.last_layer & 0x7FF) | kDbDepthView_SliceMaxHi.place(d.last_layer >> 11) |
                          kDbDepthView_ZReadOnly.place(d.z_read_only) | kDbDepthView_StencilReadOnly.place(d.stencil_read_only) |
                          put(kDbDepthView_Mipid, d.mip_level, ok));
  // Section 16: 4-sample depth-stencil surfaces with HTILE decompress on 2 Z planes.
  const bool four_sample_ds = d.htile && d.stencil && d.samples_log2 == 2;
  l.add(kDbZInfo, put(kDbZInfo_Format, d.z_format, ok) | put(kDbZInfo_NumSamples, d.samples_log2, ok) | kDbZInfo_SwMode.place(d.sw_mode) |
                      put(kDbZInfo_Maxmip, d.levels - 1, ok) | kDbZInfo_TileSurfaceEnable.place(d.htile) |
                      kDbZInfo_AllowExpclear.place(d.htile && d.allow_expclear) |
                      kDbZInfo_DecompressOnNZplanes.place(four_sample_ds ? 2 : 0));
  l.add(kDbStencilInfo, kDbStencilInfo_Format.place(d.stencil ? en::StencilFormat::kStencil8 : en::StencilFormat::kStencilInvalid) |
                            kDbStencilInfo_SwMode.place(d.stencil ? d.stencil_sw_mode : 0) |
                            kDbStencilInfo_TileStencilDisable.place(d.htile && !d.htile_stencil) |
                            kDbStencilInfo_AllowExpclear.place(d.htile && d.allow_expclear));
  l.add(kDbDepthSizeXy, put(kDbDepthSizeXy_XMax, d.width - 1, ok) | put(kDbDepthSizeXy_YMax, d.height - 1, ok));
  l.add(kDbZReadBase, lo8(d.address));
  l.add(kDbZReadBaseHi, kDbZReadBaseHi_BaseHi.place(hi40(d.address)));
  l.add(kDbZWriteBase, lo8(d.address));
  l.add(kDbZWriteBaseHi, kDbZReadBaseHi_BaseHi.place(hi40(d.address)));
  const uint64_t s = d.stencil ? d.stencil_address : 0;
  l.add(kDbStencilReadBase, lo8(s));
  l.add(kDbStencilReadBaseHi, kDbZReadBaseHi_BaseHi.place(hi40(s)));
  l.add(kDbStencilWriteBase, lo8(s));
  l.add(kDbStencilWriteBaseHi, kDbZReadBaseHi_BaseHi.place(hi40(s)));
  const uint64_t h = d.htile ? d.htile_address : 0;
  l.add(kDbHtileDataBase, lo8(h));
  l.add(kDbHtileDataBaseHi, kDbZReadBaseHi_BaseHi.place(hi40(h)));
  l.add(kDbHtileSurface, d.htile ? kDbHtileSurface_FullCache.place(1) | kDbHtileSurface_PipeAligned.place(1) : 0);
  if (!ok || !l.ok) [[unlikely]] return false;
  *out = l;
  return true;
}

// --- 11.12 metadata block size ----------------------------------------------------------------------------------------------------

bool meta_block(const MetaBlockInput& in, MetaBlock* out) {
  Optional<SwizzleInfo> info = swizzle_info(in.sw_mode);
  if (!info || info->kind == SwizzleKind::kLinear || in.element_log2 > 4 || in.samples_log2 > 3 || in.pipes_log2 > 7 ||
      in.max_frags_log2 > 3 || (in.thick && in.samples_log2 != 0)) [[unlikely]] {
    return false;
  }
  const int32_t e = static_cast<int32_t>(in.element_log2), s = static_cast<int32_t>(in.samples_log2);
  const int32_t p = static_cast<int32_t>(in.pipes_log2), f = static_cast<int32_t>(in.max_frags_log2);
  const int32_t data_block = info->block_log2;
  // The per-kind table of 11.12.
  int32_t meta_elem = 0, cache = 6, comp_block = 8, samples_counted = s < f ? s : f;
  if (in.kind == MetaKind::kDepthStencil) {
    meta_elem = 2;
    cache = 8;
    comp_block = 6 + s + e;
    samples_counted = s;
  } else if (in.kind == MetaKind::kFmask) {
    meta_elem = -1;
    cache = 8;
    comp_block = 6 + s + e;
  }
  const bool z_mode = info->kind == SwizzleKind::kDepth;
  // The 256-byte block in pixel bits, and the compressed block (8 x 8 for depth and FMASK, the 256-byte block for colour).
  int32_t blk256_bits = 8 - e - (z_mode ? s : 0);
  if (blk256_bits < 0) blk256_bits = 0;
  const int32_t comp_bits = in.kind == MetaKind::kColor ? blk256_bits : 6;
  int32_t m;
  if (!in.thick) {
    if (!in.pipe_aligned) {
      m = data_block < 12 ? data_block : 12;
    } else if (info->kind == SwizzleKind::kStandard || info->kind == SwizzleKind::kDisplay) {
      const int32_t a = 8 + p > 12 ? 8 + p : 12;
      m = a < data_block ? a : data_block;
    } else if (p >= 4) {
      const int32_t larger = comp_bits > blk256_bits ? comp_bits : blk256_bits;
      int32_t overlap = p - larger;
      if (overlap < 0) overlap = 0;
      if (e == 4 && s == 3 && overlap > 0) overlap -= 1;
      m = cache + overlap + p > 8 + p ? cache + overlap + p : 8 + p;
    } else {
      m = 8 + p > 12 ? 8 + p : 12;
    }
  } else {
    if (!in.pipe_aligned) {
      m = 12;
    } else {
      // The 256-byte block of a thick mode split in thirds, the width taking the first remainder bit (status file).
      const int32_t blk256_width = (blk256_bits + 2) / 3;
      int32_t overlap3d = info->kind == SwizzleKind::kStandard ? 0 : p - blk256_width;
      if (overlap3d < 0) overlap3d = 0;
      m = cache + overlap3d + p;
      if (8 + p > m) m = 8 + p;
      if (12 > m) m = 12;
    }
  }
  if (in.kind == MetaKind::kDepthStencil && 11 + p > m) m = 11 + p;
  const int32_t bits = m + comp_block - e - samples_counted - meta_elem;
  if (bits < 0 || bits > 40) [[unlikely]] return false;
  MetaBlock b;
  b.size_log2 = static_cast<uint32_t>(m);
  const uint32_t ub = static_cast<uint32_t>(bits);
  if (!in.thick) {
    b.width = 1u << ceil_half(ub);
    b.height = 1u << (ub / 2);
    b.depth = 1;
  } else {
    const uint32_t third = ub / 3, rem = ub % 3;
    b.width = 1u << (third + (rem >= 1));
    b.height = 1u << (third + (rem >= 2));
    b.depth = 1u << third;
  }
  *out = b;
  return true;
}

Optional<uint64_t> htile_alignment(const MetaBlockInput& in) {
  MetaBlockInput m = in;
  m.kind = MetaKind::kDepthStencil;
  m.pipe_aligned = true;
  MetaBlock b;
  if (!meta_block(m, &b)) [[unlikely]] return {};
  const uint64_t block = uint64_t{1} << b.size_log2, floor = uint64_t{1} << (in.pipes_log2 + 11);
  return block > floor ? block : floor;
}

// --- 11.12 format modifiers ---------------------------------------------------------------------------------------------------------

namespace {

struct ModField {
  uint8_t shift, bits;
};
constexpr ModField kTileVersion{0, 8}, kTile{8, 5}, kDcc{13, 1}, kDccRetile{14, 1}, kDccPipeAlign{15, 1}, kInd64{16, 1}, kInd128{17, 1},
    kMaxComp{18, 2}, kConstEnc{20, 1}, kPipeXor{21, 3}, kBankXor{24, 3}, kPackers{27, 3}, kRb{30, 3}, kPipe{33, 3};
constexpr uint64_t kUsedBits = (uint64_t{1} << 36) - 1;
constexpr uint64_t kVendorMask = uint64_t{0xFF} << 56;

bool mput(uint64_t& v, ModField f, uint64_t value) {
  if (value >> f.bits != 0) [[unlikely]] return false;
  v |= value << f.shift;
  return true;
}
uint32_t mget(uint64_t v, ModField f) { return static_cast<uint32_t>((v >> f.shift) & ((uint64_t{1} << f.bits) - 1)); }

uint64_t make(uint32_t version, uint32_t tile, uint32_t pipe_xor) {
  Modifier m;
  m.tile_version = version;
  m.tile = tile;
  m.pipe_xor_bits = pipe_xor;
  return *encode_modifier(m);
}

void push(ModifierList& l, uint64_t value) {
  if (l.count < kMaxModifiers) l.values[l.count++] = value;
}

}  // namespace

Optional<uint64_t> encode_modifier(const Modifier& m) {
  uint64_t v = kModifierVendorAmd;
  bool ok = mput(v, kTileVersion, m.tile_version);
  ok &= mput(v, kTile, m.tile);
  ok &= mput(v, kDcc, m.dcc);
  ok &= mput(v, kDccRetile, m.dcc_retile);
  ok &= mput(v, kDccPipeAlign, m.dcc_pipe_align);
  ok &= mput(v, kInd64, m.dcc_independent_64b);
  ok &= mput(v, kInd128, m.dcc_independent_128b);
  ok &= mput(v, kMaxComp, m.dcc_max_compressed_block);
  ok &= mput(v, kConstEnc, m.dcc_constant_encode);
  ok &= mput(v, kPipeXor, m.pipe_xor_bits);
  ok &= mput(v, kBankXor, m.bank_xor_bits);
  ok &= mput(v, kPackers, m.packers);
  ok &= mput(v, kRb, m.rb);
  ok &= mput(v, kPipe, m.pipe);
  if (!ok || m.dcc_max_compressed_block > 2) [[unlikely]] return {};
  return v;
}

Optional<Modifier> decode_modifier(uint64_t v) {
  if ((v & kVendorMask) != kModifierVendorAmd || (v & ~kVendorMask & ~kUsedBits) != 0) [[unlikely]] return {};
  Modifier m;
  m.tile_version = mget(v, kTileVersion);
  m.tile = mget(v, kTile);
  m.dcc = mget(v, kDcc);
  m.dcc_retile = mget(v, kDccRetile);
  m.dcc_pipe_align = mget(v, kDccPipeAlign);
  m.dcc_independent_64b = mget(v, kInd64);
  m.dcc_independent_128b = mget(v, kInd128);
  m.dcc_max_compressed_block = mget(v, kMaxComp);
  m.dcc_constant_encode = mget(v, kConstEnc);
  m.pipe_xor_bits = mget(v, kPipeXor);
  m.bank_xor_bits = mget(v, kBankXor);
  m.packers = mget(v, kPackers);
  m.rb = mget(v, kRb);
  m.pipe = mget(v, kPipe);
  return m;
}

uint32_t pipe_xor_bits(uint32_t pipes_log2, uint32_t block_log2) {
  const uint32_t room = block_log2 > 8 ? block_log2 - 8 : 0;
  return pipes_log2 < room ? pipes_log2 : room;
}

bool modifier_supported(uint64_t value, uint32_t pipes_log2) {
  if (value == kModifierLinear) return true;
  Optional<Modifier> m = decode_modifier(value);
  if (!m) return false;
  Optional<SwizzleInfo> info = swizzle_info(m->tile);
  if (!info || m->bank_xor_bits != 0 || m->packers != 0 || m->rb != 0 || m->pipe != 0 || m->dcc_max_compressed_block > 2) return false;
  const bool t_mode = m->tile >= 16 && m->tile <= 19;
  if (info->xor_mode && !t_mode) {
    if (m->tile_version != tile_version::kGfx10 || m->pipe_xor_bits != pipe_xor_bits(pipes_log2, info->block_log2)) return false;
  } else if (t_mode) {
    if (m->tile_version != tile_version::kGfx9 && m->tile_version != tile_version::kGfx10) return false;
  } else if (m->tile_version != tile_version::kGfx9 || m->pipe_xor_bits != 0) {
    return false;
  }
  if (m->dcc) return m->tile == swizzle::k64kbRX;
  if (m->dcc_retile || m->dcc_pipe_align || m->dcc_independent_64b || m->dcc_independent_128b || m->dcc_constant_encode ||
      m->dcc_max_compressed_block != 0) {
    return false;
  }
  switch (m->tile) {
    case 5: case 6: case 9: case 10: case 17: case 18: case 21: case 22: case 25: case 26: case 27: return true;
    default: return false;
  }
}

bool ModifierList::contains(uint64_t value) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (values[i] == value) return true;
  }
  return false;
}

ModifierList mesa_modifiers(const FormatTraits& format, uint32_t pipes_log2, bool graphics_capable) {
  ModifierList l;
  // GB_ADDR_CONFIG.NUM_PIPES is three bits; PIPE_XOR_BITS too: anything larger leaves linear only.
  if (pipes_log2 <= 7 && !(format.compressed || format.depth_stencil || format.bits_per_pixel > 64)) {
    const uint32_t xor64 = pipe_xor_bits(pipes_log2, 16), xor4 = pipe_xor_bits(pipes_log2, 12);
    if (format.single_plane && graphics_capable) {
      Modifier m;
      m.tile_version = tile_version::kGfx10;
      m.tile = swizzle::k64kbRX;
      m.dcc = m.dcc_constant_encode = m.dcc_pipe_align = m.dcc_independent_128b = true;
      m.dcc_max_compressed_block = 1;
      m.pipe_xor_bits = xor64;
      push(l, *encode_modifier(m));
    }
    push(l, make(tile_version::kGfx10, swizzle::k64kbRX, xor64));
    push(l, make(tile_version::kGfx10, swizzle::k4kbDX, xor4));
    if (format.bits_per_pixel != 32) push(l, make(tile_version::kGfx9, swizzle::k64kbD, 0));
    push(l, make(tile_version::kGfx9, swizzle::k64kbS, 0));
  }
  push(l, kModifierLinear);
  return l;
}

ModifierList display_modifiers(const FormatTraits& format, uint32_t pipes_log2) {
  ModifierList l;
  if (pipes_log2 <= 7 && !(format.compressed || format.depth_stencil || format.bits_per_pixel > 64)) {
    const uint32_t xor64 = pipes_log2;   // "all version 2 entries carry PIPE_XOR_BITS = log2(pipes)"
    Modifier m;
    m.tile_version = tile_version::kGfx10;
    m.tile = swizzle::k64kbRX;
    m.dcc = m.dcc_constant_encode = m.dcc_independent_64b = true;
    m.dcc_max_compressed_block = 0;
    m.pipe_xor_bits = xor64;
    if (Optional<uint64_t> v = encode_modifier(m)) push(l, *v);
    m.dcc_retile = true;
    if (Optional<uint64_t> v = encode_modifier(m)) push(l, *v);
    if (Optional<uint64_t> v = encode_modifier(Modifier{tile_version::kGfx10, swizzle::k64kbRX, false, false, false, false, false, 0, false,
                                                         xor64, 0, 0, 0, 0})) {
      push(l, *v);
    }
    if (Optional<uint64_t> v = encode_modifier(Modifier{tile_version::kGfx10, swizzle::k64kbSX, false, false, false, false, false, 0, false,
                                                         xor64, 0, 0, 0, 0})) {
      push(l, *v);
    }
    if (format.bits_per_pixel == 64) push(l, make(tile_version::kGfx9, swizzle::k64kbD, 0));
    push(l, make(tile_version::kGfx9, swizzle::k64kbS, 0));
  }
  push(l, kModifierLinear);
  return l;
}

}  // namespace hardware::amd_navi1x
