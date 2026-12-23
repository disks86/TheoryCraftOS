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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemPcode;
using intel_mem::MemStatus;
using intel_mem::PcodeStatus;

PcodeStatus IntelGen6Pcode::read_rc6_vids(Rc6Vids* out) {
  uint32_t data = 0;
  const PcodeStatus s = pcode_.read(IntelMemPcode::command(kReadRc6Vids), &data);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *out = Rc6Vids::from(data);
  return PcodeStatus::Ok;
}

PcodeStatus IntelGen6Pcode::write_rc6_vids(const Rc6Vids& vids) { return pcode_.write(IntelMemPcode::command(kWriteRc6Vids), vids.word()); }

PcodeStatus IntelGen6Pcode::raise_rc6_voltage(bool* raised) {
  *raised = false;
  Rc6Vids vids;
  PcodeStatus s = read_rc6_vids(&vids);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  if (vid_millivolts(vids.rc6) >= kMinRc6Millivolts) return PcodeStatus::Ok;
  vids.rc6 = kMinRc6Vid;
  s = write_rc6_vids(vids);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *raised = true;
  return PcodeStatus::Ok;
}

PcodeStatus IntelGen6Pcode::write_min_frequency(uint8_t gpu_ratio, uint8_t cpu_ratio) {
  return pcode_.write(IntelMemPcode::command(kWriteMinFrequency), uint32_t{gpu_ratio} | (uint32_t{cpu_ratio} << 8));
}

PcodeStatus IntelGen6Pcode::read_min_frequency(uint8_t gpu_ratio, uint8_t* cpu_ratio) {
  uint32_t data = gpu_ratio;
  const PcodeStatus s = pcode_.read(IntelMemPcode::command(kReadMinFrequency), &data);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *cpu_ratio = static_cast<uint8_t>(data);
  return PcodeStatus::Ok;
}

PcodeStatus IntelGen6Pcode::read_overclock(Overclock* out) {
  uint32_t data = 0;
  const PcodeStatus s = pcode_.read(IntelMemPcode::command(kReadOverclock), &data);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  out->supported = (data & (1u << 31)) != 0;
  out->max_ratio = static_cast<uint8_t>(data);
  return PcodeStatus::Ok;
}

intel_mem::Rc6Config rc6_config() {
  intel_mem::Rc6Config c;
  c.engines.render = 1;
  c.engines.video = 1;
  c.engines.copy = 1;
  return c;
}

MemStatus rc6_unpark(intel_mem::IntelMemUncore& uncore) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  if (!uncore.write32(intel_mem::IntelMemRc6::kRcControl, kRc6ControlValue)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus rc6_park(intel_mem::IntelMemRc6& rc6) { return rc6.force(intel_mem::Rc6ForcedState::Rc6); }

}  // namespace hardware::intel_gen6
