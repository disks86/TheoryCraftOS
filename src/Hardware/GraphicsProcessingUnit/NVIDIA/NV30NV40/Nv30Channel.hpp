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

// The kernel's own channel on an NV30/NV40 chip (docs/Hardware/Nvidia/NV30NV40.md section 10 "USERD and the push buffer", "Methods handled
// by PFIFO", "Fences and synchronisation"; section 11 "Subchannels and the Mesa object set", "Memory-to-memory copy").
//
//   - A 64 KiB push buffer in VRAM or in the GART aperture ("memory (VRAM or system memory)", section 3) whose first 32 words stay zero
//     (NOPs); the ring wraps through a JUMP to its start and continues from word 32 once GET has left the first 32 words (MemoryAndFifo's
//     NvMemFifoDmaRing).
//   - The push buffer's DMA object is the VRAM DMA object over all of VRAM (class 0x3d, read-write) or the GART DMA object over the whole
//     aperture, named by the channel's VRAM or GART handle too, so that a user push buffer anywhere in that domain can be executed by a
//     CALL from this ring (section 17: CALL offsets are offsets in the push buffer's DMA object).
//   - The channel's PGRAPH context (section 10, "Binding an engine context"; section 11): created once the channel is started and before
//     its first OBJECT method is fetched, destroyed (unloaded first) when it closes.
//   - A user channel (section 17 CHANNEL_ALLOC) has the same ring, DMA objects under the handles the client chose, and no other objects:
//     the client creates its own (GROBJ_ALLOC).
//   - A GART DMA object over the whole aperture: on the NV04 page-list table the table object itself (section 9: a window at GART offset 0
//     reuses it), on the NV41/NV44 tables a PCI-target object at aperture offset 0.
//   - The Linux kernel channel's object set: the software object (NV10 software class) on subchannel 1, the image-blit object (class
//     0x009f, handle 0x005f) on subchannel 2 and M2MF (class 0x0039) on subchannel 4, each bound by an OBJECT method at open.
//   - USERD: DMA_PUT at +0x40; the consumed offset from DMA_GET (+0x44) on Rankine and from DMA_CGET (+0x54, the new USERD area) on Curie,
//     where GET may point into a called subroutine.
//   - Submission: the words, a write barrier, on write-combined memory a read-back of the last word, then PUT.
//   - Fences: SET_REFERENCE(sequence) after a batch; done when USERD +0x48 has reached the sequence (wrap-safe comparison).
//   - M2MF copies with the sequence of section 11 (DMA_BUFFER_IN/OUT, OFFSET_IN and its 7 words, NOP, OFFSET_OUT = 0), split at 2047
//     lines.
//
// Not synchronized: the device's channel lock serializes every call. wait() and the ring's reserve poll with the time source and may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Graph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Objects.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint32_t kNv30PushBytes = 64 * 1024;
inline constexpr uint32_t kNv30PushWords = kNv30PushBytes / 4;

// USERD registers (section 10).
inline constexpr uint32_t kNv30UserdPut = 0x40;
inline constexpr uint32_t kNv30UserdGet = 0x44;
inline constexpr uint32_t kNv30UserdReference = 0x48;
inline constexpr uint32_t kNv30UserdCget = 0x54;
inline constexpr uint32_t kNv30UserdBytes = 0x1000;

// PFIFO methods (section 10).
inline constexpr uint32_t kNv30MethodObject = 0x0000;
inline constexpr uint32_t kNv30MethodSetReference = 0x0050;
inline constexpr uint32_t kNv30MaxMethod = 0x1ffc;
inline constexpr uint32_t kNv30MaxCount = 2047;
inline constexpr uint32_t kNv30Subchannels = 8;

// M2MF (class 0x0039) methods (section 11).
inline constexpr uint32_t kNv30M2mfClass = 0x0039;
inline constexpr uint32_t kNv30BlitClass = 0x009f;
inline constexpr uint32_t kNv30M2mfNop = 0x0100;
inline constexpr uint32_t kNv30M2mfDmaBufferIn = 0x0184;
inline constexpr uint32_t kNv30M2mfOffsetIn = 0x030c;
inline constexpr uint32_t kNv30M2mfOffsetOut = 0x0310;
inline constexpr uint32_t kNv30M2mfFormatBytes = 0x101;
inline constexpr uint32_t kNv30M2mfMaxLines = 2047;

// The kernel channel's object handles and subchannels. The VRAM and GART handles are those Mesa passes for its own channels (section 17);
// in the kernel's channel nothing else names them.
inline constexpr uint32_t kNv30HandleVram = 0xbeef0201;
inline constexpr uint32_t kNv30HandleGart = 0xbeef0202;
inline constexpr uint32_t kNv30HandleSoftware = 0x0000006e;
inline constexpr uint32_t kNv30HandleBlit = 0x0000005f;
inline constexpr uint32_t kNv30HandleM2mf = 0x00000039;
inline constexpr uint32_t kNv30SubchannelSoftware = 1;
inline constexpr uint32_t kNv30SubchannelBlit = 2;
inline constexpr uint32_t kNv30SubchannelM2mf = 4;

// The system pages a ring lives in are reached through a snooped PCI target (section 9) on x86, where the CPU's caches are coherent with
// such reads; on the other architectures the written words are cleaned out of the caches before PUT.
#if defined(__x86_64__) || defined(__i386__)
inline constexpr bool kNv30CleanPush = false;
#else
inline constexpr bool kNv30CleanPush = true;
#endif

// A ring's pages as 32-bit words (kNv30PushWords of them for a kNv30PushBytes buffer). The view is valid while `pages` holds them; the
// channel that uses it must be closed before they are released.
ArrayView<uint32_t> nv30_push_words(const driver::DmaBuffer& pages);

// USERD of one channel as a register space: a window of BAR0 at the channel's USERD whose GET reads come from DMA_CGET on Curie.
class Nv30Userd final : public driver::IRegisterSpace {
 public:
  Nv30Userd(driver::IRegisterSpace& bar0, uint32_t base, bool curie) : bar0_(bar0), base_(base), curie_(curie) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return kNv30UserdBytes; }

 private:
  driver::IRegisterSpace& bar0_;
  uint32_t base_;
  bool curie_;
};

struct Nv30ChannelSetup {
  const Nv30Chip* chip = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  Nv30Fifo* fifo = nullptr;
  Nv30Objects* objects = nullptr;
  Nv30SoftwareObjects* software = nullptr;
  Nv30Gart* gart = nullptr;          // null or not ready: the channel has no GART DMA object
  Nv30Graph* graph = nullptr;        // the channel's PGRAPH context is created here; null: no context (only for tests of the ring)
  uint32_t channel = 0;              // 0-30
  ArrayView<uint32_t> push;          // the CPU's view of the push buffer (kNv30PushWords words)
  uint64_t push_offset = 0;          // its byte offset in its DMA object: 4-byte aligned, below 512 MiB (the old-style JUMP's 29-bit offset)
  bool push_in_gart = false;         // the push buffer lies in the GART aperture (needs the GART) instead of VRAM
  uint64_t vram_bytes = 0;           // the VRAM DMA object covers [0, vram_bytes)
  uint32_t vram_handle = kNv30HandleVram;   // RAMHT handles of the two DMA objects: distinct, neither 0 nor ~0
  uint32_t gart_handle = kNv30HandleGart;
  bool kernel_objects = true;        // the software, blit and M2MF objects on subchannels 1, 2 and 4; false: a user channel
  bool write_combined = false;       // the push view is write-combined: read one word back before PUT
  bool clean_push = false;           // the push view is cached memory the GPU does not snoop: clean the written words before PUT
  bool big_endian = false;           // host byte order (object and RAMFC endianness bits)
};

// One M2MF copy: `lines` lines of `line_bytes` bytes, the lines `pitch` bytes apart (signed: negative walks upwards).
struct Nv30Copy {
  uint32_t src_handle = kNv30HandleVram;
  uint32_t dst_handle = kNv30HandleVram;
  uint32_t src_offset = 0;
  uint32_t dst_offset = 0;
  int32_t src_pitch = 0;
  int32_t dst_pitch = 0;
  uint32_t line_bytes = 0;
  uint32_t lines = 0;
};

class Nv30KernelChannel {
 public:
  Nv30KernelChannel() = default;
  Nv30KernelChannel(const Nv30KernelChannel&) = delete;
  Nv30KernelChannel& operator=(const Nv30KernelChannel&) = delete;

  // Creates the objects, starts the channel and binds the three subchannels. BadArgument for a missing service, an unusable channel, a push
  // view other than kNv30PushWords words or a push buffer outside VRAM or above 512 MiB; OutOfMemory when an object or RAMHT entry cannot be
  // placed; whatever the FIFO answers. On failure nothing stays created, bound or started.
  [[nodiscard]] Nv30Status open(const Nv30ChannelSetup& setup);
  // Stops and frees the channel (RAMFC entry zeroed) and removes every object it created. Nothing happens when it is not open.
  void close();

  bool is_open() const { return open_; }
  uint32_t channel() const { return setup_.channel; }
  bool has_gart() const { return gart_instance_ != 0; }
  uint32_t vram_object() const { return vram_instance_; }
  uint32_t gart_object() const { return gart_instance_; }
  uint32_t context() const { return context_; }        // the PGRAPH context image's instance address, 0 for none
  bool push_in_gart() const { return setup_.push_in_gart; }
  // The bytes the push buffer's DMA object covers (VRAM or the aperture): CALL targets lie below it.
  uint64_t push_space_bytes() const;
  // The ring and USERD, for the uAPI's GEM_PUSHBUF (NvMemFifoUapiPushbuf::submit_legacy); valid while open.
  nv_memfifo::NvMemFifoDmaRing* ring() { return ring_.has_value() ? &ring_.value() : nullptr; }
  driver::IRegisterSpace* userd() { return userd_.has_value() ? &userd_.value() : nullptr; }
  uint32_t push_offset() const { return static_cast<uint32_t>(setup_.push_offset); }

  // Method headers (section 10): `data.size()` words to method, method + 4, ... (method) or all to `method` (method_repeat). BadArgument for
  // subchannel >= 8, a method above 0x1ffc or not 4-aligned, no data or more than 2047 words; Timeout when the ring does not drain.
  [[nodiscard]] Nv30Status method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data);
  [[nodiscard]] Nv30Status method_repeat(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data);
  // Executes `bytes` of a push buffer at `offset` in the push buffer's DMA object (VRAM or the aperture) as a subroutine: CALL offset | 2,
  // then a NOP (section 17; the buffer must end with RETURN 0x00020000). BadArgument for a misaligned or empty range or one outside it.
  [[nodiscard]] Nv30Status call(uint64_t offset, uint64_t bytes);
  // Whether call() takes that range (so a submission can test every push before it writes any).
  [[nodiscard]] bool call_reachable(uint64_t offset, uint64_t bytes) const;
  // Waits until `words` contiguous words are free, so that the commands written next (up to that many words) cannot block halfway: a
  // submission either finds room for all of its words or writes none. Timeout when the ring does not drain; BadArgument when not open.
  [[nodiscard]] Nv30Status reserve_words(uint32_t words) { return reserve(words); }
  // Makes everything written so far visible and writes PUT.
  void kick();

  // SET_REFERENCE(next sequence), then kick. `*sequence` gets the value to wait for.
  [[nodiscard]] Nv30Status fence(uint32_t* sequence);
  // Whether USERD +0x48 has reached `sequence`.
  [[nodiscard]] bool fence_done(uint32_t sequence);
  uint32_t last_sequence() const { return sequence_; }
  // Waits for `sequence`. Timeout after `timeout_us`; NoDevice when BAR0 reads all-ones.
  [[nodiscard]] Nv30Status wait(uint32_t sequence, uint64_t timeout_us = kNv30WaitUs);

  // An M2MF copy (not kicked). BadArgument for no lines, no bytes, or a line that falls outside the 32-bit offset range of either side.
  [[nodiscard]] Nv30Status copy(const Nv30Copy& copy);

 private:
  [[nodiscard]] Nv30Status emit(uint32_t header, ArrayView<const uint32_t> data);
  [[nodiscard]] Nv30Status reserve(uint32_t words);
  [[nodiscard]] Nv30Status bind_objects();
  void teardown();

  Nv30ChannelSetup setup_{};
  Optional<nv_memfifo::NvMemFifoDmaRing> ring_;
  Optional<Nv30Userd> userd_;
  uint32_t vram_instance_ = 0;
  uint32_t gart_instance_ = 0;
  bool gart_owned_ = false;       // created here (NV41/NV44); the NV04 table object belongs to the GART
  uint32_t m2mf_instance_ = 0;
  uint32_t blit_instance_ = 0;
  uint32_t context_ = 0;
  uint32_t bound_ = 0;            // bit i: the i-th RAMHT entry of open() was made
  bool software_added_ = false;
  bool started_ = false;
  bool open_ = false;
  uint32_t sequence_ = 0;
};

}  // namespace hardware::nv_nv30
