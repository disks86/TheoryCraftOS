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

#include "Desktop/DatabaseSources.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using database::DbParam;
using database::DbStatus;
using database::LoginKind;
using database::TlsMode;

namespace {
constexpr const char* kCreateTable =
    "CREATE TABLE IF NOT EXISTS database_connections (connection_id INTEGER PRIMARY KEY, name TEXT NOT NULL, driver TEXT NOT NULL, host TEXT, port INTEGER, database_name TEXT, "
    "user_name TEXT, tls INTEGER, login INTEGER)";
}  // namespace

bool DatabaseSource::copy_from(const DatabaseSource& other) {
  id = other.id;
  port = other.port;
  tls = other.tls;
  login = other.login;
  system = other.system;
  return name.assign(other.name.view()) && driver.assign(other.driver.view()) && host.assign(other.host.view()) && database.assign(other.database.view()) && user.assign(other.user.view());
}

DatabaseSources::DatabaseSources(allocators::IAllocator& allocator, database::local::LocalDatabase* database) : allocator_(allocator), entries_(allocator) {
  if (!database) return;
  connection_ = UniquePointer<database::local::LocalConnection>::make(allocator, allocator, *database);
  if (run(kCreateTable, ArrayView<const DbParam>()) && add_login_column())
    load();
}

// The table of an earlier version has no column for the kind of login. It is made again with one and the connections are put back, all in one transaction:
// if anything fails the old table stays as it was. (The system database has no ALTER TABLE.)
bool DatabaseSources::add_login_column() {
  UniquePointer<database::IResultSet> rows;
  const ArrayView<const DbParam> none;
  if (connection_->execute("SELECT login FROM database_connections LIMIT 1", &rows) == DbStatus::Ok) return true;
  if (connection_->execute("SELECT connection_id, name, driver, host, port, database_name, user_name, tls FROM database_connections ORDER BY connection_id", &rows) != DbStatus::Ok || !rows ||
      connection_->begin() != DbStatus::Ok) [[unlikely]]
    return false;
  bool ok = run("DROP TABLE database_connections", none) && run(kCreateTable, none);
  for (uint64_t r = 0; ok && r < rows->row_count(); ++r) {
    DbParam fields[8];
    for (uint32_t c = 0; c < 8; ++c) {
      int64_t number = 0;
      if (rows->is_null(r, c)) fields[c] = DbParam::null();
      else if ((c == 0 || c == 4 || c == 7) && rows->get_int(r, c, &number)) fields[c] = DbParam::from_int(number);
      else fields[c] = DbParam::from_text(rows->text(r, c));
    }
    ok = run("INSERT INTO database_connections (connection_id, name, driver, host, port, database_name, user_name, tls) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(fields));
  }
  if (ok && connection_->commit() == DbStatus::Ok) return true;
  static_cast<void>(connection_->rollback());
  return false;
}

bool DatabaseSources::run(StringView sql, ArrayView<const DbParam> params) { return !connection_ || connection_->execute(sql, params, nullptr) == DbStatus::Ok; }

void DatabaseSources::load() {
  UniquePointer<database::IResultSet> rows;
  if (connection_->execute("SELECT connection_id, name, driver, host, port, database_name, user_name, tls, login FROM database_connections ORDER BY connection_id", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && entries_.count() < kMaxSources; ++r) {
    int64_t id = 0, port = 0, tls = 0, login = 0;
    Entry e(allocator_);
    if (!rows->get_int(r, 0, &id) || id < next_id_ || id >= kSystemId || rows->text(r, 1).empty() || rows->text(r, 2).empty()) continue;   // (a damaged row)
    rows->get_int(r, 4, &port);
    rows->get_int(r, 7, &tls);
    rows->get_int(r, 8, &login);
    e.source.id = static_cast<uint32_t>(id);
    e.source.port = port > 0 && port <= 0xFFFF ? static_cast<uint16_t>(port) : 0;
    e.source.tls = tls >= 0 && tls <= static_cast<int64_t>(TlsMode::Strict) ? static_cast<TlsMode>(tls) : TlsMode::Prefer;
    e.source.login = login == static_cast<int64_t>(LoginKind::Windows) ? LoginKind::Windows : LoginKind::Database;
    if (!e.source.name.assign(rows->text(r, 1)) || !e.source.driver.assign(rows->text(r, 2)) || !e.source.host.assign(rows->text(r, 3)) || !e.source.database.assign(rows->text(r, 5)) ||
        !e.source.user.assign(rows->text(r, 6)) || !entries_.push_back(util::move(e))) [[unlikely]]
      return;
    next_id_ = static_cast<uint32_t>(id) + 1;
  }
}

void DatabaseSources::set_system_database(StringView url) {
  database::ConnectionOptions options(allocator_);
  if (url.empty() || !database::parse_database_url(url, &options)) return;
  Entry e(allocator_);
  e.source.id = kSystemId;
  e.source.system = true;
  if (!e.source.name.assign("System database") || !e.source.driver.assign(options.driver.view()) || !e.source.host.assign(options.host.view()) || !e.source.database.assign(options.database.view())) [[unlikely]]
    return;
  kernel::ScopedMutex lock(mutex_);
  if (Entry* known = entry(kSystemId)) *known = util::move(e);
  else if (!entries_.insert(0, util::move(e))) [[unlikely]] return;
  changed();
}

void DatabaseSources::take_over(database::local::SystemSettings& settings) {
  String url(allocator_);
  if (!settings.get_text("database-query", "url", &url)) return;
  database::ConnectionOptions options(allocator_);
  if (database::parse_database_url(url.view(), &options) && !options.driver.view().equals("system")) {
    DatabaseSource source(allocator_);
    source.port = options.port;
    source.tls = options.tls;
    source.login = options.login;
    bool ok = source.name.assign(options.host.view());
    if (!options.database.empty()) ok = ok && source.name.push_back('/') && source.name.append(options.database.view());
    ok = ok && source.driver.assign(options.driver.view()) && source.host.assign(options.host.view()) && source.database.assign(options.database.view()) && source.user.assign(options.user.view());
    if (!ok || save(source) == 0) return;   // (it stays where it is, for the next time)
  }
  settings.remove("database-query", "url");
}

DatabaseSources::Entry* DatabaseSources::entry(uint32_t id) {
  for (Entry& e : entries_)
    if (e.source.id == id) return &e;
  return nullptr;
}
const DatabaseSources::Entry* DatabaseSources::entry(uint32_t id) const {
  for (const Entry& e : entries_)
    if (e.source.id == id) return &e;
  return nullptr;
}

uint32_t DatabaseSources::count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(entries_.count());
}

bool DatabaseSources::at(uint32_t index, DatabaseSource* out) const {
  kernel::ScopedMutex lock(mutex_);
  return index < entries_.count() && out->copy_from(entries_[index].source);
}

bool DatabaseSources::find(uint32_t id, DatabaseSource* out) const {
  kernel::ScopedMutex lock(mutex_);
  const Entry* e = entry(id);
  return e && out->copy_from(e->source);
}

uint32_t DatabaseSources::save(const DatabaseSource& source) {
  if (source.name.empty() || source.driver.empty() || source.system || source.id == kSystemId) return 0;
  const StringView texts[] = {source.name.view(), source.driver.view(), source.host.view(), source.database.view(), source.user.view()};
  for (const StringView text : texts)
    if (text.size() > kMaxTextBytes) return 0;
  Entry fresh(allocator_);
  if (!fresh.source.copy_from(source)) [[unlikely]] return 0;
  kernel::ScopedMutex lock(mutex_);
  Entry* known = source.id ? entry(source.id) : nullptr;
  if (source.id && !known) return 0;
  if (!known && (entries_.count() >= kMaxSources || next_id_ >= kSystemId)) return 0;
  const uint32_t id = known ? source.id : next_id_;
  fresh.source.id = id;
  if (!known && !entries_.reserve(entries_.count() + 1)) [[unlikely]] return 0;
  const DbParam fields[] = {DbParam::from_text(source.name.view()), DbParam::from_text(source.driver.view()), DbParam::from_text(source.host.view()), DbParam::from_int(source.port),
                            DbParam::from_text(source.database.view()), DbParam::from_text(source.user.view()), DbParam::from_int(static_cast<int64_t>(source.tls)),
                            DbParam::from_int(static_cast<int64_t>(source.login)), DbParam::from_int(id)};
  if (!run(known ? "UPDATE database_connections SET name = ?, driver = ?, host = ?, port = ?, database_name = ?, user_name = ?, tls = ?, login = ? WHERE connection_id = ?"
                 : "INSERT INTO database_connections (name, driver, host, port, database_name, user_name, tls, login, connection_id) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
           ArrayView<const DbParam>(fields)))
    return 0;
  if (known) {
    known->source = util::move(fresh.source);
  } else {
    static_cast<void>(entries_.push_back(util::move(fresh)));   // (the room was reserved)
    next_id_ = id + 1;
  }
  changed();
  return id;
}

bool DatabaseSources::remove(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < entries_.count(); ++i) {
    if (entries_[i].source.id != id || entries_[i].source.system) continue;
    const DbParam params[] = {DbParam::from_int(id)};
    if (!run("DELETE FROM database_connections WHERE connection_id = ?", ArrayView<const DbParam>(params, 1))) return false;
    entries_[i].password.wipe();
    entries_.remove_at(i);
    changed();
    return true;
  }
  return false;
}

void DatabaseSources::set_password(uint32_t id, StringView password) {
  kernel::ScopedMutex lock(mutex_);
  Entry* e = entry(id);
  if (!e) return;
  e->password.wipe();
  e->password_known = e->password.assign(password) && !password.empty();
}

bool DatabaseSources::has_password(uint32_t id) const {
  kernel::ScopedMutex lock(mutex_);
  const Entry* e = entry(id);
  return e && e->password_known;
}

bool DatabaseSources::options(uint32_t id, StringView database, database::ConnectionOptions* out) const {
  kernel::ScopedMutex lock(mutex_);
  const Entry* e = entry(id);
  if (!e) return false;
  const DatabaseSource& s = e->source;
  out->port = s.port;
  out->tls = s.tls;
  out->login = s.login;
  return out->driver.assign(s.driver.view()) && out->host.assign(s.host.view()) && out->user.assign(s.user.view()) && out->password.assign(e->password.view()) &&
         out->database.assign(database.empty() ? s.database.view() : database) && out->application_name.assign("TheoryCraftOS Database");
}

}  // namespace desktop
