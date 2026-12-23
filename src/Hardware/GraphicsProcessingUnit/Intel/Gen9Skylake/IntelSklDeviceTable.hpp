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

// The Gen9 and Gen9.5 device IDs of docs/Hardware/Intel/Gen9Skylake.md section 1.1, generated from that table by generate_tables.py
// beside this file (do not edit). Sorted by ID for a binary search. The GT size follows the section's resolution of the reference
// trees' differences: 0x1913, 0x1915 and 0x1917 are GT1.5, 0x192A is GT4; Whiskey Lake and Amber Lake 0x87CA are Coffee Lake, Amber Lake
// 0x591C/0x87C0 Kaby Lake.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"

namespace hardware::intel_skl {

// The GT configurations of section 3.3 (slices x subslices x EUs per subslice as designed; the fuses give the real counts).
enum class GtSize : uint8_t { Gt1, Gt1_5, Gt2, Gt3, Gt4, Lp3x6, Lp2x6 };

struct DeviceEntry {
  uint16_t device_id;
  intel_mem::Platform platform;
  GtSize gt;
  const char* label;   // the platform column of 1.1 ("SKL GT2", "APL 3", "WHL GT1", ...)
  const char* name;    // the marketing name
};

inline constexpr DeviceEntry kDeviceTable[] = {
    {0x0A84, intel_mem::Platform::Broxton, GtSize::Lp3x6, "BXT 3", "Intel(R) HD Graphics"},
    {0x1902, intel_mem::Platform::Skylake, GtSize::Gt1, "SKL GT1", "Intel(R) HD Graphics 510"},
    {0x1906, intel_mem::Platform::Skylake, GtSize::Gt1, "SKL GT1", "Intel(R) HD Graphics 510"},
    {0x190A, intel_mem::Platform::Skylake, GtSize::Gt1, "SKL GT1", "Intel(R) HD Graphics"},
    {0x190B, intel_mem::Platform::Skylake, GtSize::Gt1, "SKL GT1", "Intel(R) HD Graphics 510"},
    {0x190E, intel_mem::Platform::Skylake, GtSize::Gt1, "SKL GT1", "Intel(R) HD Graphics"},
    {0x1912, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics 530"},
    {0x1913, intel_mem::Platform::Skylake, GtSize::Gt1_5, "SKL GT2F", "Intel(R) HD Graphics"},
    {0x1915, intel_mem::Platform::Skylake, GtSize::Gt1_5, "SKL GT2F", "Intel(R) HD Graphics"},
    {0x1916, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics 520"},
    {0x1917, intel_mem::Platform::Skylake, GtSize::Gt1_5, "SKL GT2F", "Intel(R) HD Graphics"},
    {0x191A, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics"},
    {0x191B, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics 530"},
    {0x191D, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics P530"},
    {0x191E, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics 515"},
    {0x1921, intel_mem::Platform::Skylake, GtSize::Gt2, "SKL GT2", "Intel(R) HD Graphics 520"},
    {0x1923, intel_mem::Platform::Skylake, GtSize::Gt3, "SKL GT3", "Intel(R) HD Graphics 535"},
    {0x1926, intel_mem::Platform::Skylake, GtSize::Gt3, "SKL GT3", "Intel(R) Iris(R) Graphics 540"},
    {0x1927, intel_mem::Platform::Skylake, GtSize::Gt3, "SKL GT3", "Intel(R) Iris(R) Graphics 550"},
    {0x192A, intel_mem::Platform::Skylake, GtSize::Gt4, "SKL GT4", "Intel(R) HD Graphics"},
    {0x192B, intel_mem::Platform::Skylake, GtSize::Gt3, "SKL GT3", "Intel(R) Iris(R) Graphics 555"},
    {0x192D, intel_mem::Platform::Skylake, GtSize::Gt3, "SKL GT3", "Intel(R) Iris(R) Graphics P555"},
    {0x1932, intel_mem::Platform::Skylake, GtSize::Gt4, "SKL GT4", "Intel(R) Iris(R) Pro Graphics 580"},
    {0x193A, intel_mem::Platform::Skylake, GtSize::Gt4, "SKL GT4", "Intel(R) Iris(R) Pro Graphics P580"},
    {0x193B, intel_mem::Platform::Skylake, GtSize::Gt4, "SKL GT4", "Intel(R) Iris(R) Pro Graphics 580"},
    {0x193D, intel_mem::Platform::Skylake, GtSize::Gt4, "SKL GT4", "Intel(R) Iris(R) Pro Graphics P580"},
    {0x1A84, intel_mem::Platform::Broxton, GtSize::Lp3x6, "BXT 3", "Intel(R) HD Graphics"},
    {0x1A85, intel_mem::Platform::Broxton, GtSize::Lp2x6, "BXT 2", "Intel(R) HD Graphics"},
    {0x3184, intel_mem::Platform::Geminilake, GtSize::Lp3x6, "GLK 3", "Intel(R) UHD Graphics 605"},
    {0x3185, intel_mem::Platform::Geminilake, GtSize::Lp2x6, "GLK 2", "Intel(R) UHD Graphics 600"},
    {0x3E90, intel_mem::Platform::CoffeeLake, GtSize::Gt1, "CFL GT1", "Intel(R) UHD Graphics 610"},
    {0x3E91, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics 630"},
    {0x3E92, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics 630"},
    {0x3E93, intel_mem::Platform::CoffeeLake, GtSize::Gt1, "CFL GT1", "Intel(R) UHD Graphics 610"},
    {0x3E94, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics P630"},
    {0x3E96, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics P630"},
    {0x3E98, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics 630"},
    {0x3E99, intel_mem::Platform::CoffeeLake, GtSize::Gt1, "CFL GT1", "Intel(R) UHD Graphics 610"},
    {0x3E9A, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics P630"},
    {0x3E9B, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics 630"},
    {0x3E9C, intel_mem::Platform::CoffeeLake, GtSize::Gt1, "CFL GT1", "Intel(R) UHD Graphics 610"},
    {0x3EA0, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "WHL GT2", "Intel(R) UHD Graphics 620"},
    {0x3EA1, intel_mem::Platform::CoffeeLake, GtSize::Gt1, "WHL GT1", "Intel(R) UHD Graphics 610"},
    {0x3EA2, intel_mem::Platform::CoffeeLake, GtSize::Gt3, "WHL GT3", "Intel(R) UHD Graphics"},
    {0x3EA3, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "WHL GT2", "Intel(R) UHD Graphics"},
    {0x3EA4, intel_mem::Platform::CoffeeLake, GtSize::Gt1, "WHL GT1", "Intel(R) UHD Graphics"},
    {0x3EA5, intel_mem::Platform::CoffeeLake, GtSize::Gt3, "CFL GT3", "Intel(R) Iris(R) Plus Graphics 655"},
    {0x3EA6, intel_mem::Platform::CoffeeLake, GtSize::Gt3, "CFL GT3", "Intel(R) Iris(R) Plus Graphics 645"},
    {0x3EA7, intel_mem::Platform::CoffeeLake, GtSize::Gt3, "CFL GT3", "Intel(R) HD Graphics"},
    {0x3EA8, intel_mem::Platform::CoffeeLake, GtSize::Gt3, "CFL GT3", "Intel(R) Iris(R) Plus Graphics 655"},
    {0x3EA9, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "CFL GT2", "Intel(R) UHD Graphics 620"},
    {0x5902, intel_mem::Platform::KabyLake, GtSize::Gt1, "KBL GT1", "Intel(R) HD Graphics 610"},
    {0x5906, intel_mem::Platform::KabyLake, GtSize::Gt1, "KBL GT1", "Intel(R) HD Graphics 610"},
    {0x5908, intel_mem::Platform::KabyLake, GtSize::Gt1, "KBL GT1", "Intel(R) HD Graphics"},
    {0x590A, intel_mem::Platform::KabyLake, GtSize::Gt1, "KBL GT1", "Intel(R) HD Graphics"},
    {0x590B, intel_mem::Platform::KabyLake, GtSize::Gt1, "KBL GT1", "Intel(R) HD Graphics 610"},
    {0x590E, intel_mem::Platform::KabyLake, GtSize::Gt1, "KBL GT1", "Intel(R) HD Graphics"},
    {0x5912, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) HD Graphics 630"},
    {0x5913, intel_mem::Platform::KabyLake, GtSize::Gt1_5, "KBL GT1.5", "Intel(R) HD Graphics"},
    {0x5915, intel_mem::Platform::KabyLake, GtSize::Gt1_5, "KBL GT1.5", "Intel(R) HD Graphics"},
    {0x5916, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) HD Graphics 620"},
    {0x5917, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) UHD Graphics 620"},
    {0x591A, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) HD Graphics P630"},
    {0x591B, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) HD Graphics 630"},
    {0x591C, intel_mem::Platform::KabyLake, GtSize::Gt2, "AML-KBL", "Intel(R) UHD Graphics 615"},
    {0x591D, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) HD Graphics P630"},
    {0x591E, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2", "Intel(R) HD Graphics 615"},
    {0x5921, intel_mem::Platform::KabyLake, GtSize::Gt2, "KBL GT2F", "Intel(R) HD Graphics 620"},
    {0x5923, intel_mem::Platform::KabyLake, GtSize::Gt3, "KBL GT3", "Intel(R) HD Graphics 635"},
    {0x5926, intel_mem::Platform::KabyLake, GtSize::Gt3, "KBL GT3", "Intel(R) Iris(R) Plus Graphics 640 (Kaby Lake GT3e)"},
    {0x5927, intel_mem::Platform::KabyLake, GtSize::Gt3, "KBL GT3", "Intel(R) Iris(R) Plus Graphics 650 (Kaby Lake GT3e)"},
    {0x593B, intel_mem::Platform::KabyLake, GtSize::Gt4, "KBL GT4", "Intel(R) HD Graphics"},
    {0x5A84, intel_mem::Platform::Broxton, GtSize::Lp3x6, "APL 3", "Intel(R) HD Graphics 505"},
    {0x5A85, intel_mem::Platform::Broxton, GtSize::Lp2x6, "APL 2", "Intel(R) HD Graphics 500"},
    {0x87C0, intel_mem::Platform::KabyLake, GtSize::Gt2, "AML-KBL", "Intel(R) UHD Graphics 617"},
    {0x87CA, intel_mem::Platform::CoffeeLake, GtSize::Gt2, "AML-CFL", "Intel(R) UHD Graphics"},
    {0x9B21, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9B41, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BA0, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9BA2, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9BA4, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9BA5, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics 610"},
    {0x9BA8, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics 610"},
    {0x9BAA, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9BAB, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9BAC, intel_mem::Platform::CometLake, GtSize::Gt1, "CML GT1", "Intel(R) UHD Graphics"},
    {0x9BC0, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BC2, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BC4, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BC5, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics 630"},
    {0x9BC6, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics P630"},
    {0x9BC8, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics 630"},
    {0x9BCA, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BCB, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BCC, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics"},
    {0x9BE6, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics P630"},
    {0x9BF6, intel_mem::Platform::CometLake, GtSize::Gt2, "CML GT2", "Intel(R) UHD Graphics P630"},
};
inline constexpr uint32_t kDeviceCount = sizeof(kDeviceTable) / sizeof(kDeviceTable[0]);
static_assert(kDeviceCount == 97);

}  // namespace hardware::intel_skl
