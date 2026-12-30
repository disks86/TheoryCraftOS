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

// NvTegraGpuDeviceTest where no thread can be started (tests/KernelStubs.cpp): the deferred interrupt work and the scaling period run from
// NvTegraGpuDevice::poll(). The cases are those of NvTegraGpuDeviceTest.cpp.
//
// Run: tests/run_host_tests.sh NvTegraGpuDevicePumpTest
#define NV_TEGRA_GPU_TEST_NAME "NvTegraGpuDevicePumpTest"
#include "NvTegraGpuDeviceTest.cpp"
