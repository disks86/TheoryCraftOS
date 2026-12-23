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

// Host test of the Adreno GPU SMMU side (AdrenoCsSmmu) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.6, 9 and 15: the entry format of 9.2
// worked out by hand, the address ranges of 9.1, block selection, soft-pins, VM_BIND page mappings and PRR null pages, the TLB flush after every unmap,
// allocation failure at every index, the context-bank register sequences (attach, split mode, TLB flush and its timeout, PRR, stall and terminate),
// fault capture and decoding, the stall policy, the always-on conversion, and several threads mapping into one space.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kKernelBase = 0xFFFF'0000'0000'0000ull;

struct CountingTlb final : ITlbFlush {
  std::atomic<uint32_t> flushes{0};
  bool fail = false;
  bool flush_tlb() override {
    ++flushes;
    return !fail;
  }
};

void test_shapes_and_entries() {
  driver::PageTableShape s = lpae_shape(48);
  CHECK(s.levels == 4 && s.index_bits[0] == 9 && s.index_bits[3] == 9 && s.address_bits() == 48 && s.entry_bytes == 8);
  s = lpae_shape(32);
  CHECK(s.levels == 3 && s.index_bits[0] == 2 && s.index_bits[1] == 9 && s.address_bits() == 32);
  s = lpae_shape(39);
  CHECK(s.levels == 3 && s.index_bits[0] == 9 && s.address_bits() == 39);
  s = lpae_shape(40);
  CHECK(s.levels == 4 && s.index_bits[0] == 1 && s.address_bits() == 40);
  CHECK(!ias_supported(31) && !ias_supported(49) && ias_supported(36));
  // 9.2 by hand: AttrIndx 0, SH 2, AP[1], AF, nG.
  CHECK_EQ(pte_attributes(0), 0x200u | 0x40u | 0x400u | 0x800u);
  CHECK_EQ(pte_attributes(kMapReadOnly), 0xE40u | 0x80u);
  CHECK_EQ(pte_attributes(kMapPrivileged), 0xE00u);
  CHECK_EQ(pte_attributes(kMapCachedCoherent), 0x4u | 0x300u | 0x40u | 0xC00u);
  CHECK_EQ(kMairValue, 0xf404ff44u);
  AdrenoCsLpaeFormat four(4, true), three(3, true);
  CHECK_EQ(four.leaf_entry(0x1234'5678'9000ull, 0, 3), 0x1234'5678'9000ull | 0xE40u | 3);
  CHECK_EQ(four.leaf_entry(0x4000'0000ull, 0, 1), 0x4000'0000ull | 0xE40u | 1);   // 1 GiB block at level 1
  CHECK_EQ(three.leaf_entry(0x20'0000ull, kMapReadOnly, 1), 0x20'0000ull | 0xEC0u | 1);   // builder level 1 = architecture level 2
  CHECK_EQ(three.leaf_entry(0x1000ull, 0, 2), 0x1000ull | 0xE40u | 3);
  CHECK_EQ(four.table_entry(0xABC'D000ull | 0xFFF, 0), 0xABC'D000ull | 3);
  CHECK(four.is_block(0x4000'0000ull | 1, 1) && !four.is_block(0x4000'0000ull | 3, 1) && !four.is_block(0x1000 | 1, 3));
  CHECK(four.present(1, 0) && !four.present(2, 0));
  CHECK_EQ(four.leaf_address(0xFFF0'1234'5678'9E43ull, 3), 0x1234'5678'9000ull);
  // TCR (9.2; field positions of the architecture), by hand.
  CHECK_EQ(tcr_value(48, false, true), 0x10u | 0x2000u | 0x80u | 0x100000u | 0x20000000u | 0x80000000u);
  CHECK_EQ(tcr_value(48, true, false), 0x10u | 0x100u | 0x400u | 0x3000u | 0x100000u | 0x1000000u | 0x4000000u | 0x30000000u | 0x80000000u);
  CHECK((tcr_value(36, false, false) & cb::kTcrEpd1) == 0 && (tcr_value(36, false, false) & 0x3F) == 28);
}

void test_ranges() {
  VaRange r = va_range(SpaceKind::Process, 48, false);
  CHECK(r.start == 4ull << 30 && r.bytes == (1ull << 48) - (4ull << 30));
  r = va_range(SpaceKind::Process, 48, true);
  CHECK(r.start == 4ull << 30 && r.bytes == 4ull << 30);
  r = va_range(SpaceKind::Process, 32, false);
  CHECK(r.bytes == 0);
  r = va_range(SpaceKind::Kernel, 48, false);
  CHECK(r.start == kKernelBase && r.bytes == (1ull << 48) - 4096);
  r = va_range(SpaceKind::Kernel, 39, false);
  CHECK(r.start == 0xFFFF'FF80'0000'0000ull);
  r = va_range(SpaceKind::Single32, 48, false);
  CHECK(r.start == 16ull << 20 && r.start + r.bytes == (4ull << 30) - 4096);
  CHECK(va_range(SpaceKind::Kernel, 50, false).bytes == 0);
}

void test_kernel_space() {
  DmaArena arena;
  CountingTlb tlb;
  AdrenoCsAddressSpace space(arena, SpaceKind::Kernel, 48, false);
  uint64_t iova = 0;
  CHECK(space.map(0x1000, 4096, 0, &iova) == VmStatus::NotReady);
  CHECK(space.initialize() && space.ready() && space.root() != 0);
  CHECK_EQ(space.ttbr(0), space.root());
  CHECK_EQ(space.ttbr(5), space.root() | 5ull << 48);
  space.set_tlb(&tlb);
  // A page.
  CHECK(space.map(0x8000'1000ull, 4096, 0, &iova) == VmStatus::Ok);
  CHECK(iova >= kKernelBase && (iova & 0xFFF) == 0);
  CHECK(space.translate(iova + 0x123).value_or(0) == 0x8000'1123ull);
  uint64_t entry = 0;
  uint32_t level = 9;
  CHECK(space.entry_for(iova, &entry, &level) && level == 3 && entry == (0x8000'1000ull | 0xE43u));
  // A 2 MiB block and a 1 GiB block where both addresses are aligned.
  uint64_t block2 = 0, block1 = 0;
  CHECK(space.map(0x4020'0000ull, 4ull << 20, kMapReadOnly, &block2, 2ull << 20) == VmStatus::Ok);
  CHECK(space.entry_for(block2 + (2ull << 20), &entry, &level) && level == 2 && (entry & 3) == 1 && (entry & pte::kAddressMask) == 0x4040'0000ull);
  CHECK((entry & pte::kApReadOnly) != 0);
  CHECK(space.map(0x1'0000'0000ull, 1ull << 30, 0, &block1, 1ull << 30) == VmStatus::Ok);
  CHECK(space.entry_for(block1 + 0x1234'5000, &entry, &level) && level == 1 && (entry & 3) == 1);
  CHECK(space.translate(block1 + 0x1234'5678).value_or(0) == 0x1'1234'5678ull);
  // Physical address not 2 MiB aligned: pages only.
  uint64_t pages = 0;
  CHECK(space.map(0x4060'1000ull, 2ull << 20, 0, &pages, 2ull << 20) == VmStatus::Ok);
  CHECK(space.entry_for(pages, &entry, &level) && level == 3);
  // Bad arguments.
  CHECK(space.map(0x1001, 4096, 0, &iova) == VmStatus::BadArgument);
  CHECK(space.map(0x1000, 4095, 0, &iova) == VmStatus::BadArgument);
  CHECK(space.map(0x1000, 4096, 0x80, &iova) == VmStatus::BadArgument);
  CHECK(space.map(0x1000, 4096, 0, &iova, 3000) == VmStatus::BadArgument);
  CHECK(space.map(0x1'0000'0000'0000ull, 4096, 0, &iova) == VmStatus::BadArgument);   // physical beyond 48 bits
  CHECK(space.bind(kKernelBase, 0x1000, 4096, 0) == VmStatus::WrongMode);
  // Unmap: entries gone, TLB flushed, range back.
  const uint64_t free_before = space.free_bytes();
  const uint32_t flushes = tlb.flushes;
  CHECK(space.unmap(block2) == VmStatus::Ok);
  CHECK(tlb.flushes == flushes + 1);
  CHECK(!space.translate(block2).has_value());
  CHECK(space.free_bytes() == free_before + (4ull << 20));
  CHECK(space.unmap(block2) == VmStatus::NotMapped);
  CHECK(space.unmap(iova + 4096) == VmStatus::NotMapped);
  tlb.fail = true;
  CHECK(space.unmap(block1) == VmStatus::TlbTimeout);
  CHECK(!space.translate(block1).has_value());
  tlb.fail = false;
  // Soft-pins (MSM_INFO_SET_IOVA): kept apart from the allocator.
  const uint64_t pin = kKernelBase + (100ull << 30);
  CHECK(space.map_pinned(pin, 0x9000'0000ull, 64 * 1024, 0) == VmStatus::Ok);
  CHECK(space.translate(pin + 0x10).value_or(0) == 0x9000'0010ull);
  CHECK(space.map_pinned(pin + 4096, 0x9000'0000ull, 4096, 0) == VmStatus::AlreadyMapped);
  CHECK(space.map_pinned(pin + 1, 0x9000'0000ull, 4096, 0) == VmStatus::BadArgument);
  CHECK(space.map_pinned(0x1000, 0x9000'0000ull, 4096, 0) == VmStatus::BadArgument);   // not in the TTBR1 half
  CHECK(space.unmap(pin) == VmStatus::Ok);
  CHECK(!space.translate(pin).has_value());
  // Re-pin inside the hole, then the rest of the hole.
  CHECK(space.map_pinned(pin + 8192, 0xA000'0000ull, 8192, 0) == VmStatus::Ok);
  CHECK(space.map_pinned(pin, 0xB000'0000ull, 8192, 0) == VmStatus::Ok);
  CHECK(space.map_pinned(pin + 16384, 0xC000'0000ull, 48 * 1024, 0) == VmStatus::Ok);
  CHECK(space.translate(pin + 8192).value_or(0) == 0xA000'0000ull && space.translate(pin + 16384).value_or(0) == 0xC000'0000ull);
  CHECK(space.unmap(pin + 8192) == VmStatus::Ok && space.unmap(pin) == VmStatus::Ok && space.unmap(pin + 16384) == VmStatus::Ok);
}

void test_out_of_memory() {
  // Every allocation index of a first map (three tables below the root) and of initialize().
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    AdrenoCsAddressSpace space(arena, SpaceKind::Process, 48, false);
    const uint64_t before = arena.live_device_allocations();
    arena.fail_after(n);
    if (!space.initialize()) {
      CHECK(arena.live_device_allocations() == before);
      continue;
    }
    uint64_t iova = 0;
    const VmStatus status = space.map(0x7000'0000ull, 4096, 0, &iova);
    if (status == VmStatus::OutOfMemory) {
      CHECK(space.free_bytes() == space.range().bytes);
      CHECK(!space.translate(space.range().start).has_value());
      continue;
    }
    CHECK(status == VmStatus::Ok && n >= 4);
    break;
  }
}

void test_vm_bind_space() {
  DmaArena arena;
  CountingTlb tlb;
  AdrenoCsAddressSpace space(arena, SpaceKind::Process, 48, false, false, true);
  CHECK(space.initialize());
  space.set_tlb(&tlb);
  uint64_t iova = 0;
  CHECK(space.map(0x1000, 4096, 0, &iova) == VmStatus::WrongMode);
  CHECK(space.unmap(0x1'0000'0000ull) == VmStatus::WrongMode);
  const uint64_t base = 0x2'0000'0000ull;
  // 4 KiB pages only, even where a block would fit.
  CHECK(space.bind(base, 0x4000'0000ull, 4ull << 20, 0) == VmStatus::Ok);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(space.entry_for(base + (2ull << 20), &entry, &level) && level == 3);
  CHECK(space.bind(base + 4096, 0x5000'0000ull, 4096, 0) == VmStatus::AlreadyMapped);
  // Part of a mapping can be unbound.
  CHECK(space.unbind(base + 4096, 8192) == VmStatus::Ok && tlb.flushes == 1);
  CHECK(!space.translate(base + 4096).has_value() && !space.translate(base + 8192).has_value());
  CHECK(space.translate(base).value_or(0) == 0x4000'0000ull && space.translate(base + 12288).value_or(0) == 0x4000'3000ull);
  CHECK(space.unbind(base + 1, 4096) == VmStatus::BadArgument);
  CHECK(space.bind(0x1000, 0x1000, 4096, 0) == VmStatus::BadArgument);   // below 4 GiB: outside the range
  // NULL mappings need the PRR page.
  CHECK(space.bind_null(base + (8ull << 20), 16384, 0) == VmStatus::NoPrr);
  driver::DmaBuffer prr;
  CHECK(allocate_prr_page(arena, prr) && prr.size() == 4096 && prr.view()[0] == 0);
  space.set_prr_page(prr.bus());
  CHECK(space.bind_null(base + (8ull << 20), 16384, 0) == VmStatus::Ok);
  for (uint64_t o = 0; o < 16384; o += 4096) CHECK(space.translate(base + (8ull << 20) + o).value_or(0) == prr.bus());
  CHECK(space.bind_null(base, 4096, 0) == VmStatus::AlreadyMapped);
  CHECK(space.bind_null(base + (8ull << 20) - 4096, 8192, 0) == VmStatus::AlreadyMapped);
  CHECK(!space.translate(base + (8ull << 20) - 4096).has_value());   // nothing was left behind
  CHECK(space.unbind(base, 16ull << 20) == VmStatus::Ok);
  CHECK(!space.translate(base).has_value() && !space.translate(base + (8ull << 20)).has_value());
  // Failure at every allocation index of a NULL mapping in a fresh space leaves nothing mapped.
  for (uint32_t n = 0; n < 8; ++n) {
    DmaArena a2;
    AdrenoCsAddressSpace s2(a2, SpaceKind::Process, 48, false, false, true);
    CHECK(s2.initialize());
    s2.set_prr_page(0x1234'5000ull);
    a2.fail_after(n);
    // 8 MiB across a 2 MiB boundary: two leaf tables.
    const VmStatus status = s2.bind_null(base + (2ull << 20) - 4096, 8192, 0);
    if (status == VmStatus::Ok) break;
    CHECK(status == VmStatus::OutOfMemory);
    CHECK(!s2.translate(base + (2ull << 20) - 4096).has_value());
  }
  // The 4 GB quirk limits the range.
  AdrenoCsAddressSpace quirk(arena, SpaceKind::Process, 48, false, true, true);
  CHECK(quirk.initialize());
  CHECK(quirk.bind(8ull << 30, 0x1000, 4096, 0) == VmStatus::BadArgument);
  CHECK(quirk.bind((8ull << 30) - 4096, 0x1000, 4096, 0) == VmStatus::Ok);
}

void test_single32() {
  DmaArena arena;
  AdrenoCsAddressSpace space(arena, SpaceKind::Single32, 48, false);
  CHECK(space.initialize());
  uint64_t iova = 0;
  CHECK(space.map(0x1000'0000ull, 8192, 0, &iova) == VmStatus::Ok);
  CHECK(iova >= (16ull << 20) && iova < (4ull << 30));
  CHECK(space.translate(iova + 4096).value_or(0) == 0x1000'1000ull);
}

void test_context_bank() {
  DmaArena arena;
  drivertest::FakeDriverTime time;
  RegisterModel bank("cb0", cb::kBankBytes);
  RegisterModel global1("gr1", 0x1000);
  RegisterModel base("smmu", 0x8000);
  AdrenoCsContextBank cb(bank, time, 2, &global1, &base);
  AdrenoCsAddressSpace kernel_space(arena, SpaceKind::Kernel, 48, false);
  AdrenoCsAddressSpace process(arena, SpaceKind::Process, 48, false);
  CHECK(cb.attach_kernel(kernel_space, 48, false) == BankStatus::BadArgument);   // no table yet
  CHECK(kernel_space.initialize() && process.initialize());
  CHECK(cb.attach_kernel(kernel_space, 48, false) == BankStatus::Ok);
  const uint64_t ttbr1 = kernel_space.ttbr(0);
  CHECK(bank.wrote_exactly({{cb::kMair0, 0xf404ff44u}, {cb::kMair1, 0}, {cb::kTtbr1, static_cast<uint32_t>(ttbr1)}, {cb::kTtbr1 + 4, ttbr1 >> 32},
                            {cb::kTtbr0, 0}, {cb::kTtbr0 + 4, 0}, {cb::kTcr, tcr_value(48, false, true)}, {cb::kContextIdr, 0}, {cb::kActlr, 0x303},
                            {cb::kSctlr, cb::kSctlrM | cb::kSctlrCfie | cb::kSctlrCfcfg | cb::kSctlrHupcf}, {cb::kTlbiAll, 1}, {cb::kTlbSync, 0}}));
  CHECK(!cb.split_mode());
  // The first per-process table: TTBR0, then TCR without EPD0 / EPD1, then a flush. The second only changes TTBR0.
  bank.clear_log();
  CHECK(cb.enter_split_mode(process, 48, false) == BankStatus::Ok && cb.split_mode());
  const uint64_t ttbr0 = process.ttbr(0);
  CHECK(bank.wrote_exactly({{cb::kTtbr0, static_cast<uint32_t>(ttbr0)}, {cb::kTtbr0 + 4, ttbr0 >> 32}, {cb::kTcr, tcr_value(48, false, false)},
                            {cb::kTlbiAll, 1}, {cb::kTlbSync, 0}}));
  CHECK((tcr_value(48, false, false) & (cb::kTcrEpd0 | cb::kTcrEpd1)) == 0);
  bank.clear_log();
  CHECK(cb.enter_split_mode(process, 48, false) == BankStatus::Ok);
  CHECK(bank.writes_to(cb::kTcr).empty() && bank.writes_to(cb::kTtbr0).size() == 1);
  CHECK(cb.enter_split_mode(kernel_space, 48, false) == BankStatus::BadArgument);
  // The TLB flush times out when SACTIVE stays set (after 1 s, on the virtual clock).
  bank.poke(cb::kTlbStatus, 1);
  const uint64_t waited = time.total_delay_us();
  CHECK(!cb.flush_tlb());
  CHECK(time.total_delay_us() - waited >= AdrenoCsContextBank::kTlbSyncTimeoutUs);
  // Through the address space: unmap reports the timeout.
  kernel_space.set_tlb(&cb);
  uint64_t iova = 0;
  CHECK(kernel_space.map(0x1000, 4096, 0, &iova) == VmStatus::Ok);
  CHECK(kernel_space.unmap(iova) == VmStatus::TlbTimeout);
  bank.poke(cb::kTlbStatus, 0);
  CHECK(cb.flush_tlb());
  // PRR (9.6): the page address, then ACTLR bit 5 by read-modify-write.
  bank.clear_log();
  CHECK(cb.enable_prr(0x12'3456'7000ull) == BankStatus::Ok);
  CHECK(base.wrote_exactly({{kGfxPrrCfgLaddr, 0x3456'7000u}, {kGfxPrrCfgUaddr, 0x12}}));
  CHECK(bank.wrote_exactly({{cb::kActlr, 0x323}}));
  CHECK(cb.enable_prr(0x1001) == BankStatus::BadArgument);
  AdrenoCsContextBank no_base(bank, time);
  CHECK(no_base.enable_prr(0x1000) == BankStatus::BadArgument);
  // Stall on and off keep HUPCF (Linux).
  bank.clear_log();
  cb.set_stall(false);
  cb.set_stall(true);
  CHECK(bank.wrote_exactly({{cb::kSctlr, cb::kSctlrM | cb::kSctlrCfie | cb::kSctlrHupcf},
                            {cb::kSctlr, cb::kSctlrM | cb::kSctlrCfie | cb::kSctlrHupcf | cb::kSctlrCfcfg}}));
  // KGSL's terminate path (15.4).
  bank.clear_log();
  cb.mask_fault_interrupt();
  cb.terminate_stalled();
  cb.rearm();
  CHECK(bank.wrote_exactly({{cb::kSctlr, cb::kSctlrM | cb::kSctlrHupcf | cb::kSctlrCfcfg}, {cb::kSctlr, cb::kSctlrM}, {cb::kFsr, 0xFFFFFFFFu},
                            {cb::kResume, 1}, {cb::kFsr, 0xFFFFFFFFu}, {cb::kSctlr, cb::kSctlrM | cb::kSctlrCfie}}));
  bank.clear_log();
  cb.resume(false);
  cb.resume(true);
  cb.clear_fault(fsr::kTf);
  CHECK(bank.wrote_exactly({{cb::kResume, 0}, {cb::kResume, 1}, {cb::kFsr, fsr::kTf}}));
  // Other fault modes at attach.
  for (auto [mode, bits] : {std::pair{FaultMode::LinuxNoStall, cb::kSctlrHupcf}, std::pair{FaultMode::HaltOnFault, cb::kSctlrCfcfg},
                            std::pair{FaultMode::TerminateOthersProceed, cb::kSctlrHupcf}, std::pair{FaultMode::TerminateFeature, 0u}}) {
    CHECK(cb.attach_kernel(kernel_space, 48, false, mode) == BankStatus::Ok);
    CHECK(cb.sctlr_shadow() == (cb::kSctlrM | cb::kSctlrCfie | bits));
  }
  // A3xx/A4xx single space through TTBR0 with TTBR1 walks off.
  AdrenoCsAddressSpace single(arena, SpaceKind::Single32, 32, false);
  CHECK(single.initialize());
  bank.clear_log();
  CHECK(cb.attach_kernel(single, 48, false) == BankStatus::Ok);
  CHECK(bank.writes_to(cb::kTcr).back() == (tcr_value(32, false, false) | cb::kTcrEpd1));
  CHECK(bank.writes_to(cb::kTtbr0).front() == static_cast<uint32_t>(single.root()));
  // Fault capture.
  bank.poke(cb::kFsr, fsr::kPf | fsr::kSs);
  bank.poke(cb::kFsynr0, (2u << 16) | (1u << 4) | 1);
  bank.poke(cb::kFsynr1, 3);
  bank.poke(cb::kFar, 0x5678'9000);
  bank.poke(cb::kFar + 4, 0x1);
  bank.poke(cb::kTtbr0, 0xAB000);
  bank.poke(cb::kContextIdr, 77);
  global1.poke(cbfrsynra(2), 0xFFFF0005u);
  const SmmuFault fault = cb.capture_fault();
  CHECK(fault.fsr == (fsr::kPf | fsr::kSs) && fault.stalled() && fault.faulted());
  CHECK(fault.far == 0x1'5678'9000ull && fault.stream_id == 5 && fault.ttbr0 == 0xAB000 && fault.contextidr == 77 && fault.fsynr1 == 3);
  const FaultSyndrome syndrome = decode_fsynr0(fault.fsynr0);
  CHECK(syndrome.write && syndrome.privilege == 1 && syndrome.context_bank == 2 && !syndrome.instruction && !syndrome.page_table_walk);
  CHECK(strcmp(fsr_fault_name(fault.fsr), "permission") == 0 && strcmp(fsr_fault_name(fsr::kTf), "translation") == 0);
  CHECK(strcmp(fsr_fault_name(fsr::kMulti), "multiple") == 0 && strcmp(fsr_fault_name(0), "none") == 0);
  CHECK(!SmmuFault{}.faulted());
}

void test_fault_decoding() {
  FaultBlock b = decode_fault_block(Generation::A6xx, false, 0, 0);
  CHECK(b.unit == FaultUnit::Cp);
  CHECK(decode_fault_block(Generation::A6xx, false, 4, 0).unit == FaultUnit::Ccu);
  CHECK(decode_fault_block(Generation::A6xx, false, 5, 0).unit == FaultUnit::Unknown);
  CHECK(decode_fault_block(Generation::A7xx, false, 5, 0).unit == FaultUnit::FlagCache);
  CHECK(decode_fault_block(Generation::A6xx, false, 6, 0).unit == FaultUnit::CdpPrefetch);
  CHECK(decode_fault_block(Generation::A8xx, false, 7, 0).unit == FaultUnit::Gmu);
  b = decode_fault_block(Generation::A6xx, false, 0xFF03, 0x81 | 0x5);   // only FSYNR1 bits 7:0, client bits 2:0
  CHECK(b.block_id == 3 && b.unit == FaultUnit::UcheClient && b.client == 5 && strcmp(a6xx_uche_client_name(b.client), "PC") == 0);
  CHECK(decode_fault_block(Generation::A6xx, false, 3, 7).unit == FaultUnit::Unknown);
  CHECK(decode_fault_block(Generation::A6xx, false, 2, 0x80).unit == FaultUnit::Tp);
  CHECK(decode_fault_block(Generation::A6xx, false, 2, 0x82).unit == FaultUnit::TpOrVfd);
  CHECK(decode_fault_block(Generation::A6xx, false, 1, 0).unit == FaultUnit::Uche);
  b = decode_fault_block(Generation::A6xx, true, 3, 0x87);
  CHECK(b.unit == FaultUnit::UcheClient && b.client == 7);
  CHECK(decode_fault_block(Generation::A6xx, true, 3, 0x88).unit == FaultUnit::Unknown);
  CHECK(decode_fault_block(Generation::A6xx, true, 1, 0).unit == FaultUnit::Uche);
  CHECK(decode_fault_block(Generation::A7xx, false, 3, 15).unit == FaultUnit::UcheClient);
  CHECK(decode_fault_block(Generation::A7xx, false, 3, 16).unit == FaultUnit::Unknown);
  CHECK(decode_fault_block(Generation::A8xx, false, 3, 16).unit == FaultUnit::UcheClient);   // STCHE
  CHECK(decode_fault_block(Generation::A7xx, false, 8, 4).unit == FaultUnit::LpacClient);
  CHECK(decode_fault_block(Generation::A7xx, false, 8, 2).unit == FaultUnit::Unknown);
  CHECK(decode_fault_block(Generation::A7xx, false, 2, 0).unit == FaultUnit::LpacCatchAll);
  CHECK(decode_fault_block(Generation::A7xx, false, 1, 0).unit == FaultUnit::BrBvCatchAll);
  CHECK(strcmp(fault_unit_name(FaultUnit::LpacCatchAll), "LPAC") == 0 && strcmp(a6xx_uche_client_name(0), "VFD") == 0);
  CHECK(kUcheClientPfInit == 0x81 && kUcheClientPfA6xx == 0xe19 && kUcheClientPfA8xx == 0xe11);
  // Stall policy (15.4).
  AdrenoCsStallPolicy policy;
  CHECK(policy.stall_enabled());
  CHECK(policy.on_fault(fsr::kTf | fsr::kSs, 1000) && policy.dump_pending() && !policy.stall_enabled());
  CHECK(!policy.on_fault(fsr::kTf | fsr::kSs, 2000));   // a dump is still waiting
  CHECK(!policy.on_submit(2000 + 499'999));
  CHECK(!policy.on_submit(2000 + 500'000));   // off long enough, but the dump has not been read
  policy.dump_consumed();
  CHECK(policy.on_submit(2000 + 500'000) && policy.stall_enabled());
  CHECK(!policy.on_submit(3'000'000));   // already on
  CHECK(!policy.on_fault(fsr::kTf, 4'000'000) && !policy.dump_pending());   // not stalled: no dump
}

void test_always_on() {
  CHECK(always_on_to_ns(0) == 0 && always_on_to_ns(192) == 10000 && always_on_to_ns(kAlwaysOnHz) == 1'000'000'000ull);
  CHECK(always_on_to_ns(1) == 52 && always_on_to_ns(191) == 9947);
  for (uint64_t t : {0x1234'5678'9ABCull, 0xFFFF'FFFF'FFFFull, 0x0123'4567'89AB'CDEFull}) {
    const unsigned __int128 reference = static_cast<unsigned __int128>(t) * 10000 / 192;
    CHECK(always_on_to_ns(t) == static_cast<uint64_t>(reference));
  }
  CHECK(kAutoSuspendDelayMs == 66);
}

void test_threads() {
  DmaArena arena(256ull << 20);
  CountingTlb tlb;
  AdrenoCsAddressSpace space(arena, SpaceKind::Process, 48, false);
  CHECK(space.initialize());
  space.set_tlb(&tlb);
  constexpr int kThreads = 4, kRounds = 200;
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      std::vector<uint64_t> mine;
      for (int i = 0; i < kRounds; ++i) {
        uint64_t iova = 0;
        const uint64_t physical = (uint64_t(t + 1) << 32) + uint64_t(i) * 8192;
        if (space.map(physical, 8192, 0, &iova) != VmStatus::Ok) { ++errors; continue; }
        if (space.translate(iova + 4096).value_or(0) != physical + 4096) ++errors;
        mine.push_back(iova);
        if (i % 3 == 0) {
          if (space.unmap(mine.front()) != VmStatus::Ok) ++errors;
          mine.erase(mine.begin());
        }
      }
      for (uint64_t iova : mine) if (space.unmap(iova) != VmStatus::Ok) ++errors;
    });
  }
  for (auto& thread : threads) thread.join();
  CHECK(errors == 0);
  CHECK(space.free_bytes() == space.range().bytes);
  CHECK(tlb.flushes == uint32_t(kThreads * kRounds));
}

}  // namespace

int main() {
  test_shapes_and_entries();
  test_ranges();
  test_kernel_space();
  test_out_of_memory();
  test_vm_bind_space();
  test_single32();
  test_context_bank();
  test_fault_decoding();
  test_always_on();
  test_threads();
  if (g_failed) {
    printf("AdrenoCsSmmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsSmmuTest: all passed\n");
  return 0;
}
