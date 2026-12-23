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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "ObjectContainer/Dictionary.hpp"

namespace hardware::intel_mem {

namespace u = uapi_i915;

namespace {

constexpr uint64_t kExecObjectSize = sizeof(u::I915GemExecObject2);   // 56
constexpr uint64_t kRelocationSize = sizeof(u::I915GemRelocationEntry);  // 32
constexpr uint64_t kOffsetField = 24;                                     // offsetof(drm_i915_gem_exec_object2, offset)
constexpr uint64_t kPresumedField = 16;                                   // offsetof(drm_i915_gem_relocation_entry, presumed_offset)
constexpr uint64_t kPageMask = ~uint64_t{4095};
constexpr uint32_t kIntMax = 0x7fffffff;
constexpr uint32_t kFenceKnown = u::kI915ExecFenceWait | u::kI915ExecFenceSignal;

static_assert(kOffsetField == offsetof(u::I915GemExecObject2, offset));
static_assert(kPresumedField == offsetof(u::I915GemRelocationEntry, presumed_offset));

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1u)) == 0; }

}  // namespace

bool i915_has_relocations(const IntelMemDevice& device) {
  return device.graphics_version < 1200 || device.platform == Platform::TigerLake;
}

I915ExecPlan::~I915ExecPlan() {
  release_bindings();
  if (out_fd >= 0 && files_ != nullptr) files_->unreserve_fd(out_fd);
}

void I915ExecPlan::release_bindings() {
  if (shadow_binding != nullptr) {
    shadow_space->unpin(*shadow_binding, false);
    shadow_binding = nullptr;
  }
  for (I915ExecObject& o : objects) {
    if (o.binding == nullptr) continue;
    space->unpin(*o.binding, o.fenced);
    o.binding = nullptr;
    o.fenced = false;
    o.placed = false;
  }
}

int32_t IntelMemI915Execbuffer::read_fence_array(I915ExecPlan& plan, IIntelMemUserMemory& user) {
  const uint64_t count = plan.args.num_cliprects;
  if (count == 0) return 0;
  if (plan.args.cliprects_ptr > ~uint64_t{0} - count * sizeof(u::I915GemExecFence)) [[unlikely]] return -err::kFault;
  // Grown as entries are read (a count beyond the user's mapping fails at its first unreadable entry).
  for (uint64_t i = 0; i < count; ++i) {
    u::I915GemExecFence in{};
    if (!user_read(user, plan.args.cliprects_ptr + i * sizeof(in), &in)) [[unlikely]] return -err::kFault;
    if ((in.flags & ~kFenceKnown) != 0) [[unlikely]] return -err::kInval;
    I915ExecFence f;
    const int32_t found = syncobjs_.lookup(in.handle, &f.syncobj);
    if (found != 0) [[unlikely]] return found;
    if (in.flags & u::kI915ExecFenceWait) {
      f.fence = f.syncobj->fence();
      if (!f.fence) [[unlikely]] return -err::kInval;   // nothing submitted to wait for
    }
    f.flags = in.flags;
    if (!plan.fences.push_back(static_cast<I915ExecFence&&>(f))) [[unlikely]] return -err::kNoMem;
  }
  return 0;
}

int32_t IntelMemI915Execbuffer::read_timeline_fences(I915ExecPlan& plan, uint64_t address, IIntelMemUserMemory& user) {
  u::I915GemExecbufferExtTimelineFences ext{};
  if (!user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
  const uint64_t count = ext.fence_count;
  if (count == 0) return 0;
  // The reference's limit: the kernel's fence records (32 bytes each, with those already collected) must be addressable.
  constexpr uint64_t kLimit = ~uint64_t{0} / 32;
  if (count > kLimit - plan.fences.count()) [[unlikely]] return -err::kInval;
  // Both arrays must lie in the address space as a whole (access_ok).
  if (ext.handles_ptr > ~uint64_t{0} - count * sizeof(u::I915GemExecFence) || ext.values_ptr > ~uint64_t{0} - count * sizeof(uint64_t))
      [[unlikely]] {
    return -err::kFault;
  }
  for (uint64_t i = 0; i < count; ++i) {
    u::I915GemExecFence in{};
    if (!user_read(user, ext.handles_ptr + i * sizeof(in), &in)) [[unlikely]] return -err::kFault;
    if ((in.flags & ~kFenceKnown) != 0) [[unlikely]] return -err::kInval;
    uint64_t point = 0;
    if (!user_read(user, ext.values_ptr + i * sizeof(point), &point)) [[unlikely]] return -err::kFault;
    I915ExecFence f;
    const int32_t found = syncobjs_.lookup(in.handle, &f.syncobj);
    if (found != 0) [[unlikely]] return found;
    const bool signal = (in.flags & u::kI915ExecFenceSignal) != 0;
    SharedPointer<IntelMemDmaFence> head = f.syncobj->fence();
    if (!head && in.flags != 0 && !signal) [[unlikely]] return -err::kInval;
    if (head) {
      SharedPointer<IntelMemDmaFence> at;
      if (IntelMemDmaFence::chain_find(head, point, &at)) {
        f.fence = util::move(at);
      } else {
        if (!signal) [[unlikely]] return -err::kInval;   // the point is not there and is only waited for
        f.fence = util::move(head);
      }
    }
    // A point that signalled and was collected: nothing to wait for.
    if (!f.fence && !signal) continue;
    if (point != 0 && signal) {
      if (in.flags & u::kI915ExecFenceWait) [[unlikely]] return -err::kInval;   // waiting for and signalling the same point
      f.chain = sync_.new_chain_node();
      if (!f.chain) [[unlikely]] return -err::kNoMem;
    }
    f.point = point;
    f.flags = in.flags;
    if (!plan.fences.push_back(static_cast<I915ExecFence&&>(f))) [[unlikely]] return -err::kNoMem;
  }
  return 0;
}

int32_t IntelMemI915Execbuffer::check_object(I915ExecPlan& plan, uint32_t index, bool full_ppgtt) {
  I915ExecObject& o = plan.objects[index];
  u::I915GemExecObject2& e = o.entry;
  const int32_t found = objects_.lookup(e.handle, &o.object);
  if (found != 0) [[unlikely]] return found;
  if (e.relocation_count != 0 && !i915_has_relocations(facts_.device)) [[unlikely]] return -err::kInval;
  uint64_t invalid = ~kI915ExecObjectKnownFlags;
  if (full_ppgtt) invalid |= u::kExecObjectNeedsGtt;   // no GGTT bindings for a context with its own address space
  if ((e.flags & invalid) != 0) [[unlikely]] return -err::kInval;
  if (o.object->read_only && e.relocation_count != 0) [[unlikely]] return -err::kFault;
  if (e.alignment != 0 && !power_of_two(e.alignment)) [[unlikely]] return -err::kInval;
  if ((e.flags & u::kExecObjectPinned) && e.offset != i915_canonical(e.offset & kPageMask)) [[unlikely]] return -err::kInval;
  if (e.flags & u::kExecObjectPadToSize) {
    if ((e.pad_to_size & 4095u) != 0) [[unlikely]] return -err::kInval;
  } else {
    e.pad_to_size = 0;   // once a reserved field: ignored without the flag
  }
  e.offset = i915_noncanonical(e.offset);
  o.flags = e.flags;
  // Fences exist for the GPU only before gen 4; there every batch needs one (17.1 object flag bit 0).
  const bool has_fence = facts_.device.gen() < 4;
  if (!has_fence) o.flags &= ~uint64_t{u::kExecObjectNeedsFence};

  const uint32_t batches = plan.engines.width;
  const uint32_t count = plan.args.buffer_count;
  const bool batch = (plan.args.flags & u::kI915ExecBatchFirst) ? index < batches : index >= count - batches;
  if (!batch) return 0;
  o.batch = true;
  if (has_fence) o.flags |= u::kExecObjectNeedsFence;
  if (o.flags & u::kExecObjectWrite) [[unlikely]] return -err::kInval;   // a batch that writes itself
  const uint64_t size = o.object->size;
  const uint64_t start = plan.args.batch_start_offset, len = plan.args.batch_len;
  if (start >= size || len > size - start) [[unlikely]] return -err::kInval;
  const uint64_t length = len != 0 ? len : size - start;
  if (length == 0 || length > 0xffffffffu) [[unlikely]] return -err::kInval;
  o.batch_len = static_cast<uint32_t>(length);
  return plan.batches.push_back(index) ? 0 : -err::kNoMem;
}

int32_t IntelMemI915Execbuffer::prepare(const u::I915GemExecbuffer2& args, const IntelMemCaller& caller, IIntelMemUserMemory& user,
                                        I915ExecPlan* plan) {
  plan->args = args;
  plan->files_ = &sync_.files();
  u::I915GemExecbuffer2& a = plan->args;

  // Step 1.
  if (a.buffer_count < 1 || a.buffer_count > kIntMax) [[unlikely]] return -err::kInval;
  if (a.flags & kI915ExecIllegalFlags) [[unlikely]] return -err::kInval;
  if (!(a.flags & (u::kI915ExecFenceArray | u::kI915ExecUseExtensions)) && (a.num_cliprects != 0 || a.cliprects_ptr != 0))
      [[unlikely]] {
    return -err::kInval;   // kernel clipping is gone
  }
  if (a.DR4 == 0xffffffffu) a.DR4 = 0;   // an old X driver's garbage
  if ((a.DR1 | a.DR4) != 0) [[unlikely]] return -err::kInval;
  if (((a.batch_start_offset | a.batch_len) & 7u) != 0) [[unlikely]] return -err::kInval;
  if (a.buffers_ptr > ~uint64_t{0} - uint64_t{a.buffer_count} * kExecObjectSize) [[unlikely]] return -err::kFault;
  // The array grows as it is read, so that a count far beyond the user's mapping fails at its first unreadable entry instead of
  // first asking for memory for all of it.
  for (uint32_t i = 0; i < a.buffer_count; ++i) {
    I915ExecObject o;
    if (!user_read(user, a.buffers_ptr + uint64_t{i} * kExecObjectSize, &o.entry)) [[unlikely]] return -err::kFault;
    if (!plan->objects.push_back(static_cast<I915ExecObject&&>(o))) [[unlikely]] return -err::kNoMem;
  }

  // Step 2.
  if (a.flags & u::kI915ExecSecure) {
    if (facts_.device.graphics_version >= 1100) [[unlikely]] return -err::kNoDev;
    if (!facts_.has_secure_batches) [[unlikely]] return -err::kPerm;
    if (!caller.drm_master || !caller.sys_admin) [[unlikely]] return -err::kPerm;
    plan->secure = true;
  }
  if (a.flags & u::kI915ExecUseExtensions) {
    if (a.flags & u::kI915ExecFenceArray) [[unlikely]] return -err::kInval;   // both use cliprects_ptr
    if (a.num_cliprects != 0) [[unlikely]] return -err::kInval;
    const int32_t walked = walk_i915_extensions(user, a.cliprects_ptr, [&](uint32_t name, uint64_t address, const u::I915UserExtension&) {
      if (name != u::kDrmI915GemExecbufferExtTimelineFences) [[unlikely]] return -err::kInval;
      return read_timeline_fences(*plan, address, user);
    });
    if (walked != 0) [[unlikely]] return walked;
  }
  if (a.flags & u::kI915ExecFenceArray) {
    const int32_t read = read_fence_array(*plan, user);
    if (read != 0) [[unlikely]] return read;
  }

  // Step 3.
  constexpr uint64_t kInFences = u::kI915ExecFenceIn | u::kI915ExecFenceSubmit;
  if (a.flags & kInFences) {
    if ((a.flags & kInFences) == kInFences) [[unlikely]] return -err::kInval;
    SharedPointer<IntelMemSyncFile> file;
    if (!sync_.files().sync_file(static_cast<int32_t>(static_cast<uint32_t>(a.rsvd2)), &file)) [[unlikely]] return -err::kInval;
    plan->in_fence = file->fence();
    if (!plan->in_fence) [[unlikely]] return -err::kInval;
    plan->in_fence_submit = (a.flags & u::kI915ExecFenceSubmit) != 0;
  }
  if (a.flags & u::kI915ExecFenceOut) {
    int32_t fd = -1;
    const int32_t reserved = sync_.files().reserve_fd(&fd);
    if (reserved != 0) [[unlikely]] return reserved;
    plan->out_fd = fd;
  }

  // Step 4.
  const int32_t looked = contexts_.lookup(static_cast<uint32_t>(a.rsvd1), &plan->context);
  if (looked != 0) [[unlikely]] return looked;
  const int32_t selected = contexts_.select_engines(*plan->context, a.flags, &plan->engines);
  if (selected != 0) [[unlikely]] return selected;
  if (plan->engines.type == I915SlotType::Parallel) {
    if (a.buffer_count < plan->engines.width) [[unlikely]] return -err::kInval;
    if (a.batch_start_offset != 0 || a.batch_len != 0) [[unlikely]] return -err::kInval;
  }
  if (device_.terminally_wedged()) [[unlikely]] return -err::kIo;

  // Step 5.
  const bool full_ppgtt = static_cast<bool>(plan->context->vm);
  if (!plan->batches.reserve(plan->engines.width)) [[unlikely]] return -err::kNoMem;
  for (uint32_t i = 0; i < a.buffer_count; ++i) {
    const int32_t checked = check_object(*plan, i, full_ppgtt);
    if (checked != 0) [[unlikely]] return checked;
  }
  // BATCH_FIRST lists the batches in order already; otherwise they are the last entries, also in order.
  if (a.flags & u::kI915ExecGen7SolReset) {
    // Emitted at the start of the request (IoctlSemantics 1.15 step 5): the render engine of gen 7 only.
    const uint32_t render = pack_engine(static_cast<uint16_t>(I915EngineClass::Render), 0);
    if (facts_.device.gen() != 7 || plan->engines.type != I915SlotType::Physical || plan->engines.engines[0] != render) [[unlikely]] {
      return -err::kInval;
    }
  }
  bool any_relocations = false;
  for (const I915ExecObject& o : plan->objects) any_relocations |= o.entry.relocation_count != 0;
  plan->relocations = any_relocations && !(a.flags & u::kI915ExecNoReloc);
  return 0;
}

int32_t IntelMemI915Execbuffer::place_one(I915ExecPlan& plan, I915ExecObject& o) {
  I915BindRequest r;
  r.pad_to_size = o.entry.pad_to_size;
  r.alignment = o.entry.alignment;
  const bool pinned = (o.flags & u::kExecObjectPinned) != 0;
  if (pinned) r.fixed = o.entry.offset;
  // Batches that carry relocations stay above 256 KiB: some drivers relocate with negative deltas.
  if (o.batch && o.entry.relocation_count != 0 && !pinned) r.bias = kI915BatchBias;
  r.zone_4g = (o.flags & u::kExecObjectSupports48bAddress) == 0;
  // NEEDS_FENCE survives check_object only on gen 2/3; a fence is reached through the aperture.
  r.fence = (o.flags & u::kExecObjectNeedsFence) != 0;
  r.global = (o.flags & u::kExecObjectNeedsGtt) != 0 || (o.batch && plan.secure) || o.global_bind;
  const int32_t pinned_result = plan.space->pin(*o.object, r, &o.binding, &o.address, &o.fenced);
  if (pinned_result != 0) [[unlikely]] return pinned_result;
  o.placed = true;
  o.moved = o.address != o.entry.offset;
  return 0;
}

int32_t IntelMemI915Execbuffer::place(I915ExecPlan& plan) {
  if (!plan.context) [[unlikely]] return -err::kInval;
  if (plan.space == nullptr) {
    const int32_t got = bindings_.space_for_context(*plan.context, &plan.space);
    if (got != 0) [[unlikely]] return got;
  }
  // Pass 0 in the user's order.
  int32_t result = 0;
  for (I915ExecObject& o : plan.objects) {
    result = place_one(plan, o);
    if (result != 0) break;
  }
  if (result != -err::kNoSpc) return result;

  // Out of room: start again with this call's own bindings out of the way, the hardest constraints first (the reference's order).
  plan.release_bindings();
  for (const I915ExecObject& o : plan.objects) {
    if (!(o.flags & u::kExecObjectPinned)) (void)plan.space->evict_idle(o.object.get());
  }
  auto rank = [](const I915ExecObject& o) -> uint32_t {
    if (o.flags & u::kExecObjectPinned) return 0;
    if (o.flags & u::kExecObjectNeedsFence) return 1;
    if (o.batch && o.entry.relocation_count != 0) return 2;
    return 3;
  };
  for (uint32_t k = 0; k < 4; ++k) {
    for (I915ExecObject& o : plan.objects) {
      if (rank(o) != k || o.binding != nullptr) continue;
      const int32_t placed = place_one(plan, o);
      if (placed != 0) [[unlikely]] return placed;
    }
  }
  return 0;
}

int32_t IntelMemI915Execbuffer::relocate(I915ExecPlan& plan, IIntelMemUserMemory& user) {
  bool moved = false;
  for (const I915ExecObject& o : plan.objects) {
    if (!o.placed) [[unlikely]] return -err::kInval;
    moved |= o.moved;
  }
  if (!plan.relocations && !moved) return 0;
  const bool wide = facts_.device.gen() >= 8;
  const uint64_t value_bytes = wide ? 8 : 4;
  const bool lut = (plan.args.flags & u::kI915ExecHandleLut) != 0;

  // Without LUT, targets are looked up by handle: index the handles once (the last entry of a handle listed twice wins).
  Dictionary<uint32_t, uint32_t> by_handle(allocator_);
  if (!lut) {
    if (!by_handle.reserve(plan.objects.count())) [[unlikely]] return -err::kNoMem;
    for (uint64_t i = 0; i < plan.objects.count(); ++i) {
      if (!by_handle.put(plan.objects[i].entry.handle, static_cast<uint32_t>(i))) [[unlikely]] return -err::kNoMem;
    }
  }

  for (I915ExecObject& o : plan.objects) {
    const uint64_t count = o.entry.relocation_count;
    if (count == 0) continue;
    const uint64_t base = o.entry.relocs_ptr;
    if (base > ~uint64_t{0} - count * kRelocationSize) [[unlikely]] return -err::kFault;
    for (uint64_t r = 0; r < count; ++r) {
      const uint64_t at = base + r * kRelocationSize;
      u::I915GemRelocationEntry reloc{};
      if (!user_read(user, at, &reloc)) [[unlikely]] return -err::kFault;
      I915ExecObject* target = nullptr;
      if (lut) {
        target = reloc.target_handle < plan.objects.count() ? &plan.objects[reloc.target_handle] : nullptr;
      } else if (const uint32_t* index = by_handle.find(reloc.target_handle)) {
        target = &plan.objects[*index];
      }
      if (target == nullptr) [[unlikely]] return -err::kNoEnt;
      if ((reloc.write_domain & (reloc.write_domain - 1u)) != 0) [[unlikely]] return -err::kInval;   // more than one write domain
      if (((reloc.write_domain | reloc.read_domains) & ~kI915GemGpuDomains) != 0) [[unlikely]] return -err::kInval;
      if (reloc.write_domain != 0) {
        target->flags |= u::kExecObjectWrite;
        // Sandy Bridge's PPGTT erratum: MI and PIPE_CONTROL writes go through the GGTT.
        if (reloc.write_domain == u::kI915GemDomainInstruction && facts_.device.gen() == 6 && !target->global_bind) {
          target->global_bind = true;
          if (target->binding != nullptr) {
            const int32_t global = plan.space->make_global(*target->binding);
            if (global != 0) [[unlikely]] return global;
          }
        }
      }
      const uint64_t target_address = target->address;
      if (i915_canonical(target_address) == reloc.presumed_offset) continue;   // already right
      if (o.object->size < value_bytes || reloc.offset > o.object->size - value_bytes) [[unlikely]] return -err::kInval;
      if ((reloc.offset & 3u) != 0) [[unlikely]] return -err::kInval;
      // Writing into the object: its own asynchronous flag no longer holds for this call.
      o.flags &= ~uint64_t{u::kExecObjectAsync};
      const uint64_t value = i915_canonical(target_address + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(reloc.delta))));
      uint8_t bytes[8];
      for (uint32_t b = 0; b < 8; ++b) bytes[b] = static_cast<uint8_t>(value >> (8 * b));
      const int32_t written = gem_.write_kernel(*o.object, reloc.offset, ConstByteView(bytes, value_bytes));
      if (written != 0) [[unlikely]] return written;
      // The user's copy learns the new address so that the next call can skip this entry. A failure here is ignored, as in the
      // reference: the array was readable a moment ago, and the value in the object is already written.
      (void)user_write(user, at + kPresumedField, i915_canonical(target_address));
    }
  }
  return 0;
}

namespace {

// The uAPI engine class as the platform tables name it.
constexpr EngineClass kEngineClassOf[kI915EngineClassCount] = {EngineClass::Render, EngineClass::Copy, EngineClass::Video,
                                                              EngineClass::VideoEnhance, EngineClass::Compute};

}  // namespace

int32_t IntelMemI915Execbuffer::parse(I915ExecPlan& plan) {
  if (plan.engines.engines.count() == 0 || plan.batches.count() == 0 || plan.space == nullptr) [[unlikely]] return -err::kInval;
  const uint32_t uabi_class = plan.engines.engines[0] & 0xffffu;
  if (uabi_class >= kI915EngineClassCount) [[unlikely]] return -err::kInval;
  const ParserEngine engine = parser_engine(facts_.device, kEngineClassOf[uabi_class]);
  if (engine == ParserEngine::None || !parser_runs(engine, plan.args.batch_len)) return 0;
  if (plan.engines.type == I915SlotType::Parallel) [[unlikely]] return -err::kInval;
  const bool gen7 = engine != ParserEngine::Gen9Blitter;
  // The gen 9 shadow is mapped read-only in the PPGTT so that the batch cannot rewrite it while it runs.
  if (!gen7 && !gem_.can_map_read_only()) [[unlikely]] return -err::kInval;

  const I915ExecObject& batch = plan.objects[plan.batches[0]];
  const uint64_t length = batch.batch_len;   // a multiple of 8 (step 1, or the rest of a page-sized object from an 8-aligned start)
  const uint64_t dwords = length / 4;
  const uint64_t shadow_dwords = dwords + (gen7 ? kParserTrampolineDwords : 0);

  // Where the shadow runs: privileged from the GGTT on gen 7, in the context's own address space on the gen 9 blitter.
  IntelMemI915AddressSpace* space = gen7 ? bindings_.ggtt() : plan.space;
  if (space == nullptr) [[unlikely]] return -err::kNoDev;
  const int32_t made = gem_.make_internal(shadow_dwords * 4, !gen7, &plan.shadow);
  if (made != 0) [[unlikely]] return made;
  I915BindRequest request;
  request.global = gen7;
  bool fenced = false;
  const int32_t bound = space->pin(*plan.shadow, request, &plan.shadow_binding, &plan.shadow_address, &fenced);
  if (bound != 0) [[unlikely]] return bound;
  plan.shadow_space = space;

  // The user's batch, as dwords (little-endian, as the GPU reads them).
  List<uint8_t> bytes(allocator_);
  List<uint32_t> in(allocator_), out(allocator_);
  if (!bytes.resize(shadow_dwords * 4) || !in.resize(dwords) || !out.resize(shadow_dwords)) [[unlikely]] return -err::kNoMem;
  const int32_t read = gem_.read_kernel(*batch.object, plan.args.batch_start_offset, bytes.view().first(length));
  if (read != 0) [[unlikely]] return read;
  for (uint64_t i = 0; i < dwords; ++i) {
    in[i] = uint32_t{bytes[4 * i]} | uint32_t{bytes[4 * i + 1]} << 8 | uint32_t{bytes[4 * i + 2]} << 16 | uint32_t{bytes[4 * i + 3]} << 24;
  }
  const uint64_t batch_address = batch.address + plan.args.batch_start_offset;
  const ParseResult result = parse_batch(facts_.device, engine, in.view(), batch_address, out.view(), plan.shadow_address);
  if (result.error() != 0) [[unlikely]] return -result.error();
  for (uint64_t i = 0; i < shadow_dwords; ++i) {
    for (uint32_t b = 0; b < 4; ++b) bytes[4 * i + b] = static_cast<uint8_t>(out[i] >> (8 * b));
  }
  const int32_t written = gem_.write_kernel(*plan.shadow, 0, bytes.view());
  if (written != 0) [[unlikely]] return written;
  plan.parsed = true;
  plan.privileged = result.verdict == ParseVerdict::Privileged;
  plan.trampoline = gen7 ? static_cast<uint32_t>(length) : 0;
  return 0;
}

// IoctlSemantics 1.15, ring throttling: with less than a page free in the ring, wait for the oldest request on it.
int32_t IntelMemI915Execbuffer::throttle(I915ExecPlan& plan, IIntelMemI915Submission& submission, bool nonblocking) {
  for (uint32_t b = 0; b < plan.engines.width; ++b) {
    SharedPointer<IntelMemDmaFence> previous;
    for (;;) {
      SharedPointer<IntelMemDmaFence> oldest;
      const uint32_t space = submission.ring_space(*plan.context, plan.engines, b, &oldest);
      if (space >= kI915PageSize || !oldest) break;
      // The scheduler handed back a request that has finished but kept no more room: nothing more to wait for.
      if (oldest.get() == previous.get() && oldest->signaled()) break;
      if (nonblocking) [[unlikely]] return -err::kAgain;   // EWOULDBLOCK
      const IIntelMemFenceWaiter::Result waited = bindings_.waiter().wait(*oldest, IIntelMemFenceWaiter::kForeverNs);
      if (waited == IIntelMemFenceWaiter::Result::Interrupted) [[unlikely]] return -err::kIntr;
      if (waited != IIntelMemFenceWaiter::Result::Signaled) [[unlikely]] return -err::kTime;
      previous = util::move(oldest);
    }
  }
  return 0;
}

// IoctlSemantics 1.15 step 5: what the ring runs for batch `batch` between the breadcrumbs.
int32_t IntelMemI915Execbuffer::build_payload(const I915ExecPlan& plan, uint32_t batch, uint32_t* dwords, uint32_t capacity,
                                              uint32_t* count) {
  IntelMemCommands cmd(facts_.device);
  IntelMemCommandWriter w(ArrayView<uint32_t>(dwords, capacity));
  bool ok = true;
  if (plan.args.flags & uapi_i915::kI915ExecGen7SolReset) {
    // The four SO_WRITE_OFFSET registers zeroed, then MI_NOOP.
    RegisterWrite writes[4];
    for (uint32_t n = 0; n < 4; ++n) writes[n] = RegisterWrite{kGen7SoWriteOffset0 + 4 * n, 0};
    ok &= cmd.load_register_imm(w, ArrayView<const RegisterWrite>(writes, 4)) == MemStatus::Ok;
    ok &= cmd.noop(w) == MemStatus::Ok;
  }
  const I915ExecObject& o = plan.objects[plan.batches[batch]];
  if (plan.parsed) {
    // The shadow first; on gen 7 privileged when the parser allowed everything (the shadow is then a secure batch from the GGTT), then
    // the trampoline after it, unprivileged.
    ok &= cmd.batch_buffer_start(w, plan.shadow_address, plan.privileged ? BatchMode::Privileged : BatchMode::User) == MemStatus::Ok;
    if (plan.trampoline != 0) {
      ok &= cmd.batch_buffer_start(w, plan.shadow_address + plan.trampoline, BatchMode::User) == MemStatus::Ok;
    }
  } else {
    const uint64_t start = o.address + plan.args.batch_start_offset;
    ok &= cmd.batch_buffer_start(w, start, plan.secure ? BatchMode::Privileged : BatchMode::User) == MemStatus::Ok;
  }
  if (!ok) [[unlikely]] return -err::kInval;   // (an address the generation cannot start a batch from)
  *count = static_cast<uint32_t>(w.count());
  return 0;
}

int32_t IntelMemI915Execbuffer::submit(I915ExecPlan& plan, IIntelMemI915Submission& submission, bool nonblocking, uint64_t* rsvd2) {
  if (!plan.context || plan.batches.count() != plan.engines.width) [[unlikely]] return -err::kInval;
  for (const I915ExecObject& o : plan.objects) {
    if (o.binding == nullptr) [[unlikely]] return -err::kInval;   // place() first
  }
  const int32_t throttled = throttle(plan, submission, nonblocking);
  if (throttled != 0) [[unlikely]] return throttled;

  I915ContextSnapshot snap;
  contexts_.snapshot(*plan.context, &snap);
  SharedPointer<I915RequestResources> resources = SharedPointer<I915RequestResources>::make(allocator_, allocator_);
  if (!resources) [[unlikely]] return -err::kNoMem;
  resources->context = plan.context;
  resources->shadow = plan.shadow;
  if (!resources->objects.reserve(plan.objects.count())) [[unlikely]] return -err::kNoMem;
  for (const I915ExecObject& o : plan.objects) (void)resources->objects.push_back(o.object);

  // Step 2: one request per batch.
  const uint32_t width = plan.engines.width;
  List<I915RequestSlot> slots(allocator_);
  if (!slots.reserve(width)) [[unlikely]] return -err::kNoMem;
  int32_t result = 0;
  for (uint32_t b = 0; b < width && result == 0; ++b) {
    I915RequestSlot slot;
    result = submission.create_request(*plan.context, plan.engines, b, snap.params, &slot);
    if (result == 0) (void)slots.push_back(util::move(slot));
  }
  // The call's fence: the request's, or for a parallel context one that signals when all of them have.
  SharedPointer<IntelMemDmaFence> done;
  if (result == 0) {
    if (width == 1) {
      done = slots[0].fence;
    } else {
      done = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, IntelMemDmaFence::ArrayTag{});
      if (!done) result = -err::kNoMem;
      for (uint32_t b = 0; b < width && result == 0; ++b) {
        if (!done->add_member(slots[b].fence)) [[unlikely]] result = -err::kNoMem;
      }
    }
  }
  // Step 3: the input fences, on the last request (for a parallel context, every request waits for them: they start together).
  auto await_all = [&](const SharedPointer<IntelMemDmaFence>& fence, bool submit_only) -> int32_t {
    for (I915RequestSlot& slot : slots) {
      const int32_t awaited = submission.await(slot, fence, submit_only);
      if (awaited != 0) [[unlikely]] return awaited;
    }
    return 0;
  };
  if (result == 0 && snap.timeline) result = await_all(snap.timeline, false);
  if (result == 0 && plan.in_fence) result = await_all(plan.in_fence, plan.in_fence_submit);
  for (const I915ExecFence& f : plan.fences) {
    if (result != 0) break;
    if ((f.flags & uapi_i915::kI915ExecFenceWait) && f.fence) result = await_all(f.fence, false);
  }
  // Step 4: implicit synchronisation. Dirty CPU cache lines are written back (which cancels the object's async flag for this call);
  // unless the object is async, the requests wait for its earlier writers, and for a write also for its earlier readers.
  for (I915ExecObject& o : plan.objects) {
    if (result != 0) break;
    if (gem_.prepare_for_gpu(*o.object)) o.flags &= ~uint64_t{uapi_i915::kExecObjectAsync};
    if (!gem_.reserve_fences(*o.object, 1)) [[unlikely]] {
      result = -err::kNoMem;
      break;
    }
    if (o.flags & uapi_i915::kExecObjectAsync) continue;
    List<SharedPointer<IntelMemDmaFence>> pending(allocator_);
    const bool write = (o.flags & uapi_i915::kExecObjectWrite) != 0;
    if (!gem_.pending_fences(*o.object, write, &pending)) [[unlikely]] {
      result = -err::kNoMem;
      break;
    }
    for (const SharedPointer<IntelMemDmaFence>& fence : pending) {
      result = await_all(fence, false);
      if (result != 0) [[unlikely]] break;
    }
  }
  // Step 5: the commands.
  for (uint32_t b = 0; b < slots.count() && result == 0; ++b) {
    uint32_t payload[32];
    uint32_t count = 0;
    result = build_payload(plan, b, payload, 32, &count);
    if (result == 0) result = submission.emit(slots[b], ArrayView<const uint32_t>(payload, count));
  }
  if (result == 0) {
    // The objects are the requests' now (reserved above: cannot fail), and so are their bindings.
    for (I915ExecObject& o : plan.objects) {
      (void)gem_.move_to_active(*o.object, done, (o.flags & uapi_i915::kExecObjectWrite) != 0);
      plan.space->mark_active(*o.binding, done);
    }
    if (plan.shadow_binding != nullptr) plan.shadow_space->mark_active(*plan.shadow_binding, done);
    submission.chipset_flush();
  }

  // Step 6: every request made is queued, skipped when the call failed or the context was closed meanwhile.
  I915ContextSnapshot now;
  contexts_.snapshot(*plan.context, &now);
  if (result == 0 && now.closed) result = -err::kNoEnt;
  for (I915RequestSlot& slot : slots) submission.queue(slot, result != 0, resources);
  if (slots.count() == 0) return result;
  if (!done) done = slots[slots.count() - 1].fence;
  contexts_.set_timeline(*plan.context, done);

  // Steps 7 and 8: the signals are made whatever happened to the requests; the output sync file is installed only on success.
  if (result != 0 && plan.out_fd >= 0) {
    sync_.files().unreserve_fd(plan.out_fd);
    plan.out_fd = -1;
  }
  const int32_t finished = finish(plan, done, rsvd2);
  return result != 0 ? result : finished;
}

int32_t IntelMemI915Execbuffer::execute(uapi_i915::I915GemExecbuffer2* args, const IntelMemCaller& caller, IIntelMemUserMemory& user,
                                        IIntelMemI915Submission& submission, bool nonblocking) {
  I915ExecPlan plan(allocator_);
  int32_t result = prepare(*args, caller, user, &plan);
  if (result == 0) result = place(plan);
  if (result == 0) result = relocate(plan, user);
  if (result == 0) result = parse(plan);
  uint64_t rsvd2 = args->rsvd2;
  if (result == 0) result = submit(plan, submission, nonblocking, &rsvd2);
  args->rsvd2 = rsvd2;
  write_back_offsets(plan, user);
  return result;
}

void IntelMemI915Execbuffer::write_back_offsets(const I915ExecPlan& plan, IIntelMemUserMemory& user) {
  for (uint64_t i = 0; i < plan.objects.count(); ++i) {
    const I915ExecObject& o = plan.objects[i];
    if (!o.placed || !o.moved) continue;
    (void)user_write(user, plan.args.buffers_ptr + i * kExecObjectSize + kOffsetField, i915_canonical(o.address));
  }
}

int32_t IntelMemI915Execbuffer::finish(I915ExecPlan& plan, const SharedPointer<IntelMemDmaFence>& done, uint64_t* rsvd2) {
  if (!done) [[unlikely]] return -err::kInval;
  for (I915ExecFence& f : plan.fences) {
    if (!(f.flags & u::kI915ExecFenceSignal)) continue;
    if (f.chain) {
      sync_.add_point(*f.syncobj, util::move(f.chain), done, f.point);
    } else {
      sync_.replace_fence(*f.syncobj, done);
    }
  }
  if (plan.out_fd < 0) return 0;
  SharedPointer<IntelMemSyncFile> file = SharedPointer<IntelMemSyncFile>::make(allocator_, done);
  if (!file) [[unlikely]] return -err::kNoMem;   // ~I915ExecPlan gives the number back
  const int32_t fd = plan.out_fd;
  sync_.files().install_sync_file(fd, util::move(file));
  plan.out_fd = -1;
  *rsvd2 = (*rsvd2 & 0xffffffffull) | (static_cast<uint64_t>(static_cast<uint32_t>(fd)) << 32);
  return 0;
}

}  // namespace hardware::intel_mem
