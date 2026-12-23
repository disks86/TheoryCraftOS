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

// The render and compute state rules of docs/Hardware/Intel/Gen9Skylake.md 11.4 to 11.7, as command emitters and small state trackers
// for whoever builds render-engine batches (the unit's graphics backend, a user-mode driver):
//
//  - 11.4 the render context setup sequence and the standard sample positions (3DSTATE_SAMPLE_PATTERN);
//  - 11.5 PIPELINE_SELECT with the Gen9 flush, CC-pointer, MEDIA_VFE_STATE and Gemini Lake barrier-mode rules; object-level
//    preemption (CS_CHICKEN1) and the draws that must run without it; pixel hashing (GT_MODE);
//  - 11.6 the push-constant commit, the VF cache 4 GiB tracker and its invalidation, a PIPE_CONTROL emitter that applies every Gen9
//    PIPE_CONTROL rule (and the Skylake GT4 query fix), and the stencil PMA fix;
//  - 11.7 the GPGPU dispatch: MEDIA_VFE_STATE, MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, the interface descriptor,
//    GPGPU_WALKER (direct or indirect), MEDIA_STATE_FLUSH.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAux.hpp"   // kCacheMode1
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklL3Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// Registers of 11.4 to 11.6.
inline constexpr uint32_t kCacheMode0 = 0x7000;
inline constexpr uint32_t kGtMode = 0x7008;
inline constexpr uint32_t kCommonSliceChicken2 = 0x7014;
inline constexpr uint32_t kCsDebugMode2 = 0x20D8;
inline constexpr uint32_t kSliceCommonEcoChicken1 = 0x731C;
inline constexpr uint32_t kCsChicken1 = 0x2580;
inline constexpr uint32_t kGpgpuDispatchDimX = 0x2500, kGpgpuDispatchDimY = 0x2504, kGpgpuDispatchDimZ = 0x2508;
// Values of 11.4 steps 4 to 6 and 11.6.
inline constexpr uint32_t kCsDebugMode2ConstantOffsetDisable = 0x00100010u;
inline constexpr uint32_t kCsDebugMode2Vulkan = 0x00900090u;          // + "disable gather at set shader"
inline constexpr uint32_t kCommonSliceChicken2Vulkan = 0x10001000u;
inline constexpr uint32_t kCacheMode1Setup = 0x02120212u;
inline constexpr uint32_t kBarrierMode3d = 0x00800080u, kBarrierModeGpgpu = 0x00800000u;
inline constexpr uint32_t kPmaFixOn = 0x00200020u, kPmaFixOff = 0x00200000u;
inline constexpr uint32_t kCsChicken1ObjectLevelOn = 0x00010001u, kCsChicken1ObjectLevelOff = 0x00010000u;
inline constexpr uint32_t kMaxStateBufferPages = 0xFFFFF;

enum class Pipeline : uint8_t { ThreeD, Media, Gpgpu };

// --- 11.4 standard sample positions, in sixteenths of a pixel (x, y), sample 0 first.
struct SamplePosition {
  uint8_t x, y;
};
// The positions of a sample count (1, 2, 4, 8, 16); an empty view for other counts.
ArrayView<const SamplePosition> standard_sample_positions(uint32_t samples);
// 3DSTATE_SAMPLE_PATTERN with every count's standard positions (u0.4).
[[nodiscard]] intel_mem::MemStatus emit_sample_pattern(intel_mem::IntelMemCommandWriter& w);

// --- 11.4 render context setup.
struct RenderSetup {
  uint64_t surface_state_base = 0;     // 4 KiB aligned
  uint64_t dynamic_state_base = 0;
  uint64_t instruction_base = 0;
  uint64_t bindless_base = 0;          // with bindless_pages != 0
  uint32_t bindless_pages = 0;         // 0: no bindless surface state heap
  uint32_t mocs = 0x04;                // the "cached" MOCS value (index 2 << 1, 9.4) for every base
  uint64_t scratch_address = 0;        // 8-byte aligned, the post-sync write before STATE_BASE_ADDRESS
  bool scratch_ggtt = false;
  bool vulkan_debug_bits = false;      // CS_DEBUG_MODE2 with bit 7 and COMMON_SLICE_CHICKEN2 bit 12 (the Vulkan driver's form)
  uint32_t drawing_width = 0;          // 0: the full 65536 x 65536 rectangle
  uint32_t drawing_height = 0;
  L3Config l3{0, 48, 48, 0, 0};
  PushConstantSplit push;
};
// Steps 1 to 7 in order. BadArgument for an unaligned base or scratch address, a bindless heap without pages or with more than
// 0xFFFFF, a drawing rectangle larger than 65536, an L3 row the part may not program, a push split over 32 KiB.
[[nodiscard]] intel_mem::MemStatus emit_render_context_setup(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                             const IntelSklIdentity& identity, const IntelSklLimits& limits,
                                                             const RenderSetup& setup);

// --- 11.5 PIPELINE_SELECT.
// Dword 0 for a selection: 0x69040000 | mask 3 << 8 | selection.
constexpr uint32_t pipeline_select_dword(Pipeline to) { return 0x69040300u | static_cast<uint32_t>(to); }
// The Gen9 sequence from `from` to `to` (nothing when they are equal): to GPGPU the CC state pointer made invalid; the flush (without
// the render target and depth flushes when leaving GPGPU); the cache invalidation (with CS stall when leaving GPGPU); to 3D from
// GPGPU a MEDIA_VFE_STATE with `vfe_max_threads` and 2 URB entries of size 2; PIPELINE_SELECT; on Gemini Lake the barrier mode.
// After a switch to GPGPU the caller re-emits MEDIA_CURBE_LOAD (pipeline_switch_needs_curbe).
[[nodiscard]] intel_mem::MemStatus emit_pipeline_select(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                        const IntelSklIdentity& identity, Pipeline from, Pipeline to, uint32_t vfe_max_threads);
constexpr bool pipeline_switch_needs_curbe(Pipeline from, Pipeline to) { return from != to && to == Pipeline::Gpgpu; }

// --- 11.5 object-level preemption.
struct DrawShape {
  uint32_t topology = 4;          // enums::PrimTopoType3d
  bool geometry_shader = false;
  uint32_t instance_count = 1;
};
// Whether Gen9 can replay the draw after a mid-object preemption: not for line strips with adjacency under a geometry shader,
// triangle fans, line loops, or more than one instance.
bool draw_allows_object_preemption(const DrawShape& draw);
// PIPE_CONTROL (render target flush, CS stall, post-sync write-immediate to `scratch`) then CS_CHICKEN1 replay mode on or off.
[[nodiscard]] intel_mem::MemStatus emit_object_preemption(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                          bool enable, uint64_t scratch, bool ggtt);
// Keeps CS_CHICKEN1 bit 0 in step with the draws of a batch: emits only when a draw needs the other setting.
class ObjectPreemptionTracker {
 public:
  explicit ObjectPreemptionTracker(bool initially_on = false) : on_(initially_on) {}
  [[nodiscard]] intel_mem::MemStatus before_draw(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                 const DrawShape& draw, uint64_t scratch, bool ggtt);
  bool on() const { return on_; }

 private:
  bool on_;
};

// --- 11.5 pixel hashing.
enum SubsliceHash : uint8_t { kHash8x8 = 0, kHash16x4 = 1, kHash8x4 = 2, kHash16x16 = 3 };
enum SliceHash : uint8_t { kSliceHashNormal = 0, kSliceHashDisabled = 1, kSliceHash32x16 = 2, kSliceHash32x32 = 3 };
// The masked GT_MODE value: subslice hashing (bits 9:8) and, on multi-slice parts, slice hashing (bits 12:11); bits 5:0 (the IZ
// hashing of 16.2) keep their value because their mask bits stay clear.
uint32_t gt_mode_hashing_value(SubsliceHash subslice, SliceHash slice, bool multi_slice);
class PixelHashTracker {
 public:
  explicit PixelHashTracker(bool multi_slice) : multi_slice_(multi_slice) {}
  // Normal (16x4, slices 32x32) or downscaled (8x4, slices normal) rendering of a `width` x `height` area. Emits PIPE_CONTROL (stall at
  // scoreboard, CS stall) and the MI_LOAD_REGISTER_IMM of GT_MODE when the mode changes and the area is larger than the new block.
  [[nodiscard]] intel_mem::MemStatus set(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w, bool downscaled,
                                         uint32_t width, uint32_t height);
  bool downscaled() const { return downscaled_; }
  bool programmed() const { return programmed_; }

 private:
  bool multi_slice_;
  bool downscaled_ = false;
  bool programmed_ = false;
};

// --- 11.6 push constants: 3DSTATE_BINDING_TABLE_POINTERS_xS after every 3DSTATE_CONSTANT_xS. `stage` is a PushStage; `offset` is
// the binding table's offset from Surface State Base (32-byte aligned, below 64 KiB).
[[nodiscard]] intel_mem::MemStatus emit_binding_table_pointers(intel_mem::IntelMemCommandWriter& w, PushStage stage, uint32_t offset);

// --- 11.6 VF cache.
inline constexpr uint32_t kVfSlots = 34;          // 33 vertex buffers and the index buffer
inline constexpr uint32_t kVfIndexSlot = 33;
class VfCacheTracker {
 public:
  // A binding of [address, address + size) at `slot`. True when the range together with the slot's ranges used since the last
  // invalidation spans more than 4 GiB: emit_vf_invalidate first (then invalidated()). False and nothing recorded for a bad slot.
  [[nodiscard]] bool bind(uint32_t slot, uint64_t address, uint64_t size);
  // A draw used the bound ranges of the slots in `slots` (bit i = slot i).
  void drawn(uint64_t slots);
  // The VF cache was invalidated.
  void invalidated();
  bool bad_slot() const { return bad_slot_; }

 private:
  struct Range {
    uint64_t start = 0, end = 0;   // 64-byte aligned, end exclusive; start == end: empty
  };
  Range bound_[kVfSlots];
  Range dirty_[kVfSlots];
  bool bad_slot_ = false;
};
// The VF invalidation: a PIPE_CONTROL with no bits, then one with VF cache invalidate, CS stall and a post-sync write-immediate to
// `scratch` (8-byte aligned).
[[nodiscard]] intel_mem::MemStatus emit_vf_invalidate(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                      uint64_t scratch, bool ggtt);

// --- 11.6 PIPE_CONTROL rules.
struct PipeControlContext {
  Pipeline mode = Pipeline::ThreeD;
  bool skylake_gt4 = false;      // the query-write fix
  uint64_t scratch = 0;          // for the post-sync writes the rules add (8-byte aligned)
  bool scratch_ggtt = false;
};
// Emits a PIPE_CONTROL with dword-1 `flags` and the commands the Gen9 rules put around it: a null PIPE_CONTROL and a post-sync
// write before a VF invalidation; a CS-stall-only PIPE_CONTROL before a post-sync one in GPGPU mode; CS stall added for TLB
// invalidation, media state clear, indirect state pointers disable, texture invalidation in GPGPU mode, and (Skylake GT4) timestamp
// and depth-count writes; a write-immediate added to an LRI post-sync or flush-LLC. BadArgument for a depth stall combined with stall
// at scoreboard or a render target flush, or an unaligned address. `address`/`value` are the caller's post-sync operation, if any.
[[nodiscard]] intel_mem::MemStatus emit_pipe_control_checked(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                             const PipeControlContext& context, uint32_t flags, uint64_t address = 0,
                                                             uint64_t value = 0, bool ggtt = false);

// --- 11.6 stencil PMA fix.
struct PmaState {
  bool hiz_enabled = false;
  bool pixel_shader = false;
  bool ps_forces_early_tests = false;
  bool stencil_write = false;          // stencil writes effectively enabled
  bool stencil_test = false;
  bool ps_computes_stencil = false;
  bool ps_may_kill = false;            // discard, alpha test, alpha to coverage, sample mask output
  bool ps_computes_depth = false;
  bool depth_operation = false;        // a HiZ/depth resolve or clear is being drawn
};
bool pma_fix_wanted(const PmaState& state);
// PIPE_CONTROL (depth flush, render target flush, CS stall), CACHE_MODE_0 bit 5, PIPE_CONTROL (depth stall, depth flush).
[[nodiscard]] intel_mem::MemStatus emit_pma_fix(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w, bool enable);
class PmaFixTracker {
 public:
  [[nodiscard]] intel_mem::MemStatus update(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w, const PmaState& state);
  bool on() const { return on_; }

 private:
  bool on_ = false;
  bool known_ = false;
};

// --- 11.7 compute.
struct ComputeDispatch {
  uint32_t simd = 16;                       // 8, 16 or 32
  uint32_t group_size[3] = {1, 1, 1};       // invocations per thread group
  uint32_t groups[3] = {1, 1, 1};           // thread groups (direct dispatch)
  bool indirect = false;                    // counts loaded from indirect_address (three dwords)
  uint64_t indirect_address = 0;            // 4-byte aligned
  bool indirect_ggtt = false;
  // MEDIA_VFE_STATE.
  bool vfe_changed = true;                  // emit MEDIA_VFE_STATE (behind a stalling PIPE_CONTROL)
  uint32_t urb_entries = 2;
  uint32_t urb_entry_size = 2;
  uint32_t curbe_allocation = 0;            // in 256-bit units
  uint64_t scratch_base = 0;                // 1 KiB aligned; 0: no scratch
  uint32_t per_thread_scratch = 0;          // encoded field (0 to 11)
  // CURBE and interface descriptor, offsets from Dynamic State Base.
  uint32_t curbe_offset = 0;                // 64-byte aligned
  uint32_t curbe_bytes = 0;                 // 0: no MEDIA_CURBE_LOAD; a multiple of 32
  uint32_t descriptor_offset = 0;           // 64-byte aligned
  uint32_t slm_bytes = 0;                   // shared local memory per group (needs an L3 configuration with SLM)
};
// Threads per group (invocations / SIMD, rounded up) and the right execution mask of the last thread.
uint32_t compute_threads_per_group(const ComputeDispatch& d);
uint32_t compute_right_mask(const ComputeDispatch& d);
// The SLM size code of the interface descriptor for a byte count: 0, then 1 KiB to 64 KiB as powers of two (codes 1 to 7). False
// above 64 KiB.
[[nodiscard]] bool slm_size_code(uint32_t bytes, uint32_t* code);

struct InterfaceDescriptor {
  uint64_t kernel_offset = 0;           // from Instruction Base, 64-byte aligned
  uint32_t sampler_offset = 0;          // from Dynamic State Base, 32-byte aligned; 0 with sampler_count 0
  uint32_t sampler_count = 0;           // 0 to 16
  uint32_t binding_table_offset = 0;    // from Surface State Base, 32-byte aligned
  uint32_t binding_table_entries = 0;   // 0 to 31 (prefetch count)
  uint32_t constant_read_length = 0;    // per-thread constant data, in 256-bit registers
  uint32_t cross_thread_read_length = 0;
  bool barrier = false;
};
// The 8-dword INTERFACE_DESCRIPTOR_DATA for a dispatch. BadArgument for an unaligned offset, a field out of range, a thread group of
// more than 64 threads, or shared local memory without an SLM partition in `l3`.
[[nodiscard]] intel_mem::MemStatus build_interface_descriptor(const ComputeDispatch& d, const InterfaceDescriptor& desc, const L3Config& l3,
                                                              ArrayView<uint32_t> out);
// The dispatch, in a GPGPU-selected pipeline: [PIPE_CONTROL CS stall, MEDIA_VFE_STATE], [MEDIA_CURBE_LOAD],
// MEDIA_INTERFACE_DESCRIPTOR_LOAD, [MI_LOAD_REGISTER_MEM x3 of the dispatch dimensions], GPGPU_WALKER, MEDIA_STATE_FLUSH.
// `vfe_max_threads` from vfe_max_threads() (11.7). BadArgument for a bad SIMD size, an empty or too large group, zero groups,
// unaligned offsets or addresses.
[[nodiscard]] intel_mem::MemStatus emit_compute_dispatch(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                         const ComputeDispatch& d, uint32_t vfe_max_threads);

}  // namespace hardware::intel_skl
