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

#include "Database/SqlServer/TdsAnswer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace database::sqlserver {

StringView sqlstate_of(uint32_t number) {
  switch (number) {
    case 515: case 547: case 2601: case 2627: return "23000";                    // NULL, a foreign key or check, duplicate keys
    case 208: case 3701: case 4902: return "42S02";                              // no such table
    case 207: return "42S22";                                                    // no such column
    case 2714: return "42S01";                                                   // exists already
    case 1913: return "42S11";
    case 102: case 105: case 156: case 170: case 229: case 230: case 262: case 2812: case 911: case 4060: return "42000";   // syntax, rights, procedures, databases
    case 1205: return "40001";                                                   // deadlock
    case 1222: return "HYT00";                                                   // waited too long for a lock
    case 18452: case 18456: case 18470: case 18486: case 18487: case 18488: return "28000";
    case 8152: case 2628: return "22001";                                        // text too long for its column
    case 8134: return "22012";                                                   // division by zero
    case 220: case 232: case 8115: return "22003";                               // out of range
    case 241: case 242: case 295: return "22007";                                // not a date
    case 245: case 8114: return "22018";                                         // not a number
    case 3902: case 3903: return "25000";                                        // no transaction
    default: return StringView();
  }
}

bool AnswerReader::read_name(uint64_t characters, String* out) {
  raw_.clear();
  out->clear();
  if (!in_.append_to(&raw_, characters * 2)) [[unlikely]] return false;
  if (util::append_utf8_from_utf16le(out, raw_.view())) return true;
  in_.fail_memory();
  return false;
}

DbStatus AnswerReader::read(StringView sql, DbResultList* all, UniquePointer<IResultSet>* last) {
  sql_ = sql;
  all_ = all;
  error_.clear();
  read_tokens();
  // The answer is over when the message is. But a server that was asked to stop says that it has, perhaps in a message of its own after an answer that was
  // finished already, and that has to be read before anything else can be sent.
  const bool complete = in_.ok() && done_ && !more_ && !acknowledged_ && !interrupted_;
  while (in_.attention_sent() && !acknowledged_ && (in_.ok() || in_.cut_short())) {
    current_.reset();
    in_.next_message();
    read_tokens();
  }
  current_.reset();

  if (!in_.ok()) [[unlikely]] {
    broken_ = true;
    const DbStatus status = in_.status();
    if (fatal_) error_.status = status;   // (the server said why it was going to hang up)
    else error_.set(status, in_.error_text());
    return status;
  }
  if (!complete && in_.attention_sent()) {
    if (in_.out_of_time()) {
      error_.set(DbStatus::Timeout, "the statement took longer than the time limit of the connection and was stopped");
      return DbStatus::Timeout;
    }
    error_.set(DbStatus::Cancelled, "the statement was cancelled");
    return DbStatus::Cancelled;
  }
  if (!done_ && !failed_ && !session_.logged_in && session_.sspi.size() != 0) return DbStatus::Ok;   // (a login that goes on)
  if (!done_) [[unlikely]] {
    broken_ = true;
    if (!failed_) error_.set(DbStatus::Protocol, "the server's answer has no end");
    return error_.status;
  }
  if (failed_) {
    broken_ = fatal_;
    return DbStatus::Server;
  }
  if (too_large_) [[unlikely]] {
    error_.set(DbStatus::TooLarge, "the answer is larger than the connection's limit");
    return DbStatus::TooLarge;
  }
  if (results_ == 0) {   // nothing but statements that have nothing to say
    UniquePointer<TextResultSet> result = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!result || !name_result(*result, 0, false, 0)) [[unlikely]] {
      error_.set(DbStatus::OutOfMemory, "out of memory");
      return DbStatus::OutOfMemory;
    }
    keep(util::move(result));
    if (!in_.ok()) [[unlikely]] {   // (the answer was read to its end all the same)
      error_.set(DbStatus::OutOfMemory, "out of memory");
      return DbStatus::OutOfMemory;
    }
  }
  if (last) *last = util::move(last_);
  return DbStatus::Ok;
}

void AnswerReader::read_tokens() {
  while (!in_.at_end()) {
    const uint8_t t = in_.get8();
    switch (t) {
      case token::kColumns: read_columns(); break;
      case token::kRow: read_row(columns_, false); break;
      case token::kNullRow: read_row(columns_, true); break;
      case token::kAltColumns: read_alternative_columns(); break;
      case token::kAltRow: read_alternative_row(); break;
      case token::kDone: case token::kDoneProcedure: case token::kDoneInProcedure: read_done(t); break;
      case token::kError: read_message(true); break;
      case token::kInfo: read_message(false); break;
      case token::kEnvironment: read_environment(); break;
      case token::kLoginAck: read_login_acknowledgement(); break;
      case token::kFeatureAck: read_features(); break;
      case token::kReturnStatus: in_.get32(); break;                     // what a procedure returned
      case token::kReturnValue: read_return_value(); break;
      case token::kTableName: case token::kColumnInfo: case token::kOrder: in_.skip(in_.get16()); break;   // which tables the columns are from, and the order of the rows
      case token::kSessionState: case token::kFederatedInfo: in_.skip(in_.get32()); break;
      case token::kSspi:
        session_.sspi.clear();
        in_.append_to(&session_.sspi, in_.get16());
        break;
      default: in_.fail_protocol("the server sent something that this driver does not know"); break;
    }
  }
}

void AnswerReader::read_columns() {
  finish(0, false, 0);   // (rows before these that had no end of their own)
  columns_.clear();
  const uint32_t count = in_.get16();
  if (count == 0xFFFF) return;   // no description
  for (uint32_t i = 0; i < count && in_.ok(); ++i) {
    Column column(allocator_);
    in_.skip(4 + 2);   // the number of a user's type, flags
    if (!read_type(in_, code_page_of(session_.collation), &column.type)) [[unlikely]] return;
    if (column.type.has_table_name())
      for (uint32_t parts = in_.get8(); parts && in_.ok(); --parts) skip_name(2);
    if (!read_name(in_.get8(), &column.name)) [[unlikely]] return;
    if (!columns_.push_back(util::move(column))) [[unlikely]] return in_.fail_memory();
  }
  after_alternative_ = false;
  if (in_.ok() && count && !too_large_) open_rows(columns_);
}

// Starts a result with these columns.
bool AnswerReader::open_rows(const List<Column>& columns) {
  current_ = UniquePointer<TextResultSet>::make(allocator_, allocator_);
  bool fits = static_cast<bool>(current_);
  for (const Column& c : columns) fits = fits && current_->add_column(c.name.view(), db_type_of(c.type));
  if (!fits) [[unlikely]] in_.fail_memory();
  return fits;
}

void AnswerReader::read_row(const List<Column>& columns, bool with_null_bits) {
  const uint64_t count = columns.count();
  if (count == 0) [[unlikely]] return in_.fail_protocol("the server sent a row without saying what is in it");
  nulls_.clear();
  if (with_null_bits && !in_.append_to(&nulls_, (count + 7) / 8)) [[unlikely]] return;
  if (current_ && !current_->begin_row()) [[unlikely]] return in_.fail_protocol("the server sent a row that does not match its description");
  for (uint64_t i = 0; i < count; ++i) {
    const TdsType& type = columns[i].type;
    if (with_null_bits && ((nulls_.view()[i / 8] >> (i % 8)) & 1)) {
      if (current_ && !current_->add_null()) [[unlikely]] return in_.fail_memory();
      continue;
    }
    if (!current_) {
      if (!skip_value(in_, type)) [[unlikely]] return;
      continue;
    }
    // (the bytes of a value may be twice as many as those of its text: UTF-16)
    const ValueRead got = read_value(in_, type, limit_ < (~uint64_t{0} >> 1) ? limit_ * 2 : limit_, &raw_);
    if (got == ValueRead::Failed) [[unlikely]] return;
    if (got == ValueRead::Null) {
      if (!current_->add_null()) [[unlikely]] return in_.fail_memory();
      continue;
    }
    if (got == ValueRead::Value) {
      text_.clear();
      const ValueText written = append_value(type, raw_.view(), &text_);
      if (written == ValueText::Malformed) [[unlikely]] return in_.fail_protocol("the server sent a value that does not fit its type");
      if (written != ValueText::Ok || !current_->add_cell(text_.view())) [[unlikely]] return in_.fail_memory();
    }
    if (got == ValueRead::TooLarge || current_->bytes_used() > limit_ - bytes_) {   // too much: keep reading (to stay in step with the server) and keep nothing
      too_large_ = true;
      current_.reset();
    }
  }
}

// The description of what COMPUTE gives: a number to know it by, the columns it groups by, then for each value what is computed, of which column, and its type.
void AnswerReader::read_alternative_columns() {
  static constexpr struct {
    uint8_t operation;
    char name[6];
  } kOperations[] = {{0x30, "stdev"}, {0x31, "stdvp"}, {0x32, "var"}, {0x33, "varp"}, {0x4B, "count"}, {0x4D, "sum"}, {0x4F, "avg"}, {0x51, "min"}, {0x52, "max"}};
  UniquePointer<Alternative> alternative = UniquePointer<Alternative>::make(allocator_, allocator_);
  if (!alternative) [[unlikely]] return in_.fail_memory();
  const uint32_t count = in_.get16();
  alternative->id = in_.get16();
  in_.skip(uint64_t{in_.get8()} * 2);
  for (uint32_t i = 0; i < count && in_.ok(); ++i) {
    Column column(allocator_);
    const uint8_t operation = in_.get8();
    in_.skip(2 + 4 + 2);   // the column, the number of a user's type, flags
    if (!read_type(in_, code_page_of(session_.collation), &column.type)) [[unlikely]] return;
    if (column.type.has_table_name())
      for (uint32_t parts = in_.get8(); parts && in_.ok(); --parts) skip_name(2);
    if (!read_name(in_.get8(), &column.name)) [[unlikely]] return;
    if (column.name.empty())
      for (const auto& o : kOperations)
        if (o.operation == operation && !column.name.assign(o.name)) [[unlikely]] return in_.fail_memory();
    if (!alternative->columns.push_back(util::move(column))) [[unlikely]] return in_.fail_memory();
  }
  if (in_.ok() && !alternatives_.push_back(util::move(alternative))) [[unlikely]] in_.fail_memory();
}

// A row of computed values, between rows of the query: a result of its own (as the server's tools show it), after which the rows go on in another.
void AnswerReader::read_alternative_row() {
  const uint32_t id = in_.get16();
  const Alternative* found = nullptr;
  for (const UniquePointer<Alternative>& a : alternatives_)
    if (a->id == id) found = a.get();   // (the latest: numbers are used again by the next query)
  if (!found) [[unlikely]] return in_.fail_protocol("the server sent a row without saying what is in it");
  finish(0, false, 0);
  after_alternative_ = false;
  if (!too_large_ && !open_rows(found->columns)) [[unlikely]] return;
  read_row(found->columns, false);
  if (!in_.ok()) [[unlikely]] return;
  finish(0, false, 0);
  if (too_large_ || !in_.ok() || !open_rows(columns_)) return;
  after_alternative_ = true;
}

void AnswerReader::read_message(bool is_error) {
  in_.get16();   // the length of it all
  const uint32_t number = in_.get32();
  const uint32_t state = in_.get8(), severity = in_.get8();
  String message(allocator_), procedure(allocator_);
  if (!read_name(in_.get16(), &message) || !skip_name(1) || !read_name(in_.get8(), &procedure)) [[unlikely]] return;
  const uint32_t line = in_.get32();
  if (!in_.ok()) [[unlikely]] return;
  if (is_error && severity >= 20) fatal_ = true;   // (the server hangs up after these)
  bool fits = true;
  if (is_error && !failed_) {
    failed_ = true;
    error_number_ = number;
    error_.set(DbStatus::Server, message.empty() ? StringView("the server reported an error") : message.view());
    error_.sqlstate.assign(sqlstate_of(number));
    String& d = error_.detail;
    fits = d.append("Msg ") && d.append_uint(number) && d.append(", Level ") && d.append_uint(severity) && d.append(", State ") && d.append_uint(state) &&
           (procedure.empty() || (d.append(", Procedure ") && d.append(procedure.view()))) && d.append(", Line ") && d.append_uint(line);
  } else if (messages_.size() < kMaxMessages && (is_error || (number != 5701 && number != 5703))) {   // (5701 and 5703 only repeat that the database or language is another now)
    fits = messages_.append(message.view()) && messages_.push_back('\n');
  }
  if (!fits) [[unlikely]] in_.fail_memory();
}

void AnswerReader::read_done(uint8_t t) {
  const uint32_t status = in_.get16(), command = in_.get16();
  const uint64_t count = in_.get64();
  if (!in_.ok()) [[unlikely]] return;
  done_ = true;
  more_ = (status & done::kMore) != 0;
  if (status & done::kAttention) acknowledged_ = true;
  // A statement that the attention stopped ends like one that failed, but without an error that says why; the acknowledgement follows in a message of its own.
  if ((status & done::kError) && !failed_ && in_.attention_sent()) interrupted_ = true;
  if (too_large_ || (status & (done::kError | done::kServerError))) {
    current_.reset();   // what there is of it is not an answer
    if ((status & done::kServerError) && !failed_) {
      failed_ = fatal_ = true;
      error_.set(DbStatus::Server, "the server stopped the statement because of a severe error");
    }
    return;
  }
  const bool has_count = (status & done::kCount) != 0;
  if (!current_ && has_count && t != token::kDoneProcedure) {
    current_ = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!current_) [[unlikely]] return in_.fail_memory();
  }
  finish(command, has_count, count);
}

// "SELECT 3", "INSERT 1", "CREATE TABLE": what was done, and to how many rows.
bool AnswerReader::name_result(TextResultSet& result, uint32_t command, bool has_count, uint64_t count) {
  StringView known;
  switch (command) {
    case 0xC1: known = "SELECT"; break;
    case 0xC3: known = "INSERT"; break;
    case 0xC4: known = "DELETE"; break;
    case 0xC5: known = "UPDATE"; break;
    case 0x117: known = "MERGE"; break;
    default:
      if (result.column_count()) known = "SELECT";
      break;
  }
  text_.clear();
  if (known.empty() ? !append_statement_name(&text_, sql_) : !text_.append(known)) [[unlikely]] return false;
  if (has_count && ((!text_.empty() && !text_.push_back(' ')) || !text_.append_uint(count))) [[unlikely]] return false;
  result.set_command(text_.view(), has_count ? count : 0);
  return true;
}

// The rows being read are complete.
void AnswerReader::finish(uint32_t command, bool has_count, uint64_t count) {
  if (!current_) return;
  if (after_alternative_) {
    has_count = false;   // (the count is of all the parts)
    if (current_->row_count() == 0) return current_.reset();
  }
  const bool rows = current_->column_count() != 0;
  if (!name_result(*current_, command, has_count || rows, has_count ? count : current_->row_count())) [[unlikely]] return in_.fail_memory();
  keep(util::move(current_));
}

void AnswerReader::keep(UniquePointer<TextResultSet> result) {
  ++results_;
  if (all_) {
    bytes_ += result->bytes_used() + kResultCost;
    if (bytes_ > limit_) [[unlikely]] {
      bytes_ = limit_;
      too_large_ = true;
      return;
    }
    if (!all_->push_back(UniquePointer<IResultSet>(util::move(result)))) [[unlikely]] in_.fail_memory();
    return;
  }
  last_ = util::move(result);
}

void AnswerReader::read_environment() {
  raw_.clear();
  if (!in_.append_to(&raw_, in_.get16())) [[unlikely]] return;
  ByteReader r(raw_.view());
  bool fits = true;
  const uint8_t what = r.u8();
  if (what == environment::kRouting) {
    r.skip(2);
    const uint8_t protocol = r.u8();   // 0: TCP
    const uint16_t port = r.le16();
    const ConstByteView host = r.take(uint64_t{r.le16()} * 2);
    if (!r.ok() || protocol != 0 || port == 0 || host.empty()) [[unlikely]] return in_.fail_protocol("the server sent us to a server that cannot be");
    session_.route_host.clear();
    session_.route_port = port;
    if (!util::append_utf8_from_utf16le(&session_.route_host, host)) [[unlikely]] in_.fail_memory();
    return;
  }
  const uint8_t length = r.u8();
  switch (what) {
    case environment::kDatabase:
    case environment::kPacketSize: {
      const ConstByteView value = r.take(uint64_t{length} * 2);
      text_.clear();
      fits = util::append_utf8_from_utf16le(&text_, value);
      if (!r.ok() || !fits) break;
      if (what == environment::kDatabase) {
        fits = session_.database.assign(text_.view());
        break;
      }
      uint32_t size = 0;
      for (const char c : text_.view()) size = c >= '0' && c <= '9' && size < 100000 ? size * 10 + static_cast<uint32_t>(c - '0') : 100000;
      if (size < kMinPacketSize || size > kMaxPacketSize) [[unlikely]] return in_.fail_protocol("the server wants packets of an impossible size");
      in_.set_packet_size(size);
      break;
    }
    case environment::kCollation:
      if (length == sizeof session_.collation.bytes) r.read_into(ByteView(session_.collation.bytes));
      break;
    case environment::kBeginTransaction:
      if (length == 8) session_.transaction = r.le64();
      break;
    case environment::kCommitTransaction:
    case environment::kRollbackTransaction:
    case environment::kTransactionEnded: session_.transaction = 0; break;
    default: break;   // the language, mirrors, distributed transactions, ...: nothing that matters here
  }
  if (!fits) [[unlikely]] return in_.fail_memory();
  if (!r.ok()) [[unlikely]] in_.fail_protocol("the server sent a change of the session that cannot be read");
}

void AnswerReader::read_login_acknowledgement() {
  in_.get16();
  in_.get8();   // which kind of SQL
  for (uint32_t i = 0; i < 4; ++i) session_.protocol = (session_.protocol << 8) | in_.get8();   // (this one is big endian)
  if (!skip_name(1)) [[unlikely]] return;   // "Microsoft SQL Server"
  uint8_t v[4] = {};
  if (!in_.read(ByteView(v))) [[unlikely]] return;
  session_.major = v[0];
  String& s = session_.version;
  s.clear();
  if (!s.append_uint(v[0]) || !s.push_back('.') || !s.append_uint(v[1]) || !s.push_back('.') || !s.append_uint((uint32_t{v[2]} << 8) | v[3])) [[unlikely]] return in_.fail_memory();
  session_.logged_in = true;
}

void AnswerReader::read_features() {
  for (uint8_t feature; (feature = in_.get8()) != 0xFF && in_.ok();) {
    const uint32_t length = in_.get32();
    if (feature == 0x0A && length == 1) session_.utf8 = in_.get8() != 0;
    else in_.skip(length);
  }
}

// An output parameter of a procedure: this driver sends none, so there is nobody to give it to.
void AnswerReader::read_return_value() {
  in_.get16();
  if (!skip_name(1)) [[unlikely]] return;
  in_.skip(1 + 4 + 2);
  TdsType type;
  if (read_type(in_, code_page_of(session_.collation), &type)) (void)skip_value(in_, type);
}

}  // namespace database::sqlserver
