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

// ATTACH, DETACH and VACUUM.
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Change.hpp"

namespace database::sqlite {

namespace {
constexpr uint32_t kMostDatabases = 12;   // main, temp and ten more
}

// The file or the name in ATTACH and DETACH: an expression, in which a plain name stands for itself.
bool Engine::name_argument(const Expr* e, Frame& frame, Value* out) {
  if (e->op == Op::Name && e->table.empty()) return out->borrow(ValueType::Text, e->name.text), true;
  Program program;
  Scope scope;
  Resolver resolver(*this, frame.arena(), fault_, program);
  Expr* copy = frame.arena().make<Expr>(*e);
  return copy && resolver.resolve_scalar(copy, scope) && frame.eval(copy, out) && make_text(allocator_, out);
}

bool Engine::attach(Statement* s, Frame& frame) {
  Value file, name;
  if (!name_argument(s->value, frame, &file) || !name_argument(s->value_as, frame, &name)) return false;
  const StringView path = file.is_null() ? StringView() : file.text(), as = name.is_null() ? StringView() : name.text();
  if (databases_.count() >= kMostDatabases) return fault_.set(Code::Error, "too many attached databases - max 10");
  for (uint32_t i = 0; i < databases_.count(); ++i)
    if (i == 1 ? same_name(as, "temp") : same_name(databases_[i]->name.view(), as) || (i == 0 && same_name(as, "main"))) return fault_.set(Code::Error, "database ", as, " is already in use");
  UniquePointer<AttachedDatabase> db = UniquePointer<AttachedDatabase>::make(allocator_, allocator_, fault_);
  if (!db || !db->name.assign(as)) [[unlikely]] return false;
  const bool in_memory = path.empty() || path.equals(":memory:");
  if (!in_memory && !files_) return fault_.set(Code::CantOpen, "unable to open database: ", path);
  if (!db->pager.open(registry_, in_memory ? nullptr : files_, in_memory ? StringView() : path, true)) {
    if (fault_.code() != Code::CantOpen) return false;
    fault_.clear();
    return fault_.set(Code::CantOpen, "unable to open database: ", path);
  }
  db->pager.set_query_only(settings_.query_only);
  if (!db->pager.begin_read()) return false;
  if (!databases_.push_back(util::move(db))) [[unlikely]] return false;
  const uint32_t at = database_count() - 1;
  if (ensure_schema(at)) return true;
  (void)databases_.remove_at(at);
  return false;
}

bool Engine::detach(Statement* s, Frame& frame) {
  Value name;
  if (!name_argument(s->value_as, frame, &name)) return false;
  const StringView which = name.is_null() ? StringView() : name.text();
  int32_t at = -1;
  for (uint32_t i = 0; i < databases_.count(); ++i)
    if (databases_[i] && same_name(databases_[i]->name.view(), which)) at = static_cast<int32_t>(i);
  if (at < 0) return fault_.set(Code::Error, "no such database: ", which);
  if (at < 2) return fault_.set(Code::Error, "cannot detach database ", which);
  if (databases_[static_cast<uint64_t>(at)]->pager.writing()) return fault_.set(Code::Error, "database ", which, " is locked");
  (void)databases_.remove_at(static_cast<uint64_t>(at));
  // The others move up, and what is temporary may have been about this one.
  for (uint32_t i = 0; i < databases_.count(); ++i)
    if (databases_[i] && (i == 1 || i >= static_cast<uint32_t>(at))) databases_[i]->schema_loaded = false;
  return true;
}

// Writes everything that is in a database into an empty one, tree after tree. The pages of the copy are in order and as full as can be.
bool Engine::copy_database(uint32_t database, AttachedDatabase& to, bool into) {
  AttachedDatabase& from = *databases_[database];
  if (!to.pager.begin_write()) return false;
  to.tree.set_encoding(from.tree.encoding());
  bool vacuum;
  uint32_t incremental;
  if (!from.tree.auto_vacuum(&vacuum) || !from.tree.get_meta(Meta::IncrementalVacuum, &incremental)) return false;
  const uint32_t kind = from.vacuum_chosen ? from.vacuum : vacuum ? (incremental ? 2 : 1) : 0;
  if (!to.tree.create_database(from.tree.encoding(), kind)) return false;
  static constexpr Meta kKept[] = {Meta::SchemaCookie, Meta::CacheSize, Meta::UserVersion, Meta::ApplicationId, Meta::SchemaFormat};
  for (Meta m : kKept) {
    uint32_t v;
    if (!from.tree.get_meta(m, &v) || !to.tree.set_meta(m, v + (m == Meta::SchemaCookie))) return false;
  }
  // The roots of all trees first: in a database with auto-vacuum they are the first pages.
  struct Pair {
    uint32_t from, to;
    const Table* table;
    const Index* index;
  };
  List<Pair> trees(allocator_);
  Cursor list(from.tree), rows(to.tree);
  list.open(1, nullptr);
  rows.open(1, nullptr);
  if (!list.first()) return false;
  for (int64_t number = 1; list.valid(); ++number) {
    Value v[5];
    for (uint32_t i = 0; i < 5; ++i) {
      bool present;
      if (!list.field(i, true, &v[i], &present) || !v[i].own(allocator_)) return false;
    }
    const int64_t root = value_integer(v[3]);
    if (root > 0) {
      Pair p{static_cast<uint32_t>(root), 0, nullptr, nullptr};
      for (const Table* t : from.schema.tables) {
        if (t->root == p.from && t->builtin == Builtin::None && !t->view) p.table = t;
        for (const Index* i : t->indexes)
          if (!i->primary_tree && i->root == p.from) p.index = i;
      }
      if (root > UINT32_MAX || (!p.table && !p.index)) [[unlikely]] return fault_.corrupt();
      if (!to.tree.create_tree(!p.index && !p.table->without_rowid, &p.to) || !trees.push_back(p)) return false;
      v[3].set_integer(p.to);
    }
    ByteBuffer record(allocator_);
    if (!encode_record(ArrayView<const Value>(v, 5), from.tree.encoding(), true, ArrayView<const bool>(), &record) || !to.tree.insert_row(rows, number, record.view()) || !list.next()) return false;
  }
  for (const Pair& p : trees) {
    const Index* index = p.index ? p.index : p.table->without_rowid ? p.table->primary : nullptr;
    KeyInfo key;
    if (index) {
      if (!index->unknown_collation.empty()) return fault_.set(Code::Error, "no such collation sequence: ", index->unknown_collation);
      key = index->key_info(from.tree.encoding());
    }
    Cursor source(from.tree), target(to.tree);
    source.open(p.from, index ? &key : nullptr);
    target.open(p.to, index ? &key : nullptr);
    if (!source.first()) return false;
    List<Value> probe(allocator_);
    if (index && !probe.resize(key.columns.size())) [[unlikely]] return false;
    // (VACUUM gives the rows of a table new rowids when nothing in the database depends on them)
    const bool renumber = p.table && !index && !into && p.table->rowid_column < 0 && p.table->indexes.empty();
    int64_t number = 0;
    while (source.valid()) {
      if (cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
      ConstByteView record;
      int64_t id = 0;
      for (uint32_t i = 0; i < probe.count(); ++i) {
        bool present;
        if (!source.field(i, true, &probe[i], &present)) return false;
      }
      if (!index && !source.rowid(&id)) return false;
      if (renumber) id = ++number;
      if (!source.record(&record)) return false;
      if (!(index ? to.tree.insert_key(target, probe.view(), record) : to.tree.insert_row(target, id, record)) || !source.next()) return false;
    }
  }
  return true;
}

bool Engine::vacuum(Statement* s, Frame& frame) {
  if (!autocommit_) return fault_.set(Code::Error, "cannot VACUUM from within a transaction");
  const int32_t which = s->schema.empty() ? 0 : find_database(s->schema.text);
  if (which < 0) return fault_.set(Code::Error, "unknown database ", s->schema.text);
  if (which == 1) return true;   // (a temporary database is gone soon enough)
  const uint32_t i = static_cast<uint32_t>(which);
  AttachedDatabase& db = *databases_[i];
  copy_ = UniquePointer<AttachedDatabase>::make(allocator_, allocator_, fault_);
  if (!copy_) [[unlikely]] return false;
  if (s->value) {
    Value file;
    if (!name_argument(s->value, frame, &file)) return false;
    if (!file.is_text()) return fault_.set(Code::Error, "non-text filename");
    const bool in_memory = file.text().empty() || file.text().equals(":memory:");
    if (!in_memory && !files_) return fault_.set(Code::CantOpen, "unable to open database: ", file.text());
    if (!copy_->pager.open(registry_, in_memory ? nullptr : files_, in_memory ? StringView() : file.text(), true) || !copy_->pager.begin_read()) return false;
    if (copy_->pager.page_count()) return fault_.set(Code::Error, "output file already exists");
  } else {
    if (db.pager.page_count() == 0) return true;
    if (!start_writing(i) || !copy_->pager.open(registry_, nullptr, StringView(), true) || !copy_->pager.begin_read()) return false;
  }
  const uint32_t reserved = db.pager.page_size() - db.pager.usable_size();
  // (a write-ahead log is for one size of pages)
  const uint32_t size = db.page_size && (s->value || db.pager.journal_mode() != JournalMode::Wal) ? db.page_size : db.pager.page_size();
  if (!copy_->pager.set_layout(size, reserved) && !copy_->pager.set_layout(db.pager.page_size(), reserved)) return fault_.set(Code::Internal);
  if (db.pager.page_count() && !copy_database(i, *copy_, s->value != nullptr)) return false;
  if (s->value) return copy_->pager.commit();
  db.tree.invalidate_cursors();
  db.pager.replace_with(copy_->pager);
  mark_schema_changed(i);
  return true;
}

}  // namespace database::sqlite
