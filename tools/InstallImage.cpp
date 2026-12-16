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

// Makes a disk image of an installed system, for writing to a USB stick (dd) and starting a computer from it: the same installation the
// installer application does (src/Install/DiskInstaller.hpp, docs/Installer.md), onto an image file, from the build's ESP folder and primary image.
// The stick then installs the system on the computer's own disk with "Install TheoryCraftOS".
// Usage: install_image <image> <size, e.g. 4G> <esp folder> <primary image> [everything]
// "everything": the whole primary image, not only the system's folders (a test's own programs: scripts/hil-run.py).
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <vector>
#include "FileSystem/Fat/FatFileSystem.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Hardware/StorageDevice/IStorageDevice.hpp"
#include "Install/DiskInstaller.hpp"

using namespace filesystem;

namespace {

struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { free(p); }
};

// An image file as a disk of 512-byte blocks.
class FileDisk final : public hardware::IStorageDevice {
 public:
  FileDisk(int fd, uint64_t bytes) : fd_(fd), blocks_(bytes / 512) {}
  const char* name() const override { return "image file"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  hardware::StorageInfo info() const override {
    hardware::StorageInfo i;
    i.block_count = blocks_;
    i.block_size = 512;
    i.removable = true;
    return i;
  }
  hardware::StorageStatistics statistics() const override { return {}; }
  bool read(uint64_t lba, ByteView buffer) override {
    if (buffer.size() % 512 || lba > blocks_ || buffer.size() / 512 > blocks_ - lba) return false;
    return pread(fd_, buffer.data(), buffer.size(), off_t(lba * 512)) == ssize_t(buffer.size());
  }
  bool write(uint64_t lba, ConstByteView buffer) override {
    if (buffer.size() % 512 || lba > blocks_ || buffer.size() / 512 > blocks_ - lba) return false;
    return pwrite(fd_, buffer.data(), buffer.size(), off_t(lba * 512)) == ssize_t(buffer.size());
  }
  bool flush() override { return fsync(fd_) == 0; }

 private:
  int fd_;
  uint64_t blocks_;
};

// Loads the host folder `host` into `fs` at `at` (the ESP folder: the installation reads it like any other volume).
bool load_folder(IFileSystem& fs, const std::string& host, const std::string& at) {
  DIR* dir = opendir(host.c_str());
  if (!dir) { fprintf(stderr, "install_image: cannot read the folder %s\n", host.c_str()); return false; }
  bool ok = true;
  std::vector<uint8_t> bytes;
  while (dirent* e = readdir(dir)) {
    const std::string name = e->d_name;
    if (name == "." || name == "..") continue;
    const std::string from = host + "/" + name, to = (at == "/" ? "" : at) + "/" + name;
    struct stat st;
    if (stat(from.c_str(), &st) != 0) { ok = false; continue; }
    if (S_ISDIR(st.st_mode)) {
      ok = fs.create_directory(StringView(to.data(), to.size())) == Status::Ok && load_folder(fs, from, to) && ok;
      continue;
    }
    if (!S_ISREG(st.st_mode)) continue;
    FILE* in = fopen(from.c_str(), "rb");
    if (!in) { fprintf(stderr, "install_image: cannot read %s\n", from.c_str()); ok = false; continue; }
    bytes.resize(size_t(st.st_size));
    const bool read = bytes.empty() || fread(bytes.data(), 1, bytes.size(), in) == bytes.size();
    fclose(in);
    UniquePointer<IFile> file;
    uint64_t wrote = 0;
    if (!read || fs.open_file(StringView(to.data(), to.size()), OpenMode::CreateTruncate, &file) != Status::Ok ||
        (!bytes.empty() && (file->write(0, ConstByteView(bytes.data(), bytes.size()), &wrote) != Status::Ok || wrote != bytes.size()))) {
      fprintf(stderr, "install_image: cannot load %s\n", from.c_str());
      ok = false;
    }
  }
  closedir(dir);
  return ok;
}

bool parse_size(const char* text, uint64_t* out) {
  char* end = nullptr;
  uint64_t value = strtoull(text, &end, 10);
  if (end == text) return false;
  const char unit = *end;
  const unsigned shift = unit == 'G' || unit == 'g' ? 30 : unit == 'M' || unit == 'm' ? 20 : unit == 0 ? 0 : 64;
  if (shift == 64 || (unit && end[1]) || value > (UINT64_MAX >> shift)) return false;
  *out = value << shift;
  return true;
}

class Progress final : public install::IInstallObserver {
 public:
  void stage(install::Stage stage) override {
    static const char* const kNames[] = {"measuring", "partitioning", "formatting the EFI system partition", "formatting the primary partition",
                                         "copying", "finishing", "done"};
    printf("install_image: %s\n", kNames[static_cast<uint8_t>(stage)]);
  }
  bool finish(IFileSystem& esp, IFileSystem& root) override {
    (void)esp;
    return layout::create_folders(root);
  }
};

}  // namespace

int main(int argc, char** argv) {
  const bool everything = argc == 6 && strcmp(argv[5], "everything") == 0;
  if (argc != 5 && !everything) { fprintf(stderr, "usage: install_image <image> <size, e.g. 4G> <esp folder> <primary image> [everything]\n"); return 2; }
  uint64_t bytes = 0;
  if (!parse_size(argv[2], &bytes) || bytes < install::kMinimumDiskBytes) {
    fprintf(stderr, "install_image: the size %s is not one of at least 2G\n", argv[2]);
    return 2;
  }
  HostAllocator allocator;

  // The sources: the ESP folder in memory, and the primary image through the OS's FAT driver (read only: nothing is written to it).
  RamFileSystem esp_source(allocator);
  if (!load_folder(esp_source, argv[3], "/")) return 1;
  const int primary_fd = open(argv[4], O_RDONLY);
  struct stat primary_stat;
  if (primary_fd < 0 || fstat(primary_fd, &primary_stat) != 0) { fprintf(stderr, "install_image: cannot open %s\n", argv[4]); return 1; }
  FileDisk primary_disk(primary_fd, uint64_t(primary_stat.st_size));
  UniquePointer<IFileSystem> primary;
  if (FatFileSystem::mount(allocator, primary_disk, 0, &primary) != Status::Ok || !primary) {
    fprintf(stderr, "install_image: %s is not a FAT volume the OS can mount\n", argv[4]);
    return 1;
  }

  // The image: a new sparse file of the size asked for (an old one is replaced).
  const int fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (fd < 0 || ftruncate(fd, off_t(bytes)) != 0) { fprintf(stderr, "install_image: cannot make %s\n", argv[1]); return 1; }
  FileDisk disk(fd, bytes);

  uint8_t random[56];
  if (getrandom(random, sizeof random, 0) != ssize_t(sizeof random)) { fprintf(stderr, "install_image: no random numbers\n"); return 1; }
  install::InstallPlan plan;
  const ConstByteView r(random, sizeof random);
  const auto guid = [&](uint64_t at) {
    uint8_t g[16];
    ByteView(g, 16).copy_from(r.subview(at, 16));
    return install::random_guid(g);
  };
  const auto serial = [&](uint64_t at) { return uint32_t(r[at]) | uint32_t(r[at + 1]) << 8 | uint32_t(r[at + 2]) << 16 | uint32_t(r[at + 3]) << 24; };
  plan.disk_guid = guid(0);
  plan.esp_guid = guid(16);
  plan.root_guid = guid(32);
  plan.esp_serial = serial(48);
  plan.root_serial = serial(52);
  // What the installer copies when it installs the system only (src/SystemInstall.cpp).
  const install::CopyItem items[] = {
      {&esp_source, "/", install::TargetVolume::Esp, "/", false},
      {primary.get(), layout::kWindowsSystem32, install::TargetVolume::Root, layout::kWindowsSystem32, false},
      {primary.get(), layout::kWindowsSysWow64, install::TargetVolume::Root, layout::kWindowsSysWow64, true},
      {primary.get(), layout::kWindowsWinSxS, install::TargetVolume::Root, layout::kWindowsWinSxS, true},
      {primary.get(), layout::kLinuxFirmware, install::TargetVolume::Root, layout::kLinuxFirmware, true},
  };
  const StringView skip[] = {layout::kWindowsRegistryFolder};
  // ... and when it installs everything: the whole volume but what lives only while the system runs.
  const install::CopyItem all_items[] = {
      {&esp_source, "/", install::TargetVolume::Esp, "/", false},
      {primary.get(), "/", install::TargetVolume::Root, "/", false},
  };
  const StringView all_skip[] = {layout::kLinuxRun, layout::kLinuxTmp};
  plan.items = everything ? ArrayView<const install::CopyItem>(all_items) : ArrayView<const install::CopyItem>(items);
  plan.skip = everything ? ArrayView<const StringView>(all_skip) : ArrayView<const StringView>(skip);

  Progress progress;
  install::InstallResult result(allocator);
  install::DiskInstaller installer(allocator, disk);
  const install::InstallStatus status = installer.run(plan, &progress, &result);
  primary.reset();
  close(primary_fd);
  close(fd);
  if (status != install::InstallStatus::Ok) {
    fprintf(stderr, "install_image: %s%s%.*s\n", install::install_status_name(status), result.path.empty() ? "" : " at ", int(result.path.size()),
            result.path.view().data());
    unlink(argv[1]);
    return 1;
  }
  printf("install_image: %s: %llu files, %llu MiB; write it to a USB stick with: dd if=%s of=/dev/sdX bs=4M conv=fsync\n", argv[1],
         (unsigned long long)result.files, (unsigned long long)(result.bytes >> 20), argv[1]);
  return 0;
}
