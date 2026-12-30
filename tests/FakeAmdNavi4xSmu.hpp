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

// Host tests only: the SMU of a Navi 4x (MP1 14.0.2, docs/Hardware/AMD/Navi4x.md 15.7, FirmwarePspSmu.md 6.5, 6.6, 6.8, 7.3, 15.3) on
// the register model of FakeNavi4xGpu, reading and writing the driver table in video memory through FakeNavi4xVram (the frame-buffer BAR,
// VRAM offset = GPU address - `vram_start`):
//   - the swsmu mailbox: a message-register write runs the message (by the 14.0.2 map) with the argument register, writes the output to
//     the argument register and 1 to the response register (0xFF for a message in `failing`, nothing for one in `silent`);
//   - GetDriverIfVersion / GetSmuVersion, the table addresses, TransferTableSmu2Dram of TABLE_COMBO_PPTABLE (the `combo` bytes) and of
//     SMU_METRICS (`metrics`), TransferTableDram2Smu of TABLE_PPTABLE (kept in `uploaded`), the allowed and enabled feature masks,
//     GetDpmFreqByIndex from `levels` (clock id -> MHz list, `fine` clock ids report bit 31), PrepareMp1ForUnload;
//   - MP1 FIRMWARE_FLAGS through the SMN pair (`pmfw_running`);
//   - the debug mailbox: a message write is recorded with its parameter (message 2 is the mode-1 reset).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"

namespace drivertest {

class FakeNavi4xSmu {
 public:
  using Message = hardware::amd_fw::swsmu::Message;

  // `vram_start` gives the GPU address of video memory offset 0 when a table moves (inside a device the plan exists only from start()).
  FakeNavi4xSmu(FakeNavi4xGpu& gpu, FakeNavi4xVram& vram, std::function<uint64_t()> vram_start, const hardware::amd_fw::ResolvedMailbox& mailbox,
                const hardware::amd_fw::ResolvedMailbox& debug, uint32_t flags_smn)
      : gpu_(gpu), vram_(vram), vram_start_(std::move(vram_start)), mailbox_(mailbox), debug_(debug), flags_smn_(flags_smn) {
    const auto& map = hardware::amd_fw::swsmu::kBackends[static_cast<uint32_t>(hardware::amd_fw::swsmu::Backend::Smu14_0_2)];
    for (uint32_t i = 0; i < hardware::amd_fw::swsmu::kMessageCount; ++i) {
      const uint16_t n = map.messages[i].number;
      if (n != hardware::amd_fw::swsmu::kAbsent && n != hardware::amd_fw::swsmu::kUnknown) by_number_[n] = static_cast<Message>(i);
    }
    RegisterModel& m = gpu_.regs;
    m.define(mailbox_.message).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
    m.define(debug_.message).on_write([this](uint64_t v) {
      debug_messages.push_back({static_cast<uint32_t>(v), static_cast<uint32_t>(gpu_.regs.peek(debug_.arguments[0]))});
    });
    // MP1 FIRMWARE_FLAGS through the SMN pair; every other SMN address reads what was stored there.
    const uint64_t index = gpu_.at(hardware::amd_navi4x::reg::kBifBx0PcieIndex), data = gpu_.at(hardware::amd_navi4x::reg::kBifBx0PcieData);
    m.define(data).on_read([this, index](uint64_t v) -> uint64_t {
      if (static_cast<uint32_t>(gpu_.regs.peek(index)) == flags_smn_) return pmfw_running ? 1u : 0u;
      return v;
    });
  }

  // --- behaviour
  bool pmfw_running = true;
  uint32_t if_version = 0x2E, smu_version = 0x00685000;
  std::vector<uint8_t> combo;     // what TABLE_COMBO_PPTABLE writes (at most the driver table)
  std::vector<uint8_t> metrics;   // what SMU_METRICS writes
  uint64_t supported_features = 0x00FFFFFFFFFFFFFFull;
  std::map<uint32_t, std::vector<uint32_t>> levels;   // clock id -> DPM levels in MHz
  std::set<uint32_t> fine;                             // clock ids with fine-grained DPM
  std::set<Message> failing, silent;

  // --- what happened
  std::vector<Message> messages;
  std::vector<uint32_t> arguments;   // the argument of each message, in the order of `messages`
  std::vector<std::pair<uint32_t, uint32_t>> debug_messages;   // (message, parameter)
  uint64_t driver_table = 0, tool_table = 0, allowed = 0, enabled = 0;
  std::vector<uint8_t> uploaded;
  std::vector<std::string> errors;

  int count(Message m) const {
    int n = 0;
    for (Message x : messages) n += x == m;
    return n;
  }
  // The arguments `m` was sent with, in order.
  std::vector<uint32_t> arguments_of(Message m) const {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < messages.size() && i < arguments.size(); ++i) {
      if (messages[i] == m) out.push_back(arguments[i]);
    }
    return out;
  }

 private:
  void table_out(const std::vector<uint8_t>& bytes) {
    const uint64_t start = vram_start_();
    if (driver_table < start) {
      errors.push_back("table transfer without a driver table");
      return;
    }
    const uint64_t at = driver_table - start;
    for (uint64_t i = 0; i + 4 <= bytes.size(); i += 4) {
      const uint32_t v = uint32_t{bytes[i]} | uint32_t{bytes[i + 1]} << 8 | uint32_t{bytes[i + 2]} << 16 | uint32_t{bytes[i + 3]} << 24;
      vram_.write(at + i, 4, v);
    }
  }
  void table_in(uint32_t bytes) {
    uploaded.clear();
    const uint64_t at = driver_table - vram_start_();
    for (uint32_t i = 0; i < bytes; i += 4) {
      const uint32_t v = static_cast<uint32_t>(vram_.read(at + i, 4));
      for (uint32_t b = 0; b < 4 && i + b < bytes; ++b) uploaded.push_back(static_cast<uint8_t>(v >> (8 * b)));
    }
  }

  void run(uint32_t number) {
    RegisterModel& m = gpu_.regs;
    const uint32_t arg = static_cast<uint32_t>(m.peek(mailbox_.arguments[0]));
    const auto found = by_number_.find(number);
    if (found == by_number_.end()) {
      errors.push_back("unknown message " + std::to_string(number));
      m.poke(mailbox_.response, 0xFE);
      return;
    }
    const Message msg = found->second;
    messages.push_back(msg);
    arguments.push_back(arg);
    if (silent.count(msg)) return;
    if (failing.count(msg)) {
      m.poke(mailbox_.response, 0xFF);
      return;
    }
    uint32_t out = arg;
    switch (msg) {
      case Message::GetDriverIfVersion: out = if_version; break;
      case Message::GetSmuVersion: out = smu_version; break;
      case Message::SetDriverDramAddrHigh: driver_table = (driver_table & 0xFFFFFFFFull) | uint64_t{arg} << 32; break;
      case Message::SetDriverDramAddrLow: driver_table = (driver_table & ~0xFFFFFFFFull) | arg; break;
      case Message::SetToolsDramAddrHigh: tool_table = (tool_table & 0xFFFFFFFFull) | uint64_t{arg} << 32; break;
      case Message::SetToolsDramAddrLow: tool_table = (tool_table & ~0xFFFFFFFFull) | arg; break;
      case Message::TransferTableSmu2Dram:
        if ((arg & 0xFFFF) == 1) table_out(combo);
        else if ((arg & 0xFFFF) == 5) table_out(metrics);
        else errors.push_back("unexpected table read " + std::to_string(arg));
        break;
      case Message::TransferTableDram2Smu:
        if ((arg & 0xFFFF) == 0) table_in(4468);
        else errors.push_back("unexpected table write " + std::to_string(arg));
        break;
      case Message::SetAllowedFeaturesMaskHigh: allowed = (allowed & 0xFFFFFFFFull) | uint64_t{arg} << 32; break;
      case Message::SetAllowedFeaturesMaskLow: allowed = (allowed & ~0xFFFFFFFFull) | arg; break;
      case Message::EnableAllSmuFeatures: enabled = allowed & supported_features; break;
      case Message::GetEnabledSmuFeaturesHigh: out = static_cast<uint32_t>(enabled >> 32); break;
      case Message::GetEnabledSmuFeaturesLow: out = static_cast<uint32_t>(enabled); break;
      case Message::GetDpmFreqByIndex: {
        const uint32_t clock = arg >> 16, level = arg & 0xFFFF;
        const auto it = levels.find(clock);
        if (it == levels.end()) {
          m.poke(mailbox_.response, 0xFE);
          return;
        }
        if (level == 0xFF) out = static_cast<uint32_t>(it->second.size()) | (fine.count(clock) ? 0x80000000u : 0u);
        else out = level < it->second.size() ? it->second[level] : 0;
        break;
      }
      default: break;
    }
    m.poke(mailbox_.arguments[0], out);
    m.poke(mailbox_.response, 1);
  }

  FakeNavi4xGpu& gpu_;
  FakeNavi4xVram& vram_;
  std::function<uint64_t()> vram_start_;
  hardware::amd_fw::ResolvedMailbox mailbox_, debug_;
  uint32_t flags_smn_;
  std::map<uint32_t, Message> by_number_;
};

// A 0x4000-byte driver-table image of the combined power-play table (Navi4x.SmuInterface.md section 4) with the fields the unit reads.
struct FakeNavi4xPowerplay {
  uint32_t platform_caps = 0x4 | 0x8 | 0x10;   // HARDWAREDC, BACO, MACO
  uint16_t shutdown_c = 118;
  uint16_t structure_size = 5812;
  uint32_t od_min_mask = 0x3FF, od_max_mask = 0x3FF;
  uint32_t features_to_run0 = 1u << 29;        // FEATURE_FAN_CONTROL
  uint8_t pptable_marker = 0x5C;               // written over the rest of the embedded PPTable_t

  std::vector<uint8_t> bytes(uint32_t od_min_offset, uint32_t od_max_offset, uint32_t features_offset) const {
    std::vector<uint8_t> b(0x4000, 0);
    auto put16 = [&](uint32_t at, uint32_t v) { b[at] = uint8_t(v); b[at + 1] = uint8_t(v >> 8); };
    auto put32 = [&](uint32_t at, uint32_t v) { for (uint32_t i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i)); };
    put16(0, structure_size);
    b[2] = 15;
    b[3] = 0;
    b[4] = 23;
    put32(0x20, platform_caps);
    put16(0x2B, shutdown_c);
    for (uint32_t i = 0; i < 4468; ++i) b[0x540 + i] = static_cast<uint8_t>(pptable_marker + i);
    put32(0x540 + od_min_offset, od_min_mask);
    put32(0x540 + od_max_offset, od_max_mask);
    put32(0x540 + features_offset, features_to_run0);
    return b;
  }
};

// The offset of a PPTable_t field (FirmwarePspSmu's 14.0.2 layout), 0 when the layout has no such field.
inline uint32_t navi4x_pptable_offset(const char* path) {
  hardware::amd_fw::SmuField f;
  if (!hardware::amd_fw::swsmu_table_field(hardware::amd_fw::swsmu::Backend::Smu14_0_2, hardware::amd_fw::swsmu::Table::Pptable, path, &f)) return 0;
  return f.offset;
}
inline std::vector<uint8_t> navi4x_combo_bytes(const FakeNavi4xPowerplay& pp) {
  return pp.bytes(navi4x_pptable_offset("SkuTable.OverDriveLimitsBasicMin.FeatureCtrlMask"),
                  navi4x_pptable_offset("SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask"), navi4x_pptable_offset("PFE_Settings.FeaturesToRun[0]"));
}
inline uint32_t navi4x_smu_clock_id(hardware::amd_fw::swsmu::Clock clock) {
  return hardware::amd_fw::swsmu::kBackends[static_cast<uint32_t>(hardware::amd_fw::swsmu::Backend::Smu14_0_2)].clocks[static_cast<uint32_t>(clock)];
}
// Writes `value` into the SMU_METRICS image at the field `path` ("SmuMetrics.AvgTemperature[0]"). False: no such field.
inline bool navi4x_set_metric(FakeNavi4xSmu& smu, const char* path, uint32_t value) {
  hardware::amd_fw::SmuField f;
  if (!hardware::amd_fw::swsmu_table_field(hardware::amd_fw::swsmu::Backend::Smu14_0_2, hardware::amd_fw::swsmu::Table::SmuMetrics, path, &f) ||
      f.offset + f.element_bytes > smu.metrics.size())
    return false;
  for (uint32_t i = 0; i < f.element_bytes; ++i) smu.metrics[f.offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
// A healthy card: the default power-play table, DPM levels for the seven clocks, an edge temperature of 45 C.
inline void navi4x_smu_defaults(FakeNavi4xSmu& smu) {
  using hardware::amd_fw::swsmu::Clock;
  smu.combo = navi4x_combo_bytes(FakeNavi4xPowerplay());
  smu.levels[navi4x_smu_clock_id(Clock::Gfxclk)] = {500, 1500, 2970};
  smu.levels[navi4x_smu_clock_id(Clock::Uclk)] = {96, 456, 1258};
  smu.levels[navi4x_smu_clock_id(Clock::Socclk)] = {300, 1200};
  for (Clock c : {Clock::Fclk, Clock::Vclk, Clock::Dclk, Clock::Dcefclk}) smu.levels[navi4x_smu_clock_id(c)] = {400, 800};
  smu.fine.insert(navi4x_smu_clock_id(Clock::Gfxclk));
  smu.metrics.assign(412, 0);
  (void)navi4x_set_metric(smu, "SmuMetrics.AvgTemperature[0]", 45);
}

}  // namespace drivertest
