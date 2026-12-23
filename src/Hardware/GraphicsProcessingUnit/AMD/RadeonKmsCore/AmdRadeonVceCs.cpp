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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVceCs.hpp"

namespace hardware::amd_radeon {

namespace {

using SlotMask = uint32_t;
static_assert(vce::kSessions <= 32, "one bit per slot");

// One relocation of a buffer packet: the dword positions of the offset ("lo") and the relocation index times 4 ("hi"), counted from
// the packet start, and the bytes that must remain in the buffer from the patched address.
CsError relocate(ArrayView<uint32_t> packet, uint32_t lo, uint32_t hi, uint64_t minimum, uint64_t reloc_entries,
                 IAmdRadeonVceCsBuffers& buffers) {
  if (lo >= packet.size() || hi >= packet.size()) [[unlikely]] return CsError::Invalid;
  const uint32_t reloc_word = packet[hi];
  if (reloc_word / cs::kRelocWords >= reloc_entries) [[unlikely]] return CsError::Invalid;
  VceCsBuffer buffer;
  if (!buffers.vce_buffer(reloc_word / cs::kRelocWords, &buffer)) [[unlikely]] return CsError::NotFound;
  if (buffer.bytes > ~uint64_t{0} - buffer.gpu_address) [[unlikely]] return CsError::Invalid;
  const uint64_t offset = packet[lo];
  if (offset >= buffer.bytes) [[unlikely]] return CsError::Invalid;   // the patched address must lie below the end
  if (buffer.bytes - offset < minimum) [[unlikely]] return CsError::Invalid;
  const uint64_t address = buffer.gpu_address + offset;
  packet[lo] = static_cast<uint32_t>(address);
  packet[hi] = static_cast<uint32_t>(address >> 32);
  return CsError::Ok;
}

// The walk itself; `*allocated` and `*destroyed` collect the slots for the caller's clean-up, `handles` the handle each slot named in
// this IB (so the clean-up frees a slot only while it still holds that handle).
CsError walk(const VceCsCheck& check, ArrayView<uint32_t> ib, uint64_t reloc_entries, IAmdRadeonVceCsBuffers& buffers,
             AmdRadeonVceSessions& sessions, SlotMask* allocated, SlotMask* destroyed, uint32_t (&handles)[vce::kSessions]) {
  SlotMask created = 0;
  bool have_session = false, after_destroy = false;
  uint32_t slot = 0;
  uint64_t index = 0;
  while (index < ib.size()) {
    if (after_destroy) [[unlikely]] return CsError::Invalid;   // destroy is the last packet
    const uint32_t bytes = ib[index];
    if (bytes < vce_cs::kMinPacketBytes || (bytes % 4) != 0) [[unlikely]] return CsError::Invalid;
    const uint64_t words = bytes / 4;
    if (words > ib.size() - index) [[unlikely]] return CsError::Invalid;
    const ArrayView<uint32_t> packet = ib.subview(index, words);
    const uint32_t id = packet[1];
    if (id == vce_cs::kSession) {
      if (packet.size() < 3) [[unlikely]] return CsError::Invalid;
      uint32_t claimed = 0;
      switch (sessions.claim(packet[2], check.client, &claimed)) {
        case AmdRadeonVceSessions::Result::Existing: break;
        case AmdRadeonVceSessions::Result::Allocated: *allocated |= SlotMask{1} << claimed; break;
        default: return CsError::Invalid;   // another client's handle, no free slot, handle 0
      }
      slot = claimed;
      handles[slot] = packet[2];
      have_session = true;
      index += words;
      continue;
    }
    if (!have_session) [[unlikely]] return CsError::Invalid;   // every packet follows a session packet
    const SlotMask bit = SlotMask{1} << slot;
    CsError result = CsError::Ok;
    switch (id) {
      case vce_cs::kTaskInfo:
      case vce_cs::kConfigExtension:
      case vce_cs::kPictureControl:
      case vce_cs::kRateControl:
      case vce_cs::kMotionEstimation:
      case vce_cs::kRdo:
      case vce_cs::kVui: break;
      case vce_cs::kCreate:
        if ((*allocated & bit) == 0 || packet.size() <= 10) [[unlikely]] return CsError::Invalid;
        sessions.set_image(slot, vce_image_bytes(packet[8], packet[10]));
        created |= bit;
        break;
      case vce_cs::kEncode: {
        const uint64_t image = sessions.image(slot);
        result = relocate(packet, 10, 9, image, reloc_entries, buffers);
        if (result == CsError::Ok) result = relocate(packet, 12, 11, image / 3, reloc_entries, buffers);
        break;
      }
      case vce_cs::kDestroy:
        *destroyed |= bit;
        after_destroy = true;
        break;
      case vce_cs::kContextBuffer: result = relocate(packet, 3, 2, sessions.image(slot) * 2, reloc_entries, buffers); break;
      case vce_cs::kBitstreamBuffer:
        if (packet.size() <= 4) [[unlikely]] return CsError::Invalid;
        result = relocate(packet, 3, 2, packet[4], reloc_entries, buffers);
        break;
      case vce_cs::kFeedbackBuffer: result = relocate(packet, 3, 2, vce_cs::kFeedbackMinimum, reloc_entries, buffers); break;
      default: return CsError::Invalid;
    }
    if (result != CsError::Ok) [[unlikely]] return result;
    index += words;
  }
  if ((*allocated & ~created) != 0) [[unlikely]] return CsError::NotFound;   // a new handle without its create
  return CsError::Ok;
}

void release_slots(AmdRadeonVceSessions& sessions, SlotMask mask, const uint32_t (&handles)[vce::kSessions]) {
  for (uint32_t slot = 0; slot < vce::kSessions; ++slot) {
    if ((mask >> slot) & 1) (void)sessions.release(slot, handles[slot]);
  }
}

// Writes `words` at `*at` of `ib`; false when they do not fit.
bool put(ArrayView<uint32_t> ib, uint32_t* at, ArrayView<const uint32_t> words) {
  if (words.size() > ib.size() - *at) [[unlikely]] return false;
  for (const uint32_t word : words) ib[(*at)++] = word;
  return true;
}

uint32_t finish(ArrayView<uint32_t> ib, uint32_t at) {
  for (uint32_t i = at; i < vce_cs::kKernelIbWords; ++i) ib[i] = 0;
  return vce_cs::kKernelIbWords;
}

}  // namespace

uint64_t vce_image_bytes(uint32_t dword8, uint32_t dword10) { return uint64_t{dword8} * dword10 * 8 * 3 / 2; }

// --- Sessions.

AmdRadeonVceSessions::Result AmdRadeonVceSessions::claim(uint32_t handle, uint64_t client, uint32_t* slot) {
  if (handle == 0) [[unlikely]] return Result::Invalid;
  kernel::ScopedMutex guard(lock_);
  uint32_t free_slot = vce::kSessions;
  for (uint32_t i = 0; i < vce::kSessions; ++i) {
    const Slot& entry = table_[i];
    if (entry.handle == handle) {
      if (entry.client != client) [[unlikely]] return Result::OtherClient;
      *slot = i;
      return Result::Existing;
    }
    if (entry.handle == 0 && free_slot == vce::kSessions) free_slot = i;
  }
  if (free_slot == vce::kSessions) [[unlikely]] return Result::Full;
  table_[free_slot] = Slot{client, 0, handle};
  *slot = free_slot;
  return Result::Allocated;
}

void AmdRadeonVceSessions::set_image(uint32_t slot, uint64_t bytes) {
  if (slot >= vce::kSessions) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  table_[slot].image = bytes;
}

uint64_t AmdRadeonVceSessions::image(uint32_t slot) const {
  if (slot >= vce::kSessions) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  return table_[slot].image;
}

bool AmdRadeonVceSessions::release(uint32_t slot, uint32_t handle) {
  if (slot >= vce::kSessions || handle == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  if (table_[slot].handle != handle) [[unlikely]] return false;
  table_[slot] = Slot{};
  return true;
}

uint32_t AmdRadeonVceSessions::handle_at(uint32_t slot) const {
  if (slot >= vce::kSessions) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  return table_[slot].handle;
}

uint32_t AmdRadeonVceSessions::handles_of(uint64_t client, ArrayView<uint32_t> out) const {
  kernel::ScopedMutex guard(lock_);
  uint32_t count = 0;
  for (const Slot& entry : table_) {
    if (entry.handle == 0 || entry.client != client) continue;
    if (count < out.size()) out[count] = entry.handle;
    ++count;
  }
  return count;
}

bool AmdRadeonVceSessions::destroy(uint32_t handle) {
  if (handle == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  for (Slot& entry : table_) {
    if (entry.handle == handle) {
      entry = Slot{};
      return true;
    }
  }
  return false;
}

uint32_t AmdRadeonVceSessions::count() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t count = 0;
  for (const Slot& entry : table_) count += entry.handle != 0;
  return count;
}

// --- The checker.

CsError vce_cs_check(const VceCsCheck& check, ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, IAmdRadeonVceCsBuffers& buffers,
                     AmdRadeonVceSessions& sessions) {
  if (!check.has_relocs) [[unlikely]] return CsError::Invalid;
  SlotMask allocated = 0, destroyed = 0;
  uint32_t handles[vce::kSessions] = {};
  const CsError result = walk(check, ib, relocs.size() / cs::kRelocWords, buffers, sessions, &allocated, &destroyed, handles);
  release_slots(sessions, result == CsError::Ok ? destroyed : allocated, handles);
  return result;
}

// --- Kernel IBs.

uint32_t vce_write_create_ib(ArrayView<uint32_t> ib, uint64_t ib_address, uint32_t handle) {
  if (ib.size() < vce_cs::kKernelIbWords) [[unlikely]] return 0;
  const uint64_t feedback = ib_address + vce_cs::kDummyFeedbackOffset;
  const uint32_t words[] = {
      0x0c, vce_cs::kSession, handle,
      0x30, vce_cs::kCreate, 0, 0x42, 0x0a, 1, 0x80, 0x60, 0x100, 0x100, 0x0c, 0,
      0x14, vce_cs::kFeedbackBuffer, static_cast<uint32_t>(feedback >> 32), static_cast<uint32_t>(feedback), 1,
  };
  uint32_t at = 0;
  if (!put(ib, &at, ArrayView<const uint32_t>(words, sizeof(words) / sizeof(words[0])))) [[unlikely]] return 0;
  return finish(ib, at);
}

uint32_t vce_write_destroy_ib(ArrayView<uint32_t> ib, uint64_t ib_address, uint32_t handle) {
  if (ib.size() < vce_cs::kKernelIbWords) [[unlikely]] return 0;
  const uint64_t feedback = ib_address + vce_cs::kDummyFeedbackOffset;
  const uint32_t words[] = {
      0x0c, vce_cs::kSession, handle,
      0x14, vce_cs::kFeedbackBuffer, static_cast<uint32_t>(feedback >> 32), static_cast<uint32_t>(feedback), 1,
      0x08, vce_cs::kDestroy,
  };
  uint32_t at = 0;
  if (!put(ib, &at, ArrayView<const uint32_t>(words, sizeof(words) / sizeof(words[0])))) [[unlikely]] return 0;
  return finish(ib, at);
}

VceEngineStatus vce_send_kernel_ib(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, RingIndex ring, bool destroy, uint32_t handle,
                                   RingFence* fence) {
  if (ring != RingIndex::Vce1 && ring != RingIndex::Vce2) [[unlikely]] return VceEngineStatus::BadRing;
  PoolAllocation piece;
  const PoolStatus allocated = pool.allocate(uint64_t{vce_cs::kKernelIbWords} * 4, ib_pool::kAlignment, &piece);
  if (allocated != PoolStatus::Ok) [[unlikely]] return allocated == PoolStatus::Full ? VceEngineStatus::NoRoom : VceEngineStatus::Failed;
  const uint32_t words = destroy ? vce_write_destroy_ib(piece.words, piece.gpu_address, handle)
                                 : vce_write_create_ib(piece.words, piece.gpu_address, handle);
  if (words == 0) [[unlikely]] {
    pool.release(piece, RingFence{});
    return VceEngineStatus::Failed;
  }
  IbSubmission submission;
  submission.ring = ring;
  submission.address = piece.gpu_address;
  submission.words = words;
  AmdRadeonSync sync;
  const ScheduleStatus scheduled = scheduler.schedule(submission, sync, fence);
  if (scheduled != ScheduleStatus::Ok) [[unlikely]] {
    pool.release(piece, RingFence{});
    return scheduled == ScheduleStatus::NoRoom ? VceEngineStatus::NoRoom : VceEngineStatus::Failed;
  }
  pool.release(piece, *fence);
  return VceEngineStatus::Ok;
}

namespace {
VceEngineStatus wait_fence(AmdRadeonScheduler& scheduler, const RingFence& fence) {
  const ScheduleStatus waited = scheduler.wait(fence, vce::kIbTimeoutUs);
  if (waited == ScheduleStatus::TimedOut) [[unlikely]] return VceEngineStatus::TimedOut;
  if (waited != ScheduleStatus::Ok) [[unlikely]] return VceEngineStatus::Failed;
  return VceEngineStatus::Ok;
}
}  // namespace

VceEngineStatus vce_ib_test(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, RingIndex ring) {
  RingFence create_fence, destroy_fence;
  const VceEngineStatus created = vce_send_kernel_ib(scheduler, pool, ring, false, vce_cs::kTestHandle, &create_fence);
  if (created != VceEngineStatus::Ok) [[unlikely]] return created;
  const VceEngineStatus destroyed = vce_send_kernel_ib(scheduler, pool, ring, true, vce_cs::kTestHandle, &destroy_fence);
  if (destroyed != VceEngineStatus::Ok) [[unlikely]] return destroyed;
  return wait_fence(scheduler, destroy_fence);
}

VceEngineStatus vce_close_client(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, AmdRadeonVceSessions& sessions, uint64_t client) {
  uint32_t handles[vce::kSessions] = {};
  const uint32_t count = sessions.handles_of(client, ArrayView<uint32_t>(handles, vce::kSessions));
  VceEngineStatus first = VceEngineStatus::Ok;
  for (uint32_t i = 0; i < count && i < vce::kSessions; ++i) {
    RingFence fence;
    VceEngineStatus status = vce_send_kernel_ib(scheduler, pool, RingIndex::Vce1, true, handles[i], &fence);
    if (status == VceEngineStatus::Ok) status = wait_fence(scheduler, fence);
    if (status != VceEngineStatus::Ok && first == VceEngineStatus::Ok) [[unlikely]] first = status;
    (void)sessions.destroy(handles[i]);
  }
  return first;
}

}  // namespace hardware::amd_radeon
