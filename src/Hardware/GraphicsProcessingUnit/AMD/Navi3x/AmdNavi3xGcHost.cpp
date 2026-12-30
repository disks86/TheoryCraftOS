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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"

namespace hardware::amd_navi3x {

namespace {

namespace gcr = reg::gc;
using amd_core::AmdCoreRing;
using amd_core::RingType;

RingType ring_type_for(amd_core::MesQueueType type) {
  return type == amd_core::MesQueueType::kGfx ? RingType::kGfx : RingType::kCompute;
}

uint32_t ring_bytes(const AmdCoreRing& ring) { return ring.size_words() * 4; }

// The ring's doorbell must be the 32-bit slot of its 4.1 index, rung with a 64-bit write.
bool doorbell_matches(const AmdCoreRing& ring, uint32_t index) {
  const amd_core::RingConfig& c = ring.config();
  return c.use_doorbell & c.doorbell_64 & (c.doorbell_slot == doorbell::slot(index));
}

}  // namespace

const char* gc_host_status_name(GcHostStatus status) {
  switch (status) {
    case GcHostStatus::kOk: return "ok";
    case GcHostStatus::kBadConfig: return "bad configuration";
    case GcHostStatus::kRing: return "ring init failed";
    case GcHostStatus::kMqd: return "MQD build failed";
    case GcHostStatus::kLoad: return "register step failed";
    case GcHostStatus::kMap: return "queue mapping failed";
    case GcHostStatus::kRingTest: return "ring test failed";
    case GcHostStatus::kClearState: return "clear state not submitted";
    case GcHostStatus::kNoSmu: return "no SMU firmware loader";
    case GcHostStatus::kSmu: return "SMU firmware load failed";
    case GcHostStatus::kReset: return "queue reset failed";
  }
  return "unknown";
}

bool AmdNavi3xGcHost::fail(GcHostStatus status) {
  status_ = status;
  return false;
}

bool AmdNavi3xGcHost::check_config() const {
  const GcHostConfig& c = config_;
  if (c.chip == nullptr || c.kiq.ring == nullptr || c.kiq.kiq == nullptr) [[unlikely]] return false;
  if (c.kiq.ring->type() != RingType::kKiq) [[unlikely]] return false;
  if (!doorbell_matches(*c.kiq.ring, c.mes_kiq ? doorbell::kMesKiq : doorbell::kKiq)) [[unlikely]] return false;
  if (c.rings.size() > kMaxRings) [[unlikely]] return false;
  if (!c.mes_kiq) {
    if (c.kiq.legacy_pipe >= c.chip->compute_pipes || c.kiq.legacy_queue >= c.chip->compute_queues_per_pipe) [[unlikely]] return false;
  }
  for (const GcHostRing& r : c.rings) {
    if (r.ring == nullptr || r.ring->type() != ring_type_for(r.slot.type)) [[unlikely]] return false;
    if (!doorbell_matches(*r.ring, r.slot.doorbell_index)) [[unlikely]] return false;
    // The legacy KIQ's HQD must not be one a kernel compute ring is mapped to.
    const bool same_hqd = r.slot.type == amd_core::MesQueueType::kCompute && r.slot.me == kComputeMe && r.slot.pipe == c.kiq.legacy_pipe &&
                          r.slot.queue == c.kiq.legacy_queue;
    if (!c.mes_kiq && same_hqd) [[unlikely]] return false;
  }
  return true;
}

bool AmdNavi3xGcHost::load_smu_firmware() {
  if (config_.smu == nullptr) [[unlikely]] return fail(GcHostStatus::kNoSmu);
  if (!config_.smu->load_smu_firmware()) [[unlikely]] return fail(GcHostStatus::kSmu);
  status_ = GcHostStatus::kOk;
  return true;
}

bool AmdNavi3xGcHost::build_kiq_mqd() {
  const GcHostKiq& k = config_.kiq;
  // The KIQ's fence timeline (AmdCoreFences) was built on the ring's fence slot, so the ring was initialised by its owner already. Its
  // init() gives the slots back and takes the lowest free ones again; should that move the fence slot, the KIQ would watch the wrong
  // slot, so the start is refused (see R7 in the status file).
  const uint32_t fence_slot = k.ring->fence_slot();
  if (k.ring->init() != amd_core::RingError::kNone) [[unlikely]] return fail(GcHostStatus::kRing);
  if (k.ring->fence_slot() != fence_slot) [[unlikely]] return fail(GcHostStatus::kRing);
  ComputeQueueSpec spec;
  spec.mqd_gpu = k.mqd_gpu;
  spec.ring_gpu = k.ring->gpu_address();
  spec.ring_bytes = ring_bytes(*k.ring);
  spec.eop_gpu = k.eop_gpu;
  spec.rptr_report_gpu = k.ring->slot_address(k.ring->rptr_slot());
  spec.wptr_poll_gpu = k.ring->slot_address(k.ring->wptr_slot());
  spec.doorbell_slot = k.ring->config().doorbell_slot;
  spec.kernel_queue = true;
  spec.active = true;                       // mapped by register writes (7.5 step 3, first case)
  spec.mes_pipe_queue = config_.mes_kiq;    // the MES pipe's own queue: NO_UPDATE_RPTR, RPTR_BLOCK_SIZE 0, default IB / IQ / quantum
  mqd_error_ = build_compute_mqd(k.mqd, spec);
  if (mqd_error_ != MqdError::None) [[unlikely]] return fail(GcHostStatus::kMqd);
  return true;
}

bool AmdNavi3xGcHost::start_kiq() {
  if (kiq_running_ || !check_config()) [[unlikely]] return fail(GcHostStatus::kBadConfig);
  const GcHostKiq& k = config_.kiq;
  if (!build_kiq_mqd()) [[unlikely]] return false;
  if (config_.mes_kiq) {
    // 7.5 steps 1 / 2: both pipes (the scheduler pipe's queue is mapped later, in the MES step, through this KIQ).
    load_error_ = k.direct ? mes_direct_load_and_enable(gc_, time_, k.direct->code, k.direct->data, k.scheduler, &k.kiq_pipe)
                           : mes_enable(gc_, time_, k.scheduler, &k.kiq_pipe, k.event_log);
    if (load_error_ != LoadError::None) [[unlikely]] {
      mes_disable(gc_);
      return fail(GcHostStatus::kLoad);
    }
    load_error_ = program_compute_hqd(gc_, kMesMe, 1, 0, ArrayView<const uint32_t>(k.mqd.data(), k.mqd.size()));
    if (load_error_ != LoadError::None) [[unlikely]] {
      mes_disable(gc_);
      return fail(GcHostStatus::kLoad);
    }
    set_kiq_scheduler(gc_, true);   // 7.5 step 4
  } else {
    load_error_ = program_compute_hqd(gc_, kComputeMe, k.legacy_pipe, k.legacy_queue, ArrayView<const uint32_t>(k.mqd.data(), k.mqd.size()));
    if (load_error_ != LoadError::None) [[unlikely]] return fail(GcHostStatus::kLoad);
    set_kiq_scheduler(gc_, false, k.legacy_pipe, k.legacy_queue);
  }
  kiq_running_ = true;
  status_ = GcHostStatus::kOk;
  return true;
}

void AmdNavi3xGcHost::stop_kiq() {
  if (!kiq_running_) return;
  using S = gcr::RlcCpSchedulers;
  if (config_.mes_kiq) {
    mes_disable(gc_);
    gc_.set_field<S>(S::kScheduler1, 0);
  } else {
    // The 15.4 compute-queue path (DEQUEUE_REQUEST 2, SPI_COMPUTE_QUEUE_RESET, CP_HQD_ACTIVE polled to 0). A queue that does not go
    // idle is left for the GC reset of the teardown that follows: the undo has no failure to report.
    const GcHostKiq& k = config_.kiq;
    (void)reset_compute_queue(gc_, time_, *config_.chip, k.legacy_pipe, k.legacy_queue);
    gc_.set_field<S>(S::kScheduler0, 0);
  }
  config_.kiq.ring->set_ready(false);
  kiq_running_ = false;
}

bool AmdNavi3xGcHost::build_ring_mqd(const GcHostRing& r) {
  AmdCoreRing& ring = *r.ring;
  if (ring.init() != amd_core::RingError::kNone) [[unlikely]] return fail(GcHostStatus::kRing);
  if (r.slot.type == amd_core::MesQueueType::kGfx) {
    GfxQueueSpec spec;
    spec.mqd_gpu = r.mqd_gpu;
    spec.ring_gpu = ring.gpu_address();
    spec.ring_bytes = ring_bytes(ring);
    spec.rptr_report_gpu = ring.slot_address(ring.rptr_slot());
    spec.wptr_poll_gpu = ring.slot_address(ring.wptr_slot());
    spec.doorbell_slot = ring.config().doorbell_slot;
    spec.kernel_queue = true;
    spec.tmz = r.tmz;
    spec.high_priority = r.slot.high_priority;
    mqd_error_ = build_gfx_mqd(r.mqd, spec);
  } else {
    ComputeQueueSpec spec;
    spec.mqd_gpu = r.mqd_gpu;
    spec.ring_gpu = ring.gpu_address();
    spec.ring_bytes = ring_bytes(ring);
    spec.eop_gpu = r.eop_gpu;
    spec.rptr_report_gpu = ring.slot_address(ring.rptr_slot());
    spec.wptr_poll_gpu = ring.slot_address(ring.wptr_slot());
    spec.doorbell_slot = ring.config().doorbell_slot;
    spec.kernel_queue = true;
    spec.tmz = r.tmz;
    spec.high_priority = r.slot.high_priority;
    mqd_error_ = build_compute_mqd(r.mqd, spec);
  }
  if (mqd_error_ != MqdError::None) [[unlikely]] return fail(GcHostStatus::kMqd);
  return true;
}

bool AmdNavi3xGcHost::map_kernel_queues() {
  if (!kiq_running_ || mapped_ != 0 || !check_config()) [[unlikely]] return fail(GcHostStatus::kBadConfig);
  KernelQueueBinding bindings[kMaxRings];
  uint32_t count = 0;
  for (const GcHostRing& r : config_.rings) {
    if (!build_ring_mqd(r)) [[unlikely]] return false;
    KernelQueueBinding& b = bindings[count++];
    b.slot = r.slot;
    b.mqd_gpu = r.mqd_gpu;
    b.wptr_gpu = r.ring->slot_address(r.ring->wptr_slot());
  }
  queue_status_ = map_kernel_queues_kiq(*config_.kiq.kiq, *config_.chip, ArrayView<const KernelQueueBinding>(bindings, count),
                                        config_.cleaner_shader_gpu);
  if (queue_status_ != QueueStatus::kOk) [[unlikely]] {
    // A failed step leaves itself undone: some MAP_QUEUES may have gone through before the failure, so every ring is unmapped.
    mapped_ = count;
    unmap_kernel_queues();
    return fail(GcHostStatus::kMap);
  }
  mapped_ = count;
  if (!start_gfx_rings()) [[unlikely]] {
    unmap_kernel_queues();
    return false;
  }
  status_ = GcHostStatus::kOk;
  return true;
}

bool AmdNavi3xGcHost::start_gfx_rings() {
  // 11.2: gfx ring 0 gets the context limits and the whole clear-state buffer, gfx ring 1 only CLEAR_STATE (rings in config order).
  uint32_t gfx = 0;
  for (const GcHostRing& r : config_.rings) {
    if (r.slot.type != amd_core::MesQueueType::kGfx) continue;
    submit_status_ = submit_clear_state(gc_, *r.ring, gfx++);
    if (submit_status_ != SubmitStatus::kOk) [[unlikely]] return fail(GcHostStatus::kClearState);
  }
  return true;
}

void AmdNavi3xGcHost::unmap_kernel_queues() {
  for (uint32_t i = mapped_; i-- > 0;) {
    const GcHostRing& r = config_.rings[i];
    // A queue the KIQ cannot preempt is cleared by the GC reset of the teardown; the undo has no failure to report.
    (void)unmap_kernel_queue(MapPath::kKiq, nullptr, config_.kiq.kiq, r.slot, false);
    r.ring->set_ready(false);
  }
  mapped_ = 0;
}

bool AmdNavi3xGcHost::test_rings() {
  failed_ring_ = 0xFFFFFFFFu;
  if (!kiq_running_ || mapped_ != config_.rings.size()) [[unlikely]] return fail(GcHostStatus::kBadConfig);
  submit_status_ = ring_test(gc_, *config_.kiq.ring, time_, config_.ring_test_timeout_us);
  if (submit_status_ != SubmitStatus::kOk) [[unlikely]] {
    failed_ring_ = 0;
    return fail(GcHostStatus::kRingTest);
  }
  // Every ring is tested, so that each one that fails is marked not ready (10.10); the first failure is reported.
  bool ok = true;
  for (uint32_t i = 0; i < mapped_; ++i) {
    const SubmitStatus s = ring_test(gc_, *config_.rings[i].ring, time_, config_.ring_test_timeout_us);
    if (s != SubmitStatus::kOk && ok) [[unlikely]] {
      ok = false;
      submit_status_ = s;
      failed_ring_ = i + 1;
    }
  }
  if (!ok) [[unlikely]] return fail(GcHostStatus::kRingTest);
  status_ = GcHostStatus::kOk;
  return true;
}

bool AmdNavi3xGcHost::reprogram_ring(uint32_t i) {
  const GcHostRing& r = config_.rings[i];
  // The kernel ring scheduler's fence timeline watches the ring's fence slot: taking the slots again must give it back.
  const uint32_t fence_slot = r.ring->fence_slot();
  if (!build_ring_mqd(r)) [[unlikely]] {
    r.ring->set_ready(false);
    return false;
  }
  if (r.ring->fence_slot() != fence_slot) [[unlikely]] {
    r.ring->set_ready(false);
    return fail(GcHostStatus::kRing);
  }
  KernelQueueBinding b;
  b.slot = r.slot;
  b.mqd_gpu = r.mqd_gpu;
  b.wptr_gpu = r.ring->slot_address(r.ring->wptr_slot());
  queue_status_ = map_kernel_queue_kiq(*config_.kiq.kiq, b);
  if (queue_status_ != QueueStatus::kOk) [[unlikely]] {
    r.ring->set_ready(false);
    return fail(GcHostStatus::kMap);
  }
  if (r.slot.type == amd_core::MesQueueType::kGfx) {
    // 11.2: the clear state of the gfx ring's place among the gfx rings (ring 0 the whole buffer, ring 1 CLEAR_STATE only).
    uint32_t gfx = 0;
    for (uint32_t j = 0; j < i; ++j) gfx += config_.rings[j].slot.type == amd_core::MesQueueType::kGfx;
    submit_status_ = submit_clear_state(gc_, *r.ring, gfx);
    if (submit_status_ != SubmitStatus::kOk) [[unlikely]] {
      r.ring->set_ready(false);
      return fail(GcHostStatus::kClearState);
    }
  }
  submit_status_ = ring_test(gc_, *r.ring, time_, config_.ring_test_timeout_us);
  if (submit_status_ != SubmitStatus::kOk) [[unlikely]] {
    failed_ring_ = i + 1;
    return fail(GcHostStatus::kRingTest);
  }
  return true;
}

bool AmdNavi3xGcHost::reset_ring(uint32_t i, uint32_t* affected) {
  *affected = 0;
  if (!kiq_running_ || i >= mapped_ || !check_config()) [[unlikely]] return fail(GcHostStatus::kBadConfig);
  const GcHostRing& r = config_.rings[i];
  const bool gfx = r.slot.type == amd_core::MesQueueType::kGfx;
  r.ring->set_ready(false);
  bool pipe_reset = false;
  power_status_ = gfx ? reset_gfx_queue(gc_, time_, r.slot.pipe, r.slot.queue, false)
                      : reset_compute_queue(gc_, time_, *config_.chip, r.slot.pipe, r.slot.queue);
  if (power_status_ != PowerStatus::kOk) [[unlikely]] {
    pipe_reset = true;
    power_status_ = gfx ? reset_gfx_pipe(gc_, time_, r.slot.pipe, r.slot.queue)
                        : reset_compute_pipe(gc_, *config_.chip, r.slot.pipe, config_.rs64);
    if (power_status_ != PowerStatus::kOk) [[unlikely]] return fail(GcHostStatus::kReset);
  }
  bool ok = true;
  for (uint32_t j = 0; j < mapped_; ++j) {
    const GcHostRing& other = config_.rings[j];
    const bool same_pipe = other.slot.type == r.slot.type && other.slot.me == r.slot.me && other.slot.pipe == r.slot.pipe;
    if (j != i && !(pipe_reset && same_pipe)) continue;
    if (j != i) {
      // 15.4: the other queues of a reset pipe are preempted (the KIQ waits until they are inactive) before they are mapped again.
      other.ring->set_ready(false);
      (void)unmap_kernel_queue(MapPath::kKiq, nullptr, config_.kiq.kiq, other.slot, false);
    }
    *affected |= 1u << j;
    ok &= reprogram_ring(j);
  }
  if (!ok) [[unlikely]] return false;
  status_ = GcHostStatus::kOk;
  return true;
}

void AmdNavi3xGcHost::forget_after_reset() {
  for (const GcHostRing& r : config_.rings) r.ring->set_ready(false);
  config_.kiq.ring->set_ready(false);
  mapped_ = 0;
  kiq_running_ = false;
}

}  // namespace hardware::amd_navi3x
