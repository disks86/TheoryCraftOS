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

// Concurrency test of the ir3 unit: IShaderBackend::compile is documented as reentrant (Common/ShaderBackend.hpp), and the unit keeps
// no state outside the call. Several threads share one AdrenoIr3ShaderBackend per chip (and one thread-safe allocator) and compile the
// same programs at once; every result must equal the one compiled alone first, byte for byte, metadata included. The rest of the unit
// (identification, encoding, layout) is pure functions over constant tables and is exercised from the same threads. Run under
// -fsanitize=thread as well as ASan/UBSan.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"

using namespace hardware::adreno_ir3;
using hardware::gpu::ShaderBackendStage;
using hardware::gpu::ShaderBinary;
using hardware::gpu::ShaderError;
using hardware::gpu::ShaderOptions;
using hardware::gpu::ShaderSource;

namespace {

std::atomic<int> g_failed{0};

void fail(const char* what, const char* chip, uint32_t program) {
  printf("FAILED %s (%s, program %u)\n", what, chip, program);
  g_failed.fetch_add(1, std::memory_order_relaxed);
}

struct SharedAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override {
    if (size == 0) return nullptr;
    void* p = aligned_alloc(64, (size + 63) / 64 * 64);
    if (p) live.fetch_add(1, std::memory_order_relaxed);
    return p;
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      live.fetch_sub(1, std::memory_order_relaxed);
      free(p);
    }
  }
};

SharedAllocator g_alloc;

const char* const kPrograms[] = {
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\n0: ADD OUT[1].x, IN[0].xxxx, CONST[1].yyyy\n"
    "1: MOV OUT[0], IN[0]\n2: END\n",
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0..1]\n"
    "0: MUL TEMP[0], IN[0].xxxx, CONST[0]\n1: MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n2: MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "3: MAD OUT[0], IN[0].wwww, CONST[3], TEMP[0]\n4: DP3 TEMP[1].x, IN[1], IN[1]\n5: RSQ TEMP[1].x, TEMP[1].xxxx\n"
    "6: MUL OUT[1], IN[1], TEMP[1].xxxx\n7: END\n",
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], IN[0].wwww\n2: END\n",
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0]\nDCL TEMP[0]\nIMM[0] FLT32 {0.5, 1.0, 0.0, 0.0}\n"
    "0: SLT TEMP[0].x, IN[0].xxxx, IMM[0].xxxx\n1: IF TEMP[0].xxxx\n2: MOV OUT[0], CONST[0]\n3: ELSE\n4: MOV OUT[0], IN[0]\n5: ENDIF\n"
    "6: KILL_IF IN[0].yyyy\n7: END\n",
};
constexpr uint32_t kProgramCount = sizeof(kPrograms) / sizeof(kPrograms[0]);

const uint32_t kGpuIds[] = {320, 430, 530, 630, 650, 660};
const uint64_t kChipIds[] = {0x07030001, 0x43050a01, 0x43051401, 0x44050000, 0x44050a31};

struct Reference {
  std::vector<uint8_t> code;
  hardware::gpu::ShaderMetadata metadata;
  ShaderError error = ShaderError::None;
};

ShaderError compile_one(const AdrenoIr3ShaderBackend& backend, const char* text, ShaderBinary& out) {
  ShaderSource src;
  src.stage = strncmp(text, "FRAG", 4) == 0 ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  src.text = StringView(text);
  return backend.compile(src, ShaderOptions(), out);
}

bool same_metadata(const hardware::gpu::ShaderMetadata& a, const hardware::gpu::ShaderMetadata& b) {
  return memcmp(a.target, b.target, sizeof(a.target)) == 0 && a.input_count == b.input_count && a.output_count == b.output_count &&
         a.code_bytes == b.code_bytes && a.vector_registers == b.vector_registers &&
         a.constant_rows == b.constant_rows && a.discards == b.discards;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  std::vector<ChipInfo> chips;
  for (const uint32_t id : kGpuIds) chips.push_back(identify_gpu_id(id).value());
  for (const uint64_t id : kChipIds) chips.push_back(identify_chip(id).value());

  // One backend per chip, shared by every thread below; the references are compiled alone first.
  std::vector<AdrenoIr3ShaderBackend> backends;
  backends.reserve(chips.size());
  for (const ChipInfo& c : chips) backends.emplace_back(g_alloc, c);
  std::vector<Reference> references(chips.size() * kProgramCount);
  for (uint32_t c = 0; c < chips.size(); ++c) {
    for (uint32_t p = 0; p < kProgramCount; ++p) {
      ShaderBinary bin(g_alloc);
      Reference& r = references[c * kProgramCount + p];
      r.error = compile_one(backends[c], kPrograms[p], bin);
      if (r.error != ShaderError::None) {
        fail("reference compile", chips[c].name, p);
        continue;
      }
      const ConstByteView code = bin.code.view();
      r.code.assign(code.data(), code.data() + code.size());
      r.metadata = bin.metadata;
    }
  }

  constexpr uint32_t kThreads = 8, kRounds = 6;
  std::atomic<uint32_t> compiled{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t round = 0; round < kRounds; ++round) {
        for (uint32_t k = 0; k < chips.size() * kProgramCount; ++k) {
          // Each thread walks the list from a different start so that the same backend is in use by several threads at once.
          const uint32_t index = static_cast<uint32_t>((k + t * 5 + round) % (chips.size() * kProgramCount));
          const uint32_t c = index / kProgramCount, p = index % kProgramCount;
          const Reference& r = references[index];
          ShaderBinary bin(g_alloc);
          const ShaderError error = compile_one(backends[c], kPrograms[p], bin);
          if (error != r.error) {
            fail("error differs", chips[c].name, p);
            continue;
          }
          if (error != ShaderError::None) continue;
          const ConstByteView code = bin.code.view();
          if (code.size() != r.code.size() || memcmp(code.data(), r.code.data(), code.size()) != 0) fail("code differs", chips[c].name, p);
          if (!same_metadata(bin.metadata, r.metadata)) fail("metadata differs", chips[c].name, p);
          // The table-driven parts from the same threads: decode every word, recompute the object layout.
          for (uint64_t i = 0; i + 8 <= code.size(); i += 8) {
            uint64_t w = 0;
            for (uint32_t b = 0; b < 8; ++b) w |= static_cast<uint64_t>(code[i + b]) << (8 * b);
            if (decode(w, chips[c].gen()).status != DecodeStatus::Ok) fail("decode", chips[c].name, p);
          }
          const Optional<ObjectLayout> layout = object_layout(chips[c], bin.metadata.target[kTargetInstructions], 0);
          if (!layout.has_value() || layout->total_bytes != code.size()) fail("layout", chips[c].name, p);
          if (!identify_chip(chips[c].chip_id).has_value() && chips[c].chip_id != 0) fail("identify", chips[c].name, p);
          compiled.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread& th : threads) th.join();
  printf("  %u concurrent compiles on %u threads matched the serial ones\n", compiled.load(), kThreads);

  backends.clear();
  if (g_alloc.live.load() != 0) {
    printf("FAILED: %lld allocations leaked\n", static_cast<long long>(g_alloc.live.load()));
    g_failed.fetch_add(1);
  }
  if (g_failed.load() != 0) {
    printf("AdrenoIr3ThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoIr3ThreadsTest: all passed\n");
  return 0;
}
