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

// The display engine of Navi 10, 12 and 14 (DCN 2.0) and Cyan Skillfish (DCN 2.0.3), docs/Hardware/AMD/Navi1x.md section 12, brought up
// through the DisplayCore unit (DisplayCore.md 7.2, written against that document):
//
//   - identity and registers: the DCN version from the layout's DCN block (2.0.x: Dcn20; 2.0.3: Dcn201), the segment bases from the
//     layout (5.1: discovery, else DisplayCore's defaults for the version), DisplayCore's register table of the version;
//   - the bring-up of 7.2 steps 1 to 15 with this unit's hooks: step 1 reads DISPCLK from DENTIST (the DID and the VBIOS VCO, 15.1) and asks
//     the SMU for the clocks of 12 step 1 (memory levels and maximum sustainable clocks), which make the bounding box (12 steps 2 to 4);
//     step 9 has no start-up registers (12.11 programs the endpoints per stream); step 14 builds the watermark-range sets from that box and
//     sends Watermarks_t to the SMU. The VBIOS tables go through AmdNavi1xDisplayVbios, the link encoders and HPD pins come from its
//     display object table. The DMCU (Navi 12 only, 8.3) is initialised when its firmware is loaded, and left out when it is not
//     (navi12_dmcu.bin is a PSP front-door image this unit does not load: status file, open gaps);
//   - after the bring-up each HPD pin of a link is enabled with its connector's debounce (12.15) and its interrupts armed (step 15);
//   - interrupts (IH client DCE 0x04): the sources of every OTG's VUPDATE_NO_LOCK and the HPD lines (display_irq_sources) for the IH source
//     table, decoding and acknowledgement of each entry (HPD re-arms on the opposite polarity), and the vblank enable per OTG;
//   - power gating of the display pipes (Navi1x 15.3 has no display rows): DisplayCore's 7.2 step 7 releases the forced-on domains and
//     step 8 gates the unused pipes; nothing more at start.
//
// Threads: start() and stop() are called by the device's start/stop path; handle_interrupt() runs on the interrupt thread half and
// set_vblank() on a client's thread, from start() returning Ok until the IH ring stops, which is after stop(). handle_interrupt(),
// set_vblank() and stop() take one mutex, so an acknowledgement (a read-modify-write of the interrupt control register) or a vblank
// enable that checked running() just before stop() cannot land after stop() disabled the interrupt and turn it back on.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmcu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayVbios.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// The display's identity and segment bases for the chip. False (NotSupported) when the layout has no DCN block or its version is not 2.0.x.
struct DisplayIdentity {
  amd_display::AmdDisplayIdentity identity;
  amd_display::AmdDisplaySegmentBases segments;
};
[[nodiscard]] amd_display::AmdDisplayStatus display_identity(const ChipInfo& chip, const IpLayout& layout, uint16_t pci_device,
                                                             uint8_t internal_revision, DisplayIdentity* out);

// The IH sources (client DCE 0x04) of `otgs` OTGs' VUPDATE_NO_LOCK and of the HPD lines, each once, in ascending order. Empty for a
// version without the routes.
inline constexpr uint32_t kMaxDisplayIrqSources = 16;
struct DisplayIrqSources {
  uint32_t count = 0;
  uint8_t source[kMaxDisplayIrqSources] = {};
  ArrayView<const uint8_t> view() const { return ArrayView<const uint8_t>(source, count); }
};
[[nodiscard]] DisplayIrqSources display_irq_sources(amd_display::AmdDisplayVersion version, uint32_t otgs);

struct DisplayEngineSetup {
  const ChipInfo* chip = nullptr;
  uint32_t crystal_khz = 0;          // the DCCG reference (7.2 step 4): AmdNavi1xDisplayVbios::clocks()
  uint32_t dentist_vco_khz = 0;      // 15.1
  const DisplayLinks* links = nullptr;   // the board's link encoders (7.2 step 5) and HPD pins (step 15)
  IAmdNavi1xDisplaySmu* smu = nullptr;   // null: no SMU (12 step 1 falls back to the default states; step 14 is not possible)
  bool seamless_boot = false;        // keep the firmware's display (7.2 step 8)
};

// The step that failed (start()).
enum class DisplayStep : uint8_t { kNone, kSetup, kSmuClocks, kBoundingBox, kWatermarks, kBringUp, kHpd };
const char* display_step_name(DisplayStep step);

struct DisplayEngineReport {
  DisplayStep failed = DisplayStep::kNone;
  amd_display::AmdDisplayStatus status = amd_display::AmdDisplayStatus::Ok;
  amd_fw::SmuStatus smu_status = amd_fw::SmuStatus::Ok;   // the SMU answer that failed, if any
  amd_display::AmdDisplayBringUpReport bring_up;
  uint32_t dispclk_did = 0, dispclk_khz = 0;               // step 1
  bool smu_clocks = false;                                 // step 1 had the SMU's answers
  DisplayClockSource box_source = DisplayClockSource::kDefaults;
  uint32_t watermark_readers = 0;                          // step 14
  bool dmcu_running = false;                               // Navi 12: the DMCU was initialised
  bool dmcu_unloaded = false;                              // Navi 12: its firmware is not loaded (left out)
  uint32_t hpd_pins = 0;                                   // pins enabled and armed
};

// What the device's display step reached (DeviceFacts::display). kNone: the display runs.
enum class DisplayStartStep : uint8_t {
  kNone,
  kAbsent,        // the layout has no DCN 2.0 block (Cyan Skillfish's fixed layout) or the chip is an APU without a video BIOS image
  kNoVbios,       // a discrete chip without its video BIOS: no command tables for 7.2 steps 3 and 5
  kOutOfMemory,
  kVbios,         // AmdNavi1xDisplayVbios::open() failed (`vbios_error`)
  kLinks,         // the display object table could not be read (`vbios_error`)
  kEngine,        // AmdNavi1xDisplayEngine::start() failed (`engine`)
};
const char* display_start_step_name(DisplayStartStep step);
struct DisplayStart {
  DisplayStartStep step = DisplayStartStep::kAbsent;
  amd_atom::AtomError vbios_error = amd_atom::AtomError::None;
  uint32_t links = 0, skipped_paths = 0;
  VcoSource vco_source = VcoSource::kDefault;
  DisplayEngineReport engine;
};

class AmdNavi1xDisplayEngine final : private amd_display::IAmdDisplayBringUpHooks {
 public:
  AmdNavi1xDisplayEngine(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayIdentity& identity,
                         amd_display::IAmdDisplayVbios& vbios);
  AmdNavi1xDisplayEngine(const AmdNavi1xDisplayEngine&) = delete;
  AmdNavi1xDisplayEngine& operator=(const AmdNavi1xDisplayEngine&) = delete;

  // 7.2 steps 1 to 15 and the HPD pins. Stops at the first failure (the report names the step); interrupts stay off then.
  [[nodiscard]] amd_display::AmdDisplayStatus start(const DisplayEngineSetup& setup, DisplayEngineReport* report);
  // Every interrupt this object enabled is turned off and the HPD pins are disabled.
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }

  // One IH entry of client 0x04: decoded and acknowledged (HPD: re-armed; `connected` gets the sense). Empty when it is not a display
  // entry, the source is in no table, or the object is not running.
  struct Event {
    amd_display::AmdDisplayIrq irq;
    bool connected = false;   // Hpd only
  };
  [[nodiscard]] Optional<Event> handle_interrupt(uint32_t client, uint32_t src_id, uint32_t ctx_id);
  // VUPDATE_NO_LOCK of one OTG on or off (the vblank of DCN).
  [[nodiscard]] amd_display::AmdDisplayStatus set_vblank(uint32_t otg, bool enable);

  const amd_display::AmdDisplayIdentity& identity() const { return identity_; }
  const amd_display::AmdDisplayResources& resources() const { return resources_; }
  const Optional<DisplayBoundingBox>& bounding_box() const { return box_; }
  amd_display::AmdDisplayRegisterMap& registers() { return registers_; }

 private:
  // --- IAmdDisplayBringUpHooks
  amd_display::AmdDisplayStatus read_clocks() override;
  amd_display::AmdDisplayStatus init_audio() override;
  amd_display::AmdDisplayStatus send_watermark_ranges() override;
  amd_display::AmdDisplayStatus init_mall() override;

  [[nodiscard]] amd_display::AmdDisplayStatus enable_hpd(const DisplayLinks& links);
  [[nodiscard]] bool dmcu_loaded(bool* loaded);

  amd_display::AmdDisplayIdentity identity_;
  amd_display::AmdDisplayResources resources_;
  amd_display::AmdDisplayRegisterMap registers_;
  amd_display::AmdDisplayBringUp bring_up_;
  amd_display::AmdDisplayClocks clocks_;
  amd_display::AmdDisplayInterrupts interrupts_;
  amd_display::AmdDisplayHpd hpd_;
  amd_display::AmdDisplayDmcu dmcu_;
  // start()'s inputs and step 1's results for the hooks.
  const DisplayEngineSetup* setup_ = nullptr;
  DisplayEngineReport* report_ = nullptr;
  Optional<DisplayBoundingBox> box_;
  uint32_t vblank_otgs_ = 0;   // OTGs whose VUPDATE_NO_LOCK this object enabled
  bool running_ = false;       // published with release ordering: handle_interrupt() reads it on the interrupt thread
  kernel::Mutex interrupt_mutex_;   // handle_interrupt(), set_vblank() and stop() against each other
};

}  // namespace hardware::amd_navi1x
