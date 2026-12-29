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

#include "AgxTilebuffer.hpp"

namespace hardware::agx {

namespace {

constexpr uint32_t align8(uint32_t value) { return (value + 7) & ~7u; }

// Render formats (Agx.Formats.md "Render formats").
constexpr uint8_t kRgb10A2 = 8, kRg11B10F = 12, kRgb9E5 = 13;

}  // namespace

bool agx_render_format_masks(uint8_t render_format) {
  return render_format != kRgb10A2 && render_format != kRg11B10F && render_format != kRgb9E5;
}

Status agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const> targets, uint32_t samples, AgxTilebufferLayout* out) {
  if (targets.size() > kAgxMaxRenderTargets || (samples != 1 && samples != 2 && samples != 4)) [[unlikely]] return Status::Invalid;
  AgxTilebufferLayout layout;
  layout.target_count = static_cast<uint32_t>(targets.size());
  layout.samples = samples;
  uint32_t block[kAgxMaxRenderTargets] = {};
  uint32_t order[kAgxMaxRenderTargets] = {};
  uint32_t count = 0;
  for (uint32_t i = 0; i < targets.size(); ++i) {
    const AgxFormatInfo* format = targets[i];
    if (!format) continue;
    bool packed = false;
    if (format->render_format == kAgxNoRenderFormat || !agx_render_format_bytes(format->render_format, &block[i], &packed)) [[unlikely]]
      return Status::Invalid;
    layout.present[i] = true;
    layout.bytes[i] = packed ? block[i] : block[i] * format->api_components;
    order[count++] = i;
  }
  // Stable insertion sort by block size, largest first.
  for (uint32_t i = 1; i < count; ++i) {
    const uint32_t target = order[i];
    uint32_t j = i;
    while (j > 0 && block[order[j - 1]] < block[target]) {
      order[j] = order[j - 1];
      --j;
    }
    order[j] = target;
  }
  uint32_t end = 0;
  for (uint32_t k = 0; k < count; ++k) {
    const uint32_t target = order[k];
    const uint32_t new_end = end + layout.bytes[target];
    if (new_end > kAgxTilebufferMaxSampleBytes || align8(new_end) * 256 * samples > kAgxTilebufferBudget) {
      layout.spilled[target] = true;   // not in the tilebuffer: the offset does not advance
      continue;
    }
    layout.offset[target] = end;
    end = new_end;
  }
  layout.sample_size = align8(end);
  if (samples > 1 && layout.sample_size < 8) layout.sample_size = 8;
  const uint32_t per_pixel = layout.sample_size * samples;
  cs::USCShared shared;
  shared.uses_shared_memory = true;
  shared.sample_count = samples;
  shared.sample_stride_in_8_bytes = layout.sample_size / 8;
  if (per_pixel * 1024 <= kAgxTilebufferBudget) {
    layout.tile_width = layout.tile_height = 32;
    shared.layout = cs::SharedLayout::k32x32;
  } else if (per_pixel * 512 <= kAgxTilebufferBudget) {
    layout.tile_width = 32;
    layout.tile_height = 16;
    shared.layout = cs::SharedLayout::k32x16;
  } else {
    layout.tile_width = layout.tile_height = 16;
    shared.layout = cs::SharedLayout::k16x16;
  }
  shared.bytes_per_threadgroup = per_pixel * layout.tile_width * layout.tile_height;
  layout.shared = shared;
  layout.utile_width_px = layout.tile_width == 32 ? 32 : 16;
  layout.utile_height_px = layout.tile_height == 16 ? 16 : 32;
  *out = layout;
  return Status::Ok;
}

namespace {

// Fills one attachment's buffer fields and its ZLS Control bits; `is_depth` selects the depth or the stencil bits.
Status zls_attachment(const AgxZlsAttachment& a, bool is_depth, uint32_t layers, bool force_load, cs::ZLSControl* control,
                      cs::ZLSControl* partial, AgxZlsBuffer* buffer, uint32_t* width, uint32_t* height) {
  if (!a.present) return Status::Ok;
  if (!a.desc || !a.plan) [[unlikely]] return Status::Invalid;
  const AgxImageDesc& desc = *a.desc;
  const AgxImagePlan& plan = *a.plan;
  if (desc.layout == AgxLayout::Linear || a.level >= plan.levels || a.first_layer >= plan.layer_count ||
      layers > plan.layer_count - a.first_layer || (a.address & 127) != 0 || a.address >= (1ull << 40)) [[unlikely]]
    return Status::Invalid;
  cs::ZLSFormat format = cs::ZLSFormat::k32F;
  if (is_depth) {
    if (desc.channels == static_cast<uint8_t>(cs::Channels::kR16)) format = cs::ZLSFormat::k16;
    else if (desc.channels != static_cast<uint8_t>(cs::Channels::kR32)) [[unlikely]] return Status::Invalid;
  } else if (desc.channels != static_cast<uint8_t>(cs::Channels::kR8)) [[unlikely]] {
    return Status::Invalid;
  }
  // Layer stride in pages: ((layer_stride / 16384 - 1) << 14) | 1. Layered passes need page-aligned layers.
  if (layers > 1 && !plan.page_aligned_layers) [[unlikely]] return Status::Invalid;
  uint64_t pages = plan.layer_stride / kAgxPageBytes;
  if (pages == 0) pages = 1;   // a single non-page-aligned layer: the stride is never used
  if (pages - 1 >= (1ull << 18)) [[unlikely]] return Status::Invalid;
  buffer->base = a.address + static_cast<uint64_t>(a.first_layer) * plan.layer_stride + plan.level[a.level].offset;
  buffer->stride = static_cast<uint32_t>(((pages - 1) << 14) | 1);
  if (plan.compressed) {
    const uint64_t md_lines = plan.metadata_layer_stride / 128;
    if (md_lines == 0 || md_lines - 1 >= (1ull << 18)) [[unlikely]] return Status::Invalid;
    buffer->comp_base = a.address + plan.metadata_offset + static_cast<uint64_t>(a.first_layer) * plan.metadata_layer_stride +
                        plan.metadata_level_offset[a.level];
    buffer->comp_stride = static_cast<uint32_t>((md_lines - 1) << 14);
  }
  const cs::ZLSTiling tiling = desc.layout == AgxLayout::Twiddled ? cs::ZLSTiling::kTwiddled : cs::ZLSTiling::kGpu;
  const bool load = a.load || force_load;
  cs::ZLSControl* const words[2] = {control, partial};
  for (cs::ZLSControl* c : words) {
    const bool l = c == partial ? true : load;
    if (is_depth) {
      c->z_load = l;
      c->z_store = a.store;
      c->z_load_tiling = tiling;
      c->z_store_tiling = tiling;
      c->z_load_compress = plan.compressed;
      c->z_store_compress = plan.compressed;
      c->z_format = format;
    } else {
      c->s_load = l;
      c->s_store = a.store;
      c->s_load_tiling = tiling;
      c->s_store_tiling = tiling;
      c->s_load_compress = plan.compressed;
      c->s_store_compress = plan.compressed;
    }
  }
  const uint32_t w = desc.width >> a.level, h = desc.height >> a.level;
  *width = w ? w : 1;
  *height = h ? h : 1;
  return Status::Ok;
}

uint64_t control_word(const cs::ZLSControl& control, bool* ok) {
  uint8_t bytes[8];
  if (!cs::pack(control, ByteView(bytes, 8))) [[unlikely]] {
    *ok = false;
    return 0;
  }
  uint64_t word = 0;
  for (uint32_t i = 0; i < 8; ++i) word |= static_cast<uint64_t>(bytes[i]) << (8 * i);
  return word;
}

}  // namespace

Status agx_zls_setup(const AgxZlsInputs& inputs, AgxZlsSetup* out) {
  if (inputs.layers == 0) [[unlikely]] return Status::Invalid;
  AgxZlsSetup setup;
  cs::ZLSControl control, partial;
  uint32_t dw = 0, dh = 0, sw = 0, sh = 0;
  Status status = zls_attachment(inputs.depth, true, inputs.layers, inputs.incomplete_area, &control, &partial, &setup.depth, &dw, &dh);
  if (status != Status::Ok) [[unlikely]] return status;
  status = zls_attachment(inputs.stencil, false, inputs.layers, inputs.incomplete_area, &control, &partial, &setup.stencil, &sw, &sh);
  if (status != Status::Ok) [[unlikely]] return status;
  if (inputs.depth.present && inputs.stencil.present && (dw != sw || dh != sh)) [[unlikely]] return Status::Invalid;
  const uint32_t width = inputs.depth.present ? dw : sw, height = inputs.depth.present ? dh : sh;
  bool ok = true;
  setup.zls_ctrl = control_word(control, &ok);
  setup.zls_ctrl_partial = control_word(partial, &ok);
  if (width != 0) {
    cs::CRISPZLSPixels pixels;
    pixels.x = width;
    pixels.y = height;
    uint8_t bytes[4];
    if (!cs::pack(pixels, ByteView(bytes, 4))) [[unlikely]] return Status::Invalid;
    setup.isp_zls_pixels = static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8 | static_cast<uint32_t>(bytes[2]) << 16 |
                           static_cast<uint32_t>(bytes[3]) << 24;
  }
  if (!ok) [[unlikely]] return Status::Invalid;
  const bool z16 = inputs.depth.present && inputs.depth.desc->channels == static_cast<uint8_t>(cs::Channels::kR16);
  if (z16 && inputs.depth_clear > 0xffff) [[unlikely]] return Status::Invalid;   // unorm16 in the low 16 bits
  setup.isp_bgobjdepth = inputs.depth_clear;
  setup.isp_bgobjvals = inputs.stencil_clear | 0x300u;
  *out = setup;
  return Status::Ok;
}

}  // namespace hardware::agx
