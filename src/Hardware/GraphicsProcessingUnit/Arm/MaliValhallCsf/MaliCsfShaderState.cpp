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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfShaderState.hpp"

namespace hardware::mali_csf {

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 56;   // the Resource entry's 56-bit address
constexpr uint32_t kMaxDimension = 65536;               // Width / Height: 16 bits, minus 1

constexpr bool is_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

const char* wrap_name(WrapMode mode) {
  switch (mode) {
    case WrapMode::Repeat: return "Repeat";
    case WrapMode::ClampToEdge: return "Clamp to Edge";
    case WrapMode::ClampToBorder: return "Clamp to Border";
    case WrapMode::MirroredRepeat: return "Mirrored Repeat";
    case WrapMode::MirroredClampToEdge: return "Mirrored Clamp to Edge";
  }
  return "Clamp to Edge";
}

const char* stage_name(ShaderStage stage) {
  switch (stage) {
    case ShaderStage::Compute: return "Compute";
    case ShaderStage::Fragment: return "Fragment";
    case ShaderStage::Vertex: return "Vertex";
  }
  return "Fragment";
}

// The 16-bit preload mask as the nested "Preload" structure's bytes (little-endian).
struct PreloadBytes {
  uint8_t bytes[2];
};

}  // namespace

Status encode_shader_program(uint32_t arch, const ShaderProgramDesc& p, ByteView memory) {
  const desc::Layout* layout = find_layout("Shader Program", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (p.binary == 0 || (p.binary & 15) != 0 || (p.register_allocation != 0 && p.register_allocation != 2) || (p.preload_mask >> 16) != 0 ||
      memory.size() < layout_bytes(*layout)) [[unlikely]]
    return Status::InvalidArgument;
  const PreloadBytes preload{{static_cast<uint8_t>(p.preload_mask), static_cast<uint8_t>(p.preload_mask >> 8)}};
  DescriptorWriter w(*layout, arch, memory);
  w.set_enum("Stage", stage_name(p.stage)).set("Register allocation", p.register_allocation).set_bytes("Preload", ConstByteView(preload.bytes)).set("Binary", p.binary);
  if (p.stage == ShaderStage::Fragment) {
    w.set_enum("Fragment coverage bitmask type", "GL").set_bool("Requires helper threads", p.helper_threads);
  } else if (p.stage == ShaderStage::Vertex && arch < 12) {
    w.set_enum("Vertex warp limit", p.warp_limit == WarpLimit::Half ? "Half" : "Full");
  }
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_local_storage(uint32_t arch, ByteView memory) {
  const desc::Layout* layout = find_layout("Local Storage", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (memory.size() < layout_bytes(*layout)) [[unlikely]] return Status::InvalidArgument;
  DescriptorWriter w(*layout, arch, memory);   // (the defaults: no TLS, WLS instances "no workgroup memory")
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_resource_table(uint32_t arch, ArrayView<const ResourceEntry> entries, DescriptorArena& arena, uint64_t* srt_value) {
  *srt_value = 0;
  const desc::Layout* layout = find_layout("Resource", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (entries.empty() || entries.size() > kMaxResourceTableEntries) [[unlikely]] return Status::InvalidArgument;
  for (const ResourceEntry& e : entries) {
    const bool bad = (e.count != 0 && (e.va == 0 || (e.va & 31) != 0 || e.va >= kAddressLimit)) || (e.count == 0 && e.va != 0);
    if (bad) [[unlikely]] return Status::InvalidArgument;
  }
  const uint32_t count = (static_cast<uint32_t>(entries.size()) + 3) & ~3u;
  const uint32_t entry_bytes = layout_bytes(*layout);
  ByteView table;
  uint64_t table_va = 0;
  if (!arena.allocate(uint64_t{count} * entry_bytes, kResourceTableAlignment, &table, &table_va)) [[unlikely]] return Status::OutOfMemory;
  uint32_t index = 0;
  for (const ResourceEntry& e : entries) {
    const ByteView slot = table.subview(uint64_t{index} * entry_bytes, entry_bytes);
    ++index;
    if (e.count == 0) continue;   // a null entry stays zero (no descriptors)
    DescriptorWriter w(*layout, arch, slot);
    w.set("Address", e.va).set("Size", uint64_t{e.count} * kResourceDescriptorBytes);
    if (!w.finish()) [[unlikely]] return Status::InvalidArgument;
  }
  *srt_value = table_va | count;   // (64-byte aligned: the count lives in the low 6 bits)
  return Status::Ok;
}

Status encode_null_descriptor(uint32_t arch, ByteView memory) {
  const desc::Layout* layout = find_layout("Null Descriptor", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (memory.size() < layout_bytes(*layout)) [[unlikely]] return Status::InvalidArgument;
  DescriptorWriter w(*layout, arch, memory);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_buffer(uint32_t arch, uint64_t va, uint64_t bytes, ByteView memory) {
  const desc::Layout* layout = find_layout("Buffer", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (va == 0 || bytes == 0 || memory.size() < layout_bytes(*layout) || (arch == 10 && (bytes >> 32) != 0)) [[unlikely]] return Status::InvalidArgument;
  DescriptorWriter w(*layout, arch, memory);
  w.set_enum("Buffer type", "Simple").set("Address", va).set("Size", bytes & 0xFFFF'FFFFu);
  if (arch != 10) w.set("Size hi", bytes >> 32);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

int64_t vertex_pixel_format(VertexFormat format, uint32_t arch) {
  const char* name = "RGBA32F";
  const char* order = "RGBA";
  switch (format) {
    case VertexFormat::Float1: name = "R32F", order = "RGB1"; break;
    case VertexFormat::Float2: name = "RG32F", order = "RGB1"; break;
    case VertexFormat::Float3: name = "RGB32F", order = "RGB1"; break;
    case VertexFormat::Float4: break;
  }
  const int64_t base = descriptor_enum("Format", name, arch);
  const int64_t components = descriptor_enum("RGB Component Order", order, arch);
  if (base < 0 || components < 0) [[unlikely]] return -1;
  return base << 12 | components;
}

bool npot_divisor(uint32_t divisor, NpotDivisor* out) {
  *out = NpotDivisor();
  if (divisor < 3 || is_power_of_two(divisor)) [[unlikely]] return false;
  const uint32_t r = 31u - static_cast<uint32_t>(__builtin_clz(divisor));   // floor(log2 d), 1..31
  const uint64_t f0 = (uint64_t{1} << (32 + r)) + divisor / 2;              // at most 2^63 + 2^31: no wrap
  const uint64_t fi = f0 / divisor;                                          // in (2^31, 2^32)
  const uint64_t ff = f0 - fi * divisor;
  out->r = r;
  out->d = static_cast<uint32_t>(fi - (uint64_t{1} << 31));
  out->e = ff > divisor / 2;
  return true;
}

Status encode_attribute(uint32_t arch, const AttributeDesc& a, ByteView memory) {
  const desc::Layout* layout = find_layout("Attribute", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  const int64_t format = vertex_pixel_format(a.format, arch);
  if (format < 0) [[unlikely]] return Status::Unsupported;
  if (memory.size() < layout_bytes(*layout) || a.offset > 0x7FFF'FFFFu) [[unlikely]] return Status::InvalidArgument;
  const char* type = "1D";
  uint32_t stride = a.stride, r = 0, d = 0;
  bool e = false;
  if (a.per_instance) {
    if (a.divisor == 0) {
      type = "1D POT Divisor";   // (every instance reads element 0: a shift of 0 over a stride of 0)
      stride = 0;
    } else if (is_power_of_two(a.divisor)) {
      type = "1D POT Divisor";
      r = static_cast<uint32_t>(__builtin_ctz(a.divisor));
    } else {
      NpotDivisor npot;
      if (!npot_divisor(a.divisor, &npot)) [[unlikely]] return Status::InvalidArgument;
      type = "1D NPOT Divisor";
      r = npot.r;
      d = npot.d;
      e = npot.e;
    }
  }
  DescriptorWriter w(*layout, arch, memory);
  w.set_enum("Attribute type", type)
      .set_bool("Offset enable", true)
      .set("Format", static_cast<uint64_t>(format))
      .set("Table", kTableAttributeBuffer)
      .set_enum("Frequency", a.per_instance ? "Instance" : "Vertex")
      .set("Divisor R", r)
      .set("Divisor E", e ? 1 : 0)
      .set("Offset", a.offset)
      .set("Buffer index", a.buffer_index)
      .set("Stride", stride)
      .set("Divisor D", d);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_sampler(uint32_t arch, const SamplerState& s, ByteView memory) {
  const desc::Layout* layout = find_layout("Sampler", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (memory.size() < layout_bytes(*layout)) [[unlikely]] return Status::InvalidArgument;
  DescriptorWriter w(*layout, arch, memory);
  w.set_enum("Wrap Mode S", wrap_name(s.wrap_s))
      .set_enum("Wrap Mode T", wrap_name(s.wrap_t))
      .set_enum("Wrap Mode R", wrap_name(s.wrap_r))
      .set_bool("Minify nearest", !s.linear_min)
      .set_bool("Magnify nearest", !s.linear_mag)
      .set_bool("Round to nearest even", s.linear_min || s.linear_mag)
      .set_bool("Normalized Coordinates", s.normalized)
      .set_enum("Mipmap Mode", "None")
      .set_enum("Compare Function", "Never")
      .set("Border Color R", s.border[0])
      .set("Border Color G", s.border[1])
      .set("Border Color B", s.border[2])
      .set("Border Color A", s.border[3]);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_texture(uint32_t arch, const TextureDesc& t, ByteView texture, ByteView plane, uint64_t plane_va) {
  const desc::Layout* texture_layout = find_layout("Texture", arch);
  const desc::Layout* plane_layout = find_layout("Generic Plane", arch);
  if (texture_layout == nullptr || plane_layout == nullptr) [[unlikely]] return Status::Unsupported;
  const int64_t format = color_pixel_format(t.format, arch);
  if (format < 0) [[unlikely]] return Status::Unsupported;
  const bool bad = t.width == 0 || t.height == 0 || t.width > kMaxDimension || t.height > kMaxDimension || t.va == 0 || (t.va & 63) != 0 ||
                   (t.row_stride & 15) != 0 || t.row_stride < uint64_t{t.width} * 4 || plane_va == 0 || (plane_va & 31) != 0 ||
                   texture.size() < layout_bytes(*texture_layout) || plane.size() < layout_bytes(*plane_layout);
  if (bad) [[unlikely]] return Status::InvalidArgument;
  const uint64_t bytes = uint64_t{t.row_stride} * t.height;
  if (arch == 10 && (bytes >> 32) != 0) [[unlikely]] return Status::InvalidArgument;
  DescriptorWriter p(*plane_layout, arch, plane);
  p.set_enum("Clump ordering", "Linear")
      .set_enum("Clump format", "RAW32")
      .set("Size", bytes & 0xFFFF'FFFFu)
      .set("Pointer", t.va)
      .set("Row stride", t.row_stride)
      .set("Slice stride", bytes & 0xFFFF'FFFFu)
      .set("Width", t.width)
      .set("Height", t.height);
  if (arch != 10) p.set("Size hi", bytes >> 32).set("Slice stride hi", bytes >> 32);
  if (!p.finish()) [[unlikely]] return Status::InvalidArgument;
  // Identity swizzle: output channel i takes channel i (enum Channel R 0, G 1, B 2, A 3), 3 bits each; the format word carries the BGRA order.
  constexpr uint32_t kIdentity = 0u | 1u << 3 | 2u << 6 | 3u << 9;
  DescriptorWriter w(*texture_layout, arch, texture);
  w.set_enum("Dimension", "2D")
      .set("Format", static_cast<uint64_t>(format))
      .set("Width", t.width)
      .set("Height", t.height)
      .set("Swizzle", kIdentity)
      .set_bool("Texel interleave", false)
      .set("Levels", 1)
      .set("Sample count", 1)
      .set("Surfaces", plane_va)
      .set("Array size", 1)
      .set("Depth", 1);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

}  // namespace hardware::mali_csf
