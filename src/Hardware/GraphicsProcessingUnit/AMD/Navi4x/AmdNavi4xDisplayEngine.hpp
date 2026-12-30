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

// The DCN 4.0.1 display engine of Navi 44 / 48 (docs/Hardware/AMD/Navi4x.md section 12 and 18 step 7), brought up through the
// DisplayCore unit (written against DisplayCore.md):
//
//   - identity and registers: the DCN version from the discovery table's DCE entry (DCN 4.0.1 reports IP 4.1.0), DisplayCore's default
//     segment bases for it with the bases the table lists in their place, DisplayCore's register table and resource counts;
//   - the DMCUB (8.1): `amdgpu/dcn_4_0_1_dmcub.bin` parsed, its windows laid out in the caller's buffer, the VBIOS copied to window 3,
//     then DisplayCore's reset, the backdoor load of inst_const when the PSP did not load it (CW0 / CW1 then need the buffer in video
//     memory: frame-buffer offsets), window and mailbox programming and the wait for the boot status, all before 7.2 step 5;
//   - the bring-up of 7.2 steps 1 to 15, in the document's order, composed here from DisplayCore's step functions (the DCCG init,
//     the VGA release, the golden init, the DCHUB reference, power gating, the pipe reset, the DIO memories, clock gating, the arbiter
//     and the interrupts) because DisplayCore's own sequence stops at step 5 on DCN 4.0.1 (its link encoder has no DIG_BE_CLK_CNTL
//     programming: DisplayCore status file). Steps 5 and 6 are done here on the DCN 4.0.1 DIO registers of DisplayCore.RegistersDcn4x.md
//     (segment 2: DIG_BE_EN_CNTL.DIG_BE_ENABLE, DIG_BE_CLK_CNTL.DIG_BE_MODE, DIG_BE_CNTL.DIG_FE_SOURCE_SELECT, DP_DPHY_CNTL's FEC
//     status, DP_VID_STREAM_CNTL and DP_STEER_FIFO for the 12.9.2 blank). Step 1 reads DISPCLK and DPPCLK from DENTIST with the VBIOS VCO (15.1:
//     the SMU programs DENTIST on DCN 3.2 and later, the driver reads it); step 9 has no start-up registers (12.11 programs the endpoints
//     per stream); the DCN 3.2+ slot (MALL, SubVP, FAMS2) has nothing to configure while no stream is lit (FAMS2 is configured per mode
//     set, DisplayCore.Dml.md 9); step 14 fills the SMU 14 WatermarksExternal_t (Navi4x.SmuInterface.md: 112 bytes, WmSetting and Flags
//     per row) in the caller's GPU-visible buffer and hands it to the PMFW through the DCN 4.0.1 display mailbox (SetDalDramAddrHigh /
//     Low, TransferTableDram2Smu with TABLE_WATERMARKS = 2); step 15 enables the DMCUB outbox 1 interrupt;
//   - after the bring-up each HPD pin of a link is enabled with its connector's debounce (12.15) and its interrupts armed, the DP links
//     also with the short-pulse interrupt;
//   - interrupts (IH client DCE 0x04, 14): the sources this engine enables (display_irq_sources) for the IH source table, decoding and
//     acknowledgement of each entry, the outbox 1 notifications drained on its interrupt, and the vblank (VUPDATE_NO_LOCK) per OTG;
//   - suspend, resume and GPU reset (15.6): every interrupt this engine enabled off, the HPD pins disabled, the DMCUB stopped (STOP_FW) and
//     held in reset; resume repeats section 7 with the same setup (also after a GPU reset, which leaves DMCUB_SCRATCH0 at 0).
//
// Threads: start(), stop(), suspend() and resume() come from the device's start / stop path, one at a time. handle_interrupt() runs on the
// interrupt thread half and set_vblank() on a client's thread. Those two and the quiescing of stop() / suspend() take one mutex, so an
// acknowledgement or a vblank enable that saw the engine running cannot land after the interrupts were turned off.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClockRequests.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDisplayVbios.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi4x {

// Section 12 / DisplayCore.md 14: display interrupts arrive on IH client DCE.
inline constexpr uint32_t kDisplayIhClient = 0x04;

struct DisplayIdentity {
  amd_display::AmdDisplayIdentity identity;
  amd_display::AmdDisplaySegmentBases segments;
  amd_display::AmdDisplayResources resources;
};
// The display of the chip from the discovery table's DCE entry (`dce` null: the table lists none). NotSupported when there is no entry
// or its version is not DCN 4.0.1.
[[nodiscard]] amd_display::AmdDisplayStatus display_identity(const amd_core::IpEntry* dce, uint16_t pci_device, uint8_t internal_revision,
                                                             DisplayIdentity* out);
// DC_GPIO_HPD_A's absolute dword (segment 2 base + 0x28F5); 0 when the segment's base is unknown.
[[nodiscard]] uint32_t display_hpd_a_dword(const DisplayIdentity& identity);

// The IH sources (client DCE 0x04) of `otgs` OTGs' VUPDATE_NO_LOCK, the `hpds` HPD and HPD RX lines and the DMCUB outbox 1, each once,
// in ascending order.
inline constexpr uint32_t kMaxDisplayIrqSources = 16;
struct DisplayIrqSources {
  uint32_t count = 0;
  uint8_t source[kMaxDisplayIrqSources] = {};
  ArrayView<const uint8_t> view() const { return ArrayView<const uint8_t>(source, count); }
};
[[nodiscard]] DisplayIrqSources display_irq_sources(amd_display::AmdDisplayVersion version, uint32_t otgs, uint32_t hpds);

// 7.2 step 14 on SMU 14.0.2 / 14.0.3 (Navi4x.SmuInterface.md): WatermarksExternal_t, 112 bytes; Watermarks_t at 0 holds
// WatermarkRowGeneric_t[NUM_WM_RANGES = 4] of 4 bytes {WmSetting, Flags, Padding[2]}. The rows the driver fills are set A (row 0, a
// clock range) and set 1A (row 2, the dummy p-state); rows 1 and 3 stay unused (status file: from the reference, a fact).
inline constexpr uint32_t kWatermarkTableBytes = 112;
inline constexpr uint32_t kWatermarkTableId = 2;   // TABLE_WATERMARKS (Navi4x.SmuInterface.md)
inline constexpr uint32_t kWatermarkRows = 4;
enum class WatermarkKind : uint8_t { kClockRange = 0, kDummyPstate = 1, kMall = 2 };   // WATERMARKS_FLAGS_e
// Fill the table (zeroed first). False when `table` is shorter than kWatermarkTableBytes. `rows` gets a bit per row filled.
[[nodiscard]] bool write_watermark_table(ByteView table, uint32_t* rows);

// Makes the CPU's writes to video memory visible to the other agents (the HDP flush of 6.5). The engine calls it after it filled the
// watermark table and before the PMFW is told to read it.
class IDisplayWriteFlush {
 public:
  virtual void flush_cpu_writes() = 0;

 protected:
  constexpr IDisplayWriteFlush() = default;
  ~IDisplayWriteFlush() = default;
};

struct DisplayEngineSetup {
  uint32_t crystal_khz = 0;               // the DCCG reference (7.2 step 4): display_vbios_clocks()
  uint32_t dentist_vco_khz = 0;           // 15.1
  const DisplayLinks* links = nullptr;    // the board's links (7.2 step 5) and HPD pins (step 15)
  ConstByteView dmcub_file;               // amdgpu/dcn_4_0_1_dmcub.bin (the bytes the PSP loaded, when it did)
  ConstByteView vbios;                    // the VBIOS image (DMCUB window 3)
  ByteView dmub_memory;                   // the DMCUB buffer: dmub_buffer_bytes() long, CPU view
  uint64_t dmub_gpu_address = 0;          // its MC address, 256-byte aligned
  bool psp_loaded = true;                 // the PSP loaded and authenticated inst_const (8.1); false: the backdoor load of step 3
  bool dmub_in_vram = false;              // the buffer is in video memory (a backdoor load needs it: CW0 / CW1 are frame-buffer offsets)
  uint64_t fb_base = 0, fb_offset = 0;    // step 3's translation: MC address - fb_base + fb_offset
  uint32_t psp_version = 0;               // DMCUB_SCRATCH15 (8.1 step 7)
  ByteView watermark_table;               // kWatermarkTableBytes, GPU-visible for the PMFW
  uint64_t watermark_gpu_address = 0;     // its MC address
  bool seamless_boot = false;             // keep the firmware's display (7.2 step 8)
  IDisplayWriteFlush* flush = nullptr;    // null: the table is in memory the PMFW sees without a flush (system memory)
};

// The DMCUB buffer size for a file and a VBIOS image (8.1 "Memory regions"). False when the file is refused or a size overflows.
[[nodiscard]] bool dmub_buffer_bytes(ConstByteView dmcub_file, uint32_t vbios_bytes, uint64_t* bytes);

// The step that failed (start(), resume()).
enum class DisplayStep : uint8_t { kNone, kSetup, kFirmware, kDmub, kBringUp, kHpd, kNotRunning };
const char* display_step_name(DisplayStep step);

struct DisplayEngineReport {
  DisplayStep failed = DisplayStep::kNone;
  amd_display::AmdDisplayStatus status = amd_display::AmdDisplayStatus::Ok;
  amd_display::DmubStatus dmub = amd_display::DmubStatus::Ok;        // the DMCUB answer that failed, if any
  amd_display::ClockStatus clock = amd_display::ClockStatus::Ok;     // the clock or SMU answer that failed, if any
  amd_display::AmdDisplayDmubImageError image = amd_display::AmdDisplayDmubImageError::Ok;
  amd_display::AmdDisplayBringUpReport bring_up;
  uint32_t dmub_boot_status = 0;
  bool dmub_backdoor = false;                                                  // inst_const was copied by the driver
  bool watermarks_sent = false;                                                // step 14 reached the PMFW
  uint32_t dispclk_did = 0, dispclk_khz = 0, dppclk_did = 0, dppclk_khz = 0;   // step 1
  uint32_t watermark_rows = 0;                                                 // step 14: bit per row sent
  uint32_t hpd_pins = 0;                                                       // pins enabled and armed
  bool outbox = false;                                                         // step 15: the outbox 1 interrupt is on
};

class AmdNavi4xDisplayEngine final {
 public:
  // `mmio` the register BAR (byte offsets), `vbios` the command tables (AmdNavi4xDisplayVbios); both outlive the engine.
  AmdNavi4xDisplayEngine(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayIdentity& identity,
                         amd_display::IAmdDisplayVbios& vbios);
  AmdNavi4xDisplayEngine(const AmdNavi4xDisplayEngine&) = delete;
  AmdNavi4xDisplayEngine& operator=(const AmdNavi4xDisplayEngine&) = delete;
  ~AmdNavi4xDisplayEngine() { stop(); }

  // The DMCUB, 7.2 steps 1 to 15 and the HPD pins. Stops at the first failure (the report names the step); then every interrupt is off,
  // the pins are disabled and the DMCUB is held in reset. The setup's views and pointers must stay valid until stop().
  [[nodiscard]] amd_display::AmdDisplayStatus start(const DisplayEngineSetup& setup, DisplayEngineReport* report);
  // Every interrupt this object enabled off, the HPD pins disabled, the DMCUB stopped (STOP_FW) and held in reset. Safe to repeat.
  void stop();
  // 15.6: the same as stop(), keeping the setup for resume(). NotSupported when the engine does not run.
  [[nodiscard]] amd_display::AmdDisplayStatus suspend();
  // Section 7 again with the setup of the last start() (after a suspend, or after a GPU reset that took the DMCUB with it). NotSupported
  // when nothing was started or the engine runs.
  [[nodiscard]] amd_display::AmdDisplayStatus resume(DisplayEngineReport* report);

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool suspended() const { return suspended_; }

  // One IH entry of client 0x04: decoded and acknowledged (HPD: re-armed, `connected` gets the sense; outbox 1: the notifications read
  // and counted). Empty when it is not a display entry, the source is in no table, or the engine is not running.
  struct Event {
    amd_display::AmdDisplayIrq irq;
    bool connected = false;          // Hpd only
    uint32_t notifications = 0;      // DmcubOutbox1: notifications taken
    uint32_t hpd_notifications = 0;  // ... of them DP HPD notifications (the firmware's own hot-plug report)
  };
  [[nodiscard]] Optional<Event> handle_interrupt(uint32_t client, uint32_t src_id, uint32_t ctx_id);
  // VUPDATE_NO_LOCK of one OTG on or off (the vblank of DCN). NotSupported when the engine is not running.
  [[nodiscard]] amd_display::AmdDisplayStatus set_vblank(uint32_t otg, bool enable);

  const amd_display::AmdDisplayIdentity& identity() const { return identity_; }
  const amd_display::AmdDisplayResources& resources() const { return resources_; }
  amd_display::AmdDisplayRegisterMap& registers() { return registers_; }
  amd_display::AmdDisplayDmub& dmub() { return dmub_; }
  uint64_t outbox_notifications() const { return __atomic_load_n(&outbox_notifications_, __ATOMIC_RELAXED); }

 private:
  // 7.2 steps 1 to 15 (see the file comment).
  [[nodiscard]] amd_display::AmdDisplayStatus bring_up(DisplayEngineReport* report);
  [[nodiscard]] amd_display::AmdDisplayStatus read_clocks();
  [[nodiscard]] amd_display::AmdDisplayStatus send_watermark_ranges();
  // Step 5: the DIGs the firmware left on (and their FEC), then the VBIOS transmitter INIT of each link.
  [[nodiscard]] amd_display::AmdDisplayStatus init_link_encoders(amd_display::AmdDisplayBringUpReport* report);
  // Step 6: the DP stream encoders feeding a DIG left on in DP mode, blanked (12.9.2).
  [[nodiscard]] amd_display::AmdDisplayStatus blank_dp_streams(amd_display::AmdDisplayBringUpReport* report);
  [[nodiscard]] amd_display::AmdDisplayStatus dp_blank(uint32_t stream_encoder);
  // The byte offset of a DIO register (segment 2) of instance `n`; false when the segment base is unknown.
  [[nodiscard]] bool dio_offset(uint32_t dword, uint32_t n, uint64_t* out) const;

  [[nodiscard]] amd_display::AmdDisplayStatus run(DisplayEngineReport* report);
  [[nodiscard]] amd_display::AmdDisplayStatus start_dmub(DisplayEngineReport* report);
  [[nodiscard]] amd_display::AmdDisplayStatus enable_hpd(const DisplayLinks& links, DisplayEngineReport* report);
  void quiesce();
  [[nodiscard]] uint32_t drain_outbox(uint32_t* hpd_notifications);

  amd_display::AmdDisplayIdentity identity_;
  amd_display::AmdDisplayResources resources_;
  amd_display::AmdDisplayRegisterMap registers_;
  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  amd_display::IAmdDisplayVbios& vbios_;
  amd_display::AmdDisplayBringUp bring_up_;
  amd_display::AmdDisplayInit init_;
  amd_display::AmdDisplayHubbub hubbub_;
  amd_display::AmdDisplayClocks clocks_;
  amd_display::AmdDisplayClockRequests smu_;
  amd_display::AmdDisplayInterrupts interrupts_;
  amd_display::AmdDisplayHpd hpd_;
  amd_display::AmdDisplayDmub dmub_;
  amd_display::AmdDisplayDmubImage image_;
  amd_display::AmdDisplayDmubLayout layout_;
  DisplayEngineSetup setup_;
  bool have_setup_ = false;
  DisplayEngineReport* report_ = nullptr;   // start()'s report for the hooks
  kernel::Mutex interrupt_mutex_;           // handle_interrupt(), set_vblank() and quiesce() against each other
  uint32_t vblank_otgs_ = 0;                // OTGs whose VUPDATE_NO_LOCK this object enabled (under interrupt_mutex_)
  uint32_t hpd_pins_ = 0;                   // pins this object enabled
  uint32_t hpd_rx_pins_ = 0;                // ... and armed for the short pulse
  bool outbox_ = false;                     // the outbox 1 interrupt is on
  bool dmub_touched_ = false;               // start() reached the DMCUB (stop() holds it in reset again)
  bool suspended_ = false;
  bool running_ = false;                    // published with release ordering
  uint64_t outbox_notifications_ = 0;
};

}  // namespace hardware::amd_navi4x
