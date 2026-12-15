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

#include "Database/Sqlite/SqliteConnection.hpp"

namespace database::sqlite {

namespace {

// Collects one answer. The columns of an SQLite answer have no types of their own, so the rows are kept until the last one is in, and what they are is said then.
class Collector final : public AnswerSink {
 public:
  Collector(Engine& engine, uint64_t limit, bool wanted) : engine_(engine), limit_(limit), wanted_(wanted), columns_(engine.allocator()), cells_(engine.allocator()), data_(engine.allocator()) {}

  bool columns(ArrayView<const AnswerColumn> columns) override {
    // (also when a statement starts again because another connection was in its way)
    columns_.clear();
    cells_.clear();
    data_.truncate(0);
    rows_ = 0;
    for (const AnswerColumn& c : columns) {
      Column column(engine_.allocator());
      column.declared = c.type.empty() ? Affinity::None : affinity_of_type(c.type);
      if (!column.name.assign(c.name) || !columns_.push_back(util::move(column))) [[unlikely]] return false;
    }
    return true;
  }

  Flow row(ArrayView<const Value> values) override {
    ++rows_;
    if (!wanted_) return Flow::Go;
    for (uint64_t i = 0; i < values.size() && i < columns_.count(); ++i) {
      const Value& v = values[i];
      columns_[i].seen |= 1u << static_cast<uint32_t>(v.type());
      Cell cell{data_.size(), 0, v.type()};
      if (v.has_bytes()) {
        if (!data_.append(v.bytes())) [[unlikely]] return Flow::Fail;
      } else if (!v.is_null()) {
        String scratch(engine_.allocator());
        StringView text;
        if (!value_text(v, &scratch, &text) || !data_.append(text.bytes())) [[unlikely]] return Flow::Fail;
      }
      cell.size = data_.size() - cell.offset;
      extra_ += cell.type == ValueType::Blob ? cell.size + 2 : 0;
      if (!cells_.push_back(cell)) [[unlikely]] return Flow::Fail;
    }
    if (data_.size() + extra_ + cells_.count() * sizeof(Cell) > limit_) [[unlikely]] {
      too_large_ = true;
      return engine_.fault().set(Code::TooBig, "the answer is larger than ", limit_, " bytes: ask for fewer rows or columns"), Flow::Fail;
    }
    return Flow::Go;
  }

  bool too_large() const { return too_large_; }
  bool has_rows() const { return columns_.count() != 0; }
  uint64_t rows() const { return rows_; }

  // Hands the answer over.
  [[nodiscard]] bool finish(allocators::IAllocator& allocator, StringView command, uint64_t affected, UniquePointer<IResultSet>* out) {
    UniquePointer<TextResultSet> set = UniquePointer<TextResultSet>::make(allocator, allocator);   // (it can outlive the connection)
    if (!set) [[unlikely]] return false;
    for (Column& c : columns_) {
      c.type = type_of(c);
      if (!set->add_column(c.name.view(), c.type)) [[unlikely]] return false;
    }
    String hex(engine_.allocator());
    for (uint64_t i = 0; i < cells_.count(); ++i) {
      const uint64_t column = i % columns_.count();
      if (column == 0 && !set->begin_row()) [[unlikely]] return false;
      const Cell& cell = cells_[i];
      if (cell.type == ValueType::Null) {
        if (!set->add_null()) [[unlikely]] return false;
        continue;
      }
      ConstByteView bytes = data_.view().subview(cell.offset, cell.size);
      // (in a column of bytes, a text that looks like the hex form of bytes needs it too)
      if (cell.type == ValueType::Blob || (columns_[column].type == DbType::Bytes && cell.size > 1 && bytes[0] == '\\' && bytes[1] == 'x')) {
        static constexpr char kDigits[] = "0123456789abcdef";
        hex.clear();
        if (!hex.append("\\x")) [[unlikely]] return false;
        for (uint8_t b : bytes)
          if (!hex.push_back(kDigits[b >> 4]) || !hex.push_back(kDigits[b & 15])) [[unlikely]] return false;
        bytes = hex.view().bytes();
      }
      if (!set->add_cell(StringView(bytes))) [[unlikely]] return false;
    }
    set->set_command(command, affected);
    *out = util::move(set);
    return true;
  }

 private:
  struct Column {
    explicit Column(allocators::IAllocator& allocator) : name(allocator) {}
    String name;
    Affinity declared = Affinity::None;
    uint32_t seen = 0;           // a bit for each ValueType
    DbType type = DbType::Unknown;
  };
  struct Cell {
    uint64_t offset, size;
    ValueType type;
  };
  static DbType type_of(const Column& c) {
    const auto has = [&](ValueType t) { return (c.seen >> static_cast<uint32_t>(t) & 1) != 0; };
    if (has(ValueType::Blob)) return DbType::Bytes;
    if (has(ValueType::Text)) return DbType::Text;
    if (has(ValueType::Real)) return DbType::Real;
    if (has(ValueType::Integer)) return c.declared == Affinity::Real ? DbType::Real : DbType::Integer;
    switch (c.declared) {        // nothing but NULLs: what could be in it
      case Affinity::Text: return DbType::Text;
      case Affinity::Numeric: return DbType::Decimal;
      case Affinity::Integer: return DbType::Integer;
      case Affinity::Real: return DbType::Real;
      case Affinity::Blob: return DbType::Bytes;
      default: return DbType::Unknown;
    }
  }

  Engine& engine_;
  const uint64_t limit_;
  const bool wanted_;
  List<Column> columns_;
  List<Cell> cells_;
  ByteBuffer data_;
  uint64_t rows_ = 0, extra_ = 0;
  bool too_large_ = false;
};

}  // namespace

DbStatus SqliteConnection::open(StringView path, bool create) {
  clear_cancel();
  if (!engine_.open(path, create)) {
    const Code code = primary_code(engine_.fault().code_or_memory());
    const DbStatus status = fail();
    engine_.close();
    if (status != DbStatus::Server) return status;
    error_.status = code == Code::CantOpen || code == Code::IoErr ? DbStatus::ConnectFailed : DbStatus::Server;
    return error_.status;
  }
  open_ = true;
  error_.clear();
  return DbStatus::Ok;
}

void SqliteConnection::close() {
  if (!open_) return;
  open_ = false;
  engine_.close();
}

DbStatus SqliteConnection::fail() {
  const Fault& fault = engine_.fault();
  const Code code = fault.code_or_memory();
  DbStatus status = DbStatus::Server;
  switch (primary_code(code)) {
    case Code::NoMem: status = DbStatus::OutOfMemory; break;
    case Code::Interrupt: status = DbStatus::Cancelled; break;
    case Code::Range: status = DbStatus::InvalidArgument; break;
    default: break;
  }
  error_.set(status, !fault.message().empty() ? fault.message() : StringView(code_text(code)));
  error_.sqlstate.assign(code_name(code));
  return status;
}

DbStatus SqliteConnection::run(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* last, DbResultList* all) {
  if (last) last->reset();
  if (!open_) return closed();
  clear_cancel();
  error_.clear();
  List<Value> values(allocator_);
  if (!values.resize(params.size())) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  for (uint64_t i = 0; i < params.size(); ++i) {
    const DbParam& p = params[i];
    switch (p.kind) {
      case DbParam::Kind::Null: break;
      case DbParam::Kind::Boolean: values[i].set_bool(p.boolean); break;
      case DbParam::Kind::Integer: values[i].set_integer(p.integer); break;
      case DbParam::Kind::Real: values[i].set_real(p.real); break;
      case DbParam::Kind::Text: values[i].borrow(ValueType::Text, p.text); break;
      case DbParam::Kind::Bytes: values[i].borrow(ValueType::Blob, StringView(p.bytes)); break;
    }
  }
  if (!params.empty()) {   // values that nothing asks for are a mistake (too few are found on the way)
    uint32_t wanted;
    if (engine_.count_parameters(sql, &wanted) && wanted < params.size()) {
      String text(allocator_);
      if (!text.append("the statement has ") || !text.append_uint(wanted) || !text.append(" parameters, and ") || !text.append_uint(params.size()) || !text.append(" values were given for them")) [[unlikely]]
        return fail(DbStatus::OutOfMemory, "out of memory");
      return fail(DbStatus::InvalidArgument, text.view());
    }
    if (primary_code(engine_.fault().code()) == Code::NoMem) [[unlikely]] return fail();
  }
  uint64_t at = 0;
  uint32_t variables = 0;
  for (;;) {
    Collector answer(engine_, max_result_bytes_, last || all);
    bool done;
    if (!engine_.run_next(sql, &at, &variables, values.view(), answer, &done)) {
      const DbStatus status = fail();
      if (!answer.too_large()) return status;
      error_.status = DbStatus::TooLarge;
      return DbStatus::TooLarge;
    }
    if (done) break;
    if (!last && !all) continue;
    // "SELECT 3", "UPDATE 2", "CREATE TABLE"
    const StringView kind(engine_.statement_kind());
    const bool changes = kind.equals("INSERT") || kind.equals("UPDATE") || kind.equals("DELETE");
    const uint64_t count = changes ? static_cast<uint64_t>(engine_.changes()) : answer.rows();
    String command(allocator_);
    if (!command.append(kind) || ((changes || answer.has_rows()) && (!command.push_back(' ') || !command.append_uint(count)))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    UniquePointer<IResultSet> one;
    if (!answer.finish(allocator_, command.view(), count, &one)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    if (all && !all->push_back(util::move(one))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    if (last) *last = util::move(one);
  }
  if (last && !*last) {   // (nothing but comments)
    UniquePointer<TextResultSet> empty = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!empty) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    *last = util::move(empty);
  }
  return DbStatus::Ok;
}

DbStatus SqliteConnection::execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) { return run(sql, params, result, nullptr); }

DbStatus SqliteConnection::execute_all(StringView sql, DbResultList* results) { return run(sql, ArrayView<const DbParam>(), nullptr, results); }

}  // namespace database::sqlite
