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

// What every NvTuring host test shares: the CHECK macro and the end-of-test report.
#pragma once
#include <stdio.h>
#include <stdint.h>

namespace nvturingtest {

inline int g_failed = 0;

inline int report(const char* name) {
  if (g_failed == 0) {
    printf("%s: all passed\n", name);
    return 0;
  }
  printf("%s: %d failed\n", name, g_failed);
  return 1;
}

}  // namespace nvturingtest

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      ++nvturingtest::g_failed;                                         \
    }                                                                   \
  } while (0)
