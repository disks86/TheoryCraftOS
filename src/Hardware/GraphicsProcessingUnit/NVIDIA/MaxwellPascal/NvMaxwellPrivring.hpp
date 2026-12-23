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

// The PRI ring of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md sections 5.4, 6, 7.3 and 14.1): its start-up on GM107 (the GK104
// scheme), on GM20B and on GP10B (GM200..GP108 need none: the VBIOS devinit starts the ring), and its interrupt: the master status, the error
// words of the stations, the PRI timeout record, the acknowledge, and on GM20B the ring reset when the ring went down.
//
// The interrupt service waits (the acknowledge poll), so it runs in a thread (the deferred half), never in the fast routine. Neither call is
// synchronized: the device calls them under its lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint64_t kRingAckTimeoutUs = 2'000'000, kRingAckIntervalUs = 20;
inline constexpr uint64_t kRingResetHoldUs = 20;   // GM20B: PMC_ENABLE bit 5 off 20 us, on, 20 us (7.3 step 2)

// Starts the ring as the chip needs it (7.3 / 5.4). Ok without any access on GM200..GP108.
[[nodiscard]] NvMaxwellStatus nvmaxwell_privring_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

enum class NvMaxwellStationKind : uint8_t { Hub, Fbp, Gpc };
struct NvMaxwellStationError {
  NvMaxwellStationKind kind = NvMaxwellStationKind::Hub;
  uint8_t index = 0;
  uint32_t address = 0, data = 0, status = 0;   // the three words at +0, +4, +8 of the station's error block
};

struct NvMaxwellPrivringReport {
  uint32_t status0 = 0, status1 = 0;
  // Status 0 bits (5.4, nvgpu): 0 connectivity fault, 1 disconnect fault, 2 overflow fault, 8 global write error on the SYS station.
  bool start_connectivity_fault() const { return status0 & 0x1; }
  bool disconnect_fault() const { return status0 & 0x2; }
  bool overflow_fault() const { return status0 & 0x4; }
  bool sys_write_error() const { return status0 & 0x100; }
  static constexpr uint32_t kMaxStations = 24;
  NvMaxwellStationError stations[kMaxStations];
  uint32_t station_count = 0;
  bool stations_truncated = false;   // more stations reported an error than fit
  // The PTIMER PRI timeout record (5.4): save 0 bit 1 write, bits 23:2 address >> 2, bit 31 FECS target; save 1 the data; the FECS code.
  uint32_t timeout_save0 = 0, timeout_save1 = 0, timeout_fecs_code = 0;
  uint32_t timeout_address() const { return timeout_save0 & 0x00fffffcu; }
  bool timeout_write() const { return timeout_save0 & 0x2; }
  bool timeout_fecs() const { return timeout_save0 & 0x80000000u; }
  bool ring_reset = false;           // GM20B: the ring was down and was started again
};

// Services a PRIVRING interrupt (14.1): reads both status words, the error words of every HUB and FBP station whose status word is not 0
// and of every GPC station status 1 names, the PRI timeout record, acknowledges (command 2, poll bits 5:0 = 0 for 2 s), and on GM20B
// restarts the ring when status 0 bits 2:0 are set. Timeout when the acknowledge does not complete; DeviceLost on all-ones.
[[nodiscard]] NvMaxwellStatus nvmaxwell_privring_intr(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                      NvMaxwellPrivringReport* report);

}  // namespace hardware::nv_maxwell
