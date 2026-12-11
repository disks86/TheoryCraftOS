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
#include "Process/ProcessFiles.hpp"
#include "Process/DosWildcard.hpp"
#include "Process/LinuxInput.hpp"
#include "Process/LinuxRenderNode.hpp"
#include "Process/UnixSockets.hpp"
#include "Process/Objects.hpp"
#include "FileSystem/SystemLayout.hpp"

namespace process {

using filesystem::DirectoryEntry;
using filesystem::NodeType;
using filesystem::OpenMode;
using filesystem::Status;

namespace {

constexpr uint64_t kMaxName = filesystem::kMaxNameLength;

bool windows_forbidden(char c) { return static_cast<uint8_t>(c) < 32 || c == '<' || c == '>' || c == ':' || c == '"' || c == '|' || c == '?' || c == '*'; }

bool equals_ignore_case(StringView text, const char* literal) {
  uint64_t i = 0;
  for (; literal[i]; ++i) {
    if (i >= text.size()) return false;
    char c = text[i], l = literal[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    if (l >= 'A' && l <= 'Z') l = static_cast<char>(l + 32);
    if (c != l) return false;
  }
  return i == text.size();
}

bool starts_with_ignore_case(StringView text, const char* literal, uint64_t* length) {
  uint64_t n = 0;
  while (literal[n]) ++n;
  if (text.size() < n || !equals_ignore_case(text.first(n), literal)) return false;
  *length = n;
  return true;
}

// The cleaned path as a list of components, kept in `out` as "/a/b".
class Cleaner {
 public:
  explicit Cleaner(String* out, bool literal = false) : out_(out), literal_(literal) { out_->clear(); }
  bool failed() const { return failed_; }
  PathResult result() const { return result_; }
  // Adds the components of a path in which `separators` split names.
  void add(StringView path, bool windows) {
    uint64_t i = 0;
    while (i <= path.size() && !failed_) {
      uint64_t end = i;
      while (end < path.size() && !(path[end] == '/' || (windows && path[end] == '\\'))) ++end;
      component(path.substr(i, end - i), windows);
      i = end + 1;
    }
  }
  void reset_to_root() { out_->clear(); }
  void finish() {
    if (!failed_ && out_->empty()) out_->assign("/");
  }

 private:
  void fail(PathResult r) { failed_ = true; result_ = r; }
  void component(StringView name, bool windows) {
    if (name.empty() || (name.size() == 1 && name[0] == '.')) return;
    if (name.size() == 2 && name[0] == '.' && name[1] == '.') {
      const uint64_t cut = out_->view().rfind('/');
      if (cut != StringView::npos) out_->erase(cut, out_->size() - cut);      // never above the root: with nothing left there is nothing to remove
      return;
    }
    if (windows) {
      // Windows drops trailing dots and spaces from a name (an NT name keeps them), and refuses characters it reserves.
      if (!literal_) while (!name.empty() && (name[name.size() - 1] == '.' || name[name.size() - 1] == ' ')) name = name.first(name.size() - 1);
      if (name.empty()) return;
      for (char c : name) if (windows_forbidden(c)) { fail(PathResult::Invalid); return; }
    } else {
      for (char c : name) if (c == 0) { fail(PathResult::Invalid); return; }
    }
    if (name.size() > kMaxName) { fail(PathResult::TooLong); return; }
    if (out_->size() + 1 + name.size() > kMaxPath) { fail(PathResult::TooLong); return; }
    if (!out_->push_back('/') || !out_->append(name)) fail(PathResult::TooLong);
  }
  String* out_;
  bool literal_ = false;
  bool failed_ = false;
  PathResult result_ = PathResult::Ok;
};

}  // namespace

PathResult resolve_path(PathStyle style, StringView cwd, StringView path, String* out, bool literal) {
  if (path.empty()) return PathResult::Empty;
  if (path.size() > kMaxPath) [[unlikely]] return PathResult::TooLong;
  const bool windows = style == PathStyle::Windows;
  Cleaner cleaner(out, literal && style == PathStyle::Windows);
  bool absolute = false;
  if (windows) {
    uint64_t skip = 0;
    // NT and Win32 "device" prefixes, then the drive.
    bool prefixed = starts_with_ignore_case(path, "\\??\\", &skip) || starts_with_ignore_case(path, "\\\\?\\", &skip) || starts_with_ignore_case(path, "\\\\.\\", &skip);
    // (an NT name may also go through the links to \?? in the object namespace: \DosDevices and \GLOBAL??)
    if (!prefixed && literal) prefixed = starts_with_ignore_case(path, "\\DosDevices\\", &skip) || starts_with_ignore_case(path, "\\GLOBAL??\\", &skip);
    if (prefixed) path = path.without_prefix(skip);
    const bool drive = path.size() >= 2 && path[1] == ':' && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'));
    if (drive) {
      if (path[0] != 'C' && path[0] != 'c') return PathResult::UnknownDrive;      // there is only drive C
      path = path.without_prefix(2);
      absolute = !path.empty() && (path[0] == '\\' || path[0] == '/');
      if (path.empty()) return out->assign(cwd) ? PathResult::Ok : PathResult::TooLong;      // "C:" alone is the current directory
    } else if (prefixed) [[unlikely]] {
      return PathResult::Invalid;      // "\\??\\" must be followed by a drive
    } else {
      absolute = path[0] == '\\' || path[0] == '/';
    }
  } else {
    absolute = path[0] == '/';
  }
  if (!absolute) cleaner.add(cwd, windows);
  cleaner.add(path, windows);
  if (cleaner.failed()) return cleaner.result();
  cleaner.finish();
  return PathResult::Ok;
}

ProcessFiles::ProcessFiles(PathStyle style) : style_(style) {
  slots_[0].kind = DescriptorKind::ConsoleInput;
  slots_[1].kind = DescriptorKind::ConsoleOutput;
  slots_[2].kind = DescriptorKind::ConsoleError;
}

void ProcessFiles::attach(allocators::IAllocator& allocator, filesystem::IFileSystem& fs, StringView root_prefix) {
  allocator_ = &allocator;
  fs_ = &fs;
  root_prefix_ = root_prefix;
}

namespace {
bool equal_ignoring_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) {
    const char x = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + 32) : a[i], y = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] + 32) : b[i];
    if (x != y) return false;
  }
  return true;
}
}  // namespace

// Windows names do not care about case, the file systems underneath do: each component that is not there as written is looked for in its directory under any case, and
// the name that is there replaces it. A name that is nowhere stays as written (a file about to be created).
bool ProcessFiles::fold_case(String* path, uint64_t prefix_size) const {
  DirectoryEntry probe;
  if (fs_->stat(path->view(), &probe) != Status::NotFound) return true;      // there as written (or an error that spelling will not cure)
  String result(*allocator_);
  if (!result.assign(path->view().first(prefix_size))) [[unlikely]] return false;
  uint64_t at = prefix_size;
  const StringView whole = path->view();
  while (at < whole.size()) {
    if (whole[at] == '/') ++at;
    uint64_t end = at;
    while (end < whole.size() && whole[end] != '/') ++end;
    const StringView name = whole.substr(at, end - at);
    at = end;
    if (name.empty()) continue;
    String candidate(*allocator_);
    if (!candidate.assign(result.view()) || !candidate.push_back('/') || !candidate.append(name)) [[unlikely]] return false;
    if (fs_->stat(candidate.view(), &probe) != Status::NotFound) { result.assign(candidate.view()); continue; }
    String directory_path(*allocator_);
    if (!directory_path.assign(result.empty() ? StringView("/") : result.view())) [[unlikely]] return false;
    UniquePointer<filesystem::IDirectory> directory;
    bool found = false;
    if (fs_->open_directory(directory_path.view(), &directory) == Status::Ok) {
      DirectoryEntry entry;
      while (directory->next(&entry) == Status::Ok) {
        if (!equal_ignoring_case(entry.name.view(), name)) continue;
        if (!result.push_back('/') || !result.append(entry.name.view())) [[unlikely]] return false;
        found = true;
        break;
      }
    }
    if (!found) {      // nothing of that name: the rest stays as written
      if (!result.push_back('/') || !result.append(name)) [[unlikely]] return false;
      if (at < whole.size() && !result.append(whole.substr(at, whole.size() - at))) [[unlikely]] return false;
      break;
    }
  }
  return path->assign(result.view());
}

namespace {
// The rest of `virtual_path` after `mount` ("" for the mount itself, "/x" below it), or false if it is not in there.
bool under_mount(StringView virtual_path, const char* mount, StringView* rest, bool any_case = false) {
  const StringView root(mount);
  if (virtual_path.size() < root.size()) [[unlikely]] return false;
  if (any_case) {      // (Windows names: letters of either case)
    if (!equal_ignoring_case(virtual_path.first(root.size()), root)) return false;
  } else if (virtual_path.first(root.size()) != root) {
    return false;
  }
  const StringView after = virtual_path.without_prefix(root.size());
  if (!after.empty() && after[0] != '/') return false;      // ("/mnt/cdrom" is not)
  *rest = after;
  return true;
}
}  // namespace

bool ProcessFiles::host_path(StringView virtual_path, String* out) const {
  if (!fs_ || !allocator_) return false;
  out->clear();
  StringView mount_rest;
  if (style_ == PathStyle::Posix && under_mount(virtual_path, filesystem::layout::kLinuxWindowsDrive, &mount_rest)) {      // /mnt/c: the Windows tree
    StringView desktop_rest;
    if (under_mount(mount_rest, filesystem::layout::kWindowsDesktopFolder, &desktop_rest, true)) {      // (its Users/Public/Desktop: the user's files)
      const StringView desktop_root(filesystem::layout::kDesktop);
      return out->assign(desktop_root) && out->append(desktop_rest) && fold_case(out, desktop_root.size());
    }
    const StringView windows_root(filesystem::layout::kWindows);
    if (!out->assign(windows_root) || !out->append(mount_rest)) [[unlikely]] return false;
    return fold_case(out, windows_root.size());
  }
  if (style_ == PathStyle::Windows && root_prefix_ == StringView(filesystem::layout::kWindows) &&
      under_mount(virtual_path, filesystem::layout::kWindowsDesktopFolder, &mount_rest, true)) {      // C:\Users\Public\Desktop: the user's files
    const StringView desktop_root(filesystem::layout::kDesktop);
    return out->assign(desktop_root) && out->append(mount_rest) && fold_case(out, desktop_root.size());
  }
  if (style_ == PathStyle::Posix && under_mount(virtual_path, filesystem::layout::kLinuxDesktopDrive, &mount_rest))      // /mnt/desktop: the user's files
    return out->assign(StringView(filesystem::layout::kDesktop)) && out->append(mount_rest);
  if (!out->assign(root_prefix_)) [[unlikely]] return false;
  if (virtual_path == StringView("/")) return true;
  if (!out->append(virtual_path)) [[unlikely]] return false;
  return style_ != PathStyle::Windows || fold_case(out, root_prefix_.size());
}

bool ProcessFiles::canonical_path(StringView virtual_path, String* out, uint32_t depth) const {
  String host(*allocator_);
  if (!host_path(virtual_path, &host)) return false;
  const StringView whole = host.view();
  if (whole.size() < root_prefix_.size()) [[unlikely]] return false;
  // a path in a mount (/mnt/c, /mnt/desktop, C:\Users\Public\Desktop) is not under the root: it is named as it was asked for (host_path matched its
  // names' case already)
  if (!equal_ignoring_case(whole.first(root_prefix_.size()), root_prefix_) || (whole.size() > root_prefix_.size() && whole[root_prefix_.size()] != '/'))
    return out->assign(virtual_path);
  String walked(*allocator_);
  if (!walked.assign(root_prefix_)) [[unlikely]] return false;
  uint64_t at = root_prefix_.size();
  while (at < whole.size()) {
    if (whole[at] == '/') { ++at; continue; }
    uint64_t end = at;
    while (end < whole.size() && whole[end] != '/') ++end;
    const StringView name = whole.substr(at, end - at);
    uint64_t after = end;
    while (after < whole.size() && whole[after] == '/') ++after;
    String next(*allocator_);
    if (!next.assign(walked.view()) || !next.push_back('/') || !next.append(name)) [[unlikely]] return false;
    if (after < whole.size() && depth < 8) {      // a directory above the last name that is a link: carry on from what it points at
      String target(*allocator_);
      bool to_directory = false;
      if (fs_->read_symbolic_link(next.view(), &target, &to_directory) == Status::Ok && !target.empty()) {
        String joined(*allocator_);
        if (target[0] != '/') { if (!joined.assign(walked.view()) || !joined.push_back('/')) [[unlikely]] return false; }
        if (!joined.append(target.view()) || !joined.push_back('/') || !joined.append(whole.substr(after, whole.size() - after))) [[unlikely]] return false;
        String clean(*allocator_);      // (".." and "." in the target)
        uint64_t k = 0;
        while (k < joined.size()) {
          while (k < joined.size() && joined[k] == '/') ++k;
          uint64_t e = k;
          while (e < joined.size() && joined[e] != '/') ++e;
          const StringView part = joined.view().substr(k, e - k);
          k = e;
          if (part.empty() || part == StringView(".")) continue;
          if (part == StringView("..")) { const uint64_t cut = clean.view().rfind('/'); if (cut != StringView::npos) clean.assign(clean.view().first(cut)); continue; }
          if (!clean.push_back('/') || !clean.append(part)) [[unlikely]] return false;
        }
        if (clean.size() < root_prefix_.size() || !equal_ignoring_case(clean.view().first(root_prefix_.size()), root_prefix_)) return false;
        String inside(*allocator_);
        if (!inside.assign(clean.view().without_prefix(root_prefix_.size()))) [[unlikely]] return false;
        if (inside.empty()) inside.push_back('/');
        return canonical_path(inside.view(), out, depth + 1);
      }
    }
    walked.assign(next.view());
    at = after;
  }
  const StringView inside = walked.view().without_prefix(root_prefix_.size());
  return inside.empty() ? out->assign(StringView("/")) : out->assign(inside);
}

int64_t ProcessFiles::free_slot(uint64_t minimum) const {
  for (uint64_t i = minimum; i < kMaxDescriptors; ++i) if (slots_[i].kind == DescriptorKind::Closed) return static_cast<int64_t>(i);
  return -1;
}

bool ProcessFiles::close(uint64_t slot) {
  if (slot >= kMaxDescriptors || slots_[slot].kind == DescriptorKind::Closed) return false;
  Slot closing;
  closing.kind = slots_[slot].kind;
  closing.object = static_cast<SharedPointer<OpenObject>&&>(slots_[slot].object);
  slots_[slot] = Slot();
  const bool last = closing.object && closing.object.use_count() == 1;
  if (last && closing.object->delete_on_close) set_delete_pending(closing.object->path.view(), closing.object.get(), true);      // (FILE_DELETE_ON_CLOSE marks the file now)
  if (last) if (ObjectManager* objects = system_objects()) { objects->unlock_all(closing.object.get()); objects->share_release(closing.object.get()); }      // (its byte-range locks and its share of the file go with it)
  // A file marked for deletion goes when the last open of it ends.
  bool remove_file = false;
  if (last && closing.object->delete_pending) {
    ObjectManager* objects = system_objects();
    remove_file = !objects || objects->share_owners(closing.object->path.view(), nullptr, 0) == 0;
  }
  if (closing.object && closing.object.use_count() == 1 && closing.object->io_port != 0)
    if (ObjectManager* objects = system_objects()) objects->release_internal(closing.object->io_port);      // the port it was tied to
  if (closing.object && closing.object.use_count() == 1 && closing.object->change_watch != 0)
    if (ObjectManager* objects = system_objects()) {      // the directory handle's watch goes with it; what still waits on it ends with STATUS_NOTIFY_CLEANUP
      objects->watch_cleanup(closing.object->change_watch);
      objects->release(closing.object->change_watch);
    }
  if (remove_file) {
    String path(*allocator_), virtual_path(*allocator_);
    virtual_path.assign(closing.object->path.view());
    closing.object = SharedPointer<OpenObject>();      // the file must be closed before it can be removed
    if (host_path(virtual_path.view(), &path) && fs_->remove(path.view()) == Status::Ok) if (ObjectManager* objects = system_objects()) {
      objects->file_times_forget(virtual_path.view());
      objects->security_forget(virtual_path.view());
      objects->notify_entry_changed(virtual_path.view(), 2 /* FILE_ACTION_REMOVED */, closing.kind == DescriptorKind::Directory ? ObjectManager::kChangeDirName : ObjectManager::kChangeFileName);
    }
  }
  return true;
}

int64_t ProcessFiles::duplicate(uint64_t slot, uint64_t minimum) {
  if (kind(slot) == DescriptorKind::Closed) return -1;
  const int64_t target = free_slot(minimum);
  if (target < 0) return -1;
  slots_[target].kind = slots_[slot].kind;
  slots_[target].object = slots_[slot].object;
  slots_[target].token = slots_[slot].token;
  slots_[target].close_on_exec = false;
  slots_[target].inherit = slots_[target].protect = false;
  return target;
}

bool ProcessFiles::duplicate_to(uint64_t slot, uint64_t target) {
  if (kind(slot) == DescriptorKind::Closed || target >= kMaxDescriptors) return false;
  if (slot == target) return true;
  close(target);
  slots_[target].kind = slots_[slot].kind;
  slots_[target].object = slots_[slot].object;
  slots_[target].token = slots_[slot].token;
  slots_[target].close_on_exec = false;
  slots_[target].inherit = slots_[target].protect = false;
  return true;
}

uint32_t ProcessFiles::inherit_from(const ProcessFiles& parent, void (*copy_token)(DescriptorKind kind, uint64_t token), const uint64_t* only, uint32_t only_count, bool restrict) {
  uint32_t copied = 0;
  for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot) {
    const Slot& s = parent.slots_[slot];
    if (s.kind == DescriptorKind::Closed || !s.inherit || s.kind == DescriptorKind::Thread) continue;      // (a thread of the parent means nothing to the child)
    if (restrict) {
      bool listed = false;
      for (uint32_t i = 0; i < only_count && !listed; ++i) listed = only[i] == slot;
      if (!listed) continue;
    }
    close(slot);
    slots_[slot].kind = s.kind;
    slots_[slot].object = s.object;
    slots_[slot].token = s.token;
    slots_[slot].inherit = true;
    slots_[slot].denied = s.denied;      // (the child's handle has the rights the parent's has: a read-only section stays read-only)
    if (copy_token && s.token != 0) copy_token(s.kind, s.token);
    ++copied;
  }
  return copied;
}

uint32_t ProcessFiles::inherit_for_exec(const ProcessFiles& parent, void (*copy_token)(DescriptorKind kind, uint64_t token)) {
  uint32_t copied = 0;
  for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot) {
    const Slot& s = parent.slots_[slot];
    if (s.kind == DescriptorKind::Closed || s.kind == DescriptorKind::Thread || s.close_on_exec) continue;
    close(slot);
    slots_[slot].kind = s.kind;
    slots_[slot].object = s.object;
    slots_[slot].token = s.token;
    slots_[slot].denied = s.denied;
    if (copy_token && s.token != 0) copy_token(s.kind, s.token);
    ++copied;
  }
  return copied;
}

uint32_t ProcessFiles::inherit_for_fork(const ProcessFiles& parent, void (*copy_token)(DescriptorKind kind, uint64_t token)) {
  uint32_t copied = 0;
  for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot) {
    const Slot& s = parent.slots_[slot];
    close(slot);      // (the console descriptors a new table starts with: the parent may have closed or replaced them)
    if (s.kind == DescriptorKind::Closed || s.kind == DescriptorKind::Thread) continue;
    slots_[slot] = s;
    if (copy_token && s.token != 0) copy_token(s.kind, s.token);
    ++copied;
  }
  for (uint64_t i = 0; i < parent.cwd_size_; ++i) cwd_[i] = parent.cwd_[i];
  cwd_size_ = parent.cwd_size_;
  set_executable(parent.executable());
  return copied;
}

bool ProcessFiles::set_executable(StringView virtual_path) {
  if (virtual_path.size() > kMaxPath) [[unlikely]] return false;
  for (uint64_t i = 0; i < virtual_path.size(); ++i) executable_[i] = virtual_path[i];
  executable_size_ = virtual_path.size();
  return true;
}

Status ProcessFiles::read_link(StringView virtual_path, String* target) const {
  if (!fs_) return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) [[unlikely]] return Status::OutOfMemory;
  bool to_directory = false;
  return fs_->read_symbolic_link(path.view(), target, &to_directory);
}

Status ProcessFiles::canonical(StringView virtual_path, String* out) const {
  if (!allocator_) return Status::NotFound;
  constexpr uint32_t kMaxLinks = 40;      // (Linux's limit)
  String current(*allocator_);
  if (resolve_path(style_, "/", virtual_path, &current) != PathResult::Ok) [[unlikely]] return Status::InvalidPath;
  for (uint32_t links = 0;;) {
    // The first component that is a link, if any: everything before it is free of links, so the target can be joined to it and cleaned by name.
    String walked(*allocator_), target(*allocator_);
    const StringView whole = current.view();
    bool replaced = false;
    uint64_t at = 0;
    while (at < whole.size()) {
      while (at < whole.size() && whole[at] == '/') ++at;
      if (at >= whole.size()) break;
      uint64_t end = at;
      while (end < whole.size() && whole[end] != '/') ++end;
      const uint64_t before = walked.size();
      if (!walked.push_back('/') || !walked.append(whole.substr(at, end - at))) [[unlikely]] return Status::OutOfMemory;
      if (read_link(walked.view(), &target) == Status::Ok && !target.empty()) {
        if (++links > kMaxLinks) return Status::TooManyLinks;
        walked.truncate(before);
        String joined(*allocator_);
        if (target[0] != '/' && !joined.append(walked.empty() ? StringView("/") : walked.view())) [[unlikely]] return Status::OutOfMemory;
        if (target[0] != '/' && !walked.empty() && !joined.push_back('/')) [[unlikely]] return Status::OutOfMemory;
        if (!joined.append(target.view()) || !joined.push_back('/') || !joined.append(whole.substr(end))) [[unlikely]] return Status::OutOfMemory;
        String next(*allocator_);
        if (resolve_path(style_, "/", joined.view(), &next) != PathResult::Ok) [[unlikely]] return Status::InvalidPath;
        if (!current.assign(next.view())) [[unlikely]] return Status::OutOfMemory;
        replaced = true;
        break;
      }
      at = end;
    }
    if (!replaced) return out->assign(current.view()) ? Status::Ok : Status::OutOfMemory;
  }
}

bool ProcessFiles::adopt_from(const ProcessFiles& parent, uint64_t slot, void (*copy_token)(DescriptorKind kind, uint64_t token)) {
  if (slot >= kMaxDescriptors || slots_[slot].kind != DescriptorKind::Closed) return false;
  const Slot& s = parent.slots_[slot];
  if (s.kind == DescriptorKind::Closed || s.kind == DescriptorKind::Thread) return false;
  slots_[slot].kind = s.kind;
  slots_[slot].object = s.object;
  slots_[slot].token = s.token;
  slots_[slot].close_on_exec = false;
  slots_[slot].inherit = s.inherit;
  slots_[slot].protect = s.protect;
  slots_[slot].denied = s.denied;
  if (copy_token && s.token != 0) copy_token(s.kind, s.token);
  return true;
}

int64_t ProcessFiles::open_token(DescriptorKind kind, uint64_t token) {
  const int64_t target = free_slot(0);
  if (target < 0) return -1;
  slots_[target].kind = kind;
  slots_[target].token = token;
  slots_[target].close_on_exec = false;
  slots_[target].inherit = slots_[target].protect = false;
  return target;
}

int64_t ProcessFiles::install(DescriptorKind kind, const SharedPointer<OpenObject>& object, uint64_t token, uint64_t minimum) {
  if (kind == DescriptorKind::Closed) return -1;
  const int64_t target = free_slot(minimum);
  if (target < 0) return -1;
  slots_[target].kind = kind;
  slots_[target].object = object;
  slots_[target].token = token;
  slots_[target].close_on_exec = false;
  slots_[target].denied = 0;
  slots_[target].inherit = slots_[target].protect = false;
  return target;
}

int64_t ProcessFiles::open_device(DescriptorKind device) {
  const int64_t target = free_slot(0);
  if (target < 0) return -1;
  slots_[target].kind = device;
  slots_[target].close_on_exec = false;
  slots_[target].inherit = slots_[target].protect = false;
  return target;
}

DescriptorKind ProcessFiles::device_at(StringView virtual_path) const {
  if (style_ != PathStyle::Posix) return DescriptorKind::Closed;
  if (virtual_path == StringView("/dev/null")) return DescriptorKind::Null;
  if (virtual_path == StringView("/dev/zero")) return DescriptorKind::Zero;
  if (virtual_path == StringView("/dev/urandom") || virtual_path == StringView("/dev/random")) return DescriptorKind::Random;
  if (virtual_path == StringView("/dev/tty")) return DescriptorKind::ConsoleOutput;
  if (virtual_path == StringView("/dev/dxg")) return DescriptorKind::Dxg;
  if (linuxabi::input_device_exists(virtual_path)) return DescriptorKind::InputDevice;      // /dev/input/eventN, jsN (LinuxInput.hpp)
  if (linuxabi::render_node_device_exists(virtual_path)) return DescriptorKind::RenderNode;      // /dev/dri/renderD128 (LinuxRenderNode.hpp)
  return DescriptorKind::Closed;
}

namespace {
constexpr uint64_t kNtEpochSeconds = 11644473600ull;
}

// The times the system keeps more exactly than the file systems do (see ObjectManager::file_times_set) go into the entry. They are ignored once the file system's own time of
// the last change is different (somebody else wrote the file since).
void ProcessFiles::apply_precise_times(StringView virtual_path, DirectoryEntry* entry) const {
  ObjectManager* objects = system_objects();
  ObjectManager::FileTimes t;
  if (!objects || !objects->file_times_get(virtual_path, &t)) return;
  if (t.attributes_known) {      // (what was set while the system runs wins; otherwise the file system's own, from a volume that keeps them, stays)
    entry->windows_attributes = t.attributes;
    entry->windows_attributes_known = true;
  }
  if (t.written != 0) {      // (a time before 1970 is 0 seconds to the file systems)
    const int64_t known = static_cast<int64_t>(t.written / 10000000ull) - static_cast<int64_t>(kNtEpochSeconds), have = static_cast<int64_t>(entry->modified);
    if (have != 0 && (known > have ? known - have : have - known) > 3) return;      // (a file system without a clock, or a time before 1970, has 0)
  }
  entry->exact_created = t.created;
  entry->exact_accessed = t.accessed;
  entry->exact_modified = t.written;
}

Status ProcessFiles::stat(StringView virtual_path, DirectoryEntry* entry) {
  if (!fs_) return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) return Status::NotFound;
  const Status status = fs_->stat(path.view(), entry);
  if (status == Status::Ok) apply_precise_times(virtual_path, entry);
  return status;
}

Status ProcessFiles::open(StringView virtual_path, const OpenFlags& flags, uint32_t* slot, bool* created) {
  if (created) *created = false;
  if (!fs_) return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) [[unlikely]] return Status::OutOfMemory;
  const int64_t target = free_slot(0);
  if (target < 0) [[unlikely]] return Status::OutOfMemory;      // the caller reports "too many open files"
  SharedPointer<OpenObject> object = SharedPointer<OpenObject>::make(*allocator_, *allocator_);
  if (!object || !object->path.assign(virtual_path)) [[unlikely]] return Status::OutOfMemory;

  DirectoryEntry info;
  Status status = fs_->stat(path.view(), &info);
  const bool exists = status == Status::Ok;
  if (!exists && status != Status::NotFound) return status;
  if (exists && flags.create && flags.exclusive) return Status::AlreadyExists;
  if (exists && info.type == NodeType::Directory) {
    if (flags.write || flags.truncate || flags.must_not_be_directory) [[unlikely]] return Status::IsADirectory;
    status = fs_->open_directory(path.view(), &object->directory);
    if (status != Status::Ok) return status;
    object->readable = true;
    slots_[target].kind = DescriptorKind::Directory;
  } else {
    if (exists && flags.must_be_directory) [[unlikely]] return Status::NotADirectory;
    if (!exists && !flags.create) return Status::NotFound;
    if (!exists && flags.must_be_directory) {
      status = fs_->create_directory(path.view());      // a directory is created by asking for one
      if (status != Status::Ok) return status;
      if (created) *created = true;
      status = fs_->open_directory(path.view(), &object->directory);
      if (status != Status::Ok) return status;
      object->readable = true;
      slots_[target].kind = DescriptorKind::Directory;
    } else {
      OpenMode mode = OpenMode::Read;
      if (flags.write) mode = OpenMode::ReadWrite;
      if (!exists) mode = OpenMode::CreateOrOpen;
      status = fs_->open_file(path.view(), mode, &object->file);
      if (status != Status::Ok) return status;
      if (!exists && created) *created = true;
      if (exists && flags.truncate && object->file->resize(0) != Status::Ok) [[unlikely]] return Status::IoError;      // (truncated through the open file: the file system refuses to re-create a file that is open elsewhere)
      object->readable = flags.read;
      object->writable = flags.write;
      object->append = flags.append;
      slots_[target].kind = DescriptorKind::File;
    }
  }
  slots_[target].object = object;
  slots_[target].close_on_exec = false;
  slots_[target].inherit = slots_[target].protect = false;
  *slot = static_cast<uint32_t>(target);
  return Status::Ok;
}

Status ProcessFiles::stat_link(StringView virtual_path, DirectoryEntry* entry, String* host_target) {
  if (!fs_ || style_ != PathStyle::Windows) return Status::NotFound;
  String path(*allocator_), target(*allocator_);
  if (!host_path(virtual_path, &path)) return Status::NotFound;
  bool to_directory = false;
  const Status status = fs_->read_symbolic_link(path.view(), &target, &to_directory);
  if (status != Status::Ok) return status;
  *entry = DirectoryEntry();
  const uint64_t cut = path.view().rfind('/');
  entry->name.assign(cut == StringView::npos ? path.view() : path.view().without_prefix(cut + 1));
  entry->type = to_directory ? NodeType::Directory : NodeType::File;
  entry->is_symlink = true;
  apply_precise_times(virtual_path, entry);
  if (host_target) host_target->assign(target.view());
  return Status::Ok;
}

bool ProcessFiles::virtual_path_of_host(StringView host, String* out) const {
  if (host.size() < root_prefix_.size() || !equal_ignoring_case(host.first(root_prefix_.size()), root_prefix_)) return false;
  const StringView rest = host.without_prefix(root_prefix_.size());
  if (!rest.empty() && rest[0] != '/') return false;
  return out->assign(rest.empty() ? StringView("/") : rest);
}

Status ProcessFiles::open_link(StringView virtual_path, uint32_t* slot) {
  DirectoryEntry entry;
  const Status status = stat_link(virtual_path, &entry);
  if (status != Status::Ok) return status;
  const int64_t target = free_slot(0);
  if (target < 0) [[unlikely]] return Status::OutOfMemory;
  SharedPointer<OpenObject> object = SharedPointer<OpenObject>::make(*allocator_, *allocator_);
  if (!object || !object->path.assign(virtual_path)) [[unlikely]] return Status::OutOfMemory;
  object->is_link = true;
  object->no_data_access = true;
  slots_[target].kind = DescriptorKind::File;
  slots_[target].object = object;
  slots_[target].close_on_exec = false;
  slots_[target].inherit = slots_[target].protect = false;
  *slot = static_cast<uint32_t>(target);
  return Status::Ok;
}

Status ProcessFiles::make_directory(StringView virtual_path) {
  if (!fs_) return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) return Status::NotFound;
  return fs_->create_directory(path.view());
}

Status ProcessFiles::set_metadata(StringView virtual_path, const filesystem::MetadataChange& change) {
  if (!fs_) return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) return Status::NotFound;
  return fs_->set_metadata(path.view(), change);
}

Status ProcessFiles::remove(StringView virtual_path) {
  if (!fs_) return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) return Status::NotFound;
  if (virtual_path == StringView("/")) return Status::Busy;      // the root of the program's tree stays
  const Status status = fs_->remove(path.view());
  if (status == Status::Ok) if (ObjectManager* objects = system_objects()) { objects->file_times_forget(virtual_path); objects->security_forget(virtual_path); objects->link_forget(virtual_path); }
  if (status == Status::Ok) if (UnixSocketManager* fifos = system_unix_sockets()) fifos->fifo_path_gone(path.view());      // (a FIFO's name: Fifo.hpp)
  return status;
}

Status ProcessFiles::directory_is_empty(StringView virtual_path, bool* empty) {
  *empty = false;
  if (!fs_) [[unlikely]] return Status::NotFound;
  String path(*allocator_);
  if (!host_path(virtual_path, &path)) [[unlikely]] return Status::NotFound;
  UniquePointer<filesystem::IDirectory> directory;
  const Status opened = fs_->open_directory(path.view(), &directory);
  if (opened != Status::Ok) [[unlikely]] return opened;
  DirectoryEntry entry;
  for (;;) {
    const Status status = directory->next(&entry);
    if (status == Status::EndOfDirectory) break;
    if (status != Status::Ok) [[unlikely]] return status;
    if (entry.name.view() != StringView(".") && entry.name.view() != StringView("..")) return Status::Ok;
  }
  *empty = true;
  return Status::Ok;
}

void ProcessFiles::set_delete_pending(StringView virtual_path, OpenObject* self, bool pending) {
  if (self) self->delete_pending = pending;
  ObjectManager* objects = system_objects();
  if (!objects) return;
  const void* owners[64];
  const uint32_t count = objects->share_owners(virtual_path, owners, 64);
  // (the share table holds the open objects themselves, which live as long as their share does: share_release comes before an object goes)
  for (uint32_t i = 0; i < count && i < 64; ++i) const_cast<OpenObject*>(static_cast<const OpenObject*>(owners[i]))->delete_pending = pending;
}

bool ProcessFiles::delete_pending(StringView virtual_path) {
  ObjectManager* objects = system_objects();
  if (!objects) return false;
  const void* owners[64];
  const uint32_t count = objects->share_owners(virtual_path, owners, 64);
  for (uint32_t i = 0; i < count && i < 64; ++i) if (static_cast<const OpenObject*>(owners[i])->delete_pending) return true;
  return false;
}

Status ProcessFiles::rename(StringView from, StringView to) {
  if (!fs_) return Status::NotFound;
  String a(*allocator_), b(*allocator_);
  if (!host_path(from, &a)) return Status::NotFound;
  if (equal_ignoring_case(from, to)) {      // the same file under a new spelling: the directory stays, the last name changes
    const uint64_t cut = a.view().rfind('/');
    const uint64_t name_at = to.rfind('/');
    if (cut == StringView::npos || name_at == StringView::npos || !b.assign(a.view().first(cut + 1)) || !b.append(to.substr(name_at + 1, to.size() - name_at - 1))) return Status::NotFound;
  } else if (!host_path(to, &b)) {
    return Status::NotFound;
  }
  if (from == StringView("/")) return Status::Busy;
  const Status status = fs_->rename(a.view(), b.view());
  if (status == Status::Ok) if (ObjectManager* objects = system_objects()) { objects->file_times_move(from, to); objects->security_move(from, to); objects->link_forget(from); }
  if (status == Status::Ok) if (UnixSocketManager* fifos = system_unix_sockets()) fifos->fifo_path_moved(a.view(), b.view());
  return status;
}

Status ProcessFiles::create_hard_link(StringView existing, StringView link) {
  if (!fs_) return Status::NotFound;
  String a(*allocator_), b(*allocator_);
  if (!host_path(existing, &a) || !host_path(link, &b)) return Status::NotFound;
  return fs_->create_hard_link(a.view(), b.view());
}

Status ProcessFiles::create_symbolic_link(StringView link, StringView target, bool target_is_directory) {
  if (!fs_) return Status::NotFound;
  String a(*allocator_), b(*allocator_);
  if (!host_path(link, &a) || !host_path(target, &b)) return Status::NotFound;
  return fs_->create_symbolic_link(a.view(), b.view(), target_is_directory);
}

Status ProcessFiles::change_directory(StringView virtual_path) {
  DirectoryEntry entry;
  const Status status = stat(virtual_path, &entry);
  if (status != Status::Ok) return status;
  if (entry.type != NodeType::Directory) [[unlikely]] return Status::NotADirectory;
  if (virtual_path.size() > kMaxPath) [[unlikely]] return Status::InvalidPath;
  for (uint64_t i = 0; i < virtual_path.size(); ++i) cwd_[i] = virtual_path[i];
  cwd_size_ = virtual_path.size();
  return Status::Ok;
}

Status ProcessFiles::read(OpenObject& object, uint64_t offset, ByteView out, uint64_t* got) {
  *got = 0;
  if (!object.file) [[unlikely]] return Status::IsADirectory;
  if (!object.readable) [[unlikely]] return Status::AccessDenied;
  return object.file->read(offset, out, got);
}

Status ProcessFiles::write(OpenObject& object, uint64_t offset, ConstByteView data, uint64_t* done) {
  *done = 0;
  if (!object.file) [[unlikely]] return Status::IsADirectory;
  if (!object.writable) [[unlikely]] return Status::AccessDenied;
  return object.file->write(object.append ? object.file->size() : offset, data, done);
}

Status ProcessFiles::resize(OpenObject& object, uint64_t size) {
  if (!object.file) [[unlikely]] return Status::IsADirectory;
  if (!object.writable) [[unlikely]] return Status::AccessDenied;
  return object.file->resize(size);
}

Status ProcessFiles::flush(OpenObject& object) { return object.file ? object.file->flush() : Status::Ok; }

Status ProcessFiles::stat_object(const OpenObject& object, DirectoryEntry* entry) {
  if (object.is_link) return stat_link(object.path.view(), entry);
  const Status status = stat(object.path.view(), entry);
  if (status == Status::Ok && object.file) entry->size = object.file->size();      // reflects writes the file system has not been asked about yet
  return status;
}

void ProcessFiles::rewind(OpenObject& object) {
  if (object.directory) object.directory->rewind();
  object.directory_phase = 0;
  object.directory_index = 0;
  object.has_pending = false;
  object.listing.clear();
  object.listing_order.clear();
  object.listing_next = 0;
  object.listing_loaded = false;
}

namespace {

// Sorts `order` (indexes into `entries`) by the names the way NTFS orders a directory: by their upper-case UTF-16 code units (a merge sort, stable).
bool sort_listing(const List<DirectoryEntry>& entries, List<uint32_t>& order, allocators::IAllocator& allocator) {
  const uint64_t n = order.count();
  List<uint32_t> scratch(allocator);
  if (!scratch.reserve(n)) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i) (void)scratch.push_back(0);
  ArrayView<uint32_t> from = order.view(), to = scratch.view();
  for (uint64_t width = 1; width < n; width *= 2) {
    for (uint64_t start = 0; start < n; start += 2 * width) {
      const uint64_t middle = start + width < n ? start + width : n, end = start + 2 * width < n ? start + 2 * width : n;
      uint64_t a = start, b = middle, out = start;
      while (a < middle && b < end) to[out++] = nt_compare_names(entries[from[b]].name.view(), entries[from[a]].name.view()) < 0 ? from[b++] : from[a++];
      while (a < middle) to[out++] = from[a++];
      while (b < end) to[out++] = from[b++];
    }
    const ArrayView<uint32_t> swap = from;
    from = to;
    to = swap;
  }
  if (from.data() != order.view().data()) (void)order.view().copy_from(ArrayView<const uint32_t>(from));
  return true;
}

}  // namespace

Status ProcessFiles::load_listing(OpenObject& object) {
  object.listing.clear();
  object.listing_order.clear();
  object.listing_next = 0;
  for (;;) {
    DirectoryEntry* entry = object.listing.emplace_back();
    if (!entry) [[unlikely]] return Status::OutOfMemory;
    const Status status = object.directory->next(entry);
    if (status != Status::Ok) {
      (void)object.listing.remove_at(object.listing.count() - 1);
      if (status == Status::EndOfDirectory) break;
      return status;
    }
    if (object.listing.count() >= UINT32_MAX) [[unlikely]] return Status::OutOfMemory;
    if (system_objects()) {
      String full(*allocator_);
      if (full.assign(object.path.view()) && (full.view() == StringView("/") || full.push_back('/')) && full.append(entry->name.view())) apply_precise_times(full.view(), entry);
    }
  }
  if (!object.listing_order.reserve(object.listing.count())) [[unlikely]] return Status::OutOfMemory;
  for (uint64_t i = 0; i < object.listing.count(); ++i) (void)object.listing_order.push_back(static_cast<uint32_t>(i));
  if (!sort_listing(object.listing, object.listing_order, *allocator_)) [[unlikely]] return Status::OutOfMemory;
  object.listing_loaded = true;
  return Status::Ok;
}

Status ProcessFiles::next_entry(OpenObject& object, DirectoryEntry* entry) {
  if (!object.directory) [[unlikely]] return Status::NotADirectory;
  if (object.has_pending) {
    *entry = object.pending;
    object.has_pending = false;
    return Status::Ok;
  }
  if (object.directory_phase == 0 && style_ == PathStyle::Windows && object.path.view() == StringView("/")) object.directory_phase = 2;      // the root of a drive has no "." and ".."
  if (object.directory_phase < 2) {
    const bool self = object.directory_phase == 0;
    *entry = DirectoryEntry();
    if (style_ == PathStyle::Windows) {      // (NTFS lists "." and ".." with the times and attributes of the folder and of the one above it)
      const StringView path = object.path.view();
      const uint64_t cut = path.rfind('/');
      const StringView parent = self ? path : (cut == 0 || cut == StringView::npos ? StringView("/") : path.first(cut));
      if (stat(parent, entry) != Status::Ok) *entry = DirectoryEntry();
    }
    entry->type = NodeType::Directory;
    entry->size = 0;
    entry->name.assign(self ? "." : "..");
    ++object.directory_phase;
    return Status::Ok;
  }
  if (style_ == PathStyle::Windows) {      // (handed out sorted, as NTFS lists a directory)
    if (!object.listing_loaded) {
      const Status loaded = load_listing(object);
      if (loaded != Status::Ok) [[unlikely]] return loaded;
    }
    if (object.listing_next >= object.listing_order.count()) return Status::EndOfDirectory;
    *entry = object.listing[object.listing_order[object.listing_next++]];
    return Status::Ok;
  }
  const Status status = object.directory->next(entry);
  if (status == Status::Ok && system_objects()) {
    String full(*allocator_);
    if (full.assign(object.path.view()) && (full.view() == StringView("/") || full.push_back('/')) && full.append(entry->name.view())) apply_precise_times(full.view(), entry);
  }
  return status;
}

bool prepare_program_folders(filesystem::IFileSystem& fs) {
  static const char* const kFolders[] = {"/Linux", "/Linux/bin", "/Linux/etc", "/Linux/home", "/Linux/root", "/Linux/tmp", "/Linux/usr", "/Linux/var",
                                          "/Windows", "/Windows/Windows", "/Windows/Windows/System32", "/Windows/Users", "/Windows/Program Files", "/Windows/Temp"};
  bool ok = true;
  for (const char* folder : kFolders) {
    DirectoryEntry entry;
    if (fs.stat(folder, &entry) == Status::Ok) {
      ok = ok && entry.type == NodeType::Directory;
      continue;
    }
    const Status status = fs.create_directory(folder);
    ok = ok && (status == Status::Ok || status == Status::AlreadyExists);
  }
  // The initialisation files old programs look for in the Windows directory.
  static const struct { const char* path; const char* text; } kFiles[] = {
    {"/Windows/Windows/win.ini", "; for 16-bit app support\r\n[fonts]\r\n[extensions]\r\n[mci extensions]\r\n[files]\r\n[Mail]\r\nMAPI=1\r\n"},
    {"/Windows/Windows/system.ini", "; for 16-bit app support\r\n[386Enh]\r\n[drivers]\r\n[mci]\r\n"},
    // The Linux tree's shell: a marker that execve runs the OS's own shell for (LinuxExec.hpp), so scripts with "#!/bin/sh" and launchers that look
    // for a shell (sharun's AppRun.sh) find one. Only made where nothing is: a real shell put there is kept.
    {"/Linux/bin/sh", "#!tcos-builtin-shell\n# The built-in shell of TheoryCraftOS: scripts run by /bin/sh are interpreted by the OS itself (see LinuxExec.hpp).\n"},
    {"/Linux/bin/bash", "#!tcos-builtin-shell\n# The built-in shell of TheoryCraftOS: scripts run by /bin/bash are interpreted by the OS itself (see LinuxExec.hpp).\n"},
  };
  for (const auto& file : kFiles) {
    DirectoryEntry entry;
    if (fs.stat(file.path, &entry) == Status::Ok) continue;
    UniquePointer<filesystem::IFile> handle;
    if (fs.open_file(file.path, filesystem::OpenMode::CreateOrOpen, &handle) != Status::Ok) { ok = false; continue; }
    uint64_t done = 0;
    handle->write(0, StringView(file.text).bytes(), &done);
  }
  return ok;
}

}  // namespace process
