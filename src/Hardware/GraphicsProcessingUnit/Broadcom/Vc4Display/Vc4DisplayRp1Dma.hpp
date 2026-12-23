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

// The scanout DMA engine of the RP1 display outputs of BCM2712 boards (docs/Hardware/Broadcom/Vc4Display.Rp1.md section 2): the engine behind the DPI
// block and in front of each DSI port. It reads one framebuffer by DMA and emits it with DPI timing; no planes, no scaling. Also the framebuffer
// input formats every RP1 engine shares (the VEC with its own field positions), and the VIDEO_OUT configuration block the DPI and the VEC share
// (section 3).
//
// Addresses given to the engine are the addresses RP1 uses on its side of PCIe (the registration turns a physical address into one through the PCIe
// host's inbound window; this class never translates).
//
// Interrupts: interrupt() is the fast routine (reads IRQ_FLAGS, writes the same value back, records the events in one atomic word). stop() waits for the
// AFIFO_EMPTY event, and calls interrupt() itself when the caller says no line is attached. flip() and interrupt() both may write the address registers
// (interrupt() does not here, but the VEC's does): the display device serializes them with its interrupt-masking lock; stop() sleeps and runs without it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Registers.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// --- framebuffer input formats (section 2 "Input formats")

enum class Rp1Format : uint8_t { Xrgb8888, Argb8888, Xbgr8888, Abgr8888, Rgb888, Bgr888, Rgb565 };
inline constexpr uint32_t kRp1FormatCount = 7;
const char* rp1_format_name(Rp1Format format);

// One component of a memory word: the position of its most significant bit, its 10-bit left-justified mask and the width the engine scales up from
// (0: no scaling).
struct Rp1Component {
  uint8_t msb;
  uint16_t mask;
  uint8_t size;
};
struct Rp1InputFormat {
  uint8_t bytes_per_pixel;
  Rp1Component r, g, b;
};
const Rp1InputFormat& rp1_input_format(Rp1Format format);

// The four colour words of an engine: SHIFT (input and output MSB positions), IMASK, OMASK and RGBSZ (component widths and bytes per pixel - 1).
struct Rp1ColourWords {
  uint32_t shift = 0, imask = 0, omask = 0, rgbsz = 0;
};
// The input half of the words for a format (output fields zero). `swap_red_blue` permutes the input components (the DPI's BGR bus formats).
Rp1ColourWords rp1_input_words(Rp1Format format, bool swap_red_blue);

// --- timing (section 2: VISIBLE_AREA, SYNC_WIDTH, BACK_PORCH, FRONT_PORCH, and the porch and sync enables of CONTROL)

struct Rp1DmaTiming {
  uint32_t visible_area = 0, sync_width = 0, back_porch = 0, front_porch = 0;
  uint32_t enables = 0;   // CONTROL HBP_EN .. VSYNC_EN for every interval that is not empty
};
// Rows are lines, columns pixels; each register holds an interval minus one. The back porch includes the sync width (total - sync start - 1). An empty
// interval writes 0xfff (0 - 1 in the field, as the Raspberry Pi driver does) and leaves its enable clear. Empty when the mode is not ordered or an interval does not fit the 12-bit fields.
[[nodiscard]] Optional<Rp1DmaTiming> rp1_dma_timing(const DisplayMode& mode);

// --- the engine

// What one set-up writes (section 2 step 1).
struct Rp1DmaSetup {
  Rp1ColourWords colour;
  Rp1DmaTiming timing;
  bool hsync_active_low = false, vsync_active_low = false, de_active_low = false;
  bool all_enables = false;    // the DSI front end: every porch and sync enable set, no polarity bits
  uint32_t match_line = 0;     // IRQ_EN MATCH_LINE
  bool match = false;          // IRQ_EN MATCH
};

// IRQ_FLAGS / IRQ_EN bits.
inline constexpr uint32_t kRp1DmaReady = 1u << 0, kRp1DmaUnderflow = 1u << 1, kRp1DmaFrameStart = 1u << 2, kRp1DmaAfifoEmpty = 1u << 3,
                          kRp1DmaTe = 1u << 4, kRp1DmaError = 1u << 5, kRp1DmaMatch = 1u << 6;
// STATUS: the engine is busy while any of these bits is set (section 2).
inline constexpr uint32_t kRp1DmaBusyMask = 0xf8f;
// Step 1: DQOS 0, ULEV 0xb, UQOS 2, LLEV 8, LQOS 7; HIGH_WATER 448 words.
inline constexpr uint32_t kRp1DmaHighWater = 448;
inline constexpr uint64_t kRp1StopTimeoutUs = 100'000;

class Rp1ScanoutDma {
 public:
  Rp1ScanoutDma(driver::IRegisterSpace& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // Step 1. Returns false when STATUS showed the engine busy: CONTROL was then written without ARM (as the Raspberry Pi drivers do), and the first
  // address write will not start it.
  [[nodiscard]] bool setup(const Rp1DmaSetup& setup);
  // Step 2: DMA_STRIDE, DMA_ADDR_H, DMA_ADDR_L. The first write after set-up starts scanout; later ones take effect at the next frame start
  // (DMA_READY reports it).
  void flip(uint64_t address, uint32_t stride);
  // Only the address (a field flip keeps the stride).
  void set_address(uint64_t address);
  // Step 3: the fast routine. Returns the flags it acknowledged (0: not this engine's interrupt).
  uint32_t interrupt();
  // Step 4: ARM and AUTO_REPEAT off, up to 100 ms for AFIFO_EMPTY, then IRQ_EN = 0. Returns whether the engine drained in time. `poll`: call the routine
  // from the wait loop (no interrupt line attached).
  bool stop(bool poll);

  // Events the routine recorded since the last take (atomic: the routine may run on another core).
  uint32_t take_events(uint32_t mask);
  uint32_t panics() { return regs_.read32(rp1reg::kDmaPanics); }
  bool busy() { return (regs_.read32(rp1reg::kDmaStatus) & kRp1DmaBusyMask) != 0; }
  driver::IRegisterSpace& registers() { return regs_; }

 private:
  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  uint32_t events_ = 0;   // __atomic
};

// --- what the three RP1 outputs share

// The framebuffer one RP1 engine scans out: `address` is RP1's address of the first pixel shown.
struct Rp1Framebuffer {
  Rp1Format format = Rp1Format::Xrgb8888;
  uint64_t address = 0;
  uint32_t pitch = 0;            // bytes per line
  uint32_t width = 0, height = 0;
};
// The framebuffer covers the mode's active area: width >= hdisplay, height >= vdisplay, pitch >= width * bytes per pixel, a non-zero address, and a
// pitch below 2^31 (the interlaced engines read with twice the pitch).
[[nodiscard]] bool rp1_framebuffer_fits(const Rp1Framebuffer& framebuffer, const DisplayMode& mode);

enum class Rp1Status : uint8_t {
  Ok,
  NotPresent,       // the VIDEO_OUT block id is not "VOCF"
  BadMode,          // the mode does not fit the output (clock, timings, TV system, PLL)
  Interlaced,       // an interlaced DPI mode: needs RP1 PIO programs to regenerate VSYNC (not described)
  BadFramebuffer,   // rp1_framebuffer_fits() is false, or a flip changes the format or the size
  ClockFailed,      // a PLL did not lock or a clock channel refused its rate
  Busy,             // the engine stayed busy after a stop (it would not start from the first address)
  NotEnabled,       // a flip or a command on an output that is off
  StopTimeout,      // the engine did not drain within 100 ms
  PllTimeout,       // the D-PHY PLL did not lock
  LaneTimeout,      // the DSI lanes did not reach the stop state
  FifoTimeout,      // the DSI command FIFOs did not empty
  BadMessage,       // a short DSI packet with more than 2 bytes, a long one beyond 65535 bytes, or a read without a buffer
  ReadFailed,       // the DSI read FIFO stayed empty or busy
};
const char* rp1_status_name(Rp1Status status);

// --- VIDEO_OUT (section 3)

enum class Rp1VideoOutUser : uint8_t { Dpi, Vec };
// The writes that hand the pads and the DAC to one engine. `pixel_clock_inverted`: the panel samples on the falling edge (DPI only).
void rp1_video_out_select(driver::IRegisterSpace& video_out, Rp1VideoOutUser user, bool pixel_clock_inverted);
// INTE = 0, VDAC_CFG = 0, MEM_PD = both.
void rp1_video_out_power_off(driver::IRegisterSpace& video_out);
inline constexpr uint32_t kRp1VdacVecConfig = 0x0019ffff;   // one DAC channel, bandgap on, 1.28 V swing

}  // namespace hardware::vc4_display
