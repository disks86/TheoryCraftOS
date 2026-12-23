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

// Planes and updates of the NvEvo unit (DisplayEvo.md 9.1, 9.4, 10.2, 10.4): base flips on 507c, 827c, 857c and 907c (storage field
// widths, FP16 conversion, kinds), the base disable, overlay flips with keying, the overlay-immediate position through the PIO area,
// the core's usage bounds (EVO1, 907d, 917d LUT usage), window flips on c37e (input LUT, CSC), c57e (ILUT, CSC stages off), c67e and
// ca7e (address methods), the window-immediate point, every UPDATE and interlock encoding, window ownership, and every rejection. The
// expected offsets are literals from the method companions so that a wrong table would show.
#include <stdio.h>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;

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

NvEvoPlaneSurface surface(uint32_t w, uint32_t h, uint32_t pitch, uint64_t offset = 0x100000) {
  NvEvoPlaneSurface s;
  s.image = {0xf0000001u, offset, surface_target::kVram};
  s.width = w;
  s.height = h;
  s.pitch = pitch;
  return s;
}

void base_flips() {
  NvEvoMethodList l;
  NvEvoBaseFlip f;
  f.surface = surface(1920, 1080, 7680);
  // NV50 (507c): EVO1 offsets at 0x800, pitch in 256-byte units at 8, pitch layout bit 20, kind field.
  f.surface.kind = 0x70;
  f.surface.block_linear = true;
  f.surface.block_height = 4;
  CHECK(nv_evo_base_flip(chip(0x50), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x84, 0x10) && has(l, 0xc0, 0xf0000001u) && has(l, 0x800, 0x1000) && has(l, 0x808, 1080u << 16 | 1920u));
  CHECK(has(l, 0x80c, 4u | (7680u / 64u) << 8) && has(l, 0x810, 0xcfu << 8 | 0x70u << 16) && has(l, 0xe0, 1u << 30));
  CHECK(has(l, 0x110, 0) && has(l, 0x114, 0) && has(l, 0x94, 0) && has(l, 0xa4, 0) && lacks(l, 0x88) && lacks(l, 0xa0));
  // 827c: no kind (BadArgument with one), pitch layout bit 20, 10-bit pitch.
  l.clear();
  CHECK(nv_evo_base_flip(chip(0x84), f, l) == NvEvoStatus::BadArgument);
  f.surface.kind = 0;
  f.surface.block_linear = false;
  f.surface.block_height = 0;
  CHECK(nv_evo_base_flip(chip(0x84), f, l) == NvEvoStatus::Ok && has(l, 0x80c, 30u << 8 | 1u << 20) && has(l, 0x810, 0xcfu << 8));
  // A pitch above the 10-bit field (1023 * 256) on 827c, accepted on 857c (12 bits) and 907c (13 bits).
  NvEvoBaseFlip wide = f;
  wide.surface = surface(8192, 64, 1024u * 256u);
  l.clear();
  CHECK(nv_evo_base_flip(chip(0x84), wide, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_base_flip(chip(0xa3), wide, l) == NvEvoStatus::Ok && has(l, 0x80c, 1024u << 8 | 1u << 20));
  // 907c: offsets at 0x400, 16-bit size, pitch layout bit 24, conversion per channel, FP16 offset 0x64; async flip.
  l.clear();
  f.surface.format = 0xca;
  f.vsync = false;
  f.use_core_lut = false;
  CHECK(nv_evo_base_flip(chip(0xd9), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x84, 1u << 8) && has(l, 0x400, 0x1000) && has(l, 0x408, 1080u << 16 | 1920u) && has(l, 0x40c, 30u << 8 | 1u << 24));
  CHECK(has(l, 0x410, 0xcau << 8) && has(l, 0x110, 1) && has(l, 0x114, 0x64u << 16) && has(l, 0x118, 0x64u << 16) && has(l, 0x11c, 0x64u << 16));
  CHECK(has(l, 0xe0, 0) && lacks(l, 0x800));
  // Sync objects: semaphore (offset in words at 2), notifier (WRITE mode, offset), the SYNCBUF ctxdma.
  l.clear();
  f.surface.format = 0xcf;
  f.sync.semaphore = true;
  f.sync.semaphore_offset = 0x40;
  f.sync.acquire = 7;
  f.sync.release = 8;
  f.sync.notifier = true;
  f.sync.notifier_offset = 0x10;
  CHECK(nv_evo_base_flip(chip(0xd9), f, l) == NvEvoStatus::Ok && has(l, 0x88, 0x10u << 2) && has(l, 0x8c, 7) && has(l, 0x90, 8) &&
        has(l, 0x94, 0xf0000000u) && has(l, 0xa0, 4u << 2) && has(l, 0xa4, 0xf0000000u));
  // Disable: non-tearing, interval 0, ISO, notifier and semaphore handles 0, nothing else.
  l.clear();
  NvEvoBaseFlip off;
  off.enable = false;
  CHECK(nv_evo_base_flip(chip(0xe4), off, l) == NvEvoStatus::Ok && l.size() == 4 && has(l, 0x84, 0) && has(l, 0xc0, 0) && has(l, 0xa4, 0) && has(l, 0x94, 0));
  // Formats: 0x22 (X2BL10GL10RL10_XRBIAS) from 907c, 0xdf from 917c, 0x24 only on 927c; YUV never on the base.
  l.clear();
  f.sync = {};
  f.surface.format = 0x22;
  CHECK(nv_evo_base_flip(chip(0xa3), f, l) == NvEvoStatus::BadArgument && nv_evo_base_flip(chip(0xd9), f, l) == NvEvoStatus::Ok);
  f.surface.format = 0xdf;
  CHECK(nv_evo_base_flip(chip(0xd9), f, l) == NvEvoStatus::BadArgument && nv_evo_base_flip(chip(0xe4), f, l) == NvEvoStatus::Ok);
  f.surface.format = 0x24;
  CHECK(nv_evo_base_flip(chip(0xe4), f, l) == NvEvoStatus::BadArgument && nv_evo_base_flip(chip(0xf0), f, l) == NvEvoStatus::Ok);
  f.surface.format = 0x28;
  CHECK(nv_evo_base_flip(chip(0xf0), f, l) == NvEvoStatus::BadArgument);
  // Surface rejections: unaligned offset, pitch, zero size, width above 15 bits on EVO1, block height, unaligned sync offsets.
  f.surface.format = 0xcf;
  NvEvoBaseFlip bad = f;
  bad.surface.image.offset = 0x100080;
  CHECK(nv_evo_base_flip(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  bad = f;
  bad.surface.pitch = 7700;
  CHECK(nv_evo_base_flip(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  bad = f;
  bad.surface.height = 0;
  CHECK(nv_evo_base_flip(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  NvEvoBaseFlip big = f;
  big.surface = surface(32768, 16, 32768u * 4u);
  CHECK(nv_evo_base_flip(chip(0x84), big, l) == NvEvoStatus::BadArgument && nv_evo_base_flip(chip(0xd9), big, l) == NvEvoStatus::Ok);
  bad = f;
  bad.surface.block_linear = true;
  bad.surface.block_height = 6;
  CHECK(nv_evo_base_flip(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  bad = f;
  bad.sync.notifier = true;
  bad.sync.notifier_offset = 6;
  CHECK(nv_evo_base_flip(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  // No base channel: NV04 and NVDisplay.
  CHECK(nv_evo_base_flip(chip(0x40), f, l) == NvEvoStatus::Unsupported && nv_evo_base_flip(chip(0x140), f, l) == NvEvoStatus::Unsupported);
}

void overlay_flips() {
  NvEvoMethodList l;
  NvEvoOverlayFlip f;
  f.surface = surface(640, 480, 1280);
  f.surface.format = 0x28;
  f.surface.color_space = 2;
  f.src_x = 16;
  f.src_y = 8;
  f.out_width = 1280;
  f.composition = overlay_composition::kDestinationColorKey;
  f.key_color = 0x00ff00ff;
  f.key_mask = 0x00ffffff;
  // 507e: offsets at 0x800, present ASAP interval 1, point/size in/out, keying on the single words, YUV 709.
  CHECK(nv_evo_overlay_flip(chip(0x50), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x84, 0x10) && has(l, 0xc0, 0xf0000001u) && has(l, 0xe0, 8u << 16 | 16u) && has(l, 0xe4, 480u << 16 | 640u) && has(l, 0xe8, 1280));
  CHECK(has(l, 0x100, 1) && has(l, 0x104, 0x00ff00ff) && has(l, 0x108, 0x00ffffff) && has(l, 0x800, 0x1000) && has(l, 0x80c, 5u << 8 | 1u << 20));
  CHECK(has(l, 0x810, 0x28u << 8 | 2u) && lacks(l, 0xb4));
  // 837e on: overlay LUT off. 907e: keying on the _LO/_HI words, processing and conversion, offsets at 0x400.
  l.clear();
  CHECK(nv_evo_overlay_flip(chip(0xa0), f, l) == NvEvoStatus::Ok && has(l, 0xb4, 0) && has(l, 0x800, 0x1000));
  l.clear();
  f.surface.format = 0xca;
  f.surface.color_space = 0;
  f.vsync = false;
  CHECK(nv_evo_overlay_flip(chip(0xd9), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x84, 0) && has(l, 0x104, 0x00ff00ff) && has(l, 0x108, 0) && has(l, 0x10c, 0x00ffffff) && has(l, 0x110, 0) && has(l, 0x118, 1));
  CHECK(has(l, 0x11c, 0x64u << 16) && has(l, 0x124, 0x64u << 16) && has(l, 0x400, 0x1000) && has(l, 0x40c, 5u << 8 | 1u << 24) && has(l, 0x410, 0xcau << 8));
  // Opaque: no key words. Semaphore at 0x88..0x94 on the overlay.
  l.clear();
  f.composition = overlay_composition::kOpaqueSuspendBase;
  f.surface.format = 0xcf;
  f.sync.semaphore = true;
  f.sync.semaphore_offset = 0x20;
  f.sync.acquire = 1;
  f.sync.release = 2;
  CHECK(nv_evo_overlay_flip(chip(0xe4), f, l) == NvEvoStatus::Ok && has(l, 0x100, 2) && lacks(l, 0x104) && has(l, 0x88, 1) && has(l, 0x8c, 2) &&
        has(l, 0x90, 8u << 2) && has(l, 0x94, 0xf0000000u));
  // Formats: A8B8G8R8 (0xd5) never on the overlay; A2B10G10R10 (0xd1) from 827e; FP16 from 907e.
  NvEvoOverlayFlip bad = f;
  bad.sync = {};
  bad.surface.format = 0xd5;
  CHECK(nv_evo_overlay_flip(chip(0xe4), bad, l) == NvEvoStatus::BadArgument);
  bad.surface.format = 0xd1;
  CHECK(nv_evo_overlay_flip(chip(0x50), bad, l) == NvEvoStatus::BadArgument && nv_evo_overlay_flip(chip(0x84), bad, l) == NvEvoStatus::Ok);
  bad.surface.format = 0xca;
  CHECK(nv_evo_overlay_flip(chip(0xa3), bad, l) == NvEvoStatus::BadArgument);
  bad = f;
  bad.surface.color_space = 3;
  CHECK(nv_evo_overlay_flip(chip(0xe4), bad, l) == NvEvoStatus::BadArgument);
  bad = f;
  bad.composition = 3;
  CHECK(nv_evo_overlay_flip(chip(0xe4), bad, l) == NvEvoStatus::BadArgument);
  bad = f;
  bad.out_width = 0x8000;
  CHECK(nv_evo_overlay_flip(chip(0xe4), bad, l) == NvEvoStatus::BadArgument);
  // Disable.
  l.clear();
  NvEvoOverlayFlip off;
  off.enable = false;
  CHECK(nv_evo_overlay_flip(chip(0x50), off, l) == NvEvoStatus::Ok && l.size() == 4 && has(l, 0xc0, 0) && has(l, 0xa4, 0) && has(l, 0x94, 0));
  CHECK(nv_evo_overlay_flip(chip(0x140), f, l) == NvEvoStatus::Unsupported);
}

void overlay_move() {
  for (const uint32_t chipset : {0x50u, 0xe4u}) {
    const NvEvoChip c = chip(chipset);
    FakeNvEvoDisplay fake(c);
    NvEvoEngine engine(c, fake.bar, fake.time);
    NvEvoChannelId id;
    CHECK(nv_evo_channel(c, NvEvoChannelKind::OverlayImm, 1, id) == NvEvoStatus::Ok);
    const NvEvoUserArea user = nv_evo_user_area(c, id);
    bool ordered = false;
    fake.bar.define(user.offset + 0x80).on_write([&](uint64_t) { ordered = fake.bar.peek(user.offset + 0x84) == (0xfff0u << 16 | 300u); });
    CHECK(nv_evo_overlay_move(engine, c, 1, 300, -16) == NvEvoStatus::Ok && ordered && fake.bar.peek(user.offset + 0x80) == 0);
    CHECK(nv_evo_overlay_move(engine, c, 1, 40000, 0) == NvEvoStatus::BadArgument);
    CHECK(nv_evo_overlay_move(engine, c, 9, 0, 0) == NvEvoStatus::BadArgument);
    fake.pio_free = 0;
    CHECK(nv_evo_overlay_move(engine, c, 0, 0, 0) == NvEvoStatus::Timeout);
  }
  const NvEvoChip nvd = chip(0x140);
  FakeNvEvoDisplay fake(nvd);
  NvEvoEngine engine(nvd, fake.bar, fake.time);
  CHECK(nv_evo_overlay_move(engine, nvd, 0, 0, 0) == NvEvoStatus::Unsupported);
}

void usage_bounds() {
  NvEvoMethodList l;
  NvEvoPlaneUsage u;
  u.overlay_bpp = 16;
  // 507d head 1 (stride 0x400): base 32 bpp, overlay 16 bpp; no LUT fields.
  CHECK(nv_evo_plane_usage_bounds(chip(0x50), 1, u, l) == NvEvoStatus::Ok && has(l, 0xd00, 1u | 3u << 8) && has(l, 0xd04, 1u | 1u << 8));
  // 907d head 0 at 0x4d0/0x4d4 (stride 0x300); 64-bit overlay from 907d.
  l.clear();
  u.base_bpp = 64;
  u.overlay_bpp = 64;
  CHECK(nv_evo_plane_usage_bounds(chip(0x50), 0, u, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_plane_usage_bounds(chip(0xd9), 2, u, l) == NvEvoStatus::Ok && has(l, 0xad0, 1u | 5u << 8) && has(l, 0xad4, 1u | 5u << 8));
  // 917d: BASE_LUT 1025, OUTPUT_LUT 257, OVERLAY_LUT 257.
  l.clear();
  u.base_lut = 1025;
  u.output_lut = 257;
  u.overlay_lut = 257;
  CHECK(nv_evo_plane_usage_bounds(chip(0xe4), 0, u, l) == NvEvoStatus::Ok && has(l, 0x4d0, 1u | 5u << 8 | 2u << 16 | 1u << 20) &&
        has(l, 0x4d4, 1u | 5u << 8 | 1u << 12));
  // Unusable planes are 0; bad depths and LUT sizes; NVDisplay has no such methods.
  l.clear();
  NvEvoPlaneUsage none{0, 0, 0, 0, 0};
  CHECK(nv_evo_plane_usage_bounds(chip(0xe4), 1, none, l) == NvEvoStatus::Ok && has(l, 0x7d0, 0) && has(l, 0x7d4, 0));
  NvEvoPlaneUsage bad = u;
  bad.base_bpp = 24;
  CHECK(nv_evo_plane_usage_bounds(chip(0xe4), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = u;
  bad.overlay_bpp = 8;
  CHECK(nv_evo_plane_usage_bounds(chip(0xe4), 0, bad, l) == NvEvoStatus::BadArgument);
  bad = u;
  bad.base_lut = 512;
  CHECK(nv_evo_plane_usage_bounds(chip(0xe4), 0, bad, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_plane_usage_bounds(chip(0xe4), 4, u, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_plane_usage_bounds(chip(0x140), 0, u, l) == NvEvoStatus::Unsupported);
}

void window_flips() {
  NvEvoMethodList l;
  NvEvoWindowFlip f;
  f.surface = surface(1920, 1080, 7680);
  f.src_x = 100;
  f.src_y = 50;
  f.src_width = 800;
  f.src_height = 600;
  f.out_width = 1600;
  f.out_height = 1200;
  f.depth = 3;
  f.alpha = 0x80;
  f.blend = window_blend::kPremultiplied;
  f.input_lut = true;
  f.input_lut_entries = 1024;
  f.input_lut_table = {0xf0000001u, 0x200000, surface_target::kVram};
  f.csc = true;
  for (uint32_t i = 0; i < 12; ++i) f.csc_words[i] = i == 0 || i == 5 || i == 10 ? 0x10000u : 0u;
  f.sync.notifier = true;
  f.sync.notifier_offset = 0x30;
  // GV100 (c37e).
  CHECK(nv_evo_window_flip(chip(0x140), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x308, 1) && has(l, 0x224, 1080u << 16 | 1920u) && has(l, 0x228, 1u << 4) && has(l, 0x22c, 0xcfu | 1u << 17));
  CHECK(has(l, 0x230, 120) && has(l, 0x240, 0xf0000001u) && has(l, 0x260, 0x1000) && has(l, 0x290, 50u << 16 | 100u) && has(l, 0x298, 600u << 16 | 800u));
  CHECK(has(l, 0x2a4, 1200u << 16 | 1600u) && has(l, 0x2b0, 2u | 1u << 8) && has(l, 0x2b4, 0x2000) && has(l, 0x2b8, 0xf0000001u));
  CHECK(has(l, 0x2bc, 0x10000) && has(l, 0x2c0, 0) && has(l, 0x2d0, 0x10000) && has(l, 0x2e4, 0x10000) && has(l, 0x2e8, 0));
  CHECK(has(l, 0x2ec, 3u << 4) && has(l, 0x2f0, 0x80));
  // Premultiplied: source K1 (2), destination NEG_K1_TIMES_SRC (7) in colour and alpha, match and no-match alike.
  CHECK(has(l, 0x2f4, 2u | 2u << 4 | 7u << 8 | 7u << 12 | 2u << 16 | 2u << 20 | 7u << 24 | 7u << 28));
  CHECK(has(l, 0x2f8, 0xffff0000u) && has(l, 0x2fc, 0xffff0000u) && has(l, 0x300, 0xffff0000u) && has(l, 0x304, 0xffff0000u));
  CHECK(has(l, 0x220, 3u << 4) && has(l, 0x21c, 0xf0000000u) && has(l, 0x218, 0) && lacks(l, 0x20c));
  // TU102 (c57e): no colour space or CSC field; a raw CSC is rejected; the ILUT and every CSC stage off.
  l.clear();
  CHECK(nv_evo_window_flip(chip(0x162), f, l) == NvEvoStatus::BadArgument);
  f.csc = false;
  CHECK(nv_evo_window_flip(chip(0x162), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x22c, 0xcf) && has(l, 0x228, 1u << 4) && has(l, 0x440, 1u | 2u << 2 | 1029u << 8) && has(l, 0x444, 0xf0000001u) && has(l, 0x448, 0x2000));
  CHECK(has(l, 0x45c, 0) && has(l, 0x4a0, 0) && has(l, 0x4bc, 0) && has(l, 0x53c, 0) && has(l, 0x580, 0) && has(l, 0x59c, 0) && lacks(l, 0x2b0));
  // GA102 (c67e): STORAGE has only BLOCK_HEIGHT.
  l.clear();
  CHECK(nv_evo_window_flip(chip(0x172), f, l) == NvEvoStatus::Ok && has(l, 0x228, 0) && has(l, 0x240, 0xf0000001u));
  // GB202 (ca7e): ISO, ILUT and notifier through SURFACE_ADDRESS; no ctxdma or offset methods.
  l.clear();
  f.surface.image = {0, 0x12'3456'7800ull, surface_target::kVram};
  f.surface.block_linear = true;
  f.surface.block_height = 2;
  f.input_lut_table = {0, 0x9000'0000ull, surface_target::kPciCoherent};
  f.sync.sync = {0, 0x1'0000'0000ull, surface_target::kVram};
  CHECK(nv_evo_window_flip(chip(0x1a2), f, l) == NvEvoStatus::Ok);
  CHECK(has(l, 0x658, 0x12) && has(l, 0x670, 0x34567800u | 1u << 2 | 2u | 1u) && lacks(l, 0x240) && lacks(l, 0x260));
  CHECK(has(l, 0x688, 0) && has(l, 0x68c, 0x90000000u | 3u << 2 | 1u) && has(l, 0x650, 1) && has(l, 0x654, 0x30u | 1u << 2 | 1u));
  CHECK(has(l, 0x228, 2) && has(l, 0x220, 0) && has(l, 0x644, 0));
  // Disable on GB202 and on c37e.
  l.clear();
  NvEvoWindowFlip off;
  off.enable = false;
  CHECK(nv_evo_window_flip(chip(0x1a2), off, l) == NvEvoStatus::Ok && l.size() == 4 && has(l, 0x670, 0) && has(l, 0x654, 0) && has(l, 0x644, 0));
  l.clear();
  CHECK(nv_evo_window_flip(chip(0x140), off, l) == NvEvoStatus::Ok && l.size() == 4 && has(l, 0x308, 0) && has(l, 0x240, 0) && has(l, 0x21c, 0));
  // Rejections: source outside the surface, a 16-bit width on c37e, a CSC word above 19 bits, a bad LUT size, unaligned notifier,
  // NV50 has no windows.
  NvEvoWindowFlip w;
  w.surface = surface(1920, 1080, 7680);
  NvEvoWindowFlip bad = w;
  bad.src_x = 1900;
  bad.src_width = 100;
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::BadArgument);
  bad = w;
  bad.out_width = 40000;
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::BadArgument && nv_evo_window_flip(chip(0x162), bad, l) == NvEvoStatus::Ok);
  bad = w;
  bad.csc = true;
  bad.csc_words[3] = 1u << 19;
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::BadArgument);
  bad = w;
  bad.input_lut = true;
  bad.input_lut_entries = 512;
  CHECK(nv_evo_window_flip(chip(0x162), bad, l) == NvEvoStatus::BadArgument);
  bad.input_lut_entries = 0;
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::BadArgument && nv_evo_window_flip(chip(0x162), bad, l) == NvEvoStatus::Ok);
  bad = w;
  bad.sync.semaphore = true;
  bad.sync.semaphore_offset = 8;
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::BadArgument);
  bad = w;
  bad.surface.format = 0x38;   // semi-planar 4:2:0 needs planes this encoder does not program
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::BadArgument);
  bad = w;
  bad.surface.color_space = 1;
  CHECK(nv_evo_window_flip(chip(0x140), bad, l) == NvEvoStatus::Ok && nv_evo_window_flip(chip(0x162), bad, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_window_flip(chip(0x50), w, l) == NvEvoStatus::Unsupported);
  // Coverage blending: source K1 x src.
  l.clear();
  w.blend = window_blend::kCoverage;
  CHECK(nv_evo_window_flip(chip(0x140), w, l) == NvEvoStatus::Ok && has(l, 0x2f4, 5u | 5u << 4 | 7u << 8 | 7u << 12 | 2u << 16 | 2u << 20 | 7u << 24 | 7u << 28));
  // Window-immediate point.
  l.clear();
  CHECK(nv_evo_window_imm_point(chip(0x140), -10, 20, l) == NvEvoStatus::Ok && has(l, 0x208, 20u << 16 | 0xfff6u));
  CHECK(nv_evo_window_imm_point(chip(0x140), 0, 40000, l) == NvEvoStatus::BadArgument && nv_evo_window_imm_point(chip(0xe4), 0, 0, l) == NvEvoStatus::Unsupported);
}

void updates() {
  NvEvoMethodList l;
  NvEvoCoreInterlock i;
  i.cursor_heads = 0x2;
  i.base_heads = 0x3;
  i.overlay_heads = 0x1;
  i.overlay_imm_heads = 0x2;
  // EVO1: head h at h*8 (cursor 0, base 1, overlay 2, overlay-imm 3).
  CHECK(nv_evo_core_update(chip(0x50), i, false, 0, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0x80, 0x2u | 0x4u | (0x1u | 0x2u | 0x8u) << 8));
  // EVO2: h*4; with the notifier wrapped around UPDATE (NOTIFY on, then off) at 0x84.
  l.clear();
  CHECK(nv_evo_core_update(chip(0xd9), i, true, 0x20, l) == NvEvoStatus::Ok && l.size() == 3);
  CHECK(l.offsets()[0] == 0x84 && l.data()[0] == (1u << 31 | 8u << 2) && l.offsets()[1] == 0x80 &&
        l.data()[1] == (0x2u | 0x4u | (0x1u | 0x2u | 0x8u) << 4) && l.offsets()[2] == 0x84 && l.data()[2] == 8u << 2);
  // Rejections: head 4 on a 4-head EVO2 layout, windows on EVO, head 2 on EVO1, an unaligned notifier.
  NvEvoCoreInterlock bad;
  bad.base_heads = 1u << 4;
  CHECK(nv_evo_core_update(chip(0xe4), bad, false, 0, l) == NvEvoStatus::BadArgument);
  bad = {};
  bad.windows = 1;
  CHECK(nv_evo_core_update(chip(0xe4), bad, false, 0, l) == NvEvoStatus::BadArgument);
  bad = {};
  bad.cursor_heads = 4;
  CHECK(nv_evo_core_update(chip(0x50), bad, false, 0, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_core_update(chip(0xd9), {}, true, 2, l) == NvEvoStatus::BadArgument);
  // NVDisplay: cursor interlocks 0x218, window interlocks 0x21c, UPDATE 1; notifier control 0x20c with NOTIFY bit 12.
  l.clear();
  NvEvoCoreInterlock n;
  n.cursor_heads = 0x5;
  n.windows = 0x33;
  CHECK(nv_evo_core_update(chip(0x162), n, true, 0x40, l) == NvEvoStatus::Ok && l.size() == 5);
  CHECK(l.offsets()[0] == 0x218 && l.data()[0] == 5 && l.offsets()[1] == 0x21c && l.data()[1] == 0x33);
  CHECK(l.offsets()[2] == 0x20c && l.data()[2] == (1u << 12 | 4u << 4) && l.offsets()[3] == 0x200 && l.data()[3] == 1);
  CHECK(l.offsets()[4] == 0x20c && l.data()[4] == 4u << 4);
  // GB202: the notifier offset is in the address, not the control word.
  l.clear();
  CHECK(nv_evo_core_update(chip(0x1a2), n, true, 0x40, l) == NvEvoStatus::Ok && l.data()[2] == 1u << 12);
  NvEvoCoreInterlock nb;
  nb.base_heads = 1;
  CHECK(nv_evo_core_update(chip(0x162), nb, false, 0, l) == NvEvoStatus::BadArgument);
  nb = {};
  nb.cursor_heads = 0x80;
  CHECK(nv_evo_core_update(chip(0x162), nb, false, 0, l) == NvEvoStatus::Ok);
  nb.cursor_heads = 0x100;
  CHECK(nv_evo_core_update(chip(0x162), nb, false, 0, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_core_update(chip(0x40), {}, false, 0, l) == NvEvoStatus::Unsupported);
  // Base, overlay, window and window-immediate updates.
  l.clear();
  CHECK(nv_evo_base_update(chip(0x50), true, l) == NvEvoStatus::Ok && has(l, 0x80, 1));
  l.clear();
  CHECK(nv_evo_overlay_update(chip(0xe4), false, l) == NvEvoStatus::Ok && has(l, 0x80, 0));
  CHECK(nv_evo_base_update(chip(0x140), true, l) == NvEvoStatus::Unsupported && nv_evo_overlay_update(chip(0x140), true, l) == NvEvoStatus::Unsupported);
  l.clear();
  CHECK(nv_evo_window_update(chip(0x140), true, 0x2, 0x4, true, l) == NvEvoStatus::Ok && has(l, 0x370, 1u | 0x2u << 1) && has(l, 0x374, 4) &&
        has(l, 0x200, 1u | 1u << 12));
  CHECK(nv_evo_window_update(chip(0x140), false, 0x100, 0, false, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_window_update(chip(0xe4), false, 0, 0, false, l) == NvEvoStatus::Unsupported);
  l.clear();
  CHECK(nv_evo_window_imm_update(chip(0x140), true, l) == NvEvoStatus::Ok && has(l, 0x200, 3));
  CHECK(nv_evo_window_imm_update(chip(0x50), true, l) == NvEvoStatus::Unsupported);
}

void ownership() {
  NvEvoMethodList l;
  CHECK(nv_evo_window_default_owner(0) == 0 && nv_evo_window_default_owner(5) == 2 && nv_evo_window_default_owner(15) == 7);
  CHECK(nv_evo_window_owner(chip(0x140), 5, 2, l) == NvEvoStatus::Ok && has(l, 0x1000 + 5 * 0x80, 2));
  CHECK(nv_evo_window_owner(chip(0x140), 6, kNvEvoWindowNoOwner, l) == NvEvoStatus::Ok && has(l, 0x1000 + 6 * 0x80, 0xf));
  CHECK(nv_evo_window_owner(chip(0x140), 7, 8, l) == NvEvoStatus::BadArgument);   // the class has 8 heads
  CHECK(nv_evo_window_owner(chip(0x1a2), 7, 7, l) == NvEvoStatus::Ok);
  CHECK(nv_evo_window_owner(chip(0x140), 32, 0, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_window_owner(chip(0xe4), 0, 0, l) == NvEvoStatus::Unsupported);
}

}  // namespace

int main() {
  base_flips();
  overlay_flips();
  overlay_move();
  usage_bounds();
  window_flips();
  updates();
  ownership();
  if (g_failed) {
    printf("NvEvoPlaneTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("NvEvoPlaneTest: all checks passed\n");
  return 0;
}
