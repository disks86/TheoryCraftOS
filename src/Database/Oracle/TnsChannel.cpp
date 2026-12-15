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
#include "Database/Oracle/TnsChannel.hpp"
#include "Database/IConnection.hpp"
#include "Database/StreamIo.hpp"

namespace database::oracle {

namespace {
constexpr uint8_t kLongestShort = 252, kChunked = 254, kNullLength = 255;
constexpr uint64_t kChunk = 32767;

DbStatus from_stream(stream::StreamStatus s) {
  switch (s) {
    case stream::StreamStatus::Ok: return DbStatus::Ok;
    case stream::StreamStatus::TimedOut: return DbStatus::Timeout;
    case stream::StreamStatus::OutOfMemory: return DbStatus::OutOfMemory;
    default: return DbStatus::ConnectionLost;
  }
}
}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------------------

MessageWriter& MessageWriter::number(uint64_t v) {
  const uint8_t count = v == 0 ? 0 : v <= 0xFF ? 1 : v <= 0xFFFF ? 2 : v <= 0xFFFFFFFF ? 4 : 8;
  u8(count);
  for (uint32_t i = count; i > 0; --i) u8(static_cast<uint8_t>(v >> (8 * (i - 1))));
  return *this;
}

MessageWriter& MessageWriter::bytes(ConstByteView v) {
  if (v.size() <= kLongestShort) return u8(static_cast<uint8_t>(v.size())).raw(v);
  u8(kChunked);
  while (!v.empty()) {
    const uint64_t n = v.size() < kChunk ? v.size() : kChunk;
    number(n).raw(v.first(n));
    v = v.subview(n);
  }
  return number(0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

void TnsChannel::fail(DbStatus status, StringView text) {
  if (status_ != DbStatus::Ok) return;
  status_ = status;
  error_text_ = text;
}

bool TnsChannel::send_packet(uint8_t type, uint8_t flags, ConstByteView body, uint32_t timeout_ms) {
  const uint64_t length = body.size() + kPacketHeader;
  if (length > (long_lengths_ ? kMaxPacket : 0xFFFF)) [[unlikely]] {
    fail(DbStatus::InvalidArgument, "a message to the server is too long");
    return false;
  }
  stream_->set_write_timeout(timeout_ms);
  const uint8_t upper[2] = {static_cast<uint8_t>(length >> 24), static_cast<uint8_t>(length >> 16)}, lower[2] = {static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length)};
  const uint8_t header[kPacketHeader] = {long_lengths_ ? upper[0] : lower[0], long_lengths_ ? upper[1] : lower[1], long_lengths_ ? lower[0] : uint8_t{0}, long_lengths_ ? lower[1] : uint8_t{0},
                                         type, flags, 0, 0};
  out_.clear();
  if (!out_.append(ConstByteView(header)) || !out_.append(body)) [[unlikely]] {
    fail_memory();
    return false;
  }
  stream::StreamStatus s = stream_->write(out_.view());
  out_.writable_view().fill(0);   // (there may be a password in it)
  if (s == stream::StreamStatus::Ok) s = stream_->flush();
  if (s != stream::StreamStatus::Ok) [[unlikely]] {
    fail(from_stream(s), "the connection to the server broke while sending");
    return false;
  }
  return true;
}

bool TnsChannel::send(ConstByteView body, uint32_t timeout_ms, uint16_t data_flags) {
  status_ = DbStatus::Ok;
  interrupted_ = false;
  stream_->set_write_timeout(timeout_ms);
  const uint64_t room = packet_size_ - kPacketHeader - 2;
  do {
    const ConstByteView part = body.first(body.size() < room ? body.size() : room);
    body = body.subview(part.size());
    const uint32_t length = static_cast<uint32_t>(part.size()) + kPacketHeader + 2;
    const uint8_t b0 = static_cast<uint8_t>(length >> 24), b1 = static_cast<uint8_t>(length >> 16), b2 = static_cast<uint8_t>(length >> 8), b3 = static_cast<uint8_t>(length);
    const uint8_t header[kPacketHeader + 2] = {long_lengths_ ? b0 : b2, long_lengths_ ? b1 : b3, long_lengths_ ? b2 : uint8_t{0}, long_lengths_ ? b3 : uint8_t{0}, packet::kData, 0, 0, 0,
                                               static_cast<uint8_t>(data_flags >> 8), static_cast<uint8_t>(data_flags)};
    out_.clear();
    if (!out_.append(ConstByteView(header)) || !out_.append(part)) [[unlikely]] {
      fail_memory();
      return false;
    }
    const stream::StreamStatus s = stream_->write(out_.view());
    out_.writable_view().fill(0);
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

bool TnsChannel::send_marker(uint8_t type) {
  const uint8_t body[3] = {1, 0, type};
  return send_packet(packet::kMarker, 0, ConstByteView(body), kGraceMs);
}

void TnsChannel::start_answer(uint32_t timeout_ms, const IConnection* cancel) {
  timeout_ms_ = timeout_ms;
  cancel_ = cancel;
  asked_to_stop_ = out_of_time_ = stopped_ = false;
  packet_.clear();
  position_ = 0;
  last_packet_ = false;
}

// Called every kCancelPollMs while nothing arrives. False: give up.
bool TnsChannel::waiting() {
  waited_ms_ = waited_ms_ < stream::kInfiniteTimeout - kCancelPollMs ? waited_ms_ + kCancelPollMs : waited_ms_;
  const bool cancelled = cancel_ && !asked_to_stop_ && cancel_->cancel_requested();
  if (!cancelled) {
    const uint32_t limit = asked_to_stop_ && timeout_ms_ > kGraceMs ? kGraceMs : timeout_ms_;
    if (limit == stream::kInfiniteTimeout || waited_ms_ < limit) return true;
    if (!cancel_ || asked_to_stop_) return false;
    out_of_time_ = true;
  }
  asked_to_stop_ = true;
  waited_ms_ = 0;
  return send_marker(packet::kInterrupt);
}

bool TnsChannel::read_stream(ByteView out) {
  waited_ms_ = 0;
  const stream::StreamStatus s = read_exactly_polling(*stream_, out, stream::kInfiniteTimeout, [this] { return waiting(); });   // (waiting() has the clock)
  if (s == stream::StreamStatus::Ok) return true;
  if (s == stream::StreamStatus::Cancelled) {
    // (One that sleeps, or waits for a lock, only hears urgent data, which is not used here.)
    if (asked_to_stop_) fail(out_of_time_ ? DbStatus::Timeout : DbStatus::Cancelled, "the server did not react when it was told to stop the statement, so the connection was closed");
    else fail(DbStatus::Timeout, "the server did not answer in time");
  }
  else if (s == stream::StreamStatus::EndOfStream) fail(DbStatus::ConnectionLost, "the server closed the connection");
  else fail(from_stream(s), "the connection to the server broke");
  return false;
}

bool TnsChannel::read_packet() {
  packet_.clear();
  position_ = 0;
  uint8_t h[kPacketHeader];
  if (!read_stream(ByteView(h))) [[unlikely]] return false;
  const uint32_t length = long_lengths_ ? uint32_t{h[0]} << 24 | uint32_t{h[1]} << 16 | uint32_t{h[2]} << 8 | h[3] : uint32_t{h[0]} << 8 | h[1];
  type_ = h[4];
  flags_ = h[5];
  if (length < kPacketHeader || length > kMaxPacket) [[unlikely]] {
    fail_protocol("what answers there is not an Oracle server, or it sent nonsense");
    return false;
  }
  if (!packet_.append_unwritten(length - kPacketHeader)) [[unlikely]] {
    fail_memory();
    return false;
  }
  if (!read_stream(packet_.writable_view())) [[unlikely]] {
    packet_.clear();   // (it was not filled)
    return false;
  }
  return true;
}

// The server breaks off: it is told that this was understood, what is still underway is thrown away up to its own "reset", and what then comes is an error message.
bool TnsChannel::handle_marker() {
  if (!send_marker(packet::kReset)) [[unlikely]] return false;
  for (;;) {
    const ConstByteView body = packet_.view();
    uint8_t what = 0;
    if (type_ == packet::kMarker && body.try_get(2, &what) && what == packet::kReset) break;
    if (!read_packet()) [[unlikely]] return false;
  }
  while (type_ == packet::kMarker)   // (some servers send several)
    if (!read_packet()) [[unlikely]] return false;
  interrupted_ = true;
  stopped_ = true;
  return true;
}

// Something about the connection itself. False when it is over.
bool TnsChannel::handle_control() {
  const ConstByteView body = packet_.view();
  const auto be = [&](uint64_t at, uint32_t count) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < count; ++i) {
      uint8_t b = 0;
      (void)body.try_get(at + i, &b);
      v = v << 8 | b;
    }
    return v;
  };
  if (be(0, 2) != packet::kNotification) return true;   // (the other kind says that urgent data does not get through, which is not used here)
  const uint32_t why = be(6, 4);
  if (why == 0 || why == 12572 || why == 12573) return true;
  if (why == 2396) fail(DbStatus::ConnectionLost, "the server ended the session: it was idle for too long");
  else fail(DbStatus::ConnectionLost, "the server is ending the session");
  return false;
}

bool TnsChannel::fill() {
  while (ok() && position_ == packet_.size()) {
    if (last_packet_) [[unlikely]] {
      fail_protocol("the server's answer ends in the middle");
      return false;
    }
    // (a server that answers without a pause never makes us wait)
    if (cancel_ && !asked_to_stop_ && cancel_->cancel_requested()) {
      asked_to_stop_ = true;
      if (!send_marker(packet::kInterrupt)) [[unlikely]] return false;
    }
    if (!read_packet()) [[unlikely]] return false;
    bool data = type_ == packet::kData;
    if (type_ == packet::kControl) {
      if (!handle_control()) [[unlikely]] return false;
      packet_.clear();
    } else if (type_ == packet::kMarker) {
      if (!handle_marker()) [[unlikely]] return false;
      data = type_ == packet::kData;
      if (!data) [[unlikely]] {
        interrupted_ = false;
        fail_protocol("the server broke off and did not say why");
        return false;
      }
    } else if (!data) [[unlikely]] {
      fail_protocol("the server sent a packet that does not belong in an answer");
      return false;
    }
    if (!data) continue;
    const ConstByteView body = packet_.view();
    if (body.size() < 2) [[unlikely]] {
      interrupted_ = false;
      fail_protocol();
      return false;
    }
    const uint32_t data_flags = uint32_t{body[0]} << 8 | body[1];
    position_ = 2;
    if (data_flags == packet::kEndOfFile && body.size() == 2) [[unlikely]] {
      interrupted_ = false;
      fail(DbStatus::ConnectionLost, "the server ended the session");
      return false;
    }
    last_packet_ = end_of_response_ && (data_flags & packet::kEndOfResponse) != 0;
  }
  return ok();
}

uint8_t TnsChannel::get8() {
  if (position_ == packet_.size() && !fill()) [[unlikely]] return 0;
  if (!ok()) [[unlikely]] return 0;
  return packet_.view()[position_++];
}

uint64_t TnsChannel::fixed(uint32_t count, bool big_endian) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < count; ++i) v = big_endian ? v << 8 | get8() : v | uint64_t{get8()} << (8 * i);
  return ok() ? v : 0;
}

uint64_t TnsChannel::number(uint32_t most) {
  const uint8_t count = get8();
  if (count > most) [[unlikely]] {
    if (ok()) fail_protocol("the server sent a number that is too large");
    return 0;
  }
  return fixed(count, true);
}

int64_t TnsChannel::signed_number() {
  const uint8_t length = get8(), count = length & 0x7F;
  if (count > 8) [[unlikely]] {
    if (ok()) fail_protocol("the server sent a number that is too large");
    return 0;
  }
  const uint64_t v = fixed(count, true);
  return static_cast<int64_t>(length & 0x80 ? 0 - v : v);
}

bool TnsChannel::read(ByteView out) {
  while (!out.empty()) {
    if (!fill()) [[unlikely]] return false;
    const uint64_t n = rest().size() < out.size() ? rest().size() : out.size();
    out.first(n).copy_from(rest().first(n));
    out = out.subview(n);
    position_ += n;
  }
  return ok();
}

bool TnsChannel::skip(uint64_t count) {
  while (count) {
    if (!fill()) [[unlikely]] return false;
    const uint64_t n = rest().size() < count ? rest().size() : count;
    count -= n;
    position_ += n;
  }
  return ok();
}

bool TnsChannel::append_to(ByteBuffer* out, uint64_t count) {
  while (count) {
    if (!fill()) [[unlikely]] return false;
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

Piece TnsChannel::bytes(ByteBuffer* out, uint64_t limit) {
  const uint8_t length = get8();
  if (!ok()) [[unlikely]] return Piece::Failed;
  if (length == 0 || length == kNullLength) return Piece::Null;
  if (length != kChunked) {
    const bool keep = out && length <= limit;
    if (keep ? !append_to(out, length) : !skip(length)) [[unlikely]] return Piece::Failed;
    return keep ? Piece::Value : Piece::TooLarge;
  }
  const uint64_t before = out ? out->size() : 0;
  bool keep = out != nullptr;
  uint64_t left = limit;
  for (;;) {
    const uint32_t chunk = ub4();
    if (!ok()) [[unlikely]] return Piece::Failed;
    if (chunk == 0) break;
    if (keep && chunk > left) {
      keep = false;
      out->truncate(before);
    }
    if (keep ? !append_to(out, chunk) : !skip(chunk)) [[unlikely]] return Piece::Failed;
    left -= keep ? chunk : 0;
  }
  return keep ? Piece::Value : Piece::TooLarge;
}

bool TnsChannel::text(String* out) {
  out->clear();
  // (in pieces of its own, so that text needs no buffer of bytes before it)
  const uint8_t length = get8();
  if (!ok()) [[unlikely]] return false;
  if (length == 0 || length == kNullLength) return true;
  uint64_t count = length == kChunked ? ub4() : length;
  bool keep = true;
  while (ok() && count) {
    while (count) {
      if (!fill()) [[unlikely]] return false;
      const uint64_t n = rest().size() < count ? rest().size() : count;
      keep = keep && out->size() + n <= kMaxText;
      if (keep && !out->append(StringView(rest().first(n)))) [[unlikely]] {
        fail_memory();
        return false;
      }
      position_ += n;
      count -= n;
    }
    if (length == kChunked) count = ub4();
  }
  return ok();
}

bool TnsChannel::counted_text(String* out) {
  out->clear();
  return ub4() ? text(out) : ok();
}

}  // namespace database::oracle
