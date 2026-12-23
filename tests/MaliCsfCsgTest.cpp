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

// The CSG and CS slots (docs/Hardware/Arm/MaliValhallCsf.md 10.2..10.5, 10.7, 10.10 steps 4, 5) against tests/FakeMaliCsfCsgFirmware.hpp: the
// exact words of a CS slot and a CSG slot, the ring pointer page, start / suspend / resume / terminate batches with their timeouts and fallbacks,
// the flush after a suspend, the 100 ms budget of a batch, an interface that reads all-ones, every JOB IRQ event and its acknowledgement, the
// TILER_OOM answer, and the failed-job sync object.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfCsgFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCsg.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRing.hpp"

using namespace hardware::mali_csf;
using drivertest::FakeMaliCsfCsgFirmware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// One queue's ring pointer page in host memory, and the window the unit is given on it.
struct PointerPage {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(0x2000, 0);
  MaliCsfInterfaceWindow window{ByteView(bytes.data(), bytes.size())};
  uint64_t r64(uint32_t at) const {
    uint64_t v;
    memcpy(&v, bytes.data() + at, 8);
    return v;
  }
  void w64(uint32_t at, uint64_t v) { memcpy(bytes.data() + at, &v, 8); }
};

struct Recorder final : IMaliCsfEventSink {
  std::vector<std::string> events;
  void global_idle() override { events.push_back("global idle"); }
  void group_idle(uint32_t slot) override { events.push_back("idle " + std::to_string(slot)); }
  void progress_timeout(uint32_t slot, uint32_t endpoint) override {
    events.push_back("progress " + std::to_string(slot) + " " + std::to_string(endpoint));
  }
  void sync_update(uint32_t slot) override { events.push_back("sync " + std::to_string(slot)); }
  void queue_fatal(uint32_t slot, uint32_t cs, const CsException& e) override {
    char text[96];
    snprintf(text, sizeof text, "fatal %u/%u %02x %06x %llx %d", slot, cs, e.type(), e.data(), static_cast<unsigned long long>(e.info), e.unrecoverable());
    events.push_back(text);
  }
  void queue_fault(uint32_t slot, uint32_t cs, const CsException& e) override {
    char text[96];
    snprintf(text, sizeof text, "fault %u/%u %02x %llx", slot, cs, e.type(), static_cast<unsigned long long>(e.info));
    events.push_back(text);
  }
  void tiler_oom(uint32_t slot, uint32_t cs) override { events.push_back("oom " + std::to_string(slot) + "/" + std::to_string(cs)); }
  void protm_pending(uint32_t slot, uint32_t cs) override { events.push_back("protm " + std::to_string(slot) + "/" + std::to_string(cs)); }
};

// The interface window, which can be made to read all-ones and drop writes (a GPU that lost power).
struct SwitchableWindow final : hardware::driver::IRegisterSpace {
  explicit SwitchableWindow(ByteView memory) : inner(memory) {}
  MaliCsfInterfaceWindow inner;
  bool dead = false;
  uint64_t read(uint64_t offset, uint8_t bytes) override { return dead ? ~uint64_t{0} >> (64 - 8 * bytes) : inner.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (!dead) inner.write(offset, bytes, value);
  }
  uint64_t length() const override { return inner.length(); }
};

struct Fixture {
  explicit Fixture(FakeMaliCsfCsgFirmware::Config config = {})
      : fw(time, config), window(ByteView(fw.memory(), fw.memory_bytes())) {
    CHECK(parse_interface(window, FakeMaliCsfCsgFirmware::kSectionVa, &layout) == InterfaceError::None);
    slots = std::make_unique<MaliCsfCsgSlots>(window, layout, fw.gpu(), config.doorbells, time);
    for (auto& p : pages) p = std::make_unique<PointerPage>();
  }
  drivertest::FakeDriverTime time;
  FakeMaliCsfCsgFirmware fw;
  SwitchableWindow window;
  InterfaceLayout layout;
  std::unique_ptr<MaliCsfCsgSlots> slots;
  std::unique_ptr<PointerPage> pages[8];

  QueueBinding queue(uint32_t cs, uint32_t page) {
    QueueBinding q;
    q.cs = cs;
    q.ringbuf_base = 0x1'0000'0000ull + cs * 0x10000;
    q.ringbuf_size = 0x8000;
    q.pointers_va = 0x0500'0000 + page * 0x2000;
    q.pointers = &pages[page]->window;
    q.priority = cs & 0xF;
    return q;
  }
  static GroupBinding group(uint32_t priority = 15, uint32_t as = 3) {
    GroupBinding g;
    g.allow_compute = 0x50005;
    g.allow_fragment = 0x50004;
    g.allow_other = 1;
    g.max_compute = 4;
    g.max_fragment = 3;
    g.max_tiler = 1;
    g.priority = priority;
    g.as = as;
    g.suspend_buf = 0x0600'0000;
    g.protm_suspend_buf = 0x0601'0000;
    return g;
  }
  // Binds `slot` with queues 0 and 2 (pages 2 * slot and 2 * slot + 1) and starts it.
  void start(uint32_t slot, uint32_t priority = 15) {
    const QueueBinding queues[] = {queue(0, 2 * slot % 8), queue(2, (2 * slot + 1) % 8)};
    uint32_t work = 0;
    CHECK(slots->bind(slot, group(priority), ArrayView<const QueueBinding>(queues, 2), &work) == Status::Ok);
    CsgBatch batch;
    batch.request_state(slot, kCsgStart);
    batch.request_events(slot, reg_endpoint_config());
    CsgBatchResult r;
    CHECK(slots->run(batch, &r) == Status::Ok && r.acked == 1u << slot);
    CHECK(slots->state(slot) == CsgState::Active);
  }
  static uint32_t reg_endpoint_config() { return 1u << 4; }
  uint32_t csg_in(uint32_t n, uint32_t at) const { return fw.r32(fw.csg_in(n) + at); }
  uint32_t cs_in(uint32_t n, uint32_t j, uint32_t at) const { return fw.r32(fw.cs_in(n, j) + at); }
};

void test_counts() {
  static_assert(csg_slot_count(3) == 3 && csg_slot_count(8) == 8 && csg_slot_count(16) == 16 && csg_slot_count(31) == 16 && csg_slot_count(40) == 16);
  static_assert(user_as_count(0xFF) == 7 && user_as_count(0x1) == 0 && user_as_count(0xFFFF) == 15);
  static_assert(queue_doorbell(0) == 1 && queue_doorbell(15) == 16);
  // Sync-wait conditions (10.6): GT seqno > ref, LE seqno <= ref, GE (kbase); 32-bit waits on the low halves; unknown counts as satisfied.
  static_assert(sync_wait_satisfied(kSyncGt, true, 5, 4) && !sync_wait_satisfied(kSyncGt, true, 4, 4));
  static_assert(sync_wait_satisfied(kSyncLe, true, 4, 4) && !sync_wait_satisfied(kSyncLe, true, 5, 4));
  static_assert(sync_wait_satisfied(kSyncGe, true, 4, 4) && !sync_wait_satisfied(kSyncGe, true, 3, 4));
  static_assert(sync_wait_satisfied(kSyncGt, false, 0x1'0000'0005ull, 4) && !sync_wait_satisfied(kSyncGt, true, 0x0'0000'0003ull, 0x1'0000'0000ull));
  static_assert(!sync_wait_satisfied(kSyncGt, false, 0x2'0000'0001ull, 0x1'0000'0002ull));
  static_assert(sync_wait_satisfied(7, true, 0, 100));
  Fixture f;
  CHECK(f.slots->slot_count() == 8 && f.slots->stream_count() == 8);
  FakeMaliCsfCsgFirmware::Config big;
  big.group_num = 20;
  Fixture g(big);
  CHECK(g.slots->slot_count() == 16);
}

// 10.4 and 10.5 steps 2..6: the words of a bind, then START with ENDPOINT_CONFIG.
void test_bind_and_start() {
  Fixture f;
  f.pages[0]->w64(0x1000, 0x340);   // the firmware's extract of queue 0
  f.pages[0]->w64(0x0000, 0x380);   // insert: one job not consumed yet
  f.pages[1]->w64(0x1000, 0x100);
  f.pages[1]->w64(0x0000, 0x100);   // empty
  const QueueBinding queues[] = {f.queue(0, 0), f.queue(2, 1)};
  uint32_t work = 0;
  CHECK(f.slots->bind(1, Fixture::group(9, 5), ArrayView<const QueueBinding>(queues, 2), &work) == Status::Ok);
  CHECK(work == 1u << 0 && f.slots->state(1) == CsgState::Bound && f.slots->queue_mask(1) == 0b101);
  // The ring pointer page: the host's extract copy = the firmware's.
  CHECK(f.pages[0]->r64(0x0008) == 0x340 && f.pages[1]->r64(0x0008) == 0x100);
  // CS 0 of CSG 1.
  CHECK(f.fw.r64(f.fw.cs_in(1, 0) + 0x10) == 0x1'0000'0000ull && f.cs_in(1, 0, 0x18) == 0x8000);
  CHECK(f.fw.r64(f.fw.cs_in(1, 0) + 0x30) == 0x0500'0000 && f.fw.r64(f.fw.cs_in(1, 0) + 0x38) == 0x0500'1000);
  CHECK(f.cs_in(1, 0, 0x04) == (0u | 2u << 8) && f.cs_in(1, 0, 0x0C) == 0xFFFFFFFFu);
  CHECK(f.cs_in(1, 0, 0x00) == (1u | 1u << 8 | 1u << 10));   // START | IDLE_SYNC_WAIT | IDLE_EMPTY
  CHECK(f.cs_in(1, 2, 0x04) == (2u | 2u << 8) && f.fw.r64(f.fw.cs_in(1, 2) + 0x30) == 0x0500'2000);
  CHECK(f.cs_in(1, 1, 0x00) == 0 && f.cs_in(1, 1, 0x18) == 0);   // (not a queue of the group)
  // CSG 1.
  CHECK(f.fw.r64(f.fw.csg_in(1) + 0x20) == 0x50005 && f.fw.r64(f.fw.csg_in(1) + 0x28) == 0x50004 && f.csg_in(1, 0x30) == 1);
  CHECK(f.csg_in(1, 0x34) == (4u | 3u << 8 | 1u << 16 | 9u << 28) && f.csg_in(1, 0x38) == 0);
  CHECK(f.csg_in(1, 0x50) == 5 && f.fw.r64(f.fw.csg_in(1) + 0x40) == 0x0600'0000 && f.fw.r64(f.fw.csg_in(1) + 0x48) == 0x0601'0000);
  CHECK(f.csg_in(1, 0x04) == 0xFFFFFFFFu && f.csg_in(1, 0x08) == 0b101);   // doorbell_req toggled for queues 0 and 2
  CHECK(f.fw.doorbell0 == 0);   // (nothing rung by the bind)
  CHECK(f.slots->bind(1, Fixture::group(), ArrayView<const QueueBinding>(queues, 2), &work) == Status::Busy);

  CsgBatch batch;
  batch.request_state(1, kCsgStart);
  batch.request_events(1, 1u << 4);
  CsgBatchResult r;
  CHECK(f.slots->run(batch, &r) == Status::Ok && r.acked == 0b10 && r.timed_out == 0);
  CHECK(f.fw.doorbell0 == 1 && f.fw.groups[1].starts == 1 && f.fw.groups[1].endpoint_configs == 1 && f.fw.groups[1].cs_started == 0b101);
  CHECK(f.fw.groups[1].endpoint == (4u | 3u << 8 | 1u << 16 | 9u << 28));
  CHECK(f.slots->state(1) == CsgState::Active && f.slots->priority(1) == 9);
  CHECK(f.fw.take_irq() == 0b10);   // the ack change under ack_irq_mask
  CHECK(f.fw.violations.empty());
  // kick: doorbell slot + 1.
  CHECK(f.slots->kick(1) == Status::Ok && f.fw.kicks[2] == 1 && f.slots->kick(0) == Status::InvalidArgument);
  // set_priority rewrites [31:28] only; ENDPOINT_CONFIG makes the firmware see it and the unit read it back.
  CHECK(f.slots->set_priority(1, 4) == Status::Ok && f.csg_in(1, 0x34) == (4u | 3u << 8 | 1u << 16 | 4u << 28));
  CHECK(f.slots->set_priority(1, 16) == Status::InvalidArgument && f.slots->set_priority(2, 1) == Status::InvalidArgument);
  CsgBatch prio;
  prio.request_events(1, 1u << 4);
  CHECK(f.slots->run(prio, &r) == Status::Ok && f.slots->priority(1) == 4 && f.fw.groups[1].endpoint_configs == 2);
  CHECK(f.slots->unbind(1) == Status::Busy);
}

// endpoint_req2 from interface 4.0.0 on (10.2): the 64-bit form at 0x38, 0x34 untouched.
void test_endpoint_req2() {
  FakeMaliCsfCsgFirmware::Config c;
  c.version = 0x0400'0000;
  Fixture f(c);
  f.start(0, 12);
  CHECK(f.csg_in(0, 0x34) == 0 && f.csg_in(0, 0x38) == (4u | 3u << 8 | 1u << 16 | 12u << 28) && f.csg_in(0, 0x3C) == 0);
  CHECK(f.fw.groups[0].endpoint == f.csg_in(0, 0x38) && f.slots->priority(0) == 12);
  CHECK(f.slots->set_priority(0, 2) == Status::Ok && f.csg_in(0, 0x38) >> 28 == 2 && f.csg_in(0, 0x34) == 0);
}

// Every rule of bind() refuses without writing anything.
void test_bind_refusals() {
  Fixture f;
  const std::vector<uint8_t> before(f.fw.memory(), f.fw.memory() + f.fw.memory_bytes());
  uint32_t work = 7;
  auto refused = [&](uint32_t slot, const GroupBinding& g, std::vector<QueueBinding> queues) {
    const Status s = f.slots->bind(slot, g, ArrayView<const QueueBinding>(queues.data(), queues.size()), &work);
    return s == Status::InvalidArgument && work == 0 && f.slots->state(slot < 16 ? slot : 0) == CsgState::Free;
  };
  const QueueBinding good = f.queue(0, 0);
  CHECK(refused(8, Fixture::group(), {good}));                 // slot beyond slot_count()
  CHECK(refused(0, Fixture::group(16), {good}));               // priority
  CHECK(refused(0, Fixture::group(1, 0), {good}));             // AS 0 (the MCU's)
  CHECK(refused(0, Fixture::group(1, 16), {good}));
  GroupBinding g = Fixture::group();
  g.max_tiler = 16;
  CHECK(refused(0, g, {good}));
  g = Fixture::group();
  g.max_compute = 256;
  CHECK(refused(0, g, {good}));
  CHECK(refused(0, Fixture::group(), {}));                     // no queue
  QueueBinding q = good;
  q.cs = 8;
  CHECK(refused(0, Fixture::group(), {q}));                    // no such CS
  CHECK(refused(0, Fixture::group(), {good, f.queue(0, 1)}));  // CS 0 twice
  q = good;
  q.ringbuf_size = 0x3000;
  CHECK(refused(0, Fixture::group(), {q}));
  q.ringbuf_size = 32;
  CHECK(refused(0, Fixture::group(), {q}));
  q = good;
  q.priority = 16;
  CHECK(refused(0, Fixture::group(), {q}));
  q = good;
  q.pointers_va = 0x0500'0800;
  CHECK(refused(0, Fixture::group(), {q}));
  q.pointers_va = 0;
  CHECK(refused(0, Fixture::group(), {q}));
  q = good;
  q.pointers = nullptr;
  CHECK(refused(0, Fixture::group(), {q}));
  // A pointer page whose insert is below the firmware's extract.
  f.pages[0]->w64(0x1000, 0x200);
  f.pages[0]->w64(0x0000, 0x100);
  CHECK(refused(0, Fixture::group(), {good}));
  CHECK(memcmp(before.data(), f.fw.memory(), before.size()) == 0);
  // A batch on a free slot, or beyond slot_count(), is refused before anything is written.
  CsgBatch batch;
  batch.request_state(0, kCsgStart);
  CsgBatchResult r;
  CHECK(f.slots->run(batch, &r) == Status::InvalidArgument && f.fw.doorbell0 == 0);
  CHECK(memcmp(before.data(), f.fw.memory(), before.size()) == 0);
  SuspendResult sr;
  CHECK(f.slots->suspend(1, {}, &sr) == Status::InvalidArgument);
  uint32_t lost = 0;
  CHECK(f.slots->terminate(1, &lost) == Status::InvalidArgument);
}

Status count_flush(void* context) {
  ++*static_cast<int*>(context);
  return Status::Ok;
}
Status failing_flush(void* context) {
  ++*static_cast<int*>(context);
  return Status::Timeout;
}

// 10.5 suspend: SUSPEND acked, every CS of the group gets STATE = STOP, each queue's wait state read; the flush once; unbind; RESUME.
void test_suspend_resume() {
  Fixture f;
  f.start(0);
  f.start(1, 14);
  // Queue 0 of slot 0: idle (unblocked, ring empty, no scoreboard). Queue 2: blocked on a 64-bit GT sync wait.
  f.pages[0]->w64(0x0000, 0x400);
  f.pages[0]->w64(0x1000, 0x400);
  f.fw.set_cs_status(0, 0, 0, 0);
  f.fw.set_cs_status(0, 2, 3, 0, 1u << 31 | 1u << 30 | 1u << 24 | 0x3, 0x7000'0040, 0x0000'0002'0000'0010ull);
  // Slot 1 queue 0: unblocked but its ring is not empty; queue 2: a 32-bit LE wait (the high word must be ignored).
  f.pages[2]->w64(0x0000, 0x440);
  f.pages[2]->w64(0x1000, 0x400);
  f.fw.set_cs_status(1, 0, 0, 0);
  f.fw.set_cs_status(1, 2, 3, 1, 1u << 31 | 0u << 24, 0x7000'0080, 0xFFFF'FFFF'0000'0009ull);
  int flushes = 0;
  SuspendResult r;
  CHECK(f.slots->suspend(0b11, {&count_flush, &flushes}, &r) == Status::Ok);
  CHECK(r.suspended == 0b11 && r.terminated == 0 && r.timed_out == 0 && r.lost == 0 && !r.flush_failed && flushes == 1);
  CHECK(f.slots->state(0) == CsgState::Suspended && f.slots->state(1) == CsgState::Suspended);
  CHECK(f.fw.groups[0].suspends == 1 && f.fw.groups[1].suspends == 1 && f.fw.doorbell0 == 3);   // two starts, one batch for both suspends
  CHECK((f.cs_in(0, 0, 0) & 7) == 0 && (f.cs_in(0, 2, 0) & 7) == 0 && (f.cs_in(1, 0, 0) & 7) == 0 && (f.cs_in(1, 2, 0) & 7) == 0);
  const CsWait& a = f.slots->wait(0, 0);
  CHECK(a.known && a.idle && !a.sync_wait);
  const CsWait& b = f.slots->wait(0, 2);
  CHECK(b.known && !b.idle && b.sync_wait && b.sync64 && b.condition == kSyncGt && b.sync_ptr == 0x7000'0040 && b.reference == 0x2'0000'0010ull);
  const CsWait& c = f.slots->wait(1, 0);
  CHECK(c.known && !c.idle && !c.sync_wait);
  const CsWait& d = f.slots->wait(1, 2);
  CHECK(d.sync_wait && !d.sync64 && d.condition == kSyncLe && d.reference == 9);
  CHECK(!f.slots->wait(0, 1).known);
  // Unbind, then RESUME on another slot.
  CHECK(f.slots->unbind(0) == Status::Ok && f.slots->state(0) == CsgState::Free && f.slots->queue_mask(0) == 0);
  const QueueBinding queues[] = {f.queue(0, 0), f.queue(2, 1)};
  uint32_t work = 0;
  CHECK(f.slots->bind(1, Fixture::group(), ArrayView<const QueueBinding>(queues, 2), &work) == Status::Busy);   // (slot 1 still bound)
  CHECK(f.slots->unbind(1) == Status::Ok);
  CHECK(f.slots->bind(1, Fixture::group(), ArrayView<const QueueBinding>(queues, 2), &work) == Status::Ok);
  CsgBatch batch;
  batch.request_state(1, kCsgResume);
  batch.request_events(1, 1u << 4);
  CsgBatchResult br;
  CHECK(f.slots->run(batch, &br) == Status::Ok && f.slots->state(1) == CsgState::Active && f.fw.groups[1].resumes == 1);
  CHECK(!f.slots->wait(1, 2).known);   // (forgotten by the bind)
  CHECK(f.fw.violations.empty());
}

// Suspend fallbacks: a slot that ignores SUSPEND is terminated (timed out); one that ignores both is lost; the batch shares one 100 ms budget.
void test_suspend_timeouts() {
  Fixture f;
  f.start(0);
  f.start(1, 14);
  f.start(2, 13);
  f.fw.ignore_state[1] = 2;    // slot 1 never suspends, but terminates
  f.fw.ignore_csg[2] = true;   // slot 2 answers nothing
  int flushes = 0;
  SuspendResult r;
  const uint64_t before = f.time.now_us();
  CHECK(f.slots->suspend(0b111, {&count_flush, &flushes}, &r) == Status::Timeout);
  const uint64_t waited = f.time.now_us() - before;
  CHECK(r.suspended == 0b001 && r.timed_out == 0b110 && r.lost == 0b100 && r.terminated == 0b110 && flushes == 1);
  CHECK(waited >= 2 * kAckTimeoutUs && waited < 2 * kAckTimeoutUs + 5'000);   // two batches, one budget each (not one per slot)
  CHECK(f.slots->state(1) == CsgState::Terminated && f.slots->state(2) == CsgState::Terminated && f.fw.groups[1].terminates == 1);
  CHECK((f.cs_in(1, 0, 0) & 7) == 0 && (f.cs_in(2, 0, 0) & 7) == 0 && (f.cs_in(2, 2, 0) & 7) == 0);   // STOP written for the lost one too
  CHECK(f.slots->unbind(2) == Status::Ok && f.slots->unbind(1) == Status::Ok);

  // A failing flush: the suspended groups cannot resume.
  Fixture g;
  g.start(0);
  flushes = 0;
  CHECK(g.slots->suspend(0b1, {&failing_flush, &flushes}, &r) == Status::Timeout);
  CHECK(r.flush_failed && r.suspended == 0 && r.terminated == 1 && flushes == 1 && g.slots->state(0) == CsgState::Terminated);
  // No flush when nothing suspended.
  Fixture h;
  h.start(0);
  h.fw.ignore_csg[0] = true;
  flushes = 0;
  CHECK(h.slots->suspend(0b1, {&count_flush, &flushes}, &r) == Status::Timeout && flushes == 0 && r.lost == 1);
}

void test_terminate_and_status() {
  Fixture f;
  f.start(0);
  f.start(3, 10);
  f.fw.set_group_idle(3, true);
  f.fw.set_cs_status(3, 0, 1, 0x3);   // scoreboard wait: not idle
  CsgBatch status;
  status.request_events(3, 1u << 5);
  status.request_events(0, 1u << 5);
  CsgBatchResult r;
  CHECK(f.slots->run(status, &r) == Status::Ok && r.acked == 0b1001 && f.fw.groups[3].status_updates == 1);
  CHECK(f.slots->idle(3) && !f.slots->idle(0) && f.slots->wait(3, 0).known && !f.slots->wait(3, 0).idle);
  const CsStatus st = f.slots->read_cs_status(3, 0);
  CHECK(st.blocked_reason == 1 && st.scoreboards == 3);
  uint32_t lost = 9;
  f.fw.ignore_csg[3] = true;
  CHECK(f.slots->terminate(0b1001, &lost) == Status::Timeout && lost == 0b1000);
  CHECK(f.slots->state(0) == CsgState::Terminated && f.slots->state(3) == CsgState::Terminated && f.fw.groups[0].terminates == 1);
  CHECK((f.cs_in(0, 0, 0) & 7) == 0 && (f.cs_in(3, 2, 0) & 7) == 0);
  // The failed-job sync object (10.5 terminate).
  uint8_t sync[16] = {};
  CHECK(fail_sync_object(ByteView(sync, 16), true, 0x1234'5678'9ABCull));
  SyncObject so;
  CHECK(read_sync_object(ConstByteView(sync, 16), true, &so) && so.seqno == 0x1234'5678'9ABCull && so.status == 0xFFFFFFFFu);
  uint8_t narrow[8] = {};
  CHECK(fail_sync_object(ByteView(narrow, 8), false, 0x1'0000'0007ull));
  CHECK(read_sync_object(ConstByteView(narrow, 8), false, &so) && so.seqno == 7 && so.status == 0xFFFFFFFFu);
  CHECK(!fail_sync_object(ByteView(narrow, 8), true, 1) && !fail_sync_object(ByteView(narrow, 7), false, 1));
  // After a reset every slot is forgotten.
  f.slots->reset_all();
  CHECK(f.slots->state(0) == CsgState::Free && f.slots->state(3) == CsgState::Free);
}

// An interface that reads all-ones (the GPU lost power): NotResponding.
void test_not_responding() {
  Fixture f;
  const QueueBinding queues[] = {f.queue(0, 0)};
  uint32_t work = 0;
  CHECK(f.slots->bind(0, Fixture::group(), ArrayView<const QueueBinding>(queues, 1), &work) == Status::Ok);
  f.window.dead = true;
  CsgBatch batch;
  batch.request_state(0, kCsgStart);
  CsgBatchResult r;
  const uint64_t before = f.time.now_us();
  CHECK(f.slots->run(batch, &r) == Status::NotResponding && r.timed_out == 1 && r.acked == 0);
  CHECK(f.time.now_us() - before < 1'000);   // (at once, not after the 100 ms)
  CHECK(f.slots->state(0) == CsgState::Bound);
}

// 10.7: every event, its acknowledgement and its doorbells.
void test_events() {
  FakeMaliCsfCsgFirmware::Config c;
  c.response_delay_us = 0;   // (the firmware answers each doorbell at once, so successive toggles are seen one by one)
  Fixture f(c);
  f.start(0);
  f.start(1, 14);
  (void)f.fw.take_irq();
  const uint32_t db0 = f.fw.doorbell0;
  const uint32_t glb_db = f.fw.r32(FakeMaliCsfCsgFirmware::kGlbIn + 0x08);
  Recorder sink;

  // Global IDLE: acknowledged (req bit = ack bit), a tick asked for; no doorbell.
  f.fw.raise_global_idle();
  f.slots->handle_job_irq(f.fw.take_irq(), sink);
  CHECK(sink.events == std::vector<std::string>{"global idle"});
  CHECK(((f.fw.r32(FakeMaliCsfCsgFirmware::kGlbIn) ^ f.fw.r32(FakeMaliCsfCsgFirmware::kGlbOut)) & (1u << 26)) == 0 && f.fw.doorbell0 == db0);
  sink.events.clear();

  // CSG 1: IDLE, SYNC_UPDATE and PROGRESS_TIMER_EVENT at once.
  f.fw.set_progress_state(1, 2);
  f.fw.raise_csg_event(1, 1u << 28 | 1u << 29 | 1u << 31);
  f.slots->handle_job_irq(f.fw.take_irq(), sink);
  CHECK(sink.events == (std::vector<std::string>{"idle 1", "progress 1 2", "sync 1"}));
  CHECK(((f.csg_in(1, 0) ^ f.fw.r32(f.fw.csg_out(1))) & 0xB0000000u) == 0 && f.slots->idle(1));
  CHECK(f.fw.doorbell0 == db0 + 1 && ((f.fw.r32(FakeMaliCsfCsgFirmware::kGlbIn + 0x08) ^ glb_db) == 0b10));
  sink.events.clear();

  // CS events on CSG 0: FATAL (CS_UNRECOVERABLE) on CS 0, FAULT on CS 2, then TILER_OOM and PROTM_PENDING on CS 2.
  const uint32_t csg_db = f.csg_in(0, 0x08);
  f.fw.raise_cs_event(0, 0, 1u << 30, 0x41 | 0x123456u << 8, 0xDEAD'0000);
  f.fw.raise_cs_event(0, 2, 1u << 31, 0x48, 0x8000'1000);
  f.slots->handle_job_irq(f.fw.take_irq(), sink);
  CHECK(sink.events == (std::vector<std::string>{"fatal 0/0 41 123456 dead0000 1", "fault 0/2 48 80001000"}));
  CHECK(f.csg_in(0, 0x0C) == f.fw.r32(f.fw.csg_out(0) + 0x0C));                       // cs_irq_ack = cs_irq_req
  CHECK(((f.cs_in(0, 0, 0) ^ f.fw.r32(f.fw.cs_out(0, 0))) & 0xC0000000u) == 0);         // FATAL acknowledged
  CHECK(((f.cs_in(0, 2, 0) ^ f.fw.r32(f.fw.cs_out(0, 2))) & 0xC0000000u) == 0);         // FAULT acknowledged
  CHECK((f.csg_in(0, 0x08) ^ csg_db) == 0b100);                                         // only the FAULT queue gets a CS doorbell
  sink.events.clear();
  f.fw.raise_cs_event(0, 2, 1u << 26 | 1u << 27);
  f.slots->handle_job_irq(f.fw.take_irq(), sink);
  CHECK(sink.events == (std::vector<std::string>{"oom 0/2", "protm 0/2"}));
  CHECK(((f.cs_in(0, 2, 0) ^ f.fw.r32(f.fw.cs_out(0, 2))) & (3u << 26)) == (3u << 26));   // neither is acknowledged here
  CHECK((f.csg_in(0, 0x08) ^ csg_db) == 0);                                              // the OOM queue toggled again
  sink.events.clear();
  // The same IRQ bit again with nothing new: nothing reported.
  const uint32_t db_before = f.fw.doorbell0;
  f.slots->handle_job_irq(1u, sink);
  CHECK(sink.events.empty() && f.fw.doorbell0 == db_before);

  // The OOM answer (10.10 steps 4, 5).
  CHECK(f.slots->answer_tiler_oom(0, 0, 0x4000'0020) == Status::NotFound);   // (no OOM pending on CS 0)
  CHECK(f.slots->answer_tiler_oom(0, 1, 0x4000'0020) == Status::InvalidArgument);
  CHECK(f.slots->answer_tiler_oom(0, 2, 0x0000'0040'1234'5000ull | 0x20) == Status::Ok);
  CHECK(f.fw.r64(f.fw.cs_in(0, 2) + 0x20) == 0x0000'0040'1234'5020ull && f.fw.r64(f.fw.cs_in(0, 2) + 0x28) == 0x0000'0040'1234'5020ull);
  CHECK(((f.cs_in(0, 2, 0) ^ f.fw.r32(f.fw.cs_out(0, 2))) & (1u << 26)) == 0);
  CHECK(((f.cs_in(0, 2, 0) ^ f.fw.r32(f.fw.cs_out(0, 2))) & (1u << 27)) == (1u << 27));   // PROTM_PENDING still not acknowledged
  CHECK((f.csg_in(0, 0x08) ^ csg_db) == 0b100 && f.fw.doorbell0 == db_before + 1);
  CHECK(f.slots->answer_tiler_oom(0, 2, 0) == Status::NotFound);

  // Events of a free slot and of a CSG that does not exist: acknowledged / counted, never reported.
  f.fw.raise_csg_event(5, 1u << 29);
  f.fw.raise_cs_event(5, 1, 1u << 31, 0x40, 0);
  f.slots->handle_job_irq(f.fw.take_irq() | 1u << 20, sink);
  CHECK(sink.events.empty() && f.slots->spurious_events() == 3);
  CHECK(((f.fw.r32(f.fw.csg_in(5)) ^ f.fw.r32(f.fw.csg_out(5))) & (1u << 29)) == 0);
  CHECK(((f.fw.r32(f.fw.cs_in(5, 1)) ^ f.fw.r32(f.fw.cs_out(5, 1))) & (1u << 31)) == 0);
  CHECK(f.fw.violations.empty());
}

}  // namespace

int main() {
  test_counts();
  test_bind_and_start();
  test_endpoint_req2();
  test_bind_refusals();
  test_suspend_resume();
  test_suspend_timeouts();
  test_terminate_and_status();
  test_not_responding();
  test_events();
  if (g_failed) {
    printf("MaliCsfCsgTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfCsgTest: all passed\n");
  return 0;
}
