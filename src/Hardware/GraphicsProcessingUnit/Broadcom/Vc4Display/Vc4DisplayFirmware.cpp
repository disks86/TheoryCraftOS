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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"

namespace hardware::vc4_display {

namespace {
constexpr uint64_t kPollIntervalUs = 10;
constexpr uint32_t kHdmi2MinCoreHz = 550000000;
constexpr uint32_t kWide4kMinCoreHz = 600000000;
}  // namespace

bool DmaMessageMemory::allocate(allocators::IAllocator& allocator, const ChipInfo& chip) {
  release();
  constexpr uint64_t bytes = uint64_t{kWords} * 4;
  if (!buffer_.allocate(allocator, bytes, kAlignment, driver::DmaZone::Below4G)) [[unlikely]] return false;
  // RAM is mapped 1:1: the buffer's bus() is its physical address; the firmware sees it through the chip's window.
  const Optional<uint64_t> bus = hvs_bus_address(chip, buffer_.bus(), buffer_.size());
  ArrayView<uint32_t> words;
  if (!bus || *bus > UINT32_MAX - (buffer_.size() - 1) || (*bus % kAlignment) != 0 ||
      !buffer_.view().first(bytes).try_cast<uint32_t>(&words)) [[unlikely]] {
    buffer_.release();
    return false;
  }
  words_ = words;
  bus_ = static_cast<uint32_t>(*bus);
  return true;
}

void DmaMessageMemory::release() {
  words_ = ArrayView<uint32_t>();
  bus_ = 0;
  buffer_.release();
}

bool RegisterMailboxPort::send(uint32_t channel, uint32_t value) {
  if ((value & 0xf) != 0 || channel > 0xf) [[unlikely]] return false;
  if (!regs_.poll32(kWriteStatus, kFull, 0, time_, timeout_us_, kPollIntervalUs)) [[unlikely]] return false;
  regs_.write32(kWrite, value | channel);
  return true;
}

bool RegisterMailboxPort::receive(uint32_t channel, uint32_t* value) {
  const uint64_t start = time_.now_us();
  for (;;) {
    const uint64_t spent = time_.now_us() - start;
    if (spent > timeout_us_) [[unlikely]] return false;
    if (!regs_.poll32(kReadStatus, kEmpty, 0, time_, timeout_us_ - spent, kPollIntervalUs)) [[unlikely]] return false;
    const uint32_t word = regs_.read32(kRead);
    if ((word & 0xf) == channel) {
      *value = word & ~0xfu;
      return true;
    }
    // A reply for another channel: not ours. Keep reading, but let time pass so that a mailbox that only ever answers other channels still times out.
    time_.delay_us(kPollIntervalUs);
  }
}

bool notify_display_done(VcMailbox& mailbox) { return mailbox.call(kTagNotifyDisplayDone, ArrayView<const uint32_t>(), ArrayView<uint32_t>()); }

Optional<uint32_t> max_core_clock(VcMailbox& mailbox) {
  const uint32_t request[1] = {vc_clock::kCore};
  uint32_t response[2] = {};
  uint32_t words = 0;
  if (!mailbox.call(vc_tag::kGetMaxClockRate, request, response, &words)) [[unlikely]] return {};
  if (words < 2 || response[0] != vc_clock::kCore) [[unlikely]] return {};
  return response[1];
}

CoreClockLimits core_clock_limits(uint32_t max_core_hz) { return {max_core_hz >= kHdmi2MinCoreHz, max_core_hz >= kWide4kMinCoreHz}; }

bool FirmwarePowerDomains::detect() {
  const uint32_t request[2] = {kProbeDomain, kProbeState};
  uint32_t response[2] = {};
  uint32_t words = 0;
  available_ = mailbox_.call(kTagGetDomainState, request, response, &words) && words >= 2 && response[1] != kProbeState;
  return available_;
}

bool FirmwarePowerDomains::set(PowerDomain domain, bool on) {
  if (!available_) [[unlikely]] return false;
  const uint32_t state = on ? 1 : 0;
  const uint32_t request[2] = {firmware_domain(domain), state};
  uint32_t response[2] = {};
  uint32_t words = 0;
  if (!mailbox_.call(kTagSetDomainState, request, response, &words)) [[unlikely]] return false;
  if (words >= 2 && (response[0] != firmware_domain(domain) || response[1] != state)) [[unlikely]] return false;
  return true;
}

}  // namespace hardware::vc4_display
