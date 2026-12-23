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

// The VCE stream checker and the kernel's own VCE IBs (docs/Hardware/AMD/RadeonKmsCore.md 13.2 "Stream checking", with the rules of
// docs/Hardware/AMD/VideoCodecs.Legacy.md 1.8 and 1.9): the packet walk, the 16 session slots bound to their clients, the create,
// encode, context, bitstream and feedback checks with their relocations patched to absolute addresses, the release of a slot after a
// destroy or a failed allocating IB, the create/destroy IBs of the IB test, and the destroys sent for a closing client.
//
// VCE IBs run without a VM on these chips, so every user IB passes through here. Everything in the IB comes from user space and is
// checked before it is used; the buffers behind the relocations are the caller's (IAmdRadeonVceCsBuffers).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVce.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

namespace vce_cs {
// Packet ids (dword 1 of each packet; dword 0 is the packet size in bytes).
inline constexpr uint32_t kSession = 0x00000001, kTaskInfo = 0x00000002;
inline constexpr uint32_t kCreate = 0x01000001, kDestroy = 0x02000001, kEncode = 0x03000001;
inline constexpr uint32_t kConfigExtension = 0x04000001, kPictureControl = 0x04000002, kRateControl = 0x04000005;
inline constexpr uint32_t kMotionEstimation = 0x04000007, kRdo = 0x04000008, kVui = 0x04000009;
inline constexpr uint32_t kContextBuffer = 0x05000001, kBitstreamBuffer = 0x05000004, kFeedbackBuffer = 0x05000005;
inline constexpr uint32_t kMinPacketBytes = 8;
inline constexpr uint64_t kFeedbackMinimum = 4096;
// The kernel's create and destroy IBs (1024 words, zero padded); the dummy feedback address lies 1024 bytes into the IB.
inline constexpr uint32_t kKernelIbWords = vce::kIbTestWords;
inline constexpr uint64_t kDummyFeedbackOffset = 1024;
inline constexpr uint32_t kTestHandle = 1;
}  // namespace vce_cs

// The image size a create packet stores: dword 8 * dword 10 * 8 * 3 / 2 (64-bit, so no product of user values wraps).
uint64_t vce_image_bytes(uint32_t dword8, uint32_t dword10);

// The 16 session slots (1.9 step 2): a handle is bound to the client that first named it until a destroy (or a failed IB that
// allocated it) frees the slot. Thread-safe (one mutex); a slot number stays valid while the slot holds that handle.
class AmdRadeonVceSessions {
 public:
  enum class Result : uint8_t { Existing, Allocated, OtherClient, Full, Invalid };
  // Finds `handle` (it must be `client`'s) or binds a free slot to it. `*slot` gets the slot number.
  [[nodiscard]] Result claim(uint32_t handle, uint64_t client, uint32_t* slot);
  // The image size of a create packet.
  void set_image(uint32_t slot, uint64_t bytes);
  uint64_t image(uint32_t slot) const;
  // Frees `slot` if it still holds `handle`. False otherwise.
  bool release(uint32_t slot, uint32_t handle);
  uint32_t handle_at(uint32_t slot) const;
  // The handles `client` holds, copied into `out`; returns how many there are.
  uint32_t handles_of(uint64_t client, ArrayView<uint32_t> out) const;
  // Frees the slot that holds `handle` whoever owns it. False if none does.
  bool destroy(uint32_t handle);
  uint32_t count() const;

 private:
  struct Slot {
    uint64_t client = 0;
    uint64_t image = 0;
    uint32_t handle = 0;   // 0: free (a session packet with handle 0 is refused)
  };
  mutable kernel::Mutex lock_;
  Slot table_[vce::kSessions];
};

struct VceCsBuffer {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
};
class IAmdRadeonVceCsBuffers {
 public:
  // The buffer of relocation number `index`. False: no such buffer (the IB fails with NotFound).
  [[nodiscard]] virtual bool vce_buffer(uint32_t index, VceCsBuffer* out) = 0;

 protected:
  IAmdRadeonVceCsBuffers() = default;
  ~IAmdRadeonVceCsBuffers() = default;
};

struct VceCsCheck {
  uint64_t client = 0;      // the submitting file
  bool has_relocs = false;  // the request carried a RELOCS chunk
};

// Checks and relocates a VCE IB in place (`ib` is the kernel's copy). Invalid for any broken rule (packet size, order, an unknown id,
// another client's handle, no free slot, a create on a handle this IB did not allocate, a relocation outside the chunk or a buffer
// too small); NotFound for a relocation without a buffer and for a slot allocated without a create. Slots allocated by a failing IB
// are freed; after a successful IB the destroyed handles are freed.
[[nodiscard]] CsError vce_cs_check(const VceCsCheck& check, ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs,
                                   IAmdRadeonVceCsBuffers& buffers, AmdRadeonVceSessions& sessions);

// The kernel's create IB (session, create for a 128 x 96 picture, feedback) or destroy IB (session, feedback, destroy) for `handle`
// in `ib` (at least kKernelIbWords words; zero padded to that length). `ib_address`: the IB's GPU address. Returns the words (0: too
// small).
uint32_t vce_write_create_ib(ArrayView<uint32_t> ib, uint64_t ib_address, uint32_t handle);
uint32_t vce_write_destroy_ib(ArrayView<uint32_t> ib, uint64_t ib_address, uint32_t handle);

// Schedules a kernel create or destroy IB from the pool on `ring` (Vce1 or Vce2). `*fence` gets its fence; the pool piece is released
// with it.
[[nodiscard]] VceEngineStatus vce_send_kernel_ib(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, RingIndex ring, bool destroy,
                                                 uint32_t handle, RingFence* fence);
// The IB test (10.6, 1.8): a create and a destroy for handle 1, then the destroy's fence waited for (1 s).
[[nodiscard]] VceEngineStatus vce_ib_test(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, RingIndex ring);
// When a client closes: a destroy IB on VCE ring 1 for each of its handles, each waited for, and the handles freed (also when an IB
// fails, as the client is gone). Returns the first failure.
[[nodiscard]] VceEngineStatus vce_close_client(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, AmdRadeonVceSessions& sessions,
                                               uint64_t client);

}  // namespace hardware::amd_radeon
