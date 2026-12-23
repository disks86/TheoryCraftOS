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

// The host-side scheduler (docs/Hardware/Arm/MaliValhallCsf.md 10.5..10.8, 15.3, 15.4) against tests/FakeMaliCsfCsgFirmware.hpp and a host model:
// the create checks, submit (ring words, pointer page, doorbell, tick requests), completion through SYNC_UPDATE and the fences, the priority-ordered
// picks with rotation and the CSG priorities, the early tick on IDLE, REALTIME preemption, the user-AS limit, the idle fill and idle reporting,
// the sync-wait re-evaluation of evicted groups, the 5 s job timeout (paused while not resident), FATAL (recoverable and CS_UNRECOVERABLE), FAULT
// ranges, PROGRESS_TIMER_EVENT, the OOM work, failed jobs (EINVAL / ETIMEDOUT / ECANCELED) and their sync objects, suspend_all / resume_all with
// the timed-out and innocent flags, destroy, a STATUS_UPDATE timeout, allocation failure at every index, and several submitting threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfCsgFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfScheduler.hpp"

using namespace hardware::mali_csf;
using drivertest::DmaArena;
using drivertest::FakeMaliCsfCsgFirmware;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kCsgIdle = 1u << 29, kCsgSyncUpdate = 1u << 28, kCsgProgress = 1u << 31;
constexpr uint32_t kCsFatal = 1u << 30, kCsFault = 1u << 31, kCsOom = 1u << 26, kCsProtm = 1u << 27;

uint64_t le64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}
uint32_t le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

struct QueueMemory {
  std::vector<uint8_t> ring = std::vector<uint8_t>(0x1000, 0);
  std::vector<uint8_t> sync = std::vector<uint8_t>(16, 0);
  std::vector<uint8_t> page = std::vector<uint8_t>(0x2000, 0);
  MaliCsfInterfaceWindow window{ByteView(page.data(), page.size())};
  uint64_t insert() const { return le64(page.data()); }
  uint64_t host_extract() const { return le64(page.data() + 8); }
  void set_extract(uint64_t value) { memcpy(page.data() + 0x1000, &value, 8); }
  void set_seqno(uint64_t value) { memcpy(sync.data(), &value, 8); }
  void set_status(uint32_t value) { memcpy(sync.data() + 8, &value, 4); }
  uint64_t seqno() const { return le64(sync.data()); }
  uint32_t status() const { return le32(sync.data() + 8); }
};

struct FakeHost final : IMaliCsfSchedulerHost {
  uint32_t as_limit = 7;
  std::map<uint32_t, uint32_t> as_of;        // vm -> AS
  std::map<uint32_t, uint32_t> resident;     // vm -> resident groups
  std::map<uint64_t, uint64_t> seqnos;       // sync VA -> seqno (read_sync_seqno)
  std::vector<uint32_t> faulty;
  Status flush_status = Status::Ok, oom_status = Status::Ok, as_status = Status::Ok;
  uint32_t flushes = 0, resets = 0, ooms = 0, acquires = 0, releases = 0;
  std::vector<bool> idle_reports;
  uint64_t oom_chunk = 0x7'0000'0000ull | 0x20;

  Status acquire_as(uint32_t vm, uint32_t* as) override {
    ++acquires;
    if (as_status != Status::Ok) return as_status;
    if (!as_of.count(vm)) {
      if (as_of.size() >= as_limit) return Status::Busy;
      as_of[vm] = static_cast<uint32_t>(as_of.size()) + 1;
    }
    ++resident[vm];
    *as = as_of[vm];
    return Status::Ok;
  }
  void release_as(uint32_t vm) override {
    ++releases;
    if (resident[vm]) --resident[vm];
  }
  bool vm_faulty(uint32_t vm) override {
    for (uint32_t v : faulty)
      if (v == vm) return true;
    return false;
  }
  Status flush_caches() override {
    ++flushes;
    return flush_status;
  }
  bool read_sync_seqno(uint32_t, uint64_t va, bool, uint64_t* seqno) override {
    if (!seqnos.count(va)) return false;
    *seqno = seqnos[va];
    return true;
  }
  Status tiler_oom(MaliCsfCsgSlots& slots, uint32_t, uint32_t slot, uint32_t cs) override {
    ++ooms;
    if (oom_status != Status::Ok) return oom_status;
    return slots.answer_tiler_oom(slot, cs, oom_chunk);
  }
  void request_reset() override { ++resets; }
  void report_idle(bool idle) override { idle_reports.push_back(idle); }
};

struct Fixture {
  explicit Fixture(uint32_t group_num = 3, uint32_t user_ases = 7) : fw(time, config(group_num)), window(ByteView(fw.memory(), fw.memory_bytes())) {
    CHECK(parse_interface(window, FakeMaliCsfCsgFirmware::kSectionVa, &layout) == InterfaceError::None);
    CHECK(encoding.resolve(10));
    slots = std::make_unique<MaliCsfCsgSlots>(window, layout, fw.gpu(), 24, time);
    sched = std::make_unique<MaliCsfScheduler>(arena, *slots, layout, encoding, host, time, user_ases);
  }
  ~Fixture() {
    sched.reset();
    slots.reset();
  }
  static FakeMaliCsfCsgFirmware::Config config(uint32_t group_num) {
    FakeMaliCsfCsgFirmware::Config c;
    c.group_num = group_num;
    return c;
  }
  DmaArena arena;
  drivertest::FakeDriverTime time;
  FakeMaliCsfCsgFirmware fw;
  MaliCsfInterfaceWindow window;
  InterfaceLayout layout;
  RingEncoding encoding;
  FakeHost host;
  std::unique_ptr<MaliCsfCsgSlots> slots;
  std::unique_ptr<MaliCsfScheduler> sched;
  std::vector<std::unique_ptr<QueueMemory>> memory;

  uint64_t sync_va(uint32_t index) const { return 0x2'0000'0000ull + index * 0x100; }
  // A group of `queues` queues; memory[first..] are its queues.
  uint32_t group(GroupPriority priority, uint32_t vm, uint32_t queues = 1, uint32_t* first = nullptr) {
    std::vector<SchedulerQueue> descs;
    if (first) *first = static_cast<uint32_t>(memory.size());
    for (uint32_t j = 0; j < queues; ++j) {
      const uint32_t index = static_cast<uint32_t>(memory.size());
      memory.push_back(std::make_unique<QueueMemory>());
      QueueMemory& m = *memory.back();
      SchedulerQueue q;
      q.priority = j;
      q.ring = ByteView(m.ring.data(), m.ring.size());
      q.ring_va = 0x1'0000'0000ull + index * 0x10000;
      q.pointers = &m.window;
      q.pointers_va = 0x0500'0000 + index * 0x2000;
      q.sync = ByteView(m.sync.data(), m.sync.size());
      q.sync_va = sync_va(index);
      descs.push_back(q);
    }
    SchedulerGroup g;
    g.vm = vm;
    g.priority = priority;
    g.allow_compute = 0xF;
    g.allow_fragment = 0xF;
    g.allow_other = 1;
    g.max_compute = 4;
    g.max_fragment = 4;
    g.max_tiler = 1;
    g.suspend_buf = 0x0600'0000 + vm * 0x10000;
    g.queues = ArrayView<const SchedulerQueue>(descs.data(), descs.size());
    uint32_t handle = 0;
    CHECK(sched->create_group(g, &handle) == Status::Ok && handle != 0);
    return handle;
  }
  SubmitResult submit(uint32_t handle, uint32_t queue = 0, Status expected = Status::Ok) {
    SubmitRequest r;
    r.stream_addr = 0x40'0000'0000ull;
    r.stream_size = 0x100;
    r.latest_flush = 5;
    SubmitResult out;
    const Status s = sched->submit(handle, queue, r, &out);
    CHECK(s == expected);
    return out;
  }
  void irq() { sched->handle_job_irq(fw.take_irq()); }
  uint32_t csg_priority(uint32_t slot) const { return fw.r32(fw.csg_in(slot) + 0x34) >> 28; }
  FenceStatus fence(uint32_t handle, uint32_t queue, uint64_t number) {
    FenceStatus st = FenceStatus::TimedOut;
    CHECK(sched->wait(handle, queue, number, 0, &st) == Status::Ok);
    return st;
  }
};

void test_create_checks() {
  QueueMemory m;   // (outlives the scheduler, as the contract says)
  Fixture f;
  SchedulerQueue q;
  q.ring = ByteView(m.ring.data(), m.ring.size());
  q.ring_va = 0x1'0000'0000ull;
  q.pointers = &m.window;
  q.pointers_va = 0x0500'0000;
  q.sync = ByteView(m.sync.data(), m.sync.size());
  q.sync_va = 0x2'0000'0000ull;
  SchedulerGroup g;
  g.queues = ArrayView<const SchedulerQueue>(&q, 1);
  uint32_t h = 0;
  CHECK(f.sched->create_group(g, &h) == Status::Ok && h == 1);
  CHECK(f.sched->idle_listed(h) && !f.sched->runnable(h));
  SchedulerQueue bad = q;
  bad.ring = ByteView(m.ring.data(), 0x300);   // not a power of two
  g.queues = ArrayView<const SchedulerQueue>(&bad, 1);
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument && h == 0);
  bad = q;
  bad.ring = ByteView(m.ring.data(), 32);
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  bad = q;
  bad.sync = ByteView(m.sync.data(), 8);
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  bad = q;
  bad.sync_va = 0x2'0000'0004ull;
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  bad = q;
  bad.priority = 16;
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  bad = q;
  bad.pointers = nullptr;
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  bad = q;
  bad.pointers_va = 0x0500'0800;
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  g.queues = ArrayView<const SchedulerQueue>();
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  std::vector<SchedulerQueue> nine(9, q);   // stream_num is 8
  g.queues = ArrayView<const SchedulerQueue>(nine.data(), nine.size());
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  g.queues = ArrayView<const SchedulerQueue>(&q, 1);
  g.max_tiler = 16;
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  g.max_tiler = 1;
  g.priority = static_cast<GroupPriority>(4);
  CHECK(f.sched->create_group(g, &h) == Status::InvalidArgument);
  // Handles: unknown ones, destroy, reuse.
  uint32_t state = 9, fatal = 9;
  CHECK(f.sched->group_state(7, &state, &fatal) == Status::NotFound && state == 0 && fatal == 0);
  CHECK(f.sched->destroy_group(1) == Status::Ok && f.sched->destroy_group(1) == Status::NotFound);
  SubmitRequest r;
  SubmitResult out;
  CHECK(f.sched->submit(1, 0, r, &out) == Status::NotFound);
  g.priority = GroupPriority::Low;
  CHECK(f.sched->create_group(g, &h) == Status::Ok && h == 1);
  // Submit checks (10.8 step 1) and a bad queue.
  r.stream_addr = 0x1000;
  r.stream_size = 12;
  CHECK(f.sched->submit(h, 0, r, &out) == Status::InvalidArgument);
  r.stream_size = 16;
  r.latest_flush = 1u << 24;
  CHECK(f.sched->submit(h, 0, r, &out) == Status::InvalidArgument);
  r.latest_flush = 0;
  CHECK(f.sched->submit(h, 1, r, &out) == Status::InvalidArgument);
  CHECK(f.sched->submit(h, 0, r, &out) == Status::Ok && out.fence == 1 && out.seqno == 1);
}

// One group: submit while not resident, the tick that starts it, the ring and pointer page, the doorbell, completion and the fence.
void test_submit_and_complete() {
  Fixture f;
  uint32_t first = 0;
  const uint32_t h = f.group(GroupPriority::Medium, 1, 2, &first);
  QueueMemory& m = *f.memory[first];
  CHECK(f.sched->next_deadline_us() == 0);
  const SubmitResult a = f.submit(h);
  CHECK(a.fence == 1 && a.seqno == 1 && f.sched->runnable(h));
  // A free slot: a tick at once.
  CHECK(f.sched->next_deadline_us() == f.time.now_us());
  // The ring holds the kernel sequence of 10.8; the pointer page insert moved by its size.
  JobDescription jd;
  jd.cs_reg_count = 96;
  jd.latest_flush = 5;
  jd.stream_addr = 0x40'0000'0000ull;
  jd.stream_size = 0x100;
  jd.sync_address = f.sync_va(first);
  JobSequence seq;
  CHECK(build_job_sequence(f.encoding, jd, &seq) == Status::Ok);
  CHECK(m.insert() == seq.bytes() && m.host_extract() == 0);
  CHECK(memcmp(m.ring.data(), seq.words().data(), seq.bytes()) == 0);
  f.sched->poll();
  CHECK(f.sched->slot_of(h) == 0 && f.fw.groups[0].starts == 1 && f.fw.groups[0].running);
  CHECK(f.csg_priority(0) == 15 && f.fw.groups[0].cs_started == 0x3);
  CHECK((f.fw.groups[0].config & 0xF) == 1 && f.host.as_of[1] == 1);
  CHECK(f.host.idle_reports.size() == 1 && f.host.idle_reports.back() == false);
  f.irq();
  // Resident: the next submit rings doorbell 1 (CSG slot 0 + 1).
  const uint32_t kicks = f.fw.kicks[1];
  const SubmitResult b = f.submit(h);
  CHECK(b.fence == 2 && b.seqno == 2 && f.fw.kicks[1] == kicks + 1 && m.insert() == 2 * seq.bytes());
  CHECK(f.fence(h, 0, 1) == FenceStatus::TimedOut);
  // The job timeout runs while resident with jobs in flight.
  f.time.advance(1000);
  CHECK(f.sched->queue_timeout_left_us(h, 0) == kJobTimeoutUs - 1000);
  CHECK(f.sched->queue_timeout_left_us(h, 1) == kJobTimeoutUs);
  // The firmware finished job 1: SYNC_UPDATE.
  m.set_seqno(1);
  f.fw.raise_csg_event(0, kCsgSyncUpdate);
  f.irq();
  CHECK(f.fence(h, 0, 1) == FenceStatus::Done && f.fence(h, 0, 2) == FenceStatus::TimedOut);
  CHECK(f.sched->queue_timeout_left_us(h, 0) == kJobTimeoutUs);   // restarted by the completion
  m.set_seqno(2);
  f.fw.raise_csg_event(0, kCsgSyncUpdate);
  f.irq();
  CHECK(f.fence(h, 0, 2) == FenceStatus::Done && f.sched->counters().completed == 2 && f.sched->counters().failed == 0);
  // An empty submit completes with the queue's previous job: at once now.
  SubmitRequest empty;
  SubmitResult e;
  CHECK(f.sched->submit(h, 0, empty, &e) == Status::Ok && e.seqno == 2 && f.fence(h, 0, e.fence) == FenceStatus::Done);
  // A job whose sync object reports an error (status non-zero) fails with EINVAL.
  const SubmitResult c = f.submit(h);
  m.set_seqno(3);
  m.set_status(1);
  f.fw.raise_csg_event(0, kCsgSyncUpdate);
  f.irq();
  CHECK(f.fence(h, 0, c.fence) == FenceStatus::Failed && f.sched->job_error(h, 0, c.fence) == JobError::Invalid);
  CHECK(f.sched->job_error(h, 0, 1) == JobError::None);
  m.set_status(0);
  // A ring without room: Busy, nothing written (the CS has read nothing: 3 jobs of 128 bytes in use, 29 more fit in 4 KiB).
  for (uint32_t i = 0; i < 29; ++i) f.submit(h);
  const uint64_t insert = m.insert();
  CHECK(insert == 0x1000);
  f.submit(h, 0, Status::Busy);
  CHECK(m.insert() == insert);
  CHECK(f.fw.violations.empty());
}

// 10.6 steps 3, 5, 6, 7: four groups of one priority on three slots; rotation every 10 ms with distinct CSG priorities.
void test_rotation() {
  Fixture f;
  uint32_t h[4];
  for (uint32_t i = 0; i < 4; ++i) {
    h[i] = f.group(GroupPriority::Medium, i + 1);
    f.submit(h[i]);
  }
  f.sched->poll();
  CHECK(f.sched->slot_of(h[0]) == 0 && f.sched->slot_of(h[1]) == 1 && f.sched->slot_of(h[2]) == 2 && f.sched->slot_of(h[3]) == -1);
  CHECK(f.csg_priority(0) == 15 && f.csg_priority(1) == 14 && f.csg_priority(2) == 13 && f.sched->runnable(h[3]));
  // Rotation is needed: a tick 10 ms later.
  const uint64_t due = f.sched->next_deadline_us();
  CHECK(due != 0 && due <= f.time.now_us() + kTickPeriodUs);
  f.irq();
  f.sched->poll();
  CHECK(f.sched->counters().ticks == 1);
  f.time.advance(kTickPeriodUs);
  f.sched->poll();
  // The resident group with the highest CSG priority (h0) goes last: h1, h2, then h3, and h0 is suspended.
  CHECK(f.sched->counters().ticks == 2 && f.sched->counters().early_ticks == 0);
  CHECK(f.sched->slot_of(h[0]) == -1 && f.sched->runnable(h[0]) && f.fw.groups[0].suspends == 1);
  CHECK(f.sched->slot_of(h[1]) == 1 && f.sched->slot_of(h[2]) == 2 && f.sched->slot_of(h[3]) == 0);
  CHECK(f.csg_priority(1) == 15 && f.csg_priority(2) == 14 && f.csg_priority(0) == 13);
  CHECK(f.fw.groups[1].endpoint >> 28 == 15 && f.fw.groups[2].endpoint >> 28 == 14);
  CHECK(f.host.flushes == 1);   // once after the suspends (10.5)
  CHECK(f.sched->counters().priority_changes == 2 && f.sched->counters().suspends == 1 && f.sched->counters().starts == 4);
  f.irq();
  // Next rotation: h1 (now 15) goes last, h0 resumes from its suspend buffer.
  f.time.advance(kTickPeriodUs);
  f.sched->poll();
  CHECK(f.sched->slot_of(h[1]) == -1 && f.sched->slot_of(h[0]) == 1 && f.sched->counters().resumes == 1 && f.fw.groups[1].resumes == 1);
  CHECK(f.fw.groups[1].suspend_buf == 0x0601'0000ull);
  // The distinct CSG priorities of the resident groups.
  CHECK(f.csg_priority(0) != f.csg_priority(1) && f.csg_priority(1) != f.csg_priority(2) && f.csg_priority(0) != f.csg_priority(2));
  CHECK(f.fw.violations.empty());
}

// 10.6 step 2: an IDLE event ticks early; busy resident groups stay, the idle one makes room. Then the sync-wait re-evaluation.
void test_early_tick_and_sync_wait() {
  Fixture f;
  uint32_t h[4], first[4];
  for (uint32_t i = 0; i < 4; ++i) {
    h[i] = f.group(GroupPriority::Medium, i + 1, 1, &first[i]);
    f.submit(h[i]);
  }
  f.sched->poll();
  f.irq();
  // h2 (slot 2) is blocked on a sync wait: GT 7 on VA 0x3000, 64-bit.
  f.fw.set_cs_status(2, 0, 3, 0, 1u << 24 | 1u << 30 | 1u << 31, 0x3000, 7);
  f.fw.set_group_idle(2, true);
  f.fw.raise_csg_event(2, kCsgIdle);
  f.irq();
  CHECK(f.sched->counters().early_ticks == 1);
  CHECK(f.sched->slot_of(h[0]) == 0 && f.sched->slot_of(h[1]) == 1 && f.sched->slot_of(h[3]) == 2 && f.sched->slot_of(h[2]) == -1);
  CHECK(f.sched->idle_listed(h[2]) && f.fw.groups[2].suspends == 1);
  f.irq();
  // (CSG 2 now runs h3, which is busy)
  f.fw.set_group_idle(2, false);
  f.fw.set_cs_status(2, 0, 0, 0);
  // A SYNC_UPDATE elsewhere: the sync object still reads 7 (not > 7): h2 stays idle.
  f.host.seqnos[0x3000] = 7;
  f.fw.raise_csg_event(0, kCsgSyncUpdate);
  f.irq();
  CHECK(f.sched->idle_listed(h[2]) && f.sched->counters().sync_reevaluations == 1);
  // 8 > 7: runnable again, a tick (early: the busy residents stay, so h2 waits in its run list).
  f.host.seqnos[0x3000] = 8;
  f.fw.raise_csg_event(0, kCsgSyncUpdate);
  f.irq();
  CHECK(f.sched->runnable(h[2]) && f.sched->slot_of(h[2]) == -1 && f.sched->counters().early_ticks == 2);
  // At the next full tick it rotates in.
  f.time.advance(kTickPeriodUs);
  f.sched->poll();
  CHECK(f.sched->slot_of(h[2]) != -1 && f.sched->counters().resumes == 1);
  CHECK(f.fw.violations.empty());
}

// REALTIME groups take a slot at once; the user-AS limit; the idle fill and idle reporting.
void test_priorities_ases_and_idle() {
  {
    Fixture f;
    uint32_t h[3];
    for (uint32_t i = 0; i < 3; ++i) {
      h[i] = f.group(GroupPriority::Low, i + 1);
      f.submit(h[i]);
    }
    f.sched->poll();
    f.irq();
    CHECK(f.sched->resident_count() == 3);
    const uint32_t ticks = f.sched->counters().ticks;
    f.time.advance(2 * kTickPeriodUs);
    f.sched->poll();
    CHECK(f.sched->counters().ticks == ticks);   // nothing to rotate: no periodic tick
    const uint32_t rt = f.group(GroupPriority::Realtime, 9);
    f.submit(rt);
    CHECK(f.sched->next_deadline_us() == f.time.now_us());   // REALTIME: at once
    f.sched->poll();
    CHECK(f.sched->slot_of(rt) != -1 && f.csg_priority(static_cast<uint32_t>(f.sched->slot_of(rt))) == 15);
    CHECK(f.sched->resident_count() == 3 && f.sched->counters().suspends == 1);
  }
  {
    // One user AS: only one VM's groups can be resident.
    Fixture f(3, 1);
    const uint32_t a = f.group(GroupPriority::High, 1), b = f.group(GroupPriority::High, 2), c = f.group(GroupPriority::Medium, 1);
    f.submit(a);
    f.submit(b);
    f.submit(c);
    f.sched->poll();
    CHECK(f.sched->slot_of(a) == 0 && f.sched->slot_of(b) == -1 && f.sched->slot_of(c) == 1);
    CHECK(f.sched->runnable(b));
  }
  {
    // A group without work fills a free slot (step 4); every pick idle: reported idle.
    Fixture f;
    const uint32_t a = f.group(GroupPriority::Medium, 1);
    f.sched->tick();
    CHECK(f.sched->slot_of(a) == 0 && f.host.idle_reports.size() == 1 && f.host.idle_reports.back() == true);
    f.irq();
    f.submit(a);
    f.fw.set_group_idle(0, false);
    f.sched->tick();
    CHECK(f.host.idle_reports.back() == false);
    // GLB IDLE: acknowledged and a tick.
    const uint32_t ticks = f.sched->counters().ticks;
    f.fw.raise_global_idle();
    f.irq();
    CHECK(f.sched->counters().ticks == ticks + 1);
  }
}

// 10.6: the 5 s job timeout, paused while not resident; the timed-out group is terminated with ETIMEDOUT and its sync objects released.
void test_job_timeout() {
  Fixture f;
  uint32_t first = 0;
  const uint32_t h = f.group(GroupPriority::Medium, 1, 1, &first);
  const SubmitResult a = f.submit(h), b = f.submit(h);
  // Not resident: the timeout does not run.
  f.time.advance(6'000'000);
  CHECK(f.sched->queue_timeout_left_us(h, 0) == kJobTimeoutUs);
  f.sched->poll();
  f.irq();
  CHECK(f.sched->slot_of(h) == 0);
  CHECK(f.sched->next_deadline_us() == f.time.now_us() + kJobTimeoutUs);
  f.time.advance(kJobTimeoutUs - 1);
  f.sched->poll();
  CHECK(f.sched->slot_of(h) == 0);
  f.time.advance(1);
  f.sched->poll();
  CHECK(f.sched->slot_of(h) == -1 && f.fw.groups[0].terminates == 1 && f.sched->counters().timeouts == 1);
  CHECK(f.fence(h, 0, a.fence) == FenceStatus::Failed && f.fence(h, 0, b.fence) == FenceStatus::Failed);
  CHECK(f.sched->job_error(h, 0, a.fence) == JobError::TimedOut && f.sched->job_error(h, 0, b.fence) == JobError::TimedOut);
  CHECK(f.memory[first]->status() == 0xFFFFFFFFu && f.memory[first]->seqno() == 2);
  uint32_t state = 0, fatal = 0;
  CHECK(f.sched->group_state(h, &state, &fatal) == Status::Ok && state == kGroupStateTimedOut && fatal == 0);
  f.submit(h, 0, Status::Lost);
  CHECK(f.host.resident[1] == 0);
}

// 10.7: FATAL (recoverable: a tick terminates the group with EINVAL; CS_UNRECOVERABLE: a reset), FAULT ranges, PROGRESS_TIMER_EVENT, PROTM.
void test_fatal_fault_progress() {
  {
    Fixture f;
    uint32_t first = 0;
    const uint32_t h = f.group(GroupPriority::Medium, 1, 2, &first);
    const SubmitResult a = f.submit(h, 0), b = f.submit(h, 1);
    f.sched->poll();
    f.irq();
    f.fw.raise_cs_event(0, 1, kCsFatal, 0x40 | 0x123 << 8, 0x9000);
    f.irq();
    CHECK(f.sched->slot_of(h) == -1 && f.fw.groups[0].terminates == 1 && f.host.resets == 0);
    CHECK(f.sched->job_error(h, 1, b.fence) == JobError::Invalid && f.sched->job_error(h, 0, a.fence) == JobError::Canceled);
    uint32_t state = 0, fatal = 0;
    CHECK(f.sched->group_state(h, &state, &fatal) == Status::Ok && state == kGroupStateFatalFault && fatal == 0x2);
  }
  {
    Fixture f;
    const uint32_t h = f.group(GroupPriority::Medium, 1);
    f.submit(h);
    f.sched->poll();
    f.irq();
    f.fw.raise_cs_event(0, 0, kCsFatal, 0x41);
    f.irq();
    CHECK(f.host.resets == 1 && f.sched->counters().resets_requested == 1 && f.sched->next_deadline_us() == 0);
    // No tick while the reset is pending.
    const uint32_t ticks = f.sched->counters().ticks;
    f.sched->tick();
    CHECK(f.sched->counters().ticks == ticks && f.sched->slot_of(h) == 0);
  }
  {
    // FAULT: the job whose ring range holds the CS's extract pointer completes with EINVAL; the others do not.
    Fixture f;
    uint32_t first = 0;
    const uint32_t h = f.group(GroupPriority::Medium, 1, 1, &first);
    QueueMemory& m = *f.memory[first];
    const SubmitResult a = f.submit(h), b = f.submit(h), c = f.submit(h);
    f.sched->poll();
    f.irq();
    m.set_extract(0x80 + 0x40);   // inside job b (0x80..0x100)
    f.fw.raise_cs_event(0, 0, kCsFault, 0x58, 0x1234);
    f.irq();
    CHECK(f.sched->counters().faults == 1 && f.sched->slot_of(h) == 0);
    m.set_seqno(3);
    f.fw.raise_csg_event(0, kCsgSyncUpdate);
    f.irq();
    CHECK(f.fence(h, 0, a.fence) == FenceStatus::Done && f.fence(h, 0, b.fence) == FenceStatus::Failed && f.fence(h, 0, c.fence) == FenceStatus::Done);
    CHECK(f.sched->job_error(h, 0, b.fence) == JobError::Invalid);
    // PROTM_PENDING is counted and left alone (10.11 gap).
    f.fw.raise_cs_event(0, 0, kCsProtm);
    f.irq();
    CHECK(f.sched->counters().protm_pending == 1 && f.sched->slot_of(h) == 0);
  }
  {
    // PROGRESS_TIMER_EVENT: timed out, terminated by the tick at once.
    Fixture f;
    const uint32_t h = f.group(GroupPriority::Medium, 1);
    const SubmitResult a = f.submit(h);
    f.sched->poll();
    f.irq();
    f.fw.set_progress_state(0, 1);
    f.fw.raise_csg_event(0, kCsgProgress);
    f.irq();
    CHECK(f.sched->slot_of(h) == -1 && f.sched->counters().progress_timeouts == 1);
    CHECK(f.sched->job_error(h, 0, a.fence) == JobError::TimedOut);
  }
  {
    // An unhandled MMU fault of the VM: its queues fatal at the next tick.
    Fixture f;
    const uint32_t h = f.group(GroupPriority::Medium, 4);
    const SubmitResult a = f.submit(h);
    f.sched->poll();
    f.irq();
    f.host.faulty.push_back(4);
    f.sched->tick();
    CHECK(f.sched->slot_of(h) == -1 && f.sched->job_error(h, 0, a.fence) == JobError::Invalid);
  }
}

// 10.10 OOM work through the host, its failure making the queue fatal.
void test_tiler_oom() {
  Fixture f;
  const uint32_t h = f.group(GroupPriority::Medium, 1);
  f.submit(h);
  f.sched->poll();
  f.irq();
  f.fw.raise_cs_event(0, 0, kCsOom);
  f.irq();
  CHECK(f.host.ooms == 1 && f.fw.r64(f.fw.cs_in(0, 0) + 0x20) == f.host.oom_chunk && f.sched->slot_of(h) == 0);
  f.host.oom_status = Status::InvalidArgument;
  f.fw.raise_cs_event(0, 0, kCsOom);
  f.irq();
  CHECK(f.host.ooms == 2 && f.sched->slot_of(h) == -1);
  uint32_t state = 0, fatal = 0;
  CHECK(f.sched->group_state(h, &state, &fatal) == Status::Ok && fatal == 1);
}

// 15.2 / 15.4: suspend_all with a slot that does not answer SUSPEND (terminated, timed out, innocent), resume_all resuming the others.
void test_suspend_and_resume_all() {
  Fixture f;
  uint32_t h[3];
  for (uint32_t i = 0; i < 3; ++i) {
    h[i] = f.group(GroupPriority::Medium, i + 1);
    f.submit(h[i]);
  }
  f.sched->poll();
  f.irq();
  f.fw.ignore_state[1] = 2;   // CSG 1 never answers SUSPEND
  CHECK(f.sched->suspend_all() == Status::Timeout);
  CHECK(f.sched->stopped() && f.sched->resident_count() == 0 && f.host.flushes == 1);
  uint32_t state = 0, fatal = 0;
  CHECK(f.sched->group_state(h[1], &state, &fatal) == Status::Ok && state == (kGroupStateTimedOut | kGroupStateInnocent));
  CHECK(f.sched->group_state(h[0], &state, &fatal) == Status::Ok && state == 0);
  CHECK(f.sched->runnable(h[0]) && f.sched->runnable(h[2]) && !f.sched->runnable(h[1]));
  // Stopped: polls and submits do not start anything.
  f.submit(h[0]);
  f.sched->poll();
  CHECK(f.sched->resident_count() == 0 && f.sched->next_deadline_us() == 0);
  // The firmware came back (a reset: every slot forgotten).
  f.fw.ignore_state[1] = -1;
  f.slots->reset_all();
  f.sched->resume_all();
  CHECK(!f.sched->stopped() && f.sched->slot_of(h[0]) != -1 && f.sched->slot_of(h[2]) != -1 && f.sched->counters().resumes == 2);
  CHECK(f.sched->job_error(h[1], 0, 1) == JobError::TimedOut);
  // A flush that fails after the suspends: the suspended groups cannot resume.
  f.irq();
  f.host.flush_status = Status::Timeout;
  CHECK(f.sched->suspend_all() == Status::Timeout);
  CHECK(f.sched->job_error(h[0], 0, 1) == JobError::Canceled && f.sched->job_error(h[0], 0, 2) == JobError::Canceled);
  f.sched->resume_all();
  CHECK(f.sched->resident_count() == 0);
}

// Destroy while resident; a STATUS_UPDATE that is not answered requests a reset.
void test_destroy_and_status_timeout() {
  {
    Fixture f;
    uint32_t first = 0;
    const uint32_t h = f.group(GroupPriority::Medium, 1, 1, &first);
    const SubmitResult a = f.submit(h);
    f.sched->poll();
    f.irq();
    std::vector<uint8_t> keep;
    CHECK(f.sched->destroy_group(h) == Status::Ok && f.fw.groups[0].terminates == 1 && f.sched->resident_count() == 0);
    CHECK(f.memory[first]->status() == 0xFFFFFFFFu && f.memory[first]->seqno() == a.seqno);
    CHECK(f.host.releases == 1);
  }
  {
    Fixture f;
    const uint32_t h = f.group(GroupPriority::Medium, 1);
    f.submit(h);
    f.sched->poll();
    f.irq();
    f.fw.ignore_csg[0] = true;
    f.sched->tick();
    CHECK(f.host.resets == 1 && f.sched->slot_of(h) == 0);
  }
}

// Allocation failure at every index of create_group: nothing left behind, and the scheduler still works.
void test_allocation_failures() {
  for (uint32_t n = 0; n < 32; ++n) {
    Fixture f;
    f.arena.fail_after(n);
    uint32_t first = 0;
    std::vector<SchedulerQueue> descs;
    for (uint32_t j = 0; j < 3; ++j) {
      f.memory.push_back(std::make_unique<QueueMemory>());
      QueueMemory& m = *f.memory.back();
      SchedulerQueue q;
      q.ring = ByteView(m.ring.data(), m.ring.size());
      q.ring_va = 0x1'0000'0000ull + j * 0x10000;
      q.pointers = &m.window;
      q.pointers_va = 0x0500'0000 + j * 0x2000;
      q.sync = ByteView(m.sync.data(), m.sync.size());
      q.sync_va = f.sync_va(j);
      descs.push_back(q);
    }
    (void)first;
    SchedulerGroup g;
    g.vm = 1;
    g.queues = ArrayView<const SchedulerQueue>(descs.data(), descs.size());
    uint32_t h = 0;
    const Status s = f.sched->create_group(g, &h);
    f.arena.clear_failures();
    CHECK(s == Status::Ok || s == Status::OutOfMemory);
    if (s == Status::OutOfMemory) {
      CHECK(h == 0 && f.sched->destroy_group(1) == Status::NotFound);
      CHECK(f.sched->create_group(g, &h) == Status::Ok && h == 1);
    }
    f.submit(h);
    f.sched->poll();
    CHECK(f.sched->slot_of(h) == 0);
  }
}

// Several threads submit to their own groups and wait for their fences while the device thread plays the firmware: SYNC_UPDATE for every running
// CSG, the JOB IRQ work and poll().
void test_threads() {
  Fixture f;
  constexpr uint32_t kThreads = 4, kJobs = 30;   // (30 jobs of 128 bytes fit the 4 KiB ring: the model never moves the extract pointer)
  uint32_t h[kThreads], first[kThreads];
  for (uint32_t i = 0; i < kThreads; ++i) {
    h[i] = f.group(GroupPriority::Medium, i + 1, 1, &first[i]);
    f.memory[first[i]]->set_seqno(uint64_t{1} << 40);   // every job is done once the scheduler looks
  }
  std::atomic<uint32_t> finished{0};
  std::atomic<bool> bad{false};
  std::vector<std::thread> threads;
  for (uint32_t i = 0; i < kThreads; ++i) {
    threads.emplace_back([&, i] {
      for (uint32_t n = 0; n < kJobs; ++n) {
        SubmitRequest r;
        r.stream_addr = 0x40'0000'0000ull;
        r.stream_size = 0x40;
        SubmitResult out;
        Status s;
        while ((s = f.sched->submit(h[i], 0, r, &out)) == Status::Busy) std::this_thread::yield();
        if (s != Status::Ok) {
          bad = true;
          break;
        }
        FenceStatus st = FenceStatus::TimedOut;
        while (st == FenceStatus::TimedOut) {
          if (f.sched->wait(h[i], 0, out.fence, 2000, &st) != Status::Ok) bad = true;
        }
        if (st != FenceStatus::Done) bad = true;
      }
      ++finished;
    });
  }
  // The device: completes by extract (the CS "consumed" everything), signals SYNC_UPDATE on running CSGs.
  uint32_t rounds = 0;
  while (finished.load() < kThreads && rounds < 200000) {
    ++rounds;
    for (uint32_t n = 0; n < 3; ++n)
      if (f.fw.groups[n].running) f.fw.raise_csg_event(n, kCsgSyncUpdate);
    f.irq();
    f.sched->poll();
    f.time.advance(500);
    std::this_thread::yield();
  }
  for (std::thread& t : threads) t.join();
  CHECK(!bad.load() && finished.load() == kThreads);
  CHECK(f.sched->counters().completed == kThreads * kJobs && f.sched->counters().failed == 0);
  CHECK(f.fw.violations.empty());
}

}  // namespace

int main() {
  test_create_checks();
  test_submit_and_complete();
  test_rotation();
  test_early_tick_and_sync_wait();
  test_priorities_ases_and_idle();
  test_job_timeout();
  test_fatal_fault_progress();
  test_tiler_oom();
  test_suspend_and_resume_all();
  test_destroy_and_status_timeout();
  test_allocation_failures();
  test_threads();
  if (g_failed) {
    printf("MaliCsfSchedulerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfSchedulerTest: all passed\n");
  return 0;
}
