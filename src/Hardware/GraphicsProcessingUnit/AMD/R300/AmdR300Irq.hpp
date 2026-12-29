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

// Interrupts of an R300-R500 Radeon and the RS4xx-RS7xx chipset cores (docs/Hardware/AMD/R300.md 14): the legacy style (R300 and
// R400 groups, RS400, RS480) and the AVIVO style (R500 group, RS600, RS690, RS740), each with its handler, enable and disable, and the
// three MSI re-arm forms. It is the family half of RadeonKmsCore's AmdRadeonIrq, which keeps the per-source reference counts and runs
// hot-plug and audio events in a thread; fences go to the DeferredWork the device connects.
//
// Sources this class programs (amd_radeon::IrqSource): the Gfx ring's software interrupt, vertical blank and page flip of CRTC 1 and 2
// (one enable each: a flip completes on a vertical blank), hot-plug pins 0 and 1, and on the HDMI parts the audio format change of
// encoder 0. Any other source has no enable in 14 and is ignored by set_enables(); supported_sources() lists the ones it programs.
//
// Threads and the fast routine. service() runs in interrupt context: direct MMIO accesses (no lock), atomics, and the lock-free note
// and signal calls of the consumers. Two of the AVIVO registers are written from both sides: the hot-plug interrupt controls
// (acknowledge strobe bit 0, polarity bit 8, enable bit 16) and HDMI0_AUDIO_PACKET_CONTROL (enable bit 28, acknowledge strobe bit 29).
// A read-modify-write in the handler could undo an enable written by a thread between its read and its write, so each of these
// registers has a shadow of its non-strobe bits (SharedControl below): the handler writes shadow | strobe inside a generation count
// (odd while it writes), and a thread that changes the shadow writes the register again if a handler ran in the middle of its write.
// The resulting register value is the one the document's read-modify-write gives, without the lost update.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_r300 {

namespace irq_reg {
inline constexpr uint32_t kBusCntl = 0x0030, kRs600MsiRearm = 1u << 20;
inline constexpr uint32_t kGenIntCntl = 0x0040, kGenIntStatus = 0x0044;
inline constexpr uint32_t kMsiRearmEn = 0x0160, kRv370MsiRearmEn = 1u << 0;
inline constexpr uint32_t kAicCntl = 0x01D0, kRs400MsiRearm = 1u << 3;
// GEN_INT_CNTL / GEN_INT_STATUS bits (14.1, 14.2).
inline constexpr uint32_t kCrtc1Vblank = 1u << 0, kFp1Detect = 1u << 4, kCrtc2Vblank = 1u << 9, kFp2Detect = 1u << 10;
inline constexpr uint32_t kSwInt = 1u << 25, kAvivoDisplayInt = 1u << 0;
inline constexpr uint32_t kLegacyHandled = kSwInt | kCrtc1Vblank | kCrtc2Vblank | kFp1Detect | kFp2Detect;
// AVIVO.
inline constexpr uint32_t kD1ModeVblankStatus = 0x6534, kD2ModeVblankStatus = 0x6D34, kVblankAck = 1u << 4;
inline constexpr uint32_t kDxModeIntMask = 0x6540, kD1VblankEnable = 1u << 0, kD2VblankEnable = 1u << 8;
inline constexpr uint32_t kDispInterruptStatus = 0x7EDC;
inline constexpr uint32_t kDispD1Vblank = 1u << 4, kDispD2Vblank = 1u << 5, kDispHpd1 = 1u << 18, kDispHpd2 = 1u << 19;
inline constexpr uint32_t kDispHandled = kDispD1Vblank | kDispD2Vblank | kDispHpd1 | kDispHpd2;
inline constexpr uint32_t kDcHpd1IntControl = 0x7D08, kDcHpd2IntControl = 0x7D18;
inline constexpr uint32_t kHpdAck = 1u << 0, kHpdPolarity = 1u << 8, kHpdEnable = 1u << 16;
inline constexpr uint32_t kDcHpd1Control = 0x7D00, kDcHpd2Control = 0x7D10, kHpdPadEnable = 1u << 0;
inline constexpr uint32_t kDcHpd1IntStatus = 0x7D04, kDcHpd2IntStatus = 0x7D14, kHpdSense = 1u << 1;
// Legacy hot-plug (12.3).
inline constexpr uint32_t kFpGenCntl = 0x0284, kFp2GenCntl = 0x0288, kFpDetectSense = 1u << 8, kFpDetectIntPolarity = 1u << 9;
inline constexpr uint32_t kHdmi0Status = 0x7404, kHdmi0AudioPacketControl = 0x7408;
inline constexpr uint32_t kHdmiAudioTrigger = 1u << 28, kHdmiAudioIntEnable = 1u << 28, kHdmiAudioAck = 1u << 29;
}  // namespace irq_reg

// One register written by both the fast routine (a strobe) and threads (the other bits); see the comment at the top of the file.
class SharedControl {
 public:
  SharedControl(uint32_t reg, uint32_t strobe) : reg_(reg), strobe_(strobe) {}
  uint32_t reg() const { return reg_; }
  // Loads the shadow from the register (strobe bits dropped). Thread context, before the line is live.
  void capture(AmdR300Access& access);
  uint32_t shadow() const { return __atomic_load_n(&shadow_, __ATOMIC_ACQUIRE); }
  // Interrupt side: writes shadow | strobe.
  void strobe_from_interrupt(AmdR300Access& access);
  // Thread side (one thread at a time: the owner serializes): sets the bits of `mask` to `value` in the shadow and writes it, with
  // `strobe` (0 or the strobe bit) or-ed into the write; written again if a handler ran in the middle.
  void update(AmdR300Access& access, uint32_t mask, uint32_t value, uint32_t strobe = 0);

 private:
  uint32_t reg_;
  uint32_t strobe_;
  uint32_t shadow_ = 0;        // atomic
  uint32_t generation_ = 0;    // atomic; odd while the fast routine writes the register
};

// What one service() run found (also kept in counters).
struct IrqRun {
  bool ours = false;
  bool device_lost = false;     // a status read all ones: the device no longer answers
  bool fence = false;
  uint32_t vblank_crtcs = 0;    // bit n: CRTC n
  uint32_t hotplug_pins = 0;    // bit n: pin n
  bool audio = false;
  uint32_t passes = 0;
};

class AmdR300Irq final : public amd_radeon::IAmdRadeonIrqHardware {
 public:
  // At most this many status passes per run: a source that never clears must not hold the core forever.
  static constexpr uint32_t kMaxPasses = 16;
  static constexpr uint64_t kDisableSettleUs = 1000;   // the 1 ms wait of 14.1 and 14.2

  explicit AmdR300Irq(AmdR300Access& access);
  AmdR300Irq(const AmdR300Irq&) = delete;
  AmdR300Irq& operator=(const AmdR300Irq&) = delete;

  // The consumers of the events (either may be null): hot-plug and audio go to `common`, the fence wake-up to `fence_work`.
  void connect(amd_radeon::AmdRadeonIrq* common, driver::DeferredWork* fence_work) {
    __atomic_store_n(&common_, common, __ATOMIC_RELEASE);
    __atomic_store_n(&fence_work_, fence_work, __ATOMIC_RELEASE);
  }
  // Whether the line is a message interrupt (MSI): then every run ends with the chip's re-arm (14).
  void set_msi(bool msi) { __atomic_store_n(&msi_, msi, __ATOMIC_RELEASE); }
  bool msi() const { return __atomic_load_n(&msi_, __ATOMIC_ACQUIRE); }
  // Reads the shared control registers into their shadows (start-up and resume, before enabling).
  void capture_controls();

  // The IrqSource bits this class programs.
  uint64_t supported_sources() const;

  // amd_radeon::IAmdRadeonIrqHardware (thread context).
  void set_enables(uint64_t enabled) override;
  void clear_all() override;
  uint32_t enabled_cntl() const { return __atomic_load_n(&gen_int_cntl_, __ATOMIC_ACQUIRE); }

  // The fast routine (14.1 / 14.2 handler steps), for IInterruptLines and for the polling path.
  bool service(IrqRun* run = nullptr);
  static bool on_interrupt(void* context) { return static_cast<AmdR300Irq*>(context)->service(); }
  // The MSI re-arm of 14 by itself (the form of the chip).
  void msi_rearm();

  // 12.3 hot-plug detection, pins 0 and 1 (false for another pin). Sense: legacy FP_GEN_CNTL / FP2_GEN_CNTL bit 8, AVIVO
  // DC_HOT_PLUG_DETECTn_INT_STATUS bit 1.
  [[nodiscard]] bool hpd_sense(uint32_t pin, bool* connected);
  // Sets the polarity so that the next interrupt comes on the opposite of the current state (legacy bit 9 of FP_GEN_CNTL set to
  // interrupt on connect; AVIVO polarity bit 8 of the interrupt control, through the shared-control protocol) and, on AVIVO, enables
  // the pad (DC_HOT_PLUG_DETECTn_CONTROL bit 0). `connected` receives the sense it was computed from.
  [[nodiscard]] bool hpd_arm(uint32_t pin, bool* connected = nullptr);
  uint32_t hpd_control_shadow(uint32_t pin) const { return pin < 2 ? hpd_[pin].shadow() : 0; }
  // The audio block's writes of HDMI0_AUDIO_PACKET_CONTROL (AmdR300Audio): the bits of `mask` set to `value` through the shared-control
  // protocol, never the interrupt enable (bit 28, set_enables) or the acknowledge (bit 29, the handler). False on a chip without the
  // HDMI block (nothing written).
  [[nodiscard]] bool update_hdmi_packet_control(uint32_t mask, uint32_t value);
  uint32_t hdmi_packet_control_shadow() const { return hdmi_control_.shadow(); }

  // Counters and pending events (lock-free).
  uint64_t vblank_count(uint32_t crtc) const { return crtc < 2 ? __atomic_load_n(&vblanks_[crtc], __ATOMIC_ACQUIRE) : 0; }
  uint64_t fence_interrupts() const { return __atomic_load_n(&fences_, __ATOMIC_ACQUIRE); }
  // Takes the vertical blanks seen since the last call (bit n: CRTC n), for page-flip completion.
  uint32_t take_vblanks() { return __atomic_exchange_n(&pending_vblanks_, 0u, __ATOMIC_ACQ_REL); }
  bool take_fence() { return __atomic_exchange_n(&pending_fence_, false, __ATOMIC_ACQ_REL); }
  bool device_lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  uint32_t storms() const { return __atomic_load_n(&storms_, __ATOMIC_ACQUIRE); }
  uint64_t runs() const { return __atomic_load_n(&runs_, __ATOMIC_ACQUIRE); }

 private:
  struct Pass {
    uint32_t gen = 0, disp = 0, hdmi = 0;
  };
  // One acknowledge pass of the AVIVO handler (14.2 steps 1-3). `from_interrupt` selects the side of the shared-control protocol.
  Pass avivo_acknowledge(bool from_interrupt);
  void legacy_disable();
  void avivo_disable();
  void deliver(const IrqRun& run);

  AmdR300Access& access_;
  bool avivo_;
  bool hdmi_;
  SharedControl hpd_[2];
  SharedControl hdmi_control_;
  kernel::Mutex control_lock_;   // thread-side writers of the shared controls (set_enables, polarity)
  amd_radeon::AmdRadeonIrq* common_ = nullptr;   // atomic
  driver::DeferredWork* fence_work_ = nullptr;   // atomic
  bool msi_ = false;                             // atomic
  uint32_t gen_int_cntl_ = 0;                    // atomic: the GEN_INT_CNTL value last written
  uint64_t vblanks_[2] = {};                     // atomics
  uint64_t fences_ = 0;                          // atomic
  uint64_t runs_ = 0;                            // atomic
  uint32_t pending_vblanks_ = 0;                 // atomic
  bool pending_fence_ = false;                   // atomic
  bool lost_ = false;                            // atomic
  uint32_t storms_ = 0;                          // atomic
};

}  // namespace hardware::amd_r300
