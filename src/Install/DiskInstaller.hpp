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

// Installs the system on a disk: what the installer application (src/Desktop/SystemInstaller.cpp) and the build's USB image tool
// (tools/InstallImage.cpp) both do, given a disk and the files to put on it. See docs/Installer.md.
//
//   1. measure: the files to copy are counted and their size checked against the room the new volumes will have. Nothing is written yet, so
//      a disk that is too small, or a cancel, leaves the disk as it was.
//   2. partition: the old partition tables are erased and a GPT with the EFI system partition and the primary partition is written
//      (DiskLayout.hpp).
//   3. format both partitions FAT32 (Fat32Format.hpp).
//   4. copy the files, each tree to its volume, keeping modification times and Windows attributes.
//   5. finish: the caller's hook adds what it wants (the layout's folders), and everything is flushed to the disk.
// From step 2 on the disk's old contents are gone. If a later step fails or is stopped, the partition tables are erased again, so the disk
// shows as empty rather than as a system that would not start.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Hardware/StorageDevice/IStorageDevice.hpp"
#include "Install/DiskLayout.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace install {

enum class TargetVolume : uint8_t { Esp, Root };

// A file or folder tree to copy: `from_path` on `from` becomes `to_path` on the new volume (folders are made on the way).
struct CopyItem {
  filesystem::IFileSystem* from = nullptr;
  StringView from_path;
  TargetVolume to = TargetVolume::Root;
  StringView to_path;
  bool optional = false;     // a source that does not exist is left out instead of failing the installation
};

struct InstallPlan {
  hardware::Guid disk_guid, esp_guid, root_guid;   // (random_guid)
  uint32_t esp_serial = 0, root_serial = 0;        // the volumes' serial numbers
  StringView esp_label = "EFI";
  StringView root_label = "TCOS";
  ArrayView<const CopyItem> items;
  // Paths on the sources that are not copied (with all they hold): each is compared with the full source path, ASCII case ignored.
  ArrayView<const StringView> skip;
};

enum class Stage : uint8_t { Measuring, Partitioning, FormattingEsp, FormattingRoot, Copying, Finishing, Done };

enum class InstallStatus : uint8_t {
  Ok,
  Cancelled,       // stopped by the user (before partitioning: nothing was changed)
  DiskTooSmall,    // the disk is smaller than kMinimumDiskBytes, or the files would not fit
  BadDisk,         // the disk's block size is not one FAT32 can use
  DiskFailed,      // writing to the disk failed (partition table, format, or a file): `path` says which file
  SourceFailed,    // a file to copy could not be read: `path` says which
  SourceMissing,   // a required item (not optional) does not exist
  OutOfMemory,
  DiskInUse,       // files on the disk are open: it cannot be taken away from the running system (the caller's check)
  DiskHoldsSystem, // the disk is the one the system runs from (the caller's check)
};

const char* install_status_name(InstallStatus status);

struct InstallResult {
  explicit InstallResult(allocators::IAllocator& allocator) : path(allocator) {}
  InstallStatus status = InstallStatus::Ok;
  filesystem::Status file_status = filesystem::Status::Ok;   // the filesystem's answer, for DiskFailed and SourceFailed on a file
  String path;                                               // the file it stopped at, when there is one
  InstallLayout layout;                                      // where the partitions went (valid from partitioning on)
  uint64_t files = 0, folders = 0, bytes = 0;                // what was copied
  uint64_t needed_bytes = 0, room_bytes = 0;                 // for DiskTooSmall: what the files take and what the volume has
};

// What the installation reports while it runs, and how the caller adds its own files at the end. Called on the installing thread.
class IInstallObserver {
 public:
  virtual void stage(Stage stage) { (void)stage; }
  virtual void file(StringView path) { (void)path; }                        // the source path of the file being copied
  virtual void bytes(uint64_t done, uint64_t total) { (void)done; (void)total; }
  virtual bool cancelled() { return false; }                                // asked between files and between pieces of a file
  // The new volumes, after the copy and before the final flush. False fails the installation (DiskFailed).
  virtual bool finish(filesystem::IFileSystem& esp, filesystem::IFileSystem& root) { (void)esp; (void)root; return true; }

 protected:
  ~IInstallObserver() = default;
};

class DiskInstaller {
 public:
  DiskInstaller(allocators::IAllocator& allocator, hardware::IStorageDevice& target) : allocator_(allocator), target_(target) {}

  // Installs. `observer` may be null.
  [[nodiscard]] InstallStatus run(const InstallPlan& plan, IInstallObserver* observer, InstallResult* result);

  // What the copy will take on a volume with clusters of `cluster_bytes`: every file rounded up to whole clusters, and a cluster for each
  // folder and for each 64 long-name entries. (Exported for the tests.)
  static uint64_t volume_bytes(uint64_t file_bytes, uint64_t cluster_bytes);

 private:
  struct Tally {
    uint64_t esp_bytes = 0, root_bytes = 0;   // clusters taken, rounded per file
    uint64_t data_bytes = 0;                  // the bytes of the files themselves
    uint64_t files = 0, folders = 0;
  };

  InstallStatus measure(const InstallPlan& plan, uint64_t esp_cluster, uint64_t root_cluster, Tally* tally, InstallResult* result);
  InstallStatus copy_item(const CopyItem& item, const InstallPlan& plan, filesystem::IFileSystem& to, InstallResult* result);
  InstallStatus copy_file(filesystem::IFileSystem& from, StringView from_path, filesystem::IFileSystem& to, StringView to_path,
                          const filesystem::DirectoryEntry& entry, InstallResult* result);
  bool skipped(const InstallPlan& plan, StringView path) const;
  bool cancelled() { return observer_ && observer_->cancelled(); }

  allocators::IAllocator& allocator_;
  hardware::IStorageDevice& target_;
  IInstallObserver* observer_ = nullptr;
  ByteBuffer buffer_{allocator_};
  uint64_t done_bytes_ = 0, total_bytes_ = 0;
};

// Makes every folder of `path` that is missing on `fs` (not `path`'s last component unless `include_last`). False if one could not be made
// or a component is a file.
[[nodiscard]] bool make_folders(filesystem::IFileSystem& fs, StringView path, bool include_last, filesystem::Status* failure);

}  // namespace install
