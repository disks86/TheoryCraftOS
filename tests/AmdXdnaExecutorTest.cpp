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

// The AMD NPU from the top to the tiles: AmdXdnaAccelerator compiles its programs, AmdXdnaExecutor hands them to pretend firmware (tests/AmdXdnaSimulator.hpp),
// and that runs them on the simulated tile array (tests/AieArraySimulator.hpp), reading the same bytes a real NPU would get. Also everything that can go wrong
// on the way: each step refused, answers that never come, wrong arithmetic, nonsense from the firmware.
#include <cstdio>
#include <cstring>
#include <memory>
#include "AieArraySimulator.hpp"
#include "AmdXdnaSimulator.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaAccelerator.hpp"
#include "Hardware/NeuralProcessingUnit/NpuFirmwareFile.hpp"

namespace {
int g_checks = 0, g_failures = 0;
#define CHECK(...)                                                                           \
  do {                                                                                       \
    ++g_checks;                                                                              \
    if (!(__VA_ARGS__) && ++g_failures < 40) std::printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
  } while (0)

uint32_t g_random = 99;
uint32_t random_word() { return g_random = g_random * 1664525u + 1013904223u, g_random >> 8; }

// The firmware's side of one context of the whole array.
struct ContextFirmware final : aie_sim::HostMemory {
  static constexpr uint32_t kRegisters = 0x9000, kToDevice = 0x24000, kFromDevice = 0x25000, kRing = 0x400;
  SimNpu& npu;
  TestAllocator& memory;
  aie_sim::Array array;
  bool open = false, heap_mapped = false;
  uint64_t heap = 0;
  std::vector<uint32_t> units;
  int configured = -1;                       // which program the array is set up for
  uint32_t head = 0, tail = 0, runs = 0, loads = 0;
  uint32_t fail_opcode = 0, fail_status = 0;   // answer this opcode with that status
  bool silent_runs = false, wrong_results = false, close_fails = false;
  std::function<void(std::vector<uint32_t>&)> corrupt;
  std::string error;

  ContextFirmware(SimNpu& n, TestAllocator& m) : npu(n), memory(m) {
    const auto base = npu.responder;
    npu.responder = [this, base](uint32_t opcode, const std::vector<uint32_t>& req, std::vector<uint32_t>& resp) {
      if (opcode == 0x2) {
        if (req.size() != 7 || req[0] != 1 || (req[1] & 0xFFFF) != 0x0800 || open) error = "create context";
        const uint32_t m = npu.layout.mbox_dev_addr + kRegisters, s = npu.layout.sram_dev_addr;
        open = fail_opcode != 2, head = tail = 0, heap_mapped = false, configured = -1;
        for (const uint32_t r : {0u, 4u, 0x10u, 0x18u}) npu.bar[npu.reg_bar()].regs[kRegisters + r] = 0;
        resp = {0, 7, 5u | 1u << 16, m, m + 4, s + kToDevice, kRing, m + 0x10, m + 0x18, s + kFromDevice, kRing, 0, 0, 0, 0, 0, 0, 0, 0};
      } else if (opcode == 0x3) {
        resp = {close_fails ? 5u : 0u};
        open = close_fails && open;
      } else if (opcode == 0x106) {
        heap = req.size() == 5 ? req[1] | uint64_t{req[2]} << 32 : 0;
        if (req.size() != 5 || req[0] != 7 || (req[3] | uint64_t{req[4]} << 32) != (64u << 20) || heap % (64u << 20) != 0) error = "map heap";
        heap_mapped = true;
        resp = {0};
      } else return base(opcode, req, resp);
      if (opcode == fail_opcode) resp[0] = fail_status;
      return true;
    };
    npu.after_write = [this](uint8_t bar, uint64_t offset) {
      if (open && bar == npu.reg_bar() && offset == kRegisters + 4) consume();
    };
  }

  uint8_t* at(uint64_t address, uint64_t size) override {
    auto block = memory.blocks.upper_bound(address);
    if (block == memory.blocks.begin()) return nullptr;
    --block;
    return address - block->first < block->second && size <= block->second - (address - block->first) ? reinterpret_cast<uint8_t*>(address) : nullptr;
  }
  uint8_t* device(uint64_t address, uint64_t size) {
    return heap_mapped && address >= 0x4000000 && address - 0x4000000 <= (64u << 20) - size ? at(heap + address - 0x4000000, size) : nullptr;
  }
  uint32_t word(uint64_t address) {
    uint32_t v = 0;
    if (const uint8_t* p = device(address, 4)) std::memcpy(&v, p, 4);
    else error = "address outside the heap";
    return v;
  }

  void consume() {
    auto& regs = npu.bar[npu.reg_bar()].regs;
    const auto ring = [&](uint32_t at) { return npu.bar[npu.ring_bar()].regs[kToDevice + at]; };
    for (int guard = 0; head != regs[kRegisters + 4] && guard < 100; ++guard) {
      const uint32_t total = ring(head);
      if (total == kTomb) {
        head = 0;
        continue;
      }
      const uint32_t id = ring(head + 8), opcode = ring(head + 12);
      std::vector<uint32_t> req, resp;
      for (uint32_t i = 0; i < total / 4; ++i) req.push_back(ring(head + 16 + i * 4));
      head += 16 + total;
      regs[kRegisters] = head;
      if (!answer(opcode, req, resp)) continue;
      if (opcode == fail_opcode) resp[0] = fail_status;
      std::vector<uint32_t> message = {static_cast<uint32_t>(resp.size() * 4), static_cast<uint32_t>(resp.size() * 4) | 1u << 16, id, opcode};
      message.insert(message.end(), resp.begin(), resp.end());
      if (corrupt) corrupt(message);
      if (tail + message.size() * 4 > kRing - 4) npu.ring_put(kFromDevice, tail, kTomb), tail = 0;
      for (uint32_t i = 0; i < message.size(); ++i) npu.ring_put(kFromDevice, tail + i * 4, message[i]);
      tail += static_cast<uint32_t>(message.size() * 4);
      regs[kRegisters + 0x18] = tail;
    }
  }

  bool answer(uint32_t opcode, const std::vector<uint32_t>& req, std::vector<uint32_t>& resp) {
    if (opcode == 0x11) {
      if (req.size() != 33 || req[0] == 0 || req[0] > 32) return error = "configure units", false;
      units.assign(req.begin() + 1, req.begin() + 1 + req[0]);
      resp = {0};
      return true;
    }
    const bool longer = opcode == 0x18;
    if ((opcode != 0x12 && !longer) || longer != ((npu.prot_minor >= 18))) return error = "unexpected opcode " + std::to_string(opcode), false;
    if (silent_runs) return false;
    const size_t skip = longer ? 2 : 0;
    if (req.size() != 6 || (longer && (req[0] | req[1])) || req[skip + 3] != 1) return error = "execute request", false;
    uint64_t at = req[skip] | uint64_t{req[skip + 1]} << 32;
    const uint32_t length = req[skip + 2];
    const uint64_t start = at;
    const auto next = [&] { return at += 4, word(at - 4); };
    if (longer) {
      if (next() != 1) error = "command type";
      for (int i = 0; i < 10; ++i)
        if (next() != 0) error = "command fields";
    }
    const uint32_t unit = next(), count = next();
    if (unit >= units.size() || count != 15 || at - start + count * 4 != length) return error = "command", false;
    const auto wide = [&] { const uint32_t low = next(); return low | uint64_t{next()} << 32; };
    const uint64_t kind = wide(), code = wide();
    const uint32_t words = next();
    std::vector<uint64_t> arguments;
    for (int i = 0; i < 5; ++i) arguments.push_back(wide());
    const uint8_t* instructions = device(code, uint64_t{words} * 4);
    if (kind != 3 || !instructions) return error = "instructions", false;
    if (configured != static_cast<int>(unit)) {
      const uint64_t pdi = uint64_t{units[unit] & 0x1FFFF} << 15;
      const uint64_t size = (uint64_t{word(pdi + 0xF0)} + word(pdi + 0xD8)) * 4;
      const uint8_t* bytes = device(pdi, size);
      array.reset();
      if (!bytes || !array.load_pdi(bytes, size)) return error = "PDI: " + array.error, false;
      configured = static_cast<int>(unit), ++loads;
    }
    if (!array.run(instructions, size_t{words} * 4, arguments, *this, array.cycles + 4000000) || !array.idle()) return error = "run: " + array.error, false;
    ++runs;
    if (wrong_results) *this->at(arguments[2] + 4 * 8 * 64, 1) ^= 1;
    resp = {0, 0, 0};
    return true;
  }
};

struct TestCpu final : ICentralProcessingUnit {
  const char* name() const override { return "test CPU"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  const char* model() const override { return "test"; }
  uint32_t core_count() const override { return 1; }
  uint32_t current_core() const override { return 0; }
  CoreKind core_kind(uint32_t) const override { return CoreKind::Performance; }
  bool start_on_core(uint32_t, CoreFunction, void*) override { return false; }
  bool core_busy(uint32_t) override { return false; }
  void halt() const override {}
  void pause() const override {}
  void breakpoint() const override {}
  void disable_interrupts() const override {}
  void enable_interrupts() const override {}
  uint64_t timestamp_counter() const override { return 0; }
};
struct TestScheduler final : scheduling::ICPUScheduler {
  std::deque<std::pair<scheduling::TaskFunction, void*>> tasks;
  bool submit(scheduling::TaskFunction fn, void* context, scheduling::TaskQueue, int32_t) override { return tasks.push_back({fn, context}), true; }
  bool run_next() override {
    if (tasks.empty()) return false;
    const auto t = tasks.front();
    tasks.pop_front();
    return t.first(t.second), true;
  }
  void run() override { while (run_next()) {} }
  uint64_t pending() const override { return tasks.size(); }
};

// A machine with a running NPU, and everything on top of it.
struct Machine {
  TestAllocator memory;
  SimNpu npu;
  std::unique_ptr<ContextFirmware> firmware;
  std::unique_ptr<AmdXdnaDevice> device;
  std::unique_ptr<AmdXdnaExecutor> executor;
  TestCpu cpu;
  TestScheduler scheduler;
  std::unique_ptr<AmdXdnaAccelerator> unit;

  explicit Machine(uint16_t id = 0x17F0, uint8_t revision = 0x11, uint32_t protocol = 18) : npu(id, revision) {
    npu.prot_major = id == 0x1502 ? 5 : 6, npu.prot_minor = protocol;
    firmware = std::make_unique<ContextFirmware>(npu, memory);
    device = std::make_unique<AmdXdnaDevice>(npu.layout, npu.bars, &npu.clock);
    const std::vector<uint8_t> image(70000, 1);
    CHECK(device->load_firmware(memory, ConstByteView(image.data(), image.size()), ConstByteView()) == AmdXdnaError::None);
    CHECK(device->start() == AmdXdnaError::None);
    executor = std::make_unique<AmdXdnaExecutor>(*device, memory, &npu.clock);
    unit = std::make_unique<AmdXdnaAccelerator>(cpu, scheduler, *executor, memory);
  }
  // Takes everything down; what is then still allocated was lost.
  int finish() {
    unit.reset(), executor.reset(), device.reset();
    if (!firmware->error.empty()) std::printf("firmware: %s\n", firmware->error.c_str());
    return memory.live;
  }
};

std::vector<int8_t> random_bytes(size_t n) {
  std::vector<int8_t> v(n);
  for (int8_t& b : v) b = static_cast<int8_t>(random_word());
  return v;
}

void check_kept(Machine& m, uint32_t rows, uint32_t columns, uint32_t count) {
  const std::vector<int8_t> a = random_bytes(size_t{rows} * columns), v = random_bytes(size_t{count} * columns);
  const auto id = m.unit->keep_matrix(ArrayView<const int8_t>(a.data(), a.size()), rows, columns);
  CHECK(id != 0 && m.unit->multiply_matrix(id, ArrayView<const int8_t>(v.data(), v.size()), count));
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
  m.unit->drop_matrix(id);
  CHECK(!m.unit->multiply_matrix(id, ArrayView<const int8_t>(v.data(), v.size()), count) && m.unit->computes_in_hardware());
}

void test_works() {
  // Strix Halo, Strix Point, Krackan; and firmware of before and after the longer command form.
  const struct { uint8_t revision; uint32_t protocol; } kMachines[] = {{0x11, 18}, {0x10, 12}, {0x20, 18}};
  for (const auto& c : kMachines) {
    Machine m(0x17F0, c.revision, c.protocol);
    CHECK(!m.unit->computes_in_hardware());
    CHECK(m.unit->start());
    if (!m.unit->computes_in_hardware()) std::printf("start: %s, %s\n", m.unit->problem(), amd_xdna_error_name(m.unit->error()));
    CHECK(m.unit->computes_in_hardware() && m.firmware->runs == 2 && m.firmware->loads == 2 && m.unit->busy_us() > 0);
    if (c.revision != 0x11) {
      CHECK(m.finish() == 0 && m.firmware->error.empty() && !m.firmware->open);
      continue;
    }
    check_kept(m, 1, 1, 1);
    check_kept(m, 576, 576, 1);
    check_kept(m, 33, 1000, 9);
    check_kept(m, 400, 256, 64);
    // The plain multiplication: a large one on the NPU, a small one on the CPU, the same sums.
    for (const uint32_t rows : {200u, 3u}) {
      const uint32_t k = 300, n = 100, before = m.firmware->runs;
      const std::vector<int8_t> a = random_bytes(size_t{rows} * k), b = random_bytes(size_t{k} * n);
      std::vector<int32_t> got(size_t{rows} * n);
      CHECK(m.unit->matmul_i8(ArrayView<const int8_t>(a.data(), a.size()), ArrayView<const int8_t>(b.data(), b.size()), ArrayView<int32_t>(got.data(), got.size()), rows, n, k));
      CHECK(m.firmware->runs == before + (rows == 200 ? 2 : 0));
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
    const std::vector<int8_t> few = random_bytes(100);
    const ArrayView<const int8_t> view(few.data(), few.size());
    CHECK(!m.unit->keep_matrix(view, 101, 1) && !m.unit->keep_matrix(view, 0, 1) && !m.unit->keep_matrix(view, 1, 0) && !m.unit->keep_matrix(view, 1, 101));
    const auto id = m.unit->keep_matrix(view, 10, 10);
    CHECK(id && !m.unit->multiply_matrix(id, view, 11) && !m.unit->multiply_matrix(id, view, 0) && !m.unit->multiply_matrix(id, view, 65) && m.unit->multiply_matrix(id, view, 10));
    CHECK(m.executor->start({}) == AmdXdnaError::BadState && m.executor->run(2, ConstByteView(reinterpret_cast<const uint8_t*>(few.data()), 4), {}) == AmdXdnaError::BadArgument);
    CHECK(m.unit->computes_in_hardware());
    CHECK(m.finish() == 0 && m.firmware->error.empty() && !m.firmware->open);
  }
}

void test_failures() {
  // Each step refused by the firmware.
  for (const uint32_t opcode : {0x2u, 0x106u, 0x11u, 0x18u}) {
    Machine m;
    m.firmware->fail_opcode = opcode, m.firmware->fail_status = 0x4000003;
    CHECK(!m.unit->start() && !m.unit->computes_in_hardware() && m.unit->error() == AmdXdnaError::DeviceStatus && m.unit->problem()[0] && m.executor->last_status() == 0x4000003);
    CHECK(!m.executor->running() && m.finish() == 0 && !m.firmware->open);
  }
  // The NPU computes something else.
  {
    Machine m;
    m.firmware->wrong_results = true;
    CHECK(!m.unit->start() && m.unit->error() == AmdXdnaError::None && std::strcmp(m.unit->problem(), "wrong result") == 0 && !m.firmware->open);
    CHECK(m.finish() == 0);
  }
  // It stops answering in the middle of its work: the CPU takes over. When the context cannot be closed either, the memory it knows is not used again.
  for (const bool closes : {true, false}) {
    Machine m;
    CHECK(m.unit->start());
    const std::vector<int8_t> a = random_bytes(512 * 512), v = random_bytes(512 * 64);
    const ArrayView<const int8_t> av(a.data(), a.size()), vv(v.data(), v.size());
    const auto id = m.unit->keep_matrix(av, 512, 512);
    m.firmware->silent_runs = true, m.firmware->close_fails = !closes;
    CHECK(!m.unit->multiply_matrix(id, vv, 64) && !m.unit->computes_in_hardware() && m.executor->memory_lost() == !closes);
    CHECK(!m.unit->multiply_matrix(id, vv, 64) && !m.unit->keep_matrix(av, 512, 512));
    std::vector<int32_t> c(512 * 64);
    CHECK(m.unit->matmul_i8(av, vv, ArrayView<int32_t>(c.data(), c.size()), 512, 64, 512));
    m.unit->drop_matrix(id);
    CHECK((m.finish() == 0) == closes);
    while (!m.memory.blocks.empty()) m.memory.deallocate(reinterpret_cast<void*>(m.memory.blocks.begin()->first));
  }
  // Answers with bits turned over: whatever comes of it, nothing is touched that should not be.
  for (uint32_t bit = 0; bit < 7 * 32; bit += 9) {
    Machine m;
    uint32_t messages = 0;
    m.firmware->corrupt = [&](std::vector<uint32_t>& message) {
      if (++messages == 1 + bit % 2 && bit / 32 < message.size()) message[bit / 32] ^= 1u << (bit % 32);
    };
    const bool works = m.unit->start();
    CHECK(works == m.unit->computes_in_hardware());
    CHECK(m.finish() == 0);
  }
  // Not enough memory, at each place.
  bool works = false;
  uint32_t refused = 0;
  for (int64_t allowed = 0; allowed < 400 && !works; ++allowed) {
    Machine m;
    m.memory.left = allowed;
    works = m.unit->start();
    CHECK(works || (m.unit->error() == AmdXdnaError::NoMemory && !m.unit->computes_in_hardware()));
    refused += !works;
    CHECK(m.finish() == 0 && !m.firmware->open);
  }
  CHECK(works && refused > 5);
  // An NPU of the first generation has other tiles.
  {
    Machine m(0x1502, 0, 8);
    CHECK(!m.unit->start() && m.unit->error() == AmdXdnaError::Unsupported && m.finish() == 0);
  }
}
void test_firmware_file() {
  TestAllocator memory;
  filesystem::RamFileSystem files(memory);
  const auto put = [&](const char* path, size_t size, uint8_t value) {
    UniquePointer<filesystem::IFile> f;
    const std::vector<uint8_t> data(size, value);
    uint64_t n = 0;
    return files.open_file(StringView(path), filesystem::OpenMode::CreateOrOpen, &f) == filesystem::Status::Ok && (size == 0 || f->write(0, ConstByteView(data.data(), size), &n) == filesystem::Status::Ok);
  };
  for (const char* folder : {"/Linux", "/Linux/lib", "/Linux/lib/firmware", filesystem::layout::kLinuxFirmwareAmdNpu, "/Linux/lib/firmware/amdnpu/17f0_11", "/Linux/lib/firmware/amdnpu/17f0_10"})
    CHECK(files.create_directory(StringView(folder)) == filesystem::Status::Ok);
  ByteBuffer firmware(memory), certificate(memory);
  FixedString<48> name;
  const AmdXdnaIdentity halo = amd_xdna_identify(0x17F0, 0x11);
  CHECK(!amd_xdna_read_firmware(files, memory, halo, firmware, certificate, &name));
  CHECK(put("/Linux/lib/firmware/amdnpu/17f0_10/npu_7.sbin", 10, 1) && !amd_xdna_read_firmware(files, memory, halo, firmware, certificate, &name));  // another model's
  CHECK(put("/Linux/lib/firmware/amdnpu/17f0_11/npu.sbin", 100, 2) && put("/Linux/lib/firmware/amdnpu/17f0_11/npu_7.sbin", 0, 0));
  CHECK(amd_xdna_read_firmware(files, memory, halo, firmware, certificate, &name) && firmware.size() == 100 && std::strcmp(name.c_str(), "17f0_11/npu.sbin") == 0);  // an empty file does not count
  CHECK(put("/Linux/lib/firmware/amdnpu/17f0_11/npu_7.sbin", 200, 3));
  CHECK(amd_xdna_read_firmware(files, memory, halo, firmware, certificate, &name) && firmware.size() == 200 && firmware.view()[199] == 3 && std::strcmp(name.c_str(), "17f0_11/npu_7.sbin") == 0);
  CHECK(!amd_xdna_read_firmware(files, memory, AmdXdnaIdentity(), firmware, certificate, nullptr));
}
}  // namespace

int main() {
  test_firmware_file();
  test_works();
  test_failures();
  std::printf("AmdXdnaExecutorTest: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
