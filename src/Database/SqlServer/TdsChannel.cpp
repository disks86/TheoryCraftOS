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

#include "Database/SqlServer/TdsChannel.hpp"
#include "Database/SqlServer/TdsProtocol.hpp"
#include "Database/StreamIo.hpp"

namespace database::sqlserver {

namespace {
DbStatus from_stream(stream::StreamStatus s) {
  switch (s) {
    case stream::StreamStatus::Ok: return DbStatus::Ok;
    case stream::StreamStatus::TimedOut: return DbStatus::Timeout;
    case stream::StreamStatus::OutOfMemory: return DbStatus::OutOfMemory;
    default: return DbStatus::ConnectionLost;
  }
}
}  // namespace

void TdsChannel::fail(DbStatus status, StringView text) {
  if (status_ != DbStatus::Ok) return;
  status_ = status;
  error_text_ = text;
}

bool TdsChannel::send(uint8_t type, ConstByteView body, uint32_t timeout_ms) {
  status_ = DbStatus::Ok;
  stream_->set_write_timeout(timeout_ms);
  uint8_t number = 1;
  do {
    const uint64_t room = packet_size_ - kPacketHeader;
    const ConstByteView part = body.first(body.size() < room ? body.size() : room);
    body = body.subview(part.size());
    const uint32_t length = static_cast<uint32_t>(part.size()) + kPacketHeader;
    const uint8_t header[kPacketHeader] = {type, body.empty() ? packet::kEndOfMessage : uint8_t{0}, static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), 0, 0, number++, 0};
    out_.clear();
    if (!out_.append(ConstByteView(header, kPacketHeader)) || !out_.append(part)) [[unlikely]] {
      fail_memory();
      return false;
    }
    const stream::StreamStatus s = stream_->write(out_.view());
    if (s != stream::StreamStatus::Ok) [[unlikely]] {
      fail(from_stream(s), "the connection to the server broke while sending");
      return false;
    }
  } while (!body.empty());
  const stream::StreamStatus f = stream_->flush();
  if (f != stream::StreamStatus::Ok) [[unlikely]] {
    fail(from_stream(f), "the connection to the server broke while sending");
    return false;
  }
  return true;
}

void TdsChannel::start_answer(uint32_t timeout_ms, const IConnection* cancel) {
  timeout_ms_ = timeout_ms;
  cancel_ = cancel;
  attention_ = out_of_time_ = false;
  next_message();
}

void TdsChannel::next_message() {
  status_ = DbStatus::Ok;
  cut_short_ = false;
  packet_.clear();
  position_ = 0;
  last_packet_ = false;
}

void TdsChannel::ended_early() {
  if (status_ != DbStatus::Ok) return;
  cut_short_ = true;
  fail(DbStatus::Protocol, "the server's answer ends in the middle");
}

bool TdsChannel::send_attention() {
  const uint8_t message[kPacketHeader] = {packet::kAttention, packet::kEndOfMessage, 0, kPacketHeader, 0, 0, 1, 0};
  attention_ = true;
  waited_ms_ = 0;
  return stream_->write(ConstByteView(message, kPacketHeader)) == stream::StreamStatus::Ok && stream_->flush() == stream::StreamStatus::Ok;
}

// Called every kCancelPollMs while nothing arrives. False: give up.
bool TdsChannel::waiting() {
  waited_ms_ = waited_ms_ < stream::kInfiniteTimeout - kCancelPollMs ? waited_ms_ + kCancelPollMs : waited_ms_;
  if (cancel_ && !attention_ && cancel_->cancel_requested()) return send_attention();
  const uint32_t limit = out_of_time_ ? kAttentionGraceMs : timeout_ms_;
  if (limit == stream::kInfiniteTimeout || waited_ms_ < limit) return true;
  if (!cancel_ || attention_) return false;
  out_of_time_ = true;
  return send_attention();
}

bool TdsChannel::read_stream(ByteView out) {
  waited_ms_ = 0;
  const stream::StreamStatus s = read_exactly_polling(*stream_, out, stream::kInfiniteTimeout, [this] { return waiting(); });   // (waiting() has the clock)
  if (s == stream::StreamStatus::Ok) return true;
  if (s == stream::StreamStatus::Cancelled) fail(DbStatus::Timeout, "the server did not answer in time");
  else if (s == stream::StreamStatus::EndOfStream) fail(DbStatus::ConnectionLost, "the server closed the connection");
  else fail(from_stream(s), "the connection to the server broke");
  return false;
}

bool TdsChannel::fill() {
  while (ok() && position_ == packet_.size()) {
    if (last_packet_) return false;
    // (a server that answers without a pause never makes us wait)
    if (cancel_ && !attention_ && cancel_->cancel_requested() && !send_attention()) [[unlikely]] {
      fail(DbStatus::ConnectionLost, "the connection to the server broke while sending");
      return false;
    }
    uint8_t header[kPacketHeader];
    if (!read_stream(ByteView(header))) [[unlikely]] return false;
    const uint32_t length = (uint32_t{header[2]} << 8) | header[3];
    if (header[0] != packet::kAnswer || length < kPacketHeader) [[unlikely]] {
      fail_protocol("the server sent something that is not a TDS answer");
      return false;
    }
    packet_.clear();
    position_ = 0;
    last_packet_ = (header[1] & packet::kEndOfMessage) != 0;
    if (!packet_.append_unwritten(length - kPacketHeader)) [[unlikely]] {
      fail_memory();
      return false;
    }
    if (!read_stream(packet_.writable_view())) [[unlikely]] {
      packet_.clear();   // (it was not filled)
      return false;
    }
  }
  return ok();
}

bool TdsChannel::at_end() { return !fill(); }

uint64_t TdsChannel::number(uint32_t bytes) {
  uint8_t b[8] = {};
  if (!read(ByteView(b).first(bytes))) [[unlikely]] return 0;
  uint64_t v = 0;
  for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{b[i]} << (8 * i);
  return v;
}

bool TdsChannel::read(ByteView out) {
  while (!out.empty()) {
    if (!fill()) [[unlikely]] {
      ended_early();
      return false;
    }
    const ConstByteView have = rest();
    const uint64_t n = have.size() < out.size() ? have.size() : out.size();
    out.first(n).copy_from(have.first(n));
    out = out.subview(n);
    position_ += n;
  }
  return ok();
}

bool TdsChannel::skip(uint64_t count) {
  while (count) {
    if (!fill()) [[unlikely]] {
      ended_early();
      return false;
    }
    const uint64_t n = rest().size() < count ? rest().size() : count;
    count -= n;
    position_ += n;
  }
  return ok();
}

bool TdsChannel::append_to(ByteBuffer* out, uint64_t count) {
  while (count) {
    if (!fill()) [[unlikely]] {
      ended_early();
      return false;
    }
    const uint64_t n = rest().size() < count ? rest().size() : count;
    if (!out->append(rest().first(n))) [[unlikely]] {
      fail_memory();
      return false;
    }
    count -= n;
    position_ += n;
  }
  return ok();
}

}  // namespace database::sqlserver
