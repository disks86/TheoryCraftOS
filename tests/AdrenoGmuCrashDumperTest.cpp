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

// The CP crash dumper of the Adreno GMU unit (AdrenoGmuCrashDumper; docs/Hardware/Qualcomm/AdrenoGmu.md sections 9.4 and 10.14), against the
// crash-dumper model of tests/FakeAdrenoGmuCrashDumper.hpp: the exact script words, a selector write followed by range reads executed by the
// model, the run sequence per generation (A6xx/A7xx 0x900, A8xx 0x842), every refusal touching no register, the 10 ms timeout, the SQE halt
// after a hang, a full script, a full data area, bad registers and counts, and an allocation failure.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAdrenoGmuCrashDumper.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;
using Status = AdrenoGmuCrashDumper::Status;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  const ChipInfo& info;
  AdrenoGmuRegisterMap map;
  drivertest::FakeAdrenoGmuGpuMemory memory;
  drivertest::FakeAdrenoGmuCrashDumper cp;
  AdrenoGmuCrashDumper dumper;

  explicit World(uint32_t id) : info(*find_chip(id, {})), cp(gpu, memory, generation(info) == Generation::A8xx) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, &cx};
    if (map.bind(info, info.power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
  uint64_t word(uint64_t offset) {
    uint64_t value;
    memcpy(&value, memory.buffers[dumper.gpu_address()].data() + offset, 8);
    return value;
  }
};

void test_script_and_run_a740() {
  World w(0x43050a01);
  CHECK(w.dumper.allocate(w.memory) == Status::Ok);
  CHECK(w.memory.kinds[w.dumper.gpu_address()] == "rw");
  CHECK(w.memory.buffers[w.dumper.gpu_address()].size() == 1024 * 1024);
  for (uint32_t i = 0; i < 8; ++i) w.gpu.poke(W(0x8400 + i), 0xc0de0000u + i);
  w.gpu.poke(W(0x20), 0x1234);
  uint32_t first = 99, second = 99;
  CHECK(w.dumper.add_write(0x8000, 0xabcd) == Status::Ok);   // a selector
  CHECK(w.dumper.add_read(0x8400, 8, &first) == Status::Ok);
  CHECK(w.dumper.add_read(0x20, 1, &second) == Status::Ok);
  CHECK(first == 0 && second == 32 && w.dumper.data_used() == 36);
  CHECK(w.dumper.end_script() == Status::Ok);
  CHECK(w.dumper.entries() == 4);
  const uint64_t base = w.dumper.gpu_address();
  CHECK(w.word(0) == 0xabcd && w.word(8) == (uint64_t{0x8000} << 44 | uint64_t{1} << 21 | 1));
  CHECK(w.word(16) == base + 8192 && w.word(24) == (uint64_t{0x8400} << 44 | 8));
  CHECK(w.word(32) == base + 8192 + 32 && w.word(40) == (uint64_t{0x20} << 44 | 1));
  CHECK(w.word(48) == 0 && w.word(56) == 0);
  CHECK(w.dumper.add_write(1, 1) == Status::NotEnded);

  w.gpu.clear_log();
  AdrenoGmuCrashDumper::RunInput input;
  input.gpu_initialized = true;
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::Ok);
  CHECK(w.gpu.wrote_exactly({{W(0x900), base & 0xffffffff}, {W(0x901), base >> 32}, {W(0x902), 1}, {W(0x902), 0}}));
  CHECK(w.gpu.peek(W(0x8000)) == 0xabcd);   // the model executed the selector write
  CHECK(w.cp.runs == 1 && w.cp.writes_done == 1 && w.cp.reads_done == 2 && !w.cp.bad_script);
  CHECK(w.dumper.last_status() & 2);
  uint32_t values[8] = {};
  CHECK(w.dumper.data(first, ArrayView<uint32_t>(values, 8)));
  for (uint32_t i = 0; i < 8; ++i) CHECK(values[i] == 0xc0de0000u + i);
  uint32_t one = 0;
  CHECK(w.dumper.data(second, ArrayView<uint32_t>(&one, 1)) && one == 0x1234);
  CHECK(!w.dumper.data(second, ArrayView<uint32_t>(values, 2)));   // past what was read
  CHECK(!w.dumper.data(2, ArrayView<uint32_t>(&one, 1)));          // not a dword offset
  // A new script forgets the data.
  w.dumper.begin_script();
  CHECK(!w.dumper.data(first, ArrayView<uint32_t>(values, 1)));
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::NotEnded);
  w.dumper.release(w.memory);
  CHECK(w.memory.buffers.empty());
}

void test_a8xx_offsets_and_hang() {
  World w(0x44050001);   // A830
  CHECK(w.dumper.allocate(w.memory) == Status::Ok);
  uint32_t offset = 0;
  CHECK(w.dumper.add_read(0x100, 4, &offset) == Status::Ok);
  CHECK(w.dumper.end_script() == Status::Ok);
  AdrenoGmuCrashDumper::RunInput input;
  input.gpu_initialized = true;
  input.after_hang = true;
  const uint64_t base = w.dumper.gpu_address();
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::Ok);
  CHECK(w.gpu.wrote_exactly({{W(reg::gpu::kCpSqeCntlA8xx), 3}, {W(0x842), base & 0xffffffff}, {W(0x843), base >> 32}, {W(0x844), 1},
                             {W(0x844), 0}}));
  // The caller's SMMU state is the only stall check on A8xx.
  w.gpu.clear_log();
  input.smmu_stalled = true;
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::SmmuStalled);
  CHECK(w.gpu.write_count() == 0);
  // GX off (GMU_PWR_CLK_STATUS bits 0, 1): refused.
  input.smmu_stalled = false;
  w.gmu.poke(w.g(reg::gmu::kGmuPwrClkStatus), 3);
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::PowerOff);
  CHECK(w.gpu.write_count() == 0);
}

void test_refusals_and_timeout() {
  World w(0x43050a01);
  AdrenoGmuCrashDumper::RunInput input;
  input.gpu_initialized = true;
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::NotAllocated);
  uint32_t offset;
  CHECK(w.dumper.add_read(1, 1, &offset) == Status::NotAllocated);
  CHECK(w.dumper.end_script() == Status::NotAllocated);
  w.memory.fail_at = 0;
  CHECK(w.dumper.allocate(w.memory) == Status::NoMemory);
  CHECK(w.memory.buffers.empty());
  CHECK(w.dumper.allocate(w.memory) == Status::Ok);
  uint32_t read_at = 1;
  CHECK(w.dumper.add_read(0x20, 1, &read_at) == Status::Ok && read_at == 0);
  CHECK(w.dumper.end_script() == Status::Ok);
  CHECK(w.dumper.end_script() == Status::NotEnded);
  // Not initialized, SMMU stalled (RBBM_STATUS3 bit 24), GX off (A7xx bits 0 and 1): no register written.
  input.gpu_initialized = false;
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::NotInitialized);
  input.gpu_initialized = true;
  w.gpu.poke(W(reg::gpu::kRbbmStatus3), 1u << 24);
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::SmmuStalled);
  w.gpu.poke(W(reg::gpu::kRbbmStatus3), 0);
  w.gmu.poke(w.g(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0);
  w.gmu.poke(w.g(w.map.set().gx_status), 1);
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::PowerOff);
  CHECK(w.gpu.write_count() == 0);
  w.gmu.poke(w.g(w.map.set().gx_status), 0);
  // The CP never finishes: 10 ms of 100 us polls, then CNTL back to 0.
  w.cp.hang = true;
  const uint64_t before = w.time.now_us();
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::Timeout);
  CHECK(w.time.now_us() - before >= 10'000 && w.time.now_us() - before <= 10'100);
  CHECK(w.gpu.writes_to(W(0x902)) == (std::vector<uint64_t>{1, 0}));
  uint32_t value = 0;
  CHECK(!w.dumper.data(0, ArrayView<uint32_t>(&value, 1)));   // a timed-out run leaves no valid data
  w.cp.hang = false;
  w.gpu.poke(W(0x20), 0x77);
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::Ok);
  CHECK(w.dumper.data(0, ArrayView<uint32_t>(&value, 1)) && value == 0x77);
}

void test_a6xx_sptprac() {
  World w(0x06030001);   // A630: SPTPRAC status (bits 2 and 4 mean off)
  CHECK(w.dumper.allocate(w.memory) == Status::Ok);
  CHECK(w.dumper.end_script() == Status::Ok);
  AdrenoGmuCrashDumper::RunInput input;
  input.gpu_initialized = true;
  w.gmu.poke(w.g(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 1u << 4);
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::PowerOff);
  w.gmu.poke(w.g(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0);
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::Ok);
  CHECK(w.cp.runs == 1);
}

void test_limits() {
  World w(0x43050a01);
  CHECK(w.dumper.allocate(w.memory) == Status::Ok);
  uint32_t offset = 0;
  CHECK(w.dumper.add_write(1u << 20, 0) == Status::BadRegister);
  CHECK(w.dumper.add_read(1u << 20, 1, &offset) == Status::BadRegister);
  CHECK(w.dumper.add_read((1u << 20) - 2, 3, &offset) == Status::BadRegister);
  CHECK(w.dumper.add_read(0, 0, &offset) == Status::BadCount);
  CHECK(w.dumper.add_read(0, 1u << 21, &offset) == Status::BadCount);
  CHECK(w.dumper.entries() == 0);
  // The data area: 1 MiB - 8 KiB.
  CHECK(w.dumper.add_read(0, AdrenoGmuCrashDumper::kDataBytes / 4, &offset) == Status::Ok);
  CHECK(w.dumper.add_read(0, 1, &offset) == Status::DataFull);
  // The script: 511 entries and the end entry.
  w.dumper.begin_script();
  uint32_t added = 0;
  while (w.dumper.add_write(0x10, added) == Status::Ok) ++added;
  CHECK(added == AdrenoGmuCrashDumper::kMaxEntries - 1);
  CHECK(w.dumper.add_read(0, 1, &offset) == Status::ScriptFull);
  CHECK(w.dumper.end_script() == Status::Ok);
  CHECK(w.dumper.entries() == AdrenoGmuCrashDumper::kMaxEntries);
  AdrenoGmuCrashDumper::RunInput input;
  input.gpu_initialized = true;
  CHECK(w.dumper.run(w.map, w.info, w.info.power, w.time, input) == Status::Ok);
  CHECK(w.cp.writes_done == added && !w.cp.bad_script);
  CHECK(w.gpu.peek(W(0x10)) == added - 1);
}

}  // namespace

int main() {
  test_script_and_run_a740();
  test_a8xx_offsets_and_hang();
  test_refusals_and_timeout();
  test_a6xx_sptprac();
  test_limits();
  if (g_failed) {
    printf("AdrenoGmuCrashDumperTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuCrashDumperTest: all passed\n");
  return 0;
}
