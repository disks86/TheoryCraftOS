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

#include "AgxCpu.hpp"

namespace hardware::agx {

#if defined(__aarch64__)
namespace {

// CNTPCT_EL0, the physical count (EL1 may read it). The isb keeps the read from being taken ahead of the instructions before it, so two
// reads in program order never go backwards.
class AgxSystemCounter final : public IAgxCounter {
 public:
  constexpr AgxSystemCounter() = default;
  uint64_t ticks() const override {
    uint64_t value = 0;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(value)::"memory");
    return value;
  }
};

// Neither holds state, so one of each serves every GPU (constant-initialized: no constructor runs at boot).
constinit AgxCpuTlb g_tlb;
constinit AgxSystemCounter g_counter;

}  // namespace

AgxCpu agx_cpu() { return AgxCpu{&g_tlb, &g_counter}; }
#else
#error "The AGX unit is built into the AArch64 kernel only (Driver.unit arch: aarch64); host tests define agx_cpu() themselves."
#endif

}  // namespace hardware::agx
