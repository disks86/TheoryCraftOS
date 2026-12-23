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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;
using intel_mem::PcodeStatus;

IntelGen7Power::IntelGen7Power(const Gen7Variant& variant, IIntelGen7Mmio& mmio, driver::ITimeSource& time, IntelGen7Rc6& rc6,
                               IntelGen7Rps& rps, IntelGen7Pcode* pcode, intel_mem::IIntelMemSideband* sideband,
                               IIntelGen7RpsEvents* events, const Gen7PowerConfig& config)
    : variant_(variant), mmio_(mmio), time_(time), rc6_(rc6), rps_(rps), pcode_(pcode), sideband_(sideband), events_(events),
      config_(config) {}

MemStatus IntelGen7Power::read_clocks() {
  if (sideband_ == nullptr) [[unlikely]] return MemStatus::NotReady;
  MemStatus s = MemStatus::Busy;
  for (uint32_t attempt = 0; attempt < kClockAttempts; ++attempt) {
    if (attempt != 0) time_.delay_us(kClockRetryUs);
    s = byt_read_clocks(*sideband_, &clocks_);
    if (s != MemStatus::Busy) break;
  }
  return s;
}

void IntelGen7Power::program_ring_table() {
  ring_entries_ = 0;
  if (variant_.byt() || pcode_ == nullptr) {
    ring_status_ = PcodeStatus::Unsupported;
    return;
  }
  if (variant_.ivb() && config_.cpu_max_mhz == 0) [[unlikely]] {
    ring_status_ = PcodeStatus::IllegalData;   // the IA column cannot be computed
    return;
  }
  uint32_t dclk = 0;
  if (!mmio_.read32(reg::kDclk, &dclk) || dclk == 0xFFFFFFFFu) [[unlikely]] {
    ring_status_ = PcodeStatus::IllegalData;
    return;
  }
  const Gen7RpsLimits limits = rps_.limits();
  ring_status_ = pcode_->program_ring_table(limits.rpn, limits.max, dclk, config_.cpu_max_mhz, &ring_entries_);
}

MemStatus IntelGen7Power::power_up() {
  up_ = false;
  if (variant_.byt()) {
    const MemStatus s = read_clocks();
    if (s != MemStatus::Ok) [[unlikely]] return s;
    rc6_.set_cz_khz(clocks_.cz_khz);
  }
  MemStatus s = rc6_.enable();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = rps_.read_limits(variant_.byt() ? &clocks_ : nullptr);
  if (s == MemStatus::Ok) s = rps_.enable();
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)rc6_.disable();
    return s;
  }
  program_ring_table();
  if (events_ != nullptr) events_->set_rps_events(rps_.events());
  up_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Power::power_down() {
  up_ = false;
  if (events_ != nullptr) events_->set_rps_events(0);
  const MemStatus rps = rps_.disable();
  const MemStatus rc6 = rc6_.disable();
  return rps != MemStatus::Ok ? rps : rc6;
}

MemStatus IntelGen7Power::park() {
  if (!up_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = rps_.park();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return rc6_.park();
}

MemStatus IntelGen7Power::unpark() {
  if (!up_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = rc6_.unpark();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return rps_.unpark();
}

}  // namespace hardware::intel_gen7
