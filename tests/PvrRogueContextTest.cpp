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

// PowerVR Rogue client CCBs, queues and contexts (PowerVrRogue/PvrRogueCccb, PvrRogueContext), read back through the firmware model of
// tests/FakePvrRogueFwProcessor.hpp (firmware addresses walked through the page tables, as the firmware reads them): the CCCB control block and command
// headers, padding at the end of the ring, free space and NoSpace, the half-ring limit; the context arguments of CREATE_CONTEXT, the common-context
// fields, the save-area sizes per core, the static state, timelines and completion, CLEANUP with CLEANUP_BUSY retried, the hard-reset steps 4 and 8,
// and memory running out at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakePvrRogueFwBench.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwProtocol.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::Bench;
using pvrtest::FwProc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Common = fwif::RogueFwifFwcommoncontext;

struct NullFlusher final : IMmuFlusher {
  FwStatus flush_mmu(uint32_t) override { return FwStatus::Ok; }
};

uint32_t le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// A CCCB command as the firmware would read it at ring offset `at`.
struct Seen {
  uint32_t type, size, ext, inr;
};
Seen read_command(Bench& bench, const PvrRogueCccb& cccb, uint32_t at) {
  Seen s{};
  s.type = bench.firmware.fw_read32(cccb.ring_fw_address(), at);
  s.size = bench.firmware.fw_read32(cccb.ring_fw_address(), at + 4);
  s.ext = bench.firmware.fw_read32(cccb.ring_fw_address(), at + 8);
  s.inr = bench.firmware.fw_read32(cccb.ring_fw_address(), at + 12);
  return s;
}

void test_cccb() {
  Bench bench(FwProc::RiscV);
  CHECK(bench.ok);
  PvrRogueCccb cccb;
  CHECK(cccb.write_job(ArrayView<const CccbCommand>()) == GpuStatus::Invalid);   // not created
  CHECK(cccb.create(bench.heap) == GpuStatus::Ok);
  // The control block as the firmware reads it.
  CHECK(bench.firmware.fw_read32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::wrap_mask.offset) == 0x7FFF);
  CHECK(bench.firmware.fw_read32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::write_offset.offset) == 0);
  CHECK(bench.firmware.fw_read32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::read_offset.offset) == 0);
  CHECK(cccb.free_bytes() == kCccbBytes - 1);
  CHECK(cccb_free_bytes(100, 100, 4096) == 4095 && cccb_free_bytes(100, 99, 4096) == 0 && cccb_free_bytes(0, 4000, 4096) == 95);

  // One job: a 12-byte payload rounds to 16; the header carries the type, size and both job references.
  const uint8_t payload[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  CccbCommand job[2];
  job[0] = {cccb::kFencePr, 0, 0, ConstByteView(payload)};
  job[1] = {cccb::kGeom, 77, 77, ConstByteView(payload).first(8)};
  CHECK(cccb.job_bytes(ArrayView<const CccbCommand>(job)) == 56 + 48);
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(job)) == GpuStatus::Ok);
  CHECK(cccb.write_offset() == 104);
  Seen a = read_command(bench, cccb, 0);
  CHECK(a.type == 0x2ABC00D7u && a.size == 16 && a.ext == 0 && a.inr == 0);
  CHECK(bench.firmware.fw_read32(cccb.ring_fw_address(), 40) == 0x04030201u && bench.firmware.fw_read32(cccb.ring_fw_address(), 52) == 0);
  CHECK(bench.firmware.fw_read32(cccb.ring_fw_address(), 16) == 0 && bench.firmware.fw_read32(cccb.ring_fw_address(), 36) == 0);   // workload data 0
  Seen b = read_command(bench, cccb, 56);
  CHECK(b.type == 0x2ABC80C9u && b.size == 8 && b.ext == 77 && b.inr == 77);
  // The host never stores write_offset after creation.
  CHECK(bench.firmware.fw_read32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::write_offset.offset) == 0);

  // The half-ring limit and oversized payloads.
  std::vector<uint8_t> big(kCccbBytes / 2 - 40 - 40 + 1, 0);
  CccbCommand huge{cccb::kGeom, 1, 1, ConstByteView(big.data(), big.size())};
  CHECK(cccb.job_bytes(ArrayView<const CccbCommand>(&huge, 1)) == 0);
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&huge, 1)) == GpuStatus::Invalid);
  big.resize(kCccbBytes / 2 - 80);   // exactly half the ring with the 40-byte margin
  huge.payload = ConstByteView(big.data(), big.size());
  CHECK(cccb.job_bytes(ArrayView<const CccbCommand>(&huge, 1)) == kCccbBytes / 2 - 40);

  // Fill: two 16000-byte jobs, the firmware reading nothing (663 bytes stay free).
  std::vector<uint8_t> chunk(16000 - 40, 0xAB);
  CccbCommand fill{cccb::kCdm, 5, 5, ConstByteView(chunk.data(), chunk.size())};
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&fill, 1)) == GpuStatus::Ok);
  CHECK(cccb.write_offset() == 104 + 16000);
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&fill, 1)) == GpuStatus::Ok);
  CHECK(cccb.free_bytes() == 663);
  CHECK(cccb.write_offset() == 104 + 32000);
  // Now 664 bytes remain before the end: a 640-byte command needs 640 + 40 there, so padding goes first; and it does not fit before the firmware reads.
  std::vector<uint8_t> small(600, 0x11);
  CccbCommand next{cccb::kFrag, 9, 9, ConstByteView(small.data(), small.size())};
  CHECK(cccb.job_bytes(ArrayView<const CccbCommand>(&next, 1)) == 664 + 640);
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&next, 1)) == GpuStatus::NoSpace);
  CHECK(cccb.write_offset() == 104 + 32000);
  // The firmware reads everything up to the current offset.
  bench.firmware.fw_write32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::read_offset.offset, 104 + 32000);
  CHECK(cccb.free_bytes() == kCccbBytes - 1);
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&next, 1)) == GpuStatus::Ok);
  Seen pad = read_command(bench, cccb, 104 + 32000);
  CHECK(pad.type == 0x2ABC00DDu && pad.size == 664 - 40);
  Seen wrapped = read_command(bench, cccb, 0);
  CHECK(wrapped.type == cccb::kFrag && wrapped.size == 600 && wrapped.ext == 9);
  CHECK(cccb.write_offset() == 640);
  // A command that fits with exactly 40 bytes to spare is not padded.
  bench.firmware.fw_write32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::read_offset.offset, 640);
  std::vector<uint8_t> exact(kCccbBytes - 640 - 40 - 40 - 16000, 0);
  CccbCommand e1{cccb::kCdm, 1, 1, ConstByteView(chunk.data(), chunk.size())};
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&e1, 1)) == GpuStatus::Ok);   // to 16640
  bench.firmware.fw_write32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::read_offset.offset, 16640);
  CccbCommand e2{cccb::kCdm, 2, 2, ConstByteView(exact.data(), exact.size())};
  CHECK(cccb.job_bytes(ArrayView<const CccbCommand>(&e2, 1)) == exact.size() + 40);
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&e2, 1)) == GpuStatus::Ok);
  CHECK(cccb.write_offset() == kCccbBytes - 40 && read_command(bench, cccb, 16640).type == cccb::kCdm);
  // The next command must pad the last 40 bytes away (a padding command with cmd_size 0).
  bench.firmware.fw_write32(cccb.ctl_fw_address(), fwif::RogueFwifCccbCtl::read_offset.offset, kCccbBytes - 40);
  CccbCommand tiny{cccb::kNull, 3, 3, ConstByteView()};
  CHECK(cccb.write_job(ArrayView<const CccbCommand>(&tiny, 1)) == GpuStatus::Ok);
  Seen last_pad = read_command(bench, cccb, kCccbBytes - 40);
  CHECK(last_pad.type == cccb::kPadding && last_pad.size == 0 && read_command(bench, cccb, 0).type == cccb::kNull && cccb.write_offset() == 40);

  // reset(): empty again, offsets 0.
  cccb.reset();
  CHECK(cccb.write_offset() == 0 && cccb.read_offset() == 0 && bench.firmware.fw_read32(cccb.ctl_fw_address(), 0xC) == 0x7FFF);
  const uint32_t objects = bench.heap.object_count();
  cccb.destroy();
  CHECK(bench.heap.object_count() == objects - 2 && !cccb.ready());
  // Memory running out for either object.
  for (uint32_t n = 0; n < 2; ++n) {
    PvrRogueCccb c;
    bench.arena.fail_after(n, true);
    CHECK(c.create(bench.heap) == GpuStatus::NoMemory);
    bench.arena.clear_failures();
    CHECK(!c.ready() && bench.heap.object_count() == objects - 2);
  }
  CHECK(bench.firmware.violations().empty());
}

void test_state_sizes() {
  PvrRogueDeviceInfo plain;
  CHECK(context_state_bytes(QueueKind::Geometry, plain) == 160 && context_state_bytes(QueueKind::Compute, plain) == 4);
  CHECK(context_state_bytes(QueueKind::Fragment, plain) == 0 && context_state_bytes(QueueKind::Transfer, plain) == 0);   // no pipe count
  PvrRogueDeviceInfo isp;
  isp.set(Feature::NumIspIppPipes, 4);
  CHECK(context_state_bytes(QueueKind::Fragment, isp) == 16 + 4 * 8 && context_state_bytes(QueueKind::Transfer, isp) == 16 + 4 * 8);
  PvrRogueDeviceInfo xe;
  xe.set(Feature::XeMemoryHierarchy);
  xe.set(Feature::NumRasterPipes, 2);
  xe.set(Feature::NumIspIppPipes, 6);
  CHECK(context_state_bytes(QueueKind::Fragment, xe) == 16 + 2 * 8 && context_state_bytes(QueueKind::Transfer, xe) == 16 + 8);
  xe.set(Feature::GpuMulticoreSupport);
  xe.set(Feature::XpuMaxSlaves, 3);
  CHECK(context_state_bytes(QueueKind::Fragment, xe) == 16 + 2 * 4 * 8);
  CHECK(firmware_priority(-512) == 0 && firmware_priority(0) == 1 && firmware_priority(512) == 2 && firmware_priority(1) == -1);
}

std::vector<uint8_t> render_state() {
  std::vector<uint8_t> s(8 + 23 * 8, 0);
  const uint32_t len = uint32_t(s.size());
  memcpy(s.data(), &len, 4);
  for (uint32_t i = 0; i < 23; ++i) {
    const uint64_t v = 0x5000 + i;
    memcpy(s.data() + 8 + i * 8, &v, 8);
  }
  return s;
}
std::vector<uint8_t> compute_state() {
  std::vector<uint8_t> s(8 + 7 * 8, 0);
  const uint32_t len = uint32_t(s.size());
  memcpy(s.data(), &len, 4);
  for (uint32_t i = 0; i < 7; ++i) {
    const uint64_t v = 0x7000 + i;
    memcpy(s.data() + 8 + i * 8, &v, 8);
  }
  return s;
}

void test_context() {
  Bench bench(FwProc::RiscV);
  CHECK(bench.ok);
  bench.info.set(Feature::NumIspIppPipes, 2);
  CHECK(bench.boot());
  NullFlusher flusher;
  SharedPointer<PvrRogueVmContext> vm = SharedPointer<PvrRogueVmContext>::make(bench.arena, bench.arena);
  CHECK(vm && vm->create(bench.heap) == GpuStatus::Ok);
  const std::vector<uint8_t> rs = render_state();
  const std::vector<uint8_t> cs = compute_state();

  // CREATE_CONTEXT checks.
  ContextArgs args;
  args.vm = vm;
  args.static_context_state = ConstByteView(rs.data(), rs.size());
  args.callstack_addr = 0x80'0001'0000ull;
  args.pid = 1234;
  args.id = 7;
  {
    PvrRogueContext c;
    ContextArgs a = args;
    a.flags = 1;
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    a = args;
    a.priority = 100;
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    a.priority = kPriorityHigh;
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Denied);
    a = args;
    a.static_context_state = ConstByteView();
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    a = args;
    a.static_context_state = ConstByteView(rs.data(), rs.size() - 8);   // stream too short
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    a = args;
    a.type = ContextType::TransferFrag;   // a transfer context takes no static state
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    a = args;
    a.type = static_cast<ContextType>(3);
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    a = args;
    a.vm.reset();
    CHECK(c.create(bench.heap, bench.info, a) == GpuStatus::Invalid);
    CHECK(!c.ready() && c.queue_count() == 0);
  }
  const uint32_t baseline = bench.heap.object_count();

  // A render context, high priority with privilege.
  PvrRogueContext render;
  ContextArgs ra = args;
  ra.priority = kPriorityHigh;
  ra.privileged = true;
  const uint32_t refs = vm.use_count();   // this test's own references (vm, args, ra)
  CHECK(render.create(bench.heap, bench.info, ra) == GpuStatus::Ok);
  CHECK(render.queue_count() == 2 && vm.use_count() == refs + 1);
  CHECK(bench.heap.object_count() == baseline + 1 + 2 * 4);   // the context, and per queue the CCCB (2), the timeline and the save area
  const uint32_t ctx = render.object().fw_address();
  PvrRogueQueue* geom = render.queue_for(QueueKind::Geometry);
  PvrRogueQueue* frag = render.queue_for(QueueKind::Fragment);
  CHECK(geom && frag && !render.queue_for(QueueKind::Compute));
  CHECK(geom->common_context_fw_address() == ctx + 0 && frag->common_context_fw_address() == ctx + 0x98);
  // Common-context fields as the firmware reads them.
  bool fields = true;
  for (PvrRogueQueue* q : {geom, frag}) {
    const uint32_t base = q->common_context_fw_address();
    auto f = [&](fwif::Member m) { return bench.firmware.fw_read32(base, m.offset); };
    fields &= f(Common::ccbctl_fw_addr) == q->cccb().ctl_fw_address() && f(Common::ccb_fw_addr) == q->cccb().ring_fw_address();
    fields &= f(Common::priority) == 2 && f(Common::priority_seq_num) == 0 && f(Common::max_deadline_ms) == 30000 && f(Common::pid) == 1234;
    fields &= f(Common::server_common_context_id) == 7 && f(Common::fw_mem_context_fw_addr) == vm->memory_context_fw_address();
    fields &= f(Common::context_state_addr) == q->context_state().fw_address();
  }
  CHECK(fields);
  CHECK(bench.firmware.fw_read32(geom->common_context_fw_address(), Common::dm.offset) == 2 &&
        bench.firmware.fw_read32(frag->common_context_fw_address(), Common::dm.offset) == 3);
  // Save areas: geometry 160 bytes with the call stack; fragment 16 + 2 pipes.
  CHECK(geom->context_state().size() == 160 && frag->context_state().size() == 32);
  CHECK(bench.firmware.fw_read32(geom->context_state().fw_address(), 8) == 0x00010000u && bench.firmware.fw_read32(geom->context_state().fw_address(), 12) == 0x80);
  // Static state at 0x130: ctxswitch_regs[0], the stream's values at their members; ctxswitch_regs[1] stays zero.
  CHECK(bench.firmware.fw_read32(ctx, 0x130 + 0x018) == 0x5003 && bench.firmware.fw_read32(ctx, 0x130 + 0x048) == 0x5006 &&
        bench.firmware.fw_read32(ctx, 0x130 + 0x0B0) == 0x5016 && bench.firmware.fw_read32(ctx, 0x130 + 184) == 0);
  // The timeline word starts at 0.
  CHECK(geom->timeline_value() == 0 && bench.firmware.fw_read32(geom->timeline_fw_address(), 0) == 0);

  // Timelines: three jobs; the firmware has completed two.
  CHECK(geom->next_sequence() == 1 && geom->next_sequence() == 2 && geom->next_sequence() == 3);
  CHECK(geom->update_completed() == 0 && !geom->idle());
  bench.firmware.fw_write32(geom->timeline_fw_address(), 0, 2);
  CHECK(geom->update_completed() == 2 && geom->fences().finished(2) && !geom->fences().finished(3));
  bench.firmware.fw_write32(geom->timeline_fw_address(), 0, 9);   // ahead of anything issued: ignored
  CHECK(geom->update_completed() == 2);
  bench.firmware.fw_write32(geom->timeline_fw_address(), 0, 2);

  // Hard reset: step 4 writes every object again (the CCCB empty, the timeline at the last issued number), step 8 marks the context faulty because
  // job 3 had not completed, and fails its fence.
  geom->cccb().ctl().write32(fwif::RogueFwifCccbCtl::read_offset.offset, 100);
  bench.firmware.fw_write32(ctx, 0x130 + 0x018, 0);
  render.write_objects();
  CHECK(geom->cccb().read_offset() == 0 && bench.firmware.fw_read32(ctx, 0x130 + 0x018) == 0x5003);
  CHECK(bench.firmware.fw_read32(geom->common_context_fw_address(), Common::ccb_fw_addr.offset) == geom->cccb().ring_fw_address());
  CHECK(geom->timeline_value() == 3);
  render.restart_after_reset();
  CHECK(render.faulty() && geom->idle() && geom->fences().wait(3, 0) == driver::FenceStatus::Failed && geom->fences().wait(2, 0) == driver::FenceStatus::Done);
  CHECK(frag->timeline_value() == 0 && frag->idle());

  // Cleanup: the firmware answers the first CLEANUP with CLEANUP_BUSY; a second call only sends the one still pending.
  const size_t before = bench.firmware.commands.size();
  bench.firmware.cleanup_busy = 1;
  CHECK(render.cleanup(bench.runtime) == GpuStatus::Busy);
  CHECK(bench.firmware.commands.size() == before + 2);
  CHECK(render.cleanup(bench.runtime) == GpuStatus::Ok);
  CHECK(bench.firmware.commands.size() == before + 3);
  bool cleanups = true;
  for (size_t i = before; i < bench.firmware.commands.size(); ++i) {
    const auto& c = bench.firmware.commands[i];
    cleanups &= c.type == kccb::kCleanup && le32(c.bytes.data() + 8) == 0;
  }
  CHECK(cleanups && le32(bench.firmware.commands[before + 2].bytes.data() + 12) == geom->common_context_fw_address());
  CHECK(le32(bench.firmware.commands[before + 1].bytes.data() + 12) == frag->common_context_fw_address());
  CHECK(render.cleanup(bench.runtime) == GpuStatus::Ok && bench.firmware.commands.size() == before + 3);   // nothing left to clean
  render.release();
  CHECK(bench.heap.object_count() == baseline && vm.use_count() == refs && !render.ready());

  // Compute and transfer contexts.
  PvrRogueContext compute;
  ContextArgs ca = args;
  ca.type = ContextType::Compute;
  ca.priority = kPriorityLow;
  ca.static_context_state = ConstByteView(cs.data(), cs.size());
  CHECK(compute.create(bench.heap, bench.info, ca) == GpuStatus::Ok);
  CHECK(compute.queue_count() == 1 && compute.queue_for(QueueKind::Compute) != nullptr);
  const uint32_t cctx = compute.object().fw_address();
  CHECK(bench.firmware.fw_read32(cctx, Common::dm.offset) == 4 && bench.firmware.fw_read32(cctx, Common::priority.offset) == 0);
  CHECK(bench.firmware.fw_read32(cctx, 0x98) == 0x7000 && bench.firmware.fw_read32(cctx, 0x98 + 0x30) == 0x7006);
  CHECK(compute.queue(0)->context_state().size() == 4);
  PvrRogueContext transfer;
  ContextArgs ta = args;
  ta.type = ContextType::TransferFrag;
  ta.static_context_state = ConstByteView();
  CHECK(transfer.create(bench.heap, bench.info, ta) == GpuStatus::Ok);
  CHECK(bench.firmware.fw_read32(transfer.object().fw_address(), Common::dm.offset) == 3 && transfer.queue(0)->kind() == QueueKind::Transfer);
  CHECK(compute.cleanup(bench.runtime) == GpuStatus::Ok && transfer.cleanup(bench.runtime) == GpuStatus::Ok);
  compute.release();
  transfer.release();
  CHECK(bench.heap.object_count() == baseline);

  // A firmware that is not running: the cleanup is postponed.
  {
    PvrRogueContext c;
    CHECK(c.create(bench.heap, bench.info, args) == GpuStatus::Ok);
    bench.runtime.stopped();
    CHECK(c.cleanup(bench.runtime) == GpuStatus::Busy);
    c.release();
  }
  // Memory running out at every allocation of a render context: nothing is left behind.
  const uint32_t loop_refs = vm.use_count();
  for (uint32_t n = 0; n < 9; ++n) {
    PvrRogueContext c;
    bench.arena.fail_after(n, true);
    CHECK(c.create(bench.heap, bench.info, args) == GpuStatus::NoMemory);
    bench.arena.clear_failures();
    CHECK(!c.ready() && bench.heap.object_count() == baseline && vm.use_count() == loop_refs);
  }
  // Waiters on a released queue fail.
  {
    PvrRogueContext c;
    CHECK(c.create(bench.heap, bench.info, args) == GpuStatus::Ok);
    const uint64_t fence = c.queue(0)->next_sequence();
    driver::FenceTimeline& timeline = c.queue(0)->fences();
    c.release();
    CHECK(timeline.wait(fence, 0) == driver::FenceStatus::Failed);
  }
  vm->destroy(flusher);
  CHECK(bench.firmware.violations().empty());
  for (const std::string& v : bench.firmware.violations()) printf("  violation: %s\n", v.c_str());
}

}  // namespace

int main() {
  test_cccb();
  test_state_sizes();
  test_context();
  if (g_failed) {
    printf("PvrRogueContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueContextTest: all passed\n");
  return 0;
}
