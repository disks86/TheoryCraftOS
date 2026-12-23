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

// The graphics context parts of the Maxwell/Pascal unit against section 11.2 of docs/Hardware/Nvidia/MaxwellPascal.md (and 7.10 golden
// steps 2 and 6): the buffer sizes of every scheme, the patch writes of GM204, GM20B, GP100 and GP104 worked out by hand from the
// document's formulas, the patch list encoding and its limits, the context header of both firmwares, the golden copy with its magic
// check, the instance block context pointer, and the argument checks (nothing is written on a failure).
#include <vector>
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrContext.hpp"

using namespace hardware::nv_maxwell;
using nvmaxtest::chip;

namespace {

struct Pair {
  uint32_t offset, value;
};

// Two GPCs of 3 and 2 TPCs; `masks` gives the PPC TPC masks of GPC 0 and GPC 1.
NvMaxwellGrTopology topology(const NvMaxwellChip& c, std::initializer_list<uint8_t> g0, std::initializer_list<uint8_t> g1) {
  NvMaxwellGrTopology t;
  t.gpc_nr = 2;
  t.rop_nr = 2;
  t.ppc_nr = c.ppc_per_gpc;
  t.tpc_nr[0] = 3;
  t.tpc_nr[1] = 2;
  t.tpc_max = 3;
  t.tpc_total = 5;
  uint32_t p = 0;
  t.ppc_tpc_min = 0xff;
  for (uint8_t m : g0) t.ppc_tpc_mask[0][p++] = m;
  p = 0;
  for (uint8_t m : g1) t.ppc_tpc_mask[1][p++] = m;
  for (uint32_t g = 0; g < 2; ++g) {
    for (uint32_t q = 0; q < kMaxPpcs; ++q) {
      const uint8_t n = static_cast<uint8_t>(__builtin_popcount(t.ppc_tpc_mask[g][q]));
      t.ppc_tpc_nr[g][q] = n;
      if (n == 0) continue;
      if (n > t.ppc_tpc_max) t.ppc_tpc_max = n;
      if (n < t.ppc_tpc_min) t.ppc_tpc_min = n;
    }
  }
  return t;
}

bool same(const NvMaxwellRegWrites& w, const std::vector<Pair>& want) {
  bool ok = w.count == want.size();
  for (uint32_t i = 0; ok && i < w.count; ++i) {
    if (w.items[i].offset != want[i].offset || w.items[i].value != want[i].value || w.items[i].mask != 0xffffffffu) {
      printf("  write %u: 0x%x = 0x%x, wanted 0x%x = 0x%x\n", i, w.items[i].offset, w.items[i].value, want[i].offset, want[i].value);
      ok = false;
    }
  }
  if (w.count != want.size()) printf("  %u writes, wanted %zu\n", w.count, want.size());
  return ok;
}

const NvMaxwellGrBufferAddresses kVa = {0x100000, 0x200000, 0x400000};
NvMaxwellRegWrites g_writes;

void test_sizes() {
  NvMaxwellGrBufferSizes s;
  NvMaxwellChip gm107 = chip(0x117);
  CHECK(nvmaxwell_gr_buffer_sizes(gm107, topology(gm107, {0x3, 0x4}, {0x3}), &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.page_pool, 0x8000u);
  CHECK_EQ(s.bundle, 0x3000u);
  CHECK_EQ(s.attrib, 0x20u * (0xff0 + 0x1800) * 5);
  NvMaxwellChip gm204 = chip(0x124);
  CHECK(nvmaxwell_gr_buffer_sizes(gm204, topology(gm204, {0x3, 0x4}, {0x3}), &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.page_pool, 0x20000u);
  CHECK_EQ(s.attrib, 0x12c000u);
  NvMaxwellChip gm20b = chip(0x12b);
  CHECK(nvmaxwell_gr_buffer_sizes(gm20b, topology(gm20b, {0x7}, {0x3}), &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.page_pool, 0x8000u);
  CHECK_EQ(s.bundle, 0x1800u);
  CHECK_EQ(s.attrib, 0x20u * (0x600 + 0xc00) * 5);
  NvMaxwellChip gp100 = chip(0x130);
  CHECK(nvmaxwell_gr_buffer_sizes(gp100, topology(gp100, {0x3, 0x4}, {0x3}), &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.attrib, 0xde080u);   // (28416 * 0x20 + 128) & ~127: GP100 always adds 128
  NvMaxwellChip gp104 = chip(0x134);
  CHECK(nvmaxwell_gr_buffer_sizes(gp104, topology(gp104, {0x7}, {0x3}), &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.page_pool, 0x20000u);
  CHECK_EQ(s.attrib, 0x21ba00u);  // 69072 * 0x20, already a multiple of 128
  NvMaxwellChip gp107 = chip(0x137);
  CHECK(nvmaxwell_gr_buffer_sizes(gp107, topology(gp107, {0x7}, {0x3}), &s) == NvMaxwellStatus::Ok);
  // (0xc00 * 5 + 2 * 0xe94 * 1 * 3) * 0x20 = (15360 + 22392) * 32 = 1208064 = 0x126f00 (a multiple of 128)
  CHECK_EQ(s.attrib, 0x126f00u);
  // Bad topologies and arguments.
  NvMaxwellGrTopology t = topology(gm204, {0x3}, {0x3});
  t.gpc_nr = 0;
  CHECK(nvmaxwell_gr_buffer_sizes(gm204, t, &s) == NvMaxwellStatus::BadTopology);
  t = topology(gm204, {0x3}, {0x3});
  t.tpc_total = 32;
  CHECK(nvmaxwell_gr_buffer_sizes(gm204, t, &s) == NvMaxwellStatus::BadTopology);
  t = topology(gm204, {0x3}, {0x3});
  t.ppc_tpc_nr[1][0] = 7;   // more than ppc_tpc_max
  CHECK(nvmaxwell_gr_buffer_sizes(gm204, t, &s) == NvMaxwellStatus::BadTopology);
  CHECK(nvmaxwell_gr_buffer_sizes(gm204, topology(gm204, {0x3}, {0x3}), nullptr) == NvMaxwellStatus::BadArgument);
}

void test_writes_gm204() {
  NvMaxwellChip c = chip(0x124);
  const NvMaxwellGrTopology t = topology(c, {0x3, 0x4}, {0x3});
  NvMaxwellGrBufferSizes s;
  CHECK(nvmaxwell_gr_buffer_sizes(c, t, &s) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, s, &g_writes) == NvMaxwellStatus::Ok);
  CHECK(same(g_writes, {
                           {0x40800c, 0x1000}, {0x408010, 0x80000000}, {0x419004, 0x1000}, {0x419008, 0}, {0x4064cc, 0x80000000},
                           {0x418e30, 0x80000000},
                           {0x408004, 0x2000}, {0x408008, 0x80000030}, {0x418e24, 0x2000}, {0x418e28, 0x80000030}, {0x4064c8, 0x01800780},
                           {0x418810, 0x80000400}, {0x419848, 0x10000400}, {0x419c2c, 0x10000400},
                           {0x405830, 0x04001000}, {0x4064c4, 0x0400ffff},
                           // GPC 0 PPC 0 (2 TPCs, n = 0)
                           {0x5030c0, 0x800}, {0x5030f4, 0}, {0x5030e4, 0x2000}, {0x5030f8, 0x1e00}, {0x418ea0, 0x02aa0800},
                           // GPC 0 PPC 1 (1 TPC, n = 1)
                           {0x5032c0, 0x400}, {0x5032f4, 0xc00}, {0x5032e4, 0x1000}, {0x5032f8, 0x4e00}, {0x418ea4, 0x01550400},
                           // GPC 1 PPC 0 (2 TPCs, n = 2); PPC 1 absent
                           {0x50b0c0, 0x800}, {0x50b0f4, 0x1200}, {0x50b0e4, 0x2000}, {0x50b0f8, 0x6600}, {0x418ea8, 0x02aa0800},
                       }));
}

void test_writes_gm20b() {
  NvMaxwellChip c = chip(0x12b);
  const NvMaxwellGrTopology t = topology(c, {0x7}, {0x3});
  NvMaxwellGrBufferSizes s;
  CHECK(nvmaxwell_gr_buffer_sizes(c, t, &s) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, s, &g_writes) == NvMaxwellStatus::Ok);
  // The bundle buffer of 0x1800 bytes holds 0xc0 entries, fewer than bundle_min_gpm_fifo_depth (0x182).
  bool found = false;
  for (const NvMaxwellRegWrite& w : g_writes.view()) {
    if (w.offset == 0x4064c8) {
      CHECK_EQ(w.value, 0x00c001c0u);
      found = true;
    }
    if (w.offset == 0x408008) CHECK_EQ(w.value, 0x80000018u);
  }
  CHECK(found);
}

void test_writes_gp100() {
  NvMaxwellChip c = chip(0x130);
  const NvMaxwellGrTopology t = topology(c, {0x3, 0x4}, {0x3});
  NvMaxwellGrBufferSizes s;
  CHECK(nvmaxwell_gr_buffer_sizes(c, t, &s) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, s, &g_writes) == NvMaxwellStatus::Ok);
  CHECK(same(g_writes, {
                           {0x40800c, 0x1000}, {0x408010, 0x8007d800}, {0x419004, 0x1000}, {0x419008, 0},
                           {0x408004, 0x2000}, {0x408008, 0x80000030}, {0x418e24, 0x2000}, {0x418e28, 0x80000030}, {0x4064c8, 0x01801080},
                           {0x418810, 0x80000400}, {0x419848, 0x10000400}, {0x419c2c, 0x10000400}, {0x419b00, 0x400},
                           {0x419b04, 0x80000000 | (0xde080 >> 7)},
                           {0x405830, 0x440}, {0x40585c, 0x800}, {0x4064c4, 0x0200ffff},
                           {0x5030c0, 0x880}, {0x5030f4, 0x3c00}, {0x5030f0, 0x880}, {0x5030e4, 0x1000}, {0x5030f8, 0}, {0x418ea0, 0x880},
                           {0x5032c0, 0x880}, {0x5032f4, 0x48c0}, {0x5032f0, 0x880}, {0x5032e4, 0x800}, {0x5032f8, 0x1800}, {0x418ea4, 0x880},
                           {0x50b0c0, 0x880}, {0x50b0f4, 0x5580}, {0x50b0f0, 0x880}, {0x50b0e4, 0x1000}, {0x50b0f8, 0x2400}, {0x418ea8, 0x880},
                           {0x418eec, 0}, {0x41befc, 0},
                       }));
}

void test_writes_gp104() {
  NvMaxwellChip c = chip(0x134);
  const NvMaxwellGrTopology t = topology(c, {0x7}, {0x3});
  NvMaxwellGrBufferSizes s;
  CHECK(nvmaxwell_gr_buffer_sizes(c, t, &s) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, s, &g_writes) == NvMaxwellStatus::Ok);
  CHECK(same(g_writes, {
                           {0x40800c, 0x1000}, {0x408010, 0x8007d800}, {0x419004, 0x1000}, {0x419008, 0},
                           {0x408004, 0x2000}, {0x408008, 0x80000030}, {0x418e24, 0x2000}, {0x418e28, 0x80000030}, {0x4064c8, 0x01800900},
                           {0x418810, 0x80000400}, {0x419848, 0x10000400}, {0x419c2c, 0x10000400}, {0x419b00, 0x400},
                           {0x419b04, 0x80000000 | (0x21ba00 >> 7)},
                           {0x405830, 0x320}, {0x40585c, 0x800}, {0x4064c4, 0x0200ffff},
                           // GPC 0 PPC 0 (3 TPCs, n = 0): gs = 0xba8 * 3, bs = 0x320 * 3
                           {0x5030c0, 0x22f8}, {0x500c44, 0x960}, {0x5030f4, 0x3c00}, {0x5030f0, 0x960}, {0x5030e4, 0x1800}, {0x5030f8, 0},
                           {0x418ea0, 0x960},
                           // GPC 1 PPC 0 (2 TPCs, n = 3: three PPC slots per GPC)
                           {0x50b0c0, 0x22f8}, {0x508c44, 0x960}, {0x50b0f4, 0x5ef8}, {0x50b0f0, 0x960}, {0x50b0e4, 0x1000}, {0x50b0f8, 0x2400},
                           {0x418eac, 0x960},
                           {0x4181e4, 0x100}, {0x41befc, 0x100},
                       }));
}

void test_write_arguments() {
  NvMaxwellChip c = chip(0x124);
  const NvMaxwellGrTopology t = topology(c, {0x3, 0x4}, {0x3});
  NvMaxwellGrBufferSizes s;
  CHECK(nvmaxwell_gr_buffer_sizes(c, t, &s) == NvMaxwellStatus::Ok);
  NvMaxwellGrBufferAddresses va = kVa;
  va.page_pool += 0x80;
  CHECK(nvmaxwell_gr_buffer_writes(c, t, va, s, &g_writes) == NvMaxwellStatus::BadArgument);
  va = kVa;
  va.bundle += 0x10;
  CHECK(nvmaxwell_gr_buffer_writes(c, t, va, s, &g_writes) == NvMaxwellStatus::BadArgument);
  va = kVa;
  va.attrib += 0x800;
  CHECK(nvmaxwell_gr_buffer_writes(c, t, va, s, &g_writes) == NvMaxwellStatus::BadArgument);
  va = kVa;
  va.attrib = (1ull << 40) - 0x1000;   // the buffer would cross 2^40
  CHECK(nvmaxwell_gr_buffer_writes(c, t, va, s, &g_writes) == NvMaxwellStatus::BadArgument);
  va = kVa;
  va.page_pool = 1ull << 40;
  CHECK(nvmaxwell_gr_buffer_writes(c, t, va, s, &g_writes) == NvMaxwellStatus::BadArgument);
  NvMaxwellGrBufferSizes wrong = s;
  wrong.attrib += 0x1000;
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, wrong, &g_writes) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, s, nullptr) == NvMaxwellStatus::BadArgument);
  // The largest topology fits the write list: 8 GPCs of 3 PPCs.
  NvMaxwellChip gp104 = chip(0x134);
  NvMaxwellGrTopology big;
  big.gpc_nr = 6;
  big.ppc_nr = 3;
  big.tpc_total = 30;
  big.tpc_max = 5;
  big.ppc_tpc_max = 2;
  big.ppc_tpc_min = 1;
  for (uint32_t g = 0; g < 6; ++g) {
    big.tpc_nr[g] = 5;
    big.ppc_tpc_mask[g][0] = 0x3, big.ppc_tpc_mask[g][1] = 0xc, big.ppc_tpc_mask[g][2] = 0x10;
    big.ppc_tpc_nr[g][0] = 2, big.ppc_tpc_nr[g][1] = 2, big.ppc_tpc_nr[g][2] = 1;
  }
  CHECK(nvmaxwell_gr_buffer_sizes(gp104, big, &s) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_buffer_writes(gp104, big, kVa, s, &g_writes) == NvMaxwellStatus::Ok);
  CHECK_EQ(g_writes.count, 17u + 18 * 7 + 2);
}

void test_patch_list() {
  std::vector<uint8_t> memory(kGrPatchListBytes, 0xcd);
  NvMaxwellPatchList list(ByteView(memory.data(), memory.size()));
  CHECK_EQ(list.capacity(), 512u);
  CHECK(list.add(0x40800c, 0x1234) == NvMaxwellStatus::Ok);
  CHECK_EQ(list.count(), 1u);
  CHECK(memory[0] == 0x0c && memory[1] == 0x80 && memory[2] == 0x40 && memory[3] == 0x00);
  CHECK(memory[4] == 0x34 && memory[5] == 0x12 && memory[6] == 0 && memory[7] == 0);
  CHECK(memory[8] == 0xcd);
  // A whole write list; all or nothing.
  NvMaxwellChip c = chip(0x124);
  const NvMaxwellGrTopology t = topology(c, {0x3, 0x4}, {0x3});
  NvMaxwellGrBufferSizes s;
  CHECK(nvmaxwell_gr_buffer_sizes(c, t, &s) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_buffer_writes(c, t, kVa, s, &g_writes) == NvMaxwellStatus::Ok);
  CHECK(list.add(g_writes) == NvMaxwellStatus::Ok);
  CHECK_EQ(list.count(), 1 + g_writes.count);
  // Pair i is at 8 i.
  const uint32_t last = list.count() - 1;
  const uint32_t at = last * 8;
  const uint32_t address = memory[at] | memory[at + 1] << 8 | memory[at + 2] << 16 | uint32_t{memory[at + 3]} << 24;
  CHECK_EQ(address, g_writes.items[g_writes.count - 1].offset);
  // A masked write, an unaligned address, an overflowed list: refused, nothing added.
  NvMaxwellRegWrites bad;
  bad.add(0x400000, 1);
  bad.add(0x400004, 1, 0xf);
  CHECK(list.add(bad) == NvMaxwellStatus::BadArgument);
  bad.count = 0;
  bad.add(0x400002, 1);
  CHECK(list.add(bad) == NvMaxwellStatus::BadArgument);
  bad.count = 0;
  bad.overflow = true;
  CHECK(list.add(bad) == NvMaxwellStatus::OutOfMemory);
  CHECK_EQ(list.count(), 1 + g_writes.count);
  // Full.
  std::vector<uint8_t> small(24, 0);
  NvMaxwellPatchList three(ByteView(small.data(), small.size()));
  CHECK_EQ(three.capacity(), 3u);
  NvMaxwellRegWrites four;
  for (uint32_t i = 0; i < 4; ++i) four.add(0x400000 + 4 * i, i);
  CHECK(three.add(four) == NvMaxwellStatus::OutOfMemory);
  CHECK_EQ(three.count(), 0u);
  for (uint32_t i = 0; i < 3; ++i) CHECK(three.add(0x400000, i) == NvMaxwellStatus::Ok);
  CHECK(three.add(0x400000, 3) == NvMaxwellStatus::OutOfMemory);
  three.clear();
  CHECK_EQ(three.count(), 0u);
  NvMaxwellPatchList none(ByteView(small.data(), 7));
  CHECK(none.add(0x400000, 0) == NvMaxwellStatus::OutOfMemory);
}

uint32_t word(const std::vector<uint8_t>& m, uint32_t at) {
  return m[at] | m[at + 1] << 8 | m[at + 2] << 16 | uint32_t{m[at + 3]} << 24;
}
void put(std::vector<uint8_t>& m, uint32_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) m[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

void test_context() {
  std::vector<uint8_t> golden(0x400);
  for (uint32_t i = 0; i < golden.size(); ++i) golden[i] = static_cast<uint8_t>(i * 7 + 1);
  put(golden, kGrContextMagicOffset, kGrContextMagic);
  {
    // NVIDIA firmware.
    std::vector<uint8_t> ctx(0x800, 0xee);
    NvMaxwellGrContextParams p{0x12'3456'7000, 31, false};
    CHECK(nvmaxwell_gr_context_from_golden(ConstByteView(golden.data(), golden.size()), ByteView(ctx.data(), ctx.size()), p) ==
          NvMaxwellStatus::Ok);
    CHECK_EQ(word(ctx, 0x10), 31u);
    CHECK_EQ(word(ctx, 0x14), 0x34567000u);
    CHECK_EQ(word(ctx, 0x18), 0x12u);
    CHECK_EQ(word(ctx, 0x1c), 1u);
    for (uint32_t at : {0x20u, 0x28u, 0x2cu, 0xf4u, 0xf8u}) CHECK_EQ(word(ctx, at), 0u);
    // Everything else is the golden image; past it, the context is untouched.
    for (uint32_t at : {0x00u, 0x04u, 0x24u, 0x30u, 0xfcu, 0x100u, 0x3fcu}) CHECK_EQ(word(ctx, at), word(golden, at));
    CHECK(ctx[0x400] == 0xee && ctx[0x7ff] == 0xee);
  }
  {
    // nouveau's firmware: no magic needed, two words.
    std::vector<uint8_t> plain = golden;
    put(plain, kGrContextMagicOffset, 0);
    std::vector<uint8_t> ctx(0x400, 0);
    NvMaxwellGrContextParams p{0x80'0000'0100, 12, true};
    CHECK(nvmaxwell_gr_context_from_golden(ConstByteView(plain.data(), plain.size()), ByteView(ctx.data(), ctx.size()), p) ==
          NvMaxwellStatus::Ok);
    CHECK_EQ(word(ctx, 0x00), 12u);
    CHECK_EQ(word(ctx, 0x04), 0x80000001u);
    CHECK_EQ(word(ctx, 0x10), word(plain, 0x10));
    // A VA that is not 256-byte aligned.
    p.patch_va = 0x1080;
    CHECK(nvmaxwell_gr_context_header(ByteView(ctx.data(), ctx.size()), p) == NvMaxwellStatus::BadArgument);
  }
  {
    // Failures write nothing.
    std::vector<uint8_t> ctx(0x400, 0xee);
    const std::vector<uint8_t> before = ctx;
    NvMaxwellGrContextParams p{0x1000, 1, false};
    std::vector<uint8_t> nomagic = golden;
    put(nomagic, kGrContextMagicOffset, 0xad0becab);   // a local (per-GPC) image
    CHECK(nvmaxwell_gr_context_from_golden(ConstByteView(nomagic.data(), nomagic.size()), ByteView(ctx.data(), ctx.size()), p) ==
          NvMaxwellStatus::BadFirmware);
    CHECK(nvmaxwell_gr_context_from_golden(ConstByteView(golden.data(), 0xff), ByteView(ctx.data(), ctx.size()), p) ==
          NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_context_from_golden(ConstByteView(golden.data(), golden.size()), ByteView(ctx.data(), 0x3fc), p) ==
          NvMaxwellStatus::BadArgument);
    p.patch_va = 1ull << 40;
    CHECK(nvmaxwell_gr_context_from_golden(ConstByteView(golden.data(), golden.size()), ByteView(ctx.data(), ctx.size()), p) ==
          NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_context_header(ByteView(ctx.data(), 0xfc), {0x1000, 1, false}) == NvMaxwellStatus::BadArgument);
    CHECK(ctx == before);
  }
}

void test_instance() {
  std::vector<uint8_t> inst(0x1000, 0xaa);
  CHECK(nvmaxwell_gr_bind_context(ByteView(inst.data(), inst.size()), 0xab'1234'5000) == NvMaxwellStatus::Ok);
  CHECK_EQ(word(inst, 0x210), 0x12345004u);
  CHECK_EQ(word(inst, 0x214), 0xabu);
  CHECK_EQ(word(inst, 0x20c), 0xaaaaaaaau);
  CHECK_EQ(word(inst, 0x218), 0xaaaaaaaau);
  CHECK(nvmaxwell_gr_unbind_context(ByteView(inst.data(), inst.size())) == NvMaxwellStatus::Ok);
  CHECK_EQ(word(inst, 0x210), 0u);
  CHECK_EQ(word(inst, 0x214), 0u);
  const std::vector<uint8_t> before = inst;
  CHECK(nvmaxwell_gr_bind_context(ByteView(inst.data(), inst.size()), 0x1234'5800) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_bind_context(ByteView(inst.data(), inst.size()), 1ull << 40) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_bind_context(ByteView(inst.data(), 0x214), 0x1000) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_unbind_context(ByteView(inst.data(), 0x217)) == NvMaxwellStatus::BadArgument);
  CHECK(inst == before);
}

}  // namespace

int main() {
  test_sizes();
  test_writes_gm204();
  test_writes_gm20b();
  test_writes_gp100();
  test_writes_gp104();
  test_write_arguments();
  test_patch_list();
  test_context();
  test_instance();
  return nvmaxtest::report("NvMaxwellGrContextTest");
}
