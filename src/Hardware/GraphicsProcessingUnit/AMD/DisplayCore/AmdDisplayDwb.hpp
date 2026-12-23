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

// Display writeback (docs/Hardware/AMD/DisplayCore.md section 13.1, DisplayCore.Sequences.md sections 3 and 4.7, DisplayCore.Dml.md
// section 7): the DWB captures the output of an OTG (DCN 2.x) or of an MPC tree (DCN 3.0 and later) and MMHUBBUB/MCIF_WB writes it to
// up to four rotating buffers in memory.
//
// Two register shapes: DCN 2.0 and 2.1 have the converter (CNV_*) and the writeback scaler (WBSCL_*), which cannot scale except for
// the chroma subsampling of 4:2:0; DCN 3.0 and later have frame capture (FC_*), an HDR multiplier, a gamut remap, an output gamma
// (DWB_OGAM_*) and the denormalisation to the output format. Every chip has one DWB and one MCIF_WB (Tables section 1): instance 0.
// DCN 1.0 (the registers exist but the document starts writeback at DCN 2.0), DCN 2.0.1 and DCN 6.0 (no DWB) return NotSupported.
//
// The bandwidth-model helpers below give the writeback watermarks and latency-hiding values of Dml.md 7.1 to 7.3 from the caller's
// bounding-box numbers. No state is kept; the DWB must have one caller at a time (the stream's commit path).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColor.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColorCurve.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

enum class AmdDwbShape : uint8_t { None, Converter, FrameCapture };
// Which writeback shape the version has (None: no writeback the document describes).
[[nodiscard]] AmdDwbShape amd_dwb_shape(AmdDisplayVersion version);

// The captured window: the source (the OTG's or MPC tree's active size) and an optional crop inside it.
struct AmdDwbSource {
  uint32_t width = 0, height = 0;
  bool crop = false;
  uint32_t crop_x = 0, crop_y = 0, crop_width = 0, crop_height = 0;
  uint8_t capture_rate = 0;   // 0 every frame, 1 every second, 2 every third, 3 every fourth
};
// Stereo capture: the eye (1 left, 2 right) and its polarity; DCN 2.x also the stereo type (0 frame packing, 3 frame sequential).
struct AmdDwbStereo {
  bool enabled = false;
  uint8_t type = 0;
  uint8_t eye = 1;
  bool polarity = false;
};

// DCN 2.x (Sequences 3.2). WBSCL_MODE: 0 bypass 4:4:4, 1 RGB 4:4:4, 2 YUV 4:4:4, 3 YUV 4:2:0.
enum class AmdDwbScalerMode : uint8_t { Bypass444 = 0, Rgb444 = 1, Yuv444 = 2, Yuv420 = 3 };
struct AmdDwb2Config {
  AmdDwbSource source;
  AmdDwbStereo stereo;
  bool out_10bpc = false;              // CNV_OUT_BPC and WBSCL_OUT_BIT_DEPTH: 0 = 8, 1 = 10 bpc
  AmdDwbScalerMode mode = AmdDwbScalerMode::Bypass444;
  uint32_t dest_width = 0, dest_height = 0;   // must equal the (cropped) source: the DCN 2.0 DWB does not scale
  uint8_t h_taps = 4, v_taps = 4, h_taps_c = 4, v_taps_c = 4;   // 2..4 (the 16-phase tables of Tables section 2)
  bool chroma_cosited = false;         // vertical chroma position: false interstitial, true co-sited
  bool outside_black = false;          // WBSCL_OUTSIDE_PIX_STRATEGY 0 (black) instead of 1 (repeat the edge pixels)
};

// DCN 3.0 and later (Sequences 3.3, 4.7).
enum class AmdDwbOutFormat : uint8_t { Argb32 = 0, Rgba32 = 1, Argb64 = 2, Rgba64 = 3 };
enum class AmdDwbDenorm : uint8_t { Bpc10 = 0, Bpc8 = 1, Bypass = 2 };
inline constexpr uint32_t kAmdDwbHdrMultUnity = 0x1F000;   // 1.0 in S1.6.12 (exponent bias 31, the custom float rule of 11.2)
struct AmdDwb3Config {
  AmdDwbSource source;
  AmdDwbStereo stereo;                              // eye and polarity only
  uint32_t hdr_multiplier = kAmdDwbHdrMultUnity;    // DWB_HDR_MULT_COEF, S1.6.12
  const AmdDisplayColorMatrix* gamut_remap = nullptr;   // null: bypass
  const AmdDisplayPwlProgram* output_gamma = nullptr;   // null: bypass (the blend-gamma form of AmdDisplayColorCurve)
  AmdDwbOutFormat format = AmdDwbOutFormat::Argb32;
  AmdDwbDenorm denorm = AmdDwbDenorm::Bpc10;        // the 32-bit formats only
  uint16_t out_max = 0x3FF, out_min = 0;            // clamp, the 32-bit formats only
};

// MCIF_WB buffers (Sequences 3.4). Addresses are GPU addresses below 2^48, 256-byte aligned (an unaligned address is rounded: the
// low byte 1 down, any other up); pitches are bytes, multiples of 256.
struct AmdMcifWbBuffers {
  uint64_t luma[4] = {};      // packed data or planar luma
  uint64_t chroma[4] = {};    // planar chroma
  uint32_t luma_pitch = 0, chroma_pitch = 0;
  uint32_t dest_height = 0;
  uint8_t sw_lock_mask = 0;   // MCIF_WB_BUFMGR_SW_LOCK, one bit per buffer (normally 0)
  uint8_t warmup_pitch = 0x10;   // DCN 2.x MCIF_WB_PITCH_SIZE_WARMUP in 256-byte units (0x10 = 4 KiB)
};
// The written format, for the urgency capacity of Sequences 3.5 step 5.
enum class AmdMcifWbPacking : uint8_t { Packed444, Planar420, Planar420P010, Bits32, Bits64 };
// MCIF_WB arbitration (Sequences 3.5; DCN 4.0.1 Dml.md 7.4). Watermarks in ns from the bandwidth model (amd_dwb_watermarks).
struct AmdMcifWbArbitration {
  uint32_t pixel_clock_khz = 0;
  AmdMcifWbPacking packing = AmdMcifWbPacking::Bits32;
  uint32_t urgent_ns[4] = {};          // sets A..D (DCN 4.0.1: set A's value goes into all four)
  uint32_t dram_change_ns[4] = {};
  uint32_t dram_change_end_ns = 0;     // DCN 3.0+ (not 4.0.1): the model's writeback DRAM-change end position
  uint32_t reference_clock_khz = 0;    // with it: MCIF_WB_DRAM_SPEED_CHANGE_DURATION_VBI = end (us) x reference (MHz)
  uint32_t fclk_change_ns = 0;         // DCN 4.0.1: FCLK-type sets 2 and 3
  uint32_t temp_read_ns = 0;           // DCN 4.0.1: FCLK-type sets 0 and 1
  uint32_t max_scaled_time_ns = 0;     // DCN 4.0.1: from amd_dwb_max_scaled_time (Dml.md 7.3)
};
// The DCN 3.0 memory cache warm-up (Sequences 3.6).
struct AmdDwbWarmUp {
  bool efc_or_drc = false;     // a DWB is in an EFC transition or DRC: skip
  uint32_t vmid = 0;           // the buffers' VMID: 0 (physical) skips
  bool per_buffer = true;      // one region per buffer (luma address, luma pitch x height); false: the region below
  uint64_t region_start = 0, region_size = 0, region_increment = 0;   // increment 0: the VM page size
  uint32_t vm_page_size = 4096;
};

struct AmdWritebackSetup {
  uint32_t otg = 0;    // DCN 2.x: the source OTG
  uint32_t mpcc = 0;   // DCN 3.0+: the MPCC whose tree output is captured
  AmdMcifWbBuffers buffers;
  AmdMcifWbArbitration arbitration;
  AmdDwbWarmUp warm_up;
  const AmdDwb2Config* dcn2 = nullptr;   // the config for the version's shape
  const AmdDwb3Config* dcn3 = nullptr;
};

class AmdDisplayDwb {
 public:
  AmdDisplayDwb(AmdDisplayRegisterMap& map, driver::ITimeSource& time, AmdDisplayVersion version)
      : map_(map), time_(time), group_(amd_dcn_group(version)), shape_(amd_dwb_shape(version)),
        color_(map, time, version, false) {}

  // The whole sequences of Sequences 3.1. start: (DCN 2.x) OTG source, buffers, arbitration, MCIF_WB enable, DWB enable; (DCN 3.0+)
  // warm-up, MPC mux, buffers, arbitration, MCIF_WB enable, DWB enable. update: (DCN 3.0+) MPC mux, buffers, arbitration, DWB update.
  // stop: DWB disable, MCIF_WB disable, (DCN 3.0+) MPC mux disconnected.
  [[nodiscard]] AmdDisplayStatus start(const AmdWritebackSetup& setup);
  [[nodiscard]] AmdDisplayStatus update(const AmdWritebackSetup& setup);
  [[nodiscard]] AmdDisplayStatus stop();

  // The steps.
  [[nodiscard]] AmdDisplayStatus set_source_otg(uint32_t otg);              // DCN 2.x: OPTC_DWB0_SOURCE_SELECT
  [[nodiscard]] AmdDisplayStatus set_mpc_mux(uint32_t mpcc);                // DCN 3.0+: MPC_DWB0_MUX; 0xF disconnects
  [[nodiscard]] AmdDisplayStatus program_buffers(const AmdMcifWbBuffers& buffers);
  [[nodiscard]] AmdDisplayStatus program_arbitration(const AmdMcifWbArbitration& arbitration);
  [[nodiscard]] AmdDisplayStatus enable_mcif(bool enable);                  // MCIF_WB_BUFMGR_ENABLE
  [[nodiscard]] AmdDisplayStatus warm_up(const AmdDwbWarmUp& warm_up, const AmdMcifWbBuffers& buffers);
  [[nodiscard]] AmdDisplayStatus set_interrupts(bool done, bool slice, bool overrun);   // the SW buffer-manager interrupts

  [[nodiscard]] AmdDisplayStatus enable(const AmdDwb2Config& config);
  [[nodiscard]] AmdDisplayStatus enable(const AmdDwb3Config& config);
  [[nodiscard]] AmdDisplayStatus update_dwb(const AmdDwb2Config& config);
  [[nodiscard]] AmdDisplayStatus update_dwb(const AmdDwb3Config& config);
  [[nodiscard]] AmdDisplayStatus disable();
  [[nodiscard]] AmdDisplayStatus set_new_content(bool new_content);        // CNV_NEW_CONTENT / FC_NEW_CONTENT
  [[nodiscard]] AmdDisplayStatus enabled(bool* enabled);                    // DWB enable and frame capture both on

  // The DCN 3.0 output gamma alone (Sequences 4.7): load the bank not in use and select it; bypass.
  [[nodiscard]] AmdDisplayStatus program_output_gamma(const AmdDisplayPwlProgram& program);
  [[nodiscard]] AmdDisplayStatus bypass_output_gamma();

 private:
  [[nodiscard]] AmdDisplayStatus check_source(const AmdDwbSource& s, bool dcn3) const;
  [[nodiscard]] AmdDisplayStatus check(const AmdDwb2Config& c) const;
  [[nodiscard]] AmdDisplayStatus check(const AmdDwb3Config& c) const;
  [[nodiscard]] AmdDisplayStatus program_converter(const AmdDwb2Config& c);
  [[nodiscard]] AmdDisplayStatus program_scaler(const AmdDwb2Config& c);
  [[nodiscard]] AmdDisplayStatus program_frame_capture(const AmdDwb3Config& c);
  [[nodiscard]] AmdDisplayStatus program_colour(const AmdDwb3Config& c);
  [[nodiscard]] AmdDisplayStatus load_filter(uint32_t filter_type, uint32_t taps, uint32_t ratio);
  [[nodiscard]] AmdDisplayStatus write_ogam_fields(uint32_t dwords, AmdDisplayReg shape, const AmdFieldValue* fields, uint32_t count);
  [[nodiscard]] AmdDisplayStatus warm_region(uint64_t start, uint64_t size, uint64_t increment);

  AmdDisplayRegisterMap& map_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
  AmdDwbShape shape_;
  AmdDisplayColor color_;
};

// ---------------------------------------------------------------------------------------------------------------- bandwidth model

// MCIF_WB_TIME_PER_PIXEL: DCN 2.x 16 x 1000 / pixel clock (MHz) (4 fraction bits); DCN 3.0+ (10^6 << 6) / pixel clock (kHz) (6.6).
[[nodiscard]] AmdDisplayStatus amd_dwb_time_per_pixel(AmdDwbShape shape, uint32_t pixel_clock_khz, uint32_t* time_per_pixel);
// MULTI_LEVEL_QOS_CTRL.MAX_SCALED_TIME_TO_URGENT of Sequences 3.5 step 5: buffer capacity time - the urgent watermark (ns), 0 when
// negative. BadArgument for a packing the shape does not write.
[[nodiscard]] AmdDisplayStatus amd_dwb_max_scaled_time_to_urgent(AmdDwbShape shape, uint32_t time_per_pixel, AmdMcifWbPacking packing,
                                                                 uint32_t urgent_ns, uint32_t* out);

// Dml.md 7.1: the writeback watermarks of the DCN 2.0 to 4.x and 6.0 models.
enum class AmdDwbWatermarkModel : uint8_t {
  Dml1,        // DCN 2.0 to 3.1.x: no USR term
  Dml1Dcn32,   // DCN 3.2 DML1: USR on the DRAM and FCLK watermarks only
  Dml2,        // DML2 and DML2.1: USR on all three
};
struct AmdDwbWatermarkInputs {
  AmdDwbWatermarkModel model = AmdDwbWatermarkModel::Dml2;
  uint32_t active_writebacks = 1;        // N, counted the model's way (Dml.md 7.1)
  uint32_t writeback_latency_ns = 0;     // the bounding box's writeback base latency
  uint32_t dram_change_latency_ns = 0;   // DCN 3.0: the "final" DRAM clock-change latency
  uint32_t fclk_change_latency_ns = 0;
  uint32_t chunk_kb = 0;                 // WritebackChunkSize
  uint32_t socclk_khz = 0;
  bool usr_retraining = false;
  uint32_t usr_latency_ns = 0;
};
struct AmdDwbWatermarks {
  uint32_t urgent_ns, dram_change_ns, fclk_change_ns;
};
[[nodiscard]] AmdDisplayStatus amd_dwb_watermarks(const AmdDwbWatermarkInputs& in, AmdDwbWatermarks* out);
// Dml.md 7.2: the latency-hiding time of the writeback buffer, in ns.
struct AmdDwbHidingInputs {
  uint32_t interface_buffer_kb = 0;   // WritebackInterfaceBufferKB
  uint32_t dest_width = 0, dest_height = 0, source_height = 0;
  uint32_t h_total = 0, pixel_clock_khz = 0;
  bool bits64 = false;                // the 64-bit formats halve it
};
[[nodiscard]] AmdDisplayStatus amd_dwb_hiding_time(const AmdDwbHidingInputs& in, uint64_t* hiding_ns);
// Dml.md 7.3 (DML2.1): max(0, hiding time - urgent watermark) in ns.
[[nodiscard]] uint32_t amd_dwb_max_scaled_time(uint64_t hiding_ns, uint32_t urgent_ns);

}  // namespace hardware::amd_display
