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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRenderList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dTiling.hpp"

namespace hardware::vc4_v3d {

const char* render_list_error_name(RenderListError error) {
  switch (error) {
    case RenderListError::None: return "none";
    case RenderListError::NoStore: return "no store surface";
    case RenderListError::BadTileRange: return "bad tile range";
    case RenderListError::BadAddress: return "misaligned or overflowing address";
    case RenderListError::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

Optional<uint32_t> full_res_tile_address(uint32_t base, uint16_t width, uint8_t x, uint8_t y) {
  const uint64_t offset = uint64_t{kMsaaTileBytes} * (uint64_t{msaa_tiles_per_row(width)} * y + x);
  const uint64_t address = uint64_t{base} + offset;
  if (address > 0xffffffffull) [[unlikely]] return {};
  return static_cast<uint32_t>(address);
}

namespace {

constexpr bool aligned16(uint32_t address) { return (address & 0xf) == 0; }

bool surface_ok(const RenderSurface& surface, const RenderFrame& frame) {
  if (!surface.present) return true;
  if (!aligned16(surface.address)) [[unlikely]] return false;
  if (!surface.full_res) return true;
  return full_res_tile_address(surface.address, frame.width, frame.max_x_tile, frame.max_y_tile).has_value();
}

// The address of a full-resolution surface for tile (x, y); checked to fit by surface_ok() for the largest tile.
uint32_t tile_address(const RenderSurface& surface, const RenderFrame& frame, uint8_t x, uint8_t y) {
  return full_res_tile_address(surface.address, frame.width, x, y).value_or(0u);
}

void emit_tile(const RenderFrame& frame, Vc4V3dControlList& out, uint8_t x, uint8_t y, bool first, bool last) {
  // Loads. A load executes only when the next TILE_COORDINATES is processed, and one may be outstanding at a time: with both a colour and a
  // Z/stencil read, the colour load is pushed through by coordinates and a store of nothing that keeps every buffer (all three clears disabled).
  if (frame.color_read.present) {
    if (frame.color_read.full_res)
      out.load_full_res(tile_address(frame.color_read, frame, x, y), kFullResDisableZStencil);
    else
      out.load_general(frame.color_read.bits, frame.color_read.address, 0);
  }
  if (frame.zs_read.present) {
    if (frame.color_read.present) {
      out.tile_coordinates(x, y);
      out.store_general(kGeneralBufferNone | kGeneralDisableColorClear | kGeneralDisableZStencilClear | kGeneralDisableVgMaskClear, 0, 0);
    }
    if (frame.zs_read.full_res)
      out.load_full_res(tile_address(frame.zs_read, frame, x, y), kFullResDisableColor);
    else
      out.load_general(frame.zs_read.bits, frame.zs_read.address, 0);
  }

  out.tile_coordinates(x, y);
  if (frame.has_bin) {
    if (first) out.wait_on_semaphore();
    out.branch_to_sub_list(frame.tile_alloc_base + (uint32_t{y} * frame.bin_tiles_x + x) * 32u);
  }

  // Stores, each present one in this order; each after the first is preceded by coordinates again. A store clears what it stored unless told not
  // to, so every store but the last keeps the buffers alive for the ones after it; the last store of the last tile carries the end of frame.
  const bool msaa_color = frame.msaa_color_write.present, msaa_zs = frame.msaa_zs_write.present;
  const bool zs = frame.zs_write.present, color = frame.color_write;
  bool stored = false;
  auto coordinates_again = [&] {
    if (stored) out.tile_coordinates(x, y);
    stored = true;
  };
  if (msaa_color) {
    coordinates_again();
    const bool more = msaa_zs || zs || color;
    const uint32_t flags = kFullResDisableZStencil | (more ? kFullResDisableClear : (last ? kFullResEof : 0u));
    out.store_full_res(tile_address(frame.msaa_color_write, frame, x, y), flags);
  }
  if (msaa_zs) {
    coordinates_again();
    const bool more = zs || color;
    const uint32_t flags = kFullResDisableColor | (more ? kFullResDisableClear : (last ? kFullResEof : 0u));
    out.store_full_res(tile_address(frame.msaa_zs_write, frame, x, y), flags);
  }
  if (zs) {
    coordinates_again();
    const uint16_t bits = static_cast<uint16_t>(frame.zs_write.bits | (color ? kGeneralDisableColorClear : 0u));
    out.store_general(bits, frame.zs_write.address, (last && !color) ? kGeneralEof : 0u);
  }
  if (color) {
    coordinates_again();
    if (last)
      out.store_ms_tile_buffer_and_eof();
    else
      out.store_ms_tile_buffer();
  }
}

}  // namespace

RenderListError build_render_list(const RenderFrame& frame, Vc4V3dControlList& out) {
  if (!frame.color_write && !frame.zs_write.present && !frame.msaa_color_write.present && !frame.msaa_zs_write.present) [[unlikely]]
    return RenderListError::NoStore;
  if (frame.min_x_tile > frame.max_x_tile || frame.min_y_tile > frame.max_y_tile || (frame.has_bin && frame.bin_tiles_x == 0)) [[unlikely]]
    return RenderListError::BadTileRange;
  if (!surface_ok(frame.color_read, frame) || !surface_ok(frame.zs_read, frame) || !surface_ok(frame.zs_write, frame) ||
      !surface_ok(frame.msaa_color_write, frame) || !surface_ok(frame.msaa_zs_write, frame) ||
      (frame.color_write && !aligned16(frame.color_write_address))) [[unlikely]]
    return RenderListError::BadAddress;
  if (frame.zs_write.full_res || frame.msaa_color_write.full_res || frame.msaa_zs_write.full_res) [[unlikely]]
    return RenderListError::BadAddress;   // full_res describes reads; the MSAA stores are full-resolution by kind
  // The MSAA stores' surfaces are addressed per tile like full-resolution reads.
  RenderFrame checked = frame;
  checked.msaa_color_write.full_res = frame.msaa_color_write.present;
  checked.msaa_zs_write.full_res = frame.msaa_zs_write.present;
  if (!surface_ok(checked.msaa_color_write, checked) || !surface_ok(checked.msaa_zs_write, checked)) [[unlikely]] return RenderListError::BadAddress;
  if (frame.has_bin) {
    const uint64_t last_list = uint64_t{frame.tile_alloc_base} + (uint64_t{frame.max_y_tile} * frame.bin_tiles_x + frame.max_x_tile) * 32u;
    if (last_list > 0xffffffffull) [[unlikely]] return RenderListError::BadAddress;
  }

  if (frame.clear) {
    out.clear_colors((uint64_t{frame.clear_color[1]} << 32) | frame.clear_color[0], frame.clear_z & 0xffffff, 0, frame.clear_s);
    // The dummy tile: a store of nothing that applies the clear values to the tile buffer before the first real tile.
    out.tile_coordinates(0, 0);
    out.store_general(0, 0, 0);
  }
  out.tile_rendering_mode_config(frame.color_write ? frame.color_write_address : 0u, frame.width, frame.height, frame.mode_flags);

  const bool down_x = frame.fixed_order && !frame.increasing_x;
  const bool down_y = frame.fixed_order && !frame.increasing_y;
  const uint32_t columns = uint32_t{frame.max_x_tile} - frame.min_x_tile + 1;
  const uint32_t rows = uint32_t{frame.max_y_tile} - frame.min_y_tile + 1;
  for (uint32_t row = 0; row < rows; ++row) {
    const uint8_t y = static_cast<uint8_t>(down_y ? frame.max_y_tile - row : frame.min_y_tile + row);
    for (uint32_t column = 0; column < columns; ++column) {
      const uint8_t x = static_cast<uint8_t>(down_x ? frame.max_x_tile - column : frame.min_x_tile + column);
      emit_tile(checked, out, x, y, row == 0 && column == 0, row + 1 == rows && column + 1 == columns);
      if (!out.ok()) [[unlikely]] return RenderListError::OutOfMemory;
    }
  }
  return out.ok() ? RenderListError::None : RenderListError::OutOfMemory;
}

}  // namespace hardware::vc4_v3d
