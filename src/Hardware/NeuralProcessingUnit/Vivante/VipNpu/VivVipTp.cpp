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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTp.hpp"

namespace hardware::viv_vip {

namespace {

constexpr uint64_t kMaxField16 = 0xFFFF;
constexpr int64_t kMaxSigned16 = 32767;
constexpr uint64_t kMaxAddress = 0xFFFFFFFFull;

constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }

// The defaults every TP descriptor starts from (11.7). VivVipTpDescriptor's own defaults are these already; the function names the
// starting point in one place.
VivVipTpDescriptor tp_defaults() { return VivVipTpDescriptor{}; }

// The checks every plan ends with: each descriptor packs (every value fits its field) and every core's buffers stay in the 32-bit
// address space.
TpError finish(VivVipTpPlan* plan) {
  uint32_t scratch[kTpDescriptorWords];
  for (uint32_t j = 0; j < plan->cores; ++j) {
    VivVipTpDescriptor& d = plan->descriptors[j];
    const bool last = j + 1 == plan->cores;
    d.no_flush = !last;
    if (!pack_tp_descriptor(d, ArrayView<uint32_t>(scratch)).ok) [[unlikely]] return TpError::ImageSize;
  }
  return TpError::None;
}

// base + offset as a 32-bit GPU address, or false past 4 GiB.
[[nodiscard]] bool advance(uint32_t base, uint64_t offset, uint32_t* out) {
  if (offset > kMaxAddress - base) [[unlikely]] return false;
  *out = static_cast<uint32_t>(base + offset);
  return true;
}

[[nodiscard]] bool fits16(uint64_t value) { return value <= kMaxField16; }

// The shares of `extent` over `cores` cores (11.7): core j takes ceil(remaining / (cores - j)), the last what remains.
void split(uint32_t extent, uint32_t cores, uint32_t* shares) {
  uint32_t remaining = extent;
  for (uint32_t j = 0; j < cores; ++j) {
    const uint32_t share = j + 1 == cores ? remaining : ceil_div(remaining, cores - j);
    shares[j] = share;
    remaining -= share;
  }
}

uint32_t cap_cores(uint32_t cores, uint32_t extent) { return cores < extent ? cores : extent; }

}  // namespace

const char* tp_error_name(TpError error) {
  switch (error) {
    case TpError::None: return "none";
    case TpError::NoTpCores: return "no TP cores";
    case TpError::BadDescription: return "bad description";
    case TpError::ImageSize: return "image size";
    case TpError::Padding: return "padding";
    case TpError::Scale: return "scale";
    case TpError::Address: return "address";
  }
  return "?";
}

TpError plan_transpose(uint32_t height, uint32_t width, uint32_t channels, uint8_t zero_point, uint32_t input, uint32_t output,
                       VivVipTpPlan* plan) {
  if (!plan || height == 0 || width == 0 || channels == 0) [[unlikely]] return TpError::BadDescription;
  const uint64_t row = static_cast<uint64_t>(width) * channels, total = row * height;
  if (!fits16(channels) || !fits16(width) || !fits16(height) || total > kMaxAddress) [[unlikely]] return TpError::ImageSize;
  uint32_t end = 0;
  if (!advance(input, total, &end) || !advance(output, total, &end)) [[unlikely]] return TpError::Address;
  plan->cores = 1;
  plan->marks_unk03950 = false;
  VivVipTpDescriptor d = tp_defaults();
  // X = C (the fastest axis of NHWC), Y = W, Z = H; one 1 x W tile per channel, written along W.
  d.in_x_size = channels;
  d.in_y_size = width;
  d.in_z_size = height;
  d.in_stride = channels;
  d.in_slice = static_cast<uint32_t>(row);
  d.in_window_x_end = static_cast<int32_t>(channels) - 1;
  d.in_window_y_end = static_cast<int32_t>(width) - 1;
  d.in_tile_y_size = width;
  d.in_tile_y_inc = width;
  d.in_address = input;
  d.out_address = output;
  d.out_loop_count[0] = width;
  d.out_loop_inc[0] = 1;
  d.out_loop_count[1] = channels;
  d.out_loop_inc[1] = static_cast<uint32_t>(static_cast<uint64_t>(width) * height);
  d.out_loop_count[2] = height;
  d.out_loop_inc[2] = width;
  d.in_zp = d.out_zp = zero_point;
  plan->descriptors[0] = d;
  return finish(plan);
}

TpError plan_detranspose(uint32_t height, uint32_t width, uint32_t channels, uint8_t zero_point, uint32_t input, uint32_t output,
                         VivVipTpPlan* plan) {
  if (!plan || height == 0 || width == 0 || channels == 0) [[unlikely]] return TpError::BadDescription;
  const uint64_t plane = static_cast<uint64_t>(width) * height, total = plane * channels;
  if (!fits16(channels) || !fits16(width) || !fits16(height) || total > kMaxAddress) [[unlikely]] return TpError::ImageSize;
  uint32_t end = 0;
  if (!advance(input, total, &end) || !advance(output, total, &end)) [[unlikely]] return TpError::Address;
  plan->cores = 1;
  plan->marks_unk03950 = false;
  VivVipTpDescriptor d = tp_defaults();
  // X = W (the planar image's fastest axis), Y = H, Z = C; 1 x 1 tiles, each element to (h, w, c) of the NHWC output. The document's
  // table (Mesa) has X = H, Y = W, the same for square images (header).
  d.in_x_size = width;
  d.in_y_size = height;
  d.in_z_size = channels;
  d.in_stride = width;
  d.in_slice = static_cast<uint32_t>(plane);
  d.in_window_x_end = static_cast<int32_t>(width) - 1;
  d.in_window_y_end = static_cast<int32_t>(height) - 1;
  d.in_address = input;
  d.out_address = output;
  d.out_loop_count[0] = width;
  d.out_loop_inc[0] = channels;
  d.out_loop_count[1] = 1;
  d.out_loop_inc[1] = 0;
  d.out_loop_count[2] = height;
  d.out_loop_inc[2] = static_cast<uint32_t>(static_cast<uint64_t>(width) * channels);
  d.out_loop_count[3] = channels;
  d.out_loop_inc[3] = 1;
  d.out_loop_inc[4] = static_cast<uint32_t>(total);
  d.in_zp = d.out_zp = zero_point;
  plan->descriptors[0] = d;
  return finish(plan);
}

void reshuffle_extent(uint32_t extent, uint32_t kernel, bool same_padding, uint32_t* out_extent, uint32_t* pad) {
  const uint32_t half = ceil_div(extent, 2);
  *out_extent = same_padding ? half + kernel / 2 : half;
  *pad = same_padding && kernel + (extent & 1) >= 2 ? (kernel - 2 + (extent & 1)) / 2 : 0;
}

uint32_t reshuffle_core_count(const VivVipReshuffle& s, uint32_t tp_cores) {
  if ((s.x == 224 || s.x == 320) && s.channels == 3) return 1;
  if (s.x > 8 || s.channels > 1) return tp_cores;
  return 1;   // a narrow single-channel input
}

uint32_t reshuffle_split_dimension(const VivVipReshuffle& s) {
  if (s.channels < s.out_x) return 0;
  uint32_t best = 0, most = s.out_x;
  if (s.out_y > most) best = 1, most = s.out_y;
  if (s.channels > most) best = 2;
  return best;
}

TpError plan_reshuffle(const VivVipReshuffle& s, uint8_t zero_point, uint32_t tp_cores, uint32_t input, uint32_t output, VivVipTpPlan* plan) {
  if (!plan) [[unlikely]] return TpError::BadDescription;
  if (tp_cores == 0 || tp_cores > kMaxTpCores) [[unlikely]] return TpError::NoTpCores;
  if (s.x == 0 || s.y == 0 || s.channels == 0 || s.out_x == 0 || s.out_y == 0) [[unlikely]] return TpError::BadDescription;
  // The window of the first output column starts at -pad: a pad of the window's own size or more reads nothing of the image.
  if (s.pad_x >= 2 * static_cast<uint64_t>(s.out_x) || s.pad_y >= 2 * static_cast<uint64_t>(s.out_y)) [[unlikely]] return TpError::BadDescription;
  if (!fits16(s.x) || !fits16(s.y) || !fits16(s.channels) || 2 * static_cast<uint64_t>(s.out_x) > kMaxSigned16 ||
      2 * static_cast<uint64_t>(s.out_y) > kMaxSigned16) [[unlikely]]
    return TpError::ImageSize;
  const uint64_t in_plane = static_cast<uint64_t>(s.x) * s.y, out_plane = static_cast<uint64_t>(s.out_x) * s.out_y;
  const uint64_t in_total = in_plane * s.channels, out_total = 4 * out_plane * s.channels;
  if (in_total > kMaxAddress || out_total > kMaxAddress) [[unlikely]] return TpError::ImageSize;
  uint32_t end = 0;
  if (!advance(input, in_total, &end) || !advance(output, out_total, &end)) [[unlikely]] return TpError::Address;

  const uint32_t dimension = reshuffle_split_dimension(s);
  const uint32_t out_extent = dimension == 0 ? s.out_x : dimension == 1 ? s.out_y : s.channels;
  const uint32_t in_extent = dimension == 0 ? s.x : dimension == 1 ? s.y : s.channels;
  const uint32_t pad = dimension == 0 ? s.pad_x : dimension == 1 ? s.pad_y : 0;
  uint32_t cores = cap_cores(reshuffle_core_count(s, tp_cores), out_extent);

  // Shares along the split dimension: outputs by the rule of 11.7, inputs twice that (less the padding on the first core) and what
  // remains on the last. Fewer cores when the input runs out before the last core.
  uint32_t out_share[kMaxTpCores], in_share[kMaxTpCores];
  for (;; --cores) {
    split(out_extent, cores, out_share);
    uint32_t remaining = in_extent;
    bool every_core_reads = true;
    for (uint32_t j = 0; j < cores; ++j) {
      uint32_t share = 0;
      if (j + 1 == cores) {
        share = remaining;
      } else if (dimension == 2) {
        share = out_share[j];
      } else {
        const uint32_t window = 2 * out_share[j], before = j == 0 ? pad : 0;
        const uint32_t wanted = window > before ? window - before : 0;
        share = wanted < remaining ? wanted : remaining;
      }
      in_share[j] = share;
      remaining -= share;
      every_core_reads = every_core_reads && share != 0;
    }
    if (every_core_reads || cores == 1) break;
  }
  if (in_share[0] == 0) [[unlikely]] return TpError::BadDescription;

  plan->cores = cores;
  plan->marks_unk03950 = false;
  uint64_t in_offset = 0, out_offset = 0;
  for (uint32_t j = 0; j < cores; ++j) {
    VivVipTpDescriptor d = tp_defaults();
    const bool first = j == 0;
    uint32_t in_x = s.x, in_y = s.y, in_z = s.channels, out_x = s.out_x, out_y = s.out_y;
    int32_t pad_x = static_cast<int32_t>(s.pad_x), pad_y = static_cast<int32_t>(s.pad_y);
    if (dimension == 0) {
      in_x = in_share[j], out_x = out_share[j];
      if (!first) pad_x = 0;
    } else if (dimension == 1) {
      in_y = in_share[j], out_y = out_share[j];
      if (!first) pad_y = 0;
    } else {
      in_z = in_share[j];
    }
    d.in_x_size = in_x;
    d.in_y_size = in_y;
    d.in_z_size = in_z;
    d.in_stride = s.x;
    d.in_slice = static_cast<uint32_t>(in_plane);
    d.in_window_x_start = -pad_x;
    d.in_window_y_start = -pad_y;
    d.in_window_x_end = 2 * static_cast<int32_t>(out_x) - 1 - pad_x;
    d.in_window_y_end = 2 * static_cast<int32_t>(out_y) - 1 - pad_y;
    d.in_tile_x_size = d.in_tile_x_inc = 2 * out_x;
    d.in_tile_y_size = d.in_tile_y_inc = 2 * out_y;
    d.out_loop_count[0] = 2;
    d.out_loop_inc[0] = static_cast<uint32_t>(out_plane);
    d.out_loop_count[1] = out_x;
    d.out_loop_inc[1] = 1;
    d.out_loop_count[2] = 2;
    d.out_loop_inc[2] = static_cast<uint32_t>(2 * out_plane);
    d.out_loop_count[3] = out_y;
    d.out_loop_inc[3] = s.out_x;
    d.out_loop_inc[6] = static_cast<uint32_t>(4 * out_plane);
    d.out_loop_1_reset = d.out_loop_3_reset = true;
    // The border reads the zero point under the reading of 11.7 used for pad (border 0 after the zero points).
    d.in_zp = d.out_zp = zero_point;
    if (!advance(input, in_offset, &d.in_address) || !advance(output, out_offset, &d.out_address)) [[unlikely]] return TpError::Address;
    // The next core's bases (11.7). Split Y advances the output by X' per row (Mesa: Y', the same for square outputs; header).
    if (dimension == 0) {
      in_offset += in_x;
      out_offset += out_x;
    } else if (dimension == 1) {
      in_offset += static_cast<uint64_t>(s.x) * in_y;
      out_offset += static_cast<uint64_t>(s.out_x) * out_y;
    } else {
      in_offset += in_plane * in_z;
      out_offset += 4 * out_plane * in_z;
    }
    plan->descriptors[j] = d;
  }
  return finish(plan);
}

TpError plan_pad(TpLayout layout, uint32_t height, uint32_t width, uint32_t channels, const VivVipPadding& p, uint8_t input_zero_point,
                 uint8_t output_zero_point, uint32_t tp_cores, uint32_t input, uint32_t output, VivVipTpPlan* plan) {
  if (!plan) [[unlikely]] return TpError::BadDescription;
  if (tp_cores == 0 || tp_cores > kMaxTpCores) [[unlikely]] return TpError::NoTpCores;
  if (height == 0 || width == 0 || channels == 0) [[unlikely]] return TpError::BadDescription;
  const bool planar = layout == TpLayout::Planar;
  const uint32_t x = planar ? width : channels, y = planar ? height : width, z = planar ? channels : height;
  const uint32_t bx = planar ? p.left : p.front, ax = planar ? p.right : p.back;
  const uint32_t by = planar ? p.top : p.left, ay = planar ? p.bottom : p.right;
  const uint32_t bz = planar ? p.front : p.top, az = planar ? p.back : p.bottom;
  if (bz > kMaxZOverfetch || az > kMaxZOverfetch) [[unlikely]] return TpError::Padding;
  const uint64_t out_x = static_cast<uint64_t>(x) + bx + ax, out_y = static_cast<uint64_t>(y) + by + ay;
  if (!fits16(x) || !fits16(y) || !fits16(z) || !fits16(out_x) || !fits16(out_y) || bx > kMaxSigned16 || by > kMaxSigned16 ||
      x - 1 + static_cast<uint64_t>(ax) > kMaxSigned16 || y - 1 + static_cast<uint64_t>(ay) > kMaxSigned16) [[unlikely]]
    return TpError::ImageSize;
  const uint64_t in_plane = static_cast<uint64_t>(x) * y, out_plane = out_x * out_y;
  const uint64_t in_total = in_plane * z, out_total = out_plane * (static_cast<uint64_t>(z) + bz + az);
  if (in_total > kMaxAddress || out_total > kMaxAddress) [[unlikely]] return TpError::ImageSize;
  uint32_t end = 0;
  if (!advance(input, in_total, &end) || !advance(output, out_total, &end)) [[unlikely]] return TpError::Address;

  // All TP cores over Z, one when the input is 1 wide (Mesa's width: TensorFlow Lite H), never more than there are planes.
  const uint32_t cores = cap_cores(height == 1 ? 1 : tp_cores, z);
  uint32_t planes[kMaxTpCores];
  split(z, cores, planes);
  plan->cores = cores;
  plan->marks_unk03950 = true;
  uint64_t in_offset = 0, out_offset = 0;
  for (uint32_t j = 0; j < cores; ++j) {
    VivVipTpDescriptor d = tp_defaults();
    const bool first = j == 0, last = j + 1 == cores;
    d.in_x_size = x;
    d.in_y_size = y;
    d.in_z_size = planes[j];
    d.in_stride = x;
    d.in_slice = static_cast<uint32_t>(in_plane);
    d.in_window_x_start = -static_cast<int32_t>(bx);
    d.in_window_y_start = -static_cast<int32_t>(by);
    d.in_window_x_end = static_cast<int32_t>(x - 1 + ax);
    d.in_window_y_end = static_cast<int32_t>(y - 1 + ay);
    d.in_window_z_start_overfetch = first ? bz : 0;
    d.in_window_z_end_overfetch = last ? az : 0;
    d.in_tile_x_size = d.in_tile_x_inc = static_cast<uint32_t>(out_x);
    d.in_tile_y_size = d.in_tile_y_inc = static_cast<uint32_t>(out_y);
    d.out_loop_count[0] = 1;
    d.out_loop_inc[0] = 0;
    d.out_loop_count[1] = static_cast<uint32_t>(out_x);
    d.out_loop_inc[1] = 1;
    d.out_loop_count[2] = static_cast<uint32_t>(out_y);
    d.out_loop_inc[2] = static_cast<uint32_t>(out_x);
    d.out_loop_count[3] = 1;
    d.out_loop_inc[3] = 0;
    d.out_loop_inc[6] = static_cast<uint32_t>(out_plane);
    d.border_const = 0;
    d.in_zp = input_zero_point;
    d.out_zp = output_zero_point;
    if (!advance(input, in_offset, &d.in_address) || !advance(output, out_offset, &d.out_address)) [[unlikely]] return TpError::Address;
    in_offset += in_plane * planes[j];
    out_offset += out_plane * (planes[j] + (first ? bz : 0));
    plan->descriptors[j] = d;
  }
  return finish(plan);
}

uint32_t lut_words(LutKind kind, const VivVipChip& chip) {
  return kind == LutKind::Logistic && chip.tp_bfloat16 ? kLutBf16Words : kLutEntries;
}

TpError plan_lut(LutKind kind, uint32_t height, uint32_t width, uint32_t channels, NpuQuantization input, NpuQuantization output,
                 uint32_t tp_cores, uint32_t table, uint32_t input_address, uint32_t output_address, VivVipTpPlan* plan) {
  if (!plan) [[unlikely]] return TpError::BadDescription;
  if (tp_cores == 0 || tp_cores > kMaxTpCores) [[unlikely]] return TpError::NoTpCores;
  if (height == 0 || width == 0 || channels == 0) [[unlikely]] return TpError::BadDescription;
  if (!fits16(height) || !fits16(width) || !fits16(channels)) [[unlikely]] return TpError::ImageSize;
  const uint64_t plane = static_cast<uint64_t>(channels) * width, total = plane * height;
  if (total > kMaxAddress) [[unlikely]] return TpError::ImageSize;
  uint32_t end = 0;
  if (!advance(input_address, total, &end) || !advance(output_address, total, &end) || !advance(table, kLutBf16Words * 4ull, &end))
    [[unlikely]]
    return TpError::Address;
  TpOutputScale scale;
  if (!tp_output_scale(kind, input.scale_bits, output.scale_bits, &scale)) [[unlikely]] return TpError::Scale;

  // All TP cores over Z = H; one when the input is narrower than 6 (Mesa's width, TensorFlow Lite H) for ReLU and logistic.
  const bool narrow = kind != LutKind::Absolute && height < 6;
  const uint32_t cores = cap_cores(narrow ? 1 : tp_cores, height);
  uint32_t planes[kMaxTpCores];
  split(height, cores, planes);
  plan->cores = cores;
  plan->marks_unk03950 = true;
  uint64_t offset = 0;
  for (uint32_t j = 0; j < cores; ++j) {
    VivVipTpDescriptor d = tp_defaults();
    d.in_x_size = channels;
    d.in_y_size = width;
    d.in_z_size = planes[j];
    d.in_stride = channels;
    d.in_slice = static_cast<uint32_t>(plane);
    d.in_window_x_end = static_cast<int32_t>(channels) - 1;
    d.in_window_y_end = static_cast<int32_t>(width) - 1;
    d.in_tile_x_size = d.in_tile_x_inc = kLutTileX;
    d.in_tile_y_size = d.in_tile_y_inc = kLutTileY;
    d.alu_pwl = d.alu_load_pwl_lut = d.alu_load_pwl_lut_global_mem = d.alu_pwl_sign_support = true;
    d.alu_load_pwl_lut_address = table;
    d.out_loop_count[0] = 1;
    d.out_loop_inc[0] = 0;
    d.out_loop_count[1] = 0;   // with the reset: the tile's width (11.7)
    d.out_loop_inc[1] = 1;
    d.out_loop_count[2] = 0;   // ... and its height
    d.out_loop_inc[2] = channels;
    d.out_loop_count[3] = ceil_div(channels, kLutTileX);
    d.out_loop_inc[3] = kLutTileX;
    d.out_loop_count[4] = ceil_div(width, kLutTileY);
    d.out_loop_inc[4] = channels * kLutTileY;
    d.out_loop_inc[6] = static_cast<uint32_t>(plane);
    d.out_loop_1_reset = d.out_loop_2_reset = true;
    d.in_zp = input.zero_point;
    d.out_zp = output.zero_point;
    d.alu_output_post_multiplier = scale.multiplier;
    d.alu_output_postshift = scale.shift;
    if (!advance(input_address, offset, &d.in_address) || !advance(output_address, offset, &d.out_address)) [[unlikely]]
      return TpError::Address;
    offset += plane * planes[j];
    plan->descriptors[j] = d;
  }
  return finish(plan);
}

DescriptorResult pack_tp_plan(const VivVipTpPlan& plan, ArrayView<uint32_t> out) {
  DescriptorResult result;
  if (plan.cores == 0 || plan.cores > kMaxTpCores || out.size() < static_cast<uint64_t>(plan.cores) * kTpDescriptorWords) [[unlikely]] {
    result.field = "view";
    return result;
  }
  for (uint32_t j = 0; j < plan.cores; ++j) {
    result = pack_tp_descriptor(plan.descriptors[j], out.subview(static_cast<uint64_t>(j) * kTpDescriptorWords, kTpDescriptorWords));
    if (!result.ok) [[unlikely]] return result;
  }
  return result;
}

void append_tp_plan(viv_gc::VivGcCommandWriter& writer, const VivVipTpPlan& plan, uint32_t descriptors, const JobOptions& options) {
  if (plan.cores == 0 || plan.cores > kMaxTpCores ||
      static_cast<uint64_t>(plan.cores - 1) * kTpDescriptorBytes > kMaxAddress - descriptors) [[unlikely]] {
    writer.fail();
    return;
  }
  for (uint32_t j = 0; j < plan.cores; ++j)
    append_tp_job(writer, descriptors + j * kTpDescriptorBytes, j, plan.cores, plan.marks_unk03950, options);
}

}  // namespace hardware::viv_vip
