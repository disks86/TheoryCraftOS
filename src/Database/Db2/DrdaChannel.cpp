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

#include "Database/Db2/DrdaChannel.hpp"
#include "Database/StreamIo.hpp"

namespace database::db2 {

namespace {
DbStatus from_stream(stream::StreamStatus s) {
  switch (s) {
    case stream::StreamStatus::Ok: return DbStatus::Ok;
    case stream::StreamStatus::TimedOut: return DbStatus::Timeout;
    case stream::StreamStatus::OutOfMemory: return DbStatus::OutOfMemory;
    default: return DbStatus::ConnectionLost;
  }
}
constexpr uint32_t kObjectHeader = 4;   // length and code point
constexpr uint32_t kFollowHeader = 2;   // the length before each further piece of a DSS
}  // namespace

// --- DrdaRequest

void DrdaRequest::clear(uint16_t first) {
  out_.clear();
  body_.clear();
  code_point_ = 0;
  first_ = first;
  number_ = static_cast<uint16_t>(first - 1);
  has_segment_ = false;
  ok_ = true;
}

void DrdaRequest::wipe() {
  out_.writable_view().fill(0);
  body_.writable_view().fill(0);
  clear();
}

void DrdaRequest::start(uint8_t kind, uint16_t code_point) {
  close();
  kind_ = kind;
  code_point_ = code_point;
  number_ = static_cast<uint16_t>(number_ + (kind == dss::kCommand));
  if (has_segment_) ok_ = out_.patch8(last_header_ + 3, static_cast<uint8_t>(out_.view()[last_header_ + 3] | dss::kChained | (kind == dss::kObject ? dss::kSameNumber : 0))) && ok_;
}

void DrdaRequest::close() {
  if (code_point_ == 0) return;
  // An object that does not fit into one segment says its length in four more bytes, and is cut.
  const uint64_t size = body_.size();
  const bool extended = size > kMaxSegment - kDssHeader - kObjectHeader;
  if (size > 0xFFFFFFFFu) [[unlikely]] {
    ok_ = false;
    return;
  }
  uint8_t head[8] = {0, 0, static_cast<uint8_t>(code_point_ >> 8), static_cast<uint8_t>(code_point_)};
  const uint32_t head_size = extended ? 8 : kObjectHeader;
  const uint32_t length = extended ? 0x8000 + 8 : static_cast<uint32_t>(size) + kObjectHeader;
  head[0] = static_cast<uint8_t>(length >> 8), head[1] = static_cast<uint8_t>(length);
  for (uint32_t i = 0; i < 4 && extended; ++i) head[4 + i] = static_cast<uint8_t>(size >> (24 - 8 * i));

  const uint64_t first = extended ? kMaxSegment - kDssHeader - head_size : size;
  const uint32_t segment = extended ? 0xFFFF : static_cast<uint32_t>(size) + kDssHeader + kObjectHeader;
  last_header_ = out_.size();
  has_segment_ = true;
  const uint8_t header[kDssHeader] = {static_cast<uint8_t>(segment >> 8), static_cast<uint8_t>(segment), kDssMagic, kind_, static_cast<uint8_t>(number_ >> 8), static_cast<uint8_t>(number_)};
  ConstByteView rest = body_.view();
  ok_ = out_.append(ConstByteView(header)) && out_.append(ConstByteView(head).first(head_size)) && out_.append(rest.first(first)) && ok_;
  rest = rest.subview(first);
  while (!rest.empty() && ok_) {
    constexpr uint32_t kRoom = kMaxSegment - kFollowHeader;
    const uint32_t part = rest.size() < kRoom ? static_cast<uint32_t>(rest.size()) : kRoom;
    const uint32_t word = (part + kFollowHeader) | (rest.size() > part ? 0x8000u : 0u);
    const uint8_t follow[kFollowHeader] = {static_cast<uint8_t>(word >> 8), static_cast<uint8_t>(word)};
    ok_ = out_.append(ConstByteView(follow)) && out_.append(rest.first(part));
    rest = rest.subview(part);
  }
  body_.clear();
  code_point_ = 0;
}

bool DrdaRequest::finish() {
  close();
  return ok_;
}

void DrdaRequest::raw16(uint32_t value) {
  const uint8_t b[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
  raw(ConstByteView(b));
}
void DrdaRequest::raw32(uint32_t value) {
  raw16(value >> 16);
  raw16(value & 0xFFFF);
}
void DrdaRequest::raw64(uint64_t value) {
  raw32(static_cast<uint32_t>(value >> 32));
  raw32(static_cast<uint32_t>(value));
}

void DrdaRequest::bytes(uint16_t code_point, ConstByteView value) {
  if (value.size() > kMaxSegment - kObjectHeader) [[unlikely]] {
    ok_ = false;
    return;
  }
  raw16(static_cast<uint32_t>(value.size()) + kObjectHeader);
  raw16(code_point);
  raw(value);
}
void DrdaRequest::number16(uint16_t code_point, uint32_t value) {
  raw16(6);
  raw16(code_point);
  raw16(value);
}
void DrdaRequest::number32(uint16_t code_point, uint32_t value) {
  raw16(8);
  raw16(code_point);
  raw32(value);
}
void DrdaRequest::number64(uint16_t code_point, uint64_t value) {
  raw16(12);
  raw16(code_point);
  raw64(value);
}

uint64_t DrdaRequest::begin_inner(uint16_t code_point) {
  const uint64_t at = body_.size();
  raw16(0);
  raw16(code_point);
  return at;
}

void DrdaRequest::end_inner(uint64_t at) {
  if (!ok_) [[unlikely]] return;
  const uint64_t size = body_.size() - at;
  if (size <= kMaxSegment) {
    ok_ = body_.patch8(at, static_cast<uint8_t>(size >> 8)) && body_.patch8(at + 1, static_cast<uint8_t>(size));
    return;
  }
  // The length goes behind the code point, in four bytes: what is there moves over.
  const uint64_t content = size - kObjectHeader;
  if (content > 0xFFFFFFFFu || !body_.put_zeros(4)) [[unlikely]] {
    ok_ = false;
    return;
  }
  const ByteView all = body_.writable_view();
  all.subview(at + 8, content).copy_from(all.subview(at + kObjectHeader, content));
  all[at] = 0x80, all[at + 1] = 8;
  for (uint32_t i = 0; i < 4; ++i) all[at + 4 + i] = static_cast<uint8_t>(content >> (24 - 8 * i));
}

// --- DrdaChannel

void DrdaChannel::fail(DbStatus status, StringView text) {
  if (status_ != DbStatus::Ok) return;
  status_ = status;
  error_text_ = text;
}

bool DrdaChannel::send(const DrdaRequest& request, uint32_t timeout_ms) {
  status_ = DbStatus::Ok;
  stream_->set_write_timeout(timeout_ms);
  stream::StreamStatus s = stream_->write(request.view());
  if (s == stream::StreamStatus::Ok) s = stream_->flush();
  if (s == stream::StreamStatus::Ok) return true;
  fail(from_stream(s), "the connection to the server broke while sending");
  return false;
}

void DrdaChannel::start_answer(uint32_t timeout_ms, uint64_t limit, const IConnection* cancel, IInterrupter* interrupter) {
  timeout_ms_ = timeout_ms;
  limit_ = limit;
  cancel_ = cancel;
  interrupter_ = interrupter;
  interrupted_ = out_of_time_ = false;
  status_ = DbStatus::Ok;
  left_ = 0;
  more_segments_ = false;
}

// Called every kCancelPollMs while nothing arrives. False: give up.
bool DrdaChannel::waiting() {
  waited_ms_ = waited_ms_ < stream::kInfiniteTimeout - kCancelPollMs ? waited_ms_ + kCancelPollMs : waited_ms_;
  if (interrupted_) return waited_ms_ < kInterruptGraceMs;
  const bool stop = cancel_ && cancel_->cancel_requested();
  if (!stop && (timeout_ms_ == stream::kInfiniteTimeout || waited_ms_ < timeout_ms_)) return true;
  out_of_time_ = !stop;
  if (!cancel_ || !interrupter_) return false;
  interrupted_ = true;
  waited_ms_ = 0;
  return interrupter_->interrupt();
}

bool DrdaChannel::read_stream(ByteView out) {
  waited_ms_ = 0;
  const stream::StreamStatus s = read_exactly_polling(*stream_, out, stream::kInfiniteTimeout, [this] { return waiting(); });   // (waiting() has the clock)
  if (s == stream::StreamStatus::Ok) return true;
  if (s == stream::StreamStatus::Cancelled) {
    if (interrupted_ && !out_of_time_) fail(DbStatus::Cancelled, "the statement was cancelled, and the connection closed because the server did not stop");
    else fail(DbStatus::Timeout, "the server did not answer in time");
  } else if (s == stream::StreamStatus::EndOfStream) {
    fail(DbStatus::ConnectionLost, "the server closed the connection");
  } else {
    fail(from_stream(s), "the connection to the server broke");
  }
  return false;
}

// Goes to the next piece of the DSS.
bool DrdaChannel::next_segment() {
  if (!more_segments_) [[unlikely]] {
    fail(DbStatus::Protocol, "the server's answer ends in the middle");
    return false;
  }
  uint8_t word[kFollowHeader];
  if (!read_stream(ByteView(word))) [[unlikely]] return false;
  const uint32_t length = (uint32_t{word[0]} << 8) | word[1];
  more_segments_ = (length & 0x8000) != 0;
  if ((length & 0x7FFF) <= kFollowHeader) [[unlikely]] {
    fail(DbStatus::Protocol, "the server sent an empty segment");
    return false;
  }
  left_ = (length & 0x7FFF) - kFollowHeader;
  return true;
}

bool DrdaChannel::take(ByteView out) {
  while (!out.empty()) {
    if (left_ == 0 && !next_segment()) [[unlikely]] return false;
    const uint64_t n = out.size() < left_ ? out.size() : left_;
    if (!read_stream(out.first(n))) [[unlikely]] return false;
    left_ -= static_cast<uint32_t>(n);
    out = out.subview(n);
  }
  return true;
}

bool DrdaChannel::take_over(uint64_t count) {
  uint8_t scrap[512];
  while (count) {
    const uint64_t n = count < sizeof scrap ? count : sizeof scrap;
    if (!take(ByteView(scrap).first(n))) [[unlikely]] return false;
    count -= n;
  }
  return true;
}

// Appends the next bytes to body_. (What a length says does not cost memory until the bytes are there.)
bool DrdaChannel::append(uint64_t count) {
  while (count) {
    if (left_ == 0 && !next_segment()) [[unlikely]] return false;
    const uint64_t n = count < left_ ? count : left_, at = body_.size();
    if (!body_.append_unwritten(n)) [[unlikely]] {
      fail(DbStatus::OutOfMemory, "out of memory");
      return false;
    }
    if (!read_stream(body_.writable_view().subview(at))) [[unlikely]] return false;
    left_ -= static_cast<uint32_t>(n);
    count -= n;
  }
  return true;
}

bool DrdaChannel::read(DrdaReply* reply) {
  if (!ok()) [[unlikely]] return false;
  *reply = DrdaReply();
  body_.clear();
  if (left_ == 0 && !more_segments_) {
    uint8_t header[kDssHeader];
    if (!read_stream(ByteView(header))) [[unlikely]] return false;
    const uint32_t length = (uint32_t{header[0]} << 8) | header[1];
    const uint8_t kind = header[3] & dss::kKindMask;
    if (header[2] != kDssMagic || (length & 0x7FFF) < kDssHeader + kObjectHeader || (kind != dss::kReply && kind != dss::kObject)) [[unlikely]] {
      fail(DbStatus::Protocol, "the server sent something that is not an answer of Db2");
      return false;
    }
    more_segments_ = (length & 0x8000) != 0;
    left_ = (length & 0x7FFF) - kDssHeader;
    format_ = header[3];
    number_ = static_cast<uint16_t>((header[4] << 8) | header[5]);
  }
  uint8_t head[kObjectHeader];
  if (!take(ByteView(head))) [[unlikely]] return false;
  const uint32_t length = (uint32_t{head[0]} << 8) | head[1];
  reply->code_point = static_cast<uint16_t>((head[2] << 8) | head[3]);
  reply->number = number_;
  reply->kind = format_ & dss::kKindMask;

  uint64_t size = 0;
  bool to_the_end = false;   // the length is not known: it is whatever the DSS has
  if (length & 0x8000) {
    const uint32_t more = (length & 0x7FFF) < kObjectHeader ? 9 : (length & 0x7FFF) - kObjectHeader;
    uint8_t bytes[8] = {};
    if (more != 0 && more != 4 && more != 6 && more != 8) [[unlikely]] {
      fail(DbStatus::Protocol, "the server sent an object with an impossible length");
      return false;
    }
    if (!take(ByteView(bytes).first(more))) [[unlikely]] return false;
    for (uint32_t i = 0; i < more; ++i) size = (size << 8) | bytes[i];
    to_the_end = more == 0;
  } else if (length < kObjectHeader) [[unlikely]] {
    fail(DbStatus::Protocol, "the server sent an object with an impossible length");
    return false;
  } else {
    size = length - kObjectHeader;
  }
  if (to_the_end) {
    for (;;) {
      if (left_ == 0 && !more_segments_) break;
      if (left_ == 0 && !next_segment()) [[unlikely]] return false;
      reply->too_large |= left_ > limit_ || body_.size() > limit_ - left_;
      if (reply->too_large) body_.clear();
      if (reply->too_large ? !take_over(left_) : !append(left_)) [[unlikely]] return false;
    }
  } else if (size > limit_) {
    reply->too_large = true;
    if (!take_over(size)) [[unlikely]] return false;
  } else if (!append(size)) [[unlikely]] {
    return false;
  }
  reply->body = body_.view();
  const bool ends = left_ == 0 && !more_segments_;
  if (!ends && !more_segments_ && left_ < kObjectHeader) [[unlikely]] {
    fail(DbStatus::Protocol, "the server's answer ends in the middle");
    return false;
  }
  reply->last = ends && !(format_ & dss::kChained);
  return true;
}

}  // namespace database::db2
