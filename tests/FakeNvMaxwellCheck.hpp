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

// What every NvMaxwell host test shares: the CHECK macro, the end-of-test report, a chip description by chipset number, and a BAR0
// model of the size of the real one.
#pragma once
#include <stdio.h>
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "RegisterModel.hpp"

namespace nvmaxtest {

inline int g_failed = 0;

inline int report(const char* name) {
  if (g_failed == 0) {
    printf("%s: all passed\n", name);
    return 0;
  }
  printf("%s: %d failed\n", name, g_failed);
  return 1;
}

constexpr uint32_t boot0(uint16_t chipset, uint8_t revision = 0xa1) { return (uint32_t{chipset} << 20) | revision; }

inline hardware::nv_maxwell::NvMaxwellChip chip(uint16_t chipset) {
  hardware::nv_maxwell::NvMaxwellChip c;
  if (!hardware::nv_maxwell::nvmaxwell_describe(boot0(chipset), &c)) {
    printf("test set-up: chipset 0x%x unknown\n", chipset);
    ++g_failed;
  }
  return c;
}

inline constexpr uint64_t kBar0Size = 16u << 20;   // section 4: 16 MiB

struct Bar0 : drivertest::RegisterModel {
  Bar0() : drivertest::RegisterModel("bar0", kBar0Size) {}
};

}  // namespace nvmaxtest

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      ++nvmaxtest::g_failed;                                            \
    }                                                                   \
  } while (0)

#define CHECK_EQ(a, b)                                                                                                          \
  do {                                                                                                                          \
    const auto check_a_ = (a);                                                                                                  \
    const auto check_b_ = (b);                                                                                                  \
    if (!(check_a_ == check_b_)) {                                                                                              \
      printf("FAILED %s:%d: %s == %s (0x%llx vs 0x%llx)\n", __FILE__, __LINE__, #a, #b, (unsigned long long)(check_a_),       \
             (unsigned long long)(check_b_));                                                                                   \
      ++nvmaxtest::g_failed;                                                                                                    \
    }                                                                                                                           \
  } while (0)
