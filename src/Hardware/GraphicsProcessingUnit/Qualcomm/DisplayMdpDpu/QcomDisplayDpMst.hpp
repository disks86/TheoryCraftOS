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

// The source side of DisplayPort multi-stream on the Qualcomm DP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.6 steps 1 to
// 4): MST mode in MAINLINK_CTRL, the time-slot registers of the four streams (63 slots numbered 1..63, all streams rewritten on every
// change), the rate governor DP0_RG / DP1_RG (and MSTLINK_DP_RG of streams 2 and 3) computed in 32.32 fixed point, and the allocation
// change trigger with its one-frame wait. The sink side (payload table, ALLOCATE_PAYLOAD sideband messages) is the generic MST
// topology manager's (step 5), which this unit does not hold (status file).
//
// Register spaces: `link` (streams 0 and 1, the RG registers and DP_MST_ACT), `mst2link` / `mst3link` (streams 2 and 3; may be absent).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFixed.hpp"

namespace hardware::qcom_display {

struct DpMstSlots {
  uint8_t start = 0, count = 0;   // slots start .. start + count - 1; count 0: the stream has none
};

struct DpRateGovernorInput {
  uint32_t pixel_khz = 0;
  uint32_t bpp = 0;               // the compressed bits per pixel when DSC is on
  uint32_t link_rate_khz = 0;     // 162000, 270000, 540000 or 810000
  uint32_t lanes = 0;
  uint32_t pbn = 0;               // the stream's PBN before the DSC / FEC overhead
  fixed::Fp dsc_overhead = 0;     // 0: none (12.7.7 step 7 factor)
  fixed::Fp fec_overhead = 0;     // 0: none
};
struct DpRateGovernor {
  uint32_t x_int = 0, y_frac_enum = 0;
  uint32_t value() const { return x_int << 16 | y_frac_enum; }
};
// 12.7.6 step 3. False for a zero input, lanes other than 1, 2, 4, or results that do not fit their 16-bit fields.
[[nodiscard]] bool compute_dp_rate_governor(const DpRateGovernorInput& in, DpRateGovernor* out);
// The two TIMESLOT words of one allocation (bit s - 1 of the first for s <= 32, bit s - 33 of the second). False when it leaves 1..63.
[[nodiscard]] bool dp_mst_slot_words(const DpMstSlots& slots, uint32_t* slots_1_32, uint32_t* slots_33_63);

enum class DpMstError : uint8_t { None, BadArgument, NoStream, Timeout };

class DpMst {
 public:
  static constexpr uint32_t kStreams = 4, kSlots = 63;
  static constexpr uint32_t kMainlinkMstBits = 0x04000100;      // bit 8 MST enable, bit 26
  static constexpr uint32_t kMstAct = 0x500, kActWaitUs = 20'000;

  DpMst(driver::IRegisterSpace& link, driver::IRegisterSpace* mst2, driver::IRegisterSpace* mst3, driver::ITimeSource& time)
      : link_(link), mst2_(mst2), mst3_(mst3), time_(time) {}

  void enable();    // MAINLINK_CTRL |= 0x04000100
  void disable();   // and cleared; the allocations are forgotten
  bool enabled() const { return enabled_; }

  // Every stream's slots at once (overlaps and ranges checked first; nothing is written on failure).
  [[nodiscard]] DpMstError set_allocation(const DpMstSlots (&slots)[kStreams]);
  [[nodiscard]] DpMstError set_rate_governor(uint8_t stream, const DpRateGovernor& rg);
  // Step 4: DP_MST_ACT = 1, one frame, read back 0.
  [[nodiscard]] DpMstError trigger_act();
  // Before a stream is turned off: the slots rewritten without it, then ACT.
  [[nodiscard]] DpMstError remove_stream(uint8_t stream);
  const DpMstSlots& slots(uint8_t stream) const { return slots_[stream < kStreams ? stream : 0]; }

 private:
  driver::IRegisterSpace* stream_space(uint8_t stream, uint32_t* slots_offset, uint32_t* rg_offset);

  driver::IRegisterSpace& link_;
  driver::IRegisterSpace* mst2_;
  driver::IRegisterSpace* mst3_;
  driver::ITimeSource& time_;
  DpMstSlots slots_[kStreams] = {};
  bool enabled_ = false;
};

}  // namespace hardware::qcom_display
