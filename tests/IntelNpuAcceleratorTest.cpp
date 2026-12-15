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

// The Intel NPU from the top to the tiles: IntelNpuAccelerator has its programs compiled, IntelNpuExecutor and IntelNpuDevice hand them to a pretend NPU
// (IntelNpuSim.hpp), and that carries them out (VpuSim.hpp) from the same bytes, through the MMU tables, a real one would get. Also what can go wrong on the way.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuAccelerator.hpp"
#include "IntelNpuSim.hpp"
#include "NpuTestCpu.hpp"
#include "VpuSim.hpp"

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__) && ++g_failed < 40) printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); } while (0)

static uint32_t g_random = 99;
static std::vector<int8_t> numbers(size_t n) {
  std::vector<int8_t> v(n);
  for (int8_t& b : v) g_random = g_random * 1664525u + 1013904223u, b = static_cast<int8_t>(g_random >> 24);
  return v;
}
static ArrayView<const int8_t> view(const std::vector<int8_t>& v) { return ArrayView<const int8_t>(v.data(), v.size()); }

// Counts what is allocated, to see that all of it comes back.
struct CountingAllocator final : allocators::IAllocator {
  TestAllocator& under;
  std::atomic<int> live{0};
  uint64_t refuse_from = UINT64_MAX;  // a size
  explicit CountingAllocator(TestAllocator& a) : under(a) {}
  void* count(void* p) { live += p != nullptr; return p; }
  void* allocate(uint64_t size) override { return size >= refuse_from ? nullptr : count(under.allocate(size)); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return size >= refuse_from ? nullptr : count(under.allocate_aligned(size, alignment)); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return count(under.allocate_dma(size, alignment)); }
  void deallocate(void* p) override { live -= p != nullptr; under.deallocate(p); }
};

struct Machine {
  Rig rig;
  CountingAllocator memory{rig.alloc};
  StepClock clock;
  TestCpu cpu;
  TestScheduler scheduler;
  std::unique_ptr<VpuSim> tiles;
  std::unique_ptr<IntelNpuExecutor> executor;
  std::unique_ptr<IntelNpuAccelerator> unit;
  uint32_t jobs = 0, tiles_used = 0;
  bool wrong = false, silent = false;

  explicit Machine(uint16_t id, uint32_t fused_off = 0) : rig(id) {
    rig.config.snoop = false;
    if (fused_off) rig.npu.btrs.regs[0x150] = 1 | fused_off << 1;
    rig.dev = UniquePointer<IntelNpuDevice>::make(rig.alloc, rig.config);
    CHECK(rig.boot());
    IntelNpuExecutor::Config config;
    config.clock = &clock, config.wait_tries = 50;
    executor = std::make_unique<IntelNpuExecutor>(rig.d(), memory, config);
    unit = std::make_unique<IntelNpuAccelerator>(cpu, scheduler, *executor, memory);
    rig.npu.run_job = [this](uint32_t ssid, uint64_t commands) {
      const auto walk = [&](uint64_t address, uint64_t bytes, bool write, auto part) {
        for (uint64_t done = 0; done < bytes;) {
          uint64_t pa = 0;
          const uint64_t n = std::min(bytes - done, 4096 - (address + done) % 4096);
          if (!rig.npu.translate(0, ssid, address + done, write, &pa)) return false;
          part(reinterpret_cast<uint8_t*>(pa), done, n);
          done += n;
        }
        return true;
      };
      if (!tiles)
        tiles = std::make_unique<VpuSim>(rig.npu.platform.ip == IntelNpuIp::Ip40xx, nullptr, nullptr);
      tiles->read_memory = [=](uint64_t a, uint8_t* to, uint64_t n) { return walk(a, n, false, [&](const uint8_t* p, uint64_t at, uint64_t k) { std::copy(p, p + k, to + at); }); };
      tiles->write_memory = [=, this](uint64_t a, const uint8_t* from, uint64_t n) {
        return walk(a, n, true, [&](uint8_t* p, uint64_t at, uint64_t k) { std::copy(from + at, from + at + k, p), *p ^= wrong; });
      };
      ++jobs;
      if (tiles->run(commands)) return 0u;
      printf("job refused: %s\n", tiles->error.c_str());
      return 5u;
    };
  }
  int finish() {
    unit.reset(), executor.reset();
    return memory.live;
  }
};

static void check_kept(Machine& m, uint32_t rows, uint32_t columns, uint32_t count) {
  const std::vector<int8_t> a = numbers(size_t{rows} * columns), v = numbers(size_t{count} * columns);
  const auto id = m.unit->keep_matrix(view(a), rows, columns);
  CHECK(id != 0 && m.unit->multiply_matrix(id, view(v), count));
  const uint32_t strips = (columns + 255) / 256;
  std::vector<int32_t> sums(size_t{strips} * count);
  uint32_t wrong = 0;
  for (uint32_t r = 0; r < rows; ++r) {
    CHECK(m.unit->matrix_sums(r, ArrayView<int32_t>(sums.data(), sums.size())));
    for (uint32_t t = 0; t < count; ++t)
      for (uint32_t s = 0; s < strips; ++s) {
        int32_t sum = 0;
        for (uint32_t k = s * 256; k < std::min(columns, (s + 1) * 256); ++k) sum += a[size_t{r} * columns + k] * v[size_t{t} * columns + k];
        wrong += sum != sums[size_t{s} * count + t];
      }
  }
  CHECK(wrong == 0);
  CHECK(!m.unit->matrix_sums(rows, ArrayView<int32_t>(sums.data(), sums.size())));
  CHECK(!m.unit->matrix_sums(0, ArrayView<int32_t>(sums.data(), sums.size() - 1)));
  m.unit->drop_matrix(id);
  CHECK(!m.unit->multiply_matrix(id, view(v), count) && m.unit->computes_in_hardware());
}

static void test_works() {
  // Meteor Lake, Arrow Lake, Lunar Lake, and one of those with two tiles fused off.
  const struct { uint16_t id; uint32_t fused, tiles; } machines[] = {{0x7D1D, 0, 2}, {0xAD1D, 0, 2}, {0x643E, 0, 6}, {0x643E, 0x30, 4}};
  for (const auto& c : machines) {
    Machine m(c.id, c.fused);
    CHECK(!m.unit->computes_in_hardware());
    const bool started = m.unit->start();
    if (!started) printf("start: %s, %s\n", m.unit->problem(), intel_npu_run_status_name(m.unit->failed_run().status));
    CHECK(started && m.unit->computes_in_hardware() && m.jobs == 3 && m.unit->compute_units() == c.tiles && m.unit->busy_us() > 0 && m.unit->start() && m.jobs == 3);
    if (!started) continue;
    check_kept(m, 1, 1, 1);
    check_kept(m, 576, 576, 1);
    check_kept(m, 33, 1000, 9);
    check_kept(m, 1500, 257, 3);
    if (c.id == 0xAD1D || c.fused) { CHECK(m.finish() == 0); continue; }
    check_kept(m, 400, 256, 64);
    // Several matrices at once, used in turn, as a network's layers are.
    {
      const std::vector<int8_t> a = numbers(64 * 300), b = numbers(32 * 300), v = numbers(300);
      const auto first = m.unit->keep_matrix(view(a), 64, 300), second = m.unit->keep_matrix(view(b), 32, 300);
      CHECK(first && second && first != second);
      for (int round = 0; round < 3; ++round)
        for (const auto& [id, from] : {std::pair{first, &a}, std::pair{second, &b}}) {
          int32_t sums[2] = {}, sum = 0;
          for (int k = 0; k < 256; ++k) sum += (*from)[31 * 300 + k] * v[k];
          CHECK(m.unit->multiply_matrix(id, view(v), 1) && m.unit->matrix_sums(31, ArrayView<int32_t>(sums)) && sums[0] == sum);
        }
    }
    // The plain multiplication: a large one on the NPU, a small one on the CPU, the same sums.
    for (const uint32_t rows : {200u, 3u}) {
      const uint32_t k = 300, n = 100, before = m.jobs;
      const std::vector<int8_t> a = numbers(size_t{rows} * k), b = numbers(size_t{k} * n);
      std::vector<int32_t> got(size_t{rows} * n);
      CHECK(m.unit->matmul_i8(view(a), view(b), ArrayView<int32_t>(got.data(), got.size()), rows, n, k));
      CHECK(m.jobs == before + (rows == 200 ? 2 : 0));
      uint32_t wrong = 0;
      for (uint32_t i = 0; i < rows; ++i)
        for (uint32_t j = 0; j < n; ++j) {
          int32_t sum = 0;
          for (uint32_t x = 0; x < k; ++x) sum += a[size_t{i} * k + x] * b[size_t{x} * n + j];
          wrong += sum != got[size_t{i} * n + j];
        }
      CHECK(wrong == 0);
    }
    // What does not fit is refused, and the unit goes on working.
    const std::vector<int8_t> few = numbers(100);
    CHECK(!m.unit->keep_matrix(view(few), 101, 1) && !m.unit->keep_matrix(view(few), 0, 1) && !m.unit->keep_matrix(view(few), 1, 0) && !m.unit->keep_matrix(view(few), 1, 101) &&
          !m.unit->keep_matrix(view(few), 0xFFFFFFFF, 1) && !m.unit->keep_matrix(view(few), 1, 0xFFFFFFFF));
    const auto id = m.unit->keep_matrix(view(few), 10, 10);
    CHECK(id && !m.unit->multiply_matrix(id, view(few), 11) && !m.unit->multiply_matrix(id, view(few), 0) && !m.unit->multiply_matrix(id, view(few), 65) && m.unit->multiply_matrix(id, view(few), 10));
    m.memory.refuse_from = 1 << 20;
    const std::vector<int8_t> many = numbers(2048 * 600);
    CHECK(!m.unit->keep_matrix(view(many), 2048, 600) && m.unit->computes_in_hardware() && m.unit->multiply_matrix(id, view(few), 10));
    m.memory.refuse_from = UINT64_MAX;
    CHECK(m.finish() == 0);
  }
}

static void test_failures() {
  // A generation without a compiler.
  for (const uint16_t id : {0xB03E, 0xD71D}) {
    Machine m(id);
    CHECK(!m.unit->start() && !m.unit->computes_in_hardware() && m.jobs == 0 && strstr(m.unit->problem(), "no compiler") && m.finish() == 0);
  }
  for (const uint16_t id : {0x7D1D, 0x643E}) {
    {  // the NPU computes something else
      Machine m(id);
      m.wrong = true;
      CHECK(!m.unit->start() && !strcmp(m.unit->problem(), "wrong result") && m.unit->failed_run().status == IntelNpuExecutor::Status::Ok && m.finish() == 0);
    }
    {  // the firmware refuses the program
      Machine m(id);
      m.rig.npu.job_status = 7;
      CHECK(!m.unit->start() && !strcmp(m.unit->problem(), "run") && m.unit->failed_run().status == IntelNpuExecutor::Status::Failed && m.unit->failed_run().firmware_status == 7 && m.finish() == 0);
    }
    {  // no memory
      Machine m(id);
      m.memory.refuse_from = 4096;
      CHECK(!m.unit->start() && strstr(m.unit->problem(), "memory") && m.jobs == 0 && m.finish() == 0);
      m.memory.refuse_from = UINT64_MAX;
    }
    // In the middle of its work it stops answering, or its context faults: the CPU takes over.
    for (const bool faults : {false, true}) {
      Machine m(id);
      CHECK(m.unit->start());
      const std::vector<int8_t> a = numbers(512 * 512), b = numbers(512 * 64);
      const auto kept = m.unit->keep_matrix(view(a), 512, 512);
      if (faults) m.rig.npu.job_status = 0xE;
      else m.rig.npu.jobs_stall = true;
      CHECK(!m.unit->multiply_matrix(kept, view(b), 64) && !m.unit->computes_in_hardware());
      CHECK(m.unit->failed_run().status == (faults ? IntelNpuExecutor::Status::Faulted : IntelNpuExecutor::Status::Timeout));
      CHECK(!m.unit->multiply_matrix(kept, view(b), 64) && !m.unit->keep_matrix(view(a), 512, 512));
      std::vector<int32_t> c(512 * 64);
      CHECK(m.unit->matmul_i8(view(a), view(b), ArrayView<int32_t>(c.data(), c.size()), 512, 64, 512));
      int32_t sum = 0;
      for (int x = 0; x < 512; ++x) sum += a[511 * 512 + x] * b[x * 64 + 63];
      CHECK(c[511 * 64 + 63] == sum);
      // Started anew it works again.
      m.rig.npu.job_status = 0, m.rig.npu.jobs_stall = false;
      CHECK(m.unit->start());
      check_kept(m, 40, 300, 2);
      CHECK(m.finish() == 0);
    }
  }
}

// Buffers by themselves: where they are, what the NPU may do with them, and what becomes of them when their context is lost.
static void test_buffers() {
  for (const uint16_t id : {0x7D1D, 0x643E}) {
    Machine m(id);
    using Space = IntelNpuExecutor::Space;
    IntelNpuExecutor& e = *m.executor;
    IntelNpuExecutor::Buffer program = e.create_buffer(100, Space::Programs, false), data = e.create_buffer(5000, Space::Data, true);
    const IntelNpuMemoryMap map = IntelNpuMemoryMap::for_ip(m.rig.npu.platform.ip);
    CHECK(program.memory.size() == 4096 && data.memory.size() == 8192 && map.user.contains(program.address, 4096) && map.dma.contains(data.address, 8192));
    uint64_t pa = 0;
    const uint32_t ssid = 2;
    CHECK(m.rig.npu.translate(0, ssid, data.address + 4097, true, &pa, true) && pa == reinterpret_cast<uint64_t>(data.memory.data()) + 4097);
    CHECK(m.rig.npu.translate(0, ssid, program.address, false, &pa, true) && !m.rig.npu.translate(0, ssid, program.address, true, &pa, true));
    CHECK(e.create_buffer(0, Space::Data, true).empty() && e.create_buffer(UINT64_MAX, Space::Data, true).empty());
    m.rig.npu.run_job = nullptr;
    CHECK(e.run(program).status == IntelNpuExecutor::Status::Ok && e.run(IntelNpuExecutor::Buffer()).status == IntelNpuExecutor::Status::Empty);
    m.rig.npu.job_status = 0xE;
    CHECK(e.run(program).status == IntelNpuExecutor::Status::Faulted && e.run(program).status == IntelNpuExecutor::Status::Rejected);
    m.rig.npu.job_status = 0;
    IntelNpuExecutor::Buffer again = e.create_buffer(100, Space::Programs, false);  // in a new context
    CHECK(!again.empty() && again.context != program.context && e.run(program).status == IntelNpuExecutor::Status::Rejected && e.run(again).status == IntelNpuExecutor::Status::Ok);
    e.release_buffer(program), e.release_buffer(data), e.release_buffer(data);
    CHECK(e.run(again).status == IntelNpuExecutor::Status::Ok);
    e.release_buffer(again);
    CHECK(m.finish() == 0);
  }
}

// The desktop's loop looks after the device while the assistant multiplies on another thread.
static void test_threads() {
  Machine m(0x643E);
  CHECK(m.unit->start());
  std::atomic<bool> stop{false};
  std::thread poller([&] { while (!stop) m.executor->notify_interrupt(), m.executor->poll(); });
  for (int i = 0; i < 20; ++i) check_kept(m, 100, 300, 1 + i);
  stop = true;
  poller.join();
  CHECK(m.finish() == 0);
}

int main() {
  test_works();
  test_failures();
  test_buffers();
  test_threads();
  printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
