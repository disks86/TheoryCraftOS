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

// The NPU compiler's programs on a real XDNA 2 under Linux: through the amdxdna driver of Linux, so that the compiler can be tried without starting this OS.
// Multiplies random matrices on the NPU and on the CPU, compares every sum, and measures. Not one of the tests that run by themselves: it needs the NPU (with
// --simulate it uses the simulated array, to try this program itself). Built and started by scripts/amd-npu-check.sh.
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include "AieArraySimulator.hpp"
#include "AmdXdnaSimulator.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulArray.hpp"
#include "Hardware/NeuralProcessingUnit/NpuMemory.hpp"

namespace {
using namespace hardware;
using namespace hardware::aie;

// What this needs of Linux's include/uapi/drm/amdxdna_accel.h (the header is missing on many systems).
struct CreateContext { uint64_t ext, ext_flags, qos; uint32_t umq, log, most_operations, tiles, memory, doorbell, handle, syncobj; };
struct Quality { uint32_t gops, fps, bandwidth, latency, frame_time, priority, start_column, reserved; };
struct DestroyContext { uint32_t handle, pad; };
struct ConfigureContext { uint32_t handle, kind; uint64_t value; uint32_t size, pad; };
struct Units { uint16_t count, pad[3]; struct { uint32_t buffer; uint8_t function, pad[3]; } unit[2]; };
struct CreateBuffer { uint64_t flags, address, size; uint32_t type, handle; };
struct BufferInfo { uint64_t ext, ext_flags; uint32_t handle, pad; uint64_t map_offset, address, device_address; };
struct Execute { uint64_t ext, ext_flags; uint32_t context, type; uint64_t commands, arguments; uint32_t command_count, argument_count; uint64_t sequence; };
struct GetInfo { uint32_t what, size; uint64_t buffer; };
static_assert(sizeof(CreateContext) == 56 && sizeof(ConfigureContext) == 24 && sizeof(CreateBuffer) == 32 && sizeof(BufferInfo) == 48 && sizeof(Execute) == 56 && sizeof(Units) == 24);
#define AMDXDNA_CALL(number, type) _IOWR('d', 0x40 + number, type)
constexpr unsigned long kCreateContext = AMDXDNA_CALL(0, CreateContext), kDestroyContext = AMDXDNA_CALL(1, DestroyContext), kConfigureContext = AMDXDNA_CALL(2, ConfigureContext),
                        kCreateBuffer = AMDXDNA_CALL(3, CreateBuffer), kBufferInfo = AMDXDNA_CALL(4, BufferInfo), kExecute = AMDXDNA_CALL(6, Execute), kGetInfo = AMDXDNA_CALL(7, GetInfo);
constexpr uint32_t kShared = 1, kHeap = 2, kDevice = 3, kCommand = 4;
constexpr uint64_t kHeapSize = 64ull << 20, kNoAddress = ~0ull;

struct Buffer {
  uint8_t* data = nullptr;
  uint64_t size = 0, address = 0;  // (the address the NPU uses)
  uint32_t handle = 0;
};

struct Unit {
  virtual ~Unit() = default;
  virtual bool start(const std::vector<std::vector<uint8_t>>& programs) = 0;
  virtual bool buffer(uint64_t size, Buffer* out) = 0;
  virtual bool run(uint32_t program, ConstByteView instructions, const uint64_t (&arguments)[3]) = 0;
};

struct LinuxUnit final : Unit {
  int file = -1;
  uint32_t context = 0;
  Buffer heap, instructions_, command_;
  std::vector<Buffer> programs_;

  explicit LinuxUnit(const char* path) : file(open(path, O_RDWR | O_CLOEXEC)) {
    if (file < 0) std::printf("%s: %s\n", path, std::strerror(errno));
  }
  ~LinuxUnit() override {
    DestroyContext d{context, 0};
    if (context) ioctl(file, kDestroyContext, &d);
    if (file >= 0) close(file);  // (the buffers go with it)
  }
  bool call(const char* what, unsigned long request, void* argument) {
    if (ioctl(file, request, argument) == 0) return true;
    std::printf("%s: %s (dmesg may say more)\n", what, std::strerror(errno));
    return false;
  }
  bool create(const char* what, uint32_t type, uint64_t size, Buffer* out) {
    CreateBuffer c{0, 0, size, type, 0};
    if (!call(what, kCreateBuffer, &c)) return false;
    BufferInfo info{};
    info.handle = c.handle;
    if (!call("buffer information", kBufferInfo, &info)) return false;
    out->size = size, out->handle = c.handle;
    if (type == kDevice) {  // a piece of the heap
      out->address = info.device_address;
      if (info.device_address < heap.address || info.device_address - heap.address > kHeapSize - size) return std::printf("%s: outside the heap\n", what), false;
      out->data = heap.data + (info.device_address - heap.address);
      return true;
    }
    // The firmware wants the heap aligned to its size: take twice the room and map it in the middle.
    const uint64_t alignment = type == kHeap ? kHeapSize : 4096;
    void* room = mmap(nullptr, size + alignment, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (room == MAP_FAILED) return std::printf("%s: no address space\n", what), false;
    uint8_t* const at = static_cast<uint8_t*>(room) + (-reinterpret_cast<uint64_t>(room) & (alignment - 1));
    if (mmap(at, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, file, static_cast<off_t>(info.map_offset)) == MAP_FAILED)
      return std::printf("%s: map: %s\n", what, std::strerror(errno)), false;
    out->data = at;
    // With an IOMMU that knows the process, the NPU uses the process's own addresses.
    out->address = info.device_address != kNoAddress ? info.device_address : reinterpret_cast<uint64_t>(at);
    return true;
  }
  bool start(const std::vector<std::vector<uint8_t>>& programs) override {
    uint32_t version[4] = {};
    GetInfo g{8, sizeof(version), reinterpret_cast<uint64_t>(version)};
    if (ioctl(file, kGetInfo, &g) == 0) std::printf("NPU firmware %u.%u.%u.%u\n", version[0], version[1], version[2], version[3]);
    if (!create("heap", kHeap, kHeapSize, &heap)) return false;
    Quality quality{};
    quality.priority = 0x200, quality.start_column = 0xFF;
    CreateContext c{};
    c.qos = reinterpret_cast<uint64_t>(&quality), c.most_operations = 0x800, c.tiles = kColumns * 4;
    if (!call("create context", kCreateContext, &c)) return false;
    context = c.handle;
    Units units{};
    for (const std::vector<uint8_t>& p : programs) {
      Buffer b;
      if (units.count == 2 || !create("program", kDevice, (p.size() + 4095) & ~4095ull, &b)) return false;
      std::memcpy(b.data, p.data(), p.size());
      npu_flush_cache(ConstByteView(b.data, b.size));
      units.unit[units.count++].buffer = b.handle;
      programs_.push_back(b);
    }
    ConfigureContext k{context, 0, reinterpret_cast<uint64_t>(&units), sizeof(units), 0};
    return call("configure programs", kConfigureContext, &k) && create("instructions", kDevice, 1 << 20, &instructions_) && create("command", kCommand, 4096, &command_);
  }
  bool buffer(uint64_t size, Buffer* out) override { return create("buffer", kShared, (size + 4095) & ~4095ull, out); }
  bool run(uint32_t program, ConstByteView code, const uint64_t (&arguments)[3]) override {
    if (code.size() > instructions_.size) return std::printf("instructions too long\n"), false;
    std::memcpy(instructions_.data, code.data(), code.size());
    npu_flush_cache(ConstByteView(instructions_.data, code.size()));
    const auto low = [](uint64_t v) { return static_cast<uint32_t>(v); };
    const auto high = [](uint64_t v) { return static_cast<uint32_t>(v >> 32); };
    // An ERT_START_CU packet: the state (new), 16 words, the unit's bit, then the firmware's arguments, the same 15 words the kernel of this OS writes.
    uint32_t words[17] = {1u | 16u << 12, 1u << program, 3, 0, low(instructions_.address), high(instructions_.address), static_cast<uint32_t>(code.size() / 4)};
    for (int i = 0; i < 3; ++i) words[7 + 2 * i] = low(arguments[i]), words[8 + 2 * i] = high(arguments[i]);
    std::memcpy(command_.data, words, sizeof(words));
    Execute e{};
    e.context = context, e.commands = command_.handle, e.command_count = 1;
    if (!call("execute", kExecute, &e)) return false;
    // The driver puts the state into the packet when the command is done.
    const uint32_t* const header = reinterpret_cast<const uint32_t*>(command_.data);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    uint32_t state = 0;
    while ((state = __atomic_load_n(header, __ATOMIC_ACQUIRE) & 15) < 4 || state == 7) {
      if (std::chrono::steady_clock::now() > end) return std::printf("no answer within 10 s\n"), false;
      usleep(20);
    }
    if (state != 4) std::printf("the command failed: state %u (5 error, 6 aborted, 8 timeout), see dmesg\n", state);
    return state == 4;
  }
};

struct SimulatedUnit final : Unit, aie_sim::HostMemory {
  aie_sim::Array array;
  std::vector<std::vector<uint8_t>> programs_;
  std::vector<std::unique_ptr<std::vector<uint8_t>>> memory;
  int configured = -1;
  bool start(const std::vector<std::vector<uint8_t>>& programs) override { return programs_ = programs, true; }
  bool buffer(uint64_t size, Buffer* out) override {
    memory.push_back(std::make_unique<std::vector<uint8_t>>(size));
    out->data = memory.back()->data(), out->size = size, out->address = reinterpret_cast<uint64_t>(out->data);
    return true;
  }
  uint8_t* at(uint64_t address, uint64_t size) override {
    for (const auto& m : memory) {
      const uint64_t start = reinterpret_cast<uint64_t>(m->data());
      if (address >= start && address - start <= m->size() && size <= m->size() - (address - start)) return reinterpret_cast<uint8_t*>(address);
    }
    return nullptr;
  }
  bool run(uint32_t program, ConstByteView code, const uint64_t (&arguments)[3]) override {
    if (configured != static_cast<int>(program)) {
      array.reset();
      if (!array.load_pdi(programs_[program].data(), programs_[program].size())) return std::printf("%s\n", array.error.c_str()), false;
      configured = static_cast<int>(program);
    }
    if (array.run(code.data(), code.size(), {arguments[0], arguments[1], arguments[2]}, *this, array.cycles + 20000000)) return true;
    return std::printf("%s\n", array.error.c_str()), false;
  }
};

std::string identity(const char* path, const char* what) {
  const std::string name = std::string(path).substr(std::string(path).rfind('/') + 1);
  std::ifstream in("/sys/class/accel/" + name + "/device/" + what);
  std::string s;
  in >> s;
  return s;
}

uint32_t g_random = 12345;
int8_t random_byte() { return g_random = g_random * 1664525u + 1013904223u, static_cast<int8_t>(g_random >> 20); }

// One multiplication, `rows` x 256*strips by `count` vectors. Returns whether every sum is right.
bool check(Unit& unit, allocators::IAllocator& allocator, uint32_t program, const MatmulKernel& kernel, uint32_t rows, uint32_t strips, uint32_t count, uint32_t repeats) {
  MatmulRun run;
  run.kernel = kernel, run.tiles = (rows + MatmulKernel::kRows - 1) / MatmulKernel::kRows, run.strips = strips;
  constexpr uint32_t kDepth = MatmulKernel::kDepth;
  const uint32_t columns = strips * kDepth;
  std::vector<int8_t> a(size_t{rows} * columns), b(size_t{count} * columns);
  for (int8_t& v : a) v = random_byte();
  for (int8_t& v : b) v = random_byte();
  Buffer pa, pb, pc;
  ByteBuffer code(allocator);
  if (!run.valid() || !build_matmul_instructions(allocator, run, code) || !unit.buffer(run.a_size(), &pa) || !unit.buffer(run.b_size(), &pb) || !unit.buffer(run.c_size(), &pc)) return false;
  bool packed = pack_headers(run, ByteView(pb.data, pb.size));
  for (uint32_t s = 0; s < strips; ++s) {
    packed = packed && pack_b(kernel, ArrayView<const int8_t>(b.data(), b.size()).subview(s * kDepth, b.size() - s * kDepth), count, kDepth, columns, ByteView(pb.data + run.b_offset(s), run.b_stride()));
    for (uint32_t t = 0; t < run.tiles && packed; ++t) {
      const uint32_t first = t * MatmulKernel::kRows, n = std::min(MatmulKernel::kRows, rows - first);
      const uint64_t at = uint64_t{first} * columns + s * kDepth;
      packed = pack_a_tile(ArrayView<const int8_t>(a.data() + at, a.size() - at), n, kDepth, columns, ByteView(pa.data + run.a_offset(s, t), MatmulKernel::kObjectBytes));
    }
  }
  if (!packed) return std::printf("packing failed\n"), false;
  std::memset(pc.data, 0xA5, pc.size);
  for (const Buffer* x : {&pa, &pb, &pc}) npu_flush_cache(ConstByteView(x->data, x->size));
  double best = 1e9;
  for (uint32_t i = 0; i < repeats; ++i) {
    const auto start = std::chrono::steady_clock::now();
    if (!unit.run(program, code.view(), {pa.address, pb.address, pc.address})) return false;
    best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
  }
  npu_flush_cache(ConstByteView(pc.data, pc.size));
  uint64_t wrong = 0, total = 0;
  for (uint32_t s = 0; s < strips; ++s)
    for (uint32_t r = 0; r < rows; ++r)
      for (uint32_t t = 0; t < count; ++t) {
        int32_t sum = 0, got;
        for (uint32_t k = 0; k < kDepth; ++k) sum += a[size_t{r} * columns + s * kDepth + k] * b[size_t{t} * columns + s * kDepth + k];
        std::memcpy(&got, pc.data + run.c_offset(s, r / MatmulKernel::kRows) + 4 * c_index(kernel, r % MatmulKernel::kRows, t), 4);
        if (got != sum && ++wrong <= 4) std::printf("  row %u, strip %u, vector %u: %d, should be %d\n", r, s, t, got, sum);
        ++total;
      }
  std::printf("%5u x %5u by %2u: %s (%llu of %llu sums wrong), %.3f ms, %.1f GB/s of matrix, %.0f G multiplications/s\n", rows, columns, count, wrong ? "WRONG" : "right",
              static_cast<unsigned long long>(wrong), static_cast<unsigned long long>(total), best * 1e3, double(a.size()) / best / 1e9, double(a.size()) * count / best / 1e9);
  return wrong == 0;
}
}  // namespace

int main(int argc, char** argv) {
  const bool simulate = argc > 1 && std::strcmp(argv[1], "--simulate") == 0;
  const char* const path = !simulate && argc > 1 ? argv[1] : "/dev/accel/accel0";
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  TestAllocator allocator;
  std::unique_ptr<Unit> unit;
  if (simulate) unit = std::make_unique<SimulatedUnit>();
  else {
    const std::string vendor = identity(path, "vendor"), device = identity(path, "device"), revision = identity(path, "revision");
    std::printf("%s: PCI %s:%s revision %s\n", path, vendor.c_str(), device.c_str(), revision.c_str());
    if (vendor != "0x1022" || device != "0x17f0") return std::printf("not an XDNA 2 (1022:17f0); the programs are for that only\n"), 2;
    auto linux_unit = std::make_unique<LinuxUnit>(path);
    if (linux_unit->file < 0) return 2;
    unit = std::move(linux_unit);
  }
  const MatmulKernel kernels[2] = {{8}, {64}};
  std::vector<std::vector<uint8_t>> programs;
  for (const MatmulKernel& k : kernels) {
    ByteBuffer pdi(allocator);
    if (!build_matmul_array(allocator, k, pdi)) return std::printf("the compiler failed\n"), 1;
    programs.emplace_back(pdi.view().data(), pdi.view().data() + pdi.size());
  }
  if (!unit->start(programs)) return 1;
  const uint32_t repeats = simulate ? 1 : 20;
  bool ok = true;
  ok = ok && check(*unit, allocator, 1, kernels[1], 16, 1, 64, 1);  // one tile: the smallest thing that can fail
  ok = ok && check(*unit, allocator, 0, kernels[0], 16, 1, 1, 1);
  ok = ok && check(*unit, allocator, 1, kernels[1], 300, 3, 61, repeats);
  ok = ok && check(*unit, allocator, 0, kernels[0], 576, 6, 1, repeats);
  if (!simulate) {  // the sizes of a model's matrices
    ok = ok && check(*unit, allocator, 0, kernels[0], 4096, 16, 1, repeats);
    ok = ok && check(*unit, allocator, 1, kernels[1], 4096, 16, 64, repeats);
    ok = ok && check(*unit, allocator, 0, kernels[0], 2048, 32, 8, repeats);
    ok = ok && check(*unit, allocator, 1, kernels[1], 8192, 8, 64, repeats);
  }
  std::printf(ok ? "PASSED\n" : "FAILED\n");
  return ok ? 0 : 1;
}
