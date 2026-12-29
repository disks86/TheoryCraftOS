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

// The IB side of a channel's submission (docs/Hardware/Nvidia/NV50Tesla.md 10.4): the 8-byte IB entry, the ring the GPU fetches the
// entries from (IB_GET / IB_PUT in USERD), and a writer that cuts a pushbuffer into main-ring segments around buffers the IB points at
// directly (11.4: index data read from the index buffer itself).
//
// A ring and its writer belong to one submitter (the channel's owner, under its own lock): they hold no shared state, so they are plain
// classes rather than concurrent ones. The device publishes IB_PUT with Nv50Device::kick.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50CopyEngine.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

// IB entry fields (10.4): word 0 bits 31:2 = address bits 31:2; word 1 bits 7:0 = address bits 39:32, bit 9 NOT_MAIN, bits 30:10 the
// length in words, bit 31 no prefetch. Bit 8 is unknown and written 0.
inline constexpr uint32_t kNv50IbNotMain = 1u << 9;
inline constexpr uint32_t kNv50IbLengthShift = 10;
inline constexpr uint32_t kNv50IbMaxWords = 0x1fffff;   // the 21 bits of 30:10
inline constexpr uint32_t kNv50IbNoPrefetch = 1u << 31;
inline constexpr uint64_t kNv50IbAddressLimit = uint64_t{1} << 40;
// nouveau's ring: 0x2000 bytes, 1024 entries, 1023 usable so that PUT never catches GET.
inline constexpr uint32_t kNv50IbNouveauEntries = 1024;
inline constexpr uint32_t kNv50IbEntryWords = 2;

struct Nv50IbEntry {
  uint64_t address = 0;      // channel VM address of the segment, 4-byte aligned, below 2^40
  uint32_t words = 0;        // 1 .. kNv50IbMaxWords (0 would raise DMA_PUSHER IB_EMPTY)
  bool not_main = false;     // not part of the main command ring: MGET (USERD 0x58/0x5c) does not follow it
  bool no_prefetch = false;  // the GPU itself may write the segment
};

// The two words of an entry; false (out untouched) for an entry the GPU would fault on or report as IB_EMPTY.
[[nodiscard]] bool nv50_ib_encode(const Nv50IbEntry& entry, uint32_t out[2]);
// The entry back from its two words (for state dumps and the tests); empty when a reserved bit (word 0 bits 1:0, word 1 bit 8) is set
// or the length is 0.
[[nodiscard]] Optional<Nv50IbEntry> nv50_ib_decode(uint32_t word0, uint32_t word1);

// The IB ring: `ring` is the CPU's view of the entries (two words each; in VRAM through BAR1 or in coherent system memory). GET is what
// the GPU reported last (USERD 0x88), PUT the next entry this ring writes; entries between the published PUT and PUT are written but not
// yet visible to the GPU and can still be dropped (rewind).
class Nv50IbRing {
 public:
  explicit Nv50IbRing(ArrayView<uint32_t> ring);

  // At least two entries and a whole number of them.
  bool valid() const { return entries_ >= 2; }
  uint32_t entries() const { return entries_; }
  uint32_t get() const { return get_; }
  uint32_t put() const { return put_; }
  uint32_t published() const { return published_; }
  // Entries that can still be written: one always stays empty so that PUT never reaches GET.
  uint32_t free_entries() const;
  // Entries published and not yet fetched by the GPU.
  uint32_t pending() const { return distance(get_, published_); }

  // Writes `entry` at PUT and advances PUT. False (nothing written) when the ring is full or the entry is invalid (nv50_ib_encode).
  [[nodiscard]] bool push(const Nv50IbEntry& entry);
  // Drops the entries written after `put` that are not yet published (an all-or-nothing sequence that did not fit). False when `put`
  // is not between the published PUT and the current one.
  [[nodiscard]] bool rewind(uint32_t put);
  // Makes the written entries visible (a full barrier, then a read back of the last entry so that a write-combined BAR1 mapping is
  // drained) and returns the IB_PUT value for USERD 0x8c.
  uint32_t publish();
  // The GPU's IB_GET (USERD 0x88). It only moves forward, up to the published PUT: anything else (a value beyond the ring, or one that
  // went backwards or past what was published) is refused and leaves GET as it was.
  [[nodiscard]] bool update_get(uint32_t ib_get);
  // Start again on an idle ring (after channel creation or recovery, when USERD's GET and PUT are zero).
  void reset();

 private:
  uint32_t distance(uint32_t from, uint32_t to) const { return to >= from ? to - from : entries_ - from + to; }
  uint32_t next(uint32_t index) const { return index + 1 == entries_ ? 0 : index + 1; }

  ArrayView<uint32_t> ring_;
  uint32_t entries_ = 0;
  uint32_t get_ = 0, put_ = 0, published_ = 0;
};

// A pushbuffer in the channel's VM at `push_address` (4-byte aligned) together with the ring: the words written into `push` since the
// last flush become one main-ring IB entry (several when longer than kNv50IbMaxWords), and reference() puts a buffer of its own (an
// index buffer) between two of them.
class Nv50IbWriter {
 public:
  Nv50IbWriter(Nv50PushBuffer& push, uint64_t push_address, Nv50IbRing& ring) : push_(push), push_address_(push_address), ring_(ring) {}

  // A 4-byte aligned pushbuffer address whose words all lie below 2^40, and a valid ring.
  bool valid() const;
  Nv50PushBuffer& push() { return push_; }
  Nv50IbRing& ring() { return ring_; }
  uint32_t flushed_words() const { return flushed_; }
  // IB entries a flush of the words not yet in the ring takes (0 when there are none).
  uint32_t entries_to_flush() const;

  // The pushbuffer words since the last flush as main-ring entries; nothing to do is success. False (ring unchanged) when they do not fit.
  [[nodiscard]] bool flush();
  // flush(), then one NOT_MAIN entry for `words` words at `address`. All or nothing.
  [[nodiscard]] bool reference(uint64_t address, uint32_t words, bool no_prefetch);

  struct Mark {
    uint32_t push_words = 0, ring_put = 0, flushed = 0;
  };
  Mark mark() const { return {push_.size(), ring_.put(), flushed_}; }
  // Back to a mark taken before an all-or-nothing sequence: the pushbuffer, the ring and the flush point. False (nothing changed) when
  // entries after the mark were published meanwhile, since the GPU may already be reading the words they point at.
  [[nodiscard]] bool rewind(const Mark& mark);
  // A fresh pushbuffer once the GPU has executed everything (a fence passed): the words and the flush point start from 0 again.
  void restart();

 private:
  Nv50PushBuffer& push_;
  uint64_t push_address_;
  Nv50IbRing& ring_;
  uint32_t flushed_ = 0;
};

}  // namespace hardware::nv_nv50
