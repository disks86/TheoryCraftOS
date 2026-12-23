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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"

namespace hardware::amd_video {

const char* engine_status_name(EngineStatus status) {
  switch (status) {
    case EngineStatus::Ok: return "ok";
    case EngineStatus::BadConfig: return "bad configuration";
    case EngineStatus::RegisterFault: return "register outside the space";
    case EngineStatus::FirmwareTimeout: return "firmware validation timed out";
    case EngineStatus::FirmwareRejected: return "firmware rejected";
    case EngineStatus::BootTimeout: return "firmware did not start";
    case EngineStatus::Busy: return "engine busy";
    case EngineStatus::Unsupported: return "not in the hardware document";
    case EngineStatus::PowerTimeout: return "power state not reached";
    case EngineStatus::LoadFailed: return "PSP load refused";
  }
  return "unknown";
}

bool AmdVideoRegisters::byte_offset(reg::Reg r, uint64_t* out) const {
  if (r.indirect) [[unlikely]] return false;   // the context space goes through AmdVideoPlatform
  uint64_t dword = r.dword;
  if (bases_.size() != 0) {
    if (r.segment >= bases_.size()) [[unlikely]] return false;
    dword += bases_[r.segment];
  } else if (r.segment != 0) [[unlikely]] {
    return false;
  }
  const uint64_t bytes = dword * 4;
  if (bytes > space_.length() || space_.length() - bytes < 4) [[unlikely]] return false;
  *out = bytes;
  return true;
}

bool AmdVideoRegisters::displaced(reg::Reg r, int32_t delta, reg::Reg* out) const {
  if (r.indirect) [[unlikely]] return false;
  int64_t absolute = int64_t{r.dword} + delta;
  if (bases_.size() == 0) {
    if (r.segment != 0 || absolute < 0 || absolute > int64_t{UINT32_MAX}) [[unlikely]] return false;
    *out = reg::Reg{static_cast<uint32_t>(absolute), 0, false};
    return true;
  }
  if (r.segment >= bases_.size()) [[unlikely]] return false;
  absolute += bases_[r.segment];
  if (absolute < 0) [[unlikely]] return false;
  // Any segment whose base lies at or below the result addresses the same dword; the register's own segment is preferred.
  uint64_t segment = r.segment;
  if (int64_t{bases_[segment]} > absolute) {
    bool found = false;
    for (uint64_t s = 0; s < bases_.size(); ++s) {
      if (int64_t{bases_[s]} <= absolute && (!found || bases_[s] > bases_[segment])) segment = s, found = true;
    }
    if (!found) [[unlikely]] return false;
  }
  const int64_t dword = absolute - bases_[segment];
  if (dword > int64_t{UINT32_MAX} || segment > 0xFF) [[unlikely]] return false;
  *out = reg::Reg{static_cast<uint32_t>(dword), static_cast<uint8_t>(segment), false};
  return true;
}

uint32_t AmdVideoRegisters::read(reg::Reg r) {
  uint64_t offset = 0;
  if (!byte_offset(r, &offset)) [[unlikely]] {
    fault_ = true;
    return 0xFFFFFFFFu;
  }
  return space_.read32(offset);
}

void AmdVideoRegisters::write(reg::Reg r, uint32_t value) {
  uint64_t offset = 0;
  if (!byte_offset(r, &offset)) [[unlikely]] {
    fault_ = true;
    return;
  }
  space_.write32(offset, value);
}

uint32_t AmdVideoRegisters::update(reg::Reg r, uint32_t mask, uint32_t value) {
  uint64_t offset = 0;
  if (!byte_offset(r, &offset)) [[unlikely]] {
    fault_ = true;
    return 0xFFFFFFFFu;
  }
  return space_.update32(offset, mask, value);
}

bool wait_equal(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t want, uint32_t reads,
                uint32_t interval_us) {
  for (uint32_t i = 0; i < reads; ++i) {
    const uint32_t value = regs.read(r);
    if (regs.fault()) [[unlikely]] return false;   // all-ones from a register that is not there is not an answer
    if (value != 0xFFFFFFFFu && (value & mask) == want) return true;
    if (i + 1 < reads) time.delay_us(interval_us);
  }
  return false;
}

bool wait_any(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t reads, uint32_t interval_us) {
  for (uint32_t i = 0; i < reads; ++i) {
    const uint32_t value = regs.read(r);
    if (regs.fault()) [[unlikely]] return false;
    if (value != 0xFFFFFFFFu && (value & mask) != 0) return true;
    if (i + 1 < reads) time.delay_us(interval_us);
  }
  return false;
}

bool ring_order(uint32_t ring_bytes, uint32_t* order) {
  if (ring_bytes < 256 || ring_bytes > (1u << 23) || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return false;
  *order = static_cast<uint32_t>(__builtin_ctz(ring_bytes));
  return true;
}

}  // namespace hardware::amd_video
