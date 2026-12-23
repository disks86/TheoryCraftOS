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

// i915 GEM_EXECBUFFER2 (docs/Hardware/Intel/MemoryAndSubmission.md 17.1, IoctlSemantics 1.15): the parts that do not depend on where
// objects are placed or how requests reach the engines.
//
//  - prepare(): steps 1 to 5 of 17.1 in the reference's order, with their error codes: the argument checks, the exec-object array, the
//    secure bit, the timeline-fence extension and the fence array, the input sync file and the output sync-file descriptor, the
//    context and its engine, and every object (handle, flags, alignment, soft-pin offset, pad-to-size, the batch range). The result is
//    an I915ExecPlan holding references to everything the call uses.
//  - place(): step 6, every object bound in the context's address space (IntelMemI915AddressSpace) and pinned there for the call.
//  - relocate(): step 7 once placement (step 6) has given every object its address.
//  - parse(): step 8, the command parser on the engines that have one: the batch copied into a kernel-owned shadow object, bound where
//    it runs (gen 7: the GGTT, privileged; gen 9 blitter: the context's VM, read-only), checked, and the checked copy written.
//  - submit(): step 9 and IoctlSemantics 1.15 steps 2 to 8: the ring throttle, one request per batch on the family unit's scheduler
//    (IIntelMemI915Submission) with the context's parameters, the input fences, implicit synchronisation, the commands of the batch
//    (gen 7 SOL reset, the batch or the parser's shadow and its trampoline), the requests queued (skipped for a closed context), the
//    bindings and objects marked active, and finish().
//  - write_back_offsets(): the end of step 9 (and of a failed call): the changed addresses copied back into the user's array.
//  - finish(): IoctlSemantics 1.15 steps 7 and 8: the fence array, timeline points and output sync file signalled by the call's fence.
//
// The whole ioctl is execute(): prepare, place, relocate, parse, submit, write_back_offsets.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_mem {

// Bits of exec-object flags that are not uAPI (kept in I915ExecObject::flags only).
inline constexpr uint64_t kI915ExecObjectKnownFlags = 0xff;
// execbuffer2 flags no current kernel accepts: everything above USE_EXTENSIONS, the constants addressing mode and the resource streamer.
inline constexpr uint64_t kI915ExecIllegalFlags = ~((uint64_t{uapi_i915::kI915ExecUseExtensions} << 1) - 1u) |
                                                 uapi_i915::kI915ExecConstantsMask | uapi_i915::kI915ExecResourceStreamer;
// The relocation domains a GPU write or read may name (I915_GEM_GPU_DOMAINS).
inline constexpr uint32_t kI915GemGpuDomains = 0x3e;

// The 48-bit GPU virtual address in canonical form (bits 63:48 copies of bit 47), and back.
constexpr uint64_t i915_canonical(uint64_t address) { return static_cast<uint64_t>(static_cast<int64_t>(address << 16) >> 16); }
constexpr uint64_t i915_noncanonical(uint64_t address) { return address & ((uint64_t{1} << 48) - 1u); }

// Whether the device takes relocations (17.1: gen 2 to gen 11 and Tiger Lake).
bool i915_has_relocations(const IntelMemDevice& device);

struct I915ExecObject {
  SharedPointer<IntelMemI915Object> object;
  uapi_i915::I915GemExecObject2 entry{};   // as read; pad_to_size 0 without the flag, offset in non-canonical form
  uint64_t flags = 0;                      // the entry's flags as this call uses them (relocations add WRITE, clear ASYNC)
  bool batch = false;
  uint32_t batch_len = 0;     // a batch: the user's length, or the rest of the object from batch_start_offset
  bool global_bind = false;   // Sandy Bridge: a relocation with the instruction write domain targets it, so it needs a GGTT binding too
  // Set by placement (step 6): the object's address in the context's address space (non-canonical), and whether it differs from the
  // entry's offset (then relocations run and the new address is written back).
  uint64_t address = 0;
  bool placed = false;
  bool moved = false;
  I915Binding* binding = nullptr;   // pinned by place() until the plan goes (or release_bindings())
  bool fenced = false;              // the pin holds a fence register too
};

struct I915ExecFence {
  SharedPointer<IntelMemSyncObj> syncobj;
  SharedPointer<IntelMemDmaFence> fence;   // the fence to wait for (WAIT), or the point's current fence (null: none or collected)
  SharedPointer<IntelMemDmaFence> chain;   // SIGNAL of a timeline point: the node made in advance so that signalling cannot fail
  uint64_t point = 0;
  uint32_t flags = 0;                      // I915_EXEC_FENCE_WAIT / _SIGNAL
};

class IntelMemI915Execbuffer;

// What a queued request keeps alive until it retires: its context (and so its address space), every object of the call and the parser's
// shadow. The family unit's scheduler holds it and drops it at retirement.
class I915RequestResources {
 public:
  explicit I915RequestResources(allocators::IAllocator& allocator) : objects(allocator) {}
  SharedPointer<IntelMemI915Context> context;
  List<SharedPointer<IntelMemI915Object>> objects;
  SharedPointer<IntelMemI915Object> shadow;
};

// A request the scheduler is building (its token is the scheduler's).
struct I915RequestSlot {
  uint64_t token = 0;
  SharedPointer<IntelMemDmaFence> fence;   // the request's fence (Kind::Request on its engine's timeline)
};

// The family unit's scheduler: the contexts' rings, sequence numbers, breadcrumbs and the engines (ring buffer, execlists or GuC).
class IIntelMemI915Submission {
 public:
  // Retires what has completed on the ring the context uses for batch `batch` of `engines`, then gives that ring's free bytes and the
  // oldest request still on it (null: none).
  virtual uint32_t ring_space(IntelMemI915Context& context, const I915ExecEngines& engines, uint32_t batch,
                              SharedPointer<IntelMemDmaFence>* oldest) = 0;
  // A new request for batch `batch`: engines.engines[batch x siblings ...] (one engine, or a virtual engine's siblings), with the
  // context's parameters and the engines' SSEU; the start breadcrumb is emitted. 0 with `slot` filled, or ENOMEM, EIO (wedged), EINTR.
  [[nodiscard]] virtual int32_t create_request(IntelMemI915Context& context, const I915ExecEngines& engines, uint32_t batch,
                                               const I915RequestParams& params, I915RequestSlot* slot) = 0;
  // The request runs only after `fence` signals (`submit_only`: once the work behind it has started). 0 or ENOMEM.
  [[nodiscard]] virtual int32_t await(I915RequestSlot& slot, const SharedPointer<IntelMemDmaFence>& fence, bool submit_only) = 0;
  // The request's commands, after the start breadcrumb. 0 or ENOMEM.
  [[nodiscard]] virtual int32_t emit(I915RequestSlot& slot, ArrayView<const uint32_t> dwords) = 0;
  // The end breadcrumb, then the scheduler. `skip`: the request is not run and its fence signals failed (its context was closed, or
  // the call failed after the request was made). `resources` is kept until the request retires.
  virtual void queue(I915RequestSlot& slot, bool skip, SharedPointer<I915RequestResources> resources) = 0;
  // The chipset's write buffer written out (6.6) before the requests are queued.
  virtual void chipset_flush() = 0;

 protected:
  ~IIntelMemI915Submission() = default;
};

// Everything one call resolved. Gives back an output descriptor it reserved unless finish() installed it.
class I915ExecPlan {
 public:
  explicit I915ExecPlan(allocators::IAllocator& allocator)
      : objects(allocator), batches(allocator), fences(allocator), engines(allocator) {}
  ~I915ExecPlan();
  I915ExecPlan(const I915ExecPlan&) = delete;
  I915ExecPlan& operator=(const I915ExecPlan&) = delete;

  uapi_i915::I915GemExecbuffer2 args{};   // with DR4's 0xffffffff turned into 0
  List<I915ExecObject> objects;           // in the user's order
  List<uint32_t> batches;                 // indices into objects, in batch order (one per engine of a parallel context)
  List<I915ExecFence> fences;             // the fence array, or the timeline-fence extension(s), in order
  SharedPointer<IntelMemDmaFence> in_fence;   // bit 16 or bit 20
  bool in_fence_submit = false;               // bit 20: wait only until the fence's work starts
  int32_t out_fd = -1;                        // bit 17: reserved here, installed by finish()
  SharedPointer<IntelMemI915Context> context;
  I915ExecEngines engines;
  bool secure = false;
  bool relocations = false;   // some object has relocations and NO_RELOC was not given (or an object moved: see relocate())
  IntelMemI915AddressSpace* space = nullptr;   // where place() bound the objects (kept alive by `context`)
  // Step 8. With `parsed`, the engine runs the shadow at shadow_address instead of the user's batch. Gen 7: `privileged` (the
  // parser allowed every command) runs it as a secure batch from the GGTT, and the trampoline at shadow_address + `trampoline`
  // follows (MI_BATCH_BUFFER_END, or the non-secure start of the user's batch when a command was not allowed).
  SharedPointer<IntelMemI915Object> shadow;
  IntelMemI915AddressSpace* shadow_space = nullptr;
  I915Binding* shadow_binding = nullptr;
  uint64_t shadow_address = 0;
  uint32_t trampoline = 0;
  bool parsed = false;
  bool privileged = false;

  // Gives back every pin place() took (the plan's destructor does it too).
  void release_bindings();

 private:
  friend class IntelMemI915Execbuffer;
  IIntelMemSyncFiles* files_ = nullptr;
};

class IntelMemI915Execbuffer {
 public:
  IntelMemI915Execbuffer(const I915DeviceFacts& facts, IntelMemI915DeviceState& device, IntelMemI915File& contexts,
                         IntelMemI915Gem& gem, IntelMemI915GemFile& objects, IntelMemSyncObjects& sync, IntelMemSyncObjFile& syncobjs,
                         IntelMemI915Bindings& bindings, allocators::IAllocator& allocator)
      : facts_(facts), device_(device), contexts_(contexts), gem_(gem), objects_(objects), sync_(sync), syncobjs_(syncobjs),
        bindings_(bindings), allocator_(allocator) {}
  IntelMemI915Execbuffer(const IntelMemI915Execbuffer&) = delete;
  IntelMemI915Execbuffer& operator=(const IntelMemI915Execbuffer&) = delete;

  // 17.1 steps 1 to 5. 0, or the first error in the reference's order (EINVAL, EFAULT, EPERM, ENODEV, ENOENT, EIO, ENOMEM, EMFILE, or
  // a sync-object lookup's error). `plan` is filled as far as the checks got; on failure it only holds references it gives back.
  [[nodiscard]] int32_t prepare(const uapi_i915::I915GemExecbuffer2& args, const IntelMemCaller& caller, IIntelMemUserMemory& user,
                                I915ExecPlan* plan);
  // Step 6: every object bound in the context's address space (its VM, or the GGTT) and pinned there until the plan goes; `address`,
  // `placed` and `moved` set. A first pass keeps every binding that is not misplaced; when it runs out of room, the call's pins are given
  // back, its idle bindings that are not soft-pinned are dropped, and a second pass places the soft-pinned objects first, then those that
  // need the aperture, then relocated batches, then the rest. ENOSPC, EINVAL (a soft-pinned address the space cannot hold), EFAULT (a
  // purged object), ENODEV (no address space), ENOMEM, ERESTARTSYS, EDEADLK, or the backend's error.
  [[nodiscard]] int32_t place(I915ExecPlan& plan);
  // Step 7 (after placement filled every object's address): when the call has relocations, or any object moved, every relocation
  // entry whose presumed_offset is not the target's canonical address writes target + (signed) delta into the object (low dword,
  // then from gen 8 the high dword) and has its presumed_offset in the user's array updated. ENOENT, EINVAL, EFAULT (the array or the
  // object cannot be read or written), or the GEM error.
  [[nodiscard]] int32_t relocate(I915ExecPlan& plan, IIntelMemUserMemory& user);
  // Step 8 (after relocations): nothing on an engine without a parser, or on gen 7 for a batch_len of 0 (it runs unparsed and
  // unprivileged). Otherwise EINVAL for a parallel context, for a gen 9 shadow where the address spaces cannot map read-only, or for
  // a malformed batch; EACCES for a command the gen 9 blitter does not allow; ENOMEM, ENOSPC, ENODEV (no GGTT on gen 7), or the
  // placement's or the GEM's error.
  [[nodiscard]] int32_t parse(I915ExecPlan& plan);
  // The end of the call, successful or not: every object whose address changed gets `offset` (canonical form) in the user's array.
  void write_back_offsets(const I915ExecPlan& plan, IIntelMemUserMemory& user);
  // Step 9 (after parse()): `nonblocking` is the DRM file's O_NONBLOCK. 0, or EWOULDBLOCK (the ring is full and the file does not
  // block), EINTR (interrupted while throttling), ENOENT (the context was closed: the requests were skipped, the signals still made),
  // ENOMEM, or the scheduler's error. `*rsvd2` receives the output sync file (bit 17).
  [[nodiscard]] int32_t submit(I915ExecPlan& plan, IIntelMemI915Submission& submission, bool nonblocking, uint64_t* rsvd2);
  // The whole GEM_EXECBUFFER2(_WR) ioctl: steps 1 to 9; offsets are written back whatever the result. `args` is the user's argument
  // block, and its rsvd2 receives the output sync file (copied back by the DRM layer for the _WR form).
  [[nodiscard]] int32_t execute(uapi_i915::I915GemExecbuffer2* args, const IntelMemCaller& caller, IIntelMemUserMemory& user,
                                IIntelMemI915Submission& submission, bool nonblocking);
  // IoctlSemantics 1.15 steps 7 and 8 once the call's last request was queued with fence `done`: every SIGNAL entry of the fence array
  // or timeline gets it (a new point, or the binary object's fence replaced), and with bit 17 the output sync file is made and
  // installed; `*rsvd2` then holds its descriptor in the high half. ENOMEM only when the sync file cannot be made (the descriptor is
  // then given back and the signals are still done).
  [[nodiscard]] int32_t finish(I915ExecPlan& plan, const SharedPointer<IntelMemDmaFence>& done, uint64_t* rsvd2);
  // The gen 7 render engine's SO_WRITE_OFFSET registers that bit 8 zeroes (IoctlSemantics 1.15 step 5).
  static constexpr uint32_t kGen7SoWriteOffset0 = 0x5280;

 private:
  int32_t read_fence_array(I915ExecPlan& plan, IIntelMemUserMemory& user);
  int32_t read_timeline_fences(I915ExecPlan& plan, uint64_t address, IIntelMemUserMemory& user);
  int32_t check_object(I915ExecPlan& plan, uint32_t index, bool full_ppgtt);
  int32_t place_one(I915ExecPlan& plan, I915ExecObject& object);
  int32_t throttle(I915ExecPlan& plan, IIntelMemI915Submission& submission, bool nonblocking);
  int32_t build_payload(const I915ExecPlan& plan, uint32_t batch, uint32_t* dwords, uint32_t capacity, uint32_t* count);

  const I915DeviceFacts& facts_;
  IntelMemI915DeviceState& device_;
  IntelMemI915File& contexts_;
  IntelMemI915Gem& gem_;
  IntelMemI915GemFile& objects_;
  IntelMemSyncObjects& sync_;
  IntelMemSyncObjFile& syncobjs_;
  IntelMemI915Bindings& bindings_;
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::intel_mem
