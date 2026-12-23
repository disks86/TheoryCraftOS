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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"

namespace hardware::nv_memfifo {

namespace {

using W = NvMemFifoWait;

constexpr uint64_t kTimeoutUs = 2'000'000;   // 6.3: a GET that does not move for 2000 ms is a hung channel
constexpr uint64_t kIntervalUs = 10;

constexpr uint32_t kUserdDmaPut = 0x40;
constexpr uint32_t kUserdDmaGet = 0x44;
constexpr uint32_t kUserdTopLevelGet = 0x58;
constexpr uint32_t kUserdTopLevelGetHi = 0x5c;
constexpr uint32_t kUserdGpGet = 0x88;
constexpr uint32_t kUserdGpPut = 0x8c;
constexpr uint32_t kUsermodeDoorbell = 0x90;

// Waits for progress: `step` returns true when done. Each time `progress` reports a new GET the 2000 ms start again.
template <typename Step>
W wait_for_get(driver::ITimeSource& time, Step&& step) {
  uint64_t start = time.now_us();
  for (;;) {
    bool moved = false;
    if (step(&moved)) return W::Ok;
    const uint64_t now = time.now_us();
    if (moved) {
      start = now;
    } else if (now - start >= kTimeoutUs) [[unlikely]] {
      return step(&moved) ? W::Ok : W::Timeout;   // once more after the time is up, as driver::IRegisterSpace::poll does
    }
    time.delay_us(kIntervalUs);
  }
}

}  // namespace

void nvmf_write_barrier() {
#if defined(__x86_64__)
  __builtin_ia32_sfence();
#elif defined(__aarch64__)
  __asm__ volatile("dmb oshst" ::: "memory");
#elif defined(__riscv)
  __asm__ volatile("fence w, ow" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// ---- NV04-NV4x ----

bool NvMemFifoDmaRing::init() {
  ready_ = false;
  if (!chip_.known() || chip_.gpfifo) [[unlikely]] return false;
  const uint64_t words = ring_.size();
  // The skip area, room for at least one word of commands, and the two words kept back for the wrap JUMP.
  if (words < kSkipWords + 3 || words > 0x40000000u) [[unlikely]] return false;
  // The wrap JUMP carries a 29-bit offset, so the ring must start below 0x20000000 in the DMA object; PUT and GET are 32-bit offsets.
  if ((offset_ & 3) != 0 || offset_ >= 0x20000000u || offset_ + words * 4 > 0x100000000ull) [[unlikely]] return false;
  for (uint32_t i = 0; i < kSkipWords; ++i) ring_[i] = kNvmfNop;
  max_ = static_cast<uint32_t>(words - 2);
  cur_ = put_ = kSkipWords;
  free_ = max_ - cur_;
  ready_ = true;
  return true;
}

Optional<uint32_t> NvMemFifoDmaRing::get_index(uint32_t dma_get) const {
  // The fetcher reports byte offsets in the DMA object; anything outside the ring proper is ignored (10.10).
  if (dma_get < offset_ || (dma_get & 3) != 0) return {};
  const uint32_t index = (dma_get - offset_) >> 2;
  if (index < kSkipWords || index > max_ + 1) return {};
  return index;
}

Optional<uint32_t> NvMemFifoDmaRing::read_get(driver::IRegisterSpace& userd) const { return get_index(userd.read32(kUserdDmaGet)); }

NvMemFifoWait NvMemFifoDmaRing::reserve(driver::IRegisterSpace& userd, driver::ITimeSource& time, uint32_t words) {
  if (!ready_) [[unlikely]] return W::BadArgument;
  if (words == 0 || words > max_ - kSkipWords) [[unlikely]] return W::BadArgument;
  if (free_ >= words) return W::Ok;
  uint32_t last_raw = userd.read32(kUserdDmaGet);
  return wait_for_get(time, [&](bool* moved) {
    const uint32_t raw = userd.read32(kUserdDmaGet);
    *moved = raw != last_raw;
    last_raw = raw;
    const Optional<uint32_t> get = get_index(raw);
    if (!get) return false;   // in a called buffer or in the skip area: look again
    if (*get <= cur_) {
      free_ = max_ - cur_;
      if (free_ >= words) return true;
      // Wrap (10.10). PUT = 32 words while GET is 32 would read as an idle channel with the JUMP never fetched: wait for GET to leave
      // the skip area first, pushing out what is pending so that it moves.
      if (*get == kSkipWords) {
        kick(userd);
        return false;
      }
      // JUMP to the ring start; the fetcher runs on to it, through the NOPs of the skip area, and stops at PUT = 32 words.
      ring_[cur_] = nvmf_nv04_jump(offset_);
      nvmf_write_barrier();
      userd.write32(kUserdDmaPut, offset_ + kSkipWords * 4);
      cur_ = put_ = kSkipWords;
      *moved = true;
    }
    free_ = *get - cur_ - 1;   // GET ahead: never let PUT reach GET
    return free_ >= words;
  });
}

ArrayView<uint32_t> NvMemFifoDmaRing::space() const {
  if (!ready_) [[unlikely]] return {};
  return ring_.subview(Slice(cur_, free_));
}

bool NvMemFifoDmaRing::advance(uint32_t words) {
  if (!ready_ || words > free_) [[unlikely]] return false;
  cur_ += words;
  free_ -= words;
  return true;
}

void NvMemFifoDmaRing::kick(driver::IRegisterSpace& userd) {
  if (!ready_ || put_ == cur_) return;
  nvmf_write_barrier();
  userd.write32(kUserdDmaPut, offset_ + cur_ * 4);
  put_ = cur_;
}

// ---- NV50+ ----

bool NvMemFifoGpfifoRing::init() {
  ready_ = false;
  if (!chip_.known() || !chip_.gpfifo) [[unlikely]] return false;
  if (entries_ < 2 || (entries_ & (entries_ - 1)) != 0) [[unlikely]] return false;
  if (ring_.size() < uint64_t{entries_} * 2) [[unlikely]] return false;
  cur_ = get_ = 0;
  ready_ = true;
  return true;
}

bool NvMemFifoGpfifoRing::update_get(driver::IRegisterSpace& userd) {
  const uint32_t get = userd.read32(kUserdGpGet);
  if (get >= entries_) [[unlikely]] return false;   // a stale or garbage value: keep the last good one
  get_ = get;
  return true;
}

NvMemFifoWait NvMemFifoGpfifoRing::reserve(driver::IRegisterSpace& userd, driver::ITimeSource& time, uint32_t entries) {
  if (!ready_ || entries == 0 || entries > entries_ - 1) [[unlikely]] return W::BadArgument;
  if (free() >= entries) return W::Ok;
  return wait_for_get(time, [&](bool* moved) {
    const uint32_t before = get_;
    (void)update_get(userd);   // a garbage GP_GET keeps the last good one; the wait times out if it never moves
    *moved = get_ != before;
    return free() >= entries;
  });
}

NvMemFifoGpError NvMemFifoGpfifoRing::push(const NvMemFifoGpEntry& entry) {
  if (!ready_) [[unlikely]] return NvMemFifoGpError::NotGpfifo;
  if (free() == 0) [[unlikely]] return NvMemFifoGpError::BadLength;
  uint32_t w0 = 0;
  uint32_t w1 = 0;
  const NvMemFifoGpError error = nvmf_encode_gp_entry(chip_, entry, &w0, &w1);
  if (error != NvMemFifoGpError::None) [[unlikely]] return error;
  ring_[uint64_t{cur_} * 2] = w0;
  ring_[uint64_t{cur_} * 2 + 1] = w1;
  cur_ = (cur_ + 1) & (entries_ - 1);
  return NvMemFifoGpError::None;
}

NvMemFifoWait NvMemFifoGpfifoRing::kick(driver::IRegisterSpace& userd, driver::IRegisterSpace* usermode, Optional<uint32_t> token) {
  if (!ready_) [[unlikely]] return W::BadArgument;
  const bool doorbell = chip_.doorbell != NvMemFifoDoorbell::None;
  if (doorbell && (!token || usermode == nullptr)) [[unlikely]] return W::Unsupported;
  nvmf_write_barrier();
  userd.write32(kUserdGpPut, cur_);
  if (doorbell) {
    (void)userd.read32(kUserdGpPut);   // flushes the BAR1 writes to VRAM before the doorbell (6.5)
    usermode->write32(kUsermodeDoorbell, *token);
  }
  return W::Ok;
}

Optional<uint64_t> nvmf_top_level_get(driver::IRegisterSpace& userd) {
  const uint32_t hi_before = userd.read32(kUserdTopLevelGetHi);
  const uint32_t lo = userd.read32(kUserdTopLevelGet);
  const uint32_t hi = userd.read32(kUserdTopLevelGetHi);
  if ((hi & 0x80000000u) == 0) return {};
  if (hi != hi_before) return {};   // the GPU moved across a 4 GiB step between the reads: ask again later
  return (uint64_t{hi & 0xff} << 32) | lo;
}

Optional<uint32_t> nvmf_progress_value(uint32_t next_gp_index, uint32_t push_word_index) {
  if (push_word_index > 0x7fff || next_gp_index > 0x1ffff) [[unlikely]] return {};
  return (next_gp_index << 15) | push_word_index;
}

}  // namespace hardware::nv_memfifo
