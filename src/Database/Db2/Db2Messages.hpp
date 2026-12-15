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

// What Db2 means: the protocol only sends numbers and names, the sentences are made on this side.
#pragma once
#include "Database/Db2/DrdaAnswer.hpp"

namespace database::db2 {

// Why a login was refused (SECCHKCD).
const char* login_failure(uint32_t code);
// What a way to log in is called (SECMEC), for saying that it is not supported.
const char* login_method(uint32_t mechanism);

// Sets `error` from a reply message that reports a failure: what it means, and in the detail its name, severity and codes.
void set_error(DbError* error, const ReplyMessage& message);

// "SQL0204N": the name of an SQLCODE in IBM's books.
[[nodiscard]] bool append_message_name(String* out, int32_t code);
// Appends the sentence for an SQLCODE with the names and values from the server in it, for when the server does not give its own: "SQL0204N  "T" is an undefined
// name.", or only the numbers and the names for a code that is not one of the common ones.
[[nodiscard]] bool append_message(String* out, const SqlCa& ca);
// Appends a line for each of the warnings an SQLCA can have beside its code.
[[nodiscard]] bool append_warning_flags(String* out, const SqlCa& ca);
// "SQLCODE=-204, SQLSTATE=42704, tokens: T".
[[nodiscard]] bool append_codes(String* out, const SqlCa& ca);

}  // namespace database::db2
