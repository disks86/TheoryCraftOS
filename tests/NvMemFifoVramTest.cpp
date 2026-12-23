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

// VRAM detection, the NISO pollers, the VRAM allocator and the compression-tag allocator of the NvMemFifo unit, against register models set
// up as docs/Hardware/Nvidia/MemoryAndFifo.md 5.1, 5.2, 9.1 and 9.2 describe the registers. Expected values are worked out from the
// document's formulas in the comments beside them.
#include <random>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"

using namespace hardware::nv_memfifo;
using drivertest::RegisterModel;
using S = NvMemFifoVramStatus;
using T = NvMemFifoRamType;

namespace {

constexpr uint64_t MiB = 1024 * 1024;
constexpr uint64_t KiB = 1024;
constexpr uint64_t kBar0 = 0x1000000;

S detect(uint16_t chipset, RegisterModel& bar0, NvMemFifoVram* v, NvMemFifoVramInputs inputs = {}) {
  return nvmf_detect_vram(nvmftest::chip(chipset), bar0, inputs, v);
}

void nv04() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  bar0.poke(0x100000, 0x100 | (5u << 12));   // UMA, [15:12] = 5: (5 x 2 + 2) MiB; type bits 0 -> SGRAM
  CHECK(detect(0x04, bar0, &v) == S::Ok);
  CHECK(v.size == 12 * MiB);
  CHECK(v.type == T::Sgram);
  CHECK(!v.width_128);
  CHECK(v.heap_count == 1 && v.heaps[0].start == 0 && v.heaps[0].bytes == 12 * MiB);
  const uint64_t sizes[4] = {32 * MiB, 4 * MiB, 8 * MiB, 16 * MiB};
  for (uint32_t i = 0; i < 4; ++i) {
    bar0.poke(0x100000, i | 0x18 | 4);        // 0x18: SDRAM 16 Mbit; bit 2: 128-bit
    CHECK(detect(0x05, bar0, &v) == S::Ok);
    CHECK(v.size == sizes[i]);
    CHECK(v.type == T::Sdram);
    CHECK(v.width_128);
  }
  bar0.poke(0x100000, 0x10);                 // 16 Mbit 4-bank SGRAM (still <= 0x10)
  CHECK(detect(0x04, bar0, &v) == S::Ok && v.type == T::Sgram);
  CHECK(bar0.write_count() == 0);            // detection only reads
}

void nv10_to_nv4x() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  bar0.poke(0x10020c, 0x040000ff);           // 64 MiB; bits below 24 ignored
  bar0.poke(0x100200, 0x1);                  // DDR, 2 partitions
  CHECK(detect(0x10, bar0, &v) == S::Ok);
  CHECK(v.size == 64 * MiB && v.type == T::Ddr1 && v.partitions == 2);
  bar0.poke(0x100200, 0x2);
  CHECK(detect(0x17, bar0, &v) == S::Ok && v.type == T::Sdram && v.partitions == 3);

  bar0.poke(0x001218, 0x300);
  CHECK(detect(0x25, bar0, &v) == S::Ok && v.type == T::Gddr2);   // NV20 class: 3 = GDDR2
  CHECK(detect(0x40, bar0, &v) == S::Ok && v.type == T::Ddr2);    // NV40 class: 3 = DDR2
  CHECK(detect(0x47, bar0, &v) == S::Ok && v.type == T::Ddr2);
  bar0.poke(0x001218, 0x200);
  CHECK(detect(0x30, bar0, &v) == S::Ok && v.type == T::Gddr3);
  bar0.poke(0x001218, 0x000);
  CHECK(detect(0x45, bar0, &v) == S::Ok && v.type == T::Sdram);

  for (uint16_t c : {0x41, 0x43, 0x44, 0x46, 0x4a, 0x4c, 0x63, 0x67, 0x68}) {
    bar0.poke(0x100474, 0x4);
    CHECK(detect(c, bar0, &v) == S::Ok && v.type == T::Gddr3);
    bar0.poke(0x100474, 0x2);
    CHECK(detect(c, bar0, &v) == S::Ok && v.type == T::Ddr2);
    bar0.poke(0x100474, 0x1);
    CHECK(detect(c, bar0, &v) == S::Ok && v.type == T::Ddr1);
    bar0.poke(0x100474, 0x0);
    CHECK(detect(c, bar0, &v) == S::Ok && v.type == T::Unknown);
  }
  bar0.poke(0x100914, 0x1);
  CHECK(detect(0x49, bar0, &v) == S::Ok && v.type == T::Ddr2);
  bar0.poke(0x100914, 0x2);
  CHECK(detect(0x4b, bar0, &v) == S::Ok && v.type == T::Gddr3);
  bar0.poke(0x100914, 0x3);
  CHECK(detect(0x49, bar0, &v) == S::Ok && v.type == T::Unknown);
  CHECK(detect(0x4e, bar0, &v) == S::Ok && v.type == T::Unknown && v.size == 64 * MiB);   // C51

  bar0.poke(0x10020c, 0x00ffffff);           // nothing in bits 31:24
  CHECK(detect(0x10, bar0, &v) == S::BadValue);
  CHECK(v.size == 0 && v.heap_count == 0);   // nothing reported on failure
}

void host_bridge() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  CHECK(detect(0x1a, bar0, &v) == S::NeedHostBridge);
  NvMemFifoVramInputs in;
  in.host_bridge_config = 31u << 6;          // NV1A 0x7c: ((v >> 6) & 31) + 1 MiB
  CHECK(detect(0x1a, bar0, &v, in) == S::Ok && v.size == 32 * MiB && v.type == T::Stolen);
  in.host_bridge_config = (7u << 4) | 0xf;   // NV1F 0x84: ((v >> 4) & 127) + 1 MiB
  CHECK(detect(0x1f, bar0, &v, in) == S::Ok && v.size == 8 * MiB);
  CHECK(nvmf_host_bridge_stolen_bytes(0x1a, 0) == 1 * MiB);
  CHECK(nvmf_host_bridge_stolen_bytes(0x1f, 0xffffffff) == 128 * MiB);
  CHECK(nvmf_host_bridge_stolen_bytes(0x10, 0xffffffff) == 0);
  CHECK(bar0.write_count() == 0 && bar0.accesses().empty());   // nothing read from BAR0 either
}

void nv50() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  bar0.poke(0x10020c, 0x40000000);           // 1 GiB
  bar0.poke(0x100714, 1);                    // DDR2 (or DDR3)
  bar0.poke(0x001540, 0x000f0000);           // partitions 0-3
  bar0.poke(0x100200, 0x4);                  // two ranks
  // [15:12] 10 column bits, [19:16] row bits A - 8 = 5, [23:20] row bits B - 8 = 5, [25:24] log2(banks) - 2 = 1 (8 banks)
  bar0.poke(0x100204, (1u << 24) | (5u << 20) | (5u << 16) | (10u << 12));
  bar0.poke(0x100250, 1);                    // rblock = 3 rows
  bar0.poke(0x101000, 0x14);                 // strap [5:2] = 5
  CHECK(detect(0x50, bar0, &v) == S::Ok);
  CHECK(v.size == 1024 * MiB);
  CHECK(v.type == T::Ddr2 && v.ddr3_possible);
  CHECK(v.partition_mask == 0xf && v.partitions == 4 && v.ranks == 2);
  const uint64_t rowsize = 4 * 8 * 1024 * 8;   // partitions x banks x 2^colbits x 8 = 256 KiB
  CHECK(v.predicted_size == (rowsize << 13) + (rowsize << 13));
  CHECK(v.rblock == rowsize * 3);
  CHECK(v.has_ram_strap && v.ram_strap == 5);
  CHECK(v.heap_count == 1 && v.heaps[0].start == 256 * KiB && v.heaps[0].end() == 1024 * MiB - 1 * MiB);

  bar0.poke(0x100250, 0);
  bar0.poke(0x100200, 0);
  bar0.poke(0x10020c, 0x80000002);           // bits 7:0 are address bits 39:32: 0x2_8000_0000
  bar0.poke(0x100714, 4);
  CHECK(detect(0xa3, bar0, &v) == S::Ok);
  CHECK(v.size == 0x280000000ull && v.type == T::Gddr5 && !v.ddr3_possible && v.ranks == 1 && v.rblock == rowsize);
  CHECK(v.predicted_size == rowsize << 13);
  for (uint32_t t = 5; t < 8; ++t) {
    bar0.poke(0x100714, t);
    CHECK(detect(0x84, bar0, &v) == S::Ok && v.type == T::Unknown);
  }
  bar0.poke(0x100714, 0x8 | 2);              // only [2:0] count
  CHECK(detect(0x84, bar0, &v) == S::Ok && v.type == T::Gddr3);

  bar0.poke(0x001540, 0);                    // no partition
  CHECK(detect(0x50, bar0, &v) == S::BadValue);
  bar0.poke(0x001540, 0x00010000);
  bar0.poke(0x10020c, 0x00100000);           // 1 MiB: smaller than the two reservations
  CHECK(detect(0x50, bar0, &v) == S::BadValue);
  CHECK(bar0.write_count() == 0);
}

void mcp77_and_pollers() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  bar0.poke(0x100e10, 0x80000);              // base 0x8000_0000
  bar0.poke(0x100e14, 0x10000);              // 256 MiB
  CHECK(detect(0xaa, bar0, &v) == S::Ok);
  CHECK(v.stolen_base == 0x80000000ull && v.size == 256 * MiB && v.type == T::Stolen);
  CHECK(v.poller_base == 256 * MiB - 1 * MiB - 4 * KiB);
  CHECK(v.heap_count == 1 && v.heaps[0].start == 256 * KiB && v.heaps[0].end() == v.poller_base);
  CHECK(bar0.write_count() == 0);

  bar0.poke(0x100c14, 0x80000000);           // an unrelated bit is kept
  CHECK(nvmf_program_niso_pollers(nvmftest::chip(0xaa), bar0, v));
  // ((size - (poller base + 0x00 / 0x20 / 0x40)) >> 5) - 1 with size - poller base = 1 MiB + 4 KiB
  const uint32_t dniso = ((1 * MiB + 4 * KiB) >> 5) - 1;
  CHECK(dniso == 0x807f);
  CHECK(bar0.wrote_exactly({{0x100c18, 0x807f},
                            {0x100c14, 0x80000001},
                            {0x100c1c, 0x807e},
                            {0x100c14, 0x80000003},
                            {0x100c24, 0x807d},
                            {0x100c14, 0x80010003}}));

  RegisterModel other("other", kBar0);
  CHECK(!nvmf_program_niso_pollers(nvmftest::chip(0x50), other, v));   // not an MCP
  NvMemFifoVram wrong = v;
  wrong.poller_base += 0x1000;
  CHECK(!nvmf_program_niso_pollers(nvmftest::chip(0xac), other, wrong));
  CHECK(other.write_count() == 0);

  bar0.poke(0x100e14, 0x100);                // 1 MiB: below the reservations
  CHECK(detect(0xaf, bar0, &v) == S::BadValue);
}

void fermi_to_gp100() {
  NvMemFifoVram v;
  {
    RegisterModel bar0("bar0", kBar0);       // GF100: one FBPA per FBP, FBP 2 disabled
    bar0.poke(0x022438, 4);
    bar0.poke(0x022554, 0x4);
    for (uint32_t i = 0; i < 4; ++i) bar0.poke(0x11020c + 0x1000 * i, 256);
    bar0.poke(0x101000, 0x3c);
    CHECK(detect(0xc0, bar0, &v) == S::Ok);
    CHECK(v.size == 768 * MiB && v.ltcs == 3 && v.fbps == 3 && v.lower == 768 * MiB && !v.mixed);
    CHECK(v.type == T::FromVbios && v.ram_strap == 0xf);
    CHECK(v.heap_count == 1 && v.heaps[0].start == 256 * KiB && v.heaps[0].end() == 767 * MiB);

    bar0.poke(0x11020c, 512);                // FBP 0 larger: mixed memory
    CHECK(detect(0xc8, bar0, &v) == S::Ok);
    // lcomm = min(512, 256, 256) = 256 MiB, lower = 3 x 256 MiB, total 1 GiB
    CHECK(v.size == 1024 * MiB && v.lower == 768 * MiB && v.mixed);
    CHECK(v.heap_count == 2);
    CHECK(v.heaps[0].start == 256 * KiB && v.heaps[0].end() == 768 * MiB && v.heaps[0].compressible && v.heaps[0].scanout);
    CHECK(v.heaps[1].start == 256 * MiB + 0x0200000000ull && v.heaps[1].bytes == 255 * MiB);
    CHECK(!v.heaps[1].compressible && !v.heaps[1].scanout);
    CHECK(bar0.write_count() == 0);
  }
  {
    RegisterModel bar0("bar0", kBar0);       // GF108 rule: two FBPAs per FBP, the disabled mask indexed per FBPA
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 4);
    bar0.poke(0x022554, 0x2);                // FBPA 1 (FBP 0's second) off
    for (uint32_t i = 0; i < 4; ++i) bar0.poke(0x11020c + 0x1000 * i, 512);
    CHECK(detect(0xc1, bar0, &v) == S::Ok);
    // FBP 0: 512 MiB (1 LTC), FBP 1: 1024 MiB (1 LTC): lcomm 512, lower 1 GiB, total 1.5 GiB
    CHECK(v.size == 1536 * MiB && v.ltcs == 2 && v.lower == 1024 * MiB && v.mixed);
    CHECK(v.heaps[1].start == 512 * MiB + 0x0200000000ull);
    bar0.poke(0x022554, 0);
    CHECK(detect(0xe4, bar0, &v) == S::Ok && v.size == 2048 * MiB && !v.mixed);   // Kepler, same rule
    // GM107: the FBPA mask moves to 0x021c14, the upper base to 64 GiB
    bar0.poke(0x022554, 0xf);
    bar0.poke(0x021c14, 0x8);
    CHECK(detect(0x117, bar0, &v) == S::Ok && v.size == 1536 * MiB && v.mixed);
    CHECK(v.heaps[1].start == 512 * MiB + 0x1000000000ull);
    bar0.poke(0x02243c, 3);                  // 3 / 2 = 1 FBPA per FBP
    bar0.poke(0x021c14, 0);
    CHECK(detect(0x117, bar0, &v) == S::Ok && v.size == 1024 * MiB);
    bar0.poke(0x02243c, 1);                  // 1 / 2 = 0 FBPAs per FBP
    CHECK(detect(0x117, bar0, &v) == S::BadValue);
  }
  {
    RegisterModel bar0("bar0", kBar0);       // GM200
    bar0.poke(0x022438, 2);
    bar0.poke(0x022458, 2);                  // FBPAs per FBP
    bar0.poke(0x022450, 2);                  // LTCs per FBP
    bar0.poke(0x021d70 + 4, 0x1);            // FBP 1: one LTC off
    for (uint32_t i = 0; i < 4; ++i) bar0.poke(0x11020c + 0x1000 * i, 1024);
    CHECK(detect(0x124, bar0, &v) == S::Ok);
    // FBP 0: 2 GiB / 2 LTCs, FBP 1: 2 GiB / 1 LTC: lcomm 1 GiB, 3 LTCs, lower 3 GiB of 4
    CHECK(v.size == 4096 * MiB && v.ltcs == 3 && v.lower == 3072 * MiB && v.mixed);
    CHECK(v.heaps[1].start == 1024 * MiB + 0x1000000000ull && v.heaps[1].bytes == 1023 * MiB);
    bar0.poke(0x021d38, 0x2);                // FBP 1 off entirely
    CHECK(detect(0x120, bar0, &v) == S::Ok && v.size == 2048 * MiB && v.ltcs == 2 && !v.mixed);
    bar0.poke(0x021d38, 0);
    bar0.poke(0x021d70 + 4, 0x3);            // memory behind an FBP with no LTC
    CHECK(detect(0x126, bar0, &v) == S::BadValue);
    bar0.poke(0x021d70 + 4, 0);
    bar0.poke(0x022450, 0);
    CHECK(detect(0x126, bar0, &v) == S::BadValue);
    bar0.poke(0x022450, 1);
    bar0.poke(0x022458, 17);                 // 2 x 17 FBPAs do not fit the 32-bit mask
    CHECK(detect(0x126, bar0, &v) == S::BadValue);
  }
  {
    RegisterModel bar0("bar0", kBar0);       // GP100: FBPA sizes at 0x90020c + 0x4000 x FBPA
    bar0.poke(0x022438, 1);
    bar0.poke(0x022458, 2);
    bar0.poke(0x022450, 1);
    bar0.poke(0x90020c, 4096);
    bar0.poke(0x90420c, 4096);
    bar0.poke(0x11020c, 1);                  // the GF100 registers are not read
    CHECK(detect(0x130, bar0, &v) == S::Ok && v.size == 8192 * MiB && !v.mixed);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 0);
    CHECK(detect(0xc0, bar0, &v) == S::BadValue);
    bar0.poke(0x022438, 33);
    CHECK(detect(0xc0, bar0, &v) == S::BadValue);
    bar0.poke(0x022438, 2);
    bar0.poke(0x022554, 0x3);                // everything disabled
    CHECK(detect(0xc0, bar0, &v) == S::BadValue);
  }
}

void gp102_and_later() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  bar0.poke(0x100ce0, (1u << 4) | 12);       // 1 << (12 + 20) = 4 GiB
  for (uint16_t c : {0x132, 0x138, 0x140, 0x162, 0x168, 0x170}) {
    CHECK(detect(c, bar0, &v) == S::Ok && v.size == 4096 * MiB);
    CHECK(v.heaps[0].start == 256 * KiB && v.heaps[0].end() == 4095 * MiB);
  }
  bar0.poke(0x100ce0, (1u << 30) | (3u << 4) | 10);   // 3 GiB, 15/16 usable
  CHECK(detect(0x164, bar0, &v) == S::Ok && v.size == 3072 * MiB / 16 * 15);
  bar0.poke(0x100ce0, 0);
  CHECK(detect(0x162, bar0, &v) == S::BadValue);
  bar0.poke(0x1183a4, 8192);
  for (uint16_t c : {0x172, 0x177, 0x192, 0x197, 0x180, 0x1a0, 0x1b2}) {
    CHECK(detect(c, bar0, &v) == S::Ok && v.size == 8192 * MiB && v.type == T::FromVbios);
  }
  bar0.poke(0x1183a4, 1);                    // 1 MiB: below the reservations
  CHECK(detect(0x172, bar0, &v) == S::BadValue);
}

void no_vram_unknown_dead() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoVram v;
  CHECK(detect(0xea, bar0, &v) == S::NoVram);
  CHECK(detect(0x12b, bar0, &v) == S::NoVram);
  CHECK(detect(0x13b, bar0, &v) == S::NoVram);
  NvMemFifoChip unknown;
  CHECK(nvmf_detect_vram(unknown, bar0, {}, &v) == S::UnknownChip);
  bar0.set_dead(true);
  for (uint16_t c : {0x04, 0x10, 0x20, 0x40, 0x4e, 0x50, 0x84, 0xaa, 0xc0, 0xc1, 0xe4, 0x117, 0x124, 0x130, 0x132, 0x140, 0x162, 0x170,
                     0x172, 0x180, 0x1b2}) {
    CHECK(detect(c, bar0, &v) == S::Dead);
    CHECK(v.size == 0);
  }
  CHECK(nvmf_vram_status_name(S::Dead) != nullptr);
  CHECK(nvmf_ram_type_name(T::Gddr5)[0] == 'G');
}

// ---- Allocator ----

NvMemFifoVram heap_of(uint64_t start, uint64_t end) {
  NvMemFifoVram v;
  v.size = end;
  v.heaps[0] = NvMemFifoHeap{start, end - start, true, true};
  v.heap_count = 1;
  return v;
}

void allocator_basic() {
  drivertest::DmaArena arena(1 << 20);
  NvMemFifoVramAllocator a(arena);
  NvMemFifoVramRequest r;
  CHECK(!a.allocate(r).has_value());                         // not initialized
  CHECK(a.initialize(nvmftest::chip(0xc0), heap_of(256 * KiB, 64 * MiB)));
  r.bytes = 100;
  Optional<NvMemFifoVramBlock> b = a.allocate(r);
  CHECK(b.has_value() && b->address == 256 * KiB && b->bytes == 4 * KiB);   // 4 KiB units
  r.page_bytes = 128 * KiB;
  r.bytes = 130 * KiB;
  Optional<NvMemFifoVramBlock> big = a.allocate(r);
  CHECK(big.has_value() && big->address % (128 * KiB) == 0 && big->bytes == 256 * KiB);
  CHECK(a.allocation_count() == 2);
  for (uint64_t page : {0ull, 2048ull, 3 * 4096ull}) {        // not a power of two of at least 4 KiB
    NvMemFifoVramRequest bad;
    bad.bytes = 4096;
    bad.page_bytes = page;
    CHECK(!a.allocate(bad).has_value());
  }
  NvMemFifoVramRequest zero;
  CHECK(!a.allocate(zero).has_value());
  NvMemFifoVramRequest huge;
  huge.bytes = ~uint64_t{0};
  CHECK(!a.allocate(huge).has_value());
  huge.bytes = 64 * MiB;                                      // larger than the heap: an ordinary "no room"
  CHECK(!a.allocate(huge).has_value());
  NvMemFifoVramRequest cls3;
  cls3.bytes = 4096;
  cls3.swizzle_class = 3;
  CHECK(!a.allocate(cls3).has_value());
  CHECK(a.release(b->address));
  CHECK(!a.release(b->address));                              // twice
  CHECK(!a.release(0));                                       // outside every heap
  CHECK(a.reserve(1 * MiB, 64 * KiB));
  CHECK(!a.reserve(1 * MiB, 4 * KiB));                        // already taken
  CHECK(!a.reserve(63 * MiB, 2 * MiB));                       // past the heap
  CHECK(a.rblock_owner(1 * MiB) == 0);                        // no rblocks outside NV50

  NvMemFifoVram bad = heap_of(256 * KiB + 1, 64 * MiB);
  CHECK(!a.initialize(nvmftest::chip(0xc0), bad));
  NvMemFifoVram none;
  CHECK(!a.initialize(nvmftest::chip(0xc0), none));
}

void allocator_mixed() {
  drivertest::DmaArena arena(1 << 20);
  NvMemFifoVramAllocator a(arena);
  NvMemFifoVram v = heap_of(256 * KiB, 1 * MiB);
  v.heaps[1] = NvMemFifoHeap{0x200000000ull, 1 * MiB, false, false};
  v.heap_count = 2;
  CHECK(a.initialize(nvmftest::chip(0xc0), v));
  NvMemFifoVramRequest plain;
  plain.bytes = 768 * KiB;
  CHECK(a.allocate(plain).has_value());                       // fills the lower heap
  NvMemFifoVramRequest comp;
  comp.bytes = 4096;
  comp.compressed = true;
  CHECK(!a.allocate(comp).has_value());                       // the mixed heap carries no compression
  NvMemFifoVramRequest scan;
  scan.bytes = 4096;
  scan.scanout = true;
  CHECK(!a.allocate(scan).has_value());                       // nor scanout
  plain.bytes = 4096;
  Optional<NvMemFifoVramBlock> up = a.allocate(plain);
  CHECK(up.has_value() && up->address == 0x200000000ull && up->heap == 1);
  CHECK(a.release(up->address));
}

void allocator_nv50_rblocks() {
  drivertest::DmaArena arena(16 << 20);
  NvMemFifoVramAllocator a(arena);
  NvMemFifoVram v = heap_of(256 * KiB, 64 * MiB);
  const uint64_t rb = 768 * KiB;                              // three 256 KiB rows: not a power of two
  v.rblock = rb;
  CHECK(a.initialize(nvmftest::chip(0x50), v));
  NvMemFifoVramRequest one;
  one.bytes = 4096;
  one.swizzle_class = 1;
  NvMemFifoVramRequest two = one;
  two.swizzle_class = 2;
  Optional<NvMemFifoVramBlock> a1 = a.allocate(one);
  CHECK(a1.has_value() && a1->address == 256 * KiB && a.rblock_owner(a1->address) == 1);
  Optional<NvMemFifoVramBlock> a2 = a.allocate(two);
  CHECK(a2.has_value() && a2->address == rb && a.rblock_owner(rb) == 2);   // not in rblock 0, which class 1 holds
  one.bytes = 1 * MiB;
  Optional<NvMemFifoVramBlock> a3 = a.allocate(one);
  CHECK(a3.has_value() && a3->address >= 2 * rb);             // rblock 0 has only 508 KiB left; rblock 1 is class 2's
  one.swizzle_class = 0;                                      // 0 counts as class 1
  one.bytes = 4096;
  Optional<NvMemFifoVramBlock> a4 = a.allocate(one);
  CHECK(a4.has_value() && a4->address == 256 * KiB + 4 * KiB);
  CHECK(a.reserve(10 * rb + 5, 10));                          // widened to the whole rblock 10
  CHECK(a.rblock_owner(10 * rb) == 3 && a.rblock_owner(11 * rb - 1) == 3);
  CHECK(!a.reserve(10 * rb, 4096));

  // Random traffic: no rblock ever holds allocations of both classes, and none lands in the reserved rblock.
  std::mt19937 rng(7);
  struct Live { uint64_t address, bytes; uint8_t cls; };
  std::vector<Live> live = {{a1->address, a1->bytes, 1}, {a2->address, a2->bytes, 2}, {a3->address, a3->bytes, 1}, {a4->address, a4->bytes, 1}};
  for (int step = 0; step < 3000; ++step) {
    if (live.empty() || rng() % 3 != 0) {
      NvMemFifoVramRequest r;
      r.bytes = 4096 * (1 + rng() % 300);
      r.page_bytes = (rng() & 1) ? 4096 : 64 * KiB;
      r.swizzle_class = static_cast<uint8_t>(1 + rng() % 2);
      Optional<NvMemFifoVramBlock> b = a.allocate(r);
      if (b.has_value()) live.push_back({b->address, b->bytes, r.swizzle_class});
    } else {
      const size_t i = rng() % live.size();
      CHECK(a.release(live[i].address));
      live.erase(live.begin() + static_cast<long>(i));
    }
    if (step % 100 == 0) {
      for (const Live& l : live) {
        for (uint64_t r = l.address / rb; r <= (l.address + l.bytes - 1) / rb; ++r) {
          CHECK(a.rblock_owner(r * rb) == l.cls);
          CHECK(r != 10);
        }
      }
    }
  }
  CHECK(a.allocation_count() == live.size());
  for (const Live& l : live) CHECK(a.release(l.address));
  CHECK(a.allocation_count() == 0);
  CHECK(a.rblock_owner(256 * KiB) == 0 && a.rblock_owner(rb) == 0);   // ownership returns once the heap is empty
  CHECK(a.rblock_owner(10 * rb) == 3);                                // the reservation stays
  two.bytes = 4096;
  Optional<NvMemFifoVramBlock> again = a.allocate(two);
  CHECK(again.has_value() && again->address == 256 * KiB);            // class 2 may now take rblock 0
}

void allocator_out_of_memory() {
  NvMemFifoVram v = heap_of(256 * KiB, 64 * MiB);
  v.rblock = 64 * KiB;
  drivertest::DmaArena arena(1 << 20);
  const uint64_t heap_before = arena.live_heap_allocations();
  {
    NvMemFifoVramAllocator a(arena);
    arena.fail_after(0);
    CHECK(!a.initialize(nvmftest::chip(0x84), v));            // the rblock map cannot be allocated
    arena.clear_failures();
    CHECK(a.initialize(nvmftest::chip(0x84), v));
    NvMemFifoVramRequest r;
    r.bytes = 4096;
    CHECK(a.allocate(r).has_value());
  }
  CHECK(arena.live_heap_allocations() == heap_before);
}

// ---- Compression tags ----

void tags() {
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoTagAllocator t;
  bar0.poke(0x100320, 0x3ff);                                 // 1024 tags
  CHECK(t.initialize(nvmftest::chip(0x50), bar0, 0, 0));
  CHECK(t.scheme() == NvMemFifoTagScheme::Nv50 && t.tags() == 1024 && t.bytes_per_tag() == 64 * KiB);
  CHECK(t.tags_for(200 * KiB, 2).value() == 8);               // 4 x 64 KiB x mode 2
  CHECK(t.tags_for(64 * KiB, 1).value() == 1);
  CHECK(!t.tags_for(64 * KiB, 3).has_value());
  CHECK(!t.tags_for(0, 1).has_value());
  Optional<uint32_t> first = t.allocate(8);
  CHECK(first.has_value() && first.value() == 0);
  CHECK(!t.allocate(1017).has_value());
  CHECK(t.allocate(1016).has_value());
  CHECK(t.release(first.value()));
  CHECK(!t.release(first.value()));
  CHECK(!t.allocate(0).has_value());

  bar0.poke(0x100320, 0);                                     // 0: none
  CHECK(t.initialize(nvmftest::chip(0x84), bar0, 0, 0) && t.tags() == 0 && !t.allocate(1).has_value());
  bar0.poke(0x100320, 63);
  CHECK(t.initialize(nvmftest::chip(0x40), bar0, 0, 0) && t.scheme() == NvMemFifoTagScheme::Zcomp && t.tags() == 64);
  CHECK(!t.tags_for(4096, 0).has_value());                    // Zcomp arithmetic is NV30NV40.md's
  CHECK(t.initialize(nvmftest::chip(0x25), bar0, 0, 0) && t.scheme() == NvMemFifoTagScheme::Zcomp);
  CHECK(t.initialize(nvmftest::chip(0x17), bar0, 0, 0) && t.scheme() == NvMemFifoTagScheme::None);
  CHECK(t.initialize(nvmftest::chip(0xaa), bar0, 0, 0) && t.scheme() == NvMemFifoTagScheme::None);

  CHECK(t.initialize(nvmftest::chip(0xc0), bar0, 4096, 128 * KiB) && t.scheme() == NvMemFifoTagScheme::TagLine);
  CHECK(t.bytes_per_tag() == 128 * KiB && t.tags_for(129 * KiB, 0).value() == 2);
  CHECK(t.initialize(nvmftest::chip(0xe4), bar0, 4096, 64 * KiB) && t.bytes_per_tag() == 64 * KiB);
  CHECK(t.initialize(nvmftest::chip(0x124), bar0, 4096, 64 * KiB) && t.bytes_per_tag() == 128 * KiB);   // GM20x: per 128 KiB
  CHECK(t.initialize(nvmftest::chip(0x12b), bar0, 64, 0) && t.scheme() == NvMemFifoTagScheme::TagLine);  // GM20B compresses
  CHECK(!t.initialize(nvmftest::chip(0xc0), bar0, 4096, 32 * KiB));
  CHECK(t.initialize(nvmftest::chip(0x132), bar0, 4096, 0) && t.scheme() == NvMemFifoTagScheme::None);
  NvMemFifoChip unknown;
  CHECK(!t.initialize(unknown, bar0, 0, 0));
  bar0.set_dead(true);
  CHECK(!t.initialize(nvmftest::chip(0x50), bar0, 0, 0));
  CHECK(bar0.write_count() == 0);
}

}  // namespace

int main() {
  nv04();
  nv10_to_nv4x();
  host_bridge();
  nv50();
  mcp77_and_pollers();
  fermi_to_gp100();
  gp102_and_later();
  no_vram_unknown_dead();
  allocator_basic();
  allocator_mixed();
  allocator_nv50_rblocks();
  allocator_out_of_memory();
  tags();
  return nvmftest::report("NvMemFifoVramTest");
}
