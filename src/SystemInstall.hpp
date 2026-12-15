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

// The machine's side of "Install TheoryCraftOS" (src/Desktop/SystemInstaller.cpp, docs/Installer.md): which disks there are, taking the chosen
// one away from the file system while the system is written to it (install::DiskInstaller), what is copied from the running system, and the
// firmware's boot entry for the new disk (UEFI variables Boot#### and BootOrder, through the runtime services on the boot core).
#pragma once
#include "Crypto/Random.hpp"
#include "Desktop/SystemInstaller.hpp"
#include "Hardware/StorageDevice/SystemStorageDevices.hpp"
#include "Install/EfiBootOption.hpp"
#include "SystemFileSystem.hpp"
#include "uefi.hpp"

class SystemInstallHost final : public desktop::IInstallHost {
 public:
  // Everything must outlive this object. `st` may be null (no boot entries then).
  SystemInstallHost(allocators::IAllocator& allocator, hardware::SystemStorageDevices& storage, SystemFileSystem& files, crypto::IEntropySource& entropy,
                    efi::SystemTable* st);

  // What restart() does (the desktop's begin_restart).
  void set_restart(void (*restart)(void* context), void* context) {
    restart_ = restart;
    restart_context_ = context;
  }

  bool list_disks(List<desktop::InstallDisk>* out) override;
  bool can_write_boot_entries() override;
  install::InstallStatus install(uint32_t disk, const desktop::InstallOptions& options, install::IInstallObserver& observer, install::InstallResult* result,
                                 desktop::InstallOutcome* outcome) override;
  void restart() override {
    if (restart_) restart_(restart_context_);
  }

  // Makes the firmware start the program on `esp` first: a Boot#### entry "TheoryCraftOS" for it (the one it has already, or a free number)
  // put at the head of BootOrder. False if the firmware refused.
  [[nodiscard]] bool write_boot_entry(const install::HardDriveNode& esp);

 private:
  void random_bytes(ByteView out);

  allocators::IAllocator& allocator_;
  hardware::SystemStorageDevices& storage_;
  SystemFileSystem& files_;
  crypto::IEntropySource& entropy_;
  efi::SystemTable* st_;
  kernel::Mutex mutex_;   // one installation at a time
  int8_t variables_ = -1; // whether the firmware's variables work: -1 not asked yet
  void (*restart_)(void*) = nullptr;
  void* restart_context_ = nullptr;
};
