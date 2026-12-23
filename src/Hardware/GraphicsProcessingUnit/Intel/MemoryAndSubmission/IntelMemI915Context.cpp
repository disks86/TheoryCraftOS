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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"

namespace hardware::intel_mem {

namespace u = uapi_i915;

namespace {

constexpr uint32_t kSseuSize = sizeof(u::I915GemContextParamSseu);
constexpr uint32_t kMaxMapEngines = 64;                 // I915_EXEC_RING_MASK + 1
constexpr uint64_t kMaxSiblingBytes = 4ull << 20;       // the reference's largest kernel allocation for a sibling array
constexpr uint16_t kInvalidEngine = 0xffff;             // (u16)I915_ENGINE_CLASS_INVALID and (u16)I915_ENGINE_CLASS_INVALID_NONE
constexpr int64_t kMaxPriority = 1023, kMinPriority = -1023;

}  // namespace

// The engine map being built by set_engines(): the slots and siblings go straight into the context and are dropped again on failure.
struct IntelMemI915File::EngineSet {
  IntelMemI915Context& context;
  uint32_t count;
};

IntelMemI915File::IntelMemI915File(const I915DeviceFacts& facts, IntelMemI915DeviceState& device, IIntelMemI915VmBackend& backend,
                                   allocators::IAllocator& allocator, uint64_t ggtt_total)
    : facts_(facts), device_(device), backend_(backend), allocator_(allocator), ggtt_total_(ggtt_total), vms_(allocator),
      contexts_(allocator) {}

IntelMemI915File::~IntelMemI915File() {
  kernel::ScopedMutex lock(mutex_);
  for (auto& entry : contexts_) entry.value->closed = true;
  contexts_.clear();
  vms_.clear();
}

// ---------------------------------------------------------------- ids and lookups

uint32_t IntelMemI915File::lowest_free_context_id_locked() const {
  uint32_t id = 1;
  while (id != 0 && contexts_.contains(id)) ++id;
  return id;   // 0: all 2^32 - 1 ids taken
}

uint32_t IntelMemI915File::lowest_free_vm_id_locked() const {
  uint32_t id = 1;
  while (id != 0 && vms_.contains(id)) ++id;
  return id;
}

bool IntelMemI915File::lookup_engine(uint16_t engine_class, uint16_t instance, const I915EngineFacts** out) const {
  // The reference looks engines up by the low byte of class and instance.
  *out = facts_.find_engine(static_cast<uint8_t>(engine_class), static_cast<uint8_t>(instance));
  return *out != nullptr;
}

int32_t IntelMemI915File::new_vm_locked(SharedPointer<IntelMemI915Vm>* out) {
  uint64_t token = 0, total = 0;
  const int32_t made = backend_.create_vm(&token, &total);
  if (made != 0) [[unlikely]] return made;
  SharedPointer<IntelMemI915Vm> vm = SharedPointer<IntelMemI915Vm>::make(allocator_, backend_, token, total);
  if (!vm) [[unlikely]] {
    backend_.destroy_vm(token);
    return -err::kNoMem;
  }
  *out = vm;
  return 0;
}

int32_t IntelMemI915File::finalize_locked(IntelMemI915Context& c) {
  if (!c.proto) return 0;
  // The engine map as a whole: a virtual engine needs distinct siblings of one class (the execlist virtual engine's rules).
  for (uint64_t i = 0; i < c.slots_.count(); ++i) {
    const I915EngineSlot& slot = c.slots_[i];
    if (slot.type != I915SlotType::Balanced) continue;
    for (uint32_t a = 0; a < slot.num_siblings; ++a) {
      const uint32_t ea = c.siblings_[slot.first_sibling + a];
      for (uint32_t b = 0; b < a; ++b) {
        const uint32_t eb = c.siblings_[slot.first_sibling + b];
        if (ea == eb || (ea & 0xffffu) != (eb & 0xffffu)) [[unlikely]] return -err::kInval;
      }
    }
  }
  if (!c.vm && full_ppgtt()) {
    const int32_t made = new_vm_locked(&c.vm);
    if (made != 0) [[unlikely]] return made;
  }
  c.proto = false;
  return 0;
}

int32_t IntelMemI915File::lookup_locked(uint32_t id, SharedPointer<IntelMemI915Context>* out) {
  SharedPointer<IntelMemI915Context>* found = contexts_.find(id);
  if (found == nullptr) [[unlikely]] return -err::kNoEnt;
  const int32_t done = finalize_locked(**found);
  if (done != 0) [[unlikely]] return done;
  *out = *found;
  return 0;
}

int32_t IntelMemI915File::lookup(uint32_t id, SharedPointer<IntelMemI915Context>* out) {
  kernel::ScopedMutex lock(mutex_);
  return lookup_locked(id, out);
}

int32_t IntelMemI915File::select_engines(IntelMemI915Context& c, uint64_t exec_flags, I915ExecEngines* out) {
  kernel::ScopedMutex lock(mutex_);
  out->engines.clear();
  const uint32_t selector = static_cast<uint32_t>(exec_flags & u::kI915ExecRingMask);
  if (c.user_engines) {
    if (selector >= c.slots_.count()) [[unlikely]] return -err::kInval;
    const I915EngineSlot& slot = c.slots_[selector];
    if (slot.type == I915SlotType::Invalid) [[unlikely]] return -err::kInval;
    out->type = slot.type;
    out->sseu = slot.sseu;
    out->sseu_set = slot.sseu_set;
    if (slot.type == I915SlotType::Physical) {
      out->width = 1;
      out->siblings = 1;
      return out->engines.push_back(slot.engine) ? 0 : -err::kNoMem;
    }
    out->width = slot.type == I915SlotType::Parallel ? slot.width : 1;
    out->siblings = slot.num_siblings;
    const uint64_t n = uint64_t{out->width} * slot.num_siblings;
    if (!out->engines.reserve(n)) [[unlikely]] return -err::kNoMem;
    for (uint64_t i = 0; i < n; ++i) (void)out->engines.push_back(c.siblings_[slot.first_sibling + i]);
    return 0;
  }

  const uint32_t bsd = static_cast<uint32_t>(exec_flags & u::kI915ExecBsdMask);
  if (selector != u::kI915ExecBsd && bsd != 0) [[unlikely]] return -err::kInval;
  uint16_t engine_class = 0, instance = 0;
  switch (selector) {
    case u::kI915ExecDefault:
    case u::kI915ExecRender: engine_class = static_cast<uint16_t>(I915EngineClass::Render); break;
    case u::kI915ExecBlt: engine_class = static_cast<uint16_t>(I915EngineClass::Copy); break;
    case u::kI915ExecVebox: engine_class = static_cast<uint16_t>(I915EngineClass::VideoEnhance); break;
    case u::kI915ExecBsd: {
      engine_class = static_cast<uint16_t>(I915EngineClass::Video);
      uint32_t video = 0;
      for (uint32_t i = 0; i < facts_.engine_count; ++i) video += facts_.engines[i].engine_class == I915EngineClass::Video;
      if (video > 1) {
        if (bsd == u::kI915ExecBsdDefault) {
          if (bsd_engine_ < 0) bsd_engine_ = static_cast<int32_t>(device_.next_bsd_choice() % video);
          instance = static_cast<uint16_t>(bsd_engine_);
        } else if (bsd == u::kI915ExecBsdRing1 || bsd == u::kI915ExecBsdRing2) {
          instance = static_cast<uint16_t>((bsd >> u::kI915ExecBsdShift) - 1u);
        } else [[unlikely]] {
          return -err::kInval;
        }
      }
      break;
    }
    default: [[unlikely]] return -err::kInval;
  }
  if (facts_.find_engine(engine_class, instance) == nullptr) [[unlikely]] return -err::kInval;
  out->type = I915SlotType::Physical;
  out->width = 1;
  out->siblings = 1;
  out->sseu_set = engine_class == static_cast<uint16_t>(I915EngineClass::Render) && c.legacy_sseu_set;
  out->sseu = out->sseu_set ? c.legacy_render_sseu : I915Sseu{};
  return out->engines.push_back(pack_engine(engine_class, instance)) ? 0 : -err::kNoMem;
}

int32_t IntelMemI915File::make_default_locked(IntelMemI915Context& c, bool proto) {
  c.proto = proto;
  c.bannable = true;
  c.recoverable = true;
  c.persistent = facts_.hangcheck;
  c.priority = 0;
  return 0;
}

int32_t IntelMemI915File::open() {
  kernel::ScopedMutex lock(mutex_);
  if (contexts_.contains(0)) [[unlikely]] return -err::kExist;
  SharedPointer<IntelMemI915Context> c = SharedPointer<IntelMemI915Context>::make(allocator_, allocator_);
  if (!c) [[unlikely]] return -err::kNoMem;
  (void)make_default_locked(*c, true);
  const int32_t done = finalize_locked(*c);
  if (done != 0) [[unlikely]] return done;
  if (!contexts_.put(0, c)) [[unlikely]] return -err::kNoMem;
  return 0;
}

uint32_t IntelMemI915File::vm_count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(vms_.count());
}

uint32_t IntelMemI915File::context_count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(contexts_.count());
}

void IntelMemI915File::set_banned(bool banned) {
  kernel::ScopedMutex lock(mutex_);
  banned_ = banned;
}

void IntelMemI915File::note_guilty(IntelMemI915Context& context) {
  kernel::ScopedMutex lock(mutex_);
  ++context.guilty;
}

void IntelMemI915File::note_victim(IntelMemI915Context& context) {
  kernel::ScopedMutex lock(mutex_);
  ++context.victim;
}

void IntelMemI915File::snapshot(IntelMemI915Context& context, I915ContextSnapshot* out) {
  kernel::ScopedMutex lock(mutex_);
  out->params.priority = context.priority;
  out->params.bannable = context.bannable;
  out->params.recoverable = context.recoverable;
  out->params.persistent = context.persistent;
  out->params.no_error_capture = context.no_error_capture;
  out->params.protected_content = context.protected_content;
  out->params.low_latency = context.low_latency;
  out->closed = context.closed;
  out->single_timeline = context.single_timeline;
  out->timeline = context.single_timeline ? context.timeline_fence : SharedPointer<IntelMemDmaFence>();
}

void IntelMemI915File::set_timeline(IntelMemI915Context& context, const SharedPointer<IntelMemDmaFence>& fence) {
  kernel::ScopedMutex lock(mutex_);
  if (context.single_timeline) context.timeline_fence = fence;
}

// ---------------------------------------------------------------- VMs

int32_t IntelMemI915File::vm_create(u::I915GemVmControl* arg, IIntelMemUserMemory& user) {
  if (!full_ppgtt()) [[unlikely]] return -err::kNoDev;
  if (arg->flags != 0) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemI915Vm> vm;
  const int32_t made = new_vm_locked(&vm);
  if (made != 0) [[unlikely]] return made;
  if (arg->extensions != 0) {
    // No extension is defined for VM_CREATE: any link is EINVAL (after the chain's own checks).
    const int32_t walked = walk_i915_extensions(user, arg->extensions, [](uint32_t, uint64_t, const u::I915UserExtension&) {
      return -err::kInval;
    });
    if (walked != 0) [[unlikely]] return walked;   // `vm` goes, and with it the address space
  }
  const uint32_t id = lowest_free_vm_id_locked();
  if (id == 0 || !vms_.put(id, vm)) [[unlikely]] return -err::kNoMem;
  arg->vm_id = id;
  return 0;
}

int32_t IntelMemI915File::vm_destroy(const u::I915GemVmControl& arg) {
  if (arg.flags != 0 || arg.extensions != 0) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  if (!vms_.remove(arg.vm_id)) [[unlikely]] return -err::kNoEnt;
  return 0;
}

// ---------------------------------------------------------------- contexts

int32_t IntelMemI915File::context_create(u::I915GemContextCreateExt* arg, const IntelMemCaller& caller, IIntelMemUserMemory& user) {
  bool logical = false;
  for (uint32_t i = 0; i < facts_.engine_count; ++i) logical |= facts_.engines[i].has_context_image;
  if (!logical) [[unlikely]] return -err::kNoDev;
  const uint32_t known = u::kI915ContextCreateFlagsUseExtensions | u::kI915ContextCreateFlagsSingleTimeline;
  if ((arg->flags & ~known) != 0) [[unlikely]] return -err::kInval;
  if (device_.terminally_wedged()) [[unlikely]] return -err::kIo;

  kernel::ScopedMutex lock(mutex_);
  if (banned_) [[unlikely]] return -err::kIo;
  SharedPointer<IntelMemI915Context> c = SharedPointer<IntelMemI915Context>::make(allocator_, allocator_);
  if (!c) [[unlikely]] return -err::kNoMem;
  (void)make_default_locked(*c, true);
  if (arg->flags & u::kI915ContextCreateFlagsSingleTimeline) {
    if (!execlists()) [[unlikely]] return -err::kInval;
    c->single_timeline = true;
  }
  if (arg->flags & u::kI915ContextCreateFlagsUseExtensions) {
    const int32_t walked = walk_i915_extensions(user, arg->extensions, [&](uint32_t name, uint64_t address, const u::I915UserExtension&) {
      if (name != u::kI915ContextCreateExtSetparam) return -err::kInval;   // CLONE (1) was removed; nothing else exists
      u::I915GemContextCreateExtSetparam local{};
      if (!user_read(user, address, &local)) [[unlikely]] return -err::kFault;
      if (local.param.ctx_id != 0) [[unlikely]] return -err::kInval;
      uint32_t size = local.param.size;
      return set_proto_param(*c, local.param, caller, user, &size);
    });
    if (walked != 0) [[unlikely]] return walked;
  }
  const uint32_t id = lowest_free_context_id_locked();
  if (id == 0) [[unlikely]] return -err::kNoMem;
  if (facts_.device.gen() > 12) {
    const int32_t done = finalize_locked(*c);
    if (done != 0) [[unlikely]] return done;
  }
  if (!contexts_.put(id, c)) [[unlikely]] return -err::kNoMem;
  arg->ctx_id = id;
  return 0;
}

int32_t IntelMemI915File::context_destroy(const u::I915GemContextDestroy& arg) {
  if (arg.pad != 0) [[unlikely]] return -err::kInval;
  if (arg.ctx_id == 0) [[unlikely]] return -err::kNoEnt;
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemI915Context>* found = contexts_.find(arg.ctx_id);
  if (found == nullptr) [[unlikely]] return -err::kNoEnt;
  (*found)->closed = true;   // a holder (a queued execbuffer) sees it; the execution path cancels non-persistent work
  (void)contexts_.remove(arg.ctx_id);
  return 0;
}

int32_t IntelMemI915File::validate_priority(const u::I915GemContextParam& arg, const IntelMemCaller& caller) {
  if (arg.size != 0) [[unlikely]] return -err::kInval;
  if (!(facts_.scheduler_caps & u::kI915SchedulerCapPriority)) [[unlikely]] return -err::kNoDev;
  const int64_t priority = static_cast<int64_t>(arg.value);
  if (priority > kMaxPriority || priority < kMinPriority) [[unlikely]] return -err::kInval;
  if (priority > 0 && !caller.sys_nice) [[unlikely]] return -err::kPerm;
  return 0;
}

int32_t IntelMemI915File::set_persistence(IntelMemI915Context& c, bool persist) {
  if (persist) {
    if (!facts_.hangcheck) [[unlikely]] return -err::kInval;   // persistent work must be watched by hang checking
  } else {
    // Cancelling a context's work on close uses preempt-to-idle, and a reset of that one engine when that fails.
    if (!(facts_.scheduler_caps & u::kI915SchedulerCapPreemption)) [[unlikely]] return -err::kNoDev;
    if (!facts_.has_engine_reset) [[unlikely]] return -err::kNoDev;
  }
  c.persistent = persist;
  return 0;
}

int32_t IntelMemI915File::set_protected(IntelMemI915Context& c, bool on) {
  if (!on) {
    c.protected_content = false;
    return 0;
  }
  // Protected content needs a PXP session, which the GSC firmware runs; this unit has no PXP (not part of its document).
  return -err::kNoDev;
}

I915Sseu IntelMemI915File::default_sseu() const {
  I915Sseu s;
  s.slice_mask = facts_.topology.slice_mask;
  s.subslice_mask = static_cast<uint8_t>(facts_.topology.subslice_mask[0] & 0xffu);
  s.min_eus_per_subslice = facts_.topology.max_eus_per_subslice;
  s.max_eus_per_subslice = facts_.topology.max_eus_per_subslice;
  return s;
}

int32_t IntelMemI915File::sseu_from_user(const u::I915GemContextParamSseu& in, I915Sseu* out) {
  const I915Topology& t = facts_.topology;
  const uint32_t device_subslices = static_cast<uint32_t>(t.subslice_mask[0] & 0xffu);
  if (in.slice_mask == 0 || in.subslice_mask == 0 || in.min_eus_per_subslice == 0 || in.max_eus_per_subslice == 0) [[unlikely]] {
    return -err::kInval;
  }
  if (in.max_eus_per_subslice < in.min_eus_per_subslice) [[unlikely]] return -err::kInval;
  if (in.slice_mask > 0xff || in.subslice_mask > 0xff || in.min_eus_per_subslice > 0xff || in.max_eus_per_subslice > 0xff) [[unlikely]] {
    return -err::kInval;   // the context fields are one byte each
  }
  if ((in.slice_mask & ~uint64_t{t.slice_mask}) != 0) [[unlikely]] return -err::kInval;
  if ((in.subslice_mask & ~uint64_t{device_subslices}) != 0) [[unlikely]] return -err::kInval;
  if (in.max_eus_per_subslice > t.max_eus_per_subslice) [[unlikely]] return -err::kInval;
  I915Sseu s;
  s.slice_mask = static_cast<uint8_t>(in.slice_mask);
  s.subslice_mask = static_cast<uint8_t>(in.subslice_mask);
  s.min_eus_per_subslice = static_cast<uint8_t>(in.min_eus_per_subslice);
  s.max_eus_per_subslice = static_cast<uint8_t>(in.max_eus_per_subslice);
  if (facts_.device.gen() == 11) {
    // The gen 11 power-gating rules: whole slices, or one slice with all or half of its subslices (an even number above four), and
    // every EU of each subslice.
    const uint32_t hw_s = static_cast<uint32_t>(__builtin_popcount(t.slice_mask));
    const uint32_t hw_ss = static_cast<uint32_t>(__builtin_popcount(device_subslices));
    const uint32_t req_s = static_cast<uint32_t>(__builtin_popcount(s.slice_mask));
    const uint32_t req_ss = static_cast<uint32_t>(__builtin_popcount(s.subslice_mask));
    if (req_s > 1 && req_ss != hw_ss) [[unlikely]] return -err::kInval;
    if (req_ss > 4 && (req_ss & 1u)) [[unlikely]] return -err::kInval;
    if (req_s == 1 && req_ss < hw_ss && req_ss > hw_ss / 2) [[unlikely]] return -err::kInval;
    if (req_s != 1 && req_s != hw_s) [[unlikely]] return -err::kInval;
    if (req_s == 1 && req_ss != hw_ss && req_ss != hw_ss / 2) [[unlikely]] return -err::kInval;
    if (in.min_eus_per_subslice != t.max_eus_per_subslice || in.max_eus_per_subslice != t.max_eus_per_subslice) [[unlikely]] {
      return -err::kInval;
    }
  }
  *out = s;
  return 0;
}

// Where an SSEU setting of `in` goes in context `c` (proto rules or real-context rules).
int32_t IntelMemI915File::sseu_target(IntelMemI915Context& c, const u::I915GemContextParamSseu& in, bool real, I915Sseu** target,
                                      bool** set_flag) {
  const bool by_index = (in.flags & u::kI915ContextSseuFlagEngineIndex) != 0;
  if (by_index != c.user_engines) [[unlikely]] return -err::kInval;
  if (c.user_engines) {
    const uint32_t index = in.engine.engine_instance;
    if (index >= c.slots_.count()) [[unlikely]] return -err::kInval;
    I915EngineSlot& slot = c.slots_[index];
    if (!real) {
      // A proto-context takes only a physical render engine.
      if (slot.type != I915SlotType::Physical || (slot.engine & 0xffffu) != static_cast<uint16_t>(I915EngineClass::Render)) [[unlikely]] {
        return -err::kInval;
      }
    } else {
      if (slot.type == I915SlotType::Invalid) [[unlikely]] return -err::kInval;
      const uint32_t engine = slot.type == I915SlotType::Physical ? slot.engine : c.siblings_[slot.first_sibling];
      if ((engine & 0xffffu) != static_cast<uint16_t>(I915EngineClass::Render)) [[unlikely]] return -err::kNoDev;
    }
    *target = &slot.sseu;
    *set_flag = &slot.sseu_set;
    return 0;
  }
  if (!real) {
    if (in.engine.engine_class != static_cast<uint16_t>(I915EngineClass::Render) || in.engine.engine_instance != 0) [[unlikely]] {
      return -err::kInval;
    }
  } else {
    const I915EngineFacts* engine = nullptr;
    if (!lookup_engine(in.engine.engine_class, in.engine.engine_instance, &engine)) [[unlikely]] return -err::kInval;
    if (engine->engine_class != I915EngineClass::Render) [[unlikely]] return -err::kNoDev;
  }
  *target = &c.legacy_render_sseu;
  *set_flag = &c.legacy_sseu_set;
  return 0;
}

int32_t IntelMemI915File::get_sseu(IntelMemI915Context& c, u::I915GemContextParam* arg, IIntelMemUserMemory& user) {
  if (arg->size == 0) {
    arg->size = kSseuSize;   // the size the caller must pass
    return 0;
  }
  if (arg->size < kSseuSize) [[unlikely]] return -err::kInval;
  u::I915GemContextParamSseu s{};
  if (!user_read(user, arg->value, &s)) [[unlikely]] return -err::kFault;
  if (s.rsvd != 0) [[unlikely]] return -err::kInval;
  if ((s.flags & ~u::kI915ContextSseuFlagEngineIndex) != 0) [[unlikely]] return -err::kInval;
  const bool by_index = (s.flags & u::kI915ContextSseuFlagEngineIndex) != 0;
  if (by_index != c.user_engines) [[unlikely]] return -err::kInval;
  I915Sseu value = default_sseu();
  if (c.user_engines) {
    const uint32_t index = s.engine.engine_instance;
    if (index >= c.slots_.count() || c.slots_[index].type == I915SlotType::Invalid) [[unlikely]] return -err::kInval;
    if (c.slots_[index].sseu_set) value = c.slots_[index].sseu;
  } else {
    const I915EngineFacts* engine = nullptr;
    if (!lookup_engine(s.engine.engine_class, s.engine.engine_instance, &engine)) [[unlikely]] return -err::kInval;
    if (engine->engine_class == I915EngineClass::Render && c.legacy_sseu_set) value = c.legacy_render_sseu;
  }
  s.slice_mask = value.slice_mask;
  s.subslice_mask = value.subslice_mask;
  s.min_eus_per_subslice = value.min_eus_per_subslice;
  s.max_eus_per_subslice = value.max_eus_per_subslice;
  if (!user_write(user, arg->value, s)) [[unlikely]] return -err::kFault;
  arg->size = kSseuSize;
  return 0;
}

int32_t IntelMemI915File::engine_extension(EngineSet& set, uint32_t name, uint64_t address, IIntelMemUserMemory& user) {
  IntelMemI915Context& c = set.context;
  auto read_engine = [&](uint64_t at, const I915EngineFacts** engine, uint32_t* packed) -> int32_t {
    u::I915EngineClassInstance ci{};
    if (!user_read(user, at, &ci)) [[unlikely]] return -err::kFault;
    if (!lookup_engine(ci.engine_class, ci.engine_instance, engine)) [[unlikely]] return -err::kInval;
    *packed = pack_engine(static_cast<uint16_t>((*engine)->engine_class), (*engine)->instance);
    return 0;
  };
  switch (name) {
    case u::kI915ContextEnginesExtLoadBalance: {
      if (!execlists()) [[unlikely]] return -err::kNoDev;
      u::I915ContextEnginesLoadBalance ext{};
      if (!user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
      if (ext.engine_index >= set.count) [[unlikely]] return -err::kInval;
      I915EngineSlot& slot = c.slots_[ext.engine_index];
      if (slot.type != I915SlotType::Invalid) [[unlikely]] return -err::kExist;
      if (ext.flags != 0 || ext.mbz64 != 0) [[unlikely]] return -err::kInval;
      if (ext.num_siblings == 0) return 0;
      const uint64_t first = c.siblings_.count();
      for (uint32_t n = 0; n < ext.num_siblings; ++n) {
        const I915EngineFacts* engine = nullptr;
        uint32_t packed = 0;
        const int32_t r = read_engine(address + u::kI915ContextEnginesLoadBalanceEnginesOffset + 4ull * n, &engine, &packed);
        if (r != 0) [[unlikely]] {
          (void)c.siblings_.resize(first);
          return r;
        }
        if (!c.siblings_.push_back(packed)) [[unlikely]] {
          (void)c.siblings_.resize(first);
          return -err::kNoMem;
        }
      }
      if (ext.num_siblings == 1) {
        slot.type = I915SlotType::Physical;
        slot.engine = c.siblings_[first];
        (void)c.siblings_.resize(first);
      } else {
        slot.type = I915SlotType::Balanced;
        slot.num_siblings = ext.num_siblings;
        slot.first_sibling = static_cast<uint32_t>(first);
      }
      return 0;
    }
    case u::kI915ContextEnginesExtBond: {
      const IntelMemDevice& d = facts_.device;
      if (d.gen() >= 12 && d.platform != Platform::TigerLake && d.platform != Platform::RocketLake && d.platform != Platform::AlderLake)
          [[unlikely]] {
        return -err::kNoDev;
      }
      u::I915ContextEnginesBond ext{};
      if (!user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
      if (ext.virtual_index >= set.count) [[unlikely]] return -err::kInval;
      if (c.slots_[ext.virtual_index].type != I915SlotType::Physical) [[unlikely]] return -err::kInval;
      if ((ext.flags | ext.mbz64[0] | ext.mbz64[1] | ext.mbz64[2] | ext.mbz64[3]) != 0) [[unlikely]] return -err::kInval;
      const I915EngineFacts* master = nullptr;
      if (!lookup_engine(ext.master.engine_class, ext.master.engine_instance, &master)) [[unlikely]] return -err::kInval;
      if (facts_.guc_submission) [[unlikely]] return -err::kNoDev;
      // Bonds are checked and otherwise ignored (the reference keeps none: bonding was replaced by parallel submission).
      for (uint32_t n = 0; n < ext.num_bonds; ++n) {
        const I915EngineFacts* bond = nullptr;
        uint32_t packed = 0;
        const int32_t r = read_engine(address + u::kI915ContextEnginesBondEnginesOffset + 4ull * n, &bond, &packed);
        if (r != 0) [[unlikely]] return r;
      }
      return 0;
    }
    case u::kI915ContextEnginesExtParallelSubmit: {
      u::I915ContextEnginesParallelSubmit ext{};
      if (!user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
      if (!facts_.guc_submission && ext.num_siblings != 1) [[unlikely]] return -err::kInval;
      if (ext.engine_index >= set.count) [[unlikely]] return -err::kInval;
      I915EngineSlot& slot = c.slots_[ext.engine_index];
      if (slot.type != I915SlotType::Invalid) [[unlikely]] return -err::kInval;
      if (ext.flags != 0) [[unlikely]] return -err::kInval;
      if ((ext.mbz64[0] | ext.mbz64[1] | ext.mbz64[2]) != 0) [[unlikely]] return -err::kInval;
      if (ext.width < 2 || ext.num_siblings < 1) [[unlikely]] return -err::kInval;
      const uint64_t total = uint64_t{ext.width} * ext.num_siblings;
      if (total * 8 > kMaxSiblingBytes) [[unlikely]] return -err::kNoMem;
      const uint64_t first = c.siblings_.count();
      uint16_t previous_class = 0;
      uint64_t previous_mask = 0;
      for (uint32_t i = 0; i < ext.width; ++i) {
        uint64_t mask = 0;
        for (uint32_t j = 0; j < ext.num_siblings; ++j) {
          const uint64_t n = uint64_t{i} * ext.num_siblings + j;
          const I915EngineFacts* engine = nullptr;
          uint32_t packed = 0;
          int32_t r = read_engine(address + u::kI915ContextEnginesParallelSubmitEnginesOffset + 4 * n, &engine, &packed);
          if (r == 0 && (engine->engine_class == I915EngineClass::Render || engine->engine_class == I915EngineClass::Compute)) r = -err::kInval;
          if (r == 0 && n != 0 && static_cast<uint16_t>(engine->engine_class) != previous_class) r = -err::kInval;
          if (r == 0 && !c.siblings_.push_back(packed)) r = -err::kNoMem;
          if (r != 0) [[unlikely]] {
            (void)c.siblings_.resize(first);
            return r;
          }
          previous_class = static_cast<uint16_t>(engine->engine_class);
          mask |= uint64_t{1} << (engine->logical_instance & 63u);
        }
        if (i > 0 && mask != previous_mask << 1) [[unlikely]] {   // each batch's engines one logical instance after the previous
          (void)c.siblings_.resize(first);
          return -err::kInval;
        }
        previous_mask = mask;
      }
      slot.type = I915SlotType::Parallel;
      slot.num_siblings = ext.num_siblings;
      slot.width = ext.width;
      slot.first_sibling = static_cast<uint32_t>(first);
      return 0;
    }
    default:
      return -err::kInval;
  }
}

int32_t IntelMemI915File::set_engines(IntelMemI915Context& c, const u::I915GemContextParam& arg, IIntelMemUserMemory& user) {
  if (c.user_engines) [[unlikely]] return -err::kInval;   // set once only
  const uint32_t header = sizeof(u::I915ContextParamEngines);
  if (arg.size < header || (arg.size - header) % sizeof(u::I915EngineClassInstance) != 0) [[unlikely]] return -err::kInval;
  const uint32_t count = (arg.size - header) / sizeof(u::I915EngineClassInstance);
  if (count > kMaxMapEngines) [[unlikely]] return -err::kInval;
  if (!c.slots_.resize(count)) [[unlikely]] return -err::kNoMem;
  auto fail = [&](int32_t error) {
    (void)c.slots_.resize(0);
    (void)c.siblings_.resize(0);
    return error;
  };
  for (uint32_t n = 0; n < count; ++n) {
    c.slots_[n] = I915EngineSlot{};
    u::I915EngineClassInstance ci{};
    if (!user_read(user, arg.value + u::kI915ContextParamEnginesEnginesOffset + 4ull * n, &ci)) [[unlikely]] return fail(-err::kFault);
    if (ci.engine_class == kInvalidEngine && ci.engine_instance == kInvalidEngine) continue;   // an empty slot
    const I915EngineFacts* engine = nullptr;
    if (!lookup_engine(ci.engine_class, ci.engine_instance, &engine)) [[unlikely]] return fail(-err::kNoEnt);
    c.slots_[n].type = I915SlotType::Physical;
    c.slots_[n].engine = pack_engine(static_cast<uint16_t>(engine->engine_class), engine->instance);
  }
  uint64_t extensions = 0;
  if (!user_read(user, arg.value, &extensions)) [[unlikely]] return fail(-err::kFault);
  EngineSet set{c, count};
  const int32_t walked = walk_i915_extensions(user, extensions, [&](uint32_t name, uint64_t address, const u::I915UserExtension&) {
    return engine_extension(set, name, address, user);
  });
  if (walked != 0) [[unlikely]] return fail(walked);
  c.user_engines = true;
  return 0;
}

int32_t IntelMemI915File::set_proto_param(IntelMemI915Context& c, const u::I915GemContextParam& arg, const IntelMemCaller& caller,
                                          IIntelMemUserMemory& user, uint32_t* size_out) {
  switch (arg.param) {
    case u::kI915ContextParamNoErrorCapture:
      if (arg.size != 0) [[unlikely]] return -err::kInval;
      c.no_error_capture = arg.value != 0;
      return 0;
    case u::kI915ContextParamBannable:
      if (arg.size != 0) [[unlikely]] return -err::kInval;
      if (!caller.sys_admin && arg.value == 0) [[unlikely]] return -err::kPerm;
      if (arg.value == 0 && c.protected_content) [[unlikely]] return -err::kPerm;
      c.bannable = arg.value != 0;
      return 0;
    case u::kI915ContextParamLowLatency:
      if (!facts_.guc_submission) [[unlikely]] return -err::kInval;
      c.low_latency = true;
      return 0;
    case u::kI915ContextParamRecoverable:
      if (arg.size != 0) [[unlikely]] return -err::kInval;
      if (arg.value != 0 && c.protected_content) [[unlikely]] return -err::kPerm;
      c.recoverable = arg.value != 0;
      return 0;
    case u::kI915ContextParamPriority: {
      const int32_t ok = validate_priority(arg, caller);
      if (ok != 0) [[unlikely]] return ok;
      c.priority = static_cast<int32_t>(static_cast<int64_t>(arg.value));
      return 0;
    }
    case u::kI915ContextParamSseu: {
      if (arg.size < kSseuSize) [[unlikely]] return -err::kInval;
      if (facts_.device.gen() != 11) [[unlikely]] return -err::kNoDev;
      u::I915GemContextParamSseu in{};
      if (!user_read(user, arg.value, &in)) [[unlikely]] return -err::kFault;
      if (in.rsvd != 0) [[unlikely]] return -err::kInval;
      if ((in.flags & ~u::kI915ContextSseuFlagEngineIndex) != 0) [[unlikely]] return -err::kInval;
      I915Sseu* target = nullptr;
      bool* set_flag = nullptr;
      const int32_t where = sseu_target(c, in, false, &target, &set_flag);
      if (where != 0) [[unlikely]] return where;
      I915Sseu value;
      const int32_t ok = sseu_from_user(in, &value);
      if (ok != 0) [[unlikely]] return ok;
      *target = value;
      *set_flag = true;
      *size_out = kSseuSize;
      return 0;
    }
    case u::kI915ContextParamVm: {
      if (arg.size != 0) [[unlikely]] return -err::kInval;
      if (!full_ppgtt()) [[unlikely]] return -err::kNoDev;
      if ((arg.value >> 32) != 0) [[unlikely]] return -err::kNoEnt;
      SharedPointer<IntelMemI915Vm>* vm = vms_.find(static_cast<uint32_t>(arg.value));
      if (vm == nullptr) [[unlikely]] return -err::kNoEnt;
      c.vm = *vm;
      return 0;
    }
    case u::kI915ContextParamEngines:
      return set_engines(c, arg, user);
    case u::kI915ContextParamPersistence:
      if (arg.size != 0) [[unlikely]] return -err::kInval;
      return set_persistence(c, arg.value != 0);
    case u::kI915ContextParamProtectedContent:
      return set_protected(c, arg.value != 0);
    default:   // NO_ZEROMAP, BAN_PERIOD, RINGSIZE, CONTEXT_IMAGE (not on a proto-context), GTT_SIZE (read-only) and unknown
      return -err::kInval;
  }
}

int32_t IntelMemI915File::set_real_param(IntelMemI915Context& c, const u::I915GemContextParam& arg, const IntelMemCaller& caller,
                                         IIntelMemUserMemory& user, uint32_t* size_out) {
  switch (arg.param) {
    case u::kI915ContextParamNoErrorCapture:
    case u::kI915ContextParamBannable:
    case u::kI915ContextParamRecoverable:
    case u::kI915ContextParamPriority:
    case u::kI915ContextParamPersistence:
      return set_proto_param(c, arg, caller, user, size_out);   // the same rules on a real context
    case u::kI915ContextParamSseu: {
      if (arg.size < kSseuSize) [[unlikely]] return -err::kInval;
      if (facts_.device.gen() != 11) [[unlikely]] return -err::kNoDev;
      u::I915GemContextParamSseu in{};
      if (!user_read(user, arg.value, &in)) [[unlikely]] return -err::kFault;
      if (in.rsvd != 0) [[unlikely]] return -err::kInval;
      if ((in.flags & ~u::kI915ContextSseuFlagEngineIndex) != 0) [[unlikely]] return -err::kInval;
      I915Sseu* target = nullptr;
      bool* set_flag = nullptr;
      const int32_t where = sseu_target(c, in, true, &target, &set_flag);
      if (where != 0) [[unlikely]] return where;
      I915Sseu value;
      const int32_t ok = sseu_from_user(in, &value);
      if (ok != 0) [[unlikely]] return ok;
      *target = value;
      *set_flag = true;
      *size_out = kSseuSize;
      return 0;
    }
    default:
      // VM, ENGINES, PROTECTED_CONTENT and LOW_LATENCY are proto-only. CONTEXT_IMAGE is the hang-replay debugging interface, which
      // a kernel without CONFIG_DRM_I915_REPLAY_GPU_HANGS_API (as this one) refuses with EINVAL. The rest are retired or unknown.
      return -err::kInval;
  }
}

int32_t IntelMemI915File::context_setparam(u::I915GemContextParam* arg, const IntelMemCaller& caller, IIntelMemUserMemory& user) {
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemI915Context>* found = contexts_.find(arg->ctx_id);
  if (found == nullptr) [[unlikely]] return -err::kNoEnt;
  IntelMemI915Context& c = **found;
  uint32_t size = arg->size;
  const int32_t r = c.proto ? set_proto_param(c, *arg, caller, user, &size) : set_real_param(c, *arg, caller, user, &size);
  if (r == 0) arg->size = size;
  return r;
}

int32_t IntelMemI915File::context_getparam(u::I915GemContextParam* arg, IIntelMemUserMemory& user) {
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemI915Context> ctx;
  const int32_t found = lookup_locked(arg->ctx_id, &ctx);
  if (found != 0) [[unlikely]] return found;
  IntelMemI915Context& c = *ctx;
  switch (arg->param) {
    case u::kI915ContextParamGttSize:
      arg->size = 0;
      arg->value = c.vm ? c.vm->total() : ggtt_total_;
      return 0;
    case u::kI915ContextParamNoErrorCapture:
      arg->size = 0;
      arg->value = c.no_error_capture;
      return 0;
    case u::kI915ContextParamBannable:
      arg->size = 0;
      arg->value = c.bannable;
      return 0;
    case u::kI915ContextParamRecoverable:
      arg->size = 0;
      arg->value = c.recoverable;
      return 0;
    case u::kI915ContextParamPriority:
      arg->size = 0;
      arg->value = static_cast<uint64_t>(static_cast<int64_t>(c.priority));
      return 0;
    case u::kI915ContextParamSseu:
      return get_sseu(c, arg, user);
    case u::kI915ContextParamVm: {
      if (!c.vm) [[unlikely]] return -err::kNoDev;   // no full PPGTT
      const uint32_t id = lowest_free_vm_id_locked();
      if (id == 0 || !vms_.put(id, c.vm)) [[unlikely]] return -err::kNoMem;
      arg->value = id;
      arg->size = 0;
      return 0;
    }
    case u::kI915ContextParamPersistence:
      arg->size = 0;
      arg->value = c.persistent;
      return 0;
    case u::kI915ContextParamProtectedContent:
      arg->size = 0;
      arg->value = c.protected_content;
      return 0;
    default:   // ENGINES, LOW_LATENCY, CONTEXT_IMAGE, the retired parameters and unknown ones
      return -err::kInval;
  }
}

int32_t IntelMemI915File::reset_stats(u::I915ResetStats* arg, const IntelMemCaller& caller) {
  if (arg->flags != 0 || arg->pad != 0) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemI915Context> ctx;
  const int32_t found = lookup_locked(arg->ctx_id, &ctx);
  if (found != 0) [[unlikely]] return found;
  arg->reset_count = caller.sys_admin ? device_.reset_count() : 0;
  arg->batch_active = ctx->guilty;
  arg->batch_pending = ctx->victim;
  return 0;
}

}  // namespace hardware::intel_mem
