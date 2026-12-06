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
#pragma once
#include <stdint.h>
#include "Process/DxgBufferFile.hpp"
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"

// The Linux file system calls (LinuxSyscalls.cpp maps numbers to these). Each returns the value for the result register: the result, or -errno.
namespace process::linuxabi {

uint64_t sys_memfd_create(Process& p, uint64_t name, uint64_t flags);
uint64_t sys_fallocate(Process& p, uint64_t fd, uint64_t mode, uint64_t offset, uint64_t length);
uint64_t sys_openat(Process& p, UserArch arch, uint64_t dirfd, uint64_t path, uint64_t flags);
uint64_t sys_read(Process& p, uint64_t fd, uint64_t buffer, uint64_t count);
uint64_t sys_write(Process& p, uint64_t fd, uint64_t buffer, uint64_t count);
uint64_t sys_pread(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, uint64_t offset);
uint64_t sys_pwrite(Process& p, uint64_t fd, uint64_t buffer, uint64_t count, uint64_t offset);
uint64_t sys_readv(Process& p, uint64_t fd, uint64_t iov, uint64_t count);
uint64_t sys_writev(Process& p, uint64_t fd, uint64_t iov, uint64_t count);
uint64_t sys_lseek(Process& p, uint64_t fd, uint64_t offset, uint64_t whence);
uint64_t sys_fstat(Process& p, UserArch arch, uint64_t fd, uint64_t buffer);
uint64_t sys_statat(Process& p, UserArch arch, uint64_t dirfd, uint64_t path, uint64_t buffer, uint64_t flags);
uint64_t sys_statx(Process& p, uint64_t dirfd, uint64_t path, uint64_t flags, uint64_t mask, uint64_t buffer);
uint64_t sys_getdents64(Process& p, uint64_t fd, uint64_t buffer, uint64_t count);
uint64_t sys_mkdirat(Process& p, uint64_t dirfd, uint64_t path);
uint64_t sys_unlinkat(Process& p, uint64_t dirfd, uint64_t path, uint64_t flags);
uint64_t sys_mknodat(Process& p, uint64_t dirfd, uint64_t path, uint64_t mode, uint64_t device);      // (mknod(path, mode, dev): at AT_FDCWD)
// (renameat2's flags: RENAME_NOREPLACE; the others are EINVAL)
uint64_t sys_renameat(Process& p, uint64_t old_dirfd, uint64_t old_path, uint64_t new_dirfd, uint64_t new_path, uint64_t flags = 0);
uint64_t sys_getdents(Process& p, uint64_t fd, uint64_t buffer, uint64_t count);      // (the layout before getdents64: x86-64 only)
// symlinkat(target, newdirfd, linkpath) (symlink(target, linkpath): at AT_FDCWD). EPERM on a file system without symbolic links.
uint64_t sys_symlinkat(Process& p, uint64_t target, uint64_t new_dirfd, uint64_t link_path);
uint64_t sys_openat2(Process& p, UserArch arch, uint64_t dirfd, uint64_t path, uint64_t how, uint64_t size);
uint64_t sys_close_range(Process& p, uint64_t first, uint64_t last, uint64_t flags);
// preadv, pwritev, preadv2 and pwritev2.
uint64_t sys_vector_at(Process& p, uint64_t fd, uint64_t iov, uint64_t count, uint64_t offset, uint64_t flags, bool write, bool version2);
uint64_t sys_sendfile(Process& p, uint64_t out_fd, uint64_t in_fd, uint64_t offset_at, uint64_t count);
uint64_t sys_copy_file_range(Process& p, uint64_t in_fd, uint64_t in_offset_at, uint64_t out_fd, uint64_t out_offset_at, uint64_t count, uint64_t flags);
// readahead, fadvise64, sync_file_range (needs_file) and syncfs: 0 for a descriptor they apply to.
uint64_t sys_file_advice(Process& p, uint64_t fd, bool needs_file);
uint64_t sys_getcwd(Process& p, uint64_t buffer, uint64_t size);
uint64_t sys_chdir(Process& p, uint64_t path);
uint64_t sys_fchdir(Process& p, uint64_t fd);
uint64_t sys_faccessat(Process& p, uint64_t dirfd, uint64_t path, uint64_t mode);
uint64_t sys_truncate(Process& p, uint64_t path, uint64_t length);
uint64_t sys_ftruncate(Process& p, uint64_t fd, uint64_t length);
uint64_t sys_fsync(Process& p, uint64_t fd);
// statfs(path, buf) and fstatfs(fd, buf): the volume a file is on (its kind, its size and what is free of it), as the 120-byte struct statfs of the 64-bit ABIs.
uint64_t sys_statfs(Process& p, uint64_t path, uint64_t buffer);
uint64_t sys_fstatfs(Process& p, uint64_t fd, uint64_t buffer);
// linkat(olddirfd, oldpath, newdirfd, newpath, flags): another name for a file (link(old, new): both at AT_FDCWD, no flags). EPERM on a file system without hard links.
uint64_t sys_linkat(Process& p, uint64_t old_dirfd, uint64_t old_path, uint64_t new_dirfd, uint64_t new_path, uint64_t flags);
// flock(fd, operation): an advisory lock on the whole file, shared or exclusive, that belongs to the open file (its duplicates share it) and goes with its last descriptor.
// Kept in the system's table of file locks, so every process sees it.
uint64_t sys_flock(Process& p, uint64_t fd, uint64_t operation);
uint64_t sys_dup(Process& p, uint64_t fd);
uint64_t sys_dup3(Process& p, uint64_t old_fd, uint64_t new_fd, uint64_t flags);
uint64_t sys_fcntl(Process& p, uint64_t fd, uint64_t command, uint64_t argument);
// The cleaned virtual path a program names with (dirfd, path) (/proc/self/exe and the like replaced by what they lead to). 0, or -errno.
// LinuxNetworkFiles.cpp: if `virtual_path` is one of the files a C library finds hosts by name with (/etc/resolv.conf, hosts, host.conf, nsswitch.conf, services,
// protocols) and it is not there, it is written; a resolv.conf written this way is kept in step with the network configuration's DNS servers.
void provide_network_file(Process& p, StringView virtual_path);
int64_t resolve_user_path(Process& p, uint64_t dirfd, uint64_t path, bool allow_empty, String* virtual_path);
// readlink: symbolic links of the file tree, and /proc/self/exe, /proc/self/cwd, /proc/self/root and /proc/self/fd/<n> (also by the process's number).
uint64_t sys_readlinkat(Process& p, uint64_t dirfd, uint64_t path, uint64_t buffer, uint64_t size);
uint64_t sys_ioctl(Process& p, uint64_t fd, uint64_t request, uint64_t argument);

// The D3DKMT services behind /dev/dxg (src/Process/DxgDevice.h): runs service `service` (an NtGdiDdDDI* number) for the process with its parameter block at `params` and
// stores its NTSTATUS. False if `service` is not a D3DKMT service. win32k's Direct3D layer installs it (install_dxg); without one, ioctl on /dev/dxg answers ENODEV.
using DxgServiceHandler = bool (*)(Process& process, uint32_t service, uint64_t params, uint32_t* status);
void set_dxg_service_handler(DxgServiceHandler handler);
// The GPU images of /dev/dxg (TCOS_DXG_IOCTL_EXPORT / IMPORT, DxgBufferFile.hpp), by the same layer: an export of allocation `allocation` of the process (with
// its memory's size), and a handle of the process on `device` for an export. Both store the NTSTATUS; false when there is no Direct3D layer.
struct DxgImported {
  uint32_t allocation = 0, width = 0, height = 0, format = 0, pitch = 0;
};
using DxgExportHandler = bool (*)(Process& process, uint32_t allocation, SharedPointer<dxgk::ExportedAllocation>* out, uint64_t* bytes, uint32_t* status);
using DxgImportHandler = bool (*)(Process& process, uint32_t device, const dxgk::ExportedAllocation& exported, DxgImported* out, uint32_t* status);
void set_dxg_buffer_handlers(DxgExportHandler export_handler, DxgImportHandler import_handler);
// Fences as descriptors (TCOS_DXG_IOCTL_EXPORT_SYNC / IMPORT_SYNC), by the same layer.
using DxgExportSyncHandler = bool (*)(Process& process, uint32_t sync, SharedPointer<dxgk::ExportedSync>* out, uint32_t* status);
using DxgImportSyncHandler = bool (*)(Process& process, uint32_t device, const dxgk::ExportedSync& exported, uint32_t* sync, uint32_t* status);
void set_dxg_sync_handlers(DxgExportSyncHandler export_handler, DxgImportSyncHandler import_handler);
// The kernel's OpenGL behind /dev/dxg (TCOS_DXG_IOCTL_GL): runs the request at `request` (src/Process/WindowsOpenGl.hpp's layout) and answers its NTSTATUS. The kernel's
// OpenGL installs it (opengl::install_linux_gl); without one the ioctl answers ENODEV.
using GlRequestHandler = uint32_t (*)(Process& process, uint64_t request);
void set_gl_request_handler(GlRequestHandler handler);

// Read-write memory in a Linux process for the kernel's own services (a string or a mapped buffer handed to the program), where mmap would put it; 0 if there is none.
// Freed with unmap_user_memory and the same size.
uint64_t map_user_memory(Process& process, uint64_t bytes);
void unmap_user_memory(Process& process, uint64_t address, uint64_t bytes);

// The errno (as a result register value, -errno) for a file system status.
uint64_t errno_of_status(filesystem::Status status);

}  // namespace process::linuxabi
