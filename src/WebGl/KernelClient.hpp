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

// Hooks through which a WebGL context gets its Dxgkrnl kernel-client process id (a reserved id below 2^32). The OS installs
// them when the Dxgkrnl kernel is up; host tests that compile the browser without Dxgkrnl leave them unset (no client).
#pragma once
#include <stdint.h>

namespace webgl {

using KernelClientOpen = bool (*)(uint64_t* pid);
using KernelClientClose = void (*)(uint64_t pid);

void set_kernel_client_hooks(KernelClientOpen open, KernelClientClose close);

// Returns the reserved process id of a new kernel client, or 0 when there is none (no kernel, or no free reserved id).
uint64_t open_kernel_client();
void close_kernel_client(uint64_t pid);

}  // namespace webgl
