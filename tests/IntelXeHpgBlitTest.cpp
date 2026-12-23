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

// Host test of docs/Hardware/Intel/XeHPG.md 9.7 (IntelXeHpgBlit.cpp): the dwords of XY_CTRL_SURF_COPY_BLT, XY_FAST_COPY_BLT and
// XY_FAST_COLOR_BLT worked out by hand from the field tables, every argument rule, a full writer (nothing written), the CCS operations
// with their flushes and 1024-block commands, the 8 MiB request split, and the identity mapping of local memory in a real IntelMemPpgtt
// (with allocation failure at every index).
#include <stdio.h>
#define XEHPG_TEST_RIG
#include "DmaArena.hpp"
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgBlit.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

void test_ctrl_surf_copy() {
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  CtrlSurfCopy c;
  c.source = {0x0000'1234'0001'0000ull, CcsAccess::Indirect, false, 1};
  c.destination = {0x0000'0000'8000'0100ull, CcsAccess::Direct, true, 2};
  c.blocks = 1024;
  CHECK(emit_ctrl_surf_copy(w, c) == XeHpgStatus::Ok);
  CHECK(w.count() == 5);
  CHECK(space[0] == (0x52000003u | (1u << 20) | (1023u << 8)));
  CHECK(space[1] == 0x00010000u);
  CHECK(space[2] == (0x1234u | (1u << 26)));
  CHECK(space[3] == 0x80000100u);
  CHECK(space[4] == ((1u << 25) | (2u << 26)));
  // Direct source, indirect destination; one block.
  c.source = {0x2'0000'0000ull, CcsAccess::Direct, false, 63};
  c.destination = {0x1'0001'0000ull, CcsAccess::Indirect, false, 0};
  c.blocks = 1;
  CHECK(emit_ctrl_surf_copy(w, c) == XeHpgStatus::Ok);
  CHECK(space[5] == (0x52000003u | (1u << 21)));
  CHECK(space[7] == (2u | (63u << 26)));
  CHECK(space[9] == 1u);
  // Rules.
  const uint64_t used = w.count();
  CtrlSurfCopy bad = c;
  bad.blocks = 0;
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);
  bad.blocks = 1025;
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.destination.address = 0x1'0000'8000ull;                    // indirect, not 64 KiB aligned
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.source.address = 0x2'0000'0080ull;                         // direct, not 256-byte aligned
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.source.address = 1ull << 48;
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.source.mocs = 64;
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.destination.access = CcsAccess::Direct;
  bad.destination.address = 0x3'0000'0000ull;
  CHECK(emit_ctrl_surf_copy(w, bad) == XeHpgStatus::BadArgument);   // direct to direct is not a CCS operation
  CHECK(w.count() == used);
  // A full writer: nothing written, NoSpace.
  uint32_t small[4] = {};
  IntelMemCommandWriter full(ArrayView<uint32_t>(small, 4));
  CHECK(emit_ctrl_surf_copy(full, c) == XeHpgStatus::NoSpace);
  CHECK(full.count() == 0 && small[0] == 0);
}

void test_fast_copy() {
  uint32_t space[10] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 10));
  FastCopy c;
  c.source = {0x1'0000'0000ull, 4096, BlitTiling::Tile4, false, 0, 0};
  c.destination = {0x2'0000'1000ull, 16384, BlitTiling::Linear, true, 8, 2};
  c.width = 1024;
  c.height = 3;
  c.depth = FastCopyDepth::Bpp32;
  CHECK(emit_fast_copy(w, c) == XeHpgStatus::Ok);
  CHECK(space[0] == (0x50800008u | (2u << 20)));
  CHECK(space[1] == ((1u << 31) | (1u << 28) | (3u << 24) | 16384u));
  CHECK(space[2] == ((2u << 16) | 8u));
  CHECK(space[3] == ((5u << 16) | 1032u));
  CHECK(space[4] == 0x00001000u && space[5] == 2u);
  CHECK(space[6] == 0u);
  CHECK(space[7] == 1024u);                                       // tiled source: pitch in dwords
  CHECK(space[8] == 0u && space[9] == 1u);
  // Depth codes skip 2 (no 24 bpp) and Tile64 is code 3 with no new-Y bit.
  uint32_t more[10] = {};
  IntelMemCommandWriter w2(ArrayView<uint32_t>(more, 10));
  FastCopy d = c;
  d.depth = FastCopyDepth::Bpp128;
  d.source.tiling = BlitTiling::Tile64;
  d.destination.tiling = BlitTiling::X;
  d.destination.pitch = 512;
  CHECK(emit_fast_copy(w2, d) == XeHpgStatus::Ok);
  CHECK(more[0] == (0x50800008u | (3u << 20) | (1u << 13)));
  CHECK(more[1] == ((1u << 28) | (5u << 24) | 128u));
  // Rules.
  IntelMemCommandWriter w3(ArrayView<uint32_t>(more, 10));
  FastCopy bad = c;
  bad.width = 0;
  CHECK(emit_fast_copy(w3, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.destination.x = 32000;
  bad.width = 1000;
  CHECK(emit_fast_copy(w3, bad) == XeHpgStatus::BadArgument);     // x2 does not fit 16 bits
  bad = c;
  bad.source.pitch = 4098;                                        // tiled pitch not a multiple of 4
  CHECK(emit_fast_copy(w3, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.destination.pitch = 0x10000;                                // linear pitch too wide
  CHECK(emit_fast_copy(w3, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.source.address = 0;
  CHECK(emit_fast_copy(w3, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.source.x = -1;
  CHECK(emit_fast_copy(w3, bad) == XeHpgStatus::BadArgument);
  CHECK(w3.count() == 0);
  uint32_t small[9] = {};
  IntelMemCommandWriter full(ArrayView<uint32_t>(small, 9));
  CHECK(emit_fast_copy(full, c) == XeHpgStatus::NoSpace);
  CHECK(full.count() == 0);
}

void test_fast_color() {
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  FastColorFill f;
  f.address = 0x3'0000'2000ull;
  f.pitch = 4096;
  f.depth = FastColorDepth::Bpp32;
  f.mocs = 1;
  f.x1 = 0;
  f.y1 = 0;
  f.x2 = 1024;
  f.y2 = 16;
  f.color[0] = 0xdeadbeef;
  CHECK(emit_fast_color(w, f) == XeHpgStatus::Ok);
  CHECK(space[0] == (0x5100000eu | (2u << 19)));
  CHECK(space[1] == (4095u | (1u << 22)));
  CHECK(space[2] == 0u && space[3] == ((16u << 16) | 1024u));
  CHECK(space[4] == 0x2000u && space[5] == 3u);
  CHECK(space[6] == 0u && space[7] == 0xdeadbeefu);
  for (uint32_t i = 8; i < 16; ++i) CHECK(space[i] == 0u);
  // Every field of a tiled, compressed target.
  uint32_t t[16] = {};
  IntelMemCommandWriter w2(ArrayView<uint32_t>(t, 16));
  FastColorFill g = f;
  g.tiling = BlitTiling::Tile4;
  g.depth = FastColorDepth::Bpp128;
  g.special = FastColorSpecial::FastClear0;
  g.aux = FastColorAux::CcsE;
  g.control_surface_type = true;
  g.compression = true;
  g.compression_format = 0x1f;
  g.clear_value = true;
  g.clear_address = 0x4'0000'0040ull;
  g.x_offset = 0x3fff;
  g.y_offset = 5;
  g.surface_height = 0x3fff;
  g.surface_width = 7;
  g.surface_type = FastColorSurfaceType::Cube;
  g.lod = 15;
  g.qpitch = 0x7fff;
  g.surface_depth = 0x7ff;
  g.horizontal_align = 3;
  g.vertical_align = 2;
  g.mip_tail_start_lod = 9;
  g.depth_stencil = true;
  g.array_index = 0x7ff;
  g.color[1] = 1;
  g.color[2] = 2;
  g.color[3] = 3;
  CHECK(emit_fast_color(w2, g) == XeHpgStatus::Ok);
  CHECK(t[0] == (0x5100000eu | (2u << 12) | (5u << 19)));
  CHECK(t[1] == (4095u | (5u << 18) | (1u << 22) | (1u << 28) | (1u << 29) | (2u << 30)));
  CHECK(t[6] == (0x3fffu | (5u << 16)));
  CHECK(t[8] == 1u && t[9] == 2u && t[10] == 3u);
  CHECK(t[11] == (0x1fu | (1u << 5) | 0x40u) && t[12] == 4u);
  CHECK(t[13] == (0x3fffu | (7u << 14) | (3u << 29)));
  CHECK(t[14] == (15u | (0x7fffu << 4) | (0x7ffu << 21)));
  CHECK(t[15] == (3u | (2u << 3) | (9u << 8) | (1u << 18) | (0x7ffu << 21)));
  // Rules.
  IntelMemCommandWriter w3(ArrayView<uint32_t>(t, 16));
  FastColorFill bad = f;
  bad.pitch = 0;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  bad.pitch = (1u << 18) + 1;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  bad = f;
  bad.x2 = bad.x1;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  bad = f;
  bad.compression = true;
  bad.system_memory = true;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);    // system pages have no CCS
  bad = f;
  bad.clear_value = true;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);    // no clear address
  bad = f;
  bad.clear_address = 0x1001;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  bad = f;
  bad.mocs = 64;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  bad = f;
  bad.array_index = 0x800;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  bad = f;
  bad.vertical_align = 4;
  CHECK(emit_fast_color(w3, bad) == XeHpgStatus::BadArgument);
  CHECK(w3.count() == 0);
  uint32_t small[15] = {};
  IntelMemCommandWriter full(ArrayView<uint32_t>(small, 15));
  CHECK(emit_fast_color(full, f) == XeHpgStatus::NoSpace);
  CHECK(full.count() == 0);
}

void test_ccs_requests() {
  const XeHpgIdentity id = dg2();
  CHECK(ccs_bytes(64 * 1024) == 256 && ccs_bytes(8ull << 20) == 32768 && ccs_bytes(1) == 1);
  CHECK(ccs_request_count(0) == 0 && ccs_request_count(8ull << 20) == 1 && ccs_request_count((8ull << 20) + 65536) == 2);
  uint64_t offset = 0, bytes = 0;
  CHECK(ccs_request_range((20ull << 20), 2, &offset, &bytes) && offset == (16ull << 20) && bytes == (4ull << 20));
  CHECK(!ccs_request_range((20ull << 20), 3, &offset, &bytes));
  CHECK(ccs_request_dwords(8ull << 20) == 8 + 5);     // 128 blocks: one command
  CHECK(ccs_request_dwords(64 * 1024) == 13);

  // Save: indirect main -> direct system pages, bracketed by MI_FLUSH_DW CCS + LLC.
  uint32_t space[64] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 64));
  CcsRequest r;
  r.operation = CcsOperation::Save;
  r.main_address = 0x40'0000'0000ull;      // the identity window
  r.other_address = 0x1'0000'0000ull;
  r.main_bytes = 8ull << 20;
  r.mocs = 1;
  CHECK(emit_ccs_request(id, w, r) == XeHpgStatus::Ok);
  CHECK(w.count() == 13);
  const uint32_t flush = 0x13000002u | (1u << 16) | (1u << 9);   // MI_FLUSH_DW, gen 8+ 4-dword form
  CHECK(space[0] == flush && space[1] == 0 && space[2] == 0 && space[3] == 0);
  CHECK(space[4] == (0x52000003u | (1u << 20) | (127u << 8)));
  CHECK(space[5] == 0u && space[6] == (0x40u | (1u << 26)));
  CHECK(space[7] == 0u && space[8] == (1u | (1u << 26)));
  CHECK(space[9] == flush);

  // Restore and clear: direct source, indirect destination.
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 64));
  r.operation = CcsOperation::Restore;
  CHECK(emit_ccs_request(id, w2, r) == XeHpgStatus::Ok);
  CHECK(space[4] == (0x52000003u | (1u << 21) | (127u << 8)));
  CHECK(space[5] == 0u && space[6] == (1u | (1u << 26)) && space[8] == (0x40u | (1u << 26)));
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 64));
  r.operation = CcsOperation::Clear;
  CHECK(emit_ccs_request(id, w3, r) == XeHpgStatus::Ok);
  CHECK(space[4] == (0x52000003u | (1u << 21) | (127u << 8)));
  // Copy: both indirect.
  IntelMemCommandWriter w4(ArrayView<uint32_t>(space, 64));
  r.operation = CcsOperation::Copy;
  r.other_address = 0x40'1000'0000ull;
  CHECK(emit_ccs_request(id, w4, r) == XeHpgStatus::Ok);
  CHECK(space[4] == (0x52000003u | (127u << 8)));

  // Rules.
  IntelMemCommandWriter w5(ArrayView<uint32_t>(space, 64));
  CcsRequest bad = r;
  bad.main_bytes = (8ull << 20) + 65536;
  CHECK(emit_ccs_request(id, w5, bad) == XeHpgStatus::BadArgument);   // more than one request's worth
  bad.main_bytes = 4096;
  CHECK(emit_ccs_request(id, w5, bad) == XeHpgStatus::BadArgument);   // not a whole 64 KiB block
  bad = r;
  bad.main_address += 4096;
  CHECK(emit_ccs_request(id, w5, bad) == XeHpgStatus::BadArgument);
  bad = r;
  bad.main_address = (1ull << 48) - 65536;                             // the range runs past 48 bits
  CHECK(emit_ccs_request(id, w5, bad) == XeHpgStatus::BadArgument);
  CHECK(emit_ccs_request(XeHpgIdentity{}, w5, r) == XeHpgStatus::BadArgument);
  CHECK(emit_ccs_request(mtl(), w5, r) == XeHpgStatus::Unsupported);   // no flat CCS (9.9)
  CHECK(w5.count() == 0);
  uint32_t small[12] = {};
  IntelMemCommandWriter full(ArrayView<uint32_t>(small, 12));
  CHECK(emit_ccs_request(id, full, r) == XeHpgStatus::NoSpace);
  CHECK(full.count() == 0);
}

void test_ccs_split_commands() {
  // A request whose blocks exceed 1024 is not possible inside 8 MiB (128 blocks); check the command split with the encoder directly by
  // walking a 64 MiB + 64 KiB copy as the caller would: nine requests, each one command.
  const XeHpgIdentity id = dg2();
  const uint64_t total = (64ull << 20) + 65536;
  CHECK(ccs_request_count(total) == 9);
  uint64_t covered = 0;
  for (uint64_t i = 0; i < ccs_request_count(total); ++i) {
    uint64_t offset = 0, bytes = 0;
    CHECK(ccs_request_range(total, i, &offset, &bytes));
    CHECK(offset == covered);
    uint32_t space[16] = {};
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
    CcsRequest r;
    r.operation = CcsOperation::Save;
    r.main_address = kIdentityBase + offset;
    r.other_address = 0x1'0000'0000ull + ccs_bytes(offset);
    r.main_bytes = bytes;
    CHECK(emit_ccs_request(id, w, r) == XeHpgStatus::Ok);
    CHECK(space[7] == static_cast<uint32_t>(r.other_address));
    covered += bytes;
  }
  CHECK(covered == total);
}

void test_identity_map() {
  IdentityMapPlan p;
  CHECK(plan_identity_map((16ull << 30) + (6ull << 20) + (3ull << 16) + 8192, &p) == XeHpgStatus::Ok);
  CHECK(p.gib_pages == 16 && p.mib2_pages == 3 && p.kib64_pages == 3 && p.kib4_pages == 2);
  CHECK(plan_identity_map(0, &p) == XeHpgStatus::BadArgument);
  CHECK(plan_identity_map(100, &p) == XeHpgStatus::BadArgument);
  CHECK(plan_identity_map(1ull << 48, &p) == XeHpgStatus::BadArgument);

  const XeHpgIdentity id = dg2();
  const uint64_t lmem = (2ull << 30) + (2ull << 20) + (1ull << 16);
  {
    drivertest::DmaArena arena;
    hardware::intel_mem::IntelMemPpgtt ppgtt(id.mem(), arena);
    CHECK(ppgtt.initialize() == hardware::intel_mem::MemStatus::Ok);
    CHECK(map_identity(id, ppgtt, lmem) == XeHpgStatus::Ok);
    CHECK(ppgtt.translate(kIdentityBase).has_value() && ppgtt.translate(kIdentityBase).value() == 0);
    CHECK(ppgtt.translate(kIdentityBase + (1ull << 30) + 0x1234).value() == (1ull << 30) + 0x1234);
    CHECK(ppgtt.translate(kIdentityBase + (2ull << 30) + (2ull << 20) + 0x10).value() == (2ull << 30) + (2ull << 20) + 0x10);
    CHECK(!ppgtt.translate(kIdentityBase + lmem).has_value());
    uint64_t entry = 0;
    uint32_t level = 0;
    CHECK(ppgtt.entry_for(kIdentityBase, &entry, &level));
    CHECK((entry & (1ull << 11)) != 0 && (entry & (1ull << 7)) != 0);   // local memory, 1 GiB leaf
    CHECK(ppgtt.entry_for(kIdentityBase + (2ull << 30) + (2ull << 20), &entry, &level));
    CHECK((entry & (1ull << 8)) != 0 && (entry & (1ull << 11)) != 0);   // PS64 for the 64 KiB end
    CHECK(map_identity(id, ppgtt, lmem) != XeHpgStatus::Ok);           // already mapped: refused
  }
  // Allocation failure at every index leaves nothing behind.
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    hardware::intel_mem::IntelMemPpgtt ppgtt(id.mem(), arena);
    CHECK(ppgtt.initialize() == hardware::intel_mem::MemStatus::Ok);
    arena.fail_after(n);
    const XeHpgStatus st = map_identity(id, ppgtt, lmem);
    arena.clear_failures();
    if (st == XeHpgStatus::Ok) break;
    CHECK(st == XeHpgStatus::OutOfMemory);
    CHECK(!ppgtt.translate(kIdentityBase).has_value());
    CHECK(!ppgtt.translate(kIdentityBase + (2ull << 30)).has_value());
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  {
    drivertest::DmaArena arena;
    const XeHpgIdentity m = mtl();
    hardware::intel_mem::IntelMemPpgtt ppgtt(m.mem(), arena);
    CHECK(ppgtt.initialize() == hardware::intel_mem::MemStatus::Ok);
    CHECK(map_identity(m, ppgtt, lmem) == XeHpgStatus::Unsupported);
  }
}

}  // namespace

int main() {
  test_ctrl_surf_copy();
  test_fast_copy();
  test_fast_color();
  test_ccs_requests();
  test_ccs_split_commands();
  test_identity_map();
  if (g_failed != 0) {
    printf("IntelXeHpgBlitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgBlitTest: all passed\n");
  return 0;
}
