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
#include "Utility/FixedString.hpp"

namespace filesystem {

// Result of every filesystem operation (there are no exceptions). Ok means the
// operation completed; anything else leaves the filesystem as it was.
enum class Status : uint8_t {
  Ok,
  EndOfDirectory,   // IDirectory::next(): no more entries (not an error)
  NotFound,
  AlreadyExists,
  NotADirectory,
  IsADirectory,
  NotEmpty,         // removing a directory that still has entries
  Busy,             // removing or replacing something that is still open
  ReadOnly,
  NoSpace,
  InvalidPath,      // empty name, ".." component, name too long, ...
  InvalidArgument,
  IoError,          // the storage device failed
  Corrupt,          // the on-disk structures make no sense
  Unsupported,
  OutOfMemory,
  NoMedia,          // the medium is gone: a removable volume that was unplugged or ejected
  AccessDenied,     // permission refused (a network share that wants other rights)
  LoginRequired,    // a network server wants a user name and password and none was given
  LoginFailed,      // the user name or password was refused
  UntrustedHost,    // the server is not who it was: its host key or certificate changed since the first visit, or was refused
  Network,          // the network failed: the server could not be found or reached, or the connection broke
  TooManyLinks,     // following symbolic links to resolve a path went in a circle (or just too deep)
};

const char* status_name(Status status);

// The wall clock, for filesystems that stamp what they create and change: seconds since 1970-01-01 UTC, or 0 while no clock is known
// (the firmware's real-time clock can only be read from the boot core, so whoever owns it installs a function that answers from a value it
// keeps current). Install the source once, before the filesystems are used.
using UnixClock = uint64_t (*)(void* context);
void set_unix_clock(UnixClock clock, void* context);
uint64_t unix_time_now();
// How far the local time (what the taskbar shows, and what FAT stores) is ahead of UTC, in seconds; 0 when not known or the same.
void set_local_offset_seconds(int32_t seconds);
int32_t local_offset_seconds();

// Days since 1970-01-01 of a calendar date (month 1..12, day 1..31).
constexpr int64_t days_from_civil(int64_t year, int64_t month, int64_t day) {
  year -= month <= 2;
  const int64_t era = (year >= 0 ? year : year - 399) / 400, yoe = year - era * 400;
  const int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}
// The calendar date and time of day (UTC) of a number of seconds since 1970.
struct CivilTime {
  int32_t year = 1970;
  uint8_t month = 1, day = 1, hour = 0, minute = 0, second = 0;
};
constexpr CivilTime civil_from_unix(uint64_t seconds) {
  const int64_t days = static_cast<int64_t>(seconds / 86400), z = days + 719468;
  const int64_t era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
  CivilTime t;
  t.day = static_cast<uint8_t>(doy - (153 * mp + 2) / 5 + 1);
  t.month = static_cast<uint8_t>(mp < 10 ? mp + 3 : mp - 9);
  t.year = static_cast<int32_t>(yoe + era * 400 + (t.month <= 2));
  const uint64_t rest = seconds % 86400;
  t.hour = static_cast<uint8_t>(rest / 3600);
  t.minute = static_cast<uint8_t>(rest % 3600 / 60);
  t.second = static_cast<uint8_t>(rest % 60);
  return t;
}

enum class NodeType : uint8_t { File, Directory, Symlink };

// A node that holds no data of its own, as Unix file systems keep them (ext's inode types): a named pipe (FIFO), a socket's name, a device. Such a node
// reports NodeType::File with size 0 and this set; only file systems that store Unix node types make or report one (IFileSystem::create_special).
enum class SpecialNode : uint8_t { None, Fifo, Socket, CharDevice, BlockDevice };

// How IFileSystem::open_file() treats the path.
enum class OpenMode : uint8_t {
  Read,            // existing file, read only
  ReadWrite,       // existing file
  CreateOrOpen,    // read/write; created empty if missing
  CreateTruncate,  // read/write; created, or emptied if it exists
};

constexpr uint64_t kMaxNameLength = 255;

// One name in a directory (also what IFileSystem::stat() reports).
struct DirectoryEntry {
  FixedString<kMaxNameLength + 1> name;  // the last component only; empty for the root
  NodeType type = NodeType::File;        // a symbolic link reports what it points to (or File if that is not known): see is_symlink
  uint64_t size = 0;                     // bytes; 0 for directories
  bool read_only = false;
  bool is_symlink = false;               // the entry itself is a symbolic link (stat()/open_file() still follow it; this is for listings)
  uint64_t modified = 0;                 // last change of the contents, seconds since 1970-01-01 UTC; 0 when the filesystem has none
  uint64_t created = 0;                  // the same for creation; 0 when unknown
  uint64_t accessed = 0;                 // the same for the last access; 0 when unknown (no file system here keeps it: the layer above adds it)
  // The times in 100 ns units since 1601 (a FILETIME), when the layer above knows them better than the seconds above; 0 when it does not.
  uint64_t exact_created = 0, exact_modified = 0, exact_accessed = 0;
  // The Windows attributes of the file (FILE_ATTRIBUTE_HIDDEN, _SYSTEM, _ARCHIVE: windows_attribute::kStorable), when known: from a volume that
  // keeps them (FileSystemInfo::windows_attributes: FAT in its directory entries' attribute byte, NTFS in $STANDARD_INFORMATION and the
  // copies in $FILE_NAME and the folder indexes, ext in Samba's extended attribute user.DOSATTRIB, RAM in memory), or from the layer above for
  // one that does not (BeFS, ISO 9660, SquashFS, DwarFS, the network file systems: the Windows object manager keeps them while the system runs).
  uint32_t windows_attributes = 0;
  bool windows_attributes_known = false;
  // The identity of the file behind the name, when the file system knows one: every hard link to the same data reports the same id, and link_count says how many names it has.
  // 0 for both when it does not (the layer above then makes an index of the path and counts one link).
  uint64_t file_id = 0;
  uint32_t link_count = 0;
  SpecialNode special = SpecialNode::None;  // not plain data (see SpecialNode); None for every node of a file system without such types
  // The tag of the node's reparse point (NodeAttribute::ReparsePoint, its first four bytes), 0 when it has none or the file system keeps none.
  uint32_t reparse_tag = 0;
  // The Unix permission bits of the node (the low twelve bits of st_mode: rwx for owner, group and others, setuid, setgid, sticky), when the
  // file system reports them (a server reached over SFTP or FTP); unix_mode_known says whether it does.
  uint16_t unix_mode = 0;
  bool unix_mode_known = false;
};

// What NTFS keeps of a file besides its data and names, and a file system here may keep for the Windows layer (IFileSystem::get_node_attribute): the reparse
// point (NTFS's $REPARSE_POINT: a REPARSE_DATA_BUFFER or REPARSE_GUID_DATA_BUFFER, at most kMaxReparsePoint bytes) and the object identifier ($OBJECT_ID: a
// FILE_OBJECTID_BUFFER, kObjectIdSize bytes). They belong to the file, not to one of its names: every hard link shows them, and a rename keeps them.
enum class NodeAttribute : uint8_t { ReparsePoint, ObjectId };
constexpr uint64_t kMaxReparsePoint = 16 * 1024, kObjectIdSize = 64;

// What SetFileAttributes / SetFileTime change besides the contents; a field is only looked at when its `set_` flag is.
struct MetadataChange {
  bool set_read_only = false, read_only = false;
  bool set_modified = false;
  uint64_t modified = 0;                 // seconds since 1970-01-01 UTC
  bool set_created = false;
  uint64_t created = 0;
  bool set_unix_mode = false;            // the Unix permission bits (DirectoryEntry::unix_mode); Unsupported where the file system keeps none
  uint16_t unix_mode = 0;
  // The Windows attributes a volume may keep (windows_attribute::kStorable: hidden, system, archive; other bits are ignored). Unsupported
  // when a bit asked to be set is one the volume cannot keep (FileSystemInfo::windows_attributes); clearing such a bit is not an error.
  bool set_windows_attributes = false;
  uint32_t windows_attributes = 0;
};

// The FILE_ATTRIBUTE_* bits a file system may keep besides read-only (which DirectoryEntry::read_only carries).
namespace windows_attribute {
constexpr uint32_t kReadOnly = 0x01, kHidden = 0x02, kSystem = 0x04, kArchive = 0x20;
constexpr uint32_t kStorable = kHidden | kSystem | kArchive;
}  // namespace windows_attribute

struct FileSystemInfo {
  FixedString<16> type_name;  // "ramfs", "FAT32", ...
  FixedString<32> label;      // volume label; may be empty
  uint64_t total_bytes = 0;   // 0 = unbounded (a RAM filesystem without a limit)
  uint64_t free_bytes = 0;    // 0 when unknown (read-only filesystems do not count)
  bool read_only = false;
  bool node_attributes = false;  // the volume keeps reparse points and object identifiers (IFileSystem::set_node_attribute)
  uint32_t windows_attributes = 0;  // which of windows_attribute::kStorable the volume keeps (MetadataChange::set_windows_attributes); 0: none
  bool watches = false;             // the file system reports changes to watches (IFileSystem::add_watch)
};

}  // namespace filesystem
