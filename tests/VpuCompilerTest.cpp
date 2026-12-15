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

// Host test for the Intel NPU compiler: its programs are run by a pretend NPU (VpuSim.hpp) and the sums compared, for both generations, all the tiles and the sizes
// around every limit. Where Intel's own headers are at hand (see VpuHeaders37xx.cpp), each structure is also compared with them field by field.
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuMatmul.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram.hpp"
#include "VpuSim.hpp"

using namespace hardware::vpu;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int check_headers_37xx(const MatmulShape& shape, const MatmulAddresses& at, const uint8_t* program);  // the number of differences, or -1 without the headers
int check_headers_40xx(const MatmulShape& shape, const MatmulAddresses& at, const uint8_t* program);

static uint32_t g_random = 7;
static int8_t number() {
  g_random = g_random * 1664525 + 1013904223;
  return (g_random >> 16 & 15) == 0 ? -128 : static_cast<int8_t>(g_random >> 24);
}

struct Memory {
  struct Part { std::vector<uint8_t> bytes; bool writable; };
  std::map<uint64_t, Part> parts;
  uint8_t* find(uint64_t address, uint64_t bytes, bool write) {
    auto it = parts.upper_bound(address);
    if (it == parts.begin()) return nullptr;
    --it;
    const uint64_t offset = address - it->first;
    if ((write && !it->second.writable) || offset >= it->second.bytes.size() || bytes > it->second.bytes.size() - offset) return nullptr;
    return it->second.bytes.data() + offset;
  }
};

struct Case {
  MatmulShape shape;
  MatmulAddresses at;
  Memory memory;
  std::vector<int8_t> a, b;

  Case(Generation generation, uint32_t tiles, uint32_t strips, uint32_t rows, uint32_t vectors) {
    shape.generation = generation, shape.tiles = tiles, shape.strips = strips, shape.rows = rows, shape.vectors = vectors;
    at.program = generation == Generation::V37xx ? 0xA0010000 : 0x100010000;
    at.tables = 0x200000000, at.weights = 0x210000040, at.inputs = 0x1000000000, at.results = 0x1010000000;
    add(at.tables, kTablesBytes, false);
    CHECK(write_weight_tables(ArrayView<uint8_t>(memory.parts[at.tables].bytes.data(), kTablesBytes)));
    add(at.weights, shape.weights_bytes(), false);
    add(at.inputs, shape.inputs_bytes(), false);
    add(at.results, shape.results_bytes(), true);
    add(at.program, shape.program_bytes(), false);
    a.resize(shape.weights_bytes()), b.resize(shape.inputs_bytes());
    for (size_t i = 0; i < a.size(); ++i) a[i] = number(), memory.parts[at.weights].bytes[i] = static_cast<uint8_t>(a[i]);
    for (size_t i = 0; i < b.size(); ++i) b[i] = number(), memory.parts[at.inputs].bytes[i] = static_cast<uint8_t>(b[i]);
    CHECK(build_matmul_program(shape, at, program()));
  }
  void add(uint64_t where, uint64_t bytes, bool writable) { memory.parts[where] = {std::vector<uint8_t>(bytes, 0xCC), writable}; }
  ArrayView<uint8_t> program() {
    std::vector<uint8_t>& p = memory.parts[at.program].bytes;
    return ArrayView<uint8_t>(p.data(), p.size());
  }
  std::string run(uint64_t seed) {
    VpuSim sim(shape.generation == Generation::V40xx,
               [&](uint64_t where, uint8_t* to, uint64_t bytes) { const uint8_t* p = memory.find(where, bytes, false); if (p) std::copy(p, p + bytes, to); return p != nullptr; },
               [&](uint64_t where, const uint8_t* from, uint64_t bytes) { uint8_t* p = memory.find(where, bytes, true); if (p) std::copy(from, from + bytes, p); return p != nullptr; });
    sim.random += seed;
    if (!sim.run(at.program)) return sim.error;
    if (sim.inferences != 1 || sim.convolutions != shape.steps()) return "amount of work";
    return "";
  }
  bool right_quietly() { return right(1, true); }
  bool right(uint32_t stride = 1, bool quiet = false) {
    const std::vector<uint8_t>& r = memory.parts[at.results].bytes;
    for (uint32_t s = 0; s < shape.strips; ++s)
      for (uint32_t row = 0; row < shape.rows; row += stride)
        for (uint32_t v = 0; v < shape.vectors; ++v) {
          int32_t sum = 0;
          for (uint32_t k = 0; k < 256; ++k) sum += a[(uint64_t{s} * shape.rows + row) * 256 + k] * b[(uint64_t{s} * shape.positions() + v) * 256 + k];
          const uint64_t o = shape.results_offset(s, row / 1024, v) + row % 1024 * 4;
          const uint32_t got = r[o] | r[o + 1] << 8 | r[o + 2] << 16 | uint32_t{r[o + 3]} << 24;
          if (got != static_cast<uint32_t>(sum)) {
            if (!quiet) printf("strip %u row %u vector %u: %d, not %d\n", s, row, v, static_cast<int32_t>(got), sum);
            return false;
          }
        }
    return true;
  }
};

static void test_products() {
  struct { Generation g; uint32_t tiles; } machines[] = {{Generation::V37xx, 1}, {Generation::V37xx, 2}, {Generation::V40xx, 1}, {Generation::V40xx, 2}, {Generation::V40xx, 3}, {Generation::V40xx, 4}, {Generation::V40xx, 5}, {Generation::V40xx, 6}};
  struct { uint32_t strips, rows, vectors, seeds; } sizes[] = {
      {1, 16, 1, 3}, {1, 16, 2, 2}, {2, 32, 3, 2}, {1, 1024, 4, 2}, {1, 1040, 5, 2}, {3, 48, 8, 4}, {2, 2048 + 16, 15, 1}, {40, 16, 16, 20}, {33, 16, 1, 20}, {3, 1024, 64, 1}, {1, 3072 + 512, 63, 1}, {90, 16, 7, 10}};
  for (const auto& m : machines)
    for (const auto& z : sizes) {
      Case c(m.g, m.tiles, z.strips, z.rows, z.vectors);
      for (uint32_t seed = 0; seed < z.seeds; ++seed) {
        std::fill(c.memory.parts[c.at.results].bytes.begin(), c.memory.parts[c.at.results].bytes.end(), 0xCC);
        const std::string error = c.run(seed * 7919);
        if (!error.empty()) printf("generation %u, %u tiles, %u strips, %u rows, %u vectors: %s\n", static_cast<unsigned>(m.g), m.tiles, z.strips, z.rows, z.vectors, error.c_str());
        CHECK(error.empty() && c.right(z.rows > 64 ? 7 : 1));
        if (!error.empty()) break;
      }
    }
}

// More tasks than any of the firmware's rings holds, and more barriers than there are numbers for a byte or two.
static void test_long() {
  for (const Generation g : {Generation::V37xx, Generation::V40xx}) {
    Case c(g, g == Generation::V37xx ? 2 : 4, 1500, 16, 1);
    const std::string error = c.run(1);
    if (!error.empty()) printf("long: %s\n", error.c_str());
    CHECK(error.empty() && c.right());
  }
}

static void test_refusals() {
  Case c(Generation::V37xx, 2, 2, 32, 4);
  const auto refused = [&](auto change) {
    MatmulShape s = c.shape;
    MatmulAddresses at = c.at;
    change(s, at);
    std::vector<uint8_t> out(1 << 20);
    return !build_matmul_program(s, at, ArrayView<uint8_t>(out.data(), out.size()));
  };
  CHECK(!refused([](auto&, auto&) {}));
  CHECK(refused([](auto& s, auto&) { s.rows = 33; }));
  CHECK(refused([](auto& s, auto&) { s.rows = 0; }));
  CHECK(refused([](auto& s, auto&) { s.rows = 0xFFFFFFF0; }));
  CHECK(refused([](auto& s, auto&) { s.strips = 0; }));
  CHECK(refused([](auto& s, auto&) { s.strips = 65537; }));
  CHECK(refused([](auto& s, auto&) { s.strips = 40000, s.rows = 2048; }));
  CHECK(refused([](auto& s, auto&) { s.vectors = 0; }));
  CHECK(refused([](auto& s, auto&) { s.vectors = 65; }));
  CHECK(refused([](auto& s, auto&) { s.tiles = 0; }));
  CHECK(refused([](auto& s, auto&) { s.tiles = 3; }));
  CHECK(refused([](auto& s, auto&) { s.generation = Generation::V40xx, s.tiles = 7; }));
  CHECK(refused([](auto&, auto& at) { at.program += 8; }));
  CHECK(refused([](auto&, auto& at) { at.program = 0xFFFFFFC0; }));
  CHECK(refused([](auto&, auto& at) { at.program = 0; }));
  CHECK(refused([](auto&, auto& at) { at.weights = (1ull << 40) - 64; }));
  CHECK(refused([](auto&, auto& at) { at.results += 4; }));
  CHECK(refused([](auto&, auto& at) { at.inputs = ~63ull; }));
  std::vector<uint8_t> small(c.shape.program_bytes() - 1);
  CHECK(!build_matmul_program(c.shape, c.at, ArrayView<uint8_t>(small.data(), small.size())));
  CHECK(!write_weight_tables(ArrayView<uint8_t>(small.data(), kTablesBytes - 1 < small.size() ? kTablesBytes - 1 : small.size())));
}

// The pretend NPU is worth its answers only if it notices a wrong program, and it must come to an end with any.
static void test_damage() {
  for (const Generation g : {Generation::V37xx, Generation::V40xx}) {
    Case c(g, 2, 3, 32, 2);
    const std::vector<uint8_t> good(c.program().begin(), c.program().end());
    uint32_t refused = 0, harmless = 0, wrong = 0;
    for (uint32_t i = 0; i < 3000; ++i) {
      g_random = g_random * 1664525 + 1013904223;
      const uint32_t bit = (g_random >> 3) % static_cast<uint32_t>(good.size() * 8);
      std::copy(good.begin(), good.end(), c.program().begin());
      c.program()[bit / 8] ^= static_cast<uint8_t>(1 << bit % 8);
      std::fill(c.memory.parts[c.at.results].bytes.begin(), c.memory.parts[c.at.results].bytes.end(), 0xCC);
      if (!c.run(i).empty()) ++refused;
      else ++(c.right_quietly() ? harmless : wrong);
    }
    // Harmless are the bits of padding, hints and clean-up numbers; wrong, those of addresses that lead to other numbers.
    printf("damaged programs: %u refused, %u wrong, %u harmless\n", refused, wrong, harmless);
    CHECK(refused > 2 * (wrong + harmless));
    const ProgramLayout layout(c.shape);
    const uint64_t used = layout.barriers + uint64_t{Schedule(c.shape).barriers()} * ProgramLayout::kBarrierBytes;  // (padding follows)
    for (uint32_t size = 0; size < used; size += 97) {  // and cut short
      c.memory.parts[c.at.program].bytes.assign(good.begin(), good.begin() + size);
      CHECK(!c.run(size).empty());
    }
  }
}

static void test_headers() {
  for (const uint32_t tiles : {1, 2}) {
    Case c(Generation::V37xx, tiles, 5, 1024 + 48, 13);
    const int differences = check_headers_37xx(c.shape, c.at, c.program().data());
    if (differences < 0) { printf("Intel's headers are not here: structures not compared with them\n"); return; }
    CHECK(differences == 0);
  }
  for (const uint32_t tiles : {1, 4}) {
    Case c(Generation::V40xx, tiles, 5, 1024 + 48, 13);
    CHECK(check_headers_40xx(c.shape, c.at, c.program().data()) == 0);
  }
}

int main() {
  test_products();
  test_long();
  test_refusals();
  test_damage();
  test_headers();
  printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
