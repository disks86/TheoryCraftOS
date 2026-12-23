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

// Display interrupts of the Intel legacy display engine (docs/Hardware/Intel/DisplayLegacy.md section 14), hotplug detection
// (12.18) and the vblank/frame counters (14.5).
//
// Five handler layouts:
//   Gmch      Gen2 to G4x: GEN2_IIR/IMR/IER (16 bits wide on Gen2), PIPESTAT, PORT_HOTPLUG_STAT (14.1).
//   Vlv       Valleyview and Cherryview: VLV_IIR/IMR/IER with the GMCH layout, a master enable in VLV_MASTER_IER (Valleyview) or
//             GEN8_MASTER_IRQ (Cherryview) (14.2).
//   Ilk       Ironlake and Sandy Bridge: DEIIR with the Ironlake bit list, SDEIIR (14.3).
//   Ivb       Ivy Bridge and Haswell: DEIIR with the Ivy Bridge bit list, GEN7_ERR_INT, SDEIIR and SERR_INT (14.3).
//   Bdw       Broadwell: GEN8_MASTER_IRQ, the DE pipe/port/misc groups, SDEIIR and SERR_INT (14.4).
//
// The GT shares the device interrupt. The family unit that owns the GT gives an IGtInterrupts, which the handler calls at the step of
// the document's handler where "the GT sources are read and cleared"; on Gen2 to G4x the GT bits live in the same IIR and the family
// unit names them in InterruptConfig::gmch_gt_bits.
//
// Concurrency. handle() is the fast routine (DriverArchitecture.md 3.11): it only reads and writes registers and atomics. Every other
// call runs in a thread. Registers that both sides write (the PIPESTAT enables, the interrupt masks, the hotplug control registers
// whose status bits are write-one-to-clear) are written from an atomic shadow copy: a writer changes the shadow, writes the register
// from it, reads the shadow again and writes once more if it changed meanwhile. Whoever writes last therefore writes the newest shadow,
// without a lock that the interrupt routine would have to take. Thread-side callers are serialized by the owner (one display thread).
//
// Events are accumulated in atomics; the thread half collects them with take_events(). FIFO underruns are reported once and then
// their reporting is switched off (they repeat every frame); set_underrun_reporting() switches it on again after a mode set.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::intel_display_legacy {

inline constexpr uint8_t kMaxPipes = 3;

enum class InterruptLayout : uint8_t { Gmch, Vlv, Ilk, Ivb, Bdw };
[[nodiscard]] InterruptLayout interrupt_layout(Platform platform);

// Per-pipe events (bit set).
enum PipeEvent : uint32_t {
  kPipeVblank = 1u << 0,            // GMCH Gen2/Gen3: vblank; Gen4+ and VLV/CHV: start of vblank (when the frame counter steps)
  kPipeVsync = 1u << 1,
  kPipeLineCompare = 1u << 2,       // GMCH line compare, BDW scan line event, ILK/SNB line compare
  kPipeEvenField = 1u << 3,         // ILK/SNB
  kPipeOddField = 1u << 4,          // ILK/SNB
  kPipePrimaryFlipDone = 1u << 5,   // ILK+, VLV/CHV
  kPipeSpriteFlipDone = 1u << 6,    // ILK+, VLV/CHV sprite 0
  kPipeSprite1FlipDone = 1u << 7,   // VLV/CHV sprite 1
  kPipeCrcDone = 1u << 8,
  kPipeCrcError = 1u << 9,          // GMCH, BDW
  kPipeFifoUnderrun = 1u << 10,
  kPipeFlipPending = 1u << 11,      // Gen2/Gen3 plane flip pending (IIR 11/10)
  kPipeDirectVblank = 1u << 12,     // Gen2/Gen3 direct vblank bit of IIR (7/5)
  kPipePlaneFault = 1u << 13,       // BDW primary, sprite or cursor fault
  kPipeDpst = 1u << 14,             // GMCH Gen3/Gen4 DPST event
};

// Device events (bit set).
enum DeviceEvent : uint32_t {
  kEventGmbus = 1u << 0,
  kEventAsle = 1u << 1,             // firmware backlight request: GMCH ASLE / legacy BLC, ILK+ GSE
  kEventMasterError = 1u << 2,      // GMCH EIR (the value is in DisplayEvents::error_status)
  kEventPoison = 1u << 3,
  kEventGttFault = 1u << 4,         // ILK/SNB
  kEventPcu = 1u << 5,              // ILK/SNB
  kEventPsr = 1u << 6,              // HSW DE, BDW misc
  kEventAuxA = 1u << 7,
  kEventAuxB = 1u << 8,
  kEventAuxC = 1u << 9,
  kEventAuxD = 1u << 10,
  kEventHotplug = 1u << 11,         // a hotplug pin reported (DisplayEvents::hotplug_long / hotplug_short)
  kEventPlaneFault = 1u << 12,      // IVB/HSW GEN7_ERR_INT plane faults
  kEventUnclaimedMmio = 1u << 13,   // IVB/HSW
  kEventFdiRxA = 1u << 14,
  kEventFdiRxB = 1u << 15,
  kEventFdiRxC = 1u << 16,
  kEventMipiA = 1u << 17,           // VLV/CHV
  kEventMipiC = 1u << 18,
  kEventLpeAudioA = 1u << 19,       // VLV/CHV
  kEventLpeAudioB = 1u << 20,
  kEventLpeAudioC = 1u << 21,
};

// Hotplug pins (12.18). Bit set: 1u << pin.
enum HotplugPin : uint8_t {
  kHotplugA,        // CPU eDP port A (ILK to BDW)
  kHotplugB,        // DP/HDMI B
  kHotplugC,
  kHotplugD,
  kHotplugCrt,
  kHotplugTv,
  kHotplugSdvoB,
  kHotplugSdvoC,
  kHotplugPins,
};

struct DisplayEvents {
  uint32_t pipe[kMaxPipes] = {};
  uint32_t device = 0;
  uint16_t hotplug_long = 0;     // pins with a long pulse (connect/disconnect), or CRT/TV/SDVO events
  uint16_t hotplug_short = 0;    // DisplayPort IRQ_HPD
  uint8_t pch_underrun = 0;      // PCH transcoders (bit per transcoder)
  uint8_t pch_crc_done = 0;      // IBX
  uint8_t pch_crc_error = 0;     // IBX
  uint32_t error_status = 0;     // GMCH EIR bits seen
  [[nodiscard]] bool any() const;
};

// The GT half of the device interrupt, lent by the family unit. Runs in the fast routine.
class IGtInterrupts {
 public:
  // Gen2 to G4x: `value` is the read IIR masked with InterruptConfig::gmch_gt_bits (the display handler writes the whole IIR back after
  // this call). Valleyview, Ironlake to Haswell: called after the master enable is off; `value` is 0 and the family unit reads and clears
  // its own GT IIRs. Broadwell and Cherryview: `value` is the GEN8_MASTER_IRQ value (GT bits 6:0, PCU 30). Returns whether there was a GT
  // event.
  virtual bool gt_interrupt(uint32_t value) = 0;

 protected:
  constexpr IGtInterrupts() = default;
  ~IGtInterrupts() = default;
};

struct InterruptConfig {
  IGtInterrupts* gt = nullptr;
  uint32_t gmch_gt_bits = 0;     // Gen2 to G4x: IIR/IMR/IER bits owned by the GT (enabled at install, handed to `gt`)
  bool asle = false;             // the OpRegion's ASLE mailbox exists: unmask the backlight request (mobile GMCH, ILK+ GSE)
};

// Section 14.5: a counter value and how it was read.
struct FrameCounter {
  uint32_t value = 0;
  uint8_t bits = 0;              // 24 (Gen3, i965), 32 (G4x and later), 32 for the software count of Gen2
  bool software = false;         // Gen2: counted vblank interrupts
};

class DisplayInterrupts {
 public:
  DisplayInterrupts(const DisplayIo& io, const InterruptConfig& config);
  DisplayInterrupts(const DisplayInterrupts&) = delete;
  DisplayInterrupts& operator=(const DisplayInterrupts&) = delete;

  InterruptLayout layout() const { return layout_; }
  uint8_t pipes() const { return pipes_; }

  // Masks and disables every display source, clears every latched status (IIR twice, PIPESTAT, hotplug status, ERR_INT, SERR_INT),
  // then enables the sources this unit always wants: the pipe event bits (GMCH/VLV), AUX done, GMBUS, the port interrupt where the
  // platform has hotplug or AUX in it, the PCH event, the error groups, the master error (GMCH), the ASLE/GSE request when
  // config.asle, and the GT bits. Pipe events (vblank, flips, ...) stay off until enable_pipe_events(). Underrun reporting is on.
  // The master enable is set last.
  void install();
  // Masks and disables everything (the master enable first) and clears the status. Hotplug detection is switched off.
  void uninstall();

  // The fast routine. Returns whether any display or GT event was found (false: the interrupt was not this device's). The events of
  // this call are added to the pending set and, if `out` is given, also stored there.
  bool handle(DisplayEvents* out = nullptr);
  // The events collected since the last call (thread half).
  [[nodiscard]] DisplayEvents take_events();

  // Turn pipe events on or off. InvalidArgument: a pipe the platform does not have, or an event its layout cannot report (the event
  // list of each layout is in the .cpp). kPipeFifoUnderrun is controlled by set_underrun_reporting() and refused here.
  [[nodiscard]] DisplayStatus enable_pipe_events(uint8_t pipe, uint32_t events);
  [[nodiscard]] DisplayStatus disable_pipe_events(uint8_t pipe, uint32_t events);
  uint32_t enabled_pipe_events(uint8_t pipe) const;
  // Which pipe events the layout can report.
  [[nodiscard]] uint32_t supported_pipe_events() const;

  // Section 14.3: underrun reporting of a CPU pipe. Switching it on clears the stale status first. On GMCH and VLV/CHV the status has
  // no mask and is filtered in software. On Ivy Bridge/Haswell the one DE_ERR_INT_IVB bit is unmasked only while every pipe reports.
  [[nodiscard]] DisplayStatus set_underrun_reporting(uint8_t pipe, bool enabled);
  // The same for a PCH transcoder (IBX: SDE_TRANSx_FIFO_UNDER; CPT/LPT: SERR_INT through SDE_ERROR_CPT, unmasked only while every
  // transcoder reports). WrongPlatform without a PCH.
  [[nodiscard]] DisplayStatus set_pch_underrun_reporting(uint8_t transcoder, bool enabled);
  bool underrun_reporting(uint8_t pipe) const;

  // Section 7.7/14.4: Broadwell pipes B and C have their group registers in power well 2. Call after the well came back on to write
  // the masks and enables of `pipes` (bit per pipe) again. A no-op on the other layouts.
  void restore_pipe_groups(uint8_t pipes);

  // Section 15.5, package C8 (Haswell, Broadwell with a Lynx Point PCH). Masks every display interrupt except the PCH hotplug of ports
  // B, C and D that set_hotplug_pins() enabled: DEIMR (Haswell) keeps only the PCH event, the Broadwell pipe, port and misc groups are
  // masked whole, SDEIMR keeps only those hotplug bits, and DDI A (eDP) hotplug detection is switched off (it cannot wake the package).
  // The status of every masked source is cleared. Then the PCH interrupt line must read 0: if a hotplug of B to D is already pending,
  // the masks are restored (unpark) and WrongState is returned, so that the event is serviced instead of entering C8. WrongPlatform on the
  // other layouts or without a PCH. While parked, mask changes made through this object (pipe events, underrun reporting) are kept in
  // the software state and written by unpark_after_package_c8(); the interrupt routine runs as usual. Called by the power-management
  // path under the mode-set lock.
  [[nodiscard]] DisplayStatus park_for_package_c8();
  // Writes every mask again from the software state and programs the hotplug detection again (section 15.5: after PC8, as the
  // reference driver does). Nothing happens when not parked.
  void unpark_after_package_c8();
  bool parked() const { return __atomic_load_n(&parked_, __ATOMIC_ACQUIRE); }

  // Section 12.18: the pins this platform can detect (HotplugPin bits).
  [[nodiscard]] uint16_t hotplug_pins_supported() const;
  // Detect exactly the pins in `pins` (replaces the previous set). InvalidArgument for a pin the platform lacks. Configures
  // PORT_HOTPLUG_EN (CRT: activation period 64 on G4x, compare voltage 50 elsewhere; G45 band-gap workaround), or PCH_PORT_HOTPLUG
  // (2 ms pulses), DIGITAL_PORT_HOTPLUG_CNTRL for port A, the PCH ADPA hotplug configuration for the CRT, and the interrupt masks.
  [[nodiscard]] DisplayStatus set_hotplug_pins(uint16_t pins);
  uint16_t hotplug_pins() const { return __atomic_load_n(&hotplug_pins_, __ATOMIC_ACQUIRE); }

  // Section 14.5. On a pipe set_scanline_counter() marked, the counted vblank interrupts (software).
  [[nodiscard]] FrameCounter frame_counter(uint8_t pipe) const;
  // Section 12.13.4: on i965GM the pipe's pixel counter (PIPEFRAMEPIXEL 23:0, and with it the low byte of the Gen3/i965 frame counter)
  // is unusable while the TV encoder drives the pipe; the mode set marks such a pipe (tv_needs_scanline_counter()) and clears the mark
  // when the TV leaves it. Pipes the chip lacks are ignored.
  void set_scanline_counter(uint8_t pipe, bool on);
  [[nodiscard]] bool uses_scanline_counter(uint8_t pipe) const;
  // The line `pipe` scans now, for vblank timestamps: on Gen3 and i965 (not G4x) from the pixel counter, PIPEFRAMEPIXEL 23:0 divided by
  // the mode's `htotal`, except on a pipe marked by set_scanline_counter(); everywhere else, and on such a pipe, PIPEDSL 19:0.
  // InvalidArgument for a pipe the chip lacks, or an htotal of 0 where the pixel counter is used.
  [[nodiscard]] DisplayStatus scanout_line(uint8_t pipe, uint32_t htotal, uint32_t* line) const;
  // PIPEDSL: the current scan line (19:0) and, from G4x, the field (bit 31).
  [[nodiscard]] uint32_t scanline(uint8_t pipe) const;
  // PIPEDSL bit 31 (G4x and later; WrongPlatform before).
  [[nodiscard]] DisplayStatus field(uint8_t pipe, bool* odd) const;
  // Vblank interrupts counted for `pipe` (every layout).
  uint32_t vblank_count(uint8_t pipe) const;
  // Section 14.5: before Ironlake, flip completion is the live surface address (G4x and later; WrongPlatform before).
  [[nodiscard]] DisplayStatus flip_done(uint8_t pipe, uint32_t surface, bool* done) const;

 private:
  struct Pending {
    uint32_t pipe[kMaxPipes];
    uint32_t device;
    uint32_t hotplug;             // long in 15:0, short in 31:16
    uint32_t pch;                 // underrun 7:0, crc done 15:8, crc error 23:16
    uint32_t error_status;
    uint32_t vblanks[kMaxPipes];
  };

  // The shadow-publishing write described above. `first_extra` is or-ed into the first write only (status bits to clear).
  // `narrow`: a 16-bit register (the Gen2 interrupt registers).
  void publish(uint32_t address, const uint32_t* shadow, uint32_t first_extra, bool narrow = false) const;
  void publish_main_imr() const;
  // Whether `shadow` is one of the interrupt mask shadows, which publish() holds back while parked for package C8.
  bool is_mask_shadow(const uint32_t* shadow) const;
  static void shadow_update(uint32_t* shadow, uint32_t clear, uint32_t set);

  void handle_gmch(DisplayEvents& ev, bool& ours);
  void handle_vlv(DisplayEvents& ev, bool& ours);
  void handle_ilk_ivb(DisplayEvents& ev, bool& ours);
  void handle_bdw(DisplayEvents& ev, bool& ours);
  void ack_pipestat(uint8_t pipe, DisplayEvents& ev);
  void ack_port_hotplug(DisplayEvents& ev);
  void handle_sde(DisplayEvents& ev);
  void handle_port_a_hotplug(DisplayEvents& ev);
  void note_underrun(uint8_t pipe, DisplayEvents& ev);
  void note_pch_underrun(uint8_t transcoder, DisplayEvents& ev);
  void accumulate(const DisplayEvents& ev);

  uint32_t pipestat_enables_for(uint8_t pipe, uint32_t events) const;
  uint32_t pipe_mask_bits(uint8_t pipe, uint32_t events) const;
  uint32_t main_read(const reg::Reg& r) const;
  void main_write(const reg::Reg& r, uint32_t value) const;
  void apply_hotplug(uint16_t pins);
  uint8_t pch_transcoders() const;
  void update_err_int_mask();
  void update_serr_mask();
  void reset_registers();
  uint32_t port_hotplug_status_mask() const;

  const DisplayIo& io_;
  InterruptConfig config_;
  Capabilities caps_;
  InterruptLayout layout_;
  uint8_t pipes_;
  bool gen2_;
  bool has_pch_;
  bool cpt_sde_;                  // CPT/PPT/LPT SDE bit layout (not IBX)

  // Written by the interrupt routine: on their own line, padded to the separation distance so that the thread-written shadows below
  // never share (or pair with) its line. 64-byte alignment only, so the object may come from the ordinary allocator.
  alignas(kCacheLineBytes) Pending pending_{};
  uint8_t pending_pad_[kCacheLineSeparation - sizeof(Pending)] = {};

  alignas(kCacheLineBytes) uint32_t pipestat_enables_[kMaxPipes] = {};   // PIPESTAT enable bits 31:16
  uint32_t pipe_events_[kMaxPipes] = {};       // PipeEvent bits switched on
  uint32_t main_imr_ = ~0u;                    // GEN2_IMR, VLV_IMR or DEIMR
  uint32_t sde_imr_ = ~0u;
  uint32_t gen8_pipe_imr_[kMaxPipes] = {~0u, ~0u, ~0u};
  uint32_t gen8_port_imr_ = ~0u;
  uint32_t gen8_misc_imr_ = ~0u;
  uint32_t main_ier_ = 0, sde_ier_ = 0;
  uint32_t gen8_pipe_ier_ = 0, gen8_port_ier_ = 0, gen8_misc_ier_ = 0;
  uint32_t underrun_enabled_ = 0;              // bit per pipe
  uint32_t pch_underrun_enabled_ = 0;          // bit per transcoder
  uint32_t port_a_hotplug_ctl_ = 0;            // DIGITAL_PORT_HOTPLUG_CNTRL configuration (status bits 0)
  uint32_t pch_hotplug_ctl_ = 0;               // PCH_PORT_HOTPLUG configuration (status bits 0)
  uint16_t hotplug_pins_ = 0;
  uint32_t scanline_pipes_ = 0;                // bit per pipe: set_scanline_counter()
  bool parked_ = false;                        // section 15.5: masks held at the package C8 values
};

// Section 12.18: storm handling (thread half). A pin with more than 50 events within one second is switched to polling; it is detected
// by interrupt again after two minutes (the reference driver's interval).
class HotplugStormTracker {
 public:
  static constexpr uint32_t kThreshold = 50;
  static constexpr uint64_t kWindowUs = 1000000;
  static constexpr uint64_t kReenableUs = 120000000;

  // Counts the events of `pins` (HotplugPin bits) at `now_us`. Returns the pins that crossed the threshold with this call (they are
  // now in storm state until reenable_due() hands them back).
  [[nodiscard]] uint16_t account(uint16_t pins, uint64_t now_us);
  // Pins whose storm state is over at `now_us`; they leave the storm state.
  [[nodiscard]] uint16_t reenable_due(uint64_t now_us);
  uint16_t storming() const { return storming_; }

 private:
  struct PinState {
    uint64_t window_start = 0;
    uint64_t storm_since = 0;
    uint32_t count = 0;
  };
  PinState pins_[kHotplugPins] = {};
  uint16_t storming_ = 0;
};

// Section 12.18 on top of DisplayInterrupts: feeds the collected hotplug events through the storm tracker and switches stormed pins to
// polling (off in set_hotplug_pins) and back.
struct HotplugReport {
  uint16_t long_pins = 0;        // pins to re-detect (connect/disconnect)
  uint16_t short_pins = 0;       // DisplayPort IRQ_HPD to service
  uint16_t stormed = 0;          // pins switched to polling by this call
  uint16_t poll = 0;             // every pin currently polled (storm)
};
[[nodiscard]] DisplayStatus process_hotplug(DisplayInterrupts& interrupts, HotplugStormTracker& storms, const DisplayEvents& events,
                                            uint16_t wanted_pins, uint64_t now_us, HotplugReport* report);

}  // namespace hardware::intel_display_legacy
