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

// Client submission on a running Gen9 GT (IntelSklClient; docs/Hardware/Intel/Gen9Skylake.md 7.3, 7.4, 10.1, 10.2, 10.5, 10.6, 15.6), on
// the board model of tests/FakeIntelSklBoard.hpp with the ring model of tests/FakeIntelSklRing.hpp:
//
//  - client buffers: bound in the GGTT and mapped at the same address in the kernel address space; refused before the GT runs;
//  - a video decode context: its image (2 pages and the guard), the request of 10.5 around a batch (MI_FLUSH_DW with the video bit 7,
//    the batch from the PPGTT, the breadcrumb, the user interrupt), the batch's own store reaching the client buffer, the sequence
//    number, the descriptor (software ID at or above 64, privileged, 48-bit mode), and the ring wrapping after hundreds of requests;
//  - a render context made from the golden image: the context workaround list only in its first request, the PIPE_CONTROL breadcrumb;
//  - 10.6: a context is never submitted while another one is on the engine;
//  - a hung request: wait() times out, the full GT reset loses it (Invalid), the next request rewinds the ring and forces a restore;
//  - suspend (requests refused), resume, stop (the context is Invalid and frees itself), and bad arguments;
//  - two threads on two contexts of one engine with the message interrupt (and its thread half processing the status buffer).
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklClient.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::MemStatus;
using drivertest::FakeIntelSklBoard;
using drivertest::FakeIntelSklRing;
using hardware::driver::DriverHost;
using hardware::driver::DriverRegistry;

#define CHECK_RING(r) do { if ((r).errors() != 0) printf("  ring model: %u errors, first: %s\n", (r).errors(), (r).first_error()); CHECK((r).errors() == 0); } while (0)

namespace {

constexpr uint32_t kRcs = 0x2000, kVcs0 = 0x12000;
constexpr uint64_t kTimeout = 100'000;

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

// A batch at the start of `buffer`: MI_STORE_DWORD_IMM of `value` to `target` (PPGTT), MI_BATCH_BUFFER_END.
void write_store_batch(IntelSklClientBuffer& buffer, uint64_t offset, uint64_t target, uint32_t value) {
  uint32_t* d = reinterpret_cast<uint32_t*>(buffer.view().data() + offset);
  d[0] = 0x10000002u;   // MI_STORE_DWORD_IMM, PPGTT
  d[1] = static_cast<uint32_t>(target);
  d[2] = static_cast<uint32_t>(target >> 32);
  d[3] = value;
  d[4] = 0x05000000u;   // MI_BATCH_BUFFER_END
  d[5] = 0;
  buffer.clean();
}

uint32_t read32(const IntelSklClientBuffer& buffer, uint64_t offset) {
  buffer.invalidate();
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(buffer.view().data() + offset), __ATOMIC_ACQUIRE);
}

// RING_CONTEXT_CONTROL (engine base + 0x244) as the image's register state holds it, restore-inhibit bit and its mask only.
uint32_t context_control(const hardware::intel_mem::IntelMemLogicalContext& logical, uint32_t base) {
  const ArrayView<uint32_t> state = logical.register_state();
  for (uint32_t i = 0; i + 1 < state.size() && i < 0x40; ++i) {
    if (state[i] == base + 0x244) return state[i + 1] & ((1u << 16) | 1u);
  }
  return 0xFFFFFFFFu;
}

bool has_command(const FakeIntelSklRing::Record& r, uint32_t mask, uint32_t value) {
  for (uint32_t h : r.commands) {
    if ((h & mask) == value) return true;
  }
  return false;
}

void test_buffers() {
  FakeIntelSklBoard board(0x1912, 0x7);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  CHECK(gt.accepting());
  IntelSklClientBuffer buffer;
  CHECK(buffer.allocate(gt, 0) == MemStatus::BadArgument && !buffer.valid());
  CHECK(buffer.allocate(gt, 5000) == MemStatus::Ok);
  CHECK(buffer.valid() && buffer.bytes() == 8192 && (buffer.address() & 0xFFF) == 0);
  // GGTT entries point at the memory.
  CHECK(board.gtt_pointer(buffer.address()) == buffer.view().data());
  CHECK(board.gtt_pointer(buffer.address() + 4096) == buffer.view().data() + 4096);
  // And the kernel address space translates the same address to the same memory.
  const Optional<uint64_t> physical = gt.kernel_vm()->ppgtt().translate(buffer.address() + 4100);
  CHECK(physical && *physical == reinterpret_cast<uint64_t>(buffer.view().data()) + 4100);
  const uint64_t address = buffer.address();
  const uint8_t* memory = buffer.view().data();
  buffer.release();
  CHECK(!buffer.valid());
  CHECK(!gt.kernel_vm()->ppgtt().translate(address));
  CHECK(board.gtt_pointer(address) != memory);   // the entry points at scratch again
  // Released twice: nothing.
  buffer.release();
  // Stopped: refused; a buffer left over from the run frees only its memory.
  IntelSklClientBuffer kept;
  CHECK(kept.allocate(gt, 4096) == MemStatus::Ok);
  const uint32_t epoch = gt.epoch();
  gt.stop();   // the GT object stays (the instance's stop() would free it: clients go before that)
  CHECK(!gt.accepting() && gt.epoch() != epoch);
  CHECK(buffer.allocate(gt, 4096) == MemStatus::NotReady);
  kept.release();
  instance->stop();   // (the instance's 3D device keeps its memory until then)
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_video_context() {
  FakeIntelSklBoard board(0x1912, 0x7);   // SKL GT2
  FakeIntelSklRing ring(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  const size_t records_before = ring.records().size();

  IntelSklClientBuffer data;
  CHECK(data.allocate(gt, 3 * 4096) == MemStatus::Ok);
  IntelSklClientContext context(gt, Engine::Vcs0);
  uint32_t sequence = 0;
  CHECK(context.submit(data.address(), &sequence) == MemStatus::NotReady);   // not created
  CHECK(context.create() == MemStatus::Ok);
  CHECK(context.create() == MemStatus::Busy);
  CHECK(context.software_id() >= IntelSklClientContext::kFirstSoftwareId);
  CHECK(context.submit(data.address() + 2, &sequence) == MemStatus::BadArgument);
  CHECK(context.wait(1, kTimeout) == MemStatus::Invalid);   // nothing submitted yet
  CHECK(!context.completed(1));

  write_store_batch(data, 0, data.address() + 8192, 0xC0FFEE01u);
  CHECK(context.submit(data.address(), &sequence) == MemStatus::Ok);
  CHECK(sequence == 1);
  CHECK(context.wait(sequence, kTimeout) == MemStatus::Ok);
  CHECK(context.completed(1) && context.breadcrumb() == 1);
  CHECK(read32(data, 8192) == 0xC0FFEE01u);   // the batch ran

  const std::vector<FakeIntelSklRing::Record> records = ring.records();
  CHECK(records.size() == records_before + 1);
  if (records.size() == records_before + 1) {
    const FakeIntelSklRing::Record& r = records.back();
    CHECK(r.base == kVcs0);
    CHECK(r.head == 0 && r.tail != 0 && (r.tail & 7) == 0);
    // 10.1: the image's GGTT address, valid, 48-bit mode, privileged; the software ID in bits 52:32.
    CHECK((r.descriptor & 0xFFFFF000u) == context.image_address());
    CHECK((r.descriptor & 0x119u) == 0x119u);
    CHECK(((r.descriptor >> 32) & 0x1FFFFF) == context.software_id());
    // 10.5 step 3: MI_FLUSH_DW with TLB invalidate (bit 18) and the video decoder's bit 7; step 4 the batch, from the PPGTT.
    CHECK(has_command(r, 0xFF800000u, 0x13000000u));
    bool video_flush = false;
    for (uint32_t h : r.commands) video_flush |= (h & 0xFF800000u) == 0x13000000u && (h & (1u << 7)) && (h & (1u << 18));
    CHECK(video_flush);
    CHECK(has_command(r, 0xFFFFFFFFu, 0x18800101u));
    CHECK(r.batches.size() == 1 && r.batches[0] == data.address());
    CHECK(has_command(r, 0xFFFFFFFFu, 0x01000000u));   // MI_USER_INTERRUPT
    CHECK(!has_command(r, 0xFF000000u, 0x11000000u));  // no MI_LOAD_REGISTER_IMM: not the render engine
  }
  // The image is two pages and the guard on a video engine (7.3), a fresh one: restore inhibit set in CTX_CONTROL (no state to restore).
  CHECK(context.logical().image().size() * 4 >= 2 * 4096);
  CHECK(context_control(context.logical(), kVcs0) == ((1u << 16) | 1u));

  // Hundreds of requests: the ring wraps (16 KiB), every one completes, each batch's value lands.
  bool all = true;
  uint32_t wrapped = 0;
  uint32_t last_position = context.ring_position();
  for (uint32_t i = 2; i <= 800; ++i) {
    write_store_batch(data, 0, data.address() + 8192, i);
    uint32_t s = 0;
    all &= context.submit(data.address(), &s) == MemStatus::Ok && s == i;
    all &= context.wait(s, kTimeout) == MemStatus::Ok;
    all &= read32(data, 8192) == i;
    wrapped += context.ring_position() < last_position;
    last_position = context.ring_position();
  }
  CHECK(all);
  CHECK(wrapped >= 2);
  CHECK_RING(ring);

  context.destroy();
  CHECK(!context.created());
  CHECK(context.submit(data.address(), &sequence) == MemStatus::NotReady);
  data.release();
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_render_context() {
  FakeIntelSklBoard board(0x5912, 0x2);   // KBL GT2
  FakeIntelSklRing ring(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  IntelSklClientBuffer data;
  CHECK(data.allocate(gt, 8192) == MemStatus::Ok);
  IntelSklClientContext context(gt, Engine::Rcs0);
  CHECK(context.create() == MemStatus::Ok);
  // 7.4: the image is made from the golden one, so its state is restored: restore inhibit clear in CTX_CONTROL.
  CHECK(context.logical().image().size() * 4 >= 22 * 4096);
  CHECK(context_control(context.logical(), kRcs) == (1u << 16));
  const size_t before = ring.records().size();
  for (uint32_t i = 1; i <= 3; ++i) {
    write_store_batch(data, 0, data.address() + 4096, 0xAB00u + i);
    uint32_t s = 0;
    CHECK(context.submit(data.address(), &s) == MemStatus::Ok && s == i);
    CHECK(context.wait(s, kTimeout) == MemStatus::Ok);
    CHECK(read32(data, 4096) == 0xAB00u + i);
  }
  const std::vector<FakeIntelSklRing::Record> records = ring.records();
  CHECK(records.size() == before + 3);
  if (records.size() == before + 3) {
    // 10.5 step 2: the context workaround list (MI_LOAD_REGISTER_IMM) on the first request only.
    CHECK(records[before].base == kRcs);
    CHECK(has_command(records[before], 0xFF800000u, 0x11000000u));
    CHECK(!has_command(records[before + 1], 0xFF800000u, 0x11000000u));
    CHECK(!has_command(records[before + 2], 0xFF800000u, 0x11000000u));
    // Steps 3 and 5: PIPE_CONTROLs, no MI_FLUSH_DW.
    CHECK(has_command(records[before + 1], 0xFFFF0000u, 0x7A000000u));
    CHECK(!has_command(records[before + 1], 0xFF800000u, 0x13000000u));
  }
  CHECK(context.breadcrumb() == 3);
  CHECK_RING(ring);
  context.destroy();
  data.release();
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_hang_and_reset() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklRing ring(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  IntelSklClientBuffer data;
  CHECK(data.allocate(gt, 8192) == MemStatus::Ok);
  IntelSklClientContext context(gt, Engine::Vcs0);
  CHECK(context.create() == MemStatus::Ok);
  write_store_batch(data, 0, data.address() + 4096, 1);
  uint32_t s1 = 0;
  CHECK(context.submit(data.address(), &s1) == MemStatus::Ok && context.wait(s1, kTimeout) == MemStatus::Ok);

  board.hang(kVcs0);
  write_store_batch(data, 0, data.address() + 4096, 2);
  uint32_t s2 = 0;
  CHECK(context.submit(data.address(), &s2) == MemStatus::Ok && s2 == 2);
  CHECK(context.wait(s2, 1000) == MemStatus::Timeout);
  CHECK(!context.completed(s2));
  // A second context cannot get onto the engine while the first is stuck (10.6: no preemption): its submission times out.
  IntelSklClientContext other(gt, Engine::Vcs0);
  CHECK(other.create() == MemStatus::Ok);
  uint32_t so = 0;
  CHECK(other.submit(data.address(), &so) == MemStatus::Timeout);
  const uint32_t generation = gt.engine_generation(Engine::Vcs0);
  board.unhang(kVcs0);
  CHECK(gt.reset_gt() == MemStatus::Ok);
  CHECK(gt.engine_generation(Engine::Vcs0) != generation);
  CHECK(context.wait(s2, kTimeout) == MemStatus::Invalid);   // lost with the reset
  CHECK(!context.completed(s2) && context.completed(s1));

  // The next request: the ring rewound past the lost one (HEAD = TAIL), the restore forced (descriptor bit 2).
  const size_t before = ring.records().size();
  write_store_batch(data, 0, data.address() + 4096, 3);
  uint32_t s3 = 0;
  CHECK(context.submit(data.address(), &s3) == MemStatus::Ok && s3 == 3);
  CHECK(context.wait(s3, kTimeout) == MemStatus::Ok);
  CHECK(read32(data, 4096) == 3);
  CHECK(!context.completed(s2));   // a later completion does not make the lost one complete
  const std::vector<FakeIntelSklRing::Record> records = ring.records();
  CHECK(records.size() > before);
  if (records.size() > before) {
    const FakeIntelSklRing::Record& r = records.back();
    CHECK((r.descriptor & (1u << 2)) != 0);
    CHECK(r.batches.size() == 1);   // only the new request ran, not the lost one again
  }
  // The other context works now.
  CHECK(other.submit(data.address(), &so) == MemStatus::Ok && other.wait(so, kTimeout) == MemStatus::Ok);
  CHECK_RING(ring);
  other.destroy();
  context.destroy();
  data.release();
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_life_cycle() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklRing ring(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  IntelSklClientBuffer data;
  CHECK(data.allocate(gt, 8192) == MemStatus::Ok);
  IntelSklClientContext context(gt, Engine::Bcs0);
  CHECK(context.create() == MemStatus::Ok);
  write_store_batch(data, 0, data.address() + 4096, 7);
  uint32_t s = 0;
  CHECK(context.submit(data.address(), &s) == MemStatus::Ok && context.wait(s, kTimeout) == MemStatus::Ok);
  CHECK(gt.suspend() == MemStatus::Ok);
  CHECK(!gt.accepting());
  CHECK(context.submit(data.address(), &s) == MemStatus::NotReady);
  IntelSklClientContext fresh(gt, Engine::Bcs0);
  CHECK(fresh.create() == MemStatus::NotReady);
  CHECK(gt.resume() == MemStatus::Ok);
  CHECK(gt.accepting());
  write_store_batch(data, 0, data.address() + 4096, 8);
  CHECK(context.submit(data.address(), &s) == MemStatus::Ok && s == 2 && context.wait(s, kTimeout) == MemStatus::Ok);
  CHECK(read32(data, 4096) == 8);
  // An engine the GT does not have (SKL GT2 has no second video engine).
  IntelSklClientContext missing(gt, Engine::Vcs1);
  CHECK(missing.create() == MemStatus::NotReady);
  // Stopped under the context with a request that never ran: that one is Invalid, the completed ones stay completed, new requests
  // are refused, and the context frees only its memory.
  board.hang(0x22000);
  uint32_t stuck = 0;
  CHECK(context.submit(data.address(), &stuck) == MemStatus::Ok && stuck == 3);
  gt.stop();
  CHECK(context.wait(stuck, kTimeout) == MemStatus::Invalid);
  CHECK(context.wait(s, kTimeout) == MemStatus::Ok);
  CHECK(context.submit(data.address(), &s) == MemStatus::Invalid);
  context.destroy();
  data.release();
  instance->stop();   // (the instance's 3D device keeps its memory until then)
  CHECK(board.arena().live_device_allocations() == 0);
  CHECK_RING(ring);
}

void test_allocation_failures() {
  // Every allocation of create() failing in turn: nothing is kept.
  for (uint32_t fail_at = 0; fail_at < 8; ++fail_at) {
    FakeIntelSklBoard board(0x1912, 0x7);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    IntelSklGt& gt = *instance->gt();
    const uint64_t live = board.arena().live_device_allocations();
    board.arena().fail_after(fail_at, true);
    IntelSklClientContext context(gt, Engine::Vcs0);
    const MemStatus st = context.create();
    board.arena().clear_failures();
    if (st != MemStatus::Ok) {
      CHECK(st == MemStatus::OutOfMemory && !context.created());
      CHECK(board.arena().live_device_allocations() == live);
    }
    context.destroy();
    CHECK(board.arena().live_device_allocations() == live);
    instance->stop();
  }
}

void test_threads() {
  FakeIntelSklBoard board(0x5912, 0x2);
  FakeIntelSklRing ring(board);
  DriverRegistry registry;
  register_intel_skl(registry);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-skl");
  CHECK(d != nullptr);
  if (!d) return;
  UniquePointer<hardware::driver::IDriverInstance> owned = d->create(board.context(true));
  CHECK(owned);
  if (!owned) return;
  IntelSklInstance* instance = static_cast<IntelSklInstance*>(owned.get());
  instance->set_message_destination(0);
  CHECK(instance->start());
  IntelSklGt& gt = *instance->gt();
  constexpr uint32_t kThreads = 3, kRounds = 120;
  IntelSklClientBuffer data[kThreads];
  UniquePointer<IntelSklClientContext> contexts[kThreads];
  for (uint32_t t = 0; t < kThreads; ++t) {
    CHECK(data[t].allocate(gt, 8192) == MemStatus::Ok);
    contexts[t] = UniquePointer<IntelSklClientContext>::make(board.arena(), gt, Engine::Vcs0);
    CHECK(contexts[t] && contexts[t]->create() == MemStatus::Ok);
  }
  uint32_t failures = 0;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 1; i <= kRounds; ++i) {
        write_store_batch(data[t], 0, data[t].address() + 4096, (t << 16) | i);
        uint32_t s = 0;
        bool ok = contexts[t]->submit(data[t].address(), &s) == MemStatus::Ok && s == i;
        ok = ok && contexts[t]->wait(s, 1'000'000) == MemStatus::Ok;
        ok = ok && read32(data[t], 4096) == ((t << 16) | i);
        if (!ok) __atomic_fetch_add(&failures, 1u, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(failures == 0);
  CHECK_RING(ring);
  for (uint32_t t = 0; t < kThreads; ++t) {
    contexts[t].reset();
    data[t].release();
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_buffers();
  test_video_context();
  test_render_context();
  test_hang_and_reset();
  test_life_cycle();
  test_allocation_failures();
  test_threads();
  if (g_failed != 0) {
    printf("IntelSklClientTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklClientTest: all passed\n");
  return 0;
}
