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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t opcode_dword(DsbOpcode opcode, uint32_t low24) { return (uint32_t(opcode) << 24) | (low24 & 0xFFFFFFu); }
constexpr uint32_t kInterruptStatusBits = reg::kDsbGosubIntStatus.mask() | reg::kDsbAtsFaultIntStatus.mask() |
                                          reg::kDsbGttFaultIntStatus.mask() | reg::kDsbRsptimeoutIntStatus.mask() |
                                          reg::kDsbPollErrIntStatus.mask() | reg::kDsbProgIntStatus.mask();
constexpr uint32_t kInterruptEnableBits = reg::kDsbProgIntEn.mask() | reg::kDsbPollErrIntEn.mask() | reg::kDsbRsptimeoutIntEn.mask() |
                                          reg::kDsbGttFaultIntEn.mask() | reg::kDsbAtsFaultIntEn.mask();
}  // namespace

const char* dsb_error_name(DsbError error) {
  switch (error) {
    case DsbError::None: return "none";
    case DsbError::BadMemory: return "bad memory";
    case DsbError::Unsupported: return "unsupported";
    case DsbError::NoRoom: return "no room";
    case DsbError::BadRegister: return "bad register";
    case DsbError::BadArgument: return "bad argument";
    case DsbError::NotFinished: return "not finished";
  }
  return "?";
}

const char* dsb_status_name(DsbStatus status) {
  switch (status) {
    case DsbStatus::Ok: return "ok";
    case DsbStatus::Unsupported: return "unsupported";
    case DsbStatus::BadEngine: return "bad engine";
    case DsbStatus::NotFinished: return "not finished";
    case DsbStatus::Busy: return "busy";
    case DsbStatus::Timeout: return "time-out";
    case DsbStatus::PollError: return "poll error";
    case DsbStatus::ResponseTimeout: return "response time-out";
    case DsbStatus::GttFault: return "GTT fault";
    case DsbStatus::AtsFault: return "ATS fault";
    case DsbStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

DsbBuffer::DsbBuffer(const DisplayInfo& info, uint8_t pipe, uint8_t id, DsbMemory memory) : info_(info), pipe_(pipe), id_(id), memory_(memory) {
  if (!dsb_supported(info_) || !info_.has_pipe(pipe_) || id_ >= kDsbEnginesPerPipe) [[unlikely]] {
    error_ = DsbError::Unsupported;
  } else if (memory_.cpu.empty() || memory_.cpu.size() % kDsbAlignment != 0 || memory_.ggtt % kDsbAlignment != 0 ||
             memory_.cpu.size() > UINT32_MAX || memory_.ggtt > UINT64_MAX - memory_.cpu.size()) [[unlikely]] {
    error_ = DsbError::BadMemory;
  }
}

void DsbBuffer::reset() {
  position_ = 0;
  finished_ = false;
  if (error_ != DsbError::Unsupported && error_ != DsbError::BadMemory) error_ = DsbError::None;
}

bool DsbBuffer::can_emit(uint64_t bytes) {
  if (error_ != DsbError::None) [[unlikely]] return false;
  if (finished_) [[unlikely]] {
    fail(DsbError::BadArgument);
    return false;
  }
  if (bytes > memory_.cpu.size() - position_) [[unlikely]] {
    fail(DsbError::NoRoom);
    return false;
  }
  return true;
}

bool DsbBuffer::register_ok(uint32_t reg) {
  if (reg >= kDsbRegisterLimit || (reg & 3u) != 0) [[unlikely]] {
    fail(DsbError::BadRegister);
    return false;
  }
  return true;
}

void DsbBuffer::emit_raw(uint32_t dword) {
  // Little endian into the write-combined view (bounds-checked; room was checked by the caller).
  for (uint32_t i = 0; i < 4; ++i) memory_.cpu[position_ + i] = static_cast<uint8_t>(dword >> (8 * i));
  position_ += 4;
}

void DsbBuffer::emit(uint32_t dword0, uint32_t dword1) {
  if (!can_emit(kDsbInstructionBytes)) [[unlikely]] return;
  emit_raw(dword0);
  emit_raw(dword1);
}

void DsbBuffer::write_bytes(uint32_t reg, uint8_t byte_enables, uint32_t value) {
  if (!register_ok(reg)) [[unlikely]] return;
  if (byte_enables == 0 || byte_enables > 0xF) [[unlikely]] {
    fail(DsbError::BadArgument);
    return;
  }
  emit(value, opcode_dword(DsbOpcode::Write, (uint32_t{byte_enables} << 20) | reg));
}

void DsbBuffer::indexed_write(uint32_t reg, ArrayView<const uint32_t> values) {
  if (!register_ok(reg)) [[unlikely]] return;
  if (values.empty() || values.size() > UINT32_MAX / 4u) [[unlikely]] {
    fail(DsbError::BadArgument);
    return;
  }
  const uint64_t value_bytes = (values.size() * 4u + 7u) & ~uint64_t{7};   // padded to 8 bytes
  if (!can_emit(kDsbInstructionBytes + value_bytes)) [[unlikely]] return;
  emit_raw(static_cast<uint32_t>(values.size()));
  emit_raw(opcode_dword(DsbOpcode::IndexedWrite, reg));
  for (const uint32_t value : values) emit_raw(value);
  if (values.size() & 1u) emit_raw(0);
}

void DsbBuffer::wait_us(uint32_t us) {
  if (us == UINT32_MAX) [[unlikely]] {
    fail(DsbError::BadArgument);
    return;
  }
  emit(us + 1u, opcode_dword(DsbOpcode::WaitUsec, 0));
}

void DsbBuffer::wait_vblanks(uint32_t count) { emit(count, opcode_dword(DsbOpcode::WaitVblanks, 0)); }

void DsbBuffer::wait_window(DsbOpcode opcode, uint32_t lower, uint32_t upper) {
  if (lower >= (1u << 20) || upper >= (1u << 20) || lower > upper) [[unlikely]] {
    fail(DsbError::BadArgument);
    return;
  }
  const uint64_t window = uint64_t{lower} | (uint64_t{upper} << 20);   // bits [19:0] lower, [39:20] upper
  emit(static_cast<uint32_t>(window), opcode_dword(opcode, static_cast<uint32_t>(window >> 32)));
}

void DsbBuffer::interrupt() { emit(0, opcode_dword(DsbOpcode::Interrupt, 0)); }

void DsbBuffer::noops(uint32_t count) {
  if (!can_emit(uint64_t{count} * kDsbInstructionBytes)) [[unlikely]] return;
  for (uint32_t i = 0; i < count; ++i) emit(0, 0);
}

void DsbBuffer::poll(uint32_t reg, uint32_t mask, uint32_t value, uint8_t wait, uint8_t count) {
  if (!register_ok(reg)) [[unlikely]] return;
  if (!can_emit(8u * kDsbInstructionBytes)) [[unlikely]] return;   // two writes, 5 NOOPs, the poll
  write(reg::DsbPollmask(pipe_, id_), mask);
  write(reg::DsbPollfunc(pipe_, id_), reg::kDsbPollEnable.mask() | reg::DsbPollWait(wait) | reg::DsbPollCount(count));
  noops(5);
  emit(value, opcode_dword(DsbOpcode::Poll, reg));
}

void DsbBuffer::non_posted_begin() {
  if (!can_emit(5u * kDsbInstructionBytes)) [[unlikely]] return;
  write(reg::DsbCtrl(pipe_, id_), reg::kDsbEnable.mask() | reg::kDsbNonPosted.mask());
  noops(4);
}

void DsbBuffer::non_posted_end() { write(reg::DsbCtrl(pipe_, id_), reg::kDsbEnable.mask()); }

void DsbBuffer::gosub(const DsbBuffer& sub) {
  if (error_ != DsbError::None) [[unlikely]] return;
  if (info_.version < 30) [[unlikely]] {
    fail(DsbError::Unsupported);
    return;
  }
  if (&sub == this || sub.pipe_ != pipe_ || sub.id_ != id_ || !sub.ok()) [[unlikely]] {
    fail(DsbError::BadArgument);
    return;
  }
  if (!sub.finished_) [[unlikely]] {
    fail(DsbError::NotFinished);
    return;
  }
  const uint64_t head = sub.head() >> 6, tail = sub.tail() >> 6;
  if (head >= (1u << 26) || tail >= (1u << 26)) [[unlikely]] {   // 26-bit fields of 64-byte units
    fail(DsbError::BadArgument);
    return;
  }
  const uint32_t slot = (position_ % kDsbAlignment) / kDsbInstructionBytes;
  const uint32_t before = slot >= 6 ? 8 - slot : 0;                  // Wa_16024917128: not in slot 6 or 7
  const uint32_t at = (slot + before) % 8;
  const uint32_t after = 7 - at;                                       // the rest of the line
  if (!can_emit(uint64_t{before + 1 + after} * kDsbInstructionBytes)) [[unlikely]] return;
  noops(before);
  const uint64_t value = tail | (head << 26);
  emit(static_cast<uint32_t>(value), opcode_dword(DsbOpcode::Gosub, static_cast<uint32_t>(value >> 32) & 0xFFFFFu));
  noops(after);
}

bool DsbBuffer::finish() {
  if (error_ != DsbError::None) [[unlikely]] return false;
  if (finished_) return true;
  // The length is a multiple of 8 and the memory a multiple of 64, so the padding always fits.
  // An empty buffer becomes one line of NOOPs (the memory is at least one line).
  if (position_ == 0) emit_raw(0);
  while (position_ % kDsbAlignment != 0) emit_raw(0);
  finished_ = true;
  return true;
}

bool IntelDisplaySklDsbEngine::valid_engine() const { return dsb_supported(info_) && info_.has_pipe(pipe_) && id_ < kDsbEnginesPerPipe; }

bool IntelDisplaySklDsbEngine::busy() {
  if (!valid_engine()) [[unlikely]] return false;
  const uint32_t ctrl = r_.read32(reg::DsbCtrl(pipe_, id_));
  return ctrl != 0xFFFFFFFFu && (ctrl & reg::kDsbStatusBusy.mask()) != 0;
}

DsbStatus IntelDisplaySklDsbEngine::start(const DsbBuffer& buffer, const DsbStartOptions& options) {
  if (!dsb_supported(info_)) [[unlikely]] return DsbStatus::Unsupported;
  if (!valid_engine() || buffer.pipe() != pipe_ || buffer.id() != id_) [[unlikely]] return DsbStatus::BadEngine;
  if (!buffer.ok() || !buffer.finished()) [[unlikely]] return DsbStatus::NotFinished;
  const uint32_t ctrl = r_.read32(reg::DsbCtrl(pipe_, id_));
  if (ctrl == 0xFFFFFFFFu) [[unlikely]] return DsbStatus::DeviceNotAnswering;
  if (ctrl & reg::kDsbStatusBusy.mask()) [[unlikely]] return DsbStatus::Busy;

  r_.write32(reg::DsbCtrl(pipe_, id_), reg::kDsbEnable.mask() | (options.wait_for_vblank ? reg::kDsbWaitForVblank.mask() : 0u));
  uint32_t chicken = options.skip_waits ? reg::kDsbSkipWaitsEn.mask() : 0u;
  if (options.vrr_safe_window) {
    chicken |= reg::kDsbCtrlWaitSafeWindow.mask() | reg::kDsbCtrlNoWaitVblank.mask() | reg::kDsbInstWaitSafeWindow.mask() |
               reg::kDsbInstNoWaitVblank.mask();
  }
  r_.write32(reg::DsbChicken(pipe_, id_), chicken);
  r_.write32(reg::DsbInterrupt(pipe_, id_), kInterruptStatusBits | kInterruptEnableBits);   // old status cleared, enables set
  r_.write32(reg::DsbPmctrl(pipe_, id_), 0);
  r_.write32(reg::DsbHead(pipe_, id_), static_cast<uint32_t>(buffer.head()));
  r_.write32(reg::DsbTail(pipe_, id_), static_cast<uint32_t>(buffer.tail()));   // starts execution
  running_ = true;
  return DsbStatus::Ok;
}

DsbStatus IntelDisplaySklDsbEngine::status_of(uint32_t interrupt) {
  if (interrupt & reg::kDsbGttFaultIntStatus.mask()) return DsbStatus::GttFault;
  if (interrupt & reg::kDsbAtsFaultIntStatus.mask()) return DsbStatus::AtsFault;
  if (interrupt & reg::kDsbRsptimeoutIntStatus.mask()) return DsbStatus::ResponseTimeout;
  if (interrupt & reg::kDsbPollErrIntStatus.mask()) return DsbStatus::PollError;
  return DsbStatus::Ok;
}

DsbStatus IntelDisplaySklDsbEngine::wait() {
  if (!valid_engine()) [[unlikely]] return DsbStatus::BadEngine;
  if (!running_) return DsbStatus::Ok;
  running_ = false;
  uint32_t last = 0;
  const bool idle = r_.poll32(reg::DsbCtrl(pipe_, id_), reg::kDsbStatusBusy.mask(), 0, time_, kWaitTimeoutUs, kPollIntervalUs, &last);
  if (last == 0xFFFFFFFFu) [[unlikely]] return DsbStatus::DeviceNotAnswering;
  if (!idle) [[unlikely]] r_.write32(reg::DsbCtrl(pipe_, id_), reg::kDsbEnable.mask() | reg::kDsbHalt.mask());
  const uint32_t interrupt = r_.read32(reg::DsbInterrupt(pipe_, id_));
  r_.write32(reg::DsbCtrl(pipe_, id_), 0);
  r_.write32(reg::DsbInterrupt(pipe_, id_), kInterruptStatusBits);
  if (!idle) [[unlikely]] return DsbStatus::Timeout;
  return status_of(interrupt);
}

DsbStatus IntelDisplaySklDsbEngine::run(const DsbBuffer& buffer, const DsbStartOptions& options) {
  const DsbStatus started = start(buffer, options);
  if (started != DsbStatus::Ok) [[unlikely]] return started;
  return wait();
}

DsbStatus IntelDisplaySklDsbEngine::take_interrupt(bool* programming_done) {
  if (programming_done) *programming_done = false;
  if (!valid_engine()) [[unlikely]] return DsbStatus::BadEngine;
  const uint32_t interrupt = r_.read32(reg::DsbInterrupt(pipe_, id_));
  if (interrupt == 0xFFFFFFFFu) [[unlikely]] return DsbStatus::DeviceNotAnswering;
  const uint32_t status = interrupt & kInterruptStatusBits;
  if (status) r_.write32(reg::DsbInterrupt(pipe_, id_), (interrupt & kInterruptEnableBits) | status);   // clear, keep the enables
  if (programming_done) *programming_done = (status & reg::kDsbProgIntStatus.mask()) != 0;
  return status_of(status);
}

}  // namespace hardware::intel_display_skl
