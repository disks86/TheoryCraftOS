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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPcode.hpp"

namespace hardware::intel_icl {

using intel_mem::IntelMemPcode;
using intel_mem::PcodeStatus;

PcodeStatus IntelIclPcode::read_rc6_vids(uint32_t* vids) {
  uint32_t data = 0;
  const PcodeStatus s = mailbox_.read(IntelMemPcode::command(pcode::kReadRc6Vids), &data);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *vids = data;
  return PcodeStatus::Ok;
}

PcodeStatus IntelIclPcode::write_min_frequency(uint32_t gpu_ratio, uint32_t ia_ratio, uint32_t ring_ratio) {
  if ((gpu_ratio | ia_ratio | ring_ratio) > 0xFFu) [[unlikely]] return PcodeStatus::IllegalData;
  const uint32_t row = gpu_ratio | (ia_ratio << 8) | (ring_ratio << 16);
  return mailbox_.write(IntelMemPcode::command(pcode::kWriteMinFrequencyTable), row);
}

PcodeStatus IntelIclPcode::read_min_frequency(uint32_t gpu_ratio, uint32_t* row) {
  if (gpu_ratio > 0xFFu) [[unlikely]] return PcodeStatus::IllegalData;
  uint32_t data = gpu_ratio;
  const PcodeStatus s = mailbox_.read(IntelMemPcode::command(pcode::kReadMinFrequencyTable), &data);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *row = data;
  return PcodeStatus::Ok;
}

PcodeStatus IntelIclPcode::read_memory_info(uint8_t subcommand, uint8_t parameter, uint32_t* data0, uint32_t* data1) {
  uint32_t d0 = 0, d1 = 0;
  const PcodeStatus s = mailbox_.read(IntelMemPcode::command(pcode::kMemSubsystemInfo, subcommand, parameter), &d0, &d1);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *data0 = d0;
  *data1 = d1;
  return PcodeStatus::Ok;
}

PcodeStatus IntelIclPcode::write_sagv(uint32_t value) { return mailbox_.write(IntelMemPcode::command(pcode::kSagvConfig), value); }

PcodeStatus IntelIclPcode::read_efficient_frequency(uint32_t* ratio_50mhz) {
  uint32_t data = 0;
  const PcodeStatus s = mailbox_.read(IntelMemPcode::command(pcode::kDynamicDutyCycle), &data);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *ratio_50mhz = (data >> 8) & 0xFFu;
  return PcodeStatus::Ok;
}

PcodeStatus IntelIclPcode::exit_tc_cold() {
  PcodeStatus s = PcodeStatus::Ok;
  for (uint32_t attempt = 0; attempt < pcode::kExitTcColdTries; ++attempt) {
    if (attempt != 0) time_.delay_us(pcode::kExitTcColdPauseUs);
    s = mailbox_.write(IntelMemPcode::command(pcode::kExitTcCold), 0);
    if (s == PcodeStatus::Ok) break;
  }
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  time_.delay_us(pcode::kExitTcColdPauseUs);   // 6.4: then wait 1 ms
  return PcodeStatus::Ok;
}

PcodeStatus IntelIclPcode::request_once(uint32_t command, uint32_t value, uint32_t reply_mask, uint32_t reply, bool* done) {
  ++last_attempts_;
  uint32_t data = value;
  const PcodeStatus s = mailbox_.read(command, &data);
  *done = s == PcodeStatus::Ok && (data & reply_mask) == reply;
  return s;
}

PcodeStatus IntelIclPcode::request(uint32_t command, uint32_t value, uint32_t reply_mask, uint32_t reply, uint64_t timeout_base_us) {
  last_attempts_ = 0;
  bool done = false;
  PcodeStatus last = request_once(command, value, reply_mask, reply, &done);
  if (done) return PcodeStatus::Ok;
  // Phase 1: every 10 us up to timeout_base; phase 2 (the reference disables preemption here; a kernel thread of this OS is not preempted
  // for long anyway): every 10 us up to 50 ms more.
  const uint64_t limits[2] = {timeout_base_us, pcode::kRequestLongUs};
  for (uint64_t limit : limits) {
    const uint64_t start = time_.now_us();
    while (time_.now_us() - start < limit) {
      time_.delay_us(pcode::kRequestRetryUs);
      last = request_once(command, value, reply_mask, reply, &done);
      if (done) return PcodeStatus::Ok;
    }
  }
  return last == PcodeStatus::Ok ? PcodeStatus::Timeout : last;
}

}  // namespace hardware::intel_icl
