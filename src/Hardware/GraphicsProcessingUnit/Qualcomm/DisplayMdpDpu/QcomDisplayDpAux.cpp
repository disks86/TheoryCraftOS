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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace r = dp_reg::dp_controller;

constexpr uint32_t kMaxAddress = 0xfffff;   // 20-bit DPCD address space
constexpr uint32_t kEdidBlock = 128, kEdidStep = 16, kMaxEdidBlocks = 256;

// 13.4 step 3: the interrupt status bits in priority order. False while nothing decisive arrived (DONE not yet, or only bits that
// do not end a request, such as WRONG_DATA_CNT or the I2C bits of a native request): the wait goes on.
bool decode(uint32_t status, bool native, DpAuxResult* out) {
  if (status & dp_aux_status::kAuxError) return *out = DpAuxResult::Nack, true;
  if (status & dp_aux_status::kNackDefer) return *out = DpAuxResult::Nack, true;
  if (status & dp_aux_status::kWrongAddr) return *out = DpAuxResult::Nack, true;
  if (status & dp_aux_status::kTimeout) return *out = DpAuxResult::Timeout, true;
  if (!native && (status & dp_aux_status::kI2cNack)) return *out = DpAuxResult::Nack, true;
  if (!native && (status & dp_aux_status::kI2cDefer)) {
    *out = (status & dp_aux_status::kDone) ? DpAuxResult::Nack : DpAuxResult::Defer;
    return true;
  }
  if (status & dp_aux_status::kDone) return *out = DpAuxResult::Ack, true;
  return false;
}

}  // namespace

void DpAux::reset() {
  const uint32_t ctrl = regs_.read32(r::kRegDpAuxCtrl);
  regs_.write32(r::kRegDpAuxCtrl, ctrl | r::kDpAuxCtrlReset);
  io_store_barrier();
  time_.delay_us(kResetHoldUs);
  regs_.write32(r::kRegDpAuxCtrl, ctrl & ~r::kDpAuxCtrlReset);
  io_store_barrier();
}

void DpAux::init() {
  reset();
  regs_.write32(r::kRegDpTimeoutCount, 0xffff);
  regs_.write32(r::kRegDpAuxLimits, 0xffff);
  regs_.write32(r::kRegDpAuxCtrl, regs_.read32(r::kRegDpAuxCtrl) | r::kDpAuxCtrlEnable);
  failures_ = 0;
  initialized_ = true;
}

void DpAux::deinit() {
  initialized_ = false;
  regs_.write32(r::kRegDpAuxCtrl, regs_.read32(r::kRegDpAuxCtrl) & ~r::kDpAuxCtrlEnable);
}

void DpAux::clear_phy_interrupts() {
  (void)regs_.read32(r::kRegDpPhyAuxInterruptStatus);
  regs_.write32(r::kRegDpPhyAuxInterruptClear, 0x1f);
  regs_.write32(r::kRegDpPhyAuxInterruptClear, 0x9f);
  regs_.write32(r::kRegDpPhyAuxInterruptClear, 0);
}

DpAuxResult DpAux::wait_and_decode(bool native) {
  const uint64_t begin = time_.now_us();
  uint32_t status = 0;
  for (;;) {
    if (!delivered_) (void)controller_.handle_interrupt();
    status |= controller_.take_aux_status();
    DpAuxResult result = DpAuxResult::Ack;
    if (status != 0 && decode(status, native, &result)) {
      if (status & dp_aux_status::kAuxError) clear_phy_interrupts();
      return result;
    }
    if (controller_.gone()) [[unlikely]] return DpAuxResult::DeviceGone;
    if (time_.now_us() - begin >= kWaitUs) [[unlikely]] return DpAuxResult::NotReady;   // no interrupt: the caller's failure path
    time_.delay_us(kPollUs);
  }
}

uint32_t DpAux::read_reply(ByteView out) {
  regs_.write32(r::kRegDpAuxTransCtrl, regs_.read32(r::kRegDpAuxTransCtrl) & ~r::kDpAuxTransCtrlGo);
  regs_.write32(r::kRegDpAuxData, r::kDpAuxDataIndexWrite | r::kDpAuxDataRead);
  (void)regs_.read32(r::kRegDpAuxData);   // the reply command byte
  uint32_t i = 0;
  for (uint8_t& byte : out) {
    const uint32_t value = regs_.read32(r::kRegDpAuxData);
    if (((value >> r::kDpAuxDataIndexOffset) & 0xff) != i) break;   // a short reply: the FIFO ran out
    byte = static_cast<uint8_t>((value >> r::kDpAuxDataOffset) & 0xff);
    ++i;
  }
  return i;
}

DpAuxReply DpAux::transfer(bool native, bool read, uint32_t address, ByteView rx, ConstByteView tx) {
  if (!initialized_ || (!controller_.edp() && !transfers_enabled_)) [[unlikely]] {
    return {DpAuxResult::NotReady, 0};
  }
  const uint64_t size = read ? rx.size() : tx.size();
  if (size == 0) return {DpAuxResult::Ack, 0};   // address only: the controller sends no such transaction
  if (address > kMaxAddress || (native && size > kNativeMax) || size > kI2cMax || (!read && size > kFifoBytes - kHeaderBytes)) [[unlikely]] {
    return {DpAuxResult::BadArgument, 0};
  }
  const uint8_t header[kHeaderBytes] = {static_cast<uint8_t>(((address >> 16) & 0xf) | (read ? 0x10 : 0x00)),
                                        static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                                        static_cast<uint8_t>(size - 1)};
  bool first = true;
  const auto push = [&](uint8_t byte) {
    uint32_t word = ((static_cast<uint32_t>(byte) << r::kDpAuxDataOffset) & r::kDpAuxDataMask) | r::kDpAuxDataWrite;
    if (first) word |= r::kDpAuxDataIndexWrite;
    first = false;
    regs_.write32(r::kRegDpAuxData, word);
  };
  for (const uint8_t byte : header) push(byte);
  if (!read) {
    for (const uint8_t byte : tx) push(byte);
  }
  regs_.write32(r::kRegDpAuxTransCtrl, 0);
  clear_phy_interrupts();
  (void)controller_.take_aux_status();   // nothing left over from an earlier request counts for this one
  uint32_t trans = r::kDpAuxTransCtrlGo;
  if (!native) trans |= r::kDpAuxTransCtrlI2c | r::kDpAuxTransCtrlNoSendAddr | (read ? 0u : r::kDpAuxTransCtrlNoSendStop);
  io_store_barrier();
  regs_.write32(r::kRegDpAuxTransCtrl, trans);
  const DpAuxResult result = wait_and_decode(native);
  if (result == DpAuxResult::DeviceGone) [[unlikely]] return {result, 0};
  if (result == DpAuxResult::NotReady) [[unlikely]] {
    // 13.4 step 5: no answer at all.
    if (native) {
      ++failures_;
      if (failures_ % kFailuresPerCalibration == 0 && calibration_ != nullptr) calibration_->calibrate_aux();
    }
    if (controller_.hpd_state() != DpHpdState::Disconnected) reset();
    return {DpAuxResult::Timeout, 0};
  }
  failures_ = 0;
  if (result != DpAuxResult::Ack) return {result, 0};
  return {DpAuxResult::Ack, read ? read_reply(rx) : static_cast<uint32_t>(size)};
}

DpAuxReply DpAux::native_read(uint32_t address, ByteView out) { return transfer(true, true, address, out, {}); }
DpAuxReply DpAux::native_write(uint32_t address, ConstByteView data) { return transfer(true, false, address, {}, data); }
DpAuxReply DpAux::i2c_read(uint8_t address, ByteView out) { return transfer(false, true, address, out, {}); }
DpAuxReply DpAux::i2c_write(uint8_t address, ConstByteView data) { return transfer(false, false, address, {}, data); }

bool DpAux::dpcd_read(uint32_t address, ByteView out) {
  if (address > kMaxAddress || out.size() > uint64_t{kMaxAddress} + 1 - address) [[unlikely]] return false;
  uint64_t done = 0;
  uint32_t tries = 0;
  while (done < out.size()) {
    const uint64_t piece = out.size() - done < kNativeMax ? out.size() - done : kNativeMax;
    const DpAuxReply reply = native_read(static_cast<uint32_t>(address + done), out.subview(done, piece));
    if (reply.result == DpAuxResult::Ack && reply.bytes > 0) {
      done += reply.bytes;
      tries = 0;
      continue;
    }
    const bool again = reply.result == DpAuxResult::Ack || reply.result == DpAuxResult::Defer || reply.result == DpAuxResult::Timeout;
    if (!again || ++tries >= kRetries) [[unlikely]] return false;
    time_.delay_us(kRetryDelayUs);
  }
  return true;
}

bool DpAux::dpcd_write(uint32_t address, ConstByteView data) {
  if (address > kMaxAddress || data.size() > uint64_t{kMaxAddress} + 1 - address) [[unlikely]] return false;
  uint64_t done = 0;
  uint32_t tries = 0;
  while (done < data.size()) {
    const uint64_t piece = data.size() - done < kNativeMax ? data.size() - done : kNativeMax;
    const DpAuxReply reply = native_write(static_cast<uint32_t>(address + done), data.subview(done, piece));
    if (reply.result == DpAuxResult::Ack) {
      done += reply.bytes;
      tries = 0;
      continue;
    }
    const bool again = reply.result == DpAuxResult::Defer || reply.result == DpAuxResult::Timeout;
    if (!again || ++tries >= kRetries) [[unlikely]] return false;
    time_.delay_us(kRetryDelayUs);
  }
  return true;
}

bool DpAux::i2c_step(uint8_t segment, uint8_t offset, ByteView out) {
  for (uint32_t tries = 0; tries < kRetries; ++tries) {
    if (tries != 0) time_.delay_us(kRetryDelayUs);
    DpAuxReply reply{DpAuxResult::Ack, 0};
    if (segment != 0) {
      const uint8_t seg[1] = {segment};
      reply = i2c_write(kSegmentAddress, ConstByteView(seg));
    }
    if (reply.result == DpAuxResult::Ack) {
      const uint8_t off[1] = {offset};
      reply = i2c_write(kEdidAddress, ConstByteView(off));
    }
    if (reply.result == DpAuxResult::Ack) {
      reply = i2c_read(kEdidAddress, out);
      if (reply.result == DpAuxResult::Ack && reply.bytes == out.size()) return true;
    }
    if (reply.result != DpAuxResult::Ack && reply.result != DpAuxResult::Defer && reply.result != DpAuxResult::Timeout) [[unlikely]] {
      return false;   // NACK (no EDID at that address), a bad request, gone or not ready
    }
  }
  return false;
}

bool DpAux::read_edid(ByteView out, uint32_t* bytes) {
  if (bytes == nullptr || out.size() < kEdidBlock) [[unlikely]] return false;
  *bytes = 0;
  const uint64_t room = out.size() / kEdidBlock;
  const uint32_t max_blocks = room < kMaxEdidBlocks ? static_cast<uint32_t>(room) : kMaxEdidBlocks;
  uint32_t blocks = 1;
  for (uint32_t block = 0; block < blocks; ++block) {
    const uint8_t segment = static_cast<uint8_t>(block / 2);
    const uint32_t base = (block & 1) * kEdidBlock;
    for (uint32_t step = 0; step < kEdidBlock; step += kEdidStep) {
      if (!i2c_step(segment, static_cast<uint8_t>(base + step), out.subview(uint64_t{block} * kEdidBlock + step, kEdidStep))) [[unlikely]] {
        return block != 0;   // the blocks before this one stand
      }
    }
    *bytes = (block + 1) * kEdidBlock;
    if (block == 0) {
      const uint32_t wanted = 1u + out[126];
      blocks = wanted < max_blocks ? wanted : max_blocks;
    }
  }
  return true;
}

}  // namespace hardware::qcom_display
