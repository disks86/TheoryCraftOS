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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Metadata.hpp"

namespace hardware::amd_gfx9 {

namespace {

constexpr uint32_t ceil_div(uint32_t value, uint32_t divisor) { return (value + divisor - 1) / divisor; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint64_t bit_mask(uint32_t n) { return n >= 64 ? ~uint64_t{0} : (uint64_t{1} << n) - 1; }

uint32_t gcd(uint32_t a, uint32_t b) {
  while (b != 0) {
    const uint32_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

constexpr uint32_t kTermKindX = 1, kTermKindY = 2, kTermKindZ = 3, kTermKindSample = 4, kTermKindBlock = 5;

bool is_64kb_xor(SwizzleMode mode) {
  const uint32_t m = static_cast<uint32_t>(mode);
  return m >= 24 && m <= 27;
}

}  // namespace

Optional<MetaConfig> meta_config(Chip chip, uint32_t gb_addr_config) {
  MetaConfig config;
  switch (chip) {
    case Chip::kVega10: config = MetaConfig::kGc9_0_1; break;
    case Chip::kVega12: config = MetaConfig::kGc9_2_1; break;
    case Chip::kVega20: config = MetaConfig::kGc9_4_0; break;
    case Chip::kRaven:
    case Chip::kPicasso: config = MetaConfig::kGc9_1_0; break;
    case Chip::kRaven2: config = MetaConfig::kGc9_2_2; break;
    case Chip::kRenoir:
    case Chip::kGreenSardine: config = MetaConfig::kGc9_3_0; break;
    default: return {};   // Arcturus, Aldebaran: no graphics pipe, no metadata
  }
  if (kMetaConfigGbAddrConfig[static_cast<uint32_t>(config)] != gb_addr_config) [[unlikely]] {
    return {};   // a harvested board: the companion has no equations for its SE / RB fields (gap G-METAHARVEST)
  }
  return config;
}

uint32_t metadata_pipe_bits(const AddrConfig& config, SwizzleMode mode, bool pipe_aligned) {
  if (!pipe_aligned) return 0;
  uint32_t bits = min_u32(uint32_t{config.log2_pipes} + config.log2_shader_engines, 5);
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(mode));
  if (info.valid && info.xor_mode) bits = min_u32(bits, info.log2_block - 8);
  return bits;
}

const MetaEquation* find_meta_equation(MetaConfig config, MetaKind kind, const SurfaceLayout& data, bool aligned) {
  const SurfaceInput& in = data.input;
  const uint32_t mode = static_cast<uint32_t>(in.mode);
  const bool mips = in.mip_levels > 1;
  uint8_t want_mode = 0, want_bpe = in.log2_bpe, want_samples = in.log2_samples;
  bool want_mips = mips;
  switch (kind) {
    case MetaKind::kDcc2d:
      if (data.thick || mode < 25 || mode > 27) return nullptr;
      break;
    case MetaKind::kDcc3d:
      if (!data.thick || (mode != 24 && mode != 25) || in.log2_samples != 0) return nullptr;
      want_mode = static_cast<uint8_t>(mode);
      break;
    case MetaKind::kHtile:
      if (data.thick || mode != 24 || (in.log2_bpe != 1 && in.log2_bpe != 2)) return nullptr;
      break;
    case MetaKind::kCmask:
      if (data.thick || !is_64kb_xor(in.mode)) return nullptr;
      want_bpe = 0;
      want_samples = 0;
      want_mips = false;
      break;
  }
  // Gap G-V12META: the aligned Vega 12 equations of the companion give two different 256-byte data blocks (8 x 8 tiles for HTILE
  // and CMASK) the same key (x4 and y4 enter them only as x4 ^ y4), which no compressor can use; every other configuration maps
  // blocks to keys one to one (AmdGfx9MetadataTest). They are refused until the companion is corrected.
  if (config == MetaConfig::kGc9_2_1 && aligned) [[unlikely]] {
    return nullptr;
  }
  for (const MetaEquation& eq : kMetaEquations) {
    if (eq.config == config && eq.kind == kind && eq.mode == want_mode && eq.log2_bpe == want_bpe && eq.log2_samples == want_samples &&
        eq.aligned == aligned && eq.mips == want_mips) {
      return &eq;
    }
  }
  return nullptr;
}

uint64_t meta_nibble_address(const MetaEquation& equation, uint32_t x, uint32_t y, uint32_t z, uint32_t sample, uint64_t block_index) {
  uint64_t out = 0;
  const uint32_t last = equation.bits - 1u;
  for (uint32_t i = 0; i < equation.bits; ++i) {
    const uint32_t word = kMetaTerms[equation.first + i];
    if (i == last) {
      // The final term m<K>: bits K and up of the block index, from this bit upward.
      out |= (block_index >> (word & 31)) << i;
      break;
    }
    uint64_t v = 0;
    for (uint32_t t = 0; t < 4; ++t) {
      const uint32_t term = (word >> (8 * t)) & 0xFF;
      const uint32_t index = term & 31;
      switch (term >> 5) {
        case kTermKindX: v ^= (x >> index) & 1; break;
        case kTermKindY: v ^= (y >> index) & 1; break;
        case kTermKindZ: v ^= (z >> index) & 1; break;
        case kTermKindSample: v ^= (sample >> index) & 1; break;
        case kTermKindBlock: v ^= (block_index >> index) & 1; break;
        default: break;   // no term
      }
    }
    out |= v << i;
  }
  return out;
}

MetaStatus compute_meta_surface(MetaConfig config, MetaKind kind, const SurfaceLayout& data, bool aligned, MetaSurface* out) {
  const MetaEquation* eq = find_meta_equation(config, kind, data, aligned);
  if (eq == nullptr || eq->bits < 2) [[unlikely]] {
    return MetaStatus::kNoEquation;
  }
  MetaSurface m;
  m.equation = eq;
  m.x_extent = data.chain_pitch;
  m.y_extent = data.chain_height;
  m.z_extent = data.thick ? data.chain_depth : data.input.depth;
  m.blocks_per_row = ceil_div(m.x_extent, 1u << eq->log2_block_width);
  m.blocks_per_column = ceil_div(m.y_extent, 1u << eq->log2_block_height);
  m.layers = ceil_div(m.z_extent, 1u << eq->log2_block_depth);
  m.blocks = uint64_t{m.blocks_per_row} * m.blocks_per_column * m.layers;
  m.rest_position = eq->bits - 1u;
  m.rest_shift = kMetaTerms[eq->first + m.rest_position] & 31;
  // The highest key lies in group (blocks - 1) >> K; each group spans 2^L nibbles.
  const uint64_t groups = ((m.blocks - 1) >> m.rest_shift) + 1;
  m.size_bytes = (groups << m.rest_position) >> 1;
  m.pipe_bits = eq->pipe_bits;
  *out = m;
  return MetaStatus::kOk;
}

MetaStatus meta_address(const MetaSurface& meta, const SurfaceLayout& data, const ElementCoord& coord, uint32_t pipe_bank_xor,
                        MetaAddress* out) {
  const SurfaceInput& in = data.input;
  if (meta.equation == nullptr || coord.mip >= in.mip_levels || coord.mip >= kMaxMipLevels) [[unlikely]] {
    return MetaStatus::kBadArgument;
  }
  const MipInfo& mip = data.mips[coord.mip];
  const uint32_t z_limit = in.volume ? mip.depth : in.depth;
  if (coord.x >= mip.width || coord.y >= mip.height || coord.z >= z_limit || coord.sample >= (1u << in.log2_samples)) [[unlikely]] {
    return MetaStatus::kBadArgument;
  }
  if (mip.in_tail && in.mip_levels > 1) [[unlikely]] {
    return MetaStatus::kUnsupported;   // gap G-METAMIP
  }
  const MetaEquation& eq = *meta.equation;
  const uint32_t x = mip.x * data.block.width + coord.x;
  const uint32_t y = mip.y * data.block.height + coord.y;
  const uint32_t z = data.thick ? mip.z * data.block.depth + coord.z : coord.z;
  const uint64_t block_index = uint64_t{z >> eq.log2_block_depth} * meta.blocks_per_row * meta.blocks_per_column +
                               uint64_t{y >> eq.log2_block_height} * meta.blocks_per_row + (x >> eq.log2_block_width);
  const uint64_t nibble = meta_nibble_address(eq, x, y, z, coord.sample, block_index);
  const uint64_t byte = (nibble >> 1) ^ ((uint64_t{pipe_bank_xor} & bit_mask(meta.pipe_bits)) << 8);
  if (byte >= meta.size_bytes) [[unlikely]] {
    return MetaStatus::kBadArgument;
  }
  out->byte = byte;
  out->high_nibble = (nibble & 1) != 0;
  return MetaStatus::kOk;
}

DisplayDcc display_dcc(Chip chip, uint32_t render_backends, uint32_t compute_units, uint32_t log2_bpe) {
  const ChipInfo& info = chip_info(chip);
  if (!info.apu || info.display == Display::kNone || log2_bpe != 2) return DisplayDcc::kNone;
  if (render_backends == 1) return DisplayDcc::kDirect;
  if (compute_units > 4) return DisplayDcc::kRetile;
  return DisplayDcc::kNone;
}

bool dcc_constant_encode(Chip chip, uint8_t rev_id) {
  switch (chip) {
    case Chip::kRenoir:
    case Chip::kGreenSardine: return true;
    case Chip::kRaven:
    case Chip::kPicasso:
    case Chip::kRaven2: return external_revision(chip, rev_id) >= 0x81;
    default: return false;
  }
}

uint32_t cmask_slice_group(Chip chip, uint32_t width, uint32_t height, uint32_t log2_samples) {
  if (width == 0 || height == 0) [[unlikely]] {
    return 1;
  }
  if (chip == Chip::kVega10 || chip == Chip::kVega20) {
    if (log2_samples != 3) return 1;
    const uint32_t c = ceil_div(width, 1024) * ceil_div(height, 1024);
    return 8 / gcd(c, 8);
  }
  if (chip == Chip::kVega12) {
    const uint32_t c = ceil_div(width, 1024) * ceil_div(height, 512);
    return log2_samples == 3 ? 4 / gcd(c, 4) : 2 / gcd(c, 2);
  }
  return 1;
}

uint64_t encode_modifier(const AmdModifier& m) {
  return uint64_t{m.tile_version} | uint64_t{m.tile & 0x1Fu} << 8 | uint64_t{m.dcc} << 13 | uint64_t{m.dcc_retile} << 14 |
         uint64_t{m.dcc_pipe_align} << 15 | uint64_t{m.dcc_independent_64b} << 16 | uint64_t{m.dcc_independent_128b} << 17 |
         uint64_t{m.dcc_max_compressed_block & 3u} << 18 | uint64_t{m.dcc_constant_encode} << 20 |
         uint64_t{m.pipe_xor_bits & 7u} << 21 | uint64_t{m.bank_xor_bits & 7u} << 24 | uint64_t{m.packers & 7u} << 27 |
         uint64_t{m.rb & 7u} << 30 | uint64_t{m.pipe & 7u} << 33 | kModifierVendorAmd << 56;
}

Optional<AmdModifier> decode_modifier(uint64_t value) {
  constexpr uint64_t kFieldMask = bit_mask(36);
  if ((value >> 56) != kModifierVendorAmd || (value & ~(kFieldMask | (uint64_t{0xFF} << 56))) != 0) [[unlikely]] {
    return {};
  }
  AmdModifier m;
  m.tile_version = static_cast<uint8_t>(value & 0xFF);
  m.tile = static_cast<uint8_t>((value >> 8) & 0x1F);
  m.dcc = (value >> 13) & 1;
  m.dcc_retile = (value >> 14) & 1;
  m.dcc_pipe_align = (value >> 15) & 1;
  m.dcc_independent_64b = (value >> 16) & 1;
  m.dcc_independent_128b = (value >> 17) & 1;
  m.dcc_max_compressed_block = static_cast<uint8_t>((value >> 18) & 3);
  m.dcc_constant_encode = (value >> 20) & 1;
  m.pipe_xor_bits = static_cast<uint8_t>((value >> 21) & 7);
  m.bank_xor_bits = static_cast<uint8_t>((value >> 24) & 7);
  m.packers = static_cast<uint8_t>((value >> 27) & 7);
  m.rb = static_cast<uint8_t>((value >> 30) & 7);
  m.pipe = static_cast<uint8_t>((value >> 33) & 7);
  if (m.dcc_max_compressed_block == 3) [[unlikely]] {
    return {};   // 0, 1 and 2 are the defined sizes
  }
  return m;
}

AmdModifier gfx9_modifier(const AddrConfig& config, SwizzleMode mode, const DccChoice& dcc) {
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(mode));
  AmdModifier m;
  m.tile_version = kTileVersionGfx9;
  m.tile = static_cast<uint8_t>(mode);
  if (info.valid && info.xor_mode) {
    m.pipe_xor_bits = static_cast<uint8_t>(pipe_xor_bits(config, info.log2_block));
    m.bank_xor_bits = static_cast<uint8_t>(bank_xor_bits(config, info.log2_block));
  }
  if (dcc.enabled) {
    m.dcc = true;
    m.dcc_pipe_align = dcc.pipe_aligned;
    m.dcc_retile = dcc.retile;
    m.dcc_independent_64b = true;
    m.dcc_max_compressed_block = 0;   // 64 bytes
    m.dcc_constant_encode = dcc.constant_encode;
    m.pipe = config.log2_pipes;
    m.rb = static_cast<uint8_t>(config.log2_shader_engines + config.log2_rbs_per_se);
  }
  return m;
}

}  // namespace hardware::amd_gfx9
