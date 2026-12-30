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

// One Navi 1x GPU (docs/Hardware/AMD/Navi1x.md), bound by the driver registry (AmdNavi1xRegistration.cpp) and started through the
// IDriverInstance contract (DriverArchitecture.md). start() runs the 7.1 sequence as far as this unit drives it:
//
//   1. the services and the chip of the PCI device (1.1), the PCI revision (config dword 0x08);
//   2. the register BAR (BAR 5, 512 KiB) mapped, the doorbell BAR (BAR 2) and the CPU-visible part of VRAM (BAR 0, its size found by the
//      standard PCI BAR sizing with memory decode off) mapped write-combined;
//   3. the chip answering (RCC_CONFIG_MEMSIZE not all-ones);
//   4. the IP layout (7.1 step 1): the discovery table, or the fixed layout on a Cyan Skillfish without one;
//   5. the reset check of 15.1 (C2PMSG_81): a discrete chip whose PSP already runs (a previous driver or kernel left it initialised) is
//      reset once NBIO and the memory controller are up (the PSP's buffers need the memory layer): mode 1 through the PSP (FirmwarePspSmu.md
//      8.12; Navi 1x's SMU has no Mode1Reset message), else a PCI Express function-level reset, each framed by bus mastering off and the
//      configuration saved and restored; then the whole sequence starts again, and a chip still initialised after it fails start();
//   6. every firmware image the chip and its load path need (section 8), read and parsed before the device is touched further: a missing
//      file fails start() with "no firmware: <name>" (ordinary before the system volume is mounted; the host retries);
//   6b. 7.1 step 3 on a discrete chip (AmdNavi1xPost): the video BIOS (AtomBios.md 7.1.1: the VRAM copy only when the memory controller
//      reports VRAM and no reset just ran, else the SMUIO ROM port), then the post test of AtomBios.md 7.4 (BIOS_SCRATCH_7 bit 9; always
//      after a reset of this start) and ASIC_Init when it says so. A card that needs posting without a readable image, or whose ASIC_Init
//      fails, fails start() ("not posted: ...", "post: ..."). A chip found running is posted already and is not tested;
//   7. NBIO (7.2): hardware_init, then the doorbell aperture (late_init) at the doorbell BAR;
//   8. the memory controller (9.1 to 9.3): the MC windows, the GART table, the scratch and dummy pages (AmdNavi1xMemory), both hubs and
//      the HDP (AmdNavi1xGmc::enable); GART changes flush the VMID 0 TLB of both hubs from then on;
//   9. the write-back pages (32 KiB of GTT, amd_core::AmdCoreWriteback) and the interrupt handler (7.1 step 4 "IH", section 14,
//      AmdNavi1xInterrupts): the ring, the source table, bus mastering, the message line or polling;
//  10. on the PSP path (every chip but Cyan Skillfish without a discovery table), 7.1 step 4 "PSP (loads all firmware)": the PSP of the
//      layout's MP0 version initialised over the unit's memory layer and every image loaded (AmdNavi1xPspLoad: the sOS stages, the TMR, the
//      SMC first, LOAD_IP_FW in microcode-ID order, AUTOLOAD_RLC, the ASD, HDCP/DTM with a display). On the direct path there is no PSP
//      step (7.1 step 4: the graphics core loads its images itself in 7.3);
//  11. the graphics core (7.1 step 8, 7.3 to 7.8, AmdNavi1xGfx): golden registers, CAM, the 7.5 constants from the chip's GC information,
//      the clear state and the RLC, the TCP harvest, the KIQ, the legacy graphics ring with the clear state, the kernel compute rings mapped
//      through the KIQ, every ring tested and the ring's interrupts enabled. A chip whose GC layout is unknown (Cyan Skillfish: no gpu_info
//      file exists and the discovery record amd_core parses lacks the scan-converter and packer counts) is left before this step, with
//      the reason in status(). Once the KIQ runs, the TLB flushes of 9.5 go through it (AmdNavi1xGmc::set_kiq);
//  12. SDMA (7.1 step 9, 10.8, AmdNavi1xSdmaQueues): the golden tables, one kernel ring per instance, the start with its ring tests, and
//      the GC 10.1 GART flush routed through instance 0's ring (9.5);
//  13. the late step of 7.1 (step 5): clock gating by the chip's 15.3 flags, in the order of the blocks' bring-up: NBIO (bus-interface
//      medium-grain gating and light sleep, 15.5), MMHUB and ATHUB, HDP, IH, the graphics core (15.4, in RLC safe mode, with the idle
//      interrupts) and SDMA. A safe-mode request the RLC never acknowledges or a refused SMN write fails start(). Every stop (suspend(),
//      stop(), a failure after it) un-gates in the reverse order before the engines halt. The power-gating rows of 15.3 (GFXOFF, ATHUB
//      power gating, VCN/JPEG) are SMU features or the video unit's and are not run.
//
//  14. the video engines of 13 after SDMA (AmdNavi1xVideo: VCN 2.0 and JPEG 2.0 powered up through the SMU, started and their rings
//      tested). Their failure does not fail start(): the step stays in facts().video and the status says video is not started.
//
// The display of 7.1 is not run yet (nor, without a video BIOS, the SMU): status() says so, and the device offers the identification probe (IGpuProbe) only, since no upper rendering or compute interface is
// implemented. Nothing reports a capability it does not have. suspend() and stop() stop SDMA and the graphics core first (the flush routes
// back to the direct path before), then take the PSP's TAs, TMR and ring down before the hubs stop and before any memory the PSP reads is
// given back.
//
// A virtual function is not recognised (the RCC_IOV_FUNC_IDENTIFIER offset for NBIO 2.3 is not in the document): the device is driven as
// bare metal; the open gap is in the status file.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfoPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPspFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSdmaQueues.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint16_t kAmdVendorId = 0x1002;
inline constexpr uint8_t kRegisterBar = 5;
inline constexpr uint8_t kDoorbellBar = 2;
inline constexpr uint8_t kVramBar = 0;
inline constexpr uint64_t kRegisterWindowBytes = 0x80000;   // 6.1: the 512 KiB register BAR (the HDP remap page is its last 4 KiB)
inline constexpr uint64_t kDoorbellWindowBytes = 0x2000;    // the kernel's doorbell pages (the KIQ, the rings, the IH slot 0x178 * 2)

// The size of a memory BAR by the PCI sizing protocol (all-ones written with memory decode off, the old value and the command register
// restored); 0 for an I/O BAR or one that decodes nothing.
uint64_t pci_bar_bytes(const IPciBus& pci, PciAddress address, uint8_t index);

struct DeviceFacts {
  const ChipInfo* chip = nullptr;
  uint8_t pci_revision = 0;
  uint64_t vram_bytes = 0;
  uint64_t visible_vram_bytes = 0;   // the part of VRAM the CPU reaches through BAR 0
  uint64_t reserved_vram_bytes = 0;  // the pre-OS reservation at offset 0 (9.2 step 4)
  bool reset_on_start = false;       // 15.1: the chip was found initialised and was reset before this start
  ResetMethod reset_method = ResetMethod::kNone;
  bool firmware_loaded_by_psp = false;
  bool graphics_running = false;     // 7.3 to 7.8 finished: the KIQ, the graphics ring and the kernel compute rings passed their tests
  GfxResult graphics;                // the graphics bring-up's result (its failing step when start() failed there)
  bool sdma_running = false;         // 10.8 finished: both kernel SDMA rings passed their tests, the GART flush goes through SDMA 0
  SdmaQueuesResult sdma;             // the SDMA bring-up's result
  bool clock_gating = false;         // 7.1 step 5 finished: every clock-gating feature of the chip's 15.3 flags enabled
  bool vbios_found = false;          // the video BIOS was read (AtomBios.md 7.1.1, AmdNavi1xVbios)
  PostReport post;                   // 7.1 step 3: whether the card needed posting and whether ASIC_Init ran (AmdNavi1xPost)
  uint8_t vbios_source = 0;          // amd_atom::AtomSource it came from
  bool power_running = false;        // 7.1 step 7 / 15.6 finished: the SMU runs with its features (Cyan Skillfish: the version query)
  PowerReport power;                 // the bring-up's report (its failing step when start() failed there)
  bool gfxoff_allowed = false;       // 7.1 step 12: GFXOFF allowed through the SMU
  bool video_running = false;        // 13: VCN 2.0 and JPEG 2.0 started and their ring tests passed (AmdNavi1xVideo)
  VideoReport video;                 // the video bring-up's report (kNoFirmware, kAbsent or the failing step when it did not start)
  bool display_running = false;      // 12: the DCN bring-up (DisplayCore 7.2) finished, HPD pins armed (AmdNavi1xDisplayEngine)
  DisplayStart display;              // why the display did not start, or what its start found
  bool screen_lit = false;           // DriverArchitecture.md 4.2: the screen lit a display (display() offered)
  ScreenStatus screen = ScreenStatus::kDetached;   // why it did not, when it did not
  bool graphics_device_ready = false;   // DriverArchitecture.md 4.3: the 3D device runs on the graphics ring (graphics_device() offered)
  const char* graphics_device = "not built";   // why it does not, when it does not
};

// The status texts of start() after the PSP or IH step (tests compare against them).
inline constexpr const char* kStatusAllRunning = "graphics, SDMA, SMU, video and display running";
inline constexpr const char* kStatusGraphicsSmuDisplayRunning = "graphics, SDMA, SMU and display running; video not started";
inline constexpr const char* kStatusGraphicsRunning = "graphics and SDMA running; SMU, display and video not started";
inline constexpr const char* kStatusGraphicsAndSmuRunning = "graphics, SDMA and SMU running; display and video not started";
inline constexpr const char* kStatusGraphicsSmuVideoRunning = "graphics, SDMA, SMU and video running; display not started";
inline constexpr const char* kStatusSmuNoGcLayout = "SDMA and SMU running; graphics not started: GC layout unknown";
inline constexpr const char* kStatusNoGcLayout = "SDMA running; graphics not started: GC layout unknown";

class AmdNavi1xDevice final : public driver::IDriverInstance, public IGpuProbe, private IAmdNavi1xGartTlb, private IAmdNavi1xInterruptSink {
 public:
  explicit AmdNavi1xDevice(const driver::DriverBindContext& context);
  ~AmdNavi1xDevice() { teardown(); }
  AmdNavi1xDevice(const AmdNavi1xDevice&) = delete;
  AmdNavi1xDevice& operator=(const AmdNavi1xDevice&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  bool start() override;
  void stop() override;
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }
  // The screen (DriverArchitecture.md 4.2) once a display was lit: the object stays over a suspend or a reset (detached while the engine
  // is down, lit again when it runs), and goes with stop().
  IGraphicsProcessingUnit* display() override { return started_ && screen_ ? screen_.get() : nullptr; }
  // The 3D device (DriverArchitecture.md 4.3, AmdNavi1xGraphicsDevice) on the kernel graphics ring once graphics runs; dropped by every
  // stop before the ring goes. None on AArch64 (the interface needs floating-point registers the kernel does not have there).
  graphics::IGraphicsDevice* graphics_device() override;

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  // 15.6: the edge temperature of the SMU metrics table; -1 when the SMU does not run (no video BIOS, Cyan Skillfish) or the read failed.
  int32_t temperature_millicelsius() override { return power_ ? power_->temperature_millicelsius() : -1; }

  const DeviceFacts& facts() const { return facts_; }
  const IpLayout& layout() const { return layout_; }
  AmdNavi1xMemory* memory() { return memory_ ? memory_.get() : nullptr; }
  AmdNavi1xGmc* gmc() { return gmc_ ? gmc_.get() : nullptr; }
  const AmdNavi1xFirmware* firmware() const { return firmware_ ? firmware_.get() : nullptr; }
  AmdNavi1xInterrupts* interrupts() { return interrupts_ ? interrupts_.get() : nullptr; }
  amd_core::AmdCoreWriteback* writeback() { return writeback_ ? writeback_.get() : nullptr; }
  IAmdNavi1xPspFirmware* psp_firmware() { return psp_firmware_ ? psp_firmware_.get() : nullptr; }
  AmdNavi1xGfx* gfx() { return gfx_ ? gfx_.get() : nullptr; }
  AmdNavi1xSdmaQueues* sdma() { return sdma_ ? sdma_.get() : nullptr; }
  AmdNavi1xPower* power() { return power_ ? power_.get() : nullptr; }
  // Section 17: the INFO answers of the render node (AmdgpuCore's amd_info_ioctl over it), built once the graphics core runs; null before
  // start(), after stop() and while the graphics core is not started (Cyan Skillfish). No render node takes it yet (contract 4.3).
  amd_core::IAmdInfoDevice* info() { return info_ ? info_.get() : nullptr; }

 private:
  bool flush_gart_tlb() override;
  // IAmdNavi1xInterruptSink: the THM, ROM_SMUIO and MP1 sources go to the power layer.
  void on_interrupt(const IhClassified& event, const amd_core::IvEntry& iv) override;
  // AtomBios.md 7.1.1: the image the post, the power-play table and the boot clocks come from. `posted`: the VRAM copy (BAR 0 mapped) is a
  // candidate.
  void read_vbios(bool posted);
  // 7.1 step 3 (discrete chips): the video BIOS and the post. `after_reset`: this start() reset the chip; `running`: the chip was found
  // initialised (posted, and reset later in this pass).
  [[nodiscard]] bool read_vbios_and_post(bool after_reset, bool running);
  // BAR 0 mapped over the CPU-visible part of `vram_bytes` of VRAM (kept when already mapped at that size).
  [[nodiscard]] bool map_vram(uint64_t vram_bytes);
  // The SMU objects over the firmware device (created when missing). False for an unknown MP1 version, or for lack of memory (`no_memory`).
  [[nodiscard]] bool create_smu(bool* no_memory);
  // 7.1 step 7 (15.6). False (status set) when the SMU refused; true without a bring-up when there is no video BIOS (status says so).
  [[nodiscard]] bool bring_up_power();
  [[nodiscard]] bool fail(const char* status, const char* detail = nullptr);
  [[nodiscard]] bool map_windows();
  [[nodiscard]] bool read_firmware();
  [[nodiscard]] bool bring_up_memory();
  [[nodiscard]] bool bring_up_interrupts();
  [[nodiscard]] bool create_psp();
  [[nodiscard]] bool reset_running_chip();
  [[nodiscard]] bool load_firmware();
  // 7.1 step 8. True with *started false when the chip's GC layout is unknown (the graphics core is then not touched).
  [[nodiscard]] bool bring_up_graphics(bool* started);
  // 7.1 step 9.
  [[nodiscard]] bool bring_up_sdma();
  // SDMA, then the KIQ flush route, then the graphics core (suspend, stop and every failure).
  void stop_engines();
  // 7.1 step 5 (late): clock gating by the 15.3 flags. False (with the status set) when the RLC or NBIO refused.
  [[nodiscard]] bool enable_clock_gating();
  // 13 after SDMA (AmdNavi1xVideo). A video engine that does not come up leaves the rest running: the step is kept in facts().video.
  void bring_up_video();
  // 12 after video (AmdNavi1xDisplayEngine). Like video, a display that does not come up leaves the rest running (facts().display).
  void bring_up_display();
  // 4.3: the 3D device over the graphics ring (not fatal: start() goes on without it, facts().graphics_device says why).
  void bring_up_graphics_device();
  // The screen attached to the running engine (created at the first start); no screen when nothing lights at the first start.
  void bring_up_screen();
  // The screen detached and its surface given back (before the engine stops).
  void detach_screen();
  // The display's identity and IH sources from the layout (before the interrupt handler starts); nothing when the chip has no display.
  void prepare_display();
  // Section 17: the INFO device over the state the bring-up reached. False (status set) when the GC configuration cannot be described.
  [[nodiscard]] bool build_info();
  // The reverse of enable_clock_gating(), when it was run (stop_engines() calls it first).
  void disable_clock_gating();
  // One pass of the sequence. False with *reset_done when the chip was found running and has been reset: start() runs it once more.
  [[nodiscard]] bool start_once(bool reset_allowed, bool* reset_done);
  void teardown();

  driver::DriverBindContext context_;
  FixedString<96> status_;
  FixedString<64> name_;
  bool started_ = false;
  DeviceFacts facts_;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  uint64_t doorbell_bus_ = 0;
  ByteView vram_cpu_;
  UniquePointer<amd_core::AmdCoreMmio> mmio_;
  UniquePointer<AmdNavi1xGc> gc_;
  UniquePointer<ByteBuffer> discovery_binary_;
  UniquePointer<amd_core::DiscoveryTable> discovery_table_;
  IpLayout layout_;
  UniquePointer<amd_core::AmdCoreNbio> nbio_core_;
  UniquePointer<AmdNavi1xNbio> nbio_;
  UniquePointer<AmdNavi1xFirmware> firmware_;
  UniquePointer<AmdNavi1xMemory> memory_;
  UniquePointer<AmdNavi1xGmc> gmc_;
  amd_fw::GpuBuffer writeback_buffer_;
  UniquePointer<amd_core::AmdCoreWriteback> writeback_;
  UniquePointer<AmdNavi1xInterrupts> interrupts_;
  UniquePointer<AmdNavi1xFwDevice> fw_device_;
  UniquePointer<AmdNavi1xPsp> psp_;
  UniquePointer<IAmdNavi1xPspFirmware> psp_firmware_;
  bool psp_active_ = false;
  UniquePointer<ByteBuffer> vbios_;
  amd_atom::AmdAtomImage vbios_image_;
  SmuSetup smu_setup_;
  UniquePointer<AmdNavi1xSmu> smu_;
  UniquePointer<AmdNavi1xPower> power_;
  bool gating_applied_ = false;   // enable_clock_gating() has written something: disable_clock_gating() undoes it   // a load was started and the PSP not suspended since: its ring and TMR are in use
  UniquePointer<AmdNavi1xGfx> gfx_;   // holds references to gc_, gmc_, memory_, writeback_ and the doorbells: destroyed before them
  UniquePointer<AmdNavi1xSdmaQueues> sdma_;   // the same references; destroyed before gfx_
  UniquePointer<AmdNavi1xVideo> video_;       // over the registers, doorbells, memory and power layer; destroyed before them
  // The display (12): its identity and IH sources are fixed before the interrupt handler starts; the objects live until the interrupt
  // ring is off (the interrupt thread reaches the engine), and are destroyed before the image, the MMIO window and the power layer.
  bool display_present_ = false;
  DisplayIdentity display_identity_;
  DisplayIrqSources display_sources_;
  UniquePointer<AmdNavi1xAtomHost> display_host_;
  UniquePointer<AmdNavi1xDisplayVbios> display_vbios_;
  DisplayLinks display_links_;
  UniquePointer<AmdNavi1xDisplayEngine> display_;
  // The screen outlives the engine (it is detached before the engine stops); its VRAM surface is given back with the memory manager.
  UniquePointer<AmdNavi1xScreen> screen_;
  amd_fw::GpuBuffer screen_buffer_;
  UniquePointer<AmdNavi1xInfoPower> info_power_;   // over power_: destroyed before it
  UniquePointer<AmdNavi1xInfoDevice> info_;        // over gc_, info_power_ and vbios_: destroyed first
  UniquePointer<AmdNavi1xGdRingQueue> gd_queue_;   // over memory_, gfx_'s ring and writeback_: destroyed before them
#if defined(AMD_NAVI1X_GRAPHICS_DEVICE)
  UniquePointer<AmdNavi1xGraphicsDevice> graphics_device_;   // over gd_queue_ and screen_: destroyed first
#endif
};

UniquePointer<driver::IDriverInstance> create_amd_navi1x(const driver::DriverBindContext& context);
void register_amd_navi1x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi1x
