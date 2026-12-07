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
#include "Executable/PeFile.hpp"
#include "Process/Process.hpp"
#include "Process/Objects.hpp"
#include "Process/Syscall.hpp"

// The NT services for synchronization objects, waiting and handle duplication (WindowsSyscalls.cpp maps service numbers to these). Each returns an NTSTATUS.
namespace process::windowsabi {

// Unmaps the view (or image) that starts at `address` in the address space of `target`.
uint32_t unmap_view_in(Process& target, uint64_t address);
// The NTSTATUS the headers of a file call for when it is no image (STATUS_INVALID_IMAGE_NOT_MZ, _NE_FORMAT, _PROTECT ...); 0 if they look like a PE file.
uint32_t image_header_status(ConstByteView file);
// The same, one step further: the status NtCreateSection(SEC_IMAGE) answers (0: an image this CPU can map; `pe` is parsed).
uint32_t image_section_status(ConstByteView file, exe::PeFile& pe);
// A view of the (not image) section `id` in `target` (`type`: the allocation type's MEM_TOP_DOWN and MEM_RESERVE); and a handle for an object the caller already holds a reference for (kind and token as in the descriptor table).
uint32_t map_view_in(Process& target, uint32_t id, uint64_t offset, uint64_t* base_in_out, uint64_t* view_in_out, uint32_t view_page, uint32_t type = 0, uint64_t high = 0,
                     uint64_t low = 0, uint64_t loaded_base = 0);
// A read-write view of the section `handle` names (of `p`), from `offset` (any byte; the view begins on the page below it) and at least `bytes` long: *view_base is
// where the view begins (unmap_view_in takes it), *address where the byte at `offset` is. For a DIB section made on a section (CreateDIBSection's hSection).
uint32_t map_section_handle(Process& p, uint64_t handle, uint64_t offset, uint64_t bytes, uint64_t* view_base, uint64_t* address);
// RemoteOp::TakeHandle in the program that owns the handle op.address: its kind, token and denied rights come back in op.type, op.argument and op.protect, and the copy
// is counted (op.suspended: the handle is closed after, DUPLICATE_CLOSE_SOURCE).
uint32_t take_object_handle_from(Process& source, IProcessRuntime::RemoteOp& op);
uint32_t give_object_handle_in(Process& target, uint32_t kind, uint64_t token, uint32_t denied, bool inherit, uint64_t* handle, const SharedPointer<OpenObject>& object = SharedPointer<OpenObject>());

// Ports (WindowsPorts.cpp): make a named port object (a handle is written to handle_at; *id is its object), find one by the UNICODE_STRING at `unicode_name` (a reference is taken), give the
// process a handle for an object it holds a reference of (the reference goes to the handle, or is given up on failure), the object of a port handle, and make an unnamed port.
uint32_t port_create_object(Process& p, uint64_t handle_at, uint64_t attributes, uint32_t* id);
uint32_t port_find_by_name(Process& p, uint64_t unicode_name, uint32_t* id);
uint32_t port_give_handle(Process& p, uint32_t id, uint64_t handle_at);
uint32_t port_object_of(Process& p, uint64_t handle, uint32_t* id);
uint32_t port_make_anonymous(uint32_t* id);

// The checks the object manager makes of an OBJECT_ATTRIBUTES before a file of a device (a pipe, a mailslot) is made by name: no attributes or a Length other than
// sizeof(OBJECT_ATTRIBUTES) (STATUS_INVALID_PARAMETER), no name (STATUS_OBJECT_NAME_INVALID below a root, else STATUS_OBJECT_PATH_SYNTAX_BAD), an odd or too long name
// (STATUS_OBJECT_NAME_INVALID), a root that is no handle (STATUS_INVALID_HANDLE), an empty or relative name without a root (STATUS_OBJECT_PATH_SYNTAX_BAD). 0 if they pass.
uint32_t check_file_object_attributes(Process& p, uint64_t attributes);
// What the object namespace has at an absolute name (the walk of ObjectPath.hpp, links followed): the NTSTATUS of the walk (0, or why it failed) and the kind of
// entry at its end (None: the name is free). For the parse of a name that does not belong to the object manager's own objects (a registry key outside \REGISTRY).
uint32_t object_namespace_kind(StringView path, bool case_insensitive, objpath::EntryKind* kind, uint8_t* object_kind);
// The object a file open names when its name is the object manager's (below a RootDirectory handle of an object directory, or an absolute name the file systems do not
// take): the walk of ObjectPath.hpp, links followed. 0 and the absolute name of the device it ends at (\Device\Null ...); STATUS_OBJECT_TYPE_MISMATCH when it ends at
// a directory, a link or an object that is no file; the walk's status (STATUS_OBJECT_NAME_INVALID for a trailing backslash, ..._NOT_FOUND) when it fails.
uint32_t file_object_in_namespace(Process& p, uint64_t attributes, String* device);
// Whether `handle` is one of win32k's window station or desktop handles in `p` (they live in win32k's own table, not among the descriptors): a file service given one
// answers STATUS_OBJECT_TYPE_MISMATCH, as for any handle of an object that is no file.
bool is_window_station_handle(Process& p, uint64_t handle);

uint32_t nt_create_event(Process& p, const SyscallRequest& r);
uint32_t nt_open_event(Process& p, const SyscallRequest& r);
uint32_t nt_set_event(Process& p, const SyscallRequest& r);
uint32_t nt_reset_event(Process& p, const SyscallRequest& r);
uint32_t nt_pulse_event(Process& p, const SyscallRequest& r);
uint32_t nt_create_mutant(Process& p, const SyscallRequest& r);
uint32_t nt_open_mutant(Process& p, const SyscallRequest& r);
uint32_t nt_release_mutant(Process& p, const SyscallRequest& r);
uint32_t nt_create_semaphore(Process& p, const SyscallRequest& r);
uint32_t nt_open_semaphore(Process& p, const SyscallRequest& r);
uint32_t nt_release_semaphore(Process& p, const SyscallRequest& r);
// NtWaitForSingleObject(Handle, Alertable, PLARGE_INTEGER Timeout) and NtWaitForMultipleObjects(Count, Handles, WaitType, Alertable, Timeout): threads, events, mutexes and
// semaphores, of this process or shared with others.
uint32_t nt_wait_for_single_object(Process& p, const SyscallRequest& r);
uint32_t nt_wait_for_multiple_objects(Process& p, const SyscallRequest& r);
uint32_t nt_create_job_object(Process& p, const SyscallRequest& r);
uint32_t nt_create_debug_object(Process& p, const SyscallRequest& r);
uint32_t nt_open_job_object(Process& p, const SyscallRequest& r);
uint32_t nt_allocate_reserve_object(Process& p, const SyscallRequest& r);
uint32_t reserve_take_handle(Process& p, uint64_t handle, uint32_t* id);
void reserve_give_back(uint32_t id);
uint32_t nt_create_keyed_event(Process& p, const SyscallRequest& r);
uint32_t nt_open_keyed_event(Process& p, const SyscallRequest& r);
uint32_t nt_create_io_completion(Process& p, const SyscallRequest& r);
uint32_t nt_create_directory_object(Process& p, const SyscallRequest& r);
uint32_t nt_open_directory_object(Process& p, const SyscallRequest& r);
uint32_t nt_query_directory_object(Process& p, const SyscallRequest& r);
uint32_t nt_create_symbolic_link_object(Process& p, const SyscallRequest& r);
uint32_t nt_open_symbolic_link_object(Process& p, const SyscallRequest& r);
uint32_t nt_query_symbolic_link_object(Process& p, const SyscallRequest& r);
uint32_t nt_open_io_completion(Process& p, const SyscallRequest& r);
// Sections: NtCreateSection, NtOpenSection, NtMapViewOfSection, NtUnmapViewOfSection, NtFlushVirtualMemory.
uint32_t nt_create_section(Process& p, const SyscallRequest& r);
uint32_t nt_query_section(Process& p, const SyscallRequest& r);
uint32_t nt_open_section(Process& p, const SyscallRequest& r);
uint32_t nt_map_view_of_section(Process& p, const SyscallRequest& r);
uint32_t nt_map_view_of_section_ex(Process& p, const SyscallRequest& r);
uint32_t nt_unmap_view_of_section(Process& p, const SyscallRequest& r);
uint32_t nt_are_mapped_files_the_same(Process& p, const SyscallRequest& r);
uint32_t nt_flush_virtual_memory(Process& p, const SyscallRequest& r);
// NtQueryObject(Handle, Class, Buffer, Length, ReturnLength) and NtSetInformationObject(Handle, Class, Buffer, Length): basic information, the type name and the
// handle flags (inherit, protect from close).
uint32_t nt_query_object(Process& p, const SyscallRequest& r);
// The access rights the handle in `slot` holds (what NtQueryObject's basic information and SystemHandleInformation report).
uint32_t handle_granted_access(Process& p, uint64_t slot);
uint32_t nt_set_information_object(Process& p, const SyscallRequest& r);
// NtCompareObjects(First, Second): STATUS_SUCCESS if the two handles are of the same object, STATUS_NOT_SAME_OBJECT if not.
uint32_t nt_compare_objects(Process& p, const SyscallRequest& r);
// NtSignalAndWaitForSingleObject(SignalHandle, WaitHandle, Alertable, Timeout).
uint32_t nt_signal_and_wait(Process& p, const SyscallRequest& r);
// Waitable timers: NtCreateTimer, NtOpenTimer, NtSetTimer (an APC routine runs in the thread that set the timer, while it waits alertably), NtCancelTimer, NtQueryTimer.
uint32_t nt_create_timer(Process& p, const SyscallRequest& r);
uint32_t nt_open_timer(Process& p, const SyscallRequest& r);
uint32_t nt_set_timer(Process& p, const SyscallRequest& r);
uint32_t nt_cancel_timer(Process& p, const SyscallRequest& r);
uint32_t nt_query_timer(Process& p, const SyscallRequest& r);
// NtDelayExecution of a program with threads: a wait for nothing that ends after `nanoseconds` (STATUS_SUCCESS), or early when the thread or its program is
// told to end (also by its job). Alertable, it also ends with STATUS_USER_APC (0xC0) when an APC is queued for the thread, or STATUS_ALERTED.
uint32_t delay_execution(Process& p, uint64_t nanoseconds, bool alertable);
// NtAlertThreadByThreadId(ThreadId) and NtWaitForAlertByThreadId(Address, PLARGE_INTEGER Timeout): the park/unpark pair that WaitOnAddress and the user-mode locks are made of.
// An alert that arrives before the wait is kept, so the wait ends at once; a wait ends with STATUS_ALERTED (0x101) or STATUS_TIMEOUT.
uint32_t nt_alert_thread_by_thread_id(Process& p, const SyscallRequest& r);
uint32_t nt_wait_for_alert_by_thread_id(Process& p, const SyscallRequest& r);
// NtDuplicateObject(SourceProcess, SourceHandle, TargetProcess, PHANDLE Target, Access, Attributes, Options): within the calling process.
uint32_t nt_duplicate_object(Process& p, const SyscallRequest& r);

// --- Objects with a payload, for win32k's Direct3D shares (ObjectKind::DxgSharedResource / DxgSharedSync: D3DKMTShareObjects and the *FromNtHandle / *FromName calls).
// `attributes` is an OBJECT_ATTRIBUTES of the x64 layout (0 or no name: an object nobody can open by name), its name walked as NtCreateEvent walks one; `desired` the rights
// the new handle holds (generic ones mapped; 0 for a creator: all of them), written to *handle_at (8 bytes). An existing object of the name is STATUS_OBJECT_NAME_COLLISION.
uint32_t create_payload_object(Process& p, ObjectKind kind, uint64_t attributes, uint32_t desired, SharedPointer<ObjectPayload> payload, uint64_t handle_at);
// A new handle to the object of `kind` named by `attributes`: STATUS_OBJECT_NAME_NOT_FOUND, STATUS_OBJECT_TYPE_MISMATCH (another kind of object has the name) ...
uint32_t open_payload_object(Process& p, ObjectKind kind, uint64_t attributes, uint32_t desired, uint64_t handle_at);
// The payload of the object `handle` names: STATUS_INVALID_HANDLE, STATUS_OBJECT_TYPE_MISMATCH (a handle of another kind), STATUS_ACCESS_DENIED (the handle does not hold
// `rights`, specific rights of the kind's mapping), or 0 and *out.
uint32_t payload_of_handle(Process& p, uint64_t handle, ObjectKind kind, uint32_t rights, SharedPointer<ObjectPayload>* out);

}  // namespace process::windowsabi
