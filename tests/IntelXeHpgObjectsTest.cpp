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

// The buffer objects of docs/Hardware/Intel/XeHPG.md 17.2 / 17.3 (IntelXeHpgObjects) on the board model with the command streamer of
// tests/FakeIntelXeHpgGpu.hpp: local memory starts with stale bytes (0xA5) and stale CCS (0x5A) in the model, and a new object must read
// zero in both; eviction to system memory keeps the main surface and the CCS, restore puts both back in new pages; purging frees the
// storage; system objects are zeroed; Meteor Lake has no local memory; allocation failure at every index gives everything back; four
// threads create and destroy objects at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"

using namespace hardware::intel_xehpg;
using xehpgtest::FakeXeHpgBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); fflush(stdout); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kDg2 = 0x56A0, kMtl = 0x7D55;
constexpr uint64_t kSmallBar = 256ull << 20;

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;
  return o;
}

struct Rig {
  explicit Rig(uint16_t id) : board(id, kSmallBar) {
    board.execute_commands();
    device.emplace(board.services(), board.info(), test_options());
    CHECK(device->start() == XeHpgStatus::Ok);
    scheduler.emplace(*device, board.arena, board.time);
    CHECK(scheduler->start() == XeHpgStatus::Ok);
    objects.emplace(*device, *scheduler, board.arena, board.time);
    CHECK(objects->start() == XeHpgStatus::Ok);
  }
  ~Rig() {
    if (objects) objects->stop();
    if (scheduler) scheduler->stop();
    if (device) device->stop();
  }
  bool local_zero(uint64_t offset, uint64_t bytes) {
    for (uint64_t o = 0; o < bytes; o += 509) if (board.gpu.local_byte(offset + o) != 0) return false;
    if (board.gpu.local_byte(offset + bytes - 1) != 0) return false;
    for (uint64_t page = 0; page < bytes; page += 64 * 1024) {
      const auto ccs = board.gpu.ccs(offset + page);
      for (uint8_t b : ccs) if (b != 0) return false;
    }
    return true;
  }
  FakeXeHpgBoard board;
  Optional<IntelXeHpgDevice> device;
  Optional<XeHpgScheduler> scheduler;
  Optional<XeHpgObjects> objects;
};

void test_local_cleared() {
  Rig r(kDg2);
  CHECK(r.objects->has_local());
  const uint64_t free_before = r.objects->local_free_bytes();
  XeHpgObjectDesc d;
  d.size = 200 * 1024;   // rounded up to 256 KiB
  d.allow_local = true;
  d.allow_system = false;
  uint64_t token = 0;
  CHECK(r.objects->create(d, &token) == XeHpgStatus::Ok && token != 0);
  XeHpgObjectInfo info;
  CHECK(r.objects->info(token, &info) && info.resident && info.size == 256 * 1024 && info.backing.region == XeHpgRegion::Local);
  CHECK(info.backing.address % (64 * 1024) == 0);
  CHECK(r.local_zero(info.backing.address, info.size));   // the model's 0xA5 / 0x5A are gone (17.3)
  CHECK(r.objects->migrate_jobs() == 1);
  CHECK(r.objects->local_free_bytes() == free_before - 256 * 1024);
  CHECK(r.board.gpu.faults().empty());
  // Freed and allocated again: the same pages carry the last owner's data; the new owner sees zeros.
  for (uint64_t o = 0; o < info.size; o += 4096) r.board.gpu.set_local_byte(info.backing.address + o, 0x77);
  r.board.gpu.set_ccs(info.backing.address, 0x33);
  const uint64_t old_address = info.backing.address;
  r.objects->destroy(token);
  CHECK(r.objects->local_free_bytes() == free_before);
  uint64_t again = 0;
  CHECK(r.objects->create(d, &again) == XeHpgStatus::Ok);
  CHECK(r.objects->info(again, &info) && info.backing.address == old_address && r.local_zero(info.backing.address, info.size));
  // CPU-visible placement.
  d.cpu_visible = true;
  uint64_t visible = 0;
  CHECK(r.objects->create(d, &visible) == XeHpgStatus::Ok);
  CHECK(r.objects->info(visible, &info) && info.backing.cpu_visible && info.backing.address + info.size <= kSmallBar);
}

void test_large_clear() {
  // More than one CCS request (8 MiB) and more than one segment (256 MiB) would take long in the byte model: 24 MiB, three requests.
  Rig r(kDg2);
  XeHpgObjectDesc d;
  d.size = 24ull << 20;
  d.allow_local = true;
  d.prefer_local = true;
  uint64_t token = 0;
  CHECK(r.objects->create(d, &token) == XeHpgStatus::Ok);
  XeHpgObjectInfo info;
  CHECK(r.objects->info(token, &info) && info.backing.region == XeHpgRegion::Local);
  CHECK(r.board.gpu.ccs(info.backing.address + (16ull << 20))[0] == 0 && r.board.gpu.ccs(info.backing.address + info.size - 65536)[255] == 0);
  CHECK(r.board.gpu.local_byte(info.backing.address + info.size - 1) == 0);
}

void test_evict_restore() {
  Rig r(kDg2);
  XeHpgObjectDesc d;
  d.size = 128 * 1024;
  d.allow_local = true;
  d.prefer_local = true;
  uint64_t token = 0;
  CHECK(r.objects->create(d, &token) == XeHpgStatus::Ok);
  XeHpgObjectInfo info;
  CHECK(r.objects->info(token, &info));
  const uint64_t at = info.backing.address;
  // "Rendered" contents: a pattern and compressed CCS.
  for (uint64_t o = 0; o < info.size; o += 97) r.board.gpu.set_local_byte(at + o, static_cast<uint8_t>(o * 7 + 1));
  r.board.gpu.set_ccs(at, 0x11);
  r.board.gpu.set_ccs(at + 65536, 0x22);
  CHECK(r.objects->evict(token) == XeHpgStatus::Ok);
  CHECK(r.objects->info(token, &info) && info.evicted && info.backing.region == XeHpgRegion::System);
  // The pages go to someone else meanwhile (and are cleared for them).
  uint64_t other = 0;
  CHECK(r.objects->create(d, &other) == XeHpgStatus::Ok);
  XeHpgObjectInfo other_info;
  CHECK(r.objects->info(other, &other_info) && other_info.backing.address == at && r.local_zero(at, other_info.size));
  CHECK(r.objects->restore(token) == XeHpgStatus::Ok);
  CHECK(r.objects->info(token, &info) && !info.evicted && info.backing.region == XeHpgRegion::Local && info.backing.address != at);
  bool same = true;
  for (uint64_t o = 0; o < info.size; o += 97) same &= r.board.gpu.local_byte(info.backing.address + o) == static_cast<uint8_t>(o * 7 + 1);
  CHECK(same);
  CHECK(r.board.gpu.ccs(info.backing.address)[0] == 0x11 && r.board.gpu.ccs(info.backing.address + 65536)[255] == 0x22);
  CHECK(r.objects->restore(token) == XeHpgStatus::Ok);   // not evicted: nothing to do
  // Not evictable: system-only placement is not allowed / a system object.
  XeHpgObjectDesc local_only = d;
  local_only.allow_system = false;
  uint64_t pinned = 0;
  CHECK(r.objects->create(local_only, &pinned) == XeHpgStatus::Ok);
  CHECK(r.objects->evict(pinned) == XeHpgStatus::Unsupported);
  CHECK(r.objects->evict(9999) == XeHpgStatus::BadArgument);
  CHECK(r.board.gpu.faults().empty());
}

void test_system_and_purge() {
  Rig r(kDg2);
  XeHpgObjectDesc d;
  d.size = 5000;
  uint64_t token = 0;
  const uint32_t jobs = r.objects->migrate_jobs();
  CHECK(r.objects->create(d, &token) == XeHpgStatus::Ok);
  XeHpgObjectInfo info;
  CHECK(r.objects->info(token, &info) && info.size == 8192 && info.backing.region == XeHpgRegion::System && info.backing.address != 0);
  CHECK(r.objects->migrate_jobs() == jobs);   // zeroed by the CPU
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(info.backing.address);   // the model's bus addresses are host addresses
  bool zero = true;
  for (uint64_t i = 0; i < info.size; ++i) zero &= bytes[i] == 0;
  CHECK(zero);
  // Deferred backing.
  d.defer_backing = true;
  uint64_t lazy = 0;
  CHECK(r.objects->create(d, &lazy) == XeHpgStatus::Ok);
  CHECK(r.objects->info(lazy, &info) && !info.resident);
  XeHpgBacking b;
  CHECK(r.objects->backing(lazy, &b) == XeHpgStatus::Ok && b.address != 0);
  CHECK(r.objects->info(lazy, &info) && info.resident);
  // Purge.
  CHECK(!r.objects->purge(lazy));
  r.objects->set_purgeable(lazy, true);
  CHECK(r.objects->purge(lazy) && r.objects->purged(lazy));
  CHECK(r.objects->backing(lazy, &b) == XeHpgStatus::Invalid);
  CHECK(r.objects->backing(12345, &b) == XeHpgStatus::BadArgument);
  // Bad descriptions.
  XeHpgObjectDesc bad;
  CHECK(r.objects->create(bad, &token) == XeHpgStatus::BadArgument && token == 0);
  bad.size = 4096;
  bad.allow_system = false;
  CHECK(r.objects->create(bad, &token) == XeHpgStatus::BadArgument);
  // Local memory full and system memory not allowed: NoSpace; with system allowed it falls back.
  bad.allow_local = true;
  bad.size = r.objects->local_free_bytes() + 65536;
  CHECK(r.objects->create(bad, &token) == XeHpgStatus::NoSpace);
  bad.allow_system = true;
  bad.prefer_local = true;
  bad.size = 1ull << 40;   // more than the local memory; system memory is tried next (and is short too)
  CHECK(r.objects->create(bad, &token) == XeHpgStatus::OutOfMemory);
}

void test_mtl() {
  Rig r(kMtl);
  CHECK(!r.objects->has_local());
  XeHpgObjectDesc d;
  d.size = 65536;
  d.allow_local = true;   // no local memory: system memory is used
  uint64_t token = 0;
  CHECK(r.objects->create(d, &token) == XeHpgStatus::Ok);
  XeHpgObjectInfo info;
  CHECK(r.objects->info(token, &info) && info.backing.region == XeHpgRegion::System);
  CHECK(r.objects->evict(token) == XeHpgStatus::Unsupported);
  d.allow_system = false;
  CHECK(r.objects->create(d, &token) == XeHpgStatus::BadArgument);
}

void test_allocation_failures() {
  Rig r(kDg2);
  XeHpgObjectDesc d;
  d.size = 65536;
  d.allow_local = true;
  d.prefer_local = true;
  uint64_t warm = 0;
  CHECK(r.objects->create(d, &warm) == XeHpgStatus::Ok);   // the tables grow once
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    const uint64_t heap = r.board.arena.live_heap_allocations(), dev = r.board.arena.live_device_allocations();
    const uint64_t local = r.objects->local_free_bytes();
    r.board.arena.fail_after(n);
    uint64_t token = 0;
    const XeHpgStatus st = r.objects->create(d, &token);
    r.board.arena.clear_failures();
    if (st == XeHpgStatus::Ok) {
      succeeded = true;
      r.objects->destroy(token);
    } else {
      CHECK(token == 0);
    }
    r.scheduler->process();
    CHECK(r.objects->local_free_bytes() == local);
    if (st != XeHpgStatus::Ok && (r.board.arena.live_heap_allocations() != heap || r.board.arena.live_device_allocations() != dev))
      printf("  (at %u: %s)\n", n, xehpg_status_name(st));
    CHECK(st == XeHpgStatus::Ok || (r.board.arena.live_heap_allocations() == heap && r.board.arena.live_device_allocations() == dev));
  }
  CHECK(succeeded);
  // The objects layer itself, from start: every failure leaves nothing.
  r.objects->stop();
  for (uint32_t n = 0; n < 64; ++n) {
    const uint64_t heap = r.board.arena.live_heap_allocations(), dev = r.board.arena.live_device_allocations();
    r.board.arena.fail_after(n);
    const XeHpgStatus st = r.objects->start();
    r.board.arena.clear_failures();
    if (st == XeHpgStatus::Ok) break;
    r.scheduler->process();
    CHECK(r.board.arena.live_heap_allocations() == heap && r.board.arena.live_device_allocations() == dev);
  }
}

void test_threads() {
  Rig r(kDg2);
  CHECK(r.scheduler->start_worker());
  const uint64_t free_before = r.objects->local_free_bytes();
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 10; ++i) {
        XeHpgObjectDesc d;
        d.size = 65536u * (1 + (t + i) % 3);
        d.allow_local = true;
        d.prefer_local = (i & 1) == 0;
        uint64_t token = 0;
        if (r.objects->create(d, &token) != XeHpgStatus::Ok) { ++failures; continue; }
        XeHpgObjectInfo info;
        if (!r.objects->info(token, &info)) ++failures;
        if (info.backing.region == XeHpgRegion::Local && (i % 4) == 0 && r.objects->evict(token) != XeHpgStatus::Ok) ++failures;
        r.objects->destroy(token);
      }
    });
  }
  for (auto& t : threads) t.join();
  r.scheduler->stop_worker();
  CHECK(failures == 0);
  CHECK(r.objects->local_free_bytes() == free_before);
}

}  // namespace

int main() {
  test_local_cleared();
  test_large_clear();
  test_evict_restore();
  test_system_and_purge();
  test_mtl();
  test_allocation_failures();
  test_threads();
  if (g_failed == 0) printf("IntelXeHpgObjectsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
