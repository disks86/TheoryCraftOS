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

// The display's instance memory (docs/Hardware/Nvidia/DisplayEvo.md 6.5 and 7.5): the RAMHT that maps method handles to objects, the
// ctxdma objects of every generation, the context word of a RAMHT entry, the handles the driver uses; and the sync buffer with its
// notifier formats (9.4). Everything here writes words into memory the caller owns (a CPU view of the 64 KiB instance block or of the
// 4 KiB sync buffer); no register is touched.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_evo {

// Where a ctxdma, an instance block or a push buffer lives.
enum class NvEvoMemory : uint8_t { Vram, SysCoherent, SysNonCoherent, Vm };

// The target code of a push buffer word (6.3) and of the NVDisplay instance pointer (5.7): 1 VRAM, 2 non-coherent, 3 coherent system
// memory. A VM target has none (Unsupported from the callers).
constexpr uint32_t nv_evo_push_target(NvEvoMemory memory) {
  return memory == NvEvoMemory::Vram ? 1u : memory == NvEvoMemory::SysNonCoherent ? 2u : memory == NvEvoMemory::SysCoherent ? 3u : 0u;
}

// Handles of 7.5 step 2.
inline constexpr uint32_t kNvEvoHandleSyncBuffer = 0xf0000000u;
inline constexpr uint32_t kNvEvoHandleVram = 0xf0000001u;
constexpr uint32_t nv_evo_handle_framebuffer(uint32_t kind) { return 0xfb000000u | (kind & 0xffu); }
constexpr uint32_t nv_evo_handle_crc(uint32_t head, uint32_t i) { return 0xfc000000u | (head << 1) | (i & 1u); }

// The size of the instance block and its RAMHT (6.5).
inline constexpr uint32_t kNvEvoInstanceBytes = 0x10000;
constexpr uint32_t nv_evo_ramht_bytes(const NvEvoChip& chip) { return nv_evo_ramht_entries(chip) * 8u; }

// The RAMHT hash of 6.5: fold the handle in `bits`-wide chunks (low first), XOR chid << (bits - 4). The document leaves open what happens
// when the result reaches past the table (a user index of 16 and more on a 512-entry table); the result is kept inside the table by masking
// it (status file, open gaps).
constexpr uint32_t nv_evo_ramht_hash(uint32_t handle, uint32_t chid, uint32_t bits) {
  const uint32_t mask = (uint32_t{1} << bits) - 1;
  uint32_t hash = 0;
  for (uint32_t rest = handle; rest != 0; rest >>= bits) hash ^= rest & mask;
  hash ^= chid << (bits - 4);
  return hash & mask;
}

// The context word of a RAMHT entry (6.5): `object` is the byte offset of the object in the instance block, `user` the channel's user
// index. NVDisplay's client ID is 0x40, the value written to FE_PBCLIENT at channel start.
inline constexpr uint32_t kNvEvoClientId = 0x40;
uint32_t nv_evo_ramht_context(const NvEvoChip& chip, uint32_t object, uint32_t user);

// A ctxdma request (6.5). The defaults are the document's for a non-VM target: user privilege, partition size code 1 (256 bytes), no
// compression, pitch kind, small pages.
struct NvEvoCtxDma {
  NvEvoMemory memory = NvEvoMemory::Vram;
  bool read_only = false;
  uint8_t kind = 0;          // memory kind (0 = pitch); GV100: non-zero sets block linear
  uint8_t compression = 0;   // NV50 form only, 2 bits
  uint8_t privilege = 1;     // NV50 and GF100 forms, 2 bits
  uint8_t partition = 1;     // NV50 form flags5
  bool small_pages = true;   // GF119 and GV100 forms
  uint64_t start = 0;        // first byte
  uint64_t limit = 0;        // last byte (inclusive)
};

// The ctxdma object class word written into the NV50 and GF100 forms (the document's "class" field). The document does not give its
// value; it is the in-memory DMA object class (status file, open gaps).
inline constexpr uint32_t kNvEvoCtxDmaClass = 0x3d;

// The six words of a ctxdma object for this chip (6.5), in `words[0..5]`. Words the form does not write are left as they are (GV100 word 5).
// BadArgument for start > limit or an address the form cannot hold; Unsupported for a target the generation does not allow (GF119 to
// GP10x: VRAM only; GV100: no VM) and on GB202 (no ctxdmas).
[[nodiscard]] NvEvoStatus nv_evo_encode_ctxdma(const NvEvoChip& chip, const NvEvoCtxDma& dma, ArrayView<uint32_t> words);
// The framebuffer ctxdma of 6.5 for a chip with `vram_bytes` of usable VRAM and surfaces of `kind`.
NvEvoCtxDma nv_evo_framebuffer_ctxdma(const NvEvoChip& chip, uint64_t vram_bytes, uint8_t kind);

// The instance block: RAMHT at its start, objects after it.
class NvEvoInstance {
 public:
  // `words` is the CPU view of the 64 KiB block (16384 words).
  NvEvoInstance(const NvEvoChip& chip, ArrayView<uint32_t> words) : chip_(chip), words_(words) {}

  // Clears the RAMHT and forgets every object. BadArgument if the view is not the 64 KiB block.
  [[nodiscard]] NvEvoStatus reset();
  // Writes a ctxdma object and returns its byte offset in the block. NoSpace when the object area is full.
  [[nodiscard]] NvEvoStatus create_ctxdma(const NvEvoCtxDma& dma, uint32_t& object);
  // Adds a RAMHT entry: `handle` seen by channel `user` resolves to the object at `object`. NoSpace when every entry is used; BadArgument
  // for handle 0, an object outside the object area, or a handle that channel has already bound.
  [[nodiscard]] NvEvoStatus bind(uint32_t handle, uint32_t user, uint32_t object);
  // The entry index a handle of a channel is bound at, by walking the probe sequence as the hardware does.
  Optional<uint32_t> lookup(uint32_t handle, uint32_t user) const;
  // The context word stored for a handle of a channel.
  Optional<uint32_t> context(uint32_t handle, uint32_t user) const;

  uint32_t first_object() const { return nv_evo_ramht_bytes(chip_); }
  uint32_t object_alignment() const { return chip_.family == NvEvoFamily::NvDisplay ? 32u : 16u; }
  uint32_t used_bytes() const { return next_; }

 private:
  bool belongs_to(uint32_t entry, uint32_t handle, uint32_t user) const;
  const NvEvoChip& chip_;
  ArrayView<uint32_t> words_;
  uint32_t next_ = 0;
  bool ready_ = false;
};

// The sync buffer layout of 9.4 (byte offsets in the 4 KiB buffer). EVO windows: base of head h is c = h, overlay of head h is c = 4 + h.
namespace sync {
inline constexpr uint32_t kBytes = 0x1000;
inline constexpr uint32_t kCoreNotifier = 0x000;
constexpr uint32_t semaphore(uint32_t window, uint32_t i) { return 0x40u * (1u + window) + (i & 1u) * 0x10u; }
constexpr uint32_t notifier(uint32_t window, uint32_t copy) { return 0x40u * (1u + window) + 0x20u + (copy & 1u) * 0x10u; }
inline constexpr uint32_t kMaxWindows = kBytes / 0x40u - 1u;
}  // namespace sync

// Notifier status (9.4): NOT_BEGUN, BEGUN, FINISHED.
enum class NvEvoNotifierStatus : uint8_t { NotBegun = 0, Begun = 1, Finished = 2, Unknown = 3 };

// The core notifier: reset before an update, and its completion after the kick (9.4 "Waits"). `notifier` views at least the notifier's words
// (EVO: 1; NVDisplay: 4).
void nv_evo_core_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> notifier);
bool nv_evo_core_notifier_done(const NvEvoChip& chip, ArrayView<const uint32_t> notifier);
// GET_CAPABILITIES completion (7.5 step 5): the word holding the DONE bit (507d-class: word 1; 907d-class: CAPABILITIES_4, word 4).
uint32_t nv_evo_caps_done_word(const NvEvoChip& chip);
// Words of the core notifier (507d: 0x54; 857d: 0x124; 907d to 987d: 0x150; NVDisplay: 4).
uint32_t nv_evo_core_notifier_words(const NvEvoChip& chip);
// Base, overlay and window notifiers (EVO BASE_NOTIFIER_1, NVDisplay NV_DISP_NOTIFIER).
void nv_evo_flip_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> notifier);
NvEvoNotifierStatus nv_evo_flip_notifier_status(ArrayView<const uint32_t> notifier);
// The present count the hardware wrote (EVO: bits 15:0; NVDisplay: bits 7:0).
uint32_t nv_evo_flip_notifier_count(const NvEvoChip& chip, ArrayView<const uint32_t> notifier);

// The one place the CPU reads a word the display engine writes (a notifier in the sync buffer): an acquire load, so that every poll reads
// memory again and what the engine wrote before the word is seen after it. `words[index]` is bounds-checked.
inline uint32_t nv_evo_device_word(ArrayView<const uint32_t> words, uint64_t index) { return __atomic_load_n(&words[index], __ATOMIC_ACQUIRE); }
// The one place the CPU writes such a word (resetting a notifier before an update): a release store, so that the engine never sees the
// reset after a method that follows it.
inline void nv_evo_device_store(ArrayView<uint32_t> words, uint64_t index, uint32_t value) { __atomic_store_n(&words[index], value, __ATOMIC_RELEASE); }
// Polls until `words[index] & mask == expected` (every 10 µs, up to `timeout_us`); false on timeout.
[[nodiscard]] inline bool nv_evo_poll_word(ArrayView<const uint32_t> words, uint64_t index, uint32_t mask, uint32_t expected, driver::ITimeSource& time,
                                           uint64_t timeout_us) {
  return driver::IRegisterSpace::poll(time, timeout_us, 10, [&] { return (nv_evo_device_word(words, index) & mask) == expected; });
}

}  // namespace hardware::nv_evo
