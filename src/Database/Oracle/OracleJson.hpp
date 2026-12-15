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
// The two binary formats Oracle has for structured values, made into text: JSON as the server stores it (OSON), and vectors.
#pragma once
#include "Database/Oracle/OracleValues.hpp"

namespace database::oracle {

// Appends the JSON text of an OSON image. What JSON has no form for is a string in it: dates ("2024-02-29T23:59:59"), intervals, bytes (hexadecimal digits), NaN.
// `limit` is how much text may be added (*too_large says that it was not enough; what was added is then taken back).
[[nodiscard]] Decoded append_oson(allocators::IAllocator& allocator, String* out, ConstByteView image, uint64_t limit, bool* too_large);

// Appends a vector as the text that TO_VECTOR takes: [1,2.5,-3], or for a sparse one [dimensions,[indices],[values]].
[[nodiscard]] Decoded append_vector(String* out, ConstByteView image);

}  // namespace database::oracle
