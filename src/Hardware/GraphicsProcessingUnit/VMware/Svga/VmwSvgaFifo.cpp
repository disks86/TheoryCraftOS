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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t offset_of(uint32_t fifo_register) { return fifo_register * 4; }
}  // namespace

const char* fifo_setup_status_name(FifoSetupStatus status) {
  switch (status) {
    case FifoSetupStatus::Ok: return "ok";
    case FifoSetupStatus::NoMemory: return "no FIFO memory";
    case FifoSetupStatus::TooSmall: return "FIFO too small";
    case FifoSetupStatus::ReadBackWrong: return "FIFO registers read back wrong";
  }
  return "unknown";
}

const char* fifo_status_name(FifoStatus status) {
  switch (status) {
    case FifoStatus::Ok: return "ok";
    case FifoStatus::NotConfigured: return "FIFO not configured";
    case FifoStatus::BadSize: return "bad command size";
    case FifoStatus::TooLarge: return "command larger than the FIFO";
    case FifoStatus::LockedUp: return "FIFO full: device locked up";
    case FifoStatus::Corrupt: return "FIFO pointers corrupt";
  }
  return "unknown";
}

FifoSetupStatus VmwSvgaFifo::configure(const VmwSvgaDeviceInfo& info, bool announce_3d) {
  kernel::ScopedMutex guard(mutex_);
  configured_ = false;
  const uint32_t size = info.fifo_bytes;
  if (info.personality != Personality::Svga2 || size == 0 || (size & 3) != 0 || size > memory_.length()) [[unlikely]]
    return FifoSetupStatus::NoMemory;
  uint32_t min = 16;
  const bool extended = info.has(reg::kCapExtendedFifo);
  if (extended) {
    const uint32_t registers = registers_.read(reg::kRegMemRegs);
    if (registers > size / 4) [[unlikely]] return FifoSetupStatus::TooSmall;   // (more register words than FIFO memory: also keeps 4 * n from wrapping)
    min = registers * 4;
  }
  if (min < kMinimumMin) min = kMinimumMin;
  if (min >= size || size - min < kMinimumRingBytes) [[unlikely]] return FifoSetupStatus::TooSmall;

  memory_.store(offset_of(reg::kFifoMin), min);
  memory_.store(offset_of(reg::kFifoMax), size);
  memory_.barrier();   // (a write barrier is asked for; the full one is at least that)
  memory_.store(offset_of(reg::kFifoNextCmd), min);
  memory_.store(offset_of(reg::kFifoStop), min);
  if (offset_of(reg::kFifoBusy) < min) memory_.store(offset_of(reg::kFifoBusy), 0);
  if (announce_3d && extended && min > offset_of(reg::kFifoGuest3dHwversion))
    memory_.store(offset_of(reg::kFifoGuest3dHwversion), reg::kHwversionCurrent);
  memory_.barrier();
  registers_.write(reg::kRegConfigDone, 1);

  const uint32_t read_max = memory_.load(offset_of(reg::kFifoMax)), read_min = memory_.load(offset_of(reg::kFifoMin));
  const uint32_t capabilities = extended ? memory_.load(offset_of(reg::kFifoCapabilities)) : 0;
  if (read_min >= read_max) [[unlikely]] {
    registers_.write(reg::kRegConfigDone, 0);   // stop the device reading a ring that does not exist
    return FifoSetupStatus::TooSmall;
  }
  if ((read_min & 3) != 0 || (read_max & 3) != 0 || read_max > memory_.length() || read_min < offset_of(4)) [[unlikely]] {
    registers_.write(reg::kRegConfigDone, 0);
    return FifoSetupStatus::ReadBackWrong;
  }
  min_ = read_min;
  max_ = read_max;
  capabilities_ = capabilities;
  configured_ = true;
  return FifoSetupStatus::Ok;
}

void VmwSvgaFifo::unconfigure() {
  kernel::ScopedMutex guard(mutex_);
  configured_ = false;
}

uint32_t VmwSvgaFifo::hardware_version() {
  if (has(reg::kFifoCap3dHwversionRevised) && has_register(reg::kFifo3dHwversionRevised))
    return memory_.load(offset_of(reg::kFifo3dHwversionRevised));
  if (has_register(reg::kFifo3dHwversion)) return memory_.load(offset_of(reg::kFifo3dHwversion));
  return 0;
}

uint32_t VmwSvgaFifo::fence() { return has_register(reg::kFifoFence) ? memory_.load(offset_of(reg::kFifoFence)) : 0; }

bool VmwSvgaFifo::store_fence(uint32_t value) {
  if (!has_register(reg::kFifoFence)) [[unlikely]] return false;
  memory_.store(offset_of(reg::kFifoFence), value);
  return true;
}

bool VmwSvgaFifo::store_fence_goal(uint32_t value) {
  if (!has_register(reg::kFifoFenceGoal)) [[unlikely]] return false;
  memory_.store(offset_of(reg::kFifoFenceGoal), value);
  memory_.barrier();
  return true;
}

bool VmwSvgaFifo::set_cursor(uint32_t on, uint32_t x, uint32_t y) {
  if (!has(reg::kFifoCapCursorBypass3) || !has_register(reg::kFifoCursorCount)) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);   // the device reads the four words as a group
  memory_.store(offset_of(reg::kFifoCursorOn), on);
  memory_.store(offset_of(reg::kFifoCursorX), x);
  memory_.store(offset_of(reg::kFifoCursorY), y);
  memory_.barrier();
  memory_.store(offset_of(reg::kFifoCursorCount), memory_.load(offset_of(reg::kFifoCursorCount)) + 1);
  memory_.barrier();
  return true;
}

bool VmwSvgaFifo::store_pitchlock(uint32_t pitch) {
  if (!has(reg::kFifoCapPitchlock) || !has_register(reg::kFifoPitchlock)) [[unlikely]] return false;
  memory_.store(offset_of(reg::kFifoPitchlock), pitch);
  memory_.barrier();
  return true;
}

// Svga.md 10.2 "Reserving", step 2. Only meaningful for bytes < max - min.
VmwSvgaFifo::Fit VmwSvgaFifo::fits(uint32_t next, uint32_t stop, uint32_t bytes) const {
  const uint64_t end = uint64_t{next} + bytes;
  if (next >= stop) {
    if (end < max_ || (end == max_ && stop > min_)) return Fit::InPlace;
    const uint64_t free_bytes = uint64_t{max_ - next} + (stop - min_);
    if (free_bytes <= bytes) return Fit::Full;
    return Fit::TwoPieces;
  }
  return end < stop ? Fit::InPlace : Fit::Full;
}

void VmwSvgaFifo::ping_locked(uint32_t reason) {
  if (has_register(reg::kFifoBusy)) {
    if (memory_.compare_exchange(offset_of(reg::kFifoBusy), 0, 1) != 0) return;   // the device is awake and will see the new commands
  }
  registers_.write(reg::kRegSync, reason);
}

void VmwSvgaFifo::ping(uint32_t reason) {
  kernel::ScopedMutex guard(mutex_);
  if (!configured_) [[unlikely]] return;
  ping_locked(reason);
}

// Svga.md 10.2 "Committing".
void VmwSvgaFifo::publish(uint32_t next, ConstByteView command, bool in_place) {
  const uint32_t bytes = static_cast<uint32_t>(command.size());
  const uint32_t new_next = advance(next, bytes);
  ByteReader words(command);
  if (has(reg::kFifoCapReserve)) {
    memory_.store(offset_of(reg::kFifoReserved), bytes);
    memory_.barrier();
    uint32_t at = next;
    while (!words.at_end()) {
      memory_.store(at, words.le32());
      at = advance(at, 4);
    }
    memory_.barrier();
    memory_.store(offset_of(reg::kFifoNextCmd), new_next);
    memory_.store(offset_of(reg::kFifoReserved), 0);
    memory_.barrier();
    return;
  }
  if (in_place && bytes == 4) {   // the one dword the device keeps at NEXT_CMD without RESERVE
    memory_.store(next, words.le32());
    memory_.barrier();
    memory_.store(offset_of(reg::kFifoNextCmd), new_next);
    memory_.barrier();
    return;
  }
  uint32_t at = next;   // dword by dword: each one published as it is written
  while (!words.at_end()) {
    memory_.store(at, words.le32());
    at = advance(at, 4);
    memory_.barrier();
    memory_.store(offset_of(reg::kFifoNextCmd), at);
    memory_.barrier();
  }
  memory_.barrier();
  memory_.store(offset_of(reg::kFifoNextCmd), new_next);   // (step 2: the same value again)
}

FifoStatus VmwSvgaFifo::write(ConstByteView command) {
  kernel::ScopedMutex guard(mutex_);
  if (!configured_) [[unlikely]] return FifoStatus::NotConfigured;
  const uint64_t bytes = command.size();
  if (bytes == 0 || (bytes & 3) != 0) [[unlikely]] return FifoStatus::BadSize;
  if (bytes >= max_ - min_) [[unlikely]] return FifoStatus::TooLarge;
  const uint32_t size = static_cast<uint32_t>(bytes);

  const uint64_t start = time_.now_us();
  for (;;) {
    const uint32_t next = memory_.load(offset_of(reg::kFifoNextCmd));
    const uint32_t stop = memory_.load(offset_of(reg::kFifoStop));
    if (next < min_ || next >= max_ || stop < min_ || stop >= max_ || ((next | stop) & 3) != 0) [[unlikely]] return FifoStatus::Corrupt;
    const Fit fit = fits(next, stop, size);
    if (fit != Fit::Full) {
      publish(next, command, fit == Fit::InPlace);
      ping_locked(reg::kSyncGeneric);
      return FifoStatus::Ok;
    }
    // Full (step 4): wake the device, then wait for it to make room.
    ++full_waits_;
    ping_locked(reg::kSyncFifofull);
    const uint64_t waited = time_.now_us() - start;
    if (waited >= kLockupTimeoutUs) [[unlikely]] return FifoStatus::LockedUp;
    if (waiter_) {
      (void)waiter_->wait_for_fifo_progress(kLockupTimeoutUs - waited);
    } else {
      (void)registers_.read(reg::kRegBusy);   // the read lets the host process commands for a while (SDK)
      const uint32_t again = memory_.load(offset_of(reg::kFifoStop));
      if (again == stop) time_.delay_us(kPollTickUs);
    }
  }
}

}  // namespace hardware::vmw_svga
