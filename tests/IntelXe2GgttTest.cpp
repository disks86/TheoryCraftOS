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

// The global GTT (Xe2Xe3.md 9.2): entry encoding, scratch fill, the usable range, allocations, invalidation through the GuC or by
// MMIO, workaround 22019338487, and several threads mapping at once. A GGTT smaller than 4 GiB keeps the register model small.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ggtt.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1u << 20;
constexpr uint64_t kScratch = 0x7654000;

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media, uint8_t media_rev = 0) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0),
                 FakeIntelXe2Device::gmd(media / 100, media % 100, media_rev), &id) == IdentifyStatus::Ok);
  return id;
}

struct RecordingGuc final : IXe2GucTlb {
  bool running[2] = {false, false};
  std::vector<Gt> calls;
  bool invalidate_guc_tlb(Gt gt) override {
    calls.push_back(gt);
    return running[gt == Gt::Media ? 1 : 0];
  }
};

struct HeapAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  std::atomic<int64_t> fail_after{-1};   // allocations that still succeed (-1: all)
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    int64_t left = fail_after.load();
    while (left > 0 && !fail_after.compare_exchange_weak(left, left - 1)) {}
    if (left == 0) return nullptr;
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

Xe2GgttConfig small_config(uint64_t size = 4 * kMiB) {
  Xe2GgttConfig c;
  c.size_bytes = size;
  c.wopcm_bytes = 1 * kMiB;
  c.scratch_address = kScratch;
  c.write_back_pat = 2;
  return c;
}

void test_entry_encoding() {
  uint64_t e = 0;
  CHECK(ggtt_entry(0x123456789000ull, false, 0, 0, &e) && e == (0x123456789000ull | 1));
  CHECK(ggtt_entry(0x1000, true, 3, 5, &e) && e == (0x1000ull | 1 | 2 | (5u << 2) | (1ull << 52) | (1ull << 53)));
  CHECK(ggtt_entry(0x1000, false, 1, 0, &e) && e == (0x1001ull | (1ull << 52)));
  CHECK(ggtt_entry(0x1000, false, 2, 0, &e) && e == (0x1001ull | (1ull << 53)));
  CHECK(ggtt_entry_pat(e) == 2 && ggtt_entry_address(e) == 0x1000);
  CHECK(ggtt_entry(0x000FFFFFFFFFF000ull, false, 0, 1023, &e));
  CHECK(!ggtt_entry(0x0010000000000000ull, false, 0, 0, &e));   // above bit 51
  CHECK(!ggtt_entry(0x1800, false, 0, 0, &e));                  // not 4 KiB aligned
  CHECK(!ggtt_entry(0x1000, false, 4, 0, &e));                  // only PAT 0 to 3 can be expressed
  CHECK(!ggtt_entry(0x1000, false, 0, 1024, &e));
  CHECK(ggtt_entry_offset(0) == 8 * kMiB && ggtt_entry_offset(0x5000) == 8 * kMiB + 40);
}

void test_workaround_predicate() {
  CHECK(!ggtt_flush_workaround(identity_of(0xB080, 3000, 3000, kStepB0)).active);
  Xe2GgttFlushWa wa = ggtt_flush_workaround(identity_of(0xE20B, 2001, 1301));   // Battlemage: graphics 20.01
  CHECK(wa.active && wa.gt == Gt::Primary && wa.every == 1100);
  wa = ggtt_flush_workaround(identity_of(0x64A0, 2004, 2000));                  // Lunar Lake: media 20.00
  CHECK(wa.active && wa.gt == Gt::Media && wa.every == 63);
  wa = ggtt_flush_workaround(identity_of(0xB080, 3000, 3000, kStepA0));         // Panther Lake media A0
  CHECK(wa.active && wa.gt == Gt::Media && wa.every == 63);
  wa = ggtt_flush_workaround(identity_of(0xB080, 3000, 3000, 3));               // A3, still below B0
  CHECK(wa.active);
  CHECK(!ggtt_flush_workaround(identity_of(0xD740, 3004, 3002)).active);
}

void test_init_and_scratch() {
  FakeIntelXe2Device dev;
  dev.add_ggtt(2048);
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Ggtt ggtt(mmio, small_config());
  CHECK(!ggtt.initialised());
  CHECK(ggtt.map_contiguous(2 * kMiB, 0x1000, 1, false, 2) == GgttStatus::NotInitialised);
  CHECK(ggtt.init() == GgttStatus::Ok);
  CHECK(ggtt.usable_start() == kMiB && ggtt.usable_end() == 4 * kMiB);
  // Every one of the 1024 entries points at the scratch page with the write-back index, below the WOPCM too.
  const uint64_t scratch = kScratch | 1 | (1ull << 53);
  const auto writes = dev.regs.writes();
  CHECK(writes.size() == 1024);
  bool all = writes.size() == 1024;
  for (uint64_t i = 0; i < writes.size(); ++i) all = all && writes[i].offset == 8 * kMiB + 8 * i && writes[i].value == scratch;
  CHECK(all);
  CHECK(ggtt.read_entry(0) == scratch && ggtt.read_entry(4 * kMiB - 4096) == scratch);
  // The usable end is 0xFEE00000 when the GGTT is the full 4 GiB.
  Xe2GgttConfig bad = small_config();
  bad.wopcm_bytes = 4 * kMiB;
  IntelXe2Ggtt g2(mmio, bad);
  CHECK(g2.init() == GgttStatus::BadArgument && !g2.initialised());
  bad = small_config();
  bad.scratch_address = 0x1234;
  IntelXe2Ggtt g3(mmio, bad);
  CHECK(g3.init() == GgttStatus::BadArgument);
  bad = small_config(kGgttMaxBytes + 4096);
  IntelXe2Ggtt g4(mmio, bad);
  CHECK(g4.init() == GgttStatus::BadArgument);
  CHECK(dev.regs.violations().empty());
}

void test_map_unmap_release() {
  FakeIntelXe2Device dev;
  dev.add_ggtt(2048);
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Ggtt ggtt(mmio, small_config());
  CHECK(ggtt.init() == GgttStatus::Ok);
  const Optional<uint64_t> a = ggtt.allocate(3 * 4096 - 100, 64 * 1024);
  CHECK(a.has_value());
  const uint64_t base = a.value();
  CHECK(base >= kMiB && (base & 0xFFFF) == 0);
  dev.regs.clear_log();
  const uint64_t pages[3] = {0x10000, 0x20000, 0x7000000};
  CHECK(ggtt.map(base, ArrayView<const uint64_t>(pages), false, 3) == GgttStatus::Ok);
  CHECK(dev.regs.wrote_exactly({{ggtt_entry_offset(base), 0x10001ull | (3ull << 52)},
                                {ggtt_entry_offset(base + 4096), 0x20001ull | (3ull << 52)},
                                {ggtt_entry_offset(base + 8192), 0x7000001ull | (3ull << 52)}}));
  // Outside the allocation, a bad page (nothing written), a PAT index above 3, unaligned.
  dev.regs.clear_log();
  const uint64_t four[4] = {0x1000, 0x2000, 0x3000, 0x4000};
  CHECK(ggtt.map(base, ArrayView<const uint64_t>(four), false, 2) == GgttStatus::BadArgument);
  const uint64_t badpage[2] = {0x1000, 0x2800};
  CHECK(ggtt.map(base, ArrayView<const uint64_t>(badpage), false, 2) == GgttStatus::BadArgument);
  CHECK(ggtt.map(base, ArrayView<const uint64_t>(pages), false, 4) == GgttStatus::BadArgument);
  CHECK(ggtt.map(base + 8, ArrayView<const uint64_t>(pages, 1), false, 2) == GgttStatus::BadArgument);
  CHECK(ggtt.map(base, ArrayView<const uint64_t>(), false, 2) == GgttStatus::BadArgument);
  CHECK(ggtt.map_contiguous(0x2000, 0x1000, 1, false, 2) == GgttStatus::BadArgument);    // below the WOPCM
  CHECK(ggtt.map_contiguous(3 * kMiB, 0x1000, 1, false, 2) == GgttStatus::BadArgument);  // not allocated
  CHECK(dev.regs.write_count() == 0);
  // Device memory, contiguous.
  CHECK(ggtt.map_contiguous(base + 4096, 0x40000000, 2, true, 0) == GgttStatus::Ok);
  CHECK(ggtt.read_entry(base + 8192) == (0x40001000ull | 3));
  // Unmap: back to scratch.
  const uint64_t scratch = kScratch | 1 | (1ull << 53);
  CHECK(ggtt.unmap(base, 1) == GgttStatus::Ok && ggtt.read_entry(base) == scratch);
  CHECK(ggtt.unmap(base, 4) == GgttStatus::BadArgument);
  // Release: scratch again, then free; a second release fails.
  CHECK(ggtt.release(base));
  CHECK(ggtt.read_entry(base + 4096) == scratch && ggtt.read_entry(base + 8192) == scratch);
  CHECK(!ggtt.release(base));
  CHECK(ggtt.map_contiguous(base, 0x1000, 1, false, 2) == GgttStatus::BadArgument);
  // Reserved ranges can be mapped and are never released.
  CHECK(ggtt.reserve(2 * kMiB, 8192));
  CHECK(!ggtt.reserve(2 * kMiB, 4096));
  CHECK(!ggtt.reserve(kMiB - 4096, 4096));   // below the WOPCM: not part of the space
  CHECK(ggtt.map_contiguous(2 * kMiB + 4096, 0x9000, 1, false, 2) == GgttStatus::Ok);
  CHECK(!ggtt.release(2 * kMiB));
  // Allocation failures.
  CHECK(!ggtt.allocate(0).has_value());
  CHECK(!ggtt.allocate(4096, 2048).has_value());
  CHECK(!ggtt.allocate(4 * kMiB).has_value());   // larger than the usable range
  // Fill up the space and find it full, then free and allocate again.
  std::vector<uint64_t> got;
  for (;;) {
    const Optional<uint64_t> x = ggtt.allocate(64 * 1024);
    if (!x.has_value()) break;
    got.push_back(x.value());
  }
  CHECK(got.size() > 40);
  CHECK(ggtt.release(got.back()));
  CHECK(ggtt.allocate(64 * 1024).has_value());
  CHECK(dev.regs.violations().empty());
}

void test_invalidate() {
  FakeIntelXe2Device dev;
  dev.add_ggtt(2048);
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Ggtt ggtt(mmio, small_config());
  CHECK(ggtt.init() == GgttStatus::Ok);
  // No GuC transport: VF_CAP_REG read, then the MMIO pair on each GT in order.
  dev.regs.clear_log();
  ggtt.invalidate(nullptr, false);
  CHECK(dev.regs.read_count(0x1901F8) == 1);
  CHECK(dev.regs.wrote_exactly({{0xCF80, 1u << 6}, {0xCF7C, 1}, {0x380000 + 0xCF80, 1u << 6}, {0x380000 + 0xCF7C, 1}}));
  const auto log = dev.regs.accesses();
  CHECK(!log.empty() && !log[0].write && log[0].offset == 0x1901F8);   // the read comes first
  // The primary GT's GuC runs, the media GT's not.
  RecordingGuc guc;
  guc.running[0] = true;
  dev.regs.clear_log();
  ggtt.invalidate(&guc, false);
  CHECK(guc.calls.size() == 2 && guc.calls[0] == Gt::Primary && guc.calls[1] == Gt::Media);
  CHECK(dev.regs.wrote_exactly({{0x380000 + 0xCF80, 1u << 6}, {0x380000 + 0xCF7C, 1}}));
  // Wedged: nothing by MMIO.
  dev.regs.clear_log();
  ggtt.invalidate(&guc, true);
  CHECK(dev.regs.write_count() == 0 && dev.regs.read_count(0x1901F8) == 1);
  // No media GT.
  Xe2GgttConfig c = small_config();
  c.has_media_gt = false;
  IntelXe2Ggtt one(mmio, c);
  CHECK(one.init() == GgttStatus::Ok);
  dev.regs.clear_log();
  one.invalidate(nullptr, false);
  CHECK(dev.regs.wrote_exactly({{0xCF80, 1u << 6}, {0xCF7C, 1}}));
}

void test_flush_workaround() {
  FakeIntelXe2Device dev;
  dev.add_ggtt(2048);
  IntelXe2Mmio mmio(dev.regs, false);
  Xe2GgttConfig c = small_config(8 * kMiB);   // 2048 entries
  c.wopcm_bytes = 1 * kMiB;
  c.flush_wa = {true, Gt::Primary, 1100};
  IntelXe2Ggtt ggtt(mmio, c);
  CHECK(ggtt.init() == GgttStatus::Ok);
  // One dummy GMD_ID write after entry write 1100, none at 2048.
  const auto writes = dev.regs.writes();
  CHECK(writes.size() == 2049);
  CHECK(writes.size() > 1100 && writes[1100].offset == 0xD8C && writes[1100].value == 0);
  CHECK(dev.regs.writes_to(0xD8C).size() == 1);
  // The count goes on across calls: 152 more entries reach 2200.
  const Optional<uint64_t> a = ggtt.allocate(152 * 4096);
  CHECK(a.has_value());
  dev.regs.clear_log();
  CHECK(ggtt.map_contiguous(a.value(), 0x100000, 152, false, 2) == GgttStatus::Ok);
  CHECK(dev.regs.writes_to(0xD8C).size() == 1 && dev.regs.writes().back().offset == 0xD8C);
  // Media GT affected: every 63 writes to 0x380D8C.
  FakeIntelXe2Device dev2;
  dev2.add_ggtt(1024);
  IntelXe2Mmio mmio2(dev2.regs, false);
  c = small_config(4 * kMiB);
  c.flush_wa = {true, Gt::Media, 63};
  IntelXe2Ggtt media(mmio2, c);
  CHECK(media.init() == GgttStatus::Ok);
  CHECK(dev2.regs.writes_to(0x380D8C).size() == 1024 / 63 && dev2.regs.writes_to(0xD8C).empty());
  CHECK(media.entry_writes() == 1024);
  CHECK(dev2.regs.violations().empty());
}

void test_threads() {
  FakeIntelXe2Device dev;
  dev.add_ggtt(2048);
  IntelXe2Mmio mmio(dev.regs, false);
  Xe2GgttConfig c = small_config(8 * kMiB);
  c.flush_wa = {true, Gt::Media, 63};
  IntelXe2Ggtt ggtt(mmio, c);
  CHECK(ggtt.init() == GgttStatus::Ok);
  int bad = 0;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&ggtt, &bad, t] {
      for (uint32_t n = 0; n < 40; ++n) {
        const Optional<uint64_t> a = ggtt.allocate(4 * 4096);
        if (!a.has_value()) { __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED); continue; }
        const uint64_t phys = (uint64_t{t} << 28) | (uint64_t{n} << 16);
        if (ggtt.map_contiguous(a.value(), phys, 4, false, 2) != GgttStatus::Ok) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
        if (ggtt_entry_address(ggtt.read_entry(a.value() + 3 * 4096)) != phys + 3 * 4096) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
        if (!ggtt.release(a.value())) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(bad == 0);
  // 2048 + 6 * 40 * (4 maps + 4 scratch) entry writes, and one GMD_ID flush per 63 of them.
  CHECK(ggtt.entry_writes() == 2048 + 6 * 40 * 8);
  CHECK(dev.regs.writes_to(0x380D8C).size() == (2048 + 6 * 40 * 8) / 63);
  CHECK(dev.regs.violations().empty());
}

// 15.3 resume step 3: the copies of every range, written back after a power loss.
void test_restore() {
  HeapAllocator heap;
  {
    FakeIntelXe2Device dev;
    dev.add_ggtt(1024);
    IntelXe2Mmio mmio(dev.regs, false);
    // Without copies: nothing to restore from.
    IntelXe2Ggtt plain(mmio, small_config());
    CHECK(plain.restore() == GgttStatus::NotInitialised);
    CHECK(plain.init() == GgttStatus::Ok && !plain.restorable());
    CHECK(plain.restore() == GgttStatus::NoCopy && plain.copied_entry(2 * kMiB) == 0);

    Xe2GgttConfig c = small_config();
    c.shadow_allocator = &heap;
    IntelXe2Ggtt ggtt(mmio, c);
    CHECK(ggtt.init() == GgttStatus::Ok && ggtt.restorable());
    const uint64_t scratch = kScratch | 1 | (1ull << 53);
    const Optional<uint64_t> a = ggtt.allocate(4 * 4096);
    const Optional<uint64_t> b = ggtt.allocate(2 * 4096);
    CHECK(a.has_value() && b.has_value());
    if (!a.has_value() || !b.has_value()) return;
    const uint64_t pages[3] = {0x10000, 0x20000, 0x30000};
    CHECK(ggtt.map(a.value(), ArrayView<const uint64_t>(pages), false, 3) == GgttStatus::Ok);
    CHECK(ggtt.unmap(a.value() + 4096, 1) == GgttStatus::Ok);
    CHECK(ggtt.map_contiguous(b.value(), 0x40000000, 2, true, 0) == GgttStatus::Ok);
    CHECK(ggtt.reserve(3 * kMiB, 4096));
    CHECK(ggtt.map_contiguous(3 * kMiB, 0x50000, 1, false, 1) == GgttStatus::Ok);
    // A released range keeps no copy.
    const Optional<uint64_t> gone = ggtt.allocate(4096);
    CHECK(gone.has_value() && ggtt.map_contiguous(gone.value(), 0x60000, 1, false, 2) == GgttStatus::Ok);
    CHECK(gone.has_value() && ggtt.release(gone.value()));
    CHECK(ggtt.copied_entry(a.value()) == (0x10001ull | (3ull << 52)) && ggtt.copied_entry(a.value() + 4096) == scratch);
    CHECK(ggtt.copied_entry(a.value() + 3 * 4096) == scratch && ggtt.copied_entry(b.value() + 4096) == (0x40001000ull | 3));
    CHECK(ggtt.copied_entry(0) == scratch);
    // The power goes: every entry reads 0. restore() writes the whole table, scratch where nothing is mapped.
    for (uint64_t i = 0; i < 512; ++i) dev.regs.poke(8 * kMiB + 8 * i, 0);
    dev.regs.clear_log();
    CHECK(ggtt.restore() == GgttStatus::Ok);
    CHECK(ggtt.read_entry(a.value()) == (0x10001ull | (3ull << 52)));
    CHECK(ggtt.read_entry(a.value() + 4096) == scratch);
    CHECK(ggtt.read_entry(a.value() + 8192) == (0x30001ull | (3ull << 52)));
    CHECK(ggtt.read_entry(b.value()) == (0x40000000ull | 3) && ggtt.read_entry(b.value() + 4096) == (0x40001000ull | 3));
    CHECK(ggtt.read_entry(3 * kMiB) == (0x50001ull | (1ull << 52)));
    CHECK(gone.has_value() && ggtt.read_entry(gone.value()) == scratch);
    bool all_present = true;
    for (uint64_t i = 0; i < 1024; ++i) all_present = all_present && (ggtt.read_entry(i * 4096) & 1) != 0;
    CHECK(all_present);
    // 1024 scratch entries and the 5 mapped ones.
    CHECK(dev.regs.writes().size() == 1024 + 5);
    CHECK(dev.regs.violations().empty());
    // No memory for a range's copy: the allocation is refused and its space given back; a reservation likewise, and not taken.
    heap.fail_after.store(0);
    CHECK(!ggtt.allocate(4096).has_value());
    CHECK(!ggtt.reserve(3 * kMiB + 8192, 4096));
    heap.fail_after.store(-1);
    CHECK(ggtt.reserve(3 * kMiB + 8192, 4096));
    std::vector<uint64_t> got;
    for (;;) {
      const Optional<uint64_t> x = ggtt.allocate(64 * 1024);
      if (!x.has_value()) break;
      got.push_back(x.value());
    }
    CHECK(got.size() > 20);
    for (const uint64_t x : got) CHECK(ggtt.release(x));
    // init() again forgets every copy.
    CHECK(ggtt.init() == GgttStatus::Ok && ggtt.copied_entry(a.value()) == scratch);
  }
  CHECK(heap.live.load() == 0);
}

}  // namespace

int main() {
  test_entry_encoding();
  test_workaround_predicate();
  test_init_and_scratch();
  test_map_unmap_release();
  test_invalidate();
  test_flush_workaround();
  test_threads();
  test_restore();
  if (g_failed) {
    printf("IntelXe2GgttTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2GgttTest: all passed\n");
  return 0;
}
