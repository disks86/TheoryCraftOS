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

// The display PLL manager (12.4) on a register model: the PLL lists, port rules and sharing; the Skylake, Broxton/Gemini Lake, combo,
// TBT, MG, Dekel and DG2 enable and disable sequences; DPLL_CTRL2, DPCLKA and DDI_CLK_SEL routing; TRANS_CLK_SEL; HTI reservations;
// read-out of programmed PLLs; and the failures: lock and power timeouts, a dead device, a refused Dekel access, no free PLL.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kEnable = 1u << 31, kLock = 1u << 30, kPowerEnable = 1u << 27, kPowerState = 1u << 26;

DisplayInfo info_for(uint16_t id, uint8_t version, uint32_t ref, Stepping stepping = Stepping{}) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, stepping, &info);
  CHECK(ok);
  info.reference_khz = ref;
  info.stepping = stepping;
  return info;
}

// A display whose PLL enable registers follow their requests (power enable -> power state, enable -> lock) unless stuck.
struct Machine {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  bool lock_stuck = false, power_stuck = false;

  void pll(uint32_t offset, uint32_t power_enable = kPowerEnable, uint32_t power_state = kPowerState, uint32_t enable = kEnable,
           uint32_t lock = kLock) {
    r.define(offset).on_write([=, this](uint64_t v) {
      uint64_t s = v & ~uint64_t(power_state | lock);
      if (!power_stuck && (v & power_enable)) s |= power_state;
      if (!lock_stuck && (v & enable)) s |= lock;
      r.poke(offset, s);
    });
  }
  // Skylake: the control register's bit 31 sets the PLL's DPLL_STATUS lock bit.
  void skl_pll(uint32_t control, uint32_t id) {
    r.define(control).on_write([=, this](uint64_t v) {
      if (lock_stuck) return;
      const uint64_t status = r.peek(reg::kDpllStatus);
      r.poke(reg::kDpllStatus, (v & kEnable) ? status | reg::DpllLock(id) : status & ~uint64_t(reg::DpllLock(id)));
    });
  }
  uint32_t last(uint32_t offset) const {
    const auto w = r.writes_to(offset);
    return w.empty() ? 0xDEADBEEFu : uint32_t(w.back());
  }
};

PllStatus take(IntelDisplaySklPll& pll, const PllRequest& q, uint32_t* index) {
  PllHwState s;
  const PllStatus c = pll.compute(q, &s);
  if (c != PllStatus::Ok) return c;
  return pll.acquire(q, s, index);
}

PllRequest request(uint8_t port, PllOutput output, uint32_t clock, bool tbt = false) {
  PllRequest q;
  q.port = port, q.output = output, q.port_clock = clock, q.tbt = tbt;
  return q;
}

void test_skylake() {
  Machine m;
  m.skl_pll(reg::kLcpll2Ctl, 1);
  m.skl_pll(reg::WrpllCtl(0), 2);
  m.skl_pll(reg::WrpllCtl(1), 3);
  const DisplayInfo skl = info_for(0x1916, 9, 24000);
  IntelDisplaySklPll pll(m.r, m.time, skl, nullptr);
  CHECK(pll.init() && pll.count() == 4);
  uint32_t i = 99;
  // HDMI 148.5 MHz on port B: DPLL1.
  CHECK(take(pll, request(kPortB, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && i == 1);
  CHECK(((m.r.peek(reg::kDpllCtrl1) >> 6) & 0x3F) == 0x21);
  CHECK(m.r.peek(0x6C040) == (1u << 31 | 8192u << 9 | 371u) && m.r.peek(0x6C044) != 0);
  CHECK((m.r.peek(reg::kLcpll2Ctl) & kEnable) && (m.r.peek(reg::kDpllStatus) & reg::DpllLock(1)));
  CHECK(pll.route(kPortB) == PllStatus::Ok);
  const uint32_t ctrl2 = uint32_t(m.r.peek(reg::kDpllCtrl2));
  CHECK(((ctrl2 >> 3) & 7) == (1u | 1u << 1) && !(ctrl2 & (1u << 16)));
  // Port C at the same clock shares DPLL1; DP on port D takes DPLL2; eDP on port A takes DPLL0 (bits only).
  CHECK(take(pll, request(kPortC, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && i == 1 && pll.users(1) == 2);
  CHECK(take(pll, request(kPortD, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 2);
  CHECK(((m.r.peek(reg::kDpllCtrl1) >> 12) & 0x3F) == (1u | 1u << 1) && (m.r.peek(reg::WrpllCtl(0)) & kEnable));
  CHECK(take(pll, request(kPortA, PllOutput::Edp, 540000), &i) == PllStatus::Ok && i == 0);
  CHECK((m.r.peek(reg::kDpllCtrl1) & 0x3F) == 0x01 && m.r.writes_to(reg::kLcpll1Ctl).empty());
  // Every PLL for DP/HDMI busy: a fourth different state takes DPLL3, a fifth finds none.
  CHECK(take(pll, request(kPortE, PllOutput::Dp, 162000), &i) == PllStatus::Ok && i == 3);
  CHECK(pll.release(kPortE) == PllStatus::Ok && !(m.r.peek(reg::WrpllCtl(1)) & kEnable));
  CHECK(pll.release(kPortE) == PllStatus::NotAcquired);
  CHECK(take(pll, request(kPortB, PllOutput::Dp, 162000), &i) == PllStatus::InvalidArgument);   // B still holds DPLL1
  // Read-out of DPLL1 (HDMI) and DPLL2 (DP).
  PllHwState s;
  bool enabled = false;
  CHECK(pll.read_out(1, &s, &enabled) == PllStatus::Ok && enabled && s.output == PllOutput::Hdmi && s.port_clock == 148500);
  CHECK(pll.read_out(2, &s, &enabled) == PllStatus::Ok && enabled && s.port_clock == 270000);
  CHECK(pll.read_out(0, &s, &enabled) == PllStatus::Ok && s.port_clock == 540000);
  // Releasing B keeps DPLL1 for C; releasing C disables it. Unroute gates the port.
  CHECK(pll.release(kPortB) == PllStatus::Ok && (m.r.peek(reg::kLcpll2Ctl) & kEnable));
  CHECK(pll.release(kPortC) == PllStatus::Ok && !(m.r.peek(reg::kLcpll2Ctl) & kEnable) && pll.users(1) == 0);
  CHECK(pll.unroute(kPortB) == PllStatus::Ok && (m.r.peek(reg::kDpllCtrl2) & (1u << 16)));
  CHECK(pll.route(kPortB) == PllStatus::NotAcquired);
  // TRANS_CLK_SEL [31:29] = port + 1.
  CHECK(pll.select_transcoder_clock(kTranscoderB, kPortC) == PllStatus::Ok && m.r.peek(reg::TransClkSel(1)) == 3u << 29);
  CHECK(pll.clear_transcoder_clock(kTranscoderB) == PllStatus::Ok && m.r.peek(reg::TransClkSel(1)) == 0);
  CHECK(pll.select_transcoder_clock(kTranscoderEdp, kPortA) == PllStatus::InvalidArgument);
  // A PLL that does not lock: nothing is recorded.
  m.lock_stuck = true;
  CHECK(take(pll, request(kPortB, PllOutput::Dp, 540000), &i) == PllStatus::LockTimeout);
  CHECK(pll.pll_of_port(kPortB) == -1);
  CHECK(take(pll, request(kPortB, PllOutput::Dp, 810000), &i) == PllStatus::Unsupported);
}

void test_broxton(bool glk) {
  Machine m;
  for (uint32_t port = 0; port < 3; ++port)
    m.pll(phy::BxtPortPllEnable(port), 1u << 26, 1u << 25, 1u << 31, 1u << 30);
  const DisplayInfo info = glk ? info_for(0x3184, 10, 19200) : info_for(0x5A84, 9, 19200);
  IntelDisplaySklPll pll(m.r, m.time, info, nullptr);
  CHECK(pll.init() && pll.count() == 3);
  // Port A: PHY 1, channel 0.
  m.r.poke(phy::BxtPortPcsDw12Ln01(1, 0), 0x80);
  m.r.poke(0x162514, 0x10);   // TX_DW5 lane 0
  uint32_t i = 99;
  CHECK(take(pll, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 0);
  const uint32_t en = uint32_t(m.r.peek(phy::BxtPortPllEnable(0)));
  CHECK((en & (1u << 27)) && (en & (1u << 31)) && (en & (1u << 30)) && ((en & (1u << 26)) != 0) == glk);
  CHECK(((m.r.peek(phy::BxtPortPllEbb0(1, 0)) >> 13) & 7) == 4 && ((m.r.peek(phy::BxtPortPllEbb0(1, 0)) >> 8) & 0x1F) == 1);
  CHECK((m.r.peek(phy::BxtPortPll(1, 0, 0)) & 0xFF) == 27 && ((m.r.peek(phy::BxtPortPll(1, 0, 1)) >> 8) & 0xF) == 1);
  CHECK((m.r.peek(phy::BxtPortPll(1, 0, 3)) & (1u << 16)) == 0);   // 27.0: no fraction
  CHECK(m.r.peek(phy::BxtPortPll(1, 0, 6)) == (1u << 16 | 8u << 8 | 3u) && (m.r.peek(phy::BxtPortPll(1, 0, 8)) & 0x3FF) == 9);
  CHECK(m.r.peek(phy::BxtPortPll(1, 0, 9)) == 5u << 1 && m.r.peek(phy::BxtPortPll(1, 0, 10)) == (1u << 27 | 15u << 10));
  CHECK((m.r.peek(phy::BxtPortPllEbb4(1, 0)) & (3u << 13)) == (3u << 13));
  CHECK(m.r.peek(phy::BxtPortPcsDw12Grp(1, 0)) == (0x80u | 0x0Du | 1u << 6));
  CHECK(glk ? m.last(phy::BxtPortTxDw5Grp(1, 0)) == (0x10u | 1u << 8) : m.r.writes_to(phy::BxtPortTxDw5Grp(1, 0)).empty());
  // Port C: BXT PHY 0 channel 1, GLK PHY 2 channel 0; HDMI with a fraction.
  CHECK(take(pll, request(kPortC, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && i == 2);
  const uint32_t phy_c = glk ? 2 : 0, ch_c = glk ? 0 : 1;
  CHECK((m.r.peek(phy::BxtPortPll(phy_c, ch_c, 0)) & 0xFF) != 0);
  PllHwState s;
  bool enabled = false;
  CHECK(pll.read_out(0, &s, &enabled) == PllStatus::Ok && enabled && s.port_clock == 270000);
  CHECK(pll.read_out(2, &s, &enabled) == PllStatus::Ok && enabled && s.port_clock * 10000ull >= 148500ull * 9999 &&
        s.port_clock * 10000ull <= 148500ull * 10001);
  CHECK(pll.route(kPortA) == PllStatus::Ok);   // nothing to route
  CHECK(pll.release(kPortA) == PllStatus::Ok && !(m.r.peek(phy::BxtPortPllEnable(0)) & kEnable));
  CHECK(((m.r.peek(phy::BxtPortPllEnable(0)) & (1u << 26)) != 0) == false);
  // Failures: lock; GLK power.
  m.lock_stuck = true;
  CHECK(take(pll, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::LockTimeout);
  if (glk) {
    m.lock_stuck = false, m.power_stuck = true;
    CHECK(take(pll, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::PowerTimeout);
  }
}

void test_icelake() {
  Machine m;
  for (const uint32_t e : {0x46010u, 0x46014u, 0x46020u, 0x46030u, 0x46034u, 0x46038u, 0x4603Cu}) m.pll(e);
  const DisplayInfo icl = info_for(0x8A52, 11, 24000);
  IntelDisplaySklPll pll(m.r, m.time, icl, nullptr);
  CHECK(pll.init() && pll.count() == 7);
  uint32_t i = 99;
  // HDMI on port A: DPLL0; DP on port B: DPLL1.
  CHECK(take(pll, request(kPortA, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && i == 0);
  CHECK(m.r.peek(reg::IclDpllCfgcr0(0)) == (8192u << 10 | 371u) && m.r.peek(reg::IclDpllCfgcr1(0)) == (3u << 10 | 1u << 9 | 2u << 6 | 1u << 2 | 3u));
  // Power enable before the configuration, the configuration before the enable.
  const auto w = m.r.writes();
  size_t power = w.size(), config = w.size(), enable = w.size();
  for (size_t k = 0; k < w.size(); ++k) {
    if (w[k].offset == 0x46010 && (w[k].value & kPowerEnable) && power == w.size()) power = k;
    if (w[k].offset == reg::IclDpllCfgcr0(0) && config == w.size()) config = k;
    if (w[k].offset == 0x46010 && (w[k].value & kEnable) && enable == w.size()) enable = k;
  }
  CHECK(power < config && config < enable && enable < w.size());
  CHECK(take(pll, request(kPortB, PllOutput::Dp, 540000), &i) == PllStatus::Ok && i == 1);
  m.r.poke(0x164280, 0xFFFFFFFFu & ~0u);   // everything gated, every select 3
  CHECK(pll.route(kPortA) == PllStatus::Ok && pll.route(kPortB) == PllStatus::Ok);
  const uint32_t dpclka = uint32_t(m.r.peek(0x164280));
  CHECK((dpclka & 3u) == 0 && ((dpclka >> 2) & 3u) == 1 && !(dpclka & (1u << 10)) && !(dpclka & (1u << 11)) && (dpclka & (1u << 24)));
  // Port C is TC1 (MG PLL 1); DP 270000.
  CHECK(take(pll, request(kPortC, PllOutput::Dp, 270000), &i) == PllStatus::Ok && pll.desc(i).kind == PllKind::Mg && pll.desc(i).id == 0);
  CHECK(m.r.peek(phy::MgPllDiv0(0)) == (1u << 30 | 3145728u << 8 | 168u) && (m.r.peek(phy::MgClktop2Hsclkctl(0)) & 0x3FF00u) == (2u << 14 | 1u << 12 | 2u << 8));
  CHECK((m.r.peek(reg::MgPllEnable(0)) & (kEnable | kLock)) == (kEnable | kLock));
  CHECK(pll.route(kPortC) == PllStatus::Ok && (m.r.peek(reg::DdiClkSel(kPortC)) >> 28) == 8 && !(m.r.peek(0x164280) & (1u << 12)));
  // Port D in Thunderbolt mode: the TBT PLL, DDI_CLK_SEL 0xE for 540000.
  CHECK(take(pll, request(kPortD, PllOutput::Dp, 540000, true), &i) == PllStatus::Ok && pll.desc(i).kind == PllKind::Tbt);
  CHECK(m.r.peek(reg::IclDpllCfgcr0(2)) == (0x4000u << 10 | 0x151u) && (m.r.peek(0x46020) & kEnable));
  CHECK(pll.route(kPortD) == PllStatus::Ok && (m.r.peek(reg::DdiClkSel(kPortD)) >> 28) == 0xE && !(m.r.peek(0x164280) & (1u << 13)));
  // A second TBT port at another rate shares the one TBT PLL.
  CHECK(take(pll, request(kPortE, PllOutput::Dp, 810000, true), &i) == PllStatus::Ok && pll.users(i) == 2);
  CHECK(pll.route(kPortE) == PllStatus::Ok && (m.r.peek(reg::DdiClkSel(kPortE)) >> 28) == 0xF);   // its own link rate
  CHECK(pll.unroute(kPortD) == PllStatus::Ok && (m.r.peek(0x164280) & (1u << 13)) && (m.r.peek(reg::DdiClkSel(kPortD)) >> 28) == 0);
  CHECK(pll.unroute(kPortA) == PllStatus::Ok && (m.r.peek(0x164280) & (1u << 10)));
  // Thunderbolt carries DP only; a combo port never gets the TBT PLL.
  CHECK(take(pll, request(kPortF, PllOutput::Hdmi, 297000, true), &i) == PllStatus::Unsupported);
  PllHwState tbt_state;
  CHECK(pll.compute(request(kPortD, PllOutput::Dp, 270000, true), &tbt_state) == PllStatus::Ok);
  CHECK(pll.acquire(request(kPortA, PllOutput::Dp, 270000, true), tbt_state, &i) == PllStatus::InvalidArgument);   // A holds DPLL0
  CHECK(pll.release(kPortA) == PllStatus::Ok);
  CHECK(pll.acquire(request(kPortA, PllOutput::Dp, 270000, true), tbt_state, &i) == PllStatus::NoFreePll);
  CHECK(take(pll, request(kPortA, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && i == 0);
  // Read-outs.
  PllHwState s;
  bool enabled = false;
  CHECK(pll.read_out(0, &s, &enabled) == PllStatus::Ok && enabled && s.port_clock == 148500);
  CHECK(pll.read_out(1, &s, &enabled) == PllStatus::Ok && s.port_clock == 540000);
  CHECK(pll.read_out(uint32_t(pll.find(PllKind::Mg, 0)), &s, &enabled) == PllStatus::Ok && enabled && s.port_clock == 270000);
  // Disable: enable cleared, lock gone, then power.
  CHECK(pll.release(kPortA) == PllStatus::Ok && (m.r.peek(0x46010) & (kEnable | kPowerEnable | kLock | kPowerState)) == 0);
  CHECK(pll.release(kPortC) == PllStatus::Ok && (m.r.peek(reg::MgPllEnable(0)) & (kEnable | kPowerEnable)) == 0);
  // 38.4 MHz MG: BIAS untouched, TDC only COLDSTART.
  Machine m2;
  m2.pll(0x46030);
  const DisplayInfo icl38 = info_for(0x8A52, 11, 38400);
  IntelDisplaySklPll pll2(m2.r, m2.time, icl38, nullptr);
  CHECK(pll2.init());
  m2.r.poke(phy::MgPllBias(0), 0x12345678);
  m2.r.poke(phy::MgPllTdcColdstBias(0), 0xFFFF0000);
  CHECK(take(pll2, request(kPortC, PllOutput::Dp, 540000), &i) == PllStatus::Ok);
  CHECK(m2.r.writes_to(phy::MgPllBias(0)).empty() && m2.r.peek(phy::MgPllTdcColdstBias(0)) == 0xFFFF0000u);
  // Failures: power never comes, lock never comes, the device vanishes.
  m2.power_stuck = true;
  CHECK(take(pll2, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::PowerTimeout);
  m2.power_stuck = false, m2.lock_stuck = true;
  m2.pll(0x46010);
  CHECK(take(pll2, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::LockTimeout && pll2.pll_of_port(kPortA) == -1);
  m2.r.set_dead(true);
  CHECK(take(pll2, request(kPortB, PllOutput::Dp, 270000), &i) == PllStatus::DeviceLost);
}

void test_tigerlake() {
  Machine m;
  for (uint32_t e = 0x46010; e <= 0x46044; e += 4) m.pll(e);
  IntelDisplaySklDekel dekel(m.r);
  const DisplayInfo tgl = info_for(0x9A49, 12, 19200);
  IntelDisplaySklPll none(m.r, m.time, tgl, nullptr);
  CHECK(!none.init());   // Type-C PLLs need the Dekel window
  // HTI owns DPLL0 and PHY C.
  m.r.poke(reg::kHdportState, 1u | 1u << 12 | reg::HdportDdiUsed(kPhyB));
  IntelDisplaySklPll pll(m.r, m.time, tgl, &dekel);
  CHECK(pll.init() && pll.count() == 9 && pll.hti_reserved_pll(0) && !pll.hti_reserved_pll(1) && pll.hti_reserved_phy(kPhyB) && !pll.hti_reserved_phy(kPhyA));
  uint32_t i = 99;
  CHECK(take(pll, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 1);   // DPLL1: DPLL0 is HTI's
  CHECK(take(pll, request(kPortB, PllOutput::Dp, 540000), &i) == PllStatus::Reserved);
  CHECK(m.r.peek(0x16428C) == (0x7000u << 10 | 0x1A5u));
  CHECK(m.r.peek(0x164290) == (2u << 2 | 2u << 6));                              // P3 K2, 12+: central code 0
  // TC1 (port D) DP 810000 with the VBT AFC value: Dekel window writes.
  PllRequest q = request(kPortD, PllOutput::Dp, 810000);
  q.afc_startup = 5;
  CHECK(take(pll, q, &i) == PllStatus::Ok && pll.desc(i).kind == PllKind::Dekel && pll.desc(i).id == 0);
  const uint32_t div0 = uint32_t(m.r.peek(IntelDisplaySklDekel::window_address(0, phy::DklPllDiv0(0))));
  CHECK(((div0 >> 25) & 7) == 5 && ((div0 >> 8) & 0xF) == 2 && (div0 & 0xFF) == 210);
  CHECK(m.r.peek(IntelDisplaySklDekel::window_address(0, 0x20D4)) == (0u << 14 | 0u << 12 | 1u << 8));
  CHECK(pll.route(kPortD) == PllStatus::Ok && (m.r.peek(reg::DdiClkSel(kPortD)) >> 28) == 8);
  PllHwState s;
  bool enabled = false;
  CHECK(pll.read_out(i, &s, &enabled) == PllStatus::Ok && enabled && s.port_clock == 810000);
  // TC6 (port I) uses the bit 23 clock-off.
  CHECK(take(pll, request(kPortI, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && pll.desc(i).id == 5);
  m.r.poke(0x164280, 0xFFFFFFFFu);
  CHECK(pll.route(kPortI) == PllStatus::Ok && !(m.r.peek(0x164280) & (1u << 23)));
  // TRANS_CLK_SEL on 12: [31:28] = port + 1.
  CHECK(pll.select_transcoder_clock(kTranscoderC, kPortD) == PllStatus::Ok && m.r.peek(reg::TransClkSel(2)) == 4u << 28);
}

void test_others() {
  uint32_t i = 99;
  // ADL-P A0: Wa_16011069516 after DPLL0 locks; TRANS_CLK_SEL by PHY.
  {
    Machine m;
    for (uint32_t e = 0x46010; e <= 0x46060; e += 4) m.pll(e);
    IntelDisplaySklDekel dekel(m.r);
    const DisplayInfo adlp = info_for(0x46A6, 13, 38400, step('A', 0));
    IntelDisplaySklPll pll(m.r, m.time, adlp, &dekel);
    CHECK(pll.init() && pll.count() == 7);
    CHECK(take(pll, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 0);
    CHECK(m.r.peek(reg::kTransCmtgChicken) & (1u << 1));
    CHECK(take(pll, request(kPortTc1 + 1, PllOutput::Dp, 270000), &i) == PllStatus::Ok && pll.desc(i).enable == 0x46040);
    CHECK(pll.select_transcoder_clock(kTranscoderA, kPortTc1) == PllStatus::Ok && m.r.peek(reg::TransClkSel(0)) == (uint32_t(kPhyF) + 1) << 28);
    // A refused Dekel access (the window is outside a small register space).
    RegisterModel small{"small", 0x100000};
    IntelDisplaySklDekel small_dekel(small);
    FakeDriverTime t;
    IntelDisplaySklPll p2(small, t, adlp, &small_dekel);
    CHECK(p2.init());
    small.define(0x46038).on_write([&](uint64_t v) { small.poke(0x46038, v & kPowerEnable ? v | kPowerState : v); });
    CHECK(take(p2, request(kPortTc1, PllOutput::Dp, 270000), &i) == PllStatus::PhyAccessFailed);
  }
  // JSL: port A never gets DPLL4; port D is combo PHY A with DDI_CLK_SEL = MG.
  {
    Machine m;
    for (const uint32_t e : {0x46010u, 0x46014u, 0x46030u}) m.pll(e);
    const DisplayInfo jsl = info_for(0x4E71, 11, 24000);
    IntelDisplaySklPll pll(m.r, m.time, jsl, nullptr);
    CHECK(pll.init() && pll.count() == 3);
    CHECK(take(pll, request(kPortB, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 0);
    CHECK(take(pll, request(kPortC, PllOutput::Dp, 540000), &i) == PllStatus::Ok && i == 1);
    CHECK(take(pll, request(kPortA, PllOutput::Dp, 162000), &i) == PllStatus::NoFreePll);
    CHECK(take(pll, request(kPortD, PllOutput::Dp, 162000), &i) == PllStatus::Ok && i == 2);
    CHECK(m.r.peek(reg::IclDpllCfgcr0(4)) != 0);
    CHECK(pll.route(kPortD) == PllStatus::Ok && (m.r.peek(reg::DdiClkSel(kPortD)) >> 28) == 8 && (m.r.peek(0x164280) & 3u) == 2);
    CHECK(pll.unroute(kPortD) == PllStatus::Ok && (m.r.peek(reg::DdiClkSel(kPortD)) >> 28) == 0 && (m.r.peek(0x164280) & (1u << 10)));
  }
  // DG1: PHY C/D on DPLL2/3, routed through 0x16C280.
  {
    Machine m;
    for (const uint32_t e : {0x46010u, 0x46014u, 0x46030u, 0x46034u}) m.pll(e);
    const DisplayInfo dg1 = info_for(0x4905, 12, 38400);
    IntelDisplaySklPll pll(m.r, m.time, dg1, nullptr);
    CHECK(pll.init() && pll.count() == 4);
    const uint8_t port_c = kPortTc1;   // DG1: TC1 is PHY C
    CHECK(take(pll, request(port_c, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 2 && (m.r.peek(0x46030) & kEnable));
    CHECK(m.r.peek(0x16C284) != 0);
    m.r.poke(0x16C280, 0xFFFFFFFFu);
    CHECK(pll.route(port_c) == PllStatus::Ok && (m.r.peek(0x16C280) & 3u) == 0 && !(m.r.peek(0x16C280) & (1u << 10)));
    CHECK(take(pll, request(kPortA, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 0);   // A/B never on DPLL2/3
  }
  // RKL: PHY D select at [28:27], clock-off bit 13.
  {
    Machine m;
    for (const uint32_t e : {0x46010u, 0x46014u, 0x46018u}) m.pll(e);
    const DisplayInfo rkl = info_for(0x4C8A, 12, 24000);
    IntelDisplaySklPll pll(m.r, m.time, rkl, nullptr);
    CHECK(pll.init() && pll.count() == 3);
    const uint8_t port_d = kPortTc1 + 1;   // RKL: TC2 is PHY D
    CHECK(take(pll, request(port_d, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 0);
    CHECK(take(pll, request(kPortA, PllOutput::Hdmi, 148500), &i) == PllStatus::Ok && i == 1);
    CHECK(take(pll, request(kPortB, PllOutput::Dp, 540000), &i) == PllStatus::Ok && i == 2 && m.r.peek(reg::RklDpllCfgcr0(2)) != 0);
    m.r.poke(0x164280, 0xFFFFFFFFu);
    CHECK(pll.route(port_d) == PllStatus::Ok && ((m.r.peek(0x164280) >> 27) & 3u) == 0 && !(m.r.peek(0x164280) & (1u << 13)));
    CHECK(pll.route(kPortB) == PllStatus::Ok && ((m.r.peek(0x164280) >> 2) & 3u) == 2 && !(m.r.peek(0x164280) & (1u << 11)));
  }
  // ADL-S: PHY D/E route through 0x1642BC.
  {
    Machine m;
    for (const uint32_t e : {0x46010u, 0x46014u, 0x46018u, 0x46030u}) m.pll(e);
    const DisplayInfo adls = info_for(0x4680, 12, 38400);
    IntelDisplaySklPll pll(m.r, m.time, adls, nullptr);
    CHECK(pll.init() && pll.count() == 4);
    const uint8_t port_e = kPortTc1 + 3;   // ADL-S: TC4 is PHY E
    CHECK(take(pll, request(port_e, PllOutput::Dp, 270000), &i) == PllStatus::Ok && i == 0);
    m.r.poke(0x1642BC, 0xFFFFFFFFu);
    CHECK(pll.route(port_e) == PllStatus::Ok && ((m.r.peek(0x1642BC) >> 2) & 3u) == 0 && !(m.r.peek(0x1642BC) & (1u << 5)));
  }
  // Version 14+ has no manager here.
  {
    Machine m;
    const DisplayInfo mtl = info_for(0x7D41, 14, 38400);
    IntelDisplaySklPll pll(m.r, m.time, mtl, nullptr);
    CHECK(!pll.init() && pll.count() == 0);
  }
}

void test_dg2() {
  Machine m;
  for (const uint32_t e : {0x46010u, 0x46014u, 0x46018u, 0x4601Cu, 0x46030u}) m.pll(e);
  const DisplayInfo dg2 = info_for(0x56A0, 13, 38400);
  IntelDisplaySklPll pll(m.r, m.time, dg2, nullptr);
  CHECK(pll.init() && pll.count() == 5);
  uint32_t i = 99;
  CHECK(take(pll, request(kPortA, PllOutput::Dp, 810000), &i) == PllStatus::Ok && i == 0);
  // The seven registers, then the enable, then DIV again with FORCE_EN.
  const std::vector<RegisterModel::Write> order = {
      {phy::SnpsPhyMpllbCp(0), m.r.peek(phy::SnpsPhyMpllbCp(0))},
      {phy::SnpsPhyMpllbFracn2(0), m.r.peek(phy::SnpsPhyMpllbFracn2(0))},
  };
  CHECK(m.r.wrote_in_order(order));
  const auto div_writes = m.r.writes_to(phy::SnpsPhyMpllbDiv(0));
  CHECK(div_writes.size() == 2 && (div_writes[1] == (div_writes[0] | 1u << 31)) && !(div_writes[0] & (1u << 31)));
  PllHwState s;
  bool enabled = false;
  m.r.poke(phy::SnpsPhyRefControl(0), 3u << 27);
  CHECK(pll.read_out(0, &s, &enabled) == PllStatus::Ok && enabled && s.port_clock == 810000 && !s.ref_38_4);
  CHECK(pll.release(kPortA) == PllStatus::Ok && !(m.r.peek(0x46010) & kEnable) && !(m.r.peek(phy::SnpsPhyMpllbDiv(0)) & (1u << 31)));
  // TC1 in DP-alt mode: the 38.4 MHz PRM state on PHY E, enable at 0x46030.
  PllRequest q = request(kPortTc1, PllOutput::Dp, 270000);
  q.dp_alt = true;
  CHECK(take(pll, q, &i) == PllStatus::Ok && i == 4 && (m.r.peek(0x46030) & kEnable));
  m.r.poke(phy::SnpsPhyRefControl(4), 1u << 27);
  CHECK(pll.read_out(4, &s, &enabled) == PllStatus::Ok && s.ref_38_4 && s.port_clock == 270000);
  // HDMI at a clock without a table entry: the algorithm.
  CHECK(take(pll, request(kPortB, PllOutput::Hdmi, 333333), &i) == PllStatus::Ok && i == 1);
  CHECK(pll.read_out(1, &s, &enabled) == PllStatus::Ok && (s.port_clock == 333333 || s.port_clock == 333334 || s.port_clock == 333332));
  // TRANS_CLK_SEL by PHY on 13.
  CHECK(pll.select_transcoder_clock(kTranscoderB, kPortB) == PllStatus::Ok && m.r.peek(reg::TransClkSel(1)) == 2u << 28);
  // No disable acknowledgement.
  m.lock_stuck = true;
  m.r.poke(0x46014, kEnable | kLock);
  m.r.define(0x46014).on_write([&](uint64_t v) { m.r.poke(0x46014, v | kLock); });
  CHECK(pll.release(kPortB) == PllStatus::LockTimeout);
}

}  // namespace

int main() {
  test_skylake();
  test_broxton(false);
  test_broxton(true);
  test_icelake();
  test_tigerlake();
  test_others();
  test_dg2();
  if (g_failed) {
    printf("IntelDisplaySklPllTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPllTest: all passed\n");
  return 0;
}
