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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/DxgDevice.h"
#include "Process/LinuxFiles.hpp"
#include "Process/Objects.hpp"
#include "Process/Process.hpp"
#include "Process/LinuxExec.hpp"
#include "Process/ProcessFiles.hpp"
#include "Process/Syscall.hpp"
#include "Process/WindowsSyscalls.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace process;
using filesystem::DirectoryEntry;
using filesystem::NodeType;
using filesystem::OpenMode;
using filesystem::Status;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { ++live; return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};
static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
static TestAllocator A;

struct Host final : IProcessHost {
  std::string out;
  bool write_console(uint32_t, ConstByteView d) override { for (uint8_t c : d) out.push_back(char(c)); return true; }
  bool read_console(ByteView, uint64_t* got) override { *got = 0; return true; }
  uint64_t realtime_ns() override { return 0; }
  uint64_t monotonic_ns() override { return 0; }
  void sleep_ns(uint64_t) override {}
  void yield() override {}
  bool random_bytes(ByteView o) override { for (uint8_t& b : o) b = 0xA5; return true; }
};

static void make_file(filesystem::IFileSystem& fs, const char* path, const std::string& text) {
  UniquePointer<filesystem::IFile> f;
  CHECK(fs.open_file(path, OpenMode::CreateTruncate, &f) == Status::Ok);
  uint64_t n = 0;
  CHECK(f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &n) == Status::Ok && n == text.size());
}
static std::string read_file(filesystem::IFileSystem& fs, const char* path) {
  UniquePointer<filesystem::IFile> f;
  if (fs.open_file(path, OpenMode::Read, &f) != Status::Ok) return "<missing>";
  std::string s(f->size(), 0);
  uint64_t n = 0;
  f->read(0, ByteView(reinterpret_cast<uint8_t*>(&s[0]), s.size()), &n);
  return s;
}

static std::string resolved(PathStyle style, const char* cwd, const char* path, PathResult* result = nullptr) {
  String out(A);
  const PathResult r = resolve_path(style, cwd, path, &out);
  if (result) *result = r;
  return r == PathResult::Ok ? std::string(out.view().data(), out.view().size()) : "<error>";
}

static void test_prepare() {
  filesystem::RamFileSystem fs(A);
  CHECK(prepare_program_folders(fs));
  DirectoryEntry e;
  CHECK(fs.stat("/Linux/tmp", &e) == Status::Ok && fs.stat("/Windows/Windows/System32", &e) == Status::Ok && fs.stat("/Windows/Program Files", &e) == Status::Ok);
  make_file(fs, "/Linux/etc/keep", "k");
  CHECK(prepare_program_folders(fs) && read_file(fs, "/Linux/etc/keep") == "k");      // again: nothing is lost
  filesystem::RamFileSystem clash(A);
  make_file(clash, "/Linux", "a file where the folder should be");
  CHECK(!prepare_program_folders(clash));
}

static void test_paths() {
  PathResult r;
  CHECK(resolved(PathStyle::Posix, "/", "/a/b") == "/a/b");
  CHECK(resolved(PathStyle::Posix, "/x", "a//b/./c/") == "/x/a/b/c");
  CHECK(resolved(PathStyle::Posix, "/x/y", "../z") == "/x/z");
  CHECK(resolved(PathStyle::Posix, "/x", "../../../..") == "/");                     // ".." never climbs above the root
  CHECK(resolved(PathStyle::Posix, "/", "/../../etc/passwd") == "/etc/passwd");
  CHECK(resolved(PathStyle::Posix, "/a", "/") == "/");
  CHECK(resolved(PathStyle::Posix, "/", "", &r) == "<error>" && r == PathResult::Empty);
  CHECK(resolved(PathStyle::Posix, "/", std::string("a/").append(300, 'n').c_str(), &r) == "<error>" && r == PathResult::TooLong);
  CHECK(resolved(PathStyle::Posix, "/", std::string(5000, 'a').c_str(), &r) == "<error>" && r == PathResult::TooLong);
  CHECK(resolved(PathStyle::Posix, "/", "a:b\\c") == "/a:b\\c");                      // on Linux a colon and a backslash are just letters
  CHECK(resolved(PathStyle::Windows, "/", "C:\\Windows\\System32\\cmd.exe") == "/Windows/System32/cmd.exe");
  CHECK(resolved(PathStyle::Windows, "/", "c:/Users/me") == "/Users/me");
  CHECK(resolved(PathStyle::Windows, "/", "\\??\\C:\\dir\\file.txt") == "/dir/file.txt");      // NT form
  CHECK(resolved(PathStyle::Windows, "/", "\\\\?\\C:\\dir") == "/dir");                       // Win32 long form
  CHECK(resolved(PathStyle::Windows, "/", "C:\\") == "/");
  CHECK(resolved(PathStyle::Windows, "/", "\\temp") == "/temp");                             // drive-relative root
  CHECK(resolved(PathStyle::Windows, "/work", "notes.txt") == "/work/notes.txt");
  CHECK(resolved(PathStyle::Windows, "/work", "C:notes.txt") == "/work/notes.txt");
  CHECK(resolved(PathStyle::Windows, "/work", "C:") == "/work");
  CHECK(resolved(PathStyle::Windows, "/work/a", "..\\..\\..\\..\\x") == "/x");
  CHECK(resolved(PathStyle::Windows, "/", "C:\\..\\..\\Windows") == "/Windows");
  CHECK(resolved(PathStyle::Windows, "/", "D:\\x", &r) == "<error>" && r == PathResult::Invalid);      // there is only drive C
  CHECK(resolved(PathStyle::Windows, "/", "\\??\\x", &r) == "<error>");                       // the NT prefix needs a drive
  CHECK(resolved(PathStyle::Windows, "/", "C:\\a<b", &r) == "<error>" && r == PathResult::Invalid);
  CHECK(resolved(PathStyle::Windows, "/", "C:\\a|b", &r) == "<error>");
  CHECK(resolved(PathStyle::Windows, "/", "C:\\dir.\\file ", &r) == "/dir/file");            // trailing dots and spaces vanish
}

static void populate(filesystem::IFileSystem& fs) {
  CHECK(fs.create_directory("/Linux") == Status::Ok && fs.create_directory("/Windows") == Status::Ok);
  CHECK(fs.create_directory("/Linux/etc") == Status::Ok && fs.create_directory("/Linux/tmp") == Status::Ok && fs.create_directory("/Linux/home") == Status::Ok);
  CHECK(fs.create_directory("/Windows/Users") == Status::Ok && fs.create_directory("/Windows/Temp") == Status::Ok);
  make_file(fs, "/Linux/etc/motd", "welcome\n");
  make_file(fs, "/Windows/hello.txt", "windows file");
  make_file(fs, "/secret.txt", "outside both trees");
  CHECK(fs.create_directory("/Desktop") == Status::Ok && fs.create_directory("/Desktop/Documents") == Status::Ok);
  make_file(fs, "/Desktop/Documents/note.txt", "user's note");
}

// Writes a program's memory image: a mapped page with its argument strings.
struct Rig {
  AddressSpace space{A};
  Host host;
  Process* process = nullptr;
  uint64_t cursor = 0x20000;
  Rig(SyscallAbi abi, filesystem::IFileSystem& fs) {
    CHECK(space.map(0x10000, 0x20000, kProtRead | kProtWrite));
    process = new Process(1, ProcessBinding{abi, UserArch::X86_64, syscall_interface(abi, UserArch::X86_64)}, space, host);
    process->attach_file_system(A, fs);
  }
  ~Rig() { delete process; }
  // Puts a string in memory and returns its address.
  uint64_t str(const std::string& s) {
    const uint64_t at = cursor;
    CHECK(space.write_privileged(at, ConstByteView(reinterpret_cast<const uint8_t*>(s.c_str()), s.size() + 1)));
    cursor += (s.size() + 16) & ~uint64_t{15};
    return at;
  }
  uint64_t alloc(uint64_t n) { const uint64_t at = cursor; cursor += (n + 15) & ~uint64_t{15}; return at; }
  std::string bytes(uint64_t at, uint64_t n) { std::string s(n, 0); CHECK(space.read(at, ByteView(reinterpret_cast<uint8_t*>(&s[0]), n))); return s; }
  uint64_t u64(uint64_t at) { uint64_t v = 0; CHECK(process->read_user_u64(at, &v)); return v; }
};

static SyscallRequest lin(uint64_t n, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0, uint64_t a4 = 0) {
  SyscallRequest r;
  r.number = n; r.args[0] = a0; r.args[1] = a1; r.args[2] = a2; r.args[3] = a3; r.args[4] = a4;
  return r;
}
static int64_t sres(uint64_t v) { return int64_t(v); }
constexpr uint64_t kAtFdCwd = ~uint64_t{99};

static void test_linux_files() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  Rig rig(SyscallAbi::Linux, fs);
  Process& p = *rig.process;

  // "/" is /Linux: /etc/motd is /Linux/etc/motd, and /secret.txt (outside) does not exist.
  int64_t fd = sres(p.syscall(lin(2, rig.str("/etc/motd"), 0)));
  CHECK(fd >= 3);
  uint64_t buf = rig.alloc(64);
  CHECK(p.syscall(lin(0, fd, buf, 64)) == 8 && rig.bytes(buf, 8) == "welcome\n");
  CHECK(p.syscall(lin(0, fd, buf, 64)) == 0);                                          // end of file
  CHECK(p.syscall(lin(8, fd, 3, 0)) == 3 && p.syscall(lin(0, fd, buf, 4)) == 4 && rig.bytes(buf, 4) == "come");      // lseek SET, then read
  CHECK(p.syscall(lin(8, fd, ~uint64_t{1}, 2)) == 6);                                  // lseek END -2
  CHECK(sres(p.syscall(lin(8, fd, ~uint64_t{99}, 1))) == -22);                         // before the start
  CHECK(sres(p.syscall(lin(1, fd, buf, 4))) == -9);                                    // opened read-only
  CHECK(p.syscall(lin(17, fd, buf, 3, 1)) == 3 && rig.bytes(buf, 3) == "elc");        // pread leaves the position alone
  CHECK(p.syscall(lin(0, fd, buf, 4)) == 2);
  CHECK(p.syscall(lin(3, fd)) == 0 && sres(p.syscall(lin(0, fd, buf, 1))) == -9);
  CHECK(sres(p.syscall(lin(2, rig.str("/secret.txt"), 0))) == -2);                    // not part of this tree
  CHECK(sres(p.syscall(lin(2, rig.str("/../secret.txt"), 0))) == -2);                 // ".." cannot climb out
  CHECK(sres(p.syscall(lin(2, rig.str("/../../../Windows/hello.txt"), 0))) == -2);    // nor into the other world
  CHECK(sres(p.syscall(lin(2, rig.str("/Windows/hello.txt"), 0))) == -2);             // "/Windows" inside Linux is /Linux/Windows
  CHECK(sres(p.syscall(lin(2, rig.str("/nothing/here"), 0))) == -2);
  // the user's files at /mnt/desktop (as the Windows tree is at /mnt/c); "/mnt/desktopx" is not that
  fd = sres(p.syscall(lin(2, rig.str("/mnt/desktop/Documents/note.txt"), 0)));
  CHECK(fd >= 3 && p.syscall(lin(0, fd, buf, 64)) == 11 && rig.bytes(buf, 11) == "user's note");
  if (fd >= 3) p.syscall(lin(3, fd));
  CHECK(sres(p.syscall(lin(2, rig.str("/mnt/desktopx/Documents/note.txt"), 0))) == -2);
  CHECK(sres(p.syscall(lin(2, rig.str("/mnt/desktop/../../../secret.txt"), 0))) == -2);
  fd = sres(p.syscall(lin(2, rig.str("/mnt/c/Users/Public/Desktop/Documents/note.txt"), 0)));      // (C:\Users\Public\Desktop seen from Linux)
  CHECK(fd >= 3 && p.syscall(lin(0, fd, buf, 64)) == 11);
  if (fd >= 3) p.syscall(lin(3, fd));
  {      // the two views' paths
    String v(A);
    CHECK(filesystem::layout::linux_view_of("/Desktop/Documents/a b.txt", &v) && v.view() == StringView("/mnt/desktop/Documents/a b.txt"));
    CHECK(filesystem::layout::linux_view_of("/Windows/Users", &v) && v.view() == StringView("/mnt/c/Users"));
    CHECK(filesystem::layout::linux_view_of("/Linux/root/x", &v) && v.view() == StringView("/root/x"));
    CHECK(filesystem::layout::linux_view_of("/Linux", &v) && v.view() == StringView("/"));
    CHECK(!filesystem::layout::linux_view_of("/AppStore/Browser", &v) && !filesystem::layout::linux_view_of("/Linuxish/x", &v));
    CHECK(filesystem::layout::system_path_of_linux("/mnt/desktop/Pictures/p.png", &v) && v.view() == StringView("/Desktop/Pictures/p.png"));
    CHECK(filesystem::layout::system_path_of_linux("/mnt/c/Temp", &v) && v.view() == StringView("/Windows/Temp"));
    CHECK(filesystem::layout::system_path_of_linux("/root/x", &v) && v.view() == StringView("/Linux/root/x"));
    CHECK(filesystem::layout::system_path_of_linux("/", &v) && v.view() == StringView("/Linux"));
    CHECK(filesystem::layout::system_path_of_linux("/mnt/cx", &v) && v.view() == StringView("/Linux/mnt/cx"));
    CHECK(!filesystem::layout::system_path_of_linux("relative", &v));
  }
  CHECK(sres(p.syscall(lin(2, 0xDEAD0000, 0))) == -14);
  CHECK(sres(p.syscall(lin(2, rig.str(std::string(5000, 'x')), 0))) == -36);

  // Create, write, append, truncate, remove.
  fd = sres(p.syscall(lin(257, kAtFdCwd, rig.str("/tmp/new.txt"), 0x41 | 0x200, 0644)));      // O_WRONLY|O_CREAT|O_TRUNC
  CHECK(fd >= 3);
  CHECK(p.syscall(lin(1, fd, rig.str("hello "), 6)) == 6 && p.syscall(lin(1, fd, rig.str("world"), 5)) == 5);
  CHECK(sres(p.syscall(lin(0, fd, buf, 1))) == -9);                                   // write-only
  CHECK(p.syscall(lin(3, fd)) == 0);
  CHECK(read_file(fs, "/Linux/tmp/new.txt") == "hello world");                         // landed in the Linux tree
  CHECK(read_file(fs, "/tmp/new.txt") == "<missing>");
  fd = sres(p.syscall(lin(2, rig.str("/tmp/new.txt"), 0x401)));                       // O_WRONLY|O_APPEND
  CHECK(p.syscall(lin(1, fd, rig.str("!"), 1)) == 1 && p.syscall(lin(3, fd)) == 0 && read_file(fs, "/Linux/tmp/new.txt") == "hello world!");
  fd = sres(p.syscall(lin(2, rig.str("/tmp/new.txt"), 0x42)));                        // O_RDWR
  CHECK(p.syscall(lin(77, fd, 5)) == 0 && p.syscall(lin(0, fd, buf, 64)) == 5 && rig.bytes(buf, 5) == "hello");      // ftruncate
  CHECK(p.syscall(lin(74, fd)) == 0 && p.syscall(lin(3, fd)) == 0);
  CHECK(p.syscall(lin(76, rig.str("/tmp/new.txt"), 2)) == 0 && read_file(fs, "/Linux/tmp/new.txt") == "he");           // truncate(path)
  CHECK(sres(p.syscall(lin(2, rig.str("/tmp/new.txt"), 0xC1))) == -17);               // O_CREAT|O_EXCL on an existing file
  CHECK(sres(p.syscall(lin(2, rig.str("/tmp/zzz"), 0))) == -2);
  CHECK(p.syscall(lin(87, rig.str("/tmp/new.txt"))) == 0 && read_file(fs, "/Linux/tmp/new.txt") == "<missing>");   // unlink
  CHECK(sres(p.syscall(lin(87, rig.str("/tmp/new.txt")))) == -2);
  CHECK(sres(p.syscall(lin(87, rig.str("/tmp")))) == -21);                            // unlink on a directory: EISDIR
  CHECK(sres(p.syscall(lin(84, rig.str("/etc/motd")))) == -20);                       // rmdir on a file: ENOTDIR
  CHECK(sres(p.syscall(lin(84, rig.str("/etc")))) == -39);                            // not empty
  CHECK(sres(p.syscall(lin(84, rig.str("/")))) == -16);

  // Directories: mkdir, chdir, getcwd, relative names, openat with a directory descriptor.
  CHECK(p.syscall(lin(83, rig.str("/home/me"), 0755)) == 0 && sres(p.syscall(lin(83, rig.str("/home/me"), 0755))) == -17);
  CHECK(sres(p.syscall(lin(83, rig.str("/no/parent"), 0755))) == -2);
  CHECK(p.syscall(lin(80, rig.str("/home/me"))) == 0);
  uint64_t cwd = rig.alloc(64);
  CHECK(p.syscall(lin(79, cwd, 64)) == 9 && rig.bytes(cwd, 8) == "/home/me");
  CHECK(sres(p.syscall(lin(79, cwd, 4))) == -34);                                      // ERANGE
  CHECK(p.syscall(lin(2, rig.str("note"), 0x41)) >= 3);                               // relative: creates /home/me/note
  CHECK(read_file(fs, "/Linux/home/me/note") == "" );
  CHECK(sres(p.syscall(lin(80, rig.str("/etc/motd")))) == -20);
  CHECK(sres(p.syscall(lin(80, rig.str("/nowhere")))) == -2);
  CHECK(p.syscall(lin(80, rig.str("../.."))) == 0 && p.syscall(lin(79, cwd, 64)) == 2 && rig.bytes(cwd, 1) == "/");
  const int64_t dirfd = sres(p.syscall(lin(2, rig.str("/etc"), 0x10000)));            // O_DIRECTORY
  CHECK(dirfd >= 3);
  fd = sres(p.syscall(lin(257, dirfd, rig.str("motd"), 0)));
  CHECK(fd >= 3 && p.syscall(lin(0, fd, buf, 7)) == 7 && rig.bytes(buf, 7) == "welcome");
  CHECK(sres(p.syscall(lin(257, dirfd, rig.str("../tmp"), 0x10000))) >= 3);
  CHECK(p.syscall(lin(81, dirfd)) == 0 && p.syscall(lin(79, cwd, 64)) == 5 && rig.bytes(cwd, 4) == "/etc");      // fchdir
  CHECK(sres(p.syscall(lin(2, rig.str("/etc/motd"), 0x10000))) == -20);               // O_DIRECTORY on a file
  CHECK(sres(p.syscall(lin(2, rig.str("/etc"), 1))) == -21);                          // a directory cannot be opened for writing
  CHECK(sres(p.syscall(lin(0, dirfd, buf, 4))) == -21);

  // getdents64 lists ".", ".." and the entries.
  uint64_t entries = rig.alloc(1024);
  int64_t got = sres(p.syscall(lin(217, dirfd, entries, 1024)));
  CHECK(got > 0);
  std::vector<std::string> names;
  for (int64_t at = 0; at < got;) {
    const std::string record = rig.bytes(entries + at, 19 + 8);
    const uint16_t reclen = uint8_t(record[16]) | (uint8_t(record[17]) << 8);
    names.push_back(std::string(rig.bytes(entries + at + 19, 8).c_str()));
    at += reclen;
  }
  CHECK(names.size() == 3 && names[0] == "." && names[1] == ".." && names[2] == "motd");
  CHECK(p.syscall(lin(217, dirfd, entries, 1024)) == 0);                               // end
  CHECK(p.syscall(lin(8, dirfd, 0, 0)) == 0 && sres(p.syscall(lin(217, dirfd, entries, 1024))) == got);      // rewound
  CHECK(sres(p.syscall(lin(217, dirfd, entries, 10))) <= 0);                           // too small for any entry
  CHECK(sres(p.syscall(lin(217, fd, entries, 100))) == -20);

  // stat
  uint64_t st = rig.alloc(144);
  CHECK(p.syscall(lin(4, rig.str("/etc/motd"), st)) == 0);
  CHECK(rig.u64(st + 48) == 8);                                                        // st_size
  uint8_t mode[4];
  CHECK(rig.space.read(st + 24, ByteView(mode, 4)) && (mode[1] & 0xF0) == 0x80);     // S_IFREG
  CHECK(p.syscall(lin(4, rig.str("/etc"), st)) == 0 && rig.space.read(st + 24, ByteView(mode, 4)) && (mode[1] & 0xF0) == 0x40);   // S_IFDIR
  CHECK(sres(p.syscall(lin(4, rig.str("/etc/none"), st))) == -2);
  CHECK(p.syscall(lin(5, fd, st)) == 0 && rig.u64(st + 48) == 8);                      // fstat on an open file
  CHECK(p.syscall(lin(332, kAtFdCwd, rig.str("/etc/motd"), 0, 0x7ff, rig.alloc(256))) == 0);
  CHECK(p.syscall(lin(21, rig.str("/etc/motd"), 4)) == 0 && sres(p.syscall(lin(21, rig.str("/nope"), 0))) == -2);
  // rename
  CHECK(p.syscall(lin(82, rig.str("/home/me/note"), rig.str("/home/me/renamed"))) == 0 && read_file(fs, "/Linux/home/me/renamed") == "");
  CHECK(sres(p.syscall(lin(82, rig.str("/home/me/note"), rig.str("/x")))) == -2);
  make_file(fs, "/Linux/home/me/other", "o");
  CHECK(p.syscall(lin(82, rig.str("/home/me/renamed"), rig.str("/home/me/other"))) == 0 && read_file(fs, "/Linux/home/me/other") == "");   // replaces
  CHECK(p.syscall(lin(264, kAtFdCwd, rig.str("/home/me/other"), kAtFdCwd, rig.str("/home/me/third"))) == 0);
  // dup / fcntl
  fd = sres(p.syscall(lin(2, rig.str("/etc/motd"), 0)));
  int64_t copy = sres(p.syscall(lin(32, fd)));
  CHECK(copy > fd && p.syscall(lin(0, fd, buf, 3)) == 3 && p.syscall(lin(0, copy, buf, 3)) == 3 && rig.bytes(buf, 3) == "com");     // one shared position
  CHECK(p.syscall(lin(292, fd, 40, 0x80000)) == 40 && p.syscall(lin(72, 40, 1)) == 1);      // dup3 with O_CLOEXEC; F_GETFD
  CHECK(p.syscall(lin(33, fd, 41)) == 41 && p.syscall(lin(72, fd, 0, 50)) == 50);          // dup2; F_DUPFD
  CHECK(p.syscall(lin(72, fd, 3)) == 0 && sres(p.syscall(lin(72, 99, 3))) == -9);
  CHECK(sres(p.syscall(lin(32, 200))) == -9);
  // devices
  fd = sres(p.syscall(lin(2, rig.str("/dev/null"), 2)));
  CHECK(fd >= 3 && p.syscall(lin(1, fd, buf, 10)) == 10 && p.syscall(lin(0, fd, buf, 10)) == 0);
  fd = sres(p.syscall(lin(2, rig.str("/dev/zero"), 0)));
  CHECK(p.syscall(lin(0, fd, buf, 5000)) == 5000 && rig.bytes(buf, 1) == std::string(1, 0));
  fd = sres(p.syscall(lin(2, rig.str("/dev/urandom"), 0)));
  CHECK(p.syscall(lin(0, fd, buf, 16)) == 16 && uint8_t(rig.bytes(buf, 1)[0]) == 0xA5);
  // too many descriptors
  int opened = 0;
  for (int i = 0; i < 1100; ++i) { int64_t f = sres(p.syscall(lin(2, rig.str("/etc/motd"), 0))); if (f >= 0) ++opened; else { CHECK(f == -24); break; } }
  CHECK(opened > 100 && opened < 1100);

  // A program without a file system sees none.
  Host host2; AddressSpace space2(A);
  space2.map(0x10000, 0x1000, kProtRead | kProtWrite);
  Process bare(2, ProcessBinding{SyscallAbi::Linux, UserArch::X86_64, syscall_interface(SyscallAbi::Linux, UserArch::X86_64)}, space2, host2);
  const char path[] = "/etc/motd";
  space2.write_privileged(0x10000, ConstByteView(reinterpret_cast<const uint8_t*>(path), sizeof(path)));
  CHECK(sres(bare.syscall(lin(2, 0x10000, 0))) == -2 && sres(bare.syscall(lin(4, 0x10000, 0x10100))) == -2 && sres(bare.syscall(lin(83, 0x10000, 0))) == -2);
}

// /dev/dxg (DxgDevice.h): a character device that only takes ioctl TCOS_DXG_IOCTL_CALL, which hands the service and its parameter block to the installed handler (win32k's
// Direct3D layer; a stand-in here) and writes its status back into the TcosDxgCall.
static uint32_t g_dxg_service = 0;
static uint64_t g_dxg_params = 0;
static bool fake_dxg(Process&, uint32_t service, uint64_t params, uint32_t* status) {
  if (service != TCOS_DXG_ENUM_ADAPTERS2) return false;      // (only "one service" exists here)
  g_dxg_service = service, g_dxg_params = params;
  *status = 0xC0000123u;
  return true;
}
static uint64_t g_gl_request = 0;
static uint32_t fake_gl(Process&, uint64_t request) {
  g_gl_request = request;
  return 0xC000000Du;      // STATUS_INVALID_PARAMETER: what the GL answered
}

static void test_dxg_device() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  Rig rig(SyscallAbi::Linux, fs);
  Process& p = *rig.process;
  const int64_t fd = sres(p.syscall(lin(257, kAtFdCwd, rig.str("/dev/dxg"), 2 | 0x80000)));      // O_RDWR | O_CLOEXEC
  CHECK(fd >= 3);
  const uint64_t buf = rig.alloc(256);
  CHECK(sres(p.syscall(lin(0, fd, buf, 16))) == -22 && sres(p.syscall(lin(1, fd, buf, 16))) == -22);      // no read, no write
  CHECK(p.syscall(lin(5, fd, buf)) == 0 && (rig.u64(buf + 24) & 0xFFFFFFFFu & 0170000u) == 020000u);      // fstat: a character device (st_mode at 24)
  CHECK(sres(p.syscall(lin(8, fd, 0, 0))) == -29);      // lseek: ESPIPE

  // The call block: service, status, params.
  const uint64_t call = rig.alloc(16);
  auto put_call = [&](uint32_t service, uint64_t params) {
    uint8_t raw[16] = {};
    for (int i = 0; i < 4; ++i) raw[i] = uint8_t(service >> (8 * i));
    for (int i = 0; i < 8; ++i) raw[8 + i] = uint8_t(params >> (8 * i));
    CHECK(rig.space.write_privileged(call, ConstByteView(raw, 16)));
  };
  put_call(TCOS_DXG_ENUM_ADAPTERS2, 0x12345678);
  linuxabi::set_dxg_service_handler(nullptr);
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_CALL, call))) == -19);      // no Direct3D layer: ENODEV
  linuxabi::set_dxg_service_handler(&fake_dxg);
  CHECK(sres(p.syscall(lin(16, fd, 0x5401, call))) == -25);                      // another request (TCGETS): ENOTTY
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_CALL, 0))) == -14);            // no call block: EFAULT
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_CALL, 0x7FFF0000))) == -14);   // an unmapped one
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_CALL, 0x2FFF8))) == -14);      // one that runs off the end of the mapping
  CHECK(sres(p.syscall(lin(16, fd, uint64_t{0xFFFFFFFF00000000ull} | TCOS_DXG_IOCTL_CALL, call))) == 0);      // (the request is 32 bits: the rest is ignored)
  CHECK(g_dxg_service == TCOS_DXG_ENUM_ADAPTERS2 && g_dxg_params == 0x12345678 && rig.bytes(call + 4, 4) == std::string("\x23\x01\x00\xC0", 4));      // status written back
  put_call(42, 0);
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_CALL, call))) == -22);      // not a D3DKMT service: EINVAL
  const int64_t null_fd = sres(p.syscall(lin(2, rig.str("/dev/null"), 2)));
  CHECK(sres(p.syscall(lin(16, null_fd, TCOS_DXG_IOCTL_CALL, call))) == -25);      // only /dev/dxg takes it
  CHECK(sres(p.syscall(lin(16, 900, TCOS_DXG_IOCTL_CALL, call))) == -9);
  linuxabi::set_dxg_service_handler(nullptr);

  // The kernel's OpenGL (TCOS_DXG_IOCTL_GL): request (8), status (4), reserved (4). It needs no Direct3D layer, only the GL.
  uint8_t gl_block[16] = {};
  for (int i = 0; i < 8; ++i) gl_block[i] = uint8_t(uint64_t{0xABCDEF012345} >> (8 * i));
  CHECK(rig.space.write_privileged(call, ConstByteView(gl_block, 16)));
  linuxabi::set_gl_request_handler(nullptr);
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_GL, call))) == -19);      // no OpenGL: ENODEV
  linuxabi::set_gl_request_handler(&fake_gl);
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_GL, 0))) == -14);
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_GL, 0x2FFF8))) == -14);      // runs off the end of the mapping
  CHECK(sres(p.syscall(lin(16, fd, TCOS_DXG_IOCTL_GL, call))) == 0);
  CHECK(g_gl_request == 0xABCDEF012345ull && rig.bytes(call + 8, 4) == std::string("\x0D\x00\x00\xC0", 4));      // the status written back
  CHECK(sres(p.syscall(lin(16, null_fd, TCOS_DXG_IOCTL_GL, call))) == -25);      // only /dev/dxg
  linuxabi::set_gl_request_handler(nullptr);
}

// --- Windows --------------------------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kStack = 0x1F000;
struct NtRig : Rig {
  explicit NtRig(filesystem::IFileSystem& fs) : Rig(SyscallAbi::Windows, fs) {}
  void put64(uint64_t at, uint64_t v) { CHECK(process->write_user_u64(at, v)); }
  // A UNICODE_STRING in memory.
  uint64_t unicode(const std::string& narrow) {
    const uint64_t buffer = alloc(narrow.size() * 2 + 2), at = alloc(16);
    for (size_t i = 0; i < narrow.size(); ++i) {
      uint8_t c[2] = {uint8_t(narrow[i]), 0};
      CHECK(space.write_privileged(buffer + i * 2, ConstByteView(c, 2)));
    }
    uint8_t h[16] = {};
    h[0] = uint8_t(narrow.size() * 2); h[1] = uint8_t((narrow.size() * 2) >> 8); h[2] = h[0] + 2;
    for (int i = 0; i < 8; ++i) h[8 + i] = uint8_t(buffer >> (8 * i));
    CHECK(space.write_privileged(at, ConstByteView(h, 16)));
    return at;
  }
  // OBJECT_ATTRIBUTES for a name (and optionally a directory handle).
  uint64_t attributes(const std::string& name, uint64_t root = 0) {
    const uint64_t us = unicode(name), at = alloc(48);
    put64(at, 0x30); put64(at + 8, root); put64(at + 16, us); put64(at + 24, 0x40); put64(at + 32, 0); put64(at + 40, 0);
    return at;
  }
  uint32_t call(WindowsSyscallNumber n, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0, std::vector<uint64_t> stack = {}) {
    for (size_t i = 0; i < stack.size(); ++i) put64(kStack + 0x28 + i * 8, stack[i]);
    SyscallRequest r;
    r.number = uint64_t(n); r.args[0] = a0; r.args[1] = a1; r.args[2] = a2; r.args[3] = a3; r.user_stack = kStack;
    return uint32_t(process->syscall(r));
  }
  struct Opened { uint32_t status; uint64_t handle, information; };
  Opened create(const std::string& name, uint32_t access, uint32_t disposition, uint32_t options) {
    const uint64_t handle = alloc(8), iosb = alloc(16);
    put64(handle, 0);
    // (synchronous calls need the right to wait for the file, SYNCHRONIZE, which Windows looks for before anything else: the callers here only mean to test the name)
    if (options & 0x30) access |= 0x100000;
    const uint32_t status = call(WindowsSyscallNumber::NtCreateFile, handle, access, attributes(name), iosb, {0, 0x80, 7, disposition, options, 0, 0});
    return {status, u64(handle), u64(iosb + 8)};
  }
  uint32_t read(uint64_t h, uint64_t buffer, uint64_t length, uint64_t offset_pointer, uint64_t* done = nullptr) {
    const uint64_t iosb = alloc(16);
    const uint32_t st = call(WindowsSyscallNumber::NtReadFile, h, 0, 0, 0, {iosb, buffer, length, offset_pointer, 0});
    if (done) *done = u64(iosb + 8);
    return st;
  }
  uint32_t write(uint64_t h, const std::string& text, uint64_t offset_pointer) {
    const uint64_t iosb = alloc(16);
    return call(WindowsSyscallNumber::NtWriteFile, h, 0, 0, 0, {iosb, str(text), text.size(), offset_pointer, 0});
  }
  uint64_t offset(uint64_t v) { const uint64_t at = alloc(8); put64(at, v); return at; }
  uint32_t query(uint64_t h, uint64_t buffer, uint32_t length, uint32_t info_class) {
    return call(WindowsSyscallNumber::NtQueryInformationFile, h, alloc(16), buffer, length, {info_class});
  }
};

static std::string wide(NtRig& rig, uint64_t at, uint64_t bytes) {
  std::string out;
  for (uint64_t i = 0; i < bytes; i += 2) out.push_back(rig.bytes(at + i, 1)[0]);
  return out;
}

// Reads the names out of a buffer of FILE_BOTH_DIRECTORY_INFORMATION (class 3) records.
static std::vector<std::string> both_names(NtRig& rig, uint64_t buffer) {
  std::vector<std::string> names;
  for (uint64_t at = buffer;;) {
    const std::string h = rig.bytes(at, 94);
    const uint32_t next = uint8_t(h[0]) | (uint8_t(h[1]) << 8) | (uint8_t(h[2]) << 16) | (uint32_t(uint8_t(h[3])) << 24);
    const uint32_t length = uint8_t(h[60]) | (uint8_t(h[61]) << 8);
    names.push_back(wide(rig, at + 94, length));
    if (next == 0) break;
    at += next;
  }
  return names;
}

static void test_windows_files() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  NtRig rig(fs);
  Process& p = *rig.process;
  const uint32_t kGenericRead = 0x80000000u, kGenericWrite = 0x40000000u, kSync = 0x100000, kOptions = 0x60;      // synchronous, non-alert

  // C:\hello.txt is /Windows/hello.txt.
  NtRig::Opened o = rig.create("\\??\\C:\\hello.txt", kGenericRead | kSync, 1, kOptions | 0x40);
  CHECK(o.status == 0 && o.information == 1 && o.handle >= 16);
  const uint64_t buf = rig.alloc(64);
  uint64_t done = 0;
  CHECK(rig.read(o.handle, buf, 64, 0, &done) == 0 && done == 12 && rig.bytes(buf, 12) == "windows file");
  CHECK(rig.read(o.handle, buf, 64, 0, &done) == 0xC0000011u && done == 0);                // end of file
  CHECK(rig.read(o.handle, buf, 5, rig.offset(8), &done) == 0 && done == 4 && rig.bytes(buf, 4) == "file");     // explicit offset
  CHECK(rig.read(o.handle, buf, 5, rig.offset(0), &done) == 0 && rig.bytes(buf, 5) == "windo" && rig.read(o.handle, buf, 3, 0, &done) == 0 && rig.bytes(buf, 3) == "ws ");   // and the position follows it
  CHECK(rig.write(o.handle, "x", 0) == 0xC0000022u);                                      // opened for reading only
  // information
  const uint64_t info = rig.alloc(64);
  CHECK(rig.query(o.handle, info, 24, 5) == 0 && rig.u64(info + 8) == 12 && rig.bytes(info + 21, 1)[0] == 0);    // standard: EndOfFile, not a directory
  CHECK(rig.query(o.handle, info, 8, 14) == 0 && rig.u64(info) == 8);                           // position
  CHECK(rig.query(o.handle, info, 40, 4) == 0 && rig.bytes(info + 32, 1)[0] == char(0x20));    // basic: FILE_ATTRIBUTE_NORMAL
  CHECK(rig.query(o.handle, info, 56, 34) == 0 && rig.u64(info + 40) == 12);                   // network open
  CHECK(rig.query(o.handle, info, 4, 5) == 0xC0000004u && rig.query(o.handle, info, 64, 99) == 0xC0000003u);
  CHECK(rig.query(o.handle, info, 64, 9) == 0 && rig.bytes(info, 1)[0] == 20 && wide(rig, info + 4, 20) == "\\hello.txt");     // FileNameInformation: the path on the volume
  // set position, end of file
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, o.handle, rig.alloc(16), rig.offset(2), 8, {14}) == 0);
  CHECK(rig.read(o.handle, buf, 4, 0, &done) == 0 && rig.bytes(buf, 4) == "ndow");
  CHECK(p.syscall(SyscallRequest()) != 0 || true);
  CHECK(rig.call(WindowsSyscallNumber::NtClose, o.handle) == 0 && rig.call(WindowsSyscallNumber::NtClose, o.handle) == 0xC0000008u);
  CHECK(rig.read(o.handle, buf, 4, 0) == 0xC0000008u);

  // C:\Users\Public\Desktop is the user's files (/Desktop), names in any case; the folder of that name in /Windows is hidden
  CHECK(fs.create_directory("/Windows/Users/Public") == Status::Ok && fs.create_directory("/Windows/Users/Public/Desktop") == Status::Ok);
  make_file(fs, "/Windows/Users/Public/Desktop/hidden.txt", "hidden");
  {
    NtRig::Opened d = rig.create("\\??\\C:\\Users\\Public\\Desktop\\Documents\\note.txt", kGenericRead | kSync, 1, kOptions | 0x40);
    CHECK(d.status == 0 && rig.read(d.handle, buf, 64, 0, &done) == 0 && done == 11 && rig.bytes(buf, 11) == "user's note");
    if (d.status == 0) rig.call(WindowsSyscallNumber::NtClose, d.handle);
    d = rig.create("\\??\\c:\\users\\PUBLIC\\desktop\\documents\\NOTE.TXT", kGenericRead | kSync, 1, kOptions | 0x40);
    CHECK(d.status == 0);
    if (d.status == 0) rig.call(WindowsSyscallNumber::NtClose, d.handle);
    CHECK(rig.create("\\??\\C:\\Users\\Public\\Desktop\\hidden.txt", kGenericRead, 1, kOptions).status == 0xC0000034u);
    CHECK(rig.create("\\??\\C:\\Users\\Public\\Desktop\\..\\..\\..\\..\\secret.txt", kGenericRead, 1, kOptions).status == 0xC0000033u);      // (an NT name has no ".." components)
    d = rig.create("\\??\\C:\\Users\\Public\\Desktopx", kGenericRead, 1, kOptions);
    CHECK(d.status == 0xC0000034u);      // (not the mount)
    String v(A);
    CHECK(filesystem::layout::windows_view_of("/Desktop/Documents/a b.txt", &v) && v.view() == StringView("C:\\Users\\Public\\Desktop\\Documents\\a b.txt"));
    CHECK(filesystem::layout::windows_view_of("/Desktop", &v) && v.view() == StringView("C:\\Users\\Public\\Desktop"));
    CHECK(filesystem::layout::windows_view_of("/Windows/Temp/t.txt", &v) && v.view() == StringView("C:\\Temp\\t.txt"));
    CHECK(filesystem::layout::windows_view_of("/Windows", &v) && v.view() == StringView("C:\\"));
    CHECK(!filesystem::layout::windows_view_of("/Windows/users/public/desktop/hidden.txt", &v) && !filesystem::layout::windows_view_of("/Linux/etc", &v));
    CHECK(!filesystem::layout::windows_view_of("/Desktopx/a", &v) && !filesystem::layout::windows_view_of("/AppStore/Browser", &v));
    CHECK(filesystem::layout::windows_view_of("/Windows/Users/Public/Desktopx", &v) && v.view() == StringView("C:\\Users\\Public\\Desktopx"));
    CHECK(filesystem::layout::system_path_of_windows("C:\\Users\\Public\\Desktop\\Pictures\\p.png", &v) && v.view() == StringView("/Desktop/Pictures/p.png"));
    CHECK(filesystem::layout::system_path_of_windows("c:/users/public/DESKTOP/", &v) && v.view() == StringView("/Desktop"));
    CHECK(filesystem::layout::system_path_of_windows("C:\\Temp\\x", &v) && v.view() == StringView("/Windows/Temp/x"));
    CHECK(filesystem::layout::system_path_of_windows("C:\\", &v) && v.view() == StringView("/Windows"));
    CHECK(!filesystem::layout::system_path_of_windows("D:\\x", &v) && !filesystem::layout::system_path_of_windows("x", &v) && !filesystem::layout::system_path_of_windows("C:x", &v));
  }

  // Errors.
  CHECK(rig.create("\\??\\C:\\missing.txt", kGenericRead, 1, kOptions).status == 0xC0000034u);              // name not found
  CHECK(rig.create("\\??\\C:\\nodir\\file.txt", kGenericRead, 1, kOptions).status == 0xC000003Au);           // path not found
  CHECK(rig.create("\\??\\D:\\x", kGenericRead, 1, kOptions).status == 0xC000003Au);                          // no such drive: no \??\D: link to follow
  CHECK(rig.create("\\??\\C:\\a<b", kGenericRead, 1, kOptions).status == 0xC0000033u);
  CHECK(rig.create("\\??\\C:\\etc\\motd", kGenericRead, 1, kOptions).status == 0xC000003Au);                 // the Linux tree is not here
  CHECK(rig.create("\\??\\C:\\..\\..\\secret.txt", kGenericRead, 1, kOptions).status == 0xC0000033u);        // an NT name has no ".." components
  CHECK(rig.create("\\??\\C:\\..\\..\\Linux\\etc\\motd", kGenericRead, 1, kOptions).status == 0xC0000033u);   // (nor does this one reach the Linux tree)
  CHECK(rig.create("\\??\\C:\\Temp", kGenericRead, 1, 0x40).status == 0xC00000BAu);                          // FILE_NON_DIRECTORY_FILE on a directory
  CHECK(rig.create("\\??\\C:\\hello.txt", kGenericRead, 1, 1).status == 0xC0000103u);                        // FILE_DIRECTORY_FILE on a file
  CHECK(rig.create("\\??\\C:\\hello.txt", kGenericRead, 9, kOptions).status == 0xC000000Du);                 // bad disposition
  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, 0xDEAD0000, kGenericRead | kSync, rig.attributes("\\??\\C:\\hello.txt"), rig.alloc(16), {0, 0x80, 7, 1, kOptions, 0, 0}) == 0xC0000005u);

  // Create, write, append, overwrite.
  o = rig.create("\\??\\C:\\Temp\\out.txt", kGenericWrite | kSync, 2, kOptions);                             // FILE_CREATE
  CHECK(o.status == 0 && o.information == 2);
  CHECK(rig.write(o.handle, "hello ", 0) == 0 && rig.write(o.handle, "world", 0) == 0);                       // the file pointer advances
  CHECK(rig.write(o.handle, "!", rig.offset(0xFFFFFFFFFFFFFFFFull)) == 0);                                   // FILE_WRITE_TO_END_OF_FILE
  CHECK(rig.write(o.handle, "J", rig.offset(0)) == 0);
  CHECK(rig.read(o.handle, buf, 4, 0) == 0xC0000022u);                                                       // write-only
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, o.handle, rig.alloc(16), rig.offset(11), 8, {20}) == 0);   // EndOfFile = 11
  CHECK(rig.call(WindowsSyscallNumber::NtFlushBuffersFile, o.handle, rig.alloc(16)) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtClose, o.handle) == 0);
  CHECK(read_file(fs, "/Windows/Temp/out.txt") == "Jello world");
  CHECK(rig.create("\\??\\C:\\Temp\\out.txt", kGenericWrite, 2, kOptions).status == 0xC0000035u);              // FILE_CREATE on an existing file
  o = rig.create("\\??\\C:\\Temp\\out.txt", kGenericWrite | kSync, 5, kOptions);                             // FILE_OVERWRITE_IF
  CHECK(o.status == 0 && o.information == 3 && read_file(fs, "/Windows/Temp/out.txt") == "");
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  o = rig.create("\\??\\C:\\Temp\\fresh.txt", kGenericWrite, 3, kOptions);                                   // FILE_OPEN_IF creates
  CHECK(o.status == 0 && o.information == 2);
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  o = rig.create("\\??\\C:\\Temp\\out.txt", kGenericRead | kGenericWrite, 0, kOptions);                      // FILE_SUPERSEDE
  CHECK(o.status == 0 && o.information == 0);
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  CHECK(read_file(fs, "/Linux/Temp/out.txt") == "<missing>");

  // Directories and listings.
  o = rig.create("\\??\\C:\\newdir", kGenericRead | kSync, 2, 1);                                            // FILE_CREATE | FILE_DIRECTORY_FILE
  CHECK(o.status == 0 && o.information == 2);
  filesystem::DirectoryEntry entry;
  CHECK(fs.stat("/Windows/newdir", &entry) == Status::Ok && entry.type == NodeType::Directory);
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  o = rig.create("\\??\\C:\\", kGenericRead | kSync, 1, 1 | 0x20);
  CHECK(o.status == 0);
  const uint64_t list = rig.alloc(4096), iosb = rig.alloc(16);
  uint32_t st = rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 3, 0, 0, 1});
  CHECK(st == 0);
  std::vector<std::string> names = both_names(rig, list);
  CHECK(names.size() == 4 && names[0] != "." && names[0] != "..");      // (the root of a drive has no "." and "..")
  bool has_hello = false, has_users = false;
  for (auto& n : names) { has_hello |= n == "hello.txt"; has_users |= n == "Users"; }
  CHECK(has_hello && has_users && rig.u64(iosb + 8) > 100);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 3, 0, 0, 0}) == 0x80000006u);   // no more files
  // a pattern, restarting, and one entry at a time
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 3, 0, rig.unicode("*.TXT"), 1}) == 0);
  names = both_names(rig, list);
  CHECK(names.size() == 1 && names[0] == "hello.txt");
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 3, 0, 0, 0}) == 0x80000006u);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 12, 1, rig.unicode("*"), 1}) == 0);      // FileNamesInformation, one entry
  CHECK(rig.u64(list) == 0 || rig.bytes(list, 1)[0] == 0);                                           // NextEntryOffset 0 = last
  CHECK(wide(rig, list + 12, uint8_t(rig.bytes(list + 8, 1)[0])) != ".");
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 12, 1, 0, 0}) == 0);
  CHECK(wide(rig, list + 12, uint8_t(rig.bytes(list + 8, 1)[0])) != "..");
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 20, 3, 1, 0, 1}) == 0xC0000004u);          // buffer too small for the record without its name: STATUS_INFO_LENGTH_MISMATCH
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 77, 0, 0, 1}) == 0xC0000003u);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, 0, 0, 0, 0, {iosb, list, 4096, 3, 0, 0, 1}) == 0xC0000008u);
  // a buffer that holds some entries: the rest come with the next call, none lost
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 250, 3, 0, rig.unicode("*"), 1}) == 0);
  size_t first = both_names(rig, list).size();
  CHECK(first >= 1 && first < 6);
  size_t total = first;
  for (int i = 0; i < 10; ++i) {
    st = rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 250, 3, 0, 0, 0});
    if (st != 0) { CHECK(st == 0x80000006u); break; }
    total += both_names(rig, list).size();
  }
  CHECK(total == 4);
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  // a file is not a directory
  o = rig.create("\\??\\C:\\hello.txt", kGenericRead, 1, kOptions);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, o.handle, 0, 0, 0, {iosb, list, 4096, 3, 0, 0, 1}) == 0xC000000Du);      // (the file system refuses it on a file)
  // relative to a directory handle
  const NtRig::Opened dir = rig.create("\\??\\C:\\Temp", kGenericRead | kSync, 1, 1);
  const uint64_t out = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtOpenFile, out, kGenericRead | kSync, rig.attributes("fresh.txt", dir.handle), iosb, {7, kOptions}) == 0);
  CHECK(rig.u64(out) >= 16);
  CHECK(rig.call(WindowsSyscallNumber::NtOpenFile, out, kGenericRead | kSync, rig.attributes("nothing.txt", dir.handle), iosb, {7, kOptions}) == 0xC0000034u);
  CHECK(rig.call(WindowsSyscallNumber::NtOpenFile, out, kGenericRead | kSync, rig.attributes("x", 4), iosb, {7, kOptions}) == 0xC0000008u);        // a console handle is not a directory
  rig.call(WindowsSyscallNumber::NtClose, rig.u64(out));

  // attributes, delete, rename, delete-on-close
  const uint64_t basic = rig.alloc(40);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryAttributesFile, rig.attributes("\\??\\C:\\hello.txt"), basic) == 0 && rig.bytes(basic + 32, 1)[0] == char(0x20));
  CHECK(rig.call(WindowsSyscallNumber::NtQueryAttributesFile, rig.attributes("\\??\\C:\\Temp"), basic) == 0 && rig.bytes(basic + 32, 1)[0] == 0x10);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryAttributesFile, rig.attributes("\\??\\C:\\nope"), basic) == 0xC0000034u);
  CHECK(rig.call(WindowsSyscallNumber::NtDeleteFile, rig.attributes("\\??\\C:\\Temp\\fresh.txt")) == 0 && read_file(fs, "/Windows/Temp/fresh.txt") == "<missing>");
  CHECK(rig.call(WindowsSyscallNumber::NtDeleteFile, rig.attributes("\\??\\C:\\Temp\\fresh.txt")) == 0xC0000034u);
  CHECK(rig.call(WindowsSyscallNumber::NtDeleteFile, rig.attributes("\\??\\C:\\")) == 0xC0000022u);
  o = rig.create("\\??\\C:\\Temp\\gone.txt", kGenericWrite | 0x10000, 2, kOptions | 0x1000);                // FILE_DELETE_ON_CLOSE
  CHECK(o.status == 0 && read_file(fs, "/Windows/Temp/gone.txt") == "");
  CHECK(rig.call(WindowsSyscallNumber::NtClose, o.handle) == 0 && read_file(fs, "/Windows/Temp/gone.txt") == "<missing>");
  // names do not care about case: a file made as Case.Test is found as case.test, in a directory spelled differently too, and creating over it opens the same file
  o = rig.create("\\??\\C:\\Temp\\Case.Test", kGenericWrite, 2, kOptions);
  CHECK(o.status == 0 && read_file(fs, "/Windows/Temp/Case.Test") == "");
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  o = rig.create("\\??\\C:\\TEMP\\case.test", kGenericRead, 1, kOptions);
  CHECK(o.status == 0);
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  o = rig.create("\\??\\C:\\temp\\CASE.TEST", kGenericWrite, 5, kOptions);      // FILE_OPEN_IF
  CHECK(o.status == 0 && read_file(fs, "/Windows/Temp/CASE.TEST") == "<missing>" && read_file(fs, "/Windows/Temp/Case.Test") == "");
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  o = rig.create("\\??\\C:\\Temp\\moved.txt", kGenericWrite | kGenericRead | 0x10000 /* DELETE: a rename takes it */, 2, kOptions);
  rig.write(o.handle, "data", 0);
  // FILE_RENAME_INFORMATION: ReplaceIfExists, RootDirectory, FileNameLength, FileName
  const std::string target = "\\??\\C:\\Temp\\renamed.txt";
  const uint64_t rename_info = rig.alloc(20 + target.size() * 2);
  rig.put64(rename_info, 0); rig.put64(rename_info + 8, 0);
  uint8_t len[4] = {uint8_t(target.size() * 2), 0, 0, 0};
  CHECK(rig.space.write_privileged(rename_info + 16, ConstByteView(len, 4)));
  for (size_t i = 0; i < target.size(); ++i) { uint8_t c[2] = {uint8_t(target[i]), 0}; CHECK(rig.space.write_privileged(rename_info + 20 + i * 2, ConstByteView(c, 2))); }
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, o.handle, rig.alloc(16), rename_info, 20 + target.size() * 2, {10}) == 0);
  CHECK(read_file(fs, "/Windows/Temp/renamed.txt") == "data" && read_file(fs, "/Windows/Temp/moved.txt") == "<missing>");
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, o.handle, rig.alloc(16), rename_info, 20 + target.size() * 2, {10}) == 0);      // the name it has already: nothing to do
  rig.call(WindowsSyscallNumber::NtClose, o.handle);
  // NtQueryVolumeInformationFile(FileFsDeviceInformation): a console is FILE_DEVICE_CONSOLE, a file is on a disk.
  {
    const uint64_t device = rig.alloc(8), status_block = rig.alloc(16);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, 8, status_block, device, 8, {4}) == 0 && rig.bytes(device, 1)[0] == 0x50);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, 4, status_block, device, 8, {4}) == 0 && rig.bytes(device, 1)[0] == 0x50);
    NtRig::Opened disk = rig.create("\\??\\C:\\hello.txt", 0x80000000u | 0x100000, 1, 0x60);
    CHECK(disk.status == 0 && rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, device, 8, {4}) == 0 && rig.bytes(device, 1)[0] == 7);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, device, 4, {4}) == 0xC0000004u);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, device, 8, {99}) == 0xC0000003u);
    {      // the size, attribute and full size information come from the file system underneath
      const uint64_t size = rig.alloc(32), attributes = rig.alloc(64), full = rig.alloc(32);
      CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, size, 24, {3}) == 0 && rig.bytes(size, 24)[16] == 8 && rig.bytes(size, 24)[20] == 0);      // 8 sectors of 512 bytes per unit
      CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, attributes, 64, {5}) == 0 && uint8_t(rig.bytes(attributes, 12)[4]) == 255);      // names up to 255 characters
      CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, full, 32, {7}) == 0 && rig.bytes(full, 32)[24] == 8);
      CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, disk.handle, status_block, size, 8, {3}) == 0xC0000004u);
    }
    CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, 400, status_block, device, 8, {4}) == 0xC0000008u);
    rig.call(WindowsSyscallNumber::NtClose, disk.handle);
  }
  // A 32-bit argument (ULONG, BOOLEAN) arrives with whatever is in the upper half of its register or stack slot: the services must not look at it.
  {
    const uint64_t junk = 0xDEADBEEF00000000ull, status_block = rig.alloc(16), buffer = rig.alloc(256);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryVolumeInformationFile, 8, status_block, buffer, 8 | junk, {4 | junk}) == 0 && rig.bytes(buffer, 1)[0] == 0x50);
    NtRig::Opened f = rig.create("\\??\\C:\\hello.txt", 0x80000000u | 0x100000, 1, 0x60);
    CHECK(f.status == 0);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryInformationFile, f.handle, status_block, buffer, 24 | junk, {5 | junk}) == 0 && rig.u64(buffer + 8) == 12);
    CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, f.handle, status_block, rig.offset(3), 8 | junk, {14 | junk}) == 0);
    uint64_t done = 0;
    CHECK(rig.read(f.handle, buffer, 4 | junk, 0, &done) == 0 && done == 4 && rig.bytes(buffer, 4) == "dows");
    rig.call(WindowsSyscallNumber::NtClose, f.handle);
    NtRig::Opened d = rig.create("\\??\\C:\\", 0x80000000u | 0x100000, 1, 0x21);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, d.handle, 0, 0, 0, {status_block, buffer, 256 | junk, 12 | junk, 1 | junk, 0, 1 | junk}) == 0);
    rig.call(WindowsSyscallNumber::NtClose, d.handle);
    CHECK(rig.call(WindowsSyscallNumber::NtQueryInformationProcess, ~uint64_t{0}, 26 | junk, buffer, 8 | junk, {0}) == 0);      // ProcessWow64Information
  }
  // console handles still work through the same services
  CHECK(rig.write(8, "to the console", 0) == 0 && rig.host.out == "to the console");
  CHECK(rig.query(8, info, 40, 4) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtQueryDirectoryFile, 8, 0, 0, 0, {iosb, list, 4096, 3, 0, 0, 1}) == 0xC0000024u);      // (not a directory of a file system)
}

// A trivial ISystemSync for change-notification tests: every wait here is a zero-timeout poll (is it signalled right now?), never a real block, so there is nothing
// for lock/unlock/wait/notify_all to actually do.
struct NoWaitSync final : ISystemSync {
  void lock() override {}
  void unlock() override {}
  bool wait(uint64_t) override { return false; }
  void notify_all() override {}
};

static void test_change_notifications() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  static NoWaitSync sync;      // (static: the system's unix socket manager, made on first use, keeps the sync of the objects it was made with)
  ObjectManager objects(sync);
  objects.set_allocator(&A);
  set_system_objects(&objects);
  NtRig rig(fs);
  const uint32_t kGenericRead = 0x80000000u, kSync = 0x100000, kOptions = 0x60;

  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, rig.alloc(8), kGenericRead | kSync, rig.attributes("\\??\\C:\\watched"), rig.alloc(16), {0, 0x80, 7, 2, 1, 0, 0}) == 0);
  const uint64_t handle_at = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateChangeNotification, rig.attributes("\\??\\C:\\watched"), 0, 0x1FF, handle_at) == 0);
  const uint64_t handle = rig.u64(handle_at);
  CHECK(handle != 0);
  auto signalled = [&] { return rig.call(WindowsSyscallNumber::NtWaitForSingleObject, handle, 0, rig.offset(0)) == 0; };
  auto reset = [&] { return rig.call(WindowsSyscallNumber::NtResetEvent, handle, 0) == 0; };

  CHECK(!signalled());      // nothing has happened yet
  NtRig::Opened new_file = rig.create("\\??\\C:\\watched\\new.txt", kGenericRead, 2, kOptions);      // FILE_CREATE directly under it
  CHECK(new_file.status == 0);
  rig.call(WindowsSyscallNumber::NtClose, new_file.handle);      // closed, so NtDeleteFile below is not refused as busy
  CHECK(signalled());
  CHECK(reset() && !signalled());      // FindNextChangeNotification re-arms it

  // a change in an unrelated, sibling directory does not fire a non-subtree watch
  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, rig.alloc(8), kGenericRead | kSync, rig.attributes("\\??\\C:\\elsewhere"), rig.alloc(16), {0, 0x80, 7, 2, 1, 0, 0}) == 0);
  CHECK(rig.create("\\??\\C:\\elsewhere\\x.txt", kGenericRead, 2, kOptions).status == 0);
  CHECK(!signalled());

  // deleting a file fires it too
  CHECK(rig.call(WindowsSyscallNumber::NtDeleteFile, rig.attributes("\\??\\C:\\watched\\new.txt")) == 0);
  CHECK(signalled() && reset());

  // a subtree watch fires for a change arbitrarily deep underneath, a plain (non-subtree) one does not
  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, rig.alloc(8), kGenericRead | kSync, rig.attributes("\\??\\C:\\watched\\deep"), rig.alloc(16), {0, 0x80, 7, 2, 1, 0, 0}) == 0);
  CHECK(signalled() && reset());      // the "deep" subdirectory's own creation already counts, directly under \watched
  const uint64_t subtree_handle_at = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateChangeNotification, rig.attributes("\\??\\C:\\watched"), 1, 0x1FF, subtree_handle_at) == 0);
  const uint64_t subtree_handle = rig.u64(subtree_handle_at);
  auto subtree_signalled = [&] { return rig.call(WindowsSyscallNumber::NtWaitForSingleObject, subtree_handle, 0, rig.offset(0)) == 0; };
  CHECK(rig.create("\\??\\C:\\watched\\deep\\inside.txt", kGenericRead, 2, kOptions).status == 0);
  CHECK(subtree_signalled() && !signalled());      // the plain watch on \watched itself does not see into \watched\deep

  // a symbolic link is a new directory entry too
  CHECK(!signalled());
  const uint64_t target = rig.unicode("new.txt");
  CHECK(rig.call(WindowsSyscallNumber::NtCreateSymbolicLink, rig.attributes("\\??\\C:\\watched\\link.txt"), target, 0) == 0);
  CHECK(signalled() && reset());

  // errors: not a directory, and a nonexistent path
  const uint64_t bad1 = rig.alloc(8), bad2 = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, rig.alloc(8), kGenericRead | kSync, rig.attributes("\\??\\C:\\hello.txt"), rig.alloc(16), {0, 0x80, 7, 1, kOptions | 0x40, 0, 0}) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateChangeNotification, rig.attributes("\\??\\C:\\hello.txt"), 0, 0, bad1) == 0xC0000103u);      // STATUS_NOT_A_DIRECTORY
  CHECK(rig.call(WindowsSyscallNumber::NtCreateChangeNotification, rig.attributes("\\??\\C:\\nosuchdir"), 0, 0, bad2) == 0xC0000034u);      // STATUS_OBJECT_NAME_NOT_FOUND
  CHECK(rig.call(WindowsSyscallNumber::NtCreateChangeNotification, rig.attributes("\\??\\C:\\nosuchdir\\sub"), 0, 0, bad2) == 0xC000003Au);      // STATUS_OBJECT_PATH_NOT_FOUND

  rig.call(WindowsSyscallNumber::NtClose, handle);
  rig.call(WindowsSyscallNumber::NtClose, subtree_handle);
  set_system_objects(nullptr);
}

// FILE_ACTION_ADDED/REMOVED/RENAMED_OLD_NAME/RENAMED_NEW_NAME records (NextEntryOffset, Action, FileNameLength, FileName) chained in one buffer.
struct NotifyRecord { uint32_t action; std::string name; };
static std::vector<NotifyRecord> notify_records(NtRig& rig, uint64_t at, uint64_t used) {
  std::vector<NotifyRecord> out;
  for (uint64_t off = 0;;) {
    const std::string h = rig.bytes(at + off, 12);
    const uint32_t next = uint8_t(h[0]) | (uint8_t(h[1]) << 8) | (uint32_t(uint8_t(h[2])) << 16) | (uint32_t(uint8_t(h[3])) << 24);
    const uint32_t action = uint8_t(h[4]) | (uint8_t(h[5]) << 8) | (uint32_t(uint8_t(h[6])) << 16) | (uint32_t(uint8_t(h[7])) << 24);
    const uint32_t name_len = uint8_t(h[8]) | (uint8_t(h[9]) << 8) | (uint32_t(uint8_t(h[10])) << 16) | (uint32_t(uint8_t(h[11])) << 24);
    out.push_back({action, wide(rig, at + off + 12, name_len)});
    if (next == 0) break;
    off += next;
    if (off >= used) break;
  }
  return out;
}

static void test_read_directory_changes() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  static NoWaitSync sync;      // (static: the system's unix socket manager, made on first use, keeps the sync of the objects it was made with)
  ObjectManager objects(sync);
  objects.set_allocator(&A);
  set_system_objects(&objects);
  NtRig rig(fs);
  const uint32_t kGenericRead = 0x80000000u, kSync = 0x100000;

  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, rig.alloc(8), kGenericRead | kSync, rig.attributes("\\??\\C:\\watched"), rig.alloc(16), {0, 0x80, 7, 2, 1, 0, 0}) == 0);
  NtRig::Opened dir = rig.create("\\??\\C:\\watched", kGenericRead | kSync, 1 /* FILE_OPEN */, 1 /* FILE_DIRECTORY_FILE */);
  CHECK(dir.status == 0);
  // A real program always calls ReadDirectoryChangesW (arming the watch) *before* the change it is meant to catch, typically with OVERLAPPED so the call does not
  // block its only thread while waiting; this single-threaded, synchronous fixture has no second thread to make a change while blocked in the call. So the watch
  // is armed here directly (bypassing NtNotifyChangeDirectoryFile's own lazy-creation-on-first-call, which would otherwise have nothing queued yet and hang this
  // fixture's ISystemSync forever, since it never really waits) - everything downstream (notify_entry_changed, take_watch_records) is exercised exactly as normal.
  OpenObject* dir_object = rig.process->files().object(dir.handle / 4 - 1);
  CHECK(dir_object != nullptr);
  const ObjectManager::Created watch = objects.create_change_notification(dir_object->path.view(), false, 0x1 /* FILE_NOTIFY_CHANGE_FILE_NAME */);
  CHECK(watch.id != 0);
  dir_object->change_watch = watch.id;

  // a change already pending before the call: it must not block (this fixture's ISystemSync never really waits).
  NtRig::Opened a_txt = rig.create("\\??\\C:\\watched\\a.txt", kGenericRead, 2, 0x60);
  CHECK(a_txt.status == 0);
  rig.call(WindowsSyscallNumber::NtClose, a_txt.handle);      // closed, so NtDeleteFile below is not refused as busy
  const uint64_t iosb = rig.alloc(16), buffer = rig.alloc(256);
  CHECK(rig.call(WindowsSyscallNumber::NtNotifyChangeDirectoryFile, dir.handle, 0, 0, 0, {iosb, buffer, 256, 0x1 /* FILE_NOTIFY_CHANGE_FILE_NAME */, 0}) == 0);
  uint64_t used = rig.u64(iosb + 8);
  CHECK(used > 0);
  std::vector<NotifyRecord> records = notify_records(rig, buffer, used);
  CHECK(records.size() == 1 && records[0].action == 1 /* FILE_ACTION_ADDED */ && records[0].name == "a.txt");

  // several changes queued between calls come back together, in order, including a rename's two records
  CHECK(rig.create("\\??\\C:\\watched\\b.txt", kGenericRead, 2, 0x60).status == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtDeleteFile, rig.attributes("\\??\\C:\\watched\\a.txt")) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtNotifyChangeDirectoryFile, dir.handle, 0, 0, 0, {iosb, buffer, 256, 0x1, 0}) == 0);
  used = rig.u64(iosb + 8);
  records = notify_records(rig, buffer, used);
  CHECK(records.size() == 2);
  CHECK(records[0].action == 1 && records[0].name == "b.txt");
  CHECK(records[1].action == 2 /* FILE_ACTION_REMOVED */ && records[1].name == "a.txt");

  // a buffer too small for the changes: STATUS_NOTIFY_ENUM_DIR and nothing in it (look at the directory yourself)
  CHECK(rig.create("\\??\\C:\\watched\\c.txt", kGenericRead, 2, 0x60).status == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtNotifyChangeDirectoryFile, dir.handle, 0, 0, 0, {iosb, buffer, 4, 0x1, 0}) == 0x10Cu);
  CHECK(rig.u64(iosb + 8) == 0);

  rig.call(WindowsSyscallNumber::NtClose, dir.handle);
  set_system_objects(nullptr);
}

// NtNotifyChangeDirectoryFile on a handle opened for overlapped use: a call with nothing to report is a pending I/O request on the handle's watch, completed by the
// next change (its IO_STATUS_BLOCK and buffer written when the process next makes a call), with the event or the file object set; cancelled by NtCancelIoFile; ended
// with STATUS_NOTIFY_CLEANUP when the handle is closed; reported to the handle's completion port. As Wine's ntdll change test and Windows have it.
static uint32_t make_dir_closed(NtRig& rig, const char* name) {
  const uint64_t at = rig.alloc(8);
  const uint32_t status = rig.call(WindowsSyscallNumber::NtCreateFile, at, 0x80100000u, rig.attributes(name), rig.alloc(16), {0, 0x80, 7, 2, 1, 0, 0});
  if (status == 0) rig.call(WindowsSyscallNumber::NtClose, rig.u64(at));
  return status;
}
static void test_directory_requests() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  static NoWaitSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&A);
  set_system_objects(&objects);
  NtRig rig(fs);
  const uint32_t kGenericRead = 0x80000000u, kSync = 0x100000, kPending = 0x103, kTimeout = 0x102;
  const uint32_t kFilter = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x100;
  CHECK(make_dir_closed(rig, "\\??\\C:\\boo") == 0);
  NtRig::Opened dir = rig.create("\\??\\C:\\boo", kGenericRead | kSync, 1 /* FILE_OPEN */, 1 /* FILE_DIRECTORY_FILE, no FILE_SYNCHRONOUS_IO_*: overlapped */);
  CHECK(dir.status == 0);
  const uint64_t event_at = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateEvent, event_at, 0x1F0003, 0, 1 /* synchronization */, {0}) == 0);
  const uint64_t event = rig.u64(event_at);
  auto ready = [&](uint64_t h) { return rig.call(WindowsSyscallNumber::NtWaitForSingleObject, h, 0, rig.offset(0)) == 0; };
  auto status_of = [&](uint64_t iosb) { return uint32_t(rig.u64(iosb)); };
  auto make_dir = [&](const char* name) {      // (closed again: a directory that is open is only removed when its last handle goes)
    const uint64_t at = rig.alloc(8);
    const uint32_t status = rig.call(WindowsSyscallNumber::NtCreateFile, at, kGenericRead | kSync, rig.attributes(name), rig.alloc(16), {0, 0x80, 7, 2, 1, 0, 0});
    if (status == 0) rig.call(WindowsSyscallNumber::NtClose, rig.u64(at));
    return status;
  };
  auto remove = [&](const char* name) { return rig.call(WindowsSyscallNumber::NtDeleteFile, rig.attributes(name)); };
  const uint64_t iosb = rig.alloc(16), iosb2 = rig.alloc(16), iosb3 = rig.alloc(16), buffer = rig.alloc(0x1000);
  auto notify = [&](uint64_t h, uint64_t ev, uint64_t status_block, uint64_t buf, uint64_t length, uint64_t filter) {
    return rig.call(WindowsSyscallNumber::NtNotifyChangeDirectoryFile, h, ev, 0, 0, {status_block, buf, length, filter, 0});
  };

  // parameters: no IO_STATUS_BLOCK, a filter of 0 or with unknown bits, a handle that is not a directory
  CHECK(notify(0, 0, 0, 0, 0, 0) == 0xC0000005u);
  CHECK(notify(dir.handle, 0, iosb, 0, 0, 0) == 0xC000000Du);
  rig.put64(iosb, 1); rig.put64(iosb + 8, 1);
  CHECK(notify(dir.handle, event, iosb, buffer, 0x1000, 0xFFFFFFFFu) == 0xC000000Du);
  CHECK(rig.u64(iosb) == 1 && rig.u64(iosb + 8) == 1);      // (an invalid call writes nothing)
  NtRig::Opened file = rig.create("\\??\\C:\\boo.txt", kGenericRead, 2, 0x20);
  CHECK(file.status == 0);
  CHECK(notify(file.handle, 0, iosb, buffer, 0x1000, kFilter) == 0xC000000Du);
  rig.call(WindowsSyscallNumber::NtClose, file.handle);

  // with an event: pending, nothing written; the change completes it; the event is set and the file object is not (a call was under way and had an event)
  CHECK(ready(dir.handle));      // (no call under way yet)
  rig.put64(iosb, 0x01234567); rig.put64(iosb + 8, 0x12345678);
  CHECK(notify(dir.handle, event, iosb, buffer, 0x1000, kFilter) == kPending);
  CHECK(rig.u64(iosb) == 0x01234567 && rig.u64(iosb + 8) == 0x12345678);
  CHECK(!ready(event) && !ready(dir.handle));
  CHECK(make_dir("\\??\\C:\\boo\\hoo") == 0);
  CHECK(ready(event));
  CHECK(!ready(dir.handle));
  CHECK(status_of(iosb) == 0 && rig.u64(iosb + 8) == 0x12);
  std::vector<NotifyRecord> records = notify_records(rig, buffer, 0x12);
  CHECK(records.size() == 1 && records[0].action == 1 && records[0].name == "hoo");

  // without an event: the file object is reset by the call and set when it completes; no buffer means STATUS_NOTIFY_ENUM_DIR
  rig.put64(iosb, 1); rig.put64(iosb + 8, 1);
  CHECK(notify(dir.handle, 0, iosb, 0, 0, kFilter) == kPending);
  CHECK(rig.u64(iosb) == 1 && !ready(dir.handle));
  CHECK(remove("\\??\\C:\\boo\\hoo") == 0);
  CHECK(ready(dir.handle) && ready(dir.handle));      // (manual: it stays set)
  CHECK(status_of(iosb) == 0x10Cu && rig.u64(iosb + 8) == 0);

  // a change made between calls is kept and answers the next call at once
  CHECK(make_dir("\\??\\C:\\boo\\hoo") == 0);
  CHECK(notify(dir.handle, 0, iosb, buffer, 0x1000, kFilter) == 0);
  CHECK(status_of(iosb) == 0 && rig.u64(iosb + 8) == 0x12);
  records = notify_records(rig, buffer, 0x12);
  CHECK(records.size() == 1 && records[0].action == 1 && records[0].name == "hoo");
  CHECK(ready(dir.handle));

  // two requests: the oldest gets the change, the other stays pending
  CHECK(notify(dir.handle, 0, iosb, buffer, 0x1000, kFilter) == kPending);
  CHECK(notify(dir.handle, 0, iosb2, buffer + 0x800, 0x800, kFilter) == kPending);
  CHECK(remove("\\??\\C:\\boo\\hoo") == 0);
  CHECK(status_of(iosb) == 0 && rig.u64(iosb + 8) == 0x12 && notify_records(rig, buffer, 0x12)[0].action == 2);
  rig.put64(iosb2, 0x01234567);
  CHECK(make_dir("\\??\\C:\\boo\\hoo") == 0);
  CHECK(status_of(iosb2) == 0 && rig.u64(iosb2 + 8) == 0x12 && notify_records(rig, buffer + 0x800, 0x12)[0].action == 1);

  // NtCancelIoFile ends this thread's requests with STATUS_CANCELLED
  rig.put64(iosb, 0x01234567); rig.put64(iosb + 8, 0x12345678);
  rig.put64(iosb2, 0x01234567); rig.put64(iosb2 + 8, 0x12345678);
  CHECK(notify(dir.handle, 0, iosb, buffer, 0x1000, kFilter) == kPending);
  CHECK(notify(dir.handle, 0, iosb2, buffer, 0x1000, kFilter) == kPending);
  rig.put64(iosb3, 0x111111); rig.put64(iosb3 + 8, 0x222222);
  CHECK(rig.call(WindowsSyscallNumber::NtCancelIoFile, dir.handle, iosb3) == 0);
  CHECK(status_of(iosb) == 0xC0000120u && rig.u64(iosb + 8) == 0);
  CHECK(status_of(iosb2) == 0xC0000120u && rig.u64(iosb2 + 8) == 0);
  CHECK(status_of(iosb3) == 0 && rig.u64(iosb3 + 8) == 0);
  // NtCancelIoFileEx with nothing to cancel: STATUS_NOT_FOUND
  CHECK(rig.call(WindowsSyscallNumber::NtCancelIoFileEx, dir.handle, 0, iosb3) == 0xC0000225u);

  // a completion port tied to the handle hears of the call (key, context)
  const uint64_t port_at = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateIoCompletion, port_at, 0x1F0003, 0, 0) == 0);
  const uint64_t port = rig.u64(port_at), info = rig.alloc(16);
  rig.put64(info, port); rig.put64(info + 8, 0x77);
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, dir.handle, rig.alloc(16), info, 16, {30 /* FileCompletionInformation */}) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtNotifyChangeDirectoryFile, dir.handle, 0, 0, 0x5150, {iosb, buffer, 0x1000, kFilter, 0}) == kPending);
  CHECK(remove("\\??\\C:\\boo\\hoo") == 0);
  const uint64_t key_at = rig.alloc(8), context_at = rig.alloc(8), port_iosb = rig.alloc(16);
  CHECK(rig.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, key_at, context_at, port_iosb, {rig.offset(0)}) == 0);
  CHECK(rig.u64(key_at) == 0x77 && rig.u64(context_at) == 0x5150 && status_of(port_iosb) == 0 && rig.u64(port_iosb + 8) == 0x12);
  CHECK(rig.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, key_at, context_at, port_iosb, {rig.offset(0)}) == kTimeout);

  // closing the handle ends what is pending with STATUS_NOTIFY_CLEANUP; the handle is then gone
  rig.put64(iosb, 0x01234567);
  CHECK(rig.call(WindowsSyscallNumber::NtNotifyChangeDirectoryFile, dir.handle, 0, 0, 0x5151, {iosb, buffer, 0x1000, kFilter, 0}) == kPending);
  CHECK(rig.call(WindowsSyscallNumber::NtClose, dir.handle) == 0);
  CHECK(status_of(iosb) == 0x10Bu && rig.u64(iosb + 8) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, key_at, context_at, port_iosb, {rig.offset(0)}) == 0);
  CHECK(rig.u64(context_at) == 0x5151 && status_of(port_iosb) == 0x10Bu);
  rig.put64(iosb3, 0x111111);
  CHECK(rig.call(WindowsSyscallNumber::NtCancelIoFile, dir.handle, iosb3) == 0xC0000008u);
  CHECK(rig.u64(iosb3) == 0x111111);

  // the watched directory itself removed: what was queued first, then STATUS_DELETE_PENDING
  NtRig::Opened gone = rig.create("\\??\\C:\\boo", kGenericRead | kSync | 0x10000 /* DELETE */, 1, 1);
  CHECK(gone.status == 0);
  CHECK(notify(gone.handle, 0, iosb, buffer, 0x1000, kFilter) == kPending);
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, gone.handle, rig.alloc(16), rig.offset(1), 1, {13 /* FileDispositionInformation */}) == 0);
  CHECK(rig.call(WindowsSyscallNumber::NtClose, gone.handle) == 0);      // (the last handle: the directory goes, and so does the watch, with STATUS_NOTIFY_CLEANUP)
  CHECK(status_of(iosb) == 0x10Bu);

  // a handle whose first call had no buffer keeps no names: later calls with a buffer are answered STATUS_NOTIFY_ENUM_DIR too
  NtRig::Opened bare = rig.create("\\??\\C:", kGenericRead | kSync, 1, 1);
  CHECK(bare.status == 0);
  CHECK(notify(bare.handle, 0, iosb, 0, 0, kFilter) == kPending);
  CHECK(make_dir("\\??\\C:\\bare") == 0);
  CHECK(status_of(iosb) == 0x10Cu);
  CHECK(notify(bare.handle, 0, iosb, buffer, 0x1000, kFilter) == kPending);
  CHECK(remove("\\??\\C:\\bare") == 0);
  CHECK(status_of(iosb) == 0x10Cu && rig.u64(iosb + 8) == 0);
  rig.call(WindowsSyscallNumber::NtClose, bare.handle);

  rig.call(WindowsSyscallNumber::NtClose, event);
  rig.call(WindowsSyscallNumber::NtClose, port);
  set_system_objects(nullptr);
}

// FILE_NOTIFY_INFORMATION records: offsets, 4-byte alignment, the last one unpadded, a limit that does not hold them all, a name that is not UTF-8, and flipped bits.
static void test_notify_record_format() {
  using Record = ObjectManager::WatchRecord;
  auto record = [](uint32_t action, const char* name) {
    Record r;
    r.action = action;
    r.name_size = uint32_t(strlen(name));
    memcpy(r.name, name, r.name_size);
    return r;
  };
  auto le32 = [](const ByteBuffer& b, uint64_t at) { ConstByteView v = b.view(); return uint32_t(v[at]) | uint32_t(v[at + 1]) << 8 | uint32_t(v[at + 2]) << 16 | uint32_t(v[at + 3]) << 24; };
  Record records[3] = {record(1, "hoo"), record(4, "a\xC3\xA9"), record(5, "bb")};
  {
    ByteBuffer out(A);
    bool fits = false;
    CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(records, 3), 4096, &out, &fits) && fits);
    // "hoo": 12 + 6 = 18, padded to 20; "aé": 12 + 4 = 16; "bb": 12 + 4 = 16 (last, unpadded)
    CHECK(out.size() == 20 + 16 + 16);
    CHECK(le32(out, 0) == 20 && le32(out, 4) == 1 && le32(out, 8) == 6);
    CHECK(le32(out, 20) == 16 && le32(out, 24) == 4 && le32(out, 28) == 4 && out.view()[32] == 'a' && out.view()[34] == 0xE9);
    CHECK(le32(out, 36) == 0 && le32(out, 40) == 5 && le32(out, 44) == 4);
  }
  {      // a limit that does not hold them all: nothing, and "does not fit"
    ByteBuffer out(A);
    bool fits = true;
    CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(records, 3), 51, &out, &fits) && !fits && out.size() == 0);
    CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(records, 3), 52, &out, &fits) && fits && out.size() == 52);
    out.clear();
    CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(records, 1), 17, &out, &fits) && !fits && out.size() == 0);
    CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(records, 1), 18, &out, &fits) && fits && out.size() == 18);
  }
  {      // a name that is not UTF-8 is left out, and the chain closes over it
    Record bad[3] = {record(1, "x"), record(2, "\xC3"), record(3, "y")};
    ByteBuffer out(A);
    bool fits = false;
    CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(bad, 3), 4096, &out, &fits) && fits);
    CHECK(out.size() == 16 + 14 && le32(out, 0) == 16 && le32(out, 16) == 0 && le32(out, 20) == 3);
  }
  {      // flipped bits in names and sizes never read or write outside the records, and every chain stays inside what was made
    uint32_t seed = 12345;
    for (int round = 0; round < 2000; ++round) {
      Record r[4] = {record(1, "alpha"), record(2, "b\xE2\x82\xAC"), record(3, "gamma\\delta"), record(5, "z")};
      for (int k = 0; k < 6; ++k) {
        seed = seed * 1103515245u + 12345u;
        Record& t = r[(seed >> 8) % 4];
        const uint32_t bit = (seed >> 12) % (8 * 16);
        t.name[bit / 8] = char(uint8_t(t.name[bit / 8]) ^ (1u << (bit % 8)));
        if ((seed >> 20) % 8 == 0) t.name_size = (seed >> 23) % (ObjectManager::kWatchNameBytes + 8);      // (also a size past the name: refused)
      }
      ByteBuffer out(A);
      bool fits = false;
      const uint64_t limit = (seed >> 3) % 160;
      CHECK(ObjectManager::format_notify_records(ArrayView<const Record>(r, 4), limit, &out, &fits));
      CHECK(out.size() <= limit);
      for (uint64_t at = 0; out.size() != 0;) {
        CHECK(at + 12 <= out.size());
        if (at + 12 > out.size()) break;
        CHECK(at + 12 + le32(out, at + 8) <= out.size());
        const uint32_t next = le32(out, at);
        if (next == 0) { CHECK(at + 12 + le32(out, at + 8) == out.size()); break; }
        CHECK(next % 4 == 0 && next >= 12);
        at += next;
      }
    }
  }
}

static void test_mailslots() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  static NoWaitSync sync;      // (static: the system's unix socket manager, made on first use, keeps the sync of the objects it was made with)
  ObjectManager objects(sync);
  objects.set_allocator(&A);
  set_system_objects(&objects);
  NtRig rig(fs);
  const uint32_t kGenericRead = 0x80000000u, kGenericWrite = 0x40000000u, kSync = 0x100000, kOptions = 0x60;

  // a reader (CreateMailslot), created with an explicit zero read timeout throughout - this fixture's ISystemSync never really sleeps, so a "wait forever" read on
  // an empty mailslot would spin here forever; a real kernel's condition variable has no such problem.
  const uint64_t reader_at = rig.alloc(8);
  CHECK(rig.call(WindowsSyscallNumber::NtCreateMailslotFile, reader_at, kGenericRead | kSync, rig.attributes("\\??\\mailslot\\test"), rig.alloc(16),
                 {0, 0, 64, rig.offset(0)}) == 0);
  const uint64_t reader = rig.u64(reader_at);
  CHECK(reader != 0);

  // a second CreateMailslot of the same name is refused, like the real one (one reader per name)
  CHECK(rig.call(WindowsSyscallNumber::NtCreateMailslotFile, rig.alloc(8), kGenericRead | kSync, rig.attributes("\\??\\mailslot\\test"), rig.alloc(16),
                 {0, 0, 64, rig.offset(0)}) == 0xC0000035u);      // STATUS_OBJECT_NAME_COLLISION
  // opening a writer for a name nothing made yet fails
  CHECK(rig.call(WindowsSyscallNumber::NtCreateFile, rig.alloc(8), kGenericWrite | kSync, rig.attributes("\\??\\mailslot\\nosuchslot"), rig.alloc(16),
                 {0, 0x80, 7, 1, kOptions, 0, 0}) == 0xC0000034u);      // STATUS_OBJECT_NAME_NOT_FOUND

  // nothing written yet: reading with no timeout fails at once instead of blocking
  uint64_t got = 0;
  CHECK(rig.read(reader, rig.alloc(64), 64, 0, &got) == 0xC00000B5u);      // STATUS_IO_TIMEOUT

  // a writer (CreateFile on the name) sends a whole message; the reader takes it back whole
  NtRig::Opened writer = rig.create("\\??\\mailslot\\test", kGenericWrite, 1 /* FILE_OPEN */, kOptions);
  CHECK(writer.status == 0);
  CHECK(rig.write(writer.handle, "hello", 0) == 0);
  const uint64_t buf = rig.alloc(64);
  CHECK(rig.read(reader, buf, 64, 0, &got) == 0 && got == 5 && rig.bytes(buf, 5) == "hello");
  CHECK(rig.read(reader, buf, 64, 0, &got) == 0xC00000B5u);      // taken: empty again

  // two messages keep their own boundaries - a read never returns more than one, even back to back
  CHECK(rig.write(writer.handle, "one", 0) == 0 && rig.write(writer.handle, "two", 0) == 0);
  CHECK(rig.read(reader, buf, 64, 0, &got) == 0 && got == 3 && rig.bytes(buf, 3) == "one");
  CHECK(rig.read(reader, buf, 64, 0, &got) == 0 && got == 3 && rig.bytes(buf, 3) == "two");
  CHECK(rig.read(reader, buf, 64, 0, &got) == 0xC00000B5u);

  // a buffer too small for the next message leaves it queued (a real mailslot's ERROR_INSUFFICIENT_BUFFER), so a bigger retry still sees it
  CHECK(rig.write(writer.handle, "a longer message", 0) == 0);
  CHECK(rig.read(reader, buf, 4, 0, &got) == 0xC0000023u);      // STATUS_BUFFER_TOO_SMALL
  CHECK(rig.read(reader, buf, 64, 0, &got) == 0 && got == 16 && rig.bytes(buf, 16) == "a longer message");

  // GetMailslotInfo / SetMailslotInfo (NtQueryInformationFile/NtSetInformationFile classes 26/27)
  CHECK(rig.write(writer.handle, "queued", 0) == 0);
  const uint64_t info = rig.alloc(24);
  CHECK(rig.query(reader, info, 24, 26) == 0);
  CHECK(rig.u64(info) == uint32_t(64));      // MaximumMessageSize (truncated to 32 bits by u64's own read, upper half is 0)
  CHECK(uint32_t(rig.u64(info + 8) & 0xFFFFFFFFu) == 6);      // NextMessageSize ("queued")
  CHECK(rig.call(WindowsSyscallNumber::NtSetInformationFile, reader, rig.alloc(16), rig.offset(uint64_t(0) - 50000000ull), 8, {27}) == 0);      // 5 seconds, as 100ns units
  CHECK(rig.query(reader, info, 24, 26) == 0 && int64_t(rig.u64(info + 16)) == -50000000ll);
  rig.read(reader, buf, 64, 0, &got);      // drain "queued" before the mailslot goes away

  // closing the reader destroys the mailslot; a writer that still has it open sees it as gone
  CHECK(rig.call(WindowsSyscallNumber::NtClose, reader) == 0);
  CHECK(rig.write(writer.handle, "too late", 0) == 0xC0000034u);

  rig.call(WindowsSyscallNumber::NtClose, writer.handle);
  set_system_objects(nullptr);
}

// Symbolic links of the file tree as Linux sees them (readlink, lstat, statx without following) and the links of /proc/self.
static void test_linux_links_and_proc() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  CHECK(fs.create_directory("/Linux/opt") == Status::Ok && fs.create_directory("/Linux/opt/app") == Status::Ok && fs.create_directory("/Linux/opt/app/bin") == Status::Ok);
  make_file(fs, "/Linux/opt/app/bin/tool", "\x7f" "ELFtool");
  CHECK(fs.create_symbolic_link("/Linux/opt/current", "app", true) == Status::Ok);                   // relative, to a folder
  CHECK(fs.create_symbolic_link("/Linux/usr-tool", "/Linux/opt/current/bin/tool", false) == Status::Ok);  // (the RAM file system's own absolute target)
  CHECK(fs.create_symbolic_link("/Linux/opt/app/bin/up", "../../current/bin/tool", false) == Status::Ok);
  CHECK(fs.create_symbolic_link("/Linux/loop1", "loop2", false) == Status::Ok && fs.create_symbolic_link("/Linux/loop2", "loop1", false) == Status::Ok);
  CHECK(fs.create_symbolic_link("/Linux/dangling", "nowhere", false) == Status::Ok);
  Rig rig(SyscallAbi::Linux, fs);
  Process& p = *rig.process;
  const uint64_t buf = rig.alloc(256);
  auto readlink = [&](const char* path, uint64_t size = 256) { return sres(p.syscall(lin(89, rig.str(path), buf, size))); };

  // readlink: the stored target, cut to the buffer, no NUL; EINVAL for what is no link; ENOENT for what does not exist.
  CHECK(readlink("/opt/current") == 3 && rig.bytes(buf, 3) == "app");
  CHECK(readlink("/opt/current", 2) == 2 && rig.bytes(buf, 2) == "ap");
  CHECK(readlink("/opt/current", 0) == -22);
  CHECK(readlink("/opt/app/bin/up") == 22 && rig.bytes(buf, 22) == "../../current/bin/tool");
  CHECK(readlink("/opt/current/bin/up") == 22);                                       // (through a linked folder)
  CHECK(readlink("/dangling") == 7 && rig.bytes(buf, 7) == "nowhere");
  CHECK(readlink("/etc/motd") == -22 && readlink("/etc") == -22 && readlink("/nothing") == -2);
  CHECK(sres(p.syscall(lin(267, kAtFdCwd, rig.str("/opt/current"), buf, 256))) == 3);  // readlinkat
  const int64_t opt = sres(p.syscall(lin(2, rig.str("/opt"), 0x10000)));
  CHECK(opt >= 3 && sres(p.syscall(lin(267, opt, rig.str("current"), buf, 256))) == 3);
  CHECK(sres(p.syscall(lin(267, opt, rig.str("current"), 0xDEAD0000, 256))) == -14);    // EFAULT

  // lstat sees the link (S_IFLNK, the target's length as its size), stat what it points at; statx likewise with AT_SYMLINK_NOFOLLOW.
  const uint64_t st = rig.alloc(144);
  auto mode = [&]() { return uint32_t(rig.u64(st + 24) & 0xFFFFFFFFu); };
  auto size = [&]() { return rig.u64(st + 48); };
  CHECK(p.syscall(lin(6, rig.str("/opt/current"), st)) == 0 && (mode() & 0170000) == 0120000 && size() == 3);
  CHECK(p.syscall(lin(4, rig.str("/opt/current"), st)) == 0 && (mode() & 0170000) == 0040000);
  CHECK(p.syscall(lin(262, kAtFdCwd, rig.str("/opt/app/bin/up"), st, 0x100)) == 0 && (mode() & 0170000) == 0120000 && size() == 22);
  CHECK(p.syscall(lin(262, kAtFdCwd, rig.str("/opt/app/bin/up"), st, 0)) == 0 && (mode() & 0170000) == 0100000 && size() == 8);
  CHECK(p.syscall(lin(6, rig.str("/dangling"), st)) == 0 && (mode() & 0170000) == 0120000);       // a dangling link still has an lstat
  CHECK(sres(p.syscall(lin(4, rig.str("/dangling"), st))) == -2);
  CHECK(p.syscall(lin(6, rig.str("/etc/motd"), st)) == 0 && (mode() & 0170000) == 0100000);        // (no link: as stat)
  CHECK((mode() & 0777) == 0755);      // (no Unix permissions are kept: every file may be run, as access(X_OK) says)
  const uint64_t sx = rig.alloc(256);
  CHECK(p.syscall(lin(332, kAtFdCwd, rig.str("/opt/current"), 0x100, 0x7FF, sx)) == 0 && (rig.u64(sx + 24) >> 32 & 0170000) == 0120000);
  CHECK(p.syscall(lin(332, kAtFdCwd, rig.str("/opt/current"), 0, 0x7FF, sx)) == 0 && (rig.u64(sx + 24) >> 32 & 0170000) == 0040000);

  // canonical(): every link replaced, the last one too, ".." taken after each link; loops end.
  String out(A);
  CHECK(p.files().canonical("/opt/app/bin/up", &out) == Status::Ok && std::string(out.view().data(), out.view().size()) == "/opt/app/bin/tool");
  CHECK(p.files().canonical("/opt/current/bin/../bin/tool", &out) == Status::Ok && std::string(out.view().data(), out.view().size()) == "/opt/app/bin/tool");
  CHECK(p.files().canonical("/dangling", &out) == Status::Ok && std::string(out.view().data(), out.view().size()) == "/nowhere");
  CHECK(p.files().canonical("/loop1", &out) == Status::TooManyLinks);
  CHECK(p.files().canonical("/etc/motd", &out) == Status::Ok && std::string(out.view().data(), out.view().size()) == "/etc/motd");

  // /proc/self/exe: unknown until the program file is set; then the file with its links resolved, also by the process's number and as thread-self.
  CHECK(readlink("/proc/self/exe") == -2);
  CHECK(p.files().set_executable("/opt/current/bin/up"));
  CHECK(readlink("/proc/self/exe") == 17 && rig.bytes(buf, 17) == "/opt/app/bin/tool");
  CHECK(readlink("/proc/1/exe") == 17 && readlink("/proc/thread-self/exe") == 17);
  CHECK(readlink("/proc/2/exe") == -2 && readlink("/proc/self/nothing") == -2 && readlink("/proc/self") == -2);
  CHECK(p.syscall(lin(6, rig.str("/proc/self/exe"), st)) == 0 && (mode() & 0170000) == 0120000);   // lstat: a link
  CHECK(p.syscall(lin(4, rig.str("/proc/self/exe"), st)) == 0 && (mode() & 0170000) == 0100000 && size() == 8);      // stat: the file
  int64_t fd = sres(p.syscall(lin(2, rig.str("/proc/self/exe"), 0)));                    // open: the file itself
  CHECK(fd >= 3 && p.syscall(lin(0, fd, buf, 4)) == 4 && rig.bytes(buf, 4) == "\x7f" "ELF");
  // /proc/self/fd/<n>, /proc/self/cwd, /proc/self/root.
  CHECK(readlink((std::string("/proc/self/fd/") + std::to_string(fd)).c_str()) == 17 && rig.bytes(buf, 17) == "/opt/app/bin/tool");
  CHECK(readlink("/proc/self/fd/0") == 10 && rig.bytes(buf, 10) == "/dev/pts/0");
  CHECK(readlink("/proc/self/fd/999") == -2 && readlink("/proc/self/fd/x") == -2);
  CHECK(p.syscall(lin(80, rig.str("/etc"))) == 0 && readlink("/proc/self/cwd") == 4 && rig.bytes(buf, 4) == "/etc");
  CHECK(readlink("/proc/self/root") == 1);
  const int64_t motd = sres(p.syscall(lin(2, rig.str("/proc/self/cwd/motd"), 0)));      // (a path through /proc/self/cwd)
  CHECK(motd >= 3 && p.syscall(lin(0, motd, buf, 7)) == 7 && rig.bytes(buf, 7) == "welcome");
  p.syscall(lin(3, motd));
  p.syscall(lin(3, fd));
  p.syscall(lin(3, opt));
}

// A runtime that records what execve asks it to start, and says the new program ended with 42 after a few looks.
struct ExecRuntime final : IProcessRuntime {
  std::vector<std::string> arguments, environment;
  std::string image_path, executable_path, directory;
  std::string image;
  bool linux_exec = false, spawned = false;
  uint32_t spawn_status = 0;
  int looks = 0;
  std::vector<uint64_t> terminated;
  void lock() override {}
  void unlock() override {}
  bool wait(uint64_t) override { return false; }
  void notify() override {}
  bool interrupted() override { return false; }
  bool start_thread(const ThreadStart&, bool) override { return false; }
  bool resume_thread(uint64_t) override { return false; }
  uint64_t current_thread_id() override { return 1; }
  void request_terminate(uint64_t id, uint32_t) override { terminated.push_back(id); }
  uint64_t allocate_process_id() override { return 77; }
  uint32_t spawn_process(const ChildSpec& spec) override {
    if (spawn_status) return spawn_status;
    spawned = true;
    arguments.clear();
    environment.clear();
    for (const StringView& a : spec.arguments) arguments.push_back(std::string(a.data(), a.size()));
    for (const StringView& e : spec.environment) environment.push_back(std::string(e.data(), e.size()));
    image_path.assign(spec.image_path.data(), spec.image_path.size());
    executable_path.assign(spec.executable_path.data(), spec.executable_path.size());
    directory.assign(spec.working_directory.data(), spec.working_directory.size());
    image.assign(reinterpret_cast<const char*>(spec.image.data()), spec.image.size());
    linux_exec = spec.linux_exec;
    return 0;
  }
  bool query_child(uint64_t pid, bool* exited, uint32_t* code) override {
    if (pid != 77) return false;
    *exited = ++looks >= 3;
    *code = 42;
    return true;
  }
};

// Puts a NULL-terminated array of strings in the program's memory.
static uint64_t vector_of(Rig& rig, const std::vector<std::string>& strings) {
  std::vector<uint64_t> pointers;
  for (const std::string& s : strings) pointers.push_back(rig.str(s));
  const uint64_t at = rig.alloc(8 * (pointers.size() + 1));
  for (size_t i = 0; i < pointers.size(); ++i) CHECK(rig.process->write_user_u64(at + 8 * i, pointers[i]));
  CHECK(rig.process->write_user_u64(at + 8 * pointers.size(), 0));
  return at;
}

// The stand-in for the OS's shell (src/Program/AppRunScript): what it was asked to run, and a scripted answer.
static std::string g_shell_script;
static std::vector<std::string> g_shell_arguments, g_shell_environment;
static int fake_shell(allocators::IAllocator&, filesystem::IFileSystem& files, StringView world_root, StringView script, ArrayView<const StringView> arguments,
                      ArrayView<const StringView> environment, String* program, List<String>* program_arguments, List<String>* program_environment) {
  (void)files;
  CHECK(world_root.equals("/Linux"));
  g_shell_script.assign(script.data(), script.size());
  g_shell_arguments.clear();
  g_shell_environment.clear();
  for (const StringView& a : arguments) g_shell_arguments.push_back(std::string(a.data(), a.size()));
  for (const StringView& e : environment) g_shell_environment.push_back(std::string(e.data(), e.size()));
  if (g_shell_script == "/app/quiet") return 0;      // a script that starts nothing
  String a(A), e(A);
  CHECK(program->assign("/app/prog") && a.assign("from the script") && program_arguments->push_back(static_cast<String&&>(a)) && e.assign("S=1") &&
        program_environment->push_back(static_cast<String&&>(e)));
  return 1;
}

// A real lock for the test with two threads (the others poll and never block).
struct MutexSync final : ISystemSync {
  std::mutex m;
  std::condition_variable cv;
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
  bool wait(uint64_t) override { std::unique_lock<std::mutex> hold(m, std::adopt_lock); cv.wait_for(hold, std::chrono::milliseconds(1)); hold.release(); return true; }
  void notify_all() override { cv.notify_all(); }
};

// statfs / fstatfs (137, 138), link / linkat (86, 265) and flock (73): what Qt's QStorageInfo, QSaveFile and QLockFile call.
static void test_linux_statfs_link_flock() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  static MutexSync sync;      // (static: as NoWaitSync below)
  ObjectManager objects(sync);
  objects.set_allocator(&A);
  set_system_objects(&objects);
  {
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    auto open = [&](Rig& r, const char* path, uint64_t flags = 2) { return sres(r.process->syscall(lin(2, r.str(path), flags))); };

    // --- statfs: the 120-byte struct, the RAM file system's number, 4096-byte blocks, room to write, names of 255 bytes
    const uint64_t sf = rig.alloc(128);
    CHECK(rig.space.write_privileged(sf + 120, ConstByteView(reinterpret_cast<const uint8_t*>("GUARDGRD"), 8)));
    const int64_t motd = open(rig, "/etc/motd");
    CHECK(motd >= 3);
    CHECK(p.syscall(lin(138, motd, sf)) == 0);
    CHECK(rig.u64(sf) == 0x858458F6u && rig.u64(sf + 8) == 4096 && rig.u64(sf + 16) > 0 && rig.u64(sf + 24) > 0 && rig.u64(sf + 32) == rig.u64(sf + 24));
    CHECK(rig.u64(sf + 64) == 255 && rig.u64(sf + 72) == 4096 && rig.u64(sf + 80) == 0);
    CHECK(rig.bytes(sf + 120, 8) == "GUARDGRD");                                        // nothing past the struct
    CHECK(p.syscall(lin(137, rig.str("/etc"), sf)) == 0 && rig.u64(sf) == 0x858458F6u);
    CHECK(p.syscall(lin(137, rig.str("/dev/null"), sf)) == 0 && rig.u64(sf) == 0x01021994u);
    CHECK(p.syscall(lin(138, 1, sf)) == 0 && rig.u64(sf) == 0x1CD1u);                  // the console
    CHECK(sres(p.syscall(lin(137, rig.str("/nothing"), sf))) == -2);
    CHECK(sres(p.syscall(lin(137, 0xDEAD0000, sf))) == -14);
    CHECK(sres(p.syscall(lin(138, motd, 0xDEAD0000))) == -14);
    CHECK(sres(p.syscall(lin(138, motd, 0x10000 + 0x20000 - 60))) == -14);              // a struct that runs off the mapping
    CHECK(sres(p.syscall(lin(138, 999, sf))) == -9 && sres(p.syscall(lin(138, ~uint64_t{0}, sf))) == -9);

    // --- link: a second name for the same file
    const uint64_t buf = rig.alloc(64);
    CHECK(p.syscall(lin(86, rig.str("/etc/motd"), rig.str("/tmp/motd2"))) == 0);
    CHECK(read_file(fs, "/Linux/tmp/motd2") == "welcome\n");
    CHECK(p.syscall(lin(1, motd, rig.str("WELCOME"), 7)) == 7 && read_file(fs, "/Linux/tmp/motd2") == "WELCOME\n");      // one file, two names
    CHECK(sres(p.syscall(lin(86, rig.str("/etc/motd"), rig.str("/tmp/motd2")))) == -17);  // EEXIST
    CHECK(sres(p.syscall(lin(86, rig.str("/etc"), rig.str("/tmp/etc2")))) == -1);          // EPERM: a directory
    CHECK(sres(p.syscall(lin(86, rig.str("/nothing"), rig.str("/tmp/x")))) == -2);
    CHECK(sres(p.syscall(lin(86, rig.str("/etc/motd"), rig.str("/nothing/x")))) == -2);
    CHECK(sres(p.syscall(lin(86, rig.str("/dev/null"), rig.str("/tmp/null")))) == -18);    // EXDEV
    CHECK(sres(p.syscall(lin(86, 0xDEAD0000, rig.str("/tmp/x")))) == -14 && sres(p.syscall(lin(86, rig.str("/etc/motd"), 0xDEAD0000))) == -14);
    CHECK(sres(p.syscall(lin(86, rig.str("/../secret.txt"), rig.str("/tmp/secret")))) == -2);      // nothing outside the tree
    const int64_t tmp = open(rig, "/tmp", 0x10000), etc = open(rig, "/etc", 0x10000);
    CHECK(tmp >= 3 && etc >= 3);
    CHECK(p.syscall(lin(265, etc, rig.str("motd"), tmp, rig.str("motd3"), 0)) == 0 && read_file(fs, "/Linux/tmp/motd3") == "WELCOME\n");
    CHECK(sres(p.syscall(lin(265, motd, rig.str("motd"), tmp, rig.str("motd4"), 0))) == -20);      // ENOTDIR: a file as dirfd
    CHECK(sres(p.syscall(lin(265, etc, rig.str("motd"), tmp, rig.str("motd4"), 0x800))) == -22);   // an unknown flag
    CHECK(p.syscall(lin(265, motd, rig.str(""), tmp, rig.str("motd4"), 0x1000)) == 0 && read_file(fs, "/Linux/tmp/motd4") == "WELCOME\n");      // AT_EMPTY_PATH
    CHECK(sres(p.syscall(lin(265, etc, rig.str(""), tmp, rig.str("etc5"), 0x1000))) == -1);
    CHECK(sres(p.syscall(lin(265, 1, rig.str(""), tmp, rig.str("console"), 0x1000))) == -18);
    CHECK(sres(p.syscall(lin(265, 999, rig.str(""), tmp, rig.str("none"), 0x1000))) == -9);
    const std::string by_fd = "/proc/self/fd/" + std::to_string(motd);
    CHECK(p.syscall(lin(265, kAtFdCwd, rig.str(by_fd), kAtFdCwd, rig.str("/tmp/motd5"), 0x400)) == 0 && read_file(fs, "/Linux/tmp/motd5") == "WELCOME\n");
    CHECK(sres(p.syscall(lin(265, kAtFdCwd, rig.str("/proc/self/fd/1"), kAtFdCwd, rig.str("/tmp/pts"), 0x400))) == -18 ||
          sres(p.syscall(lin(265, kAtFdCwd, rig.str("/proc/self/fd/1"), kAtFdCwd, rig.str("/tmp/pts"), 0x400))) == -2);
    CHECK(p.syscall(lin(3, motd)) == 0);
    CHECK(p.syscall(lin(87, rig.str("/etc/motd"))) == 0 && read_file(fs, "/Linux/tmp/motd2") == "WELCOME\n");      // the other names keep the file
    (void)buf;

    // --- flock: per open file, for the whole system
    const int64_t a = open(rig, "/tmp/motd2"), b = open(rig, "/tmp/motd2");
    CHECK(a >= 3 && b >= 3);
    auto flock = [](Rig& r, int64_t fd, uint64_t op) { return sres(r.process->syscall(lin(73, uint64_t(fd), op))); };
    constexpr uint64_t SH = 1, EX = 2, NB = 4, UN = 8;
    CHECK(flock(rig, a, EX) == 0);
    CHECK(flock(rig, b, EX | NB) == -11 && flock(rig, b, SH | NB) == -11);
    const int64_t a2 = sres(p.syscall(lin(32, a)));
    CHECK(a2 >= 3 && flock(rig, a2, EX | NB) == 0 && flock(rig, a, EX) == 0);         // the duplicate is the same open file; asking again is fine
    CHECK(flock(rig, a, SH) == 0 && flock(rig, b, SH | NB) == 0);                      // down to shared: others may share
    CHECK(flock(rig, a, EX | NB) == -11 && flock(rig, b, EX | NB) == -11);             // neither can go up while the other shares
    CHECK(flock(rig, b, UN) == 0 && flock(rig, b, UN) == 0);                           // (unlocking what is not locked is fine)
    CHECK(flock(rig, a, EX | NB) == 0 && flock(rig, b, SH | NB) == -11);
    {      // another process sees the lock
      Rig other(SyscallAbi::Linux, fs);
      const int64_t c = open(other, "/tmp/motd2");
      CHECK(c >= 3 && flock(other, c, EX | NB) == -11);
      const int64_t elsewhere = open(other, "/tmp/motd3");                             // (another name: locks go by name here)
      CHECK(elsewhere >= 3 && flock(other, elsewhere, EX | NB) == 0);
      // a waiting flock gets the lock when the holder lets go
      std::atomic<int> got{1};
      std::thread waiter([&] { got = int(flock(other, c, EX)); });
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      CHECK(got == 1);
      CHECK(flock(rig, a, UN) == 0);
      waiter.join();
      CHECK(got == 0 && flock(rig, a, SH | NB) == -11);
    }      // ... and its locks go with it
    CHECK(flock(rig, a, EX | NB) == 0);
    CHECK(p.syscall(lin(3, a)) == 0 && flock(rig, b, EX | NB) == -11);                 // the duplicate still holds it
    CHECK(p.syscall(lin(3, a2)) == 0 && flock(rig, b, EX | NB) == 0);                  // gone with the last descriptor
    CHECK(flock(rig, b, 0) == -22 && flock(rig, b, SH | EX) == -22 && flock(rig, b, 16) == -22 && flock(rig, b, NB) == -22);
    CHECK(flock(rig, 999, EX) == -9 && flock(rig, 1, EX) == 0 && flock(rig, tmp, SH) == 0);
    for (uint64_t op = 0; op < 64; ++op) flock(rig, b, op | NB);                       // every operation value: nothing to trip over
  }
  set_system_objects(nullptr);
}

static void test_linux_execve() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  const std::string elf = std::string("\x7f" "ELF\x02\x01\x01\x00", 8) + std::string(56, '\0');
  CHECK(fs.create_directory("/Linux/bin") == Status::Ok && fs.create_directory("/Linux/app") == Status::Ok);
  make_file(fs, "/Linux/bin/sh", elf);
  make_file(fs, "/Linux/app/prog", elf);
  make_file(fs, "/Linux/app/script", "#!/bin/sh -e\necho hi\n");
  make_file(fs, "/Linux/app/script2", "#! /app/script  \r\n");
  make_file(fs, "/Linux/app/text", "plain text");
  make_file(fs, "/Linux/app/self1", "#!/app/self2\n");
  make_file(fs, "/Linux/app/self2", "#!/app/self1\n");
  CHECK(fs.create_symbolic_link("/Linux/app/link", "prog", false) == Status::Ok);
  const uint64_t execve = 59;

  {      // a program: its exact arguments and environment, the current folder, /proc/self/exe with links resolved; the old program waits and takes its code
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    CHECK(p.syscall(lin(80, rig.str("/app"))) == 0);
    const int64_t keep = sres(p.syscall(lin(2, rig.str("/etc/motd"), 0)));
    const int64_t drop = sres(p.syscall(lin(2, rig.str("/etc/motd"), 0x80000)));      // O_CLOEXEC
    CHECK(keep >= 3 && drop > keep && p.files().close_on_exec(uint64_t(drop)) && !p.files().close_on_exec(uint64_t(keep)));
    // what inherit_for_exec gives the new program's table: the one without close-on-exec, at its number
    ProcessFiles child(PathStyle::Posix);
    child.attach(A, fs, "/Linux");
    CHECK(child.inherit_for_exec(p.files(), nullptr) >= 1);
    CHECK(child.kind(uint64_t(keep)) != DescriptorKind::Closed && child.kind(uint64_t(drop)) == DescriptorKind::Closed);
    child.close(uint64_t(keep));
    CHECK(p.syscall(lin(execve, rig.str("link"), vector_of(rig, {"prog", "a b", ""}), vector_of(rig, {"A=1", "PATH=/bin"}))) == 0);
    CHECK(runtime.spawned && runtime.linux_exec);
    CHECK((runtime.arguments == std::vector<std::string>{"prog", "a b", ""}));
    CHECK((runtime.environment == std::vector<std::string>{"A=1", "PATH=/bin"}));
    CHECK(runtime.executable_path == "/app/prog" && runtime.image_path == "/app/prog" && runtime.directory == "/app" && runtime.image == elf);
    CHECK(p.exited() && p.exit_code() == 42 && runtime.looks == 3);
    CHECK(p.files().kind(uint64_t(keep)) == DescriptorKind::Closed && p.files().kind(0) == DescriptorKind::Closed);      // (all closed: they live on in the new program)
  }
  {      // scripts: the interpreter, its argument, the script as named, then argv[1...]; a script of a script; a loop of scripts
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    CHECK(p.syscall(lin(execve, rig.str("/app/script"), vector_of(rig, {"script", "x"}), 0)) == 0);
    CHECK((runtime.arguments == std::vector<std::string>{"/bin/sh", "-e", "/app/script", "x"}) && runtime.executable_path == "/bin/sh" && runtime.environment.empty());
  }
  {
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    CHECK(p.syscall(lin(322, kAtFdCwd, rig.str("/app/script2"), vector_of(rig, {"s2", "y"}), vector_of(rig, {}), 0)) == 0);      // execveat
    CHECK((runtime.arguments == std::vector<std::string>{"/bin/sh", "-e", "/app/script", "/app/script2", "y"}));
  }
  {      // errors leave the program as it was
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    const uint64_t args = vector_of(rig, {"x"});
    CHECK(sres(p.syscall(lin(execve, rig.str("/app/nothing"), args, 0))) == -2);
    CHECK(sres(p.syscall(lin(execve, rig.str("/app"), args, 0))) == -13);
    CHECK(sres(p.syscall(lin(execve, rig.str("/app/text"), args, 0))) == -8);
    CHECK(sres(p.syscall(lin(execve, rig.str("/app/self1"), args, 0))) == -40);
    CHECK(sres(p.syscall(lin(execve, 0xDEAD0000, args, 0))) == -14);
    CHECK(sres(p.syscall(lin(execve, rig.str("/app/prog"), 0xDEAD0000, 0))) == -14);
    const uint64_t bad = rig.alloc(16);
    CHECK(rig.process->write_user_u64(bad, 0xDEAD0000) && rig.process->write_user_u64(bad + 8, 0));
    CHECK(sres(p.syscall(lin(execve, rig.str("/app/prog"), args, bad))) == -14);
    CHECK(sres(p.syscall(lin(322, kAtFdCwd, rig.str("/app/prog"), args, 0, 0x8000))) == -22);      // an unknown flag
    runtime.spawn_status = 0xC0000002u;
    CHECK(sres(p.syscall(lin(execve, rig.str("/app/prog"), args, 0))) == -38);
    CHECK(!runtime.spawned && !p.exited() && p.files().kind(0) != DescriptorKind::Closed);
  }
  {      // /bin/sh is the built-in shell: prepare_program_folders makes the marker (keeping a real shell), execve runs the script with it and execs what it starts
    filesystem::RamFileSystem other(A);
    CHECK(other.create_directory("/Linux") == Status::Ok && other.create_directory("/Linux/bin") == Status::Ok);
    make_file(other, "/Linux/bin/bash", "real bash");
    CHECK(prepare_program_folders(other));
    CHECK(read_file(other, "/Linux/bin/bash") == "real bash" && read_file(other, "/Linux/bin/sh").rfind("#!tcos-builtin-shell\n", 0) == 0);
    make_file(fs, "/Linux/bin/sh", read_file(other, "/Linux/bin/sh"));      // (this tree had a stand-in ELF there: the marker replaces it)
    make_file(fs, "/Linux/bin/bash", read_file(other, "/Linux/bin/sh"));
    make_file(fs, "/Linux/app/launcher", "#!/bin/sh -e\nexec /app/prog\n");
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    const uint64_t env = vector_of(rig, {"APPDIR=/app"});
    CHECK(sres(p.syscall(lin(execve, rig.str("/bin/sh"), vector_of(rig, {"sh", "/app/launcher"}), env))) == -8);      // no shell installed
    process::linuxabi::install_builtin_shell(fake_shell);
    CHECK(sres(p.syscall(lin(execve, rig.str("/bin/sh"), vector_of(rig, {"sh"}), env))) == -8);                       // no script
    CHECK(sres(p.syscall(lin(execve, rig.str("/bin/sh"), vector_of(rig, {"sh", "-c", "echo"}), env))) == -8);        // no command strings
    CHECK(!runtime.spawned && !p.exited());
    CHECK(p.syscall(lin(execve, rig.str("/app/launcher"), vector_of(rig, {"launcher", "x y"}), env)) == 0);
    CHECK(g_shell_script == "/app/launcher" && (g_shell_arguments == std::vector<std::string>{"x y"}) && (g_shell_environment == std::vector<std::string>{"APPDIR=/app"}));
    CHECK(runtime.spawned && (runtime.arguments == std::vector<std::string>{"/app/prog", "from the script"}) && (runtime.environment == std::vector<std::string>{"S=1"}));
    CHECK(runtime.executable_path == "/app/prog" && p.exited() && p.exit_code() == 42);
  }
  {      // a real shell (by name) asked to run a script: the built-in shell runs it; with -c the real one runs
    make_file(fs, "/Linux/app/dash", elf);
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    CHECK(p.syscall(lin(execve, rig.str("/app/dash"), vector_of(rig, {"dash", "-e", "/app/launcher", "q"}), 0)) == 0);
    CHECK(g_shell_script == "/app/launcher" && (g_shell_arguments == std::vector<std::string>{"q"}) && runtime.executable_path == "/app/prog");
  }
  {
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    g_shell_script.clear();
    CHECK(p.syscall(lin(execve, rig.str("/app/dash"), vector_of(rig, {"dash", "-c", "true"}), 0)) == 0);
    CHECK(g_shell_script.empty() && runtime.executable_path == "/app/dash" && (runtime.arguments == std::vector<std::string>{"dash", "-c", "true"}));
  }
  {      // a script that starts nothing: the program ends there, with 0
    Rig rig(SyscallAbi::Linux, fs);
    Process& p = *rig.process;
    ExecRuntime runtime;
    p.attach_runtime(&runtime);
    make_file(fs, "/Linux/app/quiet", "#!/bin/bash\necho\n");
    CHECK(p.syscall(lin(execve, rig.str("/bin/bash"), vector_of(rig, {"bash", "--norc", "--", "/app/quiet", "a"}), 0)) == 0);
    CHECK(g_shell_script == "/app/quiet" && (g_shell_arguments == std::vector<std::string>{"a"}));
    CHECK(!runtime.spawned && p.exited() && p.exit_code() == 0 && p.files().kind(0) == DescriptorKind::Closed);
    process::linuxabi::install_builtin_shell(nullptr);
  }
  {      // without a runtime there is no other process to become
    Rig rig(SyscallAbi::Linux, fs);
    CHECK(sres(rig.process->syscall(lin(execve, rig.str("/app/prog"), vector_of(rig, {"p"}), 0))) == -38);
    CHECK(!rig.process->exited());
  }
}

// Garbage in the program's memory and wild pointers in the arguments must only ever produce errors.
static void test_hostile_arguments() {
  filesystem::RamFileSystem fs(A);
  populate(fs);
  uint64_t seed = 12345;
  auto next = [&]() { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return seed >> 17; };
  for (SyscallAbi abi : {SyscallAbi::Linux, SyscallAbi::Windows}) {
    Rig rig(abi, fs);
    for (int round = 0; round < 3000; ++round) {
      uint8_t junk[512];
      for (uint8_t& b : junk) b = uint8_t(next());
      if (round % 3 == 0) for (int i = 0; i < 40; ++i) junk[next() % 512] = "\\/.:*?<>|AZaz "[next() % 14];
      CHECK(rig.space.write_privileged(0x20000, ConstByteView(junk, sizeof(junk))));
      SyscallRequest r;
      r.user_stack = 0x1F000;
      uint64_t* a = r.args;
      for (int i = 0; i < 6; ++i) a[i] = (next() % 4 == 0) ? next() : 0x20000 + next() % 0x800;
      for (int i = 0; i < 12; ++i) rig.process->write_user_u64(0x1F000 + 0x28 + i * 8, (next() % 3 == 0) ? next() : 0x20000 + next() % 0x800);
      if (abi == SyscallAbi::Linux) {
        static const uint16_t numbers[] = {0, 1, 2, 3, 4, 5, 6, 8, 16, 17, 18, 19, 20, 21, 59, 72, 76, 77, 78, 79, 80, 82, 83, 84, 87, 89, 217, 257, 258, 262, 263, 264, 267, 269, 316, 322, 332};
        r.number = numbers[next() % (sizeof(numbers) / sizeof(numbers[0]))];
        a[0] = (next() % 2) ? next() % 40 : a[0];
      } else {
        r.number = 10 + next() % 8;      // the file services
        if (next() % 2) a[0] = (next() % 40) * 4;
      }
      (void)rig.process->syscall(r);
    }
  }
  CHECK(read_file(fs, "/secret.txt") == "outside both trees");      // nothing outside the trees was touched
}

int main() {
  test_paths();
  test_prepare();
  test_linux_files();
  test_linux_links_and_proc();
  test_linux_execve();
  test_linux_statfs_link_flock();
  test_dxg_device();
  test_windows_files();
  test_change_notifications();
  test_read_directory_changes();
  test_directory_requests();
  test_notify_record_format();
  test_mailslots();
  test_hostile_arguments();
  CHECK(A.live == 0);
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("ProcessFilesTest: all passed\n");
  return 0;
}
