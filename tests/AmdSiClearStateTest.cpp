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

// Host test of the clear-state buffer and the ring start-up state (docs/Hardware/AMD/SouthernSeaIslands.md section 7.12). The test reads
// the ClearState and DefaultState companions itself (a parser written here, independent of generate_tables.py), decodes the emitted
// SET_CONTEXT_REG packets into a register map and compares the two; it checks the frame (PREAMBLE_CNTL, CONTEXT_CONTROL, the raster
// configuration of 11.3, CLEAR_STATE, the 0x316 pair), the word counts used to size the RLC buffer, and a buffer one word short.
#include <stdio.h>
#include <string.h>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiClearState.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

std::string doc_path(const char* name) {
  std::string here = __FILE__;
  const size_t slash = here.rfind('/');
  here = slash == std::string::npos ? std::string(".") : here.substr(0, slash);
  return here + "/../docs/Hardware/AMD/" + name;
}

std::vector<std::string> cells(const std::string& line) {
  std::vector<std::string> out;
  size_t at = 1;
  while (at < line.size()) {
    const size_t next = line.find('|', at);
    if (next == std::string::npos) break;
    std::string c = line.substr(at, next - at);
    while (!c.empty() && c.front() == ' ') c.erase(c.begin());
    while (!c.empty() && c.back() == ' ') c.pop_back();
    out.push_back(c);
    at = next + 1;
  }
  return out;
}

// The Values table of the ClearState companion: offset -> value for the generation (column 2 GFX6, 3 GFX7), "-" left out.
std::map<uint32_t, uint32_t> clear_values(bool gfx7) {
  std::map<uint32_t, uint32_t> out;
  std::ifstream in(doc_path("SouthernSeaIslands.ClearState.md"));
  std::string line;
  bool values = false;
  while (std::getline(in, line)) {
    if (line.rfind("### Values", 0) == 0) values = true;
    if (!values || line.rfind("| 0x", 0) != 0) continue;
    const std::vector<std::string> c = cells(line);
    if (c.size() != 4) continue;
    const std::string& v = c[gfx7 ? 3 : 2];
    if (v == "-") continue;
    out[static_cast<uint32_t>(std::stoul(c[0], nullptr, 16))] = static_cast<uint32_t>(std::stoul(v, nullptr, 16));
  }
  return out;
}

// The DefaultState companion rows of one generation, in order.
std::vector<std::pair<uint32_t, uint32_t>> default_rows(bool gfx7) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  std::ifstream in(doc_path("SouthernSeaIslands.DefaultState.md"));
  std::string line;
  std::string section;
  while (std::getline(in, line)) {
    if (line.rfind("## GFX6", 0) == 0) section = "6";
    if (line.rfind("## GFX7", 0) == 0) section = "7";
    if (section != (gfx7 ? "7" : "6") || line.size() < 3 || line[0] != '|' || line[2] < '0' || line[2] > '9') continue;
    const std::vector<std::string> c = cells(line);
    if (c.size() != 4) continue;
    out.push_back({static_cast<uint32_t>(std::stoul(c[1], nullptr, 16)), static_cast<uint32_t>(std::stoul(c[3], nullptr, 16))});
  }
  return out;
}

struct Packet {
  uint32_t opcode;
  std::vector<uint32_t> body;
};

std::vector<Packet> packets(ArrayView<const uint32_t> words) {
  std::vector<Packet> out;
  uint64_t i = 0;
  while (i < words.size()) {
    const uint32_t h = words[i];
    if ((h >> 30) != 3) {
      out.push_back({0xFFFFFFFF, {}});
      return out;
    }
    const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
    Packet p{(h >> 8) & 0xFF, {}};
    for (uint32_t k = 0; k < n && i + 1 + k < words.size(); ++k) p.body.push_back(words[i + 1 + k]);
    out.push_back(p);
    i += 1 + n;
  }
  return out;
}

// SET_CONTEXT_REG packets into (offset, value) in emission order.
std::vector<std::pair<uint32_t, uint32_t>> context_writes(const std::vector<Packet>& ps, uint64_t from, uint64_t to) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (uint64_t k = from; k < to && k < ps.size(); ++k) {
    if (ps[k].opcode != 0x69 || ps[k].body.empty()) continue;
    for (uint64_t v = 1; v < ps[k].body.size(); ++v) out.push_back({0x28000 + 4 * (ps[k].body[0] + static_cast<uint32_t>(v) - 1), ps[k].body[v]});
  }
  return out;
}

void test_clear_state(Chip chip) {
  const Generation g = chip_info(chip).generation;
  const bool gfx7 = g == Generation::Gfx7;
  std::vector<uint32_t> buffer(4096, 0);
  AmdSiPm4Writer w(g, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  emit_clear_state(w, chip);
  CHECK(w.ok());
  CHECK_EQ(w.position(), clear_state_words(g));
  const std::vector<Packet> ps = packets(w.written());
  CHECK(ps.size() >= 6);
  if (ps.size() < 6) return;
  CHECK(ps[0].opcode == 0x4A && ps[0].body == std::vector<uint32_t>{2u << 28});
  CHECK(ps[1].opcode == 0x28 && ps[1].body == (std::vector<uint32_t>{0x80000000u, 0x80000000u}));
  const uint64_t n = ps.size();
  CHECK(ps[n - 2].opcode == 0x4A && ps[n - 2].body == std::vector<uint32_t>{3u << 28});
  CHECK(ps[n - 1].opcode == 0x12 && ps[n - 1].body == std::vector<uint32_t>{0});
  // The extents: 7 packets (both generations), then the raster configuration packet.
  CHECK_EQ(n, 2 + 7 + 1 + 2);
  const std::vector<std::pair<uint32_t, uint32_t>> extents = context_writes(ps, 2, 9);
  const std::map<uint32_t, uint32_t> doc = clear_values(gfx7);
  CHECK(doc.size() > 800);
  CHECK_EQ(extents.size(), doc.size());
  uint64_t mismatches = 0;
  for (const auto& [offset, value] : extents) {
    const auto it = doc.find(offset);
    mismatches += it == doc.end() || it->second != value;
  }
  CHECK_EQ(mismatches, 0);
  // Step 4: PA_SC_RASTER_CONFIG (index 0xD4), one word on GFX6 and two on GFX7.
  const RasterConfigDefault r = default_raster_config(chip);
  if (gfx7) {
    CHECK(ps[9].opcode == 0x69 && ps[9].body == (std::vector<uint32_t>{0xD4, r.config, r.config_1}));
  } else {
    CHECK(ps[9].opcode == 0x69 && ps[9].body == (std::vector<uint32_t>{0xD4, r.config}));
  }
  // One word short: the writer fails, and what it wrote still splits into whole packets.
  std::vector<uint32_t> small(clear_state_words(g) - 1, 0);
  AmdSiPm4Writer s(g, ArrayView<uint32_t>(small.data(), small.size()));
  emit_clear_state(s, chip);
  CHECK(!s.ok());
  const std::vector<Packet> partial = packets(s.written());
  CHECK(partial.empty() || partial.back().opcode != 0xFFFFFFFF);
}

void test_start_state(Generation g, StartStateStyle style) {
  const Chip chip = g == Generation::Gfx6 ? Chip::Pitcairn : Chip::Hawaii;
  std::vector<uint32_t> buffer(4096, 0);
  AmdSiPm4Writer w(g, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  emit_start_state(w, chip, style);
  CHECK(w.ok());
  CHECK_EQ(w.position(), start_state_words(g, style));
  const std::vector<Packet> ps = packets(w.written());
  CHECK(!ps.empty());
  if (ps.empty()) return;
  // The 0x316 pair last.
  CHECK(ps.back().opcode == 0x69 && ps.back().body == (std::vector<uint32_t>{0x316, 14, 16}));
  if (style == StartStateStyle::Amdgpu) return;
  // radeon: PREAMBLE begin, CONTEXT_CONTROL on GFX7 only, the list, PREAMBLE end, CLEAR_STATE 0.
  const uint64_t first = g == Generation::Gfx7 ? 2 : 1;
  CHECK(ps[0].opcode == 0x4A);
  CHECK_EQ(ps[1].opcode, g == Generation::Gfx7 ? 0x28u : 0x69u);
  const uint64_t n = ps.size();
  CHECK(ps[n - 3].opcode == 0x4A && ps[n - 2].opcode == 0x12);
  const std::vector<std::pair<uint32_t, uint32_t>> list = context_writes(ps, first, n - 3);
  const std::vector<std::pair<uint32_t, uint32_t>> doc = default_rows(g == Generation::Gfx7);
  CHECK_EQ(doc.size(), g == Generation::Gfx6 ? 150 : 146);
  CHECK(list == doc);
  // 7.12 / DefaultState: 23 and 22 packets.
  CHECK_EQ(n - 3 - first, g == Generation::Gfx6 ? 23 : 22);
}

void test_raster_defaults() {
  CHECK_EQ(default_raster_config(Chip::Tahiti).config, 0x2A00126A);
  CHECK_EQ(default_raster_config(Chip::Pitcairn).config, 0x2A00126A);
  CHECK_EQ(default_raster_config(Chip::CapeVerde).config, 0x0000124A);
  CHECK_EQ(default_raster_config(Chip::Oland).config, 0x00000082);
  CHECK_EQ(default_raster_config(Chip::Hainan).config, 0);
  CHECK_EQ(default_raster_config(Chip::Bonaire).config, 0x16000012);
  CHECK_EQ(default_raster_config(Chip::Hawaii).config, 0x3A00161A);
  CHECK_EQ(default_raster_config(Chip::Hawaii).config_1, 0x2E);
  CHECK_EQ(default_raster_config(Chip::Kaveri).config, 0);
  CHECK_EQ(default_raster_config(Chip::Kabini).config, 0);
  CHECK_EQ(default_raster_config(Chip::Mullins).config, 0);
}

}  // namespace

int main() {
  test_raster_defaults();
  for (const Chip chip : {Chip::Tahiti, Chip::CapeVerde, Chip::Hainan, Chip::Bonaire, Chip::Hawaii, Chip::Kaveri}) test_clear_state(chip);
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    test_start_state(g, StartStateStyle::Amdgpu);
    test_start_state(g, StartStateStyle::Radeon);
  }
  if (g_failed != 0) {
    printf("AmdSiClearStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiClearStateTest: all passed\n");
  return 0;
}
