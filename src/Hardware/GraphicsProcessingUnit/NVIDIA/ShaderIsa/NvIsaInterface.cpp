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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"

namespace hardware::nv_isa {
namespace {

// One row of the per-vertex table of 11.2: `count` consecutive 32-bit words from `base` (components), repeated `elements` times every
// `stride` bytes (arrays).
struct VertexRow {
  VertexAttribute attribute;
  uint16_t base;
  uint8_t components;
  uint8_t elements;
  uint8_t stride;
};

constexpr VertexRow kVertexRows[] = {
    {VertexAttribute::VprsTableIndex, 0x05c, 1, 1, 0},
    {VertexAttribute::PrimitiveId, 0x060, 1, 1, 0},
    {VertexAttribute::Layer, 0x064, 1, 1, 0},
    {VertexAttribute::ViewportIndex, 0x068, 1, 1, 0},
    {VertexAttribute::PointSize, 0x06c, 1, 1, 0},
    {VertexAttribute::Position, 0x070, 4, 1, 0},
    {VertexAttribute::Generic, 0x080, 4, kGenericAttributes, 16},
    {VertexAttribute::ClipDistance, 0x2c0, 1, kClipDistances, 4},
    {VertexAttribute::PointSpriteCoordinate, 0x2e0, 2, 1, 0},
    {VertexAttribute::FogCoordinate, 0x2e8, 1, 1, 0},
    {VertexAttribute::TessellationCoordinate, 0x2f0, 2, 1, 0},
    {VertexAttribute::InstanceId, 0x2f8, 1, 1, 0},
    {VertexAttribute::VertexId, 0x2fc, 1, 1, 0},
    {VertexAttribute::ViewportMask, 0x3a0, 1, 1, 0},
    {VertexAttribute::BarycentricNoPerspective, 0x3a8, 3, 1, 0},
    {VertexAttribute::BarycentricPerspective, 0x3b4, 3, 1, 0},
    {VertexAttribute::FrontFace, 0x3fc, 1, 1, 0},
};

const VertexRow* vertex_row(VertexAttribute attribute) {
  for (const VertexRow& row : kVertexRows)
    if (row.attribute == attribute) return &row;
  return nullptr;
}

uint32_t row_span(const VertexRow& row) { return row.elements == 1 ? row.components * 4u : row.elements * uint32_t{row.stride}; }

// Replaces bits [start, start + width) of an instruction held as 64-bit words (bit n in word n / 64). The field must not straddle words
// (none of the fields patched here does).
[[nodiscard]] bool replace_field(ArrayView<uint64_t> words, uint32_t start, uint32_t width, uint64_t value) {
  if (width == 0 || width > 63 || (start % 64) + width > 64 || start / 64 >= words.size()) [[unlikely]] return false;
  if ((value >> width) != 0) [[unlikely]] return false;
  const uint64_t mask = ((uint64_t{1} << width) - 1) << (start % 64);
  uint64_t& word = words[start / 64];
  word = (word & ~mask) | (value << (start % 64));
  return true;
}

// The number of 64-bit words of one instruction (the NV50 short form lives in the low half of one word).
uint32_t instruction_words(const Generation& generation) { return generation.instruction_bytes == 16 ? 2u : 1u; }

}  // namespace

bool vertex_attribute_address(VertexAttribute attribute, uint32_t index, uint32_t component, uint32_t* out) {
  const VertexRow* row = vertex_row(attribute);
  if (row == nullptr || index >= row->elements || component >= row->components) [[unlikely]] return false;
  *out = row->base + index * uint32_t{row->stride} + component * 4;
  return true;
}

bool patch_attribute_address(PatchAttribute attribute, uint32_t index, uint32_t component, uint32_t* out) {
  switch (attribute) {
    case PatchAttribute::TessLevelOuter:
      if (index != 0 || component >= 4) [[unlikely]] return false;
      *out = component * 4;
      return true;
    case PatchAttribute::TessLevelInner:
      if (index != 0 || component >= 2) [[unlikely]] return false;
      *out = 0x010 + component * 4;
      return true;
    case PatchAttribute::Generic: {
      if (component >= 4 || index >= kPatchGenerics) [[unlikely]] return false;
      *out = 0x020 + index * 16 + component * 4;
      return true;
    }
    case PatchAttribute::Unknown:
      break;
  }
  return false;
}

AttributeLocation vertex_attribute_at(uint32_t address) {
  AttributeLocation location;
  if ((address & 3) != 0 || address > 0x3fc) [[unlikely]] return location;
  for (const VertexRow& row : kVertexRows) {
    if (address < row.base || address - row.base >= row_span(row)) continue;
    const uint32_t offset = address - row.base;
    const uint32_t element = row.elements == 1 ? 0 : offset / row.stride;
    const uint32_t component = (row.elements == 1 ? offset : offset % row.stride) / 4;
    if (component >= row.components) return location;   // inside an array element's padding (none in this table)
    location.attribute = row.attribute;
    location.index = static_cast<uint8_t>(element);
    location.component = static_cast<uint8_t>(component);
    return location;
  }
  return location;
}

PatchLocation patch_attribute_at(uint32_t address) {
  PatchLocation location;
  if ((address & 3) != 0 || address >= kPatchSpaceEnd) [[unlikely]] return location;
  if (address < 0x010) {
    location.attribute = PatchAttribute::TessLevelOuter;
    location.component = static_cast<uint8_t>(address / 4);
  } else if (address < 0x018) {
    location.attribute = PatchAttribute::TessLevelInner;
    location.component = static_cast<uint8_t>((address - 0x010) / 4);
  } else if (address >= 0x020) {
    location.attribute = PatchAttribute::Generic;
    location.index = static_cast<uint8_t>((address - 0x020) / 16);
    location.component = static_cast<uint8_t>(((address - 0x020) % 16) / 4);
  }
  return location;   // 0x018 and 0x01c: not used
}

bool pixel_output_layout(uint32_t target_mask, bool writes_sample_mask, bool writes_depth, PixelOutputLayout* out) {
  if ((target_mask >> kColorTargets) != 0) [[unlikely]] return false;
  PixelOutputLayout layout;
  uint32_t next = 0;
  for (uint32_t target = 0; target < kColorTargets; ++target) {
    if (((target_mask >> target) & 1) == 0) continue;
    layout.color[target] = static_cast<uint8_t>(next);
    next += 4;
  }
  // 11.3: the sample-mask register is reserved whenever depth is written, its value ignored if the mask is not.
  if (writes_sample_mask || writes_depth) {
    if (writes_sample_mask) layout.sample_mask = static_cast<uint8_t>(next);
    ++next;
  }
  if (writes_depth) layout.depth = static_cast<uint8_t>(next++);
  layout.registers = static_cast<uint8_t>(next);
  *out = layout;
  return true;
}

bool pixel_output_register(const PixelOutputLayout& layout, uint32_t address, uint8_t* out) {
  uint8_t reg = kNoOutputRegister;
  if (address == kPixelOutputSampleMask) {
    reg = layout.sample_mask;
  } else if (address == kPixelOutputDepth) {
    reg = layout.depth;
  } else if ((address & 3) == 0 && address < kColorTargets * 16) {
    const uint8_t first = layout.color[address / 16];
    if (first != kNoOutputRegister) reg = static_cast<uint8_t>(first + (address % 16) / 4);
  }
  if (reg == kNoOutputRegister) [[unlikely]] return false;
  *out = reg;
  return true;
}

bool interpolation_fields(const Generation& generation, InterpolationFields* out) {
  InterpolationFields fields;
  switch (generation.encoder) {
    case Encoder::Nv50:
      return false;
    case Encoder::Sm20:
      fields.combined = true;
      fields.mode_bit = 6;
      fields.mode_width = 4;
      fields.register_bit = 26;
      fields.register_width = 6;
      fields.no_register = 63;
      break;
    case Encoder::Sm32:
      fields.mode_bit = 53;
      fields.mode_width = 2;
      fields.sample_bit = 51;
      fields.sample_width = 2;
      fields.register_bit = 23;
      fields.register_width = 8;
      fields.no_register = 255;
      break;
    case Encoder::Sm50:
      fields.mode_bit = 54;
      fields.mode_width = 2;
      fields.sample_bit = 52;
      fields.sample_width = 2;
      fields.register_bit = 20;
      fields.register_width = 8;
      fields.no_register = 255;
      break;
    case Encoder::Sm70:
      fields.mode_bit = 78;
      fields.mode_width = 2;
      fields.sample_bit = 76;
      fields.sample_width = 2;
      break;
  }
  *out = fields;
  return true;
}

bool interpolation_values(const Generation& generation, InterpolationMode mode, SampleMode sample, uint32_t* mode_value,
                          uint32_t* sample_value) {
  const uint32_t m = static_cast<uint32_t>(mode), s = static_cast<uint32_t>(sample);
  if (m > 3 || s > 3) [[unlikely]] return false;
  if (generation.encoder == Encoder::Nv50) [[unlikely]] return false;
  if (generation.encoder == Encoder::Sm70) {
    if (sample == SampleMode::SampleId) [[unlikely]] return false;
    // 11.4: pass/perspective 0 (perspective comes from the SPH's input map), flat 1, screen colour 2.
    static constexpr uint8_t kVoltaMode[] = {0, 0, 1, 2};
    *mode_value = kVoltaMode[m];
    *sample_value = s;
    return true;
  }
  *mode_value = m;
  *sample_value = s;
  return true;
}

bool patch_interpolation(const Generation& generation, ArrayView<uint64_t> instruction, InterpolationMode mode, SampleMode sample) {
  InterpolationFields fields;
  uint32_t m = 0, s = 0;
  if (!interpolation_fields(generation, &fields) || !interpolation_values(generation, mode, sample, &m, &s)) [[unlikely]] return false;
  if (instruction.size() != instruction_words(generation)) [[unlikely]] return false;
  if (fields.combined) return replace_field(instruction, fields.mode_bit, fields.mode_width, m | (s << 2));
  // Both fields lie in the same word on every generation, so a failure of the second cannot leave the first written: check before writing.
  if (m >= (1u << fields.mode_width) || s >= (1u << fields.sample_width)) [[unlikely]] return false;
  return replace_field(instruction, fields.mode_bit, fields.mode_width, m) && replace_field(instruction, fields.sample_bit, fields.sample_width, s);
}

bool patch_interpolation_register(const Generation& generation, ArrayView<uint64_t> instruction, uint8_t reg) {
  InterpolationFields fields;
  if (!interpolation_fields(generation, &fields) || fields.register_width == 0) [[unlikely]] return false;
  if (instruction.size() != instruction_words(generation)) [[unlikely]] return false;
  const uint32_t value = reg == kNoRegister ? fields.no_register : reg;
  if (value > fields.no_register || (reg != kNoRegister && reg == fields.no_register)) [[unlikely]] return false;
  return replace_field(instruction, fields.register_bit, fields.register_width, value);
}

bool nv50_set_per_sample(uint64_t& instruction, bool long_form, bool per_sample) {
  const uint64_t mask = uint64_t{1} << (long_form ? 48 : 24);
  instruction = per_sample ? (instruction | mask) : (instruction & ~mask);
  return true;
}

bool selp_select_predicate_bit(const Generation& generation, uint32_t* bit) {
  static constexpr uint8_t kBits[] = {0, 52, 45, 42, 90};   // by Encoder: NV50 has none
  const uint32_t e = static_cast<uint32_t>(generation.encoder);
  if (e >= sizeof(kBits) || kBits[e] == 0) [[unlikely]] return false;
  *bit = kBits[e];
  return true;
}

bool flip_selp_select_predicate(const Generation& generation, ArrayView<uint64_t> instruction) {
  uint32_t bit = 0;
  if (!selp_select_predicate_bit(generation, &bit) || instruction.size() != instruction_words(generation)) [[unlikely]] return false;
  instruction[bit / 64] ^= uint64_t{1} << (bit % 64);
  return true;
}

bool nv50_set_alpha_condition(uint64_t& instruction, Nv50Condition condition) {
  const uint64_t value = static_cast<uint64_t>(condition);
  if (value > 0x1f) [[unlikely]] return false;
  const uint64_t mask = uint64_t{0x1f} << kNv50AlphaConditionBit;
  instruction = (instruction & ~mask) | (value << kNv50AlphaConditionBit);
  return true;
}

}  // namespace hardware::nv_isa
