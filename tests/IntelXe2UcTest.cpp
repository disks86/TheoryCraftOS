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

// The GuC library's memory and forcewake on an Xe2/Xe3 device (IntelXe2UcGgtt, IntelXe2UcForcewake; docs/Hardware/Intel/Xe2Xe3.md 9.1,
// 9.2, 6.2) against the BAR model of tests/FakeIntelXe2Device.hpp and the DMA arena: each block is DMA memory mapped into the GGTT
// with the write-back PAT index above the WOPCM, the GuC TLB is invalidated after each map and unmap, a release points the range at
// the scratch page again and frees the memory, stolen blocks carry the device-memory bit when the stolen memory says so, every
// allocation failure (DMA memory, GGTT space, the stolen allocator, the slot table) leaves nothing behind, and several threads
// allocate and release at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Uc.hpp"

using namespace hardware::intel_xe2;
using hardware::intel_uc::UcGgttBlock;
using hardware::intel_uc::UcMemoryPlace;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1u << 20;
constexpr uint64_t kScratch = 0x7654000;
constexpr uint32_t kWriteBackPat = 2;

struct CountingGuc final : IXe2GucTlb {
  std::atomic<uint32_t> calls{0};
  std::atomic<bool> answer{true};
  bool invalidate_guc_tlb(Gt) override {
    ++calls;
    return answer.load();
  }
};

// Stolen memory: a static region at "address" 0x40000000 + offset.
struct Stolen final : IXe2StolenMemory {
  alignas(4096) uint8_t memory[64 * 1024] = {};
  std::mutex mutex;
  uint64_t next = 0;
  bool refuse = false, device = false, misaligned = false;
  uint32_t live = 0;
  bool allocate(uint64_t bytes, Xe2StolenBlock* out) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (refuse || bytes > sizeof(memory) - next) return false;
    out->cpu = ByteView(memory + next, bytes);
    out->address = 0x40000000 + next + (misaligned ? 0x800 : 0);
    out->cookie = next + 1;
    next += bytes;
    ++live;
    return true;
  }
  void release(const Xe2StolenBlock&) override {
    std::lock_guard<std::mutex> guard(mutex);
    --live;
  }
  bool device_memory() const override { return device; }
};

Xe2GgttConfig config(uint64_t size = 4 * kMiB) {
  Xe2GgttConfig c;
  c.size_bytes = size;
  c.wopcm_bytes = 1 * kMiB;
  c.scratch_address = kScratch;
  c.write_back_pat = kWriteBackPat;
  return c;
}

struct Rig {
  FakeIntelXe2Device dev;
  DmaArena arena;
  Optional<IntelXe2Mmio> mmio;
  Optional<IntelXe2Ggtt> ggtt;
  CountingGuc guc;
  Stolen stolen;
  Optional<IntelXe2UcGgtt> uc;
  explicit Rig(uint64_t size = 4 * kMiB, bool with_stolen = true) {
    dev.add_ggtt(size / 4096);
    mmio.emplace(dev.regs, false);
    ggtt.emplace(*mmio, config(size));
    CHECK(ggtt->init() == GgttStatus::Ok);
    uc.emplace(*ggtt, arena, kWriteBackPat, &guc, with_stolen ? &stolen : nullptr);
  }
};

void test_allocate_release() {
  Rig rig;
  UcGgttBlock a, b;
  CHECK(rig.uc->allocate(5000, UcMemoryPlace::System, &a));
  CHECK(a.cpu.size() == 8192 && a.ggtt >= kMiB && (a.ggtt & 4095) == 0 && a.cookie != 0);
  CHECK(rig.guc.calls == 2);   // both GTs' GuC TLBs (9.2)
  // The two entries point at the block's pages with the write-back index, not device memory.
  const uint64_t bus = reinterpret_cast<uint64_t>(a.cpu.data());
  uint64_t want = 0;
  CHECK(ggtt_entry(bus, false, kWriteBackPat, 0, &want) && rig.ggtt->read_entry(a.ggtt) == want);
  CHECK(ggtt_entry(bus + 4096, false, kWriteBackPat, 0, &want) && rig.ggtt->read_entry(a.ggtt + 4096) == want);
  CHECK(rig.arena.device_range_ok(bus, 8192));
  // The CPU view by GGTT address, inside the block only.
  CHECK(rig.uc->at(a.ggtt + 4, 4).data() == a.cpu.data() + 4 && rig.uc->at(a.ggtt + 8190, 4).size() == 0);
  // Device-local memory is ordinary DMA memory on these parts too (the status file lists the gap).
  CHECK(rig.uc->allocate(4096, UcMemoryPlace::DeviceLocal, &b) && b.ggtt != a.ggtt && rig.uc->live() == 2);
  rig.uc->cpu_wrote(ConstByteView(a.cpu.data(), 16));
  rig.uc->device_wrote(ConstByteView(a.cpu.data(), 16));
  // Release: scratch again, memory freed, the GuC TLB invalidated.
  const uint32_t calls = rig.guc.calls;
  rig.uc->release(a);
  CHECK(rig.uc->live() == 1 && rig.guc.calls == calls + 2);
  uint64_t scratch = 0;
  CHECK(ggtt_entry(kScratch, false, kWriteBackPat, 0, &scratch) && rig.ggtt->read_entry(a.ggtt) == scratch);
  // A second release of the same handle and a made-up handle change nothing.
  rig.uc->release(a);
  UcGgttBlock fake;
  fake.cookie = 999;
  rig.uc->release(fake);
  fake.cookie = b.cookie;
  fake.ggtt = b.ggtt + 4096;
  rig.uc->release(fake);
  CHECK(rig.uc->live() == 1 && rig.guc.calls == calls + 2);
  rig.uc->release(b);
  CHECK(rig.uc->live() == 0 && rig.arena.live_device_allocations() == 0);
  // Arguments.
  CHECK(!rig.uc->allocate(0, UcMemoryPlace::System, &a) && !rig.uc->allocate(4096, UcMemoryPlace::System, nullptr));
  CHECK(!rig.uc->allocate(kGgttMaxBytes + 1, UcMemoryPlace::System, &a));
  CHECK(rig.dev.regs.violations().empty());
}

void test_stolen() {
  Rig rig;
  UcGgttBlock s;
  CHECK(rig.uc->allocate(4096, UcMemoryPlace::Stolen, &s) && rig.stolen.live == 1);
  uint64_t want = 0;
  CHECK(ggtt_entry(0x40000000, false, kWriteBackPat, 0, &want) && rig.ggtt->read_entry(s.ggtt) == want);
  CHECK(s.cpu.data() == rig.stolen.memory && rig.arena.live_device_allocations() == 0);
  rig.uc->release(s);
  CHECK(rig.stolen.live == 0 && rig.uc->live() == 0);
  // Discrete: stolen lies in device memory.
  rig.stolen.device = true;
  CHECK(rig.uc->allocate(4096, UcMemoryPlace::Stolen, &s));
  CHECK(ggtt_entry(0x40001000, true, kWriteBackPat, 0, &want) && rig.ggtt->read_entry(s.ggtt) == want);
  rig.uc->release(s);
  // The stolen allocator refusing, or handing out a block that is not page aligned.
  rig.stolen.refuse = true;
  CHECK(!rig.uc->allocate(4096, UcMemoryPlace::Stolen, &s) && rig.uc->live() == 0);
  rig.stolen.refuse = false;
  rig.stolen.misaligned = true;
  CHECK(!rig.uc->allocate(4096, UcMemoryPlace::Stolen, &s) && rig.stolen.live == 0 && rig.uc->live() == 0);
  // No stolen memory at all.
  Rig none(4 * kMiB, false);
  CHECK(!none.uc->allocate(4096, UcMemoryPlace::Stolen, &s));
}

void test_failures() {
  // DMA memory refused.
  {
    Rig rig;
    rig.arena.fail_after(0, true);
    UcGgttBlock a;
    CHECK(!rig.uc->allocate(4096, UcMemoryPlace::System, &a));
    CHECK(rig.uc->live() == 0 && rig.arena.live_device_allocations() == 0 && rig.guc.calls == 0);
  }
  // GGTT space exhausted: 3 MiB usable; the memory taken for the failing block is given back.
  {
    Rig rig;
    UcGgttBlock big, more;
    CHECK(rig.uc->allocate(3 * kMiB, UcMemoryPlace::System, &big));
    CHECK(!rig.uc->allocate(4096, UcMemoryPlace::System, &more));
    CHECK(rig.uc->live() == 1 && rig.arena.live_device_allocations() == 1);
    rig.uc->release(big);
    CHECK(rig.uc->allocate(4096, UcMemoryPlace::System, &more));
    rig.uc->release(more);
    CHECK(rig.arena.live_device_allocations() == 0);
  }
  // The slot table full.
  {
    Rig rig;
    std::vector<UcGgttBlock> blocks(IntelXe2UcGgtt::kBlocks);
    bool all = true;
    for (UcGgttBlock& b : blocks) all = all && rig.uc->allocate(4096, UcMemoryPlace::System, &b);
    CHECK(all);
    UcGgttBlock extra;
    CHECK(!rig.uc->allocate(4096, UcMemoryPlace::System, &extra) && rig.uc->live() == IntelXe2UcGgtt::kBlocks);
    for (const UcGgttBlock& b : blocks) rig.uc->release(b);
    CHECK(rig.uc->live() == 0 && rig.arena.live_device_allocations() == 0);
  }
  // The GuC not answering: the MMIO path (PVC_GUC_TLB_INV_DESC1 then DESC0 on each GT); wedged: not even that.
  {
    Rig rig;
    rig.guc.answer = false;
    UcGgttBlock a;
    CHECK(rig.uc->allocate(4096, UcMemoryPlace::System, &a));
    CHECK(rig.dev.regs.writes_to(0xCF7C).size() == 1 && rig.dev.regs.writes_to(0x380000 + 0xCF7C).size() == 1);
    rig.uc->set_wedged(true);
    rig.uc->release(a);
    CHECK(rig.dev.regs.writes_to(0xCF7C).size() == 1 && rig.dev.regs.writes_to(0x380000 + 0xCF7C).size() == 1);
  }
}

Xe2Identity lunar_lake() {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, 0x64A0, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(20, 4, 0), FakeIntelXe2Device::gmd(20, 0, 0), &id) == IdentifyStatus::Ok);
  return id;
}

void test_forcewake() {
  const Xe2Identity lnl = lunar_lake();
  {
    FakeIntelXe2Device dev;
    dev.add_xe2_wells();
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Forcewake fw(mmio, time, lnl, media_ip_engines(2000));
    IntelXe2UcForcewake primary(fw, Gt::Primary), media(fw, Gt::Media);
    CHECK(primary.get_all());
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 1 && fw.gt(Gt::Primary).users(Domain::Render) == 1 && fw.gt(Gt::Media).users(Domain::Gt) == 0);
    CHECK((dev.regs.peek(0xA188) & 1) && (dev.regs.peek(0xA278) & 1));
    CHECK(media.get_all() && fw.gt(Gt::Media).users(Domain::Gt) == 1);
    primary.put_all();
    media.put_all();
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 0 && fw.gt(Gt::Media).users(Domain::Gt) == 0);
  }
  {
    // A well that never acknowledges: get_all() is false and nothing stays held.
    FakeIntelXe2Device dev;
    dev.add_xe2_wells(FakeIntelXe2Device::Mode::Never);
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Forcewake fw(mmio, time, lnl, media_ip_engines(2000));
    IntelXe2UcForcewake primary(fw, Gt::Primary);
    CHECK(!primary.get_all());
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 0 && fw.gt(Gt::Primary).users(Domain::Render) == 0);
  }
}

void test_threads() {
  Rig rig(16 * kMiB);
  constexpr uint32_t kThreads = 4, kRounds = 100;
  std::atomic<uint32_t> bad{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kRounds; ++i) {
        UcGgttBlock b;
        if (!rig.uc->allocate(4096 * (1 + (i + t) % 3), UcMemoryPlace::System, &b)) {
          ++bad;
          continue;
        }
        b.cpu[0] = static_cast<uint8_t>(t);
        if (rig.uc->at(b.ggtt, 1).data() != b.cpu.data() || b.cpu[0] != t) ++bad;
        rig.uc->release(b);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(bad.load() == 0 && rig.uc->live() == 0 && rig.arena.live_device_allocations() == 0);
  CHECK(rig.guc.calls == kThreads * kRounds * 4);
}

}  // namespace

int main() {
  test_allocate_release();
  test_stolen();
  test_failures();
  test_forcewake();
  test_threads();
  if (g_failed != 0) {
    printf("IntelXe2UcTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2UcTest: all checks passed\n");
  return 0;
}
