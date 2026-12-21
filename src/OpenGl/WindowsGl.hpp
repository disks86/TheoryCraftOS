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

// Connects the kernel's OpenGL to the D3DKMT services (src/Process/Win32k/Dxg): the OpenGL client hint, the GL escapes and submissions, and the dxg-worker
// running the queued streams (src/OpenGl/GlTransport.h, docs/OpenGLOnDxgkrnl.md section 1). opengl32.dll and libEGL reach it through gdi32 / /dev/dxg.
#pragma once
#include "OpenGl/GlService.hpp"

namespace opengl {

// Makes `service` the system's OpenGL and connects it to the Direct3D layer (win32k's D3DKMT services and dxgkrnl's GL submissions). A process's contexts
// and surfaces go when it ends.
void install_gl_dxg(GlService& service);
// Who ran the programs' command streams so far: the dxg-worker (`handed_over`), or the program's own call (`waited_for`, which counts the next ones too).
// (`queue_full`: streams whose submission the queue refused and that ran in the call; the same as waited_for from there on.)
struct GlWorkCounts { uint64_t handed_over = 0, queue_full = 0, waited_for = 0; };
GlWorkCounts gl_work_counts();
// A process has ended: the service drops its contexts and surfaces (registered as a win32k exit hook, after the kernel has closed the process).
void gl_process_exited(uint64_t pid);

}  // namespace opengl
