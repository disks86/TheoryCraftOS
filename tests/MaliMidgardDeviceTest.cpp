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

// Host test: a Mali Midgard GPU as one device (docs/Hardware/Arm/MaliMidgard.md 4, 7, 14, 15.3 to 15.5) on the register model of
// tests/FakeMaliMidgardGpu.hpp, the pretend platform of FakeResourceControl and FakePlatformBus, and FakeInterruptLines. The three lines
// are level-triggered: after every register access the board raises each line whose STATUS (RAWSTAT AND MASK) is non-zero, as the
// interrupt controller would. Covers the bring-up with the wiring check (wired, not reaching the CPU, no line, a reset that never completes,
// a platform failure), chains through the lines and the thread half, the full reset after the watchdog and after an MMU fault, runtime
// suspend 50 ms after the last chain and resume on the next submission (and a failing resume), system suspend and resume, frequency scaling
// over the platform's operating points, a context's end, the registry with the devicetree node, and a threaded run.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliMidgardGpu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDvfs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"

using namespace hardware::mali_midgard;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakeMaliMidgardGpu;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using hardware::driver::FenceStatus;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;
namespace r = hardware::mali_midgard::reg;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static constexpr uint32_t kT860 = 0x08602000;
static constexpr uint64_t kBase = 0xFF9A0000;
static constexpr uint32_t kJobIrq = 50, kMmuIrq = 51, kGpuIrq = 52;

// An RK3399-like node: the register window, the three named lines, a power domain, the core clock and the supply.
static FakePlatformBus::Device node(const char* compatible = "arm,mali-t860", bool lines = true) {
  FakePlatformBus::Device d = FakePlatformBus::make("gpu@ff9a0000", compatible);
  FakePlatformBus::add_range(d, "", kBase, 0x10000);
  if (lines) {
    FakePlatformBus::add_interrupt(d, "job", kJobIrq);
    FakePlatformBus::add_interrupt(d, "mmu", kMmuIrq);
    FakePlatformBus::add_interrupt(d, "gpu", kGpuIrq);
  }
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "", 1, {3});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 3, {1});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "mali", 4);
  return d;
}

static FakeMaliMidgardGpu::Config gpu_config() {
  FakeMaliMidgardGpu::Config c;
  c.gpu_id = kT860;
  c.shader_present = 0xF;
  c.l2_present = 1;
  return c;
}

struct Board {
  FakeDriverTime time;
  DmaArena memory;
  EventLog log;
  FakeMaliMidgardGpu gpu;
  FakeResourceControl resources;
  FakeInterruptLines lines;
  FakePlatformBus bus;
  bool wired = true;                 // false: the lines exist and attach, but nothing reaches the CPU
  std::atomic<uint32_t> delivered{0};

  // The window as the driver sees it: the model's, with the level-triggered lines raised after each access.
  class Window final : public hardware::driver::IRegisterSpace {
   public:
    explicit Window(Board& board) : board_(board) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      const uint64_t value = board_.gpu.regs.read(offset, bytes);
      board_.deliver();
      return value;
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      board_.gpu.regs.write(offset, bytes, value);
      board_.deliver();
    }
    uint64_t length() const override { return board_.gpu.regs.length(); }

   private:
    Board& board_;
  };
  Window window;

  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(Board& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      return physical == kBase && bytes <= 0x4000 ? &board_.window : nullptr;
    }

   private:
    Board& board_;
  };
  Spaces spaces;

  explicit Board(FakeMaliMidgardGpu::Config config = gpu_config())
      : gpu(time, &memory, nullptr, config), resources(log), window(*this), spaces(*this) {}

  // One level per line; a routine run from inside deliver() makes register accesses of its own, which do not deliver again.
  void deliver() {
    if (!wired || delivering_) return;
    delivering_ = true;
    for (int pass = 0; pass < 4; ++pass) {
      bool any = false;
      if (gpu.job_irq_line() != 0 && lines.attached(kJobIrq)) any |= raise(kJobIrq);
      if (gpu.mmu_irq_line() != 0 && lines.attached(kMmuIrq)) any |= raise(kMmuIrq);
      if ((gpu.regs.peek(r::kGpuIrqRawstat) & gpu.regs.peek(r::kGpuIrqMask)) != 0 && lines.attached(kGpuIrq)) any |= raise(kGpuIrq);
      if (!any) break;
    }
    delivering_ = false;
  }
  bool raise(uint32_t line) {
    ++delivered;
    return lines.raise(line);
  }

  MaliMidgardDevice::Config config(const FakePlatformBus::Device& d, bool threads = false) {
    MaliMidgardDevice::Config c;
    c.allocator = &memory;
    c.time = &time;
    c.registers = &window;
    c.device = &d;
    c.resources = &resources;
    c.interrupts = &lines;
    static constexpr const char* kNames[3] = {"job", "mmu", "gpu"};
    for (uint32_t i = 0; i < 3; ++i) {
      const hardware::driver::PlatformInterrupt* found = d.interrupt(kNames[i]);
      if (!found) continue;
      c.lines[i].present = true;
      c.lines[i].number = found->number;
    }
    c.threads = threads;
    return c;
  }
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &memory;
    s.register_spaces = &spaces;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.platform = &bus;
    return s;
  }

 private:
  thread_local static bool delivering_;
};
thread_local bool Board::delivering_ = false;

// A chain ends on the model, and the level-triggered "job" line goes up at once.
static bool complete(Board& b, uint32_t slot, uint8_t code = 0x01) {
  const bool ok = b.gpu.complete(slot, code);
  b.deliver();
  return ok;
}

static ChainRequest request(MaliMidgardAddressSpace& space, ChainKind kind, uint64_t head, uint32_t context = 1) {
  ChainRequest q;
  q.space = &space;
  q.head = head;
  q.kind = kind;
  q.context = context;
  q.uses_tiler = kind == ChainKind::kVertexTiler;
  return q;
}

// Runs housekeeping until `condition` or `limit_us` of virtual time.
template <typename Condition>
static bool run_until(Board& b, MaliMidgardDevice& device, Condition condition, uint64_t limit_us = 1'000'000) {
  for (uint64_t t = 0; t <= limit_us; t += MaliMidgardDevice::kHousekeepingUs) {
    device.poll();
    if (condition()) return true;
    b.time.advance(MaliMidgardDevice::kHousekeepingUs);
  }
  return false;
}

static void test_bring_up() {
  {
    // Wired lines: the wiring check takes RESET_COMPLETED through the "gpu" line; the device runs on interrupts.
    Board b;
    const FakePlatformBus::Device d = node();
    MaliMidgardDevice device;
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
    CHECK(device.started() && device.wiring() == WiringStatus::kWired && !device.polled());
    CHECK(device.line_attached(MaliMidgardDevice::kJobLine) && device.line_attached(MaliMidgardDevice::kMmuLine) &&
          device.line_attached(MaliMidgardDevice::kGpuLine));
    CHECK(b.lines.raised(kGpuIrq) >= 1);
    CHECK(b.resources.powered(d) && b.resources.supply_count(d, "mali") == 1);
    CHECK(device.identity().product && device.identity().product_id() == 0x0860);
    CHECK(b.gpu.regs.peek(r::kJobIrqMask) == MaliMidgardJobManager::kJobIrqAll);
    CHECK(b.gpu.regs.peek(r::kGpuIrqMask) == 0x30081);
    CHECK(strcmp(device.status(), "running") == 0);
    device.stop();
    CHECK(!device.started() && b.lines.total_attached() == 0 && b.resources.all_off());
    CHECK(b.gpu.regs.peek(r::kJobIrqMask) == 0 && b.gpu.regs.peek(r::kGpuIrqMask) == 0);
    device.stop();   // twice is once
  }
  {
    // The lines attach but never reach the CPU: after the 500 ms check the lines are given up and the device is polled.
    Board b;
    b.wired = false;
    const FakePlatformBus::Device d = node();
    MaliMidgardDevice device;
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
    CHECK(device.wiring() == WiringStatus::kNotReachingCpu && device.polled() && b.lines.total_attached() == 0);
    CHECK(strcmp(device.status(), "running, polled") == 0);
  }
  {
    // No lines at all (attach refused): polled, no wiring check.
    Board b;
    b.lines.refuse_attach = true;
    const FakePlatformBus::Device d = node();
    MaliMidgardDevice device;
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone && device.polled());
    CHECK(b.gpu.soft_reset_requests() >= 1);
  }
  {
    // A GPU that completes no reset: start fails, nothing is left on, no line attached.
    Board b;
    b.gpu.soft_reset_works = b.gpu.hard_reset_works = false;
    const FakePlatformBus::Device d = node();
    MaliMidgardDevice device;
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kWiring);
    CHECK(!device.started() && b.resources.all_off() && b.lines.total_attached() == 0);
  }
  {
    // A platform resource fails: nothing touched the registers.
    Board b;
    b.resources.fail("supply_enable", "mali", ResourceStatus::Failed);
    const FakePlatformBus::Device d = node();
    MaliMidgardDevice device;
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kPlatform);
    CHECK(b.resources.all_off() && b.gpu.regs.accesses().empty() && strlen(device.status()) > 0);
  }
  {
    // A bad configuration.
    MaliMidgardDevice device;
    MaliMidgardDevice::Config c;
    CHECK(device.start(c) == MaliMidgardDevice::StartError::kBadConfig && !device.started());
  }
}

static void test_chains() {
  for (int polled = 0; polled < 2; ++polled) {
    Board b;
    b.lines.refuse_attach = polled != 0;
    const FakePlatformBus::Device d = node();
    MaliMidgardDevice device;
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
    MaliMidgardAddressSpace space(b.memory);
    CHECK(space.initialize(device.coherent(), device.features().pa_bits));
    space.set_flush(device.mmu());
    Submission vertex, fragment;
    CHECK(device.submit(request(space, ChainKind::kVertexTiler, 0x10000), &vertex) == JobStatus::kOk);
    CHECK(device.submit(request(space, ChainKind::kFragment, 0x20000), &fragment) == JobStatus::kOk);
    CHECK(b.gpu.slot_running(0) && b.gpu.slot_running(1));
    CHECK(complete(b, 1) && complete(b, 0));
    // Interrupt-driven: the lines ran the fast routines; the thread half (no thread here) runs from wait().
    CHECK(device.wait(vertex, 100'000) == FenceStatus::Done);
    CHECK(device.wait(fragment, 100'000) == FenceStatus::Done);
    CHECK(polled != 0 || b.lines.raised(kJobIrq) >= 1);
    CHECK(device.jobs()->idle());
    // A chain that never ends: wait times out, the watchdog then resets the GPU and the chain fails.
    Submission hung;
    CHECK(device.submit(request(space, ChainKind::kFragment, 0x30000), &hung) == JobStatus::kOk);
    CHECK(device.wait(hung, 1000) == FenceStatus::TimedOut);
    b.gpu.soft_stop_ignored[0] = true;
    b.gpu.hard_stop_ignored[0] = true;
    const uint32_t resets = device.resets();
    CHECK(run_until(b, device, [&] { return device.jobs()->finished(hung); }, 3'000'000));
    CHECK(device.wait(hung, 0) == FenceStatus::Failed);
    CHECK(device.resets() == resets + 1 && !device.lost());
    CHECK(b.gpu.regs.peek(r::kJobIrqMask) == MaliMidgardJobManager::kJobIrqAll);
    // The GPU works after the reset.
    b.gpu.soft_stop_ignored[0] = b.gpu.hard_stop_ignored[0] = false;
    Submission after;
    CHECK(device.submit(request(space, ChainKind::kFragment, 0x40000), &after) == JobStatus::kOk);
    CHECK(complete(b, 0));
    CHECK(device.wait(after, 100'000) == FenceStatus::Done);
    CHECK(device.destroy_context(1, space));
    CHECK(b.gpu.violations().empty());
    for (const std::string& v : b.gpu.violations()) printf("  violation: %s\n", v.c_str());
  }
}

static void test_mmu_fault_reset() {
  // A chain faults on a page the space does not map: the MMU's bottom half records it, the device resets, the chain fails.
  Board b;
  const FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
  MaliMidgardAddressSpace space(b.memory);
  CHECK(space.initialize(device.coherent(), device.features().pa_bits));
  space.set_flush(device.mmu());
  Submission s;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x10000), &s) == JobStatus::kOk);
  const int32_t as = device.mmu()->as_of(space);
  CHECK(as >= 0 && as < 8);
  b.gpu.raise_mmu_fault(static_cast<uint32_t>(as < 0 ? 0 : as), 0x123456000ull, 0x1C1);
  b.deliver();
  CHECK(complete(b, 0, 0x40));   // the slot reports JOB_BUS_FAULT
  CHECK(run_until(b, device, [&] { return device.jobs()->finished(s); }, 1'000'000));
  CHECK(device.wait(s, 0) == FenceStatus::Failed);
  CHECK(device.mmu()->fault_count() >= 1);
  CHECK(!device.lost());
  CHECK(device.destroy_context(1, space));
}

static void test_runtime_suspend() {
  Board b;
  const FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
  MaliMidgardAddressSpace space(b.memory);
  CHECK(space.initialize(device.coherent(), device.features().pa_bits));
  space.set_flush(device.mmu());
  Submission s;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x10000), &s) == JobStatus::kOk);
  // Never while a chain runs.
  b.time.advance(200'000);
  device.poll();
  CHECK(!device.runtime_suspended());
  CHECK(complete(b, 0));
  CHECK(device.wait(s, 100'000) == FenceStatus::Done);
  // 50 ms after the last chain: suspended, only the power domain is off.
  const uint64_t done = b.time.now_us();
  CHECK(run_until(b, device, [&] { return device.runtime_suspended(); }, 200'000));
  CHECK(b.time.now_us() - done >= MaliMidgardDevice::kAutosuspendUs);
  CHECK(!b.resources.powered(d) && b.resources.supply_count(d, "mali") == 1 && b.resources.enable_count(d, "") == 1);
  CHECK(b.gpu.regs.peek(r::kJobIrqMask) == 0 && b.gpu.regs.peek(r::kMmuIrqMask) == 0 && b.gpu.regs.peek(r::kGpuIrqMask) == 0);
  CHECK(b.gpu.regs.peek(r::kL2ReadyLo) == 0 && b.gpu.regs.peek(r::kShaderReadyLo) == 0);
  CHECK(device.runtime_suspends() == 1);
  // A raised line while suspended is not taken (the registers may not answer).
  const uint32_t unhandled = b.lines.unhandled(kJobIrq);
  (void)b.lines.raise(kJobIrq);
  CHECK(b.lines.unhandled(kJobIrq) == unhandled + 1);
  // The next submission wakes it: power domain, the reset sequence, the masks, then the chain.
  const uint32_t soft_resets = b.gpu.soft_reset_requests();
  Submission again;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x20000), &again) == JobStatus::kOk);
  CHECK(!device.runtime_suspended() && b.resources.powered(d));
  CHECK(b.gpu.soft_reset_requests() == soft_resets + 1);
  CHECK(b.gpu.regs.peek(r::kJobIrqMask) == MaliMidgardJobManager::kJobIrqAll && b.gpu.regs.peek(r::kGpuIrqMask) == 0x30081);
  CHECK(b.gpu.slot_running(0));
  CHECK(complete(b, 0));
  CHECK(device.wait(again, 100'000) == FenceStatus::Done);
  // The power domain does not come back: the submission is refused, the device stays suspended and tries again next time.
  CHECK(run_until(b, device, [&] { return device.runtime_suspended(); }, 200'000));
  b.resources.fail("power_on", "", ResourceStatus::Failed);
  Submission refused;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x30000), &refused) == JobStatus::kStopped);
  CHECK(device.runtime_suspended() && !device.lost());
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x30000), &refused) == JobStatus::kOk);
  CHECK(complete(b, 0));
  CHECK(device.wait(refused, 100'000) == FenceStatus::Done);
  // The GPU does not come back from the resume's reset: lost, every later submission refused.
  CHECK(run_until(b, device, [&] { return device.runtime_suspended(); }, 200'000));
  b.gpu.soft_reset_works = b.gpu.hard_reset_works = false;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x40000), &refused) == JobStatus::kStopped);
  CHECK(device.lost() && strncmp(device.status(), "lost", 4) == 0);
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x40000), &refused) == JobStatus::kStopped);
  CHECK(!device.resume());
  device.stop();
  CHECK(b.resources.all_off());
}

static void test_runtime_pm_off_and_counters() {
  Board b;
  const FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  MaliMidgardDevice::Config c = b.config(d);
  c.runtime_pm = false;
  CHECK(device.start(c) == MaliMidgardDevice::StartError::kNone);
  b.time.advance(500'000);
  device.poll();
  CHECK(!device.runtime_suspended() && b.resources.powered(d));
}

static void test_system_suspend() {
  Board b;
  const FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
  MaliMidgardAddressSpace space(b.memory);
  CHECK(space.initialize(device.coherent(), device.features().pa_bits));
  space.set_flush(device.mmu());
  Submission s;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x10000), &s) == JobStatus::kOk);
  // A chain that does not finish: refused after the limit.
  CHECK(!device.suspend());
  CHECK(complete(b, 0));
  CHECK(device.wait(s, 100'000) == FenceStatus::Done);
  CHECK(device.suspend());
  CHECK(b.resources.all_off());
  Submission refused;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x20000), &refused) == JobStatus::kStopped);
  CHECK(device.resume());
  CHECK(b.resources.powered(d) && !device.runtime_suspended());
  CHECK(b.gpu.regs.peek(r::kJobIrqMask) == MaliMidgardJobManager::kJobIrqAll);
  Submission again;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x20000), &again) == JobStatus::kOk);
  CHECK(complete(b, 0));
  CHECK(device.wait(again, 100'000) == FenceStatus::Done);
  CHECK(device.resume());   // not suspended: nothing to do
  CHECK(device.destroy_context(1, space));
  device.stop();
  CHECK(b.resources.all_off());
}

static void test_dvfs_table() {
  MaliMidgardDvfs dvfs;
  CHECK(!dvfs.enabled() && dvfs.decide(1, 2) == 0);
  // <kHz uV> pairs, big-endian, out of order.
  const uint8_t cells[] = {0x00, 0x07, 0xA1, 0x20, 0x00, 0x0F, 0x42, 0x40,    // 500000 kHz, 1.0 V
                           0x00, 0x03, 0x0D, 0x40, 0x00, 0x0C, 0x35, 0x00,    // 200000 kHz, 0.8 V
                           0x00, 0x0C, 0x35, 0x00, 0x00, 0x11, 0x2A, 0x88,    // 800000 kHz, 1.125 V
                           0x00, 0x06, 0x1A, 0x80, 0x00, 0x0D, 0xBB, 0xA0};   // 400000 kHz, 0.9 V
  CHECK(dvfs.load_legacy(ConstByteView(cells, sizeof(cells))));
  CHECK(dvfs.count() == 4 && dvfs.enabled());
  CHECK(dvfs.point(0).hertz == 200'000'000 && dvfs.point(0).microvolts == 800'000);
  CHECK(dvfs.point(3).hertz == 800'000'000 && dvfs.point(3).microvolts == 1'125'000);
  dvfs.set_current(3);
  CHECK(dvfs.decide(46'000, 100'000) == 3);   // above 45 %: the highest
  CHECK(dvfs.decide(42'000, 100'000) == 3);   // between: unchanged
  CHECK(dvfs.decide(40'000, 100'000) == 3);   // 40 % is not below 40 %
  // 20 % of 800 MHz = 160 MHz of work: the lowest point at least 160 / 0.425 = 376 MHz is 400 MHz.
  CHECK(dvfs.decide(20'000, 100'000) == 1);
  CHECK(dvfs.decide(0, 100'000) == 0);
  CHECK(dvfs.decide(200'000, 100'000) == 3);   // more busy than the period: clamped
  CHECK(dvfs.decide(1, 0) == 3);
  dvfs.set_current(0);
  CHECK(dvfs.decide(90'000, 100'000) == 3);
  CHECK(dvfs.decide(10'000, 100'000) == 0);
  dvfs.set_current(9);   // out of range: ignored
  CHECK(dvfs.current() == 0);
  // Malformed tables leave it empty.
  CHECK(!dvfs.load_legacy(ConstByteView(cells, 12)) && dvfs.count() == 0);
  CHECK(!dvfs.load_legacy(ConstByteView()) && dvfs.count() == 0);
  uint8_t repeated[16];
  ByteView(repeated, 16).first(8).copy_from(ConstByteView(cells, 8));
  ByteView(repeated, 16).subview(8, 8).copy_from(ConstByteView(cells, 8));
  CHECK(!dvfs.load_legacy(ConstByteView(repeated, 16)) && dvfs.count() == 0);
  uint8_t zero[8] = {0, 0, 0, 0, 0, 0x0F, 0x42, 0x40};
  CHECK(!dvfs.load_legacy(ConstByteView(zero, 8)) && dvfs.count() == 0);
  // Every truncation and every single bit flip of the table: never more points than pairs, always sorted and unique.
  for (uint32_t n = 0; n <= sizeof(cells); ++n) {
    MaliMidgardDvfs t;
    const bool ok = t.load_legacy(ConstByteView(cells, n));
    CHECK(ok == (n != 0 && n % 8 == 0));
  }
  for (uint32_t bit = 0; bit < sizeof(cells) * 8; ++bit) {
    uint8_t flipped[sizeof(cells)];
    ByteView(flipped, sizeof(flipped)).copy_from(ConstByteView(cells, sizeof(cells)));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    MaliMidgardDvfs t;
    if (!t.load_legacy(ConstByteView(flipped, sizeof(flipped)))) {
      CHECK(t.count() == 0);
      continue;
    }
    CHECK(t.count() == 4);
    for (uint32_t i = 1; i < t.count(); ++i) CHECK(t.point(i - 1).hertz < t.point(i).hertz);
  }
  MaliMidgardDvfs full;
  for (uint32_t i = 0; i < MaliMidgardDvfs::kMaxPoints; ++i) CHECK(full.add({uint64_t{i + 1} * 1'000'000, 900'000}));
  CHECK(!full.add({999'000'000, 900'000}) && !full.add({0, 1}));
}

static void test_dvfs_device() {
  Board b;
  const FakePlatformBus::Device d = node();
  const OperatingPoint points[] = {{200'000'000, 800'000}, {400'000'000, 900'000}, {800'000'000, 1'125'000}};
  MaliMidgardDevice device;
  MaliMidgardDevice::Config c = b.config(d);
  c.operating_points = ArrayView<const OperatingPoint>(points, 3);
  c.runtime_pm = false;
  CHECK(device.start(c) == MaliMidgardDevice::StartError::kNone);
  CHECK(device.scaling() && device.operating_point() == 2);
  CHECK(b.log.contains("set_operating_point gpu@ff9a0000 800000000 1125000"));
  // Idle for a period: the lowest point.
  CHECK(run_until(b, device, [&] { return device.operating_point() == 0; }, 200'000));
  CHECK(b.log.contains("set_operating_point gpu@ff9a0000 200000000 800000"));
  // Busy all the time: the highest.
  MaliMidgardAddressSpace space(b.memory);
  CHECK(space.initialize(device.coherent(), device.features().pa_bits));
  space.set_flush(device.mmu());
  Submission s;
  CHECK(device.submit(request(space, ChainKind::kFragment, 0x10000), &s) == JobStatus::kOk);
  b.time.advance(60'000);
  device.poll();
  CHECK(complete(b, 0));
  CHECK(device.wait(s, 100'000) == FenceStatus::Done);
  CHECK(device.operating_point() == 2);
  // The platform refuses: the point stays.
  b.resources.fail("set_operating_point", "", ResourceStatus::Failed, false);
  CHECK(!run_until(b, device, [&] { return device.operating_point() != 2; }, 200'000));
  CHECK(device.destroy_context(1, space));
  // No table: no scaling.
  Board b2;
  MaliMidgardDevice plain;
  CHECK(plain.start(b2.config(d)) == MaliMidgardDevice::StartError::kNone && !plain.scaling());
}

static void test_registry() {
  Board b;
  FakePlatformBus::Device d = node();
  const uint32_t index = b.bus.add(d);
  // The legacy operating points of the node.
  b.bus.set_property(index, "operating-points", {0x00, 0x03, 0x0D, 0x40, 0x00, 0x0C, 0x35, 0x00, 0x00, 0x0C, 0x35, 0x00, 0x00, 0x11, 0x2A, 0x88});
  hardware::driver::DriverRegistry registry;
  register_mali_midgard(registry);
  {
    hardware::driver::DriverHost host(registry, b.services());
    const hardware::driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    CHECK(started.started == 1 && host.count() == 1);
    hardware::driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && strstr(instance->name(), "T860") != nullptr);
    CHECK(strcmp(instance->status(), "running") == 0);
    hardware::IGpuProbe* probe = instance ? instance->probe() : nullptr;
    CHECK(probe && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1 && probe->start() && probe->resume());
    CHECK(instance && instance->shader_backend() != nullptr);
#if defined(MALI_MIDGARD_GRAPHICS_DEVICE)
    // The 3D device (host builds only: status file), ready while the instance runs.
    CHECK(instance && instance->graphics_device() != nullptr && instance->graphics_device()->info().accelerated);
#endif
    CHECK(b.log.contains("set_operating_point gpu@ff9a0000 800000000 1125000"));
    CHECK(host.suspend_all() == 1 && b.resources.all_off());
    CHECK(host.resume_all() == 1 && b.resources.powered(b.bus.at(index)));
  }
  CHECK(b.resources.all_off() && b.lines.total_attached() == 0);
  // Every compatible of section 1.1 binds; a Bifrost part does not.
  static const char* kNodes[] = {"arm,mali-t604", "arm,mali-t624", "arm,mali-t628", "arm,mali-t720", "arm,mali-t760",
                                 "arm,mali-t820", "arm,mali-t830", "arm,mali-t860", "arm,mali-t880", "amlogic,meson-gxm-mali"};
  for (const char* compatible : kNodes) {
    hardware::driver::PlatformDevice n = node(compatible);
    CHECK(registry.match_platform(n));
  }
  hardware::driver::PlatformDevice bifrost = node("arm,mali-g52");
  CHECK(!registry.match_platform(bifrost));
}

static void test_threads() {
  // The DeferredWork thread and the housekeeping thread: chains from two threads, completions from a third.
  Board b;
  const FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  MaliMidgardDevice::Config c = b.config(d, true);
  c.runtime_pm = false;
  CHECK(device.start(c) == MaliMidgardDevice::StartError::kNone && device.threaded());
  MaliMidgardAddressSpace space(b.memory);
  CHECK(space.initialize(device.coherent(), device.features().pa_bits));
  space.set_flush(device.mmu());
  std::atomic<bool> done{false};
  std::thread completer([&] {
    while (!done.load()) {
      for (uint32_t slot = 0; slot < 2; ++slot) {
        if (b.gpu.slot_running(slot)) (void)complete(b, slot);
      }
      std::this_thread::yield();
    }
  });
  std::atomic<uint32_t> signalled{0};
  auto submitter = [&](ChainKind kind, uint64_t base) {
    for (uint32_t i = 0; i < 40; ++i) {
      Submission s;
      if (device.submit(request(space, kind, base + i * 0x100), &s) != JobStatus::kOk) continue;
      if (device.wait(s, 5'000'000) == FenceStatus::Done) ++signalled;
    }
  };
  std::thread one(submitter, ChainKind::kFragment, 0x100000);
  std::thread two(submitter, ChainKind::kVertexTiler, 0x200000);
  one.join();
  two.join();
  done.store(true);
  completer.join();
  CHECK(signalled.load() == 80);
  CHECK(device.destroy_context(1, space));
  device.stop();
  CHECK(b.resources.all_off() && b.lines.total_attached() == 0);
}

int main() {
  test_bring_up();
  test_chains();
  test_mmu_fault_reset();
  test_runtime_suspend();
  test_runtime_pm_off_and_counters();
  test_system_suspend();
  test_dvfs_table();
  test_dvfs_device();
  test_registry();
  test_threads();
  if (g_failed) {
    printf("MaliMidgardDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardDeviceTest: all passed\n");
  return 0;
}
