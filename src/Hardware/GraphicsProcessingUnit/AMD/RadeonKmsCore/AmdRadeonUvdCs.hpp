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

// The UVD stream checker (docs/Hardware/AMD/RadeonKmsCore.md 13.1, "Stream checking"): the IB rules, the relocation of each buffer
// command with its size and 256 MiB segment checks, the create/decode/destroy messages with their stream types and the minimum DPB
// size, and the session handles each client holds (released with destroy messages when the client closes).
//
// Everything the IB and the message say comes from user space and is checked before it is used. The buffers behind the relocations are
// the caller's (IAmdRadeonUvdCsBuffers: the GEM objects, already placed): this file never maps memory itself.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

namespace uvd_cs {
inline constexpr uint32_t kIbWordMultiple = 16;
inline constexpr uint32_t kMessageAlignment = 64;
inline constexpr uint64_t kMessageMinimum = 2048, kFeedbackMinimum = 2048;
inline constexpr uint64_t kDefaultDpbMinimum = 32ull << 20;
inline constexpr uint64_t kDefaultImageMinimum = 2048ull * 1152 * 3;
inline constexpr uint32_t kCodeMessage = 0, kCodeDpb = 1, kCodeTarget = 2, kCodeFeedback = 3, kCodeAny = 0x100;
inline constexpr uint32_t kMessageWordsRead = 32;   // words 0 to 28 are used
inline constexpr uint32_t kStreamH264 = 0, kStreamVc1 = 1, kStreamMpeg2 = 3, kStreamMpeg4 = 4;
}  // namespace uvd_cs

// Whether the chip decodes the stream type: H.264 and VC-1 always, MPEG-2 and MPEG-4 from Palm on.
bool uvd_stream_supported(const AmdRadeonChip& chip, uint32_t stream_type);
// The image size align(w * h * 3 / 2, 1024) of a decode.
uint64_t uvd_image_bytes(uint32_t width, uint32_t height);
// The minimum DPB of a decode. False for a stream type without a rule.
[[nodiscard]] bool uvd_dpb_minimum(uint32_t stream_type, uint32_t width, uint32_t height, uint64_t* out);

// The session handles (13.1: create takes a free slot bound to the client; decode needs the client's handle; destroy frees it).
class AmdRadeonUvdSessions {
 public:
  enum class Result : uint8_t { Ok, InUse, Full, NotFound, OtherClient };
  // `slots`: the firmware's session count (10 or 30; at most uvd::kMaxSessions).
  explicit AmdRadeonUvdSessions(uint32_t slots) : slots_(slots < uvd::kMaxSessions ? slots : uvd::kMaxSessions) {}

  [[nodiscard]] Result create(uint32_t handle, uint64_t client, uint64_t image_bytes);
  [[nodiscard]] Result find(uint32_t handle, uint64_t client) const;
  // Frees the handle whoever holds it (as a destroy message does). False if it was not held.
  bool destroy(uint32_t handle);
  // The handles `client` holds, copied into `out`; returns how many there are (more than out.size() means some were not copied).
  uint32_t handles_of(uint64_t client, ArrayView<uint32_t> out) const;
  uint32_t count() const;
  uint32_t capacity() const { return slots_; }
  // Image bytes of a held handle (0 if not held), for the family's DPM stream counting.
  uint64_t image_bytes(uint32_t handle) const;

 private:
  struct Slot {
    uint64_t client = 0;
    uint64_t image = 0;
    uint32_t handle = 0;   // 0: free (a message with handle 0 is refused)
  };
  mutable kernel::Mutex lock_;
  Slot table_[uvd::kMaxSessions];
  uint32_t slots_;
};

// A relocated buffer as the checker sees it.
struct UvdCsBuffer {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
};
class IAmdRadeonUvdCsBuffers {
 public:
  // The buffer of relocation number `index`. False: no such buffer (the request fails with NotFound).
  [[nodiscard]] virtual bool uvd_buffer(uint32_t index, UvdCsBuffer* out) = 0;
  // Copies out.size() bytes at `offset` of that buffer (the message). False: it could not be read (Fault).
  [[nodiscard]] virtual bool uvd_read(uint32_t index, uint64_t offset, ByteView out) = 0;

 protected:
  IAmdRadeonUvdCsBuffers() = default;
  ~IAmdRadeonUvdCsBuffers() = default;
};

struct UvdCsCheck {
  const AmdRadeonChip* chip = nullptr;
  uint64_t firmware_address = 0;   // the firmware buffer (its 256 MiB segment)
  uint64_t client = 0;             // the submitting file
  bool has_relocs = false;
};

// Checks and relocates a UVD IB in place (`ib` is the kernel's copy). Invalid for any broken rule, NotFound for a relocation without a
// buffer or a decode of an unknown handle, Fault when the message cannot be read.
[[nodiscard]] CsError uvd_cs_check(const UvdCsCheck& check, ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs,
                                   IAmdRadeonUvdCsBuffers& buffers, AmdRadeonUvdSessions& sessions);

// When a client closes: a destroy message for each of its handles, and the handles freed (also when a message fails, as the client is
// gone). Returns the first failure.
[[nodiscard]] UvdStatus uvd_close_client(AmdRadeonUvd& uvd, AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool,
                                         AmdRadeonUvdSessions& sessions, uint64_t client);

}  // namespace hardware::amd_radeon
