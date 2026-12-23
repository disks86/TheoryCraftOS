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

// What the A8xx tells user space and what a user-mode driver must follow (docs/Hardware/Qualcomm/AdrenoA8xx.md sections 9, 11 and 17):
//
//   user_device()           section 11 "Generation parameters": Mesa's per-device values (family, GMEM, CCUs, slices, tile alignment, maximum
//                           tile width, VPC cache class, ray tracing, FS texture prefetch, wave limits) and the GEN1/GEN2 properties, looked up by
//                           the full chip id (slice nibble included, as user space must)
//   vpc_cache_sizes()       the VPC cache sizes of each class (section 11)
//   stream_preamble()       the registers Mesa writes with raw values at the start of every command stream (section 11)
//   kernel_owned()          the non-context registers user space must not write (section 11, "Registers the kernel now owns")
//   lrz_layout()            the LRZ buffer layout (section 11)
//   private_memory_bytes()  the per-SP private-memory size with the QCTDD10982019 doubling (section 11)
//   get_param()             the msm parameters with A8xx values (section 17) over AdrenoCommandStream's get_param: GMEM base 64 MiB, the
//                           UCHE trap base, the chip id with the slice nibble, the GMEM of the enabled slices, ray tracing from the fuse, AQE, and
//                           ENOENT for the UBWC parameters on a platform without UBWC data
//
// Pure functions over constant tables: no state, no locking.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a8xx {

// Section 9.
inline constexpr uint64_t kGmemBase = 0x4000000;                  // GPU virtual address of GMEM (64 MiB)
inline constexpr uint64_t kUcheTrapBase = 0x0001fffffffff000ull;   // section 7 probe step 5

// --- Section 11 "Generation parameters" ---
enum class MesaFamily : uint8_t { Gen1, Gen2 };
enum class VpcClass : uint8_t { Small, Medium, Large };
// CCU cache sizes and the fraction of the cache they use (Mesa's FULL, THREE_QUARTER, EIGHTH).
enum class CcuFraction : uint8_t { Full, ThreeQuarter, Eighth };
struct CcuCache {
  uint32_t kib;
  CcuFraction fraction;
};
struct FamilyProperties {
  uint32_t register_file_vec4;      // per fiber
  CcuCache sysmem_color, sysmem_depth, gmem_color, gmem_depth;
  bool fs_texture_prefetch;         // the family's default (A810/A812 override it)
  bool double_private_memory;       // QCTDD10982019
};
const FamilyProperties& family_properties(MesaFamily family);

// Common to every A8xx (section 11).
struct CommonProperties {
  bool salu_int_narrowing_quirk = true;
  bool qctdd10204462 = false, qctdd10497382 = false, qctdd11147232 = false;
  bool dp2acc = false, double_thread_size = false;
  bool dual_wave_dispatch = true, fs_wave_pair_mode = true;
  uint64_t texel_buffer_range = (1ull << 29) - 1;
  uint64_t storage_buffer_range = (1ull << 31) - 1;
  uint32_t vsc_pipes = 32;
  uint32_t compute_shared_bytes = 32 * 1024;
  uint32_t wave_granularity = 2;
  uint32_t fibers_per_sp = 64 * 2 * 32;
  uint32_t max_tile_height = 16384;
};
inline constexpr CommonProperties kCommon{};

struct UserDevice {
  const char* name;
  uint32_t chip_ids[3];             // the ids Mesa matches (full 32 bits, slice nibble included); 0 ends the list
  MesaFamily family;
  uint32_t gmem_bytes;
  uint8_t ccus, slices;
  uint16_t tile_align_w, tile_align_h;
  uint32_t max_tile_width;
  VpcClass vpc;
  bool raytracing;
  bool fs_texture_prefetch;
  uint8_t max_waves, max_workgroup_waves;   // 0: Mesa's default
  bool shading_rate_matches_vulkan;
  bool qctdd11454083;
};
ArrayView<const UserDevice> user_devices();
// The Mesa entry for a full chip id (as MSM_PARAM_CHIP_ID gives it, low 32 bits). nullptr for parts Mesa has no entry for (A845, A850).
const UserDevice* user_device(uint32_t chip_id);

// VPC cache sizes in KiB (section 11).
struct VpcCacheSizes {
  uint32_t sysmem_attribute, sysmem_position, sysmem_bv_position;
  uint32_t gmem_attribute, gmem_position, gmem_bv_position;
};
VpcCacheSizes vpc_cache_sizes(VpcClass vpc);

struct RegisterValue {
  uint32_t reg, value;
};
// Section 11 "Registers written at the start of every command stream", in the document's order.
ArrayView<const RegisterValue> stream_preamble();
// Section 11 "Registers the kernel now owns": true for SP_UPDATE_CNTL, SP_NC_MODE_CNTL_2, VPC_LB_MODE_CNTL, PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE.
bool kernel_owned(uint32_t reg);

// QCTDD10982019 (section 11): per-fiber = next power of two of `per_fiber_need` rounded up to 512 bytes, per-SP = per-fiber x fibers rounded up
// to 4 KiB, doubled on GEN1 in per-wave mode; the result is per-SP x `sp_count`. Empty when the sizes overflow 64 bits or the need is 0.
[[nodiscard]] Optional<uint64_t> private_memory_bytes(MesaFamily family, uint32_t per_fiber_need, bool per_wave, uint32_t sp_count);

// --- Section 11 "LRZ buffer layout" ---
struct LrzBlock {
  uint32_t width, height;   // pixels per LRZ block
};
// The block size for 1 to 4 slices and 1, 2, 4 or 8 samples; empty for anything else.
[[nodiscard]] Optional<LrzBlock> lrz_block(uint32_t slices, uint32_t samples);

inline constexpr uint32_t kLrzFlagRamBytes = 2048;
inline constexpr uint32_t kLrzFc1Bytes = 2 * 2048, kLrzFc2Bytes = 2 * 2048, kLrzMetadataBytes = 4096;
inline constexpr uint32_t kLrzWriteDisableBytes = 2 * 2048, kLrzCompressionMaskBytes = 2 * 8096;
inline constexpr uint32_t kLrzFastClearBufferBytes = kLrzFc1Bytes + kLrzFc2Bytes + kLrzMetadataBytes + kLrzWriteDisableBytes + kLrzCompressionMaskBytes;
// The metadata blocks (1 KiB each) and the 64-byte per-slice record fields.
enum class LrzMetadataBlock : uint8_t { Buffer0 = 0, Buffer1 = 1, BvCurrent = 2, BrCurrent = 3 };
inline constexpr uint32_t kLrzMetadataRecordBytes = 64;
inline constexpr uint32_t kLrzMetaDirection = 0, kLrzMetaDepthView = 48, kLrzMetaDepthView2 = 52, kLrzMetaClearValue = 56;
inline constexpr uint32_t kLrzMaxClearRows = 16384;

struct LrzLayout {
  LrzBlock block{};
  uint32_t blocks_w = 0, blocks_h = 0;
  uint64_t pitch = 0;                  // bytes: align(blocks_w * 8, 32)
  uint64_t slice_pitch = 0;            // blocks_h * 16 * pitch * 2 (GRAS_LRZ_BUFFER_SLICE_PITCH)
  uint64_t layer_size = 0;             // slice_pitch * slices
  uint64_t data_bytes = 0;             // layer_size * layers
  uint64_t fc_slice_pitch = 0;         // align(slice_pitch * 2 / 256, 256) / 8
  uint64_t fc_layer_pitch = 0;         // align(fc_slice_pitch * slices, 64)
  uint64_t fast_clear_offset = 0;      // the fast-clear buffer follows the LRZ data
  uint64_t metadata_offset = 0;        // inside the whole buffer
  uint64_t total_bytes = 0;            // LRZ data + fast-clear buffer (one of the two buffers Mesa allocates)
  uint32_t fast_clear_slices = 0;      // slices whose fast-clear bits fit the 2048-byte flag RAM completely
  uint64_t lrz_height = 0;             // slices * blocks_h * 16 (the pseudo height of the clear blit)
  bool usable = false;                 // lrz_height * layers <= 16384 (otherwise Mesa gives up on LRZ)
};
// Empty: an unsupported slice or sample count, a zero size, or sizes that overflow.
[[nodiscard]] Optional<LrzLayout> lrz_layout(uint32_t slices, uint32_t samples, uint32_t width, uint32_t height, uint32_t layers);
// The byte offset (from the start of the metadata) of a slice's record in one block.
constexpr uint32_t lrz_metadata_offset(LrzMetadataBlock block, uint32_t slice) {
  return static_cast<uint32_t>(block) * 1024 + slice * kLrzMetadataRecordBytes;
}

// --- Section 17 ---
// The device-wide inputs of the parameters (fixed after the first resume).
struct ParamInputs {
  const ChipInfo* chip = nullptr;
  uint32_t device_chip_id = 0;          // as the device tree gave it
  uint32_t slice_mask = 0;              // the enabled slices (after the first resume)
  uint32_t speed_bin = 0;
  uint64_t max_freq_hz = 0;
  uint32_t rings = 1;
  bool raytracing = false;              // CX_MISC_SW_FUSE_VALUE RAYTRACING after secure init; true when the kernel wrote the fuse itself
  bool aqe_loaded = false;
  bool has_prr = false;
  const UbwcPlatform* ubwc = nullptr;   // null: the platform has no UBWC data (ENOENT for the three UBWC parameters)
  bool level1_swizzle = false;          // the platform's level-1 swizzle enable (UBWC_SWIZZLE bit 0)
};
// The shared DeviceInfo with the A8xx values.
adreno_cs::uapi::DeviceInfo param_device_info(const ParamInputs& in);
// MSM_PARAM_UBWC_SWIZZLE: bit 0 level 1, bit 1 level 2, bit 2 level 3 enabled. MSM_PARAM_MACROTILE_MODE: 1 (8 channels) from UBWC 3.1.
uint32_t ubwc_swizzle_param(const UbwcPlatform& ubwc, bool level1);
uint32_t macrotile_param(const UbwcPlatform& ubwc);
// GET_PARAM for the 3D pipe.
[[nodiscard]] adreno_cs::uapi::Err get_param(const adreno_cs::uapi::ParamArgs& args, const ParamInputs& in, const adreno_cs::uapi::FileState& file,
                                       adreno_cs::uapi::IParamSource& source, uint64_t* value);

}  // namespace hardware::adreno_a8xx
