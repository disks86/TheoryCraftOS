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

// Partial-render (ZS and MSAA) buffers of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.FirmwareServices.md section 2): a range of a user
// address space whose pages the host provides only while the firmware needs them, described to the firmware by a rogue_fwif_prbuffer object.
//
//   create     the firmware object (buffer_id, on_demand, state BACKED for a buffer that is not on demand and UNBACKED for one that is, flags 0). A buffer
//              that is not on demand must lie inside one existing mapping of the VM context (the user's memory); an on-demand one must be page-aligned
//              and not mapped yet (the host maps its pages there).
//   back       FWCCB ZSBUFFER_BACKING (Busy while another backing or unbacking of it runs): a buffer object of the range's size (the creation's BO flags) mapped at the range, followed by the MMU flush of
//              the mapping; already backed: nothing to do. The reply is ZSBUFFER_BACKING_UPDATE {the object, done = whether it worked}.
//   unback     FWCCB ZSBUFFER_UNBACKING: the range unmapped (MMU flush) and its pages freed; reply ZSBUFFER_UNBACKING_UPDATE.
//   cleanup    KCCB CLEANUP type ZSBUFFER, retried by the caller while the firmware reports it busy.
//   jobs       geometry and fragment commands carry the objects' firmware addresses in cmd_shared.pr_buffer_fw_addr[0] (depth/stencil) and [1]
//              (MSAA); a fragment KICK lists each buffer's cleanup_sate as a cleanup control before the HWRT data's.
//
// PvrRogueZsBufferRegistry keeps the buffers by ID and queues the firmware's requests: the deferred work only records them (it may run from a wait that
// holds the device lock, and backing needs an MMU flush, which takes it); the device's housekeeping answers them (take_requests()).
//
// Locking: each buffer has a mutex over its backing (requests come from the housekeeping, destruction and a hard reset from other threads); the
// registry a mutex over its lists (taken before a buffer's mutex, never after; buffers are normally copied out and worked on outside it).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVmContext.hpp"

namespace hardware::pvr_rogue {

// rogue_fwif_prbuffer.state.
enum class PrBufferState : uint32_t { Unbacked = 0, Backed = 1, BackingPending = 2, UnbackingPending = 3 };
// cmd_shared.pr_buffer_fw_addr[] indices.
enum class PrBufferKind : uint32_t { DepthStencil = 0, Msaa = 1 };
inline constexpr uint32_t kPrBufferKinds = 2;

struct ZsBufferArgs {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
  uint64_t bo_flags = 0;    // of the pages the host backs an on-demand buffer with (kBo* flags; not user-mappable)
  bool on_demand = true;
  uint32_t id = 0;          // host-chosen, unique per device (the registry's allocate_id())
};

class PvrRogueZsBuffer {
 public:
  explicit PvrRogueZsBuffer(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~PvrRogueZsBuffer();
  PvrRogueZsBuffer(const PvrRogueZsBuffer&) = delete;
  PvrRogueZsBuffer& operator=(const PvrRogueZsBuffer&) = delete;

  // Invalid: a bad range or flags, an on-demand range that is already mapped, a resident range that no mapping holds; NoMemory: the firmware object.
  [[nodiscard]] GpuStatus create(PvrRogueFirmwareHeap& heap, const SharedPointer<PvrRogueVmContext>& vm, const ZsBufferArgs& args);
  // Backs or unbacks an on-demand buffer (Ok when it already is); Invalid for a buffer that is not on demand; NoMemory, Exists, Lost from the mapping.
  [[nodiscard]] GpuStatus back(const PvrRogueDeviceInfo& info, IMmuFlusher& flusher);
  [[nodiscard]] GpuStatus unback(IMmuFlusher& flusher);
  // CLEANUP (ZSBUFFER): Ok, Busy (CLEANUP_BUSY, or a KCCB that does not take it), TimedOut, Invalid.
  [[nodiscard]] GpuStatus cleanup(PvrRogueFwRuntime& runtime);
  // Unbacks (with `flusher`, when given) and frees the firmware object.
  void release(IMmuFlusher* flusher);
  // Section 15, hard reset step 4: the object written again from the host state (state BACKED or UNBACKED as the host has it).
  void write_object();

  bool ready() const { return object_.valid(); }
  uint32_t id() const { return id_; }
  bool on_demand() const { return on_demand_; }
  bool backed();
  uint64_t gpu_address() const { return address_; }
  uint64_t bytes() const { return bytes_; }
  uint32_t fw_address() const { return object_.fw_address(); }
  // The firmware address of its cleanup control (a fragment KICK's cleanup array).
  uint32_t cleanup_fw_address() const;
  const PvrRogueFwObject& object() const { return object_; }
  const SharedPointer<PvrRogueVmContext>& vm() const { return vm_; }

 private:
  void write_object_locked();

  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  PvrRogueFwObject object_;
  SharedPointer<PvrRogueVmContext> vm_;
  SharedPointer<PvrRogueBuffer> backing_;   // an on-demand buffer's pages while backed
  uint64_t address_ = 0, bytes_ = 0, bo_flags_ = 0;
  uint32_t id_ = 0;
  bool on_demand_ = false;
  bool below_4g_ = false;
  bool cleaned_ = false;
  bool changing_ = false;   // a backing or unbacking is mapping or unmapping outside the mutex
};

// A request of the firmware for one buffer.
struct ZsBufferRequest {
  uint32_t id = 0;
  bool backing = true;   // ZSBUFFER_BACKING (else UNBACKING)
};

class PvrRogueZsBufferRegistry {
 public:
  static constexpr uint32_t kMaxPending = 64;   // more than the firmware CCB holds (32)

  explicit PvrRogueZsBufferRegistry(allocators::IAllocator& allocator) : allocator_(allocator), buffers_(allocator) {}

  [[nodiscard]] uint32_t allocate_id();
  [[nodiscard]] bool add(const SharedPointer<PvrRogueZsBuffer>& buffer);   // false: out of memory, not created, or its ID is taken
  void remove(const PvrRogueZsBuffer* buffer);
  SharedPointer<PvrRogueZsBuffer> find(uint32_t id);
  uint32_t count();
  void clear();
  // Hard reset step 4: every buffer's object written again; the requests of the firmware that was reset are dropped.
  void write_objects();

  // The deferred work: a FWCCB ZSBUFFER_BACKING or ZSBUFFER_UNBACKING recorded for the housekeeping. False for another command type or when more than
  // kMaxPending requests wait (the firmware gets no reply for that one).
  bool on_fwccb(const FwCommand& command);
  uint32_t pending();
  // The housekeeping: the waiting requests in arrival order, moved into `out` (at most out.size(); returns how many).
  uint32_t take_requests(ArrayView<ZsBufferRequest> out);
  // Answers one request: the buffer backed or unbacked and the reply built. False when the ID names no buffer (no reply: there is no object address to
  // put in it).
  [[nodiscard]] bool answer(const ZsBufferRequest& request, const PvrRogueDeviceInfo& info, IMmuFlusher& flusher, FwCommand* reply);

 private:
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  List<SharedPointer<PvrRogueZsBuffer>> buffers_;
  ZsBufferRequest pending_[kMaxPending];
  uint32_t pending_head_ = 0, pending_count_ = 0;
  uint32_t next_id_ = 1;
};

}  // namespace hardware::pvr_rogue
