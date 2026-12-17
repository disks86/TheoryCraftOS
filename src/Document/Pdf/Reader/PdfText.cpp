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

#include "Document/Pdf/Reader/PdfText.hpp"

#include "Document/Pdf/Reader/FontNames.hpp"

namespace document::pdf {

namespace {

// Where PDFDocEncoding (annex D.3) is not Latin-1: 0x18 to 0x1F, and 0x80 to 0xA0.
constexpr uint16_t kLow[8] = {0x02D8, 0x02C7, 0x02C6, 0x02D9, 0x02DD, 0x02DB, 0x02DA, 0x02DC};
constexpr uint16_t kHigh[33] = {0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, 0x2039, 0x203A, 0x2212, 0x2030, 0x201E, 0x201C, 0x201D, 0x2018, 0x2019,
                                0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141, 0x0152, 0x0160, 0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0xFFFD, 0x20AC};

}  // namespace

bool append_text_string(ConstByteView b, String* out) {
  if (b.size() >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE))) {
    const uint32_t high = b[0] == 0xFE ? 0 : 1;
    uint32_t lead = 0;
    bool escaped = false;
    for (uint64_t i = 2; i + 1 < b.size(); i += 2) {
      const uint32_t unit = uint32_t{b[i + high]} << 8 | b[i + 1 - high];
      if (unit == 0x1B) {   // a language code between two of these
        escaped = !escaped;
        continue;
      }
      if (escaped) continue;
      if (unit >= 0xD800 && unit < 0xDC00) {
        lead = unit;
        continue;
      }
      const bool trail = unit >= 0xDC00 && unit < 0xE000;
      const uint32_t code = trail ? (lead ? 0x10000 + ((lead - 0xD800) << 10) + (unit - 0xDC00) : 0xFFFD) : unit;
      lead = 0;
      if (code != 0 && !append_code_point(out, code)) [[unlikely]] return false;
    }
    return true;
  }
  if (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) return out->append(StringView(b.dropped(3)));
  for (const uint8_t c : b) {
    const uint32_t code = c >= 0x18 && c < 0x20 ? kLow[c - 0x18] : c >= 0x80 && c <= 0xA0 ? kHigh[c - 0x80] : c;
    if (code != 0 && !append_code_point(out, code)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace document::pdf
