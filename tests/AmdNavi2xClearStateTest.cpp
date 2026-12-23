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

// Host test of the GFX10.3 clear-state buffer, the clear-state ring stream and the cleaner-shader helpers (docs/Hardware/AMD/Navi2x.md
// sections 7.6, 7.7, 7.10; Navi2x.ClearState.md). The stream is decoded packet by packet and compared with the companion's values.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClearState.hpp"

using namespace hardware::amd_navi2x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Packet {
  uint8_t opcode;
  std::vector<uint32_t> body;
};

// Splits a type-3 stream into packets; false on anything else or a packet that runs past the end.
bool decode(const std::vector<uint32_t>& words, size_t length, std::vector<Packet>* out) {
  size_t at = 0;
  while (at < length) {
    const uint32_t header = words[at];
    if ((header >> 30) != 3) return false;
    const size_t body = ((header >> 16) & 0x3FFF) + 1;
    if (body > length - at - 1) return false;
    Packet p{static_cast<uint8_t>(header >> 8), {}};
    p.body.assign(words.begin() + static_cast<long>(at + 1), words.begin() + static_cast<long>(at + 1 + body));
    out->push_back(p);
    at += 1 + body;
  }
  return true;
}

void test_buffer() {
  CHECK_EQ(clear_state_buffer_words(), 949);
  CHECK_EQ(clear_state_ring_words(), 953);
  std::vector<uint32_t> words(clear_state_buffer_words() + 8, 0xCDCDCDCD);
  CHECK(build_clear_state_buffer(ArrayView<uint32_t>(words.data(), words.size())));
  std::vector<uint32_t> exact(clear_state_buffer_words(), 0xCDCDCDCD);
  CHECK(build_clear_state_buffer(ArrayView<uint32_t>(exact.data(), exact.size())));
  CHECK_EQ(words[clear_state_buffer_words()], 0xCDCDCDCD);   // nothing past the buffer
  std::vector<Packet> packets;
  CHECK(decode(exact, exact.size(), &packets));
  CHECK_EQ(packets.size(), 2 + kClearStateExtentCount + 3);
  if (packets.size() != 2 + kClearStateExtentCount + 3) return;
  CHECK_EQ(exact[0], 0xC0004A00);
  CHECK(packets[0].opcode == kOpcodePreambleCntl && packets[0].body == std::vector<uint32_t>{0x20000000});
  CHECK(packets[1].opcode == kOpcodeContextControl && packets[1].body == (std::vector<uint32_t>{0x80000000, 0x80000000}));
  uint32_t value = 0;
  for (uint32_t e = 0; e < kClearStateExtentCount; ++e) {
    const Packet& p = packets[2 + e];
    CHECK_EQ(p.opcode, kOpcodeSetContextReg);
    CHECK_EQ(p.body.size(), 1 + kClearStateExtents[e].count);
    CHECK_EQ(p.body[0], kClearStateExtents[e].first - 0xA000);
    for (uint32_t i = 0; i < kClearStateExtents[e].count && i + 1 < p.body.size(); ++i) CHECK_EQ(p.body[1 + i], kClearStateValues[value++]);
  }
  // Spot values of the companion: PA_SC_SCREEN_SCISSOR_BR-like 0x40004000 at register 0xA00D, extent 2 starts at 0xA0D8.
  CHECK_EQ(packets[2].body[1 + 0xD], 0x40004000);
  CHECK_EQ(packets[3].body[0], 0xD8);
  const Packet& steering = packets[2 + kClearStateExtentCount];
  CHECK(steering.opcode == kOpcodeSetContextReg && steering.body == (std::vector<uint32_t>{0xD7, 0}));
  CHECK(packets[3 + kClearStateExtentCount].opcode == kOpcodePreambleCntl);
  CHECK(packets[3 + kClearStateExtentCount].body == std::vector<uint32_t>{0x30000000});
  CHECK(packets[4 + kClearStateExtentCount].opcode == kOpcodeClearState);
  CHECK(packets[4 + kClearStateExtentCount].body == std::vector<uint32_t>{0});
}

void test_ring_stream_and_room() {
  std::vector<uint32_t> words(clear_state_ring_words(), 0);
  CHECK(build_clear_state_ring_stream(ArrayView<uint32_t>(words.data(), words.size())));
  std::vector<Packet> packets;
  CHECK(decode(words, words.size(), &packets));
  CHECK(!packets.empty() && packets.back().opcode == kOpcodeSetBase);
  CHECK(!packets.empty() && packets.back().body == (std::vector<uint32_t>{3, 0x8000, 0x8000}));
  // One word short: refused, and nothing written.
  for (uint32_t shortfall : {1u, 100u, 949u}) {
    std::vector<uint32_t> small(clear_state_ring_words() - shortfall, 0x11111111);
    CHECK(!build_clear_state_ring_stream(ArrayView<uint32_t>(small.data(), small.size())));
    for (uint32_t w : small) CHECK_EQ(w, 0x11111111);
    std::vector<uint32_t> small_buffer(clear_state_buffer_words() - (shortfall > 948 ? 948 : shortfall), 0x22222222);
    CHECK(!build_clear_state_buffer(ArrayView<uint32_t>(small_buffer.data(), small_buffer.size())));
    for (uint32_t w : small_buffer) CHECK_EQ(w, 0x22222222);
  }
  CHECK(!build_clear_state_buffer(ArrayView<uint32_t>()));
  // A flipped header bit makes the stream undecodable or different: the decoder used above sees it (guards the test itself).
  words[0] ^= 1u << 20;
  std::vector<Packet> broken;
  CHECK(!decode(words, words.size(), &broken) || broken.size() != packets.size() || broken[0].body != packets[0].body);
}

void test_cleaner_shader() {
  std::vector<uint32_t> buffer(64, 0);
  CHECK(copy_cleaner_shader(ArrayView<uint32_t>(buffer.data(), buffer.size())));
  for (uint32_t i = 0; i < kCleanerShaderWords; ++i) CHECK_EQ(buffer[i], kCleanerShader[i]);
  CHECK_EQ(buffer[60], 0);
  std::vector<uint32_t> small(59, 0);
  CHECK(!copy_cleaner_shader(ArrayView<uint32_t>(small.data(), small.size())));
  CleanerShaderAddress address{};
  CHECK(cleaner_shader_address(0x0000800012345600ull, &address));
  CHECK_EQ(address.low, 0x00123456);
  CHECK_EQ(address.high, 0x00000080);
  CHECK(!cleaner_shader_address(0x0000800012345680ull, &address));
  uint32_t packet[2] = {0xFFFFFFFF, 0xFFFFFFFF};
  CHECK(build_run_cleaner_shader(ArrayView<uint32_t>(packet, 2)));
  CHECK_EQ(packet[0], 0xC000D200);
  CHECK_EQ(packet[1], 0);
  CHECK(!build_run_cleaner_shader(ArrayView<uint32_t>(packet, 1)));
}

}  // namespace

int main() {
  test_buffer();
  test_ring_stream_and_room();
  test_cleaner_shader();
  if (g_failed) {
    printf("AmdNavi2xClearStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xClearStateTest: all passed\n");
  return 0;
}
