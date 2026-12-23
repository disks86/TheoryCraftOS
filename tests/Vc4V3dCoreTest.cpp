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

// Vc4V3dCore against a register model of the V3D block: the exact write sequences of sections 7, 10.2, 14, 15 and 17 (interrupt enable and disable,
// the fast routine's acknowledgement with OUTOMEM masked, the overflow re-arm, thread start with its cache clears, GFXH-16, the hang dump, the
// performance counters), and a block that reads all-ones.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dCore.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// INTCTL: status bits, written 1 clears; INTENA/INTDIS: write-one-to-set/-clear of an enable mask kept in a side variable.
struct V3dModel {
  RegisterModel regs{"v3d", 0x1000};
  uint32_t enabled = 0;
  V3dModel() {
    regs.define(reg::kIntctl).write_one_to_clear(0xf).read_only(~uint64_t{0xf});
    regs.define(reg::kIntena).on_write([this](uint64_t v) { enabled |= static_cast<uint32_t>(v); });
    regs.define(reg::kIntdis).on_write([this](uint64_t v) { enabled &= ~static_cast<uint32_t>(v); });
  }
};

void set_up() {
  V3dModel m;
  Vc4V3dCore core(m.regs);
  core.set_up_after_power_up();
  core.clear_binner_overflow();
  CHECK(m.regs.wrote_exactly({{reg::kVpmbase, 0}, {reg::kBpoa, 0}, {reg::kBpos, 0}}));
}

void interrupts() {
  V3dModel m;
  Vc4V3dCore core(m.regs);
  m.regs.poke(reg::kIntctl, 0xf);   // stale causes from before
  core.enable_interrupts(false);
  CHECK(m.regs.wrote_exactly({{reg::kIntctl, 3}, {reg::kIntdis, ~3u}, {reg::kIntena, 3}}));
  CHECK(m.enabled == 3 && m.regs.peek(reg::kIntctl) == 0xc);
  m.regs.clear_log();
  core.enable_interrupts(true);
  CHECK(m.regs.wrote_exactly({{reg::kIntctl, 7}, {reg::kIntdis, ~7u}, {reg::kIntena, 7}}));
  CHECK(m.enabled == 7);
  m.regs.clear_log();
  core.disable_interrupts();
  CHECK(m.regs.wrote_exactly({{reg::kIntdis, 0xffffffff}, {reg::kIntctl, 0xffffffff}}));
  CHECK(m.enabled == 0 && m.regs.peek(reg::kIntctl) == 0);
  m.regs.clear_log();
  core.enable_out_of_memory();
  CHECK(m.regs.wrote_exactly({{reg::kIntena, reg::kIntOutomem}}));
  CHECK(Vc4V3dCore::interrupt_mask(false) == 3 && Vc4V3dCore::interrupt_mask(true) == 7);
}

void acknowledge() {
  V3dModel m;
  Vc4V3dCore core(m.regs);
  core.enable_interrupts(true);
  // Binning and rendering done, spill use (never enabled) also set: all are cleared, only the handled two returned.
  m.regs.clear_log();
  m.regs.poke(reg::kIntctl, reg::kIntFldone | reg::kIntFrdone | reg::kIntSpilluse);
  bool dead = true;
  CHECK(core.acknowledge(&dead) == (reg::kIntFldone | reg::kIntFrdone) && !dead);
  CHECK(m.regs.wrote_exactly({{reg::kIntctl, 0xb}}));
  CHECK(m.regs.peek(reg::kIntctl) == 0);
  CHECK(m.enabled == 7);
  // Out of memory: cleared, then masked (it stays asserted until the binner has memory).
  m.regs.clear_log();
  m.regs.poke(reg::kIntctl, reg::kIntOutomem);
  CHECK(core.acknowledge() == reg::kIntOutomem);
  CHECK(m.regs.wrote_exactly({{reg::kIntctl, reg::kIntOutomem}, {reg::kIntdis, reg::kIntOutomem}}));
  CHECK(m.enabled == 3);
  // The worker supplies memory and re-arms.
  m.regs.clear_log();
  core.supply_overflow(0xc0080000, 512 * 1024);
  CHECK(m.regs.wrote_exactly({{reg::kBpoa, 0xc0080000}, {reg::kBpos, 512 * 1024}, {reg::kIntctl, reg::kIntOutomem}, {reg::kIntena, reg::kIntOutomem}}));
  CHECK(m.enabled == 7 && core.overflow_address() == 0xc0080000);
  // Whether the binner still waits: OUTOMEM in INTCTL; all-ones (a dead block) is not.
  m.regs.poke(reg::kIntctl, reg::kIntOutomem | reg::kIntFrdone);
  CHECK(core.out_of_memory_asserted());
  m.regs.poke(reg::kIntctl, reg::kIntFrdone);
  CHECK(!core.out_of_memory_asserted());
  m.regs.poke(reg::kIntctl, 0);
  // Nothing pending: nothing written.
  m.regs.clear_log();
  CHECK(core.acknowledge() == 0);
  CHECK(m.regs.write_count() == 0);
  // A block that is off reads all-ones: not taken, nothing written.
  m.regs.clear_log();
  m.regs.set_dead(true);
  CHECK(core.acknowledge(&dead) == 0 && dead);
  CHECK(m.regs.write_count() == 0);
  CHECK(core.acknowledge(nullptr) == 0);
  CHECK(!core.out_of_memory_asserted());
  CHECK(m.regs.violations().empty());
}

void threads() {
  V3dModel m;
  Vc4V3dCore core(m.regs);
  core.start_thread(ControlThread::Bin, 0xc0100000, 0xc0100400);
  CHECK(m.regs.wrote_exactly({{reg::kL2cactl, 4}, {reg::kSlcactl, 0x0f0f0f0f}, {reg::kCt0Ca, 0xc0100000}, {reg::kCt0Ea, 0xc0100400}}));
  m.regs.clear_log();
  core.start_thread(ControlThread::Render, 0xc0200000, 0xc0200100);
  CHECK(m.regs.wrote_exactly({{reg::kL2cactl, 4}, {reg::kSlcactl, 0x0f0f0000}, {reg::kCt1Ca, 0xc0200000}, {reg::kCt1Ea, 0xc0200100}}));
  CHECK(core.current_address(ControlThread::Render) == 0xc0200000 && core.end_address(ControlThread::Render) == 0xc0200100);
  CHECK(core.end_address(ControlThread::Bin) == 0xc0100400);
  m.regs.clear_log();
  core.clear_shader_caches();
  CHECK(m.regs.wrote_exactly({{reg::kSlcactl, 0x00000f0f}}));
}

void hang_state() {
  V3dModel m;
  Vc4V3dCore core(m.regs);
  const uint32_t offsets[] = {reg::kCt0Ca, reg::kCt0Ea, reg::kCt1Ca, reg::kCt1Ea, reg::kCt0Cs, reg::kCt1Cs, reg::kCt0Ra0, reg::kCt1Ra0, reg::kBpca, reg::kBpcs,
                              reg::kBpoa, reg::kBpos, reg::kVpmbase, reg::kDbge, reg::kFdbgo, reg::kFdbgb, reg::kFdbgr, reg::kFdbgs, reg::kErrstat};
  uint32_t value = 0x100;
  for (uint32_t offset : offsets) m.regs.poke(offset, value++);
  HangRegisters h;
  core.capture_hang_state(&h);
  const uint32_t got[] = {h.ct0ca, h.ct0ea, h.ct1ca, h.ct1ea, h.ct0cs, h.ct1cs, h.ct0ra0, h.ct1ra0, h.bpca, h.bpcs,
                          h.bpoa, h.bpos, h.vpmbase, h.dbge, h.fdbgo, h.fdbgb, h.fdbgr, h.fdbgs, h.errstat};
  for (uint32_t i = 0; i < 19; ++i) CHECK(got[i] == 0x100 + i);
  CHECK(m.regs.write_count() == 0);
}

void counters() {
  V3dModel m;
  Vc4V3dCore core(m.regs);
  const uint8_t events[3] = {13, 14, 29};
  CHECK(core.start_counters(ArrayView<const uint8_t>(events)));
  CHECK(m.regs.wrote_exactly({{reg::pctrs(0), 13}, {reg::pctrs(1), 14}, {reg::pctrs(2), 29}, {reg::kPctrc, 7}, {reg::kPctre, 0x80000007}}));
  CHECK(!core.start_counters(ArrayView<const uint8_t>(events)));   // already running
  m.regs.poke(reg::pctr(0), 100);
  m.regs.poke(reg::pctr(1), 200);
  m.regs.poke(reg::pctr(2), 0xffffffff);
  uint64_t totals[3] = {1, 2, 3};
  uint64_t short_totals[2] = {};
  m.regs.clear_log();
  CHECK(!core.stop_counters(ArrayView<uint64_t>(short_totals)));
  CHECK(m.regs.write_count() == 0);
  CHECK(core.stop_counters(ArrayView<uint64_t>(totals)));
  CHECK(totals[0] == 101 && totals[1] == 202 && totals[2] == 0xffffffffull + 3);
  CHECK(m.regs.wrote_exactly({{reg::kPctre, 0}}));
  CHECK(!core.stop_counters(ArrayView<uint64_t>(totals)));   // not running
  // Bad sets: nothing written.
  m.regs.clear_log();
  const uint8_t bad_event[1] = {30};
  CHECK(!core.start_counters(ArrayView<const uint8_t>(bad_event)));
  uint8_t seventeen[17] = {};
  CHECK(!core.start_counters(ArrayView<const uint8_t>(seventeen)));
  CHECK(!core.start_counters(ArrayView<const uint8_t>()));
  CHECK(m.regs.write_count() == 0);
  // All sixteen.
  CHECK(core.start_counters(ArrayView<const uint8_t>(seventeen, 16)));
  CHECK(m.regs.peek(reg::kPctre) == 0x8000ffff && m.regs.peek(reg::kPctrc) == 0xffff);
}

}  // namespace

int main() {
  set_up();
  interrupts();
  acknowledge();
  threads();
  hang_state();
  counters();
  if (g_failed) return 1;
  printf("Vc4V3dCoreTest: all passed\n");
  return 0;
}
