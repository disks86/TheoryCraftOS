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

// The 3D device's memory and batches (IntelXe2RenderQueue over IntelXe2XeBackend; docs/Hardware/Intel/Xe2Xe3.md 9.3, 9.5, 10.6, 11.6)
// against the rig of FakeIntelXe2XeRig.hpp. Checks: the VM, the render queue and the batch object; allocations (system memory only,
// zeroed, page-rounded, 64 KiB / 2 MiB aligned addresses, the requested alignment, the PAT index, the chunks the kernel sees and the
// page walker's translation of every page to them); every refusal (not ready, sizes, alignments, a used Xe2GpuMemory, address space
// used up, out of memory at the object and at the bind, kernel_chunks of objects it must not hand out); release (unmapped, scratch
// behind it); batches (the copy the render engine starts, MI_BATCH_BUFFER_END, the prefetch padding mapped behind it, a batch that is
// too long); a hang (the job fails, the banned queue is replaced before the next batch); a job that does not end in time (killed and
// replaced).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <vector>

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

#include "FakeIntelXe2XeRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"

using namespace xe2rig;
namespace im = hardware::intel_mem;
namespace ux = hardware::intel_mem::uapi_xe;

namespace {

constexpr uint64_t kMegabyte = uint64_t{1} << 20;

Xe2RenderQueueConfig config(uint32_t batch_dwords = 1024, uint64_t timeout_us = kXe2RenderJobTimeoutUs) {
  Xe2RenderQueueConfig c;
  c.pat_index = 4;   // 9.5: the write-back index of version 20
  c.batch_dwords = batch_dwords;
  c.job_timeout_us = timeout_us;
  c.poll_backend = true;
  return c;
}

// Every page of `m` maps to the host bytes of its chunk.
bool mapped_to_chunks(Rig& r, uint64_t vm, const Xe2GpuMemory& m, uint16_t* pat_seen = nullptr) {
  for (uint64_t offset = 0; offset < m.bytes; offset += 4096) {
    const Xe2Walk w = r.walk(vm, m.gpu + offset);
    if (w.kind != Xe2Walk::Page) return false;
    ByteView v;
    if (!m.view(offset, 4096, &v)) return false;
    if (w.physical != reinterpret_cast<uint64_t>(v.data())) return false;   // the walker's address includes the offset in the page
    if (pat_seen) *pat_seen = pte_pat_index(w.entry, static_cast<uint32_t>(w.level));
  }
  return true;
}

void test_initialize_and_allocate() {
  Rig r;
  IntelXe2RenderQueue q(r.arena, *r.be, r.time, config());
  Xe2GpuMemory m(r.arena);
  CHECK(q.allocate(4096, 4096, m) == Xe2RenderStatus::NotReady);
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::NotReady);
  CHECK(!q.ready() && q.initialize() == Xe2RenderStatus::Ok && q.ready() && q.initialize() == Xe2RenderStatus::Ok);
  CHECK(q.vm_token() != 0 && q.queue_token() != 0);
  // The batch object: 1025 dwords rounded to a page, plus the 4096 bytes of padding, mapped from 4 GiB.
  CHECK(q.batch_address() == kXe2RenderVaBase);
  {
    IntelXe2XeBackend::VmInfo info;
    CHECK(r.be->vm_info(q.vm_token(), &info));
    CHECK(r.walk(q.vm_token(), q.batch_address() + 8192 - 4).kind == Xe2Walk::Page);
  }
  // A small allocation: page-rounded, zeroed, 64 KiB aligned, one chunk, mapped to it with the write-back PAT index.
  CHECK(q.allocate(100, 4, m) == Xe2RenderStatus::Ok);
  CHECK(m.valid() && m.bytes == 4096 && m.gpu % (64 * 1024) == 0 && m.gpu > q.batch_address() && m.chunks.count() == 1);
  ByteView v;
  CHECK(m.view(0, 4096, &v));
  bool zero = true;
  for (uint64_t i = 0; i < v.size(); ++i) zero = zero && v[i] == 0;
  CHECK(zero);
  uint16_t pat = 0xFF;
  CHECK(mapped_to_chunks(r, q.vm_token(), m, &pat) && pat == 4);
  // The views refuse what is outside, empty or not 4-byte aligned for dwords.
  CHECK(!m.view(4096, 1, &v) && !m.view(0, 0, &v) && !m.view(4095, 2, &v) && !m.view(UINT64_MAX, 2, &v));
  ArrayView<uint32_t> dw;
  CHECK(m.dwords(0, 1024, &dw) && dw.size() == 1024 && !m.dwords(0, 1025, &dw) && !m.dwords(2, 1, &dw) &&
        !m.dwords(0, UINT64_MAX / 2, &dw));
  dw[7] = 0x12345678;
  m.clean();
  m.invalidate();
  CHECK(dw[7] == 0x12345678);
  // A used Xe2GpuMemory, sizes and alignments.
  CHECK(q.allocate(4096, 4096, m) == Xe2RenderStatus::Invalid);
  Xe2GpuMemory n(r.arena);
  CHECK(q.allocate(0, 4096, n) == Xe2RenderStatus::Invalid && q.allocate(4096, 0, n) == Xe2RenderStatus::Invalid &&
        q.allocate(4096, 3, n) == Xe2RenderStatus::Invalid && q.allocate(uint64_t{1} << 48, 4096, n) == Xe2RenderStatus::Invalid &&
        q.allocate(4096, uint64_t{1} << 48, n) == Xe2RenderStatus::Invalid && !n.valid());
  // A requested alignment above 64 KiB.
  CHECK(q.allocate(4096, 1 << 20, n) == Xe2RenderStatus::Ok && n.gpu % (1 << 20) == 0 && n.gpu > m.gpu);
  q.release(n);
  CHECK(!n.valid() && n.chunks.count() == 0);
  // A large one: 2 MiB aligned, two chunks; a view across the chunk border is refused, one in each is served.
  Xe2GpuMemory big(r.arena);
  CHECK(q.allocate(3 * kMegabyte, 4096, big) == Xe2RenderStatus::Ok);
  CHECK(big.bytes == 3 * kMegabyte && big.gpu % (2 * kMegabyte) == 0 && big.chunks.count() == 2);
  CHECK(!big.view(2 * kMegabyte - 4, 8, &v) && big.view(2 * kMegabyte - 4, 4, &v) && big.view(2 * kMegabyte, 4, &v));
  CHECK(mapped_to_chunks(r, q.vm_token(), big));
  // Release: unmapped (the scratch page behind it), the object gone.
  const uint64_t gpu = big.gpu, object = big.object;
  q.release(big);
  q.release(big);   // nothing for an empty one
  const Xe2Walk after = r.walk(q.vm_token(), gpu);
  CHECK(after.kind == Xe2Walk::Null || after.kind == Xe2Walk::Fault);
  IntelXe2XeBackend::ObjectInfo info;
  CHECK(!r.be->object_info(object, &info));
  q.release(m);
}

void test_kernel_chunks() {
  Rig r;
  List<ByteView> views(r.arena);
  CHECK(!r.be->kernel_chunks(12345, views) && views.count() == 0);
  im::XeObjectDesc d;
  d.size = 64 * 1024;
  d.placement = 1;
  d.cpu_caching = ux::kDrmXeGemCpuCachingWb;
  uint64_t a = 0;
  CHECK(r.be->create_object(d, &a) == 0);
  CHECK(r.be->kernel_chunks(a, views) && views.count() == 1 && views[0].size() == 64 * 1024);
  // A purgeable object, and one with deferred backing, are refused.
  r.be->set_purgeable(a, true);
  CHECK(!r.be->kernel_chunks(a, views) && views.count() == 0);
  r.be->set_purgeable(a, false);
  CHECK(r.be->kernel_chunks(a, views));
  d.flags = ux::kDrmXeGemCreateFlagDeferBacking;
  uint64_t b = 0;
  CHECK(r.be->create_object(d, &b) == 0 && !r.be->kernel_chunks(b, views));
  r.be->destroy_object(a);
  r.be->destroy_object(b);
  CHECK(!r.be->kernel_chunks(a, views));
}

void test_batches() {
  Rig r;
  IntelXe2RenderQueue q(r.arena, *r.be, r.time, config(64));
  CHECK(q.initialize() == Xe2RenderStatus::Ok);
  std::vector<std::vector<uint32_t>> seen;
  // The hook runs under the backend's lock (submit calls the engine): the root is read before, the walk goes to the tables directly.
  const uint64_t root = r.root(q.vm_token());
  r.primary.engine.on_ppgtt_batch = [&](uint64_t address) {
    std::vector<uint32_t> words;
    for (uint64_t i = 0; i < 80; ++i) {
      const Xe2Walk w = xe2_walk(r.arena, root, address + i * 4);
      if (w.kind != Xe2Walk::Page) break;
      uint32_t value = 0;
      memcpy(&value, reinterpret_cast<const void*>(w.physical), 4);
      words.push_back(value);
      if (value == kMiBatchBufferEnd) break;
    }
    seen.push_back(words);
  };
  const uint32_t commands[] = {0x7A000004, 1, 2, 3, 4, 0};   // a PIPE_CONTROL, a NOOP
  CHECK(q.run(ArrayView<const uint32_t>(commands, 6)) == Xe2RenderStatus::Ok);
  CHECK(seen.size() == 1 && seen[0].size() == 7 && seen[0][0] == 0x7A000004 && seen[0][5] == 0 && seen[0][6] == kMiBatchBufferEnd);
  CHECK(q.batches_run() == 1);
  // The batch area ends with the 4096 bytes of padding mapped behind it (11.6).
  CHECK(r.walk(q.vm_token(), q.batch_address() + 4096 + 4096 - 4).kind == Xe2Walk::Page);
  // An empty batch is MI_BATCH_BUFFER_END alone; one of the longest length runs; a longer one is refused.
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::Ok && seen.size() == 2 && seen[1].size() == 1);
  std::vector<uint32_t> longest(64, 0);
  CHECK(q.run(ArrayView<const uint32_t>(longest.data(), 64)) == Xe2RenderStatus::Ok && seen.size() == 3 && seen[2].size() == 65);
  longest.push_back(0);
  CHECK(q.run(ArrayView<const uint32_t>(longest.data(), 65)) == Xe2RenderStatus::Invalid && seen.size() == 3);
  r.primary.engine.on_ppgtt_batch = nullptr;
}

void test_hang_replaces_queue() {
  Rig r(Part(), 2000);   // the submission backend's job timeout: 2 ms
  IntelXe2RenderQueue q(r.arena, *r.be, r.time, config());
  CHECK(q.initialize() == Xe2RenderStatus::Ok);
  const uint64_t first = q.queue_token();
  r.primary.engine.hang_batch = q.batch_address();
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::Failed);
  CHECK(r.be->queue_status(first).banned);
  r.primary.engine.hang_batch = 0;
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::Ok);
  CHECK(q.queues_replaced() == 1 && q.queue_token() != first);
}

void test_timeout_kills_queue() {
  Rig r;
  IntelXe2RenderQueue q(r.arena, *r.be, r.time, config(1024, 1000));   // 1 ms, below the backend's job timeout
  CHECK(q.initialize() == Xe2RenderStatus::Ok);
  const uint64_t first = q.queue_token();
  r.primary.engine.hang_batch = q.batch_address();
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::TimedOut);
  r.primary.engine.hang_batch = 0;
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::Ok);
  CHECK(q.queues_replaced() == 1 && q.queue_token() != first);
}

void test_out_of_memory() {
  // An arena too small for the batch object: initialize fails and gives back what it made.
  for (uint64_t arena : {uint64_t{4} << 20, uint64_t{6} << 20, uint64_t{8} << 20}) {
    Rig r(Part(), kXe2JobTimeoutUs, arena);
    IntelXe2RenderQueue q(r.arena, *r.be, r.time, config(1u << 20));   // a 4 MiB batch object
    const Xe2RenderStatus s = q.initialize();
    CHECK(s == Xe2RenderStatus::OutOfMemory && !q.ready() && q.vm_token() == 0);
  }
  // Allocations until the arena is full: the failing one leaves nothing behind, and the earlier ones still work.
  Rig r(Part(), kXe2JobTimeoutUs, uint64_t{24} << 20);
  IntelXe2RenderQueue q(r.arena, *r.be, r.time, config());
  CHECK(q.initialize() == Xe2RenderStatus::Ok);
  std::deque<Xe2GpuMemory> held;
  Xe2RenderStatus s = Xe2RenderStatus::Ok;
  for (int i = 0; i < 64 && s == Xe2RenderStatus::Ok; ++i) {
    held.emplace_back(r.arena);
    s = q.allocate(2 * kMegabyte, 4096, held.back());
  }
  CHECK(s == Xe2RenderStatus::OutOfMemory && held.size() > 1);
  CHECK(!held.back().valid() && held.back().chunks.count() == 0);
  CHECK(q.run(ArrayView<const uint32_t>()) == Xe2RenderStatus::Ok);
  for (Xe2GpuMemory& m : held) q.release(m);
  Xe2GpuMemory again(r.arena);
  CHECK(q.allocate(2 * kMegabyte, 4096, again) == Xe2RenderStatus::Ok);
  q.release(again);
}

void test_names() {
  CHECK(strcmp(xe2_render_status_name(Xe2RenderStatus::Ok), "ok") == 0);
  CHECK(strcmp(xe2_render_status_name(Xe2RenderStatus::TimedOut), "timed out") == 0);
  CHECK(strcmp(xe2_render_status_name(static_cast<Xe2RenderStatus>(99)), "?") == 0);
}

}  // namespace

int main() {
  test_initialize_and_allocate();
  test_kernel_chunks();
  test_batches();
  test_hang_replaces_queue();
  test_timeout_kills_queue();
  test_out_of_memory();
  test_names();
  if (g_failed) {
    printf("IntelXe2RenderQueueTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXe2RenderQueueTest: all passed\n");
  return 0;
}
