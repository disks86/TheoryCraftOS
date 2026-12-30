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

// The 3D channel state of docs/Hardware/Nvidia/TuringAndLater.md 11.2, run through the engine model (FakeNvTuringEngine.hpp) for every 3D
// class: the final value of each method of steps 1 to 12 checked against literal offsets and values from the Commands companion, the
// SET_PRIV_REG bits cleared through the FECS model at the Volta-to-Ada or Hopper addresses, the class-specific methods present exactly
// where 11.2 puts them, constant buffer 0 zero filled word by word, and every refusal leaving the push buffer untouched.
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuring3dInit.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushWriter;
using nvturingtest::FakeNvTuringEngine;
using nvturingtest::MethodWrite;

namespace {

NvMemFifoChip chip_of(uint16_t chipset) {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
  return chip;
}

struct ClassCase {
  uint16_t chipset, threed;
  uint8_t sm, max_warps;
};
constexpr ClassCase kCases[] = {
    {0x164, 0xc597, 75, 32}, {0x170, 0xc697, 80, 64}, {0x172, 0xc797, 86, 48}, {0x192, 0xc997, 89, 48},
    {0x180, 0xcb97, 90, 64}, {0x1a0, 0xcd97, 100, 64}, {0x1b2, 0xce97, 120, 48},
};

NvTuring3dSetup make_setup(uint8_t sm) {
  NvTuring3dSetup s;
  s.sm = sm;
  s.constant_buffer0 = 0x12'3456'0000ull;
  s.constant_buffer0_bytes = 0x10000;
  s.zero_page = 0xab'cdef'1000ull;
  s.texture_header_pool = 0x22'0000'0000ull;
  s.texture_header_count = 1 << 20;
  s.sampler_pool = 0x33'0000'0100ull;
  s.sampler_count = 4096;
  return s;
}

uint32_t count(const std::vector<MethodWrite>& m, uint32_t method) {
  uint32_t n = 0;
  for (const MethodWrite& w : m) n += w.method == method;
  return n;
}

void every_class() {
  for (const ClassCase& k : kCases) {
    const bool blackwell = k.threed >= 0xcd97, hopper = k.threed >= 0xcb97;
    const NvMemFifoChip chip = chip_of(k.chipset);
    NvTuringMacroLibrary lib;
    CHECK(lib.build(k.threed));
    std::vector<uint32_t> buffer(1 << 16);
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    const NvTuring3dSetup setup = make_setup(k.sm);
    CHECK(nv_turing_3d_init(push, k.threed, lib, setup));
    FakeNvTuringEngine engine(blackwell);
    engine.priv[0x419ba4] = engine.priv[0x4243a4] = 0xffffffffu;
    engine.priv[0x419ea8] = engine.priv[0x4246a8] = 0xffffffffu;
    CHECK(engine.execute(chip, push.words()));
    CHECK(engine.bad_reads.empty());
    for (const auto r : engine.macro_results) CHECK(r == NvTuringMmeError::None);
    const auto sh = [&](uint32_t method) { return engine.shadow(0, method); };

    // Step 1 and 2.
    CHECK(sh(0x0000) == k.threed);
    for (uint32_t i = 0; i < kNvTuringMacroCount; ++i) CHECK(engine.start(i) == lib.start_word(static_cast<NvTuringMacro>(i)));
    for (uint64_t i = 0; i < lib.words().size(); ++i) CHECK(engine.ram()[i] == lib.words()[i]);
    const std::vector<MethodWrite> all = engine.methods(0);
    CHECK(count(all, 0x0574) == (blackwell ? 0u : 1u));   // SET_MME_DATA_FIFO_CONFIG SIZE_4KB before Blackwell
    if (!blackwell) CHECK(sh(0x0574) == 1);
    // Step 3: bit 3 of the SM dispatch control and bit 14 of the warp error report mask cleared, at the class's addresses.
    CHECK(engine.priv[hopper ? 0x4243a4 : 0x419ba4] == 0xfffffff7u);
    CHECK(engine.priv[hopper ? 0x4246a8 : 0x419ea8] == 0xffffbfffu);
    CHECK(engine.priv[hopper ? 0x419ba4 : 0x4243a4] == 0xffffffffu);
    CHECK(engine.priv[hopper ? 0x419ea8 : 0x4246a8] == 0xffffffffu);
    // Step 4.
    CHECK(sh(0x3400 + 4 * 3) == 0xffffffffu && sh(0x3400 + 4 * 4) == 0);
    CHECK(sh(0x0320) == 0x100);   // ISOLINE, INTEGER, LINES
    CHECK(sh(0x1558) == 1);
    CHECK(sh(0x19cc) == 1 && sh(0x111c) == 1);
    for (uint32_t i = 0; i < 8; ++i) CHECK(sh(0x19e0 + 4 * i) == 1);
    CHECK(sh(0x121c) == 1 && sh(0x020c) == 1 && sh(0x1644) == 0 && sh(0x0de8) == 0);
    CHECK(sh(0x133c) == 1 && sh(0x0f90) == 1 && sh(0x135c) == 0 && sh(0x1594) == 1);
    CHECK(count(all, 0x1644) == 1 && count(all, 0x135c) == 1);   // written, not only reset
    CHECK(sh(0x16b4) == 1 && sh(0x12d4) == 0x1d01 && sh(0x0d64) == 8 && sh(0x151c) == 1);
    CHECK(sh(0x0d9c) == 0 && count(all, 0x0d9c) == 1);
    CHECK(sh(0x10cc) == 4 && sh(0x10e0) == 0xff && sh(0x10e4) == 0xff && sh(0x10e8) == 0x3f && sh(0x10ec) == 0xff && sh(0x10f0) == 4);
    CHECK(sh(0x0d94) == (k.threed >= 0xc997 ? 1u : 0u));
    CHECK(count(all, 0x0d94) == 1);
    // Step 5.
    CHECK(sh(0x16a8) == 0x00030003u && sh(0x1794) == 0x00020002u);
    // Step 6.
    for (const uint32_t m : {0x1000u, 0x0218u, 0x10fcu, 0x1290u, 0x12d8u, 0x12dcu}) CHECK(sh(m) == 0x10 && count(all, m) == 1);
    CHECK(sh(0x1140) == 0x10 && sh(0x1610) == 0x0e && sh(0x164c) == 0x1000 && sh(0x030c) == 0 && sh(0x0300) == 3);
    CHECK(sh(0x0fdc) == 1 && sh(0x19c0) == 1 && sh(0x12e4) == 1 && sh(0x12ec) == 0 && sh(0x1688) == 0 && sh(0x2600) == 1);
    CHECK(sh(0x13a8) == 0 && count(all, 0x13a8) == 1);
    // Step 7.
    CHECK(sh(0x1514) == 0 && sh(0x0d68) == 0 && count(all, 0x0d68) == 1);
    CHECK(sh(0x1518) == 0x3f800000u && sh(0x1910) == 1 && sh(0x1520) == 1 && sh(0x1604) == 4);   // RMODE ZERO, ORIGIN TOP
    CHECK(sh(0x1658) == 0 && sh(0x113c) == 0 && sh(0x0db4) == 0 && sh(0x1924) == 0 && sh(0x1534) == 1 && sh(0x1138) == 1);
    CHECK(sh(0x11f0) == 0 && sh(0x13ac) == 0 && sh(0x0df8) == 0 && sh(0x0dfc) == 0 && count(all, 0x0dfc) == 1);
    CHECK(sh(0x196c) == 0 && count(all, 0x196c) == 1);   // SET_ZCULL_BOUNDS
    CHECK(sh(0x1968) == 1 && sh(0x197c) == 0 && sh(0x192c) == 1);
    CHECK(sh(0x193c) == 0x18);   // pixel min and max Z CLAMP, the rest 0
    for (uint32_t j = 0; j < 16; ++j) CHECK(count(all, 0x0e00 + 16 * j) == 1 && sh(0x0e00 + 16 * j) == 0);
    CHECK(sh(0x0fac) == 1);
    // Step 8.
    for (uint32_t i = 0; i < 8; ++i) CHECK(sh(0x0240 + 4 * i) == 0x33333);
    CHECK(count(all, 0x0504) == 8 && count(all, 0x0508) == 8 * 64);
    CHECK(sh(0x0504) == 7);
    uint32_t loads_after_selector = 0, expected_table = 0;
    for (uint64_t i = 0; i < all.size(); ++i) {
      if (all[i].method != 0x0504) continue;
      CHECK(all[i].value == expected_table++);   // tables 0 to 7, offset 0
      for (uint64_t j = i + 1; j < all.size() && all[j].method == 0x0508; ++j) {
        CHECK(all[j].value == 0);
        ++loads_after_selector;
      }
    }
    CHECK(loads_after_selector == 8 * 64);
    CHECK(count(all, 0x02d0) == (k.threed >= 0xc797 ? 1u : 0u));
    if (k.threed >= 0xc797) CHECK(sh(0x02d0) == 0x3f);
    const uint32_t order[13] = {0xa23eb139, 0xfb72ea61, 0xd950c843, 0x88fac4e5, 0x1ab3e1b6, 0xa98fedc2, 0x2107654b,
                                0xe0539773, 0x698badcf, 0x71032547, 0xdef05397, 0x56789abc, 0x1234};
    for (uint32_t i = 0; i < 13; ++i) CHECK(sh(0x0280 + 4 * i) == order[i]);
    // Step 9: every slot unbound, then (step 11) slot 0 bound in every group.
    CHECK(sh(0x077c) == 0xff000000u);
    for (uint32_t g = 0; g < 5; ++g) {
      uint32_t unbinds = 0;
      bool slot_seen[16] = {};
      for (const MethodWrite& w : all) {
        if (w.method != 0x2410 + 32 * g || (w.value & 1) != 0) continue;
        ++unbinds;
        slot_seen[(w.value >> 4) & 31] = true;
      }
      CHECK(unbinds == 16);
      for (const bool seen : slot_seen) CHECK(seen);
      CHECK(sh(0x2410 + 32 * g) == 1);   // VALID, SHADER_SLOT 0
    }
    CHECK(count(all, 0x15cc) == 1 && sh(0x15cc) == 0);
    // Step 10.
    CHECK(sh(0x165c) == 0 && count(all, 0x165c) == 1 && sh(0x15e4) == 1 && sh(0x1234) == 0 && count(all, 0x1234) == 1 && sh(0x1948) == 1);
    CHECK(sh(0x0f84) == 0xab && sh(0x0f88) == 0xcdef1000u);
    // Step 11.
    CHECK(sh(0x1450) == (8u | (uint32_t{k.max_warps} * 2u) << 16));
    CHECK(sh(0x1454) == (0x80u | (0x1000u << 16)));
    for (uint32_t b = 0; b < 32; ++b) CHECK(count(all, 0x1c00 + 16 * b) == 1 && sh(0x1c00 + 16 * b) == 0);
    CHECK(count(all, 0x07ac) == (hopper ? 1u : 0u));
    if (hopper) CHECK(sh(0x07ac) == 1);
    CHECK(sh(0x3400 + 4 * 5) == 0x12 && sh(0x3400 + 4 * 6) == 0x34560000u);
    CHECK(sh(0x2380) == 0x10000 && sh(0x2384) == 0x12 && sh(0x2388) == 0x34560000u);
    // Zero fill: 16384 words on LOAD_CONSTANT_BUFFER(0), the offsets covering the buffer in 1 KiB steps.
    CHECK(count(all, 0x2390) == 0x10000 / 4);
    uint32_t next_offset = 0;
    for (const MethodWrite& w : all) {
      if (w.method == 0x2390) CHECK(w.value == 0);
      if (w.method != 0x238c) continue;
      CHECK(w.value == next_offset);
      next_offset += 1024;
    }
    CHECK(next_offset == 0x10000);
    // Step 12.
    CHECK(sh(0x1574) == 0x22 && sh(0x1578) == 0 && sh(0x157c) == (1u << 20) - 1);
    CHECK(sh(0x155c) == 0x33 && sh(0x1560) == 0x100 && sh(0x1564) == 4095);
    CHECK(count(all, 0x1428) == 1 && sh(0x1428) == 0 && count(all, 0x1424) == 1 && sh(0x1424) == 0);
    // The pools are the last thing written, the zero fill and bindings before them.
    CHECK(all.back().method == 0x1424);
  }
}

void optional_parts() {
  // No pools; a buffer whose zero fill ends in a partial 1 KiB chunk.
  const NvMemFifoChip chip = chip_of(0x164);
  NvTuringMacroLibrary lib;
  CHECK(lib.build(0xc597));
  std::vector<uint32_t> buffer(1 << 14);
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  NvTuring3dSetup s = make_setup(75);
  s.texture_header_pool = 0;
  s.sampler_pool = 0;
  s.constant_buffer0_bytes = 1024 + 48;
  CHECK(nv_turing_3d_init(push, 0xc597, lib, s));
  FakeNvTuringEngine engine;
  CHECK(engine.execute(chip, push.words()));
  const std::vector<MethodWrite> all = engine.methods(0);
  CHECK(count(all, 0x1574) == 0 && count(all, 0x155c) == 0 && count(all, 0x1428) == 0 && count(all, 0x1424) == 0);
  CHECK(count(all, 0x2390) == (1024 + 48) / 4);
  CHECK(count(all, 0x238c) == 2 && engine.shadow(0, 0x238c) == 1024);
  CHECK(engine.shadow(0, 0x2380) == 1024 + 48);
}

void refusals() {
  const NvMemFifoChip chip = chip_of(0x164);
  NvTuringMacroLibrary lib;
  CHECK(lib.build(0xc597));
  NvTuringMacroLibrary other;
  CHECK(other.build(0xc797));
  NvTuringMacroLibrary none;
  std::vector<uint32_t> buffer(1 << 16);
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const NvTuring3dSetup good = make_setup(75);
  CHECK(!nv_turing_3d_init(push, 0xc5c0, lib, good));    // compute class
  CHECK(!nv_turing_3d_init(push, 0xc597, other, good));  // library of another class
  CHECK(!nv_turing_3d_init(push, 0xc597, none, good));
  NvTuring3dSetup s = good;
  s.sm = 70;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s = good;
  s.constant_buffer0 = 0x1020;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.constant_buffer0 = 0;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.constant_buffer0 = uint64_t{1} << 40;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s = good;
  s.constant_buffer0_bytes = 0;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.constant_buffer0_bytes = 24;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.constant_buffer0_bytes = 0x10010;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s = good;
  s.zero_page = 0;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.zero_page = 0x1002;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s = good;
  s.texture_header_count = 0;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.texture_header_count = (1u << 22) + 1;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s = good;
  s.sampler_count = (1u << 20) + 1;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  s.sampler_pool = uint64_t{1} << 40;
  CHECK(!nv_turing_3d_init(push, 0xc597, lib, s));
  CHECK(push.size() == 0 && !push.failed());
  // The largest counts are accepted.
  s = good;
  s.texture_header_count = 1u << 22;
  s.sampler_count = 1u << 20;
  CHECK(nv_turing_3d_init(push, 0xc597, lib, s));
  // A buffer too short at every point leaves nothing behind.
  const uint32_t needed = static_cast<uint32_t>(push.size());
  for (uint32_t words : {16u, 500u, 1000u, needed / 2, needed - 1}) {
    std::vector<uint32_t> small(words);
    NvMemFifoPushWriter p(chip, ArrayView<uint32_t>(small.data(), small.size()));
    CHECK(!nv_turing_3d_init(p, 0xc597, lib, good));
    CHECK(p.size() == 0 && !p.failed());
  }
  std::vector<uint32_t> exact(needed);
  NvMemFifoPushWriter p(chip, ArrayView<uint32_t>(exact.data(), exact.size()));
  CHECK(nv_turing_3d_init(p, 0xc597, lib, s));
}

// 11.10: the conservative rasterisation control's bits 24:23 through SET_PRIV_REG at the Volta-to-Ada or Hopper address, the other bits
// kept, after the 3D initialisation uploaded the macros; refusals append nothing.
void conservative_raster() {
  for (const ClassCase& k : kCases) {
    const bool blackwell = k.threed >= 0xcd97, hopper = k.threed >= 0xcb97;
    const NvMemFifoChip chip = chip_of(k.chipset);
    NvTuringMacroLibrary lib;
    CHECK(lib.build(k.threed));
    std::vector<uint32_t> buffer(1 << 16);
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    CHECK(nv_turing_3d_init(push, k.threed, lib, make_setup(k.sm)));
    CHECK(nv_turing_set_conservative_raster_priv(push, k.threed, lib, 2));
    const uint64_t before = push.size();
    NvTuringMacroLibrary other;
    CHECK(other.build(k.threed == 0xc597 ? 0xc797 : 0xc597));
    CHECK(!nv_turing_set_conservative_raster_priv(push, k.threed, lib, 4));
    CHECK(!nv_turing_set_conservative_raster_priv(push, k.threed, other, 1));
    CHECK(!nv_turing_set_conservative_raster_priv(push, 0xc5c0, lib, 1));
    CHECK(push.size() == before && !push.failed());
    FakeNvTuringEngine engine(blackwell);
    const uint32_t reg = hopper ? 0x420800u : 0x418800u, unused = hopper ? 0x418800u : 0x420800u;
    engine.priv[reg] = engine.priv[unused] = 0xffffffffu;
    CHECK(engine.execute(chip, push.words()));
    for (const auto r : engine.macro_results) CHECK(r == NvTuringMmeError::None);
    CHECK(engine.priv[reg] == 0xff7fffffu);      // bits 24:23 = 2: bit 24 kept, bit 23 cleared
    CHECK(engine.priv[unused] == 0xffffffffu);
  }
}

}  // namespace

int main() {
  every_class();
  optional_parts();
  refusals();
  conservative_raster();
  return nvturingtest::report("NvTuring3dInitTest");
}
