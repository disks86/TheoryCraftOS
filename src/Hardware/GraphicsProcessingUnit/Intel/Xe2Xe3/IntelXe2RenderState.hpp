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
// Rendering and compute rules of Xe2, Xe3 and Xe3P that a command builder applies (docs/Hardware/Intel/Xe2Xe3.md 11):
//   - RESOURCE_BARRIER (11.1): the encoding of the command and of its body, and Mesa's rules for when a barrier may replace a
//     PIPE_CONTROL and how its stages are adjusted (workaround 18037648410);
//   - URB limits per stage and generation, the default URB size and the fixed-function thread limits (11.5);
//   - the command-streamer prefetch padding per engine class (11.6);
//   - variable register allocation (VRT, 11.6): the register-block value of a shader, where it goes in each shader state, and Mesa's
//     threads-per-EU estimate.
// Pure functions over values: no state, no locking.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

// The three generations of 11 by graphics version (20.xx, 30.xx, 35.xx).
enum class RenderGeneration : uint8_t { Xe2, Xe3, Xe3P };
Optional<RenderGeneration> render_generation(uint16_t graphics_version);

// --- RESOURCE_BARRIER (11.1)

inline constexpr uint32_t kResourceBarrierDwords = 5;
namespace barrier_stage {   // RESOURCE_BARRIER_STAGE bits
inline constexpr uint32_t kNone = 0, kTop = 1, kColor = 2, kGpgpu = 4, kGeometry = 16, kRaster = 32, kDepth = 64, kPixel = 128;
inline constexpr uint32_t kAll = kTop | kColor | kGpgpu | kGeometry | kRaster | kDepth | kPixel;
}  // namespace barrier_stage
enum class BarrierType : uint8_t { Immediate = 0, Signal = 1, Wait = 2, Uav = 3 };
namespace barrier_cache {   // body dword 1
inline constexpr uint32_t kL1DataportInvalidate = 1u << 21;
inline constexpr uint32_t kDepthFlush = 1u << 22;
inline constexpr uint32_t kColorFlush = 1u << 23;
inline constexpr uint32_t kL1DataportUavFlush = 1u << 24;
inline constexpr uint32_t kTextureInvalidate = 1u << 25;
inline constexpr uint32_t kStateInvalidate = 1u << 26;
inline constexpr uint32_t kVertexFetchInvalidate = 1u << 27;
inline constexpr uint32_t kAmfs = 1u << 28;   // no public source says what it does (11.1); Mesa never sets it
inline constexpr uint32_t kConstantInvalidate = 1u << 29;
inline constexpr uint32_t kAll = kL1DataportInvalidate | kDepthFlush | kColorFlush | kL1DataportUavFlush | kTextureInvalidate |
                                 kStateInvalidate | kVertexFetchInvalidate | kAmfs | kConstantInvalidate;
}  // namespace barrier_cache

struct ResourceBarrier {
  uint32_t wait_stages = 0;      // barrier_stage bits
  uint32_t signal_stages = 0;
  BarrierType type = BarrierType::Immediate;
  uint32_t caches = 0;           // barrier_cache bits
  uint64_t barrier_id = 0;       // 8-byte aligned; used by signal/wait pairs
};
// Writes the 5 dwords; false for a stage or cache bit outside the tables or a misaligned barrier-ID address.
[[nodiscard]] bool resource_barrier(Xe2CommandWriter& w, const ResourceBarrier& barrier);

// What a flush or stall needs, in the terms Mesa decides with.
struct BarrierRequest {
  uint32_t signal_stages = 0;    // the stages whose work must finish
  uint32_t wait_stages = 0;      // the stages that must not start until then (0: none applies)
  uint32_t caches = 0;           // barrier_cache bits to flush or invalidate
  // Anything here keeps the PIPE_CONTROL (11.1).
  bool post_sync_write = false;
  bool tile_cache_flush = false;
  bool data_cache_flush = false;   // device coherency
  bool command_streamer_stall = false;
  bool l3_fabric_flush = false;
};
enum class BarrierChoice : uint8_t { ResourceBarrier, PipeControl };
struct BarrierDecision {
  BarrierChoice choice = BarrierChoice::PipeControl;
  ResourceBarrier barrier;       // the immediate barrier, when chosen
};
// Mesa's rules of 11.1: a PIPE_CONTROL for the cases a barrier cannot serve or a signal stage of none or top only; otherwise an
// immediate barrier with wait "top" when none applies, geometry dropped when colour is signalled, pixel replaced by colour when GPGPU
// is signalled, and geometry added to a GPGPU-only signal that invalidates the vertex-fetch cache (workaround 18037648410).
BarrierDecision choose_barrier(const BarrierRequest& request);

// --- URB (11.5)

enum class UrbStage : uint8_t { Vertex, Hull, Domain, Geometry, Task, Mesh, Count };
struct UrbLimits {
  uint16_t min_entries;
  uint16_t max_entries;
};
UrbLimits urb_limits(RenderGeneration generation, UrbStage stage);
// Mesa's offline default URB size in KiB (the real size comes from the GuC's hardware configuration table): 768 on Xe2, 600 on Xe3
// and Xe3P (one slice).
uint32_t urb_default_kib(RenderGeneration generation);
// The thread limits Mesa uses for the fixed-function stages (vertex, hull, domain, geometry), and per pixel-shader dispatcher.
uint32_t stage_max_threads(UrbStage stage);   // 0 for task and mesh (not listed)
inline constexpr uint32_t kPixelThreadsPerPsd = 64;

// --- Prefetch padding (11.6)

// Bytes to keep between the last command of a batch and the end of mapped memory: 4096 (render), 1024 (compute), 512 (other).
uint32_t prefetch_padding(EngineClass engine_class);

// --- Variable register allocation (11.6)

// PsKsp1: the second kernel of 3DSTATE_PS, which has its own register count from Xe3P (11.4: 3DSTATE_PS redefined).
enum class ShaderState : uint8_t { InterfaceDescriptor, Vs, Hs, Ds, Gs, Ps, Mesh, Task, PsKsp1, Count };
struct StateField {
  uint8_t dword;    // dword of the state (the command header is dword 0; INTERFACE_DESCRIPTOR_DATA starts at its own dword 0)
  uint8_t shift;
  uint8_t width;
};
// Where "Registers Per Thread" sits (Xe3 and later).
StateField register_blocks_field(ShaderState state);
// The value for a kernel that uses `registers` GRF registers: before Xe3 always 3 (128 registers); from Xe3 the smallest allowed count
// (32, 64, 96, 128, 160, 192, 256; never 224) at least `registers` rounded up to 32, or 256 when more are used.
uint8_t register_blocks(RenderGeneration generation, uint32_t registers);
// The register count a value stands for (value + 1) x 32; 224 (value 6) is not supported and gives 0.
uint32_t register_count(uint8_t value);
// Mesa's estimate (not a hardware rule): threads per EU = 32 / max(3, value + 1).
uint32_t threads_per_eu_estimate(uint8_t value);
// Writes `value` into `state` (the packet or descriptor dwords). False when `state` is too short, the value not allowed for the
// generation, or the generation is before Xe3 (the field does not exist there; PsKsp1 exists from Xe3P only).
[[nodiscard]] bool set_register_blocks(ArrayView<uint32_t> state, ShaderState which, RenderGeneration generation, uint8_t value);

}  // namespace hardware::intel_xe2
