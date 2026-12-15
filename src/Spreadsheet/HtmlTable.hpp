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

// Web pages (.html): every table is a sheet. What Excel and LibreOffice add to the cells of the pages they save (the value behind what is shown, the number
// format, the formula) is read, and written in LibreOffice's way; a cell without that holds what typing its text would give. Many programs save such a page
// under a name that ends in ".xls".
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

bool looks_like_html(ConstByteView data);
[[nodiscard]] Status read_html(ConstByteView data, Workbook* book, FileReport* report);
[[nodiscard]] Status write_html(Workbook& book, String* out);

}  // namespace spreadsheet
