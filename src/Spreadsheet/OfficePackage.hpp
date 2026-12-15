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

// The packages of Office 2007 and later (.xlsx, .xlsb): a zip archive whose parts name each other in relationship files.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

struct Relationship {
  explicit Relationship(allocators::IAllocator& allocator) : id(allocator), type(allocator), target(allocator) {}
  String id, type, target;   // (the target as the name of a part)
};

// Appends what the part `source` ("": the package) is related to; other files do not count, and a part need not have any. False if memory ran out.
[[nodiscard]] bool read_relationships(allocators::IAllocator& allocator, media::ZipReader& zip, StringView source, List<Relationship>* out);
// The part a relationship of a part in `folder` ("xl/") leads to.
[[nodiscard]] bool resolve_target(StringView folder, StringView target, String* out);
// Has the package charts, pictures, comments, pivot tables or macros?
bool package_has_extras(const media::ZipReader& zip);

}  // namespace spreadsheet
