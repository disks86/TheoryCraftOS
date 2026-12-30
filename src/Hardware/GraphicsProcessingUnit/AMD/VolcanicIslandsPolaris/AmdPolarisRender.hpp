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

// The GFX8 rendering and compute command encoders of docs/Hardware/AMD/VolcanicIslandsPolaris.md section 11, on top of the PM4 writer
// (AmdPolarisPm4.hpp): the per-context preamble of 11.2, the draw packets of 11.3 (direct, indexed, indirect and multi-indirect), the
// compute state and dispatch packets of 11.4 (with the Tonga / Topaz thread-group workaround of 16.3 on compute queues), and the CP DMA fills
// and copies of 11.5 (split at the BYTE_COUNT limit, with the unaligned head and tail copied apart on the chips where 16.3 asks for it).
//
// Every function writes a whole sequence or nothing: on failure the writer is rolled back (abandon()) to where it was. Register values are
// built through the generated table (AmdPolarisGfxRegisters.hpp). No floating point: VGT_HOS_MAX_TESS_LEVEL is written as its bit pattern.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

enum class RenderStatus : uint8_t {
  Ok,
  TooLong,        // the writer ran out of room (nothing of the sequence is kept)
  BadArgument,    // a value outside its field, an unaligned address, a zero count where one is needed
  Unsupported,    // the chip or its firmware does not have the packet (multi-indirect draws on old firmware)
};
const char* render_status_name(RenderStatus status);

// ------------------------------------------------------------------------------------------------------------------- 11.2

struct PreambleArgs {
  const ChipInfo* chip = nullptr;
  const GfxConfig* gfx = nullptr;     // the engine counts (1.4; from the BIOS on Polaris and VegaM)
  RasterPair raster;                  // from the kernel's raster configuration (section 17), or the Fiji fallback of 16.3
  uint64_t border_color_address = 0;  // TA_BC_BASE_ADDR: 256-byte aligned, below 2^48
  uint32_t shader_address_hi = 0;     // SPI_SHADER_PGM_HI_LS.MEM_BASE: bits 47:40 of the 32-bit shader window (0..255)
  uint16_t cu_mask = 0xFFFF;          // RSRC3 CU_EN of PS, LS and ES (Mesa masks CUs reserved for other uses)
};
// 11.2 off-chip tessellation: work groups per SE and the VGT_HS_OFFCHIP_PARAM value (8K-dword buffers).
uint32_t offchip_workgroups_per_se(const ChipInfo& chip, const GfxConfig& gfx);
uint32_t offchip_param(const ChipInfo& chip, const GfxConfig& gfx);
// The 64.0 of VGT_HOS_MAX_TESS_LEVEL as an IEEE-754 binary32 bit pattern.
inline constexpr uint32_t kMaxTessLevelBits = 0x42800000u;
// CONTEXT_CONTROL with the update-load and update-shadow enables, CLEAR_STATE, then every register of 11.2.
[[nodiscard]] RenderStatus pm4_graphics_preamble(AmdPolarisCommandWriter& writer, const PreambleArgs& args);

// ------------------------------------------------------------------------------------------------------------------- 11.3

enum class IndexSize : uint8_t { U16 = 0, U32 = 1 };   // VGT_INDEX_TYPE_MODE (no 8-bit indices on GFX8)

[[nodiscard]] bool pm4_index_type(AmdPolarisCommandWriter& writer, IndexSize size);
[[nodiscard]] bool pm4_num_instances(AmdPolarisCommandWriter& writer, uint32_t instances);
// SET_UCONFIG_REG of VGT_PRIMITIVE_TYPE with index 1 in bits 31:28 of the offset word. `primitive`: VGT_DI_PRIM_TYPE (6 bits).
[[nodiscard]] bool pm4_primitive_type(AmdPolarisCommandWriter& writer, uint32_t primitive);
[[nodiscard]] bool pm4_index_base(AmdPolarisCommandWriter& writer, uint64_t address);
[[nodiscard]] bool pm4_index_buffer_size(AmdPolarisCommandWriter& writer, uint32_t indices);
// The draw initiator of a DMA (indexed) or auto-index draw.
uint32_t draw_initiator(bool indexed);

struct DirectDraw {
  uint32_t primitive = 4;            // VGT_DI_PRIM_TYPE (4: triangle list)
  uint32_t count = 0;                // vertices or indices
  uint32_t instances = 1;
  bool indexed = false;
  IndexSize index_size = IndexSize::U16;
  uint64_t index_address = 0;        // of the first index (2- or 4-byte aligned by the size)
  uint32_t max_indices = 0;          // indices the buffer holds from index_address (the hardware's bound); 0: count
  // The vertex-stage user-data registers (SH dword indices) that take the base vertex and the start instance; 0: not written.
  uint32_t base_vertex_register = 0, start_instance_register = 0;
  int32_t base_vertex = 0;
  uint32_t start_instance = 0;
};
// The primitive type, the user-data registers, INDEX_TYPE (indexed), NUM_INSTANCES and DRAW_INDEX_2 / DRAW_INDEX_AUTO.
[[nodiscard]] RenderStatus pm4_draw(AmdPolarisCommandWriter& writer, const DirectDraw& draw);

struct IndirectDraw {
  bool indexed = false;
  uint64_t argument_base = 0;        // SET_BASE index 1 (8-byte aligned)
  uint32_t data_offset = 0;          // bytes from the base to the first argument record (4-byte aligned)
  uint32_t base_vertex_register = 0, start_instance_register = 0;   // SH dword indices of the vertex stage's user data (required)
  // Indexed: the index buffer.
  IndexSize index_size = IndexSize::U16;
  uint64_t index_address = 0;
  uint32_t index_count = 0;          // INDEX_BUFFER_SIZE
  // Multi-draw (DRAW_INDIRECT_MULTI / DRAW_INDEX_INDIRECT_MULTI).
  bool multi = false;
  uint32_t draw_count = 1;           // the maximum count
  uint32_t draw_id_register = 0;     // SH dword index; 0: no draw index written
  uint64_t count_address = 0;        // 0: the count is draw_count; else read from memory (4-byte aligned)
  uint32_t stride = 0;               // bytes between records (multi only; at least the record size, 4-byte aligned)
};
// Mesa's has_draw_indirect_multi: Polaris 10 and later always, the other GFX8 parts with PFP >= 121 and ME >= 87.
bool draw_indirect_multi_supported(Chip chip, uint32_t pfp_version, uint32_t me_version);
// SET_BASE, (indexed) INDEX_TYPE, INDEX_BASE, INDEX_BUFFER_SIZE, then the indirect packet. Multi without firmware support is Unsupported:
// the caller loops over single draws (`record` advancing data_offset).
[[nodiscard]] RenderStatus pm4_draw_indirect(AmdPolarisCommandWriter& writer, const IndirectDraw& draw, bool multi_supported);
// VGT_STREAMOUT_SYNC after each draw while stream-out is on (has_streamout_vgt_hang_bug: Tonga and Fiji on GFX8).
bool needs_streamout_sync(const ChipInfo& chip);
inline constexpr uint32_t kEventVgtStreamoutSync = 8;

// ------------------------------------------------------------------------------------------------------------------- 11.4

struct ComputeProgram {
  uint64_t address = 0;              // 256-byte aligned, below 2^48
  uint32_t rsrc1 = 0, rsrc2 = 0;
  uint32_t threads_x = 1, threads_y = 1, threads_z = 1;   // the group size (1..1024 threads in all)
  ArrayView<const uint32_t> user_data;   // COMPUTE_USER_DATA_0.. (at most 16)
  uint32_t waves_per_sh = 0;         // COMPUTE_RESOURCE_LIMITS
  uint32_t tg_per_cu = 0, lock_threshold = 0;
  uint16_t cu_mask[4][2] = {{0xFFFF, 0xFFFF}, {0xFFFF, 0xFFFF}, {0xFFFF, 0xFFFF}, {0xFFFF, 0xFFFF}};   // SE x SH
  uint32_t scratch_waves = 0, scratch_wave_bytes = 0;   // COMPUTE_TMPRING_SIZE (bytes per wave, a multiple of 1024)
};
// The SET_SH_REG writes of the program (PGM_LO/HI, RSRC1/2, NUM_THREAD, START (0), RESOURCE_LIMITS, STATIC_THREAD_MGMT of the chip's SEs,
// TMPRING_SIZE, USER_DATA). `ring`: Graphics sets header bit 1 on every packet (11.4).
[[nodiscard]] RenderStatus pm4_compute_state(AmdPolarisCommandWriter& writer, const GfxConfig& gfx, Pm4Ring ring, const ComputeProgram& program);

struct Dispatch {
  uint32_t groups_x = 1, groups_y = 1, groups_z = 1;
  uint32_t threads_x = 1, threads_y = 1, threads_z = 1;   // the group size the state was written with (for the workaround)
};
// The initiator: COMPUTE_SHADER_EN, FORCE_START_AT_000, ORDER_MODE; USE_THREAD_DIMENSIONS with the workaround.
uint32_t dispatch_initiator(bool thread_dimensions);
// Tonga and Topaz on a compute queue (has_async_compute_threadgroup_bug).
bool needs_thread_dimensions(const ChipInfo& chip, Pm4Ring ring);
// DISPATCH_DIRECT. On a compute queue of Tonga or Topaz the counts are given in threads (counts x group size) with USE_THREAD_DIMENSIONS.
[[nodiscard]] RenderStatus pm4_dispatch(AmdPolarisCommandWriter& writer, const ChipInfo& chip, Pm4Ring ring, const Dispatch& dispatch);
// DISPATCH_INDIRECT. Compute ring: the argument address; graphics ring: SET_BASE index 1 = `address` & ~7, then the data offset.
[[nodiscard]] RenderStatus pm4_dispatch_indirect(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint64_t address);

// ------------------------------------------------------------------------------------------------------------------- 11.5

inline constexpr uint32_t kDmaMaxBytes = (1u << 21) - 4;   // BYTE_COUNT is 21 bits; packets keep dword multiples
inline constexpr uint32_t kDmaUnalignedChunk = 32;         // the alignment the slow chips copy at (head and tail apart)
// 16.3: Tonga, Topaz, Carrizo and Stoney copy unaligned addresses or sizes slowly.
bool dma_unaligned_slow(const ChipInfo& chip);
// DMA_DATA fills of `value` over `bytes` (a multiple of 4, `address` 4-byte aligned) through L2; CP_SYNC on the last packet.
[[nodiscard]] RenderStatus pm4_dma_fill(AmdPolarisCommandWriter& writer, uint64_t address, uint32_t value, uint64_t bytes);
// DMA_DATA copies through L2 (any alignment); on the slow chips the unaligned head and tail go in packets of their own. The first packet has
// RAW_WAIT, the last CP_SYNC; the others DISABLE_WR_CONFIRM.
[[nodiscard]] RenderStatus pm4_dma_copy(AmdPolarisCommandWriter& writer, const ChipInfo& chip, uint64_t destination, uint64_t source, uint64_t bytes);

}  // namespace hardware::amd_polaris
