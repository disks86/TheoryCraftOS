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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCsCheck.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSafeRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenVmCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUapi.hpp"

namespace hardware::amd_evergreen {
namespace {

using amd_radeon::CsError;
namespace eg = reg::eg;
namespace tiling = amd_radeon::uapi;

// --- Section 6: the safe lists as bitmaps (one bit per dword register, byte offsets 0 to the highest listed register).
inline constexpr uint32_t kSafeBitmapWords = (0x3FF08 / 4) / 64 + 1;
struct SafeBitmap {
  uint64_t words[kSafeBitmapWords] = {};
  uint32_t limit = 0;   // registers at or past this byte offset are unsafe
};
template <uint64_t N>
constexpr SafeBitmap build_safe(const uint32_t (&list)[N]) {
  SafeBitmap bitmap;
  for (uint32_t reg : list) {
    const uint32_t dword = reg / 4;
    bitmap.words[dword / 64] |= uint64_t{1} << (dword % 64);
    if (reg + 4 > bitmap.limit) bitmap.limit = reg + 4;
  }
  return bitmap;
}
constexpr SafeBitmap kEvergreenSafe = build_safe(safe_registers::kEvergreen);
constexpr SafeBitmap kCaymanSafe = build_safe(safe_registers::kCayman);
static_assert(kEvergreenSafe.limit <= kSafeBitmapWords * 64 * 4 && kCaymanSafe.limit <= kSafeBitmapWords * 64 * 4);

bool bitmap_safe(const SafeBitmap& bitmap, uint32_t reg) {
  if ((reg & 3) != 0 || reg >= bitmap.limit) return false;
  const uint32_t dword = reg / 4;
  return ((bitmap.words[dword / 64] >> (dword % 64)) & 1) != 0;
}

// --- Field helpers.
constexpr uint32_t bits(uint32_t value, uint32_t shift, uint32_t width) { return (value >> shift) & ((1u << width) - 1); }
constexpr uint32_t with_bits(uint32_t value, uint32_t shift, uint32_t width, uint32_t field) {
  const uint32_t mask = ((1u << width) - 1) << shift;
  return (value & ~mask) | ((field << shift) & mask);
}

// The buffer's tiling flags as register codes (CommandChecker section 3; the conversion is in the status file's gaps).
struct TilingCodes {
  uint32_t array_mode = kCsLinearGeneral;
  bool macro = false;
  uint32_t bank_width = 0, bank_height = 0, macro_aspect = 0, tile_split = 0, stencil_tile_split = 0;
};
uint32_t value_to_code(uint32_t value) {
  switch (value) {
    case 1: return 0;
    case 2: return 1;
    case 4: return 2;
    case 8: return 3;
    default: return 0;
  }
}
TilingCodes tiling_codes(uint32_t flags) {
  TilingCodes codes;
  codes.macro = (flags & tiling::kRadeonTilingMacro) != 0;
  codes.array_mode = codes.macro ? kCs2dTiled : (flags & tiling::kRadeonTilingMicro) != 0 ? kCs1dTiled : kCsLinearGeneral;
  codes.bank_width = value_to_code((flags >> tiling::kRadeonTilingEgBankwShift) & tiling::kRadeonTilingEgBankwMask);
  codes.bank_height = value_to_code((flags >> tiling::kRadeonTilingEgBankhShift) & tiling::kRadeonTilingEgBankhMask);
  codes.macro_aspect = value_to_code((flags >> tiling::kRadeonTilingEgMacroTileAspectShift) & tiling::kRadeonTilingEgMacroTileAspectMask);
  codes.tile_split = (flags >> tiling::kRadeonTilingEgTileSplitShift) & tiling::kRadeonTilingEgTileSplitMask;
  codes.stencil_tile_split = (flags >> tiling::kRadeonTilingEgStencilTileSplitShift) & tiling::kRadeonTilingEgStencilTileSplitMask;
  return codes;
}

// --- Register layout facts (StateRegisters companion).
// CB_COLORn: 0-7 every 0x3C from CB_COLOR0_BASE, 8-11 every 0x1C from CB_COLOR8_BASE (no CMASK/FMASK).
enum class CbField : uint8_t { None, Base, Pitch, Slice, View, Info, Attrib, Cmask, CmaskSlice, Fmask, FmaskSlice };
struct CbRegister {
  CbField field = CbField::None;
  uint32_t target = 0;
};
CbRegister cb_register(uint32_t reg) {
  CbRegister out;
  uint32_t offset = 0;
  if (reg >= eg::kCbColor0Base && reg < eg::kCbColor0Base + 8 * 0x3C) {
    out.target = (reg - eg::kCbColor0Base) / 0x3C;
    offset = (reg - eg::kCbColor0Base) % 0x3C;
  } else if (reg >= eg::kCbColor8Base && reg < eg::kCbColor8Base + 4 * 0x1C) {
    out.target = 8 + (reg - eg::kCbColor8Base) / 0x1C;
    offset = (reg - eg::kCbColor8Base) % 0x1C;
  } else {
    return out;
  }
  const bool narrow = out.target >= 8;
  switch (offset) {
    case 0x00: out.field = CbField::Base; break;
    case 0x04: out.field = CbField::Pitch; break;
    case 0x08: out.field = CbField::Slice; break;
    case 0x0C: out.field = CbField::View; break;
    case 0x10: out.field = CbField::Info; break;
    case 0x14: out.field = CbField::Attrib; break;
    case 0x1C: out.field = narrow ? CbField::None : CbField::Cmask; break;
    case 0x20: out.field = narrow ? CbField::None : CbField::CmaskSlice; break;
    case 0x24: out.field = narrow ? CbField::None : CbField::Fmask; break;
    case 0x28: out.field = narrow ? CbField::None : CbField::FmaskSlice; break;
    default: break;
  }
  return out;
}

// Fields.
inline constexpr uint32_t kCbInfoFormatShift = 2, kCbInfoFormatWidth = 6, kCbInfoArrayModeShift = 8;
inline constexpr uint32_t kCbAttribTileSplitShift = 5, kCbAttribNumBanksShift = 10, kCbAttribBankWidthShift = 13,
                          kCbAttribBankHeightShift = 16, kCbAttribMacroAspectShift = 19;
inline constexpr uint32_t kDbZFormatShift = 0, kDbZArrayModeShift = 4, kDbZTileSplitShift = 8, kDbZNumBanksShift = 12,
                          kDbZBankWidthShift = 16, kDbZBankHeightShift = 20, kDbZMacroAspectShift = 24, kDbZTileSurfaceEnable = 29;
inline constexpr uint32_t kDbStencilTileSplitShift = 8;
inline constexpr uint32_t kDbDepthControlStencilEnable = 1u << 0, kDbDepthControlZEnable = 1u << 1;
inline constexpr uint32_t kHtileWidthHeight = 3, kHtileLinear = 1u << 2;

// Section 3, "accepted as written".
bool accepted_as_written(uint32_t reg) {
  switch (reg) {
    case eg::kSqEsgsRingSize: case eg::kSqGsvsRingSize: case eg::kSqEstmpRingSize: case eg::kSqGstmpRingSize:
    case eg::kSqHstmpRingSize: case eg::kSqLstmpRingSize: case eg::kSqPstmpRingSize: case eg::kSqVstmpRingSize:
    case eg::kSqEsgsRingItemsize: case eg::kSqGsvsRingItemsize: case eg::kSqEstmpRingItemsize: case eg::kSqGstmpRingItemsize:
    case eg::kSqHstmpRingItemsize: case eg::kSqLstmpRingItemsize: case eg::kSqPstmpRingItemsize: case eg::kSqVstmpRingItemsize:
    case eg::kSqGsVertItemsize: case eg::kSqGsVertItemsize1: case eg::kSqGsVertItemsize2: case eg::kSqGsVertItemsize3:
    case eg::kSqGsvsRingOffset1: case eg::kSqGsvsRingOffset2: case eg::kSqGsvsRingOffset3: case eg::kVgtTfRingSize:
      return true;
    default:
      return false;
  }
}

// Section 3, "relocated (>> 8)" with nothing recorded.
bool relocated_base(uint32_t reg) {
  switch (reg) {
    case eg::kSqEsgsRingBase: case eg::kSqGsvsRingBase: case eg::kSqEstmpRingBase: case eg::kSqGstmpRingBase:
    case eg::kSqHstmpRingBase: case eg::kSqLstmpRingBase: case eg::kSqPstmpRingBase: case eg::kSqVstmpRingBase:
    case eg::kCpCoherBase:
    case eg::kSqPgmStartPs: case eg::kSqPgmStartVs: case eg::kSqPgmStartGs: case eg::kSqPgmStartEs: case eg::kSqPgmStartFs:
    case eg::kSqPgmStartHs: case eg::kSqPgmStartLs:
    case eg::kSqConstMemBase:
      return true;
    default: break;
  }
  if (reg >= eg::kCbImmed0Base && reg < eg::kCbImmed0Base + 12 * 4 && (reg & 3) == 0) return true;
  constexpr uint32_t kAluConstCaches[] = {eg::kSqAluConstCachePs0, eg::kSqAluConstCacheVs0, eg::kSqAluConstCacheGs0,
                                          eg::kSqAluConstCacheHs0, eg::kSqAluConstCacheLs0};
  for (uint32_t base : kAluConstCaches) {
    if (reg >= base && reg < base + 16 * 4 && (reg & 3) == 0) return true;
  }
  return false;
}

inline constexpr uint32_t kNoBuffer = 0xFFFFFFFFu, kNoIndex = 0xFFFFFFFFu;

// Section 1 step 5: the tracker.
struct Tracker {
  uint32_t cb_info[cs_check::kColourTargets] = {};
  uint32_t cb_attrib[cs_check::kColourTargets] = {};
  uint32_t cb_pitch[cs_check::kColourTargets] = {};
  uint32_t cb_slice[cs_check::kColourTargets] = {};
  uint32_t cb_view[cs_check::kColourTargets] = {};
  uint32_t cb_slice_index[cs_check::kColourTargets] = {};
  uint32_t cb_buffer[cs_check::kColourTargets] = {};
  uint32_t cb_offset[cs_check::kColourTargets] = {};    // in 256-byte units, as written
  uint32_t cb_target_mask = 0xFFFFFFFFu, cb_shader_mask = 0xFFFFFFFFu;
  uint32_t db_z_info = 0, db_s_info = 0, db_depth_control = 0, db_depth_view = 0, db_depth_size = 0, db_depth_slice = 0;
  uint32_t htile_surface = 0;
  uint32_t z_read_buffer = kNoBuffer, z_write_buffer = kNoBuffer, s_read_buffer = kNoBuffer, s_write_buffer = kNoBuffer;
  uint32_t htile_buffer = kNoBuffer;
  uint32_t z_read_offset = 0, z_write_offset = 0, s_read_offset = 0, s_write_offset = 0, htile_offset = 0xFFFFFFFFu;
  uint32_t strmout_config = 0, strmout_buffer_config = 0;
  uint64_t strmout_size[cs_check::kStreamOutBuffers] = {};
  uint32_t strmout_buffer[cs_check::kStreamOutBuffers] = {};
  uint64_t strmout_offset[cs_check::kStreamOutBuffers] = {};
  uint32_t nsamples = 1;
  bool kill_all = false;
  bool cb_dirty = true, db_dirty = true, streamout_dirty = true;
  bool have_indirect = false;
  uint64_t indirect_size = 0;

  Tracker() {
    for (uint32_t i = 0; i < cs_check::kColourTargets; ++i) {
      cb_slice_index[i] = kNoIndex;
      cb_buffer[i] = kNoBuffer;
      cb_offset[i] = 0xFFFFFFFFu;
    }
    for (uint32_t i = 0; i < cs_check::kStreamOutBuffers; ++i) {
      strmout_buffer[i] = kNoBuffer;
      strmout_offset[i] = 0xFFFFFFFFu;
    }
  }
};

CsCheckResult refuse(CsCheckReason reason, uint32_t word, uint32_t reg = 0, CsError error = CsError::Invalid) {
  CsCheckResult result;
  result.error = error;
  result.reason = reason;
  result.word = word;
  result.reg = reg;
  return result;
}
CsCheckResult refuse_surface(CsCheckReason reason, uint32_t word, CsSurfaceError surface) {
  CsCheckResult result = refuse(reason, word);
  result.surface = surface;
  return result;
}

class GfxChecker {
 public:
  GfxChecker(const CsCheckInput& input, const CsGeometry& geometry) : in_(input), ib_(input.ib), geometry_(geometry) {}

  CsCheckResult run() {
    while (cursor_ < ib_.size()) {
      amd_radeon::CsPacket packet;
      const CsError error = amd_radeon::cs_parse_packet(ib_, cursor_, true, &packet);
      if (error != CsError::Ok) [[unlikely]] {
        // A type-1 header, or a packet that runs past the end of the IB.
        const bool type1 = (ib_[cursor_] >> 30) == 1;
        return refuse(type1 ? CsCheckReason::Packet : CsCheckReason::Truncated, cursor_);
      }
      header_ = packet.index;
      cursor_ = packet.index + packet.words;
      CsCheckResult result;
      switch (packet.type) {
        case amd_radeon::CsPacketType::Filler: break;
        case amd_radeon::CsPacketType::Register: result = type0(packet); break;
        case amd_radeon::CsPacketType::Command: result = type3(packet); break;
      }
      if (!result.ok()) [[unlikely]] return result;
    }
    return {};
  }

 private:
  uint32_t d(uint32_t n) const { return ib_[header_ + n]; }
  uint32_t& w(uint32_t n) { return ib_[header_ + n]; }

  // The next relocation (the NOP after the packet, or after the previous relocation of the same packet).
  [[nodiscard]] bool next_relocation(uint32_t* buffer) {
    amd_radeon::CsRelocRef reference;
    const CsError error = amd_radeon::cs_next_relocation(ib_, &cursor_, true, in_.relocs, false, &reference);
    if (error != CsError::Ok || reference.entry >= in_.buffers.size()) [[unlikely]] return false;
    *buffer = reference.entry;
    return true;
  }
  const CsBuffer& buffer(uint32_t index) const { return in_.buffers[index]; }

  // A 40-bit address in dwords lo/hi (bits 39:32 in the high dword's bits 7:0, the other bits kept). `align`: the low bits that
  // are dropped from the address (alignment). `keep`: low bits of the low dword that are flags and are kept. Returns the address
  // as written (the offset inside the buffer).
  uint64_t relocate_address(uint32_t lo, uint32_t hi, uint32_t align, uint32_t keep, const CsBuffer& b) {
    const uint32_t low = d(lo);
    const uint64_t offset = (uint64_t{d(hi) & 0xFF} << 32) | (low & ~(align | keep));
    const uint64_t address = b.gpu_offset + offset;
    w(lo) = (static_cast<uint32_t>(address) & ~(align | keep)) | (low & keep);
    w(hi) = (d(hi) & ~0xFFu) | (static_cast<uint32_t>(address >> 32) & 0xFF);
    return offset;
  }
  void relocate_shift8(uint32_t index, const CsBuffer& b) { ib_[index] += static_cast<uint32_t>(b.gpu_offset >> 8); }

  [[nodiscard]] CsCheckResult reloc_fail() const { return refuse(CsCheckReason::Relocation, header_); }

  // --- Section 1 step 1: the vertical-line wait.
  CsCheckResult type0(const amd_radeon::CsPacket& packet) {
    if (packet.reg != cs_check::kVlineStartEnd || packet.count != 0) [[unlikely]] {
      return refuse(CsCheckReason::Packet, packet.index, packet.reg);
    }
    const uint32_t h = packet.index;
    amd_radeon::CsPacket wait;
    if (amd_radeon::cs_parse_packet(ib_, h + 2, true, &wait) != CsError::Ok) [[unlikely]] return refuse(CsCheckReason::Vline, h);
    if (wait.type != amd_radeon::CsPacketType::Command || wait.opcode != eg::kPacket3WaitRegMem || wait.count != 5) [[unlikely]] {
      return refuse(CsCheckReason::Vline, h);
    }
    const uint32_t control = ib_[h + 3];
    if ((control & 0x10) != 0 || (control & 0x100) != 0 || (control & 7) != 3) [[unlikely]] return refuse(CsCheckReason::Vline, h);
    if ((ib_[h + 4] << 2) != cs_check::kVlineStatus || ib_[h + 7] != cs_check::kVlineStat) [[unlikely]] {
      return refuse(CsCheckReason::Vline, h);
    }
    amd_radeon::CsPacket nop;
    if (amd_radeon::cs_parse_packet(ib_, h + 9, true, &nop) != CsError::Ok) [[unlikely]] return refuse(CsCheckReason::Vline, h);
    if (nop.type != amd_radeon::CsPacketType::Command || nop.opcode != eg::kPacket3Nop) [[unlikely]] {
      return refuse(CsCheckReason::Vline, h);
    }
    const uint32_t object_id = ib_[h + 10];
    cursor_ = h + 9 + nop.words;
    uint32_t crtc = 0;
    bool enabled = false;
    if (in_.crtcs == nullptr || !in_.crtcs->find_crtc(object_id, &crtc, &enabled) || crtc >= 6) [[unlikely]] {
      return refuse(CsCheckReason::Crtc, h, 0, CsError::NotFound);
    }
    if (!enabled) {
      for (uint32_t i = 2; i <= 8; ++i) ib_[h + i] = cs_check::kPacket2;
      return {};
    }
    const uint32_t offset = crtc_offset(crtc);
    ib_[h] = (ib_[h] & ~0xFFFFu) | (((cs_check::kVlineStartEnd + offset) >> 2) & 0xFFFF);
    ib_[h + 4] = (cs_check::kVlineStatus + offset) >> 2;
    return {};
  }

  // --- Section 3: one register write at IB index `index`.
  CsCheckResult check_register(uint32_t reg, uint32_t index) {
    const AmdEvergreenChip& chip = *in_.chip;
    if (cs_register_safe(chip, reg)) return {};
    const uint32_t value = ib_[index];
    const bool cayman = chip.cayman_path();
    uint32_t b = 0;
    if (accepted_as_written(reg)) return {};
    if (relocated_base(reg)) {
      if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
      relocate_shift8(index, buffer(b));
      return {};
    }
    const CbRegister cb = cb_register(reg);
    if (cb.field != CbField::None) return check_cb_register(cb, reg, index);
    switch (reg) {
      case eg::kDbDepthControl: t_.db_depth_control = value; t_.db_dirty = true; return {};
      case eg::kDbStencilInfo: t_.db_s_info = value; t_.db_dirty = true; return {};
      case eg::kDbDepthView: t_.db_depth_view = value; t_.db_dirty = true; return {};
      case eg::kDbDepthSize: t_.db_depth_size = value; t_.db_dirty = true; return {};
      case eg::kR02805cDbDepthSlice: t_.db_depth_slice = value; t_.db_dirty = true; return {};
      case eg::kDbHtileSurface:
        ib_[index] = value | kHtileWidthHeight;
        t_.htile_surface = ib_[index];
        t_.db_dirty = true;
        return {};
      case eg::kDbZInfo: {
        uint32_t patched = value;
        if (!in_.keep_tiling) {
          if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
          const TilingCodes codes = tiling_codes(buffer(b).tiling_flags);
          patched = with_bits(patched, kDbZArrayModeShift, 4, codes.array_mode);
          if (codes.macro) {
            patched = with_bits(patched, kDbZNumBanksShift, 2, cs_bank_count_code(geometry_.banks));
            patched = with_bits(patched, kDbZTileSplitShift, 3, codes.tile_split);
            patched = with_bits(patched, kDbZBankWidthShift, 2, codes.bank_width);
            patched = with_bits(patched, kDbZBankHeightShift, 2, codes.bank_height);
            patched = with_bits(patched, kDbZMacroAspectShift, 2, codes.macro_aspect);
          }
          ib_[index] = patched;
        }
        t_.db_z_info = patched;
        t_.db_dirty = true;
        return {};
      }
      case eg::kDbZReadBase: case eg::kDbZWriteBase: case eg::kDbStencilReadBase: case eg::kDbStencilWriteBase:
      case eg::kDbHtileDataBase: {
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        if (reg == eg::kDbZReadBase) { t_.z_read_buffer = b; t_.z_read_offset = value; }
        if (reg == eg::kDbZWriteBase) { t_.z_write_buffer = b; t_.z_write_offset = value; }
        if (reg == eg::kDbStencilReadBase) { t_.s_read_buffer = b; t_.s_read_offset = value; }
        if (reg == eg::kDbStencilWriteBase) { t_.s_write_buffer = b; t_.s_write_offset = value; }
        if (reg == eg::kDbHtileDataBase) { t_.htile_buffer = b; t_.htile_offset = value; }
        relocate_shift8(index, buffer(b));
        t_.db_dirty = true;
        return {};
      }
      case eg::kCaymanDbEqaa: case eg::kCaymanDbDepthInfo:
        if (!cayman) [[unlikely]] return refuse(CsCheckReason::Register, index, reg);
        return {};
      case eg::kCaymanPaScAaConfig:
        if (!cayman) [[unlikely]] return refuse(CsCheckReason::Register, index, reg);
        t_.nsamples = 1u << (value & 7);
        t_.cb_dirty = true;
        return {};
      case eg::kCaymanSxScatterExportBase:
        if (!cayman) [[unlikely]] return refuse(CsCheckReason::Register, index, reg);
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        relocate_shift8(index, buffer(b));
        return {};
      case eg::kPaScAaConfig:
        if (cayman) [[unlikely]] return refuse(CsCheckReason::Register, index, reg);
        t_.nsamples = 1u << (value & 3);
        t_.cb_dirty = true;
        return {};
      case eg::kSxMemoryExportBase:
        if (cayman) [[unlikely]] return refuse(CsCheckReason::Register, index, reg);
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        relocate_shift8(index, buffer(b));
        return {};
      case eg::kVgtStrmoutConfig: t_.strmout_config = value; t_.streamout_dirty = true; return {};
      case eg::kVgtStrmoutBufferConfig: t_.strmout_buffer_config = value; t_.streamout_dirty = true; return {};
      case eg::kVgtStrmoutBufferSize0: case eg::kVgtStrmoutBufferSize1: case eg::kVgtStrmoutBufferSize2:
      case eg::kVgtStrmoutBufferSize3:
        t_.strmout_size[(reg - eg::kVgtStrmoutBufferSize0) / 0x10] = uint64_t{value} * 4;
        t_.streamout_dirty = true;
        return {};
      case eg::kVgtStrmoutBufferBase0: case eg::kVgtStrmoutBufferBase1: case eg::kVgtStrmoutBufferBase2:
      case eg::kVgtStrmoutBufferBase3: {
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        const uint32_t n = (reg - eg::kVgtStrmoutBufferBase0) / 0x10;
        t_.strmout_buffer[n] = b;
        t_.strmout_offset[n] = uint64_t{value} << 8;
        relocate_shift8(index, buffer(b));
        t_.streamout_dirty = true;
        return {};
      }
      case eg::kCbTargetMask: t_.cb_target_mask = value; t_.cb_dirty = true; return {};
      case eg::kCbShaderMask: t_.cb_shader_mask = value; t_.cb_dirty = true; return {};
      case eg::kSxMisc: t_.kill_all = (value & 1) != 0; return {};
      default: break;
    }
    return refuse(CsCheckReason::Register, index, reg);
  }

  CsCheckResult check_cb_register(const CbRegister& cb, uint32_t reg, uint32_t index) {
    const uint32_t n = cb.target, value = ib_[index];
    uint32_t b = 0;
    switch (cb.field) {
      case CbField::Pitch: t_.cb_pitch[n] = value; break;
      case CbField::Slice: t_.cb_slice[n] = value; t_.cb_slice_index[n] = index; break;
      case CbField::View: t_.cb_view[n] = value; break;
      case CbField::CmaskSlice: case CbField::FmaskSlice: return {};
      case CbField::Info: {
        uint32_t patched = value;
        if (!in_.keep_tiling) {
          if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
          patched = with_bits(patched, kCbInfoArrayModeShift, 4, tiling_codes(buffer(b).tiling_flags).array_mode);
          ib_[index] = patched;
        }
        t_.cb_info[n] = patched;
        break;
      }
      case CbField::Attrib: {
        // The attribute register always names the buffer (also when the tiling flags are kept).
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        uint32_t patched = value;
        const TilingCodes codes = tiling_codes(buffer(b).tiling_flags);
        if (!in_.keep_tiling && codes.macro) {
          patched = with_bits(patched, kCbAttribNumBanksShift, 2, cs_bank_count_code(geometry_.banks));
          patched = with_bits(patched, kCbAttribTileSplitShift, 4, codes.tile_split);
          patched = with_bits(patched, kCbAttribBankWidthShift, 2, codes.bank_width);
          patched = with_bits(patched, kCbAttribBankHeightShift, 2, codes.bank_height);
          patched = with_bits(patched, kCbAttribMacroAspectShift, 2, codes.macro_aspect);
          ib_[index] = patched;
        }
        t_.cb_attrib[n] = patched;
        break;
      }
      case CbField::Base:
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        t_.cb_buffer[n] = b;
        t_.cb_offset[n] = value;
        relocate_shift8(index, buffer(b));
        break;
      case CbField::Cmask: case CbField::Fmask:
        if (!next_relocation(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, index, reg);
        relocate_shift8(index, buffer(b));
        return {};
      case CbField::None: return refuse(CsCheckReason::Register, index, reg);
    }
    t_.cb_dirty = true;
    return {};
  }

  // SET_CONFIG_REG / SET_CONTEXT_REG: `count` registers from `start`, values from body dword 2.
  CsCheckResult set_registers(uint32_t start_base, uint32_t range_start, uint32_t range_end, uint32_t count) {
    const uint64_t start = uint64_t{d(1)} * 4 + start_base;
    const uint64_t end = start + uint64_t{count} * 4;   // one past the last register
    if (start < range_start || start >= range_end || end > range_end) [[unlikely]] {
      return refuse(CsCheckReason::RegisterRange, header_, static_cast<uint32_t>(start));
    }
    for (uint32_t i = 0; i < count; ++i) {
      const CsCheckResult result = check_register(static_cast<uint32_t>(start) + 4 * i, header_ + 2 + i);
      if (!result.ok()) [[unlikely]] return result;
    }
    return {};
  }
  CsCheckResult const_range(uint32_t range_start, uint32_t range_end, uint32_t count) {
    const uint64_t start = uint64_t{d(1)} * 4 + range_start;
    const uint64_t end = start + uint64_t{count} * 4;
    if (start >= range_end || end > range_end) [[unlikely]] return refuse(CsCheckReason::RegisterRange, header_, static_cast<uint32_t>(start));
    return {};
  }

  // --- Section 2 at draw time.
  CsCheckResult validate() {
    if (t_.streamout_dirty && t_.strmout_config != 0) {
      uint32_t buffers = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        if ((t_.strmout_config >> i) & 1) buffers |= (t_.strmout_buffer_config >> (i * 4)) & 0xF;
      }
      for (uint32_t i = 0; i < cs_check::kStreamOutBuffers; ++i) {
        if (((buffers >> i) & 1) == 0) continue;
        if (t_.strmout_buffer[i] == kNoBuffer) [[unlikely]] return refuse(CsCheckReason::StreamOut, header_);
        if (!cs_fits(t_.strmout_offset[i], t_.strmout_size[i], 1, buffer(t_.strmout_buffer[i]).size)) [[unlikely]] {
          return refuse(CsCheckReason::StreamOut, header_);
        }
      }
      t_.streamout_dirty = false;
    }
    if (t_.kill_all) return {};
    if (t_.cb_dirty) {
      // CB_TARGET_MASK has a nibble for targets 0-7; 8-11 are never enabled through it.
      for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t format = bits(t_.cb_info[i], kCbInfoFormatShift, kCbInfoFormatWidth);
        if (format == 0 || ((t_.cb_target_mask >> (i * 4)) & 0xF) == 0) continue;
        if (t_.cb_buffer[i] == kNoBuffer) [[unlikely]] return refuse(CsCheckReason::ColourBuffer, header_);
        const CsCheckResult result = validate_cb(i);
        if (!result.ok()) [[unlikely]] return result;
      }
      t_.cb_dirty = false;
    }
    if (t_.db_dirty) {
      if ((t_.db_s_info & 1) != 0 && (t_.db_depth_control & kDbDepthControlStencilEnable) != 0) {
        const CsCheckResult result = validate_stencil();
        if (!result.ok()) [[unlikely]] return result;
      }
      if (bits(t_.db_z_info, kDbZFormatShift, 2) != 0 && (t_.db_depth_control & kDbDepthControlZEnable) != 0) {
        const CsCheckResult result = validate_depth();
        if (!result.ok()) [[unlikely]] return result;
      }
      t_.db_dirty = false;
    }
    return {};
  }

  CsCheckResult validate_cb(uint32_t i) {
    const CsFormat* format = cs_format(bits(t_.cb_info[i], kCbInfoFormatShift, kCbInfoFormatWidth));
    if (format == nullptr || !format->colour) [[unlikely]] return refuse_surface(CsCheckReason::ColourBuffer, header_, CsSurfaceError::Format);
    CsSurface s;
    s.nbx = (bits(t_.cb_pitch[i], 0, 11) + 1) * 8;
    s.nby = static_cast<uint32_t>((uint64_t{bits(t_.cb_slice[i], 0, 22)} + 1) * 64 / s.nbx);
    s.format = bits(t_.cb_info[i], kCbInfoFormatShift, kCbInfoFormatWidth);
    s.mode = bits(t_.cb_info[i], kCbInfoArrayModeShift, 4);
    s.nsamples = t_.nsamples;
    const uint32_t attrib = t_.cb_attrib[i];
    s.tile_split_code = bits(attrib, kCbAttribTileSplitShift, 4);
    s.bank_code = bits(attrib, kCbAttribNumBanksShift, 2);
    s.bank_width_code = bits(attrib, kCbAttribBankWidthShift, 2);
    s.bank_height_code = bits(attrib, kCbAttribBankHeightShift, 2);
    s.macro_aspect_code = bits(attrib, kCbAttribMacroAspectShift, 2);
    const uint32_t slices = bits(t_.cb_view[i], 13, 11) + 1;
    CsSurfaceError error = cs_surface_check(geometry_, s);
    if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::ColourBuffer, header_, error);
    const uint64_t offset = uint64_t{t_.cb_offset[i]} << 8;
    if ((offset % s.base_align) != 0) [[unlikely]] return refuse(CsCheckReason::Alignment, header_);
    const uint64_t size = buffer(t_.cb_buffer[i]).size;
    if (cs_fits(offset, s.layer_bytes, slices, size)) return {};
    // Old user space sized a linear target by whole 8-row groups: shrink the height by up to 8 rows and rewrite the slice.
    if (s.mode != kCsLinearGeneral || t_.cb_slice_index[i] == kNoIndex || s.nby < 2) [[unlikely]] {
      return refuse(CsCheckReason::Bounds, header_);
    }
    const uint32_t lowest = s.nby > 8 ? s.nby - 8 : 0;
    for (uint32_t nby = s.nby - 1; nby > lowest; --nby) {
      CsSurface shrunk = s;
      shrunk.nby = nby;
      error = cs_surface_layout(geometry_, shrunk, true);
      if (error != CsSurfaceError::None) continue;
      if (!cs_fits(offset, shrunk.layer_bytes, slices, size)) continue;
      const uint64_t tiles = uint64_t{nby} * s.nbx / 64;
      if (tiles == 0) break;
      ib_[t_.cb_slice_index[i]] = static_cast<uint32_t>(tiles - 1);
      t_.cb_slice[i] = static_cast<uint32_t>(tiles - 1);
      return {};
    }
    return refuse(CsCheckReason::Bounds, header_);
  }

  // The depth surface's size (both depth and stencil).
  void depth_size(CsSurface& s, uint32_t* slices) const {
    s.nbx = (bits(t_.db_depth_size, 0, 11) + 1) * 8;
    s.nby = (bits(t_.db_depth_size, 11, 11) + 1) * 8;
    s.mode = bits(t_.db_z_info, kDbZArrayModeShift, 4);
    s.bank_code = bits(t_.db_z_info, kDbZNumBanksShift, 2);
    s.bank_width_code = bits(t_.db_z_info, kDbZBankWidthShift, 2);
    s.bank_height_code = bits(t_.db_z_info, kDbZBankHeightShift, 2);
    s.macro_aspect_code = bits(t_.db_z_info, kDbZMacroAspectShift, 2);
    s.nsamples = 1;
    *slices = bits(t_.db_depth_view, 13, 11) + 1;
  }

  CsCheckResult check_bases(CsCheckReason reason, const CsSurface& s, uint32_t slices, uint32_t read_buffer, uint32_t read_offset,
                            uint32_t write_buffer, uint32_t write_offset) const {
    if (read_buffer == kNoBuffer || write_buffer == kNoBuffer) [[unlikely]] return refuse(reason, header_);
    const uint32_t buffers[2] = {read_buffer, write_buffer};
    const uint32_t offsets[2] = {read_offset, write_offset};
    for (uint32_t k = 0; k < 2; ++k) {
      const uint64_t offset = uint64_t{offsets[k]} << 8;
      if ((offset % s.base_align) != 0) [[unlikely]] return refuse(CsCheckReason::Alignment, header_);
      if (!cs_fits(offset, s.layer_bytes, slices, buffer(buffers[k]).size)) [[unlikely]] return refuse(CsCheckReason::Bounds, header_);
    }
    return {};
  }

  CsCheckResult validate_stencil() {
    CsSurface s;
    uint32_t slices = 1;
    depth_size(s, &slices);
    s.tile_split_code = bits(t_.db_s_info, kDbStencilTileSplitShift, 3);
    s.format = kCsColour8;
    CsSurfaceError error = cs_surface_check(geometry_, s);
    if (error != CsSurfaceError::None) {
      // User space allocates the stencil either way: try the larger element size before refusing.
      s.format = kCsColour8888;
      error = cs_surface_check(geometry_, s);
      if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::Stencil, header_, error);
    }
    const CsCheckResult result =
        check_bases(CsCheckReason::Stencil, s, slices, t_.s_read_buffer, t_.s_read_offset, t_.s_write_buffer, t_.s_write_offset);
    if (!result.ok()) [[unlikely]] return result;
    if ((t_.db_z_info >> kDbZTileSurfaceEnable) & 1) return validate_htile(s.nbx, s.nby);
    return {};
  }

  CsCheckResult validate_depth() {
    CsSurface s;
    uint32_t slices = 1;
    depth_size(s, &slices);
    s.tile_split_code = bits(t_.db_z_info, kDbZTileSplitShift, 3);
    s.format = bits(t_.db_z_info, kDbZFormatShift, 2) == 1 ? kCsColour16 : kCsColour8888;
    const CsSurfaceError error = cs_surface_check(geometry_, s);
    if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::Depth, header_, error);
    const CsCheckResult result =
        check_bases(CsCheckReason::Depth, s, slices, t_.z_read_buffer, t_.z_read_offset, t_.z_write_buffer, t_.z_write_offset);
    if (!result.ok()) [[unlikely]] return result;
    if ((t_.db_z_info >> kDbZTileSurfaceEnable) & 1) return validate_htile(s.nbx, s.nby);
    return {};
  }

  static uint64_t round_up(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

  CsCheckResult validate_htile(uint32_t nbx_in, uint32_t nby_in) const {
    if (t_.htile_buffer == kNoBuffer) [[unlikely]] return refuse(CsCheckReason::Htile, header_);
    uint64_t nbx = nbx_in, nby = nby_in;
    const uint32_t pipes = geometry_.pipes;
    if ((t_.htile_surface & kHtileLinear) != 0) {
      nbx = round_up(nbx, 16 * 8);
      nby = round_up(nby, uint64_t{pipes} * 8);
    } else {
      // The "cache line" of HTILE in pixels by pipe count (width x height).
      uint64_t width = 0, height = 0;
      switch (pipes) {
        case 8: width = 512; height = 512; break;
        case 4: width = 512; height = 256; break;
        case 2: width = 256; height = 256; break;
        case 1: width = 256; height = 128; break;
        default: return refuse(CsCheckReason::Htile, header_);
      }
      nbx = round_up(nbx, width);
      nby = round_up(nby, height);
    }
    const uint64_t size = round_up((nbx / 8) * (nby / 8) * 4, uint64_t{pipes} * 2048);
    if (!cs_fits(uint64_t{t_.htile_offset} << 8, size, 1, buffer(t_.htile_buffer).size)) [[unlikely]] {
      return refuse(CsCheckReason::Htile, header_);
    }
    return {};
  }

  // --- SET_RESOURCE, texture (section 2, textures).
  CsCheckResult validate_texture(uint32_t r, const CsBuffer& texture, const CsBuffer* mipmap) {
    const uint32_t w0 = ib_[r], w1 = ib_[r + 1], w5 = ib_[r + 5], w6 = ib_[r + 6], w7 = ib_[r + 7];
    const uint32_t dim = bits(w0, 0, 3);
    uint32_t last_level = bits(w5, 0, 4);
    const uint32_t slices = bits(w5, 17, 13) + 1;
    const uint32_t width = bits(w0, 18, 14) + 1, height = bits(w1, 0, 14) + 1;
    uint32_t depth = bits(w1, 14, 13) + 1;
    CsSurface s;
    s.format = bits(w7, 0, 6);
    const CsFormat* format = cs_format(s.format);
    if (format == nullptr) [[unlikely]] return refuse_surface(CsCheckReason::Texture, header_, CsSurfaceError::Format);
    s.nbx = cs_blocks_x(s.format, (bits(w0, 6, 12) + 1) * 8);
    s.nby = cs_blocks_y(s.format, height);
    s.mode = bits(w1, 28, 4);
    s.tile_split_code = bits(w6, 29, 3);
    s.macro_aspect_code = bits(w7, 6, 2);
    s.bank_width_code = bits(w7, 8, 2);
    s.bank_height_code = bits(w7, 10, 2);
    s.bank_code = bits(w7, 16, 2);
    s.nsamples = 1;
    switch (dim) {
      case 0: case 1: case 3: case 4: case 5: depth = 1; break;
      case 6: case 7: s.nsamples = 1u << last_level; last_level = 0; depth = 1; break;
      case 2: break;
      default: return refuse(CsCheckReason::Texture, header_);
    }
    CsSurfaceError error = cs_surface_decode(s);
    if (error == CsSurfaceError::None) error = cs_surface_layout(geometry_, s, false);   // the height alignment only
    if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::Texture, header_, error);
    s.nby = static_cast<uint32_t>(round_up(s.nby, s.height_align));
    error = cs_surface_layout(geometry_, s, true);
    if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::Texture, header_, error);
    const uint64_t base = uint64_t{ib_[r + 2]} << 8, mip_base = uint64_t{ib_[r + 3]} << 8;
    if ((base % s.base_align) != 0) [[unlikely]] return refuse(CsCheckReason::Alignment, header_);
    if (s.nsamples <= 1 && (mip_base % s.base_align) != 0) [[unlikely]] return refuse(CsCheckReason::Alignment, header_);
    const uint32_t layers = dim == 2 ? depth : slices;
    if (!cs_fits(base, s.layer_bytes, layers, texture.size)) [[unlikely]] return refuse(CsCheckReason::Bounds, header_);
    if (mipmap == nullptr) {
      if (last_level != 0) [[unlikely]] return refuse(CsCheckReason::Texture, header_);
      return {};
    }
    uint64_t offset = mip_base;
    for (uint32_t level = 1; level <= last_level; ++level) {
      const uint32_t w = cs_mip_size(width, level), h = cs_mip_size(height, level), dd = cs_mip_size(depth, level);
      s.nbx = cs_blocks_x(s.format, w);
      s.nby = cs_blocks_y(s.format, h);
      if (s.mode == kCs2dTiled && (s.nbx < s.pitch_align || s.nby < s.height_align)) {
        s.mode = kCs1dTiled;   // a level smaller than one macro tile is laid out 1D
      }
      error = cs_surface_layout(geometry_, s, false);
      if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::Texture, header_, error);
      s.nbx = static_cast<uint32_t>(round_up(s.nbx, s.pitch_align));
      s.nby = static_cast<uint32_t>(round_up(s.nby, s.height_align));
      error = cs_surface_layout(geometry_, s, true);
      if (error != CsSurfaceError::None) [[unlikely]] return refuse_surface(CsCheckReason::Texture, header_, error);
      uint64_t level_bytes = 0;
      if (__builtin_mul_overflow(s.layer_bytes, uint64_t{dim == 2 ? dd : slices}, &level_bytes) ||
          __builtin_add_overflow(offset, level_bytes, &offset)) [[unlikely]] {
        return refuse(CsCheckReason::Bounds, header_);
      }
      if (offset > mipmap->size) [[unlikely]] return refuse(CsCheckReason::Bounds, header_);
    }
    return {};
  }

  CsCheckResult set_resource(uint32_t count) {
    if ((count % 8) != 0) [[unlikely]] return refuse(CsCheckReason::Count, header_);
    const CsCheckResult range = const_range(cs_check::kResourceStart, cs_check::kResourceEnd, count);
    if (!range.ok()) [[unlikely]] return range;
    for (uint32_t i = 0; i < count / 8; ++i) {
      const uint32_t r = header_ + 2 + 8 * i;
      const uint32_t type = ib_[r + 7] >> 30;
      uint32_t b = 0;
      if (type == 2) {
        if (!next_relocation(&b)) [[unlikely]] return reloc_fail();
        const CsBuffer& texture = buffer(b);
        if (!in_.keep_tiling) {
          const TilingCodes codes = tiling_codes(texture.tiling_flags);
          ib_[r + 1] = with_bits(ib_[r + 1], 28, 4, codes.array_mode);
          if (codes.macro) {
            ib_[r + 6] = with_bits(ib_[r + 6], 29, 3, codes.tile_split);
            uint32_t w7 = ib_[r + 7];
            w7 = with_bits(w7, 8, 2, codes.bank_width);
            w7 = with_bits(w7, 10, 2, codes.bank_height);
            w7 = with_bits(w7, 6, 2, codes.macro_aspect);
            w7 = with_bits(w7, 16, 2, cs_bank_count_code(geometry_.banks));
            ib_[r + 7] = w7;
          }
        }
        const uint32_t dim = ib_[r] & 7;
        const bool msaa = dim == 6 || dim == 7;
        const CsBuffer* mipmap = nullptr;
        // An MSAA texture without FMASK has mip address 0 and no relocation; every other texture names a mip-map buffer.
        if (!(msaa && ib_[r + 3] == 0 && !amd_radeon::cs_next_is_nop(ib_, cursor_, true))) {
          uint32_t m = 0;
          if (!next_relocation(&m)) [[unlikely]] return reloc_fail();
          mipmap = &buffer(m);
        }
        const CsCheckResult result = validate_texture(r, texture, mipmap);
        if (!result.ok()) [[unlikely]] return result;
        ib_[r + 2] += static_cast<uint32_t>(texture.gpu_offset >> 8);
        if (mipmap != nullptr) ib_[r + 3] += static_cast<uint32_t>(mipmap->gpu_offset >> 8);
      } else if (type == 3) {
        if (!next_relocation(&b)) [[unlikely]] return reloc_fail();
        const CsBuffer& vertex = buffer(b);
        const uint64_t offset = (uint64_t{ib_[r + 2] & 0xFF} << 32) | ib_[r];
        if (offset >= vertex.size) [[unlikely]] return refuse(CsCheckReason::Bounds, header_);
        const uint64_t bytes = uint64_t{ib_[r + 1]} + 1;
        // The kernel clamps the size so that the buffer ends inside the object.
        if (bytes > vertex.size - offset) ib_[r + 1] = static_cast<uint32_t>(vertex.size - offset - 1);
        const uint64_t address = vertex.gpu_offset + offset;
        ib_[r] = static_cast<uint32_t>(address);
        ib_[r + 2] = (ib_[r + 2] & ~0xFFu) | (static_cast<uint32_t>(address >> 32) & 0xFF);
      } else {
        return refuse(CsCheckReason::Resource, header_);
      }
    }
    return {};
  }

  // Relocate the address in body dwords lo/hi and check `bytes` from it against the buffer (0: no size check).
  [[nodiscard]] bool reloc_address(uint32_t lo, uint32_t hi, uint32_t align, uint64_t bytes, CsCheckResult* fail, uint32_t keep = 0) {
    uint32_t b = 0;
    if (!next_relocation(&b)) [[unlikely]] {
      *fail = reloc_fail();
      return false;
    }
    const uint64_t offset = relocate_address(lo, hi, align, keep, buffer(b));
    if (bytes != 0 && !cs_fits(offset, bytes, 1, buffer(b).size)) [[unlikely]] {
      *fail = refuse(CsCheckReason::Bounds, header_);
      return false;
    }
    return true;
  }

  CsCheckResult draw() { return validate(); }

  CsCheckResult cp_dma() {
    const uint32_t info = d(2), command = d(5);
    const uint32_t bytes = command & pm4::cp_dma::kByteCountMask;
    const uint32_t src_sel = bits(info, 29, 2), dst_sel = bits(info, 20, 2);
    const bool sas = (command & pm4::cp_dma::kSas) != 0, das = (command & pm4::cp_dma::kDas) != 0;
    const bool saic = (command & pm4::cp_dma::kSaic) != 0, daic = (command & pm4::cp_dma::kDaic) != 0;
    const bool src_memory = !sas && src_sel == 0, dst_memory = !das && dst_sel == 0;
    if (!(src_memory && dst_memory) && (bytes % 4) != 0) [[unlikely]] return refuse(CsCheckReason::Field, header_);
    CsCheckResult fail;
    if (sas) {
      if (src_sel != 1) [[unlikely]] return refuse(CsCheckReason::Field, header_);
    } else {
      if (saic) [[unlikely]] return refuse(CsCheckReason::Field, header_);
      if (src_sel == 0) {
        if (!reloc_address(1, 2, 0, bytes, &fail)) [[unlikely]] return fail;
      } else if (src_sel != 2) [[unlikely]] {
        return refuse(CsCheckReason::Field, header_);
      }
    }
    if (das) {
      if (dst_sel != 1) [[unlikely]] return refuse(CsCheckReason::Field, header_);
    } else {
      if (daic) [[unlikely]] return refuse(CsCheckReason::Field, header_);
      if (dst_sel != 0) [[unlikely]] return refuse(CsCheckReason::Field, header_);
      if (!reloc_address(3, 4, 0, bytes, &fail)) [[unlikely]] return fail;
    }
    return {};
  }

  CsCheckResult type3(const amd_radeon::CsPacket& packet) {
    const uint32_t count = packet.count;
    const AmdEvergreenChip& chip = *in_.chip;
    auto need = [&](bool good) { return good ? CsCheckResult{} : refuse(CsCheckReason::Count, header_); };
    CsCheckResult fail;
    switch (packet.opcode) {
      case eg::kPacket3SetPredication: {
        if (count != 1) [[unlikely]] return need(false);
        const uint32_t operation = bits(d(2), 16, 3);
        if (operation == 0) return {};
        if (operation > 2) [[unlikely]] return refuse(CsCheckReason::Field, header_);
        if (!reloc_address(1, 2, 0xF, 0, &fail)) [[unlikely]] return fail;
        return {};
      }
      case eg::kPacket3ContextControl: return need(count == 1);
      case eg::kPacket3IndexType: case eg::kPacket3NumInstances: case eg::kPacket3ClearState: case eg::kPacket3IndexBufferSize:
        return need(count == 0);
      case vm_check::kOpDeallocState:
        if (!chip.cayman_path()) [[unlikely]] return refuse(CsCheckReason::Opcode, header_);
        return need(count == 0);
      case eg::kPacket3IndexBase:
        if (count != 1) [[unlikely]] return need(false);
        if (!reloc_address(1, 2, 0, 0, &fail)) [[unlikely]] return fail;
        return draw();
      case eg::kPacket3DrawIndex:
        if (count != 3) [[unlikely]] return need(false);
        if (!reloc_address(1, 2, 0, 0, &fail)) [[unlikely]] return fail;
        return draw();
      case eg::kPacket3DrawIndex2:
        if (count != 4) [[unlikely]] return need(false);
        if (!reloc_address(2, 3, 0, 0, &fail)) [[unlikely]] return fail;
        return draw();
      case eg::kPacket3DrawIndexAuto: if (count != 1) [[unlikely]] return need(false); return draw();
      case eg::kPacket3DrawIndexMultiAuto: if (count != 2) [[unlikely]] return need(false); return draw();
      case eg::kPacket3DrawIndexImmd: if (count < 2) [[unlikely]] return need(false); return draw();
      case eg::kPacket3DrawIndexOffset: if (count != 2) [[unlikely]] return need(false); return draw();
      case eg::kPacket3DrawIndexOffset2: if (count != 3) [[unlikely]] return need(false); return draw();
      case eg::kPacket3DispatchDirect: if (count != 3) [[unlikely]] return need(false); return draw();
      case eg::kPacket3SetBase: {
        if (count != 2) [[unlikely]] return need(false);
        if (d(1) != 1) [[unlikely]] return refuse(CsCheckReason::Field, header_);
        uint32_t b = 0;
        if (!next_relocation(&b)) [[unlikely]] return reloc_fail();
        relocate_address(2, 3, 0, 0, buffer(b));
        t_.have_indirect = true;
        t_.indirect_size = buffer(b).size;
        return {};
      }
      case eg::kPacket3DrawIndirect: case eg::kPacket3DrawIndexIndirect: {
        if (count != 1) [[unlikely]] return need(false);
        if (!t_.have_indirect) [[unlikely]] return refuse(CsCheckReason::Indirect, header_);
        const uint64_t bytes = packet.opcode == eg::kPacket3DrawIndirect ? 16 : 20;
        if (!cs_fits(d(1), bytes, 1, t_.indirect_size)) [[unlikely]] return refuse(CsCheckReason::Indirect, header_);
        return draw();
      }
      case eg::kPacket3DispatchIndirect: {
        if (count != 1) [[unlikely]] return need(false);
        uint32_t b = 0;
        if (!next_relocation(&b)) [[unlikely]] return reloc_fail();
        w(1) = static_cast<uint32_t>(buffer(b).gpu_offset + d(1));
        return draw();
      }
      case eg::kPacket3WaitRegMem: {
        if (count != 5) [[unlikely]] return need(false);
        const uint32_t control = d(1);
        if ((control & 0x10) != 0) {
          if (!reloc_address(2, 3, 3, 0, &fail)) [[unlikely]] return fail;
        } else if ((control & 0x100) != 0) [[unlikely]] {
          return refuse(CsCheckReason::Field, header_);
        }
        return {};
      }
      case eg::kPacket3CpDma: if (count != 4) [[unlikely]] return need(false); return cp_dma();
      case eg::kPacket3PfpSyncMe: return need(count == 0);
      case eg::kPacket3SurfaceSync: {
        if (count != 3) [[unlikely]] return need(false);
        if (d(2) != 0xFFFFFFFFu || d(3) != 0) {
          uint32_t b = 0;
          if (!next_relocation(&b)) [[unlikely]] return reloc_fail();
          relocate_shift8(header_ + 3, buffer(b));
        }
        return {};
      }
      case eg::kPacket3EventWrite:
        if (count != 0 && count != 2) [[unlikely]] return need(false);
        if (count == 2 && !reloc_address(2, 3, 7, 0, &fail)) [[unlikely]] return fail;
        return {};
      case eg::kPacket3EventWriteEop:
        if (count != 4) [[unlikely]] return need(false);
        if (!reloc_address(2, 3, 3, 0, &fail)) [[unlikely]] return fail;
        return {};
      case eg::kPacket3EventWriteEos:
        if (count != 3) [[unlikely]] return need(false);
        if (!reloc_address(2, 3, 3, 0, &fail)) [[unlikely]] return fail;
        return {};
      case eg::kPacket3SetConfigReg:
        return set_registers(cs_check::kConfigStart, cs_check::kConfigStart, cs_check::kConfigEnd, count);
      case eg::kPacket3SetContextReg:
        return set_registers(cs_check::kContextStart, cs_check::kContextStart, cs_check::kContextEnd, count);
      case eg::kPacket3SetResource: return set_resource(count);
      case eg::kPacket3SetAluConst: return {};
      case eg::kPacket3SetBoolConst: return const_range(cs_check::kBoolConstStart, cs_check::kBoolConstEnd, count);
      case eg::kPacket3SetLoopConst: return const_range(cs_check::kLoopConstStart, cs_check::kLoopConstEnd, count);
      case eg::kPacket3SetCtlConst: return const_range(cs_check::kCtlConstStart, cs_check::kCtlConstEnd, count);
      case eg::kPacket3SetSampler:
        if ((count % 3) != 0) [[unlikely]] return need(false);
        return const_range(cs_check::kSamplerStart, cs_check::kSamplerEnd, count);
      case eg::kPacket3StrmoutBufferUpdate: {
        if (count != 4) [[unlikely]] return need(false);
        const uint32_t control = d(1);
        if ((control & 1) != 0 && !reloc_address(2, 3, 3, 4, &fail)) [[unlikely]] return fail;
        if (bits(control, 1, 2) == 2 && !reloc_address(4, 5, 3, 4, &fail)) [[unlikely]] return fail;
        return {};
      }
      case eg::kPacket3MemWrite:
        if (count != 3) [[unlikely]] return need(false);
        if (!reloc_address(1, 2, 7, 8, &fail)) [[unlikely]] return fail;
        return {};
      case eg::kPacket3CopyDw: {
        if (count != 4) [[unlikely]] return need(false);
        const uint32_t control = d(1);
        if ((control & 1) != 0) {
          if (!reloc_address(2, 3, 3, 4, &fail)) [[unlikely]] return fail;
        } else if (!cs_register_safe(chip, d(2) << 2)) [[unlikely]] {
          return refuse(CsCheckReason::Register, header_, d(2) << 2);
        }
        if ((control & 2) != 0) {
          if (!reloc_address(4, 5, 3, 4, &fail)) [[unlikely]] return fail;
        } else if (!cs_register_safe(chip, d(4) << 2)) [[unlikely]] {
          return refuse(CsCheckReason::Register, header_, d(4) << 2);
        }
        return {};
      }
      case eg::kPacket3SetAppendCnt: {
        if (count != 2) [[unlikely]] return need(false);
        const uint32_t control = d(1);
        const uint32_t first = (eg::kGdsAppendCount0 - cs_check::kContextStart) >> 2;
        const uint32_t target = control >> 16;
        if (target < first || target > first + 11) [[unlikely]] return refuse(CsCheckReason::Field, header_);
        if ((control & 3) != 3) [[unlikely]] return refuse(CsCheckReason::Field, header_);
        if (!reloc_address(2, 3, 0, 0, &fail, 3)) [[unlikely]] return fail;
        return {};
      }
      case eg::kPacket3CondExec:
        if (count != 2) [[unlikely]] return need(false);
        if (!reloc_address(1, 2, 7, 8, &fail)) [[unlikely]] return fail;
        return {};
      case eg::kPacket3CondWrite: {
        if (count != 7) [[unlikely]] return need(false);
        const uint32_t control = d(1);
        if ((control & 0x10) != 0) {
          if (!reloc_address(2, 3, 3, 8, &fail)) [[unlikely]] return fail;
        } else if (!cs_register_safe(chip, d(2) << 2)) [[unlikely]] {
          return refuse(CsCheckReason::Register, header_, d(2) << 2);
        }
        if ((control & 0x100) != 0) {
          if (!reloc_address(6, 7, 3, 8, &fail)) [[unlikely]] return fail;
        } else if (!cs_register_safe(chip, d(6) << 2)) [[unlikely]] {
          return refuse(CsCheckReason::Register, header_, d(6) << 2);
        }
        return {};
      }
      case eg::kPacket3Nop: return {};
      default: return refuse(CsCheckReason::Opcode, header_);
    }
  }

  const CsCheckInput& in_;
  ArrayView<uint32_t> ib_;
  CsGeometry geometry_;
  Tracker t_;
  uint32_t cursor_ = 0;
  uint32_t header_ = 0;
};

// --- Section 5.
class DmaChecker {
 public:
  explicit DmaChecker(const CsCheckInput& input) : in_(input), ib_(input.ib) {}

  CsCheckResult run() {
    const AmdEvergreenChip& chip = *in_.chip;
    uint32_t index = 0;
    while (index < ib_.size()) {
      const uint32_t header = ib_[index];
      const uint32_t words = vm_dma_packet_words(chip, header);
      if (words == 0) [[unlikely]] return refuse(CsCheckReason::DmaPacket, index);
      if (words > ib_.size() - index) [[unlikely]] return refuse(CsCheckReason::Truncated, index);
      h_ = index;
      const CsCheckResult result = packet(header);
      if (!result.ok()) [[unlikely]] return result;
      index += words;
    }
    return {};
  }

 private:
  uint32_t d(uint32_t n) const { return ib_[h_ + n]; }

  [[nodiscard]] bool next(const CsBuffer** out) {
    if (next_ >= in_.buffers.size()) [[unlikely]] return false;
    *out = &in_.buffers[next_++];
    return true;
  }

  // A linear 40-bit address: low dword `lo` (low `align` bits dropped), bits 39:32 in bits 7:0 (shift 0) or 23:16 (shift 16) of `hi`.
  struct Linear {
    uint32_t lo, hi, hi_shift, align;
  };
  uint64_t linear_offset(const Linear& a) const {
    return (uint64_t{(d(a.hi) >> a.hi_shift) & 0xFF} << 32) | (d(a.lo) & ~a.align);
  }
  void patch_linear(const Linear& a, const CsBuffer& b) {
    const uint64_t address = b.gpu_offset + linear_offset(a);
    ib_[h_ + a.lo] = static_cast<uint32_t>(address) & ~a.align;
    const uint32_t mask = 0xFFu << a.hi_shift;
    ib_[h_ + a.hi] = (d(a.hi) & ~mask) | ((static_cast<uint32_t>(address >> 32) & 0xFF) << a.hi_shift);
  }
  uint64_t tiled_offset(uint32_t n) const { return uint64_t{d(n)} << 8; }
  void patch_tiled(uint32_t n, const CsBuffer& b) { ib_[h_ + n] += static_cast<uint32_t>(b.gpu_offset >> 8); }

  // `bytes` 0: only the start must lie in the buffer (the partial forms).
  CsCheckResult fits(uint64_t offset, uint64_t bytes, const CsBuffer& b) const {
    const bool good = bytes == 0 ? offset < b.size : cs_fits(offset, bytes, 1, b.size);
    return good ? CsCheckResult{} : refuse(CsCheckReason::Bounds, h_);
  }

  // One side of a copy.
  struct Side {
    bool tiled = false;
    Linear linear{};
    uint32_t tiled_dword = 0;
  };
  CsCheckResult side(const Side& s, uint64_t bytes) {
    const CsBuffer* b = nullptr;
    if (!next(&b)) [[unlikely]] return refuse(CsCheckReason::Relocation, h_);
    const CsCheckResult result = fits(s.tiled ? tiled_offset(s.tiled_dword) : linear_offset(s.linear), bytes, *b);
    if (!result.ok()) [[unlikely]] return result;
    if (s.tiled) {
      patch_tiled(s.tiled_dword, *b);
    } else {
      patch_linear(s.linear, *b);
    }
    return {};
  }
  static Side linear(uint32_t lo, uint32_t hi, uint32_t align) { return Side{false, Linear{lo, hi, 0, align}, 0}; }
  static Side tiled(uint32_t n) { return Side{true, Linear{0, 0, 0, 0}, n}; }

  // Sides in relocation order (source first).
  CsCheckResult sides(const Side* list, uint32_t n, uint64_t bytes) {
    for (uint32_t i = 0; i < n; ++i) {
      const CsCheckResult result = side(list[i], bytes);
      if (!result.ok()) [[unlikely]] return result;
    }
    return {};
  }

  CsCheckResult packet(uint32_t header) {
    const uint32_t cmd = header >> 28, sub = (header >> 20) & 0xFF;
    const uint64_t bytes = uint64_t{header & dma::kMaxCount} * 4;
    switch (cmd) {
      case dma::kCmdWrite: {
        const Side dst = sub == 0x08 ? tiled(1) : linear(1, 2, 3);
        return side(dst, bytes);
      }
      case dma::kCmdCopy: {
        const bool detile = (d(2) >> 31) != 0;
        switch (sub) {
          case 0x00: case 0x40: {
            const uint32_t align = sub == 0x00 ? 3 : 0;
            const Side list[2] = {linear(2, 4, align), linear(1, 3, align)};
            return sides(list, 2, bytes);
          }
          case 0x08: case 0x4C: {
            const Side t = tiled(1), l = linear(7, 8, 3);
            const Side list[2] = {detile ? t : l, detile ? l : t};
            return sides(list, 2, bytes);
          }
          case 0x41: {
            const Side list[2] = {linear(1, 2, 0), linear(4, 5, 0)};
            return sides(list, 2, 0);
          }
          case 0x44: {
            const Side list[3] = {linear(3, 6, 3), linear(1, 4, 3), linear(2, 5, 3)};
            return sides(list, 3, bytes);
          }
          case 0x48: case 0x4B: case 0x4F: {
            if (detile) [[unlikely]] return refuse(CsCheckReason::DmaPacket, h_);
            const Side list[3] = {linear(8, 9, 3), tiled(1), tiled(2)};
            return sides(list, 3, bytes);
          }
          case 0x49: {
            const Side t = tiled(1), l = linear(7, 8, 0);
            const Side list[2] = {detile ? t : l, detile ? l : t};
            return sides(list, 2, 0);
          }
          case 0x4D: {
            const Side list[2] = {tiled(1), tiled(4)};
            return sides(list, 2, 0);
          }
          default: return refuse(CsCheckReason::DmaPacket, h_);
        }
      }
      case dma::kCmdConstantFill: {
        const Side dst{false, Linear{1, 3, 16, 3}, 0};
        return side(dst, bytes);
      }
      case dma::kCmdNop: return {};
      default: return refuse(CsCheckReason::DmaPacket, h_);
    }
  }

  const CsCheckInput& in_;
  ArrayView<uint32_t> ib_;
  uint32_t h_ = 0;
  uint32_t next_ = 0;
};

}  // namespace

const char* cs_check_reason_name(CsCheckReason reason) {
  switch (reason) {
    case CsCheckReason::None: return "none";
    case CsCheckReason::Truncated: return "truncated packet";
    case CsCheckReason::Packet: return "packet type";
    case CsCheckReason::Opcode: return "opcode";
    case CsCheckReason::Count: return "packet count";
    case CsCheckReason::Relocation: return "relocation";
    case CsCheckReason::Bounds: return "buffer bounds";
    case CsCheckReason::Alignment: return "base alignment";
    case CsCheckReason::RegisterRange: return "register range";
    case CsCheckReason::Register: return "forbidden register";
    case CsCheckReason::Field: return "packet field";
    case CsCheckReason::ColourBuffer: return "colour buffer";
    case CsCheckReason::Depth: return "depth buffer";
    case CsCheckReason::Stencil: return "stencil buffer";
    case CsCheckReason::Htile: return "htile";
    case CsCheckReason::StreamOut: return "stream-out";
    case CsCheckReason::Texture: return "texture";
    case CsCheckReason::Resource: return "resource type";
    case CsCheckReason::Indirect: return "indirect draw";
    case CsCheckReason::Vline: return "vertical-line wait";
    case CsCheckReason::Crtc: return "unknown crtc";
    case CsCheckReason::DmaPacket: return "dma packet";
    case CsCheckReason::Geometry: return "tile config";
  }
  return "unknown";
}

bool cs_register_safe(const AmdEvergreenChip& chip, uint32_t reg) {
  return bitmap_safe(chip.cayman_path() ? kCaymanSafe : kEvergreenSafe, reg);
}

ArrayView<const uint32_t> cs_safe_registers(const AmdEvergreenChip& chip) {
  return chip.cayman_path() ? ArrayView<const uint32_t>(safe_registers::kCayman) : ArrayView<const uint32_t>(safe_registers::kEvergreen);
}

CsCheckResult cs_check_gfx_ib(const CsCheckInput& input) {
  if (input.chip == nullptr) [[unlikely]] return refuse(CsCheckReason::Geometry, 0);
  CsGeometry geometry;
  if (!cs_geometry_from_tile_config(input.tile_config, &geometry)) [[unlikely]] return refuse(CsCheckReason::Geometry, 0);
  GfxChecker checker(input, geometry);
  return checker.run();
}

CsCheckResult cs_check_dma_ib(const CsCheckInput& input) {
  if (input.chip == nullptr) [[unlikely]] return refuse(CsCheckReason::Geometry, 0);
  DmaChecker checker(input);
  return checker.run();
}

}  // namespace hardware::amd_evergreen
