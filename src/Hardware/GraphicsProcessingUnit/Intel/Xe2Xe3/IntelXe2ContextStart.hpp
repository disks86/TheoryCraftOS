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
// The state a driver emits once per context before the first draw or dispatch (docs/Hardware/Intel/Xe2Xe3.md 11.2, as Mesa programs
// it), and the memory-fence commands of 11.1:
//   - STATE_SYSTEM_MEM_FENCE_ADDRESS (one page, once per context on every engine class) and MI_MEM_FENCE;
//   - the render engine's nine steps of 11.2, the compute engine's STATE_COMPUTE_MODE, step 6 and CFE_STATE, and the copy, video
//     and other engines' fence address alone;
//   - the per-generation parts of 11.3 and 11.4 that belong to context start: CHICKEN_RASTER_2 "disable any-MCTR response fix"
//     cleared on Xe3 and later, 3DSTATE_BTD's 64-bit RT structures (Xe3 and later) and mid-thread preemption (cleared on Xe3P),
//     STATE_COMPUTE_MODE's variable register allocation and CFE_STATE's dynamic stack-ID control (Xe3 and later), and
//     STATE_BASE_ADDRESS's "base address disable" (Xe3P).
//
// The packet fields are placed from the layouts generated from the Commands companion (IntelXe2CommandTables.hpp); the register bits
// of CACHE_MODE_0, CHICKEN_RASTER_1/2, CS_DEBUG_MODE2 and CS_CHICKEN1 come from the register layouts of the Structures companion.
// Every emitter writes all of its commands or nothing. Pure functions over values: no state, no locking.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderState.hpp"

namespace hardware::intel_xe2 {

// --- Memory fences (11.1)

enum class MemFenceType : uint8_t { Release = 0, Acquire = 1, MiWrite = 3 };
// MI_MEM_FENCE (1 dword). Type 3 ("MI write") before a command that reads back what MI commands just wrote.
[[nodiscard]] bool mi_mem_fence(Xe2CommandWriter& w, MemFenceType type);
// STATE_SYSTEM_MEM_FENCE_ADDRESS (3 dwords): `page` is the address of one 4 KiB page of driver memory (4 KiB aligned).
[[nodiscard]] bool state_system_mem_fence_address(Xe2CommandWriter& w, uint64_t page);
inline constexpr uint32_t kMemFenceAddressDwords = 3;

// --- The register writes of 11.2 (Structures companion layouts)

namespace context_reg {
inline constexpr uint32_t kCacheMode0 = 0x7000;                    // masked
inline constexpr uint32_t kCacheMode0MsaaFastClear = 1u << 5;
inline constexpr uint32_t kChickenRaster1 = 0x6204;                // masked
inline constexpr uint32_t kChickenRaster1AaLineQualityFix = 1u << 5;
inline constexpr uint32_t kChickenRaster2 = 0x6208;                // masked
inline constexpr uint32_t kChickenRaster2DisableAnyMctrFix = 1u << 5;   // Xe3 and later
inline constexpr uint32_t kCsDebugMode2 = 0xD8;                    // engine relative, masked
inline constexpr uint32_t kCsDebugMode2ConstantBufferOffsetDisable = 1u << 4;
inline constexpr uint32_t kCsChicken1 = 0x580;                     // engine relative, masked
inline constexpr uint32_t kCsChicken1PreemptionShift = 1;          // bits 2:1: 0 mid-thread, 1 thread group, 2 command level
inline constexpr uint32_t kCsChicken1PreemptionMask = 3u << kCsChicken1PreemptionShift;
inline constexpr uint32_t kPreemptionThreadGroup = 1;
// The value of a masked register write that sets `bits` to `value` (both within the low 16 bits).
constexpr uint32_t masked(uint32_t bits, uint32_t value) { return (bits << 16) | (value & bits); }
}  // namespace context_reg

// --- STATE_BASE_ADDRESS (11.2 step 6)

struct StateBaseArea {
  uint64_t address = 0;     // 4 KiB aligned, below 2^64
  uint32_t size_pages = 0;  // buffer size in 4 KiB pages (20 bits), for the areas that have one
};
struct StateBaseAddresses {
  StateBaseArea general, surface, dynamic, indirect_object, instruction, bindless_surface, bindless_sampler;
  uint32_t bindless_surface_size = 0;   // DW18 as the packet takes it (the surface area has no page count)
  bool base_address_disable = false;    // Xe3P only (11.4): 64-bit handles, no binding tables, SAMPLER_STATE_EXTENDED
};
inline constexpr uint32_t kStateBaseAddressDwords = 22;
// STATE_BASE_ADDRESS with every modify-enable bit set, every MOCS field the Mesa index (9.6: index 1) and L1 cache control
// write-back. False for a misaligned address, a size beyond 20 bits, or "base address disable" before Xe3P.
[[nodiscard]] bool state_base_address(Xe2CommandWriter& w, RenderGeneration generation, const StateBaseAddresses& sba);

// --- 3DSTATE_BTD (11.2 step 6, 11.3, 11.4)

struct BtdState {
  uint64_t memory_backed_buffer = 0;   // 1 KiB aligned
  uint8_t per_dss_buffer_size = 6;     // code: 0 = 2 KiB ... 6 = 128 KiB per Xe-core (Mesa's value, 11.1)
  uint8_t dispatch_timeout = 0;        // code: 0 = 64 clocks ... 7 = 4096 clocks
  uint8_t max_ray_queries = 0;         // code: 0 = 128 ... 3 = 1024 per Xe-core
  uint32_t scratch_space_buffer = 0;   // DW4 31:10 as the packet takes it (22 bits)
};
inline constexpr uint32_t kBtdDwords = 6;
// Mid-thread preemption set on Xe2 and Xe3 and cleared on Xe3P (11.4); "64-bit mode for RT memory structures" set from Xe3 on (11.3).
[[nodiscard]] bool btd_state(Xe2CommandWriter& w, RenderGeneration generation, const BtdState& btd);

// --- 3DSTATE_SAMPLE_PATTERN (11.2 step 1)

// The standard positions (1, 2, 4, 8 and 16 samples) in the packet's unsigned 0.4 fixed point. The Xe2 document names "the standard
// sample pattern" without listing it; the positions are those of docs/Hardware/Intel/Gen9Skylake.md 11.4 (the Direct3D standard
// pattern, the same on every generation since).
inline constexpr uint32_t kSamplePatternDwords = 9;
[[nodiscard]] bool standard_sample_pattern(Xe2CommandWriter& w);

// --- The whole start-of-context state (11.2)

struct ContextStartParams {
  RenderGeneration generation = RenderGeneration::Xe2;
  Xe2Platform platform = Xe2Platform::LunarLake;
  Xe2Subplatform subplatform = Xe2Subplatform::None;
  uint8_t pci_revision = 0;            // for the Mesa workarounds (1.6 stepping)
  uint64_t fence_page = 0;             // STATE_SYSTEM_MEM_FENCE_ADDRESS (every class)
  StateBaseAddresses base;             // render and compute
  bool ray_tracing = false;            // emit 3DSTATE_BTD (render and compute)
  BtdState btd;
  uint32_t max_compute_threads = 0;    // CFE_STATE: compute threads per Xe-core x Xe-cores (11.1), 1 to 65535
  uint8_t stack_id_control = 0;        // CFE_STATE: 0 = 2048 ... 3 = 256 ray-tracing stack IDs
  bool dynamic_stack_id = false;       // CFE_STATE, Xe3 and later
  bool variable_register_allocation = false;   // STATE_COMPUTE_MODE, Xe3 and later
};

// The dwords emit_context_start writes for this class and these parameters (0 when it would refuse them).
uint32_t context_start_dwords(EngineClass engine_class, const ContextStartParams& params);
// Writes the state of 11.2 for an engine of `engine_class` whose MMIO base is `engine_base` (the engine-relative registers
// CS_DEBUG_MODE2 and CS_CHICKEN1 are written at base + offset). All or nothing: false, with nothing written, when the parameters are
// refused (an unaligned page or address, a thread count of 0 or above 65535, a field value outside its range, a feature of a later
// generation) or the commands do not fit.
[[nodiscard]] bool emit_context_start(Xe2CommandWriter& w, EngineClass engine_class, uint32_t engine_base, const ContextStartParams& params);

// The workaround identifiers 11.2 step 9 tests.
inline constexpr uint64_t kWaOooReadsInRcpb = 14019857787ull;
inline constexpr uint64_t kWaRccRhwoDisable = 14024015672ull;

}  // namespace hardware::intel_xe2
