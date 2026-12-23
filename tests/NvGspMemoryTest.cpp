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

// The memory GSP-RM is given (GspRm.md 7.1 step 2, 8.4, 8.5, 8.6): paged DMA memory and its radix-3 table (walked back from the level-0
// address as GSP would), the VRAM size registers, the heap formula and its bounds, the booter-chip layout (VGA, GA100 lock, FRTS, the
// pre-scrubbed cap and the AD10x scrubber decision), the FMC sizes, GspFwWprMeta for both versions, the libos argument page, the RM
// arguments, and the log reader. Memory runs out at every allocation of each allocating object.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLibos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRadix3.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspWpr.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20, KiB = 1ull << 10, GiB = 1ull << 30;

uint64_t rd64(uint64_t address) {
  uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(address), 8);
  return v;
}
uint64_t at64(ConstByteView v, uint64_t offset) {
  uint64_t x;
  memcpy(&x, v.data() + offset, 8);
  return x;
}
uint32_t at32(ConstByteView v, uint64_t offset) {
  uint32_t x;
  memcpy(&x, v.data() + offset, 4);
  return x;
}
const NvGspChip& chip(uint16_t id) { return *nv_gsp_chip_by_id(id); }

// --- radix-3

void test_radix3() {
  for (uint64_t chunk : {uint64_t{4096}, 64 * KiB, 2 * MiB}) {
    DmaArena arena(128 * MiB);
    NvGspPagedMemory memory(arena);
    const uint64_t bytes = 3 * MiB + 100;   // 769 pages: two level-2 pages
    CHECK(memory.allocate(bytes, chunk));
    CHECK_EQ(memory.size(), 3 * MiB + 4096);
    CHECK_EQ(memory.page_count(), 769);
    std::vector<uint8_t> data(bytes);
    for (uint64_t i = 0; i < bytes; ++i) data[i] = static_cast<uint8_t>(i * 7 + i / 4096);
    CHECK(memory.write(0, ConstByteView(data.data(), data.size())));
    CHECK(!memory.write(memory.size() - 10, ConstByteView(data.data(), 11)));
    CHECK(!memory.write(UINT64_MAX, ConstByteView(data.data(), 1)));
    std::vector<uint8_t> back(bytes);
    CHECK(memory.read(0, ByteView(back.data(), back.size())) && back == data);

    NvGspRadix3 table(arena);
    CHECK(table.build(memory));
    // Walk it as GSP does: level 0 entry 0 -> level 1 page -> level-2 pages -> data pages; every byte reads back.
    const uint64_t level1 = rd64(table.level0_address());
    for (uint64_t page = 0; page < memory.page_count(); ++page) {
      const uint64_t level2 = rd64(level1 + (page / 512) * 8);
      const uint64_t address = rd64(level2 + (page % 512) * 8);
      CHECK(address == memory.page_address(page) && address % 4096 == 0);
      CHECK(arena.device_range_ok(address, 4096));
      const uint64_t length = page == memory.page_count() - 1 ? bytes - page * 4096 : 4096;
      CHECK(memcmp(reinterpret_cast<const void*>(address), data.data() + page * 4096, length) == 0);
      CHECK_EQ(table.translate(page * 4096 + 17), address + 17);
    }
    CHECK_EQ(rd64(level1 + 2 * 8), 0);   // unused level-1 entries stay zero
    CHECK_EQ(table.translate(memory.size()), 0);
    table.release();
    memory.release();
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
  // Limits.
  DmaArena arena(64 * MiB);
  NvGspPagedMemory memory(arena);
  CHECK(!memory.allocate(0));
  CHECK(!memory.allocate(4096, 100));
  CHECK(!memory.allocate(UINT64_MAX));
  NvGspRadix3 table(arena);
  CHECK(!table.build(memory));   // empty memory
  CHECK(!table.built());

  // Out of memory at every allocation: nothing leaks, nothing half-built.
  for (uint32_t n = 0; n < 40; ++n) {
    DmaArena a(64 * MiB);
    bool done = false;
    {
      NvGspPagedMemory m(a);
      NvGspRadix3 t(a);
      a.fail_after(n);
      const bool ok_m = m.allocate(5 * MiB, 1 * MiB);
      const bool ok_t = ok_m && t.build(m);
      a.clear_failures();
      if (!ok_m) CHECK_EQ(m.size(), 0);
      if (ok_m && !ok_t) CHECK(!t.built());
      done = ok_t;
    }
    CHECK_EQ(a.live_device_allocations(), 0);
    CHECK_EQ(a.live_heap_allocations(), 0);
    if (done) break;
    CHECK(n < 39);
  }
}

// --- VRAM size and inputs (7.1 step 2, 4.3)

void test_vram_inputs() {
  {
    RegisterModel bar0("bar0", 16u << 20);
    bar0.define(0x100ce0).reset_value((2u << 4) | 12u);   // magnitude 2, scale 12: 8 GiB
    CHECK_EQ(nv_gsp_vram_size(bar0, chip(0x164)), 8 * GiB);
    bar0.poke(0x100ce0, (3u << 4) | 11u | (1u << 30));    // 6 GiB with ECC: 15/16
    CHECK_EQ(nv_gsp_vram_size(bar0, chip(0x164)), 6 * GiB / 16 * 15);
    CHECK_EQ(nv_gsp_vram_size(bar0, chip(0x170)), 6 * GiB / 16 * 15);   // GA100 reads the same register
  }
  {
    RegisterModel bar0("bar0", 16u << 20);
    bar0.define(0x1183a4).reset_value(12288);
    CHECK_EQ(nv_gsp_vram_size(bar0, chip(0x174)), 12 * GiB);
    // Display fused off: no VGA workspace read.
    bar0.define(0x820c04).reset_value(1);
    bar0.define(0x625f04).reset_value(0x12345678);
    NvGspFbInputs in = nv_gsp_read_fb_inputs(bar0, chip(0x174));
    CHECK(!in.display_present && in.vga_workspace == 0);
    bar0.poke(0x820c04, 0);
    in = nv_gsp_read_fb_inputs(bar0, chip(0x174));
    CHECK(in.display_present && in.vga_workspace == 0x12345678 && in.fb_size == 12 * GiB);
    CHECK(!nv_gsp_display_present(bar0, chip(0x180)));   // GH100 has no display engine
  }
  {
    RegisterModel bar0("bar0", 16u << 20);
    bar0.define(0x021c04).reset_value(1);
    CHECK(!nv_gsp_display_present(bar0, chip(0x162)));    // Turing reads its own fuse register
    bar0.poke(0x021c04, 0);
    CHECK(nv_gsp_display_present(bar0, chip(0x162)));
  }
  {
    RegisterModel bar0("bar0", 16u << 20);
    bar0.define(0x100ce0).reset_value((5u << 4) | 13u);   // 40 GiB
    bar0.define(0x1fa7c8).reset_value(1);
    bar0.define(0x1fa82c).reset_value(0x0123456u << 4);
    bar0.define(0x1fa830).reset_value(0x0123460u << 4);
    const NvGspFbInputs in = nv_gsp_read_fb_inputs(bar0, chip(0x170));
    CHECK(in.mmu_lock && in.mmu_lock_lo == (0x0123456ull << 12) && in.mmu_lock_hi == (0x0123460ull << 12));
    CHECK(!in.display_present);
  }
}

// --- heap (8.5.1)

void test_heap() {
  const NvGspChip& ad104 = chip(0x194);
  CHECK_EQ(nv_gsp_heap_formula(ad104, NvGspVersion::R570, 8 * GiB), 127 * MiB);   // the document's worked example
  CHECK_EQ(nv_gsp_heap_formula(ad104, NvGspVersion::R535, 8 * GiB), 125 * MiB);
  CHECK_EQ(nv_gsp_heap_formula(chip(0x164), NvGspVersion::R535, 8 * GiB), 105 * MiB);
  CHECK_EQ(nv_gsp_heap_formula(chip(0x1a0), NvGspVersion::R570, 96 * GiB), (22 + 14 + 9 + 96) * MiB);
  CHECK_EQ(nv_gsp_heap_formula(ad104, NvGspVersion::R570, 8 * GiB + 1), 127 * MiB);   // 9 GiB rounded: 864 KiB -> 1 MiB
  CHECK_EQ(nv_gsp_heap_formula(ad104, NvGspVersion::R570, 11 * GiB), 128 * MiB);      // 1056 KiB -> 2 MiB
  CHECK_EQ(nv_gsp_heap_size(ad104, NvGspVersion::R570, 8 * GiB), 127 * MiB);
  // Overrides are clamped to [minimum, maximum].
  CHECK_EQ(nv_gsp_heap_size(ad104, NvGspVersion::R570, 8 * GiB, 10), 88 * MiB);
  CHECK_EQ(nv_gsp_heap_size(ad104, NvGspVersion::R535, 8 * GiB, 10), 84 * MiB);
  CHECK_EQ(nv_gsp_heap_size(ad104, NvGspVersion::R570, 8 * GiB, 1000), 280 * MiB);
  CHECK_EQ(nv_gsp_heap_size(ad104, NvGspVersion::R535, 8 * GiB, 1000), 276 * MiB);
  CHECK_EQ(nv_gsp_heap_size(chip(0x164), NvGspVersion::R570, 8 * GiB, 1000), 256 * MiB);
  CHECK_EQ(nv_gsp_heap_size(chip(0x164), NvGspVersion::R570, 8 * GiB, 1), 64 * MiB);
  CHECK_EQ(nv_gsp_heap_size(ad104, NvGspVersion::R570, 8 * GiB, 200), 200 * MiB);
}

// --- booter layout (8.5.2, 8.5.4)

void test_booter_layout() {
  const uint64_t fb = 8 * GiB;
  NvGspFbInputs in;
  in.fb_size = fb;
  NvGspWprLayout l;
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK(l.host_placed);
  CHECK_EQ(l.vga_workspace_offset, fb - MiB);
  CHECK_EQ(l.vga_workspace_size, MiB);
  CHECK_EQ(l.gsp_fw_wpr_end, fb - MiB);
  CHECK_EQ(l.frts_offset, fb - 2 * MiB);
  CHECK_EQ(l.frts_size, MiB);
  CHECK_EQ(l.boot_bin_offset, fb - 2 * MiB - 8 * KiB);
  CHECK_EQ(l.rm_image_offset, fb - 18 * MiB - 64 * KiB);
  CHECK_EQ(l.heap_size, 127 * MiB);
  CHECK_EQ(l.heap_offset, fb - 146 * MiB);
  CHECK_EQ(l.wpr2_start, fb - 147 * MiB);
  CHECK_EQ(l.wpr2_end, fb - MiB);
  CHECK_EQ(l.non_wpr_heap_offset, fb - 148 * MiB);
  CHECK_EQ(l.non_wpr_heap_size, MiB);
  CHECK(!l.heap_capped && !l.needs_scrubber);

  // VGA workspace from the register: a base at or above the default is taken, a lower one becomes fb - 128 KiB.
  in.display_present = true;
  in.vga_workspace = static_cast<uint32_t>(((fb - 512 * KiB) >> 16) << 8) | 8u;
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vga_workspace_offset, fb - 512 * KiB);
  CHECK_EQ(l.gsp_fw_wpr_end, fb - 512 * KiB);
  in.vga_workspace = static_cast<uint32_t>(((fb - 4 * MiB) >> 16) << 8) | 8u;
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vga_workspace_offset, fb - 128 * KiB);
  CHECK_EQ(l.vga_workspace_size, 128 * KiB);
  in.vga_workspace &= ~8u;   // bit 3 clear: the default
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vga_workspace_offset, fb - MiB);
  in.vga_workspace = 0xffffff08u;   // a base above VRAM: the default
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vga_workspace_offset, fb - MiB);
  in.display_present = false;

  // GA100: no FRTS, VBIOS address lowered to the MMU lock.
  NvGspFbInputs a100;
  a100.fb_size = 40 * GiB;
  a100.mmu_lock = true;
  a100.mmu_lock_lo = 40 * GiB - 4 * MiB - 4096;
  a100.mmu_lock_hi = 40 * GiB - 2 * MiB;
  CHECK(nv_gsp_compute_booter_layout(chip(0x170), NvGspVersion::R570, a100, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vbios_address, 40 * GiB - 4 * MiB - 4096);
  CHECK_EQ(l.gsp_fw_wpr_end, 40 * GiB - 4 * MiB - 128 * KiB);
  CHECK_EQ(l.frts_size, 0);
  CHECK_EQ(l.frts_offset, l.gsp_fw_wpr_end);
  CHECK_EQ(l.wpr2_end, l.gsp_fw_wpr_end);
  a100.mmu_lock_hi = a100.mmu_lock_lo - 1;   // hi < lo: ignored
  CHECK(nv_gsp_compute_booter_layout(chip(0x170), NvGspVersion::R570, a100, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vbios_address, 40 * GiB - MiB);
  a100.mmu_lock = false;
  a100.mmu_lock_hi = 40 * GiB;
  CHECK(nv_gsp_compute_booter_layout(chip(0x170), NvGspVersion::R570, a100, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.vbios_address, 40 * GiB - MiB);
  // GA100 has no pre-scrubbed limit: a 256 MiB heap stays.
  CHECK(nv_gsp_compute_booter_layout(chip(0x170), NvGspVersion::R570, a100, 0x2000, 16 * MiB, 256, &l) == NvGspLayoutError::None);
  CHECK(l.heap_size == 256 * MiB && !l.heap_capped);

  // The pre-scrubbed cap (8.5.4 step 1): 570 = 256 - (pre 2 + post 19) = 235 MiB; 535 = 256 MiB - (18 MiB + 64 KiB).
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 256, &l) == NvGspLayoutError::None);
  CHECK(l.heap_capped && l.heap_size == 235 * MiB);
  CHECK(fb - l.gsp_fw_rsvd_start() <= 256 * MiB);
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R535, in, 0x2000, 16 * MiB, 256, &l) == NvGspLayoutError::None);
  CHECK(l.heap_capped && l.heap_size == 256 * MiB - 18 * MiB - 64 * KiB);
  CHECK(nv_gsp_compute_booter_layout(chip(0x162), NvGspVersion::R535, in, 0x2000, 16 * MiB, 256, &l) == NvGspLayoutError::None);
  CHECK(l.heap_capped);
  // AD10x with 535.113.01 has no scrubber image: capped too.
  CHECK(nv_gsp_compute_booter_layout(chip(0x194), NvGspVersion::R535, in, 0x2000, 16 * MiB, 276, &l) == NvGspLayoutError::None);
  CHECK(l.heap_capped && !l.needs_scrubber);
  // AD10x with 570.144: not capped; the scrubber runs when the reservation passes 256 MiB.
  CHECK(nv_gsp_compute_booter_layout(chip(0x194), NvGspVersion::R570, in, 0x2000, 16 * MiB, 280, &l) == NvGspLayoutError::None);
  CHECK(!l.heap_capped && l.heap_size == 280 * MiB && l.needs_scrubber);
  CHECK(nv_gsp_compute_booter_layout(chip(0x194), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK(!l.needs_scrubber);
  // An RM image too large for the pre-scrubbed area.
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 300 * MiB, 0, &l) == NvGspLayoutError::ReservationTooLarge);
  // VRAM too small for the layout, at every size: never wraps.
  for (uint64_t size : {uint64_t{0}, 512 * KiB, 1 * MiB, 2 * MiB, 20 * MiB, 64 * MiB}) {
    NvGspFbInputs small;
    small.fb_size = size;
    const NvGspLayoutError e = nv_gsp_compute_booter_layout(chip(0x170), NvGspVersion::R570, small, 0x2000, 16 * MiB, 0, &l);
    CHECK(e == NvGspLayoutError::VramTooSmall);
  }
}

// --- FMC layout (8.5.3)

void test_fmc_layout() {
  NvGspFbInputs in;
  in.fb_size = 96 * GiB;
  NvGspWprLayout l;
  CHECK(nv_gsp_compute_fmc_layout(chip(0x180), in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK(!l.host_placed);
  CHECK_EQ(l.non_wpr_heap_size, 2 * MiB);
  CHECK_EQ(l.pmu_reserved_size, 0);
  CHECK_EQ(l.frts_size, MiB);
  CHECK_EQ(l.vga_workspace_size, 128 * KiB);
  CHECK_EQ(l.heap_size, (22 + 14 + 9 + 96) * MiB);
  CHECK_EQ(nv_gsp_fmc_frts_vidmem_offset(chip(0x180), l), 2 * MiB);
  CHECK(nv_gsp_compute_fmc_layout(chip(0x1a0), in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.pmu_reserved_size, 0x1820000);
  CHECK_EQ(nv_gsp_fmc_frts_vidmem_offset(chip(0x1a0), l), 28 * MiB);
  CHECK(nv_gsp_compute_fmc_layout(chip(0x1b2), in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  CHECK_EQ(l.non_wpr_heap_size, 2 * MiB + 128 * KiB);
  CHECK_EQ(nv_gsp_fmc_frts_vidmem_offset(chip(0x1b2), l), 28 * MiB);
  in.fb_size = 0;
  CHECK(nv_gsp_compute_fmc_layout(chip(0x1b2), in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::VramTooSmall);
}

// --- GspFwWprMeta

void test_wpr_meta() {
  NvGspFbInputs in;
  in.fb_size = 8 * GiB;
  NvGspWprLayout l;
  CHECK(nv_gsp_compute_booter_layout(chip(0x174), NvGspVersion::R570, in, 0x2000, 16 * MiB, 0, &l) == NvGspLayoutError::None);
  NvGspWprMetaSources s;
  s.radix3_address = 0x11000;
  s.radix3_bytes = 16 * MiB;
  s.bootloader_address = 0x22000;
  s.bootloader_bytes = 0x2000;
  s.bootloader_code_offset = 0x100;
  s.bootloader_data_offset = 0x1100;
  s.bootloader_manifest_offset = 0x1800;
  s.signature_address = 0x33000;
  s.signature_bytes = 0x1000;
  std::vector<uint8_t> page(300, 0xee);
  nv_gsp_fill_wpr_meta(NvGspVersion::R570, l, s, ByteView(page.data(), page.size()));
  const ConstByteView m(page.data(), page.size());
  // Offsets written out by hand from R570Structures.md (not through the generated header).
  CHECK_EQ(at64(m, 0x00), 0xdc3aae21371a60b3ull);
  CHECK_EQ(at64(m, 0x08), 1);
  CHECK_EQ(at64(m, 0x10), 0x11000);
  CHECK_EQ(at64(m, 0x18), 16 * MiB);
  CHECK_EQ(at64(m, 0x20), 0x22000);
  CHECK_EQ(at64(m, 0x28), 0x2000);
  CHECK_EQ(at64(m, 0x30), 0x100);
  CHECK_EQ(at64(m, 0x38), 0x1100);
  CHECK_EQ(at64(m, 0x40), 0x1800);
  CHECK_EQ(at64(m, 0x48), 0x33000);
  CHECK_EQ(at64(m, 0x50), 0x1000);
  CHECK_EQ(at64(m, 0x58), l.non_wpr_heap_offset);
  CHECK_EQ(at64(m, 0x60), l.non_wpr_heap_offset);
  CHECK_EQ(at64(m, 0x68), MiB);
  CHECK_EQ(at64(m, 0x70), l.wpr2_start);
  CHECK_EQ(at64(m, 0x78), l.heap_offset);
  CHECK_EQ(at64(m, 0x80), 127 * MiB);
  CHECK_EQ(at64(m, 0x88), l.rm_image_offset);
  CHECK_EQ(at64(m, 0x90), l.boot_bin_offset);
  CHECK_EQ(at64(m, 0x98), l.frts_offset);
  CHECK_EQ(at64(m, 0xa0), MiB);
  CHECK_EQ(at64(m, 0xa8), l.gsp_fw_wpr_end);
  CHECK_EQ(at64(m, 0xb0), 8 * GiB);
  CHECK_EQ(at64(m, 0xb8), l.vga_workspace_offset);
  CHECK_EQ(at64(m, 0xc0), l.vga_workspace_size);
  for (uint32_t o = 0xc8; o < 0x100; o += 8) CHECK_EQ(at64(m, o), 0);
  CHECK(page[256] == 0xee && page[299] == 0xee);   // nothing past the structure

  // FMC chips: sizes only, pmuReservedSize at 0xf4.
  NvGspWprLayout f;
  in.fb_size = 96 * GiB;
  CHECK(nv_gsp_compute_fmc_layout(chip(0x1b2), in, 0x2000, 16 * MiB, 0, &f) == NvGspLayoutError::None);
  nv_gsp_fill_wpr_meta(NvGspVersion::R570, f, s, ByteView(page.data(), page.size()));
  CHECK_EQ(at64(m, 0x58), 0);
  CHECK_EQ(at64(m, 0x60), 0);
  CHECK_EQ(at64(m, 0x68), 2 * MiB + 128 * KiB);
  CHECK_EQ(at64(m, 0x80), f.heap_size);
  CHECK_EQ(at64(m, 0x98), 0);
  CHECK_EQ(at64(m, 0xa0), MiB);
  CHECK_EQ(at64(m, 0xb0), 0);
  CHECK_EQ(at64(m, 0xc0), 128 * KiB);
  CHECK_EQ(at32(m, 0xf4), 0x1820000);
  CHECK_EQ(page[0xf1], 0);   // flags
  // 535: no pmuReservedSize (0xf1..0xf7 are padding).
  nv_gsp_fill_wpr_meta(NvGspVersion::R535, f, s, ByteView(page.data(), page.size()));
  CHECK_EQ(at32(m, 0xf4), 0);
}

// --- libos arguments (8.6)

void test_libos() {
  CHECK_EQ(nv_gsp_libos_id8(StringView("LOGRM")), 0x4c4f47524dull);
  CHECK_EQ(nv_gsp_libos_id8(StringView("LOGINIT")), 0x4c4f47494e4954ull);
  CHECK_EQ(nv_gsp_libos_id8(StringView("RMARGS")), 0x524d41524753ull);

  DmaArena arena(64 * MiB);
  NvGspLibos libos(arena);
  CHECK(libos.allocate());
  const ConstByteView page = libos.arguments();
  const char* names[] = {"LOGINIT", "LOGINTR", "LOGRM", "RMARGS"};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t base = i * 32;
    CHECK_EQ(at64(page, base), nv_gsp_libos_id8(StringView(names[i])));
    const uint64_t pa = at64(page, base + 8), size = at64(page, base + 16);
    CHECK_EQ(size, i < 3 ? 64 * KiB : 4096);
    CHECK(arena.device_range_ok(pa, size));
    CHECK(page[base + 24] == 1 && page[base + 25] == 1);
    for (uint32_t p = 26; p < 32; ++p) CHECK(page[base + p] == 0);
    if (i < 3) {
      CHECK_EQ(rd64(pa), 0);   // put
      for (uint64_t k = 0; k < 16; ++k) CHECK_EQ(rd64(pa + 8 + k * 8), pa + k * 4096);
    }
  }
  for (uint32_t b = 4 * 32; b < 5 * 32; ++b) CHECK(page[b] == 0);   // terminator
  CHECK_EQ(at64(page, 3 * 32 + 8), libos.rm_arguments_address());

  // RM arguments, cold boot and resume, both versions.
  NvGspQueueGeometry q{0x123000, 129, 0x1000, 0x41000};
  libos.write_rm_arguments(NvGspVersion::R535, q, false);
  ConstByteView a = libos.rm_arguments();
  CHECK_EQ(at64(a, 0x00), 0x123000);
  CHECK_EQ(at32(a, 0x08), 129);
  CHECK_EQ(at64(a, 0x10), 0x1000);
  CHECK_EQ(at64(a, 0x18), 0x41000);
  CHECK_EQ(at32(a, 0x30), 0);   // srInit.oldLevel
  libos.write_rm_arguments(NvGspVersion::R535, q, true);
  CHECK_EQ(at32(a, 0x30), 3);
  CHECK_EQ(at32(a, 0x34), 0);
  CHECK_EQ(a[0x38], 1);
  libos.write_rm_arguments(NvGspVersion::R570, q, true);
  CHECK_EQ(at32(a, 0x20), 3);
  CHECK_EQ(at32(a, 0x24), 5);
  CHECK_EQ(a[0x28], 1);
  CHECK_EQ(a[0x30], 1);   // bDmemStack
  CHECK_EQ(at32(a, 0x08), 129);
  libos.write_rm_arguments(NvGspVersion::R570, q, false);
  CHECK_EQ(at32(a, 0x20), 0);
  CHECK_EQ(a[0x28], 0);
  CHECK_EQ(a[0x30], 1);

  libos.release();
  CHECK_EQ(arena.live_device_allocations(), 0);
  for (uint32_t n = 0; n < 10; ++n) {
    DmaArena a2(64 * MiB);
    bool ok;
    {
      NvGspLibos l(a2);
      a2.fail_after(n);
      ok = l.allocate();
      a2.clear_failures();
      CHECK(ok == l.allocated());
    }
    CHECK_EQ(a2.live_device_allocations(), 0);
    if (ok) break;
    CHECK(n < 9);
  }
}

// --- log reader (8.6.1)

void test_log_reader() {
  std::vector<uint64_t> ring(1 + 7, 0);   // N = 7
  auto log = [&] { return ConstByteView(reinterpret_cast<const uint8_t*>(ring.data()), ring.size() * 8); };
  uint64_t put = 0;
  auto write = [&](uint64_t value) {
    ring[1 + put % 7] = value;
    ++put;
    ring[0] = put;
  };
  DmaArena arena;
  ByteBuffer out(arena);
  NvGspLogReader reader;
  bool lost = true;
  CHECK(reader.read_new(log(), out, &lost) && out.size() == 0 && !lost);
  for (uint64_t v = 1; v <= 5; ++v) write(v);
  CHECK(reader.read_new(log(), out, &lost) && !lost && out.size() == 40);
  for (uint64_t k = 0; k < 5; ++k) CHECK_EQ(at64(out.view(), k * 8), k + 1);
  out.clear();
  for (uint64_t v = 6; v <= 20; ++v) write(v);   // 15 more: 8 overwritten
  CHECK(reader.read_new(log(), out, &lost) && lost && out.size() == 56);
  for (uint64_t k = 0; k < 7; ++k) CHECK_EQ(at64(out.view(), k * 8), 14 + k);
  CHECK_EQ(NvGspLogReader::put(log()), 20);
  // GSP restarted its log: put went backwards.
  out.clear();
  put = 0;
  write(99);
  CHECK(reader.read_new(log(), out, &lost) && !lost && out.size() == 8 && at64(out.view(), 0) == 99);
  // A buffer too small to hold a ring.
  CHECK(reader.read_new(log().first(8), out, &lost));
  CHECK_EQ(NvGspLogReader::put(log().first(8)), 0);
  // Output that cannot grow.
  write(100);
  DmaArena full;
  ByteBuffer none(full);
  full.fail_after(0);
  NvGspLogReader r2;
  CHECK(!r2.read_new(log(), none, &lost));
}

}  // namespace

int main() {
  test_radix3();
  test_vram_inputs();
  test_heap();
  test_booter_layout();
  test_fmc_layout();
  test_wpr_meta();
  test_libos();
  test_log_reader();
  if (g_failed) {
    printf("NvGspMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspMemoryTest: all passed\n");
  return 0;
}
