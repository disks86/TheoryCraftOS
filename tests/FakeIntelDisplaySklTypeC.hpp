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

// A model of the Type-C subsystem's display-facing registers (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.7) for
// IntelDisplaySklTypeC: the FIA registers (DFLEXDPSP live states, lane assignment and modular bit, DFLEXDPPMS, DFLEXDPCSSS, DFLEXPA1,
// DFLEXDPMLE1) in FIA1-3, the live-status ISRs of 13 and 14+, SDEISR, TCSS_DDI_STATUS, DDI_BUF_CTL ownership on 13 (the PHY becomes
// ready when owned), PORT_BUF_CTL1 on 14+ (power state follows the request, ready with it) and the version 30 TCSS display mailbox;
// and a counted power-domain double with failure injection.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTypeC.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using hardware::intel_display_skl::DisplayInfo;
using hardware::intel_display_skl::PinAssignment;
namespace tcd = hardware::intel_display_skl;

struct FakeTcPower final : tcd::ITcPowerDomains {
  std::mutex mutex;
  std::map<int, int> counts;
  std::vector<tcd::power::Domain> order;
  std::optional<tcd::power::Domain> fail;
  uint32_t gets = 0;
  int depth = 0, max_depth = 0;
  std::function<void(tcd::power::Domain)> on_get;   // runs first, unlocked (a power-well hook calling back)
  bool get(tcd::power::Domain domain) override {
    if (on_get) on_get(domain);
    std::lock_guard<std::mutex> guard(mutex);
    if (fail && *fail == domain) return false;
    ++counts[int(domain)];
    ++gets;
    order.push_back(domain);
    max_depth = ++depth > max_depth ? depth : max_depth;
    return true;
  }
  void put(tcd::power::Domain domain) override {
    std::lock_guard<std::mutex> guard(mutex);
    --counts[int(domain)];
    --depth;
  }
  int count(tcd::power::Domain domain) {
    std::lock_guard<std::mutex> guard(mutex);
    return counts[int(domain)];
  }
  int total() {
    std::lock_guard<std::mutex> guard(mutex);
    int sum = 0;
    for (const auto& [domain, n] : counts) sum += n;
    return sum;
  }
};

struct FakeTcss {
  static constexpr uint32_t kFia[3] = {0x163000, 0x16E000, 0x16F000};
  static constexpr uint32_t kSp = 0x8A0, kPms = 0x890, kCsss = 0x894, kPa1 = 0x880, kMle1 = 0x8C0;
  static constexpr uint32_t kDeHpdIsr = 0x44470, kPicaIsr = 0x16FE50, kSdeisr = 0xC4000;
  static constexpr uint32_t kMailboxCmd = 0x161300, kMailboxData = 0x161304, kBusy = 1u << 31;
  static uint32_t tcss_status(uint32_t tc) { return 0x161500u + 4u * tc; }

  DisplayInfo info;
  RegisterModel r{"tcss", 0x200000};
  FakeDriverTime time;
  bool drop_live_on_ownership = false;   // 11-12: the sink leaves when ownership is taken
  bool ready_on_ownership = false;       // 13: TCSS_DDI_STATUS ready follows DDI_BUF_CTL.TC_PHY_OWNERSHIP
  bool ready_on_power = true;            // 14+: TCSS_DDI_STATUS ready follows the TCSS power request
  bool power_state_stuck = false;        // 14+: TCSS_POWER_STATE never follows
  bool mailbox_stuck = false;            // 30: the mailbox stays busy
  std::vector<uint32_t> mailbox_data, mailbox_commands;

  explicit FakeTcss(const DisplayInfo& i) : info(i) {
    for (uint32_t fia = 0; fia < 3; ++fia) {
      r.define(kFia[fia] + kCsss).on_write([this, fia](uint64_t value) {
        if (!drop_live_on_ownership || value == 0) return;
        r.poke_bits(kFia[fia] + kSp, 0, 0x20202020u);
      });
    }
    if (info.version == 13) {
      for (uint32_t tc = 0; tc < 6; ++tc) {
        r.define(0x64000u + (3u + tc) * 0x100u).on_write([this, tc](uint64_t value) {
          if (!ready_on_ownership) return;
          const bool owned = (value & (1u << 6)) != 0;
          r.poke_bits(tcss_status(tc), owned ? 1u << 2 : 0u, owned ? 0u : 1u << 2);
        });
      }
    }
    if (info.version >= 14) {
      for (uint32_t tc = 0; tc < 4; ++tc) {
        const uint32_t ctl1 = 0x16F200u + 0x200u * tc;
        r.define(ctl1).on_write([this, tc, ctl1](uint64_t value) {
          const bool request = (value & (1u << 5)) != 0;
          if (request && !power_state_stuck) r.poke_bits(ctl1, 1u << 4);
          if (!request) r.poke_bits(ctl1, 0, 1u << 4);
          if (request && ready_on_power) r.poke_bits(tcss_status(tc), 1u << 2);
          if (!request) r.poke_bits(tcss_status(tc), 0, 1u << 2);
        });
      }
    }
    r.define(kMailboxData).on_write([this](uint64_t value) { mailbox_data.push_back(uint32_t(value)); });
    r.define(kMailboxCmd)
        .on_read([this](uint64_t value) { return mailbox_stuck ? value | kBusy : value; })
        .on_write([this](uint64_t value) {
          if (mailbox_stuck) return;
          mailbox_commands.push_back(uint32_t(value));
          r.poke(kMailboxCmd, value & ~uint64_t{kBusy});
        });
  }

  bool modular() const { return info.version >= 13 || (info.version == 12 && (r.peek(kFia[0] + kSp) & (1u << 4)) != 0); }
  uint32_t fia(uint32_t tc) const { return modular() ? tc / 2 : 0; }
  uint32_t idx(uint32_t tc) const { return modular() ? tc % 2 : tc; }

  void set_live(uint32_t tc, uint8_t live) {
    const bool alt = (live & tcd::kTcLiveDpAlt) != 0, tbt = (live & tcd::kTcLiveTbt) != 0;
    if (info.version <= 12) {
      const uint32_t sp = kFia[fia(tc)] + kSp, shift = idx(tc) * 8;
      r.poke_bits(sp, (alt ? 1u << (shift + 5) : 0u) | (tbt ? 1u << (shift + 6) : 0u), 3u << (shift + 5));
    } else {
      const uint32_t isr = info.version == 13 ? kDeHpdIsr : kPicaIsr;
      r.poke_bits(isr, (alt ? 1u << (16 + tc) : 0u) | (tbt ? 1u << tc : 0u), 1u << (16 + tc) | 1u << tc);
    }
    const uint32_t legacy_bit = 1u << (24 + tc);
    r.poke_bits(kSdeisr, (live & tcd::kTcLiveLegacy) ? legacy_bit : 0u, legacy_bit);
  }
  void set_ready(uint32_t tc, bool ready) {
    if (info.version <= 12) {
      r.poke_bits(kFia[fia(tc)] + kPms, ready ? 1u << idx(tc) : 0u, ready ? 0u : 1u << idx(tc));
    } else {
      r.poke_bits(tcss_status(tc), ready ? 1u << 2 : 0u, ready ? 0u : 1u << 2);
    }
  }
  void set_lane_assignment(uint32_t tc, uint32_t nibble) {
    const uint32_t shift = idx(tc) * 8;
    r.poke_bits(kFia[fia(tc)] + kSp, (nibble & 0xFu) << shift, 0xFu << shift);
  }
  void set_pin(uint32_t tc, PinAssignment pin) {
    if (info.version >= 20) {
      r.poke_bits(tcss_status(tc), uint32_t(pin) << 25, 0xFu << 25);
    } else {
      const uint32_t shift = idx(tc) * 4;
      r.poke_bits(kFia[fia(tc)] + kPa1, uint32_t(pin) << shift, 0xFu << shift);
    }
  }
};

}  // namespace drivertest
