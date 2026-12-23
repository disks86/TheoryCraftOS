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

// Radeon IB scheduling (RadeonKmsCore/AmdRadeonSubmit) against docs/Hardware/AMD/RadeonKmsCore.md 9.4, 10.2, 10.4 and 10.6, on the
// command-processor model of tests/FakeAmdRadeonCp.hpp: the IB pool (alignment, VM addresses, release by fence), the UVD segment rule,
// the packet order of one IB with and without a VM and a constant IB, semaphores between rings with every fallback to a CPU wait, room
// on a full ring, deadlock, the ring and IB tests and their failures, and four threads scheduling at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <memory>
#include <string>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdRadeonCp.hpp"
#include "FakeDriverTime.hpp"

using namespace hardware::amd_radeon;
using drivertest::FakeCpBoard;
using drivertest::FakeCpRing;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const AmdRadeonChip kCayman(Family::Cayman, flag::kPcie, 0x6718), kTahiti(Family::Tahiti, flag::kPcie, 0x6798),
    kBonaire(Family::Bonaire, flag::kPcie, 0x6649);

struct Fences final : IAmdRadeonFenceQuery {
  uint64_t done = 0;
  bool fence_signalled(const RingFence& fence) override { return fence.seq <= done; }
};

void pool() {
  drivertest::DmaArena arena;
  std::vector<uint32_t> memory(ib_pool::kBytes / 4);
  AmdRadeonIbPool pool(arena);
  PoolAllocation piece;
  CHECK(pool.allocate(256, 256, &piece) == PoolStatus::NotReady);
  CHECK(!pool.init(ArrayView<uint32_t>(memory.data(), memory.size() - 1), 0x100000000ull));
  CHECK(!pool.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0x100000080ull));
  CHECK(pool.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0x100000000ull));
  CHECK(pool.allocate(100, 256, &piece) == PoolStatus::Ok && piece.offset == 0 && piece.gpu_address == 0x100000000ull &&
        piece.vm_address == vm::kIbPoolAddress && piece.words.size() == 25 && piece.words.data() == memory.data());
  PoolAllocation semaphore;
  CHECK(pool.allocate(8, 8, &semaphore) == PoolStatus::Ok && semaphore.offset == 100 + 4 && semaphore.bytes == 8);   // first fit after the IB
  PoolAllocation second;
  CHECK(pool.allocate(512, 256, &second) == PoolStatus::Ok && second.offset == 256 && second.vm_address == vm::kIbPoolAddress + 256);
  PoolAllocation bad;
  CHECK(pool.allocate(0, 256, &bad) == PoolStatus::BadSize && pool.allocate(6, 8, &bad) == PoolStatus::BadSize &&
        pool.allocate(256, 3, &bad) == PoolStatus::BadSize && pool.allocate(256, 512, &bad) == PoolStatus::BadSize &&
        pool.allocate(ib_pool::kBytes + 4, 256, &bad) == PoolStatus::BadSize);
  PoolAllocation rest;
  CHECK(pool.allocate(ib_pool::kBytes - 1024, 256, &rest) == PoolStatus::Ok);
  CHECK(pool.allocate(1024, 256, &bad) == PoolStatus::Full);
  // Released with fences: reused only once they signalled.
  Fences fences;
  pool.release(rest, RingFence{5, RingIndex::Gfx});
  pool.release(second, RingFence{3, RingIndex::Dma0});
  pool.release(semaphore, RingFence{});   // no fence: free now
  CHECK(pool.pending() == 2 && pool.reclaim(fences) == 0 && pool.allocate(1024, 256, &bad) == PoolStatus::Full);
  fences.done = 3;
  CHECK(pool.reclaim(fences) == 1 && pool.pending() == 1);
  fences.done = 5;
  CHECK(pool.reclaim(fences) == 1 && pool.pending() == 0 && pool.allocate(1024, 256, &bad) == PoolStatus::Ok);
  pool.release(bad, RingFence{9, RingIndex::Gfx});
  pool.release_all_pending();
  CHECK(pool.pending() == 0);
  // Many pending pieces (more than one reclaim batch).
  std::vector<PoolAllocation> pieces;
  for (int i = 0; i < 200; ++i) {
    PoolAllocation p;
    CHECK(pool.allocate(256, 256, &p) == PoolStatus::Ok);
    pieces.push_back(p);
  }
  for (int i = 0; i < 200; ++i) pool.release(pieces[i], RingFence{uint64_t(10 + i), RingIndex::Gfx});
  fences.done = 1000;
  CHECK(pool.reclaim(fences) == 200 && pool.pending() == 0);

  CHECK(uvd_segment_ok(0x10000000, 0x1000, 0x10200000) && !uvd_segment_ok(0x0ffff000, 0x2000, 0x10000000) &&
        !uvd_segment_ok(0x20000000, 0x1000, 0x10000000) && !uvd_segment_ok(0x10000000, 0, 0x10000000) &&
        uvd_segment_ok(0x1fffffff0ull, 0x10, 0x1f0000000ull) && !uvd_segment_ok(~0ull - 4, 0x10, ~0ull));
  CHECK(!ib_pool_write_combined(kTahiti) && ib_pool_write_combined(kBonaire));
  CHECK(domain::kCpu == 1 && domain::kGtt == 2 && domain::kVram == 4);
}

struct Board {
  drivertest::DmaArena arena;
  FakeCpBoard cp{arena};
  std::vector<std::unique_ptr<FakeCpRing>> rings;
  AmdRadeonVmIds ids;
  AmdRadeonScheduler scheduler;
  explicit Board(const AmdRadeonChip& chip, uint32_t ring_words = 1024) : scheduler(chip, cp, cp.pool, &ids) {
    CHECK(cp.start_pool());
    for (uint32_t i = 0; i < kRingCount; ++i) {
      rings.push_back(std::make_unique<FakeCpRing>(cp, static_cast<RingIndex>(i), ring_words));
      cp.rings.push_back(rings.back().get());
    }
  }
  FakeCpRing& ring(RingIndex index) { return *rings[static_cast<uint32_t>(index)]; }
  void start(RingIndex index) {
    CHECK(ring(index).init());
    scheduler.attach(index, ring(index).ring(), ring(index).fences());
  }
  PoolAllocation ib(uint32_t value) {
    PoolAllocation piece;
    CHECK(cp.pool.allocate(256, 256, &piece) == PoolStatus::Ok);
    CHECK(cp.ib_scratch_write(piece.words, value) == 2);
    return piece;
  }
};

void schedule_order() {
  Board board(kTahiti);
  board.start(RingIndex::Gfx);
  IbSubmission submission;
  AmdRadeonSync sync;
  RingFence fence;
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::Invalid);   // no words
  const PoolAllocation ib = board.ib(0x1234);
  submission.address = ib.gpu_address;
  submission.words = 2;
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::Ok && fence.seq == 1 && fence.ring == RingIndex::Gfx);
  CHECK(board.ring(RingIndex::Gfx).log == (std::vector<std::string>{"ib 0", "fence 1"}) && board.cp.read_scratch() == 0x1234);
  CHECK(board.scheduler.fence_signalled(fence) && board.scheduler.wait(fence, 1000) == ScheduleStatus::Ok);
  submission.ring = RingIndex::Cp1;
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::NotReady);

  // In a VM: the flush with the ID before the call, only when needed; the constant IB first.
  board.ring(RingIndex::Gfx).log.clear();
  VmClient client;
  submission.ring = RingIndex::Gfx;
  submission.vm = &client;
  submission.address = ib.vm_address;
  submission.directory_address = 0x40000000;
  submission.vm_generation = 1;
  submission.const_address = ib.vm_address;
  submission.const_words = 2;
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::Ok && fence.seq == 2);
  CHECK(board.ring(RingIndex::Gfx).log == (std::vector<std::string>{"flush 1", "const-ib 1", "ib 1", "fence 2"}));
  board.ring(RingIndex::Gfx).log.clear();
  submission.const_words = 0;
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::Ok);
  CHECK(board.ring(RingIndex::Gfx).log == (std::vector<std::string>{"ib 1", "fence 3"}));
  board.ring(RingIndex::Gfx).log.clear();
  submission.vm_generation = 2;   // tables changed
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::Ok);
  CHECK(board.ring(RingIndex::Gfx).log == (std::vector<std::string>{"flush 1", "ib 1", "fence 4"}));
  CHECK(board.ids.active(1).seq == 4);
  submission.words = 65537;
  CHECK(board.scheduler.schedule(submission, sync, &fence) == ScheduleStatus::TooBig);
  // A constant IB before Tahiti is refused; a VM submission without an ID manager too.
  Board cayman(kCayman);
  cayman.start(RingIndex::Gfx);
  IbSubmission constant;
  constant.address = 0x1000;
  constant.words = 2;
  constant.const_words = 2;
  CHECK(cayman.scheduler.schedule(constant, sync, &fence) == ScheduleStatus::Invalid);
  drivertest::DmaArena arena;
  FakeCpBoard bare(arena);
  AmdRadeonScheduler no_vm(kTahiti, bare, bare.pool, nullptr);
  FakeCpRing gfx(bare, RingIndex::Gfx, 256);
  CHECK(gfx.init());
  no_vm.attach(RingIndex::Gfx, gfx.ring(), gfx.fences());
  CHECK(no_vm.schedule(submission, sync, &fence) == ScheduleStatus::Invalid);
  no_vm.detach(RingIndex::Gfx);
  CHECK(!no_vm.ready(RingIndex::Gfx));
}

void semaphores() {
  Board board(kTahiti);
  for (RingIndex index : {RingIndex::Gfx, RingIndex::Cp1, RingIndex::Cp2, RingIndex::Dma0, RingIndex::Dma1}) board.start(index);
  const PoolAllocation ib = board.ib(7);
  IbSubmission work;
  work.address = ib.gpu_address;
  work.words = 2;
  AmdRadeonSync none;
  // A DMA job that has not run yet.
  board.ring(RingIndex::Dma0).auto_run = false;
  RingFence dma_fence;
  work.ring = RingIndex::Dma0;
  CHECK(board.scheduler.schedule(work, none, &dma_fence) == ScheduleStatus::Ok && !board.scheduler.fence_signalled(dma_fence));
  // The graphics IB depends on it: a semaphore signal on DMA 0, a wait on Gfx; the Gfx ring stalls until DMA 0 runs.
  AmdRadeonSync sync;
  sync.need(dma_fence);
  sync.need(RingFence{dma_fence.seq - 1 + 0, RingIndex::Dma0});   // an older fence of the same ring changes nothing
  CHECK(sync.needed(RingIndex::Dma0).seq == dma_fence.seq);
  work.ring = RingIndex::Gfx;
  RingFence gfx_fence;
  CHECK(board.scheduler.schedule(work, sync, &gfx_fence) == ScheduleStatus::Ok && sync.semaphores_used() == 0 && sync.cpu_waits() == 0);
  CHECK(board.ring(RingIndex::Gfx).log == (std::vector<std::string>{}) && !board.scheduler.fence_signalled(gfx_fence));
  CHECK(board.cp.pool.pending() == 1);   // the semaphore waits for the Gfx fence
  board.ring(RingIndex::Dma0).auto_run = true;
  board.ring(RingIndex::Dma0).run();
  CHECK(board.ring(RingIndex::Dma0).log == (std::vector<std::string>{"ib 0", "fence 1", "signal"}));
  CHECK(board.ring(RingIndex::Gfx).log == (std::vector<std::string>{"wait", "ib 0", "fence 1"}) && board.scheduler.fence_signalled(gfx_fence));
  Fences all;
  all.done = ~0ull;
  CHECK(board.cp.pool.reclaim(all) == 1);

  // A fence that already signalled, or one of the same ring, needs nothing.
  AmdRadeonSync done;
  done.need(dma_fence);
  done.need(RingFence{gfx_fence.seq, RingIndex::Gfx});
  board.ring(RingIndex::Gfx).log.clear();
  CHECK(board.scheduler.schedule(work, done, &gfx_fence) == ScheduleStatus::Ok &&
        board.ring(RingIndex::Gfx).log == (std::vector<std::string>{"ib 0", "fence 2"}));

  // Five rings to wait for: four semaphores, then a CPU wait for the fifth (done by a thread that runs that ring later).
  Board many(kTahiti);
  for (RingIndex index : {RingIndex::Gfx, RingIndex::Cp1, RingIndex::Cp2, RingIndex::Dma0, RingIndex::Dma1, RingIndex::Uvd}) many.start(index);
  const PoolAllocation ib2 = many.ib(9);
  IbSubmission job;
  job.address = ib2.gpu_address;
  job.words = 2;
  AmdRadeonSync wide;
  for (RingIndex index : {RingIndex::Cp1, RingIndex::Cp2, RingIndex::Dma0, RingIndex::Dma1, RingIndex::Uvd}) {
    many.ring(index).auto_run = false;
    job.ring = index;
    RingFence f;
    AmdRadeonSync empty;
    CHECK(many.scheduler.schedule(job, empty, &f) == ScheduleStatus::Ok);
    wide.need(f);
  }
  std::thread late([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    many.ring(RingIndex::Uvd).auto_run = true;
    many.ring(RingIndex::Uvd).run();
  });
  job.ring = RingIndex::Gfx;
  RingFence result;
  CHECK(many.scheduler.schedule(job, wide, &result) == ScheduleStatus::Ok && wide.semaphores_used() == 0 && wide.cpu_waits() == 1);
  late.join();
  for (RingIndex index : {RingIndex::Cp1, RingIndex::Cp2, RingIndex::Dma0, RingIndex::Dma1}) {
    many.ring(index).auto_run = true;
    many.ring(index).run();
  }
  CHECK(many.scheduler.fence_signalled(result) && many.ring(RingIndex::Gfx).log.size() == 6);   // four waits, the IB, the fence

  // Fallbacks to the CPU: semaphores disabled, a refused signal, a refused wait. Each undoes the other ring's words.
  for (int mode = 0; mode < 3; ++mode) {
    Board fallback(kTahiti);
    fallback.start(RingIndex::Gfx);
    fallback.start(RingIndex::Dma0);
    fallback.cp.semaphores_enabled = mode != 0;
    fallback.cp.refuse_signal = mode == 1;
    fallback.cp.refuse_wait = mode == 2;
    const PoolAllocation ib3 = fallback.ib(3);
    IbSubmission step;
    step.address = ib3.gpu_address;
    step.words = 2;
    step.ring = RingIndex::Dma0;
    fallback.ring(RingIndex::Dma0).auto_run = false;
    RingFence first;
    AmdRadeonSync empty;
    CHECK(fallback.scheduler.schedule(step, empty, &first) == ScheduleStatus::Ok);
    const uint32_t dma_writes = fallback.ring(RingIndex::Dma0).wptr_writes;
    std::thread runner([&]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      fallback.ring(RingIndex::Dma0).run();
    });
    AmdRadeonSync after;
    after.need(first);
    step.ring = RingIndex::Gfx;
    RingFence second;
    CHECK(fallback.scheduler.schedule(step, after, &second) == ScheduleStatus::Ok && after.cpu_waits() == 1 && after.semaphores_used() == 0);
    runner.join();
    CHECK(fallback.ring(RingIndex::Dma0).wptr_writes == dma_writes);   // nothing committed on DMA 0
    CHECK(fallback.ring(RingIndex::Gfx).log == (std::vector<std::string>{"ib 0", "fence 1"}));
    CHECK(fallback.cp.pool.pending() == 0);   // the semaphore went back at once
  }

  // Syncing to a ring that does not run is refused; a CPU wait that runs into the ring's deadlock reports it.
  Board odd(kTahiti);
  odd.start(RingIndex::Gfx);
  odd.start(RingIndex::Dma1);
  odd.ring(RingIndex::Dma1).auto_run = false;
  const PoolAllocation ib4 = odd.ib(1);
  IbSubmission step;
  step.address = ib4.gpu_address;
  step.words = 2;
  step.ring = RingIndex::Dma1;
  RingFence dma1;
  AmdRadeonSync empty;
  CHECK(odd.scheduler.schedule(step, empty, &dma1) == ScheduleStatus::Ok);
  AmdRadeonSync bad;
  bad.need(RingFence{1, RingIndex::Cp2});
  step.ring = RingIndex::Gfx;
  RingFence unused;
  CHECK(odd.scheduler.schedule(step, bad, &unused) == ScheduleStatus::Invalid);
  CHECK(odd.ring(RingIndex::Gfx).ring().wptr() == 0);   // the reservation was given back
  odd.cp.semaphores_enabled = false;
  odd.ring(RingIndex::Dma1).locked_ = true;
  odd.scheduler.set_wait_timeout(20'000);
  AmdRadeonSync locked;
  locked.need(dma1);
  CHECK(odd.scheduler.schedule(step, locked, &unused) == ScheduleStatus::Deadlock && odd.ring(RingIndex::Dma1).fences().needs_reset());
  CHECK(odd.ring(RingIndex::Gfx).ring().wptr() == 0);
  CHECK(odd.scheduler.wait(dma1, 1000) == ScheduleStatus::Deadlock);
  odd.ring(RingIndex::Dma1).fences().clear_reset();
  odd.ring(RingIndex::Dma1).locked_ = false;
  CHECK(odd.scheduler.wait(dma1, 10'000) == ScheduleStatus::TimedOut);
  CHECK(odd.scheduler.wait(RingFence{}, 0) == ScheduleStatus::Ok);
}

void room() {
  // A 128-word ring holds one IB reservation (96 words) at a time.
  Board board(kTahiti, 128);
  board.start(RingIndex::Gfx);
  board.ring(RingIndex::Gfx).auto_run = false;
  const PoolAllocation ib = board.ib(5);
  IbSubmission work;
  work.address = ib.gpu_address;
  work.words = 2;
  AmdRadeonSync sync;
  RingFence first, second;
  CHECK(board.scheduler.schedule(work, sync, &first) == ScheduleStatus::Ok);
  // The second waits for the first fence: the ring runs it 20 ms later.
  std::thread runner([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    board.ring(RingIndex::Gfx).run();
  });
  CHECK(board.scheduler.schedule(work, sync, &second) == ScheduleStatus::Ok && second.seq == 2);
  runner.join();
  CHECK(board.scheduler.fence_signalled(first));
  // Nothing outstanding that could free room: refused at once. (Fill the ring with words that never run.)
  board.ring(RingIndex::Gfx).run();
  CHECK(board.scheduler.fence_signalled(second));
  CHECK(board.ring(RingIndex::Gfx).ring().try_allocate(100) == RingStatus::Ok);
  for (int i = 0; i < 100; ++i) board.ring(RingIndex::Gfx).ring().write(drivertest::fakecp::kNop);
  board.ring(RingIndex::Gfx).ring().commit(false);   // 112 words of no-ops the model has not run
  RingFence third;
  CHECK(board.scheduler.schedule(work, sync, &third) == ScheduleStatus::NoRoom);
  // A ring too small for any IB.
  Board tiny(kTahiti, 64);
  tiny.start(RingIndex::Gfx);
  CHECK(tiny.scheduler.schedule(work, sync, &third) == ScheduleStatus::TooBig);
  CHECK(std::string(schedule_status_name(ScheduleStatus::NoRoom)) == "no room on the ring");
}

void ring_tests() {
  drivertest::FakeDriverTime time;
  Board board(kTahiti);
  board.start(RingIndex::Gfx);
  CHECK(run_ring_test(board.ring(RingIndex::Gfx).ring(), board.cp, time) == RingTestStatus::Passed &&
        board.cp.read_scratch() == ring_test::kWritten && time.total_delay_us() == 0);
  // The CP does not run: polled every microsecond for 100 ms, then timed out.
  board.ring(RingIndex::Gfx).auto_run = false;
  CHECK(run_ring_test(board.ring(RingIndex::Gfx).ring(), board.cp, time) == RingTestStatus::TimedOut && board.cp.read_scratch() == ring_test::kInitial &&
        time.total_delay_us() >= ring_test::kRingTimeoutUs && time.delay_count() >= 100'000);
  board.ring(RingIndex::Gfx).run();
  board.ring(RingIndex::Gfx).auto_run = true;
  FakeCpRing unstarted(board.cp, RingIndex::Cp1, 64);
  CHECK(run_ring_test(unstarted.ring(), board.cp, time) == RingTestStatus::NoRoom);

  CHECK(run_ib_test(board.scheduler, board.cp.pool, RingIndex::Gfx, board.cp) == RingTestStatus::Passed);
  CHECK(board.ring(RingIndex::Gfx).log.back().rfind("fence", 0) == 0);
  board.ring(RingIndex::Gfx).ignore_ibs = true;   // the IB runs but writes nothing
  CHECK(run_ib_test(board.scheduler, board.cp.pool, RingIndex::Gfx, board.cp) == RingTestStatus::Failed);
  board.ring(RingIndex::Gfx).ignore_ibs = false;
  CHECK(run_ib_test(board.scheduler, board.cp.pool, RingIndex::Cp1, board.cp) == RingTestStatus::Failed);   // ring not started
  board.ring(RingIndex::Gfx).drop_fences = true;   // the fence never lands: 1 s
  CHECK(run_ib_test(board.scheduler, board.cp.pool, RingIndex::Gfx, board.cp) == RingTestStatus::TimedOut);
  board.ring(RingIndex::Gfx).drop_fences = false;
  // The pool is full: no memory for the IB.
  std::vector<PoolAllocation> hog;
  PoolAllocation piece;
  while (board.cp.pool.allocate(4096, 256, &piece) == PoolStatus::Ok) hog.push_back(piece);
  while (board.cp.pool.allocate(256, 256, &piece) == PoolStatus::Ok) hog.push_back(piece);
  CHECK(run_ib_test(board.scheduler, board.cp.pool, RingIndex::Gfx, board.cp) == RingTestStatus::NoMemory);
}

void threads() {
  Board board(kTahiti);
  board.start(RingIndex::Gfx);
  board.start(RingIndex::Dma0);
  std::atomic<int> failures{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t]() {
      VmClient client;
      for (int i = 0; i < 300; ++i) {
        PoolAllocation piece;
        while (board.cp.pool.allocate(256, 256, &piece) != PoolStatus::Ok) (void)board.cp.pool.reclaim(board.scheduler);
        (void)board.cp.ib_scratch_write(piece.words, uint32_t(i));
        IbSubmission work;
        work.ring = (t & 1) ? RingIndex::Dma0 : RingIndex::Gfx;
        work.address = (t & 2) ? piece.vm_address : piece.gpu_address;
        work.words = 2;
        work.vm = (t & 2) ? &client : nullptr;
        work.directory_address = 0x40000000 + uint64_t(t) * 0x10000;
        work.vm_generation = uint64_t(i / 10);
        AmdRadeonSync sync;
        RingFence fence;
        if (board.scheduler.schedule(work, sync, &fence) != ScheduleStatus::Ok) failures.fetch_add(1);
        board.cp.pool.release(piece, fence);
        if (board.scheduler.wait(fence, 1'000'000) != ScheduleStatus::Ok) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& worker : workers) worker.join();
  CHECK(failures.load() == 0);
  (void)board.cp.pool.reclaim(board.scheduler);
  CHECK(board.cp.pool.pending() == 0);
  CHECK(board.ring(RingIndex::Gfx).fences().last_complete() == 600 && board.ring(RingIndex::Dma0).fences().last_complete() == 600);
}

}  // namespace

int main() {
  pool();
  schedule_order();
  semaphores();
  room();
  ring_tests();
  threads();
  if (g_failed != 0) {
    printf("AmdRadeonSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonSubmitTest: all passed\n");
  return 0;
}
