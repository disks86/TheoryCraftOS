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

// The render state of docs/Hardware/Intel/Gen12XeLP.md 11.2 (L3ALLOC, URB layout and packets, SF deref block size) and 11.3 (pixel-pipe
// hash tables), with the expected dwords worked out by hand from the document's rules.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRender.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpFeatures features_for(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return features_of(id);
}

static void test_l3() {
  const XeLpFeatures tgl = features_for(0x9a49);   // TGL GT2
  const XeLpFeatures dg1 = features_for(0x4905);
  XeLpL3Config c;
  CHECK(l3_config_count(tgl) == 2 && l3_config_count(dg1) == 1);
  CHECK(l3_config(tgl, 0, &c) && c.urb == 32 && c.all == 88 && c.ro == 0 && c.dc == 0 && !c.full_way);
  CHECK(l3alloc_value(c) == 0xB0000040u);
  CHECK(urb_bytes(tgl, c) == 1024u * 1024u);   // 32 ways x 4 KiB x 8 banks (11.2's example)
  CHECK(l3_config(tgl, 1, &c) && c.urb == 16 && c.all == 104 && l3alloc_value(c) == 0xD0000020u);
  CHECK(urb_bytes(tgl, c) == 512u * 1024u);
  CHECK(!l3_config(tgl, 2, &c) && !l3_config(tgl, 0, nullptr));
  // DG1: full-way allocation alone, the fixed 768 KiB.
  CHECK(l3_config(dg1, 0, &c) && c.full_way && l3alloc_value(c) == 0x200u && urb_bytes(dg1, c) == 768u * 1024u);
  CHECK(!l3_config(dg1, 1, &c));
  // A GT1 part has 4 banks: 512 KiB with the default configuration.
  XeLpFeatures gt1 = tgl;
  gt1.l3_banks = 4;
  CHECK(l3_config(gt1, 0, &c) && urb_bytes(gt1, c) == 512u * 1024u);
}

static void test_urb() {
  // VS alone, 128-byte entries, 1 MiB: push constants in chunks 0-3, VS from chunk 4 with everything else (clamped to 3576 entries).
  XeLpUrbRequest vs;
  vs.entry_rows[0] = 2;
  XeLpUrbLayout l;
  CHECK(urb_layout(1u << 20, vs, &l) == MemStatus::Ok);
  CHECK(l.start_chunk[0] == 4 && l.entries[0] == 3576);
  for (uint32_t s = 1; s < 4; ++s) CHECK(l.start_chunk[s] == 4 && l.entries[s] == 0);
  uint32_t buffer[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(buffer, 16));
  CHECK(emit_urb_alloc(w, l) == MemStatus::Ok && w.count() == 12);
  CHECK(buffer[0] == 0x78580001u && buffer[1] == 0x00801001u && buffer[2] == 0x0DF80DF8u);
  CHECK(buffer[3] == 0x78590001u && buffer[4] == 0x00801000u && buffer[5] == 0);
  CHECK(buffer[6] == 0x785a0001u && buffer[9] == 0x785b0001u);
  // No room: nothing written.
  {
    uint32_t small[11] = {};
    IntelMemCommandWriter s(ArrayView<uint32_t>(small, 11));
    CHECK(emit_urb_alloc(s, l) == MemStatus::NoSpace && s.count() == 0);
  }
  // VS and GS: minimum chunks 1 and 1, wants 55 and 47 (GS 1536 entries, Wa_18012660806); the 122 left: VS 65, GS the remaining 57.
  XeLpUrbRequest vg;
  vg.active[3] = true;
  vg.entry_rows[0] = 2;
  vg.entry_rows[3] = 4;
  CHECK(urb_layout(1u << 20, vg, &l) == MemStatus::Ok);
  CHECK(l.start_chunk[0] == 4 && l.entries[0] == 3576);
  CHECK(l.start_chunk[3] == 70 && l.entries[3] == 1536);
  // Without the workaround GS may have 1548, rounded down to the granularity of 8: 1544.
  vg.wa_18012660806 = false;
  CHECK(urb_layout(1u << 20, vg, &l) == MemStatus::Ok && l.entries[3] == 1544);
  // Large entries: granularity 1 (9 rows or more); without push constants VS starts at 0.
  XeLpUrbRequest big;
  big.entry_rows[0] = 16;   // 1 KiB
  big.push_constants = false;
  CHECK(urb_layout(512u * 1024u, big, &l) == MemStatus::Ok && l.start_chunk[0] == 0 && l.entries[0] == 512);
  // Tessellation: VS, HS, DS in order; HS minimum is one granule.
  XeLpUrbRequest tess;
  tess.active[1] = tess.active[2] = true;
  CHECK(urb_layout(1u << 20, tess, &l) == MemStatus::Ok);
  CHECK(l.start_chunk[0] == 4 && l.start_chunk[1] > l.start_chunk[0] && l.start_chunk[2] > l.start_chunk[1]);
  CHECK(l.entries[1] % 8 == 0 && l.entries[1] >= 8 && l.entries[1] <= 1548 && l.entries[2] >= 40 && l.entries[2] <= 3576);
  uint32_t chunks_used = 0;
  for (uint32_t s = 0; s < 3; ++s) chunks_used += (l.entries[s] * 64u + 8191u) / 8192u;
  CHECK(chunks_used + 4 <= 128);
  // Does not fit: 5 chunks, push constants take 4, VS needs 32.
  XeLpUrbRequest huge;
  huge.entry_rows[0] = 64;
  CHECK(urb_layout(5 * 8192, huge, &l) == MemStatus::NoSpace);
  CHECK(urb_layout(4 * 8192, vs, &l) == MemStatus::NoSpace);
  // Arguments.
  XeLpUrbRequest bad = vs;
  bad.active[0] = false;
  CHECK(urb_layout(1u << 20, bad, &l) == MemStatus::BadArgument);
  bad = vs;
  bad.active[1] = true;   // HS without DS
  CHECK(urb_layout(1u << 20, bad, &l) == MemStatus::BadArgument);
  bad = vs;
  bad.entry_rows[0] = 0;
  CHECK(urb_layout(1u << 20, bad, &l) == MemStatus::BadArgument);
  bad.entry_rows[0] = 1025;
  CHECK(urb_layout(1u << 20, bad, &l) == MemStatus::BadArgument);
  CHECK(urb_layout(1000, vs, &l) == MemStatus::BadArgument && urb_layout(1u << 20, vs, nullptr) == MemStatus::BadArgument);
  // The SF deref block size.
  CHECK(deref_block_size(true, false, 4000, 0) == DerefBlockSize::PerPoly);
  CHECK(deref_block_size(false, true, 0, 324) == DerefBlockSize::Block32);
  CHECK(deref_block_size(false, true, 4000, 323) == DerefBlockSize::PerPoly);
  CHECK(deref_block_size(false, false, 192, 0) == DerefBlockSize::Block32);
  CHECK(deref_block_size(false, false, 191, 0) == DerefBlockSize::PerPoly);
}

static XeLpTopology with_dss(uint8_t dss) {
  XeLpTopology t;
  t.slice_mask = 1, t.dss_mask = dss;
  return t;
}

static void test_hash() {
  XeLpPixelHash h;
  // Balanced, or one populated pipe: nothing.
  CHECK(pixel_hash(with_dss(0x3f), &h) == MemStatus::Ok && !h.needed);
  CHECK(pixel_hash(with_dss(0x03), &h) == MemStatus::Ok && !h.needed);
  CHECK(pixel_hash(with_dss(0x01), &h) == MemStatus::Ok && !h.needed);
  uint32_t buffer[16] = {};
  IntelMemCommandWriter none(ArrayView<uint32_t>(buffer, 16));
  CHECK(emit_pixel_hash(none, h) == MemStatus::Ok && none.count() == 0);
  // 2, 2, 0 (in any physical order).
  CHECK(pixel_hash(with_dss(0x0f), &h) == MemStatus::Ok && h.needed && h.two_way_period == 2 && h.two_way_special == 2 &&
        h.three_way_period == 2 && h.three_way_special == 2);
  CHECK(pixel_hash(with_dss(0x3c), &h) == MemStatus::Ok && h.needed && h.two_way_period == 2);
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(buffer, 16));
    CHECK(emit_pixel_hash(w, h) == MemStatus::Ok && w.count() == 16);
    CHECK(buffer[0] == 0x791f000cu && buffer[1] == 2u);
    for (uint32_t i = 2; i < 6; ++i) CHECK(buffer[i] == 0x5555aaaau);   // row 2r: 0,1,0,1...; row 2r+1: 1,0,1,0...
    CHECK(buffer[14] == 0x791e0000u && buffer[15] == ((1u << 5) | (1u << 21)));
  }
  // 2, 1, 0: P = S = 3 for both.
  CHECK(pixel_hash(with_dss(0x07), &h) == MemStatus::Ok && h.needed && h.two_way_period == 3 && h.three_way_period == 3);
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(buffer, 16));
    CHECK(emit_pixel_hash(w, h) == MemStatus::Ok);
    CHECK(buffer[2] == 0x92492492u);   // rows 0 and 1
    CHECK(buffer[6] == 0x04104104u);   // row 0 of the three-way table
  }
  // 2, 2, 1: the two-way table zero, the three-way (5, 4).
  CHECK(pixel_hash(with_dss(0x1f), &h) == MemStatus::Ok && h.needed && h.two_way_period == 0 && h.three_way_period == 5 &&
        h.three_way_special == 4);
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(buffer, 16));
    CHECK(emit_pixel_hash(w, h) == MemStatus::Ok);
    for (uint32_t i = 2; i < 6; ++i) CHECK(buffer[i] == 0);
    CHECK(buffer[6] == 0x24491244u && buffer[13] == 0x12449124u);   // rows 0 and 7
    // Pipe 2 (the one-DSS pipe) gets 1/5 of the entries, pipe 1 2/5, pipe 0 the rest.
    uint32_t count[3] = {};
    for (uint32_t r = 0; r < 8; ++r)
      for (uint32_t c = 0; c < 16; ++c) ++count[hash_entry(5, 4, r, c)];
    CHECK(count[2] >= 25 && count[2] <= 26 && count[1] >= 51 && count[1] <= 52);
  }
  // Illegal fusings.
  CHECK(pixel_hash(with_dss(0x15), &h) == MemStatus::Invalid);   // 1, 1, 1
  CHECK(pixel_hash(with_dss(0x35), &h) == MemStatus::Invalid);   // 1, 1, 2
  CHECK(pixel_hash(with_dss(0x3f), nullptr) == MemStatus::BadArgument);
  // No room: nothing written.
  {
    CHECK(pixel_hash(with_dss(0x07), &h) == MemStatus::Ok);
    uint32_t small[15] = {};
    IntelMemCommandWriter w(ArrayView<uint32_t>(small, 15));
    CHECK(emit_pixel_hash(w, h) == MemStatus::NoSpace && w.count() == 0);
  }
}

int main() {
  test_l3();
  test_urb();
  test_hash();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpRenderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpRenderTest: all passed\n");
  return 0;
}
