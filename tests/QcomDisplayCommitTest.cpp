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

// Frame commit (DisplayMdpDpu.md 10.1 .. 10.3) against a register model of the CTL and the interrupt registers whose "hardware" acts on
// the virtual clock: the vsync latches the flush, a START raises the CTL start and later the PINGPONG done, a writeback raises WB done.
// Covers video, command (whole and in halves, with the wait for a pending frame), writeback, every 84 ms timeout, a flush that does
// not take effect, a block without power, interrupts delivered by a routine versus polled, and start/stop of the interrupts.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCommit.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// SM8550 (DPU 9): CTL0, INTF1 (DSI), PINGPONG0, WB2.
struct Bench {
  const Catalog& catalog = *find_catalog(9, 0);
  RegisterModel mdp{"mdp", 0x200000};
  FakeDriverTime time;
  DpuInterrupts irqs{mdp, catalog};
  IrqEvents events;
  Ctl ctl{mdp, catalog, catalog.ctl[0]};
  uint32_t flush_reg = catalog.ctl[0].base + ctl_reg::kFlush;
  uint32_t start_reg = catalog.ctl[0].base + ctl_reg::kStart;

  Bench() {
    for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
      if (!((irqs.present_mask() >> r) & 1)) continue;
      IrqRegisterSet set;
      if (!irq_register_set(irqs.layout(), r, &set)) continue;
      mdp.define(set.status).read_only();
      mdp.define(set.clear).write_one_to_clear().clears(set.status);
    }
    irqs.reset();
    mdp.clear_log();
  }
  // The hardware raises an interrupt: its STATUS bit.
  void raise(IrqIndex irq) {
    IrqRegisterSet set;
    if (!irq_register_set(irqs.layout(), irq_register(irq), &set)) return;
    mdp.poke_bits(set.status, 1u << irq_bit(irq));
  }
  bool enabled(IrqIndex irq) { return irqs.enabled(irq); }
};

}  // namespace

static void test_video() {
  Bench b;
  const IrqIndex vsync = b.catalog.find_intf(1)->irq_vsync;
  CHECK(vsync != 0);
  CommitPath path(b.irqs, b.events, b.time, false, b.ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(path.commit() == CommitError::NotStarted);
  CHECK(path.start() == CommitError::None && path.started() && b.enabled(vsync));
  // The vsync 10 ms after the flush latches it (CTL_FLUSH reads 0 again).
  b.mdp.define(b.flush_reg).on_write([&](uint64_t value) {
    if (value != 0) b.time.at(10'000, [&] { b.mdp.poke(b.flush_reg, 0); b.raise(vsync); });
  });
  CHECK(b.ctl.flush_sspp(SsppId::Dma0) == CtlError::None);
  const uint32_t mask = b.ctl.pending_flush();
  CHECK(path.commit() == CommitError::None);
  CHECK(b.mdp.writes_to(b.flush_reg) == std::vector<uint64_t>{mask} && b.ctl.pending_flush() == 0);
  CHECK(b.time.total_delay_us() >= 10'000 && b.time.total_delay_us() < 12'000);
  CHECK(b.events.count(vsync) == 1);

  // No vsync: 84 ms, then Timeout.
  Bench t;
  CommitPath late(t.irqs, t.events, t.time, false, t.ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(late.start() == CommitError::None);
  CHECK(late.commit() == CommitError::Timeout && t.time.total_delay_us() >= kFrameTimeoutUs);
  // A vsync in the last interval still counts.
  Bench edge;
  CommitPath just(edge.irqs, edge.events, edge.time, false, edge.ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(just.start() == CommitError::None);
  edge.time.at(kFrameTimeoutUs, [&] { edge.raise(vsync); });
  CHECK(just.commit() == CommitError::None && edge.time.total_delay_us() == kFrameTimeoutUs);

  // The vsync comes but the flush is still pending.
  Bench s;
  CommitPath stuck(s.irqs, s.events, s.time, false, s.ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(stuck.start() == CommitError::None);
  s.mdp.define(s.flush_reg).on_write([&](uint64_t) { s.time.at(5'000, [&] { s.raise(vsync); }); });
  CHECK(s.ctl.flush_sspp(SsppId::Dma0) == CtlError::None);
  CHECK(stuck.commit() == CommitError::FlushStuck);

  // Power lost: the interrupt registers read all ones.
  Bench g;
  CommitPath gone(g.irqs, g.events, g.time, false, g.ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(gone.start() == CommitError::None);
  g.mdp.set_dead(true);
  CHECK(gone.commit() == CommitError::DeviceGone && g.time.total_delay_us() < kFrameTimeoutUs);

  // stop() disables the vsync again.
  path.stop();
  CHECK(!path.started() && !b.enabled(vsync) && path.commit() == CommitError::NotStarted);
  CHECK(b.mdp.violations().empty() && s.mdp.violations().empty());
}

static void test_delivered() {
  // An attached interrupt routine dispatches; the wait loop does not touch the STATUS registers itself.
  Bench b;
  const IrqIndex vsync = b.catalog.find_intf(1)->irq_vsync;
  CommitPath path(b.irqs, b.events, b.time, true, b.ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(path.start() == CommitError::None);
  IrqRegisterSet set;
  CHECK(irq_register_set(b.irqs.layout(), irq_register(vsync), &set));
  b.mdp.define(b.flush_reg).on_write([&](uint64_t) {
    b.time.at(3'000, [&] {
      b.mdp.poke(b.flush_reg, 0);
      b.raise(vsync);
      (void)b.irqs.dispatch(&IrqEvents::handler, &b.events);   // the interrupt routine
    });
  });
  const uint64_t status_reads = b.mdp.read_count(set.status);
  CHECK(path.commit() == CommitError::None);
  CHECK(b.mdp.read_count(set.status) == status_reads + 1);   // only the routine's read
  // The handler ignores an index beyond the table.
  IrqEvents::handler(&b.events, static_cast<IrqIndex>(IrqEvents::kSlots));
  CHECK(b.events.count(static_cast<IrqIndex>(IrqEvents::kSlots)) == 0);
}

static void test_command() {
  Bench b;
  const IrqIndex start_irq = b.catalog.ctl[0].irq_start;
  const IrqIndex done_irq = b.catalog.find_pingpong(0)->irq_done;
  CHECK(start_irq != 0 && done_irq != 0);
  CommitPath path(b.irqs, b.events, b.time, false, b.ctl, CommitMode::Command, CommitInterrupts{0, start_irq, done_irq});
  CHECK(path.start() == CommitError::None && b.enabled(start_irq) && b.enabled(done_irq));
  // START: the CTL start 100 us later, the frame sent 12 ms later.
  uint32_t starts = 0;
  b.mdp.define(b.start_reg).on_write([&](uint64_t) {
    ++starts;
    b.time.at(100, [&] { b.raise(start_irq); });
    b.time.at(12'000, [&] { b.raise(done_irq); });
  });
  CHECK(b.ctl.flush_mixer(0) == CtlError::None);
  const uint32_t mask = b.ctl.pending_flush();
  CHECK(path.commit() == CommitError::None && starts == 1 && !path.frame_pending());
  CHECK(b.mdp.wrote_in_order({{b.flush_reg, mask}, {b.start_reg, 1}}));
  CHECK(b.time.total_delay_us() >= 12'000 && b.time.total_delay_us() < 14'000);
  // In halves: the second start waits for the first frame's done.
  const uint64_t before = b.time.total_delay_us();
  CHECK(path.start_frame() == CommitError::None && path.frame_pending());
  CHECK(b.time.total_delay_us() - before < 2'000);
  CHECK(path.start_frame() == CommitError::None && starts == 3);
  CHECK(b.time.total_delay_us() - before >= 12'000);   // it waited for frame 2's done before starting frame 3
  CHECK(path.wait_frame_done() == CommitError::None && !path.frame_pending());
  CHECK(path.wait_frame_done() == CommitError::None);   // nothing pending

  // No CTL start: 84 ms, nothing left pending.
  Bench t;
  CommitPath late(t.irqs, t.events, t.time, false, t.ctl, CommitMode::Command, CommitInterrupts{0, start_irq, done_irq});
  CHECK(late.start() == CommitError::None);
  CHECK(late.commit() == CommitError::Timeout && !late.frame_pending() && t.time.total_delay_us() >= kFrameTimeoutUs);
  // The start comes but the frame never finishes.
  Bench d;
  CommitPath hung(d.irqs, d.events, d.time, false, d.ctl, CommitMode::Command, CommitInterrupts{0, start_irq, done_irq});
  CHECK(hung.start() == CommitError::None);
  d.mdp.define(d.start_reg).on_write([&](uint64_t) { d.time.at(50, [&] { d.raise(start_irq); }); });
  CHECK(hung.start_frame() == CommitError::None);
  const uint64_t t0 = d.time.total_delay_us();
  CHECK(hung.wait_frame_done() == CommitError::Timeout && !hung.frame_pending() && d.time.total_delay_us() - t0 >= kFrameTimeoutUs);
  // A video path cannot start a command frame.
  Bench v;
  CommitPath video(v.irqs, v.events, v.time, false, v.ctl, CommitMode::Video, CommitInterrupts{v.catalog.find_intf(1)->irq_vsync, 0, 0});
  CHECK(video.start() == CommitError::None && video.start_frame() == CommitError::NotStarted && video.wait_frame_done() == CommitError::NotStarted);
  path.stop();
  CHECK(!b.enabled(start_irq) && !b.enabled(done_irq));
}

static void test_writeback_and_start() {
  Bench b;
  const WbConfig* wb2 = b.catalog.find_wb(2);
  CHECK(wb2 != nullptr && wb2->irq_done != 0);
  CommitPath path(b.irqs, b.events, b.time, false, b.ctl, CommitMode::Writeback, CommitInterrupts{0, 0, wb2->irq_done});
  CHECK(path.start() == CommitError::None);
  b.mdp.define(b.start_reg).on_write([&](uint64_t) { b.time.at(7'000, [&] { b.raise(wb2->irq_done); }); });
  CHECK(b.ctl.flush_wb(2) == CtlError::None);
  CHECK(path.commit() == CommitError::None);
  CHECK(b.mdp.writes_to(b.start_reg).size() == 1 && b.time.total_delay_us() >= 7'000);
  Bench t;
  CommitPath late(t.irqs, t.events, t.time, false, t.ctl, CommitMode::Writeback, CommitInterrupts{0, 0, wb2->irq_done});
  CHECK(late.start() == CommitError::None && late.commit() == CommitError::Timeout);

  // start() with a missing interrupt leaves nothing enabled.
  Bench m;
  const IrqIndex start_irq = m.catalog.ctl[0].irq_start;
  CommitPath missing(m.irqs, m.events, m.time, false, m.ctl, CommitMode::Command, CommitInterrupts{0, start_irq, 0});
  CHECK(missing.start() == CommitError::NoInterrupt && !missing.started() && !m.enabled(start_irq));
  // An interrupt on a register this DPU lacks (INTF8 on SM8550).
  CommitPath absent(m.irqs, m.events, m.time, false, m.ctl, CommitMode::Video, CommitInterrupts{irq_index(IrqRegister::Intf8, 0), 0, 0});
  CHECK(absent.start() == CommitError::NoInterrupt);
  // start() twice is harmless.
  CHECK(path.start() == CommitError::None && path.started());
}

int main() {
  test_video();
  test_delivered();
  test_command();
  test_writeback_and_start();
  if (g_failed != 0) {
    printf("QcomDisplayCommitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayCommitTest: all passed\n");
  return 0;
}
