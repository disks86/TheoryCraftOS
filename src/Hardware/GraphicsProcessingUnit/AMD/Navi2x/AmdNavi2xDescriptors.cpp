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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDescriptors.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;

// A field of `bits` bits at `shift`; `fits` is cleared when the value does not fit.
struct Packer {
  bool fits = true;
  uint32_t put(uint32_t value, uint32_t shift, uint32_t bits) {
    const uint32_t limit = bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1u;
    fits = fits && value <= limit;
    return (value & limit) << shift;
  }
  uint32_t flag(bool value, uint32_t shift) { return uint32_t{value} << shift; }
  uint32_t dst_sel(const uint8_t (&sel)[4]) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      fits = fits && sel[i] != 2 && sel[i] != 3;   // 2 and 3 are not component selects
      v |= put(sel[i], 3 * i, 3);
    }
    return v;
  }
};

bool fill(ArrayView<uint32_t> out, const uint32_t* words, uint32_t count) {
  if (out.size() < count) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) out[i] = words[i];
  return true;
}

}  // namespace

bool pack_buffer_descriptor(const BufferDescriptor& d, ArrayView<uint32_t> out) {
  if (d.address >= kAddressLimit) [[unlikely]] return false;
  Packer p;
  uint32_t w[kBufferDescriptorDwords];
  w[0] = static_cast<uint32_t>(d.address);
  w[1] = p.put(static_cast<uint32_t>(d.address >> 32), 0, 16) | p.put(d.stride, 16, 14) | p.flag(d.cache_swizzle, 30) |
         p.flag(d.swizzle_enable, 31);
  w[2] = d.num_records;
  w[3] = p.dst_sel(d.dst_sel) | p.put(d.format, 12, 7) | p.put(d.index_stride, 21, 2) | p.flag(d.add_tid, 23) |
         p.flag(true, 24) /* RESOURCE_LEVEL */ | p.put(d.llc_noalloc, 26, 2) | p.put(d.oob_select, 28, 2) | p.put(0, 30, 2) /* TYPE buffer */;
  if (!p.fits) [[unlikely]] return false;
  return fill(out, w, kBufferDescriptorDwords);
}

bool pack_image_descriptor(Chip chip, const ImageDescriptor& d, bool for_reads, ArrayView<uint32_t> out) {
  if (d.address >= kAddressLimit || (d.address & 0xFF) != 0 || d.meta_address >= kAddressLimit || (d.meta_address & 0xFF) != 0 ||
      d.width == 0 || d.width > 16384 || d.height == 0 || d.height > 16384 || d.linear_pitch > 16384) [[unlikely]] {
    return false;
  }
  if (d.linear_pitch != 0 && d.depth_field != 0) [[unlikely]] return false;   // DEPTH holds the pitch then
  Packer p;
  const uint64_t base = d.address >> 8;
  const uint32_t width = d.width - 1u, height = d.height - 1u;
  const uint32_t depth = d.linear_pitch != 0 ? (d.linear_pitch - 1u) & 0x1FFFu : d.depth_field;
  const uint32_t pitch_msb = d.linear_pitch != 0 ? (d.linear_pitch - 1u) >> 13 : 0u;
  const bool write_compress = d.write_compress_enable && !(for_reads && dcc_write_compress_read_bug(chip));
  uint32_t w[kImageDescriptorDwords];
  w[0] = static_cast<uint32_t>(base) | p.put(d.tile_swizzle, 0, 8);
  w[1] = p.put(static_cast<uint32_t>(base >> 32), 0, 8) | p.put(d.min_lod, 8, 12) | p.put(d.format, 20, 9) | p.put(width & 3u, 30, 2);
  w[2] = p.put(width >> 2, 0, 12) | p.put(height, 14, 14) | p.flag(true, 31) /* RESOURCE_LEVEL */;
  w[3] = p.dst_sel(d.dst_sel) | p.put(d.base_level, 12, 4) | p.put(d.last_level, 16, 4) | p.put(d.sw_mode, 20, 5) |
         p.put(d.bc_swizzle, 25, 3) | p.put(static_cast<uint32_t>(d.type), 28, 4);
  w[4] = p.put(depth, 0, 13) | p.put(pitch_msb, 13, 1) | p.put(d.base_array, 16, 13);
  w[5] = p.put(d.array_pitch, 0, 4) | p.put(d.max_mip, 4, 4) | p.put(d.min_lod_warn, 8, 12) | p.put(d.perf_mod, 20, 3) |
         p.flag(d.corner_samples, 23) | p.flag(d.lod_hdw_cnt_en, 25) | p.flag(d.prt_default, 26) | p.flag(d.big_page, 31);
  w[6] = p.put(d.counter_bank_id, 0, 8) | p.put(d.llc_noalloc, 8, 2) | p.flag(d.iterate_256, 10) |
         p.put(d.max_uncompressed_block_size, 15, 2) | p.put(d.max_compressed_block_size, 17, 2) | p.flag(d.meta_pipe_aligned, 19) |
         p.flag(write_compress, 20) | p.flag(d.compression_en, 21) | p.flag(d.alpha_is_on_msb, 22) | p.flag(d.color_transform, 23) |
         static_cast<uint32_t>((d.meta_address >> 8) & 0xFF) << 24;
  w[7] = static_cast<uint32_t>(d.meta_address >> 16);
  if (!p.fits || (d.tile_swizzle & static_cast<uint32_t>(base) & 0xFF) != 0) [[unlikely]] return false;
  return fill(out, w, kImageDescriptorDwords);
}

bool pack_sampler_descriptor(const SamplerDescriptor& d, ArrayView<uint32_t> out) {
  Packer p;
  uint32_t w[kSamplerDescriptorDwords];
  w[0] = p.put(d.clamp_x, 0, 3) | p.put(d.clamp_y, 3, 3) | p.put(d.clamp_z, 6, 3) | p.put(d.max_aniso_ratio, 9, 3) |
         p.put(d.depth_compare_func, 12, 3) | p.flag(d.force_unnormalized, 15) | p.put(d.aniso_threshold, 16, 3) |
         p.flag(d.mc_coord_trunc, 19) | p.flag(d.force_degamma, 20) | p.put(d.aniso_bias, 21, 6) | p.flag(d.trunc_coord, 27) |
         p.flag(d.disable_cube_wrap, 28) | p.put(d.filter_mode, 29, 2) | p.flag(d.skip_degamma, 31);
  w[1] = p.put(d.min_lod, 0, 12) | p.put(d.max_lod, 12, 12) | p.put(d.perf_mip, 24, 4) | p.put(d.perf_z, 28, 4);
  w[2] = p.put(d.lod_bias, 0, 14) | p.put(d.lod_bias_sec, 14, 6) | p.put(d.xy_mag_filter, 20, 2) | p.put(d.xy_min_filter, 22, 2) |
         p.put(d.z_filter, 24, 2) | p.put(d.mip_filter, 26, 2) | p.flag(d.mip_point_preclamp, 28) | p.flag(d.aniso_override, 29) |
         p.flag(d.blend_zero_prt, 30);
  w[3] = p.put(d.border_color_ptr, 0, 12) | p.put(d.border_color_type, 30, 2);
  if (!p.fits) [[unlikely]] return false;
  return fill(out, w, kSamplerDescriptorDwords);
}

}  // namespace hardware::amd_navi2x
