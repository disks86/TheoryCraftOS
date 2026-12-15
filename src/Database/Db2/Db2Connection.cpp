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

#include "Database/Db2/Db2Connection.hpp"
#include "Database/Db2/Db2Messages.hpp"
#include "Utility/Move.hpp"

namespace database::db2 {

namespace {
constexpr uint32_t kBlockSize = 32767;             // of the blocks that rows come in
constexpr uint64_t kObjectSlack = 1u << 20;        // how much longer than the limit of a result an object may be: that of other things than values
constexpr uint64_t kResultCost = 256;              // what each result counts for besides its values
constexpr uint32_t kReferencePiece = 1u << 20;     // how much of a large object is asked for at a time
constexpr uint32_t kMaxWarnings = 16;
constexpr uint32_t kMaxIdleBlocks = 10;            // how often a query may answer with nothing at all
constexpr uint32_t kPackageSections = 65;          // of SYSSH200
constexpr int32_t kNoMoreRows = 100, kInterrupted = -952, kNoPackage = -805;

// COMMIT or ROLLBACK, with WORK or without, and nothing else: not ROLLBACK TO SAVEPOINT.
bool ends_transaction(StringView sql, uint16_t* command) {
  StringView words[3];
  uint32_t count = 0;
  while (count < 3) {
    sql = sql.trimmed();
    if (sql.starts_with("--")) {
      const uint64_t end = sql.find('\n');
      sql = end == StringView::npos ? StringView() : sql.substr(end);
      continue;
    }
    if (sql.empty()) break;
    uint64_t n = 0;
    while (n < sql.size() && sql[n] != ' ' && sql[n] != '\t' && sql[n] != '\r' && sql[n] != '\n') ++n;
    words[count++] = sql.first(n);
    sql = sql.substr(n);
  }
  const bool commit = words[0].equals_ignore_case("COMMIT"), rollback = words[0].equals_ignore_case("ROLLBACK");
  *command = commit ? cp::kRdbCmm : cp::kRdbRllBck;
  return (commit || rollback) && (count == 1 || (count == 2 && words[1].equals_ignore_case("WORK")));
}
}  // namespace

// What an answer said, beside the rows.
struct Db2Connection::Outcome {
  explicit Outcome(allocators::IAllocator& allocator) : error(allocator), warnings(allocator), flags(allocator), message(allocator) {}
  SqlCa error;                    // the first one
  bool failed = false;            // there is an error in `error`, or else in `message`
  bool has_sqlca = false;
  List<SqlCa> warnings;
  String flags;                   // warnings without a code, a line each
  DbError message;                // of the protocol itself
  uint64_t rows = 0;              // how many were changed
  bool rolled_back = false;       // the server has ended the transaction
  bool too_large = false;
  bool no_memory = false;
  bool cancelled = false;         // between two blocks
  bool interrupted = false;       // the server was told to stop
  bool out_of_time = false;       // because it took too long
  // Something that means that the rest is of no use.
  bool stopped() const { return failed || too_large || no_memory || cancelled; }
  void add(SqlCa&& ca);
  void clear() {
    error = SqlCa(error.tokens.allocator());
    warnings.clear();
    flags.clear();
    message.clear();
    rows = 0;
    failed = has_sqlca = rolled_back = too_large = no_memory = cancelled = interrupted = out_of_time = false;
  }
};

void Db2Connection::Outcome::add(SqlCa&& ca) {
  if (!ca.present) {
    rows = 0;
    return;
  }
  rows = ca.rows();
  String lines(flags.allocator());
  if (!append_warning_flags(&lines, ca)) [[unlikely]] no_memory = true;
  StringView rest = lines.view(), line;
  while (rest.next_token('\n', &line))   // (the same comes when a statement is prepared and when it runs)
    if (!flags.view().contains(line) && (!flags.append(line) || !flags.push_back('\n'))) [[unlikely]] no_memory = true;
  if (ca.code < 0) {
    if (has_sqlca) return;
    error = util::move(ca);
    failed = has_sqlca = true;
    return;
  }
  // (464 and 466 only say that a procedure gives results, which can be seen)
  if (ca.code == 0 || ca.code == kNoMoreRows || ca.code == 464 || ca.code == 466 || warnings.count() >= kMaxWarnings) return;
  for (const SqlCa& w : warnings)
    if (w.code == ca.code && w.tokens.equals(ca.tokens.view())) return;
  if (!warnings.push_back(util::move(ca))) [[unlikely]] no_memory = true;
}

// A query that is open on the server, or was, and what came of it.
struct Db2Connection::Cursor {
  explicit Cursor(allocators::IAllocator& allocator) : package(allocator), columns(allocator), names(allocator), rows(allocator), objects(allocator), extents(allocator), result(UniquePointer<TextResultSet>::make(allocator, allocator)) {}
  // A large object that came by itself.
  struct Extent {
    uint64_t offset, size;
  };
  ByteBuffer package;            // and section
  uint8_t instance[8] = {};      // tells it from others of the same section
  uint16_t number = 1;           // of the command that opened it: those that go on with it have the same
  bool has_instance = false;
  bool ended = false;            // the server has closed it
  bool at_end = false;           // there are no more rows (that of a procedure stays open then, until it is closed)
  bool described = false;
  bool of_procedure = false;
  ServerTypes types;
  List<RowColumn> columns;
  List<SqlColumn> names;
  ByteBuffer rows;               // what was not read yet
  uint64_t at = 0;               // where the next row starts
  ByteBuffer objects;
  List<Extent> extents;
  uint64_t next_object = 0;
  UniquePointer<TextResultSet> result;

  uint64_t size() const { return rows.size() + objects.size() + (result ? result->bytes_used() : 0); }
};

// The answer to one statement: the results it has, and what is still open.
class Db2Connection::Execution {
 public:
  Execution(Db2Connection& connection, Outcome& outcome, uint64_t budget)
      : c_(connection), a_(connection.allocator_), outcome_(outcome), budget_(budget), cursors_(a_), packages_(a_), parameters_(a_), parameter_objects_(a_), parameter_extents_(a_), text_(a_) {}

  // Takes an object of the answer. False if it is none of those that make up results.
  bool take(const DrdaReply& reply);
  // Reads the rows that have come, and fetches the rest. Anything but Ok: the connection is broken.
  DbStatus finish(ArrayView<const SqlColumn> columns, ArrayView<const SqlColumn> inputs);
  // Gives the results to `results`.
  [[nodiscard]] bool give(StringView name, ResultList* results);

 private:
  using Values = List<RowValue>;
  struct Row {
    Scan scan = Scan::Ok;
    bool has_values = false;
    bool no_more = false;   // it says that there are no more
    uint32_t objects = 0;   // how many of them come by themselves
  };
  Row read_row(ServerReader& in, ArrayView<const RowColumn> columns, Values* values);
  bool open_cursor(ConstByteView body, uint16_t number);
  void take_packages(ConstByteView list);
  bool describe(Cursor& cursor, ArrayView<const SqlColumn> columns);
  DbStatus read_rows(Cursor& cursor);
  DbStatus read_parameters(ArrayView<const SqlColumn> inputs);
  DbStatus add_value(TextResultSet& result, const RowColumn& column, const ServerTypes& types, const RowValue& value, ConstByteView object, bool marked);
  DbStatus fetch(Cursor& cursor);
  DbStatus fetch_reference(const Cursor& cursor, uint64_t reference, ByteBuffer* out);
  DbStatus close_cursor(Cursor& cursor);
  DbStatus look(Parsed p);
  void keep(ByteBuffer* to, ConstByteView bytes);
  uint64_t used() const;

  Db2Connection& c_;
  allocators::IAllocator& a_;
  Outcome& outcome_;
  uint64_t budget_;
  List<UniquePointer<Cursor>> cursors_;
  Cursor* current_ = nullptr;            // whose rows are coming
  List<UniquePointer<ByteBuffer>> packages_;   // of the results of a procedure, in order
  ByteBuffer parameters_;                // an SQLDTARD: the output parameters of a procedure
  ServerTypes parameter_types_;
  bool has_parameters_ = false;
  ByteBuffer parameter_objects_;
  List<Cursor::Extent> parameter_extents_;
  UniquePointer<TextResultSet> parameter_result_;
  String text_;
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------

Db2Connection::Db2Connection(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<stream::IStream> stream)
    : allocator_(allocator),
      channel_(allocator, util::move(stream)),
      request_(allocator),
      server_(allocator),
      package_(allocator),
      messages_(allocator),
      error_(allocator),
      query_timeout_ms_(options.query_timeout_ms),
      max_result_bytes_(options.max_result_bytes),
      transport_(transport),
      interrupt_token_(allocator),
      host_(allocator),
      database_(allocator),
      program_(allocator),
      port_(options.port),
      tls_(options.tls),
      connect_timeout_ms_(options.connect_timeout_ms) {}

Db2Connection::~Db2Connection() { close(); }

void Db2Connection::close() {
  if (!open_) return;
  open_ = false;
  channel_.close();   // (DRDA has no goodbye: the server rolls back what is open when the connection ends)
}

DbStatus Db2Connection::refuse(DbStatus status, StringView text) {
  error_.set(status, text);
  return status;
}

DbStatus Db2Connection::broken(DbStatus status, StringView text) {
  error_.set(status, text);
  close();
  return status;
}

// --- The conversation

template <class F>
DbStatus Db2Connection::converse(Outcome& outcome, F&& f) {
  if (!request_.finish()) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");   // (the server may be in the middle of something)
  if (!channel_.send(request_, query_timeout_ms_)) [[unlikely]] return broken(channel_.status(), channel_.error_text());
  const uint64_t limit = max_result_bytes_ < ~uint64_t{0} - kObjectSlack ? max_result_bytes_ + kObjectSlack : max_result_bytes_;
  channel_.start_answer(query_timeout_ms_, limit, this, this);
  answer_types_ = server_.types;
  const uint16_t first = request_.first_number(), last = request_.last_number();
  for (DrdaReply reply;;) {
    if (!channel_.read(&reply)) [[unlikely]] return broken(channel_.status(), channel_.error_text());
    if (reply.number < first || reply.number > last) [[unlikely]] return broken(DbStatus::Protocol, "the server answered a command that was not sent");
    if (reply.code_point == cp::kTypDefNam) {
      if (!answer_types_.set_name(reply.body)) [[unlikely]] return broken(DbStatus::NotSupported, "the server writes its numbers in a way that this driver cannot read");
    } else if (reply.code_point == cp::kTypDefOvr) {
      if (!answer_types_.set_ccsids(reply.body)) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer cannot be read");
    } else {
      outcome.too_large |= reply.too_large;
      if (!reply.too_large && !f(reply)) note(reply, outcome);
    }
    if (!channel_.ok()) [[unlikely]] return broken(channel_.status(), channel_.error_text());
    // (after an error the server leaves out the rest of the commands)
    if (reply.last && (reply.number == last || outcome.failed)) break;
  }
  if (outcome.rolled_back) in_transaction_ = false;
  if (channel_.interrupted()) {
    outcome.interrupted = true;
    outcome.out_of_time = channel_.out_of_time();
  }
  return DbStatus::Ok;
}

// What is the same in all answers.
void Db2Connection::note(const DrdaReply& reply, Outcome& outcome) {
  if (reply.code_point == cp::kSqlCard) {
    ServerReader in(reply.body, answer_types_);
    SqlCa ca(allocator_);
    const Parsed p = read_sqlca(in, server_.sql_level, &ca);
    if (p == Parsed::Short) [[unlikely]] return channel_.fail(DbStatus::Protocol, "the server's report about the statement cannot be read");
    if (p == Parsed::OutOfMemory) [[unlikely]] outcome.no_memory = true;
    const int32_t code = ca.code;
    outcome.rolled_back |= code == -911 || code == -1229 || code == -1476;
    outcome.add(util::move(ca));
    return;
  }
  if (reply.kind != dss::kReply) return;   // (objects that only matter to others: measurements, changed settings)
  const ReplyMessage m = read_reply_message(reply.code_point, reply.body);
  if (reply.code_point == cp::kAbnUowRm) outcome.rolled_back = true;
  if (m.severity < severity::kError || outcome.message.status != DbStatus::Ok) return;
  set_error(&outcome.message, m);
  outcome.failed = true;
}

// --- Results

uint64_t Db2Connection::Execution::used() const {
  uint64_t n = parameters_.size() + parameter_objects_.size();
  for (const UniquePointer<Cursor>& c : cursors_) n += c->size() + kResultCost;
  return n;
}

// Keeps bytes of the answer, if they are not too many.
void Db2Connection::Execution::keep(ByteBuffer* to, ConstByteView bytes) {
  const uint64_t n = used();
  if (n > budget_ || bytes.size() > budget_ - n) outcome_.too_large = true;
  else if (!to->append(bytes)) [[unlikely]] outcome_.no_memory = true;
}

DbStatus Db2Connection::Execution::look(Parsed p) {
  if (p == Parsed::OutOfMemory) [[unlikely]] outcome_.no_memory = true;
  if (p == Parsed::Short) [[unlikely]] c_.channel_.fail(DbStatus::Protocol, "the server's description of the columns cannot be read");
  return p == Parsed::Short ? DbStatus::Protocol : DbStatus::Ok;
}

bool Db2Connection::Execution::open_cursor(ConstByteView body, uint16_t number) {
  UniquePointer<Cursor> cursor = UniquePointer<Cursor>::make(a_, a_);
  current_ = nullptr;
  if (!cursor || !cursor->result) [[unlikely]] return false;
  const uint64_t index = cursors_.count();
  cursor->of_procedure = packages_.count() != 0;
  if (!cursor->package.append(index < packages_.count() ? packages_[index]->view() : c_.package_.view())) [[unlikely]] return false;
  ConstByteView instance;
  if (find_parameter(body, cp::kQryInsId, &instance) && instance.size() == sizeof cursor->instance) cursor->has_instance = ByteView(cursor->instance).copy_from(instance);
  cursor->types = c_.answer_types_;
  cursor->number = number;
  Cursor* const opened = cursor.get();
  if (!cursors_.push_back(util::move(cursor))) [[unlikely]] return false;
  current_ = opened;
  return true;
}

// The names of the sections that a procedure's results are read from: an object for each, or just one behind the other.
void Db2Connection::Execution::take_packages(ConstByteView list) {
  constexpr uint64_t kPlainName = 64;
  const bool objects = list.size() >= 4 && number_of(list.subview(2, 2)) == cp::kPkgNamCsn;
  const auto add = [&](ConstByteView name) {
    UniquePointer<ByteBuffer> copy = UniquePointer<ByteBuffer>::make(a_, a_);
    if (!copy || !copy->append(name) || !packages_.push_back(util::move(copy))) [[unlikely]] outcome_.no_memory = true;
  };
  if (objects) {
    if (!for_each_parameter(list, [&](uint16_t, ConstByteView value) { add(value); })) [[unlikely]] c_.channel_.fail(DbStatus::Protocol, "the server's list of results cannot be read");
    return;
  }
  for (; list.size() >= kPlainName; list = list.subview(kPlainName)) add(list.first(kPlainName));
}

bool Db2Connection::Execution::take(const DrdaReply& reply) {
  switch (reply.code_point) {
    case cp::kRslSetRm: {
      ConstByteView list;
      if (find_parameter(reply.body, cp::kPkgSnLst, &list)) take_packages(list);
      return true;
    }
    case cp::kOpnQryRm:
      if (!open_cursor(reply.body, reply.number)) [[unlikely]] outcome_.no_memory = true;
      return true;
    case cp::kQryDsc:
      if (current_ && !current_->described) {
        current_->described = true;
        current_->types = c_.answer_types_;
        (void)look(read_row_description(reply.body, &current_->columns));
      }
      return true;
    case cp::kQryDta:
      if (!current_ || !current_->described) [[unlikely]] {
        if (!outcome_.stopped()) c_.channel_.fail(DbStatus::Protocol, "the server sent rows without saying what is in them");
        return true;
      }
      if (!outcome_.stopped()) keep(&current_->rows, reply.body);
      return true;
    case cp::kExtDta: {
      if (outcome_.stopped()) return true;
      ByteBuffer& to = current_ ? current_->objects : parameter_objects_;
      const uint64_t at = to.size();
      keep(&to, reply.body);
      if (!outcome_.stopped() && !(current_ ? current_->extents : parameter_extents_).push_back(Cursor::Extent{at, reply.body.size()})) [[unlikely]] outcome_.no_memory = true;
      return true;
    }
    case cp::kEndQryRm: {
      if (current_) current_->ended = true;
      return read_reply_message(reply.code_point, reply.body).severity < severity::kSevere;   // (4 at its end, 8 when an error ended it, which an SQLCARD is about)
    }
    case cp::kSqlDard:
    case cp::kSqlCinRd: {
      if (!current_) return reply.code_point == cp::kSqlCinRd;
      SqlCa ca(a_);
      SqlDaShape shape = c_.sqlda_shape_;
      const Parsed p = read_sqlda(a_, reply.body, c_.answer_types_, c_.server_.sql_level, reply.code_point == cp::kSqlDard, &ca, &shape, &current_->names);
      if (p == Parsed::OutOfMemory) [[unlikely]] outcome_.no_memory = true;   // (names that cannot be read are left out)
      if (p == Parsed::Ok) outcome_.add(util::move(ca));
      return true;
    }
    case cp::kSqlDtaRd:
      has_parameters_ = true;
      parameter_types_ = c_.answer_types_;
      keep(&parameters_, reply.body);
      return true;
    default: return false;
  }
}

// Reads one row, or as much of it as there is. Without values: a row that only reports something.
Db2Connection::Execution::Row Db2Connection::Execution::read_row(ServerReader& in, ArrayView<const RowColumn> columns, Values* values) {
  Row row;
  values->clear();
  SqlCa ca(a_);
  const Parsed p = read_sqlca(in, c_.server_.sql_level, &ca);
  const uint8_t indicator = in.u8();
  if (p == Parsed::OutOfMemory) [[unlikely]] outcome_.no_memory = true;
  if (p != Parsed::Ok || !in.ok()) {
    row.scan = Scan::More;
    return row;
  }
  row.has_values = indicator != 0xFF;
  row.no_more = ca.present && ca.code == kNoMoreRows;
  for (const RowColumn& column : columns) {
    if (!row.has_values) break;
    RowValue value;
    row.scan = read_value(column, in, &value);
    if (row.scan != Scan::Ok) return row;
    row.objects += value.kind == RowValue::Kind::External;
    if (!values->push_back(value)) [[unlikely]] {
      outcome_.no_memory = true;
      break;
    }
  }
  if (ca.present) outcome_.add(util::move(ca));
  return row;
}

// Adds a value to the row. `object`: what came for it by itself; `marked`: with a byte before it that says whether it is NULL.
DbStatus Db2Connection::Execution::add_value(TextResultSet& result, const RowColumn& column, const ServerTypes& types, const RowValue& value, ConstByteView object, bool marked) {
  ConstByteView bytes = value.bytes;
  bool null = value.kind == RowValue::Kind::Null;
  if (value.kind != RowValue::Kind::Here && !null) {
    bytes = object;
    if (marked) {
      null = bytes.empty() || (bytes[0] & 0x80) != 0;
      bytes = bytes.empty() ? bytes : bytes.subview(1);
    }
  }
  const uint64_t n = used();
  if (n > budget_ || bytes.size() > budget_ - n) {
    outcome_.too_large = true;
    return DbStatus::Ok;
  }
  text_.clear();
  const ValueText written = null ? ValueText::Ok : append_value(column, types, bytes, &text_);
  if (written == ValueText::Malformed) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server sent a value that cannot be read");
  if (written == ValueText::OutOfMemory || !(null ? result.add_null() : result.add_cell(text_.view()))) [[unlikely]] outcome_.no_memory = true;
  return DbStatus::Ok;
}

bool Db2Connection::Execution::describe(Cursor& cursor, ArrayView<const SqlColumn> columns) {
  if (cursor.result->column_count()) return true;
  if (cursor.names.count()) columns = cursor.names.view();
  const bool named = columns.size() == cursor.columns.count() || cursor.columns.count() == 0;
  for (uint64_t i = 0; i < cursor.columns.count() || (cursor.columns.count() == 0 && i < columns.size()); ++i) {
    text_.clear();
    if (named && !columns[i].name.empty() ? !text_.append(columns[i].name.view()) : !text_.append_uint(i + 1)) [[unlikely]] return false;   // (as Db2 does: by its place)
    if (!cursor.result->add_column(text_.view(), i < cursor.columns.count() ? db_type_of(cursor.columns[i]) : db_type_of(columns[i]))) [[unlikely]] return false;
  }
  return true;
}

// Reads the rows that are there whole, with all their large objects.
DbStatus Db2Connection::Execution::read_rows(Cursor& cursor) {
  Values values(a_);
  while (cursor.at < cursor.rows.size() && !outcome_.stopped()) {
    ServerReader in(cursor.rows.view().subview(cursor.at), cursor.types);
    const Row row = read_row(in, cursor.columns.view(), &values);
    if (outcome_.no_memory) [[unlikely]] break;
    if (row.scan == Scan::Malformed) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server sent a row that cannot be read");
    if (row.scan == Scan::More || row.objects > cursor.extents.count() - cursor.next_object) break;   // (the rest comes with the next block)
    cursor.at += in.position();
    cursor.at_end |= row.no_more;
    if (!row.has_values || cursor.columns.count() == 0) continue;
    if (!cursor.result->begin_row()) [[unlikely]] outcome_.no_memory = true;
    for (uint64_t i = 0; i < values.count() && !outcome_.stopped(); ++i) {
      const RowValue& v = values[i];
      ConstByteView object;
      ByteBuffer fetched(a_);
      if (v.kind == RowValue::Kind::External) {
        const Cursor::Extent& e = cursor.extents[cursor.next_object++];
        object = cursor.objects.view().subview(e.offset, e.size);
      } else if (v.kind == RowValue::Kind::Reference) {
        const DbStatus status = fetch_reference(cursor, v.reference, &fetched);
        if (status != DbStatus::Ok) [[unlikely]] return status;
        if (outcome_.stopped()) break;
        object = fetched.view();
      }
      const DbStatus status = add_value(*cursor.result, cursor.columns[i], cursor.types, v, object, v.kind == RowValue::Kind::External && cursor.columns[i].nullable);
      if (status != DbStatus::Ok) [[unlikely]] return status;
    }
  }
  // Only the row that is not complete stays.
  const uint64_t left = cursor.rows.size() - cursor.at;
  const ByteView all = cursor.rows.writable_view();
  all.copy_from(all.subview(cursor.at));
  cursor.rows.truncate(left);
  cursor.at = 0;
  if (cursor.next_object == cursor.extents.count()) {
    cursor.extents.clear();
    cursor.objects.clear();
    cursor.next_object = 0;
  }
  return DbStatus::Ok;
}

// Asks for a large object piece by piece (GETNXTCHK). It can be had as long as its row is the last one that was fetched.
DbStatus Db2Connection::Execution::fetch_reference(const Cursor& cursor, uint64_t reference, ByteBuffer* out) {
  for (bool done = false; !done && !outcome_.stopped();) {
    const uint64_t before = out->size();
    bool ended = false;
    DrdaRequest& r = c_.request_;
    r.clear(cursor.number);
    r.command(cp::kGetNxtChk);
    r.bytes(cp::kPkgNamCsn, cursor.package.view());
    if (cursor.has_instance) r.bytes(cp::kQryInsId, ConstByteView(cursor.instance));
    r.number64(cp::kGetNxtRef, reference);
    r.number64(cp::kGetNxtLen, kReferencePiece);
    const DbStatus status = c_.converse(outcome_, [&](const DrdaReply& reply) {
      if (reply.code_point == cp::kExtDta) {
        if (!reply.body.empty()) {
          const ConstByteView bytes = reply.body.subview(1);   // (whether it is NULL comes first, and it is not)
          const uint64_t n = used();
          if (n > budget_ || out->size() > budget_ - n || bytes.size() > budget_ - n - out->size()) outcome_.too_large = true;
          else if (!out->append(bytes)) [[unlikely]] outcome_.no_memory = true;
        }
        return true;
      }
      if (reply.code_point != cp::kEndDtaRm) return false;
      ConstByteView flag;
      const auto is_set = [&](uint16_t code_point) { return find_parameter(reply.body, code_point, &flag) && number_of(flag) == kTrue; };
      const auto is_clear = [&](uint16_t code_point) { return find_parameter(reply.body, code_point, &flag) && number_of(flag) == kFalse; };
      done = is_set(cp::kEndRef) || is_set(cp::kLstChk) || !(is_clear(cp::kEndRef) || is_clear(cp::kLstChk));
      ended = true;
      return read_reply_message(reply.code_point, reply.body).severity < severity::kError;
    });
    if (status != DbStatus::Ok) [[unlikely]] return status;
    if (!ended) done = true;
    if (!done && out->size() == before && !outcome_.stopped()) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server does not go on with a large object");
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Execution::close_cursor(Cursor& cursor) {
  DrdaRequest& r = c_.request_;
  r.clear(cursor.number);
  r.command(cp::kClsQry);
  r.bytes(cp::kPkgNamCsn, cursor.package.view());
  if (cursor.has_instance) r.bytes(cp::kQryInsId, ConstByteView(cursor.instance));
  cursor.ended = true;
  Outcome ignored(a_);   // (it may be closed already, for the reason that we close it for)
  return c_.converse(ignored, [](const DrdaReply&) { return false; });
}

// Fetches the rest of a query.
DbStatus Db2Connection::Execution::fetch(Cursor& cursor) {
  uint32_t idle = 0;
  while (!cursor.ended && !cursor.at_end && !outcome_.stopped()) {
    if (c_.cancel_requested()) {
      outcome_.cancelled = true;
      break;
    }
    DrdaRequest& r = c_.request_;
    r.clear(cursor.number);
    r.command(cp::kCntQry);
    r.bytes(cp::kPkgNamCsn, cursor.package.view());
    r.number32(cp::kQryBlkSz, kBlockSize);
    if (cursor.has_instance) r.bytes(cp::kQryInsId, ConstByteView(cursor.instance));
    r.flag(cp::kRtnExtDta, 2);   // with all the large objects
    if (cursor.of_procedure && c_.server_.sql_level >= 9) r.flag(cp::kFrePrvRef, kFalse);
    current_ = &cursor;
    const uint64_t rows = cursor.result->row_count(), part = cursor.rows.size();
    const DbStatus status = c_.converse(outcome_, [this](const DrdaReply& reply) { return take(reply); });
    if (status != DbStatus::Ok) [[unlikely]] return status;
    const DbStatus read = read_rows(cursor);
    if (read != DbStatus::Ok) [[unlikely]] return read;
    // (a row can be longer than a block: then more of it is progress)
    idle = cursor.result->row_count() == rows && cursor.rows.size() <= part ? idle + 1 : 0;
    if (idle > kMaxIdleBlocks && !cursor.ended && !cursor.at_end) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server does not go on with the query");
  }
  return cursor.at_end && !cursor.ended && !outcome_.stopped() ? close_cursor(cursor) : DbStatus::Ok;
}

// The output parameters of a procedure, as a row.
DbStatus Db2Connection::Execution::read_parameters(ArrayView<const SqlColumn> inputs) {
  ConstByteView description, data;
  List<RowColumn> columns(a_);
  Values values(a_);
  if (!find_parameter(parameters_.view(), cp::kFdoDsc, &description) || !find_parameter(parameters_.view(), cp::kFdoDta, &data)) [[unlikely]]
    return c_.broken(DbStatus::Protocol, "the server's answer about the parameters of the procedure cannot be read");
  const Parsed p = read_row_description(description, &columns);
  if (p == Parsed::Short) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server's answer about the parameters of the procedure cannot be read");
  ServerReader in(data, parameter_types_);
  const Row row = read_row(in, columns.view(), &values);
  if (p == Parsed::OutOfMemory || outcome_.no_memory) [[unlikely]] {
    outcome_.no_memory = true;
    return DbStatus::Ok;
  }
  if (row.scan != Scan::Ok) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server's answer about the parameters of the procedure cannot be read");
  if (!row.has_values || outcome_.stopped() || columns.count() == 0) return DbStatus::Ok;

  // Their large objects come at the very end: they are then behind those of the last result.
  ByteBuffer* objects = &parameter_objects_;
  List<Cursor::Extent>* extents = &parameter_extents_;
  if (extents->count() < row.objects && cursors_.count()) {
    Cursor& last = *cursors_[cursors_.count() - 1];
    objects = &last.objects;
    extents = &last.extents;
  }
  if (extents->count() < row.objects) [[unlikely]] return c_.broken(DbStatus::Protocol, "the server left out an output parameter");
  uint64_t next = extents->count() - row.objects;
  parameter_result_ = UniquePointer<TextResultSet>::make(a_, a_);
  bool fits = static_cast<bool>(parameter_result_);
  for (uint64_t i = 0; i < columns.count() && fits; ++i) {
    text_.clear();
    const bool named = inputs.size() == columns.count() && !inputs[i].name.empty();
    fits = (named ? text_.append(inputs[i].name.view()) : text_.append_uint(i + 1)) && parameter_result_->add_column(text_.view(), db_type_of(columns[i]));
  }
  fits = fits && parameter_result_->begin_row();
  if (!fits) [[unlikely]] {
    outcome_.no_memory = true;
    return DbStatus::Ok;
  }
  for (uint64_t i = 0; i < columns.count() && !outcome_.stopped(); ++i) {
    ConstByteView object;
    if (values[i].kind == RowValue::Kind::External) {
      const Cursor::Extent& e = (*extents)[next++];
      object = objects->view().subview(e.offset, e.size);
    } else if (values[i].kind == RowValue::Kind::Reference) [[unlikely]] {
      return c_.broken(DbStatus::Protocol, "the server sent a reference as an output parameter");
    }
    const DbStatus status = add_value(*parameter_result_, columns[i], parameter_types_, values[i], object, true);
    if (status != DbStatus::Ok) [[unlikely]] return status;
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Execution::finish(ArrayView<const SqlColumn> columns, ArrayView<const SqlColumn> inputs) {
  DbStatus status = DbStatus::Ok;
  if (has_parameters_ && !outcome_.stopped()) status = read_parameters(inputs);
  for (uint64_t i = 0; i < cursors_.count() && status == DbStatus::Ok; ++i) {
    Cursor& cursor = *cursors_[i];
    if (!outcome_.stopped() && !describe(cursor, cursor.of_procedure ? ArrayView<const SqlColumn>() : columns)) [[unlikely]] outcome_.no_memory = true;
    if (!outcome_.stopped()) status = read_rows(cursor);
    if (status == DbStatus::Ok && !outcome_.stopped()) status = fetch(cursor);
    if (status == DbStatus::Ok && !outcome_.stopped() && cursor.rows.size()) [[unlikely]] return c_.broken(DbStatus::Protocol, "the query ends in the middle of a row");
  }
  // What is open still, because something went wrong. (That the user wants it stopped is over with: closing it is not to be stopped.)
  if (status == DbStatus::Ok && outcome_.stopped()) {
    c_.clear_cancel();
    for (const UniquePointer<Cursor>& cursor : cursors_)
      if (!cursor->ended && status == DbStatus::Ok) status = close_cursor(*cursor);
  }
  return status;
}

bool Db2Connection::Execution::give(StringView name, ResultList* results) {
  const auto add = [&](UniquePointer<TextResultSet> result, uint64_t count, bool counted) {
    text_.clear();
    if (!result || !text_.append(name) || (counted && (!text_.push_back(' ') || !text_.append_uint(count)))) [[unlikely]] return false;
    result->set_command(text_.view(), count);
    return results->push_back(util::move(result));
  };
  const bool changes = name.equals("INSERT") || name.equals("UPDATE") || name.equals("DELETE") || name.equals("MERGE");
  if (parameter_result_ && !add(util::move(parameter_result_), 0, false)) [[unlikely]] return false;
  for (UniquePointer<Cursor>& cursor : cursors_) {
    const uint64_t rows = cursor->result->row_count();
    if (!add(util::move(cursor->result), rows, true)) [[unlikely]] return false;
  }
  return cursors_.count() || has_parameters_ || add(UniquePointer<TextResultSet>::make(a_, a_), changes ? outcome_.rows : 0, changes);
}

// --- Statements

DbStatus Db2Connection::prepare(StringView sql, bool describe_input, List<SqlColumn>* columns, List<SqlColumn>* inputs, bool* unclear, Outcome& outcome) {
  request_.clear();
  request_.command(cp::kPrpSqlStt);
  request_.bytes(cp::kPkgNamCsn, package_.view());
  request_.flag(cp::kRtnSqlDa, kTrue);
  request_.object(cp::kSqlStt);
  request_.raw8(0);   // not NULL
  request_.raw32(static_cast<uint32_t>(sql.size()));
  request_.raw(sql.bytes());
  request_.raw8(0xFF);   // and it is not there a second time in another code
  if (describe_input) {
    request_.command(cp::kDscSqlStt);
    request_.bytes(cp::kPkgNamCsn, package_.view());
    request_.flag(cp::kTypSqlDa, 1);   // of the parameters
  }
  *unclear = true;
  return converse(outcome, [&](const DrdaReply& reply) {
    const bool about_input = reply.number == 2;
    if (reply.code_point == cp::kSqlDard) {
      SqlCa ca(allocator_);
      const Parsed p = read_sqlda(allocator_, reply.body, answer_types_, server_.sql_level, true, &ca, &sqlda_shape_, about_input ? inputs : columns);
      if (p == Parsed::OutOfMemory) [[unlikely]] outcome.no_memory = true;
      if (about_input) return true;
      *unclear = p == Parsed::Short && columns->count() == 0;
      if (p == Parsed::Short && !ca.present && reply.body.empty()) [[unlikely]] channel_.fail(DbStatus::Protocol, "the server's description of the columns cannot be read");
      outcome.add(util::move(ca));
      return true;
    }
    // Not every server can say what parameters there are, and it can do without.
    return about_input && !outcome.failed && reply.code_point != cp::kAbnUowRm;
  });
}

// Db2 for z/OS and for i do not come with the packages that Db2's clients use: the first client makes them, and this is how. A cursor in every other section.
DbStatus Db2Connection::bind_package(Outcome& outcome) {
  constexpr uint32_t kCursorStability = 0x2442, kLimitedBlocks = 0x2417;
  ByteBuffer section(allocator_);
  String cursor(allocator_);
  const ConstByteView name = package_.view().first(package_.size() - 2);
  request_.clear();
  request_.command(cp::kBgnBnd);
  request_.bytes(cp::kPkgNamCt, name);
  request_.number16(cp::kPkgIsoLvl, kCursorStability);
  request_.number16(cp::kQryBlkCtl, kLimitedBlocks);
  for (uint32_t i = 1; i < kPackageSections; i += 2) {
    section.clear();
    cursor.clear();
    const uint8_t number[2] = {0, static_cast<uint8_t>(i)};
    if (!section.append(name) || !section.append(ConstByteView(number)) || !cursor.append("DECLARE SQL_CURSH200C") || !cursor.append_uint(i) || !cursor.append(" CURSOR WITH HOLD FOR STATEMENT") ||
        !cursor.append_uint((i - 1) * 10 + 1)) [[unlikely]] {
      outcome.no_memory = true;
      return DbStatus::Ok;
    }
    request_.command(cp::kBndSqlStt);
    request_.bytes(cp::kPkgNamCsn, section.view());
    request_.object(cp::kSqlStt);
    request_.raw8(0);
    request_.raw32(static_cast<uint32_t>(cursor.size()));
    request_.raw(cursor.view().bytes());
    request_.raw8(0xFF);
  }
  request_.command(cp::kEndBnd);
  request_.bytes(cp::kPkgNamCt, name);
  request_.number16(cp::kMaxSctNbr, kPackageSections);
  const DbStatus status = converse(outcome, [](const DrdaReply&) { return false; });
  if (status != DbStatus::Ok) [[unlikely]] return status;
  return outcome.failed ? DbStatus::Ok : end_transaction(cp::kRdbCmm, outcome);
}

DbStatus Db2Connection::perform(StringView sql, ArrayView<const DbParam> params, ResultList* results, Outcome& outcome) {
  List<SqlColumn> columns(allocator_), inputs(allocator_);
  String name(allocator_);
  if (!append_statement_name(&name, sql)) [[unlikely]] {
    outcome.no_memory = true;
    return DbStatus::Ok;
  }
  bool unclear = false;
  DbStatus status = prepare(sql, !params.empty(), &columns, &inputs, &unclear, outcome);
  if (status == DbStatus::Ok && outcome.has_sqlca && outcome.error.code == kNoPackage && !bind_tried_ && server_.product != Product::Derby && outcome.error.tokens.view().contains("SYSSH200")) {
    bind_tried_ = true;
    Outcome binding(allocator_);
    status = bind_package(binding);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    if (binding.failed) {
      if (!outcome.error.message.assign("The package NULLID.SYSSH200, which dynamic SQL runs in, is not there, and this user may not make it: somebody who may bind packages has to connect once.")) [[unlikely]]
        outcome.no_memory = true;
      return DbStatus::Ok;
    }
    outcome.clear();
    columns.clear();
    status = prepare(sql, !params.empty(), &columns, &inputs, &unclear, outcome);
  }
  if (status != DbStatus::Ok || outcome.stopped()) return status;
  if (inputs.count() && inputs.count() != params.size()) inputs.clear();

  const bool call = name.equals("CALL");
  const bool query = !call && (columns.count() || (unclear && (name.equals("SELECT") || name.equals("VALUES") || name.equals("WITH"))));
  uint64_t budget = max_result_bytes_;
  for (const UniquePointer<TextResultSet>& r : *results) {
    const uint64_t cost = r->bytes_used() + kResultCost;
    budget = budget > cost ? budget - cost : 0;
  }
  const bool newer = server_.sql_level >= 9;
  request_.clear();
  request_.command(query ? cp::kOpnQry : cp::kExcSqlStt);
  request_.bytes(cp::kPkgNamCsn, package_.view());
  if (query) {
    request_.number32(cp::kQryBlkSz, kBlockSize);
    request_.flag(cp::kQryClsImp, 1);   // it closes itself when there are no more rows
    if (newer) request_.flag(cp::kDynDtaFmt, kTrue);   // large objects come in the way that is best for their size
  } else {
    request_.flag(cp::kRdbCmtOk, kTrue);   // a procedure may commit
    if (call) {
      request_.flag(cp::kOutExp, params.empty() ? kFalse : kTrue);
      request_.number32(cp::kQryBlkSz, kBlockSize);
      request_.number16(cp::kMaxBlkExt, 0xFFFF);
      request_.number16(cp::kMaxRslCnt, 0xFFFF);
      request_.flag(cp::kRslSetFlg, 4);   // with the names of the results' columns
    }
  }
  if (!params.empty()) {
    const bool recent = server_.product == Product::Luw && (server_.major > 11 || (server_.major == 11 && !server_.version.view().starts_with("11.0")));
    ParameterTypes types;
    types.boolean = recent;
    types.binary = recent || server_.product == Product::Zos || server_.product == Product::I;
    write_parameters(request_, params, inputs.view(), types);
  }
  Execution execution(*this, outcome, budget);
  status = converse(outcome, [&](const DrdaReply& reply) { return execution.take(reply); });
  const uint64_t rows = outcome.rows;
  if (status == DbStatus::Ok) status = execution.finish(columns.view(), inputs.view());
  outcome.rows = rows;
  if (status != DbStatus::Ok || outcome.stopped()) return status;
  if (!execution.give(name.view(), results)) [[unlikely]] outcome.no_memory = true;
  return DbStatus::Ok;
}

DbStatus Db2Connection::end_transaction(uint16_t command, Outcome& outcome) {
  request_.clear();
  request_.command(command);
  return converse(outcome, [](const DrdaReply&) { return false; });
}

// The message for an SQLCODE as the server writes it.
bool Db2Connection::ask_message(const SqlCa& ca, String* text) {
  if (has_no_texts_ || !open_ || (server_.product != Product::Luw && server_.product != Product::Derby)) return false;
  ResultList results(allocator_);
  Outcome outcome(allocator_);
  DbStatus status;
  uint32_t column = 0;
  if (server_.product == Product::Luw) {   // SYSPROC.SQLERRM(message, tokens, what is between the tokens, language, only the first paragraph)
    String name(allocator_), tokens(allocator_);
    char separator = 0;
    for (const char c : StringView(";|~^#"))
      if (!separator && !ca.tokens.view().contains(c)) separator = c;
    const uint32_t code = ca.code < 0 ? 0 - static_cast<uint32_t>(ca.code) : static_cast<uint32_t>(ca.code);
    if (!separator || !name.append("SQL") || !name.append_uint(code)) return false;
    for (const char c : ca.tokens.view())
      if (!tokens.push_back(c == SqlCa::kSeparator ? separator : c)) [[unlikely]] return false;
    const StringView between(&separator, 1);
    const DbParam params[] = {DbParam::from_text(name.view()), DbParam::from_text(tokens.view()), DbParam::from_text(between)};
    status = perform("VALUES SYSPROC.SQLERRM(CAST(? AS VARCHAR(9)), CAST(? AS VARCHAR(70)), CAST(? AS VARCHAR(1)), 'en_US', 1)", ArrayView<const DbParam>(params), &results, outcome);
  } else {   // the procedure that Derby's own client asks: all of the SQLCA, then the language, and what it gives back: the language, the text, and whether it worked
    const auto number = [&](uint32_t i) { return DbParam::from_int(ca.errors[i]); };
    const DbParam params[] = {DbParam::from_int(ca.code), DbParam::from_int(static_cast<int64_t>(ca.tokens.size())), DbParam::from_text(ca.tokens.view()), DbParam::from_text(StringView(ca.product, sizeof ca.product)),
                              number(0), number(1), number(2), number(3), number(4), number(5), DbParam::from_text(StringView(ca.warnings, sizeof ca.warnings)), DbParam::from_text(ca.sqlstate()),
                              DbParam::null(), DbParam::from_text("en_US"), DbParam::null(), DbParam::null()};
    status = perform("CALL SYSIBM.SQLCAMESSAGE(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params), &results, outcome);
    column = 14;
  }
  const bool found = status == DbStatus::Ok && !outcome.stopped() && results.count() && results[0]->row_count() == 1 && !results[0]->is_null(0, column);
  if (status == DbStatus::Ok && !in_transaction_) {
    Outcome ignored(allocator_);
    (void)end_transaction(outcome.stopped() ? cp::kRdbRllBck : cp::kRdbCmm, ignored);
  }
  has_no_texts_ = has_no_texts_ || outcome.failed;
  if (!found) return false;
  text->clear();
  for (const char c : results[0]->text(0, column).trimmed())   // (it is wrapped for a screen)
    if (c != '\r' && !(c == '\n' && text->view().ends_with(' ')) && !text->push_back(c == '\n' ? ' ' : c)) [[unlikely]] return false;
  return !text->empty();
}

DbStatus Db2Connection::report(Outcome& outcome) {
  if (outcome.no_memory) [[unlikely]] return no_memory();
  if (outcome.cancelled || (outcome.has_sqlca && outcome.error.code == kInterrupted && outcome.interrupted)) {
    const bool timeout = !outcome.cancelled && outcome.out_of_time;
    error_.set(timeout ? DbStatus::Timeout : DbStatus::Cancelled,
               timeout ? "the statement took longer than the time limit of the connection and was stopped" : "the statement was cancelled");
    if (outcome.has_sqlca && !error_.sqlstate.assign(outcome.error.sqlstate())) [[unlikely]] return no_memory();
    return error_.status;
  }
  if (outcome.has_sqlca) {
    String text(allocator_);
    if (!append_message(&text, outcome.error)) [[unlikely]] return no_memory();
    error_.set(DbStatus::Server, text.view());
    if (!error_.sqlstate.assign(outcome.error.sqlstate()) || !append_codes(&error_.detail, outcome.error)) [[unlikely]] return no_memory();
    return DbStatus::Server;
  }
  if (outcome.failed) {
    error_.set(outcome.message.status, outcome.message.message.view());
    if (!error_.detail.assign(outcome.message.detail.view())) [[unlikely]] return no_memory();
    return error_.status;
  }
  if (outcome.too_large) return refuse(DbStatus::TooLarge, "the answer is larger than the connection's limit");
  return DbStatus::Ok;
}

void Db2Connection::explain(Outcome& outcome) {
  const DbStatus before = error_.status;
  String text(allocator_);
  if (outcome.has_sqlca && before == DbStatus::Server && outcome.error.message.empty() && ask_message(outcome.error, &text) && open_) (void)error_.message.assign(text.view());   // (else the one it has stays)
  bool fits = messages_.append(outcome.flags.view());
  for (SqlCa& w : outcome.warnings) {
    text.clear();
    if (!w.message.empty() || !ask_message(w, &text)) {
      text.clear();
      fits = append_message(&text, w) && fits;
    }
    fits = fits && messages_.append(text.view()) && messages_.push_back('\n');
  }
  (void)fits;   // (the statement has gone as it has, with its warnings or without)
}

DbStatus Db2Connection::run_statement(StringView sql, ArrayView<const DbParam> params, ResultList* results) {
  uint16_t command = 0;
  if (params.empty() && ends_transaction(sql, &command)) {
    const DbStatus status = end_transaction(command);
    if (status != DbStatus::Ok) return status;
    UniquePointer<TextResultSet> done = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!done) [[unlikely]] return no_memory();
    done->set_command(command == cp::kRdbCmm ? "COMMIT" : "ROLLBACK", 0);
    return results->push_back(util::move(done)) ? DbStatus::Ok : no_memory();
  }
  const uint64_t before = results->count();
  Outcome outcome(allocator_);
  DbStatus status = perform(sql, params, results, outcome);
  if (status != DbStatus::Ok) [[unlikely]] return status;   // (the connection is gone, and error_ says why)
  status = report(outcome);
  clear_cancel();   // (what comes now belongs to the statement, but is not it)
  if (!in_transaction_) {
    Outcome ending(allocator_);
    const DbStatus ended = end_transaction(status == DbStatus::Ok ? cp::kRdbCmm : cp::kRdbRllBck, ending);
    if (ended != DbStatus::Ok) [[unlikely]] return status == DbStatus::Ok ? ended : error_.status;
    if (status == DbStatus::Ok && ending.stopped()) {   // what it did was not kept after all
      status = report(ending);
      explain(ending);
      for (uint64_t n = results->count(); n > before; --n) (void)results->remove_at(n - 1);
      return status;
    }
  }
  explain(outcome);
  return open_ ? status : error_.status;
}

DbStatus Db2Connection::run(StringView sql, ArrayView<const DbParam> params, DbResultList* all, UniquePointer<IResultSet>* last) {
  if (last) last->reset();
  if (!open_) return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  clear_cancel();
  constexpr uint64_t kMaxText = 1u << 30;
  if (!valid_utf8(sql) || sql.size() >= kMaxText) [[unlikely]] return refuse(DbStatus::InvalidArgument, "the SQL is not valid UTF-8, or too long");
  if (params.size() > kMaxParameters) [[unlikely]] return refuse(DbStatus::InvalidArgument, "Db2 takes no more than 32767 parameters");
  for (const DbParam& p : params) {
    if (p.kind == DbParam::Kind::Text && (!valid_utf8(p.text) || p.text.size() >= kMaxText)) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a text value is not valid UTF-8, or too long");
    if (p.kind == DbParam::Kind::Bytes && p.bytes.size() >= kMaxText) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a binary value is too long");
    if (p.kind == DbParam::Kind::Real && !__builtin_isfinite(p.real)) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a DOUBLE of Db2 cannot be infinite or NaN");
  }
  List<SqlSpan> statements(allocator_);
  if (!split_script(sql, SqlDialect::Db2, &statements)) [[unlikely]] return no_memory();
  if (!params.empty() && statements.count() != 1) [[unlikely]] return refuse(DbStatus::InvalidArgument, "parameters go with one statement");

  ResultList results(allocator_);
  DbStatus status = DbStatus::Ok;
  for (const SqlSpan& span : statements) {
    String text(allocator_);
    uint32_t markers = 0;
    if (!translate_markers(sql.substr(span.begin, span.end - span.begin), &text, &markers)) [[unlikely]] {
      status = no_memory();
      break;
    }
    if (markers != params.size()) [[unlikely]] {
      String why(allocator_);
      const bool fits = why.append("the SQL has ") && why.append_uint(markers) && why.append(" parameter markers (?) but ") && why.append_uint(params.size()) && why.append(" values were given");
      status = fits ? refuse(DbStatus::InvalidArgument, why.view()) : no_memory();
      break;
    }
    if (cancel_requested()) {
      status = refuse(DbStatus::Cancelled, "the statement was cancelled");
      break;
    }
    if (!all) results.clear();   // (only the last one's is wanted)
    status = run_statement(text.view(), params, &results);
    if (status != DbStatus::Ok) break;
  }
  if (all) {
    for (UniquePointer<TextResultSet>& r : results)
      if (!all->push_back(UniquePointer<IResultSet>(util::move(r)))) [[unlikely]] return no_memory();
  } else if (last && status == DbStatus::Ok && results.count()) {
    *last = UniquePointer<IResultSet>(util::move(results[results.count() - 1]));
  }
  return status;
}

DbStatus Db2Connection::execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) { return run(sql, params, nullptr, result); }

DbStatus Db2Connection::execute_all(StringView sql, DbResultList* results) { return run(sql, ArrayView<const DbParam>(), results, nullptr); }

// --- Transactions

DbStatus Db2Connection::begin() {
  if (!open_) return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  if (in_transaction_) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a transaction is open already, and Db2 has none inside of others");
  in_transaction_ = true;   // (Db2 starts one with the next statement by itself)
  return DbStatus::Ok;
}

DbStatus Db2Connection::end_transaction(uint16_t command) {
  Outcome outcome(allocator_);
  DbStatus status = end_transaction(command, outcome);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  status = report(outcome);
  in_transaction_ = in_transaction_ && status != DbStatus::Ok;
  explain(outcome);
  return open_ ? status : error_.status;
}

DbStatus Db2Connection::commit() {
  if (!open_) return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  clear_cancel();
  return end_transaction(cp::kRdbCmm);
}

DbStatus Db2Connection::rollback() {
  if (!open_) return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  clear_cancel();
  return end_transaction(cp::kRdbRllBck);
}

}  // namespace database::db2
