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

// The 3D screen setup of section 11.5 (NvFermiScreen): the stream of steps 1-9 checked method by method against the document's
// list (subchannel, address and value worked out by hand from NVC0Fermi.Methods3D.md / MethodsOther.md), the class difference
// (CACHE_SPLIT only on FERMI_B/C), compression, the macros, every argument the stream refuses and every short output buffer; the
// local-memory sizing of step 5 by hand; and the code-segment heap (alignment, the prefetch pad, first fit, release, capacity).
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"

using namespace hardware::nv_fermi;

namespace {

constexpr uint32_t kMaxMethods = 4096;
NvFermiPushMethod g_out[kMaxMethods];

NvFermiScreenConfig base_config() {
  NvFermiScreenConfig c;
  c.class_3d = 0x9097;
  c.class_compute = 0x90c0;
  c.notify_address = 0x0000100010ull;
  c.code_address = 0x0000200000ull;          // 512 KiB, 128 KiB aligned
  c.runout_address = 0x0000300100ull;
  c.local_address = 0x0001000000ull;
  c.local_size = 0x3080000;                  // 16 SMs with the default per-warp size
  c.poly_cache_address = 0x0000400000ull;    // 1 MiB
  c.texture_pool_address = 0x0000600000ull;  // 128 KiB
  return c;
}

// Index of the first method at `method` on `subchannel` from `from`, or -1.
int find(uint32_t count, uint8_t subchannel, uint32_t method, uint32_t from = 0) {
  for (uint32_t i = from; i < count; ++i) {
    if (g_out[i].subchannel == subchannel && g_out[i].method == method) return static_cast<int>(i);
  }
  return -1;
}
bool has(uint32_t count, uint8_t subchannel, uint32_t method, uint32_t value) {
  const int at = find(count, subchannel, method);
  return at >= 0 && g_out[at].value == value;
}
uint32_t occurrences(uint32_t count, uint8_t subchannel, uint32_t method) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < count; ++i) n += g_out[i].subchannel == subchannel && g_out[i].method == method;
  return n;
}

uint32_t build(const NvFermiScreenConfig& c) {
  uint32_t count = 0;
  CHECK(nvf_screen_setup_methods(c, ArrayView<NvFermiPushMethod>(g_out), &count) == NvFermiStatus::Ok);
  CHECK(count == nvf_screen_setup_count(c));
  return count;
}

void local_memory() {
  uint64_t size = 0;
  // Step 5 by hand: (128*16)*32 + 0x200 = 0x10200 per warp, * 48 = 0x306000, aligned to 0x8000 = 0x308000.
  CHECK(nvf_local_memory_size(kNvfTlsDefaultLpos, kNvfTlsDefaultLneg, kNvfTlsDefaultCstack, 16, &size) == NvFermiStatus::Ok);
  CHECK(size == 0x3080000);  // * 16 SMs, already on 128 KiB
  CHECK(nvf_local_memory_size(kNvfTlsDefaultLpos, 0, 0x200, 1, &size) == NvFermiStatus::Ok);
  CHECK(size == 0x320000);   // 0x308000 rounded up to 128 KiB
  CHECK(nvf_local_memory_size(0, 0, 0x10, 1, &size) == NvFermiStatus::Ok);
  CHECK(size == 0x20000);    // 0x300 -> 0x8000 -> 128 KiB
  CHECK(nvf_local_memory_size(16, 16, 0, 7, &size) == NvFermiStatus::Ok);
  CHECK(size == 0x80000);    // 1 KiB * 48 = 0xc000 -> 0x10000, * 7 = 0x70000 -> 0x80000
  // Refused: per-warp size of 1 MiB (the limit), no SMs, more SMs than the die has.
  size = 77;
  CHECK(nvf_local_memory_size(0, 0, 1u << 20, 1, &size) == NvFermiStatus::BadArgument);
  CHECK(nvf_local_memory_size(0x8000, 0, 0, 1, &size) == NvFermiStatus::BadArgument);
  CHECK(nvf_local_memory_size(0xffffffffu, 0xffffffffu, 0xffffffffu, 1, &size) == NvFermiStatus::BadArgument);
  CHECK(nvf_local_memory_size(16, 0, 0, 0, &size) == NvFermiStatus::BadArgument);
  CHECK(nvf_local_memory_size(16, 0, 0, 17, &size) == NvFermiStatus::BadArgument);
  CHECK(size == 77);
  CHECK(nvf_local_memory_size(0, 0, (1u << 20) - 1, 16, &size) == NvFermiStatus::Ok);
  CHECK(size == ((((uint64_t{(1u << 20) - 1} * 48 + 0x7fff) & ~uint64_t{0x7fff}) * 16 + 0x1ffff) & ~uint64_t{0x1ffff}));
}

void screen_classes() {
  const uint16_t chipsets[] = {0xc0, 0xc3, 0xc4, 0xc1, 0xc8, 0xce, 0xcf, 0xd7, 0xd9};
  for (uint16_t chipset : chipsets) {
    const NvFermiChip chip = nvfermitest::chip(chipset);
    NvFermiScreenConfig c;
    CHECK(nvf_screen_classes(chip, &c) == NvFermiStatus::Ok);
    uint16_t best = 0;
    for (uint8_t i = 0; i < chip.classes.three_d_count; ++i) best = chip.classes.three_d[i] > best ? chip.classes.three_d[i] : best;
    CHECK(c.class_3d == best);
    CHECK(c.class_compute == chip.classes.compute[chip.classes.compute_count - 1] || c.class_compute == 0x91c0);
    CHECK(c.class_2d == 0x902d && c.class_m2mf == 0x9039);
  }
  NvFermiChip none = nvfermitest::chip(0xc0);
  none.classes.three_d_count = 0;
  NvFermiScreenConfig c;
  CHECK(nvf_screen_classes(none, &c) == NvFermiStatus::Unsupported);
  CHECK(c.class_3d == 0);
}

void stream_fermi_a() {
  NvFermiScreenConfig c = base_config();
  const uint32_t n = build(c);
  // Step 1: the five objects first, in subchannel order.
  CHECK(g_out[0].subchannel == 0 && g_out[0].method == 0 && g_out[0].value == 0x9097);
  CHECK(g_out[1].subchannel == 1 && g_out[1].method == 0 && g_out[1].value == 0x90c0);
  CHECK(g_out[2].subchannel == 2 && g_out[2].method == 0 && g_out[2].value == 0x9039);
  CHECK(g_out[3].subchannel == 3 && g_out[3].method == 0 && g_out[3].value == 0x902d);
  CHECK(g_out[4].subchannel == 7 && g_out[4].method == 0 && g_out[4].value == kNvfClassSoftware);
  // Step 2 on subchannel 3.
  CHECK(has(n, 3, 0x0260, 0));      // SET_NUM_PROCESSING_CLUSTERS ALL
  CHECK(has(n, 3, 0x02ac, 3));      // SET_OPERATION SRCCOPY
  CHECK(has(n, 3, 0x0290, 0) && has(n, 3, 0x029c, 0));
  CHECK(has(n, 3, 0x0884, 0x3f) && has(n, 3, 0x0888, 1));
  CHECK(has(n, 3, 0x026c, 1));      // COND_MODE always
  CHECK(has(n, 3, 0x0104, 0x00) && has(n, 3, 0x0108, 0x00100010));
  // Step 3.
  CHECK(has(n, 0, 0x1558, 1) && has(n, 0, 0x0de4, 0x17));
  CHECK(has(n, 0, 0x19cc, 0));
  for (uint32_t i = 0; i < 8; ++i) CHECK(has(n, 0, 0x19e0 + 4 * i, 0));
  CHECK(has(n, 0, 0x121c, 1) && has(n, 0, 0x15b4, 0) && has(n, 0, 0x1534, 0) && has(n, 0, 0x15d0, 0) && has(n, 0, 0x153c, 0));
  CHECK(has(n, 0, 0x020c, 1) && has(n, 0, 0x0de8, 1) && has(n, 0, 0x133c, 1) && has(n, 0, 0x135c, 0));
  CHECK(has(n, 0, 0x12d4, 0x1d01) && has(n, 0, 0x1664, 0) && has(n, 0, 0x0d64, 8) && has(n, 0, 0x151c, 1));
  CHECK(find(n, 0, 0x0308) < 0);    // no CACHE_SPLIT on FERMI_A
  // Step 4, in order.
  const uint32_t magic[][2] = {{0x10cc, 0xff}, {0x10e0, 0xff}, {0x10e4, 0xff}, {0x10ec, 0xff}, {0x10f0, 0xff}, {0x074c, 0x3f},
                               {0x16a8, 0x00030003}, {0x1794, 0x00020002}, {0x12ac, 0}, {0x0218, 0x10}, {0x10fc, 0x10},
                               {0x1290, 0x10}, {0x12d8, 0x10}, {0x12dc, 0x10}, {0x1140, 0x10}, {0x1610, 0xe}, {0x164c, 0x1000},
                               {0x030c, 0}, {0x0300, 3}, {0x02d0, 0x3fffff}, {0x0fdc, 1}, {0x19c0, 1}, {0x075c, 3}};
  const int first = find(n, 0, 0x10cc);
  CHECK(first > 0);
  for (uint32_t i = 0; i < sizeof(magic) / sizeof(magic[0]) && first >= 0; ++i) {
    const NvFermiPushMethod& m = g_out[first + i];
    CHECK(m.subchannel == 0 && m.method == magic[i][0] && m.value == magic[i][1]);
  }
  // Step 5: code segment on 3D and compute, the runout buffer, local memory.
  CHECK(has(n, 0, 0x1608, 0) && has(n, 0, 0x160c, 0x00200000));
  CHECK(has(n, 1, 0x1608, 0) && has(n, 1, 0x160c, 0x00200000));
  CHECK(has(n, 0, 0x2380, 256) && has(n, 0, 0x2384, 0) && has(n, 0, 0x2388, 0x00300100));
  CHECK(has(n, 0, 0x238c, 0) && occurrences(n, 0, 0x2390) == 4);
  CHECK(has(n, 0, 0x0f84, 0) && has(n, 0, 0x0f88, 0x00300100));
  CHECK(has(n, 0, 0x0790, 0) && has(n, 0, 0x0794, 0x01000000) && has(n, 0, 0x0798, 0) && has(n, 0, 0x079c, 0x3080000));
  CHECK(has(n, 0, 0x07a0, 0) && has(n, 0, 0x077c, 0xff000000u));
  // Step 6.
  CHECK(has(n, 0, 0x17bc, 0) && has(n, 0, 0x17c0, 0x00400000) && has(n, 0, 0x17c4, 3));
  // Step 7: TIC at the pool with 2047, TSC 64 KiB on with 2047, then the invalidations.
  CHECK(has(n, 0, 0x1574, 0) && has(n, 0, 0x1578, 0x00600000) && has(n, 0, 0x157c, 2047));
  CHECK(has(n, 0, 0x155c, 0) && has(n, 0, 0x1560, 0x00610000) && has(n, 0, 0x1564, 2047));
  CHECK(find(n, 0, 0x1334) > find(n, 0, 0x1564) && find(n, 0, 0x1330) > find(n, 0, 0x1564));
  // Step 8.
  CHECK(has(n, 0, 0x13ac, 0) && has(n, 0, 0x0df8, 0) && has(n, 0, 0x0dfc, 0) && has(n, 0, 0x1590, 0x3f));
  CHECK(has(n, 0, 0x194c, 0) && has(n, 0, 0x197c, 0) && has(n, 0, 0x192c, 1));
  for (uint32_t i = 0; i < 16; ++i) {
    CHECK(has(n, 0, 0x0c08 + 0x10 * i, 0) && has(n, 0, 0x0c0c + 0x10 * i, 0x3f800000));
    CHECK(has(n, 0, 0x0e00 + 0x10 * i, 1) && has(n, 0, 0x0e04 + 0x10 * i, 16384u << 16) && has(n, 0, 0x0e08 + 0x10 * i, 16384u << 16));
  }
  CHECK(find(n, 0, 0x0c08 + 0x10 * 16) < 0 && find(n, 0, 0x0e00 + 0x10 * 16) < 0);
  // Step 9.
  CHECK(has(n, 0, 0x037c, 1) && has(n, 0, 0x0fac, 1) && has(n, 0, 0x2100, 0x40) && has(n, 0, 0x15cc, 0));
  CHECK(has(n, 0, 0x20c0, 0x30) && has(n, 0, 0x0dcc, 3) && has(n, 0, 0x2080, 0x20) && has(n, 0, 0x2000, 0));
  CHECK(has(n, 0, 0x1604, 0) && has(n, 0, 0x165c, 0) && has(n, 0, 0x15e4, 1));
  CHECK(g_out[n - 1].subchannel == 0 && g_out[n - 1].method == 0x1234 && g_out[n - 1].value == 0);  // LINKED_TSC last
  CHECK(find(n, 0, 0x0114) < 0);    // no macros, no upload
  // Every method on a bound subchannel and word aligned.
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t s = g_out[i].subchannel;
    CHECK(s == 0 || s == 1 || s == 2 || s == 3 || s == 7);
    CHECK((g_out[i].method & 3) == 0 && g_out[i].method < 0x4000);
  }
}

void stream_fermi_b_c_compression_macros() {
  NvFermiScreenConfig c = base_config();
  c.class_3d = 0x9197;
  c.class_compute = 0x91c0;
  c.compression = true;
  c.notify_address = 0xab00001230ull;
  const uint32_t m0[] = {0x11, 0x22, 0x33};
  const uint32_t m1[] = {0x44};
  const NvFermiScreenMacro macros[] = {{5, ArrayView<const uint32_t>(m0)}, {127, ArrayView<const uint32_t>(m1)}};
  c.macros = ArrayView<const NvFermiScreenMacro>(macros);
  uint32_t n = build(c);
  CHECK(g_out[0].value == 0x9197 && g_out[1].value == 0x91c0);
  CHECK(has(n, 0, 0x0308, 3));       // 48K shared / 16K L1
  CHECK(has(n, 0, 0x19cc, 1));
  for (uint32_t i = 0; i < 8; ++i) CHECK(has(n, 0, 0x19e0 + 4 * i, 1));
  CHECK(has(n, 3, 0x0104, 0xab) && has(n, 3, 0x0108, 0x00001230));
  // The uploads: pointer, words, start pointer, start; the second macro starts where the first ended.
  const int at = find(n, 0, 0x0114);
  CHECK(at > 0);
  if (at > 0) {
    const uint32_t expect[][2] = {{0x0114, 0}, {0x0118, 0x11}, {0x0118, 0x22}, {0x0118, 0x33}, {0x011c, 5}, {0x0120, 0},
                                  {0x0114, 3}, {0x0118, 0x44}, {0x011c, 127}, {0x0120, 3}};
    for (uint32_t i = 0; i < 10; ++i) CHECK(g_out[at + i].method == expect[i][0] && g_out[at + i].value == expect[i][1]);
    CHECK(find(n, 0, 0x037c) == at + 10);  // RASTERIZE_ENABLE follows the macros
  }
  c.class_3d = 0x9297;
  n = build(c);
  CHECK(g_out[0].value == 0x9297 && has(n, 0, 0x0308, 3));
  // Addresses above 4 GiB carry their upper byte.
  c = base_config();
  c.code_address = 0x12'3456'0000ull & ~(kNvfCodeSegmentAlign - 1);
  c.local_address = 0xf0'0000'0000ull;
  c.local_size = uint64_t{3} << 32;
  n = build(c);
  CHECK(has(n, 0, 0x1608, 0x12) && has(n, 0, 0x160c, static_cast<uint32_t>(c.code_address)));
  CHECK(has(n, 0, 0x0790, 0xf0) && has(n, 0, 0x0794, 0) && has(n, 0, 0x0798, 3) && has(n, 0, 0x079c, 0));
}

void refused() {
  uint32_t count = 1234;
  auto bad = [&](const NvFermiScreenConfig& c) {
    const bool refused = nvf_screen_setup_methods(c, ArrayView<NvFermiPushMethod>(g_out), &count) == NvFermiStatus::BadArgument;
    return refused && nvf_screen_setup_count(c) == 0 && count == 1234;
  };
  NvFermiScreenConfig c = base_config();
  c.class_3d = 0x9039; CHECK(bad(c));
  c = base_config(); c.class_3d = 0xa097; CHECK(bad(c));
  c = base_config(); c.class_compute = 0x9097; CHECK(bad(c));
  c = base_config(); c.class_m2mf = 0x5039; CHECK(bad(c));
  c = base_config(); c.class_2d = 0x502d; CHECK(bad(c));
  c = base_config(); c.class_software = 0; CHECK(bad(c));
  // Alignment of every block.
  c = base_config(); c.notify_address += 8; CHECK(bad(c));
  c = base_config(); c.code_address += 0x10000; CHECK(bad(c));
  c = base_config(); c.runout_address += 0x80; CHECK(bad(c));
  c = base_config(); c.local_address += 0x10000; CHECK(bad(c));
  c = base_config(); c.poly_cache_address += 0x10000; CHECK(bad(c));
  c = base_config(); c.texture_pool_address += 0x10000; CHECK(bad(c));
  // Outside the 40-bit space, or running past it.
  c = base_config(); c.notify_address = uint64_t{1} << 40; CHECK(bad(c));
  c = base_config(); c.code_address = (uint64_t{1} << 40) - kNvfCodeSegmentAlign; CHECK(bad(c));
  c = base_config(); c.local_address = (uint64_t{1} << 40) - kNvfTlsAlign; CHECK(bad(c));
  c = base_config(); c.texture_pool_address = ~uint64_t{0} & ~(kNvfTexturePoolAlign - 1); CHECK(bad(c));
  // Local size.
  c = base_config(); c.local_size = 0; CHECK(bad(c));
  c = base_config(); c.local_size = 0x3080000 + 0x8000; CHECK(bad(c));
  c = base_config(); c.local_size = uint64_t{1} << 38; CHECK(bad(c));
  // Overlaps.
  c = base_config(); c.poly_cache_address = c.code_address; CHECK(bad(c));
  c = base_config(); c.texture_pool_address = c.local_address + 0x20000; CHECK(bad(c));
  c = base_config(); c.runout_address = c.notify_address & ~uint64_t{0xff}; CHECK(bad(c));
  c = base_config(); c.notify_address = c.texture_pool_address + 0x1000; CHECK(bad(c));
  // Macros.
  const uint32_t code[] = {1, 2};
  static uint32_t big[kNvfMmeCodeWords];
  {
    const NvFermiScreenMacro m[] = {{1, ArrayView<const uint32_t>(code)}, {1, ArrayView<const uint32_t>(code)}};
    c = base_config(); c.macros = ArrayView<const NvFermiScreenMacro>(m); CHECK(bad(c));
  }
  {
    const NvFermiScreenMacro m[] = {{2, ArrayView<const uint32_t>()}};
    c = base_config(); c.macros = ArrayView<const NvFermiScreenMacro>(m); CHECK(bad(c));
  }
  {
    const NvFermiScreenMacro m[] = {{128, ArrayView<const uint32_t>(code)}};
    c = base_config(); c.macros = ArrayView<const NvFermiScreenMacro>(m); CHECK(bad(c));
  }
  {
    const NvFermiScreenMacro m[] = {{0, ArrayView<const uint32_t>(big)}, {1, ArrayView<const uint32_t>(code)}};
    c = base_config(); c.macros = ArrayView<const NvFermiScreenMacro>(m); CHECK(bad(c));
  }
  {
    const NvFermiScreenMacro m[] = {{0, ArrayView<const uint32_t>(big)}};  // exactly the instruction RAM
    c = base_config(); c.macros = ArrayView<const NvFermiScreenMacro>(m);
    CHECK(nvf_screen_setup_count(c) == nvf_screen_setup_count(base_config()) + kNvfMmeCodeWords + 3);
  }
  // Every short buffer: NoSpace, count untouched.
  c = base_config();
  const uint32_t need = nvf_screen_setup_count(c);
  CHECK(need > 100);
  for (uint32_t len = 0; len < need; ++len) {
    count = 1234;
    CHECK(nvf_screen_setup_methods(c, ArrayView<NvFermiPushMethod>(g_out, len), &count) == NvFermiStatus::NoSpace);
    CHECK(count == 1234);
  }
  CHECK(nvf_screen_setup_methods(c, ArrayView<NvFermiPushMethod>(g_out, need), &count) == NvFermiStatus::Ok && count == need);
}

void code_heap() {
  NvFermiCodeHeap heap;
  uint32_t off = 99;
  CHECK(heap.allocate(0x40, &off) == NvFermiStatus::BadArgument);  // not initialised
  CHECK(heap.init(0x841) == NvFermiStatus::BadArgument);
  CHECK(heap.init(0x800) == NvFermiStatus::BadArgument);
  CHECK(heap.init(uint64_t{1} << 32) == NvFermiStatus::BadArgument);
  CHECK(heap.init(kNvfCodeSegmentDefault) == NvFermiStatus::Ok);
  CHECK(heap.usable_bytes() == kNvfCodeSegmentDefault - 0x800 && heap.free_bytes() == heap.usable_bytes());
  CHECK(heap.allocate(0, &off) == NvFermiStatus::BadArgument);
  CHECK(heap.allocate(heap.usable_bytes() + 1, &off) == NvFermiStatus::BadArgument);
  uint32_t a = 1, b = 1, d = 1, e = 1;
  CHECK(heap.allocate(0x50 + 8, &a) == NvFermiStatus::Ok && a == 0);    // header + 8 bytes -> 0x80
  CHECK(heap.allocate(1, &b) == NvFermiStatus::Ok && b == 0x80);
  CHECK(heap.allocate(0x100, &d) == NvFermiStatus::Ok && d == 0xc0);
  CHECK(heap.programs() == 3 && heap.free_bytes() == heap.usable_bytes() - 0x80 - 0x40 - 0x100);
  CHECK(heap.release(0x81) == NvFermiStatus::BadArgument);
  CHECK(heap.release(b) == NvFermiStatus::Ok && heap.release(b) == NvFermiStatus::BadArgument);
  CHECK(heap.allocate(0x41, &e) == NvFermiStatus::Ok && e == 0x1c0);    // 0x80 no longer fits the 0x40 gap
  CHECK(heap.allocate(0x40, &e) == NvFermiStatus::Ok && e == 0x80);     // first fit reuses the gap
  // The tail: exactly the usable bytes, never the pad.
  NvFermiCodeHeap small;
  CHECK(small.init(0x800 + 0x100) == NvFermiStatus::Ok && small.usable_bytes() == 0x100);
  CHECK(small.allocate(0xc0, &a) == NvFermiStatus::Ok && a == 0);
  CHECK(small.allocate(0x41, &b) == NvFermiStatus::NoSpace);
  CHECK(small.allocate(0x40, &b) == NvFermiStatus::Ok && b == 0xc0);
  CHECK(small.allocate(1, &d) == NvFermiStatus::NoSpace && small.free_bytes() == 0);
  // Capacity.
  NvFermiCodeHeap many;
  CHECK(many.init(kNvfCodeSegmentDefault) == NvFermiStatus::Ok);
  for (uint32_t i = 0; i < kNvfCodeHeapPrograms; ++i) {
    CHECK(many.allocate(0x40, &off) == NvFermiStatus::Ok && off == i * 0x40);
  }
  CHECK(many.allocate(0x40, &off) == NvFermiStatus::NoSpace);
  CHECK(many.release(0x40 * 100) == NvFermiStatus::Ok);
  CHECK(many.allocate(0x40, &off) == NvFermiStatus::Ok && off == 0x40 * 100);
  // init() empties the heap.
  CHECK(many.init(kNvfCodeSegmentDefault) == NvFermiStatus::Ok && many.programs() == 0);
}

}  // namespace

int main() {
  local_memory();
  screen_classes();
  stream_fermi_a();
  stream_fermi_b_c_compression_macros();
  refused();
  code_heap();
  return nvfermitest::report("NvFermiScreenTest");
}
