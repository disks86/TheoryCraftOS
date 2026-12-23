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

// PM demand, display version 14 and later (docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.4): the display publishes what it needs
// (bandwidth, voltage, pipes, DBUF slices, PHYs, CD clock, DDI clock, scalers, PLLs) in XELPDP_INITIATE_PMDEMAND_REQUEST(0/1) and the
// punit grants it.
//
//   1. wait for the previous request: REQUEST(1) [31] and GEN12_DCPR_STATUS_1 [26] clear (10 ms each)
//   2. before a plane/CD clock update: the field-wise maximum of old, new (and, unserialised, the hardware's); after it: new (and the
//      hardware's when unserialised)
//   3. write a register only if it changes, then set REQUEST(1) [31]
//   4. wait up to 10 ms for [31] to clear (the response interrupt only wakes the waiter; this object polls, which version 20 requires)
//
// Not synchronised: the display's commit path owns it (one commit at a time). The waits may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] PmDemandStatus : uint8_t {
  Ok,
  NotSupported,        // below version 14
  Busy,                // the previous request did not finish within 10 ms
  NoResponse,          // the punit did not clear the request within 10 ms
  DeviceNotAnswering,
};
const char* pm_demand_status_name(PmDemandStatus status);

struct PmDemandState {
  uint16_t qclk_gv_bw_mbs = 0;   // [31:16] of REQUEST(0)
  uint8_t voltage_index = 0;     // [14:12]
  uint8_t qclk_gv_index = 0;     // [11:8], written 0: the punit chooses
  uint8_t active_pipes = 0;      // count
  uint8_t active_dbufs = 0;      // count of DBUF slices (versions 14-20)
  uint8_t active_phys = 0;       // non-Type-C PHYs in use, at most 7
  uint16_t cdclk_mhz = 0;        // [30:20] of REQUEST(1)
  uint16_t ddiclk_mhz = 0;       // [18:8]: the highest DDI clock, rounded up
  uint8_t scalers = 7;           // [6:4] (versions 14-20): the driver writes 7
  uint8_t plls = 0;              // [2:0]: active non-Type-C PHYs + 1, at most 7 (computed by encode())

  bool operator==(const PmDemandState&) const = default;
};
// The field-wise maximum.
[[nodiscard]] PmDemandState pm_demand_max(const PmDemandState& a, const PmDemandState& b);
// The two register values (REQUEST(1) without the enable bit) for a state on this version, with the caps of 15.4 applied: pipes and
// DBUF slices at most 3 below version 30, PHYs at most 7, PLLs = PHYs + 1 at most 7, the clocks cut to their 11-bit fields.
void pm_demand_encode(const DisplayInfo& info, const PmDemandState& state, uint32_t* request0, uint32_t* request1);
// The fields of the two registers back (the read-out of the hardware's state).
[[nodiscard]] PmDemandState pm_demand_decode(const DisplayInfo& info, uint32_t request0, uint32_t request1);

class IntelDisplaySklPmDemand {
 public:
  static constexpr uint32_t kRequest0 = 0x45230, kRequest1 = 0x45234, kDcprStatus1 = 0x46440, kChickenDcpr3 = 0x46438;
  static constexpr uint32_t kRequestEnable = 1u << 31, kInFlight = 1u << 26, kRspTimeoutDisable = 1u << 19;
  static constexpr uint64_t kTimeoutUs = 10'000, kPollUs = 10;

  IntelDisplaySklPmDemand(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info)
      : r_(registers), time_(time), info_(info) {}

  bool supported() const { return info_.version >= 14; }
  // 15.4 "at initialisation, after enabling DBUF slices": the slice count and a request (and Wa_14016740474 on 14.00 A0-C0).
  [[nodiscard]] PmDemandStatus init(uint8_t dbuf_slices);
  // Before / after the plane and CD clock update of a commit that changes the state.
  [[nodiscard]] PmDemandStatus pre_update(const PmDemandState& old_state, const PmDemandState& new_state, bool serialized);
  [[nodiscard]] PmDemandStatus post_update(const PmDemandState& new_state, bool serialized);
  // Steps 1, 3 and 4 for one state.
  [[nodiscard]] PmDemandStatus program(const PmDemandState& state);
  // What the registers hold now.
  [[nodiscard]] PmDemandState hardware_state();

 private:
  [[nodiscard]] PmDemandStatus wait_idle();

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl
