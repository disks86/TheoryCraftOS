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

// Firmware-assisted memory clock switching, FAMS2 (docs/Hardware/AMD/DisplayCore.Dml.md section 9, DisplayCore.Sequences.md 6.3): the
// per-stream timing values, the allow window of each method (VActive, VBlank, SubVP, DRR; DCN 6.0's VActive with reserved vblank and
// the ALTERNATE timing), the schedulability test, the DCN 6.0 alt_chan_fw_delay (Dml.md 10), the field mapping into the DMUB stream
// configuration, and the DMUB encodings: the FAMS2_CONFIG ring commands of FAMS version 2 (DCN 4.x), the dmub_fams2_config_v2 indirect
// buffer and its FAMS2_IB_CONFIG command of FAMS version 3 (DCN 6.0), and the ALTERNATE swizzle codes. Pure functions; times in ps.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDml.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// 9.1 (DCN 4.0.1, 4.2, 4.2.1; the DCN 6 core starts from the same table).
struct AmdFams2Ip {
  uint32_t max_allow_delay_us = 100'000, scheduling_delay_us = 550, vertical_interrupt_ack_delay_us = 40, allow_programming_delay_us = 18;
  uint32_t min_allow_width_us = 20, subvp_df_throttle_delay_us = 100, subvp_programming_delay_us = 200, subvp_prefetch_to_mall_delay_us = 18;
  uint32_t drr_programming_delay_us = 35, lock_timeout_us = 5000, recovery_timeout_us = 5000, flip_programming_delay_us = 300;
  uint32_t max_vactive_det_fill_delay_us = 400;
};
inline constexpr AmdFams2Ip kAmdFams2Dcn4Ip = {};
inline constexpr uint32_t kAmdFams2MaxStreams = 6;
inline constexpr uint32_t kAmdFams2DefaultMinRefreshUhz = 48'000'000;   // 48 Hz when the stream gives no minimum

enum class AmdFams2Generation : uint8_t { Dcn4, Dcn6 };
// fams2_stream_type.
enum class AmdFams2Method : uint8_t { None = 0, VBlank = 1, VActive = 2, Drr = 3, SubVp = 4, Alternate = 5 };

struct AmdFams2Timing {
  uint32_t h_total = 0, v_total = 0, pixel_clock_khz = 0, v_active = 0, v_front_porch = 0, v_blank_end = 0;
  bool drr = false;
  uint64_t min_refresh_uhz = 0;   // 0: 48 Hz
  uint32_t vblank_nom = 0;        // DCN 6.0: the stream's nominal vblank in lines (amd_dml_dcn6_vblank_nom)
};
// 9.2 (DCN 6.0: 9.5) values shared by every method of a stream.
struct AmdFams2StreamBase {
  AmdDmlPs line_time = 0, frame_time = 0, contention_delay = 0;
  uint32_t nominal_vtotal = 0, vblank_start = 0, max_vtotal = 0;
  uint32_t scheduling_lines = 0, ack_lines = 0, contention_lines = 0, allow_to_target_lines = 0, min_allow_width_lines = 0;
  uint32_t blackout_lines = 0, max_allow_delay_lines = 0, drr_programming_lines = 0;
};
// `blackout`: the DRAM clock-change blackout (DCN 6.0: the one of the p-state type). False for a zero timing, no stream, more than
// kAmdFams2MaxStreams, or v_active above the (nominal) v_total.
[[nodiscard]] bool amd_fams2_stream_base(const AmdFams2Ip& ip, AmdFams2Generation generation, const AmdFams2Timing& timing, uint32_t streams,
                                         AmdDmlPs blackout, AmdFams2StreamBase* out);

// The allow window of one method in OTG lines and its sub-state values.
struct AmdFams2Window {
  AmdFams2Method method = AmdFams2Method::None;
  uint32_t start = 0, end = 0;
  AmdDmlPs allow_time = 0, disallow_time = 0, period = 0;
  uint32_t det_fill_delay_lines = 0, programming_delay_lines = 0, prefetch_to_mall_lines = 0, df_throttle_lines = 0;
  uint32_t phantom_vtotal = 0, phantom_vactive = 0, stretched_vtotal = 0, reserved_lines = 0, fw_delays = 0;
};
// 9.2 VActive (DCN 4.x).
[[nodiscard]] AmdFams2Window amd_fams2_vactive(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, const AmdFams2Timing& timing, uint32_t streams);
// 9.2 VBlank.
[[nodiscard]] AmdFams2Window amd_fams2_vblank(const AmdFams2StreamBase& base);
// 9.2 SubVP: `phantom_vstartup` and `min_phantom_vactive` from the core.
[[nodiscard]] AmdFams2Window amd_fams2_subvp(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, const AmdFams2Timing& timing,
                                             uint32_t phantom_vstartup, uint32_t min_phantom_vactive);
// 9.2 DRR.
[[nodiscard]] AmdFams2Window amd_fams2_drr(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, uint32_t streams);
// 9.5 DCN 6.0 VActive: `hiding` is the stream's smallest active hiding, `watermark` the margin watermark of the p-state type.
struct AmdFams2Dcn6VActive {
  AmdDmlPs hiding = 0, watermark = 0, blackout = 0;
  uint32_t min_reserved_lines = 0;          // the planes' minimum reserved lines
  uint32_t required_fill_delay_lines = 0;   // the core's own, 0 when not set
};
[[nodiscard]] AmdFams2Window amd_fams2_dcn6_vactive(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, const AmdFams2Timing& timing,
                                                    uint32_t streams, const AmdFams2Dcn6VActive& in);
// 9.5 ALTERNATE (UCLK only): programming and PMFW throttle delays, window 0 .. nominal v_total, fw_delays.
[[nodiscard]] AmdFams2Window amd_fams2_alternate(const AmdFams2Ip& ip, const AmdFams2StreamBase& base);

// 9.3: one timing group (synchronised streams of identical timing).
struct AmdFams2Group {
  AmdDmlPs allow_time = 0, disallow_time = 0, period = 0;
  bool window_valid = false;   // the intersection of the members' windows is not empty
  bool drr = false;            // running DRR
  bool hardware_only = false;  // every member uses VActive or VBlank
};
// The intersection (latest start, earliest end) of the members' windows. False for no member.
[[nodiscard]] bool amd_fams2_group(ArrayView<const AmdFams2Window> members, AmdDmlPs line_time, AmdFams2Group* out);
// 9.3 steps 1 to 4. False also for more than kAmdFams2MaxStreams groups.
[[nodiscard]] bool amd_fams2_schedulable(ArrayView<const AmdFams2Group> groups, AmdDmlPs max_allow_delay);

// Dml.md 10: scheduling + SubVP programming + SubVP DF throttle + (ack + DRR programming > allow programming ? DRR programming : allow
// programming) x (OTGs - 1) (quirk 8: the sum is compared, the DRR delay alone added).
[[nodiscard]] uint32_t amd_fams2_alt_chan_fw_delay_us(const AmdFams2Ip& ip, uint32_t otgs);
// 9.4 config.min_ttu_vblank_usable: false when any plane's MinTTUVBlank is at or below the DRAM clock-change watermark.
[[nodiscard]] bool amd_fams2_min_ttu_vblank_usable(ArrayView<const AmdDmlPs> min_ttu_vblank, AmdDmlPs dram_watermark);

// 9.5 ALTERNATE: the copy description DMUB hands to LSDMA (dmub_fams2_cmd_alternate_stream_static_state). The per-plane prefetch and
// swath values come from the bandwidth model's mode programming; DC's pipe viewports and copy places from its pipe assignment.
inline constexpr uint32_t kAmdFams2AltPlanes = 3, kAmdFams2AltPipes = 4;
inline constexpr uint32_t kAmdFams2AltStateBytes = 472;
inline constexpr uint32_t kAmdFams2MaxCursorSize = 128;
// The DML tiling of a plane (mapped to an SW_* code by amd_fams2_swizzle_code).
enum class AmdFams2DmlTiling : uint8_t { Linear, Sw256B2D, Sw4KB2D, Sw64KB2D, Sw256KB2D, Gfx11Sw256KBDX, Gfx11Sw256KBRX, Gfx11Sw64KBDT,
                                         Gfx11Sw64KBRX, Gfx11Sw64KBDX, Gfx11Sw64KBD };
enum class AmdFams2Rotation : uint8_t { R0, R90, R180, R270 };
struct AmdFams2AltPlane {
  uint32_t recout_height = 0;
  uint32_t viewport_x = 0, viewport_y = 0, viewport_width = 0, viewport_height = 0;
  uint32_t viewport_x_c = 0, viewport_y_c = 0, viewport_width_c = 0, viewport_height_c = 0;
  AmdFams2Rotation rotation = AmdFams2Rotation::R0;
  bool mirror = false;
  uint32_t pitch = 0, pitch_c = 0, surface_height = 0, surface_height_c = 0;
  uint32_t bytes_per_pixel = 4, bytes_per_pixel_c = 0;   // powers of two (0: no chroma)
  AmdFams2DmlTiling tiling = AmdFams2DmlTiling::Linear;
  uint32_t swath_height = 0, swath_height_c = 0;
  uint32_t block_256b_width = 0, block_256b_height = 0, block_256b_width_c = 0, block_256b_height_c = 0;
  uint32_t macro_tile_width = 0, macro_tile_width_c = 0;
  uint32_t dst_y_prefetch_milli = 0, total_swaths = 0, total_swaths_c = 0, prefetch_swaths = 0, prefetch_swaths_c = 0;
  uint32_t pre_hdl_delta_milli = 0, pre_hdl_delta_c_milli = 0, rec_hdl_delta_milli = 0, rec_hdl_delta_c_milli = 0;
  uint32_t dst_y_per_vm_vblank_milli = 0, dst_y_per_row_vblank_milli = 0, dst_y_after_scaler = 0;
  uint32_t vinit_prefill = 0, vinit_prefill_c = 0, v_ratio_milli = kAmdDmlUnity, v_ratio_c_milli = kAmdDmlUnity;
  bool prefetch_relative_vblank = true, dcc = false, multi_planar = false, yuv420 = false, tmz = false;
  uint32_t vupdate_offset = 0, vupdate_width = 0, vready_offset = 0;   // pixels (global sync)
};
struct AmdFams2Rect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
struct AmdFams2AltPipe {
  AmdFams2Rect viewport, viewport_c;
  uint32_t copy_offset[2] = {}, copy_offset_c[2] = {};             // per SVP region
  uint32_t copy_address_47_16[2] = {}, copy_address_47_16_c[2] = {};   // amd_fams2_svp_copy_addresses
  uint32_t copy_max_size[2] = {}, copy_max_size_c[2] = {};
};
struct AmdFams2Alternate {
  uint32_t total_bytes_to_copy = 0;   // both SVP regions
  uint32_t svp0_dst_lines = 0, svp1_dst_lines = 0, min_lead_dst_lines = 0, svp_request_limit = 0, vstartup_start = 0;
  uint32_t h_total = 0;
  ArrayView<const AmdFams2AltPlane> planes;   // at most three
  ArrayView<const AmdFams2AltPipe> pipes;     // at most four
};
// VREADY offset lines = max over planes of ceil((VUPDATE offset + VUPDATE width + VREADY offset + 1) / h_total) + 1. 0 for no h_total.
[[nodiscard]] uint32_t amd_fams2_vready_offset_lines(const AmdFams2Alternate& alternate);
// The ALTERNATE allow-to-target delay: max(SVP request limit, the largest prefetch in whole lines).
[[nodiscard]] uint32_t amd_fams2_alternate_allow_to_target(const AmdFams2Alternate& alternate);
// The 472-byte sub-state. BadArgument for more planes or pipes than it holds, a bytes-per-pixel that is not a power of two up to 128, or a
// value that does not fit its field.
[[nodiscard]] AmdDisplayStatus amd_fams2_write_alternate(ByteView out, uint32_t fw_delays, const AmdFams2Alternate& alternate);

// What DC fills from its pipe assignment (9.4).
struct AmdFams2Pipes {
  uint8_t otg_inst = 0, pipe_mask = 0, num_planes = 0;
  uint8_t plane_pipe_masks[6] = {};
  uint8_t phantom_otg_inst = 0, phantom_pipe_mask = 0;   // SubVP
  bool imm_restore_drr = false;
  const AmdFams2Alternate* alternate = nullptr;           // ALTERNATE (DCN 6.0): the copy description, which must outlive the configuration
};
// The DMUB stream configuration (dmub_fams2_cmd_stream_static_base_state and its sub-state).
struct AmdFams2StreamConfig {
  AmdFams2Method type = AmdFams2Method::None;
  uint32_t vline_time_ns = 0;
  uint16_t htotal = 0, vtotal = 0, vblank_start = 0, vblank_end = 0, max_vtotal = 0;
  uint16_t allow_start = 0, allow_end = 0, drr_keepout = 0;
  uint16_t scheduling_lines = 0, contention_lines = 0, ack_lines = 0, allow_to_target_lines = 0;
  bool is_drr = false, clamp_vtotal_min = false, min_ttu_vblank_usable = false, imm_restore_drr = false;
  uint8_t otg_inst = 0, pipe_mask = 0, num_planes = 0;
  uint8_t plane_pipe_masks[6] = {};
  // VActive / VBlank (legacy)
  uint16_t det_fill_delay_lines = 0, programming_delay_lines = 0;
  uint32_t disallow_time_us = 0;   // DCN 6.0
  // DRR
  uint16_t nom_stretched_vtotal = 0;
  bool only_stretch_if_required = false;
  // SubVP
  uint16_t vratio_numerator = 0, vratio_denominator = 0, phantom_vtotal = 0, phantom_vactive = 0, prefetch_to_mall_lines = 0;
  bool multi_planar = false, yuv420 = false;
  uint8_t phantom_otg_inst = 0, phantom_pipe_mask = 0;
  // ALTERNATE
  uint16_t fw_delays = 0;
  const AmdFams2Alternate* alternate = nullptr;
};
struct AmdFams2PlaneFlags {
  uint32_t v_ratio_milli = kAmdDmlUnity;
  bool multi_planar = false, yuv420 = false;
};
// 9.4: the fields from the base values and the method's window (ALTERNATE: the allow-to-target delay of amd_fams2_alternate_allow_to_target
// and fw_delays). BadArgument for a value that does not fit its 16-bit field, a window without a method, or ALTERNATE without
// pipes.alternate.
[[nodiscard]] AmdDisplayStatus amd_fams2_stream_config(AmdFams2Generation generation, const AmdFams2StreamBase& base, const AmdFams2Window& window,
                                                       const AmdFams2Timing& timing, uint32_t streams, const AmdFams2PlaneFlags& plane,
                                                       const AmdFams2Pipes& pipes, bool min_ttu_vblank_usable, AmdFams2StreamConfig* out);

// 9.4 global configuration (dmub_cmd_fams2_global_config).
struct AmdFams2GlobalChoices {
  bool fams2_required = false;
  bool legacy_pstate_for_dmub = false;   // DCN 6.0: also turns on the global values
  bool debug = false, offload_flip = false, visual_confirm = false, ppt_check = false, alternate_channel_workaround = false;
  uint32_t num_streams = 0;                // the non-blanked, non-phantom streams sent
  uint32_t max_allow_to_target_delta_us = 0;   // DCN 6.0: the largest ceil(SVP request limit lines x line time)
};
struct AmdFams2GlobalConfig {
  uint32_t max_allow_delay_us = 0, lock_wait_time_us = 0, num_streams = 0, features = 0, recovery_timeout_us = 0;
  uint32_t hwfq_flip_programming_delay_us = 0, max_allow_to_target_delta_us = 0;
};
// The feature word of dmub_fams2_global_feature_config.
inline constexpr uint32_t kFams2FeatureEnable = 1u << 0, kFams2FeaturePptCheck = 1u << 1, kFams2FeatureStallRecovery = 1u << 2;
inline constexpr uint32_t kFams2FeatureDebug = 1u << 3, kFams2FeatureOffloadFlip = 1u << 4, kFams2FeatureVisualConfirm = 1u << 5;
inline constexpr uint32_t kFams2AllowDelayCheckShift = 6, kFams2AllowDelayCheckFromStart = 1;
inline constexpr uint32_t kFams2FeatureAlternateChannelWorkaround = 1u << 9;
[[nodiscard]] AmdFams2GlobalConfig amd_fams2_global_config(const AmdFams2Ip& ip, AmdFams2Generation generation, const AmdFams2GlobalChoices& choices);
// DCN 6.0 max_allow_to_target_delta_us term: ceil(lines x line time) in us.
[[nodiscard]] uint32_t amd_fams2_allow_to_target_delta_us(uint32_t svp_request_limit_lines, AmdDmlPs line_time);

// DMUB encodings (DisplayCore.DmubInterface.md). FAMS version 2: one global command, then a base and a sub-state command per stream,
// multi_cmd_pending on all but the last (the caller says which is last). False for a short slot or (sub-state) a type the ring form has
// no sub-state for (ALTERNATE, None).
inline constexpr uint8_t kDmubCmdFwAssistedMclkSwitch = 76;
inline constexpr uint8_t kDmubFams2Config = 4, kDmubFams2IbConfig = 7;
inline constexpr uint32_t kDmubFams2ConfigBytes = 3148;   // dmub_fams2_config_v2
[[nodiscard]] bool dmub_build_fams2_global(ByteView command64, const AmdFams2GlobalConfig& global, bool multi_cmd_pending);
[[nodiscard]] bool dmub_build_fams2_stream_base(ByteView command64, const AmdFams2StreamConfig& stream, bool multi_cmd_pending);
[[nodiscard]] bool dmub_build_fams2_stream_sub_state(ByteView command64, const AmdFams2StreamConfig& stream, bool multi_cmd_pending);
// FAMS version 3: dmub_fams2_config_v2 into `ib` (at least kDmubFams2ConfigBytes, zero-filled first), ALTERNATE streams with their copy
// description. BadArgument for a short buffer, more than six streams, a stream without a method, or an ALTERNATE description
// amd_fams2_write_alternate refuses.
[[nodiscard]] AmdDisplayStatus dmub_write_fams2_config_v2(ByteView ib, const AmdFams2GlobalConfig& global, ArrayView<const AmdFams2StreamConfig> streams);
// FAMS2_IB_CONFIG with the indirect buffer's GPU address and size. False for a short slot or a size above 0xFFFF.
[[nodiscard]] bool dmub_build_fams2_ib_config(ByteView command64, uint64_t gpu_address, uint32_t size);
// Sequences 6.3, at run time: FAMS2_DRR_UPDATE (dmub_rb_cmd_fams2_drr_update: dmub_optc_state_v2 {v_total min, max, mid, mid frame
// number, manual trigger, OTG}). False for a short slot, an OTG above 5, or min > max.
inline constexpr uint8_t kDmubFams2DrrUpdate = 5;
struct AmdFams2DrrUpdate {
  uint32_t v_total_min = 0, v_total_max = 0, v_total_mid = 0, v_total_mid_frame_num = 0;
  bool program_manual_trigger = false;
  uint8_t otg = 0;
};
[[nodiscard]] bool dmub_build_fams2_drr_update(ByteView command64, const AmdFams2DrrUpdate& update);
// Sequences 6.3, at run time: the flip pass-through FAMS2_FLIP (dmub_rb_cmd_fams2_flip: dmub_fams2_flip_info {is_immediate, OTG, pipe
// mask, dmub_flip_addr_info with the luma/chroma surface and metadata addresses split into the low 32 and high 16 bits}). False for a
// short slot, an OTG above 5, an empty pipe mask or one with pipes above 5, or an address that does not fit 48 bits.
inline constexpr uint8_t kDmubFams2Flip = 6;
struct AmdFams2Flip {
  bool immediate = false;
  uint8_t otg = 0, pipe_mask = 0;
  uint64_t surface = 0, surface_c = 0, meta = 0, meta_c = 0;   // GPU addresses
};
[[nodiscard]] bool dmub_build_fams2_flip(ByteView command64, const AmdFams2Flip& flip);

// 9.5: the DML tiling of a plane and the SW_* code the ALTERNATE sub-state carries (quirk 7: linear maps to 256B_R_2D, GFX11 64KB_R_X to
// 64KB_D_X).
[[nodiscard]] uint8_t amd_fams2_swizzle_code(AmdFams2DmlTiling tiling);
// 9.5: the copy destinations of one SVP region: each copy starts where the previous one ended rounded up to 256 KB; the result is the
// address bits [47:16]. False for an address that does not fit 48 bits or more sizes than `addresses` holds.
[[nodiscard]] bool amd_fams2_svp_copy_addresses(uint64_t region_base, ArrayView<const uint32_t> copy_sizes, ArrayView<uint32_t> addresses_47_16);

}  // namespace hardware::amd_display
