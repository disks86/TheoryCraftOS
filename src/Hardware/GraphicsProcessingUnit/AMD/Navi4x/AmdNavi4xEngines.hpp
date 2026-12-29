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

// The bring-up of a Navi 4x GPU after identification (docs/Hardware/AMD/Navi4x.md 7.2, 7.3, 7.4, 7.5, 15.1, 15.5, 18 steps 3-13 and 16):
// one call that takes the device from "identified" to "kernel rings tested", in the order of 7.2,
//
//   1. common: PCIe ASPM (15.3), the NBIF strap fix, the HDP remap (section 4), the doorbell aperture;
//   2. GMC: video memory location, address spaces, GART table, both hubs (9.1-9.3);
//   3. IH: rings 0 and 1 (14.2), dispatch to this object (14.3);
//   4. PSP: the security OS and every firmware image (8.2) - PSP load only;
//   5. SMU: power management (15.7, FirmwarePspSmu 7.3; AmdNavi4xSmu) - on the PSP path, and on the others when `dpm` asks for it;
//   6. GFX (7.3 steps 1-11 for the load path): IMU and autoload or direct load, the autoload wait, golden values, topology (7.6), RS64
//      start addresses, GFXHUB flush of VMID 0, SH_MEM, the graphics doorbell entries, the RLC with the clear-state buffer, the command
//      processor (doorbell ranges, un-halt, constants), MES (7.4), the kernel graphics ring and the kernel compute rings mapped through
//      MES and tested (10.7), the CP fault and end-of-pipe interrupts;
//   7. SDMA (7.5): both engines' queue 0, ring and indirect-buffer tests, traps;
//   8. clock gating (15.1) and, last, the self-ring aperture (section 4),
//
// its reverse (stop), suspend and resume (15.5). Any failure undoes every step already done and names the step that failed. End-of-pipe
// interrupts complete the fences of the ring they name (ME 0: the graphics ring, ME 1 pipe/queue: the compute ring there); without an
// interrupt line the fence waits poll memory and service_interrupts() drains the IH ring.
//
// On MP1 14 only the PSP loads the SMU firmware (FirmwarePspSmu 7.3 step 1), so power management on the direct and backdoor paths needs
// a PMFW that the PSP started before this driver (kSmu with SmuStep::kNotRunning otherwise). Not done here: display and video engines
// (other units).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xLsdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRas.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUcode.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// 7.3: who loads the firmware.
enum class FirmwareLoad : uint8_t { kPsp, kBackdoor, kDirect };
const char* firmware_load_name(FirmwareLoad load);

inline constexpr uint32_t kMaxKernelComputeRings = 4;   // kernel_compute_rings(): mec_pipes * queues / 2
// The kernel compute ring `index` sits on MEC pipe index % pipes, queue index / pipes: the queues the MES hardware-queue masks keep out
// (amd_core::mes_hqd_mask: the first ceil(rings / pipes) queues of every pipe).
constexpr uint32_t compute_ring_pipe(uint32_t index) { return index % kGcLimits.mec_pipes; }
constexpr uint32_t compute_ring_queue(uint32_t index) { return index / kGcLimits.mec_pipes; }

// The five aggregated doorbells of MES (7.4 scheduler step 4) live in the doorbell page after the kernel's (section 4 uses only the
// first 4 KiB): dword index 0x400 + 2 * level. Navi4x.md leaves the page to the driver (status file).
inline constexpr uint32_t kMesAggregatedDoorbellFirst = 0x400;
inline constexpr uint64_t kMesDoorbellPageEnd = 0x2000;   // the doorbell BAR must reach this far

struct EngineConfig {
  FirmwareLoad load = FirmwareLoad::kPsp;
  uint32_t compute_rings = kMaxKernelComputeRings;   // kernel compute rings (cut by kernel_compute_rings())
  uint32_t gfx_ring_dwords = 4096, compute_ring_dwords = 4096, sdma_ring_dwords = 4096;
  uint64_t reserved_vram = 32ull << 20;              // the pre-OS frame buffer kept at video memory offset 0 (9.1)
  bool clock_gating = true;                          // 15.1 (18 step 12)
  bool gfxoff = false;                               // 7.3.1 step 6: SMU_HANDSHAKE_DISABLE when GFXOFF is not used
  bool display_hardware = true;                      // the PSP starts the HDCP / DTM TAs only with a display
  bool emulation = false;                            // golden values skipped
  bool msi = true;                                   // IH ring 0 RPTR_REARM
  bool dpm = false;                                  // direct / backdoor load with power management (the SMU must already run)
  bool smu = true;                                   // 7.2 step 5 on the PSP path (the other paths start it only with `dpm`)
  bool scpm = false;                                 // the PSP delivered the power-play table (FirmwarePspSmu 7.3 step 6)
  bool ras = true;                                   // 15.8 UMC counters when ras_supported() and the table lists UMC entries
  bool ras_df = false;                               // 15.8 ATHUB fatal-error event: only when RAS covers DF (PSP / video BIOS flags)
};

// What identification found (AmdNavi4xDevice::facts()), as the bring-up needs it.
struct EngineInputs {
  FirmwareTarget firmware;
  IpVersion gc, mp0, lsdma;
  uint8_t pci_revision = 0, silicon_revision = 0;
  uint64_t vram_bytes = 0;
  uint64_t doorbell_bus = 0, doorbell_bar_bytes = 0;
  amd_core::GcInfo gc_info;
  const amd_core::DiscoveryTable* table = nullptr;   // THM / PWR bases for the PSP device, the UMC instances (optional)
};

enum class EngineStep : uint8_t {
  kNone,
  kConfig,        // an input the bring-up cannot use (load path, ring size, doorbell BAR, MP0 version)
  kNoFirmware,    // a file is missing (report.name)
  kBadFirmware,   // a file does not parse (report.image)
  kCommon,        // ASPM, strap, HDP, doorbell aperture
  kMemory,        // report.memory
  kInterrupts,    // report.ih
  kPsp,           // report.psp
  kSmu,           // report.smu (report.smu_status, report.smu_start)
  kImu,           // IMU RAM / load / start
  kAutoload,      // report.ucode
  kGfxLoad,       // direct load of PFP / ME / MEC / MES (report.ucode)
  kAutoloadWait,  // 7.3 step 2
  kTopology,      // 7.6
  kGfxhub,        // 7.3 step 6 flush
  kRlc,           // clear state, RLC_CSIB
  kCp,            // PFP / ME un-halt
  kMes,           // report.cp (report.mes_step)
  kKernelRings,   // building, mapping (report.cp)
  kRingTest,      // a kernel ring's ring or IB test (report.ring)
  kSdmaLoad,      // report.ucode
  kSdma,          // report.sdma, report.ring = engine
  kClockGating,   // RLC safe mode refused
  kOutOfMemory,
  kResetNeeded,   // resume: the security OS kept running (7.1 S3 check); the chip needs the reset of 15.4
  kNotReady,      // already started / not started
  kSuspend,       // a block refused to suspend (the PSP)
};
const char* engine_step_name(EngineStep step);

struct EngineReport {
  EngineStep step = EngineStep::kNone;
  FirmwareName name;                          // kNoFirmware: the file asked for
  Image image = Image::kPfp;                  // kNoFirmware / kBadFirmware
  MemoryStatus memory = MemoryStatus::kOk;
  IhStatus ih = IhStatus::kOk;
  PspBootError psp = PspBootError::kNone;
  SmuStep smu = SmuStep::kNone;
  amd_fw::SmuStatus smu_status = amd_fw::SmuStatus::Ok;
  amd_fw::SwsmuStartStep smu_start = amd_fw::SwsmuStartStep::None;
  UcodeStatus ucode = UcodeStatus::kOk;
  CpStatus cp = CpStatus::kOk;
  SdmaStatus sdma = SdmaStatus::kOk;
  const char* mes_step = nullptr;
  uint32_t ring = 0;                          // kRingTest: 0 graphics, 1 + n compute ring n; kSdma: the engine
};

// Counters of what the interrupt handler saw (read with relaxed loads; the handler runs on the IH work).
struct EngineEvents {
  uint64_t end_of_pipe = 0, unmatched_end_of_pipe = 0, queue_errors = 0, sdma_traps = 0, user_fences = 0, vm_faults = 0, ras = 0;
  uint64_t ecc_queries = 0;      // UMC queries run for a DF ECC interrupt
  uint64_t fatal_events = 0;     // ATHUB fatal-error events seen after IH passes
  bool reset_requested = false;  // the first fatal event asks for a mode-1 reset (15.8; the reset itself is B4)
};

class AmdNavi4xEngines final : private IAmdNavi4xIrqSink {
 public:
  AmdNavi4xEngines(AmdNavi4xMmio& mmio, amd_core::AmdCoreMmio& core, driver::IRegisterSpace& doorbells, driver::IRegisterSpace& aperture,
                   allocators::IAllocator& allocator, IIhBusMaster& bus);
  ~AmdNavi4xEngines() { stop(); }
  AmdNavi4xEngines(const AmdNavi4xEngines&) = delete;
  AmdNavi4xEngines& operator=(const AmdNavi4xEngines&) = delete;

  // 7.2 order. On failure everything done is undone (stop()) and `report` names the step.
  [[nodiscard]] EngineStep start(const EngineInputs& inputs, driver::IFirmwareSource& firmware, const EngineConfig& config,
                                 EngineReport* report = nullptr);
  // The reverse: interrupts off, kernel rings unmapped through MES, SDMA stopped, MES stopped, PFP/ME/MEC halted, RLC stopped (not after
  // a PSP load), PSP stopped, IH off, hubs off, the apertures closed; every buffer given back.
  void stop();
  // 15.5: the blocks down in the reverse of 7.2, keeping the buffers and the descriptors for resume. False (and the engines stopped)
  // when the PSP refuses to suspend.
  [[nodiscard]] EngineStep suspend(EngineReport* report = nullptr);
  // 15.5: the S3 check of 7.1 (the chip needs a reset: kResetNeeded, engines stopped), then every block again with the normal bring-up;
  // the kernel rings resume from their saved descriptors (rings cleared). Any failure stops the engines.
  [[nodiscard]] EngineStep resume(EngineReport* report = nullptr);

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  // Drains the IH rings (when no interrupt line is attached). The number of entries handled.
  uint32_t service_interrupts() { return running_ ? ih_.poll() : 0; }
  // Delivers the IH through `line` (the IH work then drains the rings); detached again by stop(). False: the owner keeps polling.
  [[nodiscard]] bool attach_interrupts(driver::IInterruptLines& lines, uint32_t line);
  bool interrupts_attached() const { return lines_ != nullptr; }

  AmdNavi4xMemory& memory() { return memory_; }
  AmdNavi4xIh& ih() { return ih_; }
  GrbmBanks& banks() { return banks_; }
  RlcSafeMode& safe_mode() { return safe_mode_; }
  GfxIndex& gfx_index() { return gfx_index_; }
  const HdpRemap& hdp() const { return hdp_; }
  const Topology& topology() const { return topology_; }
  const EngineConfig& config() const { return config_; }
  AmdNavi4xMes* mes() const { return mes_ ? mes_.get() : nullptr; }
  AmdNavi4xPsp* psp() const { return psp_ ? psp_.get() : nullptr; }
  // The SMU while running (temperatures, DPM tables, the power-play facts), else nullptr.
  AmdNavi4xSmu* smu() const { return smu_ && smu_->running() ? smu_.get() : nullptr; }
  AmdNavi4xCpRing* gfx_ring() const { return gfx_ ? gfx_.get() : nullptr; }
  AmdNavi4xCpRing* compute_ring(uint32_t index) const;
  uint32_t compute_rings() const { return compute_count_; }
  AmdNavi4xSdmaRing* sdma_ring(uint32_t engine) const;
  // 13.2: the register-driven copy and fill engine (present() false without LSDMA 7.0).
  AmdNavi4xLsdma& lsdma() { return lsdma_; }
  // 15.8: the UMC error counters while running with RAS active, else nullptr.
  AmdNavi4xUmc* umc() const { return umc_ ? umc_.get() : nullptr; }
  AmdNavi4xAthubFatal& athub_fatal() { return athub_; }
  bool unified_mes() const { return unified_mes_; }
  EngineEvents events() const;
  // The microcode versions the bring-up saw (section 17 firmware query): PFP, ME, MEC, RLC, IMU, SDMA, MES pipe 0 and 1.
  // The microcode (ucode_version) and feature (ucode_feature_version) words of the headers of 8.1; the RLC v2.1 restore lists' own
  // versions (0 on v2.0); MES pipe 0 and 1 the code and data versions of the MES header.
  struct FirmwareVersions {
    uint32_t pfp = 0, me = 0, mec = 0, rlc = 0, imu = 0, sdma = 0, mes[kMesPipes] = {}, mes_feature[kMesPipes] = {};
    uint32_t pfp_feature = 0, me_feature = 0, mec_feature = 0, rlc_feature = 0, sdma_feature = 0;
    uint32_t rlc_srlc = 0, rlc_srlc_feature = 0, rlc_srlg = 0, rlc_srlg_feature = 0, rlc_srls = 0, rlc_srls_feature = 0;
  };
  const FirmwareVersions& firmware_versions() const { return versions_; }

 private:
  // --- IAmdNavi4xIrqSink (14.3)
  void end_of_pipe(const IrqDecoded& irq, const amd_core::IvEntry& iv) override;
  void queue_error(const IrqDecoded& irq, const amd_core::IvEntry& iv) override;
  void sdma_trap(const IrqDecoded& irq) override;
  void sdma_user_fence(const IrqDecoded& irq) override;
  void vm_fault(const VmFaultReport& report) override;
  void ras(const amd_core::IvEntry& iv) override;
  void ring_pass_done() override;

  struct Gc12Files;
  [[nodiscard]] EngineStep fail(EngineStep step, EngineReport& r);
  [[nodiscard]] EngineStep read_firmware(driver::IFirmwareSource& firmware, EngineReport& r);
  [[nodiscard]] EngineStep parse_firmware(EngineReport& r);
  [[nodiscard]] EngineStep common_up(EngineReport& r);
  void common_down();
  [[nodiscard]] EngineStep psp_up(bool resume, EngineReport& r);
  [[nodiscard]] bool ensure_fw_device();
  [[nodiscard]] EngineStep smu_up(bool resume, EngineReport& r);
  void smu_down();
  bool smu_wanted() const { return config_.smu && (config_.load == FirmwareLoad::kPsp || config_.dpm); }
  [[nodiscard]] EngineStep gfx_up(bool resume, EngineReport& r);
  [[nodiscard]] EngineStep rlc_up(EngineReport& r);
  [[nodiscard]] EngineStep cp_up(bool resume, EngineReport& r);
  [[nodiscard]] EngineStep kernel_rings_up(bool resume, EngineReport& r);
  [[nodiscard]] EngineStep sdma_up(bool resume, EngineReport& r);
  [[nodiscard]] EngineStep clock_gating_up(EngineReport& r);
  void ras_up();
  void ras_down();
  void gfx_down();
  void sdma_down();
  void unmap_kernel_rings();
  void release_buffers();
  UcodeContext ucode_context();
  CpRingContext ring_context();

  AmdNavi4xMmio& mmio_;
  amd_core::AmdCoreMmio& core_;
  driver::IRegisterSpace& doorbells_;
  driver::IRegisterSpace& aperture_;
  allocators::IAllocator& allocator_;
  HdpRemap hdp_;
  AmdNavi4xMemory memory_;
  AmdNavi4xIh ih_;
  GrbmBanks banks_;
  GfxIndex gfx_index_;
  RlcSafeMode safe_mode_;
  AmdNavi4xClearState clear_state_;
  AmdNavi4xDirectLoad direct_;
  AmdNavi4xAutoload autoload_;
  AmdNavi4xLsdma lsdma_;
  AmdNavi4xAthubFatal athub_;
  UniquePointer<AmdNavi4xUmc> umc_;
  ByteBuffer gart_saved_;   // 15.5: the GART table across suspend
  UniquePointer<Gc12Files> files_;
  UniquePointer<PspFileSet> psp_files_;
  UniquePointer<AmdNavi4xFwDevice> fw_device_;
  UniquePointer<AmdNavi4xPsp> psp_;
  UniquePointer<AmdNavi4xSmuDevice> smu_device_;
  UniquePointer<AmdNavi4xSmu> smu_;
  UniquePointer<AmdNavi4xWriteback> writeback_;
  UniquePointer<AmdNavi4xMes> mes_;
  UniquePointer<AmdNavi4xCpRing> gfx_;
  UniquePointer<AmdNavi4xCpRing> compute_[kMaxKernelComputeRings];
  UniquePointer<AmdNavi4xSdmaRing> sdma_[kSdmaEngines];
  EngineInputs inputs_;
  EngineConfig config_;
  Topology topology_;
  FirmwareVersions versions_;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t compute_count_ = 0;
  bool unified_mes_ = false;
  // What is up (for the undo in stop()).
  bool common_ = false, memory_up_ = false, ih_up_ = false, gfx_started_ = false, mes_up_ = false, rings_mapped_ = false, sdma_up_ = false,
       gating_ = false, selfring_ = false, running_ = false, suspended_ = false;
  // Counters written by the interrupt handler.
  uint64_t end_of_pipe_ = 0, unmatched_ = 0, queue_errors_ = 0, sdma_traps_ = 0, user_fences_ = 0, vm_faults_ = 0, ras_ = 0, ecc_queries_ = 0;
};

}  // namespace hardware::amd_navi4x
