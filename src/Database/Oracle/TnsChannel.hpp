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
// The packets between a client and an Oracle server, and the integers and byte strings in the messages they carry.
//
// A message may go over any number of packets. While one is read the server can break it off with a marker packet (it does when a statement fails in the middle
// of something, or when it was asked to stop): both sides then throw away what is underway, and an error message follows. interrupted() tells of that.
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "Database/Oracle/OracleProtocol.hpp"
#include "Stream/IStream.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace database {
class IConnection;
}

namespace database::oracle {

// Puts a message together. ok() is false once memory ran out.
class MessageWriter {
 public:
  explicit MessageWriter(ByteBuffer* out) : out_(*out) {}
  bool ok() const { return ok_; }

  MessageWriter& u8(uint8_t v) { return keep(out_.put8(v)); }
  MessageWriter& be16(uint32_t v) { return u8(static_cast<uint8_t>(v >> 8)).u8(static_cast<uint8_t>(v)); }
  MessageWriter& be32(uint32_t v) { return be16(v >> 16).be16(v); }
  MessageWriter& le16(uint32_t v) { return keep(out_.put16(v)); }
  MessageWriter& zeros(uint32_t count) { return keep(out_.put_zeros(count)); }
  MessageWriter& raw(ConstByteView bytes) { return keep(out_.append(bytes)); }
  MessageWriter& raw(StringView text) { return raw(text.bytes()); }
  // A whole number: how many bytes it takes, then those, the highest first. (Two, four and eight byte fields are all written like this.)
  MessageWriter& number(uint64_t v);
  // Bytes with their length in front; long ones in chunks. No bytes at all are NULL.
  MessageWriter& bytes(ConstByteView v);
  MessageWriter& bytes(StringView text) { return bytes(text.bytes()); }
  // The same with the length as a number before it.
  MessageWriter& counted(ConstByteView v) {
    number(v.size());
    return v.empty() ? *this : bytes(v);
  }
  MessageWriter& counted(StringView text) { return counted(text.bytes()); }

 private:
  MessageWriter& keep(bool fitted) {
    ok_ = fitted && ok_;
    return *this;
  }
  ByteBuffer& out_;
  bool ok_ = true;
};

enum class Piece : uint8_t { Null, Value, TooLarge, Failed };

class TnsChannel {
 public:
  static constexpr uint32_t kGraceMs = 5000;   // how long a server may take to stop when asked to

  TnsChannel(allocators::IAllocator& allocator, UniquePointer<stream::IStream> stream) : stream_(util::move(stream)), packet_(allocator), out_(allocator) {}

  // --- The state. The first failure stays until the next message is sent.
  bool ok() const { return status_ == DbStatus::Ok && !interrupted_; }
  DbStatus status() const { return status_; }
  StringView error_text() const { return error_text_; }
  void fail(DbStatus status, StringView text);
  void fail_protocol(StringView text = "the server sent something that makes no sense") { fail(DbStatus::Protocol, text); }
  void fail_memory() { fail(DbStatus::OutOfMemory, "out of memory"); }
  // The server broke off what it was sending. What comes next is a new message.
  bool interrupted() const { return interrupted_; }
  void go_on() { interrupted_ = false; }
  bool out_of_time() const { return out_of_time_; }       // the server was asked to stop because it took too long
  bool asked_to_stop() const { return asked_to_stop_; }   // (for that or because of IConnection::request_cancel)
  bool stopped() const { return stopped_; }               // it did break something off since
  void close() { (void)stream_->close(); }

  // --- While connecting
  UniquePointer<stream::IStream>& stream() { return stream_; }
  void use_long_lengths(uint32_t packet_size) {
    long_lengths_ = true;
    packet_size_ = packet_size < 512 ? 512 : packet_size > kMaxPacket ? kMaxPacket : packet_size;
  }
  void expect_end_of_response(bool expect) { end_of_response_ = expect; }
  bool send_packet(uint8_t type, uint8_t flags, ConstByteView body, uint32_t timeout_ms);
  // The next packet, whatever it is.
  bool read_packet();
  uint8_t packet_type() const { return type_; }
  uint8_t packet_flags() const { return flags_; }
  ConstByteView packet_body() const { return packet_.view(); }

  // --- Messages
  bool send(ConstByteView body, uint32_t timeout_ms, uint16_t data_flags = 0);
  // Waits at most `timeout_ms` at a time. With `cancel` the server is asked to stop then, and whenever that says so; the answer goes on until it has.
  void start_answer(uint32_t timeout_ms, const IConnection* cancel);
  // The client had to say something in the middle of an answer, which goes on in packets that are still to come.
  void continue_answer() {
    packet_.clear();
    position_ = 0;
    last_packet_ = false;
  }
  // Is everything of an answer read whose end the packets show?
  bool at_end() const { return last_packet_ && position_ == packet_.size(); }

  uint8_t get8();
  // The next byte, which stays to be read.
  uint8_t peek8() {
    if ((position_ == packet_.size() && !fill()) || !ok()) [[unlikely]] return 0;
    return packet_.view()[position_];
  }
  uint16_t be16() { return static_cast<uint16_t>(fixed(2, true)); }
  uint16_t le16() { return static_cast<uint16_t>(fixed(2, false)); }
  uint16_t ub2() { return static_cast<uint16_t>(number(2)); }
  uint32_t ub4() { return static_cast<uint32_t>(number(4)); }
  uint64_t ub8() { return number(8); }
  int64_t signed_number();
  void skip_number() { (void)signed_number(); }
  void skip_numbers(uint32_t count) {
    for (uint32_t i = 0; i < count && ok(); ++i) skip_number();
  }
  bool skip(uint64_t count);
  bool read(ByteView out);
  // Appends bytes that have their length in front (see MessageWriter::bytes()) to `out`, or goes over them when `out` is nullptr or they are more than `limit`.
  Piece bytes(ByteBuffer* out, uint64_t limit);
  void skip_bytes() { (void)bytes(nullptr, 0); }
  // The same with a number before it, which is 0 when nothing follows.
  Piece counted(ByteBuffer* out, uint64_t limit) { return ub4() ? bytes(out, limit) : ok() ? Piece::Null : Piece::Failed; }
  void skip_counted() { (void)counted(nullptr, 0); }
  bool text(String* out);           // bytes() as text, at most kMaxText of it
  bool counted_text(String* out);

 private:
  static constexpr uint64_t kMaxText = 1u << 20;

  uint64_t number(uint32_t most);
  uint64_t fixed(uint32_t count, bool big_endian);
  bool fill();
  bool read_stream(ByteView out);
  bool waiting();
  bool send_marker(uint8_t type);
  bool handle_marker();
  bool handle_control();
  bool append_to(ByteBuffer* out, uint64_t count);
  ConstByteView rest() const { return packet_.view().subview(position_); }

  UniquePointer<stream::IStream> stream_;
  ByteBuffer packet_;        // the body of the one being read
  ByteBuffer out_;
  uint64_t position_ = 0;
  uint32_t packet_size_ = kSduSize;
  uint32_t timeout_ms_ = stream::kInfiniteTimeout, waited_ms_ = 0;
  const IConnection* cancel_ = nullptr;
  StringView error_text_;    // (always a literal)
  DbStatus status_ = DbStatus::Ok;
  uint8_t type_ = 0, flags_ = 0;
  bool long_lengths_ = false, end_of_response_ = false;
  bool last_packet_ = false, interrupted_ = false, asked_to_stop_ = false, out_of_time_ = false, stopped_ = false;
};

}  // namespace database::oracle
