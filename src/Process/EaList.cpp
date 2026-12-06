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
#include "Process/EaList.hpp"

namespace process::windowsabi {

namespace {

// A character no attribute name may have (as NTFS and FAT refuse them: the characters that are not legal in a FAT file name, and the control characters).
bool bad_name_character(uint8_t c) {
  constexpr char kBad[] = "\"*+,/:;<=>?[\\]|";
  if (c < 0x20) return true;
  for (char b : kBad) if (b != 0 && uint8_t(b) == c) return true;
  return false;
}

}  // namespace

uint32_t ea_check_full_list(ConstByteView list, uint32_t* error_offset) {
  uint64_t at = 0;
  for (;;) {
    *error_offset = uint32_t(at);
    if (list.size() - at < 8) [[unlikely]] return kEaListInconsistent;
    const uint64_t next = ea_read_u32(list, at), name_size = list[at + 5], value_size = list[at + 6] | (uint64_t{list[at + 7]} << 8);
    const uint64_t needed = 8 + name_size + 1 + value_size;
    if (needed > list.size() - at) [[unlikely]] return kEaListInconsistent;
    if (list[at + 8 + name_size] != 0) [[unlikely]] return kEaListInconsistent;      // (the name ends with its terminator)
    if (next == 0) return kEaStatusSuccess;
    if (next != ea_aligned4(needed) || next > list.size() - at) [[unlikely]] return kEaListInconsistent;      // (the next entry starts where this one ends, on a 4-byte boundary)
    at += next;
  }
}

uint32_t ea_check_set_list(ConstByteView list, uint32_t* error_offset) {
  *error_offset = 0;
  if (list.size() == 0) return kEaStatusSuccess;
  if (const uint32_t valid = ea_check_full_list(list, error_offset); valid != kEaStatusSuccess) [[unlikely]] return valid;
  for (uint64_t at = 0;;) {
    *error_offset = uint32_t(at);
    const uint64_t name_size = list[at + 5];
    if (list[at + 4] & ~kEaFlagNeedEa) [[unlikely]] return kInvalidEaFlag;
    if (name_size == 0) [[unlikely]] return kInvalidEaName;
    for (uint64_t i = 0; i < name_size; ++i) if (bad_name_character(list[at + 8 + i])) [[unlikely]] return kInvalidEaName;
    const uint64_t next = ea_read_u32(list, at);
    if (next == 0) break;
    at += next;
  }
  *error_offset = 0;
  return kEaStatusSuccess;
}

}  // namespace process::windowsabi
