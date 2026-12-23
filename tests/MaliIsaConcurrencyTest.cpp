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

// Concurrency test of the three Mali shader back ends (DriverArchitecture.md 7.3): the Valhall, Bifrost and Midgard IShaderBackend objects are
// const and keep no state between compile() calls, so the family units may share one back end between every thread that creates shader modules.
// Every program is compiled once on one thread for every chip; then eight real threads (tests/HostThreads.cpp) compile random (chip, program)
// pairs through the same shared back end objects and the same allocator, and every result must be byte for byte the single-threaded one (code,
// uniforms, metadata, error). Run it under ThreadSanitizer as well as ASan/UBSan.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallBackend.hpp"

using namespace hardware;
using namespace hardware::mali_isa;
using gpu::ShaderBackendStage;
using gpu::ShaderError;

static std::atomic<int> g_failed{0};
static std::atomic<int> g_checks{0};
#define CHECK(cond)                                                       \
  do {                                                                    \
    g_checks.fetch_add(1, std::memory_order_relaxed);                     \
    if (!(cond)) {                                                        \
      g_failed.fetch_add(1, std::memory_order_relaxed);                   \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
    }                                                                     \
  } while (0)

static drivertest::DmaArena arena;

struct Program {
  const char* text;
  ShaderBackendStage stage;
};

// Programs every back end takes (TEX/TXB of 2D in fragment programs only: Midgard refuses TXL and vertex TXB), plus one each back end refuses, so
// that the error paths run concurrently too.
static const Program kPrograms[] = {
    {R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL CONST[0..3]
DCL TEMP[0]
IMM[0] FLT32 { 1.0, 0.5, 2.0, 0.0 }
MUL TEMP[0], IN[0].xxxx, CONST[0]
MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]
MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]
MAD OUT[0], IN[0].wwww, CONST[3], TEMP[0]
MUL OUT[1], IN[1], IMM[0].yyyy
END
)",
     ShaderBackendStage::Vertex},
    {R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL TEMP[0..1]
IMM[0] FLT32 { 0.25, -3.0, 7.5, 0.0 }
ADD TEMP[0], IN[0], -IN[1].yxwz
DP3 TEMP[1].x, IN[0], IN[1]
SIN TEMP[1].y, IN[0].xxxx
COS TEMP[1].z, IN[1].yyyy
SLT TEMP[1].w, IN[0], IN[1]
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
FRC OUT[2], IN[1]
END
)",
     ShaderBackendStage::Vertex},
    {R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], GENERIC[1], CONSTANT
DCL OUT[0], COLOR
DCL CONST[0]
DCL TEMP[0]
IMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }
ADD TEMP[0], IN[0], -IMM[0].xxxx
KILL_IF TEMP[0].xyxy
MAD OUT[0], IN[0], CONST[0], IN[1]
END
)",
     ShaderBackendStage::Fragment},
    {R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SAMP[1]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[1], 2D, FLOAT
DCL TEMP[0..1]
IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }
TEX TEMP[0], IN[0], SAMP[0], 2D
SLT TEMP[1].x, IN[0].xxxx, IMM[0].yyyy
IF TEMP[1].xxxx
  TXB TEMP[0], IN[0].yxzw, SAMP[1], 2D
ENDIF
MUL OUT[0], TEMP[0], IN[0]
END
)",
     ShaderBackendStage::Fragment},
    {R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SVIEW[0], CUBE, FLOAT
TEX OUT[0], IN[0], SAMP[0], CUBE
END
)",
     ShaderBackendStage::Fragment},
    {"VERT\nDCL OUT[0], POSITION\nBOGUS OUT[0]\nEND\n", ShaderBackendStage::Vertex},
};
static constexpr uint32_t kProgramCount = sizeof(kPrograms) / sizeof(kPrograms[0]);

// The result of one compile, copied out of the ShaderBinary.
struct Result {
  ShaderError error = ShaderError::None;
  std::vector<uint8_t> code;
  std::vector<uint32_t> uniforms;
  std::vector<uint32_t> metadata;
  uint32_t line = 0;
  const char* message = "";
};

static bool same(const Result& a, const Result& b) {
  return a.error == b.error && a.code == b.code && a.uniforms == b.uniforms && a.metadata == b.metadata && a.line == b.line &&
         strcmp(a.message, b.message) == 0;
}

static Result run(const gpu::IShaderBackend& backend, const Program& program) {
  gpu::ShaderBinary bin(arena);
  gpu::ShaderSource source;
  source.stage = program.stage;
  source.text = StringView(program.text, strlen(program.text));
  Result r;
  r.error = backend.compile(source, gpu::ShaderOptions(), bin);
  const ConstByteView code = bin.code.view();
  r.code.assign(code.data(), code.data() + code.size());
  // Every field a family unit reads, as 32-bit words (no structure bytes, so padding never enters the comparison).
  for (const gpu::ShaderUniform& u : bin.uniforms) {
    r.uniforms.push_back(uint32_t{static_cast<uint8_t>(u.kind)} | uint32_t{u.component} << 8 | uint32_t{u.index} << 16);
    r.uniforms.push_back(u.bits);
  }
  const gpu::ShaderMetadata& m = bin.metadata;
  std::vector<uint32_t>& w = r.metadata;
  w = {static_cast<uint32_t>(m.stage), m.code_bytes, m.code_alignment, m.input_count, m.output_count, m.attributes_used, m.samplers_used,
       m.color_outputs, m.constant_rows, m.uniform_count, m.scalar_registers, m.vector_registers, uint32_t{m.discards}, uint32_t{m.writes_depth}};
  for (const gpu::ShaderLink& l : m.inputs) w.push_back(uint32_t{static_cast<uint8_t>(l.semantic)} | uint32_t{l.semantic_index} << 8 | uint32_t{l.flat} << 16 | uint32_t{l.location} << 17);
  for (const gpu::ShaderLink& l : m.outputs) w.push_back(uint32_t{static_cast<uint8_t>(l.semantic)} | uint32_t{l.semantic_index} << 8 | uint32_t{l.flat} << 16 | uint32_t{l.location} << 17);
  for (const uint32_t t : m.target) w.push_back(t);
  r.line = bin.line;
  r.message = bin.message != nullptr ? bin.message : "(null)";
  CHECK(bin.message != nullptr);   // a static text on success and on failure alike
  return r;
}

int main() {
  // One back end object per chip, shared by every thread.
  std::vector<const gpu::IShaderBackend*> backends;
  const MaliIsaValhallBackend valhall[] = {{arena, 0x90}, {arena, 0xA0}, {arena, 0xB0}, {arena, 0xC0}, {arena, 0xD0}, {arena, 0xE0}};
  const MaliIsaBifrostBackend bifrost[] = {{arena, 0x60000000u}, {arena, 0x62010000u}, {arena, 0x70000000u}, {arena, 0x70030000u},
                                           {arena, 0x72010000u}, {arena, 0x72020000u}, {arena, 0x74020000u}};
  const MaliIsaMidgardBackend midgard[] = {{arena, 0x0600}, {arena, 0x0620}, {arena, 0x0720}, {arena, 0x0750},
                                           {arena, 0x0820}, {arena, 0x0830}, {arena, 0x0860}, {arena, 0x0880}};
  for (const auto& b : valhall) backends.push_back(&b);
  for (const auto& b : bifrost) backends.push_back(&b);
  for (const auto& b : midgard) backends.push_back(&b);
  const uint32_t backend_count = static_cast<uint32_t>(backends.size());

  const uint64_t heap_before = arena.live_heap_allocations();
  std::vector<Result> expected(backend_count * kProgramCount);
  uint32_t compiled = 0;
  for (uint32_t b = 0; b < backend_count; ++b) {
    for (uint32_t p = 0; p < kProgramCount; ++p) {
      Result& r = expected[b * kProgramCount + p];
      r = run(*backends[b], kPrograms[p]);
      compiled += r.error == ShaderError::None;
      if (p < 4) CHECK(r.error == ShaderError::None && !r.code.empty());
      if (p == 4) CHECK(r.error == ShaderError::Unsupported);
      if (p == 5) CHECK(r.error == ShaderError::Parse);
    }
  }
  CHECK(compiled == backend_count * 4);

  static constexpr uint32_t kThreads = 8, kIterations = 60;
  std::atomic<uint32_t> mismatches{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
      uint64_t seed = 0x9E3779B97F4A7C15ull * (t + 1);
      for (uint32_t i = 0; i < kIterations; ++i) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        const uint32_t b = static_cast<uint32_t>(seed % backend_count);
        const uint32_t p = static_cast<uint32_t>((seed >> 32) % kProgramCount);
        const Result r = run(*backends[b], kPrograms[p]);
        if (!same(r, expected[b * kProgramCount + p])) mismatches.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }
  go.store(true, std::memory_order_release);
  for (std::thread& th : threads) th.join();
  CHECK(mismatches.load() == 0);
  CHECK(arena.live_heap_allocations() == heap_before);

  printf("%u threads x %u compiles over %u chips and %u programs\n", kThreads, kIterations, backend_count, kProgramCount);
  if (g_failed.load() != 0) {
    printf("MaliIsaConcurrencyTest: %d of %d checks failed\n", g_failed.load(), g_checks.load());
    return 1;
  }
  printf("MaliIsaConcurrencyTest: all %d checks passed\n", g_checks.load());
  return 0;
}
