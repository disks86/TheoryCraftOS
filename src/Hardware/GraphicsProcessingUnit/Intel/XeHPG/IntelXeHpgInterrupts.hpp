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

// The interrupts of the family (docs/Hardware/Intel/XeHPG.md section 14): the tile master path of 14.1 / 14.2 on top of the
// memory-and-submission unit's gen 11 engine interrupts (IntelMemInterrupts: per-class enables, per-instance masks, the selector /
// identity handshake, RING_IMR), plus what this family adds:
//
//  - the tile master DG1_MSTR_TILE_INTR (0x190008), which every part of the family uses (14.1 step 5), and GFX_MSTR_IRQ (0x190010) read
//    and written back to clear it in the handler (14.2 step 2, with all-ones meaning "device not reachable");
//  - the GuC enable and the split GuC mask (14.1 step 3: primary GuC bits 31:16, media GuC bits 15:0, read-modify-write);
//  - the PCU and GU_MISC IMR/IIR/IER blocks (reset; GU_MISC bit 27 GSE unmasked when the ACPI opregion is used, 14.1 step 4);
//  - the hardware error reporting of the discrete parts (14.3): GFX_MSTR_IRQ bits 26 to 28, the DEV_ERR_STAT register of each severity,
//    the CSC firmware failure ("survivability"), and the errors latched before the driver loaded, collected in reset().
//
// Split: top_half() is the interrupt routine (raw register accesses only, no lock, no wait: 14.2 steps 1 and 2), service() the thread
// half (steps 3 to 7: it waits up to 100 us per identity and runs under the object's lock, which covers the shared selector / identity
// registers of steps 3a to 3c). The master stays disabled between the two.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

namespace irq {
inline constexpr uint32_t kTileMaster = 0x190008;          // DG1_MSTR_TILE_INTR
inline constexpr uint32_t kTileMasterEnable = 1u << 31;
inline constexpr uint32_t kTileBits = 0x7FFFFFFFu;          // bit t = tile t (this family has one: B4)
inline constexpr uint32_t kMasterControl = 0x190010;       // GFX_MSTR_IRQ
inline constexpr uint32_t kMasterDw0 = 1u << 0, kMasterDw1 = 1u << 1, kMasterDisplay = 1u << 16, kMasterGuMisc = 1u << 29;
inline constexpr uint32_t kMasterErrorShift = 26;          // bit 26 + severity
inline constexpr uint32_t kMasterErrors = 7u << kMasterErrorShift;
inline constexpr uint32_t kGucEnable = 0x190038, kGucMask = 0x1900e8;
inline constexpr uint16_t kGucToHost = 1u << 15;            // GuC event bit 15 (GuCHuC.md)
inline constexpr uint32_t kPcuIrq = 0x444e0, kGuMiscIrq = 0x444f0;   // + 4 IMR, + 8 IIR, + 12 IER
inline constexpr uint32_t kImr = 4, kIir = 8, kIer = 12;
inline constexpr uint32_t kGuMiscGse = 1u << 27;
// 14.3: DEV_ERR_STAT of each severity (0 correctable, 1 non-fatal, 2 fatal) and its source bits.
inline constexpr uint32_t kDevErrStat[3] = {0x10017c, 0x100178, 0x100174};
inline constexpr uint32_t kErrorGt = 1u << 0, kErrorSoc = 1u << 16, kErrorCsc = 1u << 17;
}  // namespace irq

enum class ErrorSeverity : uint8_t { Correctable = 0, NonFatal = 1, Fatal = 2 };

// What the hardware error registers said (14.3). The caller logs it: a correctable error as a warning, the others as errors.
struct XeHpgHardwareErrors {
  uint32_t source[3] = {};   // the DEV_ERR_STAT value of each severity that was reported (0 for a severity not reported or blank)
  uint8_t reported = 0;      // bit s: severity s had its GFX_MSTR_IRQ bit set
  uint8_t blank = 0;         // bit s: ... but its source register read 0 ("source register blank")
  bool csc_failed = false;   // source bit 17: the card's CSC firmware failed; the device cannot be used until it is reflashed

  bool any() const { return reported != 0; }
  // A source bit outside the three of 14.3 (GT, SoC, CSC): logged like the others, the document gives it no meaning.
  static constexpr uint32_t kKnownSources = irq::kErrorGt | irq::kErrorSoc | irq::kErrorCsc;
};

// 14.3 for one GFX_MSTR_IRQ value: for each of bits 26 to 28 that is set, reads that severity's DEV_ERR_STAT and writes the value back to
// clear it. Nothing on the integrated parts (Ok, nothing read). Dead when a source register reads all-ones; FirmwareFailed when bit 17 was
// set (the registers are cleared all the same); Ok otherwise. `bar0` is BAR 0 (these registers are outside the GT: no forcewake).
[[nodiscard]] XeHpgStatus handle_hardware_errors(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, uint32_t master,
                                                 XeHpgHardwareErrors* out);

// The display interrupt handler (the display unit's), run in 14.2 step 6 before the master is enabled again.
class IXeHpgDisplayInterrupt {
 public:
  virtual void handle_display_interrupt() = 0;

 protected:
  ~IXeHpgDisplayInterrupt() = default;
};

struct XeHpgInterruptOptions {
  bool execlists = false;       // direct execlist submission: engine events 0, 3, 8, 11 (with the GuC: event 0; 4 is the GuC's flush)
  bool guc = false;             // the primary GuC's event (bit 15) enabled and unmasked
  bool media_guc = false;       // the media GuC of Meteor Lake / Arrow Lake (identity class 4, instance 16)
  bool opregion = false;        // GU_MISC GSE (bit 27) for ASLE requests through the ACPI opregion
  uint16_t pm_events = 0;       // RPS events (intel_mem::kPm*); the GuC's SLPC needs none
  IXeHpgDisplayInterrupt* display = nullptr;   // null: report::display tells the caller to run it
};

struct XeHpgInterruptReport {
  intel_mem::InterruptReport gt;     // the engines and class 4 sources of both GTs
  XeHpgHardwareErrors errors;        // 14.3 (discrete parts)
  uint32_t master = 0;               // the GFX_MSTR_IRQ value the top half read
  uint32_t gu_misc = 0;              // the GU_MISC IIR value acknowledged (bit 27: GSE)
  bool display = false;              // bit 16 was set and no display handler was given
  bool display_handled = false;      // bit 16 was set and the display handler ran
};

enum class IrqClaim : uint8_t {
  NotOurs,       // no tile bit: the master is enabled again
  Pending,       // service() must run (the master stays disabled until it does)
  Unreachable,   // all-ones (PCIe downstream-port containment, a dead device): handled, the master stays disabled
};

class IntelXeHpgInterrupts {
 public:
  static constexpr uint64_t kIdentityTimeoutUs = intel_mem::IntelMemInterrupts::kIdentityTimeoutUs;

  // `primary` / `media` are the engine lists of the GTs (media null on DG2). `primary_uncore` reaches the interrupt registers (they are
  // not GT-relative) and the primary GT's engines; `media_uncore` the media GT's engines (required when `media` is given).
  IntelXeHpgInterrupts(const XeHpgIdentity& identity, const XeHpgEngineList& primary, const XeHpgEngineList* media,
                       intel_mem::IntelMemUncore& primary_uncore, intel_mem::IntelMemUncore* media_uncore, const XeHpgInterruptOptions& options);
  IntelXeHpgInterrupts(const IntelXeHpgInterrupts&) = delete;
  IntelXeHpgInterrupts& operator=(const IntelXeHpgInterrupts&) = delete;

  // The engines of both lists as IntelMemInterrupts names them (the GSC engine as EngineSet::gsc).
  static intel_mem::EngineSet engine_set(const XeHpgEngineList& primary, const XeHpgEngineList* media);

  // 14.1 step 1 (also suspend, 15.7 step 4): the tile master off, every enable 0 and every mask all-ones (IntelMemInterrupts), the PCU
  // and GU_MISC blocks masked, disabled and cleared, pending engine events drained, then the hardware errors latched before the driver
  // loaded collected (14.3) and GFX_MSTR_IRQ written back last. `latched` (may be null) gets those errors. BadArgument when a media
  // engine list was given without its uncore; Dead / NoWake from the device; FirmwareFailed when the CSC firmware failed (everything
  // above was still done).
  [[nodiscard]] XeHpgStatus reset(XeHpgHardwareErrors* latched = nullptr);
  // 14.1 steps 2 to 5: the engine enables and masks, the GuC enable and its half of the mask (read-modify-write), GU_MISC GSE, and the
  // tile master last. NotReady before a successful reset(); FirmwareFailed once the CSC firmware failed; Dead / NoWake.
  [[nodiscard]] XeHpgStatus enable();

  // 14.2 steps 1 and 2 (the interrupt routine): the tile master off, its tile bits written back, GFX_MSTR_IRQ read and written back.
  // `*master` gets the GFX_MSTR_IRQ value for service().
  IrqClaim top_half(uint32_t* master);
  // 14.2 steps 3 to 7 for what top_half() returned: the GT banks (selector, identity poll, write-back, DW write-back), the hardware
  // errors, GU_MISC, the display handler, and the tile master enabled again. Dead when the device stopped answering (the master is left
  // disabled); FirmwareFailed when the CSC firmware failed (the master is left disabled: the device cannot be used); Ok otherwise.
  [[nodiscard]] XeHpgStatus service(uint32_t master, XeHpgInterruptReport* report);

  // Someone waits on an engine: its user interrupt unmasked in RING_IMR while the count is above 0 (IntelMemInterrupts).
  [[nodiscard]] XeHpgStatus add_waiter(intel_mem::EngineClass engine_class, uint32_t instance);
  [[nodiscard]] XeHpgStatus remove_waiter(intel_mem::EngineClass engine_class, uint32_t instance);

  // The GuC event bits of 14.1 step 3 for one GuC (the primary one for GtKind::Primary), after enable(): the shared enable field and the
  // GuC's own half of the mask, read-modify-write. Unsupported for the media GuC on DG2.
  [[nodiscard]] XeHpgStatus set_guc_events(GtKind gt, uint16_t events);

  bool firmware_failed() const { return __atomic_load_n(&firmware_failed_, __ATOMIC_ACQUIRE); }
  // Counts of hardware errors by severity since construction (for the status and hwmon readers).
  uint32_t error_count(ErrorSeverity severity) const;
  intel_mem::IntelMemInterrupts& engines() { return engines_; }

 private:
  [[nodiscard]] XeHpgStatus clear_block(uint32_t base);
  void count_errors(const XeHpgHardwareErrors& errors);
  [[nodiscard]] XeHpgStatus write_guc_locked(GtKind gt, uint16_t events);

  XeHpgIdentity identity_;
  intel_mem::IntelMemUncore& uncore_;
  bool media_ok_;
  XeHpgInterruptOptions options_;
  intel_mem::IntelMemInterrupts engines_;
  kernel::Mutex mutex_;          // service(), the GuC enable/mask read-modify-writes, reset() and enable()
  uint16_t guc_events_[2] = {};  // the events of the primary and media GuC (the shared enable field is their union)
  bool reset_done_ = false;
  bool firmware_failed_ = false;
  uint32_t errors_[3] = {};
};

}  // namespace hardware::intel_xehpg
