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

// Switching a VMware SVGA device on and off (Svga.md 7.1 steps 14, 19, 20 and 7.2):
//
//   enable_device()     14.1 save ENABLE / CONFIG_DONE / TRACES, 14.2 ENABLE = ENABLE | HIDE, 14.3 TRACES, 14.4 the FIFO (SVGA II) or CONFIG_DONE
//                       (SVGA3), 14.5 the fence the software counter starts at. On failure the saved registers are restored again.
//   identify_driver()   step 19, with SVGA_CAP2_DX2.
//   show_device()       step 20: ENABLE = ENABLE (HIDE dropped): the device's own scan-out is shown.
//   hide_device()       7.2 step 1 (and suspend): ENABLE = ENABLE | HIDE.
//   disable_device()    7.2 steps 4 to 6, after the caller has released command buffers, MOBs and OTables (steps 2, 3).
//
// The guest driver id is SVGA_REG_GUEST_DRIVER_ID_UNKNOWN: the id lets the host work around bugs of known drivers (Svga.md 5.2), and this driver is
// neither Linux's nor WDDM's, so it must not claim either.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"

namespace hardware::vmw_svga {

struct VmwSvgaSavedRegisters {
  uint32_t enable = 0, config_done = 0, traces = 0;
  bool saved = false;
};

enum class EnableStatus : uint8_t {
  Ok,
  FifoFailed,    // the SVGA II FIFO set-up failed (see the FIFO's status)
};

struct VmwSvgaEnableResult {
  EnableStatus status = EnableStatus::Ok;
  FifoSetupStatus fifo = FifoSetupStatus::Ok;
  uint32_t traces = 0;          // what was written to SVGA_REG_TRACES
  uint32_t fence = 0;           // the device's fence at enable: the software counter starts here (14.5)
};

// The driver's version words for step 19 (major << 24 | minor << 16 | patch).
inline constexpr uint32_t kDriverVersion = (1u << 24) | (0u << 16) | 0u;

// 14.1 to 14.5. `fifo` is the SVGA II FIFO (null on SVGA3, or on an SVGA II without FIFO memory, which then has no command path and no CONFIG_DONE).
// `announce_3d` as for VmwSvgaFifo::configure().
[[nodiscard]] VmwSvgaEnableResult enable_device(VmwSvgaRegisterFile& registers, const VmwSvgaDeviceInfo& info, VmwSvgaFifo* fifo, bool announce_3d,
                                               VmwSvgaSavedRegisters& saved);
// Step 19: writes the id, the three versions and SUBMIT. Does nothing without SVGA_CAP2_DX2 (the registers do not exist); returns whether it wrote.
bool identify_driver(VmwSvgaRegisterFile& registers, const VmwSvgaDeviceInfo& info, uint32_t os_version);
void show_device(VmwSvgaRegisterFile& registers);
void hide_device(VmwSvgaRegisterFile& registers);

// SVGA_REG_SYNC = 1, then SVGA_REG_BUSY until it reads 0 (both personalities). False after `timeout_us`.
[[nodiscard]] bool wait_device_idle(VmwSvgaRegisterFile& registers, driver::ITimeSource& time, uint64_t timeout_us);

struct VmwSvgaDisableResult {
  bool idle = false;            // step 4 finished within the timeout
  uint32_t fence = 0;           // step 5's last fence read
};
// 7.2 steps 4 to 6. `fifo` as for enable_device(); it is unconfigured afterwards. Linux waits for BUSY without a limit; the unit stops after
// `idle_timeout_us` and restores the registers all the same (the device is being let go either way).
VmwSvgaDisableResult disable_device(VmwSvgaRegisterFile& registers, const VmwSvgaDeviceInfo& info, VmwSvgaFifo* fifo, const VmwSvgaSavedRegisters& saved,
                                    driver::ITimeSource& time, uint64_t idle_timeout_us);

// The current fence of the device: SVGA_REG_FENCE on SVGA3, SVGA_FIFO_FENCE on SVGA II (0 when neither exists).
uint32_t read_device_fence(VmwSvgaRegisterFile& registers, VmwSvgaFifo* fifo);

}  // namespace hardware::vmw_svga
