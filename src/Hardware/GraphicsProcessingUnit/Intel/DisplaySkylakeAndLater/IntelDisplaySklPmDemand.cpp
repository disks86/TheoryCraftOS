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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPmDemand.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

template <class T>
constexpr T max_of(T a, T b) { return a > b ? a : b; }
template <class T>
constexpr T min_of(T a, T b) { return a < b ? a : b; }

// The REQUEST(0) fields that exist on a version, and the REQUEST(1) fields.
uint32_t request0_mask(const DisplayInfo& info) {
  uint32_t mask = reg::kXelpdpPmdemandQclkGvBwMask.mask() | reg::kXelpdpPmdemandVoltageIndexMask.mask() |
                  reg::kXelpdpPmdemandQclkGvIndexMask.mask() | reg::kXelpdpPmdemandPhysMask.mask();
  mask |= info.version >= 30 ? reg::kXe3PmdemandPipesMask.mask() : reg::kXelpdpPmdemandPipesMask.mask() | reg::kXelpdpPmdemandDbufsMask.mask();
  return mask;
}
uint32_t request1_mask(const DisplayInfo& info) {
  uint32_t mask = reg::kXelpdpPmdemandCdclkFreqMask.mask() | reg::kXelpdpPmdemandDdiclkFreqMask.mask() | reg::kXelpdpPmdemandPllsMask.mask();
  if (info.version < 30) mask |= reg::kXelpdpPmdemandScalersMask.mask();
  return mask;
}

}  // namespace

const char* pm_demand_status_name(PmDemandStatus status) {
  switch (status) {
    case PmDemandStatus::Ok: return "ok";
    case PmDemandStatus::NotSupported: return "no PM demand below display version 14";
    case PmDemandStatus::Busy: return "previous PM demand request still in flight";
    case PmDemandStatus::NoResponse: return "punit did not answer the PM demand request";
    case PmDemandStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

PmDemandState pm_demand_max(const PmDemandState& a, const PmDemandState& b) {
  PmDemandState m;
  m.qclk_gv_bw_mbs = max_of(a.qclk_gv_bw_mbs, b.qclk_gv_bw_mbs);
  m.voltage_index = max_of(a.voltage_index, b.voltage_index);
  m.qclk_gv_index = max_of(a.qclk_gv_index, b.qclk_gv_index);
  m.active_pipes = max_of(a.active_pipes, b.active_pipes);
  m.active_dbufs = max_of(a.active_dbufs, b.active_dbufs);
  m.active_phys = max_of(a.active_phys, b.active_phys);
  m.cdclk_mhz = max_of(a.cdclk_mhz, b.cdclk_mhz);
  m.ddiclk_mhz = max_of(a.ddiclk_mhz, b.ddiclk_mhz);
  m.scalers = max_of(a.scalers, b.scalers);
  m.plls = max_of(a.plls, b.plls);
  return m;
}

void pm_demand_encode(const DisplayInfo& info, const PmDemandState& s, uint32_t* request0, uint32_t* request1) {
  const uint32_t pipe_cap = info.version >= 30 ? 15u : 3u;
  const uint32_t phys = min_of<uint32_t>(s.active_phys, 7u);
  uint32_t r0 = reg::kXelpdpPmdemandQclkGvBwMask.place(s.qclk_gv_bw_mbs) | reg::kXelpdpPmdemandVoltageIndexMask.place(s.voltage_index) |
                reg::kXelpdpPmdemandQclkGvIndexMask.place(s.qclk_gv_index) | reg::kXelpdpPmdemandPhysMask.place(phys);
  if (info.version >= 30) {
    r0 |= reg::kXe3PmdemandPipesMask.place(min_of<uint32_t>(s.active_pipes, pipe_cap));
  } else {
    r0 |= reg::kXelpdpPmdemandPipesMask.place(min_of<uint32_t>(s.active_pipes, 3u)) |
          reg::kXelpdpPmdemandDbufsMask.place(min_of<uint32_t>(s.active_dbufs, 3u));
  }
  uint32_t r1 = reg::kXelpdpPmdemandCdclkFreqMask.place(min_of<uint32_t>(s.cdclk_mhz, 0x7FFu)) |
                reg::kXelpdpPmdemandDdiclkFreqMask.place(min_of<uint32_t>(s.ddiclk_mhz, 0x7FFu)) |
                reg::kXelpdpPmdemandPllsMask.place(min_of<uint32_t>(phys + 1u, 7u));
  if (info.version < 30) r1 |= reg::kXelpdpPmdemandScalersMask.place(s.scalers);
  *request0 = r0;
  *request1 = r1;
}

PmDemandState pm_demand_decode(const DisplayInfo& info, uint32_t r0, uint32_t r1) {
  PmDemandState s;
  s.qclk_gv_bw_mbs = uint16_t(reg::kXelpdpPmdemandQclkGvBwMask.take(r0));
  s.voltage_index = uint8_t(reg::kXelpdpPmdemandVoltageIndexMask.take(r0));
  s.qclk_gv_index = uint8_t(reg::kXelpdpPmdemandQclkGvIndexMask.take(r0));
  s.active_phys = uint8_t(reg::kXelpdpPmdemandPhysMask.take(r0));
  if (info.version >= 30) {
    s.active_pipes = uint8_t(reg::kXe3PmdemandPipesMask.take(r0));
    s.active_dbufs = 0;
    s.scalers = 0;
  } else {
    s.active_pipes = uint8_t(reg::kXelpdpPmdemandPipesMask.take(r0));
    s.active_dbufs = uint8_t(reg::kXelpdpPmdemandDbufsMask.take(r0));
    s.scalers = uint8_t(reg::kXelpdpPmdemandScalersMask.take(r1));
  }
  s.cdclk_mhz = uint16_t(reg::kXelpdpPmdemandCdclkFreqMask.take(r1));
  s.ddiclk_mhz = uint16_t(reg::kXelpdpPmdemandDdiclkFreqMask.take(r1));
  s.plls = uint8_t(reg::kXelpdpPmdemandPllsMask.take(r1));
  return s;
}

PmDemandStatus IntelDisplaySklPmDemand::wait_idle() {
  uint32_t last = 0;
  if (!r_.poll32(kRequest1, kRequestEnable, 0, time_, kTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? PmDemandStatus::DeviceNotAnswering : PmDemandStatus::Busy;
  }
  if (!r_.poll32(kDcprStatus1, kInFlight, 0, time_, kTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? PmDemandStatus::DeviceNotAnswering : PmDemandStatus::Busy;
  }
  return PmDemandStatus::Ok;
}

PmDemandState IntelDisplaySklPmDemand::hardware_state() {
  return pm_demand_decode(info_, r_.read32(kRequest0), r_.read32(kRequest1));
}

PmDemandStatus IntelDisplaySklPmDemand::program(const PmDemandState& state) {
  if (!supported()) [[unlikely]] return PmDemandStatus::NotSupported;
  const PmDemandStatus idle = wait_idle();
  if (idle != PmDemandStatus::Ok) [[unlikely]] return idle;
  uint32_t want0 = 0, want1 = 0;
  pm_demand_encode(info_, state, &want0, &want1);
  const uint32_t mask0 = request0_mask(info_), mask1 = request1_mask(info_);
  const uint32_t have0 = r_.read32(kRequest0), have1 = r_.read32(kRequest1);
  if ((have0 & mask0) != want0) r_.write32(kRequest0, (have0 & ~mask0) | want0);
  if ((have1 & mask1) != want1) r_.write32(kRequest1, (have1 & ~(mask1 | kRequestEnable)) | want1);
  r_.set_bits32(kRequest1, kRequestEnable);
  uint32_t last = 0;
  if (!r_.poll32(kRequest1, kRequestEnable, 0, time_, kTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? PmDemandStatus::DeviceNotAnswering : PmDemandStatus::NoResponse;
  }
  return PmDemandStatus::Ok;
}

PmDemandStatus IntelDisplaySklPmDemand::init(uint8_t dbuf_slices) {
  if (!supported()) [[unlikely]] return PmDemandStatus::NotSupported;
  // Wa_14016740474: display 14.00, steppings A0 up to (not including) C0.
  if (info_.version == 14 && info_.release == 0 && info_.stepping.known() && info_.stepping.code() < step('C', 0).code()) {
    r_.set_bits32(kChickenDcpr3, kRspTimeoutDisable);
  }
  if (info_.version >= 30) return PmDemandStatus::Ok;   // no DBUF field from version 30 on: nothing to publish
  const PmDemandStatus idle = wait_idle();
  if (idle != PmDemandStatus::Ok) [[unlikely]] return idle;
  const uint32_t dbufs = min_of<uint32_t>(uint32_t(__builtin_popcount(dbuf_slices)), 3u);
  r_.update32(kRequest0, reg::kXelpdpPmdemandDbufsMask.mask(), reg::kXelpdpPmdemandDbufsMask.place(dbufs));
  r_.set_bits32(kRequest1, kRequestEnable);
  uint32_t last = 0;
  if (!r_.poll32(kRequest1, kRequestEnable, 0, time_, kTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? PmDemandStatus::DeviceNotAnswering : PmDemandStatus::NoResponse;
  }
  return PmDemandStatus::Ok;
}

PmDemandStatus IntelDisplaySklPmDemand::pre_update(const PmDemandState& old_state, const PmDemandState& new_state, bool serialized) {
  if (!supported()) [[unlikely]] return PmDemandStatus::NotSupported;
  PmDemandState want = pm_demand_max(old_state, new_state);
  if (!serialized) want = pm_demand_max(want, hardware_state());
  return program(want);
}

PmDemandStatus IntelDisplaySklPmDemand::post_update(const PmDemandState& new_state, bool serialized) {
  if (!supported()) [[unlikely]] return PmDemandStatus::NotSupported;
  return program(serialized ? new_state : pm_demand_max(new_state, hardware_state()));
}

}  // namespace hardware::intel_display_skl
