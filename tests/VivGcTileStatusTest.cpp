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

// Tile status (GCSeries.md section 11, VivGcTileStatus.hpp): entry size and granule per core class, sizes worked by hand, clear patterns,
// which images get TS, the mode and compression choice, and the TS states of a framebuffer through the front-end model.
#include <stdint.h>
#include <stdio.h>
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcTileStatus.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

VivGc3dCaps core(int8_t halti, std::initializer_list<MesaFeature> extra, uint32_t pipes = 1) {
  VivGc3dCaps c;
  c.halti = halti;
  c.model = 0x2000;
  c.pixel_pipes = pipes;
  c.features.set(MesaFeature::FastClear);
  for (MesaFeature f : extra) c.features.set(f);
  return c;
}

VivGcTsImage image(uint32_t format, uint32_t bpp, uint32_t samples = 1, Tiling tiling = Tiling::SuperTiled) {
  VivGcTsImage i;
  i.format = format;
  i.tiling = tiling;
  i.bpp = bpp;
  i.stride = 256 * bpp;
  i.layer_size = uint64_t{i.stride} * 128;
  i.samples = samples;
  return i;
}

void test_geometry() {
  const VivGc3dCaps two_bit = core(0, {MesaFeature::Has2bitpertile});
  const VivGc3dCaps four_bit = core(0, {});
  const VivGc3dCaps cache = core(5, {MesaFeature::Has2bitpertile, MesaFeature::Cache128b256bperline});
  const VivGc3dCaps small = core(2, {MesaFeature::Has2bitpertile, MesaFeature::SmallMsaa});
  CHECK(ts_bits_per_entry(two_bit) == 2 && ts_bits_per_entry(four_bit) == 4 && ts_bits_per_entry(cache) == 4);
  CHECK(ts_covered_bytes(two_bit, 4, TsMode::Mode128B) == 64 && ts_covered_bytes(small, 1, TsMode::Mode128B) == 64);
  CHECK(ts_covered_bytes(small, 2, TsMode::Mode128B) == 256);
  CHECK(ts_covered_bytes(cache, 1, TsMode::Mode128B) == 128 && ts_covered_bytes(cache, 4, TsMode::Mode256B) == 256);
  CHECK(ts_clear_pattern(two_bit) == 0x55555555 && ts_clear_pattern(four_bit) == 0x11111111);
  VivGc3dCaps dec = cache;
  dec.features.set(MesaFeature::Dec400);
  CHECK(ts_clear_pattern(dec) == 0xFFFFFFFF);
  // 131072 bytes, 64-byte granule, 2 bits: 256 surface bytes per TS byte -> 512; 1000 bytes -> 4 -> aligned to 256 (512 with 2 pipes).
  CHECK(ts_size(two_bit, 131072, 64, 2).value() == 512);
  CHECK(ts_size(two_bit, 1000, 64, 2).value() == 256);
  CHECK(ts_size(core(0, {}, 2), 1000, 64, 2).value() == 512);
  // 4 bits over 256 bytes: 512 per TS byte; 1 MiB -> 2048.
  CHECK(ts_size(cache, 1u << 20, 256, 4).value() == 2048);
  CHECK(ts_size(cache, 0, 256, 4).value() == 0);
  CHECK(!ts_size(cache, 1000, 0, 4).has_value() && !ts_size(cache, 1000, 64, 0).has_value() && !ts_size(cache, 1000, 1, 16).has_value());
  CHECK(!ts_size(cache, UINT64_MAX, 64, 4).has_value());
}

void test_choice() {
  const VivGc3dCaps base = core(0, {MesaFeature::Has2bitpertile});
  CHECK(image_wants_ts(base, image(kFormatB8g8r8a8Unorm, 4)));
  VivGc3dCaps no_fc = base;
  no_fc.features = MesaFeatureSet{};
  CHECK(!image_wants_ts(no_fc, image(kFormatB8g8r8a8Unorm, 4)));
  VivGcTsImage layered = image(kFormatB8g8r8a8Unorm, 4);
  layered.layers = 6;
  CHECK(!image_wants_ts(base, layered));
  layered.layers = 1;
  layered.is_2d = false;
  CHECK(!image_wants_ts(base, layered));
  CHECK(!image_wants_ts(base, image(kFormatR32g32b32a32Float, 16)));
  CHECK(!image_wants_ts(base, image(kFormatR16g16b16a16Float, 8)) && !image_wants_ts(base, image(kFormatR8Unorm, 1)));
  const VivGc3dCaps blt = core(5, {MesaFeature::BltEngine, MesaFeature::Cache128b256bperline});
  CHECK(image_wants_ts(blt, image(kFormatR16g16b16a16Float, 8)) && image_wants_ts(blt, image(kFormatR8Unorm, 1)));
  CHECK(!image_wants_ts(blt, image(kFormatR8Unorm, 1, 4)));
  VivGc3dCaps fixed = blt;
  fixed.blt_8bpp_fc_fix = true;
  CHECK(image_wants_ts(fixed, image(kFormatR8Unorm, 1, 4)));
  VivGcTsImage plain_mod = image(kFormatB8g8r8a8Unorm, 4);
  plain_mod.has_modifier = true;
  CHECK(!image_wants_ts(base, plain_mod) && !plan_tile_status(base, plain_mod).has_value());

  // Older cores: compression only for MSAA images without a modifier.
  const VivGcTsPlan single = plan_tile_status(base, image(kFormatB8g8r8a8Unorm, 4)).value();
  CHECK(!single.compressed && single.compression_format == reg::kCompressionFormatNone && single.mode == TsMode::Mode128B);
  CHECK(single.bits_per_entry == 2 && single.covered_bytes == 64 && single.size == 512 && single.clear_pattern == 0x55555555);
  VivGc3dCaps msaa = base;
  msaa.features.set(MesaFeature::SmallMsaa);
  const VivGcTsPlan ms = plan_tile_status(msaa, image(kFormatB8g8r8a8Unorm, 4, 4)).value();
  CHECK(ms.compressed && ms.compression_format == reg::kCompressionFormatA8r8g8b8 && ms.mode == TsMode::Mode256B && ms.covered_bytes == 256);
  CHECK(ms.size == 256);   // 131072 / 1024 = 128 -> 256
  // A format without a TS codec is never compressed.
  CHECK(!plan_tile_status(msaa, image(kFormatR16g16b16a16Float, 8, 4)).has_value());   // 64 bpp without BLT: no TS at all

  // V4 cores with 128/256-byte lines: compressed without a modifier, 256B for tiled or 256-aligned linear, 128B otherwise.
  VivGc3dCaps v4 = blt;
  v4.features.set(MesaFeature::V4Compression);
  const VivGcTsPlan tiled = plan_tile_status(v4, image(kFormatB8g8r8a8Unorm, 4)).value();
  CHECK(tiled.compressed && tiled.mode == TsMode::Mode256B && tiled.covered_bytes == 256 && tiled.bits_per_entry == 4 && tiled.size == 256);
  VivGcTsImage linear = image(kFormatB8g8r8a8Unorm, 4, 1, Tiling::Linear);
  CHECK(plan_tile_status(v4, linear).value().mode == TsMode::Mode256B);
  linear.stride = 1000;
  CHECK(plan_tile_status(v4, linear).value().mode == TsMode::Mode128B);
  VivGcTsImage modded = image(kFormatB8g8r8a8Unorm, 4);
  modded.has_modifier = true;
  modded.ts_modifier = TsModifier::Ts128;
  const VivGcTsPlan m128 = plan_tile_status(v4, modded).value();
  CHECK(!m128.compressed && m128.mode == TsMode::Mode128B && m128.covered_bytes == 128);
  modded.ts_modifier = TsModifier::Ts256;
  modded.dec400_modifier = true;
  const VivGcTsPlan m256 = plan_tile_status(v4, modded).value();
  CHECK(m256.compressed && m256.mode == TsMode::Mode256B);
  CHECK(!plan_tile_status(base, modded).has_value());   // TS_256 needs 128/256-byte lines
  // Without V4 compression, cache-line cores give uncompressed single-sample images 128B.
  CHECK(plan_tile_status(blt, image(kFormatB8g8r8a8Unorm, 4)).value().mode == TsMode::Mode128B);
}

void test_states() {
  VivGc3dCaps c = core(3, {MesaFeature::AutoDisable, MesaFeature::Cache128b256bperline});
  VivGcTsTarget t[2];
  t[0] = {0x10000, 0x20000, 0x1122334455667788ull, true, true, reg::kCompressionFormatA8r8g8b8, true, TsMode::Mode256B, 256, 128, true};
  t[1] = {0x30000, 0x40000, 0xAABBCCDDull, true, false, 0, false, TsMode::Mode128B, 64, 64, true};
  VivGcTsTarget d = {0x50000, 0x60000, 0xFFFFFF00ull, true, true, reg::kCompressionFormatD24s8, false, TsMode::Mode128B, 256, 128, false};
  VivGcTsState st;
  st.colors = ArrayView<const VivGcTsTarget>(t);
  st.depth = &d;
  st.depth_bits = 24;
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_tile_status(w, c, st) && s.run(w));
    CHECK(s.fe.state[reg::kTsMemConfig] == ((1u << 0) | (1u << 1) | (1u << 5) | (1u << 6) | (1u << 7) | (3u << 8) | (1u << 14) | (1u << 30)));
    CHECK(s.fe.state[reg::kTsColorStatusBase] == 0x10000 && s.fe.state[reg::kTsColorSurfaceBase] == 0x20000);
    CHECK(s.fe.state[reg::kTsColorClearValue] == 0x55667788 && s.fe.state[reg::kTsColorClearValueExt] == 0x11223344);
    CHECK(s.fe.state[reg::kTsColorAutoDisableCount] == 256 * 128 / 16 && s.fe.state.count(reg::kTsDepthAutoDisableCount) == 0);
    CHECK(s.fe.state[reg::kTsDepthStatusBase] == 0x50000 && s.fe.state[reg::kTsDepthSurfaceBase] == 0x60000);
    CHECK(s.fe.state[reg::kTsDepthClearValue] == 0xFFFFFF00);
    CHECK(s.fe.state.count(reg::kTsRtConfig.at(0)) == 0);
    CHECK(s.fe.state[reg::kTsRtConfig.at(1)] == (1u | 2u) && s.fe.state[reg::kTsRtStatusBase.at(1)] == 0x30000);
    CHECK(s.fe.state[reg::kTsRtSurfaceBase.at(1)] == 0x40000 && s.fe.state[reg::kTsRtClearValue.at(1)] == 0xAABBCCDD);
    CHECK(s.fe.state[reg::kTsRtClearValue2.at(1)] == 0 && s.fe.state[reg::kTsRtColorAutoDisableCount.at(1)] == 64 * 64 / 16);
    CHECK(s.fe.state[reg::kPeMemConfig] == (1u << 24));
  }
  {
    // No TS anywhere, 16-bit depth: only DEPTH_16BPP; HALTI2 writes no PE_MEM_CONFIG.
    VivGcTsTarget none[1] = {};
    VivGcTsTarget nd = {};
    VivGcTsState o;
    o.colors = ArrayView<const VivGcTsTarget>(none);
    o.depth = &nd;
    o.depth_bits = 16;
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_tile_status(w, core(2, {}), o) && s.run(w));
    CHECK(s.fe.state[reg::kTsMemConfig] == (1u << 3) && s.fe.state.count(reg::kTsColorStatusBase) == 0 && s.fe.state.count(reg::kPeMemConfig) == 0);
  }
  {
    // Refusals: AUTO_DISABLE without the feature, 256B on a core with neither cache lines nor SMALL_MSAA, format code 0xF, bad depth bits,
    // fast clear without FAST_CLEAR, nine targets.
    FakeVivGcStream s;
    VivGcCommandWriter w1 = s.writer();
    CHECK(!emit_tile_status(w1, core(3, {MesaFeature::Cache128b256bperline}), st));
    VivGcTsTarget bad = t[1];
    bad.auto_disable = false;
    bad.mode = TsMode::Mode256B;
    VivGcTsState b;
    b.colors = ArrayView<const VivGcTsTarget>(&bad, 1);
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_tile_status(w2, core(3, {}), b));
    bad.mode = TsMode::Mode128B;
    bad.compressed = true;
    bad.compression_format = 0xF;
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_tile_status(w3, core(3, {}), b));
    bad.compressed = false;
    VivGcCommandWriter w4 = s.writer();
    CHECK(emit_tile_status(w4, core(3, {}), b));
    b.depth = &d;
    b.depth_bits = 32;
    VivGcCommandWriter w5 = s.writer();
    CHECK(!emit_tile_status(w5, core(3, {}), b));
    VivGc3dCaps nofc = core(3, {});
    nofc.features = MesaFeatureSet{};
    b.depth = nullptr;
    VivGcCommandWriter w6 = s.writer();
    CHECK(!emit_tile_status(w6, nofc, b));
    VivGcTsTarget nine[9] = {};
    b.colors = ArrayView<const VivGcTsTarget>(nine);
    VivGcCommandWriter w7 = s.writer();
    CHECK(!emit_tile_status(w7, core(3, {}), b));
  }
}

}  // namespace

int main() {
  test_geometry();
  test_choice();
  test_states();
  if (g_failed) {
    printf("VivGcTileStatusTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcTileStatusTest: all passed\n");
  return 0;
}
