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

// What the parts of the Database window (the tree of connections, the open queries) ask of the window they are in. They do their work on threads of
// their own (see HandlerThread), so all of it may be called from any thread.
#pragma once
#include "Database/DatabaseManager.hpp"
#include "Desktop/DatabaseSources.hpp"
#include "Gui/NoticeDialog.hpp"

namespace desktop {

// Someone who waits for the user to type a password.
class IPasswordWaiter {
 public:
  // The password for the connection was typed (DatabaseSources has it now), or the user chose Cancel. Called under the UI lock.
  virtual void password_answered(uint32_t source, bool given) = 0;

 protected:
  constexpr IPasswordWaiter() = default;
  ~IPasswordWaiter() = default;
};

class IDatabaseWorkspace {
 public:
  virtual database::DatabaseManager* databases() = 0;   // nullptr: no database can be reached
  virtual DatabaseSources* sources() = 0;
  virtual uint64_t now_us() const = 0;                  // 0 without a clock
  // Asks the user for the password of a connection; `note` says why ("The password was not accepted."). `waiter` is told the answer.
  virtual void ask_password(uint32_t source, StringView note, IPasswordWaiter& waiter) = 0;
  // Opens a new query on `database` of a connection with `sql` in it, and runs it if asked to.
  virtual void open_query(uint32_t source, StringView database, StringView sql, bool run) = 0;
  // Something about a query (its title, whether it runs, what it says) changed.
  virtual void query_changed() = 0;
  // A line for the status bar, and a message the user has to see.
  virtual void report(StringView text) = 0;
  virtual void report_problem(StringView text) = 0;

 protected:
  constexpr IDatabaseWorkspace() = default;
  ~IDatabaseWorkspace() = default;
};

// What a database gave as the reason for a failure, as one line: its message, its reference code and the detail when there is one.
[[nodiscard]] bool describe_error(const database::DbError& error, database::DbStatus status, String* out);

}  // namespace desktop
