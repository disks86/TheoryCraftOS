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

// Channels against docs/Hardware/Nvidia/MemoryAndFifo.md 10.2, 10.5 and 10.7: every RAMFC form with its words worked out by hand from the
// tables, the NV04-NV4x stop with its register save (and the partial-field registers), bind / enable / disable / preempt / unbind of
// every generation with exact writes and the 2000 ms preempt timeout, the GA100 channel-RAM commands and doorbell, USERD locations and
// clearing, and the GF100+ engine context pointers.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using A = NvMemFifoAperture;
using W = NvMemFifoWait;
using E = NvMemFifoContextEngine;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

uint32_t word(const std::vector<uint8_t>& memory, uint64_t offset) {
  uint32_t v = 0;
  if (!nvmf_load32(ConstByteView(memory.data(), memory.size()), offset, &v)) ++nvmftest::g_failed;
  return v;
}
ByteView view(std::vector<uint8_t>& memory) { return ByteView(memory.data(), memory.size()); }
void put(std::vector<uint8_t>& memory, uint64_t offset, uint32_t value) {
  if (!nvmf_store32(view(memory), offset, value)) ++nvmftest::g_failed;
}

// The words of a block between `from` and `to` that are not listed are zero.
bool others_zero(const std::vector<uint8_t>& m, uint64_t from, uint64_t to, std::initializer_list<uint32_t> listed) {
  for (uint64_t at = from; at < to; at += 4) {
    bool skip = false;
    for (const uint32_t l : listed) skip |= (from + l) == at;
    if (!skip && word(m, at) != 0) return false;
  }
  return true;
}

void nv04_ramfc() {
  NvMemFifoDmaChannel dma;
  dma.pushbuf_offset = 0x1000;
  dma.pushbuf_object = 0x18a00;
  {
    std::vector<uint8_t> ramfc(0x800, 0xee);
    CHECK(nvmf_nv04_ramfc(nvmftest::chip(0x04), view(ramfc), 3, dma));
    const uint32_t b = 3 * 32;
    CHECK(word(ramfc, b) == 0x1000 && word(ramfc, b + 4) == 0x1000 && word(ramfc, b + 8) == 0x18a0 && word(ramfc, b + 0x10) == 0x00086078);
    CHECK(others_zero(ramfc, b, b + 32, {0, 4, 8, 0x10}) && word(ramfc, b - 4) == 0xeeeeeeee && word(ramfc, b + 32) == 0xeeeeeeee);
    dma.big_endian = true;
    CHECK(nvmf_nv04_ramfc(nvmftest::chip(0x04), view(ramfc), 3, dma) && word(ramfc, b + 0x10) == 0x80086078);
    dma.big_endian = false;
  }
  for (const uint16_t c : {0x10, 0x20}) {
    std::vector<uint8_t> ramfc(0x800, 0xee);
    const NvMemFifoChip chip = nvmftest::chip(c);
    CHECK(nvmf_nv04_ramfc(chip, view(ramfc), 31, dma));
    const uint32_t b = 31 * chip.ramfc_bytes;
    CHECK(word(ramfc, b) == 0x1000 && word(ramfc, b + 4) == 0x1000 && word(ramfc, b + 0xc) == 0x18a0 && word(ramfc, b + 0x14) == 0x00086078);
    CHECK(others_zero(ramfc, b, b + chip.ramfc_bytes, {0, 4, 0xc, 0x14}));
  }
  {
    std::vector<uint8_t> ramfc(0x1000, 0xee);
    dma.pushbuf_object = 0x123450;   // NV40: the whole word holds the instance
    CHECK(nvmf_nv04_ramfc(nvmftest::chip(0x40), view(ramfc), 1, dma));
    CHECK(word(ramfc, 128) == 0x1000 && word(ramfc, 132) == 0x1000 && word(ramfc, 128 + 0xc) == 0x12345 && word(ramfc, 128 + 0x18) == 0x30086078 &&
          word(ramfc, 128 + 0x3c) == 0x0001ffff);
    CHECK(others_zero(ramfc, 128, 256, {0, 4, 0xc, 0x18, 0x3c}));
    std::vector<uint8_t> untouched(0x800, 0xee);
    CHECK(!nvmf_nv04_ramfc(nvmftest::chip(0x04), view(untouched), 1, dma));   // > 16 bits on NV04
    dma.pushbuf_object = 0x18a08;
    CHECK(!nvmf_nv04_ramfc(nvmftest::chip(0x04), view(untouched), 1, dma));
    dma.pushbuf_object = 0x18a00;
    dma.pushbuf_offset = 2;
    CHECK(!nvmf_nv04_ramfc(nvmftest::chip(0x04), view(untouched), 1, dma));
    dma.pushbuf_offset = 0;
    CHECK(!nvmf_nv04_ramfc(nvmftest::chip(0x04), view(untouched), 16, dma));   // NV04 has 16 channels
    CHECK(!nvmf_nv04_ramfc(nvmftest::chip(0x40), view(untouched), 31, dma));   // past the view
    CHECK(!nvmf_nv04_ramfc(nvmftest::chip(0x50), view(untouched), 1, dma));
    CHECK(word(untouched, 32) == 0xeeeeeeee);
  }
}

void nv50_ramfc() {
  NvMemFifoNv50Ramfc r;
  r.instance = 0x1000'0000;
  r.gpfifo.address = 0x12'3456'7000ull;
  r.gpfifo.entries = 1024;
  r.pushbuf_object = 0x5520;
  {
    std::vector<uint8_t> block(0x10000, 0xee);
    CHECK(nvmf_nv50_ramfc(nvmftest::chip(0x50), view(block), r));
    CHECK(word(block, 0x3c) == 0x403f6078 && word(block, 0x44) == 0x01003fff && word(block, 0x48) == 0x552 && word(block, 0x50) == 0x34567000 &&
          word(block, 0x54) == 0x000a0012 && word(block, 0x60) == 0x7fffffff && word(block, 0x7c) == 0x30000fff &&
          word(block, 0x80) == 0x1c000540);
    CHECK(others_zero(block, 0, 0x200, {0x3c, 0x44, 0x48, 0x50, 0x54, 0x60, 0x7c, 0x80}) && word(block, 0x200) == 0xeeeeeeee);
  }
  {
    std::vector<uint8_t> block(0x10000, 0xee);
    CHECK(nvmf_nv50_ramfc(nvmftest::chip(0x84), view(block), r));
    const uint32_t f = 0x5400;
    CHECK(word(block, f + 0x80) == 0x1c000550 && word(block, f + 0x88) == 0x40011 && word(block, f + 0x98) == 0x10000);
    CHECK(others_zero(block, f, f + 0x100, {0x3c, 0x44, 0x48, 0x50, 0x54, 0x60, 0x7c, 0x80, 0x88, 0x98}));
    CHECK(word(block, 0x3c) == 0xeeeeeeee && word(block, f + 0x100) == 0xeeeeeeee);
  }
  std::vector<uint8_t> block(0x10000);
  NvMemFifoNv50Ramfc bad = r;
  bad.gpfifo.entries = 1000;
  CHECK(!nvmf_nv50_ramfc(nvmftest::chip(0x50), view(block), bad));
  bad = r;
  bad.gpfifo.address += 4;
  CHECK(!nvmf_nv50_ramfc(nvmftest::chip(0x50), view(block), bad));
  bad = r;
  bad.instance = 0x1'0000'0000ull;   // G84: RAMFC >> 8 must fit [23:0]
  CHECK(!nvmf_nv50_ramfc(nvmftest::chip(0x84), view(block), bad));
  CHECK(nvmf_nv50_ramfc(nvmftest::chip(0x50), view(block), bad));
  bad = r;
  bad.ramht_entries = 256;
  CHECK(!nvmf_nv50_ramfc(nvmftest::chip(0x50), view(block), bad));
  bad.ramht_entries = 8192;   // larger than the 0x8000-byte area
  CHECK(!nvmf_nv50_ramfc(nvmftest::chip(0x50), view(block), bad));
  CHECK(!nvmf_nv50_ramfc(nvmftest::chip(0xc0), view(block), r));
}

void gf100_ramfc() {
  NvMemFifoRamfc r;
  r.gpfifo.address = 0x12'3456'7000ull;
  r.gpfifo.entries = 512;
  r.userd = 0x3'0000'0400ull;
  r.userd_aperture = A::SystemCoherent;
  r.channel = 0x123;
  {
    std::vector<uint8_t> block(0x1000, 0xee);
    r.privileged = true;
    CHECK(!nvmf_ramfc(nvmftest::chip(0xc0), view(block), r));   // GF100 has no HCE_PRIV_MODE
    CHECK(word(block, 0) == 0xeeeeeeee);
    r.privileged = false;
    CHECK(nvmf_ramfc(nvmftest::chip(0xc0), view(block), r));
    CHECK(word(block, 0x08) == 0x402 && word(block, 0x0c) == 3 && word(block, 0x10) == 0xface && word(block, 0x30) == 0xfffff902 &&
          word(block, 0x48) == 0x34567000 && word(block, 0x4c) == 0x00090012 && word(block, 0x54) == 2 && word(block, 0x84) == 0x20400000 &&
          word(block, 0x94) == 0x30000fff && word(block, 0x9c) == 0x100 && word(block, 0xa4) == 0x1f1f1f1f && word(block, 0xa8) == 0x1f1f1f1f &&
          word(block, 0xac) == 0x1f && word(block, 0xb8) == 0xf8000000 && word(block, 0xf8) == 0x10003080 && word(block, 0xfc) == 0x10000010);
    CHECK(others_zero(block, 0, 0x200, {0x08, 0x0c, 0x10, 0x30, 0x48, 0x4c, 0x54, 0x84, 0x94, 0x9c, 0xa4, 0xa8, 0xac, 0xb8, 0xf8, 0xfc}));
    CHECK(word(block, 0x200) == 0xeeeeeeee);
  }
  {
    std::vector<uint8_t> block(0x1000, 0xee);
    r.privileged = true;
    CHECK(nvmf_ramfc(nvmftest::chip(0x134), view(block), r));
    CHECK(word(block, 0x54) == 0 && word(block, 0xa4) == 0 && word(block, 0xa8) == 0 && word(block, 0xe4) == 0x20 && word(block, 0xe8) == 0x123 &&
          word(block, 0x30) == 0xfffff902 && word(block, 0xfc) == 0x10000010);
    CHECK(others_zero(block, 0, 0x200, {0x08, 0x0c, 0x10, 0x30, 0x48, 0x4c, 0x84, 0x94, 0x9c, 0xac, 0xb8, 0xe4, 0xe8, 0xf8, 0xfc}));
  }
  {
    std::vector<uint8_t> block(0x1000, 0xee);
    put(block, 0x218, 0x3f);   // ENGINE_WFI_VEID: not RAMFC, kept
    CHECK(nvmf_ramfc(nvmftest::chip(0x164), view(block), r));
    CHECK(word(block, 0x08) == 0x402 && word(block, 0x30) == 0x7ffff902 && word(block, 0xe4) == 0x20 && word(block, 0xe8) == 0x123 &&
          word(block, 0xf4) == 0x1100 && word(block, 0xf8) == 0x10003080);
    CHECK(others_zero(block, 0, 0x200, {0x08, 0x0c, 0x10, 0x30, 0x48, 0x4c, 0x84, 0x94, 0xe4, 0xe8, 0xf4, 0xf8}));
    CHECK(word(block, 0x218) == 0x3f);
    r.privileged = false;
    CHECK(nvmf_ramfc(nvmftest::chip(0x140), view(block), r) && word(block, 0xe4) == 0 && word(block, 0xf4) == 0x1000);
  }
  {
    std::vector<uint8_t> block(0x1000, 0xee);
    r.nonstall_vector = 0xabc;
    r.userd = 0x123;   // ignored: GA100 takes USERD from the runlist entry
    CHECK(nvmf_ramfc(nvmftest::chip(0x172), view(block), r));
    CHECK(word(block, 0xf8) == 0x80000abc && word(block, 0x08) == 0 && word(block, 0x0c) == 0);
    CHECK(others_zero(block, 0, 0x200, {0x10, 0x30, 0x48, 0x4c, 0x84, 0x94, 0xe8, 0xf4, 0xf8}));
    r.nonstall_vector = 0x1000;
    CHECK(!nvmf_ramfc(nvmftest::chip(0x172), view(block), r));
    r.nonstall_vector = 0;
  }
  std::vector<uint8_t> block(0x1000);
  r.userd = 0x3'0000'0400ull;
  NvMemFifoRamfc bad = r;
  bad.userd = 0x1100;   // not 512-byte aligned
  CHECK(!nvmf_ramfc(nvmftest::chip(0xe4), view(block), bad));
  bad = r;
  bad.userd_aperture = A::Peer;
  CHECK(!nvmf_ramfc(nvmftest::chip(0xe4), view(block), bad));
  bad = r;
  bad.gpfifo.entries = 0;
  CHECK(!nvmf_ramfc(nvmftest::chip(0xe4), view(block), bad));
  bad = r;
  bad.gpfifo.address = uint64_t{1} << 40;
  CHECK(!nvmf_ramfc(nvmftest::chip(0xe4), view(block), bad));
  bad = r;
  bad.channel = 0x1000;
  CHECK(!nvmf_ramfc(nvmftest::chip(0xe4), view(block), bad));
  CHECK(!nvmf_ramfc(nvmftest::chip(0x180), view(block), r));   // GSP-RM
  CHECK(!nvmf_ramfc(nvmftest::chip(0x84), view(block), r));
  std::vector<uint8_t> small(0x200);
  CHECK(!nvmf_ramfc(nvmftest::chip(0xe4), view(small), r));
}

NvMemFifoChannelRef ref(uint32_t id, uint64_t instance = 0, uint32_t runlist = 0) {
  NvMemFifoChannelRef c;
  c.id = id;
  c.instance = instance;
  c.runlist = runlist;
  return c;
}

void control() {
  FakeDriverTime time;
  {
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_channel_bind(nvmftest::chip(0x40), bar0, ref(5)) == W::Ok && bar0.write_count() == 0);
    CHECK(nvmf_channel_bind(nvmftest::chip(0x40), bar0, ref(32)) == W::BadArgument);
    CHECK(nvmf_channel_enable(nvmftest::chip(0x40), bar0, ref(5)) == W::Ok && bar0.peek(0x002504) == 0x20);
    CHECK(nvmf_channel_disable(nvmftest::chip(0x40), bar0, ref(5)) == W::Unsupported);
    CHECK(nvmf_channel_unbind(nvmftest::chip(0x40), bar0, ref(5)) == W::Unsupported);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_channel_bind(nvmftest::chip(0x50), bar0, ref(5, 0x12'3450'0000ull)) == W::Ok);
    CHECK(nvmf_channel_bind(nvmftest::chip(0x84), bar0, ref(6, 0x1234'0000)) == W::Ok);
    CHECK(nvmf_channel_enable(nvmftest::chip(0x84), bar0, ref(6)) == W::Unsupported);
    CHECK(nvmf_channel_unbind(nvmftest::chip(0x84), bar0, ref(6)) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x002614, 0x80000000u | 0x1234500}, {0x002618, 0x80000000u | 0x123454}, {0x002618, 0}}));
    CHECK(nvmf_channel_bind(nvmftest::chip(0x84), bar0, ref(0, 0x1000)) == W::BadArgument);        // channel 0 is the PIO channel
    CHECK(nvmf_channel_bind(nvmftest::chip(0x84), bar0, ref(127, 0x1000)) == W::BadArgument);      // the marker
    CHECK(nvmf_channel_bind(nvmftest::chip(0x84), bar0, ref(1, 0x1'0000'0000ull)) == W::BadArgument);
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GF100
    bar0.poke(0x003004 + 8 * 9, 0x001f0001);
    const NvMemFifoChip c = nvmftest::chip(0xc0);
    NvMemFifoChannelRef ch = ref(9, 0x2'3456'7000ull);
    CHECK(nvmf_channel_bind(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_enable(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_disable(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_preempt(c, bar0, time, ch, false, 0) == W::Ok);
    CHECK(nvmf_channel_unbind(c, bar0, ch) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x003048, 0xc0234567}, {0x00304c, 0x001f0001}, {0x00304c, 0x001f0000}, {0x002634, 9}, {0x003048, 0}}));
    CHECK(nvmf_channel_preempt(c, bar0, time, ch, true, 1) == W::BadArgument);   // no TSGs
    CHECK(nvmf_channel_bind(c, bar0, ref(128, 0x1000)) == W::BadArgument);
    ch.aperture = A::Peer;
    CHECK(nvmf_channel_bind(c, bar0, ch) == W::BadArgument);
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GK110: channel RAM, TSG preempt
    bar0.poke(0x800004 + 8 * 0x200, 0x00030001);
    const NvMemFifoChip c = nvmftest::chip(0xf0);
    NvMemFifoChannelRef ch = ref(0x200, 0x7'0000'0000ull, 5);
    ch.aperture = A::SystemNonCoherent;
    CHECK(nvmf_channel_bind(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_enable(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_disable(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_preempt(c, bar0, time, ch, true, 0x12) == W::Ok);
    CHECK(nvmf_channel_preempt(c, bar0, time, ch, false, 0) == W::Ok);
    CHECK(nvmf_channel_unbind(c, bar0, ch) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x801000, 0xb0700000}, {0x801004, 0x00050001}, {0x801004, 0x00050401}, {0x801004, 0x00050c01},
                              {0x002634, 0x01000012}, {0x002634, 0x200}, {0x801000, 0}}));
    CHECK(nvmf_channel_bind(c, bar0, ref(1, 0x1000, 16)) == W::BadArgument);
    CHECK(nvmf_channel_bind(c, bar0, ref(4096, 0x1000)) == W::BadArgument);
  }
  {
    RegisterModel bar0("bar0", kBar0);   // a preempt that never finishes
    bar0.define(0x002634).on_write([&](uint64_t v) { bar0.poke(0x002634, v | (1u << 20)); });
    FakeDriverTime t;
    CHECK(nvmf_channel_preempt(nvmftest::chip(0x164), bar0, t, ref(3), false, 0) == W::Timeout && t.total_delay_us() >= 2'000'000);
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GA100: channel RAM per runlist, doorbell, TSG / runlist preempt
    const NvMemFifoChip c = nvmftest::chip(0x172);
    NvMemFifoChannelRef ch = ref(7);
    ch.block = 0x2c000;
    ch.channel_ram = 0xc00000;
    ch.block_channels = 2048;
    CHECK(nvmf_channel_bind(c, bar0, ch) == W::Ok && bar0.write_count() == 0);
    CHECK(nvmf_channel_enable(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_ram_command(c, bar0, ch, NvMemFifoChannelRamCommand::ClearPbdmaFaulted) == W::Ok);
    CHECK(nvmf_channel_ram_command(c, bar0, ch, NvMemFifoChannelRamCommand::ClearEngineFaulted) == W::Ok);
    CHECK(nvmf_channel_ram_command(c, bar0, ch, NvMemFifoChannelRamCommand::ForceContextReload) == W::Ok);
    CHECK(nvmf_channel_disable(c, bar0, ch) == W::Ok);
    CHECK(nvmf_channel_preempt(c, bar0, time, ch, true, 0x34) == W::Ok);
    CHECK(nvmf_runlist_preempt(c, bar0, time, 0x2c000) == W::Ok);
    CHECK(nvmf_channel_unbind(c, bar0, ch) == W::Ok);
    CHECK(bar0.wrote_exactly({{0xc0001c, 2}, {0x2c090, 7}, {0xc0001c, 0x11}, {0xc0001c, 0x21}, {0xc0001c, 0x200}, {0xc0001c, 3},
                              {0x2c098, 0x01000034}, {0x2c098, 0}, {0xc0001c, 0xffffffff}}));
    CHECK(nvmf_channel_preempt(c, bar0, time, ch, false, 0) == W::BadArgument);   // channels are preempted through their TSG
    ch.id = 2048;
    CHECK(nvmf_channel_enable(c, bar0, ch) == W::BadArgument);
    CHECK(nvmf_runlist_preempt(c, bar0, time, 0x2c200) == W::BadArgument);
    CHECK(nvmf_runlist_preempt(nvmftest::chip(0x164), bar0, time, 0x2c000) == W::Unsupported);
    CHECK(nvmf_channel_ram_command(nvmftest::chip(0x164), bar0, ch, NvMemFifoChannelRamCommand::Enable) == W::Unsupported);
    FakeDriverTime t;
    RegisterModel stuck("bar0", kBar0);
    stuck.define(0x2c098).on_write([&](uint64_t v) { stuck.poke(0x2c098, v | (1u << 21)); });
    CHECK(nvmf_runlist_preempt(c, stuck, t, 0x2c000) == W::Timeout);
  }
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvmf_channel_bind(nvmftest::chip(0x180), bar0, ref(1)) == W::Unsupported);
  CHECK(nvmf_channel_preempt(nvmftest::chip(0x84), bar0, time, ref(1), false, 0) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void nv04_stop() {
  {
    // NV10, channel 5 loaded: every field saved, the registers zeroed, GET/PUT reset, the "no channel" id loaded.
    const NvMemFifoChip chip = nvmftest::chip(0x10);
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x003204, 0x105);
    bar0.poke(0x002504, 0x30);
    bar0.poke(0x003220, 1);
    bar0.poke(0x003250, 0x11);
    const uint32_t regs[][2] = {{0x003240, 0x100}, {0x003244, 0x80}, {0x003248, 0x55}, {0x00322c, 0xabcd1234}, {0x0032a0, 0x00027777},
                                {0x003228, 0xe0000000}, {0x003224, 0x00086078}, {0x003280, 0x11111111}, {0x003254, 0x00000042}};
    for (const auto& r : regs) bar0.poke(r[0], r[1]);
    std::vector<uint8_t> ramfc(0x800, 0xee);
    CHECK(nvmf_nv04_channel_stop(chip, bar0, view(ramfc), 5) == W::Ok);
    const uint32_t b = 5 * 32;
    CHECK(word(ramfc, b) == 0x100 && word(ramfc, b + 4) == 0x80 && word(ramfc, b + 8) == 0x55 && word(ramfc, b + 0xc) == 0x77771234 &&
          word(ramfc, b + 0x10) == 0xe0000000 && word(ramfc, b + 0x14) == 0x00086078 && word(ramfc, b + 0x18) == 0x11111111 &&
          word(ramfc, b + 0x1c) == 0x42);
    CHECK(bar0.peek(0x00322c) == 0 && bar0.peek(0x0032a0) == 0 && bar0.peek(0x003248) == 0 && bar0.peek(0x003254) == 0);
    CHECK(bar0.peek(0x003204) == 0x1f && bar0.peek(0x003200) == 1 && bar0.peek(0x003250) == 1 && bar0.peek(0x003220) == 0);
    CHECK(bar0.peek(0x002504) == 0x10 && bar0.writes_to(0x002500) == (std::vector<uint64_t>{0, 1}));
    CHECK(bar0.wrote_in_order({{0x002500, 0}, {0x003220, 0}, {0x003200, 0}, {0x003250, 0x10}, {0x003240, 0}, {0x003244, 0}, {0x003204, 0x1f},
                               {0x003200, 1}, {0x003250, 1}, {0x002504, 0x10}, {0x002500, 1}}));
  }
  {
    // NV40: DMA_FETCH [27:0] with 0x002058 [29:28], DMA_TIMESLICE [16:0]; the two PFIFO-wide registers lose only those bits.
    const NvMemFifoChip chip = nvmftest::chip(0x40);
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x003204, 2);
    bar0.poke(0x003224, 0xf0086078);
    bar0.poke(0x002058, 0x30000001);
    bar0.poke(0x002044, 0x2101ffff);
    bar0.poke(0x00330c, 0x777);
    std::vector<uint8_t> ramfc(0x1000);
    CHECK(nvmf_nv04_channel_stop(chip, bar0, view(ramfc), 2) == W::Ok);
    CHECK(word(ramfc, 256 + 0x18) == 0x30086078 && word(ramfc, 256 + 0x3c) == 0x1ffff && word(ramfc, 256 + 0x54) == 0x777);
    CHECK(bar0.peek(0x003224) == 0 && bar0.peek(0x002058) == 0x00000001 && bar0.peek(0x002044) == 0x21000000);
  }
  {
    // Not loaded: no save, only the MODE bit and CACHES.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x003204, 3);
    bar0.poke(0x002504, 0xff);
    std::vector<uint8_t> ramfc(0x800, 0xee);
    CHECK(nvmf_nv04_channel_stop(nvmftest::chip(0x04), bar0, view(ramfc), 4) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x002500, 0}, {0x002504, 0xef}, {0x002500, 1}}));
    CHECK(word(ramfc, 4 * 32) == 0xeeeeeeee);
  }
  RegisterModel bar0("bar0", kBar0);
  std::vector<uint8_t> ramfc(0x40);
  CHECK(nvmf_nv04_channel_stop(nvmftest::chip(0x04), bar0, view(ramfc), 2) == W::BadArgument);   // the entry lies past the view
  CHECK(nvmf_nv04_channel_stop(nvmftest::chip(0x04), bar0, view(ramfc), 16) == W::BadArgument);
  CHECK(nvmf_nv04_channel_stop(nvmftest::chip(0x50), bar0, view(ramfc), 1) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void userd() {
  struct Case {
    uint16_t chipset;
    uint32_t channel;
    NvMemFifoUserdKind kind;
    uint64_t offset;
    uint32_t bytes;
  };
  const Case cases[] = {
      {0x04, 3, NvMemFifoUserdKind::Bar0, 0x830000, 0x10000},   {0x20, 31, NvMemFifoUserdKind::Bar0, 0x9f0000, 0x10000},
      {0x40, 5, NvMemFifoUserdKind::Bar0, 0xc05000, 0x1000},    {0x50, 2, NvMemFifoUserdKind::Bar0, 0xc04000, 0x2000},
      {0x84, 126, NvMemFifoUserdKind::Bar0, 0xcfc000, 0x2000},  {0xc0, 4, NvMemFifoUserdKind::Bar1Array, 0x104000, 0x1000},
      {0xe4, 4, NvMemFifoUserdKind::Bar1Array, 0x100800, 0x200}, {0x134, 1, NvMemFifoUserdKind::Bar1Array, 0x100200, 0x200},
      {0x140, 9, NvMemFifoUserdKind::Anywhere, 0, 0x200},       {0x172, 9, NvMemFifoUserdKind::Anywhere, 0, 0x200},
  };
  for (const Case& c : cases) {
    const Optional<NvMemFifoUserdLocation> l = nvmf_userd_location(nvmftest::chip(c.chipset), c.channel, 0x100000);
    CHECK(l.has_value() && l.value().kind == c.kind && l.value().offset == c.offset && l.value().bytes == c.bytes);
  }
  CHECK(!nvmf_userd_location(nvmftest::chip(0x04), 16, 0).has_value());
  CHECK(!nvmf_userd_location(nvmftest::chip(0xc0), 128, 0).has_value());
  CHECK(!nvmf_userd_location(NvMemFifoChip{}, 0, 0).has_value());

  std::vector<uint8_t> u(0x200, 0xee);
  CHECK(nvmf_userd_clear(view(u)));
  for (uint32_t at = 0; at < 0x200; at += 4) {
    const bool cleared = (at >= 0x40 && at <= 0x60) || at == 0x88 || at == 0x8c;
    CHECK(word(u, at) == (cleared ? 0u : 0xeeeeeeeeu));
  }
  std::vector<uint8_t> small(0x80);
  CHECK(!nvmf_userd_clear(view(small)));
}

void contexts() {
  {
    std::vector<uint8_t> block(0x1000);
    const NvMemFifoChip c = nvmftest::chip(0xc0);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Gr, 0, 0x12'3456'7000ull) == W::Ok);
    CHECK(word(block, 0x210) == 0x34567004 && word(block, 0x214) == 0x12);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Ce, 1, 0x2000) == W::Ok && word(block, 0x240) == 0x2004);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Msvld, 0, 0x3000) == W::Ok && word(block, 0x270) == 0x3004);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Ce, 2, 0x2000) == W::Unsupported);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Vic, 0, 0x2000) == W::Unsupported);
    CHECK(nvmf_engine_context_unbind(c, view(block), E::Gr, 0) == W::Ok && word(block, 0x210) == 0 && word(block, 0x214) == 0);
    CHECK(word(block, 0xac) == 0);
  }
  {
    std::vector<uint8_t> block(0x1000);
    CHECK(nvmf_engine_context_bind(nvmftest::chip(0xe4), view(block), E::Sec, 0, 0x5000) == W::Ok && word(block, 0x220) == 0x5004);
    CHECK(nvmf_engine_context_bind(nvmftest::chip(0x117), view(block), E::Sec, 0, 0x5000) == W::Unsupported);
    CHECK(nvmf_engine_context_bind(nvmftest::chip(0x117), view(block), E::Ce, 0, 0x5000) == W::Unsupported);   // no CE context
  }
  {
    std::vector<uint8_t> block(0x1000);
    const NvMemFifoChip c = nvmftest::chip(0x134);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Nvdec, 0, 0x6000) == W::Ok && word(block, 0x210) == 0x6004 && word(block, 0x270) == 0x6004);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Nvenc, 0, 0x7000) == W::Ok && word(block, 0x210) == 0x7004 && word(block, 0x290) == 0x7004);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Nvenc, 1, 0x8000) == W::Ok && word(block, 0x210) == 0x8004 && word(block, 0x290) == 0x7004);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Vic, 0, 0x9000) == W::Ok && word(block, 0x280) == 0x9004);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Msenc, 0, 0xa000) == W::Ok && word(block, 0x290) == 0xa004);
    CHECK(nvmf_engine_context_unbind(c, view(block), E::Nvdec, 0) == W::Ok && word(block, 0x210) == 0 && word(block, 0x270) == 0);
  }
  {
    std::vector<uint8_t> block(0x1000);
    const NvMemFifoChip c = nvmftest::chip(0x164);
    put(block, 0xac, 0x1f);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Gr, 0, 0x1'0000'0000ull) == W::Ok);
    CHECK(word(block, 0x210) == 4 && word(block, 0x214) == 1 && word(block, 0xac) == 0x1001f);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Ce, 0, 0x2'0000'3000ull) == W::Ok);
    CHECK(word(block, 0x220) == 0x3000 && word(block, 0x224) == 2 && word(block, 0xac) == 0x3001f);
    CHECK(nvmf_engine_context_unbind(c, view(block), E::Ce, 0) == W::Ok && word(block, 0x220) == 0 && word(block, 0xac) == 0x1001f);
    CHECK(nvmf_engine_context_unbind(c, view(block), E::Gr, 0) == W::Ok && word(block, 0x210) == 0 && word(block, 0xac) == 0x1f);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Gr, 0, 0x1800) == W::BadArgument);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Gr, 0, uint64_t{1} << 49) == W::BadArgument);
    CHECK(nvmf_engine_context_bind(c, view(block), E::Gr, 1, 0x1000) == W::Unsupported);
  }
  std::vector<uint8_t> block(0x1000);
  CHECK(nvmf_engine_context_bind(nvmftest::chip(0x84), view(block), E::Gr, 0, 0x1000) == W::Unsupported);
  CHECK(nvmf_engine_context_bind(nvmftest::chip(0x180), view(block), E::Gr, 0, 0x1000) == W::Unsupported);
  std::vector<uint8_t> small(0x200);
  CHECK(nvmf_engine_context_bind(nvmftest::chip(0xc0), view(small), E::Gr, 0, 0x1000) == W::BadArgument);
}

}  // namespace

int main() {
  nv04_ramfc();
  nv50_ramfc();
  gf100_ramfc();
  control();
  nv04_stop();
  userd();
  contexts();
  return nvmftest::report("NvMemFifoChannelTest");
}
