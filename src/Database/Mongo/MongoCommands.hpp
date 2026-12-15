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
// From the statements of the shell to the commands of the server: db.orders.find({...}).limit(5) becomes {find: "orders", filter: {...}, limit: 5}.
#pragma once
#include "Database/Mongo/MongoScript.hpp"

namespace database::mongo {

// What the server's reply to a command holds that the person wants to see.
enum class Answer : uint8_t {
  Whole,     // the reply itself (or the documents of its cursor, when it has one)
  Cursor,    // the documents of a cursor: the first ones are in the reply, the rest is fetched
  List,      // the list in the field `field`, one row for each item
  Value,     // the number or text in the field `field`
  Counted,   // the field n of a cursor's only document, or 0 without one (countDocuments)
  Document,  // the document in the field `field`, or no row (findOneAndUpdate)
  Write,     // how many documents were changed
  Done,      // nothing: it worked
  Text,      // no command: `text` is the answer
};

// One command, ready to be sent.
struct MongoCommand {
  explicit MongoCommand(allocators::IAllocator& allocator) : database(allocator), body(allocator), label(allocator), field(allocator), columns(allocator), text(allocator), notes(allocator) {}
  String database;
  ByteBuffer body;      // a document, without the $db the message adds
  String label;         // what was done, for IResultSet::command(): "find"
  Answer answer = Answer::Whole;
  String field;
  String columns;       // only these fields, separated by commas ("" for all)
  String text;
  String notes;         // what to tell when it went well, a line each (the _id of a new document)
};

// Makes the command of a statement of the kind Calls, Command, Show or Current. `current` is the database that names without one refer to. InvalidArgument (with `error` filled in)
// for what is not understood or misses something; nothing is guessed there: updateOne({...}, {name: "x"}) without $set would replace the whole document, and is refused.
[[nodiscard]] DbStatus build_command(const MongoStatement& statement, StringView current, const MongoClock& clock, MongoCommand* out, DbError* error);

// Can `name` follow "db." in a statement and mean the collection? (Not with odd characters in it, and not when it is the name of one of the database's own calls.)
bool is_plain_collection(StringView name);
// Appends db.name or db.getCollection("na me"), with db.getSiblingDB("...") when `database` is not `current` (or not empty).
[[nodiscard]] bool append_collection(String* out, StringView database, StringView current, StringView name);
bool is_database_name(StringView name);

}  // namespace database::mongo
