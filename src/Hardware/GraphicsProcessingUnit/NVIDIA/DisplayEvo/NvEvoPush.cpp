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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

NvEvoStatus NvEvoPushBuffer::read_get(uint32_t& words) {
  const uint32_t get = bar0_.read32(user_.offset + 4);
  if (get == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  words = (get & 0xffcu) / 4;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoPushBuffer::reserve(uint32_t words) {
  if (ring_.size() != kNvEvoPushBytes / 4) [[unlikely]] return NvEvoStatus::BadArgument;
  // A command must fit between offset 0 and max (a wrap leaves the whole buffer but one word for the JUMP), and the free-space rule keeps 5
  // words between the write position and GET.
  if (words == 0 || words >= max_ - 5) [[unlikely]] return NvEvoStatus::NoSpace;

  const uint64_t start = time_.now_us();
  NvEvoStatus status = NvEvoStatus::Ok;
  for (;;) {
    uint32_t get = 0;
    status = read_get(get);
    if (status != NvEvoStatus::Ok) [[unlikely]] return status;

    if (cur_ + words >= max_) {
      // Wrap (6.4). With GET at 0, a JUMP now would let PUT reach GET: first make the engine move off 0.
      if (get == 0) {
        if (put_ == 0) {
          status = kick();
          if (status != NvEvoStatus::Ok) [[unlikely]] return status;
        }
        const bool moved = driver::IRegisterSpace::poll(time_, kTimeoutUs, kPollUs, [&] {
          if (read_get(get) != NvEvoStatus::Ok) return true;   // (reported by the read below)
          return get != 0;
        });
        status = read_get(get);
        if (status != NvEvoStatus::Ok) [[unlikely]] return status;
        if (!moved) [[unlikely]] return NvEvoStatus::Timeout;
      }
      ring_[cur_] = nv_evo_jump_header(chip_.push_format, 0);
      cur_ = 0;
      continue;
    }

    // Free space: up to GET (keeping 5 words) when GET is ahead, else up to the end.
    const uint32_t ahead = get > cur_ ? get - cur_ : 0;
    const uint32_t free = get > cur_ ? (ahead > 5 ? ahead - 5 : 0) : max_ - cur_;
    if (free >= words) return NvEvoStatus::Ok;
    if (time_.now_us() - start >= kTimeoutUs) [[unlikely]] return NvEvoStatus::Timeout;
    time_.delay_us(kPollUs);
  }
}

NvEvoStatus NvEvoPushBuffer::method(uint32_t offset, ArrayView<const uint32_t> data, bool noninc) {
  if ((offset & ~nv_evo_method_mask(chip_.push_format)) || data.size() > kNvEvoMaxCount) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(data.size());
  const NvEvoStatus status = reserve(count + 1);
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  ring_[cur_] = nv_evo_method_header(chip_.push_format, offset, count, noninc);
  ring_.subview(cur_ + 1, count).copy_from(data);
  cur_ += count + 1;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoPushBuffer::kick() {
  // The words must reach memory before the engine is told about them.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (memory_ == NvEvoMemory::Vram) {
    bar0_.write32(common::kBar1Flush, 1);
    if (!bar0_.poll32(common::kBar1Flush, common::kBar1FlushBusy, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return NvEvoStatus::Timeout;
  }
  bar0_.write32(user_.offset + 0, cur_ * 4);
  put_ = cur_;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
