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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaBinary.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_isa {

namespace {

constexpr bool between(const IsaTarget& t, GfxLevel first, GfxLevel last) {
  return at_least(t, first) && static_cast<uint8_t>(t.level) <= static_cast<uint8_t>(last);
}

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

constexpr uint32_t kStatsMagic = 0x41534941u;   // "AISA"
constexpr uint16_t kStatsVersion = 1;

}  // namespace

const char* binary_status_name(BinaryStatus status) {
  switch (status) {
    case BinaryStatus::Ok: return "ok";
    case BinaryStatus::OutOfMemory: return "out of memory";
    case BinaryStatus::BadFixup: return "bad fixup";
    case BinaryStatus::NotOnTarget: return "not on target";
    case BinaryStatus::TooLarge: return "too large";
    case BinaryStatus::BadCode: return "bad code";
  }
  return "?";
}

// ---------------------------------------------------------------- code layout

LoopAlignment emit_loop_alignment(AmdIsaAssembler& code, uint32_t loop_dwords) {
  LoopAlignment result;
  if (code.status() != EncodeStatus::Ok || loop_dwords == 0) return result;
  constexpr uint32_t kLineDwords = kInstructionCacheLine / 4;
  const uint32_t aligned_lines = (loop_dwords + kLineDwords - 1) / kLineDwords;
  // GFX10.3 to GFX11.x: tell the prefetcher how many lines the loop needs (mode 1: 3 lines, mode 2: 2 lines).
  if (between(code.target(), GfxLevel::Gfx10_3, GfxLevel::Gfx11_7) && (aligned_lines == 2 || aligned_lines == 3)) {
    code.sopp(Sopp::s_inst_prefetch, aligned_lines == 3 ? 1 : 2);
    result.prefetch = code.status() == EncodeStatus::Ok;
  }
  const uint32_t position = code.size() % kLineDwords;
  const uint32_t lines_here = (position + loop_dwords + kLineDwords - 1) / kLineDwords;
  if (position != 0 && lines_here > aligned_lines) {
    for (uint32_t i = position; i < kLineDwords; ++i) code.sopp(Sopp::s_nop, 0);
  }
  return result;
}

void emit_loop_exit(AmdIsaAssembler& code, const LoopAlignment& alignment) {
  if (alignment.prefetch) code.sopp(Sopp::s_inst_prefetch, 3);
}

void emit_code_end(AmdIsaAssembler& code) {
  for (uint32_t i = 0; i < kCodeEndMarkers; ++i) code.sopp(Sopp::s_code_end, 0);
}

void emit_data_address(AmdIsaAssembler& code, uint32_t sdst_pair, uint32_t data_offset, List<PcFixup>& fixups) {
  if (code.status() != EncodeStatus::Ok) return;
  if ((sdst_pair & 1u) != 0 || sdst_pair >= 104) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  code.sop1(Sop1::s_getpc_b64, sgpr(sdst_pair), Operand());
  PcFixup fixup;
  fixup.pc_dword = code.size();
  fixup.literal_dword = code.size() + 1;
  fixup.data_offset = data_offset;
  code.sop2(Sop2::s_add_u32, sgpr(sdst_pair), sgpr(sdst_pair), literal(0));
  code.sop2(Sop2::s_addc_u32, sgpr(sdst_pair + 1), sgpr(sdst_pair + 1), inline_int(0));
  if (code.status() != EncodeStatus::Ok) [[unlikely]] return;
  if (!fixups.append(ArrayView<const PcFixup>(&fixup, 1))) [[unlikely]] code.set_error(EncodeStatus::OutOfMemory);
}

void emit_relocated_constant(AmdIsaAssembler& code, uint32_t sdst, RelocKind kind, List<Relocation>& relocations) {
  if (code.status() != EncodeStatus::Ok) return;
  code.sop1(Sop1::s_mov_b32, sgpr(sdst), literal(0));
  if (code.status() != EncodeStatus::Ok) [[unlikely]] return;
  const Relocation r{code.size() - 1, kind};
  if (!relocations.append(ArrayView<const Relocation>(&r, 1))) [[unlikely]] code.set_error(EncodeStatus::OutOfMemory);
}

BinaryStatus build_binary(const IsaTarget& target, ArrayView<const uint32_t> code, ArrayView<const PcFixup> fixups, ArrayView<const uint32_t> data,
                          ArrayView<const Relocation> relocations, bool code_end_markers, ShaderBinary& out) {
  out.words.clear();
  out.relocations.clear();
  out.code_bytes = out.data_offset = out.upload_bytes = 0;
  if (validate_code(target, code).status != DecodeStatus::Ok) [[unlikely]] return BinaryStatus::BadCode;
  const uint16_t code_end = opcode_of(Sopp::s_code_end, opcode_column(target.level));
  if (code_end_markers && (below(target, GfxLevel::Gfx10) || code_end == kNo)) [[unlikely]] return BinaryStatus::NotOnTarget;
  const uint64_t code_dwords = code.size() + (code_end_markers ? kCodeEndMarkers : 0u);
  const uint64_t total_bytes = (code_dwords + data.size()) * 4;
  // The upload padding must fit 32 bits as well.
  if (total_bytes > UINT32_MAX - 4096) [[unlikely]] return BinaryStatus::TooLarge;
  const uint64_t data_bytes = data.size() * 4;
  for (const PcFixup& f : fixups) {
    if (f.literal_dword >= code.size() || f.pc_dword > code.size() || f.data_offset >= data_bytes) [[unlikely]] return BinaryStatus::BadFixup;
  }
  for (const Relocation& r : relocations) {
    if (r.dword >= code.size()) [[unlikely]] return BinaryStatus::BadFixup;
  }
  if (!out.words.reserve(code_dwords + data.size()) || !out.words.append(code) || !out.relocations.append(relocations)) [[unlikely]] {
    out.words.clear();
    out.relocations.clear();
    return BinaryStatus::OutOfMemory;
  }
  if (code_end_markers) {
    const uint32_t marker = 0xBF800000u | uint32_t{code_end} << 16;
    for (uint32_t i = 0; i < kCodeEndMarkers; ++i) (void)out.words.append(ArrayView<const uint32_t>(&marker, 1));   // reserved above
  }
  (void)out.words.append(data);   // reserved above
  out.code_bytes = static_cast<uint32_t>(code_dwords * 4);
  out.data_offset = out.code_bytes;
  out.upload_bytes = upload_size(target, static_cast<uint32_t>(total_bytes));
  for (const PcFixup& f : fixups) out.words[f.literal_dword] = out.data_offset + f.data_offset - f.pc_dword * 4u;
  return BinaryStatus::Ok;
}

bool apply_relocations(const ShaderBinary& binary, uint64_t address, const RelocValues& values, ArrayView<uint32_t> words) {
  if ((address & (kShaderAlignment - 1)) != 0 || words.size() < binary.words.count()) [[unlikely]] return false;
  const uint64_t data = address + binary.data_offset;
  for (const Relocation& r : binary.relocations) {
    uint32_t value = 0;
    switch (r.kind) {
      case RelocKind::ConstDataLo: value = static_cast<uint32_t>(data); break;
      case RelocKind::ConstDataHi: value = static_cast<uint32_t>(data >> 32); break;
      case RelocKind::ScratchLo: value = static_cast<uint32_t>(values.scratch_address); break;
      case RelocKind::ScratchHi: value = static_cast<uint32_t>(values.scratch_address >> 32); break;
      case RelocKind::AbortBufferLo: value = static_cast<uint32_t>(values.abort_buffer); break;
      case RelocKind::AbortBufferHi: value = static_cast<uint32_t>(values.abort_buffer >> 32); break;
      case RelocKind::AbortBufferSize: value = values.abort_buffer_size; break;
    }
    if (r.dword >= words.size()) [[unlikely]] return false;
    words[r.dword] = value;
  }
  return true;
}

// ---------------------------------------------------------------- upload rules

uint32_t upload_size(const IsaTarget& target, uint32_t bytes) {
  const uint32_t line = at_least(target, GfxLevel::Gfx11) ? 128u : kInstructionCacheLine;
  const uint32_t distance = at_least(target, GfxLevel::Gfx10) ? 3u * line : 0u;
  return align_up(bytes + distance, line);
}

Optional<uint32_t> inst_pref_size(const IsaTarget& target, uint32_t code_bytes) {
  if (below(target, GfxLevel::Gfx11)) return {};
  const uint32_t lines = (code_bytes + 127) / 128;
  const uint32_t cap = at_least(target, GfxLevel::Gfx12) ? 128u : 63u;
  return lines < cap ? lines : cap;
}

uint32_t scratch_bytes_rounded(const IsaTarget& target, uint32_t bytes) {
  const uint32_t granule = limits(target).scratch_wave_granule;
  return bytes > UINT32_MAX - granule ? UINT32_MAX / granule * granule : align_up(bytes, granule);
}

// ---------------------------------------------------------------- statistics

bool write_stats(const ShaderStats& s, ArrayView<uint8_t> out) {
  if (out.size() < kStatsBytes) [[unlikely]] return false;
  ByteWriter w(out.first(kStatsBytes));
  w.le32(kStatsMagic);
  w.le16(kStatsVersion);
  w.le16(kStatsBytes);
  w.u8(static_cast<uint8_t>(s.level));
  w.u8(static_cast<uint8_t>(s.cdna));
  w.u8(s.wave32 ? 1 : 0);
  w.u8(s.float_mode);
  w.le16(s.num_sgprs);
  w.le16(s.num_vgprs);
  w.le16(s.num_shared_vgprs);
  w.le16(0);
  w.le32(s.scratch_bytes_per_wave);
  w.le32(s.lds_bytes);
  w.le32(s.rsrc1);
  w.le32(s.rsrc2);
  w.le32(s.rsrc3);
  w.le32(s.code_bytes);
  w.le32(s.upload_bytes);
  return w.ok() && w.position() == kStatsBytes;
}

bool parse_stats(ArrayView<const uint8_t> in, ShaderStats* out) {
  ByteReader r(in);
  const uint32_t magic = r.le32();
  const uint16_t version = r.le16(), size = r.le16();
  const uint8_t level = r.u8(), cdna = r.u8(), wave32 = r.u8(), float_mode = r.u8();
  ShaderStats s;
  s.num_sgprs = r.le16();
  s.num_vgprs = r.le16();
  s.num_shared_vgprs = r.le16();
  const uint16_t zero = r.le16();
  s.scratch_bytes_per_wave = r.le32();
  s.lds_bytes = r.le32();
  s.rsrc1 = r.le32();
  s.rsrc2 = r.le32();
  s.rsrc3 = r.le32();
  s.code_bytes = r.le32();
  s.upload_bytes = r.le32();
  if (!r.ok()) [[unlikely]] return false;
  if (magic != kStatsMagic || version != kStatsVersion || size != kStatsBytes || zero != 0) [[unlikely]] return false;
  if (level >= kGfxLevelCount || cdna > static_cast<uint8_t>(Cdna::Gfx950) || wave32 > 1) [[unlikely]] return false;
  s.level = static_cast<GfxLevel>(level);
  s.cdna = static_cast<Cdna>(cdna);
  s.wave32 = wave32 != 0;
  s.float_mode = float_mode;
  if (s.cdna != Cdna::None && s.level != GfxLevel::Gfx9) [[unlikely]] return false;
  IsaTarget t;
  t.level = s.level;
  t.cdna = s.cdna;
  const IsaLimits l = limits(t);
  if (s.wave32 && !l.wave32) [[unlikely]] return false;
  if (!s.wave32 && !l.wave64) [[unlikely]] return false;
  if (s.num_vgprs > l.max_vgprs || s.num_shared_vgprs > l.max_vgprs || s.num_sgprs > l.max_sgprs_per_wave) [[unlikely]] return false;
  if (s.scratch_bytes_per_wave % l.scratch_wave_granule != 0 || s.lds_bytes > l.lds_bytes) [[unlikely]] return false;
  if (s.code_bytes == 0 || s.code_bytes % 4 != 0 || s.code_bytes > s.upload_bytes || s.upload_bytes % kInstructionCacheLine != 0) [[unlikely]] {
    return false;
  }
  *out = s;
  return true;
}

bool decode_config_registers(const IsaTarget& target, bool wave32, ArrayView<const uint32_t> pairs, ConfigRegisters* out) {
  if (pairs.size() % 2 != 0) [[unlikely]] return false;
  const IsaLimits l = limits(target);
  if ((wave32 && !l.wave32) || (!wave32 && !l.wave64)) [[unlikely]] return false;
  // RSRC1 of PS, VS, GS, ES, HS, LS (PGM_LO + 8) and compute; RSRC2 follows each.
  constexpr uint32_t kRsrc1[7] = {0xB028, 0xB128, 0xB228, 0xB328, 0xB428, 0xB528, 0xB848};
  constexpr uint32_t kComputeRsrc2 = 0xB84C, kSpiTmpringSize = 0x286E8, kComputeTmpringSize = 0xB860;
  const uint32_t vgpr_unit = wave32 ? 8u : 4u;
  // TMPRING_SIZE.WAVESIZE (11.4): [24:12] up to GFX10.3, [26:12] on GFX11, [29:12] from GFX12.
  const uint32_t wavesize_bits = at_least(target, GfxLevel::Gfx12) ? 18u : at_least(target, GfxLevel::Gfx11) ? 15u : 13u;
  ConfigRegisters c;
  for (uint64_t i = 0; i < pairs.size(); i += 2) {
    const uint32_t reg = pairs[i], value = pairs[i + 1];
    bool known = false;
    for (const uint32_t rsrc1 : kRsrc1) {
      if (reg == rsrc1) {
        c.rsrc1 = value;
        c.num_vgprs = static_cast<uint16_t>(((value & 0x3Fu) + 1) * vgpr_unit);
        c.num_sgprs = static_cast<uint16_t>((((value >> 6) & 0xFu) + 1) * 8);
        c.float_mode = static_cast<uint8_t>(value >> 12);
        known = true;
      } else if (reg == rsrc1 + 4) {
        c.rsrc2 = value;
        c.scratch_enabled = (value & 1u) != 0;
        if (reg == kComputeRsrc2) c.lds_bytes = ((value >> 15) & 0x1FFu) * l.lds_size_unit;
        known = true;
      }
    }
    if (reg == kSpiTmpringSize || reg == kComputeTmpringSize) {
      c.scratch_bytes_per_wave = ((value >> 12) & ((1u << wavesize_bits) - 1)) * l.scratch_wave_granule;
      known = true;
    }
    c.unknown += !known;
  }
  *out = c;
  return true;
}

}  // namespace hardware::amd_isa
