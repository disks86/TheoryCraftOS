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

// The FDI link and the PCH transcoders (DisplayLegacy.md section 12.10) against a model of the FDI receiver: FDI_RX_IIR reports bit
// lock while both sides send pattern 1 and symbol lock while both send pattern 2, but only once the transmitter's voltage code is at
// least the one the "board" needs and the transmitter has been enabled more often than a number of rejected attempts; IIR is
// write-one-to-clear. Also modelled: TRANSCONF/PCH_TRANSCONF state bits that follow the enable (or stick), DDI_BUF_CTL(E) idle, and
// DP_TP_STATUS(E) AUTOTRAIN_DONE once the buffer runs at a level the link needs. Covered: the FDI PLL enable/disable writes, the
// Ironlake, Sandy Bridge (IBX and CPT receivers) and Ivy Bridge trainings with the codes and attempts they find, their failures, the
// switch to normal pixels, the FDI disable, the Ivy Bridge bifurcation rule, the Haswell auto training (success, all levels failing,
// a buffer that never idles) and disable, the PCH transcoder enable/disable on IBX and CPT (frame start delay, bpc, interlace modes,
// override, timeouts), timing and M/N copies, the Lynx Point transcoder with iCLKIP, and the precondition and argument checks.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static uint64_t tx_ctl(uint8_t pipe) { return 0x60100u + 0x1000u * pipe; }
static uint64_t rx_ctl(uint8_t pipe) { return 0xF000Cu + 0x1000u * pipe; }
static uint64_t rx_misc(uint8_t pipe) { return 0xF0010u + 0x1000u * pipe; }
static uint64_t rx_iir(uint8_t pipe) { return 0xF0014u + 0x1000u * pipe; }
static uint64_t rx_imr(uint8_t pipe) { return 0xF0018u + 0x1000u * pipe; }
static uint64_t rx_tusize1(uint8_t pipe) { return 0xF0030u + 0x1000u * pipe; }
static uint64_t rx_chicken(uint8_t pipe) { return 0xC200Cu + 4u * pipe; }
static uint64_t transconf(uint8_t pipe) { return 0x70008u + 0x1000u * pipe; }
static uint64_t pch_transconf(uint8_t t) { return 0xF0008u + 0x1000u * t; }
static uint64_t trans_chicken2(uint8_t t) { return 0xF0064u + 0x1000u * t; }

struct FdiModel {
  uint8_t bit_code = 0;        // the lowest code index (into kFdiSnbCodes) that gets bit lock
  uint8_t symbol_code = 0;     // and symbol lock
  uint32_t reject_edges = 0;   // the first transmitter enables that never lock
  bool dead = false;           // never locks
  uint32_t edges = 0;
  bool tx_was_on = false;
};

static uint8_t code_index(uint32_t tx) {
  const uint32_t code = reg::kFdiLinkTrainVolEmpMask.take(tx);
  for (uint8_t i = 0; i < 4; ++i) {
    if (kFdiSnbCodes[i] == code) return i;
  }
  return 0xFF;
}

static void model_fdi(Rig& rig, FdiModel& m, uint8_t pipe) {
  const bool ivb = rig.chip.platform == Platform::IvyBridge;
  const bool ilk = rig.chip.platform == Platform::Ironlake;
  const bool cpt = rig.chip.pch == Pch::CougarPoint;
  rig.mmio.define(tx_ctl(pipe)).on_write([&m](uint64_t v) {
    const bool on = (v & reg::kFdiTxEnable) != 0;
    if (on && !m.tx_was_on) ++m.edges;
    m.tx_was_on = on;
  });
  rig.mmio.define(rx_iir(pipe)).write_one_to_clear(0x7FF).on_read([&rig, &m, pipe, ivb, ilk, cpt](uint64_t value) {
    const uint32_t tx = static_cast<uint32_t>(rig.mmio.peek(tx_ctl(pipe)));
    const uint32_t rx = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(pipe)));
    if (m.dead || !(tx & reg::kFdiTxEnable) || !(rx & reg::kFdiRxEnable) || m.edges <= m.reject_edges) return value;
    const uint32_t tp = ivb ? (tx >> 8) & 3 : (tx >> 28) & 3;
    const uint32_t rp = cpt ? (rx >> 8) & 3 : (rx >> 28) & 3;
    if (tp != rp) return value;
    const uint8_t code = ilk ? 3 : code_index(tx);
    if (code == 0xFF) return value;
    if (tp == 0 && code >= m.bit_code) value |= reg::kFdiRxBitLock;
    if (tp == 1 && code >= m.symbol_code) value |= reg::kFdiRxSymbolLock;
    return value;
  });
}

// TRANSCONF(pipe) running with `bits` (bpc, interlace, frame start delay), and both FDI PLLs on.
static void running_pipe(Rig& rig, uint8_t pipe, uint32_t bits) {
  rig.mmio.poke(transconf(pipe), reg::kTransconfEnable | reg::kTransconfStateEnable | bits);
  rig.mmio.poke(tx_ctl(pipe), reg::kFdiTxPllEnable);
  rig.mmio.poke(rx_ctl(pipe), reg::kFdiRxPllEnable | reg::kFdiPcdclk);
}

static void test_pll() {
  Rig rig(Platform::Ironlake, Pch::IbexPeak);
  rig.mmio.poke(transconf(1), reg::kTransconfBpc10);
  CHECK(fdi_pll_enable(rig.io, 1, 4) == DisplayStatus::Ok);
  const uint32_t rx = reg::kFdiDpPortWidthMask.place(3) | reg::kFdi10BPC | reg::kFdiRxPllEnable;
  CHECK(same_writes(rig.mmio.writes(), {{rx_ctl(1), rx}, {rx_ctl(1), rx | reg::kFdiPcdclk}, {tx_ctl(1), reg::kFdiTxPllEnable}}));
  CHECK(rig.time.total_delay_us() == 500);
  // Again with the transmitter PLL on: it is not written, and a new width replaces the old one.
  rig.mmio.clear_log();
  CHECK(fdi_pll_enable(rig.io, 1, 2) == DisplayStatus::Ok);
  CHECK(rig.mmio.writes_to(tx_ctl(1)).empty());
  CHECK(reg::kFdiDpPortWidthMask.take(static_cast<uint32_t>(rig.mmio.peek(rx_ctl(1)))) == 1);

  rig.mmio.clear_log();
  CHECK(fdi_pll_disable(rig.io, 1) == DisplayStatus::Ok);
  const uint32_t rx2 = reg::kFdiDpPortWidthMask.place(1) | reg::kFdi10BPC | reg::kFdiRxPllEnable;
  CHECK(same_writes(rig.mmio.writes(), {{rx_ctl(1), rx2}, {tx_ctl(1), 0}, {rx_ctl(1), rx2 & ~reg::kFdiRxPllEnable}}));

  CHECK(fdi_pll_enable(rig.io, 2, 4) == DisplayStatus::InvalidArgument);   // Ironlake has two pipes
  CHECK(fdi_pll_enable(rig.io, 0, 0) == DisplayStatus::InvalidArgument);
  CHECK(fdi_pll_enable(rig.io, 0, 5) == DisplayStatus::InvalidArgument);
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  CHECK(fdi_pll_enable(hsw.io, 0, 2) == DisplayStatus::WrongPlatform);
  CHECK(fdi_pll_disable(hsw.io, 0) == DisplayStatus::WrongPlatform);
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(fdi_pll_enable(ivb.io, 2, 2) == DisplayStatus::Ok);
}

static void test_ironlake() {
  Rig rig(Platform::Ironlake, Pch::IbexPeak);
  FdiModel m;
  model_fdi(rig, m, 0);
  running_pipe(rig, 0, 0);
  rig.mmio.poke(0x60030, 0x7E001234);   // PIPE_DATA_M1(A): TU 64
  rig.mmio.poke(rx_imr(0), 0xFFFF);
  CHECK(fdi_train(rig.io, 0, 4) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(rx_tusize1(0)) == 0x7E000000);
  CHECK(rig.mmio.peek(rx_imr(0)) == (0xFFFFu & ~(reg::kFdiRxBitLock | reg::kFdiRxSymbolLock)));
  CHECK(rig.mmio.writes()[0].offset == rx_tusize1(0) && rig.mmio.writes()[0].value == 0x7E000000u);   // the TU size first
  CHECK(rig.mmio.writes_to(rx_chicken(0)) ==
        (std::vector<uint64_t>{reg::kFdiRxPhaseSyncPointerOvr, reg::kFdiRxPhaseSyncPointerOvr | reg::kFdiRxPhaseSyncPointerEn}));
  const uint32_t tx = static_cast<uint32_t>(rig.mmio.peek(tx_ctl(0)));
  const uint32_t rx = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(0)));
  CHECK((tx & reg::kFdiTxEnable) && ((tx >> 28) & 3) == 1 && reg::kFdiDpPortWidthMask.take(tx) == 3);
  CHECK((rx & reg::kFdiRxEnable) && ((rx >> 28) & 3) == 1);
  // The lock bits were cleared after each phase (the model sets them again on the next read while the link holds).
  CHECK(rig.mmio.writes_to(rx_iir(0)).size() == 2);

  CHECK(fdi_set_normal(rig.io, 0) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(tx_ctl(0)) & 0x30040000u) == 0x30040000u);
  CHECK((rig.mmio.peek(rx_ctl(0)) & (0x30000000u | reg::kFdiRxEnhanceFrameEnable)) == (0x30000000u | reg::kFdiRxEnhanceFrameEnable));
  CHECK((rig.mmio.peek(rx_ctl(0)) & (reg::kFdiFsErrcEnable | reg::kFdiFeErrcEnable)) == 0);   // Ivy Bridge only

  // A dead link: no bit lock after five reads.
  Rig dead(Platform::Ironlake, Pch::IbexPeak);
  FdiModel dm;
  dm.dead = true;
  model_fdi(dead, dm, 1);
  running_pipe(dead, 1, 0);
  CHECK(fdi_train(dead.io, 1, 2) == DisplayStatus::LinkFailed);
  CHECK(dead.mmio.read_count(rx_iir(1)) == 5);
  CHECK(dead.mmio.writes_to(rx_iir(1)).empty());

  // Preconditions.
  Rig off(Platform::Ironlake, Pch::IbexPeak);
  off.mmio.poke(tx_ctl(0), reg::kFdiTxPllEnable);
  off.mmio.poke(rx_ctl(0), reg::kFdiRxPllEnable);
  CHECK(fdi_train(off.io, 0, 4) == DisplayStatus::WrongState);   // transcoder not running
  off.mmio.poke(transconf(0), reg::kTransconfEnable | reg::kTransconfStateEnable);
  off.mmio.poke(rx_ctl(0), 0);
  CHECK(fdi_train(off.io, 0, 4) == DisplayStatus::WrongState);   // receiver PLL off
  CHECK(off.mmio.writes().empty());
  Rig wrong(Platform::Ironlake, Pch::CougarPoint);
  CHECK(fdi_train(wrong.io, 0, 4) == DisplayStatus::WrongPlatform);
  Rig nopch(Platform::SandyBridge, Pch::None);
  CHECK(fdi_train(nopch.io, 0, 4) == DisplayStatus::WrongPlatform);
  CHECK(fdi_train(rig.io, 0, 0) == DisplayStatus::InvalidArgument);
}

static void test_sandybridge() {
  for (Pch pch : {Pch::IbexPeak, Pch::CougarPoint}) {
    Rig rig(Platform::SandyBridge, pch);
    FdiModel m;
    m.bit_code = 2;
    m.symbol_code = 1;
    model_fdi(rig, m, 1);
    running_pipe(rig, 1, 0);
    FdiTrainResult result;
    CHECK(fdi_train(rig.io, 1, 4, &result) == DisplayStatus::Ok);
    CHECK(result.bit_lock_code == 2 && result.symbol_lock_code == 1);
    CHECK(rig.mmio.peek(rx_misc(1)) == (reg::kFdiRxTp1ToTp248 | reg::kFdiRxFdiDelay90));
    // The codes written in the bit-lock phase: 0 (with the enable), then 0, 0x3A, 0x39; pattern 2 starts at 0 again, then 0, 0x3A.
    std::vector<uint32_t> codes;
    for (uint64_t v : rig.mmio.writes_to(tx_ctl(1))) codes.push_back(reg::kFdiLinkTrainVolEmpMask.take(static_cast<uint32_t>(v)));
    CHECK(codes == (std::vector<uint32_t>{0x00, 0x00, 0x3A, 0x39, 0x00, 0x00, 0x3A}));
    const uint32_t rx = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(1)));
    if (pch == Pch::CougarPoint) {
      CHECK(((rx >> 8) & 3) == 1 && ((rx >> 28) & 3) == 0);
    } else {
      CHECK(((rx >> 28) & 3) == 1 && ((rx >> 8) & 3) == 0);
    }
    CHECK(rig.mmio.writes_to(rx_chicken(1)).empty());   // Ironlake only
    CHECK(rig.time.total_delay_us() >= 150 + 150 + 3 * 500 + 150 + 2 * 500);

    CHECK(fdi_set_normal(rig.io, 1) == DisplayStatus::Ok);
    const uint32_t rxn = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(1)));
    CHECK(pch == Pch::CougarPoint ? ((rxn >> 8) & 3) == 3 : ((rxn >> 28) & 3) == 3);
  }
  // No symbol lock at any code: LinkFailed after all four, each read five times 50 us apart.
  Rig rig(Platform::SandyBridge, Pch::CougarPoint);
  FdiModel m;
  m.symbol_code = 5;
  model_fdi(rig, m, 0);
  running_pipe(rig, 0, 0);
  CHECK(fdi_train(rig.io, 0, 2) == DisplayStatus::LinkFailed);
  CHECK(rig.mmio.read_count(rx_iir(0)) == 1 + 4 * 5);
  CHECK(fdi_train(rig.io, 2, 2) == DisplayStatus::InvalidArgument);   // two pipes
}

static void test_ivybridge() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  FdiModel m;
  m.bit_code = 1;
  m.symbol_code = 1;
  m.reject_edges = 3;
  model_fdi(rig, m, 2);
  running_pipe(rig, 2, 0);
  FdiTrainResult result;
  CHECK(fdi_train(rig.io, 2, 2, &result) == DisplayStatus::Ok);
  CHECK(result.attempt == 3 && result.bit_lock_code == 1 && result.symbol_lock_code == 1);
  CHECK(m.edges == 4);
  const uint32_t tx = static_cast<uint32_t>(rig.mmio.peek(tx_ctl(2)));
  CHECK(((tx >> 8) & 3) == 1 && (tx & reg::kFdiCompositeSync) && reg::kFdiLinkTrainVolEmpMask.take(tx) == 0x3A);
  CHECK(reg::kFdiDpPortWidthMask.take(tx) == 1 && (tx & reg::kFdiTxPllEnable));
  const uint32_t rx = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(2)));
  CHECK(((rx >> 8) & 3) == 1 && (rx & reg::kFdiCompositeSync) && (rx & reg::kFdiRxEnable) && !(rx & reg::kFdiLinkTrainAuto));
  CHECK(fdi_set_normal(rig.io, 2) == DisplayStatus::Ok);
  const uint32_t txn = static_cast<uint32_t>(rig.mmio.peek(tx_ctl(2)));
  const uint32_t rxn = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(2)));
  CHECK(((txn >> 8) & 3) == 3 && (txn & reg::kFdiTxEnhanceFrameEnable));
  CHECK(((rxn >> 8) & 3) == 3 && (rxn & reg::kFdiRxEnhanceFrameEnable) && (rxn & reg::kFdiFsErrcEnable) && (rxn & reg::kFdiFeErrcEnable));

  // Never a lock: eight attempts (each code twice), then LinkFailed.
  Rig dead(Platform::IvyBridge, Pch::CougarPoint);
  FdiModel dm;
  dm.dead = true;
  model_fdi(dead, dm, 0);
  running_pipe(dead, 0, 0);
  CHECK(fdi_train(dead.io, 0, 4) == DisplayStatus::LinkFailed);
  CHECK(dm.edges == 8);
  // Bit lock but no symbol lock: pattern 2 is tried after every attempt.
  Rig half(Platform::IvyBridge, Pch::CougarPoint);
  FdiModel hm;
  hm.symbol_code = 9;
  model_fdi(half, hm, 1);
  running_pipe(half, 1, 0);
  CHECK(fdi_train(half.io, 1, 4) == DisplayStatus::LinkFailed);
  CHECK(half.mmio.writes_to(rx_iir(1)).size() == 8);
  Rig ibx(Platform::IvyBridge, Pch::IbexPeak);
  CHECK(fdi_train(ibx.io, 0, 4) == DisplayStatus::WrongPlatform);
}

static void test_disable() {
  Rig rig(Platform::Ironlake, Pch::IbexPeak);
  rig.mmio.poke(transconf(0), reg::kTransconfBpc6);
  rig.mmio.poke(tx_ctl(0), reg::kFdiTxEnable | reg::kFdiTxPllEnable | 0x30000000u | reg::kFdiTxEnhanceFrameEnable);
  rig.mmio.poke(rx_ctl(0), reg::kFdiRxEnable | reg::kFdiRxPllEnable | reg::kFdi12BPC | 0x30000000u);
  CHECK(fdi_disable(rig.io, 0) == DisplayStatus::Ok);
  const auto tx = rig.mmio.writes_to(tx_ctl(0));
  const auto rx = rig.mmio.writes_to(rx_ctl(0));
  CHECK(tx.size() == 2 && !(tx[0] & reg::kFdiTxEnable) && ((tx[1] >> 28) & 3) == 0 && (tx[1] & reg::kFdiTxPllEnable));
  CHECK(rx.size() == 2 && !(rx[0] & reg::kFdiRxEnable) && (rx[0] & 0x70000u) == reg::kFdi6BPC && ((rx[1] >> 28) & 3) == 0);
  CHECK((rx[1] & 0x70000u) == reg::kFdi6BPC);
  CHECK(rig.mmio.writes_to(rx_chicken(0)) == std::vector<uint64_t>{reg::kFdiRxPhaseSyncPointerOvr});
  CHECK(rig.time.total_delay_us() == 200);

  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  ivb.mmio.poke(tx_ctl(1), reg::kFdiTxEnable | 0x300u);
  ivb.mmio.poke(rx_ctl(1), reg::kFdiRxEnable | 0x300u);
  CHECK(fdi_disable(ivb.io, 1) == DisplayStatus::Ok);
  CHECK((ivb.mmio.peek(tx_ctl(1)) & 0x30000300u) == 0 && (ivb.mmio.peek(rx_ctl(1)) & 0x300u) == 0);
  CHECK(ivb.mmio.writes_to(rx_chicken(1)).empty());
}

static void test_bifurcation() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(ivb_update_fdi_bifurcation(rig.io, 4, 0) == DisplayStatus::Ok);   // bit clear, stays clear: nothing written
  CHECK(rig.mmio.writes().empty());
  CHECK(ivb_update_fdi_bifurcation(rig.io, 2, 2) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0xC2000) == reg::kFdiBcBifurcationSelect);
  rig.mmio.poke(rx_ctl(2), reg::kFdiRxEnable);
  CHECK(ivb_update_fdi_bifurcation(rig.io, 4, 0) == DisplayStatus::WrongState);   // receiver C still on
  CHECK(rig.mmio.peek(0xC2000) == reg::kFdiBcBifurcationSelect);
  CHECK(ivb_update_fdi_bifurcation(rig.io, 2, 1) == DisplayStatus::Ok);           // no change needed: allowed
  rig.mmio.poke(rx_ctl(2), 0);
  CHECK(ivb_update_fdi_bifurcation(rig.io, 3, 0) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0xC2000) == 0);
  Rig snb(Platform::SandyBridge, Pch::CougarPoint);
  CHECK(ivb_update_fdi_bifurcation(snb.io, 2, 2) == DisplayStatus::WrongPlatform);
}

struct HswModel {
  uint32_t level_needed = 0;
  bool never = false;
  bool stuck_busy = false;
};

static void model_hsw(Rig& rig, HswModel& m) {
  rig.mmio.define(0x64400).reset_value(reg::kDdiBufIsIdle).on_write([&rig, &m](uint64_t v) {
    const bool idle = !(v & reg::kDdiBufCtlEnable) && !m.stuck_busy;
    rig.mmio.poke(0x64400, idle ? (v | reg::kDdiBufIsIdle) : (v & ~uint64_t{reg::kDdiBufIsIdle}));
  });
  rig.mmio.define(0x64444).on_read([&rig, &m](uint64_t) -> uint64_t {
    const uint32_t buf = static_cast<uint32_t>(rig.mmio.peek(0x64400));
    const uint32_t rx = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(0)));
    const uint32_t tp = static_cast<uint32_t>(rig.mmio.peek(0x64440));
    const uint32_t misc = static_cast<uint32_t>(rig.mmio.peek(rx_misc(0)));
    const bool on = (buf & reg::kDdiBufCtlEnable) && (rx & reg::kFdiRxEnable) && (rx & reg::kFdiLinkTrainAuto) && (tp & reg::kDpTpCtlEnable) &&
                    (tp & reg::kDpTpCtlFdiAutotrain) && (misc & 0x0F000000u) == 0;
    return (!m.never && on && reg::kDdiBufEmpMask.take(buf) >= m.level_needed) ? reg::kDpTpStatusAutotrainDone : 0;
  });
}

static void test_haswell() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  HswModel m;
  m.level_needed = 3;
  model_hsw(rig, m);
  HswFdiSettings s;
  s.lanes = 2;
  s.polarity_reversed = true;
  FdiTrainResult result;
  CHECK(hsw_fdi_train(rig.io, s, &result) == DisplayStatus::Ok);
  CHECK(result.attempt == 6);
  CHECK(rig.mmio.writes_to(0x64E00 + 0x60 * 4).front() == tables::kHswFdi[0].low);   // DDI_BUF_TRANS_LO(E, 0)
  CHECK(rig.mmio.writes_to(rx_misc(0)).front() == 0x0A200090u);
  const auto rx = rig.mmio.writes_to(rx_ctl(0));
  const uint32_t base = reg::kFdiRxPllEnable | reg::kFdiDpPortWidthMask.place(1) | reg::kFdiRxEnhanceFrameEnable | reg::kFdiRxPolarityReversedLpt;
  CHECK(rx.size() >= 3 && rx[0] == base && rx[1] == (base | reg::kFdiPcdclk) &&
        rx[2] == (base | reg::kFdiPcdclk | reg::kFdiRxEnable | reg::kFdiLinkTrainAuto));
  CHECK(rig.mmio.writes_to(0x46110) == std::vector<uint64_t>{reg::kPortClkSelSpll});
  const auto bufs = rig.mmio.writes_to(0x64400);
  std::vector<uint32_t> levels;
  for (uint64_t v : bufs) {
    if (v & reg::kDdiBufCtlEnable) levels.push_back(reg::kDdiBufEmpMask.take(static_cast<uint32_t>(v)));
  }
  CHECK(levels == (std::vector<uint32_t>{0, 0, 1, 1, 2, 2, 3}));
  CHECK(reg::kDdiPortWidthMask.take(static_cast<uint32_t>(bufs.back())) == 1);
  CHECK(rig.mmio.peek(0x64440) == (reg::kDpTpCtlFdiAutotrain | reg::kDpTpCtlLinkTrainNormal | reg::kDpTpCtlEnhancedFrameEnable | reg::kDpTpCtlEnable));
  CHECK(rig.mmio.peek(rx_tusize1(0)) == 0x7E000000u);

  rig.mmio.clear_log();
  CHECK(hsw_fdi_disable(rig.io) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x46110) == reg::kPortClkSelNone);
  CHECK((rig.mmio.peek(rx_ctl(0)) & (reg::kFdiRxEnable | reg::kFdiPcdclk | reg::kFdiRxPllEnable)) == 0);
  CHECK((rig.mmio.peek(rx_misc(0)) & 0x0F000000u) == 0x0A000000u && !(rig.mmio.peek(0x64400) & reg::kDdiBufCtlEnable));

  // Never trains: 18 attempts, each undone.
  Rig never(Platform::Broadwell, Pch::LynxPointLp);
  HswModel nm;
  nm.never = true;
  model_hsw(never, nm);
  CHECK(hsw_fdi_train(never.io, s) == DisplayStatus::LinkFailed);
  size_t enables = 0;
  for (uint64_t v : never.mmio.writes_to(0x64400)) enables += (v & reg::kDdiBufCtlEnable) != 0;
  CHECK(enables == 18);
  CHECK(!(never.mmio.peek(0x64440) & reg::kDpTpCtlEnable) && !(never.mmio.peek(rx_ctl(0)) & reg::kFdiRxEnable));
  CHECK((never.mmio.peek(rx_misc(0)) & 0x0F000000u) == 0x0A000000u);
  CHECK(never.mmio.writes_to(0x64E00 + 0x60 * 4).front() == tables::kBdwFdi[0].low);

  // The buffer never goes idle during the undo.
  Rig busy(Platform::Haswell, Pch::LynxPointH);
  HswModel bm;
  bm.never = true;
  bm.stuck_busy = true;
  model_hsw(busy, bm);
  CHECK(hsw_fdi_train(busy.io, s) == DisplayStatus::Timeout);
  CHECK(hsw_fdi_disable(busy.io) == DisplayStatus::Timeout);
  CHECK(busy.mmio.peek(0x46110) == reg::kPortClkSelNone);   // the steps after the wait still ran

  HswFdiSettings four;
  four.lanes = 4;
  CHECK(hsw_fdi_train(rig.io, four) == DisplayStatus::InvalidArgument);
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(hsw_fdi_train(ivb.io, s) == DisplayStatus::WrongPlatform);
  CHECK(hsw_fdi_disable(ivb.io) == DisplayStatus::WrongPlatform);
}

static void model_pch_transcoder(Rig& rig, uint8_t t) {
  rig.mmio.define(pch_transconf(t)).on_write([&rig, t](uint64_t v) {
    const bool on = (v & reg::kTransEnable) != 0;
    rig.mmio.poke(pch_transconf(t), on ? (v | reg::kTransStateEnable) : (v & ~uint64_t{reg::kTransStateEnable}));
  });
}

static void test_pch_transcoder() {
  {  // Cougar Point, interlaced, frame start delay 2.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    model_pch_transcoder(rig, 2);
    rig.mmio.poke(transconf(2), reg::kTransconfEnable | reg::kTransconfInterlaceIfIdIlk | reg::kTransconfFrameStartDelayMask.place(2) | reg::kTransconfBpc10);
    PchTranscoderSettings s;
    CHECK(pch_transcoder_enable(rig.io, 2, s) == DisplayStatus::WrongState);   // FDI not enabled
    rig.mmio.poke(tx_ctl(2), reg::kFdiTxEnable);
    rig.mmio.poke(rx_ctl(2), reg::kFdiRxEnable);
    rig.mmio.poke(trans_chicken2(2), reg::kTransChicken2FrameStartDelayMask.place(1) | 0x4000000u);
    CHECK(pch_transcoder_enable(rig.io, 2, s) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(trans_chicken2(2)) == (reg::kTransChicken2TimingOverride | reg::kTransChicken2FrameStartDelayMask.place(2) | 0x4000000u));
    CHECK((rig.mmio.peek(pch_transconf(2)) & ~uint64_t{reg::kTransStateEnable}) == (reg::kTransEnable | reg::kTransInterlaceInterlaced));
    CHECK(pch_transcoder_disable(rig.io, 2) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(trans_chicken2(2)) == (reg::kTransChicken2FrameStartDelayMask.place(2) | 0x4000000u));
    CHECK(rig.mmio.peek(pch_transconf(2)) == reg::kTransInterlaceInterlaced);
  }
  {  // Ibex Peak: bpc copied, HDMI forced to 8 bpc, SDVO legacy interlace.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    model_pch_transcoder(rig, 1);
    rig.mmio.poke(transconf(1), reg::kTransconfEnable | reg::kTransconfBpc6 | reg::kTransconfFrameStartDelayMask.place(1));
    rig.mmio.poke(tx_ctl(1), reg::kFdiTxEnable);
    rig.mmio.poke(rx_ctl(1), reg::kFdiRxEnable);
    PchTranscoderSettings s;
    CHECK(pch_transcoder_enable(rig.io, 1, s) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(pch_transconf(1)) & ~uint64_t{reg::kTransStateEnable}) ==
          (reg::kTransEnable | reg::kTransFrameStartDelayMask.place(1) | reg::kTransconfBpc6));
    CHECK(rig.mmio.writes_to(trans_chicken2(1)).empty());
    CHECK(pch_transcoder_disable(rig.io, 1) == DisplayStatus::Ok);
    s.hdmi = true;
    s.sdvo = true;
    rig.mmio.poke(transconf(1), reg::kTransconfEnable | reg::kTransconfBpc12 | reg::kTransconfInterlaceIfIdIlk);
    CHECK(pch_transcoder_enable(rig.io, 1, s) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(pch_transconf(1)) & ~uint64_t{reg::kTransStateEnable}) == (reg::kTransEnable | reg::kTransInterlaceLegacyVsyncIbx));
    CHECK(pch_transcoder_enable(rig.io, 2, s) == DisplayStatus::InvalidArgument);
  }
  {  // The state bit never comes, then never goes.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    rig.mmio.poke(tx_ctl(0), reg::kFdiTxEnable);
    rig.mmio.poke(rx_ctl(0), reg::kFdiRxEnable);
    CHECK(pch_transcoder_enable(rig.io, 0, PchTranscoderSettings{}) == DisplayStatus::Timeout);
    rig.mmio.poke(pch_transconf(0), reg::kTransEnable | reg::kTransStateEnable);
    rig.mmio.poke(trans_chicken2(0), reg::kTransChicken2TimingOverride);
    CHECK(pch_transcoder_disable(rig.io, 0) == DisplayStatus::Timeout);
    CHECK(rig.mmio.peek(trans_chicken2(0)) == 0);   // the override is still cleared
    CHECK(rig.time.total_delay_us() >= kPchTranscoderOnTimeoutUs + kPchTranscoderOffTimeoutUs);
  }
  {  // Timings and M/N.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    const uint32_t cpu[7] = {0x0897077F, 0x0897077F, 0x082B07D7, 0x04640437, 0x04640437, 0x043F043A, 0x00000123};
    const uint64_t offsets[7] = {0x0, 0x4, 0x8, 0xC, 0x10, 0x14, 0x28};
    for (int i = 0; i < 7; ++i) rig.mmio.poke(0x61000 + offsets[i], cpu[i]);
    CHECK(pch_transcoder_copy_timings(rig.io, 1, 1) == DisplayStatus::Ok);
    for (int i = 0; i < 7; ++i) CHECK(rig.mmio.peek(0xE1000 + offsets[i]) == cpu[i]);
    CHECK(rig.mmio.write_count() == 7);
    CHECK(pch_transcoder_copy_timings(rig.io, 0, 3) == DisplayStatus::InvalidArgument);
    LinkMN mn;
    mn.tu = 64;
    mn.data_m = 0x123456;
    mn.data_n = 0x800000;
    mn.link_m = 0x45678;
    mn.link_n = 0x80000;
    CHECK(pch_transcoder_set_mn(rig.io, 2, mn) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xE2030) == (0x7E000000u | 0x123456u) && rig.mmio.peek(0xE2034) == 0x800000u);
    CHECK(rig.mmio.peek(0xE2040) == 0x45678u && rig.mmio.peek(0xE2044) == 0x80000u);
    mn.tu = 0;
    CHECK(pch_transcoder_set_mn(rig.io, 0, mn) == DisplayStatus::InvalidArgument);
    Rig ibx(Platform::Ironlake, Pch::IbexPeak);
    CHECK(pch_transcoder_set_mn(ibx.io, 2, LinkMN{}) == DisplayStatus::InvalidArgument);
    Rig lpt(Platform::Haswell, Pch::LynxPointH);
    CHECK(pch_transcoder_set_mn(lpt.io, 0, LinkMN{}) == DisplayStatus::WrongPlatform);
    CHECK(pch_transcoder_enable(lpt.io, 0, PchTranscoderSettings{}) == DisplayStatus::WrongPlatform);
    Rig gmch(Platform::G45);
    CHECK(pch_transcoder_copy_timings(gmch.io, 0, 0) == DisplayStatus::WrongPlatform);
  }
}

static void test_lynx_point() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  model_pch_transcoder(rig, 0);
  rig.mmio.poke(0x60000, 0x031F027F);
  rig.mmio.poke(0x6000C, 0x020C01DF);
  rig.mmio.poke(transconf(0), reg::kTransconfEnable | reg::kTransconfInterlaceIfIdIlk);
  uint32_t clock = 0;
  CHECK(lpt_transcoder_enable(rig.io, 108000, &clock) == DisplayStatus::WrongState);   // FDI receiver off
  rig.mmio.poke(rx_ctl(0), reg::kFdiRxEnable);
  CHECK(lpt_transcoder_enable(rig.io, 108000, &clock) == DisplayStatus::Ok);
  CHECK(clock == iclkip_clock_khz(*find_iclkip(108000)));
  CHECK(rig.mmio.peek(0xE0000) == 0x031F027F && rig.mmio.peek(0xE000C) == 0x020C01DF);
  CHECK(rig.mmio.peek(trans_chicken2(0)) == reg::kTransChicken2TimingOverride);
  CHECK((rig.mmio.peek(pch_transconf(0)) & ~uint64_t{reg::kTransStateEnable}) == (reg::kTransEnable | reg::kTransInterlaceInterlaced));
  CHECK(rig.mmio.writes_to(0xC6020).back() == 1);   // iCLKIP ungated
  CHECK(lpt_transcoder_disable(rig.io) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(trans_chicken2(0)) == 0 && !(rig.mmio.peek(pch_transconf(0)) & reg::kTransEnable));

  Rig bad(Platform::Haswell, Pch::LynxPointLp);
  bad.mmio.poke(rx_ctl(0), reg::kFdiRxEnable);
  CHECK(lpt_transcoder_enable(bad.io, 5000) == DisplayStatus::InvalidArgument);   // iCLKIP cannot make 5 MHz
  CHECK(bad.mmio.writes_to(pch_transconf(0)).empty());
  CHECK(lpt_transcoder_enable(bad.io, 108000) == DisplayStatus::Timeout);         // no state bit model
  Rig cpt(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(lpt_transcoder_enable(cpt.io, 108000) == DisplayStatus::WrongPlatform);
  CHECK(lpt_transcoder_disable(cpt.io) == DisplayStatus::WrongPlatform);
}

int main() {
  test_pll();
  test_ironlake();
  test_sandybridge();
  test_ivybridge();
  test_disable();
  test_bifurcation();
  test_haswell();
  test_pch_transcoder();
  test_lynx_point();
  if (g_failed) {
    printf("IntelDisplayLegacyFdiTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyFdiTest: all passed\n");
  return 0;
}
