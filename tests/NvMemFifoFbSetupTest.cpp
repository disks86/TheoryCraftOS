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

// Bring-up steps 3, 4 and 6 of docs/Hardware/Nvidia/MemoryAndFifo.md 7.1 against register models: the flush page of every generation
// (5.2, 6.6), the MMU set-up (big page, debug buffers, remapper, HSMMU copies), the VPR check (8), and the NV50 and GF100+ BAR set-up
// (7.5, 7.6) with exact register writes, the DMA objects, the instance-block PDB, the halve option, and timeouts.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using A = NvMemFifoAperture;
using W = NvMemFifoWait;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

uint32_t word(const std::vector<uint8_t>& memory, uint64_t offset) {
  uint32_t v = 0;
  if (!nvmf_load32(ConstByteView(memory.data(), memory.size()), offset, &v)) ++nvmftest::g_failed;
  return v;
}
ByteView view(std::vector<uint8_t>& memory) { return ByteView(memory.data(), memory.size()); }

void flush_page() {
  {
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_set_flush_page(nvmftest::chip(0x50), bar0, 0x12'3456'7800ull) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x100c08, 0x12345678}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_set_flush_page(nvmftest::chip(0xac), bar0, 0x1000) == W::Ok);   // MCP79: the NV50 register
    CHECK(bar0.wrote_exactly({{0x100c08, 0x10}}));
  }
  for (const uint16_t c : {0xc0, 0xe4, 0x117, 0x130, 0x140, 0x164, 0x172, 0x194}) {
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvmf_set_flush_page(nvmftest::chip(c), bar0, 0xff'ffff'ff00ull) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x100c10, 0xffffffff}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GH100: address >> 8 split, high [19:0]
    CHECK(nvmf_set_flush_page(nvmftest::chip(0x180), bar0, 0x0abc'1234'5678'9a00ull) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x100a34, 0x3456789a}, {0x100a38, 0xabc12}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GB10x: both HSHUB0 pairs, the full address
    CHECK(nvmf_set_flush_page(nvmftest::chip(0x1a0), bar0, 0x1'2345'6700ull) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x870e50, 0x23456700}, {0x870e54, 1}, {0x8706c0, 0x23456700}, {0x8706c4, 1}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GB20x: FBHUB0
    CHECK(nvmf_set_flush_page(nvmftest::chip(0x1b2), bar0, 0x2'0000'0100ull) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x8a1d58, 0x100}, {0x8a1d5c, 2}}));
  }
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvmf_set_flush_page(nvmftest::chip(0xc0), bar0, 0x1080) == W::BadArgument);              // not 256-byte aligned
  CHECK(nvmf_set_flush_page(nvmftest::chip(0xc0), bar0, uint64_t{1} << 40) == W::BadArgument);   // above 2^40
  CHECK(nvmf_set_flush_page(nvmftest::chip(0x84), bar0, uint64_t{1} << 40) == W::BadArgument);
  CHECK(nvmf_set_flush_page(nvmftest::chip(0x180), bar0, uint64_t{1} << 60) == W::BadArgument);
  CHECK(nvmf_set_flush_page(nvmftest::chip(0x40), bar0, 0x1000) == W::Unsupported);
  CHECK(nvmf_set_flush_page(NvMemFifoChip{}, bar0, 0x1000) == W::Unsupported);
  CHECK(bar0.write_count() == 0);
}

void mmu_setup() {
  NvMemFifoMmuSetup s;
  s.debug_write.address = 0x12'3456'7000ull;
  s.debug_read.address = 0x12'3456'8000ull;
  s.debug_read.aperture = A::SystemNonCoherent;
  s.debug_read.volatile_ = true;
  CHECK(nvmf_debug_buffer_word(s.debug_write).value() == 0x12345670u);
  CHECK(nvmf_debug_buffer_word(s.debug_read).value() == (0x12345680u | 3 | 4));
  NvMemFifoDebugBuffer bad;
  bad.address = 0x1800;
  CHECK(!nvmf_debug_buffer_word(bad).has_value());
  bad.address = uint64_t{1} << 44;
  CHECK(!nvmf_debug_buffer_word(bad).has_value());

  {
    RegisterModel bar0("bar0", kBar0);   // GF100: bit 0 only
    bar0.poke(0x100c80, 0xff00fffe);
    s.big_page = NvMemFifoBigPage::Size64K;
    CHECK(nvmf_mmu_setup(nvmftest::chip(0xc0), bar0, s) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x100c80, 0xff00ffff}}));
    s.big_page = NvMemFifoBigPage::PerInstance;
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x117), bar0, s) == W::BadArgument);   // GM107: no "per instance"
    CHECK(bar0.write_count() == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GM200: bits 12:11 and 0, debug buffers, no remapper or HSMMU
    bar0.poke(0x100c80, 0x00000001);
    bar0.poke(0x100cc4, 0x0006ffff);
    s.big_page = NvMemFifoBigPage::PerInstance;
    s.debug_bytes = 0x10000;
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x124), bar0, s) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x100c80, 0x1800}, {0x100cc8, 0x12345670}, {0x100ccc, 0x12345687}, {0x100cc4, 0x0002ffff}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GP100+: remapper off, the four values copied to the HSMMU
    bar0.poke(0x100c14, 0x00040001);
    bar0.poke(0x100c80, 0x00201800);
    s.big_page = NvMemFifoBigPage::Size64K;
    s.debug_bytes = 0x100000;   // min(16, 2) = 2
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x134), bar0, s) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x100c80, 0x00201001}, {0x100cc8, 0x12345670}, {0x100ccc, 0x12345687}, {0x100cc4, 0x00040000},
                              {0x100c14, 0x00000001}, {0x1fac80, 0x00201001}, {0x1facc4, 0x00040000}, {0x1facc8, 0x12345670},
                              {0x1faccc, 0x12345687}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);
    s.big_page = NvMemFifoBigPage::Size128K;
    s.debug_bytes = 0x800;   // smaller than a page
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x164), bar0, s) == W::BadArgument);
    s.debug_bytes = 0x1000;
    s.debug_write.address = 0x1001;
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x164), bar0, s) == W::BadArgument);
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x84), bar0, s) == W::Unsupported);
    CHECK(nvmf_mmu_setup(nvmftest::chip(0x180), bar0, s) == W::Unsupported);   // GSP-RM
    CHECK(bar0.write_count() == 0);
  }
}

void vpr() {
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.define(0x100cd0).on_write([&](uint64_t v) { bar0.poke(0x100cd0, v == 2 ? 0x10 : 0); });
    CHECK(nvmf_vpr_check(nvmftest::chip(0x132), bar0) == NvMemFifoVpr::ScrubRequired);
    CHECK(bar0.wrote_exactly({{0x100cd0, 2}}));
    RegisterModel clear("bar0", kBar0);
    CHECK(nvmf_vpr_check(nvmftest::chip(0x140), clear) == NvMemFifoVpr::Clear);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x1fa80c, 0x10);
    CHECK(nvmf_vpr_check(nvmftest::chip(0x164), bar0) == NvMemFifoVpr::ScrubRequired);
    CHECK(nvmf_vpr_check(nvmftest::chip(0x172), bar0) == NvMemFifoVpr::ScrubRequired);
    bar0.poke(0x1fa80c, 0xffffffef);
    CHECK(nvmf_vpr_check(nvmftest::chip(0x194), bar0) == NvMemFifoVpr::Clear);
    CHECK(bar0.write_count() == 0);
  }
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvmf_vpr_check(nvmftest::chip(0x130), bar0) == NvMemFifoVpr::NotPresent);   // GP100
  CHECK(nvmf_vpr_check(nvmftest::chip(0x124), bar0) == NvMemFifoVpr::NotPresent);
  CHECK(nvmf_vpr_check(nvmftest::chip(0x13b), bar0) == NvMemFifoVpr::NotPresent);   // GP10B: Tegra
  CHECK(nvmf_vpr_check(nvmftest::chip(0x180), bar0) == NvMemFifoVpr::GspOwned);
  CHECK(bar0.write_count() == 0);
}

void nv50_bars() {
  for (const uint16_t c : {0x50, 0x86}) {
    const NvMemFifoChip chip = nvmftest::chip(c);
    const uint32_t pd_end = chip.nv50_pd_offset + 0x4000;
    std::vector<uint8_t> block(0x20000, 0xee);
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    const uint32_t flush = c == 0x50 ? 0x00330c : 0x070000;
    bar0.define(flush).self_clearing(2, 1);
    NvMemFifoNv50Bars bars;
    bars.instance_address = 0x3'ffe0'0000ull;
    bars.block = view(block);
    bars.bar1_bytes = 0x10000000;    // 256 MiB
    bars.bar2_bytes = 0x2000000;     // 32 MiB
    bars.bar1_dma_offset = pd_end;
    bars.bar2_dma_offset = pd_end + 0x20;
    CHECK(nvmf_nv50_bar_setup(chip, bar0, time, bars) == W::Ok);
    std::vector<RegisterModel::Write> expected;
    for (uint32_t i = 0; i < 8; ++i) expected.push_back({0x001900 + 4 * i, 0});
    expected.push_back({0x001704, 0x3ffe00});
    expected.push_back({0x001704, 0x403ffe00});
    expected.push_back({0x00170c, 0x80000000u | ((pd_end + 0x20) >> 4)});
    expected.push_back({0x001708, 0x80000000u | (pd_end >> 4)});
    expected.push_back({flush, 1});
    CHECK(bar0.wrote_exactly(expected));
    // BAR2 at 4 GiB, limit 4 GiB + 32 MiB - 1; BAR1 at 0.
    const uint32_t b2 = pd_end + 0x20;
    CHECK(word(block, b2 + 0) == 0x7fc00000 && word(block, b2 + 4) == 0x01ffffff && word(block, b2 + 8) == 0 &&
          word(block, b2 + 0xc) == 0x01000001 && word(block, b2 + 0x10) == 0 && word(block, b2 + 0x14) == 0);
    CHECK(word(block, pd_end + 0) == 0x7fc00000 && word(block, pd_end + 4) == 0x0fffffff && word(block, pd_end + 8) == 0 &&
          word(block, pd_end + 0xc) == 0);
    CHECK(word(block, 0) == 0xeeeeeeee);   // the page directory area is the walker's

    RegisterModel off("bar0", kBar0);
    CHECK(nvmf_nv50_bar_disable(chip, off) == W::Ok);
    CHECK(off.wrote_exactly({{0x00170c, 0}, {0x001708, 0}}));

    // Refusals: nothing written.
    RegisterModel none("bar0", kBar0);
    NvMemFifoNv50Bars b = bars;
    b.bar1_dma_offset = pd_end - 0x10;   // inside the page directory
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    b = bars;
    b.bar2_dma_offset = bars.bar1_dma_offset + 0x10;   // overlapping objects
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    b = bars;
    b.bar2_dma_offset = 0x20000 - 0x10;   // past the block
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    b = bars;
    b.bar2_dma_offset += 8;               // misaligned
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    b = bars;
    b.instance_address += 0x800;
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    b = bars;
    b.bar2_bytes = 0;
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    b = bars;
    std::vector<uint8_t> small(0x1000);
    b.block = view(small);
    CHECK(nvmf_nv50_bar_setup(chip, none, time, b) == W::BadArgument);
    CHECK(none.write_count() == 0);
  }
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  CHECK(nvmf_nv50_bar_setup(nvmftest::chip(0xc0), bar0, time, NvMemFifoNv50Bars{}) == W::Unsupported);
  CHECK(nvmf_nv50_bar_disable(nvmftest::chip(0x40), bar0) == W::Unsupported);

  // A flush that never finishes is a timeout.
  std::vector<uint8_t> block(0x20000);
  RegisterModel stuck("bar0", kBar0);
  stuck.define(0x070000).on_write([&](uint64_t) { stuck.poke(0x070000, 2); });
  NvMemFifoNv50Bars bars;
  bars.instance_address = 0x100000;
  bars.block = view(block);
  bars.bar1_bytes = bars.bar2_bytes = 0x1000000;
  bars.bar1_dma_offset = 0x4200;
  bars.bar2_dma_offset = 0x4220;
  CHECK(nvmf_nv50_bar_setup(nvmftest::chip(0x84), stuck, time, bars) == W::Timeout);
}

void gf100_bars() {
  NvMemFifoGf100Bar bar;
  bar.bar = 2;
  bar.block_address = 0x7'fff0'0000ull;
  bar.space.address = 0x7'fff1'0000ull;
  bar.bar_bytes = 0x2000000;
  CHECK(nvmf_gf100_bar_binding(bar).value() == 0x807fff00u);
  bar.halve = true;
  CHECK(nvmf_gf100_bar_binding(bar).value() == 0xc07fff00u);
  bar.block_aperture = A::SystemNonCoherent;
  CHECK(nvmf_gf100_bar_binding(bar).value() == 0xf07fff00u);
  bar.block_aperture = A::Peer;
  CHECK(!nvmf_gf100_bar_binding(bar).has_value());
  bar.block_aperture = A::Vram;
  bar.bar = 1;   // halving is a BAR2 option
  CHECK(!nvmf_gf100_bar_binding(bar).has_value());
  bar.bar = 3;
  bar.halve = false;
  CHECK(!nvmf_gf100_bar_binding(bar).has_value());

  {
    // GF100: two flushes; the PDB and limit go into the block.
    std::vector<uint8_t> block(0x1000);
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x070000).self_clearing(2, 0);
    NvMemFifoGf100Bar b;
    b.bar = 1;
    b.block = view(block);
    b.block_address = 0x20000;
    b.space.address = 0x21000;
    b.bar_bytes = 0x8000000;
    CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0xc0), bar0, time, b) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x001704, 0x80000020}, {0x070000, 1}, {0x070000, 1}}));
    CHECK(word(block, 0x200) == 0x21000 && word(block, 0x204) == 0 && word(block, 0x208) == 0x7ffffff && word(block, 0x20c) == 0);
  }
  {
    // GM107+: the bind status; BAR2 halved maps half.
    std::vector<uint8_t> block(0x1000);
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(0x001710, 0xc);
    bar0.define(0x001714).on_write([&](uint64_t) { bar0.poke(0x001710, 0); });
    NvMemFifoGf100Bar b;
    b.bar = 2;
    b.block = view(block);
    b.block_address = 0x30000;
    b.space.address = 0x31000;
    b.bar_bytes = 0x2000000;
    b.halve = true;
    CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0x117), bar0, time, b) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x001714, 0xc0000030}}));
    CHECK(word(block, 0x208) == 0xffffff);
    // Unbind clears bit 31 only and waits again.
    CHECK(nvmf_gf100_bar_unbind(nvmftest::chip(0x117), bar0, time, 2) == W::Ok);
    CHECK(bar0.peek(0x001714) == 0x40000030);
  }
  {
    // TU102+: 0xb80f40 / 0xb80f48, status 0xb80f50; VER2 PDB with the 64 subcontexts on GV100+.
    std::vector<uint8_t> block(0x1000);
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    NvMemFifoGf100Bar b;
    b.bar = 1;
    b.block = view(block);
    b.block_address = 0x40000;
    b.space.address = 0x41000;
    b.bar_bytes = 0x10000000;
    CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0x164), bar0, time, b) == W::Ok);
    CHECK(bar0.wrote_exactly({{0xb80f40, 0x80000040}}));
    CHECK(bar0.read_count(0xb80f50) >= 1);
    CHECK(word(block, 0x200) == (0x41000u | 0x400) && word(block, 0x298) == 1);
  }
  {
    // A bind that never completes.
    std::vector<uint8_t> block(0x1000);
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(0x001710, 3);
    NvMemFifoGf100Bar b;
    b.block = view(block);
    b.block_address = 0x30000;
    b.space.address = 0x31000;
    b.bar_bytes = 0x1000000;
    CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0x124), bar0, time, b) == W::Timeout);
    CHECK(time.total_delay_us() >= 2'000'000);
  }
  // Refusals.
  std::vector<uint8_t> block(0x1000);
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  NvMemFifoGf100Bar b;
  b.block = view(block);
  b.block_address = 0x30000;
  b.space.address = 0x31000;
  b.bar_bytes = 0x1000000;
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0xea), bar0, time, b) == W::Unsupported);    // GK20A: no BARs
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0x12b), bar0, time, b) == W::Unsupported);   // GM20B
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0x180), bar0, time, b) == W::Unsupported);   // GSP-RM
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0x84), bar0, time, b) == W::Unsupported);
  CHECK(nvmf_gf100_bar_unbind(nvmftest::chip(0x84), bar0, time, 1) == W::Unsupported);
  CHECK(nvmf_gf100_bar_unbind(nvmftest::chip(0xc0), bar0, time, 0) == W::BadArgument);
  b.bar_bytes = 0;
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0xc0), bar0, time, b) == W::BadArgument);
  b.bar_bytes = 0x1000000;
  b.space.address = 0x31800;   // misaligned root
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0xc0), bar0, time, b) == W::BadArgument);
  b.space.address = 0x31000;
  std::vector<uint8_t> tiny(0x800);
  b.block = view(tiny);
  CHECK(nvmf_gf100_bar_bind(nvmftest::chip(0xc0), bar0, time, b) == W::BadArgument);
  CHECK(bar0.write_count() == 0);
}

}  // namespace

int main() {
  flush_page();
  mmu_setup();
  vpr();
  nv50_bars();
  gf100_bars();
  return nvmftest::report("NvMemFifoFbSetupTest");
}
