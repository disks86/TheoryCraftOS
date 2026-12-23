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

// Host test of the ir3 sizes and limits (AdrenoIr3Layout) and of the generated stage-register table, with values worked out by hand from
// docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 5.3, 5.4, 9.1, 9.2, 9.3 and 9.5.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3StageRegisters.hpp"

using namespace hardware;
using drivertest::DmaArena;
using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

void test_object_layout() {
  const ChipInfo a330 = chip(0x03030000), a630 = chip(0x06030001);
  // A3xx: units of 4 instructions, constants uploaded in 8 vec4 (128 bytes).
  // 10 instructions: instrlen 3, padded 12 < 10 + 4 = 14 -> 14 * 8 = 112 bytes; constants at 128; total aligned to 32.
  Optional<ObjectLayout> l = object_layout(a330, 10, 20);
  CHECK(l.has_value());
  CHECK_EQ(l.value().instrlen, 3);
  CHECK_EQ(l.value().code_bytes, 112);
  CHECK_EQ(l.value().const_offset, 128);
  CHECK_EQ(l.value().total_bytes, 160);   // 148 -> 160
  // A6xx: units of 16. 16 instructions: 16 < 20 -> 160 bytes, constants at 192 (64-byte unit), total 256 (128-byte units).
  l = object_layout(a630, 16, 0);
  CHECK_EQ(l.value().instrlen, 1);
  CHECK_EQ(l.value().code_bytes, 160);
  CHECK_EQ(l.value().const_offset, 192);
  CHECK_EQ(l.value().total_bytes, 256);
  // 12 instructions: one unit of 16 >= 16 -> 128 bytes; constants at 128; 64 bytes of data -> 192 -> 256.
  l = object_layout(a630, 12, 64);
  CHECK_EQ(l.value().instrlen, 1);
  CHECK_EQ(l.value().code_bytes, 128);
  CHECK_EQ(l.value().const_offset, 128);
  CHECK_EQ(l.value().total_bytes, 256);
  l = object_layout(a630, 33, 0);
  CHECK_EQ(l.value().instrlen, 3);
  CHECK_EQ(l.value().code_bytes, 384);
  CHECK(!object_layout(a630, 0, 0).has_value());
  CHECK(!object_layout(a630, 0xFFFFFFFFu, 0xFFFFFFFFu).has_value());   // does not fit in 32 bits
  CHECK(!object_layout(ChipInfo{}, 4, 0).has_value());
}

void test_write_object() {
  DmaArena arena;
  const ChipInfo a630 = chip(0x06030001);
  const uint64_t code[] = {0x4010000000020001ull, 0x0300000000000000ull};
  const uint8_t consts[] = {1, 2, 3, 4, 5};
  {
    ByteBuffer out(arena);
    CHECK(out.put32(0xAABBCCDD));   // the object is appended after what is there
    ObjectLayout layout;
    CHECK(write_object(a630, ArrayView<const uint64_t>(code), ConstByteView(consts, 5), out, &layout));
    CHECK_EQ(out.size(), 4 + layout.total_bytes);
    CHECK_EQ(layout.code_bytes, 128);
    CHECK_EQ(layout.total_bytes, 256);
    const ConstByteView v = out.view().subview(4);
    CHECK_EQ(v[0], 0x01);
    CHECK_EQ(v[3], 0x00);
    CHECK_EQ(v[4], 0x00);
    CHECK_EQ(v[6], 0x10);
    CHECK_EQ(v[7], 0x40);   // the low dword first, little-endian
    CHECK_EQ(v[15], 0x03);
    for (uint32_t i = 16; i < layout.const_offset; ++i) CHECK_EQ(v[i], 0);   // nop padding
    for (uint32_t i = 0; i < 5; ++i) CHECK_EQ(v[layout.const_offset + i], consts[i]);
    for (uint32_t i = layout.const_offset + 5; i < layout.total_bytes; ++i) CHECK_EQ(v[i], 0);
  }
  // Memory running out at every allocation leaves nothing behind.
  for (uint32_t n = 0; n < 8; ++n) {
    const uint64_t before = arena.live_heap_allocations();
    {
      ByteBuffer out(arena);
      arena.fail_after(n);
      (void)write_object(a630, ArrayView<const uint64_t>(code), ConstByteView(consts, 5), out, nullptr);
      arena.fail_after(UINT32_MAX);
    }
    CHECK_EQ(arena.live_heap_allocations(), before);
  }
  ByteBuffer out(arena);
  CHECK(!write_object(a630, ArrayView<const uint64_t>(), ConstByteView(), out, nullptr));
  CHECK_EQ(out.size(), 0);
}

void test_private_memory() {
  const ChipInfo a630 = chip(0x06030001);   // 2048 fibers per SP, 2 SPs
  // 100 bytes per fiber -> 512 -> 512; per SP 512 * 2048 = 1 MiB; MEMSIZEPERITEM 1; TOTALPVTMEMSIZE 256; stack offset 512.
  Optional<PrivateMemory> m = private_memory(a630, 100, false);
  CHECK(m.has_value());
  CHECK_EQ(m.value().per_fiber_bytes, 512);
  CHECK_EQ(m.value().per_sp_bytes, 1024 * 1024);
  CHECK_EQ(m.value().total_bytes, 2 * 1024 * 1024);
  CHECK_EQ(m.value().mem_size_per_item, 1);
  CHECK_EQ(m.value().total_pvt_mem_size, 256);
  CHECK_EQ(m.value().stack_offset, 512);
  // 1100 bytes -> 1536 -> next power of two 2048.
  m = private_memory(a630, 1100, false);
  CHECK_EQ(m.value().per_fiber_bytes, 2048);
  CHECK_EQ(m.value().mem_size_per_item, 4);
  // 0 bytes: nothing.
  m = private_memory(a630, 0, true);
  CHECK(m.has_value() && m.value().total_bytes == 0 && m.value().per_wave_layout);
  // A8xx gen1 doubles the per-SP size in the per-wave layout only (QCTDD10982019).
  const ChipInfo a830 = chip(0x44050001);   // 4096 fibers per SP, 6 SPs
  const PrivateMemory fiber = private_memory(a830, 512, false).value();
  const PrivateMemory wave = private_memory(a830, 512, true).value();
  CHECK_EQ(fiber.per_sp_bytes, 2 * 1024 * 1024);
  CHECK_EQ(wave.per_sp_bytes, 4 * 1024 * 1024);
  CHECK_EQ(wave.total_bytes, 6ull * 4 * 1024 * 1024);
  CHECK(wave.per_wave_layout);
  CHECK_EQ(private_memory(chip(0x44050a31), 512, true).value().per_sp_bytes, 2 * 1024 * 1024);   // gen2: not doubled
  // A3xx rounds to 128 bytes.
  CHECK_EQ(private_memory(chip(0x03030000), 100, false).value().per_fiber_bytes, 128);
  // Field overflow: MEMSIZEPERITEM is 8 bits (per fiber < 128 KiB).
  CHECK(private_memory(a630, 64 * 1024, false).has_value());
  CHECK(!private_memory(a630, 128 * 1024, false).has_value());
  CHECK(!private_memory(a630, 0xFFFFFFFFu, false).has_value());
  ChipInfo no_sps = a630;
  no_sps.sp_count = 0;
  CHECK(!private_memory(no_sps, 64, false).has_value());
  CHECK(choose_per_wave_layout(Stage::Compute, 4));
  CHECK(!choose_per_wave_layout(Stage::Compute, 8));
  CHECK(!choose_per_wave_layout(Stage::Fragment, 4));
  CHECK_EQ(hw_stack_size_per_thread(0).value(), 0);
  CHECK_EQ(hw_stack_size_per_thread(5).value(), 2);
  CHECK_EQ(hw_stack_size_per_thread(1020).value(), 255);
  CHECK(!hw_stack_size_per_thread(1021).has_value());
}

void test_shared_size() {
  const ChipInfo a630 = chip(0x06030001), a610 = chip(0x06010000);
  CHECK_EQ(shared_size_field(a630, 0).value(), 1);
  CHECK_EQ(shared_size_field(a630, 1024).value(), 1);
  CHECK_EQ(shared_size_field(a630, 2048).value(), 1);
  CHECK_EQ(shared_size_field(a630, 2049).value(), 2);
  CHECK_EQ(shared_size_field(a630, 32 * 1024).value(), 31);
  CHECK(!shared_size_field(a630, 32 * 1024 + 1).has_value());
  CHECK(!shared_size_field(a610, 16 * 1024 + 1).has_value());   // 16 KiB part
  CHECK_EQ(shared_size_bytes(0), 32 * 1024);
  CHECK_EQ(shared_size_bytes(1), 2 * 1024);
  CHECK_EQ(shared_size_bytes(31), 32 * 1024);
  for (uint32_t bytes = 0; bytes <= 32 * 1024; bytes += 97) CHECK(shared_size_bytes(shared_size_field(a630, bytes).value()) >= bytes);
}

void test_branch_stack_and_occupancy() {
  const ChipInfo a330 = chip(0x03030000), a630 = chip(0x06030001), a650 = chip(0x06050002), a830 = chip(0x44050001);
  CHECK_EQ(branch_stack_field(a330, 7), 7);
  CHECK_EQ(branch_stack_field(a630, 7), 8);
  CHECK_EQ(branch_stack_field(a630, 100), 64);
  CHECK_EQ(branch_stack_field(a630, 0), 0);
  // A630: budget 96, granularity 2. 10 registers: (96 / 10) * 2 = 18 -> 16. 24 registers: 4 * 2 = 8. Double wave 24: (96 / 48) * 2 = 4.
  OccupancyInput in;
  in.full_regs_vec4 = 10;
  CHECK_EQ(occupancy(a630, in).waves, 16);
  in.full_regs_vec4 = 24;
  CHECK_EQ(occupancy(a630, in).waves, 8);
  in.double_wave = true;
  CHECK_EQ(occupancy(a630, in).waves, 4);
  in.double_wave = false;
  in.full_regs_vec4 = 0;   // treated as 1
  CHECK_EQ(occupancy(a630, in).waves, 16);
  // Branch stack: 256 per SP / 32 per wave = 8.
  in.full_regs_vec4 = 4;
  in.branch_stack = 32;
  CHECK_EQ(occupancy(a630, in).waves, 8);
  // A8xx dual-wave dispatch: 512 / 32 = 16; wave pairs round down to even.
  CHECK_EQ(occupancy(a830, in).waves, 16);
  in.branch_stack = 0;
  in.full_regs_vec4 = 40;   // (96 / 40) * 2 = 4
  in.wave_pair = true;
  CHECK_EQ(occupancy(a830, in).waves, 4);
  in.full_regs_vec4 = 32;   // 3 * 2 = 6
  CHECK_EQ(occupancy(a830, in).waves, 6);
  in.full_regs_vec4 = 48;   // 2 * 2 = 4
  CHECK_EQ(occupancy(a830, in).waves, 4);
  // A3xx with 48 registers: (96 / 48) * 2 = 4; the wave pair does not apply outside A8xx.
  CHECK_EQ(occupancy(a330, in).waves, 4);
  // Compute shared memory: 10 KiB per group, 32 KiB per SP -> 3 groups; a group of 256 fibers is 4 waves of 64 -> 12.
  OccupancyInput cs;
  cs.stage = Stage::Compute;
  cs.full_regs_vec4 = 4;
  cs.shared_bytes = 10 * 1024;
  cs.workgroup_size = 256;
  Occupancy o = occupancy(a630, cs);
  CHECK_EQ(o.waves_per_workgroup, 4);
  CHECK_EQ(o.waves, 12);
  // A barrier with a group larger than what fits cannot run: 40 registers -> (96/40)*2 = 4 waves, group of 512 fibers = 8 waves.
  cs.shared_bytes = 0;
  cs.full_regs_vec4 = 40;
  cs.workgroup_size = 512;
  cs.uses_barrier = true;
  CHECK_EQ(occupancy(a630, cs).waves, 0);
  cs.uses_barrier = false;
  CHECK_EQ(occupancy(a630, cs).waves, 4);
  // Round-robin erratum (A650: gen3): at most 8 waves; registers raised to at least 96 / ((8 / 2) * 1 + 1) + 1 = 20.
  OccupancyInput rr;
  rr.stage = Stage::Compute;
  rr.full_regs_vec4 = 4;
  rr.needs_forward_progress = true;
  o = occupancy(a650, rr);
  CHECK_EQ(o.full_regs_vec4, 64 / 5 + 1);   // A650 budget 64: 64 / 5 + 1 = 13
  CHECK(o.waves <= 8);
  CHECK_EQ(o.waves, (64 / 13) * 2);
  o = occupancy(a630, rr);                  // A630 has no erratum
  CHECK_EQ(o.full_regs_vec4, 4);
  CHECK_EQ(o.waves, 16);
  // Double wave possible.
  CHECK(double_wave_possible(a630, Stage::Fragment, 48, 0));
  CHECK(!double_wave_possible(a630, Stage::Fragment, 49, 0));
  CHECK(!double_wave_possible(a630, Stage::Vertex, 4, 0));
  CHECK(!double_wave_possible(a630, Stage::Compute, 4, 65));
  CHECK(!double_wave_possible(chip(0x06010000), Stage::Compute, 4, 0));   // A610
  CHECK(!double_wave_possible(a830, Stage::Fragment, 4, 0));                // A8xx: dual-wave dispatch instead
}

void test_compute_constants() {
  const ChipInfo a630 = chip(0x06030001), a730 = chip(0x07030001), a530 = chip(0x05030000);
  // A630: lb = 256*16*2 + 32K = 40960. Shared 32 KiB: (40960 - 32768) / 2 / 16 = 256 = the limit.
  CHECK_EQ(compute_constant_limit(a630, 32 * 1024), 256);
  CHECK_EQ(compute_constant_limit(a630, 0xFFFFFFFFu), 256);
  // A730: lb 40 KiB. Shared 0: 40960/2/16 = 1280 -> 512 (the limit). Shared 32 KiB: 256. Shared 34 KiB: 192. 36 KiB: 128. 38 KiB: 0.
  CHECK_EQ(compute_constant_limit(a730, 0), 512);
  CHECK_EQ(compute_constant_limit(a730, 32 * 1024), 256);
  CHECK_EQ(compute_constant_limit(a730, 34 * 1024), 192);
  CHECK_EQ(compute_constant_limit(a730, 35 * 1024), 128);   // 160 quantised down
  CHECK_EQ(compute_constant_limit(a730, 38 * 1024), 0);
  CHECK_EQ(compute_constant_limit(a730, 40 * 1024), 0);
  CHECK_EQ(compute_constant_limit(a530, 0), 0);   // no local buffer before A6xx
  CHECK_EQ(constant_ram_mode(a730, 0).value(), 0);
  CHECK_EQ(constant_ram_mode(a730, 128).value(), 0);
  CHECK_EQ(constant_ram_mode(a730, 129).value(), 1);
  CHECK_EQ(constant_ram_mode(a730, 192).value(), 1);
  CHECK_EQ(constant_ram_mode(a730, 193).value(), 2);
  CHECK_EQ(constant_ram_mode(a730, 256).value(), 2);
  CHECK_EQ(constant_ram_mode(a730, 257).value(), 3);
  CHECK(!constant_ram_mode(a730, 513).has_value());
  CHECK(!constant_ram_mode(a630, 257).has_value());   // CONSTLEN_512 not on A6xx
  CHECK_EQ(constant_ram_mode(a630, 256).value(), 2);
  CHECK(!constant_ram_mode(a530, 4).has_value());
}

void test_constlen() {
  const ChipInfo a330 = chip(0x03030000), a530 = chip(0x05030000), a630 = chip(0x06030001), a730 = chip(0x07030001),
                 a750 = chip(0x43051401), a702 = chip(0x07000200);
  ConstlenInput in;
  in.stage = Stage::Fragment;
  in.used_vec4 = 5;
  CHECK_EQ(constlen(a330, in).value(), 8);    // A3xx: units of 8
  CHECK_EQ(constlen(a630, in).value(), 8);    // units of 4
  in.used_vec4 = 0;
  CHECK_EQ(constlen(a630, in).value(), 0);
  CHECK_EQ(constlen(a730, in).value(), 4);    // QCTDD08517960
  CHECK_EQ(constlen(a750, in).value(), 0);    // gen3: no quirk
  in.stage = Stage::Vertex;
  CHECK_EQ(constlen(a630, in).value(), 8);    // VS at least 8 on A6xx+
  CHECK_EQ(constlen(a530, in).value(), 0);
  in.used_vec4 = 448;
  CHECK_EQ(constlen(a530, in).value(), 448);
  in.used_vec4 = 449;
  CHECK(!constlen(a530, in).has_value());
  in.stage = Stage::Compute;
  in.used_vec4 = 192;
  CHECK_EQ(constlen(a530, in).value(), 192);
  in.used_vec4 = 193;
  CHECK(!constlen(a530, in).has_value());
  in.used_vec4 = 256;
  CHECK_EQ(constlen(a630, in).value(), 256);
  in.used_vec4 = 257;
  CHECK(!constlen(a630, in).has_value());
  CHECK_EQ(constlen(a730, in).value(), 260);
  // A6xx shared constants: geometry stages at most 496, FS/CS 504.
  in.stage = Stage::Geometry;
  in.shared_constants = true;
  in.used_vec4 = 496;
  CHECK_EQ(constlen(a630, in).value(), 496);
  in.used_vec4 = 497;
  CHECK(!constlen(a630, in).has_value());
  in.stage = Stage::Fragment;
  CHECK_EQ(constlen(a630, in).value(), 500);
  in.used_vec4 = 505;
  CHECK(!constlen(a630, in).has_value());
  CHECK_EQ(constlen(a730, in).value(), 508);   // A7xx has no hardware shared constants
  // Safe limit: 100 on A6xx+, 256 before, 128 on A702.
  in.shared_constants = false;
  in.safe = true;
  in.used_vec4 = 100;
  CHECK_EQ(constlen(a630, in).value(), 100);
  in.used_vec4 = 101;
  CHECK(!constlen(a630, in).has_value());
  CHECK_EQ(constlen(a530, in).value(), 104);
  in.used_vec4 = 128;
  CHECK_EQ(constlen(a702, in).value(), 128);
  in.used_vec4 = 129;
  CHECK(!constlen(a702, in).has_value());
  in.used_vec4 = 0x10000;
  CHECK(!constlen(a730, in).has_value());
}

void test_stage_registers() {
  using namespace stage_reg;
  // The per-stage offsets of section 5.4 against the generated table.
  CHECK_EQ(kSpVsCntl0, 0xa800);
  CHECK_EQ(kSpHsCntl0, 0xa830);
  CHECK_EQ(kSpDsCntl0, 0xa840);
  CHECK_EQ(kSpGsCntl0, 0xa870);
  CHECK_EQ(kSpPsCntl0, 0xa980);
  CHECK_EQ(kSpCsCntl0, 0xa9b0);
  CHECK_EQ(kSpCsCntl1, 0xa9b1);
  CHECK_EQ(kSpVsBase, 0xa81c);
  CHECK_EQ(kSpPsBase, 0xa983);
  CHECK_EQ(kSpCsInstrSize, 0xa9bc);
  CHECK_EQ(kSpVsPvtMemParam, 0xa81e);
  CHECK_EQ(kSpGsPvtMemSize, 0xa892);
  // Field positions of section 5.4.
  CHECK_EQ(kSpVsCntl0_Halfregfootprint.shift, 1);
  CHECK_EQ(kSpVsCntl0_Halfregfootprint.bits, 6);
  CHECK_EQ(kSpVsCntl0_Fullregfootprint.shift, 7);
  CHECK_EQ(kSpVsCntl0_Branchstack.shift, 13);
  CHECK_EQ(kSpVsCntl0_Branchstack.bits, 7);
  CHECK_EQ(kSpVsCntl0_Mergedregs.shift, 20);
  CHECK_EQ(kSpPsCntl0_Threadsize.shift, 20);
  CHECK_EQ(kSpCsCntl1_SharedSize.bits, 5);
  CHECK_EQ(kSpCsCntl1_Constantrammode.shift, 5);
  CHECK_EQ(kSpCsCntl1_Constantrammode_Constlen512, 3);
  CHECK_EQ(kSpVsPvtMemParam_Memsizeperitem.bits, 8);
  CHECK_EQ(kSpVsPvtMemSize_Totalpvtmemsize.bits, 18);
  CHECK_EQ(kSpVsPvtMemSize_Perwavememlayout.shift, 31);
  CHECK_EQ(kHlsqCsBindlessBaseDescriptorCount, 5);
  CHECK_EQ(kHlsqCsBindlessBaseDescriptor_Addr.shift, 2);
  CHECK_EQ(kHlsqCsBindlessBaseDescriptor_Addr.bits, 62);
  CHECK_EQ(kHlsqCsBindlessBaseDescriptor_Addr.place(0x1000 >> 2) | kHlsqCsBindlessBaseDescriptor_DescSize.place(3), 0x1003);
  CHECK(kSpCsCntl1_SharedSize.fits(31) && !kSpCsCntl1_SharedSize.fits(32));
  CHECK_EQ(kSpCsCntl1_SharedSize.take(0x3F), 0x1F);
  // The table is in ascending order and complete.
  CHECK_EQ(kRegisterCount, 403);
  for (uint32_t i = 1; i < kRegisterCount; ++i) CHECK(kRegisters[i - 1].offset <= kRegisters[i].offset);
  for (const RegisterInfo& r : kRegisters) CHECK((r.width == 32 || r.width == 64) && r.gens != 0 && r.count >= 1);
}

}  // namespace

int main() {
  test_object_layout();
  test_write_object();
  test_private_memory();
  test_shared_size();
  test_branch_stack_and_occupancy();
  test_compute_constants();
  test_constlen();
  test_stage_registers();
  if (g_failed) {
    printf("AdrenoIr3LayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3LayoutTest: all passed\n");
  return 0;
}
