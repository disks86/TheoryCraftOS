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

// Host-side tests for the filesystem interface, RamFileSystem and FatFileSystem
// (the latter against FAT12/16/32 images built here, on devices of 512 and 2048 byte blocks).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "DiscardWorkload.hpp"
#include "FatImage.hpp"
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "FileSystem/ChangeWatch.hpp"
#include "FileSystem/Fat/FatFileSystem.hpp"
#include "FileSystem/Mount/MountTable.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Hardware/StorageDevice/Partition/PartitionStorageDevice.hpp"

using namespace filesystem;

struct TestAllocator final : allocators::IAllocator {
  int live = 0; bool fail = false;
  void* allocate(uint64_t size) override { if (fail) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)
#define CHECK_STATUS(expr, want) do { Status got_ = (expr); if (got_ != (want)) { printf("FAILED line %d: %s -> %s, want %s\n", __LINE__, #expr, status_name(got_), status_name(want)); ++g_failed; } } while (0)

#include "FileTimes.hpp"
#include "WindowsAttributesCheck.hpp"

static ConstByteView bytes_of(const char* s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s), strlen(s)); }

// Everything in a directory, as "name" or "name/" strings joined by ','.
static void list(IFileSystem& fs, const char* path, char* out, size_t cap) {
  out[0] = 0;
  UniquePointer<IDirectory> dir;
  if (fs.open_directory(path, &dir) != Status::Ok) { strcpy(out, "!open"); return; }
  DirectoryEntry e;
  while (dir->next(&e) == Status::Ok) {
    if (out[0]) strncat(out, ",", cap - strlen(out) - 1);
    strncat(out, e.name.c_str(), cap - strlen(out) - 1);
    if (e.type == NodeType::Directory) strncat(out, "/", cap - strlen(out) - 1);
  }
}

static bool read_all(IFileSystem& fs, const char* path, uint8_t* out, uint64_t cap, uint64_t* length) {
  UniquePointer<IFile> f;
  if (fs.open_file(path, OpenMode::Read, &f) != Status::Ok) return false;
  *length = f->size();
  if (*length > cap) return false;
  uint64_t got = 0;
  return f->read(0, ByteView(out, *length), &got) == Status::Ok && got == *length;
}

static void test_paths() {
  StringView rest = "//a/./bb///c/", c;
  CHECK(next_component(&rest, &c) && c.equals("a"));
  CHECK(next_component(&rest, &c) && is_dot(c));
  CHECK(next_component(&rest, &c) && c.equals("bb"));
  CHECK(next_component(&rest, &c) && c.equals("c"));
  CHECK(!next_component(&rest, &c));
  StringView parent, leaf;
  CHECK(split_parent("/a/b/c", &parent, &leaf) && leaf.equals("c") && parent.equals("/a/b/"));
  CHECK(split_parent("x", &parent, &leaf) && leaf.equals("x") && parent.empty());
  CHECK(split_parent("/a/b/./", &parent, &leaf) && leaf.equals("b"));
  CHECK(!split_parent("/", &parent, &leaf) && !split_parent("", &parent, &leaf) && !split_parent("/./", &parent, &leaf));
  CHECK(valid_name("a b.txt") && !valid_name("") && !valid_name(".") && !valid_name("..") && !valid_name(StringView("a\0b", 3)));
  char longname[300]; memset(longname, 'x', sizeof longname);
  CHECK(valid_name(StringView(longname, 255)) && !valid_name(StringView(longname, 256)));
}

static void test_layout() {
  TestAllocator alloc;
  {
    RamFileSystem ram(alloc);
    CHECK(layout::create_folders(ram));
    for (const char* folder : layout::kFolders) {
      DirectoryEntry entry;
      CHECK_STATUS(ram.stat(folder, &entry), Status::Ok);
      CHECK(entry.type == NodeType::Directory);
    }
    for (const char* folder : layout::kWindowsFolders) {
      DirectoryEntry entry;
      CHECK_STATUS(ram.stat(folder, &entry), Status::Ok);
      CHECK(entry.type == NodeType::Directory);
    }
    for (const char* folder : layout::kLinuxFolders) {
      DirectoryEntry entry;
      CHECK_STATUS(ram.stat(folder, &entry), Status::Ok);
      CHECK(entry.type == NodeType::Directory);
    }
    // again: what is there stays
    UniquePointer<IFile> file;
    CHECK_STATUS(ram.open_file("/Desktop/Downloads/a.bin", OpenMode::CreateTruncate, &file), Status::Ok);
    file.reset();
    CHECK(layout::create_folders(ram));
    DirectoryEntry kept;
    CHECK_STATUS(ram.stat("/Desktop/Downloads/a.bin", &kept), Status::Ok);

    String path(alloc);
    CHECK(layout::app_store_path(&path, "Browser", "Cache") && path.view().equals("/AppStore/Browser/Cache"));
    CHECK(layout::app_store_path(&path, "Browser") && path.view().equals("/AppStore/Browser"));
    CHECK(!layout::app_store_path(&path, "") && !layout::app_store_path(&path, ".."));
    CHECK_STATUS(layout::create_app_folder(ram, "Browser", alloc), Status::Ok);
    CHECK_STATUS(layout::create_app_folder(ram, "Browser", alloc), Status::Ok);
    CHECK_STATUS(ram.create_directory("/AppStore/Browser/Cache"), Status::Ok);
    CHECK_STATUS(layout::create_app_folder(ram, "..", alloc), Status::InvalidPath);

    RamFileSystem bare(alloc);   // a medium without the parent folders still works: "/AppStore" is made on demand
    CHECK_STATUS(layout::create_app_folder(bare, "Notes", alloc), Status::Ok);
    DirectoryEntry made;
    CHECK_STATUS(bare.stat("/AppStore/Notes", &made), Status::Ok);
  }
  CHECK(alloc.live == 0);
}

static void test_ram() {
  TestAllocator a;
  {
    RamFileSystem fs(a);
    char l[256];
    CHECK(fs.info().type_name.equals("ramfs") && !fs.info().read_only);
    list(fs, "/", l, sizeof l); CHECK(!strcmp(l, ""));
    CHECK_STATUS(fs.create_directory("/etc"), Status::Ok);
    CHECK_STATUS(fs.create_directory("/etc"), Status::AlreadyExists);
    CHECK_STATUS(fs.create_directory("/nope/x"), Status::NotFound);
    CHECK_STATUS(fs.create_directory("/"), Status::InvalidPath);
    CHECK_STATUS(fs.create_directory("/etc/../b"), Status::InvalidPath);

    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/etc/motd", OpenMode::Read, &f), Status::NotFound);
    CHECK_STATUS(fs.open_file("/etc/motd", OpenMode::CreateOrOpen, &f), Status::Ok);
    uint64_t n = 0;
    CHECK_STATUS(f->write(0, bytes_of("hello"), &n), Status::Ok); CHECK(n == 5 && f->size() == 5);
    CHECK_STATUS(f->write(8, bytes_of("!"), &n), Status::Ok); CHECK(f->size() == 9);  // gap of zeros
    uint8_t buf[16];
    CHECK_STATUS(f->read(0, ByteView(buf), &n), Status::Ok);
    CHECK(n == 9 && !memcmp(buf, "hello\0\0\0!", 9));
    CHECK_STATUS(f->read(7, ByteView(buf, 100 > 16 ? 16 : 16), &n), Status::Ok); CHECK(n == 2);
    CHECK_STATUS(f->read(9, ByteView(buf), &n), Status::Ok); CHECK(n == 0);
    CHECK_STATUS(f->read(1000, ByteView(buf), &n), Status::Ok); CHECK(n == 0);
    CHECK_STATUS(f->resize(3), Status::Ok); CHECK(f->size() == 3);
    CHECK_STATUS(f->resize(6), Status::Ok);
    CHECK_STATUS(f->read(0, ByteView(buf), &n), Status::Ok); CHECK(n == 6 && !memcmp(buf, "hel\0\0\0", 6));  // regrown part is zero, not stale
    CHECK_STATUS(f->write(~uint64_t{0}, bytes_of("x"), &n), Status::InvalidArgument);

    // Busy while open; truncating an open file is refused too.
    CHECK_STATUS(fs.remove("/etc/motd"), Status::Busy);
    UniquePointer<IFile> g;
    CHECK_STATUS(fs.open_file("/etc/motd", OpenMode::CreateTruncate, &g), Status::Busy);
    g.reset();
    f.reset();
    DirectoryEntry e;
    CHECK_STATUS(fs.stat("/etc/motd", &e), Status::Ok);
    CHECK(e.name.equals("motd") && e.type == NodeType::File && e.size == 6);
    CHECK_STATUS(fs.stat("/etc", &e), Status::Ok); CHECK(e.type == NodeType::Directory && e.size == 0);
    CHECK_STATUS(fs.stat("/", &e), Status::Ok); CHECK(e.name.empty() && e.type == NodeType::Directory);
    CHECK_STATUS(fs.stat("etc//./motd/", &e), Status::Ok);  // sloppy spelling
    CHECK_STATUS(fs.stat("/ETC/motd", &e), Status::NotFound);  // case sensitive
    CHECK_STATUS(fs.stat("/etc/motd/x", &e), Status::NotADirectory);

    CHECK_STATUS(fs.open_file("/etc", OpenMode::Read, &f), Status::IsADirectory);
    CHECK_STATUS(fs.open_file("/etc", OpenMode::CreateOrOpen, &f), Status::IsADirectory);
    CHECK_STATUS(fs.open_file("/", OpenMode::CreateOrOpen, &f), Status::InvalidPath);
    UniquePointer<IDirectory> d;
    CHECK_STATUS(fs.open_directory("/etc/motd", &d), Status::NotADirectory);

    CHECK_STATUS(fs.open_file("/etc/motd", OpenMode::Read, &f), Status::Ok);
    CHECK_STATUS(f->write(0, bytes_of("x"), &n), Status::ReadOnly);
    CHECK_STATUS(f->resize(0), Status::ReadOnly);
    f.reset();
    CHECK_STATUS(fs.open_file("/etc/motd", OpenMode::CreateTruncate, &f), Status::Ok); CHECK(f->size() == 0);
    f.reset();

    // Rename and move.
    CHECK_STATUS(fs.create_directory("/var"), Status::Ok);
    CHECK_STATUS(fs.rename("/etc/motd", "/var/issue"), Status::Ok);
    list(fs, "/etc", l, sizeof l); CHECK(!strcmp(l, ""));
    list(fs, "/var", l, sizeof l); CHECK(!strcmp(l, "issue"));
    CHECK_STATUS(fs.create_directory("/var/sub"), Status::Ok);
    CHECK_STATUS(fs.rename("/var", "/var/sub/x"), Status::InvalidArgument);
    CHECK_STATUS(fs.rename("/var", "/var"), Status::Ok);
    CHECK_STATUS(fs.rename("/var/issue", "/var/sub"), Status::AlreadyExists);
    CHECK_STATUS(fs.rename("/missing", "/y"), Status::NotFound);
    CHECK_STATUS(fs.rename("/var", "/etc/v2"), Status::Ok);
    list(fs, "/", l, sizeof l); CHECK(!strcmp(l, "etc/"));
    list(fs, "/etc/v2", l, sizeof l); CHECK(!strcmp(l, "issue,sub/"));

    // Remove.
    CHECK_STATUS(fs.remove("/etc"), Status::NotEmpty);
    CHECK_STATUS(fs.remove("/etc/v2/sub"), Status::Ok);
    CHECK_STATUS(fs.remove("/etc/v2/issue"), Status::Ok);
    CHECK_STATUS(fs.remove("/etc/v2/issue"), Status::NotFound);
    CHECK_STATUS(fs.remove("/"), Status::InvalidPath);

    // Directory iteration and rewind; a handle keeps the directory busy.
    CHECK_STATUS(fs.open_directory("/etc/v2", &d), Status::Ok);
    CHECK_STATUS(fs.remove("/etc/v2"), Status::Busy);
    d.reset();
    CHECK_STATUS(fs.remove("/etc/v2"), Status::Ok);
    CHECK_STATUS(fs.remove("/etc"), Status::Ok);
  }
  CHECK(a.live == 0);

  // Size limit.
  {
    RamFileSystem fs(a, 100);
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/a", OpenMode::CreateOrOpen, &f), Status::Ok);
    uint8_t big[200] = {};
    uint64_t n;
    CHECK_STATUS(f->write(0, ConstByteView(big, 60), &n), Status::Ok);
    CHECK(fs.info().total_bytes == 100 && fs.info().free_bytes == 40);
    CHECK_STATUS(f->write(0, ConstByteView(big, 101), &n), Status::NoSpace); CHECK(n == 0 && f->size() == 60);
    UniquePointer<IFile> g;
    CHECK_STATUS(fs.open_file("/b", OpenMode::CreateOrOpen, &g), Status::Ok);
    CHECK_STATUS(g->write(0, ConstByteView(big, 41), &n), Status::NoSpace);
    CHECK_STATUS(g->write(0, ConstByteView(big, 40), &n), Status::Ok);
    CHECK(fs.info().free_bytes == 0);
    f.reset(); g.reset();
    CHECK_STATUS(fs.remove("/a"), Status::Ok);
    CHECK(fs.info().free_bytes == 60);
  }
  CHECK(a.live == 0);

  // Out of memory leaves things consistent.
  {
    RamFileSystem fs(a);
    a.fail = true;
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.create_directory("/d"), Status::OutOfMemory);
    CHECK_STATUS(fs.open_file("/f", OpenMode::CreateOrOpen, &f), Status::OutOfMemory);
    a.fail = false;
    CHECK_STATUS(fs.open_file("/f", OpenMode::CreateOrOpen, &f), Status::Ok);
    a.fail = true;
    uint64_t n;
    CHECK_STATUS(f->write(0, bytes_of("data"), &n), Status::OutOfMemory); CHECK(f->size() == 0);
    a.fail = false;
    f.reset();
    DirectoryEntry e;
    CHECK_STATUS(fs.stat("/d", &e), Status::NotFound);
  }
  CHECK(a.live == 0);

  // Many files, and a big file.
  {
    RamFileSystem fs(a);
    char name[16];
    for (int i = 0; i < 100; ++i) {
      snprintf(name, sizeof name, "/f%d", i);
      UniquePointer<IFile> f;
      CHECK_STATUS(fs.open_file(name, OpenMode::CreateOrOpen, &f), Status::Ok);
      uint64_t n; uint8_t b = static_cast<uint8_t>(i);
      CHECK_STATUS(f->write(0, ConstByteView(&b, 1), &n), Status::Ok);
    }
    UniquePointer<IDirectory> d;
    CHECK_STATUS(fs.open_directory("/", &d), Status::Ok);
    DirectoryEntry e; int count = 0;
    while (d->next(&e) == Status::Ok) ++count;
    CHECK(count == 100);
    d->rewind(); CHECK_STATUS(d->next(&e), Status::Ok); CHECK(e.name.equals("f0") && e.size == 1);
    d.reset();
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/big", OpenMode::CreateOrOpen, &f), Status::Ok);
    uint8_t chunk[1000]; uint64_t n;
    for (int i = 0; i < 1000; ++i) { memset(chunk, i, sizeof chunk); CHECK_STATUS(f->write(uint64_t{1000} * i, ConstByteView(chunk), &n), Status::Ok); }
    CHECK(f->size() == 1000000);
    CHECK_STATUS(f->read(uint64_t{1000} * 777 + 5, ByteView(chunk, 3), &n), Status::Ok);
    CHECK(n == 3 && chunk[0] == (777 & 255));
  }
  CHECK(a.live == 0);
}

// A storage device over a byte array.
struct MemDisk final : hardware::IStorageDevice {
  MemDisk(const uint8_t* image, uint64_t length, uint32_t block, bool writable = false) : block_size(block), can_write(writable) {
    blocks = (length + block - 1) / block;
    data = static_cast<uint8_t*>(calloc(blocks, block));
    memcpy(data, image, length);
  }
  ~MemDisk() { free(data); }
  const char* name() const override { return "memdisk"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  hardware::StorageInfo info() const override { hardware::StorageInfo i; i.block_count = blocks; i.block_size = block_size; i.read_only = !can_write; i.discard = dc.enabled; i.write_zeroes = dc.zeroes; return i; }
  hardware::StorageStatistics statistics() const override { return {}; }
  bool read(uint64_t lba, ByteView buffer) override {
    if (buffer.size() % block_size || lba + buffer.size() / block_size > blocks) return false;
    memcpy(buffer.data(), data + lba * block_size, buffer.size());
    return true;
  }
  bool write(uint64_t lba, ConstByteView buffer) override {
    if (!can_write || buffer.size() % block_size || lba + buffer.size() / block_size > blocks) return false;
    memcpy(data + lba * block_size, buffer.data(), buffer.size());
    return true;
  }
  bool flush() override { return true; }
  bool discard(uint64_t lba, uint64_t count) override { return dc.discard(data, blocks, block_size, lba, count); }
  bool write_zeroes(uint64_t lba, uint64_t count) override { return can_write && dc.write_zeroes(data, blocks, block_size, lba, count); }
  uint8_t* data; uint64_t blocks; uint32_t block_size; bool can_write;
  discard_test::DiscardCounters dc;
};

static void test_fat(FatImage::Kind kind, uint32_t block, const char* label) {
  TestAllocator a;
  {
    FatImage im(kind);
    uint8_t pattern[1700];
    for (uint32_t i = 0; i < sizeof pattern; ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 3);
    static const uint16_t long_name[] = {'L','o','n','g',' ','F','i','l','e',' ','N','a','m','e','.','t','x','t', 0};
    static const uint16_t accent[] = {'c','a','f', 0xE9, 0x20AC, 0xD83D, 0xDE00, 0};  // cafe-acute, euro, an emoji
    FatImage::Dir sub, many;
    im.file(im.root, "HELLO   TXT", nullptr, reinterpret_cast<const uint8_t*>("hello fat"), 9);
    im.file(im.root, "LONGFI~1TXT", long_name, pattern, sizeof pattern);
    im.file(im.root, "CAF~1   TXT", accent, pattern, 10);
    im.dir(im.root, sub, "SUB        ", nullptr);
    im.file(sub, "INNER   BIN", nullptr, pattern, 512);  // exactly one cluster
    im.file(sub, "EMPTY   DAT", nullptr, nullptr, 0);
    im.dir(sub, many, "MANY       ", nullptr);
    uint8_t* gone = im.add(im.root, "DELETED TXT", nullptr, 0x20, 0, 0); gone[0] = 0xE5;
    uint8_t* vol = im.add(im.root, "THEVOLUME  ", nullptr, 0x08, 0, 0); (void)vol;
    uint8_t* lower = im.add(im.root, "LOWER   TXT", nullptr, 0x20, 0, 0);
    lower[12] = 0x18;  // the NT lower-case flags: this one is shown as "lower.txt"
    for (int i = 0; i < 40; ++i) {  // more entries than fit in a cluster (16) to make the directory a chain
      char n[16]; snprintf(n, sizeof n, "F%-7dBIN", i);
      im.file(many, n, nullptr, pattern, 3);
    }
    MemDisk disk(im.img, im.total * 512ull, block);

    UniquePointer<IFileSystem> fsp;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
    if (!fsp) { printf("  (%s: mount failed, skipping)\n", label); return; }
    IFileSystem& fs = *fsp;
    FileSystemInfo info = fs.info();
    CHECK(info.read_only);
    CHECK(info.type_name.equals(kind == FatImage::F12 ? "FAT12" : kind == FatImage::F16 ? "FAT16" : "FAT32"));
    CHECK(info.label.equals(kind == FatImage::F32 ? "FAT32 VOL" : "SMALLVOL"));
    CHECK(info.total_bytes > 0);

    char l[1024];
    list(fs, "/", l, sizeof l);
    char want[256];
    snprintf(want, sizeof want, "HELLO.TXT,Long File Name.txt,caf\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80,SUB/,lower.txt");
    if (strcmp(l, want)) { printf("FAILED root listing (%s): %s\n", label, l); ++g_failed; }
    list(fs, "/sub", l, sizeof l); CHECK(!strcmp(l, "INNER.BIN,EMPTY.DAT,MANY/"));
    list(fs, "/SUB/many/", l, sizeof l); CHECK(strstr(l, "F0.BIN,F1.BIN") == l && strstr(l, "F39.BIN"));
    { int commas = 0; for (char* p = l; *p; ++p) commas += *p == ','; CHECK(commas == 39); }

    uint8_t buf[2048]; uint64_t len = 0;
    CHECK(read_all(fs, "/hello.txt", buf, sizeof buf, &len) && len == 9 && !memcmp(buf, "hello fat", 9));  // case insensitive
    CHECK(read_all(fs, "/long file name.TXT", buf, sizeof buf, &len) && len == sizeof pattern && !memcmp(buf, pattern, len));
    CHECK(read_all(fs, "/Sub/Inner.bin", buf, sizeof buf, &len) && len == 512 && !memcmp(buf, pattern, 512));
    CHECK(read_all(fs, "/sub/empty.dat", buf, sizeof buf, &len) && len == 0);
    CHECK(read_all(fs, "/sub/many/F39.BIN", buf, sizeof buf, &len) && len == 3 && !memcmp(buf, pattern, 3));

    // Partial reads across cluster boundaries, forwards and backwards.
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/Long File Name.txt", OpenMode::Read, &f), Status::Ok);
    uint64_t n;
    CHECK_STATUS(f->read(500, ByteView(buf, 30), &n), Status::Ok); CHECK(n == 30 && !memcmp(buf, pattern + 500, 30));
    CHECK_STATUS(f->read(1500, ByteView(buf, 500), &n), Status::Ok); CHECK(n == 200 && !memcmp(buf, pattern + 1500, 200));
    CHECK_STATUS(f->read(10, ByteView(buf, 1100), &n), Status::Ok); CHECK(n == 1100 && !memcmp(buf, pattern + 10, 1100));
    CHECK_STATUS(f->read(1700, ByteView(buf, 8), &n), Status::Ok); CHECK(n == 0);
    CHECK_STATUS(f->read(0, ByteView(buf, 0), &n), Status::Ok); CHECK(n == 0);
    CHECK_STATUS(f->write(0, bytes_of("x"), &n), Status::ReadOnly);
    CHECK_STATUS(f->resize(0), Status::ReadOnly);
    f.reset();

    DirectoryEntry e;
    CHECK_STATUS(fs.stat("/hello.txt", &e), Status::Ok);
    CHECK(e.name.equals("HELLO.TXT") && e.size == 9 && e.type == NodeType::File);
    CHECK_STATUS(fs.stat("/sub/", &e), Status::Ok); CHECK(e.type == NodeType::Directory && e.size == 0);
    CHECK_STATUS(fs.stat("/", &e), Status::Ok); CHECK(e.type == NodeType::Directory && e.name.empty());
    CHECK_STATUS(fs.stat("/nothing", &e), Status::NotFound);
    CHECK_STATUS(fs.stat("/deleted.txt", &e), Status::NotFound);
    CHECK_STATUS(fs.stat("/thevolume", &e), Status::NotFound);
    CHECK_STATUS(fs.stat("/hello.txt/x", &e), Status::NotADirectory);
    CHECK_STATUS(fs.stat("/sub/../hello.txt", &e), Status::InvalidPath);
    CHECK_STATUS(fs.stat("/sub/.", &e), Status::Ok);
    CHECK_STATUS(fs.open_file("/sub", OpenMode::Read, &f), Status::IsADirectory);
    UniquePointer<IDirectory> d;
    CHECK_STATUS(fs.open_directory("/hello.txt", &d), Status::NotADirectory);

    CHECK_STATUS(fs.open_file("/hello.txt", OpenMode::ReadWrite, &f), Status::ReadOnly);
    CHECK_STATUS(fs.open_file("/new", OpenMode::CreateOrOpen, &f), Status::ReadOnly);
    CHECK_STATUS(fs.create_directory("/x"), Status::ReadOnly);
    CHECK_STATUS(fs.remove("/hello.txt"), Status::ReadOnly);
    CHECK_STATUS(fs.rename("/hello.txt", "/y"), Status::ReadOnly);

    CHECK_STATUS(fs.open_directory("/sub", &d), Status::Ok);
    int count = 0; while (d->next(&e) == Status::Ok) ++count;
    CHECK(count == 3);
    CHECK_STATUS(d->next(&e), Status::EndOfDirectory);
    d->rewind(); CHECK_STATUS(d->next(&e), Status::Ok); CHECK(e.name.equals("INNER.BIN") && e.size == 512);
    d.reset();
    fsp.reset();
    CHECK(a.live == 0);
  }
  CHECK(a.live == 0);
}

static void test_fat_bad() {
  TestAllocator a;
  FatImage im(FatImage::F16);
  UniquePointer<IFileSystem> fs;
  { MemDisk disk(im.img, im.total * 512ull, 512);
    im.img[510] = 0;
    MemDisk bad(im.img, im.total * 512ull, 512);
    CHECK_STATUS(FatFileSystem::mount(a, bad, 0, &fs), Status::Corrupt);
    im.img[510] = 0x55;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 5000, &fs), Status::Corrupt);       // not at a boot sector
    CHECK_STATUS(FatFileSystem::mount(a, disk, 1u << 30, &fs), Status::InvalidArgument);
    a.fail = true;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fs), Status::OutOfMemory);
    a.fail = false;
    CHECK(!fs);

    // A cluster chain that loops, and one that points at nonsense, must end in an error, not a hang.
    FatImage::Dir sub;
    FatImage::Dir& root = im.root;
    uint8_t data[2000] = {1};
    im.file(root, "LOOP    BIN", nullptr, data, 2000);   // clusters 2..5
    im.dir(root, sub, "SUB        ", nullptr);
    im.set_fat(5, 3);                                    // loops back inside the file (a file of 4 clusters is fine, the link is not)
    MemDisk looped(im.img, im.total * 512ull, 512);
    CHECK_STATUS(FatFileSystem::mount(a, looped, 0, &fs), Status::Ok);
    UniquePointer<IFile> f; uint64_t n; uint8_t buf[2000];
    CHECK_STATUS(fs->open_file("/loop.bin", OpenMode::Read, &f), Status::Ok);
    CHECK_STATUS(f->read(0, ByteView(buf), &n), Status::Ok);  // 2000 bytes fit in the 4 clusters; looping is only reachable past them
    im.set_fat(3, 0xFFF0);                                    // a reserved/bad link
    MemDisk badlink(im.img, im.total * 512ull, 512);
    UniquePointer<IFileSystem> fs2;
    CHECK_STATUS(FatFileSystem::mount(a, badlink, 0, &fs2), Status::Ok);
    f.reset();
    CHECK_STATUS(fs2->open_file("/loop.bin", OpenMode::Read, &f), Status::Ok);
    CHECK_STATUS(f->read(0, ByteView(buf), &n), Status::Corrupt);
    f.reset(); fs.reset(); fs2.reset();
  }
  CHECK(a.live == 0);
}

// A volume that does not start at block 0: directly via first_block, and through a partition window.
static void test_fat_offset() {
  TestAllocator a;
  FatImage im(FatImage::F16);
  im.file(im.root, "HELLO   TXT", nullptr, reinterpret_cast<const uint8_t*>("hello fat"), 9);
  const uint64_t prefix = 100;
  const uint64_t image_bytes = im.total * 512ull;
  uint8_t* shifted = static_cast<uint8_t*>(calloc(prefix + im.total, 512));
  memcpy(shifted + prefix * 512, im.img, image_bytes);
  MemDisk disk(shifted, (prefix + im.total) * 512ull, 512);
  free(shifted);
  uint8_t buf[16]; uint64_t len = 0;
  {
    UniquePointer<IFileSystem> fs;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fs), Status::Corrupt);  // block 0 is not a boot sector
    CHECK_STATUS(FatFileSystem::mount(a, disk, prefix, &fs), Status::Ok);
    CHECK(fs && read_all(*fs, "/hello.txt", buf, sizeof buf, &len) && len == 9 && !memcmp(buf, "hello fat", 9));
  }
  {
    hardware::PartitionStorageDevice part(disk, prefix, im.total, 1);
    UniquePointer<IFileSystem> fs;
    CHECK_STATUS(FatFileSystem::mount(a, part, 0, &fs), Status::Ok);
    CHECK(fs && read_all(*fs, "/hello.txt", buf, sizeof buf, &len) && len == 9 && !memcmp(buf, "hello fat", 9));
  }
  CHECK(a.live == 0);
}


// Writing: create, grow, shrink, rename, remove, long names, directories that outgrow a cluster, a full disk, and a remount that finds it all.
static void test_fat_write(FatImage::Kind kind, uint32_t block, const char* label) {
  TestAllocator a;
  {
    FatImage im(kind);
    static const uint16_t existing_long[] = {'Q','u','a','r','t','e','r','l','y',' ','R','e','p','o','r','t',' ','2','0','2','6','.','t','x','t', 0};
    im.file(im.root, "HELLO   TXT", nullptr, reinterpret_cast<const uint8_t*>("hello fat"), 9);
    im.file(im.root, "QUARTE~1TXT", existing_long, reinterpret_cast<const uint8_t*>("old"), 3);
    MemDisk disk(im.img, im.total * 512ull, block, true);
    UniquePointer<IFileSystem> fsp;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
    if (!fsp) { printf("  (%s: mount failed, skipping)\n", label); return; }
    IFileSystem& fs = *fsp;
    CHECK(!fs.info().read_only);
    const uint64_t free_at_start = fs.info().free_bytes;
    CHECK(free_at_start > 0);

    uint8_t pattern[6000];
    for (uint32_t i = 0; i < sizeof pattern; ++i) pattern[i] = static_cast<uint8_t>(i * 13 + 5);
    uint8_t buf[8192]; uint64_t n = 0, len = 0;
    char l[2048];

    // Create and write; a short lower-case name keeps its case, the listing shows it as given.
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/new.txt", OpenMode::Read, &f), Status::NotFound);
    CHECK_STATUS(fs.open_file("/new.txt", OpenMode::CreateOrOpen, &f), Status::Ok);
    CHECK(f && f->size() == 0);
    CHECK_STATUS(f->write(0, bytes_of("hello world"), &n), Status::Ok); CHECK(n == 11 && f->size() == 11);
    CHECK_STATUS(f->write(6, bytes_of("WORLD!!"), &n), Status::Ok); CHECK(n == 7 && f->size() == 13);
    f.reset();
    CHECK(read_all(fs, "/NEW.TXT", buf, sizeof buf, &len) && len == 13 && !memcmp(buf, "hello WORLD!!", 13));
    DirectoryEntry e;
    CHECK_STATUS(fs.stat("/new.txt", &e), Status::Ok); CHECK(e.name.equals("new.txt") && e.size == 13);

    // A write that starts past the end leaves zeros in the gap; a multi-cluster file reads back whole.
    CHECK_STATUS(fs.open_file("/big.bin", OpenMode::CreateTruncate, &f), Status::Ok);
    CHECK_STATUS(f->write(1000, ConstByteView(pattern, sizeof pattern), &n), Status::Ok); CHECK(n == sizeof pattern && f->size() == 1000 + sizeof pattern);
    CHECK_STATUS(f->read(0, ByteView(buf, 1000), &n), Status::Ok); { bool zeros = n == 1000; for (int i = 0; i < 1000; ++i) zeros &= buf[i] == 0; CHECK(zeros); }
    CHECK_STATUS(f->read(1000, ByteView(buf, sizeof pattern), &n), Status::Ok); CHECK(n == sizeof pattern && !memcmp(buf, pattern, n));
    // Shrinking and growing again must not bring back the old bytes.
    CHECK_STATUS(f->resize(2000), Status::Ok); CHECK(f->size() == 2000);
    CHECK_STATUS(f->resize(5000), Status::Ok); CHECK(f->size() == 5000);
    CHECK_STATUS(f->read(1990, ByteView(buf, 20), &n), Status::Ok);
    { bool ok = n == 20; for (int i = 0; i < 10; ++i) ok &= buf[i] == pattern[990 + i]; for (int i = 10; i < 20; ++i) ok &= buf[i] == 0; CHECK(ok); }
    CHECK_STATUS(f->resize(0), Status::Ok); CHECK(f->size() == 0);
    CHECK_STATUS(f->write(0, bytes_of("again"), &n), Status::Ok);
    f.reset();
    CHECK(read_all(fs, "/big.bin", buf, sizeof buf, &len) && len == 5 && !memcmp(buf, "again", 5));
    // CreateTruncate empties an existing file; opening read-only refuses to write.
    CHECK_STATUS(fs.open_file("/big.bin", OpenMode::CreateTruncate, &f), Status::Ok); CHECK(f->size() == 0); f.reset();
    CHECK_STATUS(fs.open_file("/hello.txt", OpenMode::Read, &f), Status::Ok);
    CHECK_STATUS(f->write(0, bytes_of("x"), &n), Status::ReadOnly); CHECK_STATUS(f->resize(0), Status::ReadOnly);
    f.reset();
    CHECK_STATUS(fs.open_file("/hello.txt", OpenMode::ReadWrite, &f), Status::Ok);
    CHECK_STATUS(f->write(0, bytes_of("J"), &n), Status::Ok); f.reset();
    CHECK(read_all(fs, "/hello.txt", buf, sizeof buf, &len) && len == 9 && !memcmp(buf, "Jello fat", 9));
    CHECK_STATUS(fs.open_file("/missing", OpenMode::ReadWrite, &f), Status::NotFound);
    CHECK_STATUS(fs.open_file("/nodir/file", OpenMode::CreateOrOpen, &f), Status::NotFound);
    CHECK_STATUS(fs.open_file("/new.txt/x", OpenMode::CreateOrOpen, &f), Status::NotADirectory);

    // Long names: mixed case, spaces, many files with the same start (each needs its own ~N alias), non-ASCII.
    const char* names[] = {"Quarterly Report 2027.txt", "Quarterly Report 2028.txt", "Mixed Case.TXT", "caf\xC3\xA9 \xE2\x82\xAC.txt", "UPPER.TXT", "a.b.c", ".hidden", "Data.Bin"};
    for (const char* nm : names) {
      char path[64]; snprintf(path, sizeof path, "/%s", nm);
      CHECK_STATUS(fs.open_file(path, OpenMode::CreateOrOpen, &f), Status::Ok);
      CHECK_STATUS(f->write(0, bytes_of(nm), &n), Status::Ok);
      f.reset();
    }
    for (const char* nm : names) {
      char path[64]; snprintf(path, sizeof path, "/%s", nm);
      CHECK(read_all(fs, path, buf, sizeof buf, &len) && len == strlen(nm) && !memcmp(buf, nm, len));
    }
    CHECK(read_all(fs, "/QUARTERLY REPORT 2026.TXT", buf, sizeof buf, &len) && len == 3);   // the one that was there before
    list(fs, "/", l, sizeof l);
    for (const char* nm : names) if (!strstr(l, nm)) { printf("FAILED listing misses %s (%s): %s\n", nm, label, l); ++g_failed; }
    CHECK_STATUS(fs.open_file("/mixed case.txt", OpenMode::CreateOrOpen, &f), Status::Ok);   // the same name in other case is the same file
    CHECK(f->size() == strlen("Mixed Case.TXT")); f.reset();
    CHECK_STATUS(fs.open_file("/bad:name", OpenMode::CreateOrOpen, &f), Status::InvalidPath);
    CHECK_STATUS(fs.open_file("/trailing.", OpenMode::CreateOrOpen, &f), Status::InvalidPath);
    CHECK_STATUS(fs.open_file("/../b", OpenMode::CreateOrOpen, &f), Status::InvalidPath);

    // Directories, also one that needs more than a cluster, and files inside them.
    CHECK_STATUS(fs.create_directory("/docs"), Status::Ok);
    CHECK_STATUS(fs.create_directory("/docs"), Status::AlreadyExists);
    CHECK_STATUS(fs.create_directory("/hello.txt"), Status::AlreadyExists);
    CHECK_STATUS(fs.create_directory("/nope/x"), Status::NotFound);
    CHECK_STATUS(fs.create_directory("/docs/sub dir"), Status::Ok);
    list(fs, "/docs", l, sizeof l); CHECK(!strcmp(l, "sub dir/"));
    list(fs, "/docs/sub dir", l, sizeof l); CHECK(!strcmp(l, ""));
    for (int i = 0; i < 60; ++i) {
      char path[64]; snprintf(path, sizeof path, "/docs/sub dir/file number %d.dat", i);
      CHECK_STATUS(fs.open_file(path, OpenMode::CreateOrOpen, &f), Status::Ok);
      CHECK_STATUS(f->write(0, ConstByteView(pattern, 100 + i), &n), Status::Ok);
      f.reset();
    }
    { UniquePointer<IDirectory> d; CHECK_STATUS(fs.open_directory("/docs/sub dir", &d), Status::Ok);
      DirectoryEntry de; int count = 0; while (d->next(&de) == Status::Ok) ++count; CHECK(count == 60); }
    CHECK(read_all(fs, "/docs/sub dir/file number 59.dat", buf, sizeof buf, &len) && len == 159 && !memcmp(buf, pattern, 159));

    // Remove: not while it has contents or is open; free space comes back.
    CHECK_STATUS(fs.remove("/docs/sub dir"), Status::NotEmpty);
    CHECK_STATUS(fs.remove("/nothing"), Status::NotFound);
    CHECK_STATUS(fs.remove("/"), Status::InvalidPath);
    CHECK_STATUS(fs.open_file("/new.txt", OpenMode::Read, &f), Status::Ok);
    CHECK_STATUS(fs.remove("/new.txt"), Status::Busy);
    // (an open file can be renamed - a rename is asked for through an open file - and the open file goes on being that file: read, written and grown
    // under its new name, across directories too)
    CHECK_STATUS(fs.rename("/new.txt", "/renamed.txt"), Status::Ok);
    CHECK_STATUS(fs.stat("/new.txt", &e), Status::NotFound);
    { uint64_t moved_size = f->size(), got = 0; char first[4] = {};
      CHECK(moved_size > 0 && f->read(0, ByteView(reinterpret_cast<uint8_t*>(first), 4), &got) == Status::Ok && got == (moved_size < 4 ? moved_size : 4));
      UniquePointer<IFile> w; uint64_t put = 0;
      CHECK_STATUS(fs.open_file("/renamed.txt", OpenMode::ReadWrite, &w), Status::Ok);
      CHECK(w && w->write(moved_size, ConstByteView(reinterpret_cast<const uint8_t*>("tail"), 4), &put) == Status::Ok && put == 4);
      CHECK_STATUS(fs.rename("/renamed.txt", "/docs/moved while open.txt"), Status::Ok);
      CHECK(f->size() == moved_size + 4 && w->size() == moved_size + 4);
      CHECK_STATUS(fs.stat("/docs/moved while open.txt", &e), Status::Ok);
      CHECK(e.size == moved_size + 4);
      w.reset();
      CHECK_STATUS(fs.rename("/docs/moved while open.txt", "/new.txt"), Status::Ok); }
    CHECK_STATUS(fs.remove("/new.txt"), Status::Busy);
    f.reset();
    CHECK_STATUS(fs.remove("/new.txt"), Status::Ok);
    CHECK_STATUS(fs.stat("/new.txt", &e), Status::NotFound);

    // Rename: in place, across directories, a directory with its contents, onto a taken name, into itself.
    CHECK_STATUS(fs.rename("/hello.txt", "/Greeting Text.txt"), Status::Ok);
    CHECK_STATUS(fs.stat("/hello.txt", &e), Status::NotFound);
    CHECK(read_all(fs, "/greeting text.txt", buf, sizeof buf, &len) && len == 9 && !memcmp(buf, "Jello fat", 9));
    CHECK_STATUS(fs.rename("/Greeting Text.txt", "/docs/greet.txt"), Status::Ok);
    CHECK(read_all(fs, "/docs/greet.txt", buf, sizeof buf, &len) && len == 9);
    CHECK_STATUS(fs.rename("/docs/greet.txt", "/docs/GREET.txt"), Status::Ok);        // only the case changes
    list(fs, "/docs", l, sizeof l); CHECK(strstr(l, "GREET.txt") && !strstr(l, "greet.txt"));
    CHECK_STATUS(fs.rename("/docs/greet.txt", "/docs/sub dir/file number 1.dat"), Status::AlreadyExists);
    CHECK_STATUS(fs.rename("/docs", "/docs/sub dir/inner"), Status::InvalidArgument);
    CHECK_STATUS(fs.rename("/docs/sub dir", "/moved"), Status::Ok);
    CHECK_STATUS(fs.stat("/docs/sub dir", &e), Status::NotFound);
    CHECK(read_all(fs, "/moved/file number 7.dat", buf, sizeof buf, &len) && len == 107);
    CHECK_STATUS(fs.rename("/nothing", "/x"), Status::NotFound);
    CHECK_STATUS(fs.rename("/moved", "/nodir/x"), Status::NotFound);
    for (int i = 0; i < 60; ++i) {
      char path[64]; snprintf(path, sizeof path, "/moved/file number %d.dat", i);
      CHECK_STATUS(fs.remove(path), Status::Ok);
    }
    CHECK_STATUS(fs.remove("/moved"), Status::Ok);

    // A remount sees everything (the changes are on the device), and both copies of the FAT agree.
    f.reset();
    fsp.reset();
    {
      const uint32_t fat_bytes = im.fat_sectors * 512;
      CHECK(!memcmp(disk.data + im.reserved * 512, disk.data + im.reserved * 512 + fat_bytes, fat_bytes));
      UniquePointer<IFileSystem> again;
      CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &again), Status::Ok);
      if (again) {
        CHECK(read_all(*again, "/Mixed Case.TXT", buf, sizeof buf, &len) && len == strlen("Mixed Case.TXT"));
        CHECK(read_all(*again, "/docs/greet.txt", buf, sizeof buf, &len) && len == 9 && !memcmp(buf, "Jello fat", 9));
        CHECK_STATUS(again->stat("/moved", &e), Status::NotFound);
        list(*again, "/docs", l, sizeof l); CHECK(!strcmp(l, "GREET.txt"));
        // Clean up what this test made and the free space is what it was (nothing leaked).
        CHECK_STATUS(again->remove("/docs/GREET.txt"), Status::Ok);
        CHECK_STATUS(again->remove("/docs"), Status::Ok);
        for (const char* nm : names) { char path[64]; snprintf(path, sizeof path, "/%s", nm); CHECK_STATUS(again->remove(path), Status::Ok); }
        CHECK_STATUS(again->remove("/big.bin"), Status::Ok);
        CHECK_STATUS(again->remove("/Quarterly Report 2026.txt"), Status::Ok);
        CHECK_STATUS(again->remove("/hello.txt"), Status::NotFound);
        CHECK(again->info().free_bytes > free_at_start - 3 * 4096);   // (the three files the image started with, and what they take)
        // A full disk: the write fails and the clusters it took come back.
        const uint64_t before = again->info().free_bytes;
        const uint64_t too_big = before + 4096;
        uint8_t* huge = static_cast<uint8_t*>(calloc(1, too_big));
        UniquePointer<IFile> w;
        CHECK_STATUS(again->open_file("/huge.bin", OpenMode::CreateTruncate, &w), Status::Ok);
        CHECK_STATUS(w->write(0, ConstByteView(huge, too_big), &n), Status::NoSpace);
        CHECK(w->size() == 0 && again->info().free_bytes == before);
        w.reset();
        free(huge);
        CHECK_STATUS(again->remove("/huge.bin"), Status::Ok);
        CHECK(again->info().free_bytes == before);
        CHECK_STATUS(again->flush(), Status::Ok);
      }
    }
    CHECK(a.live == 0);
  }
  CHECK(a.live == 0);
}

// Time stamps on a RAM filesystem and on FAT (12, 16, 32), also with a local time that differs from UTC.
static void test_times() {
  {
    TestAllocator a;
    RamFileSystem fs(a);
    filetimes::check_stamps(fs, "ram");
  }
  const FatImage::Kind kinds[3] = {FatImage::F12, FatImage::F16, FatImage::F32};
  for (const FatImage::Kind kind : kinds) {
    for (int zone = 0; zone < 2; ++zone) {
      TestAllocator a;
      FatImage im(kind);
      MemDisk disk(im.img, im.total * 512ull, 512, true);
      UniquePointer<IFileSystem> fsp;
      CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
      if (!fsp) continue;
      set_local_offset_seconds(zone ? 5 * 3600 + 1800 : 0);   // (local time five and a half hours ahead of UTC)
      filetimes::check_stamps(*fsp, zone ? "fat zone" : "fat");
      if (zone) {  // the entry of /e/h holds the local time of its last change: 2023-11-15 04:50:00 (UTC 23:20:00 plus 5:30)
        UniquePointer<IFile> f;
        CHECK_STATUS(fsp->flush(), Status::Ok);
        const uint8_t name[11] = {'H', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
        bool found = false;
        for (uint64_t at = 0; at + 32 <= im.total * 512ull && !found; at += 32) {
          if (memcmp(disk.data + at, name, 11) != 0) continue;
          found = true;
          const uint32_t time = disk.data[at + 22] | (disk.data[at + 23] << 8), date = disk.data[at + 24] | (disk.data[at + 25] << 8);
          CHECK(date == (((2023 - 1980) << 9) | (11 << 5) | 15));
          CHECK((time >> 11) == 4 && ((time >> 5) & 63) == 50 && (time & 31) == 0);
        }
        (void)found;
      }
      set_local_offset_seconds(0);
    }
  }
}

// set_metadata: the read-only flag (a read-only file cannot be opened for writing) and the times, on RAM and on FAT.
static void check_metadata(IFileSystem& fs, const char* label) {
  UniquePointer<IFile> f;
  uint64_t n = 0;
  CHECK_STATUS(fs.open_file("/meta.txt", OpenMode::CreateTruncate, &f), Status::Ok);
  CHECK_STATUS(f->write(0, bytes_of("data"), &n), Status::Ok);
  f.reset();
  MetadataChange change;
  change.set_read_only = true;
  change.read_only = true;
  change.set_modified = true;
  change.modified = 1700000000;      // 2023-11-14 22:13:20 UTC (an even second: FAT keeps two-second steps)
  change.set_created = true;
  change.created = 1600000000;
  CHECK_STATUS(fs.set_metadata("/meta.txt", change), Status::Ok);
  DirectoryEntry e;
  CHECK_STATUS(fs.stat("/meta.txt", &e), Status::Ok);
  CHECK(e.read_only);
  if (e.modified != 1700000000 || e.created != 1600000000) printf("  (%s: modified %llu created %llu)\n", label, (unsigned long long)e.modified, (unsigned long long)e.created);
  CHECK(e.modified == 1700000000 && e.created == 1600000000);
  CHECK_STATUS(fs.open_file("/meta.txt", OpenMode::ReadWrite, &f), Status::ReadOnly);
  CHECK_STATUS(fs.open_file("/meta.txt", OpenMode::Read, &f), Status::Ok);
  f.reset();
  MetadataChange clear;
  clear.set_read_only = true;
  CHECK_STATUS(fs.set_metadata("/meta.txt", clear), Status::Ok);
  CHECK_STATUS(fs.stat("/meta.txt", &e), Status::Ok);
  CHECK(!e.read_only && e.modified == 1700000000);      // (the times were not asked for)
  CHECK_STATUS(fs.open_file("/meta.txt", OpenMode::ReadWrite, &f), Status::Ok);
  f.reset();
  CHECK_STATUS(fs.set_metadata("/nosuchfile", change), Status::NotFound);
}

static void test_links() {
  TestAllocator a;
  {
    RamFileSystem fs(a);
    CHECK_STATUS(fs.create_directory("/dir"), Status::Ok);
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/dir/original.txt", OpenMode::CreateTruncate, &f), Status::Ok);
    uint64_t n = 0;
    CHECK(f->write(0, bytes_of("hello"), &n) == Status::Ok && n == 5);
    f.reset();

    // a hard link shares the data, size and read-only flag; a write through either name is seen through the other
    CHECK_STATUS(fs.create_hard_link("/dir/original.txt", "/dir/also.txt"), Status::Ok);
    CHECK_STATUS(fs.create_hard_link("/dir/original.txt", "/dir/also.txt"), Status::AlreadyExists);
    CHECK_STATUS(fs.create_hard_link("/nosuch.txt", "/dir/x.txt"), Status::NotFound);
    CHECK_STATUS(fs.create_hard_link("/dir", "/dir/to_dir.txt"), Status::IsADirectory);
    uint8_t buffer[32];
    uint64_t length = 0;
    CHECK(read_all(fs, "/dir/also.txt", buffer, sizeof(buffer), &length) && length == 5 && !memcmp(buffer, "hello", 5));
    CHECK_STATUS(fs.open_file("/dir/also.txt", OpenMode::ReadWrite, &f), Status::Ok);
    CHECK(f->write(0, bytes_of("HELLO!!"), &n) == Status::Ok && n == 7);
    f.reset();
    CHECK(read_all(fs, "/dir/original.txt", buffer, sizeof(buffer), &length) && length == 7 && !memcmp(buffer, "HELLO!!", 7));
    DirectoryEntry e1, e2;
    CHECK_STATUS(fs.stat("/dir/original.txt", &e1), Status::Ok);
    CHECK_STATUS(fs.stat("/dir/also.txt", &e2), Status::Ok);
    CHECK(e1.size == 7 && e2.size == 7 && !e1.is_symlink && !e2.is_symlink);
    CHECK(e1.file_id != 0 && e1.file_id == e2.file_id && e1.link_count == 2 && e2.link_count == 2);      // both names are one file with two names
    MetadataChange ro;
    ro.set_read_only = true;
    ro.read_only = true;
    CHECK_STATUS(fs.set_metadata("/dir/also.txt", ro), Status::Ok);      // the flag is shared too
    CHECK_STATUS(fs.open_file("/dir/original.txt", OpenMode::ReadWrite, &f), Status::ReadOnly);
    // removing one name keeps the data alive through the other
    CHECK_STATUS(fs.remove("/dir/original.txt"), Status::Ok);
    CHECK(read_all(fs, "/dir/also.txt", buffer, sizeof(buffer), &length) && length == 7 && !memcmp(buffer, "HELLO!!", 7));
    CHECK_STATUS(fs.stat("/dir/also.txt", &e2), Status::Ok);
    CHECK(e2.file_id == e1.file_id && e2.link_count == 1);      // the name that is left is the same file, now with one name
    CHECK_STATUS(fs.remove("/dir/also.txt"), Status::Ok);

    // a symbolic link: relative (resolved against its own directory) and absolute (resolved from the root)
    CHECK_STATUS(fs.open_file("/target.txt", OpenMode::CreateTruncate, &f), Status::Ok);
    CHECK(f->write(0, bytes_of("world"), &n) == Status::Ok);
    f.reset();
    CHECK_STATUS(fs.create_symbolic_link("/dir/rel.txt", "../target.txt", false), Status::Ok);
    CHECK_STATUS(fs.create_symbolic_link("/dir/abs.txt", "/target.txt", false), Status::Ok);
    CHECK(read_all(fs, "/dir/rel.txt", buffer, sizeof(buffer), &length) && length == 5 && !memcmp(buffer, "world", 5));
    CHECK(read_all(fs, "/dir/abs.txt", buffer, sizeof(buffer), &length) && length == 5 && !memcmp(buffer, "world", 5));
    CHECK_STATUS(fs.stat("/dir/rel.txt", &e1), Status::Ok);
    CHECK(!e1.is_symlink && e1.type == NodeType::File && e1.size == 5);      // stat() follows it, like open_file(): the target's own information
    UniquePointer<IDirectory> listed;
    CHECK_STATUS(fs.open_directory("/dir", &listed), Status::Ok);
    int rel_seen = 0;
    DirectoryEntry entry;
    while (listed->next(&entry) == Status::Ok) if (entry.name.view() == StringView("rel.txt")) { rel_seen = entry.is_symlink ? 1 : 2; }
    CHECK(rel_seen == 1);      // a directory listing shows the link itself, not what it points to
    listed.reset();
    String target(a);
    bool target_is_directory = true;
    CHECK_STATUS(fs.read_symbolic_link("/dir/rel.txt", &target, &target_is_directory), Status::Ok);
    CHECK(target.view() == StringView("../target.txt") && !target_is_directory);
    CHECK_STATUS(fs.read_symbolic_link("/target.txt", &target, &target_is_directory), Status::InvalidArgument);      // not itself a link
    char listing[128];
    list(fs, "/dir", listing, sizeof(listing));
    CHECK(!strcmp(listing, "rel.txt,abs.txt"));      // the link itself is listed, not followed

    // writing through a symbolic link reaches the target; removing the link leaves the target alone
    CHECK_STATUS(fs.open_file("/dir/rel.txt", OpenMode::ReadWrite, &f), Status::Ok);
    CHECK(f->write(0, bytes_of("WORLD"), &n) == Status::Ok);
    f.reset();
    CHECK(read_all(fs, "/target.txt", buffer, sizeof(buffer), &length) && length == 5 && !memcmp(buffer, "WORLD", 5));
    CHECK_STATUS(fs.remove("/dir/rel.txt"), Status::Ok);
    CHECK(read_all(fs, "/target.txt", buffer, sizeof(buffer), &length) && length == 5);

    // a symbolic link to a symbolic link, and a loop
    CHECK_STATUS(fs.create_symbolic_link("/dir/chain.txt", "abs.txt", false), Status::Ok);
    CHECK(read_all(fs, "/dir/chain.txt", buffer, sizeof(buffer), &length) && length == 5 && !memcmp(buffer, "WORLD", 5));
    CHECK_STATUS(fs.create_symbolic_link("/loop_a", "/loop_b", false), Status::Ok);
    CHECK_STATUS(fs.create_symbolic_link("/loop_b", "/loop_a", false), Status::Ok);
    UniquePointer<IFile> looped;
    CHECK_STATUS(fs.open_file("/loop_a", OpenMode::Read, &looped), Status::TooManyLinks);
    CHECK_STATUS(fs.create_symbolic_link("/dir/dangling.txt", "/nowhere.txt", false), Status::Ok);
    CHECK_STATUS(fs.open_file("/dir/dangling.txt", OpenMode::Read, &looped), Status::NotFound);

    // a directory symlink can be traversed into
    CHECK_STATUS(fs.create_symbolic_link("/dirlink", "/dir", true), Status::Ok);
    CHECK_STATUS(fs.open_file("/dirlink/chain.txt", OpenMode::Read, &f), Status::Ok);
    f.reset();
    CHECK_STATUS(fs.stat("/dirlink", &e1), Status::Ok);
    CHECK(!e1.is_symlink && e1.type == NodeType::Directory);      // follows through to the directory it names
    String dirlink_target(a);
    bool dirlink_is_directory = false;
    CHECK_STATUS(fs.read_symbolic_link("/dirlink", &dirlink_target, &dirlink_is_directory), Status::Ok);
    CHECK(dirlink_target.view() == StringView("/dir") && dirlink_is_directory);
  }
  CHECK(a.live == 0);
}

// Freed clusters are discarded after a flush, never one in use again (the disk poisons what it is told to discard). With 2048-byte device
// blocks a 512-byte cluster shares its block with others, so only blocks wholly freed may go.
static void test_fat_discard(FatImage::Kind kind, uint32_t block, const char* label) {
  TestAllocator a;
  {
    FatImage im(kind);
    MemDisk disk(im.img, im.total * 512ull, block, true);
    disk.dc.enabled = true;
    std::vector<discard_test::Model> files;
    {
      UniquePointer<IFileSystem> fsp;
      CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
      if (!fsp) return;
      CHECK(discard_test::run(*fsp, 1234 + block + static_cast<uint32_t>(kind), &files, kind == FatImage::F12 ? 40 : 96));
      CHECK(discard_test::send_without_flush(*fsp, disk.dc));
      CHECK(discard_test::trim_and_check(*fsp, files, disk.dc));
    }
    CHECK(disk.dc.calls > 0 && disk.dc.blocks > 0 && disk.dc.refused == 0);
    UniquePointer<IFileSystem> again;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &again), Status::Ok);
    if (again) CHECK(discard_test::check_all(*again, files, "after a remount"));
    printf("  %s: %llu discards, %llu blocks\n", label, (unsigned long long)disk.dc.calls, (unsigned long long)disk.dc.blocks);
  }
  CHECK(a.live == 0);
  // A disk without discard is left alone.
  FatImage im(FatImage::F16);
  MemDisk plain(im.img, im.total * 512ull, 512, true);
  UniquePointer<IFileSystem> fsp;
  CHECK_STATUS(FatFileSystem::mount(a, plain, 0, &fsp), Status::Ok);
  std::vector<discard_test::Model> files;
  if (fsp) CHECK(discard_test::run(*fsp, 99, &files));
  uint64_t trimmed = 1;
  if (fsp) CHECK(fsp->trim("/", &trimmed) == Status::Unsupported && trimmed == 0);
  CHECK(plain.dc.calls == 0 && plain.dc.refused == 0);
}

// New clusters are zeroed by the device when it can (write_zeroes) - and still zeroed, by writing, when it refuses. The free space is
// poisoned first (a trim on the poisoning disk), so a new directory that was not zeroed would list garbage.
static void test_fat_write_zeroes(bool refuse, uint32_t block) {
  TestAllocator a;
  {
    FatImage im(FatImage::F16);
    MemDisk disk(im.img, im.total * 512ull, block, true);
    disk.dc.enabled = true;
    disk.dc.zeroes = true;
    disk.dc.refuse_zeroes = refuse;
    UniquePointer<IFileSystem> fsp;
    CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
    if (!fsp) return;
    uint64_t trimmed = 0;
    CHECK(fsp->trim("/", &trimmed) == Status::Ok && trimmed > 0);   // every free cluster is poison now
    for (int i = 0; i < 12; ++i) {
      char name[16];
      snprintf(name, sizeof name, "/dir%02d", i);
      CHECK_STATUS(fsp->create_directory(name), Status::Ok);
      UniquePointer<IDirectory> dir;
      CHECK_STATUS(fsp->open_directory(name, &dir), Status::Ok);
      DirectoryEntry e;
      int listed = 0;
      while (dir && dir->next(&e) == Status::Ok) ++listed;
      CHECK(listed == 0);   // (no garbage entries from the poison)
    }
    std::vector<discard_test::Model> files;
    CHECK(discard_test::run(*fsp, 555 + block, &files));
    CHECK(refuse || block > 512 ? disk.dc.zero_calls == 0 : disk.dc.zero_calls > 0);   // (512-byte clusters: whole blocks only on a 512-byte device)
    printf("  FAT16 write zeroes%s on %u-byte blocks: %llu calls, %llu blocks\n", refuse ? " (refused)" : "", block, (unsigned long long)disk.dc.zero_calls,
           (unsigned long long)disk.dc.zeroed_blocks);
  }
  CHECK(a.live == 0);
}

static void test_set_metadata() {
  TestAllocator a;
  {
    RamFileSystem ram(a);
    check_metadata(ram, "ram");
  }
  CHECK(a.live == 0);
  FatImage im(FatImage::F32);
  MemDisk disk(im.img, im.total * 512ull, 512, true);
  UniquePointer<IFileSystem> fsp;
  CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
  if (fsp) check_metadata(*fsp, "fat32");
}

// Node attributes (reparse points, object identifiers): kept per file (every hard link sees them), kept through a rename, gone with the node, refused when too
// long, found again by object identifier.
static void test_node_attributes() {
  TestAllocator a;
  {
    RamFileSystem fs(a);
    CHECK(fs.info().node_attributes && !fs.reparse_points_used());
    CHECK_STATUS(fs.create_directory("/d"), Status::Ok);
    UniquePointer<IFile> f;
    CHECK_STATUS(fs.open_file("/d/f", OpenMode::CreateOrOpen, &f), Status::Ok);
    f = UniquePointer<IFile>();
    ByteBuffer got(a);
    CHECK_STATUS(fs.get_node_attribute("/d/f", NodeAttribute::ReparsePoint, &got), Status::Ok);
    CHECK(got.size() == 0);
    CHECK_STATUS(fs.get_node_attribute("/d/missing", NodeAttribute::ReparsePoint, &got), Status::NotFound);
    const uint8_t tag[] = {0xEF, 0xBE, 0, 0, 0, 0, 0, 0, 1, 2, 3};
    CHECK_STATUS(fs.set_node_attribute("/d/f", NodeAttribute::ReparsePoint, ConstByteView(tag, sizeof tag)), Status::Ok);
    CHECK(fs.reparse_points_used());
    DirectoryEntry e;
    CHECK_STATUS(fs.stat("/d/f", &e), Status::Ok);
    CHECK(e.reparse_tag == 0xBEEF);
    CHECK_STATUS(fs.create_hard_link("/d/f", "/d/g"), Status::Ok);
    CHECK_STATUS(fs.get_node_attribute("/d/g", NodeAttribute::ReparsePoint, &got), Status::Ok);
    CHECK(got.view().equals(ConstByteView(tag, sizeof tag)));
    CHECK_STATUS(fs.rename("/d/g", "/h"), Status::Ok);
    CHECK_STATUS(fs.stat("/h", &e), Status::Ok);
    CHECK(e.reparse_tag == 0xBEEF);
    // An object identifier on the directory, found by its first 16 bytes; the listing shows the file's tag.
    uint8_t id[kObjectIdSize] = {};
    for (uint32_t i = 0; i < kObjectIdSize; ++i) id[i] = uint8_t(i + 1);
    CHECK_STATUS(fs.set_node_attribute("/d", NodeAttribute::ObjectId, ConstByteView(id, sizeof id)), Status::Ok);
    String found(a);
    CHECK_STATUS(fs.find_object_id("/", ConstByteView(id, 16), &found), Status::Ok);
    CHECK(found.view().equals("/d"));
    uint8_t other[16] = {9};
    CHECK_STATUS(fs.find_object_id("/", ConstByteView(other, 16), &found), Status::NotFound);
    UniquePointer<IDirectory> dir;
    CHECK_STATUS(fs.open_directory("/d", &dir), Status::Ok);
    bool listed = false;
    while (dir->next(&e) == Status::Ok) if (e.name.view().equals("f")) listed = e.reparse_tag == 0xBEEF;
    CHECK(listed);
    dir = UniquePointer<IDirectory>();
    // Too long, taken away, gone with the node.
    uint8_t big[kObjectIdSize + 1] = {};
    CHECK_STATUS(fs.set_node_attribute("/d", NodeAttribute::ObjectId, ConstByteView(big, sizeof big)), Status::InvalidArgument);
    CHECK_STATUS(fs.set_node_attribute("/h", NodeAttribute::ReparsePoint, ConstByteView()), Status::Ok);
    CHECK_STATUS(fs.stat("/d/f", &e), Status::Ok);
    CHECK(e.reparse_tag == 0);
    CHECK_STATUS(fs.set_node_attribute("/d/f", NodeAttribute::ObjectId, ConstByteView(other, 16)), Status::Ok);
    CHECK_STATUS(fs.remove("/d/f"), Status::Ok);
    CHECK_STATUS(fs.remove("/h"), Status::Ok);
    CHECK_STATUS(fs.find_object_id("/", ConstByteView(other, 16), &found), Status::NotFound);
  }
  CHECK(a.live == 0);
}

// --- Windows attributes (hidden, system, archive) kept by the volumes

static void test_windows_attributes() {
  TestAllocator a;
  {
    RamFileSystem ram(a);
    windows_attributes_check::check(ram, "ram", true);
    windows_attributes_check::check_kept(ram);
  }
  CHECK(a.live == 0);
  const FatImage::Kind kinds[] = {FatImage::F12, FatImage::F16, FatImage::F32};
  const char* labels[] = {"FAT12", "FAT16", "FAT32"};
  for (int k = 0; k < 3; ++k) {
    FatImage im(kinds[k]);
    im.file(im.root, "OLD     TXT", nullptr, reinterpret_cast<const uint8_t*>("x"), 1);
    MemDisk disk(im.img, im.total * 512ull, 512, true);
    {
      UniquePointer<IFileSystem> fsp;
      CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
      if (!fsp) continue;
      // A file the image was made with: its attribute byte is what is reported.
      bool known = false;
      const uint32_t old = windows_attributes_check::attributes_of(*fsp, "/OLD.TXT", &known);
      CHECK(known && (old & ~windows_attribute::kStorable) == 0);
      CHECK(windows_attributes_check::attributes_of(*fsp, "/", &known) == 0 && known);
      windows_attributes_check::check(*fsp, labels[k], true);
      CHECK_STATUS(fsp->flush(), Status::Ok);
    }
    {
      UniquePointer<IFileSystem> fsp;      // mounted again: kept on the medium
      CHECK_STATUS(FatFileSystem::mount(a, disk, 0, &fsp), Status::Ok);
      if (fsp) windows_attributes_check::check_kept(*fsp);
    }
    MemDisk read_only(disk.data, disk.blocks * 512ull, 512, false);
    {
      UniquePointer<IFileSystem> fsp;
      CHECK_STATUS(FatFileSystem::mount(a, read_only, 0, &fsp), Status::Ok);
      if (!fsp) continue;
      CHECK(fsp->info().read_only && fsp->info().windows_attributes == windows_attribute::kStorable);
      windows_attributes_check::check_kept(*fsp);      // (reported from a read-only volume too)
      CHECK_STATUS(windows_attributes_check::set_attributes(*fsp, "/wad", 0), Status::ReadOnly);
    }
  }
  CHECK(a.live == 0);
}

// --- change watches

struct Seen {
  ChangeAction action;
  std::string path;
  bool directory;
};

struct Recorder final : IChangeListener {
  std::vector<Seen> seen;
  void file_changed(ChangeAction action, StringView path, bool is_directory) override {
    seen.push_back(Seen{action, std::string(path.data(), path.size()), is_directory});
  }
  bool has(ChangeAction action, const char* path, bool directory = false) const {
    for (const Seen& s : seen)
      if (s.action == action && s.path == path && s.directory == directory) return true;
    return false;
  }
  void dump(const char* label) const {
    printf("  %s saw %zu:\n", label, seen.size());
    for (const Seen& s : seen) printf("    %d %s%s\n", int(s.action), s.path.c_str(), s.directory ? " (dir)" : "");
  }
};

static void test_watch_list() {
  TestAllocator a;
  {
    ChangeWatchList list(a);
    CHECK(list.empty());
    Recorder top, sub, root, deep, other;
    uint64_t top_id = 0, sub_id = 0, root_id = 0, deep_id = 0, other_id = 0;
    CHECK_STATUS(list.add("/Desktop", false, top, &top_id), Status::Ok);
    CHECK_STATUS(list.add("/Desktop/", true, sub, &sub_id), Status::Ok);
    CHECK_STATUS(list.add("/", true, root, &root_id), Status::Ok);
    CHECK_STATUS(list.add("//Desktop/./a", false, deep, &deep_id), Status::Ok);
    CHECK_STATUS(list.add("/Elsewhere", true, other, &other_id), Status::Ok);
    CHECK(!list.empty() && top_id && sub_id && top_id != sub_id);
    list.notify(ChangeAction::Added, "/Desktop/x.txt", false);
    list.notify(ChangeAction::Modified, "/Desktop/a/b.txt", false);
    list.notify(ChangeAction::Removed, "/Desktop", true);            // the folder itself: not one of its entries
    list.notify(ChangeAction::Added, "/desktop/A/c", true);          // (ASCII letters without regard to case)
    list.notify(ChangeAction::Added, "/DesktopX/y", false);          // (a longer name is not below it)
    CHECK(top.seen.size() == 1 && top.has(ChangeAction::Added, "/Desktop/x.txt"));
    CHECK(sub.seen.size() == 3 && sub.has(ChangeAction::Modified, "/Desktop/a/b.txt") && sub.has(ChangeAction::Added, "/desktop/A/c", true));
    CHECK(root.seen.size() == 5);
    CHECK(deep.seen.size() == 2 && deep.has(ChangeAction::Modified, "/Desktop/a/b.txt") && deep.has(ChangeAction::Added, "/desktop/A/c", true));
    CHECK(other.seen.empty());
    // Renames: both names seen (old then new), only the old (Removed), only the new (Added).
    for (Recorder* r : {&top, &sub, &root, &deep}) r->seen.clear();
    list.notify_rename("/Desktop/x.txt", "/Desktop/y.txt", false);
    CHECK(top.seen.size() == 2 && top.seen[0].action == ChangeAction::RenamedOldName && top.seen[0].path == "/Desktop/x.txt" &&
          top.seen[1].action == ChangeAction::RenamedNewName && top.seen[1].path == "/Desktop/y.txt");
    top.seen.clear();
    sub.seen.clear();
    list.notify_rename("/Desktop/y.txt", "/Desktop/a/y.txt", false);
    CHECK(top.seen.size() == 1 && top.has(ChangeAction::Removed, "/Desktop/y.txt"));
    CHECK(deep.seen.size() == 1 && deep.has(ChangeAction::Added, "/Desktop/a/y.txt"));
    CHECK(sub.seen.size() == 2 && sub.seen[0].action == ChangeAction::RenamedOldName && sub.seen[1].action == ChangeAction::RenamedNewName);
    CHECK(other.seen.empty());
    list.notify_rename("/Desktop/a/d", "/Elsewhere/d", true);
    CHECK(other.has(ChangeAction::Added, "/Elsewhere/d", true) && sub.has(ChangeAction::Removed, "/Desktop/a/d", true));
    // Removed watches hear nothing more; an unknown id is ignored.
    list.remove(top_id);
    list.remove(top_id);
    list.remove(12345);
    top.seen.clear();
    list.notify(ChangeAction::Added, "/Desktop/z", false);
    CHECK(top.seen.empty() && sub.has(ChangeAction::Added, "/Desktop/z"));
    list.remove(sub_id);
    list.remove(root_id);
    list.remove(deep_id);
    list.remove(other_id);
    CHECK(list.empty());
    // At most kMaxWatches.
    std::vector<uint64_t> ids;
    Recorder many;
    for (uint32_t i = 0; i < ChangeWatchList::kMaxWatches; ++i) {
      uint64_t id = 0;
      CHECK_STATUS(list.add("/m", false, many, &id), Status::Ok);
      ids.push_back(id);
    }
    uint64_t refused = 99;
    CHECK_STATUS(list.add("/m", false, many, &refused), Status::NoSpace);
    CHECK(refused == 0);
    list.notify(ChangeAction::Added, "/m/one", false);
    CHECK(many.seen.size() == ChangeWatchList::kMaxWatches);
    for (uint64_t id : ids) list.remove(id);
    CHECK(list.empty());
    // No memory: refused cleanly.
    a.fail = true;
    uint64_t id = 7;
    CHECK_STATUS(list.add("/a/long/enough/path/to/need/memory", false, many, &id), Status::OutOfMemory);
    a.fail = false;
    CHECK(id == 0 && list.empty());
    String spelled(a);
    CHECK(watch_path("//a/./b//", &spelled) && spelled.view().equals("/a/b"));
    CHECK(watch_path("/./", &spelled) && spelled.view().equals("/"));
  }
  CHECK(a.live == 0);
}

// Several threads: one adds and removes watches while others report changes. A listener is never called after remove() returned (it is
// marked dead right after and counts any later call), and a watch there all along sees every change.
struct CountingListener final : IChangeListener {
  std::atomic<uint64_t> calls{0};
  std::atomic<bool> removed{false};
  std::atomic<uint64_t> late{0};
  void file_changed(ChangeAction, StringView path, bool) override {
    if (removed.load()) late.fetch_add(1);
    calls.fetch_add(1);
    if (path.empty()) late.fetch_add(1000);
  }
};

static void test_watch_threads() {
  TestAllocator a;
  {
    ChangeWatchList list(a);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> reported{0};
    CountingListener steady;
    uint64_t steady_id = 0;
    CHECK_STATUS(list.add("/w", true, steady, &steady_id), Status::Ok);
    std::vector<std::thread> notifiers;
    for (int t = 0; t < 3; ++t)
      notifiers.emplace_back([&, t] {
        char path[64];
        uint32_t i = 0;
        while (!stop.load()) {
          snprintf(path, sizeof path, "/w/t%d/f%u", t, i++ % 50);
          if (i % 7 == 0) list.notify_rename(path, "/w/renamed", false);
          else list.notify(ChangeAction::Modified, path, false);
          reported.fetch_add(i % 7 == 0 ? 2 : 1);
        }
      });
    uint64_t late = 0, transient_calls = 0;
    for (int round = 0; round < 400; ++round) {
      CountingListener transient[4];
      uint64_t ids[4] = {};
      for (int k = 0; k < 4; ++k) CHECK_STATUS(list.add(k % 2 ? "/w" : "/w/t1", k >= 2, transient[k], &ids[k]), Status::Ok);
      std::this_thread::yield();
      for (int k = 0; k < 4; ++k) {
        list.remove(ids[k]);
        transient[k].removed.store(true);      // (after remove() returned: any call from now on is a late one)
      }
      for (CountingListener& c : transient) {
        late += c.late.load();
        transient_calls += c.calls.load();
      }
    }
    stop.store(true);
    for (std::thread& t : notifiers) t.join();
    list.remove(steady_id);
    CHECK(late == 0);
    CHECK(steady.calls.load() == reported.load());      // (every change below /w, a rename counted twice: old and new names)
    CHECK(list.empty());
    printf("  watch threads: %llu changes, %llu seen by passing watches\n", (unsigned long long)reported.load(), (unsigned long long)transient_calls);
  }
  CHECK(a.live == 0);
}

// The RAM file system reports what changes through it.
static void test_ram_watch() {
  TestAllocator a;
  {
    RamFileSystem fs(a);
    CHECK(fs.info().watches);
    CHECK_STATUS(fs.create_directory("/d"), Status::Ok);
    Recorder r, all;
    uint64_t id = 0, all_id = 0;
    CHECK_STATUS(fs.add_watch("/d", false, r, &id), Status::Ok);
    CHECK_STATUS(fs.add_watch("/", true, all, &all_id), Status::Ok);
    UniquePointer<IFile> f;
    uint64_t n = 0;
    CHECK_STATUS(fs.open_file("/d/./f.txt", OpenMode::CreateOrOpen, &f), Status::Ok);
    CHECK(r.has(ChangeAction::Added, "/d/f.txt"));
    r.seen.clear();
    CHECK_STATUS(f->write(0, bytes_of("abc"), &n), Status::Ok);
    CHECK(r.seen.size() == 1 && r.has(ChangeAction::Modified, "/d/f.txt"));
    CHECK_STATUS(f->resize(10), Status::Ok);
    CHECK_STATUS(f->resize(10), Status::Ok);      // (no change: no report)
    CHECK(r.seen.size() == 2);
    f.reset();
    r.seen.clear();
    CHECK_STATUS(fs.open_file("/d/f.txt", OpenMode::CreateTruncate, &f), Status::Ok);
    f.reset();
    CHECK(r.seen.size() == 1 && r.has(ChangeAction::Modified, "/d/f.txt"));
    CHECK_STATUS(fs.open_file("/d/f.txt", OpenMode::Read, &f), Status::Ok);
    f.reset();
    CHECK(r.seen.size() == 1);      // (reading changes nothing)
    CHECK_STATUS(fs.create_directory("/d/sub"), Status::Ok);
    CHECK(r.has(ChangeAction::Added, "/d/sub", true));
    CHECK_STATUS(fs.create_directory("/d/sub/deeper"), Status::Ok);
    CHECK(!r.has(ChangeAction::Added, "/d/sub/deeper", true) && all.has(ChangeAction::Added, "/d/sub/deeper", true));
    MetadataChange change;
    change.set_windows_attributes = true;
    change.windows_attributes = windows_attribute::kHidden;
    CHECK_STATUS(fs.set_metadata("/d/sub", change), Status::Ok);
    CHECK(r.has(ChangeAction::Modified, "/d/sub", true));
    r.seen.clear();
    CHECK_STATUS(fs.rename("/d/f.txt", "/d/g.txt"), Status::Ok);
    CHECK(r.seen.size() == 2 && r.seen[0].action == ChangeAction::RenamedOldName && r.seen[1].path == "/d/g.txt");
    CHECK_STATUS(fs.rename("/d/g.txt", "/g.txt"), Status::Ok);
    CHECK(r.seen.size() == 3 && r.has(ChangeAction::Removed, "/d/g.txt"));
    CHECK_STATUS(fs.create_hard_link("/g.txt", "/d/link"), Status::Ok);
    CHECK_STATUS(fs.create_symbolic_link("/d/sym", "/d/sub", true), Status::Ok);
    CHECK(r.has(ChangeAction::Added, "/d/link") && r.has(ChangeAction::Added, "/d/sym", true));
    CHECK_STATUS(fs.set_node_attribute("/d/link", NodeAttribute::ObjectId, bytes_of("0123456789abcdef")), Status::Ok);
    CHECK(r.has(ChangeAction::Modified, "/d/link"));
    CHECK_STATUS(fs.remove("/d/sub/deeper"), Status::Ok);
    CHECK_STATUS(fs.remove("/d/sub"), Status::Ok);
    CHECK(r.has(ChangeAction::Removed, "/d/sub", true) && all.has(ChangeAction::Removed, "/d/sub/deeper", true));
    // Failed changes report nothing.
    const size_t before = r.seen.size();
    CHECK_STATUS(fs.create_directory("/d/link"), Status::AlreadyExists);
    CHECK_STATUS(fs.remove("/d/missing"), Status::NotFound);
    CHECK(r.seen.size() == before);
    fs.remove_watch(id);
    CHECK_STATUS(fs.create_directory("/d/after"), Status::Ok);
    CHECK(r.seen.size() == before && all.has(ChangeAction::Added, "/d/after", true));
    fs.remove_watch(all_id);
  }
  CHECK(a.live == 0);
}

// A RAM volume for a mount table.
struct RamVolume final : IVolume {
  explicit RamVolume(allocators::IAllocator& a) : fs(a) {}
  IFileSystem& file_system() override { return fs; }
  RamFileSystem fs;
};

// The mount table reports every change made through it, with its own paths (a volume's under its folder).
static void test_mount_table_watch() {
  TestAllocator a;
  {
    MountTable table(a);
    SharedPointer<RamVolume> root_volume = SharedPointer<RamVolume>::make(a, a);
    SharedPointer<RamVolume> stick = SharedPointer<RamVolume>::make(a, a);
    CHECK(table.mount("System", SharedPointer<IVolume>(root_volume), 1));
    CHECK(table.mount("USB", SharedPointer<IVolume>(stick), 2));
    CHECK(table.set_root("System"));
    CHECK(table.info().watches && table.info_at("/USB/x").watches);
    CHECK(table.info_at("/USB").windows_attributes == windows_attribute::kStorable);
    CHECK_STATUS(table.create_directory("/Desktop"), Status::Ok);
    Recorder desk, usb, everything;
    uint64_t desk_id = 0, usb_id = 0, all_id = 0;
    CHECK_STATUS(table.add_watch("/Desktop", false, desk, &desk_id), Status::Ok);
    CHECK_STATUS(table.add_watch("/usb", true, usb, &usb_id), Status::Ok);
    CHECK_STATUS(table.add_watch("/", true, everything, &all_id), Status::Ok);
    // Files: made (Added), written and resized through the handle (Modified), emptied by CreateTruncate (Modified).
    UniquePointer<IFile> f;
    uint64_t n = 0;
    CHECK_STATUS(table.open_file("/Desktop/a.txt", OpenMode::CreateTruncate, &f), Status::Ok);
    CHECK(desk.seen.size() == 1 && desk.has(ChangeAction::Added, "/Desktop/a.txt"));
    CHECK_STATUS(f->write(0, bytes_of("hello"), &n), Status::Ok);
    CHECK_STATUS(f->resize(2), Status::Ok);
    CHECK(desk.seen.size() == 3 && desk.seen[1].action == ChangeAction::Modified && desk.seen[2].action == ChangeAction::Modified);
    f.reset();
    CHECK_STATUS(table.open_file("/Desktop/a.txt", OpenMode::CreateTruncate, &f), Status::Ok);
    f.reset();
    CHECK(desk.seen.size() == 4 && desk.seen[3].action == ChangeAction::Modified);
    CHECK_STATUS(table.open_file("/Desktop/a.txt", OpenMode::CreateOrOpen, &f), Status::Ok);
    f.reset();
    CHECK_STATUS(table.open_file("/Desktop/a.txt", OpenMode::Read, &f), Status::Ok);
    f.reset();
    CHECK(desk.seen.size() == 4);      // (opened, not changed)
    // A volume's paths are the table's: under its folder.
    CHECK_STATUS(table.open_file("/USB/doc.txt", OpenMode::CreateOrOpen, &f), Status::Ok);
    CHECK_STATUS(f->write(0, bytes_of("x"), &n), Status::Ok);
    f.reset();
    CHECK(usb.has(ChangeAction::Added, "/USB/doc.txt") && usb.has(ChangeAction::Modified, "/USB/doc.txt") && usb.seen.size() == 2);
    CHECK(desk.seen.size() == 4);
    CHECK_STATUS(table.create_directory("/USB/folder"), Status::Ok);
    CHECK(usb.has(ChangeAction::Added, "/USB/folder", true));
    // Metadata, node attributes, special nodes.
    MetadataChange change;
    change.set_windows_attributes = true;
    change.windows_attributes = windows_attribute::kHidden;
    CHECK_STATUS(table.set_metadata("/Desktop/a.txt", change), Status::Ok);
    CHECK(desk.has(ChangeAction::Modified, "/Desktop/a.txt") && desk.seen.size() == 5);
    DirectoryEntry e;
    CHECK_STATUS(table.stat("/Desktop/a.txt", &e), Status::Ok);
    CHECK(e.windows_attributes_known && e.windows_attributes == windows_attribute::kHidden);
    CHECK_STATUS(table.set_metadata("/USB/folder", change), Status::Ok);
    CHECK(usb.has(ChangeAction::Modified, "/USB/folder", true));
    CHECK_STATUS(table.set_node_attribute("/Desktop/a.txt", NodeAttribute::ObjectId, bytes_of("0123456789abcdef")), Status::Ok);
    CHECK(desk.seen.size() == 6 && desk.seen[5].action == ChangeAction::Modified);
    const Status special = table.create_special("/Desktop/pipe", SpecialNode::Fifo);
    if (special == Status::Ok) CHECK(desk.has(ChangeAction::Added, "/Desktop/pipe"));
    else CHECK(!desk.has(ChangeAction::Added, "/Desktop/pipe"));      // (the RAM file system makes none: nothing to report)
    // Renames within a folder, out of it, and removal.
    desk.seen.clear();
    CHECK_STATUS(table.rename("/Desktop/a.txt", "/Desktop/b.txt"), Status::Ok);
    CHECK(desk.seen.size() == 2 && desk.seen[0].action == ChangeAction::RenamedOldName && desk.seen[0].path == "/Desktop/a.txt" &&
          desk.seen[1].action == ChangeAction::RenamedNewName && desk.seen[1].path == "/Desktop/b.txt");
    CHECK_STATUS(table.rename("/Desktop/b.txt", "/b.txt"), Status::Ok);
    CHECK(desk.seen.size() == 3 && desk.has(ChangeAction::Removed, "/Desktop/b.txt"));
    CHECK(everything.has(ChangeAction::RenamedNewName, "/b.txt"));
    CHECK_STATUS(table.rename("/USB/folder", "/USB/renamed"), Status::Ok);
    CHECK(usb.has(ChangeAction::RenamedOldName, "/USB/folder", true) && usb.has(ChangeAction::RenamedNewName, "/USB/renamed", true));
    CHECK_STATUS(table.remove("/USB/renamed"), Status::Ok);
    CHECK(usb.has(ChangeAction::Removed, "/USB/renamed", true));
    CHECK_STATUS(table.remove("/USB/doc.txt"), Status::Ok);
    CHECK(usb.has(ChangeAction::Removed, "/USB/doc.txt", false));
    // Refused changes report nothing; a write through a file opened before the watch is reported under the name it was opened by.
    const size_t before = desk.seen.size();
    CHECK_STATUS(table.create_directory("/Desktop"), Status::AlreadyExists);
    CHECK_STATUS(table.remove("/Desktop/none"), Status::NotFound);
    CHECK(desk.seen.size() == before);
    CHECK_STATUS(table.open_file("/Desktop/early.txt", OpenMode::CreateOrOpen, &f), Status::Ok);
    table.remove_watch(desk_id);
    Recorder late;
    uint64_t late_id = 0;
    CHECK_STATUS(table.add_watch("/DESKTOP", false, late, &late_id), Status::Ok);
    CHECK_STATUS(f->write(0, bytes_of("late"), &n), Status::Ok);
    f.reset();
    CHECK(late.seen.size() == 1 && late.has(ChangeAction::Modified, "/Desktop/early.txt"));
    CHECK(desk.seen.size() == before + 1);      // (removed: the write was not seen; the Added of early.txt was)
    table.remove_watch(late_id);
    table.remove_watch(usb_id);
    table.remove_watch(all_id);
  }
  CHECK(a.live == 0);
}

int main() {
  test_times();
  test_paths();
  test_ram();
  test_node_attributes();
  test_layout();
  test_fat(FatImage::F12, 512, "FAT12");
  test_fat(FatImage::F16, 512, "FAT16");
  test_fat(FatImage::F32, 512, "FAT32");
  test_fat(FatImage::F12, 2048, "FAT12/2048");
  test_fat(FatImage::F16, 2048, "FAT16/2048");
  test_fat(FatImage::F32, 2048, "FAT32/2048");
  test_fat_write(FatImage::F12, 512, "FAT12 write");
  test_fat_write(FatImage::F16, 512, "FAT16 write");
  test_fat_write(FatImage::F32, 512, "FAT32 write");
  test_fat_write(FatImage::F12, 2048, "FAT12/2048 write");
  test_fat_write(FatImage::F16, 2048, "FAT16/2048 write");
  test_fat_write(FatImage::F32, 2048, "FAT32/2048 write");
  test_fat_bad();
  test_links();
  test_set_metadata();
  test_windows_attributes();
  test_watch_list();
  test_watch_threads();
  test_ram_watch();
  test_mount_table_watch();
  test_fat_offset();
  test_fat_discard(FatImage::F12, 512, "FAT12 discard");
  test_fat_discard(FatImage::F16, 512, "FAT16 discard");
  test_fat_discard(FatImage::F32, 512, "FAT32 discard");
  test_fat_discard(FatImage::F16, 2048, "FAT16/2048 discard");
  test_fat_write_zeroes(false, 512);
  test_fat_write_zeroes(true, 512);
  test_fat_write_zeroes(false, 2048);   // (512-byte clusters on 2048-byte blocks: not whole blocks, written)
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("filesystem tests passed\n");
  return 0;
}
