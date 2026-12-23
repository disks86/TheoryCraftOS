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

// The interrupt lines (docs/Hardware/Arm/MaliValhallCsf.md 14) against a register model of the four IRQ blocks (STATUS = RAWSTAT & MASK, CLEAR
// write-one-to-clear): the fast routine (not mine on STATUS 0, all-ones or suspended; MASK = 0), the thread half (CLEAR first then the handler, the
// MMU clearing per AS itself, events that arrive meanwhile, MASK given back, the round limit), suspend / resume and their register order, the v14
// PWR block sharing the gpu line, polling when attach() is refused, stop(), and events raised from another thread while the work thread runs.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterrupts.hpp"
#include "RegisterModel.hpp"

using namespace hardware::mali_csf;
using drivertest::FakeInterruptLines;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBlocks[] = {kGpuIrqBlock, kPwrIrqBlock, kJobIrqBlock, kMmuIrqBlock};
constexpr uint32_t kGpuEnabled = (1u << 0) | (1u << 1) | (1u << 8) | (1u << 17);

struct Model {
  RegisterModel gpu{"gpu", 0x4000};
  Model() {
    for (uint32_t base : kBlocks) {
      gpu.define(base + kIrqClear).write_one_to_clear().clears(base + kIrqRawstat);
      gpu.define(base + kIrqStatus).on_read([this, base](uint64_t) { return gpu.peek(base + kIrqRawstat) & gpu.peek(base + kIrqMask); });
    }
  }
  void raise(uint32_t base, uint32_t bits) { gpu.poke_bits(base + kIrqRawstat, bits); }
  uint32_t raw(uint32_t base) const { return static_cast<uint32_t>(gpu.peek(base + kIrqRawstat)); }
  uint32_t mask(uint32_t base) const { return static_cast<uint32_t>(gpu.peek(base + kIrqMask)); }
};

struct Recorder {
  Model* model = nullptr;
  std::atomic<uint32_t> calls{0}, gpu_bits{0}, pwr_bits{0}, job_bits{0}, mmu_bits{0};
  std::atomic<uint32_t> mmu_mask{0x7};
  bool mmu_clears = true;
  uint32_t extra_once = 0;   // a GPU bit raised while the first GPU handler runs
};

void on_gpu(void* c, uint32_t bits) {
  Recorder& r = *static_cast<Recorder*>(c);
  ++r.calls;
  r.gpu_bits |= bits;
  if (r.extra_once) {
    r.model->raise(kGpuIrqBlock, r.extra_once);
    r.extra_once = 0;
  }
}
void on_pwr(void* c, uint32_t bits) {
  Recorder& r = *static_cast<Recorder*>(c);
  ++r.calls;
  r.pwr_bits |= bits;
}
void on_job(void* c, uint32_t bits) {
  Recorder& r = *static_cast<Recorder*>(c);
  ++r.calls;
  r.job_bits |= bits;
}
void on_mmu(void* c, uint32_t bits) {
  Recorder& r = *static_cast<Recorder*>(c);
  ++r.calls;
  r.mmu_bits |= bits;
  // (the MMU clears per AS while it handles its faults, 9.5)
  if (r.mmu_clears)
    for (uint32_t rest = bits; rest != 0; rest &= rest - 1) r.model->gpu.write32(kMmuIrqBlock + kIrqClear, 1u << __builtin_ctz(rest));
}
uint32_t mmu_mask(void* c) { return static_cast<Recorder*>(c)->mmu_mask.load(); }

MaliCsfIrqHandlers handlers(Recorder& r, bool pwr) {
  MaliCsfIrqHandlers h;
  h.gpu = &on_gpu;
  h.pwr = pwr ? &on_pwr : nullptr;
  h.mmu = &on_mmu;
  h.job = &on_job;
  h.mmu_mask = &mmu_mask;
  h.context = &r;
  h.gpu_mask = kGpuEnabled;
  h.pwr_mask = 0x3F;
  return h;
}

bool wait_for(const std::atomic<uint32_t>& value, uint32_t at_least) {
  for (int i = 0; i < 20000 && value.load() < at_least; ++i) std::this_thread::sleep_for(std::chrono::microseconds(50));
  return value.load() >= at_least;
}

// One block driven by hand: fast, run, suspend, resume.
void test_line() {
  Model m;
  Recorder r;
  r.model = &m;
  MaliCsfIrqLine line;
  CHECK(!line.configured() && !line.fast());
  line.configure(m.gpu, kGpuIrqBlock, true, kGpuEnabled, nullptr, &on_gpu, &r);
  line.resume();
  CHECK(m.gpu.wrote_in_order({{kGpuIrqBlock + kIrqClear, kGpuEnabled}, {kGpuIrqBlock + kIrqMask, kGpuEnabled}}));
  // STATUS 0: not mine.
  CHECK(!line.fast() && !line.take_pending());
  // A bit outside the mask: still not mine.
  m.raise(kGpuIrqBlock, 1u << 9);
  CHECK(!line.fast());
  m.gpu.write32(kGpuIrqBlock + kIrqClear, 1u << 9);
  // FAULT and CLEAN_CACHES_COMPLETED.
  m.raise(kGpuIrqBlock, (1u << 0) | (1u << 17));
  CHECK(line.fast() && m.mask(kGpuIrqBlock) == 0 && line.take_pending() && !line.take_pending());
  // MASK is 0 now: a second fast routine run (polling) does not claim it again.
  CHECK(!line.fast());
  // The thread half: CLEAR first, then the handler; RESET_COMPLETED arrives meanwhile and is picked up; MASK given back.
  r.extra_once = 1u << 8;
  m.gpu.clear_log();
  line.run();
  CHECK(r.calls.load() == 2 && r.gpu_bits.load() == ((1u << 0) | (1u << 17) | (1u << 8)) && m.raw(kGpuIrqBlock) == 0);
  CHECK(m.gpu.wrote_in_order({{kGpuIrqBlock + kIrqClear, (1u << 0) | (1u << 17)}, {kGpuIrqBlock + kIrqClear, 1u << 8},
                              {kGpuIrqBlock + kIrqMask, kGpuEnabled}}));
  CHECK(line.runs() == 1 && line.rounds() == 2 && line.cut_short() == 0);
  // Suspended: not mine, nothing handled, MASK 0; resume drops the old events.
  line.suspend();
  CHECK(line.suspended() && m.mask(kGpuIrqBlock) == 0);
  m.raise(kGpuIrqBlock, 1u << 0);
  CHECK(!line.fast());
  line.run();
  CHECK(r.calls.load() == 2 && line.runs() == 1);
  line.resume();
  CHECK(!line.suspended() && m.raw(kGpuIrqBlock) == 0 && m.mask(kGpuIrqBlock) == kGpuEnabled);
  // All-ones (no power): never claimed, and the thread half stops at once.
  m.gpu.set_dead(true);
  CHECK(!line.fast());
  line.run();
  CHECK(r.calls.load() == 2);
  m.gpu.set_dead(false);
}

// The MMU block: no CLEAR by the line (the handler clears per AS), the mask from the MMU, the round limit for a source that never stops.
void test_mmu_line() {
  Model m;
  Recorder r;
  r.model = &m;
  MaliCsfIrqLine line;
  line.configure(m.gpu, kMmuIrqBlock, false, 0xFFFF, &mmu_mask, &on_mmu, &r);
  CHECK(line.enabled() == 0x7);
  line.resume();
  m.raise(kMmuIrqBlock, 0x6 | 0x80);   // AS 1, 2 and an AS the MMU has not unmasked
  m.gpu.clear_log();
  CHECK(line.fast());
  line.run();
  CHECK(r.mmu_bits.load() == 0x6 && m.raw(kMmuIrqBlock) == 0x80);
  CHECK(m.gpu.writes_to(kMmuIrqBlock + kIrqClear) == (std::vector<uint64_t>{0x2, 0x4}));
  // The handler disabled AS 2 meanwhile: MASK follows the MMU.
  r.mmu_mask = 0x3;
  m.raise(kMmuIrqBlock, 0x1);
  CHECK(line.fast());
  line.run();
  CHECK(m.mask(kMmuIrqBlock) == 0x3);
  // A fault that comes back every time: at most kIrqRunRounds rounds, then MASK is given back.
  r.mmu_clears = false;
  const uint32_t before = r.calls.load();
  m.raise(kMmuIrqBlock, 0x1);
  CHECK(line.fast());
  line.run();
  CHECK(r.calls.load() - before == kIrqRunRounds && line.cut_short() == 1 && m.mask(kMmuIrqBlock) == 0x3);
}

// Every block through FakeInterruptLines: the v14 PWR block on the gpu line, the work thread, stop().
void test_attached() {
  Model m;
  Recorder r;
  r.model = &m;
  FakeInterruptLines lines;
  {
    MaliCsfInterrupts irq(m.gpu, handlers(r, true));
    CHECK(irq.has(MaliCsfInterrupts::kPwr));
    irq.start(&lines, {10, 11, 12});
    CHECK(lines.attached(10) == 1 && lines.attached(11) == 1 && lines.attached(12) == 2 && !irq.polling());
    for (uint32_t b = 0; b < MaliCsfInterrupts::kBlocks; ++b) irq.line(static_cast<MaliCsfInterrupts::Block>(b)).resume();
    // Nothing pending: the line is not this device's.
    CHECK(!lines.raise(12));
    // A PWR event on the shared line.
    m.raise(kPwrIrqBlock, 1u << 2);
    CHECK(lines.raise(12));
    if (!irq.threaded()) irq.run_work();
    CHECK(wait_for(r.calls, 1) && r.pwr_bits.load() == (1u << 2) && r.gpu_bits.load() == 0);
    // JOB and MMU.
    m.raise(kJobIrqBlock, (1u << 31) | (1u << 3));
    CHECK(lines.raise(10));
    if (!irq.threaded()) irq.run_work();
    CHECK(wait_for(r.calls, 2) && r.job_bits.load() == ((1u << 31) | (1u << 3)));
    m.raise(kMmuIrqBlock, 0x1);
    CHECK(lines.raise(11));
    if (!irq.threaded()) irq.run_work();
    CHECK(wait_for(r.calls, 3) && r.mmu_bits.load() == 0x1);
    for (int i = 0; i < 20000 && m.mask(kJobIrqBlock) != 0xFFFFFFFFu; ++i) std::this_thread::sleep_for(std::chrono::microseconds(50));
    CHECK(m.mask(kJobIrqBlock) == 0xFFFFFFFFu && m.raw(kJobIrqBlock) == 0);
    irq.stop();
    CHECK(lines.total_attached() == 0);
    irq.stop();
  }
  // Without PWR (v10..v13): one routine on the gpu line.
  {
    MaliCsfInterrupts irq(m.gpu, handlers(r, false));
    irq.start(&lines, {10, 11, 12});
    CHECK(!irq.has(MaliCsfInterrupts::kPwr) && lines.attached(12) == 1);
  }
  CHECK(lines.total_attached() == 0);
}

// attach() refused (or no interrupt service): the fast routines run from poll(), the handlers from poll() or the thread.
void test_polling() {
  Model m;
  Recorder r;
  r.model = &m;
  FakeInterruptLines lines;
  lines.refuse_attach = true;
  MaliCsfInterrupts irq(m.gpu, handlers(r, false));
  irq.start(&lines, {10, 11, 12});
  CHECK(irq.polling() && !irq.attached(MaliCsfInterrupts::kJob));
  irq.line(MaliCsfInterrupts::kGpu).resume();
  irq.line(MaliCsfInterrupts::kJob).resume();
  m.raise(kJobIrqBlock, 1u << 0);
  // poll_fast() only masks and signals: the handler runs from the thread or the next poll().
  irq.poll_fast();
  CHECK(m.mask(kJobIrqBlock) == 0);
  irq.poll();
  CHECK(wait_for(r.calls, 1) && r.job_bits.load() == 1);
  MaliCsfInterrupts none(m.gpu, handlers(r, false));
  none.start(nullptr, {});
  CHECK(none.polling());
  m.raise(kGpuIrqBlock, 1u << 17);
  none.line(MaliCsfInterrupts::kGpu).resume();
  m.raise(kGpuIrqBlock, 1u << 17);
  none.poll();
  CHECK(wait_for(r.calls, 2) && (r.gpu_bits.load() & (1u << 17)) != 0);
}

// Events raised from another thread while the work thread runs: every one is handled, MASK ends enabled.
void test_threads() {
  Model m;
  Recorder r;
  r.model = &m;
  FakeInterruptLines lines;
  MaliCsfInterrupts irq(m.gpu, handlers(r, false));
  irq.start(&lines, {10, 11, 12});
  irq.line(MaliCsfInterrupts::kJob).resume();
  std::atomic<bool> done{false};
  std::thread device([&] {
    for (uint32_t n = 0; n < 2000; ++n) {
      m.raise(kJobIrqBlock, 1u << (n % 31));
      (void)lines.raise(10);
    }
    done = true;
  });
  while (!done.load()) {
    if (!irq.threaded()) irq.run_work();
    std::this_thread::yield();
  }
  device.join();
  for (int i = 0; i < 20000 && (m.raw(kJobIrqBlock) != 0 || m.mask(kJobIrqBlock) != 0xFFFFFFFFu); ++i) {
    (void)lines.raise(10);
    if (!irq.threaded()) irq.run_work();
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  }
  CHECK(m.raw(kJobIrqBlock) == 0 && m.mask(kJobIrqBlock) == 0xFFFFFFFFu && r.job_bits.load() == 0x7FFFFFFFu);
  // Suspend while events keep coming: nothing more is handled, MASK stays 0.
  irq.line(MaliCsfInterrupts::kJob).suspend();
  const uint32_t calls = r.calls.load();
  m.raise(kJobIrqBlock, 1);
  CHECK(!lines.raise(10));
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  CHECK(r.calls.load() == calls && m.mask(kJobIrqBlock) == 0);
  irq.stop();
}

}  // namespace

int main() {
  test_line();
  test_mmu_line();
  test_attached();
  test_polling();
  test_threads();
  if (g_failed) {
    printf("MaliCsfInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfInterruptsTest: all passed\n");
  return 0;
}
