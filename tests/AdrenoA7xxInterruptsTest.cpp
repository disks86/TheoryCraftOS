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

// The GPU interrupt of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md section 14): the masks, the routine's register sequence
// (keep-alive, fence poll, read, clear, keep-alive off), the handler order, the hang path with and without an SMMU stall, the fence timeout,
// the software-fuse path, CP error decoding of every bit, and the SMMU fault-client names (every ID and client index, out-of-range ones).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct Sink final : IA7xxInterruptSink {
  std::vector<std::string> events;
  CpError last_cp;
  void hang_detected() override { events.push_back("hang"); }
  void cp_error(const CpError& e) override { events.push_back("cp"); last_cp = e; }
  void bus_error(uint32_t bit) override { events.push_back("bus " + std::to_string(__builtin_ctz(bit))); }
  void fuse_violation(uint32_t status, bool fatal) override { events.push_back("fuse " + std::to_string(status) + (fatal ? " fatal" : "")); }
  void retire() override { events.push_back("retire"); }
  void preemption_done() override { events.push_back("preempt"); }
};

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  Identity identity;
  adreno_gmu::AdrenoGmuRegisterMap map;
  Sink sink;
  explicit World(uint32_t id) : identity(identify_chip_id(id)) {
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    if (map.bind(*identity.gmu, identity.gmu->power, spaces) != adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
  }
  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }
  InterruptOutcome run() { return service_gpu_interrupt(map, *identity.chip, time, sink); }
};

void test_masks() {
  CHECK(interrupt_mask(*identify_chip_id(0x43050a01).chip) == 0x33d283c2);
  CHECK(interrupt_mask(*identify_chip_id(0x07000200).chip) == 0x03d0e242);
  // Every bit with a handler is enabled on A7xx.
  for (const uint32_t bit : kHandlerOrder) CHECK((kA7xxInterruptMask & bit) == bit);
}

void test_routine_order() {
  using namespace reg::gpu;
  World w(0x43050a01);
  const uint32_t status = 0xffffffff;
  w.gpu.define(W(kRbbmInt0Status)).reset_value(status);
  w.gpu.define(W(kCpInterruptStatus)).reset_value(0);
  w.gpu.define(W(kRbbmSwFuseIntStatus)).reset_value(kFuseFastBlend);
  const InterruptOutcome out = w.run();
  CHECK(!out.fence_timeout && out.status == status && out.masked_all && !out.smmu_stall);
  CHECK(w.sink.events ==
        std::vector<std::string>({"hang", "bus 1", "cp", "bus 6", "bus 22", "bus 24", "fuse 1", "retire", "preempt"}));
  // Keep-alive on, the fence poll, keep-alive off; the clear writes the status read.
  const uint64_t keepalive = w.g(reg::gmu::kGmuGmuPwrColKeepalive);
  CHECK(w.gmu.writes_to(keepalive) == std::vector<uint64_t>({1, 0}));
  CHECK(w.gmu.read_count(w.g(reg::gmu::kGmuAoAhbFenceCtrl)) >= 1);
  CHECK(w.gpu.wrote_in_order({{W(kRbbmIntClearCmd), status}, {W(kRbbmInt0Mask), 0}, {W(kRbbmSwFuseIntMask), 0}}));
  CHECK(w.gpu.violations().empty() && w.gmu.violations().empty());
}

void test_hang_with_smmu_stall() {
  using namespace reg::gpu;
  World w(0x43051401);
  w.gpu.define(W(kRbbmInt0Status)).reset_value(kIrqHangDetect | kIrqCpCacheFlushTs);
  w.gpu.define(W(kRbbmStatus3)).reset_value(1u << 24);
  const InterruptOutcome out = w.run();
  CHECK(out.smmu_stall && !out.masked_all);
  CHECK(w.sink.events == std::vector<std::string>({"retire"}));
  CHECK(w.gpu.writes_to(W(kRbbmInt0Mask)).empty());
}

void test_fence_timeout() {
  using namespace reg::gpu;
  World w(0x43050a01);
  w.gmu.define(w.g(reg::gmu::kGmuAoAhbFenceCtrl)).reset_value(1);   // never allows
  w.gmu.define(w.g(reg::gmu::kGmuRbbmIntUnmaskedStatus)).reset_value(0x100000);
  w.gpu.define(W(kRbbmInt0Status)).reset_value(kIrqCpCacheFlushTs);
  const InterruptOutcome out = w.run();
  CHECK(out.fence_timeout && out.unmasked_status == 0x100000 && out.status == 0);
  CHECK(w.gpu.read_count(W(kRbbmInt0Status)) == 0 && w.gpu.write_count() == 0 && w.sink.events.empty());
  CHECK(w.gmu.writes_to(w.g(reg::gmu::kGmuGmuPwrColKeepalive)) == std::vector<uint64_t>({1, 0}));
}

void test_a702_no_gmu() {
  using namespace reg::gpu;
  World w(0x07000200);
  w.gpu.define(W(kRbbmInt0Status)).reset_value(kIrqCpCacheFlushTs);
  const InterruptOutcome out = w.run();
  CHECK(!out.fence_timeout && w.sink.events == std::vector<std::string>({"retire"}));
  CHECK(w.gmu.write_count() == 0 && w.gmu.accesses().empty());
}

void test_fuse_fatal() {
  using namespace reg::gpu;
  for (const uint32_t fuse : {kFuseLpac, kFuseRaytracing, kFuseLpac | kFuseFastBlend}) {
    World w(0x43051401);
    w.gpu.define(W(kRbbmInt0Status)).reset_value(kIrqSwFuseViolation);
    w.gpu.define(W(kRbbmSwFuseIntStatus)).reset_value(fuse);
    (void)w.run();
    CHECK(w.sink.events == std::vector<std::string>({"fuse " + std::to_string(fuse) + " fatal"}));
  }
}

void test_cp_errors() {
  using namespace reg::gpu;
  {
    World w(0x43050a01);
    w.gpu.define(W(kCpInterruptStatus)).reset_value(0xf7);   // every documented bit
    w.gpu.define(W(kCpSqeStatData)).reset_value(0x70);
    w.gpu.define(W(kCpHwFault)).reset_value(0xdead);
    w.gpu.define(W(kCpProtectStatus)).reset_value((1u << 20) | 0x3c45 | (1u << 22));
    const CpError e = decode_cp_error(w.map, *w.identity.chip);
    CHECK(e.opcode && e.opcode_value == 0x70 && e.ucode && e.hw_fault && e.hw_fault_value == 0xdead && e.protection &&
          e.protected_register == 0x3c45 && e.protected_read && e.vsd_parity && e.illegal_instruction && !e.ahb);
    CHECK(w.gpu.writes_to(W(kCpSqeStatAddr)) == std::vector<uint64_t>({1}));
  }
  {
    // Nothing set: no side register is touched.
    World w(0x43050a01);
    const CpError e = decode_cp_error(w.map, *w.identity.chip);
    CHECK(!e.opcode && !e.hw_fault && !e.protection && w.gpu.write_count() == 0 && w.gpu.read_count(W(kCpHwFault)) == 0 &&
          w.gpu.read_count(W(kCpProtectStatus)) == 0);
  }
  {
    // The A702 reports the AHB error bit (A6xx); a write-protection fault reads as a write.
    World w(0x07000200);
    w.gpu.define(W(kCpInterruptStatus)).reset_value(kCpErrAhb | kCpErrRegisterProtection);
    w.gpu.define(W(kCpProtectStatus)).reset_value(0x850);
    const CpError e = decode_cp_error(w.map, *w.identity.chip);
    CHECK(e.ahb && e.protection && !e.protected_read && e.protected_register == 0x850);
  }
}

void test_fault_clients() {
  CHECK(fault_client(0, 0).block == FaultBlock::Cp && strcmp(fault_client(0, 0).block_name, "CP") == 0);
  for (const uint32_t id : {1u, 2u}) CHECK(fault_client(id, 0).block == FaultBlock::Uche && fault_client(id, 0).client == nullptr);
  const char* expected[16] = {"BR_VFD", "BR_SP", "BR_VSC", "BR_VPC", "BR_HLSQ", "BR_PC", "BR_LRZ", "BR_TP",
                              "BV_VFD", "BV_SP", "BV_VSC", "BV_VPC", "BV_HLSQ", "BV_PC", "BV_LRZ", "BV_TP"};
  for (uint32_t i = 0; i < 16; ++i) {
    const FaultClient c = fault_client(3, 0x80 | i);   // bit 7 (the report enable) is not part of the index
    CHECK(c.block == FaultBlock::Uche && c.client && strcmp(c.client, expected[i]) == 0);
  }
  CHECK(fault_client(3, 16).client == nullptr && fault_client(3, 0x7f).client == nullptr);
  CHECK(fault_client(4, 0).block == FaultBlock::Ccu && fault_client(5, 0).block == FaultBlock::FlagCache &&
        fault_client(6, 0).block == FaultBlock::CdpPrefetch && fault_client(7, 0).block == FaultBlock::Gmu);
  CHECK(strcmp(fault_client(8, 1).client, "LPAC_SP") == 0 && strcmp(fault_client(8, 4).client, "LPAC_HLSQ") == 0 &&
        strcmp(fault_client(8, 7).client, "LPAC_TP") == 0 && fault_client(8, 2).client == nullptr);
  CHECK(fault_client(9, 0).block == FaultBlock::Unknown && fault_client(0xff, 3).block == FaultBlock::Unknown);
  // Only bits 7:0 of FSYNR1 name the block.
  CHECK(fault_client(0x1200, 0).block == FaultBlock::Cp && fault_client(0x107, 0).block == FaultBlock::Gmu);
}

}  // namespace

int main() {
  test_masks();
  test_routine_order();
  test_hang_with_smmu_stall();
  test_fence_timeout();
  test_a702_no_gmu();
  test_fuse_fatal();
  test_cp_errors();
  test_fault_clients();
  if (g_failed) {
    printf("AdrenoA7xxInterruptsTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxInterruptsTest: all passed\n");
  return 0;
}
