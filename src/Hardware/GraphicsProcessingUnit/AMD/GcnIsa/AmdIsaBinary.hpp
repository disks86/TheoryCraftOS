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

// The shader binary and its upload (docs/Hardware/AMD/GcnShaderIsa.md 10.2 and 10.3):
//
//   - loop alignment with s_nop 0 to the 64-byte instruction cache line, with s_inst_prefetch around loops of 2 or 3 lines on GFX10.3 to
//     GFX11 (never on GFX10, where it may hang);
//   - the five s_code_end markers after the code (GFX10+);
//   - constant data after the code, reached with s_getpc_b64 and a literal offset that build_binary() patches (PcFixup);
//   - relocations (a dword the driver patches at upload: the constant data address, the scratch address words, the shader-abort
//     buffer address and size);
//   - the upload size padded for the instruction prefetcher, the 256-byte placement, RSRC3/RSRC4.INST_PREF_SIZE, the rounding of the
//     scratch size per wave;
//   - the statistics header stored with a binary (register counts, scratch, LDS, float mode, RSRC1-3), with a strict parser, and the
//     decoding of the "config register" pairs of LLVM-produced binaries.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

inline constexpr uint32_t kShaderAlignment = 256;        // PGM_LO holds address >> 8 (10.1)
inline constexpr uint32_t kInstructionCacheLine = 64;    // bytes (10.2)
inline constexpr uint32_t kCodeEndMarkers = 5;

// ---------------------------------------------------------------- code layout (10.2)

struct LoopAlignment {
  bool prefetch = false;   // an s_inst_prefetch was emitted before the loop: the exit restores the default
};
// Before a loop of `loop_dwords` (its estimated size): on GFX10.3 to GFX11.x an s_inst_prefetch 1 (3 lines) or 2 (2 lines) when the
// loop spans 2 or 3 cache lines aligned; then s_nop 0 up to the next 64-byte line when that makes the loop span fewer lines. The loop
// head follows (label() it). On levels without a prefetcher hint nothing but the padding is emitted.
LoopAlignment emit_loop_alignment(AmdIsaAssembler& code, uint32_t loop_dwords);
// At the loop exit: s_inst_prefetch 3 (the default) if the head emitted a prefetch mode.
void emit_loop_exit(AmdIsaAssembler& code, const LoopAlignment& alignment);
// Five s_code_end after the last instruction (GFX10+; NotOnTarget before).
void emit_code_end(AmdIsaAssembler& code);

// s_getpc_b64 sdst; s_add_u32 sdst, sdst, <offset>; s_addc_u32 sdst+1, sdst+1, 0: the address of byte `data_offset` of the constant
// data. The offset literal is filled in by build_binary() once the data's place is known.
struct PcFixup {
  uint32_t literal_dword = 0;   // the s_add_u32 literal
  uint32_t pc_dword = 0;        // the dword s_getpc_b64 returns the address of (the one after it)
  uint32_t data_offset = 0;     // bytes into the constant data
};
void emit_data_address(AmdIsaAssembler& code, uint32_t sdst_pair, uint32_t data_offset, List<PcFixup>& fixups);

enum class RelocKind : uint8_t { ConstDataLo, ConstDataHi, ScratchLo, ScratchHi, AbortBufferLo, AbortBufferHi, AbortBufferSize };
struct Relocation {
  uint32_t dword = 0;           // the dword of the code to patch
  RelocKind kind = RelocKind::ConstDataLo;
};
// s_mov_b32 sdst, <patched at upload>; records the relocation of the literal.
void emit_relocated_constant(AmdIsaAssembler& code, uint32_t sdst, RelocKind kind, List<Relocation>& relocations);

enum class BinaryStatus : uint8_t {
  Ok,
  OutOfMemory,
  BadFixup,        // a fixup or relocation outside the code, or a data offset outside the data
  NotOnTarget,     // s_code_end markers before GFX10
  TooLarge,        // the binary does not fit the 32-bit offsets
  BadCode,         // the code does not decode (validate_code)
};
const char* binary_status_name(BinaryStatus status);

struct ShaderBinary {
  explicit ShaderBinary(allocators::IAllocator& allocator) : words(allocator), relocations(allocator) {}
  List<uint32_t> words;           // code, markers, constant data
  List<Relocation> relocations;
  uint32_t code_bytes = 0;        // the instructions and markers
  uint32_t data_offset = 0;       // bytes from the start
  uint32_t upload_bytes = 0;      // the size to allocate and upload (prefetch padding included)
};

// Lays out `code` (validated with validate_code first), the s_code_end markers when asked, then `data`; patches the PC-relative fixups
// and keeps the relocations.
[[nodiscard]] BinaryStatus build_binary(const IsaTarget& target, ArrayView<const uint32_t> code, ArrayView<const PcFixup> fixups,
                                        ArrayView<const uint32_t> data, ArrayView<const Relocation> relocations, bool code_end_markers,
                                        ShaderBinary& out);

struct RelocValues {
  uint64_t scratch_address = 0;
  uint64_t abort_buffer = 0;
  uint32_t abort_buffer_size = 0;
};
// Writes the relocations for a binary placed at `address` (which must be 256-byte aligned) into `words` (a copy of binary.words, or the
// mapped upload). False for a misaligned address or a view shorter than the binary.
[[nodiscard]] bool apply_relocations(const ShaderBinary& binary, uint64_t address, const RelocValues& values, ArrayView<uint32_t> words);

// ---------------------------------------------------------------- upload rules (10.2)

// align(size + 3 lines, line): lines of 64 bytes, 128 from GFX11; no prefetch distance before GFX10.
uint32_t upload_size(const IsaTarget& target, uint32_t code_and_data_bytes);
// INST_PREF_SIZE (GFX11+): ceil(code bytes / 128), at most 63 on GFX11.x, 128 from GFX12. Empty before GFX11.
[[nodiscard]] Optional<uint32_t> inst_pref_size(const IsaTarget& target, uint32_t code_bytes);
// The scratch bytes per wave as the binary records it: rounded up to 1024 bytes (256 from GFX11).
uint32_t scratch_bytes_rounded(const IsaTarget& target, uint32_t bytes_per_wave);

// ---------------------------------------------------------------- statistics (10.3)

struct ShaderStats {
  GfxLevel level = GfxLevel::Gfx6;
  Cdna cdna = Cdna::None;
  bool wave32 = false;
  uint8_t float_mode = 0;
  uint16_t num_sgprs = 0, num_vgprs = 0, num_shared_vgprs = 0;
  uint32_t scratch_bytes_per_wave = 0, lds_bytes = 0;
  uint32_t rsrc1 = 0, rsrc2 = 0, rsrc3 = 0;
  uint32_t code_bytes = 0, upload_bytes = 0;
};

// The header layout (little-endian, 48 bytes): "AISA" magic, version 1, header size 48, level, CDNA core, wave32, float mode, SGPRs,
// VGPRs, shared VGPRs, a zero word, scratch bytes per wave, LDS bytes, RSRC1, RSRC2, RSRC3, code bytes, upload bytes.
inline constexpr uint32_t kStatsBytes = 48;
[[nodiscard]] bool write_stats(const ShaderStats& stats, ArrayView<uint8_t> out);
// Parses and checks a header: magic, version and size, a known level and CDNA core, wave32 only where the level has it, register counts
// within the level's limits, scratch a multiple of its granule, code within the upload size. False for anything else.
[[nodiscard]] bool parse_stats(ArrayView<const uint8_t> in, ShaderStats* out);

// The "config register" pairs (address, value) of an LLVM-produced binary's note: RSRC1 of any stage gives VGPRs = (field + 1) * 4
// (* 8 for wave32 on GFX10+), SGPRs = (field + 1) * 8 and the float mode; RSRC2 is kept (compute: LDS_SIZE); the TMPRING_SIZE
// registers give the scratch per wave. Registers it does not know are counted, not refused.
struct ConfigRegisters {
  uint16_t num_vgprs = 0, num_sgprs = 0;
  uint8_t float_mode = 0;
  uint32_t rsrc1 = 0, rsrc2 = 0;
  uint32_t lds_bytes = 0, scratch_bytes_per_wave = 0;
  bool scratch_enabled = false;
  uint32_t unknown = 0;
};
[[nodiscard]] bool decode_config_registers(const IsaTarget& target, bool wave32, ArrayView<const uint32_t> pairs, ConfigRegisters* out);

}  // namespace hardware::amd_isa
