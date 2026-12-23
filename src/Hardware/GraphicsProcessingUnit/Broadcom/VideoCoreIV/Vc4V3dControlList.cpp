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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"

namespace hardware::vc4_v3d {

namespace {
constexpr bool field_inside(uint64_t payload_bytes, packet::Field field) {
  return field.bits >= 1 && field.bits <= 64 && uint64_t{field.lo} + field.bits <= payload_bytes * 8;
}
}  // namespace

uint64_t packet_field_get(ConstByteView payload, packet::Field field, bool* ok) {
  if (!field_inside(payload.size(), field)) [[unlikely]] {
    if (ok) *ok = false;
    return 0;
  }
  uint64_t value = 0;
  const uint32_t first = field.lo / 8, last = (field.lo + field.bits - 1) / 8;
  // Gather the bytes the field touches (at most nine for a 64-bit field off a byte boundary), low byte first.
  uint32_t shift = 0;
  const uint32_t skip = field.lo % 8;
  for (uint32_t byte = first; byte <= last; ++byte) {
    const uint64_t b = payload[byte];
    if (byte == first) {
      value = b >> skip;
      shift = 8 - skip;
    } else {
      if (shift < 64) value |= b << shift;
      shift += 8;
    }
  }
  if (field.bits < 64) value &= (uint64_t{1} << field.bits) - 1;
  return value;
}

bool packet_field_set(ByteView payload, packet::Field field, uint64_t value) {
  if (!field_inside(payload.size(), field)) [[unlikely]] return false;
  if (field.bits < 64 && (value >> field.bits) != 0) [[unlikely]] return false;
  for (uint32_t bit = 0; bit < field.bits; ++bit) {
    const uint32_t at = field.lo + bit;
    const uint8_t mask = static_cast<uint8_t>(1u << (at % 8));
    const uint8_t old = payload[at / 8];
    payload[at / 8] = static_cast<uint8_t>(((value >> bit) & 1) ? (old | mask) : (old & ~mask));
  }
  return true;
}

ByteView Vc4V3dControlList::begin(uint8_t code) {
  const uint8_t length = packet_length(code);
  if (!ok_ || length == 0) [[unlikely]] {
    ok_ = false;
    return ByteView();
  }
  const uint64_t at = bytes_.size();
  if (!bytes_.put8(code) || !bytes_.put_zeros(length - 1u)) [[unlikely]] {
    ok_ = false;
    return ByteView();
  }
  return bytes_.writable_view().subview(at + 1, length - 1u);
}

void Vc4V3dControlList::set(ByteView payload, packet::Field field, uint64_t value) {
  if (!ok_) [[unlikely]] return;
  if (!packet_field_set(payload, field, value)) [[unlikely]] ok_ = false;
}

void Vc4V3dControlList::bare(uint8_t code) { (void)begin(code); }

void Vc4V3dControlList::packet(uint8_t code, ConstByteView payload) {
  if (packet_length(code) == 0 || payload.size() != packet_length(code) - 1u) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView out = begin(code);
  if (ok_) (void)out.copy_from(payload);
}

void Vc4V3dControlList::branch(uint32_t address) {
  ByteView p = begin(packet::kBranch);
  set(p, packet::kBranch_Address, address);
}

void Vc4V3dControlList::branch_to_sub_list(uint32_t address) {
  ByteView p = begin(packet::kBranchToSubList);
  set(p, packet::kBranchToSubList_Address, address);
}

void Vc4V3dControlList::store_full_res(uint32_t address, uint32_t flags) {
  if ((address & 0xf) != 0 || flags > 0xf) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kStoreFullResTileBuffer);
  set(p, packet::kStoreFullResTileBuffer_Address, address >> 4);
  set(p, packet::kStoreFullResTileBuffer_LastTile, (flags >> 3) & 1);
  set(p, packet::kStoreFullResTileBuffer_DisableClearOnWrite, (flags >> 2) & 1);
  set(p, packet::kStoreFullResTileBuffer_DisableZStencilBufferWrite, (flags >> 1) & 1);
  set(p, packet::kStoreFullResTileBuffer_DisableColorBufferWrite, flags & 1);
}

void Vc4V3dControlList::load_full_res(uint32_t address, uint32_t flags) {
  if ((address & 0xf) != 0 || flags > 0x3) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kLoadFullResTileBuffer);
  set(p, packet::kLoadFullResTileBuffer_Address, address >> 4);
  set(p, packet::kLoadFullResTileBuffer_DisableZStencilBufferRead, (flags >> 1) & 1);
  set(p, packet::kLoadFullResTileBuffer_DisableColorBufferRead, flags & 1);
}

void Vc4V3dControlList::store_general(uint16_t bits, uint32_t address, uint32_t flags) {
  if ((address & 0xf) != 0 || flags > 0xf) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kStoreTileBufferGeneral);
  if (!ok_) [[unlikely]] return;
  p[0] = static_cast<uint8_t>(bits);
  p[1] = static_cast<uint8_t>(bits >> 8);
  set(p, packet::kStoreTileBufferGeneral_MemoryBaseAddressOfFrameTileDumpBuffer, address >> 4);
  set(p, packet::kStoreTileBufferGeneral_LastTileOfFrame, (flags >> 3) & 1);
  set(p, packet::kStoreTileBufferGeneral_DisableVgMaskBufferDump, (flags >> 2) & 1);
  set(p, packet::kStoreTileBufferGeneral_DisableZStencilBufferDump, (flags >> 1) & 1);
  set(p, packet::kStoreTileBufferGeneral_DisableColorBufferDump, flags & 1);
}

void Vc4V3dControlList::load_general(uint16_t bits, uint32_t address, uint32_t flags) {
  // The load has no EOF bit (Packets.md note 4), nor the store-only clear disables (bits 13..15) or the swap bit (12).
  if ((address & 0xf) != 0 || flags > 0x7 || (bits & 0xf000) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kLoadTileBufferGeneral);
  if (!ok_) [[unlikely]] return;
  p[0] = static_cast<uint8_t>(bits);
  p[1] = static_cast<uint8_t>(bits >> 8);
  set(p, packet::kLoadTileBufferGeneral_MemoryBaseAddressOfFrameTileDumpBuffer, address >> 4);
  set(p, packet::kLoadTileBufferGeneral_DisableVgMaskBufferLoad, (flags >> 2) & 1);
  set(p, packet::kLoadTileBufferGeneral_DisableZStencilBufferLoad, (flags >> 1) & 1);
  set(p, packet::kLoadTileBufferGeneral_DisableColorBufferLoad, flags & 1);
}

void Vc4V3dControlList::indexed_primitive(uint32_t mode, uint32_t index_type, uint32_t length, uint32_t address, uint32_t max_index) {
  if (mode > packet::kPrimitiveTriangleFan || index_type > packet::kGlIndexedPrimitive_IndexType_V16Bit) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kGlIndexedPrimitive);
  set(p, packet::kGlIndexedPrimitive_PrimitiveMode, mode);
  set(p, packet::kGlIndexedPrimitive_IndexType, index_type);
  set(p, packet::kGlIndexedPrimitive_Length, length);
  set(p, packet::kGlIndexedPrimitive_AddressOfIndicesList, address);
  set(p, packet::kGlIndexedPrimitive_MaximumIndex, max_index);
}

void Vc4V3dControlList::array_primitive(uint32_t mode, uint32_t length, uint32_t first) {
  if (mode > packet::kPrimitiveTriangleFan) [[unlikely]] {
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kGlArrayPrimitive);
  set(p, packet::kGlArrayPrimitive_PrimitiveMode, mode);
  set(p, packet::kGlArrayPrimitive_Length, length);
  set(p, packet::kGlArrayPrimitive_IndexOfFirstVertex, first);
}

void Vc4V3dControlList::primitive_list_format(uint32_t data_type, uint32_t primitive_type) {
  ByteView p = begin(packet::kPrimitiveListFormat);
  set(p, packet::kPrimitiveListFormat_DataType, data_type);
  set(p, packet::kPrimitiveListFormat_PrimitiveType, primitive_type);
}

void Vc4V3dControlList::gl_shader_state(uint32_t word) {
  ByteView p = begin(packet::kGlShaderState);
  set(p, packet::Field{0, 32}, word);   // Packets.md note 1: the whole word
}

void Vc4V3dControlList::configuration_bits(uint32_t bits) {
  ByteView p = begin(packet::kConfigurationBits);
  set(p, packet::Field{0, 24}, bits);
}

void Vc4V3dControlList::flat_shade_flags(uint32_t flags) {
  ByteView p = begin(packet::kFlatShadeFlags);
  set(p, packet::kFlatShadeFlags_FlatShadingFlags, flags);
}

void Vc4V3dControlList::point_size(uint32_t float_bits) {
  ByteView p = begin(packet::kPointSize);
  set(p, packet::kPointSize_PointSize, float_bits);
}

void Vc4V3dControlList::line_width(uint32_t float_bits) {
  ByteView p = begin(packet::kLineWidth);
  set(p, packet::kLineWidth_LineWidth, float_bits);
}

void Vc4V3dControlList::rht_x_boundary(uint16_t boundary) {
  ByteView p = begin(packet::kRhtXBoundary);
  set(p, packet::kRhtXBoundary_RhtPrimitiveXBoundary, boundary);
}

void Vc4V3dControlList::depth_offset(uint16_t factor, uint16_t units) {
  ByteView p = begin(packet::kDepthOffset);
  set(p, packet::kDepthOffset_DepthOffsetFactor, factor);
  set(p, packet::kDepthOffset_DepthOffsetUnits, units);
}

void Vc4V3dControlList::clip_window(uint16_t left, uint16_t bottom, uint16_t width, uint16_t height) {
  ByteView p = begin(packet::kClipWindow);
  set(p, packet::kClipWindow_ClipWindowLeftPixelCoordinate, left);
  set(p, packet::kClipWindow_ClipWindowBottomPixelCoordinate, bottom);
  set(p, packet::kClipWindow_ClipWindowWidthInPixels, width);
  set(p, packet::kClipWindow_ClipWindowHeightInPixels, height);
}

void Vc4V3dControlList::viewport_offset(uint16_t x_s12_4, uint16_t y_s12_4) {
  ByteView p = begin(packet::kViewportOffset);
  set(p, packet::kViewportOffset_ViewportCentreXCoordinate, x_s12_4);
  set(p, packet::kViewportOffset_ViewportCentreYCoordinate, y_s12_4);
}

void Vc4V3dControlList::z_clipping(uint32_t min_float_bits, uint32_t max_float_bits) {
  ByteView p = begin(packet::kZClipping);
  set(p, packet::kZClipping_MinimumZw, min_float_bits);
  set(p, packet::kZClipping_MaximumZw, max_float_bits);
}

void Vc4V3dControlList::clipper_xy_scaling(uint32_t half_width_bits, uint32_t half_height_bits) {
  ByteView p = begin(packet::kClipperXyScaling);
  set(p, packet::kClipperXyScaling_ViewportHalfWidthIn116thOfPixel, half_width_bits);
  set(p, packet::kClipperXyScaling_ViewportHalfHeightIn116thOfPixel, half_height_bits);
}

void Vc4V3dControlList::clipper_z_scaling(uint32_t scale_bits, uint32_t offset_bits) {
  ByteView p = begin(packet::kClipperZScaling);
  set(p, packet::kClipperZScaling_ViewportZScaleZcToZs, scale_bits);
  set(p, packet::kClipperZScaling_ViewportZOffsetZcToZs, offset_bits);
}

void Vc4V3dControlList::tile_binning_mode_config(uint32_t tile_alloc_address, uint32_t tile_alloc_bytes, uint32_t tsda_address, uint8_t width_tiles,
                                                 uint8_t height_tiles, uint8_t flags) {
  ByteView p = begin(packet::kTileBinningModeConfig);
  set(p, packet::kTileBinningModeConfig_TileAllocationMemoryAddress, tile_alloc_address);
  set(p, packet::kTileBinningModeConfig_TileAllocationMemorySize, tile_alloc_bytes);
  set(p, packet::kTileBinningModeConfig_TileStateDataArrayAddress, tsda_address);
  set(p, packet::kTileBinningModeConfig_WidthInTiles, width_tiles);
  set(p, packet::kTileBinningModeConfig_HeightInTiles, height_tiles);
  set(p, packet::Field{112, 8}, flags);
}

void Vc4V3dControlList::tile_rendering_mode_config(uint32_t address, uint16_t width, uint16_t height, uint16_t flags) {
  if (flags >> 13) [[unlikely]] {   // bits 77..79 are not in the description
    ok_ = false;
    return;
  }
  ByteView p = begin(packet::kTileRenderingModeConfig);
  set(p, packet::kTileRenderingModeConfig_MemoryAddress, address);
  set(p, packet::kTileRenderingModeConfig_WidthPixels, width);
  set(p, packet::kTileRenderingModeConfig_HeightPixels, height);
  set(p, packet::Field{64, 13}, flags);
}

void Vc4V3dControlList::clear_colors(uint64_t color, uint32_t z24, uint8_t vg_mask, uint8_t stencil) {
  ByteView p = begin(packet::kClearColors);
  set(p, packet::kClearColors_ClearColor, color);
  set(p, packet::kClearColors_ClearZs, z24);
  set(p, packet::kClearColors_ClearVgMask, vg_mask);
  set(p, packet::kClearColors_ClearStencil, stencil);
}

void Vc4V3dControlList::tile_coordinates(uint8_t column, uint8_t row) {
  ByteView p = begin(packet::kTileCoordinates);
  set(p, packet::kTileCoordinates_TileColumnNumber, column);
  set(p, packet::kTileCoordinates_TileRowNumber, row);
}

void Vc4V3dControlList::gem_handles(uint32_t buffer0, uint32_t buffer1) {
  ByteView p = begin(packet::kGemHandles);
  set(p, packet::kGemHandles_Buffer0, buffer0);
  set(p, packet::kGemHandles_Buffer1, buffer1);
}

}  // namespace hardware::vc4_v3d
