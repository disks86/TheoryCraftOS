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
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

// NTFS reparse points and object identifiers for the Windows file services: the FSCTLs that set, read and delete them, and the walk that follows mount points and
// symbolic links along a path the way the I/O manager reparses an open (STATUS_REPARSE, again and again, until no reparse point is left). The reparse data and the
// object identifier are node attributes of the file system (IFileSystem::get_node_attribute), so they live with the node: a hard link shares them, a rename keeps
// them, removing the node removes them. ReparseData.hpp checks and parses the buffers.
namespace process::windowsabi {

// The reparse points along a virtual path (cleaned, '/' between names) from the name after `resolved_prefix` bytes on (what is before it - the directory of a
// RootDirectory handle - was opened already). A mount point or a symbolic link puts its target in place of the names up to it and the walk starts again from
// the root; a tag with the directory bit (IsReparseTagDirectory) is passed through like an ordinary directory; any other tag is
// STATUS_IO_REPARSE_TAG_NOT_HANDLED (no filter here handles one). The last name is followed only with `follow_last` (an open without FILE_OPEN_REPARSE_POINT).
// A target outside the volumes ("\Device\NamedPipe\") reached as the last name goes to *device (UTF-8, as the link has it) with STATUS_SUCCESS: the caller
// opens it. *trailing_separator is set when the target of the last name ends in '\' (it must be a directory). Missing names are left to the caller's lookup.
// Errors: STATUS_OBJECT_NAME_INVALID or STATUS_OBJECT_PATH_NOT_FOUND for a target that is not a name of the right syntax, STATUS_IO_REPARSE_DATA_INVALID for a
// relative target that climbs above the root, STATUS_NOT_A_DIRECTORY for a mount point whose target is a file, STATUS_FILE_IS_A_DIRECTORY or
// STATUS_NOT_A_DIRECTORY for a last symbolic link whose target is of the other kind, STATUS_REPARSE_POINT_NOT_RESOLVED after 63 reparse points.
[[nodiscard]] uint32_t reparse_follow(Process& p, String* virtual_path, uint64_t resolved_prefix, bool follow_last, bool* trailing_separator, String* device);

// Whether a tag makes an open reparse (anything but none and the tags with the directory bit, which a directory keeps as an ordinary one).
inline bool reparse_tag_reparses(uint32_t tag) { return tag != 0 && (tag & 0x10000000u) == 0; }

// NtFsControlFile on an open file or directory for the reparse point and object identifier codes (FSCTL_SET/GET/DELETE_REPARSE_POINT, FSCTL_SET/GET/DELETE_OBJECT_ID,
// FSCTL_SET_OBJECT_ID_EXTENDED, FSCTL_CREATE_OR_GET_OBJECT_ID). *handled is false for any other code. The IO_STATUS_BLOCK at `status_block` is written for a call that
// completes (success or a warning); the NTSTATUS is returned.
[[nodiscard]] uint32_t reparse_fs_control(Process& p, uint64_t slot, uint64_t status_block, uint32_t code, uint64_t input, uint64_t input_length, uint64_t output,
                                          uint64_t output_length, bool* handled);

// FILE_OPEN_BY_FILE_ID with a 16-byte name: the node of the volume whose object identifier is `object_id`, as a virtual path. STATUS_INVALID_PARAMETER where the
// file system keeps none (as NTFS's open by object ID fails on FAT), STATUS_OBJECT_NAME_NOT_FOUND where no node has it.
[[nodiscard]] uint32_t reparse_path_by_object_id(Process& p, ConstByteView object_id, String* virtual_path);

}  // namespace process::windowsabi
