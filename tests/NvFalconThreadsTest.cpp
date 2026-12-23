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

// Several threads driving different falcons of one GPU at once (checklist item N1): SEC2, GSP, NVDEC and PMU of a TU104 each get a thread
// that resets its falcon, uploads code and data, reads the data back, boots it and checks the mailbox, over and over. The falcons share
// BAR0, the clock and above all PMC_ENABLE (0x000200), whose bits every reset changes with a read-modify-write; a lost write leaves a
// falcon held in reset, which the models report. Run it under ThreadSanitizer as well (the status file says how).
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;

static std::atomic<int> g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

constexpr int kRounds = 200;

struct Unit {
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
};

void run(Unit& unit, uint32_t seed) {
  std::vector<uint8_t> code(0x200), data(0x100), back(0x100);
  for (int round = 0; round < kRounds; ++round) {
    for (size_t i = 0; i < code.size(); ++i) code[i] = static_cast<uint8_t>(seed + round + i);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(seed * 7 + round * 3 + i);
    NvFalconStatus status = unit.falcon->reset();
    CHECK(status == NvFalconStatus::Ok);
    if (status != NvFalconStatus::Ok) return;
    CHECK(unit.falcon->imem_write(0, ConstByteView(code.data(), code.size()), 0, false) == NvFalconStatus::Ok);
    CHECK(unit.falcon->dmem_write(0x40, ConstByteView(data.data(), data.size())) == NvFalconStatus::Ok);
    CHECK(unit.falcon->dmem_read(0x40, ByteView(back.data(), back.size())) == NvFalconStatus::Ok);
    CHECK(back == data);
    NvFalconBoot boot;
    boot.has_mailbox0 = true;
    boot.mailbox0 = seed + static_cast<uint32_t>(round);
    NvFalconBootResult result;
    CHECK(unit.falcon->boot(boot, &result) == NvFalconStatus::Ok);
    // The model's firmware answers with MAILBOX0 + its first DMEM byte at 0x40 (so the data it ran with is the data written).
    CHECK(result.mailbox0 == boot.mailbox0 + data[0]);
  }
}

void test_four_falcons() {
  FakeNvGpu gpu(0x16400000);
  NvFalconChip chip;
  CHECK(nv_falcon_chip(0x164, &chip));
  struct Engine {
    NvFalconEngine engine;
    uint32_t enable_mask, ptop_base;
  };
  const Engine engines[] = {{NvFalconEngine::Sec2, 1u << 22, 0}, {NvFalconEngine::Gsp, 0, 0}, {NvFalconEngine::Nvdec, 1u << 15, 0x084000},
                            {NvFalconEngine::Pmu, 1u << 13, 0}};
  std::vector<Unit> units(4);
  uint32_t all_bits = 0;
  for (size_t i = 0; i < 4; ++i) {
    NvFalconEngineSpec spec;
    spec.enable_mask = engines[i].enable_mask;
    spec.ptop_base = engines[i].ptop_base;
    CHECK(nv_falcon_config(chip, engines[i].engine, spec, &units[i].config) == NvFalconStatus::Ok);
    FakeNvFalcon::Options o;
    o.base = units[i].config.base;
    o.falcon2 = units[i].config.falcon2;
    o.pmc_mask = units[i].config.pmc_enable;
    o.engine_reset = units[i].config.engine_reset;
    o.fbif = units[i].config.fbif ? units[i].config.fbif : o.fbif;
    o.imem_bytes = 0x4000;
    o.dmem_bytes = 0x4000;
    o.scrub_us = 20;
    all_bits |= units[i].config.pmc_enable;
    units[i].model = std::make_unique<FakeNvFalcon>(gpu, o);
    units[i].model->on_start = [](FakeNvFalcon& f) { f.halt(f.mailbox0_at_start() + f.dmem(0x40, 1)[0]); };
    units[i].falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, units[i].config);
    CHECK(units[i].falcon->probe() == NvFalconStatus::Ok);
  }
  // GSP resets through its ENGINE register only; the other three share PMC_ENABLE.
  CHECK(all_bits == ((1u << 22) | (1u << 15) | (1u << 13)) && units[1].config.pmc_enable == 0);
  std::vector<std::thread> threads;
  for (size_t i = 0; i < 4; ++i) threads.emplace_back([&units, i] { run(units[i], static_cast<uint32_t>(i * 0x40)); });
  for (auto& t : threads) t.join();
  // Every engine's bit survived the other resets.
  CHECK((gpu.bar.peek(0x200) & all_bits) == all_bits);
  for (const Unit& unit : units) {
    for (const auto& v : unit.model->violations()) printf("  %s: %s\n", unit.config.name, v.c_str());
    CHECK(unit.model->violations().empty());
    CHECK(unit.model->starts() == kRounds);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_four_falcons();
  if (g_failed) {
    printf("NvFalconThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvFalconThreadsTest: all passed\n");
  return 0;
}
