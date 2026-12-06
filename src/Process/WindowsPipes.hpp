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
#include "Process/Process.hpp"
#include "Process/WindowsIo.hpp"
#include "Process/Syscall.hpp"

// Pipes: anonymous (CreatePipe) and named (\\.\pipe\name, CreateNamedPipe and CreateFile on it). A pipe handle is a descriptor of kind Pipe; reading, writing, FSCTLs and
// file information go through the usual file services, which hand the Pipe kind over to these functions. Each returns an NTSTATUS.
namespace process::windowsabi {

// NtCreatePipe(PHANDLE Read, PHANDLE Write, POBJECT_ATTRIBUTES (or 0; OBJ_INHERIT makes both handles inheritable), ULONG Size): an anonymous pipe. (Our own service: NT makes
// anonymous pipes out of a named pipe with a made-up name.)
uint32_t nt_create_pipe(Process& p, const SyscallRequest& r);
// NtCreateNamedPipeFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG ShareAccess, ULONG Disposition, ULONG Options, ULONG NamedPipeType,
// ULONG ReadMode, ULONG CompletionMode, ULONG MaximumInstances, ULONG InboundQuota, ULONG OutboundQuota, PLARGE_INTEGER DefaultTimeout): one instance of a named pipe;
// ShareAccess says the direction (FILE_SHARE_READ: the server writes, FILE_SHARE_WRITE: the server reads, both: duplex).
uint32_t nt_create_named_pipe_file(Process& p, const SyscallRequest& r);
// The name of the pipe a pipe handle is for, in UTF-8 and without the folder (empty for an anonymous pipe or the folder).
bool pipe_handle_name(Process& p, uint64_t slot, String* name);
// The NT name of a pipe handle as NtQueryObject(ObjectNameInformation) gives it: "\Device\NamedPipe\name", "\Device\NamedPipe\" for the folder, "\Device\NamedPipe"
// for the device. False for an anonymous pipe (it has no name) or when memory ran out.
bool pipe_object_name(Process& p, uint64_t slot, String* out);
// NtFsControlFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, FsControlCode, InputBuffer, InputBufferLength, OutputBuffer, OutputBufferLength): on a pipe,
// FSCTL_PIPE_LISTEN, _DISCONNECT, _PEEK, _WAIT and _TRANSCEIVE (a listen and a transceive on a handle opened for overlapped calls wait in the kernel as requests of the pipe).
uint32_t nt_fs_control_file(Process& p, const SyscallRequest& r);

// NtCancelSynchronousIoFile(ThreadHandle, IoRequestToCancel, IoStatusBlock): ends the call a thread waits in on a pipe (STATUS_NOT_FOUND if there is none).
uint32_t nt_cancel_synchronous_io_file(Process& p, const SyscallRequest& r);

// For the file services:
// A path like \??\pipe\name or \Device\NamedPipe\name opens a pipe (as a client) or the pipe folder: true if the name was one (*status and *handle are the answer).
bool pipe_open_by_name(Process& p, uint64_t object_attributes, uint32_t access, uint32_t options, uint32_t* status, uint64_t* handle);
// The same for an NT name already read (\Device\NamedPipe\x or \??\pipe\x: what a symbolic link leads to), `inherit` for OBJ_INHERIT.
bool pipe_open_by_nt_name(Process& p, StringView name, uint32_t access, uint32_t options, bool inherit, uint32_t* status, uint64_t* handle);
// NtReadFile / NtWriteFile on a pipe handle.
// With `call` a read or write on a handle opened for overlapped calls that cannot be answered at once is queued on the pipe as a request (IoRequest.hpp) and answers
// STATUS_PENDING; its outcome is applied to the program's memory by whoever of its threads next makes a call or wakes from a wait. `wait` (the library's Key 1) makes the call
// wait whatever the handle was opened for.
uint32_t pipe_io(Process& p, uint64_t slot, bool write, uint64_t status_block, uint64_t buffer, uint64_t length, bool wait = false, const IoCall* call = nullptr);
// The completion port a pipe handle's end is tied to, and tying it (NtSetInformationFile FileCompletionInformation); the FILE_SKIP_* flags.
bool pipe_handle_port(Process& p, uint64_t slot, uint32_t* port, uint64_t* key, uint32_t* flags);
uint32_t pipe_handle_set_port(Process& p, uint64_t slot, uint32_t port, uint64_t key);
uint32_t pipe_handle_set_flags(Process& p, uint64_t slot, uint32_t flags);
void pipe_handle_flags(Process& p, uint64_t slot, uint32_t* flags);
// Cancels the calls on the end of a handle (see ObjectManager::io_cancel_locked); how many ended.
uint32_t pipe_handle_cancel(Process& p, uint64_t slot, uint64_t thread, uint64_t status_block);
// PIPE_DISCONNECTED for a handle of a client whose server disconnected it (what the queries of the pipe answer then), else 0.
uint32_t pipe_client_state_status(Process& p, uint64_t slot);
// A call without an event of its own went through on the handle: the file object of its end is signalled (unless the handle keeps it from being).
void pipe_handle_signal(Process& p, uint64_t slot);
// A pipe handle of the process was closed and was its last to the end (`token` is the descriptor's): the calls the process still has pending on the end are cancelled.
void pipe_handle_closed(Process& p, uint64_t token);
// NtQueryInformationFile / NtSetInformationFile classes 23 (FilePipeInformation) and 24 (FilePipeLocalInformation) on a pipe handle.
uint32_t pipe_query_information(Process& p, uint64_t slot, uint32_t info_class, uint64_t status_block, uint64_t buffer, uint32_t length);
uint32_t pipe_set_information(Process& p, uint64_t slot, uint32_t info_class, uint64_t buffer, uint32_t length);
// NtFlushBuffersFile: waits until the other end has read everything.
uint32_t pipe_flush(Process& p, uint64_t slot);
// What closing, duplicating or inheriting a pipe handle does to the pipe's ends (the token is the descriptor's).
// A client end of a pipe whose server disconnected it is not signalled (the system lock held).
bool pipe_handle_gone_locked(Process& p, uint64_t slot);
void pipe_token_add(uint64_t token);
void pipe_token_release(uint64_t token);

}  // namespace process::windowsabi
