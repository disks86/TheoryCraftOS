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

// Host test of command submission through the kernel queues (M3: AmdNavi3xCs, AmdNavi3xJobRing; Navi3x.md 17.3, 10.5, 9.5, 10.7, 11.4):
// CS jobs from AmdCore's job store pushed to the schedulers of two gfx, two compute and one SDMA kernel ring run by engine models.
//   - the ring table by IP type and priority (the high-priority rings of 10.3), the VMID manager of GFXHUB;
//   - the gfx frame: the VM switch executed into the page-table base of the VMID, the GDS switch, CONTEXT_CONTROL with and without the
//     context switch, FRAME_CONTROL following each IB's TMZ state, PRE_ENB and the VMID in the IB control, ACQUIRE_MEM, the 64-bit user
//     fence, the ring fence; a second job of the same VM reuses its VMID without a flush, another VM switches again;
//   - the compute frame (GDS_COMPUTE_MAX_WAVE_ID, VALID) and the SDMA frame (SRBM_WRITE / invalidation, INDIRECT at the VMID, fences);
//   - refusals that still retire through a fence-only frame with EINVAL: a secure compute IB, an unaligned SDMA IB, an IB too long for
//     the packet, an unknown job; no fence slot or a stopped ring keeps the job queued;
//   - kernel jobs and CS jobs on one ring timeline; AmdNavi3xKernelRings::resubmit skipping CS jobs and closing the timeline;
//   - the recovery: a hung CS job on a stalled gfx engine walks soft recovery (its VMID's waves killed) and the queue reset; it finishes
//     with ETIME and the innocent job behind it is emitted again and completes; the full reset with lost VRAM cancels the CS jobs, and
//     a lost device kills them with ENODEV;
//   - four threads pushing jobs on their own entities while another runs the schedulers.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace amd_core = hardware::amd_core;
namespace d = amd_core::uapi::drm;
using amd_core::pm4::type3_header;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x0000800000100000ull, kIbGpu = 0x0000800000400000ull, kRingGpu = 0x0000800000200000ull;
constexpr uint32_t kIbWords = 4096;
constexpr uint32_t kTestOffsetWords = 3072;   // the IB-test page of the recovery (256-byte aligned)
constexpr uint32_t kTotalCus = 48;
constexpr int kEinval = -22, kEnodev = -19, kEtime = -62, kEcanceled = -125;

amd_core::RingConfig ring_config(amd_core::RingType type, uint32_t doorbell) {
  amd_core::RingConfig c;
  c.type = type;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = doorbell;
  c.doorbell_64 = true;
  return c;
}

// An SDMA 6 kernel queue: NOP, INDIRECT (followed into the IB memory), FENCE, TRAP, POLL_REGMEM (the pipeline sync and the VM
// invalidation, by sub-opcode), SRBM_WRITE (into the register model); every packet's header recorded.
class SdmaModel {
 public:
  SdmaModel(RegisterModel& doorbells, RegisterModel& mmio, uint32_t slot, ArrayView<uint32_t> ring, std::vector<uint32_t>& wb,
            std::vector<uint32_t>& ib)
      : mmio_(mmio), ring_(ring), wb_(wb), ib_(ib) {
    doorbells.define(uint64_t{slot} * 4).width(8).on_write([this](uint64_t value) { run(value >> 2); });
  }
  bool stalled = false;
  uint32_t unknown = 0, indirects = 0, fences = 0, traps = 0, srbm = 0, polls = 0, invalidations = 0;
  uint32_t last_ib_header = 0;
  void restart() { rptr_ = 0; }

 private:
  uint32_t* memory(uint64_t address) {
    if (address >= kWbGpu && (address - kWbGpu) / 4 < wb_.size()) return &wb_[(address - kWbGpu) / 4];
    if (address >= kIbGpu && (address - kIbGpu) / 4 < ib_.size()) return &ib_[(address - kIbGpu) / 4];
    return nullptr;
  }
  struct Stream {
    const uint32_t* words;
    uint64_t size;
    uint64_t start;
    bool wrap;
    uint32_t operator()(uint64_t i) const {
      const uint64_t at = start + i;
      if (wrap) return words[at & (size - 1)];
      return at < size ? words[at] : 0;
    }
  };
  uint64_t execute(const Stream& at, bool top) {
    const amd_core::packet::SdmaLayout& l = amd_core::sdma_layout(amd_core::SdmaVersion::k6);
    const uint32_t header = at(0);
    const uint32_t op = header & 0xFF, sub = (header >> 8) & 0xFF;
    if (op == l.op_nop) return 1 + ((header >> 16) & 0x3FFF);
    if (op == l.op_indirect && top) {
      ++indirects;
      last_ib_header = header;
      const uint64_t address = at(1) | uint64_t{at(2)} << 32;
      const uint32_t size = at(3) & 0xFFFFF;
      if (address < kIbGpu || (address - kIbGpu) / 4 + size > ib_.size()) {
        ++unknown;
        return 6;
      }
      const uint64_t base = (address - kIbGpu) / 4;
      uint64_t done = 0;
      while (done < size) done += execute(Stream{ib_.data(), ib_.size(), base + done, false}, false);
      return 6;
    }
    if (op == l.op_write && sub == l.sub_write_linear) {
      // (the IB test's linear WRITE: header, address low, high, count - 1, data)
      const uint64_t address = at(1) | uint64_t{at(2)} << 32;
      const uint32_t count = (at(3) & 0xFFFFF) + 1;
      for (uint32_t i = 0; i < count; ++i)
        if (uint32_t* m = memory(address + 4ull * i)) __atomic_store_n(m, at(4 + i), __ATOMIC_RELEASE);
      return 4 + count;
    }
    if (op == l.op_fence) {
      ++fences;
      const uint64_t address = at(1) | uint64_t{at(2)} << 32;
      if (uint32_t* m = memory(address)) __atomic_store_n(m, at(3), __ATOMIC_RELEASE);
      return 4;
    }
    if (op == l.op_trap) {
      ++traps;
      return 2;
    }
    if (op == l.op_poll_regmem && sub == l.sub_vm_invalidation) {
      ++invalidations;
      return l.vm_inv_range_hi.dword + 1u;
    }
    if (op == l.op_poll_regmem) {
      ++polls;
      return l.poll_interval.dword + 1u;
    }
    if (op == l.op_srbm_write) {
      ++srbm;
      mmio_.write32(uint64_t{at(1) & 0x3FFFF} * 4, at(2));
      return l.srbm_data.dword + 1u;
    }
    ++unknown;
    return 1;
  }
  void run(uint64_t wptr) {
    if (stalled) return;
    while (rptr_ < wptr) rptr_ += execute(Stream{ring_.data(), ring_.size(), rptr_, true}, true);
  }
  RegisterModel& mmio_;
  ArrayView<uint32_t> ring_;
  std::vector<uint32_t>& wb_;
  std::vector<uint32_t>& ib_;
  uint64_t rptr_ = 0;
};

struct Host final : ICsHost {
  std::atomic<uint32_t> resets{0}, lost{0};
  bool working = true;
  bool accel_working() override { return working; }
  bool ras_fatal() override { return false; }
  uint32_t gpu_reset_counter() override { return resets.load(); }
  uint32_t vram_lost_counter() override { return lost.load(); }
  int runtime_resume() override { return 0; }
  void runtime_put() override {}
};

// The kernel rings in table order: 0 gfx pipe 0, 1 gfx pipe 1 (high priority), 2 compute ring 0 (high priority), 3 compute ring 1,
// 4 SDMA instance 0.
enum : uint32_t { kGfx0 = 0, kGfx1 = 1, kCompute0 = 2, kCompute1 = 3, kSdma = 4 };

struct Rig {
  RegisterModel mmio{"gc", 0x100000};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ib_words = std::vector<uint32_t>(kIbWords, 0);
  std::vector<uint32_t> words[5] = {std::vector<uint32_t>(4096, 0), std::vector<uint32_t>(4096, 0), std::vector<uint32_t>(4096, 0),
                                    std::vector<uint32_t>(4096, 0), std::vector<uint32_t>(4096, 0)};
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing gfx0{ring_config(amd_core::RingType::kGfx, 0x10), view(0), kRingGpu, wb, core, &doorbells};
  amd_core::AmdCoreRing gfx1{ring_config(amd_core::RingType::kGfx, 0x12), view(1), kRingGpu + 0x10000, wb, core, &doorbells};
  amd_core::AmdCoreRing compute0{ring_config(amd_core::RingType::kCompute, 0x20), view(2), kRingGpu + 0x20000, wb, core, &doorbells};
  amd_core::AmdCoreRing compute1{ring_config(amd_core::RingType::kCompute, 0x22), view(3), kRingGpu + 0x30000, wb, core, &doorbells};
  amd_core::AmdCoreRing sdma{ring_config(amd_core::RingType::kSdma, 0x30), view(4), kRingGpu + 0x40000, wb, core, &doorbells};
  FakeAmdNavi3xCp gfx0_cp{mmio, doorbells, 0x10, view(0), wb_words, kWbGpu, ib_words, kIbGpu};
  FakeAmdNavi3xCp gfx1_cp{mmio, doorbells, 0x12, view(1), wb_words, kWbGpu, ib_words, kIbGpu};
  FakeAmdNavi3xCp compute0_cp{mmio, doorbells, 0x20, view(2), wb_words, kWbGpu, ib_words, kIbGpu};
  FakeAmdNavi3xCp compute1_cp{mmio, doorbells, 0x22, view(3), wb_words, kWbGpu, ib_words, kIbGpu};
  SdmaModel sdma_engine{doorbells, mmio, 0x30, view(4), wb_words, ib_words};
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  AmdNavi3xHub gfxhub{mmio, reg::hub::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2)};
  drivertest::DmaArena allocator{16u << 20};
  AmdNavi3xKernelRings rings{gc, allocator, time, 50'000};
  Host host;
  CsDeviceConfig config;
  UniquePointer<AmdNavi3xCs> cs;
  amd_core::SchedContext context{0, false};
  amd_core::SchedEntity* entities[5] = {};

  ArrayView<uint32_t> view(uint32_t i) { return ArrayView<uint32_t>(words[i].data(), words[i].size()); }

  explicit Rig(bool f32 = false) {
    amd_core::AmdCoreRing* all[5] = {&gfx0, &gfx1, &compute0, &compute1, &sdma};
    for (amd_core::AmdCoreRing* r : all) {
      CHECK(r->init() == amd_core::RingError::kNone);
      r->set_ready(true);
    }
    gfx0_cp.set_rptr_slot(gfx0.rptr_slot());
    gfx1_cp.set_rptr_slot(gfx1.rptr_slot());
    compute0_cp.set_rptr_slot(compute0.rptr_slot());
    compute1_cp.set_rptr_slot(compute1.rptr_slot());
    KernelQueueSlot g0, g1, c0, c1;
    g0.type = g1.type = amd_core::MesQueueType::kGfx;
    g1.pipe = 1;
    c0.type = c1.type = amd_core::MesQueueType::kCompute;
    c0.me = c1.me = 1;
    c1.pipe = 1;
    CHECK(rings.add_cp_ring(gfx0, g0) && rings.add_cp_ring(gfx1, g1) && rings.add_cp_ring(compute0, c0) && rings.add_cp_ring(compute1, c1) &&
          rings.add_sdma_ring(sdma, 0));
    config.gc = amd_core::IpVersion{11, 0, 0};
    config.total_cus = kTotalCus;
    config.f32_firmware = f32;
    cs = UniquePointer<AmdNavi3xCs>::make(allocator, allocator, rings, gc, &gfxhub, time, host, config);
    CHECK(cs && cs->init());
    for (uint32_t i = 0; i < 5; ++i) {
      entities[i] = cs->scheduler(i)->create_entity(amd_core::SchedPriority::kNormal, &context);
      CHECK(entities[i] != nullptr);
    }
  }
  ~Rig() {
    // (the entities' schedulers go with the CS device)
    cs = UniquePointer<AmdNavi3xCs>();
  }
  // A NOP IB at `offset` words (4 PM4 words, or 8 SDMA NOP words on 32 bytes).
  amd_core::AmdCsIb ib(uint32_t offset, bool sdma_ring, uint32_t flags = 0) {
    if (sdma_ring) {
      for (uint32_t i = 0; i < 8; ++i) ib_words[offset + i] = 0;
      return amd_core::AmdCsIb{kIbGpu + 4ull * offset, 8, flags};
    }
    ib_words[offset] = type3_header(0x10, 2);
    return amd_core::AmdCsIb{kIbGpu + 4ull * offset, 4, flags};
  }
  struct Submitted {
    amd_core::AmdFenceRef finished;
    uint64_t cookie = 0;
  };
  struct JobSpec {
    uint32_t ring = kGfx0;
    std::vector<amd_core::AmdCsIb> ibs;
    uint64_t owner = 0x77, pd = 0x0000004000000001ull;
    amd_core::VmidResources resources;
    uint64_t user_fence = 0, user_value = 0;
  };
  uint32_t ip_of(uint32_t ring) const { return ring <= kGfx1 ? d::kAmdgpuHwIpGfx : ring <= kCompute1 ? d::kAmdgpuHwIpCompute : d::kAmdgpuHwIpDma; }
  Submitted push(const JobSpec& spec, amd_core::SchedEntity* entity = nullptr) {
    Submitted out;
    amd_core::AmdCsJob* job = cs->jobs().create();
    CHECK(job != nullptr);
    if (job == nullptr) return out;
    job->hw_ip = ip_of(spec.ring);
    job->ring = spec.ring;
    job->hub = 0;
    for (const amd_core::AmdCsIb& i : spec.ibs) CHECK(job->ibs.push_back(i));
    job->vm.owner = spec.owner;
    job->vm.pd_address = spec.pd;
    job->vm.pasid = 5;
    job->vm.ring = spec.ring;
    job->vm.resources = spec.resources;
    job->user_fence_address = spec.user_fence;
    job->user_fence_sequence = spec.user_value;
    out.finished = job->finished;
    out.cookie = amd_core::AmdCoreCsJobs::cookie_of(job);
    uint64_t fence = 0;
    CHECK(cs->scheduler(spec.ring)->push(entity != nullptr ? entity : entities[spec.ring], out.cookie,
                                         ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
    return out;
  }
  void run() {
    cs->run();
    cs->run();
  }
  uint32_t base_lo(uint32_t vmid) {
    uint32_t dword = 0;
    CHECK(gfxhub.dword(gfxhub.table().context0_base_lo, &dword, vmid * gfxhub.context_address_stride()));
    return static_cast<uint32_t>(mmio.peek(uint64_t{dword} * 4));
  }
  uint32_t base_hi(uint32_t vmid) {
    uint32_t dword = 0;
    CHECK(gfxhub.dword(gfxhub.table().context0_base_hi, &dword, vmid * gfxhub.context_address_stride()));
    return static_cast<uint32_t>(mmio.peek(uint64_t{dword} * 4));
  }
  uint32_t gc_register(reg::Reg r) { return static_cast<uint32_t>(mmio.peek(uint64_t{reg::gc_dword(r)} * 4)); }
};

uint32_t vmid_of_ib(const std::vector<uint32_t>& packet) { return (packet[3] >> 24) & 0xF; }

void test_table() {
  Rig rig;
  AmdNavi3xCs& cs = *rig.cs;
  CHECK(cs.count() == 5);
  // GFX: pipe 0 at the normal level, pipe 1 queue 0 is the high-priority ring (two gfx pipes).
  CHECK(cs.rings(d::kAmdgpuHwIpGfx, 0).size() == 1 && cs.rings(d::kAmdgpuHwIpGfx, 0)[0].id == kGfx0);
  CHECK(cs.rings(d::kAmdgpuHwIpGfx, 1).size() == 1 && cs.rings(d::kAmdgpuHwIpGfx, 1)[0].id == kGfx1);
  // COMPUTE: compute ring 0 is the high-priority one (more than one compute ring).
  CHECK(cs.rings(d::kAmdgpuHwIpCompute, 1).size() == 1 && cs.rings(d::kAmdgpuHwIpCompute, 1)[0].id == kCompute0);
  CHECK(cs.rings(d::kAmdgpuHwIpCompute, 0).size() == 1 && cs.rings(d::kAmdgpuHwIpCompute, 0)[0].id == kCompute1);
  CHECK(cs.rings(d::kAmdgpuHwIpDma, 0).size() == 1 && cs.rings(d::kAmdgpuHwIpDma, 0)[0].id == kSdma);
  CHECK(cs.rings(d::kAmdgpuHwIpDma, 1).empty() && cs.rings(d::kAmdgpuHwIpVcnDec, 0).empty() && cs.rings(d::kAmdgpuHwIpGfx, 2).empty());
  for (uint32_t ip = 0; ip < 3; ++ip) {
    for (const amd_core::AmdCsRing& r : cs.rings(ip, 0)) CHECK(r.scheduler == cs.scheduler(r.id) && r.hub == 0 && !r.no_user_fence);
  }
  // One VMID manager on GFXHUB with the graphics VMIDs 1 to 7.
  CHECK(cs.vmids(0) != nullptr && cs.vmids(1) == nullptr);
  CHECK(cs.vmids(0)->mask() == amd_core::vmid_partition(amd_core::IpVersion{11, 0, 0}, amd_core::VmidPolicy{}).graphics_mask);
  CHECK(cs.concurrent_flush() && !cs.sriov_vf() && !cs.ce_submissions_allowed() && cs.accel_working());
  // Each ring has its own invalidation engine.
  for (uint32_t i = 0; i < 5; ++i) CHECK(cs.job_ring(i)->config().vm_engine == i && cs.job_ring(i)->config().kernel_ring == i);
  CHECK(cs.job_ring(0)->config().gds_max_wave_id == kTotalCus * 32 - 1);

  // No kernel ring: nothing to build.
  drivertest::DmaArena arena{1u << 20};
  FakeDriverTime time;
  RegisterModel mmio("gc", 0x100000);
  AmdNavi3xGc gc(mmio, reg::GcHeader::Gc1100);
  AmdNavi3xKernelRings empty(gc, arena, time);
  Host host;
  AmdNavi3xCs none(arena, empty, gc, nullptr, time, host, CsDeviceConfig{});
  CHECK(!none.init() && !none.ready() && none.rings(0, 0).empty());
}

void test_gfx_frame() {
  Rig rig;
  Rig::JobSpec spec;
  spec.ring = kGfx0;
  spec.ibs = {rig.ib(0, false, d::kAmdgpuIbFlagPreempt), rig.ib(8, false, d::kAmdgpuIbFlagsSecure | d::kAmdgpuIbFlagEmitMemSync)};
  spec.resources.gds_base = 0x100;
  spec.resources.gds_size = 0x200;
  spec.resources.gws_base = 2;
  spec.resources.gws_size = 3;
  spec.resources.oa_base = 4;
  spec.resources.oa_size = 2;
  spec.user_fence = kIbGpu + 4ull * 64;   // a user-fence slot in the IB memory (8-byte aligned)
  spec.user_value = 0x0000000500000007ull;
  Rig::Submitted job = rig.push(spec);
  rig.run();
  CHECK(job.finished && job.finished->signaled() && job.finished->error() == 0);
  // The VM switch ran in the ring: the VMID's page-table base holds the page directory.
  const auto ibs = rig.gfx0_cp.packets_of(0x3F);
  CHECK(ibs.size() == 2);
  const uint32_t vmid = ibs.empty() ? 0 : vmid_of_ib(ibs[0]);
  CHECK(vmid >= 1 && vmid <= 7);
  CHECK(rig.base_lo(vmid) == 0x00000001u);
  // The GDS switch of 11.4 for that VMID.
  CHECK(rig.gc_register(AmdNavi3xGc::offset(rig.gc.at<reg::gc::GdsVmid0Base>(), 2 * vmid)) == 0x100);
  CHECK(rig.gc_register(AmdNavi3xGc::offset(rig.gc.at<reg::gc::GdsVmid0Size>(), 2 * vmid)) == 0x200);
  CHECK(rig.gc_register(AmdNavi3xGc::offset(rig.gc.at<reg::gc::GdsOaVmid0>(), vmid)) == ((1u << 6) - (1u << 4)));
  // CONTEXT_CONTROL with the context switch (the ring's first job).
  const auto cc = rig.gfx0_cp.packets_of(0x28);
  CHECK(cc.size() == 1 && cc[0][1] == 0x81018003u);
  // FRAME_CONTROL: begin, then end and a TMZ begin where the second IB is secure, then the TMZ end after the fence.
  const auto frames = rig.gfx0_cp.packets_of(0x90);
  CHECK(frames.size() == 4);
  if (frames.size() == 4) CHECK(frames[0][1] == 0 && frames[1][1] == (1u << 28) && frames[2][1] == 1u && frames[3][1] == (1u << 28 | 1u));
  // The IBs at the VMID; PRE_ENB only on the first.
  if (ibs.size() == 2) {
    CHECK(ibs[0][3] == (4u | vmid << 24 | 1u << 21) && ibs[1][3] == (4u | vmid << 24));
    CHECK(ibs[0][1] == static_cast<uint32_t>(kIbGpu) && ibs[1][1] == static_cast<uint32_t>(kIbGpu + 32));
  }
  // ACQUIRE_MEM of every cache (EMIT_MEM_SYNC).
  const auto acquire = rig.gfx0_cp.packets_of(0x58);
  CHECK(acquire.size() == 1 && acquire[0][7] == kAcquireMemGcrAll);
  // The user fence (64 bits, no interrupt) then the ring fence (32 bits, interrupt).
  const auto release = rig.gfx0_cp.packets_of(0x49);
  CHECK(release.size() == 2);
  if (release.size() == 2) {
    CHECK((release[0][2] >> 29) == 2 && ((release[0][2] >> 24) & 3) == 0 && release[0][3] == static_cast<uint32_t>(spec.user_fence));
    CHECK((release[1][2] >> 29) == 1 && ((release[1][2] >> 24) & 3) == 2);
  }
  CHECK(rig.ib_words[64] == 7 && rig.ib_words[65] == 5);
  CHECK(rig.cs->job_ring(kGfx0)->pending_vm_fences() == 0 && rig.cs->job_ring(kGfx0)->in_flight() == 0);
  CHECK(rig.gfx0_cp.bad == 0);

  // The same VM again: its VMID is kept without a flush or a context switch.
  const uint32_t writes_before = static_cast<uint32_t>(rig.gfx0_cp.packets_of(0x37).size());
  Rig::JobSpec again;
  again.ibs = {rig.ib(16, false)};
  again.resources = spec.resources;   // (another GDS partition would switch it again)
  Rig::Submitted second = rig.push(again);
  rig.run();
  CHECK(second.finished->signaled() && second.finished->error() == 0);
  CHECK(rig.gfx0_cp.packets_of(0x37).size() == writes_before);
  const auto cc2 = rig.gfx0_cp.packets_of(0x28);
  CHECK(cc2.size() == 2 && cc2[1][1] == 0x80000000u);
  const auto ibs2 = rig.gfx0_cp.packets_of(0x3F);
  CHECK(ibs2.size() == 3 && vmid_of_ib(ibs2[2]) == vmid);

  // Another VM: a VMID flushed for its page directory, and the context switched again.
  Rig::JobSpec other;
  other.ibs = {rig.ib(24, false)};
  other.owner = 0x88;
  other.pd = 0x0000005000000001ull;
  Rig::Submitted third = rig.push(other);
  rig.run();
  CHECK(third.finished->signaled() && third.finished->error() == 0);
  const auto ibs3 = rig.gfx0_cp.packets_of(0x3F);
  const uint32_t vmid3 = ibs3.size() == 4 ? vmid_of_ib(ibs3[3]) : 0;
  // (the most recently used idle VMID may be taken again, flushed for the new page directory)
  CHECK(vmid3 != 0 && rig.base_lo(vmid3) == 0x00000001u && rig.base_hi(vmid3) == 0x50u);
  const auto cc3 = rig.gfx0_cp.packets_of(0x28);
  CHECK(cc3.size() == 3 && cc3[2][1] == 0x81018003u);
}

void test_f32_de_meta() {
  Rig rig(true);
  // F32 firmware with a CSA (CP_GFX_SHADOW): the DE-meta write precedes the IB.
  amd_core::AmdCsJob* job = rig.cs->jobs().create();
  CHECK(job != nullptr);
  if (job == nullptr) return;
  job->hw_ip = d::kAmdgpuHwIpGfx;
  CHECK(job->ibs.push_back(rig.ib(0, false)));
  job->vm.owner = 0x77;
  job->vm.pd_address = 0x0000004000000001ull;
  job->csa_va = 0x0000700000000000ull;
  amd_core::AmdFenceRef finished = job->finished;
  uint64_t fence = 0;
  CHECK(rig.cs->scheduler(kGfx0)->push(rig.entities[kGfx0], amd_core::AmdCoreCsJobs::cookie_of(job), ArrayView<const amd_core::SchedDependency>(),
                                       &fence) == 0);
  rig.run();
  CHECK(finished->signaled() && finished->error() == 0);
  bool meta = false;
  for (const auto& p : rig.gfx0_cp.packets_of(0x37)) meta |= ((p[1] >> 8) & 0xF) == 8 && p[2] == static_cast<uint32_t>(0x0000700000000000ull + 256);
  CHECK(meta);
  // Without a CSA there is no record to write: no DE-meta.
  Rig::JobSpec plain;
  plain.ibs = {rig.ib(8, false)};
  const uint32_t before = static_cast<uint32_t>(rig.gfx0_cp.packets_of(0x37).size());
  Rig::Submitted second = rig.push(plain);
  rig.run();
  CHECK(second.finished->signaled() && second.finished->error() == 0 && rig.gfx0_cp.packets_of(0x37).size() == before);
}

void test_compute_frame() {
  Rig rig;
  Rig::JobSpec spec;
  spec.ring = kCompute1;
  spec.ibs = {rig.ib(0, false, d::kAmdgpuIbFlagResetGdsMaxWaveId)};
  Rig::Submitted job = rig.push(spec);
  rig.run();
  CHECK(job.finished->signaled() && job.finished->error() == 0);
  CHECK(rig.gc_register(rig.gc.at<reg::gc::GdsComputeMaxWaveId>()) == kTotalCus * 32 - 1);
  const auto ibs = rig.compute1_cp.packets_of(0x3F);
  CHECK(ibs.size() == 1 && (ibs[0][3] & (1u << 23)) != 0 && vmid_of_ib(ibs[0]) != 0);
  // No CONTEXT_CONTROL or FRAME_CONTROL on a compute ring.
  CHECK(rig.compute1_cp.packets_of(0x28).empty() && rig.compute1_cp.packets_of(0x90).empty());

  // A secure compute IB cannot be carried: a fence-only frame, EINVAL, nothing of it ran.
  Rig::JobSpec secure;
  secure.ring = kCompute1;
  secure.ibs = {rig.ib(8, false, d::kAmdgpuIbFlagsSecure)};
  Rig::Submitted refused = rig.push(secure);
  rig.run();
  CHECK(refused.finished->signaled() && refused.finished->error() == kEinval);
  CHECK(rig.cs->job_ring(kCompute1)->refused() == 1 && rig.compute1_cp.packets_of(0x3F).size() == 1);
  amd_core::AmdCoreFences* fences = rig.rings.fences(kCompute1);
  CHECK(fences->process() == fences->last_emitted() && fences->last_emitted() == 2);

  // An IB longer than the packet's 20-bit size: EINVAL too.
  Rig::JobSpec huge;
  huge.ring = kCompute1;
  huge.ibs = {amd_core::AmdCsIb{kIbGpu, 0x100000, 0}};
  Rig::Submitted big = rig.push(huge);
  rig.run();
  CHECK(big.finished->signaled() && big.finished->error() == kEinval && rig.cs->job_ring(kCompute1)->refused() == 2);
}

void test_sdma_frame() {
  Rig rig;
  Rig::JobSpec spec;
  spec.ring = kSdma;
  spec.ibs = {rig.ib(0, true)};
  spec.user_fence = kIbGpu + 4ull * 128;
  spec.user_value = 0x0000000900000003ull;
  Rig::Submitted job = rig.push(spec);
  rig.run();
  CHECK(job.finished->signaled() && job.finished->error() == 0);
  // The VM switch (the two base words through SRBM_WRITE, the invalidation), the INDIRECT, the user fence as two FENCEs, the ring fence
  // and its TRAP.
  CHECK(rig.sdma_engine.srbm == 2 && rig.sdma_engine.invalidations == 1 && rig.sdma_engine.indirects == 1);
  CHECK(rig.sdma_engine.fences == 3 && rig.sdma_engine.traps == 1 && rig.sdma_engine.unknown == 0);
  CHECK(rig.ib_words[128] == 3 && rig.ib_words[129] == 9);
  const uint32_t vmid = rig.cs->vmids(0) != nullptr ? 0 : 0;
  (void)vmid;
  // The IB at a non-zero VMID (INDIRECT's VMID field).
  const amd_core::packet::SdmaLayout& l = amd_core::sdma_layout(amd_core::SdmaVersion::k6);
  CHECK(((rig.sdma_engine.last_ib_header >> l.indirect_vmid.shift) & 0xF) != 0);

  // An IB that is not on 32 bytes: EINVAL through a fence-only frame.
  Rig::JobSpec bad;
  bad.ring = kSdma;
  bad.ibs = {amd_core::AmdCsIb{kIbGpu + 4, 8, 0}};
  Rig::Submitted refused = rig.push(bad);
  rig.run();
  CHECK(refused.finished->signaled() && refused.finished->error() == kEinval && rig.sdma_engine.indirects == 1);
  CHECK(rig.cs->job_ring(kSdma)->refused() == 1);
}

void test_unknown_and_stopped() {
  Rig rig;
  // A cookie the store does not know: the ring still retires it (fence only), and nothing else happens.
  uint64_t fence = 0;
  CHECK(rig.cs->scheduler(kGfx0)->push(rig.entities[kGfx0], 0x1234, ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
  rig.run();
  CHECK(rig.cs->job_ring(kGfx0)->refused() == 1 && rig.cs->scheduler(kGfx0)->in_flight() == 0 && rig.cs->scheduler(kGfx0)->queued() == 0);
  CHECK(rig.gfx0_cp.packets_of(0x3F).empty());

  // A stopped kernel ring keeps the job queued; after the restart it runs.
  rig.rings.stop(kGfx0);
  Rig::JobSpec spec;
  spec.ibs = {rig.ib(0, false)};
  Rig::Submitted job = rig.push(spec);
  rig.run();
  CHECK(!job.finished->signaled() && rig.cs->scheduler(kGfx0)->queued() == 1);
  rig.rings.restart(kGfx0, false);
  rig.run();
  CHECK(job.finished->signaled() && job.finished->error() == 0);

  // A stalled engine fills the ring's fence slots: further jobs wait in the scheduler (hw_submissions in flight), nothing is lost.
  rig.gfx0_cp.stalled = true;
  std::vector<Rig::Submitted> jobs;
  for (uint32_t i = 0; i < 6; ++i) {
    Rig::JobSpec s;
    s.ibs = {rig.ib(8 + 8 * i, false)};
    jobs.push_back(rig.push(s));
  }
  rig.run();
  CHECK(rig.cs->scheduler(kGfx0)->in_flight() >= 1 && rig.cs->scheduler(kGfx0)->queued() >= 1);
  rig.gfx0_cp.stalled = false;
  rig.gfx0.publish();
  for (uint32_t i = 0; i < 8; ++i) rig.run();
  for (const Rig::Submitted& s : jobs) CHECK(s.finished->signaled() && s.finished->error() == 0);
}

// Kernel jobs and CS jobs share the ring's timeline, and resubmit() leaves the CS jobs to their scheduler.
void test_shared_timeline_and_resubmit() {
  Rig rig;
  const JobIb kernel_ib{kIbGpu + 4ull * 200, 4};
  rig.ib_words[200] = type3_header(0x10, 2);
  uint64_t k1 = 0;
  CHECK(rig.rings.submit(kGfx0, ArrayView<const JobIb>(&kernel_ib, 1), &k1) == RingSubmitStatus::kOk && k1 == 1);
  Rig::JobSpec spec;
  spec.ibs = {rig.ib(0, false)};
  Rig::Submitted job = rig.push(spec);
  rig.run();
  CHECK(job.finished->signaled() && rig.rings.fences(kGfx0)->last_emitted() == 2 && rig.rings.scheduled_job(kGfx0, 2) &&
        !rig.rings.scheduled_job(kGfx0, 1) && !rig.rings.scheduled_job(kGfx0, 9));
  CHECK(rig.rings.wait(kGfx0, k1, 1000) == RingSubmitStatus::kOk);

  // Stalled: a kernel job, a CS job and another CS job; the queue is programmed again and resubmit() writes the kernel job only, then
  // one fence for the CS tail so the timeline completes.
  rig.gfx0_cp.stalled = true;
  uint64_t k2 = 0;
  CHECK(rig.rings.submit(kGfx0, ArrayView<const JobIb>(&kernel_ib, 1), &k2) == RingSubmitStatus::kOk && k2 == 3);
  Rig::JobSpec a, b;
  a.ibs = {rig.ib(8, false)};
  b.ibs = {rig.ib(16, false)};
  Rig::Submitted ja = rig.push(a), jb = rig.push(b);
  rig.run();
  CHECK(rig.rings.fences(kGfx0)->last_emitted() == 5 && rig.rings.scheduled_job(kGfx0, 4) && rig.rings.scheduled_job(kGfx0, 5));
  rig.rings.stop(kGfx0);
  rig.cs->freeze_all();
  CHECK(rig.cs->job_ring(kGfx0)->frozen());
  CHECK(rig.gfx0.init() == amd_core::RingError::kNone);
  rig.gfx0_cp.restart();
  rig.gfx0_cp.stalled = false;
  const uint32_t ib_packets = static_cast<uint32_t>(rig.gfx0_cp.packets_of(0x3F).size());
  CHECK(rig.rings.resubmit(kGfx0, false) == 1);
  rig.rings.restart(kGfx0, true);
  // Only the kernel job's IB ran; the timeline reached the last emitted sequence.
  CHECK(rig.gfx0_cp.packets_of(0x3F).size() == ib_packets + 1);
  CHECK(rig.rings.fences(kGfx0)->process() == 5 && rig.rings.wait(kGfx0, k2, 1000) == RingSubmitStatus::kOk);
  // The frozen ring did not let the scheduler retire the CS jobs as done.
  rig.cs->run();
  CHECK(!ja.finished->signaled() && !jb.finished->signaled());
  // The scheduler's restart emits them anew (sequences 6 and 7), and they run.
  rig.cs->restart(kGfx0, true, true);
  CHECK(!rig.cs->job_ring(kGfx0)->frozen());
  rig.run();
  CHECK(ja.finished->signaled() && ja.finished->error() == 0 && jb.finished->signaled() && jb.finished->error() == 0);
  CHECK(rig.rings.fences(kGfx0)->last_emitted() == 7 && rig.gfx0_cp.packets_of(0x3F).size() == ib_packets + 3);
}

// --- recovery --------------------------------------------------------------------------------------------------------------------------

struct Block final : amd_core::IAmdBlock {
  explicit Block(amd_core::BlockGroup g) : grp(g) {}
  amd_core::BlockGroup grp;
  amd_core::BlockGroup group() const override { return grp; }
  bool sw_init() override { return true; }
  bool hw_init() override { return true; }
  bool late_init() override { return true; }
  void set_clock_gating(bool) override {}
  void set_power_gating(bool) override {}
  bool suspend() override { return true; }
  bool resume() override { return true; }
  void hw_fini() override {}
  void sw_fini() override {}
};

struct Platform final : amd_core::IBringUpPlatform {
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override { return true; }
  bool create_ib_pools() override { return true; }
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override {}
};

struct Engines final : IRecoveryEngines {
  explicit Engines(Rig& r) : rig(r) {}
  Rig& rig;
  std::vector<uint32_t> killed;
  bool queue_reset_ok = true, chip_ok = true, wipe_gart = false;
  uint32_t queue_resets = 0, chip_resets = 0;
  std::vector<uint8_t> gart = std::vector<uint8_t>(64, 0x5A);
  bool soft_recovery_supported() override { return true; }
  void kill_waves(uint32_t vmid) override { killed.push_back(vmid); }
  bool reset_queue(uint32_t ring, uint32_t* affected) override {
    ++queue_resets;
    *affected = 0;
    if (!queue_reset_ok) return false;
    reprogram(ring);
    *affected = 1u << ring;
    return true;
  }
  bool soft_reset(uint32_t, uint32_t* affected) override {
    *affected = 0;
    return false;
  }
  bool reset_chip(amd_core::ResetMethod) override {
    ++chip_resets;
    if (!chip_ok) return false;
    for (uint32_t i = 0; i < 5; ++i) reprogram(i);
    if (wipe_gart) std::fill(gart.begin(), gart.end(), 0);
    return true;
  }
  bool post() override { return true; }
  ConstByteView gart_table() override { return ConstByteView(gart.data(), gart.size()); }
  void vram_lost() override { ++rig.host.lost; }
  ArrayView<uint32_t> ib_test_memory(uint64_t* gpu) override {
    *gpu = kIbGpu + 4ull * kTestOffsetWords;
    return ArrayView<uint32_t>(rig.ib_words.data() + kTestOffsetWords, AmdNavi3xKernelRings::kIbTestWords);
  }
  void reprogram(uint32_t i) {
    amd_core::AmdCoreRing* r[5] = {&rig.gfx0, &rig.gfx1, &rig.compute0, &rig.compute1, &rig.sdma};
    CHECK(r[i]->init() == amd_core::RingError::kNone);
    r[i]->set_ready(true);
    FakeAmdNavi3xCp* cp[4] = {&rig.gfx0_cp, &rig.gfx1_cp, &rig.compute0_cp, &rig.compute1_cp};
    if (i < 4) {
      cp[i]->restart();
      cp[i]->stalled = false;
    } else {
      rig.sdma_engine.restart();
      rig.sdma_engine.stalled = false;
    }
  }
};

struct RecoveryRig {
  Rig rig;
  Block common{amd_core::BlockGroup::kCommon}, gmc{amd_core::BlockGroup::kGmc}, ih{amd_core::BlockGroup::kIh}, gfxb{amd_core::BlockGroup::kGc},
      sdmab{amd_core::BlockGroup::kSdma};
  amd_core::IAmdBlock* list[5] = {&common, &gmc, &ih, &gfxb, &sdmab};
  Platform platform;
  amd_core::AmdCoreBringUp blocks{ArrayView<amd_core::IAmdBlock* const>(list, 5), platform, true, false};
  amd_core::ResetMagic magic;
  Engines engines{rig};
  AmdNavi3xRecovery recovery{rig.rings, engines, blocks, magic, rig.time, amd_core::ResetMethod::kMode2};
  RecoveryRig() {
    CHECK(blocks.init().ok && blocks.late_init().ok && magic.record(engines.gart_table()));
    recovery.set_schedulers(rig.cs.get());
  }
  ~RecoveryRig() { recovery.set_schedulers(nullptr); }
};

void test_recovery_queue_reset() {
  RecoveryRig r;
  Rig& rig = r.rig;
  rig.gfx0_cp.stalled = true;
  Rig::JobSpec hung, innocent;
  hung.ibs = {rig.ib(0, false)};
  innocent.ibs = {rig.ib(8, false)};
  Rig::Submitted guilty = rig.push(hung);
  Rig::Submitted next = rig.push(innocent);
  rig.run();
  const Optional<AmdNavi3xJobRing::InFlight> oldest = rig.cs->job_ring(kGfx0)->oldest();
  CHECK(oldest && oldest->sequence == 1 && oldest->vmid != 0);
  // Not hung yet.
  CHECK(!r.recovery.check());
  rig.time.advance(60'000);
  const Optional<RecoveryReport> report = r.recovery.check();
  CHECK(report && report->result.recovered && report->result.level == amd_core::RecoveryLevel::kQueueReset && report->ring == kGfx0 &&
        report->guilty == 1);
  // Soft recovery killed the waves of the CS job's VMID first.
  CHECK(!r.engines.killed.empty() && r.engines.killed[0] == (oldest ? oldest->vmid : 0));
  CHECK(r.engines.queue_resets == 1);
  rig.run();
  // The guilty job finishes with ETIME and is not run again; the innocent one is emitted anew and completes.
  CHECK(guilty.finished->signaled() && guilty.finished->error() == kEtime);
  CHECK(next.finished->signaled() && next.finished->error() == 0);
  CHECK(rig.gfx0_cp.packets_of(0x3F).size() == 1);
  // The ring takes work again.
  Rig::JobSpec later;
  later.ibs = {rig.ib(16, false)};
  Rig::Submitted after = rig.push(later);
  rig.run();
  CHECK(after.finished->signaled() && after.finished->error() == 0);
}

void test_recovery_full_reset_vram_lost() {
  RecoveryRig r;
  Rig& rig = r.rig;
  r.engines.queue_reset_ok = false;
  r.engines.wipe_gart = true;
  rig.gfx0_cp.stalled = true;
  rig.compute1_cp.stalled = true;
  Rig::JobSpec hung, other;
  hung.ibs = {rig.ib(0, false)};
  other.ring = kCompute1;
  other.ibs = {rig.ib(8, false)};
  Rig::Submitted guilty = rig.push(hung);
  Rig::Submitted bystander = rig.push(other);
  rig.run();
  rig.time.advance(60'000);
  const Optional<RecoveryReport> report = r.recovery.check();
  CHECK(report && report->result.recovered && report->result.level == amd_core::RecoveryLevel::kFullReset && report->result.vram_lost);
  if (report && !report->result.recovered)
    printf("full reset: level %u step %u ib failures %u\n", static_cast<unsigned>(report->result.level),
           static_cast<unsigned>(report->result.failed_step), report->ib_test_failures);
  CHECK(rig.host.lost.load() == 1);
  rig.run();
  // Lost VRAM: the CS jobs are emitted as fences only and cancelled.
  CHECK(guilty.finished->signaled() && guilty.finished->error() == kEcanceled);
  CHECK(bystander.finished->signaled() && bystander.finished->error() == kEcanceled);
  // Neither job's IB ran (only the IB test's did).
  bool job_ib_ran = false;
  for (const auto& p : rig.gfx0_cp.packets_of(0x3F)) job_ib_ran |= p[1] == static_cast<uint32_t>(kIbGpu);
  for (const auto& p : rig.compute1_cp.packets_of(0x3F)) job_ib_ran |= p[1] == static_cast<uint32_t>(kIbGpu + 32);
  CHECK(!job_ib_ran);
  // The guilty context was blamed (karma).
  CHECK(rig.context.karma() >= 1 && rig.context.guilty());
}

void test_device_lost() {
  RecoveryRig r;
  Rig& rig = r.rig;
  r.engines.queue_reset_ok = false;
  r.engines.chip_ok = false;
  rig.gfx0_cp.stalled = true;
  Rig::JobSpec hung, queued;
  hung.ibs = {rig.ib(0, false)};
  Rig::Submitted guilty = rig.push(hung);
  rig.run();
  rig.time.advance(60'000);
  const Optional<RecoveryReport> report = r.recovery.check();
  CHECK(report && !report->result.recovered && r.recovery.lost());
  CHECK(guilty.finished->signaled() && guilty.finished->error() == kEnodev);
  CHECK(!rig.cs->accel_working());
  // Later pushes are refused by the dead scheduler.
  amd_core::AmdCsJob* job = rig.cs->jobs().create();
  CHECK(job != nullptr);
  uint64_t fence = 0;
  if (job != nullptr) {
    CHECK(rig.cs->scheduler(kGfx0)->push(rig.entities[kGfx0], amd_core::AmdCoreCsJobs::cookie_of(job),
                                         ArrayView<const amd_core::SchedDependency>(), &fence) == amd_core::sched_err::kEnodev);
    rig.cs->jobs().abandon(job, kEnodev);
  }
}

// Four threads push jobs on their own entities of one gfx ring and of the SDMA ring while a fifth runs the schedulers.
void test_threads() {
  Rig rig;
  constexpr uint32_t kThreads = 4, kJobs = 40;
  amd_core::SchedContext contexts[kThreads] = {{0, false}, {0, false}, {0, false}, {0, false}};
  amd_core::SchedEntity* entities[kThreads] = {};
  for (uint32_t t = 0; t < kThreads; ++t) {
    const uint32_t ring = t % 2 == 0 ? kGfx0 : kSdma;
    entities[t] = rig.cs->scheduler(ring)->create_entity(amd_core::SchedPriority::kNormal, &contexts[t]);
    CHECK(entities[t] != nullptr);
  }
  for (uint32_t i = 0; i < 64; i += 8) {
    rig.ib(i, false);
    rig.ib(512 + i, true);
  }
  std::atomic<bool> done{false};
  std::vector<std::vector<amd_core::AmdFenceRef>> fences(kThreads);
  std::thread runner([&] {
    while (!done.load()) {
      rig.cs->run();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> pushers;
  std::mutex create_lock;   // (the store is thread-safe; the test's spec building is not shared)
  for (uint32_t t = 0; t < kThreads; ++t) {
    pushers.emplace_back([&, t] {
      const bool sdma = t % 2 != 0;
      for (uint32_t j = 0; j < kJobs; ++j) {
        Rig::JobSpec spec;
        spec.ring = sdma ? kSdma : kGfx0;
        spec.owner = 0x100 + t;
        spec.pd = (0x40ull + t) << 32 | 1;
        spec.ibs = {amd_core::AmdCsIb{kIbGpu + 4ull * ((sdma ? 512 : 0) + 8 * (j % 8)), sdma ? 8u : 4u, 0}};
        Rig::Submitted s = rig.push(spec, entities[t]);
        fences[t].push_back(s.finished);
      }
    });
  }
  for (std::thread& p : pushers) p.join();
  for (uint32_t i = 0; i < 2000; ++i) {
    bool all = true;
    for (const auto& list : fences) {
      for (const amd_core::AmdFenceRef& f : list) all &= f && f->signaled();
    }
    if (all) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  done.store(true);
  runner.join();
  rig.run();
  uint32_t ok = 0;
  for (const auto& list : fences) {
    for (const amd_core::AmdFenceRef& f : list) ok += f && f->signaled() && f->error() == 0;
  }
  CHECK(ok == kThreads * kJobs);
  for (uint32_t t = 0; t < kThreads; ++t) rig.cs->scheduler(t % 2 == 0 ? kGfx0 : kSdma)->destroy_entity(entities[t], 0);
}

}  // namespace

int main() {
  test_table();
  test_gfx_frame();
  test_f32_de_meta();
  test_compute_frame();
  test_sdma_frame();
  test_unknown_and_stopped();
  test_shared_timeline_and_resubmit();
  test_recovery_queue_reset();
  test_recovery_full_reset_vram_lost();
  test_device_lost();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi3xCsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xCsTest: all passed\n");
  return 0;
}
