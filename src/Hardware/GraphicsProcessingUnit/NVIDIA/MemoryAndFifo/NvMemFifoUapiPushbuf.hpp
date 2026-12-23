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

// GEM_PUSHBUF of the legacy (ABI16) interface (docs/Hardware/Nvidia/MemoryAndFifo.md 17.3): the limits, the checks of every buffer,
// relocation and push, the placement of each buffer with the presumed-offset update, the relocations, and the submission: one GPFIFO entry
// per push on NV50 and later, a CALL into the push on chipsets 0x25-0x4x, a JUMP and the patched return JUMP on the older chips; then the
// suffix words of the reply. The fence after the pushes and the SYNC wait are the caller's (NvMemFifoFence).
//
// The order is all-or-nothing up to the placement: check() reads every list before anything is placed or written, so a bad index or offset
// changes nothing. Not synchronized: the channel's owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfPushbufMaxBuffers = 1024;
inline constexpr uint32_t kNvmfPushbufMaxRelocs = 1024;
inline constexpr uint32_t kNvmfPushbufMaxPush = 512;
inline constexpr uint64_t kNvmfPushbufSync = 0x1;           // bit 0 of vram_available on input
inline constexpr uint32_t kNvmfRelocLow = 0x1;
inline constexpr uint32_t kNvmfRelocHigh = 0x2;
inline constexpr uint32_t kNvmfRelocOr = 0x4;
inline constexpr uint64_t kNvmfPushNoPrefetch = uint64_t{1} << 23;
inline constexpr uint32_t kNvmfPushReturn = 0x00020000u;    // suffix0 of chipsets 0x25-0x4x (RETURN)

// What the GEM layer knows of a handle.
struct NvMemFifoUapiPushbufBuffer {
  uint64_t size = 0;
  uint32_t domains = 0;   // the GEM_NEW domain bits; CPU counts as system memory, so it may be placed in GART
};
// Where a buffer was placed for the submission: kNvmfDomainVram or kNvmfDomainGart, and the address the GPU uses (NV50+: its VA in the
// client's address space; before: its offset in the channel's DMA object of that domain).
struct NvMemFifoUapiPlacement {
  uint32_t domain = 0;
  uint64_t offset = 0;
};

// The GEM layer below GEM_PUSHBUF (the family unit, or a test).
class INvMemFifoUapiPushbufBuffers {
 public:
  virtual Optional<NvMemFifoUapiPushbufBuffer> lookup(uint32_t handle) = 0;
  // Places (validates) the buffer in one of `domains` (VRAM and/or GART) for this submission. Enomem when there is no room.
  [[nodiscard]] virtual NvMemFifoErrno place(uint32_t handle, uint32_t domains, NvMemFifoUapiPlacement* out) = 0;
  // The CPU's view of the whole buffer, for relocations and the pre-NV25 return JUMP; empty when it cannot be mapped.
  virtual ByteView cpu_view(uint32_t handle) = 0;

 protected:
  constexpr INvMemFifoUapiPushbufBuffers() = default;
  ~INvMemFifoUapiPushbufBuffers() = default;
};

// How pushes reach the channel: GPFIFO entries (NV50+), CALL (chipsets 0x25-0x4x) or JUMP (older).
enum class NvMemFifoPushbufMode : uint8_t { Gpfifo, Call, Jump };
NvMemFifoPushbufMode nvmf_uapi_pushbuf_mode(const NvMemFifoChip& chip);

class NvMemFifoUapiPushbuf {
 public:
  // `placements` must hold one entry per buffer of the request (up to kNvmfPushbufMaxBuffers).
  NvMemFifoUapiPushbuf(const NvMemFifoChip& chip, INvMemFifoUapiPushbufBuffers& buffers, ArrayView<NvMemFifoUapiPlacement> placements)
      : chip_(chip), buffers_(buffers), placements_(placements) {}

  // Every rule that does not depend on placement: Enosys for a client on VM_BIND; Einval for more than 1024 buffers, 1024 relocations or
  // 512 pushes, lists whose sizes differ from the counts, a buffer listed twice, a buffer with no VRAM or GART domain it may be placed in,
  // an index outside the buffer list, a relocation that is not a whole aligned word inside its buffer or has unknown flags (or both LOW
  // and HIGH), a push that is empty, misaligned, outside its buffer or (GPFIFO) longer than 0x7fffff bytes or with bits above 23, or (JUMP)
  // shorter than the 8 bytes the return JUMP needs. Enoent for an unknown handle.
  [[nodiscard]] NvMemFifoErrno check(const NvMemFifoUapiClient& client, const NvMemFifoUapiGemPushbuf& request,
                                     ArrayView<const NvMemFifoUapiPushbufBo> bos, ArrayView<const NvMemFifoUapiPushbufReloc> relocs,
                                     ArrayView<const NvMemFifoUapiPushbufPush> pushes);
  // Places every buffer, updates its presumed placement where it differs (to be copied back to user memory) and applies the relocations
  // that use a buffer whose presumed placement is not valid. Only after check() returned Ok.
  [[nodiscard]] NvMemFifoErrno place_and_relocate(ArrayView<NvMemFifoUapiPushbufBo> bos, ArrayView<const NvMemFifoUapiPushbufReloc> relocs);
  uint32_t relocations_applied() const { return relocated_; }
  uint32_t presumed_updated() const { return updated_; }

  // NV50+: one GPFIFO entry per push (address = the buffer's VA + offset), sized NvMemFifoUapiGpBuilder::worst_case(pushes).
  [[nodiscard]] NvMemFifoErrno gp_entries(ArrayView<const NvMemFifoUapiPushbufPush> pushes, ArrayView<NvMemFifoGpEntry> out, uint64_t* count);
  // Before NV50: writes a CALL (or a JUMP and a NOP, patching the push's return JUMP at offset + length - 8 unless it is already there)
  // per push into the ring at its current position, all in one reservation. `ring_address` is the ring's offset in its DMA object. The
  // ring is not kicked: the caller emits the fence first. Ebusy when the ring stays full (2000 ms), Enodev for a GPU that is gone, Enomem
  // when a push cannot be mapped for its patch, Einval for an address the JUMP/CALL cannot reach or more words than the ring holds.
  [[nodiscard]] NvMemFifoErrno submit_legacy(NvMemFifoDmaRing& ring, uint32_t ring_address, driver::IRegisterSpace& userd,
                                             driver::ITimeSource& time, ArrayView<const NvMemFifoUapiPushbufBo> bos,
                                             ArrayView<const NvMemFifoUapiPushbufPush> pushes);

 private:
  NvMemFifoChip chip_;
  INvMemFifoUapiPushbufBuffers& buffers_;
  ArrayView<NvMemFifoUapiPlacement> placements_;
  uint64_t buffer_count_ = 0;   // the list sizes check() accepted; the later steps take lists of the same sizes
  uint64_t reloc_count_ = 0;
  uint64_t push_count_ = 0;
  uint32_t relocated_ = 0;
  uint32_t updated_ = 0;
  bool checked_ = false;
  bool placed_ = false;
};

// The word a relocation writes (17.3): LOW the low 32 bits of address + data, HIGH the high 32 bits, neither: data; then OR in tor for a
// buffer in GART or vor for one in VRAM.
uint32_t nvmf_uapi_reloc_value(const NvMemFifoUapiPushbufReloc& reloc, const NvMemFifoUapiPlacement& target);

// The suffix words of the reply: 0/0 on NV50+, RETURN/0 on chipsets 0x25-0x4x, and before that the JUMP back to the ring position after
// the next submission's JUMP and NOP (ring address + (current + 2) x 4). Also writes the VRAM and GART available.
void nvmf_uapi_pushbuf_reply(const NvMemFifoChip& chip, uint32_t ring_address, uint32_t ring_current, uint64_t vram_available,
                             uint64_t gart_available, NvMemFifoUapiGemPushbuf* request);
inline bool nvmf_uapi_pushbuf_sync(const NvMemFifoUapiGemPushbuf& request) { return (request.vram_available & kNvmfPushbufSync) != 0; }

// Writes GPFIFO entries into the ring (waiting for room); the caller kicks after its fence. Ebusy when GP_GET does not move, Enodev for a
// GPU that is gone, Einval for more entries than the ring can ever hold.
[[nodiscard]] NvMemFifoErrno nvmf_uapi_submit_gp(NvMemFifoGpfifoRing& ring, driver::IRegisterSpace& userd, driver::ITimeSource& time,
                                                 ArrayView<const NvMemFifoGpEntry> entries);

}  // namespace hardware::nv_memfifo
