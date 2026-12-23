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

// Host test of the A5xx GPU address space (docs/Hardware/Qualcomm/AdrenoA5xx.md 9 "GPU address space"): one TTBR0 table from 16 MiB, the section 9
// attributes of the kernel buffers in the leaf entries (read-only microcode, privileged records, unprivileged counters), the context-bank
// programming and the TLB flush after an unmap, refused buffers, a TLB flush that times out, and memory running out at every allocation.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
namespace cb = hardware::adreno_cs::cb;
namespace pte = hardware::adreno_cs::pte;
using drivertest::DmaArena;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

void test_range_and_attributes() {
  DmaArena arena;
  AdrenoA5xxAddressSpace space(arena, false);
  CHECK(space.initialize() == SpaceStatus::Ok);
  CHECK(space.initialize() == SpaceStatus::Ok);   // idempotent
  CHECK(space.range().start == kGpuVaStart);      // the low 16 MiB stay free (GMEM window, trap region)
  CHECK(space.range().start + space.range().bytes <= (4ull << 30));
  CHECK(space.root() != 0);

  driver::DmaBuffer plain, read_only, privileged;
  CHECK(plain.allocate(arena, 8192));
  CHECK(read_only.allocate(arena, 4096));
  CHECK(privileged.allocate(arena, 4096));
  uint64_t a = 0, b = 0, c = 0;
  CHECK(space.map(plain, kMapReadWrite, &a));
  CHECK(space.map(read_only, kMapReadOnly, &b));
  CHECK(space.map(privileged, kMapPrivileged, &c));
  CHECK(a >= kGpuVaStart && b >= kGpuVaStart && c >= kGpuVaStart);
  CHECK(a != b && b != c);
  CHECK(space.translate(a).has_value() && space.translate(a).value() == plain.bus());
  CHECK(space.translate(a + 4096).value() == plain.bus() + 4096);
  CHECK(space.translate(b + 12).value() == read_only.bus() + 12);

  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(space.entry_for(a, &entry, &level));
  CHECK((entry & pte::kApUnprivileged) != 0 && (entry & pte::kApReadOnly) == 0);
  CHECK(space.entry_for(b, &entry, &level));
  CHECK((entry & pte::kApReadOnly) != 0 && (entry & pte::kApUnprivileged) != 0);
  CHECK(space.entry_for(c, &entry, &level));
  CHECK((entry & pte::kApUnprivileged) == 0 && (entry & pte::kApReadOnly) == 0);
  CHECK((entry & pte::kAddressMask) == privileged.bus());

  CHECK(space.unmap(b));
  CHECK(!space.translate(b).has_value());
  CHECK(!space.unmap(b));   // nothing mapped there any more
  CHECK(space.last_error() == adreno_cs::VmStatus::NotMapped);
  CHECK(space.unmap(a));
  CHECK(space.unmap(c));
}

void test_refused_buffers() {
  DmaArena arena;
  AdrenoA5xxAddressSpace space(arena, false);
  driver::DmaBuffer page;
  CHECK(page.allocate(arena, 4096));
  uint64_t iova = 0;
  CHECK(!space.map(page, 0, &iova));   // not initialised
  CHECK(space.last_error() == adreno_cs::VmStatus::NotReady);
  CHECK(space.initialize() == SpaceStatus::Ok);
  driver::DmaBuffer small;
  CHECK(small.allocate(arena, 2080, 64));   // not whole pages: the GPU would reach the neighbour
  CHECK(!space.map(small, 0, &iova));
  CHECK(space.last_error() == adreno_cs::VmStatus::BadArgument);
  CHECK(!space.map(page, 1u << 7, &iova));   // a flag the space does not know
  driver::DmaBuffer empty;
  CHECK(!space.map(empty, 0, &iova));
  CHECK(!space.unmap(0x1234000));
}

void test_bank_programming_and_flush() {
  DmaArena arena;
  drivertest::FakeDriverTime time;
  RegisterModel bank("cb", cb::kBankBytes);
  adreno_cs::AdrenoCsContextBank context(bank, time);
  AdrenoA5xxAddressSpace space(arena, false);
  CHECK(space.attach(context) == SpaceStatus::NotReady);
  CHECK(space.initialize() == SpaceStatus::Ok);
  CHECK(space.attach(context) == SpaceStatus::Ok);
  CHECK(space.attached());
  // One table through TTBR0, TTBR1 walks off (section 9: no per-process tables, all of the space in one table).
  CHECK_EQ(bank.peek(cb::kTtbr0) | bank.peek(cb::kTtbr0 + 4) << 32, space.root());
  CHECK_EQ(bank.peek(cb::kTtbr1), 0);
  CHECK((bank.peek(cb::kTcr) & cb::kTcrEpd1) != 0 && (bank.peek(cb::kTcr) & cb::kTcrEpd0) == 0);
  CHECK((bank.peek(cb::kSctlr) & cb::kSctlrM) != 0);
  CHECK(bank.writes_to(cb::kTlbiAll).size() == 1);

  driver::DmaBuffer buffer;
  CHECK(buffer.allocate(arena, 4096));
  uint64_t iova = 0;
  CHECK(space.map(buffer, 0, &iova));
  CHECK(bank.writes_to(cb::kTlbiAll).size() == 1);   // mapping a previously invalid entry needs no flush
  CHECK(space.unmap(iova));
  CHECK(bank.writes_to(cb::kTlbiAll).size() == 2);   // an unmap flushes before the range is used again

  // A flush that never completes: the mapping is gone, the unmap reports failure (the memory must not be reused).
  CHECK(space.map(buffer, 0, &iova));
  bank.poke(cb::kTlbStatus, cb::kTlbStatusActive);
  CHECK(!space.unmap(iova));
  CHECK(space.last_error() == adreno_cs::VmStatus::TlbTimeout);
  CHECK(time.total_delay_us() >= adreno_cs::AdrenoCsContextBank::kTlbSyncTimeoutUs);

  // attach() whose flush times out leaves the space without a bank.
  CHECK(space.attach(context) == SpaceStatus::BankTimeout);
  CHECK(!space.attached());
  bank.poke(cb::kTlbStatus, 0);
  CHECK(space.attach(context) == SpaceStatus::Ok);
  space.detach();
  CHECK(!space.attached());
  const size_t flushes = bank.writes_to(cb::kTlbiAll).size();
  CHECK(space.map(buffer, 0, &iova));
  CHECK(space.unmap(iova));
  CHECK(bank.writes_to(cb::kTlbiAll).size() == flushes);   // detached: no flush
}

// The rings, records and shadow of a four-ring chip through the real tables, with the section 9 attributes in the leaf entries.
void test_rings_through_tables() {
  DmaArena arena;
  AdrenoA5xxAddressSpace space(arena, false);
  CHECK(space.initialize() == SpaceStatus::Ok);
  AdrenoA5xxRings rings;
  CHECK(rings.create(arena, space, chip(ChipKind::A530), true) == RingsStatus::Ok);
  CHECK(rings.count() == 4);
  for (uint32_t i = 0; i < rings.count(); ++i) {
    uint64_t entry = 0;
    uint32_t level = 0;
    CHECK(space.entry_for(rings.record_address(i), &entry, &level));
    CHECK((entry & pte::kApUnprivileged) == 0);   // privileged
    CHECK(space.entry_for(rings.counter_address(i), &entry, &level));
    CHECK((entry & pte::kApUnprivileged) != 0);   // unprivileged
    CHECK(space.translate(rings.ring(i).gpu_address()).has_value());
  }
  CHECK(rings.release(space));
}

void test_out_of_memory_everywhere() {
  for (uint32_t n = 0; n < 64; ++n) {
    DmaArena arena;
    const uint64_t device_before = arena.live_device_allocations(), heap_before = arena.live_heap_allocations();
    bool done = false;
    {
      AdrenoA5xxAddressSpace space(arena, false);
      driver::DmaBuffer buffer;
      const bool have = buffer.allocate(arena, 4096);
      arena.fail_after(n);
      uint64_t iova = 0;
      if (have && space.initialize() == SpaceStatus::Ok && space.map(buffer, 0, &iova)) {
        CHECK(space.unmap(iova));
        done = true;
      }
      arena.clear_failures();
    }
    CHECK(arena.live_device_allocations() == device_before);
    CHECK(arena.live_heap_allocations() == heap_before);
    if (done) break;
    CHECK(n < 63);
  }
}

}  // namespace

int main() {
  test_range_and_attributes();
  test_refused_buffers();
  test_bank_programming_and_flush();
  test_rings_through_tables();
  test_out_of_memory_everywhere();
  if (g_failed) {
    printf("AdrenoA5xxAddressSpaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxAddressSpaceTest: all passed\n");
  return 0;
}
