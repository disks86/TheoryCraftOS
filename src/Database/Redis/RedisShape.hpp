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
// Turns the answers of Redis into tables. Redis answers with bare values and lists whose meaning depends on the command ("field, value, field, value, ..." for
// HGETALL); here they get the columns a person expects.
#pragma once
#include "Database/Redis/RedisProtocol.hpp"
#include "Database/TextResultSet.hpp"

namespace database::redis {

// Fills `out` (which is empty) with the answer to the command `words`:
//
//   one value                                   "value", one row
//   a list                                      "value", one row for each item; lists of equally long lists get a column for each place
//   maps, HGETALL, CONFIG GET, ...              "field", "value"
//   ZRANGE ... WITHSCORES, ZPOPMIN, ZSCAN, ...  "member", "score"
//   XRANGE, XREAD, ...                          "id" and a column for each field of the entries (or "id", "field", "value" when they have little in common)
//   SCAN, HSCAN, ...                            the items; the cursor to go on with goes to `notes`
//   INFO                                        "section", "field", "value"
//   lists of maps (XINFO GROUPS, ACL LOG, ...)  a column for each field
//   EXEC (`queued` has the names of the commands in the transaction)   "command", "value"
//
// What does not look the way the command suggests is shown as a plain list. Lists inside a cell are written [a, b] and {a: b}; bytes that are no text are written
// "\x00\xff", an error inside a list "(error) ...". False when memory ran out.
[[nodiscard]] bool shape_reply(ArrayView<const StringView> words, const Reply& reply, ArrayView<const StringView> queued, TextResultSet* out, String* notes);

// Does the number this command answers with say how many things it changed (DEL, HSET, SADD, ...)?
bool counts_changes(StringView command);

}  // namespace database::redis
