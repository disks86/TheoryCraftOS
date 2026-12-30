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

// The rig of the xe backend's kernel clients (IntelXe2RenderQueue, IntelXe2GraphicsDevice): an Xe2 integrated part with the GuC CT
// model and command-streamer model of the submission test on both GTs, the migration engine, the submission backend and an
// IntelXe2XeBackend without a process side (the kernel's own client: no userptr, no user fences). The includer defines CHECK.
// The render engine's on_ppgtt_batch hook sees every PPGTT batch it starts; it runs with the backend's lock held (submit calls into
// the engine), so a hook reads the VM's root before (`root`) and walks the tables directly (xe2_walk), never through the backend.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <functional>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Engine.hpp"
#include "FakeIntelXe2PageWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeBackend.hpp"

namespace xe2rig {

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;

constexpr uint64_t kFloor = 0x200000;

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { free(p); }
};

inline Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

// One GT's GuC with the scheduler and command-streamer model (as in IntelXe2SubmissionTest).
struct GucSide final : IUcCtListener {
  IntelXe2Submission* sub = nullptr;
  Gt gt;
  FakeIntelUcGuc guc;
  FakeIntelUcCtGuc ct_model;
  UcMmioTransport mmio;
  UcCtChannel ct;
  FakeIntelXe2Engine engine;
  GucSide(Gt which, FakeDriverTime& time, FakeIntelUcGgtt& ggtt, const UcPlatform& p)
      : gt(which), guc(time), ct_model(guc, ggtt), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kGucGgttTop), engine(ggtt) {
    ct_model.on_message = [this](const FakeIntelUcCtGuc::Message& m) { return engine.handle(m); };
    ct.set_listener(this);
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (sub) (void)sub->on_guc_event(gt, action, data0, payload);
  }
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override {
    if (sub) (void)sub->on_fast_request_failed(gt, fence, action, error, hint);
  }
  void on_broken(UcCtBreak) override {}
};

struct FakeTlb final : IXe2VmTlb {
  std::mutex m;
  uint32_t calls = 0;
  bool fail = false;
  bool invalidate_vm(uint32_t, uint64_t, uint64_t) override {
    std::lock_guard<std::mutex> g(m);
    ++calls;
    return !fail;
  }
};

struct Part {
  uint16_t device = 0x64A0;   // Lunar Lake
  uint32_t graphics = 2004, media = 2000;
  uint32_t batch_slots = 2;
};

struct Rig final : IXe2SubmissionHost {
  Part part;
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  HeapAllocator heap;
  DmaArena arena;
  UcPlatform platform;
  Xe2Identity identity;
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Steering steering;
  GucSide primary;
  GucSide media;
  EngineMask engines = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Vcs0) |
                       engine_bit(EngineId::Vecs0);
  IntelXe2Migrate migrate{arena};
  Optional<IntelXe2Submission> sub;
  FakeTlb tlb;
  Optional<IntelXe2XeBackend> be;

  static UcPlatform make_platform() {
    UcPlatform p;
    p.platform = UcPlatformId::LunarLake;
    p.graphics_ip = 2004;
    p.media_ip = 2000;
    return p;
  }
  explicit Rig(const Part& p = Part(), uint64_t job_timeout_us = kXe2JobTimeoutUs, uint64_t arena_bytes = 256ull << 20)
      : part(p), arena(arena_bytes), platform(make_platform()), identity(identity_of(p.device, p.graphics, p.media)),
        steering(mmio, time, static_cast<uint16_t>(p.graphics), static_cast<uint16_t>(p.media)), primary(Gt::Primary, time, ggtt, platform),
        media(Gt::Media, time, ggtt, platform) {
    Xe2Topology topo;
    topo.gt = Gt::Primary;
    topo.geometry_dss[0] = 0xF;
    topo.l3_banks[0] = 0x1;
    steering.set_targets(Gt::Primary, compute_steer_targets(topo, static_cast<uint16_t>(p.graphics), 4));
    Xe2MigrateConfig mc;
    mc.graphics_version = static_cast<uint16_t>(p.graphics);
    mc.discrete = false;
    mc.local_memory_bytes = 0;
    mc.uncached_pat_index = 3;
    mc.write_back_pat_index = 0;
    mc.local_pat_index = 3;
    mc.system_pat_index = 1;
    mc.mocs = 2;
    mc.batch_slots = p.batch_slots;
    mc.flat_ccs = false;
    CHECK(migrate.initialize(mc) == PtStatus::Ok);
    Xe2SubmissionParts parts;
    parts.identity = &identity;
    parts.ggtt = &ggtt;
    parts.time = &time;
    parts.allocator = &heap;
    parts.host = this;
    parts.steering = &steering;
    parts.migrate[0] = &migrate;
    Xe2SubmissionConfig config;
    config.engines = engines;
    config.job_timeout_us = job_timeout_us;
    sub.emplace(parts, config);
    primary.sub = &*sub;
    media.sub = &*sub;
    Xe2XeBackendParts bp;
    bp.identity = &identity;
    bp.submission = &*sub;
    bp.allocator = &arena;
    bp.time = &time;
    bp.tlb = &tlb;
    bp.processes = nullptr;
    bp.vram = nullptr;
    bp.migrate = &migrate;
    Xe2XeBackendConfig bc;
    bc.flat_ccs = false;
    be.emplace(bp, bc);
  }
  ~Rig() {
    be.reset();
    primary.sub = nullptr;
    media.sub = nullptr;
  }
  GucSide& side(Gt gt) { return gt == Gt::Media ? media : primary; }
  UcCtChannel* guc_ct(Gt gt) override { return &side(gt).ct; }
  UcVersion guc_submission_version(Gt) override { return UcVersion{1, 20, 0, 0}; }
  uint64_t guc_ggtt_floor(Gt) override { return kFloor; }
  bool workaround_target(Gt gt, Xe2WaTarget* out) override {
    out->identity = &identity;
    out->gt = gt;
    out->engines = engines;
    return true;
  }
  void request_gt_reset(Gt) override {}
  // The root of a VM's page tables, and a GPU address translated through them.
  uint64_t root(uint64_t vm_token) {
    IntelXe2XeBackend::VmInfo info;
    CHECK(be->vm_info(vm_token, &info));
    return info.root;
  }
  Xe2Walk walk(uint64_t vm_token, uint64_t va) { return xe2_walk(arena, root(vm_token), va); }
  void settle(uint32_t rounds = 6) {
    for (uint32_t i = 0; i < rounds; ++i) be->poll();
  }
};

}  // namespace xe2rig
