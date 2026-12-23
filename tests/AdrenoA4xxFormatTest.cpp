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

// Host test of the A4xx format table (AdrenoA4xxFormat, generated from docs/Hardware/Qualcomm/AdrenoA4xx.Formats.md): the counts, entries checked by
// hand against the document, the rules of its preamble (sRGB uses the UNORM code, the swap codes, INT only for pure integer formats, the depth formats),
// and name lookup with every name, truncated names and every single-character change.
#include <stdio.h>
#include <string>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"

using namespace hardware::adreno_a4xx;
using formats::ApiFormat;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_counts() {
  uint32_t vertex = 0, texture = 0, color = 0, compressed = 0;
  for (uint32_t i = 0; i < formats::kFormatCount; ++i) {
    const formats::FormatEntry& e = format_entry(static_cast<ApiFormat>(i));
    vertex += e.vertex != formats::kNone;
    texture += e.texture != formats::kNone;
    color += e.color != formats::kNone;
    compressed += e.group == formats::FormatGroup::Compressed;
  }
  CHECK(formats::kFormatCount == 232 && vertex == 93 && texture == 189 && color == 90 && compressed == 59);
  // Out of range: the first entry, never past the end.
  CHECK(&format_entry(static_cast<ApiFormat>(9999)) == &formats::kFormatTable[0]);
}

void test_entries() {
  // (Formats.md rows)
  const Optional<VertexFetch> r8 = vertex_format(ApiFormat::R8_UNORM);
  CHECK(r8 && r8->format == 44 && !r8->integer && r8->swap == 0);
  const Optional<VertexFetch> r8u = vertex_format(ApiFormat::R8_UINT);
  CHECK(r8u && r8u->format == 40 && r8u->integer);
  const Optional<VertexFetch> r8us = vertex_format(ApiFormat::R8_USCALED);
  CHECK(r8us && r8us->format == 40 && !r8us->integer);   // the integer code without INT
  CHECK(!vertex_format(ApiFormat::R8_SRGB) && !texture_format(ApiFormat::R8_USCALED) && !color_format(ApiFormat::R8_SSCALED));
  const Optional<TextureFormat> srgb = texture_format(ApiFormat::R8G8B8A8_SRGB);
  const Optional<TextureFormat> unorm = texture_format(ApiFormat::R8G8B8A8_UNORM);
  CHECK(srgb && unorm && srgb->format == 28 && srgb->srgb && unorm->format == 28 && !unorm->srgb);
  const Optional<ColorFormat> bgra = color_format(ApiFormat::B8G8R8A8_SRGB);
  CHECK(bgra && bgra->format == 26 && bgra->srgb && bgra->swap == 1);
  CHECK(color_format(ApiFormat::A8R8G8B8_UNORM)->swap == 2 && color_format(ApiFormat::A8B8G8R8_UNORM)->swap == 3);
  CHECK(color_format(ApiFormat::B5G6R5_UNORM)->swap == 1 && color_format(ApiFormat::B5G6R5_UNORM)->format == 14);
  CHECK(vertex_format(ApiFormat::R32G32B32A32_UINT)->format == 35 && texture_format(ApiFormat::R32G32B32A32_UINT)->format == 64 &&
        color_format(ApiFormat::R32G32B32A32_UINT)->format == 61);
  CHECK(texture_format(ApiFormat::ETC2_RGB8)->format == 108 && !color_format(ApiFormat::ETC2_RGB8));
  CHECK(texture_format(ApiFormat::ASTC_12x12_SRGB)->format == 124 && texture_format(ApiFormat::ASTC_12x12_SRGB)->srgb);
  CHECK(texture_format(ApiFormat::ETC2_SRGB8)->srgb && texture_format(ApiFormat::ETC2_SRGB8)->format == 108 && !texture_format(ApiFormat::ETC2_RGB8)->srgb);
  uint32_t srgb_count = 0;
  for (const formats::FormatEntry& e : formats::kFormatTable) srgb_count += e.srgb;
  CHECK(srgb_count == 32);
  // Depth/stencil API formats are not pure integer, their stencil views are.
  CHECK(!format_entry(ApiFormat::Z24_UNORM_S8_UINT).pure_integer && !format_entry(ApiFormat::Z32_FLOAT_S8X24_UINT).pure_integer);
  CHECK(format_entry(ApiFormat::X24S8_UINT).pure_integer && format_entry(ApiFormat::X32_S8X24_UINT).pure_integer);
}

void test_rules() {
  for (uint32_t i = 0; i < formats::kFormatCount; ++i) {
    const formats::FormatEntry& e = format_entry(static_cast<ApiFormat>(i));
    const std::string name = e.name;
    // sRGB: the code of the UNORM format of the same name, with the bit.
    if (e.srgb) {
      // (R8G8B8A8_SRGB -> R8G8B8A8_UNORM, ASTC_4x4_SRGB -> ASTC_4x4, ETC2_SRGB8 -> ETC2_RGB8, DXT1_SRGBA -> DXT1_RGBA, BPTC_SRGBA -> BPTC_RGBA_UNORM)
      std::string base;
      if (e.group != formats::FormatGroup::Compressed) base = name.substr(0, name.size() - 5) + "_UNORM";
      else if (name.rfind("ASTC_", 0) == 0) base = name.substr(0, name.size() - 5);
      else base = name.substr(0, name.find("SRGB")) + name.substr(name.find("SRGB") + 1);
      Optional<ApiFormat> other = find_format(StringView(base.c_str()));
      if (!other) other = find_format(StringView((base + "_UNORM").c_str()));
      CHECK(other);
      if (other) {
        CHECK(format_entry(*other).texture == e.texture);
        CHECK(e.color == formats::kNone || format_entry(*other).color == e.color);
      }
    }
    // Only _UINT/_SINT formats are pure integer, only _USCALED/_SSCALED scaled.
    const bool ends_int = name.size() > 5 && (name.compare(name.size() - 5, 5, "_UINT") == 0 || name.compare(name.size() - 5, 5, "_SINT") == 0);
    CHECK(!e.pure_integer || ends_int);
    CHECK(e.scaled == (name.find("SCALED") != std::string::npos));
    // Swap codes are 0..3; the 4-component 8-bit codes carry the order in the swap only.
    CHECK(e.swap <= 3);
    // A scaled format has no texture or render-target code.
    if (e.scaled) CHECK(e.texture == formats::kNone && e.color == formats::kNone && e.vertex != formats::kNone);
  }
  // Depth.
  const Optional<DepthFormat> z16 = depth_format("Z16_UNORM");
  CHECK(z16 && z16->depth == 1 && !z16->stencil && z16->sampled == 18);
  for (const char* z24 : {"Z24X8_UNORM", "X8Z24_UNORM", "Z24_UNORM_S8_UINT", "S8_UINT_Z24_UNORM"}) {
    const Optional<DepthFormat> d = depth_format(z24);
    CHECK(d && d->depth == 2 && !d->separate_stencil && d->sampled == 71);
  }
  const Optional<DepthFormat> z32s8 = depth_format("Z32_FLOAT_S8X24_UINT");
  CHECK(z32s8 && z32s8->depth == 3 && z32s8->stencil && z32s8->separate_stencil && z32s8->sampled == 43);
  CHECK(depth_format("Z32_FLOAT")->depth == 3 && !depth_format("Z32_FLOAT")->separate_stencil);
  CHECK(!depth_format("R8_UNORM") && !depth_format("") && !depth_format("Z16"));
  // The sampled codes agree with the table's texture codes.
  CHECK(format_entry(ApiFormat::Z24X8_UNORM).texture == 71 && format_entry(ApiFormat::Z32_FLOAT).texture == 43 && format_entry(ApiFormat::Z16_UNORM).texture == 18);
}

void test_lookup() {
  for (uint32_t i = 0; i < formats::kFormatCount; ++i) {
    const std::string name = formats::kFormatTable[i].name;
    const Optional<ApiFormat> found = find_format(StringView(name.c_str()));
    CHECK(found && static_cast<uint32_t>(*found) == i);
    // Truncated: never this format (a prefix may be another format's whole name, such as R8 of R8G8).
    for (uint64_t cut = 0; cut < name.size(); ++cut) {
      const Optional<ApiFormat> t = find_format(StringView(name.c_str(), cut));
      CHECK(!t || static_cast<uint32_t>(*t) != i);
    }
    // Every single-character change: never this format.
    for (uint64_t at = 0; at < name.size(); ++at) {
      std::string changed = name;
      changed[at] = static_cast<char>(changed[at] ^ 0x01);
      const Optional<ApiFormat> c = find_format(StringView(changed.c_str()));
      CHECK(!c || static_cast<uint32_t>(*c) != i);
    }
  }
  CHECK(!find_format("") && !find_format("NOT_A_FORMAT") && !find_format("r8_unorm"));
}

}  // namespace

int main() {
  test_counts();
  test_entries();
  test_rules();
  test_lookup();
  if (g_failed) {
    printf("AdrenoA4xxFormatTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxFormatTest: all passed\n");
  return 0;
}
