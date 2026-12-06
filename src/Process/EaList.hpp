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
#include "Utility/ArrayView.hpp"

// The checks Windows makes of a list of extended attributes a program hands in (NtSetEaFile, NtCreateFile's EaBuffer): a chain of FILE_FULL_EA_INFORMATION
// { ULONG NextEntryOffset; UCHAR Flags; UCHAR EaNameLength; USHORT EaValueLength; CHAR EaName[EaNameLength + 1]; BYTE Value[EaValueLength] }, each entry starting
// on a 4-byte boundary right after the one before. Kept apart from WindowsEa.cpp so the host test can feed them damaged lists.
namespace process::windowsabi {

constexpr uint32_t kEaStatusSuccess = 0, kEaListInconsistent = 0x80000014u, kInvalidEaName = 0x80000013u, kInvalidEaFlag = 0x80000015u;
constexpr uint8_t kEaFlagNeedEa = 0x80;      // FILE_NEED_EA, the one flag an attribute can have

// IoCheckEaBufferValidity: whether `list` is a well-formed FILE_FULL_EA_INFORMATION list. STATUS_SUCCESS, or STATUS_EA_LIST_INCONSISTENT with *error_offset the offset
// of the entry at fault (an empty list is inconsistent: it has no first entry).
[[nodiscard]] uint32_t ea_check_full_list(ConstByteView list, uint32_t* error_offset);

// The checks of ea_check_full_list, and those of the entries' names (1..255 characters, none that a FAT name may not have: STATUS_INVALID_EA_NAME) and flags (only
// FILE_NEED_EA: STATUS_INVALID_EA_FLAG), with *error_offset the offset of the entry at fault. An empty list passes (it changes nothing).
[[nodiscard]] uint32_t ea_check_set_list(ConstByteView list, uint32_t* error_offset);

// The little-endian ULONG at `at` (the caller has checked that four bytes are there).
inline uint32_t ea_read_u32(ConstByteView v, uint64_t at) { return v[at] | (uint32_t{v[at + 1]} << 8) | (uint32_t{v[at + 2]} << 16) | (uint32_t{v[at + 3]} << 24); }

inline uint64_t ea_aligned4(uint64_t n) { return (n + 3) & ~uint64_t{3}; }

}  // namespace process::windowsabi
