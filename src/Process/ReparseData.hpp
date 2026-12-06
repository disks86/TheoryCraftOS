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
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

// The buffers of NTFS reparse points (FSCTL_SET_REPARSE_POINT, FSCTL_GET_REPARSE_POINT, FSCTL_DELETE_REPARSE_POINT) and the names a mount point or a symbolic
// link leads to. A reparse point is a REPARSE_DATA_BUFFER { ULONG ReparseTag; USHORT ReparseDataLength; USHORT Reserved; data } for a tag of Microsoft's (bit 31),
// and a REPARSE_GUID_DATA_BUFFER (the same header, then a GUID, then the data) for anybody else's. Kept apart from WindowsReparse.cpp so the host test can feed
// them damaged buffers.
namespace process::windowsabi {

constexpr uint32_t kReparseTagMountPoint = 0xA0000003u, kReparseTagSymlink = 0xA000000Cu;
constexpr uint32_t kSymlinkFlagRelative = 1;      // SYMLINK_FLAG_RELATIVE
// REPARSE_DATA_BUFFER_HEADER_SIZE, REPARSE_GUID_DATA_BUFFER_HEADER_SIZE, and sizeof(REPARSE_GUID_DATA_BUFFER): the least FSCTL_GET_REPARSE_POINT writes part of.
constexpr uint32_t kReparseHeaderSize = 8, kReparseGuidHeaderSize = 24, kReparseGetMinimum = 28;
constexpr uint32_t kMaxReparseDataSize = 16 * 1024;      // MAXIMUM_REPARSE_DATA_BUFFER_SIZE

constexpr uint32_t kStatusNotAReparsePoint = 0xC0000275u, kStatusIoReparseTagInvalid = 0xC0000276u, kStatusIoReparseTagMismatch = 0xC0000277u,
                   kStatusIoReparseDataInvalid = 0xC0000278u, kStatusIoReparseTagNotHandled = 0xC0000279u, kStatusReparsePointNotResolved = 0xC0000280u,
                   kStatusReparseAttributeConflict = 0xC00002B2u, kStatusInvalidBufferSize = 0xC0000206u, kStatusObjectNameInvalidReparse = 0xC0000033u,
                   kStatusObjectPathNotFoundReparse = 0xC000003Au;

// IsReparseTagMicrosoft, IsReparseTagDirectory (a tag that may sit on a directory that has entries), IsReparseTagNameSurrogate.
inline bool reparse_tag_microsoft(uint32_t tag) { return (tag & 0x80000000u) != 0; }
inline bool reparse_tag_directory(uint32_t tag) { return (tag & 0x10000000u) != 0; }
inline bool reparse_tag_name_surrogate(uint32_t tag) { return (tag & 0x20000000u) != 0; }
// IsReparseTagValid: only the bits of IO_REPARSE_TAG_VALID_VALUES, and above the reserved range (0, 1 and 2).
inline bool reparse_tag_valid(uint32_t tag) { return (tag & ~0xF000FFFFu) == 0 && tag > 2; }

// The tag of a reparse point's data (0 if it is shorter than a tag).
uint32_t reparse_tag_of(ConstByteView data);

// The checks of FSCTL_SET_REPARSE_POINT's buffer (FsRtlValidateReparsePointBuffer): the size of the header for the kind of tag, ReparseDataLength the rest of the
// buffer exactly, a valid tag, no more than MAXIMUM_REPARSE_DATA_BUFFER_SIZE; a mount point with its two names as NTFS lays them out (the substitute name at
// offset 0, the print name right after its terminating null, each null-terminated, nothing after), a symbolic link with names inside its buffer and a substitute
// name that is not empty. STATUS_SUCCESS, STATUS_INVALID_BUFFER_SIZE (no buffer), STATUS_IO_REPARSE_TAG_INVALID or STATUS_IO_REPARSE_DATA_INVALID.
[[nodiscard]] uint32_t reparse_check_set(ConstByteView buffer);

// The checks of FSCTL_DELETE_REPARSE_POINT's buffer: a header alone (REPARSE_GUID_DATA_BUFFER_HEADER_SIZE, or REPARSE_DATA_BUFFER_HEADER_SIZE for a tag of
// Microsoft's) with a ReparseDataLength of 0, and a valid tag, which goes to *tag.
[[nodiscard]] uint32_t reparse_check_delete(ConstByteView buffer, uint32_t* tag);

// Whether two buffers of a tag that is not Microsoft's name the same GUID (a reparse point is only replaced or deleted by its owner's GUID). False if either is
// too short to have one.
bool reparse_same_guid(ConstByteView a, ConstByteView b);

// The names of a mount point or a symbolic link (as UTF-16LE bytes inside `data`) and the symbolic link's flags. False for any other tag or a buffer whose names
// are not inside it.
struct ReparseLink {
  uint32_t tag = 0;
  uint32_t flags = 0;
  ConstByteView substitute;
  ConstByteView print;
};
[[nodiscard]] bool reparse_parse_link(ConstByteView data, ReparseLink* link);

// Where a relative symbolic link leads: `substitute` (UTF-8, '\' between names) taken from `directory` (a cleaned virtual path, '/' between names, "/" for the
// root). "." names are skipped and ".." goes up a level, as NTFS takes them in a link's target; an empty name ("a\\b") or one with a character no NT name may have
// is STATUS_OBJECT_NAME_INVALID, climbing above the root is STATUS_IO_REPARSE_DATA_INVALID. *out gets the virtual path, *trailing_separator whether the target
// ended in '\' (it must be a directory).
[[nodiscard]] uint32_t reparse_relative_target(StringView directory, StringView substitute, String* out, bool* trailing_separator);

// The checks of the names below the drive of an absolute target ("\??\C:\a\b": `rest` is "a\b"): an empty name ("a\\b") or ".." is STATUS_OBJECT_NAME_INVALID,
// a "." is a name that is not there (STATUS_OBJECT_PATH_NOT_FOUND), a character no NT name may have is STATUS_OBJECT_NAME_INVALID. One trailing '\' is allowed.
[[nodiscard]] uint32_t reparse_check_absolute_names(StringView rest);

}  // namespace process::windowsabi
