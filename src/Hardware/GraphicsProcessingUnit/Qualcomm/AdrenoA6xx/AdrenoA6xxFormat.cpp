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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"

namespace hardware::adreno_a6xx {

namespace {

using namespace formats;

ArrayView<const FormatRow> rows() { return ArrayView<const FormatRow>(kFormatRows); }

bool is_d24s8(ApiFormat format) { return format == ApiFormat::Z24_UNORM_S8_UINT || format == ApiFormat::Z24X8_UNORM; }

}  // namespace

const FormatRow& format_row(ApiFormat format) { return rows()[static_cast<uint64_t>(format)]; }

Optional<ApiFormat> find_format(StringView name) {
  uint16_t index = 0;
  for (const FormatRow& row : rows()) {
    if (name.equals(row.name)) return static_cast<ApiFormat>(index);
    ++index;
  }
  return {};
}

bool format_available(const tables::DeviceProperties& device, ApiFormat format) {
  const FormatRow& row = format_row(format);
  if ((row.flags & kFlagBptc) != 0 && device.is_a702) return false;
  if ((row.flags & kFlagAstcFloat) != 0 && !device.has_astc_hdr) return false;
  return true;
}

Optional<FormatChoice> choose_format(const tables::DeviceProperties& device, ApiFormat format, FormatUse use, const FormatContext& context) {
  if (static_cast<uint16_t>(format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return {};
  if (!format_available(device, format)) return {};
  const FormatRow& row = format_row(format);
  const bool linear = context.tile_mode == kTile6Linear && !context.ubwc;
  FormatChoice choice;
  choice.swap = row.swap;
  switch (use) {
    case FormatUse::Vertex:
      if (!linear) return {};
      choice.format = row.vertex;
      break;
    case FormatUse::Texture:
      choice.format = row.texture;
      if (linear && (format == ApiFormat::A1R5G5B5_UNORM || format == ApiFormat::A1B5G5R5_UNORM)) choice.format = fmt6::k1_5_5_5_UNORM;
      if (linear && format == ApiFormat::Y8_UNORM) choice.format = fmt6::k8_UNORM;
      break;
    case FormatUse::Color:
      if (format == ApiFormat::R9G9B9E5_FLOAT) return {};
      choice.format = row.color;
      break;
    case FormatUse::TwoD:
      if (format == ApiFormat::R9G9B9E5_FLOAT) return {};
      choice.format = is_d24s8(format) ? fmt6::kZ24_UNORM_S8_UINT : row.color;
      break;
  }
  if (choice.format == kNoFormat) return {};
  if (context.depth_as_color && is_d24s8(format) && (use == FormatUse::Texture || use == FormatUse::Color)) {
    choice.format = context.ubwc ? fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8 : fmt6::k8_8_8_8_UNORM;
  }
  if (!linear && !context.mutable_format) choice.swap = swap::kWZYX;
  return choice;
}

Optional<FormatChoice> gmem_format(const tables::DeviceProperties& device, ApiFormat format) {
  FormatContext context;
  context.tile_mode = kGmemTileMode;
  Optional<FormatChoice> choice = choose_format(device, format, FormatUse::Color, context);
  if (choice) choice->swap = swap::kWZYX;
  return choice;
}

uint8_t depth_format(ApiFormat format) {
  if (static_cast<uint16_t>(format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return depth::kDEPTH6_NONE;
  return format_row(format).depth;
}

bool is_depth_or_stencil(ApiFormat format) {
  if (static_cast<uint16_t>(format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return false;
  return (format_row(format).flags & (kFlagDepth | kFlagStencil)) != 0;
}

bool has_separate_stencil(ApiFormat format) {
  if (static_cast<uint16_t>(format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return false;
  return (format_row(format).flags & kFlagSeparateStencil) != 0;
}

}  // namespace hardware::adreno_a6xx
