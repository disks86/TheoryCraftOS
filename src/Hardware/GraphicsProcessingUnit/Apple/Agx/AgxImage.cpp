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

#include "AgxImage.hpp"
#include "AgxStructures.hpp"

namespace hardware::agx {

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint32_t minify(uint32_t value, uint32_t level) { return level >= 32 || (value >> level) == 0 ? 1 : value >> level; }
constexpr uint32_t next_pow2(uint32_t value) { return value <= 1 ? 1 : 1u << (32 - __builtin_clz(value - 1)); }
constexpr uint32_t floor_log2(uint32_t value) { return 31 - static_cast<uint32_t>(__builtin_clz(value)); }
constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }

// Sizes past this cannot be an image (2^40 is the GPU address space).
constexpr uint64_t kMaxImageBytes = 1ull << 40;

bool tile_for(uint32_t element_bytes, uint32_t* width, uint32_t* height) {
  switch (element_bytes) {
    case 1: *width = 128; *height = 128; return true;
    case 2: *width = 128; *height = 64; return true;
    case 4: *width = 64; *height = 64; return true;
    case 8: *width = 64; *height = 32; return true;
    case 16: *width = 32; *height = 32; return true;
    case 32: *width = 32; *height = 16; return true;
    case 64: *width = 16; *height = 16; return true;
    default: return false;
  }
}

}  // namespace

const AgxChannelGeometry* agx_channel_geometry(uint8_t channels) {
  for (const AgxChannelGeometry& geometry : kAgxChannelGeometry)
    if (geometry.code == channels) return &geometry;
  return nullptr;
}

const AgxFormatInfo* agx_format(const char* name) {
  if (!name) [[unlikely]] return nullptr;
  for (const AgxFormatInfo& format : kAgxFormats) {
    uint32_t i = 0;
    while (format.name[i] != 0 && format.name[i] == name[i]) ++i;
    if (format.name[i] == 0 && name[i] == 0) return &format;
  }
  return nullptr;
}

bool agx_render_format_bytes(uint8_t render_format, uint32_t* bytes, bool* packed) {
  // Indexed by the render format code of Agx.Formats.md; 0 marks codes with no format (9, 11).
  constexpr uint8_t kBytes[] = {1, 2, 4, 2, 1, 1, 2, 2, 4, 0, 1, 0, 4, 4};
  constexpr bool kPacked[] = {false, false, false, false, false, false, false, false, true, false, false, false, true, true};
  if (render_format >= sizeof(kBytes) || kBytes[render_format] == 0) [[unlikely]] return false;
  *bytes = kBytes[render_format];
  *packed = kPacked[render_format];
  return true;
}

Status agx_plan_image(const AgxImageDesc& desc, AgxImagePlan* out) {
  const AgxChannelGeometry* geometry = agx_channel_geometry(desc.channels);
  if (!geometry) [[unlikely]] return Status::Invalid;
  const bool is_3d = desc.kind == AgxImageKind::D3;
  if (desc.width == 0 || desc.height == 0 || desc.width > kAgxImageMaxDimension || desc.height > kAgxImageMaxDimension ||
      desc.levels == 0 || desc.levels > kAgxImageMaxLevels || desc.layers == 0 || desc.layers > 2048 || desc.depth == 0 ||
      desc.depth > 2048 || (desc.samples != 1 && desc.samples != 2 && desc.samples != 4)) [[unlikely]]
    return Status::Invalid;
  if ((is_3d && desc.layers != 1) || (!is_3d && desc.depth != 1) || (desc.kind == AgxImageKind::D1 && desc.height != 1) ||
      (desc.kind == AgxImageKind::Cube && (desc.layers % 6 != 0 || desc.width != desc.height))) [[unlikely]]
    return Status::Invalid;
  if (desc.samples > 1 && (desc.kind != AgxImageKind::D2 || desc.levels != 1 || geometry->compressed)) [[unlikely]] return Status::Invalid;
  if (desc.compressed && !agx_can_compress(desc)) [[unlikely]] return Status::Invalid;

  AgxImagePlan plan;
  plan.layout = desc.layout;
  plan.element_bytes = geometry->bytes * desc.samples;
  plan.block_width = geometry->block_width;
  plan.block_height = geometry->block_height;
  plan.block_compressed = geometry->compressed;
  plan.layer_count = is_3d ? desc.depth : desc.layers;
  const uint32_t w = ceil_div(desc.width, geometry->block_width), h = ceil_div(desc.height, geometry->block_height);
  uint32_t largest = desc.width > desc.height ? desc.width : desc.height;
  if (is_3d && desc.mipmapped_depth && desc.depth > largest) largest = desc.depth;
  const uint32_t full_chain = floor_log2(largest) + 1;
  if (desc.levels > full_chain) [[unlikely]] return Status::Invalid;
  plan.levels = desc.levels > 1 ? full_chain : 1;   // 9.3 step 1: a mipmapped image always has the whole chain
  const uint64_t b = plan.element_bytes;

  if (desc.layout == AgxLayout::Linear) {
    if (desc.kind == AgxImageKind::D3 || desc.kind == AgxImageKind::Cube || desc.levels != 1 || desc.samples != 1 || geometry->compressed ||
        desc.compressed) [[unlikely]]
      return Status::Invalid;
    const uint64_t row = static_cast<uint64_t>(w) * b;
    uint64_t stride = desc.linear_stride ? desc.linear_stride : align_up(row, kAgxImageAlignment);
    if (stride == 0 || stride % 16 != 0 || stride < row) [[unlikely]] return Status::Invalid;
    plan.linear_stride = stride;
    AgxLevelPlan& level = plan.level[0];
    level.bytes = stride * h;
    level.width = w;
    level.height = h;
    level.tile_width = level.tile_height = 1;
    level.tiles_per_row = w;
    level.stride_elements = static_cast<uint32_t>(stride / b);
    plan.layer_size = level.bytes;
    plan.layer_stride = align_up(level.bytes, kAgxImageAlignment);
  } else if (desc.layout == AgxLayout::GpuTiled) {
    uint32_t tw = 0, th = 0;
    if (!tile_for(plan.element_bytes, &tw, &th)) [[unlikely]] return Status::Invalid;
    const uint32_t stx = ceil_div(w, tw), sty = ceil_div(h, th);
    const uint64_t sarea = static_cast<uint64_t>(stx) * sty;
    uint32_t p = 0;
    while (p < 32 && minify(w, p) >= tw && minify(h, p) >= th) ++p;
    plan.first_small_level = p;
    uint64_t offset = 0;
    for (uint32_t l = 0; l < plan.levels; ++l) {
      AgxLevelPlan& level = plan.level[l];
      level.offset = offset;
      if (l < p) {
        const uint32_t low = (1u << l) - 1;
        const bool pad_column = (stx & low) != 0, pad_row = (sty & low) != 0;
        uint64_t tiles = sarea >> (2 * l);
        tiles += pad_column ? (sty >> l) : 0;
        tiles += pad_row ? (stx >> l) : 0;
        tiles += (pad_column && pad_row) ? 1 : 0;
        level.bytes = tiles * tw * th * b;
        level.width = minify(w, l);
        level.height = minify(h, l);
        level.tile_width = tw;
        level.tile_height = th;
        level.tiles_per_row = ceil_div(level.width, tw);
        level.stride_elements = level.width + ((geometry->compressed && pad_column) ? 1 : 0);
      } else {
        uint32_t pw, ph;
        if (geometry->compressed) {
          pw = minify(next_pow2(w), l);
          ph = minify(next_pow2(h), l);
        } else {
          pw = minify(next_pow2(minify(w, p)), l - p);
          ph = minify(next_pow2(minify(h, p)), l - p);
        }
        uint32_t side = geometry->compressed ? next_pow2(pw < ph ? pw : ph) : next_pow2(minify(w < h ? w : h, l));
        const uint32_t smaller = pw < ph ? pw : ph;
        if (side > smaller) side = smaller;   // a tile never extends past its power-of-two level
        level.bytes = align_up(static_cast<uint64_t>(pw) * ph * b, kAgxImageAlignment);
        level.width = pw;
        level.height = ph;
        level.tile_width = level.tile_height = side;
        level.tiles_per_row = pw / side;
        level.stride_elements = pw;
      }
      if (level.bytes > kMaxImageBytes) [[unlikely]] return Status::Invalid;
      offset = align_up(offset + level.bytes, kAgxImageAlignment);
    }
    plan.layer_size = offset;
    // 9.3 step 7: page-aligned layers for mipmapped layers above a page (except single-layer colour images), written storage images and
    // layered render targets.
    const bool colour_single = !desc.depth_stencil && plan.layer_count == 1;
    plan.page_aligned_layers = (plan.levels > 1 && plan.layer_size > kAgxPageBytes && !colour_single) || desc.storage_written ||
                               (desc.renderable && plan.layer_count > 1);
    plan.layer_stride = plan.page_aligned_layers ? align_up(plan.layer_size, kAgxPageBytes) : plan.layer_size;
  } else {
    const uint32_t w2 = next_pow2(w), h2 = next_pow2(h);
    uint64_t offset = 0;
    for (uint32_t l = 0; l < plan.levels; ++l) {
      AgxLevelPlan& level = plan.level[l];
      const uint32_t pw = minify(w2, l), ph = minify(h2, l);
      uint32_t side;
      if (geometry->compressed) {
        side = pw < ph ? pw : ph;
      } else {
        const uint32_t a = next_pow2(minify(w, l)), c = next_pow2(minify(h, l));
        side = a < c ? a : c;
      }
      level.offset = offset;
      level.bytes = align_up(static_cast<uint64_t>(pw) * ph * b, kAgxImageAlignment);
      level.width = pw;
      level.height = ph;
      level.tile_width = level.tile_height = side;
      level.tiles_per_row = pw / side;
      level.stride_elements = next_pow2(minify(w, l));
      offset = align_up(offset + level.bytes, kAgxImageAlignment);
    }
    plan.layer_size = offset;
    plan.page_aligned_layers = true;
    plan.layer_stride = align_up(offset, kAgxPageBytes);
  }
  plan.body_bytes = plan.layer_stride * plan.layer_count;
  if (plan.layer_stride > kMaxImageBytes || plan.body_bytes > kMaxImageBytes) [[unlikely]] return Status::Invalid;
  plan.total_bytes = plan.body_bytes;

  if (desc.compressed) {
    plan.compressed = true;
    plan.metadata_offset = plan.body_bytes;
    const uint32_t sx = desc.samples == 4 ? 2 : 1, sy = desc.samples >= 2 ? 2 : 1;
    uint32_t wsa = static_cast<uint32_t>(align_up(static_cast<uint64_t>(desc.width) * sx, 16));
    uint32_t hsa = static_cast<uint32_t>(align_up(static_cast<uint64_t>(desc.height) * sy, 16));
    uint64_t md = 0;
    for (uint32_t l = 0; l < plan.levels; ++l) {
      const uint32_t larger = wsa > hsa ? wsa : hsa, smaller = wsa < hsa ? wsa : hsa;
      if (larger < 16) break;
      plan.metadata_level_offset[l] = md;
      plan.metadata_tiles_x[l] = ceil_div(next_pow2(wsa), 16);
      plan.metadata_tiles_y[l] = ceil_div(next_pow2(hsa), 16);
      md += align_up(static_cast<uint64_t>(plan.metadata_tiles_x[l]) * plan.metadata_tiles_y[l] * 8, kAgxImageAlignment);
      if (smaller >= 16 && plan.compressed_levels == l) plan.compressed_levels = l + 1;
      wsa = (wsa + 1) / 2;
      hsa = (hsa + 1) / 2;
    }
    plan.metadata_layer_stride = md;
    plan.total_bytes = plan.body_bytes + md * plan.layer_count;
    if (plan.total_bytes > kMaxImageBytes) [[unlikely]] return Status::Invalid;
  }
  *out = plan;
  return Status::Ok;
}

bool agx_element_offset(const AgxImagePlan& plan, uint32_t level_index, uint32_t layer, uint32_t x, uint32_t y, uint64_t* offset) {
  if (level_index >= plan.levels || layer >= plan.layer_count) [[unlikely]] return false;
  const AgxLevelPlan& level = plan.level[level_index];
  if (x >= level.width || y >= level.height) [[unlikely]] return false;
  uint64_t within;
  if (plan.layout == AgxLayout::Linear) {
    within = y * plan.linear_stride + static_cast<uint64_t>(x) * plan.element_bytes;
  } else {
    const uint64_t tile = static_cast<uint64_t>(y / level.tile_height) * level.tiles_per_row + x / level.tile_width;
    const uint64_t tile_bytes = static_cast<uint64_t>(level.tile_width) * level.tile_height * plan.element_bytes;
    within = tile * tile_bytes + agx_interleave(x % level.tile_width, y % level.tile_height) * plan.element_bytes;
  }
  if (within + plan.element_bytes > level.bytes) [[unlikely]] return false;
  *offset = static_cast<uint64_t>(layer) * plan.layer_stride + level.offset + within;
  return true;
}

bool agx_can_compress(const AgxImageDesc& desc) {
  const AgxChannelGeometry* geometry = agx_channel_geometry(desc.channels);
  if (!geometry || geometry->compressed || desc.layout != AgxLayout::GpuTiled || desc.storage_written ||
      !(desc.renderable || desc.depth_stencil)) [[unlikely]]
    return false;
  const uint64_t w = static_cast<uint64_t>(desc.width) * (desc.samples == 4 ? 2 : 1);
  const uint64_t h = static_cast<uint64_t>(desc.height) * (desc.samples >= 2 ? 2 : 1);
  return w >= 16 && h >= 16;
}

bool agx_compression_modes(uint32_t bytes_per_sample, uint8_t* uncompressed, uint8_t* solid) {
  switch (bytes_per_sample) {
    case 1: *uncompressed = 0x1f; *solid = 0x60; return true;
    case 2: *uncompressed = 0x3f; *solid = 0x01; return true;
    case 4: *uncompressed = 0x7f; *solid = 0x03; return true;
    case 8:
    case 16: *uncompressed = 0xff; *solid = 0x07; return true;
    default: return false;
  }
}

bool agx_metadata_entry_offset(const AgxImagePlan& plan, uint32_t level, uint32_t layer, uint32_t tx, uint32_t ty, uint64_t* offset) {
  if (!plan.compressed || level >= plan.levels || layer >= plan.layer_count) [[unlikely]] return false;
  const uint32_t width = plan.metadata_tiles_x[level], height = plan.metadata_tiles_y[level];
  if (width == 0 || tx >= width || ty >= height) [[unlikely]] return false;
  const uint32_t m = width < height ? width : height;
  const uint32_t k = m <= 1 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(m - 1));
  const uint32_t mask = (1u << k) - 1;
  const uint32_t major = width > height ? tx : ty;
  const uint64_t index = agx_interleave(tx & mask, ty & mask) + (static_cast<uint64_t>(major & ~mask) << k);
  const uint64_t level_bytes = static_cast<uint64_t>(width) * height * 8;
  if (index * 8 + 8 > level_bytes) [[unlikely]] return false;
  *offset = plan.metadata_offset + static_cast<uint64_t>(layer) * plan.metadata_layer_stride + plan.metadata_level_offset[level] + index * 8;
  return true;
}

Status agx_fast_clear_tile(const AgxImagePlan& plan, const AgxImageDesc& desc, uint32_t level, uint32_t layer, uint32_t tx, uint32_t ty,
                           ConstByteView value, ByteView image) {
  const AgxChannelGeometry* geometry = agx_channel_geometry(desc.channels);
  uint8_t uncompressed = 0, solid = 0;
  if (!geometry || !plan.compressed || level >= plan.compressed_levels || value.size() != plan.element_bytes ||
      !agx_compression_modes(geometry->bytes, &uncompressed, &solid) || image.size() < plan.total_bytes) [[unlikely]]
    return Status::Invalid;
  uint64_t entry = 0;
  if (!agx_metadata_entry_offset(plan, level, layer, tx, ty, &entry)) [[unlikely]] return Status::Invalid;
  // The tile's first element: sample (16 tx, 16 ty) is pixel (16 tx / sx, 16 ty / sy).
  const uint32_t sx = desc.samples == 4 ? 2 : 1, sy = desc.samples >= 2 ? 2 : 1;
  uint64_t body = 0;
  if (!agx_element_offset(plan, level, layer, 16 * tx / sx, 16 * ty / sy, &body)) [[unlikely]] return Status::Invalid;
  ByteView clear;
  ByteView mode;
  if (!image.try_subview(body, 8ull * plan.element_bytes, &clear) || !image.try_subview(entry, 8, &mode)) [[unlikely]] return Status::Invalid;
  for (uint32_t i = 0; i < 8; ++i)
    if (!clear.subview(i * plan.element_bytes).copy_from(value)) [[unlikely]] return Status::Invalid;
  mode.fill(solid);
  return Status::Ok;
}

bool agx_sparse_table_bytes(uint64_t layer_stride, uint32_t layers, uint64_t* folios_per_layer, uint64_t* bytes) {
  if (layer_stride == 0 || layers == 0 || layer_stride > kMaxImageBytes) [[unlikely]] return false;
  const uint64_t folios = layer_stride / kAgxSparseFolioSpan + (layer_stride % kAgxSparseFolioSpan != 0);
  *folios_per_layer = folios;
  *bytes = folios * layers * kAgxSparseFolioBytes;
  return true;
}

bool agx_sparse_entry(uint64_t page_address, bool enabled, uint32_t* out) {
  if (!enabled) {
    *out = 0;
    return true;
  }
  cs::SparseBlock block;
  block.address = page_address;
  block.unknown = true;   // Mesa sets bit 30 with bit 31 (unverified meaning)
  block.enabled = true;
  uint8_t bytes[4];
  if (page_address >= (1ull << 40) || !cs::pack(block, ByteView(bytes, 4))) [[unlikely]] return false;
  *out = static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8 | static_cast<uint32_t>(bytes[2]) << 16 |
         static_cast<uint32_t>(bytes[3]) << 24;
  return true;
}

}  // namespace hardware::agx
