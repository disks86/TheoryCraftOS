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

// Threaded host test of the NvIsa unit (DriverArchitecture.md 7.3, concurrency). The unit keeps no shared state: every compile, encode and
// scheduling call works on the caller's objects and allocator. This test holds it to that: one shared backend per generation (compile is
// const; NvIsaSm70Backend, NvIsaPreVoltaBackend and NvIsaNv50Backend, so every encoder, decoder and scheduler is reached) is used by eight
// threads at once, each compiling the same programs many times and comparing every byte of the code and every
// metadata word with a reference compiled on the main thread before the threads start. A difference, a failed compile, or a data race (run
// once under -fsanitize=thread) fails the test.
#include <stdio.h>
#include <atomic>
#include <deque>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Backend.hpp"

using namespace hardware::nv_isa;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{256ull << 20};

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0..3]\n"
    "DCL TEMP[0..1]\n"
    "IMM[0] FLT32 { 2.0, 0.5, -1.0, 4.0 }\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "ADD OUT[0], TEMP[0], |CONST[3]|\n"
    "DP3 TEMP[1].x, IN[1], IN[1]\n"
    "RSQ TEMP[1].y, TEMP[1].xxxx\n"
    "MUL OUT[1].xyz, IN[1], TEMP[1].yyyy\n"
    "SIN OUT[1].w, IMM[0].yyyy\n"
    "END\n";

const char* const kPixel =
    "FRAG\n"
    "DCL IN[0], GENERIC[2], PERSPECTIVE\n"
    "DCL IN[1], COLOR[0], CONSTANT\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL TEMP[0..1]\n"
    "IMM[0] FLT32 { 0.0, 1.0, 0.25, 0.75 }\n"
    "MOV TEMP[0], IN[1]\n"
    "IF IN[0].xxxx\n"
    "  TEX TEMP[1], IN[0], SAMP[0], 2D\n"
    "  ADD TEMP[0].x, TEMP[1].xxxx, IN[0].yyyy\n"
    "ELSE\n"
    "  MOV TEMP[0].x, IMM[0].wwww\n"
    "  KILL_IF -IN[0].wwww\n"
    "ENDIF\n"
    "MOV OUT[0], TEMP[0]\n"
    "END\n";

struct Program {
  const char* text;
  gpu::ShaderBackendStage stage;
};
const Program kPrograms[] = {{kVertex, gpu::ShaderBackendStage::Vertex}, {kPixel, gpu::ShaderBackendStage::Fragment}};
// SM 7.0, 7.5, 8.6, 8.9 (uniform datapath), 12.0; SM 2.0, 3.0, 3.5, 5.0, 6.1; NV50 G84 and GT215.
constexpr uint32_t kChipsets[] = {0x140, 0x162, 0x172, 0x192, 0x1b0, 0x0c0, 0x0e4, 0x0f0, 0x117, 0x134, 0x084, 0x0a3};
constexpr uint32_t kThreads = 8, kRounds = 12;

bool compile(const gpu::IShaderBackend& backend, const Program& program, gpu::ShaderBinary& out) {
  gpu::ShaderSource source;
  source.stage = program.stage;
  source.text = StringView(program.text);
  return backend.compile(source, gpu::ShaderOptions{}, out) == gpu::ShaderError::None;
}

bool same(const gpu::ShaderBinary& a, const gpu::ShaderBinary& b) {
  if (a.code.size() != b.code.size() || a.metadata.code_bytes != b.metadata.code_bytes) return false;
  const ConstByteView x = a.code.view(), y = b.code.view();
  for (uint64_t i = 0; i < x.size(); ++i)
    if (x[i] != y[i]) return false;
  for (uint32_t i = 0; i < gpu::ShaderMetadata::kTargetWords; ++i)
    if (a.metadata.target[i] != b.metadata.target[i]) return false;
  return true;
}

void test_shared_backends() {
  const uint32_t chips = sizeof(kChipsets) / sizeof(kChipsets[0]);
  const uint32_t programs = sizeof(kPrograms) / sizeof(kPrograms[0]);
  std::vector<Generation> generations(chips);
  // (the backends do not move: deques build them in place)
  std::deque<NvIsaSm70Backend> sm70;
  std::deque<NvIsaPreVoltaBackend> pre_volta;
  std::deque<NvIsaNv50Backend> nv50;
  std::vector<const gpu::IShaderBackend*> backends(chips);
  for (uint32_t c = 0; c < chips; ++c) {
    CHECK(generation_for_chipset(kChipsets[c], &generations[c]));
    if (generations[c].encoder == Encoder::Sm70) {
      backends[c] = &sm70.emplace_back(g_arena, generations[c]);
    } else if (generations[c].encoder == Encoder::Nv50) {
      backends[c] = &nv50.emplace_back(g_arena, generations[c]);
    } else {
      backends[c] = &pre_volta.emplace_back(g_arena, generations[c]);
    }
  }
  std::deque<gpu::ShaderBinary> references;
  for (uint32_t c = 0; c < chips; ++c) {
    for (uint32_t p = 0; p < programs; ++p) {
      references.emplace_back(g_arena);
      CHECK(compile(*backends[c], kPrograms[p], references.back()));
      CHECK(references.back().code.size() > 0);
    }
  }
  if (g_failed) return;

  std::atomic<uint32_t> mismatches{0}, failures{0}, compiles{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
      for (uint32_t round = 0; round < kRounds; ++round) {
        for (uint32_t k = 0; k < chips * programs; ++k) {
          const uint32_t index = (k + t * 3 + round) % (chips * programs);   // threads start at different programs and chips
          gpu::ShaderBinary binary(g_arena);
          if (!compile(*backends[index / programs], kPrograms[index % programs], binary)) {
            failures.fetch_add(1, std::memory_order_relaxed);
            continue;
          }
          compiles.fetch_add(1, std::memory_order_relaxed);
          if (!same(binary, references[index])) mismatches.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  go.store(true, std::memory_order_release);
  for (std::thread& thread : threads) thread.join();
  CHECK(failures.load() == 0);
  CHECK(mismatches.load() == 0);
  CHECK(compiles.load() == kThreads * kRounds * chips * programs);
  printf("  %u compiles on %u threads over %u chips, all identical to the reference\n", compiles.load(), kThreads, chips);
}

}  // namespace

int main() {
  const uint64_t live = g_arena.live_heap_allocations();
  test_shared_backends();
  CHECK(g_arena.live_heap_allocations() == live);
  if (g_failed) {
    printf("NvIsaThreadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaThreadTest: all passed\n");
  return 0;
}
