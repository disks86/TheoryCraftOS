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

// Host test of the A5xx render passes (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Render modes and tiling", "Restore state", "Clears and blits", the
// LRZ clear): the restore state per chip, the bin layout and VSC pipes, Mesa's binning rule, the sysmem pass, the GMEM pass with and without the
// binning pass (restore, fast clear, render, resolve per bin), the LRZ clear, the 2D copies, and every refused input and out-of-memory path. The
// streams are decoded by FakeAdrenoA5xxStream, which reads the PM4 headers independently of the encoder.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRender.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips) {
    if (c.kind == kind) return c;
  }
  return kChips[0];
}

RenderContext context(ChipKind kind, uint8_t hbb = 14) {
  RenderContext ctx;
  ctx.chip = &chip(kind);
  ctx.hbb = hbb;
  ctx.timestamp_address = 0x10000;
  return ctx;
}

ColorTarget rgba8(uint64_t address, uint32_t width, uint32_t height) {
  ColorTarget c;
  c.address = address;
  c.pitch = (width * 4 + 63) & ~63u;
  c.array_pitch = c.pitch * height;
  c.color_format = enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm;
  c.cpp = 4;
  return c;
}

Framebuffer framebuffer(uint32_t width, uint32_t height) {
  Framebuffer fb;
  fb.width = width;
  fb.height = height;
  fb.color_count = 1;
  fb.color[0] = rgba8(0x1000000, width, height);
  fb.depth.present = true;
  fb.depth.format = DepthFormat::Z24S8;
  fb.depth.address = 0x2000000;
  fb.depth.pitch = (width * 4 + 63) & ~63u;
  fb.depth.array_pitch = fb.depth.pitch * height;
  return fb;
}

bool decode(FakeAdrenoA5xxStream& s, const List<uint32_t>& words) {
  if (!s.decode(words.view())) {
    printf("decode: %s\n", s.error());
    return false;
  }
  return true;
}

constexpr uint32_t xy(uint32_t x, uint32_t y) { return x | y << 16; }

void test_small_sequences() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  emit_render_mode(out, penum::render_mode_cmd::kGmem);
  emit_render_mode(out, penum::render_mode_cmd::kBinning);
  emit_uche_flush(out);
  emit_lrz_flush(out);
  CHECK(out.ok());
  FakeAdrenoA5xxStream s;
  CHECK(decode(s, words));
  const auto modes = s.packets(op::kCpSetRenderMode);
  CHECK_EQ(modes.size(), 2);
  CHECK_EQ(modes[0]->payload.size(), 5);
  CHECK_EQ(modes[0]->payload[0], 3);
  CHECK_EQ(modes[0]->payload[3], 1u << 4);   // GMEM_ENABLE
  CHECK_EQ(modes[1]->payload[0], 2);
  CHECK_EQ(modes[1]->payload[3], 1u << 3);   // VSC_ENABLE
  // UCHE flush: five registers from 0x0e91, the last 0x12, then WFI.
  CHECK_EQ(s.value(reg::kUcheCacheInvalidateMin), 0);
  CHECK_EQ(s.value(reg::kUcheCacheInvalidateMin + 4), 0x12);
  CHECK(s.packet_index(op::kCpWaitForIdle) > s.write_index(reg::kUcheCacheInvalidateMin + 4));
  // LRZ flush: ENABLE, the event, 0.
  CHECK_EQ(s.writes(reg::kGrasLrzCntl), 2);
  CHECK_EQ(s.entries()[s.write_index(reg::kGrasLrzCntl)].value, 1);
  CHECK_EQ(s.value(reg::kGrasLrzCntl), 0);
  const auto lrz = s.events(op::kCpEventWrite, event::kLrzFlushInvalidate);
  CHECK_EQ(lrz.size(), 1);
  CHECK(s.write_index(reg::kGrasLrzCntl) < s.packet_index(op::kCpEventWrite) && s.packet_index(op::kCpEventWrite) < s.write_index(reg::kGrasLrzCntl, 1));
  CHECK_EQ(render_cntl(false, false), 0x8);
  CHECK_EQ(render_cntl(true, false), 0x89);
  CHECK_EQ(render_cntl(false, true), 0);
  CHECK_EQ(sc_cntl(false, false), 0x8);
  CHECK_EQ(sc_cntl(true, true), 0x49);
}

void test_restore_state() {
  drivertest::DmaArena arena;
  struct Case {
    ChipKind kind;
    uint8_t hbb;
    uint32_t rb_dbg_eco, sp_dbg_eco, vpc_dbg_eco;
    bool hlsq_dbg_eco;
  } cases[] = {
      {ChipKind::A505, 14, 0x00100200, 0x800, 0x400 | (1u << 23), false},
      {ChipKind::A510, 14, 0x00100000, 0x40000800, 0x400, false},
      {ChipKind::A530, 15, 0x00100000, 0x40000800, 0x400, false},
      {ChipKind::A540, 15, 0x00100000, 0x800, 0x400 | (1u << 23), true},
  };
  for (const Case& c : cases) {
    List<uint32_t> words(arena);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
    RenderContext ctx = context(c.kind, c.hbb);
    CHECK(emit_restore_state(out, ctx) == RenderError::None);
    FakeAdrenoA5xxStream s;
    CHECK(decode(s, words));
    // CP_SET_RENDER_MODE BYPASS first, then the UCHE flush, then the registers in the document's order.
    CHECK_EQ(s.entries()[0].opcode, op::kCpSetRenderMode);
    CHECK_EQ(s.entries()[0].payload[0], penum::render_mode_cmd::kBypass);
    CHECK(s.packet_index(op::kCpWaitForIdle) < s.write_index(reg::kHlsqUpdateCntl));
    CHECK_EQ(s.value(reg::kHlsqUpdateCntl), 0xfffff);
    CHECK_EQ(s.value(reg::kPcRestartIndex), 0xffffffff);
    CHECK_EQ(s.value(reg::kPcRasterCntl), 0x12);
    CHECK_EQ(s.value(reg::kGrasSuPointMinmax), (4092u * 16) << 16 | 16);
    CHECK_EQ(s.value(reg::kGrasSuPointSize), 8);
    CHECK_EQ(s.value(reg::kRbModeCntl), 0x40u | (c.hbb - 13u) << 1);
    CHECK_EQ(s.value(reg::kTpl1ModeCntl), 0x444u | (c.hbb - 13u) << 7);
    CHECK_EQ(s.value(reg::kRbDbgEcoCntl), c.rb_dbg_eco);
    CHECK_EQ(s.value(reg::kSpDbgEcoCntl), c.sp_dbg_eco);
    CHECK_EQ(s.value(reg::kVpcDbgEcoCntl), c.vpc_dbg_eco);
    CHECK_EQ(s.writes(reg::kHlsqDbgEcoCntl), c.hlsq_dbg_eco ? 1 : 0);
    CHECK_EQ(s.value(reg::kPcModeCntl), 0x1f);
    CHECK_EQ(s.value(reg::kSpModeCntl), 0x1c);   // SSBO_CONSTS_ENABLE | CONSTANT_DEMOTION_ENABLE | 0x8
    CHECK_EQ(s.value(reg::kHlsqModeCntl), 1);
    CHECK_EQ(s.value(reg::kHlsqTimeoutThreshold0), 0x80);
    CHECK_EQ(s.value(reg::kVpcFsPrimitiveidCntl), 0xff);
    CHECK_EQ(s.value(reg::kVpcSoOverride), 1);
    for (uint32_t r : {reg::kGrasSuConservativeRasCntl, reg::kGrasScScreenScissorCntl, reg::kSpVsConfigMaxConst, reg::kSpFsConfigMaxConst,
                       reg::kUnknownE292, reg::kUnknownE293, reg::kVfdModeCntl, reg::kVpcModeCntl, reg::kGrasScBinCntl, reg::kPcGsParam, reg::kPcHsParam,
                       reg::kTpl1TpFsRotationCntl, reg::kGrasClArraySize, reg::kGrasSuLayered, reg::kVpcSoBufCntl, reg::kPcGsLayered, reg::kSpHsCtrlReg0,
                       reg::kSpGsCtrlReg0, reg::kTpl1VsTexCount, reg::kTpl1FsTexCount, reg::kUnknownE5ab, reg::kUnknownE5c2, reg::kUnknownE5db,
                       reg::kUnknownE7c0, reg::kUnknownE7c5, reg::kUnknownE7ca, reg::kUnknownE7cf, reg::kUnknownE7d4, reg::kUnknownE7d9, reg::kRbClearCntl,
                       reg::kVpcSoFlushBase, reg::kVpcSoFlushBase + 1}) {
      CHECK_EQ(s.writes(r), 1);
      CHECK_EQ(s.value(r), 0);
    }
    for (uint32_t n = 0; n < 4; ++n) {
      CHECK_EQ(s.value(reg::at(reg::kVpcSoBufferBase, reg::kVpcSoArrayStride, n)), 0);
      CHECK_EQ(s.writes(reg::at(reg::kVpcSoBufferOffset, reg::kVpcSoArrayStride, n)), 1);
    }
    // One CP_SET_DRAW_STATE group with DISABLE_ALL_GROUPS and address 0.
    const auto ds = s.packets(op::kCpSetDrawState);
    CHECK_EQ(ds.size(), 1);
    CHECK_EQ(ds[0]->payload.size(), 3);
    CHECK_EQ(ds[0]->payload[0], 1u << 18);
    // Order: HLSQ_UPDATE_CNTL before RB_MODE_CNTL before the draw state before RB_CLEAR_CNTL.
    CHECK(s.write_index(reg::kHlsqUpdateCntl) < s.write_index(reg::kRbModeCntl));
    CHECK(s.write_index(reg::kRbModeCntl) < s.packet_index(op::kCpSetDrawState));
    CHECK(s.packet_index(op::kCpSetDrawState) < s.write_index(reg::kRbClearCntl));
  }
  // A bad context.
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  RenderContext bad = context(ChipKind::A530, 12);
  CHECK(emit_restore_state(out, bad) == RenderError::BadArgument);
  bad = context(ChipKind::A530);
  bad.timestamp_address = 0x10002;
  CHECK(emit_restore_state(out, bad) == RenderError::BadArgument);
  bad.chip = nullptr;
  CHECK(emit_restore_state(out, bad) == RenderError::BadArgument);
  CHECK_EQ(words.count(), 0);
}

void test_bin_layout() {
  // A530 (1 MiB GMEM): 1920 x 1080 RGBA8 + Z24S8 = 8 bytes per pixel.
  Framebuffer fb = framebuffer(1920, 1080);
  BinLayout l;
  CHECK(compute_bin_layout(chip(ChipKind::A530), fb, {0, 0, 1920, 1080}, &l) == RenderError::None);
  CHECK_EQ(l.bin_width % 64, 0);
  CHECK_EQ(l.bin_height % 32, 0);
  CHECK(l.bin_width <= 1024 && l.bin_height <= 1024);
  CHECK(l.gmem_used <= 1024 * 1024);
  CHECK_EQ(l.color_offset[0], 0);
  CHECK_EQ(l.depth_offset % kGmemAlignment, 0);
  CHECK_EQ(l.depth_offset, (uint64_t{l.bin_width} * l.bin_height * 4 + kGmemAlignment - 1) & ~uint64_t{kGmemAlignment - 1});
  CHECK(uint64_t{l.bins_x} * l.bin_width >= 1920 && uint64_t{l.bins_y} * l.bin_height >= 1080);
  CHECK(uint64_t{l.bins_x - 1} * l.bin_width < 1920 && uint64_t{l.bins_y - 1} * l.bin_height < 1080);
  // The pipes cover every bin exactly once.
  CHECK(l.pipe_count >= 1 && l.pipe_count <= 16);
  for (uint32_t by = 0; by < l.bins_y; ++by) {
    for (uint32_t bx = 0; bx < l.bins_x; ++bx) {
      uint32_t p = 99, i = 99, covered = 0;
      for (uint32_t k = 0; k < l.pipe_count; ++k) {
        covered += bx >= l.pipe[k].x && bx < l.pipe[k].x + l.pipe[k].w && by >= l.pipe[k].y && by < l.pipe[k].y + l.pipe[k].h;
      }
      CHECK_EQ(covered, 1);
      CHECK(l.pipe_of(bx, by, &p, &i));
      CHECK(i < uint32_t{l.pipe[p].w} * l.pipe[p].h);
    }
  }
  // A small surface fits one bin; hardware binning needs more than two bins and a draw.
  BinLayout one;
  CHECK(compute_bin_layout(chip(ChipKind::A530), framebuffer(256, 256), {0, 0, 256, 256}, &one) == RenderError::None);
  CHECK_EQ(one.bin_count(), 1);
  CHECK_EQ(one.bin_width, 256);
  CHECK_EQ(one.bin_height, 256);
  CHECK(!use_hardware_binning(one, 10));
  CHECK(use_hardware_binning(l, 1) == (l.bin_count() > 2));
  CHECK(!use_hardware_binning(l, 0));
  // An area not at (0, 0) never bins.
  BinLayout off;
  CHECK(compute_bin_layout(chip(ChipKind::A530), fb, {64, 0, 1856, 1080}, &off) == RenderError::None);
  CHECK(!use_hardware_binning(off, 5));
  // Width-limited: 4096 wide splits into bins of at most 1024.
  BinLayout wide;
  CHECK(compute_bin_layout(chip(ChipKind::A530), framebuffer(4096, 64), {0, 0, 4096, 64}, &wide) == RenderError::None);
  CHECK(wide.bin_width <= 1024);
  CHECK(wide.bins_x >= 4);
  // A505 (136 KiB): eight RGBA32F 4x MSAA targets (64 bytes per pixel each) cannot fit even 64 x 32.
  Framebuffer big = framebuffer(512, 512);
  big.depth.present = false;
  big.color_count = 8;
  for (uint32_t i = 0; i < 8; ++i) {
    big.color[i] = rgba8(0x1000000 + i * 0x400000, 512, 512);
    big.color[i].cpp = 16;
  }
  BinLayout none;
  CHECK(compute_bin_layout(chip(ChipKind::A505), big, {0, 0, 512, 512}, &none) == RenderError::GmemTooSmall);
  // On A530 it fits with 64 x 32 bins or larger; every target at a 16 KiB boundary.
  BinLayout fits;
  CHECK(compute_bin_layout(chip(ChipKind::A530), big, {0, 0, 512, 512}, &fits) == RenderError::None);
  for (uint32_t i = 1; i < 8; ++i) CHECK_EQ(fits.color_offset[i] % kGmemAlignment, 0);
  CHECK(fits.color_offset[7] > fits.color_offset[6]);
  // Separate stencil (Z32F_S8) gets its own GMEM buffer after depth.
  Framebuffer z32 = framebuffer(512, 512);
  z32.depth.format = DepthFormat::Z32F;
  z32.depth.separate_stencil = true;
  z32.depth.stencil_address = 0x3000000;
  z32.depth.stencil_pitch = 512;
  z32.depth.stencil_array_pitch = 512 * 512;
  BinLayout zs;
  CHECK(compute_bin_layout(chip(ChipKind::A530), z32, {0, 0, 512, 512}, &zs) == RenderError::None);
  CHECK(zs.stencil_offset > zs.depth_offset);
  CHECK_EQ(zs.stencil_offset % kGmemAlignment, 0);
  // Refused inputs.
  BinLayout bad;
  CHECK(compute_bin_layout(chip(ChipKind::A530), fb, {0, 0, 0, 10}, &bad) == RenderError::BadArgument);
  CHECK(compute_bin_layout(chip(ChipKind::A530), fb, {1900, 0, 100, 10}, &bad) == RenderError::BadArgument);
  CHECK(compute_bin_layout(chip(ChipKind::A530), fb, {0, 0xFFFFFFF0u, 10, 0x20}, &bad) == RenderError::BadArgument);
  Framebuffer misaligned = fb;
  misaligned.color[0].pitch = 100;
  CHECK(compute_bin_layout(chip(ChipKind::A530), misaligned, {0, 0, 100, 100}, &bad) == RenderError::BadArgument);
  misaligned = fb;
  misaligned.samples = 3;
  CHECK(compute_bin_layout(chip(ChipKind::A530), misaligned, {0, 0, 100, 100}, &bad) == RenderError::BadArgument);
  misaligned = fb;
  misaligned.depth.separate_stencil = true;   // Z24S8 has no separate stencil
  misaligned.depth.stencil_address = 0x3000000;
  CHECK(compute_bin_layout(chip(ChipKind::A530), misaligned, {0, 0, 100, 100}, &bad) == RenderError::BadArgument);
}

void test_sysmem_pass() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  RenderContext ctx = context(ChipKind::A530);
  Framebuffer fb = framebuffer(800, 600);
  fb.color[0].tiled = true;
  IbRef draws{0x500000, 64};
  PassOptions options;
  options.fragment_reads_framebuffer = true;
  CHECK(emit_sysmem_pass(out, ctx, fb, draws, options) == RenderError::None);
  FakeAdrenoA5xxStream s;
  CHECK(decode(s, words));
  CHECK_EQ(s.value(reg::kRbCcuCntl), (32u * 4) << 21);
  CHECK_EQ(s.value(reg::kRbCntl), 1u << 17);
  CHECK_EQ(s.value(reg::kGrasScWindowScissorTl), 0);
  CHECK_EQ(s.value(reg::kGrasScWindowScissorBr), xy(799, 599));
  CHECK_EQ(s.value(reg::kRbResolveCntl2), xy(799, 599));
  CHECK_EQ(s.value(reg::kRbWindowOffset), 0);
  CHECK_EQ(s.value(reg::kVpcSoOverride), 0);
  CHECK_EQ(s.value(reg::kPcPowerCntl), 3);
  CHECK_EQ(s.value(reg::kVfdPowerCntl), 3);
  CHECK_EQ(s.value(reg::kRbRenderCntl), 0x8);
  CHECK_EQ(s.value(reg::kGrasScCntl), 0x48);   // FLUSH_PER_OVERLAP for the frame-buffer read
  // The MRT in memory: format, TILE5_3, pitch >> 6, base.
  CHECK_EQ(s.value(reg::kRbMrtBufInfo), enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm | (3u << 8));
  CHECK_EQ(s.value(reg::kRbMrtPitch), fb.color[0].pitch >> 6);
  CHECK_EQ(s.value(reg::kRbMrtBase), 0x1000000);
  CHECK_EQ(s.value(reg::kRbMrtFlagBufferAddr), 0);
  CHECK_EQ(s.value(reg::kRbDepthBufferInfo), enums::a5xx_depth_format::kDepth5248);
  CHECK_EQ(s.value(reg::kGrasSuDepthBufferInfo), enums::a5xx_depth_format::kDepth5248);
  CHECK_EQ(s.value(reg::kRbDepthBufferBase), 0x2000000);
  CHECK_EQ(s.value(reg::kRbDepthBufferPitch), fb.depth.pitch >> 6);
  CHECK_EQ(s.value(reg::kRbStencilInfo), 0);
  CHECK_EQ(s.value(reg::kRbDestMsaaCntl), 1u << 2);   // one sample: MSAA_DISABLE
  // Visibility override 1, the draw IB, then the flushes with timestamps 1 and 2.
  const auto vis = s.packets(op::kCpSetVisibilityOverride);
  CHECK_EQ(vis.size(), 1);
  CHECK_EQ(vis[0]->payload[0], 1);
  const auto ibs = s.packets(op::kCpIndirectBuffer);
  CHECK_EQ(ibs.size(), 1);
  CHECK_EQ(ibs[0]->payload[0], 0x500000);
  CHECK_EQ(ibs[0]->payload[2], 64);
  CHECK_EQ(s.events(op::kCpEventWrite, event::kPcCcuInvalidateColor).size(), 1);
  const auto color_ts = s.events(op::kCpEventWrite, event::kPcCcuFlushColorTs);
  const auto depth_ts = s.events(op::kCpEventWrite, event::kPcCcuFlushDepthTs);
  CHECK_EQ(color_ts.size(), 1);
  CHECK_EQ(depth_ts.size(), 1);
  CHECK_EQ(color_ts[0]->payload[1], 0x10000);
  CHECK_EQ(color_ts[0]->payload[3], 1);
  CHECK_EQ(depth_ts[0]->payload[3], 2);
  CHECK_EQ(ctx.timestamp, 2);
  CHECK_EQ(s.packets(op::kCpSkipIb2EnableGlobal).size(), 2);
  CHECK(s.packet_index(op::kCpIndirectBuffer) < s.packet_index(op::kCpEventWrite, 3));
  // Refused: a fast clear (GMEM only), a bad IB, a framebuffer beyond the 15-bit registers.
  List<uint32_t> again(arena);
  adreno_cs::StreamWriter out2(adreno_cs::Generation::A5xx, again);
  Framebuffer clear = fb;
  clear.color[0].clear = true;
  CHECK(emit_sysmem_pass(out2, ctx, clear, draws, options) == RenderError::Unsupported);
  CHECK(emit_sysmem_pass(out2, ctx, fb, IbRef{0x500002, 4}, options) == RenderError::BadArgument);
  CHECK(emit_sysmem_pass(out2, ctx, fb, IbRef{0x500000, 0}, options) == RenderError::BadArgument);
  CHECK_EQ(again.count(), 0);
}

void test_gmem_pass(bool binning) {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  RenderContext ctx = context(ChipKind::A505);
  Framebuffer fb = framebuffer(640, 480);
  fb.color[0].load = true;        // restored
  fb.depth.clear = true;          // fast-cleared
  fb.depth.clear_value = 0x00FFFFFF;
  fb.depth.store = false;
  BinLayout layout;
  CHECK(compute_bin_layout(chip(ChipKind::A505), fb, {0, 0, 640, 480}, &layout) == RenderError::None);
  CHECK(layout.bin_count() > 2);
  BinningBuffers bins;
  bins.binning_ib = IbRef{0x600000, 32};
  bins.size_buffer = 0x700000;
  for (uint32_t p = 0; p < kMaxVscPipes; ++p) bins.pipe_data[p] = 0x800000 + p * kVscPipeDataBytes;
  PassOptions options;
  options.draw_count = 3;
  options.binning = binning ? &bins : nullptr;
  CHECK(gmem_pass_uses_binning(layout, options) == binning);
  CHECK(emit_gmem_pass(out, ctx, fb, layout, IbRef{0x500000, 100}, options) == RenderError::None);
  FakeAdrenoA5xxStream s;
  CHECK(decode(s, words));
  const uint32_t n = layout.bin_count();
  // Step 1-2: GRAS_CL_CNTL 0x80, power, CCU in GMEM layout (A505: FULL caches, one core).
  CHECK_EQ(s.value(reg::kGrasClCntl), 0x80);
  CHECK_EQ(s.value(reg::kRbCcuCntl), (1024u - 8) << 21 | (1024u - 16) << 8);
  CHECK_EQ(s.value(reg::kPcPowerCntl), 0);
  // Step 3: the MRT at its GMEM offset with TILE5_2 | 0x800, pitch bin_w * cpp.
  CHECK_EQ(s.value(reg::kRbMrtBufInfo), enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm | (2u << 8) | 0x800u);
  CHECK_EQ(s.value(reg::kRbMrtPitch), layout.bin_width * 4 >> 6);
  CHECK_EQ(s.value(reg::kRbMrtArrayPitch), layout.bin_width * 4 * layout.bin_height >> 6);
  CHECK_EQ(s.value(reg::kRbMrtBase), layout.color_offset[0]);
  CHECK_EQ(s.value(reg::kRbDepthBufferBase), layout.depth_offset);
  // Every bin: scissor, window offset, the draw IB; restores of colour, a fast clear of depth, a resolve of colour only.
  const auto ibs = s.packets(op::kCpIndirectBuffer);
  CHECK_EQ(ibs.size(), n + (binning ? 1 : 0));
  CHECK_EQ(s.writes(reg::kRbWindowOffset), n + (binning ? 1 : 0));
  const auto resolves = s.events(op::kCpEventWrite, event::kCcuResolve);
  CHECK_EQ(resolves.size(), 3 * n);   // restore colour, clear depth, resolve colour
  CHECK_EQ(s.writes(reg::kRbBlitCntl), 3 * n);
  // Timestamps increase by one per event.
  for (size_t k = 1; k < resolves.size(); ++k) CHECK_EQ(resolves[k]->payload[3], resolves[k - 1]->payload[3] + 1);
  // Last bin: the bottom-right rectangle ends at the area's edge, the window offset is its origin.
  const uint32_t last_x = (layout.bins_x - 1) * layout.bin_width, last_y = (layout.bins_y - 1) * layout.bin_height;
  CHECK_EQ(s.value(reg::kGrasScWindowScissorTl), xy(last_x, last_y));
  CHECK_EQ(s.value(reg::kGrasScWindowScissorBr), xy(639, 479));
  CHECK_EQ(s.value(reg::kRbResolveCntl2), xy(639, 479));
  CHECK_EQ(s.value(reg::kRbWindowOffset), xy(last_x, last_y));
  // The first bin's sequence: RB_CNTL bypass for the restore, then without bypass for the render.
  const size_t first_ib = s.packet_index(op::kCpIndirectBuffer, binning ? 1 : 0);
  CHECK_EQ(s.value_before(reg::kRbCntl, first_ib).value_or(0), (layout.bin_width >> 5) | (layout.bin_height >> 5) << 9);
  const size_t first_restore = s.write_index(reg::kRbBlitDst);
  CHECK_EQ(s.value_before(reg::kRbCntl, first_restore).value_or(0) >> 17, 1);
  CHECK_EQ(s.entries()[first_restore].value, layout.color_offset[0]);   // mem2gmem: the destination is GMEM
  CHECK_EQ(s.value_before(reg::kRbMrtBase, first_restore).value_or(0), 0x1000000);   // ... from RB_MRT[0] in memory
  CHECK_EQ(s.value_before(reg::kRbMrtBase, first_ib).value_or(0), layout.color_offset[0]);   // ... and RB_MRT[0] back at GMEM to render
  CHECK_EQ(s.value_before(reg::kRbBlitDstPitch, first_restore + 3).value_or(0), layout.bin_width * 4 >> 6);
  // Fast clear of depth: BLIT_ZS, FAST_CLEAR | MASK(0xf), the packed value.
  const size_t clear = s.write_index(reg::kRbClearColorDw0);
  CHECK_EQ(s.entries()[clear].value, 0x00FFFFFF);
  CHECK_EQ(s.value_before(reg::kRbClearCntl, clear).value_or(0), (0xFu << 4) | 2u);
  CHECK_EQ(s.value_before(reg::kRbBlitCntl, clear).value_or(0), enums::a5xx_blit_buf::kBlitZs);
  // Resolve of colour: RB_RESOLVE_CNTL_3 = 0x4 (linear destination), destination in memory, after the draws.
  const size_t resolve = s.write_index(reg::kRbResolveCntl3, 1);
  CHECK(resolve > first_ib);
  CHECK_EQ(s.entries()[resolve].value, 0x4);
  CHECK_EQ(s.value_before(reg::kRbBlitDst, resolve + 3).value_or(0), 0x1000000);
  // End: LRZ flush, UCHE flush, BYPASS.
  const auto modes = s.packets(op::kCpSetRenderMode);
  CHECK_EQ(modes.back()->payload[0], penum::render_mode_cmd::kBypass);
  CHECK_EQ(modes[1 + (binning ? 1 : 0)]->payload[0], penum::render_mode_cmd::kGmem);
  const auto vis = s.packets(op::kCpSetVisibilityOverride);
  CHECK_EQ(vis.size(), n);
  CHECK_EQ(vis[0]->payload[0], binning ? 0 : 1);
  const auto bin_data = s.packets(op::kCpSetBinData5);
  CHECK_EQ(bin_data.size(), binning ? n : 0);
  if (binning) {
    CHECK_EQ(modes[1]->payload[0], penum::render_mode_cmd::kBinning);
    // The binning pass: the binning IB between VSC_BINNING_START and END, a CACHE_FLUSH_TS, VPC_MODE_CNTL BINNING_PASS then 0.
    CHECK_EQ(ibs[0]->payload[0], 0x600000);
    CHECK(s.events(op::kCpEventWrite, event::kVscBinningStart)[0]->dword < ibs[0]->dword);
    CHECK(s.events(op::kCpEventWrite, event::kVscBinningEnd)[0]->dword > ibs[0]->dword);
    CHECK_EQ(s.events(op::kCpEventWrite, event::kCacheFlushTs).size(), 1);
    CHECK_EQ(s.writes(reg::kVpcModeCntl), 3);   // restore state 0, BINNING_PASS, 0
    CHECK_EQ(s.value(reg::kVpcModeCntl), 0);
    CHECK_EQ(s.value(reg::kVscBinSize), (layout.bin_width >> 5) | (layout.bin_height >> 5) << 9);
    CHECK_EQ(s.value(reg::kVscSizeAddress), 0x700000);
    CHECK_EQ(s.value(reg::kVscPipeConfigReg), layout.pipe[0].w << 20 | layout.pipe[0].h << 24);
    CHECK_EQ(s.value(reg::kVscPipeDataAddressLo), 0x800000);
    CHECK_EQ(s.value(reg::kVscPipeDataLengthReg), kVscPipeDataBytes - 32);
    if (layout.pipe_count < 16) CHECK_EQ(s.value(reg::at(reg::kVscPipeConfigReg, 1, 15)), 0);   // unused pipes are written 0
    CHECK_EQ(s.value(reg::kUnknown0bc5), 0);
    CHECK_EQ(s.writes(reg::kVpcSoOverride), 3);   // restore state SO_DISABLE, step 4 (0), after binning SO_DISABLE
    CHECK_EQ(s.value(reg::kVpcSoOverride), 1);
    // In the binning pass RB_RENDER_CNTL/GRAS_SC_CNTL carry BINNING_PASS.
    CHECK_EQ(s.value_before(reg::kRbRenderCntl, s.packet_index(op::kCpIndirectBuffer)).value_or(0), 0x89);
    CHECK_EQ(s.value_before(reg::kGrasScCntl, s.packet_index(op::kCpIndirectBuffer)).value_or(0), 0x9);
    // Bin 0: CP_SET_BIN_DATA5 for pipe 0, index 0; its size word is the size buffer + 4 * pipe.
    uint32_t p = 0, idx = 0;
    CHECK(layout.pipe_of(0, 0, &p, &idx));
    CHECK_EQ(bin_data[0]->payload.size(), 5);
    CHECK_EQ(bin_data[0]->payload[0], (uint32_t{layout.pipe[p].w} * layout.pipe[p].h) << 16 | idx << 22);
    CHECK_EQ(bin_data[0]->payload[1], bins.pipe_data[p]);
    CHECK_EQ(bin_data[0]->payload[3], 0x700000 + 4 * p);
    // The last bin's pipe and index.
    CHECK(layout.pipe_of(layout.bins_x - 1, layout.bins_y - 1, &p, &idx));
    CHECK_EQ(bin_data.back()->payload[0] >> 22, idx);
    CHECK_EQ(bin_data.back()->payload[3], 0x700000 + 4 * p);
    CHECK_EQ(s.packets(op::kCpWaitForMe).size(), n);
  }
}

void test_gmem_refusals() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  RenderContext ctx = context(ChipKind::A530);
  Framebuffer fb = framebuffer(640, 480);
  BinLayout layout;
  CHECK(compute_bin_layout(chip(ChipKind::A530), fb, {0, 0, 640, 480}, &layout) == RenderError::None);
  PassOptions options;
  Framebuffer z32 = fb;
  z32.depth.format = DepthFormat::Z32F;
  z32.depth.clear = true;
  CHECK(emit_gmem_pass(out, ctx, z32, layout, IbRef{0x500000, 4}, options) == RenderError::Unsupported);   // Mesa does not fast-clear Z32F
  CHECK(emit_gmem_pass(out, ctx, fb, layout, IbRef{0, 4}, options) == RenderError::BadArgument);
  BinLayout empty;
  CHECK(emit_gmem_pass(out, ctx, fb, empty, IbRef{0x500000, 4}, options) == RenderError::BadArgument);
  // Binning requested with unusable buffers.
  BinLayout many;
  Framebuffer large = framebuffer(2048, 2048);
  CHECK(compute_bin_layout(chip(ChipKind::A530), large, {0, 0, 2048, 2048}, &many) == RenderError::None);
  BinningBuffers bins;
  bins.binning_ib = IbRef{0x600000, 4};
  options.binning = &bins;
  options.draw_count = 1;
  if (gmem_pass_uses_binning(many, options)) {
    CHECK(emit_gmem_pass(out, ctx, large, many, IbRef{0x500000, 4}, options) == RenderError::BadArgument);   // no size buffer
  }
  CHECK_EQ(words.count(), 0);
  // Out of memory partway: the writer's error surfaces as Stream.
  arena.fail_after(3);
  List<uint32_t> small(arena);
  adreno_cs::StreamWriter oom(adreno_cs::Generation::A5xx, small);
  options.binning = nullptr;
  CHECK(emit_gmem_pass(oom, ctx, fb, layout, IbRef{0x500000, 4}, options) == RenderError::Stream);
  CHECK(!oom.ok());
  arena.clear_failures();
}

void test_lrz_clear() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  RenderContext ctx = context(ChipKind::A512);
  LrzLayout lrz;
  CHECK(compute_lrz(1920, 1080, 1, &lrz));
  LrzClear clear{0x900000, lrz.pitch, lrz.height, lrz.bytes, 0xFFFF};
  CHECK(emit_lrz_clear(out, ctx, clear) == RenderError::None);
  FakeAdrenoA5xxStream s;
  CHECK(decode(s, words));
  CHECK_EQ(s.entries()[0].opcode, op::kCpWaitForIdle);
  CHECK_EQ(s.value(reg::kRbCcuCntl), (32u * 2) << 21);
  CHECK_EQ(s.value(reg::kHlsqUpdateCntl), 0x20fffff);
  CHECK_EQ(s.value(reg::kGrasCntl), 0);
  CHECK_EQ(s.value(reg::kGrasClCntl), 0x181);
  CHECK_EQ(s.value(reg::kGrasLrzCntl), 0);
  CHECK_EQ(s.value(reg::kRbMrtBufInfo), enums::a5xx_color_fmt::kRb5R16Unorm);
  CHECK_EQ(s.value(reg::kRbMrtBase), 0x901000);
  CHECK_EQ(s.value(reg::kRbMrtPitch), lrz.pitch * 2 >> 6);
  CHECK_EQ(s.value(reg::kRbMrtArrayPitch), lrz.bytes >> 6);
  CHECK_EQ(s.value(reg::kRbRenderCntl), 0);
  CHECK_EQ(s.value(reg::kRbDestMsaaCntl), 1u << 2);
  CHECK_EQ(s.value(reg::kRbBlitCntl), 0);
  CHECK_EQ(s.value(reg::kRbClearCntl), 0xF2);
  CHECK_EQ(s.value(reg::kRbClearColorDw0), 0xFFFF);
  CHECK_EQ(s.value(reg::kVscResolveCntl), lrz.pitch | lrz.height << 16);
  CHECK_EQ(s.value(0x0cde), 0);
  CHECK_EQ(s.value(reg::kRbCntl), 1u << 17);
  CHECK_EQ(s.value(reg::kRbResolveCntl1), 0);
  CHECK_EQ(s.value(reg::kRbResolveCntl2), xy(lrz.pitch - 1, lrz.height - 1));
  CHECK_EQ(s.events(op::kCpEventWrite, event::kCcuResolve).size(), 1);
  // Refused.
  LrzClear bad = clear;
  bad.buffer = 0x900020;
  CHECK(emit_lrz_clear(out, ctx, bad) == RenderError::BadArgument);
  bad = clear;
  bad.pitch = 33;
  CHECK(emit_lrz_clear(out, ctx, bad) == RenderError::BadArgument);
  bad = clear;
  bad.bytes = 0x800;
  CHECK(emit_lrz_clear(out, ctx, bad) == RenderError::BadArgument);
}

void test_two_d() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  RenderContext ctx = context(ChipKind::A530, 15);
  // 40000 bytes from an unaligned source: three rows (0x3fc0, 0x3fc0, the rest).
  CHECK(emit_buffer_copy(out, ctx, 0xA00000, 0xB00010, 40000) == RenderError::None);
  FakeAdrenoA5xxStream s;
  CHECK(decode(s, words));
  const auto blits = s.packets(op::kCpBlit);
  CHECK_EQ(blits.size(), 3);
  const auto modes = s.packets(op::kCpSetRenderMode);
  CHECK_EQ(modes.size(), 2);
  CHECK_EQ(modes[0]->payload[0], penum::render_mode_cmd::kBlit2d);
  CHECK_EQ(modes[1]->payload[0], penum::render_mode_cmd::kEnd2d);
  CHECK(s.packet_index(op::kCpWaitForIdle) > s.packet_index(op::kCpSetRenderMode, 1));
  // Row 0: source X 16 (0xB00010 & 63), width 0x3fc0; destination X 0.
  CHECK_EQ(blits[0]->payload[0], penum::cp_blit_cmd::kBlitOpScale);
  CHECK_EQ(blits[0]->payload[1], 16);
  CHECK_EQ(blits[0]->payload[2], 16 + 0x3fc0 - 1);
  CHECK_EQ(blits[0]->payload[3], 0);
  CHECK_EQ(blits[0]->payload[4], 0x3fc0 - 1);
  CHECK_EQ(blits[2]->payload[4] & 0x3FFF, 40000 - 2 * 0x3fc0 - 1);   // the destination of row 2 is 64-byte aligned again (2 * 0x3fc0 = 510 * 64)
  CHECK_EQ(blits[2]->payload[1], 16);
  CHECK_EQ(s.value(reg::kRb2dSrcSize) >> 16, kBlitBufferArrayPitch >> 6);
  CHECK_EQ(s.value(reg::kUnknown2184), 9);
  CHECK_EQ(s.value(reg::kHlsqModeCntl), 2);
  CHECK_EQ(s.value(reg::kTpl1ModeCntl), 0x244u | 2u << 7);
  CHECK_EQ(s.value(reg::kSpModeCntl), 0xC);
  CHECK_EQ(s.value(reg::kGrasClCntl), 0x181);
  CHECK_EQ(s.value(reg::kRb2dBlitCntl), 0xCu << 23 | 1u << 31);   // ROP_COPY, UNORM8 (0), bit 31
  CHECK_EQ(s.value(reg::kGras2dBlitCntl), s.value(reg::kRb2dBlitCntl));
  CHECK_EQ(s.value(reg::kRb2dSrcInfo), enums::a5xx_color_fmt::kRb5R8Unorm);
  // Every row's base is 64-byte aligned.
  CHECK_EQ(s.value(reg::kRb2dSrc) & 63, 0);
  CHECK_EQ(s.value(reg::kRb2dDst) & 63, 0);
  // Image copy: same format only, a 2D format the document can name.
  List<uint32_t> image(arena);
  adreno_cs::StreamWriter out2(adreno_cs::Generation::A5xx, image);
  BlitSurface src{0xC00000, 1024, 1024 * 256, 256, 256, static_cast<uint8_t>(enums::a5xx_color_fmt::kRb5R16g16b16a16Float), 0, false, true};
  BlitSurface dst = src;
  dst.address = 0xD00000;
  dst.tiled = false;
  CHECK(emit_image_copy(out2, ctx, dst, 10, 20, src, {5, 6, 100, 50}) == RenderError::None);
  FakeAdrenoA5xxStream s2;
  CHECK(decode(s2, image));
  const auto b = s2.packets(op::kCpBlit);
  CHECK_EQ(b.size(), 1);
  CHECK_EQ(b[0]->payload[1], 5u | 6u << 16);
  CHECK_EQ(b[0]->payload[2], 104u | 55u << 16);
  CHECK_EQ(b[0]->payload[3], 10u | 20u << 16);
  CHECK_EQ(b[0]->payload[4], 109u | 69u << 16);
  CHECK_EQ(s2.value(reg::kRb2dSrcInfo), enums::a5xx_color_fmt::kRb5R16g16b16a16Float | 3u << 8);
  CHECK_EQ(s2.value(reg::kRb2dDstInfo), enums::a5xx_color_fmt::kRb5R16g16b16a16Float);
  CHECK_EQ(s2.value(reg::kRb2dBlitCntl) >> 28 & 7, enums::adreno_2d_ifmt::kR2dFloat16);
  CHECK_EQ(s2.value(reg::kSpA2dOutputInfo), enums::a5xx_color_fmt::kRb5R16g16b16a16Float << 3 | 1);
  CHECK_EQ(s2.value(reg::kTpl1A2dSrcTextureSize), 256u | 256u << 15);
  // Refused.
  BlitSurface other = dst;
  other.color_format = enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm;
  CHECK(emit_image_copy(out2, ctx, other, 0, 0, src, {0, 0, 1, 1}) == RenderError::Unsupported);
  BlitSurface packed = src;
  packed.color_format = enums::a5xx_color_fmt::kRb5R5g6b5Unorm;
  BlitSurface packed_dst = packed;
  CHECK(emit_image_copy(out2, ctx, packed_dst, 0, 0, packed, {0, 0, 1, 1}) == RenderError::Unsupported);
  CHECK(emit_image_copy(out2, ctx, dst, 200, 0, src, {0, 0, 100, 1}) == RenderError::BadArgument);   // past the destination
  CHECK(emit_image_copy(out2, ctx, dst, 0, 0, src, {250, 0, 10, 1}) == RenderError::BadArgument);    // past the source
  CHECK(emit_buffer_copy(out2, ctx, 0xA00000, 0xB00000, 0) == RenderError::BadArgument);
  CHECK(emit_buffer_copy(out2, ctx, ~uint64_t{0} - 4, 0xB00000, 16) == RenderError::BadArgument);
  CHECK(!two_d_format(enums::a5xx_color_fmt::kRb5R10g10b10a2Unorm, false));
  CHECK(!two_d_format(enums::a5xx_color_fmt::kRb5R16Unorm, false));
  CHECK_EQ(two_d_format(enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm, true)->ifmt, enums::adreno_2d_ifmt::kR2dUnorm8Srgb);
  CHECK_EQ(two_d_format(enums::a5xx_color_fmt::kRb5R32Sint, false)->output_type, enums::adreno_2d_output_ifmt_type::kOutputIfmt2dSint);
}

}  // namespace

int main() {
  test_small_sequences();
  test_restore_state();
  test_bin_layout();
  test_sysmem_pass();
  test_gmem_pass(false);
  test_gmem_pass(true);
  test_gmem_refusals();
  test_lrz_clear();
  test_two_d();
  if (g_failed) {
    printf("AdrenoA5xxRenderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxRenderTest: all passed\n");
  return 0;
}
