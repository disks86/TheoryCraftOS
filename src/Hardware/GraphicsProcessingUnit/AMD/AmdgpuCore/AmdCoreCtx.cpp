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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCtx.hpp"

namespace hardware::amd_core {

namespace d = uapi::drm;
using namespace uapi_err;

namespace {

constexpr int32_t kUnset = static_cast<int32_t>(d::kAmdgpuCtxPriorityUnset);
constexpr int32_t kNormal = static_cast<int32_t>(d::kAmdgpuCtxPriorityNormal);

uint32_t get32(ConstByteView args, const uapi::UapiField& f) { return static_cast<uint32_t>(uapi_get(args, f).value_or(0)); }

SchedPriority sched_priority(int32_t ctx_priority) {
  return sched_priority_of_ctx(ctx_priority).value_or(SchedPriority::kNormal);
}

}  // namespace

bool ctx_priority_is_valid(int32_t priority) {
  switch (priority) {
    case static_cast<int32_t>(d::kAmdgpuCtxPriorityVeryLow):
    case static_cast<int32_t>(d::kAmdgpuCtxPriorityLow):
    case static_cast<int32_t>(d::kAmdgpuCtxPriorityNormal):
    case static_cast<int32_t>(d::kAmdgpuCtxPriorityHigh):
    case static_cast<int32_t>(d::kAmdgpuCtxPriorityVeryHigh):
      return true;
    default:
      return false;
  }
}

// --- the device's power-state holder -------------------------------------------------------------------------------------------------

uint64_t AmdCoreStablePstate::new_key() {
  kernel::ScopedMutex hold(lock_);
  return next_key_++;
}

int AmdCoreStablePstate::set_locked(uint64_t key, uint32_t pstate, uint32_t* saved) {
  if (pstate > d::kAmdgpuCtxStablePstatePeak) [[unlikely]] return kEinval;
  if (holder_ != 0 && holder_ != key) [[unlikely]] return kEbusy;
  const uint32_t current = device_.stable_pstate();
  if (current == pstate) return 0;
  const int r = device_.force_stable_pstate(pstate);
  if (r != 0) [[unlikely]] return r;
  if (holder_ == 0) {
    holder_ = key;
    *saved = current;
  }
  return 0;
}

int AmdCoreStablePstate::set(uint64_t key, uint32_t pstate, uint32_t* saved) {
  kernel::ScopedMutex hold(lock_);
  return set_locked(key, pstate, saved);
}

void AmdCoreStablePstate::release(uint64_t key, uint32_t saved) {
  kernel::ScopedMutex hold(lock_);
  if (holder_ == 0 || holder_ != key) return;
  uint32_t unused = 0;
  // Best effort, as the reference: the device is released whether or not the old level could be put back.
  (void)set_locked(key, saved, &unused);
  holder_ = 0;
}

Optional<uint64_t> AmdCoreStablePstate::holder() const {
  kernel::ScopedMutex hold(lock_);
  if (holder_ == 0) return {};
  return holder_;
}

// --- contexts ------------------------------------------------------------------------------------------------------------------------

AmdCoreCtxManager::AmdCoreCtxManager(allocators::IAllocator& allocator, AmdCoreStablePstate& pstate, IAmdCtxFile& file)
    : pstate_(pstate), file_(file), contexts_(allocator) {}

AmdCoreCtxManager::~AmdCoreCtxManager() {
  kernel::ScopedMutex hold(lock_);
  while (contexts_.count() != 0) {
    Ctx* first = nullptr;
    for (Ctx& c : contexts_) {
      first = &c;
      break;
    }
    destroy(first);
  }
}

AmdCoreCtxManager::Ctx* AmdCoreCtxManager::find(uint32_t id) {
  for (Ctx& c : contexts_) {
    if (c.id == id) return &c;
  }
  return nullptr;
}

const AmdCoreCtxManager::Ctx* AmdCoreCtxManager::find(uint32_t id) const {
  for (const Ctx& c : contexts_) {
    if (c.id == id) return &c;
  }
  return nullptr;
}

Optional<uint32_t> AmdCoreCtxManager::free_id() const {
  // The lowest free ID from 1 (an allocating XArray limited to 32 bits); none left when every ID up to UINT32_MAX is taken.
  for (uint32_t id = free_hint_; id != 0; ++id) {
    if (find(id) == nullptr) return id;
  }
  return {};
}

void AmdCoreCtxManager::destroy(Ctx* ctx) {
  // (lock_ held) The entities first: they point at ctx->sched.
  file_.context_freed(ctx->id, ctx->sched);
  pstate_.release(ctx->key, ctx->saved_pstate);
  if (ctx->id < free_hint_) free_hint_ = ctx->id;
  (void)contexts_.erase(ctx);
}

void AmdCoreCtxManager::set_override(Ctx& ctx, int32_t priority) {
  ctx.override_priority = priority;
  const int32_t effective = priority == kUnset ? ctx.init_priority : priority;
  file_.priority_changed(ctx.id, sched_priority(effective));
}

int AmdCoreCtxManager::alloc(int32_t priority, bool privileged, uint32_t* id) {
  if (priority > kNormal && !privileged) [[unlikely]] return kEacces;
  const Optional<uint32_t> new_id = free_id();
  if (!new_id.has_value()) [[unlikely]] return kEbusy;
  IAmdCtxDevice& device = pstate_.device();
  const uint64_t generation = file_.vm_generation();
  Ctx* ctx = contexts_.emplace(static_cast<uint32_t>(generation >> 32));
  if (ctx == nullptr) [[unlikely]] return kEnomem;
  ctx->id = *new_id;
  ctx->key = pstate_.new_key();
  ctx->generation = generation;
  ctx->init_priority = priority;
  ctx->override_priority = kUnset;
  ctx->reset_counter = device.gpu_reset_counter();
  ctx->reset_counter_query = ctx->reset_counter;
  ctx->saved_pstate = d::kAmdgpuCtxStablePstateNone;
  free_hint_ = *new_id + 1 == 0 ? *new_id : *new_id + 1;
  *id = *new_id;
  return 0;
}

int AmdCoreCtxManager::ioctl_ctx(ByteView args, bool privileged) {
  namespace f = d::drm_amdgpu_ctx;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t op = get32(args, f::in_op);
  const uint32_t flags = get32(args, f::in_flags);
  uint32_t id = get32(args, f::in_ctx_id);
  int32_t priority = static_cast<int32_t>(uapi_get(args, f::in_priority).value_or(0));
  if (!ctx_priority_is_valid(priority)) priority = kNormal;   // old callers left garbage here

  IAmdCtxDevice& device = pstate_.device();
  kernel::ScopedMutex hold(lock_);
  switch (op) {
    case d::kAmdgpuCtxOpAllocCtx: {
      if (flags != 0) [[unlikely]] return kEinval;
      const int r = alloc(priority, privileged, &id);
      (void)uapi_put(args, f::out_alloc_ctx_id, id);
      return r;
    }
    case d::kAmdgpuCtxOpFreeCtx: {
      if (flags != 0) [[unlikely]] return kEinval;
      Ctx* ctx = find(id);
      if (ctx == nullptr) [[unlikely]] return kEinval;
      destroy(ctx);
      return 0;
    }
    case d::kAmdgpuCtxOpQueryState: {
      if (flags != 0) [[unlikely]] return kEinval;
      Ctx* ctx = find(id);
      if (ctx == nullptr) [[unlikely]] return kEinval;
      const uint32_t reset_counter = device.gpu_reset_counter();
      (void)uapi_put(args, f::out_state_flags, 0);
      (void)uapi_put(args, f::out_state_hangs, 0);
      (void)uapi_put(args, f::out_state_reset_status,
                     ctx->reset_counter_query == reset_counter ? d::kAmdgpuCtxNoReset : d::kAmdgpuCtxUnknownReset);
      ctx->reset_counter_query = reset_counter;
      return 0;
    }
    case d::kAmdgpuCtxOpQueryState2: {
      if (flags != 0) [[unlikely]] return kEinval;
      Ctx* ctx = find(id);
      if (ctx == nullptr) [[unlikely]] return kEinval;
      uint64_t state = 0;
      state |= ctx->reset_counter != device.gpu_reset_counter() ? d::kAmdgpuCtxQuery2FlagsReset : 0u;
      state |= ctx->generation != file_.vm_generation() ? d::kAmdgpuCtxQuery2FlagsVramlost : 0u;
      state |= ctx->sched.guilty() ? d::kAmdgpuCtxQuery2FlagsGuilty : 0u;
      state |= device.in_reset() ? d::kAmdgpuCtxQuery2FlagsResetInProgress : 0u;
      int32_t ce = 0, ue = 0;
      if (device.ras_counts(&ce, &ue)) {
        if (ce != ctx->ras_ce) {
          ctx->ras_ce = ce;
          state |= d::kAmdgpuCtxQuery2FlagsRasCe;
        }
        if (ue != ctx->ras_ue) {
          ctx->ras_ue = ue;
          state |= d::kAmdgpuCtxQuery2FlagsRasUe;
        }
      }
      (void)uapi_put(args, f::out_state_flags, state);
      (void)uapi_put(args, f::out_state_hangs, 0);
      return 0;
    }
    case d::kAmdgpuCtxOpGetStablePstate: {
      if (flags != 0) [[unlikely]] return kEinval;
      // Any valid context reads the device's level (the ID is only checked).
      if (find(id) == nullptr) [[unlikely]] return kEinval;
      (void)uapi_put(args, f::out_pstate_flags, device.stable_pstate());
      return 0;
    }
    case d::kAmdgpuCtxOpSetStablePstate: {
      if ((flags & ~d::kAmdgpuCtxStablePstateFlagsMask) != 0) [[unlikely]] return kEinval;
      const uint32_t pstate = flags & d::kAmdgpuCtxStablePstateFlagsMask;
      if (pstate > d::kAmdgpuCtxStablePstatePeak) [[unlikely]] return kEinval;
      Ctx* ctx = find(id);
      if (ctx == nullptr) [[unlikely]] return kEinval;
      const int awake = device.runtime_resume();
      if (awake < 0) [[unlikely]] return awake;
      const int r = pstate_.set(ctx->key, pstate, &ctx->saved_pstate);
      device.runtime_put();
      return r;
    }
    default:
      return kEinval;
  }
}

void AmdCoreCtxManager::override_all(int32_t priority) {
  kernel::ScopedMutex hold(lock_);
  for (Ctx& c : contexts_) set_override(c, priority);
}

int AmdCoreCtxManager::override_one(uint32_t ctx_id, int32_t priority) {
  kernel::ScopedMutex hold(lock_);
  Ctx* ctx = find(ctx_id);
  if (ctx == nullptr) [[unlikely]] return kEinval;
  set_override(*ctx, priority);
  return 0;
}

SchedContext* AmdCoreCtxManager::sched_context(uint32_t ctx_id) {
  kernel::ScopedMutex hold(lock_);
  Ctx* ctx = find(ctx_id);
  return ctx != nullptr ? &ctx->sched : nullptr;
}

Optional<AmdCtxInfo> AmdCoreCtxManager::info(uint32_t ctx_id) const {
  kernel::ScopedMutex hold(lock_);
  const Ctx* ctx = find(ctx_id);
  if (ctx == nullptr) return {};
  AmdCtxInfo i;
  i.id = ctx->id;
  i.init_priority = ctx->init_priority;
  i.override_priority = ctx->override_priority;
  i.effective_priority = ctx->override_priority == kUnset ? ctx->init_priority : ctx->override_priority;
  i.reset_counter = ctx->reset_counter;
  i.reset_counter_query = ctx->reset_counter_query;
  i.generation = ctx->generation;
  i.saved_pstate = ctx->saved_pstate;
  return i;
}

uint32_t AmdCoreCtxManager::count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(contexts_.count());
}

// --- SCHED, PROC_OPTIONS -------------------------------------------------------------------------------------------------------------

int amdgpu_ioctl_sched(ConstByteView args, IAmdCtxFiles& files, bool master) {
  namespace f = d::drm_amdgpu_sched;
  if (!master) [[unlikely]] return kEacces;   // a DRM_MASTER ioctl
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t op = get32(args, f::in_op);
  if (op != d::kAmdgpuSchedOpProcessPriorityOverride && op != d::kAmdgpuSchedOpContextPriorityOverride) [[unlikely]] {
    return kEinval;
  }
  const int32_t priority = static_cast<int32_t>(uapi_get(args, f::in_priority).value_or(0));
  if (!ctx_priority_is_valid(priority)) [[unlikely]] return kEinval;
  AmdCoreCtxManager* target = files.file(get32(args, f::in_fd));
  if (target == nullptr) [[unlikely]] return kEinval;
  if (op == d::kAmdgpuSchedOpProcessPriorityOverride) {
    target->override_all(priority);
    return 0;
  }
  return target->override_one(get32(args, f::in_ctx_id), priority);
}

int amdgpu_ioctl_proc_options(ConstByteView args, IAmdProcOptions& options) {
  namespace f = d::drm_amdgpu_proc_options;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  if (get32(args, f::op) != d::kAmdgpuProcOptionsOpKfdSigbusDelay) [[unlikely]] return kEinval;
  return options.set_kfd_sigbus_delay(get32(args, f::kfd_sigbus_delay_value));
}

}  // namespace hardware::amd_core
