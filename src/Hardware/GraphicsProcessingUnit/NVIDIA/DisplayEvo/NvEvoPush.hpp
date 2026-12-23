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

// EVO and NVDisplay push buffers (docs/Hardware/Nvidia/DisplayEvo.md 6.4 and 10.1): the header word encodings, the writer of a DMA
// channel's 4 KiB ring (free space, the 12-word tail bug, wrap with JUMP, BAR1 flush, PUT), and a decoder that walks a ring from GET to
// PUT the way the engine does (used by the engine model of the tests and to check what a channel was sent).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// Opcodes of bits 31:29.
enum class NvEvoOpcode : uint8_t { Method = 0, Jump = 1, NonIncMethod = 2, SetSubdeviceMask = 3 };

// The byte-offset mask of METHOD_OFFSET (11:2, 13:2 or 15:2) and of JUMP_OFFSET (11:2 on EVO and c37x to c87x, 15:2 from c97x).
constexpr uint32_t nv_evo_method_mask(NvEvoPushFormat format) {
  return format == NvEvoPushFormat::Evo ? 0x0ffcu : format == NvEvoPushFormat::Nvd14 ? 0x3ffcu : 0xfffcu;
}
constexpr uint32_t nv_evo_jump_mask(NvEvoPushFormat format) { return format == NvEvoPushFormat::Nvd16 ? 0xfffcu : 0x0ffcu; }
inline constexpr uint32_t kNvEvoMaxCount = 0x3ff;   // METHOD_COUNT, bits 27:18

constexpr uint32_t nv_evo_method_header(NvEvoPushFormat format, uint32_t method, uint32_t count, bool noninc = false) {
  return (noninc ? 0x40000000u : 0u) | ((count & kNvEvoMaxCount) << 18) | (method & nv_evo_method_mask(format));
}
constexpr uint32_t nv_evo_jump_header(NvEvoPushFormat format, uint32_t byte_offset) { return 0x20000000u | (byte_offset & nv_evo_jump_mask(format)); }
constexpr uint32_t nv_evo_subdevice_header(uint32_t mask) { return 0x60000000u | (mask & 0xfffu); }

// Walks `ring` (the push buffer's words) from byte offset `get` to byte offset `put`, as the engine does, and calls sink(method, data) for
// every method write. Truncated if a command's data runs past PUT; BadCommand for an opcode above 3, a header with reserved bits set, a
// method offset outside the format, a JUMP outside the ring or a ring that never reaches PUT. SET_SUBDEVICE_MASK is accepted and skipped.
template <class Sink>
[[nodiscard]] NvEvoStatus nv_evo_decode_push(NvEvoPushFormat format, ArrayView<const uint32_t> ring, uint32_t get, uint32_t put, Sink&& sink) {
  const uint64_t ring_bytes = ring.size() * 4;
  if ((get & 3u) || (put & 3u) || get >= ring_bytes || put >= ring_bytes) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t method_mask = nv_evo_method_mask(format);
  const uint32_t reserved = ~(0xe0000000u | (kNvEvoMaxCount << 18) | method_mask);
  uint32_t at = get / 4;
  const uint32_t end = put / 4;
  // Every word is consumed at most once between two jumps; a ring that jumps more often than it has words loops for ever.
  uint64_t jumps = 0;
  while (at != end) {
    const uint32_t header = ring[at];
    const uint32_t opcode = header >> 29;
    if (opcode > 3) [[unlikely]] return NvEvoStatus::BadCommand;
    if (opcode == 1) {
      const uint32_t target = header & 0x1fffffffu;
      if ((target & ~nv_evo_jump_mask(format)) || target >= ring_bytes) [[unlikely]] return NvEvoStatus::BadCommand;
      if (++jumps > ring.size()) [[unlikely]] return NvEvoStatus::BadCommand;
      at = target / 4;
      continue;
    }
    if (opcode == 3) {
      if (header & 0x1ffff000u) [[unlikely]] return NvEvoStatus::BadCommand;
      at = at + 1 == ring.size() ? 0 : at + 1;
      continue;
    }
    if (header & reserved) [[unlikely]] return NvEvoStatus::BadCommand;
    const uint32_t count = (header >> 18) & kNvEvoMaxCount;
    const uint32_t method = header & method_mask;
    // The data words must lie before PUT without wrapping (a command never wraps: the writer jumps first).
    const uint32_t avail = end > at ? end - at - 1 : static_cast<uint32_t>(ring.size()) - at - 1;
    if (count > avail) [[unlikely]] return NvEvoStatus::Truncated;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t m = opcode == 2 ? method : method + i * 4;
      if (m > method_mask) [[unlikely]] return NvEvoStatus::BadCommand;
      sink(m, ring[at + 1 + i]);
    }
    at += 1 + count;
    if (at == ring.size()) at = 0;
  }
  return NvEvoStatus::Ok;
}

// The writer of one DMA channel's push buffer. Not synchronized: the channel's owner serializes it.
class NvEvoPushBuffer {
 public:
  // `ring` is the CPU view of the 4 KiB buffer, `user` the channel's user area (PUT at +0, GET at +4), `memory` where the buffer is (VRAM
  // buffers are flushed through BAR1 before PUT moves).
  NvEvoPushBuffer(const NvEvoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvEvoUserArea user, ArrayView<uint32_t> ring,
                  NvEvoMemory memory)
      : chip_(chip), bar0_(bar0), time_(time), user_(user), ring_(ring), memory_(memory), max_(nv_evo_push_usable_words(chip)) {}

  // After a channel start: the writer continues at the PUT the channel was started with (6.3 saved PUT).
  void restart(uint32_t put_bytes) {
    cur_ = (put_bytes & 0xffcu) / 4;
    put_ = cur_;
  }
  // Makes room for `words` words at the write position (6.4): waits for GET, wraps with a JUMP to 0. NoSpace for a request larger than the
  // buffer can ever hold; Timeout after 2 s; DeviceLost if GET reads all-ones; BadArgument if the view is not 4 KiB.
  [[nodiscard]] NvEvoStatus reserve(uint32_t words);
  // One METHOD (or NONINC_METHOD) command with its data: reserve + header + data.
  [[nodiscard]] NvEvoStatus method(uint32_t offset, ArrayView<const uint32_t> data, bool noninc = false);
  [[nodiscard]] NvEvoStatus method(uint32_t offset, uint32_t data) {
    const uint32_t one[1] = {data};
    return method(offset, ArrayView<const uint32_t>(one));
  }
  // Publishes what was written: BAR1 flush for VRAM buffers (write 1 to 0x070000, poll bit 1 clear, 2 s), then PUT.
  [[nodiscard]] NvEvoStatus kick();

  uint32_t cur_words() const { return cur_; }
  uint32_t put_bytes() const { return put_ * 4; }
  uint32_t max_words() const { return max_; }

  static constexpr uint64_t kTimeoutUs = 2'000'000;
  static constexpr uint64_t kPollUs = 10;

 private:
  [[nodiscard]] NvEvoStatus read_get(uint32_t& words);
  const NvEvoChip& chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoUserArea user_;
  ArrayView<uint32_t> ring_;
  NvEvoMemory memory_;
  uint32_t max_;
  uint32_t cur_ = 0;   // write position, words
  uint32_t put_ = 0;   // last PUT written, words
};

}  // namespace hardware::nv_evo
