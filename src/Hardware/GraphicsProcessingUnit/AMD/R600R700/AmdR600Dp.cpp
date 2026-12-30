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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dp.hpp"

namespace hardware::amd_r600 {

namespace {

uint8_t base_request(uint8_t request) { return static_cast<uint8_t>(request & ~AmdAux::kI2cMot); }

}  // namespace

bool AmdR600AtomAuxTransport::transact(const amd_atom::AtomAuxTransaction& transaction, ByteView reply_data, AmdR600AuxReply* reply) {
  if (reply == nullptr) [[unlikely]] return false;
  *reply = AmdR600AuxReply();
  amd_atom::AtomAuxReply r;
  amd_atom::AtomRun run;
  const amd_atom::AtomError e = amd_atom::aux_transaction(interpreter_, image_, transaction, reply_data, &r, &run);
  if (e != amd_atom::AtomError::None) [[unlikely]] {
    // A table that started and failed, or a scratch too small for the transaction, is the card's failure; a missing table or a refused
    // transaction is not.
    if (!run.ok() || e == amd_atom::AtomError::ScratchTooSmall) __atomic_add_fetch(&failures_, 1, __ATOMIC_RELAXED);
    return false;
  }
  reply->status = r.raw_status;
  reply->length = r.length;
  return true;
}

int32_t AmdR600DpAux::aux_transfer(Msg* msg) {
  const uint64_t size = msg->buffer.size();
  const uint8_t kind = base_request(msg->request);
  const bool write = kind == AmdAux::kNativeWrite || kind == AmdAux::kI2cWrite || kind == AmdAux::kI2cWriteStatusUpdate;
  const bool read = kind == AmdAux::kNativeRead || kind == AmdAux::kI2cRead;
  if (!write && !read) [[unlikely]] return AmdAux::kInvalid;
  if (size > (write ? kMaxWrite : kMaxRead)) [[unlikely]] return AmdAux::kInvalid;
  // 12.12 framing (address bytes, request << 4 | address bits 19:16, size - 1 with the transmit size) is AtomBios' aux_request_header.
  const uint32_t count = static_cast<uint32_t>(size);
  amd_atom::AtomAuxTransaction t;
  t.address = msg->address;
  t.request = msg->request;
  t.write = write;
  t.payload = write ? ConstByteView(msg->buffer) : ConstByteView();
  t.read_size = write ? 0 : count;
  t.channel_id = channel_;
  t.delay_us = 0;   // no delay, as both Linux drivers
  t.hpd_pin = hpd_;
  AmdR600AuxReply reply;
  ByteView into = read ? msg->buffer : ByteView();
  if (!transport_.transact(t, into, &reply)) [[unlikely]] return AmdAux::kIo;
  if (reply.status == aux::kStatusTimeout) [[unlikely]] return AmdAux::kTimedOut;
  if (reply.status == aux::kStatusFlags || reply.status == aux::kStatusError) [[unlikely]] return AmdAux::kIo;
  msg->reply = static_cast<uint8_t>(reply.status >> 4);
  if (write) return static_cast<int32_t>(count);
  const uint32_t got = reply.length < count ? reply.length : count;
  return static_cast<int32_t>(got);
}

}  // namespace hardware::amd_r600
