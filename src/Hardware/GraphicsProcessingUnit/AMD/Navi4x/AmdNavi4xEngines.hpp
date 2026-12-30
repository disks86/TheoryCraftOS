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
// a PMFW that the PSP started before this driver (kSmu with SmuStep::kNotRunning otherwise). The video engines (AmdNavi4xVideo) start
// after the graphics engines (18 step 15); the display (DCN 4.0.1) is not brought up here.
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
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRas.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUcode.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideo.hpp"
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
  bool gfxoff = true;                                // 15.2: GFXOFF allowed once everything works (needs the PMFW feature)
  bool display_hardware = true;                      // the PSP starts the HDCP / DTM TAs only with a display
  bool emulation = false;                            // golden values skipped
  bool msi = true;                                   // IH ring 0 RPTR_REARM
  bool dpm = false;                                  // direct / backdoor load with power management (the SMU must already run)
  bool smu = true;                                   // 7.2 step 5 on the PSP path (the other paths start it only with `dpm`)
  bool scpm = false;                                 // the PSP delivered the power-play table (FirmwarePspSmu 7.3 step 6)
  bool ras = true;                                   // 15.8 UMC counters when ras_supported() and the table lists UMC entries
  bool ras_df = false;                               // 15.8 ATHUB fatal-error event: only when RAS covers DF (PSP / video BIOS flags)
  bool command_submission = true;                    // 17: the CS device over the kernel graphics and compute rings
  bool enforce_isolation = false;                    // 10.2: the cleaner shader before the first job of a new process
  amd_core::JobTimeouts job_timeouts;                // 10.6 lockup_timeout (0: 2 s)
  uint64_t suspend_drain_us = 2000000;               // 15.5: how long a suspend lets submitted jobs finish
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
  uint32_t bios_scratch0 = 0;                         // dword index of BIOS_SCRATCH_0 (firmware_info); 0: no video BIOS, no BACO
  uint32_t boot_mhz[kDpmClocks] = {};                 // the video BIOS boot clocks (SmuConfig::boot_mhz order), 0: not known
  // The board's part of the RAS TA set-up (dynamic boot configuration, default ECC, memory type); the engines decide `enabled`, `df` and
  // the UMC mask from the RAS configuration and the discovery table.
  RasTaConfig ras_ta;
  // FirmwarePspSmu 8.11 / 8.12 (plan_memory_training): GDDR6 training in step 1 of the PSP load, with the training data area, which is
  // reserved in video memory for as long as the engines run. Used on the PSP load path only.
  bool memory_training = false;
  TrainingArea training_area;
  uint16_t vcn_harvest = 0;                           // amd_core::HarvestState::vcn: bit n = VCN instance n harvested (18 step 15)
  // The video sessions' work memory (IAmdNavi4xVideoWork): BAR 0's CPU physical address and the mapper that maps parts of it
  // (DriverServices::registers). Without a mapper no work memory is handed out and the sessions run on the CPU.
  IRegisterMapper* video_mapper = nullptr;
  uint64_t aperture_physical = 0;
  // Section 17 GPU_RESET_COUNTER: where this bring-up's counter starts (the resets of the engines before it; the counter outlives a full
  // reset, which makes new engines).
  uint32_t gpu_resets = 0;
  // 15.3 steps 5 and 9 on the GPU's PCI function (configuration space); null: those steps are skipped (LTR left as firmware set it).
  IAmdNavi4xPcieConfig* pcie = nullptr;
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
  amd_fw::PspLoadStep psp_load = amd_fw::PspLoadStep::None;   // kPsp with kLoad: the loader's step
  uint32_t training_operations = 0;                           // the memory training the PSP load ran (amd_fw::kTrain* bits)
  amd_fw::TrainingStep training_step = amd_fw::TrainingStep::None;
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
  // The full reset of 15.4 is needed: the first fatal event (15.8), or a hung kernel ring that neither the queue nor the pipe reset
  // recovered. The device's reset_gpu() performs it.
  bool reset_requested = false;
  bool ring_reset_failed = false;  // the second cause
  uint32_t queue_recoveries = 0, pipe_recoveries = 0;   // hung kernel rings recovered at each level (15.4)
};

class AmdNavi4xEngines final : private IAmdNavi4xIrqSink, private IAmdNavi4xVideoHost, private IAmdNavi4xVideoWork,
                                private IAmdNavi4xCsHost, private IAmdNavi4xRingRecoveryHost {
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

  // Runtime power management (15.4 BACO; FirmwarePspSmu 15.8, 15.10): true while running with an SMU whose power-play table and features
  // allow BACO, and with the BIOS scratch registers known (the exit clears scratch 6 and 7).
  bool runtime_pm_available() const;
  // suspend()'s order, then BACO (or BAMACO when the table has MACO): EnterBaco, or ArmD3 with `audio` (the PMFW then enters it at the D3
  // transition). kSmu with smu_status NotSupported and nothing touched when runtime_pm_available() is false; kSmu after the blocks went
  // down when the SMU refused (then resume() brings them back as from S3).
  [[nodiscard]] EngineStep runtime_suspend(bool audio, EngineReport* report = nullptr);
  // ExitBaco and the scratch registers (or ArmD3 ULPS), then resume()'s bring-up without the S3 check and without loading the PMFW
  // again (PspLoadOptions::runtime_pm_baco). A failure stops the engines.
  [[nodiscard]] EngineStep runtime_resume(EngineReport* report = nullptr);
  bool runtime_suspended() const { return runtime_suspended_; }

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
  // 17: the command-submission device (amd_core's CS ioctl) while running with it started, else nullptr.
  AmdNavi4xCsDevice* cs_device() { return running_ && cs_.started() ? &cs_ : nullptr; }
  // Section 17 counters: GPU resets (a recovered kernel ring, 15.4, from the base the inputs gave) and resumes that lost video memory
  // (15.5).
  void note_gpu_reset() { __atomic_fetch_add(&gpu_resets_, 1, __ATOMIC_RELAXED); }
  uint32_t gpu_resets() const { return __atomic_load_n(&gpu_resets_, __ATOMIC_RELAXED); }
  uint32_t vram_losses() const { return __atomic_load_n(&vram_losses_, __ATOMIC_RELAXED); }
  // 15.2 GFXOFF: every direct graphics-core register access outside the bring-up takes a GfxOffHold on this.
  AmdNavi4xGfxOff& gfxoff() { return gfxoff_; }
  // Whether GFXOFF is used (the configuration, and a running PMFW with FEATURE_GFXOFF).
  bool gfxoff_used() const;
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
  // 8.1 "Minimum firmware versions for optional features" from the images the bring-up loaded and the MES scheduler version word.
  FeatureGates feature_gates() const;

  // 18 step 15: the video engines (AmdNavi4xVideo), brought up after the graphics engines when amdgpu/vcn_5_0_0.bin is there. A video
  // failure does not fail the bring-up: video stays off and video_report() says why (kAbsent: no VCN 5.0.0 or no firmware file).
  AmdNavi4xVideo* video() const { return video_ && video_->running() ? video_.get() : nullptr; }
  const VideoReport& video_report() const { return video_report_; }
  // 15.4: the job time-out handler of the CS schedulers (the queue and pipe resets of the hung kernel ring).
  const AmdNavi4xRingRecovery& ring_recovery() const { return recovery_; }
  // The video engines object while it exists (during its own bring-up and while stopped too): the hang dump and the tests.
  AmdNavi4xVideo* video_block() const { return video_ ? video_.get() : nullptr; }
  // H6b: the upper interface told when video comes up and before it goes down (set before start(); it must outlive the engines).
  void set_video_client(IAmdNavi4xVideoClient* client);
  // What the video sessions hold of video memory now (bytes in work memory handed out).
  uint64_t video_work_bytes() const { return __atomic_load_n(&video_work_bytes_, __ATOMIC_RELAXED); }

 private:
  // --- IAmdNavi4xIrqSink (14.3)
  void end_of_pipe(const IrqDecoded& irq, const amd_core::IvEntry& iv) override;
  void queue_error(const IrqDecoded& irq, const amd_core::IvEntry& iv) override;
  void sdma_trap(const IrqDecoded& irq) override;
  void sdma_user_fence(const IrqDecoded& irq) override;
  void vm_fault(const VmFaultReport& report) override;
  void ras(const amd_core::IvEntry& iv) override;
  void ring_pass_done() override;
  void video(const amd_core::IvEntry& iv) override;

  // IAmdNavi4xVideoHost
  [[nodiscard]] amd_fw::SmuStatus video_power(VideoPower which, uint32_t instance) override;
  amd_video::AmdVideoPsp* video_psp() override;
  [[nodiscard]] bool allocate_vcpu(uint64_t bytes, amd_fw::GpuBuffer* out) override;
  void release_vcpu(amd_fw::GpuBuffer& buffer) override;
  // IAmdNavi4xVideoWork
  [[nodiscard]] bool allocate_video_work(uint64_t bytes, VideoWorkMemory* out) override;
  void release_video_work(VideoWorkMemory& memory) override;
  void read_video_firmware(driver::IFirmwareSource& firmware);
  VideoInputs video_inputs();
  void video_up(bool resume);
  // IAmdNavi4xCsHost
  bool host_accel_working() override { return running_ && !suspended_; }
  bool host_ras_fatal() override { return athub_.fatal(); }
  bool host_sriov_vf() override { return false; }   // a virtual function is refused by the bring-up (H5c-2)
  uint32_t host_gpu_resets() override { return gpu_resets(); }
  uint32_t host_vram_lost() override { return vram_losses(); }
  [[nodiscard]] int host_runtime_resume() override;
  void host_runtime_put() override {}   // runtime suspend is the device's decision (runtime_suspend()), not a use count
  void cs_up();
  // IAmdNavi4xRingRecoveryHost (15.4)
  [[nodiscard]] QueueResetStatus recovery_reset_queue(AmdNavi4xCpRing& ring) override;
  uint32_t recovery_pipe_rings(const AmdNavi4xCpRing& ring, ArrayView<AmdNavi4xCpRing*> out) override;
  [[nodiscard]] QueueResetStatus recovery_reset_pipe(AmdNavi4xCpRing& ring) override;
  void recovery_succeeded() override { note_gpu_reset(); }
  void recovery_failed() override { __atomic_store_n(&ring_reset_failed_, true, __ATOMIC_RELEASE); }
  [[nodiscard]] Optional<KernelRingSlot> slot_of(const AmdNavi4xCpRing& ring) const;
  ResetMethod reset_method() const;

  struct Gc12Files;
  [[nodiscard]] EngineStep fail(EngineStep step, EngineReport& r);
  [[nodiscard]] EngineStep read_firmware(driver::IFirmwareSource& firmware, EngineReport& r);
  [[nodiscard]] EngineStep parse_firmware(EngineReport& r);
  [[nodiscard]] EngineStep common_up(EngineReport& r);
  void common_down();
  [[nodiscard]] EngineStep psp_up(bool resume, EngineReport& r, bool from_baco = false);
  [[nodiscard]] EngineStep suspend_blocks(EngineReport& r);
  [[nodiscard]] EngineStep resume_blocks(bool from_baco, EngineReport& r);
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
  void gfxoff_up();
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
  AmdNavi4xVramAccess vram_access_;   // the memory training's view of video memory (aperture, then MM_INDEX)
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
  AmdNavi4xGfxOff gfxoff_;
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
  ByteBuffer video_file_;                 // amdgpu/vcn_5_0_0.bin (the video engines keep views of it)
  UniquePointer<AmdNavi4xVideo> video_;
  VideoReport video_report_;
  IAmdNavi4xVideoClient* video_client_ = nullptr;
  uint64_t video_work_bytes_ = 0;
  EngineInputs inputs_;
  EngineConfig config_;
  Topology topology_;
  FirmwareVersions versions_;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t compute_count_ = 0;
  uint32_t gpu_resets_ = 0, vram_losses_ = 0;
  // The schedulers' time-out handler: outlives the schedulers of cs_ (declared before it).
  AmdNavi4xRingRecovery recovery_;
  bool ring_reset_failed_ = false;
  // Last: goes before the rings it submits to.
  AmdNavi4xCsDevice cs_;
  bool unified_mes_ = false;
  // What is up (for the undo in stop()).
  bool common_ = false, memory_up_ = false, ih_up_ = false, gfx_started_ = false, mes_up_ = false, rings_mapped_ = false, sdma_up_ = false,
       gating_ = false, selfring_ = false, running_ = false, suspended_ = false,
       runtime_suspended_ = false;
  // Counters written by the interrupt handler.
  uint64_t end_of_pipe_ = 0, unmatched_ = 0, queue_errors_ = 0, sdma_traps_ = 0, user_fences_ = 0, vm_faults_ = 0, ras_ = 0, ecc_queries_ = 0;
};

}  // namespace hardware::amd_navi4x
