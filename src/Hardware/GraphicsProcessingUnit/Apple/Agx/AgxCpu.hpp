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

// What the AGX unit needs from the CPU it runs on: the outer-shareable TLB maintenance of 9.1.4 (the GPU's UAT walks the same tables
// format, and the CPU broadcasts the invalidations) and the system counter CNTPCT_EL0 that GET_TIME reports (17.2: 24 MHz on these SoCs).
//
// agx_cpu() is defined in AgxCpu.cpp, built into the AArch64 kernel only. A host test of the registration links its own definition, which
// hands out recording fakes: the same factory then runs unchanged on the host.
#pragma once
#include "AgxDevice.hpp"
#include "AgxUat.hpp"

namespace hardware::agx {

struct AgxCpu {
  IAgxTlb* tlb = nullptr;
  IAgxCounter* counter = nullptr;
};

// The CPU's TLB and counter; both live for the life of the system.
AgxCpu agx_cpu();

}  // namespace hardware::agx
