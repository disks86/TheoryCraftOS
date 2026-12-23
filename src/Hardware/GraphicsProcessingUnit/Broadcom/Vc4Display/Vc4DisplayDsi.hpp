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

// The MIPI DSI hosts DSI0 and DSI1 of BCM2835/6/7 and BCM2711 (docs/Hardware/Broadcom/Vc4Display.md sections 12.11, 15, 16 and
// Vc4Display.Downstream.md sections 1 and 6): the PLLD integer-divider mode fixup, the phy / escape / pixel clocks, the pre-enable sequence (FIFO
// reset, analogue front end, D-PHY timing words, PHYC, timeouts, ULPS exit), video on and off, ULPS entry and exit, command transfers (short and
// long packets through the command and pixel FIFOs, reads; DSI0 short reads only), error recovery and the interrupt routine.
//
// BCM2835/6/7 DSI1 drops ARM writes (section 16): the registration hands this class a Dsi1DmaWriteSpace, which performs every write as a 4-byte DMA copy
// from a DMA word through the lent IDmaWordCopy (the system DMA engine, outside this document) and reads directly.
//
// Waits: a transfer waits for its done interrupt; the interrupt routine (interrupt()) only reads and clears INT_STAT and records what it saw, and the wait
// loop calls it itself when no interrupt line is attached (DriverArchitecture "every unit must be able to poll"). The recorded events are one word
// changed with atomic read-modify-writes, so the routine may run on another core during a wait.
//
// Not synchronized otherwise: the display device serializes calls (it must not hold an interrupt-masking lock around transfer(), which sleeps).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// --- panel description and pure arithmetic

enum class DsiFormat : uint8_t { Rgb888, Rgb666, Rgb666Packed, Rgb565 };

struct DsiPanel {
  uint8_t lanes = 4;                   // 1..4
  DsiFormat format = DsiFormat::Rgb888;
  bool video_mode = true;              // false: command-mode panel
  bool non_continuous_clock = false;   // the panel allows the clock lane to stop between transfers
};

// The bits per pixel per lane: 24, 24, 18, 16 divided by the lane count (integer).
uint32_t dsi_divider(const DsiPanel& panel);
// DISP0_CTRL.PFORMAT for a format.
uint32_t dsi_pformat(DsiFormat format);

inline constexpr uint64_t kDsiEscapeClockHz = 100'000'000;
inline constexpr uint32_t kDsiMaxPllDivider = 255;
// 12.11 clocking step 1: the pixel clock an integer divider of the PLL parent reaches, with htotal stretched and hsync moved so the refresh rate stays.
// Empty when no divider up to 255 fits or the mode has no clock.
[[nodiscard]] Optional<DisplayMode> dsi_mode_fixup(const DisplayMode& mode, uint32_t dsi_divider, uint64_t pll_parent_hz);
// Step 2: the phy clock (rounded up by 1 kHz of pixel clock, as the divider only rounds down).
uint64_t dsi_phy_clock(const DisplayMode& mode, uint32_t dsi_divider);

// 12.11 pre-enable steps 5 and 6: the D-PHY timing words for a high-speed clock.
struct DsiTimings {
  uint32_t hs_clt0, hs_clt1, hs_clt2, hs_dlt3, hs_dlt4, hs_dlt5, hs_dlt6, hs_dlt7;
  uint32_t lpx;   // escape-clock units
};
// Empty when hs_clock is 0 or a value does not fit its field.
[[nodiscard]] Optional<DsiTimings> dsi_timings(uint64_t hs_clock_hz);
// PHYC for a port and a panel (step 7).
uint32_t dsi_phyc(DsiPort port, const DsiPanel& panel, uint32_t lpx);

// --- MIPI DSI packets (MIPI DSI data types: the long ones and the read requests)

bool dsi_type_is_long(uint8_t data_type);
bool dsi_type_is_read(uint8_t data_type);

struct DsiMessage {
  uint8_t data_type = 0;
  ConstByteView tx;          // short: up to 2 parameter bytes; long: the payload
  ByteView rx;               // a read's answer goes here
  bool low_power = false;    // send in low-power mode
};

// --- DSI1 writes through DMA (BCM2835/6/7)

// The system DMA engine's memcpy: copies 4 bytes from `source_bus` to the device address `destination_bus` and returns once they are written.
class IDmaWordCopy {
 public:
  [[nodiscard]] virtual bool copy_word(uint64_t source_bus, uint64_t destination_bus) = 0;

 protected:
  IDmaWordCopy() = default;
  ~IDmaWordCopy() = default;
};

// A register space for BCM2835/6/7 DSI1 (section 16): reads go to `mmio`, every 32-bit write is a DMA copy of a word in `word` (a 4-byte DMA buffer) to
// `register_bus_base` + offset. A write the engine refuses is counted and lost (the block would have dropped it too). Other widths are refused.
class Dsi1DmaWriteSpace final : public driver::IRegisterSpace {
 public:
  Dsi1DmaWriteSpace(driver::IRegisterSpace& mmio, IDmaWordCopy& dma, ByteView word, uint64_t word_bus, uint64_t register_bus_base)
      : mmio_(mmio), dma_(dma), word_(word), word_bus_(word_bus), register_bus_base_(register_bus_base) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return mmio_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return mmio_.length(); }
  uint32_t failed_writes() const { return failed_; }

 private:
  driver::IRegisterSpace& mmio_;
  IDmaWordCopy& dma_;
  ByteView word_;
  uint64_t word_bus_;
  uint64_t register_bus_base_;
  uint32_t failed_ = 0;
};

// --- the host

struct DsiPortMap;   // the registers and bits that differ between DSI0 and DSI1 (Vc4DisplayDsi.cpp)

enum class DsiStatus : uint8_t {
  Ok,
  NotPresent,     // the ID register does not read "dsi"
  BadPanel,       // 0 or more than 4 lanes (DSI0: more than 2)
  BadMode,        // no PLL divider for the mode, or a timing word does not fit
  ClockFailed,
  NotEnabled,     // a transfer while the host is off
  BadMessage,     // a short packet with more than 2 bytes, a payload too long for the FIFOs, or a read without a buffer
  Timeout,        // no done interrupt within the timeout
  HstxTimeout,    // the HSTX timeout interrupt ended the transfer
  RxOverflow,     // the answer is longer than the buffer
  RxNotSupported, // a long read on DSI0 (no receive FIFO is documented)
  UlpsTimeout,    // the lanes did not report ULPS or STOP within 200 ms
};
const char* dsi_status_name(DsiStatus status);

struct DsiConfig {
  DsiPort port = DsiPort::Dsi1;
  // The rate of the PLL the `phy` clock divides (BCM2835/6/7: PLLD, 2 GHz) for the 12.11 fixup; 0 skips the fixup (the clock driver rounds).
  uint64_t pll_parent_hz = 0;
  // Vc4Display.Downstream.md section 1: FIFO resets with EN, CLR_PBCF at vblank on DSI0, AFE power-down at disable, 500 ms transfers with the
  // lane recovery and one retry.
  bool downstream_rules = false;
};

inline constexpr uint64_t kDsiTransferTimeoutUs = 1'000'000;
inline constexpr uint64_t kDsiDownstreamTimeoutUs = 500'000;
inline constexpr uint64_t kDsiUlpsTimeoutUs = 200'000;
inline constexpr uint64_t kDsiAfeWaitUs = 1'000;
inline constexpr uint64_t kDsiRecoveryPulseUs = 30'000;
inline constexpr uint32_t kDsiPixelFifoWords = 256;

class Dsi final : public ICrtcEncoder {
 public:
  Dsi(driver::IRegisterSpace& regs, driver::IResourceControl& resources, const driver::PlatformDevice& device, driver::ITimeSource& time,
      const DsiConfig& config, const DsiPanel& panel);
  ~Dsi();
  Dsi(const Dsi&) = delete;
  Dsi& operator=(const Dsi&) = delete;

  // The ID check (bind).
  [[nodiscard]] DsiStatus probe();
  // The mode as the host will run it (the fixup) or empty with the reason in last_status().
  [[nodiscard]] Optional<DisplayMode> fixup(const DisplayMode& mode);
  // Whether an interrupt line is attached: without one the transfer's wait loop runs the routine itself.
  void set_interrupt_attached(bool attached) { irq_attached_ = attached; }

  // --- ICrtcEncoder. pre_configure runs the 12.11 pre-enable for the fixed-up mode (pass the fixed-up mode to the pixel valve as well); post_enable
  // sets DISP0_CTRL.ENABLE; post_disable clears it; power_down stops the clocks (with the downstream AFE power-down first).
  Encoder kind() const override { return config_.port == DsiPort::Dsi0 ? Encoder::Dsi0 : Encoder::Dsi1; }
  [[nodiscard]] bool pre_configure(const DisplayMode& mode) override;
  [[nodiscard]] bool pre_enable(const DisplayMode&) override { return true; }
  [[nodiscard]] bool post_enable(const DisplayMode& mode) override;
  void post_disable() override;
  void power_down() override;
  // Section 8 hands over HDMI outputs only.
  [[nodiscard]] bool take_over() override { return true; }

  // ULPS entry (true) or exit (false) for the lanes in use (12.11).
  [[nodiscard]] DsiStatus ulps(bool enter);
  // A command transfer; `received` gets the number of bytes written to msg.rx.
  [[nodiscard]] DsiStatus transfer(const DsiMessage& message, uint32_t* received = nullptr);
  // The interrupt routine: reads INT_STAT, clears it, records done / error bits. Returns whether any bit was set.
  bool interrupt();
  // The pixel valve's vblank (Downstream 1: DSI0 clears the pixel-buffer FIFO).
  void vblank();

  DsiStatus last_status() const { return status_; }
  bool enabled() const { return clocks_on_; }
  bool video_on() const { return video_on_; }
  uint32_t error_interrupts() const { return errors_; }
  uint64_t phy_clock_hz() const { return phy_hz_; }

 private:
  const DsiPortMap& map() const;
  bool dsi0() const { return config_.port == DsiPort::Dsi0; }
  [[nodiscard]] DsiStatus start_clocks(uint64_t phy_hz);
  void stop_clocks();
  void reset_fifos(uint32_t extra);
  [[nodiscard]] DsiStatus transfer_once(const DsiMessage& message, uint32_t* received, uint64_t timeout_us);
  void abort_transfer();
  uint32_t take_events();
  bool fail(DsiStatus status) {
    status_ = status;
    return false;
  }

  driver::IRegisterSpace& regs_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  DsiConfig config_;
  DsiPanel panel_;
  DsiStatus status_ = DsiStatus::Ok;
  bool irq_attached_ = false;
  bool clocks_on_ = false;
  bool video_on_ = false;
  uint64_t phy_hz_ = 0;
  uint32_t events_ = 0;    // INT_STAT bits seen by the routine, taken by the waiter (atomic)
  uint32_t errors_ = 0;    // error interrupts seen
};

}  // namespace hardware::vc4_display
