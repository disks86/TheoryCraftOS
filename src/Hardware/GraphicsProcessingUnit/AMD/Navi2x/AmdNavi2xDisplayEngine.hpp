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

// The display engine of the discrete GC 10.3 chips (Navi 21 / 22: DCN 3.0.0, Navi 23: 3.0.2, Navi 24: 3.0.3; Navi2x.md 12), brought up
// through the DisplayCore unit (written against DisplayCore.md):
//
//   - identity and registers: the DCN version from the discovery table's DCE_HWIP entry, DisplayCore's default segment bases for it with
//     the bases the table lists in their place, DisplayCore's register table and resource counts of the version;
//   - the DMCUB (8.1): the file the PSP loaded (Navi2x.md 8: sienna_cichlid / navy_flounder / dimgrey_cavefish / beige_goby_dmcub.bin)
//     parsed, its windows laid out in the caller's buffer (VRAM, CPU-mapped), the VBIOS copied to window 3, then DisplayCore's reset,
//     window and mailbox programming and the wait for the boot status, all before 7.2 step 5 as 7.2 requires;
//   - the bring-up of 7.2 steps 1 to 15 with this unit's hooks: step 1 reads DISPCLK and DPPCLK from DENTIST with the VBIOS VCO (15.1);
//     step 9 has no start-up registers (12.11 programs the endpoints per stream); step 14 asks the SMU's display mailbox (15.1: DCN 3.0
//     dGPU) for the lowest memory-clock DPM level, fills the Sienna Cichlid WatermarksExternal_t (FirmwarePspSmu.TablesSmu9to12.md) in the
//     caller's buffer and hands it to the PMFW (SetDalDramAddrHigh / Low, TransferTableDram2Smu with TABLE_WATERMARKS = 1);
//   - after the bring-up each HPD pin of a link is enabled with its connector's debounce (12.15) and its interrupts armed (step 15), the
//     DP links also with the short-pulse interrupt;
//   - interrupts (IH client DCE 0x04, 14): the sources this engine enables (display_irq_sources) for the IH source table, decoding and
//     acknowledgement of each entry, and the vblank (VUPDATE_NO_LOCK) per OTG;
//   - suspend and resume (15.6, and Navi2x.md 15.7: the display is suspended in phase 1 for S3 and S0ix alike): every interrupt this engine
//     enabled is turned off, the HPD pins disabled and the DMCUB stopped and held in reset; resume repeats the start (section 7) with the
//     same setup.
//
// The APUs' display (DCN 3.0.1, 3.1.x) uses the APU display mailbox and another watermark table: refused here (NotSupported, status file).
//
// Threads: start(), stop(), suspend() and resume() come from the device's start / stop path, one at a time; handle_interrupt() runs on the
// interrupt thread between a start() that returned Ok and the next stop() / suspend(). DisplayCore keeps no state in the pieces the two
// share, so they meet only on registers each owns (HPD and OTG interrupt registers), and `running_` is published with release
// ordering.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClockRequests.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

struct DisplayIdentity {
  amd_display::AmdDisplayIdentity identity;
  amd_display::AmdDisplaySegmentBases segments;
  amd_display::AmdDisplayResources resources;
};
// The display of the chip: NotSupported when the table lists no DCN block, the chip is an APU, or the version is not DCN 3.0.0 / 3.0.2 /
// 3.0.3.
[[nodiscard]] amd_display::AmdDisplayStatus display_identity(const Navi2xIdentity& id, uint16_t pci_device, uint8_t internal_revision,
                                                             DisplayIdentity* out);

// The IH sources (client DCE 0x04) of `otgs` OTGs' VUPDATE_NO_LOCK and the `hpds` HPD and HPD RX lines (DCN 3.0 has no DMCUB outbox source), each once,
// in ascending order.
inline constexpr uint32_t kMaxDisplayIrqSources = 32;
struct DisplayIrqSources {
  uint32_t count = 0;
  uint8_t source[kMaxDisplayIrqSources] = {};
  ArrayView<const uint8_t> view() const { return ArrayView<const uint8_t>(source, count); }
};
[[nodiscard]] DisplayIrqSources display_irq_sources(amd_display::AmdDisplayVersion version, uint32_t otgs, uint32_t hpds);

// The Sienna Cichlid watermark-range table (WatermarksExternal_t, 128 bytes; WatermarkRow[WM_COUNT = 2][NUM_WM_RANGES = 4] of 12 bytes).
inline constexpr uint32_t kWatermarkTableBytes = 128;
inline constexpr uint32_t kWatermarkTableId = 1;   // TABLE_WATERMARKS (FirmwarePspSmu.SwsmuMaps.md, sienna_cichlid_ppt.c)
inline constexpr uint32_t kWatermarkSets = 4;
inline constexpr uint32_t kWatermarkClockDcefclk = 1;   // WM_DCEFCLK
enum class WatermarkKind : uint8_t { kClockRange = 0, kDummyPstate = 1, kMall = 2 };   // WATERMARKS_FLAGS_e
struct WatermarkSet {
  bool valid = false;
  WatermarkKind kind = WatermarkKind::kClockRange;
  uint16_t min_dcfclk_mhz = 0, max_dcfclk_mhz = 0, min_uclk_mhz = 0, max_uclk_mhz = 0;
};
// The sets the driver hands the PMFW at start-up (sets A, C and D; B is not used): every DCEFCLK, memory clocks from the lowest DPM
// level up. Taken from the reference (the documents give the layout, not the values: status file, open gaps).
void display_watermark_sets(uint16_t min_uclk_mhz, WatermarkSet (&out)[kWatermarkSets]);
// Fill the table (zeroed first; each valid set in row [WM_DCEFCLK][set] with WmSetting = set and Flags = its kind). False when `table`
// is shorter than kWatermarkTableBytes.
[[nodiscard]] bool write_watermark_table(const WatermarkSet (&sets)[kWatermarkSets], ByteView table);

// Makes the CPU's writes to VRAM through BAR 0 visible to the other agents (the HDP flush of 9.4). The engine calls it after it filled the
// watermark table and before the PMFW is told to read it (7.2 step 14).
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
  ConstByteView dmcub_file;               // the DMCUB file the PSP loaded (the same bytes)
  ConstByteView vbios;                    // the VBIOS image (DMCUB window 3)
  ByteView dmub_memory;                   // the DMCUB buffer: dmub_buffer_bytes() long, CPU view
  uint64_t dmub_gpu_address = 0;          // its MC address, 256-byte aligned
  uint32_t psp_version = 0;               // DMCUB_SCRATCH15 (8.1 step 7)
  ByteView watermark_table;               // kWatermarkTableBytes, GPU-visible for the SMU
  uint64_t watermark_gpu_address = 0;     // its MC address
  bool seamless_boot = false;             // keep the firmware's display (7.2 step 8)
  IDisplayWriteFlush* flush = nullptr;    // null: the table is in memory the PMFW sees without a flush (the tests' host memory)
};

// The DMCUB buffer size for a file and a VBIOS image (8.1 "Memory regions"). False when the file is refused or a size overflows.
[[nodiscard]] bool dmub_buffer_bytes(ConstByteView dmcub_file, uint32_t vbios_bytes, uint64_t* bytes);

// The step that failed (start()).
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
  uint32_t dispclk_did = 0, dispclk_khz = 0, dppclk_did = 0, dppclk_khz = 0;   // step 1
  uint16_t min_uclk_mhz = 0;                                                   // step 14
  uint32_t watermark_sets = 0;                                                 // bit per valid set sent
  uint32_t hpd_pins = 0;                                                       // pins enabled and armed
};

class AmdNavi2xDisplayEngine final : private amd_display::IAmdDisplayBringUpHooks {
 public:
  // `mmio` the register BAR (byte offsets), `vbios` the command tables (AmdNavi2xDisplayVbios); both outlive the engine.
  AmdNavi2xDisplayEngine(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayIdentity& identity,
                         amd_display::IAmdDisplayVbios& vbios);
  AmdNavi2xDisplayEngine(const AmdNavi2xDisplayEngine&) = delete;
  AmdNavi2xDisplayEngine& operator=(const AmdNavi2xDisplayEngine&) = delete;
  ~AmdNavi2xDisplayEngine() { stop(); }

  // The DMCUB, 7.2 steps 1 to 15 and the HPD pins. Stops at the first failure (the report names the step); then every interrupt is off,
  // the pins are disabled and the DMCUB is held in reset. The setup's views and pointers must stay valid until stop().
  [[nodiscard]] amd_display::AmdDisplayStatus start(const DisplayEngineSetup& setup, DisplayEngineReport* report);
  // Every interrupt this object enabled off, the HPD pins disabled, the DMCUB stopped (STOP_FW) and held in reset. Safe to repeat.
  void stop();
  // 15.6 / Navi2x.md 15.7 phase 1: the same as stop(), keeping the setup for resume().
  [[nodiscard]] amd_display::AmdDisplayStatus suspend();
  // Section 7 again with the setup of the last start(). NotSupported when nothing was started or the engine runs.
  [[nodiscard]] amd_display::AmdDisplayStatus resume(DisplayEngineReport* report);

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool suspended() const { return suspended_; }

  // One IH entry of client 0x04: decoded and acknowledged (HPD: re-armed; `connected` gets the sense). Empty when it is not a display
  // entry, the source is in no table, or the engine is not running.
  struct Event {
    amd_display::AmdDisplayIrq irq;
    bool connected = false;   // Hpd only
  };
  [[nodiscard]] Optional<Event> handle_interrupt(uint32_t client, uint32_t src_id, uint32_t ctx_id);
  // VUPDATE_NO_LOCK of one OTG on or off (the vblank of DCN). NotSupported when the engine is not running.
  [[nodiscard]] amd_display::AmdDisplayStatus set_vblank(uint32_t otg, bool enable);

  const amd_display::AmdDisplayIdentity& identity() const { return identity_; }
  const amd_display::AmdDisplayResources& resources() const { return resources_; }
  amd_display::AmdDisplayRegisterMap& registers() { return registers_; }
  amd_display::AmdDisplayDmub& dmub() { return dmub_; }

 private:
  // --- IAmdDisplayBringUpHooks
  amd_display::AmdDisplayStatus read_clocks() override;
  amd_display::AmdDisplayStatus init_audio() override;
  amd_display::AmdDisplayStatus send_watermark_ranges() override;
  amd_display::AmdDisplayStatus init_mall() override;

  [[nodiscard]] amd_display::AmdDisplayStatus run(DisplayEngineReport* report);
  [[nodiscard]] amd_display::AmdDisplayStatus start_dmub(DisplayEngineReport* report);
  [[nodiscard]] amd_display::AmdDisplayStatus enable_hpd(const DisplayLinks& links, DisplayEngineReport* report);
  void quiesce();

  amd_display::AmdDisplayIdentity identity_;
  amd_display::AmdDisplayResources resources_;
  amd_display::AmdDisplayRegisterMap registers_;
  amd_display::AmdDisplayBringUp bring_up_;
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
  uint32_t vblank_otgs_ = 0;                // OTGs whose VUPDATE_NO_LOCK this object enabled
  uint32_t hpd_pins_ = 0;                   // pins this object enabled
  uint32_t hpd_rx_pins_ = 0;                // ... and armed for the short pulse
  bool dmub_touched_ = false;               // start() reached the DMCUB (stop() holds it in reset again)
  bool suspended_ = false;
  bool running_ = false;
};

}  // namespace hardware::amd_navi2x
