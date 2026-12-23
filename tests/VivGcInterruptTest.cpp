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

// The interrupt word of GCSeries.md section 14 (read clears, events 0-29, MMU exception, AXI error, the asynchronous BLT FE's second word),
// the MMU fault decode (non-secure per-client addresses, secure single address, MMUv1 nothing) and the AXI error fields.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_acknowledge() {
  RegisterModel hi("hi", 0x4000);
  hi.define(reg::kHiIntrAcknowledge).clear_on_read().reset_value(0);
  hi.poke(reg::kHiIntrAcknowledge, (1u << 0) | (1u << 29) | (1u << 30));
  VivGcInterruptCause cause = read_interrupt(hi, false);
  CHECK(cause.events == ((1u << 0) | (1u << 29)) && cause.mmu_exception && !cause.axi_error && cause.any());
  CHECK(hi.peek(reg::kHiIntrAcknowledge) == 0);                 // the read cleared it
  CHECK(hi.read_count(reg::kHiBltIntr) == 0);                  // no second FE: not read
  cause = read_interrupt(hi, false);
  CHECK(!cause.any());                                          // nothing pending: not ours
  hi.poke(reg::kHiIntrAcknowledge, 1u << 31);
  cause = read_interrupt(hi, false);
  CHECK(cause.axi_error && cause.events == 0 && !cause.mmu_exception);
  CHECK(hi.write_count() == 0);
}

void test_async_blt() {
  RegisterModel hi("hi", 0x4000);
  hi.define(reg::kHiIntrAcknowledge).clear_on_read().reset_value(0);
  hi.define(reg::kHiBltIntr).clear_on_read().reset_value(0);
  hi.poke(reg::kHiBltIntr, 0x80000005u);                        // bit 31 ignored
  VivGcInterruptCause cause = read_interrupt(hi, true);
  CHECK(cause.events == 0 && cause.blt_events == 5 && cause.any());   // an empty acknowledge word is not "not ours" here
  CHECK(hi.read_count(reg::kHiBltIntr) == 1 && hi.peek(reg::kHiBltIntr) == 0);
  hi.poke(reg::kHiBltIntr, 0x80000000u);
  CHECK(!read_interrupt(hi, true).any());
}

void test_dead_device() {
  RegisterModel hi("hi", 0x4000);
  hi.set_dead(true);
  CHECK(!read_interrupt(hi, true).any());
  CHECK(!decode_mmu_fault(hi, MmuVersion::V2, SecurityMode::None).any());
}

void test_mmu_fault() {
  RegisterModel hi("hi", 0x4000);
  hi.define(reg::kMmuv2Status).reset_value((2u << 0) | (3u << 8));   // client 0 page not present, client 2 write violation
  for (uint32_t i = 0; i < 4; ++i) hi.define(reg::kMmuv2ExceptionAddr.at(i)).reset_value(0x1000u * (i + 1));
  VivGcMmuFault fault = decode_mmu_fault(hi, MmuVersion::V2, SecurityMode::None);
  CHECK(fault.any() && fault.codes[0] == 2 && fault.codes[1] == 0 && fault.codes[2] == 3 && fault.codes[3] == 0);
  CHECK(fault.addresses[0] == 0x1000 && fault.addresses[1] == 0 && fault.addresses[2] == 0x3000);
  CHECK(hi.read_count(reg::kMmuv2ExceptionAddr.at(1)) == 0);         // only clients with a code are read
  CHECK(strcmp(mmu_exception_name(fault.codes[0]), "page not present") == 0);
  CHECK(strcmp(mmu_exception_name(3), "write violation") == 0);
  CHECK(strcmp(mmu_exception_name(1), "slave (STLB) not present") == 0);
  CHECK(strcmp(mmu_exception_name(9), "unknown exception") == 0);

  // Kernel-secure: MMUv2_SEC_STATUS with the same 4-bit fields, one address for all.
  RegisterModel secure("hi", 0x4000);
  secure.define(reg::kMmuv2SecStatus).reset_value((6u << 4) | (5u << 12));
  secure.define(reg::kMmuv2SecExceptionAddr).reset_value(0xABCD000);
  fault = decode_mmu_fault(secure, MmuVersion::V2, SecurityMode::KernelSecure);
  CHECK(fault.codes[1] == 6 && fault.codes[3] == 5 && fault.addresses[1] == 0xABCD000 && fault.addresses[3] == 0xABCD000);
  CHECK(secure.read_count(reg::kMmuv2Status) == 0 && secure.read_count(reg::kMmuv2SecExceptionAddr) == 1);

  // MMUv1 reports nothing and reads nothing.
  RegisterModel v1("hi", 0x4000);
  CHECK(!decode_mmu_fault(v1, MmuVersion::V1, SecurityMode::None).any());
  CHECK(v1.accesses().empty());
}

void test_axi() {
  RegisterModel hi("hi", 0x4000);
  hi.define(reg::kHiAxiStatus).reset_value(0x3u | (0x5u << 4) | (1u << 9));
  const VivGcAxiError error = decode_axi_error(hi);
  CHECK(error.write_id == 3 && error.read_id == 5 && !error.write_error && error.read_error);
}

}  // namespace

int main() {
  test_acknowledge();
  test_async_blt();
  test_dead_device();
  test_mmu_fault();
  test_axi();
  if (g_failed) {
    printf("VivGcInterruptTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcInterruptTest: all passed\n");
  return 0;
}
