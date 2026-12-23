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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayWriteback.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

constexpr uint32_t fourcc(char a, char b, char c, char d) {
  return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}

// Indexed by WritebackFormat. DRM fourcc codes from the public format definitions; FORMAT codes from 13.4 and Vc4Display.Downstream.md section 1.
constexpr WritebackFormatInfo kFormats[kWritebackFormatCount] = {
    {fourcc('R', 'G', '2', '4'), reg::kTxpFormatRgb888, 3, false},
    {fourcc('B', 'G', '2', '4'), reg::kTxpFormatBgr888, 3, false},
    {fourcc('X', 'R', '2', '4'), reg::kTxpFormatArgb8888, 4, false},
    {fourcc('A', 'R', '2', '4'), reg::kTxpFormatArgb8888, 4, true},
    {fourcc('X', 'B', '2', '4'), reg::kTxpFormatAbgr8888, 4, false},
    {fourcc('A', 'B', '2', '4'), reg::kTxpFormatAbgr8888, 4, true},
    {fourcc('R', 'X', '2', '4'), reg::kTxpFormatRgba8888, 4, false},
    {fourcc('R', 'A', '2', '4'), reg::kTxpFormatRgba8888, 4, true},
    {fourcc('B', 'X', '2', '4'), reg::kTxpFormatBgra8888, 4, false},
    {fourcc('B', 'A', '2', '4'), reg::kTxpFormatBgra8888, 4, true},
    {fourcc('R', 'G', '1', '6'), reg::kTxpFormatRgb565, 2, false},
    {fourcc('B', 'G', '1', '6'), reg::kTxpFormatBgr565, 2, false},
    {fourcc('A', 'R', '1', '2'), reg::kTxpFormatArgb4444, 2, true},
    {fourcc('A', 'B', '1', '2'), reg::kTxpFormatAbgr4444, 2, true},
    {fourcc('R', 'A', '1', '2'), reg::kTxpFormatRgba4444, 2, true},
    {fourcc('B', 'A', '1', '2'), reg::kTxpFormatBgra4444, 2, true},
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == kWritebackFormatCount);

// TXP_DIM value of one size: a zero size is written as 1 (13.4), and MOP/MOPLET take size - 1. Empty if it does not fit the field.
Optional<uint32_t> dim_value(const WritebackInfo& info, uint32_t size) {
  uint32_t value = size == 0 ? 1 : size;
  if (info.minus_one_size) value -= 1;
  const uint32_t limit = info.dim_field_bits >= 16 ? 0xffffu : (uint32_t{1} << info.dim_field_bits) - 1;
  if (value > limit) [[unlikely]] return {};
  return value;
}

}  // namespace

const WritebackFormatInfo& writeback_format_info(WritebackFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < kWritebackFormatCount ? index : 0];
}

Optional<WritebackFormat> writeback_format_from_fourcc(uint32_t code) {
  for (uint32_t i = 0; i < kWritebackFormatCount; ++i)
    if (kFormats[i].fourcc == code) return static_cast<WritebackFormat>(i);
  return {};
}

const char* writeback_status_name(WritebackStatus status) {
  switch (status) {
    case WritebackStatus::Ok: return "ok";
    case WritebackStatus::SizeMismatch: return "framebuffer is not the mode's size";
    case WritebackStatus::BadPitch: return "pitch not a multiple of 16 or shorter than a line";
    case WritebackStatus::BadAddress: return "destination not 4-byte aligned";
    case WritebackStatus::OutOfReach: return "destination outside the engine's reach";
    case WritebackStatus::TooLarge: return "frame too large for the engine";
    case WritebackStatus::BadFormat: return "format not allowed with transpose";
    case WritebackStatus::NotEnabled: return "writeback CRTC is off";
    case WritebackStatus::Busy: return "writeback busy";
    case WritebackStatus::AbortTimeout: return "abort did not finish within 1 s";
    case WritebackStatus::HvsRefused: return "HVS channel refused";
    case WritebackStatus::NotPresent: return "writeback engine not present";
  }
  return "?";
}

WritebackStatus writeback_registers(const ChipInfo& chip, const WritebackInfo& info, uint32_t mode_width, uint32_t mode_height, const WritebackJob& job,
                                    WritebackRegisters* out) {
  if (static_cast<uint32_t>(job.format) >= kWritebackFormatCount) [[unlikely]] return WritebackStatus::BadFormat;
  const WritebackFormatInfo& format = writeback_format_info(job.format);
  // Transposed: the frame is written with rows as columns, so the framebuffer is vdisplay wide and hdisplay high (Downstream 1).
  const uint32_t want_width = job.transpose ? mode_height : mode_width;
  const uint32_t want_height = job.transpose ? mode_width : mode_height;
  if (job.width != want_width || job.height != want_height || job.width == 0 || job.height == 0) [[unlikely]] return WritebackStatus::SizeMismatch;
  if (job.transpose) {
    if (format.bytes_per_pixel == 3) [[unlikely]] return WritebackStatus::BadFormat;
    if (mode_width > kWritebackTransposeMaxWidth) [[unlikely]] return WritebackStatus::TooLarge;
  }
  const uint64_t line_bytes = uint64_t{job.width} * format.bytes_per_pixel;
  if (job.pitch % kWritebackPitchAlignment != 0 || job.pitch < line_bytes) [[unlikely]] return WritebackStatus::BadPitch;
  if (job.physical % kWritebackAddressAlignment != 0) [[unlikely]] return WritebackStatus::BadAddress;
  const Optional<uint32_t> dim_width = dim_value(info, mode_width);
  const Optional<uint32_t> dim_height = dim_value(info, mode_height);
  if (!dim_width || !dim_height) [[unlikely]] return WritebackStatus::TooLarge;

  // The engine sees memory as the HVS does (section 4); the frame's last byte must be reachable too.
  const uint64_t bytes = uint64_t{job.pitch} * (job.height - 1) + line_bytes;
  const Optional<uint64_t> bus = hvs_bus_address(chip, job.physical, bytes);
  if (!bus) [[unlikely]] return WritebackStatus::OutOfReach;
  const uint64_t last = *bus + bytes - 1;
  const uint64_t reach = info.high_address ? (uint64_t{1} << 40) : (uint64_t{1} << 32);
  if (last >= reach) [[unlikely]] return WritebackStatus::OutOfReach;

  WritebackRegisters r;
  r.dst_ptr = static_cast<uint32_t>(*bus);
  r.dst_ptr_high = info.high_address ? static_cast<uint32_t>(*bus >> 32) & 0xff : 0;
  r.dst_pitch = job.pitch;
  r.dim = reg::kTxpHeight.place(*dim_height) | reg::kTxpWidth.place(*dim_width);
  r.dst_ctrl = reg::kTxpGo | reg::kTxpEi | reg::kTxpFormat.place(format.code) | (info.byte_enable ? reg::kTxpByteEnable.place(0xf) : 0) |
               (format.alpha ? reg::kTxpAlphaEnable : reg::kTxpAlphaInvert) | (job.transpose ? reg::kTxpTranspose : 0);
  *out = r;
  return WritebackStatus::Ok;
}

WritebackStatus Writeback::bind() {
  const uint64_t needed = info_.high_address ? uint64_t{info_.high_address_offset} + 4 : uint64_t{reg::kTxpProgress} + 4;
  if (regs_.length() < needed) [[unlikely]] return WritebackStatus::NotPresent;
  // PILOT/VERSION are documented for the BCM2835-family TXP only (section 1); the MOP and MOPLET are taken on the devicetree's word.
  if (info_.engine == Encoder::Txp && !txp_present(regs_)) [[unlikely]] return WritebackStatus::NotPresent;
  return WritebackStatus::Ok;
}

WritebackStatus Writeback::arm(const WritebackRegisters& registers) {
  if (armed()) [[unlikely]] return WritebackStatus::Busy;
  // 1 to 4
  regs_.write32(reg::kTxpDstPtr, registers.dst_ptr);
  if (info_.high_address) regs_.write32(info_.high_address_offset, registers.dst_ptr_high);
  regs_.write32(reg::kTxpDstPitch, registers.dst_pitch);
  regs_.write32(reg::kTxpDim, registers.dim);
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  regs_.write32(reg::kTxpDstCtrl, registers.dst_ctrl);
  return WritebackStatus::Ok;
}

bool Writeback::handle_interrupt() {
  const uint32_t control = regs_.read32(reg::kTxpDstCtrl);
  if ((control & reg::kTxpEi) == 0) return false;   // nothing armed: not this engine's
  regs_.write32(reg::kTxpDstCtrl, control & ~reg::kTxpEi);
  if (__atomic_exchange_n(&armed_, false, __ATOMIC_ACQ_REL)) __atomic_fetch_add(&frames_done_, 1, __ATOMIC_RELEASE);
  return true;
}

WritebackStatus Writeback::stop() {
  WritebackStatus status = WritebackStatus::Ok;
  if (regs_.read32(reg::kTxpDstCtrl) & reg::kTxpBusy) {
    regs_.write32(reg::kTxpDstCtrl, reg::kTxpAbort);
    if (!regs_.poll32(reg::kTxpDstCtrl, reg::kTxpBusy, 0, time_, kWritebackAbortTimeoutUs, kWritebackAbortPollUs)) [[unlikely]]
      status = WritebackStatus::AbortTimeout;
  }
  if (info_.power_down) regs_.write32(reg::kTxpDstCtrl, reg::kTxpPowerdown);
  // Without POWERDOWN (MOP/MOPLET) EI may still be set from an armed frame that never completed: clear it so the line stays quiet.
  else if (armed()) regs_.write32(reg::kTxpDstCtrl, 0);
  if (__atomic_exchange_n(&armed_, false, __ATOMIC_ACQ_REL)) __atomic_fetch_add(&frames_aborted_, 1, __ATOMIC_RELEASE);
  return status;
}

WritebackCommit WritebackCrtc::run(uint32_t list_head, const WritebackJob* job) {
  WritebackCommit result;
  if (!job) {
    // 10.7: completed in software, nothing written. The head goes in with the next job.
    pending_head_ = list_head;
    result.completed_now = true;
    return result;
  }
  WritebackRegisters registers;
  result.status = writeback_registers(hvs_.chip(), engine_.info(), width_, height_, *job, &registers);
  if (result.status != WritebackStatus::Ok) [[unlikely]] return result;
  if (list_head >= hvs_.dlist().words()) [[unlikely]] {
    result.status = WritebackStatus::HvsRefused;
    return result;
  }
  // The engine first, then the head (10.7): the one-shot channel composes as soon as the head is written.
  result.status = engine_.arm(registers);
  if (result.status != WritebackStatus::Ok) [[unlikely]] return result;
  if (!channel_on_) {
    ChannelMode mode;
    mode.width = width_;
    mode.height = height_;
    mode.oneshot = true;
    if (!hvs_.enable_channel(*fifo_, list_head, mode)) [[unlikely]] {
      (void)engine_.stop();
      result.status = WritebackStatus::HvsRefused;
      return result;
    }
    channel_on_ = true;
  } else {
    hvs_.set_list_head(*fifo_, list_head);
  }
  pending_head_ = list_head;
  return result;
}

WritebackCommit WritebackCrtc::enable(uint32_t width, uint32_t height, uint8_t fifo, uint32_t list_head, const WritebackJob* job) {
  WritebackCommit result;
  if (fifo_) [[unlikely]] {
    result.status = WritebackStatus::Busy;
    return result;
  }
  if (width == 0 || height == 0 || fifo >= kFifoCount) [[unlikely]] {
    result.status = WritebackStatus::HvsRefused;
    return result;
  }
  fifo_ = fifo;
  width_ = width;
  height_ = height;
  channel_on_ = false;
  result = run(list_head, job);
  if (result.status != WritebackStatus::Ok) [[unlikely]] fifo_.reset();
  return result;
}

WritebackCommit WritebackCrtc::commit(uint32_t list_head, const WritebackJob* job) {
  if (!fifo_) [[unlikely]] {
    WritebackCommit result;
    result.status = WritebackStatus::NotEnabled;
    return result;
  }
  return run(list_head, job);
}

WritebackStatus WritebackCrtc::disable() {
  if (!fifo_) return WritebackStatus::Ok;
  const WritebackStatus status = engine_.stop();
  if (channel_on_) (void)hvs_.disable_channel(*fifo_);
  channel_on_ = false;
  fifo_.reset();
  return status;
}

}  // namespace hardware::vc4_display
