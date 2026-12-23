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

// The power-up register list of the Adreno GMU unit (AdrenoGmuPowerUpList; docs/Hardware/Qualcomm/AdrenoGmu.md section 9.3 and AdrenoGmu.Tables.md
// section 4): the exact layout per generation (pairs, then triples pipe by pipe with the aperture selected for each pipe and cleared at the end,
// the A8xx slice), every catalog chip fitting, the perf-counter edits with RBBM_PERFCTR_CNTL kept last, the Peterson lock timing out, a corrupt
// length word, a full list, an allocation failure, and a CP thread taking the lock from its side while the host edits the list.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCpDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPowerUpList.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;
using Status = AdrenoGmuPowerUpList::Status;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

// The value a listed register holds in the model: its offset tagged, and for per-pipe registers the aperture it was read through.
uint32_t value_of(uint32_t reg) { return 0x5a000000u | reg; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  const ChipInfo& info;
  AdrenoGmuRegisterMap map;
  drivertest::FakeAdrenoGmuGpuMemory memory;
  AdrenoGmuPowerUpList list;
  uint32_t aperture_register;
  std::atomic<uint32_t> aperture{0};

  explicit World(uint32_t id) : info(*find_chip(id, {})) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, &cx};
    if (map.bind(info, info.power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    aperture_register = generation(info) == Generation::A8xx ? reg::gpu::kCpApertureCntlHostA8xx : reg::gpu::kCpApertureCntlHostA7xx;
    gpu.define(W(aperture_register)).on_write([this](uint64_t v) { aperture = static_cast<uint32_t>(v); });
    for (const tables::RegisterList* l : {info.ifpc, info.power_up})
      if (l)
        for (uint32_t r : l->registers) gpu.poke(W(r), value_of(r));
    if (info.dynamic)
      for (const tables::DynamicRegister& e : info.dynamic->entries)
        gpu.define(W(e.offset)).on_read([this, e](uint64_t) -> uint64_t { return value_of(e.offset) ^ (aperture.load() & 0xfff000u) << 8; });
  }
  uint32_t per_pipe(uint32_t reg, uint32_t read_aperture) const { return value_of(reg) ^ (read_aperture & 0xfff000u) << 8; }
};

void test_a740_layout() {
  World w(0x43050a01);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.memory.kinds[w.list.gpu_address()] == "priv");
  CHECK(w.memory.buffers[w.list.gpu_address()].size() == 8192);
  CHECK(w.list.word(0) == 0 && w.list.word(2047) == 0);
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  CHECK(w.list.filled());
  // No IFPC-only list on the A740, the 16 A7xx pairs, GRAS_NC_MODE_CNTL for BR then BV.
  CHECK(w.list.ifpc_count() == 0 && w.list.preemption_count() == 16 && w.list.dynamic_count() == 2);
  CHECK(w.list.word(3) == (16u << 8 | 2u << 16));
  CHECK(w.list.word(0) == 0 && w.list.word(1) == 0 && w.list.word(2) == 0);
  uint32_t at = 4;
  for (uint32_t r : tables::kA7xxPwrupReglistEntries) {
    CHECK(w.list.word(at) == r && w.list.word(at + 1) == value_of(r));
    at += 2;
  }
  CHECK(w.list.word(at) == 1u << 12 && w.list.word(at + 1) == 0x8602 && w.list.word(at + 2) == w.per_pipe(0x8602, 1u << 12));
  CHECK(w.list.word(at + 3) == 2u << 12 && w.list.word(at + 4) == 0x8602 && w.list.word(at + 5) == w.per_pipe(0x8602, 2u << 12));
  CHECK(w.list.word(at + 6) == 0);
  CHECK(w.gpu.writes_to(W(reg::gpu::kCpApertureCntlHostA7xx)) == (std::vector<uint64_t>{1u << 12, 2u << 12, 0}));
  // Only the aperture register is written while filling.
  CHECK(w.gpu.write_count() == 3);
  // A second fill does nothing.
  w.gpu.clear_log();
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  CHECK(w.gpu.accesses().empty());
  w.list.release(w.memory);
  CHECK(w.memory.buffers.empty() && !w.list.allocated());
}

void test_a750_ifpc_first() {
  World w(0x43051401);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  const uint32_t ifpc = static_cast<uint32_t>(sizeof(tables::kA750IfpcReglistEntries) / 4);
  CHECK(w.list.ifpc_count() == ifpc && w.list.preemption_count() == 16 && w.list.dynamic_count() == 2);
  CHECK(w.list.word(4) == tables::kA750IfpcReglistEntries[0] && w.list.word(5) == value_of(tables::kA750IfpcReglistEntries[0]));
  CHECK(w.list.word(4 + ifpc * 2) == tables::kA7xxPwrupReglistEntries[0]);
}

void test_a830_pipes_and_slice() {
  World w(0x44050001);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info, 0) == Status::BadInput);
  CHECK(!w.list.filled() && w.gpu.accesses().empty());
  CHECK(w.list.fill(w.map, w.info, 0b110) == Status::Ok);   // first enabled slice: 1
  uint32_t expected_dynamic = 0;
  for (uint32_t pipe = 0; pipe < tables::kPipeCount; ++pipe)
    for (const tables::DynamicRegister& e : tables::kA830DynPwrupReglistEntries) expected_dynamic += (e.pipes >> pipe) & 1;
  CHECK(w.list.dynamic_count() == expected_dynamic && w.list.static_dynamic_count() == expected_dynamic);
  const uint32_t pairs = w.list.ifpc_count() + w.list.preemption_count();
  CHECK(w.list.ifpc_count() == sizeof(tables::kA830IfpcReglistEntries) / 4);
  CHECK(w.list.preemption_count() == sizeof(tables::kA830PwrupReglistEntries) / 4);
  // Triples pipe by pipe, each pipe walking the catalog in order; the aperture word names the pipe only, the read went through pipe + slice 1.
  uint32_t at = 4 + pairs * 2;
  std::vector<uint64_t> selects;
  bool ok = true;
  for (uint32_t pipe = 0; pipe < tables::kPipeCount; ++pipe) {
    bool any = false;
    for (const tables::DynamicRegister& e : tables::kA830DynPwrupReglistEntries) {
      if (!((e.pipes >> pipe) & 1)) continue;
      const uint32_t read_aperture = (pipe + 1) << 12 | 1u << 16 | 1u << 23;
      any = true;
      ok &= w.list.word(at) == (pipe + 1) << 12 && w.list.word(at + 1) == e.offset && w.list.word(at + 2) == w.per_pipe(e.offset, read_aperture);
      at += 3;
    }
    if (any) selects.push_back((pipe + 1) << 12 | 1u << 16 | 1u << 23);
  }
  selects.push_back(0);
  CHECK(ok);
  CHECK(w.gpu.writes_to(W(reg::gpu::kCpApertureCntlHostA8xx)) == selects);
  CHECK(selects.size() == 8);   // the A830 list has entries for all seven pipes
}

void test_unsupported_and_failures() {
  {
    World w(0x06030001);   // A630: A6xx, Linux leaves the list empty
    CHECK(w.list.allocate(w.memory) == Status::Ok);
    CHECK(w.list.fill(w.map, w.info) == Status::Unsupported);
    CHECK(w.gpu.accesses().empty());
    CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x100, 1, false) == Status::NotFilled);
  }
  {
    World w(0x43050a01);
    CHECK(w.list.fill(w.map, w.info) == Status::NotAllocated);
    CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x100, 1, false) == Status::NotAllocated);
    CHECK(w.list.remove_perfcounter(w.map, w.time, 0, 0x100) == Status::NotAllocated);
    w.memory.fail_at = 0;
    CHECK(w.list.allocate(w.memory) == Status::NoMemory);
    CHECK(w.memory.buffers.empty() && !w.list.allocated());
    CHECK(w.list.allocate(w.memory) == Status::Ok);
    CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x100, 1, false) == Status::NotFilled);
  }
  // Every A7xx/A8xx chip of the catalog fits the buffer and the length fields.
  for (const ChipInfo& chip : chip_catalog()) {
    if (generation(chip) == Generation::A6xx) continue;
    World w(chip.chip_id);
    CHECK(w.list.allocate(w.memory) == Status::Ok);
    const Status s = w.list.fill(w.map, w.info, 1);
    if (s != Status::Ok) printf("chip 0x%08x fill %d\n", chip.chip_id, static_cast<int>(s));
    CHECK(s == Status::Ok);
    CHECK(w.list.ifpc_count() + w.list.preemption_count() == (w.info.ifpc ? w.info.ifpc->registers.size() : 0) +
                                                                (w.info.power_up ? w.info.power_up->registers.size() : 0));
  }
}

void test_perfcounters() {
  World w(0x43050a01);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  const uint32_t first = 4 + 16 * 2 + 2 * 3;
  const uint32_t cntl = kRbbmPerfctrCntlA7xx;
  w.gpu.clear_log();
  CHECK(w.list.set_perfcounter(w.map, w.time, 1u << 12, 0x9e40, 7, true) == Status::Ok);
  CHECK(w.list.dynamic_count() == 4 && w.list.perfcounters() == 1);
  CHECK(w.list.word(first) == 1u << 12 && w.list.word(first + 1) == 0x9e40 && w.list.word(first + 2) == 7);
  CHECK(w.list.word(first + 3) == 0 && w.list.word(first + 4) == cntl && w.list.word(first + 5) == 1);
  CHECK(w.gpu.wrote_exactly({{W(cntl), 1}, {W(0x9e40), 7}}));
  CHECK(w.list.word(1) == 0);   // the lock was released
  // A second counter goes in front of RBBM_PERFCTR_CNTL; the register is not written again.
  w.gpu.clear_log();
  CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x0500 + 0x40, 3, false) == Status::Ok);
  CHECK(w.list.dynamic_count() == 5 && w.list.perfcounters() == 2);
  CHECK(w.list.word(first + 3) == 0 && w.list.word(first + 4) == 0x540 && w.list.word(first + 5) == 3);
  CHECK(w.list.word(first + 7) == cntl && w.list.word(first + 8) == 1);
  CHECK(w.gpu.write_count() == 0);
  // The same select on another aperture is another entry; the same (aperture, select) is an update in place.
  CHECK(w.list.set_perfcounter(w.map, w.time, 2u << 12, 0x9e40, 9, false) == Status::Ok);
  CHECK(w.list.dynamic_count() == 6);
  CHECK(w.list.set_perfcounter(w.map, w.time, 1u << 12, 0x9e40, 11, false) == Status::Ok);
  CHECK(w.list.dynamic_count() == 6 && w.list.word(first + 2) == 11);
  CHECK(w.list.word(first + 10) == cntl);
  // Remove the first: the others keep their order, RBBM_PERFCTR_CNTL stays last, the freed triple is cleared.
  CHECK(w.list.remove_perfcounter(w.map, w.time, 1u << 12, 0x9e40) == Status::Ok);
  CHECK(w.list.dynamic_count() == 5);
  CHECK(w.list.word(first + 1) == 0x540 && w.list.word(first + 4) == 0x9e40 && w.list.word(first + 3) == 2u << 12);
  CHECK(w.list.word(first + 7) == cntl && w.list.word(first + 9) == 0 && w.list.word(first + 10) == 0);
  CHECK(w.list.remove_perfcounter(w.map, w.time, 1u << 12, 0x9e40) == Status::NotFound);
  CHECK(w.list.restore_perfctr_cntl(w.map));
  w.gpu.clear_log();
  CHECK(w.list.remove_perfcounter(w.map, w.time, 0, 0x540) == Status::Ok);
  CHECK(w.list.remove_perfcounter(w.map, w.time, 2u << 12, 0x9e40) == Status::Ok);
  CHECK(w.list.dynamic_count() == 2 && w.list.perfcounters() == 0);
  for (uint32_t i = first; i < first + 9; ++i) CHECK(w.list.word(i) == 0);
  CHECK(w.gpu.wrote_exactly({{W(cntl), 0}}));
  CHECK(!w.list.restore_perfctr_cntl(w.map));
  // The static part was never touched.
  CHECK(w.list.word(4) == tables::kA7xxPwrupReglistEntries[0] && w.list.word(first - 3) == 2u << 12);
}

void test_a8xx_perfctr_cntl() {
  World w(0x44050001);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info, 1) == Status::Ok);
  const uint32_t first = 4 + (w.list.ifpc_count() + w.list.preemption_count()) * 2 + w.list.static_dynamic_count() * 3;
  CHECK(w.list.set_perfcounter(w.map, w.time, aperture_value(Generation::A8xx, CpPipe::Bv), 0x9e40, 1, false) == Status::Ok);
  CHECK(w.list.word(first) == 2u << 12 && w.list.word(first + 4) == kRbbmPerfctrCntlA8xx);
  CHECK(w.gpu.writes_to(W(kRbbmPerfctrCntlA8xx)) == (std::vector<uint64_t>{1}));
}

uint32_t* raw_word(drivertest::FakeAdrenoGmuGpuMemory& memory, uint64_t address, uint32_t index) {
  return reinterpret_cast<uint32_t*>(memory.buffers[address].data()) + index;
}

void test_lock() {
  World w(0x43050a01);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  const uint64_t address = w.list.gpu_address();
  // The CP holds the lock and it is its turn: the host gives up after 1 s and withdraws its request; nothing changed.
  *raw_word(w.memory, address, 0) = 1;
  const uint64_t before = w.time.now_us();
  w.gpu.clear_log();
  CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x540, 1, true) == Status::Busy);
  CHECK(w.time.now_us() - before >= AdrenoGmuPowerUpList::kLockTimeoutUs);
  CHECK(w.time.now_us() - before <= AdrenoGmuPowerUpList::kLockTimeoutUs + 100);
  CHECK(w.list.word(1) == 0 && w.list.dynamic_count() == 2 && w.list.perfcounters() == 0);
  CHECK(w.gpu.accesses().empty());
  // The CP lets go after 300 ms: the host gets the lock then.
  w.time.at(300'000, [&] { __atomic_store_n(raw_word(w.memory, address, 0), 0u, __ATOMIC_SEQ_CST); });
  CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x540, 1, false) == Status::Ok);
  CHECK(w.list.perfcounters() == 1);
  // The CP still wants the lock (gpu_req = 1) but asked after the host and so gave it the turn (turn = 1): the host proceeds at its next look.
  *raw_word(w.memory, address, 0) = 1;
  w.time.at(25, [&] { __atomic_store_n(raw_word(w.memory, address, 2), 1u, __ATOMIC_SEQ_CST); });
  const uint64_t start = w.time.now_us();
  CHECK(w.list.lock(w.time));
  CHECK(w.time.now_us() - start <= 30);
  CHECK(w.list.word(1) == 1);
  w.list.unlock();
  CHECK(w.list.word(1) == 0);
}

void test_corrupt_and_full() {
  World w(0x43050a01);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  const uint64_t address = w.list.gpu_address();
  *raw_word(w.memory, address, 3) = 16u << 8 | 9u << 16;   // a dynamic count this object never wrote
  CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x540, 1, false) == Status::Corrupt);
  CHECK(w.list.remove_perfcounter(w.map, w.time, 0, 0x540) == Status::Corrupt);
  CHECK(w.list.word(1) == 0);
  *raw_word(w.memory, address, 3) = 16u << 8 | 2u << 16;
  // Fill to the last dword: (2044 - 38 - 3) / 3 counters fit with RBBM_PERFCTR_CNTL behind them.
  uint32_t added = 0;
  Status s = Status::Ok;
  while ((s = w.list.set_perfcounter(w.map, w.time, 0, 0x10000 + added, added, false)) == Status::Ok) ++added;
  CHECK(s == Status::Full);
  CHECK(added == (AdrenoGmuPowerUpList::kCapacityDwords - 38 - 3) / 3);
  CHECK(w.list.dynamic_count() == 2 + added + 1);
  const uint32_t last = 4 + 32 + 6 + added * 3;
  CHECK(w.list.word(last + 1) == kRbbmPerfctrCntlA7xx);
  CHECK(w.list.word(1) == 0);
  // Removing one makes room again.
  CHECK(w.list.remove_perfcounter(w.map, w.time, 0, 0x10000) == Status::Ok);
  CHECK(w.list.set_perfcounter(w.map, w.time, 0, 0x20000, 1, false) == Status::Ok);
  CHECK(w.list.word(last + 1) == kRbbmPerfctrCntlA7xx);
}

// Real time for the threaded test: the host's 1 s lock limit must not run out in fake time while the CP thread is merely descheduled.
class RealTime final : public driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

// The CP side of the lock (section 9.3): gpu_req = 1, turn = 1, wait while cpu_req and turn == 1; read the list; gpu_req = 0. Inside, the list
// must always be whole: the dynamic count covers RBBM_PERFCTR_CNTL as the last triple whenever counters are listed.
void test_cp_thread() {
  World w(0x43050a01);
  CHECK(w.list.allocate(w.memory) == Status::Ok);
  CHECK(w.list.fill(w.map, w.info) == Status::Ok);
  uint32_t* words = raw_word(w.memory, w.list.gpu_address(), 0);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> reads{0}, broken{0};
  std::thread cp([&] {
    while (!stop.load()) {
      __atomic_store_n(&words[0], 1u, __ATOMIC_SEQ_CST);
      __atomic_store_n(&words[2], 1u, __ATOMIC_SEQ_CST);
      while (__atomic_load_n(&words[1], __ATOMIC_SEQ_CST) != 0 && __atomic_load_n(&words[2], __ATOMIC_SEQ_CST) == 1) std::this_thread::yield();
      const uint32_t dynamic = __atomic_load_n(&words[3], __ATOMIC_SEQ_CST) >> 16;
      if (dynamic > 2) {
        const uint32_t last = 4 + 32 + (dynamic - 1) * 3;
        if (__atomic_load_n(&words[last + 1], __ATOMIC_SEQ_CST) != kRbbmPerfctrCntlA7xx ||
            __atomic_load_n(&words[last + 2], __ATOMIC_SEQ_CST) != 1 || dynamic == 3)
          ++broken;
        if (__atomic_load_n(&words[last + 4], __ATOMIC_SEQ_CST) != 0) ++broken;   // nothing listed past the end
      } else if (dynamic != 2) {
        ++broken;
      }
      ++reads;
      __atomic_store_n(&words[0], 0u, __ATOMIC_SEQ_CST);
      std::this_thread::yield();
    }
  });
  RealTime time;
  uint32_t busy = 0;
  for (uint32_t round = 0; round < 400; ++round) {
    for (uint32_t i = 0; i < 4; ++i) busy += w.list.set_perfcounter(w.map, time, (i & 1) << 12, 0x9e40 + i, round, false) != Status::Ok;
    for (uint32_t i = 0; i < 4; ++i) busy += w.list.remove_perfcounter(w.map, time, (i & 1) << 12, 0x9e40 + i) != Status::Ok;
  }
  stop = true;
  cp.join();
  CHECK(busy == 0);
  CHECK(broken.load() == 0);
  CHECK(reads.load() > 0);
  CHECK(w.list.dynamic_count() == 2 && w.list.perfcounters() == 0);
}

}  // namespace

int main() {
  test_a740_layout();
  test_a750_ifpc_first();
  test_a830_pipes_and_slice();
  test_unsupported_and_failures();
  test_perfcounters();
  test_a8xx_perfctr_cntl();
  test_lock();
  test_corrupt_and_full();
  test_cp_thread();
  if (g_failed) {
    printf("AdrenoGmuPowerUpListTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuPowerUpListTest: all passed\n");
  return 0;
}
