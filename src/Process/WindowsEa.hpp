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
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"
#include "Process/EaList.hpp"

// Extended attributes of files and directories (NtQueryEaFile, NtSetEaFile, NtCreateFile's EaBuffer, FileEaInformation and the EaSize of directory listings), kept
// the way NTFS keeps them: name/value pairs with an upper-case name of 1..255 OEM characters, a value of up to 65535 bytes, and the FILE_NEED_EA flag. They are
// kept with the node in the object manager's blob store (kind kBlobExtendedAttributes), so they follow it when it is renamed and go when it is removed.
namespace process::windowsabi {

uint32_t nt_query_ea_file(Process& p, const SyscallRequest& r);
uint32_t nt_set_ea_file(Process& p, const SyscallRequest& r);

// Changes the extended attributes of the node at `path` by a FILE_FULL_EA_INFORMATION list (an entry with a value sets the attribute, one without removes it). With
// `replace` the node first loses all it had (a file that is created, superseded or overwritten takes the list of NtCreateFile). The status, and *error_offset the offset
// of the entry at fault for STATUS_EA_LIST_INCONSISTENT, STATUS_INVALID_EA_NAME and STATUS_INVALID_EA_FLAG.
[[nodiscard]] uint32_t ea_change(StringView path, ConstByteView list, bool replace, uint32_t* error_offset);

// FILE_EA_INFORMATION.EaSize (and the EaSize of a directory listing): the size of the node's attributes as a FILE_FULL_EA_INFORMATION list, 0 for none.
uint32_t ea_size(StringView path);

// Whether the node has an attribute flagged FILE_NEED_EA (a program that opens it with FILE_NO_EA_KNOWLEDGE is refused).
bool ea_needed(StringView path);

}  // namespace process::windowsabi
