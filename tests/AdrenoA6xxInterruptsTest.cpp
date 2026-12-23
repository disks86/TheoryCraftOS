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

// The Adreno A6xx interrupt handler and fault decoders (AdrenoA6xxInterrupts; docs/Hardware/Qualcomm/AdrenoA6xx.md 14.1-14.3, 10.3) against the
// shared register model:
// - the fast routine: nothing pending (and an all-ones read) is not claimed; pending bits are cleared through RBBM_INT_CLEAR_CMD; on GMU parts the
//   keep-alive goes on first and the AHB fence is waited for (a fence that stays closed leaves the interrupt pending and keeps GX held);
//   wrapper parts touch no GMU register;
// - the deferred half: the hang-detect rule with and without the SMMU stall, every reported error bit, CP_HW_ERROR with every CP_INTERRUPT_STATUS
//   bit and its detail register, retire and preemption, the keep-alive off;
// - page faults: every FSYNR1 block on the A660 family and the other A6xx parts, every client value, CP_SCRATCH[4..7].
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }
bool same(const char* a, const char* b) { return a && b && strcmp(a, b) == 0; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  ChipInfo chip;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;
  adreno_gmu::AdrenoGmuRegisterMap map;
  bool ok = true;
  World(uint32_t id, const char* soc) {
    StringView machine[1] = {StringView(soc)};
    ok &= find_chip(id, ArrayView<const StringView>(machine, 1), &chip);
    power = chip.gmu ? chip.gmu->power : power;
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    ok &= chip.gmu && map.bind(*chip.gmu, power, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    if (!ok) printf("world setup failed for %08x\n", id);
    gpu.define(W(kRbbmIntClearCmd)).on_write([this](uint64_t value) { gpu.poke_bits(W(kRbbmInt0Status), 0, value); });
  }
  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }
  uint64_t keepalive() const { return g(adreno_gmu::reg::gmu::kGmuGmuPwrColKeepaliveA6xxA7xx); }
  uint64_t fence_ctrl() const { return g(adreno_gmu::reg::gmu::kGmuAoAhbFenceCtrl); }
};

void test_fast_routine_gmu() {
  World w(0x06030001, "qcom,sdm845");   // A630, GMU
  CHECK(w.ok);
  uint32_t status = 7;
  // Nothing pending: not claimed, keep-alive on and off again.
  CHECK(!fast_interrupt(w.map, true, &status) && status == 0);
  CHECK(w.gmu.writes_to(w.keepalive()) == std::vector<uint64_t>({1, 0}));
  CHECK(w.gpu.writes_to(W(kRbbmIntClearCmd)).empty());
  // Pending: keep-alive on, fence read, status cleared; the keep-alive stays on for the deferred half.
  w.gmu.clear_log();
  w.gpu.poke(W(kRbbmInt0Status), kIntCpCacheFlushTs | kIntCpSw);
  CHECK(fast_interrupt(w.map, true, &status) && status == (kIntCpCacheFlushTs | kIntCpSw));
  CHECK(w.gpu.peek(W(kRbbmInt0Status)) == 0 && w.gpu.writes_to(W(kRbbmIntClearCmd)) == std::vector<uint64_t>({kIntCpCacheFlushTs | kIntCpSw}));
  CHECK(w.gmu.writes_to(w.keepalive()) == std::vector<uint64_t>({1}) && w.gmu.read_count(w.fence_ctrl()) == 1);
  // The fence stays closed: claimed, nothing read or cleared, keep-alive held; the fence is read kFenceSpinReads times.
  w.gmu.clear_log();
  w.gpu.clear_log();
  w.gmu.poke(w.fence_ctrl(), 1);
  w.gpu.poke(W(kRbbmInt0Status), kIntCpCacheFlushTs);
  CHECK(fast_interrupt(w.map, true, &status) && status == 0);
  CHECK(w.gmu.read_count(w.fence_ctrl()) == kFenceSpinReads && w.gpu.read_count(W(kRbbmInt0Status)) == 0);
  CHECK(w.gmu.writes_to(w.keepalive()) == std::vector<uint64_t>({1}) && w.gpu.peek(W(kRbbmInt0Status)) == kIntCpCacheFlushTs);
  // The fence opens after a few reads.
  w.gmu.clear_log();
  w.gmu.define(w.fence_ctrl()).script({1, 1, 1, 0});
  CHECK(fast_interrupt(w.map, true, &status) && status == kIntCpCacheFlushTs && w.gmu.read_count(w.fence_ctrl()) == 4);
  // All ones (the block does not answer): not claimed.
  w.gmu.poke(w.fence_ctrl(), 0);
  w.gpu.poke(W(kRbbmInt0Status), 0xffffffffu);
  CHECK(!fast_interrupt(w.map, true, &status) && status == 0);
}

void test_fast_routine_wrapper() {
  World w(0x06010000, "qcom,sm6115");   // A610, wrapper
  CHECK(w.ok);
  uint32_t status = 0;
  w.gpu.poke(W(kRbbmInt0Status), kIntCpCacheFlushTs);
  CHECK(fast_interrupt(w.map, false, &status) && status == kIntCpCacheFlushTs);
  CHECK(w.gmu.write_count() == 0 && w.gmu.read_count(w.fence_ctrl()) == 0);
  const InterruptReport r = process_interrupt(w.map, false, status);
  CHECK(r.retire && w.gmu.write_count() == 0);
}

void test_process() {
  World w(0x06050002, "qcom,sm8250");   // A650
  CHECK(w.ok);
  // Retire and preemption, keep-alive off (and not when told to keep it).
  InterruptReport r = process_interrupt(w.map, true, kIntCpCacheFlushTs | kIntCpSw);
  CHECK(r.retire && r.preemption && !r.hang && !r.cp_error && r.reported == 0 && r.status == (kIntCpCacheFlushTs | kIntCpSw));
  CHECK(w.gmu.writes_to(w.keepalive()) == std::vector<uint64_t>({0}));
  r = process_interrupt(w.map, true, kIntCpCacheFlushTs, false);
  CHECK(w.gmu.writes_to(w.keepalive()).size() == 1);
  // Hang detect: mask 0 and recovery; with the SMMU stalled: ignored, mask untouched.
  w.gpu.clear_log();
  r = process_interrupt(w.map, true, kIntHangDetect);
  CHECK(r.hang && !r.hang_ignored && w.gpu.writes_to(W(kRbbmInt0Mask)) == std::vector<uint64_t>({0}));
  w.gpu.clear_log();
  w.gpu.poke(W(kRbbmStatus3), 1u << 24);
  r = process_interrupt(w.map, true, kIntHangDetect);
  CHECK(!r.hang && r.hang_ignored && w.gpu.writes_to(W(kRbbmInt0Mask)).empty());
  w.gpu.poke(W(kRbbmStatus3), ~(1u << 24));
  r = process_interrupt(w.map, true, kIntHangDetect);
  CHECK(r.hang);
  // The reported bits, each alone; others (GPU idle, UCHE trap) are not.
  for (const uint32_t bit : {kIntCpAhbError, kIntAtbAsyncFifoOverflow, kIntAtbBusOverflow, kIntUcheOobAccess}) {
    r = process_interrupt(w.map, true, bit);
    CHECK(r.reported == bit && !r.retire && !r.hang);
  }
  CHECK(process_interrupt(w.map, true, kIntGpuIdle | kIntUcheTrap).reported == 0);
}

void test_cp_hw_error() {
  World w(0x06030001, "qcom,sdm845");
  // No bits: nothing read beyond the status.
  w.gpu.poke(W(kCpInterruptStatus), 0);
  InterruptReport r = process_interrupt(w.map, true, kIntCpHwError);
  CHECK(r.cp_error && r.cp.status == 0 && r.cp.errors == 0 && !r.cp.have_opcode && !r.cp.have_hw_fault && !r.cp.have_protect);
  // OPCODE_ERROR: CP_SQE_STAT_ADDR = 1, then the opcode from CP_SQE_STAT_DATA.
  w.gpu.clear_log();
  w.gpu.poke(W(kCpInterruptStatus), 1u << 0);
  w.gpu.poke(W(kCpSqeStatData), 0x70460004);
  r = process_interrupt(w.map, true, kIntCpHwError);
  CHECK(r.cp.have_opcode && r.cp.opcode == 0x70460004 && w.gpu.writes_to(W(kCpSqeStatAddr)) == std::vector<uint64_t>({1}));
  CHECK(r.cp.errors != 0);
  // HW_FAULT_ERROR.
  w.gpu.poke(W(kCpInterruptStatus), 1u << 2);
  w.gpu.poke(W(kCpHwFault), 0xabc);
  r = process_interrupt(w.map, true, kIntCpHwError);
  CHECK(r.cp.have_hw_fault && r.cp.hw_fault == 0xabc && !r.cp.have_opcode);
  // REGISTER_PROTECTION_ERROR: register 17:0, bit 20 a read.
  w.gpu.poke(W(kCpInterruptStatus), 1u << 4);
  w.gpu.poke(W(kCpProtectStatus), (1u << 20) | 0x0e19);
  r = process_interrupt(w.map, true, kIntCpHwError);
  CHECK(r.cp.have_protect && r.cp.protect_register == 0x0e19 && !r.cp.protect_write);
  w.gpu.poke(W(kCpProtectStatus), 0x3ffff);
  r = process_interrupt(w.map, true, kIntCpHwError);
  CHECK(r.cp.protect_register == 0x3ffff && r.cp.protect_write);
  // Every defined bit decodes to an error; bit 3 and bits above 7 are not A6xx bits.
  for (const uint32_t bit : {0u, 1u, 2u, 4u, 5u, 6u, 7u}) {
    w.gpu.poke(W(kCpInterruptStatus), 1u << bit);
    r = process_interrupt(w.map, true, kIntCpHwError);
    CHECK(r.cp.errors != 0 && r.cp.unknown_bits == 0);
  }
  w.gpu.poke(W(kCpInterruptStatus), 1u << 3);
  r = process_interrupt(w.map, true, kIntCpHwError);
  CHECK(r.cp.unknown_bits == (1u << 3));
}

void test_page_faults() {
  {
    World w(0x06030001, "qcom,sdm845");   // A630: not the A660 family
    for (uint32_t i = 0; i < 4; ++i) w.gpu.poke(W(kCpScratch + 4 + i), 0x100 + i);
    adreno_cs::SmmuFault fault;
    fault.fsr = adreno_cs::fsr::kTf | adreno_cs::fsr::kSs;
    fault.fsynr0 = 1u << 4;   // a write
    fault.far = 0x1'2345'6000ull;
    struct Case {
      uint32_t block, client_pf;
      const char* client;
    };
    for (const Case& c : {Case{0, 0, nullptr}, Case{4, 0, nullptr}, Case{6, 0, nullptr}, Case{7, 0, nullptr}, Case{1, 5, nullptr},
                          Case{2, 0, "TP"}, Case{2, 3, "TP or VFD"}, Case{3, 0, "VFD"}, Case{3, 1, "SP"}, Case{3, 2, "VSC"}, Case{3, 3, "VPC"},
                          Case{3, 4, "HLSQ"}, Case{3, 5, "PC"}, Case{3, 6, "LRZ"}, Case{3, 7, nullptr}, Case{3, 0x0b, "VPC"}, Case{9, 0, nullptr}}) {
      fault.fsynr1 = c.block;
      w.gpu.poke(W(kUcheClientPf), c.client_pf);
      const PageFaultReport r = decode_page_fault(w.map, *w.chip.entry, fault);
      CHECK(r.stalled() && r.syndrome.write && r.client_pf == c.client_pf && !r.excluded);
      CHECK(c.client ? same(r.client, c.client) : r.client == nullptr);
      CHECK(r.scratch[0] == 0x100 && r.scratch[3] == 0x103);
    }
  }
  {
    World w(0x06060001, "qcom,sm8350");   // A660 family: mid 3 names 0-7, mid 1 the client it was not
    adreno_cs::SmmuFault fault;
    fault.fsynr1 = 3;
    for (uint32_t client = 0; client < 8; ++client) {
      w.gpu.poke(W(kUcheClientPf), client);
      const PageFaultReport r = decode_page_fault(w.map, *w.chip.entry, fault);
      CHECK(same(r.client, uche_client_name(static_cast<uint8_t>(client))) && !r.excluded);
    }
    w.gpu.poke(W(kUcheClientPf), 0x47);   // (7 bits: 0x47 is no client)
    CHECK(decode_page_fault(w.map, *w.chip.entry, fault).client == nullptr);
    fault.fsynr1 = 1;
    w.gpu.poke(W(kUcheClientPf), 7);
    PageFaultReport r = decode_page_fault(w.map, *w.chip.entry, fault);
    CHECK(same(r.client, "TP") && r.excluded && !r.stalled());
    w.gpu.poke(W(kUcheClientPf), 0x40);
    r = decode_page_fault(w.map, *w.chip.entry, fault);
    CHECK(r.client == nullptr && !r.excluded);   // just "UCHE"
    fault.fsynr1 = 2;   // not a block the A660 family names
    CHECK(decode_page_fault(w.map, *w.chip.entry, fault).client == nullptr);
  }
  CHECK(uche_client_name(8) == nullptr && same(uche_client_name(7), "TP"));
}

}  // namespace

int main() {
  test_fast_routine_gmu();
  test_fast_routine_wrapper();
  test_process();
  test_cp_hw_error();
  test_page_faults();
  if (g_failed) {
    printf("AdrenoA6xxInterruptsTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxInterruptsTest: all passed\n");
  return 0;
}
