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

// The RS, the BLT engine and the YUV tiler (GCSeries.md sections 11 and 13, VivGcResolve.hpp): streams run through the front-end model,
// then replayed into the copy-engine model (FakeVivGcCopyEngines.hpp), which performs tiling, untiling, clears and fast clears on a byte
// array; the texel positions are checked with the document's layout formulas. State sequences of the operations the model does not
// execute (in-place resolve, mipmaps, YUV), every refusal, a full writer, and random requests that must never pass a bad window.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "FakeVivGcCopyEngines.hpp"
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcResolve.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcCopyEngines;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMem = FakeVivGcCopyEngines::kBase;

VivGc3dCaps core(int8_t halti, std::initializer_list<MesaFeature> extra, uint32_t pipes = 1) {
  VivGc3dCaps c;
  c.halti = halti;
  c.model = 0x2000;
  c.pixel_pipes = pipes;
  c.features.set(MesaFeature::FastClear);
  for (MesaFeature f : extra) c.features.set(f);
  return c;
}
VivGc3dCaps blt_core(std::initializer_list<MesaFeature> extra = {}) {
  VivGc3dCaps c = core(5, extra);
  c.features.set(MesaFeature::BltEngine);
  return c;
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

void fill_pattern(FakeVivGcCopyEngines& e, uint32_t address, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) e.at(address + i)[0] = static_cast<uint8_t>(i * 7 + (i >> 8) * 13 + 1);
}

uint32_t pixel32(FakeVivGcCopyEngines& e, uint32_t address) {
  uint32_t v;
  memcpy(&v, e.at(address), 4);
  return v;
}

// --- Formats.
void test_formats() {
  const VivGc3dCaps rs = core(0, {});
  CHECK(rs_format_of(rs, kFormatB8g8r8a8Unorm).value() == reg::kRsFormatA8r8g8b8);
  CHECK(rs_format_of(rs, kFormatB5g6r5Unorm).value() == reg::kRsFormatR5g6b5);
  CHECK(!rs_format_of(rs, kFormatR8Unorm).has_value());                     // no RS code
  CHECK(!rs_format_of(rs, kFormatZ16Unorm).has_value());                    // RS D16 needs HALTI5
  CHECK(!rs_format_of(rs, kFormatCount).has_value());
  CHECK(!rs_format_of(blt_core(), kFormatB8g8r8a8Unorm).has_value());       // BLT cores have no RS
  CHECK(blt_format_of(blt_core(), kFormatR8Unorm).value() == reg::kBltFormatR8);
  CHECK(!blt_format_of(rs, kFormatR8Unorm).has_value());
  CHECK(rs_clear_format(rs, 2).value() == reg::kRsFormatA4r4g4b4 && rs_clear_format(rs, 4).value() == reg::kRsFormatA8r8g8b8);
  CHECK(!rs_clear_format(rs, 1).has_value() && rs_clear_format(core(0, {MesaFeature::S8}), 1).value() == reg::kRsFormatS8);
  CHECK(!rs_clear_format(core(1, {}), 8).has_value() && rs_clear_format(core(2, {}), 8).value() == reg::kRsFormat64bppClear);
  CHECK(!rs_clear_format(core(5, {}), 16).has_value() && !rs_clear_format(rs, 3).has_value());
  CHECK(blt_converts(reg::kBltFormatA8r8g8b8, reg::kBltFormatR5g6b5) && blt_converts(reg::kBltFormatR8, reg::kBltFormatA2r10g10b10));
  CHECK(!blt_converts(reg::kBltFormatA8, reg::kBltFormatR8) && blt_converts(reg::kBltFormatA8, reg::kBltFormatA8));
  CHECK(rs_dual_pipe(core(0, {}, 2)) && !rs_dual_pipe(core(0, {MesaFeature::SingleBuffer}, 2)) && !rs_dual_pipe(core(0, {})));
}

VivGcRsOp copy_op(uint32_t src, Tiling src_tiling, uint32_t dst, Tiling dst_tiling, uint32_t width, uint32_t height, uint32_t bpp = 4) {
  VivGcRsOp op;
  op.source = {src, src_tiling, width * bpp, height, bpp == 4 ? reg::kRsFormatA8r8g8b8 : reg::kRsFormatA4r4g4b4, TsMode::Mode128B};
  op.dest = {dst, dst_tiling, width * bpp, height, op.source.format, TsMode::Mode128B};
  op.width = width;
  op.height = height;
  return op;
}

// Runs `w`'s stream through the FE model and replays it into `e`.
bool execute(FakeVivGcStream& s, const VivGcCommandWriter& w, FakeVivGcCopyEngines& e) {
  if (!s.run(w)) return false;
  e.replay(s.fe.writes);
  for (const std::string& v : e.violations) printf("  engines: %s\n", v.c_str());
  return e.violations.empty();
}

// Every pixel of the linear source sits where `dst_layout` puts it.
bool same_pixels(FakeVivGcCopyEngines& e, uint32_t src, uint32_t dst, uint32_t dst_layout, uint32_t width, uint32_t height) {
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      const uint64_t so = FakeVivGcCopyEngines::offset_of(FakeVivGcCopyEngines::kLinear, x, y, 4, width * 4);
      const uint64_t d = FakeVivGcCopyEngines::offset_of(dst_layout, x, y, 4, width * 4);
      if (pixel32(e, src + static_cast<uint32_t>(so)) != pixel32(e, dst + static_cast<uint32_t>(d))) {
        printf("  pixel %u,%u differs\n", x, y);
        return false;
      }
    }
  return true;
}

// --- RS copies.
void test_rs_tile_single_pipe() {
  const VivGc3dCaps caps = core(0, {MesaFeature::Has2bitpertile});
  FakeVivGcStream s;
  FakeVivGcCopyEngines e;
  const uint32_t src = kMem, dst = kMem + 0x10000;
  fill_pattern(e, src, 64 * 8 * 4);
  VivGcCommandWriter w = s.writer();
  CHECK(emit_rs_copy(w, caps, copy_op(src, Tiling::Linear, dst, Tiling::Tiled, 64, 8), nullptr));
  CHECK(execute(s, w, e));
  CHECK(e.rs_operations == 1);
  CHECK(same_pixels(e, src, dst, FakeVivGcCopyEngines::kTiled, 64, 8));
  // The pre-RS flush, the source TS off, then the RS states on the single-address path.
  CHECK(s.find(reg::kGlFlushCache) >= 0 && s.find(reg::kGlFlushCache) < s.find(reg::kRsConfig));
  CHECK(s.find(reg::kGlSemaphoreToken) < s.find(reg::kRsConfig) && s.find(reg::kTsMemConfig) < s.find(reg::kRsKicker));
  CHECK(state(s, reg::kTsMemConfig) == 0 && state(s, reg::kTsFlushCache) == 1);
  CHECK(state(s, reg::kRsSourceAddr) == src && state(s, reg::kRsDestAddr) == dst && s.find(reg::kRsPipeSourceAddr.at(0)) < 0);
  CHECK(state(s, reg::kRsSourceStride) == 256 && state(s, reg::kRsDestStride) == 1024);   // the tiled stride is 4 x the row
  CHECK(state(s, reg::kRsConfig) == (reg::kRsFormatA8r8g8b8 | reg::kRsFormatA8r8g8b8 << 8 | reg::kRsConfig_DestTiled.mask()));
  CHECK(state(s, reg::kRsWindowSize) == (64 | 8u << 16));
  CHECK(state(s, reg::kRsDither.at(0)) == 0xFFFFFFFF && state(s, reg::kRsDither.at(1)) == 0xFFFFFFFF);
  CHECK(state(s, reg::kRsClearControl) == 0 && state(s, reg::kRsKicker) == kRsKick && s.find(reg::kRsSingleBuffer) < 0);

  // Back again: untile into a third buffer, equal to the source.
  FakeVivGcStream s2;
  VivGcCommandWriter w2 = s2.writer();
  const uint32_t back = kMem + 0x20000;
  CHECK(emit_rs_copy(w2, caps, copy_op(dst, Tiling::Tiled, back, Tiling::Linear, 64, 8), nullptr));
  CHECK(execute(s2, w2, e));
  CHECK(memcmp(e.at(src), e.at(back), 64 * 8 * 4) == 0);
}

void test_rs_super_tiled() {
  const VivGc3dCaps caps = core(0, {MesaFeature::SuperTiled});
  FakeVivGcStream s;
  FakeVivGcCopyEngines e;
  const uint32_t src = kMem, dst = kMem + 0x40000;
  fill_pattern(e, src, 128 * 64 * 4);
  VivGcCommandWriter w = s.writer();
  CHECK(emit_rs_copy(w, caps, copy_op(src, Tiling::Linear, dst, Tiling::SuperTiled, 128, 64), nullptr));
  CHECK(execute(s, w, e));
  CHECK(same_pixels(e, src, dst, FakeVivGcCopyEngines::kSuper, 128, 64));
  CHECK(state(s, reg::kRsDestStride) == (128 * 4 * 4 | reg::kRsDestStride_Tiling.mask()));
  CHECK((state(s, reg::kRsDestStride) & reg::kRsDestStride_SuperTiledNew.mask()) == 0);
}

void test_rs_dual_pipe() {
  const VivGc3dCaps caps = core(0, {}, 2);
  {
    FakeVivGcStream s;
    FakeVivGcCopyEngines e(2, true);
    const uint32_t src = kMem, dst = kMem + 0x10000;
    fill_pattern(e, src, 64 * 16 * 4);
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_copy(w, caps, copy_op(src, Tiling::Linear, dst, Tiling::Tiled, 64, 16), nullptr));
    CHECK(execute(s, w, e));
    CHECK(same_pixels(e, src, dst, FakeVivGcCopyEngines::kTiled, 64, 16));
    CHECK(state(s, reg::kRsWindowSize) == (64 | 8u << 16));                  // half the height per pipe
    CHECK(state(s, reg::kRsPipeOffset.at(0)) == 0 && state(s, reg::kRsPipeOffset.at(1)) == 8u << 16);
    CHECK(state(s, reg::kRsPipeSourceAddr.at(1)) == src && state(s, reg::kRsPipeDestAddr.at(1)) == dst);
    CHECK(s.find(reg::kRsSourceAddr) < 0);
  }
  {
    // A height of 12 does not split: the whole window on both pipes from the origin.
    FakeVivGcStream s;
    FakeVivGcCopyEngines e(2, true);
    fill_pattern(e, kMem, 64 * 12 * 4);
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_copy(w, caps, copy_op(kMem, Tiling::Linear, kMem + 0x10000, Tiling::Tiled, 64, 12), nullptr));
    CHECK(execute(s, w, e));
    CHECK(state(s, reg::kRsWindowSize) == (64 | 12u << 16) && state(s, reg::kRsPipeOffset.at(1)) == 0);
    CHECK(same_pixels(e, kMem, kMem + 0x10000, FakeVivGcCopyEngines::kTiled, 64, 12));
  }
  {
    // Downsampling vertically needs 16: a height of 8 does not split.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcRsOp op = copy_op(kMem, Tiling::Tiled, kMem + 0x10000, Tiling::Linear, 64, 8);
    op.downsample_x = op.downsample_y = true;
    CHECK(emit_rs(w, caps, op));
    CHECK(s.run(w) && state(s, reg::kRsWindowSize) == (64 | 8u << 16));
    CHECK((state(s, reg::kRsConfig) & (reg::kRsConfig_DownsampleX.mask() | reg::kRsConfig_DownsampleY.mask())) ==
          (reg::kRsConfig_DownsampleX.mask() | reg::kRsConfig_DownsampleY.mask()));
  }
  {
    // A split destination: pipe 1's half at base + stride x padded_height / 2, MULTI set, the tiles alternating between the bases.
    FakeVivGcStream s;
    FakeVivGcCopyEngines e(2, true);
    const uint32_t src = kMem, dst = kMem + 0x10000;
    fill_pattern(e, src, 64 * 16 * 4);
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_copy(w, caps, copy_op(src, Tiling::Linear, dst, Tiling::SplitTiled, 64, 16), nullptr));
    CHECK(execute(s, w, e));
    CHECK(state(s, reg::kRsPipeDestAddr.at(1)) == dst + 64 * 4 * 16 / 2);
    CHECK((state(s, reg::kRsDestStride) & reg::kRsDestStride_Multi.mask()) != 0);
    bool all = true;
    for (uint32_t y = 0; y < 16; ++y)
      for (uint32_t x = 0; x < 64; ++x) {
        const uint64_t unsplit = FakeVivGcCopyEngines::offset_of(FakeVivGcCopyEngines::kTiled, x, y, 4, 256);
        const uint64_t tile = unsplit / 64;
        const uint32_t base = tile % 2 ? dst + 64 * 4 * 8 : dst;
        const uint32_t at = base + static_cast<uint32_t>((tile / 2) * 64 + unsplit % 64);
        all &= pixel32(e, at) == pixel32(e, src + y * 256 + x * 4);
      }
    CHECK(all);
  }
}

void test_rs_core_variants() {
  {
    // RS_NEW_BASEADDR on one pipe: the per-pipe address states, one pipe.
    FakeVivGcStream s;
    FakeVivGcCopyEngines e(1, true);
    fill_pattern(e, kMem, 64 * 4 * 4);
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_copy(w, core(0, {MesaFeature::RsNewBaseaddr}), copy_op(kMem, Tiling::Linear, kMem + 0x8000, Tiling::Tiled, 64, 4), nullptr));
    CHECK(execute(s, w, e));
    CHECK(state(s, reg::kRsPipeSourceAddr.at(0)) == kMem && s.find(reg::kRsPipeSourceAddr.at(1)) < 0 && s.find(reg::kRsSourceAddr) < 0);
    CHECK(same_pixels(e, kMem, kMem + 0x8000, FakeVivGcCopyEngines::kTiled, 64, 4));
  }
  {
    // SINGLE_BUFFER: RS_SINGLE_BUFFER ENABLE right before the kick, 0 right after.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs(w, core(2, {MesaFeature::SingleBuffer}, 2), copy_op(kMem, Tiling::Linear, kMem + 0x8000, Tiling::Tiled, 64, 8)));
    CHECK(s.run(w));
    const int kick = s.find(reg::kRsKicker);
    CHECK(kick > 0 && s.fe.writes[kick - 1] == std::make_pair(reg::kRsSingleBuffer, reg::kRsSingleBuffer_Enable.mask()));
    CHECK(s.fe.writes[kick + 1] == std::make_pair(reg::kRsSingleBuffer, 0u));
    CHECK(state(s, reg::kRsWindowSize) == (64 | 8u << 16));   // SINGLE_BUFFER cores do not split the window
  }
  {
    // DOWNSAMPLE_ONE_SAMPLE without SINGLE_BUFFER; SMALL_MSAA puts the source in TS mode 256B when downsampling.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcRsOp op = copy_op(kMem, Tiling::Tiled, kMem + 0x8000, Tiling::Linear, 64, 8);
    op.downsample_x = true;
    op.downsample_one_sample = true;
    op.aa = 1;
    op.endian = 2;
    CHECK(emit_rs(w, core(2, {MesaFeature::SmallMsaa}), op));
    CHECK(s.run(w));
    CHECK(state(s, reg::kRsSingleBuffer) == 0 && count_writes(s, reg::kRsSingleBuffer) == 2);
    CHECK(s.fe.writes[s.find(reg::kRsKicker) - 1].second == reg::kRsSingleBuffer_DownsampleOneSample.mask());
    CHECK((state(s, reg::kRsSourceStride) & reg::kRsSourceStride_TsMode.mask()) != 0);
    CHECK(state(s, reg::kRsExtraConfig) == (reg::kRsExtraConfig_Aa.place(1) | reg::kRsExtraConfig_Endian.place(2)));
  }
  {
    // CACHE128B256BPERLINE: SUPER_TILED_NEW on super-tiled sides and the source's TS mode.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcRsOp op = copy_op(kMem, Tiling::SuperTiled, kMem + 0x40000, Tiling::SuperTiled, 64, 64);
    op.source.ts_mode = TsMode::Mode256B;
    CHECK(emit_rs(w, core(5, {MesaFeature::Cache128b256bperline}), op));
    CHECK(s.run(w));
    const uint32_t ss = state(s, reg::kRsSourceStride), ds = state(s, reg::kRsDestStride);
    CHECK((ss & reg::kRsSourceStride_SuperTiledNew.mask()) && (ss & reg::kRsSourceStride_TsMode.mask()) && (ss & reg::kRsSourceStride_Tiling.mask()));
    CHECK((ds & reg::kRsDestStride_SuperTiledNew.mask()) && (ds & reg::kRsDestStride_Tiling.mask()));
  }
}

void test_rs_source_ts() {
  const VivGc3dCaps caps = core(0, {});
  FakeVivGcStream s;
  VivGcCommandWriter w = s.writer();
  VivGcRsSourceTs ts{0x2000000, 0x3000000, 0x1122334455667788ull, true, 3, true};
  CHECK(emit_rs_copy(w, caps, copy_op(kMem, Tiling::Tiled, kMem + 0x8000, Tiling::Linear, 64, 8), &ts));
  CHECK(s.run(w));
  CHECK(s.find(reg::kTsFlushCache) < s.find(reg::kTsMemConfig) && s.find(reg::kTsColorClearValueExt) < s.find(reg::kRsKicker));
  CHECK(state(s, reg::kTsMemConfig) == (reg::kTsMemConfig_ColorFastClear.mask() | reg::kTsMemConfig_64bppFormat.mask() |
                                         reg::kTsMemConfig_ColorCompression.mask() | reg::kTsMemConfig_ColorCompressionFormat.place(3)));
  CHECK(state(s, reg::kTsColorStatusBase) == 0x2000000 && state(s, reg::kTsColorSurfaceBase) == 0x3000000);
  CHECK(state(s, reg::kTsColorClearValue) == 0x55667788 && state(s, reg::kTsColorClearValueExt) == 0x11223344);
  VivGc3dCaps no_fc;
  no_fc.halti = 0;
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_rs_source_ts(w2, no_fc, &ts) && !w2.ok());
  VivGcCommandWriter w3 = s.writer();
  ts.compression_format = 0xF;
  CHECK(!emit_rs_source_ts(w3, caps, &ts));
  VivGcCommandWriter w4 = s.writer();
  CHECK(emit_rs_source_ts(w4, no_fc, nullptr));   // TS off needs no feature
}

// --- RS clears.
void test_rs_clear() {
  const VivGc3dCaps caps = core(2, {});
  {
    FakeVivGcStream s;
    FakeVivGcCopyEngines e;
    VivGcCommandWriter w = s.writer();
    VivGcRsClear c{kMem + 0x1000, Tiling::Tiled, 64 * 4, 64, 8, 4, 0xAABBCCDDAABBCCDDull, 0xFFFF};
    CHECK(emit_rs_clear(w, caps, c));
    CHECK(execute(s, w, e));
    bool all = true;
    for (uint32_t i = 0; i < 64 * 8; ++i) all &= pixel32(e, kMem + 0x1000 + 4 * i) == 0xAABBCCDD;
    CHECK(all && pixel32(e, kMem + 0x1000 + 64 * 8 * 4) == 0 && pixel32(e, kMem + 0xFFC) == 0);
    CHECK(state(s, reg::kRsClearControl) == (0xFFFF | reg::kRsClearControl_Mode_Enabled1 << 16));
    CHECK(state(s, reg::kRsFillValue.at(0)) == 0xAABBCCDD && state(s, reg::kRsFillValue.at(3)) == 0xAABBCCDD);
    CHECK(state(s, reg::kRsConfig) == (reg::kRsFormatA8r8g8b8 | reg::kRsConfig_SourceTiled.mask() | reg::kRsFormatA8r8g8b8 << 8 |
                                       reg::kRsConfig_DestTiled.mask()));
    CHECK(s.find(reg::kGlFlushCache) < s.find(reg::kRsConfig));
  }
  {
    // 8-byte pixels on HALTI2: 64BPP_CLEAR with FILL low, high, low, high.
    FakeVivGcStream s;
    FakeVivGcCopyEngines e;
    VivGcCommandWriter w = s.writer();
    VivGcRsClear c{kMem, Tiling::Linear, 16 * 8, 16, 4, 8, 0x0102030405060708ull, 0xFFFF};
    CHECK(emit_rs_clear(w, caps, c));
    CHECK(execute(s, w, e));
    CHECK(state(s, reg::kRsFillValue.at(0)) == 0x05060708 && state(s, reg::kRsFillValue.at(1)) == 0x01020304);
    CHECK(state(s, reg::kRsFillValue.at(2)) == 0x05060708 && state(s, reg::kRsFillValue.at(3)) == 0x01020304);
    uint64_t first, last;
    memcpy(&first, e.at(kMem), 8);
    memcpy(&last, e.at(kMem + 16 * 4 * 8 - 8), 8);
    CHECK(first == 0x0102030405060708ull && last == first);
    CHECK((state(s, reg::kRsConfig) & 0x1F) == reg::kRsFormat64bppClear);
  }
  {
    // A depth-only mask, 16-bit pixels.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcRsClear c{kMem, Tiling::Tiled, 32 * 2, 32, 4, 2, 0x12341234, 0xEEEE};
    CHECK(emit_rs_clear(w, core(0, {}), c));
    CHECK(s.run(w) && state(s, reg::kRsClearControl) == (0xEEEE | 1u << 16) && (state(s, reg::kRsConfig) & 0x1F) == reg::kRsFormatA4r4g4b4);
  }
  // Refused: padded sizes the RS cannot take, a bpp without a clear format, a BLT core, a mask beyond 16 bits.
  FakeVivGcStream s;
  auto refused = [&](const VivGc3dCaps& c, const VivGcRsClear& clear) {
    VivGcCommandWriter w = s.writer();
    return !emit_rs_clear(w, c, clear) && !w.ok();
  };
  CHECK(refused(caps, {kMem, Tiling::Tiled, 80, 20, 8, 4, 0, 0xFFFF}));   // 20 wide: linear fallback, still not a multiple of 16
  CHECK(refused(caps, {kMem, Tiling::Tiled, 256, 64, 6, 4, 0, 0xFFFF}));  // 6 high
  CHECK(refused(caps, {kMem, Tiling::Tiled, 256, 64, 8, 16, 0, 0xFFFF}));
  CHECK(refused(core(1, {}), {kMem, Tiling::Linear, 128, 16, 4, 8, 0, 0xFFFF}));
  CHECK(refused(blt_core(), {kMem, Tiling::Tiled, 256, 64, 8, 4, 0, 0xFFFF}));
  CHECK(refused(caps, {kMem, Tiling::Tiled, 256, 64, 8, 4, 0, 0x10000}));
}

void test_rs_ts_fill() {
  const VivGc3dCaps caps = core(0, {MesaFeature::Has2bitpertile});
  {
    FakeVivGcStream s;
    FakeVivGcCopyEngines e;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_ts_fill(w, caps, kMem + 0x400, 1024, 0x55555555));
    CHECK(execute(s, w, e));
    bool all = true;
    for (uint32_t i = 0; i < 1024; i += 4) all &= pixel32(e, kMem + 0x400 + i) == 0x55555555;
    CHECK(all && pixel32(e, kMem + 0x800) == 0 && pixel32(e, kMem + 0x3FC) == 0);
    CHECK(state(s, reg::kRsWindowSize) == (16 | 16u << 16) && state(s, reg::kRsDestStride) == 0x100);
    CHECK(state(s, reg::kRsClearControl) == (0xFFFF | 1u << 16));
  }
  {
    // Two pipes: the 16 rows split 8 / 8.
    FakeVivGcStream s;
    FakeVivGcCopyEngines e(2, true);
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_ts_fill(w, core(0, {}, 2), kMem, 1024, 0x11111111));
    CHECK(execute(s, w, e));
    bool all = true;
    for (uint32_t i = 0; i < 1024; i += 4) all &= pixel32(e, kMem + i) == 0x11111111;
    CHECK(all && pixel32(e, kMem + 1024) == 0 && state(s, reg::kRsWindowSize) == (16 | 8u << 16));
  }
  {
    // A TS size that is not a multiple of 0x40 rounds up to whole rows of 4.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_ts_fill(w, caps, kMem, 0x41, 0x55555555));
    CHECK(s.run(w) && state(s, reg::kRsWindowSize) == (16 | 4u << 16));
  }
  FakeVivGcStream s;
  VivGcCommandWriter w1 = s.writer();
  VivGc3dCaps no_fc;
  CHECK(!emit_rs_ts_fill(w1, no_fc, kMem, 1024, 0));
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_rs_ts_fill(w2, caps, kMem, 0, 0));
  VivGcCommandWriter w3 = s.writer();
  CHECK(!emit_rs_ts_fill(w3, caps, kMem, uint64_t{0x40} * 0x10000, 0));   // 65536 rows: beyond the window field
  VivGcCommandWriter w4 = s.writer();
  CHECK(emit_rs_ts_fill(w4, caps, kMem, uint64_t{0x40} * 0xFFFC, 0));
}

void test_rs_inplace() {
  const VivGc3dCaps caps = core(3, {MesaFeature::SingleBuffer});
  VivGcRsInplace op;
  op.surface = {kMem, Tiling::SuperTiled, 256 * 4, 256, reg::kRsFormatA8r8g8b8, TsMode::Mode128B};
  op.tile_count = 256 * 256 / 16;
  op.ts_valid = true;
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_rs_inplace(w, caps, op));
    CHECK(s.run(w) && s.fe.writes.size() == 3);
    CHECK(s.fe.writes[0] == std::make_pair(reg::kRsExtraConfig, 0u));
    CHECK(s.fe.writes[1] == std::make_pair(reg::kRsSourceStride, 256u * 4 * 4 | reg::kRsSourceStride_Tiling.mask()));
    CHECK(s.fe.writes[2] == std::make_pair(reg::kRsKickerInplace, 4096u));
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGc3dCaps cache = caps;
    cache.features.set(MesaFeature::Cache128b256bperline);
    VivGcRsInplace o = op;
    o.surface.ts_mode = TsMode::Mode256B;
    CHECK(emit_rs_inplace(w, cache, o));
    CHECK(s.run(w) && state(s, reg::kRsExtraConfig) == reg::kRsExtraConfig_TsMode.mask());
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcRsInplace o = op;
    o.ts_valid = false;
    CHECK(emit_rs_inplace(w, caps, o) && w.position() == 0);
  }
  FakeVivGcStream s;
  auto refused = [&](const VivGc3dCaps& c, const VivGcRsInplace& o) {
    VivGcCommandWriter w = s.writer();
    return !emit_rs_inplace(w, c, o) && !w.ok();
  };
  CHECK(refused(core(3, {}), op));
  VivGcRsInplace o = op;
  o.surface.tiling = Tiling::Tiled;
  CHECK(refused(caps, o));
  o = op;
  o.compressed = true;
  CHECK(refused(caps, o));
  o = op;
  o.tile_count = 0;
  CHECK(refused(caps, o));
  o = op;
  o.surface.ts_mode = TsMode::Mode256B;
  CHECK(refused(caps, o));
}

void test_rs_refusals() {
  const VivGc3dCaps caps = core(0, {});
  FakeVivGcStream s;
  auto refused = [&](const VivGc3dCaps& c, const VivGcRsOp& op) {
    VivGcCommandWriter w = s.writer();
    return !emit_rs(w, c, op) && !w.ok() && w.position() == 0;
  };
  const VivGcRsOp good = copy_op(kMem, Tiling::Linear, kMem + 0x8000, Tiling::Tiled, 64, 8);
  VivGcCommandWriter ok = s.writer();
  CHECK(emit_rs(ok, caps, good));
  CHECK(refused(blt_core(), good));
  VivGcRsOp op = good;
  op.width = 72;
  CHECK(refused(caps, op));
  op = good;
  op.width = 0;
  CHECK(refused(caps, op));
  op = good;
  op.height = 6;
  CHECK(refused(caps, op));
  op = good;
  op.height = 0;
  CHECK(refused(caps, op));
  op = good;
  op.width = 0x10010;
  CHECK(refused(caps, op));
  op = good;
  op.source.format = reg::kRsFormatS8;
  CHECK(refused(caps, op));
  op = good;
  op.dest.format = 0x20;
  CHECK(refused(caps, op));
  op = good;
  op.source.format = op.dest.format = reg::kRsFormat64bppClear;
  op.clear_mode = 1;
  op.clear_bits = 0xFFFF;
  CHECK(refused(core(1, {}), op));
  op.clear_mode = 0;
  CHECK(refused(core(2, {}), op));   // 64BPP_CLEAR outside a clear
  op = good;
  op.dest.tiling = Tiling::SplitTiled;
  CHECK(refused(caps, op));                                          // one pipe
  CHECK(refused(core(0, {MesaFeature::SingleBuffer}, 2), op));      // SINGLE_BUFFER
  op = good;
  op.dest.ts_mode = TsMode::Mode256B;
  CHECK(refused(caps, op));
  op = good;
  op.aa = 4;
  CHECK(refused(caps, op));
  op = good;
  op.endian = 4;
  CHECK(refused(caps, op));
  op = good;
  op.clear_mode = 4;
  CHECK(refused(caps, op));
  op = good;
  op.clear_bits = 0x10000;
  CHECK(refused(caps, op));
  op = good;
  op.source.stride = 0x40000;   // linear: beyond the 18-bit field
  CHECK(refused(caps, op));
  op = good;
  op.dest.stride = 0x10000;     // tiled: 4 x 0x10000 beyond the field
  CHECK(refused(caps, op));
  op = good;
  op.dest.tiling = Tiling::SplitTiled;
  op.dest.address = 0xFFFFF000;
  op.dest.padded_height = 0x10000;
  CHECK(refused(core(0, {}, 2), op));   // pipe 1's half beyond 4 GiB
  // A copy refuses a clear mode.
  op = good;
  op.clear_mode = 1;
  VivGcCommandWriter w = s.writer();
  CHECK(!emit_rs_copy(w, caps, op, nullptr) && !w.ok());
}

// --- BLT.
VivGcBltImage blt_image(uint32_t address, Tiling tiling, uint32_t width, uint32_t bpp = 4, uint32_t format = reg::kBltFormatA8r8g8b8) {
  VivGcBltImage i;
  i.address = address;
  i.tiling = tiling;
  i.stride = width * bpp;
  i.bpp = bpp;
  i.format = format;
  return i;
}

void test_blt_clear() {
  const VivGc3dCaps caps = blt_core();
  {
    FakeVivGcStream s;
    FakeVivGcCopyEngines e;
    VivGcCommandWriter w = s.writer();
    VivGcBltClear c{blt_image(kMem, Tiling::Tiled, 64), 8, 4, 16, 8, 0xCAFEF00Dull, ~uint64_t{0}};
    CHECK(emit_blt_prepare(w, caps));
    CHECK(emit_blt_clear(w, caps, c));
    CHECK(emit_blt_clear_finish(w, caps, false));
    CHECK(execute(s, w, e));
    CHECK(e.blt_operations == 1);
    bool inside = true, outside = true;
    for (uint32_t y = 0; y < 16; ++y)
      for (uint32_t x = 0; x < 64; ++x) {
        const uint32_t v = pixel32(e, kMem + static_cast<uint32_t>(FakeVivGcCopyEngines::offset_of(FakeVivGcCopyEngines::kTiled, x, y, 4, 256)));
        const bool in = x >= 8 && x < 24 && y >= 4 && y < 12;
        if (in) inside &= v == 0xCAFEF00D;
        else outside &= v == 0;
      }
    CHECK(inside && outside);
    CHECK(state(s, reg::kBltConfig) == reg::kBltConfig_ClearBpp.place(3));
    CHECK(state(s, reg::kBltDestStride) == (256 | reg::kBltFormatA8r8g8b8 << 21 | reg::kBltTilingTiled << 29));
    CHECK(state(s, reg::kBltSrcStride) == state(s, reg::kBltDestStride) && state(s, reg::kBltSrcAddr) == kMem);
    // No TS: compression format NONE (0xF) in the config, identity swizzle.
    CHECK(state(s, reg::kBltDestConfig) == (0xF0u | 1u << 11 | 2u << 13 | 3u << 15));
    CHECK(s.find(reg::kBltDestTs) < 0 && s.find(reg::kBltSrcTs) < 0);
    // Prepare first, finish: the stall inside its BLT bracket, then GL_FLUSH_CACHE COLOR.
    CHECK(s.fe.writes[0] == std::make_pair(reg::kGlFlushCache, kBltFlushAll));
    CHECK(s.fe.writes.back() == std::make_pair(reg::kGlFlushCache, kBltFlushColor));
    CHECK(s.find(reg::kGlStallToken) > s.find(reg::kBltCommand));
  }
  {
    // A fast clear (TS) of a super-tiled 8-byte image: both TS pairs, CLEAR_BPP 7, the 64-bpp flags.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcBltImage d = blt_image(kMem, Tiling::SuperTiled, 64, 8, reg::kBltFormatA16r16g16b16);
    d.ts = true;
    d.ts_address = 0x5000000;
    d.ts_clear_value = 0x0123456789ABCDEFull;
    d.compressed = true;
    d.compression_format = 2;
    VivGcBltClear c{d, 0, 0, 64, 64, 0x0123456789ABCDEFull, ~uint64_t{0}};
    CHECK(emit_blt_clear(w, caps, c));
    CHECK(emit_blt_clear_finish(w, caps, true));
    CHECK(s.run(w));
    CHECK(state(s, reg::kBltConfig) == reg::kBltConfig_ClearBpp.place(7));
    CHECK(state(s, reg::kBltDestTs) == 0x5000000 && state(s, reg::kBltSrcTs) == 0x5000000);
    CHECK(state(s, reg::kBltDestTsClearValue0) == 0x89ABCDEF && state(s, reg::kBltSrcTsClearValue1) == 0x01234567);
    const uint32_t dc = state(s, reg::kBltDestConfig), sc = state(s, reg::kBltSrcConfig);
    CHECK((dc & 0xF3) == (1 | 2 | 0x20) && (dc & reg::kBltDestImageConfig64bppFormat) && (dc & reg::kBltDestImageConfigToSuperTiled));
    CHECK((sc & reg::kBltSrcImageConfig64bppFormat) && (sc & reg::kBltSrcImageConfigFromSuperTiled));
    CHECK(state(s, reg::kBltClearColor1) == 0x01234567 && state(s, reg::kBltClearBits1) == 0xFFFFFFFF);
    CHECK(s.fe.writes.back() == std::make_pair(reg::kGlFlushCache, kBltFlushAll));
    CHECK(state(s, reg::kBltEnable) == 0);
  }
  FakeVivGcStream s;
  auto refused = [&](const VivGc3dCaps& c, const VivGcBltClear& clear) {
    VivGcCommandWriter w = s.writer();
    return !emit_blt_clear(w, c, clear) && !w.ok() && w.position() == 0;
  };
  const VivGcBltClear good{blt_image(kMem, Tiling::Tiled, 64), 0, 0, 16, 16, 0, ~uint64_t{0}};
  CHECK(refused(core(2, {}), good));
  VivGcBltClear c = good;
  c.dest.bpp = 3;
  CHECK(refused(caps, c));
  c = good;
  c.width = 0;
  CHECK(refused(caps, c));
  c = good;
  c.x = 0x10000;
  CHECK(refused(caps, c));
  c = good;
  c.dest.tiling = Tiling::SplitSuperTiled;
  CHECK(refused(caps, c));
  c = good;
  c.dest.ts = true;
  VivGc3dCaps no_fc = caps;
  no_fc.features.clear(MesaFeature::FastClear);
  CHECK(refused(no_fc, c));
  c = good;
  c.dest.stride = 0x100000;
  CHECK(refused(caps, c));
  c = good;
  c.dest.format = 0x40;
  CHECK(refused(caps, c));
  c = good;
  c.dest.downsample_x = true;
  CHECK(refused(caps, c));
  c = good;
  c.dest.ts = true;
  c.dest.compressed = true;
  c.dest.compression_format = 0xF;
  CHECK(refused(caps, c));
  VivGcCommandWriter w1 = s.writer();
  CHECK(!emit_blt_prepare(w1, core(2, {})));
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_blt_clear_finish(w2, core(2, {}), true));
}

void test_blt_copy() {
  const VivGc3dCaps caps = blt_core();
  {
    // Linear -> super-tiled, flipped vertically.
    FakeVivGcStream s;
    FakeVivGcCopyEngines e;
    const uint32_t src = kMem, dst = kMem + 0x40000;
    fill_pattern(e, src, 64 * 64 * 4);
    VivGcCommandWriter w = s.writer();
    VivGcBltCopy c;
    c.source = blt_image(src, Tiling::Linear, 64);
    c.dest = blt_image(dst, Tiling::SuperTiled, 64);
    c.width = 64;
    c.height = 64;
    c.flip_y = true;
    CHECK(emit_blt_copy(w, caps, c));
    CHECK(execute(s, w, e));
    bool all = true;
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 64; ++x) {
        const uint64_t d = FakeVivGcCopyEngines::offset_of(FakeVivGcCopyEngines::kSuper, x, 63 - y, 4, 256);
        all &= pixel32(e, dst + static_cast<uint32_t>(d)) == pixel32(e, src + y * 256 + x * 4);
      }
    CHECK(all);
    CHECK(state(s, reg::kBltUnk140a0) == 0x00040004 && state(s, reg::kBltUnk1409c) == 0x00400040);
    CHECK(state(s, reg::kBltUnk14058) == 0xFFFFFFFF && state(s, reg::kBltUnk1405c) == 0xFFFFFFFF);
    CHECK(state(s, reg::kBltSwizzle) == (0 | 1u << 3 | 2u << 6 | 3u << 9 | 0u << 12 | 1u << 15 | 2u << 18 | 3u << 21));
    CHECK((state(s, reg::kBltDestConfig) & (reg::kBltDestImageConfigUnk22 | reg::kBltDestImageConfigFlipY)) ==
          (reg::kBltDestImageConfigUnk22 | reg::kBltDestImageConfigFlipY));
    CHECK(s.find(reg::kBltSrcTs) < 0);
  }
  {
    // A sub-rectangle with a source TS, endians, a conversion and a swizzle with ZERO / ONE.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcBltCopy c;
    c.source = blt_image(kMem, Tiling::Tiled, 64);
    c.source.ts = true;
    c.source.ts_address = 0x6000000;
    c.source.ts_clear_value = 0xFF00FF00;
    c.source.endian = 2;
    c.source.swizzle[3] = 5;
    c.dest = blt_image(kMem + 0x10000, Tiling::Linear, 64, 2, reg::kBltFormatR5g6b5);
    c.dest.swizzle[0] = 2;
    c.dest.swizzle[2] = 0;
    c.source_x = 4;
    c.source_y = 8;
    c.dest_x = 12;
    c.dest_y = 16;
    c.width = 20;
    c.height = 4;
    c.downsample_one_sample = true;
    CHECK(emit_blt_copy(w, caps, c));
    CHECK(s.run(w));
    CHECK(state(s, reg::kBltConfig) == (reg::kBltConfig_SrcEndian.place(2) | reg::kBltConfig_DownsampleOneSample.mask()));
    CHECK(state(s, reg::kBltSrcTs) == 0x6000000 && state(s, reg::kBltSrcTsClearValue0) == 0xFF00FF00);
    CHECK(s.find(reg::kBltSrcTs) < s.find(reg::kBltSrcAddr));
    CHECK(state(s, reg::kBltSrcPos) == (4 | 8u << 16) && state(s, reg::kBltDestPos) == (12 | 16u << 16));
    CHECK(state(s, reg::kBltImageSize) == (20 | 4u << 16));
    CHECK(reg::kBltSwizzle_SrcA.take(state(s, reg::kBltSwizzle)) == 5 && reg::kBltSwizzle_DestR.take(state(s, reg::kBltSwizzle)) == 2);
    CHECK((state(s, reg::kBltSrcConfig) & reg::kBltSrcImageConfigTs) != 0);
  }
  FakeVivGcStream s;
  auto refused = [&](const VivGcBltCopy& c) {
    VivGcCommandWriter w = s.writer();
    return !emit_blt_copy(w, caps, c) && !w.ok() && w.position() == 0;
  };
  VivGcBltCopy good;
  good.source = blt_image(kMem, Tiling::Linear, 64);
  good.dest = blt_image(kMem + 0x10000, Tiling::Tiled, 64);
  good.width = good.height = 16;
  VivGcBltCopy c = good;
  c.dest.ts = true;
  CHECK(refused(c));
  c = good;
  c.dest.format = reg::kBltFormatA8;
  CHECK(refused(c));
  c = good;
  c.pure_integer = true;
  c.dest.format = reg::kBltFormatX8r8g8b8;
  CHECK(refused(c));
  c = good;
  c.source.swizzle[1] = 6;
  CHECK(refused(c));
  c = good;
  c.height = 0;
  CHECK(refused(c));
  c = good;
  c.dest_y = 0x10000;
  CHECK(refused(c));
  c = good;
  c.dest.downsample_y = true;
  CHECK(refused(c));
  c = good;
  c.source.endian = 4;
  CHECK(refused(c));
  VivGcCommandWriter w = s.writer();
  CHECK(!emit_blt_copy(w, core(2, {}), good));
  c = good;
  c.pure_integer = true;
  VivGcCommandWriter w2 = s.writer();
  CHECK(emit_blt_copy(w2, caps, c));   // an integer format copied unchanged
}

void test_blt_inplace() {
  const VivGc3dCaps caps = blt_core({MesaFeature::Cache128b256bperline});
  FakeVivGcStream s;
  VivGcCommandWriter w = s.writer();
  VivGcBltInplace op{kMem, 0x7000000, 0x0000000100000002ull, TsMode::Mode256B, 8, 1024};
  CHECK(emit_blt_inplace(w, caps, op));
  CHECK(s.run(w));
  CHECK(state(s, reg::kBltConfig) == (reg::kBltConfig_InplaceTsMode.mask() | reg::kBltConfig_InplaceBoth.mask() |
                                      reg::kBltConfig_InplaceBpp.place(reg::kBltConfig_InplaceBpp_8)));
  CHECK(state(s, reg::kBltInplaceTileCount) == 1024 && state(s, reg::kBltDestTs) == 0x7000000 && state(s, reg::kBltDestAddr) == kMem);
  CHECK(state(s, reg::kBltDestTsClearValue0) == 2 && state(s, reg::kBltDestTsClearValue1) == 1);
  CHECK(state(s, reg::kBltCommand) == reg::kBltCommand_Command_Inplace && state(s, reg::kBltEnable) == 0);
  CHECK(s.fe.writes.front().first == reg::kBltEnable && s.fe.writes.front().second == 1);
  for (uint32_t bpp : {1u, 2u, 4u, 16u}) {
    VivGcCommandWriter wb = s.writer();
    op.bpp = bpp;
    CHECK(emit_blt_inplace(wb, caps, op));
  }
  auto refused = [&](const VivGc3dCaps& c, const VivGcBltInplace& o) {
    VivGcCommandWriter wr = s.writer();
    return !emit_blt_inplace(wr, c, o) && !wr.ok();
  };
  op.bpp = 3;
  CHECK(refused(caps, op));
  op.bpp = 32;
  CHECK(refused(caps, op));
  op.bpp = 0;
  CHECK(refused(caps, op));
  op.bpp = 4;
  op.tile_count = 0;
  CHECK(refused(caps, op));
  op.tile_count = 1;
  CHECK(refused(blt_core(), op));   // 256B without CACHE128B256BPERLINE
  CHECK(refused(core(2, {}), op));
}

void test_blt_mipmaps() {
  const VivGc3dCaps caps = blt_core();
  VivGcBltMipLevel levels[3] = {{kMem + 0x10000, 128}, {kMem + 0x14000, 64}, {kMem + 0x15000, 64}};
  VivGcBltMipmaps op;
  op.base = blt_image(kMem, Tiling::SuperTiled, 64);
  op.base.swizzle[0] = 2;   // ignored: the identity swizzle is used
  op.base.ts = true;
  op.base.ts_address = 0x8000000;
  op.width = 64;
  op.height = 64;
  op.levels = ArrayView<const VivGcBltMipLevel>(levels, 3);
  FakeVivGcStream s;
  VivGcCommandWriter w = s.writer();
  CHECK(emit_blt_gen_mipmaps(w, caps, op));
  CHECK(s.run(w));
  CHECK(s.fe.writes[0] == std::make_pair(reg::kGlFlushCache, kBltFlushAll));
  CHECK(s.fe.writes[1] == std::make_pair(reg::kTsFlushCache, 1u));
  CHECK(s.fe.writes[2] == std::make_pair(reg::kBltEnable, 1u));
  CHECK(s.find(reg::kBltSrcTs) < s.find(reg::kBltSrcAddr) && s.find(reg::kBltSrcAddr) < s.find(reg::kBltDestConfig));
  CHECK(state(s, reg::kBltSrcTs) == 0x8000000);
  CHECK(state(s, reg::kBltImageSize) == (64 | 64u << 16));
  CHECK(state(s, reg::kBltSwizzle) == (0 | 1u << 3 | 2u << 6 | 3u << 9 | 0u << 12 | 1u << 15 | 2u << 18 | 3u << 21));
  CHECK(state(s, reg::kBltMipAddr.at(0)) == kMem + 0x10000 && state(s, reg::kBltMipStride.at(0)) == 128);
  CHECK(state(s, reg::kBltMipAddr.at(2)) == kMem + 0x15000 && s.find(reg::kBltMipAddr.at(3)) < 0);
  CHECK(state(s, reg::kBltMipmapConfig) == (4 | reg::kBltMipmapConfig_Unk5.mask()));
  CHECK(s.find(reg::kBltMipmapConfig) < s.find(reg::kBltCommand));
  CHECK(state(s, reg::kBltCommand) == reg::kBltCommand_Command_GenMipmaps);
  CHECK(s.find(reg::kGlStallToken) > s.find(reg::kBltCommand) && state(s, reg::kBltEnable) == 0);
  CHECK((state(s, reg::kBltSrcConfig) & 0x1E00) == (1u << 11));   // identity: R 0, G 1 in the 2-bit fields
  FakeVivGcCopyEngines e;
  e.replay(s.fe.writes);
  CHECK(e.violations.empty());   // the command sits inside its bracket
  // Refusals.
  auto refused = [&](const VivGc3dCaps& c, const VivGcBltMipmaps& o) {
    VivGcCommandWriter wr = s.writer();
    return !emit_blt_gen_mipmaps(wr, c, o) && !wr.ok() && wr.position() == 0;
  };
  CHECK(refused(core(2, {}), op));
  VivGcBltMipLevel many[14] = {};
  VivGcBltMipmaps o = op;
  o.levels = ArrayView<const VivGcBltMipLevel>(many, 14);
  CHECK(refused(caps, o));
  o.levels = ArrayView<const VivGcBltMipLevel>(many, 13);
  VivGcCommandWriter w13 = s.writer();
  CHECK(emit_blt_gen_mipmaps(w13, caps, o));
  o.levels = ArrayView<const VivGcBltMipLevel>();
  CHECK(refused(caps, o));
  o = op;
  o.width = 0x10000;
  CHECK(refused(caps, o));
  o = op;
  o.base.tiling = Tiling::SplitTiled;
  CHECK(refused(caps, o));
}

void test_yuv() {
  VivGcYuvTile op;
  op.width = 640;
  op.height = 480;
  op.y = {kMem, 640};
  op.uv = {kMem + 640 * 480, 640};
  op.v = {0, 0};
  op.dest = {kMem + 0x100000, 1280};
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_yuv_tile(w, core(2, {MesaFeature::Yuv420Tiler}), op));
    CHECK(s.run(w));
    CHECK(s.fe.writes[0] == std::make_pair(reg::kGlFlushCache, reg::kGlFlushCache_Color.mask() | reg::kGlFlushCache_Depth.mask()));
    CHECK(s.find(reg::kGlStallToken) < s.find(reg::kTsFlushCache) && s.find(reg::kTsMemConfig) < s.find(reg::kYuvConfig));
    CHECK(s.fe.writes[s.find(reg::kYuvConfig)].second == (reg::kYuvConfig_SourceFormat.place(1) | 1u));
    CHECK(state(s, reg::kYuvWindowSize) == (640 | 480u << 16));
    CHECK(state(s, reg::kYuvYBase) == kMem && state(s, reg::kYuvUBase) == kMem + 640 * 480 && state(s, reg::kYuvUStride) == 640);
    CHECK(state(s, reg::kYuvDestBase) == kMem + 0x100000 && state(s, reg::kYuvDestStride) == 1280);
    CHECK(state(s, reg::kRsConfig) == 0 && state(s, reg::kRsSourceStride) == 0 && state(s, reg::kRsClearControl) == 0);
    CHECK(state(s, reg::kRsKicker) == kRsYuvKick && state(s, reg::kYuvConfig) == 0);
    CHECK(s.fe.writes.back() == std::make_pair(reg::kYuvConfig, 0u));
    // The model sees no RS kick (0xBADABEEB is the YUV tiler's).
    FakeVivGcCopyEngines e;
    e.replay(s.fe.writes);
    CHECK(e.rs_operations == 0);
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_yuv_tile(w, blt_core({MesaFeature::Yuv420Tiler}), op));
    CHECK(s.run(w));
    CHECK(state(s, reg::kBltYuvConfig) == (reg::kBltYuvConfig_SourceFormat.place(1) | 1u));
    CHECK(state(s, reg::kBltYuvWindowSize) == (640 | 480u << 16) && state(s, reg::kBltYuvSrcUaddr) == kMem + 640 * 480);
    CHECK(state(s, reg::kBltYuvDestAddr) == kMem + 0x100000 && state(s, reg::kBltYuvDestStride) == 1280);
    CHECK(state(s, reg::kBltCommand) == reg::kBltCommand_Command_YuvTile && s.find(reg::kRsKicker) < 0);
    CHECK(s.find(reg::kGlStallToken, s.find(reg::kBltCommand)) > 0 && state(s, reg::kBltEnable) == 0);
    FakeVivGcCopyEngines e;
    e.replay(s.fe.writes);
    CHECK(e.violations.empty());
  }
  FakeVivGcStream s;
  VivGcCommandWriter w1 = s.writer();
  CHECK(!emit_yuv_tile(w1, core(2, {}), op));
  VivGcYuvTile bad = op;
  bad.width = 0;
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_yuv_tile(w2, core(2, {MesaFeature::Yuv420Tiler}), bad));
  bad = op;
  bad.height = 0x10000;
  VivGcCommandWriter w3 = s.writer();
  CHECK(!emit_yuv_tile(w3, core(2, {MesaFeature::Yuv420Tiler}), bad));
}

void test_full_writer() {
  // Every operation reports a stream that ran out of room.
  uint32_t words[8] = {};
  const VivGc3dCaps rs = core(2, {MesaFeature::Yuv420Tiler});
  const VivGc3dCaps blt = blt_core({MesaFeature::Yuv420Tiler});
  VivGcCommandWriter w1(ArrayView<uint32_t>(words, 8));
  CHECK(!emit_rs_copy(w1, rs, copy_op(kMem, Tiling::Linear, kMem + 0x8000, Tiling::Tiled, 64, 8), nullptr));
  VivGcCommandWriter w2(ArrayView<uint32_t>(words, 8));
  CHECK(!emit_rs_ts_fill(w2, rs, kMem, 1024, 0));
  VivGcCommandWriter w3(ArrayView<uint32_t>(words, 8));
  CHECK(!emit_blt_clear(w3, blt, {blt_image(kMem, Tiling::Tiled, 64), 0, 0, 16, 16, 0, ~uint64_t{0}}));
  VivGcCommandWriter w4(ArrayView<uint32_t>(words, 8));
  VivGcYuvTile y;
  y.width = y.height = 16;
  CHECK(!emit_yuv_tile(w4, blt, y));
  VivGcCommandWriter w5(ArrayView<uint32_t>(words, 4));
  VivGcRsInplace in;
  in.surface = {kMem, Tiling::SuperTiled, 256, 64, reg::kRsFormatA8r8g8b8, TsMode::Mode128B};
  in.tile_count = 16;
  in.ts_valid = true;
  CHECK(!emit_rs_inplace(w5, core(2, {MesaFeature::SingleBuffer}), in));
}

// Random requests: an accepted RS operation never gives the hardware a window it cannot take, nor a split layout without its pipes.
void test_random() {
  uint64_t seed = 0x9E3779B97F4A7C15ull;
  auto next = [&seed]() {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  };
  const Tiling tilings[] = {Tiling::Linear, Tiling::Tiled, Tiling::SuperTiled, Tiling::SplitTiled, Tiling::SplitSuperTiled};
  uint32_t accepted = 0;
  for (uint32_t i = 0; i < 4000; ++i) {
    VivGc3dCaps caps = core(static_cast<int8_t>(next() % 6), {}, 1 + static_cast<uint32_t>(next() % 2));
    caps.features.words[0] = next();
    caps.features.clear(MesaFeature::BltEngine);
    VivGcRsOp op;
    op.source = {static_cast<uint32_t>(next()), tilings[next() % 5], static_cast<uint32_t>(next() % 0x20000), static_cast<uint32_t>(next() % 4096),
                 static_cast<uint32_t>(next() % 0x24), TsMode(next() % 2)};
    op.dest = {static_cast<uint32_t>(next()), tilings[next() % 5], static_cast<uint32_t>(next() % 0x20000), static_cast<uint32_t>(next() % 4096),
               static_cast<uint32_t>(next() % 0x24), TsMode(next() % 2)};
    op.width = static_cast<uint32_t>(next() % 0x12000);
    op.height = static_cast<uint32_t>(next() % 0x12000);
    if (next() % 2) op.width &= ~15u;
    if (next() % 2) op.height &= ~3u;
    op.downsample_y = next() % 2;
    op.clear_mode = static_cast<uint32_t>(next() % 5);
    op.clear_bits = static_cast<uint32_t>(next() % 0x10001);
    op.aa = static_cast<uint32_t>(next() % 5);
    uint32_t words[128];
    VivGcCommandWriter w(ArrayView<uint32_t>(words, 128));
    if (!emit_rs(w, caps, op)) continue;
    ++accepted;
    // Find RS_WINDOW_SIZE in the stream: LOAD_STATE headers carry the state index in bits 15:0.
    bool window_ok = false;
    for (uint32_t k = 0; k + 1 < w.position();) {
      const uint32_t count = (words[k] >> 16) & 0x3FF;
      CHECK((words[k] >> 27) == 1);   // the RS programs states only
      if ((words[k] & 0xFFFF) == reg::kRsWindowSize / 4 && count == 1) {
        const uint32_t width = words[k + 1] & 0xFFFF, height = words[k + 1] >> 16;
        window_ok = width != 0 && width % 16 == 0 && height != 0 && height % 4 == 0;
      }
      k += (1 + count + 1) & ~1u;
    }
    CHECK(window_ok);
    CHECK(op.width % 16 == 0 && op.height % 4 == 0 && op.width <= 0xFFFF && op.height <= 0xFFFF);
    CHECK(!(is_split(op.source.tiling) || is_split(op.dest.tiling)) || rs_dual_pipe(caps));
  }
  CHECK(accepted > 0);
}

}  // namespace

int main() {
  test_formats();
  test_rs_tile_single_pipe();
  test_rs_super_tiled();
  test_rs_dual_pipe();
  test_rs_core_variants();
  test_rs_source_ts();
  test_rs_clear();
  test_rs_ts_fill();
  test_rs_inplace();
  test_rs_refusals();
  test_blt_clear();
  test_blt_copy();
  test_blt_inplace();
  test_blt_mipmaps();
  test_yuv();
  test_full_writer();
  test_random();
  if (g_failed == 0) printf("VivGcResolveTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
