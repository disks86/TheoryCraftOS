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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaceLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t shrink(uint32_t size, uint32_t mip) { return mip >= 32 || (size >> mip) == 0 ? 1u : size >> mip; }
constexpr uint64_t blocks(uint32_t pixels, uint32_t block) { return (uint64_t{pixels} + block - 1) / block; }

bool format_block(uint32_t format, def::FormatBlock& out) {
  if (format >= def::kFormatCount) return false;
  out = def::kFormats[format];
  return out.bytes_per_block != 0;
}

bool valid(const SurfaceDescription& s) {
  if (s.width == 0 || s.height == 0 || s.depth == 0 || s.mip_levels == 0) return false;
  uint32_t largest = s.width > s.height ? s.width : s.height;
  largest = largest > s.depth ? largest : s.depth;
  const uint32_t most_mips = 32 - static_cast<uint32_t>(__builtin_clz(largest));   // floor(log2) + 1
  return s.mip_levels <= most_mips;
}

// The sum of mip images [0, `mips`).
SurfaceStatus chain_bytes(const SurfaceDescription& s, uint32_t mips, uint64_t& out) {
  out = 0;
  for (uint32_t mip = 0; mip < mips; ++mip) {
    SurfaceMipLayout layout;
    const SurfaceStatus status = surface_mip(s, mip, layout);
    if (status != SurfaceStatus::Ok) [[unlikely]] return status;
    if (__builtin_add_overflow(out, layout.image_bytes, &out)) [[unlikely]] return SurfaceStatus::TooLarge;
  }
  return SurfaceStatus::Ok;
}
}  // namespace

SurfaceStatus surface_mip(const SurfaceDescription& surface, uint32_t mip, SurfaceMipLayout& out) {
  out = SurfaceMipLayout();
  def::FormatBlock block;
  if (!format_block(surface.format, block)) [[unlikely]] return SurfaceStatus::UnknownFormat;
  if (!valid(surface) || mip >= surface.mip_levels) [[unlikely]] return SurfaceStatus::BadSize;
  out.width = shrink(surface.width, mip);
  out.height = shrink(surface.height, mip);
  out.depth = shrink(surface.depth, mip);
  const uint64_t bw = blocks(out.width, block.block_width), bh = blocks(out.height, block.block_height), bd = blocks(out.depth, block.block_depth);
  out.row_pitch = bw * block.pitch_bytes_per_block;   // (below 2^32 * 2^8)
  uint64_t image = 0;
  const uint64_t per_row = block.planar ? bw * block.bytes_per_block : out.row_pitch;
  if (__builtin_mul_overflow(per_row, bh, &image) || __builtin_mul_overflow(image, bd, &image)) [[unlikely]] return SurfaceStatus::TooLarge;
  out.image_bytes = image;
  return SurfaceStatus::Ok;
}

uint32_t surface_layers(const SurfaceDescription& surface) {
  if (surface.array_size != 0) return surface.array_size;
  return (surface.flags & def::kSurfaceCubemap) != 0 ? 6u : 1u;
}

SurfaceStatus surface_backing_bytes(const SurfaceDescription& surface, uint64_t& out) {
  out = 0;
  def::FormatBlock block;
  if (!format_block(surface.format, block)) [[unlikely]] return SurfaceStatus::UnknownFormat;
  if (!valid(surface)) [[unlikely]] return SurfaceStatus::BadSize;
  uint64_t chain = 0;
  const SurfaceStatus status = chain_bytes(surface, surface.mip_levels, chain);
  if (status != SurfaceStatus::Ok) [[unlikely]] return status;
  uint64_t total = 0;
  if (__builtin_mul_overflow(chain, uint64_t{surface_layers(surface)}, &total)) [[unlikely]] return SurfaceStatus::TooLarge;
  if ((surface.flags & def::kSurfaceMultisample) != 0 && surface.multisample_count > 1) {
    if (__builtin_mul_overflow(total, uint64_t{surface.multisample_count}, &total)) [[unlikely]] return SurfaceStatus::TooLarge;
  }
  if ((surface.flags & def::kSurfaceBindStreamOutput) != 0) {
    if (__builtin_add_overflow(total, uint64_t{layout::SVGA3dDXSOState::kBytes}, &total)) [[unlikely]] return SurfaceStatus::TooLarge;
  }
  out = total;
  return SurfaceStatus::Ok;
}

SurfaceStatus surface_image_offset(const SurfaceDescription& surface, uint32_t layer, uint32_t mip, uint64_t& out) {
  out = 0;
  if (layer >= surface_layers(surface)) [[unlikely]] return SurfaceStatus::BadSize;
  uint64_t chain = 0, before = 0;
  SurfaceStatus status = chain_bytes(surface, surface.mip_levels, chain);
  if (status != SurfaceStatus::Ok) [[unlikely]] return status;
  if (mip >= surface.mip_levels) [[unlikely]] return SurfaceStatus::BadSize;
  status = chain_bytes(surface, mip, before);
  if (status != SurfaceStatus::Ok) [[unlikely]] return status;
  uint64_t offset = 0;
  if (__builtin_mul_overflow(chain, uint64_t{layer}, &offset) || __builtin_add_overflow(offset, before, &offset)) [[unlikely]]
    return SurfaceStatus::TooLarge;
  out = offset;
  return SurfaceStatus::Ok;
}

}  // namespace hardware::vmw_svga
