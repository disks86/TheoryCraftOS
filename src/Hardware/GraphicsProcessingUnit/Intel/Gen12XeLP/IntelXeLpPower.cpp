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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

intel_mem::Rc6Config rc6_config(const XeLpTopology& topology, bool guc_controls) {
  intel_mem::Rc6Config c;
  c.engines = engine_set(topology);
  c.guc_controls = guc_controls;
  c.xe_flavour = false;
  return c;
}

MemStatus enable_rc6(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemRc6& rc6, bool guc_controls) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;
  if (!guc_controls) {
    uint32_t probe = 0;
    if (!uncore.read32(reg::kRcControl, &probe)) [[unlikely]] return MemStatus::NoWake;
    if (probe == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (!uncore.write32(kGucMaxIdleCount, 10)) [[unlikely]] return MemStatus::NoWake;
  }
  const MemStatus s = rc6.enable();
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)disable_rc6(uncore);
    return s;
  }
  return MemStatus::Ok;
}

MemStatus disable_rc6(intel_mem::IntelMemUncore& uncore) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;
  uint32_t probe = 0;
  if (!uncore.read32(reg::kRcControl, &probe)) [[unlikely]] return MemStatus::NoWake;
  if (probe == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  bool ok = uncore.write32(reg::kPgEnable, 0);
  ok = uncore.write32(reg::kRcControl, 0) && ok;
  ok = uncore.write32(kRcState, 0) && ok;
  return ok ? MemStatus::Ok : MemStatus::NoWake;
}

}  // namespace hardware::intel_xelp
