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

// Host test: the generated format tables of the Formats companion (docs/Hardware/Arm/MaliMidgard.Formats.md) and the rules of MaliMidgard.md
// 11.8, 11.10 and 16 around them: golden format words taken by hand from the companion, the use column, ASTC only on v5, compressed formats
// gated by TEXTURE_FEATURES_0, no Z16 depth on v4, the raw internal and writeback formats, the blendable pairs, and the inverse swizzle.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"

using namespace hardware::mali_midgard;
using namespace hardware::mali_midgard::formats;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static const FormatInfo* named(const char* name) { return find_format(name, static_cast<uint32_t>(strlen(name))); }
static const BlendableInfo* blendable(const char* name) { return find_blendable(name, static_cast<uint32_t>(strlen(name))); }

static void test_golden_rows() {
  // | R8G8B8A8_UNORM | RGBA8_UNORM | 187 | RGBA | 0x688 | no | V T R I B |
  const FormatInfo* rgba8 = named("R8G8B8A8_UNORM");
  CHECK(rgba8 && rgba8->value == 187 && rgba8->swizzle == 0x688 && !rgba8->srgb && !rgba8->compressed && !rgba8->v5_only);
  CHECK(rgba8 && rgba8->uses == (kUseVertex | kUseTexture | kUseRenderTarget | kUseStorageImage | kUseTexelBuffer));
  CHECK(rgba8 && format_word(*rgba8) == (0x688u | (187u << 12)));
  // | B8G8R8A8_SRGB | RGBA8_UNORM | 187 | BGRA | 0x60A | yes | V T R I B |
  const FormatInfo* bgra = named("B8G8R8A8_SRGB");
  CHECK(bgra && bgra->srgb && format_word(*bgra) == (0x60Au | (187u << 12) | (1u << 20)));
  // | A8_UNORM | R8_UNORM | 163 | 000R | 0x124 | no | V T R |
  const FormatInfo* a8 = named("A8_UNORM");
  CHECK(a8 && a8->value == 163 && a8->swizzle == 0x124 && a8->uses == (kUseVertex | kUseTexture | kUseRenderTarget));
  // | ETC2_RGB8 | ETC2_RGB8 | 1 | RGB1 | 0xA88 | no | T, compressed |
  const FormatInfo* etc2 = named("ETC2_RGB8");
  CHECK(etc2 && etc2->value == 1 && etc2->compressed && etc2->uses == kUseTexture);
  // | ASTC_4x4 | ASTC_2D_LDR | 22 (v5 only) | ...
  const FormatInfo* astc = named("ASTC_4x4");
  CHECK(astc && astc->value == 22 && astc->v5_only && astc->compressed);
  CHECK(named("R16G16B16_FLOAT") && named("R16G16B16_FLOAT")->uses == kUseVertex);   // 48-bit RGB16 is vertex-only (11.10)
  CHECK(named("NO_SUCH_FORMAT") == nullptr);
  CHECK(find_format("R8G8B8A8_UNORM_EXTRA", 14) == rgba8);   // exact length match on a prefix
  CHECK(find_format("R8G8B8A8", 8) == nullptr);
  CHECK(find_format(nullptr, 0) == nullptr);
  // Every word fits 22 bits with bit 21 clear, and every name is unique.
  for (uint32_t i = 0; i < kFormatCount; ++i) {
    CHECK((format_word(kFormats[i]) >> 21) == 0);
    CHECK(named(kFormats[i].api) == &kFormats[i]);
  }
}

static void test_usable() {
  FeatureRegisters registers;
  registers.shader_present = 1;
  registers.l2_present = 1;
  registers.tiler_present = 1;
  registers.texture_features[0] = 1u << 1;   // ETC2_RGB8 (value 1) only
  const Features features = decode_features(registers);
  const FormatInfo* etc2 = named("ETC2_RGB8");
  const FormatInfo* bc1 = named("DXT1_RGB");
  const FormatInfo* astc = named("ASTC_4x4");
  CHECK(etc2 && usable(*etc2, Use::kTexture, 5, &features));
  CHECK(etc2 && !usable(*etc2, Use::kTexture, 5, nullptr));          // unknown registers: compressed refused
  CHECK(bc1 && !usable(*bc1, Use::kTexture, 5, &features));          // its bit (7) is clear
  CHECK(etc2 && !usable(*etc2, Use::kRenderTarget, 5, &features));   // not a use of the format
  FeatureRegisters all = registers;
  all.texture_features[0] = 0xFFFFFFFFu;
  const Features every = decode_features(all);
  CHECK(astc && usable(*astc, Use::kTexture, 5, &every));
  CHECK(astc && !usable(*astc, Use::kTexture, 4, &every));            // ASTC values are reserved on v4
  const FormatInfo* z16 = named("Z16_UNORM");
  CHECK(z16 && usable(*z16, Use::kDepthStencil, 5, nullptr));
  CHECK(z16 && !usable(*z16, Use::kDepthStencil, 4, nullptr));        // no Z16 depth on v4 (16)
  CHECK(z16 && usable(*z16, Use::kTexture, 4, nullptr));
  const FormatInfo* rgba8 = named("R8G8B8A8_UNORM");
  CHECK(rgba8 && !usable(*rgba8, Use::kTexture, 6, nullptr));         // not a Midgard architecture
  CHECK(rgba8 && !usable(*rgba8, Use::kDepthStencil, 5, nullptr));
  CHECK(rgba8 && !usable(*rgba8, static_cast<Use>(9), 5, nullptr));
  // SNORM formats are not renderable (11.10).
  for (uint32_t i = 0; i < kFormatCount; ++i) {
    const char* name = kFormats[i].api;
    if (strstr(name, "_SNORM")) CHECK((kFormats[i].uses & kUseRenderTarget) == 0);
  }
}

static void test_blendable_and_raw() {
  // | R8G8B8A8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |  and  | B5G5R5A1_UNORM | R5G5B5A1 | 6 | R5G5B5A1 | 28 | 28 |
  const BlendableInfo* rgba8 = blendable("R8G8B8A8_UNORM");
  CHECK(rgba8 && rgba8->internal == desc::enums::ColorBufferInternalFormat::kR8g8b8a8 && rgba8->writeback_v5 == 19 && rgba8->writeback_v4 == 19);
  const BlendableInfo* rgb5a1 = blendable("B5G5R5A1_UNORM");
  CHECK(rgb5a1 && rgb5a1->internal == 6 && rgb5a1->writeback_v4 == desc::enums::v4::ColorFormat::kR5g5b5a1);
  CHECK(blendable("I8_UNORM") != nullptr);            // blendable on Midgard only
  CHECK(blendable("R32G32B32A32_FLOAT") == nullptr);  // needs a blend shader
  CHECK(find_blendable(nullptr, 0) == nullptr);
  for (uint32_t i = 0; i < kBlendableCount; ++i) CHECK(named(kBlendable[i].api) != nullptr);
  // RAW8 + (ceil_log2(bits) - 3).
  CHECK(raw_internal_format(8).value() == 32 && raw_internal_format(16).value() == 33 && raw_internal_format(32).value() == 34);
  CHECK(raw_internal_format(48).value() == 35 && raw_internal_format(64).value() == 35 && raw_internal_format(128).value() == 36);
  CHECK(!raw_internal_format(129).has_value() && !raw_internal_format(4).has_value() && !raw_internal_format(4096).has_value());
  CHECK(raw_writeback_v5(8).value() == 0 && raw_writeback_v5(24).value() == 2 && raw_writeback_v5(2048).value() == 15);
  CHECK(!raw_writeback_v5(40).has_value());
  namespace cf = desc::enums::v4::ColorFormat;
  CHECK(raw_writeback_v4(16).value() == cf::k116bChannel && raw_writeback_v4(32).value() == cf::k132bChannel);
  CHECK(raw_writeback_v4(48).value() == cf::k316bChannels && raw_writeback_v4(64).value() == cf::k232bChannels);
  CHECK(raw_writeback_v4(96).value() == cf::k332bChannels && raw_writeback_v4(128).value() == cf::k432bChannels);
  CHECK(!raw_writeback_v4(8).has_value() && !raw_writeback_v4(24).has_value());
}

static void test_swizzles() {
  CHECK(swizzle_channel(0x688, 0) == 0 && swizzle_channel(0x688, 3) == 3);
  CHECK(inverse_swizzle(0x688) == 0x688);   // RGBA is its own inverse
  CHECK(inverse_swizzle(0x60A) == 0x60A);   // BGRA swaps R and B both ways
  // GBAR (0x0D1: R<-G, G<-B, B<-A, A<-R) inverts to ARGB: channel G feeds R, so R reads ... output 0 reads input 3.
  const uint32_t inv = inverse_swizzle(0x0D1);
  CHECK(swizzle_channel(inv, 0) == 3 && swizzle_channel(inv, 1) == 0 && swizzle_channel(inv, 2) == 1 && swizzle_channel(inv, 3) == 2);
  // RGB1: alpha is not produced, so the inverse writes constant 1 there.
  CHECK(swizzle_channel(inverse_swizzle(0xA88), 3) == 5);
  CHECK(swizzle_channel(inverse_swizzle(0xB20), 1) == 4);   // R001: G not produced -> constant 0
}

int main() {
  test_golden_rows();
  test_usable();
  test_blendable_and_raw();
  test_swizzles();
  if (g_failed) {
    printf("MaliMidgardFormatsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardFormatsTest: all passed\n");
  return 0;
}
