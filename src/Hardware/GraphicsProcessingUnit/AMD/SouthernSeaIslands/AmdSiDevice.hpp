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

// One GFX6 / GFX7 GPU (docs/Hardware/AMD/SouthernSeaIslands.md), brought up in the order of sections 7.1 and 18:
//   1. identification and the bus resources (1, 4): the register BAR, the facts (revision, video memory, memory type, FB range), the
//      sensor probe (IGpuProbe) from here on;
//   the firmware files (8.1) before anything is written, so that a machine without them is left as the firmware set it up;
//   2. the posting decision of 7.1 step 2, the video BIOS (AmdSiVbios over the AtomBios unit: fetch, FirmwareInfo, scratch, interpreter),
//      the forced reset before init (15.6 step 4) and ASIC_Init when the card is not posted;
//   the video-memory window (BAR 0, or the APU carve-out) and on GFX7 the doorbell BAR;
//   the interrupt line (4, 14: an MSI through allocate_message_line(), else polling);
//   3 to 14. the engines (AmdSiEngines);
//   15.4 on Kaveri, Kabini and Mullins: DPM through the SMU (AmdSiKvDpm, Dpm.md section 6) from the video BIOS's IntegratedSystemInfo and
//   PowerPlay tables, then the PowerPlay performance state (the boot state when there is none);
//   15.4 on Bonaire and Hawaii: DPM through the SMC (AmdSiCiPower, Dpm.md 5.9) from the PowerPlay table (leakage-patched, 5.5), the
//   voltage objects, GPIO_Pin_LUT, the MC register table (5.6), the boot clocks and link, then the performance state. A DPM failure leaves
//   the GPU at the clocks the firmware set (dpm_status() says why), as the drivers do; it does not fail the device.
//   15.4 on the GFX6 discrete parts: DPM through the SMC (AmdSiSiPower, Dpm.md 1.3 / 4.8) from the PowerPlay table (leakage-patched, 4.9),
//   the voltage objects, the MC register table (4.10), the boot clocks and link, then the performance state; a failure as on GFX7.
// Without a firmware source (a platform with no file system) or with options.engines false the instance stays a probe. A chip with a
// display engine gets the display half of the MC stop (IAmdSiDisplayStop) from AmdSiDisplay over the DisplayCore register map, unless the
// caller gives its own; the display interrupts of 14.2 go to that AmdSiDisplay.
//
// Threads: start, stop, suspend and resume run in the host's thread. The line's fast routine only signals the engines' deferred work.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBandwidthClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiKvDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideoClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_si {

// What start() learned.
struct DeviceFacts {
  Identity identity;
  uint32_t internal_revision = 0;   // CC_DRM_ID_STRAPS bits 31:28
  uint32_t external_revision = 0;
  const char* product = nullptr;    // libdrm's name, or nullptr
  uint64_t vram_bytes = 0;
  uint32_t mc_seq_misc0 = 0;        // discrete cards only
  MemoryInfo memory;                // discrete cards only
  FbRange fb;
  uint32_t fb_location = 0;         // MC_VM_FB_LOCATION as read
  PostAction post = PostAction::None;
  FullResetMethod boot_reset = FullResetMethod::None;   // the reset run before init (PostAction::ResetAndPost)
  bool posted_by_driver = false;                        // ASIC_Init ran at start (or at the last resume)
};

// The CPU window onto video memory the device maps (BAR 0 has no size in IPciBus: status file).
inline constexpr uint64_t kVramWindowMaxBytes = 256ull << 20;
inline constexpr uint64_t kMsiAddressBase = 0xFEE00000ull;   // x86 message address; destination APIC ID in bits 19:12
inline constexpr uint64_t kMsiMaxDestination = 0xFF;

struct DeviceOptions {
  bool engines = true;                  // false: identification and the probe only
  bool interrupts = true;               // false: the IH is polled
  Optional<uint64_t> msi_destination;   // the APIC ID messages go to (default: core 0's)
  bool apple = false;                   // 7.1 step 2: the machine is an Apple one (the caller's knowledge)
  // 7.4 step 3, display half: the caller's own in place of the device's AmdSiDisplay (tests; a platform that owns the display).
  IAmdSiDisplayStop* display = nullptr;
  // ATRM, VFCT and the platform ROM (AtomBios.md 7.1.1): the platform's, when the caller has them.
  IAmdSiPlatformVbios* platform_vbios = nullptr;
  EngineOptions engine;
  bool dpm = true;                      // 15.4: DPM of every part (GFX6 discrete, GFX7 discrete, the APUs)
  int bapm = -1;                        // Dpm.md 6.1 radeon_bapm: -1 Kabini / Mullins only, 0 off, 1 on
  bool video = true;                    // 13.1: the UVD and VCE engines (AmdSiVideo); a failing engine does not fail the device
};

// 15.6: what recover() did.
enum class RecoveryStatus : uint8_t {
  NotRunning,   // no engines run (a probe, suspended, stopped): nothing was done
  NotHung,      // the status registers show no stuck block and the caller named none: nothing was done
  SoftReset,    // the soft reset and the initialisation after it brought the device back
  FullReset,    // the soft reset did not help; the full reset of 15.6 step 1 and the initialisation after it did
  Failed,       // the device is not running (status() says why)
};
const char* recovery_status_name(RecoveryStatus status);
struct RecoveryResult {
  RecoveryStatus status = RecoveryStatus::NotRunning;
  uint32_t hangs = 0;         // kHang*: the stuck blocks the registers showed, with the caller's
  SoftResetResult soft;       // the soft reset
  bool full_reset = false;    // the full reset ran
  FullResetMethod full = FullResetMethod::None;
  uint32_t hangs_after = 0;   // kHang*: what the registers showed after the last initialisation
};

class AmdSiDevice final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdSiDevice(const driver::DriverBindContext& context);
  ~AmdSiDevice() { stop(); }
  AmdSiDevice(const AmdSiDevice&) = delete;
  AmdSiDevice& operator=(const AmdSiDevice&) = delete;

  // Before start().
  void set_options(const DeviceOptions& options) { options_ = options; }

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override;

  const DeviceFacts& facts() const { return facts_; }
  AmdSiRegisterAccess* registers() { return access_ ? access_.get() : nullptr; }
  // The engines while they run (null for a probe).
  AmdSiEngines* engines() { return engines_ && engines_->running() ? engines_.get() : nullptr; }
  bool interrupt_attached() const { return line_attached_; }
  const AmdSiFirmware* firmware() const { return firmware_ ? firmware_.get() : nullptr; }
  // The video BIOS once the engine bring-up read it (null for a probe).
  AmdSiVbios* vbios() { return vbios_ && vbios_->loaded() ? vbios_.get() : nullptr; }
  // The device's display engine (null on Hainan, for a probe, and when the caller gave its own stop).
  AmdSiDisplay* display_engine() { return display_ ? display_.get() : nullptr; }
  // The audio endpoints of 12.2 (null without a usable display engine); every endpoint is off and unassigned after start and resume.
  AmdSiAudio* audio() { return audio_ ? audio_.get() : nullptr; }
  // The APUs' DPM while it runs (null otherwise), and what became of it ("off", "running", or why it did not start).
  AmdSiKvDpm* kv_dpm() { return kv_dpm_ && kv_dpm_->enabled() ? kv_dpm_.get() : nullptr; }
  // The GFX7 discrete parts' DPM while it runs (null otherwise).
  AmdSiCiPower* ci_power() { return ci_power_ && ci_power_->enabled() ? ci_power_.get() : nullptr; }
  // The GFX6 discrete parts' DPM while it runs (null otherwise).
  AmdSiSiPower* si_power() { return si_power_ && si_power_->enabled() ? si_power_.get() : nullptr; }
  const char* dpm_status() const { return dpm_status_; }
  // The UVD and VCE engines once the bring-up made them (null for a probe or with DeviceOptions::video off); their reports say whether
  // each one runs.
  AmdSiVideo* video() { return video_ ? video_.get() : nullptr; }
  // The INFO query's device (section 17, AmdCoreInfo.hpp) once the engines ran: the facts of the bring-up (identification, the GFX
  // configuration of 7.6, the memory sizes and what the kernel's own buffers hold, the VM layout of 9.1, the 15.5 timer inputs, the rings),
  // the video BIOS image and strings, and the running DPM's sensors. Refreshed after each resume (vram_lost counted) and marked not running
  // while suspended; null for a probe. Valid until stop().
  AmdSiInfo* info() { return info_ ? info_.get() : nullptr; }
  // 12.1: the clocks of watermarks A and B for the display bandwidth programme. With the APUs' DPM running, the adjusted state's engine
  // clocks and the boot UMA clock; with the discrete parts' DPM running (GFX6 or GFX7), the current state's first and last level; otherwise
  // (DPM off or failed) the current clocks, which are the video BIOS's default engine and memory clocks
  // ASIC_Init set. ZeroClock when neither is known (a probe).
  [[nodiscard]] BandwidthClockStatus watermark_clocks(WatermarkClocks* out);

  // 15.6 hang recovery, for the owner of the device (not concurrently with start / stop / suspend / resume), when a ring stopped moving
  // with work queued: the stuck blocks from the status registers (detect_hangs) plus `extra_hangs` (kHang*: what the registers cannot show,
  // a compute ring or the display that does not move). With none, nothing is done. Otherwise everything above the engines stops (audio,
  // DPM, video, the fast routine), the soft reset of those blocks runs, the engines stop and section 7 runs again from the golden
  // registers (the path of resume(), which posts the card when it lost its post). When the soft reset could not run, the initialisation
  // failed, or a block is still stuck after it, the full reset of 15.6 step 1 runs (DPM is off by then, so BACO is not available: the
  // configuration reset on the discrete parts, none on the APUs) and the initialisation again. Every outstanding fence fails; the kernel's
  // buffers are made again and the INFO device counts the lost video memory. Failed leaves the device stopped as after a failed resume.
  [[nodiscard]] RecoveryResult recover(uint32_t extra_hangs = 0);
  // Recoveries that found something to reset, since start().
  uint32_t recoveries() const { return recoveries_; }

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool fail_text(const char* first, const char* second);
  [[nodiscard]] bool read_facts();
  PostAction post_decision();
  [[nodiscard]] bool bring_up_vbios();
  [[nodiscard]] bool boot_reset();
  // 15.6 step 1: the full reset of this chip, PowerPlay running or not.
  FullResetMethod choose_full_reset(bool powerplay_active);
  // Runs it. False with the reason in *first / *second.
  [[nodiscard]] bool run_full_reset(FullResetMethod method, const char** first, const char** second);
  // What suspend() and recover() stop above the engines, then the engines' publication to the fast routine.
  void quiesce();
  uint32_t current_hangs();
  [[nodiscard]] bool post_card(const char* when);
  [[nodiscard]] bool start_engines();
  void start_dpm();
  void start_ci_dpm();
  void start_si_dpm();
  void stop_dpm();
  [[nodiscard]] bool publish_info();
  InfoFacts info_facts();
  IAmdSiDpmSensors* running_sensors();
  void start_video();
  void stop_video();
  void attach_interrupt();
  void detach_interrupt();
  void release();
  static bool on_interrupt(void* context);
  IAmdSiDisplayStop* display_stop() { return options_.display ? options_.display : display_ ? display_.get() : nullptr; }

  driver::DriverBindContext context_;
  DeviceOptions options_;
  const char* status_ = "not started";
  FixedString<64> name_;
  FixedString<96> status_text_;
  bool started_ = false;
  driver::MmioRegisterSpace mmio_storage_, vram_storage_, doorbell_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  driver::IRegisterSpace* vram_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  UniquePointer<AmdSiRegisterAccess> access_;
  UniquePointer<AmdSiSmc> smc_;
  UniquePointer<AmdSiFirmware> firmware_;
  UniquePointer<AmdSiVbios> vbios_;
  UniquePointer<AmdSiDisplay> display_;
  UniquePointer<AmdSiAudio> audio_;   // refers to display_: released first
  UniquePointer<AmdSiEngines> engines_;
  UniquePointer<AmdSiAtomClockDividers> dividers_;   // refers to vbios_
  UniquePointer<AmdSiKvDpm> kv_dpm_;                 // refers to smc_, access_ and dividers_: released first
  UniquePointer<AmdSiAtomCiPmBios> ci_bios_;         // refers to vbios_ and access_
  UniquePointer<AmdSiCiPower> ci_power_;             // refers to smc_, access_, ci_bios_ and dividers_: released first
  UniquePointer<AmdSiAtomSiPmBios> si_bios_;         // refers to vbios_ and access_
  UniquePointer<AmdSiSiPower> si_power_;             // refers to smc_, access_ and si_bios_: released first
  UniquePointer<AmdSiAtomClockDividers> video_dividers_;   // refers to vbios_
  UniquePointer<AmdSiVideoClocks> video_clocks_;           // refers to access_ and video_dividers_
  UniquePointer<AmdSiVideo> video_;                        // refers to engines_ (GART, gating) and video_clocks_: released before them
  UniquePointer<AmdSiInfo> info_;   // refers to access_, firmware_, vbios_ and the DPM objects: released first
  uint32_t vram_lost_ = 0;          // resumes and recoveries since start (each one lost video memory: 15.7, 15.6)
  uint32_t recoveries_ = 0;
  const char* dpm_status_ = "off";
  AmdSiEngines* engines_published_ = nullptr;   // what the fast routine sees (atomic)
  DeviceFacts facts_;
  Optional<PciMsi> msi_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
};

UniquePointer<driver::IDriverInstance> create_amd_si(const driver::DriverBindContext& context);
void register_amd_si(driver::DriverRegistry& registry);

}  // namespace hardware::amd_si
