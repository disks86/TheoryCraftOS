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

// Host test of the Adreno stream walker (AdrenoCsWalker) against the IB rules of docs/Hardware/Qualcomm/AdrenoCommandStream.md 10.4 and 11.1: levels,
// chains, draw-state groups, ring wrap, every rule break, every truncated prefix and every single-bit flip of a valid stream, allocation failure at
// every index.
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// GPU memory: buffers at fixed addresses.
struct FakeMemory final : IGpuMemory {
  std::map<uint64_t, std::vector<uint32_t>> buffers;
  bool read(uint64_t address, ByteView out) override {
    for (auto& [base, words] : buffers) {
      const uint64_t bytes = words.size() * 4;
      if (address >= base && address - base <= bytes && out.size() <= bytes - (address - base)) {
        memcpy(out.data(), reinterpret_cast<const uint8_t*>(words.data()) + (address - base), out.size());
        return true;
      }
    }
    return false;
  }
};

struct Recorder final : IStreamVisitor {
  Generation generation;
  std::vector<std::string> lines;
  uint32_t stop_after = UINT32_MAX;
  explicit Recorder(Generation g) : generation(g) {}
  bool packet(const StreamPacket& packet) override {
    FixedString<192> line;
    format_stream_packet(generation, packet, line);
    lines.emplace_back(line.view().data(), line.view().size());
    return lines.size() < stop_after;
  }
};

std::vector<uint32_t> build(DmaArena& arena, Generation generation, void (*fill)(StreamWriter&)) {
  List<uint32_t> list(arena);
  StreamWriter writer(generation, list);
  fill(writer);
  std::vector<uint32_t> out;
  if (!writer.ok()) {
    printf("writer failed: %s\n", writer_error_name(writer.error()));
    return out;
  }
  for (uint64_t i = 0; i < list.count(); ++i) out.push_back(list[i]);
  return out;
}

ArrayView<const uint32_t> view(const std::vector<uint32_t>& v) { return ArrayView<const uint32_t>(v.data(), v.size()); }

bool has(const std::vector<std::string>& lines, const char* text) {
  for (const std::string& line : lines) {
    if (line == text) return true;
  }
  return false;
}

void dump(const std::vector<std::string>& lines) {
  for (const std::string& line : lines) printf("    %s\n", line.c_str());
}

constexpr uint64_t kIb1 = 0x1'0000'1000ull, kIb2 = 0x1'0000'2000ull, kGroup = 0x1'0000'3000ull, kChained = 0x1'0000'4000ull;

void test_levels(DmaArena& arena) {
  FakeMemory memory;
  memory.buffers[kIb2] = build(arena, Generation::A6xx, [](StreamWriter& w) {
    const uint32_t v[1] = {0x1234};
    w.mem_write(0x9000, ArrayView<const uint32_t>(v, 1));
  });
  memory.buffers[kGroup] = build(arena, Generation::A6xx, [](StreamWriter& w) { w.write_register(0x9300, 5); });
  memory.buffers[kIb1] = build(arena, Generation::A6xx, [](StreamWriter& w) {
    w.indirect_buffer(kIb2, 4);
    // Two groups: one live, one disabled (not entered).
    w.packet(op::kCpSetDrawState, {2u | (1u << 24), static_cast<uint32_t>(kGroup), static_cast<uint32_t>(kGroup >> 32), (1u << 17) | (2u << 24), 0, 0});
    w.nop(1);
  });
  const std::vector<uint32_t> ring = build(arena, Generation::A6xx, [](StreamWriter& w) {
    w.indirect_buffer(kIb1, 13);
    w.write_register(0x885, 1);
  });
  Recorder recorder(Generation::A6xx);
  StreamWalker walker(arena, Generation::A6xx, &memory, recorder);
  WalkReport report;
  CHECK(walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report));
  CHECK(report.error == WalkError::None && report.buffers == 3 && report.packets == 7);
  const std::vector<std::string> expected = {"RB 0x8000: CP_INDIRECT_BUFFER (0x3f) count 3", "IB1 0x100001000: CP_INDIRECT_BUFFER (0x3f) count 3",
                                             "IB2 0x100002000: CP_MEM_WRITE (0x3d) count 3", "IB1 0x100001010: CP_SET_DRAW_STATE (0x43) count 6",
                                             "DRAW_STATE 0x100003000: WRITE 0x9300 x1", "IB1 0x10000102c: CP_NOP (0x10) count 1",
                                             "RB 0x8010: WRITE 0x885 x1"};
  if (recorder.lines != expected) {
    CHECK(recorder.lines == expected);
    dump(recorder.lines);
  }
  // Without following: only the ring.
  Recorder flat(Generation::A6xx);
  WalkOptions no_follow;
  no_follow.follow_ibs = false;
  no_follow.follow_draw_state = false;
  StreamWalker shallow(arena, Generation::A6xx, &memory, flat, no_follow);
  CHECK(shallow.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && flat.lines.size() == 2 && report.buffers == 0);
  // The visitor stops: true, stopped, nothing after.
  Recorder stopping(Generation::A6xx);
  stopping.stop_after = 3;
  StreamWalker stopper(arena, Generation::A6xx, &memory, stopping);
  CHECK(stopper.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.stopped && stopping.lines.size() == 3);
}

void test_rule_breaks(DmaArena& arena) {
  struct Case {
    const char* name;
    WalkError expected;
    StreamLevel level;
  };
  FakeMemory memory;
  Recorder recorder(Generation::A6xx);
  StreamWalker walker(arena, Generation::A6xx, &memory, recorder);
  WalkReport report;
  // IB2 calling an IB.
  memory.buffers[kIb2] = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer(kIb1, 4); });
  memory.buffers[kIb1] = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer(kIb2, 4); });
  std::vector<uint32_t> ring = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer(kIb1, 4); });
  CHECK(!walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::IbTooDeep && report.level == StreamLevel::Ib2);
  // A draw-state group calling an IB.
  memory.buffers[kGroup] = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer(kIb2, 4); });
  memory.buffers[kIb1] = {pkt7(op::kCpSetDrawState, 3), 4u | (3u << 24), static_cast<uint32_t>(kGroup), static_cast<uint32_t>(kGroup >> 32)};
  CHECK(!walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::IbTooDeep && report.level == StreamLevel::DrawState);
  // CP_SET_DRAW_STATE with a payload that is not whole entries.
  memory.buffers[kIb1] = {pkt7(op::kCpSetDrawState, 2), 0, 0};
  ring = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer(kIb1, 3); });
  CHECK(!walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::ShortPayload);
  // A chain: last packet of IB1, followed; a chain loop runs out of buffers; a chain before the end; a chain in the ring.
  memory.buffers[kChained] = build(arena, Generation::A6xx, [](StreamWriter& w) { w.nop(3); });
  memory.buffers[kIb1] = build(arena, Generation::A6xx, [](StreamWriter& w) {
    w.nop(0);
    w.indirect_buffer_chain(kChained, 4);
  });
  ring = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer(kIb1, 5); });
  recorder.lines.clear();
  CHECK(walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.packets == 4 && has(recorder.lines, "IB1 0x100004000: CP_NOP (0x10) count 3"));
  memory.buffers[kChained] = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer_chain(kChained, 4); });
  CHECK(!walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::TooManyBuffers && report.buffers == 4096);
  memory.buffers[kIb1] = build(arena, Generation::A6xx, [](StreamWriter& w) {
    w.indirect_buffer_chain(kChained, 4);
    w.nop(0);
  });
  CHECK(!walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::ChainNotLast && report.address == kIb1);
  ring = build(arena, Generation::A6xx, [](StreamWriter& w) { w.indirect_buffer_chain(kChained, 4); });
  CHECK(!walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::ChainNotAllowed);
  // IB size and address rules, unreadable memory, short payloads, bad headers, a packet past the end.
  std::vector<uint32_t> bad = {pkt7(op::kCpIndirectBuffer, 3), 0x1002, 0, 4};
  CHECK(!walker.walk(view(bad), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::IbMisaligned);
  bad = {pkt7(op::kCpIndirectBuffer, 3), 0x1000, 0, 0};
  CHECK(!walker.walk(view(bad), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::IbBadSize);
  bad = {pkt7(op::kCpIndirectBuffer, 3), 0x1000, 0, 0xFFF00004};   // only bits 19:0 are the size: 4
  CHECK(!walker.walk(view(bad), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::IbUnreadable && report.address == 0x1000);
  bad = {pkt7(op::kCpIndirectBuffer, 2), 0x1000, 0};
  CHECK(!walker.walk(view(bad), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::ShortPayload);
  bad = {pkt7(op::kCpNop, 2), 0};
  CHECK(!walker.walk(view(bad), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::PacketPastEnd && report.address == 0x8000);
  bad = {pkt7(op::kCpNop, 0), 0x70000000};
  CHECK(!walker.walk(view(bad), 0x8000, StreamLevel::Ring, &report) && report.error == WalkError::BadHeader && report.header == HeaderError::BadParity &&
        report.address == 0x8004);
}

void test_old_generation(DmaArena& arena) {
  FakeMemory memory;
  memory.buffers[0x20000] = build(arena, Generation::A3xx, [](StreamWriter& w) {
    w.write_register(0x2100, 1);
    w.indirect_buffer(0x30000, 2);
  });
  memory.buffers[0x30000] = {kPkt2, kPkt2};
  const std::vector<uint32_t> ring = build(arena, Generation::A3xx, [](StreamWriter& w) {
    w.indirect_buffer(0x20000, 5);
    w.filler();
    w.event_write(event::kCacheFlushTs, true, 0x4000, 3);
  });
  Recorder recorder(Generation::A3xx);
  StreamWalker walker(arena, Generation::A3xx, &memory, recorder);
  WalkReport report;
  CHECK(walker.walk(view(ring), 0x10000, StreamLevel::Ring, &report) && report.packets == 7 && report.buffers == 2);
  CHECK(recorder.lines.size() == 7 && recorder.lines[0] == "RB 0x10000: CP_INDIRECT_BUFFER_PFD (0x37) count 2" && recorder.lines[3] == "IB2 0x30000: FILLER");
  // A type-4 header on A3xx is a generation mistake.
  const std::vector<uint32_t> wrong = {pkt4(0x885, 1), 0};
  CHECK(!walker.walk(view(wrong), 0x10000, StreamLevel::Ring, &report) && report.header == HeaderError::WrongGeneration);
}

void test_ring_wrap(DmaArena& arena) {
  // An 8-dword ring holding a 5-dword packet that wraps: RPTR 5, WPTR 2.
  std::vector<uint32_t> ring(8, 0xdeadbeef);
  const uint32_t packet[5] = {pkt7(op::kCpEventWrite, 4), 0x80000004, 0x1000, 0, 7};
  for (uint32_t i = 0; i < 5; ++i) ring[(5 + i) % 8] = packet[i];
  Recorder recorder(Generation::A6xx);
  StreamWalker walker(arena, Generation::A6xx, nullptr, recorder);
  WalkReport report;
  CHECK(walker.walk_ring(view(ring), 0x40000, 5, 2, &report) && report.packets == 1 && recorder.lines[0] == "RB 0x40014: CP_EVENT_WRITE (0x46) count 4");
  // A second packet after the wrap gets the wrapped address.
  ring[2] = pkt7(op::kCpNop, 0);
  recorder.lines.clear();
  CHECK(walker.walk_ring(view(ring), 0x40000, 5, 3, &report) && recorder.lines.size() == 2 && recorder.lines[1] == "RB 0x40008: CP_NOP (0x10) count 0");
  CHECK(walker.walk_ring(view(ring), 0x40000, 4, 4, &report) && report.packets == 0);   // empty
  CHECK(!walker.walk_ring(view(ring), 0x40000, 8, 0, &report) && report.error == WalkError::BadRing);
  CHECK(!walker.walk_ring(view(ring), 0x40000, 0, 9, &report) && report.error == WalkError::BadRing);
}

// Every truncated prefix and every single-bit flip of a valid three-level stream: never a crash (ASan watches), and the outcome is always one the
// rules allow.
void test_truncation_and_flips(DmaArena& arena) {
  FakeMemory memory;
  memory.buffers[kIb2] = build(arena, Generation::A7xx, [](StreamWriter& w) { w.write_register(0x100, 1); });
  memory.buffers[kGroup] = build(arena, Generation::A7xx, [](StreamWriter& w) { w.nop(1); });
  memory.buffers[kChained] = build(arena, Generation::A7xx, [](StreamWriter& w) { w.indirect_buffer(kIb2, 2); });
  memory.buffers[kIb1] = build(arena, Generation::A7xx, [](StreamWriter& w) {
    w.indirect_buffer(kIb2, 2);
    w.packet(op::kCpSetDrawState, {2u, static_cast<uint32_t>(kGroup), static_cast<uint32_t>(kGroup >> 32)});
    w.indirect_buffer_chain(kChained, 4);
  });
  const std::vector<uint32_t> ring = build(arena, Generation::A7xx, [](StreamWriter& w) {
    w.thread_control(kThreadSync | kThreadBr);
    w.indirect_buffer(kIb1, 12);
    w.wait_timestamp(0x1000, 3);
    w.event_write7(event::kCacheClean, kEvent7WriteEnabled | kEvent7Irq, 0x1004, ArrayView<const uint32_t>());
  });
  Recorder recorder(Generation::A7xx);
  StreamWalker walker(arena, Generation::A7xx, &memory, recorder);
  WalkReport report;
  CHECK(walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report));
  const uint32_t full_packets = report.packets;
  CHECK(full_packets == 11);
  // Packet boundaries of the ring.
  std::vector<bool> boundary(ring.size() + 1, false);
  for (uint64_t i = 0; i < ring.size(); i += decode_header(Generation::A7xx, ring[i]).total_dwords()) boundary[i] = true;
  boundary[ring.size()] = true;
  for (uint64_t length = 0; length <= ring.size(); ++length) {
    std::vector<uint32_t> prefix(ring.begin(), ring.begin() + length);
    const bool ok = walker.walk(view(prefix), 0x8000, StreamLevel::Ring, &report);
    CHECK(ok == boundary[length]);
    if (!ok) CHECK(report.error == WalkError::PacketPastEnd);
  }
  // Bit flips of the ring and of the IB1.
  uint32_t ok_count = 0, error_count = 0;
  for (uint64_t word = 0; word < ring.size(); ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped = ring;
      flipped[word] ^= 1u << bit;
      if (walker.walk(view(flipped), 0x8000, StreamLevel::Ring, &report)) ++ok_count;
      else ++error_count;
    }
  }
  const std::vector<uint32_t> ib1 = memory.buffers[kIb1];
  for (uint64_t word = 0; word < ib1.size(); ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      memory.buffers[kIb1] = ib1;
      memory.buffers[kIb1][word] ^= 1u << bit;
      if (walker.walk(view(ring), 0x8000, StreamLevel::Ring, &report)) ++ok_count;
      else ++error_count;
    }
  }
  memory.buffers[kIb1] = ib1;
  // Every header flip of bits 27:0 breaks the header; payload flips (addresses, counts) may still be legal. Both kinds must have happened.
  CHECK(ok_count > 0 && error_count > 0);
}

void test_out_of_memory(DmaArena& arena) {
  FakeMemory memory;
  memory.buffers[kIb2] = {pkt7(op::kCpNop, 0)};
  memory.buffers[kIb1] = {pkt7(op::kCpIndirectBuffer, 3), static_cast<uint32_t>(kIb2), static_cast<uint32_t>(kIb2 >> 32), 1};
  std::vector<uint32_t> ring(8, 0);
  ring[6] = pkt7(op::kCpIndirectBuffer, 3);
  ring[7] = static_cast<uint32_t>(kIb1);
  ring[0] = static_cast<uint32_t>(kIb1 >> 32);
  ring[1] = 4;
  Recorder recorder(Generation::A6xx);
  StreamWalker walker(arena, Generation::A6xx, &memory, recorder);
  const uint64_t heap = arena.live_heap_allocations();
  bool succeeded = false;
  for (uint32_t n = 0; n < 16 && !succeeded; ++n) {
    arena.fail_after(n);
    WalkReport report;
    succeeded = walker.walk_ring(view(ring), 0x8000, 6, 2, &report);
    arena.fail_after(UINT32_MAX);
    if (!succeeded) CHECK(report.error == WalkError::OutOfMemory);
    CHECK(arena.live_heap_allocations() == heap);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_levels(arena);
  test_rule_breaks(arena);
  test_old_generation(arena);
  test_ring_wrap(arena);
  test_truncation_and_flips(arena);
  test_out_of_memory(arena);
  CHECK(arena.live_heap_allocations() == heap);
  if (g_failed) {
    printf("AdrenoCsWalkerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsWalkerTest: all passed\n");
  return 0;
}
