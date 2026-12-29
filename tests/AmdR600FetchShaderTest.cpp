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

// The fetch-shader generator of the R600/R700 unit (R600R700/AmdR600FetchShader, docs/Hardware/AMD/R600R700.md 11.10 "Fetch shader
// convention"): per-vertex, per-instance and divided-instance attributes, buffer ids 160 + b, the formats' words, the divisor
// literal, RET at the end, the clause split on R6xx, big-endian swaps, refusals, and every out-of-memory point.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdR600Alloc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600FetchShader.hpp"

using namespace hardware::amd_r600;
using amd_r600_test::FakeAmdR600Alloc;
using hardware::amd_radeon::Family;
using St = AmdR600AsmStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kR600 = AmdR600Chip::for_tests(Family::R600, 0x9400);
const AmdR600Chip kRv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);

uint32_t bits(uint32_t word, uint32_t lo, uint32_t width) { return (word >> lo) & ((1u << width) - 1u); }

AmdR600FormatId id(const char* name) {
  AmdR600FormatId out = 0;
  if (!find_format(name, &out)) printf("no format %s\n", name);
  return out;
}

void test_layout() {
  FakeAmdR600Alloc alloc;
  {
    AmdR600VertexElement e[3];
    e[0].format = id("R32G32B32_FLOAT");
    e[0].buffer = 0;
    e[1].format = id("R8G8B8A8_UNORM");
    e[1].buffer = 0;
    e[1].offset = 12;
    e[2].format = id("R16G16_SINT");
    e[2].buffer = 3;
    e[2].instance_divisor = 3;
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(build_fetch_shader(kRv770, ArrayView<const AmdR600VertexElement>(e, 3), false, alloc, out, &info) == St::Ok);
    // CF: ALU (the divisor), VTX (3 fetches), RET.  6 CF words; the ALU clause at word 6 (ADDR 3): MULHI_UINT + literal pair;
    // the fetch clause on the next 4-word boundary (word 12, ADDR 6).
    CHECK(info.cf_count == 3 && info.alu_clauses == 1 && info.fetch_clauses == 1 && info.num_gprs == 4 && info.stack_size == 0);
    CHECK(out[0] == 3 && bits(out[1], 26, 4) == 8 && bits(out[1], 18, 7) == 1);
    CHECK(out[2] == 6 && bits(out[3], 23, 7) == 2 && bits(out[3], 10, 3) == 2);
    CHECK(bits(out[5], 23, 7) == 0x14 && bits(out[5], 21, 1) == 0);
    // MULHI_UINT R3.x = R0.w * literal (2^32 / 3 + 1).
    CHECK(bits(out[6], 0, 9) == 0 && bits(out[6], 10, 2) == 3 && bits(out[6], 13, 9) == kSelLiteral && bits(out[7], 7, 11) == 0x76 &&
          bits(out[7], 21, 7) == 3 && out[8] == 0x55555556u && out[8] == instance_divisor_literal(3));
    // Fetch 0: per vertex from R0.x, buffer 160, 12 bytes, 32_32_32_FLOAT, X Y Z 1.
    CHECK(bits(out[12], 5, 2) == 0 && bits(out[12], 8, 8) == 160 && bits(out[12], 16, 7) == 0 && bits(out[12], 24, 2) == 0 &&
          bits(out[12], 26, 6) == 11);
    CHECK(bits(out[13], 0, 7) == 1 && bits(out[13], 22, 6) == 0x30 && bits(out[13], 9, 12) == (0u | 1u << 3 | 2u << 6 | 5u << 9));
    CHECK(bits(out[14], 0, 16) == 0 && bits(out[14], 19, 1) == 1 && bits(out[14], 16, 2) == 0);
    // Fetch 1: offset 12, 8_8_8_8.
    CHECK(bits(out[17], 0, 7) == 2 && bits(out[17], 22, 6) == 0x1A && bits(out[18], 0, 16) == 12 && bits(out[16], 26, 6) == 3);
    // Fetch 2: per instance from the divided index in R3.x, buffer 163, INT, signed.
    CHECK(bits(out[20], 5, 2) == 1 && bits(out[20], 8, 8) == 163 && bits(out[20], 16, 7) == 3 && bits(out[20], 24, 2) == 0);
    CHECK(bits(out[21], 0, 7) == 3 && bits(out[21], 28, 2) == 1 && bits(out[21], 30, 1) == 1);
  }
  {
    // Divisor 1: R0.w with INSTANCE_DATA and no ALU clause; big-endian 16-bit swap.
    AmdR600VertexElement e;
    e.format = id("R16G16B16A16_FLOAT");
    e.instance_divisor = 1;
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(&e, 1), true, alloc, out, &info) == St::Ok);
    CHECK(info.cf_count == 2 && info.alu_clauses == 0 && bits(out[4], 5, 2) == 1 && bits(out[4], 24, 2) == 3 && bits(out[6], 16, 2) == 1);
  }
  {
    // 9 elements on R6xx: two fetch clauses.
    AmdR600VertexElement e[9];
    for (uint32_t i = 0; i < 9; ++i) {
      e[i].format = id("R32_FLOAT");
      e[i].offset = static_cast<uint16_t>(4 * i);
    }
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(e, 9), false, alloc, out, &info) == St::Ok);
    CHECK(info.fetch_clauses == 2 && info.num_gprs == 10);
    CHECK(build_fetch_shader(kRv770, ArrayView<const AmdR600VertexElement>(e, 9), false, alloc, out, &info) == St::Ok);
    CHECK(info.fetch_clauses == 1);
  }
  {
    // An empty layout is a RET alone.
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(), false, alloc, out, &info) == St::Ok);
    CHECK(info.cf_count == 1 && out.count() == 2 && bits(out[1], 23, 7) == 0x14);
  }
  CHECK(alloc.live() == 0);
  CHECK(instance_divisor_literal(0) == 0 && instance_divisor_literal(1) == 0 && instance_divisor_literal(2) == 0x80000001u &&
        instance_divisor_literal(0xFFFFFFFFu) == 2);
}

void test_refusals() {
  FakeAmdR600Alloc alloc;
  List<uint32_t> out(alloc);
  AmdR600VertexElement e;
  e.format = id("R32_FLOAT");
  e.buffer = 16;
  CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(&e, 1), false, alloc, out, nullptr) == St::BadOperand);
  e.buffer = 0;
  e.format = id("Z24_UNORM_S8_UINT");
  CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(&e, 1), false, alloc, out, nullptr) == St::BadOperand);
  e.format = static_cast<AmdR600FormatId>(kFormatCount);
  CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(&e, 1), false, alloc, out, nullptr) == St::BadOperand);
  AmdR600VertexElement many[33];
  for (AmdR600VertexElement& m : many) m.format = id("R32_FLOAT");
  CHECK(build_fetch_shader(kR600, ArrayView<const AmdR600VertexElement>(many, 33), false, alloc, out, nullptr) == St::BadOperand);
  CHECK(out.count() == 0);
}

void test_out_of_memory() {
  FakeAmdR600Alloc alloc;
  AmdR600VertexElement e[4];
  for (uint32_t i = 0; i < 4; ++i) {
    e[i].format = id("R32G32_FLOAT");
    e[i].instance_divisor = i;
  }
  bool ok = false;
  for (int64_t n = 0; n < 100 && !ok; ++n) {
    alloc.fail_after(n);
    St s;
    {
      List<uint32_t> out(alloc);
      s = build_fetch_shader(kRv770, ArrayView<const AmdR600VertexElement>(e, 4), false, alloc, out, nullptr);
      CHECK(s == St::Ok || s == St::OutOfMemory);
    }
    CHECK(alloc.live() == 0);
    ok = s == St::Ok && alloc.failures() == 0;
  }
  CHECK(ok);
}

}  // namespace

int main() {
  test_layout();
  test_refusals();
  test_out_of_memory();
  if (g_failed) {
    printf("AmdR600FetchShaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600FetchShaderTest: all passed\n");
  return 0;
}
