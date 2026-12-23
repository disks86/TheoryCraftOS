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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_core {

namespace d = uapi::drm;
using namespace uapi_err;

namespace {

constexpr uint64_t kInt64Max = 0x7FFFFFFFFFFFFFFFull;
constexpr uint64_t kIntMax = 0x7FFFFFFF;
constexpr uint64_t kPage = 4096;
// AMDGPU_CTX_PRIORITY_* (AmdgpuCore.Uapi.md).
constexpr int32_t kCtxHigh = 512, kCtxVeryHigh = 1023;

uint64_t get(ConstByteView bytes, const uapi::UapiField& field) { return uapi_get(bytes, field).value_or(0); }

// An absolute CLOCK_MONOTONIC time-out in ns as a deadline in microseconds of the device's clock (past INT64_MAX: none).
uint64_t deadline_of(uint64_t timeout_ns) { return timeout_ns > kInt64Max ? AmdCoreFence::kForever : timeout_ns / 1000; }

// Waits for `fence` until `deadline` (kForever: none; a deadline already past only looks). True when it signalled.
bool wait_until(const AmdFenceRef& fence, uint64_t deadline, driver::ITimeSource& time) {
  if (fence->signaled()) return true;
  if (deadline == AmdCoreFence::kForever) return fence->wait(AmdCoreFence::kForever, time);
  const uint64_t now = time.now_us();
  return fence->wait(deadline > now ? deadline - now : 0, time);
}

}  // namespace

// --- tables --------------------------------------------------------------------------------------------------------------------------

uint32_t cs_ib_max_dwords(uint32_t hw_ip) {
  const bool packet20 = hw_ip == d::kAmdgpuHwIpGfx || hw_ip == d::kAmdgpuHwIpCompute || hw_ip == d::kAmdgpuHwIpDma ||
                        hw_ip == d::kAmdgpuHwIpVpe;
  return packet20 ? cs::kGfxSdmaIbMaxDwords : cs::kMultimediaIbMaxDwords;
}

uint32_t cs_hw_priority(uint32_t hw_ip, int32_t ctx_priority) {
  if (hw_ip == d::kAmdgpuHwIpGfx || hw_ip == d::kAmdgpuHwIpCompute)
    return ((ctx_priority == kCtxHigh) | (ctx_priority == kCtxVeryHigh)) ? 1u : 0u;
  if (hw_ip == d::kAmdgpuHwIpVce || hw_ip == d::kAmdgpuHwIpVcnEnc) {
    if (ctx_priority == kCtxVeryHigh) return 2;
    return ctx_priority == kCtxHigh ? 1u : 0u;
  }
  return 0;
}

// --- the job store ---------------------------------------------------------------------------------------------------------------------

AmdCoreCsJobs::~AmdCoreCsJobs() {
  // Nothing may wait forever on a job the device dropped.
  kernel::ScopedMutex hold(lock_);
  for (AmdCsJob& job : jobs_) {
    if (job.scheduled) job.scheduled->signal(sched_err::kEnodev);
    if (job.finished) job.finished->signal(sched_err::kEnodev);
  }
}

uint64_t AmdCoreCsJobs::cookie_of(const AmdCsJob* job) {
  // The job's address as a number: an identity that find_locked() compares against the live jobs and never turns back into a
  // pointer, so a stale cookie finds nothing.
  return reinterpret_cast<uint64_t>(job);
}

AmdCsJob* AmdCoreCsJobs::create() {
  AmdFenceRef finished = AmdFenceRef::make(allocator_);
  AmdFenceRef scheduled = AmdFenceRef::make(allocator_);
  if (!finished || !scheduled) [[unlikely]] return nullptr;
  kernel::ScopedMutex hold(lock_);
  AmdCsJob* job = jobs_.emplace(allocator_);
  if (job == nullptr) [[unlikely]] return nullptr;
  job->finished = static_cast<AmdFenceRef&&>(finished);
  job->scheduled = static_cast<AmdFenceRef&&>(scheduled);
  return job;
}

AmdCsJob* AmdCoreCsJobs::find_locked(uint64_t cookie) {
  for (AmdCsJob& job : jobs_) {
    if (cookie_of(&job) == cookie) return &job;
  }
  return nullptr;
}

void AmdCoreCsJobs::abandon(AmdCsJob* job, int error) {
  if (job == nullptr) [[unlikely]] return;
  finished(cookie_of(job), error);
}

void AmdCoreCsJobs::finished(uint64_t cookie, int error) {
  AmdFenceRef scheduled, done;
  SharedPointer<AmdCoreBoList> list;
  AmdGemRef fence_bo;
  {
    kernel::ScopedMutex hold(lock_);
    AmdCsJob* job = find_locked(cookie);
    if (job == nullptr) [[unlikely]] return;
    scheduled = static_cast<AmdFenceRef&&>(job->scheduled);
    done = static_cast<AmdFenceRef&&>(job->finished);
    list = static_cast<SharedPointer<AmdCoreBoList>&&>(job->bo_list);
    fence_bo = static_cast<AmdGemRef&&>(job->user_fence_bo);
    (void)jobs_.erase(job);
  }
  // The buffers go first, outside the store's lock (their release takes the GEM file's): once the fence has signalled, the file
  // that waits for it at its end may go away.
  list.reset();
  fence_bo.reset();
  // A job that never reached the ring is "scheduled" with its error, as it finishes.
  if (scheduled) scheduled->signal(error);
  if (done) done->signal(error);
}

uint32_t AmdCoreCsJobs::count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(jobs_.count());
}

int AmdCoreCsJobs::prepare(uint64_t cookie, AmdCoreVmidManager& vmids, VmidRingWait& ring_wait, bool compute, uint32_t gpu_reset_counter,
                           const AmdCoreVmidManager::RingAbilities& abilities, AmdCsEmission* out, AmdFenceRef* wait) {
  if (out == nullptr || wait == nullptr) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  AmdCsJob* job = find_locked(cookie);
  if (job == nullptr) [[unlikely]] return kEinval;
  if (!job->has_grant) {
    VmidGrant grant;
    const int r = vmids.grab(job->vm, ring_wait, job->finished, job->scheduled, &grant, wait);
    if (r != 0) [[unlikely]] return r;
    if (*wait) return 0;
    job->grant = grant;
    job->has_grant = true;
  }
  *wait = AmdFenceRef();
  AmdCsEmission& e = *out;
  e.vmid = job->grant.vmid;
  e.vm = vmids.prepare_flush(job->grant, job->vm.pasid, gpu_reset_counter, abilities);
  e.pd_address = job->vm.pd_address;
  e.pasid = job->vm.pasid;
  e.resources = job->vm.resources;
  e.pipeline_sync = job->pipeline_sync | e.vm.pipeline_sync;
  e.preamble_status = job->preamble_status;
  e.shadow = job->shadow;
  e.init_shadow = job->init_shadow;
  e.shadow_va = job->shadow_va;
  e.csa_va = job->csa_va;
  e.gds_va = job->gds_va;
  e.user_fence = job->user_fence_address != 0;
  e.user_fence_address = job->user_fence_address;
  e.user_fence_value = job->user_fence_sequence;
  e.memory_sync = false;
  e.reset_gds_max_wave = false;
  e.ibs.clear();
  e.secure.clear();
  const ArrayView<const AmdCsIb> ibs = job->ibs.view();
  e.fence_writeback_only = !ibs.empty() && (ibs[0].flags & d::kAmdgpuIbFlagTcWbNotInvalidate) != 0;
  for (const AmdCsIb& ib : ibs) {
    JobIb j;
    j.address = ib.va;
    j.size_words = ib.dwords;
    j.options.compute = compute;
    j.options.vmid = e.vmid;
    j.options.preemptible = !compute && (ib.flags & d::kAmdgpuIbFlagPreempt) != 0;
    if (!e.ibs.push_back(j) || !e.secure.push_back((ib.flags & d::kAmdgpuIbFlagsSecure) != 0)) [[unlikely]] return kEnomem;
    e.memory_sync |= (ib.flags & d::kAmdgpuIbFlagEmitMemSync) != 0;
    e.reset_gds_max_wave |= compute && (ib.flags & d::kAmdgpuIbFlagResetGdsMaxWaveId) != 0;
  }
  return 0;
}

void AmdCoreCsJobs::emitted(uint64_t cookie, AmdCoreVmidManager& vmids, const AmdFenceRef& vm_fence, uint32_t gpu_reset_counter) {
  AmdFenceRef scheduled;
  {
    kernel::ScopedMutex hold(lock_);
    AmdCsJob* job = find_locked(cookie);
    if (job == nullptr) [[unlikely]] return;
    if (job->has_grant && vm_fence) {
      const VmidFlushPlan plan = vmids.prepare_flush(job->grant, job->vm.pasid, gpu_reset_counter, AmdCoreVmidManager::RingAbilities{});
      vmids.flush_emitted(job->grant.vmid, plan, vm_fence, job->ring, job->vm.pasid, gpu_reset_counter);
    }
    job->emitted = true;
    scheduled = job->scheduled;
  }
  if (scheduled) scheduled->signal(0);
}

// --- the file --------------------------------------------------------------------------------------------------------------------------

struct AmdCoreCsFile::Resolved {
  uint32_t ctx_id = 0;
  SchedContext* context = nullptr;   // null: unknown
  int32_t priority = 0;
  uint64_t generation = 0;
};

struct AmdCoreCsFile::Parser {
  explicit Parser(allocators::IAllocator& allocator) : chunks(allocator), data(allocator), contexts(allocator), deps(allocator),
                                                       posts(allocator), held(allocator) {}
  struct Chunk {
    uint32_t id = 0;
    uint64_t offset = 0, bytes = 0;
  };
  struct Gang {
    Entity* entity = nullptr;
    uint32_t num_ibs = 0;
    AmdCsJob* job = nullptr;
  };
  struct Post {
    uint32_t handle = 0;
    uint64_t point = 0;
  };
  ConstByteView chunk(const Chunk& c) const { return data.view().subview(c.offset, c.bytes); }

  List<Chunk> chunks;
  ByteBuffer data;
  uint32_t copy_failed_at = ~0u;   // the chunk whose copy failed, and its error
  int copy_error = 0;
  List<Resolved> contexts;         // [0] is the submission's context
  uint32_t ctx_id = 0;
  Gang gang[cs::kGangSize];
  uint32_t gang_size = 0, leader = 0;
  AmdGemRef user_fence;
  uint32_t user_fence_offset = 0;
  SharedPointer<AmdCoreBoList> bo_list;
  bool bo_list_from_chunk = false;
  List<SchedDependency> deps;
  List<Post> posts;
  List<AmdGemRef> held;            // buffers kept from eviction until the submission's fences are on them
  bool have_posts = false;
  uint32_t ce_preempt = 0, de_preempt = 0;
  bool shadow = false, init_shadow = false;
  uint64_t shadow_va = 0, csa_va = 0, gds_va = 0;
  uint32_t preamble_status = 0;
  VmidRequest vm;
  bool runtime_held = false;

  const Resolved* context(uint32_t id) const {
    for (const Resolved& r : contexts.view()) {
      if (r.ctx_id == id) return &r;
    }
    return nullptr;
  }
};

AmdCoreCsFile::AmdCoreCsFile(allocators::IAllocator& allocator, IAmdCsDevice& device, IAmdCsFilePlatform& platform, AmdCoreCsJobs& jobs,
                             AmdCoreCtxManager& contexts, AmdCoreBoListManager& lists, AmdCoreGemFile& gem)
    : allocator_(allocator),
      device_(device),
      platform_(platform),
      jobs_(jobs),
      contexts_(contexts),
      lists_(lists),
      gem_(gem),
      entities_(allocator),
      ctx_states_(allocator),
      outstanding_(allocator) {}

AmdCoreCsFile::~AmdCoreCsFile() {
  kernel::ScopedMutex hold(lock_);
  for (Entity& e : entities_) {
    if (e.ring != nullptr && e.entity != nullptr) e.ring->scheduler->destroy_entity(e.entity, kEntityDrainUs);
    e.entity = nullptr;
    if (e.last && !e.last->signaled()) (void)outstanding_.push_back(e.last);
  }
  // The jobs hold buffers of the GEM file, which goes after this object: wait until every one has finished (the entities' jobs
  // finish in order, so their last ones are enough; bounded by the rings' job time-outs).
  for (const AmdFenceRef& fence : outstanding_.view()) (void)fence->wait(AmdCoreFence::kForever, device_.time());
}

uint64_t AmdCoreCsFile::vm_generation() { return platform_.vm_generation(); }

void AmdCoreCsFile::priority_changed(uint32_t ctx_id, SchedPriority priority) {
  kernel::ScopedMutex hold(lock_);
  for (Entity& e : entities_) {
    if (e.ctx_id == ctx_id && e.entity != nullptr) e.ring->scheduler->set_priority(e.entity, priority);
  }
}

void AmdCoreCsFile::context_freed(uint32_t ctx_id, SchedContext&) {
  kernel::ScopedMutex hold(lock_);
  for (;;) {
    Entity* found = nullptr;
    for (Entity& e : entities_) {
      if (e.ctx_id == ctx_id) {
        found = &e;
        break;
      }
    }
    if (found == nullptr) break;
    if (found->entity != nullptr) found->ring->scheduler->destroy_entity(found->entity, kEntityDrainUs);
    if (found->last && !found->last->signaled()) {
      // Kept for the file's end (see the destructor); the finished ones are dropped first.
      uint64_t kept = 0;
      const ArrayView<AmdFenceRef> all = outstanding_.view();
      for (uint64_t i = 0; i < all.size(); ++i) {
        if (all[i]->signaled()) continue;
        if (kept != i) all[kept] = all[i];
        ++kept;
      }
      for (uint64_t i = kept; i < all.size(); ++i) all[i] = AmdFenceRef();
      (void)outstanding_.resize(kept);
      if (!outstanding_.push_back(found->last)) [[unlikely]] (void)found->last->wait(AmdCoreFence::kForever, device_.time());
    }
    (void)entities_.erase(found);
  }
  for (CtxState& s : ctx_states_) {
    if (s.ctx_id == ctx_id) {
      (void)ctx_states_.erase(&s);
      break;
    }
  }
  __atomic_add_fetch(&frees_, 1u, __ATOMIC_ACQ_REL);
}

uint32_t AmdCoreCsFile::entity_count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(entities_.count());
}

uint64_t AmdCoreCsFile::next_sequence(uint32_t ctx_id, uint32_t hw_ip, uint32_t ring) const {
  kernel::ScopedMutex hold(lock_);
  const Entity* e = find_entity_locked(ctx_id, hw_ip, ring);
  return e != nullptr ? e->sequence : 0;
}

AmdCoreCsFile::Entity* AmdCoreCsFile::find_entity_locked(uint32_t ctx_id, uint32_t hw_ip, uint32_t slot) {
  for (Entity& e : entities_) {
    if (e.ctx_id == ctx_id && e.hw_ip == hw_ip && e.slot == slot) return &e;
  }
  return nullptr;
}

const AmdCoreCsFile::Entity* AmdCoreCsFile::find_entity_locked(uint32_t ctx_id, uint32_t hw_ip, uint32_t slot) const {
  for (const Entity& e : entities_) {
    if (e.ctx_id == ctx_id && e.hw_ip == hw_ip && e.slot == slot) return &e;
  }
  return nullptr;
}

AmdCoreCsFile::CtxState* AmdCoreCsFile::ctx_state_locked(uint32_t ctx_id) {
  for (CtxState& s : ctx_states_) {
    if (s.ctx_id == ctx_id) return &s;
  }
  CtxState* s = ctx_states_.emplace();
  if (s != nullptr) s->ctx_id = ctx_id;
  return s;
}

namespace {

// Engines that keep context between dependent jobs: their entities stay on the ring they were given.
bool cs_balances(uint32_t hw_ip) {
  return hw_ip != d::kAmdgpuHwIpUvd && hw_ip != d::kAmdgpuHwIpUvdEnc && hw_ip != d::kAmdgpuHwIpVcnDec && hw_ip != d::kAmdgpuHwIpVcnEnc;
}

}  // namespace

const AmdCsRing* AmdCoreCsFile::least_busy(uint32_t hw_ip, uint32_t level) const {
  ArrayView<const AmdCsRing> rings = device_.rings(hw_ip, level);
  if (rings.empty()) rings = device_.rings(hw_ip, 0);
  const AmdCsRing* best = nullptr;
  uint32_t best_load = ~0u;
  for (const AmdCsRing& ring : rings) {
    if (ring.scheduler == nullptr) [[unlikely]] continue;
    const uint32_t load = ring.scheduler->in_flight() + ring.scheduler->queued();
    if (load < best_load) {
      best = &ring;
      best_load = load;
    }
  }
  return best;
}

int AmdCoreCsFile::get_entity_locked(uint32_t ctx_id, SchedContext* context, int32_t priority, uint32_t hw_ip, uint32_t instance,
                                     uint32_t slot, bool submitting, Entity** out) {
  if (hw_ip >= d::kAmdgpuHwIpNum) [[unlikely]] return kEinval;
  if (instance != 0) [[unlikely]] return kEinval;   // every IP type has one instance with several rings
  if (slot >= cs_entities_per_ip(hw_ip)) [[unlikely]] return kEinval;
  const Optional<SchedPriority> run_queue = sched_priority_of_ctx(priority);
  const SchedPriority queue = run_queue.value_or(SchedPriority::kNormal);
  if (Entity* existing = find_entity_locked(ctx_id, hw_ip, slot)) {
    // An entity whose last job failed (a hang blamed on the context, a reset) refuses more work with that error.
    if (existing->last && existing->last->signaled() && existing->last->error() != 0) [[unlikely]] return existing->last->error();
    if (hw_ip == d::kAmdgpuHwIpCompute) existing->level = cs_hw_priority(hw_ip, priority);
    if (submitting && cs_balances(hw_ip) && existing->entity != nullptr && existing->ring->scheduler->entity_idle(existing->entity)) {
      const AmdCsRing* best = least_busy(hw_ip, existing->level);
      if (best != nullptr && best != existing->ring) {
        // Nothing of the entity is queued or running, so a new entity on the other ring keeps the context's order.
        AmdCoreScheduler::Entity* moved = best->scheduler->create_entity(queue, context);
        if (moved != nullptr) {
          existing->ring->scheduler->destroy_entity(existing->entity, 0);
          existing->ring = best;
          existing->entity = moved;
        }
        // (out of memory or a dead scheduler there: the entity stays where it is)
      }
    }
    *out = existing;
    return 0;
  }
  const uint32_t level = cs_hw_priority(hw_ip, priority);
  const AmdCsRing* best = least_busy(hw_ip, level);
  if (best == nullptr) [[unlikely]] return kEinval;   // the IP type is absent or disabled
  AmdCoreScheduler::Entity* entity = best->scheduler->create_entity(queue, context);
  if (entity == nullptr) [[unlikely]] return best->scheduler->dead() ? sched_err::kEnodev : kEnomem;
  Entity* e = entities_.emplace();
  if (e == nullptr) [[unlikely]] {
    best->scheduler->destroy_entity(entity, 0);
    return kEnomem;
  }
  e->ctx_id = ctx_id;
  e->hw_ip = hw_ip;
  e->slot = slot;
  e->ring = best;
  e->level = level;
  e->entity = entity;
  *out = e;
  return 0;
}

int AmdCoreCsFile::get_fence_locked(Entity& entity, uint64_t seq, bool scheduled, AmdFenceRef* out) const {
  *out = AmdFenceRef();
  if (seq == ~uint64_t{0}) seq = entity.sequence - 1;
  if (seq >= entity.sequence) [[unlikely]] return kEinval;
  if (seq + cs::kRememberedFences < entity.sequence) return 0;   // long done
  const uint32_t at = static_cast<uint32_t>(seq & (cs::kRememberedFences - 1));
  *out = scheduled ? entity.scheduled[at] : entity.fences[at];
  return 0;
}

// --- CS --------------------------------------------------------------------------------------------------------------------------------

int AmdCoreCsFile::cs(ByteView args) {
  namespace f = d::drm_amdgpu_cs;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  if (device_.ras_fatal()) [[unlikely]] return cs::kEhwpoison;
  if (!device_.accel_working()) [[unlikely]] return cs::kEbusy;
  const int pm = device_.runtime_resume();
  if (pm != 0) [[unlikely]] return pm;
  Parser p(allocator_);
  const int r = cs_locked(args, p);
  // The buffers carry the submission's fences now (or it failed): eviction may take them again, after those fences.
  for (const AmdGemRef& object : p.held.view()) gem_.device().unhold(*object);
  // A submission that failed after its jobs were made leaves nothing behind.
  for (uint32_t i = 0; i < p.gang_size; ++i) {
    if (p.gang[i].job != nullptr) jobs_.abandon(p.gang[i].job, kEinval);
  }
  device_.runtime_put();
  return r;
}

int AmdCoreCsFile::cs_locked(ByteView args, Parser& p) {
  namespace f = d::drm_amdgpu_cs;
  const uint32_t num_chunks = static_cast<uint32_t>(get(args, f::in_num_chunks));
  p.ctx_id = static_cast<uint32_t>(get(args, f::in_ctx_id));
  if (num_chunks == 0) [[unlikely]] return kEinval;
  if (!contexts_.info(p.ctx_id)) [[unlikely]] return kEinval;
  if (get(args, f::in_flags) != 0) [[unlikely]] return kEinval;

  // Copy the chunks (pass 1's reads). A failure is remembered with its chunk, so that the checks of the chunks before it come first.
  {
    const uint64_t array_bytes = uint64_t{num_chunks} * 8;
    ByteBuffer pointers(allocator_);
    if (!pointers.put_zeros(array_bytes)) [[unlikely]] return kEnomem;
    if (!platform_.copy_from_user(get(args, f::in_chunks), pointers.writable_view())) [[unlikely]] return kEfault;
    if (!p.chunks.resize(num_chunks)) [[unlikely]] return kEnomem;
    for (uint32_t i = 0; i < num_chunks; ++i) {
      uint8_t header[d::drm_amdgpu_cs_chunk::kSize] = {};
      const uint64_t pointer = get(pointers.view().subview(uint64_t{i} * 8, 8), uapi::UapiField{0, 8, 8, 1, false, true});
      if (!platform_.copy_from_user(pointer, ByteView(header, sizeof(header)))) [[unlikely]] {
        p.copy_failed_at = i;
        p.copy_error = kEfault;
        break;
      }
      const ConstByteView h(header, sizeof(header));
      const uint64_t length_dw = get(h, d::drm_amdgpu_cs_chunk::length_dw);
      Parser::Chunk& c = p.chunks[i];
      c.id = static_cast<uint32_t>(get(h, d::drm_amdgpu_cs_chunk::chunk_id));
      if (length_dw > kIntMax / 4) [[unlikely]] {
        p.copy_failed_at = i;
        p.copy_error = kEinval;
        break;
      }
      c.offset = p.data.size();
      c.bytes = length_dw * 4;
      if (!p.data.put_zeros(c.bytes)) [[unlikely]] {
        p.copy_failed_at = i;
        p.copy_error = kEnomem;
        break;
      }
      if (c.bytes != 0 &&
          !platform_.copy_from_user(get(h, d::drm_amdgpu_cs_chunk::chunk_data), p.data.writable_view().subview(c.offset, c.bytes)))
          [[unlikely]] {
        p.copy_failed_at = i;
        p.copy_error = kEfault;
        break;
      }
    }
  }

  // The contexts the chunks name (the submission's and the dependencies'), looked up before the file's lock and checked under it.
  for (;;) {
    const uint64_t frees = __atomic_load_n(&frees_, __ATOMIC_ACQUIRE);
    p.contexts.clear();
    auto resolve = [&](uint32_t id) -> bool {
      if (p.context(id) != nullptr) return true;
      Resolved r;
      r.ctx_id = id;
      r.context = contexts_.sched_context(id);
      const Optional<AmdCtxInfo> info = contexts_.info(id);
      if (r.context == nullptr || !info) r.context = nullptr;
      if (info) {
        r.priority = info->effective_priority;
        r.generation = info->generation;
      }
      return p.contexts.push_back(r);
    };
    if (!resolve(p.ctx_id)) [[unlikely]] return kEnomem;
    const uint32_t copied = p.copy_failed_at < num_chunks ? p.copy_failed_at : num_chunks;
    for (uint32_t i = 0; i < copied; ++i) {
      const Parser::Chunk& c = p.chunks[i];
      if (c.id != d::kAmdgpuChunkIdDependencies && c.id != d::kAmdgpuChunkIdScheduledDependencies) continue;
      const ConstByteView bytes = p.chunk(c);
      constexpr uint32_t kDep = d::drm_amdgpu_cs_chunk_dep::kSize;
      for (uint64_t at = 0; at + kDep <= bytes.size(); at += kDep) {
        if (!resolve(static_cast<uint32_t>(get(bytes.subview(at, kDep), d::drm_amdgpu_cs_chunk_dep::ctx_id)))) [[unlikely]] return kEnomem;
      }
    }
    kernel::ScopedMutex hold(lock_);
    if (__atomic_load_n(&frees_, __ATOMIC_ACQUIRE) != frees) continue;   // a context went meanwhile: look again
    if (p.contexts[0].context == nullptr) [[unlikely]] return kEinval;
    int r = pass1(p);
    if (r == 0) r = pass2(p);
    if (r == 0) r = buffers(p, static_cast<uint32_t>(get(args, f::in_bo_list_handle)));
    if (r == 0) r = submit(p, args);
    return r;
  }
}

int AmdCoreCsFile::pass1(Parser& p) {
  const Resolved& ctx = p.contexts[0];
  const uint32_t n = static_cast<uint32_t>(p.chunks.count());
  for (uint32_t i = 0; i < n; ++i) {
    if (i == p.copy_failed_at) [[unlikely]] return p.copy_error;
    const Parser::Chunk& c = p.chunks[i];
    const ConstByteView bytes = p.chunk(c);
    switch (c.id) {
      case d::kAmdgpuChunkIdIb: {
        namespace ib = d::drm_amdgpu_cs_chunk_ib;
        if (bytes.size() < ib::kSize) [[unlikely]] return kEinval;
        Entity* entity = nullptr;
        const uint32_t hw_ip = static_cast<uint32_t>(get(bytes, ib::ip_type));
        int r = get_entity_locked(p.ctx_id, ctx.context, ctx.priority, hw_ip, static_cast<uint32_t>(get(bytes, ib::ip_instance)),
                                  static_cast<uint32_t>(get(bytes, ib::ring)), true, &entity);
        if (r != 0) [[unlikely]] return r;
        uint32_t index = 0;
        while (index < p.gang_size && p.gang[index].entity != entity) ++index;
        if (index == p.gang_size) {
          if (index == cs::kGangSize) [[unlikely]] return kEinval;
          p.gang[index].entity = entity;
          p.gang_size = index + 1;
        }
        if (p.gang[index].num_ibs >= cs_max_ibs(hw_ip)) [[unlikely]] return kEinval;
        ++p.gang[index].num_ibs;
        p.leader = index;
        break;
      }
      case d::kAmdgpuChunkIdFence: {
        namespace fe = d::drm_amdgpu_cs_chunk_fence;
        if (bytes.size() < fe::kSize) [[unlikely]] return kEinval;
        if (p.user_fence) [[unlikely]] return kEinval;   // one user fence only
        p.user_fence = gem_.lookup(static_cast<uint32_t>(get(bytes, fe::handle)));
        if (!p.user_fence) [[unlikely]] return kEinval;
        const uint64_t size = p.user_fence->size();
        const uint32_t offset = static_cast<uint32_t>(get(bytes, fe::offset));
        if (size != kPage || offset > size - 8) [[unlikely]] return kEinval;
        if (p.user_fence->userptr()) [[unlikely]] return kEinval;
        // The GPU writes it through the GART.
        if (p.user_fence->preferred_domains() != d::kAmdgpuGemDomainGtt && p.user_fence->allowed_domains() != d::kAmdgpuGemDomainGtt)
            [[unlikely]] {
          return kEinval;
        }
        p.user_fence_offset = offset;
        break;
      }
      case d::kAmdgpuChunkIdBoHandles: {
        if (bytes.size() < d::drm_amdgpu_bo_list_in::kSize) [[unlikely]] return kEinval;
        if (p.bo_list) [[unlikely]] return kEinval;   // one list only
        const int r = AmdCoreBoList::create_from_user(allocator_, gem_, bytes, &p.bo_list);
        if (r != 0) [[unlikely]] return r;
        p.bo_list_from_chunk = true;
        break;
      }
      case d::kAmdgpuChunkIdCpGfxShadow:
        if (bytes.size() < d::drm_amdgpu_cs_chunk_cp_gfx_shadow::kSize) [[unlikely]] return kEinval;
        break;
      case d::kAmdgpuChunkIdDependencies:
      case d::kAmdgpuChunkIdSyncobjIn:
      case d::kAmdgpuChunkIdSyncobjOut:
      case d::kAmdgpuChunkIdScheduledDependencies:
      case d::kAmdgpuChunkIdSyncobjTimelineWait:
      case d::kAmdgpuChunkIdSyncobjTimelineSignal:
        break;
      default:
        return kEinval;
    }
  }
  if (p.gang_size == 0 || (device_.sriov_vf() && p.gang_size > 1)) [[unlikely]] return kEinval;
  for (uint32_t i = 0; i < p.gang_size; ++i) {
    AmdCsJob* job = jobs_.create();
    if (job == nullptr) [[unlikely]] return kEnomem;
    p.gang[i].job = job;
    job->hw_ip = p.gang[i].entity->hw_ip;
    job->ring = p.gang[i].entity->ring->id;
    job->hub = p.gang[i].entity->ring->hub;
    job->leader = i == p.leader;
    job->finished->set_origin(uint64_t{job->ring} + 1);
    job->scheduled->set_origin(uint64_t{job->ring} + 1);
  }
  // A context made before the VM lost its contents (or its page tables were redone) cannot submit.
  if (ctx.generation != platform_.vm_generation()) [[unlikely]] return cs::kEcanceled;
  return 0;
}

int AmdCoreCsFile::pass2(Parser& p) {
  IAmdSyncObjects* sync = platform_.sync_objects();
  for (const Parser::Chunk& c : p.chunks.view()) {
    const ConstByteView bytes = p.chunk(c);
    switch (c.id) {
      case d::kAmdgpuChunkIdIb: {
        namespace ib = d::drm_amdgpu_cs_chunk_ib;
        const uint32_t hw_ip = static_cast<uint32_t>(get(bytes, ib::ip_type));
        Entity* entity = find_entity_locked(p.ctx_id, hw_ip, static_cast<uint32_t>(get(bytes, ib::ring)));
        uint32_t index = 0;
        while (index < p.gang_size && p.gang[index].entity != entity) ++index;
        if (entity == nullptr || index == p.gang_size) [[unlikely]] return kEinval;
        const AmdCsRing& ring = *entity->ring;
        const uint32_t flags = static_cast<uint32_t>(get(bytes, ib::flags));
        if (ring.no_user_submission) [[unlikely]] return kEinval;
        if (p.user_fence && ring.no_user_fence) [[unlikely]] return kEinval;
        if ((flags & d::kAmdgpuIbFlagCe) != 0 && !device_.ce_submissions_allowed()) [[unlikely]] return kEinval;
        if (hw_ip == d::kAmdgpuHwIpGfx && (flags & d::kAmdgpuIbFlagPreempt) != 0) {
          uint32_t& count = (flags & d::kAmdgpuIbFlagCe) != 0 ? p.ce_preempt : p.de_preempt;
          ++count;
          // One preemptible IB per engine (constant and draw) in a GFX submission.
          if (count > 1) [[unlikely]] return kEinval;
        }
        const uint64_t ib_bytes = get(bytes, ib::ib_bytes);
        if (ib_bytes / 4 > cs_ib_max_dwords(hw_ip)) [[unlikely]] return kEinval;
        if ((flags & d::kAmdgpuIbFlagPreamble) != 0) p.gang[index].job->preamble_status |= cs::kPreamblePresent;
        AmdCsIb added;
        added.va = get(bytes, ib::va_start);
        added.dwords = static_cast<uint32_t>(ib_bytes / 4);
        added.flags = flags;
        if (!p.gang[index].job->ibs.push_back(added)) [[unlikely]] return kEnomem;
        break;
      }
      case d::kAmdgpuChunkIdDependencies:
      case d::kAmdgpuChunkIdScheduledDependencies: {
        namespace dep = d::drm_amdgpu_cs_chunk_dep;
        const bool scheduled = c.id == d::kAmdgpuChunkIdScheduledDependencies;
        for (uint64_t at = 0; at + dep::kSize <= bytes.size(); at += dep::kSize) {
          const ConstByteView one = bytes.subview(at, dep::kSize);
          const Resolved* ctx = p.context(static_cast<uint32_t>(get(one, dep::ctx_id)));
          if (ctx == nullptr || ctx->context == nullptr) [[unlikely]] return kEinval;
          Entity* entity = nullptr;
          int r = get_entity_locked(ctx->ctx_id, ctx->context, ctx->priority, static_cast<uint32_t>(get(one, dep::ip_type)),
                                    static_cast<uint32_t>(get(one, dep::ip_instance)), static_cast<uint32_t>(get(one, dep::ring)), false,
                                    &entity);
          if (r != 0) [[unlikely]] return r;
          AmdFenceRef fence;
          r = get_fence_locked(*entity, get(one, dep::handle), scheduled, &fence);
          if (r != 0) [[unlikely]] return r;
          if (!fence) continue;   // signalled long ago
          SchedDependency added;
          added.fence = fence;
          if (!p.deps.push_back(static_cast<SchedDependency&&>(added))) [[unlikely]] return kEnomem;
        }
        break;
      }
      case d::kAmdgpuChunkIdSyncobjIn:
      case d::kAmdgpuChunkIdSyncobjTimelineWait: {
        const bool timeline = c.id == d::kAmdgpuChunkIdSyncobjTimelineWait;
        const uint32_t step = timeline ? d::drm_amdgpu_cs_chunk_syncobj::kSize : d::drm_amdgpu_cs_chunk_sem::kSize;
        for (uint64_t at = 0; at + step <= bytes.size(); at += step) {
          const ConstByteView one = bytes.subview(at, step);
          const uint32_t handle = static_cast<uint32_t>(get(one, d::drm_amdgpu_cs_chunk_sem::handle));
          const uint64_t point = timeline ? get(one, d::drm_amdgpu_cs_chunk_syncobj::point) : 0;
          AmdFenceRef fence;
          const int r = sync != nullptr ? sync->find_fence(handle, point, &fence) : kEnoent;
          if (r != 0) [[unlikely]] return r;
          if (!fence || fence->signaled()) continue;
          SchedDependency added;
          added.fence = fence;
          if (!p.deps.push_back(static_cast<SchedDependency&&>(added))) [[unlikely]] return kEnomem;
        }
        break;
      }
      case d::kAmdgpuChunkIdSyncobjOut:
      case d::kAmdgpuChunkIdSyncobjTimelineSignal: {
        if (p.have_posts) [[unlikely]] return kEinval;   // one output list per submission
        p.have_posts = true;
        const bool timeline = c.id == d::kAmdgpuChunkIdSyncobjTimelineSignal;
        const uint32_t step = timeline ? d::drm_amdgpu_cs_chunk_syncobj::kSize : d::drm_amdgpu_cs_chunk_sem::kSize;
        for (uint64_t at = 0; at + step <= bytes.size(); at += step) {
          const ConstByteView one = bytes.subview(at, step);
          Parser::Post post;
          post.handle = static_cast<uint32_t>(get(one, d::drm_amdgpu_cs_chunk_sem::handle));
          post.point = timeline ? get(one, d::drm_amdgpu_cs_chunk_syncobj::point) : 0;
          if (sync == nullptr || !sync->exists(post.handle)) [[unlikely]] return kEinval;
          if (!p.posts.push_back(post)) [[unlikely]] return kEnomem;
        }
        break;
      }
      case d::kAmdgpuChunkIdCpGfxShadow: {
        namespace sh = d::drm_amdgpu_cs_chunk_cp_gfx_shadow;
        const uint64_t flags = get(bytes, sh::flags);
        if ((flags & ~uint64_t{d::kAmdgpuCsChunkCpGfxShadowFlagsInitShadow}) != 0) [[unlikely]] return kEinval;
        p.shadow = true;
        p.shadow_va = get(bytes, sh::shadow_va);
        p.csa_va = get(bytes, sh::csa_va);
        p.gds_va = get(bytes, sh::gds_va);
        p.init_shadow = (flags & d::kAmdgpuCsChunkCpGfxShadowFlagsInitShadow) != 0;
        break;
      }
      default:
        break;
    }
  }
  return 0;
}

int AmdCoreCsFile::buffers(Parser& p, uint32_t bo_list_handle) {
  if (bo_list_handle != 0) {
    if (p.bo_list) [[unlikely]] return kEinval;
    p.bo_list = lists_.get(bo_list_handle);
    if (!p.bo_list) [[unlikely]] return kEnoent;
  } else if (!p.bo_list) {
    const int r = AmdCoreBoList::create(allocator_, gem_, ConstByteView(), &p.bo_list);
    if (r != 0) [[unlikely]] return r;
  }
  // Every buffer where the GPU can reach it (moved back if it was moved away, user memory pinned), its mappings rewritten, and kept
  // from eviction until the submission's fences are on it.
  if (!p.held.reserve(p.bo_list->entries().size() + 1)) [[unlikely]] return kEnomem;
  for (const AmdBoListEntry& e : p.bo_list->entries()) {
    const AmdGemRef object = gem_.held(e.bo);
    if (!object) [[unlikely]] return kEnoent;
    const int r = gem_.validate(*object, true);
    if (r != 0) [[unlikely]] return r;
    (void)p.held.push_back(object);   // (room reserved above)
  }
  uint64_t fence_address = 0;
  if (p.user_fence) {
    int r = gem_.validate(*p.user_fence, true);
    if (r == 0) (void)p.held.push_back(p.user_fence);
    if (r == 0) r = platform_.gart_address(*p.user_fence, &fence_address);
    if (r != 0) [[unlikely]] return r;
    fence_address += p.user_fence_offset;
  }
  // The GDS, GWS and OA partition of the list (base and size in pool units).
  VmidResources resources;
  auto partition = [&](uint64_t bo, uint32_t* base, uint32_t* size) {
    const AmdGemRef object = bo != 0 ? gem_.held(bo) : AmdGemRef();
    if (!object) return;
    *base = static_cast<uint32_t>(object->placement().offset);
    *size = static_cast<uint32_t>(object->size() / kPage);
  };
  partition(p.bo_list->gds(), &resources.gds_base, &resources.gds_size);
  partition(p.bo_list->gws(), &resources.gws_base, &resources.gws_size);
  partition(p.bo_list->oa(), &resources.oa_base, &resources.oa_size);

  // Each IB inside one mapping of a buffer of the VM (17.1).
  for (uint32_t i = 0; i < p.gang_size; ++i) {
    for (const AmdCsIb& ib : p.gang[i].job->ibs.view()) {
      if (!gem_.range_mapped(ib.va, uint64_t{ib.dwords} * 4)) [[unlikely]] return kEinval;
    }
  }

  // The VM: no reserved VMID in a gang that cannot flush on several engines at once; ready; its pending updates written.
  const uint64_t owner = platform_.vm_owner();
  if (p.gang_size > 1 && !device_.concurrent_flush()) {
    for (uint32_t i = 0; i < p.gang_size; ++i) {
      AmdCoreVmidManager* vmids = device_.vmids(p.gang[i].entity->ring->hub);
      if (vmids != nullptr && vmids->uses_reserved(owner)) [[unlikely]] return kEinval;
    }
  }
  if (!gem_.vm().ready()) [[unlikely]] return kEinval;
  const int r = gem_.commit();
  if (r != 0) [[unlikely]] return r;

  p.vm.owner = owner;
  p.vm.pd_address = gem_.vm().root_pde();
  p.vm.tlb_seq = gem_.tlb_seq();
  p.vm.pasid = platform_.pasid();
  p.vm.cpu_updates = platform_.vm_cpu_updates();
  p.vm.resources = resources;
  for (uint32_t i = 0; i < p.gang_size; ++i) {
    AmdCsJob& job = *p.gang[i].job;
    job.vm = p.vm;
    job.vm.ring = job.ring;
    job.bo_list = p.bo_list;
    job.shadow = p.shadow;
    job.init_shadow = p.init_shadow;
    job.shadow_va = p.shadow_va;
    job.csa_va = p.csa_va;
    job.gds_va = p.gds_va;
  }
  AmdCsJob& leader = *p.gang[p.leader].job;
  leader.user_fence_bo = p.user_fence;
  leader.user_fence_address = fence_address;
  return 0;
}

int AmdCoreCsFile::submit(Parser& p, ByteView args) {
  Entity& lead = *p.gang[p.leader].entity;
  AmdCsJob& leader = *p.gang[p.leader].job;
  driver::ITimeSource& time = device_.time();

  // The leader's entity keeps 32 fences: wait for the one this submission replaces.
  const uint32_t slot = static_cast<uint32_t>(lead.sequence & (cs::kRememberedFences - 1));
  if (lead.fences[slot] && !lead.fences[slot]->signaled()) (void)lead.fences[slot]->wait(AmdCoreFence::kForever, time);

  // Implicit synchronization through the buffers' reservations.
  const uint64_t owner = p.vm.owner;
  List<AmdFenceRef> implicit(allocator_);
  auto collect = [&](const AmdGemRef& object) -> bool {
    const bool explicit_sync = (object->flags() & d::kAmdgpuGemCreateExplicitSync) != 0;
    return object->reservation().collect_for_submission(owner, explicit_sync, implicit);
  };
  for (const AmdBoListEntry& e : p.bo_list->entries()) {
    const AmdGemRef object = gem_.held(e.bo);
    if (object && !collect(object)) [[unlikely]] return kEnomem;
  }
  if (p.user_fence && !collect(p.user_fence)) [[unlikely]] return kEnomem;
  for (const AmdFenceRef& fence : implicit.view()) {
    SchedDependency added;
    added.fence = fence;
    if (!p.deps.push_back(static_cast<SchedDependency&&>(added))) [[unlikely]] return kEnomem;
  }
  // A dependency on the leader's own ring needs the caches flushed between the two jobs.
  const uint64_t own_ring = uint64_t{leader.ring} + 1;
  for (const SchedDependency& dep : p.deps.view()) leader.pipeline_sync |= dep.fence && dep.fence->origin() == own_ring;

  // The preamble's first appearance in the context.
  if ((leader.preamble_status & cs::kPreamblePresent) != 0) {
    CtxState* state = ctx_state_locked(p.ctx_id);
    if (state == nullptr) [[unlikely]] return kEnomem;
    if (!state->preamble_presented) {
      leader.preamble_status |= cs::kPreamblePresentFirst;
      state->preamble_presented = true;
    }
  }
  leader.user_fence_sequence = lead.sequence;

  // The gang members first; the leader depends on all of them having reached their rings.
  List<SchedDependency> leader_deps(allocator_);
  if (!leader_deps.append(p.deps.view())) [[unlikely]] return kEnomem;
  for (uint32_t i = 0; i < p.gang_size; ++i) {
    if (i == p.leader) continue;
    SchedDependency added;
    added.fence = p.gang[i].job->scheduled;
    if (!leader_deps.push_back(static_cast<SchedDependency&&>(added))) [[unlikely]] return kEnomem;
  }
  AmdFenceRef finished_of[cs::kGangSize];
  for (uint32_t i = 0; i < p.gang_size; ++i) finished_of[i] = p.gang[i].job->finished;
  const AmdFenceRef leader_scheduled = leader.scheduled;
  auto push = [&](uint32_t i, ArrayView<const SchedDependency> deps) -> int {
    AmdCsJob* job = p.gang[i].job;
    Entity& entity = *p.gang[i].entity;
    const int r = entity.ring->scheduler->push(entity.entity, AmdCoreCsJobs::cookie_of(job), deps, nullptr);
    if (r != 0) [[unlikely]] return r;
    p.gang[i].job = nullptr;   // the scheduler finishes it from now on (and the job may be gone at once)
    entity.last = finished_of[i];
    return 0;
  };
  for (uint32_t i = 0; i < p.gang_size; ++i) {
    if (i == p.leader) continue;
    const int r = push(i, p.deps.view());
    if (r != 0) [[unlikely]] return r;
  }
  {
    const int r = push(p.leader, leader_deps.view());
    if (r != 0) [[unlikely]] return r;
  }

  // The buffers remember the submission: the leader writes, the others read.
  const AmdFenceRef& leader_fence = finished_of[p.leader];
  auto reserve = [&](const AmdGemRef& object) {
    for (uint32_t i = 0; i < p.gang_size; ++i) {
      if (i != p.leader) (void)object->reservation().add(finished_of[i], FenceUsage::kRead, owner);
    }
    (void)object->reservation().add(leader_fence, FenceUsage::kWrite, owner);
  };
  for (const AmdBoListEntry& e : p.bo_list->entries()) {
    const AmdGemRef object = gem_.held(e.bo);
    if (object) reserve(object);
  }
  if (p.user_fence) reserve(p.user_fence);

  // The entity's fence window and the sequence number.
  const uint64_t seq = lead.sequence;
  lead.fences[slot] = leader_fence;
  lead.scheduled[slot] = leader_scheduled;
  ++lead.sequence;
  IAmdSyncObjects* sync = platform_.sync_objects();
  for (const Parser::Post& post : p.posts.view()) {
    if (sync != nullptr) (void)sync->signal(post.handle, post.point, leader_fence);
  }
  args.first(d::drm_amdgpu_cs::kSize).fill(0);
  (void)uapi_put(args, d::drm_amdgpu_cs::out_handle, seq);
  return 0;
}

// --- waits -----------------------------------------------------------------------------------------------------------------------------

int AmdCoreCsFile::lookup_fence(uint32_t ctx_id, uint32_t hw_ip, uint32_t instance, uint32_t ring, uint64_t seq, AmdFenceRef* out) {
  *out = AmdFenceRef();
  const Optional<AmdCtxInfo> info = contexts_.info(ctx_id);
  if (!info) [[unlikely]] return kEinval;
  if (hw_ip >= d::kAmdgpuHwIpNum || instance != 0 || ring >= cs_entities_per_ip(hw_ip)) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  Entity* entity = find_entity_locked(ctx_id, hw_ip, ring);
  if (entity == nullptr) {
    // No submission yet: the entity would be made with nothing in it (on a device without such rings: EINVAL).
    const uint32_t level = cs_hw_priority(hw_ip, info->effective_priority);
    if (device_.rings(hw_ip, level).empty() && device_.rings(hw_ip, 0).empty()) [[unlikely]] return kEinval;
    if (seq == ~uint64_t{0} || seq == 0) return 0;   // the newest of none: nothing to wait for
    return kEinval;
  }
  return get_fence_locked(*entity, seq, false, out);
}

int AmdCoreCsFile::wait_cs(ByteView args) {
  namespace f = d::drm_amdgpu_wait_cs;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  AmdFenceRef fence;
  int r = lookup_fence(static_cast<uint32_t>(get(args, f::in_ctx_id)), static_cast<uint32_t>(get(args, f::in_ip_type)),
                       static_cast<uint32_t>(get(args, f::in_ip_instance)), static_cast<uint32_t>(get(args, f::in_ring)),
                       get(args, f::in_handle), &fence);
  if (r != 0) [[unlikely]] return r;
  bool done = true;
  if (fence) {
    done = wait_until(fence, deadline_of(get(args, f::in_timeout)), device_.time());
    if (done && fence->error() != 0) return fence->error();
  }
  args.first(f::kSize).fill(0);
  (void)uapi_put(args, f::out_status, done ? 0u : 1u);
  return 0;
}

int AmdCoreCsFile::wait_fences(ByteView args) {
  namespace f = d::drm_amdgpu_wait_fences;
  namespace fe = d::drm_amdgpu_fence;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t count = static_cast<uint32_t>(get(args, f::in_fence_count));
  if (count == 0) [[unlikely]] return kEinval;
  ByteBuffer user(allocator_);
  if (!user.put_zeros(uint64_t{count} * fe::kSize)) [[unlikely]] return kEnomem;
  if (!platform_.copy_from_user(get(args, f::in_fences), user.writable_view())) [[unlikely]] return kEfault;
  const bool wait_all = get(args, f::in_wait_all) != 0;
  const uint64_t deadline = deadline_of(get(args, f::in_timeout_ns));
  driver::ITimeSource& time = device_.time();
  auto fence_of = [&](uint32_t i, AmdFenceRef* out) {
    const ConstByteView one = user.view().subview(uint64_t{i} * fe::kSize, fe::kSize);
    return lookup_fence(static_cast<uint32_t>(get(one, fe::ctx_id)), static_cast<uint32_t>(get(one, fe::ip_type)),
                        static_cast<uint32_t>(get(one, fe::ip_instance)), static_cast<uint32_t>(get(one, fe::ring)), get(one, fe::seq_no), out);
  };

  if (wait_all) {
    bool all = true;
    for (uint32_t i = 0; i < count; ++i) {
      AmdFenceRef fence;
      const int r = fence_of(i, &fence);
      if (r != 0) [[unlikely]] return r;
      if (!fence) continue;
      const bool done = wait_until(fence, deadline, time);
      if (done && fence->error() != 0) return fence->error();
      if (!done) {
        all = false;
        break;
      }
    }
    args.first(f::kSize).fill(0);
    (void)uapi_put(args, f::out_status, all ? 1u : 0u);
    return 0;
  }

  List<AmdFenceRef> fences(allocator_);
  if (!fences.resize(count)) [[unlikely]] return kEnomem;
  uint32_t first = ~0u;
  for (uint32_t i = 0; i < count; ++i) {
    const int r = fence_of(i, &fences[i]);
    if (r != 0) [[unlikely]] return r;
    if (!fences[i]) {   // signalled long ago: it wins at once
      first = i;
      break;
    }
  }
  bool signalled = first != ~0u;
  if (!signalled) {
    // Sleeps on every fence at once; the first one found signalled wins.
    const AmdWaitAnyResult any = amd_wait_any(allocator_, fences.view(), deadline, time);
    if (any.out_of_memory) [[unlikely]] return kEnomem;
    signalled = any.signalled;
    first = any.index;
  }
  args.first(f::kSize).fill(0);
  (void)uapi_put(args, f::out_status, signalled ? 1u : 0u);
  (void)uapi_put(args, f::out_first_signaled, first);
  return signalled && first < count && fences[first] ? fences[first]->error() : 0;
}

int AmdCoreCsFile::fence_to_handle(ByteView args) {
  namespace f = d::drm_amdgpu_fence_to_handle;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  AmdFenceRef fence;
  const int r = lookup_fence(static_cast<uint32_t>(get(args, f::in_fence_ctx_id)), static_cast<uint32_t>(get(args, f::in_fence_ip_type)),
                             static_cast<uint32_t>(get(args, f::in_fence_ip_instance)), static_cast<uint32_t>(get(args, f::in_fence_ring)),
                             get(args, f::in_fence_seq_no), &fence);
  if (r != 0) [[unlikely]] return r;
  if (!fence) {
    fence = amd_signaled_fence(allocator_);
    if (!fence) [[unlikely]] return kEnomem;
  }
  const uint32_t what = static_cast<uint32_t>(get(args, f::in_what));
  if (what != d::kAmdgpuFenceToHandleGetSyncobj && what != d::kAmdgpuFenceToHandleGetSyncobjFd && what != d::kAmdgpuFenceToHandleGetSyncFileFd)
      [[unlikely]] {
    return kEinval;
  }
  uint32_t handle = 0;
  const int e = platform_.export_fence(what, fence, &handle);
  if (e != 0) [[unlikely]] return e;
  (void)uapi_put(args, f::out_handle, handle);
  return 0;
}

}  // namespace hardware::amd_core
