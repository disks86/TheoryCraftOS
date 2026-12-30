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

// Host test of the queue the Navi 4x 3D device runs on (AmdNavi4xGdRingQueue; docs/Hardware/AMD/Navi4x.md 9.2, 10.2, 11.2; status item
// H7c-2), against the unit's GART and the fake command processor that reads the kernel graphics ring through it:
// - memory: chunked blocks (alignment, zeroed on reuse, CPU view and GART mapping the same bytes), a dedicated CPU-visible block in one
//   DMA buffer, the 10.5 MiB geometry-ring buffer of four shader engines in 2 MiB pieces mapped back to back, everything 64 KiB aligned
//   and inside the shader window; every refusal; allocation failure at every point and a full GART with nothing kept;
// - runs: the 10.2 frame (CONTEXT_CONTROL with the context switch only when another job ran in between, ACQUIRE_MEM with the kernel's
//   GCR word, FRAME_CONTROL around the IB, the fence), the IB executed; refused IBs; a stopped engine (lost: nothing handed out or freed,
//   all back in the destructor); a fence completed as failed by a ring reset; a full ring that drains;
// - the graphics ring shared with a CS scheduler ring: its next job switches context after a kernel job, and with two threads (one
//   running IBs, one emitting CS jobs that pipeline-sync on the previous fence) every wait the CP meets is satisfied.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xCp.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"

using namespace hardware::amd_navi4x;
namespace amd_core = hardware::amd_core;
namespace g10 = hardware::amd_core::packet::pm4_gfx10;
using drivertest::DmaArena;
using drivertest::FakeNavi4xCpEngine;
using drivertest::FakeNavi4xGartView;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;
constexpr uint64_t kTimeoutUs = 2000;
constexpr uint32_t kContextNoSwitch = 0x80000000u;
constexpr uint32_t kContextSwitch = 0x80000000u | 0x00008001u | 0x01000000u | 0x00010002u;

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory;
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  AmdNavi4xWriteback writeback;
  FakeNavi4xGartView gart{memory};
  uint64_t baseline = 0, gart_baseline = 0;

  Rig() : memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false), writeback(arena, memory.gart()) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
    CHECK(writeback.initialize() == CpStatus::kOk);
    const HubRegisters& h = hub_registers(Hub::kGfx);
    for (uint32_t engine = 0; engine <= kCpuFlushEngine; ++engine) gpu.regs.poke(gpu.at(engine_register(h, h.inv_ack0, engine)), 0xFFFF);
  }
  CpRingContext context() {
    CpRingContext c;
    c.mmio = &gpu.mmio;
    c.core = &core;
    c.allocator = &arena;
    c.gart = &memory.gart();
    c.writeback = writeback.get();
    c.doorbells = &doorbells;
    return c;
  }
};

// The graphics ring with its engine, and the counts the queue must give back to.
struct RingRig {
  Rig rig;
  AmdNavi4xCpRing ring{rig.context(), CpRingKind::kGfx, doorbell::kGfxRing0};
  FakeNavi4xCpEngine engine{rig.gpu, rig.gart, [this] { return ring.ring_words(); }, [this] { return ring.rptr_address(); }};
  uint64_t live = 0, gart_pages = 0;
  RingRig() {
    rig.doorbells.define(doorbell::byte_offset(doorbell::kGfxRing0)).width(8).on_write([this](uint64_t v) { engine.rang(v); });
    CHECK(ring.initialize(4096) == CpStatus::kOk);
    live = rig.arena.live_device_allocations();
    gart_pages = rig.memory.gart().pages_in_use();
  }
};

// GART entry of the page holding `gpu`, as a host address.
uint64_t host_of(Rig& rig, uint64_t gpu) {
  const uint64_t page = (gpu - rig.memory.plan().mc.gart_start) / 4096;
  return (rig.memory.gart().entry(page) & AmdNavi4xPageFormat::kAddressMask) + (gpu & 4095);
}

// An IB of `words` (padded to 256) in `block`: WRITE_DATA of `value` to `target`, then NOPs.
uint32_t write_ib(const GdMemory& block, uint64_t target, uint32_t value) {
  ArrayView<uint32_t> words(reinterpret_cast<uint32_t*>(block.cpu.data()), 256);
  amd_core::AmdCorePm4Writer w(words, amd_core::CpGeneration::kGfx12);
  w.write_memory(target, ArrayView<const uint32_t>(&value, 1));
  for (uint32_t i = w.written(); i < 256; ++i) words[i] = amd_core::pm4::kPaddingNop;
  CHECK(w.ok());
  return 256;
}

// The packets of the ring from dword `from` to `to` (no wrap): CONTEXT_CONTROL first-body words in order, and the opcodes.
struct RingScan {
  std::vector<uint32_t> context_controls;
  std::vector<uint8_t> opcodes;
  std::vector<uint32_t> acquire_gcr;
};
RingScan scan(AmdNavi4xCpRing& ring, uint32_t from, uint32_t to) {
  RingScan out;
  ArrayView<uint32_t> w = ring.ring_words();
  for (uint32_t at = from; at < to;) {
    const uint32_t header = w[at];
    const uint32_t count = (header >> 16) & 0x3FFF;
    const uint8_t opcode = static_cast<uint8_t>(header >> 8);
    if (opcode == g10::nop::kOpcode && count == 0x3FFF) {
      ++at;
      continue;
    }
    if (opcode != g10::nop::kOpcode) out.opcodes.push_back(opcode);
    if (opcode == g10::context_control::kOpcode) out.context_controls.push_back(w[at + 1]);
    if (opcode == job::kOpAcquireMem) out.acquire_gcr.push_back(w[at + 7]);
    at += count + 2;
  }
  return out;
}

// --- memory ---------------------------------------------------------------------------------------------------------------------------
void test_memory() {
  RingRig r;
  {
    AmdNavi4xGdRingQueue q(r.rig.arena, r.rig.memory.gart(), r.ring, r.rig.gpu.time, kTimeoutUs);
    const uint64_t window = q.shader_window();
    CHECK((window & 0xFFFFFFFFull) == 0 && window == (r.rig.memory.plan().mc.gart_start & ~0xFFFFFFFFull));
    // Refusals: nothing allocated.
    GdMemory m;
    CHECK(!q.allocate(0, 256, &m) && q.last_status() == GdQueueStatus::kBadRequest);
    CHECK(!q.allocate(64, 0, &m) && !q.allocate(64, 3 * 256, &m) && !q.allocate(64, 128 << 10, &m));
    CHECK(!q.allocate(kGdMaxCpuBlock + 1, 256, &m) && !q.allocate_device(kGdPieceBytes * kGdMaxPieces + 1, 256, &m));
    CHECK(q.chunks() == 0 && q.dedicated() == 0 && !m.valid() && r.rig.arena.live_device_allocations() == r.live);

    // Small blocks share one chunk; each aligned as asked (256 at least), zeroed, the CPU view and the GART the same bytes.
    GdMemory a, b, c;
    CHECK(q.allocate(100, 4, &a) && q.allocate(5000, 4096, &b) && q.allocate(64, 65536, &c));
    CHECK(q.chunks() == 1 && q.blocks() == 3 && a.bytes == 100 && a.cpu.size() == 100);
    CHECK((a.gpu & 255) == 0 && (b.gpu & 4095) == 0 && (c.gpu & 65535) == 0);
    CHECK(gd_in_window(a.gpu, a.bytes, window) && gd_in_window(c.gpu, c.bytes, window));
    for (const GdMemory* x : {&a, &b, &c}) {
      bool zero = true;
      for (uint8_t byte : x->cpu) zero &= byte == 0;
      CHECK(zero);
      CHECK(host_of(r.rig, x->gpu) == reinterpret_cast<uint64_t>(x->cpu.data()));
    }
    CHECK(host_of(r.rig, b.gpu + 4096) == reinterpret_cast<uint64_t>(b.cpu.data()) + 4096);
    // A range given back and taken again comes back zeroed.
    b.cpu.fill(0xEE);
    const uint64_t b_gpu = b.gpu;
    q.release(b);
    CHECK(!b.valid() && q.blocks() == 2);
    CHECK(q.allocate(5000, 4096, &b) && b.gpu == b_gpu && b.cpu[0] == 0 && b.cpu[4999] == 0);
    // A release of something never handed out is counted and changes nothing.
    GdMemory stranger{ByteView(), a.gpu + 16, 4};
    q.release(stranger);
    GdMemory far{ByteView(), 0x1234000, 4};
    q.release(far);
    CHECK(q.unknown_releases() == 2 && q.blocks() == 3);

    // A dedicated CPU-visible block (6 MiB): one DMA buffer, the GART pages in order, 64 KiB aligned.
    GdMemory big;
    CHECK(q.allocate(6ull << 20, 256, &big) && q.dedicated() == 1 && big.cpu.size() == (6ull << 20) && (big.gpu & 65535) == 0);
    bool contiguous = true;
    for (uint64_t page = 0; page < (6ull << 20) / 4096; ++page) {
      contiguous &= host_of(r.rig, big.gpu + page * 4096) == reinterpret_cast<uint64_t>(big.cpu.data()) + page * 4096;
    }
    CHECK(contiguous);

    // The geometry rings of four shader engines (11.2): about 10.5 MiB of GPU-only memory in 2 MiB pieces, back to back.
    const Optional<gd::GeometryRingLayout> layout = gd::geometry_ring_layout(4);
    CHECK(layout.has_value() && layout.value().total_bytes > (10ull << 20) && layout.value().total_bytes < (11ull << 20));
    GdMemory rings;
    CHECK(q.allocate_device(layout.value().total_bytes, gd::kRing64K, &rings));
    CHECK(rings.cpu.empty() && rings.bytes == layout.value().total_bytes && (rings.gpu & 65535) == 0 && q.dedicated() == 2);
    CHECK(gd_in_window(rings.gpu, rings.bytes, window));
    uint32_t breaks = 0;
    bool mapped = true;
    for (uint64_t page = 0; page < (rings.bytes + 4095) / 4096; ++page) {
      mapped &= host_of(r.rig, rings.gpu + page * 4096) != (rings.gpu & 4095);
      if (page > 0) breaks += host_of(r.rig, rings.gpu + page * 4096) != host_of(r.rig, rings.gpu + (page - 1) * 4096) + 4096;
    }
    CHECK(mapped && breaks <= 5);   // six pieces at most: the pages of each piece in order
    RingScan none = scan(r.ring, 0, 0);
    CHECK(none.opcodes.empty());
    // The registers of 11.2 accept the buffer (64 KiB aligned, inside the window).
    gd::RegList regs(r.rig.arena);
    CHECK(gd::geometry_ring_registers(layout.value(), rings.gpu, regs) && regs.ok());
    // A small GPU-only block has a run of its own and no CPU view; an IB there is refused.
    GdMemory small_device;
    CHECK(q.allocate_device(4096, 256, &small_device) && small_device.cpu.empty() && q.chunks() == 1 && q.dedicated() == 3);
    CHECK((small_device.gpu & 65535) == 0 && host_of(r.rig, small_device.gpu) != 0);
    CHECK(!q.run(small_device.gpu, 256) && q.last_status() == GdQueueStatus::kBadRequest);

    for (GdMemory* x : {&a, &b, &c, &big, &rings, &small_device}) q.release(*x);
    CHECK(q.chunks() == 0 && q.dedicated() == 0 && q.blocks() == 0);
    CHECK(r.rig.arena.live_device_allocations() == r.live && r.rig.memory.gart().pages_in_use() == r.gart_pages);

    // Allocation failure at every point of each form: false, nothing kept.
    struct Form {
      uint64_t bytes;
      bool device;
    };
    for (const Form f : {Form{4096, false}, Form{3ull << 20, false}, Form{layout.value().total_bytes, true}}) {
      for (uint32_t n = 0; n < 8; ++n) {
        r.rig.arena.fail_after(n, true);
        GdMemory x;
        const bool ok = f.device ? q.allocate_device(f.bytes, 65536, &x) : q.allocate(f.bytes, 65536, &x);
        r.rig.arena.clear_failures();
        if (ok) {
          q.release(x);
        } else {
          CHECK(q.last_status() == GdQueueStatus::kNoMemory && !x.valid());
        }
        CHECK(q.blocks() == 0 && r.rig.arena.live_device_allocations() == r.live && r.rig.memory.gart().pages_in_use() == r.gart_pages);
      }
    }
    // A full GART: kNoMemory, the DMA memory given back.
    Optional<uint64_t> all;
    for (uint64_t n = r.rig.memory.gart().pages() - r.gart_pages; n > 0 && !all.has_value(); --n) all = r.rig.memory.gart().allocate(n);
    CHECK(all.has_value());
    GdMemory x;
    CHECK(!q.allocate(64, 256, &x) && q.last_status() == GdQueueStatus::kNoMemory);
    CHECK(!q.allocate_device(layout.value().total_bytes, 65536, &x) && r.rig.arena.live_device_allocations() == r.live);
    CHECK(r.rig.memory.gart().release(all.value()));
    // The block records run out: kNoMemory.
    std::vector<GdMemory> held;
    for (uint32_t i = 0; i < kGdMaxDedicated; ++i) {
      GdMemory d;
      CHECK(q.allocate(kGdChunkedMax + 1, 256, &d));
      held.push_back(d);
    }
    CHECK(!q.allocate(kGdChunkedMax + 1, 256, &x) && q.last_status() == GdQueueStatus::kNoMemory);
    for (GdMemory& d : held) q.release(d);
    // The window rule itself.
    CHECK(gd_in_window(4ull << 30, 4ull << 30, 4ull << 30) && !gd_in_window(4ull << 30, (4ull << 30) + 1, 4ull << 30));
    CHECK(!gd_in_window((8ull << 30) - 4096, 8192, 4ull << 30) && !gd_in_window(4096, 4096, 4ull << 30) && !gd_in_window(4ull << 30, 0, 4ull << 30));
    CHECK(!gd_in_window(UINT64_MAX - 10, 100, 0xFFFFFFFF00000000ull));
  }
  CHECK(r.rig.arena.live_device_allocations() == r.live && r.rig.memory.gart().pages_in_use() == r.gart_pages);
  CHECK(r.engine.errors.empty());
}

// --- runs -----------------------------------------------------------------------------------------------------------------------------
void test_run() {
  RingRig r;
  {
    AmdNavi4xGdRingQueue q(r.rig.arena, r.rig.memory.gart(), r.ring, r.rig.gpu.time, kTimeoutUs);
    GdMemory ib, data;
    CHECK(q.allocate(1024, 256, &ib) && q.allocate(256, 256, &data));
    const uint32_t* target = reinterpret_cast<const uint32_t*>(data.cpu.data());
    CHECK(q.run(ib.gpu, write_ib(ib, data.gpu, 0x11223344)) && target[0] == 0x11223344 && q.runs() == 1);
    CHECK(r.ring.kernel_jobs() == 1 && q.last_status() == GdQueueStatus::kOk && r.engine.errors.empty());
    CHECK(q.run(ib.gpu, write_ib(ib, data.gpu + 4, 0x55667788)) && target[1] == 0x55667788 && r.ring.kernel_jobs() == 2);
    // The frame: CONTEXT_CONTROL (the first run switches, the second follows itself and does not), ACQUIRE_MEM with the GCR word,
    // FRAME_CONTROL start and end around the IB, the fence.
    const RingScan s = scan(r.ring, 0, 512);
    const std::vector<uint8_t> frame = {g10::context_control::kOpcode, job::kOpAcquireMem, g10::frame_control::kOpcode,
                                        g10::indirect_buffer::kOpcode, g10::frame_control::kOpcode, g10::release_mem::kOpcode};
    std::vector<uint8_t> two = frame;
    two.insert(two.end(), frame.begin(), frame.end());
    CHECK(s.opcodes == two);
    CHECK(s.context_controls == std::vector<uint32_t>({kContextSwitch, kContextNoSwitch}));
    CHECK(s.acquire_gcr == std::vector<uint32_t>({job::kAcquireGcr, job::kAcquireGcr}));
    CHECK(r.engine.frame_controls.size() == 4);
    CHECK(AmdNavi4xGdRingQueue::frame_words() == job::kContextControlWords + job::kAcquireMemWords + 2 * job::kFrameControlWords + job::kIbWords);
    // Another job on the ring between two runs: the next run switches context.
    CHECK(r.ring.ib_test() == CpStatus::kOk);
    CHECK(q.run(ib.gpu, write_ib(ib, data.gpu, 1)) && target[0] == 1);
    const RingScan s3 = scan(r.ring, 768, 1024);
    CHECK(s3.context_controls == std::vector<uint32_t>({kContextSwitch}));

    // Refused IBs: misaligned, a size not on the 256-dword granule, too long, outside every block, running past its block.
    CHECK(!q.run(ib.gpu + 4, 256) && q.last_status() == GdQueueStatus::kBadRequest);
    CHECK(!q.run(ib.gpu, 0) && !q.run(ib.gpu, 255) && !q.run(ib.gpu, 0x100000));
    CHECK(!q.run(0x0000000100000000ull, 256) && !q.run(ib.gpu, 512) && !q.run(data.gpu, 256));
    CHECK(q.runs() == 3 && r.ring.kernel_jobs() == 3);

    // A fence completed as failed (a ring reset while the run waits): that run fails, the queue goes on.
    r.engine.running = false;
    r.rig.gpu.time.at(100, [&] { r.ring.force_completion(); });
    CHECK(!q.run(ib.gpu, write_ib(ib, data.gpu, 2)) && q.last_status() == GdQueueStatus::kFailed && !q.lost());
    r.engine.skip_to(r.ring.ring()->write_pointer());   // the reset took the job off the engine
    CHECK(q.run(ib.gpu, write_ib(ib, data.gpu, 3)) && target[0] == 3);

    // A full ring that drains while the run waits for room.
    r.engine.running = false;
    for (int i = 0; i < 64; ++i) {
      const CpStatus st = r.ring.submit(16, [](amd_core::AmdCorePm4Writer& w) { w.nop(4); });
      if (st == CpStatus::kFull) break;
      CHECK(st == CpStatus::kOk);
    }
    r.rig.gpu.time.at(50, [&] { r.engine.resume(); });
    CHECK(q.run(ib.gpu, write_ib(ib, data.gpu, 4)) && target[0] == 4);
    // And one that never drains: kFull after the time-out, nothing published.
    r.engine.running = false;
    for (int i = 0; i < 64; ++i) {
      if (r.ring.submit(16, [](amd_core::AmdCorePm4Writer& w) { w.nop(4); }) == CpStatus::kFull) break;
    }
    const uint64_t jobs = r.ring.kernel_jobs();
    CHECK(!q.run(ib.gpu, write_ib(ib, data.gpu, 5)) && q.last_status() == GdQueueStatus::kFull && r.ring.kernel_jobs() == jobs);
    CHECK(!q.lost() && q.cp_status() == CpStatus::kFull);
    r.engine.resume();

    // A stopped engine: the fence never comes, the queue is lost; release() keeps the blocks, nothing is handed out or run.
    r.engine.running = false;
    CHECK(!q.run(ib.gpu, write_ib(ib, data.gpu, 6)) && q.last_status() == GdQueueStatus::kTimedOut && q.lost());
    const uint32_t held = q.blocks();
    q.release(data);
    CHECK(!data.valid() && q.blocks() == held);
    GdMemory x;
    CHECK(!q.allocate(64, 256, &x) && q.last_status() == GdQueueStatus::kLost);
    CHECK(!q.allocate_device(64, 256, &x) && !q.run(ib.gpu, 256) && q.last_status() == GdQueueStatus::kLost);
  }
  // The destructor gave everything back.
  CHECK(r.rig.arena.live_device_allocations() == r.live && r.rig.memory.gart().pages_in_use() == r.gart_pages);
  for (const std::string& e : r.engine.errors) printf("  engine: %s\n", e.c_str());
  CHECK(r.engine.errors.empty());
  // A ring that was never initialised: kSubmit (kNotReady).
  Rig rig;
  AmdNavi4xCpRing cold(rig.context(), CpRingKind::kGfx, doorbell::kGfxRing0);
  AmdNavi4xGdRingQueue q(rig.arena, rig.memory.gart(), cold, rig.gpu.time, kTimeoutUs);
  GdMemory ib;
  CHECK(q.allocate(1024, 256, &ib));
  CHECK(!q.run(ib.gpu, 256) && q.last_status() == GdQueueStatus::kSubmit && q.cp_status() == CpStatus::kNotReady);
  CHECK(gd_queue_status_name(GdQueueStatus::kLost) != gd_queue_status_name(GdQueueStatus::kOk));
}

// --- the ring shared with a CS scheduler ring ------------------------------------------------------------------------------------------
struct Device final : IAmdNavi4xJobDevice {
  uint32_t gpu_reset_counter() override { return 0; }
  uint32_t vram_lost_counter() override { return 0; }
};

uint64_t make_job(amd_core::AmdCoreCsJobs& jobs, uint64_t ib, bool sync) {
  amd_core::AmdCsJob* job = jobs.create();
  CHECK(job != nullptr);
  if (!job) return 0;
  CHECK(job->ibs.push_back(amd_core::AmdCsIb{ib, 256, 0}));
  job->vm.owner = 1;
  job->vm.pd_address = 0x0000000200000001ull;
  job->vm.pasid = 0x101;
  job->pipeline_sync = sync;
  return amd_core::AmdCoreCsJobs::cookie_of(job);
}

void test_shared_ring() {
  RingRig r;
  amd_core::AmdCoreCsJobs jobs(r.rig.arena);
  amd_core::AmdCoreVmidManager vmids(r.rig.arena, 0x00FE, true);
  Device device;
  JobRingConfig config;
  {
    AmdNavi4xJobRing jr(r.rig.arena, r.ring, r.rig.gpu.mmio, r.rig.memory.tlb(), jobs, vmids, device, config);
    AmdNavi4xGdRingQueue q(r.rig.arena, r.rig.memory.gart(), r.ring, r.rig.gpu.time, 1'000'000);
    GdMemory user_ib, ib, data;
    CHECK(q.allocate(1024, 256, &user_ib) && q.allocate(1024, 256, &ib) && q.allocate(4096, 256, &data));
    ArrayView<uint32_t> uw(reinterpret_cast<uint32_t*>(user_ib.cpu.data()), 256);
    for (uint32_t& word : uw) word = amd_core::pm4::kPaddingNop;

    // Sequence: CS job (first: switch), CS job (same VM: none), kernel run (switch), CS job (after a kernel job: switch), CS job (none).
    auto cs = [&](bool sync) {
      const uint64_t c = make_job(jobs, user_ib.gpu, sync);
      const Optional<uint64_t> f = jr.emit(c, false);
      CHECK(f.has_value());
      CHECK(jr.signalled() == f.value());
      jr.finished(c, 0);
    };
    cs(false);
    cs(true);
    CHECK(q.run(ib.gpu, write_ib(ib, data.gpu, 9)));
    cs(true);
    cs(true);
    const RingScan s = scan(r.ring, 0, r.ring.ring()->write_pointer() & 4095);
    CHECK(s.context_controls == std::vector<uint32_t>({kContextSwitch, kContextNoSwitch, kContextSwitch, kContextSwitch, kContextNoSwitch}));
    CHECK(r.engine.errors.empty());

    // Two threads: kernel runs and CS jobs that pipeline-sync on the previous fence; the CP must find every wait satisfied.
    std::atomic<bool> stop{false};
    std::atomic<int> runs{0}, job_count{0};
    std::thread kernel([&] {
      for (int i = 0; i < 200; ++i) {
        if (q.run(ib.gpu, write_ib(ib, data.gpu + 4 * (i % 64), static_cast<uint32_t>(i)))) runs.fetch_add(1);
      }
      stop = true;
    });
    std::thread user([&] {
      while (!stop) {
        const uint64_t c = make_job(jobs, user_ib.gpu, true);
        const Optional<uint64_t> f = jr.emit(c, false);
        if (!f.has_value()) {
          jr.finished(c, amd_core::sched_err::kEcanceled);
          continue;
        }
        while (jr.signalled() < f.value()) {
        }
        jr.finished(c, 0);
        job_count.fetch_add(1);
      }
    });
    kernel.join();
    user.join();
    CHECK(runs.load() == 200 && job_count.load() > 0 && jobs.count() == 0);
    for (const std::string& e : r.engine.errors) printf("  engine: %s\n", e.c_str());
    CHECK(r.engine.errors.empty());
    for (GdMemory* x : {&user_ib, &ib, &data}) q.release(*x);
  }
  CHECK(r.rig.arena.live_device_allocations() == r.live && r.rig.memory.gart().pages_in_use() == r.gart_pages);
}

}  // namespace

int main() {
  test_memory();
  test_run();
  test_shared_ring();
  if (g_failed == 0) printf("AmdNavi4xGdQueueTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
