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

// Multithreaded host test of the Cloud AI 100 MHI host controller (docs/Hardware/Qualcomm/CloudAi100.md 7.6, 8.1-8.3; status item I5) with real
// threads (tests/HostThreads.cpp) against the thread-safe MHI model: one thread runs event passes without pause, two threads queue messages on
// the same uplink, one posts receive buffers on its downlink while the device echoes every message, and one starts and resets other channel
// pairs over and over (commands, which run their own event passes, against the event thread: the lock order command -> event -> ring). Checked:
// every queued element completes exactly once with its cookie, every echoed message arrives in a posted buffer exactly once, no element is lost
// or doubled across the channel resets, the resets hand back every pending receive buffer as Invalid, and the model saw no protocol violation.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "FakeQcomAicBench.hpp"

using namespace hardware::qcom_aic;
namespace driver = hardware::driver;
using drivertest::QcomAicBench;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kUp = 2, kDown = 3;   // the Sahara pair: present on every family
constexpr uint32_t kMessagesPerSender = 3000;
constexpr uint32_t kMessageBytes = 64;
constexpr uint32_t kChurnPairs[] = {12, 14, 20};

// Records every completion (from the event pass: whichever thread runs it).
struct Recorder final : IQcomAicChannelClient {
  std::mutex mutex;
  std::multiset<uint64_t> sent, received, dropped;
  std::atomic<uint32_t> receive_completions{0}, churn_invalid{0}, other{0};
  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (channel == kUp && (code == CompletionCode::Eot || code == CompletionCode::Success)) {
      sent.insert(cookie);
      return;
    }
    if (channel == kDown && code == CompletionCode::Eot && bytes == kMessageBytes) {
      received.insert(cookie);
      receive_completions.fetch_add(1);
      return;
    }
    if (channel == kDown && code == CompletionCode::Invalid) {
      dropped.insert(cookie);
      return;
    }
    if (channel != kUp && channel != kDown && code == CompletionCode::Invalid) {
      churn_invalid.fetch_add(1);
      return;
    }
    other.fetch_add(1);
  }
};

void test_concurrent_traffic() {
  QcomAicBench b;
  Recorder recorder;
  b.router.bind(kUp, &recorder);
  for (uint32_t pair : kChurnPairs) b.router.bind(pair, &recorder);
  // The device echoes every uplink message on the downlink (with the model's lock held: send() is re-entrant).
  std::atomic<uint32_t> echoed{0}, echo_dropped{0};
  b.model.on_message = [&](uint32_t channel, const std::vector<uint8_t>& message) {
    if (channel != kUp) return;
    if (b.model.send(kDown, message)) {
      echoed.fetch_add(1);
    } else {
      echo_dropped.fetch_add(1);   // no receive buffer posted at that moment: the device drops it (the test counts it)
    }
  };
  CHECK(b.up({kUp}));
  if (g_failed) return;

  // One uplink buffer per sender (the device copies the message at the doorbell), receive buffers in a pool.
  driver::DmaBuffer tx[2];
  for (driver::DmaBuffer& buffer : tx) CHECK(buffer.allocate(b.arena, kMessageBytes));
  constexpr uint32_t kReceiveBuffers = 64;
  driver::DmaBuffer rx[kReceiveBuffers];
  for (driver::DmaBuffer& buffer : rx) CHECK(buffer.allocate(b.arena, 4096));
  if (g_failed) return;

  std::atomic<bool> stop{false};
  std::atomic<uint32_t> event_passes{0}, queue_full{0}, churn_rounds{0}, churn_errors{0}, queue_errors{0};
  std::thread events([&] {
    while (!stop.load()) {
      (void)b.mhi.process_events();
      event_passes.fetch_add(1);
      std::this_thread::yield();
    }
  });
  std::thread receiver([&] {
    // Keeps every receive buffer posted: a buffer comes back (received or dropped), it goes out again with a new cookie.
    uint64_t next = 1;
    std::vector<uint64_t> cookie_of(kReceiveBuffers, 0);
    for (uint32_t i = 0; i < kReceiveBuffers; ++i) {
      const QcomAicMhi::Buffer buffer{rx[i].bus(), 4096, (uint64_t{i} << 32) | next++};
      if (b.mhi.post_receive(kDown, buffer) == MhiStatus::Ok) cookie_of[i] = buffer.cookie;
    }
    while (!stop.load()) {
      for (uint32_t i = 0; i < kReceiveBuffers; ++i) {
        bool back = false;
        {
          std::lock_guard<std::mutex> guard(recorder.mutex);
          back = cookie_of[i] != 0 && (recorder.received.count(cookie_of[i]) || recorder.dropped.count(cookie_of[i]));
        }
        if (!back && cookie_of[i] != 0) continue;
        const QcomAicMhi::Buffer buffer{rx[i].bus(), 4096, (uint64_t{i} << 32) | next++};
        cookie_of[i] = b.mhi.post_receive(kDown, buffer) == MhiStatus::Ok ? buffer.cookie : 0;
      }
      std::this_thread::yield();
    }
  });
  std::thread churn([&] {
    while (!stop.load()) {
      for (uint32_t pair : kChurnPairs) {
        if (b.mhi.start_pair(pair) != MhiStatus::Ok) churn_errors.fetch_add(1);
        // A receive buffer on the downlink that the reset must hand back.
        static_cast<void>(b.mhi.post_receive(pair + 1, QcomAicMhi::Buffer{rx[0].bus(), 64, 0xc000 + pair}));
        if (b.mhi.reset_channel(pair) != MhiStatus::Ok || b.mhi.reset_channel(pair + 1) != MhiStatus::Ok) churn_errors.fetch_add(1);
      }
      churn_rounds.fetch_add(1);
    }
  });
  auto sender = [&](uint32_t which) {
    const QcomAicMhi::Buffer base{tx[which].bus(), kMessageBytes, 0};
    for (uint32_t n = 0; n < kMessagesPerSender; ++n) {
      QcomAicMhi::Buffer buffer = base;
      buffer.cookie = (uint64_t{which + 1} << 40) | n;
      for (;;) {
        const MhiStatus status = b.mhi.queue(kUp, ArrayView<const QcomAicMhi::Buffer>(&buffer, 1));
        if (status == MhiStatus::Ok) break;
        if (status != MhiStatus::RingFull) {
          queue_errors.fetch_add(1);
          break;
        }
        queue_full.fetch_add(1);
        std::this_thread::yield();   // the event thread frees elements
      }
    }
  };
  std::thread sender_a(sender, 0), sender_b(sender, 1);
  sender_a.join();
  sender_b.join();
  // Let the event thread drain what is left, then stop the others.
  for (int i = 0; i < 2000; ++i) {
    {
      std::lock_guard<std::mutex> guard(recorder.mutex);
      if (recorder.sent.size() == 2 * kMessagesPerSender) break;
    }
    std::this_thread::yield();
  }
  stop.store(true);
  events.join();
  receiver.join();
  churn.join();
  (void)b.pump();

  CHECK(queue_errors.load() == 0 && churn_errors.load() == 0);
  CHECK(event_passes.load() > 0 && churn_rounds.load() > 0);
  {
    std::lock_guard<std::mutex> guard(recorder.mutex);
    // Every uplink element completed exactly once, with its own cookie.
    CHECK(recorder.sent.size() == 2 * kMessagesPerSender);
    for (uint32_t which = 0; which < 2; ++which)
      for (uint32_t n = 0; n < kMessagesPerSender; ++n) CHECK(recorder.sent.count((uint64_t{which + 1} << 40) | n) == 1);
    // Every echo the device delivered completed exactly once; no buffer both received and dropped.
    CHECK(recorder.received.size() == echoed.load() && echoed.load() + echo_dropped.load() == 2 * kMessagesPerSender);
    for (uint64_t cookie : recorder.received) CHECK(recorder.received.count(cookie) == 1 && recorder.dropped.count(cookie) == 0);
    // The resets handed back what was posted on the churned downlinks.
    CHECK(recorder.churn_invalid.load() > 0 && recorder.other.load() == 0);
  }
  CHECK(echoed.load() > 0);
  CHECK(b.clean(__LINE__));
  printf("  %u event passes, %u churn rounds, %u ring-full retries, %u echoes, %u dropped by the device\n", event_passes.load(), churn_rounds.load(),
         queue_full.load(), echoed.load(), echo_dropped.load());
}

// Channel teardown racing the event pass: power_down() while completions are being processed hands every pending element back exactly once.
void test_power_down_against_events() {
  for (int round = 0; round < 20; ++round) {
    QcomAicBench b;
    Recorder recorder;
    b.router.bind(kUp, &recorder);
    CHECK(b.up({kUp}));
    driver::DmaBuffer rx;
    CHECK(rx.allocate(b.arena, 4096));
    std::vector<uint64_t> posted;
    for (uint64_t n = 1; n <= 16; ++n)
      if (b.mhi.post_receive(kDown, QcomAicMhi::Buffer{rx.bus(), 4096, n}) == MhiStatus::Ok) posted.push_back(n);
    std::atomic<bool> stop{false};
    std::thread device([&] {
      std::vector<uint8_t> message(kMessageBytes, static_cast<uint8_t>(round));
      while (!stop.load()) {
        (void)b.model.send(kDown, message);
        std::this_thread::yield();
      }
    });
    std::thread events([&] {
      while (!stop.load()) (void)b.mhi.process_events();
    });
    std::this_thread::sleep_for(std::chrono::microseconds(200 + 50 * round));
    CHECK(b.mhi.power_down() == MhiStatus::Ok);
    stop.store(true);
    device.join();
    events.join();
    std::lock_guard<std::mutex> guard(recorder.mutex);
    // Each posted buffer came back once: received or dropped, never both, never twice.
    CHECK(recorder.received.size() + recorder.dropped.size() == posted.size());
    for (uint64_t n : posted) CHECK(recorder.received.count(n) + recorder.dropped.count(n) == 1);
    CHECK(b.clean(__LINE__));
    if (g_failed) return;
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_concurrent_traffic();
  test_power_down_against_events();
  if (g_failed) {
    printf("QcomAicMhiThreadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicMhiThreadTest: all passed\n");
  return 0;
}
