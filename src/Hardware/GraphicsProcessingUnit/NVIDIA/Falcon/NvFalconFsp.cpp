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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFsp.hpp"

namespace hardware::nv_falcon {

namespace {

constexpr uint32_t kEmemAutoIncrementWrite = 1u << 24, kEmemAutoIncrementRead = 1u << 25;

uint32_t le32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
}
void put32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

[[nodiscard]] NvFalconStatus read_status(uint32_t value) {
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  return NvFalconStatus::Ok;
}

}  // namespace

uint32_t nv_falcon_fsp_boot_register(const NvFalconChip& chip) {
  if (chip.generation != NvFalconGeneration::Fsp) return 0;
  return chip.chipset >= 0x1b0 ? reg::kGb202FspBootStatus : reg::kGh100FspBootStatus;
}

NvFalconStatus nv_falcon_fsp_wait_boot(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFalconChip& chip) {
  const uint32_t reg = nv_falcon_fsp_boot_register(chip);
  if (reg == 0) [[unlikely]] return NvFalconStatus::Unsupported;
  uint32_t last = 0;
  const bool done = driver::IRegisterSpace::poll(time, kFspBootTimeoutUs, kFspPollUs, [&] {
    last = bar0.read32(reg);
    return last == kFspBootComplete || last == 0xffffffffu;
  });
  NvFalconStatus status = read_status(last);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (done) return NvFalconStatus::Ok;
  return last == 0 ? NvFalconStatus::FirmwareError : NvFalconStatus::Timeout;
}

NvFalconStatus NvFalconFsp::send(ConstByteView packet) {
  kernel::ScopedMutex guard(mutex_);
  return send_locked(packet);
}

NvFalconStatus NvFalconFsp::receive(ByteView out, uint32_t* bytes) {
  kernel::ScopedMutex guard(mutex_);
  return receive_locked(out, bytes);
}

NvFalconStatus NvFalconFsp::send_locked(ConstByteView packet) {
  if (fsp_.config().engine != NvFalconEngine::Fsp) [[unlikely]] return NvFalconStatus::Unsupported;
  if (packet.empty() || (packet.size() & 3) != 0 || packet.size() > kFspQueueBytes) [[unlikely]] return NvFalconStatus::BadArgument;
  // The previous command must have been consumed (head == tail).
  uint32_t head = 0, tail = 0;
  const bool idle = driver::IRegisterSpace::poll(fsp_.time(), kFspQueueTimeoutUs, kFspPollUs, [&] {
    head = fsp_.read(kFspQueueHead);
    tail = fsp_.read(kFspQueueTail);
    return head == tail || head == 0xffffffffu || tail == 0xffffffffu;
  });
  NvFalconStatus status = read_status(head);
  if (status == NvFalconStatus::Ok) status = read_status(tail);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (!idle) [[unlikely]] return NvFalconStatus::QueueFull;
  fsp_.write(reg::kEmemc, kEmemAutoIncrementWrite);
  for (uint64_t at = 0; at < packet.size(); at += 4) fsp_.write(reg::kEmemd, le32(packet, at));
  fsp_.write(kFspQueueTail, static_cast<uint32_t>(packet.size() - 4));   // the tail points at the last word written
  fsp_.write(kFspQueueHead, 0);
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconFsp::receive_locked(ByteView out, uint32_t* bytes) {
  if (fsp_.config().engine != NvFalconEngine::Fsp) [[unlikely]] return NvFalconStatus::Unsupported;
  uint32_t head = 0, tail = 0;
  const bool ready = driver::IRegisterSpace::poll(fsp_.time(), kFspQueueTimeoutUs, kFspPollUs, [&] {
    head = fsp_.read(kFspMsgqHead);
    tail = fsp_.read(kFspMsgqTail);
    return head != tail;
  });
  NvFalconStatus status = read_status(head);
  if (status == NvFalconStatus::Ok) status = read_status(tail);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (!ready) return NvFalconStatus::Timeout;
  // size = tail - head + 4, computed so that a tail below the head cannot wrap into a huge size.
  const uint64_t size = tail >= head ? uint64_t{tail} - head + 4 : 0;
  const bool fits = size != 0 && (size & 3) == 0 && size <= kFspQueueBytes && size <= out.size();
  if (fits) {
    fsp_.write(reg::kEmemc, kEmemAutoIncrementRead);
    for (uint64_t at = 0; at < size; at += 4) put32(out, at, fsp_.read(reg::kEmemd));
  }
  // Release the message either way: a malformed one cannot be read later, and FSP waits for the queue to be empty.
  fsp_.write(kFspMsgqTail, 0);
  fsp_.write(kFspMsgqHead, 0);
  if (!fits) [[unlikely]] return NvFalconStatus::Protocol;
  if (bytes) *bytes = static_cast<uint32_t>(size);
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconFsp::command(uint8_t type, ConstByteView payload, NvFalconFspResponse* response, ByteView extra, uint32_t* extra_bytes) {
  constexpr uint32_t kHeaders = 8, kResponseBytes = 12;
  if ((payload.size() & 3) != 0 || payload.size() > kFspQueueBytes - kHeaders) [[unlikely]] return NvFalconStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  const ByteView buffer(buffer_, sizeof(buffer_));
  put32(buffer, 0, nv_falcon_mctp_header());
  put32(buffer, 4, nv_falcon_nvdm_header(type));
  (void)buffer.subview(kHeaders, payload.size()).copy_from(payload);
  NvFalconStatus status = send_locked(buffer.first(kHeaders + payload.size()));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  uint32_t size = 0;
  status = receive_locked(buffer, &size);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (size < kHeaders + kResponseBytes) [[unlikely]] return NvFalconStatus::Protocol;
  const uint32_t mctp = le32(buffer, 0), nvdm = le32(buffer, 4);
  const bool framed = (mctp & (kMctpSom | kMctpEom)) == (kMctpSom | kMctpEom) && (nvdm & 0x7f) == kMctpMessageTypeVendorPci &&
                      ((nvdm >> 8) & 0xffff) == kNvidiaVendorId && (nvdm >> 24) == kNvdmResponse;
  if (!framed) [[unlikely]] return NvFalconStatus::Protocol;
  NvFalconFspResponse reply;
  reply.task_id = le32(buffer, kHeaders);
  reply.command_type = le32(buffer, kHeaders + 4);
  reply.error = le32(buffer, kHeaders + 8);
  if (response) *response = reply;
  const uint32_t rest = size - kHeaders - kResponseBytes;
  if (rest > extra.size()) [[unlikely]] return NvFalconStatus::Protocol;
  (void)extra.first(rest).copy_from(buffer.subview(kHeaders + kResponseBytes, rest));
  if (extra_bytes) *extra_bytes = rest;
  if (reply.command_type != type || reply.error != 0) [[unlikely]] return NvFalconStatus::FirmwareError;
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
