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

// The NPU compiler's programs on a real Meteor, Arrow or Lunar Lake under Linux: through the intel_vpu driver of Linux, so that the compiler can be tried without
// starting this OS. Multiplies random matrices on the NPU and on the CPU, compares every sum, and measures. Not one of the tests that run by themselves: it needs the
// NPU (with --simulate it uses the pretend one, to try this program itself). Built and started by scripts/intel-npu-check.sh.
#include <drm/ivpu_accel.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuMatmul.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuHw.hpp"
#include "VpuSim.hpp"

namespace {
using namespace hardware;
using namespace hardware::vpu;

struct Buffer {
  uint8_t* data = nullptr;
  uint64_t size = 0, address = 0;  // (the address the NPU uses)
  uint32_t handle = 0;
  ArrayView<uint8_t> view() const { return ArrayView<uint8_t>(data, size); }
};

struct Unit {
  Generation generation = Generation::V37xx;
  uint32_t tiles = 0;
  virtual ~Unit() = default;
  virtual bool create(uint64_t size, bool program, Buffer* out) = 0;
  virtual void release(Buffer& buffer) = 0;
  virtual bool run(const Buffer& program, const std::vector<Buffer>& others) = 0;
};

struct LinuxUnit final : Unit {
  int file = -1;
  bool high_range = false;  // the driver has the copy engines' address range

  ~LinuxUnit() override {
    if (file >= 0) close(file);
  }
  bool call(const char* what, unsigned long request, void* argument) {
    if (ioctl(file, request, argument) == 0) return true;
    std::printf("%s: %s (dmesg may say more)\n", what, std::strerror(errno));
    return false;
  }
  bool parameter(const char* what, uint32_t which, uint64_t* value, uint32_t index = 0) {
    drm_ivpu_param p{which, index, 0};
    if (!call(what, DRM_IOCTL_IVPU_GET_PARAM, &p)) return false;
    *value = p.value;
    return true;
  }
  bool open_device(const char* path) {
    file = open(path, O_RDWR | O_CLOEXEC);
    if (file < 0) return std::printf("%s: %s\n", path, std::strerror(errno)), false;
    uint64_t id = 0, clock = 0, fused_off = 0, range = 0;
    if (!parameter("device id", DRM_IVPU_PARAM_DEVICE_ID, &id)) return false;
    const IntelNpuPlatform platform = intel_npu_platform(static_cast<uint16_t>(id));
    std::printf("%s: Intel NPU %04llx, %s\n", path, static_cast<unsigned long long>(id), platform.name ? platform.name : "unknown");
    if (platform.name == nullptr || (platform.ip != IntelNpuIp::Ip37xx && platform.ip != IntelNpuIp::Ip40xx))
      return std::printf("the compiler makes programs for Meteor Lake, Arrow Lake and Lunar Lake only\n"), false;
    if (!parameter("tiles", DRM_IVPU_PARAM_TILE_CONFIG, &fused_off) || !parameter("clock", DRM_IVPU_PARAM_CORE_CLOCK_RATE, &clock)) return false;
    drm_ivpu_param p{DRM_IVPU_PARAM_CAPABILITIES, DRM_IVPU_CAP_DMA_MEMORY_RANGE, 0};
    high_range = ioctl(file, DRM_IOCTL_IVPU_GET_PARAM, &p) == 0 && p.value;
    range = high_range;
    const bool first = platform.ip == IntelNpuIp::Ip37xx;
    generation = first ? Generation::V37xx : Generation::V40xx;
    tiles = first ? 2 : 6 - static_cast<uint32_t>(__builtin_popcountll(fused_off & 63));
    std::printf("%u tiles (fuses 0x%llx), %llu MHz, range for copies only: %s\n", tiles, static_cast<unsigned long long>(fused_off), static_cast<unsigned long long>(clock / 1000000), range ? "yes" : "no");
    return tiles != 0;
  }
  bool create(uint64_t size, bool program, Buffer* out) override {
    drm_ivpu_bo_create c{};
    c.size = (size + 4095) & ~4095ull;
    c.flags = DRM_IVPU_BO_CACHED | DRM_IVPU_BO_MAPPABLE | (!program && high_range ? DRM_IVPU_BO_DMA_MEM : 0);
    if (!call("create buffer", DRM_IOCTL_IVPU_BO_CREATE, &c)) return false;
    out->handle = c.handle, out->address = c.vpu_addr, out->size = c.size;
    drm_ivpu_bo_info info{};
    info.handle = c.handle;
    if (!call("buffer information", DRM_IOCTL_IVPU_BO_INFO, &info)) return false;
    void* const at = mmap(nullptr, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, file, static_cast<off_t>(info.mmap_offset));
    if (at == MAP_FAILED) return std::printf("map buffer: %s\n", std::strerror(errno)), false;
    out->data = static_cast<uint8_t*>(at);
    return true;
  }
  void release(Buffer& b) override {
    if (b.data) munmap(b.data, b.size);
    drm_gem_close c{b.handle, 0};
    if (b.handle) ioctl(file, DRM_IOCTL_GEM_CLOSE, &c);
    b = Buffer();
  }
  bool run(const Buffer& program, const std::vector<Buffer>& others) override {
    std::vector<uint32_t> handles = {program.handle};  // the command buffer is the first
    for (const Buffer& b : others) handles.push_back(b.handle);
    drm_ivpu_submit s{};
    s.buffers_ptr = reinterpret_cast<uint64_t>(handles.data()), s.buffer_count = static_cast<uint32_t>(handles.size()), s.engine = DRM_IVPU_ENGINE_COMPUTE;
    if (!call("submit", DRM_IOCTL_IVPU_SUBMIT, &s)) return false;
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    drm_ivpu_bo_wait w{};
    w.handle = program.handle, w.timeout_ns = (now.tv_sec + 10) * 1000000000ll + now.tv_nsec;
    if (!call("wait", DRM_IOCTL_IVPU_BO_WAIT, &w)) return false;
    if (w.job_status != DRM_IVPU_JOB_STATUS_SUCCESS) std::printf("the job failed: status 0x%x, see dmesg\n", w.job_status);
    return w.job_status == DRM_IVPU_JOB_STATUS_SUCCESS;
  }
};

struct SimulatedUnit final : Unit {
  std::vector<Buffer> buffers;
  uint64_t programs = 0xA0000000, others = 0x200000000;
  SimulatedUnit(Generation g, uint32_t t) { generation = g, tiles = t; }
  ~SimulatedUnit() override {
    while (!buffers.empty()) {
      Buffer b = buffers.back();
      release(b);
    }
  }
  bool create(uint64_t size, bool program, Buffer* out) override {
    out->size = (size + 4095) & ~4095ull;
    void* const at = mmap(nullptr, out->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) return false;
    uint64_t& next = program ? programs : others;
    out->data = static_cast<uint8_t*>(at), out->address = next, next += out->size + 4096;
    buffers.push_back(*out);
    return true;
  }
  void release(Buffer& b) override {
    munmap(b.data, b.size);
    std::erase_if(buffers, [&](const Buffer& x) { return x.address == b.address; });
    b = Buffer();
  }
  uint8_t* at(uint64_t address, uint64_t bytes) {
    for (const Buffer& b : buffers)
      if (address >= b.address && address - b.address <= b.size && bytes <= b.size - (address - b.address)) return b.data + (address - b.address);
    return nullptr;
  }
  bool run(const Buffer& program, const std::vector<Buffer>&) override {
    VpuSim sim(generation == Generation::V40xx, [&](uint64_t a, uint8_t* to, uint64_t n) { const uint8_t* p = at(a, n); if (p) std::copy(p, p + n, to); return p != nullptr; },
               [&](uint64_t a, const uint8_t* from, uint64_t n) { uint8_t* p = at(a, n); if (p) std::copy(from, from + n, p); return p != nullptr; });
    return sim.run(program.address) || (std::printf("%s\n", sim.error.c_str()), false);
  }
};

uint32_t g_random = 12345;
int8_t random_byte() { return g_random = g_random * 1664525u + 1013904223u, static_cast<int8_t>(g_random >> 20); }

// One multiplication, `rows` x 256*strips by `count` vectors, on the first `tiles` tiles. Returns whether every sum is right.
bool check(Unit& unit, uint32_t tiles, uint32_t rows, uint32_t strips, uint32_t count, uint32_t repeats) {
  MatmulShape s;
  s.generation = unit.generation, s.tiles = tiles, s.strips = strips, s.rows = (rows + 15) & ~15u, s.vectors = count;
  Buffer tables, weights, inputs, results, program;
  if (!s.valid() || !unit.create(kTablesBytes, false, &tables) || !unit.create(s.weights_bytes(), false, &weights) || !unit.create(s.inputs_bytes(), false, &inputs) ||
      !unit.create(s.results_bytes(), false, &results) || !unit.create(s.program_bytes(), true, &program)) return false;
  for (uint32_t strip = 0; strip < strips; ++strip) {
    for (uint32_t i = 0; i < rows * 256; ++i) weights.data[s.weights_offset(strip, 0) + i] = static_cast<uint8_t>(random_byte());
    for (uint32_t i = 0; i < count * 256; ++i) inputs.data[s.inputs_offset(strip, 0) + i] = static_cast<uint8_t>(random_byte());
  }
  std::memset(results.data, 0xA5, results.size);
  MatmulAddresses at;
  at.program = program.address, at.tables = tables.address, at.weights = weights.address, at.inputs = inputs.address, at.results = results.address;
  if (!write_weight_tables(tables.view()) || !build_matmul_program(s, at, program.view())) return std::printf("the compiler failed\n"), false;
  double best = 1e9;
  for (uint32_t i = 0; i < repeats; ++i) {
    const auto start = std::chrono::steady_clock::now();
    if (!unit.run(program, {tables, weights, inputs, results})) return false;
    best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
  }
  uint64_t wrong = 0, total = 0;
  for (uint32_t strip = 0; strip < strips; ++strip)
    for (uint32_t row = 0; row < rows; ++row)
      for (uint32_t t = 0; t < count; ++t, ++total) {
        int32_t sum = 0, got;
        const uint8_t *w = weights.data + s.weights_offset(strip, row), *v = inputs.data + s.inputs_offset(strip, t);
        for (uint32_t k = 0; k < 256; ++k) sum += static_cast<int8_t>(w[k]) * static_cast<int8_t>(v[k]);
        std::memcpy(&got, results.data + s.results_offset(strip, row / MatmulShape::kChunkRows, t) + row % MatmulShape::kChunkRows * 4, 4);
        if (got != sum && ++wrong <= 4) std::printf("  row %u, strip %u, vector %u: %d, should be %d\n", row, strip, t, got, sum);
      }
  std::printf("%u tiles, %5u x %5u by %2u: %s (%llu of %llu sums wrong), %.3f ms, %.1f GB/s of matrix, %.0f G multiplications/s\n", tiles, rows, strips * 256, count, wrong ? "WRONG" : "right",
              static_cast<unsigned long long>(wrong), static_cast<unsigned long long>(total), best * 1e3, double(rows) * strips * 256 / best / 1e9, double(rows) * strips * 256 * count / best / 1e9);
  for (Buffer* b : {&tables, &weights, &inputs, &results, &program}) unit.release(*b);
  return wrong == 0;
}

bool check_all(Unit& unit, bool simulated) {
  const uint32_t repeats = simulated ? 1 : 20;
  bool ok = check(unit, 1, 16, 1, 1, 1);  // the smallest thing that can fail
  ok = ok && check(unit, 1, 16, 1, 64, 1);
  ok = ok && check(unit, unit.tiles, 300, 3, 61, repeats);
  ok = ok && check(unit, unit.tiles, 3000, 6, 1, repeats);
  if (simulated) return ok;
  // The sizes of a model's matrices.
  ok = ok && check(unit, unit.tiles, 4096, 16, 1, repeats);
  ok = ok && check(unit, unit.tiles, 4096, 16, 64, repeats);
  ok = ok && check(unit, unit.tiles, 2048, 32, 8, repeats);
  return ok && check(unit, unit.tiles, 8192, 8, 64, repeats);
}
}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  bool ok = true;
  if (argc > 1 && std::strcmp(argv[1], "--simulate") == 0) {
    SimulatedUnit meteor(Generation::V37xx, 2), lunar(Generation::V40xx, 6);
    ok = check_all(meteor, true) && check_all(lunar, true);
  } else {
    LinuxUnit unit;
    if (!unit.open_device(argc > 1 ? argv[1] : "/dev/accel/accel0")) return 2;
    ok = check_all(unit, false);
  }
  std::printf(ok ? "PASSED\n" : "FAILED\n");
  return ok ? 0 : 1;
}
