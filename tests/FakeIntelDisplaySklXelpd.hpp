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

// Host tests only: the display machine of version 14+ (Meteor Lake, Lunar Lake class) for IntelDisplaySklDisplayDevice, on the Ice
// Lake class model of FakeIntelDisplaySklDevice.hpp (TRANSCONF, DDI_BUF_CTL, the pipes' counters, PP_STATUS, GMBUS, AUX A/B sinks,
// the core with its PM demand request that completes at once) plus, from docs/Hardware/Intel/DisplaySkylakeAndLater.md 6.3, 12.4.4,
// 12.6.5:
//   - the C10/C20 message bus of every PHY lane (FakeIntelDisplaySklCx0Phy.hpp);
//   - XELPDP_PORT_BUF_CTL1 with SOC_PHY_READY and (version 14) the D2D state following its enable, DDI_BUF_CTL's D2D state on 20+; XELPDP_PORT_BUF_CTL2's lane reset acknowledges [29:28] following the reset requests
//     [31:30] and its power-state change requests [25:24] completing at once;
//   - DP_TP_STATUS idle done while DP_TP_CTL sends the idle pattern, FEC live while FEC is enabled, ACT sent (write one to clear)
//     after TRANS_DDI_FUNC_CTL's VC payload request;
//   - XELPDP_PORT_CLOCK_CTL: each lane's PLL acknowledge following its PLL request and the reference clock acknowledge following its
//     request (`stuck_pll`: the PLL never acknowledges).
#pragma once
#include <stdint.h>
#include "FakeIntelDisplaySklCx0Phy.hpp"
#include "FakeIntelDisplaySklDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLtPhy.hpp"

namespace drivertest {

struct FakeIntelDisplaySklXelpd {
  using Cx0 = hardware::intel_display_skl::IntelDisplaySklCx0Phy;
  FakeIntelDisplaySklDevice hw;
  RegisterModel& r = hw.r;
  uint8_t version;
  FakeIntelDisplaySklCx0Phy phy;
  bool stuck_pll = false;
  uint32_t pll_requests = 0;
  uint32_t lt_armed[8] = {};   // version 35: the pulse status bits each port's PHY reports on the next read
  ddcfake::FakeAuxSink aux_b20{hw.r, 0x16FC10};   // AUX B of version 20+ (DDI B's channel moved)

  explicit FakeIntelDisplaySklXelpd(uint8_t display_version) : version(display_version), phy(hw.r, display_version) {
    aux_b20.power_follows_request = hw.aux_a.power_follows_request = version >= 35;
    static constexpr uint8_t kPorts[] = {0, 1, 3, 4, 5, 6};
    for (const uint8_t port : kPorts) {
      const uint32_t ctl1 = Cx0::buf_ctl1(version, port);
      r.poke(ctl1, 1u << 24);   // SOC_PHY_READY
      // Version 14: the D2D link state [28] follows its enable [29] (version 20 has them in DDI_BUF_CTL).
      r.define(ctl1).on_write([this, ctl1](uint64_t v) { r.poke(ctl1, d2d_follows(v)); });
      const uint32_t ctl2 = Cx0::buf_ctl2(version, port), clk = Cx0::clock_ctl(version, port);
      if (version >= 35) {
        // 12.6.6: the LT PHY's PORT_BUF_CTL2 pulse status [27:26] (write one to clear) comes back on the next read once the PHY has
        // done its part; the lane reset acknowledges follow the requests; PORT_BUF_CTL5 starts with the MacCLK in reset.
        uint32_t* arm = &lt_armed[port];
        r.poke(hardware::intel_display_skl::IntelDisplaySklLtPhy::buf_ctl5(port), 1u << 11 | 0x3);
        r.define(ctl2)
            .write_one_to_clear(3u << 26)
            .on_write([this, ctl2, arm](uint64_t raw) {
              const uint32_t v = uint32_t(raw);
              uint32_t cur = uint32_t(r.peek(ctl2));
              cur = (cur & ~(3u << 28)) | ((cur >> 31) & 1u) << 29 | ((cur >> 30) & 1u) << 28;
              cur &= ~(3u << 24);
              *arm |= v & (3u << 26);
              r.poke(ctl2, cur);
            })
            .on_read([arm](uint64_t v) {
              v |= *arm;
              *arm = 0;
              return v;
            });
      } else {
        r.define(ctl2).on_write([this, ctl2](uint64_t v) {
          uint32_t w = uint32_t(v);
          const uint32_t status = ((w >> 31) & 1u) << 29 | ((w >> 30) & 1u) << 28;
          w = (w & ~(3u << 28)) | status;
          w &= ~(3u << 24);   // the power-state change completes at once
          r.poke(ctl2, w);
        });
      }
      r.define(clk).on_write([this, clk](uint64_t v) {
        uint32_t w = uint32_t(v) & ~(1u << 30 | 1u << 26 | 1u << 28 | 1u << 24 | 1u << 18);
        for (uint32_t lane = 0; lane < 2; ++lane) {
          if (w & (1u << (31 - 4 * lane))) {
            ++pll_requests;
            if (!stuck_pll) w |= 1u << (30 - 4 * lane);
          }
          if (w & (1u << (29 - 4 * lane))) w |= 1u << (28 - 4 * lane);
        }
        if (w & (1u << 19)) w |= 1u << 18;
        r.poke(clk, w);
      });
    }
    // DP_TP_CTL(transcoder) of 12+: DP_TP_STATUS idle done [25] while the idle pattern [10:8] = 2 is sent, FEC live [28] with FEC
    // enable [30].
    // DP_TP_STATUS ACT sent [24] (write one to clear) once TRANS_DDI_FUNC_CTL asks for the VC payload [8].
    for (uint32_t t = 0; t < 4; ++t) {
      const uint32_t ctl = 0x60540u + 0x1000u * t, status = ctl + 4, func = 0x60400u + 0x1000u * t;
      r.define(status).write_one_to_clear(1u << 24);
      r.define(ctl).on_write([this, ctl, status](uint64_t v) {
        r.poke(ctl, v);
        const bool idle = ((v >> 8) & 7u) == 2u, fec = (v >> 30) & 1u;
        r.poke(status, (r.peek(status) & (1u << 24)) | (idle ? 1u << 25 : 0u) | (fec ? 1u << 28 : 0u));
      });
      r.define(func).on_write([this, func, status](uint64_t v) {
        r.poke(func, v);
        if (v & (1u << 8)) r.poke_bits(status, 1u << 24);
      });
    }
    if (version >= 20) {
      for (uint8_t port = 0; port < 9; ++port) {
        const uint32_t offset = hardware::intel_display_skl::reg::DdiBufCtl(port);
        r.define(offset).on_write([this, offset](uint64_t v) {
          const bool idle = !(v & (1u << 31)) || hw.buffer_stuck;
          r.poke(offset, d2d_follows((v & ~uint64_t(1u << 7)) | (idle ? (1u << 7) : 0u)));
        });
      }
    }
  }
  // An external DisplayPort 1.4 monitor (HBR3 x4) on port B's AUX channel: FakeIntelDisplaySklDevice::dp_monitor's, at the
  // version's AUX B.
  void dp_monitor(std::vector<uint8_t> edid) {
    if (version < 20) {
      hw.dp_monitor(std::move(edid));
      return;
    }
    auto& d = aux_b20.dpcd;
    d[0x000] = 0x14, d[0x001] = 0x1E, d[0x002] = 0x84 | 0x40, d[0x003] = 0x81;
    aux_b20.i2c.add_edid(std::move(edid));
    aux_b20.on_transfer = [this] {
      auto& c = aux_b20.dpcd;
      const uint8_t pattern = c[0x102] & 0x0F;
      const uint8_t lane = pattern == 0 ? 0 : pattern == 1 ? 0x1 : 0x7;
      c[0x202] = c[0x203] = uint8_t(lane | lane << 4);
      c[0x204] = pattern > 1 ? 0x01 : 0x00;
    };
  }
  static uint64_t d2d_follows(uint64_t v) { return (v & (1u << 29)) ? (v | (1u << 28)) : (v & ~uint64_t(1u << 28)); }
  // Message-bus transactions on a port's PHY (both lanes).
  uint32_t transactions(uint8_t port) const {
    uint32_t n = 0;
    for (const auto& t : phy.log) n += t.port == port;
    return n;
  }
};

}  // namespace drivertest
