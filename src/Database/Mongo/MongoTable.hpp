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
// Documents as a table: a column for each field that any of them has, in the order the fields are first seen.
#pragma once
#include "Database/Mongo/Bson.hpp"
#include "Database/TextResultSet.hpp"

namespace database::mongo {

// More fields than this between the documents and the others of each go together in a last column, "...", as JSON.
constexpr uint32_t kMaxTableColumns = 500;

// Fills `out` (which is empty) with the documents that lie one behind the other in `documents`, each well formed. _id comes first; a field a document does not have is
// NULL; a column has the type of its values, or Text where they differ (integers and doubles together are Real, with decimals Decimal). With `columns` ("name,type")
// there are just those. TooLarge when the table takes more than `limit` bytes.
[[nodiscard]] DbStatus documents_to_table(allocators::IAllocator& allocator, ConstByteView documents, StringView columns, uint64_t limit, TextResultSet* out);

}  // namespace database::mongo
