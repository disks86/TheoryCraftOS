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

// The bench the Cloud AI 100 protocol tests share: DMA arena, virtual clock, the MHI device model (tests/FakeQcomAicMhi.hpp), the unit's MHI host
// controller brought to M0, and a listener that routes each channel's transfers to the protocol client the test bound to it (what the device object
// does on the machine).
#pragma once
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeQcomAicMhi.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"

namespace drivertest {

struct QcomAicRouter final : hardware::qcom_aic::IMhiListener {
  hardware::qcom_aic::IQcomAicChannelClient* clients[128] = {};
  std::vector<int> ees;
  uint32_t unrouted = 0;
  void on_execution_environment(hardware::qcom_aic::reg::ExecEnv ee) override { ees.push_back(static_cast<int>(ee)); }
  void on_mhi_state(uint8_t) override {}
  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, hardware::qcom_aic::CompletionCode code) override {
    if (channel < 128 && clients[channel]) {
      clients[channel]->on_transfer(channel, cookie, bytes, code);
      return;
    }
    ++unrouted;
  }
  void bind(uint32_t uplink, hardware::qcom_aic::IQcomAicChannelClient* client) {
    clients[uplink] = client;
    clients[uplink + 1] = client;
  }
};

struct QcomAicBench {
  DmaArena arena;
  FakeDriverTime time;
  FakeQcomAicMhi model;
  QcomAicRouter router;
  hardware::qcom_aic::QcomAicMhi mhi;

  explicit QcomAicBench(hardware::qcom_aic::Family family = hardware::qcom_aic::Family::Aic100)
      : mhi(model.regs, time, arena, hardware::qcom_aic::family_config(family)) {
    mhi.set_listener(&router);
  }
  // map, initialize, power-up and M0, then the channel pairs started.
  bool up(std::initializer_list<uint32_t> pairs) {
    using hardware::qcom_aic::MhiStatus;
    hardware::qcom_aic::reg::ExecEnv ee = hardware::qcom_aic::reg::ExecEnv::Fp;
    if (mhi.map() != MhiStatus::Ok || mhi.initialize() != MhiStatus::Ok || mhi.power_up(&ee) != MhiStatus::Ok || mhi.enter_m0() != MhiStatus::Ok)
      return false;
    for (uint32_t uplink : pairs)
      if (mhi.start_pair(uplink) != MhiStatus::Ok) return false;
    return true;
  }
  // Event passes until one finds nothing (at most `rounds`).
  uint32_t pump(uint32_t rounds = 1000) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < rounds; ++i) {
      uint32_t n = 0;
      (void)mhi.process_events(&n);
      total += n;
      if (n == 0) break;
    }
    return total;
  }
  bool clean(int line) {
    if (model.violations.empty() && model.regs.violations().empty()) return true;
    printf("FAILED line %d: MHI model violations:\n", line);
    for (const std::string& v : model.violations) printf("  %s\n", v.c_str());
    for (const std::string& v : model.regs.violations()) printf("  %s\n", v.c_str());
    return false;
  }
};

}  // namespace drivertest
