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

// Host tests only: INvEvoBios with hand-written GPIO, CCB and DCB tables, standing in for the VideoBios unit's parsed tables. IED script
// runs and VPLL programming are recorded (as text lines, also into an optional EventLog so that their order against register writes
// can be checked) and answered with a scriptable status.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"

namespace nvevotest {

class FakeNvEvoBios final : public hardware::nv_evo::INvEvoBios {
 public:
  uint32_t gpio_count() const override { return static_cast<uint32_t>(gpio_.size()); }
  bool gpio_entry(uint32_t index, hardware::nv_evo::NvEvoGpioEntry& out) const override {
    if (index >= gpio_.size()) return false;
    out = gpio_[index];
    return true;
  }
  bool ccb_entry(uint32_t index, hardware::nv_evo::NvEvoCcbEntry& out) const override {
    if (index >= ccb_.size()) return false;
    out = ccb_[index];
    return true;
  }
  uint8_t ccb_primary() const override { return primary_; }
  uint8_t ccb_secondary() const override { return secondary_; }

  uint32_t dcb_output_count() const override { return static_cast<uint32_t>(dcb_.size()); }
  bool dcb_output(uint32_t index, hardware::nv_evo::NvEvoDcbOutput& out) const override {
    if (index >= dcb_.size()) return false;
    out = dcb_[index];
    return true;
  }
  hardware::nv_evo::NvEvoStatus run_ied_script(const hardware::nv_evo::NvEvoIedRequest& r) override {
    static constexpr const char* kNames[] = {"init", "off1", "off2", "on2", "on3"};
    char line[160];
    snprintf(line, sizeof line, "ied %s out%u t%04x m%04x p%x f%x clk%u or%u link%u head%u", kNames[static_cast<int>(r.script)], r.dcb_index,
             r.hasht, r.hashm, r.protocol, r.flags, r.clock_khz, r.or_index, r.link, r.head);
    record(line);
    requests_.push_back(r);
    return ied_status_;
  }
  hardware::nv_evo::NvEvoStatus set_vpll(uint32_t head, uint32_t khz) override {
    char line[64];
    snprintf(line, sizeof line, "vpll head%u %u", head, khz);
    record(line);
    return vpll_status_;
  }
  bool vpll_limits(uint32_t head, hardware::nv_evo::NvEvoPllLimits& out) const override {
    if (head > 1 || !has_vpll_limits_) return false;
    out = vpll_limits_[head];
    return true;
  }
  bool lvds_panel(hardware::nv_evo::NvEvoPanelInfo& out) const override {
    out = panel_;
    return has_panel_;
  }
  uint32_t dac_load_value() const override { return dac_load_; }
  uint32_t tv_dac_load_value() const override { return tv_dac_load_; }

  hardware::nv_evo::NvEvoStatus dp_info(const hardware::nv_evo::NvEvoDpOutputKey&, hardware::nv_evo::NvEvoDpInfo& out) const override {
    if (!has_dp_) return hardware::nv_evo::NvEvoStatus::NotFound;
    out = dp_info_;
    return hardware::nv_evo::NvEvoStatus::Ok;
  }
  hardware::nv_evo::NvEvoStatus run_dp_script(const hardware::nv_evo::NvEvoDpOutputKey& k, hardware::nv_evo::NvEvoDpScript script) override {
    char line[96];
    snprintf(line, sizeof line, "dp script%d out%u or%u link%u", static_cast<int>(script), k.dcb_index, k.or_index, k.link);
    record(line);
    if (!has_dp_) return hardware::nv_evo::NvEvoStatus::NotFound;
    return script == fail_script_ ? dp_script_status_ : hardware::nv_evo::NvEvoStatus::Ok;
  }
  bool dp_list_entry(const hardware::nv_evo::NvEvoDpOutputKey&, hardware::nv_evo::NvEvoDpList list, uint32_t index,
                     hardware::nv_evo::NvEvoDpListEntry& out) const override {
    const auto& l = list == hardware::nv_evo::NvEvoDpList::LinkCompare ? link_compare_ : script0_rates_;
    if (index >= l.size()) return false;
    out = l[index];
    return true;
  }
  hardware::nv_evo::NvEvoStatus run_script_at(const hardware::nv_evo::NvEvoDpOutputKey& k, uint16_t script) override {
    char line[96];
    snprintf(line, sizeof line, "script 0x%04x or%u link%u", script, k.or_index, k.link);
    if (script != 0) record(line);
    return hardware::nv_evo::NvEvoStatus::Ok;
  }
  bool dp_drive_level(const hardware::nv_evo::NvEvoDpOutputKey&, uint8_t pc2, uint8_t vs, uint8_t pe,
                      hardware::nv_evo::NvEvoDpDriveLevel& out) const override {
    if (!has_dp_ || pc2 > 3 || vs > 3 || pe > 3 || vs + pe > 3) return false;
    // The default 4.1 table of VideoBios.md "Drive levels": index vsoff[vs] + pe, post-cursor from pc2.
    static constexpr uint8_t kVsOff[4] = {0, 4, 7, 9};
    static constexpr uint8_t kLevels[10][3] = {{0x11, 0x00, 2}, {0x15, 0x04, 2}, {0x1a, 0x08, 4}, {0x22, 0x11, 4}, {0x1a, 0x00, 4},
                                               {0x20, 0x06, 4}, {0x27, 0x0d, 4}, {0x22, 0x00, 4}, {0x2b, 0x11, 4}, {0x33, 0x00, 4}};
    const uint8_t* l = kLevels[kVsOff[vs] + pe];
    out.drive_current = l[0];
    out.pre_emphasis = l[1];
    out.tx_pu = l[2];
    out.post_cursor = static_cast<uint8_t>(pc2 * 0x10);
    return true;
  }

  void record(const char* line) {
    calls_.emplace_back(line);
    if (log_) log_->add(line);
  }
  bool called(const std::string& line) const {
    for (const std::string& c : calls_) {
      if (c == line) return true;
    }
    return false;
  }
  // A GPIO entry: log0 / log1 as in the table (bit 0 value, bit 1 D = input).
  void gpio(uint8_t line, uint8_t function, uint8_t log0, uint8_t log1, bool default_on = false, uint8_t unk0 = 0, uint8_t unk1 = 0) {
    hardware::nv_evo::NvEvoGpioEntry e;
    e.line = line;
    e.function = function;
    e.log[0] = log0;
    e.log[1] = log1;
    e.default_on = default_on;
    e.unk0 = unk0;
    e.unk1 = unk1;
    gpio_.push_back(e);
  }

  std::vector<hardware::nv_evo::NvEvoGpioEntry> gpio_;
  std::vector<hardware::nv_evo::NvEvoCcbEntry> ccb_;
  uint8_t primary_ = 2, secondary_ = 2;
  std::vector<hardware::nv_evo::NvEvoDcbOutput> dcb_;
  std::vector<hardware::nv_evo::NvEvoIedRequest> requests_;
  std::vector<std::string> calls_;
  hardware::nv_evo::NvEvoStatus ied_status_ = hardware::nv_evo::NvEvoStatus::Ok;
  hardware::nv_evo::NvEvoStatus vpll_status_ = hardware::nv_evo::NvEvoStatus::Ok;
  hardware::nv_evo::NvEvoPanelInfo panel_;
  bool has_panel_ = false;
  hardware::nv_evo::NvEvoPllLimits vpll_limits_[2];
  bool has_vpll_limits_ = false;
  uint32_t dac_load_ = 0;
  uint32_t tv_dac_load_ = 0;
  bool has_dp_ = true;
  hardware::nv_evo::NvEvoDpInfo dp_info_{0x41, 0, false};
  std::vector<hardware::nv_evo::NvEvoDpListEntry> link_compare_;
  std::vector<hardware::nv_evo::NvEvoDpListEntry> script0_rates_;
  hardware::nv_evo::NvEvoDpScript fail_script_ = static_cast<hardware::nv_evo::NvEvoDpScript>(0xff);
  hardware::nv_evo::NvEvoStatus dp_script_status_ = hardware::nv_evo::NvEvoStatus::Ok;
  drivertest::EventLog* log_ = nullptr;
};

}  // namespace nvevotest
