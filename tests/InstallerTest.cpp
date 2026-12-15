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

// Host tests for the system installer's engine (src/Install): the partition layout, the GPT it writes (read back by the OS's own partition
// scanner), the FAT32 formatter (mounted by the OS's FAT driver, and checked by dosfstools' fsck.fat when it is installed), a whole
// installation from a RAM filesystem onto a disk image, what a cancel and a failure leave behind, and the firmware's load options and device
// paths (with truncated and bit-flipped input).
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "FileSystem/Fat/FatFileSystem.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Hardware/StorageDevice/Partition/PartitionScanner.hpp"
#include "Install/DiskInstaller.hpp"
#include "Install/DiskLayout.hpp"
#include "Install/EfiBootOption.hpp"
#include "Install/Fat32Format.hpp"
#include "ObjectContainer/List.hpp"

using namespace install;
using namespace filesystem;
using hardware::Guid;

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { free(p); }
};

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

// A sparse file as a disk: large disks cost only what is written to them.
struct FileDisk final : hardware::IStorageDevice {
  FileDisk(uint64_t bytes, uint32_t block) : block_size(block), blocks(bytes / block) {
    const char* dir = getenv("TMPDIR");
    snprintf(path, sizeof path, "%s/installer-test-XXXXXX", dir && *dir ? dir : "/tmp");
    fd = mkstemp(path);
    if (fd >= 0 && ftruncate(fd, off_t(bytes)) != 0) { close(fd); fd = -1; }
  }
  ~FileDisk() { if (fd >= 0) close(fd); unlink(path); }
  const char* name() const override { return "file disk"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  hardware::StorageInfo info() const override { hardware::StorageInfo i; i.block_count = blocks; i.block_size = block_size; i.write_zeroes = zeroes; return i; }
  hardware::StorageStatistics statistics() const override { return {}; }
  bool in_range(uint64_t lba, uint64_t bytes) const { return bytes % block_size == 0 && lba <= blocks && bytes / block_size <= blocks - lba; }
  bool read(uint64_t lba, ByteView b) override {
    return in_range(lba, b.size()) && pread(fd, b.data(), b.size(), off_t(lba * block_size)) == ssize_t(b.size());
  }
  bool write(uint64_t lba, ConstByteView b) override {
    if (!in_range(lba, b.size())) return false;
    if (fail_writes_after >= 0 && writes++ >= fail_writes_after) return false;
    return pwrite(fd, b.data(), b.size(), off_t(lba * block_size)) == ssize_t(b.size());
  }
  bool write_zeroes(uint64_t lba, uint64_t count) override {
    if (!zeroes || lba > blocks || count > blocks - lba) return false;
    return fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, off_t(lba * block_size), off_t(count * block_size)) == 0;
  }
  bool flush() override { return true; }
  uint32_t block_size;
  uint64_t blocks;
  bool zeroes = false;
  int fail_writes_after = -1, writes = 0;
  int fd = -1;
  char path[256];
};

static Guid guid_of(uint8_t seed) {
  uint8_t r[16];
  for (int i = 0; i < 16; ++i) r[i] = uint8_t(seed * 17 + i * 31);
  return random_guid(r);
}

static bool put(IFileSystem& fs, const char* path, const char* text, uint64_t repeat = 1) {
  UniquePointer<IFile> f;
  if (fs.open_file(path, OpenMode::CreateTruncate, &f) != Status::Ok) return false;
  const uint64_t n = strlen(text);
  for (uint64_t i = 0; i < repeat; ++i) {
    uint64_t wrote = 0;
    if (f->write(i * n, ConstByteView(reinterpret_cast<const uint8_t*>(text), n), &wrote) != Status::Ok || wrote != n) return false;
  }
  return f->flush() == Status::Ok;
}

static bool read_back(IFileSystem& fs, const char* path, const char* text, uint64_t repeat = 1) {
  UniquePointer<IFile> f;
  if (fs.open_file(path, OpenMode::Read, &f) != Status::Ok) return false;
  const uint64_t n = strlen(text);
  if (f->size() != n * repeat) return false;
  char* buffer = static_cast<char*>(malloc(n * repeat + 1));
  uint64_t got = 0;
  const bool ok = f->read(0, ByteView(reinterpret_cast<uint8_t*>(buffer), n * repeat), &got) == Status::Ok && got == n * repeat;
  bool same = ok;
  for (uint64_t i = 0; same && i < repeat; ++i) same = memcmp(buffer + i * n, text, n) == 0;
  free(buffer);
  return same;
}

static bool exists(IFileSystem& fs, const char* path) {
  DirectoryEntry e;
  return fs.stat(path, &e) == Status::Ok;
}

// dosfstools' check of a volume in the image, without repairing anything; true when it is not installed.
static bool fsck_clean(FileDisk& disk, uint64_t first_block, uint64_t blocks) {
  const char* fsck = access("/usr/sbin/fsck.fat", X_OK) == 0 ? "/usr/sbin/fsck.fat" : access("/sbin/fsck.fat", X_OK) == 0 ? "/sbin/fsck.fat" : nullptr;
  if (!fsck) return true;
  char part[300];
  snprintf(part, sizeof part, "%s.part", disk.path);
  // (dd with conv=sparse: the volume's holes stay holes)
  char copy[900];
  snprintf(copy, sizeof copy, "dd if=%s of=%s bs=%u skip=%llu count=%llu conv=sparse status=none", disk.path, part, disk.block_size,
           (unsigned long long)first_block, (unsigned long long)blocks);
  const bool ok = system(copy) == 0;
  char command[700];
  snprintf(command, sizeof command, "%s -n -v %s > %s.log 2>&1", fsck, part, part);
  const int status = system(command);
  if (status != 0) {
    char show[700];
    snprintf(show, sizeof show, "cat %s.log", part);
    if (system(show) != 0) {}
  }
  unlink(part);
  char log[320];
  snprintf(log, sizeof log, "%s.log", part);
  unlink(log);
  return ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void test_layout() {
  InstallLayout l;
  CHECK(plan_install_layout(512, (1ull << 30) / 512, &l) == LayoutStatus::TooSmall);
  CHECK(plan_install_layout(500, 1ull << 30, &l) == LayoutStatus::BadBlockSize);
  CHECK(plan_install_layout(512, 0, &l) == LayoutStatus::TooSmall);
  CHECK(plan_install_layout(512, UINT64_MAX, &l) == LayoutStatus::TooSmall);   // (bytes overflow: refused, not wrapped)

  CHECK(plan_install_layout(512, (8ull << 30) / 512, &l) == LayoutStatus::Ok);
  CHECK(l.esp_first == 2048 && l.esp_blocks == (512ull << 20) / 512);
  CHECK(l.root_first == l.esp_first + l.esp_blocks && l.root_first % 2048 == 0);
  CHECK(l.root_blocks % 2048 == 0);
  // (the end: the last 1 MiB is not a whole aligned piece because of the backup table)
  CHECK(l.root_first + l.root_blocks <= l.block_count - 33);
  CHECK(l.unused_blocks < 2048);

  CHECK(plan_install_layout(4096, (8ull << 30) / 4096, &l) == LayoutStatus::Ok);
  CHECK(l.esp_first == 256 && l.esp_blocks == (512ull << 20) / 4096 && l.root_first % 256 == 0);
  CHECK(l.root_first + l.root_blocks <= l.block_count - 5);

  // A 4 TiB disk of 512-byte sectors: the primary partition stops at what FAT32 addresses, the rest is left.
  CHECK(plan_install_layout(512, (4ull << 40) / 512, &l) == LayoutStatus::Ok);
  CHECK(l.root_blocks <= 0xFFFFFFFFull && l.root_blocks > (1ull << 40) / 512);
  CHECK(l.unused_blocks > (1ull << 40) / 512);
  CHECK(fat32_max_blocks(512) == 0xFFFFFFFFull);
  CHECK(fat32_max_blocks(4096) == 0x0FFFFFF4ull * 8);
}

static void test_guid() {
  uint8_t r[16];
  memset(r, 0xFF, sizeof r);
  const Guid g = random_guid(r);
  CHECK(g.bytes[7] == 0x4F && g.bytes[8] == 0xBF);
  memset(r, 0, sizeof r);
  const Guid z = random_guid(r);
  CHECK(z.bytes[7] == 0x40 && z.bytes[8] == 0x80 && !z.is_zero());
}

static void test_gpt(uint32_t block) {
  TestAllocator a;
  FileDisk disk(3ull << 30, block);
  CHECK(disk.fd >= 0);
  InstallLayout l;
  CHECK(plan_install_layout(block, disk.blocks, &l) == LayoutStatus::Ok);
  const Guid disk_guid = guid_of(1), esp = guid_of(2), root = guid_of(3);
  const GptPartition parts[] = {
      {kEfiSystemPartitionType, esp, l.esp_first, l.esp_first + l.esp_blocks - 1, 0, "EFI system partition"},
      {kBasicDataPartitionType, root, l.root_first, l.root_first + l.root_blocks - 1, 0, "TheoryCraftOS"},
  };
  CHECK(write_gpt(a, disk, disk_guid, ArrayView<const GptPartition>(parts)));

  List<hardware::PartitionInfo> found(a);
  hardware::PartitionScheme scheme = hardware::PartitionScheme::None;
  CHECK(hardware::scan_partitions(disk, a, &found, &scheme));
  CHECK(scheme == hardware::PartitionScheme::Gpt);
  CHECK(found.count() == 2);
  if (found.count() == 2) {
    CHECK(found[0].index == 1 && found[0].first_block == l.esp_first && found[0].block_count == l.esp_blocks);
    CHECK(found[0].type_guid == kEfiSystemPartitionType && found[0].unique_guid == esp);
    CHECK(found[0].name.equals("EFI system partition"));
    CHECK(found[1].index == 2 && found[1].first_block == l.root_first && found[1].block_count == l.root_blocks);
    CHECK(found[1].type_guid == kBasicDataPartitionType && found[1].unique_guid == root);
    CHECK(found[1].name.equals("TheoryCraftOS"));
    CHECK(strcmp(hardware::partition_type_name(found[0]), "EFI System") == 0);
  }

  // The primary header damaged: the scanner falls back to the backup at the end, which must be as good.
  uint8_t* sector = static_cast<uint8_t*>(calloc(1, block));
  CHECK(disk.read(1, ByteView(sector, block)));
  sector[30] ^= 0x01;
  CHECK(disk.write(1, ConstByteView(sector, block)));
  found.clear();
  CHECK(hardware::scan_partitions(disk, a, &found, &scheme));
  CHECK(scheme == hardware::PartitionScheme::Gpt && found.count() == 2);
  free(sector);

  // Refused: overlapping partitions, one outside the usable blocks, a name too long.
  const GptPartition overlap[] = {
      {kEfiSystemPartitionType, esp, 2048 / (block / 512), 9999, 0, "a"},
      {kBasicDataPartitionType, root, 9000, 20000, 0, "b"},
  };
  CHECK(!write_gpt(a, disk, disk_guid, ArrayView<const GptPartition>(overlap)));
  const GptPartition outside[] = {{kBasicDataPartitionType, root, 1, 20000, 0, "c"}};
  CHECK(!write_gpt(a, disk, disk_guid, ArrayView<const GptPartition>(outside)));
  const GptPartition past_end[] = {{kBasicDataPartitionType, root, 4096, disk.blocks - 1, 0, "d"}};
  CHECK(!write_gpt(a, disk, disk_guid, ArrayView<const GptPartition>(past_end)));
  const GptPartition long_name[] = {{kBasicDataPartitionType, root, 4096, 8191, 0, "a name that is far longer than thirty-six characters"}};
  CHECK(!write_gpt(a, disk, disk_guid, ArrayView<const GptPartition>(long_name)));

  // Erasing the tables: the disk shows no partitions afterwards.
  CHECK(erase_partition_tables(a, disk));
  found.clear();
  CHECK(hardware::scan_partitions(disk, a, &found, &scheme));
  CHECK(found.count() == 0);
}

static void test_format(uint32_t block, uint64_t bytes, bool device_zeroes) {
  TestAllocator a;
  FileDisk disk(bytes + (2ull << 20), block);
  disk.zeroes = device_zeroes;
  const uint64_t first = (1ull << 20) / block, count = bytes / block;
  // Old contents where the structures go: the format must not leave any of it to be read as entries.
  uint8_t* junk = static_cast<uint8_t*>(malloc(1 << 20));
  memset(junk, 0xA5, 1 << 20);
  CHECK(pwrite(disk.fd, junk, 1 << 20, off_t(first * block)) == (1 << 20));
  free(junk);
  Fat32Geometry g;
  CHECK(plan_fat32(block, count, &g) == FormatStatus::Ok);
  CHECK(g.cluster_count >= 65525);
  CHECK((g.reserved_sectors + 2ull * g.fat_sectors) % g.sectors_per_cluster == 0);       // (clusters aligned)
  CHECK(uint64_t{g.fat_sectors} * block / 4 >= g.cluster_count + 2ull);
  CHECK(format_fat32(a, disk, first, count, "My Volume", 0x12345678) == FormatStatus::Ok);
  UniquePointer<IFileSystem> fs;
  CHECK(FatFileSystem::mount(a, disk, first, &fs) == Status::Ok);
  if (!fs) return;
  const FileSystemInfo info = fs->info();
  CHECK(info.type_name.equals("FAT32"));
  CHECK(info.label.equals("MY VOLUME"));
  CHECK(info.total_bytes == uint64_t{g.cluster_count} * g.sectors_per_cluster * block);
  if (g.cluster_count <= 262144) CHECK(info.free_bytes == info.total_bytes - uint64_t{g.sectors_per_cluster} * block);   // (larger ones are not counted)
  // An empty root (the label entry is not a file).
  UniquePointer<IDirectory> root;
  CHECK(fs->open_directory("/", &root) == Status::Ok);
  uint32_t listed = 0;
  DirectoryEntry e;
  while (root && root->next(&e) == Status::Ok) listed += !e.name.equals(".") && !e.name.equals("..");
  CHECK(listed == 0);
  root.reset();
  CHECK(fs->create_directory("/Folder") == Status::Ok);
  CHECK(put(*fs, "/Folder/A long file name.txt", "hello, volume ", 5000));
  CHECK(read_back(*fs, "/Folder/A long file name.txt", "hello, volume ", 5000));
  CHECK(fs->flush() == Status::Ok);
  fs.reset();
  CHECK(fsck_clean(disk, first, count));
  // Mounted again: everything is still there.
  CHECK(FatFileSystem::mount(a, disk, first, &fs) == Status::Ok);
  if (fs) CHECK(read_back(*fs, "/Folder/A long file name.txt", "hello, volume ", 5000));
}

static void test_format_limits() {
  TestAllocator a;
  Fat32Geometry g;
  CHECK(plan_fat32(512, (16ull << 20) / 512, &g) == FormatStatus::TooSmall);          // 16 MiB: too few clusters even of one sector
  CHECK(plan_fat32(512, (40ull << 20) / 512, &g) == FormatStatus::Ok && g.sectors_per_cluster == 1);
  CHECK(plan_fat32(512, (512ull << 20) / 512, &g) == FormatStatus::Ok && g.sectors_per_cluster == 8);
  CHECK(plan_fat32(512, (20ull << 30) / 512, &g) == FormatStatus::Ok && g.sectors_per_cluster == 32);
  CHECK(plan_fat32(512, 0xFFFFFFFFull, &g) == FormatStatus::Ok && g.sectors_per_cluster == 64 && g.cluster_count <= 0x0FFFFFF4u);
  CHECK(plan_fat32(512, 0x100000000ull, &g) == FormatStatus::TooLarge);
  CHECK(plan_fat32(4096, (512ull << 20) / 4096, &g) == FormatStatus::Ok && g.sectors_per_cluster == 1);
  CHECK(plan_fat32(1000, 100000, &g) == FormatStatus::BadBlockSize);
  FileDisk disk(64ull << 20, 512);
  CHECK(format_fat32(a, disk, 1, disk.blocks, "X", 1) == FormatStatus::OutOfRange);
  CHECK(format_fat32(a, disk, disk.blocks + 5, 100000, "X", 1) == FormatStatus::OutOfRange);
  disk.fail_writes_after = 0;
  CHECK(format_fat32(a, disk, 0, disk.blocks, "X", 1) == FormatStatus::IoError);
  // Labels: lower case and characters a short name cannot hold.
  disk.fail_writes_after = -1;
  CHECK(format_fat32(a, disk, 0, disk.blocks, "a.b*c", 1) == FormatStatus::Ok);
  UniquePointer<IFileSystem> fs;
  CHECK(FatFileSystem::mount(a, disk, 0, &fs) == Status::Ok);
  if (fs) CHECK(fs->info().label.equals("A_B_C"));
}

// Observer: records stages, cancels on request, adds a file at the end.
struct Observer final : IInstallObserver {
  Stage last = Stage::Measuring;
  uint32_t stages = 0, files = 0;
  uint64_t done = 0, total = 0;
  bool cancel_at_partition = false, cancel_now = false, finished = false;
  void stage(Stage s) override { last = s; ++stages; if (cancel_at_partition && s == Stage::Partitioning) cancel_now = true; }
  void file(StringView) override { ++files; }
  void bytes(uint64_t d, uint64_t t) override { done = d; total = t; }
  bool cancelled() override { return cancel_now; }
  bool finish(IFileSystem& esp, IFileSystem& root) override {
    finished = true;
    return root.create_directory("/Desktop") == Status::Ok && put(root, "/Desktop/readme.txt", "installed");
  }
};

// A filesystem whose files claim to be huge, or fail to open: what measure() and a failing source do.
struct FakeFs final : IFileSystem {
  uint64_t size = 0;
  bool fail_open = false;
  FileSystemInfo info() const override { return {}; }
  Status open_file(StringView, OpenMode, UniquePointer<IFile>*) override { return Status::IoError; }
  Status open_directory(StringView, UniquePointer<IDirectory>*) override { return Status::NotADirectory; }
  Status stat(StringView path, DirectoryEntry* e) override {
    *e = DirectoryEntry();
    e->type = NodeType::File;
    e->size = size;
    return Status::Ok;
  }
  Status create_directory(StringView) override { return Status::ReadOnly; }
  Status remove(StringView) override { return Status::ReadOnly; }
  Status rename(StringView, StringView) override { return Status::ReadOnly; }
  Status flush() override { return Status::Ok; }
};

static void test_install(uint32_t block) {
  TestAllocator a;
  RamFileSystem esp_src(a), sys_src(a);
  CHECK(esp_src.create_directory("/EFI") == Status::Ok && esp_src.create_directory("/EFI/BOOT") == Status::Ok);
  CHECK(put(esp_src, "/EFI/BOOT/BOOTX64.EFI", "MZ kernel image ", 70000));
  CHECK(esp_src.create_directory("/firmware") == Status::Ok && put(esp_src, "/firmware/microcode.bin", "ucode"));
  CHECK(sys_src.create_directory("/Windows") == Status::Ok && sys_src.create_directory("/Windows/Windows") == Status::Ok);
  CHECK(sys_src.create_directory("/Windows/Windows/System32") == Status::Ok);
  CHECK(put(sys_src, "/Windows/Windows/System32/ntdll.dll", "ntdll ", 30000));
  CHECK(put(sys_src, "/Windows/Windows/System32/kernel32.dll", "kernel32 "));
  CHECK(sys_src.create_directory("/Windows/Windows/System32/config") == Status::Ok);
  CHECK(put(sys_src, "/Windows/Windows/System32/config/Registry.tcos", "user settings"));
  CHECK(sys_src.create_directory("/Windows/Windows/System32/empty") == Status::Ok);
  MetadataChange hidden;
  hidden.set_windows_attributes = true;
  hidden.windows_attributes = windows_attribute::kStorable & 0x2;   // FILE_ATTRIBUTE_HIDDEN
  hidden.set_modified = true;
  hidden.modified = 1700000000;
  CHECK(sys_src.set_metadata("/Windows/Windows/System32/kernel32.dll", hidden) == Status::Ok);

  const CopyItem items[] = {
      {&esp_src, "/", TargetVolume::Esp, "/", false},
      {&sys_src, "/Windows/Windows/System32", TargetVolume::Root, "/Windows/Windows/System32", false},
      {&sys_src, "/Linux/lib/firmware", TargetVolume::Root, "/Linux/lib/firmware", true},     // (missing, optional)
  };
  const StringView skip[] = {"/windows/windows/system32/CONFIG"};
  InstallPlan plan;
  plan.disk_guid = guid_of(10);
  plan.esp_guid = guid_of(11);
  plan.root_guid = guid_of(12);
  plan.esp_serial = 0xAAAA0001;
  plan.root_serial = 0xBBBB0002;
  plan.items = ArrayView<const CopyItem>(items);
  plan.skip = ArrayView<const StringView>(skip);

  FileDisk disk(3ull << 30, block);
  disk.zeroes = block == 4096;
  // An old partition table on the disk, to be replaced.
  const GptPartition old[] = {{kBasicDataPartitionType, guid_of(99), 4096 / (block / 512), 100000, 0, "old"}};
  CHECK(write_gpt(a, disk, guid_of(98), ArrayView<const GptPartition>(old)));

  // Cancelled before partitioning: the old table is still there.
  {
    Observer o;
    o.cancel_now = true;
    InstallResult r(a);
    DiskInstaller installer(a, disk);
    CHECK(installer.run(plan, &o, &r) == InstallStatus::Cancelled);
    List<hardware::PartitionInfo> found(a);
    hardware::PartitionScheme scheme;
    CHECK(hardware::scan_partitions(disk, a, &found, &scheme) && found.count() == 1 && found[0].name.equals("old"));
  }
  // Cancelled once partitioning began: the disk shows nothing (not a half-made system).
  {
    Observer o;
    o.cancel_at_partition = true;
    InstallResult r(a);
    DiskInstaller installer(a, disk);
    CHECK(installer.run(plan, &o, &r) == InstallStatus::Cancelled);
    List<hardware::PartitionInfo> found(a);
    hardware::PartitionScheme scheme;
    CHECK(hardware::scan_partitions(disk, a, &found, &scheme) && found.count() == 0);
  }
  // The real thing.
  Observer o;
  InstallResult r(a);
  DiskInstaller installer(a, disk);
  CHECK(installer.run(plan, &o, &r) == InstallStatus::Ok);
  CHECK(o.last == Stage::Done && o.finished);
  CHECK(r.files == 4);                           // BOOTX64.EFI, microcode, ntdll, kernel32 (not the registry)
  CHECK(o.total == 16ull * 70000 + 5 + 6ull * 30000 + 9);
  CHECK(o.done == o.total);

  List<hardware::PartitionInfo> found(a);
  hardware::PartitionScheme scheme;
  CHECK(hardware::scan_partitions(disk, a, &found, &scheme) && scheme == hardware::PartitionScheme::Gpt && found.count() == 2);
  if (found.count() != 2) return;
  CHECK(found[0].unique_guid == plan.esp_guid && found[1].unique_guid == plan.root_guid);
  UniquePointer<IFileSystem> esp, root;
  CHECK(FatFileSystem::mount(a, disk, found[0].first_block, &esp) == Status::Ok);
  CHECK(FatFileSystem::mount(a, disk, found[1].first_block, &root) == Status::Ok);
  if (!esp || !root) return;
  CHECK(esp->info().label.equals("EFI") && root->info().label.equals("TCOS"));
  CHECK(read_back(*esp, "/EFI/BOOT/BOOTX64.EFI", "MZ kernel image ", 70000));
  CHECK(read_back(*esp, "/firmware/microcode.bin", "ucode"));
  DirectoryEntry efi;
  CHECK(esp->stat("/EFI", &efi) == Status::Ok && efi.type == NodeType::Directory);   // (what makes the system see it as the boot volume)
  CHECK(read_back(*root, "/Windows/Windows/System32/ntdll.dll", "ntdll ", 30000));
  CHECK(read_back(*root, "/Windows/Windows/System32/kernel32.dll", "kernel32 "));
  DirectoryEntry k32;
  CHECK(root->stat("/Windows/Windows/System32/kernel32.dll", &k32) == Status::Ok);
  CHECK(k32.windows_attributes_known && (k32.windows_attributes & 0x2) && k32.modified == 1700000000);
  CHECK(exists(*root, "/Windows/Windows/System32/empty"));
  CHECK(!exists(*root, "/Windows/Windows/System32/config"));
  CHECK(!exists(*root, "/Linux"));
  CHECK(read_back(*root, "/Desktop/readme.txt", "installed"));
  esp.reset();
  root.reset();
  CHECK(fsck_clean(disk, found[0].first_block, found[0].block_count));
  CHECK(fsck_clean(disk, found[1].first_block, found[1].block_count));

  // Files that do not fit: refused before anything is written (the installed system is still there).
  {
    FakeFs huge;
    huge.size = 8ull << 30;
    const CopyItem big[] = {{&huge, "/big.bin", TargetVolume::Root, "/big.bin", false}};
    InstallPlan p = plan;
    p.items = ArrayView<const CopyItem>(big);
    InstallResult rr(a);
    DiskInstaller i2(a, disk);
    CHECK(i2.run(p, nullptr, &rr) == InstallStatus::DiskTooSmall);
    CHECK(rr.needed_bytes >= huge.size && rr.room_bytes < huge.size);
    List<hardware::PartitionInfo> still(a);
    CHECK(hardware::scan_partitions(disk, a, &still, &scheme) && still.count() == 2);
  }
  // A source that cannot be read: the installation fails, and the disk is left without partitions.
  {
    FakeFs broken;
    broken.size = 100;
    const CopyItem bad[] = {{&broken, "/x.bin", TargetVolume::Root, "/x.bin", false}};
    InstallPlan p = plan;
    p.items = ArrayView<const CopyItem>(bad);
    InstallResult rr(a);
    DiskInstaller i2(a, disk);
    CHECK(i2.run(p, nullptr, &rr) == InstallStatus::SourceFailed);
    CHECK(rr.path.equals("/x.bin"));
    List<hardware::PartitionInfo> none(a);
    CHECK(hardware::scan_partitions(disk, a, &none, &scheme) && none.count() == 0);
  }
  // A required source that is missing.
  {
    const CopyItem missing[] = {{&sys_src, "/nothing", TargetVolume::Root, "/nothing", false}};
    InstallPlan p = plan;
    p.items = ArrayView<const CopyItem>(missing);
    InstallResult rr(a);
    DiskInstaller i2(a, disk);
    CHECK(i2.run(p, nullptr, &rr) == InstallStatus::SourceMissing);
  }
  // A disk that fails while the tables are written.
  {
    FileDisk bad_disk(3ull << 30, block);
    bad_disk.fail_writes_after = 3;
    InstallResult rr(a);
    DiskInstaller i2(a, bad_disk);
    CHECK(i2.run(plan, nullptr, &rr) == InstallStatus::DiskFailed);
  }
  // Too small a disk.
  {
    FileDisk small(1ull << 30, block);
    InstallResult rr(a);
    DiskInstaller i2(a, small);
    CHECK(i2.run(plan, nullptr, &rr) == InstallStatus::DiskTooSmall);
  }
}

static void test_volume_bytes() {
  CHECK(DiskInstaller::volume_bytes(0, 4096) == 0);
  CHECK(DiskInstaller::volume_bytes(1, 4096) == 4096);
  CHECK(DiskInstaller::volume_bytes(4096, 4096) == 4096);
  CHECK(DiskInstaller::volume_bytes(4097, 4096) == 8192);
}

static void test_boot_option() {
  TestAllocator a;
  HardDriveNode hd;
  hd.partition_number = 1;
  hd.start_block = 2048;
  hd.block_count = 1048576;
  hd.partition_guid = guid_of(5);
  ByteBuffer option(a);
  CHECK(build_load_option("TheoryCraftOS", hd, "\\EFI\\BOOT\\BOOTX64.EFI", &option));
  // Attributes, path length, the description in UCS-2, HD (42), File (4 + 2 * 22), End (4).
  CHECK(option.size() == 4 + 2 + 2 * 14 + 42 + 4 + 2 * 22 + 4);
  const ConstByteView v = option.view();
  CHECK(v[0] == 1 && v[1] == 0 && v[2] == 0 && v[3] == 0);
  CHECK((v[4] | v[5] << 8) == 42 + 48 + 4);
  CHECK(v[6] == 'T' && v[7] == 0);
  const uint64_t path = 6 + 2 * 14;
  CHECK(v[path] == 4 && v[path + 1] == 1 && v[path + 2] == 42);
  CHECK(v[path + 40] == 2 && v[path + 41] == 2);
  CHECK(v[option.size() - 4] == 0x7F && v[option.size() - 3] == 0xFF);

  LoadOptionInfo info;
  CHECK(parse_load_option(v, &info));
  CHECK(info.attributes == kLoadOptionActive && info.description.equals("TheoryCraftOS") && info.has_partition);
  CHECK(info.partition.partition_guid == hd.partition_guid && info.partition.start_block == 2048 && info.partition.block_count == 1048576);
  CHECK(info.partition.partition_number == 1);

  // The device path alone, as the firmware hands it to the kernel (here with a PCI node in front, as a real one has).
  ByteBuffer device_path(a);
  const uint8_t pci[6] = {0x01, 0x01, 0x06, 0x00, 0x00, 0x1F};
  CHECK(device_path.append(ConstByteView(pci)));
  CHECK(device_path.append(v.subview(path)));
  HardDriveNode got;
  CHECK(find_hard_drive_node(device_path.view(), &got) && got.partition_guid == hd.partition_guid);

  // Truncated anywhere: refused, never read past the end.
  for (uint64_t n = 0; n < option.size(); ++n) {
    LoadOptionInfo t;
    const bool ok = parse_load_option(v.first(n), &t);
    CHECK(!ok || !t.has_partition || n >= path + 42);
  }
  for (uint64_t n = 0; n < device_path.size(); ++n) {
    HardDriveNode t;
    const bool ok = find_hard_drive_node(device_path.view().first(n), &t);
    CHECK(!ok || (n >= 6 + 42 && t.partition_guid == hd.partition_guid));   // (found only once the whole HD node is there)
  }
  // Every bit flipped in turn: no crash (ASan watches), and a flipped type or length never yields a partition from outside the data.
  ByteBuffer flipped(a);
  for (uint64_t bit = 0; bit < option.size() * 8; ++bit) {
    flipped.clear();
    CHECK(flipped.append(v));
    flipped.writable_view()[bit / 8] ^= uint8_t(1u << (bit % 8));
    LoadOptionInfo t;
    (void)parse_load_option(flipped.view(), &t);
  }
  for (uint64_t bit = 0; bit < device_path.size() * 8; ++bit) {
    flipped.clear();
    CHECK(flipped.append(device_path.view()));
    flipped.writable_view()[bit / 8] ^= uint8_t(1u << (bit % 8));
    HardDriveNode t;
    (void)find_hard_drive_node(flipped.view(), &t);
  }
  // An MBR Hard Drive node is not a GPT partition.
  ByteBuffer mbr(a);
  CHECK(mbr.append(device_path.view()));
  mbr.writable_view()[6 + 40] = 1;
  mbr.writable_view()[6 + 41] = 1;
  CHECK(!find_hard_drive_node(mbr.view(), &got));

  // BootOrder.
  ByteBuffer order(a);
  const uint8_t old_order[] = {0x01, 0x00, 0x05, 0x00, 0x02, 0x00};
  CHECK(boot_order_with_first(ConstByteView(old_order), 5, &order));
  CHECK(order.size() == 6 && order.view()[0] == 5 && order.view()[2] == 1 && order.view()[4] == 2);
  CHECK(boot_order_with_first(ConstByteView(), 7, &order) && order.size() == 2 && order.view()[0] == 7);
  CHECK(boot_order_with_first(ConstByteView(old_order).first(3), 0x1234, &order) && order.size() == 2 && order.view()[0] == 0x34 && order.view()[1] == 0x12);
  uint16_t name[9];
  boot_variable_name(0x00AF, name);
  CHECK(name[0] == 'B' && name[4] == '0' && name[5] == '0' && name[6] == 'A' && name[7] == 'F' && name[8] == 0);
  CHECK(default_boot_program().equals("\\EFI\\BOOT\\BOOTX64.EFI"));
}

int main() {
  test_layout();
  test_guid();
  test_gpt(512);
  test_gpt(4096);
  test_format(512, 512ull << 20, false);
  test_format(4096, 512ull << 20, true);
  test_format(512, 9ull << 30, true);
  test_format_limits();
  test_volume_bytes();
  test_install(512);
  test_install(4096);
  test_boot_option();
  if (g_failed) {
    printf("InstallerTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("InstallerTest: all passed\n");
  return 0;
}
