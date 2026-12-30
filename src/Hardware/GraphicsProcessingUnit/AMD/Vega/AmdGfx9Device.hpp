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

// One GFX9 GPU (docs/Hardware/AMD/Vega.md), as far as section 18 steps 1 and 2 go:
//   - identification (1.1, 1.2) from the PCI ID and the NBIO strap, the external revision, GB_ADDR_CONFIG (5.3), the VRAM size (7.2 step
//     3); for Renoir and Green Sardine the on-chip IP discovery table is read and checked against the bases of 4.2 (AmdGfx9Discovery);
//   - the register BAR (BAR 5), the doorbell BAR (BAR 2, the 4 KiB every doorbell of 4.3 lies in) and the frame-buffer BAR (BAR 0, at
//     the size the Resizable BAR capability reports; without it VRAM is reached through MM_INDEX);
//   - the VBIOS frame-buffer reservation of 9.9, the MC windows of 7.2 step 4, the VRAM heap and the GART table in VRAM, and the GTT on
//     it (AmdGfx9Memory);
//   - the video BIOS (AmdGfx9Vbios: the VRAM copy or the ROM port) with the memory type and width of 9.8;
//   - the probe (IGpuProbe): VRAM size and the temperature of 15.7 (AmdGfx9FwDevice).
// The engine bring-up of section 18 steps 3-11 (NBIO, GMC hardware init, IH, PSP load of 8.2, GC, SDMA) runs from start() when the
// platform gives firmware files and no blocker remains (facts().engine_blocker); without them the instance changes no register: it
// reads, and it writes only VRAM it reserved (the GART table). Step 9 (video) follows a successful bring-up on the chips whose video
// engine is built (AmdGfx9Video: the Raven family's VCN 1.0, the UVD 7 of Vega 10/12/20); it is stopped before the engines on every
// stop, suspend and reset, and started again after them. A video engine that does not come up leaves the rest running (facts().video
// says why, decision D60).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9BringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9DeviceEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Discovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Video.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint8_t kRegisterBar = 5;                 // 4.1: the register BAR of SOC15 parts
inline constexpr uint64_t kRegisterBarBytes = 0x80000;     // 512 KiB
inline constexpr uint8_t kPciClassDisplay = 0x03;

// What start() learned and placed.
struct DeviceFacts {
  Identity identity;
  uint32_t external_revision = 0;
  uint32_t gb_addr_config = 0;
  uint64_t vram_bytes = 0;
  // 18 step 1 (Renoir, Green Sardine): the discovery check.
  bool discovery_checked = false;
  DiscoveryCheck discovery;
  // 18 step 2.
  uint64_t vram_aperture_bytes = 0;    // BAR 0 as mapped (0: VRAM through MM_INDEX only)
  bool doorbells_mapped = false;
  PreOsDisplay pre_os;
  amd_core::StolenVram stolen;         // the 9.9 reservation from VRAM offset 0
  bool memory_placed = false;          // the heap, the MC windows and the GART table exist
  FbInfo fb;
  amd_core::McLayout layout;
  uint64_t gart_table_offset = 0;      // VRAM byte offset of the GART table
  // The video BIOS (AmdGfx9Vbios) and the memory width of 9.8 / 16.
  bool vbios_tried = false;
  bool vbios_read = false;
  amd_atom::AtomSource vbios_source = amd_atom::AtomSource::Atrm;   // where the image came from (when vbios_read)
  amd_atom::AtomError vbios_error = amd_atom::AtomError::NoImage;   // why no image was used (when not vbios_read)
  VbiosFacts vbios;
  VramWidth vram_width;
  // 9.8 / D57: whether RAS is used and the RAS TA's set-up (gfx9_ras_config).
  Gfx9RasConfig ras;
  // 18 steps 3-10: the engine bring-up (AmdGfx9BringUp) and where it stopped.
  bool engines_tried = false;
  bool engines_running = false;
  const char* engine_blocker = nullptr;   // why the bring-up was not started (AmdGfx9DeviceEngines::blocker), or nullptr
  GcConfig gc_config;
  BringUpReport bring_up;
  MicrocodeError microcode = MicrocodeError::kNone;
  // 18 step 9: the video engine (AmdGfx9Video) and where its start stopped.
  bool video_tried = false;
  bool video_running = false;
  VideoReport video;
};

// A full reset (15.6, AmdgpuCore.md 15.4).
struct ResetRequest {
  bool aborted_s3_resume = false;   // 15.6: the Raven2-class parts on the Picasso ID reset only then
  Optional<ResetMethod> forced;     // the reset-method option; otherwise the 15.6 table
};
struct ResetReport {
  ResetMethod method = ResetMethod::kNone;
  ResetStatus status = ResetStatus::kNotRunning;
  bool fini_clean = false;          // the 7.12 fini before the reset reported no failure (a hung engine makes it false; it ran anyway)
  bool vram_lost = false;           // AmdgpuCore.md 15.3: always after mode 1, else by the reset magic
  amd_atom::AtomPostResult post;
  BringUpReport bring_up;           // the bring-up after the reset
};

class AmdGfx9Device final : public driver::IDriverInstance, public IGpuProbe, private IGartFlush {
 public:
  explicit AmdGfx9Device(const driver::DriverBindContext& context);
  AmdGfx9Device(const AmdGfx9Device&) = delete;
  AmdGfx9Device& operator=(const AmdGfx9Device&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  // The engines are stopped in the order of 7.12 with the suspend reason (the memory kept); resume rebuilds the GART table and runs
  // the bring-up again (MQDs restored).
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // 15.6 / AmdgpuCore.md 15.4 steps 2-9 for this device: the method (15.6; BACO is never chosen, the discrete SMU is not started:
  // G-SMUVRAM), the reset magic of the GART table, the 7.12 fini with the reset reason (the PSP kept), mode 1 through the PSP or mode 2
  // through the APU SMU, the POST (ATOM asic_init with the VBIOS kept since start), the VRAM-lost check, the GART table rebuilt and the
  // GTT bound again, and the bring-up again with the firmware reloaded `in_reset`. The schedulers and user queues around it are the
  // owner's (AmdgpuCore.md 15.4 steps 1 and 8-9). kDropped writes nothing (the Raven rule of 15.6); every other failure leaves the engines
  // stopped and says why in status().
  [[nodiscard]] ResetStatus reset_asic(const ResetRequest& request, ResetReport* report);
  // How many resets lost VRAM (reported to user mode, AmdgpuCore.md 15.4 step 5).
  uint32_t vram_lost_count() const { return vram_lost_count_; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  // 15.7: CTF_TEMP on Vega 10/12/20; the other chips read it from the SMU metrics table, which needs the running SMU (-1 until then).
  int32_t temperature_millicelsius() override;

  const DeviceFacts& facts() const { return facts_; }
  AmdGfx9Gc* gc() { return gc_ ? gc_.get() : nullptr; }
  AmdGfx9Gtt* gtt() { return gtt_ ? gtt_.get() : nullptr; }
  AmdGfx9VramHeap* vram_heap() { return heap_ ? heap_.get() : nullptr; }
  AmdGfx9Gart& gart() { return gart_; }
  AmdGfx9FwDevice* fw_device() { return fw_ ? fw_.get() : nullptr; }
  AmdGfx9BringUp* engines() { return bring_up_ && bring_up_->running() ? bring_up_.get() : nullptr; }
  // The bring-up object whether or not it runs (null before start_engines made it): the rings exist while its init runs, which is
  // when a ring owner (or a test's engine model) must already find them by their doorbells.
  AmdGfx9BringUp* bring_up_object() { return bring_up_ ? bring_up_.get() : nullptr; }
  // The video engine while it runs (null otherwise).
  AmdGfx9Video* video() { return video_ && video_->running() ? video_.get() : nullptr; }
  // The device's engine platform (the PSP load, the TAs, the SMU hooks), or null when the engines were not started.
  AmdGfx9DeviceEngines* engine_platform() { return engine_platform_ ? engine_platform_.get() : nullptr; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  const amd_core::DiscoveryTable* discovery_table() const { return discovery_ ? discovery_.get() : nullptr; }
  // The opened video BIOS, or null when none was found (facts().vbios_error says why).
  const amd_atom::AmdAtomImage* vbios() const { return vbios_ ? &vbios_->image : nullptr; }

 private:
  // IGartFlush: the HDP flush; the TLB flush once the GART is enabled.
  [[nodiscard]] bool gart_changed() override;

  [[nodiscard]] bool fail(const char* status);
  void release_all();
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool check_discovery_table();
  void map_apertures();
  // The video BIOS and the 9.8 memory width; neither stops the probe.
  void read_vbios();
  // 9.9 and 7.2 step 4. A status text on failure, nullptr on success.
  [[nodiscard]] const char* place_memory();
  // 18 steps 3-10 once memory is placed: the engines, or the status text of where they stopped (the probe goes on either way).
  void start_engines();
  void stop_engines(GfxFiniReason reason);
  // 18 step 9 after a successful bring-up (or its resume); stop before any fini. `keep_buffers` on a suspend or reset.
  void start_video();
  void stop_video(bool keep_buffers);
  void set_engine_status(const char* what, const char* detail);
  // The first 64 bytes of the GART table (the reset magic, AmdgpuCore.md 15.3). False without placed memory or when VRAM does not read.
  [[nodiscard]] bool read_gart_magic(uint8_t (&bytes)[amd_core::kResetMagicBytes]);
  [[nodiscard]] bool rebuild_gart();
  ResetStatus reset_failed(ResetStatus status, ResetReport* report);

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  const char* memory_note_ = "identified";   // the status when start() succeeded without placing VRAM
  FixedString<64> name_;
  bool started_ = false;
  driver::MmioRegisterSpace mmio_storage_;
  driver::MmioRegisterSpace vram_storage_;
  driver::MmioRegisterSpace doorbell_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  driver::IRegisterSpace* vram_aperture_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  UniquePointer<amd_core::AmdCoreMmio> mmio_;
  UniquePointer<AmdGfx9Gc> gc_;
  UniquePointer<amd_core::DiscoveryTable> discovery_;
  UniquePointer<AmdGfx9Nbio> nbio_;
  UniquePointer<AmdGfx9Gmc> gmc_;
  UniquePointer<AmdGfx9VramAccess> vram_;
  UniquePointer<AmdGfx9VramHeap> heap_;
  AmdGfx9Gart gart_;
  UniquePointer<AmdGfx9Gtt> gtt_;
  UniquePointer<Gfx9Vbios> vbios_;
  UniquePointer<AmdGfx9FwDevice> fw_;
  UniquePointer<AmdGfx9DeviceEngines> engine_platform_;
  UniquePointer<AmdGfx9BringUp> bring_up_;
  UniquePointer<AmdGfx9Video> video_;
  FixedString<96> status_text_;
  DeviceFacts facts_;
  uint32_t vram_lost_count_ = 0;
};

UniquePointer<driver::IDriverInstance> create_amd_gfx9(const driver::DriverBindContext& context);
void register_amd_gfx9(driver::DriverRegistry& registry);

}  // namespace hardware::amd_gfx9
