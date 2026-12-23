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

// Host tests only: the GPU family unit's side of the AMD video engines (hardware::amd_video::AmdVideoPlatform), written from
// docs/Hardware/AMD/VideoCodecs.md sections 6 and 7 and docs/Hardware/AMD/AmdgpuCore.md (UVD context space).
//
// Assumptions of this model:
// - The UVD context space is 512 dwords (the index is masked with 0x1FF) of plain storage.
// - SRBM_SOFT_RESET.SOFT_RESET_UVD, the SMC's UVD_PG_STATUS and SRBM_STATUS2.VCE_BUSY are single bits the test sets.
// - GRBM_GFX_INDEX selection is a lock: a second select before restore, or a restore without select, is a violation.
// Every call is a line in the shared EventLog ("ctx w 0xc1 0x1f", "uvd reset 0", "vce select 1", "vce restore").
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"

namespace drivertest {

class FakeAmdVideoPlatform final : public hardware::amd_video::AmdVideoPlatform {
 public:
  explicit FakeAmdVideoPlatform(EventLog* log = nullptr) : log_(log) {}

  uint32_t uvd_context_read(uint32_t index) override {
    const uint32_t value = context[index & 0x1FF];
    add("ctx r " + hex(index & 0x1FF) + " " + hex(value));
    return value;
  }
  void uvd_context_write(uint32_t index, uint32_t value) override {
    context[index & 0x1FF] = value;
    add("ctx w " + hex(index & 0x1FF) + " " + hex(value));
  }
  void uvd_block_reset(bool assert) override {
    block_reset = assert;
    add(std::string("uvd reset ") + (assert ? "1" : "0"));
  }
  bool uvd_power_gated() override { return power_gated; }
  bool vce_busy() override {
    ++busy_reads;
    if (busy_reads_left > 0) {
      --busy_reads_left;
      return true;
    }
    return always_busy;
  }
  bool select_vce_pipe(uint32_t pipe) override {
    if (refuse_select) return false;
    if (selected >= 0) violations.push_back("select " + std::to_string(pipe) + " while pipe " + std::to_string(selected) + " is selected");
    selected = static_cast<int32_t>(pipe);
    ++selects;
    add("vce select " + std::to_string(pipe));
    return true;
  }
  void restore_vce_pipe() override {
    if (selected < 0) violations.push_back("restore without a selection");
    selected = -1;
    add("vce restore");
  }

  uint32_t context[512] = {};
  bool block_reset = true;      // the block starts in reset, as after the GPU's own reset
  bool power_gated = false;
  bool always_busy = false;
  uint32_t busy_reads_left = 0;
  uint32_t busy_reads = 0;
  bool refuse_select = false;
  int32_t selected = -1;
  uint32_t selects = 0;
  std::vector<std::string> violations;

 private:
  void add(const std::string& line) {
    if (log_) log_->add(line);
  }
  EventLog* log_;
};

}  // namespace drivertest
