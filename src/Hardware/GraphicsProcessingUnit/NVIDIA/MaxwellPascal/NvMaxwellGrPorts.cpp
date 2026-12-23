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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrPorts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

// The last address an entry writes, or false when it leaves the 32-bit space.
bool last_address(const NvMaxwellGrListEntry& entry, uint64_t* last) {
  if (entry.count == 0) [[unlikely]] return false;
  *last = uint64_t{entry.address} + uint64_t{entry.count - 1u} * entry.stride;
  return *last <= 0xffffffffu;
}

}  // namespace

NvMaxwellStatus nvmaxwell_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t gr_engine) {
  if (gr_engine > kMaxGrEngineId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellStatus bad = NvMaxwellStatus::Ok;
  const bool idle = driver::IRegisterSpace::poll(time, kNvMaxwellPollTimeoutUs, kNvMaxwellPollIntervalUs, [&] {
    (void)bar0.read32(reg::kGrStatus);   // refreshes the engine status (11.4)
    const uint32_t enable = bar0.read32(reg::kPmcEnable);
    if (nvmaxwell_is_dead(enable) && nvmaxwell_is_dead(bar0.read32(reg::kPmcBoot0))) [[unlikely]] {
      bad = NvMaxwellStatus::DeviceLost;
      return true;
    }
    if ((enable & reg::kEnableGr) == 0) return true;   // GR disabled: idle by definition
    const uint32_t busy = bar0.read32(reg::kGrBusy);
    const uint32_t engine = bar0.read32(reg::kFifoEngineStatus + reg::kFifoEngineStatusStride * gr_engine);
    bad = nvmaxwell_check_read(busy);
    if (bad == NvMaxwellStatus::Ok) bad = nvmaxwell_check_read(engine);
    if (bad != NvMaxwellStatus::Ok) [[unlikely]] return true;
    return (busy & 1u) == 0 && (engine & reg::kFifoEngineStatusCtxswInProgress) == 0;
  });
  if (bad != NvMaxwellStatus::Ok) [[unlikely]] return bad;
  return idle ? NvMaxwellStatus::Ok : NvMaxwellStatus::Timeout;
}

NvMaxwellStatus nvmaxwell_gr_send_bundles(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t gr_engine,
                                          ArrayView<const NvMaxwellGrListEntry> bundles) {
  if (gr_engine > kMaxGrEngineId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  for (const NvMaxwellGrListEntry& entry : bundles) {
    uint64_t last = 0;
    if (!last_address(entry, &last)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  bar0.write32(reg::kGrBundleMode, reg::kGrBundleModeEnter);
  NvMaxwellStatus status = NvMaxwellStatus::Ok;
  bool first = true;
  uint32_t previous = 0;
  for (const NvMaxwellGrListEntry& entry : bundles) {
    for (uint32_t i = 0; i < entry.count && status == NvMaxwellStatus::Ok; ++i) {
      const uint32_t address = entry.address + i * uint32_t{entry.stride};
      if (first || entry.value != previous) bar0.write32(reg::kGrBundleData, entry.value);
      first = false;
      previous = entry.value;
      bar0.write32(reg::kGrBundleAddress, address);
      if ((address & 0xffff) == reg::kGrGoIdleBundle) status = nvmaxwell_gr_wait_idle(bar0, time, gr_engine);
      if (status == NvMaxwellStatus::Ok) status = nvmaxwell_poll(bar0, time, reg::kGrStatus, reg::kGrStatusBundleBusy, 0);
    }
    if (status != NvMaxwellStatus::Ok) [[unlikely]] break;
  }
  bar0.write32(reg::kGrBundleMode, 0);
  return status;
}

NvMaxwellStatus nvmaxwell_gr_send_method_defaults(driver::IRegisterSpace& bar0, ArrayView<const NvMaxwellGrListEntry> methods) {
  for (const NvMaxwellGrListEntry& entry : methods) {
    uint64_t last = 0;
    if (!last_address(entry, &last) || entry.klass == 0 || (entry.address & 3) != 0 ||
        (entry.count > 1 && (entry.stride & 3) != 0) || last >= 0x4000)
        [[unlikely]]
      return NvMaxwellStatus::BadArgument;
  }
  bool first = true;
  uint32_t previous = 0;
  for (const NvMaxwellGrListEntry& entry : methods) {
    for (uint32_t i = 0; i < entry.count; ++i) {
      const uint32_t method = entry.address + i * uint32_t{entry.stride};
      if (first || entry.value != previous) bar0.write32(reg::kGrMethodDefaultData, entry.value);
      first = false;
      previous = entry.value;
      bar0.write32(reg::kGrMethodDefaultAddress, 0x80000000u | entry.klass | method << 14);
    }
  }
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
