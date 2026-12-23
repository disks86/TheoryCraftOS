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

// The DSI host controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.5, 7.6, 12.4, 13.1, 13.2): PHY reset, the host software reset,
// the video and command-mode timing registers, the DSC compression control, the host enable sequence and the operating mode,
// command DMA transfers of DCS/generic packets with reads and their long-read chunking, the interrupt handler and the error
// recovery. Clocks, supplies and the PHY are switched by the display path around these calls (7.6 steps 2 to 5).
//
// Registers are named by their v2 offsets (the DsiRegisters companion); on 6G every register but HW_VERSION sits 4 bytes higher.
//
// Concurrency: handle_interrupt() may run in the interrupt routine; it uses only atomics and INTR_CTRL plus the error registers. Every
// other call belongs to the display path that owns the host and serializes them; they may sleep (ITimeSource::delay_us). The
// interrupt enable bits of INTR_CTRL are kept in an atomic so that both sides write the same enables back.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPacket.hpp"

namespace hardware::qcom_display {

enum class DsiHostError : uint8_t {
  None,
  BadArgument,     // a value outside its register field or the rules of 12.4 / 13.1
  Unsupported,     // a feature this host version does not have (widebus below 2.5.0, ...)
  Timeout,         // a completion (DMA done, video done) did not come in time
  DeviceGone,      // the host reads all ones
  NoBuffer,        // a transfer without a command DMA buffer, or one the host cannot address (above 4 GiB)
  TooLong,         // a packet longer than a video line while video runs, or a batch that does not fit the buffer
  AckError,        // a read was answered with an acknowledge-and-error report
  BadResponse,     // a read answer the host could not take apart
};

// 12.4 timing input. Horizontal values are halved for a bonded host (each host drives half the line).
struct DsiTimingInput {
  DsiMode mode;
  bool video = true;
  bool bonded = false;
  uint8_t virtual_channel = 0;
  uint32_t bpp = 24;                  // uncompressed bits per pixel (command-mode word count)
  bool dsc = false;
  uint32_t dsc_bpc = 8;
  uint32_t slice_chunk_size = 0;      // bytes of one compressed slice line
  uint32_t slices_per_line = 0;       // slices one host sends per line
  uint32_t slices_per_packet = 1;     // Linux sends one slice per packet
  bool widebus = false;
};

struct DsiTimingRegisters {
  bool video;
  uint32_t active_h, active_v, total, active_hsync, active_vsync_hpos, active_vsync_vpos;   // video
  uint32_t stream0_ctrl, stream0_total;                                                    // command
  uint32_t line_bytes;   // video: the longest command packet allowed while video runs (hdisplay * bpp / 8)
};
[[nodiscard]] DsiHostError compute_dsi_timing(const DsiTimingInput& input, DsiTimingRegisters* out);

// 12.4 DSC compression control values: video VIDEO_COMPRESSION_MODE_CTRL; command the stream 0 half of COMMAND_COMPRESSION_MODE_CTRL and
// of its CTRL2 (slice width in bytes).
struct DsiDscControl {
  uint32_t video_ctrl;
  uint32_t command_ctrl;   // bits [15:0]
  uint32_t command_ctrl2;  // bits [15:0]
};
[[nodiscard]] DsiHostError compute_dsi_dsc_control(const DsiTimingInput& input, DsiDscControl* out);

// 12.4 host enable.
struct DsiHostSettings {
  bool video = true;
  bool pulse_mode_hsa_he = false, hfp_power_stop = false, hbp_power_stop = false, hsa_power_stop = false;
  uint8_t traffic_mode = 0;      // 0 non-burst sync pulse, 1 non-burst sync event, 2 burst
  uint8_t dst_format = 3;        // video: dsi_vid_dst_format (RGB888 3); command: dsi_cmd_dst_format (RGB888 8)
  uint8_t virtual_channel = 0;
  uint8_t rgb_swap = 0;          // dsi_rgb_swap (0 RGB .. 5 GBR)
  bool r_sel = false, g_sel = false, b_sel = false;   // bit-reverse a component
  bool dsc = false;
  bool widebus = false;
  uint8_t clk_pre = 0, clk_post = 0;                  // from the PHY timings (6 bits each)
  bool clk_pre_inc_by_2 = false;
  bool eot_forbidden = false;
  uint8_t lanes = 4;
  uint8_t lane_swap = 0;         // dsi_lane_swap (the device tree's lane order)
  bool continuous_clock = false;
  bool phy_clear_hs_req_sel = false;   // the PHY supports clearing HS_REQ_SEL_PHY with a continuous clock
  bool cphy = false;
};

// Errors seen by the interrupt handler (13.2).
namespace dsi_error {
inline constexpr uint32_t kAck = 1u << 0, kTimeout = 1u << 1, kPllUnlocked = 1u << 2, kMdpFifoUnderflow = 1u << 3, kFifo = 1u << 4,
                          kInterleaveContention = 1u << 5, kPhy = 1u << 6;
}

class DsiHost {
 public:
  static constexpr uint32_t kErrorMask0 = 0x13ff3fe0;      // 12.4 step 7
  static constexpr uint32_t kDmaDoneTimeoutUs = 200'000;   // 13.1 step 4
  static constexpr uint32_t kVideoDoneTimeoutUs = 70'000;  // 13.1 step 2
  static constexpr uint32_t kResetHoldUs = 20'000;         // 7.6 step 6
  static constexpr uint32_t kPollUs = 100;                 // the wait loops' interval (the document gives none)

  // `delivered`: the interrupt routine calls handle_interrupt(); false, the waits call it themselves (polling).
  DsiHost(driver::IRegisterSpace& regs, driver::ITimeSource& time, const DsiVersion& version, bool delivered)
      : regs_(regs), time_(time), version_(version), features_(dsi_features(version)), delivered_(delivered) {}

  const DsiVersion& version() const { return version_; }
  const DsiFeatures& features() const { return features_; }

  // 7.6 step 4: PHY_RESET = 1, 1 ms, 0, 100 us.
  void phy_reset();
  // 7.6 step 6: the host software reset with the clocks forced on; a host that was enabled gets its CTRL back.
  void software_reset();
  // 12.4 timing (and, with DSC, the compression control).
  [[nodiscard]] DsiHostError set_timing(const DsiTimingInput& input);
  // 12.4 host enable, steps 1 to 10.
  [[nodiscard]] DsiHostError enable_host(const DsiHostSettings& settings);
  // 12.4 step 11: VID_MODE_EN, or CMD_MODE_EN with the CMD_MDP_DONE interrupt; `on` false clears them again.
  void set_operating_mode(bool on);
  // Power-off: CTRL = 0 and every interrupt masked.
  void power_off();

  // The command DMA buffer: 4-byte aligned memory the host reads, at `device_address` in the host's view (6G: the display IOVA; v2:
  // the physical address). Null `buffer` removes it.
  void set_dma_buffer(driver::DmaBuffer* buffer, uint64_t device_address) { dma_ = buffer, dma_address_ = device_address; }
  // 13.1 transfer of one batch: command mode on for the transfer, HS unless `low_power`, video-mode line check and VIDEO_DONE wait,
  // DMA_BASE / DMA_LEN / TRIG_DMA, CMD_DMA_DONE within 200 ms; CTRL as it was afterwards.
  [[nodiscard]] DsiHostError transfer(ArrayView<const DsiPacket> packets, bool low_power);
  // 13.1 steps 5 and 6: a DCS or generic read of `rx.size()` bytes (1 .. 0xffff). `*received` is what the panel had.
  [[nodiscard]] DsiHostError read(uint8_t channel, uint8_t type, ConstByteView parameters, bool low_power, ByteView rx, uint32_t* received);
  // The acknowledge-and-error report of the last read (0 if none).
  uint16_t last_error_report() const { return last_error_report_; }

  // 13.2: acknowledge INTR_CTRL, count the done events, read and clear the error registers. Returns the status bits seen (0: not
  // this host's, or it reads all ones).
  uint32_t handle_interrupt();
  // Errors seen since the last call (dsi_error bits), cleared by the call.
  uint32_t take_errors() { return __atomic_exchange_n(&errors_, 0u, __ATOMIC_ACQ_REL); }
  // After an MDP FIFO underflow: the host software reset (thread context). True when one was done.
  bool recover();

  uint32_t dma_done_count() const { return __atomic_load_n(&dma_done_, __ATOMIC_ACQUIRE); }
  uint32_t mdp_done_count() const { return __atomic_load_n(&mdp_done_, __ATOMIC_ACQUIRE); }
  uint32_t video_done_count() const { return __atomic_load_n(&video_done_, __ATOMIC_ACQUIRE); }

 private:
  uint32_t r(uint32_t v2_offset) const { return v2_offset + version_.register_shift; }
  void set_irq_enables(uint32_t set, uint32_t clear);
  [[nodiscard]] DsiHostError wait_for(const uint32_t* counter, uint32_t seen, uint32_t timeout_us);
  [[nodiscard]] DsiHostError send(ArrayView<const DsiPacket> packets, bool low_power);
  [[nodiscard]] DsiHostError read_pass(uint8_t channel, uint8_t type, ConstByteView parameters, bool low_power, uint32_t max_return,
                                       uint8_t (&window)[16], uint32_t* count);

  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  DsiVersion version_;
  DsiFeatures features_;
  bool delivered_;
  driver::DmaBuffer* dma_ = nullptr;
  uint64_t dma_address_ = 0;
  bool video_ = true;
  bool mode_on_ = false;
  uint32_t video_line_bytes_ = 0;
  uint16_t last_error_report_ = 0;
  // Written by the interrupt routine.
  uint32_t irq_enables_ = 0;
  uint32_t errors_ = 0;
  uint32_t reset_needed_ = 0;
  uint32_t dma_done_ = 0, mdp_done_ = 0, video_done_ = 0, bta_done_ = 0;
  uint32_t gone_ = 0;
};

}  // namespace hardware::qcom_display
