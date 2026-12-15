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

// Symbolic link files (.slk, Microsoft's SYLK): one sheet as lines of text, with its formulas (in R1C1 notation), their results, number formats and column
// widths.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

bool looks_like_sylk(ConstByteView data);
[[nodiscard]] Status read_sylk(ConstByteView data, Workbook* book, FileReport* report);
// In Windows-1252, as Excel reads the format, if the text allows that, else in UTF-8.
[[nodiscard]] Status write_sylk(Sheet& sheet, const Workbook& book, ByteBuffer* out);

}  // namespace spreadsheet
