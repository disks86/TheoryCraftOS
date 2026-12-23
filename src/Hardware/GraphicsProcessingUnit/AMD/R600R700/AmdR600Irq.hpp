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

// Interrupts of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 14 and 12.1): the interrupt handler (IH) ring set-up, its
// processing with the overflow rule, the source enables and the acknowledge of the display sources, the dispatch of every source id of
// 14.3, and the hot-plug pins (registers per display engine, enable, sense, polarity, acknowledge).
//
// The reference counts per source and the deferred events are RadeonKmsCore's (amd_radeon::AmdRadeonIrq); this class is its
// IAmdRadeonIrqHardware. process() runs in the interrupt routine: it takes no lock (one caller at a time, guarded by an atomic flag)
// and touches only registers below 0x10000, which AmdR600Mmio reads and writes directly.
//
// Display status: the acknowledge reads each source's own status register (DxMODE_VBLANK_STATUS, DxMODE_VLINE_STATUS,
// DxGRPH_INTERRUPT_STATUS, the HPD pin's INT_STATUS, the HDMI block's STATUS) rather than the DISP_INTERRUPT_STATUS summaries, whose
// DCE3 offset the document gives two ways (status file, open gaps).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"

namespace hardware::amd_r600 {

// --- 12.1 hot-plug pins

struct AmdR600HpdPin {
  uint32_t control = 0;      // DC_HOT_PLUG_DETECTn_CONTROL / DC_HPDn_CONTROL
  uint32_t int_status = 0;   // bit 0 interrupt status, bit 1 sense
  uint32_t int_control = 0;  // bit 0 ack, bit 8 polarity, bit 16 enable
};
inline constexpr uint32_t kHpdIntStatus = 1u << 0, kHpdSense = 1u << 1;
inline constexpr uint32_t kHpdIntAck = 1u << 0, kHpdIntPolarity = 1u << 8, kHpdIntEnable = 1u << 16;
// 3 pins on DCE2, 6 on DCE3 and DCE3.2.
uint32_t hpd_pin_count(const AmdR600Chip& chip);
// False for a pin the engine does not have.
[[nodiscard]] bool hpd_pin(const AmdR600Chip& chip, uint32_t pin, AmdR600HpdPin* out);
// 12.1: the control value that turns the pin on (DCE2: EN; DCE3: connection timer 0x9C4 and RX interrupt timer 0xFA; DCE3.2 also EN).
uint32_t hpd_enable_value(const AmdR600Chip& chip);
// Turns the pin's detection on (not for eDP/LVDS: the caller skips those) or off, and sets the polarity from the current sense.
[[nodiscard]] bool hpd_enable(AmdR600Mmio& mmio, uint32_t pin, bool on);
// Whether a sink is connected (the sense bit). False for a pin that does not exist.
bool hpd_sense(AmdR600Mmio& mmio, uint32_t pin);
// 12.1: the polarity opposite to the current sense (set while disconnected, to catch the connect).
[[nodiscard]] bool hpd_set_polarity(AmdR600Mmio& mmio, uint32_t pin);

// --- 14.3 what process() reports

class IAmdR600IrqSink {
 public:
  virtual void fence(amd_radeon::RingIndex ring) = 0;   // CP ring/IB/EOP (Gfx), DMA trap (Dma0), UVD trap (Uvd)
  virtual void vblank(uint32_t crtc) = 0;
  virtual void vline(uint32_t crtc) = 0;
  virtual void page_flip(uint32_t crtc) = 0;
  virtual void hotplug(uint32_t pin) = 0;               // the pin's polarity has already been flipped
  virtual void audio_format(uint32_t block) = 0;        // HDMI block 0 or 1
  virtual void thermal(bool high) = 0;                  // true: low to high (230), false: high to low (231)
  virtual void gui_idle() = 0;

 protected:
  IAmdR600IrqSink() = default;
  ~IAmdR600IrqSink() = default;
};

namespace ih {
inline constexpr uint32_t kRecordBytes = 16;
inline constexpr uint32_t kMinRingBytes = 4096;
inline constexpr uint32_t kMaxRingBytes = 256u << 10;   // IH_RB_WPTR offset bits 17:2
inline constexpr uint32_t kSourceCrtc1 = 1, kSourceCrtc2 = 5, kSourcePflip1 = 9, kSourcePflip2 = 11, kSourceHpd = 19, kSourceHdmi = 21;
inline constexpr uint32_t kSourceUvd = 124, kSourceCpRing = 176, kSourceCpIb1 = 177, kSourceCpIb2 = 178, kSourceCpEop = 181;
inline constexpr uint32_t kSourceDma = 224, kSourceThermalHigh = 230, kSourceThermalLow = 231, kSourceGuiIdle = 233;
}  // namespace ih

struct AmdR600IrqStats {
  uint32_t records = 0;
  uint32_t overflows = 0;
  uint32_t spurious = 0;   // a vertical blank/line, flip, HPD or HDMI record without its latched status bit
  uint32_t unknown = 0;    // a source id 14.3 does not list
};

class AmdR600Irq final : public amd_radeon::IAmdRadeonIrqHardware {
 public:
  AmdR600Irq(AmdR600Mmio& mmio, const AmdR600Writeback& writeback) : mmio_(mmio), writeback_(writeback) {}
  AmdR600Irq(const AmdR600Irq&) = delete;
  AmdR600Irq& operator=(const AmdR600Irq&) = delete;

  // The ring (power of two of 4 KiB to 256 KiB, the records as the chip writes them) and its GPU address (256-byte aligned).
  [[nodiscard]] bool init(ArrayView<uint32_t> ring, uint64_t gpu);
  // 14.1 step 1: interrupts and the ring off, pointers 0, every source disabled. Then the caller starts the RLC (step 2, 8.3).
  void disable();
  // 14.1 steps 3 to 8. `dummy_page`: the GPU address of the page faulting reads go to. `msi`: the interrupt is an MSI (RPTR_REARM).
  // The caller enables bus mastering before (step 8 asks for it before the enables). False before init().
  [[nodiscard]] bool enable(uint64_t dummy_page, bool msi);
  // 7.2 suspend / 7.7: disable(), acknowledge what is pending.
  void suspend();
  bool enabled() const { return enabled_; }

  // --- amd_radeon::IAmdRadeonIrqHardware (thread context). clear_all() also acknowledges and forgets the latched display status, so
  // it is called only while the interrupt routine cannot run: before enable() turns the IH on, after disable(), or after a reset.
  void set_enables(uint64_t enabled) override;
  void clear_all() override;

  // 14.1 "Processing", from the interrupt routine. Returns the records handled (0 also when the interrupt was not this device's).
  uint32_t process(IAmdR600IrqSink& sink);
  AmdR600IrqStats stats() const;
  uint32_t rptr() const { return rptr_; }

 private:
  struct Latched {
    uint32_t vblank = 0, vline = 0, pflip = 0;   // bit per CRTC
    uint32_t hpd = 0;                           // bit per pin
    uint32_t hdmi = 0;                          // bit per block
  };
  uint32_t read_wptr();
  void ack_display();
  void dispatch(uint32_t source, uint32_t data, IAmdR600IrqSink& sink);
  bool take(uint32_t& bits, uint32_t bit);
  uint32_t hdmi_base(uint32_t block) const;
  uint32_t thermal_register() const;

  AmdR600Mmio& mmio_;
  const AmdR600Writeback& writeback_;
  ArrayView<uint32_t> ring_;
  uint64_t gpu_ = 0;
  uint32_t mask_ = 0;      // ring bytes - 1
  uint32_t rptr_ = 0;      // bytes
  bool msi_ = false;
  bool enabled_ = false;
  bool busy_ = false;      // atomic: process() running
  Latched latched_;
  AmdR600IrqStats stats_;
};

}  // namespace hardware::amd_r600
