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

// Compute dispatch on Turing and later (docs/Hardware/Nvidia/TuringAndLater.md 11.6 and TuringAndLater.Qmd.md): which QMD layout a
// compute class takes, the shared memory configuration fields, the shader local memory (scratch) sizes, the QMD itself for the four
// layouts (2.2 Turing, 3.0 Ampere/Ada, 4.0 Hopper, 5.0 Blackwell), the compute channel set-up and the launch methods.
//
// The QMD builder is a pure function of its arguments: the kernel and the user-mode stack both use it. A dispatch the layout cannot
// express (a value wider than its field, a misaligned address, an option the layout lacks) is refused with a precise status and the
// output is left zeroed; nothing is truncated. The push-buffer functions append a whole group of methods or nothing.
//
// Decisions where the document is silent (status file): the program address must be 16-byte aligned (the 128-bit instruction size; the
// Blackwell field stores it >> 4); constant buffer sizes must be multiples of 16 (the fields store size >> 4) and addresses multiples of
// 64 (11.4); a four-word release needs a 16-byte aligned address and a one-word release a 4-byte aligned one.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

// The subchannel NVK binds the compute class on (10.5).
inline constexpr uint32_t kNvTuringComputeSubchannel = 1;

enum class NvTuringQmdVersion : uint8_t { V02_02, V03_00, V04_00, V05_00 };

// The layout a compute class consumes (Qmd companion, first table); empty for a class that is not a Turing-or-later compute class.
[[nodiscard]] Optional<NvTuringQmdVersion> nv_turing_qmd_version(uint16_t compute_class);
// 64 words (256 bytes) for 2.2 and 3.0, 96 words (384 bytes) for 4.0 and 5.0.
[[nodiscard]] uint32_t nv_turing_qmd_words(NvTuringQmdVersion version);
// Byte offsets of the three 32-bit-or-narrower grid size fields of the layout (CTA_RASTER_* or GRID_*): an indirect dispatch writes the
// group counts there on the GPU before the launch (11.6 step 6). Width is a 32-bit field; height and depth are 16-bit fields in the
// low half of their word.
struct NvTuringQmdGridOffsets {
  uint32_t width;
  uint32_t height;
  uint32_t depth;
};
[[nodiscard]] NvTuringQmdGridOffsets nv_turing_qmd_grid_offsets(NvTuringQmdVersion version);

// The three shared memory configuration sizes in KiB (Qmd companion, "Shared memory configuration fields"), before encoding.
struct NvTuringSharedConfig {
  uint32_t min_kib = 0;
  uint32_t target_kib = 0;
  uint32_t max_kib = 0;
};
// NVK's choice for a workgroup of `block` threads using `shared_bytes`; false for a zero block or a product of the block that
// overflows, or an occupancy row without configurations.
[[nodiscard]] bool nv_turing_shared_config(const NvTuringOccupancy& occupancy, const uint32_t (&block)[3], uint32_t shared_bytes,
                                           NvTuringSharedConfig* out);
// The QMD encoding of a size: size_kib / 4 + 1.
constexpr uint32_t nv_turing_shared_config_encode(uint32_t size_kib) { return size_kib / 4u + 1u; }

// Shader local memory (scratch) sizing of 11.6 step 3.
struct NvTuringLocalMemory {
  uint64_t bytes_per_warp = 0;   // align(slm_per_thread * 32 + crs_per_warp, 0x200)
  uint64_t bytes_per_tpc = 0;    // align(bytes_per_warp * max_warps_per_sm * 2, 0x8000)
  uint64_t buffer_bytes = 0;     // align(bytes_per_tpc * tpc_count, 0x20000)
};
// False when a product overflows 64 bits or tpc_count is 0.
[[nodiscard]] bool nv_turing_local_memory(const NvTuringOccupancy& occupancy, uint32_t slm_bytes_per_thread, uint32_t crs_bytes_per_warp,
                                          uint32_t tpc_count, NvTuringLocalMemory* out);

struct NvTuringQmdConstantBuffer {
  bool valid = false;
  uint64_t address = 0;   // 64-byte aligned
  uint32_t bytes = 0;     // multiple of 16, at most 0x1fff * 16 (the 13-bit SIZE_SHIFTED4 field)
};

struct NvTuringQmdRelease {
  bool enable = false;
  uint64_t address = 0;
  uint64_t payload = 0;
  bool one_word = false;       // one-word structure (just the payload); else four words (payload and timestamp)
  bool payload_64 = false;     // 3.0 and later: a 64-bit payload
  bool system_membar = false;  // FE_SYSMEMBAR before the release
};

enum class NvTuringDependentAction : uint8_t {
  Launch,               // 2.2: DEPENDENT_QMD_SCHEDULE_ENABLE, type GRID, FIELD_COPY; 3.0+: QMD_INVALIDATE_COPY_SCHEDULE
  DecrementDependence,  // 3.0+: QMD_DECREMENT_DEPENDENCE (counts the dependent's DEPENDENCE_COUNTER down)
};

struct NvTuringDispatch {
  uint64_t program_address = 0;        // GPU virtual address of the first instruction (16-byte aligned)
  uint32_t register_count = 0;
  uint32_t barrier_count = 0;
  uint32_t block[3] = {1, 1, 1};       // CTA (workgroup) size, each non-zero
  uint32_t grid[3] = {1, 1, 1};        // workgroup counts
  uint32_t shared_bytes = 0;           // rounded up to 256; at most the occupancy row's per-workgroup maximum
  uint32_t local_bytes_per_thread = 0; // rounded up to 16
  uint32_t crs_bytes_per_warp = 0;     // 2.2 only (rounded up to 0x200); must be 0 on later layouts
  NvTuringQmdConstantBuffer constant_buffers[8];
  NvTuringQmdRelease releases[2];
  bool dependent = false;
  uint64_t dependent_qmd = 0;          // 256-byte aligned, below 2^40
  NvTuringDependentAction dependent_action = NvTuringDependentAction::Launch;
  uint32_t dependence_counter = 0;     // 3.0+: the value this QMD's own counter starts at
};

enum class NvTuringQmdStatus : uint8_t {
  Ok,
  UnknownClass,     // not a Turing-or-later compute class
  ShortBuffer,      // the output view is smaller than the layout
  Misaligned,       // an address or size is not aligned as the field requires
  DoesNotFit,       // a value is wider than its field (address too high, too many registers, block dimension too large, ...)
  BadArgument,      // a zero block dimension, shared memory above the maximum, or an option the layout does not have
};
[[nodiscard]] const char* nv_turing_qmd_status_name(NvTuringQmdStatus status);

// Writes the QMD for `compute_class` into the first nv_turing_qmd_words() words of `out` (the rest is untouched). On failure those words
// are zero. `occupancy` is the chip's SM row (nv_turing_occupancy).
[[nodiscard]] NvTuringQmdStatus nv_turing_build_qmd(uint16_t compute_class, const NvTuringOccupancy& occupancy, const NvTuringDispatch& dispatch,
                                                    ArrayView<uint32_t> out);

// The once-per-channel compute state of 11.6 step 2 and 3 and the pools of 11.2 step 12.
struct NvTuringComputeSetup {
  uint64_t local_memory_address = 0;      // the scratch buffer (nv_turing_local_memory().buffer_bytes); 0: no scratch
  uint64_t local_memory_bytes_per_tpc = 0;
  uint64_t texture_header_pool = 0;       // 0: no pool
  uint32_t texture_header_count = 0;
  uint64_t sampler_pool = 0;              // 0: no pool
  uint32_t sampler_count = 0;
};
// SET_OBJECT on subchannel 1, the shared and local memory windows, the scratch buffer, the pools with their cache invalidations.
[[nodiscard]] bool nv_turing_compute_init(nv_memfifo::NvMemFifoPushWriter& push, uint16_t compute_class, const NvTuringComputeSetup& setup);
// SEND_PCAS_A = qmd >> 8, then SEND_SIGNALING_PCAS_B {INVALIDATE, SCHEDULE} (Turing) or SEND_SIGNALING_PCAS2_B =
// INVALIDATE_COPY_SCHEDULE (Ampere and later). The QMD must be 256-byte aligned and below 2^40.
[[nodiscard]] bool nv_turing_compute_launch(nv_memfifo::NvMemFifoPushWriter& push, uint16_t compute_class, uint64_t qmd_address);

}  // namespace hardware::nv_turing
