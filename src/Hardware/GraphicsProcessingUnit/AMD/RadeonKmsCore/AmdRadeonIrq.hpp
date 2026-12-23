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

// Radeon interrupts, the common rules (docs/Hardware/AMD/RadeonKmsCore.md section 14): the interrupt sources every family has, one
// reference count per source with the family's "set interrupts" call on every change between zero and non-zero, clear-all before
// enabling and after a reset, the events that are handled outside the interrupt routine (hot-plug, DP short pulse, audio format
// change, thermal) through DeferredWork, and the IH ring write pointer mirrored in the write-back page.
//
// The registers are the family's (IAmdRadeonIrqHardware). The fast routine of the family calls note_*() (lock-free: atomics only) and
// the thread half runs the events through IAmdRadeonIrqEvents.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

namespace irq {
inline constexpr uint32_t kMaxCrtcs = 6;
inline constexpr uint32_t kMaxHpdPins = 6;
inline constexpr uint32_t kMaxAfmt = 6;
}  // namespace irq

// Every source: a ring's software interrupt, vertical blank and page flip per CRTC, hot-plug per pin, HDMI audio format change per
// digital encoder, DP short pulse per pin, thermal, GUI idle.
enum class IrqSource : uint8_t {
  RingFirst = 0,
  VblankFirst = RingFirst + kRingCount,
  PflipFirst = VblankFirst + irq::kMaxCrtcs,
  HpdFirst = PflipFirst + irq::kMaxCrtcs,
  AfmtFirst = HpdFirst + irq::kMaxHpdPins,
  DpShortPulseFirst = AfmtFirst + irq::kMaxAfmt,
  Thermal = DpShortPulseFirst + irq::kMaxHpdPins,
  GuiIdle,
  Count,
};
inline constexpr uint32_t kIrqSourceCount = static_cast<uint32_t>(IrqSource::Count);
static_assert(kIrqSourceCount <= 64);
inline IrqSource irq_ring(RingIndex ring) { return static_cast<IrqSource>(static_cast<uint32_t>(IrqSource::RingFirst) + static_cast<uint32_t>(ring)); }
inline IrqSource irq_vblank(uint32_t crtc) { return static_cast<IrqSource>(static_cast<uint32_t>(IrqSource::VblankFirst) + crtc); }
inline IrqSource irq_pflip(uint32_t crtc) { return static_cast<IrqSource>(static_cast<uint32_t>(IrqSource::PflipFirst) + crtc); }
inline IrqSource irq_hpd(uint32_t pin) { return static_cast<IrqSource>(static_cast<uint32_t>(IrqSource::HpdFirst) + pin); }
inline IrqSource irq_afmt(uint32_t encoder) { return static_cast<IrqSource>(static_cast<uint32_t>(IrqSource::AfmtFirst) + encoder); }
inline IrqSource irq_dp_short_pulse(uint32_t pin) {
  return static_cast<IrqSource>(static_cast<uint32_t>(IrqSource::DpShortPulseFirst) + pin);
}
inline uint64_t irq_bit(IrqSource source) { return uint64_t{1} << static_cast<uint32_t>(source); }

// The family's interrupt registers.
class IAmdRadeonIrqHardware {
 public:
  // Programs every enable from `enabled` (one bit per IrqSource): the family "set interrupts" routine.
  virtual void set_enables(uint64_t enabled) = 0;
  // Clears every enable and acknowledges every status bit.
  virtual void clear_all() = 0;

 protected:
  IAmdRadeonIrqHardware() = default;
  ~IAmdRadeonIrqHardware() = default;
};

// What runs in thread context for the deferred events.
class IAmdRadeonIrqEvents {
 public:
  virtual void hotplug(uint32_t pins) = 0;             // re-detect the connectors on these pins
  virtual void dp_short_pulse(uint32_t pins) = 0;      // read the sink's link status, re-train if needed
  virtual void audio_format(uint32_t encoders) = 0;    // audio format changed on these digital encoders
  virtual void thermal() = 0;

 protected:
  IAmdRadeonIrqEvents() = default;
  ~IAmdRadeonIrqEvents() = default;
};

class AmdRadeonIrq {
 public:
  AmdRadeonIrq(IAmdRadeonIrqHardware& hardware, IAmdRadeonIrqEvents& events) : hardware_(hardware), events_(events) {}
  ~AmdRadeonIrq() { work_.stop(); }
  AmdRadeonIrq(const AmdRadeonIrq&) = delete;
  AmdRadeonIrq& operator=(const AmdRadeonIrq&) = delete;

  // Start: clear all enables and status, start the deferred work (false: no thread, events run from pump()), then program the enables
  // of the current counts. Returns whether a thread runs the events.
  bool install();
  // Stop: everything disabled and acknowledged, the work stopped. Counts are kept (a resume programs them again).
  void uninstall();
  // After a GPU reset or on resume: clear all, then the enables of the current counts.
  void reset();
  bool installed() const { return installed_; }

  // Reference counts. The family call happens only on a change between zero and non-zero (and only while installed).
  void get(IrqSource source);
  void put(IrqSource source);
  uint32_t count(IrqSource source) const;
  uint64_t enabled() const;

  // Fast routine side (any context, lock-free): record an event and wake the thread half.
  void note_hotplug(uint32_t pin);
  void note_dp_short_pulse(uint32_t pin);
  void note_audio_format(uint32_t encoder);
  void note_thermal();
  // Runs the deferred events now, in the caller, if any are pending (no thread, before install or after uninstall). True if something ran.
  bool pump();

 private:
  static void run_work(void* context);
  void run_events();
  void program_locked();

  IAmdRadeonIrqHardware& hardware_;
  IAmdRadeonIrqEvents& events_;
  mutable kernel::Mutex lock_;   // counts and the family call (thread context only)
  uint32_t counts_[kIrqSourceCount] = {};
  bool installed_ = false;
  driver::DeferredWork work_;
  uint32_t pending_hotplug_ = 0, pending_short_pulse_ = 0, pending_audio_ = 0;   // atomics
  bool pending_thermal_ = false;                                                // atomic
};

// 14: the IH ring's write pointer as the chip mirrors it at offset 2048 of the write-back page: `*raw` the word as written (the family
// reads its overflow flag, bit 0 on R600 and later, from it), `*wptr` the byte offset masked to the ring (`ring_bytes`, a power of two
// of at least 16) without that flag. False outside the page or for a bad ring size.
[[nodiscard]] bool ih_writeback_wptr(ConstByteView page, uint32_t ring_bytes, uint32_t* wptr, uint32_t* raw);

}  // namespace hardware::amd_radeon
