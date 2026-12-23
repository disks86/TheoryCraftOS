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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControlWire.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Crc32.hpp"

namespace hardware::qcom_aic::control {

namespace {

constexpr uint32_t type_value(reg::Transaction t) { return static_cast<uint32_t>(t); }

// The body of a transaction of `type` with at least `bytes` bytes, as a reader positioned after the 8-byte header.
bool body(const Transaction& t, reg::Transaction type, uint32_t bytes, ByteReader* out) {
  if (t.type != type_value(type) || t.length < bytes || t.whole.size() < bytes) return false;
  *out = ByteReader(t.whole.first(bytes));
  (void)out->skip(kTransactionHeaderBytes);
  return true;
}

}  // namespace

void encode_header(const Header& header, ByteView out) {
  ByteWriter w(out.first(kHeaderBytes));
  w.le32(header.crc32);
  w.le32(header.magic);
  w.le32(header.sequence);
  w.le32(header.length);
  w.le32(header.count);
  w.le32(header.handle);
  w.le32(static_cast<uint32_t>(header.partition));
  w.le32(0);   // padding
}

bool decode_header(ConstByteView message, Header* out) {
  ByteReader r(message);
  Header h;
  h.crc32 = r.le32();
  h.magic = r.le32();
  h.sequence = r.le32();
  h.length = r.le32();
  h.count = r.le32();
  h.handle = r.le32();
  h.partition = static_cast<int32_t>(r.le32());
  (void)r.le32();
  if (!r.ok()) [[unlikely]] return false;
  *out = h;
  return true;
}

uint32_t message_crc(ConstByteView message) {
  if (message.size() < 4) return crc32(message);
  static constexpr uint8_t kZero[4] = {};
  return crc32(message.subview(4), crc32(ConstByteView(kZero)));
}

void seal(ByteView message, bool crc_on) {
  const uint32_t crc = crc_on ? message_crc(ConstByteView(message)) : 0;
  ByteWriter w(message.first(4));
  w.le32(crc);
}

bool crc_matches(ConstByteView message) {
  ByteReader r(message);
  const uint32_t stored = r.le32();
  return r.ok() && stored == message_crc(message);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// MessageWriter

bool MessageWriter::begin(uint32_t handle, int32_t partition) {
  out_.clear();
  count_ = 0;
  handle_ = handle;
  partition_ = partition;
  begun_ = limit_ >= kHeaderBytes && out_.put_zeros(kHeaderBytes);
  return begun_;
}

bool MessageWriter::add_passthrough(ConstByteView payload) {
  const uint64_t length = kTransactionHeaderBytes + payload.size();
  if (!begun_ || length % 8 != 0 || length > UINT32_MAX || !room(length)) [[unlikely]] return false;
  uint8_t header[kTransactionHeaderBytes];
  ByteWriter w{ByteView(header)};
  w.le32(type_value(reg::Transaction::PassthroughToDev));
  w.le32(static_cast<uint32_t>(length));
  if (!out_.reserve_more(length) || !out_.append(ConstByteView(header)) || !out_.append(payload)) [[unlikely]] return false;
  ++count_;
  return true;
}

uint32_t MessageWriter::dma_pairs_that_fit(uint32_t reserve) const {
  const uint64_t used = out_.size() + kDmaToDevFixedBytes + uint64_t{reserve};
  if (used >= limit_) return 0;
  return static_cast<uint32_t>((limit_ - used) / kDmaPairBytes);
}

bool MessageWriter::add_dma(uint32_t tag, uint32_t chunk_id, ArrayView<const DmaPair> pairs) {
  if (!begun_ || pairs.size() > (UINT32_MAX - kDmaToDevFixedBytes) / kDmaPairBytes) [[unlikely]] return false;
  const uint64_t length = kDmaToDevFixedBytes + pairs.size() * kDmaPairBytes;
  if (!room(length) || !out_.reserve_more(length)) [[unlikely]] return false;
  uint8_t fixed[kDmaToDevFixedBytes];
  ByteWriter w{ByteView(fixed)};
  w.le32(type_value(reg::Transaction::DmaXferToDev));
  w.le32(static_cast<uint32_t>(length));
  w.le32(tag);
  w.le32(static_cast<uint32_t>(pairs.size()));
  w.le32(chunk_id);
  w.le32(0);
  if (!out_.append(ConstByteView(fixed))) [[unlikely]] return false;
  for (const DmaPair& p : pairs) {
    uint8_t pair[kDmaPairBytes];
    ByteWriter pw{ByteView(pair)};
    pw.le64(p.address);
    pw.le64(p.bytes);
    if (!out_.append(ConstByteView(pair))) [[unlikely]] return false;   // (reserved above: cannot fail)
  }
  ++count_;
  return true;
}

bool MessageWriter::add_activate(uint64_t request_queue, uint64_t response_queue, uint32_t request_elements, uint32_t response_elements,
                                 uint32_t buffer_bytes, uint32_t options) {
  if (!begun_ || !room(kActivateToDevBytes)) [[unlikely]] return false;
  uint8_t t[kActivateToDevBytes];
  ByteWriter w{ByteView(t)};
  w.le32(type_value(reg::Transaction::ActivateToDev));
  w.le32(kActivateToDevBytes);
  w.le64(request_queue);
  w.le64(response_queue);
  w.le32(request_elements);
  w.le32(response_elements);
  w.le32(buffer_bytes);
  w.le32(options);
  if (!out_.append(ConstByteView(t))) [[unlikely]] return false;
  ++count_;
  return true;
}

bool MessageWriter::add_status() {
  if (!begun_ || !room(kStatusToDevBytes)) [[unlikely]] return false;
  uint8_t t[kStatusToDevBytes];
  ByteWriter w{ByteView(t)};
  w.le32(type_value(reg::Transaction::StatusToDev));
  w.le32(kStatusToDevBytes);
  if (!out_.append(ConstByteView(t))) [[unlikely]] return false;
  ++count_;
  return true;
}

bool MessageWriter::add_terminate(uint32_t handle) {
  if (!begun_ || !room(kTerminateToDevBytes)) [[unlikely]] return false;
  uint8_t t[kTerminateToDevBytes];
  ByteWriter w{ByteView(t)};
  w.le32(type_value(reg::Transaction::TerminateToDev));
  w.le32(kTerminateToDevBytes);
  w.le32(handle);
  w.le32(0);
  if (!out_.append(ConstByteView(t))) [[unlikely]] return false;
  ++count_;
  return true;
}

bool MessageWriter::add_validate_partition(uint32_t partition) {
  if (!begun_ || !room(kValidatePartitionToDevBytes)) [[unlikely]] return false;
  uint8_t t[kValidatePartitionToDevBytes];
  ByteWriter w{ByteView(t)};
  w.le32(type_value(reg::Transaction::ValidatePartitionToDev));
  w.le32(kValidatePartitionToDevBytes);
  w.le32(partition);
  w.le32(0);
  if (!out_.append(ConstByteView(t))) [[unlikely]] return false;
  ++count_;
  return true;
}

bool MessageWriter::finish(uint32_t sequence, bool crc_on) {
  if (!begun_ || out_.size() < kHeaderBytes || out_.size() > limit_) [[unlikely]] return false;
  Header h;
  h.sequence = sequence;
  h.length = static_cast<uint32_t>(out_.size());
  h.count = count_;
  h.handle = handle_;
  h.partition = partition_;
  ByteView message = out_.writable_view();
  encode_header(h, message);
  seal(message, crc_on);
  return true;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Responses

ResponseError check_response(ConstByteView received, Header* header) {
  Header h;
  if (!decode_header(received, &h)) [[unlikely]] return ResponseError::Short;
  if (h.magic != kMagic) [[unlikely]] return ResponseError::BadMagic;
  if (h.length > kMaxResponseBytes) [[unlikely]] return ResponseError::TooLong;
  if (h.length < kHeaderBytes || h.length > received.size()) [[unlikely]] return ResponseError::Short;
  uint64_t at = kHeaderBytes;
  for (uint32_t i = 0; i < h.count; ++i) {
    if (at == h.length) [[unlikely]] return ResponseError::CountMismatch;
    ByteReader r(received.subview(at).first(h.length - at));
    (void)r.le32();
    const uint32_t length = r.le32();
    if (!r.ok() || length < kTransactionHeaderBytes || length > h.length - at) [[unlikely]] return ResponseError::BadTransaction;
    at += length;
  }
  if (at != h.length) [[unlikely]] return ResponseError::CountMismatch;
  *header = h;
  return ResponseError::None;
}

TransactionReader::TransactionReader(ConstByteView message) {
  Header h;
  if (!decode_header(message, &h) || h.length < kHeaderBytes || h.length > message.size()) return;
  message_ = message.first(h.length);
  left_ = h.count;
}

bool TransactionReader::next(Transaction* out) {
  if (left_ == 0 || at_ >= message_.size()) return false;
  ByteReader r(message_.subview(at_));
  const uint32_t type = r.le32();
  const uint32_t length = r.le32();
  if (!r.ok() || length < kTransactionHeaderBytes || length > message_.size() - at_) [[unlikely]] {
    left_ = 0;
    return false;
  }
  out->type = type;
  out->length = length;
  out->whole = message_.subview(at_, length);
  out->offset = at_;
  at_ += length;
  --left_;
  return true;
}

bool decode_activate(const Transaction& t, ActivateResponse* out) {
  ByteReader r;
  if (!body(t, reg::Transaction::ActivateFromDev, 24, &r)) return false;
  out->status = r.le32();
  out->dbc_id = r.le32();
  out->options = r.le64();
  return r.ok();
}

bool decode_deactivate(const Transaction& t, DeactivateResponse* out) {
  ByteReader r;
  if (!body(t, reg::Transaction::DeactivateFromDev, 16, &r)) return false;
  out->status = r.le32();
  out->dbc_id = r.le32();
  return r.ok();
}

bool decode_status(const Transaction& t, StatusResponse* out) {
  ByteReader r;
  if (!body(t, reg::Transaction::StatusFromDev, 24, &r)) return false;
  out->major = r.le16();
  out->minor = r.le16();
  out->status = r.le32();
  out->flags = r.le64();
  return r.ok();
}

bool decode_terminate(const Transaction& t, uint32_t* status) {
  ByteReader r;
  if (!body(t, reg::Transaction::TerminateFromDev, 12, &r)) return false;
  *status = r.le32();
  return r.ok();
}

bool decode_dma_continuation(const Transaction& t, DmaContinuation* out) {
  ByteReader r;
  if (!body(t, reg::Transaction::DmaXferCont, 24, &r)) return false;
  out->chunk_id = r.le32();
  (void)r.le32();
  out->transferred = r.le64();
  return r.ok();
}

bool decode_validate_partition(const Transaction& t, uint32_t* status) {
  ByteReader r;
  if (!body(t, reg::Transaction::ValidatePartitionFromDev, 12, &r)) return false;
  *status = r.le32();
  return r.ok();
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// User messages

UserError validate_user_message(ConstByteView transactions, uint32_t count) {
  if (transactions.size() > kUserMaxBytes) [[unlikely]] return UserError::TooLong;
  if (count == 0 || count > kUserMaxCount) [[unlikely]] return UserError::BadCount;
  uint64_t at = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (at == transactions.size()) [[unlikely]] return UserError::LengthMismatch;
    ByteReader r(transactions.subview(at));
    const uint32_t type = r.le32();
    const uint32_t length = r.le32();
    if (!r.ok() || length < kTransactionHeaderBytes || length > transactions.size() - at) [[unlikely]] return UserError::BadLength;
    const ConstByteView t = transactions.subview(at, length);
    switch (static_cast<reg::Transaction>(type)) {
      case reg::Transaction::PassthroughFromUsr:
        if (length % 8 != 0) [[unlikely]] return UserError::NotAligned;
        break;
      case reg::Transaction::DmaXferFromUsr: {
        UserDma dma;
        if (length != kUserDmaBytes || !decode_user_dma(t, &dma)) [[unlikely]] return UserError::BadLength;
        if (dma.bytes == 0) [[unlikely]] return UserError::BadValue;
        break;
      }
      case reg::Transaction::ActivateFromUsr: {
        if (length != kUserActivateBytes) [[unlikely]] return UserError::BadLength;
        ByteReader a(t.subview(kTransactionHeaderBytes));
        const uint32_t queue_size = a.le32();
        (void)a.le32();
        (void)a.le32();
        if (a.le32() != 0) [[unlikely]] return UserError::BadPad;
        if (queue_size == 0) [[unlikely]] return UserError::BadValue;
        break;
      }
      case reg::Transaction::DeactivateFromUsr: {
        if (length != kUserDeactivateBytes) [[unlikely]] return UserError::BadLength;
        ByteReader d(t.subview(kTransactionHeaderBytes));
        const uint32_t dbc = d.le32();
        if (d.le32() != 0) [[unlikely]] return UserError::BadPad;
        if (dbc >= kMaxDbc) [[unlikely]] return UserError::BadValue;
        break;
      }
      case reg::Transaction::StatusFromUsr:
        if (length != kUserStatusBytes) [[unlikely]] return UserError::BadLength;
        break;
      default:
        return UserError::UnknownType;
    }
    at += length;
  }
  if (at != transactions.size()) [[unlikely]] return UserError::LengthMismatch;
  return UserError::None;
}

const char* user_error_name(UserError error) {
  switch (error) {
    case UserError::None: return "ok";
    case UserError::TooLong: return "message longer than 4096 bytes";
    case UserError::BadCount: return "transaction count zero or above 512";
    case UserError::BadLength: return "transaction length";
    case UserError::LengthMismatch: return "transaction lengths do not add up";
    case UserError::UnknownType: return "unknown transaction type";
    case UserError::NotAligned: return "passthrough length not a multiple of 8";
    case UserError::BadPad: return "pad not zero";
    case UserError::BadValue: return "bad value";
  }
  return "unknown";
}

bool decode_user_dma(ConstByteView transaction, UserDma* out) {
  ByteReader r(transaction);
  if (r.le32() != type_value(reg::Transaction::DmaXferFromUsr) || r.le32() < kUserDmaBytes) return false;
  out->tag = r.le32();
  out->word = r.le32();
  out->address = r.le64();
  out->bytes = r.le64();
  return r.ok();
}

bool decode_user_activate(ConstByteView transaction, UserActivate* out) {
  ByteReader r(transaction);
  if (r.le32() != type_value(reg::Transaction::ActivateFromUsr) || r.le32() < kUserActivateBytes) return false;
  out->queue_size = r.le32();
  out->eventfd = r.le32();
  out->options = r.le32();
  return r.ok();
}

bool decode_user_deactivate(ConstByteView transaction, uint32_t* dbc_id) {
  ByteReader r(transaction);
  if (r.le32() != type_value(reg::Transaction::DeactivateFromUsr) || r.le32() < kUserDeactivateBytes) return false;
  *dbc_id = r.le32();
  return r.ok();
}

}  // namespace hardware::qcom_aic::control
