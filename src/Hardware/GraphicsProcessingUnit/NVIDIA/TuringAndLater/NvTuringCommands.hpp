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

// Push-buffer builders of docs/Hardware/Nvidia/TuringAndLater.md for draws (11.7), inline-to-memory and copy-engine launches (11.8),
// barriers and cache maintenance (11.11), engine-side reports and queries (10.11, 11.12) and the kernel's fence (10.10).
//
// Every builder takes the class ID it writes for and uses only methods the Commands companion lists for that class (the generated
// k<Method>Classes masks): a method a class does not define is refused, never sent on the chance that the hardware decodes it. Each
// call appends a whole group of methods or nothing (NvTuringPushGroup), and every argument is checked against the width of the field
// it goes into. Pure functions of their arguments: the kernel and the user-mode stack both use them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringImage.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// The subchannels NVK binds the classes on (10.5): 3D 0, compute 1 (NvTuringCompute.hpp), inline-to-memory 2, copy 4.
inline constexpr uint32_t kNvTuring3dSubchannel = 0;
inline constexpr uint32_t kNvTuringI2mSubchannel = 2;
inline constexpr uint32_t kNvTuringCopySubchannel = 4;

// Whether a class ID is a Turing-or-later class of the role (the Commands companion's class tables).
[[nodiscard]] bool nv_turing_is_3d_class(uint16_t cls);
[[nodiscard]] bool nv_turing_is_compute_class(uint16_t cls);
[[nodiscard]] bool nv_turing_is_copy_class(uint16_t cls);
[[nodiscard]] bool nv_turing_is_host_class(uint16_t cls);

// ---- Draws (11.7) ----

enum class NvTuringIndexSize : uint8_t { OneByte = 0, TwoBytes = 1, FourBytes = 2 };

// SET_INDEX_BUFFER_A/B (address), SET_INDEX_BUFFER_SIZE_A/B (bytes) and SET_INDEX_BUFFER_E (index size). The address and the size are
// below 2^40 (8-bit upper fields), the address is aligned to the index size.
[[nodiscard]] bool nv_turing_bind_index_buffer(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint64_t address,
                                               uint64_t bytes, NvTuringIndexSize size);

struct NvTuringVertexStream {
  uint32_t index = 0;          // 0 to 31 (kNvTuringVertexStreams)
  bool enable = true;
  uint64_t address = 0;        // below 2^40
  uint64_t bytes = 0;          // below 2^40
  uint32_t stride = 0;         // 0 to 4095 (12-bit STRIDE)
  bool instanced = false;      // SET_VERTEX_STREAM_INSTANCE_A(index).IS_INSTANCED
  uint32_t frequency = 0;      // SET_VERTEX_STREAM_A_FREQUENCY: the instance divisor of an instanced stream
};
inline constexpr uint32_t kNvTuringVertexStreams = 32;
// SET_VERTEX_STREAM_A_FORMAT, _LOCATION_A/B and _FREQUENCY as one run of four, SET_VERTEX_STREAM_SIZE_A/B, SET_VERTEX_STREAM_INSTANCE_A.
[[nodiscard]] bool nv_turing_bind_vertex_stream(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class,
                                                const NvTuringVertexStream& stream);

struct NvTuringDraw {
  uint32_t topology = 0;            // SET_DRAW_CONTROL_A TOPOLOGY value (mthd::threed::set_draw_control_a::topology)
  bool indexed = false;
  uint32_t first = 0;               // first vertex, or first index of the bound index buffer
  uint32_t count = 0;               // vertices or indices
  uint32_t instance_count = 1;
  int32_t vertex_offset = 0;        // added to every index (SET_GLOBAL_BASE_VERTEX_INDEX); indexed draws only
  uint32_t first_instance = 0;      // SET_GLOBAL_BASE_INSTANCE_INDEX
};
// SET_GLOBAL_BASE_VERTEX_INDEX and _INSTANCE_INDEX, then for an indexed draw SET_DRAW_CONTROL_A, _B, DRAW_INDEX_BUFFER_BEGIN_END_A, _B
// as one run of four, for a non-indexed one SET_DRAW_CONTROL_A, _B and DRAW_VERTEX_ARRAY_BEGIN_END_A, _B. A draw with no vertices or
// no instances appends nothing and returns true (it draws nothing on the GPU either). False for an unknown topology, a vertex offset
// on a non-indexed draw, or a class without the methods.
[[nodiscard]] bool nv_turing_draw(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringDraw& draw);

// Render targets (11.7). `format` is the SET_COLOR_TARGET_FORMAT / SET_ZT_FORMAT value of the format table (NvTuringFormats.hpp).
// Width: block linear, in elements (the row pitch divided by the element size for depth, as NVK does, since the Z/S hardware has no
// tile width); pitch layout (colour only), the row pitch in bytes. The array pitch is in bytes and is written divided by 4 (NVK's
// unit, status file).
struct NvTuringColorTarget {
  uint32_t index = 0;               // 0 to 7
  bool disabled = false;            // NVK's null target: address 0, width 64, height 0, FORMAT DISABLED, block linear
  uint64_t address = 0;             // below 2^40
  uint32_t width = 0;               // 28 bits
  uint32_t height = 0;              // 17 bits
  uint32_t format = 0;              // 8 bits
  bool block_linear = true;
  NvTuringTiling tiling;            // block linear: width one GOB, height and depth up to 32 GOBs
  bool third_dimension_is_depth = false;   // 3D image (THIRD_DIMENSION_DEFINES_DEPTH_SIZE) or array (..._ARRAY_SIZE)
  uint32_t third_dimension = 1;     // layers or depth, 28 bits
  uint64_t array_pitch_bytes = 0;   // a multiple of 4 below 2^34
  uint32_t layer = 0;               // 16 bits
};
// SET_COLOR_TARGET_A..LAYER(index) as one run of nine words. Pitch targets are 2D, single-layer and 128-byte aligned in address and
// pitch (NVK); a refused target writes nothing.
[[nodiscard]] bool nv_turing_bind_color_target(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringColorTarget& target);
// SET_CT_SELECT: `count` targets (0 to 8) and the target slot each output goes to.
[[nodiscard]] bool nv_turing_select_color_targets(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t count,
                                                  const uint8_t (&slots)[8]);

struct NvTuringDepthTarget {
  bool enable = true;               // false: SET_ZT_SELECT 0 only
  uint64_t address = 0;             // below 2^40
  uint32_t format = 0;              // SET_ZT_FORMAT V, 5 bits
  NvTuringTiling tiling;            // block linear, width and depth one GOB, height up to 32 GOBs
  uint64_t array_pitch_bytes = 0;   // a multiple of 4 below 2^34
  uint32_t width = 0;               // elements, 28 bits
  uint32_t height = 0;              // 18 bits
  uint32_t layers = 1;              // SET_ZT_SIZE_C THIRD_DIMENSION: the first layer plus the layer count (NVK), 16 bits
  uint32_t first_layer = 0;         // SET_ZT_LAYER, 16 bits
};
// SET_ZT_A, _B, _FORMAT, _BLOCK_SIZE, _ARRAY_PITCH (one run), SET_ZT_SELECT 1, SET_ZT_SIZE_A..C {THIRD_DIMENSION_DEFINES_ARRAY_SIZE},
// SET_ZT_LAYER; disabled: SET_ZT_SELECT 0.
[[nodiscard]] bool nv_turing_bind_depth_target(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringDepthTarget& target);

// ---- Inline to memory (11.8) ----

// LINE_LENGTH_IN = bytes, LINE_COUNT = 1, OFFSET_OUT_UPPER/OFFSET_OUT, PITCH_OUT = bytes, LAUNCH_DMA {DST_MEMORY_LAYOUT PITCH,
// COMPLETION_TYPE FLUSH_DISABLE, SYSMEMBAR_DISABLE}, then the data words with LOAD_INLINE_DATA (non-incrementing), on subchannel 2.
// `cls` is the inline-to-memory class KEPLER_INLINE_TO_MEMORY_B (0xa140): 11.8 names the 3D and compute classes too, but the Commands
// companion lists no LOAD_INLINE_DATA for them (nor any inline-to-memory method for the 3D classes), and no method at all for
// BLACKWELL_INLINE_TO_MEMORY_A (0xcd40), so those are refused (status file). The destination is 4-byte aligned and below 2^57
// (25-bit OFFSET_OUT_UPPER); `data` holds 1 to 0x3fffffff words.
[[nodiscard]] bool nv_turing_inline_to_memory(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, uint64_t destination,
                                              ArrayView<const uint32_t> data);

// ---- Copy engine (11.8) ----

struct NvTuringCopySurface {
  uint64_t address = 0;                 // below 2^49 (17-bit upper fields)
  bool block_linear = false;
  uint32_t pitch = 0;                   // pitch layout: bytes between lines
  // Block linear: the block shape, the GOB type (TuringColor2D; on BLACKWELL_DMA_COPY_B also the Blackwell 8-bit and 16-bit GOBs and
  // 24-bit depth), the level's size (width in bytes, height in rows, depth in slices), the layer and the origin (x in bytes, y rows).
  NvTuringTiling tiling;
  NvTuringGobType gob = NvTuringGobType::TuringColor2D;
  uint32_t width_bytes = 0, height = 0, depth = 1, layer = 0;
  uint32_t origin_x = 0, origin_y = 0;
};

enum class NvTuringRemapSource : uint8_t { SrcX = 0, SrcY = 1, SrcZ = 2, SrcW = 3, ConstA = 4, ConstB = 5, NoWrite = 6 };
struct NvTuringRemap {
  NvTuringRemapSource dst[4] = {NvTuringRemapSource::SrcX, NvTuringRemapSource::SrcY, NvTuringRemapSource::SrcZ, NvTuringRemapSource::SrcW};
  uint32_t component_bytes = 4;         // 1 to 4
  uint32_t src_components = 4;          // 1 to 4
  uint32_t dst_components = 4;          // 1 to 4
  uint32_t const_a = 0, const_b = 0;
};
// The SET_REMAP_COMPONENTS word; false for a size or count outside 1 to 4.
[[nodiscard]] bool nv_turing_remap_components(const NvTuringRemap& remap, uint32_t* out);

// NVK's remapping for copying one aspect of a packed depth/stencil image to or from a buffer (11.8 step 3). Z24S8 depth and stencil
// and ZF32X24S8 depth are one copy (step 0). ZF32X24S8 stencil is two copies through a temporary buffer of 2-byte elements: from a
// buffer into the image step 0 widens each stencil byte (1-byte components, DST_X = SRC_X) and step 1 places it (2-byte components,
// DST_Z = SRC_X); from the image into a buffer step 0 takes it out (2-byte components, DST_X = SRC_Z) and step 1 narrows it (1-byte
// components, DST_X = SRC_X). False for another class, aspect or step (S8Z24 and the others are not described: status file).
// 11.8 gives the component size and the selections only: the result has 4 source and 4 destination components, and the caller
// sets NUM_SRC_COMPONENTS / NUM_DST_COMPONENTS to the element layout of each side of its copy.
enum class NvTuringAspect : uint8_t { Depth, Stencil };
[[nodiscard]] bool nv_turing_zs_aspect_remap(NvTuringZsClass zs, NvTuringAspect aspect, bool buffer_to_image, uint32_t step,
                                             NvTuringRemap* out);
// How many copies the aspect copy needs (1 or 2); 0 for a combination nv_turing_zs_aspect_remap refuses.
[[nodiscard]] uint32_t nv_turing_zs_aspect_copies(NvTuringZsClass zs, NvTuringAspect aspect);

enum class NvTuringCopyTransfer : uint8_t { Pipelined, NonPipelined };
struct NvTuringCopy {
  NvTuringCopySurface src, dst;
  uint32_t line_length = 0;             // bytes per line, or components when remapping
  uint32_t line_count = 1;              // more than 1 sets MULTI_LINE_ENABLE
  NvTuringCopyTransfer transfer = NvTuringCopyTransfer::NonPipelined;
  bool flush = true;                    // FLUSH_ENABLE
  bool remap_enable = false;
  NvTuringRemap remap;
  bool semaphore = false;               // release a four-word semaphore when done
  uint64_t semaphore_address = 0;       // 16-byte aligned, below 2^49
  uint32_t semaphore_payload = 0;
};
// The copy methods of 11.8 steps 1 to 4 on subchannel 4. False for an address above 2^49, a block-linear surface with a GOB type the
// class cannot take (KIND_BPP only on BLACKWELL_DMA_COPY_B; FermiZS never), a block size above 32 GOBs or a width above one GOB, an
// origin that does not fit, a zero line length or count, or a remap the class does not accept.
[[nodiscard]] bool nv_turing_copy(nv_memfifo::NvMemFifoPushWriter& push, uint16_t copy_class, const NvTuringCopy& copy);

// A linear copy of `bytes` bytes, split as NVK does (11.8 step 5): lines of at most 128 KiB (1 << 17 bytes), the whole lines in one
// multi-line launch with both pitches 128 KiB, then the rest as one line. Pipelined after the first launch; the last launch flushes.
inline constexpr uint32_t kNvTuringCopyMaxLine = 1u << 17;
[[nodiscard]] bool nv_turing_copy_buffer(nv_memfifo::NvMemFifoPushWriter& push, uint16_t copy_class, uint64_t src, uint64_t dst,
                                         uint64_t bytes);

// ---- Barriers and cache maintenance (11.11) ----

enum : uint32_t {
  kNvTuringBarrierWaitForIdle = 1u << 0,             // WAIT_FOR_IDLE
  kNvTuringBarrierShaderWrites = 1u << 1,            // INVALIDATE_SHADER_CACHES {DATA, FLUSH_DATA} (implies a wait for idle)
  kNvTuringBarrierTextureData = 1u << 2,             // INVALIDATE_TEXTURE_DATA_CACHE_NO_WFI {LINES ALL}
  kNvTuringBarrierRenderTargetAsTexture = 1u << 3,   // INVALIDATE_RASTER_CACHE_NO_WFI (3D only)
  kNvTuringBarrierShaderGlobalAndConstants = 1u << 4,// INVALIDATE_SHADER_CACHES_NO_WFI {GLOBAL_DATA, CONSTANT}
  kNvTuringBarrierTextureHeaders = 1u << 5,          // INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI {LINES ALL}
  kNvTuringBarrierSamplers = 1u << 6,                // INVALIDATE_SAMPLER_CACHE_NO_WFI {LINES ALL}
  kNvTuringBarrierQmdRewritten = 1u << 7,            // INVALIDATE_SKED_CACHES (compute only)
  kNvTuringBarrierMacroReadsMemory = 1u << 8,        // host SET_REFERENCE, then MME_DMA_SYSMEMBAR (3D only)
  kNvTuringBarrierAll = (1u << 9) - 1,
};
// The methods of each requested need, in the order of the bits (a wait first, so that the _NO_WFI invalidations follow it). `cls` is
// a 3D or compute class on its subchannel; `host_class` is needed only for kNvTuringBarrierMacroReadsMemory. False (nothing written)
// for a need the class does not have, an unknown bit, or no bit at all.
[[nodiscard]] bool nv_turing_barrier(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, uint16_t host_class, uint32_t needs);
// Wait for the copy engine's preceding work: a zero-sized NON_PIPELINED LAUNCH_DMA (LINE_LENGTH_IN = 0, LINE_COUNT = 0).
[[nodiscard]] bool nv_turing_copy_wait(nv_memfifo::NvMemFifoPushWriter& push, uint16_t copy_class);
// CPU writes in system memory made visible to the GPU (host methods, subchannel 0): before Hopper SET_REFERENCE 0, on Hopper WFI and a
// system MEM_OP membar; then MEM_OP_D = L2_SYSMEM_INVALIDATE. False on the Blackwell host classes, whose published headers list
// neither SET_REFERENCE nor WFI (and 0xca6f no MEM_OP): status file.
[[nodiscard]] bool nv_turing_cpu_writes_barrier(nv_memfifo::NvMemFifoPushWriter& push, uint16_t host_class);

// ---- Reports and queries (10.11, 11.12) ----

enum class NvTuringReportKind : uint8_t {
  Availability,     // OPERATION RELEASE, after all preceding writes, pipeline location ALL, one word (the payload)
  Timestamp,        // OPERATION RELEASE, after all preceding writes, the stage's pipeline location, four words
  Counter,          // OPERATION REPORT_ONLY of `counter`, four words, FLUSH_DISABLE (occlusion: ZPASS_PIXEL_CNT64)
};
struct NvTuringReport {
  NvTuringReportKind kind = NvTuringReportKind::Availability;
  uint64_t address = 0;               // below 2^40; 16-byte aligned for four words, 4-byte for one
  uint32_t payload = 0;               // the released value (Availability; ignored by the hardware for four-word reports)
  uint32_t pipeline_location = 0xf;   // Timestamp: set_report_semaphore_d::pipeline_location (3D only)
  uint32_t counter = 0;               // Counter: set_report_semaphore_d::report
};
// SET_REPORT_SEMAPHORE_A..D on the 3D class (subchannel 0) or the compute class (subchannel 1). The compute class has no pipeline
// location and no REPORT_ONLY: a timestamp there is WAIT_FOR_IDLE then a four-word RELEASE, an availability flag WAIT_FOR_IDLE then a
// one-word RELEASE, and a counter is refused.
[[nodiscard]] bool nv_turing_report(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, const NvTuringReport& report);
// A query's begin or end on the 3D class: one four-word REPORT_ONLY record per counter at `address + 16 * i` (occlusion is the
// single counter ZPASS_PIXEL_CNT64; pipeline statistics one per statistic).
[[nodiscard]] bool nv_turing_query_counters(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint64_t address,
                                            ArrayView<const uint32_t> counters);
// The copy engine's release (10.11): SET_SEMAPHORE_A/B, SET_SEMAPHORE_PAYLOAD, LAUNCH_DMA {SEMAPHORE_TYPE RELEASE_FOUR_WORD_SEMAPHORE,
// FLUSH_ENABLE, DATA_TRANSFER_TYPE NONE}, or with `after_copies` a zero-sized NON_PIPELINED launch. Address 16-byte aligned, below 2^49.
[[nodiscard]] bool nv_turing_copy_release(nv_memfifo::NvMemFifoPushWriter& push, uint16_t copy_class, uint64_t address, uint32_t payload,
                                          bool after_copies);

// ---- The kernel's fence (10.10) ----

// SEM_ADDR_LO/HI, SEM_PAYLOAD_LO = sequence, SEM_EXECUTE = RELEASE | RELEASE_WFI | 32-bit payload; MEM_OP_A..D system membar (where
// the host class has MEM_OP); NON_STALL_INTERRUPT (where it has it). `subc` is the channel's subchannel the host methods go on.
// MemoryAndFifo's writer checks the address (4-byte aligned, below 2^40, 2^57 on Hopper and later).
[[nodiscard]] bool nv_turing_fence_release(nv_memfifo::NvMemFifoPushWriter& push, uint16_t host_class, uint32_t subc, uint64_t address,
                                           uint32_t sequence);
// Wait for another channel's fence: SEM_ADDR_LO/HI, SEM_PAYLOAD_LO = value, SEM_EXECUTE = ACQ_CIRC_GEQ | ACQUIRE_SWITCH_TSG | 32-bit.
[[nodiscard]] bool nv_turing_fence_acquire(nv_memfifo::NvMemFifoPushWriter& push, uint16_t host_class, uint32_t subc, uint64_t address,
                                           uint32_t value);

}  // namespace hardware::nv_turing
