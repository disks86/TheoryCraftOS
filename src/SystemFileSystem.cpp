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

#include "SystemFileSystem.hpp"
#include "FileSystem/Befs/BefsFileSystem.hpp"
#include "FileSystem/Ext/ExtFileSystem.hpp"
#include "FileSystem/Fat/FatFileSystem.hpp"
#include "FileSystem/Ntfs/NtfsFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Hardware/StorageDevice/BootPartition.hpp"
#include "Hardware/StorageDevice/Partition/PartitionScanner.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/String.hpp"

using namespace hardware;
using namespace filesystem;

namespace {

// A FAT, NTFS, ext2/3/4 or BeFS volume and what it reads through: the device (kept alive by this), the window onto the partition, and the filesystem.
class StorageVolume final : public IVolume {
 public:
  explicit StorageVolume(SharedPointer<IStorageDevice> device) : device_(util::move(device)) {}
  IFileSystem& file_system() override { return *fs_; }
  bool present() const override { return device_->present(); }

  // Mounts the filesystem at `first_block` of the device or of a window onto it.
  bool mount(allocators::IAllocator& allocator, uint64_t first_block, uint64_t block_count, uint32_t index, bool whole) {
    IStorageDevice* target = device_.get();
    if (!whole) {
      partition_ = UniquePointer<PartitionStorageDevice>::make(allocator, *device_, first_block, block_count, index);
      if (!partition_) return false;
      target = partition_.get();
    }
    if (FatFileSystem::mount(allocator, *target, 0, &fs_) == Status::Ok) return true;
    if (NtfsFileSystem::mount(allocator, *target, 0, &fs_) == Status::Ok) return true;
    if (ExtFileSystem::mount(allocator, *target, 0, &fs_) == Status::Ok) return true;
    return BefsFileSystem::mount(allocator, *target, 0, &fs_) == Status::Ok;
  }

 private:
  SharedPointer<IStorageDevice> device_;                        // (members are destroyed last to first: the filesystem goes first)
  UniquePointer<PartitionStorageDevice> partition_;
  UniquePointer<IFileSystem> fs_;
};

// The in-memory fallback.
class MemoryVolume final : public IVolume {
 public:
  explicit MemoryVolume(allocators::IAllocator& allocator) : fs_(allocator) {}
  IFileSystem& file_system() override { return fs_; }
  RamFileSystem& ram() { return fs_; }

 private:
  RamFileSystem fs_;
};

}  // namespace

SystemFileSystem::SystemFileSystem(allocators::IAllocator& allocator, SystemStorageDevices& storage, bool boot_disk_only)
    : allocator_(allocator), storage_(storage), table_(allocator), boot_disk_only_(boot_disk_only) {
  // The boot disk first: it takes "/EFI" and "/" before any other disk can.
  uint32_t boot = storage.count();
  for (uint32_t d = 0; d < storage.count() && boot == storage.count(); ++d)
    if (IStorageDevice* device = storage.at(d); device && is_boot_disk(*device)) boot = d;
  if (boot < storage.count()) mount_device(storage.id(boot), storage.share(boot), true);
  for (uint32_t d = 0; d < storage.count(); ++d)
    if (d != boot) mount_device(storage.id(d), storage.share(d));
  from_storage_ = table_.count() > 0;
  if (!from_storage_) mount_fallback();
}

SystemFileSystem::~SystemFileSystem() { stop_service(); }

void SystemFileSystem::set_notifier(Notifier notifier, void* context) {
  notifier_ = notifier;
  notifier_context_ = context;
}

void SystemFileSystem::notify(StringView text) {
  if (notifier_) notifier_(notifier_context_, text);
}

bool SystemFileSystem::is_boot_disk(IStorageDevice& device) {
  Guid boot;
  if (!boot_partition(&boot)) return false;
  List<PartitionInfo> partitions(allocator_);
  PartitionScheme scheme = PartitionScheme::None;
  if (!scan_partitions(device, allocator_, &partitions, &scheme) || scheme != PartitionScheme::Gpt) return false;
  for (const PartitionInfo& p : partitions)
    if (p.unique_guid == boot) return true;
  return false;
}

uint32_t SystemFileSystem::mount_device(uint32_t id, const SharedPointer<IStorageDevice>& device, bool boot_disk) {
  if (!device || (boot_disk_only_ && !boot_disk)) return 0;
  List<PartitionInfo> partitions(allocator_);
  PartitionScheme scheme = PartitionScheme::None;
  if (!scan_partitions(*device, allocator_, &partitions, &scheme)) return 0;
  uint32_t mounted = 0;
  const uint64_t windows = scheme == PartitionScheme::None ? 1 : partitions.count();
  for (uint64_t i = 0; i < windows; ++i) {
    const bool whole = scheme == PartitionScheme::None;
    SharedPointer<StorageVolume> volume = SharedPointer<StorageVolume>::make(allocator_, device);
    if (!volume) break;
    if (!volume->mount(allocator_, whole ? 0 : partitions[i].first_block, whole ? 0 : partitions[i].block_count, whole ? 0 : partitions[i].index, whole))
      continue;
    const FileSystemInfo info = volume->file_system().info();
    DirectoryEntry efi;   // a volume with an EFI folder is a boot partition
    const bool boot_volume = volume->file_system().stat("/EFI", &efi) == Status::Ok && efi.type == NodeType::Directory;
    String name(allocator_);
    if (boot_volume) name.assign(layout::kEfiMountName);   // (the EFI partition is "/EFI" whatever its label says)
    else if (!info.label.view().trimmed().empty()) name.assign(info.label.view().trimmed());
    else name.assign(device->info().removable ? "Removable disk" : "Disk");
    FixedString<MountTable::kMaxName + 1> assigned;
    if (table_.mount(name.view(), SharedPointer<IVolume>(volume), id, &assigned)) {
      ++mounted;
      // The first writable volume that is built into the machine (or on the disk the system started from, which may be a USB stick) and is not
      // a boot partition is what "/" shows; the others are folders in it.
      if (!table_.has_root() && !boot_volume && (boot_disk || !device->info().removable) && !device->info().read_only && !info.read_only &&
          table_.set_root(assigned.view()))
        layout::create_folders(volume->file_system());   // (the primary partition: Desktop, Windows, Linux, AppStore, ...)
    }
  }
  return mounted;
}

void SystemFileSystem::mount_fallback() {
  static const char kWelcome[] = "TheoryCraftOS found no FAT volume on this machine.\nThis folder lives in memory.\n";
  SharedPointer<MemoryVolume> volume = SharedPointer<MemoryVolume>::make(allocator_, allocator_);
  if (!volume) return;
  RamFileSystem& ram = volume->ram();
  layout::create_folders(ram);   // (no primary partition: the layout lives in this folder instead of in "/")
  UniquePointer<IFile> file;
  uint64_t written = 0;
  if (ram.open_file("/Welcome.txt", OpenMode::CreateTruncate, &file) == Status::Ok)
    file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(kWelcome), sizeof kWelcome - 1), &written);
  file.reset();
  table_.mount("Memory", SharedPointer<IVolume>(volume), 0);
}

uint32_t SystemFileSystem::poll() {
  kernel::ScopedMutex guard(changes_);
  uint32_t changes = 0;
  StorageEvent event;
  while (storage_.poll(&event)) {
    ++changes;
    String text(allocator_);
    if (event.kind == StorageEvent::Kind::Added) {
      const uint32_t mounted = mount_device(event.id, event.device, is_boot_disk(*event.device));   // (a boot stick the firmware saw before the USB bus did)
      text.assign(event.device->name());
      text.append(mounted ? ": mounted" : ": no FAT volume to mount");
      if (mounted > 1) {
        text.append(" (");
        text.append_uint(mounted);
        text.append(" volumes)");
      }
    } else {
      table_.unmount_owner(event.id);
      text.assign(event.device->name());
      text.append(event.ejected ? ": ejected, safe to remove" : ": removed");
    }
    notify(text.view());
  }
  return changes;
}

SystemFileSystem::EjectStatus SystemFileSystem::eject(StringView volume, bool force) {
  kernel::ScopedMutex guard(changes_);
  uint32_t owner = 0;
  if (!table_.owner_of(volume, &owner)) return EjectStatus::NotFound;
  if (owner == 0 || !storage_.can_eject(owner)) return EjectStatus::NotEjectable;
  if (!force && table_.in_use(owner)) return EjectStatus::InUse;
  table_.flush();   // (the volumes first, then the device under them)
  // The device flushes its cache and stops; if that fails nothing has changed. From then on it is not present, so whatever is still open on its
  // volumes (only with `force`) answers NoMedia, and the volumes can be unmounted.
  const EjectResult result = storage_.eject(owner);
  if (result == EjectResult::Failed) [[unlikely]] return EjectStatus::Failed;
  table_.unmount_owner(owner);   // (the device's Removed event comes through poll() as usual)
  return result == EjectResult::NotSupported ? EjectStatus::NotEjectable : EjectStatus::Ok;   // (NotFound: it vanished meanwhile, as good as ejected)
}

bool SystemFileSystem::holds_system(uint32_t id) const {
  kernel::ScopedMutex guard(changes_);
  uint32_t owner = 0;
  if (table_.root_owner(&owner) && owner == id) return true;
  return table_.owner_of(layout::kEfiMountName, &owner) && owner == id;
}

SystemFileSystem::EjectStatus SystemFileSystem::release_device(uint32_t id, bool force) {
  if (id == 0) [[unlikely]] return EjectStatus::NotEjectable;   // (the memory volume's owner)
  if (holds_system(id)) [[unlikely]] return EjectStatus::NotEjectable;
  kernel::ScopedMutex guard(changes_);
  if (!force && table_.in_use(id)) return EjectStatus::InUse;
  table_.flush();
  table_.unmount_owner(id);
  return EjectStatus::Ok;
}

uint32_t SystemFileSystem::remount_device(uint32_t id) {
  kernel::ScopedMutex guard(changes_);
  table_.unmount_owner(id);   // (none, normally: release_device took them)
  for (uint32_t d = 0; d < storage_.count(); ++d)
    if (storage_.id(d) == id) return mount_device(id, storage_.share(d));
  return 0;
}

bool SystemFileSystem::start_service() {
  if (service_) return true;
  stop_ = false;
  service_ = kernel::spawn(service_main, this, "hotplug");
  return service_ != nullptr;
}

void SystemFileSystem::stop_service() {
  if (!service_) return;
  __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
  kernel::join(service_);
  service_ = nullptr;
}

// Hot-plug every 250 ms, and every few seconds the blocks the volumes freed go to their devices as discards (a volume with none waiting
// does nothing): they do not wait for a flush that may not come.
void SystemFileSystem::scheduled_trim() {
  const uint64_t per_us = hardware::tsc_ticks_per_us();
  const uint64_t uptime_seconds = per_us ? hardware::read_tsc() / per_us / 1000000 : 0;
  if (uptime_seconds < TrimSchedule::kFirstDelaySeconds) return;   // (before the state is even read)
  if (!trim_schedule_loaded_) {
    trim_schedule_loaded_ = true;
    UniquePointer<IFile> file;
    if (table_.open_file(layout::kFstrimState, OpenMode::Read, &file) == Status::Ok && file) {
      char text[64];
      uint64_t got = 0;
      if (file->read(0, ByteView(reinterpret_cast<uint8_t*>(text), sizeof text), &got) == Status::Ok) trim_schedule_.load(StringView(text, got));
    }
  }
  const uint64_t now = unix_time_now();
  if (!trim_schedule_.due(now, uptime_seconds)) return;
  uint64_t bytes = 0;
  const Status status = table_.trim_all(&bytes);
  trim_schedule_.done(now);
  String state(allocator_);
  UniquePointer<IFile> file;
  table_.create_directory(layout::kFstrimFolder);   // (AlreadyExists after the first time)
  uint64_t written = 0;
  if (trim_schedule_.save(&state) && table_.open_file(layout::kFstrimState, OpenMode::CreateTruncate, &file) == Status::Ok && file) {
    file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(state.view().data()), state.size()), &written);
    file->flush();
  }
  if (status == Status::Ok) {
    String text(allocator_);
    if (text.assign("Trimmed the free space of the volumes: ") && text.append_uint(bytes >> 20) && text.append(" MiB")) notify(text.view());
  }
}

void SystemFileSystem::service_main(void* self) {
  SystemFileSystem* files = static_cast<SystemFileSystem*>(self);
  constexpr uint32_t kDiscardEvery = 20;   // rounds: 5 s
  for (uint32_t round = 1; !__atomic_load_n(&files->stop_, __ATOMIC_ACQUIRE); ++round) {
    files->poll();
    if (round % kDiscardEvery == 0) {
      files->table_.send_discards();
      files->scheduled_trim();
    }
    kernel::sleep_us(250000);
  }
}
