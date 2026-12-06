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
#include "Process/Syscall.hpp"
#include "Utility/ArrayView.hpp"

// The NT services that describe the machine (WindowsSyscalls.cpp maps service numbers to these). Each returns an NTSTATUS.
namespace process::windowsabi {

// NtQuerySystemInformation(Class, Buffer, Length, ReturnLength): the machine (basic, processor, performance, time of day, processor times, the logical processors, the
// NUMA map, firmware tables, the processor's name and features), the programs and their threads, the open handles of every program, the kernel's modules, and the
// figures of the kernel debugger, the registry quota, time adjustment and leap seconds.
uint32_t nt_query_system_information(Process& p, const SyscallRequest& r);
// NtQuerySystemInformationEx(Class, Input, InputLength, Buffer, Length, ReturnLength): the logical processors (107), the CPU sets (175), the machines a process can be
// (181, 230) and the idle cycles of a processor group (83), else as NtQuerySystemInformation.
uint32_t nt_query_system_information_ex(Process& p, const SyscallRequest& r);
// NtSetSystemInformation(Class, Buffer, Length): the buffer's size is checked first (SystemTimeAdjustmentInformation: a SYSTEM_TIME_ADJUSTMENT); a program holds none of the
// privileges a change of the system's settings needs (SeSystemtimePrivilege, SeLoadDriverPrivilege, ...), so a well-formed request is STATUS_PRIVILEGE_NOT_HELD.
uint32_t nt_set_system_information(Process& p, const SyscallRequest& r);

// The open handles of a program as SystemHandleInformation lists them: kHandleRecordBytes each (the handle value and the access it holds, 4 bytes each; the object
// type number; the attributes OBJ_PROTECT_CLOSE (1) and OBJ_INHERIT (2); two zero bytes), as many as fit in `out`. Returns how many handles the program has
// (RemoteOp::Handles runs this in the program asked about).
constexpr uint32_t kHandleRecordBytes = 12;
uint32_t handle_records(Process& p, ByteView out);

// NtShutdownSystem(SHUTDOWN_ACTION): 0 shut down, 1 restart, 2 power off. The calling thread needs SeShutdownPrivilege enabled. The request is kept for the desktop's loop, which
// closes everything down in order and then resets the machine (take_system_shutdown).
uint32_t nt_shutdown_system(Process& p, const SyscallRequest& r);
// True once if a program asked for the system to shut down; *restart says whether it should come back up.
bool take_system_shutdown(bool* restart);

}  // namespace process::windowsabi
