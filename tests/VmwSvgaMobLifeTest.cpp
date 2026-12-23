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

// The guest-backed memory life cycle (Svga.md 7.1 steps 16-18, 7.2 step 2, 9.3, 9.4) against the device model: the object tables (six or five, their
// depths, set-up failures undone), MOBs of every depth from the manager's pages and from the caller's, destroy then free only after the fence (a held
// device keeps them), every allocation failing in turn, a failed sink, take-down and set-up again, GROW_OTABLE, the dummy query buffer as a MOB and as
// a GMR, the MOB command-buffer pool (fragmented memory, SVGA_CB_FLAG_MOB headers, 64 KiB buffers, the error recovery inside a MOB, release), and
// several threads at once.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDummyQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Header = layout::SVGACBHeader;

struct Stream {
  std::vector<uint8_t> bytes;
  void word(uint32_t w) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  Stream& nops(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) word(cmd::kNop);
    return *this;
  }
  Stream& nop_error() {
    word(cmd::kNopError);
    return *this;
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

size_t count_id(const FakeVmwSvgaDevice& d, uint32_t id) { return executed_with(d, id).size(); }

struct GbRig : CbRig {
  explicit GbRig(const DeviceConfig& c = svga3_gb_config(), uint64_t arena_bytes = 64ull << 20) : CbRig(c, arena_bytes), mobs(arena, cbs, fences) {}
  ~GbRig() { mobs.release_all(); }   // (before the engine and the fences go)
  bool up(bool pool = true) { return bring_up(false, pool) && mobs.start(info) == MobLifeStatus::Ok; }
  VmwSvgaMobs mobs;
};

void test_otables() {
  GbRig rig;
  CHECK(rig.up());
  VmwSvgaMob* mob = nullptr;
  CHECK(rig.mobs.create(4096, &mob) == MobLifeStatus::NotStarted && mob == nullptr);
  const uint64_t before = rig.arena.live_device_allocations();
  CHECK(rig.mobs.setup_otables() == MobLifeStatus::Ok && rig.mobs.otables_set());
  CHECK(rig.mobs.setup_otables() == MobLifeStatus::AlreadySetUp);
  const auto sets = executed_with(rig.device, cmd::k3dSetOtableBase64);
  CHECK(sets.size() == 6);
  // body: type, base lo, base hi, size, valid, depth
  const uint32_t pages[6] = {208, 512, 1, 79, 1, 1};
  for (uint32_t t = 0; t < 6 && t < sets.size(); ++t) {
    CHECK(sets[t][2] == t && sets[t][5] == pages[t] * 4096 && sets[t][6] == 0);
    CHECK(sets[t][7] == (pages[t] == 1 ? def::kMobfmtPt640 : def::kMobfmtPt641));
    CHECK(rig.device.otables[t].set && rig.device.otables[t].size == pages[t] * 4096);
    CHECK(rig.mobs.otable(t).size_bytes == pages[t] * 4096u);
  }
  CHECK(rig.mobs.otable_entries(def::kOtableMob) == 53032 && rig.mobs.id_limit() == 53032);
  // A table and its page table per OTable with more than one page.
  CHECK(rig.arena.live_device_allocations() == before + 6 + 3);
  CHECK(rig.mobs.take_down() == MobLifeStatus::Ok);
  for (uint32_t t = 0; t < 6; ++t) CHECK(!rig.device.otables[t].set);
  CHECK(executed_with(rig.device, cmd::k3dSetOtableBase).size() == 6);
  CHECK(rig.arena.live_device_allocations() == before && !rig.mobs.otables_set());
  // And again (resume).
  CHECK(rig.mobs.setup_otables() == MobLifeStatus::Ok && rig.device.otables[0].set);
  CHECK(rig.device.object_errors.empty());

  // Without shader model 4.0: five tables.
  DeviceConfig c = svga3_gb_config();
  c.devcaps[reg::kDevcapDxcontext] = 0;
  GbRig five(c);
  CHECK(five.up() && five.mobs.setup_otables() == MobLifeStatus::Ok);
  CHECK(executed_with(five.device, cmd::k3dSetOtableBase64).size() == 5 && !five.device.otables[def::kOtableDxcontext].set);
  // Not guest-backed: not started.
  GbRig legacy;
  VmwSvgaDeviceInfo info;
  info.mobs_usable = false;
  VmwSvgaMobs mobs(legacy.arena, legacy.cbs, legacy.fences);
  CHECK(mobs.start(info) == MobLifeStatus::NotStarted && mobs.setup_otables() == MobLifeStatus::NotStarted);
}

void test_otable_failures() {
  // Every allocation of the set-up failing in turn: what was given to the device is taken down, nothing stays allocated.
  for (uint32_t n = 0; n < 12; ++n) {
    GbRig rig;
    CHECK(rig.up());
    const uint64_t before = rig.arena.live_device_allocations();
    rig.arena.fail_after(n, true);
    const MobLifeStatus status = rig.mobs.setup_otables();
    rig.arena.clear_failures();
    if (status == MobLifeStatus::Ok) {
      CHECK(n >= 9);
      continue;
    }
    CHECK(status == MobLifeStatus::NoMemory && !rig.mobs.otables_set());
    CHECK(rig.arena.live_device_allocations() == before);
    for (uint32_t t = 0; t < 6; ++t) CHECK(!rig.device.otables[t].set);
    CHECK(rig.device.object_errors.empty());
  }
}

void test_mob_depths_and_reclaim() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  VmwSvgaMob* one = nullptr;
  VmwSvgaMob* two = nullptr;
  VmwSvgaMob* deep = nullptr;
  CHECK(rig.mobs.create(100, &one) == MobLifeStatus::Ok && one->table.pt_depth == def::kMobfmtPt640 && one->size_bytes() == 4096);
  CHECK(one->table.base == one->data.bus() / 4096 && !one->table_pages.valid());
  CHECK(rig.mobs.create(8192, &two) == MobLifeStatus::Ok && two->table.pt_depth == def::kMobfmtPt641);
  CHECK(rig.mobs.create(513 * 4096, &deep) == MobLifeStatus::Ok && deep->table.pt_depth == def::kMobfmtPt642 && deep->table_pages.size() == 3 * 4096);
  CHECK(one->id != two->id && two->id != deep->id);
  CHECK(rig.device.mobs.size() == 3);
  CHECK(rig.device.mobs[deep->id].pages.size() == 513 && rig.device.mobs[deep->id].pages[512] == deep->data.bus() / 4096 + 512);
  CHECK(rig.mobs.live() == 3 && rig.mobs.resident_bytes() == (1 + 2 + 513) * 4096u && !rig.mobs.over_budget());
  // Zeroed pages.
  bool zero = true;
  for (uint8_t b : deep->view()) zero &= b == 0;
  CHECK(zero && deep->view().size() == 513 * 4096u);

  // The destroy is held in the device: nothing may be freed until its fence passed.
  const uint64_t live = rig.arena.live_device_allocations();
  rig.device.cb_hold = true;
  const uint32_t deep_id = deep->id;
  uint64_t fence = 0;
  CHECK(rig.mobs.destroy(deep, &fence) == MobLifeStatus::Ok && fence != 0);
  CHECK(rig.mobs.destroy(deep) == MobLifeStatus::NotLive);
  CHECK(rig.mobs.live() == 2 && rig.mobs.retiring() == 1);
  CHECK(rig.mobs.reclaim() == 0 && rig.arena.live_device_allocations() == live);
  CHECK(rig.device.mobs.count(deep_id));   // (not run yet)
  rig.device.run_command_buffers();
  rig.device.cb_hold = false;
  CHECK(!rig.device.mobs.count(deep_id));
  CHECK(rig.mobs.wait(fence) == FenceStatus::Done);
  CHECK(rig.mobs.reclaim() == 1 && rig.mobs.retiring() == 0 && rig.arena.live_device_allocations() == live - 2);
  // Its id is free again: the next MOB takes it.
  VmwSvgaMob* again = nullptr;
  CHECK(rig.mobs.create(4096, &again) == MobLifeStatus::Ok && again->id == deep_id);

  // Limits.
  VmwSvgaMob* none = nullptr;
  CHECK(rig.mobs.create(0, &none) == MobLifeStatus::Empty);
  CHECK(rig.mobs.create(uint64_t{257} << 20, &none) == MobLifeStatus::TooLarge);   // above MOB_MAX_SIZE (256 MiB)
  CHECK(rig.mobs.create(uint64_t{5} << 30, &none) == MobLifeStatus::TooLarge);
  CHECK(rig.mobs.create_from_pages({}, &none) == MobLifeStatus::Empty);
  CHECK(rig.mobs.destroy(nullptr) == MobLifeStatus::NotLive && none == nullptr);
  CHECK(rig.device.object_errors.empty());
}

void test_caller_pages() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  // Scattered pages: every other page of one allocation.
  hardware::driver::DmaBuffer memory;
  CHECK(memory.allocate(rig.arena, 1200 * 4096, 4096));
  std::vector<uint64_t> ppns;
  for (uint64_t i = 0; i < 600; ++i) ppns.push_back(memory.bus() / 4096 + 2 * i);
  VmwSvgaMob* mob = nullptr;
  CHECK(rig.mobs.create_from_pages(ArrayView<const uint64_t>(ppns.data(), ppns.size()), &mob) == MobLifeStatus::Ok);
  CHECK(mob->table.pt_depth == def::kMobfmtPt642 && mob->view().empty());
  CHECK(rig.device.mobs[mob->id].pages == ppns);
  uint64_t fence = 0;
  CHECK(rig.mobs.destroy(mob, &fence) == MobLifeStatus::Ok && rig.mobs.wait(fence) == FenceStatus::Done);
  CHECK(rig.mobs.reclaim() == 1);
  memory.release();   // (the caller's pages, after the fence)
  CHECK(rig.device.object_errors.empty());
}

void test_mob_failures() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  const size_t defines = count_id(rig.device, cmd::k3dDefineGbMob64);
  const uint64_t before = rig.arena.live_device_allocations();
  for (uint32_t n = 0; n < 2; ++n) {
    rig.arena.fail_after(n, true);
    VmwSvgaMob* mob = nullptr;
    CHECK(rig.mobs.create(3 * 4096, &mob) == MobLifeStatus::NoMemory && mob == nullptr);
    rig.arena.clear_failures();
    CHECK(rig.arena.live_device_allocations() == before && rig.mobs.live() == 0);
  }
  // The record itself (heap).
  rig.arena.fail_after(0, false);
  VmwSvgaMob* mob = nullptr;
  CHECK(rig.mobs.create(3 * 4096, &mob) == MobLifeStatus::NoMemory);
  rig.arena.clear_failures();
  CHECK(count_id(rig.device, cmd::k3dDefineGbMob64) == defines);
  // A sink that fails: the command buffers have stopped.
  rig.mobs.release_all();
  GbRig dead;
  CHECK(dead.up() && dead.mobs.setup_otables() == MobLifeStatus::Ok);
  VmwSvgaMob* kept = nullptr;
  CHECK(dead.mobs.create(4096, &kept) == MobLifeStatus::Ok);
  dead.fences.stop();
  (void)dead.cbs.stop();
  const uint64_t dead_before = dead.arena.live_device_allocations();
  CHECK(dead.mobs.create(4096, &mob) == MobLifeStatus::SinkFailed && dead.arena.live_device_allocations() == dead_before);
  CHECK(dead.mobs.destroy(kept) == MobLifeStatus::SinkFailed && dead.mobs.live() == 1);
  CHECK(dead.mobs.take_down() == MobLifeStatus::SinkFailed);
  dead.mobs.release_all();   // (the device is gone: everything is freed without commands)
  CHECK(dead.mobs.live() == 0);
}

void test_take_down_order() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  const uint64_t base = rig.arena.live_device_allocations();
  VmwSvgaMob* a = nullptr;
  VmwSvgaMob* b = nullptr;
  CHECK(rig.mobs.create(4096, &a) == MobLifeStatus::Ok && rig.mobs.create(64 * 4096, &b) == MobLifeStatus::Ok);
  CHECK(rig.mobs.destroy(a) == MobLifeStatus::Ok);   // (retiring when the take-down starts)
  CHECK(rig.mobs.take_down() == MobLifeStatus::Ok);
  CHECK(rig.device.mobs.empty() && rig.mobs.live() == 0 && rig.mobs.retiring() == 0);
  // The MOBs went before their table (the model reports a MOB table taken down under defined MOBs).
  CHECK(rig.device.object_errors.empty());
  CHECK(rig.arena.live_device_allocations() < base);
}

void test_grow() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  // The device's own entry in the old table (the guest never writes these): it must reach the new area.
  rig.device.store32(rig.device.otables[def::kOtableMob].pages[3] << 12, 0xC0FFEE);
  const uint64_t before = rig.arena.live_device_allocations();
  CHECK(rig.mobs.grow_otable(def::kOtableMob, 60000) == MobLifeStatus::Ok);
  const auto grows = executed_with(rig.device, cmd::k3dGrowOtable);
  CHECK(grows.size() == 1 && grows[0][2] == def::kOtableMob && grows[0][6] == 208 * 4096 && grows[0][5] == 235 * 4096);
  CHECK(rig.device.otables[0].size == 235 * 4096 && rig.mobs.id_limit() == 60000 && rig.mobs.otable_entries(def::kOtableMob) == 60000);
  CHECK(rig.device.mem32(rig.device.otables[0].pages[3] << 12) == 0xC0FFEE);
  CHECK(rig.arena.live_device_allocations() == before);   // (old table and its page table freed, new ones taken)
  CHECK(rig.mobs.grow_otable(def::kOtableMob, 100) == MobLifeStatus::Unsupported);
  CHECK(rig.mobs.grow_otable(9, 100000) == MobLifeStatus::NotStarted);
  CHECK(rig.device.object_errors.empty());
  DeviceConfig c = svga3_gb_config();
  c.capabilities2 = 0;
  GbRig plain(c);
  CHECK(plain.up() && plain.mobs.setup_otables() == MobLifeStatus::Ok);
  CHECK(plain.mobs.grow_otable(def::kOtableMob, 60000) == MobLifeStatus::Unsupported);
}

void test_dummy_query() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  VmwSvgaDummyQuery dummy;
  CHECK(!dummy.valid());
  uint8_t buffer[64];
  VmwSvgaCommandWriter none(ByteView(buffer, sizeof(buffer)));
  CHECK(!dummy.write_wait(none, 1));
  CHECK(dummy.create(rig.mobs) == MobLifeStatus::Ok && dummy.valid() && dummy.in_mob());
  const ConstByteView result = dummy.result();
  uint32_t words[3];
  memcpy(words, result.data(), 12);
  CHECK(words[0] == 12 && words[1] == def::kQuerystatePending && words[2] == 0xFF);
  CHECK(rig.device.mobs.count(dummy.mob_id()) && rig.device.mobs[dummy.mob_id()].size == 4096);
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  CHECK(dummy.write_wait(writer, 7));
  CHECK(rig.cbs.submit(0, writer.written()) == CbStatus::Ok);
  const auto waits = executed_with(rig.device, cmd::k3dWaitForGbQuery);
  CHECK(waits.size() == 1 && waits[0][2] == 7 && waits[0][3] == def::kQuerytypeOcclusion && waits[0][4] == dummy.mob_id() && waits[0][5] == 0);
  const uint32_t id = dummy.mob_id();
  CHECK(dummy.release() && !dummy.valid() && !rig.device.mobs.count(id));

  FifoRig fifo(DeviceConfig{});
  CHECK(fifo.bring_up());
  VmwSvgaGmrs gmrs(fifo.registers, fifo.arena, &fifo.sink, &fifo.fences);
  CHECK(gmrs.start(fifo.info) == GmrStatus::Ok);
  VmwSvgaDummyQuery legacy;
  CHECK(legacy.create(gmrs, fifo.arena, fifo.fences) == GmrStatus::Ok && legacy.valid() && !legacy.in_mob());
  VmwSvgaCommandWriter w2(ByteView(buffer, sizeof(buffer)));
  CHECK(legacy.write_wait(w2, 3));
  CHECK(fifo.sink.submit_commands(w2.written()));
  uint64_t fence = 0;
  CHECK(fifo.fences.emit(&fence) == FenceEmitStatus::Ok && fifo.fences.wait(fence) == FenceStatus::Done);
  CHECK(fifo.device.gmrs.count(legacy.gmr_id()) && fifo.device.gmrs[legacy.gmr_id()].size() == 1);
  const auto legacy_waits = executed_with(fifo.device, cmd::k3dWaitForQuery);
  CHECK(legacy_waits.size() == 1 && legacy_waits[0][2] == 3 && legacy_waits[0][4] == legacy.gmr_id() && legacy_waits[0][5] == 0);
  const uint64_t live = fifo.arena.live_device_allocations();
  CHECK(legacy.release() && fifo.device.gmrs.empty() && fifo.arena.live_device_allocations() == live - 1);
  // No memory for the page.
  fifo.arena.fail_after(0, true);
  VmwSvgaDummyQuery starved;
  CHECK(starved.create(gmrs, fifo.arena, fifo.fences) == GmrStatus::NoMemory && !starved.valid());
  fifo.arena.clear_failures();
  CHECK(fifo.device.object_errors.empty() && rig.device.object_errors.empty());
}

// Leaves no fresh space in the arena for 1 MiB, with freed blocks of exactly 64 KiB (and one page) ready for reuse.
std::vector<void*> fragment(drivertest::DmaArena& arena) {
  std::vector<void*> freed, kept;
  for (int i = 0; i < 16; ++i) freed.push_back(arena.allocate_device(64 * 1024, 4096));
  freed.push_back(arena.allocate_device(4096, 4096));
  for (void* p : freed) arena.deallocate(p);
  for (uint64_t size = 64ull << 20; size >= 4096; size -= 4096) {
    void* p = arena.allocate_device(size, 4096);
    if (p) {
      kept.push_back(p);
      break;
    }
  }
  return kept;
}

void test_mob_pool() {
  GbRig rig(svga3_gb_config(), 16ull << 20);
  CHECK(rig.up(false) && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  const std::vector<void*> filler = fragment(rig.arena);
  CHECK(!filler.empty());
  CHECK(rig.cbs.enable_pool() == CbStatus::NoMemory && !rig.cbs.has_pool());   // no MOB manager: inline buffers only
  CHECK(rig.cbs.enable_pool(&rig.mobs) == CbStatus::Ok && rig.cbs.has_pool() && rig.cbs.pool_is_mob());
  const uint32_t pool_id = rig.cbs.pool_mob_id();
  CHECK(rig.device.mobs.count(pool_id) && rig.device.mobs[pool_id].pages.size() == 256);

  // A buffer above 960 bytes goes into the MOB: SVGA_CB_FLAG_MOB, ptr = {mobid, mobOffset}.
  Stream s;
  s.nops(750);
  const size_t nops = count_id(rig.device, cmd::kNop);
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
  CHECK(count_id(rig.device, cmd::kNop) == nops + 750);
  const auto& sub = rig.device.submissions.back();
  CHECK((rig.device.mem32(sub.header + Header::flags) & def::kCbFlagMob) != 0 && static_cast<uint32_t>(sub.commands) == pool_id);
  CHECK(sub.length == 3000 && (sub.commands >> 32) + 3000 <= 1024 * 1024);
  // 100 KiB: buffers of at most 64 KiB (one chunk).
  Stream big;
  big.nops(25600);
  const size_t subs = rig.device.submissions.size();
  CHECK(rig.cbs.submit(0, big.view()) == CbStatus::Ok);
  CHECK(rig.device.submissions.size() == subs + 2);
  for (size_t i = subs; i < rig.device.submissions.size(); ++i) CHECK(rig.device.submissions[i].length <= 64 * 1024);
  CHECK(count_id(rig.device, cmd::kNop) == nops + 750 + 25600);
  // A failing command inside a MOB buffer: the buffer resumes after it, with mobOffset moved on.
  Stream bad;
  bad.nops(600).nop_error().nops(300);
  CHECK(rig.cbs.submit(0, bad.view()) == CbStatus::Ok);
  rig.cbs.process();
  CHECK(count_id(rig.device, cmd::kNop) == nops + 750 + 25600 + 900);
  const auto& first = rig.device.submissions[rig.device.submissions.size() - 1];
  CHECK((rig.device.mem32(first.header + Header::flags) & def::kCbFlagMob) != 0 && first.length == 1200);
  CHECK(rig.drops == 0);

  // 7.2 step 2: the pool goes first (DESTROY_GB_MOB, a fence, the chunks), then the MOBs and tables.
  CHECK(rig.cbs.release_pool() == CbStatus::Ok && !rig.cbs.has_pool() && !rig.device.mobs.count(pool_id));
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);   // (inline buffers keep working)
  CHECK(rig.mobs.take_down() == MobLifeStatus::Ok);
  CHECK(rig.device.object_errors.empty());
  for (void* p : filler) rig.arena.deallocate(p);
}

void test_threads() {
  GbRig rig;
  CHECK(rig.up() && rig.mobs.setup_otables() == MobLifeStatus::Ok);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      for (int i = 0; i < 30; ++i) {
        VmwSvgaMob* mob = nullptr;
        if (rig.mobs.create(uint64_t(1 + (i + t) % 5) * 4096, &mob) != MobLifeStatus::Ok) {
          ++failures;
          continue;
        }
        uint64_t fence = 0;
        if (rig.mobs.destroy(mob, &fence) != MobLifeStatus::Ok || rig.mobs.wait(fence) != FenceStatus::Done) ++failures;
        (void)rig.mobs.reclaim();
      }
    });
  for (auto& t : threads) t.join();
  (void)rig.mobs.reclaim();
  CHECK(failures == 0 && rig.mobs.live() == 0 && rig.mobs.retiring() == 0 && rig.device.mobs.empty());
  CHECK(rig.device.object_errors.empty());
}

}  // namespace

int main() {
  test_otables();
  test_otable_failures();
  test_mob_depths_and_reclaim();
  test_caller_pages();
  test_mob_failures();
  test_take_down_order();
  test_grow();
  test_dummy_query();
  test_mob_pool();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaMobLifeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaMobLifeTest: all passed\n");
  return 0;
}
