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

// PFIFO initialization and runlists against docs/Hardware/Nvidia/MemoryAndFifo.md 7.2-7.10 and 10.6: the exact write sequence of every
// generation's PFIFO init on register models (NV04, NV17, the three NV40 RAMFC variants, NV50, GF100 with three and two PBDMAs, GK104,
// GM200, GV100, TU102, the GA100 runlist block), dead GPUs, the non-stall enable, every runlist entry form worked out by hand from 10.6,
// the TSG grouping rules, the submit of every generation with its pending poll and timeout, and the double-buffered runlist.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using A = NvMemFifoAperture;
using W = NvMemFifoWait;
using Writes = std::vector<RegisterModel::Write>;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

uint32_t word(const std::vector<uint8_t>& memory, uint64_t offset) {
  uint32_t v = 0;
  if (!nvmf_load32(ConstByteView(memory.data(), memory.size()), offset, &v)) ++nvmftest::g_failed;
  return v;
}
ByteView view(std::vector<uint8_t>& memory) { return ByteView(memory.data(), memory.size()); }
ArrayView<const NvMemFifoRunlistItem> items(const std::vector<NvMemFifoRunlistItem>& v) {
  return ArrayView<const NvMemFifoRunlistItem>(v.data(), v.size());
}

NvMemFifoPraminLayout layout(const NvMemFifoChip& chip) {
  NvMemFifoPraminLayout l;
  if (!nvmf_pramin_layout(chip, 0x0300, &l)) ++nvmftest::g_failed;
  return l;
}

Writes nv04_tail(uint32_t no_channel) {
  return {{0x003204, no_channel}, {0x002100, 0xffffffff}, {0x002140, 0xffffffff}, {0x003200, 1}, {0x003250, 1}, {0x002500, 1}};
}

void nv04_init() {
  {
    const NvMemFifoChip chip = nvmftest::chip(0x04);
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_nv04_fifo_init(chip, bar0, layout(chip), 0) == W::Ok);
    Writes w = {{0x002040, 0xff}, {0x002044, 0x0101ffff}, {0x002210, 0x03030100}, {0x002218, 0x188}, {0x002214, 0x180}};
    for (const auto& t : nv04_tail(0xf)) w.push_back(t);
    CHECK(bar0.wrote_exactly(w));
  }
  {
    const NvMemFifoChip chip = nvmftest::chip(0x20);   // NV17 class: 64-byte RAMFC bit
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_nv04_fifo_init(chip, bar0, layout(chip), 0) == W::Ok);
    Writes w = {{0x002040, 0xff}, {0x002044, 0x0101ffff}, {0x002210, 0x03030100}, {0x002218, 0x188}, {0x002214, 0x10180}};
    for (const auto& t : nv04_tail(0x1f)) w.push_back(t);
    CHECK(bar0.wrote_exactly(w));
  }
  struct Case {
    uint16_t chipset;
    Writes ramfc;
  };
  const Case cases[] = {
      {0x40, {{0x002220, 0x00030002}}},
      {0x48, {{0x002220, 0x00030002}}},
      {0x47, {{0x002230, 1}, {0x002220, 0x00030002}}},
      {0x4b, {{0x002230, 1}, {0x002220, 0x00030002}}},
      {0x44, {{0x002230, 0}, {0x002220, 0x00030ffa}}},   // 256 MiB: (0x10000000 - 0x80000 + 0x20000) >> 16
      {0x4e, {{0x002230, 0}, {0x002220, 0x00030ffa}}},
  };
  for (const Case& c : cases) {
    const NvMemFifoChip chip = nvmftest::chip(c.chipset);
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_nv04_fifo_init(chip, bar0, layout(chip), 0x10000000) == W::Ok);
    Writes w = {{0x002040, 0xff}, {0x002044, 0x2101ffff}, {0x002058, 1}, {0x002210, 0x03030100}, {0x002218, 0x180}};
    for (const auto& t : c.ramfc) w.push_back(t);
    for (const auto& t : nv04_tail(0x1f)) w.push_back(t);
    CHECK(bar0.wrote_exactly(w));
  }
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoPraminLayout l = layout(nvmftest::chip(0x04));
  l.ramht_bytes = 0x6000;   // 3072 entries: not a power of two
  CHECK(nvmf_nv04_fifo_init(nvmftest::chip(0x04), bar0, l, 0) == W::BadArgument);
  l = layout(nvmftest::chip(0x44));
  CHECK(nvmf_nv04_fifo_init(nvmftest::chip(0x44), bar0, l, 0x40000) == W::BadArgument);   // NV44 RAMFC needs the VRAM size
  CHECK(nvmf_nv04_fifo_init(nvmftest::chip(0x50), bar0, l, 0) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void nv50_init() {
  for (const uint16_t c : {0x50, 0x92}) {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(0x000200, 0xffffffff);
    CHECK(nvmf_nv50_fifo_init(nvmftest::chip(c), bar0, time, 0x12'3000) == W::Ok);
    Writes w = {{0x000200, 0xfffffeff}, {0x000200, 0xffffffff}, {0x00250c, 0x6f3cfc34}, {0x002044, 0x01003fff},
                {0x002100, 0xffffffff}, {0x002140, 0xbfffffff}};
    for (uint32_t i = 0; i < 128; ++i) w.push_back({0x002600 + 4 * i, 0});
    for (const RegisterModel::Write& t : Writes{{0x0032f4, 0x123}, {0x0032ec, 0}, {0x003200, 1}, {0x003250, 1}, {0x002500, 1}}) w.push_back(t);
    CHECK(bar0.wrote_exactly(w));
  }
  RegisterModel stuck("bar0", kBar0);
  FakeDriverTime time;
  stuck.define(0x0032ec).on_write([&](uint64_t v) { stuck.poke(0x0032ec, v | 0x100); });
  CHECK(nvmf_nv50_fifo_init(nvmftest::chip(0x84), stuck, time, 0x1000) == W::Timeout);
  CHECK(stuck.writes_to(0x003200).empty());   // nothing after the failed runlist update
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvmf_nv50_fifo_init(nvmftest::chip(0x84), bar0, time, 0x1800) == W::BadArgument);
  CHECK(nvmf_nv50_fifo_init(nvmftest::chip(0xc0), bar0, time, 0x1000) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

// 0x000204 keeps only the bits of the PBDMAs that exist.
void pbdmas_present(RegisterModel& bar0, uint32_t present, uint32_t old) {
  bar0.poke(0x000204, old);
  bar0.define(0x000204).on_write([&bar0, present](uint64_t v) { bar0.poke(0x000204, v & present); });
}

void gf100_init() {
  {
    RegisterModel bar0("bar0", kBar0);
    pbdmas_present(bar0, 7, 1);
    bar0.poke(0x002a04, 0x8001ffff);
    for (uint32_t p = 0; p < 3; ++p) bar0.poke(0x04013c + 0x2000 * p, 0xffffffff);
    NvMemFifoPbdmas pb;
    CHECK(nvmf_gf100_fifo_init(nvmftest::chip(0xc4), bar0, 0x100000, &pb) == W::Ok);
    CHECK(pb.mask == 7 && pb.count == 3);
    Writes w = {{0x000204, 0xffffffff}, {0x000204, 1}, {0x000204, 7}, {0x002204, 7},
                {0x002208, ~1u}, {0x00220c, ~2u}, {0x002210, ~2u}, {0x002214, ~2u}, {0x002218, ~4u}, {0x00221c, ~2u},
                {0x002a04, 0xbfffffff}};
    for (uint32_t p = 0; p < 3; ++p) {
      const uint32_t b = 0x040000 + 0x2000 * p;
      for (const RegisterModel::Write& t : Writes{{b + 0x13c, 0xeffffeff}, {b + 0x108, 0xffffffff}, {b + 0x10c, 0xfffffeff}}) w.push_back(t);
    }
    for (const RegisterModel::Write& t : Writes{{0x002200, 1}, {0x002254, 0x10000100}, {0x002100, 0xffffffff}, {0x002140, 0x7fffffff}, {0x002628, 1}})
      w.push_back(t);
    CHECK(bar0.wrote_exactly(w));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // two PBDMAs: no per-engine selection
    pbdmas_present(bar0, 3, 0);
    NvMemFifoPbdmas pb;
    CHECK(nvmf_gf100_fifo_init(nvmftest::chip(0xc1), bar0, 0, &pb) == W::Ok && pb.count == 2);
    CHECK(bar0.writes_to(0x002208).empty() && bar0.writes_to(0x042108).size() == 1 && bar0.writes_to(0x044108).empty());
  }
  RegisterModel none("bar0", kBar0);   // reads 0: no PBDMA answers
  NvMemFifoPbdmas pb;
  CHECK(nvmf_gf100_fifo_init(nvmftest::chip(0xc0), none, 0, &pb) == W::NoDevice);
  CHECK(none.wrote_exactly({{0x000204, 0xffffffff}, {0x000204, 0}}));
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvmf_gf100_fifo_init(nvmftest::chip(0xc0), dead, 0, &pb) == W::NoDevice);
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvmf_gf100_fifo_init(nvmftest::chip(0xc0), bar0, 0x1800, &pb) == W::BadArgument);
  CHECK(nvmf_gf100_fifo_init(nvmftest::chip(0xe4), bar0, 0, &pb) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void gk104_init() {
  {
    // GK104: probe, mask, FB timeout, PBDMA interrupts (no TIMEOUT before GK208), PTOP, PBDMA runlists, USERD base.
    RegisterModel bar0("bar0", kBar0);
    pbdmas_present(bar0, 7, 7);
    bar0.poke(0x022700, 0x00000003);       // a GR record
    bar0.poke(0x002390 + 4, 0x6);
    NvMemFifoPbdmas pb;
    NvMemFifoTopology t;
    CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0xe4), bar0, 0x200000, &pb, &t) == W::Ok);
    CHECK(pb.mask == 7 && pb.runlists[1] == 6 && t.count == 1 && t.engines[0].type == kNvmfEngineGr);
    Writes w = {{0x000204, 0xffffffff}, {0x000204, 7}, {0x000204, 7}, {0x002a04, 0xbfffffff}};
    for (uint32_t p = 0; p < 3; ++p) {
      const uint32_t b = 0x040000 + 0x2000 * p;
      for (const RegisterModel::Write& x : Writes{{b + 0x13c, 0}, {b + 0x108, 0xffffffff}, {b + 0x10c, 0xfffffeff}, {b + 0x148, 0xffffffff},
                                                  {b + 0x14c, 0xffffffff}})
        w.push_back(x);
    }
    for (const RegisterModel::Write& x : Writes{{0x002254, 0x10000200}, {0x002100, 0xffffffff}, {0x002140, 0x7fffffff}}) w.push_back(x);
    CHECK(bar0.wrote_exactly(w));
    CHECK(bar0.read_count(0x002390 + 8) == 1 && bar0.read_count(0x002390 + 12) == 0);
  }
  {
    // GM200: PBDMA count from 0x002004, GK208+ TIMEOUT.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x002004, 0x00000102);
    NvMemFifoPbdmas pb;
    NvMemFifoTopology t;
    CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0x124), bar0, 0, &pb, &t) == W::Ok && pb.mask == 3 && pb.count == 2);
    CHECK(bar0.writes_to(0x000204) == std::vector<uint64_t>{3});
    CHECK(bar0.writes_to(0x04012c) == std::vector<uint64_t>{0x000f4240} && bar0.writes_to(0x04212c) == std::vector<uint64_t>{0x000f4240});
    CHECK(bar0.writes_to(0x002254).size() == 1);
  }
  {
    // GK208 (0x106) probes and writes TIMEOUT.
    RegisterModel bar0("bar0", kBar0);
    pbdmas_present(bar0, 1, 0);
    NvMemFifoPbdmas pb;
    NvMemFifoTopology t;
    CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0x106), bar0, 0, &pb, &t) == W::Ok && pb.count == 1);
    CHECK(bar0.writes_to(0x04012c).size() == 1);
  }
  {
    // GV100: no USERD array.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x002004, 4);
    NvMemFifoPbdmas pb;
    NvMemFifoTopology t;
    CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0x140), bar0, 0x1234, &pb, &t) == W::Ok && pb.count == 4);
    CHECK(bar0.writes_to(0x002254).empty() && bar0.writes_to(0x000204).size() == 1 && bar0.writes_to(0x002a04).size() == 1);
  }
  {
    // TU102: 0xb65000 bit 31 instead of 0x000204 and 0x002a04.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x002004, 2);
    bar0.poke(0xb65000, 0x00000005);
    NvMemFifoPbdmas pb;
    NvMemFifoTopology t;
    CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0x164), bar0, 0, &pb, &t) == W::Ok);
    CHECK(bar0.writes_to(0xb65000) == std::vector<uint64_t>{0x80000005});
    CHECK(bar0.writes_to(0x000204).empty() && bar0.writes_to(0x002a04).empty() && bar0.writes_to(0x002254).empty());
    CHECK(bar0.writes_to(0x04212c).size() == 1 && bar0.writes_to(0x04412c).empty());
  }
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  NvMemFifoPbdmas pb;
  NvMemFifoTopology t;
  CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0x124), dead, 0, &pb, &t) == W::NoDevice);
  CHECK(dead.write_count() == 0);
  CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0xe4), dead, 0, &pb, &t) == W::NoDevice);
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0xe4), bar0, 0x10, &pb, &t) == W::BadArgument);
  CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0xc0), bar0, 0, &pb, &t) == W::Unsupported);
  CHECK(nvmf_gk104_fifo_init(nvmftest::chip(0x172), bar0, 0, &pb, &t) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void ga100_init() {
  const uint32_t b = 0x2c000;
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(b + 0x004, 0x00c0000b);
  bar0.poke(b + 0x008, 0x00050000);
  bar0.poke(b + 0x010, 0x80040000);
  bar0.poke(b + 0x014, 0x80040801);
  bar0.poke(b + 0x160, 0x80000123);
  bar0.poke(b + 0x164, 0x00000456);
  bar0.poke(b + 0x300, 0x00000007);
  NvMemFifoRunlistBlock rb;
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x172), bar0, b, &rb) == W::Ok);
  CHECK(rb.base == b && rb.channels == 2048 && rb.channel_ram == 0x00c00000 && rb.doorbell_id == 5);
  CHECK(rb.pbdma[0].valid && rb.pbdma[0].id == 0 && rb.pbdma[0].base == 0x40000);
  CHECK(rb.pbdma[1].valid && rb.pbdma[1].id == 1 && rb.pbdma[1].base == 0x40800);
  CHECK(rb.vector[0] == 0x123 && rb.vector[1] == 0x456);
  CHECK(bar0.wrote_exactly({{b + 0x088, 0}, {b + 0x098, 0}, {b + 0x300, 0x80000007}, {b + 0x100, 0xffffffff}, {b + 0x140, 0xffffffff},
                            {b + 0x120, 0x000f1307}, {b + 0x148, 0xffffffff}, {b + 0x128, 0},
                            {0x40108, 0xffffffff}, {0x40148, 0xffffffff}, {0x40170, 0xffffffff}, {0x40180, 0xffffffff},
                            {0x40908, 0xffffffff}, {0x40948, 0xffffffff}, {0x40970, 0xffffffff}, {0x40980, 0xffffffff}}));
  {
    RegisterModel one("bar0", kBar0);   // PBDMA 1 not valid: only PBDMA 0 gets its interrupts
    one.poke(b + 0x004, 0x00c00009);
    one.poke(b + 0x010, 0x80040000);
    CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x194), one, b, &rb) == W::Ok && rb.channels == 512 && !rb.pbdma[1].valid);
    CHECK(one.writes_to(0x40908).empty() && one.writes_to(0x40108).size() == 1);
  }
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x172), dead, b, &rb) == W::NoDevice);
  CHECK(dead.write_count() == 0);
  RegisterModel other("bar0", kBar0);
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x172), other, b + 0x200, &rb) == W::BadArgument);
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x172), other, 0, &rb) == W::BadArgument);
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x164), other, b, &rb) == W::Unsupported);
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x180), other, b, &rb) == W::Unsupported);
  other.poke(b + 0x004, 0x00c0000b);
  other.poke(b + 0x010, 0x80000400);   // valid but below the PBDMA space
  CHECK(nvmf_ga100_runlist_init(nvmftest::chip(0x172), other, b, &rb) == W::NoDevice);
  CHECK(other.write_count() == 0);

  RegisterModel ce("bar0", kBar0);
  ce.poke(0x104424 + 0x80 * 2, 0xffff0abc);
  CHECK(nvmf_ga100_ce_nonstall_vector(nvmftest::chip(0x172), ce, 2).value() == 0xabc);
  CHECK(!nvmf_ga100_ce_nonstall_vector(nvmftest::chip(0x164), ce, 2).has_value());
}

void nonstall() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x002140, 0xbfffffff);
  CHECK(nvmf_fifo_nonstall_enable(nvmftest::chip(0x84), bar0, true) == W::Ok && bar0.peek(0x002140) == 0xffffffff);
  CHECK(nvmf_fifo_nonstall_enable(nvmftest::chip(0x84), bar0, false) == W::Ok && bar0.peek(0x002140) == 0xbfffffff);
  bar0.poke(0x002140, 0x7fffffff);
  CHECK(nvmf_fifo_nonstall_enable(nvmftest::chip(0xc0), bar0, true) == W::Ok && bar0.peek(0x002140) == 0xffffffff);
  CHECK(nvmf_fifo_nonstall_enable(nvmftest::chip(0x164), bar0, false) == W::Ok && bar0.peek(0x002140) == 0x7fffffff);
  CHECK(nvmf_fifo_nonstall_enable(nvmftest::chip(0x50), bar0, true) == W::Unsupported);
  CHECK(nvmf_fifo_nonstall_enable(nvmftest::chip(0x172), bar0, true) == W::Unsupported);
}

NvMemFifoRunlistItem channel(uint32_t id, uint64_t instance = 0, uint8_t runqueue = 0, uint64_t userd = 0) {
  NvMemFifoRunlistItem i;
  i.id = id;
  i.instance = instance;
  i.runqueue = runqueue;
  i.userd = userd;
  return i;
}
NvMemFifoRunlistItem tsg(uint32_t id, uint32_t channels) {
  NvMemFifoRunlistItem i;
  i.tsg = true;
  i.id = id;
  i.tsg_channels = channels;
  return i;
}

void entries() {
  std::vector<uint8_t> e(16, 0xee);
  CHECK(nvmf_runlist_entry(nvmftest::chip(0x50), channel(5), view(e)) && word(e, 0) == 5 && word(e, 4) == 0xeeeeeeee);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x84), channel(0x80), view(e)));
  CHECK(nvmf_runlist_entry(nvmftest::chip(0xc0), channel(5), view(e)) && word(e, 0) == 5 && word(e, 4) == 4);
  CHECK(nvmf_runlist_entry(nvmftest::chip(0xe4), channel(0xfff), view(e)) && word(e, 0) == 0xfff && word(e, 4) == 0);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0xe4), tsg(3, 2), view(e)));              // no TSGs on GK104
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0xe4), channel(1, 0, 1), view(e)));       // no runqueue selector before GP100
  CHECK(nvmf_runlist_entry(nvmftest::chip(0xf0), tsg(3, 2), view(e)) && word(e, 0) == 0x0a00e003 && word(e, 4) == 0);
  NvMemFifoRunlistItem t = tsg(0xfff, 63);
  t.timeslice = {1, 0};
  CHECK(nvmf_runlist_entry(nvmftest::chip(0x117), t, view(e)) && word(e, 0) == (0xfc000000u | (1u << 18) | 0x2000u | 0xfff));
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x117), tsg(1, 64), view(e)));
  CHECK(nvmf_runlist_entry(nvmftest::chip(0x117), channel(7, 0x12345000), view(e)) && word(e, 0) == 7 && word(e, 4) == 0x12345);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x117), channel(7, 0x12345800), view(e)));
  CHECK(nvmf_runlist_entry(nvmftest::chip(0x130), channel(7, 0x5000, 1), view(e)) && word(e, 0) == 0x4007 && word(e, 4) == 5);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x130), channel(7, 0x5000, 2), view(e)));
  CHECK(nvmf_runlist_entry(nvmftest::chip(0x140), channel(9, 0x2'0000'3000ull, 1, 0x1'0000'0200ull), view(e)));
  CHECK(word(e, 0) == 0x202 && word(e, 4) == 1 && word(e, 8) == 0x3009 && word(e, 12) == 2);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x140), channel(9, 0x3000, 0, 0x100), view(e)));   // USERD not 512-byte aligned
  CHECK(nvmf_runlist_entry(nvmftest::chip(0x172), tsg(4, 128), view(e)));
  CHECK(word(e, 0) == 0x80030001 && word(e, 4) == 128 && word(e, 8) == 4 && word(e, 12) == 0);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x172), tsg(4, 129), view(e)));
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x172), tsg(4, 0), view(e)));
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x172), tsg(0x1000, 1), view(e)));
  t = tsg(1, 1);
  t.timeslice.timeout = 0;
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x172), t, view(e)));
  t.timeslice = {128, 16};
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x172), t, view(e)));
  std::vector<uint8_t> short_entry(8);
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x172), tsg(1, 1), view(short_entry)));
  CHECK(!nvmf_runlist_entry(nvmftest::chip(0x40), channel(1), view(e)));
}

void writer() {
  std::vector<uint8_t> buffer(64, 0xee);
  const NvMemFifoChip gv100 = nvmftest::chip(0x140);
  CHECK(nvmf_runlist_write(gv100, items({tsg(1, 2), channel(3, 0x3000), channel(4, 0x4000)}), view(buffer)).value() == 3);
  CHECK(word(buffer, 0) == 0x80030001 && word(buffer, 16 + 8) == 0x3003 && word(buffer, 32 + 8) == 0x4004 && word(buffer, 48) == 0xeeeeeeee);
  std::vector<uint8_t> untouched(64, 0xee);
  CHECK(!nvmf_runlist_write(gv100, items({channel(3, 0x3000)}), view(untouched)).has_value());              // GV100+: only TSGs
  CHECK(!nvmf_runlist_write(gv100, items({tsg(1, 2), channel(3, 0x3000)}), view(untouched)).has_value());   // one channel short
  CHECK(!nvmf_runlist_write(gv100, items({tsg(1, 1), tsg(2, 1), channel(3, 0x3000)}), view(untouched)).has_value());
  CHECK(!nvmf_runlist_write(gv100, items({tsg(1, 1), channel(3, 0x3000), channel(4, 0x4000)}), view(untouched)).has_value());
  CHECK(!nvmf_runlist_write(gv100, items({tsg(1, 4), channel(1, 0x1000), channel(2, 0x2000), channel(3, 0x3000), channel(4, 0x4000)}),
                            view(untouched)).has_value());   // five entries do not fit in 64 bytes
  CHECK(word(untouched, 0) == 0xeeeeeeee);
  // Before Volta a channel may stand alone, next to a TSG.
  const NvMemFifoChip gm107 = nvmftest::chip(0x117);
  CHECK(nvmf_runlist_write(gm107, items({channel(1, 0x1000), tsg(2, 1), channel(3, 0x3000)}), view(buffer)).value() == 3);
  CHECK(word(buffer, 0) == 1 && word(buffer, 8) == (0x04000000u | 0x02000000u | 0xc000u | 0x2000u | 2) && word(buffer, 16) == 3);
  CHECK(nvmf_runlist_write(gm107, items({}), view(buffer)).value() == 0);
  CHECK(!nvmf_runlist_write(nvmftest::chip(0x04), items({}), view(buffer)).has_value());
}

void submit() {
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    NvMemFifoRunlistTarget t;
    t.address = 0x89'a000ull;
    CHECK(nvmf_runlist_submit(nvmftest::chip(0x50), bar0, time, t, 3) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x0032f4, 0x89a}, {0x0032ec, 3}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    NvMemFifoRunlistTarget t;
    t.address = 0x45'6789'a000ull;
    t.aperture = A::SystemNonCoherent;
    CHECK(nvmf_runlist_submit(nvmftest::chip(0xc0), bar0, time, t, 2) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x002270, 0x3456789a}, {0x002274, 0x01f00002}}));
    CHECK(bar0.read_count(0x00227c) == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    NvMemFifoRunlistTarget t;
    t.address = 0x1000;
    t.runlist = 2;
    CHECK(nvmf_runlist_submit(nvmftest::chip(0x140), bar0, time, t, 0x40) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x002270, 1}, {0x002274, 0x00200040}}));
    CHECK(bar0.read_count(0x002284 + 16) == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    NvMemFifoRunlistTarget t;
    t.address = 0x45'6789'a000ull;
    t.runlist = 3;
    t.aperture = A::SystemNonCoherent;
    CHECK(nvmf_runlist_submit(nvmftest::chip(0x164), bar0, time, t, 5) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x002b30, 0x6789a003}, {0x002b34, 0x45}, {0x002b38, 5}}));
    CHECK(bar0.read_count(0x002b3c) == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    NvMemFifoRunlistTarget t;
    t.address = 0x45'6789'a000ull;
    t.block = 0x2c400;
    CHECK(nvmf_runlist_submit(nvmftest::chip(0x172), bar0, time, t, 0xffff) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x2c480, 0x6789a000}, {0x2c484, 0x45}, {0x2c488, 0xffff}}));
    CHECK(bar0.read_count(0x2c48c) == 1);
  }
  // Pending that never clears, per generation.
  struct Stuck {
    uint16_t chipset;
    uint32_t status;
    uint32_t bit;
  };
  for (const Stuck& s : {Stuck{0x84, 0x0032ec, 0x100}, Stuck{0xc0, 0x00227c, 1u << 20}, Stuck{0xe4, 0x002284, 1u << 20},
                         Stuck{0x164, 0x002b0c, 0x8000}, Stuck{0x172, 0x2c08c, 0x8000}}) {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(s.status, s.bit);
    if (s.chipset == 0x84) bar0.define(0x0032ec).on_write([&](uint64_t v) { bar0.poke(0x0032ec, v | 0x100); });
    NvMemFifoRunlistTarget t;
    t.address = 0x1000;
    t.block = 0x2c000;
    CHECK(nvmf_runlist_submit(nvmftest::chip(s.chipset), bar0, time, t, 1) == W::Timeout);
    CHECK(time.total_delay_us() >= 2'000'000);
  }
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  NvMemFifoRunlistTarget t;
  t.address = 0x1000;
  t.aperture = A::SystemCoherent;   // 7.10: VRAM or non-coherent only
  CHECK(nvmf_runlist_submit(nvmftest::chip(0xe4), bar0, time, t, 1) == W::BadArgument);
  t.aperture = A::SystemNonCoherent;
  CHECK(nvmf_runlist_submit(nvmftest::chip(0x84), bar0, time, t, 1) == W::BadArgument);   // NV50 runlists are in VRAM
  t.aperture = A::Vram;
  t.address = 0x1800;
  CHECK(nvmf_runlist_submit(nvmftest::chip(0xe4), bar0, time, t, 1) == W::BadArgument);
  t.address = 0x1000;
  CHECK(nvmf_runlist_submit(nvmftest::chip(0x84), bar0, time, t, 0x100) == W::BadArgument);
  t.runlist = 11;
  CHECK(nvmf_runlist_submit(nvmftest::chip(0x164), bar0, time, t, 1) == W::BadArgument);
  t.block = 0;
  CHECK(nvmf_runlist_submit(nvmftest::chip(0x172), bar0, time, t, 1) == W::BadArgument);
  CHECK(nvmf_runlist_submit(nvmftest::chip(0x180), bar0, time, t, 1) == W::Unsupported);
  CHECK(nvmf_runlist_submit(nvmftest::chip(0x40), bar0, time, t, 1) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void double_buffer() {
  std::vector<uint8_t> a(64, 0), b(64, 0);
  NvMemFifoRunlist list(nvmftest::chip(0xe4), {view(a), 0x10000, A::Vram}, {view(b), 0x20000, A::Vram}, 1);
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  CHECK(list.commit(bar0, time, items({channel(1), channel(2)})) == W::Ok && list.current() == 0 && list.count() == 2);
  CHECK(word(a, 0) == 1 && word(a, 8) == 2);
  CHECK(list.commit(bar0, time, items({channel(3)})) == W::Ok && list.current() == 1 && list.count() == 1);
  CHECK(word(b, 0) == 3 && word(a, 0) == 1);   // the submitted list was not touched
  CHECK(bar0.wrote_exactly({{0x002270, 0x10}, {0x002274, 0x00100002}, {0x002270, 0x20}, {0x002274, 0x00100001}}));
  // A list that cannot be written leaves everything as it was.
  CHECK(list.commit(bar0, time, items({channel(0x1000)})) == W::BadArgument && list.current() == 1 && list.count() == 1);
  CHECK(bar0.write_count() == 4);
  // A timed-out submit flips: the hardware may be reading the new buffer.
  bar0.poke(0x002284 + 8, 1u << 20);
  CHECK(list.commit(bar0, time, items({})) == W::Timeout && list.current() == 0 && list.count() == 0);
}

}  // namespace

int main() {
  nv04_init();
  nv50_init();
  gf100_init();
  gk104_init();
  ga100_init();
  nonstall();
  entries();
  writer();
  submit();
  double_buffer();
  return nvmftest::report("NvMemFifoFifoTest");
}
