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

// The display's interrupts (docs/Hardware/Intel/DisplaySkylakeAndLater.md 14.1, 14.2, the hot-plug part of 14.3, the underrun
// reporting of 15.6):
//
//   fast half  handle(): the top-level protocol of the version (GEN8_MASTER_IRQ; GEN11_GFX_MSTR_IRQ with GEN11_DISPLAY_INT_CTL and
//              GU_MISC; DG1_MSTR_TILE_INTR above it on discrete parts), the GT units through IGtInterrupts, then the display groups in
//              the order DE_MISC, DE_HPD, DE_PORT, pipes, DE_PCH (with the PICA dance on 14+): each IIR read and written back, the
//              second-level sources (PIPEDMC_INTERRUPT, TRANS_PSR_IIR, the hot-plug control registers, DSI TE) read and cleared. Only
//              register accesses and atomics: what happened is OR-ed into pending words. Returns false when the interrupt was not ours.
//   thread     process(): takes the pending words and calls IDisplayInterruptSink; masks a pipe's underrun reporting after its first
//   half       underrun (15.6), reads the version 35 underrun debug registers, runs the hot-plug storm filter.
//   masks      reset and postinstall of every group (14.1), pipe groups around their power well (with Wa_22021048059), vblank on demand,
//              underrun reporting, the asynchronous flip-done bit, the hot-plug pins. One mutex (thread side only).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// The four registers of a leaf group.
struct IrqGroup {
  uint32_t isr, imr, iir, ier;
};
[[nodiscard]] constexpr IrqGroup irq_group_at(uint32_t isr) { return IrqGroup{isr, isr + 4, isr + 8, isr + 12}; }
inline constexpr IrqGroup kIrqDePort = irq_group_at(0x44440), kIrqDeMisc = irq_group_at(0x44460), kIrqDeHpd = irq_group_at(0x44470);
inline constexpr IrqGroup kIrqPica = irq_group_at(0x16FE50), kIrqSde = irq_group_at(0xC4000), kIrqGuMisc = irq_group_at(0x444F0);
[[nodiscard]] constexpr IrqGroup irq_de_pipe(uint32_t pipe) { return irq_group_at(0x44400 + 0x10 * pipe); }

// GEN8_DE_PIPE_* bits (14.2).
namespace pipe_irq {
inline constexpr uint32_t kVblank = 1u << 0, kVsync = 1u << 1, kScanLine = 1u << 2, kPlane1FlipDone = 1u << 3;
inline constexpr uint32_t kCursorFault = 1u << 11, kDsb0 = 1u << 13, kDsbAll = 7u << 13, kUndelayedVblank = 1u << 19;
inline constexpr uint32_t kPlaneAtsFault = 1u << 18, kPipeDmcAtsFault = 1u << 24, kPipeDmcFault = 1u << 25, kPipeDmc = 1u << 26;
inline constexpr uint32_t kCrcDone = 1u << 28, kCrcError = 1u << 29, kFifoUnderrun = 1u << 31;
}  // namespace pipe_irq

// The fault bits a version enables for a pipe (cursor, planes, pipe DMC, ATS).
[[nodiscard]] uint32_t pipe_fault_mask(const DisplayInfo& info, uint8_t pipe);
// The always-unmasked pipe bits (faults, CRC done, DSB, pipe DMC) and the enabled ones (those plus vblank, underrun, plane 1 flip done).
[[nodiscard]] uint32_t pipe_irq_unmasked(const DisplayInfo& info, uint8_t pipe);
[[nodiscard]] uint32_t pipe_irq_enabled(const DisplayInfo& info, uint8_t pipe);
// DE_PORT AUX-done bits of a version (none on 20+) and the AUX channel of one of them (A 0, B 1, C 2, D/USBC1 3, ...; 0xFF: not AUX).
[[nodiscard]] uint32_t de_port_aux_mask(const DisplayInfo& info);
[[nodiscard]] uint8_t de_port_aux_channel(const DisplayInfo& info, uint32_t bit);
// DE_MISC bits of a version.
[[nodiscard]] uint32_t de_misc_mask(const DisplayInfo& info);
// The GMBUS bit of the south display (0 without one).
[[nodiscard]] uint32_t sde_gmbus_bit(PchType pch);

// What the thread half reports. Called from process(), never from the fast routine.
struct UnderrunDebug {
  bool present = false;            // version 35: the debug registers were read
  uint32_t dbg1 = 0, dbg2 = 0;     // UNDERRUN_DBG1/2 as read
  bool package_c_blocking = false; // GEN12_DCPR_STATUS_1 bit 21
};
class IDisplayInterruptSink {
 public:
  virtual void vblank(uint8_t pipe) = 0;                            // also a DSI command-mode TE
  virtual void flip_done(uint8_t pipe) = 0;                         // plane 1 asynchronous flip
  virtual void dsb_done(uint8_t pipe, uint8_t dsb) = 0;
  virtual void crc(uint8_t pipe, bool error) = 0;
  virtual void fifo_underrun(uint8_t pipe, const UnderrunDebug& debug) = 0;   // reporting is masked for the pipe from now on
  virtual void plane_fault(uint8_t pipe, uint32_t fault_bits) = 0;            // a driver bug: report with the live surface address
  virtual void pipe_dmc(uint8_t pipe, uint32_t interrupt, uint8_t vector) = 0;  // PIPEDMC_INTERRUPT (20+) and PIPEDMC_STATUS vector
  virtual void aux_done(uint32_t aux_channels) = 0;                 // bit per AUX channel
  virtual void gmbus() = 0;
  virtual void psr(uint8_t transcoder, uint32_t iir) = 0;           // TRANS_PSR_IIR / EDP_PSR_IIR (transcoder kTranscoderEdp)
  virtual void opregion_request() = 0;                              // GSE: OpRegion ASLE (8.6)
  virtual void pm_demand(bool timeout) = 0;                         // response (or its time-out error, treated as a response)
  virtual void register_timeout(uint32_t offset) = 0;
  virtual void dbuf_overlap() = 0;
  // Hot-plug after the storm filter: the pins to detect (long: connect/disconnect, short: sink IRQ) and the pins just disabled.
  virtual void hotplug(uint32_t long_pins, uint32_t short_pins, uint32_t storm_pins) = 0;

 protected:
  ~IDisplayInterruptSink() = default;
};

// The GT side of the shared top-level register (the family units). Called from the fast routine with the pending level bits.
class IGtInterrupts {
 public:
  virtual void service(uint32_t master_bits) = 0;

 protected:
  ~IGtInterrupts() = default;
};

// The CMTG vblank bits of the DE port group (12.12: unmasked while a CMTG runs, DE port bits 14 for CMTG A and 17 for CMTG B).
class ICmtgVblankMask {
 public:
  virtual void set_cmtg_vblank(uint8_t cmtg, bool unmasked) = 0;

 protected:
  ICmtgVblankMask() = default;
  ~ICmtgVblankMask() = default;
};

struct InterruptConfig {
  bool dsi_te = false;       // versions 11-13: the VBT describes a DSI command-mode panel (unmask DSI0/DSI1 TE)
};

class IntelDisplaySklInterrupts final : public ICmtgVblankMask {
 public:
  static constexpr uint32_t kGen8MasterIrq = 0x44200, kGen11DisplayIntCtl = 0x44200, kGen11GfxMstrIrq = 0x190010, kDg1MstrTileIntr = 0x190008;
  static constexpr uint32_t kMasterEnable = 1u << 31, kGfxDisplay = 1u << 16, kGfxGuMisc = 1u << 29, kGuMiscGse = 1u << 27;
  static constexpr uint32_t kDisplayPch = 1u << 23, kDisplayMisc = 1u << 22, kDisplayHpd = 1u << 21, kDisplayPort = 1u << 20;
  static constexpr uint32_t kSdePicaCascade = 1u << 31;
  static constexpr uint32_t kClkgateDisDssdsc = 0x46548, kDssPipeGatingAll = (1u << 25) | (1u << 27) | (1u << 29) | (1u << 31);
  static constexpr uint32_t kRmTimeoutCapture = 0x420E0, kDcprStatus1 = 0x46440, kDcprPkgCBlocking = 1u << 21;
  static constexpr uint32_t kDsiTe0 = 1u << 23, kDsiTe1 = 1u << 24, kDsiTeEvent = 1u << 31;

  IntelDisplaySklInterrupts(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch, IntelDisplaySklHotplug& hotplug,
                            IDisplayInterruptSink& sink, IGtInterrupts* gt = nullptr);

  // ---- masks (thread side)
  // 14.1 reset of every group: the pipes of `powered_pipes` only (the others lost their state with their well). Top level off.
  void reset(uint8_t powered_pipes);
  // 14.1 postinstall steps 1-8 for the pipes whose wells are on.
  void postinstall(uint8_t powered_pipes, const InterruptConfig& config);
  // A pipe well came on (IPowerWellHooks::pipe_interrupts_restore) / goes off (pipe_interrupts_reset), Wa_22021048059 around them.
  void pipe_power_on(uint8_t pipes);
  void pipe_power_off(uint8_t pipes);
  // Vblank on demand: counted; unmasked while anyone holds it.
  void vblank_get(uint8_t pipe);
  void vblank_put(uint8_t pipe);
  // 15.6: reporting on (after a mode set: clears the version 35 debug registers first) or off.
  void set_underrun_reporting(uint8_t pipe, bool enabled);
  [[nodiscard]] bool underrun_reporting(uint8_t pipe) const;
  // The plane 1 flip-done bit while asynchronous flips are used.
  void set_flip_done(uint8_t pipe, bool enabled);
  // ICmtgVblankMask: opens or closes the DE port IMR bit of CMTG `cmtg` (0 or 1); kept across postinstall. The IER bit stays clear
  // (12.12 names the mask only; the event is not delivered).
  void set_cmtg_vblank(uint8_t cmtg, bool unmasked) override;
  // Hot-plug: enables detection for `pins` (14.3.2) and opens their interrupt masks; MST ports' pins for the storm filter.
  void enable_hotplug(uint32_t pins, uint32_t bxt_invert = 0);
  void set_mst_pins(uint32_t pins) { mst_pins_ = pins; }
  // The IMR value the object keeps for a pipe (tests, read-out).
  [[nodiscard]] uint32_t pipe_imr(uint8_t pipe) const;
  uint8_t powered_pipes() const { return powered_; }

  // ---- fast half
  [[nodiscard]] bool handle();
  // ---- thread half: delivers what handle() collected; `now_us` drives the hot-plug storm filter. Returns whether anything was pending.
  bool process(uint64_t now_us);

  // How often an IIR read 0 although its parent bit was set, and how often postinstall found an IIR not clear.
  uint32_t spurious() const { return __atomic_load_n(&spurious_, __ATOMIC_RELAXED); }
  uint32_t unclean_iir() const { return unclean_iir_; }

 private:
  void reset_group(const IrqGroup& group);
  void init_group(const IrqGroup& group, uint32_t imr, uint32_t ier);
  void write_pipe_imr_locked(uint8_t pipe);
  void update_hotplug_masks_locked();
  [[nodiscard]] uint32_t de_port_unmask_locked() const;
  void service_display(uint32_t level);
  void service_misc();
  void service_hpd();
  void service_port();
  void service_pipe(uint8_t pipe);
  void service_pch();
  void dsi_te(uint8_t dsi_port);
  void read_underrun_debug(uint8_t pipe, UnderrunDebug* out, bool report);

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  PchType pch_;
  IntelDisplaySklHotplug& hotplug_;
  IDisplayInterruptSink& sink_;
  IGtInterrupts* gt_;
  kernel::Mutex mutex_;
  uint8_t powered_ = 0;
  uint32_t vblank_refs_[4] = {};
  bool underrun_on_[4] = {};
  bool flip_done_on_[4] = {};
  uint32_t hotplug_pins_ = 0;
  uint32_t mst_pins_ = 0;
  uint32_t cmtg_unmask_ = 0;
  uint32_t unclean_iir_ = 0;
  InterruptConfig config_;

  // Written by the fast routine (atomic OR), taken by process() (atomic exchange).
  struct Pending {
    uint32_t pipe_iir[4];
    uint32_t pipedmc[4];
    uint32_t pipedmc_vector[4];
    uint32_t te_pipes;
    uint32_t aux;
    uint32_t misc;
    uint32_t gmbus;
    uint32_t gse;
    uint32_t rm_offset;
    uint32_t psr[8];
    uint32_t hpd_long, hpd_short;
  };
  Pending pending_ = {};
  uint32_t spurious_ = 0;
};

}  // namespace hardware::intel_display_skl
