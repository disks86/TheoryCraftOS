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

// Host test of the MHI host-memory formats (QcomAicMhiFormat, docs/Hardware/Qualcomm/CloudAi100.md 8.2 and 7.2 step 4): the byte layout of a context,
// the ring elements, and the ring rules (alignment, full, free count, pointer validity), with allocation failure.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhiFormat.hpp"

using namespace hardware::qcom_aic;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t le32_at(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
uint64_t le64_at(const uint8_t* p) { return le32_at(p) | uint64_t{le32_at(p + 4)} << 32; }

void test_context_layout() {
  alignas(64) uint8_t memory[2 * kContextBytes] = {};
  ByteView view(memory, sizeof memory);
  ContextFields fields;
  fields.word0 = channel_config(ChannelState::Enabled, kBurstDisabled, 0);
  fields.word1 = kChannelTypeInbound;
  fields.word2 = 0;
  fields.rbase = 0x1'2345'6000ull;
  fields.rlen = 512;
  fields.rp = 0x1'2345'6010ull;
  fields.wp = 0x1'2345'6020ull;
  write_context(view, kContextBytes, fields);   // the second context: index 1 at byte 44 (4-byte aligned, not 8)
  const uint8_t* c = memory + 44;
  CHECK(le32_at(c + 0) == (1u | (2u << 8)));   // CHSTATE 7:0 = ENABLED, BRSTMODE 9:8 = disabled (2), POLLCFG 15:10 = 0
  CHECK(le32_at(c + 4) == 2 && le32_at(c + 8) == 0);
  CHECK(le64_at(c + 12) == 0x1'2345'6000ull && le64_at(c + 20) == 512 && le64_at(c + 28) == 0x1'2345'6010ull && le64_at(c + 36) == 0x1'2345'6020ull);
  for (int i = 0; i < 44; ++i) CHECK(memory[i] == 0);   // the first context untouched
  const ContextFields back = read_context(view, kContextBytes);
  CHECK(back.word0 == fields.word0 && back.word1 == 2 && back.rbase == fields.rbase && back.rlen == 512 && back.rp == fields.rp && back.wp == fields.wp);
  CHECK(channel_config(ChannelState::Error, kBurstEnabled, 0x3f) == (5u | (3u << 8) | (0x3fu << 10)));
}

void test_elements() {
  const RingElement tre = transfer_element(0xdead'beef'0000ull, 0x1234, kTreChain | kTreIeot | 0xf0000000u);
  CHECK(tre.ptr == 0xdead'beef'0000ull && tre.dword0 == 0x1234 && tre.dword1 == ((2u << 16) | 1u | (1u << 9)));   // stray bits dropped
  CHECK(command_element(ElementType::StartChannel, 11).dword1 == ((11u << 24) | (18u << 16)) && command_element(ElementType::StartChannel, 11).ptr == 0);
  CHECK(command_element(ElementType::StopChannel, 3).dword1 == ((3u << 24) | (17u << 16)));
  CHECK(command_element(ElementType::ResetChannel, 127).dword1 == ((127u << 24) | (16u << 16)));
  CHECK(command_element(ElementType::Nop, 9).dword1 == (1u << 16));
  RingElement event;
  event.dword0 = (0x02u << 24) | 0x0100;
  event.dword1 = (13u << 24) | (0x22u << 16);
  CHECK(event.type() == 0x22 && event.channel() == 13 && event.code() == 2 && event.length() == 0x100);
  alignas(64) uint8_t memory[32] = {};
  ByteView view(memory, sizeof memory);
  SharedWords::store_element(view, 16, tre);
  CHECK(le64_at(memory + 16) == tre.ptr && le32_at(memory + 24) == tre.dword0 && le32_at(memory + 28) == tre.dword1);
  const RingElement back = SharedWords::load_element(view, 16);
  CHECK(back.ptr == tre.ptr && back.dword0 == tre.dword0 && back.dword1 == tre.dword1);
}

void test_ring() {
  drivertest::DmaArena arena;
  {
    MhiRing ring;
    CHECK(!ring.allocate(arena, 0) && !ring.allocate(arena, 1) && !ring.allocate(arena, 48));   // not a power of two
    CHECK(ring.allocate(arena, 32));
    CHECK(ring.length() == 512 && (ring.base() & 511) == 0 && ring.last() == ring.base() + 496);
    CHECK(ring.wp() == ring.base() && ring.rp() == ring.base() && ring.free_elements() == 31 && !ring.full());
    CHECK(ring.contains(ring.base()) && ring.contains(ring.last()) && !ring.contains(ring.base() + 512) && !ring.contains(ring.base() + 8) &&
          !ring.contains(ring.base() - 16));
    CHECK(ring.next(ring.last()) == ring.base() && ring.index_of(ring.base() + 32) == 2 && ring.pointer_at(33) == ring.base() + 16);
    for (uint32_t i = 0; i < 31; ++i) CHECK(ring.push(transfer_element(0x1000 + i, 1, kTreIeot)));
    CHECK(ring.full() && ring.free_elements() == 0 && !ring.push(transfer_element(0, 1, 0)));
    CHECK(ring.at(ring.base() + 16 * 30).ptr == 0x1000 + 30);
    ring.set_rp(ring.pointer_at(5));
    CHECK(ring.free_elements() == 5 && !ring.full());
    CHECK(ring.push(transfer_element(0x9000, 1, 0)));
    CHECK(ring.wp() == ring.base() && ring.free_elements() == 4);   // wrapped
    MhiRing big;
    CHECK(big.allocate(arena, 128) && (big.base() & 2047) == 0);
  }
  CHECK(arena.live_device_allocations() == 0);
  arena.fail_after(0);
  MhiRing ring;
  CHECK(!ring.allocate(arena, 32) && !ring.allocated());
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_context_layout();
  test_elements();
  test_ring();
  if (g_failed) {
    printf("QcomAicMhiFormatTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomAicMhiFormatTest: all passed\n");
  return 0;
}
