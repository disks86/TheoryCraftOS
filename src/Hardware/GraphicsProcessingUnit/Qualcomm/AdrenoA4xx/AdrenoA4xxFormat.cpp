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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"

namespace hardware::adreno_a4xx {

namespace {

struct DepthName {
  StringView name;
  DepthFormat format;
};

constexpr DepthName kDepthNames[] = {
    {"Z16_UNORM", {enums::a4xx_depth_format::kDepth416, false, false, enums::a4xx_tex_fmt::kTfmt416Unorm}},
    {"Z24X8_UNORM", {enums::a4xx_depth_format::kDepth4248, false, false, enums::a4xx_tex_fmt::kTfmt4X8z24Unorm}},
    {"X8Z24_UNORM", {enums::a4xx_depth_format::kDepth4248, false, false, enums::a4xx_tex_fmt::kTfmt4X8z24Unorm}},
    {"Z24_UNORM_S8_UINT", {enums::a4xx_depth_format::kDepth4248, true, false, enums::a4xx_tex_fmt::kTfmt4X8z24Unorm}},
    {"S8_UINT_Z24_UNORM", {enums::a4xx_depth_format::kDepth4248, true, false, enums::a4xx_tex_fmt::kTfmt4X8z24Unorm}},
    {"Z32_FLOAT", {enums::a4xx_depth_format::kDepth432, false, false, enums::a4xx_tex_fmt::kTfmt432Float}},
    {"Z32_FLOAT_S8X24_UINT", {enums::a4xx_depth_format::kDepth432, true, true, enums::a4xx_tex_fmt::kTfmt432Float}},
};

}  // namespace

const formats::FormatEntry& format_entry(formats::ApiFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  // (the enumeration and the table are generated together; an out-of-range value maps to the first entry rather than past the end)
  return formats::kFormatTable[index < formats::kFormatCount ? index : 0];
}

Optional<formats::ApiFormat> find_format(StringView name) {
  for (uint32_t i = 0; i < formats::kFormatCount; ++i)
    if (StringView(formats::kFormatTable[i].name) == name) return static_cast<formats::ApiFormat>(i);
  return Optional<formats::ApiFormat>();
}

Optional<VertexFetch> vertex_format(formats::ApiFormat format) {
  const formats::FormatEntry& e = format_entry(format);
  if (e.vertex == formats::kNone) return Optional<VertexFetch>();
  VertexFetch out;
  out.format = e.vertex;
  out.integer = e.pure_integer;
  out.swap = e.swap;
  return out;
}

Optional<TextureFormat> texture_format(formats::ApiFormat format) {
  const formats::FormatEntry& e = format_entry(format);
  if (e.texture == formats::kNone) return Optional<TextureFormat>();
  TextureFormat out;
  out.format = e.texture;
  out.srgb = e.srgb;
  out.swap = e.swap;
  return out;
}

Optional<ColorFormat> color_format(formats::ApiFormat format) {
  const formats::FormatEntry& e = format_entry(format);
  if (e.color == formats::kNone) return Optional<ColorFormat>();
  ColorFormat out;
  out.format = e.color;
  out.srgb = e.srgb;
  out.swap = e.swap;
  return out;
}

Optional<DepthFormat> depth_format(StringView name) {
  for (const DepthName& entry : kDepthNames)
    if (entry.name == name) return entry.format;
  return Optional<DepthFormat>();
}

}  // namespace hardware::adreno_a4xx
