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

// The command streams that start NPU jobs (VipNpu.md 10.1, 10.3, 10.4, 7.5; VipNpu.VendorReference.md 1 and 4), written with the GC unit's
// bounds-checked command writer. A job is started by the LOAD_STATE of its descriptor's GPU address into PS_NN_INST_ADDR or PS_TP_INST_ADDR;
// the few states before it are the ones both drivers write. The kernel ring (GC unit) adds the cache flush, the completion event and the
// return link after the stream.
//
// Two forms of every job start:
//   - Mesa's (the default): OCB remap 0/0, GL_NN_CONFIG or GL_TP_CONFIG + GL_UNK03950, the instruction address, and PS_UNK10A4 = 0 after an NN
//     job and after the last TP descriptor of an operation.
//   - galcore's (`JobForm::Vendor`, the stored i.MX 8M Plus jobs): GL_SRAM_REMAP_ADDRESS (twice before an NN job and before the first TP
//     descriptor, once before each later one), OCB remap, GL_NN_CONFIG / GL_TP_CONFIG, GL_UNK03950, GL_SHADER_INDEX = 0, the address.
//
// Every writer error (no room, a misaligned descriptor) marks the writer failed; callers check VivGcCommandWriter::ok() once at the end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"

namespace hardware::viv_vip {

enum class JobForm : uint8_t { Mesa, Vendor };

// GL_FLUSH_CACHE bits (5.6) and the values the NPU streams use.
inline constexpr uint32_t kFlushDepth = 1u << 0, kFlushColor = 1u << 1, kFlushShaderL1 = 1u << 5, kFlushUnk10 = 1u << 10,
                          kFlushUnk11 = 1u << 11;
inline constexpr uint32_t kEpilogueFlush = kFlushDepth | kFlushColor | kFlushShaderL1 | kFlushUnk10 | kFlushUnk11;   // 0xC23 (10.3)
// GL_UNK03950 bit 3: written before each TP descriptor of a multi-core pad, ReLU or absolute-value operation but the last (5.5).
inline constexpr uint32_t kUnk03950MoreCores = 0x8;
// PS_TP_INST_ADDR bit 0: more TP descriptors of the same operation follow on other cores (5.5).
inline constexpr uint32_t kTpMoreCores = 0x1;
// The values of the first-submission block (7.5).
inline constexpr uint32_t kPaSystemModeValue = 0x11, kGlApiModeOpenCl = 2;

struct JobOptions {
  JobForm form = JobForm::Mesa;
  uint32_t nn_config = 0x10;                   // GL_NN_CONFIG (VivVipChip::nn_config is the vendor rule)
  uint32_t sram_remap = kSramWindowBase;       // GL_SRAM_REMAP_ADDRESS in the vendor form
  bool shifted_instruction_address = false;    // customer 0x85 layout: address >> 6 in bits 25:0
};

// The value of an instruction-address register for a 64-byte aligned descriptor address and the low flag bits (5.5).
// False when the address is not 64-byte aligned or `flags` does not fit bits 4:0.
[[nodiscard]] bool instruction_address(uint32_t descriptor_address, uint32_t flags, bool shifted, uint32_t* value);

// One NN job (10.4).
void append_nn_job(viv_gc::VivGcCommandWriter& writer, uint32_t descriptor_address, const JobOptions& options);

// TP descriptor `index` of an operation that uses `count` descriptors (one per TP core used; 10.4). `marks_unk03950`: the operation is
// one of those that write GL_UNK03950 = 8 before its non-last descriptors (pad, ReLU and absolute value in Mesa; galcore's 3-core fully
// connected job). The flag rule is the vendor's: bit 0 and GL_UNK03950 on index < count - 1 (Open gaps: Mesa compares with the chip's core
// count). After the last descriptor PS_UNK10A4 = 0 follows (Mesa form) - the vendor form writes it once after the operation too.
void append_tp_job(viv_gc::VivGcCommandWriter& writer, uint32_t descriptor_address, uint32_t index, uint32_t count, bool marks_unk03950,
                   const JobOptions& options);

// The end of a stream (10.3 step 3): GL_FLUSH_CACHE = 0xC23, twice. Mesa's two zero words after it are left out (10.1).
void append_epilogue(viv_gc::VivGcCommandWriter& writer);

// The block Mesa submits once before its first job (7.5): PA_SYSTEM_MODE = 0x11, GL_API_MODE = 2. Not needed for NN and TP descriptors;
// this unit does not emit it unless asked (status file).
void append_first_submission(viv_gc::VivGcCommandWriter& writer);

}  // namespace hardware::viv_vip
