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

// The text strings of PDF (ISO 32000-1, 7.9.2.2): titles, names and labels, in UTF-16, UTF-8 or PDFDocEncoding.
#pragma once
#include "Document/Pdf/Reader/PdfObject.hpp"
#include "Utility/String.hpp"

namespace document::pdf {

// Appends the string as UTF-8. What cannot be made out becomes U+FFFD. False if memory ran out.
[[nodiscard]] bool append_text_string(ConstByteView bytes, String* out);

}  // namespace document::pdf
