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
#include "Database/Oracle/OracleAnswer.hpp"
#include "Database/Oracle/OracleJson.hpp"
#include "Utility/ByteStream.hpp"

namespace database::oracle {

bool is_large(uint8_t type) { return type == type::kClob || type == type::kBlob || type == type::kJson || type == type::kVector; }

DbType db_type_of(const Column& c) {
  switch (c.type) {
    case type::kNumber: return c.scale == 0 && c.precision > 0 && c.precision <= 18 ? DbType::Integer : DbType::Decimal;
    case type::kBinaryFloat: case type::kBinaryDouble: return DbType::Real;
    case type::kBoolean: return DbType::Boolean;
    case type::kVarchar: case type::kChar: case type::kLong: case type::kClob: return DbType::Text;
    case type::kRaw: case type::kLongRaw: case type::kBlob: case type::kBfile: return DbType::Bytes;
    case type::kDate: case type::kTimestamp: case type::kTimestampTz: case type::kTimestampLtz: return DbType::Timestamp;
    case type::kJson: return DbType::Json;
    default: return c.xml || c.type == type::kRowid || c.type == type::kUrowid ? DbType::Text : DbType::Unknown;
  }
}

void AnswerReader::expect_values(ArrayView<const Column> binds, bool returning, uint32_t first) {
  binds_ = binds;
  returning_ = returning;
  returned_.clear();
  if (!returning) return;   // (the server says which)
  for (uint32_t i = first; i < binds_.size(); ++i)
    if (!returned_.push_back(Returned{i, 0})) [[unlikely]] in_.fail_memory();
}

void AnswerReader::expect_lob(ByteBuffer* contents, uint64_t limit, ByteBuffer* locator, uint64_t locator_size, LobAnswer kind) {
  lob_contents_ = contents;
  lob_limit_ = limit;
  lob_locator_ = locator;
  lob_locator_size_ = locator_size;
  lob_answer_ = kind;
}

StringView AnswerReader::login_value(StringView key) const {
  for (uint64_t i = 0; i < keys_.count(); ++i)
    if (keys_[i].equals(key)) return values_[i].view();
  return StringView();
}

uint32_t AnswerReader::login_flags(StringView key) const {
  for (uint64_t i = 0; i < keys_.count(); ++i)
    if (keys_[i].equals(key)) return flags_[i];
  return 0;
}

bool AnswerReader::forget_rows() {
  const uint64_t width = query_.columns.count();
  cursors_.clear();
  kept_rows_ = 0;
  if (width == 0 || cells_.count() < width) {
    cells_.clear();
    text_.clear();
    locators_.clear();
    return true;
  }
  String text(allocator_);
  ByteBuffer locators(allocator_);
  List<Cell> last(allocator_);
  for (Cell cell : cells_.view().last(width)) {
    if (cell.kind == Cell::Kind::Text) {
      const StringView value = text_of(cell);
      cell.offset = text.size();
      if (!text.append(value)) [[unlikely]] return false;
    } else if (cell.kind == Cell::Kind::Lob) {
      const ConstByteView value = locator_of(cell);
      cell.offset = locators.size();
      if (!locators.append(value)) [[unlikely]] return false;
    } else {
      cell.kind = Cell::Kind::Null;   // (no two rows share a cursor)
    }
    if (!last.push_back(cell)) [[unlikely]] return false;
  }
  locators_.clear();
  if (!locators_.append(locators.view())) [[unlikely]] return false;
  cells_.clear();
  if (!cells_.append(last.view())) [[unlikely]] return false;
  text_ = util::move(text);
  kept_rows_ = 1;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool AnswerReader::read() {
  done_ = false;
  error_ = 0;
  error_text_.clear();
  error_position_ = 0;
  rows_changed_ = 0;
  has_bits_ = compiled_with_errors_ = false;
  while (!done_) {
    if (in_.at_end()) break;
    const uint8_t type = in_.get8();
    if (in_.ok()) read_message(type);
    if (in_.interrupted()) {   // (what was underway is gone, and the server now says why)
      in_.go_on();
      if (const uint64_t width = query_.columns.count(); width && returned_.empty()) (void)cells_.resize(cells_.count() / width * width);   // (getting smaller cannot fail)
      has_bits_ = false;
      continue;
    }
    if (!in_.ok()) [[unlikely]] return false;
  }
  return in_.ok();
}

void AnswerReader::read_message(uint8_t t) {
  switch (t) {
    case message::kError: read_error(); break;
    case message::kRowHeader: read_row_header(); break;
    case message::kRowData: fetching_ ? read_row() : read_returned(); break;
    case message::kParameter: read_parameters(); break;
    case message::kStatus:
      session_.transaction_open = (in_.ub4() & kTransactionOpen) != 0;
      in_.skip_number();
      if (!session_.ends_marked) done_ = true;
      break;
    case message::kIoVector: read_io_vector(); break;
    case message::kLobData:
      if (in_.bytes(lob_contents_, lob_contents_ ? lob_limit_ : 0) == Piece::TooLarge) too_large_ = true;
      break;
    case message::kWarning: read_warning(); break;
    case message::kDescribe: {
      in_.skip_bytes();
      Cursor fresh(allocator_);
      read_columns(&fresh);
      if (in_.ok() && !take_columns(&fresh)) [[unlikely]] in_.fail_memory();
      break;
    }
    case message::kFlushOutBinds: {   // the server waits to be told to go on
      const uint8_t go_on[1] = {message::kFlushOutBinds};
      if (in_.send(ConstByteView(go_on), TnsChannel::kGraceMs)) in_.continue_answer();
      break;
    }
    case message::kBitVector: {
      in_.skip_number();
      const uint64_t bytes = (query_.columns.count() + 7) / 8;
      scratch_.clear();
      if (!scratch_.append_unwritten(bytes)) [[unlikely]] return in_.fail_memory();
      has_bits_ = in_.read(scratch_.writable_view());
      break;
    }
    case message::kServerPiggyback: read_server_piggyback(); break;
    case message::kImplicitResults: read_implicit_results(); break;
    case message::kEndOfResponse: done_ = true; break;
    case message::kToken: in_.skip_number(); break;
    default: in_.fail_protocol("the server sent a message that this driver does not know"); break;
  }
}

// `entries` numbers, as arrays of them are sent.
void AnswerReader::skip_array(uint32_t entries) {
  if (entries == 0) return;
  const uint8_t first = in_.get8();
  for (uint32_t i = 0; i < entries && in_.ok(); ++i) {
    if (first == 254) in_.skip_number();   // (in chunks, with the length of each)
    in_.skip_number();
  }
  if (first == 254) in_.skip(1);
}

void AnswerReader::read_error() {
  session_.transaction_open = (in_.ub4() & kTransactionOpen) != 0;
  in_.skip_numbers(5);                    // sequence, row, error number (which comes again), two numbers about arrays
  const uint32_t cursor = in_.ub2();
  error_position_ = in_.signed_number();
  in_.skip(5);                            // kind of statement, fatal, flags, options, parameters
  const uint8_t warnings = in_.get8();
  in_.skip_numbers(2);                    // the ROWID of the last row
  in_.skip(1);
  in_.skip_numbers(2);
  in_.skip_number();                      // the operating system's error
  in_.skip(2);
  in_.skip_numbers(2);
  in_.skip_counted();
  skip_array(in_.ub2());                  // errors of single rows, which come only when they were asked for
  skip_array(in_.ub4());
  if (const uint32_t count = in_.ub2(); count > 0) {
    in_.skip(1);
    for (uint32_t i = 0; i < count && in_.ok(); ++i) {
      in_.skip_number();
      in_.skip_bytes();
      in_.skip(2);
    }
  }
  const uint32_t number = in_.ub4();
  const uint64_t rows = in_.ub8();
  if (session_.field_version >= version::k20_1) in_.skip_numbers(2);
  error_text_.clear();
  if (number && !in_.text(&error_text_)) [[unlikely]] return;
  if (!in_.ok()) [[unlikely]] return;
  while (error_text_.view().ends_with('\n')) error_text_.truncate(error_text_.size() - 1);
  error_ = number;
  rows_changed_ = rows;
  if (cursor) query_.id = cursor;
  if (warnings & kCompiledWithErrors) compiled_with_errors_ = true;
  if (number == kNoDataFound && fetching_) {   // (the end of the rows)
    error_ = 0;
    more_rows_ = false;
  }
  if (!session_.ends_marked) done_ = true;
}

void AnswerReader::read_warning() {
  const uint32_t number = in_.ub2(), length = in_.ub2();
  in_.skip_number();
  if (number == 0 || length == 0) return;
  if (!in_.text(&error_text_)) [[unlikely]] return;
  const StringView text = error_text_.view().trimmed();
  if (messages_.size() < kMaxMessages && (!messages_.append(text) || !messages_.push_back('\n'))) [[unlikely]] in_.fail_memory();
  error_text_.clear();
}

void AnswerReader::read_parameters() {
  if (login_) {
    const uint32_t count = in_.ub2();
    if (count > kMaxPairs) [[unlikely]] return in_.fail_protocol();
    for (uint32_t i = 0; i < count && in_.ok(); ++i) {
      String key(allocator_), value(allocator_);
      if (!in_.counted_text(&key) || !in_.counted_text(&value)) [[unlikely]] return;
      const uint32_t flags = in_.ub4();
      if (!keys_.push_back(util::move(key)) || !values_.push_back(util::move(value)) || !flags_.push_back(flags)) [[unlikely]] return in_.fail_memory();
    }
    return;
  }
  if (lob_locator_) {
    lob_locator_->clear();
    if (!lob_locator_->append_unwritten(lob_locator_size_)) [[unlikely]] return in_.fail_memory();
    if (!in_.read(lob_locator_->writable_view())) [[unlikely]] return;
    if (lob_answer_ == LobAnswer::Amount) {
      lob_amount_ = static_cast<uint64_t>(in_.signed_number());
    } else if (lob_answer_ == LobAnswer::NewObject) {   // its character set and a flag
      in_.skip_number();
      in_.skip(1);
    }
    return;
  }
  in_.skip_numbers(in_.ub2());
  in_.skip(in_.ub2());
  const uint32_t pairs = in_.ub2();
  for (uint32_t i = 0; i < pairs && in_.ok(); ++i) read_key_value();
  in_.skip(in_.ub2());
}

void AnswerReader::read_key_value() {
  if (in_.ub2()) in_.skip_bytes();   // (a name or value as text, and as bytes: nothing the driver needs to know)
  if (in_.ub2()) in_.skip_bytes();
  in_.skip_number();
}

void AnswerReader::read_server_piggyback() {
  const auto pairs = [&](uint32_t count) {
    for (uint32_t i = 0; i < count && in_.ok(); ++i) read_key_value();
  };
  switch (in_.get8()) {
    case 1: case 3: break;
    case 2:
      in_.skip_number();
      in_.skip_bytes();
      break;
    case 4: {   // the session's number and settings
      in_.skip_number();
      in_.skip(1);
      const uint32_t count = in_.ub2();
      if (count) in_.skip(1);
      pairs(count);
      in_.skip_numbers(3);
      break;
    }
    case 5: {   // something about the session is another now
      in_.skip_number();
      in_.skip(1);
      const uint32_t count = in_.ub2();
      in_.skip(1);
      pairs(count);
      in_.skip_number();
      break;
    }
    case 7: in_.skip_counted(); break;
    case 8:
      in_.skip_number();
      in_.skip(1);
      in_.skip_numbers(2);
      in_.skip(1);
      in_.skip_counted();
      break;
    case 9:
      in_.skip_number();
      in_.skip(1);
      break;
    case 10:
      in_.skip_number();
      in_.skip(1);
      in_.skip_numbers(3);
      break;
    default: in_.fail_protocol("the server sent a message that this driver does not know"); break;
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Columns

bool AnswerReader::read_column(Column* c) {
  c->type = in_.get8();
  in_.skip(1);
  c->precision = static_cast<int8_t>(in_.get8());
  c->scale = static_cast<int8_t>(in_.get8());
  c->size = in_.ub4();
  in_.skip_numbers(2);                       // how many elements an array has, flags
  in_.skip_counted();                        // the type's own number
  in_.skip_numbers(2);                       // its version, the character set
  c->form = in_.get8();
  c->max_size = in_.ub4();
  if (session_.field_version >= version::k12_2) in_.skip_number();
  in_.skip(2);                               // whether it can be NULL, and the length of the name in an older form
  String schema(allocator_), type(allocator_);
  if (!in_.counted_text(&c->name) || !in_.counted_text(&schema) || !in_.counted_text(&type)) [[unlikely]] return false;
  in_.skip_number();                         // its place
  in_.skip_number();                         // flags (that text has to be JSON: it is text all the same)
  if (session_.field_version >= version::k23_1) {   // the domain it is of
    in_.skip_counted();
    in_.skip_counted();
  }
  if (session_.field_version >= version::k23_1_3) {   // annotations
    if (in_.ub4()) {
      in_.skip(1);
      const uint32_t count = in_.ub4();
      in_.skip(1);
      for (uint32_t i = 0; i < count && in_.ok(); ++i) {
        in_.skip_counted();
        in_.skip_counted();
        in_.skip_number();
      }
      in_.skip_number();
    }
  }
  if (session_.field_version >= version::k23_4) {   // of vectors: dimensions, format, flags
    in_.skip_number();
    in_.skip(2);
  }
  if (!in_.ok()) [[unlikely]] return false;
  c->sent_as = c->type;
  c->xml = c->type == type::kObject && schema.equals("SYS") && type.equals("XMLTYPE");
  if (c->type == type::kObject && (!c->type_name.append(schema.view()) || !c->type_name.push_back('.') || !c->type_name.append(type.view()))) [[unlikely]] {
    in_.fail_memory();
    return false;
  }
  return true;
}

void AnswerReader::read_columns(Cursor* out) {
  out->columns.clear();
  in_.skip_number();
  const uint32_t count = in_.ub4();
  if (count > kMaxColumns) [[unlikely]] return in_.fail_protocol();
  if (count) in_.skip(1);
  for (uint32_t i = 0; i < count; ++i) {
    Column column(allocator_);
    if (!read_column(&column)) [[unlikely]] return;
    if (!out->columns.push_back(util::move(column))) [[unlikely]] return in_.fail_memory();
  }
  in_.skip_counted();
  in_.skip_numbers(4);
  in_.skip_counted();
}

// The server says what the columns of the query are. (When it says so again the large objects go on coming as they were asked for.)
bool AnswerReader::take_columns(Cursor* from) {
  for (uint64_t i = 0; i < from->columns.count() && i < query_.columns.count(); ++i)
    if (from->columns[i].type == query_.columns[i].type) from->columns[i].sent_as = query_.columns[i].sent_as;
  query_.columns.clear();
  for (Column& c : from->columns)
    if (!query_.columns.push_back(util::move(c))) [[unlikely]] return false;
  fetching_ = more_rows_ = true;
  cells_.clear();
  kept_rows_ = 0;
  return true;
}

void AnswerReader::read_implicit_results() {
  const uint32_t count = in_.ub4();
  for (uint32_t i = 0; i < count && in_.ok(); ++i) {
    in_.skip(in_.get8());
    UniquePointer<Cursor> cursor = UniquePointer<Cursor>::make(allocator_, allocator_);
    if (!cursor) [[unlikely]] return in_.fail_memory();
    read_columns(cursor.get());
    cursor->id = in_.ub2();
    if (in_.ok() && !implicit_.push_back(util::move(cursor))) [[unlikely]] in_.fail_memory();
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Rows

void AnswerReader::read_row_header() {
  in_.skip(1);
  in_.skip_numbers(4);
  if (const uint32_t bytes = in_.ub4(); bytes > 0) {
    in_.skip(1);
    scratch_.clear();
    if (bytes > kMaxColumns) [[unlikely]] return in_.fail_protocol();
    if (!scratch_.append_unwritten(bytes)) [[unlikely]] return in_.fail_memory();
    has_bits_ = in_.read(scratch_.writable_view());
  }
  in_.skip_counted();
}

void AnswerReader::read_row() {
  const uint64_t width = query_.columns.count();
  if (width == 0) [[unlikely]] return in_.fail_protocol();
  const uint64_t row = cells_.count();
  for (uint64_t i = 0; i < width; ++i) {
    Cell cell;
    uint8_t bits = 0xFF;
    if (has_bits_) (void)scratch_.view().try_get(i / 8, &bits);
    if ((bits >> (i % 8)) & 1) {
      read_value(query_.columns[i], true, &cell);
    } else {   // the same as in the row before
      if (row < width) [[unlikely]] return in_.fail_protocol("the server's first row is said to be like the one before it");
      cell = cells_[row - width + i];
    }
    if (!in_.ok()) [[unlikely]] return;
    if (!cells_.push_back(cell)) [[unlikely]] return in_.fail_memory();
  }
  has_bits_ = false;
  const uint64_t cost = width * sizeof(Cell);
  too_large_ = too_large_ || cost > budget_;
  budget_ -= cost < budget_ ? cost : budget_;
}

void AnswerReader::read_io_vector() {
  constexpr uint8_t kInput = 32;
  in_.skip(1);
  const uint32_t requests = in_.ub2();
  const uint64_t count = uint64_t{in_.ub4()} * 256 + requests;
  in_.skip_numbers(2);
  in_.skip(in_.ub2());
  in_.skip(in_.ub2());
  if (!in_.ok()) [[unlikely]] return;
  if (count != binds_.size()) [[unlikely]] return in_.fail_protocol("the server speaks of other parameters than it was given");
  returned_.clear();
  for (uint32_t i = 0; i < count && in_.ok(); ++i)
    if (in_.get8() != kInput && !returned_.push_back(Returned{i, 0})) [[unlikely]] in_.fail_memory();
}

void AnswerReader::read_returned() {
  if (returned_.empty()) [[unlikely]] return in_.fail_protocol();
  cells_.clear();
  for (Returned& r : returned_) {
    r.count = returning_ ? in_.ub4() : 1;
    for (uint32_t i = 0; i < r.count && in_.ok(); ++i) {
      Cell cell;
      read_value(binds_[r.bind], false, &cell);
      if (in_.ok() && !cells_.push_back(cell)) [[unlikely]] in_.fail_memory();
    }
  }
}

// What was added to the text from `from` on is the value.
bool AnswerReader::keep_text(uint64_t from, Cell* out) {
  const uint64_t length = text_.size() - from;
  if (length > budget_ || length > 0xFFFFFFFF) {
    text_.truncate(from);
    too_large_ = true;
    return false;
  }
  budget_ -= length;
  out->kind = Cell::Kind::Text;
  out->offset = from;
  out->length = static_cast<uint32_t>(length);
  return true;
}

void AnswerReader::decode(Decoded result) {
  if (result == Decoded::OutOfMemory) [[unlikely]] in_.fail_memory();
  if (result == Decoded::Malformed) [[unlikely]] in_.fail_protocol("the server sent a value that is not valid for its type");
}

void AnswerReader::read_value(const Column& c, bool fetched, Cell* out) {
  const uint8_t t = c.sent_as;
  const uint64_t from = text_.size();
  if (fetched && c.size == 0 && t != type::kLong && t != type::kLongRaw && t != type::kUrowid && t != type::kObject) return;   // (nothing but NULL fits in it, so nothing is sent)
  switch (t) {
    case type::kRowid:
    case type::kUrowid: {
      if (!fetched) {   // (as text)
        String text(allocator_);
        if (!in_.text(&text)) [[unlikely]] return;
        if (text.empty()) break;
        if (!text_.append(text.view())) [[unlikely]] return in_.fail_memory();
        keep_text(from, out);
        break;
      }
      if (t == type::kRowid) {
        const uint8_t length = in_.get8();
        if (length == 0 || length == 255) return;
        Rowid r;
        r.object = in_.ub4();
        r.file = in_.ub2();
        in_.skip(1);
        r.block = in_.ub4();
        r.slot = in_.ub2();
        if (!in_.ok() || r.empty()) return;
        if (!append_rowid(&text_, r)) [[unlikely]] return in_.fail_memory();
      } else {
        if (in_.bytes(nullptr, 0) == Piece::Null) return;   // (the length in another form, which says nothing new)
        raw_.clear();
        const Piece piece = in_.bytes(&raw_, budget_);
        if (piece == Piece::TooLarge) too_large_ = true;
        if (piece != Piece::Value) return;
        decode(append_universal_rowid(&text_, raw_.view()));
      }
      if (in_.ok()) keep_text(from, out);
      return;
    }
    case type::kCursor: {
      in_.skip(1);
      UniquePointer<Cursor> cursor = UniquePointer<Cursor>::make(allocator_, allocator_);
      if (!cursor) [[unlikely]] return in_.fail_memory();
      read_columns(cursor.get());
      cursor->id = in_.ub2();
      if (!in_.ok()) [[unlikely]] return;
      if (cursor->id) {
        out->kind = Cell::Kind::Cursor;
        out->length = static_cast<uint32_t>(cursors_.count());
        if (!cursors_.push_back(util::move(cursor))) [[unlikely]] return in_.fail_memory();
      }
      break;
    }
    case type::kClob: case type::kBlob: case type::kBfile: case type::kJson: case type::kVector: read_lob(c, out); break;
    case type::kObject: read_object(c, out); break;
    default: {
      raw_.clear();
      const Piece piece = in_.bytes(&raw_, budget_);
      if (piece == Piece::TooLarge) too_large_ = true;
      if (piece != Piece::Value) break;
      const ConstByteView raw = raw_.view();
      const int32_t digits = c.scale >= 0 && c.scale <= 9 && fetched ? c.scale : kAsNeeded;
      switch (t) {
        case type::kVarchar: case type::kChar: case type::kLong: decode(decoded(append_text(&text_, c.form == charset::kNationalForm ? session_.national_charset : charset::kUtf8, raw))); break;
        case type::kRaw: case type::kLongRaw: decode(decoded(text_.append("\\x") && append_hex(&text_, raw))); break;
        case type::kNumber: decode(append_number(&text_, raw)); break;
        case type::kBinaryFloat: case type::kBinaryDouble: decode(append_binary_float(&text_, raw)); break;
        case type::kDate: decode(append_date(&text_, raw, false, 0, false)); break;
        case type::kTimestamp: case type::kTimestampTz: decode(append_date(&text_, raw, true, digits, false)); break;
        case type::kTimestampLtz: decode(append_date(&text_, raw, true, digits, true)); break;
        case type::kIntervalDs: decode(append_interval_days(&text_, raw, kAsNeeded)); break;
        case type::kIntervalYm: decode(append_interval_years(&text_, raw)); break;
        case type::kBoolean: decode(decoded(text_.append(raw.back() == 1 ? "true" : "false"))); break;
        default: in_.fail_protocol("the server sent a value of a type that this driver does not know"); break;
      }
      if (in_.ok()) keep_text(from, out);
      break;
    }
  }
  if (!fetched) {   // how long it really is, when it did not fit; below zero for a BOOLEAN that is NULL
    const int64_t length = in_.signed_number();
    if (length < 0 && t == type::kBoolean) *out = Cell();
  } else if (t == type::kLong || t == type::kLongRaw) {
    in_.skip_numbers(2);
  }
}

// A locator, with some or all of the contents before it where those were asked for.
void AnswerReader::read_lob(const Column& c, Cell* out) {
  if (in_.ub4() == 0) return;
  uint64_t size = 0;
  if (c.sent_as != type::kBfile) {
    size = in_.ub8();
    in_.skip_number();
  }
  const uint64_t from = text_.size();
  if (c.sent_as == type::kJson || c.sent_as == type::kVector) {
    raw_.clear();
    const Piece piece = in_.bytes(&raw_, budget_);
    if (piece == Piece::TooLarge) {
      too_large_ = true;
      in_.skip_bytes();
      return;
    }
    if (piece == Piece::Value && raw_.size() >= size) {
      in_.skip_bytes();
      if (!in_.ok()) [[unlikely]] return;
      bool large = false;
      decode(c.sent_as == type::kJson ? append_oson(allocator_, &text_, raw_.view(), budget_, &large) : append_vector(&text_, raw_.view()));
      if (large) too_large_ = true;
      else if (in_.ok()) keep_text(from, out);
      return;
    }
  }
  out->offset = locators_.size();
  constexpr uint64_t kLongestLocator = 1u << 16;
  const Piece piece = in_.bytes(&locators_, kLongestLocator);
  if (piece == Piece::TooLarge) [[unlikely]] return in_.fail_protocol();
  if (piece != Piece::Value) return;
  out->kind = Cell::Kind::Lob;
  out->type = c.sent_as;
  out->form = c.form;
  out->length = static_cast<uint32_t>(locators_.size() - out->offset);
}

// An object: its type and its own number, then all of it in one piece. Only XMLType is looked into.
void AnswerReader::read_object(const Column& c, Cell* out) {
  in_.skip_counted();
  in_.skip_counted();
  in_.skip_counted();
  in_.skip_number();
  const uint32_t length = in_.ub4();
  in_.skip_number();
  if (length == 0 || !in_.ok()) return;
  raw_.clear();
  const uint64_t from = text_.size();
  if (!c.xml) {
    in_.skip_bytes();
    if (!in_.ok()) [[unlikely]] return;
    if (!text_.push_back('(') || !text_.append(c.type_name.view()) || !text_.push_back(')')) [[unlikely]] return in_.fail_memory();
    keep_text(from, out);
    return;
  }
  const Piece piece = in_.bytes(&raw_, budget_);
  if (piece == Piece::TooLarge) too_large_ = true;
  if (piece != Piece::Value) return;
  constexpr uint32_t kNoPrefix = 0x4, kAsLob = 0x1, kAsText = 0x4, kFourMore = 0x100000;
  ByteReader in(raw_.view());
  const uint8_t flags = in.u8();
  in.skip(1);
  const auto size = [&] {
    const uint32_t v = in.u8();
    return v == 254 ? in.be32() : v;
  };
  (void)size();
  if (!(flags & kNoPrefix)) in.skip(size());
  in.skip(1);
  const uint32_t form = in.be32();
  if (form & kFourMore) in.skip(4);
  if (!in.ok()) [[unlikely]] return decode(Decoded::Malformed);
  if (form & kAsText) {
    ConstByteView text = in.rest();
    while (!text.empty() && text.back() == 0) text = text.first(text.size() - 1);
    if (!append_text(&text_, session_.charset, text)) [[unlikely]] return in_.fail_memory();
    keep_text(from, out);
  } else if (form & kAsLob) {
    out->kind = Cell::Kind::Lob;
    out->type = type::kClob;
    out->form = charset::kDatabaseForm;
    out->offset = locators_.size();
    out->length = static_cast<uint32_t>(in.rest().size());
    if (!locators_.append(in.rest())) [[unlikely]] in_.fail_memory();
  } else {
    if (!text_.append("(SYS.XMLTYPE, in a binary form)")) [[unlikely]] return in_.fail_memory();
    keep_text(from, out);
  }
}

}  // namespace database::oracle
