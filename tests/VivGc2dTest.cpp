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

// The 2D drawing engine (GCSeries.md section 13, VivGc2d.hpp): streams run through the front-end model on the 2D pipe, then replayed into
// the 2D engine model (FakeVivGc2d.hpp), which clears, fills and blits on a byte array. The clear is checked state by state against the
// document's sequence; the other operations by their pixels and their state words; every refusal; the MMUv1 validator accepts the streams
// with relocations at the address states; a full writer; and random requests that must never let the engine touch memory outside the
// destination surface.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVivGc2d.hpp"
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc2d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace hardware::viv_gc::reg2d;
using drivertest::FakeVivGc2d;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMem = FakeVivGc2d::kBase;

VivGc2dCaps pe10() {
  VivGc2dCaps c;
  c.pipe_2d = true;
  return c;
}
VivGc2dCaps pe20() {
  VivGc2dCaps c = pe10();
  c.pe20 = true;
  c.a8_target = true;
  c.tiling = true;
  c.dither = true;
  c.mirror_extension = true;
  return c;
}

VivGc2dSurface surface(uint32_t address, uint32_t width, uint32_t height, uint32_t format = kDeFormat_A8r8g8b8, uint32_t bpp = 4) {
  VivGc2dSurface s;
  s.address = address;
  s.width = width;
  s.height = height;
  s.stride = width * bpp;
  s.format = format;
  return s;
}

uint32_t state(const FakeVivGcStream& s, uint32_t offset) {
  auto it = s.fe.state.find(offset);
  return it == s.fe.state.end() ? 0xDEADDEAD : it->second;
}
uint32_t count_writes(const FakeVivGcStream& s, uint32_t offset) {
  uint32_t n = 0;
  for (const auto& w : s.fe.writes) n += w.first == offset;
  return n;
}

// A stream on the 2D pipe: GL_PIPE_SELECT = 2D first (the kernel's exec_state switch), then what `build` writes.
template <typename Build>
bool run_2d(FakeVivGcStream& stream, FakeVivGc2d& engine, Build build) {
  VivGcCommandWriter w = stream.writer();
  w.load_state(reg::kGlPipeSelect, 1);
  if (!build(w)) return false;
  if (!w.ok()) return false;
  if (!stream.run(w)) return false;
  engine.replay(stream.fe);
  for (const std::string& v : engine.violations) printf("  DE: %s\n", v.c_str());
  return engine.violations.empty();
}

void fill_bytes(FakeVivGc2d& e, uint32_t address, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) e.at(address + i)[0] = static_cast<uint8_t>(i * 7 + (i >> 8) * 13 + 1);
}

// --- Capabilities and formats.
void test_caps_and_formats() {
  VivGcIdentity id;
  CHECK(!gc2d_caps(id).pipe_2d);
  id.set(kFeatures_Pipe2d);
  id.set(kMinor0_2dpe20);
  id.set(kMinor0_2dA8Target);
  id.set(kMinor2_2dTiling);
  id.set(kMinor1_2dDither);
  id.set(kMinor4_2dMirrorExtension);
  id.set(kMinor2_2dNoIndex8Brush);
  const VivGc2dCaps c = gc2d_caps(id);
  CHECK(c.pipe_2d && c.pe20 && c.a8_target && c.tiling && c.dither && c.mirror_extension && c.no_index8_brush);
  id.clear(kMinor0_2dpe20);
  CHECK(!gc2d_caps(id).pe20);

  CHECK(de_format_info(kDeFormat_A8r8g8b8).value().bits_per_pixel == 32);
  CHECK(de_format_info(kDeFormat_R5g6b5).value().bits_per_pixel == 16);
  CHECK(de_format_info(kDeFormat_Monochrome).value().bits_per_pixel == 1);
  CHECK(de_format_info(kDeFormat_Yv12).value().planes == 3 && de_format_info(kDeFormat_Yv12).value().yuv);
  CHECK(de_format_info(kDeFormat_Nv12).value().planes == 2 && de_format_info(kDeFormat_Nv12).value().pe20_only);
  CHECK(de_format_info(kDeFormat_A8).value().rgb && de_format_info(kDeFormat_A8).value().pe20_only);
  CHECK(!de_format_info(kDeFormat_Yuy2).value().rgb && !de_format_info(kDeFormat_Index8).value().rgb);
  for (uint32_t f = 0xB; f <= 0xE; ++f) CHECK(!de_format_info(f).has_value());
  CHECK(!de_format_info(0x14).has_value() && !de_format_info(0xFFFFFFFF).has_value());
}

// --- The clear of section 13, state by state.
void test_clear_sequence() {
  FakeVivGcStream stream;
  FakeVivGc2d engine;
  const VivGc2dSurface dest = surface(kMem, 64, 64);
  const VivGcRect rects[] = {{0, 0, 4, 4}, {10, 20, 30, 21}, {60, 60, 64, 64}};
  VivGc2dClear clear;
  clear.dest = dest;
  clear.color = 0xFF336699;
  clear.rectangles = ArrayView<const VivGcRect>(rects);
  CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_clear(w, pe10(), clear) && emit_2d_finish(w, pe10()); }));

  // Step 2: source states zero, DE_SRC_ADDRESS not written.
  CHECK(count_writes(stream, kDeSrcAddress) == 0);
  for (uint32_t o = kDeSrcStride; o <= kDeStretchFactorHigh; o += 4) CHECK(state(stream, o) == 0);
  // Step 3: destination.
  CHECK(state(stream, kDeDestAddress) == kMem);
  CHECK(state(stream, kDeDestStride) == 256);
  CHECK(state(stream, kDeDestRotationConfig) == 0);
  CHECK(state(stream, kDeDestConfig) == (kDeFormat_A8r8g8b8 | (kDeDestConfig_Command_Clear << 12)));
  // Step 4: ROP4 with copy-source codes.
  CHECK(state(stream, kDeRop) == 0x0030CCCC);
  // Step 5: clip over the surface, exclusive.
  CHECK(state(stream, kDeClipTopLeft) == 0);
  CHECK(state(stream, kDeClipBottomRight) == (64u | (64u << 16)));
  // Step 6: the clear value in all three states, every byte.
  CHECK(state(stream, kDeClearPixelValue32) == 0xFF336699);
  CHECK(state(stream, kDeClearPixelValueLow) == 0xFF336699 && state(stream, kDeClearPixelValueHigh) == 0xFF336699);
  CHECK(state(stream, kDeClearByteMask) == 0xFF);
  // Step 7: the neutral states.
  for (uint32_t o : {kDeConfig, kDeSrcOriginFraction, kDeAlphaControl, kDeAlphaModes, kDeDestRotationHeight, kDeSrcRotationHeight,
                     kDeRotAngle, kDeDestColorKey, kDeGlobalSrcColor, kDeGlobalDestColor, kDeColorMultiplyModes, kDePeTransparency,
                     kDePeControl}) {
    CHECK(state(stream, o) == 0);
  }
  CHECK(state(stream, kDePeDitherLow) == kDeNoDither && state(stream, kDePeDitherHigh) == kDeNoDither);
  // Step 8: one DRAW_2D with three rectangles; step 9: three zero writes to state 0, then the PE2D flush.
  CHECK(stream.fe.draws_2d.size() == 1 && stream.fe.draws_2d[0].rectangles.size() == 6);
  CHECK(stream.fe.draws_2d[0].rectangles[2] == (10u | (20u << 16)) && stream.fe.draws_2d[0].rectangles[3] == (30u | (21u << 16)));
  const size_t after = stream.fe.draws_2d[0].writes_before;
  CHECK(stream.fe.writes.size() == after + 4);
  for (size_t i = 0; i < 3; ++i) CHECK(stream.fe.writes[after + i].first == 0 && stream.fe.writes[after + i].second == 0);
  CHECK(stream.fe.writes[after + 3].first == reg::kGlFlushCache && stream.fe.writes[after + 3].second == 0x8);

  // The pixels: BOTTOM_RIGHT exclusive, a rectangle from x to x + 4 fills 4 pixels.
  CHECK(engine.drawn == 1);
  CHECK(engine.pixel(kMem + 3 * 4, 4) == 0xFF336699 && engine.pixel(kMem + 4 * 4, 4) == 0);
  CHECK(engine.pixel(kMem + 3 * 256, 4) == 0xFF336699 && engine.pixel(kMem + 4 * 256, 4) == 0);
  CHECK(engine.pixel(kMem + 20 * 256 + 29 * 4, 4) == 0xFF336699 && engine.pixel(kMem + 20 * 256 + 30 * 4, 4) == 0);
  CHECK(engine.pixel(kMem + 21 * 256 + 10 * 4, 4) == 0);
  CHECK(engine.pixel(kMem + 63 * 256 + 63 * 4, 4) == 0xFF336699);
  uint32_t set = 0;
  for (uint32_t i = 0; i < 64 * 64; ++i) set += engine.pixel(kMem + 4 * i, 4) == 0xFF336699;
  CHECK(set == 16 + 20 + 16);
}

void test_clear_runs_and_variants() {
  // 300 rectangles: a DRAW_2D of 256 (COUNT written as 0) and one of 44, each followed by the zero writes.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    std::vector<VivGcRect> rects;
    for (uint16_t i = 0; i < 300; ++i) rects.push_back({static_cast<uint16_t>(i % 100), static_cast<uint16_t>(i / 100), static_cast<uint16_t>(i % 100 + 1), static_cast<uint16_t>(i / 100 + 1)});
    VivGc2dClear clear;
    clear.dest = surface(kMem, 100, 3);
    clear.color = 0x01020304;
    clear.rectangles = ArrayView<const VivGcRect>(rects.data(), rects.size());
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_clear(w, pe10(), clear); }));
    CHECK(stream.fe.draws_2d.size() == 2);
    CHECK(stream.fe.draws_2d[0].rectangles.size() == 512 && stream.fe.draws_2d[1].rectangles.size() == 88);
    CHECK(stream.fe.draws_2d[1].writes_before == stream.fe.draws_2d[0].writes_before + 3);
    bool all = true;
    for (uint32_t i = 0; i < 300; ++i) all &= engine.pixel(kMem + 4 * i, 4) == 0x01020304;
    CHECK(all);
  }
  // A byte mask writes only the bytes it selects; a clip limits the rectangle.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    for (uint32_t i = 0; i < 16; ++i) engine.set_pixel(kMem + 4 * i, 4, 0xAABBCCDD);
    const VivGcRect rect{0, 0, 16, 1};
    VivGc2dClear clear;
    clear.dest = surface(kMem, 16, 1);
    clear.color = 0x11223344;
    clear.byte_mask = 0x5;
    clear.clip = VivGcRect{2, 0, 6, 1};
    clear.rectangles = ArrayView<const VivGcRect>(&rect, 1);
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_clear(w, pe10(), clear); }));
    CHECK(state(stream, kDeClipTopLeft) == 2 && state(stream, kDeClipBottomRight) == (6u | (1u << 16)));
    CHECK(engine.pixel(kMem + 4, 4) == 0xAABBCCDD);
    CHECK(engine.pixel(kMem + 8, 4) == 0xAA22CC44 && engine.pixel(kMem + 20, 4) == 0xAA22CC44);
    CHECK(engine.pixel(kMem + 24, 4) == 0xAABBCCDD);
  }
  // A 16-bit destination.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const VivGcRect rect{1, 1, 3, 2};
    VivGc2dClear clear;
    clear.dest = surface(kMem, 8, 4, kDeFormat_R5g6b5, 2);
    clear.color = 0xF800;
    clear.rectangles = ArrayView<const VivGcRect>(&rect, 1);
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_clear(w, pe10(), clear); }));
    CHECK(state(stream, kDeDestConfig) == kDeFormat_R5g6b5 && state(stream, kDeDestStride) == 16);
    CHECK(engine.pixel(kMem + 16 + 2, 2) == 0xF800 && engine.pixel(kMem + 16 + 4, 2) == 0xF800 && engine.pixel(kMem + 16 + 6, 2) == 0);
  }
}

void test_clear_refusals() {
  const VivGcRect good{0, 0, 4, 4};
  auto attempt = [&](const VivGc2dCaps& caps, VivGc2dClear clear) {
    uint32_t words[512];
    VivGcCommandWriter w(ArrayView<uint32_t>(words, 512));
    const bool ok = emit_2d_clear(w, caps, clear);
    CHECK(ok == w.ok());
    return ok;
  };
  VivGc2dClear base;
  base.dest = surface(kMem, 16, 16);
  base.rectangles = ArrayView<const VivGcRect>(&good, 1);
  CHECK(attempt(pe10(), base));
  CHECK(!attempt(VivGc2dCaps{}, base));                                  // no PIPE_2D
  VivGc2dClear c = base;
  c.rectangles = {};
  CHECK(!attempt(pe10(), c));                                            // no rectangle
  const VivGcRect empty{4, 4, 4, 8}, outside{12, 0, 17, 4}, below{0, 15, 4, 17};
  c = base, c.rectangles = ArrayView<const VivGcRect>(&empty, 1);
  CHECK(!attempt(pe10(), c));
  c = base, c.rectangles = ArrayView<const VivGcRect>(&outside, 1);
  CHECK(!attempt(pe10(), c));
  c = base, c.rectangles = ArrayView<const VivGcRect>(&below, 1);
  CHECK(!attempt(pe10(), c));
  c = base, c.clip = VivGcRect{0, 0, 17, 16};
  CHECK(!attempt(pe10(), c));                                            // clip outside the surface
  c = base, c.clip = VivGcRect{3, 0, 3, 16};
  CHECK(!attempt(pe10(), c));                                            // empty clip
  c = base, c.byte_mask = 0x100;
  CHECK(!attempt(pe10(), c));
  c = base, c.rop.type = 4;
  CHECK(!attempt(pe10(), c));
  c = base, c.dest.stride = 63;
  CHECK(!attempt(pe10(), c));                                            // a row does not fit the stride
  c = base, c.dest.stride = kDeStrideMax + 1, c.dest.width = 0x10000 / 4;
  CHECK(!attempt(pe10(), c));
  c = base, c.dest.width = 0;
  CHECK(!attempt(pe10(), c));
  c = base, c.dest.width = 0x8000, c.dest.stride = 0x20000;
  CHECK(!attempt(pe10(), c));                                            // wider than the clip can cover
  c = base, c.dest.address = 0xFFFFFF00;
  CHECK(!attempt(pe10(), c));                                            // runs past 4 GiB
  c = base, c.dest.format = kDeFormat_Yuy2;
  CHECK(!attempt(pe20(), c));                                            // the DE does not write YUV
  c = base, c.dest.format = kDeFormat_Index8, c.dest.stride = 16;
  CHECK(!attempt(pe20(), c));
  c = base, c.dest.format = kDeFormat_A8, c.dest.stride = 16;
  CHECK(!attempt(pe10(), c));                                            // A8 needs 2D_A8_TARGET
  CHECK(attempt(pe20(), c));
  c = base, c.dest.format = kDeFormat_Rg16, c.dest.stride = 32;
  CHECK(!attempt(pe10(), c));                                            // a 5-bit code needs 2DPE20
  CHECK(attempt(pe20(), c));
  c = base, c.dest.format = 0xB;
  CHECK(!attempt(pe20(), c));
  c = base, c.dest.tiled = true;
  CHECK(!attempt(pe10(), c));                                            // tiling needs 2D_TILING
  CHECK(attempt(pe20(), c));
  c = base, c.dest.swizzle = 4;
  CHECK(!attempt(pe20(), c));
  c = base, c.dest.rotation = VivGc2dRotation::Rot180;
  CHECK(!attempt(pe10(), c));                                            // only ROT0 / ROT90 on PE 1.0
  CHECK(attempt(pe20(), c));
  c = base, c.dest.rotation = static_cast<VivGc2dRotation>(3);
  CHECK(!attempt(pe20(), c));
  c = base, c.dest.mirror = kDeMirrorMode_MirrorX;
  CHECK(!attempt(pe10(), c));
  CHECK(attempt(pe20(), c));
}

// --- Pattern fills.
void test_fill() {
  // A solid fill with the pattern-copy ROP.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const VivGcRect rect{2, 2, 6, 4};
    VivGc2dFill fill;
    fill.dest = surface(kMem, 8, 8);
    fill.pattern.kind = VivGc2dPattern::Kind::Solid;
    fill.pattern.foreground = 0x80FF0000;
    fill.rectangles = ArrayView<const VivGcRect>(&rect, 1);
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_fill(w, pe10(), fill); }));
    CHECK(state(stream, kDeRop) == (0xF0u | (0xF0u << 8)));   // ROP2_PATTERN
    CHECK(state(stream, kDePatternConfig) == kDeFormat_A8r8g8b8);
    CHECK(state(stream, kDePatternFgColor) == 0x80FF0000);
    CHECK(state(stream, kDeDestConfig) == (kDeFormat_A8r8g8b8 | (kDeDestConfig_Command_BitBlt << 12)));
    CHECK(count_writes(stream, kDeSrcAddress) == 0);
    CHECK(engine.pixel(kMem + 2 * 32 + 2 * 4, 4) == 0x80FF0000 && engine.pixel(kMem + 3 * 32 + 5 * 4, 4) == 0x80FF0000);
    CHECK(engine.pixel(kMem + 4 * 32 + 2 * 4, 4) == 0 && engine.pixel(kMem + 2 * 32 + 6 * 4, 4) == 0);
  }
  // An 8x8 monochrome checkerboard XORed onto the destination (ROP 0x5A = P ^ D), with an origin.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    for (uint32_t i = 0; i < 64; ++i) engine.set_pixel(kMem + 4 * i, 4, 0x0F0F0F0F);
    const VivGcRect rect{0, 0, 8, 8};
    VivGc2dFill fill;
    fill.dest = surface(kMem, 8, 8);
    fill.pattern.kind = VivGc2dPattern::Kind::Mono8x8;
    fill.pattern.bits = 0xAA55AA55AA55AA55ull;
    fill.pattern.foreground = 0xFFFFFFFF;
    fill.pattern.background = 0;
    fill.pattern.origin_x = 1;
    fill.rop = {0x5A, 0x5A, kDeRop_Type_Rop2Pattern};
    fill.rectangles = ArrayView<const VivGcRect>(&rect, 1);
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_fill(w, pe10(), fill); }));
    CHECK(state(stream, kDePatternConfig) == (kDeFormat_Monochrome | (1u << 4) | (1u << 16)));
    CHECK(state(stream, kDePatternLow) == 0xAA55AA55 && state(stream, kDePatternHigh) == 0xAA55AA55);
    CHECK(state(stream, kDePatternMaskLow) == 0xFFFFFFFF && state(stream, kDePatternMaskHigh) == 0xFFFFFFFF);
    bool ok = true;
    for (uint32_t y = 0; y < 8; ++y)
      for (uint32_t x = 0; x < 8; ++x) {
        const uint64_t bits = 0xAA55AA55AA55AA55ull;
        const bool set = (bits >> (y * 8 + ((x + 1) & 7))) & 1;
        ok &= engine.pixel(kMem + y * 32 + x * 4, 4) == (set ? 0xF0F0F0F0u : 0x0F0F0F0Fu);
      }
    CHECK(ok);
  }
  // A memory pattern: its address and format.
  {
    FakeVivGcStream stream;
    const VivGcRect rect{0, 0, 8, 8};
    VivGc2dFill fill;
    fill.dest = surface(kMem, 8, 8);
    fill.pattern.kind = VivGc2dPattern::Kind::Memory;
    fill.pattern.address = kMem + 0x10000;
    fill.pattern.format = kDeFormat_R5g6b5;
    fill.pattern.origin_y = 7;
    fill.pattern.color_convert = true;
    fill.rectangles = ArrayView<const VivGcRect>(&rect, 1);
    VivGcCommandWriter w = stream.writer();
    CHECK(emit_2d_fill(w, pe10(), fill));
    CHECK(stream.run(w));
    CHECK(state(stream, kDePatternAddress) == kMem + 0x10000);
    CHECK(state(stream, kDePatternConfig) == (kDeFormat_R5g6b5 | (1u << 4) | (1u << 5) | (7u << 20)));
  }
  // Refusals.
  auto attempt = [](const VivGc2dCaps& caps, const VivGc2dFill& f) {
    uint32_t words[512];
    VivGcCommandWriter w(ArrayView<uint32_t>(words, 512));
    return emit_2d_fill(w, caps, f);
  };
  const VivGcRect rect{0, 0, 8, 8};
  VivGc2dFill base;
  base.dest = surface(kMem, 8, 8);
  base.pattern.kind = VivGc2dPattern::Kind::Solid;
  base.rectangles = ArrayView<const VivGcRect>(&rect, 1);
  CHECK(attempt(pe10(), base));
  VivGc2dFill f = base;
  f.pattern.kind = VivGc2dPattern::Kind::None;
  CHECK(!attempt(pe10(), f));
  f = base, f.rop = {kDeRopCopySource, kDeRopCopySource, kDeRop_Type_Rop4};
  CHECK(!attempt(pe10(), f));                          // reads a source that is not there
  f = base, f.pattern.origin_x = 8;
  CHECK(!attempt(pe10(), f));
  f = base, f.pattern.kind = VivGc2dPattern::Kind::Memory, f.pattern.format = kDeFormat_Index8;
  CHECK(attempt(pe10(), f));
  VivGc2dCaps no_index8 = pe10();
  no_index8.no_index8_brush = true;
  CHECK(!attempt(no_index8, f));
  f.pattern.format = kDeFormat_A8;
  CHECK(!attempt(pe20(), f));                          // beyond the 4-bit pattern format
  f.pattern.format = kDeFormat_Yv12;
  CHECK(!attempt(pe20(), f));
  f.pattern.format = kDeFormat_Monochrome;
  CHECK(!attempt(pe20(), f));
}

// --- Blits.
void test_blit_copy() {
  FakeVivGcStream stream;
  FakeVivGc2d engine;
  const uint32_t src = kMem, dst = kMem + 0x10000;
  fill_bytes(engine, src, 32 * 32 * 4);
  VivGc2dBlit b;
  b.source = surface(src, 32, 32);
  b.dest = surface(dst, 16, 16);
  b.source_rect = {5, 7, 15, 12};
  b.dest_rect = {1, 2, 11, 7};
  CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe10(), b) && emit_2d_finish(w, pe10()); }));
  CHECK(state(stream, kDeSrcAddress) == src && state(stream, kDeSrcStride) == 128);
  CHECK(state(stream, kDeSrcConfig) == ((kDeFormat_A8r8g8b8 << 24) | kDeFormat_A8r8g8b8));   // PE 1.0: both format fields
  CHECK(state(stream, kDeSrcOrigin) == (5u | (7u << 16)) && state(stream, kDeSrcSize) == (10u | (5u << 16)));
  CHECK(state(stream, kDeStretchFactorLow) == 0 && state(stream, kDeStretchFactorHigh) == 0);
  CHECK(state(stream, kDeDestConfig) == (kDeFormat_A8r8g8b8 | (kDeDestConfig_Command_BitBlt << 12)));
  CHECK(engine.drawn == 1);
  bool ok = true;
  for (uint32_t y = 0; y < 16; ++y)
    for (uint32_t x = 0; x < 16; ++x) {
      const bool inside = x >= 1 && x < 11 && y >= 2 && y < 7;
      const uint32_t want = inside ? engine.pixel(src + (y - 2 + 7) * 128 + (x - 1 + 5) * 4, 4) : 0;
      ok &= engine.pixel(dst + y * 64 + x * 4, 4) == want;
    }
  CHECK(ok);
  // PE 2.0 writes only the 5-bit code.
  FakeVivGcStream s2;
  VivGcCommandWriter w = s2.writer();
  CHECK(emit_2d_blit(w, pe20(), b));
  CHECK(s2.run(w));
  CHECK(state(s2, kDeSrcConfig) == (kDeFormat_A8r8g8b8 << 24));
}

// Overlapping copies inside one surface: the reverse walk when the destination lies after the source, the forward one otherwise.
void test_blit_overlap() {
  for (int direction = 0; direction < 4; ++direction) {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const uint32_t base = kMem;
    fill_bytes(engine, base, 32 * 32 * 2);
    std::vector<uint8_t> before(engine.memory.begin(), engine.memory.begin() + 32 * 32 * 2);
    VivGc2dBlit b;
    b.source = b.dest = surface(base, 32, 32, kDeFormat_R5g6b5, 2);
    const int dx = direction == 0 ? 3 : direction == 1 ? -3 : 0, dy = direction == 2 ? 2 : direction == 3 ? -2 : 0;
    b.source_rect = {8, 8, 20, 20};
    b.dest_rect = {static_cast<uint16_t>(8 + dx), static_cast<uint16_t>(8 + dy), static_cast<uint16_t>(20 + dx), static_cast<uint16_t>(20 + dy)};
    const bool reverse = direction == 0 || direction == 2;
    CHECK(blit_needs_reverse(b) == reverse);
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe10(), b); }));
    CHECK(((state(stream, kDeDestConfig) >> 12) & 0xF) == (reverse ? kDeDestConfig_Command_BitBltReversed : kDeDestConfig_Command_BitBlt));
    bool ok = true;
    for (uint32_t y = 0; y < 12; ++y)
      for (uint32_t x = 0; x < 12; ++x) {
        uint16_t want, got;
        memcpy(&want, before.data() + (8 + y) * 64 + (8 + x) * 2, 2);
        memcpy(&got, engine.at(base + (8 + dy + y) * 64 + (8 + dx + x) * 2), 2);
        ok &= want == got;
      }
    CHECK(ok);
  }
  // Disjoint rectangles in one surface run forward.
  VivGc2dBlit b;
  b.source = b.dest = surface(kMem, 32, 32);
  b.source_rect = {0, 0, 4, 4};
  b.dest_rect = {10, 10, 14, 14};
  CHECK(!blit_needs_reverse(b));
}

void test_blit_stretch() {
  CHECK(de_stretch_factor(8, 4) == (7u << 16) / 3);
  CHECK(de_stretch_factor(4, 8) == (3u << 16) / 7);
  CHECK(de_stretch_factor(5, 5) == 0x10000);
  CHECK(de_stretch_factor(5, 1) == 0 && de_stretch_factor(0, 5) == 0);
  CHECK(de_stretch_factor(0xFFFF, 2) == 0x7FFFFFFF);   // clamped to the 31-bit field

  FakeVivGcStream stream;
  FakeVivGc2d engine;
  const uint32_t src = kMem, dst = kMem + 0x10000;
  fill_bytes(engine, src, 16 * 16 * 4);
  VivGc2dBlit b;
  b.source = surface(src, 16, 16);
  b.dest = surface(dst, 16, 16);
  b.source_rect = {0, 0, 8, 8};
  b.dest_rect = {0, 0, 4, 3};
  CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe10(), b); }));
  CHECK(((state(stream, kDeDestConfig) >> 12) & 0xF) == kDeDestConfig_Command_StretchBlt);
  CHECK(state(stream, kDeStretchFactorLow) == (7u << 16) / 3 && state(stream, kDeStretchFactorHigh) == (7u << 16) / 2);
  CHECK(state(stream, kDeSrcSize) == (8u | (8u << 16)));
  bool ok = true;
  for (uint32_t y = 0; y < 3; ++y)
    for (uint32_t x = 0; x < 4; ++x) {
      const uint32_t sx = static_cast<uint32_t>((uint64_t{x} * ((7u << 16) / 3)) >> 16), sy = static_cast<uint32_t>((uint64_t{y} * ((7u << 16) / 2)) >> 16);
      ok &= engine.pixel(dst + y * 64 + x * 4, 4) == engine.pixel(src + sy * 64 + sx * 4, 4);
    }
  CHECK(ok);
  // The documented factor truncates: the last destination column reads source column 6 (3 x 152917 >> 16), not 7.
  CHECK(engine.pixel(dst + 2 * 64 + 3 * 4, 4) == engine.pixel(src + 7 * 64 + 6 * 4, 4));
}

void test_blit_rop_and_keys() {
  // ROP 0x66 (S ^ D) through ROP3.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const uint32_t src = kMem, dst = kMem + 0x1000;
    for (uint32_t i = 0; i < 16; ++i) engine.set_pixel(src + 4 * i, 4, 0x00FF00FF), engine.set_pixel(dst + 4 * i, 4, 0x0F0F0F0F);
    VivGc2dBlit b;
    b.source = surface(src, 16, 1);
    b.dest = surface(dst, 16, 1);
    b.source_rect = b.dest_rect = {0, 0, 16, 1};
    b.rop = {0x66, 0x66, kDeRop_Type_Rop3};
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe10(), b); }));
    CHECK(state(stream, kDeRop) == (0x6666u | (2u << 20)));
    CHECK(engine.pixel(dst, 4) == 0x0FF00FF0 && engine.pixel(dst + 60, 4) == 0x0FF00FF0);
  }
  // ROP with a solid pattern: 0xFC = P | S.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const uint32_t src = kMem, dst = kMem + 0x1000;
    for (uint32_t i = 0; i < 4; ++i) engine.set_pixel(src + 4 * i, 4, 0x00000F00);
    VivGc2dBlit b;
    b.source = surface(src, 4, 1);
    b.dest = surface(dst, 4, 1);
    b.source_rect = b.dest_rect = {0, 0, 4, 1};
    b.rop = {0xFC, 0xFC, kDeRop_Type_Rop3};
    b.pattern.kind = VivGc2dPattern::Kind::Solid;
    b.pattern.foreground = 0xF0000000;
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe10(), b); }));
    CHECK(engine.pixel(dst, 4) == 0xF0000F00);
  }
  // Colour keys (PE 2.0): transparent source pixels, destination-keyed writes.
  {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const uint32_t src = kMem, dst = kMem + 0x1000;
    const uint32_t source_pixels[4] = {0x10, 0x20, 0x30, 0x40}, dest_pixels[4] = {0x1, 0x2, 0x3, 0x99};
    for (uint32_t i = 0; i < 4; ++i) engine.set_pixel(src + 4 * i, 4, source_pixels[i]), engine.set_pixel(dst + 4 * i, 4, dest_pixels[i]);
    VivGc2dBlit b;
    b.source = surface(src, 4, 1);
    b.dest = surface(dst, 4, 1);
    b.source_rect = b.dest_rect = {0, 0, 4, 1};
    b.key.source = true, b.key.source_low = 0x20, b.key.source_high = 0x20;
    b.key.dest = true, b.key.dest_low = 0x0, b.key.dest_high = 0x10;
    CHECK(run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe20(), b); }));
    CHECK(state(stream, kDePeTransparency) == (kDePeTransparency_Source_Key | (kDePeTransparency_Destination_Key << 8)));
    CHECK(state(stream, kDeSrcColorBg) == 0x20 && state(stream, kDeSrcColorKeyHigh) == 0x20);
    CHECK(state(stream, kDeDestColorKey) == 0 && state(stream, kDeDestColorKeyHigh) == 0x10);
    CHECK(engine.pixel(dst, 4) == 0x10);    // copied
    CHECK(engine.pixel(dst + 4, 4) == 0x2); // source keyed out
    CHECK(engine.pixel(dst + 8, 4) == 0x30);
    CHECK(engine.pixel(dst + 12, 4) == 0x99);   // destination outside the key
  }
}

// State words of the operations the model does not perform: blending, rotation, mirroring, YUV and monochrome sources, dithering.
void test_blit_states() {
  auto build = [](const VivGc2dCaps& caps, const VivGc2dBlit& b, FakeVivGcStream& stream) {
    VivGcCommandWriter w = stream.writer();
    const bool ok = emit_2d_blit(w, caps, b);
    return ok && stream.run(w);
  };
  VivGc2dBlit base;
  base.source = surface(kMem, 16, 16);
  base.dest = surface(kMem + 0x10000, 16, 16);
  base.source_rect = base.dest_rect = {0, 0, 8, 8};
  // Blending, PE 2.0 and PE 1.0.
  {
    VivGc2dBlit b = base;
    b.blend.enable = true;
    b.blend.source_mode = kDeBlendmode_One;
    b.blend.dest_mode = kDeBlendmode_Inversed;
    b.blend.global_source_alpha_mode = 2;
    b.blend.global_source_color = 0x80112233;
    b.blend.global_dest_color = 0x40000000;
    b.blend.source_premultiply = true;
    b.blend.source_global_premultiply = 1;
    b.blend.dest_demultiply = true;
    FakeVivGcStream s;
    CHECK(build(pe20(), b, s));
    CHECK(state(s, kDeAlphaControl) == 1);
    CHECK(state(s, kDeAlphaModes) == ((2u << 8) | (1u << 24) | (3u << 28)));
    CHECK(state(s, kDeGlobalSrcColor) == 0x80112233 && state(s, kDeGlobalDestColor) == 0x40000000);
    CHECK(state(s, kDeColorMultiplyModes) == (1u | (1u << 8) | (1u << 20)));
    b.blend.dest_demultiply = false;
    b.blend.source_global_premultiply = 0;
    FakeVivGcStream s10;
    CHECK(build(pe10(), b, s10));
    CHECK(state(s10, kDeAlphaControl) == (1u | (0x80u << 16) | (0x40u << 24)));
    CHECK(state(s10, kDeAlphaModes) == ((2u << 8) | (1u << 16) | (1u << 24) | (3u << 28)));
    CHECK(state(s10, kDeGlobalSrcColor) == 0 && state(s10, kDeColorMultiplyModes) == 0);
  }
  // Rotation and mirroring.
  {
    VivGc2dBlit b = base;
    b.source.rotation = VivGc2dRotation::Rot90;
    b.dest.rotation = VivGc2dRotation::Rot270;
    b.dest.mirror = kDeMirrorMode_MirrorY;
    b.source.width = 16, b.source.height = 8;   // rotated: rectangles in 8 x 16
    b.source_rect = b.dest_rect = {0, 0, 8, 16};
    FakeVivGcStream s;
    CHECK(build(pe20(), b, s));
    CHECK(state(s, kDeSrcRotationConfig) == (16u | (1u << 16)) && state(s, kDeSrcRotationHeight) == 8);
    CHECK(state(s, kDeDestRotationConfig) == (16u | (1u << 16)) && state(s, kDeDestRotationHeight) == 16);
    CHECK(state(s, kDeRotAngle) == (4u | (6u << 3) | (2u << 16)));
    b.source_rect = {0, 0, 9, 16};
    FakeVivGcStream s2;
    CHECK(!build(pe20(), b, s2));                // outside the rotated source
  }
  // Mirror blit through DE_CONFIG, dithering.
  {
    VivGc2dBlit b = base;
    b.mirror_blt_enable = true;
    b.mirror_blt = kDeConfig_MirrorBltMode_FullMirror;
    b.dither = true;
    b.dither_matrix = 0xFEDCBA9876543210ull;
    FakeVivGcStream s;
    CHECK(build(pe20(), b, s));
    CHECK(state(s, kDeConfig) == (1u | (3u << 4)));
    CHECK(state(s, kDePeDitherLow) == 0x76543210 && state(s, kDePeDitherHigh) == 0xFEDCBA98);
  }
  // YUV sources: YV12 with three planes, NV12 with two, packed YUY2.
  {
    VivGc2dBlit b = base;
    b.source = surface(kMem, 16, 16, kDeFormat_Yv12, 1);
    b.source.u_address = kMem + 0x1000, b.source.u_stride = 8;
    b.source.v_address = kMem + 0x2000, b.source.v_stride = 8;
    b.yuv_standard = 1;
    FakeVivGcStream s;
    CHECK(build(pe20(), b, s));
    CHECK(state(s, kDeUplaneAddress) == kMem + 0x1000 && state(s, kDeUplaneStride) == 8);
    CHECK(state(s, kDeVplaneAddress) == kMem + 0x2000 && state(s, kDeVplaneStride) == 8);
    CHECK(state(s, kDePeControl) == 1);
    CHECK(state(s, kDeSrcConfig) == (kDeFormat_Yv12 << 24));
    b.source.v_stride = 7;
    FakeVivGcStream s2;
    CHECK(!build(pe20(), b, s2));                // a chroma row does not fit
    b.source.v_stride = 8;
    CHECK(build(pe10(), b, s2) == false);        // BT.709 needs PE 2.0
    b.yuv_standard = 0;
    FakeVivGcStream s3;
    CHECK(build(pe10(), b, s3));                 // YV12 has a 4-bit code
    CHECK(state(s3, kDeSrcConfig) == ((kDeFormat_Yv12 << 24) | kDeFormat_Yv12));

    VivGc2dBlit n = base;
    n.source = surface(kMem, 16, 16, kDeFormat_Nv12, 1);
    n.source.u_address = kMem + 0x1000, n.source.u_stride = 16;
    n.uv_swap = true;
    FakeVivGcStream s4;
    CHECK(build(pe20(), n, s4));
    CHECK(state(s4, kDePeControl) == (1u << 4));
    CHECK(state(s4, kDeUplaneAddress) == kMem + 0x1000 && state(s4, kDeVplaneAddress) == 0);
    FakeVivGcStream s5;
    CHECK(!build(pe10(), n, s5));                // NV12 is a 5-bit code
    n.source.u_stride = 15;
    FakeVivGcStream s6;
    CHECK(!build(pe20(), n, s6));
  }
  // A monochrome source.
  {
    VivGc2dBlit b = base;
    b.source = surface(kMem, 64, 16, kDeFormat_Monochrome, 1);
    b.source.stride = 8;
    b.mono_foreground = 0xFFFFFFFF;
    b.mono_background = 0xFF000000;
    b.mono_pack = kDeSrcConfig_Pack_Packed32;
    b.mono_transparent_background = true;
    FakeVivGcStream s;
    CHECK(build(pe20(), b, s));
    CHECK(state(s, kDeSrcConfig) == ((kDeFormat_Monochrome << 24) | (2u << 12)));
    CHECK(state(s, kDeSrcColorFg) == 0xFFFFFFFF && state(s, kDeSrcColorBg) == 0xFF000000);
    CHECK(state(s, kDePeTransparency) == kDePeTransparency_Source_Mask);
    b.key.source = true;
    FakeVivGcStream s2;
    CHECK(!build(pe20(), b, s2));                // DE_SRC_COLOR_BG cannot hold both
  }
}

void test_blit_refusals() {
  auto attempt = [](const VivGc2dCaps& caps, const VivGc2dBlit& b) {
    uint32_t words[512];
    VivGcCommandWriter w(ArrayView<uint32_t>(words, 512));
    const bool ok = emit_2d_blit(w, caps, b);
    CHECK(ok == w.ok());
    return ok;
  };
  VivGc2dBlit base;
  base.source = surface(kMem, 16, 16);
  base.dest = surface(kMem + 0x10000, 16, 16);
  base.source_rect = base.dest_rect = {0, 0, 8, 8};
  CHECK(attempt(pe10(), base));
  VivGc2dBlit b = base;
  b.source_rect = {9, 9, 17, 17};
  CHECK(!attempt(pe10(), b));                          // source outside its surface
  b = base, b.source_rect = {0, 0, 0, 8}, b.dest_rect = {0, 0, 8, 8};
  CHECK(!attempt(pe10(), b));
  b = base, b.dest_rect = {8, 8, 17, 16};
  CHECK(!attempt(pe10(), b));
  b = base, b.source.format = kDeFormat_A8, b.source.stride = 16;
  CHECK(!attempt(pe10(), b));                          // a 5-bit source code without 2DPE20
  b = base, b.source.stride = 32;
  CHECK(!attempt(pe10(), b));
  b = base, b.dest = b.source, b.dest_rect = {0, 0, 16, 16};
  CHECK(!attempt(pe10(), b));                          // a stretch within one buffer
  b = base, b.rop = {0xF0, 0xF0, kDeRop_Type_Rop3};
  CHECK(!attempt(pe10(), b));                          // reads a pattern that is not given
  b = base, b.rop.type = 5;
  CHECK(!attempt(pe10(), b));
  b = base, b.key.source = true;
  CHECK(!attempt(pe10(), b));                          // colour keys are PE 2.0 states
  CHECK(attempt(pe20(), b));
  b = base, b.key.dest = true;
  CHECK(!attempt(pe10(), b));
  b = base, b.dither = true;
  CHECK(!attempt(pe10(), b));
  b = base, b.yuv_standard = 1;
  CHECK(!attempt(pe20(), b));                          // YUV controls on an RGB source
  b = base, b.yuv_standard = 2;
  CHECK(!attempt(pe20(), b));
  b = base, b.uv_swap = true;
  CHECK(!attempt(pe20(), b));
  b = base, b.mono_pack = 4;
  CHECK(!attempt(pe20(), b));
  b = base, b.mirror_blt = 4;
  CHECK(!attempt(pe20(), b));
  b = base, b.blend.enable = true, b.blend.source_mode = 8;
  CHECK(!attempt(pe20(), b));
  b = base, b.blend.enable = true, b.blend.global_dest_alpha_mode = 3;
  CHECK(!attempt(pe20(), b));
  b = base, b.blend.enable = true, b.blend.source_global_premultiply = 3;
  CHECK(!attempt(pe20(), b));
  b = base, b.blend.enable = true, b.blend.dest_demultiply = true;
  CHECK(!attempt(pe10(), b));
  CHECK(attempt(pe20(), b));
  b = base, b.source.rotation = VivGc2dRotation::FlipX;
  CHECK(!attempt(pe10(), b));
  b = base, b.source.mirror = kDeMirrorMode_MirrorX;
  CHECK(!attempt(pe10(), b));
  b = base, b.source.tiled = true;
  CHECK(!attempt(pe10(), b));
  CHECK(!attempt(VivGc2dCaps{}, base));
}

void test_palette_kernel_finish() {
  uint32_t colors[256];
  for (uint32_t i = 0; i < 256; ++i) colors[i] = i * 0x01010101u;
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_2d_palette(w, pe10(), ArrayView<const uint32_t>(colors)));
    CHECK(s.run(w));
    CHECK(state(s, kDeIndexColorTable.at(0)) == 0 && state(s, kDeIndexColorTable.at(255)) == 0xFFFFFFFF);
    CHECK(count_writes(s, kDeIndexColorTable32.at(0)) == 0);
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_2d_palette(w, pe20(), ArrayView<const uint32_t>(colors, 16)));
    CHECK(s.run(w));
    CHECK(state(s, kDeIndexColorTable32.at(15)) == 0x0F0F0F0F && count_writes(s, kDeIndexColorTable32.at(16)) == 0);
  }
  {
    uint32_t words[1024];
    uint32_t many[257] = {};
    VivGcCommandWriter w(ArrayView<uint32_t>(words, 1024));
    CHECK(!emit_2d_palette(w, pe20(), ArrayView<const uint32_t>(many)) && !w.ok());
    VivGcCommandWriter w2(ArrayView<uint32_t>(words, 1024));
    CHECK(!emit_2d_palette(w2, pe20(), ArrayView<const uint32_t>()));
    VivGcCommandWriter w3(ArrayView<uint32_t>(words, 1024));
    CHECK(!emit_2d_palette(w3, VivGc2dCaps{}, ArrayView<const uint32_t>(colors, 1)));
    VivGcCommandWriter w4(ArrayView<uint32_t>(words, 1024));
    CHECK(!emit_2d_finish(w4, VivGc2dCaps{}) && !w4.ok());
  }
  // Filter kernels: two 16-bit two's-complement coefficients per word, the 154th half zero.
  int16_t coefficients[kDeFilterCoefficients];
  for (uint32_t i = 0; i < kDeFilterCoefficients; ++i) coefficients[i] = static_cast<int16_t>(i % 2 ? -int32_t(i) : int32_t(i) * 64);
  coefficients[0] = 0x4000;   // 1.0 in 1.14
  uint32_t words[kDeFilterKernelWords];
  CHECK(pack_filter_kernel(ArrayView<const int16_t>(coefficients), ArrayView<uint32_t>(words)));
  CHECK(words[0] == (0x4000u | (0xFFFFu << 16)));
  CHECK(words[1] == ((2u * 64) | (uint32_t(uint16_t(-3)) << 16)));
  CHECK(words[76] == uint32_t(152 * 64));
  uint32_t short_words[76];
  CHECK(!pack_filter_kernel(ArrayView<const int16_t>(coefficients), ArrayView<uint32_t>(short_words)));
  CHECK(!pack_filter_kernel(ArrayView<const int16_t>(coefficients, 152), ArrayView<uint32_t>(words)));
}

// The streams are valid user streams of an MMUv1 core when the address states carry relocations, and refused without them.
void test_user_stream_validation() {
  uint32_t words[1024];
  VivGcCommandWriter w(ArrayView<uint32_t>(words, 1024));
  VivGc2dBlit b;
  b.source = surface(kMem, 16, 16, kDeFormat_Yv12, 1);
  b.source.u_address = kMem + 0x1000, b.source.u_stride = 8, b.source.v_address = kMem + 0x2000, b.source.v_stride = 8;
  b.dest = surface(kMem + 0x10000, 16, 16);
  b.source_rect = b.dest_rect = {0, 0, 8, 8};
  b.pattern.kind = VivGc2dPattern::Kind::Memory;
  b.pattern.address = kMem + 0x3000;
  b.rop = {0xFC, 0xFC, kDeRop_Type_Rop3};
  CHECK(emit_2d_blit(w, pe20(), b) && emit_2d_finish(w, pe20()));
  const ArrayView<uint32_t> stream = w.written();
  // The byte offsets of every LOAD_STATE value that writes an address-carrying state.
  std::vector<uint32_t> relocations;
  for (uint32_t i = 0; i < stream.size();) {
    const uint32_t header = stream[i];
    const uint32_t length = user_command_words(header);
    CHECK(length != 0);
    if (length == 0) return;
    if (cmd::opcode_of(header) == cmd::Opcode::LoadState) {
      const uint32_t count = (header >> 16) & 0x3FF, first = (header & 0xFFFF) * 4;
      for (uint32_t k = 0; k < count; ++k)
        if (is_address_state(first + 4 * k)) relocations.push_back((i + 1 + k) * 4);
    }
    i += length;
  }
  CHECK(relocations.size() == 5);   // source, U, V, destination, pattern
  CHECK(check_user_stream(stream, ArrayView<const uint32_t>(relocations.data(), relocations.size())).error == StreamError::None);
  CHECK(check_user_stream(stream, ArrayView<const uint32_t>()).error == StreamError::MissingRelocation);
}

void test_full_writer() {
  const VivGcRect rect{0, 0, 4, 4};
  VivGc2dClear clear;
  clear.dest = surface(kMem, 16, 16);
  clear.rectangles = ArrayView<const VivGcRect>(&rect, 1);
  uint32_t words[64];
  for (uint32_t room = 0; room < 64; room += 2) {
    VivGcCommandWriter w(ArrayView<uint32_t>(words, room));
    const bool ok = emit_2d_clear(w, pe10(), clear);
    CHECK(ok == w.ok());
    CHECK(w.position() <= room);
  }
  VivGcCommandWriter big(ArrayView<uint32_t>(words, 64));
  CHECK(emit_2d_clear(big, pe10(), clear));
}

// Random requests: whatever is accepted must leave every byte outside the destination surface unchanged.
void test_random() {
  uint64_t seed = 0x2D2D2D2D12345678ull;
  auto next = [&]() {
    seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
    return static_cast<uint32_t>(seed);
  };
  uint32_t accepted = 0;
  for (int round = 0; round < 400; ++round) {
    FakeVivGcStream stream;
    FakeVivGc2d engine;
    const uint32_t src = kMem, dst = kMem + 0x100000;
    fill_bytes(engine, src, 0x40000);
    std::vector<uint8_t> before(engine.memory);
    const uint32_t bpp = next() % 2 ? 4 : 2;
    const uint32_t format = bpp == 4 ? kDeFormat_A8r8g8b8 : kDeFormat_R5g6b5;
    VivGc2dBlit b;
    b.source = surface(src, 1 + next() % 64, 1 + next() % 64, format, bpp);
    b.dest = surface(dst, 1 + next() % 64, 1 + next() % 64, format, bpp);
    b.dest.stride += (next() % 3) * 4;
    // Mostly inside the surface (+ 2 lets some run past an edge), sometimes anywhere.
    auto rect = [&](const VivGc2dSurface& s) {
      const uint32_t w = next() % 8 == 0 ? 70 : s.width + 2, h = next() % 8 == 0 ? 70 : s.height + 2;
      const uint16_t l = next() % w, t = next() % h;
      return VivGcRect{l, t, static_cast<uint16_t>(l + next() % (w - l + 1)), static_cast<uint16_t>(t + next() % (h - t + 1))};
    };
    b.source_rect = rect(b.source);
    if (next() % 2) {
      b.dest_rect = rect(b.dest);
    } else {   // the same size: a plain BIT_BLT
      const uint16_t l = next() % (b.dest.width + 1), t = next() % (b.dest.height + 1);
      b.dest_rect = VivGcRect{l, t, static_cast<uint16_t>(l + b.source_rect.right - b.source_rect.left),
                              static_cast<uint16_t>(t + b.source_rect.bottom - b.source_rect.top)};
    }
    if (next() % 3 == 0) b.clip = rect(b.dest);
    const bool ok = run_2d(stream, engine, [&](VivGcCommandWriter& w) { return emit_2d_blit(w, pe10(), b); });
    if (!ok) {
      CHECK(engine.drawn == 0);
      continue;
    }
    ++accepted;
    const uint32_t dest_begin = dst - kMem, dest_end = dest_begin + b.dest.stride * (b.dest.height - 1) + b.dest.width * bpp;
    bool untouched = true;
    for (uint32_t i = 0; i < engine.memory.size(); ++i)
      if (i < dest_begin || i >= dest_end) untouched &= engine.memory[i] == before[i];
    CHECK(untouched);
    // Inside the surface, only the clipped destination rectangle changed.
    for (uint32_t y = 0; y < b.dest.height; ++y)
      for (uint32_t x = 0; x < b.dest.width; ++x) {
        const bool in_rect = x >= b.dest_rect.left && x < b.dest_rect.right && y >= b.dest_rect.top && y < b.dest_rect.bottom;
        const bool in_clip = !b.clip.has_value() || (x >= b.clip.value().left && x < b.clip.value().right && y >= b.clip.value().top &&
                                                     y < b.clip.value().bottom);
        if (in_rect && in_clip) continue;
        const uint32_t o = dest_begin + y * b.dest.stride + x * bpp;
        untouched &= memcmp(&engine.memory[o], &before[o], bpp) == 0;
      }
    CHECK(untouched);
  }
  CHECK(accepted > 20);
}

}  // namespace

int main() {
  test_caps_and_formats();
  test_clear_sequence();
  test_clear_runs_and_variants();
  test_clear_refusals();
  test_fill();
  test_blit_copy();
  test_blit_overlap();
  test_blit_stretch();
  test_blit_rop_and_keys();
  test_blit_states();
  test_blit_refusals();
  test_palette_kernel_finish();
  test_user_stream_validation();
  test_full_writer();
  test_random();
  if (g_failed == 0) printf("VivGc2dTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
