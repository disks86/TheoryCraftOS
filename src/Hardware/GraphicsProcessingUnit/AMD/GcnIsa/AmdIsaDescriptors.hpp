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

// The buffer descriptors the ISA document defines (docs/Hardware/AMD/GcnShaderIsa.md 6.5, 5.9.1, 5.9.3): the MUBUF scratch descriptor
// that compilers build for private memory on GFX6 to GFX12, the GFX12.5 descriptor with its 57-bit base and 45-bit NumRecords, and the
// GFX13 descriptor with the same NumRecords split and the fifth (format) dword of formatted accesses.
//
// The general GFX6-GFX12 buffer, image and sampler descriptors belong to the device-family documents and units; the word-3 field
// positions used for the scratch descriptor are taken from those documents (SouthernSeaIslands / VolcanicIslandsPolaris / Vega / Navi1x /
// Navi2x / Navi3x / Navi4x register lists), as the status file records.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

enum class DescriptorStatus : uint8_t {
  Ok,
  NotOnLevel,      // the level does not use this descriptor (or has another layout)
  OutOfRange,      // an address, count or field value that does not fit its bits
  NotAllowed,      // wave32 before GFX10; wave64 on GFX12.5
};
const char* descriptor_status_name(DescriptorStatus status);

struct BufferDescriptor {
  uint32_t words[5] = {0, 0, 0, 0, 0};
  uint32_t dword_count = 4;    // 5 for a GFX13 formatted access (the format dword follows)
};

// The MUBUF scratch descriptor (6.5): the 64-bit base (below 2^48), NUM_RECORDS = 0xFFFFFFFF, ADD_TID_ENABLE, INDEX_STRIDE 64 (3) in
// wave64 or 32 (2) in wave32, SWIZZLE_ENABLE in the high word (bit 31 to GFX10.3; [31:30] = 1, 4-byte elements, on GFX11/12),
// ELEMENT_SIZE 4 bytes (1) on GFX6 to GFX8, RESOURCE_LEVEL 1 on GFX10/10.3 and OOB_SELECT raw (3) from GFX10. Every other field is 0:
// scratch is accessed with untyped loads and stores, and the data format must stay 0 with ADD_TID_ENABLE. GFX12.5 and GFX13 have no MUBUF
// scratch (architected flat scratch, a different descriptor): NotOnLevel.
[[nodiscard]] DescriptorStatus scratch_buffer_descriptor(const IsaTarget& target, uint64_t base, bool wave32, BufferDescriptor* out);

// GFX12.5 (5.9.1): base [56:0], NumRecords [63:57] = [6:0], [95:64] = [38:7], [101:96] = [44:39], [107:102] zero, the 16-bit stride field
// (stride and its scale) at [123:108], the four flag bits of llvm.amdgcn.make.buffer.rsrc at [127:124] (taken to be SWIZZLE_ENABLE [124],
// OOB_SELECT [125] and TYPE [127:126] as on GFX13: unverified).
struct Gfx125BufferArgs {
  uint64_t base = 0;           // below 2^57
  uint64_t num_records = 0;    // below 2^45
  uint16_t stride_field = 0;   // the raw 16 bits
  uint8_t flags = 0;           // 4 bits
};
[[nodiscard]] DescriptorStatus gfx125_buffer_descriptor(const IsaTarget& target, const Gfx125BufferArgs& args, BufferDescriptor* out);

// GFX13 (5.9.3, Navi4x.Gfx13Registers.md): BASE_ADDRESS [47:0] (bits [56:48] are not named: the base must be below 2^48), NUM_RECORDS_1
// word1 [31:25] = NumRecords [6:0], NUM_RECORDS_2 word 2 = [38:7], NUM_RECORDS_3 word3 [5:0] = [44:39], WRITE_COMPRESS_ENABLE [6],
// COMPRESSION_EN [7], COMPRESSION_ACCESS_MODE [9:8], STRIDE [25:12], STRIDE_SCALE [27:26], SWIZZLE_ENABLE [28], OOB_SELECT [29], TYPE
// [31:30] = 0. A formatted access (buffer_load_format / buffer_store_format) adds dword 4: DST_SEL_X..W [11:0] and FORMAT [18:12].
struct Gfx13BufferArgs {
  uint64_t base = 0;
  uint64_t num_records = 0;
  bool write_compress_enable = false, compression_en = false;
  uint8_t compression_access_mode = 0;   // 2 bits
  uint16_t stride = 0;                   // 14 bits
  uint8_t stride_scale = 0;              // 2 bits
  bool swizzle_enable = false, oob_select = false;
  bool formatted = false;                // add the format dword
  uint8_t dst_sel[4] = {4, 5, 6, 7};     // SQ_SEL_X, _Y, _Z, _W (3 bits each)
  uint8_t format = 0;                    // 7 bits (GFX13_FORMAT)
};
[[nodiscard]] DescriptorStatus gfx13_buffer_descriptor(const IsaTarget& target, const Gfx13BufferArgs& args, BufferDescriptor* out);

// NumRecords of a GFX12.5 or GFX13 descriptor (the 45-bit split both share). Empty on other levels.
[[nodiscard]] Optional<uint64_t> buffer_num_records_45(const IsaTarget& target, const BufferDescriptor& descriptor);

}  // namespace hardware::amd_isa
