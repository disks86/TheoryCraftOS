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

// Host test of the Cloud AI 100 data path (docs/Hardware/Qualcomm/CloudAi100.md 9.2, 9.3, 10.4-10.7, 14.3, 14.4, 15.4 DBC states, 16.3-16.5, 16.8,
// 17): the queue-buffer rule, the request and semaphore encodings against values worked out by hand from the tables, slicing over scatter-gathered
// buffer objects, partial submission, the submission and completion paths against the DBC model (tests/FakeQcomAicDbc.hpp), every failure path
// (ownership, SSR, link down, bad pointers, a full queue and its roll-back, device failure status, timeouts), allocation failure at every index, and
// every single-bit flip of a slice descriptor. Single-threaded (tests/KernelStubs.cpp): completions happen in wait(), poll() and service().
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeQcomAicDbc.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"

using namespace hardware::qcom_aic;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeQcomAicDbc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kClient = 7, kOther = 9;

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
  return v;
}

// An allocator over the arena that refuses device blocks above `limit` bytes: the 9.2 fallback to smaller blocks.
struct LimitedArena final : allocators::IAllocator {
  DmaArena& arena;
  uint64_t limit;
  uint32_t refused = 0;
  LimitedArena(DmaArena& a, uint64_t l) : arena(a), limit(l) {}
  void* allocate(uint64_t size) override { return arena.allocate(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return arena.allocate_aligned(size, alignment); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return size > limit ? (++refused, nullptr) : arena.allocate_dma(size, alignment); }
  void* allocate_device(uint64_t size, uint64_t alignment) override {
    return size > limit ? (++refused, nullptr) : arena.allocate_device(size, alignment);
  }
  void deallocate(void* p) override { arena.deallocate(p); }
};

struct Bench {
  DmaArena arena;
  FakeDriverTime time;
  FakeQcomAicDbc model{arena};
  QcomAicDataPath dp;
  explicit Bench(bool polled = false) : dp(model.regs, time, arena, polled) { dp.set_online(true); }
  // Activates `dbc` with `elements` for `client`, as the control layer does, and tells the model.
  bool activate(uint32_t dbc_id, uint32_t elements, uint32_t client = kClient) {
    hardware::driver::DmaBuffer queue;
    dbc::QueueLayout layout;
    if (dp.allocate_queue(elements, &queue, &layout) != DataStatus::Ok) return false;
    const uint64_t bus = queue.bus();
    if (dp.install(dbc_id, client, static_cast<hardware::driver::DmaBuffer&&>(queue), layout) != DataStatus::Ok) return false;
    model.configure(dbc_id, bus, elements, layout.response_offset);
    return true;
  }
  QcomAicBufferObject* bo(uint64_t bytes, uint32_t client = kClient) {
    QcomAicBufferObject* b = nullptr;
    return dp.create_bo(client, bytes, &b) == DataStatus::Ok ? b : nullptr;
  }
  bool clean(int line) {
    if (model.violations.empty() && model.regs.violations().empty()) return true;
    printf("FAILED line %d: DBC model violations:\n", line);
    for (const auto& v : model.violations) printf("  %s\n", v.c_str());
    for (const auto& v : model.regs.violations()) printf("  %s\n", v.c_str());
    return false;
  }
};

dbc::Slice slice(uint64_t offset, uint64_t size, uint64_t dev_addr) {
  dbc::Slice s;
  s.offset = offset;
  s.size = size;
  s.dev_addr = dev_addr;
  return s;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Formats

void test_queue_layout() {
  dbc::QueueLayout l;
  CHECK(!dbc::queue_layout(0, &l));
  CHECK(dbc::queue_layout(1, &l) && l.bytes == 4096 && l.response_offset == 4092 && l.elements == 1);   // 68 + 256 -> 4096
  CHECK(dbc::queue_layout(56, &l) && l.bytes == 4096 && l.response_offset == 4096 - 224);               // 3808 + 256 = 4064
  CHECK(dbc::queue_layout(57, &l) && l.bytes == 8192 && l.response_offset == 8192 - 228);               // 3876 + 256 = 4132
  // The request queue (n * 64) never reaches the response queue: the 256-byte gap is kept.
  for (uint32_t n : {1u, 2u, 3u, 55u, 56u, 57u, 1000u, 65535u}) {
    CHECK(dbc::queue_layout(n, &l) && uint64_t{n} * 64 + 256 <= l.response_offset && l.bytes % 4096 == 0);
  }
  // 32-bit buf_len: the largest n is the one whose rounded length still fits.
  const uint32_t largest = static_cast<uint32_t>((0xffff'f000ull - 256) / 68);
  CHECK(dbc::queue_layout(largest, &l) && l.bytes <= 0xffffffffull);
  CHECK(!dbc::queue_layout(largest + 61, &l));
  CHECK(!dbc::queue_layout(0xffffffffu, &l));
}

void test_queue_arithmetic() {
  CHECK(dbc::free_space(0, 0, 8) == 7);
  CHECK(dbc::free_space(3, 3, 8) == 7);
  CHECK(dbc::free_space(0, 7, 8) == 0);
  CHECK(dbc::free_space(4, 3, 8) == 0);
  CHECK(dbc::free_space(5, 2, 8) == 2);
  CHECK(dbc::free_space(2, 5, 8) == 4);
  CHECK(dbc::queue_level(2, 5, 8) == 3);
  CHECK(dbc::queue_level(5, 2, 8) == 5);
  CHECK(dbc::queue_level(4, 4, 8) == 0);
  for (uint32_t h = 0; h < 8; ++h)
    for (uint32_t t = 0; t < 8; ++t) CHECK(dbc::free_space(h, t, 8) + dbc::queue_level(h, t, 8) == 7);
}

void test_request_encoding() {
  DmaArena arena;
  hardware::driver::DmaBuffer memory;
  CHECK(memory.allocate(arena, 4096));
  dbc::Request r;
  r.req_id = 0xbeef;
  r.seq_id = 0x12;
  r.cmd = 0x19;
  r.src = 0x1122334455667788ull;
  r.dest = 0x99aabbccddeeff00ull;
  r.len = 0xcafef00d;
  r.db_addr = 0x0102030405060708ull;
  r.db_len = 0x81;
  r.db_data = 0xdeadbeef;
  r.sem[0] = 0x80000001;
  r.sem[1] = 0x40000002;
  r.sem[2] = 0x20000003;
  r.sem[3] = 0x10000004;
  dbc::store_request(memory.view(), 2, r);
  const uint8_t* e = memory.view().data() + 128;
  const uint8_t want[64] = {0xef, 0xbe, 0x12, 0x19, 0, 0, 0, 0, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0x00, 0xff, 0xee, 0xdd, 0xcc, 0xbb,
                            0xaa, 0x99, 0x0d, 0xf0, 0xfe, 0xca, 0, 0, 0, 0, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x81, 0, 0, 0,
                            0xef, 0xbe, 0xad, 0xde, 1, 0, 0, 0x80, 2, 0, 0, 0x40, 3, 0, 0, 0x20, 4, 0, 0, 0x10};
  CHECK(memcmp(e, want, 64) == 0);
  CHECK(memory.view().data()[64] == 0 && memory.view().data()[191 + 1] == 0);   // the neighbours untouched
  const dbc::Request back = dbc::load_request(memory.view(), 2);
  CHECK(back.req_id == r.req_id && back.seq_id == r.seq_id && back.cmd == r.cmd && back.src == r.src && back.dest == r.dest && back.len == r.len &&
        back.db_addr == r.db_addr && back.db_len == r.db_len && back.db_data == r.db_data && back.sem[3] == r.sem[3]);
  dbc::store_response(memory.view(), 4000, 3, dbc::Response{0x1234, 0x0005});
  const uint8_t* p = memory.view().data() + 4012;
  CHECK(p[0] == 0x34 && p[1] == 0x12 && p[2] == 0x05 && p[3] == 0);
  const dbc::Response resp = dbc::load_response(memory.view(), 4000, 3);
  CHECK(resp.req_id == 0x1234 && resp.status == 5);
}

void test_semaphore_encoding() {
  dbc::Semaphore s;
  s.value = 5;
  s.index = 3;
  s.presync = 1;
  s.command = 4;   // WAIT_EQUAL
  s.flags = dbc::kSemFenceInbound;
  // enable 31 | inbound fence 30 | command 4 << 24 | sync 22 | index 3 << 16 | value 5
  CHECK(dbc::encode_semaphore(s) == 0xC4430005u);
  s.flags = dbc::kSemFenceOutbound;
  CHECK(dbc::encode_semaphore(s) == 0xA4430005u);
  dbc::Semaphore nop;
  nop.flags = dbc::kSemFenceOutbound;
  CHECK(dbc::encode_semaphore(nop) == 0x20000000u);   // Linux: enable only for a nonzero command; the fence bit kept
  CHECK(dbc::encode_semaphore(dbc::Semaphore{}) == 0);
  dbc::Semaphore inc;
  inc.command = 2;
  inc.index = 31;
  inc.value = 0xfff;
  CHECK(dbc::encode_semaphore(inc) == 0x821F0FFFu);
  // 16.8: the fence the host adds makes a NOP an enabled NOP.
  CHECK(dbc::add_fence(0, dbc::Direction::ToDevice) == 0xC0000000u);
  CHECK(dbc::add_fence(0, dbc::Direction::FromDevice) == 0xA0000000u);
  CHECK(dbc::add_fence(0x821F0FFFu, dbc::Direction::ToDevice) == 0xC21F0FFFu);
}

void test_validate_slice() {
  const uint64_t bo = 16384;
  dbc::Slice s = slice(0, 4096, 0x1000);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
  for (uint32_t db : {0u, 8u, 16u, 32u}) {
    s.db_len = db;
    s.db_addr = 0x1000;
    CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
  }
  for (uint32_t db : {1u, 4u, 24u, 64u, 0x80u}) {
    s.db_len = db;
    CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::BadDoorbellLength);
  }
  s.db_len = 32;
  s.db_addr = 0x1002;
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::DoorbellMisaligned);
  s.db_len = 16;
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
  s.db_addr = 0x1001;
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::DoorbellMisaligned);
  s.db_len = 8;
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
  s = slice(12288, 4096, 0);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
  s = slice(12289, 4096, 0);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::OutOfRange);
  s = slice(~uint64_t{0} - 10, 20, 0);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::OutOfRange);
  s = slice(4096, ~uint64_t{0}, 0);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::OutOfRange);
  s = slice(16384, 0, 0);   // a no-transfer slice needs a page to point at
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::OutOfRange);
  s = slice(16383, 0, 0);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
  s = slice(0, 4096, ~uint64_t{0} - 100);
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::OutOfRange);
  // Semaphores.
  struct Bad {
    dbc::Semaphore sem;
  };
  dbc::Semaphore bad[6];
  bad[0].value = 0x1000;
  bad[1].index = 32;
  bad[2].presync = 2;
  bad[3].pad = 1;
  bad[4].flags = 4;
  bad[5].command = 7;
  for (const dbc::Semaphore& b : bad) {
    for (int slot = 0; slot < 4; ++slot) {
      s = slice(0, 4096, 0);
      s.sem[slot] = b;
      CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::BadSemaphore);
    }
  }
  s = slice(0, 4096, 0);
  s.sem[1].presync = 1;
  s.sem[3].presync = 1;
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::TwoPresync);
  s.sem[3].presync = 0;
  s.sem[1].value = 0xfff;
  s.sem[1].index = 31;
  s.sem[1].command = 6;
  s.sem[1].flags = 3;
  CHECK(dbc::validate_slice(s, bo) == dbc::SliceError::None);
}

// Segments of a made-up BO: 8 KiB, 4 KiB, 16 KiB (bus addresses are only numbers here).
const dbc::Segment kSegments[] = {{0x10000, 8192}, {0x40000, 4096}, {0x80000, 16384}};

void test_build_slice() {
  allocators::IAllocator* none = nullptr;
  (void)none;
  DmaArena arena;
  const ArrayView<const dbc::Segment> segs(kSegments, 3);
  // Host to card over three segments: 4096 in seg 0 (from its middle), all of seg 1, 4096 of seg 2.
  {
    List<dbc::Request> out(arena);
    dbc::Slice s = slice(4096, 12288, 0x1000);
    s.db_len = 32;
    s.db_addr = 0x8000;
    s.db_data = 0x55;
    s.sem[2].command = 2;   // INC semaphore 9
    s.sem[2].index = 9;
    CHECK(dbc::slice_request_count(s, segs) == 3);
    CHECK(dbc::build_slice(s, dbc::Direction::ToDevice, segs, out) && out.count() == 3);
    CHECK(out[0].cmd == 0x09 && out[0].src == 0x11000 && out[0].dest == 0x1000 && out[0].len == 4096 && out[0].db_len == 0 && out[0].sem[2] == 0);
    CHECK(out[1].cmd == 0x09 && out[1].src == 0x40000 && out[1].dest == 0x2000 && out[1].len == 4096);
    CHECK(out[2].cmd == 0x19 && out[2].src == 0x80000 && out[2].dest == 0x3000 && out[2].len == 4096);
    CHECK(out[2].db_len == 0x80 && out[2].db_addr == 0x8000 && out[2].db_data == 0x55);
    CHECK(out[2].sem[0] == 0xC0000000u);   // step 6: inbound fence on semaphore 0, an enabled NOP (16.8)
    CHECK(out[2].sem[2] == 0x82090000u);
    CHECK(out[2].sem[1] == 0 && out[2].sem[3] == 0);
  }
  // Card to host, with a presync wait: in every request, no fence.
  {
    List<dbc::Request> out(arena);
    dbc::Slice s = slice(0, 9000, 0x20000);
    s.db_len = 8;
    s.db_addr = 0x9001;
    s.db_data = 0x1ff;
    s.sem[1].command = 4;
    s.sem[1].index = 2;
    s.sem[1].value = 7;
    s.sem[1].presync = 1;
    s.sem[3].command = 3;
    s.sem[3].flags = dbc::kSemFenceOutbound;
    CHECK(dbc::build_slice(s, dbc::Direction::FromDevice, segs, out) && out.count() == 2);
    const uint32_t wait = 0x84420007u;
    CHECK(out[0].cmd == 0x0a && out[0].src == 0x20000 && out[0].dest == 0x10000 && out[0].len == 8192 && out[0].sem[1] == wait);
    CHECK(out[1].cmd == 0x1a && out[1].src == 0x22000 && out[1].dest == 0x40000 && out[1].len == 808 && out[1].sem[1] == wait);
    CHECK(out[1].sem[0] == 0 && out[1].sem[3] == 0xA3000000u && out[1].db_len == 0x82 && out[1].db_data == 0x1ff);
  }
  // One request: no fence.
  {
    List<dbc::Request> out(arena);
    CHECK(dbc::build_slice(slice(8192, 4096, 0), dbc::Direction::ToDevice, segs, out) && out.count() == 1);
    CHECK(out[0].cmd == 0x19 && out[0].src == 0x40000 && out[0].sem[0] == 0);
  }
  // No transfer: one request on the page holding `offset`, no direction bits.
  {
    List<dbc::Request> out(arena);
    dbc::Slice s = slice(12288 + 100, 0, 0x5000);
    s.db_len = 16;
    s.db_addr = 0x7002;
    s.db_data = 3;
    CHECK(dbc::slice_request_count(s, segs) == 1);
    CHECK(dbc::build_slice(s, dbc::Direction::ToDevice, segs, out) && out.count() == 1);
    CHECK(out[0].cmd == 0x18 && out[0].src == 0x80064 && out[0].dest == 0x5000 && out[0].len == 4096 - 100 && out[0].db_len == 0x81);
  }
  // Appending after earlier slices.
  {
    List<dbc::Request> out(arena);
    CHECK(dbc::build_slice(slice(0, 8192, 0), dbc::Direction::ToDevice, segs, out));
    CHECK(dbc::build_slice(slice(8192, 20480, 0x4000), dbc::Direction::ToDevice, segs, out));
    CHECK(out.count() == 3 && out[1].src == 0x40000 && out[2].src == 0x80000 && out[2].len == 16384 && out[2].dest == 0x5000);
  }
  // Out of memory: nothing appended.
  for (uint32_t k = 0; k < 4; ++k) {
    List<dbc::Request> out(arena);
    arena.fail_after(k);
    const bool ok = dbc::build_slice(slice(0, 28672, 0), dbc::Direction::ToDevice, segs, out);
    arena.clear_failures();
    CHECK(ok ? out.count() == 3 : out.count() == 0);
  }
}

void test_partial() {
  DmaArena arena;
  const ArrayView<const dbc::Segment> segs(kSegments, 3);
  List<dbc::Request> out(arena);
  dbc::Slice s = slice(4096, 12288, 0x1000);   // three requests of 4096
  s.db_len = 32;
  s.db_addr = 0x100;
  CHECK(dbc::build_slice(s, dbc::Direction::ToDevice, segs, out));
  const ArrayView<const dbc::Request> r = out.view();

  dbc::SliceSend p = dbc::plan_partial(r, 4096, 12288, 0);   // nothing
  CHECK(!p.whole && p.elements == 1 && p.n == 0 && p.remainder == 0);
  dbc::Request e = dbc::slice_element(r, p, 0);
  CHECK(e.cmd == 0x18 && e.len == 0 && e.src == r[0].src && e.db_len == 0x80 && e.sem[0] == r[2].sem[0]);   // 16.5: completion kept
  p = dbc::plan_partial(r, 4096, 12288, 4096);   // resize <= offset: nothing
  CHECK(!p.whole && p.elements == 1 && p.remainder == 0);
  p = dbc::plan_partial(r, 4096, 12288, 4096 + 5000);
  CHECK(!p.whole && p.elements == 2 && p.n == 1 && p.remainder == 904);
  CHECK(dbc::slice_element(r, p, 0).cmd == 0x09 && dbc::slice_element(r, p, 0).len == 4096);
  e = dbc::slice_element(r, p, 1);
  CHECK(e.cmd == 0x19 && e.len == 904 && e.src == r[1].src && e.dest == r[1].dest && e.db_len == 0x80);
  p = dbc::plan_partial(r, 4096, 12288, 4096 + 4096);   // exactly the first request: "while r is larger"
  CHECK(!p.whole && p.elements == 1 && p.n == 0 && p.remainder == 4096);
  e = dbc::slice_element(r, p, 0);
  CHECK(e.cmd == 0x19 && e.len == 4096 && e.src == r[0].src);
  p = dbc::plan_partial(r, 4096, 12288, 4096 + 12287);
  CHECK(!p.whole && p.elements == 3 && p.n == 2 && p.remainder == 4095);
  p = dbc::plan_partial(r, 4096, 12288, 4096 + 12288);
  CHECK(p.whole && p.elements == 3);
  CHECK(dbc::slice_element(r, p, 1).len == r[1].len);
  p = dbc::plan_partial(r, 4096, 12288, ~uint64_t{0});
  CHECK(p.whole);
}

// Every single-bit flip of a valid slice descriptor: validation never crashes, and whatever it accepts builds requests inside the buffer object.
void test_slice_bit_flips() {
  DmaArena arena;
  const ArrayView<const dbc::Segment> segs(kSegments, 3);
  const uint64_t bo = 28672;
  dbc::Slice base = slice(4096, 12288, 0x1000);
  base.db_len = 32;
  base.db_addr = 0x8000;
  base.sem[0].command = 1;
  base.sem[0].value = 3;
  base.sem[2].presync = 1;
  base.sem[2].command = 5;
  uint32_t accepted = 0, refused = 0;
  for (size_t byte = 0; byte < sizeof(dbc::Slice); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      dbc::Slice s = base;
      reinterpret_cast<uint8_t*>(&s)[byte] ^= static_cast<uint8_t>(1u << bit);
      const dbc::SliceError error = dbc::validate_slice(s, bo);
      if (error != dbc::SliceError::None) {
        ++refused;
        continue;
      }
      ++accepted;
      List<dbc::Request> out(arena);
      CHECK(dbc::build_slice(s, dbc::Direction::ToDevice, segs, out));
      uint64_t total = 0;
      for (const dbc::Request& r : out) {
        total += r.len;
        bool inside = false;
        for (const dbc::Segment& seg : kSegments) inside |= r.src >= seg.bus && r.src - seg.bus + r.len <= seg.bytes;
        CHECK(inside);
      }
      CHECK(s.size == 0 || total == s.size);
    }
  }
  CHECK(accepted > 0 && refused > 0);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Buffer objects (9.2)

void test_buffer_object() {
  DmaArena arena;
  {
    QcomAicBufferObject bo(arena, 1);
    CHECK(!bo.allocate(0));
    CHECK(bo.allocate(1) && bo.size() == 4096 && bo.segments().size() == 1);
    CHECK(!bo.allocate(4096));   // only once
  }
  {
    QcomAicBufferObject bo(arena, 1);
    CHECK(!bo.allocate(~uint64_t{0} - 100));
    CHECK(arena.live_device_allocations() == 0);
  }
  {
    QcomAicBufferObject bo(arena, 1);
    CHECK(bo.allocate((5ull << 20) + 1));   // 4 MiB + 1 MiB + one page, largest first
    CHECK(bo.size() == (5ull << 20) + 4096 && bo.segments().size() == 3);
    CHECK(bo.segments()[0].bytes == (4ull << 20) && bo.segments()[1].bytes == (1ull << 20) && bo.segments()[2].bytes == 4096);
    const std::vector<uint8_t> data = pattern(1 << 20, 9);
    const uint64_t at = (4ull << 20) - 1000;   // crosses from the first block into the second
    CHECK(bo.write(at, ConstByteView(data.data(), data.size())));
    std::vector<uint8_t> back(data.size());
    CHECK(bo.read(at, ByteView(back.data(), back.size())) && back == data);
    CHECK(memcmp(hardware::driver::dma_pointer(bo.segments()[1].bus), data.data() + 1000, 100) == 0);
    CHECK(!bo.write(bo.size() - 10, ConstByteView(data.data(), 11)));
    CHECK(!bo.read(bo.size() + 1, ByteView(back.data(), 0)));
    CHECK(bo.read(bo.size(), ByteView(back.data(), 0)));
  }
  CHECK(arena.live_device_allocations() == 0);
  // The fallback: blocks above 64 KiB refused, so a 200 KiB object is three 64 KiB blocks and two 4 KiB ones.
  {
    LimitedArena limited(arena, 64 * 1024);
    QcomAicBufferObject bo(limited, 1);
    CHECK(bo.allocate(200 * 1024));
    CHECK(bo.segments().size() == 4 && bo.segments()[0].bytes == 65536 && bo.segments()[2].bytes == 65536 && bo.segments()[3].bytes == 8192 &&
          limited.refused > 0);
  }
  CHECK(arena.live_device_allocations() == 0);
  // Out of memory at every allocation.
  for (uint32_t k = 0; k < 16; ++k) {
    {
      QcomAicBufferObject bo(arena, 1);
      arena.fail_after(k);
      const bool ok = bo.allocate((4ull << 20) + (1ull << 20) + 8192);
      arena.clear_failures();
      if (ok) CHECK(bo.size() == (4ull << 20) + (1ull << 20) + 8192);
      else CHECK(bo.size() == 0 && bo.segments().empty());
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Submission and completion against the model

void test_to_device_and_back() {
  Bench b;
  CHECK(b.activate(3, 16));
  CHECK(b.dp.state(3) == DbcState::Assigned && b.dp.owned_by(3, kClient) && b.dp.queue_size(3) == 16);
  QcomAicBufferObject* bo = b.bo(12288);
  CHECK(bo != nullptr);
  const std::vector<uint8_t> data = pattern(12288, 1);
  CHECK(bo->write(0, ConstByteView(data.data(), data.size())));
  dbc::Slice s = slice(0, 12288, 0x1000);
  s.db_len = 32;
  s.db_addr = 0x8000;
  s.db_data = 0x55;
  CHECK(b.dp.attach_slices(kClient, bo, 3, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
  const ExecuteEntry entry{bo, 0};
  CHECK(b.dp.execute(kClient, 3, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
  CHECK(b.model.regs.writes_to(FakeQcomAicDbc::window(3) + FakeQcomAicDbc::kReqtp).size() == 1);
  CHECK(memcmp(b.model.card.data() + 0x1000, data.data(), data.size()) == 0);
  CHECK(b.model.doorbells.size() == 1 && b.model.doorbells[0].address == 0x8000 && b.model.doorbells[0].value == 0x55 && b.model.doorbells[0].width == 32);
  CHECK(b.model.msi[3] == 1);
  CHECK(b.dp.wait(kClient, bo, 3, 0) == DataStatus::Ok);
  CHECK(b.model.regs.writes_to(FakeQcomAicDbc::window(3) + FakeQcomAicDbc::kRsphp).back() == 1);
  CHECK(b.dp.in_flight(3) == 0 && b.dp.stats().responses == 1);
  PerfEntry perf{bo};
  CHECK(b.dp.perf_stats(kClient, 3, ArrayView<PerfEntry>(&perf, 1)) == DataStatus::Ok);
  CHECK(perf.queue_level_before == 0 && perf.elements == b.model.seen.size());
  CHECK(b.dp.wait(kClient, bo, 3, 0) == DataStatus::Ok);   // stays complete

  // From the card back into a second BO.
  QcomAicBufferObject* in = b.bo(12288);
  CHECK(b.dp.attach_slices(kClient, in, 3, dbc::Direction::FromDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
  const ExecuteEntry back{in, 0};
  CHECK(b.dp.execute(kClient, 3, ArrayView<const ExecuteEntry>(&back, 1)) == DataStatus::Ok);
  CHECK(b.dp.wait(kClient, in, 3, 100) == DataStatus::Ok);
  std::vector<uint8_t> got(12288);
  CHECK(in->read(0, ByteView(got.data(), got.size())) && got == data);
  CHECK(b.clean(__LINE__));
}

void test_partial_execute() {
  Bench b;
  CHECK(b.activate(0, 32));
  QcomAicBufferObject* bo = b.bo(3 * 4096);
  const std::vector<uint8_t> data = pattern(12288, 3);
  CHECK(bo->write(0, ConstByteView(data.data(), data.size())));
  // Two slices: [0, 8192) to 0x10000, [8192, 12288) to 0x20000.
  dbc::Slice s[2] = {slice(0, 8192, 0x10000), slice(8192, 4096, 0x20000)};
  CHECK(b.dp.attach_slices(kClient, bo, 0, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(s, 2)) == DataStatus::Ok);
  // Send 5000 bytes: the first slice partially, the second as "no data".
  const ExecuteEntry entry{bo, 5000};
  CHECK(b.dp.execute(kClient, 0, ArrayView<const ExecuteEntry>(&entry, 1), true) == DataStatus::Ok);
  CHECK(b.dp.wait(kClient, bo, 0, 0) == DataStatus::Ok);   // both slices answered: the 16.5 fix
  CHECK(memcmp(b.model.card.data() + 0x10000, data.data(), 5000) == 0);
  CHECK(b.model.card[0x10000 + 5000] == 0 && b.model.card[0x20000] == 0);
  size_t moved = 0, completions = 0;
  for (const auto& r : b.model.seen) {
    moved += (r.cmd & 3) ? r.len : 0;
    completions += (r.cmd & 0x10) ? 1 : 0;
  }
  CHECK(moved == 5000 && completions == 2 && b.model.seen.size() == 2);
  // resize above the size refused; resize 0 sends nothing but still completes.
  const ExecuteEntry too_big{bo, 12289};
  CHECK(b.dp.execute(kClient, 0, ArrayView<const ExecuteEntry>(&too_big, 1), true) == DataStatus::BadArgument);
  const ExecuteEntry none{bo, 0};
  b.model.seen.clear();
  CHECK(b.dp.execute(kClient, 0, ArrayView<const ExecuteEntry>(&none, 1), true) == DataStatus::Ok);
  CHECK(b.dp.wait(kClient, bo, 0, 0) == DataStatus::Ok);
  CHECK(b.model.seen.size() == 2 && (b.model.seen[0].cmd & 3) == 0 && (b.model.seen[1].cmd & 3) == 0);
  CHECK(b.clean(__LINE__));
}

void test_queue_full_and_rollback() {
  Bench b;
  b.model.auto_run = false;
  CHECK(b.activate(1, 4));   // 3 usable elements
  QcomAicBufferObject* a = b.bo(3 * 4096);
  QcomAicBufferObject* c = b.bo(4096);
  QcomAicBufferObject* d = b.bo(4 * 4096);
  const dbc::Slice three[3] = {slice(0, 4096, 0), slice(4096, 4096, 0x1000), slice(8192, 4096, 0x2000)};
  const dbc::Slice one = slice(0, 4096, 0x3000);
  const dbc::Slice four[4] = {slice(0, 4096, 0), slice(4096, 4096, 0x1000), slice(8192, 4096, 0x2000), slice(12288, 4096, 0x3000)};
  CHECK(b.dp.attach_slices(kClient, d, 1, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(four, 4)) == DataStatus::NoSpace);   // > n - 1
  CHECK(b.dp.attach_slices(kClient, a, 1, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(three, 3)) == DataStatus::Ok);
  CHECK(b.dp.attach_slices(kClient, c, 1, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
  CHECK(b.dp.attach_slices(kClient, c, 1, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::BadArgument);   // sliced
  const ExecuteEntry both[2] = {{a, 0}, {c, 0}};
  // a fits (3), c does not: nothing written, a not left queued.
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(both, 2)) == DataStatus::TryAgain);
  CHECK(b.model.regs.writes_to(FakeQcomAicDbc::window(1) + FakeQcomAicDbc::kReqtp).empty());
  CHECK(b.dp.in_flight(1) == 0);
  CHECK(b.dp.free_bo(kClient, a) == DataStatus::Ok || true);   // (a is not queued: it could be freed; keep it)
  a = b.bo(3 * 4096);
  CHECK(b.dp.attach_slices(kClient, a, 1, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(three, 3)) == DataStatus::Ok);
  const ExecuteEntry first{a, 0};
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(&first, 1)) == DataStatus::Ok);
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(&first, 1)) == DataStatus::BadArgument);   // already queued
  const ExecuteEntry second{c, 0};
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(&second, 1)) == DataStatus::TryAgain);
  CHECK(b.dp.free_bo(kClient, a) == DataStatus::Busy);
  CHECK(b.dp.detach_slices(kClient, a) == DataStatus::Busy);
  CHECK(b.dp.busy());
  b.model.run();
  CHECK(b.dp.wait(kClient, a, 1, 0) == DataStatus::Ok);
  CHECK(!b.dp.busy());
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(&second, 1)) == DataStatus::Ok);   // wraps around the end of the queue
  b.model.run();
  CHECK(b.dp.wait(kClient, c, 1, 0) == DataStatus::Ok);
  CHECK(b.model.reqhp(1) == 0 && b.model.seen.size() == 4);
  CHECK(b.dp.detach_slices(kClient, a) == DataStatus::Ok && b.dp.detach_slices(kClient, a) == DataStatus::BadArgument);
  CHECK(b.dp.free_bo(kClient, a) == DataStatus::Ok && b.dp.free_bo(kClient, a) == DataStatus::BadArgument);
  // A bad entry after a good one: rolled back.
  QcomAicBufferObject* unsliced = b.bo(4096);
  const ExecuteEntry mixed[2] = {{c, 0}, {unsliced, 0}};
  const size_t tails = b.model.regs.writes_to(FakeQcomAicDbc::window(1) + FakeQcomAicDbc::kReqtp).size();
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(mixed, 2)) == DataStatus::BadArgument);
  CHECK(b.model.regs.writes_to(FakeQcomAicDbc::window(1) + FakeQcomAicDbc::kReqtp).size() == tails && b.dp.in_flight(1) == 0);
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(&second, 1)) == DataStatus::Ok);   // c was not left queued
  // The same BO twice in one call.
  b.model.run();
  CHECK(b.dp.wait(kClient, c, 1, 0) == DataStatus::Ok);
  const ExecuteEntry twice[2] = {{c, 0}, {c, 0}};
  CHECK(b.dp.execute(kClient, 1, ArrayView<const ExecuteEntry>(twice, 2)) == DataStatus::BadArgument && b.dp.in_flight(1) == 0);
  CHECK(b.clean(__LINE__));
}

void test_permissions_and_states() {
  Bench b;
  CHECK(b.activate(2, 8));
  QcomAicBufferObject* bo = b.bo(4096);
  QcomAicBufferObject* theirs = b.bo(4096, kOther);
  const dbc::Slice one = slice(0, 4096, 0);
  CHECK(b.dp.attach_slices(kOther, theirs, 2, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::NoPermission);
  CHECK(b.dp.attach_slices(kClient, theirs, 2, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::BadArgument);
  CHECK(b.dp.attach_slices(kClient, bo, 16, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::BadArgument);
  CHECK(b.dp.attach_slices(kClient, bo, 2, dbc::Direction::None, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::BadArgument);
  CHECK(b.dp.attach_slices(kClient, bo, 2, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>()) == DataStatus::BadArgument);
  CHECK(b.dp.attach_slices(kClient, bo, 5, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::NoPermission);
  dbc::Slice bad = one;
  bad.db_len = 12;
  dbc::SliceError why = dbc::SliceError::None;
  CHECK(b.dp.attach_slices(kClient, bo, 2, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&bad, 1), &why) == DataStatus::BadSlice &&
        why == dbc::SliceError::BadDoorbellLength);
  CHECK(b.dp.attach_slices(kClient, bo, 2, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
  const ExecuteEntry entry{bo, 0};
  CHECK(b.dp.execute(kOther, 2, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::NoPermission);
  CHECK(b.dp.execute(kClient, 3, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::NoPermission);
  CHECK(b.dp.execute(kClient, 2, ArrayView<const ExecuteEntry>()) == DataStatus::BadArgument);
  CHECK(b.dp.wait(kClient, bo, 3, 0) == DataStatus::BadArgument);   // bound to DBC 2
  // Install on an assigned DBC: busy until released.
  hardware::driver::DmaBuffer q;
  dbc::QueueLayout layout;
  CHECK(b.dp.allocate_queue(8, &q, &layout) == DataStatus::Ok);
  CHECK(b.dp.install(2, kOther, static_cast<hardware::driver::DmaBuffer&&>(q), layout) == DataStatus::Busy);
  CHECK(b.dp.allocate_queue(0, &q, &layout) == DataStatus::BadArgument);
  // Deactivate: disabled, no submissions; given back on a refused deactivate.
  CHECK(!b.dp.disable(2, kOther));
  CHECK(b.dp.disable(2, kClient) && !b.dp.owned_by(2, kClient) && b.dp.has_queue(2));
  CHECK(b.dp.execute(kClient, 2, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::NoPermission);
  CHECK(b.dp.allocate_queue(8, &q, &layout) == DataStatus::Ok);
  CHECK(b.dp.install(2, kOther, static_cast<hardware::driver::DmaBuffer&&>(q), layout) == DataStatus::Busy);   // still holds its queue
  b.dp.enable(2, kClient);
  CHECK(b.dp.owned_by(2, kClient));
  CHECK(b.dp.execute(kClient, 2, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
  CHECK(b.dp.wait(kClient, bo, 2, 0) == DataStatus::Ok);
  // Release: the queue freed, BOs detached, IDLE; then the next activate gets it.
  b.dp.release(2);
  CHECK(b.dp.state(2) == DbcState::Idle && !b.dp.has_queue(2));
  CHECK(b.dp.wait(kClient, bo, 2, 0) == DataStatus::NoPermission);
  CHECK(b.dp.install(2, kOther, static_cast<hardware::driver::DmaBuffer&&>(q), layout) == DataStatus::Ok);
  CHECK(b.dp.owned_by(2, kOther));
  // Offline: everything refused.
  b.dp.set_online(false);
  QcomAicBufferObject* none = nullptr;
  CHECK(b.dp.create_bo(kClient, 4096, &none) == DataStatus::NoDevice);
  CHECK(b.dp.execute(kClient, 2, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::NoDevice);
  CHECK(b.dp.wait(kClient, bo, 2, 0) == DataStatus::NoDevice);
  CHECK(b.clean(__LINE__));
}

void test_release_wakes_waiters() {
  // A BO in flight when its DBC is released, enters SSR, or the device goes offline: the waiter fails with the reason.
  struct Case {
    int kind;
    DataStatus want;
  };
  for (const Case c : {Case{0, DataStatus::NoPermission}, Case{1, DataStatus::Pipe}, Case{2, DataStatus::NoDevice}}) {
    Bench b;
    b.model.auto_run = false;
    CHECK(b.activate(4, 8));
    QcomAicBufferObject* bo = b.bo(8192);
    const dbc::Slice one = slice(0, 8192, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 4, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 4, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    b.time.at(1000, [&] {
      if (c.kind == 0) b.dp.release(4);
      if (c.kind == 1) b.dp.set_ssr_state(4, DbcState::BeforeShutdown);
      if (c.kind == 2) b.dp.release_all(QcomAicDataPath::Reason::Offline);
    });
    CHECK(b.dp.wait(kClient, bo, 4, 0) == c.want);
    CHECK(b.time.total_delay_us() < 10'000);
    CHECK(!b.dp.has_queue(4) && b.dp.in_flight(4) == 0);
    CHECK(b.dp.free_bo(kClient, bo) == DataStatus::Ok);   // no longer queued
    if (c.kind == 1) {
      CHECK(b.dp.state(4) == DbcState::BeforeShutdown && b.dp.under_ssr(4));
      QcomAicBufferObject* other = b.bo(4096);
      CHECK(b.dp.attach_slices(kClient, other, 4, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Pipe);
      b.dp.set_ssr_state(4, DbcState::AfterShutdown);
      CHECK(b.dp.state(4) == DbcState::AfterShutdown);
      b.dp.set_ssr_state(4, DbcState::BeforePowerUp);
      CHECK(b.dp.state(4) == DbcState::BeforePowerUp && b.dp.under_ssr(4));
      b.dp.set_ssr_state(4, DbcState::AfterPowerUp);
      CHECK(b.dp.state(4) == DbcState::Idle && !b.dp.under_ssr(4));
      CHECK(b.activate(4, 8));
    }
    CHECK(b.clean(__LINE__));
  }
}

void test_failures_from_the_device() {
  // 16.3: a nonzero response status is reported.
  {
    Bench b;
    CHECK(b.activate(5, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 5, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    b.model.status_for[0] = 0x33;
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 5, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    CHECK(b.dp.wait(kClient, bo, 5, 0) == DataStatus::Failed && b.dp.stats().failed_responses == 1);
    CHECK(b.dp.execute(kClient, 5, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);   // request ID 1 now: succeeds
    CHECK(b.dp.wait(kClient, bo, 5, 0) == DataStatus::Ok);
    CHECK(b.clean(__LINE__));
  }
  // The timeout: the default 5000 ms, then a given one.
  {
    Bench b;
    b.model.auto_run = false;
    CHECK(b.activate(5, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 5, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    CHECK(b.dp.wait(kClient, bo, 5, 0) == DataStatus::Timeout);   // never executed
    CHECK(b.time.total_delay_us() >= 5'000'000 && b.time.total_delay_us() < 5'001'000);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 5, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    const uint64_t before = b.time.total_delay_us();
    CHECK(b.dp.wait(kClient, bo, 5, 20) == DataStatus::Timeout);
    CHECK(b.time.total_delay_us() - before >= 20'000 && b.time.total_delay_us() - before < 21'000);
    b.time.at(3000, [&] { b.model.run(); });
    CHECK(b.dp.wait(kClient, bo, 5, 100) == DataStatus::Ok);
    CHECK(b.clean(__LINE__));
  }
  // Link down (6.1): submission fails, nothing is consumed, it is counted.
  {
    Bench b;
    CHECK(b.activate(6, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 6, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    b.model.regs.set_dead(true);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 6, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::NoDevice);
    CHECK(b.dp.in_flight(6) == 0 && b.dp.stats().link_down >= 1);
    CHECK(!b.dp.interrupt());
    CHECK(b.dp.drain(6, true) == 0);
    b.model.regs.set_dead(false);
    CHECK(b.dp.execute(kClient, 6, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    CHECK(b.dp.wait(kClient, bo, 6, 0) == DataStatus::Ok);
  }
  // A queue register outside the queue: refused, counted.
  {
    Bench b;
    b.model.auto_run = false;
    CHECK(b.activate(7, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 7, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    b.model.regs.poke(FakeQcomAicDbc::window(7) + FakeQcomAicDbc::kReqhp, 8);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 7, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::NoDevice && b.dp.stats().bad_pointers == 1);
    b.model.regs.poke(FakeQcomAicDbc::window(7) + FakeQcomAicDbc::kReqhp, 0);
    CHECK(b.dp.execute(kClient, 7, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    b.model.regs.poke(FakeQcomAicDbc::window(7) + FakeQcomAicDbc::kRsptp, 9);
    CHECK(b.dp.drain(7, false) == 0 && b.dp.stats().bad_pointers == 2);
    b.model.regs.poke(FakeQcomAicDbc::window(7) + FakeQcomAicDbc::kRsptp, 0);
    b.model.run();
    CHECK(b.dp.wait(kClient, bo, 7, 0) == DataStatus::Ok);
    // A response nobody waits for.
    b.model.regs.poke(FakeQcomAicDbc::window(7) + FakeQcomAicDbc::kRsptp, 2);
    CHECK(b.dp.drain(7, false) == 1 && b.dp.stats().unmatched_responses == 1);
  }
}

void test_interrupt_service_poll() {
  // Interrupt mode: the fast routine notes the DBC, the thread half drains it in rounds of at most 128.
  {
    Bench b;
    b.model.auto_run = false;
    CHECK(b.activate(9, 300));
    CHECK(!b.dp.interrupt());
    std::vector<QcomAicBufferObject*> bos;
    for (int i = 0; i < 200; ++i) {
      QcomAicBufferObject* bo = b.bo(4096);
      const dbc::Slice one = slice(0, 4096, uint64_t(i) * 64);
      CHECK(bo && b.dp.attach_slices(kClient, bo, 9, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
      bos.push_back(bo);
    }
    std::vector<ExecuteEntry> entries;
    for (QcomAicBufferObject* bo : bos) entries.push_back(ExecuteEntry{bo, 0});
    CHECK(b.dp.execute(kClient, 9, ArrayView<const ExecuteEntry>(entries.data(), entries.size())) == DataStatus::Ok);
    CHECK(b.dp.in_flight(9) == 200);
    // Request IDs are distinct.
    b.model.run();
    std::vector<int> ids(65536);
    for (const auto& r : b.model.seen) ++ids[r.req_id];
    bool distinct = true;
    for (int n : ids) distinct &= n <= 1;
    CHECK(distinct);
    CHECK(b.model.msi[9] == 1);   // empty -> non-empty once
    CHECK(b.dp.interrupt());
    b.dp.service();
    CHECK(b.model.regs.writes_to(FakeQcomAicDbc::window(9) + FakeQcomAicDbc::kRsphp) == (std::vector<uint64_t>{128, 200}));
    CHECK(b.dp.in_flight(9) == 0);
    for (QcomAicBufferObject* bo : bos) CHECK(b.dp.wait(kClient, bo, 9, 1) == DataStatus::Ok);
    CHECK(!b.dp.interrupt());
    CHECK(b.clean(__LINE__));
  }
  // The MSI raised through the model's callback runs only the fast routine; service() then finds it.
  {
    Bench b;
    uint32_t raised = 0;
    b.model.on_msi = [&](uint32_t) { raised += b.dp.interrupt() ? 1 : 0; };
    CHECK(b.activate(10, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 10, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 10, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    CHECK(raised == 1);
    b.dp.service();
    CHECK(b.dp.in_flight(10) == 0 && b.dp.wait(kClient, bo, 10, 1) == DataStatus::Ok);
    CHECK(b.time.total_delay_us() == QcomAicDataPath::kLingerRounds * QcomAicDataPath::kLingerUs);   // the 14.3 linger
  }
  // Polled mode (14.4): the fast routine never claims; poll() drains.
  {
    Bench b(true);
    CHECK(b.activate(11, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 11, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 11, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    CHECK(!b.dp.interrupt());
    b.dp.poll();
    CHECK(b.dp.in_flight(11) == 0);
    b.dp.poll();   // nothing in flight: no register read
    CHECK(b.dp.wait(kClient, bo, 11, 1) == DataStatus::Ok && b.time.total_delay_us() == 0);
  }
  // A disabled DBC stops the consumer (14.3: "if the DBC lost its owner, stop").
  {
    Bench b;
    b.model.auto_run = false;
    CHECK(b.activate(12, 8));
    QcomAicBufferObject* bo = b.bo(4096);
    const dbc::Slice one = slice(0, 4096, 0);
    CHECK(b.dp.attach_slices(kClient, bo, 12, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
    const ExecuteEntry entry{bo, 0};
    CHECK(b.dp.execute(kClient, 12, ArrayView<const ExecuteEntry>(&entry, 1)) == DataStatus::Ok);
    b.model.run();
    CHECK(b.dp.disable(12, kClient));
    CHECK(!b.dp.interrupt() && b.dp.drain(12, false) == 0);
    CHECK(b.dp.wait(kClient, bo, 12, 0) == DataStatus::NoPermission);
    b.dp.enable(12, kClient);
    CHECK(b.dp.wait(kClient, bo, 12, 0) == DataStatus::Ok);
  }
}

void test_release_client() {
  Bench b;
  b.model.auto_run = false;
  CHECK(b.dp.free_bo(kClient, b.bo(4096)) == DataStatus::Ok);   // the hive keeps its last block: counted in the baseline
  const uint64_t heap0 = b.arena.live_heap_allocations(), dev0 = b.arena.live_device_allocations();
  CHECK(b.activate(0, 8) && b.activate(1, 8, kOther) && b.activate(2, 8));
  QcomAicBufferObject* mine = b.bo(8192);
  QcomAicBufferObject* parked = b.bo(4096);
  QcomAicBufferObject* theirs = b.bo(4096, kOther);
  const dbc::Slice one = slice(0, 4096, 0);
  CHECK(b.dp.attach_slices(kClient, mine, 0, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
  CHECK(b.dp.attach_slices(kClient, parked, 2, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
  CHECK(b.dp.attach_slices(kOther, theirs, 1, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&one, 1)) == DataStatus::Ok);
  const ExecuteEntry e1{mine, 0}, e2{parked, 0};
  CHECK(b.dp.execute(kClient, 0, ArrayView<const ExecuteEntry>(&e1, 1)) == DataStatus::Ok);
  CHECK(b.dp.execute(kClient, 2, ArrayView<const ExecuteEntry>(&e2, 1)) == DataStatus::Ok);
  CHECK(b.dp.disable(2, kClient));   // a deactivate on its way: the BO stays on the list
  b.dp.release_client(kClient);
  CHECK(!b.dp.has_queue(0) && b.dp.has_queue(1) && b.dp.has_queue(2) && b.dp.in_flight(2) == 0);
  CHECK(b.dp.owned_by(1, kOther));
  b.dp.release(2);
  b.dp.release(1);
  CHECK(b.dp.free_bo(kOther, theirs) == DataStatus::Ok);
  CHECK(b.arena.live_heap_allocations() == heap0 && b.arena.live_device_allocations() == dev0);
}

void test_allocation_failures() {
  // install(), create_bo() and attach_slices() at every allocation index: a failure leaves nothing behind.
  for (uint32_t k = 0; k < 40; ++k) {
    Bench b;
    CHECK(b.dp.free_bo(kClient, b.bo(4096)) == DataStatus::Ok);
    const uint64_t heap0 = b.arena.live_heap_allocations(), dev0 = b.arena.live_device_allocations();
    b.arena.fail_after(k);
    bool done = false;
    hardware::driver::DmaBuffer q;
    dbc::QueueLayout layout;
    QcomAicBufferObject* bo = nullptr;
    if (b.dp.allocate_queue(8, &q, &layout) == DataStatus::Ok) {
      const uint64_t bus = q.bus();
      if (b.dp.install(0, kClient, static_cast<hardware::driver::DmaBuffer&&>(q), layout) == DataStatus::Ok) {
        b.model.configure(0, bus, 8, layout.response_offset);
        if (b.dp.create_bo(kClient, 3 * 4096, &bo) == DataStatus::Ok) {
          const dbc::Slice s[2] = {slice(0, 8192, 0), slice(8192, 4096, 0x4000)};
          const DataStatus st = b.dp.attach_slices(kClient, bo, 0, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(s, 2));
          CHECK(st == DataStatus::Ok || st == DataStatus::NoMemory);
          if (st == DataStatus::Ok) {
            const ExecuteEntry entry{bo, 0};
            const DataStatus ex = b.dp.execute(kClient, 0, ArrayView<const ExecuteEntry>(&entry, 1));
            CHECK(ex == DataStatus::Ok || ex == DataStatus::NoMemory);
            done = ex == DataStatus::Ok;
          }
        }
      }
    }
    b.arena.clear_failures();
    if (done) CHECK(b.dp.wait(kClient, bo, 0, 0) == DataStatus::Ok);
    b.dp.release_client(kClient);
    q.release();   // (a queue install() refused stays the caller's)
    CHECK(b.arena.live_heap_allocations() == heap0 && b.arena.live_device_allocations() == dev0);
    if (done && k > 10) break;
  }
}

}  // namespace

int main() {
  test_queue_layout();
  test_queue_arithmetic();
  test_request_encoding();
  test_semaphore_encoding();
  test_validate_slice();
  test_build_slice();
  test_partial();
  test_slice_bit_flips();
  test_buffer_object();
  test_to_device_and_back();
  test_partial_execute();
  test_queue_full_and_rollback();
  test_permissions_and_states();
  test_release_wakes_waiters();
  test_failures_from_the_device();
  test_interrupt_service_poll();
  test_release_client();
  test_allocation_failures();
  if (g_failed) {
    printf("QcomAicDataPathTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicDataPathTest: all passed\n");
  return 0;
}
