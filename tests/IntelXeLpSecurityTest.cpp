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

// PXP (docs/Hardware/Intel/Gen12XeLP.md 13.3) and the DG1 GSC HECI2 interface (13.4) against register models written from those sections:
// KCR_SIP reads what the test sets; HECI2's ME_CSR_HA ready bit drops while H_CSR holds the reset bit and comes back after it is released
// (the "ready after a host reset" check of 18 item 18), H_CSR's interrupt status is write-1-to-clear. Expected dwords are 13.3's table.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSecurity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPxp.hpp"

using namespace hardware::intel_xelp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

void test_termination_batch() {
  uint32_t space[32] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 32));
  CHECK(emit_pxp_termination(w, 0xf) == MemStatus::Ok);
  const uint32_t want[16] = {0x68000300, 0x13000001, 0, 0, 0x0700000f, 0x68000300, 0x13604001, 0x184, 0,
                             0x68000300, 0x76090000, 0, 0x68000300, 0, 0x05000000, 0};
  CHECK(w.count() == 16);
  for (uint32_t i = 0; i < 16; ++i) CHECK(space[i] == want[i]);
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 32));
  CHECK(emit_pxp_termination(w2, 0x80) == MemStatus::BadArgument);
  CHECK(w2.count() == 0);
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 15));
  CHECK(emit_pxp_termination(w3, 1) == MemStatus::NoSpace);
  CHECK(w3.count() == 0);
}

void test_kcr() {
  // The generated offsets agree with the GuCHuC unit's KCR block at 0x32000.
  CHECK(reg::kcr::kKcrInit == hardware::intel_uc::kKcrBaseGen12 + hardware::intel_uc::kKcrInit);
  CHECK(reg::kcr::kKcrGlobalTerminate == hardware::intel_uc::kKcrBaseGen12 + hardware::intel_uc::kKcrGlobalTerminate);
  CHECK(reg::kcr::kKcrSip == hardware::intel_uc::kKcrBaseGen12 + hardware::intel_uc::kKcrSip);
  CHECK(pxp::kArbSession == hardware::intel_uc::kPxpArbSession);

  RegisterModel regs("kcr", 4u << 20);
  FakeDriverTime time;
  XeLpPxpHardware hw(regs, time);
  hw.allow_protected_writes();
  CHECK(regs.writes_to(reg::kcr::kKcrInit) == (std::vector<uint64_t>{0x40004000u}));
  // The arbitration session comes up after 100 ms: within 250 ms.
  time.at(100'000, [&] { regs.poke(reg::kcr::kKcrSip, 1u << 15); });
  CHECK(hw.wait_session(15, true) == MemStatus::Ok);
  // It never clears: Timeout after 250 ms.
  const uint64_t t0 = time.now_us();
  CHECK(hw.wait_session(15, false) == MemStatus::Timeout);
  CHECK(time.now_us() - t0 >= pxp::kSessionTimeoutUs && time.now_us() - t0 < pxp::kSessionTimeoutUs + 1000);
  regs.poke(reg::kcr::kKcrSip, 0);
  CHECK(hw.wait_session(15, false) == MemStatus::Ok);
  CHECK(hw.wait_session(32, false) == MemStatus::BadArgument);
  hw.terminate_all();
  CHECK(regs.peek(reg::kcr::kKcrGlobalTerminate) == 1);
  hw.enable_interrupts();
  CHECK(regs.peek(reg::kCryptoRsvdIntrEnable) == 0x000e0000u && regs.peek(reg::kCryptoRsvdIntrMask) == 0xfff1ffffu);
  hw.disable_interrupts();
  CHECK(regs.peek(reg::kCryptoRsvdIntrEnable) == 0 && regs.peek(reg::kCryptoRsvdIntrMask) == 0xFFFFFFFFu);
  regs.set_dead(true);
  CHECK(hw.wait_session(15, true) == MemStatus::Dead);

  const XeLpPxpEvents a = decode_pxp_events(1u << 1);
  CHECK(a.terminated && !a.reset_complete);
  const XeLpPxpEvents b = decode_pxp_events(1u << 2);
  CHECK(b.terminated);
  const XeLpPxpEvents c = decode_pxp_events(1u << 3);
  CHECK(!c.terminated && c.reset_complete);
  CHECK(!decode_pxp_events(1u << 0).terminated && !decode_pxp_events(0).reset_complete);
}

constexpr uint32_t kHCsr = 0x259004, kMeCsr = 0x25900c;

struct HeciModel {
  RegisterModel regs{"heci", 4u << 20};
  FakeDriverTime time;
  bool firmware_stuck_ready = false, firmware_never_ready = false, die_after_release = false;
  uint32_t interrupt_status_clears = 0;
  HeciModel() {
    regs.define(kMeCsr).reset_value(heci::kCsrReady);
    regs.define(kHCsr).reset_value(heci::kCsrInterruptStatus).on_write([this](uint64_t v) {
      // Bit 1 is write-1-to-clear (counted), the rest is stored.
      if (v & heci::kCsrInterruptStatus) ++interrupt_status_clears;
      const uint32_t stored = static_cast<uint32_t>(v) & ~heci::kCsrInterruptStatus;
      regs.poke(kHCsr, stored);
      if (v & heci::kCsrReset) {
        if (!firmware_stuck_ready) regs.poke(kMeCsr, 0);
      } else if (die_after_release) {
        regs.set_dead(true);
      } else if (!firmware_never_ready) {
        regs.poke(kMeCsr, heci::kCsrReady);
      }
    });
    regs.define(reg::heci::kHeci2Base + reg::heci::kFwsts1).reset_value(0x90000245u);
    regs.define(reg::heci::kHeci2Base + reg::heci::kFwsts6).reset_value(0x6);
  }
};

struct Client final : IXeLpHeciClient {
  uint32_t calls = 0;
  void heci_interrupt() override { ++calls; }
};

void test_heci() {
  XeLpFeatures dg1;
  dg1.gsc_heci = true;
  XeLpHeciDevice d;
  CHECK(heci2_device(dg1, 0xa0000000ull, &d));
  CHECK(d.physical == 0xa0259000ull && d.bytes == 0xffc && d.interrupt_class_instance == 6 && d.interrupt_bit == (1u << 14));
  XeLpFeatures tgl;
  CHECK(!heci2_device(tgl, 0xa0000000ull, &d));

  HeciModel m;
  XeLpGscHeci heci(m.regs, m.time);
  CHECK(heci.firmware_ready());
  CHECK(heci.host_reset() == MemStatus::Ok);
  // The three H_CSR writes: reset + IG (no IE, no RDY), reset released + IG, ready + IE + IG; the status bit never written.
  CHECK(m.regs.writes_to(kHCsr) == (std::vector<uint64_t>{0x14, 0x04, 0x0d}));
  CHECK(m.interrupt_status_clears == 0);
  CHECK(heci.firmware_ready());
  CHECK(heci.firmware_status(1) == 0x90000245u && heci.firmware_status(6) == 0x6 && heci.firmware_status(7) == 0xFFFFFFFFu);
  CHECK(heci.firmware_status(0) == 0xFFFFFFFFu);
  // The firmware never acknowledges the reset, or never comes back ready: Timeout after 2 s.
  {
    HeciModel s;
    s.firmware_stuck_ready = true;
    XeLpGscHeci h(s.regs, s.time);
    const uint64_t t0 = s.time.now_us();
    CHECK(h.host_reset() == MemStatus::Timeout);
    CHECK(s.time.now_us() - t0 >= heci::kResetTimeoutUs);
    CHECK(s.regs.writes_to(kHCsr).size() == 1);
  }
  {
    HeciModel s;
    s.firmware_never_ready = true;
    XeLpGscHeci h(s.regs, s.time);
    CHECK(h.host_reset() == MemStatus::Timeout);
    CHECK(s.regs.writes_to(kHCsr).size() == 2 && !h.firmware_ready());
  }
  {
    // The interface stops answering after the reset is released: all-ones must not pass for "ready".
    HeciModel s;
    s.die_after_release = true;
    XeLpGscHeci h(s.regs, s.time);
    const uint64_t t0 = s.time.now_us();
    CHECK(h.host_reset() == MemStatus::Dead);
    CHECK(s.time.now_us() - t0 < 10'000);
  }
  {
    HeciModel s;
    s.regs.set_dead(true);
    XeLpGscHeci h(s.regs, s.time);
    CHECK(h.host_reset() == MemStatus::Dead && !h.firmware_ready());
  }
  // Interrupt bank and forwarding.
  heci.enable_interrupt();
  CHECK(m.regs.peek(reg::kGunitCsmeIntrEnable) == (1u << 14) && m.regs.peek(reg::kGunitCsmeIntrMask) == ~(1u << 14));
  Client client;
  CHECK(!heci.forward(1u << 14));   // nobody attached
  heci.attach(&client);
  CHECK(heci.forward(1u << 14) && client.calls == 1);
  CHECK(!heci.forward(1u << 15) && client.calls == 1);   // HECI1's bit is not driven on DG1
  heci.disable_interrupt();
  CHECK(m.regs.peek(reg::kGunitCsmeIntrEnable) == 0 && m.regs.peek(reg::kGunitCsmeIntrMask) == 0xFFFFFFFFu);
  CHECK(m.regs.violations().empty());
}

}  // namespace

int main() {
  test_termination_batch();
  test_kcr();
  test_heci();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpSecurityTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelXeLpSecurityTest: all passed\n");
  return 0;
}
