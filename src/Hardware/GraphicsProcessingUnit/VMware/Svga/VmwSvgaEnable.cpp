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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t kEnableAndHide = reg::kRegEnableEnable | reg::kRegEnableHide;
constexpr uint64_t kIdlePollUs = 1'000;

void restore(VmwSvgaRegisterFile& registers, const VmwSvgaSavedRegisters& saved) {
  // 7.2 step 5: CONFIG_DONE, ENABLE, TRACES, in that order.
  registers.write(reg::kRegConfigDone, saved.config_done);
  registers.write(reg::kRegEnable, saved.enable);
  registers.write(reg::kRegTraces, saved.traces);
}
}  // namespace

uint32_t read_device_fence(VmwSvgaRegisterFile& registers, VmwSvgaFifo* fifo) {
  if (registers.personality() == Personality::Svga3) return registers.read(reg::kRegFence);
  return fifo ? fifo->fence() : 0;
}

VmwSvgaEnableResult enable_device(VmwSvgaRegisterFile& registers, const VmwSvgaDeviceInfo& info, VmwSvgaFifo* fifo, bool announce_3d,
                                  VmwSvgaSavedRegisters& saved) {
  VmwSvgaEnableResult result;
  // 14.1.
  saved.enable = registers.read(reg::kRegEnable);
  saved.config_done = registers.read(reg::kRegConfigDone);
  saved.traces = registers.read(reg::kRegTraces);
  saved.saved = true;
  // 14.2.
  registers.write(reg::kRegEnable, kEnableAndHide);
  // 14.3.
  result.traces = (!info.has_command_path && info.has(reg::kCapTraces)) ? 1u : 0u;
  registers.write(reg::kRegTraces, result.traces);
  // 14.4.
  if (info.personality == Personality::Svga3) {
    registers.write(reg::kRegConfigDone, 1);
  } else if (fifo) {
    result.fifo = fifo->configure(info, announce_3d);
    if (result.fifo != FifoSetupStatus::Ok) [[unlikely]] {
      restore(registers, saved);
      result.status = EnableStatus::FifoFailed;
      return result;
    }
  }
  // 14.5.
  result.fence = read_device_fence(registers, fifo);
  return result;
}

bool identify_driver(VmwSvgaRegisterFile& registers, const VmwSvgaDeviceInfo& info, uint32_t os_version) {
  if (!info.has2(reg::kCap2Dx2)) return false;
  registers.write(reg::kRegGuestDriverId, reg::kRegGuestDriverIdUnknown);
  registers.write(reg::kRegGuestDriverVersion1, os_version);
  registers.write(reg::kRegGuestDriverVersion2, kDriverVersion);
  registers.write(reg::kRegGuestDriverVersion3, 0);
  registers.write(reg::kRegGuestDriverId, reg::kRegGuestDriverIdSubmit);
  return true;
}

void show_device(VmwSvgaRegisterFile& registers) { registers.write(reg::kRegEnable, reg::kRegEnableEnable); }
void hide_device(VmwSvgaRegisterFile& registers) { registers.write(reg::kRegEnable, kEnableAndHide); }

bool wait_device_idle(VmwSvgaRegisterFile& registers, driver::ITimeSource& time, uint64_t timeout_us) {
  registers.write(reg::kRegSync, reg::kSyncGeneric);
  return driver::IRegisterSpace::poll(time, timeout_us, kIdlePollUs, [&] { return registers.read(reg::kRegBusy) == 0; });
}

VmwSvgaDisableResult disable_device(VmwSvgaRegisterFile& registers, const VmwSvgaDeviceInfo& info, VmwSvgaFifo* fifo, const VmwSvgaSavedRegisters& saved,
                                    driver::ITimeSource& time, uint64_t idle_timeout_us) {
  VmwSvgaDisableResult result;
  // Step 4.
  result.idle = wait_device_idle(registers, time, idle_timeout_us);
  // Step 5.
  result.fence = read_device_fence(registers, fifo);
  if (saved.saved) restore(registers, saved);
  if (fifo) fifo->unconfigure();
  // Step 6 (the vectors are the interrupt layer's to free).
  if (info.has(reg::kCapIrqmask)) {
    registers.write(reg::kRegIrqmask, 0);
    registers.acknowledge_irq(registers.irq_status());
  }
  return result;
}

}  // namespace hardware::vmw_svga
