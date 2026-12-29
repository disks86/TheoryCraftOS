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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50IbRing.hpp"

namespace hardware::nv_nv50 {

namespace {
constexpr uint32_t kWord0Reserved = 0x3;       // address bits 1:0
constexpr uint32_t kWord1Unknown = 1u << 8;    // written 0 (envytools: unknown)
constexpr uint32_t kAddressHighMask = 0xff;

constexpr bool entry_valid(const Nv50IbEntry& e) {
  return (e.address & 3) == 0 && e.address < kNv50IbAddressLimit && e.words != 0 && e.words <= kNv50IbMaxWords &&
         uint64_t{e.words} * 4 <= kNv50IbAddressLimit - e.address;
}
}  // namespace

bool nv50_ib_encode(const Nv50IbEntry& e, uint32_t out[2]) {
  if (out == nullptr || !entry_valid(e)) [[unlikely]] return false;
  out[0] = static_cast<uint32_t>(e.address);
  out[1] = (static_cast<uint32_t>(e.address >> 32) & kAddressHighMask) | (e.not_main ? kNv50IbNotMain : 0u) |
           (e.words << kNv50IbLengthShift) | (e.no_prefetch ? kNv50IbNoPrefetch : 0u);
  return true;
}

Optional<Nv50IbEntry> nv50_ib_decode(uint32_t word0, uint32_t word1) {
  Nv50IbEntry e;
  e.address = (uint64_t{word1 & kAddressHighMask} << 32) | (word0 & ~kWord0Reserved);
  e.words = (word1 >> kNv50IbLengthShift) & kNv50IbMaxWords;
  e.not_main = (word1 & kNv50IbNotMain) != 0;
  e.no_prefetch = (word1 & kNv50IbNoPrefetch) != 0;
  if ((word0 & kWord0Reserved) != 0 || (word1 & kWord1Unknown) != 0 || e.words == 0) [[unlikely]] return {};
  return e;
}

// ---- Ring ----

Nv50IbRing::Nv50IbRing(ArrayView<uint32_t> ring) : ring_(ring) {
  const uint64_t n = ring.size() / kNv50IbEntryWords;
  // A ring whose size is not a whole number of entries, or which the 32-bit IB_PUT could not index, is not used at all.
  entries_ = (ring.size() % kNv50IbEntryWords) == 0 && n >= 2 && n <= 0x80000000ull ? static_cast<uint32_t>(n) : 0;
}

uint32_t Nv50IbRing::free_entries() const {
  if (!valid()) [[unlikely]] return 0;
  return entries_ - 1 - distance(get_, put_);
}

bool Nv50IbRing::push(const Nv50IbEntry& entry) {
  uint32_t words[2];
  if (free_entries() == 0 || !nv50_ib_encode(entry, words)) [[unlikely]] return false;
  ring_[uint64_t{put_} * kNv50IbEntryWords] = words[0];
  ring_[uint64_t{put_} * kNv50IbEntryWords + 1] = words[1];
  put_ = next(put_);
  return true;
}

bool Nv50IbRing::rewind(uint32_t put) {
  if (!valid() || put >= entries_ || distance(published_, put) > distance(published_, put_)) [[unlikely]] return false;
  put_ = put;
  return true;
}

uint32_t Nv50IbRing::publish() {
  if (!valid()) [[unlikely]] return 0;
  if (put_ != published_) {
    // The entries (and the pushbuffer words written before them) reach memory before the USERD write that follows: a full barrier,
    // then a read of the last entry, which drains a write-combining buffer on a BAR1 mapping (10.4).
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t last = put_ == 0 ? entries_ - 1 : put_ - 1;
    (void)__atomic_load_n(&ring_[uint64_t{last} * kNv50IbEntryWords + 1], __ATOMIC_SEQ_CST);
    published_ = put_;
  }
  return published_;
}

bool Nv50IbRing::update_get(uint32_t ib_get) {
  if (!valid() || ib_get >= entries_ || distance(get_, ib_get) > distance(get_, published_)) [[unlikely]] return false;
  get_ = ib_get;
  return true;
}

void Nv50IbRing::reset() { get_ = put_ = published_ = 0; }

// ---- Writer ----

bool Nv50IbWriter::valid() const {
  // The whole pushbuffer (its capacity is not known here, so at least the words written) must lie below 2^40.
  return ring_.valid() && (push_address_ & 3) == 0 && push_address_ < kNv50IbAddressLimit &&
         uint64_t{push_.size()} * 4 <= kNv50IbAddressLimit - push_address_;
}

uint32_t Nv50IbWriter::entries_to_flush() const {
  const uint32_t words = push_.size() > flushed_ ? push_.size() - flushed_ : 0;
  return words / kNv50IbMaxWords + (words % kNv50IbMaxWords != 0);
}

bool Nv50IbWriter::flush() {
  if (!valid() || push_.size() < flushed_) [[unlikely]] return false;
  const uint32_t need = entries_to_flush();
  if (need == 0) return true;
  if (ring_.free_entries() < need) [[unlikely]] return false;
  while (flushed_ < push_.size()) {
    const uint32_t left = push_.size() - flushed_;
    Nv50IbEntry e;
    e.address = push_address_ + uint64_t{flushed_} * 4;
    e.words = left < kNv50IbMaxWords ? left : kNv50IbMaxWords;
    // Cannot fail: room was checked and the range lies inside the pushbuffer, which valid() put below 2^40.
    if (!ring_.push(e)) [[unlikely]] return false;
    flushed_ += e.words;
  }
  return true;
}

bool Nv50IbWriter::reference(uint64_t address, uint32_t words, bool no_prefetch) {
  Nv50IbEntry e;
  e.address = address;
  e.words = words;
  e.not_main = true;
  e.no_prefetch = no_prefetch;
  uint32_t encoded[2];
  if (!valid() || !nv50_ib_encode(e, encoded) || ring_.free_entries() < entries_to_flush() + 1) [[unlikely]] return false;
  if (!flush() || !ring_.push(e)) [[unlikely]] return false;
  return true;
}

bool Nv50IbWriter::rewind(const Mark& mark) {
  if (mark.flushed > mark.push_words || mark.push_words > push_.size() || !ring_.rewind(mark.ring_put)) [[unlikely]] return false;
  push_.truncate(mark.push_words);
  flushed_ = mark.flushed;
  return true;
}

void Nv50IbWriter::restart() {
  push_.clear();
  flushed_ = 0;
}

}  // namespace hardware::nv_nv50
