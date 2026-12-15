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
// The statements a person types for MongoDB: the calls of its shell (db.orders.find({total: {$gt: 5}}).sort({_id: -1})), "show dbs", "use shop", and plain JSON
// commands ({"ping": 1}). This is not JavaScript: there are no variables, functions or arithmetic, only calls with written out values.
//
// Values are written as in JavaScript (names without quotes, 'single' or "double" or `back` quotes, commas at the end, comments, /regular expressions/) with the shell's
// own: ObjectId("..."), ISODate("..."), new Date(...), NumberInt/Int32, NumberLong/Long, NumberDecimal/Decimal128, Double, UUID, BinData, HexData, Timestamp,
// Code, DBRef, RegExp, MinKey, MaxKey. What MongoDB's tools write ({"$oid": "..."}, {"$date": "..."}) is read back as what it stands for. A whole number that fits
// is a 32 bit integer, else a 64 bit one; one with a point or an exponent is a double (so 5.0 is, where the shell would make an integer of it).
#pragma once
#include "Crypto/Random.hpp"
#include "Database/Mongo/Bson.hpp"

namespace database::mongo {

// What values that are made up when a statement runs are made from.
struct MongoClock {
  bool known = false;                  // is `now` the time? (A statement with new Date() wants it.)
  int64_t now = 0;                     // milliseconds since 1970
  crypto::IRandom* random = nullptr;   // for ObjectId()
};
// A new ObjectId: the seconds of `clock.now`, then random bytes. False without random numbers.
[[nodiscard]] bool new_object_id(const MongoClock& clock, uint8_t out[12]);

// One statement taken apart.
struct MongoStatement {
  enum class Kind : uint8_t {
    Calls,      // db.collection.find(...).limit(5), or db.stats() with no collection
    Show,       // show <name>
    Use,        // use <name>
    Current,    // db
    Command,    // {...}: the first argument
  };
  struct Call {
    String name;
    uint64_t begin = 0, end = 0;   // its arguments: an array document in `arguments`
  };
  explicit MongoStatement(allocators::IAllocator& allocator) : name(allocator), database(allocator), collection(allocator), calls(allocator), arguments(allocator) {}
  void clear();
  // The arguments of a call (or of the Command) as an array.
  BsonValue arguments_of(const Call& call) const { return BsonValue{BsonType::Array, arguments.view().subview(call.begin, call.end - call.begin)}; }
  BsonValue command() const { return calls.count() ? arguments_of(calls[0]) : BsonValue(); }

  Kind kind = Kind::Calls;
  String name;         // of Show and Use
  String database;     // of db.getSiblingDB("..."), or ""
  String collection;   // "" for a call on the database
  List<Call> calls;
  ByteBuffer arguments;
};

// Takes the statements of a text one after the other.
class MongoParser {
 public:
  enum class Result : uint8_t { Statement, End, Bad, WantsTime, NoMemory };

  // A ? where a value is wanted stands for the next of `params`.
  MongoParser(allocators::IAllocator& allocator, StringView text, ArrayView<const DbParam> params) : allocator_(allocator), text_(text), params_(params), error_(allocator), open_(allocator) {}

  // The next statement. WantsTime: it needs the time and `clock` does not know it; call again with one that does.
  [[nodiscard]] Result next(const MongoClock& clock, MongoStatement* out);
  // What is wrong, and where: "expected ':' after a name (line 2, column 7)".
  StringView error() const { return error_.view(); }
  uint64_t params_used() const { return next_param_; }

 private:
  // A list, document or the arguments of a call that is being read.
  struct Level {
    uint64_t type_at = 0, start = 0;
    uint32_t index = 0;
    char close = 0;
    bool array = false, after_value = false;
  };

  bool bad(StringView why);
  bool no_memory() {
    memory_ = false;
    return false;
  }
  bool at_end() const { return at_ >= text_.size(); }
  char peek(uint64_t ahead = 0) const { return text_.size() - at_ > ahead ? text_[at_ + ahead] : '\0'; }
  bool take(char c) {
    if (at_end() || text_[at_] != c) return false;
    ++at_;
    return true;
  }
  // Skips blanks and comments; *line (may be nullptr) says whether a line ended in them.
  void skip_space(bool* line = nullptr);
  StringView word();   // a name ("" if there is none here)

  bool statement(MongoStatement* out);
  bool calls(MongoStatement* out);
  bool one_call(StringView name, MongoStatement* out);
  bool path_part(String* part, bool* bracket);
  bool rest_of_line(String* out);
  // Reads values up to `close` into an array document at the end of `out`; with close 0 exactly one value.
  bool values(char close, ByteBuffer* out);
  bool key(ByteBuffer* out);
  bool scalar(ByteBuffer* out, uint64_t type_at);
  bool number(ByteBuffer* out, uint64_t type_at);
  bool quoted(String* out);
  bool escape(String* out);
  bool regex(ByteBuffer* out, uint64_t type_at);
  bool named(StringView name, ByteBuffer* out, uint64_t type_at);
  bool constructed(StringView name, ByteBuffer* out, uint64_t type_at);
  bool parameter(ByteBuffer* out, uint64_t type_at);
  bool date(const BsonValue& arguments, int64_t* ms);
  // {"$oid": "..."} and its like become what they stand for.
  bool unwrap(ByteBuffer* out, uint64_t type_at, uint64_t start);
  // Writes a value whose type byte is at `type_at`.
  bool put(ByteBuffer* out, uint64_t type_at, BsonType type, ConstByteView bytes);
  bool put_text(ByteBuffer* out, uint64_t type_at, BsonType type, StringView text);
  bool put_int64(ByteBuffer* out, uint64_t type_at, BsonType type, int64_t value);
  bool put_int(ByteBuffer* out, uint64_t type_at, int64_t value);   // an Int32 if it fits
  bool put_double(ByteBuffer* out, uint64_t type_at, double value);
  bool put_binary(ByteBuffer* out, uint64_t type_at, uint8_t subtype, ConstByteView bytes);
  bool put_decimal(ByteBuffer* out, uint64_t type_at, StringView text);
  bool put_regex(ByteBuffer* out, uint64_t type_at, StringView pattern, StringView options);

  allocators::IAllocator& allocator_;
  StringView text_;
  ArrayView<const DbParam> params_;
  String error_;
  List<Level> open_;          // what is being read, the innermost last
  MongoClock clock_;
  uint64_t at_ = 0, next_param_ = 0;
  uint32_t constructors_ = 0;   // how deep constructors are inside each other: Date(NumberLong(5))
  bool memory_ = true, wants_time_ = false;
};

}  // namespace database::mongo
