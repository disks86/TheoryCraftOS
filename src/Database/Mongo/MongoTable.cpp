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
#include "Database/Mongo/MongoTable.hpp"

namespace database::mongo {

namespace {
struct Column {
  StringView name;
  DbType type = DbType::Unknown;   // Unknown: only NULLs so far
  BsonValue value;                 // of the document at hand
  uint64_t row = 0;                // the document `value` is of, counted from 1
};

// The type of a column that holds values of both types.
DbType join(DbType a, DbType b) {
  if (a == DbType::Unknown || a == b) return b;
  auto rank = [](DbType t) { return t == DbType::Integer ? 1 : t == DbType::Real ? 2 : t == DbType::Decimal ? 3 : 0; };
  return rank(a) && rank(b) ? (rank(a) > rank(b) ? a : b) : DbType::Text;
}

// Takes the next document off the front of `rest`.
bool next_document(ConstByteView* rest, ConstByteView* document) {
  if (rest->size() < 5) return false;
  const uint64_t size = uint64_t{(*rest)[0]} | (uint64_t{(*rest)[1]} << 8) | (uint64_t{(*rest)[2]} << 16) | (uint64_t{(*rest)[3]} << 24);
  if (size < 5 || size > rest->size()) [[unlikely]] return false;
  *document = rest->first(size);
  *rest = rest->subview(size);
  return true;
}

// The place of `name` among the columns, or their number. Documents mostly have their fields in the same order, so the one behind the last find is tried first.
uint64_t find_column(const List<Column>& columns, StringView name, uint64_t* guess) {
  const uint64_t n = columns.count();
  if (*guess < n && columns[*guess].name == name) return (*guess)++;
  for (uint64_t i = 0; i < n; ++i) {
    if (columns[i].name != name) continue;
    *guess = i + 1;
    return i;
  }
  return n;
}
}  // namespace

DbStatus documents_to_table(allocators::IAllocator& allocator, ConstByteView documents, StringView wanted, uint64_t limit, TextResultSet* out) {
  List<Column> columns(allocator);
  const bool chosen = !wanted.empty();
  auto add = [&](StringView name) {
    Column c;
    c.name = name;
    return columns.push_back(c);
  };
  StringView name;
  while (wanted.next_token(',', &name))
    if (!add(name)) [[unlikely]] return DbStatus::OutOfMemory;

  // First the columns and their types ...
  bool more = false;   // are there fields that did not get a column?
  ConstByteView rest = documents, document;
  BsonElement e;
  while (next_document(&rest, &document)) {
    uint64_t guess = 0;
    for (BsonReader reader(document); reader.next(&e);) {
      const uint64_t at = find_column(columns, e.name, &guess);
      if (at == columns.count()) {
        if (chosen) continue;
        if (at >= kMaxTableColumns) {
          more = true;
          continue;
        }
        if (!add(e.name)) [[unlikely]] return DbStatus::OutOfMemory;
        guess = at + 1;
      }
      if (!e.value.is_null()) columns[at].type = join(columns[at].type, db_type_of(e.value));
    }
  }
  if (!chosen) {   // (_id is first in nearly every document, but the fields of a projection or a group may come otherwise)
    uint64_t guess = 0;
    uint64_t at = find_column(columns, "_id", &guess);
    if (at < columns.count())
      for (; at > 0; --at) {
        const Column c = columns[at];
        columns[at] = columns[at - 1];
        columns[at - 1] = c;
      }
  }
  for (const Column& c : columns)
    if (!out->add_column(c.name, c.type == DbType::Unknown ? DbType::Text : c.type)) [[unlikely]] return DbStatus::OutOfMemory;
  if (more && !out->add_column("...", DbType::Json)) [[unlikely]] return DbStatus::OutOfMemory;

  // ... then the rows.
  String text(allocator);
  ByteBuffer others(allocator);
  uint64_t row = 0;
  rest = documents;
  while (next_document(&rest, &document)) {
    ++row;
    uint64_t guess = 0;
    others.clear();
    BsonWriter w(&others);
    const uint64_t start = w.begin();
    for (BsonReader reader(document); reader.next(&e);) {
      const uint64_t at = find_column(columns, e.name, &guess);
      if (at == columns.count()) {
        if (more) w.put(e.name, e.value);
      } else if (columns[at].row != row) {   // (of two fields with the same name, which the server does not prevent, the first one counts)
        columns[at].row = row;
        columns[at].value = e.value;
      }
    }
    w.end(start);
    if (!w.ok() || !out->begin_row()) [[unlikely]] return DbStatus::OutOfMemory;
    for (const Column& c : columns) {
      if (c.row != row || c.value.is_null()) {
        if (!out->add_null()) [[unlikely]] return DbStatus::OutOfMemory;
        continue;
      }
      text.clear();
      if (!append_plain(&text, c.value) || !out->add_cell(text.view())) [[unlikely]] return DbStatus::OutOfMemory;
    }
    if (more) {
      text.clear();
      const bool any = others.size() > 5;
      if (any ? !append_json(&text, BsonValue{BsonType::Document, others.view()}) || !out->add_cell(text.view()) : !out->add_null()) [[unlikely]] return DbStatus::OutOfMemory;
    }
    if (out->bytes_used() > limit) [[unlikely]] return DbStatus::TooLarge;
  }
  return DbStatus::Ok;
}

}  // namespace database::mongo
