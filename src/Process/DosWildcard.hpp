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
#include <stdint.h>
#include "Utility/StringView.hpp"

namespace process {

// File name expressions as NtQueryDirectoryFile takes them (FsRtlIsNameInExpression, ignoring case; names and expressions are UTF-8 and matched by code point):
//   *  any run of characters           ?  one character           <  (DOS_STAR) characters up to and including the last '.'
//   >  (DOS_QM) one character other than a '.' inside the name, or none before a '.' or the end (and then all the '>' after it are used up)
//   "  (DOS_DOT) a '.', or nothing at the end of the name
// A name matches if it does, or if its 8.3 short name does (a name that is not a valid 8.3 name has one, made the way NTFS makes the first alias). The directory
// entries "." and ".." match when the expression matches the empty name or ".".
bool nt_expression_matches(StringView expression, StringView name);

// Windows' file name patterns, as FindFirstFile uses them: the pattern is first normalised the way Win32 does it (a trailing run of dots and spaces is dropped if it
// ends with a space, else made one dot), then turned into an NT expression the way kernelbase does ('?' becomes '>', a '.' before '?', '*' or the end becomes '"', a
// '*' before '.' becomes '<') and matched with nt_expression_matches. `dos_pattern_to_expression` is that conversion; it returns the length written (at most
// `capacity`, 0 if it does not fit).
uint32_t dos_pattern_to_expression(StringView pattern, char* out, uint32_t capacity);
bool dos_wildcard_matches(StringView pattern, StringView name);

// Orders two names as NTFS orders a directory (and RtlCompareUnicodeString does ignoring case): by their upper-case UTF-16 code units, a prefix first. <0, 0, >0.
int nt_compare_names(StringView a, StringView b);

// The 8.3 alias of `name` (at most 12 characters, upper case) if it needs one; its length, or 0 if the name is a valid 8.3 name already (or cannot have an alias).
uint32_t dos_short_name(StringView name, char* out, uint32_t capacity);

}  // namespace process
