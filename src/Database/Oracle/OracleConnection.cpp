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
#include "Database/Oracle/OracleConnection.hpp"
#include "Database/SqlServer/TdsText.hpp"

namespace database::oracle {

namespace {
using sqlserver::valid_utf8;
constexpr uint32_t kLongestPlsql = 32767;        // of text or bytes in PL/SQL; what is longer goes as a large object
constexpr uint32_t kMaxDepth = 8;                // of cursors in the rows of cursors
constexpr uint32_t kGoodbyeMs = 2000;
constexpr uint32_t kMaxLocator = 112;
constexpr uint32_t kUnlimited = 0x7FFFFFFF;
constexpr uint32_t kJsonAtOnce = 32u << 20, kVectorAtOnce = 1u << 20;
constexpr uint32_t kRowsWithCursors = 20;        // at a time: every row keeps some open, and a session may not have many

bool is_unicode(uint16_t set) { return set == charset::kUtf8 || set == charset::kUtf8Old; }
bool is_ascii(StringView text) {
  uint8_t high = 0;
  for (const char c : text) high |= static_cast<uint8_t>(c);
  return high < 0x80;
}
}  // namespace

// A parameter's value, as it goes out: in the parameter itself, or (made for it) in the list of values.
struct OracleConnection::Bind {
  enum class Form : uint8_t { Null, Bytes, Locator, FilledByServer };
  Form form = Form::Null;
  bool last = false;            // longer than SQL can hold: these go behind all others
  bool made = false;
  ConstByteView given;
  uint64_t offset = 0, length = 0;
  ConstByteView bytes(ConstByteView values) const { return made ? values.subview(offset, length) : given; }
};

OracleConnection::OracleConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream)
    : allocator_(allocator),
      channel_(allocator, util::move(stream)),
      session_(allocator),
      out_(allocator),
      messages_(allocator),
      error_(allocator),
      closing_(allocator),
      freeing_(allocator),
      query_timeout_ms_(options.query_timeout_ms),
      max_result_bytes_(options.max_result_bytes) {}

OracleConnection::~OracleConnection() { close(); }

void OracleConnection::close() {
  if (!open_) return;
  // (a server that is told nothing keeps the session until it finds out; one that is told goodbye commits what is open, so that is undone first)
  if (channel_.status() == DbStatus::Ok && !session_.version.empty()) {
    const uint8_t codes[2] = {function::kRollback, function::kLogoff};
    query_timeout_ms_ = query_timeout_ms_ < kGoodbyeMs ? query_timeout_ms_ : kGoodbyeMs;
    bool talking = true;
    for (const uint8_t code : codes) {
      if (!talking || (code == function::kRollback && !session_.transaction_open)) continue;
      out_.clear();
      MessageWriter out(&out_);
      put_call(out, code);
      AnswerReader answer(allocator_, channel_, session_, messages_);
      talking = out.ok() && channel_.send(out_.view(), query_timeout_ms_);
      if (!talking) break;
      channel_.start_answer(query_timeout_ms_, nullptr);
      talking = answer.read();
    }
    if (talking) (void)channel_.send(ConstByteView(), query_timeout_ms_, packet::kEndOfFile);
  }
  open_ = explicit_ = false;
  channel_.close();
}

DbStatus OracleConnection::refuse(DbStatus status, StringView text) {
  error_.set(status, text);
  return status;
}

DbStatus OracleConnection::broken(DbStatus status, StringView text) {
  error_.set(status, text);
  open_ = explicit_ = false;   // (nothing more is said, not even goodbye)
  channel_.close();
  return status;
}

DbStatus OracleConnection::server_error(const AnswerReader& answer, const Request* request) {
  if (stopped_) {
    stopped_ = false;
    return out_of_time_ ? refuse(DbStatus::Timeout, "the statement took too long and was stopped") : refuse(DbStatus::Cancelled, "the statement was cancelled");
  }
  error_.set(DbStatus::Server, answer.error_text());
  bool fits = error_.sqlstate.assign(sqlstate_of(answer.error()));
  if (answer.error_text().empty()) fits = fits && error_.message.assign("ORA-") && error_.message.append_uint(answer.error());
  // Where in the statement: the server counts in what it was sent. For many errors the place is 0 and means nothing.
  const bool syntax = answer.error() >= 900 && answer.error() < 1000;
  const bool block = request && examine(request->sql).kind == StatementKind::Block;
  if (request && fits && !block && (answer.error_position() > 0 || (syntax && answer.error_position() == 0))) {
    String sent(allocator_);
    uint32_t count = 0;
    uint64_t at = static_cast<uint64_t>(answer.error_position());
    if (!translate_markers(request->sql, &sent, &count, &at)) [[unlikely]] return no_memory();
    at += request->offset;
    uint64_t line = 1, column = 1;
    const StringView before = request->script.first(at < request->script.size() ? at : request->script.size());
    for (const char c : before) {
      column += (static_cast<uint8_t>(c) & 0xC0) != 0x80;
      if (c == '\n') ++line, column = 1;
    }
    fits = error_.detail.append("at line ") && error_.detail.append_uint(line) && error_.detail.append(", column ") && error_.detail.append_uint(column);
  }
  return fits ? DbStatus::Server : no_memory();
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Calls

void OracleConnection::put_call(MessageWriter& out, uint8_t code) {
  const auto header = [&](uint8_t kind, uint8_t what) {
    out.u8(kind).u8(what).u8(session_.next_sequence());
    if (session_.field_version >= version::k23_1_1) out.number(0);   // (the number of the question, for those that send many at once)
  };
  if (!closing_.empty()) {
    header(message::kPiggyback, function::kCloseCursors);
    out.u8(1).number(closing_.count());
    for (const uint32_t id : closing_.view()) out.number(id);
    closing_.clear();
  }
  if (!freeing_.view().empty()) {
    header(message::kPiggyback, function::kLob);
    out.u8(1).number(freeing_.size()).u8(0).number(0).number(0).number(0).u8(0).u8(0).u8(0).number(lob::kFreeTemporary | lob::kArray);
    out.u8(0).number(0).number(0).number(0).u8(0).u8(0).number(0).number(0).number(0).raw(freeing_.view());
    freeing_.clear();
  }
  header(message::kFunction, code);
}

DbStatus OracleConnection::call(AnswerReader& answer) {
  stopped_ = false;
  const bool sent = channel_.send(out_.view(), query_timeout_ms_);
  out_.clear();
  if (!sent) [[unlikely]] return broken(channel_.status(), channel_.error_text());
  channel_.start_answer(query_timeout_ms_, this);
  if (!answer.read()) [[unlikely]] return broken(channel_.status(), channel_.error_text());
  if (!channel_.asked_to_stop()) return DbStatus::Ok;
  clear_cancel();   // (what follows is not to be cancelled for the same reason)
  // (a statement that failed just then for a reason of its own was not stopped: the answer to the question to stop is still to come)
  stopped_ = answer.error() == kInterrupted || answer.error_text().find("ORA-01013") != StringView::npos;
  out_of_time_ = channel_.out_of_time();
  asked_ = true;
  return stopped_ ? DbStatus::Ok : settle();
}

// The server was asked to stop, but had answered already. It still gets to see that and will say something about it: questions without a meaning are asked until one has an
// ordinary answer, so that what it says does not become the answer to something else.
DbStatus OracleConnection::settle() {
  constexpr uint32_t kMostTries = 4;
  for (uint32_t i = 0; i < kMostTries; ++i) {
    out_.clear();
    MessageWriter out(&out_);
    put_call(out, function::kPing);
    if (!out.ok()) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
    AnswerReader answer(allocator_, channel_, session_, messages_);
    const bool sent = channel_.send(out_.view(), query_timeout_ms_);
    out_.clear();
    if (sent) channel_.start_answer(TnsChannel::kGraceMs, nullptr);
    if (!sent || !answer.read()) [[unlikely]] return broken(channel_.status(), channel_.error_text());
    if (!channel_.stopped() && answer.error() == 0) return DbStatus::Ok;
  }
  return broken(DbStatus::Protocol, "the server does not go on after a statement was cancelled");
}

DbStatus OracleConnection::simple_call(uint8_t code) {
  if (!open_) [[unlikely]] return refuse(DbStatus::Closed, "the connection is closed");
  out_.clear();
  MessageWriter out(&out_);
  put_call(out, code);
  if (!out.ok()) [[unlikely]] return no_memory();
  AnswerReader answer(allocator_, channel_, session_, messages_);
  const DbStatus status = call(answer);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  return answer.error() ? server_error(answer, nullptr) : DbStatus::Ok;
}

DbStatus OracleConnection::ping() {
  error_.clear();
  clear_cancel();
  return simple_call(function::kPing);
}

DbStatus OracleConnection::begin() {
  if (!open_) [[unlikely]] return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  if (explicit_) [[unlikely]] return refuse(DbStatus::InvalidArgument, "there is a transaction already");
  explicit_ = true;
  return DbStatus::Ok;
}

DbStatus OracleConnection::end_transaction(uint8_t code) {
  error_.clear();
  messages_.clear();
  clear_cancel();
  const DbStatus status = simple_call(code);
  if (status == DbStatus::Ok || !session_.transaction_open) explicit_ = false;   // (a commit that fails, because of a constraint that is only checked then, undoes everything)
  return status;
}

void OracleConnection::close_cursor(uint32_t id) {
  if (id) (void)closing_.push_back(id);   // (when memory runs out the server keeps it open until the session ends)
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Questions

// How a column or parameter is to be sent.
void OracleConnection::put_column(MessageWriter& out, const Column& c) {
  uint32_t size = c.size, prefetch = 0;
  uint8_t type = c.sent_as, form = c.form;
  switch (type) {
    case type::kRowid: case type::kUrowid:
      type = type::kVarchar;
      size = 5267;
      break;
    case type::kJson: size = prefetch = kJsonAtOnce; break;
    case type::kVector: size = prefetch = kVectorAtOnce; break;
    case type::kLong: case type::kLongRaw: size = kUnlimited; break;
    default: break;
  }
  const bool text = type == type::kVarchar || type == type::kChar || type == type::kLong || type == type::kClob;
  if (!text) form = 0;
  else if (form == 0) form = charset::kDatabaseForm;
  const bool with_contents = type == type::kJson || type == type::kVector || type == type::kClob || type == type::kBlob;
  constexpr uint8_t kIndicators = 1;
  out.u8(type).u8(kIndicators).u8(0).u8(0).number(size).number(0).number(with_contents ? lob::kPrefetch : 0).number(0).number(0).number(form ? charset::kUtf8 : 0).u8(form).number(prefetch);
  if (session_.field_version >= version::k12_2) out.number(0);
}

void OracleConnection::put_execute(MessageWriter& out, StringView sql, const StatementInfo& info, ArrayView<const Column> columns, ArrayView<const Bind> binds, ConstByteView values, bool commit) {
  const bool query = info.kind == StatementKind::Query, block = info.kind == StatementKind::Block;
  uint32_t options = option::kExecute | option::kParse;
  if (query) options |= option::kFetch;
  if (!block) options |= option::kNotPlsql;
  else if (!columns.empty()) options |= option::kPlsqlBind;
  if (!columns.empty()) options |= option::kBind;
  if (commit) options |= option::kCommit;
  put_call(out, function::kExecute);
  out.number(options).number(0).u8(1).number(sql.size()).u8(1).number(13).u8(0).u8(0).number(0).number(query ? kFetchRows : 1).number(kUnlimited);
  out.u8(!columns.empty()).number(columns.size()).zeros(5).u8(0).number(0);   // (no columns are defined: what there are is not known yet)
  out.number(0).u8(0).u8(1).u8(0).number(0).u8(0).number(0).number(0).u8(0).number(0).u8(0);
  if (session_.field_version >= version::k12_2) out.u8(0).number(0).u8(0).number(0).u8(0);
  if (session_.field_version >= version::k12_2_1) out.u8(0).number(0);
  out.bytes(sql).number(1).number(query ? 0 : 1);
  for (uint32_t i = 0; i < 5; ++i) out.number(0);
  out.number(query).number(0).number(option::kImplicitResults).number(0).number(0).number(0);
  if (columns.empty()) return;
  for (const Column& c : columns) put_column(out, c);
  bool any = false;
  for (const Bind& b : binds) any = any || b.form != Bind::Form::FilledByServer;
  if (!any) return;
  out.u8(message::kRowData);
  for (uint32_t turn = 0; turn < 2; ++turn) {
    for (const Bind& b : binds) {
      if (b.last != (turn == 1)) continue;
      switch (b.form) {
        case Bind::Form::Null: out.u8(0); break;
        case Bind::Form::Bytes: out.bytes(b.bytes(values)); break;
        case Bind::Form::Locator: out.counted(b.bytes(values)); break;
        case Bind::Form::FilledByServer: break;
      }
    }
  }
}

// Asks for rows of an open cursor whose large objects are to come with the rows: text and bytes as if they were LONG and LONG RAW, the others in front of their locators.
void OracleConnection::put_define(MessageWriter& out, Cursor& cursor) {
  for (Column& c : cursor.columns) c.sent_as = c.type == type::kClob ? type::kLong : c.type == type::kBlob ? type::kLongRaw : c.type;
  put_call(out, function::kExecute);
  out.number(option::kDefine | option::kNotPlsql).number(cursor.id).u8(0).number(0).u8(1).number(13).u8(0).u8(0).number(0).number(kFetchRows).number(kUnlimited);
  out.u8(0).number(0).zeros(5).u8(1).number(cursor.columns.count());
  out.number(0).u8(0).u8(1).u8(0).number(0).u8(0).number(0).number(0).u8(0).number(0).u8(0);
  if (session_.field_version >= version::k12_2) out.u8(0).number(0).u8(0).number(0).u8(0);
  if (session_.field_version >= version::k12_2_1) out.u8(0).number(0);
  out.number(0).number(kFetchRows);
  for (uint32_t i = 0; i < 5; ++i) out.number(0);
  out.number(1).number(0).number(0).number(0).number(0).number(0);
  for (const Column& c : cursor.columns) put_column(out, c);
}

DbStatus OracleConnection::make_binds(const Request& request, const StatementInfo& info, List<Column>* columns, List<Bind>* binds, ByteBuffer* values) {
  const bool block = info.kind == StatementKind::Block;
  for (uint64_t i = 0; i < request.params.size(); ++i) {
    const DbParam& p = request.params[i];
    Column c(allocator_);
    Bind b;
    const bool returned = info.returning && i >= info.first_returned;
    // A value that has to be made first.
    const uint64_t before = values->size();
    const auto made = [&](Bind::Form form) {
      b.form = form;
      b.made = true;
      b.offset = before;
      b.length = values->size() - before;
    };
    bool fits = c.name.push_back(':') && c.name.append_uint(i + 1);
    switch (p.kind) {
      case DbParam::Kind::Null:
        c.type = type::kVarchar;
        c.form = charset::kDatabaseForm;
        c.size = block ? kLongestPlsql : returned ? session_.max_string : 1;
        break;
      case DbParam::Kind::Boolean:
        c.type = block ? type::kBoolean : type::kNumber;
        c.size = block ? 4 : kMaxNumber;
        fits = fits && (block ? (!p.boolean || values->put8(1)) && values->put8(p.boolean) : append_oracle_number(values, p.boolean));
        made(Bind::Form::Bytes);
        break;
      case DbParam::Kind::Integer:
        c.type = type::kNumber;
        c.size = kMaxNumber;
        fits = fits && append_oracle_number(values, p.integer);
        made(Bind::Form::Bytes);
        break;
      case DbParam::Kind::Real:
        c.type = type::kBinaryDouble;
        c.size = 8;
        fits = fits && append_oracle_double(values, p.real);
        made(Bind::Form::Bytes);
        break;
      case DbParam::Kind::Text:
      case DbParam::Kind::Bytes: {
        const bool text = p.kind == DbParam::Kind::Text;
        c.type = text ? type::kVarchar : type::kRaw;
        // What the database's own character set may not have goes in the national one.
        const bool national = text && !is_unicode(session_.charset) && !is_ascii(p.text);
        c.form = !text ? 0 : national ? charset::kNationalForm : charset::kDatabaseForm;
        b.form = Bind::Form::Bytes;
        b.given = text ? p.text.bytes() : p.bytes;
        if (block && b.given.size() > kLongestPlsql) {
          c.type = text ? type::kClob : type::kBlob;
          c.size = kMaxLocator;
          ByteBuffer locator(allocator_);
          const DbStatus status = store_temporary(c.type, c.form, b.given, &locator);
          if (status != DbStatus::Ok) [[unlikely]] return status;
          fits = fits && values->append(locator.view());
          made(Bind::Form::Locator);
          break;
        }
        if (national) {
          fits = fits && append_utf16be(values, p.text);
          made(Bind::Form::Bytes);
        }
        const uint64_t size = b.bytes(values->view()).size();
        if (size == 0) b.form = Bind::Form::Null;
        c.size = block ? kLongestPlsql : size == 0 ? 1 : static_cast<uint32_t>(size);
        b.last = !block && size > session_.max_string;
        if (returned && c.size < session_.max_string) c.size = session_.max_string;
        break;
      }
    }
    if (returned) b.form = Bind::Form::FilledByServer;
    c.sent_as = c.type;
    if (!fits || !columns->push_back(util::move(c)) || !binds->push_back(b)) [[unlikely]] return no_memory();
  }
  return DbStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Results

DbStatus OracleConnection::add_value(AnswerReader& answer, const Cell& cell, TextResultSet* out, uint64_t limit) {
  bool fits = true;
  switch (cell.kind) {
    case Cell::Kind::Null: fits = out->add_null(); break;
    case Cell::Kind::Text: fits = out->add_cell(answer.text_of(cell)); break;
    case Cell::Kind::Cursor: fits = out->add_cell("(cursor)"); break;
    case Cell::Kind::Lob: {
      String text(allocator_);
      bool too_large = false;
      const uint64_t used = out->bytes_used();
      const DbStatus status = fetch_lob(cell.type, cell.form, answer.locator_of(cell), used < limit ? limit - used : 0, &text, &too_large);
      free_if_temporary(answer.locator_of(cell));
      if (status != DbStatus::Ok) {
        // A file that cannot be read (it is gone, or in a place the server may not look at) does not spoil the rows around it.
        if (status != DbStatus::Server || cell.type != type::kBfile) [[unlikely]] return status;
        if (!text.assign("(") || !text.append(error_.message.view()) || !text.push_back(')')) [[unlikely]] return no_memory();
        error_.clear();
      }
      if (too_large) [[unlikely]] return refuse(DbStatus::TooLarge, "the result is larger than the limit");
      fits = out->add_cell(text.view());
      break;
    }
  }
  return fits ? DbStatus::Ok : no_memory();
}

DbStatus OracleConnection::collect(AnswerReader& answer, const Request& request, bool asked, UniquePointer<TextResultSet>* out, DbResultList* nested, uint64_t* used, uint32_t depth) {
  Cursor& cursor = answer.query();
  const auto too_large = [&] { return refuse(DbStatus::TooLarge, "the result is larger than the limit"); };
  UniquePointer<TextResultSet> result = UniquePointer<TextResultSet>::make(allocator_, allocator_);
  if (!result) [[unlikely]] return no_memory();
  const uint64_t width = cursor.columns.count();
  bool has_cursors = false;
  for (const Column& c : cursor.columns) {
    if (!result->add_column(c.name.view(), db_type_of(c))) [[unlikely]] return no_memory();
    asked = asked && !is_large(c.type);
    has_cursors = has_cursors || c.type == type::kCursor;
  }
  for (;;) {
    if (answer.too_large()) [[unlikely]] return too_large();
    const uint64_t limit = *used < max_result_bytes_ ? max_result_bytes_ - *used : 0;
    for (uint64_t row = answer.kept_rows(); row < answer.row_count(); ++row) {
      asked = true;   // (rows came without it: the large objects in them are read one by one)
      if (!result->begin_row()) [[unlikely]] return no_memory();
      for (uint64_t i = 0; i < width; ++i) {
        const DbStatus status = add_value(answer, answer.cells()[row * width + i], result.get(), limit);
        if (status != DbStatus::Ok) [[unlikely]] return status;
      }
    }
    if (result->bytes_used() > limit) [[unlikely]] return too_large();
    for (UniquePointer<Cursor>& c : answer.cursors()) {
      DbStatus status = DbStatus::Ok;
      if (nested && depth < kMaxDepth) status = collect_cursor(*c, request, nested, nullptr, used, depth + 1);
      close_cursor(c->id);
      c->id = 0;
      if (status != DbStatus::Ok) [[unlikely]] return status;
    }
    if (!answer.more_rows()) break;
    if (cancel_requested() || asked_) {   // (asked_: the server had finished this part before it was told to stop)
      const bool late = asked_ && out_of_time_;
      clear_cancel();
      return late ? refuse(DbStatus::Timeout, "the statement took too long and was stopped") : refuse(DbStatus::Cancelled, "the statement was cancelled");
    }
    if (!answer.forget_rows()) [[unlikely]] return no_memory();
    const uint64_t taken = *used + result->bytes_used();
    answer.allow(taken < max_result_bytes_ ? max_result_bytes_ - taken : 0);
    out_.clear();
    MessageWriter message(&out_);
    if (!asked) {
      put_define(message, cursor);
    } else {
      put_call(message, function::kFetch);
      message.number(cursor.id).number(has_cursors ? kRowsWithCursors : kFetchRows);
    }
    if (!message.ok()) [[unlikely]] return no_memory();
    answer.expect_rows();
    asked = true;
    const DbStatus status = call(answer);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    if (answer.error()) [[unlikely]] return server_error(answer, &request);
  }
  String command(allocator_);
  if (!command.append("SELECT ") || !command.append_uint(result->row_count())) [[unlikely]] return no_memory();
  result->set_command(command.view(), result->row_count());
  *out = util::move(result);
  return DbStatus::Ok;
}

// The rows of a cursor that came as a value or as a result of PL/SQL. They have to be asked for from the start.
DbStatus OracleConnection::collect_cursor(Cursor& cursor, const Request& request, DbResultList* all, UniquePointer<IResultSet>* last, uint64_t* used, uint32_t depth) {
  AnswerReader answer(allocator_, channel_, session_, messages_);
  answer.query().id = cursor.id;
  for (Column& c : cursor.columns)
    if (!answer.query().columns.push_back(util::move(c))) [[unlikely]] return no_memory();
  answer.expect_rows();
  UniquePointer<TextResultSet> result;
  DbResultList nested(allocator_);
  DbStatus status = collect(answer, request, false, &result, all ? &nested : nullptr, used, depth);
  if (status == DbStatus::Ok) status = keep(util::move(result), all, last, used);
  for (UniquePointer<IResultSet>& r : nested)
    if (status == DbStatus::Ok && !all->push_back(util::move(r))) [[unlikely]] status = no_memory();
  return status;
}

// The values that a block or a RETURNING clause gave its parameters: a row, or one for every row that was changed.
DbStatus OracleConnection::collect_returned(AnswerReader& answer, ArrayView<const Column> binds, UniquePointer<TextResultSet>* out) {
  UniquePointer<TextResultSet> result = UniquePointer<TextResultSet>::make(allocator_, allocator_);
  if (!result) [[unlikely]] return no_memory();
  uint64_t rows = 0;
  for (const AnswerReader::Returned& r : answer.returned()) {
    const Column& c = binds[r.bind];
    if (!result->add_column(c.name.view(), db_type_of(c))) [[unlikely]] return no_memory();
    rows = r.count > rows ? r.count : rows;
  }
  for (uint64_t row = 0; row < rows; ++row) {
    if (!result->begin_row()) [[unlikely]] return no_memory();
    uint64_t first = 0;
    for (const AnswerReader::Returned& r : answer.returned()) {
      Cell cell;
      if (row < r.count) (void)answer.cells().try_get(first + row, &cell);
      first += r.count;
      const DbStatus status = add_value(answer, cell, result.get(), max_result_bytes_);
      if (status != DbStatus::Ok) [[unlikely]] return status;
    }
  }
  *out = util::move(result);
  return DbStatus::Ok;
}

// Hands a result over. For a program that wants only one, rows are worth more than the mere word that something was done.
DbStatus OracleConnection::keep(UniquePointer<TextResultSet> result, DbResultList* all, UniquePointer<IResultSet>* last, uint64_t* used) {
  *used += result->bytes_used() + kResultCost;
  if (*used > max_result_bytes_ + kResultCost) [[unlikely]] return refuse(DbStatus::TooLarge, "the result is larger than the limit");
  UniquePointer<IResultSet> kept(util::move(result));
  if (last && (!*last || (*last)->column_count() == 0)) *last = util::move(kept);
  else if (all && !all->push_back(util::move(kept))) [[unlikely]] return no_memory();
  return DbStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Statements

DbStatus OracleConnection::run(StringView sql, ArrayView<const DbParam> params, DbResultList* all, UniquePointer<IResultSet>* last) {
  if (last) last->reset();
  if (!open_) [[unlikely]] return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  clear_cancel();
  constexpr uint64_t kMaxText = 1u << 30;
  if (!valid_utf8(sql) || sql.size() >= kMaxText) [[unlikely]] return refuse(DbStatus::InvalidArgument, "the SQL is not valid UTF-8, or too long");
  if (params.size() > kMaxParameters) [[unlikely]] return refuse(DbStatus::InvalidArgument, "Oracle takes no more than 65535 parameters");
  for (const DbParam& p : params) {
    if (p.kind == DbParam::Kind::Text && (!valid_utf8(p.text) || p.text.size() >= kMaxText)) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a text value is not valid UTF-8, or too long");
    if (p.kind == DbParam::Kind::Bytes && p.bytes.size() >= kMaxText) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a binary value is too long");
  }
  List<SqlSpan> statements(allocator_);
  if (!split_script(sql, SqlDialect::Oracle, &statements)) [[unlikely]] return no_memory();
  if (!params.empty() && statements.count() > 1) [[unlikely]] return refuse(DbStatus::InvalidArgument, "only one statement can be run with parameters");
  uint64_t used = 0;
  if (statements.empty()) {   // nothing, or only comments
    UniquePointer<TextResultSet> nothing = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!nothing) [[unlikely]] return no_memory();
    return last ? keep(util::move(nothing), nullptr, last, &used) : DbStatus::Ok;
  }
  for (const SqlSpan& span : statements) {
    if (cancel_requested()) {
      clear_cancel();
      return refuse(DbStatus::Cancelled, "the statement was cancelled");
    }
    if (last) last->reset();
    Request request;
    request.sql = sql.substr(span.begin, span.end - span.begin);
    request.params = params;
    request.script = sql;
    request.offset = span.begin;
    const DbStatus status = run_statement(request, all, last, &used);
    if (status != DbStatus::Ok) {
      if (last) last->reset();
      return status;
    }
  }
  return DbStatus::Ok;
}

DbStatus OracleConnection::ask(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* rows) {
  if (rows) rows->reset();
  Request request;
  request.sql = request.script = sql;
  request.params = params;
  request.quietly = true;
  uint64_t used = 0;
  return run_statement(request, nullptr, rows, &used);
}

// Undoes what a statement that failed outside of a transaction left behind. What went wrong before stays the error.
void OracleConnection::undo_quietly() {
  DbError first = util::move(error_);
  error_.clear();
  (void)simple_call(function::kRollback);
  error_ = util::move(first);
}

DbStatus OracleConnection::run_statement(const Request& request, DbResultList* all, UniquePointer<IResultSet>* last, uint64_t* used) {
  asked_ = out_of_time_ = false;
  Request own = request;
  const StatementInfo info = examine(own.sql);
  // (a query that begins with functions in PL/SQL is ended by "/", and keeps a ';' that the server does not take)
  if (info.kind == StatementKind::Query || info.kind == StatementKind::Change)
    while (own.sql.ends_with(';')) own.sql = own.sql.first(own.sql.size() - 1).trimmed();
  String text(allocator_);
  uint32_t markers = 0;
  if (!translate_markers(own.sql, &text, &markers)) [[unlikely]] return no_memory();
  if (markers != own.params.size()) [[unlikely]] {
    String why(allocator_);
    if (!why.append("the SQL has ") || !why.append_uint(markers) || !why.append(" parameter markers (?) but ") || !why.append_uint(own.params.size()) || !why.append(" values were given")) [[unlikely]]
      return no_memory();
    return refuse(DbStatus::InvalidArgument, why.view());
  }
  List<Column> columns(allocator_);
  List<Bind> binds(allocator_);
  ByteBuffer values(allocator_);
  DbStatus status = make_binds(own, info, &columns, &binds, &values);
  AnswerReader answer(allocator_, channel_, session_, messages_);
  if (status == DbStatus::Ok) {
    out_.clear();
    MessageWriter out(&out_);
    const bool commit = !explicit_ && (info.kind == StatementKind::Change || info.kind == StatementKind::Block);
    put_execute(out, text.view(), info, columns.view(), binds.view(), values.view(), commit);
    if (!out.ok()) [[unlikely]] status = no_memory();
  }
  if (status == DbStatus::Ok) {
    answer.allow(*used < max_result_bytes_ ? max_result_bytes_ - *used : 0);
    if (!columns.empty() && info.kind != StatementKind::Query) answer.expect_values(columns.view(), info.returning, info.first_returned);
    status = call(answer);
  }
  if (status == DbStatus::Ok) status = answer.error() ? server_error(answer, &own) : finish_statement(own, info, answer, columns.view(), all, last, used);
  // What the statement left open is closed with the next call.
  close_cursor(answer.query().id);
  for (const UniquePointer<Cursor>& c : answer.cursors()) close_cursor(c->id);
  for (const UniquePointer<Cursor>& c : answer.implicit_results()) close_cursor(c->id);
  for (const Bind& b : binds)
    if (b.form == Bind::Form::Locator) free_if_temporary(b.bytes(values.view()));
  if (!open_) [[unlikely]] return status;

  if (status == DbStatus::Ok) {
    if (info.transaction == TransactionWord::Starts) explicit_ = true;
    if (info.transaction == TransactionWord::Ends || info.kind == StatementKind::Definition) explicit_ = false;
    if (!explicit_ && session_.transaction_open) status = simple_call(function::kCommit);
  } else if (!explicit_ && session_.transaction_open) {
    undo_quietly();
  }
  if (request.quietly || !open_) return status;
  if (status == DbStatus::Ok && answer.compiled_with_errors()) read_compile_errors(info.compiled);
  if (has_output_ && open_ && (info.kind == StatementKind::Block || (all && info.kind != StatementKind::Definition && info.kind != StatementKind::Other))) read_output();
  return open_ ? status : error_.status;
}

DbStatus OracleConnection::finish_statement(const Request& request, const StatementInfo& info, AnswerReader& answer, ArrayView<const Column> binds, DbResultList* all,
                                            UniquePointer<IResultSet>* last, uint64_t* used) {
  UniquePointer<TextResultSet> result;
  DbResultList nested(allocator_);
  DbStatus status = DbStatus::Ok;
  if (!answer.query().columns.empty()) {
    status = collect(answer, request, true, &result, all ? &nested : nullptr, used, 0);
  } else if (answer.too_large()) {
    status = refuse(DbStatus::TooLarge, "the result is larger than the limit");
  } else {
    if (!answer.returned().empty()) {
      status = collect_returned(answer, binds, &result);
    } else {
      result = UniquePointer<TextResultSet>::make(allocator_, allocator_);
      if (!result) [[unlikely]] return no_memory();
    }
    if (status == DbStatus::Ok) {
      const bool change = info.kind == StatementKind::Change;
      String command(allocator_);
      if (!append_statement_name(&command, request.sql) || (change && (!command.push_back(' ') || !command.append_uint(answer.rows_changed())))) [[unlikely]] return no_memory();
      result->set_command(command.view(), change ? answer.rows_changed() : 0);
    }
  }
  if (status != DbStatus::Ok) return status;
  status = keep(util::move(result), all, last, used);
  for (UniquePointer<IResultSet>& r : nested)
    if (status == DbStatus::Ok && !all->push_back(util::move(r))) [[unlikely]] status = no_memory();
  for (UniquePointer<Cursor>& c : answer.implicit_results()) {
    if (status != DbStatus::Ok) [[unlikely]] break;
    if (!all && (!last || (*last)->column_count() != 0)) break;   // (nobody wants it)
    status = collect_cursor(*c, request, all, last, used, 0);
  }
  return status;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// What else the server has to say

// What PL/SQL wrote with DBMS_OUTPUT since the last time. Whether the statement itself worked does not change.
void OracleConnection::read_output() {
  // (lines that fit come in one text, the first one that does not by itself)
  constexpr StringView kRead =
      "DECLARE l VARCHAR2(32767); s INTEGER; t VARCHAR2(32767); m INTEGER := 0; BEGIN LOOP DBMS_OUTPUT.GET_LINE(l, s); EXIT WHEN s != 0; "
      "IF NVL(LENGTHB(t), 0) + NVL(LENGTHB(l), 0) + 1 > ? THEN m := 1; EXIT; END IF; t := t || l || CHR(10); l := NULL; END LOOP; "
      "? := t; ? := CASE m WHEN 1 THEN l END; ? := m; END;";
  DbError first = util::move(error_);
  error_.clear();
  // (text of another character set can become three times as long on its way)
  const DbParam params[4] = {DbParam::from_int(is_unicode(session_.charset) ? kLongestPlsql : kLongestPlsql / 4), DbParam(), DbParam(), DbParam()};
  bool fits = true;
  for (bool more = true; more && fits && open_ && messages_.size() < AnswerReader::kMaxMessages;) {
    UniquePointer<IResultSet> rows;
    if (ask(kRead, ArrayView<const DbParam>(params), &rows) != DbStatus::Ok || !rows || rows->row_count() != 1 || rows->column_count() != 3) [[unlikely]] {
      fits = !open_ || messages_.append("(the output of DBMS_OUTPUT could not be read)\n");
      break;
    }
    more = rows->text(0, 2).equals("1");
    fits = messages_.append(rows->text(0, 0)) && (!more || (messages_.append(rows->text(0, 1)) && messages_.push_back('\n')));
  }
  if (!open_) return;   // (then that is the error)
  error_ = util::move(first);
}

// A procedure with mistakes in it is made all the same; what the mistakes are has to be asked for.
void OracleConnection::read_compile_errors(const CompiledObject& object) {
  if (object.type.empty()) {
    (void)messages_.append("(it was made, but with compilation errors)\n");
    return;
  }
  String schema(allocator_), name(allocator_), body(allocator_);
  bool fits = append_catalog_name(&schema, object.schema) && append_catalog_name(&name, object.name) && body.append(object.type) && (!object.with_body || body.append(" BODY"));
  const DbParam params[4] = {DbParam::from_text(schema.view()), DbParam::from_text(name.view()), DbParam::from_text(object.type), DbParam::from_text(body.view())};
  UniquePointer<IResultSet> rows;
  if (fits && ask("SELECT TYPE, LINE, POSITION, TEXT FROM ALL_ERRORS WHERE OWNER = NVL(?, SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA')) AND NAME = ? AND TYPE IN (?, ?) ORDER BY TYPE, SEQUENCE",
                  ArrayView<const DbParam>(params), &rows) == DbStatus::Ok && rows && rows->row_count()) {
    for (uint64_t r = 0; r < rows->row_count() && fits && messages_.size() < AnswerReader::kMaxMessages; ++r)
      fits = messages_.append(rows->text(r, 0)) && messages_.push_back(' ') && messages_.append(name.view()) && messages_.append(", line ") && messages_.append(rows->text(r, 1)) &&
             messages_.append(", column ") && messages_.append(rows->text(r, 2)) && messages_.append(": ") && messages_.append(rows->text(r, 3).trimmed()) && messages_.push_back('\n');
    return;
  }
  if (!open_) return;
  error_.clear();
  (void)messages_.append("(it was made, but with compilation errors)\n");
}

}  // namespace database::oracle
