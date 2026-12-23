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

// The paths an interrupt routine shares with a waiting thread, on real threads (std::thread) and a real clock: the DPU frame commit
// (IrqEvents counters bumped by DpuInterrupts::dispatch on the "interrupt" thread while CommitPath waits on another), the DSI command
// DMA (DsiHost::handle_interrupt acknowledging CMD_DMA_DONE while DsiHost::transfer waits). A "hardware" thread completes each operation after a short real delay and
// raises the line; the interrupt thread runs the routine while the line is up, as a level-triggered GIC line would. Every operation
// must complete exactly once, with no lost or double-counted interrupt. Built with ASan/UBSan by the unit check; also built with
// -fsanitize=thread (see the status file, "How to check").
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeQcomDisplayDsiPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInstanceSupport.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct RealTime final : public hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

void nap(uint32_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }

constexpr uint32_t kFrames = 150, kTransfers = 150;

void test_commit_threads() {
  const Catalog& catalog = *find_catalog(9, 0);
  RegisterModel mdp("mdp", 0x200000);
  RealTime time;
  DpuInterrupts irqs(mdp, catalog);
  IrqEvents events;
  Ctl ctl(mdp, catalog, catalog.ctl[0]);
  const uint32_t flush_reg = catalog.ctl[0].base + ctl_reg::kFlush;
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    if (!((irqs.present_mask() >> r) & 1)) continue;
    IrqRegisterSet set;
    if (!irq_register_set(irqs.layout(), r, &set)) continue;
    mdp.define(set.status).read_only();
    mdp.define(set.clear).write_one_to_clear().clears(set.status);
  }
  irqs.reset();
  const IrqIndex vsync = catalog.find_intf(1)->irq_vsync;
  IrqRegisterSet vset;
  CHECK(vsync != 0 && irq_register_set(irqs.layout(), irq_register(vsync), &vset));
  CommitPath path(irqs, events, time, true, ctl, CommitMode::Video, CommitInterrupts{vsync, 0, 0});
  CHECK(path.start() == CommitError::None);

  std::atomic<uint32_t> flushes{0};
  std::atomic<bool> line{false}, stop{false};
  mdp.define(flush_reg).on_write([&](uint64_t value) {
    if (value != 0) flushes.fetch_add(1, std::memory_order_release);
  });
  // The display: a flush is latched at the next vsync (200 us later), which raises the interrupt line.
  std::thread hardware([&] {
    uint32_t handled = 0;
    while (!stop.load(std::memory_order_acquire)) {
      if (flushes.load(std::memory_order_acquire) == handled) {
        nap(20);
        continue;
      }
      ++handled;
      nap(200);
      mdp.poke(flush_reg, 0);
      mdp.poke_bits(vset.status, 1u << irq_bit(vsync));
      line.store(true, std::memory_order_release);
    }
  });
  // The interrupt routine: dispatch while the line is up.
  std::atomic<uint32_t> dispatched{0};
  std::thread interrupt([&] {
    while (!stop.load(std::memory_order_acquire)) {
      if (!line.exchange(false, std::memory_order_acq_rel)) {
        nap(10);
        continue;
      }
      dispatched.fetch_add(irqs.dispatch(&IrqEvents::handler, &events), std::memory_order_relaxed);
    }
  });
  uint32_t ok = 0;
  for (uint32_t i = 0; i < kFrames; ++i) {
    if (ctl.flush_sspp(SsppId::Dma0) != CtlError::None) break;
    ok += path.commit() == CommitError::None;
  }
  stop.store(true, std::memory_order_release);
  hardware.join();
  interrupt.join();
  CHECK(ok == kFrames);
  CHECK(events.count(vsync) == kFrames && dispatched.load() == kFrames);
  path.stop();
}

void test_dsi_threads() {
  namespace d = dsi_reg::dsi;
  namespace irq = dsi_reg::dsi_irq;
  const DsiVersion version{DsiGeneration::SixG, 0x20040001, 4};
  RegisterModel regs("dsi", 0x400);
  RealTime time;
  drivertest::DmaArena arena;
  hardware::driver::DmaBuffer buffer;
  drivertest::FakeQcomDisplayDsiPanel panel(regs, version.register_shift);
  DsiHost host(regs, time, version, true);
  for (const uint32_t w1c : {d::kAckErrStatus, d::kTimeoutStatus, d::kClkStatus, d::kFifoStatus, d::kStatus0, d::kDln0PhyErr})
    regs.define(w1c + version.register_shift).write_one_to_clear();
  CHECK(buffer.allocate(arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
  host.set_dma_buffer(&buffer, buffer.bus());
  DsiHostSettings s;
  s.traffic_mode = 2;
  s.dst_format = 8;
  s.clk_pre = 0x0a, s.clk_post = 0x0b, s.clk_pre_inc_by_2 = true;
  s.continuous_clock = false, s.phy_clear_hs_req_sel = true;
  s.video = false;
  CHECK(host.enable_host(s) == DsiHostError::None);
  // The panel sets CMD_DMA_DONE when the batch is sent; the line is level-triggered on DONE & MASK.
  const uint32_t intr = d::kIntrCtrl + version.register_shift;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> routines{0};
  std::thread interrupt([&] {
    while (!stop.load(std::memory_order_acquire)) {
      const uint32_t v = static_cast<uint32_t>(regs.peek(intr));
      if ((v & irq::kCmdDmaDone) && (v & irq::kMaskCmdDmaDone)) {
        nap(50);   // the routine runs a little later than the event
        (void)host.handle_interrupt();
        routines.fetch_add(1, std::memory_order_relaxed);
      } else {
        nap(10);
      }
    }
  });
  const uint8_t params[2] = {0x29, 0};
  const DsiPacket display_on{0, dsi_type::kDcsShortWrite0, ConstByteView(params).first(1)};
  uint32_t ok = 0;
  for (uint32_t i = 0; i < kTransfers; ++i) ok += host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::None;
  stop.store(true, std::memory_order_release);
  interrupt.join();
  CHECK(ok == kTransfers && host.dma_done_count() == kTransfers);
  CHECK(routines.load() >= kTransfers);   // a routine that found the bit already acknowledged counts nothing
  CHECK((regs.peek(intr) & irq::kMaskCmdDmaDone) == 0);
}

// The instances' RoutineGate: four "interrupt" threads enter and touch the (modelled) registers while the main thread suspends and
// resumes 200 times; no routine may be inside while the blocks are powered off, and every routine that entered left.
void test_routine_gate_threads() {
  RoutineGate gate;
  RealTime time;
  std::atomic<bool> powered{true}, stop{false};
  std::atomic<uint32_t> entered{0}, refused{0}, violations{0};
  gate.open();
  std::vector<std::thread> routines;
  for (int t = 0; t < 4; ++t) {
    routines.emplace_back([&] {
      while (!stop.load(std::memory_order_acquire)) {
        const RoutineGuard guard(gate);
        if (!guard.entered()) {
          refused.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        entered.fetch_add(1, std::memory_order_relaxed);
        for (int i = 0; i < 4; ++i) {
          if (!powered.load(std::memory_order_acquire)) violations.fetch_add(1, std::memory_order_relaxed);
          std::this_thread::yield();
        }
      }
    });
  }
  for (int cycle = 0; cycle < 200; ++cycle) {
    nap(50);
    gate.close(time);
    CHECK(!gate.is_open());   // (inside() may count a refused routine for an instant: only an admitted one touches registers)
    powered.store(false, std::memory_order_release);
    nap(20);
    powered.store(true, std::memory_order_release);
    gate.open();
  }
  stop.store(true, std::memory_order_release);
  for (std::thread& routine : routines) routine.join();
  CHECK(violations.load() == 0);
  CHECK(entered.load() > 0 && refused.load() > 0);
  CHECK(gate.inside() == 0);
  // A closed gate stays closed for a routine that comes later.
  gate.close(time);
  {
    const RoutineGuard guard(gate);
    CHECK(!guard.entered() && gate.inside() == 0);
  }
}

}  // namespace

int main() {
  test_commit_threads();
  test_dsi_threads();
  test_routine_gate_threads();
  if (g_failed.load()) { printf("QcomDisplayThreadsTest: %d failed\n", g_failed.load()); return 1; }
  printf("QcomDisplayThreadsTest: all passed\n");
  return 0;
}
