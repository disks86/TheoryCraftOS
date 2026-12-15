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

// The segments of a conversation with Db2. A DrdaRequest is a chain of commands with what belongs to them, cut into segments; a DrdaChannel sends it and
// gives the objects of the server's answers one after the other, however they were cut. While it waits for the server it looks whether the statement is to be
// stopped, or has taken too long, and then has the server told so (by an IInterrupter: Db2 takes that only on another connection).
#pragma once
#include "Database/Db2/DrdaProtocol.hpp"
#include "Database/IConnection.hpp"
#include "Stream/IStream.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace database::db2 {

// What is sent: commands, each followed by its objects. A failure to get memory is kept until it is asked for (ok()).
//
//   request.clear();
//   request.command(cp::kPrpSqlStt);
//   request.bytes(cp::kPkgNamCsn, package);
//   request.object(cp::kSqlStt);
//   request.raw(statement);
class DrdaRequest {
 public:
  explicit DrdaRequest(allocators::IAllocator& allocator) : out_(allocator), body_(allocator) {}

  allocators::IAllocator& allocator() const { return body_.allocator(); }
  // Forgets everything. The commands are numbered from `first`.
  void clear(uint16_t first = 1);
  // Also overwrites what was in it (a password).
  void wipe();
  void command(uint16_t code_point) { start(dss::kCommand, code_point); }
  // An object that belongs to the command before it.
  void object(uint16_t code_point) { start(dss::kObject, code_point); }

  // --- Parameters of the command
  void flag(uint16_t code_point, uint8_t value) { bytes(code_point, ConstByteView(&value, 1)); }
  void number16(uint16_t code_point, uint32_t value);
  void number32(uint16_t code_point, uint32_t value);
  void number64(uint16_t code_point, uint64_t value);
  void bytes(uint16_t code_point, ConstByteView value);

  // --- The content as it is
  void raw(ConstByteView value) { ok_ = body_.append(value) && ok_; }
  void raw8(uint8_t value) { raw(ConstByteView(&value, 1)); }
  void raw16(uint32_t value);
  void raw32(uint32_t value);
  void raw64(uint64_t value);
  // Starts an object inside of this one; give what it returns to end_inner().
  uint64_t begin_inner(uint16_t code_point);
  void end_inner(uint64_t at);

  void fail() { ok_ = false; }
  // Closes the last object. False when memory ran out, or an object inside of another is too long.
  [[nodiscard]] bool finish();
  ConstByteView view() const { return out_.view(); }
  uint16_t first_number() const { return first_; }
  uint16_t last_number() const { return number_; }

 private:
  void start(uint8_t kind, uint16_t code_point);
  void close();

  ByteBuffer out_;              // whole segments
  ByteBuffer body_;             // the content of the object that is being written
  uint16_t code_point_ = 0;     // which that is; 0: none
  uint8_t kind_ = 0;
  uint16_t first_ = 1, number_ = 0;
  uint64_t last_header_ = 0;    // where the last segment in out_ starts, for saying that another follows
  bool has_segment_ = false;
  bool ok_ = true;
};

// Tells the server to stop what it does for a connection.
class IInterrupter {
 public:
  // False when the server could not be told.
  virtual bool interrupt() = 0;

 protected:
  constexpr IInterrupter() = default;
  ~IInterrupter() = default;
};

// An object of an answer.
struct DrdaReply {
  uint16_t code_point = 0;
  uint16_t number = 0;       // of the command it answers
  uint8_t kind = 0;          // dss::kReply or kObject
  bool last = false;         // the chain of segments ends with it
  bool too_large = false;    // longer than the limit: the content was read over
  ConstByteView body;        // until the next call
};

class DrdaChannel {
 public:
  static constexpr uint32_t kInterruptGraceMs = 5000;   // how long a server may take to stop a statement

  DrdaChannel(allocators::IAllocator& allocator, UniquePointer<stream::IStream> stream) : stream_(util::move(stream)), body_(allocator) {}
  void close() {
    if (stream_) stream_->close();
  }

  [[nodiscard]] bool send(const DrdaRequest& request, uint32_t timeout_ms);
  // Get ready for the answer. The server may take `timeout_ms` over each part of it. With a connection, it is interrupted when its cancel_requested() is true
  // and when the time is over; without one, running out of time breaks the connection. `limit`: the longest content that is kept.
  void start_answer(uint32_t timeout_ms, uint64_t limit, const IConnection* cancel, IInterrupter* interrupter);
  // Reads the next object. False when that failed.
  [[nodiscard]] bool read(DrdaReply* reply);

  bool ok() const { return status_ == DbStatus::Ok; }
  DbStatus status() const { return status_; }
  StringView error_text() const { return error_text_; }
  // The caller found something wrong in what it read. The first failure counts. `text` must be a literal.
  void fail(DbStatus status, StringView text);

  bool interrupted() const { return interrupted_; }
  bool out_of_time() const { return out_of_time_; }   // it was interrupted for that

 private:
  bool read_stream(ByteView out);
  bool waiting();
  bool next_segment();
  // Reads `out.size()` bytes of the DSS, or over `count` of them.
  bool take(ByteView out);
  bool take_over(uint64_t count);
  bool append(uint64_t count);

  UniquePointer<stream::IStream> stream_;
  ByteBuffer body_;
  DbStatus status_ = DbStatus::Ok;
  StringView error_text_;

  // The DSS that is being read.
  uint8_t format_ = 0;
  uint16_t number_ = 0;
  uint32_t left_ = 0;            // of this segment of it
  bool more_segments_ = false;   // it goes on in another segment

  const IConnection* cancel_ = nullptr;
  IInterrupter* interrupter_ = nullptr;
  uint64_t limit_ = 0;
  uint32_t timeout_ms_ = 0, waited_ms_ = 0;
  bool interrupted_ = false, out_of_time_ = false;
};

}  // namespace database::db2
