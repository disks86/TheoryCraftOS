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

// Multithreaded host test of the Cloud AI 100 data path (docs/Hardware/Qualcomm/CloudAi100.md 6.4, 10.2.5, 10.7, 14.3, 14.4, 15.4, 17) with real
// threads (tests/HostThreads.cpp) against the thread-safe DMA Bridge model (tests/FakeQcomAicDbc.hpp) running on its own thread:
//
// - Traffic: four submitters on three DBCs (two share DBC 0 and its four-element queue, so they meet a full queue and retry), each sending two
//   buffer objects to the card in one EXECUTE and reading the data back with a third, while the interrupt's fast routine runs on the device
//   thread (from the model's MSI), the thread part (service()) and the polled path (poll()) each run on a thread of their own, and every WAIT
//   also drains by itself: four consumers of the same response queues. Checked: every submission completes with Ok, every byte comes back,
//   every response the device wrote is matched exactly once (no unmatched, failed or lost response), nothing is left in flight, the model saw no
//   protocol violation.
// - Teardown races: two submitters keep a DBC busy while the main thread takes it away, by DEACTIVATE (disable, the device lets go, release)
//   or by a subsystem restart (the device stops, BEFORE_SHUTDOWN), at a different moment in each round. Checked: every WAIT ends with Ok or the
//   teardown's status (NoPermission, Pipe), never a timeout; every Ok carried its data; the queue memory is freed under the consumers without a
//   sanitizer report; after AFTER_POWER_UP the DBC is activated again and carries traffic.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeQcomAicDbc.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"

using namespace hardware::qcom_aic;
using drivertest::DmaArena;
using drivertest::FakeQcomAicDbc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kClient = 7;

// The host's clock: WAIT's timeout and the polling delays need real time with real threads.
class RealTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

std::vector<uint8_t> pattern(size_t n, uint32_t seed) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed * 31 + i * 7 + (i >> 8));
  return v;
}

dbc::Slice slice(uint64_t offset, uint64_t size, uint64_t dev_addr) {
  dbc::Slice s;
  s.offset = offset;
  s.size = size;
  s.dev_addr = dev_addr;
  return s;
}

struct Bench {
  DmaArena arena;
  RealTime time;
  FakeQcomAicDbc model{arena};
  QcomAicDataPath dp;
  std::atomic<uint32_t> interrupts{0};
  Bench() : dp(model.regs, time, arena, false) {
    model.auto_run = false;   // the device runs on its own thread
    // The shared vector's fast routine, on the device thread (no driver lock is held there).
    model.on_msi = [this](uint32_t) {
      if (dp.interrupt()) interrupts.fetch_add(1);
    };
    dp.set_online(true);
  }
  bool activate(uint32_t dbc_id, uint32_t elements) {
    hardware::driver::DmaBuffer queue;
    dbc::QueueLayout layout;
    if (dp.allocate_queue(elements, &queue, &layout) != DataStatus::Ok) return false;
    const uint64_t bus = queue.bus();
    if (dp.install(dbc_id, kClient, static_cast<hardware::driver::DmaBuffer&&>(queue), layout) != DataStatus::Ok) return false;
    model.configure(dbc_id, bus, elements, layout.response_offset);
    return true;
  }
  QcomAicBufferObject* bo(uint64_t bytes) {
    QcomAicBufferObject* b = nullptr;
    return dp.create_bo(kClient, bytes, &b) == DataStatus::Ok ? b : nullptr;
  }
  bool clean(int line) {
    if (model.violations.empty() && model.regs.violations().empty()) return true;
    printf("FAILED line %d: DBC model violations:\n", line);
    for (const auto& v : model.violations) printf("  %s\n", v.c_str());
    for (const auto& v : model.regs.violations()) printf("  %s\n", v.c_str());
    return false;
  }
};

// The device, the thread part of the interrupt and the polled path, each on a thread until stopped.
class Engines {
 public:
  explicit Engines(Bench& b) : b_(b) {
    device_ = std::thread([this] {
      while (!stop_.load()) {
        b_.model.run();
        std::this_thread::sleep_for(std::chrono::microseconds(20));   // a device slower than the host: queues fill up
      }
    });
    service_ = std::thread([this] {
      while (!stop_.load()) {
        b_.dp.service();
        services_.fetch_add(1);
        std::this_thread::yield();
      }
    });
    poller_ = std::thread([this] {
      while (!stop_.load()) {
        b_.dp.poll();
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
    });
  }
  ~Engines() { stop(); }
  void stop() {
    if (stop_.exchange(true)) return;
    device_.join();
    service_.join();
    poller_.join();
  }
  uint32_t services() const { return services_.load(); }

 private:
  Bench& b_;
  std::atomic<bool> stop_{false};
  std::atomic<uint32_t> services_{0};
  std::thread device_, service_, poller_;
};

// --------------------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kWorkers = 4;
constexpr uint32_t kIterations = 150;
constexpr uint64_t kBytes = 3 * 4096;

void test_concurrent_traffic() {
  Bench b;
  const uint32_t dbc_of[kWorkers] = {0, 0, 1, 2};
  CHECK(b.activate(0, 4));    // three usable elements for two submitters of up to three each: they meet a full queue
  CHECK(b.activate(1, 16));
  CHECK(b.activate(2, 16));
  struct Work {
    QcomAicBufferObject* out = nullptr;   // two slices to the card
    QcomAicBufferObject* aux = nullptr;   // one slice to a scratch area, in the same EXECUTE
    QcomAicBufferObject* in = nullptr;    // the data back from the card
    uint64_t card = 0;
  } work[kWorkers];
  for (uint32_t w = 0; w < kWorkers; ++w) {
    Work& k = work[w];
    k.card = 0x10000 + uint64_t{w} * 0x10000;
    k.out = b.bo(kBytes);
    k.aux = b.bo(4096);
    k.in = b.bo(kBytes);
    CHECK(k.out && k.aux && k.in);
    if (g_failed) return;
    const dbc::Slice two[2] = {slice(0, 8192, k.card), slice(8192, 4096, k.card + 0x2000)};
    const dbc::Slice scratch = slice(0, 4096, k.card + 0x8000);
    const dbc::Slice back = slice(0, kBytes, k.card);
    CHECK(b.dp.attach_slices(kClient, k.out, dbc_of[w], dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(two, 2)) == DataStatus::Ok);
    CHECK(b.dp.attach_slices(kClient, k.aux, dbc_of[w], dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&scratch, 1)) == DataStatus::Ok);
    CHECK(b.dp.attach_slices(kClient, k.in, dbc_of[w], dbc::Direction::FromDevice, ArrayView<const dbc::Slice>(&back, 1)) == DataStatus::Ok);
  }
  if (g_failed) return;

  std::atomic<uint32_t> retries{0}, errors{0}, mismatches{0}, round_trips{0};
  Engines engines(b);
  auto submit = [&](uint32_t dbc_id, ArrayView<const ExecuteEntry> entries) {
    for (;;) {
      const DataStatus status = b.dp.execute(kClient, dbc_id, entries);
      if (status == DataStatus::Ok) return true;
      if (status != DataStatus::TryAgain) {
        printf("  execute on DBC %u: %s\n", dbc_id, data_status_name(status));
        return false;
      }
      retries.fetch_add(1);
      std::this_thread::yield();   // the device and the consumers free elements
    }
  };
  auto worker = [&](uint32_t w) {
    const Work& k = work[w];
    const uint32_t dbc_id = dbc_of[w];
    std::vector<uint8_t> got(kBytes);
    for (uint32_t n = 0; n < kIterations; ++n) {
      const std::vector<uint8_t> data = pattern(kBytes, w * 1000 + n);
      const std::vector<uint8_t> extra = pattern(4096, w * 1000 + n + 500);
      if (!k.out->write(0, ConstByteView(data.data(), data.size())) || !k.aux->write(0, ConstByteView(extra.data(), extra.size()))) {
        errors.fetch_add(1);
        return;
      }
      const ExecuteEntry both[2] = {{k.out, 0}, {k.aux, 0}};
      if (!submit(dbc_id, ArrayView<const ExecuteEntry>(both, 2))) {
        errors.fetch_add(1);
        return;
      }
      const DataStatus a = b.dp.wait(kClient, k.out, dbc_id, 0), c = b.dp.wait(kClient, k.aux, dbc_id, 0);
      if (a != DataStatus::Ok || c != DataStatus::Ok) {
        printf("  worker %u wait: %s %s\n", w, data_status_name(a), data_status_name(c));
        errors.fetch_add(1);
        return;
      }
      const ExecuteEntry back{k.in, 0};
      if (!submit(dbc_id, ArrayView<const ExecuteEntry>(&back, 1))) {
        errors.fetch_add(1);
        return;
      }
      const DataStatus r = b.dp.wait(kClient, k.in, dbc_id, 0);
      if (r != DataStatus::Ok) {
        printf("  worker %u read-back wait: %s\n", w, data_status_name(r));
        errors.fetch_add(1);
        return;
      }
      if (!k.in->read(0, ByteView(got.data(), got.size())) || got != data || b.model.card_read(k.card + 0x8000, 4096) != extra)
        mismatches.fetch_add(1);
      round_trips.fetch_add(1);
    }
  };
  std::vector<std::thread> threads;
  for (uint32_t w = 0; w < kWorkers; ++w) threads.emplace_back(worker, w);
  for (std::thread& t : threads) t.join();
  engines.stop();

  CHECK(errors.load() == 0 && mismatches.load() == 0);
  CHECK(round_trips.load() == kWorkers * kIterations);
  // Responses per iteration: two (out's slices) + one (aux) + one (in).
  const QcomAicDataPath::Stats stats = b.dp.stats();
  uint32_t completions = 0;
  for (const auto& seen : b.model.seen) completions += (seen.cmd & 0x10) ? 1 : 0;
  CHECK(stats.responses == kWorkers * kIterations * 4 && completions == stats.responses);
  CHECK(stats.unmatched_responses == 0 && stats.failed_responses == 0 && stats.bad_pointers == 0 && stats.link_down == 0);
  // Every queue empty on both sides: the device consumed every request (REQHP == REQTP), the host every response (RSPHP == RSPTP).
  for (uint32_t i = 0; i < 3; ++i) {
    const uint64_t w = FakeQcomAicDbc::window(i);
    CHECK(b.dp.in_flight(i) == 0);
    CHECK(b.model.regs.peek(w + FakeQcomAicDbc::kReqhp) == b.model.regs.peek(w + FakeQcomAicDbc::kReqtp));
    CHECK(b.model.regs.peek(w + FakeQcomAicDbc::kRsphp) == b.model.regs.peek(w + FakeQcomAicDbc::kRsptp));
  }
  CHECK(!b.dp.busy());
  CHECK(retries.load() > 0);   // the shared four-element queue was full at times
  CHECK(b.model.late_writes == 0);
  CHECK(b.clean(__LINE__));
  printf("  %u round trips, %u full-queue retries, %u MSIs noted by the fast routine, %u service passes\n", round_trips.load(), retries.load(),
         b.interrupts.load(), engines.services());
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kRaceDbc = 4;
constexpr uint32_t kRaceRounds = 24;

struct RaceTally {
  std::atomic<uint32_t> ok{0}, no_permission{0}, pipe{0}, other{0}, bad_data{0}, aborted_waits{0};
  void count(DataStatus status) {
    switch (status) {
      case DataStatus::Ok: ok.fetch_add(1); break;
      case DataStatus::NoPermission: no_permission.fetch_add(1); break;
      case DataStatus::Pipe: pipe.fetch_add(1); break;
      default:
        printf("  unexpected status %s\n", data_status_name(status));
        other.fetch_add(1);
        break;
    }
  }
};

// A submitter that sends one buffer object again and again until its DBC is taken away (execute or wait returns the teardown's status).
void race_submitter(Bench& b, QcomAicBufferObject* bo, uint64_t card, uint32_t seed, RaceTally& tally) {
  for (uint32_t n = 0;; ++n) {
    const std::vector<uint8_t> data = pattern(4096, seed + n);
    if (!bo->write(0, ConstByteView(data.data(), data.size()))) {
      tally.other.fetch_add(1);
      return;
    }
    const ExecuteEntry entry{bo, 0};
    DataStatus status;
    while ((status = b.dp.execute(kClient, kRaceDbc, ArrayView<const ExecuteEntry>(&entry, 1))) == DataStatus::TryAgain) std::this_thread::yield();
    if (status != DataStatus::Ok) {
      // A BO the teardown detached (BadArgument would mean the driver lost track of it): only the teardown's own status is allowed.
      tally.count(status);
      return;
    }
    status = b.dp.wait(kClient, bo, kRaceDbc, 2000);
    tally.count(status);
    if (status != DataStatus::Ok) {
      tally.aborted_waits.fetch_add(1);   // the teardown crossed a submission in flight
      return;
    }
    if (b.model.card_read(card, 4096) != data) tally.bad_data.fetch_add(1);
  }
}

void test_teardown_races() {
  uint32_t released_rounds = 0, ssr_rounds = 0, completed = 0, aborted_waits = 0;
  for (uint32_t round = 0; round < kRaceRounds; ++round) {
    const bool ssr = (round & 1) != 0;
    Bench b;
    CHECK(b.activate(kRaceDbc, 4));
    QcomAicBufferObject* bo[2] = {b.bo(4096), b.bo(4096)};
    CHECK(bo[0] && bo[1]);
    if (g_failed) return;
    for (uint32_t i = 0; i < 2; ++i) {
      const dbc::Slice s = slice(0, 4096, 0x1000 + 0x1000 * i);
      CHECK(b.dp.attach_slices(kClient, bo[i], kRaceDbc, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
    }
    RaceTally tally;
    {
      Engines engines(b);
      std::thread a(race_submitter, std::ref(b), bo[0], 0x1000, round * 100, std::ref(tally));
      std::thread c(race_submitter, std::ref(b), bo[1], 0x2000, round * 100 + 50, std::ref(tally));
      std::this_thread::sleep_for(std::chrono::microseconds(1000 + 400 * round));
      if (ssr) {
        // 15.4: the subsystem goes down (the device stops using the queue), then the host hears BEFORE_SHUTDOWN.
        b.model.deconfigure(kRaceDbc);
        b.dp.set_ssr_state(kRaceDbc, DbcState::BeforeShutdown);
        CHECK(b.dp.state(kRaceDbc) == DbcState::BeforeShutdown && b.dp.under_ssr(kRaceDbc));
      } else {
        // 10.2.5: DEACTIVATE (no new submissions), the device answers and lets go of the queue, the host frees it.
        CHECK(b.dp.disable(kRaceDbc, kClient));
        b.model.deconfigure(kRaceDbc);
        b.dp.release(kRaceDbc);
        CHECK(b.dp.state(kRaceDbc) == DbcState::Idle);
      }
      a.join();
      c.join();
      engines.stop();
    }
    CHECK(tally.other.load() == 0 && tally.bad_data.load() == 0);
    completed += tally.ok.load();
    aborted_waits += tally.aborted_waits.load();
    // Each submitter ended with the teardown's status, and only with that one.
    if (ssr) {
      CHECK(tally.pipe.load() == 2 && tally.no_permission.load() == 0);
      ++ssr_rounds;
    } else {
      CHECK(tally.no_permission.load() == 2 && tally.pipe.load() == 0);
      ++released_rounds;
    }
    CHECK(!b.dp.has_queue(kRaceDbc) && b.dp.in_flight(kRaceDbc) == 0 && !b.dp.busy());
    // A submission after the teardown is refused without touching the device.
    const ExecuteEntry entry{bo[0], 0};
    CHECK(b.dp.execute(kClient, kRaceDbc, ArrayView<const ExecuteEntry>(&entry, 1)) == (ssr ? DataStatus::Pipe : DataStatus::NoPermission));
    if (ssr) {
      b.dp.set_ssr_state(kRaceDbc, DbcState::AfterPowerUp);
      CHECK(b.dp.state(kRaceDbc) == DbcState::Idle && !b.dp.under_ssr(kRaceDbc));
    }
    // The DBC carries traffic again after it is activated anew (the BOs were detached by the teardown).
    CHECK(b.activate(kRaceDbc, 4));
    const dbc::Slice s = slice(0, 4096, 0x3000);
    CHECK(b.dp.attach_slices(kClient, bo[0], kRaceDbc, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
    const std::vector<uint8_t> data = pattern(4096, 77 + round);
    CHECK(bo[0]->write(0, ConstByteView(data.data(), data.size())));
    {
      Engines engines(b);
      CHECK(b.dp.execute(kClient, kRaceDbc, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
      CHECK(b.dp.wait(kClient, bo[0], kRaceDbc, 2000) == DataStatus::Ok);
      engines.stop();
    }
    CHECK(b.model.card_read(0x3000, 4096) == data);
    b.dp.release_client(kClient);
    CHECK(!b.dp.has_queue(kRaceDbc) && b.dp.free_bo(kClient, bo[1]) == DataStatus::BadArgument);   // freed with the client
    CHECK(b.dp.stats().unmatched_responses == 0 && b.dp.stats().failed_responses == 0);
    CHECK(b.clean(__LINE__));
    if (g_failed) return;
  }
  CHECK(released_rounds == kRaceRounds / 2 && ssr_rounds == kRaceRounds / 2);
  CHECK(completed > 0 && aborted_waits > 0);   // traffic ran, and teardowns crossed waits in flight
  printf("  %u teardown rounds: %u submissions completed before them, %u waits ended by them\n", kRaceRounds, completed, aborted_waits);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_concurrent_traffic();
  test_teardown_races();
  if (g_failed) {
    printf("QcomAicDataPathThreadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicDataPathThreadTest: all passed\n");
  return 0;
}
