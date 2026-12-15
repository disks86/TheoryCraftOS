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

// Data Interchange Format (.dif): the values of one sheet, in pairs of lines. Formulas are written as their results and dates as they show: the format has
// neither formulas nor number formats.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

bool looks_like_dif(ConstByteView data);
[[nodiscard]] Status read_dif(ConstByteView data, Workbook* book, FileReport* report);
[[nodiscard]] Status write_dif(Sheet& sheet, const Workbook& book, String* out);

}  // namespace spreadsheet
