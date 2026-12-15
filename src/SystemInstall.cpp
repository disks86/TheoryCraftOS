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

#include "SystemInstall.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Install/DiskInstaller.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Firmware.hpp"
#include "console.hpp"

namespace {

namespace layout = filesystem::layout;

constexpr uint32_t kBootAttributes = efi::kVariableNonVolatile | efi::kVariableBootServiceAccess | efi::kVariableRuntimeAccess;
constexpr uint32_t kMaxBootNumber = 0xFF;   // the numbers searched for a free Boot#### (firmwares use the low ones)

// "Boot####" as the firmware's CHAR16.
struct BootName {
  efi::Char16 text[9] = {};
  explicit BootName(uint16_t number) {
    uint16_t name[9];
    install::boot_variable_name(number, name);
    for (uint32_t i = 0; i < 9; ++i) text[i] = static_cast<efi::Char16>(name[i]);
  }
};

constexpr efi::Char16 kBootOrderName[] = u"BootOrder";

// Reads a firmware variable into *out. kNotFound leaves it empty; any other failure is returned as it is.
efi::Status read_variable(efi::SystemTable* st, const efi::Char16* name, ByteBuffer* out) {
  out->clear();
  efi::Uintn size = 512;
  for (int attempt = 0; attempt < 4; ++attempt) {
    out->clear();
    if (!out->append_unwritten(size)) [[unlikely]] return efi::kBufferTooSmall;
    efi::Status status = efi::kSuccess;
    efi::Uintn got = size;
    ByteView data = out->writable_view();
    kernel::firmware([&] { status = st->runtime_services->get_variable(name, &efi::kGlobalVariableGuid, nullptr, &got, data.data()); });
    if (status == efi::kSuccess) {
      out->truncate(got);
      return status;
    }
    out->clear();
    if (status != efi::kBufferTooSmall || got <= size) return status;
    size = got;   // the firmware said how much it needs
  }
  return efi::kBufferTooSmall;
}

efi::Status write_variable(efi::SystemTable* st, const efi::Char16* name, ConstByteView data) {
  efi::Status status = efi::kSuccess;
  kernel::firmware([&] { status = st->runtime_services->set_variable(name, &efi::kGlobalVariableGuid, kBootAttributes, data.size(), data.data()); });
  return status;
}

bool same_guid(const hardware::Guid& a, const hardware::Guid& b) {
  bool same = true;
  for (uint32_t i = 0; i < 16; ++i) same &= a.bytes[i] == b.bytes[i];
  return same;
}

// The install's progress goes to the wizard; the end adds the layout's folders to the new primary partition.
class HostObserver final : public install::IInstallObserver {
 public:
  explicit HostObserver(install::IInstallObserver& inner) : inner_(inner) {}
  void stage(install::Stage stage) override { inner_.stage(stage); }
  void file(StringView path) override { inner_.file(path); }
  void bytes(uint64_t done, uint64_t total) override { inner_.bytes(done, total); }
  bool cancelled() override { return inner_.cancelled(); }
  bool finish(filesystem::IFileSystem& esp, filesystem::IFileSystem& root) override {
    if (!layout::create_folders(root)) [[unlikely]] return false;
    return inner_.finish(esp, root);
  }

 private:
  install::IInstallObserver& inner_;
};

}  // namespace

SystemInstallHost::SystemInstallHost(allocators::IAllocator& allocator, hardware::SystemStorageDevices& storage, SystemFileSystem& files,
                                     crypto::IEntropySource& entropy, efi::SystemTable* st)
    : allocator_(allocator), storage_(storage), files_(files), entropy_(entropy), st_(st) {}

bool SystemInstallHost::list_disks(List<desktop::InstallDisk>* out) {
  out->clear();
  filesystem::MountTable& mounts = files_.mounts();
  for (uint32_t i = 0; i < storage_.count(); ++i) {
    const SharedPointer<hardware::IStorageDevice> device = storage_.share(i);
    if (!device || !device->present()) continue;
    const hardware::StorageInfo info = device->info();
    if (info.kind != hardware::StorageKind::Disk || info.read_only || info.block_count == 0) continue;
    const uint32_t id = storage_.id(i);
    if (files_.holds_system(id)) continue;   // the disk the system runs from
    desktop::InstallDisk disk;
    disk.id = id;
    disk.bytes = info.block_count * info.block_size;
    disk.removable = info.removable;
    (void)disk.name.append(StringView(info.model[0] ? info.model : device->name()));
    for (uint32_t m = 0; m < mounts.count(); ++m) {
      FixedString<filesystem::MountTable::kMaxName + 1> name;
      uint32_t owner = 0;
      if (!mounts.name_at(m, &name) || !mounts.owner_of(name.view(), &owner) || owner != id) continue;
      if (!disk.contents.empty() && !disk.contents.append(", ")) break;
      if (!disk.contents.append(name.view())) break;
    }
    if (!out->push_back(disk)) [[unlikely]] return false;
  }
  return true;
}

bool SystemInstallHost::can_write_boot_entries() {
  if (variables_ < 0) {
    variables_ = 0;
    if (st_ && st_->runtime_services) {
      efi::Status status = efi::kSuccess;
      efi::Uintn size = 0;
      kernel::firmware([&] { status = st_->runtime_services->get_variable(kBootOrderName, &efi::kGlobalVariableGuid, nullptr, &size, nullptr); });
      // A machine without boot entries yet answers NotFound; anything else (Unsupported, DeviceError) means the variables do not work.
      variables_ = status == efi::kSuccess || status == efi::kBufferTooSmall || status == efi::kNotFound;
    }
  }
  return variables_ > 0;
}

void SystemInstallHost::random_bytes(ByteView out) {
  if (entropy_.read(out)) return;
  // No entropy source answered: the time stamp counter, mixed (splitmix64). The values only need to differ from other disks' GUIDs.
  uint64_t state = hardware::read_tsc();
  for (uint64_t i = 0; i < out.size(); ++i) {
    if ((i & 7) == 0) state += hardware::read_tsc() + 0x9E3779B97F4A7C15ull;
    uint64_t z = state + i * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    out[i] = static_cast<uint8_t>(z ^ (z >> 31));
  }
}

bool SystemInstallHost::write_boot_entry(const install::HardDriveNode& esp) {
  if (!st_ || !st_->runtime_services) [[unlikely]] return false;
  ByteBuffer order(allocator_), option(allocator_), value(allocator_);
  const efi::Status order_status = read_variable(st_, kBootOrderName, &order);
  if (order_status != efi::kSuccess && order_status != efi::kNotFound) [[unlikely]] return false;

  // An entry that already starts this partition is used again (an installation repeated on the same disk would otherwise add one each time);
  // otherwise the first free number.
  int32_t number = -1, free_number = -1;
  for (uint32_t n = 0; n <= kMaxBootNumber && number < 0; ++n) {
    const BootName name(static_cast<uint16_t>(n));
    const efi::Status status = read_variable(st_, name.text, &option);
    if (status == efi::kNotFound) {
      if (free_number < 0) free_number = static_cast<int32_t>(n);
      continue;
    }
    if (status != efi::kSuccess) continue;
    install::LoadOptionInfo info;
    if (install::parse_load_option(option.view(), &info) && info.has_partition && same_guid(info.partition.partition_guid, esp.partition_guid))
      number = static_cast<int32_t>(n);
  }
  if (number < 0) number = free_number;
  if (number < 0) [[unlikely]] return false;   // 256 entries taken

  if (!install::build_load_option("TheoryCraftOS", esp, install::default_boot_program(), &value)) [[unlikely]] return false;
  const BootName name(static_cast<uint16_t>(number));
  if (write_variable(st_, name.text, value.view()) != efi::kSuccess) [[unlikely]] return false;
  if (!install::boot_order_with_first(order.view(), static_cast<uint16_t>(number), &value)) [[unlikely]] return false;
  return write_variable(st_, kBootOrderName, value.view()) == efi::kSuccess;
}

install::InstallStatus SystemInstallHost::install(uint32_t disk, const desktop::InstallOptions& options, install::IInstallObserver& observer,
                                                  install::InstallResult* result, desktop::InstallOutcome* outcome) {
  kernel::ScopedMutex guard(mutex_);
  *outcome = desktop::InstallOutcome();
  result->status = install::InstallStatus::Ok;
  result->path.clear();

  SharedPointer<hardware::IStorageDevice> device;
  for (uint32_t i = 0; i < storage_.count(); ++i)
    if (storage_.id(i) == disk) device = storage_.share(i);
  if (!device || !device->present()) [[unlikely]] return result->status = install::InstallStatus::DiskFailed;
  if (files_.holds_system(disk)) [[unlikely]] return result->status = install::InstallStatus::DiskHoldsSystem;

  // The disk's volumes are taken away while it is written, and whatever is on it afterwards (the new system, or nothing) is mounted again.
  switch (files_.release_device(disk, false)) {
    case SystemFileSystem::EjectStatus::InUse: return result->status = install::InstallStatus::DiskInUse;
    case SystemFileSystem::EjectStatus::NotEjectable: return result->status = install::InstallStatus::DiskHoldsSystem;
    case SystemFileSystem::EjectStatus::Failed: return result->status = install::InstallStatus::DiskFailed;
    default: break;
  }

  install::InstallPlan plan;
  uint8_t random[16 * 3 + 8];
  random_bytes(ByteView(random));
  uint8_t g[16];
  for (uint32_t i = 0; i < 16; ++i) g[i] = random[i];
  plan.disk_guid = install::random_guid(g);
  for (uint32_t i = 0; i < 16; ++i) g[i] = random[16 + i];
  plan.esp_guid = install::random_guid(g);
  for (uint32_t i = 0; i < 16; ++i) g[i] = random[32 + i];
  plan.root_guid = install::random_guid(g);
  plan.esp_serial = uint32_t(random[48]) | uint32_t(random[49]) << 8 | uint32_t(random[50]) << 16 | uint32_t(random[51]) << 24;
  plan.root_serial = uint32_t(random[52]) | uint32_t(random[53]) << 8 | uint32_t(random[54]) << 16 | uint32_t(random[55]) << 24;

  filesystem::IFileSystem& source = files_.file_system();
  filesystem::MountTable& mounts = files_.mounts();

  // System only: the boot volume, and what the system itself brings (the Windows system folders and the firmware files). The registry of
  // Windows programs is the user's, so it stays behind: the new system makes a fresh one.
  const install::CopyItem system_items[] = {
      {&source, layout::kEfi, install::TargetVolume::Esp, "/", false},
      {&source, layout::kWindowsSystem32, install::TargetVolume::Root, layout::kWindowsSystem32, false},
      {&source, layout::kWindowsSysWow64, install::TargetVolume::Root, layout::kWindowsSysWow64, true},
      {&source, layout::kWindowsWinSxS, install::TargetVolume::Root, layout::kWindowsWinSxS, true},
      {&source, layout::kLinuxFirmware, install::TargetVolume::Root, layout::kLinuxFirmware, true},
  };
  const StringView system_skip[] = {layout::kWindowsRegistryFolder};
  // Everything: the boot volume, and the whole primary partition but the other volumes' folders and what lives only while the system runs.
  const install::CopyItem all_items[] = {
      {&source, layout::kEfi, install::TargetVolume::Esp, "/", false},
      {&source, "/", install::TargetVolume::Root, "/", false},
  };
  constexpr uint32_t kFixedSkips = 2;
  FixedString<filesystem::MountTable::kMaxName + 2> volume_paths[filesystem::MountTable::kMaxMounts];
  StringView all_skip[filesystem::MountTable::kMaxMounts + kFixedSkips];
  uint32_t skips = 0;
  all_skip[skips++] = layout::kLinuxRun;
  all_skip[skips++] = layout::kLinuxTmp;
  uint32_t root = 0;
  const bool has_root = mounts.root_owner(&root);
  for (uint32_t m = 0; m < mounts.count() && m < filesystem::MountTable::kMaxMounts; ++m) {
    FixedString<filesystem::MountTable::kMaxName + 1> name;
    uint32_t owner = 0;
    if (!mounts.name_at(m, &name) || !mounts.owner_of(name.view(), &owner)) continue;
    if (has_root && owner == root) continue;   // the root volume is "/" itself, not a folder of it
    FixedString<filesystem::MountTable::kMaxName + 2>& path = volume_paths[m];
    if (!path.push_back('/') || !path.append(name.view())) [[unlikely]] continue;
    all_skip[skips++] = path.view();
  }
  if (options.copy_everything) {
    plan.items = ArrayView<const install::CopyItem>(all_items);
    plan.skip = ArrayView<const StringView>(all_skip, skips);
  } else {
    plan.items = ArrayView<const install::CopyItem>(system_items);
    plan.skip = ArrayView<const StringView>(system_skip);
  }

  console::puts("installer: installing on disk ");
  console::put_dec(disk);
  console::puts(options.copy_everything ? " (system and user files)\n" : " (system)\n");

  HostObserver wrapped(observer);
  install::DiskInstaller installer(allocator_, *device);
  const install::InstallStatus status = installer.run(plan, &wrapped, result);
  result->status = status;

  if (status == install::InstallStatus::Ok && options.boot_entry) {
    install::HardDriveNode esp;
    esp.partition_number = 1;
    esp.start_block = result->layout.esp_first;
    esp.block_count = result->layout.esp_blocks;
    esp.partition_guid = plan.esp_guid;
    outcome->boot_entry_written = can_write_boot_entries() && write_boot_entry(esp);
  }
  (void)files_.remount_device(disk);

  console::puts("installer: ");
  console::puts(install::install_status_name(status));
  if (!result->path.empty()) {
    console::puts(" at ");
    console::puts(result->path.view());
    console::puts(" (");
    console::puts(filesystem::status_name(result->file_status));
    console::puts(")");
  }
  console::puts(", ");
  console::put_dec(static_cast<int64_t>(result->files));
  console::puts(" files, ");
  console::put_dec(static_cast<int64_t>(result->bytes));
  console::puts(" bytes");
  if (options.boot_entry && status == install::InstallStatus::Ok)
    console::puts(outcome->boot_entry_written ? ", boot entry written\n" : ", the firmware did not take the boot entry\n");
  else
    console::puts("\n");
  return status;
}
