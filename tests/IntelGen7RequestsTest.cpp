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

// Request construction (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10 "Submitting", "Residual clear"): each request in the
// ring is compared with the document's order of pieces (every piece is itself checked dword by dword in IntelGen7CommandsTest), with
// key dwords spelled out (the restore-inhibit switch to the default context, the privileged clear batch, the Haswell user-batch bits,
// the breadcrumb at the end); the ring offsets of the request and its payload, a wrap, a full ring, an oversized request, the refused
// arguments, and the blanking of a guilty request's payload that keeps its breadcrumb.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Requests.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::BatchMode;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::IntelMemRing;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch = 0x00200000, kStatusPage = 0x00300000, kRingGgtt = 0x00400000;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// The expected stream, built from the pieces in the document's order.
struct Expected {
  explicit Expected(const Gen7Variant& v) : commands(v, kScratch), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space = std::vector<uint32_t>(4096);
  IntelGen7Commands commands;
  IntelMemCommandWriter w;
  std::vector<uint32_t> get() const { return std::vector<uint32_t>(space.begin(), space.begin() + static_cast<long>(w.count())); }
};

struct Rig {
  explicit Rig(uint16_t device, uint32_t ring_dwords = 4096)
      : v(variant(device)), commands(v, kScratch), requests(commands, v), memory(ring_dwords, 0xdeadbeefu) {
    if (ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), kRingGgtt, mem_device(v), false) != MemStatus::Ok) printf("ring init\n");
  }
  std::vector<uint32_t> ring_dwords(uint32_t from, uint32_t to) const {
    return std::vector<uint32_t>(memory.begin() + from / 4, memory.begin() + to / 4);
  }
  Gen7Variant v;
  IntelGen7Commands commands;
  IntelGen7Requests requests;
  std::vector<uint32_t> memory;
  IntelMemRing ring;
};

bool ok(MemStatus s) { return s == MemStatus::Ok; }

void test_simple() {
  Rig r(0x0162);
  const Gen7Batch batches[] = {{0x10000, BatchMode::User}};
  Gen7Request q;
  q.engine = Engine::Video;
  q.status_page = kStatusPage;
  q.seqno = 7;
  q.batches = ArrayView<const Gen7Batch>(batches);
  Gen7RequestSpan span;
  CHECK(r.requests.emit(r.ring, q, &span) == MemStatus::Ok);
  Expected e(r.v);
  CHECK(ok(e.commands.invalidate(e.w, Engine::Video)));
  const uint32_t payload = static_cast<uint32_t>(e.w.count());
  CHECK(ok(e.commands.batch_start(e.w, 0x10000, BatchMode::User)));
  CHECK(ok(e.commands.flush(e.w, Engine::Video)) && ok(e.commands.breadcrumb(e.w, Engine::Video, kStatusPage, 7)));
  const auto want = e.get();
  CHECK(span.start == 0 && span.payload_start == payload * 4 && span.payload_end == payload * 4 + 8);
  CHECK(span.end == ((want.size() + 1) & ~size_t{1}) * 4 && r.ring.tail() == span.end);
  CHECK(r.ring_dwords(0, static_cast<uint32_t>(want.size() * 4)) == want);
  if ((want.size() & 1) != 0) CHECK(r.memory[want.size()] == 0);   // (padded with MI_NOOP)
  CHECK(r.memory[payload] == 0x18800100u && r.memory[payload + 1] == 0x10000);   // Ivy Bridge user batch: bit 8
  // The breadcrumb's last commands: MI_USER_INTERRUPT, MI_NOOP.
  CHECK(want[want.size() - 2] == mi::kUserInterrupt && want.back() == mi::kNoop);
}

void test_render_full() {
  Rig r(0x0412);
  const Gen7Batch batches[] = {{0x20000, BatchMode::User}, {0x30000, BatchMode::Privileged}};
  ContextSwitch ctx;
  ctx.image = 0x00500000;
  ctx.image_valid = true;
  Gen7Request q;
  q.engine = Engine::Render;
  q.status_page = kStatusPage;
  q.seqno = 0x11;
  q.switch_address_space = true;
  q.pp_dir = pp_dir_for_slot(512);
  q.context = &ctx;
  q.sol_reset = true;
  q.batches = ArrayView<const Gen7Batch>(batches);
  Gen7RequestSpan span;
  CHECK(r.requests.emit(r.ring, q, &span) == MemStatus::Ok);
  Expected e(r.v);
  CHECK(ok(e.commands.invalidate(e.w, Engine::Render)) && ok(e.commands.switch_address_space(e.w, Engine::Render, q.pp_dir)));
  CHECK(ok(e.commands.switch_context(e.w, ctx)) && ok(e.commands.sol_reset(e.w, Engine::Render)));
  const uint32_t payload = static_cast<uint32_t>(e.w.count());
  CHECK(ok(e.commands.batch_start(e.w, 0x20000, BatchMode::User)) && ok(e.commands.batch_start(e.w, 0x30000, BatchMode::Privileged)));
  CHECK(ok(e.commands.flush(e.w, Engine::Render)) && ok(e.commands.breadcrumb(e.w, Engine::Render, kStatusPage, 0x11)));
  const auto want = e.get();
  CHECK(r.ring_dwords(0, static_cast<uint32_t>(want.size() * 4)) == want);
  CHECK(span.payload_start == payload * 4 && span.payload_end == payload * 4 + 16);
  CHECK(r.memory[payload] == (0x18800000u | (1u << 8) | (1u << 13)) && r.memory[payload + 2] == 0x18800000u);   // Haswell bits
}

void test_residual_clear() {
  Rig r(0x0162);
  ContextSwitch ctx;
  ctx.image = 0x00600000;
  ctx.image_valid = true;
  const Gen7ResidualClear clear{0x00700000, pp_dir_for_slot(0), 0x00800000};
  const Gen7Batch batches[] = {{0x40000, BatchMode::User}};
  Gen7Request q;
  q.engine = Engine::Render;
  q.status_page = kStatusPage;
  q.seqno = 3;
  q.pp_dir = pp_dir_for_slot(1024);   // (switch_address_space not set: the clear makes it necessary)
  q.context = &ctx;
  q.residual_clear = &clear;
  q.batches = ArrayView<const Gen7Batch>(batches);
  Gen7RequestSpan span;
  CHECK(r.requests.emit(r.ring, q, &span) == MemStatus::Ok);
  Expected e(r.v);
  ContextSwitch kernel;
  kernel.image = clear.default_image;
  CHECK(ok(e.commands.invalidate(e.w, Engine::Render)) && ok(e.commands.switch_address_space(e.w, Engine::Render, clear.kernel_pp_dir)));
  const uint32_t set_context_at = static_cast<uint32_t>(e.w.count());
  CHECK(ok(e.commands.switch_context(e.w, kernel)));
  const uint32_t clear_at = static_cast<uint32_t>(e.w.count());
  CHECK(ok(e.commands.batch_start(e.w, clear.batch, BatchMode::Privileged)));
  CHECK(ok(e.commands.flush(e.w, Engine::Render)) && ok(e.commands.invalidate(e.w, Engine::Render)));
  CHECK(ok(e.commands.switch_address_space(e.w, Engine::Render, q.pp_dir)) && ok(e.commands.switch_context(e.w, ctx)));
  CHECK(ok(e.commands.batch_start(e.w, 0x40000, BatchMode::User)));
  CHECK(ok(e.commands.flush(e.w, Engine::Render)) && ok(e.commands.breadcrumb(e.w, Engine::Render, kStatusPage, 3)));
  const auto want = e.get();
  CHECK(r.ring_dwords(0, static_cast<uint32_t>(want.size() * 4)) == want);
  // The kernel context's MI_SET_CONTEXT: restore inhibit (bit 0), GGTT (8), save extended (3).
  bool found = false;
  for (uint32_t i = set_context_at; i < clear_at; ++i)
    if (want[i] == mi::kSetContext + 1 && want[i + 1] == (clear.default_image | (1u << 8) | (1u << 3) | (1u << 0))) found = true;
  CHECK(found);
  CHECK(want[clear_at] == 0x18800000u && want[clear_at + 1] == clear.batch);
}

void test_ring_edges() {
  // Wrap: the request starts at 0 after a MI_NOOP fill.
  {
    Rig r(0x0162, 1024);   // 4 KiB ring
    CHECK(ok(r.ring.reset(4096 - 64)));
    Gen7Request q;
    q.engine = Engine::Blitter;
    q.status_page = kStatusPage;
    q.seqno = 1;
    Gen7RequestSpan span;
    CHECK(r.requests.emit(r.ring, q, &span) == MemStatus::Ok);
    CHECK(span.start == 0 && span.payload_start == span.payload_end && span.end == r.ring.tail());
    for (uint32_t i = (4096 - 64) / 4; i < 1024; ++i) CHECK(r.memory[i] == 0);
  }
  // A full ring: nothing changes.
  {
    Rig r(0x0162, 1024);
    CHECK(ok(r.ring.reset(512)) && ok(r.ring.set_head(640)));   // 128 bytes between TAIL and HEAD
    Gen7Request q;
    q.engine = Engine::Render;
    q.status_page = kStatusPage;
    Gen7RequestSpan span;
    CHECK(r.requests.emit(r.ring, q, &span) == MemStatus::NoSpace && r.ring.tail() == 512 && !r.ring.reserving());
    CHECK(r.memory[512 / 4] == 0xdeadbeefu);
  }
  // Too long for the staging buffer.
  {
    Rig r(0x0162);
    std::vector<Gen7Batch> many(600, Gen7Batch{0x1000, BatchMode::User});
    Gen7Request q;
    q.engine = Engine::Render;
    q.batches = ArrayView<const Gen7Batch>(many.data(), many.size());
    Gen7RequestSpan span;
    CHECK(r.requests.emit(r.ring, q, &span) == MemStatus::NoSpace && r.ring.tail() == 0 && r.memory[0] == 0xdeadbeefu);
  }
}

void test_refused() {
  Rig r(0x0162);
  ContextSwitch ctx;
  const Gen7ResidualClear clear{};
  Gen7RequestSpan span;
  auto refused = [&](Gen7Request q) { return r.requests.emit(r.ring, q, &span) == MemStatus::BadArgument && r.ring.tail() == 0; };
  Gen7Request q;
  q.engine = Engine::VideoEnhance;
  CHECK(refused(q));
  q.engine = Engine::Video;
  q.context = &ctx;
  CHECK(refused(q));
  q.context = nullptr;
  q.sol_reset = true;
  CHECK(refused(q));
  q.sol_reset = false;
  q.engine = Engine::Render;
  q.residual_clear = &clear;
  CHECK(refused(q));
  q.residual_clear = nullptr;
  const Gen7Batch bad[] = {{0x1002, BatchMode::User}};
  q.batches = ArrayView<const Gen7Batch>(bad);
  CHECK(refused(q));
  CHECK(r.memory[0] == 0xdeadbeefu);
}

void test_blank() {
  Rig r(0x0412);
  const Gen7Batch batches[] = {{0x10000, BatchMode::User}, {0x20000, BatchMode::User}};
  Gen7Request q;
  q.engine = Engine::Render;
  q.status_page = kStatusPage;
  q.seqno = 9;
  q.batches = ArrayView<const Gen7Batch>(batches);
  Gen7RequestSpan span;
  CHECK(ok(r.requests.emit(r.ring, q, &span)));
  const auto before = r.ring_dwords(0, span.end);
  CHECK(ok(IntelGen7Requests::blank_payload(r.ring, span)));
  const auto after = r.ring_dwords(0, span.end);
  for (uint32_t i = 0; i < after.size(); ++i) {
    const bool in_payload = i * 4 >= span.payload_start && i * 4 < span.payload_end;
    CHECK(after[i] == (in_payload ? 0u : before[i]));
  }
  Gen7RequestSpan bad = span;
  bad.payload_end = r.ring.size() + 4;
  CHECK(IntelGen7Requests::blank_payload(r.ring, bad) == MemStatus::BadArgument);
  bad = span;
  bad.payload_start = bad.payload_end + 4;
  CHECK(IntelGen7Requests::blank_payload(r.ring, bad) == MemStatus::BadArgument);
  bad = span;
  bad.payload_start += 2;
  CHECK(IntelGen7Requests::blank_payload(r.ring, bad) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_simple();
  test_render_full();
  test_residual_clear();
  test_ring_edges();
  test_refused();
  test_blank();
  if (g_failed != 0) {
    printf("IntelGen7RequestsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7RequestsTest: all passed\n");
  return 0;
}
