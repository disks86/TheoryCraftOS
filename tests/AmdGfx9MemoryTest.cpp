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

// Host test of the memory placement of a GFX9 GPU (docs/Hardware/AMD/Vega.md 4.1, 7.2 steps 3-4, 9.1, 9.9): CPU access to VRAM through
// the BAR 0 aperture and MM_INDEX (the split, bounds, the PTE half order), the GART table in VRAM (attach, clear, bind, unbind, refusals),
// the BAR size from the Resizable BAR capability (sizes, a missing capability, a looping list), the VBIOS reservation per chip, the VRAM
// heap, and the GTT (bind, alignment, the flush, every failure path, release, quarantine, restore after VRAM was lost, slot exhaustion,
// the destructor, and several threads at once).
#include <stdio.h>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Vram;
using amdgfx9test::TestAllocator;
namespace pte = hardware::amd_core::pte;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

struct VramRig {
  VramRig(uint64_t vram_bytes, uint64_t aperture_bytes, bool with_aperture = true)
      : vram(vram_bytes, aperture_bytes), mmio(gpu.bar, time), access(mmio, with_aperture ? &vram.aperture : nullptr, vram_bytes) {
    vram.attach_index(gpu.bar);
  }
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  FakeAmdGfx9Vram vram;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdGfx9VramAccess access;
};

void test_vram_access() {
  VramRig rig(4 * kMiB, 64 * 1024);
  CHECK_EQ(rig.access.aperture_bytes(), 64 * 1024);
  CHECK(rig.access.write32(0x100, 0x11223344));
  CHECK(rig.access.write32(64 * 1024, 0x55667788));          // first word past the aperture
  CHECK(rig.access.write32(4 * kMiB - 4, 0xCAFEF00D));       // last word of VRAM
  const auto stores = rig.vram.stores();
  CHECK_EQ(stores.size(), 3);
  CHECK(!stores[0].through_index);
  CHECK(stores[1].through_index);
  CHECK(stores[2].through_index);
  CHECK_EQ(rig.vram.word(0x100), 0x11223344);
  CHECK_EQ(rig.vram.word(64 * 1024), 0x55667788);
  CHECK_EQ(rig.vram.word(4 * kMiB - 4), 0xCAFEF00D);
  uint32_t v = 0;
  CHECK(rig.access.read32(0x100, &v) && v == 0x11223344);
  CHECK(rig.access.read32(64 * 1024, &v) && v == 0x55667788);
  CHECK(rig.access.read32(4 * kMiB - 4, &v) && v == 0xCAFEF00D);
  // Bounds and alignment.
  rig.vram.clear_log();
  CHECK(!rig.access.write32(4 * kMiB, 1));
  CHECK(!rig.access.write32(2, 1));
  CHECK(!rig.access.write32(~uint64_t{0} - 3, 1));
  CHECK(!rig.access.read32(4 * kMiB, &v));
  uint64_t q = 0;
  CHECK(!rig.access.write64(4 * kMiB - 4, 1));
  CHECK(!rig.access.write64(4, 1));                          // not 8-byte aligned
  CHECK(!rig.access.read64(4 * kMiB, &q));
  CHECK(!rig.access.fill32(4 * kMiB - 8, 12, 0));
  CHECK(!rig.access.fill32(0, 6, 0));
  CHECK_EQ(rig.vram.stores().size(), 0);
  // A 64-bit value across the aperture's end.
  CHECK(rig.access.write64(64 * 1024 - 8, 0x0123456789ABCDEFull));
  CHECK(rig.access.read64(64 * 1024 - 8, &q) && q == 0x0123456789ABCDEFull);

  // An aperture larger than VRAM is clipped; no aperture: everything through MM_INDEX.
  VramRig big(1 * kMiB, 8 * kMiB);
  CHECK_EQ(big.access.aperture_bytes(), 1 * kMiB);
  VramRig none(1 * kMiB, 1 * kMiB, false);
  CHECK_EQ(none.access.aperture_bytes(), 0);
  CHECK(none.access.write32(0, 7));
  CHECK(none.vram.stores()[0].through_index);
  CHECK(none.access.read32(0, &v) && v == 7);
}

void test_pte_half_order() {
  VramRig rig(1 * kMiB, 1 * kMiB);
  // Becoming valid: the high half first, VALID last.
  CHECK(rig.access.write64(0x1000, 0x0000123456789000ull | pte::kValid));
  auto s = rig.vram.stores();
  CHECK_EQ(s.size(), 2);
  CHECK_EQ(s[0].offset, 0x1004);
  CHECK_EQ(s[1].offset, 0x1000);
  // Becoming invalid: the low half (with VALID) first.
  rig.vram.clear_log();
  CHECK(rig.access.write64(0x1000, 0));
  s = rig.vram.stores();
  CHECK_EQ(s.size(), 2);
  CHECK_EQ(s[0].offset, 0x1000);
  CHECK_EQ(s[1].offset, 0x1004);
}

void test_gart_in_vram() {
  VramRig rig(16 * kMiB, 1 * kMiB);
  rig.vram.fill = 0xFF;   // garbage left by the firmware
  AmdGfx9Gart gart;
  constexpr uint64_t kGart = 2 * kMiB;           // 512 pages, 4 KiB table
  constexpr uint64_t kStart = 0x0000FF0000000000ull;
  // Refusals.
  CHECK(gart.attach_vram(rig.access, 0x800, 0x8000000000ull, kStart, kGart) == GmcStatus::kBadValue);           // misaligned table
  CHECK(gart.attach_vram(rig.access, 16 * kMiB - 0x1000, 0x8000000000ull, kStart, 4 * kMiB) == GmcStatus::kBadValue);   // past VRAM
  CHECK(gart.attach_vram(rig.access, 0, 0x8000000000ull, kStart, 0) == GmcStatus::kBadValue);
  CHECK(gart.attach_vram(rig.access, 0, 0x8000000800ull, kStart, kGart) == GmcStatus::kBadValue);                // table MC misaligned
  CHECK(gart.attach_vram(rig.access, 0, 0x8000000000ull, kStart + 0x10, kGart) == GmcStatus::kBadValue);
  CHECK(!gart.attached());
  // A table straddling the aperture's end: the clear reaches both parts.
  const uint64_t table = 1 * kMiB - 0x1000;   // the last page of the aperture; the second page of the 8 KiB table is past it
  CHECK(gart.attach_vram(rig.access, table, 0x8000000000ull + table, kStart, 2 * kGart) == GmcStatus::kOk);   // 8 KiB table
  CHECK(gart.in_vram());
  CHECK_EQ(gart.pages(), 1024);
  CHECK_EQ(gart.table_offset(), table);
  for (uint64_t page = 0; page < 1024; ++page) CHECK_EQ(rig.vram.qword(table + 8 * page), 0);
  bool any_index = false, any_aperture = false;
  for (const auto& st : rig.vram.stores()) (st.through_index ? any_index : any_aperture) = true;
  CHECK(any_index && any_aperture);
  CHECK_EQ(gart.pde(), (0x8000000000ull + table) | pte::kValid);
  // Bind, read back, unbind.
  const uint64_t pages[] = {0x10000, 0x23000, 0xFFFFFFFFF000ull};
  CHECK(gart.bind(1020, ArrayView<const uint64_t>(pages, 3), true, true) == GmcStatus::kOk);   // the last entries are past the aperture
  for (int i = 0; i < 3; ++i) {
    CHECK_EQ(gart.entry(1020 + i), pages[i] | gart_pte_flags(true, true));
    CHECK_EQ(rig.vram.qword(table + 8 * (1020 + i)), pages[i] | gart_pte_flags(true, true));
  }
  CHECK(gart.bind_contiguous(0, 0x40000000, 4, false, false) == GmcStatus::kOk);
  for (int i = 0; i < 4; ++i) CHECK_EQ(gart.entry(i), (0x40000000ull + 4096u * i) | gart_pte_flags(false, false));
  CHECK(gart.unbind(1020, 3) == GmcStatus::kOk);
  for (int i = 0; i < 3; ++i) CHECK_EQ(gart.entry(1020 + i), 0);
  // Nothing written when a page is out of range or misaligned.
  rig.vram.clear_log();
  const uint64_t bad[] = {0x1000, 0x1234};
  CHECK(gart.bind(0, ArrayView<const uint64_t>(bad, 2), true, true) == GmcStatus::kBadValue);
  CHECK(gart.bind(1023, ArrayView<const uint64_t>(pages, 2), true, true) == GmcStatus::kBadValue);
  CHECK(gart.bind_contiguous(1, 0xFFFFFFFFF000ull, 2, true, true) == GmcStatus::kBadValue);   // the second page leaves 48 bits
  CHECK(gart.unbind(1000, 25) == GmcStatus::kBadValue);
  CHECK_EQ(rig.vram.stores().size(), 0);
  CHECK_EQ(gart.entry(5000), 0);
  CHECK_EQ(AmdGfx9Gart::table_bytes(512 * kMiB), 1 * kMiB);
}

// --- BAR size ----------------------------------------------------------------------------------------------------------------

class RebarPci final : public hardware::IPciBus {
 public:
  const char* name() const override { return "rebar pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    const auto it = config.find(offset);
    return it == config.end() ? 0 : it->second;
  }
  void write32(hardware::PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }
  std::map<uint16_t, uint32_t> config;
};

void test_rebar() {
  RebarPci pci;
  const hardware::PciAddress at{3, 0, 0};
  CHECK_EQ(bar_bytes_from_rebar(pci, at, 0), 0);              // no extended space
  pci.config[0x100] = 0x15010001;                            // AER (ID 1), next 0x150
  pci.config[0x150] = 0x00010015;                            // Resizable BAR, last
  pci.config[0x158] = (8u << 8) | (2u << 5) | 0;              // BAR 0: 256 MiB, two BARs listed
  pci.config[0x160] = (1u << 8) | 2;                          // BAR 2: 2 MiB
  CHECK_EQ(bar_bytes_from_rebar(pci, at, 0), 256 * kMiB);
  CHECK_EQ(bar_bytes_from_rebar(pci, at, 2), 2 * kMiB);
  CHECK_EQ(bar_bytes_from_rebar(pci, at, 5), 0);
  pci.config[0x158] = (15u << 8) | (2u << 5) | 0;             // 32 GiB (a resized BAR)
  CHECK_EQ(bar_bytes_from_rebar(pci, at, 0), 32ull << 30);
  pci.config[0x158] = (63u << 8) | (2u << 5) | 0;             // larger than 64 bits can say
  CHECK_EQ(bar_bytes_from_rebar(pci, at, 0), 0);
  // A list that loops on itself ends.
  RebarPci loop;
  loop.config[0x100] = 0x10010001;
  CHECK_EQ(bar_bytes_from_rebar(loop, at, 0), 0);
  // A next pointer into the standard space ends the walk.
  RebarPci low;
  low.config[0x100] = 0x04010001;
  CHECK_EQ(bar_bytes_from_rebar(low, at, 0), 0);
  RebarPci gone;
  gone.config[0x100] = 0xFFFFFFFF;
  CHECK_EQ(bar_bytes_from_rebar(gone, at, 0), 0);
}

void test_vbios_reservation() {
  hardware::amd_core::StolenVram s;
  PreOsDisplay vga{true, true, 0, 0};
  CHECK(vbios_reservation(Chip::kVega20, vga, 16384 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 9 * kMiB);
  CHECK_EQ(s.first_bytes, 9 * kMiB);
  PreOsDisplay fhd{true, false, 1920, 1080};
  CHECK(vbios_reservation(Chip::kVega20, fhd, 16384 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 1920ull * 1080 * 4);
  PreOsDisplay small{true, false, 1024, 768};
  CHECK(vbios_reservation(Chip::kVega10, small, 8192 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 9 * kMiB);                              // Vega 10 keeps 9 MiB
  CHECK(vbios_reservation(Chip::kRenoir, small, 512 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 9 * kMiB);
  PreOsDisplay uhd{true, false, 3840, 2160};
  CHECK(vbios_reservation(Chip::kVega10, uhd, 8192 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.first_bytes, 9 * kMiB);
  CHECK_EQ(s.rest_bytes, 3840ull * 2160 * 4 - 9 * kMiB);
  // No display, a VF, too little VRAM, an unknown pre-OS state.
  CHECK(vbios_reservation(Chip::kArcturus, PreOsDisplay{}, 32768 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 0);
  CHECK(vbios_reservation(Chip::kVega10, uhd, 8192 * kMiB, true, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 0);
  CHECK(vbios_reservation(Chip::kVega10, vga, 16 * kMiB, false, &s) == ReservationError::kNone);
  CHECK_EQ(s.total(), 0);
  s.first_bytes = 77;
  CHECK(vbios_reservation(Chip::kVega10, PreOsDisplay{}, 8192 * kMiB, false, &s) == ReservationError::kUnknownDisplay);
  CHECK_EQ(s.total(), 0);
}

void test_vram_heap() {
  AmdGfx9VramHeap heap;
  hardware::amd_core::StolenVram stolen;
  stolen.first_bytes = 9 * kMiB - 100;   // rounded up to a page
  CHECK(!heap.allocate(4096, 4096));     // before init
  CHECK(heap.init(64 * kMiB, stolen));
  CHECK_EQ(heap.reserved_bytes(), 9 * kMiB);
  const Optional<uint64_t> a = heap.allocate(100, 4096);
  CHECK(a && *a == 9 * kMiB);
  const Optional<uint64_t> b = heap.allocate(4096, 1 * kMiB);
  CHECK(b && (*b % kMiB) == 0 && *b >= 9 * kMiB + 4096);
  CHECK(!heap.allocate(4096, 1000));     // not a power of two
  CHECK(!heap.allocate(4096, 2048));     // below a page
  CHECK(!heap.allocate(0, 4096));
  CHECK(!heap.allocate(~uint64_t{0}, 4096));
  CHECK(!heap.allocate(64 * kMiB, 4096));
  CHECK(!heap.release(*a + 4096));
  CHECK(!heap.reserve(*a, 4096));        // in use
  CHECK(!heap.reserve(63 * kMiB, 2 * kMiB));   // leaves VRAM
  CHECK(heap.reserve(60 * kMiB, 4 * kMiB));
  CHECK_EQ(heap.reserved_bytes(), 13 * kMiB);
  CHECK(heap.release(*a));
  CHECK(!heap.release(*a));
  const Optional<uint64_t> c = heap.allocate(4096, 4096);
  CHECK(c && *c == *a);                  // first fit reuses the space
  // A reservation as large as VRAM, or no VRAM.
  stolen.first_bytes = 64 * kMiB;
  CHECK(!heap.init(64 * kMiB, stolen));
  CHECK(!heap.init(0, hardware::amd_core::StolenVram{}));
  CHECK(heap.init(64 * kMiB, hardware::amd_core::StolenVram{}));
  CHECK_EQ(*heap.allocate(4096, 4096), 0);
}

// --- GTT ---------------------------------------------------------------------------------------------------------------------

class CountingFlush final : public IGartFlush {
 public:
  bool gart_changed() override {
    ++count;
    return !fail;
  }
  std::atomic<int> count{0};
  bool fail = false;
};

struct GttRig {
  explicit GttRig(uint64_t gart_bytes = 2 * kMiB) : vram(16 * kMiB, 16 * kMiB), gtt(allocator, gart, flush) {
    vram.vram.logging = false;
    CHECK(gart.attach_vram(vram.access, 0, 0x8000000000ull, kStart, gart_bytes) == GmcStatus::kOk);
    CHECK(gtt.init() == GttStatus::kOk);
  }
  static constexpr uint64_t kStart = 0x0000FF0000000000ull;
  VramRig vram;
  TestAllocator allocator;
  AmdGfx9Gart gart;
  CountingFlush flush;
  AmdGfx9Gtt gtt;
};

bool bound_to(const AmdGfx9Gart& gart, const GttBuffer& b) {
  const uint64_t first = (b.gpu_address - gart.gart_start()) >> 12;
  for (uint64_t i = 0; i < b.cpu.size() / 4096; ++i) {
    if (gart.entry(first + i) != ((b.bus_address + 4096 * i) | gart_pte_flags(true, true))) return false;
  }
  return true;
}

void test_gtt_basics() {
  // Not ready without a GART.
  {
    VramRig vr(1 * kMiB, 1 * kMiB);
    TestAllocator allocator;
    AmdGfx9Gart gart;
    CountingFlush flush;
    AmdGfx9Gtt gtt(allocator, gart, flush);
    CHECK(gtt.init() == GttStatus::kNotReady);
    GttBuffer b;
    CHECK(gtt.allocate(4096, 4096, &b) == GttStatus::kNotReady);
    CHECK(!b.valid());
  }
  GttRig rig;
  GttBuffer a, b;
  CHECK(rig.gtt.allocate(5000, 4096, &a) == GttStatus::kOk);
  CHECK(a.valid());
  CHECK_EQ(a.cpu.size(), 8192);
  CHECK(a.gpu_address >= GttRig::kStart && a.gpu_address < GttRig::kStart + 2 * kMiB);
  CHECK(bound_to(rig.gart, a));
  CHECK_EQ(rig.flush.count.load(), 1);
  bool zero = true;
  for (uint8_t byte : a.cpu) zero &= byte == 0;
  CHECK(zero);
  CHECK(rig.gtt.allocate(4096, 64 * 1024, &b) == GttStatus::kOk);
  CHECK_EQ(b.gpu_address % (64 * 1024), 0);
  CHECK(b.gpu_address != a.gpu_address);
  CHECK(bound_to(rig.gart, b));
  CHECK_EQ(rig.gtt.live(), 2);
  // Re-init while buffers are live is refused.
  CHECK(rig.gtt.init() == GttStatus::kBadArgument);
  // Bad arguments and no room.
  GttBuffer c;
  CHECK(rig.gtt.allocate(0, 4096, &c) == GttStatus::kBadArgument);
  CHECK(rig.gtt.allocate(4096, 3000, &c) == GttStatus::kBadArgument);
  CHECK(rig.gtt.allocate(4 * kMiB, 4096, &c) == GttStatus::kNoSpace);
  CHECK(!c.valid());
  // Release unbinds and flushes.
  const uint64_t first = (a.gpu_address - GttRig::kStart) >> 12;
  const int flushes = rig.flush.count.load();
  rig.gtt.release(a);
  CHECK(!a.valid());
  CHECK_EQ(rig.gart.entry(first), 0);
  CHECK_EQ(rig.gart.entry(first + 1), 0);
  CHECK_EQ(rig.flush.count.load(), flushes + 1);
  CHECK_EQ(rig.gtt.live(), 1);
  rig.gtt.release(a);   // already released: ignored
  CHECK_EQ(rig.gtt.live(), 1);
  GttBuffer forged;
  forged.slot = 999;
  rig.gtt.release(forged);
  CHECK_EQ(rig.gtt.live(), 1);
  rig.gtt.release(b);
  CHECK_EQ(rig.gtt.live(), 0);
}

void test_gtt_failures() {
  GttRig rig;
  // No DMA memory: the GART range is given back.
  rig.allocator.fail_at = 0;
  rig.allocator.count = 0;
  GttBuffer a;
  CHECK(rig.gtt.allocate(4096, 4096, &a) == GttStatus::kNoMemory);
  rig.allocator.fail_at = -1;
  CHECK(rig.gtt.allocate(2 * kMiB, 4096, &a) == GttStatus::kOk);   // the whole aperture is free again
  rig.gtt.release(a);
  // The flush fails: unbound, freed, the range back.
  rig.flush.fail = true;
  GttBuffer b;
  CHECK(rig.gtt.allocate(8192, 4096, &b) == GttStatus::kGartFailed);
  CHECK(!b.valid());
  CHECK_EQ(rig.gtt.live(), 0);
  for (uint64_t page = 0; page < 512; ++page) CHECK_EQ(rig.gart.entry(page), 0);
  rig.flush.fail = false;
  // Release whose flush fails: the memory is kept (quarantined), not handed back.
  CHECK(rig.gtt.allocate(8192, 4096, &b) == GttStatus::kOk);
  rig.flush.fail = true;
  rig.gtt.release(b);
  CHECK_EQ(rig.gtt.quarantined(), 1);
  CHECK_EQ(rig.gtt.live(), 1);
  rig.flush.fail = false;
  // Slot exhaustion.
  std::vector<GttBuffer> many(AmdGfx9Gtt::kSlots);
  uint32_t ok = 0;
  for (GttBuffer& m : many) ok += rig.gtt.allocate(4096, 4096, &m) == GttStatus::kOk;
  CHECK_EQ(ok, AmdGfx9Gtt::kSlots - 1);   // one slot is the quarantined buffer
  GttBuffer extra;
  CHECK(rig.gtt.allocate(4096, 4096, &extra) == GttStatus::kNoMemory);
  for (GttBuffer& m : many) rig.gtt.release(m);
  CHECK_EQ(rig.gtt.live(), 1);
}

void test_gtt_restore_and_destructor() {
  VramRig vr(16 * kMiB, 16 * kMiB);
  vr.vram.logging = false;
  TestAllocator allocator;
  AmdGfx9Gart gart;
  CountingFlush flush;
  CHECK(gart.attach_vram(vr.access, 0, 0x8000000000ull, GttRig::kStart, 2 * kMiB) == GmcStatus::kOk);
  uint64_t first = 0;
  {
    AmdGfx9Gtt gtt(allocator, gart, flush);
    CHECK(gtt.init() == GttStatus::kOk);
    GttBuffer a;
    CHECK(gtt.allocate(3 * 4096, 4096, &a) == GttStatus::kOk);
    first = (a.gpu_address - GttRig::kStart) >> 12;
    // VRAM lost (a power-off): the table is garbage until the GART is attached again and the GTT restores it.
    vr.vram.fill = 0xAB;
    vr.vram.lose_contents();
    CHECK(gart.entry(first) != ((a.bus_address) | gart_pte_flags(true, true)));
    CHECK(gart.attach_vram(vr.access, 0, 0x8000000000ull, GttRig::kStart, 2 * kMiB) == GmcStatus::kOk);
    CHECK_EQ(gart.entry(first), 0);
    const int before = flush.count.load();
    CHECK(gtt.restore() == GttStatus::kOk);
    CHECK(bound_to(gart, a));
    CHECK_EQ(flush.count.load(), before + 1);
    flush.fail = true;
    CHECK(gtt.restore() == GttStatus::kGartFailed);
    flush.fail = false;
  }
  // The destructor unbound the live buffer.
  for (uint64_t i = 0; i < 3; ++i) CHECK_EQ(gart.entry(first + i), 0);
}

void test_gtt_threads() {
  GttRig rig(8 * kMiB);
  std::vector<std::thread> threads;
  std::atomic<int> failures{0};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 50; ++i) {
        GttBuffer buffers[4];
        for (GttBuffer& b : buffers) {
          if (rig.gtt.allocate(4096 * (1 + i % 3), 4096, &b) != GttStatus::kOk) {
            ++failures;
            continue;
          }
          b.cpu[0] = 0x5A;
          if (!bound_to(rig.gart, b)) ++failures;
        }
        for (GttBuffer& b : buffers) rig.gtt.release(b);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(rig.gtt.live(), 0);
  for (uint64_t page = 0; page < 2048; ++page) CHECK_EQ(rig.gart.entry(page), 0);
}

}  // namespace

int main() {
  test_vram_access();
  test_pte_half_order();
  test_gart_in_vram();
  test_rebar();
  test_vbios_reservation();
  test_vram_heap();
  test_gtt_basics();
  test_gtt_failures();
  test_gtt_restore_and_destructor();
  test_gtt_threads();
  if (g_failed) {
    printf("AmdGfx9MemoryTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9MemoryTest: all passed\n");
  return 0;
}
