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

// Compute launch on KEPLER_COMPUTE_A/B (classes 0xa0c0 / 0xa1c0, docs/Hardware/Nvidia/NVE0Kepler.md 11.7 and the QMD 00_06 table of
// NVE0Kepler.MethodsOther.md):
//   - nvk_compute_bind: SET_OBJECT with the chip's compute class on a PGRAPH subchannel (0-3; Mesa uses 1, 10.7).
//   - nvk_compute_setup: the once-per-channel state of 11.7 step 1 in the document's order: SET_SHADER_LOCAL_MEMORY_A/B (the scratch
//     buffer), NON_THROTTLED A/B/C and THROTTLED A/B/C with the per-SM size (scratch / SM count, low word rounded down to 0x8000) and
//     MAX_SM_COUNT 0xff, the local and shared windows (0xff << 24, 0xfe << 24), SET_PROGRAM_REGION (CODE_ADDRESS, the shader heap),
//     SET_SPA_VERSION with the chip's value (optional: it only informs NVIDIA's simulators), and on GK110+ SET_CWD_REF_COUNTER for
//     counters 63 down to 0 with VALUE 0x380, then SERIALIZE.
//   - nvk_qmd_build: the 256-byte QMD of step 2 from a launch description: the cache invalidations, FE_SYSMEMBAR / L1_SYSMEMBAR,
//     NO_CHECK, SASS version 0x30, the program offset, grid and block, shared memory (rounded up to 0x100) within the L1 split, local
//     memory and the CRS size 0x800, the L1 configuration, the register and barrier counts, the eight constant-buffer slots with their
//     VALID bits, the two release semaphores; QMD_VERSION 6, QMD_MAJOR_VERSION 0.
//   - nvk_compute_launch: step 3, SEND_PCAS_A = QMD address >> 8, SEND_SIGNALING_PCAS_B = INVALIDATE | SCHEDULE, then SERIALIZE.
//   - nvk_compute_indirect_patch: step 4 on a copy-engine channel: the grid dimensions copied from an indirect buffer into the QMD
//     (8 bytes at QMD offset 48 and 4 bytes at offset 54), the second copy carrying a semaphore release for the compute channel to
//     acquire before its launch.
//
// SERIALIZE is written as the class's WAIT_FOR_IDLE (0x0110): the document names SERIALIZE without an offset, and WAIT_FOR_IDLE is the
// method of the 0xa0c0 table that waits for earlier work (see the status file's decisions). Every request is checked against the
// QMD field widths and the limits of 11.7 before anything is written; a group that does not fit is taken back whole. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCeMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_kepler {

// Mesa's subchannel convention (10.7): 1 = compute.
inline constexpr uint32_t kNvKeplerComputeSubchannel = 1;
inline constexpr uint32_t kNvKeplerQmdBytes = 256;
inline constexpr uint32_t kNvKeplerQmdWords = kNvKeplerQmdBytes / 4;
inline constexpr uint32_t kNvKeplerQmdAlignment = 256;
inline constexpr uint32_t kNvKeplerQmdConstantBuffers = 8;          // CONSTANT_BUFFER_VALID bits 647:640
inline constexpr uint32_t kNvKeplerQmdConstantBufferMaxBytes = 0x10000;   // 64 KiB (11.7 step 2)
inline constexpr uint32_t kNvKeplerQmdConstantBufferAlignment = 256;
inline constexpr uint32_t kNvKeplerComputeLocalWindow = 0xffu << 24;
inline constexpr uint32_t kNvKeplerComputeSharedWindow = 0xfeu << 24;
inline constexpr uint32_t kNvKeplerComputeMaxSmCount = 0xff;
inline constexpr uint32_t kNvKeplerComputeLocalGranule = 0x8000;
inline constexpr uint32_t kNvKeplerQmdSassVersion = 0x30;
inline constexpr uint32_t kNvKeplerQmdCrsBytes = 0x800;
inline constexpr uint32_t kNvKeplerQmdVersion = 6;                  // 00_06
inline constexpr uint32_t kNvKeplerQmdMajorVersion = 0;
inline constexpr uint32_t kNvKeplerQmdGridOffset = 48;              // CTA_RASTER_WIDTH (bit 384)
inline constexpr uint32_t kNvKeplerQmdGridDepthOffset = 54;         // CTA_RASTER_DEPTH (bit 432)
inline constexpr uint32_t kNvKeplerCwdRefCounters = 64;
inline constexpr uint32_t kNvKeplerCwdRefValue = 0x380;

struct NvKeplerComputeSetup {
  uint64_t scratch_address = 0;   // TEMP_ADDRESS: GPU VA of the scratch (local memory) buffer, below 2^40
  uint64_t scratch_bytes = 0;     // the whole buffer; divided between the SMs
  uint32_t sm_count = 0;          // SMs (TPCs) of the chip, from the PGRAPH counts (7.6)
  uint64_t code_address = 0;      // CODE_ADDRESS: the shader heap, below 2^40; QMD PROGRAM_OFFSET counts from it
  bool spa_version = true;        // write SET_SPA_VERSION (no effect on real hardware, 11.7 step 1)
};

// The per-SM local memory size of 11.7 step 1: scratch / SM count with the low word rounded down to 0x8000.
[[nodiscard]] uint64_t nvk_compute_local_per_sm(uint64_t scratch_bytes, uint32_t sm_count);

enum class NvKeplerL1Config : uint8_t { Shared16K = 1, Shared32K = 2, Shared48K = 3 };

struct NvKeplerQmdConstantBuffer {
  uint64_t address = 0;           // GPU VA, 256-byte aligned, below 2^40
  uint32_t bytes = 0;             // 0: the slot is not valid; at most 64 KiB
  bool invalidate = false;        // CONSTANT_BUFFER_INVALIDATE: drop cached contents of this slot at launch
};

struct NvKeplerQmdRelease {
  bool enable = false;
  uint64_t address = 0;           // GPU VA below 2^40: 4-byte aligned (one word) or 16-byte aligned (four words)
  uint32_t payload = 0;
  bool one_word = true;           // STRUCTURE_SIZE ONE_WORD; false: the four-word report
  bool reduction = false;
  uint32_t reduction_op = 0;      // RELEASE*_REDUCTION_OP: RED_ADD 0 ... RED_XOR 7
  bool reduction_signed = false;  // RELEASE*_REDUCTION_FORMAT SIGNED_32
};

struct NvKeplerComputeLaunch {
  uint32_t program_offset = 0;    // from CODE_ADDRESS
  uint32_t grid[3] = {1, 1, 1};   // CTA_RASTER_WIDTH (32 bits), HEIGHT, DEPTH (16 bits)
  uint32_t block[3] = {1, 1, 1};  // CTA_THREAD_DIMENSION0..2 (16 bits each)
  uint32_t shared_bytes = 0;      // rounded up to 0x100; within the L1 configuration's shared memory
  uint32_t local_low_bytes = 0;   // SHADER_LOCAL_MEMORY_LOW_SIZE, from the shader header (24 bits)
  uint32_t local_high_bytes = 0;  // SHADER_LOCAL_MEMORY_HIGH_SIZE (24 bits)
  NvKeplerL1Config l1 = NvKeplerL1Config::Shared48K;
  uint32_t registers = 0;         // REGISTER_COUNT (8 bits)
  uint32_t barriers = 0;          // BARRIER_COUNT (5 bits)
  bool throttled = false;
  bool eight_byte_banks = false;  // SHARED_MEMORY_BANK_MAPPING EIGHT_BYTES_PER_BANK
  bool sampler_via_header_index = false;
  bool invalidate_texture_headers = false;
  bool invalidate_texture_samplers = false;
  bool invalidate_texture_data = false;
  bool invalidate_shader_data = false;
  bool invalidate_instructions = false;
  bool invalidate_constants = false;
  NvKeplerQmdConstantBuffer cb[kNvKeplerQmdConstantBuffers];
  NvKeplerQmdRelease release[2];
};

struct NvKeplerQmd {
  uint32_t words[kNvKeplerQmdWords] = {};
};

// Reads and writes one QMD field (bit positions across the whole descriptor). set() refuses a value wider than the field.
[[nodiscard]] bool nvk_qmd_set(NvKeplerQmd& qmd, NvKeplerQmdField field, uint32_t value);
[[nodiscard]] uint32_t nvk_qmd_get(const NvKeplerQmd& qmd, NvKeplerQmdField field);

// SET_OBJECT with the chip's compute class on `subchannel` (0-3). BadArgument for another subchannel or a chip without a compute class.
[[nodiscard]] NvKeplerStatus nvk_compute_bind(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerChip& chip, uint32_t subchannel);
// 11.7 step 1. BadArgument for an address at or past 2^40, a scratch buffer that runs past it, no SMs with a scratch buffer, or a
// per-SM size beyond 40 bits; OutOfMemory when the push buffer is full (nothing of the setup stays in it).
[[nodiscard]] NvKeplerStatus nvk_compute_setup(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerChip& chip, uint32_t subchannel,
                                               const NvKeplerComputeSetup& setup);
// 11.7 step 2. BadArgument (and `out` untouched) for a request outside the field widths or the limits above.
[[nodiscard]] NvKeplerStatus nvk_qmd_build(const NvKeplerComputeLaunch& launch, NvKeplerQmd* out);
// 11.7 step 3 for the QMD at `qmd_va` (256-byte aligned, below 2^40). `serialize` adds SERIALIZE for dependent work.
[[nodiscard]] NvKeplerStatus nvk_compute_launch(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subchannel, uint64_t qmd_va,
                                                bool serialize);
// 11.7 step 4 on a copy-engine subchannel: grid X and Y (8 bytes) and Z (4 bytes) from the three words at `indirect_va` (4-byte
// aligned) into the QMD at `qmd_va`; `done` (optional) is released by the second copy.
[[nodiscard]] NvKeplerStatus nvk_compute_indirect_patch(nv_memfifo::NvMemFifoPushWriter& push, uint32_t ce_subchannel, uint64_t indirect_va,
                                                        uint64_t qmd_va, const NvKeplerCeSemaphore& done);

}  // namespace hardware::nv_kepler
