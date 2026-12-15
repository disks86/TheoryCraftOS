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

// The protocol Redis and Valkey speak (RESP, versions 2 and 3): a command is an array of byte strings, an answer is one value, which may hold other values. Each
// value is a line with a type character and either the value itself or how many bytes or values follow.
#pragma once
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace database::redis {

enum class ReplyType : uint8_t {
  Status,      // +OK
  Error,       // -ERR ... (or a long one: !)
  Integer, Bulk, Null, Double, Boolean, BigNumber,
  Verbatim,    // text meant for a person (INFO)
  Array, Map, Set,
  Push,        // not an answer: the server tells something by itself
};

// Appends one command.
[[nodiscard]] bool append_command(ByteBuffer* out, ArrayView<const StringView> words);

// An answer, kept flat: the values in the order they came, each followed by the ones inside it.
class Reply {
 public:
  explicit Reply(allocators::IAllocator& allocator) : nodes_(allocator), text_(allocator) {}
  void clear() {
    nodes_.clear();
    text_.clear();
  }
  bool empty() const { return nodes_.count() == 0; }
  uint64_t bytes_used() const { return text_.size() + nodes_.count() * sizeof(Node); }

 private:
  friend class ReplyRef;
  friend class ReplyParser;
  struct Node {
    uint64_t offset = 0, length = 0;   // the value's text in text_
    uint32_t end = 0;                  // the index behind everything inside this value
    uint32_t count = 0;                // how many values are directly inside (a map's fields and values each count)
    ReplyType type = ReplyType::Null;
  };
  List<Node> nodes_;
  ByteBuffer text_;
};

// One value of an answer. Valid as long as the Reply is not changed.
class ReplyRef {
 public:
  ReplyRef() = default;
  explicit ReplyRef(const Reply& reply, uint32_t index = 0) : reply_(&reply), index_(index) {}

  ReplyType type() const { return node().type; }
  // The text of anything that does not hold other values: "OK", "42", the bytes of a string, "true" and "false".
  StringView text() const { return StringView(reply_->text_.view().subview(node().offset, node().length)); }
  uint32_t count() const { return node().count; }
  bool is_null() const { return type() == ReplyType::Null; }
  bool is_container() const { return type() >= ReplyType::Array; }
  bool is_list() const { return type() == ReplyType::Array || type() == ReplyType::Set || type() == ReplyType::Push; }

 private:
  friend class ReplyItems;
  const Reply::Node& node() const { return reply_->nodes_[index_]; }
  const Reply* reply_ = nullptr;
  uint32_t index_ = 0;
};

// Goes through the values directly inside another: for (ReplyItems items(r); items.next(&item);) ...
class ReplyItems {
 public:
  explicit ReplyItems(const ReplyRef& parent) : reply_(parent.reply_), at_(parent.index_ + 1), end_(parent.node().end) {}
  bool next(ReplyRef* item) {
    if (at_ >= end_) return false;
    *item = ReplyRef(*reply_, at_);
    at_ = item->node().end;
    return true;
  }

 private:
  const Reply* reply_;
  uint32_t at_, end_;
};

// Puts an answer together from bytes as they arrive, however they are cut. Takes everything RESP2 and RESP3 have, strings and arrays sent without saying
// their size first included; attributes (what a server may say about a value) are skipped.
class ReplyParser {
 public:
  enum class Result : uint8_t { More, Done, Bad, NoMemory };
  static constexpr uint32_t kMaxDepth = 32;                    // how deep values may be inside each other
  static constexpr uint64_t kMaxLine = 1u << 20;               // the longest line
  static constexpr int64_t kMaxBulk = int64_t{1} << 32;        // the longest string (Redis itself stops at 512 MB unless told otherwise)

  // An answer that takes more than `limit` bytes is read to its end but not kept: see too_large().
  ReplyParser(allocators::IAllocator& allocator, uint64_t limit) : reply_(allocator), line_(allocator), limit_(limit) {}

  void start();
  // Takes bytes from the front of `data`; `*used` is how many. Done: the answer is complete and reply() has it.
  [[nodiscard]] Result feed(ConstByteView data, uint64_t* used);
  const Reply& reply() const { return reply_; }
  bool too_large() const { return too_large_; }
  // Why the last feed() was Bad.
  const char* problem() const { return problem_; }

 private:
  struct Frame {
    uint64_t left = 0;        // values still to come
    uint64_t text_start = 0;
    uint32_t node = 0;
    uint32_t count = 0;
    bool streamed = false;    // until a "." line
    bool attribute = false;
  };
  enum class State : uint8_t { Line, Bytes, BytesEnd };

  Result bad(const char* why) {
    problem_ = why;
    return Result::Bad;
  }
  Result take_line();
  Result open(ReplyType type, uint64_t values, bool streamed, bool attribute);
  // A value is complete: closes what it completes.
  Result value_done();
  Result finish_bytes();
  // Notes a new value (its text follows through keep()).
  bool add_node(ReplyType type);
  bool keep(ConstByteView text);
  Result leaf(ReplyType type, StringView text);
  void check_limit();

  Reply reply_;
  String line_;
  uint64_t limit_;
  Frame frames_[kMaxDepth];
  uint32_t depth_ = 0;
  State state_ = State::Line;
  ReplyType bytes_type_ = ReplyType::Bulk;
  uint64_t bytes_left_ = 0;
  bool chunked_ = false;      // a string in pieces (";5")
  bool too_large_ = false;
  const char* problem_ = "";
};

}  // namespace database::redis
