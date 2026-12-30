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

// One Evergreen, Northern Islands or Trinity GPU brought up as docs/Hardware/AMD/EvergreenNorthernIslands.md says: the one-time set-up
// of 7.1 and the start-up sequence of 7.2 as one ordered bring-up whose failure at any step undoes every step before it, the ring and IB
// tests after it, suspend and resume (15.8), the thread half of the interrupts, and the values the probe and the INFO request report
// (15.6, 17).
//
// Memory. Everything the GPU reads or writes in system memory (the write-back page, the IH ring, the GFX ring, the DMA rings, the IB
// pool, the IGP RLC buffers) is DMA memory mapped through the GART at fixed offsets of the GTT; the GART table, the VRAM scratch page
// and the VM page tables live in a range of VRAM the CPU sees through the BAR0 window (AmdEvergreenVramPool). The firmware's frame
// buffer at the start of VRAM is left alone: the window is taken from the end of the CPU-visible VRAM.
//
// UVD (13.1, 7.2 steps 9 and 12) is started when its firmware is there and its buffer fits: the firmware buffer in the driver's VRAM
// window, the 4 KiB ring in the GTT, the fence word inside the firmware buffer, the clocks through the UPLL (discrete) or the ATOM
// engine-PLL dividers (IGPs). As in the radeon driver a UVD that does not come up is left off and the rest of the GPU runs without it
// (uvd_status() says why).
//
// Audio (12.6) is set up at step 13 with its pin disabled and torn down at suspend; the mode sets are the display layer's (audio()).
//
// VCE (13.2, Aruba) is started like UVD. The CRTCs are the display layer's (AmdEvergreenKms, set_display()).
//
// Power management (15.7, 7.1 step 8): on Cedar .. Hemlock with DPM selected, the Cypress DPM (AmdEvergreenCypressPm) is set up and
// enabled at step 8, late-enabled after the ring tests, disabled at suspend and stop, and enabled again at resume before the start-up;
// when it does not start (or does not resume) the profile method (AmdEvergreenPm) runs instead, as in the radeon driver. Palm, Sumo and
// Sumo2 run the Sumo DPM (AmdEvergreenSumoPm) the same way, Barts, Turks and Caicos the Cypress DPM with the BTC additions, and Cayman
// the NI DPM (AmdEvergreenCaymanPm), and Aruba the Trinity DPM (AmdEvergreenTrinityPm).
//
// Locking: start(), stop(), suspend() and resume() are called by the driver host one at a time. poll() and the interrupt routine may
// run on other cores at any time between start() and stop(): the fast routine (AmdEvergreenIh) is lock-free, and poll() only processes
// fence rings (each with its own lock) and RadeonKmsCore's interrupt events.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGartTable.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenKms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCaymanPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSumoPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenVce.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_evergreen {

// 7.1 step 5: the clock information of the ATOM FirmwareInfo table (10 kHz units; 0 where the BIOS has none).
struct ClockInfo {
  uint32_t reference_10khz = 0;
  uint32_t default_sclk_10khz = 0;
  uint32_t default_mclk_10khz = 0;
};

// What the bring-up needs of the machine besides the registers: the ATOM BIOS (7.1 steps 1, 3, 5) and the PCI command register. The
// registration implements it over the PCI bus and RadeonKmsCore's BIOS search; the tests with a fake.
class IAmdEvergreenPlatform {
 public:
  // 7.1 step 1: whether an ATOM BIOS image was found (these chips have no combios: without one the driver does not start).
  virtual bool has_atom_bios() = 0;
  // 7.1 step 3 and 15.8: ATOM ASIC_Init (the POST). False when the interpreter failed.
  [[nodiscard]] virtual bool asic_init() = 0;
  virtual ClockInfo clock_info() = 0;
  // Bus mastering of the function (R600R700.md 14.1 step 8: on before the IH is enabled; off when the driver stops).
  [[nodiscard]] virtual bool set_bus_master(bool on) = 0;
  // 13.1, 13.2: the ATOM engine-PLL divider computation (the IGP UVD clocks, Aruba's VCE clock). Null when the BIOS cannot run it.
  virtual IAmdEvergreenEnginePll* engine_pll() = 0;
  // 7.1 step 8: the BIOS image (its PowerPlay and FirmwareInfo tables; empty when none was found) and the runner of its command tables
  // (SetVoltage, SetEngineClock, SetMemoryClock). Null where the interpreter does not run (status file, integration request R1): the
  // clocks then stay as the VBIOS set them.
  virtual ConstByteView bios_image() = 0;
  virtual amd_radeon::IAmdRadeonAtomRunner* atom_runner() = 0;

 protected:
  ~IAmdEvergreenPlatform() = default;
};

struct AmdEvergreenDeviceSetup {
  driver::IRegisterSpace* mmio = nullptr;            // BAR2
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;
  IAmdEvergreenPlatform* platform = nullptr;
  IAmdEvergreenPciFunction* pci = nullptr;           // 15.3 (may be null: no PCI configuration reset)
  IAmdEvergreenPcieCapability* pcie = nullptr;       // 7.2 (may be null: the read request fix is skipped)
  driver::IInterruptLines* interrupts = nullptr;     // may be null: the device polls
  uint32_t interrupt_line = 0;
  bool interrupt_line_valid = false;
  bool msi = false;                                  // the line is a message interrupt (IH RPTR_REARM)
  // The CPU's view of VRAM from byte `vram_window_offset` of VRAM on, inside the CPU-visible part (the end of BAR0). The driver's VRAM
  // objects are placed there.
  ByteView vram_window;
  uint64_t vram_window_offset = 0;
  uint64_t visible_vram_bytes = 0;                   // the BAR0 length
  PcieLinkFacts link;
  bool hard_reset_option = false;                    // the radeon.hard_reset option (15.3)
  bool virtual_machine = false;                      // the posted test's exception (RadeonKmsCore.md 7.3)
  uint32_t gtt_mib = 0;                              // 0: the family default (RadeonKmsCore.md 7.1 step 2)
  uint32_t vm_gib = 0;                               // 0: the default per-process VM size (Cayman path)
  // 15.7: the PCI subsystem ids (the DPM quirk boards) and the radeon.dpm option.
  uint16_t subsystem_vendor = 0, subsystem_device = 0;
  DpmOption dpm_option = DpmOption::Auto;
};

// The steps of the bring-up, in order; status() names the one that failed.
enum class StartStep : uint8_t {
  None,
  Services,      // a required service is missing
  Bios,          // 7.1 step 1
  Reset,         // 7.1 step 2
  Post,          // 7.1 step 3
  Vram,          // 7.1 step 6: sizing and placement
  Firmware,      // 7.1 step 7
  Memory,        // 7.1 step 9: rings, write-back page, IB pool, dummy page
  GartTable,     // 7.1 step 10
  McProgram,     // 7.2 step 3
  McFirmware,    // 7.2 step 4
  GartEnable,    // 7.2 step 5
  GpuInit,       // 7.2 step 6
  RlcBuffers,    // 7.2 step 7
  Interrupts,    // 7.2 step 10 (RLC load, IH ring)
  Rings,         // 7.2 step 11
  Cp,            // 7.2 step 12 (microcode, cp_resume, cp_start)
  Dma,           // 7.2 step 12 (DMA resume)
  RingTests,     // the ring and IB tests after the start-up
  Done,
};
const char* start_step_name(StartStep step);

// 7.1 step 6 / 9.1: where VRAM and the GTT are.
struct AmdEvergreenLayout {
  VramInfo vram;
  amd_radeon::AddressLayout address;
  uint64_t visible_vram = 0;
  uint64_t vram_scratch = 0;      // MC address of the VRAM scratch page (7.2 step 2)
  uint64_t gart_table = 0;        // MC address of the GART table
};

class AmdEvergreenDevice final : public amd_radeon::IAmdRadeonIrqEvents,
                                 public amd_radeon::IAmdRadeonInfoState,
                                 public IAmdEvergreenDisplayClocks,
                                 private IAmdEvergreenPmEnvironment,
                                 private IAmdEvergreenCypressPmEnvironment,
                                 private IAmdEvergreenVceClockControl {
 public:
  // Fixed GTT offsets of the driver's own system-memory buffers (7.1 step 9, 10.1).
  static constexpr uint64_t kGttWriteback = 0, kGttIh = 64u << 10, kGttGfxRing = 128u << 10, kGttDma0Ring = kGttGfxRing + kGfxRingBytes,
                            kGttDma1Ring = kGttDma0Ring + kDmaRingBytes, kGttIbPool = kGttDma1Ring + kDmaRingBytes,
                            kGttRlc = kGttIbPool + amd_radeon::ib_pool::kBytes, kGttRlcBytes = 1u << 20,
                            kGttUvdRing = kGttRlc + kGttRlcBytes, kUvdRingBytes = 4096,
                            kGttVce1Ring = kGttUvdRing + kUvdRingBytes, kVceRingBytes = 4096,
                            kGttVce2Ring = kGttVce1Ring + kVceRingBytes,
                            kGttDriverBytes = kGttVce2Ring + kVceRingBytes;

  // The UVD ring's submission alignment: its packets are register/value pairs (RadeonKmsCore.md 13.1), so pads come in pairs.
  static constexpr uint32_t kUvdRingAlignWords = 2;
  // VRAM the driver keeps for itself at the end of the visible part: the GART table (2 MiB for the 1 GiB default), the scratch page,
  // and VM page tables.
  static constexpr uint64_t kVramWindowBytes = 16u << 20;
  static constexpr uint64_t kSuspendWaitUs = 1'000'000;   // the fence wait before the engines stop

  AmdEvergreenDevice(const AmdEvergreenChip& chip, const AmdEvergreenDeviceSetup& setup);
  ~AmdEvergreenDevice();
  AmdEvergreenDevice(const AmdEvergreenDevice&) = delete;
  AmdEvergreenDevice& operator=(const AmdEvergreenDevice&) = delete;

  // 7.1, 7.2 and the ring tests. False (failed_step() says where) with every step undone: the engines stopped, interrupts off and
  // detached, the GART off, bus mastering off, every buffer freed.
  [[nodiscard]] bool start();
  void stop();
  // 15.8. suspend() waits for the outstanding fences (kSuspendWaitUs), then stops the engines; false if the device is not running.
  [[nodiscard]] bool suspend();
  // 15.8 resume: the Evergreen-path reset, ASIC_Init, golden registers, start-up and ring tests. False with everything undone (the device
  // is then stopped).
  [[nodiscard]] bool resume();
  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  StartStep failed_step() const { return failed_; }
  const char* status() const;

  // The thread half: fences of every ring, the IH's pending sets, RadeonKmsCore's interrupt events. Safe from any thread while running.
  void poll();

  // --- What the probe and the INFO request report.
  const AmdEvergreenChip& chip() const { return chip_; }
  uint64_t vram_bytes() const { return layout_.vram.vram_bytes; }
  int32_t temperature_millicelsius();
  const GpuTopology& topology() const { return topology_; }
  const AmdEvergreenLayout& layout() const { return layout_; }
  // 17: the facts AmdRadeonInfo answers from.
  amd_radeon::AmdRadeonInfoFacts info_facts() const;
  amd_radeon::AmdRadeonInfo* info() { return info_.get(); }

  // --- The engines, for the layers above (valid while running).
  amd_radeon::AmdRadeonScheduler* scheduler() { return running_ ? scheduler_.get() : nullptr; }
  amd_radeon::AmdRadeonIbPool* ib_pool() { return running_ ? ib_pool_.get() : nullptr; }
  amd_radeon::AmdRadeonGart* gart() { return gart_common_.get(); }
  AmdEvergreenGartTable* gart_table() { return gart_table_.get(); }
  AmdEvergreenVramPool& vram_pool() { return vram_pool_; }
  amd_radeon::AmdRadeonVmIds* vm_ids() { return vm_ids_.get(); }
  AmdEvergreenIh* ih() { return ih_.get(); }
  // 13.1: UVD is running (its ring is attached to the scheduler and passed its ring and IB tests).
  bool uvd_ready() const { return running_ && uvd_ready_; }
  // Why UVD is off: Unsupported (no firmware file), BadBuffer (no room in the VRAM window, or a buffer the VCPU cannot address with the
  // ring), or the RadeonKmsCore status of the step that failed; Ok when it runs.
  amd_radeon::UvdStatus uvd_status() const { return uvd_status_; }
  amd_radeon::AmdRadeonUvd* uvd() { return uvd_ready() ? uvd_.get() : nullptr; }
  uint64_t uvd_buffer_address() const { return uvd_buffer_; }
  // 13.2 (Aruba): VCE is running (both rings attached to the scheduler, ring and IB tests passed).
  bool vce_ready() const { return running_ && vce_ready_; }
  // Why VCE is off: Unsupported (not Aruba, or no firmware file), BadBuffer (no room in the VRAM window), Failed (no engine-PLL
  // divider service or ECCLK did not settle, or an allocation failed), or the RadeonKmsCore status of the step that failed.
  VceState vce_status() const { return vce_status_; }
  AmdEvergreenVce* vce() { return vce_ready() ? vce_.get() : nullptr; }
  uint64_t vce_buffer_address() const { return vce_buffer_; }
  // 12.6: the HDMI/DP audio blocks, for the display layer's mode sets (valid while running).
  AmdEvergreenAudio* audio() { return running_ ? audio_.get() : nullptr; }
  // The register access of the display layer (valid from start() to stop()).
  AmdEvergreenHardware* hardware() { return hw_.get(); }
  // H5: the display layer that drives the CRTCs (null: none). Its CRTCs get their watermarks at every clock change, and only CRTCs it
  // does not drive (the firmware's) hold back the power management. Set after start(), cleared before stop().
  void set_display(AmdEvergreenKms* kms);
  // IAmdEvergreenDisplayClocks: the clocks now (the profile method changes both together: high and low are the same).
  void display_clocks(WatermarkClocks* high, WatermarkClocks* low) override;
  // 15.7, the profile method (null when the BIOS runner or the power states are missing); what the last change did, and whether a
  // change waits because the firmware still scans out of a CRTC this driver does not drive yet.
  AmdEvergreenPm* pm() { return pm_.get(); }
  PowerTableSource power_table_source() const { return power_source_; }
  PmInitStatus pm_init_status() const { return pm_init_; }
  amd_radeon::PmChangeStatus pm_last_change() const { return pm_last_; }
  bool pm_deferred() const { return pm_deferred_; }
  // Runs the profile change (after start and resume; again when the user's profile or the power source changed). With DPM running it
  // runs the DPM state choice instead (dpm_apply) and reports Unchanged.
  amd_radeon::PmChangeStatus pm_apply();
  // 15.7 Cypress DPM (Cedar .. Hemlock when select_pm_method chooses DPM): the controller (null when DPM is not in use: not selected,
  // or its set-up or enable failed and the profile method runs instead), why it is not in use, and the last state choice.
  AmdEvergreenCypressPm* cypress_pm() { return cy_pm_.get(); }
  CyPmStatus cypress_pm_status() const { return cy_pm_status_; }
  CyPmStatus dpm_last_change() const { return dpm_last_; }
  // The DPM state choice (deferred, as the profile change, while a CRTC this driver does not drive scans out).
  [[nodiscard]] CyPmStatus dpm_apply();
  // 15.7.3 Sumo DPM (Palm, Sumo, Sumo2 when select_pm_method chooses DPM): as the Cypress DPM above.
  AmdEvergreenSumoPm* sumo_pm() { return sumo_pm_.get(); }
  SumoPmStatus sumo_pm_status() const { return sumo_pm_status_; }
  SumoPmStatus sumo_last_change() const { return sumo_last_; }
  [[nodiscard]] SumoPmStatus sumo_apply();
  // 15.7.2 NI DPM (Cayman when select_pm_method chooses DPM): as the Cypress DPM above.
  AmdEvergreenCaymanPm* cayman_pm() { return ni_pm_.get(); }
  NiPmStatus cayman_pm_status() const { return ni_pm_status_; }
  NiPmStatus cayman_last_change() const { return ni_last_; }
  [[nodiscard]] NiPmStatus cayman_apply();
  // 15.7.4 Trinity DPM (Aruba when select_pm_method chooses DPM): as the Cypress DPM above.
  AmdEvergreenTrinityPm* trinity_pm() { return tn_pm_.get(); }
  TnPmStatus trinity_pm_status() const { return tn_pm_status_; }
  TnPmStatus trinity_last_change() const { return tn_last_; }
  [[nodiscard]] TnPmStatus trinity_apply();
  // VCE starts or stops encoding (Trinity DPM: the VCE state's floors and clocks; AmdEvergreenTrinityPm::set_vce_active). NotEnabled
  // without the Trinity DPM or while suspended; NoVce when the VCE rings do not run or the BIOS has no VCE state.
  [[nodiscard]] TnPmStatus trinity_set_vce_active(bool active);
  bool interrupts_attached() const { return line_attached_; }
  // GTT address of a GTT offset.
  uint64_t gtt_address(uint64_t offset) const { return layout_.address.gtt_start + offset; }
  // --- GTT and the GFX ring for the layers above (the 3D device, AmdEvergreenGraphicsBackend). The GTT from kGttDriverBytes to its
  // end is theirs to place buffers in; the bindings are kept in the GART shadow, so they survive a suspend (15.8).
  uint64_t gtt_bytes() const { return layout_.address.gtt_end - layout_.address.gtt_start + 1; }
  // Binds the pages of `buffer` (4 KiB aligned, a whole number of pages) at `gtt_offset` (page aligned, at or past kGttDriverBytes,
  // inside the GTT), snooped (9.3). False when the range or the buffer does not fit, or the GART refuses.
  [[nodiscard]] bool bind_client_gtt(const driver::DmaBuffer& buffer, uint64_t gtt_offset);
  // Points the range back at the dummy page.
  void unbind_client_gtt(uint64_t gtt_offset, uint64_t bytes);
  // Runs `words` dwords of a GFX IB at `gpu_address` (10.2) and waits for its fence (at most `timeout_us`). False when the device is
  // not running, the scheduler refused it, or the fence did not come.
  [[nodiscard]] bool run_gfx_ib(uint64_t gpu_address, uint32_t words, uint64_t timeout_us);
  allocators::IAllocator& allocator() const { return *setup_.allocator; }
  uint32_t resets() const { return resets_; }

  // --- IAmdRadeonIrqEvents (no display is driven yet: the events are counted for the log)
  void hotplug(uint32_t pins) override { __atomic_fetch_or(&hotplug_pins_, pins, __ATOMIC_RELAXED); }
  void dp_short_pulse(uint32_t pins) override { __atomic_fetch_or(&short_pulse_pins_, pins, __ATOMIC_RELAXED); }
  void audio_format(uint32_t encoders) override { (void)encoders; }
  void thermal() override { __atomic_add_fetch(&thermal_events_, 1, __ATOMIC_RELAXED); }
  uint32_t hotplug_pins() const { return __atomic_load_n(&hotplug_pins_, __ATOMIC_RELAXED); }
  uint32_t thermal_events() const { return __atomic_load_n(&thermal_events_, __ATOMIC_RELAXED); }

  // --- IAmdRadeonInfoState
  bool accel_working() override { return running_; }
  uint64_t gpu_clock_counter() override;
  uint64_t bytes_moved() override { return 0; }
  uint64_t vram_usage() override { return vram_pool_.bytes_used(); }
  uint64_t gtt_usage() override { return gart_common_ ? kGttDriverBytes : 0; }
  [[nodiscard]] bool temperature(int32_t* millicelsius) override;
  uint32_t current_sclk_10khz() override;
  uint32_t current_mclk_10khz() override;
  uint32_t reset_counter() override { return resets_; }
  bool ring_ready(amd_radeon::RingIndex ring) override;
  bool crtc_from_object(uint32_t object_id, uint32_t* index) override;
  uint32_t read_register(uint32_t offset) override;

 private:
  struct Ring {
    UniquePointer<amd_radeon::IAmdRadeonRingHardware> pointers;
    UniquePointer<amd_radeon::AmdRadeonRing> ring;
    UniquePointer<AmdEvergreenFenceSource> source;
    UniquePointer<amd_radeon::AmdRadeonFenceRing> fences;
    driver::DmaBuffer memory;
    uint64_t gtt_offset = 0;
    bool attached = false;
  };
  [[nodiscard]] bool fail(StartStep step);
  [[nodiscard]] bool one_time_setup();
  [[nodiscard]] bool place_memory();
  [[nodiscard]] bool allocate_buffers();
  [[nodiscard]] bool map_gtt(const driver::DmaBuffer& buffer, uint64_t gtt_offset);
  [[nodiscard]] bool startup();
  [[nodiscard]] bool start_interrupts();
  [[nodiscard]] bool start_rings();
  [[nodiscard]] bool ring_tests();
  [[nodiscard]] bool create_ring(Ring& ring, amd_radeon::RingIndex index, uint64_t gtt_offset, uint32_t bytes);
  void wait_idle();
  // 15.7: the power states, the method and the profile controller (7.1 step 8); never fatal.
  void setup_pm();
  // The profile controller over `table` (7.1 step 8 without DPM, and when DPM fails to start or to resume).
  void setup_profile(const PowerStateTable& table);
  // After the ring tests: the DPM late enable and state choice, or the profile change.
  void pm_after_rings();
  // IAmdEvergreenCypressPmEnvironment (wait_rings_idle and active_crtc_mask are shared with IAmdEvergreenPmEnvironment).
  void dpm_bandwidth_update(const WatermarkClocks& high, const WatermarkClocks& low) override;
  // CRTCs with CRTC_MASTER_EN set: the firmware's scan-out until this driver sets modes (H5).
  uint32_t enabled_crtcs();
  // IAmdEvergreenPmEnvironment.
  bool wait_rings_idle() override;
  uint32_t active_crtc_mask() override { return display_ ? display_->active_crtcs() : 0; }
  uint32_t vblank_time_us() override { return display_ ? display_->min_vblank_us() : 0xFFFFFFFFu; }
  void bandwidth_update(const WatermarkClocks& clocks) override;
  // IAmdEvergreenVceClockControl (attached to the Trinity DPM while the VCE rings run).
  void vce_mgcg(bool enable) override;
  [[nodiscard]] bool vce_clocks(uint32_t evclk_10khz, uint32_t ecclk_10khz) override;
  void halt_engines();           // 15.8 steps 3-7
  void release();                // every buffer and object
  void detach_line();
  // 13.1 (each failure leaves UVD off with uvd_status_ set; none fails the device).
  void load_uvd_firmware();
  void allocate_uvd();
  void start_uvd();      // 7.2 steps 9 and 12
  void test_uvd();       // the IB test, after the other rings'
  void halt_uvd();       // 15.8 step 2
  void release_uvd();
  void disable_uvd(amd_radeon::UvdStatus why);
  // 13.2 (Aruba; each failure leaves VCE off with vce_status_ set; none fails the device).
  void load_vce_firmware();
  void allocate_vce();
  void start_vce();      // the Cayman-path start-up's VCE start/resume (7.2)
  void test_vce();       // ring and IB tests of both rings, after the other rings'
  void halt_vce();
  void release_vce();
  void disable_vce(VceState why);
  struct RlcMapper {
    AmdEvergreenDevice* device;
  };
  static uint64_t rlc_gpu_address(const void* context, const driver::DmaBuffer& buffer);
  uint32_t ring_count() const { return chip_.cayman_path() ? 3 : 2; }
  Ring& ring_at(uint32_t i) { return rings_[i]; }
  static amd_radeon::RingIndex ring_index(uint32_t i) {
    return i == 0 ? amd_radeon::RingIndex::Gfx : (i == 1 ? amd_radeon::RingIndex::Dma0 : amd_radeon::RingIndex::Dma1);
  }

  AmdEvergreenChip chip_;
  amd_radeon::AmdRadeonChip radeon_chip_;
  AmdEvergreenDeviceSetup setup_;
  UniquePointer<amd_radeon::AmdRadeonRegisterAccess> windows_;
  UniquePointer<AmdEvergreenHardware> hw_;
  AmdEvergreenFirmware firmware_;
  ClockInfo clocks_;
  AmdEvergreenLayout layout_;
  GpuTopology topology_;
  amd_radeon::VmGeometry vm_geometry_;

  // GART and VRAM.
  AmdEvergreenVramPool vram_pool_;
  UniquePointer<AmdEvergreenGart> gart_;
  UniquePointer<AmdEvergreenGartTable> gart_table_;
  UniquePointer<amd_radeon::AmdRadeonGart> gart_common_;
  driver::DmaBuffer dummy_page_;
  RlcMapper rlc_mapper_;
  uint64_t rlc_next_gtt_ = kGttRlc;
  bool rlc_map_failed_ = false;
  AmdEvergreenRlcBuffers rlc_buffers_;

  // Write-back, IH, rings, submission.
  driver::DmaBuffer writeback_;
  driver::DmaBuffer ih_memory_;
  driver::DmaBuffer ib_memory_;
  Ring rings_[3];
  UniquePointer<AmdEvergreenRingPackets> packets_;
  UniquePointer<amd_radeon::AmdRadeonIbPool> ib_pool_;
  UniquePointer<amd_radeon::AmdRadeonVmIds> vm_ids_;
  UniquePointer<amd_radeon::AmdRadeonScheduler> scheduler_;
  UniquePointer<AmdEvergreenGfxScratch> gfx_scratch_;
  UniquePointer<AmdEvergreenDmaScratch> dma_scratch_[2];

  // Power management (15.7).
  UniquePointer<AmdEvergreenPm> pm_;
  PowerTableSource power_source_ = PowerTableSource::FirmwareDefault;
  PmInitStatus pm_init_ = PmInitStatus::NoProfiles;
  amd_radeon::PmChangeStatus pm_last_ = amd_radeon::PmChangeStatus::Unchanged;
  bool pm_deferred_ = false;
  PmSelection pm_selection_;
  UniquePointer<AmdEvergreenCypressPm> cy_pm_;
  CyPmStatus cy_pm_status_ = CyPmStatus::NotEnabled;
  CyPmStatus dpm_last_ = CyPmStatus::Unchanged;
  UniquePointer<AmdEvergreenSumoPm> sumo_pm_;
  SumoPmStatus sumo_pm_status_ = SumoPmStatus::NotEnabled;
  SumoPmStatus sumo_last_ = SumoPmStatus::Unchanged;
  UniquePointer<AmdEvergreenCaymanPm> ni_pm_;
  NiPmStatus ni_pm_status_ = NiPmStatus::NotEnabled;
  NiPmStatus ni_last_ = NiPmStatus::Unchanged;
  UniquePointer<AmdEvergreenTrinityPm> tn_pm_;
  TnPmStatus tn_pm_status_ = TnPmStatus::NotEnabled;
  TnPmStatus tn_last_ = TnPmStatus::Unchanged;

  // Interrupts.
  UniquePointer<AmdEvergreenIrqHardware> irq_hw_;
  UniquePointer<amd_radeon::AmdRadeonIrq> irq_common_;
  UniquePointer<AmdEvergreenIh> ih_;
  driver::DeferredWork work_;
  bool line_attached_ = false;

  // Audio.
  UniquePointer<AmdEvergreenAudio> audio_;

  // UVD.
  ByteBuffer uvd_new_file_, uvd_legacy_file_;
  amd_radeon::UvdFirmware uvd_firmware_;
  bool uvd_firmware_ok_ = false;
  uint64_t uvd_buffer_ = 0;               // MC address in the VRAM window, 0: none
  Ring uvd_ring_;
  UniquePointer<amd_radeon::AmdRadeonUvd> uvd_;
  UniquePointer<amd_radeon::AmdRadeonUvdPackets> uvd_packets_;
  UniquePointer<amd_radeon::IAmdRadeonUvdClocks> uvd_clocks_;
  amd_radeon::UvdStatus uvd_status_ = amd_radeon::UvdStatus::Unsupported;
  bool uvd_started_ = false;
  bool uvd_ready_ = false;

  // VCE (Aruba).
  ByteBuffer vce_file_;
  bool vce_firmware_ok_ = false;
  uint64_t vce_buffer_ = 0;               // MC address in the VRAM window, 0: none
  driver::DmaBuffer vce_ring_memory_[2];
  UniquePointer<AmdEvergreenVce> vce_;
  VceState vce_status_ = VceState::Unsupported;
  bool vce_ready_ = false;

  // INFO.
  UniquePointer<amd_radeon::AmdRadeonInfo> info_;

  // Progress of the bring-up (what the teardown must undo).
  bool hardware_touched_ = false;
  bool gart_enabled_ = false;
  bool rlc_started_ = false;
  bool ih_started_ = false;
  bool engines_started_ = false;
  bool bus_master_ = false;
  bool running_ = false;
  bool suspended_ = false;
  StartStep failed_ = StartStep::None;
  uint32_t resets_ = 0;
  uint32_t hotplug_pins_ = 0, short_pulse_pins_ = 0, thermal_events_ = 0;
  AmdEvergreenKms* display_ = nullptr;   // H5 (set_display)
};

}  // namespace hardware::amd_evergreen
