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

// Host test of the Tegra IVC queue endpoint (NvTegraIvc; docs/Hardware/Nvidia/Tegra.Display234.md 5.8): the queue shapes, the three-way handshake
// between two endpoints on one pair of queues, messages across the ring's wrap, a full ring, messages too large for a frame or for the reader's
// buffer, and corrupt shared state (counters running ahead, a length beyond the frame, a peer state that is not one of the three, every single-bit
// flip of the header words) that must be refused without reading or writing outside the queues.
//
// Run: tests/run_host_tests.sh NvTegraIvcTest
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIvc.hpp"

using namespace hardware::nv_tegra;
using drivertest::DmaArena;
using Result = NvTegraIvc::Result;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t get32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}
void set32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

// Two endpoints on one pair of queues: A writes q0 and reads q1, B the reverse.
struct Pair {
  explicit Pair(DmaArena& arena, uint32_t frame = 128, uint32_t frames = 4) : arena_(arena), frame_(frame), frames_(frames) {
    bytes = ivc::queue_bytes(frame, frames);
    q0 = static_cast<uint8_t*>(arena.allocate_dma(bytes, 64));
    q1 = static_cast<uint8_t*>(arena.allocate_dma(bytes, 64));
    std::memset(q0, 0, bytes);
    std::memset(q1, 0, bytes);
    ok = a.initialize(ByteView(q1, bytes), ByteView(q0, bytes), frame, frames) && b.initialize(ByteView(q0, bytes), ByteView(q1, bytes), frame, frames);
  }
  ~Pair() {
    arena_.deallocate(q0);
    arena_.deallocate(q1);
  }
  // Runs the handshake to the end (each side answers what it sees), as the doorbells would.
  bool connect() {
    a.reset();
    for (int i = 0; i < 8 && !(a.established() && b.established()); ++i) {
      (void)b.notified();
      (void)a.notified();
    }
    return a.established() && b.established();
  }
  DmaArena& arena_;
  uint32_t frame_, frames_;
  uint64_t bytes = 0;
  uint8_t* q0 = nullptr;
  uint8_t* q1 = nullptr;
  NvTegraIvc a, b;
  bool ok = false;
};

ConstByteView text(const char* s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s), std::strlen(s)); }

void test_shapes() {
  CHECK(ivc::queue_bytes(64, 1) == 128 + 64);
  CHECK(ivc::queue_bytes(2048, 4) == 128 + 8192);
  CHECK(ivc::queue_bytes(4096, 1) == 128 + 4096);
  CHECK(ivc::queue_bytes(0, 4) == 0);      // no frame
  CHECK(ivc::queue_bytes(100, 4) == 0);    // not a multiple of 64
  CHECK(ivc::queue_bytes(64, 0) == 0);     // no frames
  DmaArena arena;
  uint8_t* q = static_cast<uint8_t*>(arena.allocate_dma(8192, 64));
  NvTegraIvc ivc;
  CHECK(!ivc.initialize(ByteView(q, 192), ByteView(q + 192, 192), 64, 2));    // too small for two frames
  CHECK(!ivc.initialize(ByteView(q + 4, 192), ByteView(q + 256, 192), 64, 1));   // not 64-byte aligned
  CHECK(!ivc.initialize(ByteView(q, 192), ByteView(q + 64, 192), 64, 1));     // overlapping
  CHECK(!ivc.initialize(ByteView(q, 192), ByteView(q + 256, 192), 100, 1));   // bad frame
  CHECK(ivc.initialize(ByteView(q, 192), ByteView(q + 256, 192), 64, 1) && ivc.initialized() && ivc.max_message_bytes() == 60);
  // Zeroed queues read as established (state 0, as in the protocol); after reset() nothing goes until the handshake is done.
  uint32_t length = 0;
  uint8_t out[64];
  ivc.reset();
  CHECK(!ivc.established());
  CHECK(ivc.write(text("x")) == Result::NotEstablished);
  CHECK(ivc.read(ByteView(out), &length) == Result::NotEstablished);
  ivc.clear();
  CHECK(!ivc.initialized() && ivc.write(text("x")) == Result::NotEstablished);
  arena.deallocate(q);
}

void test_handshake() {
  DmaArena arena;
  Pair p(arena);
  CHECK(p.ok);
  // Fresh zeroed queues read as "established" on both sides, but the endpoint does not trust that: reset() starts the handshake.
  p.a.reset();
  CHECK(!p.a.established() && get32(p.q0 + ivc::kTxStateOffset) == ivc::kSync);
  CHECK(p.b.notified() && get32(p.q1 + ivc::kTxStateOffset) == ivc::kAck && !p.b.established());
  CHECK(p.a.notified() && p.a.established());
  CHECK(p.b.notified() && p.b.established());
  CHECK(!p.a.notified() && !p.b.notified());   // nothing more to do
  // A reset in the middle of traffic: the counters start again from zero on both sides.
  CHECK(p.a.write(text("one")) == Result::Ok);
  CHECK(get32(p.q0 + ivc::kTxCountOffset) == 1);
  CHECK(p.connect());
  CHECK(get32(p.q0 + ivc::kTxCountOffset) == 0 && get32(p.q0 + ivc::kRxCountOffset) == 0);
  CHECK(!p.b.can_read());
  // Both reset at once: both SYNC, each sees the other's SYNC and answers ACK, then both EST.
  p.a.reset();
  p.b.reset();
  for (int i = 0; i < 6; ++i) {
    (void)p.a.notified();
    (void)p.b.notified();
  }
  CHECK(p.a.established() && p.b.established());
}

void test_traffic() {
  DmaArena arena;
  Pair p(arena, 128, 4);
  CHECK(p.connect());
  uint8_t out[256];
  uint32_t length = 0;
  // Across the wrap several times: frames 0..3 and around again, each read back intact.
  for (uint32_t i = 0; i < 19; ++i) {
    uint8_t message[124];
    for (uint32_t k = 0; k < sizeof(message); ++k) message[k] = static_cast<uint8_t>(i * 7 + k);
    const uint32_t size = 1 + (i * 13) % 124;
    CHECK(p.a.write(ConstByteView(message, size)) == Result::Ok);
    CHECK(p.b.can_read());
    CHECK(p.b.read(ByteView(out), &length) == Result::Ok && length == size && std::memcmp(out, message, size) == 0);
    CHECK(!p.b.can_read() && p.b.read(ByteView(out), &length) == Result::WouldBlock);
  }
  // A full ring: four in flight, the fifth waits.
  for (uint32_t i = 0; i < 4; ++i) CHECK(p.b.write(text("pong")) == Result::Ok);
  CHECK(p.b.write(text("pong")) == Result::WouldBlock);
  CHECK(p.a.read(ByteView(out), &length) == Result::Ok && length == 4);
  CHECK(p.b.write(text("pong")) == Result::Ok);
  // Too large for a frame; an empty message is fine.
  uint8_t big[125] = {};
  CHECK(p.a.write(ConstByteView(big, 125)) == Result::TooLarge);
  CHECK(p.a.write(ConstByteView(big, 124)) == Result::Ok);
  CHECK(p.a.write(ConstByteView()) == Result::Ok);
  // A reader buffer smaller than the message: TooLarge, and the message stays for a bigger buffer.
  uint8_t small[8];
  CHECK(p.b.read(ByteView(small), &length) == Result::TooLarge);
  CHECK(p.b.read(ByteView(out), &length) == Result::Ok && length == 124);
  CHECK(p.b.read(ByteView(out), &length) == Result::Ok && length == 0);
}

void test_corrupt() {
  DmaArena arena;
  uint8_t out[256];
  uint32_t length = 0;
  {
    // The writer's count runs more than a ring ahead of the reader's: corrupt, nothing read.
    Pair p(arena);
    CHECK(p.connect());
    set32(p.q0 + ivc::kTxCountOffset, 9);
    CHECK(p.b.read(ByteView(out), &length) == Result::Corrupt);
    CHECK(p.b.can_read() == false);
  }
  {
    // The reader's count is ahead of the writer's (it wrapped the other way): corrupt for the writer.
    Pair p(arena);
    CHECK(p.connect());
    set32(p.q0 + ivc::kRxCountOffset, 3);
    CHECK(p.a.write(text("x")) == Result::Corrupt);
  }
  {
    // A length beyond the frame.
    Pair p(arena);
    CHECK(p.connect());
    CHECK(p.a.write(text("abc")) == Result::Ok);
    set32(p.q0 + ivc::kHeaderBytes, 125);
    CHECK(p.b.read(ByteView(out), &length) == Result::Corrupt);
    set32(p.q0 + ivc::kHeaderBytes, 0xFFFFFFFF);
    CHECK(p.b.read(ByteView(out), &length) == Result::Corrupt);
  }
  {
    // A peer state that is none of the three: the endpoint does not count itself established.
    Pair p(arena);
    CHECK(p.connect());
    set32(p.q1 + ivc::kTxStateOffset, 7);
    (void)p.a.notified();
    CHECK(p.a.write(text("x")) != Result::Ok || p.a.established());
  }
  // Every single-bit flip of the three header words of the queue A reads, after a message: each is read, refused or waited on; never out of bounds
  // (the sanitizers watch the queues' red zones).
  for (uint32_t word : {ivc::kTxCountOffset, ivc::kTxStateOffset, ivc::kRxCountOffset}) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      Pair p(arena);
      CHECK(p.connect());
      CHECK(p.b.write(text("hello")) == Result::Ok);
      set32(p.q1 + word, get32(p.q1 + word) ^ (1u << bit));
      (void)p.a.notified();
      for (int i = 0; i < 6; ++i) {
        const Result r = p.a.read(ByteView(out), &length);
        CHECK(r != Result::Ok || length <= p.a.max_message_bytes());
        if (r != Result::Ok) break;
      }
      (void)p.a.write(text("reply"));
    }
  }
  // Every bit flip of the frame's length word.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    Pair p(arena);
    CHECK(p.connect());
    CHECK(p.b.write(text("hello")) == Result::Ok);
    set32(p.q1 + ivc::kHeaderBytes, 5u ^ (1u << bit));
    const Result r = p.a.read(ByteView(out), &length);
    CHECK(r == Result::Ok ? length == (5u ^ (1u << bit)) && length <= 124 : r == Result::Corrupt);
  }
}

}  // namespace

int main() {
  test_shapes();
  test_handshake();
  test_traffic();
  test_corrupt();
  if (g_failed) {
    printf("NvTegraIvcTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraIvcTest: all passed\n");
  return 0;
}
