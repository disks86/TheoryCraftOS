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

#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Define.hpp"
#include "Database/Sqlite/Parser.hpp"
#include "Database/Sqlite/Resolver.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Thread.hpp"

namespace database::sqlite {

namespace {
const char* kind_name(StatementKind kind) {
  static constexpr const char* kNames[] = {"SELECT", "INSERT", "UPDATE", "DELETE", "CREATE TABLE", "CREATE INDEX", "CREATE VIEW", "CREATE TRIGGER", "CREATE VIRTUAL TABLE", "DROP TABLE",
                                           "DROP INDEX", "DROP VIEW", "DROP TRIGGER", "ALTER TABLE", "ALTER TABLE", "ALTER TABLE", "ALTER TABLE", "BEGIN", "COMMIT", "ROLLBACK", "SAVEPOINT",
                                           "RELEASE", "PRAGMA", "ATTACH", "DETACH", "VACUUM", "REINDEX", "ANALYZE", "EXPLAIN"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<uint32_t>(StatementKind::Explain) + 1);
  return kNames[static_cast<uint32_t>(kind)];
}
}  // namespace

Engine::Engine(allocators::IAllocator& allocator, FileRegistry& registry, filesystem::IFileSystem* files)
    : noting_(allocator), allocator_(noting_), registry_(registry), files_(files), fault_(noting_), databases_(noting_), savepoints_(noting_), sequences_(noting_), triggers_(noting_), super_journal_(noting_) {}

Engine::~Engine() { close(); }

bool Engine::note_memory(bool ok) {
  if (ok || !noting_.failed()) return ok;
  fault_.clear();
  return fault_.set(Code::NoMem);
}

bool Engine::open(StringView path, bool create) {
  noting_.forget();
  return note_memory(open_main(path, create));
}

bool Engine::run_next(StringView sql, uint64_t* at, uint32_t* variables, ArrayView<const Value> parameters, AnswerSink& sink, bool* done) {
  noting_.forget();
  return note_memory(run_one(sql, at, variables, parameters, sink, done));
}

bool Engine::begin_look() {
  noting_.forget();
  return note_memory(look());
}

bool Engine::open_main(StringView path, bool create) {
  stack_.start();
  const bool in_memory = path.empty() || path.equals(":memory:");
  UniquePointer<AttachedDatabase> db = UniquePointer<AttachedDatabase>::make(allocator_, allocator_, fault_);
  if (!db || !db->name.assign("main")) [[unlikely]] return false;
  if (!db->pager.open(registry_, in_memory ? nullptr : files_, in_memory ? StringView() : path, in_memory || create)) return false;
  if (!databases_.push_back(util::move(db)) || !databases_.push_back(UniquePointer<AttachedDatabase>())) [[unlikely]] return false;
  // Reading it once says whether it is a database at all.
  if (!begin_reading()) return false;
  const bool ok = load_schemas();
  end_all();
  return ok;
}

void Engine::close() {
  triggers_.clear();
  if (!autocommit_) (void)rollback_all();
  while (databases_.count()) (void)databases_.remove_at(databases_.count() - 1);
}

bool Engine::ensure_temporary() {
  if (databases_[1]) return true;
  UniquePointer<AttachedDatabase> db = UniquePointer<AttachedDatabase>::make(allocator_, allocator_, fault_);
  if (!db || !db->name.assign("temp") || !db->pager.open(registry_, nullptr, StringView(), true) || !db->pager.begin_read()) return false;
  databases_[1] = util::move(db);
  return ensure_schema(1);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Names

int32_t Engine::find_database(StringView name) const {
  for (uint64_t i = databases_.count(); i-- > 0;)
    if (databases_[i] && same_name(databases_[i]->name.view(), name)) return static_cast<int32_t>(i);
  if (same_name(name, "main")) return 0;
  if (same_name(name, "temp") || same_name(name, "temporary")) return 1;
  return -1;
}

bool Engine::find_table(uint32_t database, StringView name, Table** out) {
  *out = nullptr;
  if (!has_database(database)) return true;
  const bool temporary = same_name(name, "sqlite_temp_master") || same_name(name, "sqlite_temp_schema");
  if (same_name(name, "sqlite_master") || same_name(name, "sqlite_schema") || (database == 1 && temporary)) {
    *out = databases_[database]->schema.tables.count() ? databases_[database]->schema.tables[0] : nullptr;
    return true;
  }
  *out = databases_[database]->schema.find_table(name);
  return true;
}

bool Engine::find_table_anywhere(StringView name, int32_t home, Table** out) {
  *out = nullptr;
  const bool schema = same_name(name, "sqlite_master") || same_name(name, "sqlite_schema");
  if (same_name(name, "sqlite_temp_master") || same_name(name, "sqlite_temp_schema")) return ensure_temporary() && find_table(1, name, out);
  if (home >= 0) return find_table(static_cast<uint32_t>(home), name, out);
  if (!schema && !find_table(1, name, out)) return false;
  for (uint32_t i = 0; i < databases_.count() && !*out; ++i)
    if (i != 1 && !find_table(i, name, out)) return false;
  return true;
}

// A guess from the way down to one leaf: how many entries there are when all nodes are like those on the way.
double Engine::estimated_rows(const Table* table) {
  Table* t = const_cast<Table*>(table);   // (only notes the answer)
  if (t->root == 0 || t->view || t->virtual_table) return 100;
  AttachedDatabase& db = *databases_[t->database];
  const uint64_t state = (static_cast<uint64_t>(db.pager.version()) << 32 ^ static_cast<uint64_t>(total_changes_)) & INT64_MAX;
  if (t->estimated_rows && (t->estimated_at == Table::kAnalyzed || t->estimated_at == state)) return static_cast<double>(t->estimated_rows);
  double rows = 1;
  uint32_t page = t->root;
  for (uint32_t depth = 0; depth < kMaxDepth && page; ++depth) {
    PageRef ref;
    Node node;
    if (db.pager.page_count() < page || !db.pager.get(page, &ref) || !db.tree.load_node(ref, &node)) {
      fault_.clear();
      return 100;
    }
    if (node.leaf) {
      rows *= node.cells ? node.cells : 1;
      break;
    }
    rows *= node.cells + 1;
    page = node.right_child;
    Cell cell;
    if (node.cells > 1 && db.tree.load_cell(ref, node, node.cells / 2, &cell)) page = cell.child;
  }
  t->estimated_rows = static_cast<uint64_t>(rows < 1e15 ? rows : 1e15);
  t->estimated_at = state;
  return rows;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Schemas

bool Engine::ensure_schema(uint32_t i) {
  AttachedDatabase& db = *databases_[i];
  if (db.schema_loaded && db.schema_version == db.pager.version() && !db.schema_changed) return true;
  uint32_t cookie = 0;
  if (db.pager.page_count() && !db.tree.get_meta(Meta::SchemaCookie, &cookie)) return false;
  if (db.schema_loaded && cookie == db.schema_cookie && db.pager.page_count()) {
    db.schema_version = db.pager.version();
    return true;
  }
  db.schema_loaded = false;
  db.schema = Schema();
  db.arena.clear();
  if (db.pager.page_count()) {
    uint32_t encoding, format;
    if (!db.tree.get_meta(Meta::Encoding, &encoding) || !db.tree.get_meta(Meta::SchemaFormat, &format)) return false;
    if (format > 4) return fault_.set(Code::Error, "unsupported file format");
    const TextEncoding text = encoding == 2 ? TextEncoding::Utf16Le : encoding == 3 ? TextEncoding::Utf16Be : TextEncoding::Utf8;
    if (i == 0) encoding_ = text;
    else if (text != encoding_) return fault_.set(Code::Error, "attached databases must use the same text encoding as main database");
  }
  db.tree.set_encoding(encoding_);
  const SchemaContext context{*this, db.arena, fault_, i, true};
  if (!load_schema(context, &db.schema)) return false;
  db.schema_loaded = true;
  db.schema_version = db.pager.version();
  db.schema_cookie = cookie;
  return true;
}

bool Engine::load_schemas() {
  for (uint32_t i = 0; i < databases_.count(); ++i)
    if (databases_[i] && !ensure_schema(i)) return false;
  return true;
}

bool Engine::look() {
  stack_.start();
  fault_.clear();
  now_ms_ = 0;
  const uint64_t started = hardware::uptime_us();
  for (;;) {
    if (begin_reading() && load_schemas()) return true;
    if (!autocommit_ || primary_code(fault_.code()) != Code::Busy) return false;
    end_all();
    if (!wait_for_others(started)) return false;
    fault_.clear();
  }
}

void Engine::end_look() {
  if (autocommit_) end_all();
}

void Engine::mark_schema_changed(uint32_t i) {
  databases_[i]->schema_loaded = false;
  databases_[i]->schema_changed = true;
}

bool Engine::bump_cookie(uint32_t i) {
  uint32_t cookie;
  AttachedDatabase& db = *databases_[i];
  if (!db.tree.get_meta(Meta::SchemaCookie, &cookie) || !db.tree.set_meta(Meta::SchemaCookie, cookie + 1)) return false;
  mark_schema_changed(i);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Transactions

bool Engine::begin_reading() {
  for (uint32_t i = 0; i < databases_.count(); ++i)
    if (databases_[i] && !databases_[i]->pager.begin_read()) return false;
  return true;
}

// Waits a moment for another connection that is in the way. False when it has been long enough.
bool Engine::wait_for_others(uint64_t started) {
  if (cancelled()) return false;
  const uint64_t waited = (hardware::uptime_us() - started) / 1000;
  if (static_cast<int64_t>(waited) >= settings_.busy_timeout_ms) return false;
  kernel::sleep_us(waited < 20 ? 1000 : 10000);
  return true;
}

bool Engine::start_writing(uint32_t i) {
  AttachedDatabase& db = *databases_[i];
  if (!db.pager.writing()) {
    if (!db.pager.begin_write()) return false;
    // Savepoints that are open already begin here as far as this database is concerned.
    for (uint64_t k = 0; k < savepoints_.count(); ++k)
      if (!db.pager.open_savepoint()) [[unlikely]] return false;
  }
  if (db.statement_savepoint < 0 && statement_running_ && !autocommit_) {   // (without a transaction everything is undone)
    db.statement_savepoint = static_cast<int32_t>(db.pager.savepoints());
    if (!db.pager.open_savepoint()) [[unlikely]] return false;
  }
  if (db.pager.page_count() == 0) {
    db.tree.set_encoding(encoding_);
    if (!db.tree.create_database(encoding_, db.vacuum)) return false;
  }
  return true;
}

// Commits all databases. When several files have changed they do so together: a file that names all their journals decides it. Until that file is removed, a crash
// undoes all of them.
bool Engine::commit_all() {
  if (deferred_violations_ > 0) return fault_.set(Code::ConstraintForeignKey, "FOREIGN KEY constraint failed");
  List<uint32_t> changed(allocator_);
  uint32_t with_journal = 0;
  for (uint32_t i = 0; i < databases_.count(); ++i) {
    if (!databases_[i] || !databases_[i]->pager.writing()) continue;
    AttachedDatabase& db = *databases_[i];
    if (db.pager.changed() && !db.tree.vacuum_for_commit()) return false;
    if (!changed.push_back(i)) [[unlikely]] return false;
    const JournalMode mode = db.pager.journal_mode();
    with_journal += db.pager.changed() && !db.pager.in_memory() && mode != JournalMode::Wal && mode != JournalMode::Memory && mode != JournalMode::Off;
  }
  String& super = super_journal_;
  super.clear();
  if (with_journal > 1 && !databases_[0]->pager.in_memory()) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    const uint64_t number = random_number();
    if (!super.assign(databases_[0]->pager.path()) || !super.append("-mj")) [[unlikely]] return false;
    for (uint32_t k = 0; k < 8; ++k)
      if (!super.push_back(k == 6 ? '9' : kDigits[number >> (4 * k) & 15])) [[unlikely]] return false;
    UniquePointer<filesystem::IFile> file;
    filesystem::Status status = files_->open_file(super.view(), filesystem::OpenMode::CreateTruncate, &file);
    if (status != filesystem::Status::Ok) return file_failure(fault_, status);
    ByteBuffer names(allocator_);
    for (uint32_t i : changed)
      if (!names.append(databases_[i]->pager.path().bytes()) || !names.append(StringView("-journal").bytes()) || !names.put_zeros(1)) [[unlikely]] return false;
    if (!write_exactly(*file, 0, names.view(), fault_)) return false;
    status = file->flush();
    if (status != filesystem::Status::Ok) return file_failure(fault_, status);
    (void)files_->flush();
  }
  for (UniquePointer<AttachedDatabase>& db : databases_)
    if (db) db->schema_is_current = db->schema_version == db->pager.version();
  for (uint32_t i : changed) databases_[i]->own_versions -= databases_[i]->pager.version();   // (nobody else commits before this does)
  for (uint32_t i : changed)
    if (!databases_[i]->pager.prepare_commit(super.view())) return false;
  if (!super.empty()) {
    const filesystem::Status status = files_->remove(super.view());
    if (status != filesystem::Status::Ok) return file_failure(fault_, status);
    (void)files_->flush();
  }
  for (uint32_t i : changed)
    if (!databases_[i]->pager.finish_commit(!super.empty())) return false;
  super.clear();
  for (uint32_t i : changed) databases_[i]->own_versions += databases_[i]->pager.version();
  for (UniquePointer<AttachedDatabase>& db : databases_) {
    if (!db) continue;
    // (a schema that was not looked at since somebody else changed the file stays an old one)
    if (db->schema_loaded && db->schema_is_current) db->schema_version = db->pager.version();
    db->schema_changed = false;
    db->statement_savepoint = -1;
  }
  return true;
}

void Engine::end_all() {
  for (UniquePointer<AttachedDatabase>& db : databases_) {
    if (!db) continue;
    db->tree.invalidate_cursors();
    if (db->schema_changed) db->schema_loaded = db->schema_changed = false;
    (void)db->pager.end();
    db->statement_savepoint = -1;
  }
  if (!super_journal_.empty()) {   // (of a commit that failed)
    if (databases_[0]) databases_[0]->pager.remove_super_journal(super_journal_.view());
    super_journal_.clear();
  }
}

bool Engine::rollback_all() {
  Fault reason(allocator_);
  end_all();
  autocommit_ = true;
  by_savepoint_ = false;
  savepoints_.clear();
  deferred_violations_ = 0;
  settings_.defer_foreign_keys = false;
  return true;
}

int32_t Engine::find_savepoint(StringView name) const {
  for (uint64_t i = savepoints_.count(); i-- > 0;)
    if (same_name(savepoints_[i].name.view(), name)) return static_cast<int32_t>(i);
  return -1;
}

bool Engine::open_savepoint_named(StringView name) {
  SavepointName point(allocator_);
  point.deferred = deferred_violations_;
  if (!point.name.assign(name) || !savepoints_.push_back(util::move(point))) [[unlikely]] return false;
  for (UniquePointer<AttachedDatabase>& db : databases_)
    if (db && db->pager.writing() && !db->pager.open_savepoint()) [[unlikely]] return false;
  if (autocommit_) {
    autocommit_ = false;
    by_savepoint_ = true;
  }
  return true;
}

bool Engine::rollback_to(uint32_t index) {
  for (UniquePointer<AttachedDatabase>& db : databases_) {
    if (!db || !db->pager.writing() || db->pager.savepoints() <= index) continue;
    db->tree.invalidate_cursors();
    if (!db->pager.rollback_to(index)) return false;
    if (db->schema_changed) db->schema_loaded = false;
  }
  deferred_violations_ = savepoints_[index].deferred;
  while (savepoints_.count() > index + 1) (void)savepoints_.remove_at(savepoints_.count() - 1);
  return true;
}

bool Engine::release(uint32_t index) {
  if (index == 0 && by_savepoint_) {   // the transaction it began ends with it
    if (!commit_all()) return false;
    end_all();
    autocommit_ = true;
    by_savepoint_ = false;
    savepoints_.clear();
    return true;
  }
  for (UniquePointer<AttachedDatabase>& db : databases_)
    if (db && db->pager.writing()) db->pager.release_savepoints(index);
  while (savepoints_.count() > index) (void)savepoints_.remove_at(savepoints_.count() - 1);
  return true;
}

// After a statement: keeps or undoes what it did.
bool Engine::finish_statement(bool ok) {
  if (ok && violations_ > 0) ok = fault_.set(Code::ConstraintForeignKey, "FOREIGN KEY constraint failed");
  const bool broken = violations_ > 0 || (autocommit_ && deferred_violations_ > 0);
  violations_ = 0;
  statement_running_ = false;
  if (ok) {
    for (UniquePointer<AttachedDatabase>& db : databases_) {
      if (!db || db->statement_savepoint < 0) continue;
      db->pager.release_savepoints(static_cast<uint32_t>(db->statement_savepoint));
      db->statement_savepoint = -1;
    }
    if (!autocommit_) return true;
    ok = commit_all();
    if (!ok) deferred_violations_ = 0;
    end_all();
    return ok;
  }
  if (raised_ == Conflict::Fail && broken) {   // it would leave rows without their parents: nothing of it stays
    fault_.clear();
    (void)fault_.set(Code::ConstraintForeignKey, "FOREIGN KEY constraint failed");
    raised_ = Conflict::Abort;
  }
  const Conflict how = raised_;
  const Code code = primary_code(fault_.code_or_memory());
  if (how == Conflict::Fail && !fault_.any()) [[unlikely]] return false;
  if (how == Conflict::Fail) {   // what was done before the failure stays
    for (UniquePointer<AttachedDatabase>& db : databases_) {
      if (!db || db->statement_savepoint < 0) continue;
      db->pager.release_savepoints(static_cast<uint32_t>(db->statement_savepoint));
      db->statement_savepoint = -1;
    }
    if (!autocommit_) return false;
    Fault kept(allocator_);
    (void)kept.set(fault_.code(), fault_.message());
    fault_.clear();
    (void)commit_all();
    end_all();
    fault_.clear();
    (void)fault_.set(kept.code(), kept.message());
    return false;
  }
  // (a broken disk or a lack of memory leaves nothing to go on with)
  const bool everything = autocommit_ || how == Conflict::Rollback || code == Code::IoErr || code == Code::Full;
  Fault kept(allocator_);
  const Code full_code = fault_.code_or_memory();
  (void)kept.set(full_code, fault_.any() ? fault_.message() : StringView(code_text(full_code)));
  if (everything) {
    (void)rollback_all();
  } else {
    for (UniquePointer<AttachedDatabase>& db : databases_) {
      if (!db || db->statement_savepoint < 0) continue;
      const uint32_t index = static_cast<uint32_t>(db->statement_savepoint);
      db->statement_savepoint = -1;
      db->tree.invalidate_cursors();
      fault_.clear();
      if (!db->pager.rollback_to(index)) {
        (void)rollback_all();
        break;
      }
      db->pager.release_savepoints(index);
      if (db->schema_changed) db->schema_loaded = false;
    }
  }
  if (!autocommit_) deferred_violations_ = deferred_before_;
  fault_.clear();
  (void)fault_.set(kept.code(), kept.message());
  return false;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Statements

int64_t Engine::seconds_now(int64_t* milliseconds) {
  if (now_ms_ == 0) now_ms_ = filesystem::unix_time_now() * 1000;
  *milliseconds = now_ms_ % 1000;
  return now_ms_ / 1000;
}

bool Engine::raise(Conflict how, StringView message) {
  raised_ = how;
  if (how == Conflict::Ignore) return fault_.set(Code::Abort, "ignored");
  return fault_.set(Code::ConstraintTrigger, message);
}

bool Engine::run_control(Statement* s, AnswerSink& sink, bool* handled) {
  *handled = true;
  switch (s->kind) {
    case StatementKind::Begin:
      if (s->begin_mode) {
        const uint64_t started = hardware::uptime_us();
        for (UniquePointer<AttachedDatabase>& db : databases_)
          if (db) db->was_reading = db->pager.reading();
        for (;;) {
          bool ok = true;
          for (uint32_t i = 0; ok && i < databases_.count(); ++i) {
            if (!databases_[i]) continue;
            Pager& pager = databases_[i]->pager;
            if (pager.writing()) continue;
            ok = pager.read_only() ? pager.begin_read() : s->begin_mode == 2 ? pager.lock_exclusive() : pager.begin_write();
            for (uint64_t k = 0; ok && k < savepoints_.count() && pager.writing(); ++k) ok = pager.open_savepoint();
          }
          if (ok) break;
          if (autocommit_) end_all();
          else stop_reading();
          if (primary_code(fault_.code()) != Code::Busy || !wait_for_others(started)) return false;
          fault_.clear();
        }
      }
      if (!autocommit_) return fault_.set(Code::Error, "cannot start a transaction within a transaction");   // (SQLite takes the locks first)
      autocommit_ = false;
      by_savepoint_ = false;
      return true;
    case StatementKind::Commit:
      if (autocommit_) return fault_.set(Code::Error, "cannot commit - no transaction is active");
      if (!commit_all()) {
        const Code code = primary_code(fault_.code_or_memory());
        if (code == Code::Constraint || code == Code::Busy) return false;   // the transaction goes on
        Fault kept(allocator_);
        (void)kept.set(fault_.code_or_memory(), fault_.any() ? fault_.message() : StringView(code_text(Code::NoMem)));
        (void)rollback_all();
        fault_.clear();
        return fault_.set(kept.code(), kept.message());
      }
      end_all();
      autocommit_ = true;
      by_savepoint_ = false;
      savepoints_.clear();
      deferred_violations_ = 0;
      settings_.defer_foreign_keys = false;
      return true;
    case StatementKind::Rollback: {
      if (s->table.empty()) {
        if (autocommit_) return fault_.set(Code::Error, "cannot rollback - no transaction is active");
        return rollback_all();
      }
      const int32_t index = find_savepoint(s->table.text);
      if (index < 0) return fault_.set(Code::Error, "no such savepoint: ", s->table.text);
      return rollback_to(static_cast<uint32_t>(index));
    }
    case StatementKind::Savepoint: return open_savepoint_named(s->name.text);
    case StatementKind::Release: {
      const int32_t index = find_savepoint(s->name.text);
      if (index < 0) return fault_.set(Code::Error, "no such savepoint: ", s->name.text);
      return release(static_cast<uint32_t>(index));
    }
    default: break;
  }
  (void)sink;
  *handled = false;
  return true;
}

bool Engine::run_select(Statement* s, AnswerSink& sink, Arena& arena, Program& program) {
  Resolver resolver(*this, arena, fault_, program);
  if (!resolver.resolve_select(s->select, nullptr, nullptr)) return false;
  const Select* first = s->select->plan->parts[0];
  List<AnswerColumn> columns(allocator_);
  for (const ResultColumn& r : first->result) {
    AnswerColumn c;
    c.name = r.name;
    c.affinity = r.affinity;
    c.type = r.declared;
    if (!columns.push_back(c)) [[unlikely]] return false;
  }
  if (!sink.columns(columns.view())) [[unlikely]] return false;
  Frame frame(*this, arena, program);
  return frame.run(s->select, sink) != Flow::Fail;
}

// Ends the reading that a statement began in vain.
void Engine::stop_reading() {
  for (UniquePointer<AttachedDatabase>& db : databases_) {
    if (!db || db->was_reading || db->pager.writing()) continue;
    db->tree.invalidate_cursors();
    (void)db->pager.end();
  }
}

bool Engine::run_once(Statement* s, AnswerSink& sink, Arena& arena, Program& program, bool* retry) {
  bool loaded = true;
  for (UniquePointer<AttachedDatabase>& db : databases_) {
    if (!db) continue;
    db->was_reading = db->pager.reading();
    loaded &= db->schema_loaded;
  }
  // (a question about the journal waits for nobody)
  const bool quick = loaded && s->kind == StatementKind::Pragma && ((same_name(s->name.text, "journal_mode") && !s->has_argument) || same_name(s->name.text, "wal_checkpoint"));
  bool ok = quick || (begin_reading() && load_schemas());
  if (ok) {
    statement_running_ = true;
    raised_ = Conflict::Default;
    violations_ = 0;
    deferred_before_ = deferred_violations_;
    for (UniquePointer<AttachedDatabase>& db : databases_)
      if (db) db->statement_savepoint = -1;
    Frame frame(*this, arena, program);
    switch (s->kind) {
      case StatementKind::Select: ok = run_select(s, sink, arena, program); break;
      case StatementKind::Insert: case StatementKind::Update: case StatementKind::Delete: {
        statement_changes_ = 0;
        {
          Changer changer(*this, arena, program);
          ok = changer.run_top(s, sink);
        }
        changes_ = ok || raised_ == Conflict::Fail ? statement_changes_ : 0;
        break;
      }
      case StatementKind::Pragma: ok = run_pragma(frame, s->name.text, s->schema.text, !s->schema.empty(), s->has_argument, s->argument, sink); break;
      case StatementKind::Attach: ok = attach(s, frame); break;
      case StatementKind::Detach: ok = detach(s, frame); break;
      case StatementKind::Vacuum: ok = vacuum(s, frame); break;
      default: {
        Definer definer(*this, arena, program);
        ok = definer.run(s);
        break;
      }
    }
  }
  triggers_.clear();
  sequences_.clear();
  trigger_depth_ = 0;
  const bool was_open = !autocommit_;
  ok = finish_statement(ok);
  copy_.reset();
  if ((!ok || quick) && !autocommit_) {   // whoever has to wait, or had nothing to do, does not keep others from finishing
    stop_reading();
  }
  *retry = !ok && !was_open && primary_code(fault_.code()) == Code::Busy;
  return ok;
}

bool Engine::run_one(StringView sql, uint64_t* at, uint32_t* variables, ArrayView<const Value> parameters, AnswerSink& sink, bool* done) {
  stack_.start();
  fault_.clear();
  now_ms_ = 0;
  *done = false;
  kind_ = "";
  parameters_ = parameters;
  const uint64_t started = hardware::uptime_us();
  for (;;) {
    Arena arena(allocator_);
    Program program;
    Parser parser(arena, fault_, stack_, sql, *at, *variables);
    Statement* s;
    if (!parser.parse_statement(&s)) return fault_.any() ? false : fault_.set(Code::NoMem);
    if (!s) {
      *done = true;
      return true;
    }
    if (parser.variables() > parameters.size()) return fault_.set(Code::Range, "the statement has ", parser.variables(), " parameters, and ", parameters.size(), " values were given for them");
    kind_ = kind_name(s->kind);
    if (s->kind == StatementKind::Explain) return fault_.set(Code::Error, "EXPLAIN is not supported");
    bool handled, retry;
    if (!run_control(s, sink, &handled)) return false;
    const bool ok = handled || run_once(s, sink, arena, program, &retry);
    if (ok) {
      *at = parser.position();
      *variables = parser.variables();
      return true;
    }
    if (!fault_.any()) (void)fault_.set(Code::NoMem);
    if (!retry || !wait_for_others(started)) return false;
    fault_.clear();
  }
}

bool Engine::count_parameters(StringView sql, uint32_t* out) {
  stack_.start();
  fault_.clear();
  Arena arena(allocator_);
  Parser parser(arena, fault_, stack_, sql);
  for (;;) {
    Statement* s;
    if (!parser.parse_statement(&s)) return fault_.any() ? false : fault_.set(Code::NoMem);
    if (!s) break;
  }
  *out = parser.variables();
  return true;
}

}  // namespace database::sqlite
