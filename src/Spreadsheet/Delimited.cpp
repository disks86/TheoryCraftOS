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

#include "Spreadsheet/Delimited.hpp"

namespace spreadsheet {

char guess_separator(StringView text) {
  // The one that comes in the same number on most of the first lines (outside quotes) wins; where they tie, the one named first.
  static constexpr char kCandidates[] = {'\t', ',', ';', '|'};
  uint32_t best = 0;
  char chosen = ',';
  for (const char candidate : kCandidates) {
    uint32_t first = 0, lines = 0, alike = 0, count = 0;
    bool quoted = false, any = false;
    for (uint64_t i = 0; i <= text.size() && i < 65536 && lines < 20; ++i) {
      const char c = i < text.size() ? text[i] : '\n';
      any = any || (c != '\n' && c != '\r');
      quoted = quoted != (c == '"');
      count += !quoted && c == candidate;
      if (c != '\n' || (quoted && i < text.size())) continue;
      if (any) {
        if (lines == 0) first = count;
        alike += count == first;
        ++lines;
      }
      any = false;
      count = 0;
    }
    if (first == 0) continue;
    const uint32_t score = alike * 100 / lines * 100 + (first < 99 ? first : 99);
    if (score > best) best = score, chosen = candidate;
  }
  return chosen;
}

Status read_delimited(ConstByteView data, char separator, Workbook* book, FileReport* report) {
  String text(book->allocator());
  if (!text_of_file(data, &text)) [[unlikely]] return Status::OutOfMemory;
  StringView t = text.view();
  if (t.size() > 5 && t.first(4).equals_ignore_case("sep=") && (t[5] == '\r' || t[5] == '\n')) {
    separator = t[4];
    t = t.substr(t[5] == '\r' && t.size() > 6 && t[6] == '\n' ? 7 : 6);
  }
  if (separator == 0) separator = guess_separator(t);
  Sheet* sheet = book->add_sheet("Sheet1");
  uint32_t dropped = 0;
  if (!sheet || !sheet->load_csv(t, &dropped, separator)) [[unlikely]] return Status::OutOfMemory;
  if (report) report->dropped += dropped, report->separator = separator;
  return Status::Ok;
}

Status write_delimited(Sheet& sheet, char separator, String* out) { return sheet.save_csv(out, separator) ? Status::Ok : Status::OutOfMemory; }

}  // namespace spreadsheet
