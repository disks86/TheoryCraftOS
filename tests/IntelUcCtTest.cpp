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

// The CT channel (GuCHuC/IntelUcCt, docs/Hardware/Intel/GuCHuC.md 6.3, 8.5, 8.6) against the GuC CT model of tests/FakeIntelUcCtGuc.hpp: the
// xe and i915 layouts and their registration, registration and allocation failures at every step, fast and blocking requests (success,
// failure, busy, retry, retry exhausted, timeout, long answers), G2H credit, wrapping both rings, every broken-channel condition, disable,
// and several threads sending and receiving at once.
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
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;

UcPlatform platform(uint16_t graphics, bool media_gt = false) {
  UcPlatform p;
  p.platform = graphics < 1100 ? UcPlatformId::Skylake : graphics < 1200 ? UcPlatformId::IceLake : UcPlatformId::MeteorLake;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  return p;
}

struct Listener final : IUcCtListener {
  struct Event {
    uint16_t action;
    uint32_t data0;
    std::vector<uint32_t> payload;
  };
  struct FastFailure {
    uint16_t fence, action, error, hint;
  };
  std::mutex mutex;
  std::vector<Event> events;
  std::vector<FastFailure> failures;
  std::vector<UcCtBreak> breaks;

  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    std::lock_guard<std::mutex> guard(mutex);
    events.push_back(Event{action, data0, std::vector<uint32_t>(payload.begin(), payload.end())});
  }
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override {
    std::lock_guard<std::mutex> guard(mutex);
    failures.push_back(FastFailure{fence, action, error, hint});
  }
  void on_broken(UcCtBreak reason) override {
    std::lock_guard<std::mutex> guard(mutex);
    breaks.push_back(reason);
  }
  size_t event_count() {
    std::lock_guard<std::mutex> guard(mutex);
    return events.size();
  }
};

constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

enum class Clock : uint8_t { Fake, Real };

struct Rig {
  FakeDriverTime time;
  FakeIntelUcRealTime real_time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  hardware::driver::ITimeSource& clock;   // what the transport and the channel wait on (the model always runs on `time`)
  UcMmioTransport mmio;
  UcCtChannel ct;
  Listener listener;
  explicit Rig(uint16_t graphics = 1270, bool media_gt = false, Clock which = Clock::Fake)
      : guc(time, graphics < 1100, media_gt), model(guc, ggtt), p(platform(graphics, media_gt)),
        clock(which == Clock::Real ? static_cast<hardware::driver::ITimeSource&>(real_time) : time), mmio(guc.gt, clock, p),
        ct(mmio, ggtt, clock, p, kFloor, kTop) {
    ct.set_listener(&listener);
  }
  bool clean() {
    bool ok = true;
    for (const std::string& v : model.violations()) {
      printf("  model: %s\n", v.c_str());
      ok = false;
    }
    for (const std::string& v : ggtt.violations()) {
      printf("  ggtt: %s\n", v.c_str());
      ok = false;
    }
    for (const std::string& v : guc.violations()) {
      printf("  guc: %s\n", v.c_str());
      ok = false;
    }
    return ok;
  }
};

std::vector<uint32_t> fast(uint16_t action, std::vector<uint32_t> params = {}) {
  std::vector<uint32_t> m{hxg_request(HxgType::FastRequest, action)};
  for (uint32_t p : params) m.push_back(p);
  return m;
}
std::vector<uint32_t> request(uint16_t action, std::vector<uint32_t> params = {}) {
  std::vector<uint32_t> m{hxg_request(HxgType::Request, action)};
  for (uint32_t p : params) m.push_back(p);
  return m;
}
ArrayView<const uint32_t> view(const std::vector<uint32_t>& v) { return ArrayView<const uint32_t>(v.data(), v.size()); }

void test_geometry() {
  const UcCtGeometry xe = uc_ct_geometry(UcCtLayout::Xe);
  CHECK(xe.split && xe.h2g_descriptor == 0 && xe.h2g_ring == 4096 && xe.h2g_ring_bytes == 16384);
  CHECK(xe.g2h_descriptor == 2048 && xe.g2h_ring == 4096 && xe.g2h_ring_bytes == 131072);
  const UcCtGeometry i915 = uc_ct_geometry(UcCtLayout::I915);
  CHECK(!i915.split && i915.h2g_descriptor == 0 && i915.g2h_descriptor == 2048 && i915.h2g_ring == 4096 && i915.h2g_ring_bytes == 4096);
  CHECK(i915.g2h_ring == 8192 && i915.g2h_ring_bytes == 16384 && i915.h2g_allocation_bytes == 24576);
  CHECK(uc_ct_layout(platform(1270)) == UcCtLayout::Xe && uc_ct_layout(platform(1200)) == UcCtLayout::Xe);
  CHECK(uc_ct_layout(platform(1100)) == UcCtLayout::I915 && uc_ct_layout(platform(900)) == UcCtLayout::I915);
  CHECK(ct_header(0x8123, 5) == 0x81230005u && ct_header_fence(0x81230005u) == 0x8123 && ct_header_length(0x81230005u) == 5);
  CHECK(ct_header_format(0x0000F001u) == 0xF);
  Rig xe_rig(1270), i915_rig(1100);
  CHECK(xe_rig.ct.credits_total() == 16384);    // half of 32768 dwords
  CHECK(i915_rig.ct.credits_total() == 3072);   // three quarters of 4096 dwords
}

void test_enable_xe() {
  Rig rig(1270);
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  CHECK(rig.ct.enabled() && rig.model.enabled());
  const std::vector<FakeIntelUcGgtt::Block> blocks = rig.ggtt.blocks();
  CHECK(blocks.size() == 2);
  if (blocks.size() != 2) return;
  CHECK(blocks[0].bytes == 20480 && blocks[1].bytes == 135168);
  CHECK(blocks[0].place == UcMemoryPlace::System && blocks[1].place == UcMemoryPlace::System);
  const uint64_t h2g = blocks[0].ggtt, g2h = blocks[1].ggtt;
  const std::vector<std::vector<uint32_t>> cfg = rig.model.self_configs();
  CHECK(cfg.size() == 6);
  if (cfg.size() != 6) return;
  const uint32_t header = 0x00000508;   // origin host, type request, action SELF_CFG
  CHECK(cfg[0] == std::vector<uint32_t>({header, 0x09030002, static_cast<uint32_t>(h2g), static_cast<uint32_t>(h2g >> 32)}));
  CHECK(cfg[1] == std::vector<uint32_t>({header, 0x09020002, static_cast<uint32_t>(h2g + 4096), 0}));
  CHECK(cfg[2] == std::vector<uint32_t>({header, 0x09040001, 16384, 0}));
  CHECK(cfg[3] == std::vector<uint32_t>({header, 0x09060002, static_cast<uint32_t>(g2h + 2048), 0}));
  CHECK(cfg[4] == std::vector<uint32_t>({header, 0x09050002, static_cast<uint32_t>(g2h + 4096), 0}));
  CHECK(cfg[5] == std::vector<uint32_t>({header, 0x09070001, 131072, 0}));
  CHECK(rig.model.control_calls(1) == 1);
  CHECK(rig.ct.h2g_descriptor_ggtt() == h2g && rig.ct.g2h_ring_ggtt() == g2h + 4096);
  // The last MMIO exchange was CONTROL_CTB(1).
  const std::vector<uint64_t> writes = rig.guc.gt.writes_to(0x190244);
  CHECK(!writes.empty() && writes.back() == 1);
  CHECK(rig.ct.credits_available() == 16384);
  CHECK(rig.clean());
}

void test_enable_i915() {
  for (const uint16_t graphics : {uint16_t{1100}, uint16_t{900}}) {
    Rig rig(graphics);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    const std::vector<FakeIntelUcGgtt::Block> blocks = rig.ggtt.blocks();
    CHECK(blocks.size() == 1);
    if (blocks.empty()) continue;
    const uint64_t base = blocks[0].ggtt;
    CHECK(blocks[0].bytes == 24576);
    CHECK(rig.model.h2g_desc_ggtt() == base && rig.model.g2h_desc_ggtt() == base + 2048);
    CHECK(rig.model.h2g_ring_ggtt() == base + 4096 && rig.model.h2g_size() == 4096);
    CHECK(rig.model.g2h_ring_ggtt() == base + 8192 && rig.model.g2h_size() == 16384);
    // A request round trip over the Gen9 or Gen11 doorbell.
    const std::vector<uint32_t> m = request(0x0509, {7});
    UcCtReply reply;
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), &reply) == UcCtStatus::Ok);
    if (graphics < 1100) CHECK(!rig.guc.gt.writes_to(0xC4C8).empty());
    else CHECK(!rig.guc.gt.writes_to(0x1901F0).empty());
    CHECK(rig.clean());
  }
}

void test_enable_failures() {
  for (int step = 0; step < 6; ++step) {
    Rig rig(1270);
    rig.model.refuse_self_cfg_at = step;
    CHECK(rig.ct.enable() == UcCtStatus::RegisterFailed);
    CHECK(!rig.ct.enabled() && !rig.model.enabled());
    CHECK(rig.model.self_configs().size() == static_cast<size_t>(step) + 1);   // stops at the refused key
    CHECK(rig.model.control_calls(1) == 0);
    const std::vector<uint32_t> m = fast(0x1000, {1});
    CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::NotEnabled);
    // The memory is kept and the next try works.
    rig.model.refuse_self_cfg_at = -1;
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    CHECK(rig.ggtt.live() == 2 && rig.ggtt.allocations() == 2);
    rig.ct.release();
    CHECK(rig.ggtt.live() == 0);
  }
  {
    Rig rig(1270);
    rig.model.refuse_control = true;
    CHECK(rig.ct.enable() == UcCtStatus::RegisterFailed);
    CHECK(!rig.ct.enabled());
  }
  {
    // MMIO itself fails: the GuC does not answer.
    Rig rig(1270);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{}; };
    CHECK(rig.ct.enable() == UcCtStatus::RegisterFailed);
  }
  // Allocation failure at every index.
  for (int64_t n = 0; n < 2; ++n) {
    Rig rig(1270);
    rig.ggtt.fail_after(n);
    CHECK(rig.ct.enable() == UcCtStatus::OutOfMemory);
    CHECK(!rig.ct.enabled() && rig.model.self_configs().empty());
    CHECK(rig.ggtt.live() == static_cast<uint64_t>(n));
    rig.ggtt.fail_after(-1);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.ct.release();
    CHECK(rig.ggtt.live() == 0);
    CHECK(rig.clean());
  }
  {
    Rig rig(1100);
    rig.ggtt.fail_after(0);
    CHECK(rig.ct.enable() == UcCtStatus::OutOfMemory);
    CHECK(rig.ggtt.live() == 0);
  }
  {
    // A block below the WOPCM floor is refused and given back.
    Rig rig(1270);
    rig.ggtt.below_floor = true;
    CHECK(rig.ct.enable() == UcCtStatus::OutOfMemory);
    CHECK(rig.ggtt.live() == 0);
  }
}

void test_fast_request_and_credit() {
  Rig rig(1270);
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  const std::vector<uint32_t> m = fast(0x1001, {42, 1});   // SCHED_CONTEXT_MODE_SET: guc_id 42, enable
  CHECK(rig.ct.send_fast(view(m), 4) == UcCtStatus::Ok);
  const std::vector<Message> got = rig.model.received();
  CHECK(got.size() == 1);
  if (got.size() == 1) {
    CHECK((got[0].fence & 0x8000) != 0);
    CHECK(got[0].hxg == m);
  }
  CHECK(rig.model.h2g_descriptor(0) == 4 && rig.model.h2g_descriptor(1) == 4);   // head and tail moved by header + 3
  CHECK(rig.ct.credits_available() == 16384 - 4);
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {42, 1})));
  rig.ct.receive();
  CHECK(rig.listener.event_count() == 1);
  if (rig.listener.event_count() == 1) {
    CHECK(rig.listener.events[0].action == 0x1002 && rig.listener.events[0].payload == std::vector<uint32_t>({42, 1}));
  }
  CHECK(rig.ct.credits_available() == 16384);
  // An event that completes nothing gives no credit back.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8003)));
  rig.ct.receive();
  CHECK(rig.ct.credits_available() == 16384 && rig.listener.event_count() == 2);
  // A completion event nobody reserved for is counted, the credit stays at the total.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x4600, {42})));
  rig.ct.receive();
  CHECK(rig.ct.credits_available() == 16384 && rig.ct.counters().credit_underflows == 1);
  CHECK(!rig.ct.broken());
  // Bad requests.
  const std::vector<uint32_t> blocking = request(0x1001, {1});
  CHECK(rig.ct.send_fast(view(blocking), 0) == UcCtStatus::BadRequest);
  CHECK(rig.ct.send_fast(ArrayView<const uint32_t>(), 0) == UcCtStatus::BadRequest);
  CHECK(rig.ct.send_fast(view(m), 257) == UcCtStatus::BadRequest);
  std::vector<uint32_t> huge(256, 0);
  huge[0] = hxg_request(HxgType::FastRequest, 0x1000);
  CHECK(rig.ct.send_fast(view(huge), 0) == UcCtStatus::BadRequest);
  CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), nullptr) == UcCtStatus::BadRequest);
  CHECK(rig.clean());
}

void test_fast_failure() {
  Rig rig(1270);
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  rig.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 9)}; };
  const std::vector<uint32_t> m = fast(0x1001, {7, 0});
  CHECK(rig.ct.send_fast(view(m), 4) == UcCtStatus::Ok);
  CHECK(rig.ct.credits_available() == 16380);
  rig.ct.receive();
  CHECK(rig.listener.failures.size() == 1);
  if (!rig.listener.failures.empty()) {
    const Listener::FastFailure f = rig.listener.failures[0];
    CHECK(f.action == 0x1001 && f.error == 0x30 && f.hint == 9 && (f.fence & 0x8000));
  }
  CHECK(rig.ct.credits_available() == 16384);   // no completion event will come: its credit is back
  CHECK(!rig.ct.broken() && rig.ct.counters().fast_failures == 1);
  CHECK(rig.clean());
}

void test_blocking() {
  {
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 0x123, {m.hxg[1] + 1, 5})}; };
    const std::vector<uint32_t> m = request(0x550E, {10, 0, 3});
    uint32_t out[4] = {};
    UcCtReply reply;
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(out, 4), &reply) == UcCtStatus::Ok);
    CHECK(reply.data0 == 0x123 && reply.length == 2 && out[0] == 11 && out[1] == 5 && reply.retries == 0);
    CHECK(rig.ct.credits_available() == 16384);
    const std::vector<Message> got = rig.model.received();
    CHECK(got.size() == 1 && (got[0].fence & 0x8000) == 0);
    // Too long for the caller's buffer.
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(out, 1), &reply) == UcCtStatus::ResponseTooLong);
    CHECK(rig.ct.credits_available() == 16384 && !rig.ct.broken());
    CHECK(rig.clean());
  }
  {
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0x20, 0x7FF)}; };
    const std::vector<uint32_t> m = request(0x0509, {1});
    UcCtReply reply;
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), &reply) == UcCtStatus::Failure);
    CHECK(reply.error == 0x20 && reply.hint == 0x7FF);
    CHECK(rig.ct.credits_available() == 16384);
  }
  {
    // Busy answers restart the 1 s wait: busy at once, again at 0.9 s, success at 1.7 s.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [&rig](const Message& m) {
      rig.model.post_later(900'000, FakeIntelUcCtGuc::reply_busy(m.fence));
      rig.model.post_later(1'700'000, FakeIntelUcCtGuc::reply_success(m.fence, 77));
      return std::vector<Message>{FakeIntelUcCtGuc::reply_busy(m.fence)};
    };
    const std::vector<uint32_t> m = request(0x0509, {1});
    UcCtReply reply;
    const uint64_t start = rig.time.now_us();
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), &reply) == UcCtStatus::Ok);
    CHECK(reply.data0 == 77 && reply.busy == 2);
    CHECK(rig.time.now_us() - start >= 1'700'000);
    CHECK(rig.ct.credits_available() == 16384 && !rig.ct.broken());
    CHECK(rig.clean());
  }
  {
    // Retry twice, then success: resent after 5 ms and 10 ms.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    int answers = 0;
    rig.model.on_message = [&answers](const Message& m) {
      return std::vector<Message>{++answers <= 2 ? FakeIntelUcCtGuc::reply_retry(m.fence) : FakeIntelUcCtGuc::reply_success(m.fence, 1)};
    };
    const std::vector<uint32_t> m = request(0x0509, {1});
    UcCtReply reply;
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), &reply) == UcCtStatus::Ok);
    CHECK(reply.retries == 2 && reply.data0 == 1);
    CHECK(rig.time.total_delay_us() >= 15'000);
    const std::vector<Message> got = rig.model.received();
    CHECK(got.size() == 3);
    if (got.size() == 3) CHECK(got[0].fence != got[1].fence && got[1].fence != got[2].fence && got[2].hxg == m);
    CHECK(rig.ct.credits_available() == 16384);
  }
  {
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_retry(m.fence)}; };
    const std::vector<uint32_t> m = request(0x0509, {1});
    UcCtReply reply;
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), &reply) == UcCtStatus::RetryExhausted);
    CHECK(reply.retries == 50 && rig.model.received().size() == 51);
    CHECK(rig.ct.credits_available() == 16384 && !rig.ct.broken());
  }
  {
    // No answer: 1 s, then the channel is broken.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message&) { return std::vector<Message>{}; };
    const std::vector<uint32_t> m = request(0x0509, {1});
    const uint64_t start = rig.time.now_us();
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), nullptr) == UcCtStatus::Timeout);
    CHECK(rig.time.now_us() - start >= 1'000'000);
    CHECK(rig.ct.broken() && rig.ct.break_reason() == UcCtBreak::ResponseTimeout);
    CHECK(rig.listener.breaks.size() == 1);
    const std::vector<uint32_t> f = fast(0x1000, {1});
    CHECK(rig.ct.send_fast(view(f), 0) == UcCtStatus::Broken);
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), nullptr) == UcCtStatus::Broken);
    // The answer arriving late changes nothing (the channel is already down), and on_broken is not called again.
    rig.ct.receive();
    CHECK(rig.listener.breaks.size() == 1);
    // enable() starts afresh.
    rig.model.on_message = nullptr;
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    CHECK(!rig.ct.broken());
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), nullptr) == UcCtStatus::Ok);
    CHECK(rig.clean());
  }
}

void test_h2g_wrap() {
  Rig rig(1100);   // i915 layout: a 1024-dword H2G ring
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  // Messages of varying length (2 to 13 dwords), so that each lap leaves old dwords where the next wrap happens: only the zero fill
  // keeps the GuC from reading them as messages.
  auto message = [](uint32_t i) {
    std::vector<uint32_t> params{i};
    for (uint32_t k = 0; k < i % 12; ++k) params.push_back(0x00010000 | k);
    return fast(0x1000, params);
  };
  for (uint32_t i = 0; i < 300; ++i) {
    const std::vector<uint32_t> m = message(i);
    CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::Ok);
  }
  const std::vector<Message> got = rig.model.received();
  CHECK(got.size() == 300);
  bool in_order = got.size() == 300;
  for (uint32_t i = 0; in_order && i < 300; ++i) in_order = got[i].hxg == message(i);
  CHECK(in_order);
  CHECK(rig.ct.counters().wraps >= 2 && rig.model.zero_skips() > 0);
  CHECK(rig.ct.counters().sent == 300);
  CHECK(rig.clean());
}

void test_h2g_full() {
  Rig rig(1100);
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  rig.model.stall(true);
  const std::vector<uint32_t> m = fast(0x1000, {1, 2, 3, 4, 5, 6, 7, 8, 9});   // 11 dwords with the CT header
  uint32_t sent = 0;
  while (rig.ct.send_fast(view(m), 0, UcCtWait::No) == UcCtStatus::Ok) ++sent;
  CHECK(sent == 1023 / 11);
  CHECK(!rig.ct.broken());
  // The GuC catches up after 0.5 s: a waiting sender goes on.
  rig.time.at(500'000, [&rig] { rig.model.resume(); });
  CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::Ok);
  CHECK(!rig.ct.broken() && rig.model.received().size() == sent + 1);
  // Hung for good: 1 s without progress breaks the channel.
  rig.model.stall(true);
  while (rig.ct.send_fast(view(m), 0, UcCtWait::No) == UcCtStatus::Ok) {
  }
  const uint64_t start = rig.time.now_us();
  CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::Broken);
  CHECK(rig.time.now_us() - start >= 1'000'000);
  CHECK(rig.ct.break_reason() == UcCtBreak::NoProgress);
  CHECK(rig.clean());
}

void test_credit_exhaustion() {
  Rig rig(1100);   // 3072 dwords of credit
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  const std::vector<uint32_t> m = fast(0x1001, {1, 1});
  for (int i = 0; i < 12; ++i) CHECK(rig.ct.send_fast(view(m), 256) == UcCtStatus::Ok);
  CHECK(rig.ct.credits_available() == 0);
  CHECK(rig.ct.send_fast(view(m), 4, UcCtWait::No) == UcCtStatus::NoSpace);
  CHECK(rig.ct.send_fast(view(m), 0, UcCtWait::No) == UcCtStatus::Ok);   // a message without an answer needs no credit
  // A 256-dword completion event brings one reservation back; a waiting sender takes it.
  std::vector<uint32_t> payload(254, 0xAB);
  rig.time.at(300'000, [&rig, payload] { (void)rig.model.post(FakeIntelUcCtGuc::event(0x1002, payload)); });
  CHECK(rig.ct.send_fast(view(m), 256) == UcCtStatus::Ok);
  CHECK(rig.ct.credits_available() == 0 && rig.listener.event_count() == 1);
  CHECK(rig.clean());
}

void test_g2h_wrap() {
  Rig rig(1100);   // a 4096-dword G2H ring
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  uint32_t posted = 0;
  for (uint32_t round = 0; round < 20; ++round) {
    for (uint32_t i = 0; i < 5; ++i) {
      std::vector<uint32_t> payload(100, posted);
      payload[99] = ~posted;
      CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8002, payload, posted & 0xFFF)));
      ++posted;
    }
    rig.ct.receive();
  }
  CHECK(rig.listener.event_count() == posted);
  bool good = rig.listener.event_count() == posted;
  for (uint32_t i = 0; good && i < posted; ++i) {
    const Listener::Event& e = rig.listener.events[i];
    good = e.action == 0x8002 && e.data0 == (i & 0xFFF) && e.payload.size() == 100 && e.payload[0] == i && e.payload[99] == ~i;
  }
  CHECK(good);
  CHECK(!rig.ct.broken() && rig.clean());
}

void test_broken_conditions() {
  auto broken_by = [](auto&& damage, UcCtBreak expected) {
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    damage(rig);
    rig.ct.receive();
    CHECK(rig.ct.broken());
    CHECK(rig.ct.break_reason() == expected);
    CHECK(rig.listener.breaks.size() == 1);
    rig.ct.receive();
    const std::vector<uint32_t> m = fast(0x1000, {1});
    CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::Broken);
    CHECK(rig.listener.breaks.size() == 1);
  };
  broken_by([](Rig& rig) { rig.model.poke_g2h_descriptor(2, 1); }, UcCtBreak::DescriptorStatus);
  broken_by([](Rig& rig) { rig.model.poke_g2h_descriptor(2, 4); }, UcCtBreak::DescriptorStatus);
  broken_by([](Rig& rig) { rig.model.poke_g2h_descriptor(1, 32768); }, UcCtBreak::BadIndex);
  broken_by([](Rig& rig) { rig.model.post_raw({0x0000000A, 0x90001002, 1}); }, UcCtBreak::BadLength);
  broken_by([](Rig& rig) { rig.model.post_raw({0x00001001, 0x90008003}); }, UcCtBreak::BadFormat);
  broken_by([](Rig& rig) { rig.model.post_raw({0x00000001, 0x10008003}); }, UcCtBreak::BadOrigin);
  broken_by([](Rig& rig) { rig.model.post_raw({0x00000001, 0x80000509}); }, UcCtBreak::BadType);
  broken_by([](Rig& rig) { rig.model.post_raw({0x00000001, 0xA0000509}); }, UcCtBreak::BadType);
  broken_by([](Rig& rig) { (void)rig.model.post(FakeIntelUcCtGuc::reply_success(5, 0)); }, UcCtBreak::UntrackedFence);
  broken_by([](Rig& rig) { (void)rig.model.post(FakeIntelUcCtGuc::reply_success(0x8001, 0)); }, UcCtBreak::UntrackedFence);
  broken_by([](Rig& rig) { (void)rig.model.post(FakeIntelUcCtGuc::reply_busy(0x8001)); }, UcCtBreak::UntrackedFence);
  {
    // A stale "disabled" bit alone is not a fault; an empty CT header is skipped.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.poke_g2h_descriptor(2, kCtStatusDisabled);
    rig.model.post_raw({0});
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8003)));
    rig.ct.receive();
    CHECK(!rig.ct.broken() && rig.listener.event_count() == 1 && rig.ct.counters().skipped == 1);
  }
  {
    // An H2G head outside the ring: the overflow bit goes into the descriptor and the channel stops.
    Rig rig(1100);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.stall(true);
    rig.model.poke_h2g_descriptor(0, 5000);
    const std::vector<uint32_t> m = fast(0x1000, {1, 2, 3, 4, 5, 6, 7, 8, 9});
    UcCtStatus status = UcCtStatus::Ok;
    for (int i = 0; i < 200 && status == UcCtStatus::Ok; ++i) status = rig.ct.send_fast(view(m), 0, UcCtWait::No);
    CHECK(status == UcCtStatus::Broken && rig.ct.break_reason() == UcCtBreak::BadIndex);
    CHECK((rig.model.h2g_descriptor(2) & kCtStatusOverflow) != 0);
    CHECK(rig.listener.breaks.size() == 1);
  }
}

void test_disable() {
  {
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    CHECK(rig.ct.disable(true) == UcCtStatus::Ok);
    CHECK(!rig.ct.enabled() && !rig.model.enabled() && rig.model.control_calls(0) == 1);
    const std::vector<uint32_t> m = fast(0x1000, {1});
    CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::NotEnabled);
    CHECK(rig.ct.disable(true) == UcCtStatus::Ok);   // already down: nothing sent
    CHECK(rig.model.control_calls(0) == 1);
    rig.ct.release();
    CHECK(rig.ggtt.live() == 0 && rig.clean());
  }
  {
    // The GuC is dead: disable without telling it.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    CHECK(rig.ct.disable(false) == UcCtStatus::Ok);
    CHECK(rig.model.control_calls(0) == 0 && !rig.ct.enabled());
  }
  {
    // CONTROL_CTB(0) refused over MMIO: reported, the channel is down anyway.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{0xE0000030}; };
    CHECK(rig.ct.disable(true) == UcCtStatus::RegisterFailed);
    CHECK(!rig.ct.enabled());
  }
  {
    // A request waiting for its answer ends when the channel goes down.
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message&) { return std::vector<Message>{}; };
    rig.time.at(300'000, [&rig] { (void)rig.ct.disable(false); });
    const std::vector<uint32_t> m = request(0x0509, {1});
    CHECK(rig.ct.send_blocking(view(m), ArrayView<uint32_t>(), nullptr) == UcCtStatus::NotEnabled);
    CHECK(!rig.ct.broken());
  }
}

void test_stop_restart() {
  {
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message&) { return std::vector<Message>{}; };   // the completion event comes later
    // SCHED_CONTEXT_MODE_SET holds 4 dwords of credit until SCHED_CONTEXT_MODE_DONE: nothing may stop meanwhile.
    const std::vector<uint32_t> mode = fast(0x1001, {7, 1});
    CHECK(rig.ct.send_fast(view(mode), 4) == UcCtStatus::Ok);
    CHECK(rig.ct.stop() == UcCtStatus::Busy && rig.ct.enabled() && !rig.ct.stopped());
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {7, 1})));
    rig.ct.receive();
    CHECK(rig.ct.credits_available() == rig.ct.credits_total());
    CHECK(rig.ct.stop() == UcCtStatus::Ok && !rig.ct.enabled() && rig.ct.stopped());
    CHECK(rig.ct.stop() == UcCtStatus::NotEnabled);
    const std::vector<uint32_t> m = fast(0x1000, {1, 2, 3});
    CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::NotEnabled);
    CHECK(rig.model.enabled() && rig.model.control_calls(0) == 0);   // the GuC was not told
    // Events the GuC posts while the host is stopped stay in the G2H ring and are read after the restart.
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {9, 0})));
    // Garbage left in the H2G ring (the contents are not kept across the suspend) is cleared by restart().
    const uint32_t head = rig.model.h2g_descriptor(0);
    uint8_t* ring = rig.ggtt.at(rig.model.h2g_ring_ggtt(), rig.model.h2g_size());
    CHECK(ring != nullptr);
    if (ring) ring[rig.model.h2g_size() - 1] = 0x5A;
    CHECK(rig.ct.restart() == UcCtStatus::Ok && rig.ct.enabled() && !rig.ct.stopped());
    bool zero = ring != nullptr;
    for (uint32_t i = 0; ring && i < rig.model.h2g_size(); ++i) zero = zero && ring[i] == 0;
    CHECK(zero);
    CHECK(rig.model.h2g_descriptor(1) == head);   // the tail moved to the GuC's head
    CHECK(rig.ct.send_fast(view(m), 0) == UcCtStatus::Ok);
    rig.ct.receive();
    CHECK(rig.listener.event_count() == 2);
    const std::vector<Message> got = rig.model.received();
    CHECK(got.size() == 2 && got.back().hxg == m);
    CHECK(rig.ct.restart() == UcCtStatus::NotEnabled);   // not stopped
    CHECK(!rig.ct.broken() && rig.clean());
  }
  {
    // Disabling a stopped channel tells the GuC (it is still registered there).
    Rig rig(1270);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    CHECK(rig.ct.stop() == UcCtStatus::Ok);
    CHECK(rig.ct.disable(true) == UcCtStatus::Ok && rig.model.control_calls(0) == 1 && !rig.ct.stopped());
    CHECK(rig.ct.restart() == UcCtStatus::NotEnabled);
  }
  {
    // A head outside the ring on restart: broken, overflow flagged.
    Rig rig(1100);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    CHECK(rig.ct.stop() == UcCtStatus::Ok);
    rig.model.poke_h2g_descriptor(0, 5000);
    CHECK(rig.ct.restart() == UcCtStatus::Broken && rig.ct.break_reason() == UcCtBreak::BadIndex && !rig.ct.stopped());
    CHECK((rig.model.h2g_descriptor(2) & kCtStatusOverflow) != 0 && rig.listener.breaks.size() == 1);
  }
  {
    // Neither works before enable().
    Rig rig(1270);
    CHECK(rig.ct.stop() == UcCtStatus::NotEnabled && rig.ct.restart() == UcCtStatus::NotEnabled);
    CHECK(uc_ct_status_name(UcCtStatus::Busy) != nullptr);
  }
}

void test_threads() {
  // On the host's clock: see FakeIntelUcRealTime.hpp for why the shared fake clock cannot time several pollers and a drainer.
  Rig rig(1270, false, Clock::Real);
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  rig.model.on_message = [](const Message& m) {
    const uint32_t type = m.hxg[0] >> 28 & 7;
    if (type == 0) return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, m.hxg[1] + 1, {m.hxg[1] * 3})};
    // SCHED_CONTEXT_MODE_SET completes with SCHED_CONTEXT_MODE_DONE (4 dwords).
    return std::vector<Message>{FakeIntelUcCtGuc::event(0x1002, {m.hxg[1], m.hxg[2]})};
  };
  constexpr uint32_t kBlockingThreads = 4, kBlocking = 100, kFastThreads = 2, kFast = 200;
  std::atomic<uint32_t> wrong{0};
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kBlockingThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kBlocking; ++i) {
        const uint32_t value = t * 10000 + i;
        const std::vector<uint32_t> m = request(0x0509, {value});
        uint32_t out[1] = {};
        UcCtReply reply;
        if (rig.ct.send_blocking(view(m), ArrayView<uint32_t>(out, 1), &reply) != UcCtStatus::Ok || reply.data0 != value + 1 || out[0] != value * 3)
          wrong.fetch_add(1);
      }
    });
  }
  for (uint32_t t = 0; t < kFastThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kFast; ++i) {
        const std::vector<uint32_t> m = fast(0x1001, {t * 10000 + i, 1});
        if (rig.ct.send_fast(view(m), 4) != UcCtStatus::Ok) wrong.fetch_add(1);
      }
    });
  }
  std::thread receiver([&] {
    while (!done.load()) rig.ct.receive();
  });
  for (std::thread& t : threads) t.join();
  done.store(true);
  receiver.join();
  rig.ct.receive();
  CHECK(wrong.load() == 0);
  CHECK(rig.listener.event_count() == kFastThreads * kFast);
  CHECK(rig.ct.credits_available() == rig.ct.credits_total());
  CHECK(!rig.ct.broken());
  if (rig.ct.broken()) printf("  broken: reason %u\n", static_cast<unsigned>(rig.ct.break_reason()));
  CHECK(rig.ct.counters().sent == kBlockingThreads * kBlocking + kFastThreads * kFast);
  CHECK(rig.clean());
}

}  // namespace

int main() {
  test_geometry();
  test_enable_xe();
  test_enable_i915();
  test_enable_failures();
  test_fast_request_and_credit();
  test_fast_failure();
  test_blocking();
  test_h2g_wrap();
  test_h2g_full();
  test_credit_exhaustion();
  test_g2h_wrap();
  test_broken_conditions();
  test_disable();
  test_stop_restart();
  test_threads();
  if (g_failed) {
    printf("IntelUcCtTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcCtTest: all passed\n");
  return 0;
}
