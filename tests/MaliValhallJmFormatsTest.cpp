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

// The format and counter tables of the Mali Valhall JM unit against MaliValhallJm.Formats.md and MaliValhallJm.Counters.md: every generated entry
// re-checked from its parts, the render-target rule (blendable or RAW), compressed-format feature bits, YUV siting, and reading a counter sample.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"

using namespace hardware::mali_valhall_jm;
using formats::PixelFormat;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

const uint32_t kNoFeatures[4] = {};

void test_every_format() {
  uint32_t plain = 0, yuv = 0, compressed = 0, render_only = 0;
  for (uint32_t i = 0; i < formats::kPixelFormatCount; ++i) {
    const PixelFormat format = static_cast<PixelFormat>(i);
    const formats::FormatInfo& entry = formats::info(format);
    const Optional<PixelFormat> found = formats::find(entry.name);
    CHECK(found.has_value() && *found == format);
    CHECK(entry.word < (1u << 22));
    switch (entry.kind) {
      case formats::Kind::Plain:
        ++plain;
        CHECK(entry.word == ((uint32_t{entry.mali_format} << 12) | entry.order | (uint32_t{entry.srgb} << 20)));
        CHECK(entry.block_width == 1 && entry.block_height == 1 && entry.block_depth == 1);
        CHECK(i == 0 || entry.bits % 8 == 0);
        CHECK(entry.block_bytes * 8 == entry.bits);
        break;
      case formats::Kind::Yuv:
        ++yuv;
        CHECK(entry.word == ((uint32_t{entry.mali_format} << 12) | (uint32_t{entry.cr_siting} << 9) | (uint32_t{entry.swap} << 3) | entry.order));
        break;
      case formats::Kind::Compressed:
        ++compressed;
        CHECK(entry.family < 32);
        CHECK(entry.bindings == formats::kTexture);
        CHECK(entry.block_bytes == 8 || entry.block_bytes == 16);
        break;
      case formats::Kind::RenderOnly:
        ++render_only;
        CHECK(!formats::pixel_format_word(format).has_value());
        CHECK(entry.bindings == formats::kRender);
        break;
    }
  }
  // Rows of the companion: 193 uncompressed, 22 YUV, 89 compressed, and the two L8A8 render targets that have no sampled row.
  CHECK(plain == 193);
  CHECK(yuv == 22);
  CHECK(compressed == 89);
  CHECK(render_only == 2);
  CHECK(!formats::find("R8G8B8A8_UNORM_X").has_value());
  CHECK(!formats::find("").has_value());
  CHECK(!formats::find("r8g8b8a8_unorm").has_value());
  // An out-of-range value reads as entry 0 rather than past the table.
  CHECK(formats::info(static_cast<PixelFormat>(0xFFFF)).name == formats::info(PixelFormat::kNONE).name);
}

void test_words() {
  CHECK(*formats::pixel_format_word(PixelFormat::kR8G8B8A8_UNORM) == 0x0BB000u);
  CHECK(*formats::pixel_format_word(PixelFormat::kB8G8R8A8_SRGB) == 0x1BB004u);
  CHECK(*formats::pixel_format_word(PixelFormat::kZ32_FLOAT_S8X24_UINT) == 0x0A7002u);
  CHECK(*formats::pixel_format_word(PixelFormat::kASTC_4x4_SRGB) == 0x1BB000u);
  // Fixed-function blending is told RGBA for RGB1; other orders stay.
  CHECK(*formats::blend_conversion_word(PixelFormat::kR8G8B8X8_UNORM) == 0x0BB000u);
  CHECK(*formats::blend_conversion_word(PixelFormat::kR8G8B8X8_SRGB) == 0x1BB000u);
  CHECK(*formats::blend_conversion_word(PixelFormat::kB5G6R5_UNORM) == 0x040014u);
  CHECK(*formats::blend_conversion_word(PixelFormat::kR8G8B8A8_UNORM) == 0x0BB000u);
  CHECK(!formats::blend_conversion_word(PixelFormat::kL8A8_UNORM).has_value());
  // YUV: the siting of a view replaces bits 11:9 only.
  CHECK(*formats::yuv_word_with_siting(PixelFormat::kR8_G8B8_420_UNORM, desc::YuvCrSiting::kCoSited) == 0x026000u);
  CHECK(*formats::yuv_word_with_siting(PixelFormat::kG8R8_B8R8_UNORM, desc::YuvCrSiting::kReplicated) == 0x023E0Au);
  CHECK(!formats::yuv_word_with_siting(PixelFormat::kR8_G8B8_420_UNORM, 8).has_value());
  CHECK(!formats::yuv_word_with_siting(PixelFormat::kR8G8B8A8_UNORM, 0).has_value());
}

void test_support() {
  uint32_t features[4] = {};
  CHECK(formats::supported(PixelFormat::kR8G8B8A8_UNORM, formats::kTexture | formats::kRender, kNoFeatures));
  CHECK(!formats::supported(PixelFormat::kR5G5B5X1_UNORM, formats::kRender, kNoFeatures));
  CHECK(!formats::supported(PixelFormat::kZ16_UNORM, formats::kRender, kNoFeatures));
  CHECK(formats::supported(PixelFormat::kZ16_UNORM, formats::kDepthStencil | formats::kTexture, kNoFeatures));
  CHECK(!formats::supported(PixelFormat::kETC2_RGB8, formats::kTexture, features));
  features[0] = 1u << 1;
  CHECK(formats::supported(PixelFormat::kETC2_RGB8, formats::kTexture, features));
  CHECK(formats::supported(PixelFormat::kETC1_RGB8, formats::kTexture, features));
  CHECK(!formats::supported(PixelFormat::kETC2_RGB8, formats::kRender, features));
  CHECK(!formats::supported(PixelFormat::kASTC_4x4_FLOAT, formats::kTexture, features));
  features[0] |= 1u << 23;
  CHECK(formats::supported(PixelFormat::kASTC_12x12_FLOAT, formats::kTexture, features));
  CHECK(!formats::supported(PixelFormat::kASTC_12x12, formats::kTexture, features));   // LDR is bit 22
  CHECK(formats::info(PixelFormat::kASTC_6x6x5).block_depth == 5);
  CHECK(formats::info(PixelFormat::kASTC_10x8).block_width == 10 && formats::info(PixelFormat::kASTC_10x8).block_height == 8);
}

void test_render_targets() {
  Optional<formats::RenderTargetFormat> rt = formats::render_target_format(PixelFormat::kR8G8B8A8_SRGB);
  CHECK(rt && rt->blendable && rt->internal == desc::ColorBufferInternalFormat::kR8g8b8a8 && rt->writeback == desc::ColorFormat::kR8g8b8a8 &&
        rt->srgb && !rt->float_writeback && rt->bits == 32);
  rt = formats::render_target_format(PixelFormat::kR16G16B16A16_FLOAT);
  CHECK(rt && rt->blendable && rt->float_writeback && rt->internal == desc::ColorBufferInternalFormat::kRgba16f &&
        rt->writeback == desc::FloatColorFormat::kRgba16f);
  rt = formats::render_target_format(PixelFormat::kB5G6R5_UNORM);
  CHECK(rt && rt->internal == desc::ColorBufferInternalFormat::kR5g6b5a0 && rt->writeback == desc::ColorFormat::kR5g6b5);
  rt = formats::render_target_format(PixelFormat::kL8A8_SRGB);
  CHECK(rt && rt->blendable && rt->srgb && rt->writeback == desc::ColorFormat::kR8g8);
  // RAW: next power of two inside the tile buffer, exact bits on writeback.
  rt = formats::render_target_format(PixelFormat::kR32G32B32_FLOAT);
  CHECK(rt && !rt->blendable && rt->internal == desc::ColorBufferInternalFormat::kRaw128 && rt->writeback == desc::ColorFormat::kRaw96);
  rt = formats::render_target_format(PixelFormat::kR8_UINT);
  CHECK(rt && !rt->blendable && rt->internal == desc::ColorBufferInternalFormat::kRaw8 && rt->writeback == desc::ColorFormat::kRaw8);
  rt = formats::render_target_format(PixelFormat::kR10G10B10A2_UINT);
  CHECK(rt && !rt->blendable && rt->internal == desc::ColorBufferInternalFormat::kRaw32 && rt->writeback == desc::ColorFormat::kRaw32);
  rt = formats::render_target_format(PixelFormat::kR32G32B32A32_SINT);
  CHECK(rt && rt->internal == desc::ColorBufferInternalFormat::kRaw128 && rt->writeback == desc::ColorFormat::kRaw128);
  // Not renderable, and a renderable YUV format, which is not written as RAW.
  CHECK(!formats::render_target_format(PixelFormat::kZ24_UNORM_S8_UINT).has_value());
  CHECK(!formats::render_target_format(PixelFormat::kR8G8B8_UINT).has_value());
  CHECK(!formats::render_target_format(PixelFormat::kR8G8_R8B8_UNORM).has_value());
  // Every renderable non-YUV format resolves.
  for (uint32_t i = 0; i < formats::kPixelFormatCount; ++i) {
    const formats::FormatInfo& entry = formats::info(static_cast<PixelFormat>(i));
    if ((entry.bindings & formats::kRender) && entry.kind != formats::Kind::Yuv && i != 0) {
      CHECK(formats::render_target_format(static_cast<PixelFormat>(i)).has_value());
    }
  }
  CHECK(formats::kBlendableCount == 47);
}

void test_tight_sizes() {
  CHECK(*formats::tight_surface_bytes(PixelFormat::kDXT1_RGB, 10, 10, 1) == 3 * 3 * 8);
  CHECK(*formats::tight_surface_bytes(PixelFormat::kASTC_10x8, 20, 9, 1) == 2 * 2 * 16);
  CHECK(*formats::tight_surface_bytes(PixelFormat::kASTC_3x3x3, 3, 3, 4) == 2 * 16);
  CHECK(*formats::tight_surface_bytes(PixelFormat::kR32G32B32_FLOAT, 3, 2, 1) == 72);
  CHECK(!formats::tight_surface_bytes(PixelFormat::kR8_G8B8_420_UNORM, 2, 2, 1).has_value());
  CHECK(!formats::tight_surface_bytes(PixelFormat::kNONE, 2, 2, 1).has_value());
  CHECK(!formats::tight_surface_bytes(PixelFormat::kR8_UNORM, 0, 2, 1).has_value());
  CHECK(!formats::tight_surface_bytes(PixelFormat::kR32G32B32A32_FLOAT, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu).has_value());
}

void test_counter_tables() {
  const counters::Block blocks[] = {counters::Block::FrontEnd, counters::Block::Tiler, counters::Block::MemorySystem, counters::Block::ShaderCore};
  uint32_t total = 0;
  for (CounterLayout layout : {CounterLayout::G77, CounterLayout::G78}) {
    for (counters::Block block : blocks) {
      int previous = -1;
      for (const counters::CounterName& counter : counters::names(layout, block)) {
        CHECK(counter.index < counters::kCountersPerBlock);
        CHECK(int{counter.index} > previous);   // ascending, no duplicate index
        previous = counter.index;
        CHECK(*counters::find(layout, block, counter.name) == counter.index);
        CHECK(strcmp(counters::name_at(layout, block, counter.index), counter.name) == 0);
        ++total;
      }
    }
  }
  CHECK(total == 299);
  CHECK(*counters::find(CounterLayout::G77, counters::Block::FrontEnd, "GPU_ACTIVE") == 6);
  CHECK(*counters::find(CounterLayout::G77, counters::Block::FrontEnd, "CACHE_FLUSH") == 63);
  CHECK(*counters::find(CounterLayout::G78, counters::Block::Tiler, "TRIANGLES") == 6);
  CHECK(*counters::find(CounterLayout::G77, counters::Block::MemorySystem, "L2_EXT_WRITE_BEATS") == 47);
  // The G78 shader core adds SHADER_CORE_ACTIVE at 53; the G77 layout has nothing there.
  CHECK(*counters::find(CounterLayout::G78, counters::Block::ShaderCore, "SHADER_CORE_ACTIVE") == 53);
  CHECK(!counters::find(CounterLayout::G77, counters::Block::ShaderCore, "SHADER_CORE_ACTIVE").has_value());
  CHECK(counters::name_at(CounterLayout::G77, counters::Block::FrontEnd, 0) == nullptr);
  CHECK(!counters::find(CounterLayout::G78, counters::Block::FrontEnd, "TRIANGLES").has_value());
}

void put_counter(uint8_t* sample, uint64_t offset, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    sample[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  }
}

void test_sample_reading() {
  const counters::SampleShape shape{2, 4};   // two L2 slices, cores at bit positions 0..3
  CHECK(shape.bytes() == 8 * 256);
  CHECK(*counters::block_offset(shape, counters::Block::FrontEnd, 0) == 0);
  CHECK(*counters::block_offset(shape, counters::Block::Tiler, 0) == 256);
  CHECK(*counters::block_offset(shape, counters::Block::MemorySystem, 1) == 3 * 256);
  CHECK(*counters::block_offset(shape, counters::Block::ShaderCore, 0) == 4 * 256);
  CHECK(*counters::block_offset(shape, counters::Block::ShaderCore, 3) == 7 * 256);
  CHECK(!counters::block_offset(shape, counters::Block::ShaderCore, 4).has_value());
  CHECK(!counters::block_offset(shape, counters::Block::MemorySystem, 2).has_value());
  CHECK(!counters::block_offset(shape, counters::Block::Tiler, 1).has_value());

  static uint8_t sample[8 * 256];
  memset(sample, 0, sizeof(sample));
  const uint32_t active = *counters::find(CounterLayout::G78, counters::Block::ShaderCore, "SHADER_CORE_ACTIVE");
  for (uint32_t core = 0; core < 4; ++core) {
    put_counter(sample, (4 + core) * 256 + 4 * active, 100 + core);
  }
  put_counter(sample, 0 + 4 * 6, 0xDEADBEEF);   // GPU_ACTIVE
  const uint32_t reads = *counters::find(CounterLayout::G78, counters::Block::MemorySystem, "L2_EXT_READ");
  put_counter(sample, 2 * 256 + 4 * reads, 7);
  put_counter(sample, 3 * 256 + 4 * reads, 9);
  const ConstByteView view(sample, sizeof(sample));
  CHECK(*counters::read(view, shape, counters::Block::FrontEnd, 0, 6) == 0xDEADBEEFu);
  CHECK(*counters::read(view, shape, counters::Block::ShaderCore, 2, active) == 102);
  CHECK(!counters::read(view, shape, counters::Block::ShaderCore, 2, 64).has_value());
  // Core 2 absent (SHADER_PRESENT 0b1011): its hole is skipped.
  CHECK(*counters::total(view, shape, CounterLayout::G78, counters::Block::ShaderCore, "SHADER_CORE_ACTIVE", 0b1011) == 100 + 101 + 103);
  CHECK(*counters::total(view, shape, CounterLayout::G78, counters::Block::MemorySystem, "L2_EXT_READ", 0b1011) == 16);
  CHECK(*counters::total(view, shape, CounterLayout::G78, counters::Block::FrontEnd, "GPU_ACTIVE", 0) == 0xDEADBEEFu);
  CHECK(!counters::total(view, shape, CounterLayout::G78, counters::Block::FrontEnd, "NO_SUCH_COUNTER", 0).has_value());
  // A truncated sample is refused, whatever the block asked for.
  const ConstByteView short_view(sample, sizeof(sample) - 1);
  CHECK(!counters::read(short_view, shape, counters::Block::FrontEnd, 0, 6).has_value());
  CHECK(!counters::total(short_view, shape, CounterLayout::G78, counters::Block::FrontEnd, "GPU_ACTIVE", 0).has_value());
  CHECK(!counters::read(ConstByteView(), shape, counters::Block::FrontEnd, 0, 6).has_value());
}

}  // namespace

int main() {
  test_every_format();
  test_words();
  test_support();
  test_render_targets();
  test_tight_sizes();
  test_counter_tables();
  test_sample_reading();
  if (g_failed) {
    printf("MaliValhallJmFormatsTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmFormatsTest: all passed\n");
  return 0;
}
