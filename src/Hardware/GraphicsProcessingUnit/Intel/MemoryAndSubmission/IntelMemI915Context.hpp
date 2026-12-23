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

// The i915 contexts and address spaces of one open DRM file (docs/Hardware/Intel/MemoryAndSubmission.md 17.1, IoctlSemantics 1.12):
// GEM_VM_CREATE / DESTROY, GEM_CONTEXT_CREATE(_EXT) with its SETPARAM extension chain, GEM_CONTEXT_DESTROY, GEM_CONTEXT_GETPARAM /
// SETPARAM with every parameter, the engine map and its load-balance, bond and parallel-submit extensions, SSEU, and GET_RESET_STATS.
//
// Model:
//  - Address spaces (VMs) are reference counted: the file's VM table, every context using one, and every id GETPARAM(VM) hands out hold
//    a reference; the backend's address space is released with the last one. VM ids start at 1 and the lowest free id is reused.
//  - Context 0 is the file's default context, made by open(). New contexts take the lowest free id from 1 (proto and real contexts share
//    the id space). Up to gen 12 a new context is a proto-context that only collects parameters; the first lookup (execbuffer,
//    GETPARAM, GET_RESET_STATS) turns it into the real context, which is when its private address space is created (full PPGTT and no VM
//    given) and its engine map checked as a whole (a virtual engine needs distinct siblings of one class). Above gen 12 contexts are real
//    at once. VM, ENGINES, PROTECTED_CONTENT and LOW_LATENCY can be set only on a proto-context.
//  - What a context's parameters do on the hardware (priority and preemption, the engine map's virtual and parallel engines, the SSEU
//    slice configuration written into the render context image, error capture, banning after hangs) is applied by the execbuffer and
//    reset paths that read them from here (I4 in the status file).
//
// Threading: one mutex per file guards the tables and every context's parameters; user memory is read and written with it held (it is a
// sleeping lock, as the reference's proto-context lock is). The VM backend is called with it held and must not call back into the file.
// Contexts handed out by lookup() stay valid while the caller holds the SharedPointer; their parameters change only under the file's
// mutex, so a reader outside this class takes it as well (the execbuffer path will be a member of this class).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_mem {

// The family unit's address spaces (an IntelMemPpgtt per VM on full-PPGTT parts).
class IIntelMemI915VmBackend {
 public:
  // A new full-PPGTT address space: 0 with an opaque token and its size in bytes, or a negated errno (ENOMEM).
  [[nodiscard]] virtual int32_t create_vm(uint64_t* token, uint64_t* total) = 0;
  // The last reference to the address space went away.
  virtual void destroy_vm(uint64_t token) = 0;

 protected:
  ~IIntelMemI915VmBackend() = default;
};

// What the whole device shares between files: set by the reset path (15.3).
class IntelMemI915DeviceState {
 public:
  void set_terminally_wedged(bool wedged) { __atomic_store_n(&wedged_, wedged, __ATOMIC_RELEASE); }
  bool terminally_wedged() const { return __atomic_load_n(&wedged_, __ATOMIC_ACQUIRE); }
  void count_reset() { __atomic_fetch_add(&resets_, 1u, __ATOMIC_RELAXED); }
  uint32_t reset_count() const { return __atomic_load_n(&resets_, __ATOMIC_RELAXED); }
  // Execbuffer's legacy I915_EXEC_BSD without a sub-selector: each file is given one of the video engines the first time it asks,
  // handed out in turn (the reference picks one at random).
  uint32_t next_bsd_choice() { return __atomic_fetch_add(&bsd_turn_, 1u, __ATOMIC_RELAXED); }

 private:
  bool wedged_ = false;
  uint32_t resets_ = 0;
  uint32_t bsd_turn_ = 0;
};

// What another part keeps per address space (the execbuffer's bindings: IntelMemI915AddressSpace). Destroyed with the VM, before the
// backend's address space goes.
// (UniquePointer runs the concrete destructor.)
class IIntelMemI915VmAttachment {
 protected:
  ~IIntelMemI915VmAttachment() = default;
};

class IntelMemI915Vm {
 public:
  IntelMemI915Vm(IIntelMemI915VmBackend& backend, uint64_t token, uint64_t total) : backend_(backend), token_(token), total_(total) {}
  ~IntelMemI915Vm() {
    attachment.reset();
    backend_.destroy_vm(token_);
  }
  IntelMemI915Vm(const IntelMemI915Vm&) = delete;
  IntelMemI915Vm& operator=(const IntelMemI915Vm&) = delete;
  uint64_t token() const { return token_; }
  uint64_t total() const { return total_; }

  // Set once, by IntelMemI915Bindings::space_for under its mutex (the only writer and reader).
  UniquePointer<IIntelMemI915VmAttachment> attachment;

 private:
  IIntelMemI915VmBackend& backend_;
  uint64_t token_;
  uint64_t total_;
};

// The slice configuration of a render engine (gen 11 SSEU).
struct I915Sseu {
  uint8_t slice_mask = 0;
  uint8_t subslice_mask = 0;
  uint8_t min_eus_per_subslice = 0;
  uint8_t max_eus_per_subslice = 0;
  bool operator==(const I915Sseu&) const = default;
};

enum class I915SlotType : uint8_t { Invalid, Physical, Balanced, Parallel };

// One entry of a context's engine map. Physical: `engine` (class in bits 15:0, instance in 31:16, as the uAPI packs it). Balanced:
// `num_siblings` engines from `first_sibling` in the context's sibling list. Parallel: `width` x `num_siblings` engines likewise.
struct I915EngineSlot {
  I915SlotType type = I915SlotType::Invalid;
  uint16_t num_siblings = 0;
  uint16_t width = 0;
  uint32_t engine = 0;
  uint32_t first_sibling = 0;
  I915Sseu sseu;
  bool sseu_set = false;
};

inline constexpr uint32_t pack_engine(uint16_t engine_class, uint16_t instance) { return engine_class | (uint32_t{instance} << 16); }

class IntelMemI915File;

// The engine an execbuffer runs on (17.1 step 4), copied out of the context under the file's mutex. Physical: one engine. Balanced: a
// virtual engine over `engines` (any one of them runs the batch). Parallel: `width` batches, batch b on one of the engines
// engines[b x siblings .. b x siblings + siblings - 1]. Engines are packed as pack_engine() does.
struct I915ExecEngines {
  explicit I915ExecEngines(allocators::IAllocator& allocator) : engines(allocator) {}
  I915SlotType type = I915SlotType::Physical;
  uint16_t width = 1;
  uint16_t siblings = 1;
  List<uint32_t> engines;
  I915Sseu sseu;               // the slot's (or the legacy render) SSEU, with sseu_set
  bool sseu_set = false;
};

class IntelMemDmaFence;

// What a request takes from its context at execution (IoctlSemantics 1.12's parameters), copied under the file's mutex. The engine map
// and SSEU arrive through I915ExecEngines (select_engines).
struct I915RequestParams {
  int32_t priority = 0;          // the scheduler's priority (I915_CONTEXT_PARAM_PRIORITY)
  bool bannable = true;          // hangs count against it (BANNABLE)
  bool recoverable = true;       // after a reset its work continues (RECOVERABLE); false: the context is banned at its first hang
  bool persistent = true;        // work keeps running after the context is closed (PERSISTENCE)
  bool no_error_capture = false;
  bool protected_content = false;
  bool low_latency = false;
};

// The execbuffer's view of a context when it submits: its parameters, whether it was closed meanwhile, and the last request of a
// single-timeline context (its "sync object": the next request waits for it).
struct I915ContextSnapshot {
  I915RequestParams params;
  bool closed = false;
  bool single_timeline = false;
  SharedPointer<IntelMemDmaFence> timeline;
};

class IntelMemI915Context {
 public:
  explicit IntelMemI915Context(allocators::IAllocator& allocator) : slots_(allocator), siblings_(allocator) {}

  // Parameters (read under the file's mutex by IntelMemI915File; the execbuffer path reads them through the file's accessors).
  bool proto = true;
  bool bannable = true;
  bool recoverable = true;
  bool persistent = true;
  bool no_error_capture = false;
  bool protected_content = false;
  bool low_latency = false;
  bool single_timeline = false;
  bool user_engines = false;     // ENGINES was set: slots_ is the map
  bool closed = false;           // destroyed while someone still held it
  int32_t priority = 0;
  SharedPointer<IntelMemI915Vm> vm;   // null: the GGTT (no full PPGTT)
  I915Sseu legacy_render_sseu;        // SSEU of the render engine without an engine map
  bool legacy_sseu_set = false;
  List<I915EngineSlot> slots_;
  List<uint32_t> siblings_;
  SharedPointer<IntelMemDmaFence> timeline_fence;   // single_timeline: the last request submitted on it
  uint32_t guilty = 0;          // hangs this context caused (GET_RESET_STATS batch_active)
  uint32_t victim = 0;          // resets it was caught in without causing them (batch_pending)
};

class IntelMemI915File {
 public:
  // `ggtt_total` is the GGTT's size (GTT_SIZE of contexts without a full PPGTT).
  IntelMemI915File(const I915DeviceFacts& facts, IntelMemI915DeviceState& device, IIntelMemI915VmBackend& backend,
                   allocators::IAllocator& allocator, uint64_t ggtt_total);
  ~IntelMemI915File();
  IntelMemI915File(const IntelMemI915File&) = delete;
  IntelMemI915File& operator=(const IntelMemI915File&) = delete;

  // Makes the default context (id 0). 0 or a negated errno (ENOMEM, the backend's error).
  [[nodiscard]] int32_t open();

  [[nodiscard]] int32_t vm_create(uapi_i915::I915GemVmControl* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t vm_destroy(const uapi_i915::I915GemVmControl& arg);
  // GEM_CONTEXT_CREATE and _EXT (the short form arrives with flags and extensions 0).
  [[nodiscard]] int32_t context_create(uapi_i915::I915GemContextCreateExt* arg, const IntelMemCaller& caller, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t context_destroy(const uapi_i915::I915GemContextDestroy& arg);
  [[nodiscard]] int32_t context_getparam(uapi_i915::I915GemContextParam* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t context_setparam(uapi_i915::I915GemContextParam* arg, const IntelMemCaller& caller, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t reset_stats(uapi_i915::I915ResetStats* arg, const IntelMemCaller& caller);

  // The context with `id`, turned from proto-context into a real one if needed: 0, ENOENT, or the error of that step.
  [[nodiscard]] int32_t lookup(uint32_t id, SharedPointer<IntelMemI915Context>* out);
  // Execbuffer's engine selection (17.1 step 4) from the flags' bits 5:0 (and 14:13): with an engine map the slot at that index
  // (EINVAL outside the map or for an empty slot); otherwise the legacy selectors 0 and 1 render, 2 video (sub-selector 0: this file's
  // video engine, 1 the first, 2 the second; ignored with only one video engine; 3, or any with another selector, EINVAL), 3 copy,
  // 4 video enhance; EINVAL for another value or an engine the device does not have. ENOMEM.
  [[nodiscard]] int32_t select_engines(IntelMemI915Context& context, uint64_t exec_flags, I915ExecEngines* out);

  // The submission path (17.1 step 9): the context as it is now, and the new last request of a single-timeline context.
  void snapshot(IntelMemI915Context& context, I915ContextSnapshot* out);
  void set_timeline(IntelMemI915Context& context, const SharedPointer<IntelMemDmaFence>& fence);
  // The reset path: hangs the client caused ban it from creating contexts (EIO); per-context counts for GET_RESET_STATS.
  void set_banned(bool banned);
  void note_guilty(IntelMemI915Context& context);
  void note_victim(IntelMemI915Context& context);

  uint32_t vm_count();
  uint32_t context_count();

 private:
  struct EngineSet;
  int32_t lookup_locked(uint32_t id, SharedPointer<IntelMemI915Context>* out);
  int32_t finalize_locked(IntelMemI915Context& context);
  int32_t new_vm_locked(SharedPointer<IntelMemI915Vm>* out);
  int32_t make_default_locked(IntelMemI915Context& context, bool proto);
  int32_t set_proto_param(IntelMemI915Context& c, const uapi_i915::I915GemContextParam& arg, const IntelMemCaller& caller,
                          IIntelMemUserMemory& user, uint32_t* size_out);
  int32_t set_real_param(IntelMemI915Context& c, const uapi_i915::I915GemContextParam& arg, const IntelMemCaller& caller,
                         IIntelMemUserMemory& user, uint32_t* size_out);
  int32_t set_persistence(IntelMemI915Context& c, bool persist);
  int32_t set_protected(IntelMemI915Context& c, bool on);
  int32_t validate_priority(const uapi_i915::I915GemContextParam& arg, const IntelMemCaller& caller);
  int32_t set_engines(IntelMemI915Context& c, const uapi_i915::I915GemContextParam& arg, IIntelMemUserMemory& user);
  int32_t engine_extension(EngineSet& set, uint32_t name, uint64_t address, IIntelMemUserMemory& user);
  int32_t sseu_from_user(const uapi_i915::I915GemContextParamSseu& in, I915Sseu* out);
  int32_t sseu_target(IntelMemI915Context& c, const uapi_i915::I915GemContextParamSseu& in, bool real, I915Sseu** target,
                      bool** set_flag);
  int32_t get_sseu(IntelMemI915Context& c, uapi_i915::I915GemContextParam* arg, IIntelMemUserMemory& user);
  I915Sseu default_sseu() const;
  bool lookup_engine(uint16_t engine_class, uint16_t instance, const I915EngineFacts** out) const;
  uint32_t lowest_free_context_id_locked() const;
  uint32_t lowest_free_vm_id_locked() const;
  bool full_ppgtt() const { return i915_ppgtt_level(facts_.device) == 2; }
  bool execlists() const { return submission_mode(facts_.device) != Submission::RingBuffer; }

  const I915DeviceFacts& facts_;
  IntelMemI915DeviceState& device_;
  IIntelMemI915VmBackend& backend_;
  allocators::IAllocator& allocator_;
  uint64_t ggtt_total_;
  kernel::Mutex mutex_;
  Dictionary<uint32_t, SharedPointer<IntelMemI915Vm>> vms_;
  Dictionary<uint32_t, SharedPointer<IntelMemI915Context>> contexts_;
  bool banned_ = false;
  int32_t bsd_engine_ = -1;   // the video engine instance legacy BSD submissions of this file use (-1: not chosen yet)
};

}  // namespace hardware::intel_mem
