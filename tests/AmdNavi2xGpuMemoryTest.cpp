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

// Host test of the kernel's GPU memory of a GFX10.3 device (docs/Hardware/AMD/Navi2x.md 9.1, 9.2, 9.4, 9.5; Navi1x.md 9.3 step 1): the
// FB location registers (values, all-ones, a window smaller than VRAM, top below base), the MC windows for a discrete chip and an APU,
// the GART table and scratch page in CPU-visible VRAM above the pre-OS frame buffer (zeroed, the PDE physical with GCMC_VM_FB_OFFSET),
// the hub configuration, VRAM and GTT buffers (addresses, entries, zeroing, alignment, HDP and TLB flushes), every failure path (no
// visible VRAM, misaligned view, out of memory, a GART full, a TLB flush the hub does not acknowledge, live buffers at init), the
// adapter over the two hubs with an acknowledging and a silent engine, and four threads allocating and releasing at once.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPte.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPreOsFramebuffer.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;
namespace amd_core = hardware::amd_core;
namespace amd_fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x80000;
constexpr uint64_t kFbBase = 0x0A570, kFbTop = 0x0A574, kFbOffset = 0x0A51C;   // GCMC_VM_FB_* (KernelRegisters companion)
constexpr uint64_t kHdpFlush = 0x7F000;                                       // the remapped flush register (7.2 step 3)
constexpr uint64_t kMiB = 1ull << 20, kGiB = 1ull << 30;
constexpr uint64_t kVisible = 8 * kMiB;   // the CPU view the tests give (VRAM itself is larger)

struct Rig {
  Rig() : bar("bar", kBarBytes), mmio(bar, time), hdp(mmio, HdpSequences::kHdp50), memory(arena, hdp), vram(kVisible / 8, 0) {}
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  AmdNavi2xHdp hdp;
  drivertest::DmaArena arena{64ull << 20};
  AmdNavi2xGpuMemory memory;
  std::vector<uint64_t> vram;   // 8-byte aligned backing of the visible VRAM
  ByteView view() { return ByteView(reinterpret_cast<uint8_t*>(vram.data()), vram.size() * 8); }
  uint64_t hdp_flushes() const { return bar.writes_to(kHdpFlush).size(); }
};

struct CountingTlb final : IGartTlb {
  std::atomic<int> flushes{0};
  bool answer = true;
  bool flush_gart() override {
    ++flushes;
    return answer;
  }
};

amd_core::McLayout navi21_windows() {
  McLocation location;
  location.fb_start = 0x0000008000000000ull;
  location.fb_end = location.fb_start + 16 * kGiB - 1;
  amd_core::McLayout layout;
  if (place_windows(*chip_info(Chip::kNavi21), location, 16 * kGiB, 0, false, &layout) != GpuMemoryStatus::kOk) printf("layout failed\n");
  return layout;
}

GpuMemorySetup navi21_setup(Rig& rig) {
  GpuMemorySetup s;
  s.windows = navi21_windows();
  s.vram_bytes = 16 * kGiB;
  s.vram_cpu = rig.view();
  s.reserved_low = 3 * kMiB + 100;   // a pre-OS frame buffer that is not page sized
  return s;
}

void test_mc_location() {
  Rig rig;
  const GcBases bases;
  McLocation l;
  rig.bar.poke(kFbBase, 0x8000);
  rig.bar.poke(kFbTop, 0x83FF);
  rig.bar.poke(kFbOffset, 0);
  CHECK(read_mc_location(rig.mmio, bases, 16 * kGiB, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.fb_start, 0x0000008000000000ull);
  CHECK_EQ(l.fb_end, 0x00000083FFFFFFFFull);
  CHECK_EQ(l.fb_offset, 0);
  // One more byte of VRAM than the window holds: the firmware did not place it.
  CHECK(read_mc_location(rig.mmio, bases, 16 * kGiB + 1, &l) == GpuMemoryStatus::kNotPosted);
  rig.bar.poke(kFbTop, 0x7FFF);
  CHECK(read_mc_location(rig.mmio, bases, 16 * kMiB, &l) == GpuMemoryStatus::kNotPosted);
  // An APU: 512 MiB carve-out at physical 0x80000000 (FB_OFFSET 0x80).
  rig.bar.poke(kFbBase, 0xF400);
  rig.bar.poke(kFbTop, 0xF41F);
  rig.bar.poke(kFbOffset, 0x80);
  CHECK(read_mc_location(rig.mmio, bases, 512 * kMiB, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.fb_start, 0x000000F400000000ull);
  CHECK_EQ(l.fb_offset, 0x80000000ull);
  // Upper bits of the registers are not part of the fields.
  rig.bar.poke(kFbOffset, 0xFF000080);
  CHECK(read_mc_location(rig.mmio, bases, 512 * kMiB, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.fb_offset, 0x80000000ull);
  rig.bar.poke(kFbTop, 0xFFFFFFFF);
  CHECK(read_mc_location(rig.mmio, bases, 512 * kMiB, &l) == GpuMemoryStatus::kNotAnswering);
  CHECK(read_mc_location(rig.mmio, bases, 512 * kMiB, nullptr) == GpuMemoryStatus::kBadArgument);
  CHECK(read_mc_location(rig.mmio, bases, 0, &l) == GpuMemoryStatus::kBadArgument);
}

void test_windows() {
  McLocation location;
  location.fb_start = 0x0000008000000000ull;
  location.fb_end = location.fb_start + 16 * kGiB - 1;
  amd_core::McLayout l;
  CHECK(place_windows(*chip_info(Chip::kNavi21), location, 16 * kGiB, 0, false, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.gart_bytes, 512 * kMiB);   // 9.1: discrete
  CHECK_EQ(l.vram_start, location.fb_start);
  CHECK_EQ(l.vram_end, location.fb_end);
  CHECK(l.gart_end - l.gart_start + 1 == l.gart_bytes);
  CHECK(l.gart_start > l.vram_end || l.gart_end < l.vram_start);   // no overlap with VRAM
  CHECK(!l.agp_enabled());
  // The SMU's private buffer makes the GART larger.
  CHECK(place_windows(*chip_info(Chip::kNavi21), location, 16 * kGiB, 4 * kMiB, false, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.gart_bytes, 516 * kMiB);
  CHECK(place_windows(*chip_info(Chip::kNavi21), location, 16 * kGiB, 100, false, &l) == GpuMemoryStatus::kBadArgument);
  CHECK(place_windows(*chip_info(Chip::kNavi21), location, 0, 0, false, &l) == GpuMemoryStatus::kBadArgument);
  // 9.1: 1 GiB on the APUs.
  location.fb_start = 0x000000F400000000ull;
  location.fb_end = location.fb_start + 512 * kMiB - 1;
  CHECK(place_windows(*chip_info(Chip::kVanGogh), location, 512 * kMiB, 0, false, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.gart_bytes, 1 * kGiB);
  CHECK(place_windows(*chip_info(Chip::kRembrandt), location, 512 * kMiB, 0, false, &l) == GpuMemoryStatus::kOk);
  CHECK_EQ(l.gart_bytes, 1 * kGiB);
  CHECK(gpu_memory_status_name(GpuMemoryStatus::kNotPosted)[0] != 0);
}

// The bus window of the VCN rings (status file: a reading of AmdgpuCore.md 9.2): an identity AGP aperture from 0 to just below VRAM, the
// GART moved above VRAM when best fit had put it below.
void test_bus_window() {
  McLocation location;
  location.fb_start = 0x0000008000000000ull;
  location.fb_end = location.fb_start + 16 * kGiB - 1;
  amd_core::McLayout l;
  CHECK(place_windows(*chip_info(Chip::kNavi21), location, 16 * kGiB, 0, false, &l) == GpuMemoryStatus::kOk);
  const amd_core::McLayout before = l;
  CHECK(place_bus_window(false, &l) == GpuMemoryStatus::kOk);
  CHECK(l.agp_enabled());
  CHECK_EQ(l.agp_start, 0);
  CHECK_EQ(l.agp_end, location.fb_start - 1);
  CHECK_EQ(l.agp_bytes, location.fb_start);
  CHECK_EQ((l.agp_end + 1) % kBusWindowGranule, 0);
  CHECK(l.gart_start > l.vram_end);   // above VRAM, out of the window
  CHECK_EQ(l.gart_end - l.gart_start + 1, before.gart_bytes);
  CHECK(l.gart_end <= l.max_mc);
  CHECK_EQ(l.gart_start % (4 * kGiB), 0);
  CHECK_EQ(l.vram_start, before.vram_start);
  if (before.gart_start > before.vram_end) CHECK_EQ(l.gart_start, before.gart_start);   // already high: left where it was
  // A GART placed below VRAM moves up.
  amd_core::McLayout low = before;
  low.gart_start = 0x0000004000000000ull;
  low.gart_end = low.gart_start + low.gart_bytes - 1;
  CHECK(place_bus_window(false, &low) == GpuMemoryStatus::kOk);
  CHECK(low.gart_start > low.vram_end);
  CHECK_EQ(low.agp_start, 0);
  // Refused, with the layout unchanged: a VF, VRAM too low for a 4 GiB window, no room above VRAM for the GART, bad arguments.
  amd_core::McLayout v = before;
  CHECK(place_bus_window(true, &v) == GpuMemoryStatus::kNoBusWindow);
  CHECK(!v.agp_enabled() && v.gart_start == before.gart_start);
  amd_core::McLayout small = before;
  small.vram_start = 2 * kGiB;
  small.vram_end = small.vram_start + 16 * kGiB - 1;
  small.gart_start = small.vram_end + 1;
  small.gart_end = small.gart_start + small.gart_bytes - 1;
  CHECK(place_bus_window(false, &small) == GpuMemoryStatus::kNoBusWindow);
  CHECK(!small.agp_enabled());
  amd_core::McLayout top = before;
  top.vram_end = top.max_mc - 1;
  top.gart_start = 0x0000004000000000ull;
  top.gart_end = top.gart_start + top.gart_bytes - 1;
  CHECK(place_bus_window(false, &top) == GpuMemoryStatus::kNoBusWindow);
  CHECK_EQ(top.gart_start, 0x0000004000000000ull);
  CHECK(place_bus_window(false, nullptr) == GpuMemoryStatus::kBadArgument);
  amd_core::McLayout empty;
  CHECK(place_bus_window(false, &empty) == GpuMemoryStatus::kBadArgument);
  CHECK(gpu_memory_status_name(GpuMemoryStatus::kNoBusWindow)[0] != 0);
}

void test_init() {
  Rig rig;
  for (uint64_t& w : rig.vram) w = 0xABABABABABABABABull;   // what the firmware left
  GpuMemorySetup s = navi21_setup(rig);
  CHECK(!rig.memory.ready());
  amd_fw::GpuBuffer b;
  CHECK(!rig.memory.allocate(4096, 4096, amd_fw::Placement::Vram, &b));   // not ready yet
  CHECK(rig.memory.init(s) == GpuMemoryStatus::kOk);
  CHECK(rig.memory.ready());
  CHECK_EQ(rig.memory.gart_pages(), 512 * kMiB / 4096);
  CHECK_EQ(rig.memory.gart_table_offset(), 3 * kMiB + 4096);   // the pre-OS buffer rounded up to a page
  CHECK_EQ(rig.memory.gart_table_physical(), 3 * kMiB + 4096);   // FB_OFFSET 0 on a discrete chip
  CHECK_EQ(rig.memory.scratch_page_physical(), 3 * kMiB + 4096 + 1 * kMiB);   // after the 1 MiB table
  // The table and the scratch page are zeroed; VRAM below the table (the pre-OS frame buffer) is left alone.
  const uint64_t first = rig.memory.gart_table_offset() / 8;
  bool zero = true;
  for (uint64_t i = first; i < first + (1 * kMiB + 4096) / 8; ++i) zero &= rig.vram[i] == 0;
  CHECK(zero);
  CHECK_EQ(rig.vram[0], 0xABABABABABABABABull);
  CHECK_EQ(rig.vram[first - 1], 0xABABABABABABABABull);
  CHECK_EQ(rig.memory.gart_entry(0), 0);
  CHECK_EQ(rig.memory.gart_entry(rig.memory.gart_pages()), 0);   // outside: 0
  CHECK_EQ(rig.memory.reset_magic().size(), 64);
  CHECK(rig.hdp_flushes() >= 1);
  // The pool: the visible view above the scratch page (the discovery reserve is beyond the view here).
  CHECK_EQ(rig.memory.free_vram_bytes(), kVisible - (3 * kMiB + 4096 + 1 * kMiB + 4096));
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB);
  CHECK_EQ(rig.memory.vram_bytes(), 16 * kGiB);

  const HubConfig h = rig.memory.hub_config(false, uint64_t{1} << 36, false);
  CHECK_EQ(h.fb_start, s.windows.vram_start);
  CHECK_EQ(h.fb_end, s.windows.vram_end);
  CHECK_EQ(h.gart_start, s.windows.gart_start);
  CHECK_EQ(h.gart_end, s.windows.gart_end);
  CHECK_EQ(h.gart_pde, rig.memory.gart_table_physical() | 1);
  CHECK_EQ(h.scratch_page, rig.memory.scratch_page_physical());
  CHECK_EQ(h.dummy_page, rig.memory.dummy_page_bus());
  CHECK(h.dummy_page != 0 && (h.dummy_page & 0xFFF) == 0);
  CHECK(rig.arena.device_range_ok(h.dummy_page, 4096));
  CHECK_EQ(h.agp_start, s.windows.agp_start);
  CHECK_EQ(h.vm_pages, uint64_t{1} << 36);
  CHECK(!h.virtual_function && !h.translate_further);
}

void test_init_apu_and_reserve() {
  Rig rig;
  GpuMemorySetup s;
  McLocation location;
  location.fb_start = 0x000000F400000000ull;
  location.fb_end = location.fb_start + 512 * kMiB - 1;
  location.fb_offset = 0x80000000ull;
  CHECK(place_windows(*chip_info(Chip::kRembrandt), location, 512 * kMiB, 0, false, &s.windows) == GpuMemoryStatus::kOk);
  s.fb_offset = location.fb_offset;
  s.vram_bytes = 4 * kMiB + 64 * 1024;   // the view is larger than VRAM: the discovery reserve at the top of VRAM limits the pool
  s.vram_cpu = rig.view();
  CHECK(rig.memory.init(s) == GpuMemoryStatus::kOk);
  CHECK_EQ(rig.memory.gart_table_offset(), 0);
  CHECK_EQ(rig.memory.gart_table_physical(), 0x80000000ull);   // the PDE is physical: carve-out base + offset
  CHECK_EQ(rig.memory.hub_config(false, 1ull << 36, false).gart_pde, 0x80000001ull);
  CHECK_EQ(rig.memory.scratch_page_physical(), 0x80000000ull + 2 * kMiB);   // 1 GiB GART: a 2 MiB table
  CHECK_EQ(rig.memory.free_vram_bytes(), 4 * kMiB - (2 * kMiB + 4096));
}

void test_init_failures() {
  {
    Rig rig;
    GpuMemorySetup s = navi21_setup(rig);
    s.vram_cpu = rig.view().first(1 * kMiB);   // too small for a 1 MiB table and the scratch page
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kNoVisibleVram);
    CHECK(!rig.memory.ready());
    s.vram_cpu = rig.view();
    s.reserved_low = kVisible - 4096;           // everything visible is the pre-OS frame buffer
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kNoVisibleVram);
    s.reserved_low = 17 * kGiB;
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kBadArgument);
    s.reserved_low = 0;
    s.reserved_high = 16 * kGiB + 1;
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kBadArgument);
    s = navi21_setup(rig);
    s.vram_cpu = rig.view().subview(4, kVisible - 8);   // not 8-byte aligned
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kBadArgument);
    s = navi21_setup(rig);
    s.windows.gart_bytes = 0;
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kBadArgument);
    s = navi21_setup(rig);
    s.vram_bytes = 0;
    CHECK(rig.memory.init(s) == GpuMemoryStatus::kBadArgument);
  }
  {
    Rig rig;
    rig.arena.fail_after(0, true);   // the dummy page
    CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kOutOfMemory);
    CHECK(!rig.memory.ready());
    rig.arena.clear_failures();
    CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kOk);
  }
  {
    Rig rig;
    rig.arena.fail_after(1);   // the range-space lists, after the dummy page
    CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kOutOfMemory);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    rig.arena.clear_failures();
  }
  {
    // Live buffers at init: refused, nothing forgotten.
    Rig rig;
    CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kOk);
    amd_fw::GpuBuffer b;
    CHECK(rig.memory.allocate(4096, 4096, amd_fw::Placement::Gtt, &b));
    CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kBadArgument);
    CHECK(rig.memory.ready());
    CHECK(rig.memory.gart_entry(0) != 0);
    rig.memory.release(b);
    CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kOk);
  }
}

void test_vram_buffers() {
  Rig rig;
  for (uint64_t& w : rig.vram) w = ~uint64_t{0};
  GpuMemorySetup s = navi21_setup(rig);
  CHECK(rig.memory.init(s) == GpuMemoryStatus::kOk);
  CountingTlb tlb;
  rig.memory.set_tlb(&tlb);
  const uint64_t pool = rig.memory.free_vram_bytes();
  const uint64_t flushes = rig.hdp_flushes();
  amd_fw::GpuBuffer a, b;
  CHECK(rig.memory.allocate(1, 0, amd_fw::Placement::Vram, &a));   // rounded to a page, alignment 0 taken as a page
  CHECK(a.valid() && a.in_vram);
  CHECK_EQ(a.cpu.size(), 4096);
  CHECK_EQ(a.vram_physical, rig.memory.scratch_page_physical() + 4096);
  CHECK_EQ(a.gpu_address, s.windows.vram_start + a.vram_physical);
  bool zero = true;
  for (uint8_t byte : a.cpu) zero &= byte == 0;
  CHECK(zero);
  CHECK(rig.hdp_flushes() > flushes);   // the zeroing went through BAR 0
  CHECK_EQ(tlb.flushes.load(), 0);      // VRAM buffers need no GART entries
  CHECK(rig.memory.allocate(64 * 1024, 1 * kMiB, amd_fw::Placement::VramOrGtt, &b));
  CHECK(b.in_vram);
  CHECK_EQ(b.vram_physical % kMiB, 0);
  CHECK(b.cookie != a.cookie);
  CHECK_EQ(rig.memory.live_buffers(), 2);
  // The CPU view is the place in BAR 0.
  b.cpu[0] = 0x5A;
  CHECK_EQ(reinterpret_cast<uint8_t*>(rig.vram.data())[b.vram_physical], 0x5A);
  amd_fw::GpuBuffer copy = b;
  rig.memory.release(b);
  CHECK(!b.valid());
  rig.memory.release(copy);   // already given back: ignored
  amd_fw::GpuBuffer foreign = a;
  foreign.cookie = 0x12345;
  rig.memory.release(foreign);   // not ours: ignored
  CHECK_EQ(rig.memory.live_buffers(), 1);
  rig.memory.release(a);
  CHECK_EQ(rig.memory.live_buffers(), 0);
  CHECK_EQ(rig.memory.free_vram_bytes(), pool);
  // Too large for the visible pool: refused as VRAM, placed in the GTT for VramOrGtt.
  amd_fw::GpuBuffer big;
  CHECK(!rig.memory.allocate(pool + 4096, 4096, amd_fw::Placement::Vram, &big));
  CHECK(!big.valid());
  CHECK(rig.memory.allocate(pool + 4096, 4096, amd_fw::Placement::VramOrGtt, &big));
  CHECK(!big.in_vram);
  rig.memory.release(big);
  // Bad arguments.
  amd_fw::GpuBuffer bad;
  CHECK(!rig.memory.allocate(0, 4096, amd_fw::Placement::Vram, &bad));
  CHECK(!rig.memory.allocate(4096, 3 * 4096, amd_fw::Placement::Vram, &bad));
  CHECK(!rig.memory.allocate(~uint64_t{0}, 4096, amd_fw::Placement::Vram, &bad));
  CHECK(!rig.memory.allocate(4096, 4096, amd_fw::Placement::Vram, nullptr));
  rig.memory.release(bad);   // not valid: ignored
}

void test_gtt_buffers() {
  Rig rig;
  GpuMemorySetup s = navi21_setup(rig);
  CHECK(rig.memory.init(s) == GpuMemoryStatus::kOk);
  CountingTlb tlb;
  rig.memory.set_tlb(&tlb);
  const uint64_t base_live = rig.arena.live_device_allocations();
  amd_fw::GpuBuffer a, b;
  CHECK(rig.memory.allocate(3 * 4096 - 5, 4096, amd_fw::Placement::Gtt, &a));
  CHECK(a.valid() && !a.in_vram);
  CHECK_EQ(a.cpu.size(), 3 * 4096);
  CHECK_EQ(a.gpu_address, s.windows.gart_start);   // the first GART page
  CHECK_EQ(a.vram_physical, 0);
  CHECK_EQ(tlb.flushes.load(), 1);
  const uint64_t bus = hardware::driver::dma_bus_address(a.cpu.data());
  for (uint64_t i = 0; i < 3; ++i) {
    uint64_t want = 0;
    CHECK(pte::gart(bus + i * 4096, true, &want));
    CHECK_EQ(rig.memory.gart_entry(i), want);
    // SYSTEM, SNOOPED, VALID, R/W/X, MTYPE UC (9.2).
    CHECK_EQ(rig.memory.gart_entry(i) & 0x7F, 0x77);
    CHECK_EQ((rig.memory.gart_entry(i) >> 48) & 7, 3);
  }
  CHECK_EQ(rig.memory.gart_entry(3), 0);
  CHECK(rig.arena.device_range_ok(bus, 3 * 4096));
  // 64 KiB alignment: the first GART page is a multiple of 16.
  CHECK(rig.memory.allocate(4096, 64 * 1024, amd_fw::Placement::Gtt, &b));
  CHECK_EQ((b.gpu_address - s.windows.gart_start) % (64 * 1024), 0);
  CHECK_EQ(b.gpu_address - s.windows.gart_start, 16 * 4096);
  CHECK_EQ(tlb.flushes.load(), 2);
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB - 4 * 4096);
  const uint64_t hdp_before = rig.hdp_flushes();
  rig.memory.release(a);
  CHECK(rig.hdp_flushes() > hdp_before);   // the cleared entries are flushed before the TLB
  CHECK_EQ(tlb.flushes.load(), 3);
  for (uint64_t i = 0; i < 3; ++i) CHECK_EQ(rig.memory.gart_entry(i), 0);
  rig.memory.release(b);
  CHECK_EQ(rig.arena.live_device_allocations(), base_live);
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB);

  // The whole GART, then one page more.
  amd_fw::GpuBuffer all, more;
  rig.memory.set_tlb(nullptr);   // before the hubs are up: no TLB flush
  CHECK(rig.memory.allocate(16 * kMiB, 4096, amd_fw::Placement::Gtt, &all));
  CHECK(rig.memory.allocate(512 * kMiB - 16 * kMiB, 4096, amd_fw::Placement::Gtt, &more) == false);   // the arena has 64 MiB
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB - 16 * kMiB);   // nothing kept from the failed one
  rig.memory.release(all);
  CHECK(!rig.memory.allocate(512 * kMiB + 4096, 4096, amd_fw::Placement::Gtt, &more));   // larger than the GART
  CHECK_EQ(tlb.flushes.load(), 4);

  // A TLB flush the hub does not acknowledge: nothing stays bound.
  rig.memory.set_tlb(&tlb);
  tlb.answer = false;
  amd_fw::GpuBuffer lost;
  CHECK(!rig.memory.allocate(2 * 4096, 4096, amd_fw::Placement::Gtt, &lost));
  CHECK(!lost.valid());
  CHECK_EQ(rig.memory.gart_entry(0), 0);
  CHECK_EQ(rig.memory.gart_entry(1), 0);
  CHECK_EQ(rig.memory.live_buffers(), 0);
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB);
  CHECK_EQ(rig.arena.live_device_allocations(), base_live);
  tlb.answer = true;

  // The pages cannot be had.
  rig.arena.fail_after(0, true);
  CHECK(!rig.memory.allocate(4096, 4096, amd_fw::Placement::Gtt, &lost));
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB);
  rig.arena.clear_failures();
  // Every heap allocation after the pages fails (the hive's block for the record, if it needs one): whatever the outcome, nothing is
  // left half bound.
  rig.arena.fail_after(1);
  if (rig.memory.allocate(4096, 4096, amd_fw::Placement::Gtt, &lost)) rig.memory.release(lost);
  rig.arena.clear_failures();
  CHECK_EQ(rig.memory.gart_entry(0), 0);
  CHECK_EQ(rig.memory.live_buffers(), 0);
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB);
  CHECK_EQ(rig.arena.live_device_allocations(), base_live);
}

// The adapter over the two hubs: engine 17 of the MMHUB (with its semaphore) and of the GFXHUB.
void test_hub_adapter() {
  Rig rig;
  const uint32_t gc[3] = {0x1260, 0xA000, 0x1C000};
  const uint32_t mm[3] = {0x1A000, 0, 0};
  AmdNavi2xHub gfx(rig.mmio, gfxhub21_regs(), gc);
  AmdNavi2xHub mmhub(rig.mmio, mmhub21_regs(), mm);
  constexpr uint64_t kGfxReq = 0x0A1FC + 17 * 4, kGfxAck = 0x0A244 + 17 * 4;
  constexpr uint64_t kMmReq = 0x69B8C + 17 * 4, kMmAck = 0x69BD4 + 17 * 4, kMmSem = 0x69B44 + 17 * 4;
  rig.bar.define(kGfxReq).on_write([&rig](uint64_t v) { rig.bar.poke(kGfxAck, v & 0xFFFF); });
  rig.bar.define(kMmReq).on_write([&rig](uint64_t v) { rig.bar.poke(kMmAck, v & 0xFFFF); });
  rig.bar.define(kMmSem).on_read([](uint64_t) -> uint64_t { return 1; });
  GmcGartTlb tlb(mmhub, gfx);
  CHECK(tlb.flush_gart());
  // MMHUB first, then GFXHUB (9.3), each a legacy flush of VMID 0.
  const std::vector<RegisterModel::Write> w = rig.bar.writes();
  uint64_t mm_at = ~0ull, gfx_at = ~0ull;
  for (uint64_t i = 0; i < w.size(); ++i) {
    if (w[i].offset == kMmReq && mm_at == ~0ull) mm_at = i;
    if (w[i].offset == kGfxReq && gfx_at == ~0ull) gfx_at = i;
  }
  CHECK(mm_at < gfx_at && gfx_at != ~0ull);
  CHECK_EQ(rig.bar.writes_to(kGfxReq).back(), 0x00F80001);
  CHECK_EQ(rig.bar.writes_to(kMmReq).back(), 0x00F80001);
  // A GFXHUB that never acknowledges: false, but the MMHUB flush still ran.
  rig.bar.define(kGfxReq).on_write([](uint64_t) {});
  rig.bar.poke(kGfxAck, 0);
  rig.bar.clear_log();
  CHECK(!tlb.flush_gart());
  CHECK_EQ(rig.bar.writes_to(kMmReq).size(), 1);
}

void test_threads() {
  Rig rig;
  CHECK(rig.memory.init(navi21_setup(rig)) == GpuMemoryStatus::kOk);
  CountingTlb tlb;
  rig.memory.set_tlb(&tlb);
  const uint64_t vram_pool = rig.memory.free_vram_bytes();
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &errors, t] {
      for (int i = 0; i < 150; ++i) {
        amd_fw::GpuBuffer b;
        const amd_fw::Placement p = (i + t) % 2 ? amd_fw::Placement::Vram : amd_fw::Placement::Gtt;
        const uint64_t bytes = 4096 * (1 + (i % 3));
        if (!rig.memory.allocate(bytes, 4096, p, &b)) {
          ++errors;
          continue;
        }
        const uint8_t mark = static_cast<uint8_t>(t * 16 + i);
        b.cpu.fill(mark);
        std::this_thread::yield();
        for (uint8_t byte : b.cpu) {
          if (byte != mark) {   // another thread was given the same memory
            ++errors;
            break;
          }
        }
        rig.memory.release(b);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK_EQ(errors.load(), 0);
  CHECK_EQ(rig.memory.live_buffers(), 0);
  CHECK_EQ(rig.memory.free_vram_bytes(), vram_pool);
  CHECK_EQ(rig.memory.free_gart_bytes(), 512 * kMiB);
  CHECK_EQ(tlb.flushes.load(), 4 * 150);   // one per GTT allocation and one per GTT release, half of them GTT
}

// 9.1: the pre-OS frame buffer from D1VGA_CONTROL, HUBP0's viewport height and HUBPREQ0's pitch, at the discovery table's display bases.
void test_preos_framebuffer() {
  Navi2xIdentity id;
  id.display_pipes = 6;
  id.dcn_bases[0] = 0x12;
  id.dcn_bases[1] = 0x100;    // not the usual 0xC0: the bases come from the table
  id.dcn_bases[2] = 0x3500;
  id.dcn_base_count = 3;
  const uint64_t vga = (0x100 + 0x000C) * 4, viewport = (0x3500 + 0x05EA) * 4, pitch = (0x3500 + 0x0607) * 4;
  CHECK_EQ(dcn::kD1VgaControl.offset, 0x000C);
  CHECK_EQ(dcn::kHubp0PriViewportDimension.offset, 0x05EA);
  CHECK_EQ(dcn::kHubpreq0SurfacePitch.offset, 0x0607);
  {
    // VGA mode: the 9 MiB VGA allocation, without reading the pipe.
    Rig rig;
    rig.bar.poke(vga, 0x00000101);   // D1VGA_MODE_ENABLE and D1VGA_TIMING_SELECT
    PreOsFbReport r;
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK(r.measured);
    CHECK(r.vga_mode);
    CHECK_EQ(r.scanout_bytes, 9 * kMiB);
    CHECK_EQ(r.stolen.first_bytes, 9 * kMiB);
    CHECK_EQ(r.stolen.rest_bytes, 0);
    CHECK_EQ(rig.bar.read_count(viewport), 0);
    CHECK_EQ(rig.bar.read_count(pitch), 0);
    CHECK_EQ(rig.bar.write_count(), 0);   // measuring writes nothing
  }
  {
    // A 3840 x 2160 surface: height x pitch x 4, the part past 9 MiB reserved right after it. The other fields of the two registers (the
    // viewport width, the meta pitch) and the other VGA bits do not count.
    Rig rig;
    rig.bar.poke(vga, 0x03010300);   // D1VGA_MODE_ENABLE clear, the other fields set
    rig.bar.poke(viewport, (2160u << 16) | 3840u | 0xC000C000u);
    rig.bar.poke(pitch, (0x1234u << 16) | 3840u | 0xC000C000u);
    PreOsFbReport r;
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK(r.measured);
    CHECK(!r.vga_mode);
    CHECK_EQ(r.viewport_height, 2160);
    CHECK_EQ(r.pitch, 3840);
    CHECK_EQ(r.scanout_bytes, 2160ull * 3840 * 4);
    CHECK_EQ(r.stolen.first_bytes, 9 * kMiB);
    CHECK_EQ(r.stolen.total(), 2160ull * 3840 * 4);
    // A smaller surface lies inside the first 9 MiB.
    rig.bar.poke(viewport, 768u << 16);
    rig.bar.poke(pitch, 1024u);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK_EQ(r.stolen.first_bytes, 768ull * 1024 * 4);
    CHECK_EQ(r.stolen.rest_bytes, 0);
    // Nothing scanned out: nothing kept.
    rig.bar.poke(viewport, 0);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK(r.measured);
    CHECK_EQ(r.stolen.total(), 0);
    // The largest the fields allow, and VRAM that would keep less than 8 MiB: nothing is reserved (AmdgpuCore.md 9.2 step 4).
    rig.bar.poke(viewport, 0x3FFFu << 16);
    rig.bar.poke(pitch, 0x3FFFu);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK_EQ(r.scanout_bytes, 0x3FFFull * 0x3FFF * 4);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 0x3FFFull * 0x3FFF * 4 + 8 * kMiB - 1, &r) == PreOsFbStatus::kOk);
    CHECK_EQ(r.stolen.total(), 0);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 0x3FFFull * 0x3FFF * 4 + 8 * kMiB, &r) == PreOsFbStatus::kOk);
    CHECK_EQ(r.stolen.total(), 0x3FFFull * 0x3FFF * 4);
  }
  {
    // A virtual function, and a headless part: no register is read and nothing kept.
    Rig rig;
    rig.bar.poke(vga, 1);
    PreOsFbReport r;
    CHECK(measure_preos_framebuffer(rig.mmio, id, true, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK(!r.measured);
    CHECK_EQ(r.stolen.total(), 0);
    Navi2xIdentity headless = id;
    headless.display_pipes = 0;
    CHECK(measure_preos_framebuffer(rig.mmio, headless, false, 16 * kGiB, &r) == PreOsFbStatus::kOk);
    CHECK(!r.measured);
    CHECK_EQ(rig.bar.read_count(vga), 0);
  }
  {
    // A display entry without segment 2, and a device that is gone.
    Rig rig;
    Navi2xIdentity short_bases = id;
    short_bases.dcn_base_count = 2;
    PreOsFbReport r;
    CHECK(measure_preos_framebuffer(rig.mmio, short_bases, false, 16 * kGiB, &r) == PreOsFbStatus::kNoBases);
    CHECK_EQ(r.stolen.total(), 0);
    CHECK_EQ(rig.bar.read_count(vga), 0);
    rig.bar.set_dead(true);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kRegisterFault);
    CHECK(!r.measured);
    CHECK_EQ(r.stolen.total(), 0);
    // Only the pipe registers read all ones (the VGA register still answers).
    rig.bar.set_dead(false);
    rig.bar.poke(viewport, 0xFFFFFFFFu);
    CHECK(measure_preos_framebuffer(rig.mmio, id, false, 16 * kGiB, &r) == PreOsFbStatus::kRegisterFault);
    CHECK(!r.measured);
    CHECK_EQ(r.stolen.total(), 0);
    CHECK(preos_fb_status_name(PreOsFbStatus::kNoBases)[0] != '?');
  }
}

}  // namespace

// A resume with VRAM lost: the table and the scratch page written again from the live GTT buffers; and the teardown's shut_down().
void test_restore_and_shut_down() {
  Rig rig;
  GpuMemorySetup s = navi21_setup(rig);
  CHECK(rig.memory.restore_gart() == GpuMemoryStatus::kBadArgument);   // not ready
  CHECK(rig.memory.init(s) == GpuMemoryStatus::kOk);
  CountingTlb tlb;
  rig.memory.set_tlb(&tlb);
  const uint64_t base_live = rig.arena.live_device_allocations();
  amd_fw::GpuBuffer a, b, v;
  CHECK(rig.memory.allocate(2 * 4096, 4096, amd_fw::Placement::Gtt, &a));
  CHECK(rig.memory.allocate(4096, 4096, amd_fw::Placement::Gtt, &b));
  CHECK(rig.memory.allocate(4096, 4096, amd_fw::Placement::Vram, &v));
  const uint64_t ea0 = rig.memory.gart_entry(0), ea1 = rig.memory.gart_entry(1), eb = rig.memory.gart_entry(2);
  CHECK(ea0 != 0 && ea1 != 0 && eb != 0);
  rig.memory.release(a);   // pages 0 and 1 unbound again
  // VRAM lost: garbage in the table and the scratch page.
  for (uint64_t& word : rig.vram) word = 0xA5A5A5A5A5A5A5A5ull;
  const int flushes = tlb.flushes.load();
  const uint64_t hdp = rig.hdp_flushes();
  CHECK(rig.memory.restore_gart() == GpuMemoryStatus::kOk);
  CHECK_EQ(rig.memory.gart_entry(0), 0);
  CHECK_EQ(rig.memory.gart_entry(1), 0);
  CHECK_EQ(rig.memory.gart_entry(2), eb);
  CHECK_EQ(rig.memory.gart_entry(rig.memory.gart_pages() - 1), 0);
  const uint64_t scratch = rig.memory.scratch_page_physical();   // FB_OFFSET 0: the physical address is the VRAM offset
  CHECK_EQ(rig.vram[(scratch + 4096 - 8) / 8], 0);   // the scratch page is clean again (it follows the table)
  CHECK_EQ(tlb.flushes.load(), flushes + 1);
  CHECK(rig.hdp_flushes() > hdp);
  // An unacknowledged flush is reported; the entries are written all the same.
  tlb.answer = false;
  for (uint64_t& word : rig.vram) word = 0;
  CHECK(rig.memory.restore_gart() == GpuMemoryStatus::kNotAnswering);
  CHECK_EQ(rig.memory.gart_entry(2), eb);
  tlb.answer = true;
  // shut_down refuses while buffers are live, then gives the dummy page back.
  CHECK(!rig.memory.shut_down() && rig.memory.ready());
  rig.memory.release(b);
  rig.memory.release(v);
  rig.memory.set_tlb(nullptr);
  CHECK(rig.memory.shut_down());
  CHECK(!rig.memory.ready() && rig.memory.live_buffers() == 0);
  CHECK_EQ(rig.arena.live_device_allocations(), base_live - 1);   // the dummy page went back too
  CHECK(rig.memory.restore_gart() == GpuMemoryStatus::kBadArgument);
  CHECK(rig.memory.init(s) == GpuMemoryStatus::kOk);   // and it opens again
}

int main() {
  test_mc_location();
  test_windows();
  test_bus_window();
  test_init();
  test_init_apu_and_reserve();
  test_init_failures();
  test_vram_buffers();
  test_gtt_buffers();
  test_hub_adapter();
  test_threads();
  test_restore_and_shut_down();
  test_preos_framebuffer();
  if (g_failed) {
    printf("AmdNavi2xGpuMemoryTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xGpuMemoryTest: all passed\n");
  return 0;
}
