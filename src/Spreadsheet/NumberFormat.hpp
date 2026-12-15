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

// Number formats: the codes spreadsheet programs give cells ("0.00", "#,##0;[Red]-#,##0", "yyyy-mm-dd", "h:mm AM/PM", "# ?/?", "[$€-407] 0.00", "@"), and
// what a number looks like in one. A date is a number: the days since 1899-12-30 (so that 1 is the last day of 1899 and, from March 1900 on, the count is
// the one every spreadsheet program uses), its fraction the time of day.
#pragma once
#include <stdint.h>

#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace spreadsheet {

// Appends the number the way the format shows it. "" and "General" are the sheet's own way (Sheet::format_number). A date format given a number that is no
// date (negative, or past the year 9999) shows "#####". False if memory ran out.
[[nodiscard]] bool append_formatted(String* out, StringView code, double value);
// The same for text: the format's text section ("@" is the text), or the text as it is. False if memory ran out.
[[nodiscard]] bool append_formatted_text(String* out, StringView code, StringView text);

// What kind of number the format is for.
enum class FormatKind : uint8_t { Number, Percent, Date, Time, DateTime, Duration, Text };
FormatKind format_kind(StringView code);
inline bool is_date_kind(FormatKind kind) { return kind == FormatKind::Date || kind == FormatKind::Time || kind == FormatKind::DateTime || kind == FormatKind::Duration; }

// The codes Excel files name by number (0 to 49, "" for a number that has none) and the number of a code (false if it has none).
StringView builtin_format(uint32_t id);
bool find_builtin_format(StringView code, uint32_t* id);

struct DateTime {
  int32_t year = 1900;
  uint32_t month = 1, day = 1, hour = 0, minute = 0, second = 0, millisecond = 0;
};
// The serial number of a date, and back (false outside the years 1900 to 9999).
double serial_of(const DateTime& when);
bool date_of(double serial, DateTime* out);

// "2024-05-01", "2024-05-01T12:30:00", "2024-05-01 12:30", "12:30:15.5" into a serial number (a time alone is a fraction of a day). False for anything else.
bool parse_iso_date(StringView text, double* serial);
// "PT12H30M15.5S" (the hours may pass 24) into days. False for anything else.
bool parse_duration(StringView text, double* days);
// Appends "2024-05-01" (a whole day), "2024-05-01T12:30:00", or "PT12H30M15S". False if memory ran out or it is no date.
[[nodiscard]] bool append_iso_date(String* out, double serial, bool always_time = false);
[[nodiscard]] bool append_duration(String* out, double days);

}  // namespace spreadsheet
