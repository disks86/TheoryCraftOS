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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300CsChecker.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Layout.hpp"

namespace hardware::amd_r300 {

namespace {

using amd_radeon::CsError;
using amd_radeon::CsPacket;
using amd_radeon::CsPacketType;

// Registers of 17.2 / 17.3.
namespace r {
inline constexpr uint32_t kSrcPitchOffset = 0x1428, kDstPitchOffset = 0x142C;
inline constexpr uint32_t kCrtcGuiTrigVline = 0x0218, kCrtc2GuiTrigVline = 0x0318;
inline constexpr uint32_t kD1ModeVlineStartEnd = 0x6538, kD2ModeVlineStartEnd = 0x6D38;
inline constexpr uint32_t kWaitUntil = 0x1720, kWaitVlineBits = 0xEu, kWaitCrtcSelect = 1u << 31;
inline constexpr uint32_t kVapVfCntl = 0x2084, kVapAltNumVertices = 0x2088, kVapVtxSize = 0x20B4, kVapVfMaxVtxIndx = 0x2134;
inline constexpr uint32_t kGbZPeqConfig = 0x4028;
inline constexpr uint32_t kTxEnable = 0x4104;
inline constexpr uint32_t kTxFilter0 = 0x4400, kTxFormat0 = 0x4480, kTxFormat1 = 0x44C0, kTxFormat2 = 0x4500, kTxOffset = 0x4540;
inline constexpr uint32_t kScHyperz = 0x43A4, kScScissorsBr = 0x43E4;
inline constexpr uint32_t kFgZbregDest = 0x4BE8;
inline constexpr uint32_t kRb3dCctl = 0x4E00, kRb3dBlendCntl = 0x4E04, kRb3dColorChannelMask = 0x4E0C;
inline constexpr uint32_t kRb3dColorOffset0 = 0x4E28, kRb3dColorPitch0 = 0x4E38;
inline constexpr uint32_t kRb3dAaresolveOffset = 0x4E80, kRb3dAaresolvePitch = 0x4E84, kRb3dAaresolveCtl = 0x4E88;
inline constexpr uint32_t kZbCntl = 0x4F00, kZbFormat = 0x4F10, kZbBwCntl = 0x4F1C, kZbDepthOffset = 0x4F20, kZbDepthPitch = 0x4F24;
inline constexpr uint32_t kZbZmaskOffset = 0x4F30, kZbZmaskPitch = 0x4F34, kZbHizOffset = 0x4F44, kZbHizPitch = 0x4F54;
inline constexpr uint32_t kZbZpassAddr = 0x4F5C;
inline constexpr uint32_t kVapIndexPort = 0x2040;
}  // namespace r

constexpr uint32_t kHandled[] = {
    r::kSrcPitchOffset, r::kDstPitchOffset, r::kCrtcGuiTrigVline, r::kD1ModeVlineStartEnd, r::kVapVfCntl, r::kVapAltNumVertices,
    r::kVapVtxSize, r::kVapVfMaxVtxIndx, r::kGbZPeqConfig, r::kTxEnable, r::kScHyperz, r::kScScissorsBr, r::kFgZbregDest,
    r::kRb3dCctl, r::kRb3dBlendCntl, r::kRb3dColorChannelMask, r::kRb3dColorOffset0, r::kRb3dColorOffset0 + 4, r::kRb3dColorOffset0 + 8,
    r::kRb3dColorOffset0 + 12, r::kRb3dColorPitch0, r::kRb3dColorPitch0 + 4, r::kRb3dColorPitch0 + 8, r::kRb3dColorPitch0 + 12,
    r::kRb3dAaresolveOffset, r::kRb3dAaresolvePitch, r::kRb3dAaresolveCtl, r::kZbCntl, r::kZbFormat, r::kZbBwCntl, r::kZbDepthOffset,
    r::kZbDepthPitch, r::kZbZmaskOffset, r::kZbZmaskPitch, r::kZbHizOffset, r::kZbHizPitch, r::kZbZpassAddr,
};

CsCheckResult fail(CsCheckError error, uint32_t word, uint32_t reg = 0) {
  CsCheckResult result;
  result.error = error;
  result.word = word;
  result.reg = reg;
  return result;
}
constexpr CsCheckResult kOk{};

// Which bank of 16 registers 0x40 apart `reg` falls in, from `base`; false outside.
bool in_bank(uint32_t reg, uint32_t base, uint32_t* unit) {
  const uint32_t delta = reg - base;
  if (delta >= 0x40 || (delta & 3) != 0) return false;
  *unit = delta >> 2;
  return true;
}

// The pitch-register tiling bits (18:16) and the TX_OFFSET tiling bits (4:2) of a buffer's GEM tiling flags.
uint32_t pitch_tiling(uint32_t tiling) {
  uint32_t bits = (tiling & gem_tiling::kMacro) ? 1u << 16 : 0u;
  if (tiling & gem_tiling::kMicroSquare) bits |= 2u << 17;
  else if (tiling & gem_tiling::kMicro) bits |= 1u << 17;
  return bits;
}
uint32_t texture_tiling(uint32_t tiling) {
  uint32_t bits = (tiling & gem_tiling::kMacro) ? 1u << 2 : 0u;
  if (tiling & gem_tiling::kMicroSquare) bits |= 2u << 3;
  else if (tiling & gem_tiling::kMicro) bits |= 1u << 3;
  return bits;
}

// `offset + bytes` fits in a buffer of `size` bytes.
bool fits(uint64_t offset, uint64_t bytes, uint64_t size) { return offset <= size && bytes <= size - offset; }

}  // namespace

struct AmdR300CsChecker::Context {
  ArrayView<uint32_t> ib;
  amd_radeon::AmdRadeonCsCursor cursor;
  ArrayView<const uint32_t> relocs;
  ArrayView<const CsBuffer> buffers;
  const CsCheckOptions& options;
};

const char* cs_check_error_name(CsCheckError error) {
  switch (error) {
    case CsCheckError::Ok: return "ok";
    case CsCheckError::BadPacket: return "bad packet";
    case CsCheckError::RegisterAboveLimit: return "register above the whitelist limit";
    case CsCheckError::ForbiddenRegister: return "forbidden register";
    case CsCheckError::MissingRelocation: return "missing relocation";
    case CsCheckError::NoBuffer: return "relocation without a buffer";
    case CsCheckError::AddressOverflow: return "relocated address overflows";
    case CsCheckError::BadValue: return "bad value";
    case CsCheckError::NotOwner: return "HyperZ or CMASK without ownership";
    case CsCheckError::BadOpcode: return "forbidden packet";
    case CsCheckError::BadDraw: return "bad draw";
    case CsCheckError::BufferTooSmall: return "buffer too small";
    case CsCheckError::BadVline: return "bad vertical-line wait";
  }
  return "?";
}

amd_radeon::CsError cs_check_errno_class(CsCheckError error) {
  if (error == CsCheckError::Ok) return CsError::Ok;
  return error == CsCheckError::NoBuffer ? CsError::NotFound : CsError::Invalid;
}

ArrayView<const uint32_t> AmdR300CsChecker::handled_registers() {
  return ArrayView<const uint32_t>(kHandled, sizeof(kHandled) / sizeof(kHandled[0]));
}

CsCheckResult AmdR300CsChecker::check(ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, ArrayView<const CsBuffer> buffers,
                                      const CsCheckOptions& options) {
  track_ = CsTrack();
  Context context{ib, amd_radeon::AmdRadeonCsCursor(ArrayView<const uint32_t>(ib.data(), ib.size()), false), relocs, buffers, options};
  const SafeBitmap bitmap = safe_bitmap(chip_.safe_list());
  while (!context.cursor.at_end()) {
    const uint32_t start = context.cursor.index();
    CsPacket packet;
    if (context.cursor.next(&packet) != CsError::Ok) [[unlikely]] return fail(CsCheckError::BadPacket, start);
    if (packet.type == CsPacketType::Filler) continue;
    if (packet.type == CsPacketType::Command) {
      const CsCheckResult result = packet3(context, packet);
      if (!result.ok()) [[unlikely]] return result;
      continue;
    }
    // Type 0: every word goes to the next register, or all to one register.
    const bool vline_register = packet.reg == (chip_.avivo() ? r::kD1ModeVlineStartEnd : r::kCrtcGuiTrigVline);
    if (vline_register) {
      const CsCheckResult result = vline(context, packet);
      if (!result.ok()) [[unlikely]] return result;
      continue;
    }
    for (uint32_t i = 0; i <= packet.count; ++i) {
      const uint32_t reg = packet.one_register ? packet.reg : packet.reg + i * 4;
      const uint32_t word = packet.index + 1 + i;
      if (reg > bitmap.limit) [[unlikely]] return fail(CsCheckError::RegisterAboveLimit, word, reg);
      if (register_is_safe(chip_.safe_list(), reg)) continue;
      const CsCheckResult result = register_write(context, reg, word);
      if (!result.ok()) [[unlikely]] return result;
    }
  }
  return kOk;
}

CsCheckResult AmdR300CsChecker::relocate(Context& context, uint32_t word, int32_t* buffer, const CsBuffer** out) {
  amd_radeon::CsRelocRef reference;
  if (context.cursor.relocation(context.relocs, false, &reference) != CsError::Ok) [[unlikely]] {
    return fail(CsCheckError::MissingRelocation, word);
  }
  if (reference.entry >= context.buffers.size() || !context.buffers[reference.entry].present) [[unlikely]] {
    return fail(CsCheckError::NoBuffer, word);
  }
  *buffer = static_cast<int32_t>(reference.entry);
  *out = &context.buffers[reference.entry];
  return kOk;
}

CsCheckResult AmdR300CsChecker::register_write(Context& context, uint32_t reg, uint32_t word) {
  uint32_t& value = context.ib[word];
  const bool keep = context.options.keep_tiling;
  uint32_t unit = 0;

  // Adds the GPU address of the following relocation to `value`. `low_bits` are kept apart from the addition (TX_OFFSET).
  auto add_address = [&](int32_t* buffer, uint32_t keep_low, uint32_t or_bits, const CsBuffer** placed) -> CsCheckResult {
    const CsBuffer* target = nullptr;
    CsCheckResult result = relocate(context, word, buffer, &target);
    if (!result.ok()) [[unlikely]] return result;
    const uint64_t sum = uint64_t{value & ~keep_low} + target->gpu_address;
    if (sum > 0xFFFFFFFFull) [[unlikely]] return fail(CsCheckError::AddressOverflow, word, reg);
    value = static_cast<uint32_t>(sum) | (value & keep_low) | or_bits;
    if (placed) *placed = target;
    return kOk;
  };

  switch (reg) {
    case r::kVapVfCntl: track_.vf_cntl = value; return kOk;
    case r::kVapVtxSize: track_.vtx_size = value & 0x7Fu; return kOk;
    case r::kVapVfMaxVtxIndx: track_.max_index = value & 0xFFFFFFu; return kOk;
    case r::kVapAltNumVertices:
      if (!chip_.r500_group()) [[unlikely]] return fail(CsCheckError::ForbiddenRegister, word, reg);
      track_.alt_num_vertices = value & 0xFFFFFFu;
      return kOk;
    case r::kScScissorsBr: {
      const uint32_t y = ((value >> 13) & 0x1FFFu) + 1;
      const uint32_t offset = chip_.scissor_offset();
      track_.max_y = y > offset ? y - offset : 0u;
      return kOk;
    }
    case r::kRb3dCctl:
      if ((value & (1u << 10)) != 0 && !context.options.cmask_owner) [[unlikely]] return fail(CsCheckError::NotOwner, word, reg);
      track_.color_count = ((value >> 5) & 3u) + 1;
      return kOk;
    case r::kRb3dBlendCntl: track_.blend_cntl = value; return kOk;
    case r::kRb3dColorChannelMask: track_.color_channel_mask = value; return kOk;
    case r::kZbCntl: track_.z_enabled = (value & 2u) != 0; return kOk;
    case r::kZbFormat: {
      const uint32_t format = value & 0xFu;
      if (format > 2) [[unlikely]] return fail(CsCheckError::BadValue, word, reg);
      track_.z_cpp = format == 2 ? 4u : 2u;
      return kOk;
    }
    case r::kZbDepthOffset:
      track_.depth.offset = value;
      return add_address(&track_.depth.buffer, 0, 0, nullptr);
    case r::kZbDepthPitch:
    case r::kRb3dColorPitch0:
    case r::kRb3dColorPitch0 + 4:
    case r::kRb3dColorPitch0 + 8:
    case r::kRb3dColorPitch0 + 12: {
      const bool depth = reg == r::kZbDepthPitch;
      CsTrack::Color& target = depth ? track_.depth : track_.color[(reg - r::kRb3dColorPitch0) >> 2];
      if (depth) {
        target.pitch = value & 0x3FFCu;
      } else {
        const uint32_t format = (value >> 21) & 0xFu;
        if (!color_format_supported(chip_, format)) [[unlikely]] return fail(CsCheckError::BadValue, word, reg);
        target.pitch = value & 0x3FFEu;
        target.cpp = color_bytes_per_pixel(format);
      }
      if (keep) return kOk;   // user space supplies the tiling bits; no relocation
      int32_t ignored = CsTrack::kNone;
      const CsBuffer* placed = nullptr;
      CsCheckResult result = relocate(context, word, &ignored, &placed);
      if (!result.ok()) [[unlikely]] return result;
      value = (value & ~(7u << 16)) | pitch_tiling(placed->tiling);
      return kOk;
    }
    case r::kRb3dAaresolveOffset:
      track_.resolve.offset = value;
      return add_address(&track_.resolve.buffer, 0, 0, nullptr);
    case r::kRb3dAaresolvePitch: track_.resolve_pitch = value & 0x3FFEu; return kOk;
    case r::kRb3dAaresolveCtl: track_.resolve_ctl = value; return kOk;
    case r::kZbZpassAddr: {
      int32_t ignored = CsTrack::kNone;
      return add_address(&ignored, 0, 0, nullptr);
    }
    case r::kTxEnable: track_.tx_enable = value & 0xFFFFu; return kOk;
    case r::kScHyperz:
      if (!context.options.hyperz_owner) value &= ~1u;   // silently cleared for a non-owner
      return kOk;
    case r::kZbBwCntl:
      if ((value & 0x1Du) != 0 && !context.options.hyperz_owner) [[unlikely]] return fail(CsCheckError::NotOwner, word, reg);
      track_.zb_clear_whole_lines = (value & (1u << 5)) != 0;
      return kOk;
    case r::kGbZPeqConfig:
      if (!chip_.at_least(Family::RV350)) [[unlikely]] return fail(CsCheckError::ForbiddenRegister, word, reg);
      [[fallthrough]];
    case r::kZbZmaskOffset:
    case r::kZbZmaskPitch:
    case r::kZbHizOffset:
    case r::kZbHizPitch:
      if (value != 0 && !context.options.hyperz_owner) [[unlikely]] return fail(CsCheckError::NotOwner, word, reg);
      return kOk;
    case r::kFgZbregDest:
      if (!chip_.is(Family::RV530)) [[unlikely]] return fail(CsCheckError::ForbiddenRegister, word, reg);
      return kOk;
    case r::kSrcPitchOffset:
    case r::kDstPitchOffset: {
      // Offset field bits 21:0 in 1 KiB units, pitch 29:22, tiling 31:30 (macro 1, micro 2).
      int32_t ignored = CsTrack::kNone;
      const CsBuffer* placed = nullptr;
      CsCheckResult result = relocate(context, word, &ignored, &placed);
      if (!result.ok()) [[unlikely]] return result;
      const uint64_t address = (uint64_t{value & 0x3FFFFFu} << 10) + placed->gpu_address;
      if (address > 0xFFFFFFFFull || (address & 0x3FFu) != 0) [[unlikely]] return fail(CsCheckError::AddressOverflow, word, reg);
      uint32_t tile = value & (3u << 30);
      if (!keep) {
        tile = (placed->tiling & gem_tiling::kMacro) ? 1u << 30 : 0u;
        if (placed->tiling & (gem_tiling::kMicro | gem_tiling::kMicroSquare)) tile |= 2u << 30;
      }
      value = tile | (value & (0xFFu << 22)) | static_cast<uint32_t>(address >> 10);
      return kOk;
    }
    default: break;
  }

  if (reg >= r::kRb3dColorOffset0 && reg < r::kRb3dColorOffset0 + 16) {
    CsTrack::Color& target = track_.color[(reg - r::kRb3dColorOffset0) >> 2];
    target.offset = value;
    return add_address(&target.buffer, 0, 0, nullptr);
  }
  if (in_bank(reg, r::kTxOffset, &unit)) {
    CsTrack::Texture& texture = track_.texture[unit];
    // With keep-tiling the low 5 bits (endian, macro, micro) are the user's; without it the buffer's tiling is OR-ed in.
    texture.offset = value & ~31u;
    if (keep) return add_address(&texture.buffer, 31u, 0, nullptr);
    int32_t buffer = CsTrack::kNone;
    const CsBuffer* placed = nullptr;
    amd_radeon::CsRelocRef reference;
    if (context.cursor.relocation(context.relocs, false, &reference) != CsError::Ok) [[unlikely]] {
      return fail(CsCheckError::MissingRelocation, word, reg);
    }
    if (reference.entry >= context.buffers.size() || !context.buffers[reference.entry].present) [[unlikely]] {
      return fail(CsCheckError::NoBuffer, word, reg);
    }
    buffer = static_cast<int32_t>(reference.entry);
    placed = &context.buffers[reference.entry];
    const uint64_t sum = uint64_t{value} + placed->gpu_address;
    if (sum > 0xFFFFFFFFull) [[unlikely]] return fail(CsCheckError::AddressOverflow, word, reg);
    value = static_cast<uint32_t>(sum) | texture_tiling(placed->tiling);
    texture.buffer = buffer;
    return kOk;
  }
  if (in_bank(reg, r::kTxFormat0, &unit)) {
    CsTrack::Texture& texture = track_.texture[unit];
    texture.width_field = value & 0x7FFu;
    texture.height_field = (value >> 11) & 0x7FFu;
    texture.log_depth = (value >> 22) & 0xFu;
    texture.levels_field = (value >> 26) & 0xFu;
    texture.use_pitch = (value >> 31) != 0;
    return kOk;
  }
  if (in_bank(reg, r::kTxFormat1, &unit)) {
    CsTrack::Texture& texture = track_.texture[unit];
    const uint32_t format = value & 0x1Fu;
    if (format == 0x1F && !chip_.capabilities().ati2n) [[unlikely]] return fail(CsCheckError::BadValue, word, reg);
    texture.format = format;
    texture.coord_type = (value >> 25) & 3u;
    if (texture.coord_type == 3) [[unlikely]] return fail(CsCheckError::BadValue, word, reg);
    texture.compressed = format >= 0x0F && format <= 0x11;
    return kOk;
  }
  if (in_bank(reg, r::kTxFormat2, &unit)) {
    CsTrack::Texture& texture = track_.texture[unit];
    texture.pitch = (value & 0x3FFFu) + 1;
    texture.second_table = (value & (1u << 14)) != 0;
    if (texture.second_table && !chip_.r500_group()) [[unlikely]] return fail(CsCheckError::BadValue, word, reg);
    texture.width_bit11 = chip_.r500_group() && (value & (1u << 15)) != 0;
    texture.height_bit11 = chip_.r500_group() && (value & (1u << 16)) != 0;
    return kOk;
  }
  if (in_bank(reg, r::kTxFilter0, &unit)) {
    CsTrack::Texture& texture = track_.texture[unit];
    texture.mip_filter = (value >> 13) & 3u;
    texture.max_level = (value >> 17) & 0xFu;
    return kOk;
  }
  return fail(CsCheckError::ForbiddenRegister, word, reg);
}

CsCheckResult AmdR300CsChecker::vline(Context& context, const CsPacket& range) {
  // The form (17.2): the range register alone, then WAIT_UNTIL alone with a vline bit, then a NOP carrying the CRTC id.
  if (range.count != 0) [[unlikely]] return fail(CsCheckError::BadVline, range.index, range.reg);
  CsPacket wait, nop;
  const uint32_t wait_index = context.cursor.index();
  if (context.cursor.at_end() || context.cursor.next(&wait) != CsError::Ok) [[unlikely]] return fail(CsCheckError::BadVline, wait_index);
  if (wait.type != CsPacketType::Register || wait.count != 0 || wait.reg != r::kWaitUntil ||
      (context.ib[wait.index + 1] & r::kWaitVlineBits) == 0) [[unlikely]] {
    return fail(CsCheckError::BadVline, wait_index);
  }
  const uint32_t nop_index = context.cursor.index();
  if (context.cursor.at_end() || context.cursor.next(&nop) != CsError::Ok) [[unlikely]] return fail(CsCheckError::BadVline, nop_index);
  if (nop.type != CsPacketType::Command || nop.opcode != packet::kNop) [[unlikely]] return fail(CsCheckError::BadVline, nop_index);
  const uint32_t id = context.ib[nop.index + 1];
  uint32_t crtc = 0;
  bool enabled = false;
  if (!context.options.display || !context.options.display->crtc_by_id(id, &crtc, &enabled) || crtc > 1) [[unlikely]] {
    return fail(CsCheckError::BadVline, nop_index);
  }
  if (!enabled) {
    // The CRTC does not scan: the wait would never end, so the whole sequence becomes fillers.
    for (uint32_t i = range.index; i < nop.index + nop.words; ++i) context.ib[i] = packet::kType2;
    return kOk;
  }
  if (crtc == 1) {
    context.ib[range.index] = packet::type0(chip_.avivo() ? r::kD2ModeVlineStartEnd : r::kCrtc2GuiTrigVline, 1);
    if (!chip_.avivo()) context.ib[wait.index + 1] |= r::kWaitCrtcSelect;
  }
  return kOk;
}

CsCheckResult AmdR300CsChecker::packet3(Context& context, const CsPacket& packet) {
  const uint32_t first = packet.index + 1;      // first parameter word
  const uint32_t params = packet.count + 1;     // parameter words
  switch (packet.opcode) {
    case packet::kNop: return kOk;
    case packet::kLoadVbpntr: {
      const uint32_t n = context.ib[first] & 0x1Fu;
      if (n == 0 || n > 16 || params != (n * 3 + 1) / 2 + 1) [[unlikely]] return fail(CsCheckError::BadValue, packet.index);
      uint32_t index = first + 1;
      track_.array_count = n;
      for (uint32_t i = 0; i < n; ++i) {
        const bool high = (i & 1) != 0;
        const uint32_t attributes = context.ib[index];
        const uint32_t offset_word = high ? index + 2 : index + 1;
        CsTrack::Array& array = track_.arrays[i];
        array.size = (attributes >> (high ? 16 : 0)) & 0xFFu;
        array.stride = (attributes >> (high ? 24 : 8)) & 0xFFu;
        array.offset = context.ib[offset_word];
        const CsBuffer* placed = nullptr;
        CsCheckResult result = relocate(context, offset_word, &array.buffer, &placed);
        if (!result.ok()) [[unlikely]] return result;
        const uint64_t sum = uint64_t{array.offset} + placed->gpu_address;
        if (sum > 0xFFFFFFFFull) [[unlikely]] return fail(CsCheckError::AddressOverflow, offset_word);
        context.ib[offset_word] = static_cast<uint32_t>(sum);
        if (high || i + 1 == n) index += high ? 3 : 2;   // a pair takes 3 words, a final odd array 2
      }
      return kOk;
    }
    case packet::kIndxBuffer: {
      if (params != 3) [[unlikely]] return fail(CsCheckError::BadValue, packet.index);
      // Parameter 1 must be the one-register write to the VAP index port, or the packet would write any register.
      const uint32_t port = context.ib[first];
      if ((port & (1u << 31)) == 0 || ((port & 0x1FFFu) << 2) != r::kVapIndexPort) [[unlikely]] {
        return fail(CsCheckError::BadValue, first);
      }
      const uint32_t offset_word = first + 1;
      const uint32_t offset = context.ib[offset_word];
      const uint32_t dwords = context.ib[first + 2];
      int32_t buffer = CsTrack::kNone;
      const CsBuffer* placed = nullptr;
      CsCheckResult result = relocate(context, offset_word, &buffer, &placed);
      if (!result.ok()) [[unlikely]] return result;
      if ((offset & 3) != 0) [[unlikely]] return fail(CsCheckError::BadValue, offset_word);
      if (!fits(offset, uint64_t{dwords} * 4, placed->size)) [[unlikely]] return fail(CsCheckError::BufferTooSmall, offset_word);
      const uint64_t sum = uint64_t{offset} + placed->gpu_address;
      if (sum > 0xFFFFFFFFull) [[unlikely]] return fail(CsCheckError::AddressOverflow, offset_word);
      context.ib[offset_word] = static_cast<uint32_t>(sum);
      return kOk;
    }
    case packet::kDrawImmd:
    case packet::kDrawImmd2: {
      const uint32_t lead = packet.opcode == packet::kDrawImmd ? 1u : 0u;   // the old form has a vertex-format word first
      if (params < lead + 1) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      const uint32_t vf = context.ib[first + lead];
      const uint32_t walk = (vf >> 4) & 3u, count = vf >> 16;
      if (walk != 3) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      if (uint64_t{params} - 1 - lead != uint64_t{track_.vtx_size} * count) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      return validate_draw(context, packet.index, walk, count);
    }
    case packet::kDrawVbuf:
    case packet::kDrawVbuf2:
    case packet::kDrawIndx:
    case packet::kDrawIndx2: {
      const bool old = packet.opcode == packet::kDrawVbuf || packet.opcode == packet::kDrawIndx;
      const bool indexed = packet.opcode == packet::kDrawIndx || packet.opcode == packet::kDrawIndx2;
      const uint32_t lead = old ? 1u : 0u;
      if (params < lead + 1) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      const uint32_t vf = context.ib[first + lead];
      const uint32_t walk = (vf >> 4) & 3u;
      uint32_t count = vf >> 16;
      if ((vf & (1u << 14)) != 0) {
        if (!chip_.r500_group()) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
        count = track_.alt_num_vertices;
      }
      if (walk != (indexed ? 1u : 2u)) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      const uint32_t extra = params - 1 - lead;
      if (!indexed && extra != 0) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      if (indexed && extra != 0) {
        // Inline indices: 32-bit one per word, 16-bit two per word.
        const uint64_t need = (vf & (1u << 11)) ? uint64_t{count} : (uint64_t{count} + 1) / 2;
        if (extra != need) [[unlikely]] return fail(CsCheckError::BadDraw, packet.index);
      }
      return validate_draw(context, packet.index, walk, count);
    }
    case packet::kClearHiz:
    case packet::kClearZmask:
      if (!context.options.hyperz_owner) [[unlikely]] return fail(CsCheckError::NotOwner, packet.index);
      return kOk;
    case packet::kClearCmask:
      if (!context.options.cmask_owner) [[unlikely]] return fail(CsCheckError::NotOwner, packet.index);
      return kOk;
    default: return fail(CsCheckError::BadOpcode, packet.index);
  }
}

CsCheckResult AmdR300CsChecker::validate_draw(Context& context, uint32_t word, uint32_t walk, uint32_t count) {
  auto buffer_of = [&](int32_t index) -> const CsBuffer* {
    return index >= 0 && static_cast<uint32_t>(index) < context.buffers.size() ? &context.buffers[static_cast<uint32_t>(index)] : nullptr;
  };
  // Colour buffers: pitch x bytes per pixel x max Y from the offset.
  for (uint32_t i = 0; i < track_.color_count; ++i) {
    const CsTrack::Color& color = track_.color[i];
    const CsBuffer* buffer = buffer_of(color.buffer);
    if (!buffer || color.cpp == 0) [[unlikely]] return fail(CsCheckError::BadDraw, word);
    if (!fits(color.offset, uint64_t{color.pitch} * color.cpp * track_.max_y, buffer->size)) [[unlikely]] {
      return fail(CsCheckError::BufferTooSmall, word);
    }
  }
  if (track_.z_enabled) {
    const CsBuffer* buffer = buffer_of(track_.depth.buffer);
    if (!buffer) [[unlikely]] return fail(CsCheckError::BadDraw, word);
    if (!fits(track_.depth.offset, uint64_t{track_.depth.pitch} * track_.z_cpp * track_.max_y, buffer->size)) [[unlikely]] {
      return fail(CsCheckError::BufferTooSmall, word);
    }
  }
  if ((track_.resolve_ctl & 1u) != 0) {
    // The resolve destination has colour buffer 0's format.
    const CsBuffer* buffer = buffer_of(track_.resolve.buffer);
    if (!buffer || track_.color[0].cpp == 0) [[unlikely]] return fail(CsCheckError::BadDraw, word);
    if (!fits(track_.resolve.offset, uint64_t{track_.resolve_pitch} * track_.color[0].cpp * track_.max_y, buffer->size)) [[unlikely]] {
      return fail(CsCheckError::BufferTooSmall, word);
    }
  }
  // Textures: every level of every enabled unit.
  for (uint32_t unit = 0; unit < 16; ++unit) {
    if ((track_.tx_enable & (1u << unit)) == 0) continue;
    const CsTrack::Texture& texture = track_.texture[unit];
    const CsBuffer* buffer = buffer_of(texture.buffer);
    if (!buffer) [[unlikely]] return fail(CsCheckError::BadDraw, word);
    FormatInfo format;
    if (!texture_format_info(texture.format, texture.second_table, &format)) [[unlikely]] return fail(CsCheckError::BadDraw, word);
    const uint32_t unit_bytes = format_block_bytes(format);
    const uint32_t width = texture.width_field + 1 + (texture.width_bit11 ? 2048u : 0u);
    const uint32_t height = texture.height_field + 1 + (texture.height_bit11 ? 2048u : 0u);
    const uint32_t depth = texture.coord_type == 1 ? 1u << texture.log_depth : 1u;
    const uint32_t faces = texture.coord_type == 2 ? 6u : 1u;
    uint64_t total = 0;
    for (uint32_t level = 0; level <= texture.levels_field; ++level) {
      uint32_t w = width >> level, h = height >> level, d = depth >> level;
      w = w ? w : 1u, h = h ? h : 1u, d = d ? d : 1u;
      if (level == 0 && texture.use_pitch) w = texture.pitch;
      const uint64_t across = (uint64_t{w} + format.block_width - 1) / format.block_width;
      const uint64_t down = (uint64_t{h} + format.block_height - 1) / format.block_height;
      total += across * down * unit_bytes * d;
    }
    total *= faces;
    if (!fits(texture.offset, total, buffer->size)) [[unlikely]] return fail(CsCheckError::BufferTooSmall, word);
  }
  // Vertex arrays: stride x max index x 4 (indexed) or stride x (count - 1) x 4 (arrays) bytes from each offset.
  if (walk == 1 || walk == 2) {
    if (track_.array_count == 0) [[unlikely]] return fail(CsCheckError::BadDraw, word);
    const uint64_t last = walk == 1 ? uint64_t{track_.max_index} : (count ? uint64_t{count} - 1 : 0u);
    for (uint32_t i = 0; i < track_.array_count; ++i) {
      const CsTrack::Array& array = track_.arrays[i];
      const CsBuffer* buffer = buffer_of(array.buffer);
      if (!buffer) [[unlikely]] return fail(CsCheckError::BadDraw, word);
      if (!fits(array.offset, uint64_t{array.stride} * last * 4, buffer->size)) [[unlikely]] {
        return fail(CsCheckError::BufferTooSmall, word);
      }
    }
  }
  return kOk;
}

bool AmdR300HyperZOwnership::request(uint32_t& owner, uint32_t client, bool want) {
  if (client == 0) [[unlikely]] return false;
  if (want) {
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&owner, &expected, client, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
    return expected == client;   // already the owner, or someone else is
  }
  uint32_t expected = client;
  (void)__atomic_compare_exchange_n(&owner, &expected, 0u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  return false;
}

void AmdR300HyperZOwnership::release_all(uint32_t client) {
  (void)request(hyperz_, client, false);
  (void)request(cmask_, client, false);
}

}  // namespace hardware::amd_r300
