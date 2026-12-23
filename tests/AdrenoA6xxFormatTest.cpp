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

// The Adreno A6xx format table and device properties (AdrenoA6xxFormat, AdrenoA6xxCatalog's user_device; docs/Hardware/Qualcomm/
// AdrenoA6xx.Formats.md and AdrenoA6xx.Tables.md section 3): the generated rows checked against values read off the document by hand, the
// name lookup, every override rule of Formats.md section 2, the per-part limits, GMEM storage, the depth formats, and the property templates
// resolved in order for each device-table row (template order, override(), sizes, fractions, decimals).
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::formats;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const tables::DeviceProperties& props(uint16_t revn, uint64_t chip_id = 0) {
  const Optional<UserDevice> device = user_device(revn, chip_id);
  if (!device || device->properties == nullptr) {
    printf("no device row for %u %llx\n", revn, static_cast<unsigned long long>(chip_id));
    static const tables::DeviceProperties kEmpty{};
    return kEmpty;
  }
  return *device->properties;
}

bool choice_is(const Optional<FormatChoice>& c, uint8_t format, uint8_t swap) { return c && c->format == format && c->swap == swap; }

FormatContext tiled(bool ubwc = false, bool mutable_format = false) {
  FormatContext c;
  c.tile_mode = kTile6_3;
  c.ubwc = ubwc;
  c.mutable_format = mutable_format;
  return c;
}

void test_table() {
  CHECK(sizeof(kFormatRows) / sizeof(kFormatRows[0]) == 292);
  // Rows read off Formats.md section 2.
  const FormatRow& rgba8 = format_row(ApiFormat::R8G8B8A8_UNORM);
  CHECK(rgba8.vertex == 0x30 && rgba8.texture == 0x30 && rgba8.color == 0x30 && rgba8.swap == swap::kWZYX && rgba8.block_bytes == 4);
  const FormatRow& bgr565 = format_row(ApiFormat::B5G6R5_UNORM);
  CHECK(bgr565.vertex == kNoFormat && bgr565.texture == 0x0e && bgr565.color == 0x0e && bgr565.swap == swap::kWXYZ && bgr565.block_bytes == 2);
  const FormatRow& rgb8 = format_row(ApiFormat::R8G8B8_UNORM);
  CHECK(rgb8.vertex == 0x21 && rgb8.texture == 0x21 && rgb8.color == kNoFormat && rgb8.block_bytes == 3);
  const FormatRow& r32unorm = format_row(ApiFormat::R32_UNORM);
  CHECK(r32unorm.vertex == 0x48 && r32unorm.texture == kNoFormat && r32unorm.color == kNoFormat);
  const FormatRow& a1r5 = format_row(ApiFormat::A1R5G5B5_UNORM);
  CHECK(a1r5.texture == 0x0a && a1r5.swap == swap::kZYXW);
  const FormatRow& nv12 = format_row(ApiFormat::NV12);
  CHECK(nv12.texture == 0x97 && nv12.planes == 2 && nv12.plane_bytes[0] == 1 && nv12.plane_bytes[1] == 2 && (nv12.flags & kFlagYuv));
  const FormatRow& p010 = format_row(ApiFormat::X6R10_X6G10X6B10_420_UNORM);
  CHECK(p010.texture == 0x9a && p010.planes == 2 && p010.plane_bytes[0] == 2 && p010.plane_bytes[1] == 4);
  const FormatRow& yuv3 = format_row(ApiFormat::G8_B8_R8_420_UNORM);
  CHECK(yuv3.texture == 0x90 && yuv3.planes == 3);
  const FormatRow& astc = format_row(ApiFormat::ASTC_10x8_SRGB);
  CHECK(astc.texture == 0xcb && astc.block_w == 10 && astc.block_h == 8 && astc.block_bytes == 16 && (astc.flags & kFlagSrgb) &&
        (astc.flags & kFlagCompressed) && !(astc.flags & kFlagAstcFloat));
  const FormatRow& dxt1 = format_row(ApiFormat::DXT1_RGB);
  CHECK(dxt1.texture == 0xb3 && dxt1.block_bytes == 8 && dxt1.block_w == 4 && dxt1.block_h == 4);
  CHECK(format_row(ApiFormat::DXT5_SRGBA).block_bytes == 16 && format_row(ApiFormat::ETC2_RG11_UNORM).block_bytes == 16);
  const FormatRow& d24 = format_row(ApiFormat::Z24_UNORM_S8_UINT);
  CHECK(d24.texture == 0xa0 && d24.depth == depth::kDEPTH6_24_8 && (d24.flags & kFlagDepth) && (d24.flags & kFlagStencil));
  const FormatRow& yuyv = format_row(ApiFormat::YUYV);
  CHECK(yuyv.block_w == 2 && yuyv.block_h == 1 && yuyv.block_bytes == 4);
  CHECK((format_row(ApiFormat::R8G8_UNORM).flags & kFlagTwoChannel8) && (format_row(ApiFormat::L8A8_UNORM).flags & kFlagTwoChannel8));
  CHECK(!(format_row(ApiFormat::R16_UNORM).flags & kFlagTwoChannel8) && !(format_row(ApiFormat::R5G6B5_UNORM).flags & kFlagTwoChannel8));
  CHECK(format_row(ApiFormat::R32G32B32A32_FLOAT).block_bytes == 16 && format_row(ApiFormat::R16G16B16_FLOAT).block_bytes == 6);
  CHECK(format_row(ApiFormat::R10G10B10A2_UNORM).block_bytes == 4 && format_row(ApiFormat::R9G9B9E5_FLOAT).block_bytes == 4);
  CHECK(fmt6::kNONE == 0xff && fmt6::kZ24_UINT_S8_UINT == 0xea && fmt6::kASTC_12x12 == 0xce);
  // Every hardware code used in a row is a real code (not 0) and every name resolves to its own row.
  uint16_t index = 0;
  for (const FormatRow& row : kFormatRows) {
    const Optional<ApiFormat> found = find_format(StringView(row.name));
    CHECK(found && static_cast<uint16_t>(*found) == index);
    CHECK(row.vertex != 0 && row.texture != 0 && row.color != 0);
    CHECK(row.block_bytes != 0 && row.block_w != 0 && row.block_h != 0 && row.planes >= 1 && row.planes <= 3);
    ++index;
  }
  CHECK(!find_format(StringView("R8G8B8A8_UNORMX")) && !find_format(StringView("")));
}

void test_rules() {
  const tables::DeviceProperties& a630 = props(630);
  // Linear keeps the table's swap; tiled and UBWC use WZYX unless mutable.
  CHECK(choice_is(choose_format(a630, ApiFormat::B8G8R8A8_UNORM, FormatUse::Color, {}), 0x30, swap::kWXYZ));
  CHECK(choice_is(choose_format(a630, ApiFormat::B8G8R8A8_UNORM, FormatUse::Color, tiled()), 0x30, swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::B8G8R8A8_UNORM, FormatUse::Texture, tiled(false, true)), 0x30, swap::kWXYZ));
  FormatContext ubwc_linear;
  ubwc_linear.ubwc = true;
  CHECK(choice_is(choose_format(a630, ApiFormat::B8G8R8A8_UNORM, FormatUse::Texture, ubwc_linear), 0x30, swap::kWZYX));
  // Linear A1R5G5B5 / A1B5G5R5 sample as 1_5_5_5_UNORM; tiled ones and rendering keep 5_5_5_1.
  CHECK(choice_is(choose_format(a630, ApiFormat::A1R5G5B5_UNORM, FormatUse::Texture, {}), fmt6::k1_5_5_5_UNORM, swap::kZYXW));
  CHECK(choice_is(choose_format(a630, ApiFormat::A1B5G5R5_UNORM, FormatUse::Texture, {}), fmt6::k1_5_5_5_UNORM, swap::kXYZW));
  CHECK(choice_is(choose_format(a630, ApiFormat::A1R5G5B5_UNORM, FormatUse::Texture, tiled()), fmt6::k5_5_5_1_UNORM, swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::A1R5G5B5_UNORM, FormatUse::Color, {}), fmt6::k5_5_5_1_UNORM, swap::kZYXW));
  // Linear Y8 samples as 8_UNORM.
  CHECK(choice_is(choose_format(a630, ApiFormat::Y8_UNORM, FormatUse::Texture, {}), fmt6::k8_UNORM, swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::Y8_UNORM, FormatUse::Texture, tiled()), fmt6::kNV12_Y, swap::kWZYX));
  // D24S8 as colour, and on the 2D engine.
  FormatContext as_color;
  as_color.depth_as_color = true;
  CHECK(choice_is(choose_format(a630, ApiFormat::Z24_UNORM_S8_UINT, FormatUse::Texture, as_color), fmt6::k8_8_8_8_UNORM, swap::kWZYX));
  as_color.tile_mode = kTile6_3;
  as_color.ubwc = true;
  CHECK(choice_is(choose_format(a630, ApiFormat::Z24_UNORM_S8_UINT, FormatUse::Color, as_color), fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8,
                  swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::Z24X8_UNORM, FormatUse::Color, as_color), fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::Z24_UNORM_S8_UINT, FormatUse::Texture, tiled()), fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::Z24_UNORM_S8_UINT, FormatUse::TwoD, tiled()), fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX));
  CHECK(choice_is(choose_format(a630, ApiFormat::B8G8R8A8_UNORM, FormatUse::TwoD, {}), 0x30, swap::kWXYZ));
  // R9G9B9E5 samples but does not render.
  CHECK(choice_is(choose_format(a630, ApiFormat::R9G9B9E5_FLOAT, FormatUse::Texture, {}), fmt6::k9_9_9_E5_FLOAT, swap::kWZYX));
  CHECK(!choose_format(a630, ApiFormat::R9G9B9E5_FLOAT, FormatUse::Color, {}) && !choose_format(a630, ApiFormat::R9G9B9E5_FLOAT, FormatUse::TwoD, {}));
  // "-" cells, and vertex fetch only from linear memory.
  CHECK(!choose_format(a630, ApiFormat::R8_SRGB, FormatUse::Vertex, {}) && !choose_format(a630, ApiFormat::R8G8B8_UNORM, FormatUse::Color, {}));
  CHECK(choice_is(choose_format(a630, ApiFormat::R16G16_FLOAT, FormatUse::Vertex, {}), fmt6::k16_16_FLOAT, swap::kWZYX));
  CHECK(!choose_format(a630, ApiFormat::R16G16_FLOAT, FormatUse::Vertex, tiled()));
  CHECK(!choose_format(a630, static_cast<ApiFormat>(static_cast<uint16_t>(ApiFormat::Count)), FormatUse::Texture, {}));
  // GMEM: colour format, WZYX, TILE6_2.
  CHECK(choice_is(gmem_format(a630, ApiFormat::B8G8R8A8_UNORM), 0x30, swap::kWZYX) && kGmemTileMode == kTile6_2);
  CHECK(!gmem_format(a630, ApiFormat::R8G8B8_UNORM));
}

void test_part_limits() {
  const tables::DeviceProperties& a702 = props(702);
  const tables::DeviceProperties& a610 = props(610);
  const tables::DeviceProperties& a650 = props(650);
  // A702 / A704: no BPTC.
  CHECK(!format_available(a702, ApiFormat::BPTC_RGBA_UNORM) && !choose_format(a702, ApiFormat::BPTC_SRGBA, FormatUse::Texture, {}));
  CHECK(!format_available(props(0, 0xffff07000400ull), ApiFormat::BPTC_RGB_FLOAT));
  CHECK(choose_format(a650, ApiFormat::BPTC_RGBA_UNORM, FormatUse::Texture, {}) && choose_format(a610, ApiFormat::BPTC_RGBA_UNORM, FormatUse::Texture, {}));
  // No ASTC HDR on gen1_low (A610, A702): the *_FLOAT ASTC formats go, the UNORM / SRGB ones stay.
  CHECK(!choose_format(a610, ApiFormat::ASTC_4x4_FLOAT, FormatUse::Texture, {}) && !format_available(a702, ApiFormat::ASTC_12x12_FLOAT));
  CHECK(choose_format(a610, ApiFormat::ASTC_4x4_SRGB, FormatUse::Texture, {}) && choose_format(a610, ApiFormat::ASTC_4x4, FormatUse::Texture, {}));
  CHECK(choice_is(choose_format(a650, ApiFormat::ASTC_4x4_FLOAT, FormatUse::Texture, {}), fmt6::kASTC_4x4, swap::kWZYX));
}

void test_depth() {
  CHECK(depth_format(ApiFormat::Z16_UNORM) == depth::kDEPTH6_16 && depth_format(ApiFormat::Z24X8_UNORM) == depth::kDEPTH6_24_8);
  CHECK(depth_format(ApiFormat::Z24_UNORM_S8_UINT) == depth::kDEPTH6_24_8 && depth_format(ApiFormat::Z32_FLOAT) == depth::kDEPTH6_32);
  CHECK(depth_format(ApiFormat::Z32_FLOAT_S8X24_UINT) == depth::kDEPTH6_32 && has_separate_stencil(ApiFormat::Z32_FLOAT_S8X24_UINT));
  CHECK(depth_format(ApiFormat::R8G8B8A8_UNORM) == depth::kDEPTH6_NONE && !has_separate_stencil(ApiFormat::Z24_UNORM_S8_UINT));
  CHECK(is_depth_or_stencil(ApiFormat::S8_UINT) && is_depth_or_stencil(ApiFormat::X32_S8X24_UINT) && !is_depth_or_stencil(ApiFormat::R32_FLOAT));
  CHECK(depth::kDEPTH6_NONE == 0 && depth::kDEPTH6_16 == 1 && depth::kDEPTH6_24_8 == 2 && depth::kDEPTH6_32 == 4);
}

void test_properties() {
  // a6xx_base alone, then gen1_low overriding it.
  const tables::DeviceProperties& a610 = props(610);
  CHECK(a610.has_8bpp_ubwc && !a610.has_gmem_fast_clear && !a610.has_astc_hdr && a610.reg_size_vec4 == 48 && a610.num_xfb_streams == 1);
  CHECK(a610.sysmem_per_ccu_color_cache_size == 8192 && a610.sysmem_per_ccu_depth_cache_size == 8192);
  CHECK(a610.gmem_ccu_color_cache_fraction == tables::kCcuFractionHalf && a610.gmem_ccu_depth_cache_fraction == tables::kCcuFractionQuarter);
  CHECK(a610.line_width_min == 1000 && a610.line_width_max == 1000 && a610.max_texel_buffer_range_elements == 134217728);
  CHECK(!a610.supports_double_threadsize && a610.QCTDD06363318 && a610.QCTDD05884411 && !a610.is_a702);
  // override() after the templates: A612 row reg_size_vec4 = 32.
  CHECK(props(612).reg_size_vec4 == 32 && props(613).reg_size_vec4 == 32);
  // gen1 keeps the base's 64 KiB caches and fast clear; the A615 row adds blit_wfi_quirk.
  const tables::DeviceProperties& a618 = props(618);
  CHECK(a618.reg_size_vec4 == 96 && a618.has_gmem_fast_clear && a618.blit_wfi_quirk && a618.sysmem_per_ccu_color_cache_size == 65536);
  CHECK(!props(630).blit_wfi_quirk && props(630).QCTDD04536579);
  // gen3 clears has_8bpp_ubwc; gen4 adds the linear-mipmap fallback.
  const tables::DeviceProperties& a650 = props(650);
  CHECK(!a650.has_8bpp_ubwc && !a650.has_ubwc_linear_mipmap_fallback && a650.lrz_track_quirk && a650.instr_cache_size == 127);
  const tables::DeviceProperties& a660 = props(660);
  CHECK(a660.has_ubwc_linear_mipmap_fallback && a660.has_lpac && !a660.has_cp_reg_write && !a660.has_8bpp_ubwc);
  CHECK(props(0, 0xffff06020100ull).lrz_track_quirk == false);    // FD621: override(lrz_track_quirk=false) after gen3's true
  CHECK(props(690).broken_ds_ubwc_quirk && !a660.broken_ds_ubwc_quirk);
  CHECK(props(640).broken_msaa_z24s8_ubwc_quirk && !props(640).has_dp2acc);
  // A702: the long override list wins over gen1_low.
  const tables::DeviceProperties& a702 = props(702);
  CHECK(a702.is_a702 && a702.reg_size_vec4 == 64 && !a702.has_cp_reg_write && a702.has_gmem_fast_clear && a702.supports_double_threadsize);
  CHECK(a702.prim_alloc_threshold == 1 && a702.storage_16bit && !a702.draw_auto_stale_stride_quirk && a702.vs_max_inputs_count == 16);
  // The lookup.
  const Optional<UserDevice> a704 = user_device(0, 0x00ab07000400ull);
  CHECK(a704 && a704->params == &tables::kDeviceTable[13] && a704->properties == &tables::kDeviceProperties[13]);
  CHECK(!user_device(0, 0x06070000) && device_properties(nullptr) == nullptr);
  const tables::DeviceParams stray = tables::kDeviceTable[0];
  CHECK(device_properties(&stray) == nullptr);
}

}  // namespace

int main() {
  test_table();
  test_rules();
  test_part_limits();
  test_depth();
  test_properties();
  if (g_failed) {
    printf("AdrenoA6xxFormatTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxFormatTest: all passed\n");
  return 0;
}
