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

// SMMU fault reports of AdrenoA8xx.md section 9: the A8xx block table and both client lists, agreement with AdrenoCommandStream's generic decode,
// and the fault handler against a context-bank register model: shared line and dead bank, a plain fault, a stalled fault kept for the dump and
// released by dump_taken(), a second stalled fault while a dump waits, GX off, the stall policy at submits, recovery's terminate and rearm, and
// a thread polling the fast test while another handles faults.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <thread>
#include "FakeAdrenoA8xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFault.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxRig;
using drivertest::RegisterModel;
namespace cb = adreno_cs::cb;
namespace fsr = adreno_cs::fsr;
namespace g = reg::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_block_table() {
  const char* names[] = {"CP", "UCHE", "UCHE_LPAC", "BR/BV client", "CCU", "Flag cache", "PREFETCH", "GMU", "LPAC client", "UCHE_HPAC"};
  for (uint32_t id = 0; id < 256; ++id) {
    const FaultSource s = decode_fault_source(0xabcd0000u | id, 0);
    CHECK(s.block_id == id);
    if (id < kFaultBlockCount) {
      CHECK(static_cast<uint32_t>(s.block) == id && std::strcmp(fault_block_name(s.block), names[id]) == 0);
    } else {
      CHECK(s.block == FaultBlock::Unknown && std::strcmp(fault_block_name(s.block), "unknown") == 0);
    }
  }
  const char* clients[] = {"BR_VFD", "BR_SP", "BR_VSC", "BR_VPC", "BR_HLSQ", "BR_PC", "BR_LRZ", "BR_TP", "BV_VFD",
                           "BV_SP",  "BV_VSC", "BV_VPC", "BV_HLSQ", "BV_PC", "BV_LRZ", "BV_TP", "STCHE"};
  for (uint32_t c = 0; c < 128; ++c) {
    // Bit 7 (set at init, 0x81) is not part of the client.
    const FaultSource s = decode_fault_source(3, 0x80u | c);
    CHECK(s.client == c);
    if (c < 17) CHECK(s.client_known() && std::strcmp(s.client_name, clients[c]) == 0);
    else CHECK(!s.client_known());
    // The generic decode of AdrenoCommandStream agrees on which block-3 clients exist.
    const adreno_cs::FaultBlock generic = adreno_cs::decode_fault_block(adreno_cs::Generation::A8xx, false, 3, 0x80u | c);
    CHECK((generic.unit == adreno_cs::FaultUnit::UcheClient) == s.client_known());
    const FaultSource l = decode_fault_source(8, c);
    const bool lpac = c == 1 || c == 4 || c == 7;
    CHECK(l.client_known() == lpac);
    const adreno_cs::FaultBlock generic8 = adreno_cs::decode_fault_block(adreno_cs::Generation::A8xx, false, 8, c);
    CHECK((generic8.unit == adreno_cs::FaultUnit::LpacClient) == lpac);
  }
  CHECK(std::strcmp(decode_fault_source(8, 1).client_name, "SP_LPAC") == 0);
  CHECK(std::strcmp(decode_fault_source(8, 4).client_name, "HLSQ_LPAC") == 0);
  CHECK(std::strcmp(decode_fault_source(8, 7).client_name, "TP_LPAC") == 0);
  // Other blocks carry no client name whatever UCHE_CLIENT_PF holds.
  CHECK(!decode_fault_source(1, 3).client_known() && !decode_fault_source(9, 1).client_known());
}

struct World : FakeAdrenoA8xxRig {
  RegisterModel bank_model{"cb0", cb::kBankBytes};
  adreno_cs::AdrenoCsContextBank bank{bank_model, time};
  AdrenoA8xxFaultHandler handler{bank, bank_model, aperture};
  World() : FakeAdrenoA8xxRig(a8xx_chip(Chip::A830)) {
    gpu.poke(g::kUcheClientPf, 0x80 | 16);
    for (uint32_t i = 0; i < 4; ++i) gpu.poke(g::kCpScratchGlobal.at(i), 0x1000 + i);
    bank_model.define(cb::kFsr).write_one_to_clear();
  }
  void fault(uint32_t fsr_value, uint32_t fsynr1, uint64_t far) {
    bank_model.poke(cb::kFsr, fsr_value);
    bank_model.poke(cb::kFsynr1, fsynr1);
    bank_model.poke(cb::kFsynr0, 1u << 4);   // a write
    bank_model.poke(cb::kFar, far & 0xffffffffu);
    bank_model.poke(cb::kFar + 4, far >> 32);
  }
  uint64_t sctlr() const { return bank_model.peek(cb::kSctlr); }
};

void test_no_fault() {
  World w;
  FaultReport report;
  CHECK(!w.handler.fault_pending());
  CHECK(!w.handler.handle(true, 0, &report));
  CHECK(w.bank_model.writes().empty() && w.handler.fault_count() == 0);
  w.bank_model.set_dead(true);
  CHECK(!w.handler.fault_pending());
  CHECK(!w.handler.handle(true, 0, &report));
  CHECK(w.handler.fault_count() == 0);
}

void test_plain_fault() {
  World w;
  w.fault(fsr::kTf, 3, 0x1234567000ull);
  CHECK(w.handler.fault_pending());
  FaultReport report;
  CHECK(w.handler.handle(true, 100, &report));
  CHECK(report.source.block == FaultBlock::BrBvClient && std::strcmp(report.source.client_name, "STCHE") == 0);
  CHECK(report.smmu.far == 0x1234567000ull && report.syndrome.write && !report.stalled && !report.dump_wanted && !report.terminated);
  CHECK(report.gpu_readable && report.client_pf == (0x80u | 16));
  for (uint32_t i = 0; i < 4; ++i) CHECK(report.scratch[i] == 0x1000 + i);
  // FSR cleared with its own value, no RESUME, stall off (CFCFG clear, HUPCF kept).
  CHECK(w.bank_model.peek(cb::kFsr) == 0 && w.bank_model.writes_to(cb::kResume).empty());
  CHECK((w.sctlr() & cb::kSctlrCfcfg) == 0 && (w.sctlr() & cb::kSctlrHupcf) != 0);
  CHECK(w.handler.fault_count() == 1 && !w.handler.stall_enabled() && !w.handler.dump_pending());
  // The GPU reads went through the global view only.
  CHECK(w.all_writes_global() && w.gpu.violations().empty());
  CHECK(!w.handler.fault_pending());
}

void test_stalled_fault_dump() {
  World w;
  w.fault(fsr::kPf | fsr::kSs, 8, 0x4000);
  w.gpu.poke(g::kUcheClientPf, 0x81);
  FaultReport report;
  CHECK(w.handler.handle(true, 0, &report));
  CHECK(report.stalled && report.dump_wanted && !report.terminated && w.handler.transaction_held());
  CHECK(report.source.block == FaultBlock::LpacClient && std::strcmp(report.source.client_name, "SP_LPAC") == 0);
  // Held for the dump: CFIE cleared, FSR untouched, no RESUME yet.
  CHECK((w.sctlr() & cb::kSctlrCfie) == 0 && w.bank_model.writes_to(cb::kResume).empty() && w.bank_model.writes_to(cb::kFsr).empty());
  CHECK(w.handler.dump_pending());
  // A second stalled fault while the dump waits: terminated at once, no second dump.
  FaultReport second;
  CHECK(w.handler.handle(true, 10, &second));
  CHECK(second.stalled && !second.dump_wanted && second.terminated);
  CHECK(w.bank_model.writes_to(cb::kResume).size() == 1 && w.bank_model.writes_to(cb::kResume).back() == cb::kResumeTerminate);
  // The dump was taken: the transaction is terminated, FSR cleared, CFIE back; stall stays off (still inside the 500 ms).
  w.fault(fsr::kPf | fsr::kSs, 8, 0x4000);
  w.handler.dump_taken();
  CHECK(!w.handler.transaction_held() && !w.handler.dump_pending());
  CHECK(w.bank_model.peek(cb::kFsr) == 0 && w.bank_model.writes_to(cb::kResume).size() == 2);
  CHECK((w.sctlr() & cb::kSctlrCfie) != 0 && (w.sctlr() & cb::kSctlrCfcfg) == 0);
  CHECK(w.handler.fault_count() == 2);
  // dump_taken() without a held transaction writes nothing.
  const size_t writes = w.bank_model.writes().size();
  w.handler.dump_taken();
  CHECK(w.bank_model.writes().size() == writes);
}

void test_stall_policy_at_submit() {
  World w;
  w.fault(fsr::kTf, 0, 0);
  FaultReport report;
  CHECK(w.handler.handle(true, 1'000, &report) && report.source.block == FaultBlock::Cp);
  w.handler.on_submit(1'000 + 499'999);
  CHECK(!w.handler.stall_enabled() && (w.sctlr() & cb::kSctlrCfcfg) == 0);
  w.handler.on_submit(1'000 + 500'000);
  CHECK(w.handler.stall_enabled() && (w.sctlr() & cb::kSctlrCfcfg) != 0 && (w.sctlr() & cb::kSctlrHupcf) != 0);
  // With a dump pending, stall does not come back.
  w.fault(fsr::kTf | fsr::kSs, 0, 0);
  CHECK(w.handler.handle(true, 2'000'000, &report) && report.dump_wanted);
  w.handler.on_submit(3'000'000);
  CHECK(!w.handler.stall_enabled());
  w.handler.dump_taken();
  w.handler.on_submit(3'000'001);
  CHECK(w.handler.stall_enabled());
}

void test_gx_off_and_recovery() {
  World w;
  w.fault(fsr::kTf | fsr::kSs, 7, 0);
  w.gpu.clear_log();
  FaultReport report;
  CHECK(w.handler.handle(false, 0, &report));
  CHECK(!report.gpu_readable && report.client_pf == 0 && report.scratch[0] == 0 && report.source.block == FaultBlock::Gmu);
  CHECK(w.gpu.accesses().empty());   // GX off: the GPU block is not touched
  CHECK(w.handler.transaction_held());
  // Recovery: terminate (CFCFG and HUPCF off, FSR all ones, RESUME 1), then rearm (FSR cleared, CFIE on, HUPCF back).
  w.handler.before_reset();
  CHECK(!w.handler.transaction_held());
  CHECK((w.sctlr() & (cb::kSctlrCfcfg | cb::kSctlrHupcf)) == 0);
  CHECK(w.bank_model.writes_to(cb::kResume).back() == cb::kResumeTerminate && w.bank_model.peek(cb::kFsr) == 0);
  w.handler.rearm();
  CHECK((w.sctlr() & cb::kSctlrCfie) != 0 && (w.sctlr() & cb::kSctlrHupcf) != 0);
}

void test_threads() {
  World w;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> seen{0};
  std::thread poller([&] {
    while (!done.load()) seen += w.handler.fault_pending() ? 1u : 0u;
  });
  for (uint32_t i = 0; i < 2000; ++i) {
    w.fault(fsr::kTf, i % 10, i);
    FaultReport report;
    if (!w.handler.handle(true, i, &report) || report.source.block_id != i % 10) {
      CHECK(false);
      break;
    }
  }
  done = true;
  poller.join();
  CHECK(w.handler.fault_count() == 2000 && !w.handler.fault_pending());
  CHECK(w.gpu.violations().empty() && w.all_writes_global());
}

}  // namespace

int main() {
  test_block_table();
  test_no_fault();
  test_plain_fault();
  test_stalled_fault_dump();
  test_stall_policy_at_submit();
  test_gx_off_and_recovery();
  test_threads();
  if (g_failed != 0) {
    printf("AdrenoA8xxFaultTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxFaultTest: all passed\n");
  return 0;
}
