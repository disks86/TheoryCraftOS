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

// Texture samplers (GCSeries.md section 11 "Textures", VivGcSampler.hpp): the integer log2 and fixed-point conversions against the host
// FPU, the field rules of section 11 worked by hand, the TE and NTE slot states and the HALTI5 descriptor slots executed by the front-end
// model, the 256-byte descriptor layout, every refusal, and random views that must compile consistently or be refused.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcSampler.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

VivGc3dCaps core(int8_t halti, std::initializer_list<MesaFeature> extra) {
  VivGc3dCaps c;
  c.halti = halti;
  c.model = 0x2000;
  for (MesaFeature f : extra) c.features.set(f);
  return c;
}

uint32_t state(const FakeVivGcStream& s, uint32_t offset) {
  auto it = s.fe.state.find(offset);
  return it == s.fe.state.end() ? 0xDEADDEAD : it->second;
}

VivGcTextureView view_2d(uint32_t w, uint32_t h, uint32_t levels, Tiling tiling = Tiling::SuperTiled) {
  VivGcTextureView v;
  v.format = kFormatB8g8r8a8Unorm;
  v.width = w;
  v.height = h;
  v.level_count = levels;
  v.last_level = levels - 1;
  v.tiling = tiling;
  v.halign = tiling == Tiling::SuperTiled ? Halign::SuperTiled : Halign::Four;
  for (uint32_t i = 0; i < levels && i < kDescriptorLevels; ++i) v.level_address[i] = 0x20000000 + i * 0x10000;
  v.stride = w * 4;
  v.layer_stride = w * h * 4;
  return v;
}

void test_fixed_point() {
  bool all = true;
  for (uint32_t v = 1; v <= 70000; ++v) {
    for (uint32_t f : {5u, 8u}) {
      const double exact = log2(double(v)) * double(1u << f);
      const uint32_t want = static_cast<uint32_t>(floor(exact + 0.5));
      if (log2_fixed(v, f) != want) {
        if (all) printf("  log2_fixed(%u, %u) = %u, want %u\n", v, f, log2_fixed(v, f), want);
        all = false;
      }
    }
  }
  CHECK(all);
  CHECK(log2_fixed(0, 5) == 0 && log2_fixed(1, 8) == 0 && log2_fixed(16384, 5) == 448 && log2_fixed(0xFFFFFFFF, 8) == 8192);
  CHECK(log2_fixed(1000, 9) == 0);   // more than 8 fraction bits is not offered
  // Conversions against the host.
  bool conv = true;
  for (int i = -20000; i <= 20000; ++i) {
    const float f = float(i) / 997.0f;
    const uint32_t want55 = f >= 15.953125f ? 511u : f < -16.0f ? 512u : uint32_t(int32_t(lrintf(f * 32.0f))) & 0x3FF;
    const uint32_t want88 = f >= 127.99609375f ? 32767u : f < -128.0f ? 32768u : uint32_t(int32_t(lrintf(f * 256.0f))) & 0xFFFF;
    if (float_to_fixp55(bits(f)) != want55 || float_to_fixp88(bits(f)) != want88) {
      if (conv) printf("  conversion of %f: %u %u want %u %u\n", f, float_to_fixp55(bits(f)), float_to_fixp88(bits(f)), want55, want88);
      conv = false;
    }
  }
  CHECK(conv);
  CHECK(float_to_fixp55(bits(1000.0f)) == 511 && float_to_fixp55(bits(-100.0f)) == 512 && float_to_fixp55(f32::kNan) == 0);
  CHECK(float_to_fixp55(bits(-1.0f)) == 0x3E0 && float_to_fixp88(bits(-1.5f)) == 0xFE80 && float_to_fixp88(bits(1e9f)) == 32767);
}

void test_slot_rules() {
  const VivGc3dCaps caps = core(0, {MesaFeature::SupertiledTexture, MesaFeature::NonPowerOfTwo});
  VivGcSamplerState s;
  s.min = s.mag = TexFilter::Linear;
  s.mip = TexFilter::Linear;
  s.max_anisotropy = 4;
  s.lod_bias = bits(0.5f);
  s.wrap_s = TexWrap::MirroredRepeat;
  s.wrap_t = TexWrap::ClampToEdge;
  s.wrap_r = TexWrap::ClampToBorder;
  VivGcTextureView v = view_2d(256, 256, 9);
  v.first_level = 1;
  v.swizzle[3] = 5;
  VivGcSamplerWords o;
  CHECK(compile_sampler_slot(caps, s, v, &o) == SamplerStatus::Done);
  using namespace reg;
  CHECK(kTeSamplerConfig0_Type.take(o.config0) == kTextureType2d && kTeSamplerConfig0_Uwrap.take(o.config0) == 1 &&
        kTeSamplerConfig0_Vwrap.take(o.config0) == 2);
  CHECK(kTeSamplerConfig0_Min.take(o.config0) == 2 && kTeSamplerConfig0_Mip.take(o.config0) == 2 && kTeSamplerConfig0_Mag.take(o.config0) == 2);
  CHECK(kTeSamplerConfig0_Format.take(o.config0) == 0x7 && (o.config0 & kTeSamplerConfig0_RoundUv.mask()));
  CHECK(kTeSamplerConfig0_AddressingMode.take(o.config0) == kTextureAddressingModeTiled);
  CHECK(kTeSamplerConfig0_Anisotropy.take(o.config0) == 64);   // log2(4) in 5.5
  CHECK(o.size == (256 | 256u << 16) && o.log_size == (256 | 256u << 10));
  // LOD: the sampler's [0, 1000] moved to the first level (32) and clamped to the last (8 << 5).
  CHECK(kTeSamplerLodConfig_Max.take(o.lod_config) == 256 && kTeSamplerLodConfig_Min.take(o.lod_config) == 32);
  CHECK(kTeSamplerLodConfig_Bias.take(o.lod_config) == 16 && (o.lod_config & kTeSamplerLodConfig_BiasEnable.mask()));
  CHECK(kTeSampler3dConfig_Wrap.take(o.config_3d) == 3 && kTeSampler3dConfig_Depth.take(o.config_3d) == 1);
  CHECK(kTeSamplerConfig1_Halign.take(o.config1) == uint32_t(Halign::SuperTiled) && kTeSamplerConfig1_SwizzleA.take(o.config1) == 5);
  CHECK(kTeSamplerConfig1_SwizzleG.take(o.config1) == 1 && kTeSamplerConfig1_FormatExt.take(o.config1) == 0);
  CHECK(o.lod_count == 9 && o.lod_address[8] == 0x20080000 && o.linear_stride == 0 && !o.ts);

  // Nearest filtering: no ROUND_UV; no mipmapping: the LOD range is the first level only; differing filters: MAX at least 1.
  VivGcSamplerState n;
  n.min = TexFilter::Linear;
  n.mag = TexFilter::Nearest;
  CHECK(compile_sampler_slot(caps, n, view_2d(64, 64, 1), &o) == SamplerStatus::Done);
  CHECK((o.config0 & kTeSamplerConfig0_RoundUv.mask()) == 0 && kTeSamplerLodConfig_Max.take(o.lod_config) == 1 &&
        kTeSamplerLodConfig_Min.take(o.lod_config) == 0 && (o.lod_config & kTeSamplerLodConfig_BiasEnable.mask()) == 0);
  CHECK(kTeSamplerConfig0_Anisotropy.take(o.config0) == 0);

  // Non-power-of-two without NON_POWER_OF_TWO: CLAMP_TO_EDGE and no mipmaps.
  const VivGc3dCaps old = core(0, {MesaFeature::SupertiledTexture});
  CHECK(compile_sampler_slot(old, s, view_2d(100, 64, 1), &o) == SamplerStatus::Done);
  CHECK(kTeSamplerConfig0_Uwrap.take(o.config0) == 2 && kTeSamplerConfig0_Vwrap.take(o.config0) == 2 && kTeSamplerConfig0_Mip.take(o.config0) == 0);
  CHECK(kTeSamplerLodConfig_Max.take(o.lod_config) == 0);
  CHECK(compile_sampler_slot(old, s, view_2d(128, 64, 1), &o) == SamplerStatus::Done && kTeSamplerConfig0_Uwrap.take(o.config0) == 1);

  // Depth compare before HALTI2: NEAREST; from HALTI2 the filters stay.
  VivGcSamplerState cmp = s;
  cmp.compare = true;
  cmp.compare_func = kTextureCompareFuncLess;
  CHECK(compile_sampler_slot(caps, cmp, view_2d(64, 64, 1), &o) == SamplerStatus::Done);
  CHECK(kTeSamplerConfig0_Min.take(o.config0) == 1 && kTeSamplerConfig0_Mag.take(o.config0) == 1 && (o.config0 & kTeSamplerConfig0_RoundUv.mask()) == 0);
  CHECK(o.baselod == (kNteSamplerBaselod_CompareEnable.mask() | kNteSamplerBaselod_CompareFunc.place(kTextureCompareFuncLess)));
  const VivGc3dCaps h2 = core(2, {MesaFeature::SupertiledTexture, MesaFeature::NonPowerOfTwo});
  CHECK(compile_sampler_slot(h2, cmp, view_2d(64, 64, 1), &o) == SamplerStatus::Done && kTeSamplerConfig0_Min.take(o.config0) == 2);

  // Targets.
  VivGcTextureView t = view_2d(64, 1, 1);
  t.target = TexTarget::Tex1D;
  CHECK(compile_sampler_slot(caps, s, t, &o) == SamplerStatus::Done && kTeSamplerConfig0_Type.take(o.config0) == kTextureType2d &&
        kTeSamplerConfig0_Vwrap.take(o.config0) == 0);
  t.target = TexTarget::Tex1DArray;
  t.depth = 6;
  CHECK(compile_sampler_slot(caps, s, t, &o) == SamplerStatus::Done && kTeSamplerSize_Height.take(o.size) == 6 &&
        (o.config1 & kTeSamplerConfig1_TextureArray.mask()));
  t = view_2d(64, 64, 1);
  t.target = TexTarget::Tex2DArray;
  t.depth = 5;
  CHECK(compile_sampler_slot(caps, s, t, &o) == SamplerStatus::Done && kTeSamplerConfig0_Type.take(o.config0) == kTextureType3d &&
        kTeSampler3dConfig_Depth.take(o.config_3d) == 5 && kTeSampler3dConfig_LogDepth.take(o.config_3d) == log2_fixed(5, 5));
  t.target = TexTarget::Tex3D;
  t.depth = 32;
  CHECK(compile_sampler_slot(caps, s, t, &o) == SamplerStatus::Done && kTeSampler3dConfig_LogDepth.take(o.config_3d) == 160 &&
        (o.config1 & kTeSamplerConfig1_TextureArray.mask()) == 0);
  t = view_2d(64, 64, 1);
  t.target = TexTarget::Cube;
  CHECK(compile_sampler_slot(caps, s, t, &o) == SamplerStatus::Done && kTeSamplerConfig0_Type.take(o.config0) == kTextureTypeCubeMap);
  VivGcSamplerState seamless = s;
  seamless.seamless_cube_map = true;
  CHECK(compile_sampler_slot(caps, seamless, t, &o) == SamplerStatus::Done && (o.config1 & kTeSamplerConfig1_SeamlessCubeMap.mask()));

  // Formats: an extended code goes to FORMAT_EXT; sRGB and integer flags; a linear image with LINEAR_TEXTURE_SUPPORT.
  const VivGc3dCaps h2l = core(2, {MesaFeature::LinearTextureSupport, MesaFeature::NonPowerOfTwo, MesaFeature::Halti2});
  VivGcTextureView f = view_2d(64, 64, 1, Tiling::Linear);
  f.format = kFormatR16Float;
  f.srgb = true;
  f.pure_integer = true;
  CHECK(compile_sampler_slot(h2l, s, f, &o) == SamplerStatus::Done);
  CHECK(kTeSamplerConfig0_Format.take(o.config0) == 0 && kTeSamplerConfig1_FormatExt.take(o.config1) == 0x7);
  CHECK((o.log_size & kTeSamplerLogSize_Srgb.mask()) && (o.log_size & kTeSamplerLogSize_IntFilter.mask()));
  CHECK(kTeSamplerConfig0_AddressingMode.take(o.config0) == kTextureAddressingModeLinear && o.linear_stride == 256);
}

void test_slot_refusals() {
  const VivGc3dCaps caps = core(0, {MesaFeature::SupertiledTexture, MesaFeature::NonPowerOfTwo});
  VivGcSamplerState s;
  VivGcSamplerWords o;
  auto status = [&](const VivGc3dCaps& c, const VivGcSamplerState& ss, const VivGcTextureView& v) { return compile_sampler_slot(c, ss, v, &o); };
  CHECK(status(caps, s, view_2d(64, 64, 1, Tiling::Linear)) == SamplerStatus::BadLayout);       // no LINEAR_TEXTURE_SUPPORT
  CHECK(status(core(0, {}), s, view_2d(64, 64, 1)) == SamplerStatus::BadLayout);                // no SUPERTILED_TEXTURE
  VivGcTextureView t = view_2d(64, 64, 1, Tiling::Tiled);
  CHECK(status(caps, s, t) == SamplerStatus::Done);                                             // tiled with HALIGN_FOUR
  t.halign = Halign::Sixteen;
  CHECK(status(caps, s, t) == SamplerStatus::BadLayout);
  CHECK(status(core(0, {MesaFeature::TextureHalign}), s, t) == SamplerStatus::Done);
  t.tiling = Tiling::SplitTiled;
  CHECK(status(caps, s, t) == SamplerStatus::BadLayout);
  // Compressed formats: linear only, and only with their feature.
  VivGcTextureView dxt = view_2d(64, 64, 1, Tiling::Linear);
  dxt.format = kFormatDxt1Rgb;
  CHECK(status(caps, s, dxt) == SamplerStatus::BadFormat);
  const VivGc3dCaps dxt_core = core(0, {MesaFeature::DxtTextureCompression, MesaFeature::SupertiledTexture});
  CHECK(status(dxt_core, s, dxt) == SamplerStatus::Done && reg::kTeSamplerConfig0_AddressingMode.take(o.config0) == 0);
  dxt.tiling = Tiling::SuperTiled;
  CHECK(status(dxt_core, s, dxt) == SamplerStatus::BadLayout);
  // YUV: not from a linear image; ASTC only with TEXTURE_ASTC and without NO_ASTC.
  VivGcTextureView yuv = view_2d(64, 64, 1, Tiling::Linear);
  yuv.format = kFormatYuyv;
  CHECK(status(core(0, {MesaFeature::LinearTextureSupport}), s, yuv) == SamplerStatus::BadLayout);
  yuv.tiling = Tiling::Tiled;
  CHECK(status(caps, s, yuv) == SamplerStatus::Done);
  VivGcTextureView astc = view_2d(64, 64, 1, Tiling::Linear);
  astc.format = kFormatAstc4x4;
  CHECK(status(caps, s, astc) == SamplerStatus::BadFormat);
  CHECK(status(core(0, {MesaFeature::TextureAstc, MesaFeature::NoAstc}), s, astc) == SamplerStatus::BadFormat);
  CHECK(status(core(0, {MesaFeature::TextureAstc}), s, astc) == SamplerStatus::Done);
  CHECK(reg::kTeSamplerConfig1_FormatExt.take(o.config1) == reg::kTextureFormatExtAstc && (o.log_size & reg::kTeSamplerLogSize_Astc.mask()));
  CHECK(o.astc0 == (0xCu << 8 | 0xCu << 16 | 0xCu << 24));
  // Arguments.
  VivGcTextureView v = view_2d(64, 64, 4);
  VivGcSamplerState bad = s;
  bad.max_anisotropy = 17;
  CHECK(status(caps, bad, v) == SamplerStatus::BadArgument);
  bad = s;
  bad.max_anisotropy = 0;
  CHECK(status(caps, bad, v) == SamplerStatus::BadArgument);
  bad = s;
  bad.compare_func = 8;
  CHECK(status(caps, bad, v) == SamplerStatus::BadArgument);
  bad = s;
  bad.min = TexFilter(4);
  CHECK(status(caps, bad, v) == SamplerStatus::BadArgument);
  VivGcTextureView w = v;
  w.swizzle[1] = 6;
  CHECK(status(caps, s, w) == SamplerStatus::BadArgument);
  w = v;
  w.width = 0;
  CHECK(status(caps, s, w) == SamplerStatus::BadSize);
  w = v;
  w.width = 0x10000;
  CHECK(status(caps, s, w) == SamplerStatus::BadSize);
  w = v;
  w.depth = 2;
  CHECK(status(caps, s, w) == SamplerStatus::BadSize);   // a 2D view with depth
  w = v;
  w.level_count = 15;
  CHECK(status(caps, s, w) == SamplerStatus::BadLevels);
  w = v;
  w.first_level = 3;
  w.last_level = 2;
  CHECK(status(caps, s, w) == SamplerStatus::BadLevels);
  w = v;
  w.first_level = w.last_level = 4;
  CHECK(status(caps, s, w) == SamplerStatus::BadLevels);
  w = v;
  w.samples = 3;
  CHECK(status(caps, s, w) == SamplerStatus::BadArgument);
  w = v;
  w.format = kFormatCount;
  CHECK(status(caps, s, w) == SamplerStatus::BadFormat);
  // Tile status: TEXTURE_TILED_READ, level 0 only, compression with V4_COMPRESSION.
  w = v;
  w.ts = true;
  CHECK(status(caps, s, w) == SamplerStatus::BadArgument);
  const VivGc3dCaps tsr = core(0, {MesaFeature::SupertiledTexture, MesaFeature::TextureTiledRead});
  CHECK(status(tsr, s, w) == SamplerStatus::Done && o.ts && (o.config1 & reg::kTeSamplerConfig1_UseTs.mask()));
  w.first_level = 1;
  CHECK(status(tsr, s, w) == SamplerStatus::BadArgument);
  w.first_level = 0;
  w.ts_compressed = true;
  CHECK(status(tsr, s, w) == SamplerStatus::BadArgument);
  VivGc3dCaps v4 = tsr;
  v4.features.set(MesaFeature::V4Compression);
  w.ts_compression_format = 3;
  w.ts_clear_value = 0x1111222233334444ull;
  CHECK(status(v4, s, w) == SamplerStatus::Done);
  CHECK(o.ts_config == (reg::kTsSamplerConfig_Enable.mask() | reg::kTsSamplerConfig_Compression.mask() | reg::kTsSamplerConfig_CompressionFormat.place(3)));
  CHECK(o.ts_clear_value == 0x33334444 && o.ts_clear_value2 == 0x11112222 && o.ts_surface_base == w.level_address[0]);
  CHECK(sampler_status_name(SamplerStatus::BadLayout)[0] != 'u');
}

void test_emit_te_nte() {
  using namespace reg;
  const VivGc3dCaps caps = core(0, {MesaFeature::SupertiledTexture, MesaFeature::NonPowerOfTwo, MesaFeature::TextureTiledRead});
  VivGcSamplerState s;
  VivGcSamplerSlot slots[2];
  slots[0].slot = 3;
  slots[0].active = true;
  CHECK(compile_sampler_slot(caps, s, view_2d(64, 64, 4), &slots[0].words) == SamplerStatus::Done);
  slots[1].slot = 9;
  slots[1].active = false;
  {
    FakeVivGcStream st;
    VivGcCommandWriter w = st.writer();
    CHECK(emit_sampler_slots(w, caps, ArrayView<const VivGcSamplerSlot>(slots, 2)));
    CHECK(st.run(w));
    CHECK(state(st, kTeSamplerConfig0.at(3)) == slots[0].words.config0 && state(st, kTeSamplerSize.at(3)) == (64 | 64u << 16));
    CHECK(state(st, kTeSamplerLogSize.at(3)) == slots[0].words.log_size && state(st, kTeSamplerLodConfig.at(3)) == slots[0].words.lod_config);
    CHECK(state(st, kTeSampler3dConfig.at(3)) == slots[0].words.config_3d && state(st, kTeSamplerConfig1.at(3)) == slots[0].words.config1);
    CHECK(state(st, kTeSamplerLodAddr.at(3, 0)) == 0x20000000 && state(st, kTeSamplerLodAddr.at(3, 3)) == 0x20030000);
    CHECK(state(st, kTeSamplerLodAddr.at(3, 4)) == 0xDEADDEAD && state(st, kTeSamplerAstc0.at(3)) == 0xDEADDEAD);
    CHECK(state(st, kTeSamplerLinearStride.at(3, 0)) == 0 && state(st, kTsSamplerConfig.at(3)) == 0);   // TS off on a TILED_READ core
    CHECK(state(st, kTeSamplerConfig0.at(9)) == 0 && state(st, kTeSamplerSize.at(9)) == 0xDEADDEAD);
    CHECK(state(st, kNteSamplerConfig0.at(3)) == 0xDEADDEAD);
  }
  {
    // NTE (HALTI1): its own addresses, BASELOD, the LOD addresses in one burst, ASTC0 on TEXTURE_ASTC cores.
    const VivGc3dCaps nte = core(1, {MesaFeature::SupertiledTexture, MesaFeature::TextureAstc});
    VivGcSamplerSlot slot;
    slot.slot = 20;
    slot.active = true;
    VivGcSamplerState cmp;
    cmp.compare = true;
    cmp.compare_func = kTextureCompareFuncGequal;
    CHECK(compile_sampler_slot(nte, cmp, view_2d(128, 128, 3), &slot.words) == SamplerStatus::Done);
    FakeVivGcStream st;
    VivGcCommandWriter w = st.writer();
    CHECK(emit_sampler_slots(w, nte, ArrayView<const VivGcSamplerSlot>(&slot, 1)));
    CHECK(st.run(w));
    CHECK(state(st, kNteSamplerConfig0.at(20)) == slot.words.config0 && state(st, kNteSamplerBaselod.at(20)) == slot.words.baselod);
    CHECK(state(st, kNteSamplerAddrLod.at(20, 2)) == 0x20020000 && state(st, kNteSamplerAstc0.at(20)) == slot.words.astc0);
    CHECK(state(st, kNteSamplerLinearStride.at(20, 0)) == 0 && state(st, kTsSamplerConfig.at(0)) == 0xDEADDEAD);
    CHECK(sampler_slot_count(nte) == 32 && vertex_sampler_base(nte) == 16 && sampler_slot_count(caps) == 12 && vertex_sampler_base(caps) == 8);
  }
  {
    // TS states for a slot below 8.
    VivGc3dCaps tsr = caps;
    VivGcTextureView v = view_2d(64, 64, 1);
    v.ts = true;
    v.ts_address = 0x30000000;
    v.ts_clear_value = 0xAABBCCDD;
    VivGcSamplerSlot slot;
    slot.slot = 2;
    slot.active = true;
    CHECK(compile_sampler_slot(tsr, s, v, &slot.words) == SamplerStatus::Done);
    FakeVivGcStream st;
    VivGcCommandWriter w = st.writer();
    CHECK(emit_sampler_slots(w, tsr, ArrayView<const VivGcSamplerSlot>(&slot, 1)));
    CHECK(st.run(w));
    CHECK(state(st, kTsSamplerConfig.at(2)) == kTsSamplerConfig_Enable.mask() && state(st, kTsSamplerStatusBase.at(2)) == 0x30000000);
    CHECK(state(st, kTsSamplerClearValue.at(2)) == 0xAABBCCDD && state(st, kTsSamplerSurfaceBase.at(2)) == 0x20000000);
    slot.slot = 8;
    VivGcCommandWriter w2 = st.writer();
    CHECK(!emit_sampler_slots(w2, tsr, ArrayView<const VivGcSamplerSlot>(&slot, 1)) && w2.position() == 0);
  }
  // Refusals.
  FakeVivGcStream st;
  VivGcSamplerSlot slot = slots[0];
  slot.slot = 12;
  VivGcCommandWriter w1 = st.writer();
  CHECK(!emit_sampler_slots(w1, caps, ArrayView<const VivGcSamplerSlot>(&slot, 1)));
  VivGc3dCaps gc400 = caps;
  gc400.model = 0x400;
  slot.slot = 8;
  VivGcCommandWriter w2 = st.writer();
  CHECK(!emit_sampler_slots(w2, gc400, ArrayView<const VivGcSamplerSlot>(&slot, 1)));
  slot.slot = 7;
  VivGcCommandWriter w3 = st.writer();
  CHECK(emit_sampler_slots(w3, gc400, ArrayView<const VivGcSamplerSlot>(&slot, 1)));
  VivGcCommandWriter w4 = st.writer();
  CHECK(!emit_sampler_slots(w4, core(5, {}), ArrayView<const VivGcSamplerSlot>(&slot, 1)));
  slot.words.lod_count = 15;
  VivGcCommandWriter w5 = st.writer();
  CHECK(!emit_sampler_slots(w5, caps, ArrayView<const VivGcSamplerSlot>(&slot, 1)));
}

void test_descriptor() {
  using namespace reg;
  const VivGc3dCaps caps = core(5, {MesaFeature::SupertiledTexture, MesaFeature::NonPowerOfTwo, MesaFeature::LinearTextureSupport});
  VivGcSamplerState s;
  s.seamless_cube_map = true;
  s.border[0] = bits(1.0f);
  s.border[1] = bits(0.5f);
  s.border[2] = bits(-2.0f);
  s.border[3] = bits(1.0f);
  VivGcTextureView v = view_2d(256, 128, 9);
  v.first_level = 2;
  v.last_level = 6;
  v.target = TexTarget::Cube;
  v.signed_int_bits = 16;
  uint32_t d[kDescriptorWords];
  CHECK(build_descriptor(caps, s, v, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done);
  CHECK(d[0] == 0x20000000 && d[8] == 0x20080000 && d[9] == 0);
  CHECK(d[texdesc::kConfig0 / 4] == (kTeSamplerConfig0_Format.place(0x7) | kTeSamplerConfig0_Type.place(kTextureTypeCubeMap)));
  CHECK(d[texdesc::kSize / 4] == (256 | 128u << 16) && d[texdesc::kLinearStride / 4] == 1024);
  CHECK((d[texdesc::kConfig1 / 4] & kTeSamplerConfig1_SeamlessCubeMap.mask()) && kTeSamplerConfig1_Halign.take(d[texdesc::kConfig1 / 4]) == 2);
  CHECK(d[texdesc::kConfig2 / 4] == (0x00030000 | kTeSamplerConfig2SignedInt16) && d[texdesc::kConfig3 / 4] == 0);
  CHECK(d[texdesc::kBaselod / 4] == (2 | 6u << 8));
  CHECK(d[texdesc::kLogSizeExt / 4] == (2048 | 1792u << 16) && d[texdesc::kLogSize / 4] == (256 | 224u << 10));
  CHECK(d[texdesc::kVolume / 4] == 0 && d[texdesc::k3dConfig / 4] == 1 && d[texdesc::kSlice / 4] == 256 * 128 * 4);
  CHECK(d[texdesc::kBorderColor / 4] == 0xFFFF8000 && d[texdesc::kBorderColorR / 4] == bits(1.0f) && d[texdesc::kBorderColorB / 4] == bits(-2.0f));
  CHECK(d[texdesc::kAstc0 / 4] == (0xCu << 8 | 0xCu << 16 | 0xCu << 24) && d[63] == 0);
  // MSAA 4x doubles both sizes; a depth view keeps the border depth in red.
  VivGcTextureView m = view_2d(64, 32, 1);
  m.samples = 4;
  m.depth_format = true;
  m.depth16 = true;
  m.format = kFormatZ16Unorm;
  s.border[0] = bits(0.5f);
  CHECK(build_descriptor(caps, s, m, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done);
  CHECK(d[texdesc::kSize / 4] == (128 | 64u << 16) && d[texdesc::kConfig3 / 4] == kTeSamplerConfig3Msaa);
  CHECK(d[texdesc::kBorderColor / 4] == 0x01000000 && d[texdesc::kBorderColorR / 4] == 32768 && d[texdesc::kBorderColorG / 4] == 0);
  m.depth16 = false;
  s.border[0] = bits(1.0f);
  CHECK(build_descriptor(caps, s, m, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done && d[texdesc::kBorderColorR / 4] == 0xFFFFFF);
  // 2D array: layers in 3D_CONFIG.DEPTH and VOLUME is log2(1); 3D: VOLUME = log2(depth) in 8.8; 1D is TYPE 1D here.
  VivGcTextureView a = view_2d(64, 64, 1);
  a.target = TexTarget::Tex3D;
  a.depth = 16;
  CHECK(build_descriptor(caps, s, a, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done && d[texdesc::kVolume / 4] == 1024 &&
        d[texdesc::k3dConfig / 4] == 16);
  a.target = TexTarget::Tex1D;
  a.depth = 1;
  CHECK(build_descriptor(caps, s, a, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done &&
        kTeSamplerConfig0_Type.take(d[texdesc::kConfig0 / 4]) == kTextureType1d);
  // Linear: LINEAR addressing; 16 levels fit the descriptor.
  VivGcTextureView l = view_2d(32768, 2, 16, Tiling::Linear);
  CHECK(build_descriptor(caps, s, l, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done &&
        kTeSamplerConfig0_AddressingMode.take(d[texdesc::kConfig0 / 4]) == kTextureAddressingModeLinear && d[15] == 0x200F0000);
  // Refusals.
  CHECK(build_descriptor(caps, s, v, ArrayView<uint32_t>(d, kDescriptorWords - 1)) == SamplerStatus::BadArgument);
  CHECK(build_descriptor(core(4, {MesaFeature::SupertiledTexture}), s, v, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::BadArgument);
  VivGcTextureView big = view_2d(40000, 64, 1);
  big.samples = 2;
  CHECK(build_descriptor(caps, s, big, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::BadSize);
  big = view_2d(64, 64, 17);
  CHECK(build_descriptor(caps, s, big, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::BadLevels);
}

void test_descriptor_slots() {
  using namespace reg;
  const VivGc3dCaps caps = core(5, {MesaFeature::SupertiledTexture, MesaFeature::Cache128b256bperline});
  VivGcDescriptorSlot slots[2];
  slots[0].slot = 0;
  slots[0].descriptor_address = 0x40000000;
  slots[0].sampler.min = TexFilter::Linear;
  slots[0].sampler.mag = TexFilter::Nearest;
  slots[0].sampler.max_lod = 0;
  slots[0].sampler.lod_bias = bits(-1.5f);
  slots[0].sampler.max_anisotropy = 16;
  slots[0].view = view_2d(64, 64, 1);
  slots[0].view.srgb = true;
  slots[0].view.ts = true;
  slots[0].view.ts_compressed = true;
  slots[1].slot = 33;
  slots[1].descriptor_address = 0x40000100;
  slots[1].sampler.mip = TexFilter::Linear;
  slots[1].sampler.min_lod = bits(-20.0f);
  slots[1].sampler.compare = true;
  slots[1].sampler.compare_func = kTextureCompareFuncNever;
  slots[1].view = view_2d(64, 64, 4);
  slots[1].view.stencil = true;
  slots[1].view.ts_mode = TsMode::Mode256B;
  slots[1].view.pure_integer = true;
  FakeVivGcStream st;
  VivGcCommandWriter w = st.writer();
  CHECK(emit_descriptor_slots(w, caps, ArrayView<const VivGcDescriptorSlot>(slots, 2)));
  CHECK(st.run(w));
  CHECK(state(st, kNteDescriptorAddr.at(0)) == 0x40000000 && state(st, kNteDescriptorAddr.at(33)) == 0x40000100);
  CHECK(state(st, kNteDescriptorTxCtrl.at(0)) == (kNteDescriptorTxCtrl_TsEnable.mask() | kNteDescriptorTxCtrl_Compression.mask() |
                                                  kNteDescriptorTxCtrl_128bTile.mask()));
  CHECK(state(st, kNteDescriptorTxCtrl.at(33)) == (kNteDescriptorTxCtrl_TsMode.mask() | kNteDescriptorTxCtrl_TsIndex.place(33)));
  const uint32_t c0 = state(st, kNteDescriptorSampCtrl0.at(0));
  CHECK(kNteDescriptorSampCtrl0_Min.take(c0) == 2 && kNteDescriptorSampCtrl0_Mag.take(c0) == 1 && (c0 & kNteDescriptorSampCtrl0_Unk21.mask()));
  CHECK(state(st, kNteDescriptorSampCtrl1.at(0)) == (kNteDescriptorSampCtrl1_Unk1.mask() | kNteDescriptorSampCtrl1_Srgb.mask()));
  CHECK(state(st, kNteDescriptorSampLodMinmax.at(0)) == 4);                       // MAX at least 4 when the filters differ, MIN 0
  CHECK(state(st, kNteDescriptorSampLodBias.at(0)) == (0xFE80 | kNteDescriptorSampLodBias_Enable.mask()));
  CHECK(state(st, kNteDescriptorSampAnisotropy.at(0)) == 1024);
  const uint32_t c1 = state(st, kNteDescriptorSampCtrl0.at(33));
  CHECK((c1 & kNteDescriptorSampCtrl0_CompareEnable.mask()) && kNteDescriptorSampCtrl0_CompareFunc.take(c1) == 7);
  CHECK(kNteDescriptorSampCtrl0_DepthStencilMode.take(c1) == 1 && kNteDescriptorSampCtrl0_Mip.take(c1) == 1);   // stencil: no linear mip
  CHECK((c1 & kNteDescriptorSampCtrl0_IntFilter.mask()) != 0);
  CHECK(state(st, kNteDescriptorSampLodMinmax.at(33)) == (kNteDescriptorSampLodMinmax_Max.place(0x0FFF) | kNteDescriptorSampLodMinmax_Min.place(0xF000)));
  CHECK(state(st, kNteDescriptorSampAnisotropy.at(33)) == 0 && state(st, kNteDescriptorSampLodBias.at(33)) == 0);
  // The invalidations come last, one per slot.
  int inv = st.find(kNteDescriptorInvalidate);
  CHECK(inv > st.find(kNteDescriptorSampAnisotropy.at(33)));
  CHECK(st.fe.writes[inv].second == kNteDescriptorInvalidate_Unk29.mask());
  CHECK(st.fe.writes[st.find(kNteDescriptorInvalidate, inv + 1)].second == (kNteDescriptorInvalidate_Unk29.mask() | 33));
  // Refusals.
  auto refused = [&](const VivGc3dCaps& c, const VivGcDescriptorSlot& slot) {
    VivGcCommandWriter wr = st.writer();
    return !emit_descriptor_slots(wr, c, ArrayView<const VivGcDescriptorSlot>(&slot, 1)) && wr.position() == 0;
  };
  VivGcDescriptorSlot bad = slots[0];
  bad.descriptor_address = 0x40000020;
  CHECK(refused(caps, bad));
  bad = slots[0];
  bad.slot = 128;
  CHECK(refused(caps, bad));
  bad = slots[1];
  CHECK(refused(core(5, {}), bad));   // 256B without CACHE128B256BPERLINE
  CHECK(refused(core(4, {}), slots[0]));
  bad = slots[0];
  bad.sampler.max_anisotropy = 0;
  CHECK(refused(caps, bad));
  // Sampler bases.
  FakeVivGcStream b;
  VivGcCommandWriter wb = b.writer();
  CHECK(emit_sampler_bases(wb, caps, 16));
  CHECK(b.run(wb) && state(b, kPsSamplerBase) == 0 && state(b, kVsSamplerBase) == 0x20);
  VivGc3dCaps unified = caps;
  unified.unified_samplers = true;
  FakeVivGcStream u;
  VivGcCommandWriter wu = u.writer();
  CHECK(emit_sampler_bases(wu, unified, 12));
  CHECK(u.run(wu) && state(u, kVsSamplerBase) == 12);
  VivGcCommandWriter wx = u.writer();
  CHECK(!emit_sampler_bases(wx, unified, 33));
}

// Random views and samplers: either refused, or compiled with fields that agree with the view.
void test_random() {
  uint64_t seed = 0xD1B54A32D192ED03ull;
  auto next = [&seed]() {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  };
  const Tiling tilings[] = {Tiling::Linear, Tiling::Tiled, Tiling::SuperTiled, Tiling::SplitTiled, Tiling::SplitSuperTiled};
  uint32_t done = 0;
  for (uint32_t i = 0; i < 20000; ++i) {
    VivGc3dCaps caps = core(static_cast<int8_t>(next() % 6), {});
    caps.features.words[0] = next();
    caps.features.words[1] = next();
    VivGcSamplerState s;
    s.wrap_s = TexWrap(next() % 4);
    s.min = TexFilter(next() % 5);
    s.mag = TexFilter(next() % 4);
    s.mip = TexFilter(next() % 4);
    s.max_anisotropy = static_cast<uint32_t>(next() % 18);
    s.lod_bias = static_cast<uint32_t>(next());
    s.min_lod = static_cast<uint32_t>(next());
    s.max_lod = static_cast<uint32_t>(next());
    s.compare = next() % 2;
    s.compare_func = static_cast<uint32_t>(next() % 9);
    VivGcTextureView v;
    v.format = static_cast<uint32_t>(next() % (kFormatCount + 2));
    v.target = TexTarget(next() % 6);
    v.width = static_cast<uint32_t>(next() % 0x11000);
    v.height = static_cast<uint32_t>(next() % 0x11000);
    v.depth = static_cast<uint32_t>(next() % 40);
    v.level_count = static_cast<uint32_t>(next() % 18);
    v.first_level = static_cast<uint32_t>(next() % 18);
    v.last_level = static_cast<uint32_t>(next() % 18);
    v.tiling = tilings[next() % 5];
    v.halign = Halign(next() % 5);
    v.samples = static_cast<uint32_t>(next() % 5);
    v.ts = next() % 4 == 0;
    v.ts_compressed = next() % 2;
    v.ts_compression_format = static_cast<uint32_t>(next() % 17);
    VivGcSamplerWords o;
    if (compile_sampler_slot(caps, s, v, &o) == SamplerStatus::Done) {
      ++done;
      CHECK(reg::kTeSamplerSize_Width.take(o.size) == v.width && reg::kTeSamplerLogSize_Width.take(o.log_size) == log2_fixed(v.width, 5));
      CHECK(reg::kTeSamplerLodConfig_Min.take(o.lod_config) <= reg::kTeSamplerLodConfig_Max.take(o.lod_config));
      CHECK(reg::kTeSamplerLodConfig_Max.take(o.lod_config) <= 32 * 13 || reg::kTeSamplerLodConfig_Max.take(o.lod_config) == 1);
      CHECK(o.lod_count == v.level_count && o.lod_count <= kTeMaxLevels);
    }
    uint32_t d[kDescriptorWords];
    if (build_descriptor(caps, s, v, ArrayView<uint32_t>(d, kDescriptorWords)) == SamplerStatus::Done) {
      CHECK(v.level_count <= kDescriptorLevels && caps.halti_at_least(5));
    }
  }
  CHECK(done > 0);
}

}  // namespace

int main() {
  test_fixed_point();
  test_slot_rules();
  test_slot_refusals();
  test_emit_te_nte();
  test_descriptor();
  test_descriptor_slots();
  test_random();
  if (g_failed == 0) printf("VivGcSamplerTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
