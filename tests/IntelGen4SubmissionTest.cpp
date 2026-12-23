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

// Submission on one ring of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 10.3, 10.4, 10.6, 14.3) against the register model and
// the command-streamer model of tests/FakeIntelGen4Gpu.hpp: argument checks, the ring brought up with its own HEAD and TAIL, requests
// with their sequence numbers and breadcrumbs, completion through the status page, the ring filling up (HEAD register read only when the
// software record is not enough), many wraps with no command across the end, the table of outstanding requests full, waiting (masked
// user interrupt unmasked only while waiting, the pump in polling mode, timeouts, a sequence never submitted), the ACTHD hang check and
// the RING_WAIT release, recovery past the guilty request with the requests behind it still run, suspend, a dead device, and waiters in
// several threads while one thread submits.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelGen4Gpu.hpp"
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Submission.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4CommandStreamer;
using drivertest::IntelGen4Rig;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kG45 = 0x2E22, kIlkM = 0x0046;
constexpr uint32_t kRingGgtt = 0x00200000, kScratch = 0x00300000, kBatch = 0x00400000;

struct Bench {
  Bench(uint16_t id, uint32_t ring_bytes, Engine which = Engine::Render)
      : rig(id),
        engine(rig.mmio, rig.row.group, which),
        sub(rig.mmio, engine, gen_index(rig.row.group)),
        irq(rig.mmio, rig.row.group, rig.row.mobile),
        ring(ring_bytes / 4, 0xDEADBEEFu),
        status(1024, 0),
        gpu(rig.regs, engine.base(), ring.data(), ring_bytes, status.data(),
            rig.row.group == Group::Ironlake ? 0x44018u : 0x20A4u, irq.user_bit(which)) {
    gpu.ring_ggtt = kRingGgtt;
    rig.regs.define(0x20A4).write_one_to_clear();
  }
  MemStatus init(uint32_t first = 1) {
    const uint64_t status_address = is_gen4(rig.row.group) ? 0x1'2345'6000ull : 0x00500000ull;
    return sub.init(ArrayView<uint32_t>(ring.data(), ring.size()), kRingGgtt, ArrayView<uint32_t>(status.data(), status.size()),
                    status_address, rig.device, first);
  }
  Request request() const {
    Request r;
    r.engine = engine.engine();
    r.scratch = kScratch;
    r.batch = kBatch;
    return r;
  }
  IntelGen4Rig rig;
  IntelGen4Engine engine;
  IntelGen4Submission sub;
  IntelGen4Interrupts irq;
  std::vector<uint32_t> ring;
  std::vector<uint32_t> status;
  IntelGen4CommandStreamer gpu;
};

void test_arguments() {
  Bench b(kG965, 12 * 1024);
  CHECK(b.init() == MemStatus::BadArgument);   // 3 pages: not a power of two
  Bench c(kG965, 4096, Engine::Video);
  CHECK(c.init() == MemStatus::Unsupported);   // no video ring on the 965
  Bench d(kG45, 4096);
  CHECK(d.sub.init(ArrayView<uint32_t>(d.ring.data(), d.ring.size()), kRingGgtt, ArrayView<uint32_t>(d.status.data(), 512), 0x5000,
                   d.rig.device) == MemStatus::BadArgument);
  CHECK(d.sub.init(ArrayView<uint32_t>(d.ring.data(), d.ring.size()), kRingGgtt, ArrayView<uint32_t>(d.status.data(), 1024), 0x5008,
                   d.rig.device) == MemStatus::BadArgument);
  uint32_t seq = 0;
  CHECK(d.sub.submit(d.request(), 0, &seq) == MemStatus::NotReady);
  CHECK(d.sub.start(false) == MemStatus::NotReady);
  bool failed = false;
  CHECK(d.sub.wait(1, 10, nullptr, nullptr, &failed) == MemStatus::NotReady);
  CHECK(d.init() == MemStatus::Ok);
  Request wrong = d.request();
  wrong.engine = Engine::Video;
  CHECK(d.sub.submit(wrong, 0, &seq) == MemStatus::BadArgument);
  Request bad = d.request();
  bad.batch = 0x401;   // misaligned batch: nothing stays in the ring
  CHECK(d.sub.submit(bad, 0, &seq) == MemStatus::BadArgument);
  CHECK(d.sub.ring().tail() == 0 && d.sub.outstanding() == 0 && d.rig.regs.writes_to(0x2030).empty());
}

void test_request_and_completion(uint16_t id) {
  Bench b(id, 16 * 1024);
  CHECK(b.init(100) == MemStatus::Ok);
  CHECK(b.status[0x40] == 99);
  CHECK(b.sub.start(false) == MemStatus::Ok);
  CHECK(b.rig.regs.peek(0x2038) == kRingGgtt);
  CHECK(b.rig.regs.peek(0x203C) == ((16u * 1024 - 4096) | 1u));
  uint32_t seq = 0;
  CHECK(b.sub.submit(b.request(), 7, &seq) == MemStatus::Ok);
  CHECK(seq == 100 && b.sub.outstanding() == 1 && b.sub.last_submitted() == 100);
  CHECK(b.rig.regs.writes_to(0x2030).back() == b.sub.ring().tail());
  CHECK((b.sub.ring().tail() & 7) == 0);
  CHECK(!b.sub.passed(100));
  b.gpu.run();
  CHECK(b.gpu.violations == 0);
  CHECK(b.gpu.sequence_stores == 8 && b.gpu.dummy_stores == dummy_store_count(gen_index(b.rig.row.group)));
  CHECK(b.gpu.user_interrupts == 1);
  CHECK(b.sub.completed() == 100 && b.sub.passed(100) && !b.sub.failed(100));
  bool failed = true;
  CHECK(b.sub.wait(100, 1000, nullptr, nullptr, &failed) == MemStatus::Ok && !failed);
  CHECK(b.sub.wait(101, 1000, nullptr, nullptr, &failed) == MemStatus::BadArgument);   // never submitted
  b.sub.retire();
  CHECK(b.sub.outstanding() == 0 && b.sub.ring().head() == b.sub.ring().tail());
  CHECK(b.rig.regs.violations().empty());
}

void test_space_and_wraps() {
  Bench b(kG45, 4096);
  CHECK(b.init() == MemStatus::Ok);
  CHECK(b.sub.start(false) == MemStatus::Ok);
  // Fill the ring with nothing executing.
  uint32_t seq = 0, accepted = 0;
  MemStatus st = MemStatus::Ok;
  while ((st = b.sub.submit(b.request(), 0, &seq)) == MemStatus::Ok) ++accepted;
  CHECK(st == MemStatus::NoSpace);
  const uint32_t bytes = request_dwords(gen_index(b.rig.row.group), b.request()) * 4;
  CHECK(accepted == (4096 - 64) / bytes);
  CHECK(b.rig.regs.read_count(0x2034) >= 1);   // the HEAD register was read once the record was not enough
  // Everything completes: the next submission retires and fits.
  b.gpu.run();
  CHECK(b.sub.submit(b.request(), 0, &seq) == MemStatus::Ok);
  // Many more, each run: several wraps and never a command across the end.
  uint32_t wraps = 0, last_tail = b.sub.ring().tail();
  for (int i = 0; i < 200; ++i) {
    b.gpu.run();
    CHECK(b.sub.submit(b.request(), 0, &seq) == MemStatus::Ok);
    if (b.sub.ring().tail() < last_tail) ++wraps;
    last_tail = b.sub.ring().tail();
  }
  b.gpu.run();
  CHECK(wraps >= 10);
  CHECK(b.gpu.violations == 0);
  CHECK(b.sub.passed(seq));
  b.sub.retire();
  CHECK(b.sub.outstanding() == 0);
}

void test_pending_table_full() {
  Bench b(kG45, 128 * 1024);
  CHECK(b.init() == MemStatus::Ok);
  CHECK(b.sub.start(false) == MemStatus::Ok);
  uint32_t seq = 0;
  for (uint32_t i = 0; i < IntelGen4Submission::kMaxPending; ++i) CHECK(b.sub.submit(b.request(), 0, &seq) == MemStatus::Ok);
  CHECK(b.sub.submit(b.request(), 0, &seq) == MemStatus::NoSpace && seq == 0);
  b.gpu.run();
  CHECK(b.sub.submit(b.request(), 0, &seq) == MemStatus::Ok && seq == IntelGen4Submission::kMaxPending + 1);
}

struct GpuPump final : IIntelGen4Pump {
  IntelGen4CommandStreamer* gpu = nullptr;
  int calls = 0, run_at = 0;
  void pump() override {
    if (++calls == run_at) gpu->run();
  }
};

void test_wait() {
  Bench b(kG45, 16 * 1024);
  CHECK(b.init() == MemStatus::Ok);
  CHECK(b.sub.start(false) == MemStatus::Ok);
  CHECK(b.irq.enable(0, nullptr) == MemStatus::Ok);
  uint32_t seq = 0;
  CHECK(b.sub.submit(b.request(), 0, &seq) == MemStatus::Ok);
  // Timeout: the user bit was unmasked for the wait and masked again.
  const size_t mark = b.rig.regs.writes().size();
  bool failed = false;
  CHECK(b.sub.wait(seq, 5'000, &b.irq, nullptr, &failed) == MemStatus::Timeout);
  CHECK(b.rig.regs.wrote_exactly({{0x20A8, ~((1u << 15) | (1u << 1))}, {0x20A8, ~(1u << 15)}}, mark));
  CHECK(b.rig.time.total_delay_us() >= 5'000);
  CHECK(b.irq.waiters(Engine::Render) == 0);
  // Polling mode: the pump runs the GPU after a few steps.
  GpuPump pump;
  pump.gpu = &b.gpu;
  pump.run_at = 3;
  CHECK(b.sub.wait(seq, 1'000'000, &b.irq, &pump, &failed) == MemStatus::Ok && !failed);
  CHECK(pump.calls == 3);
  // Already complete: no unmask at all.
  const size_t again = b.rig.regs.writes().size();
  CHECK(b.sub.wait(seq, 0, &b.irq, nullptr, &failed) == MemStatus::Ok);
  CHECK(b.rig.regs.writes().size() == again);
}

void test_hang_and_recovery() {
  Bench b(kG45, 16 * 1024);
  CHECK(b.init() == MemStatus::Ok);
  CHECK(b.sub.start(false) == MemStatus::Ok);
  HangVerdict v;
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::Idle);
  uint32_t first = 0, second = 0;
  CHECK(b.sub.submit(b.request(), 11, &first) == MemStatus::Ok);
  const uint32_t first_end = b.sub.ring().tail();
  CHECK(b.sub.submit(b.request(), 22, &second) == MemStatus::Ok);
  b.rig.regs.poke(0x2074, 0x00200040);   // ACTHD
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::Progress);
  b.rig.regs.poke(0x2074, 0x00200080);
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::Progress);
  // Stuck in MI_WAIT_FOR_EVENT: released by writing CTL back with bit 11 set.
  const uint32_t ctl = static_cast<uint32_t>(b.rig.regs.peek(0x203C)) | (1u << 11);
  b.rig.regs.poke(0x203C, ctl);
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::RingWaitReleased);
  CHECK(b.rig.regs.writes_to(0x203C).back() == ctl);
  b.rig.regs.poke(0x203C, ctl & ~(1u << 11));
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::Progress);
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::Hung);   // ACTHD and the sequence did not move
  // Recovery after the device reset: HEAD past the guilty (first) request, the second still runs.
  RecoveryResult r;
  CHECK(b.sub.recover(&r) == MemStatus::Ok);
  CHECK(r.had_guilty && r.guilty_sequence == first && r.guilty_context == 11 && r.requeued == 1);
  CHECK(b.status[0x40] == first);
  CHECK(b.rig.regs.writes_to(0x2034).back() == first_end);
  CHECK(b.rig.regs.writes_to(0x2030).back() == b.sub.ring().tail());
  bool failed = false;
  CHECK(b.sub.wait(first, 0, nullptr, nullptr, &failed) == MemStatus::Ok && failed);
  b.gpu.run();
  CHECK(b.gpu.violations == 0 && b.gpu.sequence_stores == 8);   // only the second request ran
  CHECK(b.sub.wait(second, 0, nullptr, nullptr, &failed) == MemStatus::Ok && !failed);
  CHECK(b.sub.check_hang(&v) == MemStatus::Ok && v == HangVerdict::Idle);
  // Recovery with nothing outstanding: an empty ring at the tail.
  CHECK(b.sub.recover(&r) == MemStatus::Ok && !r.had_guilty);
  CHECK(b.sub.ring().head() == b.sub.ring().tail());
  // Suspend: refused with work outstanding, then fine.
  uint32_t third = 0;
  CHECK(b.sub.submit(b.request(), 0, &third) == MemStatus::Ok);
  CHECK(b.sub.suspend() == MemStatus::BadArgument);
  b.gpu.run();
  CHECK(b.sub.suspend() == MemStatus::Ok);
  // Dead device.
  CHECK(b.sub.start(false) == MemStatus::Ok);
  CHECK(b.sub.submit(b.request(), 0, &third) == MemStatus::Ok);
  b.rig.regs.set_dead(true);
  CHECK(b.sub.check_hang(&v) == MemStatus::Dead);
}

void test_threads() {
  Bench b(kIlkM, 64 * 1024);
  CHECK(b.init() == MemStatus::Ok);
  CHECK(b.sub.start(false) == MemStatus::Ok);
  CHECK(b.irq.enable(0, nullptr) == MemStatus::Ok);
  std::atomic<uint32_t> published{0};
  std::atomic<bool> done{false};
  std::atomic<int> errors{0};
  std::thread submitter([&] {
    for (int i = 0; i < 300; ++i) {
      uint32_t seq = 0;
      MemStatus st;
      while ((st = b.sub.submit(b.request(), 0, &seq)) == MemStatus::NoSpace) b.gpu.run();
      if (st != MemStatus::Ok) ++errors;
      published = seq;
      if (i % 3 == 0) b.gpu.run();
    }
    b.gpu.run();
    done = true;
  });
  std::vector<std::thread> waiters;
  for (int t = 0; t < 3; ++t)
    waiters.emplace_back([&] {
      while (!done) {
        const uint32_t seq = published;
        if (seq == 0) continue;
        bool failed = false;
        const MemStatus st = b.sub.wait(seq, 1'000'000'000ull, &b.irq, nullptr, &failed);
        if (st != MemStatus::Ok || failed) ++errors;
      }
    });
  submitter.join();
  for (auto& t : waiters) t.join();
  CHECK(errors == 0);
  CHECK(b.sub.passed(published) && b.gpu.violations == 0);
  CHECK(b.irq.waiters(Engine::Render) == 0);
}

}  // namespace

int main() {
  test_arguments();
  test_request_and_completion(kG965);
  test_request_and_completion(kG45);
  test_request_and_completion(kIlkM);
  test_space_and_wraps();
  test_pending_table_full();
  test_wait();
  test_hang_and_recovery();
  test_threads();
  if (g_failed) {
    printf("IntelGen4SubmissionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4SubmissionTest: all passed\n");
  return 0;
}
