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

// Connects the kernel's OpenGL to Windows programs (NtTcosOpenGl) and Linux programs (/dev/dxg's TCOS_DXG_IOCTL_GL), one request layout for both
// (src/Process/WindowsOpenGl.hpp).
#pragma once
#include "OpenGl/GlService.hpp"
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"

namespace opengl {

uint32_t windows_gl_service(process::Process& p, const process::SyscallRequest& r);
// Runs the request at `request` for the process: memory handed to a Linux program comes from its mmap area, and a Linux window is never shown by the kernel.
uint32_t gl_request(process::Process& p, uint64_t request, bool linux_process);
// Makes `service` the system's OpenGL and the one Windows programs reach.
void install_windows_gl(GlService& service);
// Who ran the programs' command streams so far: the worker (`handed_over`), or the program's own call - because it waited for the stream (`waited_for`, which
// counts the next ones too) or because the worker's queue was full (`queue_full`).
struct GlWorkCounts { uint64_t handed_over = 0, queue_full = 0, waited_for = 0; };
GlWorkCounts gl_work_counts();
// A process has ended: the streams it handed to the worker go, and the service drops its contexts and surfaces.
void gl_process_exited(uint64_t pid);
// Makes `service` the system's OpenGL and the one Linux programs reach.
void install_linux_gl(GlService& service);

}  // namespace opengl
