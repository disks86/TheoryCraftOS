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

// Host test of the A5xx interrupt handler (docs/Hardware/Qualcomm/AdrenoA5xx.md 14): the decoders, the clear without the AHB bit and the AHB
// clear at its source, CP error decoding (the double PFP_STAT_DATA read), hang detection with and without an SMMU stall, UCHE OOB, the fence and
// preemption bits, the error-suppressing debug mode, a shared line with nothing pending, and a dead GPU.
#include <stdio.h>
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Utility/StringView.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;
W at(uint32_t dword, uint64_t value) { return W{reg::byte(dword), value}; }

void test_decoders() {
  const AhbError ahb = decode_ahb_error((1u << 28) | (0x5u << 24) | (0x2u << 20) | (0x0b18 * 4));
  CHECK(ahb.register_offset == 0x0b18 && ahb.port == 2 && ahb.source == 5 && ahb.write);
  CHECK(!decode_ahb_error(0).write);
  const CpAhbFault fault = decode_cp_ahb_fault((1u << 31) | (9u << 24) | 0x12345);
  CHECK(fault.valid && fault.access == 9 && fault.address == 0x12345);
  CHECK(StringView(cp_ahb_access_name(9)) == "ME write");
  CHECK(StringView(cp_ahb_access_name(13)) == "crash-dump write");
  CHECK(StringView(cp_ahb_access_name(7)) == "unknown");
  const ProtectStatus p = decode_protect_status((1u << 24) | (0x0880 * 4));
  CHECK(p.register_offset == 0x0880 && p.write);
  CHECK(!decode_protect_status(0x0880 * 4).write);
}

void test_nothing_pending() {
  RegisterModel gpu("gpu", kSpace);
  const InterruptReport r = handle_interrupt(gpu);
  CHECK_EQ(r.status, 0);
  CHECK_EQ(gpu.write_count(), 0);
}

void test_ahb_error() {
  RegisterModel gpu("gpu", kSpace);
  gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kRbbmAhbError | irq::kRbbmMeMsTimeout | irq::kRbbmAtbBusOverflow);
  gpu.define(reg::byte(reg::kRbbmAhbErrorStatus)).reset_value((0x3u << 20) | (0x0800 * 4));
  gpu.define(reg::byte(reg::kRbbmAhbMeSplitStatus)).reset_value(0x77);
  const InterruptReport r = handle_interrupt(gpu);
  CHECK(gpu.wrote_exactly({at(reg::kRbbmIntClearCmd, irq::kRbbmMeMsTimeout | irq::kRbbmAtbBusOverflow), at(reg::kRbbmAhbCmd, 0x10),
                           at(reg::kRbbmIntClearCmd, irq::kRbbmAhbError)}));
  CHECK_EQ(r.rbbm_errors, irq::kRbbmAhbError | irq::kRbbmMeMsTimeout | irq::kRbbmAtbBusOverflow);
  CHECK(r.ahb.register_offset == 0x0800 && r.ahb.port == 3 && !r.ahb.write);
  CHECK_EQ(r.me_split, 0x77);
  CHECK(r.atb_bus_overflow);
  CHECK(!r.hang && !r.fence && !r.cp_error);
}

void test_atb_overflow_alone() {
  // Bit 22 on its own is not logged as an RBBM error (step 2 only with one of bits 1-6).
  RegisterModel gpu("gpu", kSpace);
  gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kRbbmAtbBusOverflow);
  const InterruptReport r = handle_interrupt(gpu);
  CHECK(!r.atb_bus_overflow && r.rbbm_errors == 0);
  CHECK(gpu.wrote_exactly({at(reg::kRbbmIntClearCmd, irq::kRbbmAtbBusOverflow)}));
}

void test_cp_error() {
  RegisterModel gpu("gpu", kSpace);
  gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kCpHwError);
  gpu.define(reg::byte(reg::kCpInterruptStatus))
      .reset_value(cp_status::kOpcodeError | cp_status::kHwFaultError | cp_status::kRegisterProtectionError | cp_status::kAhbError);
  gpu.define(reg::byte(reg::kCpPfpStatData)).script({0x1111, 0x70DE0001});
  gpu.define(reg::byte(reg::kCpHwFault)).reset_value(0xF00D);
  gpu.define(reg::byte(reg::kCpProtectStatus)).reset_value((1u << 24) | (0xf400 * 4));
  gpu.define(reg::byte(reg::kCpAhbFault)).reset_value((1u << 31) | (4u << 24) | 0x100);
  const InterruptReport r = handle_interrupt(gpu);
  CHECK(r.cp_error);
  CHECK(r.cp.bad_opcode.value_or(0) == 0x70DE0001);
  CHECK_EQ(gpu.read_count(reg::byte(reg::kCpPfpStatData)), 2);
  CHECK(gpu.wrote_in_order({at(reg::kRbbmIntClearCmd, irq::kCpHwError), at(reg::kCpPfpStatAddr, 0)}));
  CHECK_EQ(r.cp.hw_fault, 0xF00D);
  CHECK(r.cp.protect.register_offset == 0xf400 && r.cp.protect.write);
  CHECK(r.cp.ahb.valid && r.cp.ahb.access == 4 && r.cp.ahb.address == 0x100);
  // Bits not set are not read.
  RegisterModel quiet("gpu", kSpace);
  quiet.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kCpHwError);
  quiet.define(reg::byte(reg::kCpInterruptStatus)).reset_value(cp_status::kDmaError);
  const InterruptReport q = handle_interrupt(quiet);
  CHECK(q.cp.status == cp_status::kDmaError && !q.cp.bad_opcode.has_value());
  CHECK_EQ(quiet.read_count(reg::byte(reg::kCpHwFault)), 0);
  CHECK_EQ(quiet.read_count(reg::byte(reg::kCpPfpStatData)), 0);
}

void test_hang() {
  {
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kMiscHangDetect);
    gpu.define(reg::byte(reg::kRbbmStatus)).reset_value(0x80000001);
    gpu.define(reg::byte(reg::kCpRbRptr)).reset_value(0x10);
    gpu.define(reg::byte(reg::kCpRbWptr)).reset_value(0x40);
    gpu.define(reg::byte(reg::kCpIb1Base)).reset_value(0x2000);
    gpu.define(reg::byte(reg::kCpIb1BaseHi)).reset_value(0x1);
    gpu.define(reg::byte(reg::kCpIb1Bufsz)).reset_value(0x20);
    gpu.define(reg::byte(reg::kCpIb2Base)).reset_value(0x3000);
    gpu.define(reg::byte(reg::kCpIb2Bufsz)).reset_value(0x8);
    const InterruptReport r = handle_interrupt(gpu);
    CHECK(r.hang && !r.smmu_stalled);
    CHECK(r.snapshot.rbbm_status == 0x80000001 && r.snapshot.rptr == 0x10 && r.snapshot.wptr == 0x40);
    CHECK(r.snapshot.ib1_base == 0x1'0000'2000ull && r.snapshot.ib1_size == 0x20);
    CHECK(r.snapshot.ib2_base == 0x3000 && r.snapshot.ib2_size == 8);
  }
  {
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kMiscHangDetect);
    gpu.define(reg::byte(reg::kRbbmStatus3)).reset_value(kRbbmStatus3SmmuStall);
    const InterruptReport r = handle_interrupt(gpu);
    CHECK(!r.hang && r.smmu_stalled);
    CHECK_EQ(gpu.read_count(reg::byte(reg::kCpRbRptr)), 0);
  }
}

void test_fence_preempt_oob() {
  RegisterModel gpu("gpu", kSpace);
  gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kCpCacheFlushTs | irq::kCpSw | irq::kUcheOobAccess | irq::kGpmuVoltageDroop);
  gpu.define(reg::byte(reg::kUcheTrapLog)).reset_value(0xffff0040);
  gpu.define(reg::byte(reg::kUcheTrapLog + 1)).reset_value(0x0001ffff);
  const InterruptReport r = handle_interrupt(gpu);
  CHECK(r.fence && r.preemption_done && r.uche_oob && r.voltage_droop);
  CHECK_EQ(r.uche_trap_address, 0x0001ffffffff0040ull);
  CHECK(gpu.wrote_exactly({at(reg::kRbbmIntClearCmd, irq::kCpCacheFlushTs | irq::kCpSw | irq::kUcheOobAccess | irq::kGpmuVoltageDroop)}));
}

void test_suppressed() {
  RegisterModel gpu("gpu", kSpace);
  gpu.define(reg::byte(reg::kRbbmInt0Status)).reset_value(irq::kCpCacheFlushTs | irq::kCpHwError | irq::kMiscHangDetect);
  const InterruptReport r = handle_interrupt(gpu, true);
  CHECK(gpu.wrote_exactly({at(reg::kRbbmIntClearCmd, irq::kCpCacheFlushTs | irq::kCpHwError | irq::kMiscHangDetect),
                           at(reg::kRbbmInt0Mask, irq::kCpCacheFlushTs | irq::kCpSw)}));
  CHECK(r.fence && !r.cp_error && !r.hang);
  CHECK_EQ(r.handled, irq::kCpCacheFlushTs);
}

void test_dead_gpu() {
  // Every register reads all ones: the handler must finish, decode garbage harmlessly and not loop.
  RegisterModel gpu("gpu", kSpace);
  gpu.set_dead(true);
  const InterruptReport r = handle_interrupt(gpu);
  CHECK_EQ(r.status, 0xFFFFFFFF);
  CHECK(r.cp_error && r.smmu_stalled && !r.hang);
  CHECK(gpu.violations().empty());
}

}  // namespace

int main() {
  test_decoders();
  test_nothing_pending();
  test_ahb_error();
  test_atb_overflow_alone();
  test_cp_error();
  test_hang();
  test_fence_preempt_oob();
  test_suppressed();
  test_dead_gpu();
  if (g_failed) {
    printf("AdrenoA5xxInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxInterruptsTest: all passed\n");
  return 0;
}
