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

// The MIPI DSI controllers of Tegra20-210 (`nvidia,tegra{20,30,114,124,132,210}-dsi`; docs/Hardware/Nvidia/Tegra.md 4.2, 12.6, 12.9, 15.1, 15.6, 16):
// the pixel formats with the corrected RGB666 table, the clocks (PLL_D, the DC's shift divider), the D-PHY timing, the packet sequences of the sync-pulse,
// sync-event and command modes, the pads and their MIPI calibration, the enable and disable sequences (with the boot-loader-enabled quirk), ganged mode
// (two controllers driving the left and right halves of one panel) and host transfers with the DCS and generic read responses.
//
//   NvTegraDsi dsi;
//   if (!dsi.initialize(config)) ...
//   const NvTegraDsiClock clock = dsi_clock(pixel_hz, device.format, dsi.total_lanes(device)).value();
//   dc.enable(mode, clock.dc, NvTegraDcOutput::Dsi);
//   int error = dsi.enable(dc, mode, device, &panel);     // 12.9 enable steps 1-7, then the panel's enable
//   ...
//   dsi.disable();                                        // 12.9 disable, before dc.disable()
//
// The panel (INvTegraDsiPanel) sends its commands through the NvTegraDsiLink it is handed; outside enable() and disable() a client uses transfer().
//
// Thread safety: every call takes the controller's mutex; a ganged master takes its slave's after its own (lock order master, slave). A controller that is
// the slave of another refuses every call but the read-only ones. The controller has no interrupt (14.2): transfers poll.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraMipi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

// FIFO depths in 32-bit words (12.9).
inline constexpr uint32_t kDsiVideoFifoWords = 1920;
inline constexpr uint32_t kDsiHostFifoWords = 64;
inline constexpr uint32_t kDsiPacketSequenceWords = 12;

// The pixel formats (Linux's MIPI_DSI_FMT_*): RGB666 is the loosely packed 24-bit stream, RGB666Packed the 18-bit one (12.9).
enum class NvTegraDsiFormat : uint8_t { Rgb888, Rgb666, Rgb666Packed, Rgb565 };
// One row of the corrected table of 12.9: the code, the ratio and the data type go together.
struct NvTegraDsiFormatInfo {
  uint8_t code;        // DSI_CONTROL FORMAT
  uint8_t mul, div;    // bytes per pixel = mul / div
  uint8_t data_type;   // the pixel stream packet's data type
  uint8_t bpp;         // bits per pixel on the link
};
const NvTegraDsiFormatInfo& dsi_format_info(NvTegraDsiFormat format);

// The clocks of 12.9 for a pixel clock: the per-lane byte clock, PLL_D (the per-lane bit rate, rounded up to whole MHz), the bit period and what the head is
// asked for (parent PLL_D at plld, DC clock plld / 2, shift divider 8 x mul / (div x lanes) - 2). `lanes` counts the lanes of both controllers when ganged.
struct NvTegraDsiClock {
  uint64_t byte_hz = 0;
  uint64_t plld_hz = 0;
  uint32_t period_ns = 0;
  NvTegraDcClock dc;
};
// Empty for a pixel clock of 0, lanes outside 1..8, a bit period that rounds to 0 ns (PLL_D above 2 GHz) or a divider that does not fit.
[[nodiscard]] Optional<NvTegraDsiClock> dsi_clock(uint64_t pixel_hz, NvTegraDsiFormat format, uint32_t lanes);

// The D-PHY timing of 12.9 in nanoseconds for a bit period of `period_ns`.
struct NvTegraDphyTiming {
  uint32_t clkpost, clkpre, clkprepare, clksettle, clktrail, clkzero;
  uint32_t hsexit, hsprepare, hszero, hssettle, hsskip, hstrail;
  uint32_t init, lpx, taget, tago, tasure, wakeup;
};
NvTegraDphyTiming dphy_timing(uint32_t period_ns);
// The D-PHY specification limits the document lists (clkpost >= 60 + 52p, 40 + 4p <= hsprepare <= 85 + 6p, hsprepare + hszero >= 145 + 10p,
// hssettle >= 85 + 6p).
[[nodiscard]] bool dphy_timing_valid(const NvTegraDphyTiming& timing, uint32_t period_ns);
// DSI_PHY_TIMING_0..2 and DSI_BTA_TIMING with field(v, hwinc) = (round(v / byte period) - hwinc) & 0xff, byte period = 8 x the bit period.
struct NvTegraDsiPhyWords {
  uint32_t timing0 = 0, timing1 = 0, timing2 = 0, bta = 0;
};
NvTegraDsiPhyWords dsi_phy_words(const NvTegraDphyTiming& timing, uint32_t period_ns);

// The three packet sequences of 12.9; the pixel packets carry the format's own data type.
enum class NvTegraDsiMode : uint8_t { SyncPulse, SyncEvent, Command };
struct NvTegraDsiPacketSequence {
  uint32_t words[kDsiPacketSequenceWords] = {};
};
NvTegraDsiPacketSequence dsi_packet_sequence(NvTegraDsiMode mode, NvTegraDsiFormat format);

// DSI_PKT_LEN_0_1 .. DSI_PKT_LEN_6_7 (12.9 configuration steps 4 and 5). Empty when the mode's horizontal parts are too short for the packet overhead
// (hbp below 14, hfp below 8 bytes, or hsw below 10 with sync pulses) or a length does not fit its 16 bits.
struct NvTegraDsiLengths {
  uint32_t len01 = 0, len23 = 0, len45 = 0, len67 = 0;
};
[[nodiscard]] Optional<NvTegraDsiLengths> dsi_lengths(const NvTegraMode& mode, NvTegraDsiFormat format, NvTegraDsiMode dsi_mode, bool ganged);
// DSI_SOL_DELAY (12.9 step 6); `lanes` counts both controllers when ganged.
uint32_t dsi_sol_delay(const NvTegraMode& mode, NvTegraDsiFormat format, uint32_t lanes, bool ganged);
// The refresh rate of a mode in Hz, rounded (at least 1).
uint32_t dsi_vrefresh(const NvTegraMode& mode);
// DSI_TIMEOUT_0 and DSI_TIMEOUT_1 (12.9 timeouts) for a byte clock and refresh rate: HTX one frame of high-speed transmission in units of 512 byte
// clocks, PR 2 ms in the same units; both capped at their 16 bits.
struct NvTegraDsiTimeouts {
  uint32_t timeout0 = 0, timeout1 = 0;
};
NvTegraDsiTimeouts dsi_timeouts(uint64_t byte_hz, uint32_t vrefresh);

// MIPI DSI data types used by the host transfers.
namespace dsi_type {
inline constexpr uint8_t kGenericShortWrite0 = 0x03, kGenericShortWrite1 = 0x13, kGenericShortWrite2 = 0x23;
inline constexpr uint8_t kGenericRead0 = 0x04, kGenericRead1 = 0x14, kGenericRead2 = 0x24;
inline constexpr uint8_t kDcsShortWrite0 = 0x05, kDcsShortWrite1 = 0x15, kDcsRead = 0x06;
inline constexpr uint8_t kSetMaximumReturnPacketSize = 0x37;
inline constexpr uint8_t kGenericLongWrite = 0x29, kDcsLongWrite = 0x39;
// Responses (12.9 step 8).
inline constexpr uint8_t kRxAcknowledgeAndErrorReport = 0x02, kRxGenericShort1 = 0x11, kRxGenericShort2 = 0x12, kRxGenericLong = 0x1a,
                         kRxDcsLong = 0x1c, kRxDcsShort1 = 0x21, kRxDcsShort2 = 0x22;
}  // namespace dsi_type
// Whether a data type is a long packet (a 16-bit length in the header, then the payload) in the MIPI DSI specification.
bool dsi_is_long_packet(uint8_t type);

// What the panel asks of the link (Linux's mipi_dsi_device).
struct NvTegraDsiDevice {
  uint32_t lanes = 4;               // per controller, 1..4
  NvTegraDsiFormat format = NvTegraDsiFormat::Rgb888;
  NvTegraDsiMode mode = NvTegraDsiMode::SyncPulse;
  bool clock_non_continuous = false;   // DSI_CONTROL HS_CLK_CTRL
  bool low_power_commands = false;     // host transfers in low-power mode unless a message asks for high speed
};

// One host transfer (12.9 host transfers).
struct NvTegraDsiMessage {
  uint8_t channel = 0;          // virtual channel 0..3
  uint8_t type = 0;             // MIPI DSI data type
  ConstByteView tx;             // short packets: at most 2 bytes, carried in the header; long packets: the payload
  ByteView rx;                  // non-empty: a read, the response's data is copied here (capped at its size)
  bool low_power = false;       // send in low-power mode (no DSI_HOST_CONTROL HS)
  bool request_ack = false;     // ask the peripheral for an acknowledgement (bus turnaround)
};
// What came back.
struct NvTegraDsiReply {
  uint32_t received = 0;        // bytes copied to rx
  uint32_t trigger = 0;         // the first RD_DATA word: 0x84 acknowledge, 0x87 escape mode entry (0 when no response was asked for)
  uint16_t error_report = 0;    // the 16 DSI error flags of an ACK_AND_ERROR_REPORT response
  bool error_reported = false;
};

class NvTegraDsi;

// The panel's commands go through this while enable() and disable() hold the controller.
class NvTegraDsiLink {
 public:
  // -EINVAL: a malformed message; -ENOSPC: larger than the video FIFO; -ETIMEDOUT: the trigger or the response did not come in 250 ms; -EPROTO: a
  // response of a type that is not a read response. >= 0: bytes received (a read) or payload bytes sent (a write).
  [[nodiscard]] int transfer(const NvTegraDsiMessage& message, NvTegraDsiReply* reply = nullptr);
  // DCS write of `command` with `parameters` (short write 0x05/0x15, long write 0x39 above one parameter) and DCS read (0x06).
  [[nodiscard]] int dcs_write(uint8_t command, ConstByteView parameters);
  [[nodiscard]] int dcs_read(uint8_t command, ByteView data);
  // Generic write (0x03/0x13/0x23 up to two bytes, 0x29 above) and generic read (0x04/0x14/0x24 with up to two parameter bytes).
  [[nodiscard]] int generic_write(ConstByteView data);
  [[nodiscard]] int generic_read(ConstByteView parameters, ByteView data);
  NvTegraDsi& controller() { return dsi_; }

 private:
  friend class NvTegraDsi;
  explicit NvTegraDsiLink(NvTegraDsi& dsi, uint8_t channel) : dsi_(dsi), channel_(channel) {}
  NvTegraDsi& dsi_;
  uint8_t channel_;
};

// The panel's side of the enable and disable sequences (Linux's drm_panel): prepare sends its initialisation commands before the video stream starts (12.9
// enable step 4), enable after it (display on), disable before it stops, unprepare after the soft reset. A failure of prepare or enable stops the enable.
class INvTegraDsiPanel {
 public:
  virtual ~INvTegraDsiPanel() = default;
  [[nodiscard]] virtual int prepare(NvTegraDsiLink& link) = 0;
  [[nodiscard]] virtual int enable(NvTegraDsiLink& link) = 0;
  virtual void disable(NvTegraDsiLink& link) = 0;
  virtual void unprepare(NvTegraDsiLink& link) = 0;
};

// The per-SoC facts of 1.1, 12.9 and 7.6.
struct NvTegraDsiChip {
  NvTegraSoc soc;
  uint8_t controllers;         // DSI controllers on the SoC (ganged mode needs two)
  bool legacy_pads;            // Tegra20/30: PAD_CONTROL_0 only, with the old fields
  bool mipi_calibration;       // Tegra114-210: the pads are calibrated by the MIPI block
};
// Null for a SoC without these controllers (Tegra186 and later); Tegra132 is Tegra124.
const NvTegraDsiChip* dsi_chip(NvTegraSoc soc);

class NvTegraDsi {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;   // null: the power is the firmware's
    driver::ITimeSource* time = nullptr;
    NvTegraMipi* mipi = nullptr;                     // Tegra114-210: the calibration block ("nvidia,mipi-calibrate"); required there
    uint32_t mipi_pads = 0;                          // this controller's pads (kMipiDsiA...)
    NvTegraDsi* slave = nullptr;                     // "nvidia,ganged-mode": the second controller, initialized first
  };

  NvTegraDsi() = default;
  NvTegraDsi(const NvTegraDsi&) = delete;
  NvTegraDsi& operator=(const NvTegraDsi&) = delete;

  // False (nothing touched) when the configuration lacks what the controller needs, the SoC has no DSI, or the slave cannot be one.
  [[nodiscard]] bool initialize(const Config& config);

  // 12.9 enable on an enabled legacy head driving NvTegraDcOutput::Dsi. -EINVAL: nvdisplay or disabled head, a head other than 0/1, a device or mode the
  // link cannot carry; -EBUSY: already enabled, asleep, or the slave of another controller; -EIO/-ETIMEDOUT: power or calibration failed; a panel's error
  // is passed up. Every failure undoes what was done.
  [[nodiscard]] int enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraDsiDevice& device, INvTegraDsiPanel* panel);
  // 12.9 disable (the head stays enabled; disable it afterwards). -ETIMEDOUT when the controller did not become idle in 100 ms (the rest still runs).
  [[nodiscard]] int disable();
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }

  // A host transfer outside enable()/disable(). -ENODEV: the controller is not powered (not enabled); see NvTegraDsiLink::transfer.
  [[nodiscard]] int transfer(const NvTegraDsiMessage& message, NvTegraDsiReply* reply = nullptr);

  // System sleep: an enabled controller is disabled and powered down; resume() enables it again with the same head, mode, device and panel.
  void suspend();
  [[nodiscard]] int resume();

  // The lanes of the link: the device's, doubled when ganged.
  uint32_t total_lanes(const NvTegraDsiDevice& device) const { return device.lanes * (config_.slave ? 2 : 1); }
  bool ganged() const { return config_.slave != nullptr; }
  bool is_slave() const { return master_ != nullptr; }
  const NvTegraDsiChip& chip() const { return *chip_; }
  const NvTegraDsiClock& clock() const { return clock_; }
  uint64_t unknown_triggers() const { return unknown_triggers_; }
  const char* status() const { return status_.c_str(); }

 private:
  friend class NvTegraDsiLink;
  // (mutexes held)
  [[nodiscard]] int power_up();
  void power_down();
  [[nodiscard]] int resource_error(const char* what, StringView name, driver::ResourceStatus status);
  void program_pads();
  void disable_controller();
  void soft_reset();
  void program_timing();
  void configure(uint32_t pipe, uint32_t start, uint32_t size);
  [[nodiscard]] int transfer_locked(uint8_t channel, uint8_t type, ConstByteView first, ConstByteView rest, ByteView rx, bool low_power, bool request_ack,
                                    NvTegraDsiReply* reply);
  [[nodiscard]] int read_response(ByteView rx, NvTegraDsiReply* reply);
  [[nodiscard]] int enable_locked(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraDsiDevice& device, INvTegraDsiPanel* panel);
  [[nodiscard]] int disable_locked(bool panel_enabled);
  void undo_enable(bool mipi_held);
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);
  void fail(const char* step);

  Config config_;
  const NvTegraDsiChip* chip_ = nullptr;
  NvTegraDsi* master_ = nullptr;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  bool powered_ = false;
  bool supply_on_ = false;
  bool enabled_ = false;
  bool sleeping_ = false;
  bool resume_enabled_ = false;
  bool video_running_ = false;   // VIDEO_ENABLE is set: a host transfer restores DSI_CONTROL and DSI_HOST_CONTROL after it
  NvTegraDc* dc_ = nullptr;
  INvTegraDsiPanel* panel_ = nullptr;
  NvTegraMode mode_;
  NvTegraDsiDevice device_;
  NvTegraDsiClock clock_;
  uint64_t unknown_triggers_ = 0;
  FixedString<96> status_;
};

}  // namespace hardware::nv_tegra
