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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPcode.hpp"

namespace hardware::intel_xelp {

using intel_mem::IntelMemPcode;
using intel_mem::PcodeStatus;

PcodeStatus XeLpPcode::request(uint32_t command, uint32_t request, uint32_t reply_mask, uint32_t reply, uint64_t timeout_us, uint32_t* last) {
  const uint64_t start = time_.now_us();
  for (;;) {
    uint32_t data0 = request;
    const PcodeStatus st = pcode_.read(command, &data0);
    if (st != PcodeStatus::Ok) [[unlikely]] return st;
    if (last) *last = data0;
    if ((data0 & reply_mask) == reply) return PcodeStatus::Ok;
    if (time_.now_us() - start >= timeout_us) return PcodeStatus::Timeout;
    time_.delay_us(kRequestPollUs);
  }
}

XeLpPcode::Pass XeLpPcode::init_pass(uint64_t timeout_us) {
  // 1. The mailbox free (bit 31 clear).
  const uint32_t first = bar0_.read32(IntelMemPcode::kMailbox);
  if (first == 0xFFFFFFFFu) [[unlikely]] return Pass::Dead;
  uint32_t value = first;
  if (!bar0_.poll32(IntelMemPcode::kMailbox, IntelMemPcode::kReady, 0, time_, timeout_us, kFreePollUs, &value)) [[unlikely]] {
    if (value == 0xFFFFFFFFu) return Pass::Dead;
    report_.mailbox_free_failed = true;
    report_.status = PcodeStatus::Busy;
    return Pass::Failed;
  }
  // 2. The status command until DATA0 bit 0 (initialisation complete).
  const PcodeStatus st = request(IntelMemPcode::command(kStatusCommand), 0, kInitComplete, kInitComplete, timeout_us);
  if (st == PcodeStatus::Dead) [[unlikely]] return Pass::Dead;
  if (st != PcodeStatus::Ok) [[unlikely]] {
    report_.status = st;
    return Pass::Failed;
  }
  return Pass::Ok;
}

XeLpPcode::InitResult XeLpPcode::wait_dg1_init() {
  report_ = InitReport{};
  Pass pass = init_pass(kInitTimeoutUs);
  if (pass == Pass::Ok) return InitResult::Ready;
  if (pass == Pass::Dead) [[unlikely]] return InitResult::Dead;
  // The notice of 6.4 is the caller's (report().first_pass_failed); then both steps again with the long limit.
  report_.first_pass_failed = true;
  report_.mailbox_free_failed = false;
  report_.status = PcodeStatus::Ok;
  pass = init_pass(kRetryTimeoutUs);
  if (pass == Pass::Ok) return InitResult::ReadyAfterRetry;
  if (pass == Pass::Dead) [[unlikely]] return InitResult::Dead;
  return InitResult::Defer;
}

}  // namespace hardware::intel_xelp
