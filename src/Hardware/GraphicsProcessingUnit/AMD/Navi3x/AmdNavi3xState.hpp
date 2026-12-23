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

// GFX11 rendering and compute state (docs/Hardware/AMD/Navi3x.md 11.4 to 11.7 and 16.3): image, buffer and attribute-ring descriptors,
// colour and depth target registers, the GDS switch of a VMID, the attribute / tessellation / scratch rings, RELEASE_MEM and
// ACQUIRE_MEM with their GCR controls and the pixel-wait-sync pair, the occlusion counter set-up, the GFX11 graphics and compute
// preamble, and the hardware-bug rules a driver applies (export conflict, DRAW_OPAQUE, no PERFCOUNTER_STOP).
//
// Register state is produced as RegWrite lists in register-space terms; emit_register_writes() turns a list into SET_*_REG packets,
// one per run of consecutive registers. Everything here builds words; nothing touches the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSurface.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {
class AmdNavi3xGc;
}

namespace hardware::amd_navi3x::state {

using amd_core::pm4::RegisterSpace;

struct RegWrite {
  RegisterSpace space;
  uint32_t index;    // dword index inside the space (what SET_*_REG takes)
  uint32_t value;
};
// A list being filled: refuses (and stays failed) when it runs out of room.
class RegList {
 public:
  explicit RegList(ArrayView<RegWrite> storage) : storage_(storage) {}
  void add(RegisterSpace space, uint32_t index, uint32_t value);
  template <class R> void add(uint32_t value) { add(R::kSpace, R::kIndex, value); }
  bool ok() const { return ok_; }
  uint32_t count() const { return count_; }
  ArrayView<const RegWrite> writes() const { return ArrayView<const RegWrite>(storage_.begin(), count_); }

 private:
  ArrayView<RegWrite> storage_;
  uint32_t count_ = 0;
  bool ok_ = true;
};
// SET_*_REG packets for the writes, merging runs of consecutive indices in one space (in list order). False if the writer failed.
[[nodiscard]] bool emit_register_writes(amd_core::AmdCorePm4Writer& writer, ArrayView<const RegWrite> writes);

// --- 11.4 image descriptor ---------------------------------------------------------------------------------------------------------
struct ImageView {
  uint64_t address = 0;              // 256-byte aligned, below 2^48
  uint32_t tile_swizzle = 0;         // the pipe/bank XOR, ORed into word 0
  uint32_t format = 0;               // GFX11_FORMAT (8 bits); a 32_FLOAT depth view takes 32_FLOAT_CLAMP
  bool depth_view = false;
  uint32_t width = 1, height = 1;    // 1 .. 16384
  uint32_t type = 0;                 // the descriptor TYPE (4 bits)
  surface::SwizzleMode mode = surface::SwizzleMode::kLinear;
  uint8_t dst_sel[4] = {4, 5, 6, 7}; // DST_SEL_X..W (3 bits each)
  uint32_t bc_swizzle = 0;           // BC_SWIZZLE (0..5)
  uint32_t levels = 1, base_level = 0, last_level = 0;   // levels - 1 in MAX_MIP; ignored for MSAA
  uint32_t samples_log2 = 0;
  uint32_t first_layer = 0, last_layer = 0;              // BASE_ARRAY and DEPTH (13 bits)
  bool custom_pitch = false;         // a linear 2D view with a custom pitch: DEPTH = pitch - 1, PITCH_MSB
  uint32_t pitch = 0;                // elements, multiple of 256 bytes
  uint32_t bytes_per_element = 4;
  bool uav3d = false;                // a 3D image bound as a storage image of one level
  uint32_t min_lod = 0;              // 4.8 fixed point, clamped to 15.0
  // Metadata: DCC or TC-compatible HTILE.
  bool dcc = false, tc_htile = false;
  uint64_t meta_address = 0;         // 256-byte aligned
  uint32_t meta_alignment_log2 = 8;  // the metadata alignment (the tile swizzle is masked to it)
  bool meta_pipe_aligned = true;
  surface::DccSettings dcc_settings;
  bool alpha_is_on_msb = false;
  bool write_compress = false;       // DCC image stores (must be a dcc_image_store_allowed() setting)
};
struct ImageDescriptor {
  uint32_t words[8];
};
// The 8 words of 11.4. Absent on a bad argument (alignment, range of a field, custom pitch on a non-linear or array view, write
// compression with a setting the chip cannot store, metadata without its address).
[[nodiscard]] Optional<ImageDescriptor> image_descriptor(const ChipInfo& chip, const ImageView& view);

// --- 11.4 buffer descriptor and the attribute ring's ----------------------------------------------------------------------------
struct BufferView {
  uint64_t address = 0;              // below 2^48
  uint32_t stride = 0;               // 14 bits
  uint32_t swizzle_enable = 0;       // 2 bits
  uint32_t num_records = 0;
  uint8_t dst_sel[4] = {4, 5, 6, 7};
  uint32_t format = 0;               // GFX11_FORMAT, 6 bits
  uint32_t index_stride = 0;         // 2 bits
  bool add_tid = false;
  uint32_t oob_select = 0;           // 0..3
};
struct BufferDescriptor {
  uint32_t words[4];
};
[[nodiscard]] Optional<BufferDescriptor> buffer_descriptor(const BufferView& view);
// Whether an access at (index, offset, payload bytes) is out of bounds under the GFX11 OOB_SELECT rules (11.4).
bool buffer_access_out_of_bounds(const BufferView& view, uint64_t index, uint64_t offset, uint64_t payload);
// The attribute-ring descriptor: format 32_32_32_32_FLOAT, XYZW, OOB_SELECT 0, SWIZZLE_ENABLE 3, INDEX_STRIDE 2, and either RADV's
// (the ring base, NUM_RECORDS = the ring bytes, STRIDE 0) or radeonsi's (the per-wave base, NUM_RECORDS all ones, STRIDE 16 x exports).
[[nodiscard]] Optional<BufferDescriptor> attribute_ring_descriptor_radv(uint64_t ring_address, uint32_t ring_bytes);
[[nodiscard]] Optional<BufferDescriptor> attribute_ring_descriptor_radeonsi(uint64_t wave_address, uint32_t param_exports,
                                                                           uint32_t prim_param_exports);

// --- 11.4 sampler border colour -----------------------------------------------------------------------------------------------
// Word 3 of a sampler with its BORDER_COLOR_PTR (12 bits) and BORDER_COLOR_TYPE (2 bits) set; other bits kept.
[[nodiscard]] Optional<uint32_t> sampler_word3_border(uint32_t word3, uint32_t border_color_ptr, uint32_t border_color_type);

// --- 11.4 colour and depth targets ------------------------------------------------------------------------------------------
struct ColorTarget {
  uint32_t slot = 0;                 // 0..7
  uint64_t address = 0;              // 256-byte aligned
  uint32_t tile_swizzle = 0;
  uint32_t first_layer = 0, last_layer = 0, level = 0;
  uint32_t format = 0;               // ColorFormat (5 bits)
  uint32_t number_type = 0;          // SurfaceNumber
  uint32_t comp_swap = 0;            // SurfaceSwap
  uint32_t storage_samples_log2 = 0;
  bool force_dst_alpha_1 = false;
  uint32_t width = 1, height = 1, levels = 1, layers = 1;
  bool custom_pitch = false;
  uint32_t pitch = 0;
  surface::SwizzleMode mode = surface::SwizzleMode::kLinear;
  surface::ResourceType resource_type = surface::ResourceType::k2D;
  bool dcc = false;
  uint64_t dcc_address = 0;
  uint32_t dcc_alignment_log2 = 8;
  bool dcc_pipe_aligned = true;
  surface::DccSettings dcc_settings;
  uint32_t samples_log2 = 0;         // for the fragment override of CB_COLORn_FDCC_CONTROL
};
// The registers of one colour target (BASE, VIEW, INFO, ATTRIB, FDCC_CONTROL, DCC_BASE, BASE_EXT, DCC_BASE_EXT, ATTRIB2, ATTRIB3).
[[nodiscard]] bool color_target_registers(const ChipInfo& chip, const ColorTarget& target, RegList& out);

struct DepthTarget {
  uint64_t z_address = 0, stencil_address = 0;   // 256-byte aligned
  bool has_stencil = false;
  uint32_t z_format = 0;             // ZFormat
  uint32_t width = 1, height = 1, levels = 1;
  uint32_t first_layer = 0, last_layer = 0, level = 0;
  uint32_t samples_log2 = 0;
  surface::SwizzleMode mode = surface::SwizzleMode::k64KB_Z_X;
  bool z_read_only = false, stencil_read_only = false;
  bool htile = false;
  uint64_t htile_address = 0;
  bool htile_stencil_disabled = false;   // HTILE without stencil
  bool allow_expclear = false;
  bool tc_compatible = false;
  uint32_t decompress_on_n_zplanes = 0;  // 4 bits, the caller's rule
};
// DB_Z_INFO, DB_STENCIL_INFO, DB_DEPTH_VIEW, DB_DEPTH_SIZE_XY, the read / write bases with their _HI registers, and with HTILE
// DB_HTILE_DATA_BASE / _HI and DB_HTILE_SURFACE.
[[nodiscard]] bool depth_target_registers(const DepthTarget& target, RegList& out);

// --- 11.4 GDS per VMID --------------------------------------------------------------------------------------------------------
struct GdsAllocation {
  uint32_t gds_base = 0, gds_size = 0;    // 16 / 17 bits
  uint32_t gws_base = 0, gws_size = 0;    // 6 / 7 bits
  uint32_t oa_base = 0, oa_size = 0;      // a bit range inside 16
};
// The WRITE_DATA register writes of a VM switch on a kernel gfx or compute ring. False on a bad argument or a failed writer.
[[nodiscard]] bool emit_gds_switch(const AmdNavi3xGc& gc, amd_core::AmdCorePm4Writer& writer, uint32_t vmid, const GdsAllocation& gds);
// GDS_COMPUTE_MAX_WAVE_ID for ordered GDS operations: total CUs x 32 - 1.
uint32_t gds_compute_max_wave_id(uint32_t total_cus);

// --- 11.5 rings --------------------------------------------------------------------------------------------------------------
// Mesa's attribute-ring size per SE: 1400 KiB with a MALL, else 768 KiB with at least 2 MiB of L2, else half the L2; rounded up to
// 64 KiB.
uint32_t attribute_ring_bytes_per_se(const ChipInfo& chip, uint64_t l2_bytes);
struct AttributeRing {
  uint64_t address = 0;              // 64 KiB aligned; bits 63:32 must be `descriptor_high`
  uint32_t bytes_per_se = 0;         // multiple of 64 KiB, at least 64 KiB
  uint32_t shader_engines = 1;
  uint32_t descriptor_high = 0;      // the 32-bit address space's high bits
};
// The SET_UCONFIG_REG run of 4 from SPI_GS_THROTTLE_CNTL1. False when the ring breaks a rule of 11.5 (16 MiB at most in total).
[[nodiscard]] bool attribute_ring_registers(const ChipInfo& chip, const AttributeRing& ring, RegList& out);

struct TessRingSizes {
  uint32_t workgroups_per_se = 0;
  uint64_t offchip_bytes = 0, tess_factor_bytes = 0;
};
TessRingSizes tess_ring_sizes(uint32_t cus_per_sa, uint32_t sas_per_se, uint32_t shader_engines);
// The buffer holds the off-chip ring followed by the tess-factor ring: VGT_TF_RING_SIZE (per SE), VGT_HS_OFFCHIP_PARAM (per SE),
// VGT_TF_MEMORY_BASE / _HI (the tess-factor ring, 256-byte aligned).
[[nodiscard]] bool tess_ring_registers(uint64_t buffer_address, const TessRingSizes& sizes, uint32_t shader_engines, RegList& out);

struct Scratch {
  uint32_t waves = 0;                // 12 bits
  uint32_t bytes_per_wave = 0;       // multiple of 256, WAVESIZE in 256-byte units (15 bits)
  uint64_t address = 0;              // 256-byte aligned
};
// Graphics: SPI_TMPRING_SIZE and the two scratch base registers after it. Compute: COMPUTE_TMPRING_SIZE and
// COMPUTE_DISPATCH_SCRATCH_BASE_LO / HI.
[[nodiscard]] bool scratch_registers(const Scratch& scratch, bool compute, RegList& out);

// --- 11.6 synchronisation and cache control ----------------------------------------------------------------------------------
// GCR action bits of RELEASE_MEM body dword 0 (bits 24:12 of the packet word), already in place.
namespace release_gcr {
inline constexpr uint32_t kGlmWb = 1u << 12, kGlmInv = 1u << 13, kGlvInv = 1u << 14, kGl1Inv = 1u << 15, kGl2Us = 1u << 16,
                          kGl2Discard = 1u << 19, kGl2Inv = 1u << 20, kGl2Wb = 1u << 21, kGlkWb = 1u << 24;
constexpr uint32_t gl2_range(uint32_t v) { return (v & 3) << 17; }
constexpr uint32_t seq(uint32_t v) { return (v & 3) << 22; }
inline constexpr uint32_t kMask = 0x1FFF000u;
}  // namespace release_gcr
// The ACQUIRE_MEM GCR_CNTL bits (10.5).
namespace acquire_gcr {
constexpr uint32_t gli_inv(uint32_t v) { return v & 3; }
constexpr uint32_t gl1_range(uint32_t v) { return (v & 3) << 2; }
inline constexpr uint32_t kGlmWb = 1u << 4, kGlmInv = 1u << 5, kGlkWb = 1u << 6, kGlkInv = 1u << 7, kGlvInv = 1u << 8, kGl1Inv = 1u << 9,
                          kGl2Us = 1u << 10, kGl2Discard = 1u << 13, kGl2Inv = 1u << 14, kGl2Wb = 1u << 15, kRangeIsPa = 1u << 18;
constexpr uint32_t gl2_range(uint32_t v) { return (v & 3) << 11; }
constexpr uint32_t seq(uint32_t v) { return (v & 3) << 16; }
inline constexpr uint32_t kAll = 0x0000C3B1u;   // the kernel's full write-back and invalidate
inline constexpr uint32_t kMask = 0x7FFFFu;
}  // namespace acquire_gcr

enum class ReleaseEvent : uint8_t { kBottomOfPipeTs, kCacheFlushAndInvTs, kPsDone, kCsDone };
enum class ReleaseData : uint8_t { kNone = 0, kLow32 = 1, kData64 = 2, kGpuClock = 3, kSystemClock = 4 };
enum class ReleaseInterrupt : uint8_t { kNone = 0, kInterruptOnly = 1, kAfterWriteConfirm = 2 };
struct ReleaseMem {
  ReleaseEvent event = ReleaseEvent::kCacheFlushAndInvTs;
  uint32_t gcr = 0;                  // release_gcr bits
  uint32_t cache_policy = 3;
  ReleaseData data = ReleaseData::kNone;
  ReleaseInterrupt interrupt = ReleaseInterrupt::kNone;
  uint64_t address = 0;              // 4-byte aligned, 8 for 64-bit data and the clocks
  uint64_t value = 0;
  bool compute = false;              // the MEC layout (no PWS)
  uint32_t mes_action = 0;           // user queues: mes_action_id (0..3)
  bool add_doorbell_offset = false;  // user queues: the interrupt carries the queue's doorbell offset
  uint32_t int_ctxid = 0;
};
// RELEASE_MEM (0x49), 7 body dwords. False on a bad argument or a failed writer.
[[nodiscard]] bool emit_release_mem(amd_core::AmdCorePm4Writer& writer, const ReleaseMem& release);

enum class AcquireEngine : uint8_t { kPfp, kMe, kMec };
// ACQUIRE_MEM (0x58) over the whole address space with `gcr` (acquire_gcr bits): 7 body dwords.
[[nodiscard]] bool emit_acquire_mem(amd_core::AmdCorePm4Writer& writer, AcquireEngine engine, uint32_t gcr);

// Pixel wait sync.
enum class PwsStage : uint8_t { kPreDepth = 0, kPreShader = 1, kPreColor = 2, kPrePixelShader = 3, kCpPfp = 4, kCpMe = 5 };
enum class PwsCounter : uint8_t { kTimestamp = 0, kPsDone = 1, kCsDone = 2 };
// Step 1: RELEASE_MEM with pws_enable for BOTTOM_OF_PIPE_TS, PS_DONE or CS_DONE and the GCR write-back actions, no memory write.
[[nodiscard]] bool emit_pws_signal(amd_core::AmdCorePm4Writer& writer, ReleaseEvent event, uint32_t gcr);
// Step 2: ACQUIRE_MEM waiting at `stage` for the event counter, skipping `count` (0..63) earlier events, then the GCR invalidations.
[[nodiscard]] bool emit_pws_wait(amd_core::AmdCorePm4Writer& writer, PwsStage stage, PwsCounter counter, uint32_t count, uint32_t gcr);
// The counter a release event advances (BOTTOM_OF_PIPE_TS: timestamp; PS_DONE; CS_DONE); absent for CACHE_FLUSH_AND_INV_TS.
[[nodiscard]] Optional<PwsCounter> pws_counter_of(ReleaseEvent event);

// The occlusion-counter set-up of the preamble: EVENT_WRITE PIXEL_PIPE_STAT_CONTROL with the render-backend mask (`render_backends`
// bits, at most 64) and STRIDE 2.
[[nodiscard]] bool emit_occlusion_counter_setup(amd_core::AmdCorePm4Writer& writer, uint32_t render_backends, uint32_t stride = 2);
// EVENT_WRITE of an event without data (one body dword). Refuses PERFCOUNTER_STOP on GFX11 (16.3).
[[nodiscard]] bool emit_event(const ChipInfo& chip, amd_core::AmdCorePm4Writer& writer, uint32_t event_type, uint32_t event_index = 0);

// --- 11.7 preamble ------------------------------------------------------------------------------------------------------------
struct PreambleConfig {
  uint32_t shader_engines = 1;               // 1..8
  uint32_t address32_high = 0;               // the 32-bit address space's high bits (shader and descriptor region)
  uint64_t border_color_address = 0;         // 256-byte aligned
  uint32_t dispatch_interleave = 0;          // 0, 64, 128, 256 or 512
  uint32_t tile_steering_override = 0;       // the kernel's PA_SC_TILE_STEERING_OVERRIDE
  uint32_t render_backends = 0;              // max_render_backends
  uint32_t pbb_max_alloc_count = 16;
  bool depth_cache_in_gl2 = true;            // radeonsi's default; RADV: false
  bool color_cache_in_gl2 = false;
};
inline constexpr uint32_t kComputePreambleWrites = 17, kGraphicsPreambleWrites = 44;
// The compute preamble (11.7 and the shared GFX10.3 part of Navi1x.md 11.6).
[[nodiscard]] bool compute_preamble(const PreambleConfig& config, RegList& out);
// The graphics preamble register writes; the occlusion-counter EVENT_WRITE goes with emit_occlusion_counter_setup().
[[nodiscard]] bool graphics_preamble(const ChipInfo& chip, const PreambleConfig& config, RegList& out);
uint32_t db_rmi_l2_cache_control(bool depth_cache_in_gl2);
uint32_t cb_rmi_gl2_cache_control(bool color_cache_in_gl2, uint32_t render_backends);

// --- 16.3 driver-state rules --------------------------------------------------------------------------------------------------
// The export-conflict override of DB_SHADER_CONTROL (GFX11, not 11.5 or 11.7): with 1 coverage sample and blending on a written
// target set OVERRIDE_INTRINSIC_RATE_ENABLE and OVERRIDE_INTRINSIC_RATE = 2; otherwise both cleared. Unchanged when POPS already
// programs the override.
uint32_t apply_export_conflict_rule(const ChipInfo& chip, uint32_t db_shader_control, uint32_t coverage_samples,
                                    bool blend_on_written_target, bool pops_override);
// After a DRAW_OPAQUE draw on GFX11.5: three SQ_NON_EVENT events. Nothing on other levels.
[[nodiscard]] bool emit_draw_opaque_workaround(const ChipInfo& chip, amd_core::AmdCorePm4Writer& writer);

}  // namespace hardware::amd_navi3x::state
