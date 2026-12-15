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

#include "Install/DiskInstaller.hpp"
#include "FileSystem/Fat/FatFileSystem.hpp"
#include "Install/Fat32Format.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace install {

using filesystem::DirectoryEntry;
using filesystem::IFileSystem;
using filesystem::NodeType;
using filesystem::Status;

namespace {

constexpr uint64_t kCopyChunk = 1ull << 20;

// `dir` + "/" + `name` (no doubled slash after the root).
bool join(String* out, StringView dir, StringView name) {
  out->clear();
  if (!out->append(dir)) [[unlikely]] return false;
  if (!dir.ends_with('/') && !out->push_back('/')) [[unlikely]] return false;
  return out->append(name);
}

bool is_dot(StringView name) { return name.equals(".") || name.equals(".."); }

// A folder still to walk: where it is on the source, and where it goes.
struct Pending {
  String from, to;
};

// What a node of a listing is: something to copy (a plain file or folder), or something to leave out (a link, a device, a socket: what a FAT
// volume cannot hold).
bool copyable(const DirectoryEntry& entry) { return !entry.is_symlink && entry.special == filesystem::SpecialNode::None; }

}  // namespace

const char* install_status_name(InstallStatus status) {
  switch (status) {
    case InstallStatus::Ok: return "ok";
    case InstallStatus::Cancelled: return "cancelled";
    case InstallStatus::DiskTooSmall: return "the disk is too small";
    case InstallStatus::BadDisk: return "the disk's sector size is not supported";
    case InstallStatus::DiskFailed: return "writing to the disk failed";
    case InstallStatus::SourceFailed: return "a file could not be read";
    case InstallStatus::SourceMissing: return "the system's files were not found";
    case InstallStatus::OutOfMemory: return "out of memory";
    case InstallStatus::DiskInUse: return "files on the disk are open";
    case InstallStatus::DiskHoldsSystem: return "the system runs from the disk";
  }
  return "?";
}

bool make_folders(IFileSystem& fs, StringView path, bool include_last, Status* failure) {
  *failure = Status::Ok;
  const uint64_t end = include_last ? path.size() : (path.rfind('/') == StringView::npos ? 0 : path.rfind('/'));
  for (uint64_t at = 1; at <= end; ++at) {
    if (at != end && path[at] != '/') continue;
    const StringView part = path.first(at);
    DirectoryEntry entry;
    const Status found = fs.stat(part, &entry);
    if (found == Status::Ok) {
      if (entry.type != NodeType::Directory) [[unlikely]] {
        *failure = Status::NotADirectory;
        return false;
      }
      continue;
    }
    const Status made = fs.create_directory(part);
    if (made != Status::Ok && made != Status::AlreadyExists) [[unlikely]] {
      *failure = made;
      return false;
    }
  }
  return true;
}

uint64_t DiskInstaller::volume_bytes(uint64_t file_bytes, uint64_t cluster_bytes) {
  if (cluster_bytes == 0) [[unlikely]] return file_bytes;
  return (file_bytes + cluster_bytes - 1) / cluster_bytes * cluster_bytes;
}

bool DiskInstaller::skipped(const InstallPlan& plan, StringView path) const {
  for (const StringView& skip : plan.skip) {
    if (skip.empty() || path.size() < skip.size()) continue;
    if (!path.first(skip.size()).equals_ignore_case(skip)) continue;
    if (path.size() == skip.size() || path[skip.size()] == '/') return true;
  }
  return false;
}

InstallStatus DiskInstaller::measure(const InstallPlan& plan, uint64_t esp_cluster, uint64_t root_cluster, Tally* tally, InstallResult* result) {
  List<Pending> pending(allocator_);
  String child(allocator_);
  for (const CopyItem& item : plan.items) {
    if (!item.from) [[unlikely]] return InstallStatus::SourceMissing;
    uint64_t& volume = item.to == TargetVolume::Esp ? tally->esp_bytes : tally->root_bytes;
    const uint64_t cluster = item.to == TargetVolume::Esp ? esp_cluster : root_cluster;
    DirectoryEntry entry;
    const Status found = item.from->stat(item.from_path, &entry);
    if (found == Status::NotFound && item.optional) continue;
    if (found != Status::Ok) [[unlikely]] {
      result->path.assign(item.from_path);
      result->file_status = found;
      return found == Status::NotFound ? InstallStatus::SourceMissing : InstallStatus::SourceFailed;
    }
    if (skipped(plan, item.from_path)) continue;
    if (entry.type != NodeType::Directory) {
      volume += volume_bytes(entry.size, cluster);
      tally->data_bytes += entry.size;
      ++tally->files;
      continue;
    }
    Pending first{String(allocator_), String(allocator_)};
    if (!first.from.assign(item.from_path) || !pending.push_back(util::move(first))) [[unlikely]] return InstallStatus::OutOfMemory;
    while (pending.count() > 0) {
      if (cancelled()) return InstallStatus::Cancelled;
      Pending dir = util::move(pending[pending.count() - 1]);
      pending.remove_at(pending.count() - 1);
      ++tally->folders;
      UniquePointer<filesystem::IDirectory> listing;
      const Status opened = item.from->open_directory(dir.from.view(), &listing);
      if (opened != Status::Ok || !listing) [[unlikely]] {
        result->path.assign(dir.from.view());
        result->file_status = opened;
        return InstallStatus::SourceFailed;
      }
      uint64_t entries = 0;
      for (;;) {
        DirectoryEntry e;
        const Status next = listing->next(&e);
        if (next == Status::EndOfDirectory) break;
        if (next != Status::Ok) [[unlikely]] {
          result->path.assign(dir.from.view());
          result->file_status = next;
          return InstallStatus::SourceFailed;
        }
        if (is_dot(e.name.view()) || !copyable(e)) continue;
        if (!join(&child, dir.from.view(), e.name.view())) [[unlikely]] return InstallStatus::OutOfMemory;
        if (skipped(plan, child.view())) continue;
        ++entries;
        if (e.type == NodeType::Directory) {
          Pending sub{String(allocator_), String(allocator_)};
          if (!sub.from.assign(child.view()) || !pending.push_back(util::move(sub))) [[unlikely]] return InstallStatus::OutOfMemory;
        } else {
          volume += volume_bytes(e.size, cluster);
          tally->data_bytes += e.size;
          ++tally->files;
        }
      }
      // The folder's own entries: a short entry and up to 20 long-name entries a name (3 for the usual names), at least one cluster.
      const uint64_t entry_bytes = (entries + 2) * 3 * 32;
      volume += volume_bytes(entry_bytes, cluster);
    }
  }
  return InstallStatus::Ok;
}

InstallStatus DiskInstaller::copy_file(IFileSystem& from, StringView from_path, IFileSystem& to, StringView to_path, const DirectoryEntry& entry,
                                       InstallResult* result) {
  if (observer_) observer_->file(from_path);
  UniquePointer<filesystem::IFile> in, out;
  Status s = from.open_file(from_path, filesystem::OpenMode::Read, &in);
  if (s != Status::Ok || !in) [[unlikely]] {
    result->path.assign(from_path);
    result->file_status = s;
    return InstallStatus::SourceFailed;
  }
  s = to.open_file(to_path, filesystem::OpenMode::CreateTruncate, &out);
  if (s != Status::Ok || !out) [[unlikely]] {
    result->path.assign(from_path);
    result->file_status = s;
    return InstallStatus::DiskFailed;
  }
  const uint64_t size = in->size();
  for (uint64_t done = 0; done < size;) {
    if (cancelled()) return InstallStatus::Cancelled;
    const uint64_t want = size - done < kCopyChunk ? size - done : kCopyChunk;
    const ByteView piece = buffer_.writable_view().first(want);
    uint64_t got = 0;
    s = in->read(done, piece, &got);
    if (s != Status::Ok || got == 0) [[unlikely]] {
      result->path.assign(from_path);
      result->file_status = s == Status::Ok ? Status::IoError : s;   // (a file that ends before its size said)
      return InstallStatus::SourceFailed;
    }
    uint64_t wrote = 0;
    s = out->write(done, ConstByteView(piece.first(got)), &wrote);
    if (s != Status::Ok || wrote != got) [[unlikely]] {
      result->path.assign(from_path);
      result->file_status = s == Status::Ok ? Status::NoSpace : s;
      return InstallStatus::DiskFailed;
    }
    done += got;
    done_bytes_ += got;
    if (observer_) observer_->bytes(done_bytes_, total_bytes_);
  }
  s = out->flush();
  out.reset();
  if (s != Status::Ok) [[unlikely]] {
    result->path.assign(from_path);
    result->file_status = s;
    return InstallStatus::DiskFailed;
  }
  // The times and attributes go with the file: what a program checks (a library's date) and what Windows programs see (hidden, system).
  filesystem::MetadataChange change;
  change.set_modified = entry.modified != 0;
  change.modified = entry.modified;
  change.set_created = entry.created != 0;
  change.created = entry.created;
  change.set_windows_attributes = entry.windows_attributes_known;
  change.windows_attributes = entry.windows_attributes & filesystem::windows_attribute::kStorable;
  if (change.set_modified || change.set_created || change.set_windows_attributes) to.set_metadata(to_path, change);   // (best effort: the data is what counts)
  if (entry.read_only) {
    filesystem::MetadataChange read_only;
    read_only.set_read_only = true;
    read_only.read_only = true;
    to.set_metadata(to_path, read_only);
  }
  ++result->files;
  result->bytes += size;
  return InstallStatus::Ok;
}

InstallStatus DiskInstaller::copy_item(const CopyItem& item, const InstallPlan& plan, IFileSystem& to, InstallResult* result) {
  DirectoryEntry entry;
  const Status found = item.from->stat(item.from_path, &entry);
  if (found == Status::NotFound && item.optional) return InstallStatus::Ok;
  if (found != Status::Ok) [[unlikely]] {
    result->path.assign(item.from_path);
    result->file_status = found;
    return found == Status::NotFound ? InstallStatus::SourceMissing : InstallStatus::SourceFailed;
  }
  if (skipped(plan, item.from_path)) return InstallStatus::Ok;
  Status made = Status::Ok;
  if (!make_folders(to, item.to_path, entry.type == NodeType::Directory, &made)) [[unlikely]] {
    result->path.assign(item.to_path);
    result->file_status = made;
    return InstallStatus::DiskFailed;
  }
  if (entry.type != NodeType::Directory) return copy_file(*item.from, item.from_path, to, item.to_path, entry, result);

  List<Pending> pending(allocator_);
  Pending first{String(allocator_), String(allocator_)};
  if (!first.from.assign(item.from_path) || !first.to.assign(item.to_path) || !pending.push_back(util::move(first))) [[unlikely]]
    return InstallStatus::OutOfMemory;
  String child_from(allocator_), child_to(allocator_);
  while (pending.count() > 0) {
    if (cancelled()) return InstallStatus::Cancelled;
    Pending dir = util::move(pending[pending.count() - 1]);
    pending.remove_at(pending.count() - 1);
    UniquePointer<filesystem::IDirectory> listing;
    const Status opened = item.from->open_directory(dir.from.view(), &listing);
    if (opened != Status::Ok || !listing) [[unlikely]] {
      result->path.assign(dir.from.view());
      result->file_status = opened;
      return InstallStatus::SourceFailed;
    }
    ++result->folders;
    for (;;) {
      DirectoryEntry e;
      const Status next = listing->next(&e);
      if (next == Status::EndOfDirectory) break;
      if (next != Status::Ok) [[unlikely]] {
        result->path.assign(dir.from.view());
        result->file_status = next;
        return InstallStatus::SourceFailed;
      }
      if (is_dot(e.name.view()) || !copyable(e)) continue;
      if (!join(&child_from, dir.from.view(), e.name.view()) || !join(&child_to, dir.to.view(), e.name.view())) [[unlikely]]
        return InstallStatus::OutOfMemory;
      if (skipped(plan, child_from.view())) continue;
      if (e.type == NodeType::Directory) {
        const Status s = to.create_directory(child_to.view());
        if (s != Status::Ok && s != Status::AlreadyExists) [[unlikely]] {
          result->path.assign(child_from.view());
          result->file_status = s;
          return InstallStatus::DiskFailed;
        }
        Pending sub{String(allocator_), String(allocator_)};
        if (!sub.from.assign(child_from.view()) || !sub.to.assign(child_to.view()) || !pending.push_back(util::move(sub))) [[unlikely]]
          return InstallStatus::OutOfMemory;
      } else {
        const InstallStatus copied = copy_file(*item.from, child_from.view(), to, child_to.view(), e, result);
        if (copied != InstallStatus::Ok) [[unlikely]] return copied;
      }
    }
  }
  return InstallStatus::Ok;
}

InstallStatus DiskInstaller::run(const InstallPlan& plan, IInstallObserver* observer, InstallResult* result) {
  observer_ = observer;
  done_bytes_ = 0;
  total_bytes_ = 0;
  result->status = InstallStatus::Ok;
  result->path.clear();
  result->files = result->folders = result->bytes = 0;
  auto finish = [&](InstallStatus status) {
    result->status = status;
    if (observer_ && status == InstallStatus::Ok) observer_->stage(Stage::Done);
    observer_ = nullptr;
    return status;
  };

  // 1. Measure, before anything is written.
  if (observer_) observer_->stage(Stage::Measuring);
  const hardware::StorageInfo info = target_.info();
  InstallLayout layout;
  const LayoutStatus planned = plan_install_layout(info.block_size, info.block_count, &layout);
  if (planned == LayoutStatus::BadBlockSize) [[unlikely]] return finish(InstallStatus::BadDisk);
  if (planned != LayoutStatus::Ok) [[unlikely]] {
    result->room_bytes = info.block_count * info.block_size;
    result->needed_bytes = kMinimumDiskBytes;
    return finish(InstallStatus::DiskTooSmall);
  }
  result->layout = layout;
  Fat32Geometry esp_geometry, root_geometry;
  if (plan_fat32(info.block_size, layout.esp_blocks, &esp_geometry) != FormatStatus::Ok ||
      plan_fat32(info.block_size, layout.root_blocks, &root_geometry) != FormatStatus::Ok) [[unlikely]]
    return finish(InstallStatus::BadDisk);
  const uint64_t esp_cluster = uint64_t{esp_geometry.sectors_per_cluster} * info.block_size;
  const uint64_t root_cluster = uint64_t{root_geometry.sectors_per_cluster} * info.block_size;
  Tally tally;
  const InstallStatus measured = measure(plan, esp_cluster, root_cluster, &tally, result);
  if (measured != InstallStatus::Ok) return finish(measured);
  // (the root folder's cluster is taken; the rest of a volume is room for files)
  const uint64_t esp_room = (uint64_t{esp_geometry.cluster_count} - 1) * esp_cluster;
  const uint64_t root_room = (uint64_t{root_geometry.cluster_count} - 1) * root_cluster;
  if (tally.esp_bytes > esp_room || tally.root_bytes > root_room) [[unlikely]] {
    const bool esp = tally.esp_bytes > esp_room;
    result->needed_bytes = esp ? tally.esp_bytes : tally.root_bytes;
    result->room_bytes = esp ? esp_room : root_room;
    return finish(InstallStatus::DiskTooSmall);
  }
  total_bytes_ = tally.data_bytes;
  if (!buffer_.put_zeros(kCopyChunk)) [[unlikely]] return finish(InstallStatus::OutOfMemory);
  if (cancelled()) return finish(InstallStatus::Cancelled);

  // From here on the disk's old contents are gone: a failure erases the partition tables again (see the header).
  UniquePointer<IFileSystem> esp_fs, root_fs;
  auto fail = [&](InstallStatus status) {
    esp_fs.reset();
    root_fs.reset();
    if (!erase_partition_tables(allocator_, target_)) result->file_status = Status::IoError;   // (the disk itself failed; nothing more to do)
    target_.flush();
    return finish(status);
  };

  // 2. Partition.
  if (observer_) observer_->stage(Stage::Partitioning);
  if (!erase_partition_tables(allocator_, target_)) [[unlikely]] return fail(InstallStatus::DiskFailed);
  const GptPartition partitions[] = {
      {kEfiSystemPartitionType, plan.esp_guid, layout.esp_first, layout.esp_first + layout.esp_blocks - 1, 0, "EFI system partition"},
      {kBasicDataPartitionType, plan.root_guid, layout.root_first, layout.root_first + layout.root_blocks - 1, 0, "TheoryCraftOS"},
  };
  if (!write_gpt(allocator_, target_, plan.disk_guid, ArrayView<const GptPartition>(partitions))) [[unlikely]] return fail(InstallStatus::DiskFailed);

  // 3. Format.
  if (observer_) observer_->stage(Stage::FormattingEsp);
  FormatStatus formatted = format_fat32(allocator_, target_, layout.esp_first, layout.esp_blocks, plan.esp_label, plan.esp_serial);
  if (formatted != FormatStatus::Ok) [[unlikely]] return fail(formatted == FormatStatus::OutOfMemory ? InstallStatus::OutOfMemory : InstallStatus::DiskFailed);
  if (cancelled()) return fail(InstallStatus::Cancelled);
  if (observer_) observer_->stage(Stage::FormattingRoot);
  formatted = format_fat32(allocator_, target_, layout.root_first, layout.root_blocks, plan.root_label, plan.root_serial);
  if (formatted != FormatStatus::Ok) [[unlikely]] return fail(formatted == FormatStatus::OutOfMemory ? InstallStatus::OutOfMemory : InstallStatus::DiskFailed);
  if (cancelled()) return fail(InstallStatus::Cancelled);
  if (filesystem::FatFileSystem::mount(allocator_, target_, layout.esp_first, &esp_fs) != Status::Ok ||
      filesystem::FatFileSystem::mount(allocator_, target_, layout.root_first, &root_fs) != Status::Ok) [[unlikely]]
    return fail(InstallStatus::DiskFailed);

  // 4. Copy.
  if (observer_) {
    observer_->stage(Stage::Copying);
    observer_->bytes(0, total_bytes_);
  }
  for (const CopyItem& item : plan.items) {
    const InstallStatus copied = copy_item(item, plan, item.to == TargetVolume::Esp ? *esp_fs : *root_fs, result);
    if (copied != InstallStatus::Ok) return fail(copied);
  }

  // 5. Finish.
  if (observer_) observer_->stage(Stage::Finishing);
  if (observer_ && !observer_->finish(*esp_fs, *root_fs)) [[unlikely]] return fail(InstallStatus::DiskFailed);
  if (esp_fs->flush() != Status::Ok || root_fs->flush() != Status::Ok) [[unlikely]] return fail(InstallStatus::DiskFailed);
  esp_fs.reset();
  root_fs.reset();
  if (!target_.flush()) [[unlikely]] return fail(InstallStatus::DiskFailed);
  return finish(InstallStatus::Ok);
}

}  // namespace install
