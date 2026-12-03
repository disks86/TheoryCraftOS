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
#include "Process/LinuxSockets.hpp"
#include "Process/LinuxFiles.hpp"
#include "Utility/ByteText.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/DxgDevice.h"
#include "Process/Fifo.hpp"
#include "Process/LinuxInput.hpp"
#include "Process/LinuxRenderNode.hpp"
#include "Process/MemoryFile.hpp"
#include "Process/Objects.hpp"
#include "Process/UnixSockets.hpp"
#include "Utility/ByteStream.hpp"

namespace process::linuxabi {

namespace {

using filesystem::DirectoryEntry;
using filesystem::NodeType;
using filesystem::Status;

constexpr int64_t kEperm = 1, kEnoent = 2, kEintr = 4, kEio = 5, kEagain = 11, kExdev = 18, kEnolck = 37, kEbadf = 9, kEnomem = 12, kEacces = 13, kEfault = 14, kEbusy = 16, kEexist = 17, kEnodev = 19, kEnotdir = 20,
                  kEisdir = 21, kEinval = 22, kEmfile = 24, kEnotty = 25, kEfbig = 27, kEnospc = 28, kEspipe = 29, kErofs = 30, kErange = 34, kEnametoolong = 36,
                  kEnosys = 38, kEnotempty = 39, kEopnotsupp = 95, kEloop = 40, kE2big = 7, kEoverflow = 75;
constexpr uint64_t kAtFdCwd = ~uint64_t{99};      // -100
constexpr uint64_t kAtRemoveDir = 0x200, kAtEmptyPath = 0x1000;
constexpr uint64_t kMaxIoBytes = 0x7FFFF000u, kIovMax = 1024, kChunk = 4096;
// open(2) flags
constexpr uint64_t kOAccMode = 3, kOWrite = 1, kORdWr = 2, kOCreat = 0x40, kOExcl = 0x80, kOTrunc = 0x200, kOAppend = 0x400, kOCloexec = 0x80000, kONonBlock = 0x800;

uint64_t error(int64_t value) { return uint64_t(-value); }


uint64_t errno_of(Status status) {
  switch (status) {
    case Status::NotFound: return error(kEnoent);
    case Status::AlreadyExists: return error(kEexist);
    case Status::NotADirectory: return error(kEnotdir);
    case Status::IsADirectory: return error(kEisdir);
    case Status::NotEmpty: return error(kEnotempty);
    case Status::Busy: return error(kEbusy);
    case Status::ReadOnly: return error(kErofs);
    case Status::NoSpace: return error(kEnospc);
    case Status::InvalidPath: return error(kEnametoolong);
    case Status::InvalidArgument: return error(kEinval);
    case Status::Unsupported: return error(kEopnotsupp);
    case Status::OutOfMemory: return error(kEnomem);
    case Status::NoMedia: return error(kEnodev);
    case Status::AccessDenied:
    case Status::LoginRequired:
    case Status::LoginFailed: return error(kEacces);
    case Status::TooManyLinks: return error(kEloop);
    default: return error(kEio);
  }
}

uint64_t errno_of_or_zero(Status status);

// Reads a NUL-terminated string from the program. 0, or -errno.
int64_t read_path(Process& p, uint64_t address, String* out) {
  out->clear();
  if (address == 0) [[unlikely]] return -kEfault;
  for (uint64_t at = address;;) {
    uint8_t chunk[64];
    uint64_t n = sizeof(chunk);
    // A chunk that runs off the end of the mapping is read byte by byte.
    if (!p.read_user(at, ByteView(chunk, n))) {
      n = 0;
      while (n < sizeof(chunk) && p.read_user(at + n, ByteView(chunk + n, 1))) {
        ++n;
        if (chunk[n - 1] == 0) break;
      }
      if (n == 0 || (n < sizeof(chunk) && chunk[n - 1] != 0)) [[unlikely]] return -kEfault;
    }
    for (uint64_t i = 0; i < n; ++i) {
      if (chunk[i] == 0) return 0;
      if (out->size() >= kMaxPath || !out->push_back(static_cast<char>(chunk[i]))) [[unlikely]] return -kEnametoolong;
    }
    if (at > ~uint64_t{0} - n) [[unlikely]] return -kEfault;
    at += n;
  }
}

uint64_t errno_of_or_zero(Status status) { return status == Status::Ok ? 0 : errno_of(status); }

}  // namespace

uint64_t errno_of_status(Status status) { return errno_of(status); }

namespace {

int64_t path_error(PathResult r) {
  switch (r) {
    case PathResult::Empty:
    case PathResult::Invalid: case PathResult::UnknownDrive: return -kEnoent;
    default: return -kEnametoolong;
  }
}

// The cleaned virtual path of (dirfd, path), as it is spelled (/proc/self/exe stays that). `allow_empty`: an empty path names dirfd itself (AT_EMPTY_PATH).
// 0, or -errno.
int64_t resolve_raw(Process& p, uint64_t dirfd, uint64_t path_address, bool allow_empty, String* virtual_path) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return -kEnoent;
  String text(files.allocator());
  int64_t result = read_path(p, path_address, &text);
  if (result < 0) return result;
  StringView base = files.cwd();
  if (text.empty() || text.view()[0] != '/') {
    if (dirfd != kAtFdCwd) {
      OpenObject* dir = files.object(dirfd);
      if (!dir) return files.kind(dirfd) == DescriptorKind::Closed ? -kEbadf : -kEnotdir;
      if (!dir->directory) [[unlikely]] return -kEnotdir;
      base = dir->path.view();
    }
  }
  if (text.empty()) {
    if (!allow_empty) return -kEnoent;
    return virtual_path->assign(base) ? 0 : -kEnomem;
  }
  const PathResult r = files.resolve_from(base, text.view(), virtual_path);
  return r == PathResult::Ok ? 0 : path_error(r);
}

// --- /proc/self: the links Linux keeps there for a process (its program file, its current folder, its descriptors). There is no /proc file system; these
// few names are answered here, which is what programs look at to find themselves (Rust's current_exe, glibc's $ORIGIN, musl's realpath, AppImage
// launchers such as sharun).

// Does `path` name one of the process's own /proc entries? *what is what follows "/proc/<self>/" ("exe", "fd/3", "cwd/x"). "self", "thread-self" and the
// process's own number name the process.
bool proc_self_entry(Process& p, StringView path, StringView* what) {
  const StringView prefix("/proc/");
  if (!path.starts_with(prefix)) return false;
  StringView rest = path.without_prefix(prefix.size());
  const uint64_t slash = rest.find('/');
  if (slash == StringView::npos) return false;
  const StringView who = rest.first(slash);
  bool self = who.equals("self") || who.equals("thread-self");
  if (!self && !who.empty()) {
    uint64_t number = 0;
    bool digits = true;
    for (char c : who) {
      if (c < '0' || c > '9' || number > (~uint64_t{0} - 9) / 10) { digits = false; break; }
      number = number * 10 + uint64_t(c - '0');
    }
    self = digits && number == p.id();
  }
  if (!self) return false;
  *what = rest.without_prefix(slash + 1);
  return true;
}

// What /proc/self/fd/<n> points at: the file's path, or Linux's names for what has none. 0, or -errno.
int64_t describe_descriptor(Process& p, uint64_t fd, String* out) {
  ProcessFiles& files = p.files();
  auto named = [&](const char* kind, uint64_t number) {
    if (!out->assign(kind) || !out->append(":[") || !out->append_uint(number) || !out->push_back(']')) [[unlikely]] return -kEnomem;
    return int64_t(0);
  };
  switch (files.kind(fd)) {
    case DescriptorKind::Closed: return -kEnoent;
    case DescriptorKind::ConsoleInput:
    case DescriptorKind::ConsoleOutput:
    case DescriptorKind::ConsoleError: return out->assign("/dev/pts/0") ? 0 : -kEnomem;
    case DescriptorKind::Null: return out->assign("/dev/null") ? 0 : -kEnomem;
    case DescriptorKind::Zero: return out->assign("/dev/zero") ? 0 : -kEnomem;
    case DescriptorKind::Random: return out->assign("/dev/urandom") ? 0 : -kEnomem;
    case DescriptorKind::Dxg: return out->assign("/dev/dxg") ? 0 : -kEnomem;
    case DescriptorKind::InputDevice: return files.object(fd) && out->assign(files.object(fd)->path.view()) ? 0 : -kEnomem;
    case DescriptorKind::RenderNode: return render_node_descriptor_path(p, fd, out) ? 0 : -kEnomem;
    case DescriptorKind::UnixSocket: return named(is_pipe_descriptor(p, fd) ? "pipe" : "socket", files.token(fd));
    default: break;
  }
  const OpenObject* object = files.object(fd);
  if (object && !object->anonymous() && !object->path.empty()) return out->assign(object->path.view()) ? 0 : -kEnomem;
  if (object && object->virtual_file) return render_node_descriptor_path(p, fd, out) ? 0 : -kEnomem;      // (a /sys attribute, a dma-buf, a sync_file)
  return out->assign("anon_inode:[unknown]") ? 0 : -kEnomem;
}

// The link at a /proc/self path: 1 and *target if `path` is one, 0 if `path` is no such entry, -errno if it is one that cannot be answered.
int64_t proc_self_link(Process& p, StringView path, String* target) {
  StringView what;
  if (!proc_self_entry(p, path, &what)) return 0;
  ProcessFiles& files = p.files();
  if (what.equals("exe")) {
    if (files.executable().empty()) return -kEnoent;
    const Status s = files.canonical(files.executable(), target);
    return s == Status::Ok ? 1 : int64_t(errno_of(s));
  }
  if (what.equals("cwd")) return target->assign(files.cwd()) ? 1 : -kEnomem;
  if (what.equals("root")) return target->assign("/") ? 1 : -kEnomem;
  if (what.starts_with("fd/")) {
    const StringView digits = what.without_prefix(3);
    uint64_t fd = 0;
    if (digits.empty() || digits.size() > 9) return -kEnoent;
    for (char c : digits) {
      if (c < '0' || c > '9') return -kEnoent;
      fd = fd * 10 + uint64_t(c - '0');
    }
    const int64_t r = describe_descriptor(p, fd, target);
    return r < 0 ? r : 1;
  }
  return 0;
}

// Paths through /proc/self that lead into the file tree (the program file, the current folder, the root) become the paths they lead to. 0, or -errno.
int64_t follow_proc_self(Process& p, String* virtual_path) {
  StringView what;
  if (!proc_self_entry(p, virtual_path->view(), &what)) return 0;
  ProcessFiles& files = p.files();
  String base(files.allocator());
  StringView rest;
  if (what.equals("exe")) {
    if (files.executable().empty()) return -kEnoent;
    const Status s = files.canonical(files.executable(), &base);
    if (s != Status::Ok) return int64_t(errno_of(s));
  } else if (what.equals("cwd") || what.starts_with("cwd/")) {
    if (!base.assign(files.cwd())) [[unlikely]] return -kEnomem;
    rest = what.without_prefix(3);
  } else if (what.equals("root") || what.starts_with("root/")) {
    if (!base.assign("/")) [[unlikely]] return -kEnomem;
    rest = what.without_prefix(4);
  } else {
    return 0;
  }
  String joined(files.allocator());
  if (!joined.assign(base.view()) || !joined.push_back('/') || !joined.append(rest)) [[unlikely]] return -kEnomem;
  const PathResult r = files.resolve_from("/", joined.view(), virtual_path);
  return r == PathResult::Ok ? 0 : path_error(r);
}

// The cleaned virtual path of (dirfd, path), /proc/self/exe and the like replaced by what they lead to. 0, or -errno.
int64_t resolve_at(Process& p, uint64_t dirfd, uint64_t path_address, bool allow_empty, String* virtual_path) {
  const int64_t r = resolve_raw(p, dirfd, path_address, allow_empty, virtual_path);
  if (r < 0) return r;
  if (const int64_t followed = follow_proc_self(p, virtual_path); followed < 0) return followed;
  provide_network_file(p, virtual_path->view());      // (/etc/resolv.conf and its companions are written when a program first names them)
  return 0;
}

DescriptorKind kind_of(Process& p, uint64_t fd) { return p.files().kind(fd); }

uint64_t fnv(StringView text) {
  uint64_t h = 1469598103934665603ull;
  for (char c : text) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
  return h | 1;
}

void put(ByteView out, uint64_t at, uint64_t value, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

constexpr uint32_t kSIfDir = 040000, kSIfReg = 0100000, kSIfChr = 020000, kSIfSock = 0140000, kSIfIfo = 010000, kSIfBlk = 060000, kSIfMt = 0170000;

struct Meta {
  uint32_t mode = 0;
  uint64_t size = 0, ino = 0, modified = 0, created = 0;
  uint64_t rdev = 0;      // a device node's number (st_rdev)
};

Meta meta_of(const DirectoryEntry& e, StringView path) {
  Meta m;
  const bool dir = e.type == NodeType::Directory;
  // The file systems keep no Unix permissions: every file may be run (as Linux shows a FAT volume with the default masks), which is also what access(X_OK)
  // answers. Launchers check the bit before they run a program or a shell (sharun's is_exe).
  m.mode = dir ? (kSIfDir | (e.read_only ? 0555 : 0755)) : (kSIfReg | (e.read_only ? 0555 : 0755));
  m.size = dir ? 4096 : e.size;
  m.ino = fnv(path);
  m.modified = e.modified;
  m.created = e.created ? e.created : e.modified;
  switch (e.special) {      // (a node of a file system that keeps Unix node types: ext)
    case filesystem::SpecialNode::Fifo: m.mode = kSIfIfo | 0644; m.size = 0; break;
    case filesystem::SpecialNode::Socket: m.mode = kSIfSock | 0755; m.size = 0; break;
    case filesystem::SpecialNode::CharDevice: m.mode = kSIfChr | 0644; m.size = 0; break;
    case filesystem::SpecialNode::BlockDevice: m.mode = kSIfBlk | 0644; m.size = 0; break;
    case filesystem::SpecialNode::None: break;
  }
  return m;
}
Meta device_meta(uint32_t mode, uint64_t ino) {
  Meta m;
  m.mode = mode;
  m.ino = ino;
  return m;
}

// /dev/input and its nodes (LinuxInput.hpp).
Meta input_meta(const InputNodeMeta& n) {
  Meta m;
  m.mode = n.mode;
  m.ino = n.ino;
  m.rdev = n.rdev;
  m.modified = m.created = n.modified;
  m.size = n.directory ? 4096 : 0;
  return m;
}

// The render node, its dma-bufs and sync_files, /dev/dri and /sys (LinuxRenderNode.hpp).
Meta render_meta(const RenderNodeMeta& n) {
  Meta m;
  m.mode = n.mode;
  m.ino = n.ino;
  m.rdev = n.rdev;
  m.size = n.size;
  return m;
}

// struct stat as the kernel of each CPU lays it out (144 bytes on x86-64, 128 on the others).
uint64_t write_stat(Process& p, UserArch arch, const Meta& m, uint64_t address) {
  uint8_t buffer[144] = {};
  ByteView out(buffer, sizeof(buffer));
  const bool x86 = arch == UserArch::X86_64;
  put(out, 8, m.ino, 8);
  put(out, x86 ? 16 : 20, 1, x86 ? 8 : 4);                  // st_nlink
  put(out, x86 ? 24 : 16, m.mode, 4);
  put(out, x86 ? 40 : 32, m.rdev, 8);                      // st_rdev
  put(out, 48, m.size, 8);
  put(out, 56, 4096, x86 ? 8 : 4);                          // st_blksize
  put(out, 64, (m.size + 511) / 512, 8);                    // st_blocks
  put(out, 72, m.modified, 8);                              // st_atime
  put(out, 88, m.modified, 8);                              // st_mtime
  put(out, 104, m.created, 8);                              // st_ctime
  return p.write_user(address, ConstByteView(buffer, x86 ? 144 : 128)) ? 0 : error(kEfault);
}

// A file bound to a unix socket is a socket to stat(), one remembered as a FIFO (Fifo.hpp: a file system without FIFO nodes) a FIFO.
void mark_socket(Process& p, StringView virtual_path, const DirectoryEntry& entry, Meta* m) {
  if ((m->mode & kSIfMt) != kSIfReg) return;
  String host(p.files().allocator());
  if (!p.files().host_path_of(virtual_path, &host)) return;
  if (is_socket_file(host.view())) { m->mode = kSIfSock | 0755; m->size = 0; }
  else if (is_fifo_node(host.view(), entry)) { m->mode = kSIfIfo | 0644; m->size = 0; }
}

constexpr uint32_t kSIfLnk = 0120000;
constexpr uint64_t kAtSymlinkNofollow = 0x100;

// lstat of `virtual_path` when it is a symbolic link (one of the file tree's, or a /proc/self link): true and *m. Its size is the length of its target.
bool link_meta(Process& p, StringView virtual_path, Meta* m) {
  String target(p.files().allocator());
  if (proc_self_link(p, virtual_path, &target) <= 0 && p.files().read_link(virtual_path, &target) != Status::Ok) return false;
  *m = Meta();
  m->mode = kSIfLnk | 0777;
  m->size = target.size();
  m->ino = fnv(virtual_path);
  return true;
}

// What a descriptor looks like to fstat. 0 and the metadata, or -errno.
int64_t meta_of_fd(Process& p, uint64_t fd, Meta* m) {
  switch (kind_of(p, fd)) {
    case DescriptorKind::Closed: return -kEbadf;
    case DescriptorKind::ConsoleInput:
    case DescriptorKind::ConsoleOutput:
    case DescriptorKind::ConsoleError: *m = device_meta(kSIfChr | 0620, 1); return 0;
    case DescriptorKind::Null: *m = device_meta(kSIfChr | 0666, 3); return 0;
    case DescriptorKind::Zero: *m = device_meta(kSIfChr | 0666, 5); return 0;
    case DescriptorKind::Random: *m = device_meta(kSIfChr | 0666, 9); return 0;
    case DescriptorKind::Dxg:      // (a character device without a file object, like the others; its number is the one Wayland's dmabuf feedback names)
      *m = device_meta(kSIfChr | 0666, 10);
      m->rdev = TCOS_DXG_DEVICE_NUMBER;
      return 0;
    case DescriptorKind::UnixSocket: *m = device_meta((is_pipe_descriptor(p, fd) ? kSIfIfo | 0600 : kSIfSock | 0777), p.files().token(fd)); return 0;
    case DescriptorKind::Socket: *m = device_meta(kSIfSock | 0777, 0x10000 + p.files().token(fd)); return 0;      // (a network socket)
    default: break;
  }
  if (RenderNodeMeta node; render_node_descriptor_meta(p, fd, &node)) { *m = render_meta(node); return 0; }      // (the render node, its files, a folder of /sys)
  if (InputNodeMeta input; input_descriptor_meta(p, fd, &input)) { *m = input_meta(input); return 0; }      // (a game controller's node, or /dev/input)
  OpenObject* object = p.files().object(fd);
  DirectoryEntry entry;
  if (object->memory || object->gpu_buffer || object->gpu_sync) {      // (a file in memory, a GPU image or a fence has no path to look at: a regular file of its size)
    entry.size = object->file->size();
    *m = meta_of(entry, object->path.view());
    return 0;
  }
  const Status status = p.files().stat_object(*object, &entry);
  if (status != Status::Ok) return static_cast<int64_t>(errno_of(status));
  *m = meta_of(entry, object->path.view());
  return 0;
}

}  // namespace

namespace {

// Tells whoever watches (inotify, see LinuxInotify.cpp: change notifications of the object manager, by host path) that an entry was added (1), removed
// (2) or changed (3). Nothing is done, and nothing looked up, while nobody watches anything.
void entry_changed(Process& p, StringView virtual_path, uint32_t action, bool directory) {
  ObjectManager* objects = system_objects();
  if (!objects || !objects->any_watches()) return;
  String host(p.files().allocator());
  if (!p.files().host_path_of(virtual_path, &host)) return;
  const uint32_t kind = action == 3 ? (ObjectManager::kChangeSize | ObjectManager::kChangeLastWrite) : directory ? ObjectManager::kChangeDirName : ObjectManager::kChangeFileName;
  objects->notify_entry_changed(host.view(), action, kind);
}

void entry_renamed(Process& p, StringView from, StringView to, bool directory) {
  ObjectManager* objects = system_objects();
  if (!objects || !objects->any_watches()) return;
  String host_from(p.files().allocator()), host_to(p.files().allocator());
  if (!p.files().host_path_of(from, &host_from) || !p.files().host_path_of(to, &host_to)) return;
  objects->notify_entry_renamed(host_from.view(), host_to.view(), directory ? ObjectManager::kChangeDirName : ObjectManager::kChangeFileName);
}

// A file was written through a descriptor.
void descriptor_written(Process& p, uint64_t fd) {
  ObjectManager* objects = system_objects();
  if (!objects || !objects->any_watches() || p.files().kind(fd) != DescriptorKind::File) return;
  if (const OpenObject* object = p.files().object(fd); object && !object->memory) entry_changed(p, object->path.view(), 3, false);
}

}  // namespace

uint64_t sys_openat(Process& p, UserArch arch, uint64_t dirfd, uint64_t path, uint64_t flags) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, dirfd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  const bool cloexec = flags & kOCloexec;
  if (RenderNodeMeta node; const int64_t at = render_node_at(virtual_path.view(), false, &node)) {      // /dev/dri and /sys (LinuxRenderNode.hpp)
    if (at < 0) [[unlikely]] return error(-at);
    if ((flags & kOCreat) && (flags & kOExcl)) return error(kEexist);
    const bool no_follow = flags & (arch == UserArch::AArch64 ? 0x8000u : 0x20000u);      // O_NOFOLLOW
    const int64_t fd = render_node_open(p, virtual_path.view(), flags, cloexec, flags & (arch == UserArch::AArch64 ? 0x4000u : 0x10000u), no_follow);
    return fd < 0 ? error(-fd) : uint64_t(fd);
  }
  if (InputNodeMeta input; const int64_t at = input_node_at(virtual_path.view(), &input, p.host().realtime_ns() / 1000000000ull)) {      // /dev/input (LinuxInput.hpp)
    if (at < 0) [[unlikely]] return error(-at);
    if ((flags & kOCreat) && (flags & kOExcl)) return error(kEexist);
    const int64_t fd = input_open(p, virtual_path.view(), flags, cloexec, flags & (arch == UserArch::AArch64 ? 0x4000u : 0x10000u));
    return fd < 0 ? error(-fd) : uint64_t(fd);
  }
  const DescriptorKind device = files.device_at(virtual_path.view());
  if (device != DescriptorKind::Closed) {
    const int64_t fd = device == DescriptorKind::ConsoleOutput ? files.duplicate(1, 0) : files.open_device(device);
    if (fd < 0) [[unlikely]] return error(kEmfile);
    files.set_close_on_exec(static_cast<uint64_t>(fd), cloexec);
    return static_cast<uint64_t>(fd);
  }
  const uint64_t access = flags & kOAccMode;
  {
    // A named pipe: an end of its pipe (Fifo.hpp), not a file.
    DirectoryEntry entry;
    String host(files.allocator());
    if (files.stat(virtual_path.view(), &entry) == Status::Ok && entry.type == NodeType::File && files.host_path_of(virtual_path.view(), &host) &&
        is_fifo_node(host.view(), entry)) {
      if ((flags & kOCreat) && (flags & kOExcl)) return error(kEexist);
      if (flags & (arch == UserArch::AArch64 ? 0x4000u : 0x10000u)) [[unlikely]] return error(kEnotdir);
      if (access == kOAccMode) [[unlikely]] return error(kEinval);
      return fifo_open(p, host.view(), access != kOWrite, access != 0, (flags & kONonBlock) != 0, cloexec);
    }
  }
  OpenFlags f;
  f.read = access != kOWrite;
  f.write = access == kOWrite || access == kORdWr;
  f.create = flags & kOCreat;
  f.exclusive = flags & kOExcl;
  f.truncate = (flags & kOTrunc) && f.write;
  f.append = flags & kOAppend;
  f.must_be_directory = flags & (arch == UserArch::AArch64 ? 0x4000u : 0x10000u);      // O_DIRECTORY (AArch64 has its own value; the generic ABIs of x86-64, RISC-V and LoongArch share one)
  // (for the watchers: was it there before? Only asked when somebody watches and the call may make or empty it.)
  bool was_there = true;
  ObjectManager* objects = system_objects();
  const bool watched = objects && objects->any_watches() && (f.create || f.truncate);
  if (watched) {
    DirectoryEntry before;
    was_there = files.stat(virtual_path.view(), &before) == Status::Ok;
  }
  uint32_t slot = 0;
  const Status status = files.open(virtual_path.view(), f, &slot);
  if (status == Status::OutOfMemory && files.free_slot(0) < 0) [[unlikely]] return error(kEmfile);
  if (status != Status::Ok) [[unlikely]] return errno_of(status);
  files.set_close_on_exec(slot, cloexec);
  if (watched && !was_there) entry_changed(p, virtual_path.view(), 1, false);
  else if (watched && f.truncate) entry_changed(p, virtual_path.view(), 3, false);
  return slot;
}

namespace {

// Moves bytes from a file (or device) to the program, in pieces.
uint64_t read_from(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, bool positional, uint64_t offset) {
  if (count > kMaxIoBytes) count = kMaxIoBytes;
  ProcessFiles& files = p.files();
  if (uint64_t result = 0; render_node_read(p, fd, buffer, count, &result)) return result;      // (the render node's events; nothing to read in a dma-buf or sync_file)
  switch (files.kind(fd)) {
    case DescriptorKind::Closed: return error(kEbadf);
    case DescriptorKind::ConsoleInput: {
      if (positional) return error(kEspipe);
      bool faulted = false;
      const uint64_t got = copy_console_to_user(p, buffer, count, &faulted);
      return faulted ? error(kEfault) : got;
    }
    case DescriptorKind::ConsoleOutput:
    case DescriptorKind::ConsoleError: return error(kEbadf);
    case DescriptorKind::Directory: return error(kEisdir);
    case DescriptorKind::Dxg: return error(kEinval);      // (only ioctl)
    case DescriptorKind::InputDevice: return positional ? error(kEspipe) : input_read(p, fd, buffer, count);
    case DescriptorKind::UnixSocket: return positional ? error(kEspipe) : socket_read(p, fd, buffer, count);
    case DescriptorKind::Socket: return positional ? error(kEspipe) : inet_recvfrom(p, fd, buffer, count, 0, 0, 0);
    case DescriptorKind::Null: return 0;
    case DescriptorKind::Zero:
    case DescriptorKind::Random: {
      uint8_t chunk[kChunk];
      uint64_t done = 0;
      while (done < count) {
        const uint64_t n = count - done < sizeof(chunk) ? count - done : sizeof(chunk);
        if (files.kind(fd) == DescriptorKind::Random) {
          if (!p.host().random_bytes(ByteView(chunk, n))) return done ? done : error(kEio);
        } else {
          ByteView(chunk, n).fill(0);
        }
        if (!p.write_user(buffer + done, ConstByteView(chunk, n))) return done ? done : error(kEfault);
        done += n;
      }
      return done;
    }
    default: break;
  }
  OpenObject& object = *files.object(fd);
  uint64_t at = positional ? offset : object.position, done = 0;
  uint8_t chunk[kChunk];
  while (done < count) {
    const uint64_t n = count - done < sizeof(chunk) ? count - done : sizeof(chunk);
    uint64_t got = 0;
    const Status status = files.read(object, at, ByteView(chunk, n), &got);
    if (status != Status::Ok) return done ? done : (status == Status::AccessDenied ? error(kEbadf) : errno_of(status));      // not opened for reading: EBADF
    if (got == 0) break;
    if (!p.write_user(buffer + done, ConstByteView(chunk, got))) return done ? done : error(kEfault);
    done += got;
    at += got;
    if (got < n) break;
  }
  if (!positional) object.position = at;
  return done;
}

uint64_t write_to(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, bool positional, uint64_t offset) {
  if (count > kMaxIoBytes) count = kMaxIoBytes;
  ProcessFiles& files = p.files();
  switch (files.kind(fd)) {
    case DescriptorKind::Closed:
    case DescriptorKind::ConsoleInput: return error(kEbadf);
    case DescriptorKind::ConsoleOutput:
    case DescriptorKind::ConsoleError: {
      if (positional) return error(kEspipe);
      bool faulted = false;
      const uint64_t done = copy_user_to_console(p, files.kind(fd) == DescriptorKind::ConsoleError ? 2 : 1, buffer, count, &faulted);
      return faulted && done == 0 ? error(kEfault) : done;
    }
    case DescriptorKind::Directory: return error(kEisdir);
    case DescriptorKind::Dxg: return error(kEinval);      // (only ioctl)
    case DescriptorKind::RenderNode: return files.object(fd) && files.object(fd)->writable ? error(kEinval) : error(kEbadf);      // (drm has no write)
    case DescriptorKind::InputDevice: return positional ? error(kEspipe) : input_write(p, fd, buffer, count);
    case DescriptorKind::UnixSocket: return positional ? error(kEspipe) : socket_write(p, fd, buffer, count);
    case DescriptorKind::Socket: return positional ? error(kEspipe) : inet_sendto(p, fd, buffer, count, 0, 0, 0);
    case DescriptorKind::Null:
    case DescriptorKind::Zero:
    case DescriptorKind::Random: return count;
    default: break;
  }
  OpenObject& object = *files.object(fd);
  if (!object.writable) [[unlikely]] return error(kEbadf);
  uint64_t at = positional ? offset : object.position, done = 0;
  uint8_t chunk[kChunk];
  while (done < count) {
    const uint64_t n = count - done < sizeof(chunk) ? count - done : sizeof(chunk);
    if (!p.read_user(buffer + done, ByteView(chunk, n))) return done ? done : error(kEfault);
    uint64_t wrote = 0;
    const Status status = files.write(object, at, ConstByteView(chunk, n), &wrote);
    done += wrote;
    at += wrote;
    if (status != Status::Ok) {
      if (!positional) object.position = at;
      if (done != 0) descriptor_written(p, fd);
      return done ? done : errno_of(status);
    }
    if (object.append && !positional) at = files.size_of(object);
  }
  if (!positional) object.position = object.append ? files.size_of(object) : at;
  if (done != 0) descriptor_written(p, fd);
  return done;
}

uint64_t vector_io(Process& p, uint64_t fd, uint64_t iov, uint64_t count, bool write) {
  if (count > kIovMax) [[unlikely]] return error(kEinval);
  if (p.descriptor(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (p.descriptor(fd) == DescriptorKind::UnixSocket || p.descriptor(fd) == DescriptorKind::Socket) return socket_vector_io(p, fd, iov, count, write);      // (one message is one readv(), not one per buffer)
  uint64_t total = 0;
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t base = 0, length = 0;
    if (iov > ~uint64_t{0} - i * 16 - 15) return total ? total : error(kEfault);
    if (!p.read_user_u64(iov + i * 16, &base) || !p.read_user_u64(iov + i * 16 + 8, &length)) return total ? total : error(kEfault);
    if (length > kMaxIoBytes - total) return total ? total : error(kEinval);
    const uint64_t result = write ? write_to(p, fd, base, length, false, 0) : read_from(p, fd, base, length, false, 0);
    if (int64_t(result) < 0) return total ? total : result;
    total += result;
    if (result < length) break;      // a short transfer ends the call
  }
  return total;
}

}  // namespace

uint64_t sys_read(Process& p, uint64_t fd, uint64_t buffer, uint64_t count) { return read_from(p, fd, buffer, count, false, 0); }
uint64_t sys_write(Process& p, uint64_t fd, uint64_t buffer, uint64_t count) { return write_to(p, fd, buffer, count, false, 0); }
uint64_t sys_pread(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, uint64_t offset) {
  if (int64_t(offset) < 0) [[unlikely]] return error(kEinval);
  return read_from(p, fd, buffer, count, true, offset);
}
uint64_t sys_pwrite(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, uint64_t offset) {
  if (int64_t(offset) < 0) [[unlikely]] return error(kEinval);
  return write_to(p, fd, buffer, count, true, offset);
}
uint64_t sys_readv(Process& p, uint64_t fd, uint64_t iov, uint64_t count) { return vector_io(p, fd, iov, count, false); }
uint64_t sys_writev(Process& p, uint64_t fd, uint64_t iov, uint64_t count) { return vector_io(p, fd, iov, count, true); }

uint64_t sys_lseek(Process& p, uint64_t fd, uint64_t offset, uint64_t whence) {
  ProcessFiles& files = p.files();
  const DescriptorKind kind = files.kind(fd);
  if (kind == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (kind == DescriptorKind::Null || kind == DescriptorKind::Zero || kind == DescriptorKind::Random) return 0;
  if (uint64_t result = 0; render_node_seek(p, fd, int64_t(offset), whence, &result)) return result;      // (the render node, a dma-buf, a sync_file)
  if (kind != DescriptorKind::File && kind != DescriptorKind::Directory) return error(kEspipe);
  OpenObject& object = *files.object(fd);
  if (kind == DescriptorKind::Directory) {
    if (whence > 1 || offset != 0) [[unlikely]] return error(kEinval);
    files.rewind(object);
    return 0;
  }
  int64_t base = 0;
  if (whence == 1) base = static_cast<int64_t>(object.position);
  else if (whence == 2) base = static_cast<int64_t>(files.size_of(object));
  else if (whence != 0) [[unlikely]] return error(kEinval);
  const int64_t delta = static_cast<int64_t>(offset);
  if ((delta > 0 && base > INT64_MAX - delta) || (delta < 0 && base < -delta)) [[unlikely]] return error(delta < 0 ? kEinval : kEfbig);
  object.position = static_cast<uint64_t>(base + delta);
  return object.position;
}

uint64_t sys_fstat(Process& p, UserArch arch, uint64_t fd, uint64_t buffer) {
  Meta m;
  const int64_t r = meta_of_fd(p, fd, &m);
  return r < 0 ? error(-r) : write_stat(p, arch, m, buffer);
}

uint64_t sys_statat(Process& p, UserArch arch, uint64_t dirfd, uint64_t path, uint64_t buffer, uint64_t flags) {
  Meta m;
  if (flags & kAtEmptyPath) {
    uint8_t first = 1;
    if (path == 0 || (p.read_user(path, ByteView(&first, 1)) && first == 0)) return sys_fstat(p, arch, dirfd, buffer);
  }
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const bool no_follow = flags & kAtSymlinkNofollow;
  const int64_t r = no_follow ? resolve_raw(p, dirfd, path, false, &virtual_path) : resolve_at(p, dirfd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  if (RenderNodeMeta node; const int64_t at = render_node_at(virtual_path.view(), no_follow, &node))      // /dev/dri and /sys (LinuxRenderNode.hpp)
    return at < 0 ? error(-at) : write_stat(p, arch, render_meta(node), buffer);
  if (no_follow && link_meta(p, virtual_path.view(), &m)) return write_stat(p, arch, m, buffer);
  if (no_follow && follow_proc_self(p, &virtual_path) < 0) return error(kEnoent);
  if (InputNodeMeta input; const int64_t at = input_node_at(virtual_path.view(), &input, p.host().realtime_ns() / 1000000000ull))
    return at < 0 ? error(-at) : write_stat(p, arch, input_meta(input), buffer);
  const DescriptorKind device = files.device_at(virtual_path.view());
  if (device != DescriptorKind::Closed) return write_stat(p, arch, device_meta(kSIfChr | 0666, 3), buffer);
  DirectoryEntry entry;
  const Status status = files.stat(virtual_path.view(), &entry);
  if (status != Status::Ok) [[unlikely]] return errno_of(status);
  Meta meta = meta_of(entry, virtual_path.view());
  mark_socket(p, virtual_path.view(), entry, &meta);
  return write_stat(p, arch, meta, buffer);
}

uint64_t sys_statx(Process& p, uint64_t dirfd, uint64_t path, uint64_t flags, uint64_t mask, uint64_t buffer) {
  (void)mask;
  Meta m;
  ProcessFiles& files = p.files();
  uint8_t first = 1;
  if ((flags & kAtEmptyPath) && (path == 0 || (p.read_user(path, ByteView(&first, 1)) && first == 0))) {
    const int64_t r = meta_of_fd(p, dirfd, &m);
    if (r < 0) [[unlikely]] return error(-r);
  } else {
    if (!files.attached()) return error(kEnoent);
    String virtual_path(files.allocator());
    const bool no_follow = flags & kAtSymlinkNofollow;
    const int64_t r = no_follow ? resolve_raw(p, dirfd, path, false, &virtual_path) : resolve_at(p, dirfd, path, false, &virtual_path);
    if (r < 0) [[unlikely]] return error(-r);
    DirectoryEntry entry;
    const DescriptorKind device = files.device_at(virtual_path.view());
    if (RenderNodeMeta node; const int64_t at = render_node_at(virtual_path.view(), no_follow, &node)) {      // /dev/dri and /sys
      if (at < 0) [[unlikely]] return error(-at);
      m = render_meta(node);
    } else if (no_follow && link_meta(p, virtual_path.view(), &m)) {
      // (a link: m is set)
    } else if (no_follow && follow_proc_self(p, &virtual_path) < 0) {
      return error(kEnoent);
    } else if (InputNodeMeta input; const int64_t at = input_node_at(virtual_path.view(), &input, p.host().realtime_ns() / 1000000000ull)) {
      if (at < 0) [[unlikely]] return error(-at);
      m = input_meta(input);
    } else if (device != DescriptorKind::Closed) {
      m = device_meta(kSIfChr | 0666, 3);
    } else {
      const Status status = files.stat(virtual_path.view(), &entry);
      if (status != Status::Ok) [[unlikely]] return errno_of(status);
      m = meta_of(entry, virtual_path.view());
      mark_socket(p, virtual_path.view(), entry, &m);
    }
  }
  uint8_t out[256] = {};
  ByteView v(out, sizeof(out));
  put(v, 0, 0x7FF, 4);              // stx_mask: the basic statistics
  put(v, 4, 4096, 4);               // stx_blksize
  put(v, 16, 1, 4);                 // stx_nlink
  put(v, 28, m.mode, 2);
  put(v, 32, m.ino, 8);
  put(v, 40, m.size, 8);
  put(v, 48, (m.size + 511) / 512, 8);
  put(v, 64, m.modified, 8);        // stx_atime.tv_sec
  put(v, 96, m.created, 8);         // stx_ctime
  put(v, 112, m.modified, 8);       // stx_mtime
  put(v, 128, ((m.rdev >> 8) & 0xFFF) | ((m.rdev >> 32) & ~uint64_t{0xFFF}), 4);      // stx_rdev_major (glibc's major() of st_rdev)
  put(v, 132, (m.rdev & 0xFF) | ((m.rdev >> 12) & ~uint64_t{0xFF}), 4);              // stx_rdev_minor
  return p.write_user(buffer, ConstByteView(out, sizeof(out))) ? 0 : error(kEfault);
}

namespace {
// A listed name the manager remembers as a FIFO (a file system without FIFO nodes)?
bool fifo_listed(Process& p, const OpenObject& directory, const DirectoryEntry& entry) {
  if (entry.type != NodeType::File) return false;
  UnixSocketManager* m = system_unix_sockets();
  if (!m || !m->has_fifo_marks()) return false;
  String path(p.files().allocator()), host(p.files().allocator());
  if (!path.assign(directory.path.view()) || (!path.view().ends_with('/') && !path.append("/")) || !path.append(entry.name.view())) [[unlikely]] return false;
  return p.files().host_path_of(path.view(), &host) && is_fifo_node(host.view(), entry);
}
}  // namespace

namespace {
// getdents64 and the older getdents: the same entries in two layouts. linux_dirent64 has the type before the name (ino 8, off 8, reclen 2, type 1, name);
// linux_dirent has no room for it there (ino 8, off 8, reclen 2, name) and keeps it in the record's last byte.
uint64_t read_entries(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, bool old_layout) {
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (files.kind(fd) != DescriptorKind::Directory) [[unlikely]] return error(kEnotdir);
  OpenObject& object = *files.object(fd);
  uint64_t used = 0;
  for (;;) {
    DirectoryEntry entry;
    const Status status = files.next_entry(object, &entry);
    if (status == Status::EndOfDirectory) break;
    if (status != Status::Ok) return used ? used : errno_of(status);
    const StringView name = entry.name.view();
    const uint64_t name_at = old_layout ? 18 : 19;
    const uint64_t length = (name_at + name.size() + 1 + (old_layout ? 1 : 0) + 7) & ~uint64_t{7};
    if (length > count - used) {
      object.pending = entry;
      object.has_pending = true;
      if (used == 0) [[unlikely]] return error(kEinval);      // not even one entry fits
      break;
    }
    uint8_t record[512] = {};
    ByteView v(record, sizeof(record));
    put(v, 0, fnv(name), 8);                       // d_ino
    put(v, 8, ++object.directory_index, 8);        // d_off: where the next call resumes
    put(v, 16, length, 2);                         // d_reclen
    v[18] = entry.type == NodeType::Directory ? 4 : 8;      // DT_DIR / DT_REG
    switch (entry.special) {
      case filesystem::SpecialNode::Fifo: v[18] = 1; break;           // DT_FIFO
      case filesystem::SpecialNode::Socket: v[18] = 12; break;        // DT_SOCK
      case filesystem::SpecialNode::CharDevice: v[18] = 2; break;     // DT_CHR
      case filesystem::SpecialNode::BlockDevice: v[18] = 6; break;    // DT_BLK
      case filesystem::SpecialNode::None: if (fifo_listed(p, object, entry)) v[18] = 1; break;
    }
    if (entry.is_symlink && entry.special == filesystem::SpecialNode::None && v[18] != 1) v[18] = 10;      // DT_LNK
    if (old_layout) {
      v[length - 1] = v[18];
      v[18] = 0;
    }
    for (uint64_t i = 0; i < name.size(); ++i) v[name_at + i] = static_cast<uint8_t>(name[i]);
    if (!p.write_user(buffer + used, ConstByteView(record, length))) return used ? used : error(kEfault);
    used += length;
  }
  return used;
}
}  // namespace

uint64_t sys_getdents64(Process& p, uint64_t fd, uint64_t buffer, uint64_t count) { return read_entries(p, fd, buffer, count, false); }
uint64_t sys_getdents(Process& p, uint64_t fd, uint64_t buffer, uint64_t count) { return read_entries(p, fd, buffer, count, true); }

uint64_t sys_mkdirat(Process& p, uint64_t dirfd, uint64_t path) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, dirfd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  if (virtual_path.view() == StringView("/") || files.device_at(virtual_path.view()) != DescriptorKind::Closed) return error(kEexist);
  const Status made = files.make_directory(virtual_path.view());
  if (made == Status::Ok) entry_changed(p, virtual_path.view(), 1, true);
  return errno_of_or_zero(made);
}

// mknodat(dirfd, path, mode, dev) / mknod(path, mode, dev); mkfifo() is mknodat with S_IFIFO. A FIFO is a real node where the file system has them, else an
// empty file remembered as one (Fifo.hpp); a regular file (type 0 or S_IFREG) is made empty; a socket's node is made where the file system has those (else
// EPERM, as are devices: no device numbers here). The permission bits are not kept (no file modes yet).
uint64_t sys_mknodat(Process& p, uint64_t dirfd, uint64_t path, uint64_t mode, uint64_t device) {
  (void)device;
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, dirfd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  if (virtual_path.view() == StringView("/") || files.device_at(virtual_path.view()) != DescriptorKind::Closed) return error(kEexist);
  const uint32_t type = uint32_t(mode) & kSIfMt;
  if (type != 0 && type != kSIfReg && type != kSIfIfo && type != kSIfSock && type != kSIfChr && type != kSIfBlk) [[unlikely]] return error(kEinval);
  if (type == kSIfChr || type == kSIfBlk) [[unlikely]] return error(kEperm);
  DirectoryEntry entry;
  if (files.stat(virtual_path.view(), &entry) == Status::Ok) return error(kEexist);
  String host(files.allocator());
  filesystem::IFileSystem* fs = files.file_system();
  if (!fs || !files.host_path_of(virtual_path.view(), &host)) [[unlikely]] return error(kEnomem);
  Status made;
  if (type == kSIfIfo) {
    made = make_fifo_node(*fs, host.view());
  } else if (type == kSIfSock) {
    made = fs->create_special(host.view(), filesystem::SpecialNode::Socket);
    if (made == Status::Unsupported) [[unlikely]] return error(kEperm);
  } else {
    UniquePointer<filesystem::IFile> file;      // (a regular file: made empty)
    made = fs->open_file(host.view(), filesystem::OpenMode::CreateOrOpen, &file);
  }
  if (made == Status::Ok) entry_changed(p, virtual_path.view(), 1, false);
  return errno_of_or_zero(made);
}

uint64_t sys_unlinkat(Process& p, uint64_t dirfd, uint64_t path, uint64_t flags) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, dirfd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  DirectoryEntry entry;
  const Status found = files.stat(virtual_path.view(), &entry);
  if (found != Status::Ok) [[unlikely]] return errno_of(found);
  const bool directory = entry.type == NodeType::Directory;
  if ((flags & kAtRemoveDir) && !directory) [[unlikely]] return error(kEnotdir);
  if (!(flags & kAtRemoveDir) && directory) [[unlikely]] return error(kEisdir);
  if (virtual_path.view() == StringView("/")) return error(kEbusy);
  const Status removed = files.remove(virtual_path.view());
  if (removed == Status::Ok) entry_changed(p, virtual_path.view(), 2, directory);
  return errno_of_or_zero(removed);
}

uint64_t sys_renameat(Process& p, uint64_t old_dirfd, uint64_t old_path, uint64_t new_dirfd, uint64_t new_path, uint64_t flags) {
  constexpr uint64_t kRenameNoreplace = 1;      // (RENAME_EXCHANGE 2 and RENAME_WHITEOUT 4 need what no file system here has: EINVAL, as Linux answers for one that cannot)
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  if (flags & ~kRenameNoreplace) [[unlikely]] return error(kEinval);
  String from(files.allocator()), to(files.allocator());
  int64_t r = resolve_at(p, old_dirfd, old_path, false, &from);
  if (r >= 0) r = resolve_at(p, new_dirfd, new_path, false, &to);
  if (r < 0) [[unlikely]] return error(-r);
  DirectoryEntry source, target;
  const Status found = files.stat(from.view(), &source);
  if (found != Status::Ok) [[unlikely]] return errno_of(found);
  if (from.view() == to.view()) return (flags & kRenameNoreplace) ? error(kEexist) : 0;
  // POSIX replaces an existing target (a file by a file, an empty directory by a directory).
  if (files.stat(to.view(), &target) == Status::Ok) {
    if (flags & kRenameNoreplace) return error(kEexist);
    if (source.type == NodeType::Directory && target.type != NodeType::Directory) [[unlikely]] return error(kEnotdir);
    if (source.type != NodeType::Directory && target.type == NodeType::Directory) [[unlikely]] return error(kEisdir);
    const Status removed = files.remove(to.view());
    if (removed != Status::Ok) [[unlikely]] return errno_of(removed);
  }
  const Status renamed = files.rename(from.view(), to.view());
  if (renamed == Status::Ok) entry_renamed(p, from.view(), to.view(), source.type == NodeType::Directory);
  return errno_of_or_zero(renamed);
}

uint64_t sys_getcwd(Process& p, uint64_t buffer, uint64_t size) {
  const StringView cwd = p.files().cwd();
  if (size < cwd.size() + 1) [[unlikely]] return error(kErange);
  uint8_t text[kMaxPath + 1];
  for (uint64_t i = 0; i < cwd.size(); ++i) text[i] = static_cast<uint8_t>(cwd[i]);
  text[cwd.size()] = 0;
  return p.write_user(buffer, ConstByteView(text, cwd.size() + 1)) ? cwd.size() + 1 : error(kEfault);
}

uint64_t sys_chdir(Process& p, uint64_t path) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, kAtFdCwd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  return errno_of_or_zero(files.change_directory(virtual_path.view()));
}

uint64_t sys_fchdir(Process& p, uint64_t fd) {
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (files.kind(fd) != DescriptorKind::Directory) [[unlikely]] return error(kEnotdir);
  String path(files.allocator());
  path.assign(files.object(fd)->path.view());
  return errno_of_or_zero(files.change_directory(path.view()));
}

uint64_t sys_faccessat(Process& p, uint64_t dirfd, uint64_t path, uint64_t mode) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, dirfd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  if (RenderNodeMeta node; const int64_t at = render_node_at(virtual_path.view(), false, &node)) {      // /dev/dri and /sys: by the node's permission bits
    if (at < 0) [[unlikely]] return error(-at);
    const bool root = p.linux_state().effective_user == 0;
    const uint32_t bits = root ? 6u | ((node.mode & 0111) ? 1u : 0u) : node.mode & 7u;      // (the system's user may read and write anything, run what anyone may)
    return (mode & 7 & ~bits) ? error(kEacces) : 0;
  }
  if (files.device_at(virtual_path.view()) != DescriptorKind::Closed) return 0;
  if (InputNodeMeta input; const int64_t at = input_node_at(virtual_path.view(), &input, 0)) return at < 0 ? error(-at) : 0;
  DirectoryEntry entry;
  const Status status = files.stat(virtual_path.view(), &entry);
  if (status != Status::Ok) [[unlikely]] return errno_of(status);
  if ((mode & 2) && entry.read_only) [[unlikely]] return error(kEacces);
  return 0;
}

uint64_t sys_truncate(Process& p, uint64_t path, uint64_t length) {
  if (int64_t(length) < 0) [[unlikely]] return error(kEinval);
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, kAtFdCwd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  OpenFlags f;
  f.write = true;
  uint32_t slot = 0;
  const Status opened = files.open(virtual_path.view(), f, &slot);
  if (opened != Status::Ok) [[unlikely]] return errno_of(opened);
  const Status status = files.resize(*files.object(slot), length);
  files.close(slot);
  if (status == Status::Ok) entry_changed(p, virtual_path.view(), 3, false);
  return errno_of_or_zero(status);
}

uint64_t sys_ftruncate(Process& p, uint64_t fd, uint64_t length) {
  if (int64_t(length) < 0) [[unlikely]] return error(kEinval);
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (files.kind(fd) != DescriptorKind::File) [[unlikely]] return error(kEinval);
  OpenObject& object = *files.object(fd);
  if (!object.writable) [[unlikely]] return error(kEinval);
  const Status status = files.resize(object, length);
  if (object.memory && status == Status::AccessDenied) [[unlikely]] return error(kEperm);      // (a seal forbids it)
  if (status == Status::Ok) descriptor_written(p, fd);
  return errno_of_or_zero(status);
}

// memfd_create(name, flags): a file in memory (MemoryFile.hpp), named "memfd:<name>" in /proc's style; MFD_CLOEXEC 1, MFD_ALLOW_SEALING 2 (hugetlb and the
// exec flags are refused).
uint64_t sys_memfd_create(Process& p, uint64_t name, uint64_t flags) {
  constexpr uint64_t kCloexec = 1, kAllowSealing = 2, kNoexecSeal = 8, kExec = 0x10;
  if (flags & ~(kCloexec | kAllowSealing | kNoexecSeal | kExec)) [[unlikely]] return error(kEinval);
  char text[250] = {};
  uint64_t length = 0;
  for (; length < sizeof(text) - 1; ++length) {      // (the name is up to 249 bytes, as on Linux)
    uint8_t c = 0;
    if (!p.read_user(name + length, ByteView(&c, 1))) [[unlikely]] return error(kEfault);
    if (c == 0) break;
    text[length] = static_cast<char>(c);
  }
  if (length == sizeof(text) - 1) [[unlikely]] return error(kEinval);
  ProcessFiles& files = p.files();
  // the bytes outlive the process when they are passed on (SCM_RIGHTS): they come from the system's allocator when there is one
  ObjectManager* objects = system_objects();
  allocators::IAllocator& allocator = objects && objects->allocator() ? *objects->allocator() : files.allocator();
  SharedPointer<OpenObject> object = SharedPointer<OpenObject>::make(allocator, allocator);
  if (!object) [[unlikely]] return error(kEnomem);
  UniquePointer<MemoryFile> file = UniquePointer<MemoryFile>::make(allocator, allocator, (flags & kAllowSealing) != 0);
  if (!file || !object->path.append("/memfd:") || !object->path.append(StringView(text, length))) [[unlikely]] return error(kEnomem);
  object->memory = file.get();
  object->file = util::move(file);
  object->readable = object->writable = true;
  const int64_t fd = files.install(DescriptorKind::File, object, 0);
  if (fd < 0) [[unlikely]] return error(kEmfile);
  files.set_close_on_exec(uint64_t(fd), (flags & kCloexec) != 0);
  return uint64_t(fd);
}

// fallocate(fd, mode, offset, length): makes room in a file in memory (mode 0); other files and modes are not supported (glibc's posix_fallocate then
// writes the zeros itself).
uint64_t sys_fallocate(Process& p, uint64_t fd, uint64_t mode, uint64_t offset, uint64_t length) {
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  OpenObject* object = files.object(fd);
  if (int64_t(offset) < 0 || int64_t(length) <= 0) [[unlikely]] return error(kEinval);
  if (!object || !object->memory || mode != 0) [[unlikely]] return error(kEopnotsupp);
  if (!object->writable) [[unlikely]] return error(kEbadf);
  const Status status = object->memory->allocate(offset, length);
  return status == Status::AccessDenied ? error(kEperm) : errno_of_or_zero(status);      // (a seal forbids growing)
}

uint64_t sys_fsync(Process& p, uint64_t fd) {
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (files.kind(fd) != DescriptorKind::File) return 0;
  return errno_of_or_zero(files.flush(*files.object(fd)));
}

namespace {
// Linux's numbers for the kinds of file system (statfs.f_type); what has no number of its own is given ramfs's.
constexpr uint64_t kMagicRamfs = 0x858458F6u, kMagicTmpfs = 0x01021994u, kMagicExt = 0xEF53u, kMagicMsdos = 0x4D44u, kMagicNtfs = 0x5346544Eu, kMagicIso = 0x9660u,
                   kMagicSquash = 0x73717368u, kMagicBefs = 0x42465331u, kMagicDevpts = 0x1CD1u, kMagicPipefs = 0x50495045u, kMagicSockfs = 0x534F434Bu;
constexpr uint64_t kStatfsBytes = 120, kStatfsBlock = 4096;

uint64_t magic_of(StringView type) {
  if (type.starts_with("ext")) return kMagicExt;
  if (type.starts_with("FAT")) return kMagicMsdos;
  if (type.equals("NTFS")) return kMagicNtfs;
  if (type.equals("iso9660")) return kMagicIso;
  if (type.equals("squashfs") || type.equals("dwarfs")) return kMagicSquash;
  if (type.equals("BeFS")) return kMagicBefs;
  return kMagicRamfs;
}

// struct statfs: f_type, f_bsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree (8 bytes each), f_fsid (8), f_namelen, f_frsize, f_flags, 32 spare bytes.
// A volume without a limit (a RAM file system) is shown as 64 GiB, all free, so that a program that asks whether there is room is told yes.
uint64_t write_statfs(Process& p, uint64_t magic, const filesystem::FileSystemInfo* info, uint64_t buffer) {
  uint8_t raw[kStatfsBytes] = {};
  ByteView out(raw, sizeof(raw));
  uint64_t blocks = 0, free_blocks = 0;
  if (info) {
    const bool unbounded = info->total_bytes == 0 && !info->read_only;
    blocks = unbounded ? (uint64_t{64} << 30) / kStatfsBlock : info->total_bytes / kStatfsBlock;
    // free_bytes 0 on a volume that can be written is "not counted" (a big FAT is not scanned for it): shown as all free rather than as a full disk, which would
    // make programs refuse to save; a write on a disk that is full still fails with ENOSPC.
    const bool unknown = !info->read_only && info->free_bytes == 0;
    free_blocks = unbounded || unknown ? blocks : info->free_bytes / kStatfsBlock;
    if (free_blocks > blocks) free_blocks = blocks;
  }
  put(out, 0, magic, 8);
  put(out, 8, kStatfsBlock, 8);
  put(out, 16, blocks, 8);
  put(out, 24, free_blocks, 8);
  put(out, 32, free_blocks, 8);
  put(out, 64, 255, 8);                 // f_namelen
  put(out, 72, kStatfsBlock, 8);        // f_frsize
  put(out, 80, info && info->read_only ? 1 : 0, 8);      // f_flags: ST_RDONLY
  return p.write_user(buffer, ConstByteView(raw, sizeof(raw))) ? 0 : error(kEfault);
}

uint64_t statfs_of_path(Process& p, StringView virtual_path, uint64_t buffer) {
  ProcessFiles& files = p.files();
  String host(files.allocator());
  if (!files.attached() || !files.host_path_of(virtual_path, &host)) return error(kEnoent);
  const filesystem::FileSystemInfo info = files.file_system()->info_at(host.view());
  return write_statfs(p, magic_of(info.type_name.view()), &info, buffer);
}
}  // namespace

uint64_t sys_statfs(Process& p, uint64_t path, uint64_t buffer) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String virtual_path(files.allocator());
  const int64_t r = resolve_at(p, kAtFdCwd, path, false, &virtual_path);
  if (r < 0) [[unlikely]] return error(-r);
  if (files.device_at(virtual_path.view()) != DescriptorKind::Closed) return write_statfs(p, kMagicTmpfs, nullptr, buffer);      // (/dev)
  DirectoryEntry entry;
  const Status status = files.stat(virtual_path.view(), &entry);
  if (status != Status::Ok) [[unlikely]] return errno_of(status);
  return statfs_of_path(p, virtual_path.view(), buffer);
}

uint64_t sys_fstatfs(Process& p, uint64_t fd, uint64_t buffer) {
  ProcessFiles& files = p.files();
  switch (files.kind(fd)) {
    case DescriptorKind::Closed: return error(kEbadf);
    case DescriptorKind::ConsoleInput:
    case DescriptorKind::ConsoleOutput:
    case DescriptorKind::ConsoleError: return write_statfs(p, kMagicDevpts, nullptr, buffer);
    case DescriptorKind::UnixSocket: return write_statfs(p, is_pipe_descriptor(p, fd) ? kMagicPipefs : kMagicSockfs, nullptr, buffer);
    case DescriptorKind::File:
    case DescriptorKind::Directory: {
      const OpenObject* object = files.object(fd);
      if (object && !object->anonymous() && !object->path.empty()) return statfs_of_path(p, object->path.view(), buffer);
      break;
    }
    default: break;
  }
  return write_statfs(p, kMagicTmpfs, nullptr, buffer);      // (a device, a file in memory, an event or timer descriptor)
}

uint64_t sys_linkat(Process& p, uint64_t old_dirfd, uint64_t old_path, uint64_t new_dirfd, uint64_t new_path, uint64_t flags) {
  constexpr uint64_t kAtSymlinkFollow = 0x400;
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  if (flags & ~(kAtSymlinkFollow | kAtEmptyPath)) [[unlikely]] return error(kEinval);
  String from(files.allocator()), to(files.allocator());
  uint8_t first = 1;
  if ((flags & kAtEmptyPath) && p.read_user(old_path, ByteView(&first, 1)) && first == 0) {      // the file of the descriptor itself
    if (files.kind(old_dirfd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
    const OpenObject* object = files.object(old_dirfd);
    if (files.kind(old_dirfd) == DescriptorKind::Directory) [[unlikely]] return error(kEperm);
    if (files.kind(old_dirfd) != DescriptorKind::File || !object || object->anonymous() || object->path.empty()) [[unlikely]] return error(kExdev);
    if (!from.assign(object->path.view())) [[unlikely]] return error(kEnomem);
  } else {
    const int64_t r = resolve_raw(p, old_dirfd, old_path, false, &from);
    if (r < 0) [[unlikely]] return error(-r);
    String target(files.allocator());
    const int64_t proc = (flags & kAtSymlinkFollow) ? proc_self_link(p, from.view(), &target) : 0;      // (/proc/self/fd/<n>: how a program names a descriptor's file)
    if (proc < 0) [[unlikely]] return error(-proc);
    if (proc > 0) {
      if (target.empty() || target.view()[0] != '/') [[unlikely]] return error(kExdev);      // (a pipe, a socket: nothing a name can be made for)
      if (!from.assign(target.view())) [[unlikely]] return error(kEnomem);
    } else if (follow_proc_self(p, &from) < 0) {
      return error(kEnoent);
    }
  }
  const int64_t r = resolve_at(p, new_dirfd, new_path, false, &to);
  if (r < 0) [[unlikely]] return error(-r);
  if (files.device_at(from.view()) != DescriptorKind::Closed) [[unlikely]] return error(kExdev);
  DirectoryEntry source, existing;
  const Status found = files.stat(from.view(), &source);
  if (found != Status::Ok) [[unlikely]] return errno_of(found);
  if (source.type == NodeType::Directory) [[unlikely]] return error(kEperm);
  if (files.stat(to.view(), &existing) == Status::Ok || files.stat_link(to.view(), &existing) == Status::Ok) return error(kEexist);
  const Status made = files.create_hard_link(from.view(), to.view());
  if (made == Status::Unsupported) [[unlikely]] return error(kEperm);      // (what Linux answers on a file system without hard links; programs then copy or rename)
  if (made == Status::Ok) entry_changed(p, to.view(), 1, false);
  return errno_of_or_zero(made);
}

uint64_t sys_flock(Process& p, uint64_t fd, uint64_t operation) {
  constexpr uint64_t kLockSh = 1, kLockEx = 2, kLockNb = 4, kLockUn = 8;
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  const uint64_t what = operation & ~kLockNb;
  if (what != kLockSh && what != kLockEx && what != kLockUn) [[unlikely]] return error(kEinval);
  // (Not held while it waits: an open file gives its locks up when its last descriptor is closed, which is told by nothing else holding it. Looked up again instead.)
  const OpenObject* const object = files.object(fd);
  ObjectManager* objects = system_objects();
  String path(files.allocator());
  // What has no name in the file system (a console, a pipe, a file in memory) can only be reached through this open file: its lock is always its own.
  const bool named = (files.kind(fd) == DescriptorKind::File || files.kind(fd) == DescriptorKind::Directory) && object && !object->anonymous() && !object->path.empty();
  if (!named || !objects || !files.host_path_of(object->path.view(), &path)) return 0;
  if (what == kLockUn) {
    objects->unlock_range(path.view(), object, 0, ObjectManager::kWholeFile);
    return 0;
  }
  ISystemSync& sync = objects->sync();
  for (;;) {
    sync.lock();
    const ObjectManager::LockResult result = objects->lock_whole_locked(path.view(), object, what == kLockEx);
    sync.unlock();
    if (result == ObjectManager::LockResult::Granted) return 0;
    if (result == ObjectManager::LockResult::Full) [[unlikely]] return error(kEnolck);
    if (operation & kLockNb) return error(kEagain);
    if (p.exited() || (p.runtime() && p.runtime()->interrupted()) || p.signal_interrupts()) return error(kEintr);
    p.block_sleep(2000000);      // (looked at again every 2 ms: a lock that is waited for is rare, and the wait must end when the program is stopped)
    if (files.object(fd) != object) [[unlikely]] return error(kEbadf);      // another thread closed the descriptor meanwhile
  }
}

uint64_t sys_dup(Process& p, uint64_t fd) {
  if (p.descriptor(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  const int64_t target = p.files().duplicate(fd, 0);
  if (target < 0) [[unlikely]] return error(kEmfile);
  descriptor_token_add(p.files().kind(fd), p.files().token(fd));      // (the copy holds a use of a shared object, like the original)
  return static_cast<uint64_t>(target);
}

uint64_t sys_dup3(Process& p, uint64_t old_fd, uint64_t new_fd, uint64_t flags) {
  if (p.descriptor(old_fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (new_fd >= ProcessFiles::kMaxDescriptors) [[unlikely]] return error(kEbadf);
  if (flags == ~uint64_t{0}) {      // dup2: the same descriptor is simply returned
    if (old_fd == new_fd) return new_fd;
    flags = 0;
  } else if (old_fd == new_fd || (flags & ~kOCloexec)) [[unlikely]] {
    return error(kEinval);
  }
  if (p.descriptor(new_fd) != DescriptorKind::Closed) p.close_descriptor(new_fd);      // (what was there goes, with its use of a shared object)
  p.files().duplicate_to(old_fd, new_fd);
  descriptor_token_add(p.files().kind(old_fd), p.files().token(old_fd));
  p.files().set_close_on_exec(new_fd, flags & kOCloexec);
  return new_fd;
}

namespace {
// fcntl record locks. struct flock (64-bit): l_type (2: F_RDLCK 0, F_WRLCK 1, F_UNLCK 2), l_whence (2), padding (4), l_start (8), l_len (8), l_pid (4).
// The classic ones belong to the process (every descriptor of the file shares them; they go when the process ends, not, as POSIX has it, with the first
// descriptor of the file it closes); the OFD ones to the open file. Kept in the system's table (ObjectManager::record_lock_locked), so every process sees them.
uint64_t record_lock(Process& p, uint64_t fd, uint64_t command, uint64_t argument) {
  constexpr uint64_t kFlockBytes = 32;
  const bool ofd = command >= 36, get = command == 5 || command == 36, wait = command == 7 || command == 38;
  ProcessFiles& files = p.files();
  uint8_t raw[kFlockBytes];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint16_t type = reader.le16(), whence = reader.le16();
  reader.skip(4);
  const int64_t start = int64_t(reader.le64()), length = int64_t(reader.le64());
  const uint32_t pid = reader.le32();
  if (type > 2) [[unlikely]] return error(kEinval);
  if (ofd && pid != 0) [[unlikely]] return error(kEinval);
  const OpenObject* const object = files.object(fd);
  int64_t base = 0;
  if (whence == 1) base = object ? int64_t(object->position) : 0;
  else if (whence == 2) base = object ? int64_t(files.size_of(*object)) : 0;
  else if (whence != 0) [[unlikely]] return error(kEinval);
  if ((start > 0 && base > INT64_MAX - start) || (start < 0 && base < -start)) [[unlikely]] return error(start < 0 ? kEinval : kEoverflow);
  int64_t first = base + start, count = length;
  if (count < 0) {      // (a negative length: the bytes before the start)
    if (count == INT64_MIN || first < -count) [[unlikely]] return error(kEinval);
    first += count;
    count = -count;
  }
  if (count > 0 && first > INT64_MAX - (count - 1)) [[unlikely]] return error(kEoverflow);
  const uint64_t bytes = count == 0 ? ObjectManager::kWholeFile : uint64_t(count);      // (0: to the end of the file, however long it gets)
  auto answer_unlocked = [&]() {
    const uint8_t unlocked[2] = {2, 0};
    return p.write_user(argument, ConstByteView(unlocked, sizeof(unlocked))) ? 0 : error(kEfault);
  };
  ObjectManager* objects = system_objects();
  String path(files.allocator());
  // What has no name in the file system (a console, a pipe, a file in memory) can only be reached through this descriptor's open file: nobody else could hold a lock.
  const bool named = (files.kind(fd) == DescriptorKind::File || files.kind(fd) == DescriptorKind::Directory) && object && !object->anonymous() && !object->path.empty();
  if (!named || !objects || !files.host_path_of(object->path.view(), &path)) return get ? answer_unlocked() : 0;
  if (!get && ((type == 0 && !object->readable) || (type == 1 && !object->writable))) [[unlikely]] return error(kEbadf);
  const void* const owner = ofd ? static_cast<const void*>(object) : static_cast<const void*>(&p.linux_state());
  const ObjectManager::RecordKind kind = type == 2 ? ObjectManager::RecordKind::Unlock : type == 1 ? ObjectManager::RecordKind::Exclusive : ObjectManager::RecordKind::Shared;
  ISystemSync& sync = objects->sync();
  for (;;) {
    ObjectManager::RecordLock blocker;
    sync.lock();
    const ObjectManager::LockResult result = objects->record_lock_locked(path.view(), owner, uint64_t(first), bytes, kind, get, &blocker);
    sync.unlock();
    if (get) {
      if (result != ObjectManager::LockResult::Conflict) return answer_unlocked();
      uint8_t out[kFlockBytes] = {};
      ByteWriter writer{ByteView(out, sizeof(out))};
      const bool to_end = blocker.length - 1 >= ~uint64_t{0} - blocker.offset || blocker.offset + blocker.length > uint64_t(INT64_MAX);
      writer.le16(blocker.exclusive ? 1 : 0);
      writer.le16(0);
      writer.le32(0);
      writer.le64(blocker.offset);
      writer.le64(to_end ? 0 : blocker.length);
      writer.le32(ofd ? 0xFFFFFFFFu : 0);      // (whose it is, is not kept: -1 as for an OFD lock, 0 for a process nobody can name)
      return p.write_user(argument, ConstByteView(out, sizeof(out))) ? 0 : error(kEfault);
    }
    if (result == ObjectManager::LockResult::Granted) return 0;
    if (result == ObjectManager::LockResult::Full) [[unlikely]] return error(kEnolck);
    if (!wait) return error(kEagain);
    if (p.exited() || (p.runtime() && p.runtime()->interrupted()) || p.signal_interrupts()) return error(kEintr);
    p.block_sleep(2000000);      // (looked at again every 2 ms, as flock does)
    if (files.object(fd) != object) [[unlikely]] return error(kEbadf);      // another thread closed the descriptor meanwhile
  }
}
}  // namespace

uint64_t sys_fcntl(Process& p, uint64_t fd, uint64_t command, uint64_t argument) {
  ProcessFiles& files = p.files();
  if (files.kind(fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  switch (command) {
    case 0:        // F_DUPFD
    case 1030: {   // F_DUPFD_CLOEXEC
      if (argument >= ProcessFiles::kMaxDescriptors) [[unlikely]] return error(kEinval);
      const int64_t target = files.duplicate(fd, argument);
      if (target < 0) [[unlikely]] return error(kEmfile);
      descriptor_token_add(files.kind(fd), files.token(fd));
      files.set_close_on_exec(static_cast<uint64_t>(target), command == 1030);
      return static_cast<uint64_t>(target);
    }
    case 1: return files.close_on_exec(fd) ? 1 : 0;      // F_GETFD: FD_CLOEXEC
    case 2: files.set_close_on_exec(fd, argument & 1); return 0;
    case 3: {      // F_GETFL
      if (files.kind(fd) == DescriptorKind::Socket) return kORdWr | (inet_non_blocking(p, fd) ? kONonBlock : 0);
      if (files.kind(fd) == DescriptorKind::UnixSocket) {
        const int fifo = fifo_access_mode(p, fd);
        return (fifo < 0 ? kORdWr : uint64_t(fifo)) | (socket_non_blocking(p, fd) ? kONonBlock : 0);
      }
      OpenObject* object = files.object(fd);
      if (!object) return files.kind(fd) == DescriptorKind::ConsoleInput ? 0 : kORdWr;
      return (object->readable && object->writable ? kORdWr : object->writable ? kOWrite : 0) | (object->append ? kOAppend : 0) |
             (files.kind(fd) == DescriptorKind::InputDevice && input_non_blocking(p, fd) ? kONonBlock : 0) |
             (render_node_non_blocking(p, fd) ? kONonBlock : 0);
    }
    case 4:        // F_SETFL: O_NONBLOCK of a socket; nothing else here can change
      if (files.kind(fd) == DescriptorKind::UnixSocket) set_socket_non_blocking(p, fd, (argument & kONonBlock) != 0);
      if (files.kind(fd) == DescriptorKind::Socket) set_inet_non_blocking(p, fd, (argument & kONonBlock) != 0);
      if (files.kind(fd) == DescriptorKind::InputDevice) set_input_non_blocking(p, fd, (argument & kONonBlock) != 0);
      set_render_node_non_blocking(p, fd, (argument & kONonBlock) != 0);
      return 0;
    case 1031:     // F_SETPIPE_SZ / F_GETPIPE_SZ: a pipe's buffer is always kFifoBytes
    case 1032:
      if (!is_pipe_descriptor(p, fd)) [[unlikely]] return error(kEbadf);
      if (command == 1031 && argument > UnixSocketManager::kFifoBytes) [[unlikely]] return error(kEperm);
      return UnixSocketManager::kFifoBytes;
    case 1033:     // F_ADD_SEALS / F_GET_SEALS: files in memory (memfd_create) only
    case 1034: {
      OpenObject* object = files.object(fd);
      if (!object || !object->memory) [[unlikely]] return error(kEinval);
      if (command == 1034) return object->memory->seals();
      if (!object->writable) [[unlikely]] return error(kEperm);
      return object->memory->add_seals(uint32_t(argument)) ? 0 : error(kEperm);
    }
    case 5: case 6: case 7:          // F_GETLK, F_SETLK, F_SETLKW: record locks of the process
    case 36: case 37: case 38:       // F_OFD_GETLK, F_OFD_SETLK, F_OFD_SETLKW: of the open file
      return record_lock(p, fd, command, argument);
    case 8: case 10: case 15: return 0;      // F_SETOWN, F_SETSIG, F_SETOWN_EX: nobody is sent a signal about a descriptor here
    case 9: case 11: return 0;               // F_GETOWN, F_GETSIG
    case 16: {                               // F_GETOWN_EX: nobody
      const uint8_t none[8] = {};
      return p.write_user(argument, ConstByteView(none, sizeof(none))) ? 0 : error(kEfault);
    }
    default: return error(kEinval);
  }
}

int64_t resolve_user_path(Process& p, uint64_t dirfd, uint64_t path, bool allow_empty, String* virtual_path) {
  if (!p.files().attached()) return -kEnoent;
  return resolve_at(p, dirfd, path, allow_empty, virtual_path);
}

uint64_t sys_readlinkat(Process& p, uint64_t dirfd, uint64_t path, uint64_t buffer, uint64_t size) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  if (int64_t(size) <= 0) [[unlikely]] return error(kEinval);
  String virtual_path(files.allocator()), target(files.allocator());
  const int64_t r = resolve_raw(p, dirfd, path, false, &virtual_path);
  if (r < 0) return error(-r);
  if (const int64_t node = render_node_link(virtual_path.view(), &target)) {      // /sys's links (LinuxRenderNode.hpp)
    if (node < 0) return error(-node);
    const uint64_t n = target.size() < size ? target.size() : size;
    return p.write_user(buffer, text_as_bytes(target.view().first(n))) ? n : error(kEfault);
  }
  const int64_t proc = proc_self_link(p, virtual_path.view(), &target);
  if (proc < 0) return error(-proc);
  if (proc == 0) {
    if (follow_proc_self(p, &virtual_path) < 0) return error(kEnoent);      // (a link inside /proc/self/cwd/...)
    const Status status = files.read_link(virtual_path.view(), &target);
    if (status != Status::Ok) {
      DirectoryEntry entry;
      const Status exists = files.stat(virtual_path.view(), &entry);
      return exists == Status::Ok ? error(kEinval) : errno_of(exists);      // (what exists but is no link: EINVAL)
    }
  }
  if (proc == 0 && !target.empty() && target.view()[0] == '/') {      // an absolute target is kept as a path of the OS's file system: the program sees its own tree's
    String inside(files.allocator());
    if (files.virtual_path_of_host(target.view(), &inside) && !target.assign(inside.view())) [[unlikely]] return error(kEnomem);
  }
  // The target, cut to the buffer, without a terminating NUL (as readlink does).
  const uint64_t n = target.size() < size ? target.size() : size;
  return p.write_user(buffer, text_as_bytes(target.view().first(n))) ? n : error(kEfault);
}

namespace {
DxgServiceHandler g_dxg_handler = nullptr;      // set once at boot, before any process runs (install_dxg)
DxgExportHandler g_dxg_export = nullptr;
DxgImportHandler g_dxg_import = nullptr;
DxgExportSyncHandler g_dxg_export_sync = nullptr;
DxgImportSyncHandler g_dxg_import_sync = nullptr;
GlRequestHandler g_gl_handler = nullptr;

void put_le32(uint8_t* at, uint32_t v) {
  for (int i = 0; i < 4; ++i) at[i] = uint8_t(v >> (8 * i));
}

// TCOS_DXG_IOCTL_EXPORT: a descriptor (a File-kind object whose file is a DxgBufferFile) for an allocation's export.
uint64_t dxg_export(Process& p, uint64_t argument) {
  uint8_t raw[16];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint32_t allocation = reader.le32(), flags = reader.le32();
  if (flags & ~uint32_t(TCOS_DXG_EXPORT_CLOEXEC)) [[unlikely]] return error(kEinval);
  if (!g_dxg_export) [[unlikely]] return error(kEnodev);
  SharedPointer<dxgk::ExportedAllocation> exported;
  uint64_t bytes = 0;
  uint32_t status = 0;
  if (!g_dxg_export(p, allocation, &exported, &bytes, &status)) [[unlikely]] return error(kEnodev);
  int64_t fd = -1;
  if (exported) {
    // (the object outlives the process when it is passed on: it comes from the system's allocator when there is one, as a memfd's does)
    ProcessFiles& files = p.files();
    ObjectManager* objects = system_objects();
    allocators::IAllocator& allocator = objects && objects->allocator() ? *objects->allocator() : files.allocator();
    SharedPointer<OpenObject> object = SharedPointer<OpenObject>::make(allocator, allocator);
    UniquePointer<DxgBufferFile> file = UniquePointer<DxgBufferFile>::make(allocator, allocator, util::move(exported), bytes);
    if (!object || !file || !object->path.append("/dmabuf:dxg")) [[unlikely]] return error(kEnomem);
    object->gpu_buffer = file.get();
    object->file = util::move(file);
    object->readable = true;
    fd = files.install(DescriptorKind::File, object, 0);
    if (fd < 0) [[unlikely]] return error(kEmfile);
    files.set_close_on_exec(uint64_t(fd), (flags & TCOS_DXG_EXPORT_CLOEXEC) != 0);
  }
  uint8_t out[8];
  put_le32(out, uint32_t(int32_t(fd)));
  put_le32(out + 4, status);
  if (p.write_user(argument + 8, ConstByteView(out, sizeof(out)))) return 0;
  if (fd >= 0) p.files().close(uint64_t(fd));
  return error(kEfault);
}

// TCOS_DXG_IOCTL_IMPORT: an allocation handle of the process for the image of a descriptor.
uint64_t dxg_import(Process& p, uint64_t argument) {
  uint8_t raw[32];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint32_t fd = reader.le32(), device = reader.le32();
  if (p.descriptor(fd) != DescriptorKind::File) [[unlikely]] return error(kEbadf);
  SharedPointer<OpenObject> object = p.files().shared_object(fd);      // (held: another thread may close the descriptor meanwhile)
  if (!object || !object->gpu_buffer || !object->gpu_buffer->exported()) [[unlikely]] return error(kEbadf);
  if (!g_dxg_import) [[unlikely]] return error(kEnodev);
  DxgImported imported;
  uint32_t status = 0;
  if (!g_dxg_import(p, device, *object->gpu_buffer->exported(), &imported, &status)) [[unlikely]] return error(kEnodev);
  uint8_t out[24];
  put_le32(out, imported.allocation);
  put_le32(out + 4, status);
  put_le32(out + 8, imported.width);
  put_le32(out + 12, imported.height);
  put_le32(out + 16, imported.format);
  put_le32(out + 20, imported.pitch);
  return p.write_user(argument + 8, ConstByteView(out, sizeof(out))) ? 0 : error(kEfault);
}
// TCOS_DXG_IOCTL_EXPORT_SYNC: a descriptor (a File-kind object whose file is a DxgSyncFile) for a fence's export.
uint64_t dxg_export_sync(Process& p, uint64_t argument) {
  uint8_t raw[16];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint32_t sync = reader.le32(), flags = reader.le32();
  if (flags & ~uint32_t(TCOS_DXG_EXPORT_CLOEXEC)) [[unlikely]] return error(kEinval);
  if (!g_dxg_export_sync) [[unlikely]] return error(kEnodev);
  SharedPointer<dxgk::ExportedSync> exported;
  uint32_t status = 0;
  if (!g_dxg_export_sync(p, sync, &exported, &status)) [[unlikely]] return error(kEnodev);
  int64_t fd = -1;
  if (exported) {
    ProcessFiles& files = p.files();
    ObjectManager* objects = system_objects();
    allocators::IAllocator& allocator = objects && objects->allocator() ? *objects->allocator() : files.allocator();
    SharedPointer<OpenObject> object = SharedPointer<OpenObject>::make(allocator, allocator);
    UniquePointer<DxgSyncFile> file = UniquePointer<DxgSyncFile>::make(allocator, util::move(exported));
    if (!object || !file || !object->path.append("/syncobj:dxg")) [[unlikely]] return error(kEnomem);
    object->gpu_sync = file.get();
    object->file = util::move(file);
    object->readable = true;
    fd = files.install(DescriptorKind::File, object, 0);
    if (fd < 0) [[unlikely]] return error(kEmfile);
    files.set_close_on_exec(uint64_t(fd), (flags & TCOS_DXG_EXPORT_CLOEXEC) != 0);
  }
  uint8_t out[8];
  put_le32(out, uint32_t(int32_t(fd)));
  put_le32(out + 4, status);
  if (p.write_user(argument + 8, ConstByteView(out, sizeof(out)))) return 0;
  if (fd >= 0) p.files().close(uint64_t(fd));
  return error(kEfault);
}

// TCOS_DXG_IOCTL_IMPORT_SYNC: a sync object handle of the process for a fence's descriptor.
uint64_t dxg_import_sync(Process& p, uint64_t argument) {
  uint8_t raw[16];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint32_t fd = reader.le32(), device = reader.le32();
  if (p.descriptor(fd) != DescriptorKind::File) [[unlikely]] return error(kEbadf);
  SharedPointer<OpenObject> object = p.files().shared_object(fd);
  if (!object || !object->gpu_sync || !object->gpu_sync->exported()) [[unlikely]] return error(kEbadf);
  if (!g_dxg_import_sync) [[unlikely]] return error(kEnodev);
  uint32_t sync = 0, status = 0;
  if (!g_dxg_import_sync(p, device, *object->gpu_sync->exported(), &sync, &status)) [[unlikely]] return error(kEnodev);
  uint8_t out[8];
  put_le32(out, sync);
  put_le32(out + 4, status);
  return p.write_user(argument + 8, ConstByteView(out, sizeof(out))) ? 0 : error(kEfault);
}

// DMA_BUF_IOCTL_SYNC (_IOW('b', 0, struct dma_buf_sync { u64 flags })) on a GPU image's descriptor: moves the picture between the image and the CPU's copy that
// mmap maps (DxgBufferFile.hpp). EAGAIN while the GPU still works on the image. Anything else on a file is ENOTTY.
uint64_t dmabuf_ioctl(Process& p, uint64_t fd, uint64_t request, uint64_t argument) {
  constexpr uint32_t kDmaBufIoctlSync = 0x40086200u;
  constexpr int64_t kEagain = 11;
  SharedPointer<OpenObject> object = p.files().shared_object(fd);
  if (!object || !object->gpu_buffer || uint32_t(request) != kDmaBufIoctlSync) return error(kEnotty);
  uint8_t raw[8];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  switch (object->gpu_buffer->sync(reader.le64())) {
    case DxgBufferFile::SyncResult::Ok: return 0;
    case DxgBufferFile::SyncResult::Busy: return error(kEagain);
    case DxgBufferFile::SyncResult::NoCopier: return error(kEnodev);
    default: return error(kEinval);
  }
}
}  // namespace

void set_dxg_service_handler(DxgServiceHandler handler) { g_dxg_handler = handler; }
void set_dxg_sync_handlers(DxgExportSyncHandler export_handler, DxgImportSyncHandler import_handler) {
  g_dxg_export_sync = export_handler;
  g_dxg_import_sync = import_handler;
}
void set_gl_request_handler(GlRequestHandler handler) { g_gl_handler = handler; }
void set_dxg_buffer_handlers(DxgExportHandler export_handler, DxgImportHandler import_handler) {
  g_dxg_export = export_handler;
  g_dxg_import = import_handler;
}

// ioctl on /dev/dxg: TCOS_DXG_IOCTL_CALL runs one D3DKMT service (DxgDevice.h); TCOS_DXG_IOCTL_EXPORT / IMPORT make and open GPU images as descriptors; TCOS_DXG_IOCTL_GL
// runs a request of the kernel's OpenGL. Everything else,
// and ioctl on other descriptors, is ENOTTY.
uint64_t sys_ioctl(Process& p, uint64_t fd, uint64_t request, uint64_t argument) {
  const DescriptorKind kind = p.descriptor(fd);
  if (kind == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (kind == DescriptorKind::UnixSocket || kind == DescriptorKind::Socket) return socket_ioctl(p, fd, request, argument);      // (FIONREAD, FIONBIO: LinuxSockets.cpp)
  if (uint64_t result = 0; render_node_ioctl(p, fd, request, argument, &result)) return result;      // (the render node, its dma-bufs and sync_files: LinuxRenderNode.cpp)
  if (kind == DescriptorKind::File) return dmabuf_ioctl(p, fd, request, argument);
  if (kind == DescriptorKind::InputDevice) return input_ioctl(p, fd, request, argument);      // (evdev and joydev: LinuxInput.cpp)
  if (kind != DescriptorKind::Dxg) return error(kEnotty);
  const uint32_t code = uint32_t(request);      // (the request is an unsigned int: the upper half is not part of it)
  if (code == TCOS_DXG_IOCTL_EXPORT) return dxg_export(p, argument);
  if (code == TCOS_DXG_IOCTL_IMPORT) return dxg_import(p, argument);
  if (code == TCOS_DXG_IOCTL_EXPORT_SYNC) return dxg_export_sync(p, argument);
  if (code == TCOS_DXG_IOCTL_IMPORT_SYNC) return dxg_import_sync(p, argument);
  if (code == TCOS_DXG_IOCTL_GL) {
    // TcosDxgGl: request (8), status (4), reserved (4)
    uint8_t raw[16];
    if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
    ByteReader reader{ConstByteView(raw, sizeof(raw))};
    const uint64_t request = reader.le64();
    if (!g_gl_handler) [[unlikely]] return error(kEnodev);
    uint8_t out[4];
    put_le32(out, g_gl_handler(p, request));
    return p.write_user(argument + 8, ConstByteView(out, sizeof(out))) ? 0 : error(kEfault);
  }
  if (code != TCOS_DXG_IOCTL_CALL) return error(kEnotty);
  // TcosDxgCall: service (4), status (4), params (8)
  uint8_t raw[16];
  if (!p.read_user(argument, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint32_t service = reader.le32();
  reader.skip(4);      // (status: written below)
  const uint64_t params = reader.le64();
  if (!g_dxg_handler) [[unlikely]] return error(kEnodev);
  uint32_t status = 0;
  if (!g_dxg_handler(p, service, params, &status)) [[unlikely]] return error(kEinval);
  uint8_t out[4] = {uint8_t(status), uint8_t(status >> 8), uint8_t(status >> 16), uint8_t(status >> 24)};
  return p.write_user(argument + 4, ConstByteView(out, sizeof(out))) ? 0 : error(kEfault);
}

// --- the smaller file calls ---------------------------------------------------------------------------------------------------------------------------

uint64_t sys_symlinkat(Process& p, uint64_t target, uint64_t new_dirfd, uint64_t link_path) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return error(kEnoent);
  String text(files.allocator()), link(files.allocator()), host_link(files.allocator()), stored(files.allocator());
  if (const int64_t r = read_path(p, target, &text); r < 0) [[unlikely]] return error(-r);
  if (text.empty()) return error(kEnoent);
  if (const int64_t r = resolve_at(p, new_dirfd, link_path, false, &link); r < 0) [[unlikely]] return error(-r);
  if (link.view() == StringView("/") || files.device_at(link.view()) != DescriptorKind::Closed) return error(kEexist);
  DirectoryEntry existing;
  if (files.stat(link.view(), &existing) == Status::Ok || files.stat_link(link.view(), &existing) == Status::Ok) return error(kEexist);
  // What it points to, as a path of the program's tree: an absolute target as it is, a relative one from the link's own folder. Only for knowing whether it is
  // a folder (file systems that tell the two kinds of link apart want to know) and for keeping an absolute target as the file system underneath spells it.
  uint64_t slash = 0;
  for (uint64_t i = 0; i < link.size(); ++i)
    if (link.view()[i] == '/') slash = i;
  const StringView folder = slash == 0 ? StringView("/") : link.view().first(slash);
  String pointed(files.allocator());
  bool to_directory = false;
  if (files.resolve_from(folder, text.view(), &pointed) == PathResult::Ok) {
    DirectoryEntry entry;
    to_directory = files.stat(pointed.view(), &entry) == Status::Ok && entry.type == NodeType::Directory;
  }
  if (text.view()[0] == '/') {
    if (pointed.empty() || !files.host_path_of(pointed.view(), &stored)) [[unlikely]] return error(kEnametoolong);
  } else if (!stored.assign(text.view())) [[unlikely]] {
    return error(kEnomem);
  }
  if (!files.host_path_of(link.view(), &host_link)) [[unlikely]] return error(kEnametoolong);
  const Status made = files.file_system()->create_symbolic_link(host_link.view(), stored.view(), to_directory);
  if (made == Status::Unsupported) [[unlikely]] return error(kEperm);      // (what Linux answers on a file system without symbolic links, FAT for one)
  if (made == Status::Ok) entry_changed(p, link.view(), 1, false);
  return errno_of_or_zero(made);
}

// openat2(dirfd, path, struct open_how*, size): open_how is flags (8), mode (8), resolve (8). The RESOLVE_* restrictions (no links, stay beneath dirfd, ...)
// narrow what a path may reach; a program's paths never leave its tree here, and the known ones are taken as given.
uint64_t sys_openat2(Process& p, UserArch arch, uint64_t dirfd, uint64_t path, uint64_t how, uint64_t size) {
  constexpr uint64_t kHowBytes = 24, kResolveKnown = 0x3F;
  if (size < kHowBytes) [[unlikely]] return error(kEinval);
  if (size > 4096) [[unlikely]] return error(kE2big);
  uint8_t raw[kHowBytes];
  if (!p.read_user(how, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  for (uint64_t at = kHowBytes; at < size; ++at) {      // a newer, longer structure is fine as long as what this kernel does not know is zero
    uint8_t byte = 0;
    if (!p.read_user(how + at, ByteView(&byte, 1))) [[unlikely]] return error(kEfault);
    if (byte != 0) [[unlikely]] return error(kE2big);
  }
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  const uint64_t flags = reader.le64();
  reader.skip(8);      // (mode: files have no permission bits here)
  const uint64_t resolve = reader.le64();
  if (resolve & ~kResolveKnown) [[unlikely]] return error(kEinval);
  if (flags >> 32) [[unlikely]] return error(kEinval);
  return sys_openat(p, arch, dirfd, path, flags);
}

uint64_t sys_close_range(Process& p, uint64_t first, uint64_t last, uint64_t flags) {
  constexpr uint64_t kUnshare = 2, kCloexec = 4;
  if ((flags & ~(kUnshare | kCloexec)) || uint32_t(first) > uint32_t(last)) [[unlikely]] return error(kEinval);
  const uint64_t from = uint32_t(first);
  const uint64_t to = uint32_t(last) < ProcessFiles::kMaxDescriptors ? uint32_t(last) : ProcessFiles::kMaxDescriptors - 1;
  for (uint64_t fd = from; fd <= to; ++fd) {
    if (p.descriptor(fd) == DescriptorKind::Closed) continue;
    if (flags & kCloexec) p.files().set_close_on_exec(fd, true);
    else p.close_descriptor(fd);
  }
  return 0;
}

// preadv / pwritev (and the "2" forms, with flags): readv / writev at a given place, which leave the file's position alone. An offset of -1 (only the "2"
// forms may say so) means the position, as readv / writev.
uint64_t sys_vector_at(Process& p, uint64_t fd, uint64_t iov, uint64_t count, uint64_t offset, uint64_t flags, bool write, bool version2) {
  constexpr uint64_t kKnownFlags = 0x1F;      // RWF_HIPRI, DSYNC, SYNC, NOWAIT, APPEND: hints, or what a write here does anyway
  if (flags & ~kKnownFlags) [[unlikely]] return error(kEopnotsupp);
  if (version2 && offset == ~uint64_t{0}) return vector_io(p, fd, iov, count, write);
  if (int64_t(offset) < 0) [[unlikely]] return error(kEinval);
  if (count > kIovMax) [[unlikely]] return error(kEinval);
  const DescriptorKind kind = p.descriptor(fd);
  if (kind == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (kind == DescriptorKind::UnixSocket || kind == DescriptorKind::ConsoleInput || kind == DescriptorKind::ConsoleOutput || kind == DescriptorKind::ConsoleError) return error(kEspipe);
  uint64_t total = 0;
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t base = 0, length = 0;
    if (iov > ~uint64_t{0} - i * 16 - 15) return total ? total : error(kEfault);
    if (!p.read_user_u64(iov + i * 16, &base) || !p.read_user_u64(iov + i * 16 + 8, &length)) return total ? total : error(kEfault);
    if (length > kMaxIoBytes - total) return total ? total : error(kEinval);
    const uint64_t result = write ? write_to(p, fd, base, length, true, offset + total) : read_from(p, fd, base, length, true, offset + total);
    if (int64_t(result) < 0) return total ? total : result;
    total += result;
    if (result < length) break;
  }
  return total;
}

// sendfile(out, in, offset*, count): bytes of a file go to another descriptor (a file, a socket, a pipe, the console) without the program reading them. They
// pass through a page of the program's own memory that is mapped for the call, so that whatever write() can write to, this can.
uint64_t sys_sendfile(Process& p, uint64_t out_fd, uint64_t in_fd, uint64_t offset_at, uint64_t count) {
  ProcessFiles& files = p.files();
  if (files.kind(in_fd) == DescriptorKind::Closed || files.kind(out_fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  OpenObject* const in = files.object(in_fd);
  if (files.kind(in_fd) != DescriptorKind::File || !in || !in->file) [[unlikely]] return error(kEinval);      // (what can be mapped: a regular file)
  if (!in->readable) [[unlikely]] return error(kEbadf);
  if (const OpenObject* out = files.object(out_fd); out && out->append) [[unlikely]] return error(kEinval);
  uint64_t position = in->position;
  if (offset_at != 0) {
    if (!p.read_user_u64(offset_at, &position)) [[unlikely]] return error(kEfault);
    if (int64_t(position) < 0) [[unlikely]] return error(kEinval);
  }
  if (count > kMaxIoBytes) count = kMaxIoBytes;
  constexpr uint64_t kWindow = 16 * 4096;
  const uint64_t scratch = map_user_memory(p, kWindow);
  if (!scratch) [[unlikely]] return error(kEnomem);
  uint64_t done = 0, failure = 0;
  uint8_t chunk[kChunk];
  while (done < count && !failure) {
    // One window: read it from the file into the program's page, then write it out like any write().
    uint64_t filled = 0;
    while (filled < kWindow && filled < count - done) {
      const uint64_t want = count - done - filled < sizeof(chunk) ? count - done - filled : sizeof(chunk);
      const uint64_t room = kWindow - filled < want ? kWindow - filled : want;
      uint64_t got = 0;
      const Status status = files.read(*in, position + filled, ByteView(chunk, room), &got);
      if (status != Status::Ok) { failure = errno_of(status); break; }
      if (got == 0) break;
      if (!p.write_user(scratch + filled, ConstByteView(chunk, got))) { failure = error(kEfault); break; }
      filled += got;
    }
    if (filled == 0) break;      // the end of the file (or the failure)
    const uint64_t wrote = write_to(p, out_fd, scratch, filled, false, 0);
    if (int64_t(wrote) < 0) { failure = wrote; break; }
    done += wrote;
    position += wrote;
    if (wrote < filled) break;
  }
  unmap_user_memory(p, scratch, kWindow);
  if (done == 0 && failure) return failure;
  if (offset_at != 0) {
    if (!p.write_user_u64(offset_at, position)) [[unlikely]] return error(kEfault);
  } else if (files.object(in_fd) == in) {
    in->position = position;
  }
  return done;
}

// copy_file_range(in, in_offset*, out, out_offset*, count, flags): both must be regular files; the bytes are copied in the kernel.
uint64_t sys_copy_file_range(Process& p, uint64_t in_fd, uint64_t in_offset_at, uint64_t out_fd, uint64_t out_offset_at, uint64_t count, uint64_t flags) {
  ProcessFiles& files = p.files();
  if (flags != 0) [[unlikely]] return error(kEinval);
  if (files.kind(in_fd) == DescriptorKind::Closed || files.kind(out_fd) == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  OpenObject* const in = files.object(in_fd);
  OpenObject* const out = files.object(out_fd);
  if (files.kind(in_fd) == DescriptorKind::Directory || files.kind(out_fd) == DescriptorKind::Directory) [[unlikely]] return error(kEisdir);
  if (files.kind(in_fd) != DescriptorKind::File || files.kind(out_fd) != DescriptorKind::File || !in || !out || !in->file || !out->file) [[unlikely]] return error(kEinval);
  if (!in->readable || !out->writable || out->append) [[unlikely]] return error(kEbadf);
  uint64_t from = in->position, to = out->position;
  if (in_offset_at != 0 && !p.read_user_u64(in_offset_at, &from)) [[unlikely]] return error(kEfault);
  if (out_offset_at != 0 && !p.read_user_u64(out_offset_at, &to)) [[unlikely]] return error(kEfault);
  if (int64_t(from) < 0 || int64_t(to) < 0) [[unlikely]] return error(kEinval);
  if (count > kMaxIoBytes) count = kMaxIoBytes;
  if (count > uint64_t(INT64_MAX) - from || count > uint64_t(INT64_MAX) - to) [[unlikely]] return error(kEoverflow);
  if (in == out && from < to + count && to < from + count) [[unlikely]] return error(kEinval);      // the two ranges of one file overlap
  uint64_t done = 0;
  uint8_t chunk[kChunk];
  while (done < count) {
    const uint64_t want = count - done < sizeof(chunk) ? count - done : sizeof(chunk);
    uint64_t got = 0, wrote = 0;
    const Status read = files.read(*in, from + done, ByteView(chunk, want), &got);
    if (read != Status::Ok) [[unlikely]] { if (done) break; return errno_of(read); }
    if (got == 0) break;
    const Status written = files.write(*out, to + done, ConstByteView(chunk, got), &wrote);
    done += wrote;
    if (written != Status::Ok) [[unlikely]] { if (done) break; return errno_of(written); }
    if (wrote < got) break;
  }
  if (in_offset_at != 0) { if (!p.write_user_u64(in_offset_at, from + done)) [[unlikely]] return error(kEfault); }
  else in->position = from + done;
  if (out_offset_at != 0) { if (!p.write_user_u64(out_offset_at, to + done)) [[unlikely]] return error(kEfault); }
  else out->position = to + done;
  if (done != 0) descriptor_written(p, out_fd);
  return done;
}

// readahead, fadvise64, sync_file_range, syncfs: advice and partial syncs. There is nothing to prepare or to hold back here, so they only say whether the
// descriptor is one they apply to.
uint64_t sys_file_advice(Process& p, uint64_t fd, bool needs_file) {
  const DescriptorKind kind = p.descriptor(fd);
  if (kind == DescriptorKind::Closed) [[unlikely]] return error(kEbadf);
  if (needs_file && kind == DescriptorKind::UnixSocket) return error(kEspipe);
  if (needs_file && kind != DescriptorKind::File && kind != DescriptorKind::Directory) [[unlikely]] return error(kEinval);
  return 0;
}

}  // namespace process::linuxabi
