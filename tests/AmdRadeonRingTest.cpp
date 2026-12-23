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

// Radeon rings and fences (RadeonKmsCore/AmdRadeonRing) against docs/Hardware/AMD/RadeonKmsCore.md 7.4, 10.1 and 10.3: the write-back
// layout, ring free space at every pointer pair, allocation, padding, commit order with both HDP flush forms, undo, overrun refusal and
// the lockup test, the fence extension cases (wrap, stale, garbage), lost-interrupt recovery, deadlock and threads waiting.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void layout() {
  CHECK(writeback::kScratch == 0 && writeback::next_rptr(3) == 268 && writeback::kCpRptr == 1024 && writeback::kCp1Rptr == 1280 &&
        writeback::kCp2Rptr == 1536 && writeback::kDma0Rptr == 1792 && writeback::kIhWptr == 2048 && writeback::kDma1Rptr == 2304 &&
        writeback::fence(5) == 3092 && writeback::kCikCompute1Wptr == 3328 && writeback::kCikCompute2Wptr == 3584 && writeback::kDma0Test == 3588 &&
        writeback::kDma1Test == 3592);
  uint32_t offset = 0;
  CHECK(writeback::rptr_offset(RingIndex::Dma1, &offset) && offset == 2304);
  CHECK(!writeback::rptr_offset(RingIndex::Uvd, &offset) && !writeback::rptr_offset(RingIndex::Vce2, &offset));
  alignas(4096) static uint8_t page[4096] = {};
  page[3072] = 0x78; page[3073] = 0x56; page[3074] = 0x34; page[3075] = 0x12;
  uint32_t value = 0;
  CHECK(writeback::read(ConstByteView(page, sizeof(page)), 3072, &value) && value == 0x12345678);
  CHECK(!writeback::read(ConstByteView(page, sizeof(page)), 4094, &value) && !writeback::read(ConstByteView(page, sizeof(page)), 4096, &value) &&
        !writeback::read(ConstByteView(page, sizeof(page)), 3073, &value));
  CHECK(!writeback::read(ConstByteView(page + 1, 100), 0, &value));   // misaligned memory

  const AmdRadeonChip r420(Family::R420, flag::kPcie, 0), r600(Family::R600, flag::kPcie, 0), cayman(Family::Cayman, flag::kPcie, 0),
      tahiti(Family::Tahiti, flag::kPcie, 0), oland(Family::Oland, flag::kPcie, 0);
  CHECK(ring_present(r420, RingIndex::Gfx) && !ring_present(r420, RingIndex::Dma0) && ring_present(r600, RingIndex::Dma0) &&
        !ring_present(r600, RingIndex::Cp1) && !ring_present(r600, RingIndex::Uvd) && ring_present(cayman, RingIndex::Cp2) &&
        ring_present(cayman, RingIndex::Dma1) && !ring_present(cayman, RingIndex::Vce1) && ring_present(tahiti, RingIndex::Vce2) &&
        !ring_present(oland, RingIndex::Vce1) && ring_present(oland, RingIndex::Uvd));
}

class FakeRing final : public IAmdRadeonRingHardware {
 public:
  uint32_t rptr = 0;
  std::string log;
  std::vector<uint32_t> wptrs;
  bool by_packet = false;
  uint32_t read_rptr() override { return rptr; }
  void write_wptr(uint32_t wptr) override {
    log += 'W';
    wptrs.push_back(wptr);
  }
  bool hdp_flush_by_packet() const override { return by_packet; }
  void emit_hdp_flush(AmdRadeonRing& ring) override {
    log += 'P';
    ring.write(0xF1F1F1F1);
    ring.write(0xF2F2F2F2);
  }
  void hdp_flush_register() override { log += 'R'; }
};

void rings() {
  std::vector<uint32_t> memory(64, 0);
  FakeRing hw;
  AmdRadeonRing ring(hw);
  CHECK(ring.try_allocate(1) == RingStatus::NotReady);
  CHECK(!ring.init(ArrayView<uint32_t>(memory.data(), 48), 0x80000000, 16));   // not a power of two
  CHECK(!ring.init(ArrayView<uint32_t>(memory.data(), 8), 0x80000000, 4));     // too small
  CHECK(!ring.init(ArrayView<uint32_t>(memory.data(), 64), 0x80000000, 3));
  CHECK(!ring.init(ArrayView<uint32_t>(memory.data(), 64), 0x80000000, 128));
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), 64), 0x80000000, 16));
  CHECK(memory[63] == 0x80000000 && ring.mask() == 63);

  // Free space for every pointer pair.
  for (uint32_t r = 0; r < 64; ++r) {
    CHECK(ring.free_words(r) == (r == 0 ? 64 : r));
  }
  // Allocate 3 words: rounded to 16; emit 3; commit pads 13 no-ops; barrier; the HDP flush by register; the pointer.
  CHECK(ring.try_allocate(3) == RingStatus::Ok && ring.remaining() == 16);
  ring.write(1);
  ring.write(2);
  ring.write(3);
  ring.commit(true);
  CHECK(hw.log == "RW" && hw.wptrs.back() == 16 && memory[0] == 1 && memory[2] == 3 && memory[3] == 0x80000000 && memory[15] == 0x80000000);
  // By packet: emitted before the padding.
  hw.by_packet = true;
  hw.log.clear();
  CHECK(ring.try_allocate(1) == RingStatus::Ok);
  ring.write(7);
  ring.commit(true);
  CHECK(hw.log == "PW" && memory[16] == 7 && memory[17] == 0xF1F1F1F1 && memory[18] == 0xF2F2F2F2 && hw.wptrs.back() == 32);
  // No flush asked: neither form.
  hw.log.clear();
  CHECK(ring.try_allocate(16) == RingStatus::Ok);
  for (int i = 0; i < 16; ++i) ring.write(0x100 + i);
  ring.commit(false);
  CHECK(hw.log == "W" && hw.wptrs.back() == 48);
  // The chip is at 0, the host at 48: 16 free, at most 15 usable, so a 16-word submission must wait.
  CHECK(ring.free_words(0) == 16);
  CHECK(ring.try_allocate(1) == RingStatus::NoRoom);
  hw.rptr = 16;   // the chip moved: 32 free
  CHECK(ring.try_allocate(16) == RingStatus::Ok);
  // Overrun: the 17th word of a 16-word allocation is refused.
  for (int i = 0; i < 17; ++i) ring.write(0x200 + i);
  CHECK(ring.overruns() == 1 && memory[48] == 0x200 && memory[63] == 0x20f && memory[0] == 1);
  ring.undo();
  CHECK(ring.wptr() == 48);
  // Wrap: the next allocation runs from 48 through 63 and on into 0.
  hw.rptr = 40;
  CHECK(ring.try_allocate(20) == RingStatus::Ok && ring.remaining() == 32);
  for (int i = 0; i < 20; ++i) ring.write(0x300 + i);
  ring.commit(false);
  CHECK(memory[63] == 0x30f && memory[0] == 0x310 && memory[3] == 0x313 && memory[4] == 0x80000000 && hw.wptrs.back() == 16);
  // Too big ever to fit.
  CHECK(ring.try_allocate(64) == RingStatus::TooBig && ring.try_allocate(65) == RingStatus::TooBig && ring.try_allocate(49) == RingStatus::TooBig);
  // The read pointer register value is masked to the ring.
  hw.rptr = 16 + 64 * 3;
  CHECK(ring.try_allocate(48) == RingStatus::Ok);
  ring.undo();

  // Lockup test.
  ring.lockup_reset(5, 1000);
  CHECK(!ring.lockup_check(5, 1000 + 9999, 10000, true));
  CHECK(ring.lockup_check(5, 1000 + 10000, 10000, true));
  CHECK(!ring.lockup_check(6, 1000 + 20000, 10000, true));    // moved: fresh start
  CHECK(!ring.lockup_check(6, 1000 + 29999, 10000, true));
  CHECK(!ring.lockup_check(6, 1000 + 40000, 10000, false));   // no fences outstanding: never hung
  CHECK(!ring.lockup_check(6, 1000 + 49999, 10000, true));
  CHECK(ring.lockup_check(6, 1000 + 50000, 10000, true));
}

void extension() {
  CHECK(extend_fence(5, 3, 10) == 5);
  CHECK(extend_fence(3, 3, 10) == 3);        // nothing new
  CHECK(extend_fence(11, 3, 10) == 3);       // beyond emitted: stale or garbage
  CHECK(extend_fence(2, 3, 10) == 3);        // older (would need the next epoch, which is beyond emitted)
  // Across the 32-bit wrap.
  CHECK(extend_fence(0x00000002, 0xFFFFFFF0ull, 0x100000005ull) == 0x100000002ull);
  CHECK(extend_fence(0xFFFFFFF8, 0xFFFFFFF0ull, 0x100000005ull) == 0xFFFFFFF8ull);
  CHECK(extend_fence(0x00000009, 0xFFFFFFF0ull, 0x100000005ull) == 0xFFFFFFF0ull);
  CHECK(extend_fence(0x00000001, 0x100000002ull, 0x100000005ull) == 0x100000002ull);
  CHECK(extend_fence(0, 0, 0) == 0);
}

class FakeSlot final : public AmdRadeonFenceRing::ISource {
 public:
  std::atomic<uint32_t> value{0};
  std::atomic<bool> hung{false};
  std::atomic<uint32_t> reads{0};
  uint32_t read_fence_slot() override {
    ++reads;
    return value.load();
  }
  bool locked_up() override { return hung.load(); }
};

void fences() {
  FakeSlot slot;
  AmdRadeonFenceRing ring(slot);
  const uint64_t a = ring.next(), b = ring.next(), c = ring.next();
  CHECK(a == 1 && b == 2 && c == 3 && ring.last_emitted() == 3);
  CHECK(ring.wait(a, 0) == FenceWait::TimedOut);
  slot.value = 2;
  CHECK(ring.process() == 2 && ring.last_complete() == 2);
  CHECK(ring.wait(a, 0) == FenceWait::Done && ring.wait(b, 0) == FenceWait::Done);
  slot.value = 77;   // garbage beyond emitted: ignored
  CHECK(ring.process() == 2);
  // A lost interrupt: the value is there but nobody called process(); the periodic check finds it.
  slot.value = 3;
  CHECK(ring.wait(c, 1'000'000, 1000) == FenceWait::Done);
  // A hung ring: Deadlock and needs_reset; the other waiters see it too.
  const uint64_t d = ring.next();
  slot.hung = true;
  CHECK(ring.wait(d, 1'000'000, 1000) == FenceWait::Deadlock && ring.needs_reset());
  CHECK(ring.wait(d, 1'000'000, 1000) == FenceWait::Deadlock);
  // The reset: outstanding fences fail, waiters wake with Deadlock.
  ring.force_complete_failed();
  ring.clear_reset();
  slot.hung = false;
  CHECK(ring.wait(d, 0) == FenceWait::Deadlock && ring.wait(c, 0) == FenceWait::Done);
  // Timeout without hang.
  const uint64_t e = ring.next();
  CHECK(ring.wait(e, 3000, 1000) == FenceWait::TimedOut && !ring.needs_reset());

  // Threads: four waiters, one completion thread signalling numbers in steps.
  FakeSlot slot2;
  AmdRadeonFenceRing ring2(slot2);
  std::vector<uint64_t> numbers;
  for (int i = 0; i < 200; ++i) numbers.push_back(ring2.next());
  std::atomic<int> done{0};
  std::vector<std::thread> waiters;
  for (int t = 0; t < 4; ++t) {
    waiters.emplace_back([&, t] {
      for (uint64_t n = t + 1; n <= 200; n += 4)
        if (ring2.wait(n, 5'000'000, 1000) == FenceWait::Done) ++done;
    });
  }
  std::thread completer([&] {
    for (uint32_t v = 1; v <= 200; v += 7) {
      slot2.value = v;
      (void)ring2.process();
      std::this_thread::yield();
    }
    slot2.value = 200;
    (void)ring2.process();
  });
  completer.join();
  for (std::thread& w : waiters) w.join();
  CHECK(done.load() == 200);
}

}  // namespace

int main() {
  layout();
  rings();
  extension();
  fences();
  if (g_failed) {
    printf("AmdRadeonRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonRingTest: all passed\n");
  return 0;
}
