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

// The HVS (Hardware Video Scaler), the compositor in front of every display output of the VC4/VC5/VC6 (docs/Hardware/Broadcom/Vc4Display.md):
// bring-up (7.2, 7.3), the on-chip memories (9), the output muxes and FIFO assignment (12.1), the channels (12.2), list heads and flip completion (10.5),
// the GEN4 gamma LUT and colour matrix (11), the underrun interrupt (14), the scanout position (12.5) and resume (15).
//
// Not synchronized: the display device holds its lock (an interrupt-masking SpinLock) around every call, the interrupt routine included, because the
// underrun handling read-modify-writes SCALER_DISPCTRL, which commits also change.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayMemory.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

enum class HvsStatus : uint8_t {
  Ok,
  WindowTooSmall,       // the HVS register window is smaller than the chip's (the display list SRAM would be outside it)
  BadDlistSize,         // GEN6 CXM_SIZE is 0, too small for the reserved words, or larger than the window holds
  NoDisplay,            // Cygnus: no display node
  OutOfDlistMemory,     // the filter kernels did not fit
};
const char* hvs_status_name(HvsStatus status);

// Which filter kernels go into display-list memory at bring-up: mainline's one default kernel, or the Raspberry Pi kernel's Mitchell-Netravali and
// nearest-neighbour pair (Vc4Display.Downstream.md section 4).
enum class KernelSet : uint8_t { Mainline, RaspberryPi };

struct ChannelMode {
  uint32_t width = 0;      // hdisplay
  uint32_t height = 0;     // vdisplay
  bool interlaced = false;
  bool oneshot = false;    // writeback
};

struct ScanoutPosition {
  bool valid = false;      // false when the COB holds less than a line (fifo_lines == 0): no estimate
  bool in_vblank = false;
  int32_t vpos = 0;
  int32_t hpos = 0;
};

struct ScanoutMode {
  uint32_t crtc_hdisplay = 0, crtc_htotal = 0;
  uint32_t crtc_vdisplay = 0, crtc_vtotal = 0;
  bool interlaced = false;
};

// One CRTC (pixel valve or writeback engine) in a FIFO assignment (12.1).
struct FifoRequest {
  enum class Change : uint8_t { Keep, Disable, Enable };
  uint8_t hvs_output = 0;
  uint8_t fifo_mask = 0;         // the FIFOs this output can be fed from
  Change change = Change::Keep;
  int8_t fifo = -1;              // in: the FIFO it holds (Keep, Disable); out: the FIFO it holds afterwards (-1 when disabled)
  bool changed = false;          // out: its mux must be rewritten
};
// Assigns FIFOs over a commit; false (nothing changed) when an enabled CRTC finds no free FIFO or the input is inconsistent (two CRTCs holding one FIFO).
[[nodiscard]] bool assign_fifos(ArrayView<FifoRequest> requests);

// S31.32 sign-magnitude (DRM) to the HVS's S0.9 CTM coefficient; empty when the magnitude exceeds 1.0 (the matrix is refused).
[[nodiscard]] Optional<uint32_t> ctm_coefficient(uint64_t s31_32);
// A 16-bit gamma value to the 8-bit LUT entry: round(v * 255 / 65535).
constexpr uint8_t gamma_entry(uint16_t value) { return static_cast<uint8_t>((uint32_t{value} * 255 + 32767) / 65535); }

inline constexpr uint32_t kGammaEntries = 256;

class Hvs {
 public:
  // `chip` already names the stepping on BCM2712 (stepping_from_version). `regs` is the whole HVS window, display-list SRAM included.
  Hvs(driver::IRegisterSpace& regs, const ChipInfo& chip) : regs_(regs), chip_(chip) {}

  // 7.2 (GEN4/GEN5) or 7.3 (GEN6) after the clocks are on: the allocators, the hardware set-up, the filter kernels, the COB split.
  [[nodiscard]] HvsStatus bring_up(KernelSet kernels);
  // System resume (15): the same set-up and COB split, the kernels rewritten into their existing allocations; the allocators are kept.
  [[nodiscard]] HvsStatus resume();

  const ChipInfo& chip() const { return chip_; }
  Generation generation() const { return chip_.generation; }
  bool d0() const { return chip_.chip == Chip::Bcm2712D0; }
  DlistAllocator& dlist() { return dlist_; }
  LbmAllocator& lbm() { return lbm_; }
  UpmAllocator& upm() { return upm_; }
  // Word offsets of the filter kernels (the PPF kernel words of a plane entry point at them). Mitchell is also the "default" for KernelSet::Mainline.
  uint32_t default_kernel() const { return kernel_default_; }
  Optional<uint32_t> nearest_kernel() const { return kernel_nearest_; }

  // Display-list SRAM access (plain 32-bit stores, section 6); false outside the SRAM.
  [[nodiscard]] bool write_dlist(uint32_t word, ArrayView<const uint32_t> words);
  [[nodiscard]] bool read_dlist(uint32_t word, ArrayView<uint32_t> out);

  // --- 12.1 output muxes. `fifo` empty: the CRTC on that output is disabled. GEN4 needs to know whether FIFO 2 feeds the TXP.
  [[nodiscard]] bool set_output_mux(uint8_t hvs_output, Optional<uint8_t> fifo, bool writeback);
  // Section 8 step 3: the FIFO feeding an output as the muxes say (GEN5 outputs 4 and 5, GEN6 by the fixed wiring); empty for none.
  Optional<uint8_t> fifo_of_output(uint8_t hvs_output);

  // --- 12.2 channels
  [[nodiscard]] bool enable_channel(uint32_t fifo, uint32_t list_head, const ChannelMode& mode);
  // Returns whether the channel reports idle afterwards (GEN4/GEN5: MODE disabled, EMPTY, not FULL; GEN6: MODE disabled). Linux does not wait for it.
  bool disable_channel(uint32_t fifo);
  bool channel_enabled(uint32_t fifo);

  // --- 10.5 list heads and flips
  void set_list_head(uint32_t fifo, uint32_t word);
  uint32_t active_list(uint32_t fifo);
  bool flip_done(uint32_t fifo, uint32_t head) { return active_list(fifo) == head; }
  // GEN4/GEN5 FILL always; GEN6 BGENB when the bottom plane needs the background (10.5 step 3).
  void set_background_fill(uint32_t fifo, bool needs_fill);

  // --- 11 colour (GEN4)
  // 768 GAMDATA writes for the channel; an empty view loads the identity table. False if the views are not 256 entries or not GEN4.
  [[nodiscard]] bool load_gamma(uint32_t fifo, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue);
  void set_gamma_enabled(uint32_t fifo, bool enabled);
  // The 3x3 matrix (DRM row-major S31.32) on one FIFO; false if a coefficient is above 1.0, another FIFO has it, or the chip is not GEN4.
  [[nodiscard]] bool set_ctm(uint32_t fifo, ArrayView<const uint64_t> matrix);
  void disable_ctm(uint32_t fifo);
  Optional<uint8_t> ctm_fifo() const { return ctm_fifo_; }

  // --- 14 underrun (GEN4/GEN5; GEN6 has no HVS interrupt in mainline)
  void mask_underrun(uint32_t fifo);
  // After a completed flip: clear EUFLOW and enable the underrun interrupt again.
  void unmask_underrun(uint32_t fifo);
  // The HVS interrupt: bit x set in the result for every channel that underran with its interrupt enabled (that enable is now off). Clears the
  // per-channel status groups. `end_of_frame` (optional) gets bit x for every channel whose EOF status was set (Vc4Display.Downstream.md section 5).
  uint32_t handle_interrupt(uint32_t* end_of_frame = nullptr);
  // The same work split for a device whose interrupt routine may not take the device's lock: take_interrupt_status() is the routine's half (reads
  // SCALER_DISPSTAT and acknowledges the per-channel status groups by writing one to clear, so nothing is read-modify-written; 0 on GEN6 and when no
  // group is raised); apply_interrupt_status() is the thread's half, under the lock (the underrun accounting and the mask of section 14 for the status
  // the routine took). Together they do what handle_interrupt() does.
  uint32_t take_interrupt_status();
  uint32_t apply_interrupt_status(uint32_t status, uint32_t* end_of_frame = nullptr);
  // GEN4/GEN5 end-of-frame interrupt enable DSPEIEOF(x) (the Raspberry Pi kernel's list freeing). GEN6 has no HVS enable: its EOF lines come through
  // disp_intr.
  void set_eof_interrupt(uint32_t fifo, bool enabled);
  uint32_t underrun_count(uint32_t fifo) const { return fifo < kFifoCount ? underruns_[fifo] : 0; }

  // --- 12.5
  uint32_t frame_count(uint32_t fifo);
  ScanoutPosition scanout_position(uint32_t fifo, const ScanoutMode& mode, bool in_vblank_interrupt);
  uint32_t cob_size(uint32_t fifo);

 private:
  [[nodiscard]] HvsStatus setup_hardware();
  [[nodiscard]] HvsStatus write_kernels();
  void setup_gen45();
  void setup_gen6();
  void write_cob();
  uint32_t underrun_enable_bit(uint32_t fifo) const;
  uint32_t dlist_bytes() const;

  driver::IRegisterSpace& regs_;
  const ChipInfo& chip_;
  DlistAllocator dlist_;
  LbmAllocator lbm_;
  UpmAllocator upm_;
  KernelSet kernels_ = KernelSet::Mainline;
  uint32_t kernel_default_ = 0;
  Optional<uint32_t> kernel_nearest_;
  Optional<uint8_t> ctm_fifo_;
  uint32_t underruns_[kFifoCount] = {};
  bool up_ = false;
};

}  // namespace hardware::vc4_display
