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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50CopyEngine.hpp"

namespace hardware::nv_nv50 {

// ---- Pushbuffer ----

bool Nv50PushBuffer::emit(uint32_t header, bool count_word, uint32_t count, ArrayView<const uint32_t> data) {
  const uint64_t need = 1 + uint64_t{count_word} + data.size();
  if (failed_ || !room(need)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  words_[used_++] = header;
  if (count_word) words_[used_++] = count;
  for (const uint32_t word : data) words_[used_++] = word;
  return true;
}

namespace {
bool method_ok(uint32_t subchannel, uint32_t method) { return subchannel < 8 && (method & 3) == 0 && method <= 0x1ffc; }
}  // namespace

bool Nv50PushBuffer::increasing(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) {
  const uint64_t count = data.size();
  if (!method_ok(subchannel, method) || count == 0 || count > kMaxCount || method + (count - 1) * 4 > 0x1ffc) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return emit(nv50_method_header(static_cast<uint32_t>(count), subchannel, method), false, 0, data);
}

bool Nv50PushBuffer::single(uint32_t subchannel, uint32_t method, uint32_t value) {
  const uint32_t data[1] = {value};
  return increasing(subchannel, method, ArrayView<const uint32_t>(data, 1));
}

bool Nv50PushBuffer::non_increasing(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) {
  const uint64_t count = data.size();
  if (!method_ok(subchannel, method) || count == 0 || count > kMaxCount) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return emit(nv50_method_header_ni(static_cast<uint32_t>(count), subchannel, method), false, 0, data);
}

bool Nv50PushBuffer::long_non_increasing(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) {
  const uint64_t count = data.size();
  if (!method_ok(subchannel, method) || count == 0 || count > kMaxLongCount) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return emit(0x00030000u | (subchannel << 13) | method, true, static_cast<uint32_t>(count), data);
}

bool Nv50PushBuffer::long_non_increasing_header(uint32_t subchannel, uint32_t method, uint32_t count) {
  if (!method_ok(subchannel, method) || count == 0 || count > kMaxLongCount) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return emit(0x00030000u | (subchannel << 13) | method, true, count, ArrayView<const uint32_t>());
}

// ---- Copy engine ----

const char* nv50_ce_status_name(Nv50CeStatus status) {
  switch (status) {
    case Nv50CeStatus::Ok: return "ok";
    case Nv50CeStatus::InvalidBitfield: return "INVALID_BITFIELD";
    case Nv50CeStatus::BadArgument: return "bad argument";
    case Nv50CeStatus::Overflow: return "pushbuffer full";
  }
  return "?";
}

Nv50CeTileShifts nv50_ce_tile_shifts(uint32_t tile_mode, bool fermi_build) {
  Nv50CeTileShifts s;
  s.x = (tile_mode & 0xf) == 0xe ? 4 : 6;
  s.y = static_cast<uint8_t>(((tile_mode >> 4) & 0xf) + (fermi_build ? 3 : 2));
  s.z = static_cast<uint8_t>((tile_mode >> 8) & 0xf);
  return s;
}

uint32_t nv50_ce_exec(const Nv50CeCopy& copy) {
  uint32_t exec = 0;
  exec |= copy.remap ? ce::kExecRemap : 0;
  exec |= copy.src.linear ? ce::kExecSrcLinear : 0;
  exec |= copy.dst.linear ? ce::kExecDstLinear : 0;
  exec |= copy.query ? ce::kExecQuery : 0;
  exec |= copy.query && copy.short_query ? ce::kExecShortQuery : 0;
  return exec;
}

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;

bool fits(uint32_t value, uint32_t mask) { return (value & ~mask) == 0; }

bool side_ok(const Nv50CeSurface& s) {
  if (s.address >= kAddressLimit) return false;
  if (s.linear) return fits(s.pitch, ce::kPitchMask);
  // Every bit outside its field, of all seven values at once.
  const uint32_t outside = (s.tile_mode & ~ce::kTileModeMask) | (s.xsize & ~ce::kXMask) | (s.ysize & ~ce::kYMask) |
                           (s.zsize & ~ce::kZSizeMask) | (s.zoff & ~ce::kZOffMask) | (s.xoff & ~ce::kXMask) | (s.yoff & ~ce::kYMask);
  return outside == 0;
}

[[nodiscard]] bool emit_tiled(Nv50PushBuffer& push, uint32_t subchannel, uint32_t first, const Nv50CeSurface& s) {
  const uint32_t words[7] = {s.tile_mode, s.xsize, s.ysize, s.zsize, s.zoff, s.xoff, s.yoff};
  return push.increasing(subchannel, first, ArrayView<const uint32_t>(words, 7));
}

}  // namespace

Nv50CeStatus nv50_ce_copy(Nv50PushBuffer& push, uint32_t subchannel, const Nv50CeCopy& copy) {
  if (subchannel > 7 || copy.xcnt == 0 || copy.ycnt == 0) [[unlikely]] return Nv50CeStatus::BadArgument;
  if (!side_ok(copy.src) || !side_ok(copy.dst)) [[unlikely]] return Nv50CeStatus::InvalidBitfield;
  if (!fits(copy.xcnt, ce::kXcntMask) || !fits(copy.ycnt, ce::kYcntMask)) [[unlikely]] return Nv50CeStatus::InvalidBitfield;
  if (copy.remap && !fits(copy.format, ce::kFormatMask)) [[unlikely]] return Nv50CeStatus::InvalidBitfield;
  if (copy.query && copy.query_address >= kAddressLimit) [[unlikely]] return Nv50CeStatus::InvalidBitfield;
  if (copy.query && (copy.query_address & 3) != 0) [[unlikely]] return Nv50CeStatus::BadArgument;
  if (push.overflowed()) [[unlikely]] return Nv50CeStatus::Overflow;
  const uint32_t start = push.size();
  bool ok = copy.src.linear || emit_tiled(push, subchannel, ce::SRC_TILE_MODE, copy.src);
  ok = ok && (copy.dst.linear || emit_tiled(push, subchannel, ce::DST_TILE_MODE, copy.dst));
  // 0x30c-0x320: both addresses and both pitches in one increasing run (a tiled side's pitch is written as 0: the microcode ignores it).
  const uint32_t addresses[6] = {static_cast<uint32_t>(copy.src.address >> 32), static_cast<uint32_t>(copy.src.address),
                                 static_cast<uint32_t>(copy.dst.address >> 32), static_cast<uint32_t>(copy.dst.address),
                                 copy.src.linear ? copy.src.pitch : 0, copy.dst.linear ? copy.dst.pitch : 0};
  const uint32_t counts[2] = {copy.xcnt, copy.ycnt};
  ok = ok && push.increasing(subchannel, ce::SRC_ADDRESS_HIGH, ArrayView<const uint32_t>(addresses, 6)) &&
       push.increasing(subchannel, ce::XCNT, ArrayView<const uint32_t>(counts, 2));
  if (ok && copy.remap) {
    const uint32_t format[3] = {copy.format, copy.const0, copy.const1};
    ok = push.increasing(subchannel, ce::FORMAT, ArrayView<const uint32_t>(format, 3));
  }
  if (ok && copy.query) {
    const uint32_t query[3] = {static_cast<uint32_t>(copy.query_address >> 32), static_cast<uint32_t>(copy.query_address), copy.query_counter};
    ok = push.increasing(subchannel, ce::QUERY_ADDRESS_HIGH, ArrayView<const uint32_t>(query, 3));
  }
  ok = ok && push.single(subchannel, ce::EXEC, nv50_ce_exec(copy));
  if (!ok) [[unlikely]] {
    // Nothing of a copy that does not fit is kept.
    push.truncate(start);
    return Nv50CeStatus::Overflow;
  }
  return Nv50CeStatus::Ok;
}

}  // namespace hardware::nv_nv50
