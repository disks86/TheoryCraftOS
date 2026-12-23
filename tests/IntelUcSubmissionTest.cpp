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

// GuC submission (GuCHuC/IntelUcSubmission, docs/Hardware/Intel/GuCHuC.md 10) over the CT channel to the GuC CT model. A small submission model
// in this file answers mode changes, deregistrations and group syncs the way 10.3 and 10.8 describe (or holds them back), and the test checks
// the exact dwords of every message against the document's tables: registration (single, multi-LRC, multi-queue, v69 descriptors), policies
// (KLVs and the v69 single actions), the context state machine and its completions, the parallel work queue (items, no-op wrap, space wait,
// GuC-side errors), the context group page, the events of 10.7, the 5 s and 1 s limits, GT reset recovery, the id allocator, failure paths,
// and several threads driving their own contexts at once.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSubmission.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

struct HeapAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

struct Listener final : IUcSubmissionListener, IUcCtListener {
  UcSubmission* submission = nullptr;
  std::mutex mutex;
  std::vector<std::pair<UcGucContext*, bool>> mode_done;
  std::vector<UcGucContext*> deregistered, synced;
  std::vector<std::pair<UcGucContext*, UcBanReason>> banned;
  std::vector<uint32_t> unattributed;
  struct Reset {
    UcGtResetReason reason;
    uint32_t a, b, c;
  };
  std::vector<Reset> resets;
  std::vector<uint16_t> unhandled;

  void on_mode_done(UcGucContext& c, bool enabled) override {
    std::lock_guard<std::mutex> g(mutex);
    mode_done.push_back({&c, enabled});
  }
  void on_deregistered(UcGucContext& c) override {
    std::lock_guard<std::mutex> g(mutex);
    deregistered.push_back(&c);
  }
  void on_banned(UcGucContext& c, UcBanReason r) override {
    std::lock_guard<std::mutex> g(mutex);
    banned.push_back({&c, r});
  }
  void on_unattributed_cat_error(uint32_t type) override {
    std::lock_guard<std::mutex> g(mutex);
    unattributed.push_back(type);
  }
  void on_gt_reset(UcGtResetReason r, uint32_t a, uint32_t b, uint32_t c) override {
    std::lock_guard<std::mutex> g(mutex);
    resets.push_back({r, a, b, c});
  }
  void on_group_synced(UcGucContext& c) override {
    std::lock_guard<std::mutex> g(mutex);
    synced.push_back(&c);
  }
  // CT events go to the submission; anything it does not handle is recorded.
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (!submission->handle_event(action, data0, payload)) {
      std::lock_guard<std::mutex> g(mutex);
      unhandled.push_back(action);
    }
  }
  void on_fast_request_failed(uint16_t, uint16_t action, uint16_t error, uint16_t) override { submission->fast_request_failed(action, error); }
  void on_broken(UcCtBreak) override {}
};

// The GuC's submission side: registered ids, enabled ids, what each message did. Replies to mode changes, deregistration and group syncs
// unless held back.
struct Model {
  std::mutex mutex;
  std::set<uint32_t> registered, enabled;
  std::vector<Dwords> messages;   // every H2G message, HXG header first
  bool v69 = false;
  bool hold_mode_done = false, hold_dereg = false, hold_sync = false;
  std::vector<std::string> errors;
  // Parallel: the work queue head follows the tail at every SCHED_CONTEXT, unless frozen.
  uint8_t* wq_desc = nullptr;
  uint32_t wq_head_offset = 0, wq_tail_offset = 4;
  bool freeze_head = false;

  std::vector<Message> handle(const Message& m) {
    std::lock_guard<std::mutex> g(mutex);
    messages.push_back(m.hxg);
    const uint32_t action = m.hxg[0] & 0xFFFF;
    if ((m.hxg[0] >> 28) != 2) errors.push_back("not a fast request");
    std::vector<Message> out;
    switch (action) {
      case 0x4502:
      case 0x4601:
      case 0x4602: {
        const uint32_t id = v69 ? m.hxg[1] : m.hxg[2];   // v70 messages start with the flags
        if (registered.count(id)) errors.push_back("registered twice");
        registered.insert(id);
        if (action == 0x4602 && !hold_sync) out.push_back(FakeIntelUcCtGuc::event(0x4604, {id}));
        break;
      }
      case 0x1001: {
        const uint32_t id = m.hxg[1], on = m.hxg[2];
        if (!registered.count(id)) errors.push_back("mode set for an unregistered context");
        if (on) enabled.insert(id); else enabled.erase(id);
        if (!hold_mode_done) out.push_back(FakeIntelUcCtGuc::event(0x1002, {id, on}));
        break;
      }
      case 0x1000:
        if (!enabled.count(m.hxg[1])) errors.push_back("SCHED_CONTEXT for a disabled context");
        if (wq_desc && !freeze_head) {
          uint32_t tail;
          __builtin_memcpy(&tail, wq_desc + wq_tail_offset, 4);
          __builtin_memcpy(wq_desc + wq_head_offset, &tail, 4);
        }
        break;
      case 0x4503:
        if (enabled.count(m.hxg[1])) errors.push_back("deregister while enabled");
        registered.erase(m.hxg[1]);
        if (!hold_dereg) out.push_back(FakeIntelUcCtGuc::event(0x4600, {m.hxg[1]}));
        break;
      case 0x4603:
        if (!hold_sync) out.push_back(FakeIntelUcCtGuc::event(0x4604, {m.hxg[1]}));
        break;
      default: break;
    }
    return out;
  }
  std::vector<Dwords> take() {
    std::lock_guard<std::mutex> g(mutex);
    std::vector<Dwords> out;
    out.swap(messages);
    return out;
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc ct_model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  HeapAllocator allocator;
  Listener listener;
  Model model;
  UcSubmission submission;
  explicit Rig(UcVersion version = UcVersion{1, 20, 0, 0}, bool enable_ct = true)
      : guc(time), ct_model(guc, ggtt), p(make_platform()), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop),
        submission(allocator, ct, time, version, false) {
    ct_model.on_message = [this](const Message& m) { return model.handle(m); };
    model.v69 = version.major == 0;
    listener.submission = &submission;
    ct.set_listener(&listener);
    submission.set_listener(&listener);
    if (enable_ct) CHECK(ct.enable() == UcCtStatus::Ok);
  }
  static UcPlatform make_platform() {
    UcPlatform p;
    p.platform = UcPlatformId::LunarLake;
    p.graphics_ip = 2004;
    p.media_ip = 2000;
    return p;
  }
  // GGTT memory for scratch areas and group pages.
  struct Block {
    ByteView cpu;
    uint64_t ggtt;
  };
  Block block(uint64_t bytes) {
    UcGgttBlock b;
    CHECK(ggtt.allocate(bytes, UcMemoryPlace::System, &b));
    return Block{b.cpu, b.ggtt};
  }
};

uint32_t load(ByteView bytes, uint32_t offset) {
  uint32_t v;
  __builtin_memcpy(&v, bytes.data() + offset, 4);
  return v;
}
void store(ByteView bytes, uint32_t offset, uint32_t v) { __builtin_memcpy(bytes.data() + offset, &v, 4); }

UcGucContext single(uint8_t cls = 0, uint32_t mask = 1, uint64_t descriptor = 0x0000000112345000ull) {
  UcGucContext c;
  c.guc_class = cls;
  c.submit_mask = mask;
  c.descriptor = descriptor;
  c.policies.quantum_us = 5000;
  c.policies.preempt_timeout_us = 640000;
  c.policies.priority = UcPriority::High;
  c.policies.slpc_flags = kUcSlpcComputeContext;
  return c;
}

void test_id_allocator() {
  UcGucIdAllocator ids;
  CHECK(!ids.init(0, 0) && !ids.init(65535, 1) && !ids.init(65000, 600));
  CHECK(ids.init());
  CHECK(ids.capacity() == 65535);
  uint32_t first = 99;
  CHECK(ids.reserve(1, &first) && first == 0);
  CHECK(ids.reserve(62, &first) && first == 1);
  CHECK(ids.reserve(4, &first) && first == 63);   // across the first word boundary
  CHECK(ids.release(10, 3));
  CHECK(!ids.release(10, 1));                    // already free
  CHECK(ids.reserve(4, &first) && first == 67);  // the hole of 3 is too small
  CHECK(ids.reserve(3, &first) && first == 10);  // first fit
  CHECK(!ids.release(65530, 10) && !ids.release(0, 0));
  CHECK(ids.used() == 1 + 62 + 4 + 4);
  // A VF's range.
  CHECK(ids.init(1000, 100));
  CHECK(ids.reserve(100, &first) && first == 1000);
  CHECK(!ids.reserve(1, &first));
  CHECK(!ids.release(999, 1) && ids.release(1050, 50) && ids.reserve(50, &first) && first == 1050);
  // The whole space, then nothing.
  CHECK(ids.init());
  CHECK(ids.reserve(65535, &first) && first == 0 && !ids.reserve(1, &first) && !ids.reserve(65536, &first));
  CHECK(ids.release(65534, 1) && ids.reserve(1, &first) && first == 65534);
}

void test_single_lifecycle() {
  Rig rig;
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  UcGucContext c = single(4, 0x3, 0x00000002ABCDE000ull);
  CHECK(rig.submission.register_context(c) == UcSubmitStatus::Ok);
  CHECK(c.guc_id() == 0 && c.state() == kUcCtxRegistered);
  std::vector<Dwords> got = rig.model.take();
  CHECK(got.size() == 2);
  CHECK(got[0] == Dwords({0x20004502, 1, 0, 4, 3, 0, 0, 0, 0, 0, 0xABCDE000, 2}));
  CHECK(got[1] == Dwords({0x2000100B, 0, 0x20030001, 1, 0x20010001, 5000, 0x20020001, 640000, 0x20050001, 1u << 28}));
  CHECK(rig.submission.find(0) == &c && rig.submission.contexts() == 1);

  // First submission enables; while the enable is pending, later submissions only wake the GuC.
  CHECK(rig.submission.schedule(c) == UcSubmitStatus::Ok);
  CHECK(c.state() == (kUcCtxRegistered | kUcCtxPendingEnable));
  CHECK(rig.submission.enable(c) == UcSubmitStatus::WrongState);
  CHECK(rig.submission.deregister(c) == UcSubmitStatus::WrongState);
  CHECK(rig.submission.schedule(c) == UcSubmitStatus::Ok);
  got = rig.model.take();
  CHECK(got.size() == 2 && got[0] == Dwords({0x20001001, 0, 1}) && got[1] == Dwords({0x20001000, 0}));
  CHECK(rig.ct.credits_available() == rig.ct.credits_total() - 4);   // 4 dwords held for MODE_DONE
  rig.ct.receive();
  CHECK(c.state() == (kUcCtxRegistered | kUcCtxEnabled));
  CHECK(rig.listener.mode_done.size() == 1 && rig.listener.mode_done[0].first == &c && rig.listener.mode_done[0].second);
  CHECK(rig.ct.credits_available() == rig.ct.credits_total());

  // A policy change, then a forced disable: 1 us timeout first.
  c.policies.preempt_to_idle = true;
  CHECK(rig.submission.update_policies(c, kUcPolicyPreemptToIdle) == UcSubmitStatus::Ok);
  CHECK(rig.submission.disable(c, true) == UcSubmitStatus::Ok);
  got = rig.model.take();
  CHECK(got.size() == 3 && got[0] == Dwords({0x2000100B, 0, 0x20040001, 1}) && got[1] == Dwords({0x2000100B, 0, 0x20020001, 1}) &&
        got[2] == Dwords({0x20001001, 0, 0}));
  CHECK(c.policies.preempt_timeout_us == 640000);
  CHECK(rig.submission.deregister(c) == UcSubmitStatus::WrongState);   // disable pending
  CHECK(rig.submission.schedule(c) == UcSubmitStatus::WrongState);
  rig.ct.receive();
  CHECK(c.state() == kUcCtxRegistered && rig.listener.mode_done.size() == 2 && !rig.listener.mode_done[1].second);
  CHECK(rig.submission.disable(c, false) == UcSubmitStatus::WrongState);   // already disabled

  CHECK(rig.submission.deregister(c) == UcSubmitStatus::Ok);
  CHECK(rig.model.take() == std::vector<Dwords>({Dwords({0x20004503, 0})}));
  CHECK(rig.submission.deregister(c) == UcSubmitStatus::WrongState);
  CHECK(rig.submission.find(0) == &c);   // until the done event
  rig.ct.receive();
  CHECK(rig.listener.deregistered.size() == 1 && c.state() == 0 && c.guc_id() == kUcGucIdInvalid && rig.submission.contexts() == 0);
  // The id is free again.
  UcGucContext d = single();
  CHECK(rig.submission.register_context(d) == UcSubmitStatus::Ok && d.guc_id() == 0);
  CHECK(rig.submission.counters().registered == 2 && rig.submission.counters().deregistered == 1);
  CHECK(rig.model.errors.empty() && rig.ct_model.violations().empty() && rig.listener.resets.empty());
}

void test_parallel() {
  Rig rig;
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  CHECK(rig.submission.work_queue_layout() == UcWqLayout::Xe);
  // Take id 0 so that the parallel context gets 1..3.
  UcGucContext first = single();
  CHECK(rig.submission.register_context(first) == UcSubmitStatus::Ok);
  rig.model.take();
  Rig::Block scratch = rig.block(4096);
  for (uint32_t i = 0; i < 1024; i += 4) store(scratch.cpu, i, 0xCCCCCCCC);   // the front must be zeroed at registration
  UcWorkQueue wq;
  CHECK(!wq.attach(scratch.cpu.first(1024), scratch.ggtt, UcWqLayout::Xe));
  CHECK(!wq.attach(scratch.cpu, scratch.ggtt + 4, UcWqLayout::Xe));
  CHECK(wq.attach(scratch.cpu, scratch.ggtt, UcWqLayout::Xe));
  UcGucContext c = single(1, 0x3, 0x0000000000AB0000ull);
  c.kind = UcContextKind::Parallel;
  c.width = 3;
  c.child_descriptors[0] = 0x0000000100CD0000ull;
  c.child_descriptors[1] = 0x0000000000EF0000ull;
  c.work_queue = &wq;
  CHECK(rig.submission.register_context(c) == UcSubmitStatus::Ok);
  CHECK(c.guc_id() == 1);
  std::vector<Dwords> got = rig.model.take();
  CHECK(got.size() == 2 && got[0] == Dwords({0x20004601, 1, 1, 1, 3, static_cast<uint32_t>(scratch.ggtt), 0, static_cast<uint32_t>(scratch.ggtt + 1024),
                                             0, 1024, 3, 0xAB0000, 0, 0xCD0000, 1, 0xEF0000, 0}));
  CHECK(load(scratch.cpu, 12) == 1 && load(scratch.cpu, 0) == 0 && load(scratch.cpu, 4) == 0 && load(scratch.cpu, 128) == 0 &&
        load(scratch.cpu, 1020) == 0);
  // Ids 1..3 are taken: the next single context gets 4.
  UcGucContext after = single();
  CHECK(rig.submission.register_context(after) == UcSubmitStatus::Ok && after.guc_id() == 4);
  rig.model.take();

  rig.model.wq_desc = scratch.cpu.data();
  const uint32_t tails[3] = {5, 6, 0x7FF};
  CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 3)) == UcSubmitStatus::Ok);
  CHECK(load(scratch.cpu, 1024) == 0x00050005 && load(scratch.cpu, 1028) == 0xAB0000 && load(scratch.cpu, 1032) == (1u | 5u << 18) &&
        load(scratch.cpu, 1036) == 0 && load(scratch.cpu, 1040) == 6 && load(scratch.cpu, 1044) == 0x7FF);
  CHECK(load(scratch.cpu, 4) == 24);
  got = rig.model.take();
  CHECK(got.size() == 2 && got[0] == Dwords({0x20001001, 1, 1}) && got[1] == Dwords({0x20001000, 1}));   // enable, then SCHED_CONTEXT
  rig.ct.receive();
  // Fill to the wrap: 41 more items reach 1008; the next one does not fit in the 16 bytes left: a no-op of 3 dwords first.
  for (int i = 0; i < 41; ++i) CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 3)) == UcSubmitStatus::Ok);
  CHECK(wq.tail() == 1008);
  CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 3)) == UcSubmitStatus::Ok);
  CHECK(load(scratch.cpu, 1024 + 1008) == (4u | 3u << 16));
  CHECK(load(scratch.cpu, 1024) == 0x00050005 && wq.tail() == 24 && load(scratch.cpu, 4) == 24);
  CHECK(rig.submission.counters().wq_items == 43);
  // Bad items.
  const uint32_t too_big[3] = {0x800, 0, 0};
  CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(too_big, 3)) == UcSubmitStatus::BadArgument);
  CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 2)) == UcSubmitStatus::BadArgument);
  CHECK(rig.submission.submit_parallel(first, ArrayView<const uint32_t>(tails, 1)) == UcSubmitStatus::BadArgument);
  // The GuC stops consuming: the queue fills, then 2 s pass and the GT must be reset.
  rig.model.freeze_head = true;
  UcSubmitStatus last = UcSubmitStatus::Ok;
  int sent = 0;
  for (; sent < 100 && last == UcSubmitStatus::Ok; ++sent) last = rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 3));
  // 41 items fit before the wrap; the 42nd needs a 16-byte no-op and then 24 bytes where only 23 are left.
  CHECK(last == UcSubmitStatus::QueueTimeout && sent == 42);
  CHECK(rig.listener.resets.size() == 1 && rig.listener.resets[0].reason == UcGtResetReason::WorkQueueTimeout && rig.listener.resets[0].a == 1);
  // The GuC reports a command error in the queue.
  rig.model.freeze_head = false;
  store(scratch.cpu, 0, load(scratch.cpu, 4));
  store(scratch.cpu, 12, kUcWqStatusCmdError);
  CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 3)) == UcSubmitStatus::QueueError);
  store(scratch.cpu, 12, kUcWqStatusActive);
  store(scratch.cpu, 0, 2);   // a head that is not dword aligned
  CHECK(rig.submission.submit_parallel(c, ArrayView<const uint32_t>(tails, 3)) == UcSubmitStatus::QueueError);
  CHECK(rig.model.errors.empty() && rig.ct_model.violations().empty());
}

void test_v69() {
  Rig rig(UcVersion{0, 10, 0, 0});
  CHECK(rig.submission.v69() && rig.submission.work_queue_layout() == UcWqLayout::V69);
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  const uint64_t pool = rig.submission.v69_pool_ggtt();
  CHECK(pool != 0);
  UcGucContext c = single(2, 0x5, 0x0000000000123000ull);
  c.policies.preempt_to_idle = true;
  CHECK(rig.submission.register_context(c) == UcSubmitStatus::Ok);
  std::vector<Dwords> got = rig.model.take();
  CHECK(got.size() == 1 && got[0] == Dwords({0x20004502, 0, static_cast<uint32_t>(pool)}));
  const uint8_t* d = rig.ggtt.at(pool, 128);
  CHECK(d != nullptr);
  if (d) {
    const ByteView desc(const_cast<uint8_t*>(d), 128);
    CHECK(load(desc, 0x00) == 0x123000 && load(desc, 0x04) == 0 && load(desc, 0x0C) == 5 && load(desc, 0x10) == 2 && load(desc, 0x14) == 1 &&
          load(desc, 0x18) == 0 && load(desc, 0x24) == 1 && load(desc, 0x28) == 5000 && load(desc, 0x2C) == 640000 && load(desc, 0x30) == 1 &&
          load(desc, 0x34) == 0 && load(desc, 0x7C) == 0);
  }
  // Policies are single actions; preempt-to-idle and the SLPC word have none.
  c.policies.priority = UcPriority::Low;
  CHECK(rig.submission.update_policies(c, kUcPolicyPriority | kUcPolicyQuantum) == UcSubmitStatus::Ok);
  got = rig.model.take();
  CHECK(got.size() == 2 && got[0] == Dwords({0x20001005, 0, 3}) && got[1] == Dwords({0x20001006, 0, 5000}));
  CHECK(rig.submission.update_policies(c, kUcPolicyPreemptToIdle) == UcSubmitStatus::NotSupported);
  CHECK(rig.submission.update_policies(c, kUcPolicySlpc) == UcSubmitStatus::NotSupported);
  CHECK(rig.submission.enable(c) == UcSubmitStatus::Ok);
  rig.ct.receive();
  CHECK(rig.submission.disable(c, true) == UcSubmitStatus::Ok);
  got = rig.model.take();
  CHECK(got.size() == 3 && got[1] == Dwords({0x20001007, 0, 1}) && got[2] == Dwords({0x20001001, 0, 0}));
  rig.ct.receive();

  // A parallel context of width 2: the process descriptor and both pool entries.
  Rig::Block scratch = rig.block(4096);
  UcWorkQueue wq;
  CHECK(wq.attach(scratch.cpu, scratch.ggtt, UcWqLayout::V69));
  UcGucContext p = single(0, 1, 0x0000000000AA0000ull);
  p.kind = UcContextKind::Parallel;
  p.width = 2;
  p.child_descriptors[0] = 0x0000000000BB0000ull;
  p.work_queue = &wq;
  CHECK(rig.submission.register_context(p) == UcSubmitStatus::Ok && p.guc_id() == 1);
  got = rig.model.take();
  CHECK(got.size() == 1 && got[0] == Dwords({0x20004601, 1, 2, static_cast<uint32_t>(pool + 128), static_cast<uint32_t>(pool + 256)}));
  CHECK(load(scratch.cpu, 0) == 1 && load(scratch.cpu, 24) == scratch.ggtt + 2048 && load(scratch.cpu, 28) == 0 && load(scratch.cpu, 32) == 2048 &&
        load(scratch.cpu, 36) == 1 && load(scratch.cpu, 44) == 1);
  const uint8_t* parent = rig.ggtt.at(pool + 128, 128);
  const uint8_t* child = rig.ggtt.at(pool + 256, 128);
  CHECK(parent && child);
  if (parent && child) {
    const ByteView pd(const_cast<uint8_t*>(parent), 128), cd(const_cast<uint8_t*>(child), 128);
    CHECK(load(pd, 0) == 0xAA0000 && load(pd, 0x18) == scratch.ggtt && load(pd, 0x1C) == scratch.ggtt + 2048 && load(pd, 0x20) == 2048);
    CHECK(load(cd, 0) == 0xBB0000 && load(cd, 0x18) == 0 && load(cd, 0x1C) == 0 && load(cd, 0x20) == 0 && load(cd, 0x24) == 1);
  }
  // A work item goes after the process descriptor's head/tail at 12/16.
  rig.model.wq_desc = scratch.cpu.data();
  rig.model.wq_head_offset = 12;
  rig.model.wq_tail_offset = 16;
  const uint32_t tails[2] = {3, 4};
  CHECK(rig.submission.submit_parallel(p, ArrayView<const uint32_t>(tails, 2)) == UcSubmitStatus::Ok);
  CHECK(load(scratch.cpu, 2048) == 0x00040005 && load(scratch.cpu, 2048 + 16) == 4 && load(scratch.cpu, 16) == 20);
  // A queue of the wrong layout, and multi-queue groups, are refused on v69.
  UcWorkQueue xe_wq;
  CHECK(xe_wq.attach(scratch.cpu, scratch.ggtt, UcWqLayout::Xe));
  UcGucContext wrong = p;
  wrong.work_queue = &xe_wq;
  UcGucContext fresh_wrong;
  fresh_wrong.kind = UcContextKind::Parallel;
  fresh_wrong.width = 2;
  fresh_wrong.submit_mask = 1;
  fresh_wrong.work_queue = &xe_wq;
  CHECK(rig.submission.register_context(fresh_wrong) == UcSubmitStatus::BadArgument);
  UcContextGroup group;
  Rig::Block page = rig.block(4096);
  CHECK(group.attach(page.cpu, page.ggtt));
  UcGucContext primary = single();
  primary.kind = UcContextKind::MultiQueuePrimary;
  primary.group = &group;
  CHECK(rig.submission.register_context(primary) == UcSubmitStatus::NotSupported);
  CHECK(rig.model.errors.empty() && rig.ct_model.violations().empty());
  (void)wrong;
}

void test_multi_queue() {
  Rig rig;
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  Rig::Block page = rig.block(8192);
  UcContextGroup group;
  CHECK(!group.attach(page.cpu.first(100), page.ggtt) && !group.attach(page.cpu, page.ggtt + 64));
  CHECK(group.attach(page.cpu, page.ggtt));
  store(page.cpu, 4000, 0x55);
  UcGucContext primary = single(4, 1, 0x0000000000C0C000ull);
  primary.kind = UcContextKind::MultiQueuePrimary;
  primary.group = &group;
  rig.model.hold_sync = true;
  CHECK(rig.submission.register_context(primary) == UcSubmitStatus::Ok);
  std::vector<Dwords> got = rig.model.take();
  CHECK(got.size() == 2 && got[0] == Dwords({0x20004602, 1, 0, 4, 1, 0, static_cast<uint32_t>(page.ggtt), 0}));
  CHECK(load(page.cpu, 0) == 0x100 && load(page.cpu, 16 * 4) == 1 && load(page.cpu, 17 * 4) == 0 && load(page.cpu, 32 * 4) == 0xC0C000 &&
        load(page.cpu, 33 * 4) == 0 && load(page.cpu, 4000) == 0);
  CHECK(primary.state() == (kUcCtxRegistered | kUcCtxGroupSyncPending));
  CHECK(rig.ct.credits_available() == rig.ct.credits_total() - 3);
  // The next queue waits for the registration's sync, which the GuC posts 200 ms later.
  rig.ct_model.post_later(200'000, FakeIntelUcCtGuc::event(0x4604, {0}));
  const uint64_t before = rig.time.now_us();
  CHECK(rig.submission.group_update(primary, 33, 0xD0D000) == UcSubmitStatus::Ok);
  CHECK(rig.time.now_us() - before >= 200'000);
  CHECK(rig.listener.synced.size() == 1);
  CHECK(load(page.cpu, (32 + 66) * 4) == 0xD0D000 && load(page.cpu, (33 + 66) * 4) == 0 && load(page.cpu, 16 * 4) == 0 && load(page.cpu, 17 * 4) == 2);
  got = rig.model.take();
  CHECK(got.size() == 1 && got[0] == Dwords({0x20004603, 0}));
  CHECK(rig.submission.group_update(primary, 0, 1) == UcSubmitStatus::BadArgument);
  CHECK(rig.submission.group_update(primary, 64, 1) == UcSubmitStatus::BadArgument);
  // This sync never completes: 1 s later the group is banned and the GT reset.
  CHECK(rig.submission.group_update(primary, 2, 0xE0E000) == UcSubmitStatus::QueueTimeout);
  CHECK(primary.state() & kUcCtxBanned);
  CHECK(rig.listener.banned.size() == 1 && rig.listener.banned[0].second == UcBanReason::GroupSyncTimeout);
  CHECK(rig.listener.resets.size() == 1 && rig.listener.resets[0].reason == UcGtResetReason::GroupSyncTimeout);
  CHECK(rig.submission.group_update(primary, 2, 0xE0E000) == UcSubmitStatus::Banned);
  // A late sync-done for the banned group is ignored.
  CHECK(rig.ct_model.post(FakeIntelUcCtGuc::event(0x4604, {0})));
  rig.ct.receive();
  CHECK(rig.listener.synced.size() == 1 && rig.listener.resets.size() == 1);
  // A non-primary cannot update a group.
  UcGucContext other = single();
  CHECK(rig.submission.group_update(other, 1, 0) == UcSubmitStatus::BadArgument);
}

void test_events() {
  Rig rig;
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  UcGucContext a = single(), b = single(), c = single(), d = single();
  CHECK(rig.submission.register_context(a) == UcSubmitStatus::Ok && rig.submission.register_context(b) == UcSubmitStatus::Ok &&
        rig.submission.register_context(c) == UcSubmitStatus::Ok && rig.submission.register_context(d) == UcSubmitStatus::Ok);
  CHECK(rig.submission.enable(a) == UcSubmitStatus::Ok);
  rig.ct.receive();
  auto post = [&](uint16_t action, Dwords payload) {
    CHECK(rig.ct_model.post(FakeIntelUcCtGuc::event(action, payload)));
    rig.ct.receive();
  };
  // The GuC reset an engine because of `a`.
  post(0x1008, {0});
  CHECK(rig.listener.banned.size() == 1 && rig.listener.banned[0].first == &a && rig.listener.banned[0].second == UcBanReason::ContextReset);
  CHECK(a.state() & kUcCtxBanned && a.state() & kUcCtxReset);
  CHECK(rig.submission.schedule(a) == UcSubmitStatus::Banned && rig.submission.enable(a) == UcSubmitStatus::Banned);
  CHECK(rig.submission.register_context(a) == UcSubmitStatus::WrongState);
  // A banned context is still disabled and deregistered normally.
  CHECK(rig.submission.disable(a, false) == UcSubmitStatus::Ok);
  rig.ct.receive();
  CHECK(rig.submission.deregister(a) == UcSubmitStatus::Ok);
  rig.ct.receive();
  CHECK(rig.listener.deregistered.size() == 1 && a.guc_id() == kUcGucIdInvalid);
  // A second notification for a banned context is not reported again.
  post(0x6000, {1, 7});
  CHECK(rig.listener.banned.size() == 2 && rig.listener.banned[1].second == UcBanReason::CatError);
  post(0x6005, {1});
  CHECK(rig.listener.banned.size() == 2);
  post(0x6005, {2});
  CHECK(rig.listener.banned.size() == 3 && rig.listener.banned[2].first == &c && rig.listener.banned[2].second == UcBanReason::UncorrectableError);
  post(0x4605, {9, 9, 3, 0, 0, 0});
  CHECK(rig.listener.banned.size() == 4 && rig.listener.banned[3].first == &d && rig.listener.banned[3].second == UcBanReason::MultiQueueError);
  // CAT error with no context.
  post(0x6000, {0xFFFFFFFF, 5});
  CHECK(rig.listener.unattributed == std::vector<uint32_t>({5}));
  // Engine failure: full GT reset with class, instance, reason.
  post(0x1009, {1, 2, 0x10});
  CHECK(rig.listener.resets.size() == 1 && rig.listener.resets[0].reason == UcGtResetReason::EngineFailure && rig.listener.resets[0].a == 1 &&
        rig.listener.resets[0].b == 2 && rig.listener.resets[0].c == 0x10);
  // Ignored and foreign events.
  post(0x1004, {});
  post(0x7001, {5});
  CHECK(rig.listener.unhandled == std::vector<uint16_t>({0x7001}));
  CHECK(rig.listener.resets.size() == 1);
  // Protocol errors: short payloads, unknown ids, a completion nobody waits for.
  post(0x1002, {1});
  post(0x1009, {1, 2});
  post(0x1008, {77});
  post(0x1002, {2, 1});        // `c` is banned: a late completion is ignored
  UcGucContext e = single();
  CHECK(rig.submission.register_context(e) == UcSubmitStatus::Ok && e.guc_id() == 0);
  post(0x4600, {0});           // `e` was never deregistered
  post(0x4604, {0});           // `e` is not a group with a sync pending
  post(0x1002, {0, 0});        // `e` has no mode change pending
  CHECK(rig.listener.resets.size() == 7);
  for (size_t i = 1; i < rig.listener.resets.size(); ++i) CHECK(rig.listener.resets[i].reason == UcGtResetReason::ProtocolError);
  CHECK(rig.submission.counters().protocol_errors == 6 && rig.submission.counters().banned == 4);
  // A refused fast request asks for a reset.
  rig.submission.fast_request_failed(0x4502, 0x62);
  CHECK(rig.listener.resets.back().reason == UcGtResetReason::RequestRefused && rig.listener.resets.back().a == 0x4502 &&
        rig.listener.resets.back().b == 0x62);
}

void test_timeouts_and_reset() {
  Rig rig;
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  UcGucContext a = single(), b = single();
  CHECK(rig.submission.register_context(a) == UcSubmitStatus::Ok && rig.submission.register_context(b) == UcSubmitStatus::Ok);
  rig.model.hold_mode_done = true;
  CHECK(rig.submission.enable(a) == UcSubmitStatus::Ok);
  rig.time.advance(4'999'999);
  CHECK(rig.submission.check_timeouts() == 0);
  rig.time.advance(1);
  CHECK(rig.submission.check_timeouts() == 1);
  CHECK(a.state() == (kUcCtxRegistered | kUcCtxBanned));
  CHECK(rig.listener.banned.size() == 1 && rig.listener.banned[0].second == UcBanReason::ModeChangeTimeout);
  CHECK(rig.listener.resets.size() == 1 && rig.listener.resets[0].reason == UcGtResetReason::ModeChangeTimeout && rig.listener.resets[0].a == 0);
  CHECK(rig.submission.check_timeouts() == 0);
  // The late answer is ignored.
  CHECK(rig.ct_model.post(FakeIntelUcCtGuc::event(0x1002, {0, 1})));
  rig.ct.receive();
  CHECK(rig.listener.mode_done.empty() && rig.listener.resets.size() == 1);

  // The GT was reset: every context loses its GuC state; `b` is registered again with the same id, `a` is dropped.
  rig.submission.reset_all_contexts();
  CHECK(a.state() == (kUcCtxBanned | kUcCtxReset) && b.state() == kUcCtxReset);
  CHECK(rig.submission.enable(b) == UcSubmitStatus::WrongState);
  rig.model.registered.clear();
  rig.model.hold_mode_done = false;
  rig.model.take();
  CHECK(rig.submission.register_context(b) == UcSubmitStatus::Ok && b.guc_id() == 1 && b.state() == kUcCtxRegistered);
  CHECK(rig.model.take().size() == 2);
  CHECK(rig.submission.register_context(a) == UcSubmitStatus::Banned);
  CHECK(rig.submission.forget(b) == UcSubmitStatus::WrongState);
  CHECK(rig.submission.forget(a) == UcSubmitStatus::Ok && a.guc_id() == kUcGucIdInvalid && rig.submission.contexts() == 1);
  CHECK(rig.submission.forget(a) == UcSubmitStatus::WrongState);
  UcGucContext again = single();
  CHECK(rig.submission.register_context(again) == UcSubmitStatus::Ok && again.guc_id() == 0);
}

void test_failures() {
  {
    // The CT is down: registration rolls back.
    Rig rig(UcVersion{1, 20, 0, 0}, false);
    CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
    UcGucContext c = single();
    CHECK(rig.submission.register_context(c) == UcSubmitStatus::Transport);
    CHECK(c.guc_id() == kUcGucIdInvalid && c.state() == 0 && rig.submission.contexts() == 0);
  }
  {
    // Out of ids, bad descriptions.
    Rig rig;
    CHECK(rig.submission.init(rig.ggtt, kFloor, kTop, 100, 2) == UcSubmitStatus::Ok);
    CHECK(rig.submission.init(rig.ggtt, kFloor, kTop, 65535, 1) == UcSubmitStatus::BadArgument);
    CHECK(rig.submission.init(rig.ggtt, kFloor, kTop, 100, 2) == UcSubmitStatus::Ok);
    UcGucContext a = single(), b = single(), c = single();
    CHECK(rig.submission.register_context(a) == UcSubmitStatus::Ok && a.guc_id() == 100);
    CHECK(rig.submission.register_context(b) == UcSubmitStatus::Ok && b.guc_id() == 101);
    CHECK(rig.submission.register_context(c) == UcSubmitStatus::NoIds);
    UcGucContext bad = single(7);
    CHECK(rig.submission.register_context(bad) == UcSubmitStatus::BadArgument);
    bad = single(0, 0);
    CHECK(rig.submission.register_context(bad) == UcSubmitStatus::BadArgument);
    bad = single();
    bad.type = 3;
    CHECK(rig.submission.register_context(bad) == UcSubmitStatus::BadArgument);
    bad = single();
    bad.width = 2;
    CHECK(rig.submission.register_context(bad) == UcSubmitStatus::BadArgument);
    bad = single();
    bad.kind = UcContextKind::Parallel;
    bad.width = 2;
    CHECK(rig.submission.register_context(bad) == UcSubmitStatus::BadArgument);   // no work queue
    bad.kind = UcContextKind::MultiQueuePrimary;
    bad.width = 1;
    CHECK(rig.submission.register_context(bad) == UcSubmitStatus::BadArgument);   // no group page
    CHECK(rig.submission.register_context(a) == UcSubmitStatus::WrongState);     // already registered
    UcGucContext never = single();
    CHECK(rig.submission.enable(never) == UcSubmitStatus::WrongState && rig.submission.deregister(never) == UcSubmitStatus::WrongState &&
          rig.submission.update_policies(never, kUcPolicyPriority) == UcSubmitStatus::WrongState);
    CHECK(rig.submission.update_policies(a, 0) == UcSubmitStatus::Ok);
  }
  {
    // v69 without GGTT memory for its pool.
    Rig rig(UcVersion{0, 10, 0, 0});
    rig.ggtt.fail_after(0);
    CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::OutOfMemory);
  }
  CHECK(uc_submit_status_name(UcSubmitStatus::QueueError)[0] != '?' && uc_guc_priority(UcPriority::Kernel) == 0 &&
        uc_guc_priority(UcPriority::Normal) == 2);
}

void test_threads() {
  Rig rig;
  CHECK(rig.submission.init(rig.ggtt, kFloor, kTop) == UcSubmitStatus::Ok);
  constexpr int kThreads = 4, kRounds = 50;
  std::atomic<int> errors{0};
  std::atomic<bool> stop{false};
  std::thread receiver([&] {
    while (!stop.load()) rig.ct.receive();
  });
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (int r = 0; r < kRounds; ++r) {
        UcGucContext c = single(static_cast<uint8_t>(r % 5));
        if (rig.submission.register_context(c) != UcSubmitStatus::Ok) { ++errors; continue; }
        if (rig.submission.schedule(c) != UcSubmitStatus::Ok) ++errors;
        while (!(c.state() & kUcCtxEnabled)) std::this_thread::yield();
        if (rig.submission.schedule(c) != UcSubmitStatus::Ok) ++errors;
        if (rig.submission.disable(c, r % 2) != UcSubmitStatus::Ok) ++errors;
        while (c.state() & (kUcCtxEnabled | kUcCtxPendingDisable)) std::this_thread::yield();
        if (rig.submission.deregister(c) != UcSubmitStatus::Ok) ++errors;
        while (c.guc_id() != kUcGucIdInvalid) std::this_thread::yield();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  stop = true;
  receiver.join();
  CHECK(errors.load() == 0);
  CHECK(rig.submission.contexts() == 0);
  CHECK(rig.submission.counters().registered == kThreads * kRounds && rig.submission.counters().deregistered == kThreads * kRounds);
  CHECK(rig.listener.resets.empty() && rig.model.errors.empty() && rig.ct_model.violations().empty());
}

}  // namespace

int main() {
  test_id_allocator();
  test_single_lifecycle();
  test_parallel();
  test_v69();
  test_multi_queue();
  test_events();
  test_timeouts_and_reset();
  test_failures();
  test_threads();
  if (g_failed) {
    printf("IntelUcSubmissionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcSubmissionTest: all passed\n");
  return 0;
}
