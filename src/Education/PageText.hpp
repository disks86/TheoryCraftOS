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

// Pieces of the pages made for lessons.
#pragma once
#include "Ai/Value.hpp"
#include "Knowledge/ArchivePages.hpp"
#include "Utility/String.hpp"

namespace education {

using knowledge::append_escaped;

// JSON inside a <script> element: nothing in it may end the element.
[[nodiscard]] bool append_state(const ai::Value& state, String* out);
// A path in an address: what may not stand there is written as %XX.
[[nodiscard]] bool append_path(StringView path, String* out);

}  // namespace education
