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

// The packets of a conversation with SQL Server: sends messages cut into packets, and gives the bytes of the server's answer as one run of them whatever
// packets they came in. While it waits for the server it looks whether the statement is to be stopped, or has taken too long, and then sends the server an
// "attention": the server stops and says so (a DONE token with the attention bit), and the connection goes on from there.
#pragma once
#include "Database/IConnection.hpp"
#include "Stream/IStream.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace database::sqlserver {

class TdsChannel {
 public:
  static constexpr uint32_t kAttentionGraceMs = 5000;   // how long a server may take to stop a statement that has run out of time

  TdsChannel(allocators::IAllocator& allocator, UniquePointer<stream::IStream> stream) : stream_(util::move(stream)), out_(allocator), packet_(allocator) {}

  // The stream, for starting TLS on it.
  UniquePointer<stream::IStream>& stream() { return stream_; }
  void set_packet_size(uint32_t size) { packet_size_ = size; }
  uint32_t packet_size() const { return packet_size_; }
  void close() {
    if (stream_) stream_->close();
  }

  // Sends one message. False if the connection broke (see status()).
  [[nodiscard]] bool send(uint8_t type, ConstByteView body, uint32_t timeout_ms);

  // --- Reading an answer
  // Get ready for the answer to what was sent. The server may take `timeout_ms` over each part of it. With a connection, attentions are sent when its
  // cancel_requested() is true and when the time is over; without one, running out of time breaks the connection.
  void start_answer(uint32_t timeout_ms, const IConnection* cancel);
  // Goes on to the next message of the server (after an attention: what the server was saying ends, and its confirmation may come by itself).
  void next_message();
  // The message is read to its end. (Reads the next packet if need be.) Also true when reading failed.
  bool at_end();

  // Whether everything so far could be read. After a failure every read gives zeros.
  bool ok() const { return status_ == DbStatus::Ok; }
  DbStatus status() const { return status_; }
  StringView error_text() const { return error_text_; }
  // The failure was only that the message ended in the middle of something.
  bool cut_short() const { return cut_short_; }
  // The caller found something wrong in what it read. The first failure counts. `text` must be a literal.
  void fail(DbStatus status, StringView text);
  void fail_protocol(StringView text) { fail(DbStatus::Protocol, text); }
  void fail_memory() { fail(DbStatus::OutOfMemory, "out of memory"); }

  bool attention_sent() const { return attention_; }
  bool out_of_time() const { return out_of_time_; }   // the attention was for that

  uint8_t get8() { return static_cast<uint8_t>(number(1)); }
  uint32_t get16() { return static_cast<uint32_t>(number(2)); }
  uint32_t get32() { return static_cast<uint32_t>(number(4)); }
  uint64_t get64() { return number(8); }
  bool read(ByteView out);
  bool skip(uint64_t count);
  // Appends the next `count` bytes to `out`. (What a length says does not cost memory until the bytes are there.)
  bool append_to(ByteBuffer* out, uint64_t count);

 private:
  uint64_t number(uint32_t bytes);
  // Makes sure that there is something left in the packet; false at the end of the message and after a failure.
  bool fill();
  bool read_stream(ByteView out);
  bool waiting();
  bool send_attention();
  // Fails because the message has no more bytes.
  void ended_early();
  ConstByteView rest() const { return packet_.view().subview(position_); }

  UniquePointer<stream::IStream> stream_;
  ByteBuffer out_, packet_;
  uint64_t position_ = 0;       // in packet_
  uint32_t packet_size_ = 4096;
  bool last_packet_ = false;    // packet_ ends the message
  DbStatus status_ = DbStatus::Ok;
  StringView error_text_;
  bool cut_short_ = false;

  const IConnection* cancel_ = nullptr;
  uint32_t timeout_ms_ = 0, waited_ms_ = 0;
  bool attention_ = false, out_of_time_ = false;
};

}  // namespace database::sqlserver
