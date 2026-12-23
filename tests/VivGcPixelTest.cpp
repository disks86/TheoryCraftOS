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

// The pixel engine states (GCSeries.md section 11, VivGcPixel.hpp) through the front-end model: colour target 0 with FORMAT and
// FORMAT_EXT codes, OVERWRITE and SUPER_TILED(_NEW), per-pipe addresses with and without SINGLE_BUFFER, PE_COLOR_ADDR on old cores and GC880,
// render targets 1-7 in the 4- and 8-target states, the dummy target, the RGBA16 integer substitution, depth formats and normalisation,
// stencil, alpha test, blending (legacy and HALTI5 per target), PE_LOGIC_OP's fields, the MSAA tables, and every refusal.
#include <stdint.h>
#include <stdio.h>
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPixel.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

VivGc3dCaps core(int8_t halti, uint32_t pipes = 1) {
  VivGc3dCaps c;
  c.halti = halti;
  c.model = halti >= 0 ? 0x2000 : 0x800;
  c.pixel_pipes = pipes;
  if (halti >= 2) c.features.set(MesaFeature::Halti2);
  if (halti >= 5) c.features.set(MesaFeature::Halti5);
  return c;
}

VivGcSurfaceDesc surface(uint32_t format, Tiling tiling, uint32_t address, uint32_t bpp = 4) {
  VivGcSurfaceDesc s;
  s.format = format;
  s.tiling = tiling;
  s.address = address;
  s.stride = 256 * bpp;
  s.padded_width = 256;
  s.padded_height = 128;
  s.bpp = bpp;
  return s;
}

void test_color_target_0() {
  VivGcColorTarget t{surface(kFormatB8g8r8a8Unorm, Tiling::SuperTiled, 0x100000), 0xF, false, false};
  VivGcPixelState st;
  st.colors = ArrayView<const VivGcColorTarget>(&t, 1);
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(0), st) && s.run(w));
    const uint32_t code = kFormats[kFormatB8g8r8a8Unorm].pe.code;
    CHECK(s.fe.state[reg::kPeColorFormat] == (code | (0xFu << 8) | (1u << 16) | (1u << 20)));
    CHECK(s.fe.state[reg::kPeColorStride] == 1024 && s.fe.state[reg::kPePipeColorAddr.at(0)] == 0x100000);
    CHECK(s.fe.state.count(reg::kPePipeColorAddr.at(1)) == 0 && s.fe.state.count(reg::kPeColorAddr) == 0);
    // No depth: mode NONE, stride 0, hierarchical Z off; no dither; PE_LOGIC_OP = COPY | base (super-tiled, no SINGLE_BUFFER).
    CHECK((s.fe.state[reg::kPeDepthConfig] & 3) == 0 && s.fe.state[reg::kPeDepthStride] == 0 && s.fe.state[reg::kPeHdepthControl] == 0);
    CHECK(s.fe.state[reg::kPeDither.at(0)] == 0xFFFFFFFF && s.fe.state[reg::kPeDither.at(1)] == 0xFFFFFFFF);
    CHECK(s.fe.state[reg::kPeLogicOp] == (0x000E4000u | 0xCu));
  }
  {
    // Blending reads the destination: no OVERWRITE; nor with MSAA; a compressed target without V4 compression neither.
    VivGcColorTarget blended = t;
    blended.blend_reads_destination = true;
    VivGcPixelState b = st;
    b.colors = ArrayView<const VivGcColorTarget>(&blended, 1);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(0), b) && s.run(w) && (s.fe.state[reg::kPeColorFormat] & (1u << 16)) == 0);
    VivGcColorTarget compressed = t;
    compressed.compressed = true;
    b.colors = ArrayView<const VivGcColorTarget>(&compressed, 1);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_pixel_state(w2, core(0), b) && s2.run(w2) && (s2.fe.state[reg::kPeColorFormat] & (1u << 16)) == 0);
    VivGc3dCaps v4 = core(0);
    v4.features.set(MesaFeature::V4Compression);
    FakeVivGcStream s3;
    VivGcCommandWriter w3 = s3.writer();
    CHECK(emit_pixel_state(w3, v4, b) && s3.run(w3) && (s3.fe.state[reg::kPeColorFormat] & (1u << 16)) != 0);
  }
  {
    // A FORMAT_EXT code (R16_FLOAT, 0x11) with FORMAT_MASK; SUPER_TILED_NEW on CACHE128B256BPERLINE cores.
    VivGcColorTarget half{surface(kFormatR16Float, Tiling::SuperTiled, 0x100000, 2), 0x1, false, false};
    VivGcPixelState h;
    h.colors = ArrayView<const VivGcColorTarget>(&half, 1);
    VivGc3dCaps c = core(2);
    c.features.set(MesaFeature::Cache128b256bperline);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, c, h) && s.run(w));
    CHECK(s.fe.state[reg::kPeColorFormat] == ((0x11u << 24) | (1u << 4) | (1u << 8) | (1u << 13) | (1u << 16) | (1u << 20)));
    // R16_FLOAT needs HALTI2: refused on HALTI0.
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_pixel_state(w2, core(0), h));
  }
  {
    // Two pipes without SINGLE_BUFFER: a split layout, pipe 1 at base + layer / 2; with SINGLE_BUFFER both at the base.
    VivGcColorTarget split{surface(kFormatB8g8r8a8Unorm, Tiling::SplitSuperTiled, 0x200000), 0xF, false, false};
    VivGcPixelState p;
    p.colors = ArrayView<const VivGcColorTarget>(&split, 1);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(1, 2), p) && s.run(w));
    CHECK(s.fe.state[reg::kPePipeColorAddr.at(0)] == 0x200000 && s.fe.state[reg::kPePipeColorAddr.at(1)] == 0x200000 + 1024 * 128 / 2);
    VivGc3dCaps single = core(1, 2);
    single.features.set(MesaFeature::SingleBuffer);
    VivGcColorTarget st_t{surface(kFormatB8g8r8a8Unorm, Tiling::SuperTiled, 0x200000), 0xF, false, false};
    p.colors = ArrayView<const VivGcColorTarget>(&st_t, 1);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_pixel_state(w2, single, p) && s2.run(w2));
    CHECK(s2.fe.state[reg::kPePipeColorAddr.at(1)] == 0x200000 && ((s2.fe.state[reg::kPeLogicOp] >> 8) & 3) == 2);
    // The unsplit super-tiled layout on a split-pipe core, and a split layout with SINGLE_BUFFER, are refused.
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_pixel_state(w3, core(1, 2), p));
    p.colors = ArrayView<const VivGcColorTarget>(&split, 1);
    VivGcCommandWriter w4 = s.writer();
    CHECK(!emit_pixel_state(w4, single, p));
  }
  {
    // Pre-HALTI cores and GC880: PE_COLOR_ADDR / PE_DEPTH_ADDR.
    VivGcSurfaceDesc z = surface(kFormatZ16Unorm, Tiling::Tiled, 0x300000, 2);
    VivGcPixelState o = st;
    VivGcColorTarget tiled{surface(kFormatB8g8r8a8Unorm, Tiling::Tiled, 0x100000), 0xF, false, false};
    o.colors = ArrayView<const VivGcColorTarget>(&tiled, 1);
    o.depth = &z;
    for (VivGc3dCaps c : {core(-1), core(1)}) {
      if (c.halti == 1) c.model = kModelGc880;
      FakeVivGcStream s;
      VivGcCommandWriter w = s.writer();
      CHECK(emit_pixel_state(w, c, o) && s.run(w));
      CHECK(s.fe.state[reg::kPeColorAddr] == 0x100000 && s.fe.state[reg::kPeDepthAddr] == 0x300000);
      CHECK(s.fe.state.count(reg::kPePipeColorAddr.at(0)) == 0);
    }
  }
}

void test_no_color_and_extra_targets() {
  {
    VivGcPixelState st;
    st.dummy_address = 0xDD000;
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(1, 2), st) && s.run(w));
    CHECK(s.fe.state[reg::kPeColorFormat] == (1u << 16) && s.fe.state[reg::kPeColorStride] == 0);
    CHECK(s.fe.state[reg::kPePipeColorAddr.at(0)] == 0xDD000 && s.fe.state[reg::kPePipeColorAddr.at(1)] == 0xDD000);
    VivGcPixelState none;
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_pixel_state(w2, core(1), none));   // no dummy address
  }
  {
    // Three targets on HALTI0 (4-target states, index rt - 1), sRGB on target 2.
    VivGcColorTarget t[3] = {{surface(kFormatB8g8r8a8Unorm, Tiling::Tiled, 0x100000), 0xF, false, false},
                             {surface(kFormatB5g6r5Unorm, Tiling::Tiled, 0x200000, 2), 0xF, false, false},
                             {surface(kFormatB8g8r8a8Unorm, Tiling::SuperTiled, 0x300000), 0xF, false, false}};
    t[2].surface.srgb = true;
    VivGcPixelState st;
    st.colors = ArrayView<const VivGcColorTarget>(t);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(0), st) && s.run(w));
    CHECK(s.fe.state[reg::kPeRtAddr4Pipe.at(0, 0)] == 0x200000 && s.fe.state[reg::kPeRtAddr4Pipe.at(1, 0)] == 0x300000);
    CHECK(s.fe.state[reg::kPeRtConfig4.at(0)] == (512u | (uint32_t(kFormats[kFormatB5g6r5Unorm].pe.code) << 20)));
    CHECK(s.fe.state[reg::kPeRtConfig4.at(1)] == (1024u | (uint32_t(kFormats[kFormatB8g8r8a8Unorm].pe.code) << 20) | (1u << 28) | (1u << 30)));
    // A write mask on target 1 needs HALTI5; five targets need HALTI2; blend states must agree before HALTI5.
    VivGcColorTarget masked[2] = {t[0], t[1]};
    masked[1].write_mask = 0x7;
    st.colors = ArrayView<const VivGcColorTarget>(masked);
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_pixel_state(w2, core(2), st));
    VivGcColorTarget five[5] = {t[0], t[0], t[0], t[0], t[0]};
    st.colors = ArrayView<const VivGcColorTarget>(five);
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_pixel_state(w3, core(1), st));
    VivGcCommandWriter w4 = s.writer();
    CHECK(emit_pixel_state(w4, core(2), st));
    st.colors = ArrayView<const VivGcColorTarget>(t, 2);
    st.blend[1].enable = true;
    VivGcCommandWriter w5 = s.writer();
    CHECK(!emit_pixel_state(w5, core(1), st));
  }
  {
    // HALTI5: 8-target states and per-target colour mask and blend.
    VivGcColorTarget t[2] = {{surface(kFormatB8g8r8a8Unorm, Tiling::Tiled, 0x100000), 0xF, false, false},
                             {surface(kFormatB8g8r8a8Unorm, Tiling::Tiled, 0x200000), 0x3, true, false}};
    VivGcPixelState st;
    st.colors = ArrayView<const VivGcColorTarget>(t);
    st.blend[1] = {true, uint8_t(reg::kBlendFuncSrcAlpha), uint8_t(reg::kBlendFuncOneMinusSrcAlpha), uint8_t(reg::kBlendEqAdd),
                   uint8_t(reg::kBlendFuncOne), uint8_t(reg::kBlendFuncZero), uint8_t(reg::kBlendEqAdd)};
    st.blend_color = {1, 2, 3, 4, 0x3C00, 0x3800, 0x3400, 0x3000};
    st.zsa.alpha_test = true;
    st.zsa.alpha_func = CompareFunc::Less;
    st.zsa.alpha_ref = 0xFF;
    st.zsa.alpha_ref_half = 0x3C00;
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(5), st) && s.run(w));
    CHECK(s.fe.state[reg::kPeRtAddr8Pipe.at(0, 0)] == 0x200000 && s.fe.state.count(reg::kPeRtConfig8.at(0)) == 1);
    CHECK(s.fe.state[reg::kPeHalti5RtColormask.at(0)] == (0x3u << 4));
    CHECK(s.fe.state[reg::kPeHalti5RtAlphaOp.at(0)] == (1u | (1u << 4) | (0x3C00u << 16)));
    CHECK(s.fe.state[reg::kPeAlphaOp] == (1u | (1u << 4) | (0xFFu << 8)));
    CHECK(s.fe.state[reg::kPeHalti5RtAlphaConfig.at(0)] == (1u | (4u << 4) | (5u << 8) | (1u << 16) | (1u << 20)));
    CHECK(s.fe.state[reg::kPeAlphaConfig] == (1u << 4 | 1u << 20));
    CHECK(s.fe.state[reg::kPeAlphaBlendColor] == (3u | (2u << 8) | (1u << 16) | (4u << 24)));
    CHECK(s.fe.state[reg::kPeAlphaColorExt0] == (0x3400u | (0x3800u << 16)) && s.fe.state[reg::kPeAlphaColorExt1] == (0x3C00u | (0x3000u << 16)));
    CHECK(s.fe.state[reg::kPeHalti5RtAlphaColorExt0.at(0)] == s.fe.state[reg::kPeAlphaColorExt0]);
  }
  {
    // RGBA16 integer: rendered as R32G32_UINT without PE_RGBA16I_FIX.
    VivGcColorTarget t{surface(kFormatR16g16b16a16Uint, Tiling::Tiled, 0x100000, 8), 0xF, false, false};
    VivGcPixelState st;
    st.colors = ArrayView<const VivGcColorTarget>(&t, 1);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(2), st) && s.run(w));
    CHECK((s.fe.state[reg::kPeColorFormat] >> 24 & 0x7F) == kFormats[kFormatR32g32Uint].pe.code);
    VivGc3dCaps fixed = core(2);
    fixed.features.set(MesaFeature::PeRgba16iFix);
    CHECK(pe_format(fixed, kFormatR16g16b16a16Uint).value() == kFormats[kFormatR16g16b16a16Uint].pe.code);
    CHECK(!pe_format(core(2), kFormatCount).has_value());
  }
}

void test_depth_stencil() {
  VivGcColorTarget t{surface(kFormatB8g8r8a8Unorm, Tiling::SuperTiled, 0x100000), 0xF, false, false};
  VivGcSurfaceDesc z = surface(kFormatS8UintZ24Unorm, Tiling::SuperTiled, 0x400000);
  VivGcPixelState st;
  st.colors = ArrayView<const VivGcColorTarget>(&t, 1);
  st.depth = &z;
  st.zsa.depth_test = true;
  st.zsa.depth_write = true;
  st.zsa.depth_func = CompareFunc::LessEqual;
  st.zsa.stencil = true;
  st.zsa.two_sided = true;
  st.zsa.front = {CompareFunc::Equal, uint8_t(reg::kStencilOpKeep), uint8_t(reg::kStencilOpZero), uint8_t(reg::kStencilOpReplace), 0x12, 0xF0, 0x0F};
  st.zsa.back = {CompareFunc::Greater, uint8_t(reg::kStencilOpIncr), uint8_t(reg::kStencilOpDecr), uint8_t(reg::kStencilOpInvert), 0x34, 0xAA, 0x55};
  st.zsa.alpha_test = true;
  st.zsa.alpha_func = CompareFunc::Greater;
  st.zsa.alpha_ref = 0x80;
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, core(1, 2), st) == false);   // super-tiled on a split-pipe core is refused
    VivGc3dCaps c = core(1);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_pixel_state(w2, c, st) && s2.run(w2));
    CHECK(s2.fe.state[reg::kPeDepthConfig] == (1u | (1u << 4) | (3u << 8) | (1u << 12) | (1u << 16) | (1u << 18) | (1u << 26)));
    CHECK(s2.fe.state[reg::kPeDepthNormalize] == 0x4B7FFFFF && s2.fe.state[reg::kPeDepthStride] == 1024);
    CHECK(s2.fe.state[reg::kPePipeDepthAddr.at(0)] == 0x400000);
    CHECK(s2.fe.state[reg::kPeStencilOp] == (2u | (2u << 4) | (0u << 8) | (1u << 12) | (4u << 16) | (5u << 20) | (3u << 24) | (4u << 28)));
    CHECK(s2.fe.state[reg::kPeStencilConfig] == (2u | (0x12u << 8) | (0xF0u << 16) | (0x0Fu << 24)));
    CHECK(s2.fe.state[reg::kPeStencilConfigExt] == 0x34 && s2.fe.state[reg::kPeStencilConfigExt2] == (0xAAu | (0x55u << 8)));
    CHECK(s2.fe.state[reg::kPeAlphaOp] == (1u | (4u << 4) | (0x80u << 8)));
    // NO_EARLY_Z cores never get EARLY_Z; Z16: D16 and 65535.0.
    c.features.set(MesaFeature::NoEarlyZ);
    VivGcSurfaceDesc z16 = surface(kFormatZ16Unorm, Tiling::SuperTiled, 0x400000, 2);
    VivGcPixelState st16 = st;
    st16.depth = &z16;
    FakeVivGcStream s3;
    VivGcCommandWriter w3 = s3.writer();
    CHECK(emit_pixel_state(w3, c, st16) && s3.run(w3));
    CHECK((s3.fe.state[reg::kPeDepthConfig] & ((1u << 16) | (1u << 4))) == 0 && s3.fe.state[reg::kPeDepthNormalize] == 0x477FFF00);
  }
  {
    // Stencil-only S8 (with S8): PE_LOGIC_OP.UNK20 = 1, and SINGLE_BUFFER 3 on SINGLE_BUFFER cores.
    VivGc3dCaps c = core(5);
    c.features.set(MesaFeature::S8);
    c.features.set(MesaFeature::SingleBuffer);
    VivGcSurfaceDesc s8 = surface(kFormatS8Uint, Tiling::SuperTiled, 0x500000, 1);
    VivGcPixelState o = st;
    o.depth = &s8;
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, c, o) && s.run(w));
    CHECK(((s.fe.state[reg::kPeLogicOp] >> 20) & 3) == 1 && ((s.fe.state[reg::kPeLogicOp] >> 8) & 3) == 3);
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_pixel_state(w2, core(5), o));   // S8 without the feature
  }
}

void test_logic_op_and_msaa() {
  VivGcColorTarget lin{surface(kFormatB8g8r8a8Unorm, Tiling::Linear, 0x100000), 0xF, false, false};
  VivGcPixelState st;
  st.colors = ArrayView<const VivGcColorTarget>(&lin, 1);
  st.logic_op = true;
  st.rop = uint8_t(reg::kLogicOpXor);
  VivGc3dCaps c = core(2);
  c.features.set(MesaFeature::LogicOp);
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, c, st) && s.run(w));
    CHECK(s.fe.state[reg::kPeLogicOp] == (0x000E4000u | 6u | (1u << 8)));
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_pixel_state(w2, core(2), st));   // no LOGIC_OP
  }
  {
    // 4x MSAA on a SMALL_MSAA core: UNK24 = 5; targets of another sample count are refused; MSAA needs the feature.
    VivGcColorTarget ms{surface(kFormatB8g8r8a8Unorm, Tiling::Tiled, 0x100000), 0xF, false, false};
    ms.surface.samples = 4;
    VivGcPixelState m;
    m.colors = ArrayView<const VivGcColorTarget>(&ms, 1);
    m.samples = 4;
    VivGc3dCaps mc = core(2);
    mc.features.set(MesaFeature::Msaa);
    mc.features.set(MesaFeature::SmallMsaa);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_pixel_state(w, mc, m) && s.run(w));
    CHECK(((s.fe.state[reg::kPeLogicOp] >> 24) & 7) == 5 && (s.fe.state[reg::kPeColorFormat] & (1u << 16)) == 0);
    m.samples = 2;
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_pixel_state(w2, mc, m));
    m.samples = 4;
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_pixel_state(w3, core(2), m));
  }
  {
    VivGc3dCaps mc = core(2);
    mc.features.set(MesaFeature::Msaa);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_msaa(w, mc, 4) && s.run(w));
    CHECK(s.fe.state[reg::kGlMultiSampleConfig] == (2u | (0xFu << 4)) && s.fe.state[reg::kRaMultisampleUnk00e04] == 0);
    CHECK(s.fe.state[reg::kRaMultisampleUnk00e10.at(0)] == 0xEAA26E26 && s.fe.state[reg::kRaMultisampleUnk00e10.at(2)] == 0xAAA22A22);
    CHECK(s.fe.state[reg::kRaMultisampleUnk00e10.at(3)] == 0);
    CHECK(s.fe.state[reg::kRaCentroidTable.at(0)] == 0x4A6E2688 && s.fe.state[reg::kRaCentroidTable.at(11)] == 0x668888A6);
    CHECK(s.fe.state[reg::kRaCentroidTable.at(12)] == 0);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_msaa(w2, mc, 2) && s2.run(w2));
    CHECK(s2.fe.state[reg::kGlMultiSampleConfig] == 1 && s2.fe.state[reg::kRaMultisampleUnk00e10.at(0)] == 0xAA22);
    CHECK(s2.fe.state[reg::kRaMultisampleUnk00e10.at(1)] == 0 && s2.fe.state[reg::kRaCentroidTable.at(3)] == 0x33888800);
    CHECK(s2.fe.state[reg::kRaCentroidTable.at(4)] == 0);
    FakeVivGcStream s3;
    VivGcCommandWriter w3 = s3.writer();
    CHECK(emit_msaa(w3, core(2), 1) && s3.run(w3) && s3.fe.state[reg::kGlMultiSampleConfig] == 0);
    VivGcCommandWriter w4 = s3.writer();
    CHECK(!emit_msaa(w4, core(2), 4) && !emit_msaa(w4, mc, 3));
  }
}

}  // namespace

int main() {
  test_color_target_0();
  test_no_color_and_extra_targets();
  test_depth_stencil();
  test_logic_op_and_msaa();
  if (g_failed) {
    printf("VivGcPixelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcPixelTest: all passed\n");
  return 0;
}
