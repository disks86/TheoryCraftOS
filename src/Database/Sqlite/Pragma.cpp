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

// PRAGMA: questions about the database, and settings.
//
// A setting that this engine does not have keeps the value that says how it works; asking for another one changes nothing, and the next question tells so.
#include "Database/Sqlite/Define.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

namespace {

enum class Pragma : uint8_t {
  Fixed, Flag, ApplicationId, AutoVacuum, BusyTimeout, CacheSize, CaseSensitiveLike, CollationList, CompileOptions, DataVersion, DatabaseList, Encoding, ForeignKeyCheck, ForeignKeyList,
  FreelistCount, FunctionList, IncrementalVacuum, IndexInfo, IndexList, IndexXinfo, IntegrityCheck, JournalMode, LockingMode, ModuleList, Optimize, PageCount, PageSize, PragmaList,
  QuickCheck, SchemaVersion, ShrinkMemory, Synchronous, TableInfo, TableList, TableXinfo, UserVersion, WalAutocheckpoint, WalCheckpoint,
};
enum : uint8_t {
  kTable = 1,       // can be used as a table: pragma_...
  kQuestion = 2,    // the argument says what it is about
  kAnswers = 4,     // gives rows also when it is set
  kSilent = 8,      // never gives rows
};
struct Spec {
  const char* name;
  Pragma what;
  uint8_t flags;
  const char* columns;                 // with commas in between; nullptr: the name of the pragma
  int64_t fixed = 0;
  bool Settings::*flag = nullptr;
};

constexpr Spec kPragmas[] = {
    {"analysis_limit", Pragma::Fixed, kTable, nullptr, 0},
    {"application_id", Pragma::ApplicationId, kTable, nullptr},
    {"auto_vacuum", Pragma::AutoVacuum, kTable, nullptr},
    {"automatic_index", Pragma::Fixed, kTable, nullptr, 1},
    {"busy_timeout", Pragma::BusyTimeout, kTable | kAnswers, "timeout"},
    {"cache_size", Pragma::CacheSize, kTable, nullptr},
    {"cache_spill", Pragma::Fixed, kTable, nullptr, 1},
    {"case_sensitive_like", Pragma::CaseSensitiveLike, kSilent, nullptr},
    {"cell_size_check", Pragma::Fixed, kTable, nullptr, 1},
    {"checkpoint_fullfsync", Pragma::Fixed, kTable, nullptr, 0},
    {"collation_list", Pragma::CollationList, kTable, "seq,name"},
    {"compile_options", Pragma::CompileOptions, kTable, nullptr},
    {"count_changes", Pragma::Fixed, kTable, nullptr, 0},
    {"data_version", Pragma::DataVersion, kTable, nullptr},
    {"database_list", Pragma::DatabaseList, kTable, "seq,name,file"},
    {"default_cache_size", Pragma::CacheSize, kTable, "cache_size"},
    {"defer_foreign_keys", Pragma::Flag, kTable, nullptr, 0, &Settings::defer_foreign_keys},
    {"empty_result_callbacks", Pragma::Fixed, kTable, nullptr, 0},
    {"encoding", Pragma::Encoding, kTable, nullptr},
    {"foreign_key_check", Pragma::ForeignKeyCheck, kTable | kQuestion, "table,rowid,parent,fkid"},
    {"foreign_key_list", Pragma::ForeignKeyList, kTable | kQuestion, "id,seq,table,from,to,on_update,on_delete,match"},
    {"foreign_keys", Pragma::Flag, kTable, nullptr, 0, &Settings::foreign_keys},
    {"freelist_count", Pragma::FreelistCount, kTable, nullptr},
    {"full_column_names", Pragma::Fixed, kTable, nullptr, 0},
    {"fullfsync", Pragma::Fixed, kTable, nullptr, 0},
    {"function_list", Pragma::FunctionList, kTable, "name,builtin,type,enc,narg,flags"},
    {"hard_heap_limit", Pragma::Fixed, kTable | kAnswers, nullptr, 0},
    {"ignore_check_constraints", Pragma::Flag, kTable, nullptr, 0, &Settings::ignore_checks},
    {"incremental_vacuum", Pragma::IncrementalVacuum, kSilent, nullptr},
    {"index_info", Pragma::IndexInfo, kTable | kQuestion, "seqno,cid,name"},
    {"index_list", Pragma::IndexList, kTable | kQuestion, "seq,name,unique,origin,partial"},
    {"index_xinfo", Pragma::IndexXinfo, kTable | kQuestion, "seqno,cid,name,desc,coll,key"},
    {"integrity_check", Pragma::IntegrityCheck, kTable | kQuestion, nullptr},
    {"journal_mode", Pragma::JournalMode, kTable | kAnswers, nullptr},
    {"journal_size_limit", Pragma::Fixed, kTable | kAnswers, nullptr, -1},
    {"legacy_alter_table", Pragma::Fixed, kTable, nullptr, 0},
    {"locking_mode", Pragma::LockingMode, kTable | kAnswers, nullptr},
    {"max_page_count", Pragma::Fixed, kTable | kAnswers, nullptr, 4294967294},
    {"mmap_size", Pragma::Optimize, 0, nullptr},   // (no file is ever mapped: SQLite gives no row then)
    {"module_list", Pragma::ModuleList, kTable, "name"},
    {"optimize", Pragma::Optimize, kTable, nullptr},
    {"page_count", Pragma::PageCount, kTable, nullptr},
    {"page_size", Pragma::PageSize, kTable, nullptr},
    {"pragma_list", Pragma::PragmaList, kTable, "name"},
    {"query_only", Pragma::Flag, kTable, nullptr, 0, &Settings::query_only},
    {"quick_check", Pragma::QuickCheck, kTable | kQuestion, nullptr},
    {"read_uncommitted", Pragma::Fixed, kTable, nullptr, 0},
    {"recursive_triggers", Pragma::Flag, kTable, nullptr, 0, &Settings::recursive_triggers},
    {"reverse_unordered_selects", Pragma::Fixed, kTable, nullptr, 0},
    {"schema_version", Pragma::SchemaVersion, kTable, nullptr},
    {"secure_delete", Pragma::Fixed, kTable | kAnswers, nullptr, 0},
    {"short_column_names", Pragma::Fixed, kTable, nullptr, 1},
    {"shrink_memory", Pragma::ShrinkMemory, kSilent, nullptr},
    {"soft_heap_limit", Pragma::Fixed, kTable | kAnswers, nullptr, 0},
    {"synchronous", Pragma::Synchronous, kTable, nullptr},
    {"table_info", Pragma::TableInfo, kTable | kQuestion, "cid,name,type,notnull,dflt_value,pk"},
    {"table_list", Pragma::TableList, kTable | kQuestion, "schema,name,type,ncol,wr,strict"},
    {"table_xinfo", Pragma::TableXinfo, kTable | kQuestion, "cid,name,type,notnull,dflt_value,pk,hidden"},
    {"temp_store", Pragma::Fixed, kTable, nullptr, 2},
    {"threads", Pragma::Fixed, kTable | kAnswers, nullptr, 0},
    {"trusted_schema", Pragma::Fixed, kTable, nullptr, 1},
    {"user_version", Pragma::UserVersion, kTable, nullptr},
    {"wal_autocheckpoint", Pragma::WalAutocheckpoint, kAnswers, nullptr},
    {"wal_checkpoint", Pragma::WalCheckpoint, kQuestion, "busy,log,checkpointed"},
    {"writable_schema", Pragma::Flag, kTable, nullptr, 0, &Settings::writable_schema},
};
constexpr uint32_t kPragmaCount = sizeof(kPragmas) / sizeof(kPragmas[0]);

// The answer row by row.
class Rows {
 public:
  explicit Rows(RowSink& sink) : sink_(sink) {}
  template <class... Parts>
  bool add(const Parts&... parts) {   // false: no more
    Value row[8];
    uint32_t n = 0;
    (set(&row[n++], parts), ...);
    flow_ = sink_.row(ArrayView<const Value>(row, n));
    return flow_ == Flow::Go;
  }
  bool done() const { return flow_ != Flow::Fail; }

 private:
  static void set(Value* v, int64_t x) { v->set_integer(x); }
  static void set(Value* v, uint64_t x) { v->set_integer(static_cast<int64_t>(x)); }
  static void set(Value* v, int32_t x) { v->set_integer(x); }
  static void set(Value* v, uint32_t x) { v->set_integer(x); }
  static void set(Value* v, bool x) { v->set_integer(x); }
  static void set(Value* v, const char* x) { if (x) v->borrow(ValueType::Text, x); }
  static void set(Value* v, StringView x) { if (x.data()) v->borrow(ValueType::Text, x); }   // (a view of nothing is NULL)
  RowSink& sink_;
  Flow flow_ = Flow::Go;
};

int64_t number_of(StringView s) {
  int64_t v = 0;
  return read_integer(s, &v) == IntegerText::None ? 0 : v;
}
bool truth_of(StringView s, bool otherwise) {
  if (!s.empty() && is_digit(s[0])) return number_of(s) != 0;
  if (same_name(s, "on") || same_name(s, "yes") || same_name(s, "true") || same_name(s, "full") || same_name(s, "extra")) return true;
  if (same_name(s, "off") || same_name(s, "no") || same_name(s, "false")) return false;
  return otherwise;
}
const char* action_name(ForeignKeyDef::Action a) {
  switch (a) {
    case ForeignKeyDef::Action::SetNull: return "SET NULL";
    case ForeignKeyDef::Action::SetDefault: return "SET DEFAULT";
    case ForeignKeyDef::Action::Cascade: return "CASCADE";
    case ForeignKeyDef::Action::Restrict: return "RESTRICT";
    default: return "NO ACTION";
  }
}
const char* encoding_name(TextEncoding e) { return e == TextEncoding::Utf16Le ? "UTF-16le" : e == TextEncoding::Utf16Be ? "UTF-16be" : "UTF-8"; }

}  // namespace

bool Engine::pragma_table(StringView name, Arena& arena, uint32_t* id, Vec<StringView>* columns, bool* argument) const {
  for (uint32_t i = 0; i < kPragmaCount; ++i) {
    const Spec& p = kPragmas[i];
    if (!same_name(p.name, name) || !(p.flags & kTable)) continue;
    *id = i;
    *argument = p.flags & kQuestion;
    StringView rest(p.columns ? p.columns : p.name);
    while (!rest.empty()) {
      uint64_t n = 0;
      while (n < rest.size() && rest[n] != ',') ++n;
      if (!columns->push(arena, rest.first(n))) return false;
      rest = rest.substr(n < rest.size() ? n + 1 : n);
    }
    return true;
  }
  return false;
}

bool Engine::run_pragma(Frame& frame, StringView name, StringView schema, bool has_schema, bool has_argument, StringView argument, AnswerSink& sink) {
  int32_t database = -1;
  if (has_schema) {
    database = find_database(schema);
    if (database < 0) return fault_.set(Code::Error, "unknown database ", schema);
    if (database == 1 && !ensure_temporary()) return false;
  }
  for (uint32_t i = 0; i < kPragmaCount; ++i) {
    const Spec& p = kPragmas[i];
    if (!same_name(p.name, name)) continue;
    const bool sets = has_argument && !(p.flags & kQuestion);
    if ((sets || (p.flags & kSilent)) && !pragma_change(i, database, argument)) return false;
    if ((p.flags & kSilent) || (sets && !(p.flags & kAnswers))) return sink.columns(ArrayView<const AnswerColumn>());
    List<AnswerColumn> columns(allocator_);
    StringView rest(p.columns ? p.columns : p.name);
    while (!rest.empty()) {
      uint64_t n = 0;
      while (n < rest.size() && rest[n] != ',') ++n;
      AnswerColumn c;
      c.name = rest.first(n);
      if (!columns.push_back(c)) [[unlikely]] return false;
      rest = rest.substr(n < rest.size() ? n + 1 : n);
    }
    return sink.columns(columns.view()) && pragma_answer(i, database, has_argument ? &argument : nullptr, sink);
  }
  (void)frame;
  return sink.columns(ArrayView<const AnswerColumn>());   // (a name it does not know is no error for SQLite)
}

bool Engine::pragma_rows(uint32_t id, StringView schema, const Value* argument, RowSink& sink) {
  int32_t database = -1;
  if (!schema.empty() && (database = find_database(schema)) < 0) return fault_.set(Code::Error, "unknown database ", schema);
  String scratch(allocator_);
  StringView text;
  if (argument && !value_text(*argument, &scratch, &text)) [[unlikely]] return false;
  return pragma_answer(id, database, argument ? &text : nullptr, sink);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Settings

bool Engine::pragma_change(uint32_t id, int32_t database, StringView argument) {
  const Spec& p = kPragmas[id];
  const uint32_t i = database < 0 ? 0 : static_cast<uint32_t>(database);
  AttachedDatabase& db = *databases_[i];
  const auto set_meta = [&](Meta m) {
    int64_t v = number_of(argument);
    v = v > UINT32_MAX || v < INT32_MIN ? 0 : v;
    return start_writing(i) && db.tree.set_meta(m, static_cast<uint32_t>(v));
  };
  switch (p.what) {
    case Pragma::Flag: {
      const bool on = truth_of(argument, false);
      if (p.flag == &Settings::foreign_keys && !autocommit_) return true;   // (not in the middle of a transaction)
      settings_.*p.flag = on;
      if (p.flag == &Settings::query_only)
        for (UniquePointer<AttachedDatabase>& d : databases_)
          if (d) d->pager.set_query_only(on);
      return true;
    }
    case Pragma::CaseSensitiveLike:
      if (!argument.empty()) settings_.case_sensitive_like = truth_of(argument, false);
      return true;
    case Pragma::ApplicationId: return set_meta(Meta::ApplicationId);
    case Pragma::UserVersion: return set_meta(Meta::UserVersion);
    case Pragma::SchemaVersion: {
      if (!set_meta(Meta::SchemaCookie)) return false;
      mark_schema_changed(i);
      return true;
    }
    case Pragma::AutoVacuum: {
      const uint32_t kind = same_name(argument, "none") ? 0 : same_name(argument, "full") ? 1 : same_name(argument, "incremental") ? 2 : static_cast<uint32_t>(number_of(argument));
      if (kind > 2) return true;
      db.vacuum = kind;
      db.vacuum_chosen = true;
      bool on = false;
      if (db.pager.page_count() == 0) return true;
      if (!db.tree.auto_vacuum(&on)) return false;
      return !on || !kind || (start_writing(i) && db.tree.set_meta(Meta::IncrementalVacuum, kind == 2));   // (from one kind to the other at once, the rest with a VACUUM)
    }
    case Pragma::BusyTimeout: {
      const int64_t ms = number_of(argument);
      settings_.busy_timeout_ms = ms < 0 ? 0 : ms;
      return true;
    }
    case Pragma::CacheSize: {
      db.cache_size = number_of(argument);
      const int64_t pages = db.cache_size < 0 ? -db.cache_size * 1024 / db.pager.page_size() : db.cache_size;
      const uint32_t count = pages > INT32_MAX ? INT32_MAX : pages < 10 ? 10 : static_cast<uint32_t>(pages);
      db.pager.set_cache_pages(count);
      db.pager.set_spill_pages(count);
      return true;
    }
    case Pragma::Encoding: {
      struct Known {
        const char* name;
        TextEncoding encoding;
      };
      static constexpr Known kKnown[] = {{"UTF8", TextEncoding::Utf8}, {"UTF-8", TextEncoding::Utf8}, {"UTF-16le", TextEncoding::Utf16Le}, {"UTF-16be", TextEncoding::Utf16Be},
                                         {"UTF16le", TextEncoding::Utf16Le}, {"UTF16be", TextEncoding::Utf16Be}, {"UTF-16", TextEncoding::Utf16Le}, {"UTF16", TextEncoding::Utf16Le}};
      for (const Known& k : kKnown) {
        if (!same_name(argument, k.name)) continue;
        for (const UniquePointer<AttachedDatabase>& d : databases_)
          if (d && d->pager.page_count()) return true;
        encoding_ = k.encoding;
        for (UniquePointer<AttachedDatabase>& d : databases_)
          if (d) d->schema_loaded = false;
        return true;
      }
      return fault_.set(Code::Error, "unsupported encoding: ", argument);
    }
    case Pragma::IncrementalVacuum: {
      const int64_t n = argument.empty() ? 0 : number_of(argument);
      if (db.pager.page_count() == 0) return true;
      return start_writing(i) && db.tree.incremental_vacuum(n < 1 || n > INT32_MAX ? 0 : static_cast<uint32_t>(n));
    }
    case Pragma::JournalMode: {
      static constexpr JournalMode kModes[] = {JournalMode::Delete, JournalMode::Persist, JournalMode::Off, JournalMode::Truncate, JournalMode::Memory, JournalMode::Wal};
      for (JournalMode mode : kModes) {
        if (!same_name(argument, journal_mode_name(mode))) continue;
        for (uint32_t k = 0; k < databases_.count(); ++k) {
          if (!databases_[k] || (database >= 0 && k != i)) continue;
          Pager& pager = databases_[k]->pager;
          const bool wal = mode == JournalMode::Wal, is_wal = pager.journal_mode() == JournalMode::Wal;
          if (!autocommit_ && !pager.in_memory()) {
            if (wal != is_wal) return fault_.set(Code::Error, "cannot change ", wal ? "into" : "out of", " wal mode from within a transaction");
            if (pager.writing()) continue;
          }
          // (the log of a database that has no page yet would be taken for a left-over)
          if (wal && !pager.in_memory() && !pager.read_only() && (!pager.begin_read() || (pager.page_count() == 0 && (!start_writing(k) || !commit_all())))) return false;
          if (!pager.set_journal_mode(mode)) return false;
        }
      }
      return true;
    }
    case Pragma::PageSize: {
      const int64_t n = number_of(argument);
      if (n < 512 || n > 65536 || (n & (n - 1))) return true;
      db.page_size = static_cast<uint32_t>(n);
      if (db.pager.page_count() == 0) (void)db.pager.set_layout(db.page_size, 0);
      return true;
    }
    case Pragma::Synchronous: {
      if (!autocommit_) return fault_.set(Code::Error, "Safety level may not be changed inside a transaction");
      const uint32_t level = same_name(argument, "off") ? 0 : same_name(argument, "normal") ? 1 : same_name(argument, "full") ? 2 : same_name(argument, "extra") ? 3
                             : !argument.empty() && is_digit(argument[0]) ? static_cast<uint32_t>(number_of(argument)) & 7 : truth_of(argument, true);
      if (i != 1) db.pager.set_synchronous(level > 3 ? 1 : level);
      return true;
    }
    case Pragma::WalAutocheckpoint: {
      const int64_t n = number_of(argument);
      for (UniquePointer<AttachedDatabase>& d : databases_)
        if (d) d->pager.set_auto_checkpoint(n < 0 || n > INT32_MAX ? 0 : static_cast<uint32_t>(n));
      return true;
    }
    default: return true;
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Questions

bool Engine::describe_columns(int32_t database, StringView name, bool hidden, RowSink& sink) {
  Table* found = nullptr;
  if (!find_table_anywhere(name, database, &found)) return false;
  if (!found) return true;
  const Table* t = found;
  Arena arena(allocator_);
  Program program;
  Changer changer(*this, arena, program);
  Resolver resolver(*this, arena, fault_, program);
  if (t->view && !changer.describe_view(found, resolver, &t)) return false;
  Rows rows(sink);
  uint32_t i = 0;
  for (const Column& c : t->columns) {
    if (c.generated && !hidden) continue;
    const bool not_null = c.not_null || (t->without_rowid && c.primary);
    const StringView type = c.type.empty() ? StringView("", 0) : c.type;
    const StringView otherwise = c.default_text.empty() ? StringView() : c.default_text;
    const uint32_t key = t->view ? 0 : c.primary;
    const uint32_t number = i++;
    if (!(hidden ? rows.add(number, c.name, type, not_null, otherwise, key, c.generated ? (c.stored ? 3 : 2) : 0) : rows.add(number, c.name, type, not_null, otherwise, key))) break;
  }
  return rows.done();
}

bool Engine::check_foreign_keys(int32_t database, const StringView* only, RowSink& sink) {
  Table* wanted = nullptr;
  if (only) {
    if (!find_table_anywhere(*only, database, &wanted)) return false;
    if (!wanted) return fault_.set(Code::Error, "no such table: ", *only);
  }
  Rows rows(sink);
  for (uint32_t i = 0; i < databases_.count(); ++i) {
    if (!databases_[i] || (database >= 0 && i != static_cast<uint32_t>(database))) continue;
    AttachedDatabase& db = *databases_[i];
    for (const Table* t : db.schema.tables) {
      if ((wanted && t != wanted) || t->view || t->virtual_table || t->foreign_keys.empty()) continue;
      Arena arena(allocator_);
      Program program;
      Changer changer(*this, arena, program);
      KeyInfo key;
      if (t->without_rowid) key = t->primary->key_info(db.tree.encoding());
      for (uint32_t k = 0; k < t->foreign_keys.count(); ++k) {
        const ForeignKey& f = *t->foreign_keys[k];
        const bool known = db.schema.find_table(f.parent) != nullptr;
        Changer::ParentKey parent;
        bool found = false;
        if (known && !changer.find_parent_key(f, &parent, &found)) return false;
        Cursor cursor(db.tree);
        cursor.open(t->root, t->without_rowid ? &key : nullptr);
        if (!cursor.first()) return false;
        RowImage row(allocator_);
        while (cursor.valid()) {
          if (cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
          if (!changer.read_row(*t, cursor, &row)) return false;
          bool applies = true, there = false;
          if (known && found) {
            if (!changer.has_parent(f, parent, row, &applies, &there)) return false;
          } else {
            for (int32_t c : f.columns) applies = applies && !(c >= 0 ? row.values[static_cast<uint64_t>(c)].is_null() : false);
          }
          if (applies && !there && !(t->without_rowid ? rows.add(t->name, StringView(), f.parent, k) : rows.add(t->name, row.rowid, f.parent, k))) return rows.done();
          if (!cursor.next()) return false;
        }
      }
    }
  }
  return true;
}

bool Engine::pragma_answer(uint32_t id, int32_t database, const StringView* argument, RowSink& sink) {
  const Spec& p = kPragmas[id];
  const uint32_t i = database < 0 ? 0 : static_cast<uint32_t>(database);
  if (!has_database(i)) return i != 1 || p.what != Pragma::DatabaseList;
  AttachedDatabase& db = *databases_[i];
  Rows rows(sink);
  const auto one = [&](const auto& v) { return rows.add(v) || rows.done(); };
  const auto meta = [&](Meta m) {
    uint32_t v = 0;
    if (db.pager.page_count() && !db.tree.get_meta(m, &v)) return false;
    return one(static_cast<int32_t>(v));
  };
  const auto find = [&](Table** out) { return argument ? find_table_anywhere(*argument, database, out) : (*out = nullptr, true); };
  switch (p.what) {
    case Pragma::Fixed: return one(p.fixed);
    case Pragma::Flag: return one(settings_.*p.flag);
    case Pragma::ApplicationId: return meta(Meta::ApplicationId);
    case Pragma::UserVersion: return meta(Meta::UserVersion);
    case Pragma::SchemaVersion: return meta(Meta::SchemaCookie);
    case Pragma::FreelistCount: return meta(Meta::FreeCount);
    case Pragma::AutoVacuum: {
      bool on;
      uint32_t incremental;
      if (db.pager.page_count() == 0) return one(db.vacuum);
      if (!db.tree.auto_vacuum(&on) || !db.tree.get_meta(Meta::IncrementalVacuum, &incremental)) return false;
      return one(on ? (incremental ? 2 : 1) : 0);
    }
    case Pragma::BusyTimeout: return one(settings_.busy_timeout_ms);
    case Pragma::CacheSize: return one(db.cache_size);
    case Pragma::CollationList: return (rows.add(0, "RTRIM") && rows.add(1, "NOCASE") && rows.add(2, "BINARY")) || rows.done();
    case Pragma::CompileOptions: {
      bool ignored;
      const FunctionInfo* get = find_function("sqlite_compileoption_get", 1, &ignored);
      for (int64_t n = 0; get; ++n) {
        const Value number = Value::of(n);
        Value name;
        Call call{*this, allocator_, fault_, ArrayView<const Value>(&number, 1), name, Collation::Binary, *get};
        if (!get->call(call)) return false;
        if (name.is_null() || !rows.add(name.text())) break;
      }
      return rows.done();
    }
    case Pragma::DataVersion: return one(1 + db.pager.version() - db.own_versions);
    case Pragma::DatabaseList:
      for (uint32_t k = 0; k < databases_.count(); ++k)
        if (databases_[k] && (k != 1 || databases_[k]->pager.page_count()) && !rows.add(k, databases_[k]->name.view(), databases_[k]->pager.in_memory() ? StringView("", 0) : databases_[k]->pager.path())) break;
      return rows.done();
    case Pragma::Encoding: return one(encoding_name(encoding_));
    case Pragma::ForeignKeyCheck: return check_foreign_keys(database, argument, sink);
    case Pragma::ForeignKeyList: {
      Table* t;
      if (!find(&t)) return false;
      if (!t) return true;
      for (uint32_t k = 0; k < t->foreign_keys.count(); ++k) {
        const ForeignKey& f = *t->foreign_keys[k];
        for (uint32_t c = 0; c < f.columns.count(); ++c)
          if (!rows.add(k, c, f.parent, t->columns[static_cast<uint64_t>(f.columns[c] < 0 ? t->rowid_column : f.columns[c])].name, c < f.parent_columns.count() ? f.parent_columns[c] : StringView(),
                        action_name(f.on_update), action_name(f.on_delete), "NONE"))
            return rows.done();
      }
      return true;
    }
    case Pragma::FunctionList:
      for (uint32_t group = 0; group < 4; ++group)
        for (const FunctionInfo& f : group == 0 ? core_functions() : group == 1 ? math_functions() : group == 2 ? date_functions() : json_functions())
          for (int32_t n = f.least; n <= (f.most < 0 ? f.least : f.most); ++n)
            if (!rows.add(f.name, 1, f.aggregate == Aggregate::None ? "s" : "w", "utf8", f.most < 0 ? -1 : n, f.flags & kVaries ? 0 : 0x800)) return rows.done();
      return true;
    case Pragma::IndexInfo: case Pragma::IndexXinfo: {
      if (!argument) return true;
      const Index* index = nullptr;
      for (uint32_t k = 0; k < databases_.count() && !index; ++k) {
        const uint32_t d = k < 2 ? 1 - k : k;
        if (databases_[d] && (database < 0 || d == i)) index = databases_[d]->schema.find_index(*argument);
      }
      if (!index) return true;
      const bool all = p.what == Pragma::IndexXinfo;
      for (uint32_t k = 0; k < (all ? index->columns.count() : index->key_columns); ++k) {
        const IndexColumn& c = index->columns[k];
        const StringView name = c.column >= 0 ? index->table->columns[static_cast<uint64_t>(c.column)].name : StringView();
        const StringView collation = c.collation_text.empty() ? StringView("BINARY") : c.collation_text;
        if (!(all ? rows.add(k, c.column, name, c.descending, collation, k < index->key_columns) : rows.add(k, c.column, name))) break;
      }
      return rows.done();
    }
    case Pragma::IndexList: {
      Table* t;
      if (!find(&t)) return false;
      if (!t) return true;
      uint32_t k = 0;
      for (const Index* x : t->indexes)
        if (!rows.add(k++, x->name, x->unique, x->origin == 'c' ? "c" : x->origin == 'u' ? "u" : "pk", x->where != nullptr)) break;
      return rows.done();
    }
    case Pragma::IntegrityCheck: case Pragma::QuickCheck: {
      uint32_t most = 100;
      const Table* only = nullptr;
      if (argument) {
        int64_t n;
        if (read_integer(*argument, &n) == IntegerText::Whole) {
          if (n > 0) most = n > INT32_MAX ? INT32_MAX : static_cast<uint32_t>(n);
        } else {
          Table* t;
          if (!find(&t)) return false;
          if (!t) return fault_.set(Code::Error, "no such table: ", *argument);
          only = t;
        }
      }
      uint32_t said = 0;
      for (uint32_t k = 0; k < databases_.count() && said < most; ++k) {
        if (!databases_[k] || (database >= 0 && k != i) || (only && only->database != k)) continue;
        Arena arena(allocator_);
        Program program;
        Changer changer(*this, arena, program);
        Checker checker(*this, k, most - said);
        if (!checker.run(changer, only, p.what == Pragma::QuickCheck)) return false;
        for (const String& s : checker.messages()) {
          ++said;
          if (!rows.add(s.view())) return rows.done();
        }
      }
      return said || one("ok");
    }
    case Pragma::JournalMode: return one(journal_mode_name(db.pager.journal_mode()));
    case Pragma::LockingMode: return one("normal");
    case Pragma::ModuleList:
      if (!rows.add("json_each") || !rows.add("json_tree")) return rows.done();
      for (const Spec& s : kPragmas) {
        String name(allocator_);
        if (!(s.flags & kTable)) continue;
        if (!name.append("pragma_") || !name.append(s.name)) [[unlikely]] return false;
        if (!rows.add(name.view())) break;
      }
      return rows.done();
    case Pragma::PageCount: return one(db.pager.page_count());
    case Pragma::PageSize: return one(db.pager.page_size());
    case Pragma::PragmaList:
      for (const Spec& s : kPragmas)
        if (!rows.add(s.name)) break;
      return rows.done();
    case Pragma::Synchronous: return one(db.pager.synchronous());
    case Pragma::TableInfo: return !argument || describe_columns(database, *argument, false, sink);
    case Pragma::TableXinfo: return !argument || describe_columns(database, *argument, true, sink);
    case Pragma::TableList:
      for (uint32_t k = 0; k < databases_.count(); ++k) {
        if (!databases_[k] || (database >= 0 && k != i)) continue;
        for (const Table* t : databases_[k]->schema.tables) {
          const StringView name = t->builtin == Builtin::Schema ? StringView(k == 1 ? "sqlite_temp_schema" : "sqlite_schema") : t->name;
          if (argument && !same_name(*argument, name)) continue;
          const Table* shape = t;
          Arena arena(allocator_);
          Program program;
          Changer changer(*this, arena, program);
          Resolver resolver(*this, arena, fault_, program);
          if (t->view && !changer.describe_view(t, resolver, &shape)) {   // (one that cannot be used is listed all the same)
            if (!fault_.any()) [[unlikely]] return false;
            fault_.clear();
            shape = t;
          }
          if (!rows.add(databases_[k]->name.view(), name, t->view ? "view" : t->virtual_table ? "virtual" : "table", shape->columns.count(), t->without_rowid, t->strict)) return rows.done();
        }
      }
      return true;
    case Pragma::WalAutocheckpoint: return one(db.pager.auto_checkpoint());
    case Pragma::WalCheckpoint: {
      for (uint32_t k = 0; k < databases_.count() && !autocommit_; ++k)   // (not while this connection is at work in it)
        if (databases_[k] && (database < 0 || k == i) && databases_[k]->pager.reading()) return fault_.set(Code::Locked);
      const Checkpoint how = !argument ? Checkpoint::Passive : same_name(*argument, "truncate") ? Checkpoint::Truncate
                             : same_name(*argument, "full") || same_name(*argument, "restart") ? Checkpoint::Full : Checkpoint::Passive;
      bool any_busy = false;
      int32_t log = -1, copied = -1;
      for (uint32_t k = 0; k < databases_.count(); ++k) {
        if (!databases_[k] || (database >= 0 && k != i)) continue;
        bool busy;
        uint32_t a = ~uint32_t{0}, b = a;
        busy = false;
        if ((databases_[k]->pager.reading() || databases_[k]->pager.journal_mode() == JournalMode::Wal) && !databases_[k]->pager.checkpoint(how, &busy, &a, &b)) return false;
        any_busy |= busy;
        if (k != i) continue;
        log = static_cast<int32_t>(a);
        copied = static_cast<int32_t>(b);
      }
      return rows.add(any_busy, log, copied) || rows.done();
    }
    default: return true;   // (nothing to tell)
  }
}

}  // namespace database::sqlite
