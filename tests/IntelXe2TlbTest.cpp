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

// TLB invalidation of an Xe2/Xe3 GT through its GuC (IntelXe2Tlb, docs/Hardware/Intel/Xe2Xe3.md 9.4, 9.2) against the CT model of
// tests/FakeIntelUcCtGuc.hpp: the request dwords of 9.4 for each kind, tickets in GuC order, waits that drain the G2H ring themselves,
// in-order completion, the time-out, stop() completing everything outstanding, requests refused while stopped, the GGTT's GuC-TLB hook
// (and its MMIO fallback when the transport is down), the two GTs kept apart, and several threads issuing and waiting at once while
// another thread answers.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcRealTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Tlb.hpp"

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

UcPlatform lnl() {
  UcPlatform p;
  p.platform = UcPlatformId::LunarLake;
  p.graphics_ip = 2004;
  p.media_ip = 2000;
  return p;
}

// One GT's GuC: shim, CT model and channel. `answer` makes the model complete every TLB request at once with its seqno.
struct GtRig : IUcCtListener {
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  IntelXe2Tlb* tlb = nullptr;
  Gt gt;
  std::mutex mutex;
  std::vector<Dwords> sent;
  std::vector<uint16_t> other_events;
  std::atomic<bool> answer{true};

  GtRig(hardware::driver::ITimeSource& time, FakeDriverTime& fake, Gt which)
      : guc(fake), model(guc, ggtt), p(lnl()), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop), gt(which) {
    model.on_message = [this](const Message& m) {
      std::vector<Message> out;
      std::lock_guard<std::mutex> guard(mutex);
      sent.push_back(m.hxg);
      const uint32_t action = m.hxg[0] & 0xFFFF;
      if (answer.load() && action == 0x7000 && m.hxg.size() > 1 && m.hxg[1] != 0x100000) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
      if (answer.load() && action == 0x7002) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
      if (answer.load() && action == 0x7003) out.push_back(FakeIntelUcCtGuc::event(0x7004, {m.hxg[1]}));
      return out;
    };
    ct.set_listener(this);
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  void on_event(uint16_t action, uint32_t, ArrayView<const uint32_t> payload) override {
    if (!tlb->handle_event(gt, action, payload)) {
      std::lock_guard<std::mutex> guard(mutex);
      other_events.push_back(action);
    }
  }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {}
  void on_broken(UcCtBreak) override {}
  std::vector<Dwords> messages() {
    std::lock_guard<std::mutex> guard(mutex);
    return sent;
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex);
    sent.clear();
  }
};

struct Rig {
  FakeDriverTime time;
  IntelXe2Tlb tlb{time};
  GtRig primary{time, time, Gt::Primary};
  GtRig media{time, time, Gt::Media};
  Rig() {
    primary.tlb = &tlb;
    media.tlb = &tlb;
  }
  void start(Gt gt, UcTlbFeatures features = UcTlbFeatures{}, UcVersion submission = UcVersion{1, 20, 0, 0}) {
    GtRig& r = gt == Gt::Media ? media : primary;
    tlb.start(gt, r.ct, submission, features);
  }
};

// --- 9.4: the request of each kind, its ticket and its wait

void test_requests() {
  Rig rig;
  // Before start(): nothing can be sent, and the GGTT falls back to MMIO.
  CHECK(!rig.tlb.running(Gt::Primary) && rig.tlb.invalidator(Gt::Primary) == nullptr);
  CHECK(rig.tlb.invalidate_all(Gt::Primary).status == TlbStatus::NotRunning);
  CHECK(!rig.tlb.invalidate_guc_tlb(Gt::Primary));
  CHECK(rig.tlb.wait(Gt::Primary, 1) == TlbStatus::BadArgument);
  CHECK(rig.primary.messages().empty());
  // A done message before start() is ours (not someone else's event) but changes nothing.
  CHECK(rig.tlb.handle_event(Gt::Primary, 0x7001, ArrayView<const uint32_t>()));
  CHECK(!rig.tlb.handle_event(Gt::Primary, 0x1234, ArrayView<const uint32_t>()));

  rig.start(Gt::Primary);
  CHECK(rig.tlb.running(Gt::Primary) && rig.tlb.invalidator(Gt::Primary) != nullptr && !rig.tlb.running(Gt::Media));
  rig.primary.answer = false;
  const TlbTicket all = rig.tlb.invalidate_all(Gt::Primary);
  const TlbTicket guc = rig.tlb.invalidate_guc(Gt::Primary);
  const TlbTicket full = rig.tlb.invalidate_full(Gt::Primary);
  const TlbTicket range = rig.tlb.invalidate_range(Gt::Primary, 0x55, 0x123401000ull, 0x123403000ull);
  CHECK(all.status == TlbStatus::Ok && all.ticket == 1 && guc.ticket == 2 && full.ticket == 3 && range.ticket == 4);
  CHECK(rig.tlb.issued(Gt::Primary) == 4);
  const std::vector<Dwords> sent = rig.primary.messages();
  CHECK(sent.size() == 4);
  if (sent.size() == 4) {
    CHECK(sent[0] == Dwords({0x20007002, 1, 0x80000000}));
    CHECK(sent[1] == Dwords({0x20007000, 2, 0x80000003}));
    CHECK(sent[2] == Dwords({0x20007000, 3, 0x80000000}));
    CHECK(sent[3] == Dwords({0x20007000, 4, 0x80000001, 0x55, 0x23400000, 0x1, 2}));
  }
  CHECK(!rig.tlb.done(Gt::Primary, 1));
  // Nobody answers: the wait times out after the time asked for, on the fake clock.
  const uint64_t before = rig.time.now_us();
  CHECK(rig.tlb.wait(Gt::Primary, 1, 5'000) == TlbStatus::TimedOut);
  CHECK(rig.time.now_us() - before >= 5'000 && rig.tlb.timeouts() == 1);
  // In order: the done for seqno 2 completes tickets 1 and 2; the wait drains the ring itself (no interrupt).
  CHECK(rig.primary.model.post(FakeIntelUcCtGuc::event(0x7001, {2})));
  CHECK(rig.tlb.wait(Gt::Primary, 1, 5'000) == TlbStatus::Ok);
  CHECK(rig.tlb.done(Gt::Primary, 2) && !rig.tlb.done(Gt::Primary, 3));
  // A ticket never issued.
  CHECK(rig.tlb.wait(Gt::Primary, 9) == TlbStatus::BadArgument && rig.tlb.wait(Gt::Primary, 0) == TlbStatus::BadArgument);
  // Other events pass through.
  CHECK(rig.primary.model.post(FakeIntelUcCtGuc::event(0x7005, {})));
  rig.primary.ct.receive();
  CHECK(rig.primary.other_events == std::vector<uint16_t>({0x7005}));
  CHECK(rig.primary.model.post(FakeIntelUcCtGuc::event(0x7001, {4})));
  CHECK(rig.tlb.wait(Gt::Primary, 4, 5'000) == TlbStatus::Ok);

  // The GuC answering: the GGTT's hook waits for its own done.
  rig.primary.answer = true;
  rig.primary.clear();
  CHECK(rig.tlb.invalidate_guc_tlb(Gt::Primary));
  CHECK(rig.primary.messages() == std::vector<Dwords>({Dwords({0x20007000, 5, 0x80000003})}));
  CHECK(rig.tlb.done(Gt::Primary, 5) && rig.tlb.issued(Gt::Primary) == 5);
  // The media GT is separate: its tickets start at 1 and its requests go to its own channel.
  rig.start(Gt::Media);
  const TlbTicket m = rig.tlb.invalidate_all(Gt::Media);
  CHECK(m.status == TlbStatus::Ok && m.ticket == 1 && rig.tlb.wait(Gt::Media, 1, 5'000) == TlbStatus::Ok);
  CHECK(rig.media.messages().size() == 1 && rig.primary.messages().size() == 1);
  CHECK(rig.primary.model.violations().empty() && rig.media.model.violations().empty());
}

void test_contexts_and_reclaim() {
  Rig rig;
  UcTlbFeatures assist;
  assist.page_reclaim_assist = true;
  rig.start(Gt::Primary, assist, UcVersion{1, 14, 0, 0});
  const uint32_t ids[2] = {7, 9};
  const TlbTicket c = rig.tlb.invalidate_range_contexts(Gt::Primary, ArrayView<const uint32_t>(ids, 2), 0x10000, 0x11000);
  CHECK(c.status == TlbStatus::Ok && c.ticket == 1);
  CHECK(rig.tlb.wait(Gt::Primary, c.ticket, 5'000) == TlbStatus::Ok);
  std::vector<Dwords> sent = rig.primary.messages();
  CHECK(sent.size() == 2 && sent[0][2] == 0x80000002 && sent[0][3] == 7 && sent[1][3] == 9 && sent[1][1] == 1);
  // Nothing registered and nothing in flight: complete at once (Cancelled by the library is success here).
  const TlbTicket none = rig.tlb.invalidate_range_contexts(Gt::Primary, ArrayView<const uint32_t>(), 0, 0x1000);
  CHECK(none.status == TlbStatus::Ok && none.ticket == 2 && rig.tlb.done(Gt::Primary, 2));
  // The page-reclaim pair: the invalidation with the invalid seqno, then PAGE_RECLAMATION with the list's GGTT address.
  rig.primary.clear();
  const TlbTicket r = rig.tlb.invalidate_range_reclaim(Gt::Primary, 0x33, 0x200000, 0x201000, 0x1234567000ull);
  CHECK(r.status == TlbStatus::Ok && r.ticket == 3 && rig.tlb.wait(Gt::Primary, 3, 5'000) == TlbStatus::Ok);
  sent = rig.primary.messages();
  CHECK(sent.size() == 2 && sent[1] == Dwords({0x20007003, 2, 0x34567000, 0x12}));
}

// --- 15.4 step 1: stop() completes everything; nothing new until start()

void test_stop() {
  Rig rig;
  rig.start(Gt::Primary);
  rig.primary.answer = false;
  const TlbTicket a = rig.tlb.invalidate_all(Gt::Primary);
  const TlbTicket b = rig.tlb.invalidate_full(Gt::Primary);
  CHECK(a.ticket == 1 && b.ticket == 2 && !rig.tlb.done(Gt::Primary, 1));
  rig.tlb.stop(Gt::Primary);
  CHECK(!rig.tlb.running(Gt::Primary) && rig.tlb.done(Gt::Primary, 2));
  CHECK(rig.tlb.wait(Gt::Primary, 2, 5'000) == TlbStatus::Ok && rig.tlb.timeouts() == 0);
  CHECK(rig.tlb.invalidate_all(Gt::Primary).status == TlbStatus::NotRunning && rig.tlb.issued(Gt::Primary) == 2);
  CHECK(!rig.tlb.invalidate_guc_tlb(Gt::Primary));
  // A stale done after the reset changes nothing (the library dropped the seqnos).
  CHECK(rig.primary.model.post(FakeIntelUcCtGuc::event(0x7001, {2})));
  rig.primary.ct.receive();
  // Started again (after the GuC reload): tickets continue.
  rig.primary.answer = true;
  rig.tlb.start(Gt::Primary, rig.primary.ct, UcVersion{1, 20, 0, 0}, UcTlbFeatures{});
  const TlbTicket c = rig.tlb.invalidate_all(Gt::Primary);
  CHECK(c.status == TlbStatus::Ok && c.ticket == 3 && rig.tlb.wait(Gt::Primary, 3, 5'000) == TlbStatus::Ok);
  // The channel down: Transport, the ticket is not consumed.
  CHECK(rig.primary.ct.disable(true) == UcCtStatus::Ok);
  CHECK(rig.tlb.invalidate_guc(Gt::Primary).status == TlbStatus::Transport && rig.tlb.issued(Gt::Primary) == 3);
  CHECK(!rig.tlb.invalidate_guc_tlb(Gt::Primary));
  CHECK(tlb_status_name(TlbStatus::TimedOut)[0] != '?' && tlb_status_name(TlbStatus::Ok)[0] == 'o');
}

// --- The GGTT's hook: a GuC TLB answered by the GuC, MMIO otherwise (9.2)

void test_ggtt_hook() {
  Rig rig;
  IXe2GucTlb& hook = rig.tlb;
  CHECK(!hook.invalidate_guc_tlb(Gt::Primary));
  rig.start(Gt::Primary);
  CHECK(hook.invalidate_guc_tlb(Gt::Primary));
  rig.primary.answer = false;
  CHECK(!hook.invalidate_guc_tlb(Gt::Primary));   // no answer within the time-out
  CHECK(rig.tlb.timeouts() == 1);
}

// --- Threads: issuers and waiters on both GTs while another thread answers from the model

void test_threads() {
  FakeDriverTime fake;
  FakeIntelUcHybridTime time{fake};
  IntelXe2Tlb tlb{time};
  GtRig primary{time, fake, Gt::Primary};
  GtRig media{time, fake, Gt::Media};
  primary.tlb = &tlb;
  media.tlb = &tlb;
  tlb.start(Gt::Primary, primary.ct, UcVersion{1, 20, 0, 0}, UcTlbFeatures{});
  tlb.start(Gt::Media, media.ct, UcVersion{1, 20, 0, 0}, UcTlbFeatures{});
  constexpr uint32_t kThreads = 4, kRequests = 50;
  std::atomic<uint32_t> bad{0}, ok{0};
  std::atomic<bool> done{false};
  std::thread receiver([&] {
    while (!done.load()) {
      primary.ct.receive();
      media.ct.receive();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const Gt gt = (t & 1) ? Gt::Media : Gt::Primary;
      for (uint32_t i = 0; i < kRequests; ++i) {
        const TlbTicket k = (i & 1) ? tlb.invalidate_range(gt, t, 0x1000 * i, 0x1000 * i + 0x1000) : tlb.invalidate_guc(gt);
        if (k.status != TlbStatus::Ok || tlb.wait(gt, k.ticket, 2'000'000) != TlbStatus::Ok) {
          ++bad;
        } else {
          ++ok;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  done = true;
  receiver.join();
  CHECK(bad.load() == 0 && ok.load() == kThreads * kRequests);
  CHECK(tlb.issued(Gt::Primary) == kThreads / 2 * kRequests && tlb.issued(Gt::Media) == kThreads / 2 * kRequests);
  CHECK(tlb.done(Gt::Primary, tlb.issued(Gt::Primary)) && tlb.done(Gt::Media, tlb.issued(Gt::Media)));
  CHECK(primary.model.violations().empty() && media.model.violations().empty());
}

}  // namespace

int main() {
  test_requests();
  test_contexts_and_reclaim();
  test_stop();
  test_ggtt_hook();
  test_threads();
  if (g_failed != 0) {
    printf("IntelXe2TlbTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2TlbTest: all checks passed\n");
  return 0;
}
