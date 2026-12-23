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

// Head methods of the NvEvo unit (DisplayEvo.md 12.2.1, 12.2.2, 9.1) for every head method layout (507d, 827d, 907d, 917d, c37d, c57d,
// ca7d): the offsets per head and the words of view, mode (kHz and Hz clocks, the ca7d HI words, interlace, VERT_BLANK2 and DMI), the
// EVO core surface (pitch and block-linear, kind, the ctxdma method of each class, disable), dither, procamp with saturation, output
// resource with HEAD_SET_CONTROL 0x31ec6000 and the NVDisplay depth translation, head usage bounds; and every rejected request.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"

using namespace hardware::nv_evo;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

bool has(const NvEvoMethodList& l, uint32_t offset, uint32_t want) {
  uint32_t v = 0;
  return l.find(offset, v) && v == want;
}
bool lacks(const NvEvoMethodList& l, uint32_t offset) {
  uint32_t v = 0;
  return !l.find(offset, v);
}

NvEvoRaster raster_1080(bool interlaced = false) {
  NvEvoMode m;
  m.clock_khz = interlaced ? 74250 : 148500;
  m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1094, m.vtotal = 1125;
  if (interlaced) m.vsync_end = 1094, m.interlaced = true;
  NvEvoRaster r;
  CHECK(nv_evo_raster(m, r) == NvEvoStatus::Ok);
  return r;
}

void counts() {
  CHECK(nv_evo_head_method_count(NvEvoHeadLayout::L507d) == 2 && nv_evo_head_method_count(NvEvoHeadLayout::L917d) == 4);
  CHECK(nv_evo_head_method_count(NvEvoHeadLayout::Lca7d) == 8 && nv_evo_head_method_count(NvEvoHeadLayout::None) == 0);
}

void view() {
  NvEvoViewport v{1920, 1080, 1280, 720};
  NvEvoMethodList l;
  // 507d head 0: scaler 0, IN, OUT, OUT_MIN; no OUT_MAX.
  CHECK(nv_evo_head_view(chip(0x50), 0, v, l) == NvEvoStatus::Ok && l.size() == 4);
  CHECK(has(l, 0x8a4, 0) && has(l, 0x8c8, 1080u << 16 | 1920) && has(l, 0x8d8, 720u << 16 | 1280) && has(l, 0x8dc, 720u << 16 | 1280));
  // 907d head 1 (stride 0x300): adds OUT_MAX.
  l.clear();
  CHECK(nv_evo_head_view(chip(0xd9), 1, v, l) == NvEvoStatus::Ok && l.size() == 5 && has(l, 0x7b8, 1080u << 16 | 1920) && has(l, 0x7c8, 720u << 16 | 1280));
  // c37d head 1: IN and OUT only; ca7d head 1 (stride 0x800).
  l.clear();
  CHECK(nv_evo_head_view(chip(0x140), 1, v, l) == NvEvoStatus::Ok && l.size() == 2 && has(l, 0x244c, 1080u << 16 | 1920) && has(l, 0x2458, 720u << 16 | 1280));
  l.clear();
  CHECK(nv_evo_head_view(chip(0x1a2), 1, v, l) == NvEvoStatus::Ok && has(l, 0x284c, 1080u << 16 | 1920));
  // Rejected: a zero or 16-bit size, a head the class lacks, NV04.
  l.clear();
  CHECK(nv_evo_head_view(chip(0x50), 0, NvEvoViewport{0x8000, 1080, 1280, 720}, l) == NvEvoStatus::BadArgument && l.size() == 0);
  CHECK(nv_evo_head_view(chip(0x50), 0, NvEvoViewport{1920, 1080, 0, 720}, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_view(chip(0x50), 2, v, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_view(chip(0xd9), 4, v, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_view(chip(0x162), 8, v, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_view(chip(0x40), 0, v, l) == NvEvoStatus::Unsupported && l.size() == 0);
  // A full list.
  NvEvoMethodList full;
  for (uint32_t i = 0; i < NvEvoMethodList::kCapacity - 2; ++i) CHECK(full.add(0x80, i) == NvEvoStatus::Ok);
  CHECK(nv_evo_head_view(chip(0x50), 0, v, full) == NvEvoStatus::NoSpace);
}

void mode() {
  const NvEvoRaster r = raster_1080();
  NvEvoMethodList l;
  // 507d head 1 (0x800 + 0x400): kHz with CLK_CUSTOM, CONTROL progressive, the raster words, VERT_BLANK2 1/0, DMI, colours 0.
  CHECK(nv_evo_head_mode(chip(0x50), 1, r, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0xc04, 148500u | 2u << 22) && has(l, 0xc08, 0) && has(l, 0xc10, 0) && has(l, 0xc2c, 0));
  CHECK(has(l, 0xc14, r.v_active << 16 | r.h_active) && has(l, 0xc18, r.v_synce << 16 | r.h_synce));
  CHECK(has(l, 0xc1c, r.v_blanke << 16 | r.h_blanke) && has(l, 0xc20, r.v_blanks << 16 | r.h_blanks));
  CHECK(has(l, 0xc14, 1125u << 16 | 2200) && has(l, 0xc24, 1) && has(l, 0xc28, r.blank_dmi_us) && r.blank_dmi_us == 637);
  // 827d: the same layout; an interlaced mode sets STRUCTURE (bits 2:1) to 1.
  l.clear();
  const NvEvoRaster ri = raster_1080(true);
  CHECK(nv_evo_head_mode(chip(0x94), 0, ri, l) == NvEvoStatus::Ok && has(l, 0x808, 2u) && has(l, 0x824, ri.v_blank2e << 16 | ri.v_blank2s));
  CHECK(ri.v_blank2e != 0);
  // A long vertical blank clamps the 12-bit DMI.
  NvEvoRaster slow = r;
  slow.blank_dmi_us = 5000;
  l.clear();
  CHECK(nv_evo_head_mode(chip(0x50), 0, slow, l) == NvEvoStatus::Ok && has(l, 0x828, 0xfff));
  // 907d head 2 (0x400 + 0x600): Hz, PIXEL_CLOCK_CONFIGURATION CLK_CUSTOM, _MAX; no CONTROL, no DMI.
  l.clear();
  CHECK(nv_evo_head_mode(chip(0xd9), 2, r, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0xa50, 148500000u) && has(l, 0xa54, 2u << 20) && has(l, 0xa58, 148500000u) && lacks(l, 0xa08) && lacks(l, 0xa28));
  CHECK(has(l, 0xa14, 1125u << 16 | 2200) && has(l, 0xa24, 1) && has(l, 0xa10, 0) && has(l, 0xa2c, 0));
  // 917d: no configuration word.
  l.clear();
  CHECK(nv_evo_head_mode(chip(0xe4), 0, r, l) == NvEvoStatus::Ok && has(l, 0x450, 148500000u) && lacks(l, 0x454));
  // c37d head 3 (0x2000 + 0xc00): progressive: CONTROL 0 and no 0x2074 word; interlaced: CONTROL 1 and the second-field blank.
  l.clear();
  CHECK(nv_evo_head_mode(chip(0x140), 3, r, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x2c0c, 148500000u) && has(l, 0x2c28, 148500000u) && has(l, 0x2c08, 0) && lacks(l, 0x2c74) && has(l, 0x2c64, 1125u << 16 | 2200));
  CHECK(lacks(l, 0x2c78));   // no overscan colour on NVDisplay
  l.clear();
  CHECK(nv_evo_head_mode(chip(0x162), 3, ri, l) == NvEvoStatus::Ok && has(l, 0x2c08, 1) && has(l, 0x2c74, ri.v_blank2e << 16 | ri.v_blank2s));
  // ca7d head 5 (0x2000 + 0x2800): the HI words; 16-bit raster size.
  l.clear();
  NvEvoRaster big = r;
  big.clock_khz = 3'000'000;
  big.h_active = 40000;
  CHECK(nv_evo_head_mode(chip(0x1a2), 5, big, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x480c, 3'000'000'000u & 0x7fffffffu) && has(l, 0x48c0, 1) && has(l, 0x48c4, 1) && has(l, 0x4828, 3'000'000'000u & 0x7fffffffu));
  CHECK(has(l, 0x4864, 1125u << 16 | 40000));
  // The same on c57d does not fit (31-bit Hz, 15-bit raster).
  l.clear();
  CHECK(nv_evo_head_mode(chip(0x162), 0, big, l) == NvEvoStatus::BadArgument && l.size() == 0);
  big.clock_khz = 148500;
  CHECK(nv_evo_head_mode(chip(0x162), 0, big, l) == NvEvoStatus::BadArgument);
  // 507d: the 22-bit kHz field; no clock; a sync end beyond 15 bits.
  NvEvoRaster bad = r;
  bad.clock_khz = 0x400000;
  CHECK(nv_evo_head_mode(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  bad.clock_khz = 0;
  CHECK(nv_evo_head_mode(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = r;
  bad.v_synce = 0x8000;
  CHECK(nv_evo_head_mode(chip(0xd9), 0, bad, l) == NvEvoStatus::BadArgument && l.size() == 0);
}

void core_surface() {
  NvEvoCoreSurface s;
  s.enable = true;
  s.offset = 0x10000;
  s.width = 1920, s.height = 1080, s.pitch = 7680;
  s.kind = 0x70;
  s.ctxdma = 0xfb000070u;
  s.x = 8, s.y = 4;
  NvEvoMethodList l;
  // 507d head 0: OFFSET >> 8, SIZE, STORAGE pitch >> 8 with PITCH layout (bit 20), PARAMS format and kind, ctxdma, point in.
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, s, l) == NvEvoStatus::Ok && l.size() == 6);
  CHECK(has(l, 0x860, 0x100) && has(l, 0x868, 1080u << 16 | 1920) && has(l, 0x86c, 30u << 8 | 1u << 20) && has(l, 0x870, 0xcfu << 8 | 0x70u << 16));
  CHECK(has(l, 0x874, 0xfb000070u) && has(l, 0x8c0, 4u << 16 | 8));
  // 827d head 1: CONTEXT_DMAS_ISO(1, 0) at 0xc74; no kind.
  s.kind = 0;
  l.clear();
  CHECK(nv_evo_head_core_surface(chip(0x84), 1, s, l) == NvEvoStatus::Ok && has(l, 0xc74, 0xfb000070u) && has(l, 0xc70, 0xcfu << 8));
  s.kind = 0x70;
  CHECK(nv_evo_head_core_surface(chip(0x84), 1, s, l) == NvEvoStatus::BadArgument);
  s.kind = 0;
  // 907d head 1: block-linear, 120 GOBs wide, 16 GOBs high; layout bit 24 clear.
  s.block_linear = true;
  s.block_height = 4;
  l.clear();
  CHECK(nv_evo_head_core_surface(chip(0xd9), 1, s, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x760, 0x100) && has(l, 0x76c, 4u | 120u << 8) && has(l, 0x774, 0xfb000070u) && has(l, 0x7b0, 4u << 16 | 8));
  // 907d pitch layout: bit 24.
  s.block_linear = false;
  l.clear();
  CHECK(nv_evo_head_core_surface(chip(0xd9), 0, s, l) == NvEvoStatus::Ok && has(l, 0x46c, 30u << 8 | 1u << 24));
  // A2R10G10B10 exists from 917d.
  s.format = 0xdf;
  CHECK(nv_evo_head_core_surface(chip(0xd9), 0, s, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_core_surface(chip(0x134), 0, s, l) == NvEvoStatus::Ok);
  s.format = 0xcf;
  // Disable: CONTEXT_DMA_ISO = 0 only.
  NvEvoCoreSurface off;
  l.clear();
  CHECK(nv_evo_head_core_surface(chip(0x50), 1, off, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0xc74, 0));
  // Rejected: misaligned offset and pitch, block height, NVDisplay, 507d pitch field (10 bits: 256 KiB).
  NvEvoCoreSurface bad = s;
  bad.offset = 0x10080;
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = s;
  bad.pitch = 7690;
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = s;
  bad.block_linear = true;
  bad.block_height = 6;
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = s;
  bad.pitch = 1024 * 256;
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_core_surface(chip(0xd9), 0, bad, l) == NvEvoStatus::Ok);
  bad = s;
  bad.format = 0x28;
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = s;
  bad.offset = uint64_t{1} << 40;
  CHECK(nv_evo_head_core_surface(chip(0x50), 0, bad, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_core_surface(chip(0x140), 0, s, l) == NvEvoStatus::Unsupported);
}

void dither_procamp() {
  NvEvoMethodList l;
  NvEvoDither d;
  d.enable = true;
  d.bits = dither_bits::k8;
  d.mode = dither_mode::kDynamic2x2;
  // 507d at 0x8a0, 907d at 0x490, 917d at 0x4a0 (+ 0x300 per head), c37d at 0x2018.
  CHECK(nv_evo_head_dither(chip(0x50), 0, d, l) == NvEvoStatus::Ok && has(l, 0x8a0, 1u | 1u << 1 | 2u << 3));
  CHECK(nv_evo_head_dither(chip(0xd9), 1, d, l) == NvEvoStatus::Ok && has(l, 0x790, 1u | 1u << 1 | 2u << 3));
  CHECK(nv_evo_head_dither(chip(0xe4), 1, d, l) == NvEvoStatus::Ok && has(l, 0x7a0, 1u | 1u << 1 | 2u << 3));
  CHECK(nv_evo_head_dither(chip(0x140), 0, d, l) == NvEvoStatus::Ok && has(l, 0x2018, 1u | 1u << 4 | 2u << 8));
  d.bits = dither_bits::k10;
  CHECK(nv_evo_head_dither(chip(0xe4), 0, d, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_dither(chip(0x50), 2, d, l) == NvEvoStatus::BadArgument);

  NvEvoSaturation sat;
  CHECK(nv_evo_saturation(150, 90, sat) == NvEvoStatus::Ok && sat.sat_cos == 1024 && sat.sat_sine == 0);
  l.clear();
  CHECK(nv_evo_head_procamp(chip(0x50), 1, sat, l) == NvEvoStatus::Ok && has(l, 0xca8, 1024u << 8));
  CHECK(nv_evo_head_procamp(chip(0xe4), 0, sat, l) == NvEvoStatus::Ok && has(l, 0x498, 1024u << 8));
  // c37d: SAT_COS bits 15:4, graphics black level.
  CHECK(nv_evo_head_procamp(chip(0x140), 0, sat, l) == NvEvoStatus::Ok && has(l, 0x2000, 1024u << 4 | 2u << 30));
  // c57d on: no saturation fields; a neutral procamp is 0.
  CHECK(nv_evo_head_procamp(chip(0x162), 0, sat, l) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_saturation(100, 90, sat) == NvEvoStatus::Ok);
  CHECK(nv_evo_head_procamp(chip(0x162), 1, sat, l) == NvEvoStatus::Ok && has(l, 0x2400, 0));
  CHECK(nv_evo_head_procamp(chip(0x1a2), 1, sat, l) == NvEvoStatus::Ok && has(l, 0x2800, 0));
  CHECK(nv_evo_head_procamp(chip(0x50), 0, NvEvoSaturation{0x1000, 0}, l) == NvEvoStatus::BadArgument);
}

void output_resource() {
  NvEvoMethodList l;
  NvEvoHeadOutput o;
  o.hsync_negative = true;
  o.depth = 6;
  o.crc_mode = 1;
  // 507d/827d: the OR's SET_CONTROL has these.
  CHECK(nv_evo_head_output_resource(chip(0x94), 0, o, l) == NvEvoStatus::Unsupported && l.size() == 0);
  // 907d head 3: CRC, polarity, depth; HEAD_SET_CONTROL 0x31ec6000 | 3 << 25.
  CHECK(nv_evo_head_output_resource(chip(0xd9), 3, o, l) == NvEvoStatus::Ok && has(l, 0xd04, 1u | 1u << 3 | 6u << 6) && has(l, 0xd08, 0x37ec6000u));
  l.clear();
  o.interlaced = true;
  o.vsync_negative = true;
  CHECK(nv_evo_head_output_resource(chip(0x134), 0, o, l) == NvEvoStatus::Ok && has(l, 0x408, 0x31ec6001u) && has(l, 0x404, 1u | 3u << 3 | 6u << 6));
  // c37d: depth 6 -> 5 at bits 7:4, polarities at 2 and 3; no HEAD_SET_CONTROL here.
  l.clear();
  CHECK(nv_evo_head_output_resource(chip(0x140), 0, o, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0x2004, 1u | 3u << 2 | 5u << 4));
  // c57d: default depth -> 4 (24 bpp), EXT_PACKET_WIN none; ca7d head 1 the same at 0x2804.
  NvEvoHeadOutput d;
  l.clear();
  CHECK(nv_evo_head_output_resource(chip(0x162), 1, d, l) == NvEvoStatus::Ok && has(l, 0x2404, 4u << 4 | 0x3fu << 26));
  CHECK(nv_evo_head_output_resource(chip(0x1a2), 1, d, l) == NvEvoStatus::Ok && has(l, 0x2804, 4u << 4 | 0x3fu << 26));
  CHECK(nv_evo_nvd_depth(2) == 1 && nv_evo_nvd_depth(5) == 4 && nv_evo_nvd_depth(9) == 8 && nv_evo_nvd_depth(0) == 4);
  d.depth = 10;
  CHECK(nv_evo_head_output_resource(chip(0x162), 1, d, l) == NvEvoStatus::BadArgument);
  d.depth = 0;
  d.crc_mode = 3;
  CHECK(nv_evo_head_output_resource(chip(0xd9), 1, d, l) == NvEvoStatus::BadArgument);
}

void usage_bounds() {
  NvEvoMethodList l;
  NvEvoHeadUsage u;
  // c37d head 2: cursor 256x256, output LUT 1025, upscaling.
  CHECK(nv_evo_head_usage_bounds(chip(0x140), 2, u, l) == NvEvoStatus::Ok && has(l, 0x2830, 4u | 2u << 4 | 1u << 8));
  // c57d: OLUT allowed, 2-tap output scaler; ca7d head 1 at 0x2830.
  l.clear();
  CHECK(nv_evo_head_usage_bounds(chip(0x172), 0, u, l) == NvEvoStatus::Ok && has(l, 0x2030, 4u | 1u << 4 | 1u << 8 | 1u << 12));
  u.output_lut = false;
  u.upscaling = false;
  u.cursor = 2;
  l.clear();
  CHECK(nv_evo_head_usage_bounds(chip(0x1a2), 1, u, l) == NvEvoStatus::Ok && has(l, 0x2830, 2u | 1u << 12));
  CHECK(nv_evo_head_usage_bounds(chip(0xd9), 0, u, l) == NvEvoStatus::Unsupported);
  u.cursor = 5;
  CHECK(nv_evo_head_usage_bounds(chip(0x140), 0, u, l) == NvEvoStatus::BadArgument);
}

}  // namespace

int main() {
  counts();
  view();
  mode();
  core_surface();
  dither_procamp();
  output_resource();
  usage_bounds();
  if (g_failed) {
    printf("NvEvoHeadMethodsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvEvoHeadMethodsTest: all passed\n");
  return 0;
}
