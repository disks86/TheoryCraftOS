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

// Host test of GFX8 memory management (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 9, 7.6, 7.8 step 4) against
// tests/FakeAmdPolarisGpu.hpp (registers), tests/FakeAmdPolarisVram.hpp (the GART table in VRAM) and tests/DmaArena.hpp (per-process
// tables): the entry formats, the GART placement and VM sizing, the enable and disable sequences, the flushes, PRT, fault decode, the GART,
// per-process spaces with allocation failure at every index, and the VMID pool with threads.
#include <stdio.h>
#include <atomic>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kTableMc = 0xF400200000ull;
constexpr uint64_t kDummy = 0x12345000ull;

// The index of the first write to `index` in the log, or -1.
int64_t first_write(const std::vector<FakeAmdPolarisGpu::Write>& writes, uint32_t index) {
  for (uint64_t i = 0; i < writes.size(); ++i) if (writes[i].index == index) return static_cast<int64_t>(i);
  return -1;
}

void test_entries() {
  uint64_t e = 0;
  CHECK(pte_encode(0x12345678000ull & pte::kFrameMask, pte::kSystem | pte::kReadable, 4, &e));
  CHECK_EQ(e, (0x12345678000ull & pte::kFrameMask) | 0x2 | 0x20 | (4u << 7) | 1);
  CHECK_EQ(pte_fragment(e), 4);
  CHECK_EQ(pte_address(e), 0x12345678000ull & pte::kFrameMask);
  e = 77;
  CHECK(!pte_encode(uint64_t{1} << 40, 0, 0, &e));     // bit 40 set
  CHECK(!pte_encode(0x1000 | 0x800, 0, 0, &e));        // low bits
  CHECK(!pte_encode(0x1000, pte::kValid, 0, &e));      // Valid is not a caller flag
  CHECK(!pte_encode(0x1000, 1u << 8, 0, &e));
  CHECK(!pte_encode(0x1000, 0, 32, &e));
  CHECK_EQ(e, 77);                                     // untouched on failure
  CHECK(pte_encode(0xFFFFFFF000ull, pte::kPrt | pte::kExecutable | pte::kWriteable, 31, &e));
  CHECK_EQ(e, 0xFFFFFFF000ull | (uint64_t{1} << 51) | 0x10 | 0x40 | (31u << 7) | 1);
  CHECK(pde_encode(0x5000, false, &e) && e == 0x5001);
  CHECK(pde_encode(0x5000, true, &e) && e == 0x5007);
  CHECK(!pde_encode(0x5004, true, &e));
}

void test_placement_and_sizes() {
  GartPlacement p;
  // VRAM near the top (8 GiB at 976 GiB): 40 GiB above the next 4 GiB line is the smaller range that fits, so the GART sits at the top.
  CHECK(place_gart(0xF400000000ull, 0xF5FFFFFFFFull, 256ull << 20, &p));
  CHECK_EQ(p.start, (uint64_t{1} << 40) - (256ull << 20));
  CHECK_EQ(p.end(), (uint64_t{1} << 40) - 1);
  CHECK_EQ(p.pages(), 65536);
  // VRAM from 0: nothing below.
  CHECK(place_gart(0, (4ull << 30) - 1, 1ull << 30, &p) && p.start == (uint64_t{1} << 40) - (1ull << 30));
  // VRAM up to the top: below.
  CHECK(place_gart(0xFF00000000ull, 0xFFFFFFFFFFull, 1ull << 30, &p) && p.start == 0);
  // A small range below that holds it beats a larger one above.
  CHECK(place_gart(2ull << 30, (6ull << 30) - 1, 1ull << 30, &p) && p.start == 0);
  // Below too small: above.
  CHECK(place_gart(128ull << 20, (4ull << 30) - 1, 256ull << 20, &p) && p.start == (uint64_t{1} << 40) - (256ull << 20));
  // The 4 GiB rounding above VRAM: VRAM ending just under 2^40 - 4 GiB leaves 4 GiB above.
  CHECK(place_gart(0xF000000000ull, 0xFEFFFFFFFFull, 1ull << 30, &p) && p.start == (uint64_t{1} << 40) - (1ull << 30));
  CHECK(!place_gart(0, 0xFFFFFFFFFFull, 1ull << 30, &p));              // no room anywhere
  CHECK(!place_gart(0x100000000ull, 0x1FFFFFFFFull, 0, &p));
  CHECK(!place_gart(0x100000000ull, 0x1FFFFFFFFull, 4095, &p));
  CHECK(!place_gart(0x100000000ull, 0x10000000000ull, 4096, &p));     // VRAM outside the MC space
  CHECK(!place_gart(0x200000000ull, 0x100000000ull, 4096, &p));
  CHECK_EQ(gart_bytes(chip_info(Chip::Polaris10)), 256ull << 20);
  CHECK_EQ(gart_bytes(chip_info(Chip::Tonga)), 1ull << 30);
  CHECK_EQ(gart_bytes(chip_info(Chip::Carrizo)), 1ull << 30);
  CHECK_EQ(gart_bytes(chip_info(Chip::Topaz)), 256ull << 20);

  VmLayout l = vm_layout(8ull << 30);
  CHECK_EQ(l.gib, 64);
  CHECK_EQ(l.pages, 64ull << 18);
  CHECK_EQ(l.directory_entries, 16384);
  CHECK_EQ(l.block_bits, 10);
  CHECK_EQ(l.fragment, 9);
  CHECK_EQ(l.bytes(), 64ull << 30);
  CHECK_EQ(vm_layout(0).gib, 64);
  CHECK_EQ(vm_layout((3ull << 30) / 2).gib, 64);   // 1.5 GiB counts as 2: 6 GiB, clamped to 64
  CHECK_EQ(vm_layout(22ull << 30).gib, 128);       // 66 -> 128
  CHECK_EQ(vm_layout(30ull << 30).gib, 128);       // 90 -> 128
  CHECK_EQ(vm_layout(100ull << 30).gib, 512);      // 300 -> 512
  CHECK_EQ(vm_layout(342ull << 30).gib, 1024);     // 1026 -> clamped
  CHECK_EQ(vm_layout(~uint64_t{0}).gib, 1024);
  CHECK_EQ(vm_layout(400ull << 30).directory_entries, (1024ull << 18) >> 10);
}

GartEnableConfig enable_config() {
  GartEnableConfig c;
  if (!place_gart(0xF400000000ull, 0xF5FFFFFFFFull, 256ull << 20, &c.gart)) c.gart = GartPlacement{};
  c.table_mc = kTableMc;
  c.dummy_page = kDummy;
  c.vm = vm_layout(16ull << 30);
  return c;
}

void test_enable(Chip chip) {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(chip));
  const bool topaz = chip == Chip::Topaz;
  // Bits outside the documented fields must survive the read-modify-writes.
  gpu.poke(reg::kMcVmMxL1TlbCntl, (0xFu << 7) | (1u << 5));
  gpu.poke(reg::kVmL2Cntl, 3u << 2);
  gpu.poke(reg::kVmL2Cntl2, 1u << 21);
  gpu.poke(reg::kVmL2Cntl3, 0x7u << 21);
  gpu.poke(reg::kVmL2Cntl4, 0x3FFFFu << 6 | 0x3F);
  gpu.poke(reg::kVmContext1Cntl, 1u << 11);
  const GartEnableConfig c = enable_config();
  CHECK(gart_enable(access, c));
  CHECK_EQ(gpu.peek(reg::kMcVmMxL1TlbCntl), (0xFu << 7) | 0x1 | 0x2 | (3u << 3) | (1u << 6));
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl), (3u << 2) | 0x1 | 0x2 | (1u << 9) | (1u << 10) | (7u << 15) | (1u << 19) | (1u << 11));
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl2), topaz ? 3u : (3u | (1u << 21)));
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl3), (0x7u << 21) | (1u << 20) | 9u | (9u << 15));
  // The twelve tap fields cleared, the others kept; Topaz leaves the register alone (7.8 step 4).
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl4), topaz ? (0x3FFFFu << 6 | 0x3F) : ((0x3Fu << 18) | 0x3F));
  CHECK_EQ(gpu.writes_to(reg::kVmL2Cntl4).size(), topaz ? 0u : 1u);
  CHECK_EQ(gpu.peek(reg::kVmContext0PageTableStartAddr), static_cast<uint32_t>(c.gart.start >> 12));
  CHECK_EQ(gpu.peek(reg::kVmContext0PageTableEndAddr), static_cast<uint32_t>(c.gart.end() >> 12));
  CHECK_EQ(gpu.peek(reg::kVmContext0PageTableBaseAddr), kTableMc >> 12);
  CHECK_EQ(gpu.peek(reg::kVmContext0ProtectionFaultDefaultAddr), kDummy >> 12);
  CHECK_EQ(gpu.peek(reg::kVmContext0Cntl2), 0);
  CHECK_EQ(gpu.peek(reg::kVmContext0Cntl), 0x1 | (1u << 4));
  CHECK(gpu.writes_to(reg::kVmL2Context1IdentityApertureLowAddr) == std::vector<uint32_t>{0});
  CHECK(gpu.writes_to(reg::kVmL2Context1IdentityApertureHighAddr) == std::vector<uint32_t>{0});
  CHECK(gpu.writes_to(reg::kVmL2ContextIdentityPhysicalOffset) == std::vector<uint32_t>{0});
  CHECK_EQ(gpu.peek(reg::kVmContext1PageTableStartAddr), 0);
  CHECK_EQ(gpu.peek(reg::kVmContext1PageTableEndAddr), c.vm.pages - 1);
  for (uint32_t vmid = 1; vmid < 16; ++vmid) CHECK_EQ(gpu.peek(page_table_base_register(vmid)), kTableMc >> 12);
  CHECK_EQ(page_table_base_register(7), 0x556);
  CHECK_EQ(page_table_base_register(8), 0x50E);
  CHECK_EQ(page_table_base_register(15), 0x515);
  CHECK_EQ(gpu.peek(reg::kVmContext1ProtectionFaultDefaultAddr), kDummy >> 12);
  CHECK_EQ(gpu.peek(reg::kVmContext1Cntl2), 4);
  const uint32_t defaults = (1u << 4) | (1u << 7) | (1u << 10) | (1u << 13) | (1u << 16) | (1u << 19) | (topaz ? 0 : (1u << 22));
  CHECK_EQ(gpu.peek(reg::kVmContext1Cntl), 0x1 | (1u << 1) | defaults | (1u << 24) | (1u << 11));
  // The order of 9.2: L1 TLB, L2 x 4, context 0, identity aperture, context 1, the flush last.
  const std::vector<FakeAmdPolarisGpu::Write> w = gpu.writes();
  std::vector<uint32_t> order = {reg::kMcVmMxL1TlbCntl, reg::kVmL2Cntl, reg::kVmL2Cntl2, reg::kVmL2Cntl3, reg::kVmL2Cntl4,
                            reg::kVmContext0PageTableStartAddr, reg::kVmContext0PageTableEndAddr, reg::kVmContext0PageTableBaseAddr,
                            reg::kVmContext0ProtectionFaultDefaultAddr, reg::kVmContext0Cntl2, reg::kVmContext0Cntl,
                            reg::kVmL2Context1IdentityApertureLowAddr, reg::kVmContext1PageTableStartAddr,
                            reg::kVmContext1PageTableEndAddr, reg::kVmContext1PageTableBaseAddr, reg::kVmContext15PageTableBaseAddr,
                            reg::kVmContext1ProtectionFaultDefaultAddr, reg::kVmContext1Cntl2, reg::kVmContext1Cntl, reg::kVmInvalidateRequest};
  if (topaz) order.erase(order.begin() + 4);
  int64_t previous = -1;
  for (const uint32_t index : order) {
    const int64_t at = first_write(w, index);
    CHECK(at > previous);
    previous = at;
  }
  CHECK(w.back().index == reg::kVmInvalidateRequest && w.back().value == 1);

  // Faults: the seven interrupt enables on both contexts, and off again.
  set_vm_fault_interrupts(access, true);
  const uint32_t interrupts = (1u << 3) | (1u << 6) | (1u << 9) | (1u << 12) | (1u << 15) | (1u << 18) | (1u << 21);
  CHECK_EQ(gpu.peek(reg::kVmContext0Cntl) & interrupts, interrupts);
  CHECK_EQ(gpu.peek(reg::kVmContext1Cntl) & interrupts, interrupts);
  set_vm_fault_interrupts(access, false);
  CHECK_EQ(gpu.peek(reg::kVmContext0Cntl) & interrupts, 0);

  // 7.6.
  set_vm_fault_interrupts(access, true);
  gpu.clear_log();
  gart_disable(access);
  CHECK_EQ(gpu.peek(reg::kVmContext0Cntl), 0);
  CHECK_EQ(gpu.peek(reg::kVmContext1Cntl), 0);
  CHECK_EQ(gpu.peek(reg::kMcVmMxL1TlbCntl), (0xFu << 7) | (3u << 3));
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl) & 1, 0);
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl) & 2, 2);   // only ENABLE_L2_CACHE is cleared
  CHECK_EQ(gpu.peek(reg::kVmL2Cntl2), 0);
  const std::vector<FakeAmdPolarisGpu::Write> d = gpu.writes();
  CHECK(d.size() == 7);
  if (d.size() == 7) {
    CHECK(d[0].index == reg::kVmContext0Cntl && (d[0].value & interrupts) == 0);   // interrupts off first
    CHECK(d[1].index == reg::kVmContext1Cntl && (d[1].value & interrupts) == 0);
    CHECK(d[2].index == reg::kVmContext0Cntl && d[2].value == 0);
    CHECK(d[3].index == reg::kVmContext1Cntl && d[3].value == 0);
    CHECK(d[4].index == reg::kMcVmMxL1TlbCntl);
    CHECK(d[5].index == reg::kVmL2Cntl);
    CHECK(d[6].index == reg::kVmL2Cntl2 && d[6].value == 0);
  }

  // Refused configurations write nothing.
  gpu.clear_log();
  GartEnableConfig bad = c;
  bad.table_mc |= 0x800;
  CHECK(!gart_enable(access, bad));
  bad = c;
  bad.dummy_page |= 4;
  CHECK(!gart_enable(access, bad));
  bad = c;
  bad.vm.pages = 0;
  CHECK(!gart_enable(access, bad));
  bad = c;
  bad.gart.bytes = 0;
  CHECK(!gart_enable(access, bad));
  CHECK(gpu.writes().empty());
}

void test_flushes_prt_faults() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  gpu.poke(reg::kAtcVmid0PasidMapping + 3, (1u << 31) | 5);
  gpu.poke(reg::kAtcVmid0PasidMapping + 9, (1u << 31) | (1u << 30) | 5);
  gpu.poke(reg::kAtcVmid0PasidMapping + 4, 5);                  // not valid
  gpu.poke(reg::kAtcVmid0PasidMapping + 5, (1u << 31) | 6);
  gpu.poke(reg::kAtcVmid0PasidMapping + 0, (1u << 31) | 5);     // VMID 0 is never a process
  CHECK_EQ(flush_pasid(access, 5), (1u << 3) | (1u << 9));
  CHECK(gpu.writes_to(reg::kVmInvalidateRequest) == std::vector<uint32_t>{(1u << 3) | (1u << 9)});
  CHECK_EQ(gpu.read_count(reg::kVmInvalidateResponse), 1);
  gpu.clear_log();
  CHECK_EQ(flush_pasid(access, 7), 0);
  CHECK(gpu.writes().empty());
  CHECK_EQ(gpu.read_count(reg::kVmInvalidateResponse), 0);
  flush_vmids(access, 0x8002);
  CHECK(gpu.writes_to(reg::kVmInvalidateRequest) == std::vector<uint32_t>{0x8002});
  set_vmid_pasid(access, 6, 0x1234);
  CHECK_EQ(gpu.peek(reg::kIhVmid0Lut + 6), 0x1234);

  gpu.clear_log();
  hdp_flush(access);
  CHECK(gpu.writes_to(reg::kHdpMemCoherencyFlushCntl) == std::vector<uint32_t>{1});
  CHECK_EQ(gpu.read_count(reg::kHdpMemCoherencyFlushCntl), 1);
  hdp_invalidate(access);
  CHECK(gpu.writes_to(reg::kHdpDebug0) == std::vector<uint32_t>{1});
  CHECK_EQ(gpu.read_count(reg::kHdpDebug0), 1);

  // PRT.
  const VmLayout layout = vm_layout(8ull << 30);
  gpu.poke(reg::kVmPrtCntl, 1u << 7);
  set_prt(access, true, layout);
  CHECK_EQ(gpu.peek(reg::kVmPrtCntl), 0x7Fu | (1u << 7));
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ(gpu.peek(reg::kVmPrtAperture0LowAddr + i), 0x10);
    CHECK_EQ(gpu.peek(reg::kVmPrtAperture0HighAddr + i), layout.pages - (0x402000 >> 12));
  }
  set_prt(access, false, layout);
  CHECK_EQ(gpu.peek(reg::kVmPrtCntl), 1u << 7);
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ(gpu.peek(reg::kVmPrtAperture0LowAddr + i), 0x0FFFFFFF);
    CHECK_EQ(gpu.peek(reg::kVmPrtAperture0HighAddr + i), 0);
  }
  CHECK(prt_available(chip_info(Chip::Polaris10)));
  CHECK(!prt_available(chip_info(Chip::Carrizo)));
  CHECK(!prt_available(chip_info(Chip::Stoney)));

  // Faults.
  const uint32_t status = 0x5 | (0x1A3u << 12) | (1u << 24) | (7u << 25) | (1u << 29);
  gpu.poke(reg::kVmContext1ProtectionFaultAddr, 0xF0123456);   // bits above 27 are not the page
  gpu.poke(reg::kVmContext1ProtectionFaultStatus, status);
  gpu.poke(reg::kVmContext1ProtectionFaultMcclient, 0x43422020);   // "CB  "
  gpu.poke(reg::kVmContext1Cntl2, 4);
  CHECK(is_vm_fault_source(146) && is_vm_fault_source(147) && !is_vm_fault_source(148));
  const VmFault f = read_and_ack_vm_fault(access, 147);
  CHECK_EQ(f.source, 147);
  CHECK_EQ(f.address, 0x0123456ull << 12);
  CHECK_EQ(f.protections, 5);
  CHECK_EQ(f.client_id, 0x1A3);
  CHECK(f.write);
  CHECK(f.atomic);
  CHECK_EQ(f.vmid, 7);
  CHECK(strcmp(f.client, "CB  ") == 0);
  CHECK_EQ(gpu.peek(reg::kVmContext1Cntl2), 5);   // acknowledged, CNTL2 kept
  const VmFault r = decode_vm_fault(146, 1, 0, 0x54434320);
  CHECK(!r.write && !r.atomic && r.vmid == 0 && strcmp(r.client, "TCC ") == 0);
  CHECK(strcmp(vm_result_name(VmResult::NoSpace), "no GART space") == 0);
}

struct GartRig {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access{gpu, time, chip_info(Chip::Polaris11)};
  FakeAmdPolarisVram vram{(256ull << 20) / 4096 * 8};
  GartPlacement placement{0xFFF0000000ull, 256ull << 20};
  AmdPolarisGart gart{access, vram, kTableMc, placement, kDummy};
};

void test_gart() {
  GartRig rig;
  CHECK(!rig.gart.ready());
  CHECK(rig.gart.map(rig.placement.start, 0x1000, 0x1000, 0) == VmResult::NotReady);
  CHECK(!rig.gart.allocate(4096).has_value());
  CHECK(rig.gart.initialize());
  const uint64_t dummy = kDummy | 0x2 | 0x4 | 0x10 | 0x20 | 0x40 | 1;
  CHECK_EQ(rig.gart.dummy_entry(), dummy);
  CHECK_EQ(rig.vram.qword(0), dummy);
  CHECK_EQ(rig.vram.qword(rig.vram.length() - 8), dummy);
  CHECK_EQ(rig.vram.writes(), 65536);
  CHECK_EQ(rig.gart.table_mc(), kTableMc);
  // A short table, or an unaligned window, is refused.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris11));
    FakeAmdPolarisVram small(4096);
    AmdPolarisGart g(access, small, kTableMc, GartPlacement{0, 4ull << 20}, kDummy);
    CHECK(!g.initialize());
    FakeAmdPolarisVram enough(4096);
    AmdPolarisGart u(access, enough, kTableMc, GartPlacement{0x800, 1ull << 20}, kDummy);
    CHECK(!u.initialize());
    AmdPolarisGart d(access, enough, kTableMc, GartPlacement{0, 1ull << 20}, kDummy | 1);
    CHECK(!d.initialize());
  }

  const Optional<uint64_t> a = rig.gart.allocate(3 * 4096 - 100);
  CHECK(a.has_value());
  if (!a.has_value()) return;
  CHECK_EQ(a.value(), rig.placement.start);
  rig.gpu.clear_log();
  CHECK(rig.gart.map(a.value(), 0x7654000, 3 * 4096, pte::kSystem | pte::kSnooped | pte::kReadable) == VmResult::Done);
  for (uint64_t i = 0; i < 3; ++i) CHECK_EQ(rig.gart.entry(a.value() + i * 4096), (0x7654000 + i * 4096) | 0x2 | 0x4 | 0x20 | 0x10 | 1);
  CHECK_EQ(rig.gart.entry(a.value() + 3 * 4096), dummy);
  CHECK(rig.gart.translate(a.value() + 4096 + 0x123).has_value() && rig.gart.translate(a.value() + 4096 + 0x123).value() == 0x7655123);
  CHECK(!rig.gart.translate(a.value() + 3 * 4096).has_value());
  CHECK(!rig.gart.translate(0x1000).has_value());
  CHECK_EQ(rig.gart.entry(0x1000), 0);
  // HDP flush, then the VMID 0 flush.
  const std::vector<FakeAmdPolarisGpu::Write> w = rig.gpu.writes();
  CHECK(w.size() == 2 && w[0].index == reg::kHdpMemCoherencyFlushCntl && w[1].index == reg::kVmInvalidateRequest && w[1].value == 1);
  // VRAM pages: no System bit.
  CHECK(rig.gart.map(a.value(), 0xF400000000ull, 4096, pte::kReadable | pte::kWriteable) == VmResult::Done);
  CHECK_EQ(rig.gart.entry(a.value()), 0xF400000000ull | 0x10 | 0x20 | 0x40 | 1);
  // Bad ranges.
  rig.gpu.clear_log();
  const uint64_t writes_before = rig.vram.writes();
  CHECK(rig.gart.map(a.value() + 1, 0x1000, 4096, 0) == VmResult::BadRange);
  CHECK(rig.gart.map(a.value(), 0x1001, 4096, 0) == VmResult::BadRange);
  CHECK(rig.gart.map(a.value(), 0x1000, 0, 0) == VmResult::BadRange);
  CHECK(rig.gart.map(rig.placement.start - 4096, 0x1000, 8192, 0) == VmResult::BadRange);
  CHECK(rig.gart.map(rig.placement.end() + 1 - 4096, 0x1000, 8192, 0) == VmResult::BadRange);
  CHECK(rig.gart.map(a.value(), 0xFFFFFFF000ull, 8192, 0) == VmResult::BadRange);   // physical past 40 bits
  CHECK(rig.gart.map(a.value(), 0x1000, 4096, pte::kPrt) == VmResult::BadRange);
  CHECK(rig.gart.map(a.value(), 0x1000, ~uint64_t{0} - 4095, 0) == VmResult::BadRange);
  CHECK(rig.gart.unmap(a.value() + 2048, 4096) == VmResult::BadRange);
  CHECK_EQ(rig.vram.writes(), writes_before);
  CHECK(rig.gpu.writes().empty());
  CHECK(rig.gart.unmap(a.value(), 3 * 4096) == VmResult::Done);
  for (uint64_t i = 0; i < 3; ++i) CHECK_EQ(rig.gart.entry(a.value() + i * 4096), dummy);
  CHECK(rig.gart.release(a.value()));
  CHECK(!rig.gart.release(a.value()));
  // The last page of the window.
  CHECK(rig.gart.map(rig.placement.end() + 1 - 4096, 0x9000, 4096, pte::kSystem) == VmResult::Done);
  CHECK_EQ(rig.vram.qword(rig.vram.length() - 8), 0x9000ull | 0x2 | 0x10 | 1);
  // Exhaustion is an ordinary outcome.
  CHECK(rig.gart.allocate(256ull << 20).has_value());
  CHECK(!rig.gart.allocate(4096).has_value());
  CHECK_EQ(rig.vram.violations(), 0);

  // Threads mapping and unmapping their own ranges at once.
  GartRig t;
  CHECK(t.gart.initialize());
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&t, n] {
      for (uint32_t round = 0; round < 200; ++round) {
        const Optional<uint64_t> slot = t.gart.allocate(4 * 4096);
        if (!slot.has_value()) { ++g_failed; return; }
        const uint64_t physical = 0x100000ull * (n + 1) + round * 0x4000ull;
        if (t.gart.map(slot.value(), physical, 4 * 4096, pte::kSystem | pte::kReadable) != VmResult::Done) ++g_failed;
        for (uint64_t i = 0; i < 4; ++i) {
          const Optional<uint64_t> got = t.gart.translate(slot.value() + i * 4096);
          if (!got.has_value() || got.value() != physical + i * 4096) ++g_failed;
        }
        if (t.gart.unmap(slot.value(), 4 * 4096) != VmResult::Done) ++g_failed;
        if (!t.gart.release(slot.value())) ++g_failed;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(t.vram.violations(), 0);
}

// Reads a qword of system device memory by its bus address (the arena is mapped below 4 GiB, identity like the machine).
uint64_t bus_qword(uint64_t bus) {
  uint64_t value = 0;
  memcpy(&value, reinterpret_cast<const void*>(bus), 8);
  return value;
}

void test_vm_space() {
  GartRig rig;
  CHECK(rig.gart.initialize());
  drivertest::DmaArena arena;
  const VmLayout layout = vm_layout(8ull << 30);
  {
    AmdPolarisVmSpace space(arena, rig.gart, layout);
    CHECK(space.map(0x100000, 0x1000, 4096, VmMapping{}) == VmResult::NotReady);
    CHECK(space.initialize() == VmResult::Done);
    CHECK(space.ready());
    CHECK(space.initialize() == VmResult::NotReady);
    // The directory is in the GART: 16384 PDEs = 128 KiB = 32 GART pages pointing at the directory's system pages.
    const uint64_t directory = space.directory_mc();
    CHECK(directory >= rig.placement.start && directory < rig.placement.end());
    const Optional<uint64_t> root = rig.gart.translate(directory);
    CHECK(root.has_value());
    if (!root.has_value()) return;
    CHECK(arena.device_range_ok(root.value(), 128 * 1024));
    CHECK(rig.gart.translate(directory + 31 * 4096).has_value() && rig.gart.translate(directory + 31 * 4096).value() == root.value() + 31 * 4096);
    CHECK(!rig.gart.translate(directory + 32 * 4096).has_value());

    // Map 5 pages of system memory at a VA that crosses a page-table boundary (4 MiB).
    const uint64_t va = (4ull << 20) - 2 * 4096;
    VmMapping m;
    m.executable = true;
    CHECK(space.map(va, 0x40000000, 5 * 4096, m) == VmResult::Done);
    uint64_t e = 0;
    CHECK(space.entry_for(va, &e));
    CHECK_EQ(e, 0x40000000ull | 0x2 | 0x4 | 0x10 | 0x20 | 0x40 | 1);
    CHECK(space.translate(va + 4 * 4096 + 5).has_value() && space.translate(va + 4 * 4096 + 5).value() == 0x40004005);
    CHECK(!space.translate(va + 5 * 4096).has_value());
    // The PDEs: tables in system memory carry System and Snooped.
    const uint64_t pde0 = bus_qword(root.value() + 0 * 8), pde1 = bus_qword(root.value() + 1 * 8);
    CHECK_EQ(pde0 & 0xFFF, 0x7);
    CHECK_EQ(pde1 & 0xFFF, 0x7);
    CHECK(arena.device_range_ok(pde0 & pte::kFrameMask, 8192));
    CHECK_EQ(bus_qword((pde0 & pte::kFrameMask) + 1022 * 8), e);
    // VRAM, read-only, not executable.
    VmMapping vram;
    vram.system = false;
    vram.writeable = false;
    CHECK(space.map(0x10000000, 0xF400000000ull, 4096, vram) == VmResult::Done);
    CHECK(space.entry_for(0x10000000, &e) && e == (0xF400000000ull | 0x20 | 1));
    CHECK(space.map(0x10000000, 0x5000, 4096, m) == VmResult::AlreadyMapped);
    // Sparse: PRT entries without Valid; reads of them translate to nothing; they can be taken out again.
    CHECK(space.map_sparse(0x20000000, 3 * 4096) == VmResult::Done);
    CHECK(space.entry_for(0x20001000, &e) && e == (uint64_t{1} << 51));
    CHECK(!space.translate(0x20001000).has_value());
    CHECK(space.map(0x20001000, 0x5000, 4096, m) == VmResult::AlreadyMapped);
    CHECK(space.unmap(0x20000000, 3 * 4096));
    CHECK(space.map(0x20001000, 0x5000, 4096, m) == VmResult::Done);
    // The reserved holes and bad ranges.
    CHECK(space.map(0, 0x5000, 4096, m) == VmResult::BadRange);
    CHECK(space.map(0xF000, 0x5000, 4096, m) == VmResult::BadRange);
    CHECK(space.map(layout.bytes() - 0x402000, 0x5000, 4096, m) == VmResult::BadRange);
    CHECK(space.map(layout.bytes() - 0x403000, 0x5000, 4096, m) == VmResult::Done);
    CHECK(space.map(0x30000000, 0x5001, 4096, m) == VmResult::BadRange);
    CHECK(space.map(0x30000000, 0xFFFFFFF000ull, 8192, m) == VmResult::BadRange);
    CHECK(space.map(0x30000800, 0x5000, 4096, m) == VmResult::BadRange);
    CHECK(space.map_sparse(0x8000, 4096) == VmResult::BadRange);
    // VA allocation keeps clear of the holes.
    const Optional<uint64_t> v = space.allocate(1);
    CHECK(v.has_value() && v.value() == 0x10000);
    CHECK(space.release(v.value()));
    CHECK(!space.release(v.value()));

    // Attach: the base register of the VMID = directory >> 12, then its flush; map/unmap flush it too.
    CHECK(!space.vmid().has_value());
    rig.gpu.clear_log();
    CHECK(space.attach(rig.access, 3));
    CHECK(!space.attach(rig.access, 4));
    CHECK_EQ(rig.gpu.peek(page_table_base_register(3)), directory >> 12);
    CHECK(rig.gpu.writes_to(reg::kVmInvalidateRequest) == std::vector<uint32_t>{1u << 3});
    CHECK(space.vmid().has_value() && space.vmid().value() == 3);
    rig.gpu.clear_log();
    CHECK(space.unmap(va, 5 * 4096));
    CHECK(rig.gpu.writes_to(reg::kVmInvalidateRequest) == std::vector<uint32_t>{1u << 3});
    CHECK(!space.translate(va).has_value());
    space.detach();
    CHECK_EQ(rig.gpu.peek(page_table_base_register(3)), kTableMc >> 12);
    CHECK(!space.vmid().has_value());
    CHECK(!space.attach(rig.access, 0));
    CHECK(!space.attach(rig.access, 16));
    CHECK(space.attach(rig.access, 12));
    CHECK_EQ(rig.gpu.peek(0x50E + 4), directory >> 12);
    space.shutdown();   // detaches, unmaps the directory, frees the tables
    CHECK_EQ(rig.gpu.peek(0x50E + 4), kTableMc >> 12);
    CHECK(!rig.gart.translate(directory).has_value());
    CHECK(!space.ready());
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
  // Out of memory at every allocation of initialize() and of a map that needs two tables; everything given back each time.
  for (uint32_t n = 0;; ++n) {
    AmdPolarisVmSpace space(arena, rig.gart, layout);
    arena.fail_after(n);
    const VmResult init = space.initialize();
    VmResult mapped = VmResult::NotReady;
    if (init == VmResult::Done) mapped = space.map((4ull << 20) - 4096, 0x40000000, 2 * 4096, VmMapping{});
    arena.clear_failures();
    if (init == VmResult::Done && mapped == VmResult::Done) {
      CHECK(n > 0);
      break;
    }
    CHECK(init == VmResult::OutOfMemory || mapped == VmResult::OutOfMemory);
    if (init == VmResult::Done) CHECK(!space.translate((4ull << 20) - 4096).has_value());   // a failed map changes nothing
    space.shutdown();
    CHECK_EQ(arena.live_device_allocations(), 0);
    if (n > 20) { CHECK(false); break; }
  }
  CHECK_EQ(arena.live_device_allocations(), 0);
  // A full GART: NoSpace, nothing left behind.
  const Optional<uint64_t> all = rig.gart.allocate(256ull << 20);
  CHECK(all.has_value());
  {
    AmdPolarisVmSpace space(arena, rig.gart, layout);
    CHECK(space.initialize() == VmResult::NoSpace);
    CHECK(!space.ready());
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
  CHECK(rig.gart.release(all.value()));
  // A layout the space cannot build.
  VmLayout odd = layout;
  odd.directory_entries = 1000;
  AmdPolarisVmSpace bad(arena, rig.gart, odd);
  CHECK(bad.initialize() == VmResult::BadRange);
  CHECK_EQ(arena.live_device_allocations(), 0);
  // Two spaces at once, each in its own thread.
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 3; ++n) {
    threads.emplace_back([&rig, &arena, &layout, n] {
      AmdPolarisVmSpace space(arena, rig.gart, layout);
      if (space.initialize() != VmResult::Done) { ++g_failed; return; }
      if (!space.attach(rig.access, n + 1)) ++g_failed;
      for (uint32_t round = 0; round < 64; ++round) {
        const uint64_t va = 0x1000000ull * (round + 1);
        if (space.map(va, 0x80000000ull + n * 0x1000000ull, 4 * 4096, VmMapping{}) != VmResult::Done) ++g_failed;
        if (!space.translate(va + 8192).has_value()) ++g_failed;
        if (!space.unmap(va, 4 * 4096)) ++g_failed;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(arena.live_device_allocations(), 0);
}

void test_vmid_pool() {
  AmdPolarisVmidPool pool;
  for (uint32_t expected = 1; expected <= 7; ++expected) {
    const Optional<uint32_t> vmid = pool.acquire();
    CHECK(vmid.has_value() && vmid.value() == expected);
  }
  CHECK(!pool.acquire().has_value());
  CHECK_EQ(pool.taken_mask(), 0xFE);
  CHECK(pool.release(4));
  CHECK(!pool.release(4));
  CHECK(!pool.release(0));
  CHECK(!pool.release(8));
  CHECK(pool.acquire().has_value() && pool.taken_mask() == 0xFE);
  for (uint32_t v = 1; v <= 7; ++v) CHECK(pool.release(v));
  // Threads: no VMID handed out twice.
  AmdPolarisVmidPool shared;
  uint32_t holders[8] = {};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 8; ++n) {
    threads.emplace_back([&shared, &holders] {
      for (uint32_t round = 0; round < 5000; ++round) {
        const Optional<uint32_t> vmid = shared.acquire();
        if (!vmid.has_value()) continue;
        if (__atomic_fetch_add(&holders[vmid.value()], 1, __ATOMIC_ACQ_REL) != 0) ++g_failed;
        __atomic_fetch_sub(&holders[vmid.value()], 1, __ATOMIC_ACQ_REL);
        if (!shared.release(vmid.value())) ++g_failed;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(shared.taken_mask(), 0);
}

}  // namespace

int main() {
  test_entries();
  test_placement_and_sizes();
  test_enable(Chip::Polaris10);
  test_enable(Chip::Topaz);
  test_enable(Chip::Carrizo);
  test_flushes_prt_faults();
  test_gart();
  test_vm_space();
  test_vmid_pool();
  if (g_failed) {
    printf("AmdPolarisVmTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisVmTest: all passed\n");
  return 0;
}
