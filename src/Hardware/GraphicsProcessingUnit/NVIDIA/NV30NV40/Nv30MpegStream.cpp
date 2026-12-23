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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30MpegStream.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;

namespace {

constexpr uint32_t kOpLumaMb = 0x9u << 28;
constexpr uint32_t kOpChromaMb = 0x8u << 28;
constexpr uint32_t kOpMbCoords = 0xau << 28;
constexpr uint32_t kOpLumaMv = 0xdu << 28;
constexpr uint32_t kOpChromaMv = 0xcu << 28;
constexpr uint32_t kOpMvCoords = 0xeu << 28;
constexpr uint32_t kCoordMax = 0x7ff;   // 11-bit X and Y fields
constexpr uint32_t kMaxCommandWords = 20;   // inter, both directions, two vectors: 4 + 4 MV pairs and two MB pairs

constexpr uint32_t coords(uint32_t x, uint32_t y) { return (x & kCoordMax) | (y & kCoordMax) << 12; }

// Arithmetic shift right by one of a signed value (halving rounding down), and halving rounding up, without relying on the
// implementation-defined shift of negative values.
constexpr int32_t half_down(int32_t v) { return v >= 0 ? v / 2 : -((-v + 1) / 2); }
constexpr int32_t half_up(int32_t v) { return v >= 0 ? (v + 1) / 2 : -((-v) / 2); }
constexpr int32_t clamp(int32_t v, int32_t low, int32_t high) { return v < low ? low : (v > high ? high : v); }

bool put_le32(ByteView data, uint32_t at, uint32_t value) {
  if (at > data.size() || data.size() - at < 4) [[unlikely]] return false;
  data[at] = static_cast<uint8_t>(value);
  data[at + 1] = static_cast<uint8_t>(value >> 8);
  data[at + 2] = static_cast<uint8_t>(value >> 16);
  data[at + 3] = static_cast<uint8_t>(value >> 24);
  return true;
}

Nv30Status push_group(mf::NvMemFifoPushWriter& push, uint32_t subchannel, const uint32_t (*pairs)[2], uint32_t count) {
  const uint64_t start = push.size();
  for (uint32_t i = 0; i < count; ++i) {
    if (!push.method(subchannel, pairs[i][0], pairs[i][1])) [[unlikely]] {
      (void)push.rewind(start);
      return Nv30Status::OutOfMemory;
    }
  }
  return Nv30Status::Ok;
}

}  // namespace

// ---- Methods ----

Nv30Status nv30_mpeg_push_setup(mf::NvMemFifoPushWriter& push, uint32_t subchannel, const Nv30MpegObjectSetup& s) {
  if (subchannel > 7 || s.pitch == 0 || (s.pitch & 31) != 0 || s.pitch >= 0x2000 || s.width == 0 || s.width > 0xffff || s.height == 0 ||
      s.height > 0xffff) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint32_t pairs[][2] = {
      {kNv30MpegMethodObject, s.object},
      {kNv30MpegMethodDmaCmd, s.dma_command},
      {kNv30MpegMethodDmaData, s.dma_data},
      {kNv30MpegMethodDmaImage, s.dma_image},
      {kNv30MpegMethodPitch, s.pitch | 0x10000u},
      {kNv30MpegMethodSize, s.height << 16 | s.width},
      {kNv30MpegMethodFormat, 0},
      {kNv30MpegMethodMode, s.idct ? 1u : 0u},
  };
  return push_group(push, subchannel, pairs, 8);
}

Nv30Status nv30_mpeg_push_surface(mf::NvMemFifoPushWriter& push, uint32_t subchannel, uint32_t surface, uint32_t luma, uint32_t chroma) {
  if (subchannel > 7 || surface >= kNv30MpegSurfaces) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t pairs[][2] = {{kNv30MpegMethodImageY + 8 * surface, luma}, {kNv30MpegMethodImageC + 8 * surface, chroma}};
  return push_group(push, subchannel, pairs, 2);
}

Nv30Status nv30_mpeg_push_execute(mf::NvMemFifoPushWriter& push, uint32_t subchannel, uint32_t command_offset, uint32_t command_bytes,
                                  uint32_t data_offset, uint32_t data_bytes) {
  if (subchannel > 7 || command_bytes == 0 || (command_bytes & 3) != 0 || (command_offset & 3) != 0 || (data_offset & 3) != 0) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint32_t pairs[][2] = {{kNv30MpegMethodCmdOffset, command_offset},
                               {kNv30MpegMethodCmdSize, command_bytes},
                               {kNv30MpegMethodDataOffset, data_offset},
                               {kNv30MpegMethodDataSize, data_bytes},
                               {kNv30MpegMethodExec, 1}};
  return push_group(push, subchannel, pairs, 5);
}

// ---- Encoder ----

bool Nv30MpegStream::begin_batch() {
  if (commands_.size() - command_words_ < 2) [[unlikely]] return false;
  commands_[command_words_] = kNv30MpegCmdDataSetupAbsolute;
  commands_[command_words_ + 1] = data_bytes_ / 4;
  command_words_ += 2;
  return true;
}

bool Nv30MpegStream::sync() {
  if (commands_.size() == command_words_) [[unlikely]] return false;
  commands_[command_words_++] = kNv30MpegCmdSyncInterrupt;
  return true;
}

Nv30Status Nv30MpegStream::macroblock(const Nv30MpegPicture& p, const Nv30MpegMacroblock& mb) {
  // ---- Ranges ----
  const bool sizes_ok = p.width >= 16 && p.width <= kCoordMax && (p.width & 15) == 0 && p.height >= 16 && p.height <= kCoordMax &&
                        (p.height & 15) == 0;
  const bool surfaces_ok = p.surface < kNv30MpegSurfaces && p.past < kNv30MpegSurfaces && p.future < kNv30MpegSurfaces;
  const uint32_t field_rows = p.frame_picture ? p.height / 16 : p.height / 32;
  const bool position_ok = mb.mb_x < p.width / 16 && mb.mb_y < field_rows;
  if (!sizes_ok || !surfaces_ok || !position_ok || mb.cbp > 0x3f || mb.blocks.size() < kNv30MpegMacroblockValues) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  // The vector forms of step 4.
  uint32_t vector_count = 0;
  uint32_t mv_flags = 0;
  bool field_select = false;
  if (!mb.intra) {
    if (!mb.forward && !mb.backward) [[unlikely]] return Nv30Status::BadArgument;
    if (p.frame_picture) {
      switch (mb.motion) {
        case Nv30MpegMotion::Frame: vector_count = 1; mv_flags = kNv30MpegMvHalfMacroblock | kNv30MpegMvFramePrediction; break;
        case Nv30MpegMotion::Field:
        case Nv30MpegMotion::DualPrime: vector_count = 2; mv_flags = kNv30MpegMvTwoVectors; field_select = true; break;
        case Nv30MpegMotion::Mc16x8: return Nv30Status::BadArgument;
      }
    } else {
      switch (mb.motion) {
        case Nv30MpegMotion::Field: vector_count = 1; mv_flags = kNv30MpegMvHalfMacroblock; field_select = true; break;
        case Nv30MpegMotion::Mc16x8:
          vector_count = 2;
          mv_flags = kNv30MpegMvTwoVectors | kNv30MpegMvHalfMacroblock;
          field_select = true;
          break;
        case Nv30MpegMotion::Frame:
        case Nv30MpegMotion::DualPrime: return Nv30Status::BadArgument;
      }
    }
  }

  // ---- Data (step 5): count first, so that a call that does not fit writes nothing ----
  const uint32_t cbp = mb.cbp;
  uint32_t data_bytes = 0;
  for (uint32_t block = 0; block < 6; ++block) {
    const bool coded = (cbp & (0x20u >> block)) != 0;
    if (p.idct) {
      uint32_t nonzero = 0;
      if (coded) {
        for (int16_t v : mb.blocks.subview(block * kNv30MpegBlockValues, kNv30MpegBlockValues)) nonzero += v != 0;
      }
      const bool present = coded || mb.intra;
      data_bytes += present ? 4 * (nonzero != 0 ? nonzero : 1) : 0;
    } else {
      data_bytes += (coded || mb.intra) ? 2 * kNv30MpegBlockValues : 0;
    }
  }

  // ---- Commands (steps 2-4) ----
  uint32_t words[kMaxCommandWords] = {};
  uint32_t n = 0;
  const bool field_inter = !p.frame_picture && !mb.intra;
  const uint32_t x = mb.mb_x * 16;
  const uint32_t luma_y = mb.mb_y * 16 * (field_inter ? 2 : 1);
  const uint32_t chroma_y = mb.mb_y * 8 * (field_inter ? 2 : 1);
  const uint32_t header_cbp = mb.intra ? 0x3fu : cbp;
  uint32_t base = kNv30MpegMbSingleRun | p.surface << 20;
  base |= (mb.mb_x & 1u) == 0 ? kNv30MpegMbEvenColumn : 0u;
  base |= p.frame_picture ? kNv30MpegMbFramePicture : 0u;
  base |= !p.frame_picture && p.bottom_field ? kNv30MpegMbBottomField : 0u;
  const uint32_t luma_header = kOpLumaMb | base | (mb.field_dct ? kNv30MpegMbFieldDct : 0u) | (header_cbp >> 2) << 24;
  const uint32_t chroma_header = kOpChromaMb | base | (header_cbp & 3u) << 26;

  // Motion-vector headers of one plane (forward vectors first, then backward).
  auto vectors = [&](bool chroma) {
    const int32_t plane_height = static_cast<int32_t>(chroma ? p.height / 2 : p.height);
    const int32_t bx = static_cast<int32_t>(x);
    const int32_t by = static_cast<int32_t>(chroma ? chroma_y : luma_y);
    const bool two = vector_count == 2;
    for (uint32_t direction = 0; direction < 2; ++direction) {
      if (!(direction == 0 ? mb.forward : mb.backward)) continue;
      const uint32_t reference = direction == 0 ? p.past : p.future;
      for (uint32_t i = 0; i < vector_count; ++i) {
        const Nv30MpegVector& v = mb.vectors[i][direction];
        int32_t mx = v.x;
        int32_t my = two ? half_down(v.y) : v.y;
        if (chroma) {
          mx = half_up(mx);
          my = half_up(my);
        }
        uint32_t header = (chroma ? kOpChromaMv : kOpLumaMv) | mv_flags | reference << 20;
        header |= field_select && v.bottom ? kNv30MpegMvBottomField : 0u;
        header |= i == 1 ? kNv30MpegMvSecond : 0u;
        header |= direction == 1 ? kNv30MpegMvBackward : 0u;
        header |= (my & 1) != 0 ? kNv30MpegMvHalfPelY : 0u;
        header |= (mx & 1) != 0 ? kNv30MpegMvHalfPelX : 0u;
        const int32_t sx = bx + (chroma ? (mx & ~1) : half_down(mx));
        const int32_t sy = by + (two ? (my & ~1) : half_down(my));
        words[n++] = header;
        words[n++] = kOpMvCoords | coords(static_cast<uint32_t>(clamp(sx, 0, static_cast<int32_t>(p.width) - 1)),
                                           static_cast<uint32_t>(clamp(sy, 0, plane_height - 1)));
      }
    }
  };
  if (!mb.intra) vectors(false);
  words[n++] = luma_header;
  words[n++] = kOpMbCoords | coords(x, luma_y);
  if (!mb.intra) vectors(true);
  words[n++] = chroma_header;
  words[n++] = kOpMbCoords | coords(x, chroma_y);

  if (commands_.size() - command_words_ < n || data_.size() - data_bytes_ < data_bytes) [[unlikely]] return Nv30Status::OutOfMemory;

  // ---- Write ----
  for (uint32_t i = 0; i < n; ++i) commands_[command_words_ + i] = words[i];
  uint32_t at = data_bytes_;
  for (uint32_t block = 0; block < 6; ++block) {
    const bool coded = (cbp & (0x20u >> block)) != 0;
    const ArrayView<const int16_t> values = mb.blocks.subview(block * kNv30MpegBlockValues, kNv30MpegBlockValues);
    if (p.idct) {
      if (!coded && !mb.intra) continue;
      // One word per non-zero coefficient, coefficient << 16 | raster index * 2, bit 0 on the last; an empty block is the word 1.
      uint32_t last = kNv30MpegBlockValues;
      for (uint32_t i = 0; coded && i < kNv30MpegBlockValues; ++i) last = values[i] != 0 ? i : last;
      if (last == kNv30MpegBlockValues) {
        (void)put_le32(data_, at, 1);
        at += 4;
        continue;
      }
      for (uint32_t i = 0; i <= last; ++i) {
        if (values[i] == 0) continue;
        const uint32_t word = uint32_t{static_cast<uint16_t>(values[i])} << 16 | i * 2 | (i == last ? 1u : 0u);
        (void)put_le32(data_, at, word);
        at += 4;
      }
    } else {
      if (!coded && !mb.intra) continue;
      for (uint32_t i = 0; i < kNv30MpegBlockValues; ++i) {
        const uint16_t v = coded ? static_cast<uint16_t>(values[i]) : 0;
        data_[at] = static_cast<uint8_t>(v);
        data_[at + 1] = static_cast<uint8_t>(v >> 8);
        at += 2;
      }
    }
  }
  command_words_ += n;
  data_bytes_ = at;
  return Nv30Status::Ok;
}

// ---- Validator ----

bool nv30_mpeg_check_commands(ArrayView<const uint32_t> words, const Nv30MpegCheckLimits& limits, Nv30MpegCheck* out) {
  Nv30MpegCheck r;
  enum class Expect : uint8_t { Any, LumaMbCoords, ChromaMbCoords, LumaMvCoords, ChromaMvCoords };
  Expect expect = Expect::Any;
  const uint64_t count = words.size();
  auto fail = [&](Nv30MpegCheckError error, uint64_t at) {
    r.error = error;
    r.word = static_cast<uint32_t>(at);
    *out = r;
    return false;
  };
  for (uint64_t i = 0; i < count; ++i) {
    const uint32_t w = words[i];
    const uint32_t op = w >> 28;
    if (expect != Expect::Any) {
      const bool mb = expect == Expect::LumaMbCoords || expect == Expect::ChromaMbCoords;
      if (op != (mb ? 0xau : 0xeu)) [[unlikely]] return fail(Nv30MpegCheckError::MissingCoords, i);
      if ((w & 0x0f800800u) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
      const uint32_t cx = w & kCoordMax;
      const uint32_t cy = (w >> 12) & kCoordMax;
      const bool chroma = expect == Expect::ChromaMbCoords || expect == Expect::ChromaMvCoords;
      const uint32_t plane_height = chroma ? limits.height / 2 : limits.height;
      if (cx >= limits.width || cy >= plane_height) [[unlikely]] return fail(Nv30MpegCheckError::OutsidePicture, i);
      expect = Expect::Any;
      continue;
    }
    switch (op) {
      case 0x1:   // NOP
        if ((w & 0x0fffffffu) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        break;
      case 0x2:   // SURFACE: every bit is a field
        break;
      case 0x3: {
        const uint32_t sub = (w >> 24) & 0xfu;
        const uint32_t reserved = sub == 0 ? 0x00800800u : sub == 1 ? 0x00ffff80u : 0x00ffffeeu;
        if (sub > 2) [[unlikely]] return fail(Nv30MpegCheckError::ReservedOpcode, i);
        if ((w & reserved) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        break;
      }
      case 0x4:   // IQ_SETUP
        if ((w & 0x0fff8001u) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        break;
      case 0x5:   // IQ_MATRIX and 16 words
        if ((w & 0x0ffffffeu) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        if (count - 1 - i < 16) [[unlikely]] return fail(Nv30MpegCheckError::Truncated, i);
        i += 16;
        break;
      case 0x6:   // BLOCK_DATA: type 2 does not exist
        if ((w & 0x0f0000fcu) != 0 || (w & 3u) == 2) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        break;
      case 0x7: {
        const uint32_t sub = (w >> 24) & 0xfu;
        if (sub > 2) [[unlikely]] return fail(Nv30MpegCheckError::ReservedOpcode, i);
        if (sub == 0) {   // SYNC
          if ((w & 0x00fffffeu) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
          break;
        }
        if (sub == 2 && (w & 0x00ffff3fu) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        if (i + 1 >= count) [[unlikely]] return fail(Nv30MpegCheckError::Truncated, i);
        ++i;
        if (sub == 2 && words[i] >= limits.data_words) [[unlikely]] return fail(Nv30MpegCheckError::OutsidePicture, i);
        break;
      }
      case 0x8:
      case 0x9: {
        // Bits 14:0 and 18 are no field; chroma has no field-DCT bit and its CBP is bits 27:26.
        const uint32_t reserved = op == 0x9 ? 0x00047fffu : 0x03847fffu;
        if ((w & reserved) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        if (i + 1 >= count) [[unlikely]] return fail(Nv30MpegCheckError::Truncated, i);
        expect = op == 0x9 ? Expect::LumaMbCoords : Expect::ChromaMbCoords;
        ++r.macroblock_headers;
        break;
      }
      case 0xc:
      case 0xd:
        if ((w & 0x0004ffffu) != 0) [[unlikely]] return fail(Nv30MpegCheckError::ReservedBits, i);
        if (i + 1 >= count) [[unlikely]] return fail(Nv30MpegCheckError::Truncated, i);
        expect = op == 0xd ? Expect::LumaMvCoords : Expect::ChromaMvCoords;
        ++r.vector_headers;
        break;
      case 0xa:
      case 0xe: return fail(Nv30MpegCheckError::StrayCoords, i);
      default: return fail(Nv30MpegCheckError::ReservedOpcode, i);   // 0x0, 0xb, 0xf
    }
  }
  *out = r;
  return true;
}

}  // namespace hardware::nv_nv30
