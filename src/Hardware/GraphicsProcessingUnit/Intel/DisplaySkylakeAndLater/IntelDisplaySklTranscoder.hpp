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

// Pipes and transcoders (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.1):
//
//   registers         the transcoder offset rule of 5.1/5.2 (A 0x60000, B 0x61000, C 0x62000, D 0x63000, EDP 0x6F000, DSI0 0x6B000,
//                     DSI1 0x6B800, also for the transcoder registers at 0x70000+), CHICKEN_TRANS per version
//   encode_timings    12.1.1: the six timing registers (values minus one), interlace, the set context latency of 12+, the version 13+
//                     delayed vblank, TRANS_VSYNCSHIFT, TRANS_MULT, the frame start delay below 12, DP_MIN_HBLANK_CTL on 30+, the
//                     Nova Lake A-stepping vtotal; decode_timings() reads them back (firmware take-over)
//   pipe_misc         PIPE_MISC: bpc, dither, YUV output and 4:2:0, HDR precision, pixel rounding
//   compute_dp_m_n    12.1.2: data and link M/N with TU 64, reduced to 24 bits
//   plan_joiner       12.1.4 / 12.10.4: how many pipes a mode needs (1, 2 big/uncompressed joiner, 4 ultra joiner) and the
//                     ICL_PIPE_DSS_CTL1 bits of each pipe
//   IntelDisplaySklTranscoder   12.1.3 steps 3, 4 and 6 and the transcoder half of the disable: PIPESRC/PIPE_MISC, M/N, timings,
//                     TRANSCONF, the enable with the version workarounds and the wait for PIPEDSL to move, the disable with the
//                     wait for it to stop
//   IntelDisplaySklModeset      the enable and disable order of 12.1.3 for one pipe (or a joined set) over the steps the other
//                     layers own (pipe DMC, port, PLL, DSC, scalers, colour, watermarks), with roll-back of what was done when a step
//                     fails
//
// The waits sleep (PIPEDSL polls, 100 ms): thread context only. Not synchronised: a pipe belongs to its commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

// ------------------------------------------------------------------ transcoder register offsets
inline constexpr uint32_t kTranscoderBlockA = 0x60000;
// The block of a transcoder, 0 for one that has none.
[[nodiscard]] constexpr uint32_t transcoder_block(uint8_t transcoder) {
  constexpr uint32_t blocks[] = {0x60000, 0x61000, 0x62000, 0x63000, 0x6F000, 0x6B000, 0x6B800};
  return transcoder < 7 ? blocks[transcoder] : 0u;
}
// A transcoder register given by its transcoder A offset (0x6xxxx or 0x7xxxx: the per-transcoder pipe-side registers such as
// TRANSCONF follow the same rule). kNoRegister-like 0xFFFFFFFF for a transcoder that does not exist.
[[nodiscard]] constexpr uint32_t trans_reg(uint32_t offset_a, uint8_t transcoder) {
  return transcoder < 7 ? offset_a - kTranscoderBlockA + transcoder_block(transcoder) : 0xFFFFFFFFu;
}
// CHICKEN_TRANS: 0x420C0/C4/C8, EDP 0x420CC, D 0x420D8 below version 14; 0x604E0 per transcoder block from 14. The DSI transcoders'
// offsets below 14 are not in the document (0xFFFFFFFF: nothing is written; see the status file).
[[nodiscard]] uint32_t chicken_trans(const DisplayInfo& info, uint8_t transcoder);

// Register offsets (transcoder A / pipe A).
namespace treg {
inline constexpr uint32_t kHtotal = 0x60000, kHblank = 0x60004, kHsync = 0x60008, kVtotal = 0x6000C, kVblank = 0x60010, kVsync = 0x60014;
inline constexpr uint32_t kPipeSrc = 0x6001C, kVsyncShift = 0x60028, kMult = 0x6002C;
inline constexpr uint32_t kDataM1 = 0x60030, kDataN1 = 0x60034, kDataM2 = 0x60038, kDataN2 = 0x6003C, kLinkM1 = 0x60040, kLinkN1 = 0x60044,
                          kLinkM2 = 0x60048, kLinkN2 = 0x6004C;
inline constexpr uint32_t kSetContextLatency = 0x6007C, kMinHblank = 0x600AC, kDdiFuncCtl = 0x60400;
inline constexpr uint32_t kTransconf = 0x70008;
// Per pipe (+0x1000 per pipe).
inline constexpr uint32_t kPipeDsl = 0x70000, kPipeArbCtl = 0x70028, kPipeMisc = 0x70030;
inline constexpr uint32_t kPipeStride = 0x1000;
inline constexpr uint32_t kDssCtl1 = 0x78000, kDssCtl2 = 0x78004, kDssStride = 0x200;
}  // namespace treg

// TRANSCONF and CHICKEN_TRANS bits used here.
inline constexpr uint32_t kTransconfEnable = 1u << 31, kTransconfStateEnable = 1u << 30;
inline constexpr uint32_t kTransconfInterlaceMask = 3u << 21, kTransconfInterlaced = 3u << 21;   // [22:21] on Haswell and later
inline constexpr uint32_t kTransconfPixelCountScalingMask = 3u, kTransconfPixelCountX4 = 1u;
inline constexpr uint32_t kChickenFrameStartDelayMask = 3u << 27, kChickenFecStall = 1u << 23, kChickenFecBsJitter = 1u << 15,
                          kChickenDscInsertSfAtEol = 1u << 4;
inline constexpr uint32_t kTransDdiFuncEnable = 1u << 31;
inline constexpr uint32_t kPipeArbUseProgSlots = 1u << 13;
inline constexpr uint32_t kPipeDslLineMask = 0xFFFFFu;
inline constexpr uint32_t kTuSize64 = (64u - 1u) << 25;
inline constexpr uint32_t kMnMask = 0xFFFFFFu;

// ------------------------------------------------------------------ timings (12.1.1)
// A mode as the transcoder scans it (DRM's crtc_* values: for an interlaced mode the vertical values of one field), in pixels and
// lines, not minus one. Blank start/end default to the active size and the total when 0.
struct ModeTiming {
  uint32_t clock_khz = 0;   // the pixel clock
  uint32_t hdisplay = 0, hblank_start = 0, hblank_end = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vblank_start = 0, vblank_end = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool interlace = false;
  uint8_t pixel_multiplier = 1;   // 1..16
  constexpr bool operator==(const ModeTiming& o) const {
    return clock_khz == o.clock_khz && hdisplay == o.hdisplay && hblank_start == o.hblank_start && hblank_end == o.hblank_end &&
           hsync_start == o.hsync_start && hsync_end == o.hsync_end && htotal == o.htotal && vdisplay == o.vdisplay &&
           vblank_start == o.vblank_start && vblank_end == o.vblank_end && vsync_start == o.vsync_start && vsync_end == o.vsync_end &&
           vtotal == o.vtotal && interlace == o.interlace && pixel_multiplier == o.pixel_multiplier;
  }
};

// What 12.1.1 needs besides the mode.
struct TimingOptions {
  uint32_t set_context_latency = 0;   // SCL in lines (12+): 0 unless PSR needs more; raised to 1 on 30+ and with Wa_14015401596
  bool vrr_possible = false;          // versions 13-14: Wa_14015401596 raises SCL to 1
  uint32_t min_hblank_symbols = 0;    // version 30+: DP 128b/132b and DSC need (computed by the port); 0 when not needed
  uint32_t frame_start_delay = 1;     // below 12: 1..4
};

// The register values. `write_*` say which registers this version and transcoder take.
struct TimingRegisters {
  uint32_t htotal = 0, hblank = 0, hsync = 0, vtotal = 0, vblank = 0, vsync = 0;
  uint32_t vsyncshift = 0, mult = 0, set_context_latency = 0, min_hblank = 0;
  uint32_t frame_start_delay_field = 0;   // CHICKEN_TRANS [28:27] below version 12
  uint32_t transconf_interlace = 0;       // TRANSCONF [22:21]
  bool write_vsyncshift = false, write_mult = false, write_scl = false, write_min_hblank = false, write_frame_start_delay = false;
};

enum class [[nodiscard]] TimingStatus : uint8_t {
  Ok,
  BadMode,            // zero sizes, totals not above the active area, sync or blank outside the total, a value above 16 bits
  NoInterlace,        // version 35 has no interlace
  BadMultiplier,      // 0, above 16, or not 1 on transcoder EDP
  BadFrameStartDelay, // below 12: 1..4
  NoSuchTranscoder,
};
const char* timing_status_name(TimingStatus status);

// 12.1.1 for this version and transcoder.
[[nodiscard]] TimingStatus encode_timings(const DisplayInfo& info, uint8_t transcoder, const ModeTiming& mode, const TimingOptions& options,
                                          TimingRegisters* out);
// The set context latency 12.1.1 programs for these options on this version (0 below 12).
[[nodiscard]] uint32_t effective_set_context_latency(const DisplayInfo& info, const TimingOptions& options);
// The inverse (what firmware programmed): the mode back from the registers, without the pixel clock (the PLL gives it). On 12 the
// vblank start is reported less regs.set_context_latency (which read_timings() cannot know there: it reads 0, so a firmware mode's
// vblank start includes its SCL); on 13+ the vblank start is the active height.
[[nodiscard]] ModeTiming decode_timings(const DisplayInfo& info, const TimingRegisters& regs);

// PIPESRC: (width - 1) << 16 | (height - 1).
[[nodiscard]] constexpr uint32_t pipe_src(uint32_t width, uint32_t height) {
  return ((width - 1u) & 0xFFFFu) << 16 | ((height - 1u) & 0xFFFFu);
}

// ------------------------------------------------------------------ PIPE_MISC
enum class PipeColorFormat : uint8_t { Rgb, Ycbcr444, Ycbcr420 };
struct PipeMiscRequest {
  uint32_t pipe_bpp = 24;    // 18, 24, 30, 36
  bool dither = false;       // spatial dithering (to a lower bpc)
  PipeColorFormat format = PipeColorFormat::Rgb;
  bool hdr_planes_only = false;   // 11+: only HDR planes are in use
};
// False for a bpp the version does not take (36 below 13).
[[nodiscard]] bool pipe_misc(const DisplayInfo& info, const PipeMiscRequest& request, uint32_t* value);

// ------------------------------------------------------------------ DP M/N (12.1.2)
struct DpMn {
  uint32_t tu = 64;
  uint32_t data_m = 0, data_n = 0, link_m = 0, link_n = 0;
  // DATA_M1 with the TU field, the others as written.
  constexpr uint32_t data_m_reg() const { return kTuSize64 | (data_m & kMnMask); }
  constexpr bool operator==(const DpMn& o) const { return data_m == o.data_m && data_n == o.data_n && link_m == o.link_m && link_n == o.link_n; }
};
// The overhead factor in parts per million (1'000'000 = none): SSC adds 0.5 % (12.1.2); FEC on 8b/10b adds the DisplayPort standard's
// 2.4 % (FEC is part of the 128b/132b coding); `extra_ppm` multiplies in the MST and DSC symbol overheads the port computes.
[[nodiscard]] uint32_t dp_bw_overhead_ppm(bool ssc, bool fec, bool uhbr, uint32_t extra_ppm = 1'000'000);
// `pixel_khz` the pixel clock, `link_bpp_x16` the link bpp in 1/16 (the compressed bpp with DSC), `port_clock` the link rate in 10 kbps
// units (162000 RBR, 270000 HBR, 540000 HBR2, 810000 HBR3, 1000000 UHBR10, 1350000 UHBR13.5, 2000000 UHBR20), `uhbr` 128b/132b. False
// for a zero input or a data rate above what the link carries (M > N).
[[nodiscard]] bool compute_dp_m_n(uint32_t pixel_khz, uint32_t link_bpp_x16, uint32_t overhead_ppm, uint32_t port_clock, uint8_t lanes, bool uhbr,
                                  DpMn* out);
// The link symbol clock (kHz) of a port clock: port_clock for 8b/10b, port_clock * 10 / 32 for 128b/132b.
[[nodiscard]] constexpr uint32_t link_symbol_clock_khz(uint32_t port_clock, bool uhbr) {
  return uhbr ? uint32_t(uint64_t(port_clock) * 10u / 32u) : port_clock;
}

// ------------------------------------------------------------------ joiners (12.1.4, 12.10.4)
struct JoinerRequest {
  uint8_t pipe = 0;              // the first (primary) pipe
  uint32_t hdisplay = 0, clock_khz = 0;
  uint32_t max_cdclk_khz = 0;    // the platform maximum (12.8.1)
  bool dsc = false;              // the stream is compressed
  bool edp = false, vbt_allows_joiner = true, edp_mso = false;
  uint8_t port = 0;
};
struct JoinerPlan {
  uint8_t pipes = 0;          // 1, 2 or 4; 0: the mode cannot be driven
  bool uncompressed = false;  // version 13+ joiner without DSC
  bool ultra = false;         // 4 pipes
  uint32_t dss_ctl1[4] = {};  // ICL_PIPE_DSS_CTL1 joiner bits for pipe, pipe + 1, ...
};
// The per-pipe width limit (5120, 6144 on 30+) and dot clock limit (ppc x maximum CD clock, 937500 kHz on 30.02 and 1350000 kHz on
// other 30+ uncompressed).
[[nodiscard]] uint32_t max_pipe_width(const DisplayInfo& info);
[[nodiscard]] uint32_t max_pipe_dotclock_khz(const DisplayInfo& info, uint32_t max_cdclk_khz, bool dsc);
[[nodiscard]] JoinerPlan plan_joiner(const DisplayInfo& info, const JoinerRequest& request);

// ------------------------------------------------------------------ the transcoder
enum class [[nodiscard]] TranscoderStatus : uint8_t {
  Ok,
  NoSuchPipe,
  NoSuchTranscoder,
  BadTiming,           // encode_timings refused the mode (timing_status() says why)
  PipeNotRunning,      // PIPEDSL did not move within 100 ms of the enable
  PipeNotStopping,     // PIPEDSL still moved 100 ms after the enable bit was cleared
  DeviceNotAnswering,  // a read came back all-ones
};
const char* transcoder_status_name(TranscoderStatus status);

// What the enable of 12.1.3 step 6 needs to know.
struct TranscoderEnable {
  uint32_t ddi_func_ctl = 0;   // TRANS_DDI_FUNC_CTL from the port (F7): the enable bit is added here
  bool dsc = false;
  bool dp = false;
};

class IntelDisplaySklTranscoder {
 public:
  static constexpr uint64_t kPipeDslTimeoutUs = 100'000, kPipeDslPollUs = 100;

  IntelDisplaySklTranscoder(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info)
      : r_(registers), time_(time), info_(info) {}

  // Step 3: PIPESRC and PIPE_MISC.
  [[nodiscard]] TranscoderStatus write_pipe(uint8_t pipe, uint32_t src_width, uint32_t src_height, uint32_t pipe_misc_value);
  // Step 4: M/N (DP only; LINK_N1 last), timings, TRANS_MULT, frame start delay, TRANSCONF without the enable bit. `m_n` null for a
  // non-DP output; `m_n2` the second set (eDP DRRS) or null.
  [[nodiscard]] TranscoderStatus write_transcoder(uint8_t transcoder, const ModeTiming& mode, const TimingOptions& options, const DpMn* m_n,
                                                  const DpMn* m_n2);
  TimingStatus timing_status() const { return timing_status_; }
  // Step 6 (the port calls it from its enable): the CHICKEN_TRANS workarounds, the ADL-P arbitration slots, TRANS_DDI_FUNC_CTL,
  // TRANSCONF.ENABLE (with pixel count x4 for DSC on 13+), then waits for PIPEDSL to move.
  [[nodiscard]] TranscoderStatus enable(uint8_t pipe, uint8_t transcoder, const TranscoderEnable& enable);
  // The transcoder half of the disable: clears TRANSCONF.ENABLE, waits for PIPEDSL to stop (100 ms), clears TRANS_DDI_FUNC_CTL, and
  // on 12+ FECSTALL_DIS_DPTSTREAM_DPTTG. The registers are cleared even when the pipe did not stop (the status reports it).
  [[nodiscard]] TranscoderStatus disable(uint8_t pipe, uint8_t transcoder);
  // The DP M/N registers (both sets), e.g. for DRRS switching.
  void write_m_n(uint8_t transcoder, const DpMn& m_n, bool second_set);
  [[nodiscard]] DpMn read_m_n(uint8_t transcoder, bool second_set);
  // The timing registers as they are (firmware take-over, 7.2).
  [[nodiscard]] TranscoderStatus read_timings(uint8_t transcoder, TimingRegisters* out);
  [[nodiscard]] bool enabled(uint8_t transcoder);
  // The ICL_PIPE_DSS_CTL1 joiner bits of a plan (12.10.4, written after DSC, before PIPESRC), and their clearing after the transcoder
  // is off.
  [[nodiscard]] TranscoderStatus write_joiner(uint8_t pipe, const JoinerPlan& plan);
  void clear_joiner(uint8_t pipe, const JoinerPlan& plan);

 private:
  bool wait_dsl(uint8_t pipe, bool moving);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  TimingStatus timing_status_ = TimingStatus::Ok;
};

// ------------------------------------------------------------------ the mode-set order (12.1.3)
// The steps other layers own. Each enable step returns false on failure; its disable undoes it and cannot fail. The modeset calls
// them per pipe of the joined set where the document says so (scalers/colour/watermarks), once otherwise.
class IModesetSteps {
 public:
  virtual bool pipe_dmc_enable(uint8_t pipe) = 0;                // step 1 (8.4 step 9)
  virtual void pipe_dmc_disable(uint8_t pipe) = 0;
  virtual bool port_pre_pll() = 0;                               // step 2: Type-C PHY ownership (12.7)
  virtual void port_post_pll_disable() = 0;
  virtual bool pll_enable() = 0;                                 // 12.4
  virtual void pll_disable() = 0;
  virtual bool port_pre_enable() = 0;                            // DDI clock, PHY lanes, link training (12.5.1)
  virtual void port_post_disable() = 0;
  virtual bool dsc_enable() = 0;                                 // step 3: DSC (12.10) on every pipe of the set
  virtual void dsc_disable() = 0;
  virtual bool pipe_setup(uint8_t pipe) = 0;                     // step 5: scaler/panel fitter, colour, WM_LINETIME, PIPE_CHICKEN, watermarks
  virtual void pipe_teardown(uint8_t pipe) = 0;
  virtual bool port_enable() = 0;                                // step 6: the port, which calls IntelDisplaySklTranscoder::enable
  virtual void port_disable() = 0;                               // the port, which calls IntelDisplaySklTranscoder::disable
  virtual void planes_disable(uint8_t pipe) = 0;                 // first step of the disable

 protected:
  IModesetSteps() = default;
  ~IModesetSteps() = default;
};

enum class [[nodiscard]] ModesetStatus : uint8_t { Ok, PipeDmc, PrePll, Pll, PortPreEnable, Dsc, Joiner, Pipe, Transcoder, PipeSetup, PortEnable };
const char* modeset_status_name(ModesetStatus status);

struct ModesetConfig {
  uint8_t pipe = 0;
  uint8_t transcoder = 0;
  JoinerPlan joiner;               // pipes = 1 when not joined
  uint32_t src_width = 0, src_height = 0;   // the pipe source (of each joined pipe: hdisplay / pipes)
  uint32_t pipe_misc = 0;
  ModeTiming mode;
  TimingOptions options;
  bool dp = false;
  DpMn m_n, m_n2;
  bool has_m_n2 = false;
  // eDP MSO (12.5.2, 12.10.4): the panel takes `mso_links` segments (2 or 4; 0 = no splitter) side by side, each overlapping its
  // neighbour by `mso_overlap` pixels. The transcoder runs the timing of one segment (`segment`); `mode` stays the whole picture the
  // pipe, its planes, watermarks and CD clock see.
  uint8_t mso_links = 0, mso_overlap = 0;
  ModeTiming segment;
  const ModeTiming& transcoder_timing() const { return mso_links > 1 ? segment : mode; }
};

class IntelDisplaySklModeset {
 public:
  IntelDisplaySklModeset(IntelDisplaySklTranscoder& transcoder, IModesetSteps& steps) : t_(transcoder), steps_(steps) {}

  // Steps 1-6 of 12.1.3. On a failure everything done so far is undone in reverse order and the step that failed is returned.
  [[nodiscard]] ModesetStatus enable(const ModesetConfig& config);
  // The disable of 12.1.3: planes, port (transcoder off), pipe teardown, DSC and joiner, port post-disable, PLL, PHY, pipe DMC.
  void disable(const ModesetConfig& config);

 private:
  void undo(const ModesetConfig& config, uint32_t done);

  IntelDisplaySklTranscoder& t_;
  IModesetSteps& steps_;
};

}  // namespace hardware::intel_display_skl
