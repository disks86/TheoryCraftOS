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

// Several threads using the unit at once (DriverArchitecture.md 7.3, "Concurrency"). The unit keeps no shared mutable state: one
// AmdIsaShaderBackend per level is shared by every thread (compile() is const), and each thread also assembles, decodes and validates
// code and runs the wait and hazard passes on its own objects. Every result must equal the one computed before the threads started.
// Built with tests/HostThreads.cpp and -pthread; run it once with -fsanitize=thread instead of address,undefined (status file).
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Kernel/Thread.hpp"

using namespace hardware::amd_isa;
using hardware::gpu::ShaderBackendStage;
using hardware::gpu::ShaderBinary;
using hardware::gpu::ShaderError;
using hardware::gpu::ShaderOptions;
using hardware::gpu::ShaderSource;

namespace {

std::atomic<int> g_failed{0};
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      g_failed.fetch_add(1, std::memory_order_relaxed);                \
    }                                                                  \
  } while (0)

// An allocator several threads may use at once: the live count is atomic, the blocks come from the C library.
struct SharedAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p != nullptr) live.fetch_add(1, std::memory_order_relaxed);
    return p;
  }
  void deallocate(void* p) override {
    if (p == nullptr) return;
    live.fetch_sub(1, std::memory_order_relaxed);
    free(p);
  }
};

SharedAllocator g_alloc;

const char kVertex[] =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0]\n"
    "  0: MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "  1: MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "  2: MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "  3: ADD OUT[0], TEMP[0], CONST[3]\n"
    "  4: MOV OUT[1], IN[1]\n"
    "  5: END\n";

const char kFragment[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "  1: MUL OUT[0], TEMP[0], IN[0]\n"
    "  2: END\n";

// The levels: the GFX8 and GFX11 compilers that were in the tree (on x86-64 hosts), and the unit's compiler (legacy and NGG ABIs).
constexpr GfxLevel kLevels[] = {GfxLevel::Gfx8, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx12};
constexpr uint32_t kLevelCount = sizeof(kLevels) / sizeof(kLevels[0]);
constexpr uint32_t kThreads = 6;
constexpr uint32_t kRounds = 12;

IsaTarget level(GfxLevel l) {
  IsaTarget t;
  t.level = l;
  return t;
}

ShaderSource source(ShaderBackendStage stage, const char* text) {
  ShaderSource s;
  s.stage = stage;
  s.text = StringView(text);
  return s;
}

// What one level compiles to, computed once before the threads start.
struct Expected {
  ByteBuffer vertex{g_alloc};
  ByteBuffer fragment{g_alloc};
  uint32_t vertex_vgprs = 0;
  uint32_t fragment_vgprs = 0;
};

bool same_bytes(ConstByteView a, ConstByteView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

// A small program assembled by hand, with its encoding known (s_mov_b32 s0, 1; s_endpgm on GFX10.3).
bool assemble_and_check(allocators::IAllocator& alloc) {
  AmdIsaAssembler a(alloc, level(GfxLevel::Gfx10_3));
  a.sop1(Sop1::s_mov_b32, sgpr(0), inline_int(1));
  a.sopp(Sopp::s_endpgm, 0);
  if (a.status() != EncodeStatus::Ok || a.size() != 2) return false;
  const ArrayView<const uint32_t> w = a.words();
  if (w[0] != 0xBE800381u || w[1] != 0xBF810000u) return false;
  const CodeCheck c = validate_code(level(GfxLevel::Gfx10_3), w);
  return c.status == DecodeStatus::Ok && c.instructions == 2;
}

struct Shared {
  const AmdIsaShaderBackend* backends[kLevelCount] = {};
  const Expected* expected[kLevelCount] = {};
  std::atomic<uint32_t> compiles{0};
};

void worker(void* argument) {
  Shared& s = *static_cast<Shared*>(argument);
  for (uint32_t round = 0; round < kRounds; ++round) {
    for (uint32_t i = 0; i < kLevelCount; ++i) {
      const AmdIsaShaderBackend& b = *s.backends[i];
      const Expected& e = *s.expected[i];
      ShaderBinary vs(g_alloc);
      CHECK(b.compile(source(ShaderBackendStage::Vertex, kVertex), ShaderOptions(), vs) == ShaderError::None);
      CHECK(same_bytes(vs.code.view(), e.vertex.view()) && vs.metadata.vector_registers == e.vertex_vgprs);
      ShaderBinary fs(g_alloc);
      CHECK(b.compile(source(ShaderBackendStage::Fragment, kFragment), ShaderOptions(), fs) == ShaderError::None);
      CHECK(same_bytes(fs.code.view(), e.fragment.view()) && fs.metadata.vector_registers == e.fragment_vgprs);
      s.compiles.fetch_add(2, std::memory_order_relaxed);
    }
    CHECK(assemble_and_check(g_alloc));
  }
}

}  // namespace

int main() {
  const int64_t live_before = g_alloc.live.load();
  {
    const AmdIsaShaderBackend backends[kLevelCount] = {
        AmdIsaShaderBackend(g_alloc, level(kLevels[0])), AmdIsaShaderBackend(g_alloc, level(kLevels[1])),
        AmdIsaShaderBackend(g_alloc, level(kLevels[2])), AmdIsaShaderBackend(g_alloc, level(kLevels[3])),
    };
    Expected expected[kLevelCount];
    Shared shared;
    for (uint32_t i = 0; i < kLevelCount; ++i) {
      ShaderBinary vs(g_alloc), fs(g_alloc);
      CHECK(backends[i].compile(source(ShaderBackendStage::Vertex, kVertex), ShaderOptions(), vs) == ShaderError::None);
      CHECK(backends[i].compile(source(ShaderBackendStage::Fragment, kFragment), ShaderOptions(), fs) == ShaderError::None);
      CHECK(vs.code.size() != 0 && fs.code.size() != 0);
      CHECK(expected[i].vertex.append(vs.code.view()) && expected[i].fragment.append(fs.code.view()));
      expected[i].vertex_vgprs = vs.metadata.vector_registers;
      expected[i].fragment_vgprs = fs.metadata.vector_registers;
      shared.backends[i] = &backends[i];
      shared.expected[i] = &expected[i];
    }
    CHECK(assemble_and_check(g_alloc));

    kernel::Thread* threads[kThreads] = {};
    for (kernel::Thread*& t : threads) {
      t = kernel::spawn(worker, &shared, "amdisa-test");
      CHECK(t != nullptr);
    }
    for (kernel::Thread* t : threads) {
      if (t != nullptr) CHECK(kernel::join(t));
    }
    CHECK(shared.compiles.load() == kThreads * kRounds * kLevelCount * 2);
  }
  CHECK(g_alloc.live.load() == live_before);
  const int failed = g_failed.load();
  if (failed == 0) printf("AmdIsaThreadTest: all passed (%u threads)\n", kThreads);
  return failed == 0 ? 0 : 1;
}
