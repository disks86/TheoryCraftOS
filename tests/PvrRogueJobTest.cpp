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

// PowerVR Rogue job submission (PowerVrRogue/PvrRogueJob), executed by the firmware model of tests/FakePvrRogueFwProcessor.hpp, which runs each kicked
// client CCB as the firmware does (fences wait, job commands recorded, updates written): the uAPI-to-firmware flag table, the job command built from the
// stream with the host-owned fields, the KICK contents (common context, write offset, wrap mask, cleanup control), geometry/fragment pairing with the
// COMBINED kick and the partial-render fence, FRAG_PR, dependencies (other queues only, unsignalled only, 64 UFOs per FENCE_PR), every validation
// failure leaving the rings untouched, faulted contexts, NoSpace for one job and for a batch, a KICK the KCCB does not take (that job taken back, the
// ones before it submitted), the ring wrapping with padding over hundreds of jobs, and completion through the timeline words.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakePvrRogueFwBench.hpp"
#include "FakePvrRogueStreamBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueJob.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::Bench;
using pvrtest::FwProc;
using streams::StreamKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kList = 0x80'0010'0000ull;

struct NullFlusher final : IMmuFlusher {
  FwStatus flush_mmu(uint32_t) override { return FwStatus::Ok; }
};

uint32_t le32(const std::vector<uint8_t>& d, size_t at) {
  uint32_t v;
  memcpy(&v, d.data() + at, 4);
  return v;
}

std::vector<uint8_t> static_state(uint32_t entries) {
  std::vector<uint8_t> s(8 + entries * 8, 0);
  const uint32_t len = uint32_t(s.size());
  memcpy(s.data(), &len, 4);
  return s;
}

struct World {
  Bench bench{FwProc::RiscV};
  NullFlusher flusher;
  SharedPointer<PvrRogueVmContext> vm;
  SharedPointer<PvrRogueBuffer> list;
  SharedPointer<PvrRogueFreeList> free_list;
  SharedPointer<PvrRogueHwrtSet> hwrt;
  SharedPointer<PvrRogueContext> render, compute, transfer, compute2;
  std::vector<uint8_t> geom_stream, frag_stream, compute_stream, transfer_stream;
  bool ok = false;

  World() {
    bench.info.set(Feature::NumIspIppPipes, 2);
    bench.info.set(Feature::TileSizeX, 32);
    bench.info.set(Feature::TileSizeY, 32);
    bench.info.set(Feature::IspSamplesPerPixel, 1);
    if (!bench.ok || !bench.boot()) return;
    auto& a = bench.arena;
    vm = SharedPointer<PvrRogueVmContext>::make(a, a);
    list = SharedPointer<PvrRogueBuffer>::make(a, a);
    free_list = SharedPointer<PvrRogueFreeList>::make(a, a);
    hwrt = SharedPointer<PvrRogueHwrtSet>::make(a);
    if (!vm || vm->create(bench.heap) != GpuStatus::Ok || list->create(4096, kBoPmFwProtect, true) != GpuStatus::Ok) return;
    if (vm->map(list, 0, kList, 4096, 0, bench.info, flusher) != GpuStatus::Ok) return;
    FreeListArgs fl;
    fl.gpu_address = kList;
    fl.initial_pages = 64;
    fl.max_pages = 256;
    fl.grow_pages = 32;
    fl.id = 1;
    if (free_list->create(bench.heap, *vm, fl) != GpuStatus::Ok) return;
    HwrtArgs h;
    h.free_lists[0] = free_list;
    h.layout = {640, 480, 1, 1};
    if (hwrt->create(bench.heap, bench.info, h) != GpuStatus::Ok) return;
    const std::vector<uint8_t> rs = static_state(23), cs = static_state(7);
    auto make = [&](ContextType type, const std::vector<uint8_t>* state, uint32_t id) {
      SharedPointer<PvrRogueContext> c = SharedPointer<PvrRogueContext>::make(a);
      ContextArgs args;
      args.type = type;
      args.vm = vm;
      args.id = id;
      if (state) args.static_context_state = ConstByteView(state->data(), state->size());
      return c && c->create(bench.heap, bench.info, args) == GpuStatus::Ok ? c : SharedPointer<PvrRogueContext>();
    };
    render = make(ContextType::Render, &rs, 1);
    compute = make(ContextType::Compute, &cs, 2);
    transfer = make(ContextType::TransferFrag, nullptr, 3);
    compute2 = make(ContextType::Compute, &cs, 4);
    geom_stream = pvrtest::build_stream(StreamKind::Geom, bench.info, 1);
    frag_stream = pvrtest::build_stream(StreamKind::Frag, bench.info, 2);
    compute_stream = pvrtest::build_stream(StreamKind::Compute, bench.info, 3);
    transfer_stream = pvrtest::build_stream(StreamKind::Transfer, bench.info, 4);
    ok = render && compute && transfer && compute2;
  }
  ~World() {
    for (auto* c : {&render, &compute, &transfer, &compute2})
      if (*c) (*c)->release();
    if (hwrt) hwrt->release();
    if (free_list) free_list->release();
    if (vm) vm->destroy(flusher);
  }

  JobDesc job(JobType type, uint32_t id, uint32_t flags = 0) {
    JobDesc j;
    j.type = type;
    j.flags = flags;
    j.job_id = id;
    switch (type) {
      case JobType::Geometry: j.context = render; j.stream = view(geom_stream); j.hwrt = hwrt; break;
      case JobType::Fragment: j.context = render; j.stream = view(frag_stream); j.hwrt = hwrt; break;
      case JobType::Compute: j.context = compute; j.stream = view(compute_stream); break;
      case JobType::TransferFrag: j.context = transfer; j.stream = view(transfer_stream); break;
    }
    return j;
  }
  static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

  GpuStatus submit(std::vector<JobDesc> jobs, std::vector<SubmittedJob>* out = nullptr, uint32_t* submitted = nullptr) {
    std::vector<SubmittedJob> results(jobs.size());
    uint32_t n = 0;
    const GpuStatus status = submit_jobs(bench.arena, bench.runtime, bench.info, ArrayView<const JobDesc>(jobs.data(), jobs.size()),
                                         ArrayView<SubmittedJob>(results.data(), results.size()), &n);
    if (out) *out = results;
    if (submitted) *submitted = n;
    return status;
  }
  uint32_t timeline(const SharedPointer<PvrRogueContext>& c, QueueKind kind) { return c->queue_for(kind)->timeline_value(); }
};

void test_flags() {
  uint32_t fw = 0;
  CHECK(map_job_flags(JobType::Geometry, 0x7, &fw) && fw == (1u | 2u | 8u));
  CHECK(!map_job_flags(JobType::Geometry, 0x8, &fw));
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragSingleCore, &fw) && fw == fw_job_flags::kFragSingleCore);
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragDepthBuffer, &fw) && fw == (1u << 7));
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragStencilBuffer, &fw) && fw == (1u << 8));
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragPreventCdmOverlap, &fw) && fw == (1u << 26));
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragScratchBuffer, &fw) && fw == (1u << 19));
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragGetVisResults, &fw) && fw == (1u << 5));
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragPartialRender, &fw) && fw == 0);
  CHECK(map_job_flags(JobType::Fragment, job_flags::kFragDisablePixelMerge, &fw) && fw == (1u << 15));
  CHECK(!map_job_flags(JobType::Fragment, 0x100, &fw));
  CHECK(map_job_flags(JobType::Compute, 0x3, &fw) && fw == ((1u << 1) | (1u << 5)));
  CHECK(!map_job_flags(JobType::Compute, 0x4, &fw));
  CHECK(map_job_flags(JobType::TransferFrag, 0x1, &fw) && fw == (1u << 1));
  CHECK(!map_job_flags(JobType::TransferFrag, 0x2, &fw));
  CHECK(!map_job_flags(static_cast<JobType>(4), 0, &fw));
}

// The bytes the stream put into the command (every other byte zero, then the host's fields).
void check_command(const std::vector<uint8_t>& payload, StreamKind kind, const PvrRogueDeviceInfo& info, uint8_t seed, uint32_t flags_offset,
                   uint32_t flags, int hwrt_addr_offset, uint32_t hwrt_addr) {
  std::vector<uint8_t> expect(stream_dest_bytes(kind), 0);
  const streams::StreamDef& def = streams::kStreams[static_cast<uint32_t>(kind)];
  for (uint32_t i = 0; i < def.main_count; ++i) {
    const streams::Entry& e = streams::kEntries[def.main_first + i];
    if (!stream_entry_present(e, info)) continue;
    for (uint32_t b = 0; b < e.bytes; ++b) expect[e.offset + b] = pvrtest::stream_byte(e.offset + b, seed);
  }
  memset(expect.data(), 0, 4);   // frame_num
  memcpy(expect.data() + flags_offset, &flags, 4);
  if (hwrt_addr_offset >= 0) memcpy(expect.data() + hwrt_addr_offset, &hwrt_addr, 4);
  CHECK(payload.size() == ((expect.size() + 7) & ~size_t{7}));
  CHECK(memcmp(payload.data(), expect.data(), expect.size()) == 0);
}

void test_single_jobs() {
  World w;
  CHECK(w.ok);
  auto& fwm = w.bench.firmware;
  // Compute.
  std::vector<SubmittedJob> out;
  CHECK(w.submit({w.job(JobType::Compute, 0x51, job_flags::kComputeSingleCore)}, &out) == GpuStatus::Ok);
  PvrRogueQueue* cq = w.compute->queue_for(QueueKind::Compute);
  CHECK(out[0].queue == cq && out[0].sequence == 1 && cq->last_sequence() == 1);
  CHECK(fwm.kick_commands.size() == 1 && fwm.jobs.size() == 1);
  const auto& kick = fwm.kick_commands[0];
  CHECK(kick.context == cq->common_context_fw_address() && kick.write_offset == cq->cccb().write_offset() && kick.wrap_mask == 0x7FFF);
  CHECK(kick.num_cleanup == 0 && kick.cleanup0 == 0 && !kick.combined);
  CHECK(cq->cccb().write_offset() == (40 + 96) + (40 + 8));
  const auto& job = fwm.jobs[0];
  CHECK(job.type == cccb::kCdm && job.ext_ref == 0x51 && job.int_ref == 0x51 && job.waited.empty());
  check_command(job.payload, StreamKind::Compute, w.bench.info, 3, fwif::RogueFwifCmdCompute::flags.offset, fw_job_flags::kComputeSingleCore, -1, 0);
  CHECK(fwm.updates.size() == 1 && fwm.updates[0].addr == cq->timeline_fw_address() && fwm.updates[0].value == 1);
  CHECK(w.timeline(w.compute, QueueKind::Compute) == 1 && !cq->idle());
  CHECK(cq->update_completed() == 1 && cq->idle() && cq->fences().wait(1, 0) == driver::FenceStatus::Done);
  CHECK(fwm.cccb_read_offset(cq->common_context_fw_address()) == cq->cccb().write_offset());

  // Transfer: TQ_3D, its flag, no cleanup control.
  CHECK(w.submit({w.job(JobType::TransferFrag, 0x52, job_flags::kTransferSingleCore)}, &out) == GpuStatus::Ok);
  CHECK(fwm.jobs.back().type == cccb::kTq3d && fwm.kick_commands.back().num_cleanup == 0);
  check_command(fwm.jobs.back().payload, StreamKind::Transfer, w.bench.info, 4, fwif::RogueFwifCmdTransfer::flags.offset, fw_job_flags::kTransferSingleCore,
                -1, 0);

  // Geometry alone: KICK with the HWRT data's cleanup_state, no partial-render fence.
  JobDesc g = w.job(JobType::Geometry, 0x53, job_flags::kGeomFirst | job_flags::kGeomLast);
  g.hwrt_index = 1;
  CHECK(w.submit({g}, &out) == GpuStatus::Ok);
  CHECK(fwm.jobs.back().type == cccb::kGeom && !fwm.kick_commands.back().combined);
  CHECK(fwm.kick_commands.back().num_cleanup == 1 && fwm.kick_commands.back().cleanup0 == w.hwrt->cleanup_state_fw_address(1));
  check_command(fwm.jobs.back().payload, StreamKind::Geom, w.bench.info, 1, fwif::RogueFwifCmdGeom::flags.offset, 3,
                int(fwif::RogueFwifCmdGeomFragShared::hwrt_data_fw_addr.offset), w.hwrt->rt_data_fw_address(1));
  CHECK(le32(fwm.jobs.back().payload, fwif::RogueFwifCmdGeom::partial_render_geom_frag_fence.offset) == 0);

  // A FRAG_PR fragment on its own keeps its cleanup control.
  CHECK(w.submit({w.job(JobType::Fragment, 0x54, job_flags::kFragPartialRender | job_flags::kFragDepthBuffer)}, &out) == GpuStatus::Ok);
  CHECK(fwm.jobs.back().type == cccb::kFragPr && fwm.kick_commands.back().num_cleanup == 1);
  check_command(fwm.jobs.back().payload, StreamKind::Frag, w.bench.info, 2, fwif::RogueFwifCmdFrag::flags.offset, fw_job_flags::kFragDepthBuffer,
                int(fwif::RogueFwifCmdGeomFragShared::hwrt_data_fw_addr.offset), w.hwrt->rt_data_fw_address(0));
  CHECK(fwm.violations().empty());
}

void test_pairing() {
  World w;
  CHECK(w.ok);
  auto& fwm = w.bench.firmware;
  PvrRogueQueue* gq = w.render->queue_for(QueueKind::Geometry);
  PvrRogueQueue* fq = w.render->queue_for(QueueKind::Fragment);
  // Advance the geometry queue first, so the numbers differ.
  CHECK(w.submit({w.job(JobType::Geometry, 1)}) == GpuStatus::Ok);
  const size_t kicks = fwm.kick_commands.size();
  std::vector<SubmittedJob> out;
  CHECK(w.submit({w.job(JobType::Geometry, 10), w.job(JobType::Fragment, 11)}, &out) == GpuStatus::Ok);
  CHECK(out[0].queue == gq && out[0].sequence == 2 && out[1].queue == fq && out[1].sequence == 1);
  CHECK(fwm.kick_commands.size() == kicks + 2 && fwm.kick_commands[kicks].combined && fwm.kick_commands[kicks + 1].combined);
  CHECK(fwm.kick_commands[kicks].context == gq->common_context_fw_address() && fwm.kick_commands[kicks + 1].context == fq->common_context_fw_address());
  CHECK(fwm.kick_commands[kicks].cleanup0 == w.hwrt->cleanup_state_fw_address(0) && fwm.kick_commands[kicks + 1].num_cleanup == 1);
  CHECK(fwm.kick_commands[kicks + 1].cleanup0 == w.hwrt->cleanup_state_fw_address(0));
  // One KCCB command for both.
  size_t combined = 0;
  for (const auto& c : fwm.commands) combined += c.type == kccb::kCombinedGeomFragKick;
  CHECK(combined == 1);
  const auto& geom = fwm.jobs[fwm.jobs.size() - 2];
  const auto& frag = fwm.jobs.back();
  CHECK(geom.type == cccb::kGeom && frag.type == cccb::kFrag);
  CHECK(le32(geom.payload, fwif::RogueFwifCmdGeom::partial_render_geom_frag_fence.offset) == gq->timeline_fw_address());
  CHECK(le32(geom.payload, fwif::RogueFwifCmdGeom::partial_render_geom_frag_fence.offset + 4) == 1);   // sequence 2 - 1
  CHECK(frag.waited.size() == 1 && frag.waited[0].first == gq->timeline_fw_address() && frag.waited[0].second == 2);
  CHECK(w.timeline(w.render, QueueKind::Fragment) == 1 && w.timeline(w.render, QueueKind::Geometry) == 2);

  // A paired FRAG_PR has no cleanup control.
  CHECK(w.submit({w.job(JobType::Geometry, 12), w.job(JobType::Fragment, 13, job_flags::kFragPartialRender)}) == GpuStatus::Ok);
  CHECK(fwm.kick_commands.back().combined && fwm.kick_commands.back().num_cleanup == 0 && fwm.jobs.back().type == cccb::kFragPr);
  // Different RT data: not paired (two KICKs; the fragment does not wait for the geometry job).
  JobDesc g = w.job(JobType::Geometry, 14), f = w.job(JobType::Fragment, 15);
  f.hwrt_index = 1;
  const size_t before = fwm.kick_commands.size();
  CHECK(w.submit({g, f}) == GpuStatus::Ok);
  CHECK(fwm.kick_commands.size() == before + 2 && !fwm.kick_commands[before].combined && !fwm.kick_commands[before + 1].combined);
  CHECK(fwm.jobs.back().waited.empty());
  // Fragment then geometry: not a pair either.
  const size_t before2 = fwm.kick_commands.size();
  CHECK(w.submit({w.job(JobType::Fragment, 16), w.job(JobType::Geometry, 17)}) == GpuStatus::Ok);
  CHECK(!fwm.kick_commands[before2].combined && !fwm.kick_commands[before2 + 1].combined);
  CHECK(fwm.violations().empty());
}

void test_dependencies() {
  World w;
  CHECK(w.ok);
  auto& fwm = w.bench.firmware;
  PvrRogueQueue* tq = w.transfer->queue_for(QueueKind::Transfer);
  // The transfer job is held back: its timeline stays at 0.
  fwm.job_budget = 0;
  std::vector<SubmittedJob> out;
  CHECK(w.submit({w.job(JobType::TransferFrag, 1)}, &out) == GpuStatus::Ok && out[0].sequence == 1);
  CHECK(fwm.jobs.empty() && w.timeline(w.transfer, QueueKind::Transfer) == 0);
  JobDependency dep{w.transfer, QueueKind::Transfer, 1};
  JobDesc c = w.job(JobType::Compute, 2);
  c.dependencies = ArrayView<const JobDependency>(&dep, 1);
  fwm.job_budget = 1;   // enough for one job: the compute job may start only after the transfer job's update
  CHECK(w.submit({c}) == GpuStatus::Ok);
  // The transfer job took the budget and its update released the compute queue's FENCE_PR; the compute job itself waits for budget.
  CHECK(fwm.jobs.size() == 1 && fwm.jobs[0].type == cccb::kTq3d && w.timeline(w.transfer, QueueKind::Transfer) == 1);
  CHECK(w.timeline(w.compute, QueueKind::Compute) == 0);
  fwm.job_budget = UINT32_MAX;
  fwm.run_queues();
  CHECK(fwm.jobs.size() == 2 && fwm.jobs[1].type == cccb::kCdm);
  CHECK(fwm.jobs[1].waited.size() == 1 && fwm.jobs[1].waited[0].first == tq->timeline_fw_address() && fwm.jobs[1].waited[0].second == 1);

  // A signalled dependency and one on the job's own queue add no fence.
  CHECK(tq->update_completed() == 1);
  JobDependency deps[2] = {{w.transfer, QueueKind::Transfer, 1}, {w.compute, QueueKind::Compute, 1}};
  c.dependencies = ArrayView<const JobDependency>(deps, 2);
  const uint32_t before = w.compute->queue_for(QueueKind::Compute)->cccb().write_offset();
  CHECK(w.submit({c}) == GpuStatus::Ok);
  CHECK(w.compute->queue_for(QueueKind::Compute)->cccb().write_offset() == before + 136 + 48 && fwm.jobs.back().waited.empty());

  // 65 dependencies: two FENCE_PR commands (64 + 1).
  fwm.job_budget = 0;
  for (uint32_t i = 0; i < 65; ++i) CHECK(w.submit({w.job(JobType::TransferFrag, 100 + i)}) == GpuStatus::Ok);
  std::vector<JobDependency> many;
  for (uint32_t i = 0; i < 65; ++i) many.push_back({w.transfer, QueueKind::Transfer, 2 + i});
  c.dependencies = ArrayView<const JobDependency>(many.data(), many.size());
  const uint32_t at = w.compute->queue_for(QueueKind::Compute)->cccb().write_offset();
  CHECK(w.submit({c}) == GpuStatus::Ok);
  CHECK(w.compute->queue_for(QueueKind::Compute)->cccb().write_offset() == at + (40 + 64 * 8) + (40 + 8) + 136 + 48);
  fwm.job_budget = UINT32_MAX;
  fwm.run_queues();
  CHECK(fwm.jobs.back().type == cccb::kCdm && fwm.jobs.back().waited.size() == 65 && fwm.jobs.back().waited[64].second == 66);
  CHECK(w.timeline(w.transfer, QueueKind::Transfer) == 66);

  // Bad dependencies.
  JobDependency bad[] = {{w.transfer, QueueKind::Transfer, 0},
                         {w.transfer, QueueKind::Transfer, 67},
                         {SharedPointer<PvrRogueContext>(), QueueKind::Transfer, 1},
                         {w.transfer, QueueKind::Geometry, 1}};
  for (const JobDependency& b : bad) {
    c.dependencies = ArrayView<const JobDependency>(&b, 1);
    const size_t kicks = fwm.kick_commands.size();
    CHECK(w.submit({c}) == GpuStatus::Invalid && fwm.kick_commands.size() == kicks);
  }
  CHECK(fwm.violations().empty());
}

void test_validation() {
  World w;
  CHECK(w.ok);
  auto& fwm = w.bench.firmware;
  auto unchanged = [&](std::vector<JobDesc> jobs, GpuStatus expect) {
    const size_t kicks = fwm.kick_commands.size();
    const uint32_t woff = w.compute->queue_for(QueueKind::Compute)->cccb().write_offset();
    const uint64_t seq = w.compute->queue_for(QueueKind::Compute)->last_sequence();
    uint32_t submitted = 99;
    const GpuStatus status = w.submit(jobs, nullptr, &submitted);
    CHECK(status == expect);
    CHECK(submitted == 0 && fwm.kick_commands.size() == kicks);
    CHECK(w.compute->queue_for(QueueKind::Compute)->cccb().write_offset() == woff && w.compute->queue_for(QueueKind::Compute)->last_sequence() == seq);
  };
  unchanged({}, GpuStatus::Invalid);
  JobDesc j = w.job(JobType::Compute, 1);
  j.type = static_cast<JobType>(4);
  unchanged({j}, GpuStatus::Invalid);
  j = w.job(JobType::Compute, 1);
  j.context = w.transfer;   // wrong context type
  unchanged({j}, GpuStatus::Invalid);
  j = w.job(JobType::Compute, 1);
  j.context.reset();
  unchanged({j}, GpuStatus::Invalid);
  unchanged({w.job(JobType::Compute, 1, 0x4)}, GpuStatus::Invalid);   // unknown flag
  j = w.job(JobType::Compute, 1);
  j.hwrt = w.hwrt;   // an HWRT data set on a compute job
  unchanged({j}, GpuStatus::Invalid);
  j = w.job(JobType::Compute, 1);
  j.hwrt_index = 1;
  unchanged({j}, GpuStatus::Invalid);
  j = w.job(JobType::Geometry, 1);
  j.hwrt.reset();
  unchanged({j}, GpuStatus::Invalid);
  j = w.job(JobType::Fragment, 1);
  j.hwrt_index = 2;
  unchanged({j}, GpuStatus::Invalid);
  j = w.job(JobType::Compute, 1);
  j.stream = ConstByteView(w.compute_stream.data(), w.compute_stream.size() - 4);   // truncated
  unchanged({j}, GpuStatus::Invalid);
  // A bad second job: the first is not submitted either.
  JobDesc bad = w.job(JobType::TransferFrag, 2, 0x2);
  unchanged({w.job(JobType::Compute, 1), bad}, GpuStatus::Invalid);
  // Out array too short.
  {
    JobDesc one = w.job(JobType::Compute, 1);
    uint32_t n = 7;
    CHECK(submit_jobs(w.bench.arena, w.bench.runtime, w.bench.info, ArrayView<const JobDesc>(&one, 1), ArrayView<SubmittedJob>(), &n) ==
              GpuStatus::Invalid &&
          n == 0);
  }
  // A faulted context takes no more jobs.
  w.compute->mark_faulty();
  unchanged({w.job(JobType::Compute, 1)}, GpuStatus::Faulted);
  // Memory running out while the jobs are prepared: nothing written.
  JobDesc ok = w.compute2 ? w.job(JobType::Compute, 1) : JobDesc();
  ok.context = w.compute2;
  for (uint32_t n = 0; n < 6; ++n) {
    w.bench.arena.fail_after(n, true);
    const size_t kicks = fwm.kick_commands.size();
    uint32_t submitted = 0;
    const GpuStatus status = w.submit({ok, ok}, nullptr, &submitted);
    w.bench.arena.clear_failures();
    CHECK(status == GpuStatus::NoMemory || status == GpuStatus::Ok);
    if (status == GpuStatus::NoMemory) CHECK(fwm.kick_commands.size() == kicks && submitted == 0);
  }
  CHECK(fwm.violations().empty());
}

void test_space() {
  World w;
  CHECK(w.ok);
  auto& fwm = w.bench.firmware;
  PvrRogueQueue* cq = w.compute->queue_for(QueueKind::Compute);
  fwm.job_budget = 0;   // nothing is read: the ring fills
  uint32_t accepted = 0;
  GpuStatus status = GpuStatus::Ok;
  for (uint32_t i = 0; i < 400 && status == GpuStatus::Ok; ++i) {
    status = w.submit({w.job(JobType::Compute, i)});
    accepted += status == GpuStatus::Ok;
  }
  // 184 bytes a job: 177 fill 32568 bytes; the 178th would fit in the 199 left but its UPDATE needs padding at the end of the ring (64 more bytes).
  CHECK(status == GpuStatus::NoSpace && accepted == 177 && cq->last_sequence() == accepted && cq->cccb().write_offset() == 32568);
  const uint32_t woff = cq->cccb().write_offset();
  // A batch: one job would fit after a little is read, two do not; neither goes.
  fwm.job_budget = 1;
  fwm.run_queues();
  CHECK(fwm.jobs.size() == 1);
  uint32_t submitted = 9;
  CHECK(w.submit({w.job(JobType::Compute, 1000), w.job(JobType::Compute, 1001)}, nullptr, &submitted) == GpuStatus::NoSpace && submitted == 0);
  CHECK(cq->cccb().write_offset() == woff && cq->last_sequence() == accepted);
  CHECK(w.submit({w.job(JobType::Compute, 1002)}) == GpuStatus::Ok);
  // Everything runs; the ring wraps (padding at its end) and keeps going for hundreds of jobs.
  fwm.job_budget = UINT32_MAX;
  fwm.run_queues();
  for (uint32_t i = 0; i < 500; ++i) CHECK(w.submit({w.job(JobType::Compute, 2000 + i)}) == GpuStatus::Ok);
  CHECK(cq->last_sequence() == accepted + 501 && w.timeline(w.compute, QueueKind::Compute) == accepted + 501);
  CHECK(fwm.jobs.size() == accepted + 501);
  CHECK(cq->update_completed() == accepted + 501);
  CHECK(fwm.violations().empty());
}

void test_kick_refused() {
  World w;
  CHECK(w.ok);
  auto& fwm = w.bench.firmware;
  PvrRogueQueue* cq = w.compute->queue_for(QueueKind::Compute);
  // The firmware hangs and the KCCB fills: one slot left.
  fwm.stalled = true;
  for (uint32_t i = 0; i < 126; ++i) CHECK(w.bench.runtime.send(make_health_check_command(), nullptr) == FwStatus::Ok);
  std::vector<SubmittedJob> out;
  uint32_t submitted = 0;
  CHECK(w.submit({w.job(JobType::Compute, 1), w.job(JobType::Compute, 2)}, &out, &submitted) == GpuStatus::Busy);
  CHECK(submitted == 1 && out[0].queue == cq && out[0].sequence == 1 && cq->last_sequence() == 1);
  CHECK(cq->cccb().write_offset() == 184);   // the second job taken back
  // The firmware not running: Lost, nothing kept.
  w.bench.runtime.stopped();
  CHECK(w.submit({w.job(JobType::TransferFrag, 3)}, nullptr, &submitted) == GpuStatus::Lost && submitted == 0);
  CHECK(w.transfer->queue_for(QueueKind::Transfer)->cccb().write_offset() == 0 && w.transfer->queue_for(QueueKind::Transfer)->last_sequence() == 0);
}

}  // namespace

int main() {
  test_flags();
  test_single_jobs();
  test_pairing();
  test_dependencies();
  test_validation();
  test_space();
  test_kick_refused();
  if (g_failed) {
    printf("PvrRogueJobTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueJobTest: all passed\n");
  return 0;
}
