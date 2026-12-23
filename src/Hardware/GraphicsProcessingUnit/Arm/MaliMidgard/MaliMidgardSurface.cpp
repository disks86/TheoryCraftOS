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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::surface {

namespace {

constexpr uint64_t kMaxStride = 0xFFFF'FFFFu;
constexpr uint64_t kMaxImage = uint64_t{1} << 40;   // far above any GPU buffer (the VA range is 4 GiB); keeps every product below 2^64

uint64_t gcd(uint64_t a, uint64_t b) {
  while (b != 0) {
    const uint64_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

uint64_t round_to_multiple(uint64_t v, uint64_t m) { return (v + m - 1) / m * m; }   // m >= 1, v below 2^40

uint32_t alignment_of(const Element& e) {
  return e.alignment != 0 ? e.alignment : static_cast<uint32_t>(math::next_pow2(e.bytes));
}

// Elements per u-interleaved tile edge: 16 pixels, or 4 blocks of a compressed format (9.7).
uint32_t tile_edge(const Element& e) { return e.compressed() ? 4 : kTilePixels; }

struct LevelSize {
  uint32_t width, height, depth;
  uint64_t blocks_x, blocks_y;
};

LevelSize level_size(const ImageDesc& image, uint32_t level) {
  LevelSize s;
  s.width = image.width >> level ? image.width >> level : 1;
  s.height = image.height >> level ? image.height >> level : 1;
  s.depth = image.depth >> level ? image.depth >> level : 1;
  s.blocks_x = math::div_round_up(s.width, image.element.block_width);
  s.blocks_y = math::div_round_up(s.height, image.element.block_height);
  return s;
}

bool valid(const ImageDesc& image) {
  const Element& e = image.element;
  if (image.width == 0 || image.height == 0 || image.depth == 0 || image.layers == 0 || image.levels == 0) [[unlikely]] return false;
  if (image.width > 65536 || image.height > 65536 || image.depth > 65536 || image.layers > 65536) [[unlikely]] return false;
  if (e.bytes == 0 || e.bytes > 64 || e.block_width == 0 || e.block_height == 0 || e.block_width > 16 || e.block_height > 16) [[unlikely]]
    return false;
  if (e.alignment != 0 && (e.alignment > 64 || e.bytes % e.alignment != 0)) [[unlikely]] return false;
  if (!math::is_pow2(image.samples) || image.samples > 16) [[unlikely]] return false;
  const uint32_t largest = image.width > image.height ? (image.width > image.depth ? image.width : image.depth)
                                                      : (image.height > image.depth ? image.height : image.depth);
  if (image.levels > kMaxLevels || image.levels > math::floor_log2(largest) + 1) [[unlikely]] return false;
  if (image.depth > 1 && (image.layers != 1 || image.samples != 1)) [[unlikely]] return false;
  if (image.samples > 1 && image.levels != 1) [[unlikely]] return false;
  if (image.layout == Layout::kAfbc && (e.compressed() || image.depth > 1)) [[unlikely]] return false;
  if (image.crc && (image.layout == Layout::kAfbc || image.layers != 1 || image.samples != 1 || image.depth != 1 || e.compressed()))
      [[unlikely]] return false;
  return true;
}

}  // namespace

Optional<Plan> plan(const ImageDesc& image) {
  if (!valid(image)) [[unlikely]] return {};
  const Element& e = image.element;
  const uint64_t row_multiple = kRowAlignment / gcd(kRowAlignment, alignment_of(e)) * alignment_of(e);   // lcm(64, alignment)
  Plan p;
  p.level_count = image.levels;
  uint64_t cursor = 0;
  for (uint32_t l = 0; l < image.levels; ++l) {
    const LevelSize s = level_size(image, l);
    Level& level = p.levels[l];
    level.width = s.width;
    level.height = s.height;
    level.depth = s.depth;
    cursor = math::align_up_unchecked(cursor, kRowAlignment);
    level.offset = cursor;
    uint64_t row = 0, surface = 0;
    if (image.layout == Layout::kLinear) {
      row = round_to_multiple(s.blocks_x * e.bytes, row_multiple);
      surface = row * s.blocks_y;
    } else if (image.layout == Layout::kUInterleaved) {
      const uint64_t edge = tile_edge(e);
      const uint64_t tile_bytes = edge * edge * e.bytes;
      row = round_to_multiple(math::div_round_up(s.blocks_x, edge) * tile_bytes, row_multiple);
      surface = row * math::div_round_up(s.blocks_y, edge);
    } else {
      const uint64_t blocks_x = math::div_round_up(s.width, kTilePixels);
      const uint64_t blocks = blocks_x * math::div_round_up(s.height, kTilePixels);
      const uint64_t header = blocks * kAfbcHeaderBytesPerBlock;
      row = blocks_x * kAfbcHeaderBytesPerBlock;
      level.afbc_header_bytes = static_cast<uint32_t>(header);   // below 2^32: at most 4096 x 4096 superblocks x 16
      level.afbc_body_offset = math::align_up_unchecked(header, kAfbcAlignment);
      level.afbc_body_bytes = blocks * kTilePixels * kTilePixels * e.bytes;
      surface = math::align_up_unchecked(level.afbc_body_offset + level.afbc_body_bytes, kAfbcAlignment);
    }
    if (row > kMaxStride || surface > kMaxStride) [[unlikely]] return {};
    level.row_stride = static_cast<uint32_t>(row);
    level.surface_stride = surface;
    level.bytes = surface * s.depth * image.samples;
    cursor += level.bytes;
    if (l == 0 && image.crc) {
      p.has_crc = true;
      p.crc_offset = math::align_up_unchecked(cursor, kRowAlignment);
      p.crc_row_stride = static_cast<uint32_t>(math::align_up_unchecked(math::div_round_up(s.width, kTilePixels) * kCrcBytesPerTile, kRowAlignment));
      p.crc_bytes = kCrcHeaderBytes + uint64_t{p.crc_row_stride} * math::div_round_up(s.height, kTilePixels);
      cursor = p.crc_offset + p.crc_bytes;
    }
    if (cursor > kMaxImage) [[unlikely]] return {};
  }
  p.array_stride = math::align_up_unchecked(cursor, kRowAlignment);
  const uint64_t all = p.array_stride * image.layers;
  if (all > kMaxImage) [[unlikely]] return {};
  p.total_bytes = math::align_up_unchecked(all, kImageAlignment);
  return p;
}

Optional<uint64_t> element_offset(const ImageDesc& image, const Plan& plan, uint32_t level, uint32_t layer, uint32_t slice, uint32_t ex,
                                  uint32_t ey) {
  if (image.layout == Layout::kAfbc || level >= plan.level_count || layer >= image.layers) [[unlikely]] return {};
  const Level& l = plan.levels[level];
  const Element& e = image.element;
  const uint64_t blocks_x = math::div_round_up(l.width, e.block_width);
  const uint64_t blocks_y = math::div_round_up(l.height, e.block_height);
  if (ex >= blocks_x || ey >= blocks_y || slice >= l.depth * image.samples) [[unlikely]] return {};
  const uint64_t base = uint64_t{layer} * plan.array_stride + l.offset + uint64_t{slice} * l.surface_stride;
  if (image.layout == Layout::kLinear) return base + uint64_t{ey} * l.row_stride + uint64_t{ex} * e.bytes;
  const uint32_t edge = tile_edge(e);
  const uint64_t tile_bytes = uint64_t{edge} * edge * e.bytes;
  const uint32_t mask = edge - 1;
  const uint32_t index = u_interleaved_index(ex & mask, ey & mask);   // compressed: only bits 0 and 1 of each coordinate (index bits [3:0])
  return base + uint64_t{ey / edge} * l.row_stride + uint64_t{ex / edge} * tile_bytes + uint64_t{index} * e.bytes;
}

bool imported_layout_ok(const Element& e, Layout layout, uint32_t width, uint32_t row_stride, uint64_t base_offset) {
  if (layout == Layout::kAfbc || e.bytes == 0 || e.block_width == 0 || width == 0) [[unlikely]] return false;
  const uint32_t alignment = alignment_of(e);
  if (row_stride % alignment != 0 || base_offset % alignment != 0) [[unlikely]] return false;
  const uint64_t blocks_x = math::div_round_up(width, e.block_width);
  uint64_t needed = blocks_x * e.bytes;
  if (layout == Layout::kUInterleaved) {
    const uint64_t edge = tile_edge(e);
    needed = math::div_round_up(blocks_x, edge) * edge * edge * e.bytes;
  }
  return row_stride >= needed;
}

namespace {

struct AfbcName {
  const char* name;
  AfbcMode mode;
};
constexpr AfbcName kAfbcNames[] = {
    {"R8_UNORM", AfbcMode::kR8},
    {"R8_SRGB", AfbcMode::kR8},
    {"R8G8_UNORM", AfbcMode::kR8G8},
    {"R8G8_SRGB", AfbcMode::kR8G8},
    {"Z16_UNORM", AfbcMode::kR8G8},
    {"R5G6B5_UNORM", AfbcMode::kR5G6B5},
    {"B5G6R5_UNORM", AfbcMode::kR5G6B5},
    {"R4G4B4A4_UNORM", AfbcMode::kR4G4B4A4},
    {"B4G4R4A4_UNORM", AfbcMode::kR4G4B4A4},
    {"R5G5B5A1_UNORM", AfbcMode::kR5G5B5A1},
    {"B5G5R5A1_UNORM", AfbcMode::kR5G5B5A1},
    {"R5G5B5X1_UNORM", AfbcMode::kR5G5B5A1},
    {"B5G5R5X1_UNORM", AfbcMode::kR5G5B5A1},
    {"R8G8B8_UNORM", AfbcMode::kR8G8B8},
    {"R8G8B8_SRGB", AfbcMode::kR8G8B8},
    {"B8G8R8_UNORM", AfbcMode::kR8G8B8},
    {"B8G8R8_SRGB", AfbcMode::kR8G8B8},
    {"R8G8B8A8_UNORM", AfbcMode::kR8G8B8A8},
    {"R8G8B8A8_SRGB", AfbcMode::kR8G8B8A8},
    {"B8G8R8A8_UNORM", AfbcMode::kR8G8B8A8},
    {"B8G8R8A8_SRGB", AfbcMode::kR8G8B8A8},
    {"R8G8B8X8_UNORM", AfbcMode::kR8G8B8A8},
    {"R8G8B8X8_SRGB", AfbcMode::kR8G8B8A8},
    {"B8G8R8X8_UNORM", AfbcMode::kR8G8B8A8},
    {"B8G8R8X8_SRGB", AfbcMode::kR8G8B8A8},
    {"Z24_UNORM_S8_UINT", AfbcMode::kR8G8B8A8},
    {"Z24X8_UNORM", AfbcMode::kR8G8B8A8},
    {"Z32_FLOAT", AfbcMode::kR8G8B8A8},
    {"R10G10B10A2_UNORM", AfbcMode::kR10G10B10A2},
    {"B10G10R10A2_UNORM", AfbcMode::kR10G10B10A2},
    {"R10G10B10X2_UNORM", AfbcMode::kR10G10B10A2},
    {"B10G10R10X2_UNORM", AfbcMode::kR10G10B10A2},
};

bool name_equals(const char* name, const char* text, uint32_t length) {
  uint32_t i = 0;
  for (; i < length; ++i) {
    if (name[i] == '\0' || name[i] != text[i]) return false;
  }
  return name[i] == '\0';
}

}  // namespace

AfbcMode afbc_mode(const char* api, uint32_t length) {
  if (api == nullptr) [[unlikely]] return AfbcMode::kNone;
  for (const AfbcName& entry : kAfbcNames) {
    if (name_equals(entry.name, api, length)) return entry.mode;
  }
  return AfbcMode::kNone;
}

}  // namespace hardware::mali_midgard::surface
