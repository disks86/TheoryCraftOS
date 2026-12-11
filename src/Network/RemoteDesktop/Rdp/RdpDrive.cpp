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

#include "Network/RemoteDesktop/Rdp/RdpDrive.hpp"
#include "FileSystem/ChangeWatch.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

using filesystem::DirectoryEntry;
using filesystem::NodeType;
using filesystem::Status;

namespace {

// ACCESS_MASK bits (MS-DTYP 2.4.3) and the generic rights as a file maps them.
constexpr uint32_t kReadData = 0x0001, kWriteData = 0x0002, kAppendData = 0x0004, kReadEa = 0x0008, kWriteEa = 0x0010, kExecute = 0x0020,
                   kReadAttributes = 0x0080, kWriteAttributes = 0x0100, kDelete = 0x00010000, kReadControl = 0x00020000, kSynchronize = 0x00100000,
                   kMaximumAllowed = 0x02000000, kGenericAll = 0x10000000, kGenericExecute = 0x20000000, kGenericWrite = 0x40000000,
                   kGenericRead = 0x80000000;
constexpr uint32_t kFileAllAccess = 0x001F01FF;
constexpr uint32_t kDataAccess = kReadData | kWriteData | kAppendData | kExecute;
constexpr uint32_t kShareRead = 1, kShareWrite = 2, kShareDelete = 4;
// CreateDisposition and the Information the response gives.
constexpr uint32_t kSupersede = 0, kOpen = 1, kCreateNew = 2, kOpenIf = 3, kOverwrite = 4, kOverwriteIf = 5;
constexpr uint8_t kSuperseded = 0, kOpened = 1, kCreated = 2, kOverwritten = 3;
// CreateOptions.
constexpr uint32_t kDirectoryFile = 0x00000001, kNonDirectoryFile = 0x00000040, kDeleteOnClose = 0x00001000, kOpenByFileId = 0x00002000;
// FILE_ATTRIBUTE_*.
constexpr uint32_t kAttrReadOnly = 0x01, kAttrHidden = 0x02, kAttrSystem = 0x04, kAttrDirectory = 0x10, kAttrArchive = 0x20, kAttrNormal = 0x80,
                   kAttrTemporary = 0x100, kAttrReparsePoint = 0x400, kAttrNotContentIndexed = 0x2000;
// Attributes that carry nothing a file system here has to keep (hints, or what the others say), and so can be "set" without one.
constexpr uint32_t kAttrAccepted = kAttrReadOnly | kAttrDirectory | kAttrArchive | kAttrNormal | kAttrTemporary | kAttrNotContentIndexed;
// FS_INFORMATION_CLASS and FILE_INFORMATION_CLASS values.
constexpr uint32_t kFsVolume = 1, kFsLabel = 2, kFsSize = 3, kFsDevice = 4, kFsAttribute = 5, kFsFullSize = 7;
constexpr uint32_t kFileDirectory = 1, kFileFullDirectory = 2, kFileBothDirectory = 3, kFileBasic = 4, kFileStandard = 5, kFileRename = 10,
                   kFileNames = 12, kFileDisposition = 13, kFileAllocation = 19, kFileEndOfFile = 20, kFileAlternateName = 21,
                   kFileAttributeTag = 35;
// FILE_FS_ATTRIBUTE_INFORMATION's flags.
constexpr uint32_t kFsCasePreserved = 0x00000002, kFsUnicodeOnDisk = 0x00000004, kFsCaseSensitive = 0x00000001, kFsReadOnlyVolume = 0x00080000,
                   kFsReparsePoints = 0x00000080, kFsObjectIds = 0x00010000;
constexpr uint32_t kFileDeviceDisk = 0x00000007;
// The device control codes answered.
constexpr uint32_t kFsctlIsVolumeMounted = 0x00090028, kFsctlGetCompression = 0x0009003C, kFsctlGetObjectId = 0x0009009C,
                   kFsctlGetReparsePoint = 0x000900A8, kFsctlQueryAllocatedRanges = 0x000940CF;
// RDP_LOWIO_OP_*.
constexpr uint32_t kSharedLock = 2, kExclusiveLock = 3, kUnlock = 4, kUnlockMultiple = 5;
constexpr uint32_t kInvalidLockRange = 0xC00001A1;
// FILE_NOTIFY_CHANGE_* and FILE_ACTION_*.
constexpr uint32_t kNotifyFileName = 0x01, kNotifyDirName = 0x02, kNotifyAttributes = 0x04, kNotifySize = 0x08, kNotifyLastWrite = 0x10,
                   kNotifyLastAccess = 0x20, kNotifyCreation = 0x40;
// What a modification (ChangeAction::Modified: contents, times or attributes) answers to.
constexpr uint32_t kNotifyModified = kNotifyAttributes | kNotifySize | kNotifyLastWrite | kNotifyLastAccess | kNotifyCreation;
// The Windows attributes a volume may keep (FileSystemInfo::windows_attributes).
constexpr uint32_t kAttrKept = kAttrHidden | kAttrSystem | kAttrArchive;
constexpr uint32_t kActionAdded = 1, kActionRemoved = 2, kActionModified = 3;
constexpr uint64_t kWriteToEnd = 0xFFFFFFFFFFFFFFFFull, kUseFilePointer = 0xFFFFFFFFFFFFFFFEull;
constexpr uint64_t kUnixEpochAsFiletime = 116444736000000000ull;
constexpr uint32_t kAllocationUnit = RedirectedDrive::kBytesPerSector * RedirectedDrive::kSectorsPerUnit;

bool put64(ByteBuffer* out, uint64_t v) { return out->put32(static_cast<uint32_t>(v)) && out->put32(static_cast<uint32_t>(v >> 32)); }

uint64_t filetime(uint64_t unix_seconds, uint64_t exact) {
  if (exact) return exact;
  return unix_seconds ? unix_seconds * 10000000ull + kUnixEpochAsFiletime : 0;
}

// A FILETIME as seconds since 1970 (0 for one before it).
uint64_t unix_from_filetime(uint64_t ft) { return ft > kUnixEpochAsFiletime ? (ft - kUnixEpochAsFiletime) / 10000000ull : 0; }

uint64_t allocation_of(uint64_t size) { return (size + kAllocationUnit - 1) / kAllocationUnit * kAllocationUnit; }

uint32_t attributes_of(const DirectoryEntry& e) {
  uint32_t a = e.windows_attributes_known ? e.windows_attributes & ~(kAttrReadOnly | kAttrDirectory | kAttrNormal) : 0;
  if (e.type == NodeType::Directory) a |= kAttrDirectory;
  if (e.read_only) a |= kAttrReadOnly;
  if (e.reparse_tag) a |= kAttrReparsePoint;
  if (e.type != NodeType::Directory && !e.windows_attributes_known) a |= kAttrArchive;
  return a ? a : kAttrNormal;
}

uint32_t expand_access(uint32_t access) {
  if (access & kGenericRead) access |= kReadData | kReadEa | kReadAttributes | kReadControl | kSynchronize;
  if (access & kGenericWrite) access |= kWriteData | kAppendData | kWriteEa | kWriteAttributes | kReadControl | kSynchronize;
  if (access & kGenericExecute) access |= kExecute | kReadAttributes | kReadControl | kSynchronize;
  if (access & kGenericAll) access |= kFileAllAccess;
  return access & ~(kGenericRead | kGenericWrite | kGenericExecute | kGenericAll);
}

// A name Windows does not allow in a path component (MS-FSCC 2.1.5.2).
bool name_valid(StringView name) {
  if (name.empty() || name.size() > filesystem::kMaxNameLength || name.equals(".") || name.equals("..")) return false;
  for (char ch : name) {
    const uint8_t c = static_cast<uint8_t>(ch);
    if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '|' || c == '?' || c == '*') return false;
  }
  return true;
}

uint64_t hash_name(StringView name) {
  uint64_t h = 1469598103934665603ull;   // FNV-1a
  for (char c : name) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
  return h;
}

// The next UTF-8 code point of `text` at *at (one byte as it is if it is not valid UTF-8).
uint32_t next_code_point(StringView text, uint64_t* at) {
  const uint8_t b = static_cast<uint8_t>(text[*at]);
  uint32_t extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
  if (extra > text.size() - *at - 1) extra = 0;
  uint32_t cp = extra == 0 ? b : b & (0x3F >> extra);
  for (uint32_t k = 1; k <= extra; ++k) cp = (cp << 6) | (static_cast<uint8_t>(text[*at + k]) & 0x3F);
  *at += extra + 1;
  return cp;
}

uint32_t fold(uint32_t c) { return c - 'A' < 26u ? c + 32 : c; }

StringView fs_path(StringView path) { return path.empty() ? StringView("/") : path; }

// `path` (a watch's spelling) below `directory` (watch_path()'s), joined with '\' into *out; false when it is not below it. Components are
// compared without regard to ASCII case, as the watch list does, and empty and "." components do not count.
bool relative_below(StringView directory, StringView path, ByteBuffer* out, bool* nested) {
  auto next = [](StringView text, uint64_t* at) {
    for (;;) {
      while (*at < text.size() && text[*at] == '/') ++*at;
      const uint64_t start = *at;
      while (*at < text.size() && text[*at] != '/') ++*at;
      const StringView c = text.substr(start, *at - start);
      if (!c.equals(".")) return c;
    }
  };
  uint64_t d = 0, p = 0;
  for (;;) {
    const StringView dc = next(directory, &d);
    if (dc.empty()) break;
    if (!next(path, &p).equals_ignore_case(dc)) return false;
  }
  *nested = false;
  bool any = false;
  for (;;) {
    const StringView c = next(path, &p);
    if (c.empty()) break;
    if (any) {
      *nested = true;
      if (!out->put8('\\')) [[unlikely]] return false;
    }
    if (!out->append(c.bytes())) [[unlikely]] return false;
    any = true;
  }
  return any;
}

}  // namespace

uint32_t nt_status(Status status) {
  switch (status) {
    case Status::Ok: return ntstatus::kSuccess;
    case Status::EndOfDirectory: return ntstatus::kNoMoreFiles;
    case Status::NotFound: return ntstatus::kObjectNameNotFound;
    case Status::AlreadyExists: return ntstatus::kObjectNameCollision;
    case Status::NotADirectory: return ntstatus::kNotADirectory;
    case Status::IsADirectory: return ntstatus::kFileIsADirectory;
    case Status::NotEmpty: return ntstatus::kDirectoryNotEmpty;
    case Status::Busy: return ntstatus::kSharingViolation;
    case Status::ReadOnly: return ntstatus::kMediaWriteProtected;
    case Status::NoSpace: return ntstatus::kDiskFull;
    case Status::InvalidPath: return ntstatus::kObjectNameInvalid;
    case Status::InvalidArgument: return ntstatus::kInvalidParameter;
    case Status::IoError: return ntstatus::kIoDeviceError;
    case Status::Corrupt: return ntstatus::kFileCorrupt;
    case Status::Unsupported: return ntstatus::kNotSupported;
    case Status::OutOfMemory: return ntstatus::kNoMemory;
    case Status::NoMedia: return ntstatus::kNoMediaInDevice;
    case Status::AccessDenied:
    case Status::LoginRequired:
    case Status::UntrustedHost: return ntstatus::kAccessDenied;
    case Status::LoginFailed: return ntstatus::kLogonFailure;
    case Status::Network: return ntstatus::kUnexpectedNetworkError;
    case Status::TooManyLinks: return ntstatus::kTooManyLinks;
  }
  return ntstatus::kUnsuccessful;
}

bool name_matches(StringView pattern, StringView name) {
  // FsRtlIsNameInExpression as a set of positions in the pattern, moved on one character of the name at a time.
  constexpr uint32_t kMax = 512;
  uint32_t p[kMax], n[kMax];
  uint32_t plen = 0, nlen = 0;
  for (uint64_t at = 0; at < pattern.size();) {
    if (plen == kMax) [[unlikely]] return false;
    p[plen++] = next_code_point(pattern, &at);
  }
  for (uint64_t at = 0; at < name.size();) {
    if (nlen == kMax) [[unlikely]] return false;
    n[nlen++] = next_code_point(name, &at);
  }
  // Where the last period of the name is (DOS_STAR stops before it).
  uint32_t last_dot = nlen;
  for (uint32_t i = 0; i < nlen; ++i)
    if (n[i] == '.') last_dot = i;
  constexpr uint32_t kWords = (kMax + 1 + 63) / 64;
  uint64_t set[kWords] = {}, next[kWords];
  auto has = [](const uint64_t* s, uint32_t i) { return (s[i >> 6] >> (i & 63)) & 1; };
  auto add = [](uint64_t* s, uint32_t i) { s[i >> 6] |= uint64_t{1} << (i & 63); };
  // The positions reachable without taking a character: past '*' and '<' (zero characters), '"' at the end, '>' at a period or the end.
  auto close = [&](uint64_t* s, uint32_t at) {
    for (uint32_t i = 0; i < plen; ++i) {
      if (!has(s, i)) continue;
      const uint32_t c = p[i];
      const bool skip = c == '*' || c == '<' || (c == '"' && at == nlen) || (c == '>' && (at == nlen || n[at] == '.'));
      if (skip) add(s, i + 1);
    }
  };
  add(set, 0);
  close(set, 0);
  for (uint32_t at = 0; at < nlen; ++at) {
    for (uint64_t& w : next) w = 0;
    const uint32_t ch = n[at];
    bool any = false;
    for (uint32_t i = 0; i < plen; ++i) {
      if (!has(set, i)) continue;
      const uint32_t c = p[i];
      if (c == '*') add(next, i), any = true;
      else if (c == '<') {
        if (!(ch == '.' && at == last_dot)) add(next, i), any = true;
      } else if (c == '?') add(next, i + 1), any = true;
      else if (c == '>') {
        if (ch != '.') add(next, i + 1), any = true;
      } else if (c == '"') {
        if (ch == '.') add(next, i + 1), any = true;
      } else if (fold(c) == fold(ch)) {
        add(next, i + 1), any = true;
      }
    }
    if (!any) return false;
    close(next, at + 1);
    for (uint32_t w = 0; w < kWords; ++w) set[w] = next[w];
  }
  return has(set, plen);
}

// The names under a watched folder, as they were: sorted by the hash of the name, so that two can be compared in one pass.
struct RedirectedDrive::Snapshot {
  struct Item {
    uint64_t hash = 0, size = 0, modified = 0;
    uint32_t name_offset = 0;
    uint16_t name_length = 0;
    uint8_t directory = 0, read_only = 0;
  };
  explicit Snapshot(allocators::IAllocator& allocator) : items(allocator), names(allocator) {}
  StringView name(const Item& item) const { return StringView(names.view().subview(item.name_offset, item.name_length)); }
  static bool before(const Snapshot& s, const Item& a, const Item& b) {
    if (a.hash != b.hash) return a.hash < b.hash;
    return s.name(a) < s.name(b);
  }
  void sort() {
    // Heap sort: in place, no allocation, O(n log n) for the few thousand names a snapshot holds.
    ArrayView<Item> v = items.view();
    const uint64_t count = v.size();
    auto sift = [&](uint64_t root, uint64_t end) {
      for (;;) {
        uint64_t child = 2 * root + 1;
        if (child >= end) return;
        if (child + 1 < end && before(*this, v[child], v[child + 1])) ++child;
        if (!before(*this, v[root], v[child])) return;
        const Item t = v[root];
        v[root] = v[child];
        v[child] = t;
        root = child;
      }
    };
    for (uint64_t i = count / 2; i-- > 0;) sift(i, count);
    for (uint64_t end = count; end > 1; --end) {
      const Item t = v[0];
      v[0] = v[end - 1];
      v[end - 1] = t;
      sift(0, end - 1);
    }
  }
  void clear() {
    items.clear();
    names.clear();
  }
  List<Item> items;
  ByteBuffer names;
};

// A handle's watch: the changes the file system reports under its folder, kept until a request takes them. file_changed() runs on the thread
// that made the change, under the watch list's lock: it only records, under its own lock, which deliver() takes too.
struct RedirectedDrive::Recorder final : filesystem::IChangeListener {
  struct Event {
    uint32_t offset = 0;
    uint16_t length = 0;
    uint8_t action = 0;
  };
  explicit Recorder(allocators::IAllocator& allocator) : directory(allocator), events(allocator), names(allocator) {}
  void file_changed(filesystem::ChangeAction action, StringView path, bool is_directory) override {
    kernel::ScopedMutex guard(mutex);
    if (overflow) return;
    const uint32_t a = static_cast<uint32_t>(action);
    const uint32_t wanted = action == filesystem::ChangeAction::Modified ? kNotifyModified : is_directory ? kNotifyDirName : kNotifyFileName;
    if (!(filter & wanted)) return;
    const uint64_t mark = names.size();
    bool nested = false;
    const bool below = relative_below(directory.view(), path, &names, &nested);
    if (!below || (nested && !tree)) {
      names.truncate(mark);
      return;
    }
    if (events.count() >= kMaxWatchEvents || names.size() > kMaxNotifyBytes || names.size() - mark > 0xFFFF) {
      overflow = true;   // (more than one answer can hold: the server lists the folder again)
      names.truncate(mark);
      return;
    }
    Event e;
    e.offset = static_cast<uint32_t>(mark);
    e.length = static_cast<uint16_t>(names.size() - mark);
    e.action = static_cast<uint8_t>(a);
    if (!events.push_back(e)) [[unlikely]] {
      overflow = true;
      names.truncate(mark);
    }
  }
  String directory;            // the watched folder, as watch_path() spells it
  uint32_t filter = 0;
  bool tree = false;
  uint64_t id = 0;             // IFileSystem::add_watch's
  kernel::Mutex mutex;         // events, names, overflow, filter
  List<Event> events;
  ByteBuffer names;
  bool overflow = false;
};

// The names of a folder that an 8.3 name could be the same as (at most 12 characters), without regard to case: what a short name may not
// be (IShortNameFolder). Read once, when first asked.
class RedirectedDrive::FolderNames final : public IShortNameFolder {
 public:
  FolderNames(allocators::IAllocator& allocator, filesystem::IFileSystem& files) : allocator_(allocator), files_(files), folder_(allocator), names_(allocator) {}
  [[nodiscard]] bool reset(StringView folder) {
    read_ = false;
    names_.clear();
    return folder_.assign(folder);
  }
  StringView folder() const { return folder_.view(); }
  bool has_name(StringView name) override {
    if (!read_) {
      read_ = true;
      UniquePointer<filesystem::IDirectory> listing;
      if (files_.open_directory(fs_path(folder_.view()), &listing) == Status::Ok) {
        DirectoryEntry e;
        while (listing->next(&e) == Status::Ok)
          if (e.name.size() <= 12) (void)names_.put(folded(e.name.view()), 1);   // (no room: the name is not avoided, a later stat finds it)
      }
    }
    if (names_.contains(folded(name))) return true;
    // (one made after the folder was read)
    String path(allocator_);
    DirectoryEntry e;
    return path.assign(folder_.view()) && path.push_back('/') && path.append(name) && files_.stat(path.view(), &e) == Status::Ok;
  }

 private:
  static uint64_t folded(StringView name) {
    uint64_t h = 1469598103934665603ull;
    for (char c : name) h = (h ^ fold(static_cast<uint8_t>(c))) * 1099511628211ull;
    return h;
  }
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  String folder_;
  Dictionary<uint64_t, uint8_t> names_;
  bool read_ = false;
};

struct RedirectedDrive::Handle {
  explicit Handle(allocators::IAllocator& allocator, filesystem::IFileSystem& files)
      : path(allocator), pattern(allocator), notifies(allocator), folder_names(allocator, files) {}
  uint32_t id = 0;
  String path;                 // in the file system
  bool directory = false, root = false;
  UniquePointer<filesystem::IFile> file;
  bool writable = false;       // `file` was opened for writing
  uint32_t access = 0, share = 0, options = 0;
  bool delete_on_close = false, delete_pending = false;
  // Query directory: the listing and where it is.
  UniquePointer<filesystem::IDirectory> listing;
  String pattern;
  uint8_t dots = 0;            // how many of "." and ".." were looked at
  bool returned_any = false;
  // Notify change directory: the requests waiting, what they watch, and the folder as it was.
  List<uint32_t> notifies;
  uint32_t notify_filter = 0;
  bool watch_tree = false;
  UniquePointer<Snapshot> baseline;
  bool baseline_tree = false;
  uint32_t baseline_filter = 0;
  UniquePointer<Recorder> recorder;   // the file system's watch (no baseline then)
  // Query directory: the folder's names, for the short names.
  FolderNames folder_names;
};

struct RedirectedDrive::PendingLock {
  explicit PendingLock(allocators::IAllocator& allocator) : locks(allocator) {}
  uint32_t file = 0, completion_id = 0, operation = 0;
  ByteBuffer locks;
};

RedirectedDrive::RedirectedDrive(allocators::IAllocator& allocator, filesystem::IFileSystem& files, StringView root, StringView label, uint32_t device_id,
                                 IIoCompletions& completions)
    : allocator_(allocator), files_(files), root_(allocator), label_(allocator), root_in_(root), label_in_(label), device_id_(device_id),
      completions_(completions), handles_(allocator), locks_(allocator), pending_locks_(allocator), short_names_(allocator) {}

RedirectedDrive::~RedirectedDrive() { close_all(); }

bool RedirectedDrive::initialize() {
  StringView root = root_in_;
  while (root.size() > 1 && root.ends_with('/')) root = root.without_suffix(1);
  if (!root_.assign(root.equals("/") ? StringView() : root) || !label_.assign(label_in_)) [[unlikely]] return false;
  serial_ = static_cast<uint32_t>(hash_name(root) ^ (hash_name(root) >> 32));
  return true;
}

void RedirectedDrive::close_all() {
  for (const UniquePointer<Handle>& h : handles_) unwatch(*h);
  handles_.clear();
  locks_.clear();
  pending_locks_.clear();
}

bool RedirectedDrive::watching() const {
  for (const UniquePointer<Handle>& h : handles_)
    if (h->notifies.count()) return true;
  return false;
}

uint32_t RedirectedDrive::notify_poll_ms() const {
  uint32_t ms = kNotifyPollMs;
  for (const UniquePointer<Handle>& h : handles_)
    if (h->notifies.count() && h->recorder) ms = kWatchPollMs;
  return ms;
}

RedirectedDrive::Handle* RedirectedDrive::find(uint32_t id) {
  for (UniquePointer<Handle>& h : handles_)
    if (h->id == id) return h.get();
  return nullptr;
}

bool RedirectedDrive::reply_status(const DeviceIoRequest& request, uint32_t status, uint32_t padding) {
  const uint8_t zeros[8] = {};
  return reply(request, status, ConstByteView(zeros, padding));
}

uint32_t RedirectedDrive::resolve(StringView windows, String* path, DirectoryEntry* entry, bool* exists) {
  // Each component is looked for as it is, then without regard to case in its folder.
  *exists = false;
  path->clear();
  if (!path->append(root_.view())) [[unlikely]] return ntstatus::kNoMemory;
  StringView rest = windows;
  bool at_root = true;
  while (!rest.empty()) {
    const uint64_t slash = rest.find('\\');
    const StringView component = slash == StringView::npos ? rest : rest.first(slash);
    rest = slash == StringView::npos ? StringView() : rest.substr(slash + 1);
    if (component.empty()) continue;   // (the leading one, doubled ones)
    if (!name_valid(component)) return ntstatus::kObjectNameInvalid;
    const bool last = [&] {
      StringView r = rest;
      while (r.starts_with('\\')) r = r.substr(1);
      return r.empty();
    }();
    const uint64_t parent_length = path->size();
    if (!path->push_back('/') || !path->append(component)) [[unlikely]] return ntstatus::kNoMemory;
    DirectoryEntry found;
    Status s = files_.stat(path->view(), &found);
    String parent(allocator_);
    if (s == Status::NotFound) {
      // Without regard to case: the folder's names, the first one that is the same but for case.
      UniquePointer<filesystem::IDirectory> folder;
      if (!parent.assign(path->view().first(parent_length))) [[unlikely]] return ntstatus::kNoMemory;
      if (files_.open_directory(parent.empty() ? StringView("/") : parent.view(), &folder) == Status::Ok) {
        DirectoryEntry e;
        while (folder->next(&e) == Status::Ok)
          if (e.name.view().equals_ignore_case(component)) {
            path->clear();
            if (!path->append(parent.view()) || !path->push_back('/') || !path->append(e.name.view())) [[unlikely]] return ntstatus::kNoMemory;
            s = files_.stat(path->view(), &found);
            break;
          }
      }
    }
    if (s == Status::NotFound && component.find('~') != StringView::npos && is_short_name(component)) {
      // A short name: the long name it was given for, giving the folder's names theirs first if this one is not known yet (a program that
      // kept a short name from an earlier listing of this session, or that made one up the way Windows makes them).
      String long_name(allocator_);
      bool known = short_names_.long_name(parent.view(), component, &long_name);
      if (!known) {
        UniquePointer<filesystem::IDirectory> folder;
        FolderNames names(allocator_, files_);
        if (!names.reset(parent.view())) [[unlikely]] return ntstatus::kNoMemory;
        if (files_.open_directory(fs_path(parent.view()), &folder) == Status::Ok) {
          DirectoryEntry e;
          FixedString<16> ignored;
          for (uint32_t n = 0; n < kMaxSnapshot && folder->next(&e) == Status::Ok; ++n)
            if (!short_name_of(parent.view(), e.name.view(), names, &ignored)) [[unlikely]] return ntstatus::kNoMemory;
        }
        known = short_names_.long_name(parent.view(), component, &long_name);
      }
      if (known) {
        path->clear();
        if (!path->append(parent.view()) || !path->push_back('/') || !path->append(long_name.view())) [[unlikely]] return ntstatus::kNoMemory;
        s = files_.stat(path->view(), &found);
      }
    }
    if (s == Status::NotFound) {
      if (!last) return ntstatus::kObjectPathNotFound;
      return ntstatus::kSuccess;   // (not there: *exists stays false, the path has the name as it was given)
    }
    if (s != Status::Ok) return nt_status(s);
    if (!last && found.type != NodeType::Directory) return ntstatus::kObjectPathNotFound;
    *entry = found;
    at_root = false;
  }
  if (at_root) {
    const Status s = files_.stat(root_.empty() ? StringView("/") : root_.view(), entry);
    if (s != Status::Ok) return nt_status(s);
  }
  *exists = true;
  return ntstatus::kSuccess;
}

bool RedirectedDrive::handle(const DeviceIoRequest& request) {
  if (request.major == irp::kCreate) return create(request);
  Handle* handle = find(request.file_id);
  if (!handle) {
    const uint32_t padding = request.major == irp::kRead || request.major == irp::kQueryInformation || request.major == irp::kSetInformation ||
                                     request.major == irp::kQueryVolumeInformation || request.major == irp::kSetVolumeInformation ||
                                     request.major == irp::kDeviceControl
                                 ? 4
                                 : 5;
    // (a volume query may come on any handle, but always on one that is open)
    return reply_status(request, ntstatus::kInvalidHandle, padding);
  }
  switch (request.major) {
    case irp::kClose: return close(request, *handle);
    case irp::kRead: return read(request, *handle);
    case irp::kWrite: return write(request, *handle);
    case irp::kFlushBuffers: {
      const Status s = handle->file ? handle->file->flush() : files_.flush();
      return reply_status(request, nt_status(s), 5);
    }
    case irp::kDeviceControl: return device_control(request, *handle);
    case irp::kQueryVolumeInformation: return query_volume(request);
    case irp::kSetVolumeInformation: {
      ByteReader r(request.body);
      const uint32_t klass = r.le32();
      if (!r.ok()) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 4);
      // The label belongs to the volume of this computer, which the remote computer may not rename (no file system here can either).
      return reply_status(request, klass == kFsLabel ? ntstatus::kNotSupported : ntstatus::kInvalidInfoClass, 4);
    }
    case irp::kQueryInformation: return query_information(request, *handle);
    case irp::kSetInformation: return set_information(request, *handle);
    case irp::kDirectoryControl:
      if (request.minor == irp::kMinorQueryDirectory) return query_directory(request, *handle);
      if (request.minor == irp::kMinorNotifyChangeDirectory) return notify_change(request, *handle);
      return reply_status(request, ntstatus::kInvalidDeviceRequest, 5);
    case irp::kLockControl: return lock_control(request, *handle);
    default: return reply_status(request, ntstatus::kNotSupported, 5);
  }
}

bool RedirectedDrive::create(const DeviceIoRequest& request) {
  // DR_CREATE_REQ (2.2.1.4.1): DesiredAccess, AllocationSize, FileAttributes, SharedAccess, CreateDisposition, CreateOptions, PathLength, Path.
  ByteReader r(request.body);
  uint32_t access = r.le32();
  const uint64_t allocation = r.le64();
  const uint32_t attributes = r.le32();
  const uint32_t share = r.le32();
  const uint32_t disposition = r.le32();
  const uint32_t options = r.le32();
  const uint32_t path_length = r.le32();
  const ConstByteView path_bytes = r.take(path_length);
  if (!r.ok() || (path_length & 1)) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 5);
  (void)allocation;   // (a size to reserve: the file systems here allocate as they are written)
  ConstByteView units = path_bytes;
  while (units.size() >= 2 && units[units.size() - 2] == 0 && units[units.size() - 1] == 0) units = units.first(units.size() - 2);
  String windows(allocator_);
  if (!util::append_utf8_from_utf16le(&windows, units)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  const bool want_directory = options & kDirectoryFile;
  if (disposition > kOverwriteIf || (want_directory && (options & kNonDirectoryFile)) ||
      (want_directory && disposition != kCreateNew && disposition != kOpen && disposition != kOpenIf) ||
      ((options & kDeleteOnClose) && !(expand_access(access) & kDelete) && !(access & kMaximumAllowed))) [[unlikely]]
    return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (options & kOpenByFileId) return reply_status(request, ntstatus::kNotSupported, 5);   // (no file system here opens by an index)
  if (handles_.count() >= kMaxHandles) [[unlikely]] return reply_status(request, ntstatus::kTooManyOpenedFiles, 5);

  UniquePointer<Handle> handle = UniquePointer<Handle>::make(allocator_, allocator_, files_);
  if (!handle) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  DirectoryEntry entry;
  bool exists = false;
  uint32_t status = resolve(windows.view(), &handle->path, &entry, &exists);
  if (status != ntstatus::kSuccess) return reply_status(request, status, 5);
  handle->root = handle->path.size() == root_.size();
  const filesystem::FileSystemInfo volume = files_.info_at(root_.empty() ? StringView("/") : root_.view());

  // What the handle may do: what was asked (MAXIMUM_ALLOWED: all that the file allows).
  const bool read_only_target = exists && entry.read_only && entry.type != NodeType::Directory;
  if (access & kMaximumAllowed) {
    access |= kFileAllAccess;
    if (read_only_target || volume.read_only) access &= ~(kWriteData | kAppendData | kWriteEa | kWriteAttributes | kDelete);
  }
  access = expand_access(access & ~kMaximumAllowed);
  const bool wants_write = access & (kWriteData | kAppendData);
  const bool truncates = disposition == kSupersede || disposition == kOverwrite || disposition == kOverwriteIf;
  // (a read-only volume opens for reading only; creating there fails the same way)
  if (volume.read_only && (wants_write || (access & (kWriteEa | kWriteAttributes | kDelete)) || truncates || (!exists && disposition != kOpen)))
    return reply_status(request, ntstatus::kMediaWriteProtected, 5);

  // Hidden and system for a new (or overwritten) file: only where the volume keeps them.
  const uint32_t kept = files_.info_at(fs_path(handle->path.view())).windows_attributes & kAttrKept;
  const uint32_t asked = attributes & (kAttrHidden | kAttrSystem);
  const bool replaces = !exists || (entry.type != NodeType::Directory && truncates);
  if (replaces && disposition != kOpen && (asked & ~kept)) return reply_status(request, ntstatus::kNotSupported, 5);
  uint8_t information = kOpened;
  if (exists) {
    const bool is_directory = entry.type == NodeType::Directory;
    if (disposition == kCreateNew) return reply_status(request, ntstatus::kObjectNameCollision, 5);
    if (is_directory && (options & kNonDirectoryFile)) return reply_status(request, ntstatus::kFileIsADirectory, 5);
    if (!is_directory && want_directory) return reply_status(request, ntstatus::kNotADirectory, 5);
    if (is_directory && truncates) return reply_status(request, ntstatus::kFileIsADirectory, 5);
    if (read_only_target && (wants_write || truncates)) return reply_status(request, ntstatus::kAccessDenied, 5);
    // (overwriting a hidden or system file must ask for those attributes again, as NTFS wants)
    const uint32_t has = attributes_of(entry) & (kAttrHidden | kAttrSystem);
    if (!is_directory && truncates && (has & ~asked)) return reply_status(request, ntstatus::kAccessDenied, 5);
    if (read_only_target && (options & kDeleteOnClose)) return reply_status(request, ntstatus::kCannotDelete, 5);
    if (handle->root && (options & kDeleteOnClose)) return reply_status(request, ntstatus::kCannotDelete, 5);
    // The sharing modes of the handles open to it already, and theirs against this one's.
    for (const UniquePointer<Handle>& other : handles_) {
      if (!other->path.view().equals(handle->path.view())) continue;
      if (other->delete_pending) return reply_status(request, ntstatus::kDeletePending, 5);
      const bool conflict = ((access & (kReadData | kExecute)) && !(other->share & kShareRead)) ||
                            ((access & (kWriteData | kAppendData)) && !(other->share & kShareWrite)) || ((access & kDelete) && !(other->share & kShareDelete)) ||
                            ((other->access & (kReadData | kExecute)) && !(share & kShareRead)) ||
                            ((other->access & (kWriteData | kAppendData)) && !(share & kShareWrite)) ||
                            ((other->access & kDelete) && !(share & kShareDelete));
      if (conflict) return reply_status(request, ntstatus::kSharingViolation, 5);
    }
    handle->directory = is_directory;
    if (!is_directory && ((access & kDataAccess) || truncates)) {
      const bool writable = wants_write || truncates;
      const Status s = files_.open_file(handle->path.view(), writable ? filesystem::OpenMode::ReadWrite : filesystem::OpenMode::Read, &handle->file);
      if (s != Status::Ok) return reply_status(request, nt_status(s), 5);
      handle->writable = writable;
      if (truncates) {
        const Status t = handle->file->resize(0);
        if (t != Status::Ok) return reply_status(request, nt_status(t), 5);
        information = disposition == kSupersede ? kSuperseded : kOverwritten;
        filesystem::MetadataChange change;
        if (attributes & kAttrReadOnly) change.set_read_only = change.read_only = true;
        if (kept) change.set_windows_attributes = true, change.windows_attributes = (asked | kAttrArchive) & kept;
        if (change.set_read_only || change.set_windows_attributes) {
          const Status m = files_.set_metadata(handle->path.view(), change);   // (the handle keeps the access it was opened with)
          if (m != Status::Ok) return reply_status(request, nt_status(m), 5);
        }
      }
    }
  } else {
    if (disposition == kOpen || disposition == kOverwrite) return reply_status(request, ntstatus::kObjectNameNotFound, 5);
    if (want_directory) {
      const Status s = files_.create_directory(handle->path.view());
      if (s != Status::Ok) return reply_status(request, nt_status(s), 5);
      handle->directory = true;
    } else {
      const Status s = files_.open_file(handle->path.view(), filesystem::OpenMode::CreateTruncate, &handle->file);
      if (s != Status::Ok) return reply_status(request, nt_status(s), 5);
      handle->writable = true;
    }
    filesystem::MetadataChange change;
    if (attributes & kAttrReadOnly) change.set_read_only = change.read_only = true;
    if (asked) change.set_windows_attributes = true, change.windows_attributes = (asked | (want_directory ? 0 : kAttrArchive)) & kept;
    if (change.set_read_only || change.set_windows_attributes) {
      const Status m = files_.set_metadata(handle->path.view(), change);
      if (m != Status::Ok) {
        (void)files_.remove(handle->path.view());   // (not made as asked: not made)
        return reply_status(request, nt_status(m), 5);
      }
    }
    information = kCreated;
  }
  handle->access = access;
  handle->share = share;
  handle->options = options;
  handle->delete_on_close = options & kDeleteOnClose;
  // A file id not in use (never 0).
  for (;;) {
    if (next_id_ == 0) next_id_ = 1;
    if (!find(next_id_)) break;
    ++next_id_;
  }
  handle->id = next_id_++;
  const uint32_t id = handle->id;
  if (!handles_.push_back(util::move(handle))) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  // DR_CREATE_RSP (2.2.1.5.1): FileId, Information.
  uint8_t body[5] = {static_cast<uint8_t>(id), static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id >> 16), static_cast<uint8_t>(id >> 24), information};
  return reply(request, ntstatus::kSuccess, ConstByteView(body, sizeof body));
}

void RedirectedDrive::release(Handle& handle) {
  handle.file = UniquePointer<filesystem::IFile>();
  handle.listing = UniquePointer<filesystem::IDirectory>();
}

bool RedirectedDrive::forget(uint32_t id) {
  Handle* handle = find(id);
  if (!handle) return true;
  bool ok = true;
  // Its change notifications end, its waiting locks are cancelled, its locks go.
  for (uint32_t completion : handle->notifies) {
    DeviceIoRequest r;
    r.completion_id = completion;
    ok = reply_status(r, ntstatus::kNotifyCleanup, 5) && ok;
  }
  for (uint64_t i = 0; i < pending_locks_.count();) {
    if (pending_locks_[i]->file == id) {
      DeviceIoRequest r;
      r.completion_id = pending_locks_[i]->completion_id;
      ok = reply_status(r, ntstatus::kCancelled, 5) && ok;
      (void)pending_locks_.remove_at(i);
    } else {
      ++i;
    }
  }
  for (uint64_t i = 0; i < locks_.count();) {
    if (locks_[i].file == id) (void)locks_.remove_at(i);
    else ++i;
  }
  if (handle->delete_on_close) handle->delete_pending = true;
  unwatch(*handle);
  release(*handle);
  // The file goes with the last handle to it when its deletion is pending.
  bool pending = false, others = false;
  for (const UniquePointer<Handle>& h : handles_) {
    if (!h->path.view().equals(handle->path.view())) continue;
    pending |= h->delete_pending;
    others |= h.get() != handle;
  }
  String path(allocator_);
  const bool remove = pending && !others && path.assign(handle->path.view());
  for (uint64_t i = 0; i < handles_.count(); ++i)
    if (handles_[i]->id == id) {
      (void)handles_.remove_at(i);
      break;
    }
  if (remove) (void)files_.remove(path.view());   // (a failure here is not the close's: the close itself has happened)
  return retry_pending_locks() && ok;
}

bool RedirectedDrive::close(const DeviceIoRequest& request, Handle& handle) {
  // DR_CLOSE_RSP (2.2.1.5.2): five bytes of padding.
  const uint32_t id = handle.id;
  if (!forget(id)) return false;
  return reply_status(request, ntstatus::kSuccess, 5);
}

bool RedirectedDrive::locked_out(uint32_t file, uint64_t offset, uint64_t length, bool writing) const {
  if (length == 0) return false;
  const uint64_t end = offset + length < offset ? UINT64_MAX : offset + length;
  for (const Lock& l : locks_) {
    if (l.length == 0) continue;
    const uint64_t lend = l.offset + l.length < l.offset ? UINT64_MAX : l.offset + l.length;
    if (end <= l.offset || lend <= offset) continue;
    // An exclusive lock keeps other handles out; a shared one keeps every handle from writing.
    if (l.exclusive ? l.file != file : writing) return true;
  }
  return false;
}

bool RedirectedDrive::read(const DeviceIoRequest& request, Handle& handle) {
  // DR_READ_REQ (2.2.1.4.3): Length, Offset, Padding. DR_READ_RSP: Length, ReadData.
  ByteReader r(request.body);
  uint32_t length = r.le32();
  const uint64_t offset = r.le64();
  if (!r.ok()) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 4);
  if (handle.directory) return reply_status(request, ntstatus::kInvalidDeviceRequest, 4);
  if (!(handle.access & (kReadData | kExecute)) || !handle.file) return reply_status(request, ntstatus::kAccessDenied, 4);
  if (length > kMaxTransfer) length = kMaxTransfer;
  if (locked_out(handle.id, offset, length, false)) return reply_status(request, ntstatus::kFileLockConflict, 4);
  if (length && offset >= handle.file->size()) return reply_status(request, ntstatus::kEndOfFile, 4);
  ByteBuffer out(allocator_);
  if (!out.put32(0) || !out.append_unwritten(length)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 4);
  uint64_t got = 0;
  const Status s = handle.file->read(offset, out.writable_view().subview(4, length), &got);
  if (s != Status::Ok) return reply_status(request, nt_status(s), 4);
  out.truncate(4 + got);
  (void)out.patch32(0, static_cast<uint32_t>(got));
  return reply(request, ntstatus::kSuccess, out.view());
}

bool RedirectedDrive::write(const DeviceIoRequest& request, Handle& handle) {
  // DR_WRITE_REQ (2.2.1.4.4): Length, Offset, Padding (20), WriteData. DR_WRITE_RSP: Length, Padding (1).
  ByteReader r(request.body);
  const uint32_t length = r.le32();
  uint64_t offset = r.le64();
  r.skip(20);
  const ConstByteView data = r.take(length);
  auto answer = [&](uint32_t status, uint32_t written) {
    const uint8_t body[5] = {static_cast<uint8_t>(written), static_cast<uint8_t>(written >> 8), static_cast<uint8_t>(written >> 16), static_cast<uint8_t>(written >> 24), 0};
    return reply(request, status, ConstByteView(body, sizeof body));
  };
  if (!r.ok() || length > kMaxTransfer) [[unlikely]] return answer(ntstatus::kInvalidParameter, 0);
  if (handle.directory) return answer(ntstatus::kInvalidDeviceRequest, 0);
  if (!(handle.access & (kWriteData | kAppendData)) || !handle.file || !handle.writable) return answer(ntstatus::kAccessDenied, 0);
  // An append-only handle, and FILE_WRITE_TO_END_OF_FILE, write at the end; there is no file position to use (FILE_USE_FILE_POINTER_POSITION
  // is only for handles opened for synchronous I/O, which the server's redirector does not open).
  if (!(handle.access & kWriteData) || offset == kWriteToEnd) offset = handle.file->size();
  else if (offset == kUseFilePointer) return answer(ntstatus::kInvalidParameter, 0);
  if (locked_out(handle.id, offset, length, true)) return answer(ntstatus::kFileLockConflict, 0);
  uint64_t written = 0;
  const Status s = handle.file->write(offset, data, &written);
  return answer(nt_status(s), static_cast<uint32_t>(written));
}

bool RedirectedDrive::device_control(const DeviceIoRequest& request, Handle& handle) {
  // DR_CONTROL_REQ (2.2.1.4.5): OutputBufferLength, InputBufferLength, IoControlCode, Padding (20), InputBuffer.
  // DR_CONTROL_RSP: OutputBufferLength, OutputBuffer.
  ByteReader r(request.body);
  const uint32_t output_length = r.le32();
  const uint32_t input_length = r.le32();
  const uint32_t code = r.le32();
  r.skip(20);
  const ConstByteView input = r.take(input_length);
  if (!r.ok()) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 4);
  ByteBuffer out(allocator_);
  if (!out.put32(0)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 4);
  uint32_t status = ntstatus::kSuccess;
  switch (code) {
    case kFsctlIsVolumeMounted: break;   // (it is)
    case kFsctlGetCompression:           // COMPRESSION_FORMAT_NONE: nothing here compresses
      if (output_length < 2) status = ntstatus::kBufferTooSmall;
      else if (!out.put16(0)) [[unlikely]] status = ntstatus::kNoMemory;
      break;
    case kFsctlQueryAllocatedRanges: {
      // FILE_ALLOCATED_RANGE_BUFFER in: FileOffset, Length. Out: the allocated ranges within it: the whole file (none is sparse here).
      ByteReader in(input);
      const uint64_t start = in.le64(), length = in.le64();
      if (!in.ok() || static_cast<int64_t>(start) < 0 || static_cast<int64_t>(length) < 0 || start + length < start) {
        status = ntstatus::kInvalidParameter;
        break;
      }
      if (handle.directory) {
        status = ntstatus::kInvalidParameter;
        break;
      }
      const uint64_t size = handle.file ? handle.file->size() : 0;
      DirectoryEntry e;
      const uint64_t file_size = handle.file ? size : (files_.stat(handle.path.view(), &e) == Status::Ok ? e.size : 0);
      const uint64_t end = start + length < file_size ? start + length : file_size;
      if (start < end) {
        if (output_length < 16) status = ntstatus::kBufferTooSmall;
        else if (!put64(&out, start) || !put64(&out, end - start)) [[unlikely]] status = ntstatus::kNoMemory;
      }
      break;
    }
    case kFsctlGetReparsePoint:
    case kFsctlGetObjectId: {
      const bool reparse = code == kFsctlGetReparsePoint;
      ByteBuffer data(allocator_);
      const Status s = files_.get_node_attribute(handle.path.view(), reparse ? filesystem::NodeAttribute::ReparsePoint : filesystem::NodeAttribute::ObjectId, &data);
      if (s == Status::Unsupported) status = reparse ? ntstatus::kNotAReparsePoint : ntstatus::kInvalidDeviceRequest;
      else if (s != Status::Ok) status = nt_status(s);
      else if (data.size() == 0) status = reparse ? ntstatus::kNotAReparsePoint : ntstatus::kObjectNameNotFound;
      else if (output_length < (reparse ? 8u : data.size())) status = ntstatus::kBufferTooSmall;
      else {
        const uint64_t n = data.size() < output_length ? data.size() : output_length;
        if (n < data.size()) status = ntstatus::kBufferOverflow;   // (the header and as much as fits)
        if (!out.append(data.view().first(n))) [[unlikely]] status = ntstatus::kNoMemory;
      }
      break;
    }
    default:
      status = ntstatus::kInvalidDeviceRequest;   // (what a file system without the control answers)
      break;
  }
  if (status != ntstatus::kSuccess && status != ntstatus::kBufferOverflow) out.truncate(4);
  (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
  return reply(request, status, out.view());
}

bool RedirectedDrive::query_volume(const DeviceIoRequest& request) {
  // DR_DRIVE_QUERY_VOLUME_INFORMATION_REQ (2.2.3.3.6): FsInformationClass, Length, Padding (24), QueryVolumeBuffer.
  // DR_DRIVE_QUERY_VOLUME_INFORMATION_RSP: Length, Buffer.
  ByteReader r(request.body);
  const uint32_t klass = r.le32();
  if (!r.ok()) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 4);
  const filesystem::FileSystemInfo info = files_.info_at(root_.empty() ? StringView("/") : root_.view());
  // A volume without a limit (a RAM file system) is reported as what it has free plus what is in use, which is all it can hold now.
  const uint64_t total = info.total_bytes ? info.total_bytes : info.free_bytes;
  const uint64_t total_units = total / kAllocationUnit, free_units = info.free_bytes / kAllocationUnit;
  ByteBuffer out(allocator_);
  bool ok = out.put32(0);
  switch (klass) {
    case kFsVolume: {   // FILE_FS_VOLUME_INFORMATION: VolumeCreationTime, VolumeSerialNumber, VolumeLabelLength, SupportsObjects, Reserved, VolumeLabel
      ByteBuffer label(allocator_);
      ok = ok && util::append_utf16le(&label, label_.view()) && put64(&out, 0) && out.put32(serial_) && out.put32(static_cast<uint32_t>(label.size())) &&
           out.put8(info.node_attributes ? 1 : 0) && out.put8(0) && out.append(label.view());
      break;
    }
    case kFsSize:   // FILE_FS_SIZE_INFORMATION: TotalAllocationUnits, AvailableAllocationUnits, SectorsPerAllocationUnit, BytesPerSector
      ok = ok && put64(&out, total_units) && put64(&out, free_units) && out.put32(kSectorsPerUnit) && out.put32(kBytesPerSector);
      break;
    case kFsFullSize:   // FILE_FS_FULL_SIZE_INFORMATION: and CallerAvailableAllocationUnits before the actual
      ok = ok && put64(&out, total_units) && put64(&out, free_units) && put64(&out, free_units) && out.put32(kSectorsPerUnit) && out.put32(kBytesPerSector);
      break;
    case kFsDevice:   // FILE_FS_DEVICE_INFORMATION: DeviceType, Characteristics
      ok = ok && out.put32(kFileDeviceDisk) && out.put32(info.read_only ? 0x00000004 /* FILE_READ_ONLY_DEVICE */ : 0);
      break;
    case kFsAttribute: {   // FILE_FS_ATTRIBUTE_INFORMATION: FileSystemAttributes, MaximumComponentNameLength, FileSystemNameLength, FileSystemName
      uint32_t flags = kFsCasePreserved | kFsUnicodeOnDisk;
      (void)kFsCaseSensitive;   // (names are found without regard to case, as Windows expects)
      if (info.read_only) flags |= kFsReadOnlyVolume;
      if (info.node_attributes) flags |= kFsReparsePoints | kFsObjectIds;
      ByteBuffer name(allocator_);
      ok = ok && util::append_utf16le(&name, info.type_name.empty() ? StringView("FAT32") : info.type_name.view()) && out.put32(flags) &&
           out.put32(static_cast<uint32_t>(filesystem::kMaxNameLength)) && out.put32(static_cast<uint32_t>(name.size())) && out.append(name.view());
      break;
    }
    default:
      return reply_status(request, ntstatus::kInvalidInfoClass, 4);   // (MS-RDPEFS allows only the five above)
  }
  if (!ok) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 4);
  (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
  return reply(request, ntstatus::kSuccess, out.view());
}

bool RedirectedDrive::query_information(const DeviceIoRequest& request, Handle& handle) {
  // DR_DRIVE_QUERY_INFORMATION_REQ (2.2.3.3.8): FsInformationClass, Length, Padding (24). The response: Length, Buffer.
  ByteReader r(request.body);
  const uint32_t klass = r.le32();
  if (!r.ok()) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 4);
  DirectoryEntry e;
  const Status s = files_.stat(handle.path.empty() ? StringView("/") : handle.path.view(), &e);
  if (s != Status::Ok) return reply_status(request, nt_status(s), 4);
  if (handle.file) e.size = handle.file->size();   // (what is written through the handle, before the file system says so)
  bool pending = false;
  for (const UniquePointer<Handle>& h : handles_)
    if (h->path.view().equals(handle.path.view())) pending |= h->delete_pending;
  ByteBuffer out(allocator_);
  bool ok = out.put32(0);
  const uint64_t written = filetime(e.modified, e.exact_modified);
  switch (klass) {
    case kFileBasic:   // FILE_BASIC_INFORMATION: CreationTime, LastAccessTime, LastWriteTime, ChangeTime, FileAttributes
      ok = ok && put64(&out, filetime(e.created, e.exact_created)) && put64(&out, e.accessed || e.exact_accessed ? filetime(e.accessed, e.exact_accessed) : written) &&
           put64(&out, written) && put64(&out, written) && out.put32(attributes_of(e));
      break;
    case kFileStandard:   // FILE_STANDARD_INFORMATION: AllocationSize, EndOfFile, NumberOfLinks, DeletePending, Directory
      ok = ok && put64(&out, allocation_of(e.size)) && put64(&out, e.size) && out.put32(e.link_count ? e.link_count : 1) && out.put8(pending) &&
           out.put8(e.type == NodeType::Directory);
      break;
    case kFileAttributeTag:   // FILE_ATTRIBUTE_TAG_INFORMATION: FileAttributes, ReparseTag
      ok = ok && out.put32(attributes_of(e)) && out.put32(e.reparse_tag);
      break;
    case kFileAlternateName: {   // FILE_NAME_INFORMATION: FileNameLength, FileName (the short name)
      const uint64_t slash = handle.path.view().rfind('/');
      if (handle.root || slash == StringView::npos) return reply_status(request, ntstatus::kObjectNameNotFound, 4);
      const StringView folder = handle.path.view().first(slash), name = handle.path.view().substr(slash + 1);
      FolderNames names(allocator_, files_);
      FixedString<16> short_name;
      if (!names.reset(folder) || !short_name_of(folder, name, names, &short_name)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 4);
      if (short_name.empty()) return reply_status(request, ntstatus::kObjectNameNotFound, 4);   // (an 8.3 name has no other)
      const uint64_t length_at = out.size();
      ok = ok && out.put32(0);
      const uint64_t before = out.size();
      ok = ok && util::append_utf16le(&out, short_name.view());
      if (ok) (void)out.patch32(length_at, static_cast<uint32_t>(out.size() - before));
      break;
    }
    default:
      return reply_status(request, ntstatus::kInvalidInfoClass, 4);
  }
  if (!ok) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 4);
  (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
  return reply(request, ntstatus::kSuccess, out.view());
}

uint32_t RedirectedDrive::set_basic(Handle& handle, ConstByteView buffer) {
  // FILE_BASIC_INFORMATION: a time of 0 (or -1, -2: stop or resume updating it) leaves it as it is, attributes of 0 too.
  ByteReader r(buffer);
  const uint64_t created = r.le64();
  r.le64();   // LastAccessTime: not kept by any file system here
  const uint64_t written = r.le64();
  r.le64();   // ChangeTime: the same as the write time here
  const uint32_t attributes = r.le32();
  if (!r.ok()) [[unlikely]] return ntstatus::kInfoLengthMismatch;
  if (!(handle.access & kWriteAttributes)) return ntstatus::kAccessDenied;
  if ((attributes & kAttrDirectory) && !handle.directory) return ntstatus::kInvalidParameter;
  // Hidden and system where the volume keeps them; offline, encrypted and the rest nowhere: saying they were set would be a lie.
  if (attributes & ~(kAttrAccepted | kAttrHidden | kAttrSystem)) return ntstatus::kNotSupported;
  const uint32_t kept = files_.info_at(fs_path(handle.path.view())).windows_attributes & kAttrKept;
  if (attributes & (kAttrHidden | kAttrSystem) & ~kept) return ntstatus::kNotSupported;
  filesystem::MetadataChange change;
  auto real_time = [](uint64_t t) { return t != 0 && static_cast<int64_t>(t) > 0; };
  if (real_time(created)) change.set_created = true, change.created = unix_from_filetime(created);
  if (real_time(written)) change.set_modified = true, change.modified = unix_from_filetime(written);
  if (attributes) change.set_read_only = true, change.read_only = attributes & kAttrReadOnly;
  if (attributes && kept) change.set_windows_attributes = true, change.windows_attributes = attributes & kept;
  if (!change.set_created && !change.set_modified && !change.set_read_only) return ntstatus::kSuccess;
  const Status s = files_.set_metadata(handle.path.view(), change);
  return nt_status(s);
}

uint32_t RedirectedDrive::set_disposition(Handle& handle, bool delete_file) {
  if (!delete_file) {
    for (UniquePointer<Handle>& h : handles_)
      if (h->path.view().equals(handle.path.view())) h->delete_pending = false;
    return ntstatus::kSuccess;
  }
  if (!(handle.access & kDelete)) return ntstatus::kAccessDenied;
  if (handle.root) return ntstatus::kCannotDelete;
  DirectoryEntry e;
  const Status s = files_.stat(handle.path.view(), &e);
  if (s != Status::Ok) return nt_status(s);
  if (e.read_only && e.type != NodeType::Directory) return ntstatus::kCannotDelete;
  if (e.type == NodeType::Directory) {
    UniquePointer<filesystem::IDirectory> folder;
    const Status d = files_.open_directory(handle.path.view(), &folder);
    if (d != Status::Ok) return nt_status(d);
    DirectoryEntry child;
    if (folder->next(&child) == Status::Ok) return ntstatus::kDirectoryNotEmpty;
  }
  handle.delete_pending = true;
  return ntstatus::kSuccess;
}

uint32_t RedirectedDrive::reopen(Handle& handle) {
  if (handle.directory || (!(handle.access & kDataAccess) && !handle.writable)) return ntstatus::kSuccess;
  const Status s = files_.open_file(handle.path.view(), handle.writable ? filesystem::OpenMode::ReadWrite : filesystem::OpenMode::Read, &handle.file);
  return nt_status(s);
}

uint32_t RedirectedDrive::rename(Handle& handle, ConstByteView buffer) {
  // FILE_RENAME_INFORMATION (MS-RDPEFS 2.2.3.4.9): ReplaceIfExists, RootDirectory (always 0), FileNameLength, FileName (from the drive's root).
  ByteReader r(buffer);
  const uint8_t replace = r.u8();
  r.u8();
  const uint32_t length = r.le32();
  ConstByteView units = r.take(length);
  if (!r.ok() || (length & 1)) [[unlikely]] return ntstatus::kInvalidParameter;
  if (!(handle.access & kDelete)) return ntstatus::kAccessDenied;
  if (handle.root) return ntstatus::kAccessDenied;
  while (units.size() >= 2 && units[units.size() - 2] == 0 && units[units.size() - 1] == 0) units = units.first(units.size() - 2);
  String windows(allocator_), target(allocator_);
  if (!util::append_utf8_from_utf16le(&windows, units)) [[unlikely]] return ntstatus::kNoMemory;
  DirectoryEntry existing;
  bool exists = false;
  const uint32_t status = resolve(windows.view(), &target, &existing, &exists);
  if (status != ntstatus::kSuccess) return status;
  if (target.size() == root_.size()) return ntstatus::kObjectNameInvalid;
  const StringView from = handle.path.view();
  // The same file under another case (a file system that ignores case finds the new name as the old file): renamed through a name of its own.
  const bool same_file = exists && target.view().equals_ignore_case(from);
  if (same_file && target.view().equals(from)) {
    // The name as given may differ in case from what the lookup found.
    const uint64_t slash = windows.view().rfind('\\');
    const StringView wanted = slash == StringView::npos ? windows.view() : windows.view().substr(slash + 1);
    const uint64_t at = from.rfind('/');
    if (from.substr(at + 1).equals(wanted)) return ntstatus::kSuccess;
    if (!target.assign(from.first(at + 1)) || !target.append(wanted)) [[unlikely]] return ntstatus::kNoMemory;
    exists = !target.view().equals(from) && files_.stat(target.view(), &existing) == Status::Ok && !existing.name.view().equals(from.substr(at + 1));
  } else if (exists && !same_file) {
    if (!replace) return ntstatus::kObjectNameCollision;
    if (existing.type == NodeType::Directory) return ntstatus::kAccessDenied;
    for (const UniquePointer<Handle>& h : handles_)
      if (h->path.view().equals(target.view())) return ntstatus::kAccessDenied;   // (open: it cannot be replaced)
  }
  // A folder with handles open inside it cannot move (as on Windows).
  if (handle.directory)
    for (const UniquePointer<Handle>& h : handles_)
      if (h->path.size() > from.size() && h->path.view().starts_with(from) && h->path[from.size()] == '/') return ntstatus::kAccessDenied;
  String source(allocator_);
  if (!source.assign(from)) [[unlikely]] return ntstatus::kNoMemory;
  // The handles to the file let go of it while it moves, and open it again under the new name.
  for (UniquePointer<Handle>& h : handles_)
    if (h->path.view().equals(source.view())) release(*h);
  Status s = Status::Ok;
  if (exists && !same_file) s = files_.remove(target.view());
  if (s == Status::Ok) {
    if (same_file) {
      String step(allocator_);
      if (!step.assign(source.view()) || !step.append(".~rename")) [[unlikely]] s = Status::OutOfMemory;
      else if ((s = files_.rename(source.view(), step.view())) == Status::Ok && (s = files_.rename(step.view(), target.view())) != Status::Ok)
        (void)files_.rename(step.view(), source.view());
    } else {
      s = files_.rename(source.view(), target.view());
    }
  }
  uint32_t result = nt_status(s);
  for (UniquePointer<Handle>& h : handles_) {
    if (!h->path.view().equals(source.view())) continue;
    if (s == Status::Ok && !h->path.assign(target.view())) [[unlikely]] result = ntstatus::kNoMemory;
    const uint32_t again = reopen(*h);
    if (result == ntstatus::kSuccess && again != ntstatus::kSuccess) result = again;
  }
  return result;
}

bool RedirectedDrive::set_information(const DeviceIoRequest& request, Handle& handle) {
  // DR_DRIVE_SET_INFORMATION_REQ (2.2.3.3.9): FsInformationClass, Length, Padding (24), SetBuffer. The response: Length.
  ByteReader r(request.body);
  const uint32_t klass = r.le32();
  const uint32_t length = r.le32();
  r.skip(24);
  const ConstByteView buffer = r.take(length);
  if (!r.ok()) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 4);
  uint32_t status = ntstatus::kSuccess;
  switch (klass) {
    case kFileBasic: status = set_basic(handle, buffer); break;
    case kFileEndOfFile:
    case kFileAllocation: {
      ByteReader v(buffer);
      const uint64_t size = v.le64();
      if (!v.ok()) [[unlikely]] {
        status = ntstatus::kInfoLengthMismatch;
        break;
      }
      if (handle.directory) {
        status = ntstatus::kInvalidParameter;
        break;
      }
      if (!(handle.access & kWriteData) || !handle.file || !handle.writable) {
        status = ntstatus::kAccessDenied;
        break;
      }
      if (static_cast<int64_t>(size) < 0) {
        status = ntstatus::kInvalidParameter;
        break;
      }
      // The allocation only cuts a file that is longer (reserving more is the file system's business); the end of file sets the length.
      if (klass == kFileEndOfFile || size < handle.file->size()) status = nt_status(handle.file->resize(size));
      break;
    }
    case kFileDisposition: {
      // FILE_DISPOSITION_INFORMATION: DeletePending; MS-RDPEFS 2.2.3.3.9: a Length of 0 means it is set.
      const bool delete_file = buffer.empty() ? true : buffer[0] != 0;
      status = set_disposition(handle, delete_file);
      break;
    }
    case kFileRename: status = rename(handle, buffer); break;
    default: status = ntstatus::kInvalidInfoClass; break;   // (MS-RDPEFS allows only these five)
  }
  const uint32_t reported = status == ntstatus::kSuccess ? length : 0;
  const uint8_t body[4] = {static_cast<uint8_t>(reported), static_cast<uint8_t>(reported >> 8), static_cast<uint8_t>(reported >> 16), static_cast<uint8_t>(reported >> 24)};
  return reply(request, status, ConstByteView(body, sizeof body));
}

bool RedirectedDrive::query_directory(const DeviceIoRequest& request, Handle& handle) {
  // DR_DRIVE_QUERY_DIRECTORY_REQ (2.2.3.3.10): FsInformationClass, InitialQuery, PathLength, Padding (23), Path (the folder and the pattern).
  // DR_DRIVE_QUERY_DIRECTORY_RSP: Length, Buffer (one entry), and Padding (1) when there is none.
  ByteReader r(request.body);
  const uint32_t klass = r.le32();
  const uint8_t initial = r.u8();
  const uint32_t path_length = r.le32();
  r.skip(23);
  ConstByteView units = r.take(path_length);
  if (!r.ok() || (path_length & 1)) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (klass != kFileDirectory && klass != kFileFullDirectory && klass != kFileBothDirectory && klass != kFileNames)
    return reply_status(request, ntstatus::kInvalidInfoClass, 5);
  if (!handle.directory) return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (initial || !handle.listing) {
    while (units.size() >= 2 && units[units.size() - 2] == 0 && units[units.size() - 1] == 0) units = units.first(units.size() - 2);
    String path(allocator_);
    if (!util::append_utf8_from_utf16le(&path, units)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
    const uint64_t slash = path.view().rfind('\\');
    const StringView pattern = slash == StringView::npos ? path.view() : path.view().substr(slash + 1);
    // (a first query names the pattern; a later one without a listing - the first was never made - lists everything)
    const StringView use = initial && !pattern.empty() ? pattern : StringView("*");
    if (!handle.pattern.assign(use)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
    handle.listing = UniquePointer<filesystem::IDirectory>();
    const Status s = files_.open_directory(handle.path.empty() ? StringView("/") : handle.path.view(), &handle.listing);
    if (s != Status::Ok) return reply_status(request, nt_status(s), 5);
    handle.dots = handle.root ? 2 : 0;   // (a drive's root has no "." or "..")
    handle.returned_any = false;
    if (!handle.folder_names.reset(handle.path.view())) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  }
  // The next name that matches: ".", "..", then the folder's own.
  DirectoryEntry e;
  bool found = false;
  while (!found && handle.dots < 2) {
    const StringView dot = handle.dots == 0 ? StringView(".") : StringView("..");
    ++handle.dots;
    if (!name_matches(handle.pattern.view(), dot)) continue;
    String where(allocator_);
    const uint64_t cut = handle.dots == 1 ? handle.path.size() : handle.path.view().rfind('/');
    if (!where.assign(handle.path.view().first(cut))) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
    if (files_.stat(where.empty() ? StringView("/") : where.view(), &e) != Status::Ok) continue;
    e.name.assign(dot);
    found = true;
  }
  while (!found) {
    const Status s = handle.listing->next(&e);
    if (s == Status::EndOfDirectory) break;
    if (s != Status::Ok) return reply_status(request, nt_status(s), 5);
    found = name_matches(handle.pattern.view(), e.name.view());
  }
  if (!found) return reply_status(request, handle.returned_any ? ntstatus::kNoMoreFiles : ntstatus::kNoSuchFile, 5);
  handle.returned_any = true;
  ByteBuffer name(allocator_), out(allocator_);
  if (!util::append_utf16le(&name, e.name.view())) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  const uint64_t written = filetime(e.modified, e.exact_modified);
  const uint64_t accessed = e.accessed || e.exact_accessed ? filetime(e.accessed, e.exact_accessed) : written;
  const uint32_t name_bytes = static_cast<uint32_t>(name.size());
  bool ok = out.put32(0) && out.put32(0) /* NextEntryOffset */ && out.put32(0) /* FileIndex */;
  if (klass == kFileNames) {
    ok = ok && out.put32(name_bytes) && out.append(name.view());
  } else {
    ok = ok && put64(&out, filetime(e.created, e.exact_created)) && put64(&out, accessed) && put64(&out, written) && put64(&out, written) &&
         put64(&out, e.size) && put64(&out, allocation_of(e.size)) && out.put32(attributes_of(e)) && out.put32(name_bytes);
    if (klass != kFileDirectory) ok = ok && out.put32(0);   // EaSize
    if (klass == kFileBothDirectory) {
      // ShortNameLength (bytes), Reserved, ShortName (12 UTF-16 units); none for "." and ".." and a name that is 8.3 already.
      FixedString<16> short_name;
      const bool dots = e.name.view().equals(".") || e.name.view().equals("..");
      if (!dots && !short_name_of(handle.path.view(), e.name.view(), handle.folder_names, &short_name)) [[unlikely]]
        return reply_status(request, ntstatus::kNoMemory, 5);
      ok = ok && out.put8(static_cast<uint8_t>(short_name.size() * 2)) && out.put8(0);
      const uint64_t before = out.size();
      ok = ok && util::append_utf16le(&out, short_name.view()) && out.put_zeros(24 - (out.size() - before));
    }
    ok = ok && out.append(name.view());
  }
  if (!ok) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
  return reply(request, ntstatus::kSuccess, out.view());
}

bool RedirectedDrive::take_snapshot(const Handle& handle, Snapshot* out) {
  out->clear();
  // The folder, and with watch_tree its folders, breadth first, up to kMaxSnapshot names.
  struct Pending {
    uint32_t offset, length;   // the folder's name relative to the watched one, in out->names
  };
  List<Pending> folders(allocator_);
  if (!folders.push_back(Pending{0, 0})) [[unlikely]] return false;
  String path(allocator_);
  for (uint64_t next = 0; next < folders.count() && out->items.count() < kMaxSnapshot; ++next) {
    const Pending folder = folders[next];
    String prefix(allocator_);   // the folder's relative name, copied: out->names grows below, and a view into it would go stale
    if (!prefix.assign(StringView(out->names.view().subview(folder.offset, folder.length))) || !path.assign(handle.path.view()) ||
        (folder.length && (!path.push_back('/') || !path.append(prefix.view())))) [[unlikely]]
      return false;
    // ('\' between names in the relative path; the file system's '/' in `path`)
    for (uint64_t i = handle.path.size(); i < path.size(); ++i)
      if (path[i] == '\\') path.set(i, '/');
    UniquePointer<filesystem::IDirectory> listing;
    if (files_.open_directory(path.empty() ? StringView("/") : path.view(), &listing) != Status::Ok) continue;
    DirectoryEntry e;
    while (out->items.count() < kMaxSnapshot && listing->next(&e) == Status::Ok) {
      Snapshot::Item item;
      item.name_offset = static_cast<uint32_t>(out->names.size());
      if (folder.length && (!out->names.append(prefix.view().bytes()) || !out->names.put8('\\'))) [[unlikely]] return false;
      if (!out->names.append(e.name.view().bytes())) [[unlikely]] return false;
      item.name_length = static_cast<uint16_t>(out->names.size() - item.name_offset);
      item.hash = hash_name(out->name(item));
      item.size = e.size;
      item.modified = e.exact_modified ? e.exact_modified : e.modified;
      item.directory = e.type == NodeType::Directory;
      item.read_only = e.read_only;
      if (!out->items.push_back(item)) [[unlikely]] return false;
      if (handle.watch_tree && item.directory && !e.is_symlink && !folders.push_back(Pending{item.name_offset, item.name_length})) [[unlikely]] return false;
    }
  }
  out->sort();
  return true;
}

bool RedirectedDrive::notify_now(Handle& handle, bool) {
  if (!handle.notifies.count() || !handle.baseline) return true;
  UniquePointer<Snapshot> now = UniquePointer<Snapshot>::make(allocator_, allocator_);
  if (!now || !take_snapshot(handle, now.get())) [[unlikely]] return true;   // (tried again at the next poll)
  // The two sorted lists side by side: a name only in the new one was added, only in the old one removed, in both but different modified.
  const Snapshot& old = *handle.baseline;
  ByteBuffer out(allocator_);
  bool overflow = false;
  uint64_t last_entry = UINT64_MAX;
  auto report = [&](const Snapshot& s, const Snapshot::Item& item, uint32_t action) {
    const uint32_t wanted = action == kActionModified ? 0 : item.directory ? kNotifyDirName : kNotifyFileName;
    if (action != kActionModified && !(handle.notify_filter & wanted)) return true;
    // FILE_NOTIFY_INFORMATION (MS-FSCC 2.7.1): NextEntryOffset, Action, FileNameLength, FileName; each on a four-byte boundary.
    while (out.size() % 4) if (!out.put8(0)) [[unlikely]] return false;
    const uint64_t start = out.size();
    if (!out.put32(0) || !out.put32(action) || !out.put32(0)) [[unlikely]] return false;
    const uint64_t before = out.size();
    if (!util::append_utf16le(&out, s.name(item))) [[unlikely]] return false;
    (void)out.patch32(start + 8, static_cast<uint32_t>(out.size() - before));
    if (last_entry != UINT64_MAX) (void)out.patch32(last_entry, static_cast<uint32_t>(start - last_entry));
    last_entry = start;
    if (out.size() > kMaxNotifyBytes) overflow = true;
    return true;
  };
  uint64_t i = 0, j = 0;
  bool ok = true;
  const uint64_t old_count = old.items.count(), new_count = now->items.count();
  while (ok && (i < old_count || j < new_count)) {
    // (ordered by hash, then name: the same order sort() gave each list)
    int order = 0;
    if (i == old_count) order = 1;
    else if (j == new_count) order = -1;
    else {
      const Snapshot::Item& a = old.items[i];
      const Snapshot::Item& b = now->items[j];
      order = a.hash != b.hash ? (a.hash < b.hash ? -1 : 1) : old.name(a) < now->name(b) ? -1 : now->name(b) < old.name(a) ? 1 : 0;
    }
    if (order < 0) {
      ok = report(old, old.items[i++], kActionRemoved);
    } else if (order > 0) {
      ok = report(*now, now->items[j++], kActionAdded);
    } else {
      const Snapshot::Item& a = old.items[i++];
      const Snapshot::Item& b = now->items[j++];
      const bool changed = ((handle.notify_filter & kNotifySize) && a.size != b.size && !b.directory) ||
                           ((handle.notify_filter & kNotifyLastWrite) && a.modified != b.modified) ||
                           ((handle.notify_filter & kNotifyAttributes) && a.read_only != b.read_only);
      if (changed) ok = report(*now, b, kActionModified);
    }
  }
  if (!ok) [[unlikely]] return true;
  handle.baseline = util::move(now);
  if (out.size() == 0) return true;   // (nothing it watches for)
  DeviceIoRequest r;
  r.completion_id = handle.notifies[0];
  (void)handle.notifies.remove_at(0);
  // DR_DRIVE_NOTIFY_CHANGE_DIRECTORY_RSP: Length, Buffer; more than fits in one answer is STATUS_NOTIFY_ENUM_DIR (the server lists the folder again).
  if (overflow) return reply_status(r, ntstatus::kNotifyEnumDir, 5);
  ByteBuffer body(allocator_);
  if (!body.put32(static_cast<uint32_t>(out.size())) || !body.append(out.view())) [[unlikely]] return reply_status(r, ntstatus::kNoMemory, 5);
  return reply(r, ntstatus::kSuccess, body.view());
}

bool RedirectedDrive::notify_change(const DeviceIoRequest& request, Handle& handle) {
  // DR_DRIVE_NOTIFY_CHANGE_DIRECTORY_REQ (2.2.3.3.11): WatchTree, CompletionFilter, Padding (27). Answered when something changes.
  ByteReader r(request.body);
  const uint8_t tree = r.u8();
  const uint32_t filter = r.le32();
  if (!r.ok() || filter == 0) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (!handle.directory) return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (handle.notifies.count() >= 8) return reply_status(request, ntstatus::kInsufficientResources, 5);
  const bool same_watch = handle.recorder && handle.watch_tree == (tree != 0);
  handle.watch_tree = tree != 0;
  handle.notify_filter = filter;
  if (same_watch) {
    // (the watch goes on: what it recorded since the last request is this one's)
    kernel::ScopedMutex guard(handle.recorder->mutex);
    handle.recorder->filter = filter;
  } else if (start_watch(handle)) {
    handle.baseline = UniquePointer<Snapshot>();
  } else if (!handle.baseline || handle.baseline_tree != handle.watch_tree || handle.baseline_filter != filter) {
    handle.baseline_tree = handle.watch_tree;
    handle.baseline_filter = filter;
    // What changes from now on is reported against the folder as it is now.
    UniquePointer<Snapshot> baseline = UniquePointer<Snapshot>::make(allocator_, allocator_);
    if (!baseline || !take_snapshot(handle, baseline.get())) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
    handle.baseline = util::move(baseline);
  }
  if (!handle.notifies.push_back(request.completion_id)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
  return handle.recorder ? deliver(handle) : true;   // (pending, unless the watch has something already)
}

bool RedirectedDrive::start_watch(Handle& handle) {
  unwatch(handle);
  UniquePointer<Recorder> recorder = UniquePointer<Recorder>::make(allocator_, allocator_);
  if (!recorder || !filesystem::watch_path(fs_path(handle.path.view()), &recorder->directory)) [[unlikely]] return false;
  recorder->filter = handle.notify_filter;
  recorder->tree = handle.watch_tree;
  if (files_.add_watch(recorder->directory.view(), handle.watch_tree, *recorder, &recorder->id) != Status::Ok) return false;   // (Unsupported: snapshots)
  handle.recorder = util::move(recorder);
  return true;
}

void RedirectedDrive::unwatch(Handle& handle) {
  if (!handle.recorder) return;
  files_.remove_watch(handle.recorder->id);   // (after this the listener is never called again)
  handle.recorder = UniquePointer<Recorder>();
}

bool RedirectedDrive::deliver(Handle& handle) {
  if (!handle.notifies.count() || !handle.recorder) return true;
  Recorder& w = *handle.recorder;
  ByteBuffer out(allocator_);
  bool overflow = false, any = false, ok = true;
  {
    kernel::ScopedMutex guard(w.mutex);
    any = w.events.count() || w.overflow;
    overflow = w.overflow;
    // FILE_NOTIFY_INFORMATION (MS-FSCC 2.7.1): NextEntryOffset, Action, FileNameLength, FileName; each on a four-byte boundary.
    uint64_t last_entry = UINT64_MAX;
    for (const Recorder::Event& e : w.events) {
      if (overflow || !ok) break;
      while (ok && out.size() % 4) ok = out.put8(0);
      const uint64_t start = out.size();
      ok = ok && out.put32(0) && out.put32(e.action) && out.put32(0);
      const uint64_t before = out.size();
      ok = ok && util::append_utf16le(&out, StringView(w.names.view().subview(e.offset, e.length)));
      if (!ok) break;
      (void)out.patch32(start + 8, static_cast<uint32_t>(out.size() - before));
      if (last_entry != UINT64_MAX) (void)out.patch32(last_entry, static_cast<uint32_t>(start - last_entry));
      last_entry = start;
      overflow |= out.size() > kMaxNotifyBytes;
    }
    if (ok) {
      w.events.clear();
      w.names.clear();
      w.overflow = false;
    }
  }
  if (!ok) [[unlikely]] return true;   // (kept: tried again at the next poll)
  if (!any) return true;
  DeviceIoRequest r;
  r.completion_id = handle.notifies[0];
  (void)handle.notifies.remove_at(0);
  if (overflow) return reply_status(r, ntstatus::kNotifyEnumDir, 5);
  ByteBuffer body(allocator_);
  if (!body.put32(static_cast<uint32_t>(out.size())) || !body.append(out.view())) [[unlikely]] return reply_status(r, ntstatus::kNoMemory, 5);
  return reply(r, ntstatus::kSuccess, body.view());
}

bool RedirectedDrive::short_name_of(StringView folder, StringView name, FolderNames& names, FixedString<16>* out) {
  if (!names.folder().equals(folder) && !names.reset(folder)) [[unlikely]] return false;
  // (Full: no more are made this session, and the name goes without; None: it needs none)
  return short_names_.short_name(folder, name, names, out) != ShortNameTable::Result::OutOfMemory;
}

bool RedirectedDrive::poll(uint64_t now_ms) {
  if (!watching()) return true;
  const bool look = now_ms - last_poll_ >= kNotifyPollMs;
  if (look) last_poll_ = now_ms;
  for (uint64_t i = 0; i < handles_.count(); ++i) {
    Handle& h = *handles_[i];
    if (h.recorder ? !deliver(h) : look && !notify_now(h, false)) return false;
  }
  return true;
}

uint32_t RedirectedDrive::try_lock(uint32_t file, uint32_t operation, bool fail_immediately, ConstByteView locks) {
  // RDP_LOCK_INFO (2.2.1.4.6): Length, Offset (each 8 bytes). Every range of one request is taken, or none.
  const uint64_t count = locks.size() / 16;
  for (uint64_t k = 0; k < count; ++k) {
    ByteReader r(locks.subview(k * 16, 16));
    const uint64_t length = r.le64(), offset = r.le64();
    if (length && offset + length - 1 < offset) return kInvalidLockRange;
    if (operation == kUnlock || operation == kUnlockMultiple) {
      bool held = false;
      for (const Lock& l : locks_) held |= l.file == file && l.offset == offset && l.length == length;
      if (!held) return ntstatus::kRangeNotLocked;
      continue;
    }
    const bool exclusive = operation == kExclusiveLock;
    if (length == 0) continue;
    for (const Lock& l : locks_) {
      if (l.length == 0 || offset + length <= l.offset || l.offset + l.length <= offset) continue;
      if (exclusive || l.exclusive) return fail_immediately ? ntstatus::kLockNotGranted : ntstatus::kPending;
    }
    // (two ranges of the same request that overlap each other)
    for (uint64_t m = 0; m < k; ++m) {
      ByteReader q(locks.subview(m * 16, 16));
      const uint64_t ql = q.le64(), qo = q.le64();
      if (ql && exclusive && !(offset + length <= qo || qo + ql <= offset)) return ntstatus::kLockNotGranted;
    }
  }
  for (uint64_t k = 0; k < count; ++k) {
    ByteReader r(locks.subview(k * 16, 16));
    const uint64_t length = r.le64(), offset = r.le64();
    if (operation == kUnlock || operation == kUnlockMultiple) {
      for (uint64_t i = 0; i < locks_.count(); ++i)
        if (locks_[i].file == file && locks_[i].offset == offset && locks_[i].length == length) {
          (void)locks_.remove_at(i);
          break;
        }
    } else if (!locks_.push_back(Lock{file, offset, length, operation == kExclusiveLock})) [[unlikely]] {
      return ntstatus::kInsufficientResources;
    }
  }
  return ntstatus::kSuccess;
}

bool RedirectedDrive::retry_pending_locks() {
  for (uint64_t i = 0; i < pending_locks_.count();) {
    PendingLock& p = *pending_locks_[i];
    const uint32_t status = try_lock(p.file, p.operation, true, p.locks.view());
    if (status == ntstatus::kLockNotGranted) {
      ++i;
      continue;
    }
    DeviceIoRequest r;
    r.completion_id = p.completion_id;
    (void)pending_locks_.remove_at(i);
    if (!reply_status(r, status, 5)) return false;
    i = 0;   // (what was granted may hold up the others differently)
  }
  return true;
}

bool RedirectedDrive::lock_control(const DeviceIoRequest& request, Handle& handle) {
  // DR_DRIVE_LOCK_REQ (2.2.3.3.12): Operation, F (bit 0: wait for the lock) and padding, NumLocks, Padding (20), Locks. The response: Padding (5).
  ByteReader r(request.body);
  const uint32_t operation = r.le32();
  const uint32_t flags = r.le32();
  const uint32_t count = r.le32();
  r.skip(20);
  if (!r.ok() || count == 0 || count > r.remaining() / 16) [[unlikely]] return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (operation < kSharedLock || operation > kUnlockMultiple) return reply_status(request, ntstatus::kInvalidParameter, 5);
  if (handle.directory) return reply_status(request, ntstatus::kInvalidParameter, 5);
  const ConstByteView locks = r.take(uint64_t{count} * 16);
  // MS-RDPEFS: with F set the client waits for the lock; without it a lock that cannot be had fails at once.
  const bool wait = (flags & 0x00000001) || (flags & 0x80000000);
  const uint32_t status = try_lock(handle.id, operation, !wait, locks);
  if (status == ntstatus::kPending) {
    UniquePointer<PendingLock> pending = UniquePointer<PendingLock>::make(allocator_, allocator_);
    if (!pending || !pending->locks.append(locks)) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
    pending->file = handle.id;
    pending->completion_id = request.completion_id;
    pending->operation = operation;
    if (!pending_locks_.push_back(util::move(pending))) [[unlikely]] return reply_status(request, ntstatus::kNoMemory, 5);
    return true;
  }
  if (!reply_status(request, status, 5)) return false;
  return status == ntstatus::kSuccess && (operation == kUnlock || operation == kUnlockMultiple) ? retry_pending_locks() : true;
}

}  // namespace network::remote::rdp
