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

#include "Database/Sqlite/SqliteDriver.hpp"
#include "Database/Sqlite/SqliteConnection.hpp"

namespace database::sqlite {

namespace {
DbStatus fail(DbError* error, DbStatus status, StringView text, StringView path = StringView()) {
  if (error) {
    error->set(status, text);
    (void)error->message.append(path);
  }
  return status;
}
DbStatus pass_on(DbError* error, const DbError& from) {
  if (error) {
    error->set(from.status, from.message.view());
    error->sqlstate.assign(from.sqlstate.view());
  }
  return from.status;
}
}  // namespace

DbStatus SqliteDriver::connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) {
  (void)transport;
  const StringView path = options.database.view();
  if (path.empty()) return fail(error, DbStatus::InvalidArgument, "the path of the database file is missing");
  if (!path.equals(":memory:")) {
    if (!files_) return fail(error, DbStatus::ConnectFailed, "there is no file system to open database files from");
    filesystem::DirectoryEntry entry;
    const filesystem::Status status = files_->stat(path, &entry);
    if (status == filesystem::Status::NotFound) return fail(error, DbStatus::ConnectFailed, "there is no file ", path);
    if (status == filesystem::Status::Ok && entry.type == filesystem::NodeType::Directory) return fail(error, DbStatus::ConnectFailed, "this is a folder, not a database file: ", path);
  }
  UniquePointer<SqliteConnection> made = UniquePointer<SqliteConnection>::make(allocator_, allocator_, registry_, files_, options.max_result_bytes);
  if (!made) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  if (made->open(path, false) != DbStatus::Ok) return pass_on(error, made->last_error());
  *connection = util::move(made);
  return DbStatus::Ok;
}

DbStatus SqliteDriver::create_database(StringView path, DbError* error) {
  if (!files_) return fail(error, DbStatus::ConnectFailed, "there is no file system to put database files in");
  if (path.empty() || path.equals(":memory:")) return fail(error, DbStatus::InvalidArgument, "the path of the database file is missing");
  filesystem::DirectoryEntry entry;
  const filesystem::Status status = files_->stat(path, &entry);
  if (status == filesystem::Status::Ok) return fail(error, DbStatus::InvalidArgument, "there is already a file ", path);
  // (anything else may hide a file that is there, and cleaning up after a failure would delete it)
  if (status != filesystem::Status::NotFound) [[unlikely]] return fail(error, DbStatus::ConnectFailed, "cannot tell what is at ", path);
  UniquePointer<SqliteConnection> made = UniquePointer<SqliteConnection>::make(allocator_, allocator_, registry_, files_, ConnectionOptions::kDefaultMaxResultBytes);
  if (!made) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  // (setting the version writes the first page, so that everybody sees what the file is)
  if (made->open(path, true) != DbStatus::Ok || made->execute("PRAGMA user_version = 0") != DbStatus::Ok) {
    const DbStatus result = pass_on(error, made->last_error());
    made.reset();
    (void)files_->remove(path);
    return result;
  }
  return DbStatus::Ok;
}

}  // namespace database::sqlite
