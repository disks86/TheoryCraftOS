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

// Host test of Navi3x.md 15.6: the split timestamp reads (steady, a carry between the reads, a lost device, out of the BAR), the MES
// timer, the APU reference clock and the user-readable register list.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xClock.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSmuioBase = 0x16A00;   // a segment 1 base as IP discovery could report it

void test_timestamp() {
  RegisterModel mmio("smuio", 0x100000);
  const uint64_t upper = (uint64_t{kSmuioBase} + 0x30) * 4, lower = (uint64_t{kSmuioBase} + 0x31) * 4;
  mmio.poke(upper, 0x12);
  mmio.poke(lower, 0x34567890);
  CHECK(read_gpu_timestamp(mmio, kSmuioBase).value_or(0) == 0x0000001234567890ull);
  CHECK(mmio.read_count(upper) == 2 && mmio.read_count(lower) == 1);
  // The counter carries between the first upper and the lower read: the lower half is read again.
  RegisterModel carry("smuio", 0x100000);
  carry.define(upper).script({0x12, 0x13});
  carry.define(lower).script({0xFFFFFFF0, 0x00000004});
  CHECK(read_gpu_timestamp(carry, kSmuioBase).value_or(0) == 0x0000001300000004ull);
  CHECK(carry.read_count(lower) == 2);
  // A lost device reads all ones.
  RegisterModel dead("smuio", 0x100000);
  dead.set_dead(true);
  CHECK(!read_gpu_timestamp(dead, kSmuioBase));
  // Past the BAR.
  RegisterModel small("small", 0x1000);
  CHECK(!read_gpu_timestamp(small, kSmuioBase) && small.read_count(upper) == 0);
}

void test_mes_mtime() {
  RegisterModel mmio("gc", 0x100000);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  mmio.poke(reg::gc_byte(gc::CpMesMtimeHi::kRegister), 2);
  mmio.poke(reg::gc_byte(gc::CpMesMtimeLo::kRegister), 5);
  CHECK(read_mes_mtime(g).value_or(0) == 0x0000000200000005ull);
  RegisterModel small("small", 0x1000);
  AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
  CHECK(!read_mes_mtime(tiny));
}

void test_reference_and_registers() {
  CHECK(reference_clock_khz(100'000, true) == 99'810);
  CHECK(reference_clock_khz(100'000, false) == 100'000);
  CHECK(reference_clock_khz(48'000, true) == 48'000);
  RegisterModel mmio("gc", 0x100000);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  CHECK(user_readable_register(g, reg::gc_dword(gc::GrbmStatus::kRegister)));
  CHECK(user_readable_register(g, reg::gc_dword(gc::GbAddrConfig::kRegister)));
  CHECK(user_readable_register(g, reg::gc_dword(gc::Sdma1StatusReg::kRegister)));
  CHECK(user_readable_register(g, reg::gc_dword(gc::CpCpcStatus::kRegister)));
  CHECK(!user_readable_register(g, reg::gc_dword(gc::ScratchReg0::kRegister)));
  CHECK(!user_readable_register(g, 0));
}

}  // namespace

int main() {
  test_timestamp();
  test_mes_mtime();
  test_reference_and_registers();
  if (g_failed) {
    printf("AmdNavi3xClockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xClockTest: all passed\n");
  return 0;
}
