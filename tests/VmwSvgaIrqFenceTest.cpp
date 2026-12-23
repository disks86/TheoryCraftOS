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

// Interrupts and fences of the SVGA II path (Svga.md 4, 7.1 step 9, 7.2 step 6, 10.2 step 4, 10.4, 14) against the device model: installing the
// message line, the stale-status acknowledge, the mask with its reference counts and its acknowledge-then-unmask order, the fast routine, the self-check
// (passing and failing), FIFO_PROGRESS waking a writer of a full FIFO, fence sequences with their wrap and the 2^24 rule, the fence goal, the timeout,
// the no-fence fallback, stop() failing outstanding fences, and several threads emitting and waiting at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct FakeMessageTarget final : IVmwSvgaMessageTarget {
  bool refuse = false;
  bool programmed = false;
  uint32_t vector = 0;
  uint32_t clears = 0;
  bool program_message(uint32_t v) override {
    if (refuse) return false;
    programmed = true;
    vector = v;
    return true;
  }
  void clear_message() override {
    programmed = false;
    ++clears;
  }
};

struct Rig : IVmwSvgaIrqListener {
  explicit Rig(const DeviceConfig& c) : device(c), registers(c.personality, device), fifo(registers, device.fifo(), time), irq(registers, time),
                                          fences(registers, &fifo, irq, time), sink(fifo) {}
  ~Rig() { irq.uninstall(); }   // (the thread half calls into the members below: stop it before they go)

  void on_irq_flags(uint32_t flags) override {
    {
      std::lock_guard<std::mutex> guard(mutex);
      flags_seen |= flags;
      ++calls;
    }
    if (flags & (reg::kIrqflagAnyFence | reg::kIrqflagFenceGoal | reg::kIrqflagRegFenceGoal)) fences.update();
  }

  // identify, enable (FIFO), interrupts, fences.
  bool bring_up(bool with_line) {
    if (identify(registers, &device.fifo(), true, info) != IdentifyStatus::Ok) return false;
    const VmwSvgaEnableResult enabled = enable_device(registers, info, &fifo, false, saved);
    if (enabled.status != EnableStatus::Ok) return false;
    if (with_line) device.interrupt_line = [this] { (void)lines.raise(irq.line()); };
    (void)irq.install(info.has(reg::kCapIrqmask), with_line ? &lines : nullptr, with_line ? &target : nullptr, this);
    if (irq.supported()) fifo.set_waiter(&waiter);
    fences.start(info, enabled.fence, &sink);
    return true;
  }
  uint32_t flags() {
    std::lock_guard<std::mutex> guard(mutex);
    return flags_seen;
  }

  FakeVmwSvgaDevice device;
  VmwSvgaRegisterFile registers;
  FakeDriverTime time;
  FakeInterruptLines lines;          // (before the interrupt layer: it detaches from them when destroyed)
  FakeMessageTarget target;
  VmwSvgaFifo fifo;
  VmwSvgaIrq irq;
  VmwSvgaFences fences;
  VmwSvgaFifoSink sink;
  VmwSvgaFifoProgressWaiter waiter{irq};
  VmwSvgaDeviceInfo info;
  VmwSvgaSavedRegisters saved;
  std::mutex mutex;
  uint32_t flags_seen = 0;
  uint32_t calls = 0;
};

uint32_t writes_to(const FakeVmwSvgaDevice& d, uint32_t index, size_t from = 0) {
  uint32_t n = 0;
  for (size_t i = from; i < d.register_writes.size(); ++i) n += d.register_writes[i].first == index;
  return n;
}

void test_fence_sequence_rule() {
  CHECK(fence_sequence_passed(5, 5));
  CHECK(fence_sequence_passed(6, 5));
  CHECK(!fence_sequence_passed(4, 5));
  CHECK(fence_sequence_passed(2, 0xFFFFFFFFu));            // across the wrap
  CHECK(!fence_sequence_passed(0xFFFFFFFFu, 2));
  CHECK(fence_sequence_passed(5 + (1u << 24) - 1, 5));
  CHECK(!fence_sequence_passed(5 + (1u << 24), 5));        // further than 2^24 ahead counts as not yet (an old value)
}

void test_install_without_irqmask() {
  DeviceConfig c;
  c.capabilities &= ~reg::kCapIrqmask;
  Rig rig(c);
  CHECK(rig.bring_up(true));
  CHECK(!rig.irq.supported());
  CHECK(!rig.irq.delivered());
  CHECK(rig.device.irq_status_reads == 0);                 // a device without interrupts: the status port is never touched
  CHECK(!rig.target.programmed);
  CHECK(rig.lines.total_attached() == 0);
  rig.irq.enable(reg::kIrqflagAnyFence);                   // counts only
  CHECK(writes_to(rig.device, reg::kRegIrqmask) == 0);
  rig.irq.disable(reg::kIrqflagAnyFence);
  bool ok = rig.irq.self_check([] { return false; });
  CHECK(ok);                                               // nothing to check
}

void test_install_with_line() {
  DeviceConfig c;
  Rig rig(c);
  rig.device.pending_irq = 0;
  CHECK(identify(rig.registers, &rig.device.fifo(), true, rig.info) == IdentifyStatus::Ok);
  // Stale bits: set by hand (the model sets them only for enabled flags).
  rig.device.reg_ref(reg::kRegIrqmask) = 0;
  rig.device.pending_irq = reg::kIrqflagError | reg::kIrqflagAnyFence;
  const size_t before = rig.device.register_writes.size();
  CHECK(rig.irq.install(true, &rig.lines, &rig.target, &rig));
  CHECK(rig.irq.delivered());
  CHECK(rig.device.pending_irq == 0);                      // read and written back
  CHECK(rig.target.programmed && rig.target.vector == 0x40);
  CHECK(rig.lines.attached(rig.irq.line()) == 1);
  CHECK(writes_to(rig.device, reg::kRegIrqmask, before) == 0);   // the mask stays 0 (7.1 step 9)
  rig.irq.uninstall();
  CHECK(rig.lines.attached(rig.irq.line()) == 0);
  CHECK(!rig.target.programmed && rig.target.clears == 1);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
  rig.irq.uninstall();                                     // twice is harmless
  CHECK(rig.target.clears == 1);
}

void test_install_fallbacks() {
  {  // attach refused: polling, the message cleared again
    Rig rig(DeviceConfig{});
    CHECK(identify(rig.registers, &rig.device.fifo(), true, rig.info) == IdentifyStatus::Ok);
    rig.lines.refuse_attach = true;
    CHECK(!rig.irq.install(true, &rig.lines, &rig.target, &rig));
    CHECK(rig.irq.supported() && !rig.irq.delivered());
    CHECK(!rig.target.programmed && rig.target.clears == 1);
  }
  {  // no message line left
    Rig rig(DeviceConfig{});
    rig.lines.message_lines_left = 0;
    CHECK(!rig.irq.install(true, &rig.lines, &rig.target, &rig));
    CHECK(!rig.target.programmed && rig.target.clears == 0);
  }
  {  // no MSI capability on the function
    Rig rig(DeviceConfig{});
    rig.target.refuse = true;
    CHECK(!rig.irq.install(true, &rig.lines, &rig.target, &rig));
    CHECK(rig.lines.total_attached() == 0);
  }
  {  // no lines at all
    Rig rig(DeviceConfig{});
    CHECK(!rig.irq.install(true, nullptr, nullptr, &rig));
    CHECK(rig.irq.supported());
  }
}

void test_mask_reference_counts() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(true));
  rig.device.pending_irq = reg::kIrqflagAnyFence;          // an old fence event
  const size_t before = rig.device.register_writes.size();
  rig.irq.enable(reg::kIrqflagAnyFence);
  CHECK(rig.device.pending_irq == 0);                      // acknowledged first
  CHECK(rig.device.register_writes.size() == before + 1 && rig.device.register_writes.back().first == reg::kRegIrqmask &&
        rig.device.register_writes.back().second == reg::kIrqflagAnyFence);
  rig.irq.enable(reg::kIrqflagAnyFence | reg::kIrqflagError);   // ANY_FENCE already on: only ERROR is new
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == (reg::kIrqflagAnyFence | reg::kIrqflagError));
  CHECK(rig.irq.references(0) == 2 && rig.irq.references(4) == 1);
  const size_t mid = rig.device.register_writes.size();
  rig.irq.disable(reg::kIrqflagAnyFence);                  // one user left: no write
  CHECK(rig.device.register_writes.size() == mid);
  rig.irq.disable(reg::kIrqflagAnyFence);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == reg::kIrqflagError);
  rig.irq.disable(reg::kIrqflagAnyFence);                  // more disables than enables: ignored
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == reg::kIrqflagError);
  rig.irq.disable(reg::kIrqflagError);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0 && rig.irq.enabled() == 0);
}

void test_fast_routine() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(true));
  CHECK(!rig.irq.on_interrupt());                          // status 0: not ours (the line is shared)
  rig.irq.enable(reg::kIrqflagError);
  rig.device.raise_irq(reg::kIrqflagError);                // the model pulls the line itself
  CHECK(rig.irq.wait_until([&] { return (rig.flags() & reg::kIrqflagError) != 0; }, 1'000'000));
  CHECK(rig.device.pending_irq == 0);                      // acknowledged in the routine
  CHECK(rig.lines.raised(rig.irq.line()) >= 1 && rig.lines.unhandled(rig.irq.line()) == 0);
  // A dead device (all-ones) is not taken for an interrupt.
  rig.device.dead = true;
  CHECK(!rig.irq.on_interrupt());
  rig.device.dead = false;
  rig.irq.disable(reg::kIrqflagError);
}

void test_self_check() {
  {  // with a line: ANY_FENCE arrives through it
    Rig rig(DeviceConfig{});
    CHECK(rig.bring_up(true));
    bool ok = rig.irq.self_check([&] {
      uint64_t f = 0;
      return rig.fences.emit(&f) == FenceEmitStatus::Ok;
    });
    CHECK(ok);
    CHECK(rig.irq.delivered() && rig.irq.self_checked());
    CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);   // mask 0 again
    CHECK(rig.device.sync_writes.size() >= 1);
  }
  {  // polling: the bit is found in the status register
    Rig rig(DeviceConfig{});
    CHECK(rig.bring_up(false));
    bool ok = rig.irq.self_check([&] {
      uint64_t f = 0;
      return rig.fences.emit(&f) == FenceEmitStatus::Ok;
    });
    CHECK(ok);
  }
  {  // the interrupt never arrives: the line is given up, the unit polls
    Rig rig(DeviceConfig{});
    CHECK(rig.bring_up(true));
    rig.device.drop_interrupts = true;
    bool ok = rig.irq.self_check([&] {
      uint64_t f = 0;
      return rig.fences.emit(&f) == FenceEmitStatus::Ok;
    });
    CHECK(!ok);
    CHECK(!rig.irq.delivered());
    CHECK(rig.lines.total_attached() == 0 && !rig.target.programmed);
    CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
    // Fences still work by polling.
    uint64_t f = 0;
    CHECK(rig.fences.emit(&f) == FenceEmitStatus::Ok);
    CHECK(rig.fences.wait(f) == FenceStatus::Done);
  }
  {  // the fence cannot be emitted
    Rig rig(DeviceConfig{});
    CHECK(rig.bring_up(false));
    bool ok = rig.irq.self_check([] { return false; });
    CHECK(!ok);
    CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
  }
}

void test_fences_polling() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(false));
  rig.device.set_fifo_word(reg::kFifoFence, 0);
  uint64_t a = 0, b = 0;
  CHECK(rig.fences.emit(&a) == FenceEmitStatus::Ok);
  CHECK(rig.fences.emit(&b) == FenceEmitStatus::Ok);
  CHECK(a == 1 && b == 2);
  CHECK(rig.device.executed.size() == 2 && rig.device.executed[0].id == cmd::kFence && rig.device.executed[0].words[1] == 1 &&
        rig.device.executed[1].words[1] == 2);
  CHECK(rig.fences.wait(b) == FenceStatus::Done);
  CHECK(rig.fences.finished(a));
  CHECK(rig.fences.outstanding() == 0);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
  CHECK(rig.fences.wait(0) == FenceStatus::Failed);        // never handed out
  CHECK(rig.fences.wait(99) == FenceStatus::Failed);
}

void test_fence_wrap() {
  Rig rig(DeviceConfig{});
  rig.device.set_fifo_word(reg::kFifoFence, 0);
  CHECK(identify(rig.registers, &rig.device.fifo(), true, rig.info) == IdentifyStatus::Ok);
  const VmwSvgaEnableResult enabled = enable_device(rig.registers, rig.info, &rig.fifo, false, rig.saved);
  CHECK(enabled.status == EnableStatus::Ok);
  (void)rig.irq.install(true, nullptr, nullptr, &rig);
  rig.device.set_fifo_word(reg::kFifoFence, 0xFFFFFFFEu);
  rig.fences.start(rig.info, 0xFFFFFFFEu, &rig.sink);    // 14.5: the counter starts at the device's fence
  uint64_t f[3];
  for (uint64_t& x : f) CHECK(rig.fences.emit(&x) == FenceEmitStatus::Ok);
  CHECK(rig.device.executed.size() == 3);
  CHECK(rig.device.executed[0].words[1] == 0xFFFFFFFFu);
  CHECK(rig.device.executed[1].words[1] == 1);            // 0 skipped
  CHECK(rig.device.executed[2].words[1] == 2);
  CHECK(rig.fences.wait(f[2]) == FenceStatus::Done);
  CHECK(rig.fences.last_read() == 2);
}

void test_fence_timeout_and_stop() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(false));
  rig.device.stalled = true;
  uint64_t f = 0;
  CHECK(rig.fences.emit(&f) == FenceEmitStatus::Ok);
  const uint64_t t0 = rig.time.now_us();
  CHECK(rig.fences.wait(f) == FenceStatus::TimedOut);
  CHECK(rig.time.now_us() - t0 >= VmwSvgaFences::kDefaultWaitUs);
  CHECK(rig.irq.enabled() == 0 && rig.device.reg_value(reg::kRegIrqmask) == 0);   // nothing left enabled
  // The device comes back later.
  rig.time.at(1000, [&] {
    rig.device.stalled = false;
    rig.device.process();
  });
  CHECK(rig.fences.wait(f, 100'000) == FenceStatus::Done);
  // stop(): what is outstanding fails.
  rig.device.stalled = true;
  uint64_t g = 0, h = 0;
  CHECK(rig.fences.emit(&g) == FenceEmitStatus::Ok);
  CHECK(rig.fences.emit(&h) == FenceEmitStatus::Ok);
  rig.fences.stop();
  CHECK(rig.fences.wait(g, 0) == FenceStatus::Failed);
  CHECK(rig.fences.wait(h, 0) == FenceStatus::Failed);
  uint64_t x = 0;
  CHECK(rig.fences.emit(&x) == FenceEmitStatus::NotStarted);
}

void test_sink_failure() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(false));
  rig.fifo.unconfigure();
  uint64_t f = 0;
  const uint32_t before = rig.fences.last_sequence();
  CHECK(rig.fences.emit(&f) == FenceEmitStatus::SinkFailed);
  CHECK(rig.fences.last_sequence() == before);            // taken back
  CHECK(rig.fences.timeline().last_created() == 0);
}

void test_fence_goal_with_line() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(true));
  CHECK(rig.fences.uses_goal());
  rig.device.stalled = true;
  uint64_t f = 0;
  CHECK(rig.fences.emit(&f) == FenceEmitStatus::Ok);
  const uint32_t sequence = rig.fences.last_sequence();
  std::atomic<bool> mask_seen{false};
  std::thread device_thread([&] {
    // Wait until the waiter has set the goal and unmasked FENCE_GOAL, then let the device run.
    for (int i = 0; i < 2000; ++i) {
      if (rig.device.reg_value(reg::kRegIrqmask) & reg::kIrqflagFenceGoal) {
        mask_seen = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    rig.device.stalled = false;
    rig.device.process();
  });
  CHECK(rig.fences.wait(f) == FenceStatus::Done);
  device_thread.join();
  CHECK(mask_seen.load());
  CHECK(rig.device.fifo_word(reg::kFifoFenceGoal) == sequence);
  CHECK((rig.irq.seen() & reg::kIrqflagFenceGoal) != 0);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);   // step 4: mask cleared
}

void test_fence_goal_virtualbox_quirk() {
  // A second waiter holds ANY_FENCE: a VirtualBox-like device then raises no FENCE_GOAL, but ANY_FENCE wakes both.
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(true));
  rig.device.goal_only_without_any_fence = true;
  rig.device.stalled = true;
  uint64_t f = 0, g = 0;
  CHECK(rig.fences.emit(&f) == FenceEmitStatus::Ok);
  CHECK(rig.fences.emit(&g) == FenceEmitStatus::Ok);
  std::atomic<int> done{0};
  std::thread a([&] { done += rig.fences.wait(f) == FenceStatus::Done; });
  std::thread b([&] { done += rig.fences.wait(g) == FenceStatus::Done; });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  rig.device.stalled = false;
  rig.device.process();
  a.join();
  b.join();
  CHECK(done == 2);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
}

void test_no_fence_fallback() {
  DeviceConfig c;
  c.fifo_capabilities &= ~reg::kFifoCapFence;
  c.capabilities &= ~reg::kCapIrqmask;                    // QEMU-like: no fences, no interrupts
  Rig rig(c);
  CHECK(rig.bring_up(false));
  CHECK(!rig.fences.emits_commands());
  rig.device.set_fifo_word(reg::kFifoFence, 0);
  rig.fences.start(rig.info, 0, &rig.sink);
  uint64_t a = 0, b = 0;
  CHECK(rig.fences.emit(&a) == FenceEmitStatus::Ok);
  CHECK(rig.fences.emit(&b) == FenceEmitStatus::Ok);
  CHECK(rig.device.executed.empty());                      // no SVGA_CMD_FENCE is ever sent (QEMU would misread its body)
  const size_t syncs = rig.device.sync_writes.size();
  rig.device.busy_reads = 2;
  CHECK(rig.fences.wait(a) == FenceStatus::Done);
  CHECK(rig.device.sync_writes.size() == syncs + 1);       // SYNC, then BUSY polled to 0
  CHECK(rig.device.fifo_word(reg::kFifoFence) == 2);       // the guest's own counter, written once idle
  CHECK(rig.fences.finished(b));
  // A device that never goes idle: timed out.
  uint64_t x = 0;
  CHECK(rig.fences.emit(&x) == FenceEmitStatus::Ok);
  rig.device.busy_reads = 1u << 30;
  CHECK(rig.fences.wait(x, 20'000) == FenceStatus::TimedOut);
}

void test_fifo_progress_wakes_writer() {
  // Svga.md 18 step 4: FIFO_PROGRESS wakes a writer of a full FIFO.
  DeviceConfig c;
  c.fifo_bytes = c.fifo_memory_bytes = 4096 + 12 * 1024;
  Rig rig(c);
  CHECK(rig.bring_up(true));
  rig.device.stalled = true;
  std::vector<uint8_t> update(20);
  const uint32_t words[5] = {cmd::kUpdate, 0, 0, 8, 8};
  for (int i = 0; i < 20; ++i) update[i] = static_cast<uint8_t>(words[i / 4] >> (8 * (i % 4)));
  for (int i = 0; i < 600; ++i)                             // 12 KiB of ring: 614 updates fit before it is full
    CHECK(rig.fifo.write(ConstByteView(update.data(), update.size())) == FifoStatus::Ok);
  CHECK(rig.fifo.full_waits() == 0);
  std::atomic<bool> finished{false};
  std::thread writer([&] {
    for (int i = 0; i < 40; ++i) (void)rig.fifo.write(ConstByteView(update.data(), update.size()));
    finished = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK(!finished.load());
  rig.device.stalled = false;
  rig.device.process();                                     // FIFO_PROGRESS raised: the writer goes on
  writer.join();
  CHECK(finished.load());
  CHECK(rig.fifo.full_waits() > 0);
  CHECK(rig.irq.progress_events() > 0);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
}

void test_threads() {
  Rig rig(DeviceConfig{});
  CHECK(rig.bring_up(true));
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&] {
      for (int i = 0; i < 50; ++i) {
        uint64_t f = 0;
        if (rig.fences.emit(&f) != FenceEmitStatus::Ok) return;
        if (rig.fences.wait(f) == FenceStatus::Done) ++done;
      }
    });
  for (std::thread& t : threads) t.join();
  CHECK(done == 200);
  CHECK(rig.fences.outstanding() == 0);
  // Sequences in the stream are strictly increasing (emitters are serialized).
  uint32_t last = 0;
  bool increasing = true;
  for (const auto& e : rig.device.executed)
    if (e.id == cmd::kFence) {
      increasing &= e.words[1] > last;
      last = e.words[1];
    }
  CHECK(increasing);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
}

}  // namespace

int main() {
  test_fence_sequence_rule();
  test_install_without_irqmask();
  test_install_with_line();
  test_install_fallbacks();
  test_mask_reference_counts();
  test_fast_routine();
  test_self_check();
  test_fences_polling();
  test_fence_wrap();
  test_fence_timeout_and_stop();
  test_sink_failure();
  test_fence_goal_with_line();
  test_fence_goal_virtualbox_quirk();
  test_no_fence_fallback();
  test_fifo_progress_wakes_writer();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaIrqFenceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaIrqFenceTest: all passed\n");
  return 0;
}
