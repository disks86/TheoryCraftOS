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

#include "Education/PageText.hpp"

namespace education {

bool append_state(const ai::Value& state, String* out) {
  String text(out->allocator());
  if (!ai::write_json(state, ai::JsonStyle{}, &text)) [[unlikely]] return false;
  for (const char c : text.view())
    if (!(c == '<' ? out->append("\\u003c") : out->push_back(c))) [[unlikely]] return false;
  return true;
}

bool append_path(StringView path, String* out) {
  constexpr StringView kDigits = "0123456789ABCDEF", kPlain = "-._~/!$&'()*+,;=:@";
  for (const char c : path) {
    const uint8_t b = static_cast<uint8_t>(c);
    const bool plain = static_cast<uint8_t>(c - '0') < 10 || static_cast<uint8_t>((c | 0x20) - 'a') < 26 || kPlain.contains(c);
    if (!(plain ? out->push_back(c) : out->push_back('%') && out->push_back(kDigits[b >> 4]) && out->push_back(kDigits[b & 15]))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace education
