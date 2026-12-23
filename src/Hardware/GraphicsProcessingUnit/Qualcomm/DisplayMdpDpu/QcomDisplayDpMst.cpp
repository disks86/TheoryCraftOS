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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"

namespace hardware::qcom_display {
namespace {
namespace r = dp_reg::dp_controller;
using namespace fixed;
}  // namespace

bool compute_dp_rate_governor(const DpRateGovernorInput& in, DpRateGovernor* out) {
  if (out == nullptr || in.pixel_khz == 0 || in.bpp == 0 || in.link_rate_khz == 0 || in.pbn == 0) [[unlikely]] return false;
  if (in.lanes != 1 && in.lanes != 2 && in.lanes != 4) [[unlikely]] return false;
  const int64_t lanes = in.lanes;
  const Fp min_slots = fp_frac(int64_t{in.pixel_khz} * in.bpp * 64, int64_t{in.link_rate_khz} * lanes * 8);
  const Fp max_slots = fp_frac(int64_t{in.pbn} * 54 * 1000, int64_t{in.link_rate_khz} * lanes);
  Fp target = (min_slots + max_slots) / 2;
  if (in.dsc_overhead != 0) target = mul(target, in.dsc_overhead);
  if (in.fec_overhead != 0) target = mul(target, in.fec_overhead);
  const int64_t ts_int = floor_int(target);
  const int64_t ts_frac = frac_part(target) != 0 ? floor_int(mul(frac_part(target), fp(256 * lanes))) : 256 * lanes;
  const Fp strm_sym = mul(fp(ts_int) + fp_frac(ts_frac, 256 * lanes), fp(lanes));
  const int64_t x_int = floor_int(strm_sym);
  const int64_t y = ceil_int(mul(frac_part(strm_sym), fp(256)));
  if (x_int < 0 || x_int > 0xffff || y < 0 || y > 0xffff) [[unlikely]] return false;
  out->x_int = static_cast<uint32_t>(x_int);
  out->y_frac_enum = static_cast<uint32_t>(y);
  return true;
}

bool dp_mst_slot_words(const DpMstSlots& slots, uint32_t* low, uint32_t* high) {
  *low = 0, *high = 0;
  if (slots.count == 0) return true;
  if (slots.start == 0 || uint32_t{slots.start} + slots.count - 1 > DpMst::kSlots) [[unlikely]] return false;
  for (uint32_t s = slots.start; s < uint32_t{slots.start} + slots.count; ++s) {
    if (s <= 32) *low |= 1u << (s - 1);
    else *high |= 1u << (s - 33);
  }
  return true;
}

void DpMst::enable() {
  link_.write(r::kRegDpMainlinkCtrl, 4, static_cast<uint32_t>(link_.read(r::kRegDpMainlinkCtrl, 4)) | kMainlinkMstBits);
  enabled_ = true;
}

void DpMst::disable() {
  link_.write(r::kRegDpMainlinkCtrl, 4, static_cast<uint32_t>(link_.read(r::kRegDpMainlinkCtrl, 4)) & ~kMainlinkMstBits);
  for (DpMstSlots& s : slots_) s = DpMstSlots{};
  enabled_ = false;
}

driver::IRegisterSpace* DpMst::stream_space(uint8_t stream, uint32_t* slots_offset, uint32_t* rg_offset) {
  switch (stream) {
    case 0: *slots_offset = r::kRegDpDp0Timeslot132, *rg_offset = r::kRegDpDp0Rg; return &link_;
    case 1: *slots_offset = r::kRegDpDp1Timeslot132, *rg_offset = r::kRegDpDp1Rg; return &link_;
    case 2: *slots_offset = r::kRegDpMstlinkTimeslot132, *rg_offset = r::kRegDpMstlinkDpRg; return mst2_;
    case 3: *slots_offset = r::kRegDpMstlinkTimeslot132, *rg_offset = r::kRegDpMstlinkDpRg; return mst3_;
    default: return nullptr;
  }
}

DpMstError DpMst::set_allocation(const DpMstSlots (&slots)[kStreams]) {
  uint64_t used = 0;
  uint32_t words[kStreams][2] = {};
  for (uint8_t i = 0; i < kStreams; ++i) {
    if (!dp_mst_slot_words(slots[i], &words[i][0], &words[i][1])) [[unlikely]] return DpMstError::BadArgument;
    const uint64_t mask = uint64_t{words[i][0]} | uint64_t{words[i][1]} << 32;
    if (used & mask) [[unlikely]] return DpMstError::BadArgument;
    used |= mask;
    uint32_t so = 0, ro = 0;
    if (slots[i].count != 0 && stream_space(i, &so, &ro) == nullptr) [[unlikely]] return DpMstError::NoStream;
  }
  for (uint8_t i = 0; i < kStreams; ++i) {
    uint32_t so = 0, ro = 0;
    driver::IRegisterSpace* space = stream_space(i, &so, &ro);
    if (space == nullptr) continue;
    space->write(so, 4, words[i][0]);
    space->write(so + 4, 4, words[i][1]);
    slots_[i] = slots[i];
  }
  return DpMstError::None;
}

DpMstError DpMst::set_rate_governor(uint8_t stream, const DpRateGovernor& rg) {
  uint32_t so = 0, ro = 0;
  driver::IRegisterSpace* space = stream_space(stream, &so, &ro);
  if (space == nullptr) [[unlikely]] return DpMstError::NoStream;
  if (rg.x_int > 0xffff || rg.y_frac_enum > 0xffff) [[unlikely]] return DpMstError::BadArgument;
  space->write(ro, 4, rg.value());
  return DpMstError::None;
}

DpMstError DpMst::trigger_act() {
  link_.write(kMstAct, 4, 1);
  time_.delay_us(kActWaitUs);
  return static_cast<uint32_t>(link_.read(kMstAct, 4)) == 0 ? DpMstError::None : DpMstError::Timeout;
}

DpMstError DpMst::remove_stream(uint8_t stream) {
  if (stream >= kStreams) [[unlikely]] return DpMstError::BadArgument;
  DpMstSlots next[kStreams];
  for (uint8_t i = 0; i < kStreams; ++i) next[i] = i == stream ? DpMstSlots{} : slots_[i];
  const DpMstError e = set_allocation(next);
  if (e != DpMstError::None) [[unlikely]] return e;
  return trigger_act();
}

}  // namespace hardware::qcom_display
