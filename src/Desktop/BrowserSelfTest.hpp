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
#pragma once
// The web browser tried in the running system (TCOS_BROWSER_SELFTEST, tests/browser_qemu.sh): test pages are written to /AppStore/WebBrowser/SelfTest and opened
// in a browser window as a user would open them. Each page checks itself with its scripts; what it needs a person for (a click, typing, the wheel) it asks
// for on its console ("selftest: do click 120 45"), and that is done with the mouse and the keyboard of the window. The lines go to the debug console as
// "browser-selftest: ...".
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace desktop {

class Desktop;

// Opens each page and runs it to its end. True if every check of every page passed, and no script error was reported. `print` writes a piece of a line to
// the debug console (the kernel's console::puts).
using SelfTestPrint = void (*)(StringView text);
[[nodiscard]] bool run_browser_selftest(Desktop& shell, filesystem::IFileSystem& files, allocators::IAllocator& allocator, SelfTestPrint print);

// The commands a page may give ("click X Y", "type TEXT", "key enter", "wheel X Y NOTCHES"), parsed. False if the line is not one.
struct BrowserSelfTestCommand {
  enum class Kind : uint8_t { Click, Type, Enter, Wheel } kind = Kind::Click;
  int32_t x = 0, y = 0, notches = 0;
  StringView text;   // (Type: within the line given)
};
namespace detail {
// A whole number at the start of *rest (after blanks), at most 9 digits, with its sign; *rest goes past it.
inline bool parse_selftest_int(StringView* rest, int32_t* out) {
  StringView r = rest->trimmed();
  const bool negative = r.starts_with("-");
  if (negative) r = r.without_prefix(1);
  int32_t v = 0;
  uint64_t digits = 0;
  while (digits < r.size() && digits < 9 && uint32_t(r[digits] - '0') < 10) v = v * 10 + (r[digits++] - '0');
  if (digits == 0 || (digits < r.size() && uint32_t(r[digits] - '0') < 10)) [[unlikely]] return false;   // (none, or too many)
  *out = negative ? -v : v;
  *rest = r.without_prefix(digits);
  return true;
}
}  // namespace detail

[[nodiscard]] inline bool parse_browser_selftest_command(StringView line, BrowserSelfTestCommand* out) {
  *out = BrowserSelfTestCommand();
  StringView rest = line.trimmed();
  if (rest.starts_with("click ")) {
    out->kind = BrowserSelfTestCommand::Kind::Click;
    rest = rest.without_prefix(6);
    return detail::parse_selftest_int(&rest, &out->x) && detail::parse_selftest_int(&rest, &out->y) && rest.trimmed().empty();
  }
  if (rest.starts_with("type ")) {
    out->kind = BrowserSelfTestCommand::Kind::Type;
    out->text = rest.without_prefix(5);
    for (const char c : out->text)
      if (c != ' ' && uint32_t(c - 'a') >= 26) [[unlikely]] return false;   // (lowercase letters and spaces: no shift to press)
    return !out->text.empty();
  }
  if (rest == StringView("key enter")) {
    out->kind = BrowserSelfTestCommand::Kind::Enter;
    return true;
  }
  if (rest.starts_with("wheel ")) {
    out->kind = BrowserSelfTestCommand::Kind::Wheel;
    rest = rest.without_prefix(6);
    return detail::parse_selftest_int(&rest, &out->x) && detail::parse_selftest_int(&rest, &out->y) && detail::parse_selftest_int(&rest, &out->notches) &&
           rest.trimmed().empty() && out->notches != 0 && out->notches >= -100 && out->notches <= 100;
  }
  return false;
}

}  // namespace desktop
