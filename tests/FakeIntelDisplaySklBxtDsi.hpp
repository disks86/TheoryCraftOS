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

// Host tests only: the MIPI DSI controller of Broxton and Gemini Lake as docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.15.2 and the
// vlv_dsi_regs table of the DsiRegisters companion describe it, each behaviour a reading of the document:
//   - BXT_DSI_PLL_ENABLE: the lock bit [30] follows the enable [31] unless `pll_stuck`.
//   - The generic FIFOs: payload dwords written to MIPI_LP/HS_GEN_DATA collect until MIPI_LP/HS_GEN_CTRL is written, which completes a
//     packet (recorded in `sent`). A read request (generic read 0/1/2, DCS read) is answered with `answer` (unless `panel_silent`): its
//     bytes are queued in the LP data FIFO and GEN_READ_DATA_AVAIL is set in MIPI_INTR_STAT. MIPI_GEN_FIFO_STAT reads the four
//     empty bits (none with `drain_stuck`) and every full bit with `fifo_full`.
//   - MIPI_INTR_STAT is write-one-to-clear; a write to MIPI_DPI_CONTROL sets SPL_PKT_SENT unless `dpi_silent`.
//   - Gemini Lake status bits of MIPI_CTRL, from the IO enable [0] and the ULPS state of MIPI_DEVICE_READY [2:1]: PORT_POWERED and
//     PHY_STATUS_PORT_READY while the IO is enabled and the port is not in ULPS (never with `io_dead`), ULPS_NOT_ACTIVE outside ULPS,
//     DATA_LANE_STOP_STATE while the device is ready in normal operation.
//   - BXT_MIPI_PORT_CTRL AFE_LATCHOUT [17] while the device is ready and not in ULPS (always with `afe_stuck_on`, never with
//     `afe_never`).
//   - Writes to some registers append a line to `events` ("pll-ctl", "pll-on", "pll-off", "prepare<port>", "ready<port>=<value>",
//     "dpi<port>=<value>", "port<port>=<value>"), in order with the panel hooks of the test that share the vector.
#pragma once
#include <stdint.h>
#include <deque>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtDsi.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

struct FakeBxtDsiPacket {
  uint8_t port = 0;
  bool lp = true;
  uint32_t ctrl = 0;
  std::vector<uint32_t> payload;
};

class FakeIntelDisplaySklBxtDsi {
 public:
  RegisterModel own{"mipi", 0x200000};
  RegisterModel& r;
  FakeDriverTime time;
  bool pll_stuck = false, io_dead = false, fifo_full = false, panel_silent = false, dpi_silent = false, drain_stuck = false;
  bool afe_stuck_on = false, afe_never = false;
  std::vector<uint8_t> answer;
  std::vector<FakeBxtDsiPacket> sent;
  std::vector<std::string> events;

  FakeIntelDisplaySklBxtDsi() : FakeIntelDisplaySklBxtDsi(own) {}
  // On another register model (a whole display's, for the device tests).
  explicit FakeIntelDisplaySklBxtDsi(RegisterModel& model) : r(model) {
    using namespace hardware::intel_display_skl::bxtdsi;
    r.define(kDsiPllEnable).on_write([this](uint64_t v) {
      if (pll_stuck) return;
      r.poke(kDsiPllEnable, (v & kPllDoEnable) ? (v | kPllLocked) : (v & ~uint64_t(kPllLocked)));
      events.push_back((v & kPllDoEnable) ? "pll-on" : "pll-off");
    });
    r.define(kDsiPllCtl).on_write([this](uint64_t) { events.push_back("pll-ctl"); });
    for (uint8_t p = 0; p < 2; ++p) {
      r.define(MipiGenFifoStat(p)).on_read([this](uint64_t) -> uint64_t {
        uint64_t v = 0;
        if (!drain_stuck) v |= kLpCtrlFifoEmpty.mask() | kHsCtrlFifoEmpty.mask() | kLpDataFifoEmpty.mask() | kHsDataFifoEmpty.mask();
        if (fifo_full) v |= kLpCtrlFifoFull.mask() | kHsCtrlFifoFull.mask() | kLpDataFifoFull.mask() | kHsDataFifoFull.mask();
        return v;
      });
      r.define(MipiLpGenData(p))
          .on_write([this, p](uint64_t v) { pending_[p][0].push_back(uint32_t(v)); })
          .on_read([this, p](uint64_t) -> uint64_t {
            if (rx_[p].empty()) return 0;
            const uint32_t w = rx_[p].front();
            rx_[p].pop_front();
            return w;
          });
      r.define(MipiHsGenData(p)).on_write([this, p](uint64_t v) { pending_[p][1].push_back(uint32_t(v)); });
      r.define(MipiLpGenCtrl(p)).on_write([this, p](uint64_t v) { packet(p, true, uint32_t(v)); });
      r.define(MipiHsGenCtrl(p)).on_write([this, p](uint64_t v) { packet(p, false, uint32_t(v)); });
      r.define(MipiIntrStat(p)).write_one_to_clear();
      r.define(MipiDpiControl(p)).on_write([this, p](uint64_t v) {
        events.push_back("dpi" + std::to_string(p) + "=" + std::to_string(v));
        if (!dpi_silent) r.poke_bits(MipiIntrStat(p), kSplPktSentInterrupt.mask());
      });
      r.define(MipiDphyParam(p)).on_write([this, p](uint64_t) { events.push_back("prepare" + std::to_string(p)); });
      r.define(MipiDeviceReady(p)).on_write([this, p](uint64_t v) { events.push_back("ready" + std::to_string(p) + "=" + std::to_string(v)); });
      r.define(MipiCtrl(p)).on_read([this, p](uint64_t v) -> uint64_t {
        const uint64_t dynamic = kGlkMipiioPortPowered.mask() | kGlkPhyStatusPortReady.mask() | kGlkUlpsNotActive.mask() |
                                 kGlkDataLaneStopState.mask();
        v &= ~dynamic;
        const uint64_t ready = r.peek(MipiDeviceReady(p));
        const uint64_t ulps = (ready >> 1) & 3u;
        const bool io = (v & kGlkMipiioEnable.mask()) && !io_dead;
        if (io && ulps != 2) v |= kGlkMipiioPortPowered.mask() | kGlkPhyStatusPortReady.mask();
        if (ulps != 2) v |= kGlkUlpsNotActive.mask();
        if ((ready & 1u) && ulps == 0) v |= kGlkDataLaneStopState.mask();
        return v;
      });
      r.define(BxtMipiPortCtrl(p))
          .on_write([this, p](uint64_t v) { events.push_back("port" + std::to_string(p) + "=" + std::to_string(v)); })
          .on_read([this, p](uint64_t v) -> uint64_t {
            const uint64_t ready = r.peek(MipiDeviceReady(p));
            const bool on = afe_stuck_on || (!afe_never && (ready & 1u) && ((ready >> 1) & 3u) != 2);
            return on ? (v | kAfeLatchout.mask()) : (v & ~uint64_t(kAfeLatchout.mask()));
          });
    }
  }

  // The packets sent on a port, LP or HS.
  std::vector<FakeBxtDsiPacket> on(uint8_t port) const {
    std::vector<FakeBxtDsiPacket> out;
    for (const auto& p : sent)
      if (p.port == port) out.push_back(p);
    return out;
  }
  bool event(const std::string& e) const {
    for (const auto& x : events)
      if (x == e) return true;
    return false;
  }
  // The position of an event, or -1.
  int index(const std::string& e) const {
    for (size_t i = 0; i < events.size(); ++i)
      if (events[i] == e) return int(i);
    return -1;
  }

 private:
  void packet(uint8_t p, bool lp, uint32_t ctrl) {
    using namespace hardware::intel_display_skl::bxtdsi;
    FakeBxtDsiPacket k;
    k.port = p;
    k.lp = lp;
    k.ctrl = ctrl;
    const uint8_t dt = uint8_t(ctrl & 0x3F);
    if (hardware::intel_display_skl::dsidt::is_long(dt)) {
      k.payload = pending_[p][lp ? 0 : 1];
      pending_[p][lp ? 0 : 1].clear();
    }
    sent.push_back(k);
    const bool read = dt == 0x04 || dt == 0x14 || dt == 0x24 || dt == 0x06;
    if (read && !panel_silent) {
      for (size_t i = 0; i < answer.size(); i += 4) {
        uint32_t w = 0;
        for (size_t j = 0; j < 4 && i + j < answer.size(); ++j) w |= uint32_t(answer[i + j]) << (8 * j);
        rx_[p].push_back(w);
      }
      r.poke_bits(MipiIntrStat(p), kGenReadDataAvail.mask());
    }
  }
  std::vector<uint32_t> pending_[2][2];
  std::deque<uint32_t> rx_[2];
};

}  // namespace drivertest
