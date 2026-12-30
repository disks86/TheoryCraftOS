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

// The SMU 11 power-management firmware of a Navi 1x chip as far as the bring-up of Navi1x.md 15.6 sees it, on the unit's register model
// (tests/FakeAmdNavi1xDevice.hpp). Written from Navi1x.md 15.6, Navi1x.Smu.md and FirmwarePspSmu.md 6.5 and 6.8.
//
// Assumptions of this model:
//   - Every message is answered at once: C2PMSG_90 gets 1 unless `responses` holds another value for that message number, and the
//     output (C2PMSG_82) is the model's answer below.
//   - GetDriverIfVersion answers `if_version`, GetSmuVersion `smu_version`, GetUMCFWWA `umc_reply`.
//   - SetAllowedFeaturesMaskHigh/Low store the allowed mask; EnableAllSmuFeatures enables the allowed bits minus `refuse`; the
//     GetEnabledSmuFeaturesHigh/Low answers read the enabled mask.
//   - GetDpmFreqByIndex answers the count for index 0xFF (bit 31 for `fine_grained`) and the level's MHz otherwise; GetMaxDpmFreq the top
//     level. The levels of each clock id are in `levels`.
//   - The driver and dummy table addresses are assembled from their High/Low pair. TransferTableDram2Smu copies the driver table (found
//     through `memory`) into `uploaded` for that table number; TransferTableSmu2Dram writes `metrics` into the driver table for table 6.
//   - Message numbers follow the back end given at construction.
//   - The firmware flags (SMN, MP1 public aperture) say the PMFW runs unless `pmfw` is false at construction. The caller has enabled the
//     SMN model of the device (FakeAmdNavi1xDevice::enable_smn) first.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"

namespace navi1xtest {

class FakeAmdNavi1xSmu11 {
 public:
  static constexpr uint32_t kMessage = 0x58A08, kArgument = 0x58A48, kResponse = 0x58A68;   // MP1_SMN_C2PMSG_66 / 82 / 90
  static constexpr uint32_t kFirmwareFlags = 0x3010024;
  using Message = hardware::amd_fw::swsmu::Message;

  using Backend = hardware::amd_fw::swsmu::Backend;
  explicit FakeAmdNavi1xSmu11(FakeAmdNavi1xDevice& dev, bool pmfw = true, Backend backend = Backend::Navi10) : dev_(dev), backend_(backend) {
    dev_.smn[hardware::amd_fw::mp1_smn(kFirmwareFlags)] = pmfw ? 1 : 0;
    dev_.bar.define(kMessage).on_write([this](uint64_t value) { on_message(static_cast<uint32_t>(value)); });
  }

  // This back end's number of a message (the Navi 10 map for Navi 10, 12, 14; the Cyan Skillfish map for MP1 11.0.8).
  uint32_t number(Message m) const {
    return hardware::amd_fw::swsmu::kBackends[static_cast<uint32_t>(backend_)].messages[static_cast<uint32_t>(m)].number;
  }
  static uint8_t clock_id(hardware::amd_fw::swsmu::Clock c) {
    using namespace hardware::amd_fw::swsmu;
    return kBackends[static_cast<uint32_t>(Backend::Navi10)].clocks[static_cast<uint32_t>(c)];
  }

  struct Sent {
    uint32_t number, argument;
    bool operator==(const Sent&) const = default;
  };
  size_t count(Message m) const {
    size_t n = 0;
    for (const Sent& s : sent) n += s.number == number(m);
    return n;
  }
  bool sent_with(Message m, uint32_t argument) const {
    for (const Sent& s : sent) {
      if (s.number == number(m) && s.argument == argument) return true;
    }
    return false;
  }
  // The position of the first message `m` in `sent`, or SIZE_MAX.
  size_t first(Message m) const {
    for (size_t i = 0; i < sent.size(); ++i) {
      if (sent[i].number == number(m)) return i;
    }
    return SIZE_MAX;
  }

  std::vector<Sent> sent;
  std::map<uint32_t, uint32_t> responses;   // message number -> response (default 1)
  uint32_t if_version = 0x37, smu_version = 0x002A3C00, umc_reply = 0;
  uint64_t allowed = 0, enabled = 0, refuse = 0;
  std::map<uint8_t, std::vector<uint32_t>> levels;   // clock id -> MHz per level
  std::map<uint8_t, uint32_t> dc_max;                 // clock id -> GetDcModeMaxDpmFreq answer (MHz; 0 when absent)
  bool fine_grained = false;
  uint64_t driver_table = 0, dummy_table = 0;
  std::map<uint32_t, std::vector<uint8_t>> uploaded;   // table number -> bytes copied at TransferTableDram2Smu
  std::vector<uint8_t> metrics;
  std::function<ByteView(uint64_t gpu_address)> memory;   // the CPU view of the buffer at a GPU address
  std::function<void(uint32_t number)> on_sent;          // called with each message number before it is answered (a test's chip model)

 private:
  void on_message(uint32_t n) {
    const uint32_t argument = static_cast<uint32_t>(dev_.bar.peek(kArgument));
    sent.push_back({n, argument});
    if (on_sent) on_sent(n);
    uint32_t out = argument;
    const auto is = [this, n](Message m) { return n == number(m); };
    if (is(Message::GetDriverIfVersion)) out = if_version;
    else if (is(Message::GetSmuVersion)) out = smu_version;
    else if (is(Message::GetUmcFwWa)) out = umc_reply;
    else if (is(Message::SetAllowedFeaturesMaskHigh)) allowed = (allowed & 0xFFFFFFFFull) | (uint64_t{argument} << 32);
    else if (is(Message::SetAllowedFeaturesMaskLow)) allowed = (allowed & ~0xFFFFFFFFull) | argument;
    else if (is(Message::EnableAllSmuFeatures)) enabled = allowed & ~refuse;
    else if (is(Message::GetEnabledSmuFeatures)) out = static_cast<uint32_t>(argument == 0 ? enabled : enabled >> 32);
    else if (is(Message::GetEnabledSmuFeaturesHigh)) out = static_cast<uint32_t>(enabled >> 32);
    else if (is(Message::GetEnabledSmuFeaturesLow)) out = static_cast<uint32_t>(enabled);
    else if (is(Message::SetDriverDramAddrHigh)) driver_table = (driver_table & 0xFFFFFFFFull) | (uint64_t{argument} << 32);
    else if (is(Message::SetDriverDramAddrLow)) driver_table = (driver_table & ~0xFFFFFFFFull) | argument;
    else if (is(Message::SetDriverDummyTableDramAddrHigh)) dummy_table = (dummy_table & 0xFFFFFFFFull) | (uint64_t{argument} << 32);
    else if (is(Message::SetDriverDummyTableDramAddrLow)) dummy_table = (dummy_table & ~0xFFFFFFFFull) | argument;
    else if (is(Message::GetDpmFreqByIndex) || is(Message::GetMaxDpmFreq)) {
      const auto found = levels.find(static_cast<uint8_t>(argument >> 16));
      const std::vector<uint32_t> none;
      const std::vector<uint32_t>& list = found == levels.end() ? none : found->second;
      const uint32_t index = argument & 0xFFFF;
      if (is(Message::GetMaxDpmFreq)) out = list.empty() ? 0 : list.back();
      else if (index == 0xFF) out = static_cast<uint32_t>(list.size()) | (fine_grained ? 0x80000000u : 0);
      else out = index < list.size() ? list[index] : 0;
    } else if (is(Message::GetDcModeMaxDpmFreq)) {
      const auto found = dc_max.find(static_cast<uint8_t>(argument >> 16));
      out = found == dc_max.end() ? 0 : found->second;
    } else if (is(Message::TransferTableDram2Smu) && memory) {
      const ByteView table = memory(driver_table);
      uploaded[argument & 0xFFFF] = std::vector<uint8_t>(table.data(), table.data() + table.size());
    } else if (is(Message::TransferTableSmu2Dram) && memory && (argument & 0xFFFF) == 6) {
      const ByteView table = memory(driver_table);
      for (size_t i = 0; i < metrics.size() && i < table.size(); ++i) table[i] = metrics[i];
    }
    dev_.bar.poke(kArgument, out);
    const auto response = responses.find(n);
    dev_.bar.poke(kResponse, response == responses.end() ? 1 : response->second);
  }

  FakeAmdNavi1xDevice& dev_;
  Backend backend_;
};

}  // namespace navi1xtest
