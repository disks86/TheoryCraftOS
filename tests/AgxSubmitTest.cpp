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

// Submits (Agx.md 10.2, 10.10, 10.12, 14.4, 17.4): the command-buffer parser on the Mesa Vulkan and OpenGL shapes, every refusal of 17.4,
// truncation at every length and every single-bit flip of a submit (never a read past the buffer, a refusal or a plan that still obeys the
// rules), the attachment commands' scope; barrier resolution and the user Barrier bytes for all five layouts; the splitting rules of 10.2
// worked by hand; and the submit fence: first error wins, abandon, stale cookies, a full table, and four threads completing submits at once.
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSubmit.hpp"

using namespace hardware;
using namespace hardware::agx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}
template <class T>
void put(uint8_t* p, T v) {
  memcpy(p, &v, sizeof(T));
}

struct Builder {
  std::vector<uint8_t> bytes;
  void header(uint16_t type, uint16_t size, uint16_t vdm, uint16_t cdm) {
    const size_t at = bytes.size();
    bytes.resize(at + 8);
    put<uint16_t>(&bytes[at], type);
    put<uint16_t>(&bytes[at + 2], size);
    put<uint16_t>(&bytes[at + 4], vdm);
    put<uint16_t>(&bytes[at + 6], cdm);
  }
  void render(uint16_t vdm, uint16_t cdm, uint16_t size = 240, uint32_t flags = 0) {
    header(submit::kRender, size, vdm, cdm);
    std::vector<uint8_t> p(240, 0);
    put<uint32_t>(&p[0], flags);
    put<uint16_t>(&p[148], 640);
    put<uint16_t>(&p[150], 480);
    put<uint16_t>(&p[152], 1);
    p[156] = 32;
    p[157] = 32;
    p[158] = 1;
    p.resize(size, 0xAB);   // a longer payload: the bytes past the structure are ignored
    bytes.insert(bytes.end(), p.begin(), p.begin() + size);
  }
  void compute(uint16_t vdm, uint16_t cdm, uint16_t size = 64, uint32_t flags = 0) {
    header(submit::kCompute, size, vdm, cdm);
    std::vector<uint8_t> p(size > 64 ? size : 64, 0);
    put<uint32_t>(&p[0], flags);
    bytes.insert(bytes.end(), p.begin(), p.begin() + size);
  }
  void attachments(uint16_t type, uint32_t count, uint32_t pad = 0, uint32_t flags = 0) {
    header(type, static_cast<uint16_t>(count * 24), submit::kNoBarrier, submit::kNoBarrier);
    for (uint32_t i = 0; i < count; ++i) {
      uint8_t a[24] = {};
      put<uint64_t>(a, 0x1500000000ull + i * 0x1000);
      put<uint64_t>(a + 8, 0x1000);
      put<uint32_t>(a + 16, pad);
      put<uint32_t>(a + 20, flags);
      bytes.insert(bytes.end(), a, a + 24);
    }
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

const AgxSubmitLimits kLimits{1, false};

void test_parse_shapes() {
  // The OpenGL shape: a compute command (0, 0), then the fragment attachments and a render waiting for that compute command.
  Builder gl;
  gl.compute(0, 0);
  gl.attachments(submit::kSetFragmentAttachments, 2);
  gl.render(submit::kNoBarrier, 1);
  AgxSubmitPlan plan;
  CHECK(agx_parse_submit(gl.view(), kLimits, &plan) == Status::Ok);
  CHECK(plan.count() == 2 && plan.renders() == 1 && plan.computes() == 1 && plan.completions() == 3);
  CHECK(plan[0].subqueue == submit::kSubqueueCompute && plan[0].index == 1 && plan[0].last_of_kind && plan[0].payload.size() == 64);
  CHECK(plan[1].subqueue == submit::kSubqueueRender && plan[1].index == 1 && plan[1].last_of_kind && plan[1].payload.size() == 240 &&
        plan[1].fragment_attachments.size() == 48 && plan[1].vertex_attachments.size() == 0 && plan[1].header.cdm_barrier == 1);
  // The Vulkan shape: each command waits for everything before it on both subqueues.
  Builder vk;
  vk.attachments(submit::kSetVertexAttachments, 1);
  vk.render(0, 0);
  vk.compute(1, 0);
  vk.attachments(submit::kSetComputeAttachments, 16);
  vk.render(1, 1);
  vk.compute(2, 1);
  vk.compute(2, 2);
  CHECK(agx_parse_submit(vk.view(), kLimits, &plan) == Status::Ok);
  CHECK(plan.count() == 5 && plan.renders() == 2 && plan.computes() == 3 && plan.completions() == 7);
  CHECK(!plan[0].last_of_kind && plan[2].last_of_kind && !plan[1].last_of_kind && !plan[3].last_of_kind && plan[4].last_of_kind);
  CHECK(plan[0].index == 1 && plan[2].index == 2 && plan[1].index == 1 && plan[3].index == 2 && plan[4].index == 3);
  // Attachments apply to every later command of their kind.
  CHECK(plan[0].vertex_attachments.size() == 24 && plan[2].vertex_attachments.size() == 24);
  CHECK(plan[1].compute_attachments.size() == 0 && plan[3].compute_attachments.size() == 16 * 24 && plan[4].compute_attachments.size() == 16 * 24);
  // Short payloads are zero-extended: a compute command of 4 bytes (flags 0), a render of 159 bytes (up to the sample count).
  Builder shortp;
  shortp.compute(0, 0, 4);
  shortp.render(0, 0, 159);
  CHECK(agx_parse_submit(shortp.view(), kLimits, &plan) == Status::Ok && plan.count() == 2 && plan[1].payload.size() == 159);
  // Longer ones: the rest is ignored.
  Builder longp;
  longp.render(0, 0, 300);
  longp.compute(0, 0, 100);
  CHECK(agx_parse_submit(longp.view(), kLimits, &plan) == Status::Ok && plan.count() == 2);
  // 64 commands: the limit.
  Builder full;
  for (uint32_t i = 0; i < 64; ++i) full.compute(0, static_cast<uint16_t>(i));
  CHECK(agx_parse_submit(full.view(), kLimits, &plan) == Status::Ok && plan.count() == 64 && plan[63].index == 64);
  // Index 64 names the 64th compute command.
  CHECK(plan[63].header.cdm_barrier == 63);
}

void test_parse_refusals() {
  AgxSubmitPlan plan;
  const auto refused = [&](const Builder& b) { return agx_parse_submit(b.view(), kLimits, &plan) == Status::Invalid && plan.count() == 0; };
  Builder empty;
  CHECK(refused(empty));
  Builder only_attachments;
  only_attachments.attachments(submit::kSetVertexAttachments, 1);
  CHECK(refused(only_attachments));
  Builder too_many;
  for (uint32_t i = 0; i < 65; ++i) too_many.compute(0, 0);
  CHECK(refused(too_many));
  Builder unknown;
  unknown.header(5, 0, submit::kNoBarrier, submit::kNoBarrier);
  unknown.compute(0, 0);
  CHECK(refused(unknown));
  Builder seventeen;
  seventeen.attachments(submit::kSetComputeAttachments, 17);
  seventeen.compute(0, 0);
  CHECK(refused(seventeen));
  Builder pad;
  pad.attachments(submit::kSetComputeAttachments, 1, 1, 0);
  pad.compute(0, 0);
  CHECK(refused(pad));
  Builder flags;
  flags.attachments(submit::kSetComputeAttachments, 1, 0, 2);
  flags.compute(0, 0);
  CHECK(refused(flags));
  Builder barrier_on_attachments;
  barrier_on_attachments.header(submit::kSetVertexAttachments, 0, 0, submit::kNoBarrier);
  barrier_on_attachments.render(0, 0);
  CHECK(refused(barrier_on_attachments));
  Builder ahead;   // waits for the first compute command of the submit before there is one
  ahead.compute(0, 1);
  CHECK(refused(ahead));
  Builder ahead_render;
  ahead_render.render(0, 0);
  ahead_render.compute(2, 0);
  CHECK(refused(ahead_render));
  Builder bad_render;
  bad_render.render(0, 0, 240, 1u << 5);   // an unknown render flag (10.14)
  CHECK(refused(bad_render));
  Builder bad_compute;
  bad_compute.compute(0, 0, 64, 1);   // compute flags must be 0 (10.15)
  CHECK(refused(bad_compute));
  Builder zero_size;
  zero_size.render(0, 0, 0);   // width 0
  CHECK(refused(zero_size));

  // Every truncation: a header cut short or a payload past the end is refused; a cut at a command boundary parses the commands before it.
  Builder vk;
  vk.render(0, 0);
  vk.attachments(submit::kSetComputeAttachments, 2);
  vk.compute(1, 0);
  const uint32_t boundaries[] = {248, 248 + 56, 248 + 56 + 72};
  for (uint32_t n = 0; n <= vk.bytes.size(); ++n) {
    const Status status = agx_parse_submit(ConstByteView(vk.bytes.data(), n), kLimits, &plan);
    const bool boundary = n == boundaries[0] || n == boundaries[1] || n == boundaries[2];
    CHECK((status == Status::Ok) == boundary);
  }
  // Every single-bit flip: either refused or a plan whose barriers name only commands already seen.
  uint32_t accepted = 0;
  for (uint32_t bit = 0; bit < vk.bytes.size() * 8; ++bit) {
    Builder f = vk;
    f.bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (agx_parse_submit(f.view(), kLimits, &plan) != Status::Ok) continue;
    ++accepted;
    uint32_t seen[2] = {};
    for (uint32_t i = 0; i < plan.count(); ++i) {
      for (uint32_t s = 0; s < 2; ++s) {
        const uint16_t b = plan[i].header.barrier(s);
        CHECK(b == submit::kNoBarrier || b <= seen[s]);
      }
      ++seen[plan[i].subqueue];
      CHECK(plan[i].index == seen[plan[i].subqueue]);
    }
  }
  CHECK(accepted > 0 && accepted < vk.bytes.size() * 8);
}

void test_events() {
  const AgxBarrierWait before_render{0xffffffa000000010ull, 0x500, 4};
  AgxSubmitEvents events(&before_render, nullptr);
  bool wait = true;
  AgxBarrierWait w;
  CHECK(events.resolve(submit::kSubqueueRender, submit::kNoBarrier, &wait, &w) == Status::Ok && !wait);
  CHECK(events.resolve(submit::kSubqueueRender, 0, &wait, &w) == Status::Ok && wait && w.value == 0x500 && w.slot == 4);
  CHECK(events.resolve(submit::kSubqueueCompute, 0, &wait, &w) == Status::Ok && !wait);   // no compute work yet
  CHECK(events.resolve(submit::kSubqueueCompute, 1, &wait, &w) == Status::Invalid);
  CHECK(events.push(submit::kSubqueueCompute, AgxBarrierWait{0xffffffa000000020ull, 0x700, 8}) == Status::Ok);
  CHECK(events.resolve(submit::kSubqueueCompute, 1, &wait, &w) == Status::Ok && wait && w.value == 0x700 && w.fw_stamp_gpu == 0xffffffa000000020ull);
  CHECK(events.resolve(submit::kSubqueueCompute, 2, &wait, &w) == Status::Invalid);
  CHECK(events.push(2, w) == Status::Invalid && events.resolve(2, 0, &wait, &w) == Status::Invalid);
  for (uint32_t i = 1; i < 64; ++i) CHECK(events.push(submit::kSubqueueCompute, AgxBarrierWait{0x10, i, 1}) == Status::Ok);
  CHECK(events.push(submit::kSubqueueCompute, w) == Status::Invalid && events.pushed(submit::kSubqueueCompute) == 64);
  CHECK(events.resolve(submit::kSubqueueCompute, 64, &wait, &w) == Status::Ok && w.value == 63);

  // The user Barrier (Agx.Firmware.md 13.1), the same on every layout.
  const fw::Combination combinations[] = {fw::Combination::G13_V12_3, fw::Combination::G14_V12_4, fw::Combination::G13_V13_5, fw::Combination::G14_V13_5,
                                          fw::Combination::G14X_V13_5};
  for (fw::Combination c : combinations) {
    uint8_t bytes[0x40];
    memset(bytes, 0xCC, sizeof(bytes));
    AgxFwView view(ByteView(bytes, sizeof(bytes)), fw::workqueue::Barrier::kLayout, c);
    CHECK(agx_write_user_barrier(view, AgxBarrierWait{0xffffffa000000020ull, 0x700, 8}, 0x900) == Status::Ok);
    CHECK(get<uint32_t>(bytes) == 4 && get<uint64_t>(bytes + 4) == 0xffffffa000000020ull && get<uint32_t>(bytes + 0xc) == 0x700 && get<uint32_t>(bytes + 0x10) == 8 &&
          get<uint32_t>(bytes + 0x14) == 0x900 && get<uint32_t>(bytes + 0x18) == 0xffffbbbb && get<uint32_t>(bytes + 0x1c) == 0 && get<uint32_t>(bytes + 0x20) == 1);
    AgxFwView again(ByteView(bytes, sizeof(bytes)), fw::workqueue::Barrier::kLayout, c);
    CHECK(agx_write_user_barrier(again, AgxBarrierWait{0x10, 1, event::kSlots}, 1) == Status::Invalid);
    CHECK(agx_write_user_barrier(again, AgxBarrierWait{0, 1, 3}, 1) == Status::Invalid);
    AgxFwView small(ByteView(bytes, 0x20), fw::workqueue::Barrier::kLayout, c);
    CHECK(agx_write_user_barrier(small, AgxBarrierWait{0x10, 1, 3}, 1) == Status::Invalid);
  }
}

AgxCommandHeader h(uint16_t type, uint16_t vdm, uint16_t cdm) {
  AgxCommandHeader x;
  x.type = type;
  x.vdm_barrier = vdm;
  x.cdm_barrier = cdm;
  return x;
}

void test_split() {
  // The Vulkan shape, five commands, chunks of two: [R(0,0) C(1,0)] [A R(1,1) C(2,1)] [C(2,2)].
  const AgxCommandHeader in[] = {h(submit::kRender, 0, 0), h(submit::kCompute, 1, 0), h(submit::kSetVertexAttachments, 0xFFFF, 0xFFFF),
                                 h(submit::kRender, 1, 1), h(submit::kCompute, 2, 1), h(submit::kCompute, 2, 2)};
  AgxCommandHeader out[6];
  AgxSubmitChunk chunks[3];
  uint32_t count = 0;
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(in, 6), 2, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Ok);
  CHECK(count == 3);
  CHECK(chunks[0].first == 0 && chunks[0].count == 2 && chunks[0].in_syncs && !chunks[0].out_syncs);
  CHECK(chunks[1].first == 2 && chunks[1].count == 3 && !chunks[1].in_syncs && !chunks[1].out_syncs);
  CHECK(chunks[2].first == 5 && chunks[2].count == 1 && !chunks[2].in_syncs && chunks[2].out_syncs);
  // Chunk 1 starts after 1 render and 1 compute: subtract them.
  CHECK(out[0].vdm_barrier == 0 && out[0].cdm_barrier == 0 && out[1].vdm_barrier == 1 && out[1].cdm_barrier == 0);
  CHECK(out[2].vdm_barrier == 0xFFFF && out[3].vdm_barrier == 0 && out[3].cdm_barrier == 0 && out[4].vdm_barrier == 1 && out[4].cdm_barrier == 0);
  // Chunk 2 after 2 renders and 2 computes.
  CHECK(out[5].vdm_barrier == 0 && out[5].cdm_barrier == 0);
  // The last chunk's first command's 0xFFFF become 0.
  const AgxCommandHeader gl[] = {h(submit::kCompute, 0, 0), h(submit::kRender, 0xFFFF, 1)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(gl, 2), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Ok);
  CHECK(count == 2 && out[0].cdm_barrier == 0 && out[1].vdm_barrier == 0 && out[1].cdm_barrier == 0);
  CHECK(chunks[0].in_syncs && !chunks[0].out_syncs && !chunks[1].in_syncs && chunks[1].out_syncs);
  // One chunk: nothing changes, both syncs on it.
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(gl, 2), 64, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Ok);
  CHECK(count == 1 && chunks[0].in_syncs && chunks[0].out_syncs && out[1].vdm_barrier == 0xFFFF && out[1].cdm_barrier == 1);
  // Middle chunks keep their 0xFFFF.
  const AgxCommandHeader three[] = {h(submit::kCompute, 0, 0), h(submit::kCompute, 0xFFFF, 0xFFFF), h(submit::kCompute, 0xFFFF, 0xFFFF)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(three, 3), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Ok);
  CHECK(count == 3 && out[1].vdm_barrier == 0xFFFF && out[1].cdm_barrier == 0xFFFF && out[2].vdm_barrier == 0 && out[2].cdm_barrier == 0);
  // Trailing attachment commands stay in the last chunk.
  const AgxCommandHeader trailing[] = {h(submit::kCompute, 0, 0), h(submit::kCompute, 0, 0), h(submit::kSetComputeAttachments, 0xFFFF, 0xFFFF)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(trailing, 3), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) ==
        Status::Invalid);   // barrier 0 in the second chunk is below the one compute command already submitted
  const AgxCommandHeader trailing2[] = {h(submit::kCompute, 0, 0), h(submit::kCompute, 0xFFFF, 1), h(submit::kSetComputeAttachments, 0xFFFF, 0xFFFF)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(trailing2, 3), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Ok);
  CHECK(count == 2 && chunks[1].first == 1 && chunks[1].count == 2 && out[1].cdm_barrier == 0 && out[1].vdm_barrier == 0);
  // Refusals.
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(gl, 2), 0, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Invalid);
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(gl, 2), 1, ArrayView<AgxCommandHeader>(out, 1), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Invalid);
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(gl, 2), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 1), &count) == Status::Invalid);
  const AgxCommandHeader none[] = {h(submit::kSetComputeAttachments, 0xFFFF, 0xFFFF)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(none, 1), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Invalid);
  const AgxCommandHeader unknown[] = {h(7, 0, 0)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(unknown, 1), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Invalid);
  const AgxCommandHeader beyond[] = {h(submit::kCompute, 0, 2)};
  CHECK(agx_split_submit(ArrayView<const AgxCommandHeader>(beyond, 1), 1, ArrayView<AgxCommandHeader>(out, 6), ArrayView<AgxSubmitChunk>(chunks, 3), &count) == Status::Invalid &&
        count == 0);
}

struct Listener final : IAgxSubmitListener {
  std::vector<std::pair<uint64_t, Status>> done;
  std::mutex lock;
  void finished(uint64_t id, Status error) override {
    std::lock_guard<std::mutex> g(lock);
    done.push_back({id, error});
  }
};

void test_tracker() {
  Listener listener;
  AgxSubmitTracker tracker(listener);
  uint64_t a = 0, b = 0;
  CHECK(tracker.open(7, 0, &a) == Status::Invalid);
  CHECK(tracker.open(7, 3, &a) == Status::Ok && tracker.open(8, 1, &b) == Status::Ok && tracker.in_flight() == 2);
  tracker.completed(a, Status::Ok);
  tracker.completed(a, Status::Canceled);   // the first error is the submit's
  CHECK(listener.done.empty());
  tracker.completed(b, Status::Ok);
  CHECK(listener.done.size() == 1 && listener.done[0] == std::make_pair(uint64_t{8}, Status::Ok));
  tracker.completed(a, Status::Io);
  CHECK(listener.done.size() == 2 && listener.done[1] == std::make_pair(uint64_t{7}, Status::Canceled) && tracker.in_flight() == 0);
  // Stale cookies (finished, wrong generation, out of range) are counted and ignored.
  tracker.completed(a, Status::Ok);
  tracker.completed(0xFFFFFFFF, Status::Ok);
  uint64_t c = 0;
  CHECK(tracker.open(9, 2, &c) == Status::Ok);
  tracker.completed(c ^ (uint64_t{1} << 32), Status::Ok);   // the same entry, another generation
  CHECK(tracker.stale() == 3 && listener.done.size() == 2);
  // Abandon: the commands that could not be queued.
  tracker.completed(c, Status::Ok);
  tracker.abandon(c, 5, Status::OutOfMemory);   // more than remain: clamped
  CHECK(listener.done.size() == 3 && listener.done[2] == std::make_pair(uint64_t{9}, Status::OutOfMemory));
  // A full table.
  std::vector<uint64_t> cookies(AgxSubmitTracker::kSubmits);
  for (uint32_t i = 0; i < AgxSubmitTracker::kSubmits; ++i) CHECK(tracker.open(100 + i, 1, &cookies[i]) == Status::Ok);
  uint64_t extra = 0;
  CHECK(tracker.open(1, 1, &extra) == Status::Busy);
  for (uint64_t k : cookies) tracker.completed(k, Status::Ok);
  CHECK(tracker.in_flight() == 0 && listener.done.size() == 3 + AgxSubmitTracker::kSubmits);
  // Errno mapping of 14.4.
  CHECK(status_errno(Status::TimedOut) == 110 && status_errno(Status::Io) == 5 && status_errno(Status::NoData) == 61 && status_errno(Status::Canceled) == 125 &&
        status_errno(Status::NoDevice) == 19);

  // Four threads open and complete submits at once; every submit finishes exactly once with its first error.
  Listener many;
  AgxSubmitTracker shared(many);
  constexpr uint32_t kPerThread = 2000;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&shared, t] {
      for (uint32_t i = 0; i < kPerThread; ++i) {
        uint64_t cookie = 0;
        const uint64_t id = uint64_t{t} << 32 | i;
        while (shared.open(id, 3, &cookie) != Status::Ok) std::this_thread::yield();
        shared.completed(cookie, Status::Ok);
        shared.completed(cookie, i % 3 == 0 ? Status::TimedOut : Status::Ok);
        shared.completed(cookie, Status::Io);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(many.done.size() == 4 * kPerThread && shared.in_flight() == 0 && shared.stale() == 0);
  std::vector<uint8_t> seen(4 * kPerThread, 0);
  for (const auto& [id, error] : many.done) {
    const uint32_t t = static_cast<uint32_t>(id >> 32), i = static_cast<uint32_t>(id);
    CHECK(t < 4 && i < kPerThread);
    if (t >= 4 || i >= kPerThread) continue;
    ++seen[t * kPerThread + i];
    CHECK(error == (i % 3 == 0 ? Status::TimedOut : Status::Io));
  }
  for (uint8_t s : seen) CHECK(s == 1);
}

}  // namespace

int main() {
  test_parse_shapes();
  test_parse_refusals();
  test_events();
  test_split();
  test_tracker();
  if (g_failed != 0) {
    printf("AgxSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxSubmitTest: all passed\n");
  return 0;
}
