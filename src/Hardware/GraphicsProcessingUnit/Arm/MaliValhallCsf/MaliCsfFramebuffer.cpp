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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFramebuffer.hpp"

namespace hardware::mali_csf {

namespace {

constexpr uint32_t kTilerCompletedOffset = 40;   // Tiler Context words 10..13: completed top, completed bottom (10.10)
constexpr uint32_t kMaxColorBufferAllocation = 255u << 10;
constexpr uint32_t kMaxDimension = 65536;

constexpr uint32_t ceil_log2(uint32_t v) { return v <= 1 ? 0 : 32u - static_cast<uint32_t>(__builtin_clz(v - 1)); }
constexpr bool is_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// Sample offsets from the pixel centre in 1/16 pixel (MaliValhallJm.md 11.8), per pattern in enum order.
struct SampleOffset {
  int8_t x, y;
};
constexpr SampleOffset kSingle[] = {{0, 0}};
constexpr SampleOffset kOrdered4[] = {{-4, -4}, {4, -4}, {-4, 4}, {4, 4}};
constexpr SampleOffset kRotated4[] = {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}};
constexpr SampleOffset kD3D8[] = {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}};
constexpr SampleOffset kD3D16[] = {{1, 1},  {-1, -3}, {-3, 2}, {4, -1},  {-5, -2}, {2, 5},   {5, 3}, {3, -5},
                                   {-2, 6}, {0, -7},  {-4, -6}, {-6, 4}, {-8, 0},  {7, -4}, {6, 7}, {-7, -8}};
struct PatternTable {
  const SampleOffset* offsets;
  uint32_t count;
};
constexpr PatternTable kPatterns[kSamplePatterns] = {
    {kSingle, 1}, {kOrdered4, 4}, {kRotated4, 4}, {kD3D8, 8}, {kD3D16, 16},
};

void put16(ByteView out, uint64_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value);
  out[at + 1] = static_cast<uint8_t>(value >> 8);
}
void put32(ByteView out, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put64(ByteView out, uint64_t at, uint64_t value) {
  put32(out, at, static_cast<uint32_t>(value));
  put32(out, at + 4, static_cast<uint32_t>(value >> 32));
}

const char* frame_mode_name(FrameShaderMode mode) {
  switch (mode) {
    case FrameShaderMode::Never: return "Never";
    case FrameShaderMode::Always: return "Always";
    case FrameShaderMode::Intersect: return "Intersect";
  }
  return "Never";
}

// Packs a nested structure of up to 16 bytes (RT Buffer, RT Clear) for set_bytes().
struct Packed16 {
  uint8_t bytes[16] = {};
};
template <typename Fill>
[[nodiscard]] bool pack_nested(const char* name, uint32_t arch, Packed16* out, Fill&& fill) {
  const desc::Layout* layout = find_layout(name, arch);
  if (layout == nullptr || layout_bytes(*layout) > sizeof(out->bytes)) [[unlikely]] return false;
  DescriptorWriter writer(*layout, arch, ByteView(out->bytes));
  fill(writer);
  return writer.finish();
}

[[nodiscard]] bool valid_target_memory(uint64_t va, uint32_t row_stride, uint32_t min_row, uint32_t height) {
  uint64_t bytes = 0;
  return va != 0 && (va & 63) == 0 && (row_stride & 15) == 0 && row_stride >= min_row && !__builtin_mul_overflow(uint64_t{row_stride}, height, &bytes) &&
         (bytes >> 32) == 0 && va + bytes > va;
}

// The RGB Render Target of colour target `index` at `memory` (64 bytes).
[[nodiscard]] bool write_render_target(uint32_t arch, const FramebufferDesc& desc, uint32_t index, uint32_t buffer_offset, ByteView memory) {
  const ColorTarget& t = desc.colors[index];
  const desc::Layout* layout = find_layout("RGB Render Target", arch);
  Packed16 buffer, clear;
  const uint32_t surface = t.row_stride * desc.height;
  const bool packed = pack_nested("RT Buffer", arch, &buffer, [&](DescriptorWriter& w) {
    w.set("Base", t.va).set("Row Stride", t.row_stride).set("Surface Stride", surface);
  });
  const uint32_t clear_word = t.clear ? t.clear_rgba8 : 0;
  const bool cleared = pack_nested("RT Clear", arch, &clear, [&](DescriptorWriter& w) {
    w.set("Color 0", clear_word).set("Color 1", clear_word).set("Color 2", clear_word).set("Color 3", clear_word);
  });
  if (layout == nullptr || !packed || !cleared) [[unlikely]] return false;
  DescriptorWriter rt(*layout, arch, memory);
  rt.set("Internal Buffer Offset", buffer_offset)
      .set_enum("Internal Format", "R8G8B8A8")
      .set_bool("Write Enable", t.store)
      .set_enum("Writeback Format", "R8G8B8A8")
      .set_enum("Writeback Block Format", "Linear")
      .set_enum("Writeback MSAA", "Single")
      .set_bool("sRGB", color_is_srgb(t.format))
      .set("Swizzle", color_swizzle(t.format))
      .set_bool("Clean Tile Write Enable", t.clear && t.store)
      .set_bytes("Writeback buffer", ConstByteView(buffer.bytes))
      .set_bytes("Clear", ConstByteView(clear.bytes));
  return rt.finish();
}

// The ZS Target of the depth target at `memory` (the 64-byte ZS CRC Extension).
[[nodiscard]] bool write_zs_target(uint32_t arch, const FramebufferDesc& desc, ByteView memory) {
  const DepthTarget& d = desc.depth;
  const desc::Layout* layout = find_layout("ZS Target", arch);
  if (layout == nullptr) [[unlikely]] return false;
  DescriptorWriter zs(*layout, arch, memory);
  zs.set_enum("Write Format", d.format == DepthFormat::D32Float ? "D32" : "D24S8")
      .set_enum("Block Format", "Linear")
      .set_enum("MSAA", "Single")
      .set_bool("Clean Tile Write Enable", d.clear && d.store)
      .set("Base", d.va)
      .set("Row Stride", d.row_stride)
      .set("Surface Stride", d.row_stride * desc.height);
  return zs.finish();
}

[[nodiscard]] Status check_desc(uint32_t arch, const FramebufferDesc& desc) {
  if (arch < 10 || arch > 14) [[unlikely]] return Status::Unsupported;
  const uint32_t n = static_cast<uint32_t>(desc.colors.size());
  if (desc.width == 0 || desc.height == 0 || desc.width > kMaxDimension || desc.height > kMaxDimension || n == 0 || n > kMaxColorTargets ||
      desc.samples != 1 || desc.tiler_context_va == 0 || (desc.tiler_context_va & 63) != 0 || desc.sample_positions_va == 0 ||
      (desc.sample_positions_va & 63) != 0) [[unlikely]]
    return Status::InvalidArgument;
  uint32_t color_bytes = 0;
  for (const ColorTarget& t : desc.colors) {
    if (!valid_target_memory(t.va, t.row_stride, desc.width * color_bytes_per_pixel(t.format), desc.height)) [[unlikely]]
      return Status::InvalidArgument;
    color_bytes += color_bytes_per_pixel(t.format);
  }
  const DepthTarget& d = desc.depth;
  if (d.format != DepthFormat::None && !valid_target_memory(d.va, d.row_stride, desc.width * depth_bytes_per_pixel(d.format), desc.height))
    [[unlikely]]
    return Status::InvalidArgument;
  const TileSize& tile = desc.tile;
  uint64_t tile_bytes = uint64_t{color_bytes} * tile.tile_pixels;
  if (!is_power_of_two(tile.tile_pixels) || tile.tile_pixels < kMinTilePixels || tile.tile_pixels > kMaxTilePixels ||
      (tile.color_buffer_allocation & 1023) != 0 || tile.color_buffer_allocation > kMaxColorBufferAllocation ||
      tile.color_buffer_allocation < tile_bytes) [[unlikely]]
    return Status::InvalidArgument;
  if (desc.frame_shader_dcds_va == 0 &&
      (desc.pre_frame_0 != FrameShaderMode::Never || desc.pre_frame_1 != FrameShaderMode::Never || desc.post_frame != FrameShaderMode::Never))
    [[unlikely]]
    return Status::InvalidArgument;
  if ((desc.frame_shader_dcds_va & 63) != 0) [[unlikely]] return Status::InvalidArgument;
  const bool bounded = desc.bound_max_x != 0 || desc.bound_max_y != 0;
  if (bounded && (desc.bound_min_x > desc.bound_max_x || desc.bound_min_y > desc.bound_max_y || desc.bound_max_x >= desc.width ||
                  desc.bound_max_y >= desc.height)) [[unlikely]]
    return Status::InvalidArgument;
  return Status::Ok;
}

}  // namespace

int64_t color_pixel_format(ColorFormat format, uint32_t arch) {
  const int64_t base = descriptor_enum("Format", "RGBA8 UNORM", arch);
  const int64_t order = descriptor_enum("RGB Component Order", color_is_bgra(format) ? "BGRA" : "RGBA", arch);
  if (base < 0 || order < 0) [[unlikely]] return -1;
  return base << 12 | order | (color_is_srgb(format) ? int64_t{1} << 20 : 0);
}

uint32_t color_swizzle(ColorFormat format) {
  // Output channel i takes channel swizzle[i] (enum Channel: R 0, G 1, B 2, A 3); 3 bits each.
  const uint32_t r = color_is_bgra(format) ? 2 : 0, b = color_is_bgra(format) ? 0 : 2;
  return r | 1u << 3 | b << 6 | 3u << 9;
}

TileBudget tile_budget(const GpuId& id, const GpuInfo& info) {
  const ModelConstants* model = model_constants(id, info);
  // (section 19: no tile-buffer sizes are known for G510, G620, G625; the smallest known row, G310v1, is safe)
  const uint32_t color = model != nullptr ? model->colour_tile_buffer_bytes : 16384;
  const uint32_t depth = model != nullptr ? model->z_tile_buffer_bytes : 8192;
  return TileBudget{color / 2, depth / 2};
}

Status select_tile_size(const TileBudget& budget, uint32_t color_bytes, uint32_t depth_bytes, uint32_t samples, TileSize* out) {
  *out = TileSize();
  if (samples == 0 || samples > 16 || budget.color_bytes == 0 || budget.depth_bytes == 0 || color_bytes > 1024 || depth_bytes > 64) [[unlikely]]
    return Status::InvalidArgument;
  const uint32_t color_shift = ceil_log2(color_bytes * samples), depth_shift = ceil_log2(depth_bytes * samples);
  uint32_t tile = color_shift < 32 ? budget.color_bytes >> color_shift : 0;
  if (depth_bytes != 0) {
    const uint32_t by_depth = depth_shift < 32 ? budget.depth_bytes >> depth_shift : 0;
    tile = by_depth < tile ? by_depth : tile;
  }
  // A power of two (the budgets are; a non-power-of-two budget is rounded down).
  tile = tile == 0 ? 0 : 1u << (31 - __builtin_clz(tile));
  if (tile < kMinTilePixels) tile *= 2;   // gives up the second tile in flight
  if (tile < kMinTilePixels) [[unlikely]] return Status::Unsupported;
  tile = tile > kMaxTilePixels ? kMaxTilePixels : tile;
  const uint64_t bytes = uint64_t{color_bytes} * samples * tile;
  const uint64_t allocation = (bytes + 1023) & ~uint64_t{1023};
  if (allocation > kMaxColorBufferAllocation) [[unlikely]] return Status::Unsupported;
  out->tile_pixels = tile;
  out->color_buffer_allocation = static_cast<uint32_t>(allocation == 0 ? 1024 : allocation);
  return Status::Ok;
}

bool write_sample_positions(ByteView out) {
  if (out.size() < kSamplePositionBytes) [[unlikely]] return false;
  out.first(kSamplePositionBytes).fill(0);
  for (uint32_t p = 0; p < kSamplePatterns; ++p) {
    const uint64_t table = uint64_t{p} * kSampleTableBytes;
    for (uint32_t s = 0; s < kPatterns[p].count; ++s) {
      const SampleOffset o = kPatterns[p].offsets[s];
      put16(out, table + s * 4, static_cast<uint32_t>((o.x + 8) * 16));
      put16(out, table + s * 4 + 2, static_cast<uint32_t>((o.y + 8) * 16));
    }
    put16(out, table + 32 * 4, 128);   // the pixel origin: the centre
    put16(out, table + 32 * 4 + 2, 128);
  }
  return true;
}

int32_t sample_pattern_for(uint32_t samples) {
  switch (samples) {
    case 1: return 0;
    case 4: return 2;
    case 8: return 3;
    case 16: return 4;
    default: return -1;
  }
}

Status encode_framebuffer(uint32_t arch, const FramebufferDesc& desc, DescriptorArena& arena, FramebufferEncoded* out) {
  *out = FramebufferEncoded();
  const Status checked = check_desc(arch, desc);
  if (checked != Status::Ok) [[unlikely]] return checked;
  const uint32_t n = static_cast<uint32_t>(desc.colors.size());
  const bool has_depth = desc.depth.format != DepthFormat::None;
  const bool has_stencil = desc.depth.format == DepthFormat::D24UnormS8;
  const int32_t pattern = sample_pattern_for(desc.samples);
  const uint64_t sample_locations = desc.sample_positions_va + uint64_t(pattern) * kSampleTableBytes;
  const bool bounded = desc.bound_max_x != 0 || desc.bound_max_y != 0;
  const uint32_t min_x = bounded ? desc.bound_min_x : 0, min_y = bounded ? desc.bound_min_y : 0;
  const uint32_t max_x = bounded ? desc.bound_max_x : desc.width - 1, max_y = bounded ? desc.bound_max_y : desc.height - 1;
  out->bbox_min = min_y << 16 | min_x;
  out->bbox_max = max_y << 16 | max_x;
  out->render_target_count = n;
  out->zs_extension = has_depth;
  uint32_t color_write_mask = 0, clean_mask = 0;
  for (uint32_t i = 0; i < n; ++i) {
    color_write_mask |= desc.colors[i].store ? 1u << i : 0;
    clean_mask |= desc.colors[i].clear && desc.colors[i].store ? 1u << i : 0;
  }
  const bool z_write = has_depth && desc.depth.store, z_preload = has_depth && !desc.depth.clear;
  const char* z_internal = desc.depth.format == DepthFormat::D24UnormS8 ? "D24" : "D32";

  // The render targets and the ZS target (the same descriptors on every version; on v10..v13 they follow the header in one block).
  const bool v14 = arch >= 14;
  const uint64_t header = v14 ? 0 : kFbdHeaderBytes;
  const uint64_t block = header + (has_depth ? kZsExtensionBytes : 0) + uint64_t{n} * kRenderTargetBytes;
  ByteView memory;
  uint64_t va = 0;
  if (!arena.allocate(block, 64, &memory, &va)) [[unlikely]] return Status::OutOfMemory;
  const uint64_t zs_offset = header, rt_offset = header + (has_depth ? kZsExtensionBytes : 0);
  out->zs_va = has_depth ? va + zs_offset : 0;
  out->render_targets_va = va + rt_offset;
  uint32_t buffer_offset = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (!write_render_target(arch, desc, i, buffer_offset, memory.subview(rt_offset + uint64_t{i} * kRenderTargetBytes, kRenderTargetBytes)))
      [[unlikely]]
      return Status::InvalidArgument;
    buffer_offset += color_bytes_per_pixel(desc.colors[i].format) * desc.samples * desc.tile.tile_pixels;
  }
  if (has_depth && !write_zs_target(arch, desc, memory.subview(zs_offset, kZsExtensionBytes))) [[unlikely]] return Status::InvalidArgument;

  if (!v14) {
    const desc::Layout* params = find_layout("Framebuffer Parameters", arch);
    const desc::Layout* padding = find_layout("Framebuffer Padding", arch);
    const int32_t padding_at = aggregate_offset("Framebuffer", "Padding", arch);
    if (params == nullptr || padding == nullptr || padding_at < 0 || uint64_t(padding_at) + layout_bytes(*padding) != kFbdHeaderBytes ||
        layout_bytes(*params) > uint32_t(padding_at)) [[unlikely]]
      return Status::Unsupported;
    DescriptorWriter p(*params, arch, memory.first(layout_bytes(*params)));
    p.set_enum("Pre Frame 0", frame_mode_name(desc.pre_frame_0))
        .set_enum("Pre Frame 1", frame_mode_name(desc.pre_frame_1))
        .set_enum("Post Frame", frame_mode_name(desc.post_frame))
        .set("Frame argument", desc.frame_argument)
        .set("Sample Locations", sample_locations)
        .set("Frame Shader DCDs", desc.frame_shader_dcds_va)
        .set("Width", desc.width)
        .set("Height", desc.height)
        .set("Bound Min X", min_x)
        .set("Bound Min Y", min_y)
        .set("Bound Max X", max_x)
        .set("Bound Max Y", max_y)
        .set("Sample Count", desc.samples)
        .set("Sample Pattern", static_cast<uint64_t>(pattern))
        .set("Effective Tile Size", desc.tile.tile_pixels)
        .set_bool("First provoking vertex", desc.first_provoking_vertex)
        .set("Render Target Count", n)
        .set("Color Buffer Allocation", desc.tile.color_buffer_allocation)
        .set("Tiler", desc.tiler_context_va);
    if (has_depth) {
      p.set_enum("Z Internal Format", z_internal)
          .set_bool("Z Write Enable", z_write)
          .set_bool("Z Preload Enable", z_preload)
          .set("Z Clear", desc.depth.clear_depth_bits)
          .set_bool("Has ZS CRC Extension", true);
      if (has_stencil)
        p.set("S Clear", desc.depth.clear_stencil).set_bool("S Write Enable", desc.depth.store).set_bool("S Preload Enable", !desc.depth.clear);
    }
    if (!p.finish()) [[unlikely]] return Status::InvalidArgument;
    uint64_t pointer = 0;
    if (!pack_value("Framebuffer pointer", arch, &pointer, [&](DescriptorWriter& w) {
          w.set_bool("ZS CRC Extension present", has_depth).set("Render target count", n).set("Pointer", va);
        })) [[unlikely]]
      return Status::Unsupported;
    out->fbd_va = va;
    out->fbd_pointer = pointer;
    return Status::Ok;
  }

  // v14: the image of the FRAGMENT staging registers r0..r55 (64-byte aligned, one 32-bit word per register).
  ByteView image;
  uint64_t image_va = 0;
  if (!arena.allocate(uint64_t{kFragmentImageRegisters} * 4, 64, &image, &image_va)) [[unlikely]] return Status::OutOfMemory;
  uint64_t flags0 = 0, flags1 = 0, flags2 = 0, flags3 = 0, size = 0, bbox = 0;
  const bool packed =
      pack_value("Fragment Flags 0", arch, &flags0,
                 [&](DescriptorWriter& w) {
                   w.set_enum("Pre Frame 0", frame_mode_name(desc.pre_frame_0))
                       .set_enum("Pre Frame 1", frame_mode_name(desc.pre_frame_1))
                       .set_enum("Post Frame", frame_mode_name(desc.post_frame))
                       .set("Color Write Enable", color_write_mask);
                 }) &&
      pack_value("Fragment Flags 1", arch, &flags1,
                 [&](DescriptorWriter& w) {
                   w.set("Sample Count", desc.samples)
                       .set("Sample Pattern", static_cast<uint64_t>(pattern))
                       .set("Effective Tile Size", desc.tile.tile_pixels)
                       .set_bool("First provoking vertex", desc.first_provoking_vertex)
                       .set("Render Target Count", n)
                       .set("Color Buffer Allocation", desc.tile.color_buffer_allocation);
                 }) &&
      pack_value("Fragment Flags 2", arch, &flags2,
                 [&](DescriptorWriter& w) {
                   w.set("Color clean tile write enable", clean_mask);
                   if (has_depth)
                     w.set_enum("Z Internal Format", z_internal)
                         .set_bool("Z Write Enable", z_write)
                         .set_bool("Z clean tile write enable", desc.depth.clear && desc.depth.store);
                   if (has_stencil)
                     w.set("S Clear", desc.depth.clear_stencil)
                         .set_bool("S Write Enable", desc.depth.store)
                         .set_bool("S clean tile write enable", desc.depth.clear && desc.depth.store);
                 }) &&
      pack_value("Fragment Flags 3", arch, &flags3, [](DescriptorWriter&) {}) &&
      pack_value("Frame Size", arch, &size, [&](DescriptorWriter& w) { w.set("Width", desc.width).set("Height", desc.height); }) &&
      pack_value("Fragment Bounding Box", arch, &bbox, [&](DescriptorWriter& w) {
        w.set("Bound Min X", min_x).set("Bound Min Y", min_y).set("Bound Max X", max_x).set("Bound Max Y", max_y);
      });
  if (!packed) [[unlikely]] return Status::Unsupported;
  struct Slot {
    const char* name;
    uint64_t value;
    bool wide;
  };
  const Slot slots[] = {
      {"TEM_POINTER", 0, true},
      {"TEM_ROW_STRIDE", 0, false},
      {"FLAGS_3", flags3, false},
      {"BBOX_MIN", bbox & 0xFFFF'FFFFu, false},
      {"BBOX_MAX", bbox >> 32, false},
      {"FRAME_SIZE", size, false},
      {"FLAGS_0", flags0, false},
      {"FLAGS_1", flags1, false},
      {"FLAGS_2", flags2, false},
      {"Z_CLEAR", has_depth ? desc.depth.clear_depth_bits : 0, false},
      {"TILER_DESCRIPTOR_POINTER", desc.tiler_context_va, true},
      {"RTD_POINTER", out->render_targets_va, true},
      {"DBD_POINTER", out->zs_va, true},
      {"FRAME_ARG", desc.frame_argument, true},
      {"SAMPLE_POSITION_ARRAY_POINTER", sample_locations, true},
      {"FRAME_SHADER_DCD_POINTER", desc.frame_shader_dcds_va, true},
      {"VRS_IMAGE", 0, true},
      {"FBD_POINTER", image_va, true},
  };
  for (const Slot& s : slots) {
    const int32_t reg = cs::cs_staging_register("FRAGMENT", s.name, arch);
    if (reg < 0 || uint32_t(reg) + (s.wide ? 2 : 1) > kFragmentImageRegisters || (s.wide && (reg & 1) != 0)) [[unlikely]] return Status::Unsupported;
    if (s.wide)
      put64(image, uint64_t(reg) * 4, s.value);
    else
      put32(image, uint64_t(reg) * 4, static_cast<uint32_t>(s.value));
  }
  out->fbd_va = image_va;
  out->fbd_pointer = image_va;
  return Status::Ok;
}

Status encode_fragment_job(uint32_t arch, const FramebufferEncoded& fb, const FragmentJob& job, CsBuilder& stream) {
  const CsEncoding& e = stream.encoding();
  if (!e.ready() || e.arch() != arch || fb.fbd_va == 0) [[unlikely]] return Status::InvalidArgument;
  if (job.tiler_context_va == 0 || (job.range_reg & 1) != 0 || (job.scratch_reg & 1) != 0 || job.endpoint_slot == job.other_slot ||
      (job.range_reg < job.scratch_reg + 2 && job.scratch_reg < job.range_reg + 4)) [[unlikely]]
    return Status::InvalidArgument;
  const uint32_t endpoint = 1u << job.endpoint_slot, other = 1u << job.other_slot;
  if ((job.finish_wait_mask & (endpoint | other)) != (endpoint | other)) [[unlikely]] return Status::InvalidArgument;
  // The tiling (and any load into the staging registers) must be complete before the fragment job reads the polygon lists.
  stream.wait(endpoint | other);
  if (arch < 14) {
    const int32_t fbd = e.staging_register("FRAGMENT", "FBD_POINTER"), bmin = e.staging_register("FRAGMENT", "BBOX_MIN");
    const int32_t bmax = e.staging_register("FRAGMENT", "BBOX_MAX"), tem = e.staging_register("FRAGMENT", "TEM_POINTER");
    const int32_t tem_stride = e.staging_register("FRAGMENT", "TEM_ROW_STRIDE");
    if (fbd < 0 || bmin < 0 || bmax < 0 || tem < 0 || tem_stride < 0) [[unlikely]] return Status::Unsupported;
    // (the range and scratch registers must not be staging registers the fragment job reads)
    const uint32_t lo = static_cast<uint32_t>(fbd), hi = static_cast<uint32_t>(tem_stride);
    if ((job.range_reg + 3 >= lo && job.range_reg <= hi) || (job.scratch_reg + 1 >= lo && job.scratch_reg <= hi)) [[unlikely]]
      return Status::InvalidArgument;
    stream.move64(static_cast<uint32_t>(fbd), fb.fbd_pointer);
    stream.move32(static_cast<uint32_t>(bmin), fb.bbox_min);
    stream.move32(static_cast<uint32_t>(bmax), fb.bbox_max);
    stream.move64(static_cast<uint32_t>(tem), 0);
    stream.move32(static_cast<uint32_t>(tem_stride), 0);
    stream.emit(CsOp::RunFragment).set("Enable TEM", 0).set("Tile Order", 0);
  } else {
    if (job.range_reg < kFragmentImageRegisters || job.scratch_reg < kFragmentImageRegisters) [[unlikely]] return Status::InvalidArgument;
    stream.move64(job.scratch_reg, fb.fbd_va);
    stream.load_multiple(0, 0xFFFF, job.scratch_reg, 0);
    stream.load_multiple(16, 0xFFFF, job.scratch_reg, 64);
    stream.load_multiple(32, 0xFFFF, job.scratch_reg, 128);
    stream.load_multiple(48, 0xFF, job.scratch_reg, 192);
    stream.wait(other);
    stream.emit(CsOp::RunFragment2).set("Enable TEM", 0).set("Tile Order", 0).set("Base Register", 0).set("Staging Count", kFragmentImageRegisters);
  }
  // The completed chunk range of the pass (written by the tiler), then FINISH_FRAGMENT returns it to the heap.
  stream.move64(job.scratch_reg, job.tiler_context_va);
  stream.load_multiple(job.range_reg, 0xF, job.scratch_reg, static_cast<int32_t>(kTilerCompletedOffset));
  stream.wait(other);
  if (!stream.check_scoreboard(job.finish_wait_mask, job.finish_signal)) [[unlikely]] return Status::Unsupported;
  stream.emit(CsOp::FinishFragment)
      .set("Increment Fragment Completed", 1)
      .set("Wait Mask", job.finish_wait_mask)
      .set("First Heap Chunk", job.range_reg)
      .set("Last Heap Chunk", job.range_reg + 2)
      .set("Signal slot", job.finish_signal);
  if (!stream.ok()) [[unlikely]] return Status::Unsupported;
  return Status::Ok;
}

}  // namespace hardware::mali_csf
