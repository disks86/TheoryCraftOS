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

// Error state capture and clearing (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 14 "Error state", section 5 fault registers)
// against a register model in which every register holds a value derived from its address: each field of the capture is checked
// against the register the table names, for the three chips (Bay Trail's FORCEWAKE_VLV, Haswell's VEBOX and fourth fault register,
// the fence counts), the clearing sequence with a stuck EIR bit masked in EMR, dead and unreachable devices, and the kept capture
// used from several threads.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7ErrorState.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen7;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

uint32_t pattern(uint32_t address) { return (address * 2654435761u) | 0x10u; }

// Every register the capture may read, preset with its pattern.
void preset(RegisterModel& m) {
  std::vector<uint32_t> addresses;
  for (uint32_t base : {0x2000u, 0x12000u, 0x22000u, 0x1a000u}) {
    for (uint32_t off : {0x50u, 0xb8u, 0x78u, 0x64u, 0x68u, 0x70u, 0x140u, 0x110u, 0x6cu, 0xc0u, 0x74u, 0x38u, 0x34u, 0x30u, 0x3cu,
                         0x9cu, 0x29cu, 0x228u, 0x180u})
      addresses.push_back(base + off);
  }
  for (uint32_t a : {0x7100u, 0xe160u, 0xe164u, 0x4080u, 0x4180u, 0x4280u, 0x4380u, 0x4094u, 0x4194u, 0x4294u, 0x4394u, 0x4401cu,
                     0x20b0u, 0x2024u, 0xa188u, 0x1300b0u, 0x40a0u, 0x40b0u, 0x4090u, 0x14090u})
    addresses.push_back(a);
  for (uint32_t n = 0; n < 64; ++n) addresses.push_back(0x100000 + 4 * n);
  for (uint32_t a : addresses) m.poke(a, pattern(a));
}

void check_engine(const Gen7EngineError& e, uint32_t base, uint32_t hws, uint32_t fault, bool render) {
  CHECK(e.present);
  CHECK(e.psmi_ctl == pattern(base + 0x50) && e.fault == pattern(fault) && e.esr == pattern(base + 0xb8));
  CHECK(e.dma_fadd == pattern(base + 0x78) && e.ipeir == pattern(base + 0x64) && e.ipehr == pattern(base + 0x68));
  CHECK(e.instps == pattern(base + 0x70) && e.bbaddr == pattern(base + 0x140) && e.bbstate == pattern(base + 0x110));
  CHECK(e.instdone == pattern(base + 0x6c) && e.instpm == pattern(base + 0xc0) && e.acthd == pattern(base + 0x74));
  CHECK(e.start == pattern(base + 0x38) && e.head == pattern(base + 0x34) && e.tail == pattern(base + 0x30) && e.ctl == pattern(base + 0x3c));
  CHECK(e.mi_mode == pattern(base + 0x9c) && e.hws_pga == pattern(hws) && e.mode == pattern(base + 0x29c) &&
        e.pp_dir_base == pattern(base + 0x228));
  if (render) {
    CHECK(e.sc_instdone == pattern(0x7100) && e.sampler_instdone == pattern(0xe160) && e.row_instdone == pattern(0xe164));
    CHECK(e.ccid == pattern(0x2180));
  } else {
    CHECK(e.sc_instdone == 0 && e.ccid == 0);
  }
}

void test_capture() {
  // Haswell: four engines, four fault registers, 32 fences, FORCEWAKE_MT.
  {
    RegisterModel m("bar0", 0x200000);
    preset(m);
    IntelGen7RawMmio mmio(m);
    Gen7ErrorState s;
    CHECK(capture_error_state(mmio, variant(0x0412), &s) == MemStatus::Ok);
    check_engine(s.engine[0], 0x2000, 0x4080, 0x4094, true);
    check_engine(s.engine[1], 0x12000, 0x4180, 0x4194, false);
    check_engine(s.engine[2], 0x22000, 0x4280, 0x4294, false);
    check_engine(s.engine[3], 0x1a000, 0x4380, 0x4394, false);
    CHECK(s.gtier == pattern(0x4401c) && s.eir == pattern(0x20b0) && s.pgtbl_er == pattern(0x2024) && s.forcewake == pattern(0xa188));
    CHECK(s.error_gen6 == pattern(0x40a0) && s.done_reg == pattern(0x40b0) && s.gam_ecochk == pattern(0x4090) &&
          s.gac_eco_bits == pattern(0x14090));
    CHECK(s.fence_count == 32);
    for (uint32_t n = 0; n < 32; ++n) {
      CHECK(s.fence[n] == ((uint64_t{pattern(0x100000 + 8 * n + 4)} << 32) | pattern(0x100000 + 8 * n)));
    }
    CHECK(s.fault_count == 4);
    for (uint32_t i = 0; i < 4; ++i) CHECK(s.faults[i].address == 0x4094 + 0x100 * i && s.faults[i].value == pattern(0x4094 + 0x100 * i));
    // Nothing is written by a capture, and no register outside the table is read.
    CHECK(m.write_count() == 0);
    CHECK(m.read_count(0x1300b0) == 0);
  }
  // Ivy Bridge: no VEBOX (no access to its registers), three fault registers.
  {
    RegisterModel m("bar0", 0x200000);
    preset(m);
    IntelGen7RawMmio mmio(m);
    Gen7ErrorState s;
    CHECK(capture_error_state(mmio, variant(0x0162), &s) == MemStatus::Ok);
    CHECK(!s.engine[3].present && s.fault_count == 3 && s.fence_count == 32);
    for (const auto& a : m.accesses()) CHECK(!(a.offset >= 0x1a000 && a.offset < 0x1b000) && a.offset != 0x4394 && a.offset != 0x4380);
  }
  // Bay Trail: FORCEWAKE_VLV in place of FORCEWAKE_MT, 16 fences.
  {
    RegisterModel m("bar0", 0x200000);
    preset(m);
    IntelGen7RawMmio mmio(m);
    Gen7ErrorState s;
    CHECK(capture_error_state(mmio, variant(0x0155), &s) == MemStatus::Ok);
    CHECK(s.forcewake == pattern(0x1300b0) && m.read_count(0xa188) == 0);
    CHECK(s.fence_count == 16 && s.fence[15] != 0 && s.fence[16] == 0 && m.read_count(0x100000 + 8 * 16) == 0);
  }
  // Dead, and every possible point of an unreachable device.
  {
    RegisterModel m("bar0", 0x200000);
    m.set_dead(true);
    IntelGen7RawMmio mmio(m);
    Gen7ErrorState s;
    CHECK(capture_error_state(mmio, variant(0x0162), &s) == MemStatus::Dead);
    RegisterModel ok("bar0", 0x200000);
    IntelGen7RawMmio counting(ok);
    CHECK(capture_error_state(counting, variant(0x0412), &s) == MemStatus::Ok);
    const uint32_t reads = static_cast<uint32_t>(ok.accesses().size());
    for (uint32_t budget = 0; budget < reads; budget += 7) {
      RegisterModel f("bar0", 0x200000);
      drivertest::FailingGen7Mmio failing(f, budget);
      CHECK(capture_error_state(failing, variant(0x0412), &s) == MemStatus::NoWake);
    }
  }
}

void test_fault_record() {
  Gen7FaultRecord f{0x4094, 0x12345000u | (1u << 11) | (0x5au << 3) | (2u << 1) | 1u};
  CHECK(f.valid() && f.ggtt() && f.page() == 0x12345000u && f.source() == 0x5a && f.type() == 2);
  CHECK(fault_register(0) == 0x4094 && fault_register(3) == 0x4394 && fault_register(4) == 0);
}

void test_clear() {
  RegisterModel m("bar0", 0x200000);
  constexpr uint32_t kStuck = 1u << 4;
  m.define(0x20b0).reset_value(0x13).write_one_to_clear(~kStuck);   // bit 4 stays set
  m.define(0x20b4).reset_value(0x100);
  m.define(0x2024).reset_value(0x7).write_one_to_clear();
  m.define(0x4094).reset_value(0x1235);
  m.define(0x4194).reset_value(0);
  m.define(0x4294).reset_value(0x9001);
  m.define(0x4394).reset_value(0x7);
  IntelGen7RawMmio mmio(m);
  Gen7ErrorState s;
  CHECK(capture_error_state(mmio, variant(0x0412), &s) == MemStatus::Ok);
  CHECK(s.eir == 0x13 && s.pgtbl_er == 7);
  m.clear_log();
  CHECK(clear_error_registers(mmio, variant(0x0412), &s) == MemStatus::Ok);
  CHECK(s.eir_stuck == kStuck);
  CHECK(m.wrote_exactly({{0x2024, 7}, {0x2064, s.engine[0].ipeir}, {0x12064, s.engine[1].ipeir}, {0x22064, s.engine[2].ipeir},
                         {0x1a064, s.engine[3].ipeir}, {0x20b0, 0x13}, {0x20b4, 0x110}, {0x4094, 0x1234}, {0x4194, 0}, {0x4294, 0x9000},
                         {0x4394, 0x6}}));
  CHECK(m.read_count(0x20b0) == 1 && m.read_count(0x20b4) == 1 && m.read_count(0x4094) == 1 && m.read_count(0x4394) == 1);
  CHECK(m.peek(0x2024) == 0 && (m.peek(0x4094) & 1u) == 0);
  // Nothing stuck: EMR is left alone.
  RegisterModel n("bar0", 0x200000);
  n.define(0x20b0).reset_value(0x3).write_one_to_clear();
  IntelGen7RawMmio nm(n);
  CHECK(capture_error_state(nm, variant(0x0162), &s) == MemStatus::Ok);
  n.clear_log();
  CHECK(clear_error_registers(nm, variant(0x0162), &s) == MemStatus::Ok && s.eir_stuck == 0 && n.writes_to(0x20b4).empty());
  CHECK(n.writes_to(0x4394).empty());   // (Ivy Bridge: three fault registers)
  // EIR reads all-ones; unreachable at each step.
  RegisterModel d("bar0", 0x200000);
  d.define(0x20b0).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
  IntelGen7RawMmio dm(d);
  CHECK(clear_error_registers(dm, variant(0x0162), &s) == MemStatus::Dead);
  for (uint32_t budget = 0; budget < 12; ++budget) {
    RegisterModel f("bar0", 0x200000);
    f.define(0x20b0).reset_value(0x10);   // (stuck: the EMR steps run)
    drivertest::FailingGen7Mmio failing(f, budget);
    CHECK(clear_error_registers(failing, variant(0x0162), &s) == MemStatus::NoWake);
  }
}

void test_log() {
  Gen7ErrorLog log;
  Gen7ErrorState a, b, out;
  a.eir = 1;
  b.eir = 2;
  CHECK(!log.has() && !log.read(&out));
  CHECK(log.store(a) && !log.store(b) && log.dropped() == 1);
  CHECK(log.read(&out) && out.eir == 1 && log.has());
  log.clear();
  CHECK(!log.has() && log.dropped() == 0 && log.store(b) && log.read(&out) && out.eir == 2);
  log.clear();
  // Several threads report at once: exactly one capture is kept.
  std::vector<std::thread> threads;
  std::atomic<int> kept{0};
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      Gen7ErrorState s;
      s.eir = static_cast<uint32_t>(t + 10);
      for (int i = 0; i < 50; ++i) {
        if (log.store(s)) kept.fetch_add(1);
        Gen7ErrorState r;
        (void)log.read(&r);
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(kept.load() == 1 && log.dropped() == 399 && log.read(&out) && out.eir >= 10 && out.eir < 18);
}

}  // namespace

int main() {
  test_capture();
  test_fault_record();
  test_clear();
  test_log();
  if (g_failed != 0) {
    printf("IntelGen7ErrorStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ErrorStateTest: all passed\n");
  return 0;
}
